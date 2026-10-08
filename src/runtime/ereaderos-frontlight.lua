-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Install before requiring Device so startup reads use the native backend.
local M = {}

function M.prepare(options)
    options = options or {}
    local platform = os.getenv("EREADEROS_PLATFORM")
    assert(platform == nil or platform == "" or platform == "pw4-native-v1",
        "unsupported ereaderOS platform")
    local native_platform = platform == "pw4-native-v1"
    if native_platform then
        assert(not package.loaded["device"]
            and not package.loaded["ereaderos/pw4-native-qualified"],
            "native device must be qualified before selection")
    end
    assert(require("version"):getCurrentRevision() == "v2026.07.1",
        "unsupported KOReader frontlight source version")
    local ffi = require("ffi")
    require("ffi/posix_h")
    local bit = require("bit")
    ffi.cdef[[static const unsigned O_NOFOLLOW = 131072;]]
    ffi.cdef[[
        struct ereaderos_frontlight_result {
            int code; int system_errno; int rollback_code; int rollback_errno;
            int outcome; int previous_raw; int requested_raw;
            int observed_raw; int observed_actual; int level;
        };
        struct ereaderos_device_profile {
            int stage; int system_errno; int model_code; int led_profile;
            int als_available; int cafl_available; int frontlight_level;
            int frontlight_raw; int frontlight_max;
        };
        struct ereaderos_device_mode {
            int stage; int system_errno; int bits_per_pixel; int grayscale;
            int xres; int yres; int rotate; int active_y8;
        };
        int ereaderos_frontlight_pw4_day_get(const char *, struct ereaderos_frontlight_result *);
        int ereaderos_frontlight_pw4_day_set(const char *, int, struct ereaderos_frontlight_result *);
        int ereaderos_device_profile_qualify(const char *, struct ereaderos_device_profile *);
        int ereaderos_device_profile_qualify_native(const char *, struct ereaderos_device_profile *);
        int ereaderos_device_profile_read_mode(int, struct ereaderos_device_mode *);
    ]]
    local native = ffi.load(options.library or "/usr/lib/ereaderos/libereaderos-frontlight.so")
    local root = options.sysfs_root
    local profile_trace = options.profile_trace
    local function trace(stage)
        if type(profile_trace) == "function" then pcall(profile_trace, stage) end
    end
    local profile_root = options.profile_root or "/"
    local profile = ffi.new("struct ereaderos_device_profile")
    trace("terminal_profile_native_begin")
    local profile_call_ok, profile_status = pcall(function()
        if native_platform then
            return native.ereaderos_device_profile_qualify_native(profile_root, profile)
        end
        return native.ereaderos_device_profile_qualify(profile_root, profile)
    end)
    trace("terminal_profile_native_end")
    assert(profile_call_ok and profile_status == 0 and profile.stage == 0
        and profile.model_code == 1 and profile.led_profile == 1
        and profile.als_available == 0 and profile.cafl_available == 0
        and profile.frontlight_max == 2047
        and profile.frontlight_level >= 0 and profile.frontlight_level <= 24
        and profile.frontlight_raw >= 0 and profile.frontlight_raw <= profile.frontlight_max,
        "native frontlight profile or active Y8 mode rejected")

    local C = ffi.C
    local framebuffer_path = options.framebuffer_path or "/dev/fb0"
    local mode = ffi.new("struct ereaderos_device_mode")
    trace("terminal_profile_mode_begin")
    -- Guard the live effective framebuffer mode; the saved vendor preference
    -- is mutable and is not read or claimed equivalent here.
    local framebuffer_fd = C.open(framebuffer_path,
        bit.bor(C.O_RDONLY, C.O_CLOEXEC, C.O_NOFOLLOW))
    if framebuffer_fd < 0 then
        trace("terminal_profile_mode_end")
        error("native frontlight profile or active Y8 mode rejected")
    end
    local mode_call_ok, mode_status = pcall(function()
        return native.ereaderos_device_profile_read_mode(framebuffer_fd, mode)
    end)
    local close_status = C.close(framebuffer_fd)
    local close_errno = close_status ~= 0 and ffi.errno() or 0
    trace("terminal_profile_mode_end")
    assert(mode_call_ok and mode_status == 0 and mode.stage == 0
        and mode.active_y8 == 1 and mode.bits_per_pixel == 8 and mode.grayscale == 1
        and mode.xres == 1072 and mode.yres == 1448
        and mode.rotate >= 0 and mode.rotate <= 3
        and close_status == 0,
        "native frontlight profile or active Y8 mode rejected (mode stage "
            .. tonumber(mode.stage) .. ", errno " .. tonumber(mode.system_errno)
            .. ", close errno " .. tonumber(close_errno) .. ")")
    local PowerD = require("device/kindle/powerd")
    assert(not PowerD.ereaderos_frontlight_prepared, "frontlight adapter already prepared")
    for _, name in ipairs({"init", "frontlightIntensityHW", "isFrontlightOnHW",
            "setIntensityHW", "setIntensity", "turnOffFrontlightHW",
            "turnOnFrontlightHW", "turnOffFrontlight", "turnOnFrontlight",
            "normalizeIntensity", "stateChanged", "afterResume"}) do
        assert(type(PowerD[name]) == "function", "KOReader frontlight contract changed: " .. name)
    end
    local logger = require("logger")
    local original_init = PowerD.init
    local function guard(self)
        assert(self.device.model == "KindlePaperWhite4"
            and self.device:hasFrontlight() and self.device:canTurnFrontlightOff()
            and not self.device:hasNaturalLight()
            and self.fl_min == 0 and self.fl_max == 24,
            "unsupported native frontlight model or range")
        assert(type(self.fl_intensity_files) == "table"
            and #self.fl_intensity_files == 1
            and self.fl_intensity_files[1] == "/sys/class/backlight/bl/brightness",
            "PW4 frontlight interface paths changed")
    end
    local function valid(level)
        return type(level) == "number" and level == level
            and level ~= math.huge and level ~= -math.huge
            and level == math.floor(level)
    end
    local function report(self, result)
        local unknown = result.outcome == 3 or result.level < 0
            or result.observed_raw < 0 or result.observed_raw ~= result.observed_actual
        local differs = not unknown and result.level ~= self:frontlightIntensity()
        self.ereaderos_frontlight_uncertain = unknown or differs
        local message = unknown and "Brightness update failed. Hardware state is uncertain."
            or differs and "Brightness update failed. Hardware differs from the saved setting."
            or "Brightness update failed."
        message = message .. " Code " .. tonumber(result.code)
            .. ", errno " .. tonumber(result.system_errno)
            .. ", rollback " .. tonumber(result.rollback_code)
            .. ", rollback errno " .. tonumber(result.rollback_errno) .. "."
        self.ereaderos_frontlight_error = message
        logger.err(message)
        local ui = package.loaded["ui/uimanager"]
        if ui and type(ui.show) == "function" then
            local ok, InfoMessage = pcall(require, "ui/widget/infomessage")
            if ok then ui:show(InfoMessage:new{text = message}) end
        end
        return false, message
    end
    local function write(self, level)
        guard(self)
        local result = ffi.new("struct ereaderos_frontlight_result")
        if native.ereaderos_frontlight_pw4_day_set(root, level, result) ~= 0 then
            return report(self, result)
        end
        assert(result.code == 0 and (result.outcome == 0 or result.outcome == 1)
            and result.level == level, "native frontlight success contract changed")
        self.ereaderos_frontlight_uncertain = false
        self.ereaderos_frontlight_error = nil
        return true
    end
    PowerD.init = function(self)
        guard(self)
        original_init(self)
    end
    PowerD.frontlightIntensityHW = function(self)
        guard(self)
        local result = ffi.new("struct ereaderos_frontlight_result")
        assert(native.ereaderos_frontlight_pw4_day_get(root, result) == 0
            and result.code == 0 and result.level >= 0 and result.level <= 24,
            "native frontlight read failed")
        return tonumber(result.level)
    end
    PowerD.isFrontlightOnHW = function(self)
        return self:frontlightIntensityHW() > self.fl_min
    end
    PowerD.setIntensityHW = function(self, intensity)
        if not valid(intensity) or intensity < 0 or intensity > 24 then
            return false, "invalid native brightness level"
        end
        local ok, err = write(self, intensity)
        if not ok then return false, err end
        self.is_fl_on = intensity > 0
        return true
    end
    PowerD.setIntensity = function(self, intensity, no_broadcast)
        guard(self)
        if not valid(intensity) then return false, "invalid brightness level" end
        if intensity == self:frontlightIntensity() and not self.ereaderos_frontlight_uncertain then
            return false
        end
        local level = self:normalizeIntensity(intensity)
        local ok, err = self:setIntensityHW(level)
        if not ok then return false, err end
        self.fl_intensity = level
        if not no_broadcast then self:stateChanged() end
        return true
    end
    PowerD.turnOffFrontlightHW = function(self)
        local ok, err = self:setIntensityHW(0)
        if not ok then return false, err end
        return false -- Public API owns notification callbacks.
    end
    PowerD.turnOnFrontlightHW = function(self)
        local level = self.fl_intensity == 0 and 1 or self.fl_intensity
        local changed = level ~= self:frontlightIntensity()
        -- Resume must correct hardware drift even if the cache already matches.
        local ok, err = self:setIntensityHW(level)
        if not ok then return false, err end
        self.fl_intensity = level
        if changed then self:stateChanged() end
        return false
    end
    PowerD.turnOffFrontlight = function(self, done_callback)
        guard(self)
        if self:isFrontlightOff() and not self.ereaderos_frontlight_uncertain then return false end
        local _, err = self:turnOffFrontlightHW()
        if err then return false, err end
        self:stateChanged()
        if done_callback then done_callback() end
        return true
    end
    PowerD.turnOnFrontlight = function(self, done_callback)
        guard(self)
        if self:isFrontlightOn() and not self.ereaderos_frontlight_uncertain then return false end
        local _, err = self:turnOnFrontlightHW()
        if err then return false, err end
        self:stateChanged()
        if done_callback then done_callback() end
        return true
    end
    PowerD.ereaderos_frontlight_prepared = true
    if native_platform then
        package.loaded["ereaderos/pw4-native-qualified"] = true
    end
    return true
end

return M
