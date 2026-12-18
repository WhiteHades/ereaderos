/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ereaderos-home: the native interface in one process. Home, Library, Files,
 * Apps and Settings, the Quick controls card, dialogs and the sleep screen.
 * Apps are freedesktop desktop entries: a book opens in the default app for
 * its MIME type, or in any other app that declares the type. */
#include "ereaderos.h"
#include "ereaderos-books.h"
#include "ereaderos-ui.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LIBRARY "/mnt/us/documents"
#define KO_HOME "/mnt/us/koreader"
#define USER_APPS "/mnt/us/apps"
#define MIMEAPPS "/mnt/us/.config/mimeapps.list"

/* One grid for the 1072x1448, 300 ppi panel: 48 px margins, space in 8 px
 * steps, 120 px rows (1 cm, above the 44 pt minimum target), type stepping by
 * about 1.2. Every cover is one 3:4 size in the same four columns on Home and
 * in the Library; the book being read is the one larger cover. Grays are the
 * panel's 16 levels (multiples of 0x11), so nothing dithers. */
constexpr int M = 48, BAR = 96, HEAD = 24, TYPED = 120, CHIPS = 80, CRUMBS = 80, FOOT = 112, TABS = 5, EDGE = 64,
    SIDE = 112, TAB = (UI_W - 2 * SIDE) / TABS, LABEL_H = 64, ROW = 120,
    COVER_W = 180, COVER_H = 240, COLUMN = (UI_W - 2 * M - COVER_W) / 3, CAPTION_H = 56, SHELF_H = COVER_H + CAPTION_H,
    RADIUS = 16, CARD_RADIUS = 24, HERO_W = 360, HERO_H = 480, KEYCAP = 112, KEYS_Y = UI_H - 5 * KEYCAP, LIST_Y = BAR + HEAD + CHIPS;
static constexpr struct ui_box SCREEN = { 0, 0, UI_W, UI_H }, STATUS = { 0, 0, UI_W, BAR },
    BELOW = { 0, BAR, UI_W, UI_H - BAR },
    /* The library's one row: which books, their order, and covers or a list. */
    FILTER = { 0, BAR + HEAD, UI_W / 2, CHIPS }, SORT = { UI_W / 2, BAR + HEAD, UI_W / 2 - M - 120, CHIPS },
    VIEW = { UI_W - M - 84, BAR + HEAD, 108, CHIPS },
    FIELD = { M, BAR + HEAD, UI_W - 2 * M, TYPED - 32 }, /* every text field, at the top: the keyboard has the bottom */
    TRAIL = { 0, BAR + HEAD, UI_W, CRUMBS },
    SHEET = { 0, BAR, UI_W, 392 }, OPEN_SHEET = { 0, 0, UI_W, BAR + 392 }, HANDLE = { 0, BAR + 324, UI_W, 68 },
    DIMMER = { M - 16, BAR + 216, 96, 120 }, SLIDER = { M + 80, BAR + 216, UI_W - 2 * M - 160, 120 },
    BRIGHTER = { UI_W - M - 80, BAR + 216, 96, 120 }, GLIDE = { SLIDER.x, SLIDER.y, SLIDER.w, HANDLE.y - SLIDER.y }, /* the slider, above the handle */
    DIALOG = { 136, 496, 800, 400 }, CANCEL = { 136, 776, 400, 120 }, CONFIRM = { 536, 776, 400, 120 };

/* The bottom bar is the owner's choice; what stands on it moves with its height. */
enum line : uint8_t { WORDS, ICONS, STRIP, LINES };
static const char *const line_names[] = { "Words", "Icons", "Strip" };
static enum line line;
static bool dock; /* the strip's places, raised over the page */
static int NAV;
static struct ui_box NAVBAR, BACK, PREVIOUS, NEXT, DONE;
static void line_layout(enum line style)
{
    line = style;
    NAV = UI_H - (style == WORDS ? 104 : style == ICONS ? 128 : 64); /* an icon has its name under it */
    NAVBAR = (struct ui_box){ 0, NAV, UI_W, UI_H - NAV };
    BACK = (struct ui_box){ 0, NAV, 360, UI_H - NAV };
    PREVIOUS = (struct ui_box){ 296, NAV - FOOT, 120, FOOT }, NEXT = (struct ui_box){ 656, NAV - FOOT, 120, FOOT };
    DONE = (struct ui_box){ UI_W - SIDE - 200, NAV, 200, UI_H - NAV };
}

/* The interface size scales type and rows together; covers and bars keep
 * their place so the layout stays where the reader expects it. */
/* Icons come in three sizes: beside words, on their own, and in the bottom bar. */
static struct { int caption, body, title, headline, display, row, small, icon, large; } sz;

/* Book formats as freedesktop MIME types: the shell lists these files and
 * opens each in an app whose desktop entry declares the type. */
static const struct { const char ext[5]; const char *mime; } formats[] = {
    { "epub", "application/epub+zip" }, { "pdf", "application/pdf" }, { "mobi", "application/x-mobipocket-ebook" },
    { "azw", "application/vnd.amazon.ebook" },
    { "fb2", "application/x-fictionbook+xml" }, { "cbz", "application/vnd.comicbook+zip" },
    { "djvu", "image/vnd.djvu" }, { "txt", "text/plain" }, { "html", "text/html" }, { "rtf", "application/rtf" },
    { "docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document" },
};
constexpr size_t FORMATS = sizeof formats / sizeof *formats;

enum tab : uint8_t { HOME, LIBRARY_TAB, FILES, APPS, SETTINGS };
enum kind : uint8_t { FOLDER, BOOK, OTHER };
enum shelf : uint8_t { ALL, READING, NEW, FINISHED, NOTED, COLLECTION };
enum order : uint8_t { BY_RECENT, BY_TITLE, BY_AUTHOR };
enum page_id : uint8_t { TOP, SLEEP, TIME, ABOUT, ADVANCED, STATUS_PAGE, DISPLAY_PAGE, WIFI_PAGE, LOCALSEND_PAGE, JOIN_PAGE, UPDATE_PAGE, PERSONAL_PAGE, SOURCES_PAGE, DICT_PAGE, CHOICE_PAGE };
enum dialog : uint8_t { NO_DIALOG, ASK_RESTART, ASK_POWER_OFF, ASK_DELETE, ASK_FORGET, ASK_RECEIVE, ASK_KINDLE, ASK_COLLECTION, ASK_RESTORE, ASK_RESET, ASK_ERASE, ASK_DICT };
/* Pages that cover a tab: what the Library shows, a book's collections, a new one's name, its notes, and Home's blocks. */
enum panel : uint8_t { NO_PANEL, PICK_SHELF, PICK_COLLECTIONS, NAME_COLLECTION, NOTES, ARRANGE, LINE_STYLE, DISCOVER, PICK_ORDER, PICK_ZONE, SETUP, PIN_PAD };
struct item { uint32_t path, title, detail, series, marks[3]; float part; int16_t progress, rank, done_year; uint16_t notes; enum kind kind; uint8_t format, searched; bool finished; int64_t when, added; };
struct app { char id[64], name[48], comment[80], exec[192], mime[512], logo[128]; bool terminal, warm; }; /* logo: its own, made gray */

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
static enum dialog dialog;
static enum panel panel;
static bool setup_on; /* the first start is running: its pages come back to it */
static char shelf_name[128], new_name[40], panel_note[64];
/* The place a search began, where its Back returns: the place, its shelf, page, settings page and folder. */
static struct { enum tab tab; enum shelf shelf; char name[128], folder[4096]; size_t page; enum page_id settings; } search_from;
static bool notes_from_home; /* Notes opened from Home's highlight: Back returns to Home, not to a book page never opened */
static enum page_id wifi_from; /* Wi-Fi opened to check for an update: Back returns to Software update */
static size_t asked_collection, panel_page;
static size_t page;
static bool grid, sheet, searching;
static int refreshes, details = -1;
static bool stats_open;
static char folder[4096], status_text[64], query[48]; /* folder starts as zeros, so its 4 KB takes no file space: load sets it */
static bool launching;
static size_t coverless;
static bool quick_covers = true, covers_after; /* the quick pass runs first after a start and after books arrive */
static int cover_job = -1, library_watch = -1, picture_watch = -1, run_watch = -1;
static int current_watches[8], current_watched; /* the current book's folder and each one above it, up to the library */
static bool pictures_came; /* while the job ran */
/* The book list stays until a change can make it wrong: a new or removed book,
 * a cover, a return from an app, or the Files tab reusing the list. */
static bool books_stale = true;
static char launch_text[4352];
/* Wi-Fi as wpa_supplicant reports it, read again whenever one of its events arrives. */
struct network { char ssid[33]; int signal, id; bool secured, current; };
static struct network nets[8];
static size_t net_count;
static char wifi_ssid[33], wifi_note[80], join_ssid[33], password[64];
static int wpa_events = -1, forget_id = -1;
static time_t join_at; /* when a join began, so one that hears nothing says so */
static bool join_typed; /* the join is of a password just typed, not a saved one */
static int join_replaces = -1; /* the saved profile a retyped password replaces once it joins; kept until then */
static char retype[33]; /* a saved network whose password was wrong: a tap on it asks for the password again */
static bool scanned; /* a scan has answered since the page opened: none found is said, not looked for for ever */
static time_t scan_at; /* when it was asked: one that never answers ends after 15 s */
static bool join_secured, show_password;
/* ereaderos-update does the work; its lines arrive through a pipe. */
static struct {
    pid_t pid;
    int fd, percent;
    bool checking, ready;
    char line[160], found[32], size[16], note[96], file[320];
} update = { .fd = -1 };
/* LocalSend asks before it saves what another device on Wi-Fi sends. */
#define RECEIVE_ASK EREADEROS_RUN "/localsend-ask"
#define RECEIVE_ANSWER EREADEROS_RUN "/localsend-answer"
static char receive_note[160];
/* After a failed update: the slot that could not start, until the owner moves on. */
static char recovered[64];
static bool recovery_details;
static constexpr struct ui_box GO_HOME = { 236, 1000, 600, 112 }, WHY = { 336, 1136, 400, 96 };
static unsigned receive_question; /* the number of the question shown: the answer names it, so it never reaches a later one */
static void answer_receive(bool yes)
{
    char said[32];
    snprintf(said, sizeof said, "%s %u", yes ? "yes" : "no", receive_question);
    (void)ereaderos_write_file(RECEIVE_ANSWER, said);
}
static bool receive_waiting; /* LocalSend asked while another question was open: it is asked once that one is answered */
static int touch_input = -1; /* the touch panel, so a question that appears can let go of a finger already down */
static char *launch_argv[16], launch_file[4096]; /* the program and the file it opens, for a warm app to take */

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

/* What KOReader keeps about a book: its title, author and series, how far it
 * is read, and its notes. */
static void facts(size_t index, const char *path, const char *name)
{
    char sidecar[4200], title[256] = "", author[256] = "", series[128] = "";
    double number;
    struct item *it = &list.items[index];
    it->part = NAN;
    books_sidecar(path, sidecar, sizeof sidecar);
    int fd = open(sidecar, O_RDONLY | O_CLOEXEC);
    struct stat meta;
    if (fd >= 0 && !fstat(fd, &meta) && meta.st_size > 0) {
        const char *m = mmap(nullptr, (size_t)meta.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) {
            /* Only the document's own properties: the statistics table repeats the file name as a title. */
            const char *end = m + meta.st_size, *props = memmem(m, (size_t)meta.st_size, "[\"doc_props\"] = {\n", 18);
            const char *close = props ? memmem(props, (size_t)(end - props), "\n    }", 6) : nullptr;
            books_lua_string(props, close ? close : end, "[\"title\"] = \"", title, sizeof title);
            books_lua_string(props, close ? close : end, "[\"authors\"] = \"", author, sizeof author);
            books_lua_string(props, close ? close : end, "[\"series\"] = \"", series, sizeof series);
            if (books_lua_number(props, close ? close : end, "[\"series_index\"] = ", &number)) it->part = (float)number;
            if (books_lua_number(m, end, "[\"percent_finished\"] = ", &number) && number >= 0 && number <= 1)
                it->progress = (int16_t)(number * 10000 + 0.5);
            it->finished = memmem(m, (size_t)meta.st_size, "[\"status\"] = \"complete\"", 23) != nullptr;
            char day[16] = ""; /* the day it was marked finished: KOReader's and Library's marks both date it */
            if (it->finished) books_lua_string(m, end, "[\"modified\"] = \"", day, sizeof day);
            it->done_year = (int16_t)atoi(day);
            it->notes = notes_count(m, (size_t)meta.st_size);
            it->when = meta.st_mtime + (1LL << 40); /* opened books first, latest first */
            munmap((void *)m, (size_t)meta.st_size);
        }
    }
    if (fd >= 0) close(fd);
    /* KOReader's edit of a book's details stands over what the book says of itself, as in KOReader. It lives
     * beside the sidecar, which for a book never opened is where KOReader would put it: Discover writes it there. */
    char *slash = strrchr(sidecar, '/');
    if (slash && (size_t)(slash - sidecar) + 21 < sizeof sidecar) {
        snprintf(slash + 1, sizeof sidecar - (size_t)(slash + 1 - sidecar), "custom_metadata.lua");
        char custom[2048];
        ssize_t got = ereaderos_read_file(sidecar, custom, sizeof custom);
        const char *props = got > 0 ? strstr(custom, "[\"custom_props\"] = {") : nullptr, *close = props ? strstr(props, "\n    }") : nullptr;
        if (props) {
            char t[256] = "", a[256] = "";
            books_lua_string(props, close ? close : custom + got, "[\"title\"] = \"", t, sizeof t);
            books_lua_string(props, close ? close : custom + got, "[\"authors\"] = \"", a, sizeof a);
            if (*t) snprintf(title, sizeof title, "%s", t);
            if (*a) snprintf(author, sizeof author, "%s", a);
        }
    }
    if (!*title) from_name(name, title, author[0] ? (char[256]){} : author);
    else strip_tags(title);
    /* Converters fill the author field when they know none. */
    if (!strcmp(author, "N/A") || !strcmp(author, "KCC") || !strcmp(author, "Unknown")) *author = '\0';
    it->title = keep(title, strlen(title));
    it->detail = keep(author, strlen(author));
    it->series = keep(series, strlen(series));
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
    it->format = format;
    it->when = it->added = st->st_mtime;
    char cover[4128];
    snprintf(cover, sizeof cover, "%.*s.sdr/ereaderos-cover-fill.gray", (int)(extension(path) - path - 1), path);
    coverless += access(cover, F_OK) != 0;
    facts(list.count - 1, path, name);
    /* KOReader's history lists books newest first. Its place there ranks a
     * book, not a time, so a wrong clock cannot reorder it. */
    char needle[4112];
    int k = snprintf(needle, sizeof needle, "[\"file\"] = \"%s\"", path);
    const char *seen = history.size && k < (int)sizeof needle ? memmem(history.text, history.size, needle, (size_t)k) : nullptr;
    if (seen) list.items[list.count - 1].when = (1LL << 50) - (seen - history.text);
    return FTW_CONTINUE;
}

static bool opened(const struct item *it) { return it->when >= 1LL << 40; }

static int compare(const void *a, const void *b)
{
    const struct item *x = &list.items[*(const uint32_t *)a], *y = &list.items[*(const uint32_t *)b];
    if (x->kind != y->kind) return x->kind - y->kind;
    if (searching && *query && x->rank != y->rank) return y->rank - x->rank; /* the best match first */
    if (order == BY_RECENT && x->when != y->when) return (x->when < y->when) - (x->when > y->when);
    /* By author: one key for every book, author, series (none sorts first), number, title. */
    int by = order == BY_AUTHOR ? strcasecmp(at(x->detail), at(y->detail)) : 0;
    if (!by && order == BY_AUTHOR && !(by = strcasecmp(x->series ? at(x->series) : "", y->series ? at(y->series) : ""))) {
        float a_part = isnan(x->part) ? -INFINITY : x->part, b_part = isnan(y->part) ? -INFINITY : y->part;
        by = (a_part > b_part) - (a_part < b_part);
    }
    return by ? by : strcasecmp(at(x->title), at(y->title));
}

/* Search ranks as fff does (github.com/dmtrKovalenko/fff, after frizbee's
 * Smith-Waterman, both MIT): each word of the query is found in the title,
 * author or series, its letters in order but not always together, one typo
 * forgiven in four letters; a letter that starts a word or follows the last
 * one found counts more, and a gap between them costs. */
enum { HIT = 16, START = 8, RUN = 4, GAP = 1, TYPO = 12, NONE = -30000 };
/* Which letters and digits a folded text holds, one bit each, digits sharing the last six. */
static uint32_t letters_of(const char *s)
{
    uint32_t bits = 0;
    for (int c; (c = (unsigned char)*s); ++s) bits |= (unsigned)(c - 'a') < 26 ? 1U << (c - 'a') : (unsigned)(c - '0') < 10 ? 1U << (26 + (c - '0') % 6) : 0;
    return bits;
}
/* The query's words, read once a keystroke: each folded, with its letters, the typos it may
 * have, and where each byte stands in it, for counting the letters a title holds in order. */
static struct { char at[48]; int m, typos; uint32_t letters, where[256]; } words[24];
static int word_count;
static void read_query(void)
{
    word_count = 0;
    for (const char *w = query; *w && word_count < 24;) {
        while (*w == ' ') ++w;
        int m = (int)strcspn(w, " ");
        if (!m) break;
        char one[48], folded[256];
        snprintf(one, sizeof one, "%.*s", m, w);
        int n = ereaderos_fold_into(one, folded);
        typeof(*words) *k = &words[word_count];
        memcpy(k->at, folded, (size_t)n + 1), k->m = n, k->typos = n < 4 ? 0 : n / 4, k->letters = letters_of(folded);
        memset(k->where, 0, sizeof k->where);
        for (int i = 0; i < n; ++i) { /* both cases, so the count reads a title as it is */
            unsigned char c = (unsigned char)folded[i];
            k->where[c] |= i < 32 ? 1U << i : 0;
            if ((unsigned)(c - 'a') < 26) k->where[c - 32] |= i < 32 ? 1U << i : 0;
        }
        ++word_count, w += m;
    }
}

static bool word_gap(char c) { switch (c) { case ' ': case '-': case ':': case ',': case '.': case ';': case '_': case '(': case '\'': case '"': case '/': return true; default: return false; } }
/* A title of plain letters is read in place; one with accents or other scripts, from a folded copy. */
static int word_score(int k, const char *title, bool plain)
{
    const char *w = words[k].at, *t = title;
    char copy[256];
    int m = words[k].m, typos = words[k].typos, n = plain ? (int)strnlen(title, 255) : ereaderos_fold_into(title, copy), missed = 0, first = n, best = NONE;
    if (!plain) t = copy;
    for (int i = 0, j = 0; i < m && missed <= typos; ++i) { /* letters in order, first come first taken: fast, and never too many */
        int at = j;
        while (at < n && ereaderos_fold((unsigned char)t[at]) != w[i]) ++at;
        if (at < n) j = at + 1; else ++missed;
    }
    if (missed > typos && !typos) return NONE; /* with no typo allowed, letters in order is the exact test */
    if (missed > typos) { /* the quick count may take a wrong letter first: count exactly, by Hyyro's bit-parallel
                           * longest common subsequence, one step a letter of the text, in 32 bits when the word fits */
        int held;
        if (m <= 32) {
            uint32_t v = ~0U;
            for (int j = 0; j < n; ++j) { uint32_t u = v & (uint32_t)words[k].where[(unsigned char)t[j]]; v = (v + u) | (v - u); }
            held = __builtin_popcount(~v & (uint32_t)((1ULL << m) - 1));
        } else { /* a word of more than 32 letters, seldom typed: its 64 bit table, made here */
            uint64_t where[256] = {}, v = ~0ULL;
            for (int i = 0; i < m; ++i) {
                unsigned char c = (unsigned char)w[i];
                where[c] |= 1ULL << i;
                if ((unsigned)(c - 'a') < 26) where[c - 32] |= 1ULL << i;
            }
            for (int j = 0; j < n; ++j) { uint64_t u = v & where[(unsigned char)t[j]]; v = (v + u) | (v - u); }
            held = __builtin_popcountll(~v & ((1ULL << m) - 1));
        }
        if (m - held > typos) return NONE;
    }
    for (int i = 0; i <= typos && i < m; ++i) /* the alignment starts with one of the first typos + 1 letters */
        for (int at = 0; at < first; ++at) if (ereaderos_fold((unsigned char)t[at]) == w[i]) { first = at; break; }
    if (m == 1) { /* one letter: its best place is where a word starts */
        for (int j = first; j < n; ++j) if (ereaderos_fold((unsigned char)t[j]) == *w && (best = !j || word_gap(t[j - 1]) ? HIT + START : HIT) == HIT + START) break;
        return best;
    }
    /* Rows run from just before the first place: every cell before it holds what column 0 holds. */
    int16_t row[2][2][256];
    int span = n - first;
    for (int j = 0; j <= span; ++j) row[0][0][j] = NONE, row[0][1][j] = 0;
    for (int i = 1; i <= m; ++i) {
        int16_t (*was)[256] = row[(i - 1) & 1], (*now)[256] = row[i & 1];
        now[0][0] = NONE, now[1][0] = (int16_t)(was[1][0] - TYPO);
        for (int j = 1; j <= span; ++j) {
            int found = NONE, at = first + j - 1;
            if (ereaderos_fold((unsigned char)t[at]) == w[i - 1]) {
                int from = was[0][j - 1] + RUN > was[1][j - 1] ? was[0][j - 1] + RUN : was[1][j - 1];
                found = from + HIT + (!at || word_gap(t[at - 1]) ? START : 0);
            }
            int kept = now[1][j - 1] - GAP, skipped = was[1][j] - TYPO, b = found > kept ? found : kept;
            now[0][j] = (int16_t)found, now[1][j] = (int16_t)(b > skipped ? b : skipped);
        }
    }
    for (int j = 0; j <= span; ++j) if (row[m & 1][1][j] > best) best = row[m & 1][1][j];
    return best * 4 >= m * HIT * 3 ? best : NONE; /* three quarters of a clean match, or it is noise */
}

/* Every word must be found; the title counts most, then author, then series. A
 * book lacking more of a word's letters than its typos allow is passed over on
 * one test of its letters, before any text is read. */
static bool matches(struct item *it)
{
    if (!it->searched) { /* once a book: each field's letters, and whether any field is not plain */
        char f[256];
        it->searched = 1;
        for (int field = 0; field < 3; ++field) {
            const char *text = field == 0 ? at(it->title) : field == 1 ? at(it->detail) : it->series ? at(it->series) : "";
            ereaderos_fold_into(text, f), it->marks[field] = letters_of(f);
            for (const unsigned char *c = (const unsigned char *)text; *c; ++c) if (*c >= 0x80) { it->searched |= 2; break; }
        }
    }
    bool plain = !(it->searched & 2);
    uint32_t any = it->marks[0] | it->marks[1] | it->marks[2];
    for (int k = 0; k < word_count; ++k) if (__builtin_popcount(words[k].letters & ~any) > words[k].typos) return false;
    int total = 0;
    for (int k = 0; k < word_count; ++k) {
        int score[3] = { NONE, NONE, NONE }, best = NONE; /* a field lacking more letters than the typos allow is not read */
        for (int field = 0; field < 3; ++field)
            if ((field < 2 || it->series) && __builtin_popcount(words[k].letters & ~it->marks[field]) <= words[k].typos)
                score[field] = word_score(k, field == 0 ? at(it->title) : field == 1 ? at(it->detail) : at(it->series), plain);
        /* the title counts most, then the author, then the series */
        for (int field = 0; field < 3; ++field) if (score[field] != NONE && score[field] - 2 * field > best) best = score[field] - 2 * field;
        if (best == NONE) return false;
        total += best;
    }
    it->rank = (int16_t)(total < INT16_MAX ? total : INT16_MAX);
    return true;
}

/* The view: one pass to filter, then a sort of what remains. The Files tab
 * keeps every entry of its folder, by name. */
/* Collections hold collections by name: "Fantasy/Tolkien" is Tolkien inside Fantasy, and KOReader keeps both
 * as ordinary collections. The picker shows one level at a time; a shelf of a collection holds its own
 * collections' books too. */
static char coll_scope[128]; /* the collection whose collections the picker shows; "" the top */
static size_t coll_find(const char *key, size_t length)
{
    size_t c = 0;
    while (c < collections_count() && (strlen(collections_key(c)) != length || strncmp(collections_key(c), key, length))) ++c;
    return c;
}
/* The collection a collection sits in, as a length of its key; 0 at the top (or when that one is gone). */
static size_t coll_parent(const char *key)
{
    const char *slash = strrchr(key, '/');
    return slash && coll_find(key, (size_t)(slash - key)) < collections_count() ? (size_t)(slash - key) : 0;
}
static bool coll_holds(size_t c, size_t inner) /* inner is c, or inside it at any depth */
{
    size_t n = strlen(collections_key(c));
    return inner == c || (!strncmp(collections_key(inner), collections_key(c), n) && collections_key(inner)[n] == '/');
}
static bool coll_nested(size_t c)
{
    for (size_t i = 0; i < collections_count(); ++i) if (i != c && coll_holds(c, i)) return true;
    return false;
}
/* The picker's rows at this level: the scope itself first when inside one ("All in Fantasy"), then its collections. */
static size_t coll_rows(size_t out[], size_t most)
{
    size_t n = 0, scope = strlen(coll_scope);
    if (scope && n < most) out[n++] = coll_find(coll_scope, scope);
    for (size_t c = 0; c < collections_count() && n < most; ++c)
        if (coll_parent(collections_key(c)) == scope && (!scope || !strncmp(collections_key(c), coll_scope, scope))) out[n++] = c;
    return n;
}
/* How deep the picker stands (0 at the top), and the page each level above it was on, for Back. */
static size_t coll_depth(void) { size_t d = *coll_scope != 0; for (const char *c = coll_scope; *c; ++c) d += *c == '/'; return d < 8 ? d : 7; }
static size_t coll_return[8];
/* A collection's name as its level shows it: the last part. */
static const char *coll_leaf(size_t c)
{
    const char *name = collections_name(c), *slash = strrchr(name, '/');
    return slash ? slash + 1 : name;
}

static bool in_shelf_collection(size_t c, const char *book)
{
    for (size_t i = 0; i < collections_count(); ++i) if (coll_holds(c, i) && collections_has(i, book)) return true;
    return false;
}

static void refine(void)
{
    size_t c = 0;
    while (shelf == COLLECTION && c < collections_count() && strcmp(collections_key(c), shelf_name)) ++c;
    if (shelf == COLLECTION && c == collections_count()) shelf = ALL;
    list.shown = 0;
    if (searching) read_query();
    for (uint32_t i = 0; i < list.count; ++i) {
        struct item *it = &list.items[i];
        bool keep_it = tab == FILES || shelf == ALL || (shelf == READING && opened(it) && !it->finished) ||
                       (shelf == NEW && !opened(it) && !it->finished) || (shelf == FINISHED && it->finished) ||
                       (shelf == NOTED && it->notes) || (shelf == COLLECTION && in_shelf_collection(c, at(it->path)));
        if (keep_it && (!searching || !word_count || matches(it))) list.view[list.shown++] = i;
    }
    enum order saved = order;
    if (tab == FILES) order = BY_TITLE;
    qsort(list.view, list.shown, sizeof *list.view, compare);
    order = saved;
}

static void scan_books(void)
{
    list.used = list.count = coverless = 0;
    nftw(LIBRARY, visit, 16, FTW_PHYS | FTW_ACTIONRETVAL);
}

static bool folder_unread; /* the folder could not be read: not the same as empty */
static void scan_folder(void)
{
    list.used = list.count = 0;
    DIR *dir = opendir(folder);
    folder_unread = !dir;
    for (struct dirent *e; dir && (e = readdir(dir));) {
        if (*e->d_name == '.' || !strcmp(extension(e->d_name), "sdr")) continue;
        char path[4096], detail[32];
        snprintf(path, sizeof path, "%s/%s", folder, e->d_name);
        struct stat st;
        if (stat(path, &st)) continue;
        uint8_t format = format_of(e->d_name);
        struct item *it = add(S_ISDIR(st.st_mode) ? FOLDER : format < FORMATS ? BOOK : OTHER, path);
        it->format = format;
        if (S_ISDIR(st.st_mode)) *detail = '\0';
        else if (st.st_size < 1048576) snprintf(detail, sizeof detail, "%lld KB", ((long long)st.st_size + 1023) / 1024);
        else snprintf(detail, sizeof detail, "%.1f MB", (double)st.st_size / 1048576);
        if (format >= FORMATS && !S_ISDIR(st.st_mode)) snprintf(detail + strlen(detail), sizeof detail - strlen(detail), ", not a book"); /* it does not open */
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

/* An app's own logo, a PNG or JPEG its entry names, made gray once by ereaderos-gray and made again only
 * when the app's picture is newer than it. */
#define LOGOS "/mnt/us/ereaderos/logos"
enum { LOGO = 96 };
static void logo_for(struct app *a, const char *source)
{
    struct stat from, made;
    char out[sizeof a->logo];
    if (snprintf(out, sizeof out, LOGOS "/%s.gray", a->id) >= (int)sizeof out || stat(source, &from) || !S_ISREG(from.st_mode)) return;
    if (stat(out, &made) || made.st_size != LOGO * LOGO || made.st_mtime < from.st_mtime) {
        (void)mkdir(LOGOS, 0755);
        pid_t pid = fork();
        if (!pid) { execl("/usr/bin/ereaderos-gray", "ereaderos-gray", source, out, "96", (char *)nullptr); _exit(127); }
        if (pid > 0) (void)waitpid(pid, nullptr, 0);
        if (stat(out, &made) || made.st_size != LOGO * LOGO) return;
    }
    memcpy(a->logo, out, sizeof out);
}

/* The logo in its square; false when the app has none, so its mark stands in. */
static bool draw_logo(struct ui_box b, const struct app *a)
{
    struct stat st;
    int fd = *a->logo ? open(a->logo, O_RDONLY | O_NOFOLLOW | O_CLOEXEC) : -1;
    const uint8_t *logo = fd >= 0 && !fstat(fd, &st) && st.st_size == LOGO * LOGO ? mmap(nullptr, LOGO * LOGO, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (fd >= 0) close(fd);
    if (logo == MAP_FAILED) return false;
    ui_image(b, logo, LOGO, LOGO), munmap((void *)logo, LOGO * LOGO);
    return true;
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
    char line[640], icon[512] = "";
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
        else if (!strcmp(key, "Icon")) { /* a whole path, or a file beside the entry in the app's own folder */
            const char *slash = *value == '/' ? nullptr : strrchr(path, '/');
            snprintf(icon, sizeof icon, "%.*s%s", slash ? (int)(slash - path + 1) : 0, path, value);
        }
        else if (!strcmp(key, "Categories")) a.terminal = strstr(value, "TerminalEmulator") != nullptr;
        else if (!strcmp(key, "X-ereaderOS-Warm")) a.warm = !strcmp(value, "true"); /* it keeps the warm-app protocol */
        else if (!strcmp(key, "MimeType")) snprintf(a.mime, sizeof a.mime, ";%s", value);
        else if (!strcmp(key, "Type")) application = !strcmp(value, "Application");
        else if (!strcmp(key, "NoDisplay") || !strcmp(key, "Hidden")) hidden |= !strcmp(value, "true");
    }
    fclose(f);
    if (!application || hidden || !*a.name || !*a.exec || app_count >= sizeof apps / sizeof *apps) return;
    if (*icon) logo_for(&a, icon);
    apps[app_count++] = a;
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
    snprintf(launch_file, sizeof launch_file, "%s", file ? file : "");
}
/* Settings */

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

static void flip(const char *key, int fallback) { set_setting(key, !setting(key, fallback)); }

static const unsigned sleep_steps[] = { 0, 2, 5, 10, 15, 30, 60 };

static void set_sleep(unsigned minutes)
{
    char request[24], reply[64];
    set_setting("idle_minutes", (int)minutes);
    snprintf(request, sizeof request, "idle %u", minutes);
    (void)ereaderos_request(request, reply, sizeof reply);
}
/* Steps through the choices and wraps from an hour back to never: the quick control's way. */
static void next_sleep(void)
{
    unsigned minutes = (unsigned)setting("idle_minutes", 10);
    size_t i = 0, n = sizeof sleep_steps / sizeof *sleep_steps;
    while (i < n && sleep_steps[i] <= minutes) ++i;
    set_sleep(sleep_steps[i % n]);
}

static void sleep_text(char out[24])
{
    unsigned minutes = (unsigned)setting("idle_minutes", 10);
    if (minutes == 60) snprintf(out, 24, "1 hour");
    else if (minutes) snprintf(out, 24, "%u minutes", minutes);
    else snprintf(out, 24, "Never");
}

/* Cities, each with its clock as the C library reads one (a POSIX TZ rule): its offset, and its summer time
 * when it keeps one, so the clock moves on the right days with no table of dates to keep up to date. */
static const struct city { const char *name, *rule; uint8_t region; } cities[] = {
    { "Adelaide", "ACST-9:30ACDT,M10.1.0,M4.1.0/3", 4 }, { "Amsterdam", "CET-1CEST,M3.5.0,M10.5.0/3", 3 }, { "Anchorage", "AKST9AKDT,M3.2.0,M11.1.0", 1 },
    { "Athens", "EET-2EEST,M3.5.0/3,M10.5.0/4", 3 }, { "Auckland", "NZST-12NZDT,M9.5.0,M4.1.0/3", 4 }, { "Azores", "<-01>1<+00>,M3.5.0/0,M10.5.0/1", 3 },
    { "Bangkok", "<+07>-7", 2 }, { "Beijing", "CST-8", 2 }, { "Berlin", "CET-1CEST,M3.5.0,M10.5.0/3", 3 },
    { "Bogotá", "<-05>5", 1 }, { "Brisbane", "AEST-10", 4 }, { "Brussels", "CET-1CEST,M3.5.0,M10.5.0/3", 3 },
    { "Bucharest", "EET-2EEST,M3.5.0/3,M10.5.0/4", 3 }, { "Buenos Aires", "<-03>3", 1 }, { "Cairo", "EET-2EEST,M4.5.5/0,M10.5.4/24", 0 },
    { "Caracas", "<-04>4", 1 }, { "Chatham Islands", "<+1245>-12:45<+1345>,M9.5.0/2:45,M4.1.0/3:45", 4 }, { "Chicago", "CST6CDT,M3.2.0,M11.1.0", 1 },
    { "Copenhagen", "CET-1CEST,M3.5.0,M10.5.0/3", 3 }, { "Darwin", "ACST-9:30", 4 }, { "Delhi", "IST-5:30", 2 },
    { "Denver", "MST7MDT,M3.2.0,M11.1.0", 1 }, { "Dhaka", "<+06>-6", 2 }, { "Dubai", "<+04>-4", 2 },
    { "Dublin", "GMT0IST,M3.5.0/1,M10.5.0", 3 }, { "Fiji", "<+12>-12", 4 }, { "Halifax", "AST4ADT,M3.2.0,M11.1.0", 1 },
    { "Helsinki", "EET-2EEST,M3.5.0/3,M10.5.0/4", 3 }, { "Ho Chi Minh City", "<+07>-7", 2 }, { "Hong Kong", "HKT-8", 2 },
    { "Honolulu", "HST10", 4 }, { "Istanbul", "<+03>-3", 3 }, { "Jakarta", "WIB-7", 2 },
    { "Johannesburg", "SAST-2", 0 }, { "Kabul", "<+0430>-4:30", 2 }, { "Karachi", "PKT-5", 2 },
    { "Kathmandu", "<+0545>-5:45", 2 }, { "Kiritimati", "<+14>-14", 4 }, { "Kolkata", "IST-5:30", 2 },
    { "Kuala Lumpur", "<+08>-8", 2 }, { "Kyiv", "EET-2EEST,M3.5.0/3,M10.5.0/4", 3 }, { "Lagos", "WAT-1", 0 },
    { "Lima", "<-05>5", 1 }, { "Lisbon", "WET0WEST,M3.5.0/1,M10.5.0", 3 }, { "London", "GMT0BST,M3.5.0/1,M10.5.0", 3 },
    { "Los Angeles", "PST8PDT,M3.2.0,M11.1.0", 1 }, { "Madrid", "CET-1CEST,M3.5.0,M10.5.0/3", 3 }, { "Manila", "PST-8", 2 },
    { "Melbourne", "AEST-10AEDT,M10.1.0,M4.1.0/3", 4 }, { "Mexico City", "CST6", 1 }, { "Moscow", "MSK-3", 3 },
    { "Mumbai", "IST-5:30", 2 }, { "Nairobi", "EAT-3", 0 }, { "New York", "EST5EDT,M3.2.0,M11.1.0", 1 },
    { "Nouméa", "<+11>-11", 4 }, { "Nuuk", "<-02>2<-01>,M3.5.0/-1,M10.5.0/0", 1 }, { "Oslo", "CET-1CEST,M3.5.0,M10.5.0/3", 3 },
    { "Pago Pago", "SST11", 4 }, { "Paris", "CET-1CEST,M3.5.0,M10.5.0/3", 3 }, { "Perth", "AWST-8", 4 },
    { "Phoenix", "MST7", 1 }, { "Prague", "CET-1CEST,M3.5.0,M10.5.0/3", 3 }, { "Reykjavík", "GMT0", 3 },
    { "Riyadh", "<+03>-3", 2 }, { "Rome", "CET-1CEST,M3.5.0,M10.5.0/3", 3 }, { "Santiago", "<-04>4<-03>,M9.1.6/24,M4.1.6/24", 1 },
    { "São Paulo", "<-03>3", 1 }, { "Seoul", "KST-9", 2 }, { "Shanghai", "CST-8", 2 },
    { "Singapore", "<+08>-8", 2 }, { "St. John's", "NST3:30NDT,M3.2.0,M11.1.0", 1 }, { "Stockholm", "CET-1CEST,M3.5.0,M10.5.0/3", 3 },
    { "Sydney", "AEST-10AEDT,M10.1.0,M4.1.0/3", 4 }, { "Taipei", "CST-8", 2 }, { "Tashkent", "<+05>-5", 2 },
    { "Tehran", "<+0330>-3:30", 2 }, { "Tokyo", "JST-9", 2 }, { "Tonga", "<+13>-13", 4 },
    { "Toronto", "EST5EDT,M3.2.0,M11.1.0", 1 }, { "UTC", "UTC0", 5 }, { "Vancouver", "PST8PDT,M3.2.0,M11.1.0", 1 },
    { "Vienna", "CET-1CEST,M3.5.0,M10.5.0/3", 3 }, { "Warsaw", "CET-1CEST,M3.5.0,M10.5.0/3", 3 }, { "Yangon", "<+0630>-6:30", 2 },
    { "Zurich", "CET-1CEST,M3.5.0,M10.5.0/3", 3 },
};
enum { CITIES = sizeof cities / sizeof *cities };
static const char *const regions[] = { "Africa", "Americas", "Asia", "Europe", "Pacific", "UTC" };
enum { REGIONS = sizeof regions / sizeof *regions };
static int city_now(void) /* the city the clock follows, or -1 for a bare offset */
{
    char name[48];
    if (ereaderos_config_get("zone", name, sizeof name)) return -1;
    for (int i = 0; i < CITIES; ++i) if (!strcmp(cities[i].name, name)) return i;
    return -1;
}
/* A city's clock ahead of UTC now, as "UTC+5:30", worked out by its own rule. */
static void city_offset(int i, char out[16])
{
    char was[64];
    snprintf(was, sizeof was, "%s", getenv("TZ") ? getenv("TZ") : "UTC0");
    setenv("TZ", cities[i].rule, 1), tzset();
    struct tm tm;
    time_t now = time(nullptr);
    long off = localtime_r(&now, &tm) ? tm.tm_gmtoff / 60 : 0;
    setenv("TZ", was, 1), tzset();
    if (!off) { /* a C library that reads no rules (the site's): the rule's own standard offset, west counted positive */
        const char *r = cities[i].rule;
        r = *r == '<' ? strchr(r, '>') + 1 : r + strspn(r, "ABCDEFGHIJKLMNOPQRSTUVWXYZ");
        int sign = *r == '-' ? -1 : 1, h = atoi(r + (*r == '-' || *r == '+')), m = strchr(r, ':') && strchr(r, ':') < r + 5 ? atoi(strchr(r, ':') + 1) : 0;
        off = -sign * (h * 60 + m);
    }
    if (off % 60) snprintf(out, 16, "UTC%c%ld:%02ld", off < 0 ? '-' : '+', labs(off) / 60, labs(off) % 60);
    else if (off) snprintf(out, 16, "UTC%+ld", off / 60);
    else snprintf(out, 16, "UTC");
}

/* Minutes ahead of UTC, as clocks anywhere are; earlier versions kept whole hours, of any size. */
static int zone_minutes(void)
{
    int hours = setting("utc_offset", 0), offset = setting("utc_minutes", (hours < -12 ? -12 : hours > 14 ? 14 : hours) * 60);
    return offset < -720 ? -720 : offset > 840 ? 840 : offset;
}
static bool night_shown;

/* What the owner moves by holding and dragging. Each thing is a letter; an order
 * is its letters, first to last, and a capital one is put away. The shell's own
 * order holds until one is saved, and a new version's things join at the end. */
static struct layout { const char *key, *own; char now[12]; } layouts[] = {
    { "home", "crwqnfkA", "" }, { "tabs", "lfhas", "" }, { "controls", "wntzs", "" },
};
enum { BLOCKS, TAB_ORDER, CONTROLS };

static void layouts_read(void)
{
    for (size_t i = 0; i < sizeof layouts / sizeof *layouts; ++i) {
        struct layout *o = &layouts[i];
        char saved[32] = "";
        size_t n = 0;
        if (ereaderos_config_get(o->key, saved, sizeof saved)) *saved = '\0';
        for (int own = 0; own < 2; ++own)
            for (const char *c = own ? o->own : saved; *c; ++c)
                if (isalpha((unsigned char)*c) && (strchr(o->own, tolower(*c)) || strchr(o->own, toupper(*c))) &&
                    !memchr(o->now, tolower(*c), n) && !memchr(o->now, toupper(*c), n)) o->now[n++] = i == BLOCKS ? *c : (char)tolower(*c);
        o->now[n] = '\0';
    }
}

/* Takes the thing at `from` to before the one at `to`. */
static void layout_move(struct layout *o, size_t from, size_t to)
{
    char c = o->now[from];
    memmove(o->now + from, o->now + from + 1, strlen(o->now + from));
    if (to > from) --to;
    memmove(o->now + to + 1, o->now + to, strlen(o->now + to) + 1);
    o->now[to] = c;
    (void)ereaderos_config_set(o->key, o->now);
}

/* Interface size, night mode and the time zone, read from the shared config. */
static void apply_settings(void)
{
    static const int scale[] = { 140, 160, 120 }, icons[] = { 130, 145, 115 };
    unsigned i = (unsigned)setting("interface_size", 0) % 3;
    sz = (typeof(sz)){ 26 * scale[i] / 100, 32 * scale[i] / 100, 38 * scale[i] / 100, 46 * scale[i] / 100,
                       56 * scale[i] / 100, ROW * scale[i] / 100, 36 * icons[i] / 100, 46 * icons[i] / 100, 62 * icons[i] / 100 };
    ui_contrast(setting("contrast", 0));
    layouts_read();
    line_layout((enum line)((unsigned)setting("line", WORDS) % LINES));
    int offset = zone_minutes(), city = city_now();
    char tz[24];
    if (offset) snprintf(tz, sizeof tz, "<%+03d%02d>%s%d:%02d", offset / 60, abs(offset % 60), offset > 0 ? "-" : "", abs(offset) / 60, abs(offset) % 60);
    else snprintf(tz, sizeof tz, "UTC0");
    setenv("TZ", city >= 0 ? cities[city].rule : tz, 1); /* a city's own rule, summer time and all; else the offset kept before */
    tzset();
    ui_night(night_shown = ereaderos_dark());
}

static void zone_text(char out[48])
{
    int city = city_now();
    if (city >= 0) { snprintf(out, 48, "%s", cities[city].name); return; }
    int offset = zone_minutes();
    if (offset % 60) snprintf(out, 48, "UTC%c%d:%02d", offset < 0 ? '-' : '+', abs(offset) / 60, abs(offset) % 60);
    else if (offset) snprintf(out, 48, "UTC%+d", offset / 60);
    else snprintf(out, 48, "UTC");
}


/* Wi-Fi */

static bool wifi_on(void) { return setting("wifi", 0); }

/* wpa_supplicant writes an SSID with \\, \" and \xNN escapes; this undoes them. */
static void unescape(const char *in, char out[33])
{
    size_t n = 0;
    for (; *in && n < 32; ++in) {
        if (*in != '\\' || !in[1]) { out[n++] = *in; continue; }
        if (*++in == 'x' && in[1] && in[2]) { out[n++] = (char)strtol((char[3]){ in[1], in[2], 0 }, nullptr, 16); in += 2; }
        else out[n++] = *in == 'n' ? '\n' : *in;
    }
    out[n] = '\0';
}

/* Splits a tab-separated line of a wpa_supplicant reply into at most `max` fields. */
static int fields(char *line, char *f[], int max)
{
    int k = 0;
    f[k++] = line;
    for (char *p = line; *p && k < max; ++p) if (*p == '\t') *p = '\0', f[k++] = p + 1;
    return k;
}

/* Asks for the networks in reach; until they answer, the page says it is looking. */
static void wifi_scan(void)
{
    char reply[64] = "";
    scanned = false, scan_at = time(nullptr);
    /* Refused (busy scanning already is not a refusal) or unreachable: the scan is over, with Look again. */
    if (ereaderos_wpa("SCAN", reply, sizeof reply) <= 0 || (strncmp(reply, "OK", 2) && !strstr(reply, "BUSY"))) scanned = true;
}

static void wifi_refresh(void)
{
    char reply[4096], saved[2048] = "";
    net_count = 0;
    *wifi_ssid = '\0';
    if (!wifi_on() || ereaderos_wpa("STATUS", reply, sizeof reply) <= 0) return;
    const char *state = strstr(reply, "wpa_state="), *ssid = strstr(reply, "\nssid=");
    if (state && !strncmp(state + 10, "COMPLETED", 9) && ssid) {
        char raw[140];
        snprintf(raw, sizeof raw, "%.*s", (int)strcspn(ssid + 6, "\n"), ssid + 6);
        unescape(raw, wifi_ssid);
    }
    (void)ereaderos_wpa("LIST_NETWORKS", saved, sizeof saved);
    if (ereaderos_wpa("SCAN_RESULTS", reply, sizeof reply) <= 0) return;
    for (char *line = strchr(reply, '\n'), *next; line && *++line; line = next) {
        if ((next = strchr(line, '\n'))) *next = '\0';
        char *f[5];
        if (fields(line, f, 5) < 5 || !*f[4]) continue;
        struct network w = { .signal = atoi(f[2]), .id = -1, .secured = strstr(f[3], "WPA") || strstr(f[3], "SAE") || strstr(f[3], "WEP") };
        unescape(f[4], w.ssid);
        w.current = !strcmp(w.ssid, wifi_ssid);
        size_t at = net_count;
        for (size_t i = 0; i < net_count && at == net_count; ++i) if (!strcmp(nets[i].ssid, w.ssid)) at = i;
        if (at < net_count) { if (w.signal > nets[at].signal) nets[at].signal = w.signal; continue; }
        if (net_count < sizeof nets / sizeof *nets) nets[net_count++] = w;
        else for (size_t i = 0; i < net_count; ++i) if (nets[i].signal < w.signal && !nets[i].current) { nets[i] = w; break; }
        if (!next) break;
    }
    /* Saved networks know their id; the connected one leads, then the strongest. */
    for (char *line = strchr(saved, '\n'), *next; line && *++line; line = next) {
        if ((next = strchr(line, '\n'))) *next = '\0';
        char *f[4], ssid_text[33]; /* id, ssid, bssid, flags: the ssid alone, never what follows it */
        if (fields(line, f, 4) < 2) continue;
        unescape(f[1], ssid_text);
        for (size_t i = 0; i < net_count; ++i) if (!strcmp(nets[i].ssid, ssid_text)) nets[i].id = atoi(f[0]);
        if (!next) break;
    }
    for (size_t i = 1; i < net_count; ++i)
        for (size_t j = i; j > 0 && (nets[j].current > nets[j - 1].current ||
                                     (nets[j].current == nets[j - 1].current && nets[j].signal > nets[j - 1].signal)); --j) {
            struct network t = nets[j]; nets[j] = nets[j - 1]; nets[j - 1] = t;
        }
}

/* Listens to wpa_supplicant's events while Wi-Fi is on, then asks it to scan. */
static void wifi_listen(void)
{
    if (wpa_events >= 0 || !wifi_on()) return;
    char reply[8];
    int fd = ereaderos_wpa_open();
    struct timeval limit = { 1, 0 };
    if (fd >= 0) (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    if (fd >= 0 && send(fd, "ATTACH", 6, 0) == 6 && recv(fd, reply, sizeof reply, 0) >= 2) {
        wpa_events = fd;
        wifi_scan();
        wifi_refresh();
        return;
    }
    if (fd >= 0) close(fd);
}

static void wifi_forget_events(void) { if (wpa_events >= 0) close(wpa_events), wpa_events = -1; }

static void wifi_set(const char *ssid_text, const char *key, const char *value)
{
    char command[200], reply[16];
    snprintf(command, sizeof command, "SET_NETWORK %s %s %s", ssid_text, key, value);
    (void)ereaderos_wpa(command, reply, sizeof reply);
}

/* Adds a network and joins it. Each network sees this Kindle under its own
 * stable private address, made from the device id and the network's name. */
static void wifi_join(const char *ssid, const char *pass, bool secured)
{
    char reply[16], id[8], hex[70], value[80];
    /* A new password goes into a profile of its own; one saved before stays as it was until the new one joins,
     * so a wrong retype loses nothing. */
    join_replaces = -1;
    for (size_t i = 0; i < net_count; ++i) if (nets[i].id >= 0 && !strcmp(nets[i].ssid, ssid)) join_replaces = nets[i].id;
    if (ereaderos_wpa("ADD_NETWORK", reply, sizeof reply) <= 0) return;
    snprintf(id, sizeof id, "%d", atoi(reply));
    uint64_t h = ereaderos_device_id();
    size_t n = 0;
    for (const char *c = ssid; *c && n < 64; ++c, n += 2) {
        sprintf(hex + n, "%02x", (uint8_t)*c);
        h = (h ^ (uint8_t)*c) * 0x100000001b3ULL;
    }
    hex[n] = '\0';
    wifi_set(id, "ssid", hex);
    if (secured) {
        wifi_set(id, "key_mgmt", "WPA-PSK WPA-PSK-SHA256 SAE");
        wifi_set(id, "ieee80211w", "1");
        snprintf(value, sizeof value, "\"%s\"", pass);
        wifi_set(id, "psk", value);
        wifi_set(id, "sae_password", value);
    } else wifi_set(id, "key_mgmt", "NONE");
    wifi_set(id, "mac_addr", "3");
    snprintf(value, sizeof value, "%02x:%02x:%02x:%02x:%02x:%02x", (unsigned)((h >> 40 & 0xfc) | 0x02), (unsigned)(h >> 32 & 0xff),
             (unsigned)(h >> 24 & 0xff), (unsigned)(h >> 16 & 0xff), (unsigned)(h >> 8 & 0xff), (unsigned)(h & 0xff));
    wifi_set(id, "mac_value", value);
    snprintf(value, sizeof value, "SELECT_NETWORK %s", id);
    (void)ereaderos_wpa(value, reply, sizeof reply);
    (void)ereaderos_wpa("SAVE_CONFIG", reply, sizeof reply);
    snprintf(wifi_note, sizeof wifi_note, "Joining %s…", ssid);
    join_at = time(nullptr), join_typed = true;
}

static void light_text(int level, char out[8])
{
    if (level > 0) snprintf(out, 8, "%d%%", level * 100 / EREADEROS_LIGHT_MAX);
    else snprintf(out, 8, "Off");
}

static void progress_text(const struct item *it, char out[16])
{
    if (it->finished) snprintf(out, 16, "Finished");
    else if (it->progress < 0) snprintf(out, 16, "New");
    else snprintf(out, 16, "%d%% read", it->progress / 100);
}

/* Reading time belongs to the system, not to one reader: any app opened with a
 * book is timed on the clock that stops in sleep, and each session of 20 s or
 * more adds one line, "start seconds<TAB>book", to the reading log. */
#define READING_LOG "/mnt/us/ereaderos/reading.log"
static struct { char path[4096]; time_t started; struct timespec t0; } session_book;

static void record_session(void)
{
    if (!*session_book.path) return;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long seconds = (long)(now.tv_sec - session_book.t0.tv_sec);
    if (seconds >= 20) {
        char line[4200];
        int n = snprintf(line, sizeof line, "%lld %ld\t%s\n", (long long)session_book.started, seconds, session_book.path);
        int fd = open(READING_LOG, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd >= 0) { (void)!write(fd, line, (size_t)n); close(fd); }
    }
    *session_book.path = '\0';
}

/* Totals for Home and the Reading page, read again only after a session. */
static struct {
    long today, week, month, all, days[7];
    int streak, books_month, finished_year;
    struct { uint32_t path; long seconds; } top[3];
} stats;
static bool stats_stale = true;

static long day_of(time_t t) { struct tm tm; localtime_r(&t, &tm); return (long)(t + tm.tm_gmtoff) / 86400; }

/* Read again after an app ran, and when the local day changes. */
static long stats_day;
static void stats_read(void)
{
    if (!stats_stale && day_of(time(nullptr)) == stats_day) return;
    stats_stale = false;
    stats_day = day_of(time(nullptr));
    memset(&stats, 0, sizeof stats);
    int fd = open(READING_LOG, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || !st.st_size) { if (fd >= 0) close(fd); return; }
    const char *m = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return;
    time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&now, &tm);
    long today = day_of(now), week_start = today - (tm.tm_wday + 6) % 7, month_start = today - tm.tm_mday + 1;
    bool read_on[400] = {};
    struct { const char *path; size_t n; long seconds; } books[64];
    size_t book_count = 0;
    for (const char *p = m, *end = m + st.st_size; p < end;) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        if (!eol) break;
        char *tab;
        long long started = strtoll(p, &tab, 10);
        long seconds = strtol(tab, &tab, 10);
        const char *path = tab + 1;
        size_t n = (size_t)(eol - path);
        long day = day_of((time_t)started);
        stats.all += seconds;
        if (day == today) stats.today += seconds;
        if (day >= week_start) stats.week += seconds;
        if (day >= month_start) stats.month += seconds;
        if (day > today - 7 && day <= today) stats.days[6 - (today - day)] += seconds;
        if (day > today - 400 && day <= today) read_on[today - day] = true;
        size_t b = 0;
        while (b < book_count && (books[b].n != n || memcmp(books[b].path, path, n))) ++b;
        if (b == book_count && book_count < 64) books[book_count++] = (typeof(*books)){ path, n, 0 };
        if (b < book_count) {
            if (day >= month_start && !books[b].seconds) ++stats.books_month;
            books[b].seconds += day >= month_start ? seconds : 0;
        }
        p = eol + 1;
    }
    for (int d = read_on[0] ? 0 : 1; d < 400 && read_on[d]; ++d) ++stats.streak;
    struct tm year;
    time_t now_t = time(nullptr);
    localtime_r(&now_t, &year);
    for (size_t i = 0; i < list.count; ++i) stats.finished_year += list.items[i].kind == BOOK && list.items[i].done_year == year.tm_year + 1900;
    for (size_t b = 0; b < book_count; ++b)
        for (int k = 0; k < 3; ++k)
            if (books[b].seconds > stats.top[k].seconds) {
                memmove(&stats.top[k + 1], &stats.top[k], (size_t)(2 - k) * sizeof *stats.top);
                stats.top[k].seconds = books[b].seconds;
                stats.top[k].path = keep(books[b].path, books[b].n);
                break;
            }
    munmap((void *)m, (size_t)st.st_size);
}

static void duration_text(long seconds, char out[24])
{
    if (seconds > 0 && seconds < 60) snprintf(out, 24, "Under 1 min");
    else if (seconds < 3600) snprintf(out, 24, "%ld min", seconds / 60);
    else snprintf(out, 24, "%ld h %ld min", seconds / 3600, seconds / 60 % 60);
}

/* Seconds spent in one book, from the same log. */
static long read_time(const char *path)
{
    long total = 0;
    struct stat st;
    int fd = open(READING_LOG, O_RDONLY | O_CLOEXEC);
    const char *m = fd >= 0 && !fstat(fd, &st) && st.st_size ? mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (fd >= 0) close(fd);
    if (m == MAP_FAILED) return 0;
    char needle[4100];
    int k = snprintf(needle, sizeof needle, "\t%s\n", path);
    for (const char *p = m, *end = m + st.st_size; k < (int)sizeof needle && (p = memmem(p, (size_t)(end - p), needle, (size_t)k)); p += k) {
        const char *line = p;
        while (line > m && line[-1] != '\n') --line;
        line = memchr(line, ' ', (size_t)(p - line));
        if (line) total += strtol(line, nullptr, 10);
    }
    munmap((void *)m, (size_t)st.st_size);
    return total;
}

/* Geometry */

static int list_top(void)
{
    return tab == LIBRARY_TAB ? (searching ? FIELD.y + FIELD.h + HEAD : LIST_Y) : tab == FILES ? BAR + HEAD + CRUMBS : BAR + HEAD;
}
static int list_bottom(void) { return searching ? KEYS_Y - NAVBAR.h : NAV - FOOT; }
static int row_h(void) { return tab == LIBRARY_TAB ? sz.row * 4 / 3 : sz.row; }
static struct ui_box row(int i) { return (struct ui_box){ 0, list_top() + i * row_h(), UI_W, row_h() }; }
/* The book page's actions sit directly under its cover. */
static int actions;
static struct ui_box action(int i)
{
    int top = BAR + HEAD + HERO_H + 48, h = actions ? (NAV - 16 - top) / actions : ROW;
    return (struct ui_box){ 0, top + i * (h < ROW ? h : ROW), UI_W, h < ROW ? h : ROW };
}
static size_t per_page(void)
{
    if (tab == LIBRARY_TAB && grid && !searching) return 4 * (size_t)((list_bottom() - LIST_Y - 32 + 56) / (SHELF_H + 56));
    return (size_t)((list_bottom() - list_top()) / row_h());
}
static size_t pages(void) { return list.shown ? (list.shown + per_page() - 1) / per_page() : 1; }
/* The rows above the keys: one gives way to a line saying how many more match, when it needs the room. */
static size_t search_rows(void)
{
    size_t fit = per_page();
    return list.shown > fit && fit && list_bottom() - list_top() - (int)fit * row_h() < 64 ? fit - 1 : fit;
}
static struct ui_box shrink(struct ui_box b, int dx, int dy) { return (struct ui_box){ b.x + dx, b.y + dy, b.w - 2 * dx, b.h - 2 * dy }; }

/* A cover with its progress and title under it, in column i % 4. */
static struct ui_box cover_box(int y, size_t i) { return (struct ui_box){ M + (int)(i % 4) * COLUMN, y, COVER_W, SHELF_H }; }
static struct ui_box cell(size_t i) { return cover_box(LIST_Y + 32 + (int)(i / 4) * (SHELF_H + 56), i); }
/* Quick controls: four round toggles under the light slider. */
static const char *const tab_names[] = { "Home", "Library", "Files", "Apps", "Settings" };
static const char *const tab_icons[] = { UI_HOME, UI_BOOKS, UI_FOLDER, UI_APPS, UI_GEAR };
static enum tab tab_at(int i) { return (enum tab)(strchr("hlfas", layouts[TAB_ORDER].now[i]) - "hlfas"); }
static int tab_place(enum tab t) { int i = 0; while (tab_at(i) != t) ++i; return i; }
static struct ui_box toggle_box(int i) { return (struct ui_box){ M + i * (UI_W - 2 * M) / 5, BAR + 16, (UI_W - 2 * M) / 5, 184 }; }
static int control_at(int i) { return (int)(strchr("wntzs", layouts[CONTROLS].now[i]) - "wntzs"); }
static int control_place(int c) { int i = 0; while (control_at(i) != c) ++i; return i; }
static struct ui_box toggle_face(int i) { struct ui_box b = toggle_box(i); return (struct ui_box){ b.x + b.w / 2 - 52, b.y + 8, 104, 104 }; }

/* Drawing */

/* A book's cover, saved once as raw 240x320 gray beside its own metadata, is
 * mapped while it is drawn; without one, the title stands in. */
/* A 240 x 320 gray cover from a file, full bleed with rounded corners; without one, its title or a book. */
static void draw_gray(struct ui_box b, const char *file, const char *title)
{
    struct stat st;
    int fd = open(file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    const uint8_t *cover = fd >= 0 && !fstat(fd, &st) && st.st_size == 240 * 320
        ? mmap(nullptr, 240 * 320, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (fd >= 0) close(fd);
    if (cover != MAP_FAILED) ui_picture(b, cover, 240, 320), munmap((void *)cover, 240 * 320);
    else ui_fill(b, 0xee);
    /* A full-bleed cover with rounded corners, as a book is. */
    int round = b.w < 80 ? 5 : 8;
    ui_frame(b, b.w < 80 ? 1 : 2, round, 0xaa);
    ui_corners(b, round, 255);
    if (cover != MAP_FAILED) return;
    if (b.w < 160) ui_text(b, UI_BOOK, b.w / 3, UI_ICON, UI_CENTER, 0x99, 1);
    else { /* one of the five sizes, as all text is: the largest at which no word breaks */
        int size = b.w >= 300 ? sz.title : sz.body;
        if (!ui_words_fit(title, b.w * 8 / 10, size, UI_BOLD)) size = size == sz.title ? sz.body : sz.caption;
        if (size == sz.body && !ui_words_fit(title, b.w * 8 / 10, size, UI_BOLD)) size = sz.caption;
        ui_text((struct ui_box){ b.x + b.w / 10, b.y + b.h / 8, b.w * 8 / 10, b.h * 3 / 4 }, title, size, UI_BOLD, UI_CENTER, 0x33, 5);
    }
}
static void draw_cover(struct ui_box b, const char *path, const char *title)
{
    char file[4128];
    snprintf(file, sizeof file, "%.*s.sdr/ereaderos-cover-fill.gray", (int)(extension(path) - path - 1), path);
    draw_gray(b, file, title);
}

/* Only a started book has a bar; a new one stays clean. */
static void draw_progress(struct ui_box b, const struct item *it)
{
    int done = it->finished ? 10000 : it->progress;
    if (done <= 0) return;
    ui_round(b, b.h / 2, 0xcc);
    ui_round((struct ui_box){ b.x, b.y, b.w * done / 10000 > b.h ? b.w * done / 10000 : b.h, b.h }, b.h / 2, 0);
}

static void draw_book(struct ui_box b, const struct item *it)
{
    draw_cover((struct ui_box){ b.x, b.y, COVER_W, COVER_H }, at(it->path), at(it->title));
    draw_progress((struct ui_box){ b.x, b.y + COVER_H + 8, COVER_W, 6 }, it);
    ui_text((struct ui_box){ b.x, b.y + COVER_H + 16, COVER_W, CAPTION_H - 16 }, at(it->title), sz.caption, UI_REGULAR, UI_LEFT, 0x22, 1);
}

/* Time and day on the left, charge on the right, and before it a mark for each
 * thing that is on and worth knowing. The small arrow says the bar pulls down;
 * Quick controls have the one that closes them. Letters and marks are equally tall. */
static void draw_status(void)
{
    struct ereaderos_battery b = {};
    bool known = ereaderos_battery(&b), power = known && !b.draining; /* the bolt says the cable feeds it */
    char clock[8] = "", day[16] = "", battery[8] = "", cell[] = UI_BATTERY_0;
    time_t now = time(nullptr);
    struct tm tm;
    if (localtime_r(&now, &tm) && tm.tm_year >= 124) {
        strftime(clock, sizeof clock, setting("clock_12", 0) ? "%-I:%M" : "%H:%M", &tm);
        if (setting("show_date", 1)) strftime(day, sizeof day, "%a %-d %b", &tm);
    }
    if (known && setting("show_percent", 1)) snprintf(battery, sizeof battery, "%d%%", b.percent);
    cell[2] = (char)(cell[2] + (known ? (b.percent + 5) / 10 : 0) + 11 * power);
    /* Wi-Fi on shows its mark: black when joined, pale while it has no network yet. */
    const char *const marks[] = { wifi_on() ? UI_WIFI : nullptr, night_shown ? UI_MOON : nullptr, update.ready || *update.found ? UI_UPDATE : nullptr };
    const uint8_t inks[] = { *wifi_ssid ? 0 : 0xaa, 0, 0 };
    snprintf(status_text, sizeof status_text, "%s %s %d %d%d%d%d", clock, battery, power, !!marks[0], !!*wifi_ssid, !!marks[1], !!marks[2]);
    ui_fill(STATUS, 255);
    struct ui_box c = ui_text((struct ui_box){ M, 0, 200, BAR }, clock, sz.caption, UI_BOLD, UI_LEFT, 0, 1);
    ui_text((struct ui_box){ c.x + c.w + 20, 0, 260, BAR }, day, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    /* Every mark is as tall as a digit (714 units) and centred on the digits' middle, so the row sits between one top
     * line and one bottom line; the battery is long enough to read at that height. Their ink in the icon font's units:
     * ereaderos-icons.ttf. */
    const int tall = (int)lroundf(714.0f * (float)sz.caption / 1362.0f), lows[] = { 3, -87, -100 }, highs[] = { 642, 734, 750 };
    const int middle = ui_baseline((struct ui_box){ 0, 0, UI_W, BAR }, sz.caption) - tall / 2;
    if (!sheet) ui_mark((struct ui_box){ UI_W / 2 - 40, 0, 80, 0 }, middle, UI_DOWN, 108, 493, 385 * sz.small / 1362, UI_CENTER, 0x88);
    int x = ui_mark((struct ui_box){ UI_W - M - 160, 0, 160, 0 }, middle, cell, 73, 587, tall, UI_RIGHT, 0).x;
    x = ui_text((struct ui_box){ x - 150, 0, 140, BAR }, battery, sz.caption, UI_REGULAR, UI_RIGHT, 0, 1).x;
    for (size_t i = 0; i < sizeof marks / sizeof *marks; ++i)
        if (marks[i]) x = ui_mark((struct ui_box){ x - 180, 0, 160, 0 }, middle, marks[i], lows[i], highs[i], tall, UI_RIGHT, inks[i]).x;
}

/* The keyboard is up: the search field or a password. */
/* Discover: a shelf of the site's (popular, newest, a subject) or a search, a page of it at a time
 * (number), and one book's page (about) with what the site says of it. */
static struct {
    char query[48], state[700], shelf[24], abstract[400], ease[40], subjects[300], language[24], released[24], description[6000];
    struct { char id[200], title[200], author[200]; unsigned formats; } found[EREADEROS_FOUND];
    size_t n, page, getting, about, told; int job, shown, pid, number, format; long long words, readers; bool typing, more, picking, land_last, telling, guessed;
    uint8_t counts[1000]; /* how many books each page of the site's held, for "Page 7" across them in either view */
} discover; /* zeroed, so its 40 KB cost the program file nothing; discover_init gives the rest */
static void discover_init(void)
{
    discover.job = discover.shown = -1, discover.getting = discover.about = SIZE_MAX, discover.number = 1;
    snprintf(discover.shelf, sizeof discover.shelf, "popular");
}
static bool typing(void) { return (searching && details < 0 && !panel) /* a book page over the results has no keyboard */ || panel == NAME_COLLECTION || (panel == DISCOVER && discover.typing) || (tab == SETTINGS && settings_page == JOIN_PAGE && details < 0); }

/* The bottom bar, under the thumb, is the page's title and the way on:
 * the five places as words, the one shown in black, or inside a page the way
 * back, its name and what it can do. Nothing else of the screen is spent on either. */
static const char *page_title, *page_back, *page_action;

/* Where the way back stands: the bottom bar, or with the keyboard up, the same bar sitting on the keys. */
static struct ui_box crumb_bar(void) { return typing() ? (struct ui_box){ 0, KEYS_Y - NAVBAR.h, UI_W, NAVBAR.h } : NAVBAR; }
static void draw_crumb(void)
{
    struct ui_box in = crumb_bar();
    int px = line < STRIP && sz.body < 40 ? sz.body : sz.caption;
    ui_fill(in, 255);
    if (*page_back) ui_text((struct ui_box){ M, in.y, 56, in.h }, UI_BACK, sz.small, UI_ICON, UI_LEFT, 0, 1);
    ui_text((struct ui_box){ M + 30, in.y, 300, in.h }, page_back, px, UI_REGULAR, UI_LEFT, 0x33, 1); /* the chevron's ink starts at the margin */
    ui_text((struct ui_box){ 320, in.y, UI_W - 640, in.h }, page_title, px, UI_BOLD, UI_CENTER, 0, 1);
    if (page_action) ui_text((struct ui_box){ UI_W - SIDE - 200, in.y, 200, in.h }, page_action, px, UI_REGULAR, UI_RIGHT, 0, 1);
}

static void draw_title(const char *title, const char *parent, const char *action)
{
    page_title = title, page_back = parent, page_action = action;
    if (typing() && parent) draw_crumb();
}

/* The book being read, from any page: its cover at the end of the bottom bar, or a
 * swipe up from it. */
static struct { char path[4096]; uint8_t format; bool opened; } current; /* opened: read before, not only suggested */
/* Seven things on it: search, the five places, the book being read. */
enum { SEEK, FIRST_PLACE, THE_BOOK = FIRST_PLACE + TABS, SLOTS };
static constexpr struct ui_box DOCK = { 24, UI_H - 144, UI_W - 48, 128 };
/* The raised bar is a card like a dialog. What sits in it is inset so its corners nest in the card's:
 * radius = the card's radius minus the inset. The book's small cover rounds by 5, so it sits 19 in. */
constexpr int DOCK_MARK = 12, DOCK_BOOK = CARD_RADIUS - 5;
/* The book being read may be Home itself: Home drawn as its cover. A tap there goes Home, which
 * opens on the book, and a tap while Home is shown opens the book. Nothing stands at the end. */
static bool middle_chosen(void) { return setting("book_middle", 1); } /* the default: in Home's place */
static bool book_home(void) { return middle_chosen() && *current.path && current.opened && !page_back; } /* a book read, not one suggested */
static int slot_at(int x)
{
    int slot = x < SIDE ? SEEK : x >= UI_W - SIDE ? THE_BOOK : FIRST_PLACE + ((x - SIDE) / TAB < TABS ? (x - SIDE) / TAB : TABS - 1);
    return slot == THE_BOOK && book_home() ? -1 : slot;
}
static struct ui_box slot_box(int slot, struct ui_box in)
{
    if (slot == SEEK) return (struct ui_box){ in.x, in.y, SIDE - in.x, in.h };
    if (slot == THE_BOOK) return (struct ui_box){ UI_W - SIDE, in.y, SIDE - in.x, in.h };
    return (struct ui_box){ SIDE + (slot - FIRST_PLACE) * TAB, in.y, TAB, in.h };
}

static void draw_current(struct ui_box in)
{
    bool docked = in.x == DOCK.x && in.y == DOCK.y && in.w == DOCK.w;
    int h = docked ? in.h - 2 * DOCK_BOOK : in.h > 80 ? in.h - 32 : 52, w = h * 3 / 4, y = in.y + (in.h - h) / 2;
    if (!*current.path) return;
    if (!book_home()) { draw_cover((struct ui_box){ docked ? in.x + in.w - DOCK_BOOK - w : UI_W - M - w, y, w, h }, current.path, ""); return; }
    struct ui_box at = slot_box(FIRST_PLACE + tab_place(HOME), in);
    draw_cover((struct ui_box){ at.x + (at.w - w) / 2, y - 6, w, h }, current.path, "");
    if (tab == HOME) ui_round((struct ui_box){ at.x + (at.w - w) / 2, y + h + 4, w, 4 }, 2, 0); /* Home is shown */
}

static void draw_slots(struct ui_box in, bool words)
{
    int px = sz.body < 40 ? sz.body : sz.caption; /* five words, at any text size */
    draw_current(in);
    ui_text((struct ui_box){ M - 4, in.y + (words ? 0 : 4), 72, words ? in.h : 68 }, UI_SEARCH, sz.small, UI_ICON, UI_LEFT, 0x55, 1); /* level with the icons */
    for (int i = 0; i < TABS; ++i) {
        bool here = tab_at(i) == tab;
        if (tab_at(i) == HOME && book_home()) continue; /* Home is the book's cover */
        struct ui_box b = slot_box(FIRST_PLACE + i, in);
        if (words) { ui_text(b, tab_names[tab_at(i)], px, here ? UI_BOLD : UI_REGULAR, UI_CENTER, here ? 0 : 0x66, 1); continue; }
        ui_text((struct ui_box){ b.x, b.y + 4, b.w, 68 }, tab_icons[tab_at(i)], sz.icon, UI_ICON, UI_CENTER, here ? 0 : 0x77, 1);
        ui_text((struct ui_box){ b.x, b.y + 68, b.w, b.h - 76 }, tab_names[tab_at(i)], sz.caption, here ? UI_BOLD : UI_REGULAR, UI_CENTER, here ? 0 : 0x66, 1);
    }
}

static void draw_dock(void)
{
    /* Clear page around the floating bar, its corners concentric with the bar's: what lies under never touches its edge. */
    ui_round((struct ui_box){ DOCK.x - 16, DOCK.y - 16, DOCK.w + 32, DOCK.h + 32 }, CARD_RADIUS + 16, 255);
    ui_round(DOCK, CARD_RADIUS, 0x88);
    ui_round(shrink(DOCK, 2, 2), CARD_RADIUS - 2, 255);
    draw_slots(DOCK, true);
}

/* The place a finger is on in the raised bar: one stroke, inset as the card's corners ask. */
static void dock_mark(int slot)
{
    struct ui_box b = shrink(slot_box(slot, DOCK), 4, DOCK_MARK);
    if (slot == SEEK) b.w += b.x - DOCK.x - DOCK_MARK, b.x = DOCK.x + DOCK_MARK;
    if (slot == THE_BOOK) b.w = DOCK.x + DOCK.w - DOCK_MARK - b.x;
    ui_frame(b, 4, CARD_RADIUS - DOCK_MARK, 0);
}

static void draw_nav(void)
{
    bool tall = line < STRIP;
    ui_fill(NAVBAR, 255);
    if (page_back) draw_crumb();
    else if (tall) draw_slots(NAVBAR, line == WORDS);
    else ui_round((struct ui_box){ UI_W / 2 - 80, UI_H - 28, 160, 6 }, 3, 0x77);
    if (dock) draw_dock();
}

/* One list row. Books show their cover; folders, files and apps an outline
 * icon. A row with a detail line leads with its name in bold; a row that
 * opens another page ends in a chevron. */
static void draw_row(struct ui_box r, const char *icon, const char *book, const char *title, const char *detail,
                     const char *value, bool more)
{
    int thumb = sz.row - 32, line = sz.body * 3 / 2, small = sz.caption * 3 / 2;
    int x = M, right = r.w - M - (more ? 56 : 0);
    if (icon) { ui_text((struct ui_box){ M - 10, r.y, 64, r.h }, icon, sz.icon, UI_ICON, UI_CENTER, 0x22, 1); x += 96; }
    else if (book) { draw_cover((struct ui_box){ M, r.y + 16, thumb * 3 / 4, thumb }, book, ""); x += thumb * 3 / 4 + 32; }
    if (more) ui_text((struct ui_box){ UI_W - M - 56, r.y, 56, r.h }, UI_NEXT, sz.small, UI_ICON, UI_RIGHT, 0x77, 1);
    if (value && *value) right = ui_text((struct ui_box){ x + 200, r.y, right - x - 200, r.h }, value, sz.body, UI_REGULAR, UI_RIGHT, 0x55, 1).x - 24;
    if (detail && *detail) {
        int top = r.y + (r.h - line - small) / 2;
        ui_text((struct ui_box){ x, top, right - x, line }, title, sz.body, UI_REGULAR, UI_LEFT, 0, 1);
        ui_text((struct ui_box){ x, top + line, right - x, small }, detail, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    } else ui_text((struct ui_box){ x, r.y, right - x, r.h }, title, sz.body, UI_REGULAR, UI_LEFT, 0, 1);
}

/* A book in the Library list: its cover, title and author, then how far it is read. */
static void draw_book_row(struct ui_box r, const struct item *it)
{
    int thumb = r.h - 32, line = sz.body * 3 / 2, small = sz.caption * 3 / 2, x = M + thumb * 3 / 4 + 32, w = UI_W - M - 56 - x;
    int top = r.y + (r.h - line - 2 * small - 8) / 2;
    char done[16];
    progress_text(it, done);
    draw_cover((struct ui_box){ M, r.y + 16, thumb * 3 / 4, thumb }, at(it->path), at(it->title));
    ui_text((struct ui_box){ x, top, w, line }, at(it->title), sz.body, UI_BOLD, UI_LEFT, 0, 1);
    ui_text((struct ui_box){ x, top + line, w, small }, at(it->detail), sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    int dx = ui_text((struct ui_box){ x, top + line + small + 8, w, small }, done, sz.caption, UI_REGULAR, UI_LEFT, 0x33, 1).w;
    draw_progress((struct ui_box){ x + dx + 24, top + line + small + 8 + small / 2 - 3, w / 2, 6 }, it);
    ui_text((struct ui_box){ UI_W - M - 56, r.y, 56, r.h }, UI_NEXT, sz.small, UI_ICON, UI_RIGHT, 0x77, 1);
}

static void draw_pages(size_t now, size_t all)
{
    if (all < 2) return;
    char where[32];
    snprintf(where, sizeof where, "Page %zu of %zu", now + 1, all);
    ui_text(PREVIOUS, UI_BACK, sz.small, UI_ICON, UI_CENTER, now ? 0 : 0xcc, 1);
    ui_text((struct ui_box){ PREVIOUS.x + PREVIOUS.w, NAV - FOOT, NEXT.x - PREVIOUS.x - PREVIOUS.w, FOOT }, where, sz.caption, UI_REGULAR, UI_CENTER, 0x33, 1);
    ui_text(NEXT, UI_NEXT, sz.small, UI_ICON, UI_CENTER, now + 1 < all ? 0 : 0xcc, 1);
}

static void draw_pager(void) { if (!searching) draw_pages(page, pages()); }

/* One keyboard for every text field: digits, letters with a one-shot shift, two symbols
 * layers that hold every printable ASCII character between them (a Wi-Fi password may use
 * any), space, delete and the field's own action. */
static const char *const key_layers[4][4] = {
    { "1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm" },
    { "1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM" },
    { "1234567890", "-/:;()$&@\"", "._,?!'+=#", "%*<>[]~" },
    { "1234567890", "[]{}#%^*+=", "_\\|~<>`$&", ".,?!'@\"" },
};
static uint8_t key_layer;

static struct ui_box key_box(int r, int i)
{
    int n = (int)strlen(key_layers[key_layer][r]), w = UI_W / 10;
    return (struct ui_box){ (UI_W - n * w) / 2 + i * w, KEYS_Y + r * KEYCAP, w, KEYCAP };
}
static constexpr struct ui_box SHIFT = { 0, KEYS_Y + 3 * KEYCAP, 160, KEYCAP }, ERASE = { UI_W - 160, KEYS_Y + 3 * KEYCAP, 160, KEYCAP },
    MODE = { 0, KEYS_Y + 4 * KEYCAP, 216, KEYCAP }, SPACE = { 216, KEYS_Y + 4 * KEYCAP, UI_W - 432, KEYCAP },
    ENTER = { UI_W - 216, KEYS_Y + 4 * KEYCAP, 216, KEYCAP };
static struct ui_box key_face(struct ui_box k) { return (struct ui_box){ k.x + 6, k.y + 8, k.w - 12, k.h - 16 }; }

static struct ui_box key_down; /* the key under a finger now: drawn the other way round until it lifts */
static void draw_key(struct ui_box k, const char *label, enum ui_font font, bool dark)
{
    if (key_down.w && k.x == key_down.x && k.y == key_down.y) dark = !dark;
    ui_round(key_face(k), 12, dark ? 0x33 : 255);
    ui_text(k, label, font == UI_ICON ? sz.icon : sz.body, font, UI_CENTER, dark ? 255 : 0, 1);
}

static const char *keys_enter = "Done"; /* the action key's word on this page */
static int typed_bottom = KEYS_Y; /* the foot of the field being typed into: above it, words change fast */
static void draw_keys(const char *enter)
{
    keys_enter = enter;
    ui_fill((struct ui_box){ 0, KEYS_Y, UI_W, UI_H - KEYS_Y }, 0xdd);
    for (int r = 0; r < 4; ++r)
        for (int i = 0; key_layers[key_layer][r][i]; ++i)
            draw_key(key_box(r, i), (char[2]){ key_layers[key_layer][r][i], 0 }, UI_REGULAR, false);
    if (key_layer < 2) draw_key(SHIFT, UI_SHIFT, UI_ICON, key_layer == 1);
    else draw_key(SHIFT, key_layer == 2 ? "#+=" : "123", UI_REGULAR, false);
    draw_key(ERASE, UI_ERASE, UI_ICON, false);
    draw_key(MODE, key_layer >= 2 ? "abc" : "123", UI_REGULAR, false);
    draw_key(SPACE, "space", UI_REGULAR, false);
    draw_key(ENTER, enter, UI_BOLD, true);
}

static const char *const shelf_names[] = { "All books", "Reading", "New", "Finished", "With notes" };
/* A collection shows its own name; Favorites is stored under KOReader's key. */
static const char *shelf_label(void)
{
    if (shelf != COLLECTION) return shelf_names[shelf];
    for (size_t i = 0; i < collections_count(); ++i) if (!strcmp(collections_key(i), shelf_name)) return collections_name(i);
    return shelf_name;
}

static const char *const order_names[] = { "By recent", "By title", "By author" };
static void draw_library(void)
{
    if (searching) {
        /* Back closes the search, to the page it began on; the results follow each letter, and Open opens the best. */
        struct ui_box field = FIELD;
        draw_title("Search", tab_names[search_from.tab], nullptr);
        ui_round(field, RADIUS, 0xee), typed_bottom = field.y + field.h;
        ui_text((struct ui_box){ field.x + 24, field.y, 56, field.h }, UI_SEARCH, sz.small, UI_ICON, UI_LEFT, 0x55, 1);
        ui_text((struct ui_box){ field.x + 88, field.y, field.w - 112, field.h }, *query ? query : "Search books",
                sz.body, UI_REGULAR, UI_LEFT, *query ? 0 : 0x77, 1);
    } else {
        draw_title("Library", nullptr, nullptr);
        ui_text(VIEW, grid ? UI_LIST : UI_APPS, sz.icon, UI_ICON, UI_CENTER, 0, 1);
        int w = ui_text((struct ui_box){ M, FILTER.y, FILTER.w - M - 56, FILTER.h }, shelf_label(), sz.body, UI_REGULAR, UI_LEFT, 0, 1).w;
        ui_text((struct ui_box){ M + w + 12 + sz.small * 15 / 100, FILTER.y, 56, FILTER.h }, UI_DOWN, sz.small, UI_ICON, UI_LEFT, 0, 1);
        ui_text(SORT, order_names[order], sz.body, UI_REGULAR, UI_RIGHT, 0, 1);
    }
    size_t first = page * per_page(), rows = searching ? search_rows() : per_page();
    for (size_t i = first; i < list.shown && i < first + rows; ++i) {
        const struct item *it = &list.items[list.view[i]];
        if (grid && !searching) {
            draw_book(cell(i - first), it);
            continue;
        }
        draw_book_row(row((int)(i - first)), it);
    }
    if (searching && list.shown > rows) { /* every match is counted, and a few more letters reach it */
        char more[64];
        snprintf(more, sizeof more, "%zu more match. Type more to find them.", list.shown - rows);
        ui_text((struct ui_box){ M, list_top() + (int)rows * row_h(), UI_W - 2 * M, 64 }, more, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    }
    if (!list.shown)
        ui_text((struct ui_box){ M, list_top() + 80, UI_W - 2 * M, 160 },
                searching ? "No books match." : list.count ? "No books on this shelf." :
                "No books yet. Send one with LocalSend or copy it into the documents folder.",
                sz.body, UI_REGULAR, UI_CENTER, 0x55, 3);
    if (searching) draw_keys("Open");
    else draw_pager();
}

/* Folders first, then files with their size; the trail above leads back up. */
static void draw_files(void)
{
    char trail[4224] = "Documents";
    for (const char *p = folder + sizeof LIBRARY - 1; *p == '/';) {
        const char *next = strchr(p + 1, '/');
        size_t n = next ? (size_t)(next - p - 1) : strlen(p + 1), used = strlen(trail);
        snprintf(trail + used, sizeof trail - used, "  ›  %.*s", (int)n, p + 1);
        p = next ? next : p + n + 1;
    }
    /* Inside a folder, the bottom bar names it and goes up one, as on every page; the trail above only says where it is. */
    static char up[256];
    const char *name = strrchr(folder, '/') + 1, *start = name - 1;
    while (start > folder && start[-1] != '/') --start;
    if (strcmp(folder, LIBRARY)) {
        if ((size_t)(name - 1 - folder) == sizeof LIBRARY - 1) snprintf(up, sizeof up, "Files");
        else snprintf(up, sizeof up, "%.*s", (int)(name - 1 - start), start);
        draw_title(name, up, nullptr);
    } else draw_title("Files", nullptr, nullptr);
    ui_text((struct ui_box){ M, TRAIL.y, UI_W - 2 * M, TRAIL.h }, trail, sz.body, UI_REGULAR, UI_LEFT, 0x55, 1);
    size_t first = page * per_page();
    for (size_t i = first; i < list.shown && i < first + per_page(); ++i) {
        const struct item *it = &list.items[list.view[i]];
        draw_row(row((int)(i - first)), it->kind == FOLDER ? UI_FOLDER : it->kind == BOOK ? UI_BOOK : UI_FILE, nullptr,
                 at(it->title), at(it->detail), nullptr, it->kind == FOLDER);
    }
    if (!list.shown)
        ui_text((struct ui_box){ M, list_top() + 80, UI_W - 2 * M, 160 }, folder_unread ? "This folder could not be read." : "This folder is empty.", sz.body, UI_REGULAR, UI_CENTER, 0x55, 2);
    draw_pager();
}

/* Home is a column of blocks in the owner's order, turned a screen at a time.
 * A block with nothing to show takes no room. The current book is the last
 * opened one that is not finished, else the newest; the shelves hold the rest. */
enum { SHELF = 4, SHELF_MAX = 4 * SHELF };
enum { RECENT_SHELF, NEW_SHELF, NEAR_SHELF, SHELVES };
static const char *const shelf_titles[] = { "Recent books", "New books", "Nearly finished" };
static struct { uint32_t lead, books[SHELVES][SHELF_MAX]; size_t n[SHELVES], page[SHELVES]; } shelves;
static struct { char id; struct ui_box box; } blocks[10];  /* as drawn, to the edge of the bottom bar */
static size_t block_count, home_blocks, home_top, home_back[10], home_depth;

static bool block_shown(char id) { return strchr(layouts[BLOCKS].now, id) != nullptr; }

static void home_fill(void)
{
    size_t opened_n = 0, fresh_n = 0, at_n = 0;
    uint32_t fresh[SHELF_MAX + 1];
    while (opened_n < list.shown && opened(&list.items[list.view[opened_n]])) ++opened_n;
    for (size_t i = 0; i < list.count; ++i) {
        const struct item *it = &list.items[i];
        if (opened(it)) continue;
        size_t k = fresh_n < SHELF_MAX + 1 ? fresh_n++ : SHELF_MAX + 1;
        while (k > 0 && list.items[fresh[k - 1]].added < it->added) { if (k <= SHELF_MAX) fresh[k] = fresh[k - 1]; --k; }
        if (k <= SHELF_MAX) fresh[k] = (uint32_t)i;
    }
    while (at_n < opened_n && list.items[list.view[at_n]].finished) ++at_n;
    shelves.lead = at_n < opened_n ? list.view[at_n] : fresh_n ? fresh[0] : list.shown ? list.view[0] : 0;
    if (list.shown) {
        const struct item *it = &list.items[shelves.lead];
        snprintf(current.path, sizeof current.path, "%s", at(it->path));
        current.format = it->format, current.opened = opened(it);
    } else *current.path = '\0', current.opened = false;
    memset(shelves.n, 0, sizeof shelves.n);
    for (size_t i = 0; i < opened_n; ++i) {
        uint32_t b = list.view[i];
        if (b == shelves.lead) continue;
        if (shelves.n[RECENT_SHELF] < SHELF_MAX) shelves.books[RECENT_SHELF][shelves.n[RECENT_SHELF]++] = b;
        if (shelves.n[NEAR_SHELF] < SHELF_MAX && list.items[b].progress >= 7500 && !list.items[b].finished) shelves.books[NEAR_SHELF][shelves.n[NEAR_SHELF]++] = b;
    }
    /* New books have their own shelf, or follow the recent ones without it. */
    size_t into = block_shown('n') ? NEW_SHELF : RECENT_SHELF;
    for (size_t i = 0; i < fresh_n && shelves.n[into] < SHELF_MAX; ++i) if (fresh[i] != shelves.lead) shelves.books[into][shelves.n[into]++] = fresh[i];
    for (size_t i = 0; i < SHELVES; ++i) if (shelves.page[i] * SHELF >= shelves.n[i]) shelves.page[i] = 0;
}

/* The last seven days as bars, today's dark, over the first letters of the days. */
static void draw_week(int top, int height)
{
    long most = 60;
    for (int d = 0; d < 7; ++d) if (stats.days[d] > most) most = stats.days[d];
    static const char letters[] = "SMTWTFS";
    time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&now, &tm);
    int slot = (UI_W - 2 * M) / 7;
    for (int d = 0; d < 7; ++d) {
        int h = (int)(stats.days[d] * height / most), x = M + d * slot + slot / 4;
        ui_fill((struct ui_box){ x, top + height - 2, slot / 2, 2 }, 0xcc);
        if (h > 4) ui_round((struct ui_box){ x, top + height - h, slot / 2, h }, 8, d == 6 ? 0 : 0x77);
        ui_text((struct ui_box){ M + d * slot, top + height + 8, slot, 48 }, (char[2]){ letters[(tm.tm_wday + 1 + d) % 7], 0 },
                sz.caption, d == 6 ? UI_BOLD : UI_REGULAR, UI_CENTER, d == 6 ? 0 : 0x55, 1);
    }
}

/* The Reading page: today large, the last seven days as bars, the totals,
 * and the books read most this month. It counts any reader app's time. */
static struct ui_box step_back(struct ui_box r);
static struct ui_box step_on(struct ui_box r);
static struct ui_box goal_row(void) { return (struct ui_box){ 0, BAR + HEAD + 152 + 200 + 64 + 4 * 96, UI_W, 104 }; }
static void draw_stats(void)
{
    char text[64];
    stats_read();
    draw_title("Reading", "Home", nullptr);
    duration_text(stats.today, text);
    ui_text((struct ui_box){ M, BAR + HEAD, UI_W - 2 * M, 80 }, text, sz.display, UI_REGULAR, UI_LEFT, 0, 1);
    ui_text((struct ui_box){ M, BAR + HEAD + 80, UI_W - 2 * M, 48 }, "today", sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    int top = BAR + HEAD + 152, height = 200;
    draw_week(top, height);
    struct { const char *name; long seconds; } rows[] = { { "This week", stats.week }, { "This month", stats.month }, { "All time", stats.all } };
    int y = top + height + 64;
    for (size_t i = 0; i < 3; ++i, y += 96) {
        duration_text(rows[i].seconds, text);
        draw_row((struct ui_box){ 0, y, UI_W, 96 }, nullptr, nullptr, rows[i].name, nullptr, text, false);
    }
    snprintf(text, sizeof text, "%d %s", stats.streak, stats.streak == 1 ? "day" : "days");
    draw_row((struct ui_box){ 0, y, UI_W, 96 }, nullptr, nullptr, "Days in a row", nullptr, text, false);
    y += 96;
    /* The year's goal, books finished against it, a step either way. */
    struct ui_box goal = goal_row();
    int want = setting("goal_books", 12);
    snprintf(text, sizeof text, "%d of %d", stats.finished_year, want);
    draw_row((struct ui_box){ goal.x, goal.y, step_back(goal).x, goal.h }, nullptr, nullptr, "Finished this year", nullptr, nullptr, false);
    ui_text(step_back(goal), UI_BACK, sz.small, UI_ICON, UI_LEFT, want > 1 ? 0 : 0xcc, 1);
    ui_text((struct ui_box){ step_back(goal).x + step_back(goal).w, goal.y, step_on(goal).x - step_back(goal).x - step_back(goal).w, goal.h }, text, sz.body, UI_REGULAR, UI_CENTER, 0x33, 1);
    ui_text(step_on(goal), UI_NEXT, sz.small, UI_ICON, UI_RIGHT, 0, 1);
    int bar = (UI_W - 2 * M) * (stats.finished_year < want ? stats.finished_year : want) / (want > 0 ? want : 1);
    ui_round((struct ui_box){ M, goal.y + goal.h - 10, UI_W - 2 * M, 8 }, 4, 0xdd);
    if (bar > 0) ui_round((struct ui_box){ M, goal.y + goal.h - 10, bar, 8 }, 4, 0);
    y = goal.y + goal.h + 8;
    if (!stats.top[0].seconds) return;
    ui_text((struct ui_box){ M, y, 600, LABEL_H }, "Most read this month", sz.caption, UI_BOLD, UI_LEFT, 0x55, 1);
    y += LABEL_H;
    for (int k = 0; k < 3 && stats.top[k].seconds && y + 96 <= NAV; ++k, y += 96) {
        const char *path = at(stats.top[k].path), *name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
        for (size_t i = 0; i < list.count; ++i) if (!strcmp(at(list.items[i].path), path)) { name = at(list.items[i].title); break; }
        duration_text(stats.top[k].seconds, text);
        draw_row((struct ui_box){ 0, y, UI_W, 96 }, nullptr, nullptr, name, nullptr, text, false);
    }
}

/* Four covers of a shelf, and the edge of the fifth: there are more that way. */
constexpr int SHELF_STEP = 241;
static struct ui_box shelf_box(int y, size_t i) { return (struct ui_box){ M + (int)i * SHELF_STEP, y + LABEL_H + 8, COVER_W, SHELF_H }; }

static void draw_heading(int y, const char *title, bool opens)
{
    int w = ui_text((struct ui_box){ M, y, UI_W - 2 * M - 220, LABEL_H }, title, sz.title, UI_REGULAR, UI_LEFT, 0, 1).w;
    if (opens) ui_text((struct ui_box){ M + w + 12 + sz.small * 34 / 100, y, 56, LABEL_H }, UI_NEXT, sz.small, UI_ICON, UI_LEFT, 0x22, 1);
}

static void draw_reading(struct ui_box r)
{
    const struct item *b = &list.items[shelves.lead];
    char done[16];
    int x = M + HERO_W + 40, w = UI_W - M - x, bottom = r.y + r.h;
    progress_text(b, done);
    draw_cover((struct ui_box){ M, r.y, HERO_W, HERO_H }, at(b->path), at(b->title));
    /* Title and author hang from the cover's top; progress and the action
     * stand on its bottom, so the two groups never meet. */
    struct ui_box title = ui_text((struct ui_box){ x, r.y + 8, w, sz.title * 4 }, at(b->title), sz.title, UI_BOLD, UI_LEFT, 0, 3);
    ui_text((struct ui_box){ x, title.y + title.h + 12, w, sz.body * 3 / 2 }, at(b->detail), sz.body, UI_REGULAR, UI_LEFT, 0x55, 1);
    int cx = ui_text((struct ui_box){ x, bottom - 72, w - 48, 72 }, opened(b) && !b->finished ? "Continue reading" : "Open book",
                     sz.body, UI_REGULAR, UI_LEFT, 0x22, 1).w;
    ui_text((struct ui_box){ x + cx + 12 + sz.small * 34 / 100, bottom - 72, 56, 72 }, UI_NEXT, sz.small, UI_ICON, UI_LEFT, 0x22, 1);
    draw_progress((struct ui_box){ x, bottom - 112, w * 3 / 4, 8 }, b);
    ui_text((struct ui_box){ x, bottom - 124 - sz.caption * 3 / 2, w, sz.caption * 3 / 2 }, done, sz.caption, UI_REGULAR, UI_LEFT, 0x33, 1);
}

/* A shelf turns four at a time by its arrows beside "2 of 4", or by a swipe. */
static struct ui_box shelf_turn(int y, bool next) { return (struct ui_box){ next ? UI_W - M - 64 : UI_W - M - 304, y - 4, 80, LABEL_H + 8 }; }
static void draw_shelf(int y, size_t k)
{
    size_t pages = (shelves.n[k] + SHELF - 1) / SHELF, first = shelves.page[k] * SHELF;
    char of[24];
    draw_heading(y, shelf_titles[k], pages < 2 || y + LABEL_H + 56 >= NAV); /* one arrow a row: with its pager, the heading has none, and still opens the shelf */
    if (y + LABEL_H + 56 >= NAV) return;
    for (size_t i = 0; i < SHELF && first + i < shelves.n[k]; ++i) draw_book(shelf_box(y, i), &list.items[shelves.books[k][first + i]]);
    if (first + SHELF < shelves.n[k]) {
        const struct item *it = &list.items[shelves.books[k][first + SHELF]];
        struct ui_box b = shelf_box(y, SHELF);
        draw_cover((struct ui_box){ b.x, b.y, COVER_W, COVER_H }, at(it->path), "");
    }
    if (pages < 2) return;
    snprintf(of, sizeof of, "%zu of %zu", shelves.page[k] + 1, pages);
    struct ui_box back = shelf_turn(y, false), on = shelf_turn(y, true);
    ui_text(back, UI_BACK, sz.small, UI_ICON, UI_CENTER, shelves.page[k] ? 0 : 0xcc, 1);
    ui_text((struct ui_box){ back.x + back.w, y, on.x - back.x - back.w, LABEL_H }, of, sz.caption, UI_REGULAR, UI_CENTER, 0x55, 1);
    ui_text(on, UI_NEXT, sz.small, UI_ICON, UI_CENTER, shelves.page[k] + 1 < pages ? 0 : 0xcc, 1);
}

/* One highlight a day, from the books that have any: the book, or -1. */
static int day_book(void)
{
    size_t n = 0, pick;
    for (size_t i = 0; i < list.count; ++i) n += list.items[i].notes > 0;
    if (!n) return -1;
    pick = (size_t)day_of(time(nullptr)) % n;
    for (size_t i = 0; i < list.count; ++i) if (list.items[i].notes > 0 && !pick--) return (int)i;
    return -1;
}

static void draw_highlight(int y)
{
    const struct note *notes;
    const struct item *it = &list.items[day_book()];
    draw_heading(y, "From your highlights", true);
    if (notes_load(at(it->path))) return;
    size_t n = notes_list(&notes);
    if (!n) return;
    int top = y + LABEL_H + 12, h = ui_text((struct ui_box){ M + 28, top, UI_W - 2 * M - 28, sz.body * 9 / 2 },
        notes[(size_t)day_of(time(nullptr)) / 7 % n].text, sz.body, UI_REGULAR, UI_LEFT, 0, 4).h;
    ui_round((struct ui_box){ M, top, 6, h }, 3, 0x99);
    ui_text((struct ui_box){ M + 28, top + h + 8, UI_W - 2 * M - 28, sz.caption * 3 / 2 }, at(it->title), sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
}

constexpr int BLOCK_ROW = 96, BLOCK_GAP = 56, APP_H = 152;
static struct ui_box app_box(int y, size_t i) { return (struct ui_box){ M + (int)i * (UI_W - 2 * M) / 5, y + LABEL_H + 8, (UI_W - 2 * M) / 5, APP_H }; }

static int block_height(char id)
{
    size_t collections = collections_count();
    switch (id) {
    case 'c': return HERO_H;
    case 'r': return shelves.n[RECENT_SHELF] ? LABEL_H + 8 + SHELF_H : 0;
    case 'n': return shelves.n[NEW_SHELF] ? LABEL_H + 8 + SHELF_H : 0;
    case 'f': return shelves.n[NEAR_SHELF] ? LABEL_H + 8 + SHELF_H : 0;
    case 'w': return stats.all ? LABEL_H + 8 + 160 + 56 : 0;
    case 'q': return day_book() >= 0 ? LABEL_H + 20 + sz.body * 9 / 2 + sz.caption * 3 / 2 : 0;
    case 'k': return collections ? LABEL_H + (int)(collections < 4 ? collections : 4) * BLOCK_ROW : 0;
    case 'a': return app_count ? LABEL_H + 8 + APP_H : 0;
    case '+': return BLOCK_ROW;
    default: return 0;
    }
}

static const char *app_icon(const struct app *a);
static void draw_block(char id, struct ui_box b)
{
    char count[16], today[24], line[40];
    switch (id) {
    case 'c': draw_reading(b); break;
    case 'r': draw_shelf(b.y, RECENT_SHELF); break;
    case 'n': draw_shelf(b.y, NEW_SHELF); break;
    case 'f': draw_shelf(b.y, NEAR_SHELF); break;
    case 'w':
        duration_text(stats.today, today);
        snprintf(line, sizeof line, "%s today", today);
        draw_heading(b.y, "This week", true);
        ui_text((struct ui_box){ UI_W / 2, b.y, UI_W / 2 - M, LABEL_H }, line, sz.body, UI_REGULAR, UI_RIGHT, 0x55, 1);
        draw_week(b.y + LABEL_H + 8, 160);
        break;
    case 'q': draw_highlight(b.y); break;
    case 'k':
        draw_heading(b.y, "Collections", true);
        for (size_t i = 0; i < collections_count() && i < 4; ++i) {
            snprintf(count, sizeof count, "%zu", collections_size(i));
            draw_row((struct ui_box){ 0, b.y + LABEL_H + (int)i * BLOCK_ROW, UI_W, BLOCK_ROW }, nullptr, nullptr, collections_name(i), nullptr, count, true);
        }
        break;
    case 'a':
        draw_heading(b.y, "Apps", true);
        for (size_t i = 0; i < app_count && i < 5; ++i) {
            struct ui_box a = app_box(b.y, i);
            int side = sz.large * 3 / 4; /* as tall as an icon's drawing, not its whole em */
            if (!draw_logo((struct ui_box){ a.x + (a.w - side) / 2, a.y + (96 - side) / 2, side, side }, &apps[i]))
                ui_text((struct ui_box){ a.x, a.y, a.w, 96 }, app_icon(&apps[i]), sz.large, UI_ICON, UI_CENTER, 0, 1);
            ui_text((struct ui_box){ a.x, a.y + 96, a.w, 48 }, apps[i].name, sz.caption, UI_REGULAR, UI_CENTER, 0x22, 1);
        }
        break;
    default: ui_text(b, "Arrange Home", sz.caption, UI_REGULAR, UI_CENTER, 0x55, 1);
    }
}

/* What is cut off at the bottom is there to be turned to: a thin mark at the
 * side says how far down Home stands. */
static void draw_home(void)
{
    if (!list.shown) {
        draw_title("Home", nullptr, nullptr);
        ui_text((struct ui_box){ 0, 300, UI_W, 232 }, UI_MASCOT, 208, UI_ICON, UI_CENTER, 0x11, 1);
        ui_text((struct ui_box){ M, 520, UI_W - 2 * M, 64 }, "No books yet", sz.headline, UI_BOLD, UI_CENTER, 0, 1);
        ui_text((struct ui_box){ 136, 600, 800, 100 }, "Send a book with LocalSend, or copy it into the documents folder.",
                sz.body, UI_REGULAR, UI_CENTER, 0x55, 2);
        return;
    }
    home_fill();
    stats_read();
    char ids[12];
    size_t n = 0;
    int all = 0, above = 0;
    for (const char *c = layouts[BLOCKS].now; *c; ++c) if (islower((unsigned char)*c) && block_height(*c)) ids[n++] = *c;
    ids[n++] = '+';
    if (home_top >= n) home_top = home_depth = 0;
    for (size_t i = 0; i < n; ++i) { all += block_height(ids[i]) + BLOCK_GAP; if (i < home_top) above = all; }
    int y = BAR + HEAD;
    draw_title("Home", nullptr, nullptr);
    block_count = 0, home_blocks = n;
    ui_clip(NAV);
    for (size_t i = home_top; i < n && y + LABEL_H < NAV; ++i) {
        struct ui_box b = { 0, y, UI_W, block_height(ids[i]) };
        blocks[block_count].id = ids[i], blocks[block_count++].box = b;
        draw_block(ids[i], b);
        y += b.h + BLOCK_GAP;
    }
    ui_clip(UI_H);
    int room = NAV - BAR - 16, track = room - 2 * M;
    if (all - BLOCK_GAP <= room) return;
    ui_round((struct ui_box){ UI_W - 20, BAR + M + 16 + above * track / all, 6, room * track / all }, 3, 0xbb);
}

static const char *app_icon(const struct app *a)
{
    for (size_t f = 0; f < FORMATS; ++f) if (handles(a, formats[f].mime)) return UI_BOOK;
    return a->terminal ? UI_TERMINAL : !strcmp(a->exec, "ereaderos:discover") ? UI_DISCOVER : UI_APP;
}

/* Apps fill pages like the library; one page keeps the hint where the pager would be. */
static size_t app_page;
static size_t app_rows(void) { int n = (list_bottom() - list_top()) / sz.row; return n > 0 ? (size_t)n : 1; }
static size_t app_pages(void) { return (app_count + app_rows() - 1) / app_rows(); }

static void draw_apps(void)
{
    draw_title("Apps", nullptr, nullptr);
    if (app_page >= app_pages()) app_page = 0;
    for (size_t k = 0, i = app_page * app_rows(); k < app_rows() && i < app_count; ++k, ++i) {
        struct ui_box r = row((int)k);
        draw_row(r, *apps[i].logo ? " " : app_icon(&apps[i]), nullptr, apps[i].name, apps[i].comment, nullptr, true); /* a logo takes the mark's place */
        int side = sz.icon * 3 / 4; /* as tall as an icon's drawing, not its whole em */
        if (*apps[i].logo && !draw_logo((struct ui_box){ M - 10 + (64 - side) / 2, r.y + (r.h - side) / 2, side, side }, &apps[i]))
            ui_text((struct ui_box){ M - 10, r.y, 64, r.h }, app_icon(&apps[i]), sz.icon, UI_ICON, UI_CENTER, 0x22, 1);
    }
    if (app_pages() > 1) draw_pages(app_page, app_pages());
    else ui_text((struct ui_box){ M, NAV - FOOT, UI_W - 2 * M, FOOT }, "Add an app: copy its folder with a .desktop file into apps",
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
    for (char *c = facts; *c && *c != ','; ++c) *c = (char)toupper((unsigned char)*c); /* FB2: a digit stays a digit */
    draw_title("Book", tab_names[tab], nullptr); /* every page is named in the bottom bar; the body has its title */
    int x = M + HERO_W + 40, w = UI_W - M - x, y = BAR + HEAD;
    draw_cover((struct ui_box){ M, y, HERO_W, HERO_H }, at(it->path), at(it->title));
    struct ui_box title = ui_text((struct ui_box){ x, y, w, sz.headline * 4 }, at(it->title), sz.headline, UI_BOLD, UI_LEFT, 0, 3);
    int ty = title.y + title.h + 16;
    if (*at(it->detail)) { ui_text((struct ui_box){ x, ty, w, sz.body * 3 / 2 }, at(it->detail), sz.body, UI_REGULAR, UI_LEFT, 0x55, 1); ty += sz.body * 3 / 2; }
    ui_text((struct ui_box){ x, ty + 16, w, sz.caption * 3 / 2 }, facts, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    ty += 16 + sz.caption * 3 / 2;
    char line[128], names[48] = "", count[16];
    if (it->series && *at(it->series)) {
        if (!isnan(it->part)) snprintf(line, sizeof line, "%.100s, book %g", at(it->series), (double)it->part);
        else snprintf(line, sizeof line, "%s", at(it->series));
        ui_text((struct ui_box){ x, ty, w, sz.caption * 3 / 2 }, line, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
        ty += sz.caption * 3 / 2;
    }
    long seconds = read_time(at(it->path));
    if (seconds) {
        duration_text(seconds, names);
        snprintf(line, sizeof line, "%s of reading", names);
        ui_text((struct ui_box){ x, ty, w, sz.caption * 3 / 2 }, line, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    }
    const struct app *choices[4];
    size_t n = book_apps(it, choices);
    actions = (int)n + 3 + (it->notes > 0);
    *names = '\0';
    for (size_t i = 0; i < collections_count(); ++i)
        if (collections_has(i, at(it->path))) snprintf(names + strlen(names), sizeof names - strlen(names), "%s%s", *names ? ", " : "", collections_name(i));
    snprintf(count, sizeof count, "%d", it->notes);
    for (size_t i = 0; i < n; ++i) {
        snprintf(line, sizeof line, i ? "Open in %s" : "Read in %s", choices[i]->name);
        draw_row(action((int)i), i ? UI_APP : UI_BOOK, nullptr, line, nullptr, nullptr, false);
    }
    draw_row(action((int)n), UI_FOLDER, nullptr, "Collections", nullptr, names, true);
    draw_row(action((int)n + 1), UI_CHECK, nullptr, it->finished ? "Mark as reading" : "Mark as finished", nullptr, nullptr, false);
    if (it->notes) draw_row(action((int)n + 2), UI_LIST, nullptr, "Notes and highlights", nullptr, count, true);
    draw_row(action(actions - 1), UI_TRASH, nullptr, "Delete book", nullptr, nullptr, false);
}

/* The owner's sleep pictures, and each as the raw panel image the sleep screen
 * maps; the cover pass makes the ones that are missing. */
#define PICTURES "/mnt/us/screensavers"
#define PREPARED "/mnt/us/ereaderos/sleep"
/* Whether one of the owner's pictures waits to be prepared. Of the ones that
 * are, one by chance in `ready`: whole, and made from the file as it is now,
 * whose time it carries. One that could not be read leaves an empty file. */
static bool pictures_wait(char ready[320])
{
    bool wait = false;
    unsigned seen = 0;
    int more = 0;
    DIR *d = opendir(PICTURES);
    for (struct dirent *e; d && (e = readdir(d));) {
        struct stat from, made;
        char path[320];
        if (e->d_name[0] == '.' || !*extension(e->d_name) || fstatat(dirfd(d), e->d_name, &from, 0) || !S_ISREG(from.st_mode)) continue;
        --more;
        snprintf(path, sizeof path, PREPARED "/%.255s.gray", e->d_name);
        if (stat(path, &made) || made.st_mtime != from.st_mtime) { wait = true; continue; }
        uint32_t dice;
        ereaderos_random(&dice, sizeof dice);
        if (ready && made.st_size == UI_W * UI_H && dice % ++seen == 0) memcpy(ready, path, sizeof path);
    }
    if (d) closedir(d);
    /* More made than there are pictures: one was deleted, and its image goes too. */
    d = opendir(PREPARED);
    for (struct dirent *e; d && (e = readdir(d));) more += e->d_name[0] != '.';
    if (d) closedir(d);
    return wait || more > 0;
}
static void start_covers(void);

/* How the book's cover fills the sleep screen, and whether the prepared one is this book's, that way. */
enum { COVER_FULL, COVER_WHOLE, COVER_FRAMED, COVER_STYLES };
#define SLEEP_COVER "/mnt/us/ereaderos/cover"
static int cover_style(void) { return setting("sleep_style", COVER_FULL) % COVER_STYLES; }
static bool cover_ready(const char *book)
{
    char mark[4128], want[4128];
    snprintf(want, sizeof want, "%d %s", cover_style(), book);
    return ereaderos_read_file(SLEEP_COVER, mark, sizeof mark) > 0 && !strcmp(mark, want);
}

/* Settings pages are data: sections and rows, each row with what it does. */
enum act : uint8_t {
    SECTION, INFO, LIGHT, SLEEP_PAGE, TIME_PAGE, ABOUT_PAGE, ADVANCED_PAGE, STATUS_OPEN, DISPLAY_OPEN, /* pages, from the light's sheet */
    WIFI_OPEN, LOCALSEND_OPEN, SOURCES_OPEN, DICT_OPEN, UPDATE_OPEN, HOME_BLOCKS, PERSONAL_OPEN, LINE_OPEN, ZONE,
    TEXT_SIZE, NIGHT_MODE, SLEEP_STEP, SLEEP_SCREEN, SLEEP_STYLE, BOOK_SPOT, LIBRARY_VIEW, /* choices among names */
    PICK, NIGHT_FROM, NIGHT_TO, /* a name picked; then steps, one back or on */
    NETWORK, WIFI_SCAN, SLEEP_NOW_ACT, PIN_CHANGE, TERMINAL, REFRESH, RESTART, POWER_OFF, KINDLE_SOFTWARE, UPDATE_CHECK, UPDATE_INSTALL, UPDATE_FILE, RESET_ORDER,
    BACKUP, RESTORE, RESET_SETTINGS, ERASE_ALL, DICT_GET, /* commands */
    WIFI_SWITCH, RECEIVE_SWITCH, CONTRAST, CLOCK_24, COVER_SWITCH, SHOW_DATE, SHOW_PERCENT, SOURCE_STANDARD, SOURCE_GUTENBERG, PIN_SWITCH, /* switches, from Wi-Fi's on */
};
struct entry { const char *name, *icon; enum act act; uint8_t arg; char value[48]; };
/* Each row has one role, seen at a glance: a page or a choice ends in a chevron, a step has its arrows,
 * a switch its switch; a fact and a command have none, a fact being gray beside its name. */
static bool is_switch(enum act a) { return a >= WIFI_SWITCH; }
static bool is_choice(enum act a) { return a >= TEXT_SIZE && a < PICK; }
static bool is_step(enum act a) { return a > PICK && a < NETWORK; }
static bool leads_on(enum act a) { return a >= LIGHT && a < PICK; }

/* A choice's names, in their order on its page, and the one in use. Text size lists smallest first. */
static const char *const night_names[] = { "Off", "On", "Scheduled" }, *const screen_names[] = { "Plain", "Book cover", "Own pictures" },
    *const style_names[] = { "Full screen", "Whole cover", "Framed" }, *const spot_names[] = { "In the middle", "At the end" },
    *const view_names[] = { "Covers", "List" }, *const sizes_shown[] = { "Smaller", "Standard", "Larger" },
    *const sleep_names[] = { "Never", "2 minutes", "5 minutes", "10 minutes", "15 minutes", "30 minutes", "1 hour" };
static enum act choosing;
static enum page_id choice_parent;
static const char *choice_title;
static size_t choice_names(enum act a, const char *const **names)
{
    switch (a) {
    case TEXT_SIZE: *names = sizes_shown; return 3;
    case NIGHT_MODE: *names = night_names; return 3;
    case SLEEP_STEP: *names = sleep_names; return sizeof sleep_names / sizeof *sleep_names;
    case SLEEP_SCREEN: *names = screen_names; return 3;
    case SLEEP_STYLE: *names = style_names; return 3;
    case BOOK_SPOT: *names = spot_names; return 2;
    default: *names = view_names; return 2;
    }
}
static size_t choice_now(enum act a)
{
    switch (a) {
    case TEXT_SIZE: return (size_t[]){ 1, 2, 0 }[setting("interface_size", 0) % 3];
    case NIGHT_MODE: return (size_t)setting("dark", 0) % 3;
    case SLEEP_STEP: { size_t i = 0; while (i < 7 && sleep_steps[i] != (unsigned)setting("idle_minutes", 10)) ++i; return i; }
    case SLEEP_SCREEN: return (size_t)setting("sleep_cover", 1) % 3;
    case SLEEP_STYLE: return (size_t)cover_style();
    case BOOK_SPOT: return !middle_chosen();
    default: return !grid;
    }
}
static const char *choice_name(enum act a) { const char *const *names; size_t n = choice_names(a, &names), i = choice_now(a); return i < n ? names[i] : ""; }


static void update_run(const char *what, const char *source)
{
    int p[2];
    if (update.pid || pipe2(p, O_CLOEXEC)) return;
    *update.note = *update.line = '\0';
    update.percent = 0;
    update.checking = *what == 'c';
    if (!(update.pid = fork())) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        dup2(p[1], STDOUT_FILENO);
        dup2(p[1], STDERR_FILENO);
        execl("/usr/bin/ereaderos-update", "ereaderos-update", what, source, (char *)nullptr);
        _exit(127);
    }
    close(p[1]);
    if (update.pid < 0) { update.pid = 0; close(p[0]); return; }
    update.fd = p[0];
}

/* One read of its lines; true when the page should show something new. */
static bool update_read(void)
{
    char text[1024];
    int before = update.percent;
    ssize_t n = read(update.fd, text, sizeof text - 1);
    if (n > 0) {
        text[n] = '\0';
        for (char *line = strtok(text, "\n"); line; line = strtok(nullptr, "\n")) {
            snprintf(update.line, sizeof update.line, "%s", line);
            if (!update.checking && *line >= '0' && *line <= '9') update.percent = atoi(line);
        }
        return update.percent / 5 != before / 5;
    }
    int status = 0;
    (void)waitpid(update.pid, &status, 0);
    close(update.fd);
    update.fd = -1;
    update.pid = 0;
    unsigned long long bytes = 0;
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 1, build;
    const char *why = strstr(update.line, ": ");
    if (code == 3) *update.found = '\0', snprintf(update.note, sizeof update.note, "This is the newest version."); /* an older find is gone */
    else if (code) snprintf(update.note, sizeof update.note, "%c%s.", why ? (char)(why[2] & ~0x20) : 'F', why ? why + 3 : "ailed");
    else if (update.checking && sscanf(update.line, "%d %31s %llu", &build, update.found, &bytes) == 3)
        snprintf(update.size, sizeof update.size, "%llu MB", (bytes + 999999) / 1000000);
    else if (!update.checking) update.ready = true;
    return true;
}

/* An update file the owner put on the Kindle, by cable or over Wi-Fi. */
static bool update_file(void)
{
    static const char *const places[] = { "/mnt/us", "/mnt/us/documents" };
    *update.file = '\0';
    for (size_t i = 0; i < 2 && !*update.file; ++i) {
        DIR *d = opendir(places[i]);
        for (struct dirent *f; d && (f = readdir(d));)
            if (f->d_name[0] != '.' && !strcmp(extension(f->d_name), "update"))
                snprintf(update.file, sizeof update.file, "%s/%s", places[i], f->d_name);
        if (d) closedir(d);
    }
    return *update.file;
}

/* ---- The owner's own: settings kept aside here, and put back, made new or everything erased by the daemon,
 * which stops every app first (an open reader would write its settings back) and restarts after. ---- */
static bool copy_whole(const char *from, const char *to) /* a missing file is nothing to copy; a copy is whole or not there */
{
    int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0) return errno == ENOENT;
    char fresh[512], buffer[65536];
    snprintf(fresh, sizeof fresh, "%s.new", to);
    int out = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    bool ok = out >= 0;
    for (ssize_t n; ok && (n = read(in, buffer, sizeof buffer)) != 0;) ok = n > 0 && write(out, buffer, (size_t)n) == n;
    ok = ok && !fsync(out);
    close(in);
    if (out >= 0) close(out);
    if (!ok || rename(fresh, to)) { (void)unlink(fresh); return false; }
    return true;
}
static bool settings_backup(void)
{
    char to[128];
    bool ok = !mkdir(EREADEROS_KEPT_SETTINGS, 0755) || errno == EEXIST;
    for (size_t i = 0; ok && i < EREADEROS_SETTINGS_FILES; ++i) ereaderos_kept_setting(i, to), ok = copy_whole(ereaderos_settings_files[i], to);
    return ok;
}
static bool settings_kept(char when[24]) /* the day the settings were kept aside, or false */
{
    struct stat st;
    if (stat(EREADEROS_KEPT_SETTINGS "/config", &st)) return false;
    struct tm tm;
    if (when) localtime_r(&st.st_mtime, &tm), strftime(when, 24, "Saved %d %b", &tm);
    return true;
}

/* Dictionaries: there, coming (its share as the worker says it), or not there. */
static size_t asked_dict;
static bool dict_there(size_t i)
{
    char dir[200];
    snprintf(dir, sizeof dir, EREADEROS_DICTS "%s", ereaderos_dictionaries[i].id);
    return !access(dir, F_OK);
}
static int dict_coming = -1; /* the one the worker fetches */
static size_t dicts_there(void) { size_t n = 0; for (size_t i = 0; i < EREADEROS_DICTIONARIES; ++i) n += dict_there(i); return n; }

static size_t settings_entries(struct entry e[18])
{
    size_t n = 0;
    char text[48];
#define ROW_OF(label, what, ...) (e[n] = (struct entry){ .name = label, .act = what } __VA_OPT__(, snprintf(e[n].value, sizeof e[n].value, __VA_ARGS__)), ++n)
    switch (settings_page) {
    case TOP:
        ROW_OF("Connections", SECTION);
        ROW_OF("Wi-Fi", WIFI_OPEN, "%s", !wifi_on() ? "Off" : *wifi_ssid ? wifi_ssid : "Not connected");
        ROW_OF("LocalSend", LOCALSEND_OPEN, "%s", setting("localsend", 1) ? "On" : "Off");
        int sources = setting("discover_standard", 1) + setting("discover_gutenberg", 0);
        ROW_OF("Discover", SOURCES_OPEN, "%s", sources == 2 ? "2 sources" : sources ? "1 source" : "Off");
        ROW_OF("Device", SECTION);
        light_text(ereaderos_light_get(), text);
        ROW_OF("Display", DISPLAY_OPEN, "%s", strcmp(text, "Off") ? text : "Light off"); /* the light, never the screen, is off */
        ROW_OF("Personalize", PERSONAL_OPEN);
        sleep_text(text);
        ROW_OF("Sleep", SLEEP_PAGE, "%s", text);
        zone_text(text);
        ROW_OF("Date and time", TIME_PAGE, "%s", text);
        ROW_OF("Dictionaries", DICT_OPEN, "%s", dicts_there() ? (dicts_there() == 1 ? "1 installed" : "2 installed") : "None");
        ROW_OF("System", SECTION);
        ROW_OF("Software update", UPDATE_OPEN, "%s", update.ready ? "Restart to finish" : *update.found ? "Available" : "");
        ROW_OF("About ereaderOS", ABOUT_PAGE, "0.0.1");
        ROW_OF("Advanced", ADVANCED_PAGE);
        static const char *const icons[] = { nullptr, UI_WIFI, UI_RECEIVE, UI_DISCOVER, nullptr, UI_SUN, UI_INK, UI_ASLEEP, UI_CLOCK, UI_BOOK, nullptr, UI_UPDATE, UI_LOGO, UI_TERMINAL };
        for (size_t i = 0; i < n; ++i) e[i].icon = icons[i];
        break;
    case DISPLAY_PAGE:
        light_text(ereaderos_light_get(), text);
        ROW_OF("Text size", TEXT_SIZE, "%s", choice_name(TEXT_SIZE));
        ROW_OF("High contrast", CONTRAST, "%s", setting("contrast", 0) ? "On" : "Off");
        ROW_OF("Night mode", NIGHT_MODE, "%s", choice_name(NIGHT_MODE));
        if (setting("dark", 0) == 2) {
            ROW_OF("Starts", NIGHT_FROM, "%d:00", setting("dark_from", 20));
            ROW_OF("Ends", NIGHT_TO, "%d:00", setting("dark_to", 7));
        }
        ROW_OF("Front light", LIGHT, "%s", text);
        break;
    case PERSONAL_PAGE:
        ROW_OF("Bottom bar", SECTION);
        ROW_OF("Style", LINE_OPEN, "%s", line_names[line]);
        ROW_OF("Book", BOOK_SPOT, "%s", choice_name(BOOK_SPOT));
        ROW_OF("Home and Library", SECTION);
        ROW_OF("Arrange Home", HOME_BLOCKS);
        ROW_OF("Places and controls", RESET_ORDER, "%s", !strcmp(layouts[TAB_ORDER].now, layouts[TAB_ORDER].own) && !strcmp(layouts[CONTROLS].now, layouts[CONTROLS].own) ? "Hold and drag" : "Reset");
        ROW_OF("Library and Discover", LIBRARY_VIEW, "%s", choice_name(LIBRARY_VIEW));
        ROW_OF("Top bar", SECTION);
        ROW_OF("Date", SHOW_DATE, "%s", setting("show_date", 1) ? "On" : "Off");
        ROW_OF("Battery percentage", SHOW_PERCENT, "%s", setting("show_percent", 1) ? "On" : "Off");
        break;
    case SLEEP:
        sleep_text(text);
        ROW_OF("Sleep after", SLEEP_STEP, "%s", text);
        ROW_OF("Sleep screen", SLEEP_SCREEN, "%s", choice_name(SLEEP_SCREEN));
        if (setting("sleep_cover", 1) == 1) ROW_OF("Cover style", SLEEP_STYLE, "%s", choice_name(SLEEP_STYLE));
        if (setting("sleep_cover", 1) == 2) ROW_OF(pictures_wait(nullptr) ? "Preparing the pictures…" : "Copy pictures into screensavers", INFO);
        ROW_OF("Magnetic cover", COVER_SWITCH, "%s", setting("cover", 1) ? "On" : "Off");
        ROW_OF("PIN at wake", PIN_SWITCH, "%s", ereaderos_pin_set() ? "On" : "Off");
        if (ereaderos_pin_set()) ROW_OF("Change PIN", PIN_CHANGE);
        ROW_OF("Sleep now", SLEEP_NOW_ACT);
        break;
    case WIFI_PAGE:
        ROW_OF("Wi-Fi", WIFI_SWITCH, "%s", wifi_on() ? "On" : "Off");
        if (!wifi_on()) break;
        if (*wifi_note) ROW_OF(wifi_note, INFO);
        ROW_OF("Networks", SECTION);
        for (size_t i = 0; i < net_count && n < 12; ++i) {
            ROW_OF(nets[i].ssid, NETWORK, "%s", nets[i].current ? "Connected" : !strcmp(nets[i].ssid, retype) ? "Wrong password"
                   : nets[i].id >= 0 ? "Saved" : "");
            e[n - 1].arg = (uint8_t)i;
        }
        if (!net_count && !scanned) ROW_OF("Looking for networks…", INFO);
        else if (!net_count) ROW_OF("No networks found", INFO), ROW_OF("Look again", WIFI_SCAN);
        break;
    case LOCALSEND_PAGE: {
        uint64_t id = ereaderos_device_id();
        ROW_OF("Receive books", RECEIVE_SWITCH, "%s", setting("localsend", 1) ? "On" : "Off");
        ROW_OF("Name", INFO, "Kindle %04X", (unsigned)(id & 0xffff));
        if (!ereaderos_config_get("device_name", text, sizeof text)) snprintf(e[1].value, sizeof e[1].value, "%s", text);
        ROW_OF("Over the USB cable", INFO, "Saves at once");
        ROW_OF("Over Wi-Fi", INFO, "Asks first");
        break;
    }
    case JOIN_PAGE:
        break;
    case DICT_PAGE: /* free dictionaries for looking words up while reading */
        for (size_t i = 0; i < EREADEROS_DICTIONARIES; ++i) {
            long long got = 0, total = 0;
            bool coming = dict_coming == (int)i && discover.job >= 0;
            if (dict_there(i)) ROW_OF(ereaderos_dictionaries[i].name, DICT_GET, "Installed");
            else if (coming && sscanf(discover.state, "%lld %lld", &got, &total) == 2 && total > 0) ROW_OF(ereaderos_dictionaries[i].name, DICT_GET, "%lld%%", got * 100 / total);
            else if (coming) ROW_OF(ereaderos_dictionaries[i].name, DICT_GET, "%s", !strcmp(discover.state, "unpacking") ? "Unpacking…" : "Downloading…");
            else if (dict_coming == (int)i && !strncmp(discover.state, "failed", 6)) ROW_OF(ereaderos_dictionaries[i].name, DICT_GET, "Try again");
            else ROW_OF(ereaderos_dictionaries[i].name, DICT_GET, "%s", ereaderos_dictionaries[i].detail);
            e[n - 1].arg = (uint8_t)i;
        }
        if (!wifi_on() || !*wifi_ssid) ROW_OF("Connect to Wi-Fi to download one", INFO);
        else if (discover.job >= 0 && dict_coming < 0) ROW_OF("Waiting for Discover to finish", INFO);
        break;
    case SOURCES_PAGE: /* where Discover finds books, each its own choice */
        ROW_OF("Sources", SECTION);
        ROW_OF("Standard Ebooks", SOURCE_STANDARD, "%s", setting("discover_standard", 1) ? "On" : "Off");
        ROW_OF("Project Gutenberg", SOURCE_GUTENBERG, "%s", setting("discover_gutenberg", 0) ? "On" : "Off");
        break;
    case UPDATE_PAGE: {
        char release[512];
        const char *build = ereaderos_read_file("/etc/os-release", release, sizeof release) > 0 ? strstr(release, "BUILD_ID=eos") : nullptr;
        ROW_OF("This version", INFO, "0.0.1, build %d", build ? atoi(build + 12) : 0);
        if (update.pid) {
            if (update.checking) ROW_OF("Checking…", INFO);
            else ROW_OF("Installing", INFO, "%d%%", update.percent);
            break;
        }
        if (update.ready) { ROW_OF("Restart to finish the update", RESTART); break; }
        if (*update.found) ROW_OF("Install the update", UPDATE_INSTALL, "%s, %s", update.found, update.size);
        if (update_file()) ROW_OF("Install the update file", UPDATE_FILE, "%s", strrchr(update.file, '/') + 1);
        ROW_OF("Check for updates", UPDATE_CHECK, "%s", *wifi_ssid ? "" : "Needs Wi-Fi");
        if (*update.note) ROW_OF(update.note, INFO);
        break;
    }
    case TIME: {
        time_t now = time(nullptr);
        struct tm tm;
        ROW_OF("Time", INFO, "Not set");
        if (localtime_r(&now, &tm) && tm.tm_year >= 124) strftime(e[0].value, sizeof e[0].value, setting("clock_12", 0) ? "%a %d %b, %-I:%M %p" : "%a %d %b, %H:%M", &tm);
        zone_text(text);
        ROW_OF("24-hour clock", CLOCK_24, "%s", setting("clock_12", 0) ? "Off" : "On");
        ROW_OF("Time zone", ZONE, "%s", text);
        break;
    }
    case CHOICE_PAGE: {
        const char *const *names;
        size_t k = choice_names(choosing, &names), now = choice_now(choosing);
        for (size_t i = 0; i < k; ++i) { ROW_OF(names[i], PICK, "%s", i == now ? "1" : ""); e[n - 1].arg = (uint8_t)i; }
        break;
    }
    case ABOUT: {
        struct ereaderos_battery b;
        struct statvfs fs;
        uint64_t id = ereaderos_device_id();
        ROW_OF("Name", INFO, "Kindle %04X", (unsigned)(id & 0xffff));
        if (!ereaderos_config_get("device_name", text, sizeof text)) snprintf(e[0].value, sizeof e[0].value, "%s", text);
        ROW_OF("ereaderOS", INFO, "0.0.1 alpha");
        ROW_OF("Linux", INFO);
        FILE *f = fopen("/proc/sys/kernel/osrelease", "re");
        if (f) { if (fgets(e[2].value, sizeof e[2].value, f)) e[2].value[strcspn(e[2].value, "-\n")] = '\0'; fclose(f); }
        ROW_OF("Battery", INFO, "Unknown");
        if (ereaderos_battery(&b)) snprintf(e[3].value, sizeof e[3].value, "%d%%%s", b.percent, b.charging ? ", charging" : "");
        ROW_OF("Storage", INFO);
        if (!statvfs("/mnt/us", &fs))
            snprintf(e[4].value, sizeof e[4].value, "%.1f of %.1f GB free", (double)fs.f_bavail * fs.f_frsize / 1e9,
                     (double)fs.f_blocks * fs.f_frsize / 1e9);
        break;
    }
    case ADVANCED:
        ROW_OF("Tools", SECTION);
        ROW_OF("Terminal", TERMINAL);
        ROW_OF("Device status", STATUS_OPEN);
        ROW_OF("Refresh display", REFRESH);
        ROW_OF("System", SECTION);
        ROW_OF("Restart", RESTART);
        ROW_OF("Power off", POWER_OFF);
        ROW_OF("Return to Kindle software", KINDLE_SOFTWARE);
        ROW_OF("Your data", SECTION);
        ROW_OF("Back up settings", BACKUP);
        if (!settings_kept(e[n - 1].value)) *e[n - 1].value = '\0';
        if (settings_kept(nullptr)) ROW_OF("Restore settings", RESTORE);
        ROW_OF("Reset settings", RESET_SETTINGS);
        ROW_OF("Erase everything", ERASE_ALL);
        break;
    case STATUS_PAGE: {
        struct sysinfo si;
        uint64_t id = ereaderos_device_id();
        (void)sysinfo(&si);
        ROW_OF("System", INFO, "Running, up %ld h %ld min", si.uptime / 3600, si.uptime / 60 % 60);
        ROW_OF("Memory", INFO, "%lu of %lu MB used", (unsigned long)((si.totalram - si.freeram - si.bufferram) * si.mem_unit >> 20),
               (unsigned long)(si.totalram * si.mem_unit >> 20));
        light_text(ereaderos_light_get(), text);
        ROW_OF("Front light", INFO, "%s", text);
        ROW_OF("Developer", SECTION);
        ROW_OF("USB control", INFO, "Ready at " EREADEROS_USB_NET "%u.2", (unsigned)(id >> 32 & 0xff));
        ROW_OF("Device ID", INFO, "%016llx", (unsigned long long)id);
        break;
    }
    }
#undef ROW_OF
    return n;
}

/* Rows of a group sit close; the space goes between groups, before each heading. Rows shrink only when a
 * page would overflow, and never below a thumb's reach. */
constexpr int SETTING_ROW = 96, GROUP_GAP = 56;
static struct ui_box entry_box(const struct entry *e, size_t n, size_t i)
{
    int sections = 0, rows = 0, y = BAR + HEAD;
    for (size_t k = 0; k < n; ++k) e[k].act == SECTION ? ++sections : ++rows;
    int h = rows ? (NAV - 16 - BAR - HEAD - sections * (LABEL_H + GROUP_GAP)) / rows : SETTING_ROW;
    if (h > SETTING_ROW) h = SETTING_ROW;
    for (size_t k = 0; k < i; ++k) y += e[k].act == SECTION ? LABEL_H + (k ? GROUP_GAP : 0) : h;
    return (struct ui_box){ 0, y, UI_W, e[i].act == SECTION ? LABEL_H + (i ? GROUP_GAP : 0) : h };
}

/* The page above this one; leaving the join page forgets what was typed there. */
static enum page_id page_up(void)
{
    if (settings_page == JOIN_PAGE) memset(password, 0, sizeof password);
    return settings_page == STATUS_PAGE ? ADVANCED : settings_page == JOIN_PAGE ? WIFI_PAGE : settings_page == WIFI_PAGE ? wifi_from
        : settings_page == CHOICE_PAGE ? choice_parent : TOP;
}
static const char *const page_titles[] = { "Settings", "Sleep", "Date and time", "About ereaderOS", "Advanced", "Device status",
                                           "Display", "Wi-Fi", "LocalSend", "Join network", "Software update", "Personalize", "Discover", "Dictionaries", "" };
static const char *page_parent(void)
{
    return settings_page == TOP ? nullptr : settings_page == STATUS_PAGE ? "Advanced" : settings_page == JOIN_PAGE ? "Wi-Fi"
        : settings_page == WIFI_PAGE && setup_on ? "Setup" /* the first start it came from */
        : settings_page == WIFI_PAGE && wifi_from == UPDATE_PAGE ? "Software update" : settings_page == CHOICE_PAGE ? page_titles[choice_parent] : "Settings";
}

/* An outline switch: filled with the knob on the right when on. */
static void draw_switch(struct ui_box r, bool on)
{
    struct ui_box s = { UI_W - M - 104, r.y + r.h / 2 - 28, 104, 56 };
    ui_round(s, 28, on ? 0 : 0x99);
    if (!on) ui_round((struct ui_box){ s.x + 3, s.y + 3, s.w - 6, s.h - 6 }, 25, 255);
    ui_round((struct ui_box){ on ? s.x + s.w - 50 : s.x + 6, s.y + 6, 44, 44 }, 22, on ? 255 : 0x99);
}


static constexpr struct ui_box SECRET = { M, BAR + HEAD + 136, UI_W - 2 * M, 96 }, SHOW = { UI_W - M - 160, BAR + HEAD + 136, 160, 96 };

static void draw_join(void)
{
    char shown[64];
    size_t n = strlen(password);
    if (show_password) snprintf(shown, sizeof shown, "%s", password);
    else { for (size_t i = 0; i < n && i < 21; ++i) memcpy(shown + 3 * i, "\u2022", 3); shown[3 * (n < 21 ? n : 21)] = '\0'; }
    ui_text((struct ui_box){ M, BAR + HEAD, UI_W - 2 * M, 64 }, join_ssid, sz.title, UI_BOLD, UI_LEFT, 0, 1);
    ui_text((struct ui_box){ M, BAR + HEAD + 72, UI_W - 2 * M, 56 }, "Password", sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
    ui_round(SECRET, RADIUS, 0xee);
    ui_text((struct ui_box){ SECRET.x + 24, SECRET.y, SECRET.w - SHOW.w - 24, SECRET.h }, n ? shown : "", sz.body, UI_REGULAR, UI_LEFT, 0, 1);
    ui_text(SHOW, show_password ? "Hide" : "Show", sz.body, UI_REGULAR, UI_CENTER, 0x33, 1);
    if (*wifi_note) ui_text((struct ui_box){ M, SECRET.y + SECRET.h + 16, UI_W - 2 * M, 56 }, wifi_note, sz.caption, UI_REGULAR, UI_LEFT, 0x33, 1);
    draw_keys("Join");
    typed_bottom = SECRET.y + SECRET.h + 88; /* the field and the note under it */
}

/* A step's two arrows, one back and one on, with the value between them. */
static struct ui_box step_back(struct ui_box r) { return (struct ui_box){ UI_W - M - 400, r.y, 112, r.h }; }
static struct ui_box step_on(struct ui_box r) { return (struct ui_box){ UI_W - M - 112, r.y, 112, r.h }; }

static void draw_settings(void)
{
    struct entry e[18];
    size_t n = settings_entries(e);
    draw_title(settings_page == CHOICE_PAGE ? choice_title : page_titles[settings_page], page_parent(), nullptr);
    if (settings_page == JOIN_PAGE) { draw_join(); return; }
    for (size_t i = 0; i < n; ++i) {
        struct ui_box b = entry_box(e, n, i);
        if (is_switch(e[i].act)) { draw_row(b, nullptr, nullptr, e[i].name, nullptr, nullptr, false); draw_switch(b, e[i].value[1] == 'n'); continue; }
        if (e[i].act == NETWORK) {
            struct ui_box text = b; /* the lock stands in its own column */
            if (nets[e[i].arg].secured) text.w -= 64;
            draw_row(text, nullptr, nullptr, e[i].name, nullptr, e[i].value, false);
            if (nets[e[i].arg].secured) ui_text((struct ui_box){ UI_W - M - 56, b.y, 56, b.h }, UI_LOCK, sz.small, UI_ICON, UI_RIGHT, 0x55, 1);
            continue;
        }
        if (e[i].act == PICK) { /* the one in use is checked, in a column of its own */
            draw_row((struct ui_box){ b.x, b.y, b.w - 72, b.h }, nullptr, nullptr, e[i].name, nullptr, nullptr, false);
            if (*e[i].value) ui_text((struct ui_box){ UI_W - M - 72, b.y, 72, b.h }, UI_CHECK, sz.icon, UI_ICON, UI_RIGHT, 0, 1);
            continue;
        }
        if (is_step(e[i].act)) {
            struct ui_box back = step_back(b), on = step_on(b);
            draw_row((struct ui_box){ b.x, b.y, back.x, b.h }, e[i].icon, nullptr, e[i].name, nullptr, nullptr, false);
            ui_text(back, UI_BACK, sz.small, UI_ICON, UI_LEFT, 0, 1);
            ui_text((struct ui_box){ back.x + back.w, b.y, on.x - back.x - back.w, b.h }, e[i].value, sz.body, UI_REGULAR, UI_CENTER, 0x33, 1);
            ui_text(on, UI_NEXT, sz.small, UI_ICON, UI_RIGHT, 0, 1);
            continue;
        }
        if (e[i].act != SECTION) draw_row(b, e[i].icon, nullptr, e[i].name, nullptr, e[i].value, leads_on(e[i].act) || is_choice(e[i].act));
        else ui_text((struct ui_box){ M, b.y + b.h - 44, 600, 44 }, e[i].name, sz.caption, UI_BOLD, UI_LEFT, 0x55, 1);
    }
}

/* The light's slider, at a level; while a finger moves it, black and white only, which the panel shows at once. */
static void draw_slider(int level, bool moving)
{
    int mid = SLIDER.y + SLIDER.h / 2, knob = SLIDER.x + 24 + (level < 0 ? 0 : level) * (SLIDER.w - 48) / EREADEROS_LIGHT_MAX;
    ui_fill(SLIDER, 255);
    if (moving) ui_fill((struct ui_box){ SLIDER.x + 24, mid - 1, SLIDER.w - 48, 2 }, 0);
    else ui_round((struct ui_box){ SLIDER.x + 24, mid - 4, SLIDER.w - 48, 8 }, 4, 0xcc);
    ui_round((struct ui_box){ SLIDER.x + 24, mid - 4, knob - SLIDER.x - 24 + 4, 8 }, 4, 0);
    ui_round((struct ui_box){ knob - 22, mid - 22, 44, 44 }, 22, 0);
    ui_round((struct ui_box){ knob - 18, mid - 18, 36, 36 }, 18, 255);
}
static int slider_level(int x)
{
    int level = ((x - SLIDER.x - 24) * EREADEROS_LIGHT_MAX + (SLIDER.w - 48) / 2) / (SLIDER.w - 48);
    return level < 0 ? 0 : level > EREADEROS_LIGHT_MAX ? EREADEROS_LIGHT_MAX : level;
}

/* A finger on the light's slider owns it from the moment it lands: the light follows at once and is
 * remembered when the finger lifts. A slide that goes up or down first is the sheet's own; it, a second
 * finger, a lost touch or the sheet closing meanwhile put the remembered level back. */
static struct { bool on, decided, upright; int kept, shown; } glide;
/* The strip: a press on the bottom bar, owned from its first report, and the place it is over. */
static struct { bool owned, raised, opened; int under; } strip = { .under = -1 }; /* raised: up when it landed; opened: by it */
/* A slide that will not end as it began (a prompt over quick controls, a sleep, the shell stopping) leaves the light as kept. */
static void glide_stop(void)
{
    if (glide.on) glide.on = false, (void)ereaderos_light_show(setting("frontlight", glide.kept));
}

/* Quick controls hang from the status bar, as on a Kindle: round toggles for
 * night mode, the sleep timer, sleep now and settings, then the light. */
static void draw_sheet(void)
{
    static const char *const icons[] = { UI_WIFI, UI_MOON, UI_TIMER, UI_ASLEEP, UI_GEAR };
    char names[5][24] = { "Wi-Fi", "Night mode", "", "Sleep now", "Settings" };
    snprintf(names[2], sizeof names[2], "%u min", (unsigned)setting("idle_minutes", 10));
    if (!setting("idle_minutes", 10)) snprintf(names[2], sizeof names[2], "No sleep");
    ui_fill(SHEET, 255);
    ui_fill((struct ui_box){ 0, SHEET.y + SHEET.h - 2, UI_W, 2 }, 0x99);
    ui_text(DIMMER, UI_SUN_DIM, sz.icon, UI_ICON, UI_CENTER, 0x33, 1);
    ui_text(BRIGHTER, UI_SUN, sz.icon, UI_ICON, UI_CENTER, 0, 1);
    draw_slider(ereaderos_light_get(), false);
    for (int i = 0; i < 5; ++i) {
        struct ui_box b = toggle_box(i), f = toggle_face(i);
        int c = control_at(i);
        bool on = (c == 0 && wifi_on()) || (c == 1 && night_shown);
        ui_round(f, f.w / 2, on ? 0 : 0xcc);
        if (!on) ui_round((struct ui_box){ f.x + 2, f.y + 2, f.w - 4, f.h - 4 }, f.w / 2 - 2, 255);
        ui_text(f, icons[c], sz.icon, UI_ICON, UI_CENTER, on ? 255 : 0, 1);
        ui_text((struct ui_box){ b.x, f.y + f.h + 8, b.w, 48 }, names[c], sz.caption, UI_REGULAR, UI_CENTER, 0x22, 1);
    }
    ui_text(HANDLE, UI_UP, sz.small, UI_ICON, UI_CENTER, 0x88, 1);
}

constexpr size_t NOTES_SHOWN = 4;

/* How many rows a panel shows at once: all of them, or a page above the pager. */
static size_t panel_rows(size_t n)
{
    size_t room = (size_t)((NAV - 16 - BAR - HEAD) / sz.row);
    return n <= room ? n : (size_t)((NAV - FOOT - BAR - HEAD) / sz.row);
}
static const char block_ids[] = "crwqnfka", *const block_names[] = { "Continue reading", "Recent books", "This week", "From your highlights",
                                                                     "New books", "Nearly finished", "Collections", "Apps" };
static struct ui_box arrange_row(size_t i)
{
    int h = (NAV - 16 - BAR - HEAD) / (int)strlen(layouts[BLOCKS].now);
    if (h > sz.row) h = sz.row;
    return (struct ui_box){ 0, BAR + HEAD + (int)i * h, UI_W, h };
}
/* A picture of the screen with each kind of bottom bar. */
static struct ui_box line_card(int i) /* two above, the third centered below; one size whatever the bar */
{
    int w = (UI_W - 2 * M - 40) / 2, h = (UI_H - 128 - BAR - HEAD - 24) / 2;
    return (struct ui_box){ i < 2 ? M + i * (w + 40) : (UI_W - w) / 2, BAR + HEAD + i / 2 * h, w, h };
}
static void draw_line_card(struct ui_box c, enum line style)
{
    int h = c.h - 88, w = h * 3 / 4, x = c.x + (c.w - w) / 2, foot = c.y + h - (style < STRIP ? 44 : 28), side = 20;
    ui_round((struct ui_box){ x, c.y, w, h }, CARD_RADIUS, style == line ? 0 : 0xaa);
    int edge = style == line ? 5 : 2;
    ui_round((struct ui_box){ x + edge, c.y + edge, w - 2 * edge, h - 2 * edge }, CARD_RADIUS - edge, 255);
    if (*current.path) draw_cover((struct ui_box){ x + side, c.y + side, w / 3, w * 4 / 9 }, current.path, "");
    else ui_round((struct ui_box){ x + side, c.y + side, w / 3, w * 4 / 9 }, 6, 0xaa);
    for (int i = 0; i < 3; ++i) ui_round((struct ui_box){ x + side + w / 3 + 14, c.y + side + 8 + i * 26, w / 2 - 20 * i - 20, 8 }, 4, i ? 0xcc : 0x88);
    for (int i = 0; i < 4; ++i) ui_round((struct ui_box){ x + side + i * (w - 2 * side + 8) / 4, c.y + side + w * 4 / 9 + 24, (w - 2 * side) / 4 - 8, w / 3 - 10 }, 5, 0xcc);
    bool middle = middle_chosen();
    for (int i = -1; i <= TABS && style < STRIP; ++i) { /* search, five places and the book, where the reader put it: the bar as it is */
        int sw = (w - 2 * side) / (TABS + 2), sx = x + side + (i + 1) * sw;
        if (i < 0) { ui_frame((struct ui_box){ sx + sw / 2 - 11, foot + 3, 22, 22 }, 3, 11, 0x77); continue; } /* a ring for the search mark */
        if (i == TABS && middle) continue; /* the book is Home */
        if (i == (middle ? 2 : TABS)) {
            if (*current.path) draw_cover((struct ui_box){ sx + sw / 2 - 10, foot, 20, 28 }, current.path, "");
            else ui_round((struct ui_box){ sx + sw / 2 - 10, foot, 20, 28 }, 3, 0x88);
            continue;
        }
        bool home = i == 2;
        if (style == WORDS) ui_round((struct ui_box){ sx + 6, foot + 12, sw - 12, 8 }, 4, home ? 0 : 0xaa);
        else {
            ui_frame((struct ui_box){ sx + sw / 2 - 10, foot - 4, 20, 20 }, 3, 6, home ? 0 : 0xaa);
            ui_round((struct ui_box){ sx + 6, foot + 22, sw - 12, 6 }, 3, home ? 0 : 0xcc); /* its name */
        }
    }
    if (style == STRIP) ui_round((struct ui_box){ x + w / 2 - 34, foot + 14, 68, 6 }, 3, 0x77);
    ui_text((struct ui_box){ c.x, c.y + h + 8, c.w, 64 }, line_names[style], sz.body, style == line ? UI_BOLD : UI_REGULAR, UI_CENTER, style == line ? 0 : 0x55, 1);
}

static size_t panel_pages(size_t n) { size_t rows = panel_rows(n); return rows ? (n + rows - 1) / rows : 1; } /* nothing to list is one empty page */
static struct ui_box panel_row(size_t i) { return (struct ui_box){ 0, BAR + HEAD + (int)i * sz.row, UI_W, sz.row }; }

/* ---- The time zone, by city; and the first start, which sets the clock, Wi-Fi, and says how books come in. ---- */
static unsigned setup_step;
/* First the part of the world, then its cities: no more than a few pages either way. */
static int zone_region = -1;
static size_t region_cities(int r, int out[CITIES])
{
    size_t n = 0;
    for (int i = 0; i < CITIES; ++i) if (cities[i].region == r) out[n++] = i;
    return n;
}
static void zone_open(void) { panel = PICK_ZONE, zone_region = -1, panel_page = 0; }
static void draw_zone(void)
{
    int now = city_now(), list[CITIES];
    if (zone_region < 0) {
        draw_title("Time zone", setup_on ? "Welcome" : "Date and time", nullptr);
        for (int r = 0; r < REGIONS; ++r) {
            struct ui_box b = panel_row((size_t)r);
            draw_row((struct ui_box){ b.x, b.y, b.w - 72, b.h }, nullptr, nullptr, regions[r], now >= 0 && cities[now].region == r ? cities[now].name : nullptr, nullptr, false);
            if (now >= 0 && cities[now].region == r) ui_text((struct ui_box){ UI_W - M - 72, b.y, 72, b.h }, UI_CHECK, sz.icon, UI_ICON, UI_RIGHT, 0, 1);
        }
        return;
    }
    size_t n = region_cities(zone_region, list), shown = panel_rows(n);
    draw_title(regions[zone_region], "Time zone", nullptr);
    for (size_t k = 0; k < shown && panel_page * shown + k < n; ++k) {
        int i = list[panel_page * shown + k];
        struct ui_box b = panel_row(k);
        char off[16];
        city_offset(i, off);
        draw_row((struct ui_box){ b.x, b.y, b.w - 72 - 220, b.h }, nullptr, nullptr, cities[i].name, nullptr, nullptr, false);
        ui_text((struct ui_box){ UI_W - M - 72 - 220, b.y, 200, b.h }, off, sz.caption, UI_REGULAR, UI_RIGHT, 0x55, 1);
        if (i == now) ui_text((struct ui_box){ UI_W - M - 72, b.y, 72, b.h }, UI_CHECK, sz.icon, UI_ICON, UI_RIGHT, 0, 1);
    }
    draw_pages(panel_page, panel_pages(n));
}
/* A new Kindle starts here once: a Kindle set up before (its clock or Wi-Fi already kept) never does. */
static void setup_check(void)
{
    char v[16];
    if (!ereaderos_config_get("setup", v, sizeof v)) return;
    if (!ereaderos_config_get("zone", v, sizeof v) || !ereaderos_config_get("utc_minutes", v, sizeof v) || !ereaderos_config_get("wifi", v, sizeof v)) {
        (void)ereaderos_config_set("setup", "1");
        return;
    }
    setup_on = true, setup_step = 0, panel = SETUP;
}
static struct ui_box setup_row(void) { return (struct ui_box){ 0, BAR + HEAD + 360, UI_W, sz.row }; }
static void draw_setup(void)
{
    static const char *const titles[] = { "Welcome", "Wi-Fi", "Books" };
    draw_title(titles[setup_step], setup_step ? titles[setup_step - 1] : "", setup_step < 2 ? "Next" : "Start"); /* "": a bar with no way back */
    int y = BAR + HEAD + 48;
    char value[48];
    if (setup_step == 0) {
        ui_text((struct ui_box){ M, y, UI_W - 2 * M, sz.display * 3 }, "Welcome to ereaderOS", sz.display, UI_BOLD, UI_LEFT, 0, 2);
        ui_text((struct ui_box){ M, y + 200, UI_W - 2 * M, sz.body * 3 }, "Set the clock to where you are.", sz.body, UI_REGULAR, UI_LEFT, 0x33, 2);
        zone_text(value);
        draw_row(setup_row(), UI_CLOCK, nullptr, "Time zone", city_now() >= 0 ? value : "Choose", nullptr, true);
    } else if (setup_step == 1) {
        ui_text((struct ui_box){ M, y, UI_W - 2 * M, sz.display * 3 }, "Connect to Wi-Fi", sz.display, UI_BOLD, UI_LEFT, 0, 2);
        ui_text((struct ui_box){ M, y + 200, UI_W - 2 * M, sz.body * 3 }, "For free books in Discover and for updates. You can do this later.", sz.body, UI_REGULAR, UI_LEFT, 0x33, 3);
        draw_row(setup_row(), UI_WIFI, nullptr, "Wi-Fi", !wifi_on() ? "Off" : *wifi_ssid ? wifi_ssid : "Choose", nullptr, true);
    } else {
        static const char *const ways[][3] = {
            { UI_RECEIVE, "LocalSend", "From a phone or computer on the same Wi-Fi" },
            { UI_FOLDER, "USB cable", "Copy books into the documents folder" },
            { UI_DISCOVER, "Discover", "Free books from Standard Ebooks and Project Gutenberg" },
        };
        ui_text((struct ui_box){ M, y, UI_W - 2 * M, sz.display * 3 }, "Add your books", sz.display, UI_BOLD, UI_LEFT, 0, 2);
        for (int i = 0; i < 3; ++i) {
            int ry = y + 200 + i * (sz.row + 40);
            ui_text((struct ui_box){ M, ry, 72, sz.row }, ways[i][0], sz.icon, UI_ICON, UI_LEFT, 0, 1);
            ui_text((struct ui_box){ M + 96, ry + 8, UI_W - 2 * M - 96, sz.body * 3 / 2 }, ways[i][1], sz.body, UI_BOLD, UI_LEFT, 0, 1);
            ui_text((struct ui_box){ M + 96, ry + 8 + sz.body * 3 / 2, UI_W - 2 * M - 96, sz.caption * 3 }, ways[i][2], sz.caption, UI_REGULAR, UI_LEFT, 0x55, 2);
        }
    }
}
/* ---- The PIN: asked at a wake and at a start while it is set; chosen, changed and turned off in Sleep.
 * Wrong five times, it waits, longer each time. One pad for all of it. ---- */
enum pin_ask : uint8_t { PIN_UNLOCK, PIN_NEW, PIN_AGAIN, PIN_OFF, PIN_OLD };
static struct { enum pin_ask ask; char typed[9], first[9], note[64]; int wrong; time_t wait_until; char resume[4096]; } pin;
static bool page_unseen; /* the book that comes back after the PIN draws its own page */
static void pin_open(enum pin_ask ask) { panel = PIN_PAD, pin.ask = ask, *pin.typed = *pin.note = '\0'; }
static void lock_now(const char *resume) /* the PIN first; a book being read comes back after it */
{
    if (!ereaderos_pin_set()) { (void)unlink(EREADEROS_LOCKED); return; }
    pin_open(PIN_UNLOCK), dialog = NO_DIALOG, sheet = false, details = -1, searching = false;
    snprintf(pin.resume, sizeof pin.resume, "%s", resume ? resume : "");
}
static struct ui_box pin_key(int k) /* 1 to 9, then OK, 0 and erase */
{
    int w = 240, h = 150, x0 = (UI_W - 3 * w - 2 * 40) / 2, y0 = 560;
    return (struct ui_box){ x0 + k % 3 * (w + 40), y0 + k / 3 * (h + 32), w, h };
}
static void draw_pin(void)
{
    static const char *const asks[] = { "Enter your PIN", "Choose a PIN", "Enter it again", "Enter your PIN", "Enter your PIN" };
    draw_title(pin.ask == PIN_UNLOCK ? "Locked" : "PIN", pin.ask == PIN_UNLOCK ? "" : "Sleep", nullptr);
    if (pin.ask == PIN_UNLOCK) ui_text((struct ui_box){ 0, BAR + HEAD + 40, UI_W, 120 }, UI_LOCK, sz.large, UI_ICON, UI_CENTER, 0x33, 1);
    ui_text((struct ui_box){ M, BAR + HEAD + 180, UI_W - 2 * M, 72 }, asks[pin.ask], sz.title, UI_BOLD, UI_CENTER, 0, 1);
    int n = (int)strlen(pin.typed), dots = n > 4 ? n : 4;
    for (int i = 0; i < dots; ++i) { /* a ring for each place, filled as it is typed */
        struct ui_box d = { UI_W / 2 - dots * 36 + i * 72 + 12, BAR + HEAD + 300, 48, 48 };
        if (i < n) ui_round(d, 24, 0); else ui_frame(d, 3, 24, 0x77);
    }
    time_t now = time(nullptr);
    char note[64];
    if (pin.wait_until > now) snprintf(note, sizeof note, "Try again in %lld s", (long long)(pin.wait_until - now));
    else snprintf(note, sizeof note, "%s", *pin.note ? pin.note : pin.ask == PIN_NEW ? "4 to 8 digits" : "");
    ui_text((struct ui_box){ M, BAR + HEAD + 380, UI_W - 2 * M, 56 }, note, sz.caption, UI_REGULAR, UI_CENTER, 0x33, 1);
    static const char *const labels[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "OK", "0", UI_ERASE };
    for (int k = 0; k < 12; ++k) {
        struct ui_box b = pin_key(k);
        ui_frame(b, 2, b.h / 2, 0xaa);
        ui_text(b, labels[k], k == 11 ? sz.icon : sz.headline, k == 11 ? UI_ICON : k == 9 ? UI_BOLD : UI_REGULAR, UI_CENTER, 0, 1);
    }
    if (pin.ask == PIN_UNLOCK)
        ui_text((struct ui_box){ M, pin_key(11).y + pin_key(11).h + 40, UI_W - 2 * M, 80 }, "Forgot it? Over USB, delete the pin line in ereaderos/config.",
                sz.caption, UI_REGULAR, UI_CENTER, 0x55, 2);
}

static void draw_discover(void);
static void draw_panel(void)
{
    if (panel == PIN_PAD) { draw_pin(); return; }
    if (panel == DISCOVER) { draw_discover(); return; }
    if (panel == PICK_ZONE) { draw_zone(); return; }
    if (panel == SETUP) { draw_setup(); return; }
    if (panel == NAME_COLLECTION) {
        /* Back leaves it unsaved; Create makes it. One control each. */
        draw_title("New collection", details >= 0 ? "Collections" : "Show", nullptr);
        struct ui_box field = FIELD;
        ui_round(field, RADIUS, 0xee), typed_bottom = field.y + field.h;
        ui_text((struct ui_box){ field.x + 24, field.y, field.w - 48, field.h }, *new_name ? new_name : details < 0 && !*coll_scope ? "Name, or fiction/sea stories to nest it" : "Collection name", sz.body, UI_REGULAR, UI_LEFT, *new_name ? 0 : 0x77, 1);
        if (*panel_note) ui_text((struct ui_box){ M, field.y + field.h + 16, UI_W - 2 * M, 56 }, panel_note, sz.caption, UI_REGULAR, UI_LEFT, 0x33, 1), typed_bottom += 72;
        draw_keys("Create");
        return;
    }
    if (panel == NOTES) {
        const struct note *notes;
        size_t n = notes_list(&notes), all = (n + NOTES_SHOWN - 1) / NOTES_SHOWN;
        draw_title("Notes", notes_from_home ? "Home" : "Book", n ? "Save" : nullptr);
        if (*panel_note) ui_text((struct ui_box){ M, BAR, UI_W - 2 * M, 40 }, panel_note, sz.caption, UI_REGULAR, UI_RIGHT, 0x55, 1); /* inside the page, which clears it */
        int h = (NAV - FOOT - BAR - HEAD - 16) / (int)NOTES_SHOWN;
        for (size_t i = panel_page * NOTES_SHOWN; i < n && i < (panel_page + 1) * NOTES_SHOWN; ++i) {
            int y = BAR + HEAD + 16 + (int)(i % NOTES_SHOWN) * h, lines = *notes[i].note ? 2 : 3;
            char where[160];
            ui_fill((struct ui_box){ M, y + 8, 6, h - 72 }, 0x99);
            struct ui_box text = ui_text((struct ui_box){ M + 28, y, UI_W - 2 * M - 28, h - 56 }, notes[i].text, sz.body, UI_REGULAR, UI_LEFT, 0, lines);
            if (*notes[i].note) ui_text((struct ui_box){ M + 28, text.y + text.h + 4, UI_W - 2 * M - 28, 56 }, notes[i].note, sz.caption, UI_BOLD, UI_LEFT, 0x22, 1);
            snprintf(where, sizeof where, "%s%sPage %d", notes[i].chapter, *notes[i].chapter ? ", " : "", notes[i].page);
            ui_text((struct ui_box){ M + 28, y + h - 60, UI_W - 2 * M - 28, 44 }, where, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
        }
        draw_pages(panel_page, all);
        return;
    }
    if (panel == LINE_STYLE) {
        draw_title("Bottom bar", "Personalize", nullptr);
        for (int i = 0; i < LINES; ++i) draw_line_card(line_card(i), (enum line)i);
        return;
    }
    if (panel == ARRANGE) {
        draw_title("Arrange Home", tab == HOME ? "Home" : "Personalize", "Reset");
        for (size_t i = 0; layouts[BLOCKS].now[i]; ++i) {
            struct ui_box b = arrange_row(i);
            draw_row(b, UI_GRIP, nullptr, block_names[strchr(block_ids, tolower(layouts[BLOCKS].now[i])) - block_ids], nullptr, nullptr, false);
            draw_switch(b, islower((unsigned char)layouts[BLOCKS].now[i]));
        }
        return;
    }
    if (panel == PICK_ORDER) { /* the orders, the one in use checked, as the shelves beside it */
        draw_title("Sort", "Library", nullptr);
        for (size_t i = 0; i < 3; ++i) {
            struct ui_box b = panel_row(i);
            draw_row((struct ui_box){ b.x, b.y, b.w - 72, b.h }, nullptr, nullptr, order_names[i], nullptr, nullptr, false);
            if (order == (enum order)i) ui_text((struct ui_box){ UI_W - M - 72, b.y, 72, b.h }, UI_CHECK, sz.icon, UI_ICON, UI_RIGHT, 0, 1);
        }
        return;
    }
    bool shelves = panel == PICK_SHELF;
    size_t rows[256], fixed = shelves && !*coll_scope ? COLLECTION : 0;
    size_t listed = shelves ? coll_rows(rows, 256) : collections_count(), n = fixed + listed + 1;
    for (size_t i = 0; !shelves && i < listed; ++i) rows[i] = i;
    char inside[160];
    if (*coll_scope) snprintf(inside, sizeof inside, "All in %s", coll_leaf(rows[0]));
    draw_title(!shelves ? "Collections" : *coll_scope ? coll_leaf(rows[0]) : "Show", !shelves ? "Book" : *coll_scope ? "Back" : "Library", nullptr);
    size_t shown = panel_rows(n);
    for (size_t k = 0; k < shown && panel_page * shown + k < n; ++k) {
        size_t i = panel_page * shown + k;
        struct ui_box b = panel_row(k);
        bool collection = i >= fixed && i + 1 < n, last = i + 1 == n, all = collection && *coll_scope && i == fixed;
        size_t c = collection ? rows[i - fixed] : 0;
        bool opens = shelves && collection && !all && coll_nested(c); /* it holds collections: its own page */
        char count[16] = "";
        if (collection && shelves && !opens && !all) snprintf(count, sizeof count, "%zu", collections_size(c));
        else if (all) { /* its books and its collections' books, each once */
            size_t books = 0;
            for (uint32_t j = 0; j < list.count; ++j) books += in_shelf_collection(c, at(list.items[j].path));
            snprintf(count, sizeof count, "%zu", books);
        }
        bool on = shelves ? (collection ? !opens && shelf == COLLECTION && !strcmp(shelf_name, collections_key(c)) : i < fixed && shelf == (enum shelf)i)
                          : collection && collections_has(c, at(list.items[details].path));
        /* A mark stands in its own column, so no name runs under it. */
        struct ui_box text = b;
        if (on) text.w -= 72;
        draw_row(text, nullptr, nullptr, last ? "New collection" : all ? inside : collection ? (shelves ? coll_leaf(c) : collections_name(c)) : shelf_names[i], nullptr,
                 shelves ? count : nullptr, last || opens);
        if (on) ui_text((struct ui_box){ UI_W - M - 72, b.y, 72, b.h }, UI_CHECK, sz.icon, UI_ICON, UI_RIGHT, 0, 1);
    }
    draw_pages(panel_page, panel_pages(n));
}

/* A question before anything that cannot be undone. */
static void draw_dialog(void)
{
    static const char *const titles[] = { "", "Restart ereaderOS?", "Power off?", "Delete this book?", "Forget this network?",
                                          "Receive books?", "Return to Kindle software?", "Delete this collection?",
                                          "Restore settings?", "Reset settings?", "Erase everything?", "Remove this dictionary?" },
        *const notes[] = { "", "Your reading position is saved.", "Press the power button to turn it on again.",
                           "Its notes, highlights and reading position go with it.", "You will need its password to join it again.",
                           receive_note, "ereaderOS stays installed. Open KUAL to come back.", "Its books stay in the library.",
                           "The saved settings replace the ones in use, then ereaderOS restarts.",
                           "Books, notes and reading positions stay. Then ereaderOS restarts.",
                           "Every book, note, setting and app goes. ereaderOS itself stays.", "It can be downloaded again here." },
        *const verbs[] = { "", "Restart", "Power off", "Delete", "Forget", "Accept", "Return", "Delete", "Restore", "Reset", "Erase", "Remove" };
    ui_round(DIALOG, CARD_RADIUS, 0x88);
    ui_round((struct ui_box){ DIALOG.x + 2, DIALOG.y + 2, DIALOG.w - 4, DIALOG.h - 4 }, CARD_RADIUS - 2, 255);
    ui_text((struct ui_box){ DIALOG.x + 40, DIALOG.y + 40, DIALOG.w - 80, 64 }, titles[dialog], sz.title, UI_BOLD, UI_CENTER, 0, 1);
    ui_text((struct ui_box){ DIALOG.x + 40, DIALOG.y + 112, DIALOG.w - 80, 144 }, notes[dialog], sz.body, UI_REGULAR, UI_CENTER, 0x55, 2);
    ui_fill((struct ui_box){ DIALOG.x + 2, CANCEL.y, DIALOG.w - 4, 1 }, 0xcc);
    ui_fill((struct ui_box){ CONFIRM.x, CANCEL.y + 24, 1, CANCEL.h - 48 }, 0xcc);
    ui_text(CANCEL, dialog == ASK_RECEIVE ? "Decline" : "Cancel", sz.body, UI_REGULAR, UI_CENTER, 0x33, 1);
    ui_text(CONFIRM, verbs[dialog], sz.body, UI_BOLD, UI_CENTER, 0, 1);
}

/* The previous system runs again after an update could not start. */
static void draw_recovery(void)
{
    ui_fill(SCREEN, 255);
    ui_text((struct ui_box){ 0, 160, UI_W, 80 }, "ereaderOS", sz.headline, UI_REGULAR, UI_CENTER, 0x33, 1);
    ui_text((struct ui_box){ 0, 360, UI_W, 200 }, UI_CHECK, 160, UI_ICON, UI_CENTER, 0x22, 1);
    ui_text((struct ui_box){ M, 620, UI_W - 2 * M, 80 }, "Previous system restored", sz.headline, UI_REGULAR, UI_CENTER, 0, 1);
    ui_text((struct ui_box){ 136, 720, UI_W - 272, 160 }, "The last update could not start. The previous working version is ready.",
            sz.body, UI_REGULAR, UI_CENTER, 0x55, 3);
    ui_round(GO_HOME, RADIUS, 0x55);
    ui_round((struct ui_box){ GO_HOME.x + 3, GO_HOME.y + 3, GO_HOME.w - 6, GO_HOME.h - 6 }, RADIUS - 3, 255);
    ui_text(GO_HOME, "Continue to Home", sz.body, UI_REGULAR, UI_CENTER, 0, 1);
    char why[192];
    snprintf(why, sizeof why, "Update %s did not run steadily, so the Kindle started the version it ran before. "
             "Books, notes and settings are unchanged.", recovered);
    if (recovery_details) ui_text((struct ui_box){ 136, WHY.y + WHY.h, UI_W - 272, 160 }, why, sz.caption, UI_REGULAR, UI_CENTER, 0x55, 4);
    else ui_text(WHY, "Details", sz.body, UI_REGULAR, UI_CENTER, 0x33, 1);
}

/* A page that replaces another flashes, so nothing of the old one stays on the
 * panel; a change within a page does not, until the sixth. */
static bool hushed; /* drawn, not shown: the screen's own picture is already up */
static void show(struct ui_box area, bool turned)
{
    if (hushed) return;
    /* The bottom bar's words change quietly, beside the page's own refresh. */
    int top = dock ? DOCK.y : NAV;
    if (area.y > 0 && area.y + area.h > NAV && !typing()) (void)ui_show((struct ui_box){ 0, top, UI_W, UI_H - top }, UI_SETTLE), area.h = top - area.y;
    (void)ui_show(area, turned || ++refreshes % 6 == 0 ? UI_FLASH : UI_CLEAN);
}

/* Draws the body, then the bars the area reaches, and refreshes the area. */
static void draw(struct ui_box area)
{
    if (*recovered) { draw_recovery(); (void)ui_show(SCREEN, area.h == UI_H ? UI_FLASH : UI_CLEAN); return; }
    static size_t was[16];
    const size_t now[] = { home_top, sheet, tab, settings_page, dialog, searching, stats_open, grid, shelf, order, page, (size_t)details, strlen(folder), panel, panel_page, app_page };
    bool turned = memcmp(was, now, sizeof now);
    if (was[1] != sheet) area = (struct ui_box){ 0, 0, UI_W, area.y + area.h };  /* the status bar's arrow turns */
    memcpy(was, now, sizeof now);
    ui_fill(BELOW, 255);
    if (panel) draw_panel();
    else if (stats_open) draw_stats();
    else if (details >= 0) draw_details();
    else if (tab == HOME) draw_home();
    else if (tab == LIBRARY_TAB) draw_library();
    else if (tab == FILES) draw_files();
    else if (tab == APPS) draw_apps();
    else draw_settings();
    if (sheet) draw_sheet();
    if (dialog) draw_dialog();
    if (area.y < BAR) draw_status();
    if (!typing() && !*recovered) draw_nav();
    show(area, turned || area.h == UI_H);
}

/* Reads settings, apps and KOReader's history, then the books or a folder. */
static void refine_for_tab(void);
static void watch_current(void);
static void load(void);
/* Back from a search: the place it began on, with the books it showed there. */
static void end_search(void)
{
    searching = false, details = -1, panel = NO_PANEL; /* a book page opened from the results closes with them */
    tab = search_from.tab, shelf = search_from.shelf, settings_page = search_from.settings;
    memcpy(shelf_name, search_from.name, sizeof shelf_name), memcpy(folder, search_from.folder, sizeof folder);
    load();
    page = search_from.page < pages() ? search_from.page : 0;
}
static void load(void)
{
    if (!*folder) memcpy(folder, LIBRARY, sizeof LIBRARY);
    apply_settings();
    if (tab != FILES && !books_stale) { refine_for_tab(); return; }
    load_apps();
    collections_load();
    if (history.size) munmap((void *)history.text, history.size);
    history.size = 0;
    int fd = open(KO_HOME "/history.lua", O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd >= 0 && !fstat(fd, &st) && st.st_size > 0) {
        const char *m = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) { history.text = m; history.size = (size_t)st.st_size; }
    }
    if (fd >= 0) close(fd);
    if (tab == FILES) scan_folder(); else scan_books();
    books_stale = tab == FILES;
    stats_stale = true;
    if (*current.path && access(current.path, F_OK)) *current.path = '\0', current.opened = false; /* its book is gone: so is its shortcut */
    watch_current();
    refine_for_tab();
}

/* The current book's own folder is watched too, however deep, so its shortcut goes the moment the book
 * does, on whatever page is up. The library's root has its own watch, which this never replaces. */
static void watch_current(void)
{
    static char dir[4096];
    char now[4096];
    snprintf(now, sizeof now, "%s", current.path);
    char *slash = strrchr(now, '/');
    if (slash) *slash = '\0'; else *now = '\0';
    if (!strcmp(now, dir)) return;
    while (current_watched) (void)inotify_rm_watch(library_watch, current_watches[--current_watched]);
    snprintf(dir, sizeof dir, "%s", now);
    /* A folder renamed anywhere above the book takes it away too: each one up to the library is watched, and
     * for itself being moved or deleted as well as for what leaves it. */
    for (char up[4096]; *now && strcmp(now, LIBRARY) && library_watch >= 0 && current_watched < 8
                        && (!current_watched || !strncmp(now, LIBRARY "/", sizeof LIBRARY));) { /* above its own folder, only inside the library */
        snprintf(up, sizeof up, "%s", now);
        int wd = inotify_add_watch(library_watch, up, IN_DELETE | IN_MOVED_FROM | IN_MOVE_SELF | IN_DELETE_SELF);
        if (wd >= 0) current_watches[current_watched++] = wd;
        char *cut = strrchr(now, '/');
        if (!cut) break;
        *cut = '\0';
    }
}

static void refine_for_tab(void)
{
    enum shelf saved = shelf;
    enum order kept = order;
    if (tab != HOME) { refine(); return; }
    shelf = ALL, order = BY_RECENT;
    refine();
    shelf = saved, order = kept;
}

/* Input */

/* A tap or a hold acknowledged at once: a rounded border inside the target, in
 * the fast black and white mode. A target that spans the screen keeps the
 * margins. A hold does what a tap does wherever it has no meaning of its own,
 * so no control ignores a long press; those with one check for it first. */
static bool press_shape(struct ui_touch t, struct ui_box hit, struct ui_box shape, int radius)
{
    if ((t.gesture != UI_TAP && t.gesture != UI_HOLD) || !ui_inside(hit, t.x, t.y)) return false;
    if (shape.w == UI_W) shape = (struct ui_box){ M / 2, shape.y + 4, UI_W - M, shape.h - 8 };
    ui_frame(shape, 4, radius, 0);
    (void)ui_show(shape, UI_FAST);
    return true;
}

static bool press(struct ui_touch t, struct ui_box b) { return press_shape(t, b, b, RADIUS); }
/* An icon or short label: a tile just around it. */
static bool press_icon(struct ui_touch t, struct ui_box b) { return press_shape(t, b, shrink(b, 12, 16), RADIUS); }
/* A cover: an outline that follows its rounded corners. */
static bool press_cover(struct ui_touch t, struct ui_box hit, int x, int y, int w, int h)
{
    return press_shape(t, hit, (struct ui_box){ x - 8, y - 8, w + 16, h + 16 }, RADIUS);
}

static bool hold(struct ui_touch t, struct ui_box b) { return t.gesture == UI_HOLD && press(t, b); }
static bool hold_cover(struct ui_touch t, struct ui_box hit, int x, int y, int w, int h)
{
    return t.gesture == UI_HOLD && press_cover(t, hit, x, y, w, h);
}

/* An action that takes seconds says so where the pull-down handle sits. */
static void busy(const char *what)
{
    struct ui_box b = { UI_W / 2 - 150, 0, 300, BAR };
    ui_fill(b, 255);
    ui_text(b, what, sz.caption, UI_BOLD, UI_CENTER, 0, 1);
    (void)ui_show(b, UI_FAST);
}

static void open_path(const char *path, uint8_t format, const struct app *a)
{
    if (!a) a = app_for(formats[format].mime);
    if (!a) return;
    if (access(path, F_OK)) { /* gone since it was listed, from a folder no watch sees: its shortcut and row go */
        if (!strcmp(path, current.path)) *current.path = '\0', current.opened = false;
        books_stale = true, dock = false;
        load();
        draw(SCREEN);
        busy("This book is gone");
        return;
    }
    busy("Opening…");
    memset(shelves.page, 0, sizeof shelves.page); /* it leads Home now */
    home_top = home_depth = 0;
    snprintf(session_book.path, sizeof session_book.path, "%s", path);
    session_book.started = time(nullptr);
    clock_gettime(CLOCK_MONOTONIC, &session_book.t0);
    start(a, session_book.path);
}
static void open_book(const struct item *it, const struct app *a) { open_path(at(it->path), it->format, a); }


static int forget(const char *path, const struct stat *, int, struct FTW *) { return remove(path); }


/* Deletes the book and what KOReader keeps for it alone. Two books of one name in one
 * folder (Book.epub, Book.pdf) share Book.sdr: the folder, with the cover, goes with the last.
 * The book goes first: if it cannot, its place and notes stay with it, and false says so. */
static bool delete_book(const struct item *it)
{
    const char *path = at(it->path), *ext = extension(path);
    char sidecar[4128], own[4200];
    snprintf(sidecar, sizeof sidecar, "%.*s.sdr", (int)(ext - path - 1), path);
    ereaderos_warm_end(); /* a warm reader closes first: it would write the book's notes back on closing */
    if (unlink(path) && errno != ENOENT) return false;
    if (!strcmp(path, current.path)) *current.path = '\0';
    const char *name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    for (int old = 0; old < 2; ++old) { /* KOReader's name, and the one it used before: Book.sdr/Book.pdf.lua */
        snprintf(own, sizeof own, "%s/metadata.%s.lua%s", sidecar, ext, old ? ".old" : ""), (void)unlink(own);
        snprintf(own, sizeof own, "%s/%s.lua%s", sidecar, name, old ? ".old" : ""), (void)unlink(own);
    }
    /* The folder stays while another book of this name stands beside it: Book.pdf for Book.epub. */
    char folder_path[4096];
    size_t stem = (size_t)(ext - name - 1);
    snprintf(folder_path, sizeof folder_path, "%.*s", (int)(name - path), path);
    DIR *d = opendir(*folder_path ? folder_path : ".");
    bool others = !d; /* a folder that cannot be read may hold another: its notes stay */
    /* The book storage ignores case: book.pdf shares Book.sdr with Book.epub. */
    errno = 0;
    for (struct dirent *e; d && (e = readdir(d));)
        others |= !strncasecmp(e->d_name, name, stem) && e->d_name[stem] == '.' && strcasecmp(e->d_name, name) && format_of(e->d_name) != FORMATS;
    others |= errno != 0; /* a scan cut short may have missed one */
    if (d) closedir(d);
    if (!others) (void)nftw(sidecar, forget, 8, FTW_DEPTH | FTW_PHYS);
    return true;
}

/* Leaving a book's page: its list shows what changed there. */
static void leave_details(void)
{
    details = -1;
    panel = NO_PANEL;
    if (tab == FILES) load(); else refine_for_tab();
    if (page >= pages()) page = pages() - 1;
}

/* A change KOReader could not save is said, never shown as done. */
static void unsaved(void) { busy("Could not save"); }

/* The open book's facts, as they are now. */
static void details_facts(void)
{
    char path[4096], *slash;
    snprintf(path, sizeof path, "%s", at(list.items[details].path)); /* facts() may move the text it reads */
    slash = strrchr(path, '/');
    facts((size_t)details, path, slash ? slash + 1 : path);
}

static void close_panel(void);
static bool press_back(struct ui_touch t)
{
    struct ui_box b = crumb_bar();
    b.w = BACK.w;
    return press_shape(t, b, (struct ui_box){ M - 24, b.y + 16, 320, b.h - 32 }, RADIUS);
}

/* A swipe in from either edge goes back one level, as on phones: a small
 * arrow at the edge confirms it, then the page it returns to replaces it. */
static bool go_back(bool right)
{
    bool nested = tab == FILES && strcmp(folder, LIBRARY);
    if (!dialog && !sheet && !searching && !panel && details < 0 && settings_page == TOP && !nested && !stats_open) return false;
    struct ui_box cue = { right ? UI_W - 72 : 0, UI_H / 2 - 56, 72, 112 };
    ui_round(cue, RADIUS, 0);
    ui_fill((struct ui_box){ right ? UI_W - RADIUS : 0, cue.y, RADIUS, cue.h }, 0);
    ui_text((struct ui_box){ cue.x + 8, cue.y, 56, cue.h }, UI_BACK, sz.small, UI_ICON, UI_CENTER, 255, 1);
    (void)ui_show(cue, UI_FAST);
    if (dialog == ASK_RECEIVE) answer_receive(false);
    if (dialog) dialog = NO_DIALOG;
    else if (sheet) glide_stop(), sheet = false;
    else if (panel) close_panel();
    else if (details >= 0) leave_details(); /* a book page first: from the results it returns to them */
    else if (searching) end_search();
    else if (stats_open) stats_open = false;
    else if (settings_page != TOP) settings_page = page_up();
    else { *strrchr(folder, '/') = '\0'; page = 0; load(); }
    draw(BELOW);
    return true;
}

/* Holding lifts a block, a tab or a quick control; dragging shows where it
 * would go, and letting go puts it there. A hold that does not move stays one. */
static struct { struct layout *over; struct ui_box box[12], mark; uint8_t place[12]; size_t n, from, to; bool across, moved; } drag;

/* The sender and its files, from the question LocalSend left in /run. */
static void read_receive(void)
{
    char text[1024];
    if (ereaderos_read_file(RECEIVE_ASK, text, sizeof text) <= 0) return;
    char *number = strtok(text, "\n"), *sender = strtok(nullptr, "\n"), *count = strtok(nullptr, "\n"), *first = strtok(nullptr, "\n");
    if (!number || !sender || !count || !first) return;
    receive_question = (unsigned)strtoul(number, nullptr, 10);
    int n = atoi(count);
    if (n == 1) snprintf(receive_note, sizeof receive_note, "%s wants to send %s.", sender, first);
    else snprintf(receive_note, sizeof receive_note, "%s wants to send %d files, starting with %s.", sender, n, first);
    glide_stop();
    strip = (typeof(strip)){ .under = -1 }; /* a release under the question picks nothing */
    drag.over = nullptr, drag.mark = (struct ui_box){}; /* nor finishes a move begun under it */
    sheet = dock = false;
    dialog = ASK_RECEIVE;
    if (touch_input >= 0) ui_input_forget(touch_input); /* a finger already down was aimed at what stood here before: it answers nothing */
}

static void on_dialog(struct ui_touch t)
{
    char reply[64];
    if (dialog == ASK_RECEIVE) {
        bool yes = press_icon(t, CONFIRM);
        if (!yes && !press_icon(t, CANCEL)) return;
        answer_receive(yes);
        dialog = NO_DIALOG;
        draw(BELOW);
        return;
    }
    if (press_icon(t, CONFIRM)) {
        if (dialog == ASK_DELETE && !delete_book(&list.items[details])) { dialog = NO_DIALOG; draw(BELOW); busy("Could not delete"); return; }
        if (dialog == ASK_DELETE) { details = -1; books_stale = true; load(); }
        else if (dialog == ASK_COLLECTION) {
            if (collections_remove(asked_collection)) unsaved();
            size_t level[256], n = panel == PICK_SHELF ? (*coll_scope ? 0 : COLLECTION) + coll_rows(level, 256) + 1 : collections_count() + 1;
            while (panel_page && panel_page >= panel_pages(n)) --panel_page; /* the level it stands on, not all of them */
            refine_for_tab();
        }
        else if (dialog == ASK_DICT) {
            char dir[200];
            snprintf(dir, sizeof dir, EREADEROS_DICTS "%s", ereaderos_dictionaries[asked_dict].id);
            (void)nftw(dir, forget, 8, FTW_DEPTH | FTW_PHYS);
            ereaderos_warm_end(); /* a warm reader still lists it */
        }
        else if (dialog == ASK_FORGET) {
            char command[32];
            snprintf(command, sizeof command, "REMOVE_NETWORK %d", forget_id);
            (void)ereaderos_wpa(command, reply, sizeof reply);
            (void)ereaderos_wpa("SAVE_CONFIG", reply, sizeof reply);
            wifi_refresh();
        }
        else {
            static const char *const requests[] = { [ASK_RESTART] = "reboot", [ASK_POWER_OFF] = "poweroff", [ASK_KINDLE] = "kindle-software",
                                                    [ASK_RESTORE] = "settings restore", [ASK_RESET] = "settings reset", [ASK_ERASE] = "erase everything" };
            busy(dialog == ASK_POWER_OFF ? "Powering off…" : dialog == ASK_ERASE ? "Erasing…" : "Restarting…");
            if (!ereaderos_request(requests[dialog], reply, sizeof reply) && strcmp(reply, "failed")) return;
        }
    } else if (!press_icon(t, CANCEL) && (t.gesture != UI_TAP || ui_inside(DIALOG, t.x, t.y))) return;
    dialog = NO_DIALOG;
    draw(BELOW);
}

static void on_details(struct ui_touch t)
{
    const struct item *it = &list.items[details];
    const struct app *choices[4];
    size_t n = book_apps(it, choices);
    if (press_back(t)) { leave_details(); draw(BELOW); return; }
    for (size_t i = 0; i < n; ++i)
        if (press(t, action((int)i))) { open_book(it, choices[i]); return; }
    if (press(t, action((int)n))) { panel = PICK_COLLECTIONS; panel_page = 0; draw(BELOW); }
    else if (press(t, action((int)n + 1))) {
        struct item *marked = &list.items[details];
        if (books_mark(at(marked->path), !marked->finished)) unsaved();
        else details_facts(), books_stale = true;
        draw(BELOW);
    } else if (it->notes && press(t, action((int)n + 2))) {
        if (notes_load(at(it->path))) unsaved();
        panel = NOTES, panel_page = 0, *panel_note = '\0', notes_from_home = false;
        draw(BELOW);
    }
    else if (press(t, action(actions - 1))) { dialog = ASK_DELETE; draw(BELOW); }
}

/* Panels */

static int key_hit(struct ui_touch t, char *text, size_t size);
static void typed(void);
static void update_quietly(void);
static bool turn(struct ui_touch t, size_t *now, size_t all);

/* ---- Discover: free books from Standard Ebooks, found and fetched by ereaderos-discover, its own process so
 * Home never waits on the network. Its state comes back through one file that the run watch sees. ---- */
#define FOUND EREADEROS_RUN "/discover/"
/* A result row holds its cover and, from the cover's top at the text size in use, two lines of title, the
 * author and the source, each line a font's step (size + 1). */
static int found_row(void)
{
    int text = 20 + 2 * (sz.body + 1) + 12 + (sz.caption + 1) + 8 + (sz.caption + 1); /* the next row's 20 above its text is the gap */
    return text > 200 ? text : 200;
}
static struct ui_box discover_action(void) { return (struct ui_box){ M, NAV - FOOT - 120, UI_W - 2 * M, 104 }; } /* a book page's one action */
/* Above it, the formats the book's source has, one segment each, the one it comes in filled. */
static struct ui_box discover_formats(void) { return (struct ui_box){ M, NAV - FOOT - 120 - 32 - CHIPS, UI_W - 2 * M, CHIPS }; }
static struct ui_box discover_format(unsigned have, int f)
{
    struct ui_box row = discover_formats();
    int count = __builtin_popcount(have), k = __builtin_popcount(have & ((1u << f) - 1));
    return (struct ui_box){ row.x + row.w * k / count, row.y, row.w * (k + 1) / count - row.w * k / count, row.h };
}
static bool discover_busy(void);
/* The books a screen holds above the pager: rows, or as covers, Library's four columns (one choice for both). */
static size_t found_rows(void)
{
    int n = grid ? 4 * ((NAV - FOOT - LIST_Y - 32 + 56) / (SHELF_H + 56)) : (NAV - FOOT - LIST_Y) / found_row();
    return n > 0 ? (size_t)n : 1;
}
/* The site's shelves: its own two orders, then its subjects, as it names them in its addresses. */
static const char *const discover_shelves[] = { "popular", "newest", "most-read", "adventure", "autobiography", "biography", "childrens", "comedy",
    "drama", "fantasy", "fiction", "horror", "memoir", "mystery", "nonfiction", "philosophy", "poetry", "satire", "science-fiction",
    "shorts", "spirituality", "travel" };
enum { DISCOVER_SHELVES = sizeof discover_shelves / sizeof *discover_shelves };
/* The shelves of the sources that are on: Gutenberg's most read, Standard Ebooks' the rest. */
static const char *on_shelves[DISCOVER_SHELVES];
static size_t shelves_on(void)
{
    size_t n = 0;
    bool standard = setting("discover_standard", 1), gutenberg = setting("discover_gutenberg", 0);
    for (size_t i = 0; i < DISCOVER_SHELVES; ++i)
        if (!strcmp(discover_shelves[i], "most-read") ? gutenberg : standard) on_shelves[n++] = discover_shelves[i];
    return n;
}
static void shelf_title(const char *id, char *out, size_t size)
{
    if (!strcmp(id, "popular")) { snprintf(out, size, "Popular"); return; }
    if (!strcmp(id, "newest")) { snprintf(out, size, "New"); return; }
    if (!strcmp(id, "most-read")) { snprintf(out, size, "Most read"); return; } /* Project Gutenberg's */
    if (!strcmp(id, "childrens")) { snprintf(out, size, "Children’s"); return; }
    snprintf(out, size, "%s", id);
    *out = (char)toupper((unsigned char)*out);
    for (char *c = out; *c; ++c) if (*c == '-') *c = ' ';
}

/* Whether a book Discover shows is on this Kindle, by two checks that do not lean on its file name:
 * Discover's own record of what it added (the shelf's id for the book, and the file it became), then
 * any book in the library of the same title and author, compared as book_key reads them. The same
 * checks hold for every source; path is the book to open. */
static bool discover_have(size_t i, char *path, size_t size)
{
    static char got[16384];
    const char *id = discover.found[i].id;
    if (ereaderos_read_file("/mnt/us/ereaderos/discover-books", got, sizeof got) > 0)
        for (char *line = got, *next; *line; line = next) {
            next = line + strcspn(line, "\n");
            if (*next) *next++ = '\0';
            char *tab = strchr(line, '\t');
            if (tab && (size_t)(tab - line) == strlen(id) && !strncmp(line, id, strlen(id)) && !access(tab + 1, F_OK)) { snprintf(path, size, "%s", tab + 1); return true; }
        }
    char title[256], author[256], t[256], a[256];
    ereaderos_book_key(discover.found[i].title, true, title), ereaderos_book_key(discover.found[i].author, false, author);
    if (!*title) return false;
    for (size_t k = 0; k < list.count; ++k) {
        const struct item *it = &list.items[k];
        if (it->kind != BOOK) continue;
        ereaderos_book_key(at(it->title), true, t);
        if (strcmp(t, title)) continue;
        ereaderos_book_key(at(it->detail), false, a);
        if (*a && *author && strcmp(a, author)) continue; /* the same title by someone else */
        snprintf(path, size, "%s", at(it->path));
        return true;
    }
    return false;
}
/* Site pages of 24 books, shown a screen at a time: a screen's place among all of them. */
static size_t found_pages(void) { return discover.n ? (discover.n + found_rows() - 1) / found_rows() : 1; }
static size_t discover_before(void) /* the screens of the site's pages before this one */
{
    size_t n = 0;
    for (int k = 1; k < discover.number && k < 1000; ++k) n += discover.counts[k] ? (discover.counts[k] + found_rows() - 1) / found_rows() : found_pages();
    return n;
}
/* The view or the text size changed, here or in Settings: the first book in view stays in view, and the
 * screen is one that has books. */
static void discover_relayout(void)
{
    static size_t seen;
    size_t rows = found_rows();
    if (seen && seen != rows) discover.page = discover.page * seen / rows;
    seen = rows;
    if (discover.page >= found_pages()) discover.page = found_pages() - 1;
}

static bool discover_run(char *const argv[])
{
    if (discover.job >= 0) return false;
    (void)mkdir(FOUND, 0755);
    (void)inotify_add_watch(run_watch, FOUND, IN_CLOSE_WRITE | IN_MOVED_TO);
    pid_t home = getpid(), pid = fork();
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        (void)setpgid(0, 0); /* a group of its own: stopping it stops the cover fetches it started too */
        (void)prctl(PR_SET_PDEATHSIG, SIGTERM); /* and it ends with this Home: a new one never reads its files */
        if (getppid() != home) _exit(0); /* this Home had ended before the worker could ask */
        execv("/usr/bin/ereaderos-discover", argv);
        _exit(127);
    }
    if (pid > 0) (void)setpgid(pid, pid), discover.pid = pid; /* set from both sides, so a stop never misses it */
    if (pid > 0 && (discover.job = (int)syscall(434 /* pidfd_open */, pid, 0)) < 0) (void)waitpid(pid, nullptr, 0);
    return pid > 0;
}

/* A search's worker still fetching covers gives way to a new search; the covers it had stay. */
static void discover_stop(void)
{
    if (discover.job < 0) return;
    (void)kill(-discover.pid, SIGTERM); /* the worker and every cover fetch it started */
    (void)waitid((idtype_t)3 /* P_PIDFD */, (id_t)discover.job, &(siginfo_t){}, WEXITED);
    close(discover.job), discover.job = -1;
}

/* The book page's facts and description, from the worker's record when it is the open book's: a line of
 * facts (id, abstract, words, ease, language, release, readers, subjects), then a paragraph a line. */
static void discover_about(void)
{
    static char text[1 << 14];
    if (discover.about == SIZE_MAX || ereaderos_read_file(FOUND "about", text, sizeof text) <= 0) return;
    char *f[8] = { text }, *rest = text + strcspn(text, "\n");
    if (*rest) *rest++ = '\0';
    for (int i = 1; i < 8 && f[i - 1]; ++i) if ((f[i] = strchr(f[i - 1], '\t'))) *f[i]++ = '\0';
    if (!f[7] || strcmp(f[0], discover.found[discover.about].id)) return; /* another book's */
    snprintf(discover.abstract, sizeof discover.abstract, "%s", f[1]);
    discover.guessed = *f[2] == '~', discover.words = atoll(f[2] + discover.guessed);
    snprintf(discover.ease, sizeof discover.ease, "%s", f[3]), snprintf(discover.language, sizeof discover.language, "%s", f[4]);
    snprintf(discover.released, sizeof discover.released, "%s", f[5]), discover.readers = atoll(f[6]);
    snprintf(discover.subjects, sizeof discover.subjects, "%s", f[7]);
    snprintf(discover.description, sizeof discover.description, "%s", rest);
    for (size_t n = strlen(discover.description); n && discover.description[n - 1] == '\n';) discover.description[--n] = '\0';
}

/* The worker's state line, and its results once a search has found them. */
static void discover_read(void)
{
    if (ereaderos_read_file(FOUND "state", discover.state, sizeof discover.state) < 0) *discover.state = '\0';
    discover.state[strcspn(discover.state, "\n")] = '\0';
    if (!strncmp(discover.state, "about ", 6)) { discover_about(); return; }
    if (!strstr(discover.state, " found")) return;
    discover.more = strstr(discover.state, " more") != nullptr;
    static char list[EREADEROS_FOUND * 620];
    discover.n = 0;
    if (ereaderos_read_file(FOUND "list", list, sizeof list) < 0) return;
    for (char *line = list, *next; *line && discover.n < EREADEROS_FOUND; line = next) {
        next = line + strcspn(line, "\n");
        if (*next) *next++ = '\0';
        char *title = strchr(line, '\t'), *author = title ? strchr(title + 1, '\t') : nullptr;
        if (!author) continue;
        *title++ = '\0', *author++ = '\0';
        char *formats = strchr(author, '\t');
        if (formats) *formats++ = '\0';
        typeof(discover.found[0]) *f = &discover.found[discover.n++];
        snprintf(f->id, sizeof f->id, "%s", line), snprintf(f->title, sizeof f->title, "%s", title), snprintf(f->author, sizeof f->author, "%s", author);
        f->formats = formats ? (unsigned)atoi(formats) & ((1u << EREADEROS_FORMATS) - 1) : 0;
        if (!f->formats) f->formats = ereaderos_formats_of(f->id); /* a list from before formats were named */
    }
    if (discover.number > 0 && discover.number < 1000) discover.counts[discover.number] = (uint8_t)discover.n;
    if (discover.land_last) discover.land_last = false, discover.page = found_pages() - 1; /* paged back: its last screen */
}

static const char *discover_source(const char *id) { return !strncmp(id, "pg:", 3) ? "Project Gutenberg" : "Standard Ebooks"; }
/* 77,898; a guess to two figures and a "About". */
static void digits_grouped(long long n, char *out, size_t size)
{
    char d[24];
    int l = snprintf(d, sizeof d, "%lld", n), o = 0;
    for (int k = 0; k < l && (size_t)o + 2 < size; ++k) o += snprintf(out + o, size - (size_t)o, "%s%c", k && (l - k) % 3 == 0 ? "," : "", d[k]);
}
static void length_text(char *out, size_t size)
{
    char n[24];
    digits_grouped(discover.guessed ? (discover.words + 500) / 1000 * 1000 : discover.words, n, sizeof n);
    snprintf(out, size, "%s%s words", discover.guessed ? "About " : "", n);
}
static void time_text(char *out, size_t size) /* at 250 words a minute, as most adults read */
{
    long long minutes = (discover.words + 125) / 250;
    if (minutes >= 60) snprintf(out, size, "%s%lld h %lld min", discover.guessed ? "About " : "", minutes / 60, minutes % 60);
    else snprintf(out, size, "%s%lld min", discover.guessed ? "About " : "", minutes);
}

/* About this book: the whole description, a paragraph a part, then the details, a fact a part; the parts
 * fill pages as they come, none cut. */
enum { TELL_PARTS = 48 };
static struct { const char *label, *text; bool goes_on; } tell[TELL_PARTS]; /* goes_on: the next part is this paragraph's rest */
static size_t tell_parts(void)
{
    static char copy[sizeof discover.description], facts[10][300];
    size_t n = 0, v = 0;
    memcpy(copy, discover.description, sizeof copy);
    for (char *p = copy, *next; *p && n < TELL_PARTS - 10; p = next) {
        next = p + strcspn(p, "\n");
        if (*next) *next++ = '\0';
        /* A long paragraph is cut at its sentences, so what a page cannot hold goes on to the next one. */
        while (strlen(p) > 600 && n < TELL_PARTS - 11) {
            char *stop = nullptr;
            for (char *q = p + 200; q < p + 600; ++q) if (q[0] == '.' && q[1] == ' ') stop = q;
            if (!stop) break;
            stop[1] = '\0', tell[n++] = (typeof(*tell)){ .text = p, .goes_on = true }, p = stop + 2;
        }
        if (*p) tell[n++] = (typeof(*tell)){ .text = p };
    }
    if (!n && *discover.abstract) tell[n++] = (typeof(*tell)){ .text = discover.abstract };
#define FACT(name, ...) (snprintf(facts[v], sizeof *facts, __VA_ARGS__), tell[n++] = (typeof(*tell)){ .label = name, .text = facts[v++] })
    FACT("Source", "%s", discover_source(discover.found[discover.about].id));
    if (discover.words > 0) length_text(facts[v], sizeof *facts), tell[n++] = (typeof(*tell)){ .label = "Length", .text = facts[v++] };
    if (discover.words > 0) time_text(facts[v], sizeof *facts), tell[n++] = (typeof(*tell)){ .label = "Reading time", .text = facts[v++] };
    if (*discover.language) FACT("Language", "%s", discover.language);
    if (*discover.ease) FACT("Reading ease", "%s", discover.ease);
    if (*discover.released) FACT("Released", "%s", discover.released);
    if (discover.readers > 0) { char r[24]; digits_grouped(discover.readers, r, sizeof r); FACT("Readers", "%s last month", r); }
    if (*discover.subjects) {
        size_t used = 0;
        char name[64];
        for (char *c = discover.subjects; *c && used + 40 < sizeof *facts; c += strcspn(c, ",") + (c[strcspn(c, ",")] == ',')) {
            char one[64];
            snprintf(one, sizeof one, "%.*s", (int)strcspn(c, ","), c);
            shelf_title(one, name, sizeof name);
            used += (size_t)snprintf(facts[v] + used, sizeof *facts - used, "%s%s", used ? ", " : "", name);
        }
        tell[n++] = (typeof(*tell)){ .label = "Subjects", .text = facts[v++] };
    }
#undef FACT
    return n;
}
constexpr int TELL_LABEL = 300;
static int pitch(int px) { return px + 1; } /* a wrapped line's step, as the font sets its lines */
static int tell_height(size_t i, bool first)
{
    int lh = pitch(sz.body);
    if (!tell[i].label) return ui_text_lines(tell[i].text, UI_W - 2 * M, sz.body, UI_REGULAR) * lh + (tell[i].goes_on ? 0 : 32);
    int lines = ui_text_lines(tell[i].text, UI_W - 2 * M - TELL_LABEL, sz.body, UI_REGULAR);
    return (lines > 0 ? lines : 1) * lh + 24 + (i && !tell[i - 1].label ? (first ? LABEL_H : LABEL_H + 24) : 0); /* the details' heading */
}
/* Where each page starts, and how many pages there are. */
static size_t tell_pages(size_t n, size_t starts[TELL_PARTS])
{
    int room = NAV - FOOT - 16 - (BAR + HEAD + 16);
    size_t pages = 0;
    for (size_t i = 0, used = (size_t)room + 1; i < n; ++i) {
        int h = tell_height(i, used > (size_t)room), need = h;
        if (tell[i].label && i && tell[i - 1].label) { used += (size_t)h; continue; } /* the details stay together */
        if (tell[i].label) for (size_t k = i + 1; k < n; ++k) need += tell_height(k, false);
        if ((int)used + need > room) starts[pages++] = i, used = 0, h = tell_height(i, true);
        used += (size_t)h;
    }
    return pages ? pages : 1;
}
static void draw_tell(void)
{
    size_t n = tell_parts(), starts[TELL_PARTS] = { 0 }, pages = tell_pages(n, starts);
    if (discover.told >= pages) discover.told = pages - 1;
    draw_title("About this book", "Book", nullptr);
    int y = BAR + HEAD + 16, lh = pitch(sz.body), room_end = NAV - FOOT - 16;
    size_t end = discover.told + 1 < pages ? starts[discover.told + 1] : n;
    for (size_t i = starts[discover.told]; i < end; ++i) {
        bool first = i == starts[discover.told];
        int h = tell_height(i, first), lines = (h - 24) / lh;
        if (!tell[i].label) {
            lines = (h - (tell[i].goes_on ? 0 : 32)) / lh;
            ui_text((struct ui_box){ M, y, UI_W - 2 * M, room_end - y }, tell[i].text, sz.body, UI_REGULAR, UI_LEFT, 0, lines > 0 ? lines : 1);
        } else {
            if (i && !tell[i - 1].label) { /* the details' heading, apart from a paragraph above it */
                int gap = first ? 0 : 24;
                ui_text((struct ui_box){ M, y + gap, UI_W - 2 * M, LABEL_H }, "Details", sz.caption, UI_BOLD, UI_LEFT, 0x55, 1);
                y += LABEL_H + gap, h -= LABEL_H + gap, lines = (h - 24) / lh;
            }
            int one = sz.body * 7 / 5 + 2; /* a line's own height: the name stands level with the value's first line */
            ui_text((struct ui_box){ M, y, TELL_LABEL - 24, one }, tell[i].label, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
            ui_text((struct ui_box){ M + TELL_LABEL, y, UI_W - 2 * M - TELL_LABEL, lines > 1 ? lines * lh + sz.body / 2 : one }, tell[i].text, sz.body,
                    UI_REGULAR, UI_LEFT, 0, lines > 0 ? lines : 1);
        }
        y += h;
    }
    if (pages > 1) draw_pages(discover.told, pages);
}
/* The book page's description, and the way on to all of it; under it, the way to the author's other books. */
static struct ui_box discover_by(void) { return (struct ui_box){ M, discover_formats().y - 24 - 64, UI_W - 2 * M, 64 }; } /* a failure's note takes it */
static struct ui_box discover_more(void) { return (struct ui_box){ M, discover_by().y - 56, UI_W - 2 * M, 56 }; }
static struct ui_box discover_blurb(void) /* the text and its way on, one press */
{
    int y = BAR + HEAD + 16 + 320 + 32 + 120 + 32;
    return (struct ui_box){ M, y, UI_W - 2 * M, discover_by().y - y };
}
static void draw_way(struct ui_box row, const char *words) /* a line that leads on: bold words, then its chevron */
{
    struct ui_box b = ui_text(row, words, sz.caption, UI_BOLD, UI_LEFT, 0, 1);
    ui_text((struct ui_box){ b.x + b.w + 12 + sz.small * 34 / 100, row.y, 48, row.h }, UI_NEXT, sz.small, UI_ICON, UI_LEFT, 0, 1);
}

static void draw_discover(void)
{
    discover_relayout();
    char name[64];
    if (discover.typing) {
        draw_title(discover.n ? "Search" : "Discover", "Discover", nullptr);
        struct ui_box field = FIELD;
        ui_round(field, RADIUS, 0xee), typed_bottom = field.y + field.h;
        ui_text((struct ui_box){ field.x + 24, field.y, field.w - 48, field.h }, *discover.query ? discover.query : "Title or author",
                sz.body, UI_REGULAR, UI_LEFT, *discover.query ? 0 : 0x77, 1);
        ui_text((struct ui_box){ M, field.y + field.h + 24, UI_W - 2 * M, 56 }, discover_busy() ? "A book is on its way. Search once it arrives."
                : "Free books from Standard Ebooks and Project Gutenberg", sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
        draw_keys("Search");
        return;
    }
    if (discover.picking) { /* the shelves, the one in view checked, as Library's Show */
        draw_title("Show", "Discover", nullptr);
        size_t shown = panel_rows(shelves_on());
        for (size_t k = 0; k < shown && panel_page * shown + k < shelves_on(); ++k) {
            size_t i = panel_page * shown + k;
            struct ui_box b = panel_row(k);
            bool on = !strcmp(discover.shelf, on_shelves[i]);
            shelf_title(on_shelves[i], name, sizeof name);
            draw_row((struct ui_box){ b.x, b.y, b.w - 72, b.h }, nullptr, nullptr, name, nullptr, nullptr, false);
            if (on) ui_text((struct ui_box){ UI_W - M - 72, b.y, 72, b.h }, UI_CHECK, sz.icon, UI_ICON, UI_RIGHT, 0, 1);
        }
        draw_pages(panel_page, panel_pages(shelves_on()));
        return;
    }
    if (discover.about != SIZE_MAX && discover.telling) { draw_tell(); return; }
    if (discover.about != SIZE_MAX) { /* one book, as a store shows it: who and where from, its facts, what it is, then the action */
        size_t a = discover.about;
        char cover[64], path[640], action[48], fact[3][40];
        const char *label[3];
        draw_title("Book", "Discover", nullptr);
        snprintf(cover, sizeof cover, FOUND "%zu.gray", a);
        int top = BAR + HEAD + 16, x = M + 240 + 40, w = UI_W - x - M;
        draw_gray((struct ui_box){ M, top, 240, 320 }, cover, discover.found[a].title);
        struct ui_box t = ui_text((struct ui_box){ x, top, w, sz.title * 4 }, discover.found[a].title, sz.title, UI_BOLD, UI_LEFT, 0, 3);
        t = ui_text((struct ui_box){ x, t.y + t.h + 16, w, sz.body * 3 / 2 }, discover.found[a].author, sz.body, UI_REGULAR, UI_LEFT, 0x33, 1);
        ui_text((struct ui_box){ x, t.y + t.h + 16, w, sz.caption * 3 / 2 }, discover_source(discover.found[a].id), sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
        /* Three facts side by side: how long it takes, how long it is, its language. */
        size_t facts = 0;
        if (discover.words > 0) {
            time_text(fact[facts], sizeof *fact), label[facts++] = "Reading time";
            char n[24];
            digits_grouped(discover.guessed ? (discover.words + 500) / 1000 * 1000 : discover.words, n, sizeof n);
            snprintf(fact[facts], sizeof *fact, "%s%s", discover.guessed ? "~" : "", n), label[facts++] = "Words";
        }
        if (*discover.language) snprintf(fact[facts], sizeof *fact, "%s", discover.language), label[facts++] = "Language";
        int fy = top + 320 + 32, fw = (UI_W - 2 * M) / 3;
        for (size_t k = 0; k < facts; ++k) {
            struct ui_box b = { M + (int)k * fw, fy, fw, 120 };
            if (k) ui_fill((struct ui_box){ b.x, fy + 20, 2, 80 }, 0xcc);
            int in = k ? 32 : 0;
            ui_text((struct ui_box){ b.x + in, fy + 8, b.w - in - 8, sz.caption * 3 / 2 }, label[k], sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
            ui_text((struct ui_box){ b.x + in, fy + 8 + sz.caption * 3 / 2 + 8, b.w - in - 8, sz.body * 3 / 2 }, fact[k], sz.body, UI_BOLD, UI_LEFT, 0, 1);
        }
        struct ui_box blurb = discover_blurb();
        const char *text = !strcmp(discover.state, "reading") ? "Reading about it…" : *discover.description ? discover.description : discover.abstract;
        int lh = pitch(sz.body), lines = (discover_more().y - 8 - blurb.y) / lh;
        if (*text) {
            /* The first paragraph's whole sentences, as many as the page holds; the rest is a tap on. */
            char one[1200];
            int cut = (int)strcspn(text, "\n"), fit = 0;
            for (int end = 0; end < cut;) {
                const char *stop = strstr(text + end, ". ");
                int next = stop && stop - text < cut ? (int)(stop - text) + 1 : cut;
                snprintf(one, sizeof one, "%.*s", next, text);
                if (ui_text_lines(one, blurb.w, sz.body, UI_REGULAR) > lines) break;
                fit = next, end = next + 1;
            }
            snprintf(one, sizeof one, "%.*s", fit ? fit : cut, text); /* one sentence too long for the page is cut */
            ui_text((struct ui_box){ blurb.x, blurb.y, blurb.w, lines * lh + sz.body / 2 }, one, sz.body, UI_REGULAR, UI_LEFT, 0x22, lines > 0 ? lines : 1);
            if (strcmp(discover.state, "reading")) draw_way(discover_more(), "More about this book");
        }
        bool failed = discover.getting == a && !strncmp(discover.state, "failed", 6);
        if (*discover.found[a].author && !failed) { /* the author's other books, from every source that is on */
            char by[240];
            snprintf(by, sizeof by, "More by %s", discover.found[a].author);
            draw_way(discover_by(), by);
        }
        long long got = 0, total = 0;
        if (discover_have(a, path, sizeof path)) snprintf(action, sizeof action, "Read");
        else if (discover.getting == a && sscanf(discover.state, "%lld %lld", &got, &total) == 2 && total > 0) snprintf(action, sizeof action, "Downloading\u2026 %lld%%", got * 100 / total);
        else if (discover.getting == a && !strncmp(discover.state, "failed", 6)) snprintf(action, sizeof action, "Try again");
        else if (discover.getting == a) snprintf(action, sizeof action, "Downloading\u2026");
        else snprintf(action, sizeof action, "Add to library");
        struct ui_box button = discover_action(), row = discover_formats();
        ui_round(button, RADIUS, discover.getting == a && discover.job >= 0 ? 0x88 : 0); /* pale while it comes */
        ui_text(button, action, sz.body, UI_BOLD, UI_CENTER, 255, 1);
        unsigned have = discover.found[a].formats;
        if (strcmp(action, "Read")) { /* once it is here, what it came as no longer matters */
            ui_frame(row, 2, RADIUS, 0xaa);
            for (int f = 0; f < EREADEROS_FORMATS; ++f) {
                if (!(have >> f & 1)) continue;
                struct ui_box b = discover_format(have, f);
                bool on = f == discover.format;
                if (on) ui_round((struct ui_box){ b.x + 6, b.y + 6, b.w - 12, b.h - 12 }, RADIUS - 6, 0); /* concentric with the frame */
                ui_text(b, ereaderos_formats[f].label, sz.caption, on ? UI_BOLD : UI_REGULAR, UI_CENTER, on ? 255 : 0x33, 1);
            }
        }
        if (discover.getting == a && !strncmp(discover.state, "failed", 6))
            ui_text(discover_by(), !wifi_on() || !*wifi_ssid ? "Connect to Wi-Fi in Settings to get it." : discover.state + 7,
                    sz.caption, UI_REGULAR, UI_CENTER, 0x33, 1);
        return;
    }
    draw_title("Discover", "Apps", "Search");
    if (*discover.shelf) shelf_title(discover.shelf, name, sizeof name);
    else snprintf(name, sizeof name, "“%.48s”", discover.query);
    int w = ui_text((struct ui_box){ M, FILTER.y, FILTER.w - M - 56, FILTER.h }, name, sz.body, UI_REGULAR, UI_LEFT, 0, 1).w;
    ui_text((struct ui_box){ M + w + 12 + sz.small * 15 / 100, FILTER.y, 56, FILTER.h }, UI_DOWN, sz.small, UI_ICON, UI_LEFT, 0, 1);
    ui_text(VIEW, grid ? UI_LIST : UI_APPS, sz.icon, UI_ICON, UI_CENTER, 0, 1); /* covers or a list, as in Library */
    int top = BAR + HEAD + CHIPS;
    bool offline = !wifi_on() || !*wifi_ssid; /* the fix, not only the fault: no network says where to get one */
    const char *note = !shelves_on() ? "Every source is off. Turn one on in Settings, under Discover." : !strcmp(discover.state, "searching") ? "Looking…" : !strncmp(discover.state, "failed", 6) && discover.getting == SIZE_MAX
        ? (offline ? "Connect to Wi-Fi in Settings to find free books." : discover.state + 7) : !strncmp(discover.state, "0 found", 7) ? "No books found. Try other words." : nullptr;
    if (note) { ui_text((struct ui_box){ M, top + 80, UI_W - 2 * M, 160 }, note, sz.body, UI_REGULAR, UI_CENTER, 0x55, 3); return; }
    size_t first = discover.page * found_rows();
    for (size_t i = first; i < discover.n && i < first + found_rows(); ++i) {
        int y = top + (int)(i - first) * found_row();
        char cover[64], path[640];
        snprintf(cover, sizeof cover, FOUND "%zu.gray", i);
        if (grid) { /* Library's cell: the cover and one line under it, its title, or for a book here already "In library",
             * the words the list says (the cover names it): every tile Library's height, none reaching the pager */
            struct ui_box b = cell(i - first);
            bool here = discover_have(i, path, sizeof path);
            draw_gray((struct ui_box){ b.x, b.y, COVER_W, COVER_H }, cover, discover.found[i].title);
            ui_text((struct ui_box){ b.x, b.y + COVER_H + 16, COVER_W, sz.caption + 1 }, here ? "In library" : discover.found[i].title, sz.caption, UI_REGULAR, UI_LEFT, here ? 0x55 : 0x22, 1);
            continue;
        }
        draw_gray((struct ui_box){ M, y + 20, 120, 160 }, cover, discover.found[i].title);
        struct ui_box title = ui_text((struct ui_box){ M + 152, y + 20, UI_W - 2 * M - 152 - 56, 2 * (sz.body + 1) }, discover.found[i].title, sz.body, UI_BOLD, UI_LEFT, 0, 2);
        struct ui_box by = ui_text((struct ui_box){ M + 152, title.y + title.h + 12, UI_W - 2 * M - 152 - 56, sz.caption + 1 }, discover.found[i].author, sz.caption, UI_REGULAR, UI_LEFT, 0x55, 1);
        struct ui_box mark = { M + 152, by.y + by.h + 8, 0, sz.caption + 1 }; /* on this Kindle, and where it is from */
        bool here = discover_have(i, path, sizeof path);
        if (here) mark = ui_text((struct ui_box){ mark.x, mark.y, 400, mark.h }, "In library", sz.caption, UI_BOLD, UI_LEFT, 0x33, 1);
        char from[48];
        snprintf(from, sizeof from, "%s%s", here ? " \u00b7 " : "", discover_source(discover.found[i].id));
        ui_text((struct ui_box){ mark.x + mark.w, mark.y, UI_W - M - 56 - mark.x - mark.w, mark.h }, from, sz.caption, UI_REGULAR, UI_LEFT, 0x77, 1);
        ui_text((struct ui_box){ UI_W - M - 56, y, 56, found_row() }, UI_NEXT, sz.small, UI_ICON, UI_RIGHT, 0x77, 1); /* it opens its page */
    }
    /* Pages across the site's pages: "Page 3" while it has more, "Page 3 of 4" once the last is here. */
    size_t at = discover_before() + discover.page + 1, all = discover_before() + found_pages();
    bool back = discover.page || discover.number > 1, on = discover.page + 1 < found_pages() || discover.more;
    if (back || on) {
        char where[32];
        if (discover.more) snprintf(where, sizeof where, "Page %zu", at); else snprintf(where, sizeof where, "Page %zu of %zu", at, all);
        ui_text(PREVIOUS, UI_BACK, sz.small, UI_ICON, UI_CENTER, back ? 0 : 0xcc, 1);
        ui_text((struct ui_box){ PREVIOUS.x + PREVIOUS.w, NAV - FOOT, NEXT.x - PREVIOUS.x - PREVIOUS.w, FOOT }, where, sz.caption, UI_REGULAR, UI_CENTER, 0x33, 1);
        ui_text(NEXT, UI_NEXT, sz.small, UI_ICON, UI_CENTER, on ? 0 : 0xcc, 1);
    } else {
        const char *gone = strstr(discover.state, " - "); /* a source that did not answer says so, not a shorter list alone */
        char note[96];
        snprintf(note, sizeof note, "%s%s", gone ? gone + 3 : "Free books from Standard Ebooks and Project Gutenberg", gone ? " did not answer" : "");
        ui_text((struct ui_box){ M, NAV - FOOT, UI_W - 2 * M, FOOT }, note, sz.caption, UI_REGULAR, UI_CENTER, 0x77, 1);
    }
}

/* A page of the shelf or search in view, from the site: nothing kept from the last. */
static bool discover_busy(void) { return (discover.getting != SIZE_MAX || dict_coming >= 0) && discover.job >= 0; } /* a book or a dictionary on its way finishes first */
static void discover_fetch(int number)
{
    char page[8];
    snprintf(page, sizeof page, "%d", number);
    char *argv[] = { "ereaderos-discover", *discover.shelf ? "browse" : "search", *discover.shelf ? discover.shelf : discover.query, page, nullptr };
    discover_stop();
    snprintf(discover.state, sizeof discover.state, "searching");
    discover.number = number, discover.n = 0, discover.page = 0, discover.more = false, discover.about = SIZE_MAX, discover.getting = SIZE_MAX;
    if (!discover_run(argv)) discover_read(); /* no worker (the site's demo): what is there already */
}
/* Discover opens on its shelves, the popular first; Search is the bar's own mark. */
static void discover_open(void)
{
    panel = DISCOVER, discover.typing = discover.picking = false, key_layer = 0;
    size_t on = shelves_on(), k = 0;
    while (*discover.shelf && k < on && strcmp(on_shelves[k], discover.shelf)) ++k;
    if (*discover.shelf && k == on && on) snprintf(discover.shelf, sizeof discover.shelf, "%s", on_shelves[0]), discover.n = 0; /* its source went off */
    if (!discover.n && discover.job < 0 && on) discover_fetch(1);
    draw(BELOW);
}

static void on_discover(struct ui_touch t)
{
    discover_relayout();
    if (discover.typing) {
        if (press_back(t)) { discover.typing = false; if (!discover.n && discover.job < 0) panel = NO_PANEL; draw(BELOW); return; }
        int k = key_hit(t, discover.query, sizeof discover.query);
        if (k == 2 && *discover.query && !discover_busy()) {
            *discover.shelf = '\0', discover.typing = false; /* a search stands in for the shelf */
            discover_fetch(1);
            draw(BELOW);
        } else if (k) typed();
        return;
    }
    if (discover.picking) {
        if (press_back(t)) { discover.picking = false; draw(BELOW); return; }
        if (turn(t, &panel_page, panel_pages(shelves_on()))) return;
        size_t shown = panel_rows(shelves_on());
        for (size_t k = 0; k < shown && panel_page * shown + k < shelves_on(); ++k)
            if (press(t, panel_row(k))) {
                if (discover_busy()) return; /* the list stays until the book arrives */
                snprintf(discover.shelf, sizeof discover.shelf, "%s", on_shelves[panel_page * shown + k]);
                discover.picking = false;
                discover_fetch(1);
                draw(BELOW);
                return;
            }
        return;
    }
    if (discover.about != SIZE_MAX) {
        size_t a = discover.about;
        char path[640];
        if (discover.telling) {
            size_t starts[TELL_PARTS];
            if (press_back(t)) { discover.telling = false; draw(BELOW); return; }
            (void)turn(t, &discover.told, tell_pages(tell_parts(), starts));
            return;
        }
        if (press_back(t)) { discover.about = SIZE_MAX; draw(BELOW); return; }
        if (*discover.found[a].author && !(discover.getting == a && !strncmp(discover.state, "failed", 6)) && press(t, discover_by())) {
            if (discover_busy()) return; /* the book on its way comes first */
            snprintf(discover.query, sizeof discover.query, "%.*s", (int)sizeof discover.query - 1, discover.found[a].author);
            *discover.shelf = '\0';
            discover_fetch(1);
            draw(BELOW);
            return;
        }
        if (strcmp(discover.state, "reading") && (*discover.description || *discover.abstract || discover.words) && press(t, discover_blurb())) {
            discover.telling = true, discover.told = 0;
            draw(BELOW);
            return;
        }
        unsigned have = discover.found[a].formats;
        if (!discover_have(a, path, sizeof path) && !(discover.job >= 0 && discover.getting == a))
            for (int f = 0; f < EREADEROS_FORMATS; ++f)
                if (have >> f & 1 && press(t, discover_format(have, f))) { discover.format = f; draw(BELOW); return; }
        if (!press(t, discover_action())) return;
        if (discover_have(a, path, sizeof path)) { panel = NO_PANEL, books_stale = true; load(); open_path(path, format_of(path), nullptr); return; }
        if (discover.job >= 0 && discover.getting == a) return; /* it is on its way */
        char *argv[] = { "ereaderos-discover", "get", discover.found[a].id, discover.found[a].title, discover.found[a].author,
                         (char *)ereaderos_formats[discover.format].code, nullptr };
        discover_stop(); /* covers still coming for the list wait: the book comes first */
        discover.getting = a, discover.shown = -1;
        snprintf(discover.state, sizeof discover.state, "0 0");
        if (!discover_run(argv)) snprintf(discover.state, sizeof discover.state, "failed a Kindle with Wi-Fi gets the book");
        draw(BELOW);
        return;
    }
    if (press_back(t)) { panel = NO_PANEL; draw(BELOW); return; }
    if (press_icon(t, DONE)) { discover.typing = true, key_layer = 0; draw(BELOW); return; }
    if (press_icon(t, VIEW)) { /* Library's choice too; the first book in view stays in view */
        grid = !grid, set_setting("library_grid", grid);
        discover_relayout();
        draw(BELOW);
        return;
    }
    if (press_shape(t, FILTER, (struct ui_box){ M - 16, FILTER.y + 8, 340, FILTER.h - 16 }, RADIUS)) {
        if (!shelves_on()) return; /* every source off: no shelves to pick, the page says where to turn one on */
        size_t shown = panel_rows(shelves_on()), at = 0;
        while (at < shelves_on() && strcmp(on_shelves[at], discover.shelf)) ++at;
        discover.picking = true, panel_page = at < shelves_on() ? at / shown : 0; /* opens where the shelf in view is */
        draw(BELOW);
        return;
    }
    bool next = t.gesture == UI_LEFT_SWIPE || press_icon(t, NEXT), back = t.gesture == UI_RIGHT_SWIPE || press_icon(t, PREVIOUS);
    if (next && discover.page + 1 < found_pages()) { ++discover.page; draw(BELOW); return; }
    if (next && discover.more && !discover_busy()) { discover_fetch(discover.number + 1); draw(BELOW); return; }
    if (back && discover.page) { --discover.page; draw(BELOW); return; }
    if (back && discover.number > 1 && !discover_busy()) { discover.land_last = true; discover_fetch(discover.number - 1); draw(BELOW); return; }
    if (next || back) return;
    size_t first = discover.page * found_rows();
    for (size_t i = first; i < discover.n && i < first + found_rows(); ++i) {
        struct ui_box b = grid ? cell(i - first) : (struct ui_box){ 0, BAR + HEAD + CHIPS + (int)(i - first) * found_row(), UI_W, found_row() };
        if (grid ? press_cover(t, b, b.x, b.y, COVER_W, COVER_H) : press(t, b)) {
            char *argv[] = { "ereaderos-discover", "about", discover.found[i].id, nullptr };
            discover.about = i, discover.telling = false, discover.words = discover.readers = 0;
            *discover.abstract = *discover.ease = *discover.subjects = *discover.language = *discover.released = *discover.description = '\0';
            discover_about(); /* what is known of it already: the demo's, or the last time it was open */
            discover.format = __builtin_ctz(discover.found[i].formats | 1u << EREADEROS_FORMATS); /* the first it has */
            if (!discover_busy()) { /* while a book comes, its page shows without what the site says */
                discover_stop();
                snprintf(discover.state, sizeof discover.state, "reading");
                if (!discover_run(argv)) *discover.state = '\0';
            }
            draw(BELOW);
            return;
        }
    }
}

/* The worker ended: a search shows its books; a book that arrived opens at once. */
static void discover_ended(void)
{
    siginfo_t how = {};
    (void)waitid((idtype_t)3 /* P_PIDFD */, (id_t)discover.job, &how, WEXITED);
    close(discover.job), discover.job = -1;
    if (how.si_code != CLD_EXITED) return; /* ended from outside: what it left is not an answer */
    discover_read();
    if (dict_coming >= 0) { /* a dictionary, not a book: its page says how it went */
        if (!strncmp(discover.state, "dict done", 9)) dict_coming = -1, ereaderos_warm_end(); /* KOReader lists dictionaries as it starts */
        if (tab == SETTINGS && (settings_page == DICT_PAGE || settings_page == TOP) && !panel && !sheet && !dialog) update_quietly();
        return;
    }
    if (!strncmp(discover.state, "done ", 5)) {
        char path[640], from[64], to[700];
        snprintf(path, sizeof path, "%s", discover.state + 5);
        /* The cover Discover already made is the book's own: it shows at once, with no wait for the reader to make one. */
        snprintf(from, sizeof from, FOUND "%zu.gray", discover.getting);
        snprintf(to, sizeof to, "%.*s.sdr", (int)(extension(path) - path - 1), path);
        if (discover.getting != SIZE_MAX && (!mkdir(to, 0755) || errno == EEXIST)) strcat(to, "/ereaderos-cover-fill.gray"), (void)copy_whole(from, to);
        bool here = panel == DISCOVER && !discover.typing && !sheet && !dialog; /* opened only where it was asked for */
        discover.getting = SIZE_MAX, books_stale = true;
        if (!here) { if (tab == LIBRARY_TAB || tab == HOME) update_quietly(); return; }
        panel = NO_PANEL;
        load();
        open_path(path, format_of(path), nullptr);
        return;
    }
    if (panel == DISCOVER && !sheet && !dialog) update_quietly();
}

/* The books, shown the moment the list lands; their covers come with the worker's end. */
static void discover_found(void)
{
    if (discover.job < 0) return;
    discover_read();
    if (strstr(discover.state, " found") && panel == DISCOVER && !discover.typing && !sheet && !dialog) update_quietly();
}

/* Progress, drawn when it moves on by a tenth, so the page does not flash on every block. */
static void discover_progress(void)
{
    discover_read();
    long long got = 0, total = 0;
    int now = sscanf(discover.state, "%lld %lld", &got, &total) == 2 && total > 0 ? (int)(got * 10 / total) : -1;
    if (now != discover.shown && panel == DISCOVER && !discover.typing && !sheet && !dialog) discover.shown = now, update_quietly();
    else if (now != discover.shown && dict_coming >= 0 && tab == SETTINGS && settings_page == DICT_PAGE && !panel && !sheet && !dialog) discover.shown = now, update_quietly();
}

/* Back from a panel: to the page it opened from. */
static void close_panel(void)
{
    if (panel == SETUP) { if (setup_step) --setup_step; return; } /* the first start is left only by its last page */
    if (panel == PIN_PAD && pin.ask == PIN_UNLOCK) return; /* locked: no way round the PIN */
    if (panel == PICK_ZONE && zone_region >= 0) { zone_region = -1, panel_page = 0; return; }
    if (panel == PICK_ZONE && setup_on) { panel = SETUP; return; }
    if (panel == NAME_COLLECTION) panel = details >= 0 ? PICK_COLLECTIONS : PICK_SHELF;
    else if (panel == PICK_SHELF && *coll_scope) { /* up one level */
        size_t up = coll_parent(coll_scope);
        coll_scope[up] = '\0', panel_page = coll_return[coll_depth()]; /* the page it was opened from */
    }
    else if (panel == DISCOVER && discover.typing && discover.n) discover.typing = false; /* to the books found */
    else {
        if (panel == NOTES && notes_from_home) details = -1, notes_from_home = false;
        panel = NO_PANEL;
    }
}

static void zone_chosen(int i)
{
    (void)ereaderos_config_set("zone", cities[i].name);
    stats_stale = true, panel = setup_on ? SETUP : NO_PANEL;
    apply_settings();
    draw(SCREEN);
}
static void on_zone(struct ui_touch t)
{
    int list[CITIES];
    if (press_back(t)) { close_panel(); draw(BELOW); return; }
    if (zone_region < 0) {
        for (int r = 0; r < REGIONS; ++r)
            if (press(t, panel_row((size_t)r))) {
                size_t n = region_cities(r, list), at = 0;
                if (n == 1) { zone_chosen(list[0]); return; } /* UTC is a choice of its own */
                while (at < n && list[at] != city_now()) ++at;
                zone_region = r, panel_page = at < n ? at / panel_rows(n) : 0; /* opens where the city in use is */
                draw(BELOW);
                return;
            }
        return;
    }
    size_t n = region_cities(zone_region, list), shown = panel_rows(n);
    if (turn(t, &panel_page, panel_pages(n))) return;
    for (size_t k = 0; k < shown && panel_page * shown + k < n; ++k)
        if (press(t, panel_row(k))) { zone_chosen(list[panel_page * shown + k]); return; }
}

static void on_setup(struct ui_touch t)
{
    if (setup_step && press_back(t)) { close_panel(); draw(BELOW); return; }
    if (press_icon(t, DONE)) {
        if (setup_step < 2) ++setup_step;
        else { (void)ereaderos_config_set("setup", "1"); setup_on = false, panel = NO_PANEL, tab = HOME; }
        draw(BELOW);
        return;
    }
    if (setup_step == 0 && press(t, setup_row())) { zone_open(); draw(BELOW); return; }
    if (setup_step == 1 && press(t, setup_row())) { panel = NO_PANEL, tab = SETTINGS, settings_page = WIFI_PAGE; draw(BELOW); }
}

static void pin_done(void) /* right: the page it was asked for */
{
    if (pin.ask == PIN_UNLOCK) {
        (void)unlink(EREADEROS_LOCKED);
        panel = setup_on ? SETUP : NO_PANEL, pin.wrong = 0;
        if (*pin.resume) { page_unseen = true; char path[4096]; snprintf(path, sizeof path, "%s", pin.resume); *pin.resume = '\0'; load(); open_path(path, format_of(path), nullptr); return; }
        draw(SCREEN);
        return;
    }
    if (pin.ask == PIN_OFF) { (void)ereaderos_config_set("pin", ""), panel = NO_PANEL; draw(BELOW); return; }
    pin_open(PIN_NEW); /* the old one was right: a new one */
    draw(BELOW);
}
static void on_pin(struct ui_touch t)
{
    if (pin.ask != PIN_UNLOCK && press_back(t)) { panel = NO_PANEL; draw(BELOW); return; }
    for (int k = 0; k < 12; ++k) {
        if (!press(t, pin_key(k))) continue;
        if (pin.wait_until > time(nullptr)) { draw(BELOW); return; } /* the wait says how long */
        size_t n = strlen(pin.typed);
        *pin.note = '\0';
        if (k == 11) { if (n) pin.typed[n - 1] = '\0'; }
        else if (k != 9) { if (n < 8) pin.typed[n] = (char)(k == 10 ? '0' : '1' + k), pin.typed[n + 1] = '\0'; }
        else if (n < 4) snprintf(pin.note, sizeof pin.note, "4 to 8 digits");
        else if (pin.ask == PIN_NEW) { snprintf(pin.first, sizeof pin.first, "%s", pin.typed); pin_open(PIN_AGAIN); }
        else if (pin.ask == PIN_AGAIN) {
            if (strcmp(pin.first, pin.typed)) { pin_open(PIN_NEW); snprintf(pin.note, sizeof pin.note, "They differ. Choose it again."); }
            else { /* kept as a salted hash, never its digits */
                char salt[17], kept[64];
                unsigned long long random = (unsigned long long)time(nullptr);
                int noise = open("/dev/urandom", O_RDONLY | O_CLOEXEC); /* the kernel's randomness; the clock only if it had none */
                if (noise >= 0) (void)!read(noise, &random, sizeof random), close(noise);
                snprintf(salt, sizeof salt, "%016llx", random);
                snprintf(kept, sizeof kept, "%s:%016llx", salt, ereaderos_pin_hash(salt, pin.typed));
                (void)ereaderos_config_set("pin", kept), panel = NO_PANEL;
            }
        }
        else if (ereaderos_pin_right(pin.typed)) { memset(pin.typed, 0, sizeof pin.typed); pin_done(); return; }
        else {
            *pin.typed = '\0';
            snprintf(pin.note, sizeof pin.note, "Wrong PIN");
            if (++pin.wrong >= 5) pin.wait_until = time(nullptr) + (30 << (pin.wrong - 5 < 5 ? pin.wrong - 5 : 5)); /* 30 s, doubling to 16 min */
        }
        draw(BELOW);
        return;
    }
}

static void on_panel(struct ui_touch t)
{
    if (panel == DISCOVER) { on_discover(t); return; }
    if (panel == PICK_ZONE) { on_zone(t); return; }
    if (panel == SETUP) { on_setup(t); return; }
    if (panel == PIN_PAD) { on_pin(t); return; }
    if (panel == NAME_COLLECTION) {
        if (press_back(t)) { close_panel(); draw(BELOW); return; }
        int k = key_hit(t, new_name, sizeof new_name);
        if (k == 2) { /* a name to fix stays, with what is wrong under it */
            char full[200];
            snprintf(full, sizeof full, "%s%s%s", details < 0 && *coll_scope ? coll_scope : "", details < 0 && *coll_scope ? "/" : "", new_name); /* made where the picker stands */
            int made = *new_name ? collections_add(full, details >= 0 ? at(list.items[details].path) : nullptr) : -3;
            snprintf(panel_note, sizeof panel_note, "%s", made == -3 ? "Type a name first." : made == -2 ? "A collection has this name." : made ? "Could not save." : "");
            if (!made) panel = details >= 0 ? PICK_COLLECTIONS : PICK_SHELF;
            draw(BELOW);
        } else if (k) *panel_note = '\0', typed();
        return;
    }
    if (press_back(t)) { close_panel(); draw(BELOW); return; }
    if (panel == LINE_STYLE) {
        for (int i = 0; i < LINES; ++i)
            if (press(t, line_card(i))) { set_setting("line", i); apply_settings(); draw(SCREEN); return; }
        return;
    }
    if (panel == ARRANGE) {
        struct layout *o = &layouts[BLOCKS];
        bool reset = press_icon(t, DONE);
        if (reset) { (void)ereaderos_config_set(o->key, o->own); layouts_read(); }
        for (size_t i = 0; !reset && o->now[i]; ++i)
            if (press(t, arrange_row(i))) { o->now[i] ^= 0x20; (void)ereaderos_config_set(o->key, o->now); break; }
        home_top = home_depth = 0;
        if (reset || t.gesture == UI_TAP || t.gesture == UI_HOLD) draw(BELOW);
        return;
    }
    if (panel == NOTES) {
        const struct note *notes;
        size_t n = notes_list(&notes);
        const struct item *it = &list.items[details];
        if (n && press_icon(t, DONE)) {
            snprintf(panel_note, sizeof panel_note, notes_save(at(it->path), at(it->title), at(it->detail)) ? "Could not save" : "Saved in ereaderos/notes");
            draw(BELOW);
        } else (void)turn(t, &panel_page, (n + NOTES_SHOWN - 1) / NOTES_SHOWN);
        return;
    }
    if (panel == PICK_ORDER) {
        for (size_t i = 0; i < 3; ++i)
            if (press(t, panel_row(i))) { order = (enum order)i, panel = NO_PANEL, page = 0; refine(); draw(BELOW); return; }
        return;
    }
    bool shelves = panel == PICK_SHELF;
    size_t rows[256], fixed = shelves && !*coll_scope ? COLLECTION : 0;
    size_t listed = shelves ? coll_rows(rows, 256) : collections_count(), n = fixed + listed + 1;
    for (size_t i = 0; !shelves && i < listed; ++i) rows[i] = i;
    if (turn(t, &panel_page, panel_pages(n))) return;
    size_t shown = panel_rows(n);
    for (size_t k = 0; k < shown && panel_page * shown + k < n; ++k) {
        size_t i = panel_page * shown + k;
        struct ui_box b = panel_row(k);
        bool collection = i >= fixed && i + 1 < n, all = collection && *coll_scope && i == fixed;
        size_t c = collection ? rows[i - fixed] : 0;
        /* KOReader makes Favorites again on every start, so it is never offered for deletion. */
        if (collection && !all && strcmp(collections_key(c), "favorites") && hold(t, b)) { asked_collection = c; dialog = ASK_COLLECTION; draw(BELOW); return; }
        if (!press(t, b)) continue;
        if (i + 1 == n) { panel = NAME_COLLECTION; *new_name = *panel_note = '\0'; key_layer = 1; draw(BELOW); return; }
        if (shelves && collection && !all && coll_nested(c)) { coll_return[coll_depth()] = panel_page, snprintf(coll_scope, sizeof coll_scope, "%s", collections_key(c)), panel_page = 0; draw(BELOW); return; }
        if (panel == PICK_COLLECTIONS) {
            const char *book = at(list.items[details].path);
            if (collections_put(collections_key(c), book, !collections_has(c, book))) unsaved();
        } else {
            shelf = collection ? COLLECTION : (enum shelf)i, *coll_scope = '\0';
            if (collection) snprintf(shelf_name, sizeof shelf_name, "%s", collections_key(c));
            panel = NO_PANEL;
            page = 0;
            refine();
        }
        draw(BELOW);
        return;
    }
}

static void show_details(uint32_t index)
{
    struct item *it = &list.items[index];
    if (it->kind != BOOK) return;
    details = (int)index;
    if (tab == FILES) details_facts();
    draw(BELOW);
}

/* The key nearest a finger on the keyboard, so a touch between keys or at a row's end still types:
 * its box, and what it does ('\n' the action, '\b' delete, '\x0e' shift or the other symbols, '\x0f' letters or symbols,
 * else the character). */
static char key_at(int x, int y, struct ui_box *box)
{
    int r = (y - KEYS_Y) / KEYCAP;
    if (r >= 4) return *box = x < MODE.x + MODE.w ? MODE : x >= ENTER.x ? ENTER : SPACE, x < MODE.x + MODE.w ? '\x0f' : x >= ENTER.x ? '\n' : ' ';
    if (r == 3 && x < SHIFT.x + SHIFT.w) return *box = SHIFT, '\x0e';
    if (r == 3 && x >= ERASE.x) return *box = ERASE, '\b';
    const char *keys = key_layers[key_layer][r < 0 ? 0 : r];
    int n = (int)strlen(keys), w = UI_W / 10, i = (x - (UI_W - n * w) / 2) / w;
    i = x < (UI_W - n * w) / 2 ? 0 : i >= n ? n - 1 : i;
    *box = key_box(r < 0 ? 0 : r, i);
    return keys[i];
}

/* A key goes down on the keyboard and edits `text`: 1 when it changed, 2 for the action key, 0 otherwise. */
static int key_hit(struct ui_touch t, char *text, size_t size)
{
    if (t.gesture != UI_KEY) return 0;
    size_t n = strlen(text);
    char c = key_at(t.x, t.y, &key_down);
    draw_keys(keys_enter), (void)ui_show(key_down, UI_FAST); /* the press shows before anything else is drawn */
    if (c == '\n') return 2;
    if (c == '\b') { if (n) text[n - 1] = '\0'; return 1; }
    if (c == '\x0e') { key_layer ^= 1; return 1; } /* shift, or one symbols layer to the other */
    if (c == '\x0f') { key_layer = key_layer >= 2 ? 0 : 2; return 1; }
    if (n + 1 < size) text[n] = c, text[n + 1] = '\0';
    if (key_layer == 1) key_layer = 0;
    return 1;
}

/* After a key: the page is drawn again. The words typed show in the fast black and white mode, what they
 * change below settles behind, and nothing is waited on, so typing never stalls. Once the keys rest, the
 * field and keyboard settle to their true grays. */
static int64_t typing_rests_at;
static int64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static void typed(void)
{
    hushed = true, draw(BELOW), hushed = false;
    (void)ui_show((struct ui_box){ 0, BAR, UI_W, typed_bottom - BAR }, UI_FAST);
    if (typed_bottom < KEYS_Y) (void)ui_show((struct ui_box){ 0, typed_bottom, UI_W, KEYS_Y - typed_bottom }, UI_SETTLE);
    (void)ui_show((struct ui_box){ 0, KEYS_Y, UI_W, UI_H - KEYS_Y }, UI_FAST);
    typing_rests_at = now_ms() + 600;
}
static void typing_rest(void)
{
    typing_rests_at = 0;
    if (!typing() || key_down.w) return;
    (void)ui_show((struct ui_box){ 0, BAR, UI_W, typed_bottom - BAR }, UI_SETTLE);
    (void)ui_show((struct ui_box){ 0, KEYS_Y, UI_W, UI_H - KEYS_Y }, UI_SETTLE);
}

/* The finger is off the key: it is drawn as it rests. */
static void key_lifted(void)
{
    if (!key_down.w) return;
    struct ui_box b = key_down;
    key_down = (struct ui_box){};
    if (typing()) hushed = true, draw(BELOW), hushed = false, (void)ui_show(b, UI_FAST), typing_rests_at = now_ms() + 600;
}

static void on_keys(struct ui_touch t)
{
    int k = key_hit(t, query, sizeof query);
    if (press_back(t)) { end_search(); draw(BELOW); return; }
    if (k == 2) { if (list.shown) open_book(&list.items[list.view[0]], nullptr); return; }
    if (!k) { /* a hold first, as in the Library: the press under it would open the book */
        for (size_t i = 0; i < list.shown && i < search_rows(); ++i)
            if (hold(t, row((int)i))) { show_details(list.view[i]); return; }
            else if (press(t, row((int)i))) { open_book(&list.items[list.view[i]], nullptr); return; }
        return;
    }
    refine();
    typed();
}

/* Swipes and the pager turn pages; returns true when the touch was one. */
static bool turn(struct ui_touch t, size_t *now, size_t all)
{
    bool more = *now + 1 < all;
    if (more && (t.gesture == UI_LEFT_SWIPE || press_icon(t, NEXT))) ++*now;
    else if (*now && (t.gesture == UI_RIGHT_SWIPE || press_icon(t, PREVIOUS))) --*now;
    else return t.gesture == UI_LEFT_SWIPE || t.gesture == UI_RIGHT_SWIPE;
    draw(BELOW);
    return true;
}
static bool on_pages(struct ui_touch t) { return turn(t, &page, pages()); }

static void on_library(struct ui_touch t)
{
    if (searching) { on_keys(t); return; }
    if (on_pages(t)) return;
    if (press_shape(t, FILTER, (struct ui_box){ M - 16, FILTER.y + 8, 340, FILTER.h - 16 }, RADIUS)) { panel = PICK_SHELF; panel_page = 0; draw(BELOW); return; }
    if (press_icon(t, VIEW)) { grid = !grid; set_setting("library_grid", grid); page = 0; draw(BELOW); return; }
    if (press_shape(t, SORT, (struct ui_box){ SORT.x + SORT.w - 260, SORT.y + 8, 276, SORT.h - 16 }, RADIUS)) { panel = PICK_ORDER; draw(BELOW); return; }
    size_t first = page * per_page();
    for (size_t i = first; i < list.shown && i < first + per_page(); ++i) {
        struct ui_box b = grid ? cell(i - first) : row((int)(i - first));
        if (grid ? hold_cover(t, b, b.x, b.y, COVER_W, COVER_H) : hold(t, b)) { show_details(list.view[i]); return; }
        if (grid ? press_cover(t, b, b.x, b.y, COVER_W, COVER_H) : press(t, b)) { open_book(&list.items[list.view[i]], nullptr); return; }
    }
}

static void on_files(struct ui_touch t)
{
    if (on_pages(t)) return;
    if (strcmp(folder, LIBRARY) && press_back(t)) { *strrchr(folder, '/') = '\0'; page = 0; load(); draw(BELOW); return; }
    size_t first = page * per_page();
    for (size_t i = first; i < list.shown && i < first + per_page(); ++i) {
        struct ui_box b = row((int)(i - first));
        const struct item *it = &list.items[list.view[i]];
        if (it->kind == OTHER) continue; /* not a book: nothing to open, so no press shows */
        if (hold(t, b)) { show_details(list.view[i]); return; }
        if (!press(t, b)) continue;
        if (it->kind == BOOK) open_book(it, nullptr);
        else if (it->kind == FOLDER) { snprintf(folder, sizeof folder, "%s", at(it->path)); page = 0; load(); draw(BELOW); }
        return;
    }
}

/* An app, the same from Home and from Apps: Discover is a page inside Apps, no program, so its Back says Apps. */
static void open_app(const struct app *a)
{
    if (!strcmp(a->exec, "ereaderos:discover")) { if (tab != APPS) tab = APPS, load(); discover_open(); return; }
    busy("Opening…");
    start(a, nullptr);
}

static void on_apps(struct ui_touch t)
{
    if (turn(t, &app_page, app_pages())) return;
    for (size_t k = 0, i = app_page * app_rows(); k < app_rows() && i < app_count; ++k, ++i)
        if (press(t, row((int)k))) { open_app(&apps[i]); return; }
}

static void open_terminal(void)
{
    busy("Opening…");
    for (size_t a = 0; a < app_count && !launching; ++a) if (apps[a].terminal) start(&apps[a], nullptr);
}

static void wifi_toggle(void)
{
    char reply[16];
    bool on = !wifi_on();
    (void)ereaderos_request(on ? "wifi on" : "wifi off", reply, sizeof reply);
    if (!on) wifi_forget_events(), net_count = 0, *wifi_ssid = '\0';
    *wifi_note = '\0';
}

static void on_join(struct ui_touch t)
{
    if (press_icon(t, SHOW)) { show_password = !show_password; draw(BELOW); return; }
    int k = key_hit(t, password, sizeof password);
    if (k == 2) {
        if (strlen(password) < 8) { snprintf(wifi_note, sizeof wifi_note, "A Wi-Fi password has at least 8 characters."); draw(BELOW); return; }
        wifi_join(join_ssid, password, join_secured);
        if (!strcmp(retype, join_ssid)) *retype = '\0'; /* its new password is on its way */
        memset(password, 0, sizeof password);
        settings_page = WIFI_PAGE;
        draw(BELOW);
    } else if (k) typed();
}

static void arrange(void) { panel = ARRANGE; panel_page = 0; draw(BELOW); }

/* Asks the daemon to sleep now; false when it could not be asked or says the sleep failed. */
static bool slept(void)
{
    char reply[64];
    return ereaderos_request("sleep", reply, sizeof reply) >= 0 && strncmp(reply, "failed", 6);
}

static void on_settings(struct ui_touch t)
{
    char reply[64];
    struct entry e[18];
    size_t n = settings_entries(e);
    if (setup_on && settings_page == WIFI_PAGE && press_back(t)) { settings_page = TOP, panel = SETUP; draw(BELOW); return; } /* back to the first start */
    if (settings_page != TOP && press_back(t)) { settings_page = page_up(); draw(BELOW); return; }
    if (settings_page == JOIN_PAGE) { on_join(t); return; }
    for (size_t i = 0; i < n; ++i) {
        if (is_step(e[i].act)) { /* one back or one on, the whole day round */
            struct ui_box b = entry_box(e, n, i);
            int by = press_icon(t, step_back(b)) ? -1 : press_icon(t, step_on(b)) ? 1 : 0;
            if (!by) continue;
            const char *key = e[i].act == NIGHT_FROM ? "dark_from" : "dark_to";
            set_setting(key, (setting(key, e[i].act == NIGHT_FROM ? 20 : 7) + 24 + by) % 24);
            (void)ereaderos_config_set("dark_hold", "0"); /* a hold was timed to the old schedule: the new one rules */
            apply_settings();
            draw(SCREEN);
            return;
        }
        if (e[i].act <= INFO || !press(t, entry_box(e, n, i))) continue;
        if (is_choice(e[i].act)) { choosing = e[i].act, choice_title = e[i].name, choice_parent = settings_page, settings_page = CHOICE_PAGE; draw(BELOW); return; }
        switch (e[i].act) {
        case PICK: {
            size_t k = e[i].arg;
            switch (choosing) {
            case TEXT_SIZE: set_setting("interface_size", (int[]){ 2, 0, 1 }[k]); page = 0; break;
            case NIGHT_MODE: set_setting("dark", (int)k), (void)ereaderos_config_set("dark_hold", "0"); break;
            case SLEEP_STEP: set_sleep(sleep_steps[k]); break;
            case SLEEP_SCREEN: set_setting("sleep_cover", (int)k), (void)mkdir(PICTURES, 0755), start_covers(); break;
            case SLEEP_STYLE: set_setting("sleep_style", (int)k), start_covers(); break;
            case BOOK_SPOT: set_setting("book_middle", !k); break;
            default: grid = !k, set_setting("library_grid", grid); break;
            }
            apply_settings();
            draw(SCREEN); /* the check moves, and what the choice changes shows */
            return;
        }
        case CONTRAST: flip("contrast", 0); apply_settings(); draw(SCREEN); return;
        case CLOCK_24: flip("clock_12", 0); draw(SCREEN); return;
        case COVER_SWITCH: flip("cover", 1); break;
        case DISPLAY_OPEN: settings_page = DISPLAY_PAGE; break;
        case LOCALSEND_OPEN: settings_page = LOCALSEND_PAGE; break;
        case SOURCES_OPEN: settings_page = SOURCES_PAGE; break;
        case DICT_OPEN: settings_page = DICT_PAGE; break;
        case DICT_GET:
            if (dict_there(e[i].arg)) { asked_dict = e[i].arg, dialog = ASK_DICT; break; }
            if (discover.job >= 0) return; /* one at a time; the page says what it waits on */
            {
                char *argv[] = { "ereaderos-discover", "dictionary", (char *)ereaderos_dictionaries[e[i].arg].id, nullptr };
                if (discover_run(argv)) dict_coming = e[i].arg, snprintf(discover.state, sizeof discover.state, "0 0");
            }
            break;
        case WIFI_OPEN: settings_page = WIFI_PAGE, wifi_from = TOP; *wifi_note = '\0'; wifi_refresh(); wifi_scan(); break;
        case WIFI_SWITCH: wifi_toggle(); break;
        case WIFI_SCAN: wifi_scan(); break;
        case RECEIVE_SWITCH:
            flip("localsend", 1);
            (void)ereaderos_request(setting("localsend", 1) ? "localsend on" : "localsend off", reply, sizeof reply);
            break;
        case NETWORK: {
            const struct network *w = &nets[e[i].arg];
            char command[32];
            if (w->current || (t.gesture == UI_HOLD && w->id >= 0)) { forget_id = w->id; dialog = ASK_FORGET; break; }
            if (w->id >= 0 && !strcmp(w->ssid, retype)) {
                /* its saved password is wrong: a new one is asked for, and replaces the saved profile only once it joins */
            } else if (w->id >= 0) {
                snprintf(command, sizeof command, "SELECT_NETWORK %d", w->id);
                (void)ereaderos_wpa(command, reply, sizeof reply);
                snprintf(join_ssid, sizeof join_ssid, "%s", w->ssid);
                snprintf(wifi_note, sizeof wifi_note, "Joining %s…", w->ssid);
                join_at = time(nullptr), join_typed = false;
                break;
            }
            snprintf(join_ssid, sizeof join_ssid, "%s", w->ssid);
            join_secured = w->secured;
            if (!w->secured) { wifi_join(join_ssid, "", false); break; }
            *password = '\0';
            *wifi_note = '\0';
            show_password = false;
            key_layer = 0;
            settings_page = JOIN_PAGE;
            draw(BELOW);
            return;
        }
        case LIGHT: sheet = true; draw(OPEN_SHEET); return;
        case SLEEP_PAGE: settings_page = SLEEP; break;
        case TIME_PAGE: settings_page = TIME; break;
        case ABOUT_PAGE: settings_page = ABOUT; break;
        case ADVANCED_PAGE: settings_page = ADVANCED; break;
        case STATUS_OPEN: settings_page = STATUS_PAGE; break;
        case UPDATE_OPEN: settings_page = UPDATE_PAGE; break;
        case UPDATE_CHECK: if (*wifi_ssid) update_run("check", nullptr); else settings_page = WIFI_PAGE, wifi_from = UPDATE_PAGE; break;
        case UPDATE_INSTALL: update_run("install", nullptr); break;
        case UPDATE_FILE: update_run("install", update.file); break;
        case SLEEP_NOW_ACT: if (!slept()) draw(SCREEN), busy("Could not sleep"); return;
        case TERMINAL: open_terminal(); if (launching) return; break;
        case HOME_BLOCKS: arrange(); return;
        case PERSONAL_OPEN: settings_page = PERSONAL_PAGE; break;
        case LINE_OPEN: panel = LINE_STYLE; break;
        case ZONE: zone_open(); break;
        case RESET_ORDER:
            for (int o = TAB_ORDER; o <= CONTROLS; ++o) (void)ereaderos_config_set(layouts[o].key, layouts[o].own);
            layouts_read();
            break;
        case SHOW_DATE: flip("show_date", 1); draw(SCREEN); return;
        case SHOW_PERCENT: flip("show_percent", 1); draw(SCREEN); return;
        case PIN_SWITCH: pin_open(ereaderos_pin_set() ? PIN_OFF : PIN_NEW); draw(BELOW); return;
        case PIN_CHANGE: pin_open(PIN_OLD); draw(BELOW); return;
        case SOURCE_STANDARD: case SOURCE_GUTENBERG: /* Discover starts again from what is on */
            flip(e[i].act == SOURCE_STANDARD ? "discover_standard" : "discover_gutenberg", e[i].act == SOURCE_STANDARD);
            discover_stop(), discover.n = 0, discover.about = SIZE_MAX, discover.telling = false;
            draw(SCREEN);
            return;
        case REFRESH: draw(SCREEN); return;
        case RESTART: dialog = ASK_RESTART; break;
        case BACKUP: busy(settings_backup() ? "Settings saved" : "Could not save settings"); draw(BELOW); return;
        case RESTORE: dialog = ASK_RESTORE; break;
        case RESET_SETTINGS: dialog = ASK_RESET; break;
        case ERASE_ALL: dialog = ASK_ERASE; break;
        case POWER_OFF: dialog = ASK_POWER_OFF; break;
        case KINDLE_SOFTWARE: dialog = ASK_KINDLE; break;
        default: break;
        }
        draw(BELOW);
        return;
    }
}

/* Night mode from quick controls. On a schedule, the other state holds until the schedule next changes, and
 * the schedule stays; otherwise it is simply on or off. */
static void toggle_night(void)
{
    if (setting("dark", 0) != 2) { set_setting("dark", !night_shown); return; }
    time_t now = time(nullptr), until;
    struct tm tm;
    char hold[32];
    long long held = 0;
    /* A hold is always the other state from the schedule's, which cannot change before it ends: a second tap ends it. */
    if (!ereaderos_config_get("dark_hold", hold, sizeof hold) && sscanf(hold, "%lld", &held) == 1 && now < (time_t)held) {
        (void)ereaderos_config_set("dark_hold", "0");
        return;
    }
    if (!localtime_r(&now, &tm)) return;
    tm.tm_hour = night_shown ? setting("dark_to", 7) : setting("dark_from", 20), tm.tm_min = tm.tm_sec = 0, tm.tm_isdst = -1;
    if ((until = mktime(&tm)) <= now) until += 24 * 3600;
    snprintf(hold, sizeof hold, "%lld:%d", (long long)until, !night_shown);
    (void)ereaderos_config_set("dark_hold", hold);
}
static bool press_control(struct ui_touch t, int c) { int i = control_place(c); return press_shape(t, toggle_box(i), toggle_face(i), 52); }

static void on_sheet(struct ui_touch t)
{
    int level = ereaderos_light_get();
    bool touch = t.gesture == UI_TAP || t.gesture == UI_HOLD;
    if (t.gesture == UI_UP_SWIPE || (touch && ui_inside(HANDLE, t.x, t.y)) || (touch && !ui_inside(SHEET, t.x, t.y))) {
        sheet = false;
        draw(tab == SETTINGS ? SCREEN : OPEN_SHEET);  /* Settings shows what the sheet changed */
        return;
    }
    static const enum page_id behind[] = { WIFI_PAGE, DISPLAY_PAGE, SLEEP, TOP, ADVANCED };
    for (int i = 0; i < 5 && t.gesture == UI_HOLD; ++i)
        if (press_shape(t, toggle_box(i), toggle_face(i), 52)) {
            int c = control_at(i);
            sheet = false;
            if (c == 3) { dialog = ASK_POWER_OFF; draw(BELOW); return; }
            details = -1, panel = NO_PANEL, stats_open = false, tab = SETTINGS, settings_page = behind[c], wifi_from = TOP;
            if (c == 0) wifi_refresh(), wifi_scan();
            load();
            draw(BELOW);
            return;
        }
    if (press_shape(t, DIMMER, shrink(DIMMER, 0, 12), RADIUS)) level = t.gesture == UI_HOLD ? 0 : level - 1;
    else if (press_shape(t, BRIGHTER, shrink(BRIGHTER, 0, 12), RADIUS)) level = t.gesture == UI_HOLD ? EREADEROS_LIGHT_MAX : level + 1;
    else if (press_control(t, 0)) { wifi_toggle(); draw(OPEN_SHEET); return; }
    else if (press_control(t, 1)) { toggle_night(); apply_settings(); draw(SCREEN); return; }
    else if (press_control(t, 2)) { next_sleep(); draw(SHEET); return; }
    else if (press_control(t, 3)) { /* the page under the sheet is drawn, not shown: the sleep screen keeps it for the wake, in one flash */
        sheet = false, hushed = true, draw(SCREEN), hushed = false;
        if (!slept()) draw(SCREEN), busy("Could not sleep"); /* the panel still shows the sheet */
        return;
    }
    else if (press_control(t, 4)) { sheet = false; details = -1; panel = NO_PANEL; stats_open = false; tab = SETTINGS; settings_page = TOP; load(); draw(BELOW); return; }
    else return;
    (void)ereaderos_light_set(level < 0 ? 0 : level > EREADEROS_LIGHT_MAX ? EREADEROS_LIGHT_MAX : level);
    draw(SHEET);
}

static void open_shelf(enum shelf which, enum order by)
{
    tab = LIBRARY_TAB, shelf = which, order = by, page = 0;
    load();
    draw(BELOW);
}

/* A screen on starts at the first block that did not fit; back returns where it came from. */
static void home_scroll(bool on)
{
    if (!on) {
        if (!home_depth) return;
        home_top = home_back[--home_depth];
    } else {
        size_t i = 1;
        while (i < block_count && blocks[i].box.y + blocks[i].box.h <= NAV) ++i;
        if (home_top + i >= home_blocks || home_depth >= sizeof home_back / sizeof *home_back) return;
        home_back[home_depth++] = home_top;
        home_top += i;
    }
    draw(BELOW);
}

static void on_shelf(struct ui_touch t, int y, size_t k)
{
    size_t pages = (shelves.n[k] + SHELF - 1) / SHELF, *now = &shelves.page[k];
    struct ui_box label = { M - 16, y - 4, UI_W / 2, LABEL_H + 8 };
    bool more = *now + 1 < pages;
    bool arrows = pages > 1 && y + LABEL_H + 56 < NAV; /* only where draw_shelf drew them */
    if (more && (t.gesture == UI_LEFT_SWIPE || (arrows && press_icon(t, shelf_turn(y, true))))) ++*now;
    else if (*now && (t.gesture == UI_RIGHT_SWIPE || (arrows && press_icon(t, shelf_turn(y, false))))) --*now;
    else {
        for (size_t i = *now * SHELF; i < shelves.n[k] && i < (*now + 1) * SHELF; ++i) {
            struct ui_box b = shelf_box(y, i % SHELF);
            if (hold_cover(t, b, b.x, b.y, COVER_W, COVER_H)) { show_details(shelves.books[k][i]); return; }
            if (press_cover(t, b, b.x, b.y, COVER_W, COVER_H)) { open_book(&list.items[shelves.books[k][i]], nullptr); return; }
        }
        if (press(t, label)) open_shelf(k == NEW_SHELF ? NEW : k == NEAR_SHELF ? READING : ALL, BY_RECENT);
        return;
    }
    draw((struct ui_box){ 0, y, UI_W, (y + LABEL_H + 8 + SHELF_H < NAV ? y + LABEL_H + 8 + SHELF_H : NAV) - y });
}

static void on_home(struct ui_touch t)
{
    if (!list.shown) return;
    if (t.gesture == UI_UP_SWIPE || t.gesture == UI_DOWN_SWIPE) { home_scroll(t.gesture == UI_UP_SWIPE); return; }
    size_t i = 0;
    while (i < block_count && !ui_inside(blocks[i].box, t.x, t.y)) ++i;
    if (i == block_count) return;
    struct ui_box b = blocks[i].box, label = { M - 16, b.y - 4, UI_W - 2 * M + 32, LABEL_H + 8 };
    char id = blocks[i].id;
    bool touch = t.gesture == UI_TAP || t.gesture == UI_HOLD;
    /* A tap on what is cut off turns to it, but its heading, arrows and all, is whole and
     * works at once; a hold on a heading arranges them. */
    if (b.y + b.h > NAV && touch && (id == 'c' || t.y >= b.y + LABEL_H + 4)) { home_scroll(true); return; } /* the cover has no heading */
    if (id != 'c' && id != '+' && t.gesture == UI_HOLD && t.y < b.y + LABEL_H) { arrange(); return; }
    switch (id) {
    case 'c':
        if (hold_cover(t, b, M, b.y, HERO_W, HERO_H)) show_details(shelves.lead);
        else if (press_cover(t, b, M, b.y, HERO_W, HERO_H)) open_book(&list.items[shelves.lead], nullptr);
        return;
    case 'r': on_shelf(t, b.y, RECENT_SHELF); return;
    case 'n': on_shelf(t, b.y, NEW_SHELF); return;
    case 'f': on_shelf(t, b.y, NEAR_SHELF); return;
    case 'w': if (press_shape(t, b, shrink(b, M - 16, -8), RADIUS)) stats_open = true, draw(BELOW); return;
    case 'q':
        if (!press_shape(t, b, shrink(b, M - 16, -8), RADIUS)) return;
        details = day_book();
        details_facts();
        panel = NOTES, panel_page = 0, *panel_note = '\0', notes_from_home = true;
        draw(BELOW);
        return;
    case 'k':
        if (press(t, label)) { panel = PICK_SHELF, panel_page = 0, tab = LIBRARY_TAB; load(); draw(BELOW); return; }
        for (size_t c = 0; c < collections_count() && c < 4; ++c)
            if (press(t, (struct ui_box){ 0, b.y + LABEL_H + (int)c * BLOCK_ROW, UI_W, BLOCK_ROW })) {
                snprintf(shelf_name, sizeof shelf_name, "%s", collections_key(c));
                open_shelf(COLLECTION, BY_RECENT);
                return;
            }
        return;
    case 'a':
        if (press(t, label)) { tab = APPS; load(); draw(BELOW); return; }
        for (size_t a = 0; a < app_count && a < 5; ++a)
            if (press_shape(t, app_box(b.y, a), shrink(app_box(b.y, a), 8, 0), RADIUS)) { open_app(&apps[a]); return; }
        return;
    default: if (press_shape(t, b, (struct ui_box){ UI_W / 2 - 180, b.y + 8, 360, b.h - 16 }, RADIUS)) arrange();
    }
}

static void drag_over(struct layout *o, size_t n, bool across) { drag.over = o, drag.n = n, drag.across = across; }

static void drag_sources(struct ui_touch t)
{
    drag = (typeof(drag)){};
    if (dialog || *recovered || typing()) return;
    if (sheet) {
        drag_over(&layouts[CONTROLS], 5, true);
        for (size_t i = 0; i < 5; ++i) drag.box[i] = toggle_box((int)i), drag.place[i] = (uint8_t)i;
    } else if (!page_back && line < STRIP && ui_inside(NAVBAR, t.x, t.y)) {
        drag_over(&layouts[TAB_ORDER], TABS, true);
        for (size_t i = 0; i < TABS; ++i) drag.box[i] = shrink(slot_box(FIRST_PLACE + (int)i, NAVBAR), 24, 12), drag.place[i] = (uint8_t)i;
    } else if (panel == ARRANGE) {
        drag_over(&layouts[BLOCKS], strlen(layouts[BLOCKS].now), false);
        for (size_t i = 0; i < drag.n; ++i) drag.box[i] = shrink(arrange_row(i), M / 2, 4), drag.place[i] = (uint8_t)i;
    } else if (tab == HOME && !panel && !stats_open && details < 0 && list.shown) {
        drag_over(&layouts[BLOCKS], 0, false);
        for (size_t i = 0; i < block_count && blocks[i].id != '+'; ++i) {
            if (blocks[i].box.y + blocks[i].box.h > NAV) break;
            drag.box[drag.n] = (struct ui_box){ M / 2, blocks[i].box.y - 16, UI_W - M, blocks[i].box.h + 32 };
            drag.place[drag.n++] = (uint8_t)(strchr(layouts[BLOCKS].now, blocks[i].id) - layouts[BLOCKS].now);
        }
    }
}

static bool on_drag(struct ui_touch t)
{
    if (t.gesture == UI_LIFT) {
        drag_sources(t);
        size_t i = 0;
        while (i < drag.n && !ui_inside(drag.box[i], t.x, t.y)) ++i;
        if (i >= drag.n) { drag.over = nullptr; return true; }
        drag.from = drag.to = i;
        ui_frame(drag.box[i], 4, RADIUS, 0);
        (void)ui_show(drag.box[i], UI_FAST);
        return true;
    }
    if (!drag.over) return t.gesture == UI_DRAG;
    /* Where the finger is now, the lift included: a last quick move before it is not lost. */
    drag.moved |= abs(t.to_x - t.x) >= 40 || abs(t.to_y - t.y) >= 40;
    size_t to = 0;
    while (to < drag.n && (drag.across ? t.to_x > drag.box[to].x + drag.box[to].w / 2 : t.to_y > drag.box[to].y + drag.box[to].h / 2)) ++to;
    if (t.gesture == UI_DRAG) {
        if (!drag.moved || to == drag.to) return true;
        drag.to = to;
        if (drag.mark.w) ui_fill(drag.mark, 255), (void)ui_show(drag.mark, UI_FAST);
        drag.mark = (struct ui_box){};
        if (to == drag.from || to == drag.from + 1) return true; /* where it stands already */
        struct ui_box b = drag.box[to < drag.n ? to : drag.n - 1];
        int edge = drag.across ? b.x + (to < drag.n ? 0 : b.w) : b.y + (to < drag.n ? 0 : b.h);
        drag.mark = drag.across ? (struct ui_box){ edge - 3, b.y + 8, 6, b.h - 16 } : (struct ui_box){ b.x + 24, edge - 3, b.w - 48, 6 };
        ui_fill(drag.mark, 0);
        (void)ui_show(drag.mark, UI_FAST);
        return true;
    }
    struct layout *o = drag.over;
    drag.over = nullptr;
    if (!drag.moved) { if (t.gesture == UI_NONE) draw(sheet ? OPEN_SHEET : SCREEN); return t.gesture == UI_NONE; } /* a cancel takes the outline away */
    if (t.gesture != UI_NONE && to != drag.from && to != drag.from + 1) /* dropped where it was let go */
        layout_move(o, drag.place[drag.from], to < drag.n ? drag.place[to] : (size_t)drag.place[drag.n - 1] + 1);
    draw(sheet ? OPEN_SHEET : SCREEN);
    return true;
}

/* Takes the reader to a place, to the search, or to the book being read. A hold
 * on a place is its shortcut: Home clears the screen, Apps opens the terminal,
 * Settings opens Wi-Fi. Search is the bottom bar's own mark, one way from every page. */
static void go_to(int slot, bool held, bool along)
{
    if (slot == SEEK && !searching) {
        search_from.tab = tab, search_from.shelf = shelf, search_from.page = page, search_from.settings = settings_page;
        memcpy(search_from.name, shelf_name, sizeof shelf_name), memcpy(search_from.folder, folder, sizeof folder);
    }
    if (slot < 0) return;
    /* The book being read stands in Home's place: a tap opens it, a hold goes Home, and a slide from place to
     * place lands on Home itself. */
    if (slot == FIRST_PLACE + tab_place(HOME) && book_home()) { if (held || along) held = false; else slot = THE_BOOK; }
    if (slot == THE_BOOK) { if (*current.path) dock = false, open_path(current.path, current.format, nullptr); return; }
    enum tab next = slot == SEEK ? LIBRARY_TAB : tab_at(slot - FIRST_PLACE);
    if (next == LIBRARY_TAB && tab == LIBRARY_TAB) shelf = ALL;
    tab = next;
    page = home_top = home_depth = 0;
    memset(shelves.page, 0, sizeof shelves.page);
    details = -1;
    stats_open = dock = false;
    panel = NO_PANEL;
    settings_page = TOP;
    snprintf(folder, sizeof folder, LIBRARY);
    load();
    if (held && tab == HOME) { draw(SCREEN); return; }
    if (slot == SEEK) shelf = ALL, searching = true, *query = '\0', key_layer = 0, refine(); /* all books, whatever shelf was left */
    if (held && tab == APPS) { open_terminal(); if (launching) return; }
    if (held && tab == SETTINGS) settings_page = WIFI_PAGE, wifi_from = TOP, wifi_refresh(), wifi_scan();
    draw(BELOW);
}

static void raise_dock(void)
{
    dock = true;
    draw_dock();
    (void)ui_show(DOCK, UI_SETTLE); /* not awaited: the finger goes on sliding */
}

/* The strip: press, slide to a place and let go. It owns a contact from the first report, so the place is
 * where the finger lifts inside the raised bar, whatever was reported on the way. */
static bool on_slide(struct ui_touch t)
{
    if (t.gesture == UI_LIFT) {
        if (line < STRIP || typing() || (t.y < NAV && !(dock && ui_inside(DOCK, t.x, t.y))) || dialog || sheet || (page_back && !dock)) return false;
        strip = (typeof(strip)){ .owned = true, .raised = dock, .under = -1 };
        return true;
    }
    if (!strip.owned) return false;
    if (t.gesture == UI_PRESS) { /* held still: the bar rises under the finger, to slide along */
        if (!dock) raise_dock(), strip.opened = true;
        return true;
    }
    if (t.gesture == UI_DRAG) {
        int up = t.y - t.to_y;
        if (dock && !strip.opened && abs(t.to_x - t.x) < 40 && abs(t.to_y - t.y) < 40) return true; /* a press that drifts is still a press */
        if (!dock && up > 40) raise_dock(), strip.opened = true; /* rising raises it; a swipe along the strip turns */
        int slot = dock && t.to_y >= DOCK.y - 24 && t.to_y < DOCK.y + DOCK.h + 24 ? slot_at(t.to_x) : -1;
        if (slot == strip.under || !dock) return true;
        strip.under = slot;
        draw_dock();
        if (slot >= 0) dock_mark(slot);
        (void)ui_show(DOCK, UI_FAST);
        return true;
    }
    /* A release picks the place it lifts on, once the finger slid there or the bar was already up. A second
     * finger or a lost touch picks nothing, and its coordinates may be none. */
    int slot = t.gesture != UI_NONE && dock && ui_inside(DOCK, t.to_x, t.to_y) ? slot_at(t.to_x) : -1;
    /* A hold opened the bar and the finger moved onto a place before the next report: that place too. */
    bool moved = abs(t.to_x - t.x) >= 40 || abs(t.to_y - t.y) >= 40; /* a slide picks a place; a tap or hold is a press on it */
    bool marked = strip.under >= 0, chose = marked || strip.raised || (strip.opened && abs(t.to_x - t.x) >= 40), opened = strip.opened;
    strip = (typeof(strip)){ .under = -1 };
    if (chose && slot >= 0 && (slot != THE_BOOK || *current.path)) {
        if (!marked) dock_mark(slot), (void)ui_show(DOCK, UI_FAST);
        go_to(slot, t.gesture == UI_HOLD, marked || moved);
        return true;
    }
    if (!dock && (t.gesture == UI_TAP || t.gesture == UI_HOLD)) { raise_dock(); return true; } /* a tap or a hold opens the bar */
    if (marked && dock) draw_dock(), (void)ui_show(DOCK, UI_FAST);
    return marked || opened || t.gesture == UI_NONE; /* a swipe along the strip is the bar's own: the next place */
}

static void glide_show(int level)
{
    if (level == glide.shown || ereaderos_light_show(level)) return;
    glide.shown = level;
    draw_slider(level, true);
    (void)ui_show(SLIDER, UI_FAST);
}
static bool on_glide(struct ui_touch t)
{
    if (glide.on && t.gesture == UI_PRESS) return true; /* a finger resting on the light changes nothing */
    if (!glide.on) {
        if (!sheet || t.gesture != UI_LIFT || !ui_inside(GLIDE, t.x, t.y)) return false;
        glide = (typeof(glide)){ .on = true, .kept = ereaderos_light_get(), .shown = -1 };
        if (setting("frontlight", -1) < 0 && glide.kept >= 0) (void)ereaderos_light_set(glide.kept); /* what a sleep wakes to, before the first slide */
        glide_show(slider_level(t.x));
        return true;
    }
    int dx = abs(t.to_x - t.x), dy = abs(t.to_y - t.y);
    if (!glide.decided && (dx >= 40 || dy >= 40)) glide.decided = true, glide.upright = dy >= dx; /* as a swipe is read: a tie is upright */
    if (t.gesture == UI_DRAG) {
        if (sheet) glide_show(glide.upright ? glide.kept : slider_level(t.to_x));
        return true;
    }
    glide.on = false;
    bool keep = sheet && !glide.upright && t.gesture != UI_NONE;
    /* A failed save shows what is saved, which may be the new level when only its last step failed. */
    if (!keep || ereaderos_light_set(slider_level(t.to_x))) (void)ereaderos_light_show(setting("frontlight", glide.kept));
    if (!sheet) return true;
    if (glide.upright && t.gesture == UI_UP_SWIPE) { sheet = false; draw(tab == SETTINGS ? SCREEN : OPEN_SHEET); return true; }
    draw(SHEET);
    return true;
}

/* Back from a sleep: a touch that began before it is forgotten, with what it had started. */
static void woke(int input)
{
    bool lit = glide.on && sheet, marked = strip.under >= 0 && dock;
    glide_stop();
    strip = (typeof(strip)){ .under = -1 };
    if (drag.over) drag.over = nullptr, draw(sheet ? OPEN_SHEET : SCREEN);
    else {
        if (lit) draw(SHEET); /* the slider back at the kept level */
        if (marked) draw_dock(), (void)ui_show(DOCK, UI_FAST);
    }
    ui_input_forget(input);
}

/* What the touch panel holds for one finger from its first report: the strip, and the light's slider while it shows. */
static void grab_input(void)
{
    ui_input_grab(line < STRIP ? UI_H : NAV, sheet ? GLIDE : dock ? DOCK : (struct ui_box){});
    ui_input_keys(typing() && !dialog && !sheet ? (struct ui_box){ 0, KEYS_Y, UI_W, UI_H - KEYS_Y } : (struct ui_box){});
} /* the raised bar's card is its own */

static void on_touch(struct ui_touch t)
{
    if (panel == PIN_PAD && pin.ask == PIN_UNLOCK) { if (t.gesture == UI_TAP) on_pin(t); return; } /* locked: only the pad */
    /* A question that waited behind another is asked before anything else is done: this touch was meant for the page before it. */
    if (receive_waiting && !dialog && t.gesture != UI_KEYUP) { receive_waiting = false; read_receive(); if (dialog == ASK_RECEIVE) { update_quietly(); return; } } /* no flash: the touch only made way for it */
    if (t.gesture == UI_KEYUP) { key_lifted(); return; }
    if (t.gesture == UI_KEY) { /* only a typing page has a keyboard, and only its keys come here */
        if (panel) on_panel(t);
        else if (searching) on_keys(t);
        else if (tab == SETTINGS && settings_page == JOIN_PAGE) on_join(t);
        return;
    }
    if (on_glide(t)) return;
    if (!*recovered && on_slide(t)) return;
    if (t.gesture == UI_PRESS) return; /* only the strip and the light take a held finger */
    if (on_drag(t)) return;
    if (*recovered) {
        if (press(t, GO_HOME)) { (void)unlink(EREADEROS_RECOVERED); *recovered = '\0'; draw(SCREEN); }
        else if (!recovery_details && press(t, WHY)) { recovery_details = true; draw(BELOW); }
        return;
    }
    if (dialog) { on_dialog(t); return; }
    if (sheet) { on_sheet(t); return; }
    bool right = t.gesture == UI_LEFT_SWIPE && t.x >= UI_W - EDGE;
    if ((right || (t.gesture == UI_RIGHT_SWIPE && t.x < EDGE)) && go_back(right)) return;
    bool touch = t.gesture == UI_TAP || t.gesture == UI_HOLD;
    if (!typing() && ((touch && ui_inside(STATUS, t.x, t.y)) || (t.gesture == UI_DOWN_SWIPE && t.y < 300))) {
        sheet = true;
        draw(OPEN_SHEET);
        return;
    }
    /* A tap on the bottom bar, or a swipe along it to the place beside this one, from any page. */
    bool on_line = !typing() && t.y >= NAV, slide = on_line && (t.gesture == UI_LEFT_SWIPE || t.gesture == UI_RIGHT_SWIPE);
    if (dock && touch) {
        dock = false;
        int slot = slot_at(t.x); /* an empty end, as with no book, only lowers the bar */
        if (ui_inside(DOCK, t.x, t.y) && slot >= 0 && (slot != THE_BOOK || *current.path)) {
            dock_mark(slot), (void)ui_show(DOCK, UI_FAST); /* pressed as everything is: the same mark */
            go_to(slot, t.gesture == UI_HOLD, false);
            return;
        }
        draw(BELOW);
        return;
    }
    if (on_line && t.gesture == UI_UP_SWIPE) { if (line < STRIP) go_to(THE_BOOK, false, false); else raise_dock(); return; }
    if (slide) {
        /* The places in the owner's order, round and round: past the last comes the first again. */
        go_to(FIRST_PLACE + (tab_place(tab) + (t.gesture == UI_LEFT_SWIPE ? 1 : TABS - 1)) % TABS, false, true);
        return;
    }
    if (on_line && touch && !page_back && line >= STRIP) { raise_dock(); return; }
    if (on_line && touch && !page_back) {
        int slot = slot_at(t.x);
        if (slot == SEEK || slot == THE_BOOK) (void)press_icon(t, slot_box(slot, NAVBAR));
        go_to(slot, t.gesture == UI_HOLD, false);
        return;
    }
    if (panel) { on_panel(t); return; }
    if (stats_open) {
        if (press_back(t)) { stats_open = false, draw(BELOW); return; }
        int by = press_icon(t, step_back(goal_row())) ? -1 : press_icon(t, step_on(goal_row())) ? 1 : 0, want = setting("goal_books", 12) + by;
        if (by && want >= 1 && want <= 365) set_setting("goal_books", want), draw(BELOW); /* a book a day at most */
        return;
    }
    if (details >= 0) on_details(t);
    else if (tab == HOME) on_home(t);
    else if (tab == LIBRARY_TAB) on_library(t);
    else if (tab == FILES) on_files(t);
    else if (tab == APPS) on_apps(t);
    else on_settings(t);
}

/* Books without a cover get one from a low-priority pass in the background;
 * a pidfd tells the poll loop when it ends, and Home redraws with the covers. */
static void start_covers(void)
{
    bool own = setting("sleep_cover", 1) == 2;
    if (own) picture_watch = inotify_add_watch(library_watch, PICTURES, IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_CLOSE_WRITE);
    /* The book Home leads with, whatever page is open. */
    char book[4096] = "", style[12];
    if (setting("sleep_cover", 1) == 1 && cover_style() != COVER_FRAMED && tab != FILES) {
        enum tab now = tab;
        tab = HOME, refine_for_tab();
        if (list.shown) home_fill(), snprintf(book, sizeof book, "%s", at(list.items[shelves.lead].path));
        tab = now, refine_for_tab();
        if (*book && cover_ready(book)) *book = '\0';
    }
    if (cover_job >= 0) return;
    if (quick_covers) { /* EPUBs first, their covers read straight from the book in C, in a fraction of a second;
                         * the reader's pass follows for every other book, the sleep cover and the pictures */
        quick_covers = false;
        pid_t quick = fork();
        if (quick == 0) {
            sigset_t none;
            sigemptyset(&none);
            sigprocmask(SIG_SETMASK, &none, nullptr);
            (void)nice(10);
            execl("/usr/bin/ereaderos-gray", "ereaderos-gray", "covers", LIBRARY, (char *)nullptr);
            _exit(127);
        }
        if (quick > 0 && (cover_job = (int)syscall(434 /* pidfd_open */, quick, 0)) < 0) (void)waitpid(quick, nullptr, 0);
        if (cover_job >= 0) { covers_after = true; return; }
    }
    if (!coverless && !*book && !(own && pictures_wait(nullptr))) return;
    snprintf(style, sizeof style, "%d", cover_style());
    pid_t pid = fork();
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        if (*book) setenv("EREADEROS_SLEEP_BOOK", book, 1), setenv("EREADEROS_SLEEP_STYLE", style, 1);
        execl("/usr/bin/ereaderos-reader", "ereaderos-reader", "--covers", (char *)nullptr);
        _exit(127);
    }
    if (pid > 0 && (cover_job = (int)syscall(434 /* pidfd_open */, pid, 0)) < 0) (void)waitpid(pid, nullptr, 0);
}

/* Once Home shows, the book being read opens hidden in its app, so the first tap after a start resumes it.
 * Once a book a shell: an app that fails on it is not started again and again. */
static void prewarm(void)
{
    static char tried[4096];
    const struct app *a = *current.path ? app_for(formats[current.format].mime) : nullptr;
    if (!a || !a->warm || !current.opened || !strcmp(tried, current.path)) return; /* a suggestion is not opened unasked */
    snprintf(tried, sizeof tried, "%s", current.path);
    start(a, current.path);
    launching = false, *launch_file = '\0';
    ereaderos_app_prewarm(launch_argv, current.path);
}

/* Draws the whole screen without showing it, then shows only the rows that differ from `before`, not awaited:
 * a touch comes first. */
/* A change no touch asked for (an answer from the network, a cover made, a new day): the page is drawn
 * again and only the rows that changed settle, never with a flash; a page that came out the same is left. */
static void update_quietly(void)
{
    size_t bytes;
    const uint8_t *px = ui_pixels(&bytes);
    size_t stride = bytes / UI_H;
    uint8_t *before = malloc(bytes);
    if (!before) { draw(BELOW); return; }
    memcpy(before, px, bytes);
    hushed = true, draw(BELOW), hushed = false;
    int top = UI_H, bottom = -1;
    for (int y = 0; y < UI_H; ++y)
        if (memcmp(px + (size_t)y * stride, before + (size_t)y * stride, UI_W)) top = y < top ? y : top, bottom = y;
    free(before);
    if (bottom >= top) (void)ui_show((struct ui_box){ 0, top, UI_W, bottom - top + 1 }, UI_SETTLE);
}

static void redraw_quietly(const uint8_t *before, bool whole)
{
    size_t bytes;
    const uint8_t *px = ui_pixels(&bytes);
    size_t stride = bytes / UI_H;
    int top = UI_H, bottom = -1;
    hushed = true;
    draw(SCREEN);
    hushed = false;
    for (int y = 0; y < UI_H; ++y)
        if (memcmp(px + (size_t)y * stride, before + (size_t)y * stride, UI_W)) top = y < top ? y : top, bottom = y;
    /* After the second screen, the panel's queued refresh may have read rows mid-draw: the whole screen once more,
     * read after the drawing ended, as the panel works in order. It drives only pixels that changed. */
    if (whole) (void)ui_show(SCREEN, UI_SETTLE);
    else if (bottom >= top) (void)ui_show((struct ui_box){ 0, top, UI_W, bottom - top + 1 }, UI_SETTLE);
}

/* Milliseconds to the next minute, when the clock and battery redraw. */
static int next_minute(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (int)(60000 - (now.tv_sec % 60) * 1000 - now.tv_nsec / 1000000);
}

/* The page that says whether the owner's pictures are ready. */
static bool picture_page(void) { return tab == SETTINGS && settings_page == SLEEP && !sheet && !panel && !dialog; }

/* A list that a new book changes, while nothing covers it. */
static bool lists_books(void) { return !sheet && !panel && !dialog && details < 0 && !searching && tab != SETTINGS && tab != APPS; }

/* The page an app left, kept beside its book and shown the moment the book opens again, while the app
 * starts or resumes and draws the same page itself. The panel's 16 grays, two pixels a byte, run-length
 * coded (PackBits): a page of text is tens of kilobytes. The first byte says the app had the panel
 * inverting (KOReader's night mode), so the page comes back as it looked. */
constexpr size_t PAGE_PIXELS = (size_t)UI_W * UI_H;
static void page_name(const char *book, char out[4128])
{
    snprintf(out, 4128, "%.*s.sdr/ereaderos-page.gray", (int)(extension(book) - book - 1), book);
}

/* The page, two pixels a byte, taken from the screen before Home covers it; kept once Home shows. */
static uint8_t *page_taken;
static void page_take(void)
{
    size_t bytes;
    const uint8_t *px = ui_pixels(&bytes);
    size_t stride = bytes / UI_H;
    uint8_t row[UI_W];
    if (!(page_taken = malloc(PAGE_PIXELS / 2))) return;
    for (size_t y = 0; y < UI_H; ++y) { /* the screen is uncached: one burst a row, then bytes from the cache */
        memcpy(row, px + y * stride, UI_W);
        for (size_t x = 0; x < UI_W; x += 2) page_taken[(y * UI_W + x) / 2] = (uint8_t)((row[x] & 0xf0) | row[x + 1] >> 4);
    }
}

static void page_keep(const char *book, bool inverted)
{
    char path[4128], fresh[4140];
    size_t n = PAGE_PIXELS / 2, o = 1;
    uint8_t *in = page_taken, *out = in ? malloc(n + n / 128 + 2) : nullptr;
    page_taken = nullptr;
    page_name(book, path);
    *strrchr(path, '/') = '\0';
    bool room = in && out && !access(path, W_OK); /* KOReader made the book's folder when it opened it */
    for (size_t i = 0; room && i < n;) {
        size_t run = 1;
        while (i + run < n && run < 128 && in[i + run] == in[i]) ++run;
        if (run >= 3) { out[o++] = (uint8_t)(257 - run), out[o++] = in[i], i += run; continue; }
        size_t start = i, lit = 0;
        while (i < n && lit < 128 && !(i + 2 < n && in[i] == in[i + 1] && in[i] == in[i + 2])) ++i, ++lit;
        out[o++] = (uint8_t)(lit - 1), memcpy(out + o, in + start, lit), o += lit;
    }
    if (room) {
        out[0] = inverted;
        page_name(book, path);
        snprintf(fresh, sizeof fresh, "%s.new", path);
        int fd = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        bool written = fd >= 0 && write(fd, out, o) == (ssize_t)o;
        if (fd >= 0 && (close(fd) || !written || rename(fresh, path))) (void)unlink(fresh);
    }
    free(in), free(out);
}

static bool page_show(const char *book)
{
    char path[4128];
    struct stat st;
    page_name(book, path);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    size_t n = PAGE_PIXELS / 2, bytes, o = 0, i = 1;
    uint8_t *in = fd >= 0 && !fstat(fd, &st) && st.st_size > 1 && st.st_size <= (off_t)(n + n / 128 + 2) ? malloc((size_t)st.st_size) : nullptr;
    uint8_t *packed = in && read(fd, in, (size_t)st.st_size) == st.st_size ? malloc(n) : nullptr;
    if (fd >= 0) close(fd);
    while (packed && i < (size_t)st.st_size && o < n) {
        int c = (int8_t)in[i++];
        size_t k = c >= 0 ? (size_t)c + 1 : (size_t)(1 - c);
        if (c == -128 || o + k > n || i + (c >= 0 ? k : 1) > (size_t)st.st_size) break;
        if (c >= 0) memcpy(packed + o, in + i, k), i += k;
        else memset(packed + o, in[i++], k);
        o += k;
    }
    bool whole = packed && o == n;
    if (whole) {
        uint8_t *px = ui_pixels(&bytes), flip = in[0] ? 0xff : 0;
        size_t stride = bytes / UI_H;
        for (size_t y = 0; y < UI_H; ++y)
            for (size_t x = 0; x < UI_W; x += 2) {
                uint8_t two = packed[(y * UI_W + x) / 2];
                px[y * stride + x] = (uint8_t)(((two >> 4) * 0x11) ^ flip), px[y * stride + x + 1] = (uint8_t)(((two & 15) * 0x11) ^ flip);
            }
        whole = ui_show(SCREEN, UI_SETTLE) >= 0; /* shown only once the panel took it */
    }
    free(in), free(packed);
    return whole;
}

int ereaderos_home_main(int, char **)
{
    sigset_t stop;
    sigemptyset(&stop);
    sigaddset(&stop, SIGTERM);
    sigaddset(&stop, SIGINT);
    sigaddset(&stop, SIGHUP);
    sigaddset(&stop, SIGCONT); /* a wake: the daemon held the shell still while the Kindle slept */
    sigset_t pipe_end;
    sigemptyset(&pipe_end);
    sigaddset(&pipe_end, SIGPIPE); /* a reader that ends while it is woken leaves a write error, not an ended shell */
    sigprocmask(SIG_BLOCK, &pipe_end, nullptr);
    sigprocmask(SIG_BLOCK, &stop, nullptr);
    int signals = signalfd(-1, &stop, SFD_CLOEXEC);
    ereaderos_warm_end(); /* one a shell before this one left */
    discover_init();
    setup_check();
    if (ereaderos_pin_set()) (void)ereaderos_write_file(EREADEROS_LOCKED, "1"); /* a start asks for the PIN too */
    /* Books that arrive (LocalSend, a copy in Terminal) show up at once. */
    library_watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    (void)inotify_add_watch(library_watch, LIBRARY, IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_CLOSE_WRITE);
    run_watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    (void)inotify_add_watch(run_watch, EREADEROS_RUN, IN_MOVED_TO | IN_DELETE);
    if (!access(EREADEROS_RUN "/record", F_OK)) ui_record(EREADEROS_RUN "/record"); /* a recording outlives a restart of Home */
    grid = setting("library_grid", 1);
    uint8_t *home_shown = nullptr; /* the screen as it was when an app opened, put back at once when it returns there */
    enum tab shown_tab = HOME;
    for (;;) {
        int input;
        apply_settings();
        bool inverted = ui_own();
        if (signals < 0 || ui_open() < 0 || (touch_input = input = ui_input_open()) < 0) return 125;
        char left[4096] = "";
        if (ereaderos_read_file(EREADEROS_RUN "/page", left, sizeof left) >= 0) (void)unlink(EREADEROS_RUN "/page");
        else snprintf(left, sizeof left, "%s", launch_file); /* an app that does not say: the book it was given */
        *launch_file = '\0';
        size_t bytes;
        uint8_t *px = ui_pixels(&bytes);
        if (home_shown && shown_tab != tab) free(home_shown), home_shown = nullptr; /* it returns to another place */
        bool aside = home_shown && *left && ui_show_aside(home_shown, UI_SETTLE); /* Home at once, over the page to keep */
        bool locked = !access(EREADEROS_LOCKED, F_OK); /* left for the PIN: what is on screen is the lock, not the book's page */
        if (*left && !locked) page_take();
        if (home_shown) memcpy(px, home_shown, bytes), aside ? ui_show_back() : (void)ui_show(SCREEN, UI_SETTLE);
        record_session(); /* the app's time, once Home is in sight */
        launching = sheet = searching = false;
        panel = setup_on ? SETUP : NO_PANEL; /* the first start stays until it is done, an app opened in it or not */
        if (!access(EREADEROS_LOCKED, F_OK)) lock_now(left); /* left for the PIN: the book it was reading comes back after */
        if (ereaderos_read_file(EREADEROS_RECOVERED, recovered, sizeof recovered) < 0) *recovered = '\0';
        dialog = NO_DIALOG;
        details = -1;
        load();
        if (home_shown) redraw_quietly(home_shown, aside), free(home_shown), home_shown = nullptr; /* only what changed while the app was open */
        else draw(SCREEN);
        bool keep = *left && !locked; /* the page the app left, stored once Home is idle: touch comes first */
        start_covers();
        prewarm();
        ereaderos_memo_verify(KO_HOME "/cache/cr3cache");
        while (!launching) {
            if (receive_waiting && !dialog) { receive_waiting = false; read_receive(); if (dialog == ASK_RECEIVE) update_quietly(); } /* the tap had its flash */
            /* poll() skips a negative descriptor: no cover job, no entry. */
            wifi_listen();
            struct pollfd p[] = { { input, POLLIN, 0 }, { signals, POLLIN, 0 }, { cover_job, POLLIN, 0 }, { library_watch, POLLIN, 0 },
                                  { wpa_events, POLLIN, 0 }, { run_watch, POLLIN, 0 }, { update.fd, POLLIN, 0 }, { discover.job, POLLIN, 0 } };
            /* Until wpa_supplicant answers after Wi-Fi turns on, look again each second. */
            int wait = ((wifi_on() && wpa_events < 0) || join_at || (!scanned && scan_at)) && next_minute() > 1000 ? 1000 : next_minute(); /* joins and scans are timed each second */
            if (keep && wait > 120) wait = 120;
            struct ui_touch lift;
            struct timespec at_now;
            clock_gettime(CLOCK_REALTIME, &at_now);
            int still = ui_input_lift((int64_t)at_now.tv_sec * 1000000 + at_now.tv_nsec / 1000, &lift);
            if (!still) { on_touch(lift); continue; }
            if (still > 0 && still < wait) wait = still;
            if (typing_rests_at) { int64_t rest = typing_rests_at - now_ms(); if (rest <= 0) { typing_rest(); continue; } if (rest < wait) wait = (int)rest; }
            int ready = poll(p, 8, wait);
            if (ready < 0) continue;
            if (p[1].revents) {
                struct signalfd_siginfo got;
                if (read(signals, &got, sizeof got) == (ssize_t)sizeof got && got.ssi_signo == SIGCONT) { woke(input); continue; }
                glide_stop();
                ui_close();
                ereaderos_warm_end();
                return 0;
            }
            if (cover_job >= 0 && p[2].revents) {
                (void)waitid((idtype_t)3 /* P_PIDFD */, (id_t)cover_job, &(siginfo_t){}, WEXITED);
                close(cover_job);
                cover_job = -1;
                books_stale = true;
                if (pictures_came) pictures_came = false, start_covers();
                if (lists_books()) { load(); update_quietly(); }
                else if (picture_page()) update_quietly();
                if (covers_after || quick_covers) covers_after = false, start_covers(); /* the quick pass shown: the reader's for the rest; or books came while a pass ran */
                continue;
            }
            if (discover.job >= 0 && p[7].revents) { discover_ended(); continue; }
            if (p[6].revents) {
                if (update_read() && tab == SETTINGS && (settings_page == UPDATE_PAGE || settings_page == TOP) && !sheet && !dialog && !panel && details < 0) update_quietly();
                continue;
            }
            if (p[5].revents) {
                alignas(struct inotify_event) char events[1024];
                int asking = -1;
                bool saved = false;
                for (ssize_t got; (got = read(run_watch, events, sizeof events)) > 0;)
                    for (char *e = events; e < events + got; e += sizeof(struct inotify_event) + ((struct inotify_event *)e)->len) {
                        const struct inotify_event *ev = (const struct inotify_event *)e;
                        if (ev->len && !strcmp(ev->name, "localsend-ask")) asking = !(ev->mask & IN_DELETE);
                        if (ev->len && !strcmp(ev->name, "locked") && !(ev->mask & IN_DELETE) && panel != PIN_PAD) lock_now(nullptr), update_quietly();
                        if (ev->len && !strcmp(ev->name, "record")) ui_record(ev->mask & IN_DELETE ? nullptr : EREADEROS_RUN "/record");
                        if (ev->len && !strcmp(ev->name, "saved") && !(ev->mask & IN_DELETE)) saved = true;
                        if (ev->len && !strcmp(ev->name, "state")) discover.getting != SIZE_MAX ? discover_progress() : discover_found();
                    }
                if (saved) { /* the reader just left has saved: Home shows its progress as saved */
                    (void)unlink(EREADEROS_RUN "/saved");
                    size_t screen_bytes;
                    const uint8_t *screen = ui_pixels(&screen_bytes);
                    uint8_t *before = tab == HOME && lists_books() ? malloc(screen_bytes) : nullptr;
                    books_stale = true; /* the sidecar changed inside its folder, which the library watch does not see */
                    if (before) memcpy(before, screen, screen_bytes), load(), redraw_quietly(before, false);
                    free(before);
                }
                /* A question being answered keeps its buttons: the same places would otherwise mean Accept. */
                if (asking == 1 && dialog && dialog != ASK_RECEIVE) receive_waiting = true;
                else if (asking == 1) { read_receive(); if (dialog == ASK_RECEIVE) update_quietly(); } /* no touch asked: no flash */
                else if (asking == 0) { receive_waiting = false; if (dialog == ASK_RECEIVE) { dialog = NO_DIALOG; update_quietly(); } }
                continue;
            }
            if (wpa_events >= 0 && p[4].revents) {
                char event[512];
                bool changed = false;
                ssize_t got;
                while ((got = recv(wpa_events, event, sizeof event - 1, MSG_DONTWAIT)) > 0) {
                    event[got] = '\0';
                    changed |= strstr(event, "CTRL-EVENT-") != nullptr;
                    /* A join ends in a note that says what happened and what to do; never "Joining" for ever. */
                    bool joining = !strncmp(wifi_note, "Joining", 7);
                    const char *id = strstr(event, " id=");
                    /* The network an event is about, by its id: not the last one tapped, which may be another or none. */
                    char about[33] = "";
                    for (size_t i = 0; id && i < net_count && !*about; ++i) if (nets[i].id == atoi(id + 4)) snprintf(about, sizeof about, "%s", nets[i].ssid);
                    if (strstr(event, "WRONG_KEY")) {
                        char command[32], reply[16];
                        const char *named = strstr(event, " ssid=\"");
                        if (!*about && named) { char raw[140]; snprintf(raw, sizeof raw, "%.*s", (int)strcspn(named + 7, "\""), named + 7); unescape(raw, about); }
                        bool typed = joining && join_typed && !strcmp(about, join_ssid);
                        if (typed && id) { /* a password just typed and wrong is not kept: a tap asks again; the saved one is there as before */
                            snprintf(command, sizeof command, "REMOVE_NETWORK %d", atoi(id + 4));
                            (void)ereaderos_wpa(command, reply, sizeof reply), (void)ereaderos_wpa("ENABLE_NETWORK all", reply, sizeof reply);
                            (void)ereaderos_wpa("SAVE_CONFIG", reply, sizeof reply), join_replaces = -1;
                        }
                        if (*about) snprintf(wifi_note, sizeof wifi_note, "Wrong password for %s. Tap it to type it again.", about);
                        if (!typed && *about) snprintf(retype, sizeof retype, "%s", about); /* a saved one: the tap asks too, until a new one is given */
                    }
                    else if (strstr(event, "CTRL-EVENT-CONNECTED")) {
                        *wifi_note = '\0', join_at = 0;
                        if (join_replaces >= 0 && id && atoi(id + 4) != join_replaces) { /* the new password joined: the old profile goes */
                            char command[32], reply[16];
                            snprintf(command, sizeof command, "REMOVE_NETWORK %d", join_replaces);
                            (void)ereaderos_wpa(command, reply, sizeof reply), (void)ereaderos_wpa("ENABLE_NETWORK all", reply, sizeof reply);
                            (void)ereaderos_wpa("SAVE_CONFIG", reply, sizeof reply);
                        }
                        join_replaces = -1;
                        if (*about && !strcmp(about, retype)) *retype = '\0'; /* it joined after all */
                    }
                    else if (strstr(event, "CTRL-EVENT-SCAN-RESULTS") || strstr(event, "CTRL-EVENT-SCAN-FAILED")) scanned = true;
                    else if (joining && strstr(event, "CTRL-EVENT-ASSOC-REJECT"))
                        snprintf(wifi_note, sizeof wifi_note, "%s turned the Kindle away. Restart the router and try again.", join_ssid);
                    else if (joining && join_at && time(nullptr) - join_at > 30)
                        snprintf(wifi_note, sizeof wifi_note, "%s did not answer. Move closer to it and try again.", join_ssid);
                    changed |= joining && strncmp(wifi_note, "Joining", 7);
                }
                if (got == 0 || (got < 0 && errno != EAGAIN)) wifi_forget_events();
                if (changed) {
                    wifi_refresh();
                    char was[sizeof status_text];
                    memcpy(was, status_text, sizeof was);
                    if (tab == SETTINGS && (settings_page == WIFI_PAGE || settings_page == TOP) && !sheet && !dialog && details < 0) update_quietly();
                    if (!*recovered) draw_status(); /* the top bar's mark follows the network, on every page */
                    if (!*recovered && strcmp(was, status_text)) show(STATUS, false);
                }
                continue;
            }
            if (p[3].revents) {
                alignas(struct inotify_event) char events[4096];
                bool books = false, gone = false;
                for (ssize_t n; (n = read(library_watch, events, sizeof events)) > 0;)
                    for (char *e = events; e < events + n; e += sizeof(struct inotify_event) + ((struct inotify_event *)e)->len) {
                        const struct inotify_event *ev = (const struct inotify_event *)e;
                        for (int w = 0; w < current_watched; ++w) /* a folder on the book's way moved or emptied: is the book still there? */
                            if (ev->wd == current_watches[w] && *current.path && access(current.path, F_OK))
                                *current.path = '\0', current.opened = false, gone = true;
                        if (!ev->len || ev->name[0] == '.') continue;
                        if (ev->wd == picture_watch) pictures_came = true;
                        else books = true;
                    }
                if (gone && !lists_books() && !*recovered && !sheet && !dialog) update_quietly(); /* the bar's cover goes on any page */
                if (pictures_came && cover_job < 0) { pictures_came = false, start_covers(); if (picture_page()) update_quietly(); }
                books_stale |= books;
                if (books) quick_covers = true, start_covers(); /* first, on any page: its cover is made while the page redraws */
                if (books && lists_books()) { load(); update_quietly(); }
                continue;
            }
            if (!ready && keep) { keep = false, page_keep(left, inverted); continue; }
            if (!ready) {
                if (*recovered) continue; /* the recovery screen has no status bar to keep current */
                if (!scanned && scan_at && time(nullptr) - scan_at > 15) { /* a scan that never answers ends too */
                    scanned = true;
                    if (tab == SETTINGS && settings_page == WIFI_PAGE && !sheet && !dialog && details < 0) update_quietly();
                }
                if (join_at && time(nullptr) - join_at > 30) { /* a join that hears nothing ends on its own, events or not */
                    if (!strncmp(wifi_note, "Joining", 7)) snprintf(wifi_note, sizeof wifi_note, "%s did not answer. Move closer to it and try again.", join_ssid);
                    join_at = 0;
                    if (tab == SETTINGS && settings_page == WIFI_PAGE && !sheet && !dialog && details < 0) update_quietly();
                }
                char before[sizeof status_text];
                memcpy(before, status_text, sizeof before);
                if (ereaderos_dark() != night_shown) { apply_settings(); draw(SCREEN); continue; }
                draw_status();
                if (strcmp(before, status_text)) show(STATUS, false);
                /* The time on Date and time moves with the top bar's. */
                if (tab == SETTINGS && settings_page == TIME && !sheet && !dialog && !panel && details < 0) update_quietly();
                /* Midnight starts a new day of reading. */
                if (tab == HOME && !*recovered && !sheet && !dialog && details < 0 && !panel && stats_day != day_of(time(nullptr))) update_quietly();
                continue;
            }
            struct input_event events[64];
            ssize_t n = read(input, events, sizeof events);
            for (ssize_t i = 0; i < n / (ssize_t)sizeof *events && !launching; ++i) {
                struct ui_touch t;
                if (grab_input(), ui_input_feed(&events[i], &t)) on_touch(t);
            }
        }
        if (keep) page_keep(left, inverted); /* a tap came before Home was ever idle */
        close(input);
        size_t shown_bytes;
        uint8_t *shown = ui_pixels(&shown_bytes);
        if ((home_shown = malloc(shown_bytes))) memcpy(home_shown, shown, shown_bytes), shown_tab = tab;
        /* Without a kept page the app draws its own first; with one, a warm app need not draw it again. */
        if (*launch_file && !page_unseen && page_show(launch_file)) (void)ereaderos_write_file(EREADEROS_SHOWN, launch_file);
        else (void)unlink(EREADEROS_SHOWN); /* after the PIN the kept page may be older than the book's: it draws its own */
        page_unseen = false;
        ui_close();
        /* KOReader's own "ereaderOS Home" in its menus ends with 88: Home, not the page left. */
        if (ereaderos_app_open(launch_argv, launch_file) == 88) tab = HOME, page = home_top = home_depth = 0, settings_page = TOP, stats_open = false;
        books_stale = stats_stale = true;
    }
}

/* An icon of the given size over a title, and how to go on at the foot. */
static void draw_note(int y, int size, const char *icon, const char *title, const char *note)
{
    bool mark = !strcmp(icon, UI_MASCOT) || !strcmp(icon, UI_ASLEEP);
    int gap = mark ? 0 : 8; /* the sleeper is an icon, with an icon's margin */
    ui_text((struct ui_box){ 0, y, UI_W, size + 24 }, icon, size, UI_ICON, UI_CENTER, mark ? 0x11 : 0x33, 1);
    ui_text((struct ui_box){ 0, y + size + gap, UI_W, 72 }, title, sz.title, UI_REGULAR, UI_CENTER, 0x22, 1);
    ui_text((struct ui_box){ 0, UI_H - 200, UI_W, 72 }, note, sz.body, UI_REGULAR, UI_CENTER, 0x55, 1);
}

/* A notice over whatever app is on screen. It goes away by itself, and the
 * pixels under it return only if the app has not drawn there since. */
int ereaderos_notice(const char *text)
{
    static constexpr struct ui_box box = { 96, BAR + 16, UI_W - 192, 136 };
    static uint8_t under[box.w * box.h], shown[box.w * box.h];
    static bool up;
    if (!text && !up) return 0;
    apply_settings();
    int result = ui_open();
    if (result < 0) return result;
    size_t bytes, stride;
    uint8_t *pixels = ui_pixels(&bytes);
    stride = bytes / UI_H;
    pixels += (size_t)box.y * stride + box.x;
    if (text) {
        for (size_t y = 0; !up && y < (size_t)box.h; ++y) memcpy(under + y * box.w, pixels + y * stride, (size_t)box.w);
        ui_round(box, RADIUS, 0);
        ui_round((struct ui_box){ box.x + 3, box.y + 3, box.w - 6, box.h - 6 }, RADIUS - 3, 255);
        ui_text((struct ui_box){ box.x + 24, box.y, 72, box.h }, UI_BATTERY_0, sz.large, UI_ICON, UI_CENTER, 0, 1);
        ui_text((struct ui_box){ box.x + 120, box.y, box.w - 144, box.h }, text, sz.body, UI_REGULAR, UI_LEFT, 0, 1);
        for (size_t y = 0; y < (size_t)box.h; ++y) memcpy(shown + y * box.w, pixels + y * stride, (size_t)box.w);
    } else {
        bool same = true;
        for (size_t y = 0; same && y < (size_t)box.h; ++y) same = !memcmp(shown + y * box.w, pixels + y * stride, (size_t)box.w);
        for (size_t y = 0; same && y < (size_t)box.h; ++y) memcpy(pixels + y * stride, under + y * box.w, (size_t)box.w);
        if (!same) { up = false; ui_close(); return 0; }
    }
    up = text;
    result = ui_show(box, text ? UI_CLEAN : UI_FLASH);
    ui_close();
    return result;
}

/* A prepared image of the whole panel. */
static bool draw_whole(const char *path, size_t from_w, size_t from_h)
{
    struct stat st;
    size_t size = from_w * from_h;
    int fd = *path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    const uint8_t *image = fd >= 0 && !fstat(fd, &st) && st.st_size == (off_t)size ? mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (fd >= 0) close(fd);
    if (image == MAP_FAILED) return false;
    ui_picture(SCREEN, image, (int)from_w, (int)from_h);
    munmap((void *)image, size);
    return true;
}

/* The book's cover over the whole screen: the prepared one, or the library's
 * small one until it is; without any, its title over the sleeping mascot. */
static void draw_sleeping(const struct item *book)
{
    char small[4128];
    snprintf(small, sizeof small, "%.*s.sdr/ereaderos-cover-fill.gray", (int)(extension(at(book->path)) - at(book->path) - 1), at(book->path));
    if ((cover_ready(at(book->path)) && draw_whole(SLEEP_COVER ".gray", UI_W, UI_H)) || draw_whole(small, 240, 320)) return;
    ui_text((struct ui_box){ 2 * M, 440, UI_W - 4 * M, 312 }, UI_ASLEEP, 288, UI_ICON, UI_CENTER, 0x11, 1);
    ui_text((struct ui_box){ 2 * M, 760, UI_W - 4 * M, 240 }, at(book->title), sz.display, UI_BOLD, UI_CENTER, 0, 3);
    ui_text((struct ui_box){ 2 * M, 1020, UI_W - 4 * M, 80 }, at(book->detail), sz.title, UI_REGULAR, UI_CENTER, 0x55, 1);
}

/* The sleep screen: the cover of the book being read, one of the owner's
 * pictures, or a plain page with the mark, and how to wake; the saved screen
 * returns on wake. */
int ereaderos_sleep_screen(enum ereaderos_rest rest)
{
    static uint8_t *saved;
    bool show = rest != EREADEROS_REST_AWAKE;
    if (!show && !saved) return 0;
    apply_settings();
    int result = ui_open();
    if (result < 0) return result;
    size_t bytes;
    uint8_t *pixels = ui_pixels(&bytes);
    if (rest >= EREADEROS_REST_CHARGING) { /* charging keeps the page from before the sleep; off and empty end */
        if (rest == EREADEROS_REST_CHARGING && !saved && (saved = malloc(bytes))) memcpy(saved, pixels, bytes);
        char cell[] = UI_BATTERY_0;
        cell[2] += 11 * (rest == EREADEROS_REST_CHARGING); /* the empty cell, charging or not */
        ui_fill(SCREEN, 255);
        if (rest == EREADEROS_REST_OFF) draw_note(480, 208, UI_MASCOT, "Powered off", "Press power to start");
        else if (rest == EREADEROS_REST_EMPTY) draw_note(560, 112, cell, "Battery empty", "Charge it, then press power to start");
        else draw_note(560, 112, cell, "Charging", "It comes back by itself once it has enough charge");
    } else if (show) {
        free(saved);
        if (!(saved = malloc(bytes))) { ui_close(); return -1; }
        memcpy(saved, pixels, bytes);
        books_stale = true; /* books were read and added since this process last slept */
        tab = HOME;
        load(); /* this process never leaves Home: the current book leads */
        ui_fill(SCREEN, 255);
        int choice = setting("sleep_cover", 1);
        char picture[320] = "";
        if (choice == 2) (void)pictures_wait(picture);
        if (choice == 2 && draw_whole(picture, UI_W, UI_H)) goto shown;
        bool cover = list.shown && choice;
        if (cover) home_fill(); /* the book Home leads with */
        if (cover && choice == 1 && cover_style() != COVER_FRAMED) { draw_sleeping(&list.items[shelves.lead]); goto shown; }
        if (cover) {
            struct ui_box c = { UI_W / 2 - 270, 220, 540, 720 };
            ui_fill((struct ui_box){ c.x - 2, c.y - 2, c.w + 4, c.h + 4 }, 0xcc);
            draw_cover(c, at(list.items[shelves.lead].path), at(list.items[shelves.lead].title));
        }
        draw_note(cover ? 968 : 480, cover ? 160 : 288, UI_ASLEEP, "Sleeping", "Press power to wake");
    shown:;
    } else if (!access(EREADEROS_LOCKED, F_OK)) { /* locked: nothing of what was on screen until the PIN */
        ui_fill(SCREEN, 255);
        draw_note(480, 288, UI_LOCK, "Locked", "Enter your PIN");
        free(saved);
        saved = nullptr;
    } else {
        memcpy(pixels, saved, bytes);
        free(saved);
        saved = nullptr;
    }
    result = ui_show(SCREEN, UI_FLASH);
    ui_close();
    return result;
}
