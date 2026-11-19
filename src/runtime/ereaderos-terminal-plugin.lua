-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Literal, fail-closed adaptation of KOReader v2026.07.1's terminal plugin.

local M = {}

-- The standalone app owns its shell; closing it must return to Home.
local upstream_close = [[                UIManager:show(MultiConfirmBox:new{
                    text = _("You can close the terminal, but leave the shell open for further commands or quit it now."),
                    choice1_text = _("Close"),
                    choice1_callback = function()
                        self.history = self.input_dialog:getInputText()
                        -- trim trialing spaces and newlines
                        while self.history:sub(#self.history, #self.history) == "\n"
                            or self.history:sub(#self.history, #self.history) == " " do
                            self.history = self.history:sub(1, #self.history - 1)
                        end

                        UIManager:unschedule(Terminal.refresh)
                        UIManager:close(self.input_dialog)
                        if self.touchmenu_instance then
                            self.touchmenu_instance:updateItems()
                        end
                    end,
                    choice2_text = _("Quit"),
                    choice2_callback = function()
                        self.history = ""
                        self:killShell()
                        UIManager:unschedule(Terminal.refresh)
                        UIManager:close(self.input_dialog)
                        if self.touchmenu_instance then
                            self.touchmenu_instance:updateItems()
                        end
                    end,
                })]]

local function replace_all(source, old, new)
    local parts = {}
    local start = 1
    local count = 0
    while true do
        local first, last = source:find(old, start, true)
        if not first then break end
        parts[#parts + 1] = source:sub(start, first - 1)
        parts[#parts + 1] = new
        start = last + 1
        count = count + 1
    end
    parts[#parts + 1] = source:sub(start)
    return table.concat(parts), count
end

local function has_count(source, marker, expected)
    local count = 0
    local start = 1
    while true do
        local first, last = source:find(marker, start, true)
        if not first then break end
        count = count + 1
        start = last + 1
    end
    return count == expected
end

function M.transform(source)
    if type(source) ~= "string" then
        return nil, "terminal plugin source must be a string"
    end

    local required = {
        { "function Terminal:spawnShell(cols, rows)", 1 },
        { "if C.grantpt(self.ptmx) ~= 0 then", 1 },
        { "if C.unlockpt(self.ptmx) ~= 0 then", 1 },
        { "local ptsname = C.ptsname(self.ptmx)", 1 },
        { "C.close(self.ptmx)\n        return false", 3 },
        { 'local profile_file = "./plugins/terminal.koplugin/profile"', 1 },
        { 'local Dispatcher = require("dispatcher")', 1 },
        { "self:onDispatcherRegisterActions()", 1 },
        { "function Terminal:onDispatcherRegisterActions()", 1 },
        { "Dispatcher:registerAction(", 1 },
        { upstream_close, 1 },
    }
    for _, item in ipairs(required) do
        if not has_count(source, item[1], item[2]) then
            return nil, "terminal plugin marker count changed: " .. item[1]
        end
    end

    local replacements = {
        {
            upstream_close,
            "                self:killShell()\n" ..
                "                UIManager:close(self.input_dialog)",
            1,
        },
        {
            "C.close(self.ptmx)\n        return false",
            "C.close(self.ptmx)\n        self.ptmx = -1\n        return false",
            3,
        },
        {
            'local profile_file = "./plugins/terminal.koplugin/profile"',
            'local profile_file = "/usr/share/ereaderos/ereaderos-terminal.profile"',
            1,
        },
        { 'local Dispatcher = require("dispatcher")\n', "", 1 },
        {
            "    self:onDispatcherRegisterActions()",
            "    if self.register_dispatcher ~= false then\n" ..
                "        self:onDispatcherRegisterActions()\n" ..
                "    end",
            1,
        },
        {
            "    Dispatcher:registerAction(",
            '    require("dispatcher"):registerAction(',
            1,
        },
    }

    local patched = source
    for _, item in ipairs(replacements) do
        local count
        patched, count = replace_all(patched, item[1], item[2])
        if count ~= item[3] then
            return nil, "terminal plugin replacement count changed: " .. item[1]
        end
    end
    return patched
end

return M
