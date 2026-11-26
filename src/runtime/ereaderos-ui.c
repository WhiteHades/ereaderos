/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Fills, inversions and covers are written straight into the mapped
 * framebuffer; FBInk (GPL-3.0-or-later, NiLuJe) shapes text and drives the
 * EPDC refreshes. Touch is one contact: a tap, or a swipe in one direction. */
#include "ereaderos-ui.h"
#include "ereaderos.h"
#include "fbink.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <linux/fb.h>
#include <unistd.h>

#define FONTS "/opt/koreader/fonts/"

static int fb = -1;
static uint8_t *px;
static size_t stride, mapped;
static FBInkConfig base;
static bool night, flipped; /* the panel itself inverts while a reader in night mode has the screen */
static bool contrast;

int ui_open(void)
{
    if (fb >= 0) return 0;
    fb = fbink_open();
    if (fb < 0) return fb;
    base = (FBInkConfig){ .is_quiet = true, .no_viewport = true, .no_refresh = true, .is_bgless = true };
    FBInkState state;
    size_t size = 0;
    if (ereaderos_panel_portrait(fb) ||
        fbink_init_ereaderos_native_pw4(fb, &base) < 0) goto fail;
    struct fb_var_screeninfo var;
    flipped = !ioctl(fb, FBIOGET_VSCREENINFO, &var) && var.grayscale == 2;
    base.is_nightmode = night != flipped;
    fbink_get_state(&base, &state);
    stride = state.scanline_stride;
    if (state.screen_width != UI_W || state.screen_height != UI_H || state.bpp != 8 ||
        fbink_add_ot_font(FONTS "noto/NotoSans-Regular.ttf", FNT_REGULAR) < 0 ||
        fbink_add_ot_font(FONTS "noto/NotoSans-Bold.ttf", FNT_BOLD) < 0 ||
        fbink_add_ot_font("/usr/share/ereaderos/ereaderos-icons.ttf", FNT_ITALIC) < 0 ||
        !(px = fbink_get_fb_pointer(fb, &size)) || (mapped = size) < stride * UI_H) goto fail;
    return 0;
fail:
    ui_close();
    return -EIO;
}

/* Takes the panel back from an app; true if the app had it inverting (KOReader's night mode). */
bool ui_own(void)
{
    struct fb_var_screeninfo var;
    bool was = false;
    int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    if (!ioctl(fd, FBIOGET_VSCREENINFO, &var) && var.grayscale == 2) {
        was = true;
        var.grayscale = 1;
        var.activate = FB_ACTIVATE_NOW;
        (void)ioctl(fd, FBIOPUT_VSCREENINFO, &var);
    }
    close(fd);
    return was;
}

void ui_night(bool on)
{
    night = on;
    base.is_nightmode = on != flipped;
}

void ui_contrast(bool on) { contrast = on; }

void ui_close(void)
{
    if (fb < 0) return;
    fbink_free_ot_fonts();
    fbink_close(fb);
    fb = -1;
    px = nullptr;
}

bool ui_inside(struct ui_box b, int x, int y)
{
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

static int clip = UI_H;
void ui_clip(int bottom) { clip = bottom; }

/* What runs past the right edge is not drawn. */
static int wide(struct ui_box b) { return b.x + b.w > UI_W ? UI_W - b.x : b.w; }

void ui_fill(struct ui_box b, uint8_t gray)
{
    b.w = wide(b);
    for (int y = 0; y < b.h && b.y + y < clip; ++y) memset(px + (size_t)(b.y + y) * stride + b.x, gray, (size_t)b.w);
}

/* Rounded shapes with smooth edges: each pixel on a curve takes the share of it the shape covers, worked
 * out from its distance to the true outline, so a curve or a ring never shows steps. The panel's sixteen
 * grays carry the shares. Straight runs are whole rows, filled at once. */
static void blend(uint8_t *p, uint8_t gray, float a)
{
    if (a >= 0.998f) *p = gray;
    else if (a > 0.002f) *p = (uint8_t)lrintf((float)*p + ((float)gray - (float)*p) * a);
}
/* How much of pixel x, y a box from x0, y0 to x1, y1 with corners of radius r covers, 0 to 1. */
static float share(float x0, float y0, float x1, float y1, float r, int x, int y)
{
    float hw = (x1 - x0) / 2, hh = (y1 - y0) / 2;
    if (r > hw) r = hw;
    if (r > hh) r = hh;
    if (hw <= 0 || hh <= 0) return 0;
    float qx = fabsf((float)x + 0.5f - x0 - hw) - hw + r, qy = fabsf((float)y + 0.5f - y0 - hh) - hh + r;
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0, in = qx > qy ? qx : qy, d = sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - r;
    return d >= 0.5f ? 0 : d <= -0.5f ? 1 : 0.5f - d;
}

void ui_round(struct ui_box b, int r, uint8_t gray)
{
    int right = b.x + wide(b), edge = r;
    float x0 = (float)b.x, y0 = (float)b.y, x1 = (float)(b.x + b.w), y1 = (float)(b.y + b.h);
    for (int y = b.y; y < b.y + b.h && y < clip; ++y) {
        uint8_t *row = px + (size_t)y * stride;
        if (y - b.y >= edge && b.y + b.h - y > edge) { memset(row + b.x, gray, (size_t)(right - b.x)); continue; }
        int a = b.x + edge, z = b.x + b.w - edge < right ? b.x + b.w - edge : right;
        if (z > a) memset(row + a, gray, (size_t)(z - a));
        else a = z = right;
        for (int x = b.x; x < a && x < right; ++x) blend(row + x, gray, share(x0, y0, x1, y1, (float)r, x, y));
        for (int x = z; x < right; ++x) blend(row + x, gray, share(x0, y0, x1, y1, (float)r, x, y));
    }
}

/* A ring w wide: the box less the box inside it, whose corners are as much smaller. */
void ui_frame(struct ui_box b, int w, int r, uint8_t gray)
{
    int right = b.x + wide(b), edge = (r > w ? r : w) + 1;
    float x0 = (float)b.x, y0 = (float)b.y, x1 = (float)(b.x + b.w), y1 = (float)(b.y + b.h), inner = r > w ? (float)(r - w) : 0;
    for (int y = b.y; y < b.y + b.h && y < clip; ++y) {
        uint8_t *row = px + (size_t)y * stride;
        bool band = y - b.y < w || b.y + b.h - y <= w; /* the top or bottom line, straight between the corners */
        bool middle = y - b.y >= edge && b.y + b.h - y > edge;
        for (int x = b.x; x < right; ++x) {
            bool side = x - b.x < edge || b.x + b.w - x <= edge;
            if (middle && !side) { x = b.x + b.w - edge - 1; continue; } /* the open middle: nothing to draw */
            if (!middle && !side) {
                if (band) { int z = b.x + b.w - edge < right ? b.x + b.w - edge : right; memset(row + x, gray, (size_t)(z - x)); x = z - 1; }
                else x = b.x + b.w - edge - 1;
                continue;
            }
            float part = share(x0, y0, x1, y1, (float)r, x, y) - share(x0 + (float)w, y0 + (float)w, x1 - (float)w, y1 - (float)w, inner, x, y);
            if (part > 0) blend(row + x, gray, part);
        }
    }
}

/* What lies outside the rounded corners, in the page's own gray: a picture's corners rounded. */
void ui_corners(struct ui_box b, int r, uint8_t gray)
{
    int right = b.x + wide(b);
    float x0 = (float)b.x, y0 = (float)b.y, x1 = (float)(b.x + b.w), y1 = (float)(b.y + b.h);
    for (int y = b.y; y < b.y + b.h && y < clip; ++y) {
        if (y - b.y >= r && b.y + b.h - y > r) continue;
        uint8_t *row = px + (size_t)y * stride;
        for (int x = b.x; x < right; ++x) {
            if (x - b.x >= r && b.x + b.w - x > r) { x = b.x + b.w - r - 1; continue; }
            blend(row + x, gray, 1 - share(x0, y0, x1, y1, (float)r, x, y));
        }
    }
}

void ui_picture(struct ui_box b, const uint8_t *src, int width, int height)
{
    ui_image(b, src, width, height);
    if (!base.is_nightmode) return;
    for (int y = b.y; y < b.y + b.h && y < clip; ++y)
        for (uint8_t *p = px + (size_t)y * stride + b.x, *end = p + wide(b); p < end; ++p) *p ^= 0xff;
}

/* Shrunk by half or more: each pixel averages all of the picture under it, so nothing is skipped and
 * edges stay smooth. Less than that: bilinear, in fixed point with 8-bit weights. */
static void ui_image_area(struct ui_box b, const uint8_t *src, int width, int height)
{
    float fx = (float)width / (float)b.w, fy = (float)height / (float)b.h;
    for (int y = 0; y < b.h && b.y + y < clip; ++y) {
        float y0 = (float)y * fy, y1 = y0 + fy;
        uint8_t *out = px + (size_t)(b.y + y) * stride + b.x;
        for (int x = 0; x < wide(b); ++x) {
            float x0 = (float)x * fx, x1 = x0 + fx, sum = 0, area = 0;
            for (int sy = (int)y0; sy < height && (float)sy < y1; ++sy) {
                float wy = fminf(y1, (float)sy + 1) - fmaxf(y0, (float)sy);
                for (int sx = (int)x0; sx < width && (float)sx < x1; ++sx) {
                    float wt = wy * (fminf(x1, (float)sx + 1) - fmaxf(x0, (float)sx));
                    sum += wt * src[(size_t)sy * (size_t)width + (size_t)sx], area += wt;
                }
            }
            out[x] = (uint8_t)lrintf(area > 0 ? sum / area : 255);
        }
    }
}

/* Fixed point with 8-bit weights: every product stays inside 32 bits. */
void ui_image(struct ui_box b, const uint8_t *src, int width, int height)
{
    if (b.w > 0 && b.h > 0 && (width >= 2 * b.w || height >= 2 * b.h)) { ui_image_area(b, src, width, height); return; }
    uint32_t sx = ((uint32_t)(width - 1) << 16) / (uint32_t)(b.w > 1 ? b.w - 1 : 1);
    uint32_t sy = ((uint32_t)(height - 1) << 16) / (uint32_t)(b.h > 1 ? b.h - 1 : 1);
    for (int y = 0; y < b.h && b.y + y < clip; ++y) {
        uint32_t fy = (uint32_t)y * sy, wy = (fy >> 8) & 255;
        const uint8_t *r0 = src + (size_t)(fy >> 16) * (size_t)width;
        const uint8_t *r1 = (int)(fy >> 16) + 1 < height ? r0 + width : r0;
        uint8_t *out = px + (size_t)(b.y + y) * stride + b.x;
        for (uint32_t x = 0, fx = 0; x < (uint32_t)wide(b); ++x, fx += sx) {
            uint32_t i = fx >> 16, j = (int)i + 1 < width ? i + 1 : i, wx = (fx >> 8) & 255;
            uint32_t top = r0[i] * (256 - wx) + r0[j] * wx, bottom = r1[i] * (256 - wx) + r1[j] * wx;
            out[x] = (uint8_t)((top * (256 - wy) + bottom * wy) >> 16);
        }
    }
}

static bool fits(const char *s, FBInkOTConfig *ot, FBInkConfig *c, FBInkOTFit *fit, int lines)
{
    int r = fbink_print_ot(fb, s, ot, c, fit);
    return r >= 0 && fit->computed_lines <= lines && !fit->truncated;
}

bool ui_words_fit(const char *text, int width, int size, enum ui_font font)
{
    char word[128];
    FBInkConfig c = base;
    for (const char *p = text; *(p += strspn(p, " "));) {
        size_t n = strcspn(p, " ");
        snprintf(word, sizeof word, "%.*s", (int)(n < sizeof word - 1 ? n : sizeof word - 1), p);
        p += n;
        FBInkOTConfig ot = { .margins = { .bottom = (short)(UI_H - size * 2), .right = (short)(UI_W - width) }, .size_px = (unsigned short)size,
                             .padding = NO_PADDING, .no_truncation = true, .compute_only = true, .style = font == UI_BOLD ? FNT_BOLD : FNT_REGULAR };
        FBInkOTFit fit = {};
        if (!fits(word, &ot, &c, &fit, 1)) return false;
    }
    return true;
}

int ui_text_lines(const char *text, int width, int size, enum ui_font font)
{
    FBInkConfig c = base;
    FBInkOTConfig ot = { .margins = { .right = (short)(UI_W - width) }, .size_px = (unsigned short)size, .padding = NO_PADDING,
                         .no_truncation = true, .compute_only = true, .style = font == UI_BOLD ? FNT_BOLD : FNT_REGULAR };
    FBInkOTFit fit = {};
    if (!*text) return 0;
    return fbink_print_ot(fb, text, &ot, &c, &fit) >= 0 ? (int)fit.computed_lines : 99; /* more than a page holds */
}

/* FBInk's line, as it sets it: the baseline the ascent below the top (rounded up), then the descent (rounded
 * down), at 1069 and 293 of 1362 units, Noto's metrics and the icons' alike. */
static int ascent_px(int size) { return (int)ceilf((float)size * 1069.0f / 1362.0f); }
int ui_baseline(struct ui_box b, int size)
{
    int line = ascent_px(size) + (int)((float)size * 293.0f / 1362.0f);
    return b.y + (b.h - line) / 2 + ascent_px(size);
}

struct ui_box ui_mark(struct ui_box b, int middle, const char *mark, int low, int high, int height, enum ui_align align, uint8_t gray)
{
    int size = height * 1362 / (high - low), above = (int)lroundf((float)(low + high) * (float)size / 2724.0f); /* the ink's middle, over the baseline */
    /* Two lines allowed, so the line starts at the box's top instead of centring: its baseline is then exact. */
    return ui_text((struct ui_box){ b.x, middle + above - ascent_px(size), b.w, 2 * size }, mark, size, UI_ICON, align, gray, 2);
}

struct ui_box ui_text(struct ui_box b, const char *text, int size, enum ui_font font,
                     enum ui_align align, uint8_t gray, int lines)
{
    char s[2048]; /* a whole paragraph: a description's longest runs past 600 bytes */
    size_t n = strnlen(text, sizeof s - 4);
    const struct ui_box none = { b.x + b.w, b.y, 0, 0 };
    if (!n) return none;
    if (b.y + b.h > clip) {
        if (lines > 1 && (clip - b.y) * 5 / (size * 7) < lines) lines = (clip - b.y) * 5 / (size * 7);
        if (lines == 1 && b.y + (b.h + size * 7 / 5) / 2 > clip) lines = 0;
        if (lines < 1) return none;
        if (lines > 1) b.h = clip - b.y;
    }
    /* One line always gets its line height, grown evenly around the box's
     * centre, so a larger interface size never drops a label. */
    int need = size * 7 / 5 + 2;
    if (lines == 1 && b.h < need) { b.y -= (need - b.h) / 2; b.h = need; }
    if (b.y < 0) b.y = 0;
    if (b.y + b.h > UI_H) b.y = UI_H - b.h;
    memcpy(s, text, n);
    s[n] = '\0';
    FBInkOTConfig ot = {
        .margins = { .top = (short)b.y, .bottom = (short)(UI_H - b.y - b.h),
                     .left = (short)b.x, .right = (short)(UI_W - b.x - b.w) },
        .size_px = (unsigned short)size, .padding = NO_PADDING, .no_truncation = true, .compute_only = true,
        .style = font == UI_BOLD ? FNT_BOLD : font == UI_ICON ? FNT_ITALIC : FNT_REGULAR,
    };
    FBInkConfig c = base;
    /* White text is black text inverted; the palette has no white foreground. */
    c.fg_color = (FG_COLOR_INDEX_T)(gray == 255 || contrast ? 0 : gray / 17);
    c.is_inverted = gray == 255;
    c.is_centered = align == UI_CENTER;
    c.is_halfway = lines == 1;
    FBInkOTFit fit = {};
    if (!fits(s, &ot, &c, &fit, lines)) {
        /* Longest prefix, cut at a UTF-8 boundary, that fits with an ellipsis. */
        size_t low = 1, high = n, best = 0;
        char cut[sizeof s];
        while (low <= high) {
            size_t mid = (low + high) / 2, at = mid;
            while (at > 0 && (s[at] & 0xc0) == 0x80) --at;
            memcpy(cut, s, at);
            memcpy(cut + at, "\u2026", sizeof "\u2026");
            if (at && fits(cut, &ot, &c, &fit, lines)) { best = at; low = mid + 1; }
            else high = mid - 1;
        }
        if (!best) return none;
        while (best > 1 && s[best - 1] == ' ') --best;
        memcpy(s + best, "\u2026", sizeof "\u2026");
        fits(s, &ot, &c, &fit, lines);
    }
    if (align == UI_RIGHT) ot.margins.left = (short)(b.x + b.w - fit.bbox.width);
    ot.compute_only = false;
    fbink_update_pen_colors(&c);
    fbink_print_ot(fb, s, &ot, &c, &fit);
    int w = fit.bbox.width, h = fit.bbox.height;
    return (struct ui_box){ align == UI_RIGHT ? ot.margins.left : align == UI_CENTER ? b.x + (b.w - w) / 2 : b.x,
                            lines == 1 ? b.y + (b.h - h) / 2 : b.y, w, h };
}

/* The panel recorder: while it is on, every refresh is kept with its pixels and the moment it was asked
 * for, so a computer can rebuild what the e-ink showed, frame by frame (scripts/record.sh). In memory under
 * /run, and it stops at 64 MB. */
static int recording = -1;
void ui_record(const char *path)
{
    if (recording >= 0) close(recording), recording = -1;
    if (path) recording = open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
}
static void record(struct ui_box b, enum ui_wave wave)
{
    struct stat st;
    struct timespec now;
    if (b.w <= 0 || b.h <= 0 || fstat(recording, &st) || st.st_size > 64 << 20) return;
    clock_gettime(CLOCK_MONOTONIC, &now);
    struct { char magic[4]; uint32_t ms; int16_t x, y, w, h; uint8_t wave, pad[3]; } head = {
        { 'E', 'R', 'E', 'C' }, (uint32_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000), (int16_t)b.x, (int16_t)b.y, (int16_t)b.w, (int16_t)b.h, wave, {} };
    size_t size = sizeof head + (size_t)b.w * (size_t)b.h;
    uint8_t *one = malloc(size); /* one write: the record lands whole */
    if (!one) return;
    memcpy(one, &head, sizeof head);
    for (int y = 0; y < b.h; ++y) memcpy(one + sizeof head + (size_t)y * (size_t)b.w, px + (size_t)(b.y + y) * stride + (size_t)b.x, (size_t)b.w);
    (void)!write(recording, one, size);
    free(one);
}

int ui_show(struct ui_box b, enum ui_wave wave)
{
    if (recording >= 0) record(b, wave);
    FBInkConfig c = base;
    c.wfm_mode = wave == UI_FAST ? WFM_DU : WFM_GC16;
    c.is_flashing = wave == UI_FLASH;
    int r = fbink_refresh(fb, (uint32_t)b.y, (uint32_t)b.x, (uint32_t)b.w, (uint32_t)b.h, &c);
    return r < 0 || wave < UI_CLEAN ? r : fbink_wait_for_complete(fb, LAST_MARKER);
}

/* The framebuffer holds several screens and the EPDC reads an update at the screen it is panned to. */
static bool pan(unsigned y)
{
    struct fb_var_screeninfo var;
    if (mapped < stride * (UI_H + y) || ioctl(fb, FBIOGET_VSCREENINFO, &var) || var.yres_virtual < UI_H + y) return false;
    var.yoffset = y;
    return !ioctl(fb, FBIOPAN_DISPLAY, &var);
}

bool ui_show_aside(const uint8_t *image, enum ui_wave wave)
{
    if (mapped < 2 * stride * UI_H) return false;
    memcpy(px + stride * UI_H, image, stride * UI_H);
    if (!pan(UI_H)) return false;
    if (ui_show((struct ui_box){ 0, 0, UI_W, UI_H }, wave) >= 0) return true;
    (void)pan(0); /* the panel refused it: back where everything else draws */
    return false;
}

void ui_show_back(void) { (void)pan(0); }

uint8_t *ui_pixels(size_t *bytes)
{
    *bytes = stride * UI_H;
    return px;
}

static struct { int x, y, x0, y0, slot; bool down, started, up, multi, lifted, pressed; uint16_t others; int64_t since_us; } touch;
constexpr int64_t HOLD_US = 500000;
static int grab = UI_H;
static struct ui_box grab_box;
void ui_input_grab(int top, struct ui_box box) { grab = top, grab_box = box; }

/* A keyboard takes every finger that lands on it, each on its own: a key goes down at the first report of its
 * contact and up when that contact lifts, so a finger that lands before the last one lifts loses nothing. */
static struct ui_box keys;
static struct { int16_t x[16], y[16]; uint16_t fresh, held, lifting; } k;
void ui_input_keys(struct ui_box box) { keys = box; }

static bool key_event(struct ui_touch *out)
{
    for (uint16_t *set = &k.lifting; ; set = &k.fresh) {
        if (*set) {
            int s = __builtin_ctz(*set), x = s ? k.x[s] : touch.x, y = s ? k.y[s] : touch.y;
            *set &= (uint16_t)(*set - 1);
            if (set == &k.lifting) { *out = (struct ui_touch){ UI_KEYUP, x, y, x, y }; return true; }
            if (!keys.w || !ui_inside(keys, x, y)) return key_event(out);
            k.held |= (uint16_t)(1u << s);
            if (!s) touch.down = false; /* the gesture under it is the key's */
            *out = (struct ui_touch){ UI_KEY, x, y, x, y };
            return true;
        }
        if (set == &k.fresh) return false;
    }
}

/* The kernel keeps each slot's last position and sends only changes, so a new
 * reader starts from the panel's current slot and coordinates. */
int ui_input_open(void)
{
    int fd = ereaderos_touch_open(O_RDONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    (void)ioctl(fd, EVIOCGRAB, 1); /* the shell's alone while it shows: a warm app hears nothing meant for Home */
    ui_input_forget(fd);
    return fd;
}

/* Drops what the panel queued and starts again from its slots as they are now: after a sleep, a touch
 * that began before it is not continued. */
static int touch_fd = -1;
static bool dropped;
static void resync(void);

void ui_input_forget(int fd)
{
    struct input_event old[64];
    while (read(fd, old, sizeof old) > 0) {}
    touch_fd = fd, dropped = false;
    resync();
}

/* The slots as the panel holds them now: which fingers are down, and where slot 0 stands. */
static void resync(void)
{
    struct input_absinfo slot;
    struct { uint32_t code; int32_t value[16]; } x = { .code = ABS_MT_POSITION_X }, y = { .code = ABS_MT_POSITION_Y },
        id = { .code = ABS_MT_TRACKING_ID };
    touch = (typeof(touch)){};
    if (ioctl(touch_fd, EVIOCGABS(ABS_MT_SLOT), &slot) || ioctl(touch_fd, EVIOCGMTSLOTS(sizeof x), &x) < 0 || ioctl(touch_fd, EVIOCGMTSLOTS(sizeof y), &y) < 0) return;
    touch.slot = slot.value, touch.x = x.value[0], touch.y = y.value[0];
    if (ioctl(touch_fd, EVIOCGMTSLOTS(sizeof id), &id) >= 0) /* only the slots the panel has */
        for (int i = 1; i <= slot.maximum && i < 16; ++i) if (id.value[i] >= 0) touch.others |= (uint16_t)(1u << i);
}

/* Slot 0 is the gesture; any second contact cancels it. The kernel drops a
 * coordinate equal to the slot's last one, even for a new contact, so the
 * position carries over between touches and the start is read at the first
 * report after the contact begins. */
bool ui_input_feed(const struct input_event *e, struct ui_touch *out)
{
    /* After a lost queue, events up to the next report are partial; then the slots are read again. */
    if (dropped) {
        if (e->type == EV_SYN && e->code == SYN_REPORT) dropped = false, resync();
        return false;
    }
    if (e->type == EV_ABS) {
        uint16_t bit = (uint16_t)(1u << (touch.slot & 15));
        if (e->code == ABS_MT_TRACKING_ID && e->value >= 0) k.fresh |= bit;
        else if (e->code == ABS_MT_TRACKING_ID) k.fresh &= (uint16_t)~bit, k.lifting |= k.held & bit, k.held &= (uint16_t)~bit;
        else if (touch.slot && e->code == ABS_MT_POSITION_X) k.x[touch.slot & 15] = (int16_t)e->value;
        else if (touch.slot && e->code == ABS_MT_POSITION_Y) k.y[touch.slot & 15] = (int16_t)e->value;
        if (e->code == ABS_MT_SLOT) touch.slot = e->value;
        else if (touch.slot) { /* other fingers, kept until each lifts */
            uint16_t bit = (uint16_t)(1u << (touch.slot & 15));
            if (e->code == ABS_MT_TRACKING_ID && e->value >= 0) touch.others |= bit, touch.multi = true;
            else if (e->code == ABS_MT_TRACKING_ID) touch.others &= (uint16_t)~bit;
        } else if (e->code == ABS_MT_TRACKING_ID) {
            if (e->value >= 0) touch.down = true, touch.started = touch.up = touch.lifted = touch.pressed = false, touch.multi = touch.others;
            else touch.up = touch.down;
        } else if (e->code == ABS_MT_POSITION_X) touch.x = e->value;
        else if (e->code == ABS_MT_POSITION_Y) touch.y = e->value;
        return false;
    }
    if (e->type != EV_SYN) return false;
    if (e->code == SYN_DROPPED) {
        k.lifting |= k.held, k.held = k.fresh = 0; /* keys down come up */
        bool held = touch.down && touch.lifted;
        touch.down = touch.up = touch.lifted = false, dropped = true;
        *out = (struct ui_touch){};
        return held;
    }
    if (e->code == SYN_REPORT && key_event(out)) return true;
    if (e->code != SYN_REPORT || !touch.down) return false;
    int64_t now_us = (int64_t)e->time.tv_sec * 1000000 + e->time.tv_usec;
    if (!touch.started) {
        touch.started = true, touch.x0 = touch.x, touch.y0 = touch.y, touch.since_us = now_us;
        touch.lifted = (touch.y0 >= grab || ui_inside(grab_box, touch.x0, touch.y0)) && !touch.multi; /* two fingers lift nothing */
        if (touch.lifted && !touch.up) { *out = (struct ui_touch){ UI_LIFT, touch.x0, touch.y0, touch.x, touch.y }; return true; }
    }
    if (!touch.up) {
        if (touch.lifted && touch.multi) { touch.lifted = false; *out = (struct ui_touch){ UI_NONE, touch.x0, touch.y0, touch.x, touch.y }; return true; }
        if (touch.lifted) *out = (struct ui_touch){ UI_DRAG, touch.x0, touch.y0, touch.x, touch.y };
        return touch.lifted;
    }
    touch.down = touch.up = false;
    int dx = touch.x - touch.x0, dy = touch.y - touch.y0, ax = abs(dx), ay = abs(dy);
    enum ui_gesture g = touch.multi ? UI_NONE
        : ax < 40 && ay < 40 ? (now_us - touch.since_us >= HOLD_US ? UI_HOLD : UI_TAP)
        : ax > ay ? (dx < 0 ? UI_LEFT_SWIPE : UI_RIGHT_SWIPE)
        : (dy > 0 ? UI_DOWN_SWIPE : UI_UP_SWIPE);
    *out = (struct ui_touch){ g, touch.x0, touch.y0, touch.x, touch.y };
    return g != UI_NONE || touch.lifted;
}

int ui_input_lift(int64_t now_us, struct ui_touch *out)
{
    if (!touch.down || !touch.started || touch.pressed || touch.multi || abs(touch.x - touch.x0) >= 40 || abs(touch.y - touch.y0) >= 40) return -1;
    if (now_us - touch.since_us < HOLD_US) return (int)((HOLD_US - now_us + touch.since_us) / 1000 + 1);
    /* Held still: a contact not yet owned is lifted; one owned from its first report is told it is held, once. */
    *out = (struct ui_touch){ touch.lifted ? UI_PRESS : UI_LIFT, touch.x0, touch.y0, touch.x, touch.y };
    touch.lifted = touch.pressed = true;
    return 0;
}
