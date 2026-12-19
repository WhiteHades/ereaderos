-- SPDX-License-Identifier: AGPL-3.0-or-later
-- KOReader on ereaderOS: the light through ereaderOS's own level table, touch
-- positions from the kernel, and power and Wi-Fi through ereaderosd, which owns
-- them. prepare() runs before KOReader picks its device, install() after.
local M = {}

local ffi = require("ffi")
local native

function M.prepare()
    package.loaded["ereaderos"] = true
    package.loaded["ereaderos-device"] = M -- one instance for the patches that call back here
    ffi.cdef[[
        int ereaderos_light_get(void); int ereaderos_light_set(int level);
        bool ereaderos_dark(void); int ereaderos_config_set(const char *key, const char *value);
    ]]
    native = ffi.load("/usr/lib/ereaderos/libereaderos.so")
    local PowerD = require("device/kindle/powerd")
    PowerD.frontlightIntensityHW = function() return math.max(native.ereaderos_light_get(), 0) end
    PowerD.setIntensityHW = function(self, level)
        native.ereaderos_light_set(level)
        self:_decideFrontlightState()
    end
    -- Amazon's powerd is absent, and ereaderosd owns idle sleep.
    PowerD.resetT1Timeout = function() end
end

-- The kernel reports only what changed, so a tap where the last one ended has
-- no coordinates. The kernel's own copy of every slot fills them in.
local function seed(input)
    local C = ffi.C
    local slots = ffi.new("int[17]")
    for path, fd in pairs(input.opened_devices) do
        for key, code in pairs{ x = C.ABS_MT_POSITION_X, y = C.ABS_MT_POSITION_Y } do
            slots[0] = code
            -- EVIOCGMTSLOTS: the code, then one value for each slot.
            local bytes = C.ioctl(fd, ffi.cast("unsigned long", 0x8044450a), slots)
            for slot = 0, bytes >= 0 and 15 or -1 do
                input.ev_slots[slot] = input.ev_slots[slot] or { slot = slot, id = -1 }
                input.ev_slots[slot][key] = slots[slot + 1]
            end
        end
    end
end

function M.install(Device)
    M.prewarm()
    -- Night mode is one setting. The reader starts as the system is, a change
    -- here changes it there, and a scheduled change arrives with the next touch,
    -- when the screen draws anyway.
    local screen = Device.screen
    -- The panel's waveform holds modes 0 to 9, and the display driver takes a mode as an index into it:
    -- the night page turn KOReader asks of a PW4, GL16_INV (11), lies past its end. GC16 is in it.
    if screen.waveform_full then screen.waveform_night, screen.night_is_reagl = screen.waveform_full, false end
    local night, looked = screen.toggleNightMode, 0
    if screen.night_mode ~= native.ereaderos_dark() then night(screen) end
    if G_reader_settings then G_reader_settings:saveSetting("night_mode", screen.night_mode) end
    screen.toggleNightMode = function(self)
        night(self)
        if self.night_mode ~= native.ereaderos_dark() then
            native.ereaderos_config_set("dark", self.night_mode and "1" or "0")
        end
    end
    local function follow()
        local gone = os.time() - looked
        if gone >= 0 and gone < 10 then return end -- a clock set back is a reason to look
        looked = os.time()
        local dark = native.ereaderos_dark()
        if screen.night_mode == dark then return end
        local UIManager = require("ui/uimanager")
        UIManager:nextTick(function() UIManager:broadcastEvent(require("ui/event"):new("SetNightMode", dark)) end)
    end

    local input, C = Device.input, ffi.C
    local reset, touch = input.resetState, input.handleTouchEv
    input.resetState = function(self)
        reset(self)
        seed(self)
    end
    -- The shell wakes a warm reader with F6 through a pipe read as one more input device, on any Kindle.
    -- This process keeps a writer open too, so the pipe never reads as hung up between the shell's writes.
    if os.getenv("EREADEROS_WARM") == "1" then
        require("ffi/posix_h")
        pcall(ffi.cdef, "int mkfifo(const char *path, unsigned int mode);")
        local wake = "/run/ereaderos/wake"
        C.mkfifo(wake, 384)
        if pcall(input.open, input, wake) then M.wake_writer = C.open(wake, bit.bor(C.O_WRONLY, C.O_NONBLOCK, C.O_CLOEXEC)) end
    end
    -- In both handlers: while KOReader holds input back (a book opening), it reads keys with the second.
    for _, name in ipairs{ "handleKeyBoardEv", "handlePowerManagementOnlyEv" } do
        local handle = input[name]
        input[name] = function(self, ev)
            if ev.code ~= 64 then return handle(self, ev) end -- KEY_F6
            if ev.value == 1 then self:resetState() M.resumed() end
        end
    end
    input.handleTouchEv = function(self, ev)
        if M.away then return end -- the rest of the move that went Home, read before the shell took the panel
        -- After lost events the contacts are unknown.
        if ev.type == C.EV_SYN and ev.code == C.SYN_DROPPED then return self:resetState() end
        follow()
        return touch(self, ev)
    end
    input:resetState()

    local function yes() return true end
    local function no() return false end
    local function ctl(request) os.execute("/usr/bin/ereaderosctl " .. request .. " >/dev/null") end
    Device.canPowerOff, Device.canReboot = yes, yes
    Device.powerOff = function() ctl("poweroff") end
    Device.reboot = function() ctl("reboot") end
    -- A failed connection must not turn the radio off: that is the owner's switch.
    Device.hasWifiToggle, Device.hasSeamlessWifiToggle = yes, no
    Device.hasWifiManager, Device.hasWifiRestore = no, no
    Device.initNetworkManager = function(_, manager)
        manager.getNetworkInterfaceName = function() return "wlan0" end
        manager.turnOnWifi = function(_, done) ctl("wifi on") if done then done() end end
        manager.turnOffWifi = function(_, done) ctl("wifi off") if done then done() end end
        manager.isWifiOn = manager.sysfsWifiOn
        manager.isConnected = manager.ifHasAnAddress
        -- Wi-Fi that is already on joins by itself: wait for it without asking.
        local before = manager.beforeWifiAction
        manager.beforeWifiAction = function(self, done)
            if self:isWifiOn() then return self:doNothingAndWaitForConnection(done) end
            return before(self, done)
        end
    end
end

-- One swipe up from the bottom edge goes to ereaderOS Home, from a book and from the files alike: the
-- move ereaderOS's own bottom bar answers. The menus keep their row for it. It is read where a gesture
-- first arrives, before KOReader's touch zones, so its bottom panel keeps the tap and the moves that
-- start higher in the bottom eighth, and a page still turns by a swipe that starts above the edge.
function M.home(Menu)
    local listen = Menu.initGesListener
    Menu.initGesListener = function(self, ...)
        if listen then listen(self, ...) end
        local ui = self.ui
        if not ui or ui.ereaderos_home then return end
        local screen, UIManager = require("device").screen, require("ui/uimanager")
        ui.ereaderos_home = true
        -- Said once, then out of the way: the first three books opened tell how to leave in one move.
        local told = G_reader_settings and G_reader_settings:readSetting("ereaderos_home_hint", 0) or 3
        if ui.document and told < 3 and not M.prewarming then
            G_reader_settings:saveSetting("ereaderos_home_hint", told + 1)
            local Notification = require("ui/widget/notification")
            require("ui/uimanager"):show(Notification:new{ text = "Swipe up from the bottom edge for Home", timeout = 4 })
        end
        if M.prewarming then -- opened hidden: the book is ready, so it waits stopped for the first tap
            M.prewarming = false
            require("ui/uimanager"):nextTick(M.park)
        elseif ui.document then -- said once the book takes a touch: KOReader holds input back a moment after opening
            M.ready(ui.document.file)
        end
        -- The class's handler as it is now: KOReader swaps in a filtered one while touch input is off, and
        -- then the edge is not ours either. The edge is read each time, as the screen may have turned.
        ui.onGesture = function(widget, ev, ...)
            local forward = getmetatable(widget).__index.onGesture
            local from = ev.ges == "pan" and ev.start_pos or ev.pos
            if not UIManager._input_gestures_disabled and (ev.ges == "swipe" or ev.ges == "pan") and ev.direction == "north"
                and from and from.y >= screen:getHeight() * 15 / 16 then
                if not M.leaving then M.leave(self) end
                return true -- a drag reports many times; it leaves once
            end
            return forward(widget, ev, ...)
        end
    end
    if Menu.onReaderReady == listen then Menu.onReaderReady = Menu.initGesListener end -- the reader sets its gestures on this event
end

-- Home. When the shell keeps apps warm (EREADEROS_WARM), this process says it left, and the shell shows
-- Home at once; meanwhile, out of the daemon's sleep and wake in a group of its own, at the lowest
-- priority and drawing nothing, it saves the book and every setting, pauses the reading time and stops
-- itself. The shell resumes it at once for the next book. Otherwise KOReader closes.
local function C()
    require("ffi/posix_h")
    pcall(ffi.cdef, "int getpgid(int pid); int setpriority(int which, unsigned int who, int prio);")
    return ffi.C
end
-- One line in the kernel log when a book can be read: what the simulator's stories wait for, and a
-- trace on any Kindle. Never while hidden.
-- Said once the book takes a touch: KOReader holds input back a moment after opening or switching.
function M.ready(file)
    local UIManager, input = require("ui/uimanager"), require("device").input
    local function said() if input._abs_ev_handler then return UIManager:scheduleIn(0.05, said) end M.reading(file) end
    UIManager:nextTick(said)
end

function M.reading(file)
    local f = io.open("/dev/kmsg", "w")
    if f then f:write("ereaderos: reading ", (file or ""):match("[^/]*$") or "", "\n") f:close() end
end

-- Once: while away, nothing reaches the screen the shell has.
function M.hold(UIManager)
    if M.held then return end
    M.held = true
    local paint = UIManager._repaint
    local refreshes = { "refreshFullImp", "refreshPartialImp", "refreshNoMergePartialImp", "refreshFlashPartialImp", "refreshUIImp",
        "refreshNoMergeUIImp", "refreshFlashUIImp", "refreshFastImp", "refreshA2Imp" }
    pcall(ffi.cdef, "int memcmp(const void *a, const void *b, size_t n);")
    UIManager._repaint = function(self, ...)
        if M.away then return end
        if not M.quiet or next(self._dirty) == nil then return paint(self, ...) end -- an empty repaint keeps the check for one that draws
        -- Drawn, so all that drawing works out is there for the next touch, but not refreshed while the panel
        -- already shows it: the frame in memory before and after the drawing is compared row by row, and the
        -- rows that differ (a clock that moved on, a stale picture, another book of the same name) are refreshed.
        M.quiet = false
        local screen, kept = require("device").screen, {}
        local bb = screen.bb
        local bytes = bb and tonumber(bb.stride) * tonumber(bb.h) or 0
        local before = bytes > 0 and ffi.new("uint8_t[?]", bytes)
        if before then ffi.copy(before, bb.data, bytes) end
        for _, name in ipairs(refreshes) do kept[name] = rawget(screen, name) screen[name] = function() end end
        local ok, result = pcall(paint, self, ...)
        for _, name in ipairs(refreshes) do rawset(screen, name, kept[name]) end
        if not ok then error(result, 0) end
        -- What came out different is refreshed on the loop's next turn: not in this repaint, which would hold the
        -- first touch on the panel (0.8 s on a PW4), and not as a queued refresh, which waits for the next touch.
        local w, h = screen:getWidth(), screen:getHeight()
        local function later(...) local args = { ... } UIManager:nextTick(function() screen[args[1]](screen, 0, args[2], w, args[3]) end) end
        if not before then later("refreshFull", 0, h) return result end
        local stride, top, bottom = tonumber(bb.stride), nil, nil
        for y = 0, tonumber(bb.h) - 1 do
            if ffi.C.memcmp(before + y * stride, bb.data + y * stride, stride) ~= 0 then top = top or y bottom = y end
        end
        if top and screen:getRotationMode() ~= 0 then later("refreshFull", 0, h) -- rows of memory are not rows of the page
        elseif top then later("refreshPartial", top, bottom - top + 1) end
        return result
    end
end

-- Opened hidden by the shell (EREADEROS_PREWARM): from the first module that can draw, nothing is drawn.
-- UIManager is caught as it loads, since KOReader loads it only after its mirroring setup.
function M.prewarm()
    if os.getenv("EREADEROS_PREWARM") ~= "1" then return end
    M.away, M.prewarming = true, true
    local load = require
    require = function(name, ...) -- luacheck: ignore
        local module = load(name, ...)
        if name == "ui/uimanager" then require = load M.hold(module) end
        return module
    end
end

-- The hidden book is ready: out of the daemon's sleep and wake, reading time paused, stopped until resumed.
-- Without the wake pipe nobody could resume it, so it ends and the first tap starts a reader afresh.
-- Stopped until Home asks: Home writes what to open before it continues a reader, so a continue from anyone
-- else (the daemon's sleep, which may catch a reader stopping itself) only stops it again.
local function exists(path) local f = io.open(path) if f then f:close() end return f ~= nil end
local function asked() return exists("/run/ereaderos/open") end
local function stop_until_asked(c, pid)
    while not asked() do c.kill(pid, 19) end -- asked first: a wake that came before the stop is never missed
end

function M.park()
    local c = C()
    if not M.wake_writer then return require("ui/uimanager"):quit(0) end
    c.setpgid(0, 0)
    require("ui/uimanager"):broadcastEvent(require("ui/event"):new("ReadingPaused"))
    stop_until_asked(c, c.getpid())
end

-- The book's settings and the global ones, flushed once; nil when storage refused them.
local function save(ui)
    if ui and ui.saveSettings then return ui:saveSettings() end
    return not G_reader_settings or G_reader_settings:flush()
end

function M.leave(menu)
    local UIManager, Event = require("ui/uimanager"), require("ui/event")
    M.leaving = true
    -- Kept warm only with a way back in: the wake pipe. Otherwise KOReader closes, saving, as it always did.
    if os.getenv("EREADEROS_WARM") ~= "1" or not M.wake_writer then return menu:exitOrRestart(function() UIManager:quit(88) end) end
    if menu.onCloseReaderMenu then menu:onCloseReaderMenu() elseif menu.onCloseFileManagerMenu then menu:onCloseFileManagerMenu() end
    M.hold(UIManager)
    UIManager:nextTick(function()
        local c, ui = C(), menu.ui
        local mine = c.getpid()
        UIManager:forceRePaint() -- the closed menu off the page, which the shell keeps
        M.away = true -- from here no touch is read and nothing is drawn
        c.setpgid(0, 0) -- only now out of the daemon's sleep and wake: the last frame was in its group
        local page = io.open("/run/ereaderos/page", "w") -- the book on screen, whose page the shell keeps
        if page then page:write(ui and ui.document and ui.document.file or "") page:close() end
        local f = io.open("/run/ereaderos/left", "w")
        if not f then -- no way to say it: close, saving, as before
            M.away = false
            c.setpgid(0, c.getpgid(c.getppid()))
            return menu:exitOrRestart(function() UIManager:quit(88) end)
        end
        local wrote = f:write(tostring(mine))
        if not (wrote and f:close()) then -- said in part, or not at all: the shell would wait for nothing
            os.remove("/run/ereaderos/left")
            M.away = false
            c.setpgid(0, c.getpgid(c.getppid()))
            return menu:exitOrRestart(function() UIManager:quit(88) end)
        end
        c.setpriority(0, 0, 19) -- the shell draws Home first
        UIManager:broadcastEvent(Event:new("ReadingPaused"))
        -- Saved before it stops; storage that refuses is asked again every 2 s, five times. Whatever happens
        -- the position stays in this process, and a close saves it again.
        -- Then the book's layout, saved as a close saves it (engine patch 0002), so the next opening finds it even
        -- after a power-off: in 100 ms steps at this lowest priority. Home asking for a book while it waits for
        -- this reader to stop (/run/ereaderos/hurry) ends it at once: the layout is saved again the next time.
        local doc = ui and ui.document and ui.document._document
        local function keep_layout()
            local more = doc and doc.updateCache and not asked() and not exists("/run/ereaderos/hurry") and doc:isCacheFileStale()
                and doc:updateCache(100) == false
            if more then return UIManager:scheduleIn(0, keep_layout) end
            stop_until_asked(c, mine) -- it goes on from here when the shell resumes it
        end
        local function settle(tries)
            if not save(ui) and tries > 0 then return UIManager:scheduleIn(2, function() settle(tries - 1) end) end
            local done = io.open("/run/ereaderos/saved.new", "w") -- Home reads the progress again
            if done then done:close() os.rename("/run/ereaderos/saved.new", "/run/ereaderos/saved") end
            keep_layout()
        end
        settle(5)
    end)
end

-- Back from Home: into the shell's group again, then the book asked for, or the same page drawn whole.
function M.resumed()
    local c, UIManager, Event = C(), require("ui/uimanager"), require("ui/event")
    c.setpgid(0, c.getpgid(c.getppid()))
    c.setpriority(0, 0, 0)
    local function take(path) local f = io.open(path) local text = f and f:read("*a") or "" if f then f:close() os.remove(path) end return text end
    local want, shown = take("/run/ereaderos/open"), take("/run/ereaderos/shown")
    if want == ":home" then -- locked at a wake: out of sight at once, to Home's PIN, the page never drawn
        M.away = true
        M.hold(UIManager)
        local ReaderUI, FileManager = require("apps/reader/readerui"), require("apps/filemanager/filemanager")
        local open = ReaderUI.instance or FileManager.instance
        if open and open.menu then return M.leave(open.menu) end
        return UIManager:quit(0)
    end
    if want ~= ":close" then -- one that only closes never touches the panel Home owns
        rawset(_G, "EREADEROS_SHOWN", true) -- the screen is this reader's now (patch 0018)
        -- Home set the panel's inversion as it wanted it; night mode puts it back before anything is drawn.
        local screen = require("device").screen
        if screen.night_mode then screen:setHWNightmode(true) end
    end
    M.leaving, M.away = false, want == ":close" -- one that closes stays out of sight
    UIManager:nextTick(function()
        local ReaderUI = require("apps/reader/readerui")
        local reading = ReaderUI.instance and ReaderUI.instance.document and ReaderUI.instance.document.file
        if want == ":close" then -- the shell ends it: a close as the menu's, which saves the book's layout too
            local FileManager = require("apps/filemanager/filemanager")
            local open = ReaderUI.instance or FileManager.instance
            if open then open:onClose() end
            require("device").screen.setHWNightmode = function() end -- exit would restore its start-up inversion over Home's
            return UIManager:quit(0)
        end
        if want ~= "" and want ~= reading then
            if ReaderUI.instance then ReaderUI.instance:switchDocument(want, true) else ReaderUI:showReader(want) end
        else
            UIManager:broadcastEvent(Event:new("ReadingResumed"))
            if shown ~= reading then UIManager:setDirty("all", "full")
            elseif not require("device").screen.night_mode then
                -- The shell showed this very page already, as this reader last drew it: it is drawn again in memory,
                -- for the taps that need what drawing works out, and refreshed only if it came out different (that
                -- refresh held the first touch 0.9 s on a PW4). In night mode the panel inverts what the shell
                -- inverted itself, so then the page is refreshed too.
                M.quiet = true
                -- Touch first; a second later the page is drawn whole and compared, so a picture that fell behind
                -- is put right without holding the first tap (drawing it at once cost 0.8 s on a PW4).
                UIManager:scheduleIn(1, function() if M.quiet then UIManager:setDirty("all") end end)
            end
            if reading then M.ready(reading) end
        end
    end)
end

return M
