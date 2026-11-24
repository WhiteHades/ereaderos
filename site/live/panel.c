/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The panel of the Kindle on the page. Text is laid out as FBInk does it, with
 * the same stb_truetype, and each glyph is drawn once. A refresh moves pixels
 * from the framebuffer to the panel, inverted or not, as the e-ink controller
 * does; the panel is averaged down to its size on the page, so small text stays
 * crisp and only what changed is drawn. */
#include "panel.h"
#include "fbink.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

enum { W = 1072, H = 1448, FONTS = 3, GLYPHS = 2048 };
static const uint8_t regular[] = {
#embed "assets/regular.ttf"
}, icons[] = {
#embed "../../src/runtime/ereaderos-icons.ttf"
}, bold[] = {
#embed "assets/bold.ttf"
};
static stbtt_fontinfo fonts[FONTS]; /* as FBInk numbers its styles; icons stand in for italic */
alignas(8) static uint8_t frame[W * H], panel[W * H];

/* ---- text ---- */

static struct glyph { uint32_t key; short x, y, w, h; int advance; uint8_t *bits; } glyphs[GLYPHS];
static struct { uint32_t key; int index; } points[GLYPHS]; /* code point to glyph, for each font */

static int glyph_index(int font, uint32_t point)
{
    uint32_t key = point << 2 | (uint32_t)font | 1u << 31, at = (key * 2654435761u) >> 21;
    if (points[at].key != key) points[at].key = key, points[at].index = stbtt_FindGlyphIndex(&fonts[font], (int)point);
    return points[at].index;
}

static const struct glyph *glyph(int font, int size, int index, float scale)
{
    uint32_t key = (uint32_t)index << 12 | (uint32_t)size << 2 | (uint32_t)font | 1u << 31, at = (key * 2654435761u) >> 21;
    while (glyphs[at].key && glyphs[at].key != key) at = (at + 1) % GLYPHS;
    struct glyph *g = &glyphs[at];
    if (g->key) return g;
    static unsigned used;
    if (++used > GLYPHS * 3 / 4) { /* start over rather than grow */
        for (unsigned i = 0; i < GLYPHS; ++i) free(glyphs[i].bits);
        memset(glyphs, 0, sizeof glyphs);
        used = 1;
        at = (key * 2654435761u) >> 21;
        g = &glyphs[at];
    }
    int x0, y0, x1, y1, bearing;
    g->key = key;
    stbtt_GetGlyphHMetrics(&fonts[font], index, &g->advance, &bearing);
    stbtt_GetGlyphBitmapBox(&fonts[font], index, scale, scale, &x0, &y0, &x1, &y1);
    g->x = (short)x0, g->y = (short)y0, g->w = (short)(x1 - x0), g->h = (short)(y1 - y0);
    if (g->w > 0 && (g->bits = malloc((size_t)g->w * (size_t)g->h)))
        stbtt_MakeGlyphBitmap(&fonts[font], g->bits, g->w, g->h, g->w, scale, scale, index);
    return g;
}

static uint32_t next_point(const char **s)
{
    const uint8_t *p = (const uint8_t *)*s;
    int more = *p < 0x80 ? 0 : *p < 0xe0 ? 1 : *p < 0xf0 ? 2 : 3;
    uint32_t point = more ? *p & (0x3f >> more) : *p;
    for (++p; more-- && (*p & 0xc0) == 0x80; ++p) point = point << 6 | (*p & 0x3f);
    *s = (const char *)p;
    return point;
}

static void draw_glyph(const struct glyph *g, int x, int y, uint8_t ink)
{
    for (int j = 0; j < g->h && g->bits; ++j) {
        if (y + j < 0 || y + j >= H) continue;
        const uint8_t *from = g->bits + j * g->w;
        uint8_t *to = frame + (y + j) * W + x;
        for (int i = x < 0 ? -x : 0; i < g->w && x + i < W; ++i)
            if (from[i]) to[i] = (uint8_t)((to[i] * (255 - from[i]) + ink * from[i] + 127) / 255);
    }
}

int fbink_print_ot(int, const char *text, const FBInkOTConfig *o, const FBInkConfig *c, FBInkOTFit *fit)
{
    const stbtt_fontinfo *f = &fonts[o->style];
    int size = o->size_px, width = W - o->margins.left - o->margins.right, height = H - o->margins.top - o->margins.bottom;
    float scale = stbtt_ScaleForPixelHeight(f, (float)size);
    int base = 0, drop = 0, gap = 0;
    for (int i = 0; i < FONTS; ++i) { /* one line height for all of them */
        int up, down, between;
        float s = stbtt_ScaleForPixelHeight(&fonts[i], (float)size);
        stbtt_GetFontVMetrics(&fonts[i], &up, &down, &between);
        int b = (int)ceilf(s * (float)up), d = (int)ceilf(s * (float)down), g = (int)ceilf(s * (float)between);
        if (b > base) base = b;
        if (d < drop) drop = d;
        if (g > gap) gap = g;
    }
    int row = base - drop + gap, tall = row - gap, rows = height / row, widest = 0, lines = 0, total = 0;
    struct { const char *from, *to; int width; } line[16];
    const char *s = text;
    while (*s && lines < rows && lines < 16) {
        const char *from = s, *space = nullptr, *end = s;
        int x = 0, lw = 0, at_space = 0;
        for (const char *p = s; ; ) {
            end = p;
            if (!*p || *p == '\n') break;
            uint32_t point = next_point(&p);
            int index = glyph_index(o->style, point);
            const struct glyph *g = glyph(o->style, size, index, scale);
            if (x + g->x < 0) x -= x + g->x;
            if (base + g->y + g->h > tall) tall = base + g->y + g->h;
            if (base + g->y < 0) tall -= base + g->y, base -= base + g->y;
            int reach = g->w ? x + g->x + g->w : x;
            if (reach > width) {
                if (g->w >= width) return -1;
                if (point == ' ') break;
                if (space) end = space, lw = at_space;
                else if (end == from) return -1;
                break;
            }
            if (point == ' ') space = end, at_space = lw;
            lw = g->w ? reach : lw;
            if (point == '-' && *p) space = p, at_space = lw;
            x += (int)roundf(scale * (float)g->advance);
            if (*p) {
                const char *q = p;
                x += (int)roundf(scale * (float)stbtt_GetGlyphKernAdvance(f, index, glyph_index(o->style, next_point(&q))));
            }
        }
        line[lines++] = (typeof(line[0])){ from, end, lw };
        if (lw > widest) widest = lw;
        s = end;
        while (*s == ' ') ++s;
        if (*s == '\n') ++s;
    }
    for (int i = 0; i < lines && total + tall <= height; ++i) total += tall + (i + 1 < lines ? gap : 0);
    *fit = (FBInkOTFit){ (unsigned short)lines, *s != 0, { (unsigned short)widest, (unsigned short)total } };
    if (fit->truncated) return -1;
    if (o->compute_only) return 0;
    int y = o->margins.top + (c->is_halfway ? (height - total) / 2 : 0);
    uint8_t ink = (uint8_t)(c->fg_color * 17 ^ (c->is_inverted ? 255 : 0));
    for (int i = 0; i < lines; ++i, y += tall + gap) {
        int left = o->margins.left + (c->is_centered ? (width - line[i].width) / 2 : 0), x = 0;
        for (const char *p = line[i].from; p < line[i].to;) {
            int index = glyph_index(o->style, next_point(&p));
            const struct glyph *g = glyph(o->style, size, index, scale);
            if (x + g->x < 0) x -= x + g->x;
            draw_glyph(g, left + x + g->x, y + base + g->y, ink);
            x += (int)roundf(scale * (float)g->advance);
            if (p < line[i].to) {
                const char *q = p;
                x += (int)roundf(scale * (float)stbtt_GetGlyphKernAdvance(f, index, glyph_index(o->style, next_point(&q))));
            }
        }
    }
    return 0;
}

/* ---- the panel, and the page it is on ---- */

enum { BOXES = 8 };
static uint32_t *page;
static int page_w, page_h;

/* Averages the panel's pixels under each pixel of the page in this box. A
 * row's running sum, read where each pixel starts, gives every pixel of the
 * row for one subtraction; rows add up by how much of each is covered. */
static void average(int x0, int y0, int x1, int y1)
{
    static uint32_t sum[W + 1], at[W + 1];
    if (page_w == W) {
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) page[y * W + x] = 0xff000000u | panel[y * W + x] * 0x010101u;
        return;
    }
    static uint16_t start[W + 1], part[W + 1];
    for (int x = x0; x <= x1; ++x) {
        uint32_t u = (uint32_t)x * W * 256 / (uint32_t)page_w;
        start[x] = (uint16_t)(u >> 8), part[x] = (uint16_t)(u & 255);
    }
    int from = start[x0], to = start[x1] < W ? start[x1] + 1 : W;
    static uint32_t running[W + 2];
    uint32_t across = (uint32_t)(((uint64_t)W << 8) / (uint32_t)page_w), down = (uint32_t)(((uint64_t)H << 8) / (uint32_t)page_h);
    uint32_t unit = (uint32_t)(((uint64_t)1 << 32) / ((uint64_t)across * down >> 8));
    for (int y = y0; y < y1; ++y) {
        uint32_t a = (uint32_t)y * H * 256 / (uint32_t)page_h, b = (uint32_t)(y + 1) * H * 256 / (uint32_t)page_h;
        int first = (int)(a >> 8), last = (int)((b - 1) >> 8);
        memset(sum + x0, 0, (size_t)(x1 - x0) * sizeof *sum);
        for (int row = first; row <= last; ++row) {
            uint32_t weight = row == first ? 256 - (a & 255) : 256;
            if (row == last) weight -= 255 - ((b - 1) & 255);
            const uint8_t *p = panel + row * W;
            uint32_t total = 0;
            for (int i = from; i < to; ++i) running[i] = total, total += p[i];
            running[to] = total;
            for (int x = x0; x <= x1; ++x) at[x] = (running[start[x]] << 8) + (start[x] < W ? p[start[x]] * part[x] : 0);
            for (int x = x0; x < x1; ++x) sum[x] += ((at[x + 1] - at[x]) * weight) >> 8;
        }
        for (int x = x0; x < x1; ++x) {
            uint32_t v = (uint32_t)(((uint64_t)sum[x] * unit) >> 32);
            page[y * page_w + x] = 0xff000000u | (v > 255 ? 255 : v) * 0x010101u;
        }
    }
}

/* What differs on each row since the page last drew: pixels lo to hi. */
static short lo[H], hi[H];

int fbink_refresh(int, uint32_t top, uint32_t left, uint32_t width, uint32_t height, const FBInkConfig *c)
{
    if (top >= H || left >= W) return -1;
    if (width > W - left) width = W - left;
    if (height > H - top) height = H - top;
    /* Eight pixels at a time, on the eights the box touches. */
    uint64_t flip = c->is_nightmode ? ~0ull : 0;
    int from = (int)left / 8, to = (int)(left + width + 7) / 8;
    for (int y = (int)top; y < (int)(top + height); ++y) {
        const uint64_t *in = (const uint64_t *)frame + y * (W / 8);
        uint64_t *out = (uint64_t *)panel + y * (W / 8);
        int a = from, b = to;
        while (a < b && out[a] == (in[a] ^ flip)) ++a;
        if (a == b) continue;
        while (out[b - 1] == (in[b - 1] ^ flip)) --b;
        for (int x = a; x < b; ++x) out[x] = in[x] ^ flip;
        if (!hi[y] || a * 8 < lo[y]) lo[y] = (short)(a * 8);
        if (b * 8 > hi[y]) hi[y] = (short)(b * 8);
    }
    return 0;
}

void panel_size(int width, int height)
{
    free(page);
    page = malloc((size_t)width * (size_t)height * 4);
    page_w = width, page_h = height;
    for (int y = 0; y < H; ++y) lo[y] = 0, hi[y] = W;
}

/* Rows that differ, in runs; a gap of a few rows joins two. */
int panel_changed(int32_t out[][4])
{
    int n = 0;
    for (int y = 0; y < H && page; ++y) {
        if (!hi[y]) continue;
        int x0 = W, x1 = 0, end = y, start = y;
        for (; y < H && (hi[y] || y - end < 24 || n == BOXES - 1); ++y) {
            if (!hi[y]) continue;
            if (lo[y] < x0) x0 = lo[y];
            if (hi[y] > x1) x1 = hi[y];
            end = y + 1, hi[y] = 0;
        }
        int32_t box[4] = { x0 * page_w / W, start * page_h / H, (x1 * page_w + W - 1) / W, (end * page_h + H - 1) / H };
        average(box[0], box[1], box[2], box[3]);
        memcpy(out[n++], box, sizeof box);
    }
    return n;
}

const uint32_t *panel_pixels(void) { return page; }
uint8_t *panel_jpeg(const uint8_t *bytes, int size, int *width, int *height) { return stbi_load_from_memory(bytes, size, width, height, &(int){ 0 }, 1); }

int fbink_open(void) { return 9; }
int fbink_close(int) { return 0; }
int fbink_init_ereaderos_native_pw4(int, const FBInkConfig *)
{
    static bool ready;
    if (!ready) {
        memset(frame, 255, sizeof frame), memset(panel, 255, sizeof panel);
        stbtt_InitFont(&fonts[FNT_REGULAR], regular, 0), stbtt_InitFont(&fonts[FNT_ITALIC], icons, 0), stbtt_InitFont(&fonts[FNT_BOLD], bold, 0);
    }
    ready = true;
    return 0;
}
void fbink_get_state(const FBInkConfig *, FBInkState *s) { *s = (FBInkState){ W, W, H, 8 }; }
int fbink_add_ot_font(const char *, int) { return 0; }
int fbink_free_ot_fonts(void) { return 0; }
uint8_t *fbink_get_fb_pointer(int, size_t *size) { *size = sizeof frame; return frame; }
int fbink_wait_for_complete(int, uint32_t) { return 0; }
