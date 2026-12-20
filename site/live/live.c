/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ereaderOS on the page: the interface itself, compiled for the web. This file
 * stands where the rest of the Kindle would be: the disk, the battery, Wi-Fi,
 * the daemon, and the readers it starts. */
#include "../../src/runtime/ereaderos-shell.c"
#include "disk.h"
#include "panel.h"

#define EXPORT(name) __attribute__((export_name(#name))) name
#define DOCS "/mnt/us/documents/"

/* ---- the books, and what readers keep about them ---- */

enum { BOOKS = 10 };
static struct { const char *name, *title, *author; int size, page, pages, finished; } books[BOOKS] = {
    { "The Count of Monte Cristo - Alexandre Dumas", "The Count of Monte Cristo", "Alexandre Dumas", 1657264, 412, 2332, 0 },
    { "Dracula - Bram Stoker", "Dracula", "Bram Stoker", 634014, 2, 720, 0 },
    { "Moby Dick - Herman Melville", "Moby Dick", "Herman Melville", 1165515, 0, 1088, 0 },
    { "Mrs Dalloway - Virginia Woolf", "Mrs Dalloway", "Virginia Woolf", 756229, 0, 291, 0 },
    { "Pride and Prejudice - Jane Austen", "Pride and Prejudice", "Jane Austen", 831931, 0, 604, 0 },
    { "The Adventures of Sherlock Holmes - Arthur Conan Doyle", "The Adventures of Sherlock Holmes", "Arthur Conan Doyle", 742061, 0, 488, 0 },
    { "The Great Gatsby - F. Scott Fitzgerald", "The Great Gatsby", "F. Scott Fitzgerald", 442435, 0, 250, 0 },
    { "The Picture of Dorian Gray - Oscar Wilde", "The Picture of Dorian Gray", "Oscar Wilde", 634140, 0, 373, 0 },
    { "The Time Machine - H. G. Wells", "The Time Machine", "H. G. Wells", 535522, 0, 158, 0 },
    { "Treasure Island - Robert Louis Stevenson", "Treasure Island", "Robert Louis Stevenson", 720592, 0, 339, 0 },
};
static const uint8_t jpegs[] = {
#embed "assets/covers.bin"
};
static const char notes_text[] = "    [\"annotations\"] = {\n"
    "        [1] = {\n            [\"chapter\"] = \"XVII: The Abbé’s Chamber\",\n            [\"drawer\"] = \"lighten\",\n            [\"pageno\"] = 276,\n"
    "            [\"text\"] = \"misfortune is needed to bring to light the treasures of the human intellect.\",\n        },\n"
    "        [2] = {\n            [\"chapter\"] = \"XX: The Cemetery of the Château d’If\",\n            [\"drawer\"] = \"lighten\",\n            [\"note\"] = \"The turn of the story.\",\n"
    "            [\"pageno\"] = 359,\n            [\"text\"] = \"The sea is the cemetery of the Château d’If.\",\n        },\n    },\n";

/* The same file KOReader keeps beside a book once it is opened. */
static void keep_book(int i, uint64_t when)
{
    char path[512], text[2048];
    int n = snprintf(text, sizeof text, "return {\n%s    [\"doc_props\"] = {\n        [\"authors\"] = \"%s\",\n        [\"title\"] = \"%s\",\n    },\n"
                     "    [\"percent_finished\"] = %.4f,\n    [\"summary\"] = {\n        [\"status\"] = \"%s\",\n    },\n}\n",
                     i ? "" : notes_text, books[i].author, books[i].title, books[i].finished ? 1 : books[i].page / (double)books[i].pages,
                     books[i].finished ? "complete" : "reading");
    snprintf(path, sizeof path, DOCS "%s.sdr/metadata.epub.lua", books[i].name);
    disk_put(path, text, (size_t)n, when);
}

static int book_of(const char *path)
{
    size_t n = strlen(DOCS);
    for (int i = 0; i < BOOKS && path && !strncmp(path, DOCS, n); ++i)
        if (!strncmp(path + n, books[i].name, strlen(books[i].name))) return i;
    return -1;
}

static void keep_history(int newest)
{
    static int order[BOOKS], count;
    int at = 0;
    while (at < count && order[at] != newest) ++at;
    if (at == count) ++count;
    for (; at > 0; --at) order[at] = order[at - 1];
    order[0] = newest;
    char text[2048];
    int n = snprintf(text, sizeof text, "return {\n");
    for (int i = 0; i < count; ++i)
        n += snprintf(text + n, sizeof text - (size_t)n, "    [%d] = {\n        [\"file\"] = \"" DOCS "%s.epub\",\n    },\n", i + 1, books[order[i]].name);
    n += snprintf(text + n, sizeof text - (size_t)n, "}\n");
    disk_put(KO_HOME "/history.lua", text, (size_t)n, 0);
}

static void collections_write(const char *verb, const char *key, const char *file, bool in)
{
    static char text[65536]; /* more than the demo's books and names can fill */
    int n = snprintf(text, sizeof text, "return {\n");
#define PUT(...) do { if (n < (int)sizeof text) n += snprintf(text + n, sizeof text - (size_t)n, __VA_ARGS__); } while (0)
    for (size_t c = 0, all = collections_count(); c <= all; ++c) {
        const char *name = c < all ? collections_key(c) : !strcmp(verb, "add") ? key : nullptr;
        bool this = name && !strcmp(name, key);
        if (!name || (this && !strcmp(verb, "remove"))) continue;
        PUT("    [\"");
        for (const char *ch = name; *ch; ++ch) PUT(*ch == '"' || *ch == '\\' ? "\\%c" : "%c", *ch);
        PUT("\"] = {\n");
        int k = 0;
        for (int i = 0; i < BOOKS; ++i) {
            char path[512];
            snprintf(path, sizeof path, DOCS "%s.epub", books[i].name);
            bool change = this && file && !strcmp(path, file), has = c < all && collections_has(c, path);
            if (change ? in : has) { ++k; PUT("        [%d] = {\n            [\"file\"] = \"%s\",\n            [\"order\"] = %d,\n        },\n", k, path, k); }
        }
        PUT("        [\"settings\"] = {\n            [\"order\"] = %zu,\n        },\n    },\n", c + 1);
    }
    PUT("}\n");
    if (n < (int)sizeof text) disk_put(KO_HOME "/settings/collection.lua", text, (size_t)n, 0);
}

/* No app stays warm on the page. */
void ereaderos_warm_end(void) {}
void ereaderos_memo_verify(const char *dir) { (void)dir; }
int ereaderos_touch_open(int flags) { (void)flags; return -1; }
int ereaderos_app_open(char *const argv[], const char *file) { (void)file; return ereaderos_app_run(argv); }

/* KOReader's own code makes these changes on the device. */
int ereaderos_app_run(char *const argv[])
{
    if (strcmp(argv[1], "--books")) return -1;
    const char *verb = argv[2], *a = argv[3], *b = argv[4];
    int i = !strcmp(verb, "mark") ? book_of(a) : -1;
    if (i >= 0) books[i].finished = !strcmp(b, "complete"), keep_book(i, 0);
    else if (strcmp(verb, "mark")) collections_write(verb, a, b, argv[4] && argv[5] && !strcmp(argv[5], "yes"));
    return 0;
}

/* ---- the rest of the device ---- */

static bool asleep;
static int wish; /* what the page should do: 1 restart, 2 power off */
static enum tab kept_tab;

static void sleep_page(bool on)
{
    if (on == asleep) return;
    if (on) kept_tab = tab;
    (void)ereaderos_sleep_screen(on ? EREADEROS_REST_ASLEEP : EREADEROS_REST_AWAKE);
    (void)ui_open(); /* on the device another process slept, and closed its own */
    asleep = on;
    if (!on) tab = kept_tab, books_stale = true, load();
}

int ereaderos_request(const char *request, char *reply, size_t size)
{
    snprintf(reply, size, "ok");
    if (!strcmp(request, "sleep")) sleep_page(true);
    else if (!strcmp(request, "reboot")) wish = 1;
    else if (!strcmp(request, "poweroff")) wish = 2;
    else if (!strncmp(request, "wifi ", 5)) set_setting("wifi", !strcmp(request + 5, "on"));
    else if (!strcmp(request, "kindle-software")) snprintf(reply, size, "failed");
    return 0;
}

struct tm *page_localtime(const time_t *t, struct tm *out)
{
    long ahead = zone_minutes() * 60;
    time_t local = *t + ahead;
    gmtime_r(&local, out);
    out->tm_gmtoff = ahead;
    return out;
}

ssize_t ereaderos_wpa(const char *command, char *reply, size_t size)
{
    static char joined[33] = "Home";
    const char *answer = "OK\n";
    char text[160];
    if (!strcmp(command, "STATUS")) snprintf(text, sizeof text, "wpa_state=COMPLETED\nssid=%s\n", joined), answer = text;
    else if (!strcmp(command, "LIST_NETWORKS")) answer = "network id / ssid\n0\tHome\n1\tLibrary\n2\tCafe\n";
    else if (!strcmp(command, "SCAN_RESULTS"))
        answer = "bssid / frequency / signal level / flags / ssid\n1\t5180\t-48\t[WPA2-PSK+SAE-CCMP]\tHome\n2\t2437\t-61\t[ESS]\tLibrary\n3\t2462\t-74\t[WPA2-PSK-CCMP]\tCafe\n";
    else if (!strncmp(command, "SELECT_NETWORK ", 15)) snprintf(joined, sizeof joined, "%s", command[15] == '1' ? "Library" : command[15] == '2' ? "Cafe" : "Home");
    else if (!strcmp(command, "ADD_NETWORK")) answer = "2\n";
    return snprintf(reply, size, "%s", answer);
}
int ereaderos_wpa_open(void) { return -1; }
void ereaderos_random(void *out, size_t size) { arc4random_buf(out, size); }
bool ereaderos_boot_is_trial(void) { return false; }
uint64_t ereaderos_device_id(void) { return 0x657265616465724f; }

int nftw(const char *path, int (*visit)(const char *, const struct stat *, int, struct FTW *), int fds, int flags)
{
    static int depth;
    struct stat st;
    struct FTW walk = { .base = strrchr(path, '/') ? (int)(strrchr(path, '/') - path) + 1 : 0, .level = depth };
    if (stat(path, &st)) return -1;
    bool dir = S_ISDIR(st.st_mode);
    int r = flags & FTW_DEPTH && dir ? FTW_CONTINUE : visit(path, &st, dir ? FTW_D : FTW_F, &walk);
    if (!dir || r) return r == FTW_SKIP_SUBTREE ? FTW_CONTINUE : r;
    /* Names first: a visit may delete what is being listed. */
    char names[64][256];
    int count = 0;
    DIR *d = opendir(path);
    for (struct dirent *e; d && count < 64 && (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) snprintf(names[count++], 256, "%s", e->d_name);
    if (d) closedir(d);
    ++depth;
    for (int i = 0; i < count && !r; ++i) {
        char child[1024];
        snprintf(child, sizeof child, "%s/%s", path, names[i]);
        r = nftw(child, visit, fds, flags);
    }
    --depth;
    return !r && flags & FTW_DEPTH ? visit(path, &st, FTW_DP, &walk) : r;
}

/* ---- what the page calls ---- */

static void home(void)
{
    apply_settings();
    launching = sheet = searching = false;
    panel = NO_PANEL;
    dialog = NO_DIALOG;
    details = -1;
    books_stale = stats_stale = true;
    (void)ui_open();
    load();
    draw(SCREEN);
}

void EXPORT(live_start)(int width, int height, int zone)
{
    discover_init();
    char config[96];
    snprintf(config, sizeof config, "library_grid=1\nwifi=1\nfrontlight=20\nutc_minutes=%d\n", zone);
    struct { const char *path, *text; } seed[] = {
        { "/sys/class/backlight/bl/brightness", "1588" }, { "/proc/sys/kernel/osrelease", "7.3.6-ereaderos\n" },
        { "/sys/class/power_supply/bd71827_bat/capacity", "76" }, { "/sys/class/power_supply/bd71827_bat/voltage_now", "3905000" },
        { "/sys/class/power_supply/bd71827_bat/status", "Discharging" },
        { EREADEROS_CONFIG, config },
        { KO_HOME "/settings/collection.lua", "return {\n    [\"favorites\"] = {\n        [1] = {\n            [\"file\"] = \"" DOCS "Pride and Prejudice - Jane Austen.epub\",\n            [\"order\"] = 1,\n        },\n        [\"settings\"] = {\n            [\"order\"] = 1,\n        },\n    },\n}\n" },
        { "/usr/share/applications/koreader.desktop", (const char[]){
#embed "../../src/runtime/koreader.desktop" suffix(, 0)
        } },
        { "/usr/share/applications/terminal.desktop", (const char[]){
#embed "../../src/runtime/terminal.desktop" suffix(, 0)
        } },
        { "/usr/share/applications/discover.desktop", (const char[]){
#embed "../../src/runtime/discover.desktop" suffix(, 0)
        } },
        /* Discover's last search, as the worker leaves it: the demo cannot reach the network. */
        { EREADEROS_RUN "/discover/state", "5 found" },
        /* What Standard Ebooks says of Frankenstein (its words are CC0), as the worker keeps it. */
        { EREADEROS_RUN "/discover/about", "/ebooks/mary-shelley/frankenstein\tA tragic scientist creates a monster in his laboratory.\t77898\t"
            "Fairly difficult\tEnglish\t12 May 2015\t0\thorror,science-fiction\n"
            "Mary Shelley (then Godwin) and Percy Bysshe Shelley were visiting their friend Lord Byron in Geneva one rainy summer. With the "
            "weather against them, they decided to spend their time writing ghost stories for each other. Frankenstein is Mary Shelley\u2019s "
            "submission to their contest, later published anonymously in 1818.\n"
            "Victor Frankenstein, a strange but brilliant scientist, discovers a method of imparting life to inanimate matter. The Monster is "
            "thus born: a hideous, 8-foot-tall creature of muscle, speed, and intellect. Frankenstein\u2019s rejection of his appalling creation "
            "sends it into a spiral of despair, and Frankenstein\u2019s life is never the same.\n"
            "Considered by many to be the first science fiction novel, Frankenstein is a powerful narrative that explores complex themes of "
            "belonging, morality, and the consequences of the power over life and death. This edition is based on Shelley\u2019s revised 1831 edition.\n" },
        { EREADEROS_RUN "/discover/list", "/ebooks/herman-melville/moby-dick\tMoby Dick\tHerman Melville\n"
                                          "/ebooks/bram-stoker/dracula\tDracula\tBram Stoker\n"
                                          "/ebooks/jane-austen/pride-and-prejudice\tPride and Prejudice\tJane Austen\n"
                                          "/ebooks/mary-shelley/frankenstein\tFrankenstein\tMary Shelley\n" /* one not in the library */
                                          "pg:11\tAlice's Adventures in Wonderland\tLewis Carroll\t3\n" }, /* and one of Gutenberg's */
    };
    for (size_t i = 0; i < sizeof seed / sizeof *seed; ++i) disk_put(seed[i].path, seed[i].text, strlen(seed[i].text), 0);
    /* KOReader's own logo, made gray on the device by ereaderos-gray, which the page cannot run: older than its gray copy. */
    static const uint8_t koreader_logo[] = {
#embed "assets/koreader-logo.gray"
    };
    disk_put("/opt/koreader/resources/koreader.png", "png", 3, 1);
    disk_put("/mnt/us/ereaderos/logos/koreader.desktop.gray", koreader_logo, sizeof koreader_logo, 2);
    panel_size(width, height);
}

/* One book at a time, so a slow phone starts in short steps. */
void EXPORT(live_shelve)(int i)
{
    static const uint8_t *jpeg = jpegs;
    const uint8_t *end = jpegs + sizeof jpegs, *next = memmem(jpeg + 2, (size_t)(end - jpeg - 2), "\xff\xd8\xff", 3);
    uint64_t now = (uint64_t)time(nullptr);
    char path[512];
    int w, h;
    uint8_t *gray = panel_jpeg(jpeg, (int)((next ? next : end) - jpeg), &w, &h);
    jpeg = next;
    snprintf(path, sizeof path, DOCS "%s.epub", books[i].name);
    disk_put(path, nullptr, (size_t)books[i].size, now - 86400 * (uint64_t)(BOOKS - i));
    snprintf(path, sizeof path, DOCS "%s.sdr/ereaderos-cover-fill.gray", books[i].name);
    if (gray) disk_put(path, gray, 240 * 320, now - 86400);
    static const int found[] = { 2, 1, 4 }; /* Discover's three results wear the same covers */
    for (int k = 0; k < 3 && gray; ++k) if (found[k] == i) snprintf(path, sizeof path, EREADEROS_RUN "/discover/%d.gray", k), disk_put(path, gray, 240 * 320, now);
    free(gray);
    if (books[i].page) keep_book(i, now - 3600);
}

void EXPORT(live_home)(void)
{
    time_t now = time(nullptr);
    keep_history(1), keep_history(0);
    static const short minutes[] = { 18, 32, 25, 41, 12, 36, 28 };
    char log[2048];
    int n = 0;
    for (int day = 6; day >= 0; --day)
        n += snprintf(log + n, sizeof log - (size_t)n, "%lld %d\t" DOCS "%s.epub\n", (long long)now - day * 86400 - minutes[day] * 60, minutes[day] * 60, books[day % 3 == 2].name);
    disk_put(READING_LOG, log, (size_t)n, 0);
    grid = setting("library_grid", 1);
    wifi_refresh();
    home();
}

/* Home, with nothing open over it, whatever was there. */
void EXPORT(live_reset)(void)
{
    sleep_page(false);
    tab = HOME, settings_page = TOP, stats_open = dock = false, page = home_top = home_depth = 0, shelf = ALL; /* a raised bar is lowered too */
    home();
}

/* A finger on the panel, in its pixels: 0 down, 1 moved, 2 up, 3 gone.
 * True when an app was started: live_app says which. */
int live_book(void);
int EXPORT(live_touch)(int kind, int x, int y, double ms)
{
    if (asleep || launching) return launching;
    struct timeval t = { (time_t)(ms / 1000), (suseconds_t)(fmod(ms, 1000) * 1000) };
    struct input_event e[] = { { t, EV_ABS, ABS_MT_POSITION_X, x }, { t, EV_ABS, ABS_MT_POSITION_Y, y },
                               { t, EV_ABS, ABS_MT_TRACKING_ID, kind ? -1 : 1 }, { t, EV_SYN, kind == 3 ? SYN_DROPPED : SYN_REPORT, 0 } };
    struct ui_touch touched;
    grab_input();
    for (int i = 0; i < 4; ++i) if ((i != 2 || kind != 1) && ui_input_feed(&e[i], &touched)) on_touch(touched);
    /* A lost pointer ends as the kernel ends a lost queue: a report after it, from which the next touch reads afresh. */
    if (kind == 3 && ui_input_feed(&(struct input_event){ t, EV_SYN, SYN_REPORT, 0 }, &touched)) on_touch(touched);
    if (*wifi_note && tab == SETTINGS && settings_page == WIFI_PAGE) { /* the network answers at once */
        *wifi_note = '\0';
        wifi_refresh();
        draw(BELOW);
    }
    if (launching && live_book() >= 0) keep_history(live_book()); /* the book that opened leads, asleep too */
    return launching;
}
/* A finger that stayed still lifts what is under it. */
void EXPORT(live_lift)(double ms)
{
    struct ui_touch touched;
    if (!asleep && !launching && !ui_input_lift((int64_t)(ms * 1000), &touched)) on_touch(touched);
}
/* The book that was opened, -1 for the terminal, -2 for a reader without a book. */
int EXPORT(live_books)(void) { return BOOKS; }
int EXPORT(live_book)(void) { return strstr(launch_argv[0], "terminal") ? -1 : launch_argv[1] ? book_of(launch_argv[1]) : -2; }
/* Opens a book as a tap on it would. */
int EXPORT(live_open)(int book)
{
    char path[512];
    snprintf(path, sizeof path, DOCS "%s.epub", books[book].name);
    for (size_t i = 0; i < list.count && !launching; ++i) if (!strcmp(at(list.items[i].path), path)) open_book(&list.items[i], nullptr);
    if (launching) keep_history(book);
    return launching;
}
/* What the screen shows, for those who hear it: the place, and the page in it. */
const char *EXPORT(live_says)(void)
{
    static char says[200];
    if (asleep) return "Asleep";
    snprintf(says, sizeof says, "%s%s%s", sheet ? "Quick controls over " : "", page_back && page_title && *page_title ? page_title : details >= 0 ? at(list.items[details].title) : searching ? "Search" : tab_names[tab], page_back ? ", a page inside" : "");
    return says;
}
/* Where a place stands in the bottom bar now: places move by hold and drag. */
/* The bottom bar's style: words, icons or strip; the strip raises it first. */
int EXPORT(live_line)(void) { return line; }
int EXPORT(live_place)(int t) { struct ui_box b = slot_box(FIRST_PLACE + tab_place((enum tab)t), NAVBAR); return b.x + b.w / 2; }
int EXPORT(live_page)(int book) { return books[book].page; }
int EXPORT(live_pages)(int book) { return books[book].pages; }
/* The reader or the terminal ended; `page` is where the book stands. */
void EXPORT(live_back)(int book, int page)
{
    if (book >= 0) books[book].page = page, keep_book(book, 0), keep_history(book);
    record_session();
    home();
}
void EXPORT(live_power)(void) { sleep_page(!asleep); }
int EXPORT(live_asleep)(void) { return asleep; }
int EXPORT(live_wish)(void) { int w = wish; wish = 0; return w; }
void EXPORT(live_off)(void) { (void)ereaderos_sleep_screen(EREADEROS_REST_OFF); }
/* Once a minute: the clock, and night mode on its schedule. */
void EXPORT(live_tick)(void)
{
    if (asleep || launching) return;
    char before[sizeof status_text];
    memcpy(before, status_text, sizeof before);
    if (ereaderos_dark() != night_shown) { apply_settings(); draw(SCREEN); return; }
    draw_status();
    if (strcmp(before, status_text)) show(STATUS, false, false);
}
int EXPORT(live_light)(void) { return ereaderos_light_get(); }
int EXPORT(live_dark)(void) { return ereaderos_dark(); }
void EXPORT(live_size)(int width, int height)
{
    bool slept = asleep;
    sleep_page(false);
    panel_size(width, height);
    if (!launching) draw(SCREEN);
    sleep_page(slept);
}
void EXPORT(live_whole)(void) { panel_whole(); }
int EXPORT(live_changed)(int32_t (*boxes)[4]) { return panel_changed(boxes); }
const uint32_t *EXPORT(live_pixels)(void) { return panel_pixels(); }
int32_t (*EXPORT(live_boxes)(void))[4] { static int32_t boxes[8][4]; return boxes; }
