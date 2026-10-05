-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Collect the pinned reader's checked persistence receipts during one save.
local M = {}

function M.capture(ui)
    local LuaSettings = require("luasettings")
    local DocSettings = require("docsettings")
    local util = require("util")
    local replacements, first_error = {}, nil
    local fallback_depth, global_seen = 0, false
    local function failed(err)
        if not first_error then
            first_error = tostring(err or "settings persistence failed"):sub(1, 512)
        end
    end
    local function pack(...) return {n = select("#", ...), ...} end
    local function wrap(object, name, is_fallback, is_settings)
        local original = assert(object[name], "missing checked save method: " .. name)
        local wrapper = function(...)
            local args = pack(...)
            if is_settings and args[1] == G_reader_settings then global_seen = true end
            if is_fallback then fallback_depth = fallback_depth + 1 end
            local ok, result = xpcall(function()
                return pack(original(unpack(args, 1, args.n)))
            end, debug.traceback)
            if is_fallback then fallback_depth = fallback_depth - 1 end
            if not ok then error(result, 0) end
            -- No-file LuaSettings objects intentionally live only in memory.
            if not result[1] and not (is_settings and not args[1].file) then
                failed(result[2] or (name .. " failed"))
            end
            return unpack(result, 1, result.n)
        end
        replacements[#replacements + 1] = {object, name, original, wrapper}
        object[name] = wrapper
    end
    local ok, err = xpcall(function()
        assert(G_reader_settings and G_reader_settings.file,
            "persistent global reader settings unavailable")
        wrap(LuaSettings, "flush", false, true)
        wrap(DocSettings, "flush", true, false)
        wrap(DocSettings, "flushCustomMetadata", true, false)
        wrap(DocSettings, "saveSettingsArcFile", false, false)
        local original = util.writeToFile
        local wrapper = function(...)
            local result = pack(original(...))
            -- A sidecar may legitimately fail before a successful fallback.
            -- Its enclosing checked method reports the final outcome.
            if not result[1] and fallback_depth == 0 then failed(result[2]) end
            return unpack(result, 1, result.n)
        end
        replacements[#replacements + 1] = {util, "writeToFile", original, wrapper}
        util.writeToFile = wrapper
        ui:flushSettings()
    end, debug.traceback)
    if not ok then failed(err) end
    -- A plugin exception must not skip the global settings save. Retain the
    -- original error and report failure even when this remaining save works.
    if not global_seen and G_reader_settings and G_reader_settings.file then
        local global_ok, global_error = xpcall(function()
            local result, save_error = G_reader_settings:flush()
            if not result then failed(save_error) end
        end, debug.traceback)
        if not global_ok then failed(global_error) end
    end
    for i = #replacements, 1, -1 do
        local entry = replacements[i]
        entry[1][entry[2]] = entry[3]
    end
    if first_error then return nil, first_error end
    return true
end

return M
