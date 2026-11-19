/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ereaderos-home: the whole native interface in one process. A status bar
 * with the light sheet, four tabs (Home, Books, Files, More) and the sleep
 * screen. Only KOReader (Reader, Terminal) runs as a separate program. */
#include "ereaderos.h"
#include "ereaderos-frontlight.h"
#include "ereaderos-hardware.h"
#include "ereaderos-ui.h"

#include <dirent.h>
#include <fcntl.h>
#include <ftw.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define LIBRARY "/mnt/us/documents"
#define KO_HOME "/mnt/us/koreader"
#define READER "/usr/bin/ereaderos-reader"
#define TERMINAL "/usr/bin/ereaderos-terminal"

/* One scale for the 1072x1448, 300 ppi panel. Type steps by about 1.2; space
 * steps by 8 px; every touch target is at least 120 px tall, about 1 cm. */
constexpr int M = 48, BAR = 96, NAV = 1316, HEAD = 120, FOOT = 120, TAB = UI_W / 4, MAX_LIGHT = 24,
    COVER_W = 360, COVER_H = 480, SHELF_W = 304, SHELF_H = 405, SHELF_Y = 768;
/* The interface size scales type and rows together; covers and bars keep
 * their place so the layout stays where the reader expects it. */
static struct { int caption, body, title, headline, row, rows; } sz;
static const char *const size_names[] = { "Standard", "Large", "Larger" };

static constexpr struct ui_box SCREEN = { 0, 0, UI_W, UI_H }, STATUS = { 0, 0, UI_W, BAR },
    BODY_AREA = { 0, BAR, UI_W, NAV - BAR }, BELOW = { 0, BAR, UI_W, UI_H - BAR }, NAVBAR = { 0, NAV, UI_W, UI_H - NAV },
    SORT = { 712, BAR, 360, HEAD }, BACK = { 0, BAR, 640, HEAD },
    PREVIOUS = { 296, NAV - FOOT, 120, FOOT }, NEXT = { 656, NAV - FOOT, 120, FOOT },
    SHEET = { 0, BAR, UI_W, 344 }, OPEN_SHEET = { 0, 0, UI_W, BAR + 344 }, CLOSE = { 416, BAR + 224, 240, 120 },
    DIMMER = { M - 24, BAR + 104, 120, 120 }, SLIDER = { M + 96, BAR + 104, UI_W - 2 * M - 192, 120 },
    BRIGHTER = { UI_W - M - 96, BAR + 104, 120, 120 },
    HERO = { M, BAR + 48, UI_W - 2 * M, COVER_H };

enum tab : uint8_t { HOME, BOOKS, FILES, MORE };
enum kind : uint8_t { FOLDER, BOOK, OTHER };
struct item { uint32_t path, title, detail; int16_t progress; enum kind kind; bool finished; int64_t when; };

/* One list at a time (Books or Files); strings live in one growing arena. */
static struct { char *text; size_t used, size; struct item *items; size_t count, cap; } list;
static struct { const char *text; size_t size; } history;
static enum tab tab;
static size_t page;
static bool by_title, sheet;
static int armed = -1, refreshes;
static char folder[4096] = LIBRARY, status_text[64];
static const char *launch, *argument;
static char argument_path[4096];

static const char *at(uint32_t offset) { return list.text + offset; }

static uint32_t keep(const char *s, size_t n)
{
    if (list.used + n + 1 > list.size) {
        list.size = (list.used + n + 1) * 2;
        list.text = realloc(list.text, list.size);
        if (!list.text) abort();
    }
    memcpy(list.text + list.used, s, n);
    list.text[list.used + n] = '\0';
    list.used += n + 1;
    return (uint32_t)(list.used - n - 1);
}

static struct item *add(enum kind kind, const char *path)
{
    if (list.count == list.cap) {
        list.cap = list.cap ? list.cap * 2 : 64;
        list.items = realloc(list.items, list.cap * sizeof *list.items);
        if (!list.items) abort();
    }
    struct item *it = &list.items[list.count++];
    *it = (struct item){ .path = keep(path, strlen(path)), .progress = -1, .kind = kind };
    return it;
}

static const char *extension(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot && dot != name ? dot + 1 : "";
}

static bool readable(const char *name)
{
    static const char *const formats[] = { "epub", "pdf", "mobi", "azw", "azw3", "fb2", "cbz", "djvu", "txt", "html", "rtf", "docx" };
    for (size_t i = 0; i < sizeof formats / sizeof *formats; ++i)
        if (!strcasecmp(extension(name), formats[i])) return strcmp(name, "My Clippings.txt") != 0;
    return false;
}

/* A Lua string value after `key` in KOReader's settings file, unescaped. */
static size_t lua_string(const char *from, const char *end, const char *key, char out[256])
{
    size_t n = 0, k = strlen(key);
    const char *p = from ? memmem(from, (size_t)(end - from), key, k) : nullptr;
    for (p = p ? p + k : end; p < end && *p != '"' && n < 255; ++p) {
        if (*p == '\\' && p + 1 < end) ++p;
        out[n++] = *p == 'n' && p[-1] == '\\' ? ' ' : *p;
    }
    out[n] = '\0';
    return n;
}

/* Drops trailing release tags: a group with a dot or a single word, such as
 * "(z-lib.org)", "(2018)" or "(Digital)". Stops at a group of words. */
static void strip_tags(char *title)
{
    for (char *open; (open = strrchr(title, '(')) && open > title && open[-1] == ' ' && title[strlen(title) - 1] == ')'
                     && (strchr(open, '.') || !strchr(open, ' '));)
        open[-1] = '\0';
}

/* A file name without metadata: Calibre's "Title_ Subtitle - Author (id).ext"
 * or a download's "Title (Author) (site, tags).ext". After the tags, a last
 * group of words without a number names the author. */
static void from_name(const char *name, char title[256], char author[256])
{
    size_t n = (size_t)(extension(name) - name - 1);
    if (n > 255) n = 255;
    memcpy(title, name, n);
    title[n] = '\0';
    strip_tags(title);
    char *open = strrchr(title, '(');
    if (open && open > title && open[-1] == ' ' && title[strlen(title) - 1] == ')' && !strpbrk(open, "0123456789")) {
        snprintf(author, 256, "%.*s", (int)strlen(open) - 2, open + 1);
        open[-1] = '\0';
    }
    char *dash = strstr(title, " - ");
    for (char *d = dash; d; d = strstr(d + 3, " - ")) dash = d;
    if (dash) { *dash = '\0'; snprintf(author, 256, "%s", dash + 3); }
    for (char *u = strstr(title, "_ "); u; u = strstr(u, "_ ")) *u = ':';
}

static int visit(const char *path, const struct stat *st, int type, struct FTW *walk)
{
    const char *name = path + walk->base;
    if (type == FTW_D)
        return walk->level && (*name == '.' || !strcmp(extension(name), "sdr") || !strcmp(name, "dictionaries"))
            ? FTW_SKIP_SUBTREE : FTW_CONTINUE;
    if (type != FTW_F || *name == '.' || !readable(name)) return FTW_CONTINUE;
    struct item *it = add(BOOK, path);
    char sidecar[4096], title[256] = "", author[256] = "", ext[8];
    snprintf(ext, sizeof ext, "%s", extension(name));
    for (char *c = ext; *c; ++c) *c |= 0x20;
    snprintf(sidecar, sizeof sidecar, "%.*s.sdr/metadata.%s.lua", (int)(extension(path) - path - 1), path, ext);
    it->when = st->st_mtime;
    int fd = open(sidecar, O_RDONLY | O_CLOEXEC);
    struct stat meta;
    if (fd >= 0 && !fstat(fd, &meta) && meta.st_size > 0) {
        const char *m = mmap(nullptr, (size_t)meta.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) {
            /* Only the document's own properties: the statistics table repeats the file name as a title. */
            const char *end = m + meta.st_size, *props = memmem(m, (size_t)meta.st_size, "[\"doc_props\"] = {\n", 18);
            const char *close = props ? memmem(props, (size_t)(end - props), "\n    }", 6) : nullptr;
            lua_string(props, close ? close : end, "[\"title\"] = \"", title);
            lua_string(props, close ? close : end, "[\"authors\"] = \"", author);
            const char *p = memmem(m, (size_t)meta.st_size, "[\"percent_finished\"] = ", 23);
            double done = p ? strtod(p + 23, nullptr) : -1;
            if (done >= 0 && done <= 1) it->progress = (int16_t)(done * 10000 + 0.5);
            it->finished = memmem(m, (size_t)meta.st_size, "[\"status\"] = \"complete\"", 23) != nullptr;
            it->when = meta.st_mtime + (1LL << 40); /* opened books first, latest first */
            munmap((void *)m, (size_t)meta.st_size);
        }
    }
    if (fd >= 0) close(fd);
    /* KOReader's history lists books newest first. Its place there ranks a
     * book, not a time: the clock restarts at 1970 on every boot. */
    char needle[4112];
    int k = snprintf(needle, sizeof needle, "[\"file\"] = \"%s\"", path);
    const char *seen = history.size && k < (int)sizeof needle ? memmem(history.text, history.size, needle, (size_t)k) : nullptr;
    if (seen) it->when = (1LL << 50) - (seen - history.text);
    if (!*title) from_name(name, title, author[0] ? (char[256]){} : author);
    else strip_tags(title);
    /* Converters fill the author field when they know none. */
    if (!strcmp(author, "N/A") || !strcmp(author, "KCC") || !strcmp(author, "Unknown")) *author = '\0';
    it = &list.items[list.count - 1];
    it->title = keep(title, strlen(title));
    it->detail = keep(author, strlen(author));
    return FTW_CONTINUE;
}

static int by_recent(const void *a, const void *b)
{
    const struct item *x = a, *y = b;
    return (x->when < y->when) - (x->when > y->when);
}

static int by_name(const void *a, const void *b)
{
    const struct item *x = a, *y = b;
    return x->kind != y->kind ? x->kind - y->kind : strcasecmp(at(x->title), at(y->title));
}

static void scan_books(bool title_order)
{
    list.used = list.count = 0;
    nftw(LIBRARY, visit, 16, FTW_PHYS | FTW_ACTIONRETVAL);
    qsort(list.items, list.count, sizeof *list.items, title_order ? by_name : by_recent);
}

static void scan_folder(void)
{
    list.used = list.count = 0;
    DIR *dir = opendir(folder);
    for (struct dirent *e; dir && (e = readdir(dir));) {
        if (*e->d_name == '.' || !strcmp(extension(e->d_name), "sdr")) continue;
        char path[4096], detail[32];
        snprintf(path, sizeof path, "%s/%s", folder, e->d_name);
        struct stat st;
        if (stat(path, &st)) continue;
        enum kind kind = S_ISDIR(st.st_mode) ? FOLDER : readable(e->d_name) ? BOOK : OTHER;
        struct item *it = add(kind, path);
        if (kind == FOLDER) snprintf(detail, sizeof detail, "Folder");
        else if (st.st_size < 1048576) snprintf(detail, sizeof detail, "%lld KB", ((long long)st.st_size + 1023) / 1024);
        else snprintf(detail, sizeof detail, "%.1f MB", (double)st.st_size / 1048576);
        it->title = keep(e->d_name, strlen(e->d_name));
        it->detail = keep(detail, strlen(detail));
    }
    if (dir) closedir(dir);
    qsort(list.items, list.count, sizeof *list.items, by_name);
}

static int light_level(void)
{
    struct ereaderos_frontlight_result r;
    return ereaderos_frontlight_pw4_day_get(nullptr, &r) == 0 && r.code == EREAD_FL_OK ? r.level : -1;
}

static void set_light(int level)
{
    struct ereaderos_frontlight_result r;
    if (level >= 0 && level <= MAX_LIGHT) (void)ereaderos_frontlight_pw4_day_set(nullptr, level, &r);
}

static const unsigned sleep_steps[] = { 0, 2, 5, 10, 15, 30, 60 };

static unsigned sleep_minutes(void)
{
    char value[16];
    return ereaderos_config_get("idle_minutes", value, sizeof value) ? 10 : (unsigned)strtoul(value, nullptr, 10);
}

static unsigned interface_size(void)
{
    char value[8];
    return ereaderos_config_get("interface_size", value, sizeof value) ? 0 : (unsigned)strtoul(value, nullptr, 10) % 3;
}

static void apply_size(void)
{
    static const int scale[] = { 100, 120, 140 }, rows[] = { 7, 6, 6 }; /* More keeps six rows */
    unsigned i = interface_size();
    sz = (typeof(sz)){ 26 * scale[i] / 100, 32 * scale[i] / 100, 38 * scale[i] / 100, 46 * scale[i] / 100,
                       (NAV - FOOT - BAR - HEAD) / rows[i], rows[i] };
}

/* Steps through the choices and wraps from an hour back to never. */
static void next_sleep(void)
{
    unsigned minutes = sleep_minutes();
    size_t i = 0, n = sizeof sleep_steps / sizeof *sleep_steps;
    while (i < n && sleep_steps[i] <= minutes) ++i;
    char value[16], request[24], reply[64];
    snprintf(value, sizeof value, "%u", sleep_steps[i % n]);
    snprintf(request, sizeof request, "idle %u", sleep_steps[i % n]);
    if (!ereaderos_config_set("idle_minutes", value)) (void)ereaderos_request(request, reply, sizeof reply);
}

static void light_text(int level, char out[8])
{
    if (level > 0) snprintf(out, 8, "%d%%", level * 100 / MAX_LIGHT);
    else snprintf(out, 8, "Off");
}

static void progress_text(const struct item *it, char out[16])
{
    if (it->finished) snprintf(out, 16, "Finished");
    else if (it->progress < 0) snprintf(out, 16, "New");
    else snprintf(out, 16, "%d%% read", it->progress / 100);
}

static struct ui_box row(int i) { return (struct ui_box){ 0, BAR + HEAD + i * sz.row, UI_W, sz.row }; }
static struct ui_box shelf(size_t i) { return (struct ui_box){ M + (int)(i - 1) * (SHELF_W + 32), SHELF_Y, SHELF_W, SHELF_H + 40 }; }
static size_t pages(void) { return list.count ? (list.count + sz.rows - 1) / sz.rows : 1; }

/* A book's cover, saved once by the reader as raw 240x320 gray beside its
 * own metadata, is mapped while it is drawn; without one, the title stands in. */
static void draw_cover(struct ui_box b, const char *path, const char *title)
{
    char file[4128];
    struct stat st;
    snprintf(file, sizeof file, "%.*s.sdr/ereaderos-cover.gray", (int)(extension(path) - path - 1), path);
    int fd = open(file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    const uint8_t *cover = fd >= 0 && !fstat(fd, &st) && st.st_size == 240 * 320
        ? mmap(nullptr, 240 * 320, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (fd >= 0) close(fd);
    if (cover != MAP_FAILED) { ui_image(b, cover, 240, 320); munmap((void *)cover, 240 * 320); return; }
    ui_fill(b, 0xe6);
    if (b.w < 160) ui_text(b, UI_BOOKS, b.w / 3, UI_ICON, UI_CENTER, 0x99, 1);
    else
        ui_text((struct ui_box){ b.x + b.w / 10, b.y + b.h / 8, b.w * 8 / 10, b.h * 3 / 4 }, title, b.w / 9,
                UI_BOLD, UI_CENTER, 0x33, 5);
}

static void draw_progress(struct ui_box b, int progress)
{
    ui_fill(b, 0xcc);
    if (progress > 0) ui_fill((struct ui_box){ b.x, b.y, b.w * progress / 10000, b.h }, 0);
}

/* Time when the clock is set, the pull-down handle, then charge on the right. */
static void draw_status(void)
{
    struct ereaderos_pw4_battery b;
    (void)ereaderos_hardware_read_pw4_battery(nullptr, &b);
    bool known = b.capacity_error.code == EREAD_HARDWARE_OK;
    bool charging = b.status_error.code == EREAD_HARDWARE_OK && b.status == EREAD_BATTERY_CHARGING;
    char clock[8] = "", battery[8] = "";
    time_t now = time(nullptr);
    struct tm tm;
    if (localtime_r(&now, &tm) && tm.tm_year >= 124) strftime(clock, sizeof clock, "%H:%M", &tm);
    if (known) snprintf(battery, sizeof battery, "%d%%", b.capacity_percent);
    static const char *const cells[] = { "", "", "", "", "" };
    int level = known ? (b.capacity_percent + 12) / 25 : 0;
    snprintf(status_text, sizeof status_text, "%s %s %d", clock, battery, charging);
    ui_fill(STATUS, 255);
    ui_text((struct ui_box){ M, 0, 240, BAR }, clock, sz.caption, UI_REGULAR, UI_LEFT, 0, 1);
    ui_text((struct ui_box){ UI_W / 2 - 60, 0, 120, BAR }, UI_DOWN, sz.caption, UI_ICON, UI_CENTER, 0x77, 1);
    int x = ui_text((struct ui_box){ 760, 0, UI_W - M - 760, BAR }, battery, sz.caption, UI_REGULAR, UI_RIGHT, 0, 1).x;
    x = ui_text((struct ui_box){ x - 64, 0, 52, BAR }, cells[level > 4 ? 4 : level], sz.body, UI_ICON, UI_RIGHT, 0, 1).x;
    if (charging) ui_text((struct ui_box){ x - 40, 0, 32, BAR }, UI_BOLT, sz.caption, UI_ICON, UI_RIGHT, 0, 1);
}

static void draw_nav(void)
{
    static const char *const icons[] = { UI_HOME, UI_BOOKS, UI_FOLDER, UI_MORE }, *const names[] = { "Home", "Books", "Files", "More" };
    ui_fill(NAVBAR, 255);
    ui_fill((struct ui_box){ 0, NAV, UI_W, 1 }, 0xaa);
    for (int i = 0; i < 4; ++i) {
        uint8_t ink = i == tab ? 0 : 0x77;
        if (i == tab) ui_fill((struct ui_box){ i * TAB + 48, NAV, TAB - 96, 6 }, 0);
        ui_text((struct ui_box){ i * TAB, NAV + 20, TAB, 56 }, icons[i], 40, UI_ICON, UI_CENTER, ink, 1);
        ui_text((struct ui_box){ i * TAB, NAV + 80, TAB, 40 }, names[i], sz.caption, i == tab ? UI_BOLD : UI_REGULAR, UI_CENTER, ink, 1);
    }
}

/* One list row. Books show their cover; folders, files and settings an icon.
 * A row with a detail line is an item, and its name leads in bold. */
static void draw_row(int i, const char *icon, const char *book,
                     const char *title, const char *detail, const char *value)
{
    struct ui_box r = row(i);
    int thumb = sz.row - 32, line = sz.body * 3 / 2, small = sz.caption * 3 / 2;
    if (icon) ui_text((struct ui_box){ M, r.y, 64, sz.row }, icon, sz.body + 4, UI_ICON, UI_CENTER, 0x44, 1);
    else draw_cover((struct ui_box){ M, r.y + 16, thumb * 3 / 4, thumb }, book, "");
    int x = icon ? M + 96 : M + thumb * 3 / 4 + 32, right = value && *value ? 816 : UI_W - M;
    if (detail && *detail) {
        int top = r.y + (sz.row - line - small) / 2;
        ui_text((struct ui_box){ x, top, right - x, line }, title, sz.body, UI_BOLD, UI_LEFT, 0, 1);
        ui_text((struct ui_box){ x, top + line, right - x, small }, detail, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    } else ui_text((struct ui_box){ x, r.y, right - x, sz.row }, title, sz.body, UI_REGULAR, UI_LEFT, 0, 1);
    if (value) ui_text((struct ui_box){ right + 16, r.y, UI_W - M - right - 16, sz.row }, value, sz.caption, UI_REGULAR, UI_RIGHT, 0x44, 1);
    ui_fill((struct ui_box){ M, r.y + sz.row - 1, UI_W - 2 * M, 1 }, 0xaa);
}

/* Books and Files: a title, the sort or back control, rows and a page footer. */
static void draw_list(void)
{
    bool nested = tab == FILES && strcmp(folder, LIBRARY);
    const char *slash = strrchr(folder, '/');
    if (nested) ui_text((struct ui_box){ M - 8, BAR, 40, HEAD }, UI_BACK, sz.body, UI_ICON, UI_LEFT, 0, 1);
    ui_text((struct ui_box){ nested ? M + 40 : M, BAR, nested ? 560 : 600, HEAD },
            tab == BOOKS ? "Books" : nested ? slash + 1 : "Files", sz.headline, UI_BOLD, UI_LEFT, 0, 1);
    struct statvfs fs;
    char free_space[24];
    if (tab == FILES && !statvfs("/mnt/us", &fs)) {
        snprintf(free_space, sizeof free_space, "%.1f GB free", (double)fs.f_bavail * fs.f_frsize / 1e9);
        ui_text((struct ui_box){ SORT.x, BAR, UI_W - M - SORT.x, HEAD }, free_space, sz.caption, UI_REGULAR, UI_RIGHT, 0x55, 1);
    }
    if (tab == BOOKS) {
        ui_text((struct ui_box){ SORT.x, BAR, UI_W - M - 40 - SORT.x, HEAD }, by_title ? "Sort: Title" : "Sort: Recent", sz.caption, UI_REGULAR, UI_RIGHT, 0x33, 1);
        ui_text((struct ui_box){ UI_W - M - 32, BAR, 32, HEAD }, UI_DOWN, sz.caption, UI_ICON, UI_RIGHT, 0x33, 1);
    }
    for (size_t i = page * sz.rows; i < list.count && i < (page + 1) * sz.rows; ++i) {
        const struct item *it = &list.items[i];
        char value[16] = "";
        if (tab == BOOKS) progress_text(it, value);
        draw_row((int)(i % sz.rows), tab == BOOKS ? nullptr : it->kind == FOLDER ? UI_FOLDER : it->kind == BOOK ? UI_BOOKS : UI_FILE,
                 at(it->path), at(it->title), at(it->detail), value);
    }
    if (!list.count)
        ui_text(row(1), tab == BOOKS ? "No books yet. Connect to a computer and copy books into the documents folder."
                                     : "This folder is empty.", sz.body, UI_REGULAR, UI_CENTER, 0x55, 2);
    if (pages() < 2) return;
    char where[32];
    snprintf(where, sizeof where, "Page %zu of %zu", page + 1, pages());
    ui_text(PREVIOUS, UI_BACK, sz.body, UI_ICON, UI_CENTER, page ? 0 : 0xcc, 1);
    ui_text((struct ui_box){ PREVIOUS.x + PREVIOUS.w, NAV - FOOT, NEXT.x - PREVIOUS.x - PREVIOUS.w, FOOT }, where, sz.caption, UI_REGULAR, UI_CENTER, 0x33, 1);
    ui_text(NEXT, UI_NEXT, sz.body, UI_ICON, UI_CENTER, page + 1 < pages() ? 0 : 0xcc, 1);
}

/* The book being read leads; three more follow, cover first. */
static void draw_home(void)
{
    size_t n = list.count < 4 ? list.count : 4;
    if (!n) {
        ui_text((struct ui_box){ M, 520, UI_W - 2 * M, 64 }, "No books yet", sz.headline, UI_BOLD, UI_CENTER, 0, 1);
        ui_text((struct ui_box){ 136, 600, 800, 100 }, "Connect to a computer and copy books into the documents folder.",
                sz.body, UI_REGULAR, UI_CENTER, 0x55, 2);
        return;
    }
    const struct item *b = &list.items[0];
    char done[16];
    int x = M + COVER_W + 40, w = UI_W - M - x;
    progress_text(b, done);
    draw_cover((struct ui_box){ M, HERO.y, COVER_W, COVER_H }, at(b->path), at(b->title));
    /* Title, author and progress read as one group beside the cover. */
    struct ui_box title = ui_text((struct ui_box){ x, HERO.y, w, sz.headline * 4 }, at(b->title), sz.headline, UI_BOLD, UI_LEFT, 0, 3);
    int y = title.y + title.h + 16;
    if (*at(b->detail)) { ui_text((struct ui_box){ x, y, w, sz.body * 3 / 2 }, at(b->detail), sz.body, UI_REGULAR, UI_LEFT, 0x55, 1); y += sz.body * 3 / 2; }
    draw_progress((struct ui_box){ x, y + 32, w, 6 }, b->progress);
    ui_text((struct ui_box){ x, y + 46, w, sz.caption * 3 / 2 }, done, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    if (n > 1) ui_text((struct ui_box){ M, SHELF_Y - 80, 600, 56 }, "Recent", sz.title, UI_BOLD, UI_LEFT, 0, 1);
    for (size_t i = 1; i < n; ++i) {
        struct ui_box t = shelf(i);
        b = &list.items[i];
        draw_cover((struct ui_box){ t.x, t.y, SHELF_W, SHELF_H }, at(b->path), at(b->title));
        draw_progress((struct ui_box){ t.x, t.y + SHELF_H + 16, SHELF_W, 6 }, b->progress);
    }
}

/* Settings and power actions. Battery sits in the status bar and storage in
 * Files, where each matters, so More holds only things to change or do. */
static void draw_more(void)
{
    char light[8], sleep[16] = "Never";
    unsigned minutes = sleep_minutes();
    light_text(light_level(), light);
    if (minutes) snprintf(sleep, sizeof sleep, "%u min", minutes);
    static const char *const icons[] = { UI_LIGHT, "\uf031", "\uf017", "\uf120", "\uf021", "\uf011" };
    static const char *const names[] = { "Reading light", "Interface size", "Sleep after", "Terminal", "Restart", "Power off" };
    const char *values[] = { light, size_names[interface_size()], sleep, nullptr,
                             armed == 4 ? "Tap again to restart" : nullptr, armed == 5 ? "Tap again to power off" : nullptr };
    ui_text((struct ui_box){ M, BAR, 600, HEAD }, "More", sz.headline, UI_BOLD, UI_LEFT, 0, 1);
    for (int i = 0; i < 6; ++i) draw_row(i, icons[i], nullptr, names[i], nullptr, values[i]);
}

/* The light sheet hangs from the status bar over the page and closes upward. */
static void draw_sheet(void)
{
    int level = light_level(), mid = SLIDER.y + SLIDER.h / 2;
    int knob = SLIDER.x + 24 + (level < 0 ? 0 : level) * (SLIDER.w - 48) / MAX_LIGHT;
    char value[8];
    light_text(level, value);
    ui_fill(SHEET, 255);
    ui_text((struct ui_box){ M, BAR + 24, 600, 64 }, "Reading light", sz.body, UI_BOLD, UI_LEFT, 0, 1);
    ui_text((struct ui_box){ UI_W - M - 200, BAR + 24, 200, 64 }, value, sz.body, UI_REGULAR, UI_RIGHT, 0, 1);
    ui_text(DIMMER, UI_MINUS, sz.body, UI_ICON, UI_CENTER, 0, 1);
    ui_text(BRIGHTER, UI_PLUS, sz.body, UI_ICON, UI_CENTER, 0, 1);
    ui_fill((struct ui_box){ SLIDER.x + 24, mid - 3, SLIDER.w - 48, 6 }, 0xbb);
    ui_fill((struct ui_box){ SLIDER.x + 24, mid - 3, knob - SLIDER.x - 24, 6 }, 0);
    ui_round((struct ui_box){ knob - 24, mid - 24, 48, 48 }, 24, 0);
    ui_round((struct ui_box){ knob - 18, mid - 18, 36, 36 }, 18, 255);
    ui_text(CLOSE, UI_UP, sz.caption, UI_ICON, UI_CENTER, 0x77, 1);
    ui_fill((struct ui_box){ 0, SHEET.y + SHEET.h - 2, UI_W, 2 }, 0);
}

/* Draws the body, then the bars the area reaches, and refreshes the area;
 * the whole screen or every eighth update flashes to clear ghosting. */
static void draw(struct ui_box area)
{
    ui_fill(BODY_AREA, 255);
    if (tab == HOME) draw_home();
    else if (tab == MORE) draw_more();
    else draw_list();
    if (sheet) draw_sheet();
    if (area.y < BAR) draw_status();
    if (area.y + area.h > NAV) draw_nav();
    (void)ui_show(area, area.h == UI_H || ++refreshes % 8 == 0 ? UI_FLASH : UI_CLEAN);
}

/* The order of opened books comes from KOReader's history. */
static void load(void)
{
    apply_size();
    if (history.size) munmap((void *)history.text, history.size);
    history.size = 0;
    int fd = open(KO_HOME "/history.lua", O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd >= 0 && !fstat(fd, &st) && st.st_size > 0) {
        const char *m = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) { history.text = m; history.size = (size_t)st.st_size; }
    }
    if (fd >= 0) close(fd);
    if (tab == FILES) scan_folder(); else scan_books(tab == BOOKS && by_title);
}

/* A tap acknowledged at once: a border around the target in the fast mode. */
static bool press(struct ui_touch t, struct ui_box b)
{
    if (t.gesture != UI_TAP || !ui_inside(b, t.x, t.y)) return false;
    ui_frame(b, 4, 0);
    (void)ui_show(b, UI_FAST);
    return true;
}

/* An action that takes seconds says so where the pull-down handle sits. */
static void busy(const char *what)
{
    struct ui_box b = { UI_W / 2 - 200, 0, 400, BAR };
    ui_fill(b, 255);
    ui_text(b, what, sz.caption, UI_BOLD, UI_CENTER, 0, 1);
    (void)ui_show(b, UI_FAST);
}

static void start(const char *program, const char *path)
{
    busy("Opening…");
    snprintf(argument_path, sizeof argument_path, "%s", path ? path : "");
    launch = program;
    argument = path ? argument_path : nullptr;
}

static void on_list(struct ui_touch t)
{
    bool paged = pages() > 1, forward = t.gesture == UI_LEFT_SWIPE || (paged && press(t, NEXT)),
         back = t.gesture == UI_RIGHT_SWIPE || (paged && press(t, PREVIOUS));
    if (forward || back) {
        if (forward && page + 1 < pages()) ++page;
        else if (back && page) --page;
        else return;
        draw(BODY_AREA);
        return;
    }
    if (tab == BOOKS && press(t, SORT)) { by_title = !by_title; page = 0; scan_books(by_title); draw(BODY_AREA); return; }
    if (tab == FILES && strcmp(folder, LIBRARY) && press(t, BACK)) {
        *strrchr(folder, '/') = '\0';
        page = 0;
        scan_folder();
        draw(BODY_AREA);
        return;
    }
    for (int i = 0; i < sz.rows; ++i) {
        size_t index = page * sz.rows + (size_t)i;
        if (index >= list.count || !press(t, row(i))) continue;
        const struct item *it = &list.items[index];
        if (it->kind == BOOK) { start(READER, at(it->path)); return; }
        if (it->kind == FOLDER) { snprintf(folder, sizeof folder, "%s", at(it->path)); page = 0; scan_folder(); }
        draw(BODY_AREA);
        return;
    }
}

static void on_more(struct ui_touch t)
{
    char reply[64];
    for (int i = 0; i < 6; ++i) {
        if (!press(t, row(i))) continue;
        int was = armed;
        armed = i >= 4 && was != i ? i : -1;
        if (i == 0) sheet = true;
        else if (i == 1) {
            char value[4];
            snprintf(value, sizeof value, "%u", (interface_size() + 1) % 3);
            (void)ereaderos_config_set("interface_size", value);
            apply_size();
            page = 0;
            draw(SCREEN);
            return;
        } else if (i == 2) next_sleep();
        else if (i == 3) { start(TERMINAL, nullptr); return; }
        else if (was == i) {
            busy(i == 4 ? "Restarting…" : "Powering off…");
            if (!ereaderos_request(i == 4 ? "reboot" : "poweroff", reply, sizeof reply)) return;
            draw(SCREEN);
            return;
        }
        draw(BODY_AREA);
        return;
    }
    if (armed >= 0) { armed = -1; draw(BODY_AREA); }
}

static void on_sheet(struct ui_touch t)
{
    int level = light_level();
    if (press(t, DIMMER)) level -= 1;
    else if (press(t, BRIGHTER)) level += 1;
    else if (t.gesture == UI_TAP && ui_inside(SLIDER, t.x, t.y))
        level = ((t.x - SLIDER.x - 24) * MAX_LIGHT + (SLIDER.w - 48) / 2) / (SLIDER.w - 48);
    else if (!press(t, CLOSE) && t.gesture == UI_TAP && ui_inside(SHEET, t.x, t.y)) return;
    else { sheet = false; draw(BODY_AREA); return; }
    set_light(level < 0 ? 0 : level > MAX_LIGHT ? MAX_LIGHT : level);
    draw(SHEET);
}

static void on_touch(struct ui_touch t)
{
    if (sheet) { on_sheet(t); return; }
    if (press(t, STATUS) || (t.gesture == UI_DOWN_SWIPE && t.y < 300)) { sheet = true; draw(OPEN_SHEET); return; }
    if (t.gesture == UI_TAP && ui_inside(NAVBAR, t.x, t.y)) {
        enum tab next = (enum tab)(t.x / TAB);
        (void)press(t, (struct ui_box){ next * TAB, NAV + 1, TAB, UI_H - NAV - 1 });
        if (next == FILES) snprintf(folder, sizeof folder, LIBRARY);
        tab = next;
        page = 0;
        armed = -1;
        load();
        draw(BELOW);
        return;
    }
    if (tab == BOOKS || tab == FILES) on_list(t);
    else if (tab == MORE) on_more(t);
    else for (size_t i = 0; i < list.count && i < 4; ++i)
        if (press(t, i ? shelf(i) : HERO)) { start(READER, at(list.items[i].path)); return; }
}

/* Milliseconds to the next minute, when the clock and battery redraw. */
static int next_minute(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (int)(60000 - (now.tv_sec % 60) * 1000 - now.tv_nsec / 1000000);
}

int ereaderos_home_main(int, char **)
{
    sigset_t stop;
    sigemptyset(&stop);
    sigaddset(&stop, SIGTERM);
    sigaddset(&stop, SIGINT);
    sigaddset(&stop, SIGHUP);
    sigprocmask(SIG_BLOCK, &stop, nullptr);
    int signals = signalfd(-1, &stop, SFD_CLOEXEC);
    for (;;) {
        int input;
        if (signals < 0 || ui_open() < 0 || (input = ui_input_open()) < 0) return 125;
        launch = nullptr;
        sheet = false;
        load();
        draw(SCREEN);
        while (!launch) {
            struct pollfd p[] = { { input, POLLIN, 0 }, { signals, POLLIN, 0 } };
            int ready = poll(p, 2, next_minute());
            if (ready < 0) continue;
            if (p[1].revents) { ui_close(); return 0; }
            if (!ready) {
                char before[sizeof status_text];
                memcpy(before, status_text, sizeof before);
                draw_status();
                if (strcmp(before, status_text)) (void)ui_show(STATUS, UI_CLEAN);
                continue;
            }
            struct input_event events[64];
            ssize_t n = read(input, events, sizeof events);
            for (ssize_t i = 0; i < n / (ssize_t)sizeof *events && !launch; ++i) {
                struct ui_touch t;
                if (ui_input_feed(&events[i], &t)) on_touch(t);
            }
        }
        close(input);
        ui_close();
        (void)ereaderos_app_run(launch, argument);
    }
}

/* The sleep screen is the cover of the book being read, or its title, with a
 * small tag that says the Kindle sleeps; the saved screen returns on wake. */
int ereaderos_sleep_screen(bool show)
{
    static uint8_t *saved;
    if (!show && !saved) return 0;
    int result = ui_open();
    if (result < 0) return result;
    size_t bytes;
    uint8_t *pixels = ui_pixels(&bytes);
    if (show) {
        free(saved);
        if (!(saved = malloc(bytes))) { ui_close(); return -1; }
        memcpy(saved, pixels, bytes);
        load(); /* this process never leaves Home: the current book leads */
        ui_fill(SCREEN, 255);
        if (list.count) draw_cover(SCREEN, at(list.items[0].path), at(list.items[0].title));
        struct ui_box tag = { UI_W / 2 - 120, UI_H - 144, 240, 72 };
        ui_round(tag, 36, 0);
        ui_round((struct ui_box){ tag.x + 3, tag.y + 3, tag.w - 6, tag.h - 6 }, 33, 255);
        ui_text(tag, "Sleeping", sz.caption, UI_BOLD, UI_CENTER, 0, 1);
    } else {
        memcpy(pixels, saved, bytes);
        free(saved);
        saved = nullptr;
    }
    result = ui_show(SCREEN, UI_FLASH);
    ui_close();
    return result;
}
