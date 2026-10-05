-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Execute the bundled reader with the PW4 input recovery adapter. The original
-- reader source and the user's KOReader installation remain unchanged.
local function read(path)
    local file, err = io.open(path, "r")
    assert(file, err)
    local value = file:read("*a")
    file:close()
    return value
end

local revision = read("/opt/koreader/git-rev"):match("([^\r\n]+)")
assert(revision == "v2026.07.1", "unsupported KOReader reader source version")
local source = read("/opt/koreader/reader.lua")
local marker = 'local Device = require("device")'
local pattern = marker:gsub("([%(%)%.%%%+%-%*%?%[%]%^%$])", "%%%1")
local replacement = [[dofile("/usr/share/ereaderos/ereaderos-frontlight.lua").prepare()
]] .. marker .. [[
local ereaderos_guard, ereaderos_guard_error =
    dofile("/usr/share/ereaderos/ereaderos-touchguard.lua").install(Device)
if not ereaderos_guard or ereaderos_guard_error then
    error("reader touch recovery unavailable: " .. tostring(ereaderos_guard_error))
end
dofile("/usr/share/ereaderos/ereaderos-battery.lua").install(Device)
]]
local count
source, count = source:gsub(pattern, replacement)
assert(count == 1, "reader Device initialization marker changed")
local font_marker = 'local fontmap = G_reader_settings:readSetting("fontmap")'
local font_pattern = font_marker:gsub("([%(%)%.%%%+%-%*%?%[%]%^%$])", "%%%1")
source, count = source:gsub(font_pattern,
    'dofile("/usr/share/ereaderos/ereaderos-font.lua").apply()\n' .. font_marker)
assert(count == 1, "reader interface font initialization marker changed")
-- loadstring does not process the script interpreter line as loadfile does.
-- Retain its newline so source diagnostics keep their original line numbers.
source = source:gsub("^#![^\n]*", "")
local chunk, err = loadstring(source, "@/opt/koreader/reader.lua")
assert(chunk, err)
return chunk()
