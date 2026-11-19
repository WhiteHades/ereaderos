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

local exit_code = 1
local Device
local terminal
local UIManager

local function run_terminal()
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

    local use_c_blitter = G_reader_settings:nilOrFalse("dev_no_c_blitter")
    local blitbuffer = require("ffi/blitbuffer")
    blitbuffer:setUseCBB(use_c_blitter)
    use_c_blitter = blitbuffer:enableCBB(
        G_reader_settings:nilOrFalse("dev_no_c_blitter"))
    G_reader_settings:saveSetting("dev_no_c_blitter", not use_c_blitter)

    dofile("/usr/share/ereaderos/ereaderos-frontlight.lua").prepare{
    }
    Device = require("device")
    local touchguard = dofile("/usr/share/ereaderos/ereaderos-touchguard.lua")
    local guard, guard_error = touchguard.install(Device)
    if not guard or guard_error then
        error("terminal touch recovery unavailable: " .. tostring(guard_error))
    end
    dofile("/usr/share/ereaderos/ereaderos-device.lua").install(Device)
    require("document/canvascontext"):init(Device)

    local Bidi = require("ui/bidi")
    Bidi.setup(language)

    dofile("/usr/share/ereaderos/ereaderos-font.lua").apply()
    local fontmap = G_reader_settings:readSetting("fontmap")
    if fontmap ~= nil then
        local Font = require("ui/font")
        for key, value in pairs(fontmap) do
            Font.fontmap[key] = value
        end
    end

    UIManager = require("ui/uimanager")

    local koreader_dir = os.getenv("KOREADER_DIR") or "/opt/koreader"
    local plugin_dir = koreader_dir .. "/plugins/terminal.koplugin"
    local previous_path, previous_cpath = package.path, package.cpath
    package.path = plugin_dir .. "/?.lua;" .. package.path
    package.cpath = plugin_dir .. "/lib/?.so;" .. package.cpath
    local plugin_main = plugin_dir .. "/ereaderos-main.lua"
    local version = require("version"):getCurrentRevision()
    if version ~= "v2026.07.1" then
        error("unsupported KOReader terminal source version: " .. tostring(version))
    end
    local plugin_chunk, compile_error = loadfile(plugin_main)
    if not plugin_chunk then
        package.path, package.cpath = previous_path, previous_cpath
        error("cannot load packaged terminal plugin: " .. tostring(compile_error))
    end
    local ok, plugin = pcall(plugin_chunk)
    package.path, package.cpath = previous_path, previous_cpath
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
    terminal = plugin:new{ ui = { menu = menu_stub }, register_dispatcher = false }

    terminal:onTerminalStart(nil)
    if not terminal.is_shell_open then
        -- The plugin may have shown an explanatory message. Let it close, then
        -- report a failed terminal start to the enforcing session wrapper.
        UIManager:run()
        return 1
    end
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
if Device then
    local cleanup_ok, cleanup_error = pcall(function() Device:exit() end)
    if not cleanup_ok then
        io.stderr:write("ereaderos-terminal: device cleanup failed: ",
                        tostring(cleanup_error), "\n")
        if exit_code == 0 then exit_code = 1 end
    end
end
os.exit(exit_code, true)
