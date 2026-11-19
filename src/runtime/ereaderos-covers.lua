-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Saves each book's cover once, as raw 240x320 8-bit gray beside KOReader's
-- own sidecar: <book>.sdr/ereaderos-cover.gray. Home, Books and the sleep
-- screen map that file; KOReader's metadata gives everything else.
local Blitbuffer = require("ffi/blitbuffer")
local ffi = require("ffi")
local lfs = require("libs/libkoreader-lfs")
local W, H = 240, 320
local M = {}

local function coverPath(file)
    local stem = type(file) == "string" and file:match("^(/mnt/us/.+)%.[^./]+$")
    return stem and stem .. ".sdr/ereaderos-cover.gray"
end

function M.save(document)
    local path = document and coverPath(document.file)
    if not path or lfs.attributes(path, "size") == W * H or not document.getCoverPageImage then return end
    local image = document:getCoverPageImage()
    if not image then return end
    local canvas, scaled = Blitbuffer.new(W, H, Blitbuffer.TYPE_BB8, nil, W)
    local ok, err = pcall(function()
        -- Letterbox on white so every cover keeps its shape at 3:4.
        local ratio = math.min(W / image:getWidth(), H / image:getHeight())
        local w = math.max(1, math.floor(image:getWidth() * ratio))
        local h = math.max(1, math.floor(image:getHeight() * ratio))
        scaled = require("ui/renderimage"):scaleBlitBuffer(image, w, h, false)
        canvas:fill(Blitbuffer.COLOR_WHITE)
        canvas:blitFrom(scaled, math.floor((W - w) / 2), math.floor((H - h) / 2), 0, 0, w, h)
        lfs.mkdir(path:match("^(.*)/"))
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

return M
