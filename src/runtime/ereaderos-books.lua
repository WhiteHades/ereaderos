-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Changes what readers keep about books, with KOReader's own code, so every
-- field it knows and the place the owner chose for its files stay as they are.
--   mark FILE STATUS | collect NAME FILE yes|no | add NAME | remove NAME
require("setupkoenv")
G_defaults = require("luadefaults"):open()
local DataStorage, LuaSettings = require("datastorage"), require("luasettings")
G_reader_settings = LuaSettings:open(DataStorage:getDataDir() .. "/settings.reader.lua")
local lfs = require("libs/libkoreader-lfs")
local verb, name, file, want = unpack(arg)
-- A file that cannot be read must never be replaced by one without its content.
local function readable(path) return not path or lfs.attributes(path, "mode") == nil or pcall(dofile, path) end
local function check(ok) if not ok then os.exit(1) end end

if verb == "mark" then
    local DocSettings = require("docsettings")
    check(readable(DocSettings:findSidecarFile(name)))
    local settings = DocSettings:open(name)
    local summary = settings:readSetting("summary", {})
    summary.status, summary.modified = file, os.date("%Y-%m-%d")
    check(settings:flush(nil, true)) -- only the mark: custom covers stay where they are
    os.exit(0)
end
local path = DataStorage:getSettingsDir() .. "/collection.lua"
check(readable(path))
local collections = LuaSettings:open(path)
local data, last = collections.data, 0
local function place(t) last = math.max(last, t.order or 0) end
if verb == "add" then
    check(data[name] == nil)
    for _, c in pairs(data) do place(c.settings or {}) end
    data[name] = { settings = { order = last + 1 } }
elseif verb == "remove" then
    data[name] = nil
else
    local books = data[name]
    check(books)
    for i = #books, 1, -1 do
        place(books[i])
        if books[i].file == file then table.remove(books, i) end
    end
    -- A collection that KOReader sorts by itself keeps no order of its own.
    local sorted = books.settings and books.settings.collate
    if want == "yes" then table.insert(books, { file = file, order = not sorted and last + 1 or nil }) end
end
check(collections:flush())
check(require("util").tableEquals(dofile(path), data))
os.exit(0)
