-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Standalone bootstrap and cleanup adaptation derived from KOReader v2026.07.1
-- reader.lua and plugins/terminal.koplugin/main.lua. See packaged COPYING.

io.stdout:setvbuf("line")
os.setlocale("C", "numeric")

local terminal_home = os.getenv("EREADEROS_TERMINAL_HOME")
    or "/mnt/us/ereaderos/terminal"
if os.getenv("KO_HOME") ~= terminal_home then
    io.stderr:write("ereaderos-terminal: KO_HOME must be the isolated terminal profile\n")
    os.exit(2, true)
end

require("setupkoenv")

-- Optional launch trace uses CLOCK_MONOTONIC to share the native C clock domain.
local launch_trace = os.getenv("EREADEROS_LAUNCH_TRACE")
local launch_ffi
local launch_C
local launch_timespec
local launch_flags
local launch_lfs
local launch_uid
if launch_trace and launch_trace ~= "" then
    local trace_ok = pcall(function()
        launch_ffi = require("ffi")
        require("ffi/posix_h")
        launch_C = launch_ffi.C
        launch_lfs = require("libs/libkoreader-lfs")
        launch_uid = launch_C.getuid()
        launch_timespec = launch_ffi.new("struct timespec")
        launch_flags = launch_C.O_WRONLY + launch_C.O_APPEND + launch_C.O_NONBLOCK
            + launch_C.O_CLOEXEC + 131072 -- Linux O_NOFOLLOW
    end)
    if not trace_ok then
        launch_trace = nil
    end
end
local function pack(...)
    return { n = select("#", ...), ... }
end
local function launch_mark(stage)
    if not launch_trace or launch_trace == "" then return end
    local saved_errno = launch_ffi.errno()
    pcall(function()
        if launch_C.clock_gettime(launch_C.CLOCK_MONOTONIC, launch_timespec) ~= 0 then return end
        local mono_ns = tonumber(launch_timespec.tv_sec) * 1000000000
            + tonumber(launch_timespec.tv_nsec)
        local line = string.format("EREADEROS_LAUNCH v=1 stage=%s mono_ns=%.0f pid=%d\n",
                                   stage, mono_ns, tonumber(launch_C.getpid()))
        local fd = launch_C.open(launch_trace, launch_flags)
        if fd < 0 then return end
        local ok, attributes = pcall(launch_lfs.attributes, "/proc/self/fd/" .. fd)
        if ok and attributes and attributes.mode == "file"
            and attributes.uid == launch_uid and attributes.nlink == 1
            and attributes.permissions == "rw-------" then
            launch_C.write(fd, line, #line)
        end
        launch_C.close(fd)
    end)
    launch_ffi.errno(saved_errno)
end
launch_mark("terminal_lua_entry")

local exit_code = 1
local Device
local terminal
local UIManager
local power_controller

local function run_terminal()
    launch_mark("terminal_settings_begin")
    G_defaults = require("luadefaults"):open()
    local DataStorage = require("datastorage")
    G_reader_settings = require("luasettings"):open(
        DataStorage:getDataDir() .. "/settings.reader.lua")

    -- Keep key labels stable and avoid two immediate highlight repaints per tap.
    -- This profile is isolated from reading settings; preserve an explicit choice.
    if G_reader_settings:readSetting("flash_keyboard") == nil then
        G_reader_settings:saveSetting("flash_keyboard", false)
    end

    local language = G_reader_settings:readSetting("language")
    local gettext = require("gettext")
    if language then
        gettext.changeLang(language)
    end
    launch_mark("terminal_settings_end")

    launch_mark("terminal_blitter_begin")
    local use_c_blitter = G_reader_settings:nilOrFalse("dev_no_c_blitter")
    local blitbuffer = require("ffi/blitbuffer")
    blitbuffer:setUseCBB(use_c_blitter)
    use_c_blitter = blitbuffer:enableCBB(
        G_reader_settings:nilOrFalse("dev_no_c_blitter"))
    G_reader_settings:saveSetting("dev_no_c_blitter", not use_c_blitter)
    launch_mark("terminal_blitter_end")

    launch_mark("terminal_profile_begin")
    dofile("/usr/share/ereaderos/ereaderos-frontlight.lua").prepare{
        profile_trace = launch_trace and launch_mark or nil,
    }
    launch_mark("terminal_profile_end")
    launch_mark("terminal_device_begin")
    Device = require("device")
    launch_mark("terminal_device_end")
    launch_mark("terminal_touch_begin")
    local touchguard = dofile("/usr/share/ereaderos/ereaderos-touchguard.lua")
    local guard, guard_error = touchguard.install(Device)
    if not guard or guard_error then
        error("terminal touch recovery unavailable: " .. tostring(guard_error))
    end
    launch_mark("terminal_touch_end")
    launch_mark("terminal_battery_begin")
    dofile("/usr/share/ereaderos/ereaderos-battery.lua").install(Device)
    launch_mark("terminal_battery_end")
    launch_mark("terminal_canvas_begin")
    require("document/canvascontext"):init(Device)
    launch_mark("terminal_canvas_end")

    launch_mark("terminal_bidi_begin")
    local Bidi = require("ui/bidi")
    Bidi.setup(language)
    launch_mark("terminal_bidi_end")

    launch_mark("terminal_font_begin")
    dofile("/usr/share/ereaderos/ereaderos-font.lua").apply()
    local fontmap = G_reader_settings:readSetting("fontmap")
    if fontmap ~= nil then
        local Font = require("ui/font")
        for key, value in pairs(fontmap) do
            Font.fontmap[key] = value
        end
    end
    launch_mark("terminal_font_end")

    launch_mark("terminal_uimanager_begin")
    UIManager = require("ui/uimanager")
    power_controller = dofile("/usr/share/ereaderos/ereaderos-power-app.lua").install(UIManager, Device)
    launch_mark("terminal_uimanager_end")

    launch_mark("terminal_plugin_load_begin")
    local koreader_dir = os.getenv("KOREADER_DIR") or "/opt/koreader"
    local plugin_dir = koreader_dir .. "/plugins/terminal.koplugin"
    local previous_path, previous_cpath = package.path, package.cpath
    package.path = plugin_dir .. "/?.lua;" .. package.path
    package.cpath = plugin_dir .. "/lib/?.so;" .. package.cpath
    local plugin_main = plugin_dir .. "/main.lua"
    local version = require("version"):getCurrentRevision()
    if version ~= "v2026.07.1" then
        error("unsupported KOReader terminal source version: " .. tostring(version))
    end
    launch_mark("terminal_plugin_source_read_begin")
    local source_file, open_error = io.open(plugin_main, "r")
    if not source_file then
        error("cannot read terminal plugin: " .. tostring(open_error))
    end
    local plugin_source = source_file:read("*a")
    source_file:close()
    launch_mark("terminal_plugin_source_read_end")
    launch_mark("terminal_plugin_adapter_begin")
    local adapter = dofile("/usr/share/ereaderos/ereaderos-terminal-plugin.lua")
    local transformed, transform_error = adapter.transform(plugin_source)
    if not transformed then error(transform_error) end
    plugin_source = transformed
    launch_mark("terminal_plugin_adapter_end")
    launch_mark("terminal_plugin_compile_begin")
    local plugin_chunk, compile_error = loadstring(plugin_source, "@" .. plugin_main)
    launch_mark("terminal_plugin_compile_end")
    if not plugin_chunk then
        error("cannot compile terminal plugin: " .. tostring(compile_error))
    end
    launch_mark("terminal_plugin_chunk_begin")
    local ok, plugin = pcall(plugin_chunk)
    launch_mark("terminal_plugin_chunk_end")
    package.path, package.cpath = previous_path, previous_cpath
    launch_mark("terminal_plugin_load_end")
    if not ok then
        error(plugin)
    end
    if not plugin or plugin.disabled then
        local InfoMessage = require("ui/widget/infomessage")
        UIManager:show(InfoMessage:new{
            text = "KOReader terminal requirements are unavailable.",
        })
        UIManager:run()
        return 1
    end

    if not G_reader_settings:readSetting("terminal_shell") then
        G_reader_settings:saveSetting("terminal_shell", "/bin/ash")
    end

    local ffi = require("ffi")
    require("ffi/posix_h")

    -- KOReader's plugin implementation writes terminal.pid for its stock UI.
    -- The data directory is isolated by KO_HOME; teardown never trusts that PID.
    function plugin:killShell()
        UIManager:unschedule(plugin.refresh)
        self.is_shell_open = false
        self.history = ""
        self.ctrl = false
        local fd = tonumber(self.ptmx)
        if fd and fd >= 0 then
            ffi.C.close(fd)
        end
        self.ptmx = -1
        self.slave_pty = nil
        if self.terminal_data then
            os.remove(self.terminal_data .. "/terminal.pid")
        end
        return -1
    end

    local menu_stub = { registerToMainMenu = function() end }
    launch_mark("terminal_plugin_instance_begin")
    terminal = plugin:new{ ui = { menu = menu_stub }, register_dispatcher = false }
    launch_mark("terminal_plugin_instance_end")

    -- Record after the first terminal-dialog software paint and UI refresh submit.
    local repaint = UIManager._repaint
    local paint_hook_installed = false
    local terminal_paint_finished = false
    local terminal_paint_succeeded = false
    if launch_trace and launch_trace ~= "" then
        UIManager._repaint = function(manager, ...)
            local dialog = terminal and terminal.input_dialog
            if dialog and not paint_hook_installed and not terminal_paint_finished then
                paint_hook_installed = true
                local paint = dialog.paintTo
                dialog.paintTo = function(widget, ...)
                    local results = pack(pcall(paint, widget, ...))
                    dialog.paintTo = paint
                    terminal_paint_finished = true
                    terminal_paint_succeeded = results[1]
                    if not results[1] then error(results[2]) end
                    table.remove(results, 1)
                    results.n = results.n - 1
                    return unpack(results, 1, results.n)
                end
            end
            local results = pack(pcall(repaint, manager, ...))
            if terminal_paint_finished then
                terminal_paint_finished = false
                UIManager._repaint = repaint
                if results[1] and terminal_paint_succeeded then
                    launch_mark("terminal_software_refresh_submitted")
                end
            end
            if not results[1] then error(results[2]) end
            table.remove(results, 1)
            results.n = results.n - 1
            return unpack(results, 1, results.n)
        end
    end

    launch_mark("terminal_pty_start_begin")
    terminal:onTerminalStart(nil)
    if not terminal.is_shell_open then
        -- The plugin may have shown an explanatory message. Let it close, then
        -- report a failed terminal start to the enforcing session wrapper.
        UIManager:run()
        return 1
    end
    launch_mark("terminal_pty_ready")
    local result = UIManager:run()
    return result or 0
end

local ok, result = xpcall(run_terminal, debug.traceback)
if ok then
    exit_code = result or 0
else
    io.stderr:write("ereaderos-terminal: startup or UI failure: ", tostring(result), "\n")
end

if terminal then
    local cleanup_ok, cleanup_error = pcall(function() terminal:killShell() end)
    if not cleanup_ok then
        io.stderr:write("ereaderos-terminal: PTY cleanup failed: ",
                        tostring(cleanup_error), "\n")
        if exit_code == 0 then exit_code = 1 end
    end
end
if power_controller then
    local cleanup_ok, cleanup_error = pcall(power_controller.close)
    if not cleanup_ok then
        io.stderr:write("ereaderos-terminal: power channel cleanup failed: ",
                        tostring(cleanup_error), "\n")
        if exit_code == 0 then exit_code = 1 end
    end
end
if Device then
    local cleanup_ok, cleanup_error = pcall(function() Device:exit() end)
    if not cleanup_ok then
        io.stderr:write("ereaderos-terminal: device cleanup failed: ",
                        tostring(cleanup_error), "\n")
        if exit_code == 0 then exit_code = 1 end
    end
end
os.exit(exit_code, true)
