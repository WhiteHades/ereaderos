/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ereaderos-home: the native interface in one process. Home, Library, Apps and
 * Settings, a pull-down sheet for light and dark mode, and the sleep screen.
 * Apps are freedesktop desktop entries: a book opens in the default app for
 * its MIME type, or in any other app that declares the type. */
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
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LIBRARY "/mnt/us/documents"
#define KO_HOME "/mnt/us/koreader"
#define USER_APPS "/mnt/us/apps"
#define MIMEAPPS "/mnt/us/.config/mimeapps.list"

/* One scale for the 1072x1448, 300 ppi panel. Type steps by about 1.2; space
 * steps by 8 px; every touch target is at least 120 px tall, about 1 cm. */
constexpr int M = 48, BAR = 96, NAV = 1316, HEAD = 120, CHIPS = 112, FOOT = 120, TAB = UI_W / 4, MAX_LIGHT = 24,
    HERO_W = 270, HERO_H = 360, SHELF_W = 210, SHELF_H = 280, GRID_W = 220, GRID_H = 293, GRID_CELL = 372,
    KEYCAP = 112, KEYS_Y = UI_H - 4 * KEYCAP, LIST_Y = BAR + HEAD + CHIPS;
static constexpr struct ui_box SCREEN = { 0, 0, UI_W, UI_H }, STATUS = { 0, 0, UI_W, BAR },
    BODY_AREA = { 0, BAR, UI_W, NAV - BAR }, BELOW = { 0, BAR, UI_W, UI_H - BAR }, NAVBAR = { 0, NAV, UI_W, UI_H - NAV },
    BACK = { 0, BAR, 640, HEAD }, PREVIOUS = { 296, NAV - FOOT, 120, FOOT }, NEXT = { 656, NAV - FOOT, 120, FOOT },
    SEARCH = { UI_W - M - 96, BAR, 120, HEAD }, VIEW = { UI_W - M - 216, BAR, 120, HEAD }, SORT = { 480, BAR, 336, HEAD },
    DONE = { UI_W - 200, BAR, 200, HEAD },
    SHEET = { 0, BAR, UI_W, 464 }, OPEN_SHEET = { 0, 0, UI_W, BAR + 464 }, CLOSE = { 416, BAR + 344, 240, 120 },
    DIMMER = { M - 24, BAR + 96, 120, 120 }, SLIDER = { M + 96, BAR + 96, UI_W - 2 * M - 192, 120 },
    BRIGHTER = { UI_W - M - 96, BAR + 96, 120, 120 };

/* The interface size scales type and rows together; covers and bars keep
 * their place so the layout stays where the reader expects it. */
static struct { int caption, body, title, headline, row; } sz;
static const char *const size_names[] = { "Standard", "Large", "Larger" };

/* Book formats as freedesktop MIME types: the shell lists these files and
 * opens each in an app whose desktop entry declares the type. */
static const struct { const char ext[5]; const char *mime; } formats[] = {
    { "epub", "application/epub+zip" }, { "pdf", "application/pdf" }, { "mobi", "application/x-mobipocket-ebook" },
    { "azw", "application/vnd.amazon.ebook" }, { "azw3", "application/vnd.amazon.mobi8-ebook" },
    { "fb2", "application/x-fictionbook+xml" }, { "cbz", "application/vnd.comicbook+zip" },
    { "djvu", "image/vnd.djvu" }, { "txt", "text/plain" }, { "html", "text/html" }, { "rtf", "application/rtf" },
    { "docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document" },
};
constexpr size_t FORMATS = sizeof formats / sizeof *formats;

enum tab : uint8_t { HOME, LIBRARY_TAB, APPS, SETTINGS };
enum kind : uint8_t { FOLDER, BOOK, OTHER };
enum shelf : uint8_t { ALL, READING, NEW, FINISHED, FOLDERS };
enum order : uint8_t { BY_RECENT, BY_TITLE, BY_AUTHOR };
enum page_id : uint8_t { TOP, DISPLAY, SLEEP, TIME, ABOUT };
struct item { uint32_t path, title, detail; int16_t progress; enum kind kind; uint8_t format; bool finished; int64_t when, added; };
struct app { char id[64], name[48], comment[80], exec[192], mime[512]; bool terminal; };

/* One list at a time (books or one folder); strings live in one growing arena,
 * and `view` holds the indices the current shelf, order and search show. */
static struct { char *text; size_t used, size; struct item *items; size_t count, cap; uint32_t *view; size_t shown; } list;
static struct { const char *text; size_t size; } history;
static struct app apps[24];
static size_t app_count;
static char defaults[2048];
static enum tab tab;
static enum shelf shelf;
static enum order order;
static enum page_id settings_page;
static size_t page;
static bool grid, sheet, searching;
static int armed = -1, refreshes, details = -1;
static char folder[4096] = LIBRARY, status_text[64], query[48];
static bool launching;
static size_t coverless;
static int cover_job = -1;
static char launch_text[4352];
static char *launch_argv[16];

static const char *at(uint32_t offset) { return list.text + offset; }

static uint32_t keep(const char *s, size_t n)
{
    if (list.used + n + 1 > list.size) {
        list.size = (list.used + n + 1) * 2;
        if (!(list.text = realloc(list.text, list.size))) abort();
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
        if (!(list.items = realloc(list.items, list.cap * sizeof *list.items)) ||
            !(list.view = realloc(list.view, list.cap * sizeof *list.view))) abort();
    }
    struct item *it = &list.items[list.count++];
    *it = (struct item){ .path = keep(path, strlen(path)), .progress = -1, .kind = kind, .format = FORMATS };
    return it;
}

static const char *extension(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot && dot != name ? dot + 1 : "";
}

/* The format index, or FORMATS when the file is not a book. */
static uint8_t format_of(const char *name)
{
    for (uint8_t i = 0; i < FORMATS; ++i)
        if (!strcasecmp(extension(name), formats[i].ext)) return strcmp(name, "My Clippings.txt") ? i : FORMATS;
    return FORMATS;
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
    uint8_t format = type == FTW_F && *name != '.' ? format_of(name) : FORMATS;
    if (format == FORMATS) return FTW_CONTINUE;
    struct item *it = add(BOOK, path);
    char sidecar[4096], title[256] = "", author[256] = "", ext[8];
    snprintf(ext, sizeof ext, "%s", extension(name));
    for (char *c = ext; *c; ++c) *c |= 0x20;
    snprintf(sidecar, sizeof sidecar, "%.*s.sdr/metadata.%s.lua", (int)(extension(path) - path - 1), path, ext);
    it->format = format;
    it->when = it->added = st->st_mtime;
    char cover[4128];
    snprintf(cover, sizeof cover, "%.*s.sdr/ereaderos-cover.gray", (int)(extension(path) - path - 1), path);
    coverless += access(cover, F_OK) != 0;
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
     * book, not a time, so a wrong clock cannot reorder it. */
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

static bool opened(const struct item *it) { return it->when >= 1LL << 40; }

static int compare(const void *a, const void *b)
{
    const struct item *x = &list.items[*(const uint32_t *)a], *y = &list.items[*(const uint32_t *)b];
    if (x->kind != y->kind) return x->kind - y->kind;
    if (order == BY_RECENT && x->when != y->when) return (x->when < y->when) - (x->when > y->when);
    int by = order == BY_AUTHOR ? strcasecmp(at(x->detail), at(y->detail)) : 0;
    return by ? by : strcasecmp(at(x->title), at(y->title));
}

/* Case-insensitive substring search over title and author. */
static bool matches(const struct item *it)
{
    return !*query || strcasestr(at(it->title), query) || strcasestr(at(it->detail), query);
}

/* The view: one pass to filter, then a sort of what remains. */
static void refine(void)
{
    list.shown = 0;
    for (uint32_t i = 0; i < list.count; ++i) {
        const struct item *it = &list.items[i];
        bool keep_it = shelf == FOLDERS || shelf == ALL || (shelf == READING && opened(it) && !it->finished) ||
                       (shelf == NEW && !opened(it)) || (shelf == FINISHED && it->finished);
        if (keep_it && (!searching || matches(it))) list.view[list.shown++] = i;
    }
    enum order saved = order;
    if (shelf == FOLDERS) order = BY_TITLE;
    qsort(list.view, list.shown, sizeof *list.view, compare);
    order = saved;
}

static void scan_books(void)
{
    list.used = list.count = coverless = 0;
    nftw(LIBRARY, visit, 16, FTW_PHYS | FTW_ACTIONRETVAL);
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
        uint8_t format = format_of(e->d_name);
        struct item *it = add(S_ISDIR(st.st_mode) ? FOLDER : format < FORMATS ? BOOK : OTHER, path);
        it->format = format;
        if (S_ISDIR(st.st_mode)) snprintf(detail, sizeof detail, "Folder");
        else if (st.st_size < 1048576) snprintf(detail, sizeof detail, "%lld KB", ((long long)st.st_size + 1023) / 1024);
        else snprintf(detail, sizeof detail, "%.1f MB", (double)st.st_size / 1048576);
        it->title = keep(e->d_name, strlen(e->d_name));
        it->detail = keep(detail, strlen(detail));
    }
    if (dir) closedir(dir);
}

/* Apps */

static char *trim(char *s)
{
    while (*s == ' ') ++s;
    for (char *e = s + strlen(s); e > s && (e[-1] == ' ' || e[-1] == '\r' || e[-1] == '\n'); *--e = '\0') {}
    return s;
}

/* One freedesktop desktop entry; the first file with an id wins, so a user's
 * copy overrides the system one. */
static void read_app(const char *path, const char *id)
{
    for (size_t i = 0; i < app_count; ++i)
        if (!strcmp(apps[i].id, id)) return;
    FILE *f = fopen(path, "re");
    if (!f) return;
    struct app a = {};
    char line[640];
    bool entry = false, application = false, hidden = false;
    snprintf(a.id, sizeof a.id, "%s", id);
    while (fgets(line, sizeof line, f)) {
        char *s = trim(line), *eq = strchr(s, '=');
        if (*s == '[') { entry = !strcmp(s, "[Desktop Entry]"); continue; }
        if (!entry || !eq || *s == '#') continue;
        *eq = '\0';
        char *key = trim(s), *value = trim(eq + 1);
        if (!strcmp(key, "Name")) snprintf(a.name, sizeof a.name, "%s", value);
        else if (!strcmp(key, "Exec")) snprintf(a.exec, sizeof a.exec, "%s", value);
        else if (!strcmp(key, "Comment")) snprintf(a.comment, sizeof a.comment, "%s", value);
        else if (!strcmp(key, "Categories")) a.terminal = strstr(value, "TerminalEmulator") != nullptr;
        else if (!strcmp(key, "MimeType")) snprintf(a.mime, sizeof a.mime, ";%s", value);
        else if (!strcmp(key, "Type")) application = !strcmp(value, "Application");
        else if (!strcmp(key, "NoDisplay") || !strcmp(key, "Hidden")) hidden |= !strcmp(value, "true");
    }
    fclose(f);
    if (application && !hidden && *a.name && *a.exec && app_count < sizeof apps / sizeof *apps) apps[app_count++] = a;
}

static void read_apps_in(const char *dir, bool nested)
{
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        char path[1024];
        if (*e->d_name == '.') continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        size_t n = strlen(e->d_name);
        if (nested) read_apps_in(path, false);
        else if (n > 8 && !strcmp(e->d_name + n - 8, ".desktop")) read_app(path, e->d_name);
    }
    if (d) closedir(d);
}

/* User entries come first so they override the system's; then mimeapps.list. */
static void load_apps(void)
{
    app_count = 0;
    read_apps_in("/mnt/us/.local/share/applications", false);
    read_apps_in(USER_APPS, true);
    read_apps_in("/usr/share/applications", false);
    int fd = open(MIMEAPPS, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, defaults, sizeof defaults - 1) : 0;
    defaults[n > 0 ? n : 0] = '\0';
    if (fd >= 0) close(fd);
}

static bool handles(const struct app *a, const char *mime)
{
    size_t n = strlen(mime);
    for (const char *p = strstr(a->mime, mime); p; p = strstr(p + 1, mime))
        if (p[-1] == ';' && (p[n] == ';' || !p[n])) return true;
    return false;
}

/* The default app for a type: mimeapps.list names it, else the first that declares it. */
static const struct app *app_for(const char *mime)
{
    const char *group = strstr(defaults, "[Default Applications]");
    char key[160];
    int k = snprintf(key, sizeof key, "\n%s=", mime);
    const char *line = group ? strstr(group, key) : nullptr;
    for (const char *id = line ? line + k : nullptr; id && *id && *id != '\n';) {
        size_t n = strcspn(id, ";\n");
        for (size_t i = 0; i < app_count; ++i)
            if (strlen(apps[i].id) == n && !strncmp(apps[i].id, id, n)) return &apps[i];
        id += n + (id[n] == ';');
    }
    for (size_t i = 0; i < app_count; ++i)
        if (handles(&apps[i], mime)) return &apps[i];
    return nullptr;
}

/* The apps that open a book: its default first, then the others that declare its type. */
static size_t book_apps(const struct item *it, const struct app *out[4])
{
    const char *mime = formats[it->format].mime;
    const struct app *first = app_for(mime);
    size_t n = 0;
    if (first) out[n++] = first;
    for (size_t i = 0; i < app_count && n < 4; ++i)
        if (&apps[i] != first && handles(&apps[i], mime)) out[n++] = &apps[i];
    return n;
}

/* Splits Exec as the desktop entry spec quotes it and puts the file in place
 * of %f, %F, %u or %U; other field codes are dropped. */
static void start(const struct app *a, const char *file)
{
    size_t used = 0, argc = 0;
    bool placed = false;
    for (const char *p = a->exec; *p && argc + 1 < sizeof launch_argv / sizeof *launch_argv;) {
        while (*p == ' ') ++p;
        if (!*p) break;
        char *arg = launch_text + used;
        bool quoted = false, empty = true;
        for (; *p && (quoted || *p != ' ') && used + 4096 < sizeof launch_text; ++p) {
            if (*p == '"') { quoted = !quoted; continue; }
            if (*p == '\\' && quoted && p[1]) { launch_text[used++] = *++p; continue; }
            if (*p == '%' && p[1]) {
                ++p;
                if (*p == '%') launch_text[used++] = '%';
                else if (strchr("fFuU", *p) && file) {
                    size_t n = strlen(file);
                    memcpy(launch_text + used, file, n);
                    used += n;
                    placed = true;
                }
                empty = false;
                continue;
            }
            launch_text[used++] = *p;
            empty = false;
        }
        launch_text[used++] = '\0';
        if (!empty && *arg) launch_argv[argc++] = arg;
    }
    if (file && !placed && argc + 1 < sizeof launch_argv / sizeof *launch_argv)
        launch_argv[argc++] = strcpy(launch_text + used, file);
    launch_argv[argc] = nullptr;
    launching = argc > 0;
}

/* Settings */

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

static int setting(const char *key, int fallback)
{
    char value[16];
    return ereaderos_config_get(key, value, sizeof value) ? fallback : atoi(value);
}

static void set_setting(const char *key, int value)
{
    char text[16];
    snprintf(text, sizeof text, "%d", value);
    (void)ereaderos_config_set(key, text);
}

static const unsigned sleep_steps[] = { 0, 2, 5, 10, 15, 30, 60 };

/* Steps through the choices and wraps from an hour back to never. */
static void next_sleep(void)
{
    unsigned minutes = (unsigned)setting("idle_minutes", 10);
    size_t i = 0, n = sizeof sleep_steps / sizeof *sleep_steps;
    while (i < n && sleep_steps[i] <= minutes) ++i;
    char request[24], reply[64];
    set_setting("idle_minutes", (int)sleep_steps[i % n]);
    snprintf(request, sizeof request, "idle %u", sleep_steps[i % n]);
    (void)ereaderos_request(request, reply, sizeof reply);
}

/* Interface size, dark mode and the time zone, read from the shared config. */
static void apply_settings(void)
{
    static const int scale[] = { 100, 120, 140 }, rows[] = { 7, 6, 6 };
    unsigned i = (unsigned)setting("interface_size", 0) % 3;
    sz = (typeof(sz)){ 26 * scale[i] / 100, 32 * scale[i] / 100, 38 * scale[i] / 100, 46 * scale[i] / 100,
                       (NAV - FOOT - BAR - HEAD) / rows[i] };
    ui_night(setting("dark", 0));
    int offset = setting("utc_offset", 0);
    char tz[16];
    if (offset) snprintf(tz, sizeof tz, "<%+03d>%d", offset, -offset);
    else snprintf(tz, sizeof tz, "UTC0");
    setenv("TZ", tz, 1);
    tzset();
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

/* Geometry */

static int list_top(void) { return tab == LIBRARY_TAB ? (searching ? BAR + HEAD : LIST_Y) : BAR + HEAD; }
static int list_bottom(void) { return searching ? KEYS_Y : NAV - FOOT; }
static struct ui_box row(int i) { return (struct ui_box){ 0, list_top() + i * sz.row, UI_W, sz.row }; }
/* The book page's actions sit directly under its cover. */
static struct ui_box action(int i) { return (struct ui_box){ 0, BAR + HEAD + HERO_H + 32 + i * sz.row, UI_W, sz.row }; }
static size_t per_page(void)
{
    return tab == LIBRARY_TAB && grid && shelf != FOLDERS && !searching ? 8 : (size_t)((list_bottom() - list_top()) / sz.row);
}
static size_t pages(void) { return list.shown ? (list.shown + per_page() - 1) / per_page() : 1; }
static struct ui_box cell(size_t i)
{
    return (struct ui_box){ M + (int)(i % 4) * (GRID_W + 32), LIST_Y + 16 + (int)(i / 4) * GRID_CELL, GRID_W, GRID_CELL - 16 };
}
static struct ui_box shelf_box(int y, size_t i) { return (struct ui_box){ M + (int)i * (SHELF_W + 45), y, SHELF_W, SHELF_H + 24 }; }
static struct ui_box chip(int i) { return (struct ui_box){ i * (UI_W / 5), BAR + HEAD, UI_W / 5, CHIPS }; }
static struct ui_box toggle(int i) { return (struct ui_box){ UI_W * (2 * i + 1) / 6 - 90, BAR + 232, 180, 120 }; }

/* Drawing */

/* A book's cover, saved once as raw 240x320 gray beside its own metadata, is
 * mapped while it is drawn; without one, the title stands in. */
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

static void draw_progress(struct ui_box b, const struct item *it)
{
    ui_fill(b, 0xcc);
    int done = it->finished ? 10000 : it->progress;
    if (done > 0) ui_fill((struct ui_box){ b.x, b.y, b.w * done / 10000, b.h }, 0);
}

/* Time, the pull-down handle, then charge on the right. */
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
    static const char *const icons[] = { UI_HOME, UI_BOOKS, UI_APPS, UI_GEAR };
    static const char *const names[] = { "Home", "Library", "Apps", "Settings" };
    ui_fill(NAVBAR, 255);
    ui_fill((struct ui_box){ 0, NAV, UI_W, 1 }, 0xaa);
    for (int i = 0; i < 4; ++i) {
        uint8_t ink = i == tab ? 0 : 0x77;
        if (i == tab) ui_fill((struct ui_box){ i * TAB + 48, NAV, TAB - 96, 6 }, 0);
        ui_text((struct ui_box){ i * TAB, NAV + 20, TAB, 56 }, icons[i], 40, UI_ICON, UI_CENTER, ink, 1);
        ui_text((struct ui_box){ i * TAB, NAV + 80, TAB, 40 }, names[i], sz.caption, i == tab ? UI_BOLD : UI_REGULAR, UI_CENTER, ink, 1);
    }
}

static void draw_heading(const char *title, bool back)
{
    if (back) ui_text((struct ui_box){ M - 8, BAR, 40, HEAD }, UI_BACK, sz.body, UI_ICON, UI_LEFT, 0, 1);
    ui_text((struct ui_box){ back ? M + 40 : M, BAR, 420, HEAD }, title, sz.headline, UI_BOLD, UI_LEFT, 0, 1);
}

/* One list row. Books show their cover; folders, files and settings an icon.
 * A row with a detail line is an item, and its name leads in bold. */
static void draw_row(struct ui_box r, const char *icon, const char *book, const char *title, const char *detail, const char *value)
{
    int thumb = sz.row - 32, line = sz.body * 3 / 2, small = sz.caption * 3 / 2;
    if (icon) ui_text((struct ui_box){ M, r.y, 64, sz.row }, icon, sz.body + 4, UI_ICON, UI_CENTER, 0x44, 1);
    else draw_cover((struct ui_box){ M, r.y + 16, thumb * 3 / 4, thumb }, book, "");
    int x = icon ? M + 96 : M + thumb * 3 / 4 + 32, right = value && *value ? 760 : UI_W - M;
    if (detail && *detail) {
        int top = r.y + (sz.row - line - small) / 2;
        ui_text((struct ui_box){ x, top, right - x, line }, title, sz.body, UI_BOLD, UI_LEFT, 0, 1);
        ui_text((struct ui_box){ x, top + line, right - x, small }, detail, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    } else ui_text((struct ui_box){ x, r.y, right - x, sz.row }, title, sz.body, UI_REGULAR, UI_LEFT, 0, 1);
    if (value) ui_text((struct ui_box){ right + 16, r.y, UI_W - M - right - 16, sz.row }, value, sz.caption, UI_REGULAR, UI_RIGHT, 0x44, 1);
    ui_fill((struct ui_box){ M, r.y + sz.row - 1, UI_W - 2 * M, 1 }, 0xaa);
}

static void draw_pager(void)
{
    if (pages() < 2 || searching) return;
    char where[32];
    snprintf(where, sizeof where, "Page %zu of %zu", page + 1, pages());
    ui_text(PREVIOUS, UI_BACK, sz.body, UI_ICON, UI_CENTER, page ? 0 : 0xcc, 1);
    ui_text((struct ui_box){ PREVIOUS.x + PREVIOUS.w, NAV - FOOT, NEXT.x - PREVIOUS.x - PREVIOUS.w, FOOT }, where, sz.caption, UI_REGULAR, UI_CENTER, 0x33, 1);
    ui_text(NEXT, UI_NEXT, sz.body, UI_ICON, UI_CENTER, page + 1 < pages() ? 0 : 0xcc, 1);
}

/* The keyboard for search: lower case, a space, delete and done. */
static const char *const key_rows[] = { "qwertyuiop", "asdfghjkl", "zxcvbnm" };

static struct ui_box key_box(int r, int i)
{
    int n = (int)strlen(key_rows[r]), w = UI_W / 10, x = (UI_W - n * w) / 2 - (r == 2 ? w / 2 : 0);
    return (struct ui_box){ x + i * w, KEYS_Y + r * KEYCAP, w, KEYCAP };
}
static constexpr struct ui_box ERASE = { 856, KEYS_Y + 2 * KEYCAP, 216, KEYCAP }, SPACE = { 0, KEYS_Y + 3 * KEYCAP, UI_W, KEYCAP };

static void draw_keys(void)
{
    ui_fill((struct ui_box){ 0, KEYS_Y, UI_W, UI_H - KEYS_Y }, 0xee);
    ui_fill((struct ui_box){ 0, KEYS_Y, UI_W, 2 }, 0);
    for (int r = 0; r < 3; ++r)
        for (int i = 0; key_rows[r][i]; ++i)
            ui_text(key_box(r, i), (char[2]){ key_rows[r][i], 0 }, sz.title, UI_REGULAR, UI_CENTER, 0, 1);
    ui_text(ERASE, UI_ERASE, sz.title, UI_ICON, UI_CENTER, 0, 1);
    ui_text(SPACE, "space", sz.caption, UI_REGULAR, UI_CENTER, 0x55, 1);
}

static void draw_library(void)
{
    if (searching) {
        struct ui_box field = { M, BAR + 20, DONE.x - M - 16, HEAD - 40 };
        ui_round(field, 36, 0);
        ui_round((struct ui_box){ field.x + 2, field.y + 2, field.w - 4, field.h - 4 }, 34, 255);
        ui_text((struct ui_box){ field.x + 32, field.y, field.w - 64, field.h }, *query ? query : "Title or author",
                sz.body, UI_REGULAR, UI_LEFT, *query ? 0 : 0x88, 1);
        ui_text(DONE, "Done", sz.body, UI_BOLD, UI_CENTER, 0, 1);
    } else if (shelf == FOLDERS && strcmp(folder, LIBRARY)) {
        draw_heading(strrchr(folder, '/') + 1, true);
    } else {
        static const char *const orders[] = { "Recent", "Title", "Author" };
        draw_heading("Library", false);
        if (shelf != FOLDERS) {
            ui_text((struct ui_box){ SORT.x, BAR, SORT.w - 40, HEAD }, orders[order], sz.caption, UI_REGULAR, UI_RIGHT, 0x33, 1);
            ui_text((struct ui_box){ SORT.x + SORT.w - 32, BAR, 32, HEAD }, UI_DOWN, sz.caption, UI_ICON, UI_RIGHT, 0x33, 1);
            ui_text(VIEW, grid ? UI_LIST : UI_GRID, sz.title, UI_ICON, UI_CENTER, 0, 1);
        }
        ui_text(SEARCH, UI_SEARCH, sz.title, UI_ICON, UI_CENTER, 0, 1);
    }
    if (!searching) {
        static const char *const names[] = { "All", "Reading", "New", "Finished", "Folders" };
        for (int i = 0; i < 5; ++i) {
            struct ui_box c = chip(i);
            ui_text(c, names[i], sz.caption, i == shelf ? UI_BOLD : UI_REGULAR, UI_CENTER, i == shelf ? 0 : 0x66, 1);
            if (i == shelf) ui_fill((struct ui_box){ c.x + 40, c.y + c.h - 10, c.w - 80, 4 }, 0);
        }
        ui_fill((struct ui_box){ 0, LIST_Y - 1, UI_W, 1 }, 0xaa);
    }
    size_t first = page * per_page();
    for (size_t i = first; i < list.shown && i < first + per_page(); ++i) {
        const struct item *it = &list.items[list.view[i]];
        char value[16] = "";
        if (grid && shelf != FOLDERS && !searching) {
            struct ui_box c = cell(i - first);
            draw_cover((struct ui_box){ c.x, c.y, GRID_W, GRID_H }, at(it->path), at(it->title));
            draw_progress((struct ui_box){ c.x, c.y + GRID_H + 10, GRID_W, 5 }, it);
            ui_text((struct ui_box){ c.x, c.y + GRID_H + 20, GRID_W, sz.caption * 3 / 2 }, at(it->title), sz.caption, UI_REGULAR, UI_LEFT, 0, 1);
            continue;
        }
        if (it->kind == BOOK && shelf != FOLDERS) progress_text(it, value);
        draw_row(row((int)(i - first)), shelf == FOLDERS ? (it->kind == FOLDER ? UI_FOLDER : it->kind == BOOK ? UI_BOOKS : UI_FILE) : nullptr,
                 at(it->path), at(it->title), at(it->detail), value);
    }
    if (!list.shown)
        ui_text((struct ui_box){ M, list_top() + 80, UI_W - 2 * M, 160 },
                searching ? "No books match." : shelf == FOLDERS ? "This folder is empty." :
                list.count ? "No books on this shelf." : "No books yet. Connect to a computer and copy books into the documents folder.",
                sz.body, UI_REGULAR, UI_CENTER, 0x55, 3);
    if (searching) draw_keys();
    else draw_pager();
}

/* The book being read leads; then up to four recent books and four new ones. */
static void draw_home(void)
{
    size_t opened_n = 0, fresh[4], fresh_n = 0;
    for (size_t i = 0; i < list.shown && opened(&list.items[list.view[i]]); ++i) ++opened_n;
    for (size_t i = 0; i < list.count; ++i) {
        const struct item *it = &list.items[i];
        if (opened(it)) continue;
        size_t at_n = fresh_n < 4 ? fresh_n++ : 4;
        while (at_n > 0 && list.items[fresh[at_n - 1]].added < it->added) { if (at_n < 4) fresh[at_n] = fresh[at_n - 1]; --at_n; }
        if (at_n < 4) fresh[at_n] = i;
    }
    if (!list.count) {
        ui_text((struct ui_box){ M, 520, UI_W - 2 * M, 64 }, "No books yet", sz.headline, UI_BOLD, UI_CENTER, 0, 1);
        ui_text((struct ui_box){ 136, 600, 800, 100 }, "Connect to a computer and copy books into the documents folder.",
                sz.body, UI_REGULAR, UI_CENTER, 0x55, 2);
        return;
    }
    const struct item *b = opened_n ? &list.items[list.view[0]] : &list.items[fresh[0]];
    char done[16];
    int x = M + HERO_W + 40, w = UI_W - M - x, y = BAR + 32;
    progress_text(b, done);
    draw_cover((struct ui_box){ M, y, HERO_W, HERO_H }, at(b->path), at(b->title));
    struct ui_box title = ui_text((struct ui_box){ x, y, w, sz.headline * 4 }, at(b->title), sz.headline, UI_BOLD, UI_LEFT, 0, 3);
    int ty = title.y + title.h + 16;
    if (*at(b->detail)) { ui_text((struct ui_box){ x, ty, w, sz.body * 3 / 2 }, at(b->detail), sz.body, UI_REGULAR, UI_LEFT, 0x55, 1); ty += sz.body * 3 / 2; }
    draw_progress((struct ui_box){ x, ty + 32, w, 6 }, b);
    ui_text((struct ui_box){ x, ty + 46, w, sz.caption * 3 / 2 }, done, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    y += HERO_H + 40;
    for (int s = 0; s < 2; ++s) {
        size_t n = s ? fresh_n : opened_n > 1 ? (opened_n - 1 < 4 ? opened_n - 1 : 4) : 0;
        if (!n || (s && !opened_n && n < 2)) continue;
        ui_text((struct ui_box){ M, y, 600, 56 }, s ? "Recently added" : "Recent", sz.title, UI_BOLD, UI_LEFT, 0, 1);
        y += 72;
        for (size_t i = 0; i < n; ++i) {
            const struct item *it = &list.items[s ? fresh[i] : list.view[i + 1]];
            struct ui_box t = shelf_box(y, i);
            draw_cover((struct ui_box){ t.x, t.y, SHELF_W, SHELF_H }, at(it->path), at(it->title));
            draw_progress((struct ui_box){ t.x, t.y + SHELF_H + 10, SHELF_W, 5 }, it);
        }
        y += SHELF_H + 48;
    }
}

static void draw_apps(void)
{
    draw_heading("Apps", false);
    for (size_t i = 0; i < app_count && (int)i < (list_bottom() - list_top()) / sz.row; ++i) {
        bool reader = false;
        for (size_t f = 0; f < FORMATS && !reader; ++f) reader = handles(&apps[i], formats[f].mime);
        draw_row(row((int)i), apps[i].terminal ? UI_TERMINAL : reader ? UI_BOOKS : UI_APPS, nullptr, apps[i].name, apps[i].comment, nullptr);
    }
    ui_text((struct ui_box){ M, NAV - FOOT, UI_W - 2 * M, FOOT }, "Add apps: copy a folder with a .desktop file into apps",
            sz.caption, UI_REGULAR, UI_CENTER, 0x77, 2);
}

/* A book's page: its cover and facts, then what can be done with it. */
static void draw_details(void)
{
    const struct item *it = &list.items[details];
    char facts[96], done[16];
    struct stat st;
    progress_text(it, done);
    snprintf(facts, sizeof facts, "%s, %.1f MB, %s", formats[it->format].ext,
             stat(at(it->path), &st) ? 0.0 : (double)st.st_size / 1048576, done);
    for (char *c = facts; *c && *c != ','; ++c) *c &= ~0x20;
    draw_heading("Book", true);
    int x = M + HERO_W + 40, w = UI_W - M - x, y = BAR + HEAD;
    draw_cover((struct ui_box){ M, y, HERO_W, HERO_H }, at(it->path), at(it->title));
    struct ui_box title = ui_text((struct ui_box){ x, y, w, sz.headline * 4 }, at(it->title), sz.headline, UI_BOLD, UI_LEFT, 0, 3);
    int ty = title.y + title.h + 16;
    if (*at(it->detail)) { ui_text((struct ui_box){ x, ty, w, sz.body * 3 / 2 }, at(it->detail), sz.body, UI_REGULAR, UI_LEFT, 0x55, 1); ty += sz.body * 3 / 2; }
    ui_text((struct ui_box){ x, ty + 16, w, sz.caption * 3 / 2 }, facts, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    const struct app *choices[4];
    size_t n = book_apps(it, choices);
    char line[96];
    for (size_t i = 0; i < n; ++i) {
        snprintf(line, sizeof line, i ? "Open in %s" : "Read in %s", choices[i]->name);
        draw_row(action((int)i), i ? UI_APPS : UI_BOOKS, nullptr, line, nullptr, nullptr);
    }
    draw_row(action((int)n), UI_TRASH, nullptr, "Delete book", nullptr, armed == (int)n ? "Tap again to delete" : nullptr);
}

/* Settings pages share one shape: rows with a value on the right. */
struct entry { const char *icon, *name; char value[40]; };

static size_t settings_entries(struct entry e[7])
{
    char light[8];
    unsigned minutes = (unsigned)setting("idle_minutes", 10);
    switch (settings_page) {
    case TOP:
        e[0] = (struct entry){ UI_LIGHT, "Display", "" };
        e[1] = (struct entry){ UI_MOON, "Sleep", "" };
        e[2] = (struct entry){ UI_CLOCK, "Date and time", "" };
        e[3] = (struct entry){ UI_INFO, "About", "" };
        e[4] = (struct entry){ UI_TERMINAL, "Terminal", "" };
        e[5] = (struct entry){ UI_RESTART, "Restart", "" };
        e[6] = (struct entry){ UI_POWER, "Power off", "" };
        if (armed == 5) snprintf(e[5].value, sizeof e[5].value, "Tap again to restart");
        if (armed == 6) snprintf(e[6].value, sizeof e[6].value, "Tap again to power off");
        return 7;
    case DISPLAY:
        light_text(light_level(), light);
        e[0] = (struct entry){ UI_LIGHT, "Reading light", "" };
        e[1] = (struct entry){ UI_FONT, "Interface size", "" };
        e[2] = (struct entry){ UI_MOON, "Dark mode", "" };
        snprintf(e[0].value, sizeof e[0].value, "%s", light);
        snprintf(e[1].value, sizeof e[1].value, "%s", size_names[setting("interface_size", 0) % 3]);
        snprintf(e[2].value, sizeof e[2].value, "%s", setting("dark", 0) ? "On" : "Off");
        return 3;
    case SLEEP:
        e[0] = (struct entry){ UI_CLOCK, "Sleep after", "Never" };
        e[1] = (struct entry){ UI_BOOKS, "Sleep screen", "" };
        if (minutes) snprintf(e[0].value, sizeof e[0].value, "%u min", minutes);
        snprintf(e[1].value, sizeof e[1].value, "%s", setting("sleep_cover", 1) ? "Book cover" : "Plain");
        return 2;
    case TIME: {
        time_t now = time(nullptr);
        struct tm tm;
        int offset = setting("utc_offset", 0);
        e[0] = (struct entry){ UI_CLOCK, "Time", "Not set" };
        e[1] = (struct entry){ UI_MINUS, "Earlier time zone", "" };
        e[2] = (struct entry){ UI_PLUS, "Later time zone", "" };
        if (localtime_r(&now, &tm) && tm.tm_year >= 124) strftime(e[0].value, sizeof e[0].value, "%a %d %b, %H:%M", &tm);
        snprintf(e[1].value, sizeof e[1].value, offset ? "UTC%+d" : "UTC", offset);
        return 3;
    }
    case ABOUT: {
        struct ereaderos_pw4_battery b;
        struct statvfs fs;
        e[0] = (struct entry){ UI_INFO, "ereaderOS", "0.0.1" };
        e[1] = (struct entry){ UI_INFO, "Linux", "" };
        e[2] = (struct entry){ UI_BATTERY, "Battery", "Unknown" };
        e[3] = (struct entry){ UI_FOLDER, "Storage", "" };
        FILE *f = fopen("/proc/sys/kernel/osrelease", "re");
        if (f) { if (fgets(e[1].value, sizeof e[1].value, f)) e[1].value[strcspn(e[1].value, "-\n")] = '\0'; fclose(f); }
        (void)ereaderos_hardware_read_pw4_battery(nullptr, &b);
        if (b.capacity_error.code == EREAD_HARDWARE_OK) snprintf(e[2].value, sizeof e[2].value, "%d%%", b.capacity_percent);
        if (!statvfs("/mnt/us", &fs))
            snprintf(e[3].value, sizeof e[3].value, "%.1f of %.1f GB free", (double)fs.f_bavail * fs.f_frsize / 1e9,
                     (double)fs.f_blocks * fs.f_frsize / 1e9);
        return 4;
    }
    }
    return 0;
}

static void draw_settings(void)
{
    static const char *const titles[] = { "Settings", "Display", "Sleep", "Date and time", "About" };
    struct entry e[7];
    size_t n = settings_entries(e);
    draw_heading(titles[settings_page], settings_page != TOP);
    for (size_t i = 0; i < n; ++i)
        draw_row(row((int)i), e[i].icon, nullptr, e[i].name, nullptr,
                 *e[i].value ? e[i].value : settings_page == TOP && i < 4 ? UI_NEXT_TEXT : nullptr);
}

/* The sheet hangs from the status bar: the reading light, then toggles. */
static void draw_sheet(void)
{
    int level = light_level(), mid = SLIDER.y + SLIDER.h / 2;
    int knob = SLIDER.x + 24 + (level < 0 ? 0 : level) * (SLIDER.w - 48) / MAX_LIGHT;
    char value[8];
    light_text(level, value);
    ui_fill(SHEET, 255);
    ui_text((struct ui_box){ M, BAR + 16, 600, 64 }, "Reading light", sz.body, UI_BOLD, UI_LEFT, 0, 1);
    ui_text((struct ui_box){ UI_W - M - 200, BAR + 16, 200, 64 }, value, sz.body, UI_REGULAR, UI_RIGHT, 0, 1);
    ui_text(DIMMER, UI_MINUS, sz.body, UI_ICON, UI_CENTER, 0, 1);
    ui_text(BRIGHTER, UI_PLUS, sz.body, UI_ICON, UI_CENTER, 0, 1);
    ui_fill((struct ui_box){ SLIDER.x + 24, mid - 3, SLIDER.w - 48, 6 }, 0xbb);
    ui_fill((struct ui_box){ SLIDER.x + 24, mid - 3, knob - SLIDER.x - 24, 6 }, 0);
    ui_round((struct ui_box){ knob - 24, mid - 24, 48, 48 }, 24, 0);
    ui_round((struct ui_box){ knob - 18, mid - 18, 36, 36 }, 18, 255);
    static const char *const icons[] = { UI_MOON, UI_FONT, UI_GEAR }, *const names[] = { "Dark mode", "Text size", "Settings" };
    for (int i = 0; i < 3; ++i) {
        struct ui_box t = toggle(i), dot = { t.x + 54, t.y, 72, 72 };
        bool on = i == 0 && setting("dark", 0);
        ui_round(dot, 36, 0);
        if (!on) ui_round((struct ui_box){ dot.x + 3, dot.y + 3, 66, 66 }, 33, 255);
        ui_text(dot, icons[i], sz.caption, UI_ICON, UI_CENTER, on ? 255 : 0, 1);
        ui_text((struct ui_box){ t.x, t.y + 80, t.w, 40 }, names[i], sz.caption, UI_REGULAR, UI_CENTER, 0, 1);
    }
    ui_text(CLOSE, UI_UP, sz.caption, UI_ICON, UI_CENTER, 0x77, 1);
    ui_fill((struct ui_box){ 0, SHEET.y + SHEET.h - 2, UI_W, 2 }, 0);
}

/* Draws the body, then the bars the area reaches, and refreshes the area;
 * the whole screen or every eighth update flashes to clear ghosting. */
static void draw(struct ui_box area)
{
    ui_fill(searching ? (struct ui_box){ 0, BAR, UI_W, UI_H - BAR } : BODY_AREA, 255);
    if (details >= 0) draw_details();
    else if (tab == HOME) draw_home();
    else if (tab == LIBRARY_TAB) draw_library();
    else if (tab == APPS) draw_apps();
    else draw_settings();
    if (sheet) draw_sheet();
    if (area.y < BAR) draw_status();
    if (area.y + area.h > NAV && !searching) draw_nav();
    (void)ui_show(area, area.h == UI_H || ++refreshes % 8 == 0 ? UI_FLASH : UI_CLEAN);
}

/* Reads settings, apps and KOReader's history, then the books or a folder. */
static void load(void)
{
    apply_settings();
    load_apps();
    if (history.size) munmap((void *)history.text, history.size);
    history.size = 0;
    int fd = open(KO_HOME "/history.lua", O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd >= 0 && !fstat(fd, &st) && st.st_size > 0) {
        const char *m = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) { history.text = m; history.size = (size_t)st.st_size; }
    }
    if (fd >= 0) close(fd);
    if (tab == LIBRARY_TAB && shelf == FOLDERS) scan_folder(); else scan_books();
    enum shelf saved = shelf;
    enum order kept = order;
    if (tab == HOME) shelf = ALL, order = BY_RECENT;
    refine();
    shelf = saved, order = kept;
}

/* Input */

/* A tap acknowledged at once: a border around the target in the fast mode. */
static bool press(struct ui_touch t, struct ui_box b)
{
    if (t.gesture != UI_TAP || !ui_inside(b, t.x, t.y)) return false;
    ui_frame(b, 4, 0);
    (void)ui_show(b, UI_FAST);
    return true;
}

static bool hold(struct ui_touch t, struct ui_box b) { return t.gesture == UI_HOLD && ui_inside(b, t.x, t.y); }

/* An action that takes seconds says so where the pull-down handle sits. */
static void busy(const char *what)
{
    struct ui_box b = { UI_W / 2 - 200, 0, 400, BAR };
    ui_fill(b, 255);
    ui_text(b, what, sz.caption, UI_BOLD, UI_CENTER, 0, 1);
    (void)ui_show(b, UI_FAST);
}

static void open_book(const struct item *it, const struct app *a)
{
    if (!a) a = app_for(formats[it->format].mime);
    if (!a) return;
    busy("Opening…");
    start(a, at(it->path));
}

static int forget(const char *path, const struct stat *, int, struct FTW *) { return remove(path); }

/* Deletes the book and KOReader's sidecar with its notes and cover. */
static void delete_book(const struct item *it)
{
    char sidecar[4128];
    snprintf(sidecar, sizeof sidecar, "%.*s.sdr", (int)(extension(at(it->path)) - at(it->path) - 1), at(it->path));
    (void)unlink(at(it->path));
    (void)nftw(sidecar, forget, 8, FTW_DEPTH | FTW_PHYS);
}

static void on_details(struct ui_touch t)
{
    const struct item *it = &list.items[details];
    const struct app *choices[4];
    size_t n = book_apps(it, choices);
    if (press(t, BACK)) { details = -1; armed = -1; draw(BODY_AREA); return; }
    for (size_t i = 0; i < n; ++i)
        if (press(t, action((int)i))) { open_book(it, choices[i]); return; }
    if (press(t, action((int)n))) {
        if (armed == (int)n) { delete_book(it); details = -1; armed = -1; load(); }
        else armed = (int)n;
        draw(BODY_AREA);
        return;
    }
    if (armed >= 0) { armed = -1; draw(BODY_AREA); }
}

static void show_details(uint32_t index)
{
    if (list.items[index].kind != BOOK) return;
    details = (int)index;
    armed = -1;
    draw(BODY_AREA);
}

static void on_keys(struct ui_touch t)
{
    size_t n = strlen(query);
    if (press(t, DONE)) { searching = false; page = 0; refine(); draw(BELOW); return; }
    if (press(t, ERASE)) { if (n) query[n - 1] = '\0'; }
    else if (press(t, SPACE)) { if (n + 1 < sizeof query) strcat(query, " "); }
    else {
        bool hit = false;
        for (int r = 0; r < 3 && !hit; ++r)
            for (int i = 0; key_rows[r][i] && !hit; ++i)
                if ((hit = press(t, key_box(r, i))) && n + 1 < sizeof query) query[n] = key_rows[r][i], query[n + 1] = '\0';
        if (!hit) {
            for (size_t i = 0; i < list.shown && (int)i < (KEYS_Y - list_top()) / sz.row; ++i)
                if (press(t, row((int)i))) { open_book(&list.items[list.view[i]], nullptr); return; }
                else if (hold(t, row((int)i))) { show_details(list.view[i]); return; }
            return;
        }
    }
    refine();
    draw((struct ui_box){ 0, BAR, UI_W, KEYS_Y - BAR });
}

static void on_library(struct ui_touch t)
{
    if (searching) { on_keys(t); return; }
    bool paged = pages() > 1, forward = t.gesture == UI_LEFT_SWIPE || (paged && press(t, NEXT)),
         back = t.gesture == UI_RIGHT_SWIPE || (paged && press(t, PREVIOUS));
    if (forward || back) {
        if (forward && page + 1 < pages()) ++page;
        else if (back && page) --page;
        else return;
        draw(BODY_AREA);
        return;
    }
    bool nested = shelf == FOLDERS && strcmp(folder, LIBRARY);
    if (nested && press(t, BACK)) { *strrchr(folder, '/') = '\0'; page = 0; load(); draw(BODY_AREA); return; }
    if (!nested && press(t, SEARCH)) { searching = true; *query = '\0'; page = 0; refine(); draw(BELOW); return; }
    if (!nested && shelf != FOLDERS && press(t, VIEW)) { grid = !grid; set_setting("library_grid", grid); page = 0; draw(BODY_AREA); return; }
    if (!nested && shelf != FOLDERS && press(t, SORT)) { order = (enum order)((order + 1) % 3); page = 0; refine(); draw(BODY_AREA); return; }
    for (int i = 0; i < 5; ++i)
        if (press(t, chip(i))) {
            bool reload = (i == FOLDERS) != (shelf == FOLDERS);
            shelf = (enum shelf)i;
            snprintf(folder, sizeof folder, LIBRARY);
            page = 0;
            if (reload) load(); else refine();
            draw(BODY_AREA);
            return;
        }
    size_t first = page * per_page();
    for (size_t i = first; i < list.shown && i < first + per_page(); ++i) {
        struct ui_box b = grid && shelf != FOLDERS ? cell(i - first) : row((int)(i - first));
        const struct item *it = &list.items[list.view[i]];
        if (hold(t, b)) { show_details(list.view[i]); return; }
        if (!press(t, b)) continue;
        if (it->kind == BOOK) { open_book(it, nullptr); return; }
        if (it->kind == FOLDER) { snprintf(folder, sizeof folder, "%s", at(it->path)); page = 0; load(); draw(BODY_AREA); }
        return;
    }
}

static void on_apps(struct ui_touch t)
{
    for (size_t i = 0; i < app_count && (int)i < (list_bottom() - list_top()) / sz.row; ++i)
        if (press(t, row((int)i))) { busy("Opening…"); start(&apps[i], nullptr); return; }
}

static void on_settings(struct ui_touch t)
{
    char reply[64];
    struct entry e[7];
    size_t n = settings_entries(e);
    if (settings_page != TOP && press(t, BACK)) { settings_page = TOP; armed = -1; draw(BODY_AREA); return; }
    for (size_t i = 0; i < n; ++i) {
        if (!press(t, row((int)i))) continue;
        int was = armed;
        armed = -1;
        switch (settings_page) {
        case TOP:
            if (i < 4) settings_page = (enum page_id)(i + 1);
            else if (i == 4) { busy("Opening…"); for (size_t a = 0; a < app_count; ++a) if (strstr(apps[a].id, "terminal")) start(&apps[a], nullptr); if (launching) return; }
            else if (was == (int)i) {
                busy(i == 5 ? "Restarting…" : "Powering off…");
                if (!ereaderos_request(i == 5 ? "reboot" : "poweroff", reply, sizeof reply)) return;
            } else armed = (int)i;
            break;
        case DISPLAY:
            if (i == 0) sheet = true;
            else if (i == 1) { set_setting("interface_size", (setting("interface_size", 0) + 1) % 3); apply_settings(); page = 0; draw(SCREEN); return; }
            else { set_setting("dark", !setting("dark", 0)); apply_settings(); draw(SCREEN); return; }
            break;
        case SLEEP:
            if (i == 0) next_sleep(); else set_setting("sleep_cover", !setting("sleep_cover", 1));
            break;
        case TIME:
            if (i > 0) { set_setting("utc_offset", setting("utc_offset", 0) + (i == 1 ? -1 : 1)); apply_settings(); draw(SCREEN); return; }
            break;
        case ABOUT:
            break;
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
    else if (press(t, toggle(0))) { set_setting("dark", !setting("dark", 0)); apply_settings(); draw(SCREEN); return; }
    else if (press(t, toggle(1))) { set_setting("interface_size", (setting("interface_size", 0) + 1) % 3); apply_settings(); page = 0; draw(SCREEN); return; }
    else if (press(t, toggle(2))) { sheet = false; details = -1; tab = SETTINGS; settings_page = DISPLAY; load(); draw(SCREEN); return; }
    else if (!press(t, CLOSE) && t.gesture == UI_TAP && ui_inside(SHEET, t.x, t.y)) return;
    else { sheet = false; draw(BODY_AREA); return; }
    set_light(level < 0 ? 0 : level > MAX_LIGHT ? MAX_LIGHT : level);
    draw(SHEET);
}

static void on_home(struct ui_touch t)
{
    size_t opened_n = 0;
    for (size_t i = 0; i < list.shown && opened(&list.items[list.view[i]]); ++i) ++opened_n;
    if (!list.count) return;
    struct ui_box hero = { M, BAR + 32, UI_W - 2 * M, HERO_H };
    if (opened_n && (press(t, hero) || hold(t, hero))) {
        if (t.gesture == UI_HOLD) show_details(list.view[0]); else open_book(&list.items[list.view[0]], nullptr);
        return;
    }
    /* The shelves are drawn by draw_home; recompute their boxes the same way. */
    size_t fresh[4], fresh_n = 0;
    for (size_t i = 0; i < list.count; ++i) {
        const struct item *it = &list.items[i];
        if (opened(it)) continue;
        size_t at_n = fresh_n < 4 ? fresh_n++ : 4;
        while (at_n > 0 && list.items[fresh[at_n - 1]].added < it->added) { if (at_n < 4) fresh[at_n] = fresh[at_n - 1]; --at_n; }
        if (at_n < 4) fresh[at_n] = i;
    }
    if (!opened_n && fresh_n && (press(t, hero) || hold(t, hero))) {
        if (t.gesture == UI_HOLD) show_details((uint32_t)fresh[0]); else open_book(&list.items[fresh[0]], nullptr);
        return;
    }
    int y = BAR + 32 + HERO_H + 40;
    for (int s = 0; s < 2; ++s) {
        size_t n = s ? fresh_n : opened_n > 1 ? (opened_n - 1 < 4 ? opened_n - 1 : 4) : 0;
        if (!n || (s && !opened_n && n < 2)) continue;
        y += 72;
        for (size_t i = 0; i < n; ++i) {
            uint32_t index = s ? (uint32_t)fresh[i] : list.view[i + 1];
            struct ui_box b = shelf_box(y, i);
            if (hold(t, b)) { show_details(index); return; }
            if (press(t, b)) { open_book(&list.items[index], nullptr); return; }
        }
        y += SHELF_H + 48;
    }
}

static void on_touch(struct ui_touch t)
{
    if (sheet) { on_sheet(t); return; }
    if (!searching && (press(t, STATUS) || (t.gesture == UI_DOWN_SWIPE && t.y < 300))) { sheet = true; draw(OPEN_SHEET); return; }
    if (!searching && t.gesture == UI_TAP && ui_inside(NAVBAR, t.x, t.y)) {
        enum tab next = (enum tab)(t.x / TAB);
        (void)press(t, (struct ui_box){ next * TAB, NAV + 1, TAB, UI_H - NAV - 1 });
        if (next == LIBRARY_TAB && tab == LIBRARY_TAB) shelf = ALL;
        tab = next;
        page = 0;
        armed = details = -1;
        settings_page = TOP;
        snprintf(folder, sizeof folder, LIBRARY);
        load();
        draw(BELOW);
        return;
    }
    if (details >= 0) on_details(t);
    else if (tab == HOME) on_home(t);
    else if (tab == LIBRARY_TAB) on_library(t);
    else if (tab == APPS) on_apps(t);
    else on_settings(t);
}

/* Books without a cover get one from a low-priority pass in the background;
 * a pidfd tells the poll loop when it ends, and Home redraws with the covers. */
static void start_covers(void)
{
    if (!coverless || cover_job >= 0) return;
    pid_t pid = fork();
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        execl("/usr/bin/ereaderos-reader", "ereaderos-reader", "--covers", (char *)nullptr);
        _exit(127);
    }
    if (pid > 0 && (cover_job = (int)syscall(434 /* pidfd_open */, pid, 0)) < 0) (void)waitpid(pid, nullptr, 0);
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
    /* Books that arrive (LocalSend, a copy in Terminal) show up at once. */
    int library_watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    (void)inotify_add_watch(library_watch, LIBRARY, IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_CLOSE_WRITE);
    grid = setting("library_grid", 1);
    for (;;) {
        int input;
        apply_settings();
        if (signals < 0 || ui_open() < 0 || (input = ui_input_open()) < 0) return 125;
        launching = sheet = searching = false;
        details = -1;
        load();
        draw(SCREEN);
        start_covers();
        while (!launching) {
            /* poll() skips a negative descriptor: no cover job, no entry. */
            struct pollfd p[] = { { input, POLLIN, 0 }, { signals, POLLIN, 0 }, { cover_job, POLLIN, 0 }, { library_watch, POLLIN, 0 } };
            int ready = poll(p, 4, next_minute());
            if (ready < 0) continue;
            if (p[1].revents) { ui_close(); return 0; }
            if (cover_job >= 0 && p[2].revents) {
                while (waitpid(-1, nullptr, WNOHANG) > 0) {}
                close(cover_job);
                cover_job = -1;
                if (!sheet && details < 0 && !searching && tab != SETTINGS) { load(); draw(BODY_AREA); }
                continue;
            }
            if (p[3].revents) {
                alignas(struct inotify_event) char events[4096];
                bool books = false;
                for (ssize_t n; (n = read(library_watch, events, sizeof events)) > 0;)
                    for (char *e = events; e < events + n; e += sizeof(struct inotify_event) + ((struct inotify_event *)e)->len)
                        books |= ((struct inotify_event *)e)->len && ((struct inotify_event *)e)->name[0] != '.';
                if (books && !sheet && details < 0 && !searching && tab != SETTINGS) { load(); draw(BODY_AREA); start_covers(); }
                continue;
            }
            if (!ready) {
                char before[sizeof status_text];
                memcpy(before, status_text, sizeof before);
                draw_status();
                if (strcmp(before, status_text)) (void)ui_show(STATUS, UI_CLEAN);
                continue;
            }
            struct input_event events[64];
            ssize_t n = read(input, events, sizeof events);
            for (ssize_t i = 0; i < n / (ssize_t)sizeof *events && !launching; ++i) {
                struct ui_touch t;
                if (ui_input_feed(&events[i], &t)) on_touch(t);
            }
        }
        close(input);
        ui_close();
        (void)ereaderos_app_run(launch_argv);
    }
}

/* The sleep screen is the cover of the book being read, or plain, with a
 * small tag that says the Kindle sleeps; the saved screen returns on wake. */
int ereaderos_sleep_screen(bool show)
{
    static uint8_t *saved;
    if (!show && !saved) return 0;
    apply_settings();
    int result = ui_open();
    if (result < 0) return result;
    size_t bytes;
    uint8_t *pixels = ui_pixels(&bytes);
    if (show) {
        free(saved);
        if (!(saved = malloc(bytes))) { ui_close(); return -1; }
        memcpy(saved, pixels, bytes);
        tab = HOME;
        load(); /* this process never leaves Home: the current book leads */
        ui_fill(SCREEN, 255);
        if (list.shown && setting("sleep_cover", 1)) draw_cover(SCREEN, at(list.items[list.view[0]].path), at(list.items[list.view[0]].title));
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
