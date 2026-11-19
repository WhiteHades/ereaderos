-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Bounded reader-owned projections; Home never opens documents or sidecars.
local ffi = require("ffi")
require("ffi/posix_h")
local ffiUtil = require("ffi/util")
local lfs = require("libs/libkoreader-lfs")
local bit = require("bit")

local ReadingState = {}

local function atomicPublish(path, value)
    local template = path .. ".XXXXXX"
    local temporary = ffi.new("char[?]", #template + 1, template)
    local fd = ffi.C.mkstemps(temporary, 0)
    local function failed(reason)
        io.stderr:write("reader state projection: ", tostring(reason), "\n")
        return nil, reason
    end
    if fd < 0 then return failed("temporary creation failed: " .. ffi.errno()) end
    local owned_path = ffi.string(temporary)
    local offset, write_error = 0
    local bytes = ffi.cast("const char *", value)
    while offset < #value do
        local written = ffi.C.write(fd, bytes + offset, #value - offset)
        if written > 0 then
            offset = offset + tonumber(written)
        elseif written == 0 or ffi.errno() ~= ffi.C.EINTR then
            write_error = "write failed: " .. ffi.errno()
            break
        end
    end
    if not write_error then
        local synced, err = ffiUtil.fsyncOpenedFile(fd, true)
        if not synced then write_error = "file sync failed: " .. tostring(err) end
    end
    if write_error then
        ffi.C.close(fd)
        os.remove(owned_path)
        return failed(write_error)
    end
    local renamed, err = os.rename(owned_path, path)
    if not renamed then
        ffi.C.close(fd)
        os.remove(owned_path)
        return failed(err)
    end
    -- FAT moves the file's directory entry during rename; sync the same inode again.
    local synced, sync_error = ffiUtil.fsyncOpenedFile(fd, true)
    -- Do not retry close: an interrupted close may already have released fd.
    local closed = ffi.C.close(fd)
    if not synced or closed ~= 0 then
        local reason = not synced and ("renamed file sync failed: " .. tostring(sync_error))
            or ("close failed: " .. ffi.errno())
        return failed(reason)
    end
    synced, sync_error = ffiUtil.fsyncDirectory(path)
    if not synced then return failed("directory sync failed: " .. tostring(sync_error)) end
    return true
end

local function statePath(name)
    return (os.getenv("KO_HOME") or "/mnt/us/koreader") .. "/" .. name
end

local function validPath(value)
    return type(value) == "string" and #value > 1 and #value <= 4095
        and value:sub(1, 1) == "/" and not value:find("\0", 1, true)
        and not value:find("//", 1, true) and value:sub(-1) ~= "/"
        and not (value .. "/"):find("/%.%.?/")
end

-- Validate scalar UTF-8 and reject control characters, including C1 controls.
local function printableText(value)
    if type(value) ~= "string" then return false end
    local at = 1
    while at <= #value do
        local b = value:byte(at)
        local count, scalar, minimum
        if b < 128 then count, scalar, minimum = 1, b, 0
        elseif b >= 194 and b <= 223 then count, scalar, minimum = 2, b - 192, 128
        elseif b >= 224 and b <= 239 then count, scalar, minimum = 3, b - 224, 2048
        elseif b >= 240 and b <= 244 then count, scalar, minimum = 4, b - 240, 65536
        else return false end
        for offset = 1, count - 1 do
            local continuation = value:byte(at + offset)
            if not continuation or continuation < 128 or continuation > 191 then return false end
            scalar = scalar * 64 + continuation - 128
        end
        if scalar < minimum or scalar > 1114111 or (scalar >= 55296 and scalar <= 57343)
            or scalar < 32 or (scalar >= 127 and scalar <= 159)
            or (scalar >= 64976 and scalar <= 65007) or scalar % 65536 >= 65534
            or scalar == 8232 or scalar == 8233 then return false end
        at = at + count
    end
    return true
end

local function text(value)
    if type(value) ~= "string" then return "" end
    value = value:gsub("%s+", " ")
    if not printableText(value) then return "" end
    if #value <= 255 then return value end
    local finish = 255
    while value:byte(finish + 1) >= 128 and value:byte(finish + 1) <= 191 do finish = finish - 1 end
    return value:sub(1, finish)
end

local function readSnapshot()
    local path = statePath("ereaderos-book-state")
    -- Linux O_NOFOLLOW is absent from the pinned posix_h declaration.
    local fd = ffi.C.open(path, bit.bor(ffi.C.O_RDONLY, ffi.C.O_NONBLOCK, ffi.C.O_CLOEXEC, 131072))
    if fd < 0 then return nil end
    local ok, bytes = pcall(function()
        -- Procfs describes the admitted inode without a platform-specific stat ABI.
        local admitted = lfs.attributes("/proc/self/fd/" .. fd)
        local named = lfs.symlinkattributes(path)
        if not admitted or not named or admitted.mode ~= "file" or admitted.nlink ~= 1
            or admitted.size > 73728 or admitted.size < 7 or named.mode ~= "file"
            or admitted.dev ~= named.dev or admitted.ino ~= named.ino then return nil end
        local buffer, offset = ffi.new("char[73729]"), 0
        while offset < 73729 do
            local count = tonumber(ffi.C.read(fd, buffer + offset, 73729 - offset))
            if count > 0 then offset = offset + count
            elseif count == 0 then break
            elseif ffi.errno() ~= ffi.C.EINTR then return nil end
        end
        local after = lfs.attributes("/proc/self/fd/" .. fd)
        named = lfs.symlinkattributes(path)
        if not after or not named or offset ~= admitted.size or offset > 73728
            or after.size ~= admitted.size or after.modification ~= admitted.modification
            or after.change ~= admitted.change or after.nlink ~= 1 or named.mode ~= "file"
            or after.dev ~= named.dev or after.ino ~= named.ino then return nil end
        return ffi.string(buffer, offset)
    end)
    local closed = ffi.C.close(fd)
    if not ok or closed ~= 0 then return nil end
    return bytes
end

local function previousBooks()
    local bytes = readSnapshot()
    if not bytes or #bytes > 73728 then return {} end
    local count, at = bytes:match("^EBS1\n([0-4])\n()")
    if not count then return {} end
    local books, seen = {}, {}
    for _ = 1, tonumber(count) do
        local finish = bytes:find("\n", at, true)
        if not finish or finish - at > 64 then return {} end
        local header = bytes:sub(at, finish - 1)
        local pl, tl, al, progress, cl = header:match("^(%d+) (%d+) (%d+) (-?%d+) (%d+)$")
        pl, tl, al, progress, cl = tonumber(pl), tonumber(tl), tonumber(al), tonumber(progress), tonumber(cl)
        if not pl or header ~= string.format("%d %d %d %d %d", pl, tl, al, progress, cl)
            or pl < 2 or pl > 4095 or tl > 255 or al > 255
            or progress < -1 or progress > 10000 or (cl ~= 0 and cl ~= 12288) then return {} end
        at = finish + 1
        local path = bytes:sub(at, at + pl - 1); at = at + pl
        local title = bytes:sub(at, at + tl - 1); at = at + tl
        local author = bytes:sub(at, at + al - 1); at = at + al
        local cover = bytes:sub(at, at + cl - 1); at = at + cl
        if #cover ~= cl or bytes:sub(at, at) ~= "\n" or not validPath(path)
            or not printableText(title) or not printableText(author) or seen[path] then return {} end
        at = at + 1
        seen[path] = true
        books[#books + 1] = {path = path, title = title, author = author, progress = progress, cover = cover}
    end
    if at ~= #bytes + 1 then return {} end
    return books
end

local function regularBook(path)
    if ffiUtil.realpath(path) ~= path then return false end
    local attributes = lfs.symlinkattributes(path)
    return attributes and attributes.mode == "file"
end

local coverCache = setmetatable({}, {__mode = "k"})
local function currentCover(reader, path)
    local cached = coverCache[reader]
    if cached and cached.path == path then return cached.bytes end
    cached = {path = path, bytes = ""}
    coverCache[reader] = cached
    local image, scaled
    local ok, bytes = pcall(function()
        if type(reader.document.getCoverPageImage) ~= "function" then return "" end
        image = reader.document:getCoverPageImage()
        if not image then return "" end
        local width, height = image:getWidth(), image:getHeight()
        if width <= 0 or height <= 0 then return "" end
        -- Keep the aspect ratio inside a white fixed-size grayscale canvas.
        local ratio = math.min(96 / width, 128 / height)
        local w, h = math.max(1, math.floor(width * ratio)), math.max(1, math.floor(height * ratio))
        scaled = image:scale(w, h)
        local pixels, left, top = {}, math.floor((96 - w) / 2), math.floor((128 - h) / 2)
        for y = 0, 127 do
            for x = 0, 95 do
                local gray = 255
                if x >= left and x < left + w and y >= top and y < top + h then
                    gray = tonumber(scaled:getPixel(x - left, y - top):getColor8().a)
                end
                pixels[#pixels + 1] = string.char(gray)
            end
        end
        return table.concat(pixels)
    end)
    -- Both BBs are caller-owned in the pinned document cover and scale APIs.
    if scaled and scaled ~= image then pcall(function() scaled:free() end) end
    if image then pcall(function() image:free() end) end
    if ok and #bytes == 12288 then cached.bytes = bytes end
    return cached.bytes
end

function ReadingState.publishBooks(reader)
    if not reader then return nil end
    local source = reader.document and reader.document.file
        or reader.doc_settings and reader.doc_settings:readSetting("doc_path")
    if type(source) ~= "string" or #source == 0 or #source > 4095
        or source:find("\0", 1, true) then return nil end
    local path = ffiUtil.realpath(source)
    if not validPath(path) then return nil end
    if not regularBook(path) then return nil end
    local props = reader.doc_props or {}
    local percent = reader.doc_settings and reader.doc_settings:readSetting("percent_finished")
    local progress = -1
    if type(percent) == "number" and percent >= 0 and percent <= 1 then
        progress = math.floor(percent * 10000 + 0.5)
    end
    local previous, cover = previousBooks(), currentCover(reader, path)
    local books = {{path = path, title = text(props.title or props.display_title),
        author = text(props.authors), progress = progress, cover = cover}}
    for _, book in ipairs(previous) do
        if book.path ~= path and #books < 4 and regularBook(book.path) then
            books[#books + 1] = book
        end
    end
    local parts = {"EBS1\n", tostring(#books), "\n"}
    for _, book in ipairs(books) do
        parts[#parts + 1] = string.format("%d %d %d %d %d\n", #book.path, #book.title,
            #book.author, book.progress, #book.cover)
        parts[#parts + 1] = book.path .. book.title .. book.author .. book.cover .. "\n"
    end
    return atomicPublish(statePath("ereaderos-book-state"), table.concat(parts))
end

function ReadingState.publish(settings)
    local value = settings:readSetting("lastfile")
    if type(value) ~= "string" or #value > 4095 or value:sub(1, 1) ~= "/"
        or value:find("\0", 1, true) then value = "" end
    return atomicPublish(statePath("ereaderos-last-book"), value)
end

function ReadingState.installReader(ReaderUI)
    if ReaderUI._ereaderos_reading_state then return end
    local save = assert(ReaderUI.saveSettings, "reader saveSettings unavailable")
    local close = assert(ReaderUI.closeDocument, "reader closeDocument unavailable")
    ReaderUI._ereaderos_reading_state = true
    ReaderUI.closeDocument = function(self, ...)
        -- Normal ReaderUI close flushes settings after clearing self.document.
        -- Keep only the existing bounded cover projection while it is still live.
        pcall(function()
            local source = self.document and self.document.file
            if type(source) ~= "string" or #source == 0 or #source > 4095
                or source:find("\0", 1, true) then return end
            local path = ffiUtil.realpath(source)
            if validPath(path) and regularBook(path) then currentCover(self, path) end
        end)
        return close(self, ...)
    end
    ReaderUI.saveSettings = function(self, ...)
        local result, save_error = save(self, ...)
        if not result then return result, save_error end
        local ok, err = pcall(ReadingState.publishBooks, self)
        if not ok then io.stderr:write("reader book projection: ", tostring(err), "\n") end
        return result, save_error
    end
end

function ReadingState.install(settings)
    local save = settings.saveSetting
    settings.saveSetting = function(self, key, value)
        local result = save(self, key, value)
        if key == "lastfile" then pcall(ReadingState.publish, self) end
        return result
    end
    return ReadingState.publish(settings)
end

if arg and arg[0] and arg[0]:match("ereaderos%-reading%-state%.lua$") then
    assert(#arg == 1 and arg[1] == "--seed", "expected --seed only")
    require("setupkoenv")
    local DataStorage = require("datastorage")
    local settings = require("luasettings"):open(DataStorage:getDataDir() .. "/settings.reader.lua")
    if not ReadingState.publish(settings) then os.exit(1) end
end

return ReadingState
