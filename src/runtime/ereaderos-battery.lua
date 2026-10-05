-- SPDX-License-Identifier: AGPL-3.0-or-later
-- PW4 battery reads use the kernel paths already supported by KOReader.
-- Frontlight, wake timers and suspend retain their separate power owner.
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
    return powerd
end

return M
