/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The checker: the interface itself, opened on every page it has, at every text
 * size, and held to the rules below; then each story in stories.h, done as a
 * reader would do it. A new rule or story is a few lines here. tools/check/check.sh runs it. */
#include <stdarg.h>
#include "../../src/runtime/ereaderos-ui.h"
/* Everything drawn, shown or looked for goes through here first. */
static void ck_fill(struct ui_box b, uint8_t gray);
static void ck_round(struct ui_box b, int radius, uint8_t gray);
static struct ui_box ck_text(struct ui_box b, const char *text, int px, enum ui_font font, enum ui_align align, uint8_t gray, int lines);
static int ck_show(struct ui_box b, enum ui_wave wave);
static bool ck_inside(const char *from, struct ui_box b, int x, int y);
#define ui_fill ck_fill
#define ui_round ck_round
#define ui_text ck_text
#define ui_show ck_show
#define ui_inside(b, x, y) ck_inside(__func__, b, x, y)
#include "../../site/live/live.c"
#undef ui_fill
#undef ui_round
#undef ui_text
#undef ui_show
#undef ui_inside
#include "../../site/live/fbink.h"
#include <wasi/api.h>

/* The disk in memory stands where the real one is; results go to the real one. */
__attribute__((import_module("wasi_snapshot_preview1"), import_name("fd_write"))) extern int32_t host_write(int32_t, const __wasi_ciovec_t *, int32_t, __wasi_size_t *);
__attribute__((import_module("wasi_snapshot_preview1"), import_name("proc_exit"))) extern void host_exit(int32_t);
[[gnu::format(printf, 1, 2)]] static void say(const char *format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(line, sizeof line, format, args);
    va_end(args);
    __wasi_size_t done;
    (void)host_write(1, &(__wasi_ciovec_t){ (const uint8_t *)line, (__wasi_size_t)(n < (int)sizeof line ? n : (int)sizeof line - 1) }, 1, &done);
}

/* ---- what is on the screen ---- */

struct shown { char text[96]; struct ui_box in, at; int px, lines; uint8_t gray; enum ui_font font; enum ui_align align; bool cut; };
static struct shown on[256];
static struct { struct ui_box box; } target[128];
static size_t on_n, target_n;
static int flashes, refreshes_seen;
static bool probing;
static int probe_block = -1, probe_seen; /* Home finds the block under a finger first: the probe lands on block k */
static char where[256];

static bool icon(const struct shown *s) { return s->font == UI_ICON; }
static bool within(struct ui_box a, struct ui_box b) { return a.x >= b.x && a.y >= b.y && a.x + a.w <= b.x + b.w && a.y + a.h <= b.y + b.h; }

static void cover(struct ui_box b)
{
    size_t k = 0;
    for (size_t i = 0; i < on_n; ++i) {
        struct ui_box a = on[i].at;
        if (!ui_inside(b, a.x + a.w / 2, a.y + a.h / 2)) on[k++] = on[i];
    }
    on_n = k;
}

/* ---- what is wrong ---- */

static char seen[512][200];
static size_t wrong, seen_n;
static bool shooting; /* the shots own the output: a wrong step stops them */
[[gnu::format(printf, 2, 3)]] static void fail(const char *rule, const char *format, ...)
{
    char whole[200], what[140];
    va_list args;
    va_start(args, format);
    vsnprintf(what, sizeof what, format, args);
    va_end(args);
    int n = snprintf(whole, sizeof whole, "%s: %s\n", rule, what);
    if (shooting) host_write(2, &(__wasi_ciovec_t){ (const uint8_t *)whole, (__wasi_size_t)n }, 1, &(__wasi_size_t){}), host_exit(1);
    for (size_t i = 0; i < seen_n; ++i) if (!strcmp(seen[i], whole)) return;
    if (seen_n < 512) strcpy(seen[seen_n++], whole);
    ++wrong;
    say("%-10s %-60s %s, %s, %s\n", rule, what, where, choice_name(TEXT_SIZE), line_names[line]);
}

static void ck_fill(struct ui_box b, uint8_t gray)
{
    if (b.x < 0 || b.y < 0 || b.x + b.w > UI_W) fail("off screen", "a fill at %d,%d %dx%d", b.x, b.y, b.w, b.h);
    if (gray % 0x11) fail("gray", "0x%02x is not one of the panel's sixteen", gray);
    if (gray == 255) cover(b);
    ui_fill(b, gray);
}

static void ck_round(struct ui_box b, int radius, uint8_t gray)
{
    if (gray % 0x11) fail("gray", "0x%02x is not one of the panel's sixteen", gray);
    if (gray == 255) cover(b); /* a white card, rounded too, hides what it is drawn over */
    if (radius > b.h / 2 + 1 && radius > b.w / 2 + 1) fail("corner", "radius %d in %dx%d", radius, b.w, b.h);
    ui_round(b, radius, gray);
}

static struct ui_box ck_text(struct ui_box b, const char *text, int px, enum ui_font font, enum ui_align align, uint8_t gray, int lines)
{
    struct ui_box at = ui_text(b, text, px, font, align, gray, lines);
    if (!text[strspn(text, " ")]) return at;
    if (!at.w && b.y + b.h / 2 < NAV - px) fail("not drawn", "\"%s\" found no room in %dx%d", text, b.w, b.h);
    if (!at.w || on_n == sizeof on / sizeof *on) return at;
    struct shown *s = &on[on_n++];
    *s = (struct shown){ .in = b, .at = at, .px = px, .lines = lines, .gray = gray, .font = font, .align = align };
    snprintf(s->text, sizeof s->text, "%s", text);
    /* The box it found room in: one line may grow evenly around its middle. */
    int need = px * 7 / 5 + 2;
    if (lines == 1 && b.h < need) b.y -= (need - b.h) / 2, b.h = need;
    if (b.y < 0) b.y = 0;
    if (b.y + b.h > UI_H) b.h = UI_H - b.y;
    FBInkOTConfig ot = { .margins = { .top = (short)b.y, .bottom = (short)(UI_H - b.y - b.h), .left = (short)b.x, .right = (short)(UI_W - b.x - b.w) },
                         .size_px = (unsigned short)px, .no_truncation = true, .compute_only = true,
                         .style = font == UI_BOLD ? FNT_BOLD : font == UI_ICON ? FNT_ITALIC : FNT_REGULAR };
    FBInkConfig c = {};
    FBInkOTFit fit = {};
    s->cut = fbink_print_ot(0, text, &ot, &c, &fit) < 0 || fit.truncated || fit.computed_lines > lines;
    return at;
}

static int ck_show(struct ui_box b, enum ui_wave wave)
{
    ++refreshes_seen;
    flashes += wave == UI_FLASH;
    if (wave == UI_FLASH && b.y > 0 && b.y + b.h > NAV && !typing()) fail("refresh", "the line of places flashes");
    return ui_show(b, wave);
}

static bool ck_inside(const char *from, struct ui_box b, int x, int y)
{
    if (!probing) return ui_inside(b, x, y);
    if (!strcmp(from, "on_home") && probe_block >= 0) return probe_seen++ == probe_block;
    if (!strcmp(from, "press_shape") && target_n < sizeof target / sizeof *target) target[target_n++].box = b;
    return false;
}

/* ---- the reader's hand ---- */

double live_now(void) { return 1795574460e3; } /* a Wednesday morning */
static double clock_ms = 1e6;
static int zone = 360, text_size, line_style, night;

static void start_over(void)
{
    char config[96];
    snprintf(config, sizeof config, "library_grid=1\nwifi=1\nfrontlight=12\nutc_minutes=%d\ninterface_size=%d\nline=%d\ndark=%d\n", zone, text_size, line_style, night);
    disk_put(EREADEROS_CONFIG, config, strlen(config), 0);
    disk_put(KO_HOME "/settings/collection.lua", "return {\n}\n", 11, 0);
    static const char opened_books[] = "return {\n    [1] = {\n        [\"file\"] = \"" DOCS "The Count of Monte Cristo - Alexandre Dumas.epub\",\n    },\n    [2] = {\n        [\"file\"] = \"" DOCS "Dracula - Bram Stoker.epub\",\n    },\n}\n";
    disk_put(KO_HOME "/history.lua", opened_books, sizeof opened_books - 1, 0);
    *shelf_name = '\0';
    launching = asleep = stats_open = searching = dock = sheet = setup_on = false;
    memset(&pin, 0, sizeof pin);
    details = -1, panel = NO_PANEL, panel_page = 0, dialog = NO_DIALOG, key_layer = 0; /* nothing of the last page carries over */
    discover.n = 0, discover.page = 0, discover.typing = discover.picking = discover.telling = false, discover.getting = discover.about = SIZE_MAX, *discover.query = '\0';
    snprintf(discover.shelf, sizeof discover.shelf, "popular"), discover.number = 1;
    tab = HOME, shelf = ALL, order = BY_RECENT, page = home_top = home_depth = app_page = 0, grid = true, settings_page = TOP;
    memset(shelves.page, 0, sizeof shelves.page);
    snprintf(folder, sizeof folder, LIBRARY);
    *query = *password = *new_name = *wifi_note = '\0';
    wifi_refresh();
    on_n = 0;
    home();
}

static void touch_at(int kind, int x, int y) { (void)live_touch(kind, x, y, clock_ms += 20); }
static void tap_at(int x, int y) { flashes = refreshes_seen = 0; clock_ms += 400; touch_at(0, x, y), touch_at(2, x, y); }
static void press_icon_at(struct ui_box b) { tap_at(b.x + b.w / 2, b.y + b.h / 2); }
static void hold_at(int x, int y) { clock_ms += 400; touch_at(0, x, y); clock_ms += 600; live_lift(clock_ms); touch_at(2, x, y); }
static void swipe(int x, int y, int to_x, int to_y) { clock_ms += 400; touch_at(0, x, y), touch_at(1, to_x, to_y), touch_at(2, to_x, to_y); }
static void drag_to(int x, int y, int to_x, int to_y)
{
    clock_ms += 400;
    touch_at(0, x, y);
    clock_ms += 600;
    live_lift(clock_ms);
    for (int i = 1; i <= 4; ++i) touch_at(1, x + (to_x - x) * i / 4, y + (to_y - y) * i / 4);
    touch_at(2, to_x, to_y);
}

/* ---- the rules ---- */

static bool from_books(const char *s)
{
    for (int i = 0; i < BOOKS; ++i) if (strstr(books[i].title, s) || strstr(s, books[i].title) || strstr(s, books[i].name) || strstr(s, books[i].author)) return true;
    for (size_t i = 0; i < discover.n; ++i) /* what a source sends is its books' own words, as the library's are */
        if (!strcmp(s, discover.found[i].title) || (*discover.found[i].author && strstr(s, discover.found[i].author))) return true;
    if (*s && (strstr(discover.description, s) || strstr(discover.abstract, s))) return true; /* and what it says of them */
    for (int i = 0; i < CITIES; ++i) if (!strcmp(s, cities[i].name)) return true; /* a place is named as it is */
    /* A highlight's place: its chapter, from the book, then ", Page N". */
    const char *page = strstr(s, ", Page ");
    char chapter[200];
    if (page && page > s && (size_t)(page - s) < sizeof chapter) {
        snprintf(chapter, sizeof chapter, "%.*s", (int)(page - s), s);
        if (strstr(notes_text, chapter)) return true;
    }
    return strstr(notes_text, s) || strstr(s, ".epub");
}

static const char *label(int x, int y, struct ui_box b);
static void check_text(const struct shown *s)
{
    const int words[] = { sz.caption, sz.body, sz.title, sz.headline, sz.display }, marks[] = { sz.small, sz.small + 6, sz.icon, sz.large };
    bool right = false;
    struct ui_box a = s->at;
    if (icon(s)) {
        for (size_t i = 0; i < 4; ++i) right |= s->px == marks[i];
        if (!right && s->px < 160 && !ui_inside((struct ui_box){ 0, BAR, UI_W, NAV - BAR }, a.x, a.y)) fail("icon size", "U+%s at %d", s->text, s->px);
    } else {
        for (size_t i = 0; i < 5; ++i) right |= s->px == words[i];
        if (!right && !from_books(s->text)) fail("text size", "\"%s\" at %d is none of the five", s->text, s->px);
        if (s->gray > 0x77 && s->gray != 255) fail("contrast", "\"%s\" in 0x%02x is too pale to read", s->text, s->gray);
    }
    if (s->gray % 0x11) fail("gray", "\"%s\" in 0x%02x", s->text, s->gray);
    if (a.x < 16 || a.x + a.w > UI_W - 16 || a.y < 0 || a.y + a.h > UI_H) fail("margin", "\"%s\" at %d to %d", s->text, a.x, a.x + a.w);
    /* The page and the bottom bar keep the 48 px margins, at both ends. */
    if (a.y >= BAR && !typing() && (a.x < M - 8 || a.x + a.w > UI_W - M + 8)) fail("margin", "\"%s\" past the page's margin at %d to %d", s->text, a.x, a.x + a.w);
    if (s->cut && !icon(s) && !from_books(s->text)) fail("cut", "\"%s\" does not fit its %dx%d", s->text, s->in.w, s->in.h);
    if (icon(s)) return;
    /* Words: plain, quiet, sentence case. */
    if (strchr(s->text, '!')) fail("wording", "\"%s\" shouts", s->text);
    if (strstr(s->text, "—") || strstr(s->text, "  ") || strstr(s->text, "→")) fail("wording", "\"%s\" has a dash, an arrow or two spaces", s->text);
    static const char *const heavy[] = { "please", "Please", "simply", "Oops", "Sorry", "successfully", "in order to", "Are you sure", "Bottom line", "Status bar", "on the line" };
    for (size_t i = 0; i < sizeof heavy / sizeof *heavy; ++i) if (strstr(s->text, heavy[i])) fail("wording", "\"%s\" says \"%s\"", s->text, heavy[i]);
    if (from_books(s->text) || strlen(s->text) < 3) return;
    static const char *const names[] = { "Wi-Fi", "LocalSend", "KOReader", "Terminal", "Linux", "Kindle", "Home", "Library", "Discover", "Files", "Apps", "Settings", "UTC", "EPUB",
                                         "MB", "GB", "KB", "Cafe", "ID", "IP", "SSH", "USB", "OK", "CPU", "Page", "KUAL", "Start ereaderOS", "AM", "PM", "Standard Ebooks", "Ebooks", "Project Gutenberg", "Gutenberg", "EPUB", "AZW3", "MOBI", "PDF", "PIN" };
    int capitals = 0;
    for (const char *c = strchr(s->text, ' '); c && c[1]; c = strchr(c + 1, ' ')) {
        bool named = c[1] < 'A' || c[1] > 'Z' || (c > s->text && strchr(".:,?", c[-1]));
        for (size_t i = 0; i < sizeof names / sizeof *names; ++i) named |= !strncmp(c + 1, names[i], strlen(names[i]));
        static const char *const days[] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun", "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
        for (size_t i = 0; i < 19; ++i) named |= !strncmp(c + 1, days[i], 3);
        capitals += !named;
    }
    if (capitals) fail("wording", "\"%s\" is not in sentence case", s->text);
}

static void check_page(void)
{
    int sizes[16] = {}, kinds = 0, titles = 0;
    for (size_t i = 0; i < on_n; ++i) {
        check_text(&on[i]);
        for (size_t j = 0; j < i && icon(&on[i]); ++j) /* one mark, one meaning: not twice in a row */
            if (icon(&on[j]) && !strcmp(on[i].text, on[j].text) && abs(on[i].at.y - on[j].at.y) < 24 && on[i].at.y > BAR && on[i].at.y < NAV)
                fail("twin", "the same mark twice in the row at %d (%s)", on[i].at.y, label(on[i].at.x - 40, on[i].at.y + 16, on[i].in));
        /* One way to search, wherever it is drawn: the bottom bar's own, never a second on the page. */
        if (icon(&on[i]) && !strcmp(on[i].text, UI_SEARCH))
            for (size_t j = 0; j < i; ++j)
                if (icon(&on[j]) && !strcmp(on[j].text, UI_SEARCH)) fail("twice", "two ways to search, at %d and %d", on[j].at.y, on[i].at.y);
        if (icon(&on[i])) continue;
        titles += on[i].px == sz.display && on[i].at.y < BAR + HEAD;
        int k = 0;
        while (k < kinds && sizes[k] != on[i].px) ++k;
        if (k == kinds && kinds < 16 && !from_books(on[i].text)) sizes[kinds++] = on[i].px;
        for (size_t j = 0; j < i; ++j) {
            struct ui_box a = on[i].at, b = on[j].at;
            if (icon(&on[j])) continue;
            int w = (a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w) - (a.x > b.x ? a.x : b.x);
            int h = (a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h) - (a.y > b.y ? a.y : b.y), least = a.h < b.h ? a.h : b.h;
            if (w > 4 && h > least * 2 / 5 && !dialog && !sheet) fail("overlap", "\"%s\" runs into \"%s\"", on[i].text, on[j].text);
        }
    }
    if (kinds > 5) fail("hierarchy", "%d text sizes on one page", kinds);
    if (titles > 1) fail("hierarchy", "%d page titles", titles);
}

static void check_targets(void)
{
    for (size_t i = 0; i < target_n; ++i) {
        struct ui_box b = target[i].box;
        if (b.w < 72 || b.h < 64) fail("touch", "a target of %dx%d at %d,%d is under 6 mm", b.w, b.h, b.x, b.y);
    }
}

/* ---- every page ---- */

struct path { short x[6], y[6]; uint8_t n; };
static struct path todo[600];
static uint64_t known[600];
static size_t todo_n;

static uint64_t look(void)
{
    uint64_t h = 1469598103934665603u;
    for (size_t i = 0; i < on_n; ++i) {
        if (on[i].at.y < BAR) continue;
        for (const char *c = on[i].text; *c; ++c) h = (h ^ (uint8_t)*c) * 1099511628211u;
        h = (h ^ (uint64_t)on[i].at.y ^ (uint64_t)on[i].at.x << 16 ^ (uint64_t)on[i].gray << 32) * 1099511628211u;
    }
    return h ^ (uint64_t)dialog << 8 ^ (uint64_t)sheet << 16 ^ (uint64_t)panel << 24;
}

static const char *label(int x, int y, struct ui_box b)
{
    for (size_t i = 0; i < on_n; ++i) if (!icon(&on[i]) && (ui_inside(on[i].at, x, y) || within(on[i].at, b))) return on[i].text;
    for (size_t i = 0; i < on_n; ++i) if (!icon(&on[i]) && abs(on[i].at.y + on[i].at.h / 2 - y) < 24) return on[i].text; /* its row */
    return "icon";
}

static void follow(const struct path *p)
{
    start_over();
    snprintf(where, sizeof where, "Home");
    for (int i = 0; i < p->n && !launching; ++i) {
        size_t used = strlen(where);
        snprintf(where + used, sizeof where - used, " > %s", p->y[i] >= NAV && !page_back ? "line" : label(p->x[i], p->y[i], (struct ui_box){ p->x[i] - 4, p->y[i] - 40, 8, 80 }));
        tap_at(p->x[i], p->y[i]);
        if (flashes > 1) fail("refresh", "one tap flashes the panel %d times", flashes);
        if (refreshes_seen > 6) fail("refresh", "one tap refreshes %d times", refreshes_seen);
    }
}

static void every_page(void)
{
    todo_n = 1, todo[0] = (struct path){}, known[0] = 0;
    for (size_t at_page = 0; at_page < todo_n; ++at_page) {
        struct path p = todo[at_page];
        follow(&p);
        if (launching || asleep) continue;
        check_page();
        uint64_t here = look();
        bool keys = typing(), over = dialog || sheet;
        probing = true, target_n = 0;
        on_touch((struct ui_touch){ UI_TAP, -99, -99, -99, -99 });
        /* Home's blocks, one probe each; whatever a block's handler changed is undone by following the path again. */
        for (int k = 0; tab == HOME && details < 0 && !over && !keys && !panel && !stats_open && k < (int)block_count; ++k)
            probe_block = k, probe_seen = 0, on_touch((struct ui_touch){ UI_TAP, -99, -99, -99, -99 });
        probing = false;
        if (probe_block >= 0) probe_block = -1, follow(&p);
        check_targets();
        /* A page with the keyboard up still has its way back, on the bottom bar sitting on the keys. */
        bool back = !keys;
        for (size_t i = 0; i < target_n && !back; ++i) back = target[i].box.y >= KEYS_Y - NAVBAR.h && target[i].box.y < KEYS_Y && target[i].box.x < UI_W / 3;
        if (!back) fail("back", "no way back from the keyboard on %s", where);
        struct ui_box reach[128];
        size_t n = 0;
        for (size_t i = 0; i < target_n && !keys && !dock && n < 120; ++i) reach[n++] = target[i].box; /* with the bar up, a tap elsewhere only lowers it */
        for (int i = 0; i < TABS && !keys && !over && !page_back && line < STRIP; ++i) reach[n++] = slot_box(FIRST_PLACE + i, NAVBAR);
        if (!keys && !over && !page_back && line < STRIP) reach[n++] = slot_box(SEEK, NAVBAR); /* search, from the bar */
        /* The strip: a tap opens its bar, and the bar's places lead on. */
        if (!keys && !over && line >= STRIP && !dock && !page_back) reach[n++] = (struct ui_box){ 496, 1420, 80, 20 };
        for (int i = -1; i <= TABS && dock && n < 128; ++i) reach[n++] = slot_box(i < 0 ? SEEK : i == TABS ? THE_BOOK : FIRST_PLACE + i, DOCK);
        /* The book being read is one swipe away from every page. */
        if (!keys && !over) {
            follow(&p);
            if (line < STRIP) swipe(536, 1430, 536, 900);
            else swipe(536, 1430, 536, 900), tap_at(book_home() ? slot_box(FIRST_PLACE + tab_place(HOME), DOCK).x + TAB / 2 : UI_W - 60, DOCK.y + 60); /* where the book stands */
            if (!launching) fail("book", "no way to the book from %s", where);
            launching = false;
        }
        /* Two things on one page that lead to the same place are one too many. */
        struct { uint64_t to; struct ui_box by; } led[128];
        size_t led_n = 0;
        if (p.n >= 5) continue;
        for (size_t i = 0; i < n; ++i) {
            struct path q = p;
            q.x[q.n] = (short)(reach[i].x + reach[i].w / 2), q.y[q.n] = (short)(reach[i].y + reach[i].h / 2), ++q.n;
            if (q.y[q.n - 1] >= UI_H) continue;
            follow(&q);
            uint64_t there = look();
            if (there == here && !launching && !asleep && !refreshes_seen) fail("dead", "a tap at %d,%d (%s) does nothing", q.x[q.n - 1], q.y[q.n - 1], label(q.x[q.n - 1], q.y[q.n - 1], reach[i]));
            if (launching || asleep || wish) { wish = 0; continue; }
            if (reach[i].y + reach[i].h <= NAV && there != here && !over) { /* what the bar cuts off turns Home to it, all alike */
                size_t m = 0;
                while (m < led_n && led[m].to != there) ++m;
                if (m < led_n && !within(led[m].by, reach[i]) && !within(reach[i], led[m].by)) {
                    char a[80];
                    follow(&p);
                    snprintf(a, sizeof a, "%s", label(led[m].by.x + led[m].by.w / 2, led[m].by.y + led[m].by.h / 2, led[m].by));
                    fail("twice", "\"%s\" and \"%s\" do the same", a, label(reach[i].x + reach[i].w / 2, reach[i].y + reach[i].h / 2, reach[i]));
                } else if (led_n < 128) led[led_n].to = there, led[led_n++].by = reach[i];
            }
            size_t k = 0;
            while (k < todo_n && known[k] != there) ++k;
            if (k == todo_n && todo_n < sizeof todo / sizeof *todo) known[todo_n] = there, todo[todo_n++] = q;
        }
    }
}

/* ---- stories ---- */

static const char *story;
static struct shown *find(const char *text)
{
    for (size_t i = 0; i < on_n; ++i) if (on[i].at.y + on[i].at.h / 2 < UI_H && !strncmp(on[i].text, text, strlen(text))) return &on[i];
    return nullptr;
}
static struct shown *need(const char *text)
{
    struct shown *s = find(text);
    if (!s) fail("story", "%s: \"%s\" is not there", story, text);
    return s;
}
static void see(const char *text) { if (!launching) (void)need(text); else fail("story", "%s: a book opened instead of \"%s\"", story, text); }
static void gone(const char *text) { if (find(text)) fail("story", "%s: \"%s\" is still there", story, text); }
static void tap(const char *text) { struct shown *s = need(text); if (s) tap_at(s->at.x + s->at.w / 2, s->at.y + s->at.h / 2); }
static void hold_on(const char *text) { struct shown *s = need(text); if (s) hold_at(s->at.x + s->at.w / 2, s->at.y + s->at.h / 2); }
static void drag_text(const char *text, const char *to, int by) { struct shown *a = need(text), *b = need(to); if (a && b) drag_to(a->at.x + 20, a->at.y + 10, b->at.x + 20, b->at.y + by); }
[[maybe_unused]] static void dump(void) { for (size_t i = 0; i < on_n; ++i) say("   [%s] %d,%d %dx%d\n", on[i].text, on[i].at.x, on[i].at.y, on[i].at.w, on[i].at.h); }
static struct shown *key_shown(char key)
{
    size_t i = 0;
    const char *want = key == ' ' ? "space" : (char[2]){ (char)tolower(key) };
    while (i < on_n && (on[i].at.y < KEYS_Y || (key == ' ' ? strcmp(on[i].text, want) : on[i].text[1] || tolower(on[i].text[0]) != *want))) ++i;
    if (i < on_n) return &on[i];
    fail("story", "%s: no key %c", story, key);
    return nullptr;
}
static void key(const char *keys)
{
    for (struct shown *s; *keys; ++keys) if ((s = key_shown(*keys))) tap_at(s->at.x + s->at.w / 2, s->at.y + s->at.h / 2);
}
/* One event from the panel, as the kernel sends it. */
static void feed(int type, int code, int value)
{
    struct ui_touch t;
    struct input_event e = { { (time_t)(clock_ms / 1000), (suseconds_t)(fmod(clock_ms, 1000) * 1000) }, (uint16_t)type, (uint16_t)code, value };
    grab_input();
    if (ui_input_feed(&e, &t)) on_touch(t);
}
/* Two keys typed fast: the second finger lands before the first lifts. */
static void roll(char a, char b)
{
    struct shown *x = key_shown(a), *y = key_shown(b);
    if (!x || !y) return;
    clock_ms += 400;
    feed(EV_ABS, ABS_MT_SLOT, 0), feed(EV_ABS, ABS_MT_POSITION_X, x->at.x + x->at.w / 2), feed(EV_ABS, ABS_MT_POSITION_Y, x->at.y + x->at.h / 2);
    feed(EV_ABS, ABS_MT_TRACKING_ID, 1), feed(EV_SYN, SYN_REPORT, 0);
    clock_ms += 30;
    feed(EV_ABS, ABS_MT_SLOT, 1), feed(EV_ABS, ABS_MT_POSITION_X, y->at.x + y->at.w / 2), feed(EV_ABS, ABS_MT_POSITION_Y, y->at.y + y->at.h / 2);
    feed(EV_ABS, ABS_MT_TRACKING_ID, 2), feed(EV_SYN, SYN_REPORT, 0);
    clock_ms += 30;
    feed(EV_ABS, ABS_MT_SLOT, 0), feed(EV_ABS, ABS_MT_TRACKING_ID, -1), feed(EV_SYN, SYN_REPORT, 0);
    clock_ms += 30;
    feed(EV_ABS, ABS_MT_SLOT, 1), feed(EV_ABS, ABS_MT_TRACKING_ID, -1), feed(EV_SYN, SYN_REPORT, 0);
    feed(EV_ABS, ABS_MT_SLOT, 0);
}
/* Home is reached by a hold while its place shows the book being read. */
static void key_enter(void) /* the action key, not a title of the same name */
{
    for (size_t i = 0; i < on_n; ++i)
        if (on[i].at.y >= KEYS_Y && !strcmp(on[i].text, "Search")) { tap_at(on[i].at.x + on[i].at.w / 2, on[i].at.y + on[i].at.h / 2); return; }
    fail("story", "%s: no Search key", story);
}
static void go(enum tab t) { struct ui_box b = slot_box(FIRST_PLACE + tab_place(t), NAVBAR); if (t == HOME && book_home()) hold_at(b.x + TAB / 2, NAV + 60); else tap_at(b.x + TAB / 2, NAV + 60); }
static void opened_book(const char *title)
{
    int b = launching ? live_book() : -1;
    if (b < 0 || strcmp(books[b].title, title)) fail("story", "%s: %s did not open", story, title);
}
static void back_from_book(int page_now) { int b = live_book(); on_n = 0; launching = false; live_back(b, page_now); }
/* Group by space: the step from c to d (into the next group) is larger than from a to b (inside one). */
static void grouped(const char *a, const char *b, const char *c, const char *d)
{
    struct shown *w = need(a), *x = need(b), *y = need(c), *z = need(d);
    if (w && x && y && z && z->at.y - y->at.y <= x->at.y - w->at.y + 24)
        fail("story", "%s: \"%s\" to \"%s\" is no farther than a row inside a group", story, c, d);
}
static void above(const char *a, const char *b)
{
    struct shown *x = need(a), *y = need(b);
    if (x && y && x->at.y >= y->at.y) fail("story", "%s: \"%s\" is not above \"%s\"", story, a, b);
}
static bool begin(const char *name) { story = name; snprintf(where, sizeof where, "story"); start_over(); return true; }
#define STORY(name) if (begin(name))
#include "stories.h"

/* `check.sh shots`: the touched pages at the panel's own size, light and night, as PGM on the output. */
static void shot(const char *name)
{
    size_t n;
    const uint8_t *f = ui_pixels(&n);
    say("P5\n# %s%s\n%d %d 255\n", name, night ? "-night" : "", UI_W, UI_H);
    for (size_t at = 0; at < n;) {
        __wasi_size_t done = 0;
        if (host_write(1, &(__wasi_ciovec_t){ f + at, n - at }, 1, &done) || !done) break;
        at += done;
    }
}

/* `check.sh shots`: the touched pages in light and night, and the site's pictures, at the panel's own size. */
static void shots(void)
{
    shooting = true, story = "shots";
    live_start(UI_W, UI_H, zone);
    for (int i = 0; i < BOOKS; ++i) live_shelve(i);
    live_home();
    for (night = 0; night < 2; ++night) {
        start_over(), shot("home");
        go(LIBRARY_TAB), shot("library");
        tap_at(60, 1400), key("mobu"), shot("search-typo");
        start_over(), go(SETTINGS), tap("Personalize"), shot("personalize");
        tap("Style"), shot("bottom-bar");
        tap("Personalize"), tap("Book"), tap("At the end"), tap("Personalize"), tap("Settings"), tap_at(536, 1400), shot("book-home");
        go(SETTINGS), shot("book-home-settings");
        start_over(), swipe(500, 1100, 500, 500), shot("shelf-arrows");
        start_over(), go(APPS), tap("Discover"), shot("discover-shelf"), tap("Search"), key("moby"), shot("discover-search");
        key_enter(), shot("discover-results"), tap("In library"), shot("discover-book"), tap("Discover"), tap("Frankenstein"), shot("discover-formats"), tap("More about this book"), shot("discover-about"), swipe(900, 700, 150, 700), shot("discover-about2"), tap("Book"), tap("AZW3"), shot("discover-azw3"), tap("Discover"), tap("Alice's Adventures in Wonderland"), tap("MOBI"), shot("discover-gutenberg"),
            tap("Discover"), tap_at(M + 80, FILTER.y + FILTER.h / 2), shot("discover-shelves");
        start_over(), go(LIBRARY_TAB), tap("All books"), tap("New collection"), key("poems"), shot("new-collection"), tap("123"), tap("#+="), shot("symbols");
    }
    night = 0; /* the site's pictures */
    start_over(), shot("site-home");
    tap_at(536, 40), shot("site-controls");
    start_over(), go(LIBRARY_TAB), shot("site-library");
    press_icon_at(VIEW), shot("site-list"), press_icon_at(VIEW);
    tap("All books"), shot("site-filter");
    start_over(), tap_at(60, 1400), key("monte"), shot("site-search");
    start_over(), go(LIBRARY_TAB), hold_at(cell(0).x + 60, cell(0).y + 100), shot("site-book");
    start_over(), tap("This week"), shot("site-stats");
    start_over(), go(FILES), shot("site-files");
    go(APPS), shot("site-apps");
    go(SETTINGS), shot("site-settings");
    tap("LocalSend"), shot("site-localsend");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "shots")) shots(), host_exit(0);
    /* `part K N`: the units (each bar and text size, then the stories) whose number is K modulo N. Every
     * page starts over, so the units are independent and check.sh runs them side by side. */
    int part = argc > 3 && !strcmp(argv[1], "part") ? atoi(argv[2]) : 0, parts = argc > 3 ? atoi(argv[3]) : 1, unit = 0;
    live_start(536, 724, zone);
    for (int i = 0; i < BOOKS; ++i) live_shelve(i);
    live_home();
    size_t pages = 0, stories_n = 0;
    for (line_style = WORDS; line_style < LINES; ++line_style)
        for (text_size = 0; text_size < 3; ++text_size)
            if (unit++ % parts == part) every_page(), pages += todo_n;
    text_size = line_style = 0;
    if (unit % parts == part) stories_n = stories();
    if (parts > 1) say("part %zu %zu %zu\n", pages, stories_n, wrong);
    else say("%zu pages at three text sizes and three bars, %zu stories, %zu wrong\n", pages, stories_n, wrong);
    host_exit(wrong > 0);
}
