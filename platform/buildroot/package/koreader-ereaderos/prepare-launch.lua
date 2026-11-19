-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Runs in an exclusively owned Buildroot package tree after pinned-source checks.
assert(#arg == 3, "usage: prepare-launch.lua KOREADER_DIR READER_MODULE TERMINAL_MODULE")
local root, reader_path, terminal_path = unpack(arg)
local function read(path, optional)
    local file, err, code = io.open(path, "rb")
    if not file then
        if optional and code == 2 then return nil end
        error(err)
    end
    local bytes = file:read(2097153)
    local closed, close_error = file:close()
    assert(closed, close_error)
    assert(bytes and #bytes <= 2097152, "missing or oversized input: " .. path)
    return bytes
end
assert(read(root .. "/git-rev"):match("([^\r\n]+)") == "v2026.07.1",
    "unsupported KOReader source version")
local reader = assert(loadfile(reader_path))()
local terminal = assert(loadfile(terminal_path))()
local reader_ui_path = root .. "/frontend/apps/reader/readerui.lua"
local reader_ui_source = read(reader_ui_path)
local book_info_path = root .. "/plugins/coverbrowser.koplugin/bookinfomanager.lua"
local book_info_source = read(book_info_path)
local reader_menu_path = root .. "/frontend/apps/reader/modules/readermenu.lua"
local reader_menu_source = read(reader_menu_path)
local filemanager_menu_path = root .. "/frontend/apps/filemanager/filemanagermenu.lua"
local filemanager_menu_source = read(filemanager_menu_path)
local touch_menu_path = root .. "/frontend/ui/widget/touchmenu.lua"
local touch_menu_source = read(touch_menu_path)
local outputs = {
    {root .. "/ereaderos-reader-main.lua", reader.transform(read(root .. "/reader.lua"))},
    {root .. "/plugins/terminal.koplugin/ereaderos-main.lua",
        terminal.transform(read(root .. "/plugins/terminal.koplugin/main.lua"))},
    {reader_ui_path, reader.transformReaderUI(reader_ui_source), nil, reader_ui_source},
    {book_info_path, reader.transformBookInfoManager(book_info_source), nil, book_info_source},
    {reader_menu_path, reader.transformAppMenu(reader_menu_source), nil, reader_menu_source},
    {filemanager_menu_path, reader.transformAppMenu(filemanager_menu_source), nil, filemanager_menu_source},
    {touch_menu_path, reader.transformTouchMenu(touch_menu_source), nil, touch_menu_source},
}
for _, output in ipairs(outputs) do
    assert(type(output[2]) == "string", "source adaptation refused: " .. output[1])
    assert(loadstring(output[2], "@" .. output[1]))
    local existing = read(output[1], true)
    assert(existing == nil or existing == output[2] or existing == output[4],
        "occupied output differs: " .. output[1])
    output[3] = existing ~= output[2]
end
local created = {}
local ok, err = pcall(function()
    for _, output in ipairs(outputs) do
        if output[3] then
            local write_path = output[4] and (output[1] .. ".ereaderos-preparing") or output[1]
            local file, open_error = io.open(write_path, "wx")
            assert(file, open_error)
            created[#created + 1] = write_path
            local written, write_error = file:write(output[2])
            local closed, close_error = file:close()
            assert(written, write_error)
            assert(closed, close_error)
            if output[4] then
                assert(os.rename(write_path, output[1]))
                created[#created] = nil
            end
        end
    end
end)
if not ok then
    for _, path in ipairs(created) do assert(os.remove(path)) end
    error(err, 0)
end
