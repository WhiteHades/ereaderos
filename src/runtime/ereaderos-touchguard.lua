-- SPDX-License-Identifier: GPL-3.0-or-later
-- Recover KOReader's touch cache around evdev inhibition on the PW4 Goodix panel.
local M = {}
local ffi = require("ffi")
local C = ffi.C

local MODEL = "KindlePaperWhite4"
local DEVICE_NAME = "goodix-ts"
local MODERN_DEVICE_NAME = "Goodix Capacitive TouchScreen"
local DEVICE_PATH = "/dev/input/event2"
local SLOT_COUNT = 16
local X_MIN, X_MAX, Y_MIN, Y_MAX = 0, 1072, 0, 1448
local SOURCE_VERSION = "v2026.07.1"

-- linux/input.h uses the asm-generic ioctl encoding on the PW4 ARM ABI.
local function ioc(dir, kind, nr, size)
    return bit.bor(bit.lshift(dir, 30), bit.lshift(size, 16), bit.lshift(kind, 8), nr)
end
local function ior(kind, nr, size) return ioc(2, kind, nr, size) end
local function evio_name(size) return ior(string.byte("E"), 0x06, size) end
local function evio_abs(code) return ior(string.byte("E"), 0x40 + code, 24) end
local function evio_slots(size) return ior(string.byte("E"), 0x0a, size) end

ffi.cdef[[
struct ereaderos_input_absinfo { int value; int minimum; int maximum; int fuzz; int flat; int resolution; };
]]

local function nativeBackend()
    local O_RDONLY = tonumber(C.O_RDONLY)
    local O_NONBLOCK = tonumber(C.O_NONBLOCK)
    local O_CLOEXEC = tonumber(C.O_CLOEXEC)
    return {
        open = function(_, path) return C.open(path, bit.bor(O_RDONLY, O_NONBLOCK, O_CLOEXEC)) end,
        close = function(_, fd) return C.close(fd) == 0 end,
        -- EVIOCGNAME returns the copied byte count; other input queries return
        -- zero. Every nonnegative result is success under Linux's ioctl ABI.
        ioctl = function(_, fd, request, data) return C.ioctl(fd, request, data) >= 0 end,
        alloc = function(_, ctype, n)
            if n then return ffi.new(ctype, n) end
            return ffi.new(ctype)
        end,
        string = function(_, ptr, n) return ffi.string(ptr, n) end,
        sizeof = function(_, ctype) return ffi.sizeof(ctype) end,
    }
end

local function sourceIsSupported(input)
    -- These exact methods and cached-field names are the v2026.07.1 API this
    -- adapter wraps. Refuse unknown implementations rather than leave a partial hook.
    local info = debug.getinfo(input.resetState, "S")
    if not info or not info.source or info.source:sub(1, 1) ~= "@" then return false end
    local input_path = info.source:sub(2)
    local root = input_path:match("^(.*)/frontend/device/input%.lua$")
    if not root and input_path == "frontend/device/input.lua" then root = "." end
    if not root then return false end
    local revision_file = io.open(root .. "/git-rev", "r")
    if not revision_file then return false end
    local revision = revision_file:read("*line")
    revision_file:close()
    if revision ~= SOURCE_VERSION then return false end
    local f = io.open(input_path, "r")
    if not f then return false end
    local source = f:read("*a")
    f:close()
    return source:find("function Input:resetState()", 1, true) ~= nil
        and source:find("function Input:inhibitInput(toggle)", 1, true) ~= nil
        and source:find("self.gesture_detector:feedEvent(self.MTSlots)", 1, true) ~= nil
        and source:find("self.handleTouchEv = self.voidEv", 1, true) ~= nil
end

local Guard = {}
Guard.__index = Guard

function Guard:snapshot()
    local fd = self.backend:open(DEVICE_PATH)
    if type(fd) ~= "number" or fd < 0 then return nil, "open failed" end
    local ok, result = xpcall(function()
        local name = self.backend:alloc("char[128]")
        assert(self.backend:ioctl(fd, evio_name(128), name), "EVIOCGNAME failed")
        local device_name = self.backend:string(name, 128):match("^[^%z]*")
        assert(device_name == DEVICE_NAME or device_name == MODERN_DEVICE_NAME, "unexpected touch device")

        local abs = self.backend:alloc("struct ereaderos_input_absinfo[1]")
        assert(self.backend:ioctl(fd, evio_abs(47), abs), "EVIOCGABS slot failed")
        local first, last, current = abs[0].minimum, abs[0].maximum, abs[0].value
        local slot_count = last + 1
        assert(first == 0 and ((device_name == DEVICE_NAME and slot_count == SLOT_COUNT) or
            (device_name == MODERN_DEVICE_NAME and slot_count >= 1 and slot_count <= 10)),
            "unexpected slot range")
        assert(current >= first and current <= last, "invalid current slot")
        assert(self.backend:ioctl(fd, evio_abs(53), abs), "EVIOCGABS x failed")
        assert(abs[0].minimum == X_MIN and abs[0].maximum == X_MAX, "unexpected x range")
        assert(self.backend:ioctl(fd, evio_abs(54), abs), "EVIOCGABS y failed")
        assert(abs[0].minimum == Y_MIN and abs[0].maximum == Y_MAX, "unexpected y range")

        local function mt(code)
            local values = self.backend:alloc("int[?]", slot_count + 1)
            values[0] = code
            assert(self.backend:ioctl(fd, evio_slots(self.backend:sizeof(values)), values), "EVIOCGMTSLOTS failed")
            local result = {}
            for slot = 0, slot_count - 1 do result[slot] = tonumber(values[slot + 1]) end
            return result
        end
        local snapshot = {slot=current, slot_count=slot_count, ids=mt(57), xs=mt(53), ys=mt(54)}
        for slot = 0, slot_count - 1 do
            local x, y = snapshot.xs[slot], snapshot.ys[slot]
            if snapshot.ids[slot] >= 0 then
                assert(x >= X_MIN and x <= X_MAX and y >= Y_MIN and y <= Y_MAX,
                    "active slot has invalid coordinates")
            end
        end
        return snapshot
    end, debug.traceback)
    local close_called, close_ok = pcall(self.backend.close, self.backend, fd)
    if not close_called or not close_ok then return nil, "close failed" end
    if not ok then return nil, result end
    return result
end

function Guard:installCache(snapshot)
    local input = self.input
    input:newFrame()
    self.slot_count = snapshot.slot_count
    input.cur_slot = snapshot.slot
    input.ev_slots = {}
    self.suppressed = {}
    for slot = 0, self.slot_count - 1 do
        local id = snapshot.ids[slot]
        local x, y = snapshot.xs[slot], snapshot.ys[slot]
        local cache = {slot=slot, id=id, x=x, y=y}
        input.ev_slots[slot] = cache
        if id >= 0 then self.suppressed[slot] = id end
    end
    -- Keep slot zero available for the packaged single-touch protocol.
    input.ev_slots[input.main_finger_slot] = input.ev_slots[input.main_finger_slot] or
        {slot=input.main_finger_slot, id=-1}
end

function Guard:refresh(already_reset)
    local snapshot, err = self:snapshot()
    if not snapshot then
        self.quarantined = true
        if self.error ~= err then
            io.stderr:write("ereaderos-touchguard: input quarantined: ", tostring(err), "\n")
        end
        self.error = err
        -- Remove any contact callbacks that could outlive the failed snapshot.
        if not already_reset then self.original_reset(self.input) end
        return nil, err
    end
    -- A resnapshot starts a new gesture epoch, including duplicate restore calls.
    if not already_reset then self.original_reset(self.input) end
    self:installCache(snapshot)
    self.quarantined = false
    self.error = nil
    return true
end

function Guard:feedEvent(tevs)
    if self.quarantined or self.inhibited then return {} end
    local fresh = {}
    local detector = self.input.gesture_detector
    for _, tev in ipairs(tevs) do
        local slot, id = tonumber(tev.slot), tonumber(tev.id)
        local slot_valid = slot and slot >= 0 and slot < self.slot_count and slot % 1 == 0
        if slot_valid and id then
            local held_id = self.suppressed[slot]
            if held_id ~= nil then
                if id ~= held_id then
                    self.suppressed[slot] = nil
                    if id >= 0 and tev.x and tev.y and
                       tev.x >= X_MIN and tev.x <= X_MAX and tev.y >= Y_MIN and tev.y <= Y_MAX then
                        fresh[#fresh + 1] = tev
                    end
                end
            elseif id == -1 or id >= 0 then
                local coords_valid = type(tev.x) == "number" and type(tev.y) == "number" and
                    tev.x >= X_MIN and tev.x <= X_MAX and tev.y >= Y_MIN and tev.y <= Y_MAX
                if coords_valid then
                    fresh[#fresh + 1] = tev
                else
                    local contact = detector:getContact(slot)
                    if contact then detector:dropContact(contact) end
                end
            else
                local contact = detector:getContact(slot)
                if contact then detector:dropContact(contact) end
            end
        else
            local contact = slot_valid and detector:getContact(slot)
            if contact then detector:dropContact(contact) end
        end
    end
    return self.original_feed(detector, fresh)
end

function Guard:handle(ev)
    local input = self.input
    if ev.type == self.EV_ABS and ev.code == self.ABS_MT_SLOT and
       (ev.value < 0 or ev.value >= self.slot_count) then
        self.quarantined = true
        self.original_reset(input)
        return
    end
    if ev.type == self.EV_SYN and ev.code == self.SYN_DROPPED then
        self.quarantined = true
        -- Drop contacts and their timers immediately, but defer cache recovery
        -- until the matching report has made kernel state coherent again.
        self.original_reset(input)
        return
    end
    if self.quarantined then
        if ev.type == self.EV_SYN and ev.code == self.SYN_REPORT then
            self:refresh(true)
        end
        return
    end
    return self.original_touch(input, ev)
end

local function install(device, input, backend)
    if not device or device.model ~= MODEL then return nil, "unsupported model" end
    input = input or device.input
    if not input or input.device ~= device then return nil, "input not initialized" end
    if device.touch_dev ~= DEVICE_PATH then return nil, "unexpected touch path" end
    if not sourceIsSupported(input) then return nil, "unsupported KOReader input source" end
    if input._ereaderos_touchguard then return input._ereaderos_touchguard end

    local ffi_input = require("ffi/linux_input_h")
    local guard = setmetatable({
        input=input, backend=backend or nativeBackend(), inhibited=false, quarantined=true, slot_count=0,
        suppressed={}, original_touch=input.handleTouchEv,
        original_reset=input.resetState, original_inhibit=input.inhibitInput,
        original_feed=input.gesture_detector.feedEvent,
        EV_SYN=tonumber(C.EV_SYN), EV_ABS=tonumber(C.EV_ABS),
        SYN_REPORT=tonumber(C.SYN_REPORT), SYN_DROPPED=tonumber(C.SYN_DROPPED),
        ABS_MT_SLOT=tonumber(C.ABS_MT_SLOT),
    }, Guard)
    -- Linux input constants are sourced from KOReader's generated Linux header;
    -- ioctls above are constructed from the Linux _IOC ABI encoding.
    assert(ffi_input, "KOReader Linux input constants unavailable")

    input.gesture_detector.feedEvent = function(detector, tevs) return guard:feedEvent(tevs) end
    input.handleTouchEv = function(_, ev) return guard:handle(ev) end
    input.resetState = function(self)
        local result = guard.original_reset(self)
        guard:refresh(true)
        return result
    end
    input.inhibitInput = function(self, toggle)
        local result = guard.original_inhibit(self, toggle)
        guard.inhibited = not not toggle
        -- Upstream switches to voidEv on entry. Keep the original parser so the
        -- cache follows touch axes while feedEvent suppresses every gesture.
        self.handleTouchEv = function(_, ev) return guard:handle(ev) end
        if not toggle then guard:refresh() end
        return result
    end
    input._ereaderos_touchguard = guard
    local ok, err = guard:refresh()
    if not ok then return guard, err end
    return guard
end

function M.install(Device)
    if not Device then return nil, "device unavailable" end
    return install(Device, Device.input)
end

-- Test seam: keeps the production path on native syscalls while allowing ioctl
-- behavior and descriptor cleanup to be exercised without hardware.
M._install = install
M._abi = {ioc=ioc, evio_name=evio_name, evio_abs=evio_abs, evio_slots=evio_slots}
return M
