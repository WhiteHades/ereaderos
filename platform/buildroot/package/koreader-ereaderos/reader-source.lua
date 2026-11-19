-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Build-time reader adaptation; recipe checks upstream source identity.
local M = {}
local function replaceOnce(source, before, after, label)
    local function count(text, marker)
        local total, position = 0, 1
        while true do
            position = text:find(marker, position, true)
            if not position then return total end
            total, position = total + 1, position + #marker
        end
    end
    local before_count, after_count = count(source, before), count(source, after)
    local replacement_before_count = count(after, before)
    assert((before_count == 1 and after_count == 0) or
        (after_count == 1 and before_count == replacement_before_count),
        label .. " marker changed")
    if after_count == 1 then return source end
    local position = assert(source:find(before, 1, true))
    return source:sub(1, position - 1) .. after .. source:sub(position + #before)
end
function M.transform(source)
    assert(type(source) == "string", "reader source must be a string")
    local settings_marker = [[G_reader_settings = require("luasettings"):open(
    DataStorage:getDataDir().."/settings.reader.lua")]]
    local settings_pattern = settings_marker:gsub("([%(%)%.%%%+%-%*%?%[%]%^%$])", "%%%1")
    local settings_count
    source, settings_count = source:gsub(settings_pattern, settings_marker .. [[
dofile("/usr/share/ereaderos/ereaderos-reading-state.lua").install(G_reader_settings)
]])
    assert(settings_count == 1, "reader settings initialization marker changed")
    local marker = 'local Device = require("device")'
    local pattern = marker:gsub("([%(%)%.%%%+%-%*%?%[%]%^%$])", "%%%1")
    local replacement = [[dofile("/usr/share/ereaderos/ereaderos-frontlight.lua").prepare()
]] .. marker .. [[
local ereaderos_guard, ereaderos_guard_error =
    dofile("/usr/share/ereaderos/ereaderos-touchguard.lua").install(Device)
if not ereaderos_guard or ereaderos_guard_error then
    error("reader touch recovery unavailable: " .. tostring(ereaderos_guard_error))
end
dofile("/usr/share/ereaderos/ereaderos-device.lua").install(Device)
]]
    local count
    source, count = source:gsub(pattern, replacement)
    assert(count == 1, "reader Device initialization marker changed")
    local font_marker = 'local fontmap = G_reader_settings:readSetting("fontmap")'
    local font_pattern = font_marker:gsub("([%(%)%.%%%+%-%*%?%[%]%^%$])", "%%%1")
    source, count = source:gsub(font_pattern,
        'dofile("/usr/share/ereaderos/ereaderos-font.lua").apply()\n' .. font_marker)
    assert(count == 1, "reader interface font initialization marker changed")
    source = source:gsub("^#![^\n]*", "")
    return source
end
function M.transformReaderUI(source)
    assert(type(source) == "string", "ReaderUI source must be a string")
    local marker = "\nreturn ReaderUI\n"
    local hook = '\ndofile("/usr/share/ereaderos/ereaderos-reading-state.lua").installReader(ReaderUI)'
    local _, count = source:gsub("\nreturn ReaderUI\n", "")
    assert(count == 1 and source:sub(-#marker) == marker, "ReaderUI final return marker changed")
    -- Packaging can be replayed against an already adapted owned tree.
    if source:sub(-#(hook .. marker)) == hook .. marker then return source end
    assert(not source:find(hook, 1, true), "ReaderUI hook already occupies another location")
    return source:sub(1, #source - #marker) .. hook .. marker
end
function M.transformBookInfoManager(source)
    assert(type(source) == "string", "BookInfoManager source must be a string")
    local notice = 'UIManager:show(InfoMessage:new{text =_("Book info cache database updated."), timeout = 3 })'
    return replaceOnce(source, notice, 'logger.info("Book info cache database updated.")',
        "BookInfoManager migration notice")
end
function M.transformAppMenu(source)
    assert(type(source) == "string", "app menu source must be a string")
    local marker = "            show_parent = menu_container,\n            not_shown = do_not_show,"
    local replacement = marker .. "\n" .. [[
            ereaderos_home_callback = package.loaded["ereaderos/pw4-native-qualified"] == true and function()
                self:exitOrRestart(function() UIManager:quit(88) end)
            end or nil,]]
    return replaceOnce(source, marker, replacement, "TouchMenu app menu constructor")
end
function M.transformTouchMenu(source)
    assert(type(source) == "string", "TouchMenu source must be a string")
    local constructor = "    self.item_width = self.width - self.padding*2"
    local with_button = constructor .. "\n" .. [[
    if self.ereaderos_home_callback then
        self.ereaderos_home_button = Button:new{
            text = _("ereaderOS Home"),
            callback = self.ereaderos_home_callback,
            width = self.item_width,
            height = self.item_height,
            bordersize = 0,
            show_parent = self.show_parent,
        }
    end]]
    source = replaceOnce(source, constructor, with_button, "TouchMenu home button constructor")
    local available_height = "    local items_height = menu_height - self.bar:getSize().h - self.footer_top_margin:getSize().h - self.footer:getSize().h"
    local adjusted_height = available_height .. "\n    if self.ereaderos_home_button then items_height = items_height - self.ereaderos_home_button:getSize().h end"
    source = replaceOnce(source, available_height, adjusted_height, "TouchMenu pagination height")
    local rows = [[    table.insert(self.item_group, self.bar)
    table.insert(self.layout, self.bar.icon_widgets) -- for the focusmanager]]
    local rows_with_button = rows .. "\n" .. [[
    if self.ereaderos_home_button then
        table.insert(self.item_group, self.ereaderos_home_button)
        table.insert(self.layout, {[self.cur_tab] = self.ereaderos_home_button})
    end]]
    return replaceOnce(source, rows, rows_with_button, "TouchMenu item rows")
end
return M
