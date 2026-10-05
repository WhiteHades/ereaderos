-- SPDX-License-Identifier: AGPL-3.0-or-later
-- System interface faces only. Document fonts and script fallback lists are
-- independent KOReader settings and are deliberately left to the reader.
local M = {}
function M.apply()
    assert(require("version"):getCurrentRevision() == "v2026.07.1",
        "unsupported KOReader interface font source version")
    local Font = require("ui/font")
    local prefix = "ereaderos/JetBrainsMono-"
    for _, style in ipairs{"Regular", "Bold", "Italic", "BoldItalic"} do
        local file = assert(io.open("/opt/koreader/fonts/" .. prefix .. style .. ".ttf", "rb"))
        file:close()
    end
    local bold = {tfont=true, smalltfont=true, x_smalltfont=true, smallinfofontbold=true}
    for face in pairs(Font.fontmap) do
        Font.fontmap[face] = prefix .. (bold[face] and "Bold.ttf" or "Regular.ttf")
    end
    Font.bold_font_variant[prefix .. "Regular.ttf"] = prefix .. "Bold.ttf"
    Font.bold_font_variant[prefix .. "Italic.ttf"] = prefix .. "BoldItalic.ttf"
    Font.regular_font_variant[prefix .. "Bold.ttf"] = prefix .. "Regular.ttf"
    Font.regular_font_variant[prefix .. "BoldItalic.ttf"] = prefix .. "Italic.ttf"
    return Font
end
return M
