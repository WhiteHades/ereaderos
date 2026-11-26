/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ereaderos-books.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define COLLECTIONS "/mnt/us/koreader/settings/collection.lua"
#define DOCSETTINGS "/mnt/us/koreader/docsettings"
#define NOTES_DIR "/mnt/us/ereaderos/notes"

/* The next place key is. A key that starts a line is never inside a string: there
 * KOReader writes a line break as a backslash before it. */
static const char *find(const char *from, const char *end, const char *key)
{
    const char *p = from;
    while (p && p < end && (p = memmem(p, (size_t)(end - p), key, strlen(key))) && *p == '\n' && p > from && p[-1] == '\\') ++p;
    return p && p < end ? p : nullptr;
}

size_t books_lua_string(const char *from, const char *end, const char *key, char *out, size_t size)
{
    size_t n = 0, k = strlen(key);
    const char *p = find(from, end, key);
    for (p = p ? p + k : end; p < end && *p != '"' && n + 1 < size; ++p) {
        if (*p == '\\' && p + 1 < end && *++p == 'n') { out[n++] = ' '; continue; }
        out[n++] = *p;
    }
    out[n] = '\0';
    return n;
}

bool books_lua_number(const char *from, const char *end, const char *key, double *out)
{
    size_t k = strlen(key);
    const char *p = find(from, end, key);
    char digits[32] = "", *rest = digits;
    if (p) snprintf(digits, sizeof digits, "%.*s", end - p - (ptrdiff_t)k < 31 ? (int)(end - p - (ptrdiff_t)k) : 31, p + k);
    *out = strtod(digits, &rest);
    return rest != digits;
}

/* Beside the book or in KOReader's own folder; the newer of two, as KOReader takes. */
void books_sidecar(const char *book, char *out, size_t size)
{
    const char *dot = strrchr(book, '.');
    int stem = dot ? (int)(dot - book) : (int)strlen(book);
    char other[4200];
    struct stat beside, central;
    snprintf(out, size, "%.*s.sdr/metadata.%s.lua", stem, book, dot ? dot + 1 : "");
    snprintf(other, sizeof other, DOCSETTINGS "%.*s.sdr/metadata.%s.lua", stem, book, dot ? dot + 1 : "");
    if (!stat(other, &central) && (stat(out, &beside) || central.st_mtime > beside.st_mtime)) snprintf(out, size, "%s", other);
}

/* KOReader's own code makes every change: ereaderos-books.lua. */
static int change(const char *verb, const char *a, const char *b, const char *c)
{
    char *argv[] = { "/usr/bin/ereaderos-reader", "--books", (char *)verb, (char *)a, (char *)b, (char *)c, nullptr };
    return ereaderos_app_run(argv);
}

int books_mark(const char *book, bool finished) { return change("mark", book, finished ? "complete" : "reading", nullptr); }

/* The whole file with a terminating zero, or nullptr. */
static char *slurp(const char *path, size_t *size)
{
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    char *text = fd >= 0 && !fstat(fd, &st) ? malloc((size_t)st.st_size + 1) : nullptr;
    ssize_t n = text ? read(fd, text, (size_t)st.st_size) : -1;
    if (fd >= 0) close(fd);
    if (n < 0 || n != st.st_size) { free(text); return nullptr; }
    text[n] = '\0';
    *size = (size_t)n;
    return text;
}

/* ---- collections ----------------------------------------------------------- */

static struct collection { char name[128]; const char *start, *end; } *coll;
static size_t colls;
static char *coll_text;

/* KOReader writes every collection as a key at one depth; one it cannot hold
 * whole here is left out, and ereaderos-books.lua never drops what it skips. */
void collections_load(void)
{
    size_t size, cap = 0;
    free(coll_text), free(coll);
    coll = nullptr, colls = 0;
    coll_text = slurp(COLLECTIONS, &size);
    /* A list cut short, at its end or inside one collection, loads nothing. */
    while (coll_text && size && (coll_text[size - 1] == '\n' || coll_text[size - 1] == ' ')) --size;
    if (!coll_text || size < 2 || coll_text[size - 1] != '}' || coll_text[size - 2] != '\n') return;
    for (const char *p = coll_text; p && (p = strstr(p, "\n    [\""));) {
        const char *key = p + 5, *line = key + strcspn(key, "\n");
        bool empty = line - key > 5 && !strncmp(line - 5, "= {},", 5);
        struct collection c = { .start = line, .end = empty ? line : strstr(line, "\n    }") };
        if (!c.end) { colls = 0; return; }
        p = c.end;
        size_t n = books_lua_string(key, line, "[\"", c.name, sizeof c.name);
        if (!n || n + 1 == sizeof c.name || (!empty && line[-1] != '{')) continue;
        if (colls == cap) {
            struct collection *more = realloc(coll, (cap = cap ? cap * 2 : 8) * sizeof *coll);
            if (!more) return;
            coll = more;
        }
        coll[colls++] = c;
    }
}

size_t collections_count(void) { return colls; }
const char *collections_key(size_t i) { return coll[i].name; }
/* The name on screen; only KOReader's own list of favorites reads differently. */
const char *collections_name(size_t i) { return strcmp(coll[i].name, "favorites") ? coll[i].name : "Favorites"; }

/* The next file entry of collection i from p; its path in out, or nullptr. */
static const char *entry(size_t i, const char *p, char out[4096])
{
    static const char key[] = "[\"file\"] = \"";
    p = find(p, coll[i].end, key);
    if (p) books_lua_string(p, coll[i].end, key, out, 4096);
    return p ? p + sizeof key - 1 : nullptr;
}

size_t collections_size(size_t i)
{
    size_t n = 0;
    char path[4096];
    for (const char *p = coll[i].start; (p = entry(i, p, path));) n += !access(path, F_OK);
    return n;
}

bool collections_has(size_t i, const char *book)
{
    char path[4096];
    for (const char *p = coll[i].start; (p = entry(i, p, path));) if (!strcmp(path, book)) return true;
    return false;
}

static int changed(int result) { collections_load(); return result; }
int collections_put(const char *key, const char *book, bool in) { return changed(change("collect", key, book, in ? "yes" : "no")); }
int collections_remove(size_t i) { return changed(change("remove", coll[i].name, nullptr, nullptr)); }
int collections_add(const char *name, const char *book)
{
    for (size_t i = 0; i < colls; ++i) if (!strcasecmp(coll[i].name, name)) return -2; /* the name is taken */
    if (!strcasecmp(name, "favorites")) name = "favorites";
    if (!*name || changed(change("add", name, nullptr, nullptr))) return -1;
    return book ? collections_put(name, book, true) : 0;
}

/* ---- highlights and notes --------------------------------------------------- */

/* Marked text and notes have a drawer; a bookmark has none. */
static const char drawer[] = "\n            [\"drawer\"] = ";

static const char *annotations(const char *text, size_t size, const char **end)
{
    const char *p = find(text, text + size, "\n    [\"annotations\"] = {\n");
    *end = p ? find(p + 1, text + size, "\n    }") : nullptr;
    return *end ? p : nullptr;
}

uint16_t notes_count(const char *text, size_t size)
{
    uint16_t n = 0;
    const char *end, *p = annotations(text, size, &end);
    while (p && n < UINT16_MAX && (p = find(p, end, drawer))) ++n, ++p;
    return n;
}

static struct note *notes;
static size_t note_count;
static char *note_text;

int notes_load(const char *book)
{
    char path[4200];
    size_t size = 0, used = 0, cap = 0;
    books_sidecar(book, path, sizeof path);
    free(notes), free(note_text);
    notes = nullptr, note_text = nullptr, note_count = 0;
    char *text = slurp(path, &size);
    const char *end = nullptr, *p = text ? annotations(text, size, &end) : nullptr;
    size_t room = p ? (size_t)(end - p) + 1 : 0;
    note_text = room ? malloc(room) : nullptr;
    while (note_text && (p = find(p + 1, end, "\n        ["))) {
        const char *close = find(p, end, "\n        }");
        /* An entry closes before the next one opens, or the list is damaged. */
        const char *next = find(p + 1, end, "\n        [");
        if (!close || (next && next < close)) goto broken;
        const char *from = p;
        p = close;
        if (!find(from, close, drawer)) continue;
        if (note_count == cap) {
            struct note *more = realloc(notes, (cap = cap ? cap * 2 : 16) * sizeof *notes);
            if (!more) { note_count = 0, free(text); return -1; } /* never a part of them as if it were all */
            notes = more;
        }
        struct note *n = &notes[note_count];
        static const char *const keys[] = { "\n            [\"text\"] = \"", "\n            [\"note\"] = \"", "\n            [\"chapter\"] = \"" };
        const char **fields[] = { &n->text, &n->note, &n->chapter };
        for (int k = 0; k < 3 && used < room; ++k) {
            *fields[k] = note_text + used;
            used += books_lua_string(from, close, keys[k], note_text + used, room - used) + 1;
        }
        if (used >= room) goto broken;
        double page;
        n->page = books_lua_number(from, close, "[\"pageno\"] = ", &page) ? (int)page : 0;
        ++note_count;
    }
    int result = text && (!room || note_text) ? 0 : -1;
    free(text);
    return result;
broken: /* a damaged list is never shown as if its first part were all of it */
    note_count = 0;
    free(text);
    return -1;
}

size_t notes_list(const struct note **out) { *out = notes; return note_count; }

/* Saved where the book is, under the notes folder: documents/a/Book.epub keeps
 * its notes in notes/documents/a/Book.epub.md, so no two books share a file. */
int notes_save(const char *book, const char *title, const char *author)
{
    char path[4200], next[4220];
    const char *own = strncmp(book, "/mnt/us/", 8) ? book + (*book == '/') : book + 8;
    if (snprintf(path, sizeof path, NOTES_DIR "/%s.md", own) >= (int)sizeof path) return -1;
    for (const char *part = own; part; part = strchr(part, '/') ? strchr(part, '/') + 1 : nullptr)
        if (!strncmp(part, "..", 2) && (part[2] == '/' || !part[2])) return -1; /* never above the notes folder */
    for (char *slash = strchr(path + 1, '/'); slash; slash = strchr(slash + 1, '/')) {
        *slash = 0;
        (void)mkdir(path, 0755);
        *slash = '/';
    }
    snprintf(next, sizeof next, "%s.ereaderos-save", path);
    FILE *f = note_count ? fopen(next, "we") : nullptr;
    if (!f) return -1;
    fprintf(f, "# %s\n\n%s%s", title, author, *author ? "\n\n" : "");
    const char *chapter = "";
    for (size_t i = 0; i < note_count; ++i) {
        if (*notes[i].chapter && strcmp(chapter, notes[i].chapter)) fprintf(f, "## %s\n\n", chapter = notes[i].chapter);
        if (*notes[i].text) fprintf(f, "> %s\n\n", notes[i].text);
        if (*notes[i].note) fprintf(f, "%s\n\n", notes[i].note);
        if (notes[i].page) fprintf(f, "Page %d\n\n", notes[i].page);
    }
    bool ok = !fflush(f) && !ferror(f) && !fsync(fileno(f));
    ok = !fclose(f) && ok && !rename(next, path);
    *strrchr(path, '/') = 0;
    int dir = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) ok = !fsync(dir) && ok, close(dir);
    return ok ? 0 : -1;
}
