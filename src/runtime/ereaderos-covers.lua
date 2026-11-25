-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Saves each book's cover once, as raw 240x320 8-bit gray beside KOReader's
-- own sidecar: <book>.sdr/ereaderos-cover-fill.gray. Home, Books and the sleep
-- screen map that file; KOReader's metadata gives everything else.
local Blitbuffer = require("ffi/blitbuffer")
local ffi = require("ffi")
local lfs = require("libs/libkoreader-lfs")
local W, H = 240, 320
local M = {}

local function coverPath(file)
    local stem = type(file) == "string" and file:match("^(/mnt/us/.+)%.[^./]+$")
    return stem and stem .. ".sdr/ereaderos-cover-fill.gray"
end

-- Fills the frame and crops the overflow evenly, as a printed cover is; or
-- shows the whole picture, with paper beside it.
function M.write(image, path, W, H, whole)
    local canvas, scaled = Blitbuffer.new(W, H, Blitbuffer.TYPE_BB8, nil, W)
    local ok, err = pcall(function()
        local ratio = (whole and math.min or math.max)(W / image:getWidth(), H / image:getHeight())
        local w, h = math.floor(image:getWidth() * ratio + 0.5), math.floor(image:getHeight() * ratio + 0.5)
        if not whole then w, h = math.max(W, w), math.max(H, h) end
        local function half(n) return math.max(0, math.floor(n / 2)) end
        scaled = require("ui/renderimage"):scaleBlitBuffer(image, w, h, false)
        canvas:fill(Blitbuffer.COLOR_WHITE)
        canvas:blitFrom(scaled, half(W - w), half(H - h), half(w - W), half(h - H), math.min(w, W), math.min(h, H))
        local temp = path .. ".tmp"
        local file = assert(io.open(temp, "wb"))
        file:write(ffi.string(canvas.data, W * H))
        assert(file:close())
        assert(os.rename(temp, path))
    end)
    if scaled and scaled ~= image then scaled:free() end
    image:free()
    canvas:free()
    if not ok then io.stderr:write("ereaderos cover: ", tostring(err), "\n") end
    return ok
end

function M.save(document)
    local path = document and coverPath(document.file)
    if not path or lfs.attributes(path, "mode") or not document.getCoverPageImage then return end
    -- A book without a cover leaves an empty file, so no pass tries it again.
    local function none() lfs.mkdir(path:match("^(.*)/")); local f = io.open(path, "wb"); if f then f:close() end end
    local image = document:getCoverPageImage()
    if not image then return none() end
    lfs.mkdir(path:match("^(.*)/"))
    if not M.write(image, path, W, H) then none() end
end

-- After the first page is shown, so opening a book never waits on its cover.
function M.installReader(ReaderUI)
    local init = assert(ReaderUI.init, "ReaderUI init unavailable")
    ReaderUI.init = function(self, ...)
        local result = init(self, ...)
        require("ui/uimanager"):nextTick(function() M.save(self.document) end)
        return result
    end
end

-- ereaderos-reader --covers: a cover for every book that has none, so the
-- library shows covers before books are opened. Run at low priority by Home.
function M.all(library)
    -- The PW4 panel as the renderer sees it. Every require("device") in this job
    -- gets this stand-in: KOReader's device layer would take over (and clear)
    -- the framebuffer the home shell is drawing. Unknown queries answer false.
    local no, yes = function() return false end, function() return true end
    local function stub(fields) return setmetatable(fields, { __index = function() return no end }) end
    local screen = stub{
        fb_bpp = 8,
        getWidth = function() return 1072 end, getHeight = function() return 1448 end,
        getDPI = function() return 300 end,
        getSize = function() return require("ui/geometry"):new{ w = 1072, h = 1448 } end,
        scaleBySize = function(_, px) return math.floor(px * 300 / 160 + 0.5) end,
        scaleByDPI = function(_, px) return math.floor(px * 300 / 160 + 0.5) end,
    }
    package.loaded["device"] = stub{ screen = screen, isKindle = yes, hasEinkScreen = yes, enableCPUCores = function() end }
    require("document/canvascontext"):init(package.loaded["device"])
    local Registry = require("document/documentregistry")
    local function walk(dir)
        for name in lfs.dir(dir) do
            local path = dir .. "/" .. name
            if name:sub(1, 1) ~= "." and not name:match("%.sdr$") then
                local mode = lfs.attributes(path, "mode")
                if mode == "directory" then walk(path)
                elseif mode == "file" and Registry:hasProvider(path) then
                    local cover = coverPath(path)
                    if cover and not lfs.attributes(cover, "mode") then
                        local ok, doc = pcall(Registry.openDocument, Registry, path)
                        if ok and doc then M.save(doc); doc:close() end
                    end
                end
            end
        end
    end
    walk(library)
    M.pictures(1072, 1448)
    M.sleep(os.getenv("EREADEROS_SLEEP_BOOK"), os.getenv("EREADEROS_SLEEP_STYLE"), 1072, 1448, Registry)
end

-- The cover of the book Home leads with, at the panel's size, for the sleep
-- screen. The file that names it is written last, so it never names another's.
function M.sleep(book, style, w, h, Registry)
    if not book then return end
    local image, mark = "/mnt/us/ereaderos/cover.gray", "/mnt/us/ereaderos/cover"
    os.remove(mark)
    os.remove(image)
    local ok, doc = pcall(Registry.openDocument, Registry, book)
    local cover = ok and doc and doc.getCoverPageImage and doc:getCoverPageImage()
    if cover then M.write(cover, image, w, h, style == "1") end
    if ok and doc then doc:close() end
    local file = io.open(mark, "wb")
    if file then file:write(style, " ", book); file:close() end
end

-- The owner's sleep pictures, each as a raw image of the whole panel with its
-- picture's time, so a replaced one is made again and a deleted one goes.
function M.pictures(w, h)
    local from, to = "/mnt/us/screensavers", "/mnt/us/ereaderos/sleep"
    local function info(path) return lfs.attributes(path) or {} end
    if info(from).mode ~= "directory" then return end
    lfs.mkdir(to)
    for name in lfs.dir(to) do
        local source = name:match("^(.+)%.gray$")
        if name:sub(1, 1) ~= "." and not (source and info(from .. "/" .. source).mode) then os.remove(to .. "/" .. name) end
    end
    local RenderImage = require("ui/renderimage")
    for name in lfs.dir(from) do
        local source, path = info(from .. "/" .. name), to .. "/" .. name .. ".gray"
        if name:match("^[^.].*%.[^.]+$") and source.mode == "file" and info(path).modification ~= source.modification then
            local ok, image = pcall(RenderImage.renderImageFile, RenderImage, from .. "/" .. name)
            if not (ok and image and M.write(image, path, w, h)) then local f = io.open(path, "wb"); if f then f:close() end end
            lfs.touch(path, source.modification, source.modification)
        end
    end
end

return M
