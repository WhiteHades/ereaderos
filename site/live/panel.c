/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The panel of the Kindle on the page, at the page's own pixels: the interface
 * lays itself out for its 1072 by 1448 panel, and every line, shape, letter and
 * cover is drawn at the size it has here, so nothing is scaled and all of it is
 * sharp. Text is laid out as FBInk does it, with the same stb_truetype. A
 * refresh moves what changed to the panel, inverted or not, as e-ink does. */
#include "panel.h"
#include "fbink.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The interface's own drawing, but for what is drawn at another size here. */
#define ui_fill native_fill
#define ui_round native_round
#define ui_frame native_frame
#define ui_corners native_corners
#define ui_image native_image
#define ui_picture native_picture
#define ui_pixels native_pixels
#include "../../src/runtime/ereaderos-ui.c"
#undef ui_fill
#undef ui_round
#undef ui_frame
#undef ui_corners
#undef ui_image
#undef ui_picture
#undef ui_pixels

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

enum { W = UI_W, H = UI_H, FACES = 3, GLYPHS = 2048, MOST = W * 3 / 2, BOXES = 8 };
static const uint8_t regular[] = {
#embed "assets/regular.ttf"
}, icons[] = {
#embed "../../src/runtime/ereaderos-icons.ttf"
}, bold[] = {
#embed "assets/bold.ttf"
};
static stbtt_fontinfo faces[FACES]; /* as FBInk numbers its styles; icons stand in for italic */
static int page_w = W, page_h = H;
static float unit = 1; /* the page's pixels for one of the panel's */
static uint8_t *frame, *shown;
static uint32_t *page;
static short lo[MOST * 3 / 2], hi[MOST * 3 / 2]; /* what differs on each row since the page last drew */

static int at_page(float v) { return (int)floorf(v * unit + 0.5f); }
static float clamp(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static void mix(uint8_t *to, uint8_t ink, float part) { *to = (uint8_t)((float)*to + ((float)ink - (float)*to) * part + 0.5f); }

/* ---- shapes ---- */

struct edges { int x0, y0, x1, y1; };

/* Edges fall on whole pixels, so straight ones are sharp; nothing is thinner than one. */
static struct edges edges(struct ui_box b)
{
    struct edges e = { at_page((float)b.x), at_page((float)b.y), at_page((float)(b.x + b.w)), at_page((float)(b.y + b.h)) };
    if (b.w > 0 && e.x1 <= e.x0) e.x1 = e.x0 + 1;
    if (b.h > 0 && e.y1 <= e.y0) e.y1 = e.y0 + 1;
    return e;
}

static struct edges inside(struct edges e)
{
    if (e.x0 < 0) e.x0 = 0;
    if (e.y0 < 0) e.y0 = 0;
    if (e.x1 > page_w) e.x1 = page_w;
    if (e.y1 > page_h) e.y1 = page_h;
    if (e.y1 > at_page((float)clip)) e.y1 = at_page((float)clip);
    return e;
}

void ui_fill(struct ui_box b, uint8_t gray)
{
    struct edges e = inside(edges(b));
    for (int y = e.y0; y < e.y1 && e.x1 > e.x0; ++y) memset(frame + y * page_w + e.x0, gray, (size_t)(e.x1 - e.x0));
}

/* How much of a pixel a rounded box covers. */
static float covered(struct edges e, float r, int x, int y)
{
    float hw = (float)(e.x1 - e.x0) / 2, hh = (float)(e.y1 - e.y0) / 2;
    if (r > hw) r = hw;
    if (r > hh) r = hh;
    float qx = fabsf((float)x + 0.5f - (float)e.x0 - hw) - hw + r, qy = fabsf((float)y + 0.5f - (float)e.y0 - hh) - hh + r;
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0, in = qx > qy ? qx : qy;
    return clamp(0.5f - (sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - r));
}

void ui_round(struct ui_box b, int radius, uint8_t gray)
{
    struct edges e = edges(b), c = inside(e);
    float r = (float)radius * unit;
    int edge = (int)ceilf(r);
    for (int y = c.y0; y < c.y1; ++y) {
        uint8_t *row = frame + y * page_w;
        bool straight = y - e.y0 >= edge && e.y1 - y > edge;
        int a = straight ? c.x0 : e.x0 + edge > c.x0 ? e.x0 + edge : c.x0, z = straight ? c.x1 : e.x1 - edge < c.x1 ? e.x1 - edge : c.x1;
        if (z > a) memset(row + a, gray, (size_t)(z - a));
        else a = z = c.x1;
        for (int x = c.x0; x < a && x < c.x1; ++x) mix(&row[x], gray, covered(e, r, x, y));
        for (int x = z; x < c.x1; ++x) mix(&row[x], gray, covered(e, r, x, y));
    }
}

void ui_frame(struct ui_box b, int w, int radius, uint8_t gray)
{
    struct edges e = edges(b), c = inside(e);
    int thick = at_page((float)w) > 1 ? at_page((float)w) : 1;
    struct edges in = { e.x0 + thick, e.y0 + thick, e.x1 - thick, e.y1 - thick };
    float r = (float)radius * unit, inner = r > (float)thick ? r - (float)thick : 0;
    int edge = (int)ceilf(r) + thick;
    for (int y = c.y0; y < c.y1; ++y)
        for (int x = c.x0; x < c.x1; ++x) {
            if (x - e.x0 >= edge && e.x1 - x > edge && y - e.y0 >= edge && e.y1 - y > edge) { x = e.x1 - edge - 1; continue; }
            float part = covered(e, r, x, y) - covered(in, inner, x, y);
            if (part > 0) mix(frame + y * page_w + x, gray, part);
        }
}

void ui_corners(struct ui_box b, int radius, uint8_t gray)
{
    struct edges e = edges(b), c = inside(e);
    float r = (float)radius * unit;
    int edge = (int)ceilf(r);
    for (int y = c.y0; y < c.y1; ++y) {
        if (y - e.y0 >= edge && e.y1 - y > edge) continue;
        for (int x = c.x0; x < c.x1; ++x)
            if (x - e.x0 < edge || e.x1 - x <= edge) mix(frame + y * page_w + x, gray, 1 - covered(e, r, x, y));
    }
}

/* Each pixel averages the picture under it, or blends the nearest when the picture is smaller. */
struct tap { short from, count; uint16_t weight[16]; };
static struct tap *taps(int from, int to)
{
    struct tap *t = calloc((size_t)to, sizeof *t);
    float step = (float)from / (float)to, reach = step > 1 ? step : 1;
    for (int i = 0; t && i < to; ++i) {
        float middle = ((float)i + 0.5f) * step - 0.5f, total = 0, w[16];
        int first = (int)ceilf(middle - reach), last = (int)floorf(middle + reach), n = 0;
        for (int k = first; k <= last && n < 16; ++k) total += w[n++] = 1 - fabsf((float)k - middle) / reach > 0 ? 1 - fabsf((float)k - middle) / reach : 0;
        t[i].from = (short)first, t[i].count = (short)n;
        for (int k = 0; k < n; ++k) t[i].weight[k] = (uint16_t)(w[k] / total * 16384 + 0.5f);
    }
    return t;
}

static uint8_t *scaled(const uint8_t *src, int width, int height, int w, int h)
{
    struct tap *tx = taps(width, w), *ty = taps(height, h);
    uint8_t *across = malloc((size_t)w * (size_t)height), *out = malloc((size_t)w * (size_t)h);
    for (int y = 0; across && tx && y < height; ++y)
        for (int x = 0; x < w; ++x) {
            uint32_t v = 8192;
            for (int k = 0; k < tx[x].count; ++k) {
                int i = tx[x].from + k;
                v += tx[x].weight[k] * (uint32_t)src[y * width + (i < 0 ? 0 : i >= width ? width - 1 : i)];
            }
            across[y * w + x] = (uint8_t)(v >> 14);
        }
    for (int y = 0; across && out && ty && y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint32_t v = 8192;
            for (int k = 0; k < ty[y].count; ++k) {
                int i = ty[y].from + k;
                v += ty[y].weight[k] * (uint32_t)across[(i < 0 ? 0 : i >= height ? height - 1 : i) * w + x];
            }
            out[y * w + x] = (uint8_t)(v >> 14);
        }
    free(tx), free(ty), free(across);
    return out;
}

/* Covers are drawn again and again: the last ones stay at the sizes they had. */
void ui_image(struct ui_box b, const uint8_t *src, int width, int height)
{
    static struct { uint64_t of; uint8_t *made; } kept[32];
    static unsigned next;
    struct edges e = edges(b), c = inside(e);
    int w = e.x1 - e.x0, h = e.y1 - e.y0;
    uint64_t of = (uint64_t)w << 32 | (uint32_t)h;
    for (int i = 0, n = width * height; i < n; i += n / 509 + 1) of = (of ^ src[i]) * 0x100000001b3ull;
    unsigned at = 0;
    while (at < 32 && (!kept[at].made || kept[at].of != of)) ++at;
    if (at == 32) {
        at = next++ % 32;
        free(kept[at].made);
        kept[at].made = scaled(src, width, height, w, h), kept[at].of = of;
        if (!kept[at].made) return;
    }
    for (int y = c.y0; y < c.y1 && c.x1 > c.x0; ++y)
        memcpy(frame + y * page_w + c.x0, kept[at].made + (y - e.y0) * w + c.x0 - e.x0, (size_t)(c.x1 - c.x0));
}

void ui_picture(struct ui_box b, const uint8_t *src, int width, int height)
{
    ui_image(b, src, width, height);
    if (!base.is_nightmode) return;
    struct edges c = inside(edges(b));
    for (int y = c.y0; y < c.y1; ++y) for (int x = c.x0; x < c.x1; ++x) frame[y * page_w + x] ^= 0xff;
}

/* ---- text ---- */

struct glyph { uint32_t key; short x, y, w, h; int advance; uint8_t *bits; };
static struct glyph sizes[GLYPHS], drawn[GLYPHS]; /* the panel's measures, and the page's letters */
static struct { uint32_t key; int index; } points[GLYPHS];
static uint8_t weight[256]; /* a little heavier, as ink is */

static uint32_t slot(uint32_t key) { return (key * 2654435761u) >> 21; }

static int glyph_index(int face, uint32_t point)
{
    uint32_t key = point << 2 | (uint32_t)face | 1u << 31, at = slot(key);
    if (points[at].key != key) points[at].key = key, points[at].index = stbtt_FindGlyphIndex(&faces[face], (int)point);
    return points[at].index;
}

static struct glyph *place(struct glyph *table, uint32_t key, unsigned *used)
{
    uint32_t at = slot(key);
    while (table[at].key && table[at].key != key) at = (at + 1) % GLYPHS;
    if (table[at].key || ++*used <= GLYPHS * 3 / 4) return &table[at];
    for (unsigned i = 0; i < GLYPHS; ++i) free(table[i].bits); /* start over rather than grow */
    memset(table, 0, GLYPHS * sizeof *table);
    *used = 1;
    return &table[slot(key)];
}

static const struct glyph *measured(int face, int size, int index, float scale)
{
    static unsigned used;
    uint32_t key = (uint32_t)index << 12 | (uint32_t)size << 2 | (uint32_t)face | 1u << 31;
    struct glyph *g = place(sizes, key, &used);
    if (g->key) return g;
    int x0, y0, x1, y1, bearing;
    stbtt_GetGlyphHMetrics(&faces[face], index, &g->advance, &bearing);
    stbtt_GetGlyphBitmapBox(&faces[face], index, scale, scale, &x0, &y0, &x1, &y1);
    g->key = key, g->x = (short)x0, g->y = (short)y0, g->w = (short)(x1 - x0), g->h = (short)(y1 - y0);
    return g;
}

/* A letter at the page's size, from one of four places within a pixel. */
static void draw_glyph(int face, int size, int index, float scale, float x, int y, uint8_t ink)
{
    static unsigned used;
    int whole = (int)floorf(x), part = (int)((x - (float)whole) * 4);
    uint32_t key = (uint32_t)index << 14 | (uint32_t)size << 4 | (uint32_t)part << 2 | (uint32_t)face | 1u << 31;
    struct glyph *g = place(drawn, key, &used);
    if (!g->key) {
        int x0, y0, x1, y1;
        float s = scale * unit, shift = (float)part / 4;
        stbtt_GetGlyphBitmapBoxSubpixel(&faces[face], index, s, s, shift, 0, &x0, &y0, &x1, &y1);
        g->key = key, g->x = (short)x0, g->y = (short)y0, g->w = (short)(x1 - x0), g->h = (short)(y1 - y0);
        if (g->w > 0 && g->h > 0 && (g->bits = malloc((size_t)g->w * (size_t)g->h)))
            stbtt_MakeGlyphBitmapSubpixel(&faces[face], g->bits, g->w, g->h, g->w, s, s, shift, 0, index);
    }
    whole += g->x, y += g->y;
    for (int j = 0; j < g->h && g->bits; ++j) {
        if (y + j < 0 || y + j >= page_h) continue;
        const uint8_t *from = g->bits + j * g->w;
        uint8_t *to = frame + (y + j) * page_w + whole;
        for (int i = whole < 0 ? -whole : 0; i < g->w && whole + i < page_w; ++i)
            if (from[i]) { int c = weight[from[i]]; to[i] = (uint8_t)((to[i] * (255 - c) + ink * c + 127) / 255); }
    }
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

int fbink_print_ot(int, const char *text, const FBInkOTConfig *o, const FBInkConfig *c, FBInkOTFit *fit)
{
    const stbtt_fontinfo *f = &faces[o->style];
    int size = o->size_px, width = W - o->margins.left - o->margins.right, height = H - o->margins.top - o->margins.bottom;
    float scale = stbtt_ScaleForPixelHeight(f, (float)size);
    int base = 0, drop = 0, gap = 0;
    for (int i = 0; i < FACES; ++i) { /* one line height for all of them */
        int up, down, between;
        float s = stbtt_ScaleForPixelHeight(&faces[i], (float)size);
        stbtt_GetFontVMetrics(&faces[i], &up, &down, &between);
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
            const struct glyph *g = measured(o->style, size, index, scale);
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
            const struct glyph *g = measured(o->style, size, index, scale);
            if (x + g->x < 0) x -= x + g->x;
            draw_glyph(o->style, size, index, scale, (float)(left + x) * unit, at_page((float)(y + base)), ink);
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

/* Eight pixels at a time, only rows that differ: e-ink draws what is asked, the page what changed. */
int fbink_refresh(int, uint32_t top, uint32_t left, uint32_t width, uint32_t height, const FBInkConfig *c)
{
    struct edges e = inside(edges((struct ui_box){ (int)left, (int)top, (int)width, (int)height }));
    uint8_t flip = c->is_nightmode ? 255 : 0;
    for (int y = e.y0; y < e.y1 && e.x1 > e.x0; ++y) {
        const uint8_t *from = frame + y * page_w;
        uint8_t *to = shown + y * page_w;
        int a = e.x0, b = e.x1;
        uint64_t eight = flip ? ~0ull : 0, p, q;
        while (a + 8 <= b && (memcpy(&p, from + a, 8), memcpy(&q, to + a, 8), (p ^ eight) == q)) a += 8;
        while (a < b && (uint8_t)(from[a] ^ flip) == to[a]) ++a;
        if (a == b) continue;
        while (b - 8 >= a && (memcpy(&p, from + b - 8, 8), memcpy(&q, to + b - 8, 8), (p ^ eight) == q)) b -= 8;
        while ((uint8_t)(from[b - 1] ^ flip) == to[b - 1]) --b;
        for (int x = a; x < b; ++x) {
            to[x] = from[x] ^ flip;
            page[y * page_w + x] = 0xff000000u | to[x] * 0x010101u;
        }
        if (!hi[y] || a < lo[y]) lo[y] = (short)a;
        if (b > hi[y]) hi[y] = (short)b;
    }
    return 0;
}

void panel_size(int width, int height)
{
    size_t n = (size_t)width * (size_t)height;
    free(frame), free(shown), free(page);
    frame = malloc(n), shown = malloc(n), page = malloc(n * 4);
    memset(frame, 255, n), memset(shown, 255, n), memset(page, 255, n * 4);
    page_w = width, page_h = height, unit = (float)width / W;
    px = frame;
    for (unsigned i = 0; i < GLYPHS; ++i) free(drawn[i].bits);
    memset(drawn, 0, sizeof drawn);
    panel_whole();
}

void panel_whole(void) { for (int y = 0; y < page_h; ++y) lo[y] = 0, hi[y] = (short)page_w; }

/* Rows that differ, in runs; a gap of a few rows joins two. */
int panel_changed(int32_t out[][4])
{
    int n = 0;
    for (int y = 0; y < page_h; ++y) {
        if (!hi[y]) continue;
        int x0 = page_w, x1 = 0, end = y, start = y;
        for (; y < page_h && (hi[y] || y - end < 24 || n == BOXES - 1); ++y) {
            if (!hi[y]) continue;
            if (lo[y] < x0) x0 = lo[y];
            if (hi[y] > x1) x1 = hi[y];
            end = y + 1, hi[y] = 0;
        }
        memcpy(out[n++], (int32_t[4]){ x0, start, x1, end }, sizeof out[0]);
    }
    return n;
}

const uint32_t *panel_pixels(void) { return page; }
uint8_t *ui_pixels(size_t *bytes) { *bytes = (size_t)page_w * (size_t)page_h; return frame; }
uint8_t *panel_jpeg(const uint8_t *bytes, int size, int *width, int *height) { return stbi_load_from_memory(bytes, size, width, height, &(int){ 0 }, 1); }

int fbink_open(void) { return 9; }
int fbink_close(int) { return 0; }
int fbink_init_ereaderos_native_pw4(int, const FBInkConfig *)
{
    if (weight[255]) return 0;
    for (int i = 0; i < 256; ++i) weight[i] = (uint8_t)(255 * powf((float)i / 255, 0.8f) + 0.5f);
    stbtt_InitFont(&faces[FNT_REGULAR], regular, 0), stbtt_InitFont(&faces[FNT_ITALIC], icons, 0), stbtt_InitFont(&faces[FNT_BOLD], bold, 0);
    return 0;
}
void fbink_get_state(const FBInkConfig *, FBInkState *s) { *s = (FBInkState){ W, W, H, 8 }; }
int fbink_add_ot_font(const char *, int) { return 0; }
int fbink_free_ot_fonts(void) { return 0; }
uint8_t *fbink_get_fb_pointer(int, size_t *size) { *size = W * H; return frame; }
int fbink_wait_for_complete(int, uint32_t) { return 0; }
