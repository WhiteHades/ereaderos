/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ereaderos-books.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define COLLECTIONS "/mnt/us/koreader/settings/collection.lua"
#define NOTES_DIR "/mnt/us/ereaderos/notes"

size_t books_lua_string(const char *from, const char *end, const char *key, char *out, size_t size)
{
    size_t n = 0, k = strlen(key);
    const char *p = from ? memmem(from, (size_t)(end - from), key, k) : nullptr;
    for (p = p ? p + k : end; p < end && *p != '"' && n + 1 < size; ++p) {
        if (*p == '\\' && p + 1 < end && *++p == 'n') { out[n++] = ' '; continue; }
        out[n++] = *p;
    }
    out[n] = '\0';
    return n;
}

void books_sidecar(const char *book, char *out, size_t size)
{
    const char *dot = strrchr(book, '.');
    char ext[8];
    snprintf(ext, sizeof ext, "%s", dot ? dot + 1 : "");
    for (char *c = ext; *c; ++c) *c = (char)tolower(*c);
    snprintf(out, size, "%.*s.sdr/metadata.%s.lua", dot ? (int)(dot - book) : (int)strlen(book), book, ext);
}

/* The whole file with a terminating zero, or nullptr. */
static char *slurp(const char *path, size_t *size)
{
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    char *text = fd >= 0 && !fstat(fd, &st) ? malloc((size_t)st.st_size + 1) : nullptr;
    ssize_t n = text ? read(fd, text, (size_t)st.st_size) : -1;
    if (fd >= 0) close(fd);
    if (n < 0) { free(text); return nullptr; }
    text[n] = '\0';
    *size = (size_t)n;
    return text;
}

static int replace(const char *path, const char *text, size_t size)
{
    char next[4200];
    snprintf(next, sizeof next, "%s.new", path);
    int fd = open(next, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    bool ok = fd >= 0 && write(fd, text, size) == (ssize_t)size && !fsync(fd);
    if (fd >= 0) ok = !close(fd) && ok;
    return ok && !rename(next, path) ? 0 : -1;
}

/* The reader's own "summary": its status, with the day it changed. */
int books_mark(const char *book, bool finished)
{
    char path[4200], day[16], *out = nullptr;
    size_t size = 0, length = 0;
    time_t now = time(nullptr);
    strftime(day, sizeof day, "%Y-%m-%d", localtime(&now));
    books_sidecar(book, path, sizeof path);
    char *slash = strrchr(path, '/');
    *slash = '\0';
    (void)mkdir(path, 0755);
    *slash = '/';
    char *text = slurp(path, &size);
    FILE *f = open_memstream(&out, &length);
    if (!f) { free(text); return -1; }
    char *summary = text ? strstr(text, "\n    [\"summary\"] = {") : nullptr, *after = summary ? strstr(summary + 1, "\n    }") : nullptr;
    char *end = text ? strrchr(text, '}') : nullptr;
    const char *head = text ? text : "return {", *status = finished ? "complete" : "reading";
    size_t keep = summary ? (size_t)(summary - text) : end ? (size_t)(end - text) : strlen(head);
    while (keep && head[keep - 1] == '\n') --keep;
    fprintf(f, "%.*s\n    [\"summary\"] = {\n        [\"modified\"] = \"%s\",\n        [\"status\"] = \"%s\",\n    },", (int)keep, head, day, status);
    if (after) fputs(after + 6 + (after[6] == ','), f);
    else fputs("\n}\n", f);
    fclose(f);
    int result = replace(path, out, length);
    free(out);
    free(text);
    return result;
}

/* ---- collections ----------------------------------------------------------- */

static struct { char name[64]; const char *start, *end; } coll[24];
static size_t colls;
static char *coll_text;
static size_t coll_size;

void collections_load(void)
{
    free(coll_text);
    colls = 0;
    coll_text = slurp(COLLECTIONS, &coll_size);
    for (const char *p = coll_text; p && (p = strstr(p, "\n    [\"")) && colls < sizeof coll / sizeof *coll;) {
        p += 5;
        const char *line = p + strcspn(p, "\n");
        typeof(*coll) *c = &coll[colls];
        books_lua_string(p, line, "[\"", c->name, sizeof c->name);
        if (line[-1] != '{' && strncmp(line - 4, "= {}", 4) && strncmp(line - 5, "= {},", 5)) continue;
        c->start = line;
        c->end = line[-1] == '{' ? strstr(line, "\n    }") : line;
        if (!c->end) break;
        p = c->end;
        ++colls;
    }
}

size_t collections_count(void) { return colls; }
const char *collections_name(size_t i) { return strcmp(coll[i].name, "favorites") ? coll[i].name : "Favorites"; }

/* The next file entry of collection i from p; its path in out, or nullptr. */
static const char *entry(size_t i, const char *p, char out[4096])
{
    static const char key[] = "[\"file\"] = \"";
    p = memmem(p, (size_t)(coll[i].end - p), key, sizeof key - 1);
    if (p) books_lua_string(p, coll[i].end, key, out, 4096);
    return p ? p + sizeof key : nullptr;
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

static void put_string(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; ++s) { if (*s == '"' || *s == '\\') fputc('\\', f); fputc(*s, f); }
    fputc('"', f);
}

/* Writes the file again: collection `which` gains or loses `book` (or goes,
 * without one), the others stay as they are, and `added` is a new one. */
static int write_collections(size_t which, const char *book, const char *added)
{
    char *out = nullptr, path[4096];
    size_t length = 0;
    FILE *f = open_memstream(&out, &length);
    if (!f) return -1;
    fputs("-- " COLLECTIONS "\nreturn {\n", f);
    for (size_t i = 0; i < colls; ++i) {
        if (i == which && !book) continue;
        fputs("    [", f);
        put_string(f, coll[i].name);
        fputs("] = {", f);
        if (i != which) fwrite(coll[i].start, 1, (size_t)(coll[i].end - coll[i].start), f);
        else {
            int n = 0;
            bool had = false;
            for (const char *p = coll[i].start; (p = entry(i, p, path));) {
                if (!strcmp(path, book)) { had = true; continue; }
                fprintf(f, "\n        [%d] = {\n            [\"file\"] = ", ++n);
                put_string(f, path);
                fprintf(f, ",\n            [\"order\"] = %d,\n        },", n);
            }
            if (!had) {
                fprintf(f, "\n        [%d] = {\n            [\"file\"] = ", ++n);
                put_string(f, book);
                fprintf(f, ",\n            [\"order\"] = %d,\n        },", n);
            }
            const char *settings = memmem(coll[i].start, (size_t)(coll[i].end - coll[i].start), "\n        [\"settings\"]", 21);
            if (settings) fwrite(settings, 1, (size_t)(coll[i].end - settings), f);
            else fprintf(f, "\n        [\"settings\"] = {\n            [\"order\"] = %zu,\n        },", i + 1);
        }
        fputs("\n    },\n", f);
    }
    if (added) {
        fputs("    [", f);
        put_string(f, added);
        fprintf(f, "] = {\n        [\"settings\"] = {\n            [\"order\"] = %zu,\n        },\n    },\n", colls + 1);
    }
    fputs("}\n", f);
    fclose(f);
    (void)mkdir("/mnt/us/koreader/settings", 0755);
    int result = replace(COLLECTIONS, out, length);
    free(out);
    collections_load();
    return result;
}

int collections_toggle(size_t i, const char *book) { return write_collections(i, book, nullptr); }
int collections_remove(size_t i) { return write_collections(i, nullptr, nullptr); }
int collections_add(const char *name)
{
    for (size_t i = 0; i < colls; ++i) if (!strcasecmp(collections_name(i), name)) return -1;
    return *name ? write_collections(SIZE_MAX, "", name) : -1;
}

/* ---- highlights and notes --------------------------------------------------- */

static struct note *notes;
static size_t note_count;
static char *note_text;

size_t notes_load(const char *book, const struct note **out)
{
    char path[4200];
    size_t size = 0, used = 0, cap = 0;
    books_sidecar(book, path, sizeof path);
    free(notes), free(note_text);
    notes = nullptr, note_text = nullptr, note_count = 0;
    char *text = slurp(path, &size), *p = text ? strstr(text, "\n    [\"annotations\"] = {\n") : nullptr;
    const char *end = p ? strstr(p + 1, "\n    }") : nullptr;
    if (end) note_text = malloc((size_t)(end - p) + 1);
    while (note_text && (p = strstr(p + 1, "\n        [")) && p < end) {
        char *close = strstr(p, "\n        }");
        if (!close) break;
        /* A bookmark has no drawer: only marked text and notes are listed. */
        if (!memmem(p, (size_t)(close - p), "[\"drawer\"]", 10)) { p = close; continue; }
        if (note_count == cap && !(notes = realloc(notes, (cap = cap ? cap * 2 : 16) * sizeof *notes))) break;
        struct note *n = &notes[note_count++];
        static const char *const keys[] = { "\n            [\"text\"] = \"", "\n            [\"note\"] = \"", "\n            [\"chapter\"] = \"" };
        const char **fields[] = { &n->text, &n->note, &n->chapter };
        for (int k = 0; k < 3; ++k) {
            *fields[k] = note_text + used;
            used += books_lua_string(p, close, keys[k], note_text + used, (size_t)(close - p)) + 1;
        }
        const char *page = memmem(p, (size_t)(close - p), "[\"pageno\"] = ", 13);
        n->page = page ? atoi(page + 13) : 0;
        p = close;
    }
    free(text);
    *out = notes;
    return note_count;
}

int notes_save(const char *title, const char *author)
{
    char path[512], name[128];
    snprintf(name, sizeof name, "%.100s", title);
    for (char *c = name; *c; ++c) if (strchr("/\\:*?\"<>|", *c)) *c = '-';
    (void)mkdir("/mnt/us/ereaderos", 0755);
    (void)mkdir(NOTES_DIR, 0755);
    snprintf(path, sizeof path, NOTES_DIR "/%s.md", name);
    char *out = nullptr;
    size_t length = 0;
    FILE *f = open_memstream(&out, &length);
    if (!f) return -1;
    fprintf(f, "# %s\n\n%s%s", title, author, *author ? "\n\n" : "");
    const char *chapter = "";
    for (size_t i = 0; i < note_count; ++i) {
        if (*notes[i].chapter && strcmp(chapter, notes[i].chapter)) fprintf(f, "## %s\n\n", chapter = notes[i].chapter);
        if (*notes[i].text) fprintf(f, "> %s\n\n", notes[i].text);
        if (*notes[i].note) fprintf(f, "%s\n\n", notes[i].note);
        if (notes[i].page) fprintf(f, "Page %d\n\n", notes[i].page);
    }
    fclose(f);
    int result = replace(path, out, length);
    free(out);
    return result;
}
