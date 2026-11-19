-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Native PW4 capabilities for KOReader: battery reads through the kernel paths
-- KOReader already knows, no Wi-Fi yet, and power actions through ereaderosd,
-- which also owns the power key and sleep.
local M = {}

function M.install(Device)
    assert(require("version"):getCurrentRevision() == "v2026.07.1",
        "unsupported KOReader battery source version")
    assert(Device.model == "KindlePaperWhite4", "unsupported battery device")
    local powerd = assert(Device.powerd, "missing battery interface")
    local root = "/sys/class/power_supply/bd71827_bat/"
    assert(powerd.batt_capacity_file == root .. "capacity"
        and powerd.is_charging_file == root .. "charging"
        and powerd.batt_status_file == root .. "status",
        "PW4 battery interface paths changed")
    assert(type(powerd.read_int_file) == "function"
        and type(powerd.read_str_file) == "function"
        and type(powerd.invalidateCapacityCache) == "function",
        "KOReader battery reader contract changed")

    -- Preserve KOReader's sysfs fallback conventions: unreadable/malformed
    -- numbers become zero; only 1 is charging and only "Full" is charged.
    powerd.getCapacityHW = function(self)
        return self:read_int_file(self.batt_capacity_file)
    end
    powerd.isChargingHW = function(self)
        return self:read_int_file(self.is_charging_file) == 1
    end
    powerd.isChargedHW = function(self)
        return self:read_str_file(self.batt_status_file) == "Full"
    end
    powerd:invalidateCapacityCache()
    -- Amazon's powerd is absent: ereaderosd owns idle sleep. Without this,
    -- each reset forks a shell to run a missing lipc-set-prop.
    powerd.resetT1Timeout = function() end

    local function no() return false end
    local function yes() return true end
    Device.hasWifiToggle = no
    Device.hasWifiManager = no
    Device.canPowerOff = yes
    Device.canReboot = yes
    Device.powerOff = function() os.execute("/usr/bin/ereaderosctl poweroff") end
    Device.reboot = function() os.execute("/usr/bin/ereaderosctl reboot") end
    return powerd
end

return M
