/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Discover's worker, its own process so Home never waits on the network. Free books from Standard Ebooks
 * (standardebooks.org: their editions are CC0, the texts public domain in the United States) and Project
 * Gutenberg (gutenberg.org, its catalogue read through Gutendex: only books free of copyright).
 *   ereaderos-discover search WORDS [PAGE]      results to /run/ereaderos/discover/list, covers beside it
 *   ereaderos-discover browse WHAT [PAGE]       the same, for popular, newest or a subject
 *   ereaderos-discover about ID                 a book's abstract, length, ease and subjects
 *   ereaderos-discover get ID TITLE AUTHOR [FORMAT]  the book into /mnt/us/documents/Books, resumed and
 *                                               checked; FORMAT epub (the default), azw3, mobi, pdf or txt
 * Progress and the end are one line in /run/ereaderos/discover/state: "searching", "N found",
 * "GOT TOTAL", "done PATH" or "failed WHY". */
#include "ereaderos.h"
#include "ereaderos-net.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <linux/fs.h> /* RENAME_NOREPLACE */
#include <time.h>
#include <unistd.h>

#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#include "stb_image.h"
#pragma GCC diagnostic pop

#ifndef HERE
#define HERE "/run/ereaderos/discover/"
#define BOOKS "/mnt/us/documents/Books"
#define GOT "/mnt/us/ereaderos/discover-books"
#endif
#define SITE "https://standardebooks.org"
#define AGENT "ereaderos-discover (+https://ereaderos.org)"
enum { COVER_W = 240, COVER_H = 320, RESULTS = 24 };

static void state(const char *format, ...)
{
    char text[600];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    (void)ereaderos_write_file(HERE "state", text);
}

/* The whole answer, at most `max` bytes, or nullptr. */
static char *fetch(const char *url, size_t max, size_t *size)
{
    struct ereaderos_http h;
    if (ereaderos_https_get(&h, url, 0, nullptr, AGENT)) return nullptr;
    char *text = malloc(max + 1);
    ssize_t n = text ? ereaderos_http_read(&h, text, max) : -1;
    ereaderos_http_close(&h);
    if (n <= 0) { free(text); return nullptr; }
    text[n] = '\0', *size = (size_t)n;
    return text;
}

/* Text between `from` and the next '<', with the entities a title carries decoded; false when the text runs past
 * the buffer or the page ends first: a field cut short is no field. */
static bool text_at(const char *from, const char *end, char *out, size_t size)
{
    size_t n = 0;
    const char *p = from;
    for (; *p && *p != '<' && (!end || p < end) && n + 5 < size; ++p) {
        if (*p != '&') { out[n++] = *p; continue; }
        unsigned code = 0;
        int used = 0;
        if (!strncmp(p, "&amp;", 5)) code = '&', used = 5;
        else if (!strncmp(p, "&quot;", 6)) code = '"', used = 6;
        else if (!strncmp(p, "&lt;", 4)) code = '<', used = 4;
        else if (!strncmp(p, "&gt;", 4)) code = '>', used = 4;
        else if (p[1] == '#') { char *end; code = (unsigned)strtoul(p + 2 + (p[2] == 'x'), &end, p[2] == 'x' ? 16 : 10); used = *end == ';' ? (int)(end - p) + 1 : 0; }
        if (!used || !code) { out[n++] = *p; continue; }
        if (code < 0x80) out[n++] = (char)code; /* UTF-8, as the page is */
        else if (code < 0x800) out[n++] = (char)(0xc0 | code >> 6), out[n++] = (char)(0x80 | (code & 63));
        else if (code < 0x10000) out[n++] = (char)(0xe0 | code >> 12), out[n++] = (char)(0x80 | (code >> 6 & 63)), out[n++] = (char)(0x80 | (code & 63));
        else if (code < 0x110000) out[n++] = (char)(0xf0 | code >> 18), out[n++] = (char)(0x80 | (code >> 12 & 63)), out[n++] = (char)(0x80 | (code >> 6 & 63)), out[n++] = (char)(0x80 | (code & 63));
        p += used - 1;
    }
    out[n] = '\0';
    for (char *c = out; *c; ++c) if (*c == '\t' || *c == '\n') *c = ' ';
    return *p == '<';
}

/* A picture as Home draws it: gray, WIDTH x HEIGHT, its clear parts white. `fill` crops evenly to fill the
 * box (a cover); else the whole picture fits inside it (a logo). Written whole, then put in place. */
static bool gray(const uint8_t *data, size_t size, int width, int height, bool fill, const char *path)
{
    int w, h, channels;
    uint8_t *image = size < INT_MAX ? stbi_load_from_memory(data, (int)size, &w, &h, &channels, 2) : nullptr;
    if (!image) return false;
    uint8_t *out = malloc((size_t)width * (size_t)height);
    double a = (double)width / w, b = (double)height / h, scale = fill == (a > b) ? a : b;
    int dx = (int)(w * scale - width) / 2, dy = (int)(h * scale - height) / 2;
    for (int y = 0; out && y < height; ++y)
        for (int x = 0; x < width; ++x) {
            double fx = (x + dx) / scale, fy = (y + dy) / scale; /* outside the picture is the page: white */
            const uint8_t *p = fx < 0 || fy < 0 || fx >= w || fy >= h ? (const uint8_t[]){ 255, 255 } : image + 2 * ((size_t)fy * (size_t)w + (size_t)fx);
            out[(size_t)y * (size_t)width + (size_t)x] = (uint8_t)((p[0] * p[1] + 255 * (255 - p[1])) / 255);
        }
    stbi_image_free(image);
    char temp[300];
    snprintf(temp, sizeof temp, "%s.part", path);
    int fd = out ? open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644) : -1;
    size_t bytes = (size_t)width * (size_t)height;
    bool ok = fd >= 0 && write(fd, out, bytes) == (ssize_t)bytes;
    if (fd >= 0) close(fd);
    free(out);
    return ok && !rename(temp, path);
}

/* A cover as Home draws one: 240 x 320 gray, filled and cropped evenly. */
static bool cover(const char *url, const char *path)
{
    size_t size;
    char *jpeg = fetch(url, 1 << 20, &size);
    bool ok = jpeg && gray((const uint8_t *)jpeg, size, COVER_W, COVER_H, true, path);
    free(jpeg);
    return ok;
}

/* ereaderos-gray PICTURE OUT SIZE: an app's own logo, PNG or JPEG, fitted in a gray square for Home. */
int ereaderos_gray(int argc, char **argv)
{
    int side = argc == 4 ? atoi(argv[3]) : 0, fd = side > 0 && side <= 512 ? open(argv[1], O_RDONLY | O_CLOEXEC) : -1;
    struct stat st;
    uint8_t *data = fd >= 0 && !fstat(fd, &st) && st.st_size > 0 && st.st_size <= 4 << 20 ? malloc((size_t)st.st_size) : nullptr;
    bool ok = data && read(fd, data, (size_t)st.st_size) == st.st_size && gray(data, (size_t)st.st_size, side, side, false, argv[2]);
    if (fd >= 0) close(fd);
    free(data);
    if (!ok) fputs("usage: ereaderos-gray PICTURE OUT SIZE (a PNG or JPEG)\n", stderr);
    return !ok;
}


/* The books a page shows, from one source or two: each source's page at most, Standard Ebooks' 24 and
 * Gutenberg's 32, a book offered by both kept once, in the edition of the source asked first. */
enum { SHOWN = EREADEROS_FOUND };
static struct { char list[SHOWN * 700], jpgs[SHOWN][400], keys[SHOWN][260]; size_t used, n; bool more; } shelf;

/* One book, a line of the list: its id, title, author, and the formats it comes in. */
static void add(const char *id, const char *title, const char *author, const char *jpg, unsigned formats)
{
    char t[256], a[256], key[260], path[64];
    if (shelf.n >= SHOWN || !*title) return;
    ereaderos_book_key(title, true, t), ereaderos_book_key(author, false, a);
    snprintf(key, sizeof key, "%.128s|%.128s", t, a);
    for (size_t i = 0; i < shelf.n; ++i) if (!strcmp(shelf.keys[i], key)) return;
    snprintf(path, sizeof path, HERE "%zu.gray", shelf.n);
    (void)unlink(path); /* no cover is better than the last search's */
    memcpy(shelf.keys[shelf.n], key, sizeof key), snprintf(shelf.jpgs[shelf.n], sizeof shelf.jpgs[0], "%s", jpg);
    shelf.used += (size_t)snprintf(shelf.list + shelf.used, sizeof shelf.list - shelf.used, "%s\t%s\t%s\t%u\n", id, title, author, formats);
    ++shelf.n;
}

/* A page of Standard Ebooks' lists (a search, the popular or newest, a subject); false when unreached. */
static bool standard(const char *url, int number)
{
    size_t size, taken = 0;
    char *page = fetch(url, 1 << 21, &size);
    if (!page) return false;
    for (char *p = page; taken < RESULTS && (p = strstr(p, "typeof=\"schema:Book\" about=\""));) {
        char id[200], title[200] = "", author[200] = "", jpg[400] = "";
        p += 28;
        snprintf(id, sizeof id, "%.*s", (int)strcspn(p, "\""), p);
        char *end = strstr(p, "typeof=\"schema:Book\" about=\""), *close = strstr(p, "</li>");
        if (close && (!end || close < end)) end = close; /* the result's own end, never the page after it */
        char *name = strstr(p, "property=\"schema:name\">"), *person = strstr(p, "typeof=\"schema:Person\""), *img = strstr(p, "src=\"/images/covers/");
        if (name && (!end || name < end) && !text_at(name + 23, end, title, sizeof title)) *title = '\0';
        if (person && (!end || person < end) && (name = strstr(person, "property=\"schema:name\">")) && (!end || name < end) &&
            !text_at(name + 23, end, author, sizeof author)) *author = '\0'; /* this book's author, never the next one's */
        if (img && (!end || img < end)) { img += 5; snprintf(jpg, sizeof jpg, SITE "%.*s", (int)strcspn(img, "\""), img); }
        char *two = strstr(jpg, "cover@2x.jpg");
        if (two) memmove(two + 5, two + 8, strlen(two + 8) + 1); /* the small cover: Home draws 240 pixels wide */
        if (!*title || strncmp(id, "/ebooks/", 8)) continue;
        add(id, title, author, jpg, ereaderos_formats_of(id)), ++taken;
    }
    char next[32];
    snprintf(next, sizeof next, "page=%d&", number + 1);
    shelf.more |= strstr(page, next) != nullptr;
    free(page);
    return true;
}

/* The JSON string after its opening quote, as UTF-8 on one line; past its closing quote, or nullptr. */
static const char *json_text(const char *p, char *out, size_t size)
{
    size_t n = 0;
    for (; *p && *p != '"'; ++p) {
        unsigned c = (unsigned char)*p;
        if (c == '\\' && p[1] == 'u') {
            c = (unsigned)strtoul((char[5]){ p[2], p[3], p[4], p[5], 0 }, nullptr, 16), p += 5;
            if (c >= 0xd800 && c < 0xdc00 && p[1] == '\\' && p[2] == 'u') /* a pair, for a character past the first plane */
                c = 0x10000 + ((c - 0xd800) << 10) + ((unsigned)strtoul((char[5]){ p[3], p[4], p[5], p[6], 0 }, nullptr, 16) - 0xdc00), p += 6;
        } else if (c == '\\') c = *++p == 'n' || *p == 't' || *p == 'r' ? ' ' : (unsigned char)*p;
        if (n + 5 >= size) continue;
        if (c < 0x80 || (unsigned char)*p == c) out[n++] = (char)c; /* raw UTF-8 bytes stay as they are */
        else if (c < 0x800) out[n++] = (char)(0xc0 | c >> 6), out[n++] = (char)(0x80 | (c & 63));
        else if (c < 0x10000) out[n++] = (char)(0xe0 | c >> 12), out[n++] = (char)(0x80 | (c >> 6 & 63)), out[n++] = (char)(0x80 | (c & 63));
        else out[n++] = (char)(0xf0 | c >> 18), out[n++] = (char)(0x80 | (c >> 12 & 63)), out[n++] = (char)(0x80 | (c >> 6 & 63)), out[n++] = (char)(0x80 | (c & 63));
    }
    out[n] = '\0';
    for (char *c = out; *c; ++c) if (*c == '\t') *c = ' ';
    return *p == '"' ? p + 1 : nullptr;
}

#define GUTENDEX "https://gutendex.com/books/"
#define GUTENBERG "https://gutenberg.pglaf.org/cache/epub/" /* Project Gutenberg's own mirror */
/* A page of Project Gutenberg's books from Gutendex, its catalogue: only those free of copyright. */
static bool gutenberg(const char *url)
{
    size_t size;
    char *page = fetch(url, 1 << 21, &size);
    if (!page) return false;
    for (char *p = page; (p = strstr(p, "{\"id\":")); ) {
        int number = atoi(p + 6);
        char *next = strstr(p + 6, "{\"id\":"), *t = strstr(p, "\"title\":\""), *a = strstr(p, "\"authors\":[{\"name\":\""), *c = strstr(p, "\"copyright\":"),
             *kind = strstr(p, "\"media_type\":\"");
        char id[24], title[200] = "", author[200] = "", jpg[160];
        if (t && (!next || t < next)) (void)json_text(t + 9, title, sizeof title);
        title[strcspn(title, ";")] = '\0'; /* "Moby Dick; Or, The Whale" is Moby Dick, as the other sources name it */
        if (a && (!next || a < next)) (void)json_text(a + 20, author, sizeof author);
        char *comma = strchr(author, ','); /* "Shelley, Mary Wollstonecraft" reads Mary Wollstonecraft Shelley */
        if (comma && comma[1] == ' ') {
            char given[200];
            snprintf(given, sizeof given, "%s %.*s", comma + 2, (int)(comma - author), author);
            snprintf(author, sizeof author, "%s", given);
        }
        snprintf(id, sizeof id, "pg:%d", number);
        snprintf(jpg, sizeof jpg, GUTENBERG "%d/pg%d.cover.medium.jpg", number, number);
        bool text = !kind || (next && kind > next) || !strncmp(kind + 14, "Text\"", 5); /* never a recording or a picture */
        size_t span = next ? (size_t)(next - p) : strlen(p); /* this book's own entry */
        unsigned formats = (memmem(p, span, "\"application/epub+zip\"", 22) ? 1u << EREADEROS_EPUB : 0)
            | (memmem(p, span, "\"application/x-mobipocket-ebook\"", 32) ? 1u << EREADEROS_AZW3 | 1u << EREADEROS_MOBI : 0)
            | (memmem(p, span, "\"application/pdf\"", 17) ? 1u << EREADEROS_PDF : 0) | (memmem(p, span, "\"text/plain", 11) ? 1u << EREADEROS_TEXT : 0);
        if (number > 0 && text && formats && !(c && (!next || c < next) && !strncmp(c + 12, "true", 4))) add(id, title, author, jpg, formats);
        p = next ? next : p + 6;
        if (!next) break;
    }
    shelf.more |= strstr(page, "\"next\":\"http") != nullptr;
    free(page);
    return true;
}

/* The page for Home: the list, then the covers. The state says how many, and "more" when a source has more. */
static int publish(void)
{
    (void)ereaderos_write_file(HERE "list", shelf.list);
    state("%zu found%s", shelf.n, shelf.more ? " more" : ""); /* the books show at once; their covers follow */
    /* The covers over six connections at once, as a browser opens them: each waits on the server far
     * longer than on the wire, so six together take a sixth of the time. Home redraws when this ends. */
    enum { LANES = 6 };
    for (int lane = 0; lane < LANES; ++lane)
        if (!fork()) {
            (void)prctl(PR_SET_PDEATHSIG, SIGTERM); /* a lane ends with its search */
            for (size_t i = (size_t)lane; i < shelf.n; i += LANES) {
                char path[64];
                snprintf(path, sizeof path, HERE "%zu.gray", i);
                if (*shelf.jpgs[i]) (void)cover(shelf.jpgs[i], path);
            }
            _exit(0);
        }
    while (wait(nullptr) > 0) {}
    return 0;
}

/* Words as a URL takes them. */
static void escaped(const char *words, char *out, size_t size)
{
    size_t n = 0;
    *out = '\0';
    for (const unsigned char *w = (const unsigned char *)words; *w && n + 4 < size; ++w)
        n += (size_t)(*w == ' ' ? snprintf(out + n, 4, "+") : strchr("-_.~", *w) || (*w >= '0' && *w <= '9') || ((*w | 32) >= 'a' && (*w | 32) <= 'z')
            ? snprintf(out + n, 4, "%c", *w) : snprintf(out + n, 4, "%%%02X", *w));
}

/* Whether the owner keeps a source on, in Settings: on until turned off. */
static bool on(const char *key)
{
    char value[8];
    return ereaderos_config_get(key, value, sizeof value) || atoi(value);
}

/* A search asks the sources that are on, Standard Ebooks first: its editions lead, a book both have shows once. */
static int search(const char *words, int number)
{
    char url[512], query[200];
    bool standard_on = on("discover_standard"), gutenberg_on = on("discover_gutenberg"), reached = false;
    if (!standard_on && !gutenberg_on) { state("failed %s", "Every source is off"); return 1; }
    escaped(words, query, sizeof query);
    state("searching");
    snprintf(url, sizeof url, SITE "/ebooks?query=%s&per-page=%d&page=%d", query, RESULTS, number);
    if (standard_on) reached |= standard(url, number);
    snprintf(url, sizeof url, GUTENDEX "?search=%s&page=%d", query, number);
    if (gutenberg_on) reached |= gutenberg(url);
    if (!reached) { state("failed %s could not be reached", standard_on && gutenberg_on ? "Standard Ebooks and Project Gutenberg" : standard_on ? "Standard Ebooks" : "Project Gutenberg"); return 1; }
    return publish();
}

/* The shelves: Gutenberg's most read, Standard Ebooks' popular or newest, or one of its subjects. */
static int browse(const char *what, int number)
{
    char url[512];
    state("searching");
    if (!on(!strcmp(what, "most-read") ? "discover_gutenberg" : "discover_standard")) { state("failed %s", "This source is off"); return 1; }
    if (!strcmp(what, "most-read")) {
        snprintf(url, sizeof url, GUTENDEX "?sort=popular&page=%d", number);
        if (!gutenberg(url)) { state("failed %s", "Project Gutenberg could not be reached"); return 1; }
        return publish();
    }
    if (!strcmp(what, "popular") || !strcmp(what, "newest"))
        snprintf(url, sizeof url, SITE "/ebooks?sort=%s&per-page=%d&page=%d", *what == 'p' ? "popularity" : "newest", RESULTS, number);
    else if (*what && strspn(what, "abcdefghijklmnopqrstuvwxyz-") == strlen(what))
        snprintf(url, sizeof url, SITE "/subjects/%s?per-page=%d&page=%d", what, RESULTS, number);
    else return 2;
    if (!standard(url, number)) { state("failed %s", "Standard Ebooks could not be reached"); return 1; }
    return publish();
}

/* An EPUB is a zip whose first entry is "mimetype", whose end record closes the file, and whose central
 * directory lies whole just before that record and begins as one: a cut or patched file fails. */
static bool whole_epub(const char *path)
{
    uint8_t head[38], tail[22], directory[4];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    bool ok = fd >= 0 && !fstat(fd, &st) && st.st_size > 60 && pread(fd, head, sizeof head, 0) == (ssize_t)sizeof head &&
              !memcmp(head, "PK\3\4", 4) && !memcmp(head + 30, "mimetype", 8) &&
              pread(fd, tail, sizeof tail, st.st_size - 22) == (ssize_t)sizeof tail && !memcmp(tail, "PK\5\6", 4);
    long long size = ok ? tail[12] | tail[13] << 8 | tail[14] << 16 | (long long)tail[15] << 24 : 0;
    long long at = ok ? tail[16] | tail[17] << 8 | tail[18] << 16 | (long long)tail[19] << 24 : 0;
    ok = ok && size > 0 && at + size == st.st_size - 22 && pread(fd, directory, 4, at) == 4 && !memcmp(directory, "PK\1\2", 4);
    if (fd >= 0) close(fd);
    return ok;
}

/* A Kindle book (AZW3, or Gutenberg's KF8) begins as every Mobipocket file does, its name in the first 32
 * bytes and BOOKMOBI at 60; its length is checked by the answer's. */
static bool whole_mobi(const char *path)
{
    char head[68];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    bool ok = fd >= 0 && pread(fd, head, sizeof head, 0) == (ssize_t)sizeof head && !memcmp(head + 60, "BOOKMOBI", 8);
    if (fd >= 0) close(fd);
    return ok;
}
/* A PDF starts %PDF- and its last kilobyte holds %%EOF. */
static bool whole_pdf(const char *path)
{
    char head[5], tail[1024];
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 && !fstat(fd, &st) && st.st_size > 32 && pread(fd, head, sizeof head, 0) == (ssize_t)sizeof head && !memcmp(head, "%PDF-", 5)
        ? pread(fd, tail, sizeof tail, st.st_size > (off_t)sizeof tail ? st.st_size - (off_t)sizeof tail : 0) : -1;
    if (fd >= 0) close(fd);
    return n > 0 && memmem(tail, (size_t)n, "%%EOF", 5);
}
static bool whole(const char *path, int format)
{
    struct stat st;
    return format == EREADEROS_AZW3 || format == EREADEROS_MOBI ? whole_mobi(path) : format == EREADEROS_PDF ? whole_pdf(path)
         : format == EREADEROS_TEXT ? !stat(path, &st) && st.st_size > 0 : whole_epub(path);
}

/* A Lua string as KOReader reads it. */
static size_t lua_quoted(char *out, size_t size, const char *text)
{
    size_t n = 0;
    if (n + 1 < size) out[n++] = '"';
    for (; *text && n + 3 < size; ++text) {
        if (*text == '"' || *text == '\\') out[n++] = '\\';
        out[n++] = *text == '\n' ? ' ' : *text;
    }
    if (n + 1 < size) out[n++] = '"';
    out[n] = '\0';
    return n;
}

/* Only an EPUB names itself right in KOReader: an AZW3 can call itself by a page's name ("Uncopyright"), a
 * PDF by whatever made it, a text file by its file name. KOReader's own edit of a book's details says the source's title and author,
 * where KOReader keeps it beside the book: Library and KOReader both read it, the owner can change it. */
static void name_it(const char *path, const char *title, const char *author)
{
    char dir[700], file[740], t[600], a[600], text[1800];
    snprintf(dir, sizeof dir, "%.*s.sdr", (int)(strrchr(path, '.') - path), path);
    snprintf(file, sizeof file, "%s/custom_metadata.lua", dir);
    lua_quoted(t, sizeof t, title), lua_quoted(a, sizeof a, author);
    snprintf(text, sizeof text, "-- written by ereaderOS Discover\nreturn {\n"
             "    [\"custom_props\"] = {\n        [\"authors\"] = %s,\n        [\"title\"] = %s,\n    },\n"
             "    [\"doc_props\"] = {\n        [\"authors\"] = %s,\n        [\"title\"] = %s,\n    },\n}\n", a, t, a, t);
    if (!mkdir(dir, 0755) || errno == EEXIST) (void)ereaderos_write_file(file, text);
}

static int get(const char *id, const char *title, const char *author, int format)
{
    char url[600], slug[300], name[300], path[620], part[640], tag_file[640], tag[128] = "";
    const char *ext = ereaderos_formats[format].ext;
    int gutenberg_id = !strncmp(id, "pg:", 3) ? atoi(id + 3) : 0;
    /* Gutenberg's mirror keeps what it makes under cache/epub/N/, and a PDF, which a volunteer made, where
     * the book itself lives: a folder for each digit but the last, then N (13309 is 1/3/3/0/13309). */
    static const char *const mirror[] = { "pg%d-images-3.epub", "pg%d-images-kf8.mobi", "pg%d-images.mobi", "%d-pdf.pdf", "pg%d.txt" },
        *const own[] = { "ebooks/%d.epub3.images", "ebooks/%d.kf8.images", "ebooks/%d.kindle.images", "files/%d/%d-pdf.pdf", "ebooks/%d.txt.utf-8" };
    if (gutenberg_id && format == EREADEROS_PDF) {
        char digits[16];
        int n = snprintf(digits, sizeof digits, "%d", gutenberg_id), at = snprintf(url, sizeof url, "https://gutenberg.pglaf.org/");
        if (n == 1) at += snprintf(url + at, sizeof url - (size_t)at, "0/");
        for (int d = 0; d + 1 < n; ++d) at += snprintf(url + at, sizeof url - (size_t)at, "%c/", digits[d]);
        snprintf(url + at, sizeof url - (size_t)at, "%d/%d-pdf.pdf", gutenberg_id, gutenberg_id);
    } else if (gutenberg_id) { /* its mirror first */
        int n = snprintf(url, sizeof url, GUTENBERG "%d/", gutenberg_id);
        snprintf(url + n, sizeof url - (size_t)n, mirror[format], gutenberg_id);
    } else {
        if (format != EREADEROS_EPUB && format != EREADEROS_AZW3) { state("failed Standard Ebooks has no %s", ereaderos_formats[format].label); return 1; }
        snprintf(slug, sizeof slug, "%s", id + 8);
        for (char *c = slug; *c; ++c) if (*c == '/') *c = '_';
        char file[340];
        snprintf(file, sizeof file, "%s.%s", slug, ereaderos_formats[format].ext);
        snprintf(url, sizeof url, SITE "%s/downloads/%s?source=download", id, file);
    }
    ereaderos_book_name(name, sizeof name, title, author); /* names the card can hold */
    (void)mkdir(BOOKS, 0755);
    snprintf(part, sizeof part, BOOKS "/%s.%s.part", name, ext);
    snprintf(tag_file, sizeof tag_file, "%s.tag", part); /* the version the kept bytes belong to */
    (void)ereaderos_read_file(tag_file, tag, sizeof tag);
    tag[strcspn(tag, "\r\n")] = '\0'; /* one line, never a header of its own */
    for (size_t n = strlen(tag); n && (tag[n - 1] == ' ' || tag[n - 1] == '\t'); --n) tag[n - 1] = '\0'; /* as answers are read */
    if (*tag != '"') *tag = '\0'; /* a strong ETag or none: a weak one or a date from before this version is no version */
    long long best = 0; /* the most bytes held this run: a turn without a retry only for real progress, 512 at most */
    /* Self healing: a cut answer resumes from the bytes kept, for the same version only; five tries, waiting
     * longer each time. */
    bool rest = false; /* a pause only after a try that failed, never before a part that follows a good one */
    for (int attempt = 0, turns = 0; attempt < 5; ++attempt) {
        if (rest) sleep(1u << attempt);
        if (gutenberg_id && attempt == 2) { /* the mirror twice unanswered: Gutenberg's own site, a new version to resume */
            int n = snprintf(url, sizeof url, "https://www.gutenberg.org/");
            snprintf(url + n, sizeof url - (size_t)n, own[format], gutenberg_id, gutenberg_id);
        }
        rest = true;
        struct stat st;
        /* Kept bytes resume only under a strong validator; without one they are no book of a known version. */
        long long have = *tag && !stat(part, &st) ? (long long)st.st_size : 0;
        struct ereaderos_http h;
        if (have > best) best = have; /* progress counts from what was already held */
        if (ereaderos_https_get(&h, url, have, tag, AGENT)) {
            if (h.status == 416 && !whole(part, format)) (void)unlink(part), (void)unlink(tag_file), *tag = '\0'; /* asked past its end */
            else if (h.status != 416) { /* a part that cannot resume starts over next time, so the server may send it whole */
                if (have) (void)unlink(part), (void)unlink(tag_file), *tag = '\0';
                state("failed %s", h.error);
                continue;
            }
        } else {
            if (h.status == 206 && strcmp(h.tag, tag)) { /* a resumed answer carries the very ETag kept, or it is not ours */
                ereaderos_http_close(&h), (void)unlink(part), (void)unlink(tag_file), *tag = '\0';
                continue;
            }
            if (h.status == 200) have = 0, best = 0; /* the bytes before are gone; this answer costs a try, whatever it brings */
            int fd = open(part, O_WRONLY | O_CREAT | O_CLOEXEC | (have ? O_APPEND : O_TRUNC), 0644);
            /* A new version's tag goes down only once the old bytes are gone from the storage; if that cannot be
             * promised, or the version is not strong, the part keeps no tag and never resumes. */
            if (h.status == 200) {
                bool gone = fd >= 0 && !fsync(fd);
                snprintf(tag, sizeof tag, "%s", gone && *h.tag == '"' ? h.tag : "");
                if (*tag) (void)ereaderos_write_file(tag_file, tag); else (void)unlink(tag_file);
            }
            long long total = h.total, got = have, expected = h.length;
            bool broken = fd < 0;
            char buffer[65536];
            ssize_t n;
            while (!broken && (n = ereaderos_http_read(&h, buffer, sizeof buffer)) > 0) {
                broken = write(fd, buffer, (size_t)n) != n;
                got += n;
                state("%lld %lld", got, total);
            }
            broken |= h.broken && (expected < 0 || got - have != expected); /* each answer whole by its own length */
            ereaderos_http_close(&h);
            broken |= fd < 0 || fsync(fd);
            if (fd >= 0) close(fd);
            if (!broken && h.status == 206 && total > got && got > best && ++turns < 512) { best = got, --attempt, rest = false; continue; } /* parts that grow: free */
            if (got > best) best = got;
            if (broken || (total >= 0 && got != total)) continue;
        }
        if (!whole(part, format)) { (void)unlink(part), (void)unlink(tag_file), *tag = '\0'; state("failed %s", "the book arrived damaged"); continue; }
        /* Never over a book already there: the owner's own edition keeps its name, this one takes the next. */
        int moved = -1;
        for (int k = 1; moved && k < 100; ++k) { /* one step that fails on a name taken, even at the last moment */
            if (k == 1) snprintf(path, sizeof path, BOOKS "/%s.%s", name, ext);
            else snprintf(path, sizeof path, BOOKS "/%s (%d).%s", name, k, ext);
            moved = (int)syscall(SYS_renameat2, AT_FDCWD, part, AT_FDCWD, path, RENAME_NOREPLACE);
            if (moved && errno != EEXIST) break;
        }
        if (moved) { state("failed %s", strerror(errno)); return 1; }
        (void)unlink(tag_file);
        if (format != EREADEROS_EPUB) name_it(path, title, author);
        char kept[1200]; /* Discover's own record: which book of which shelf became which file, for "On this Kindle" */
        int line = snprintf(kept, sizeof kept, "%s\t%s\n", id, path), fd = open(GOT, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd >= 0) (void)!write(fd, kept, (size_t)line), close(fd); /* one write: a line whole or not at all */
        state("done %s", path);
        return 0;
    }
    return 1;
}

/* A language as a reader names it, from its code ("en-GB" is English). */
static const char *language(const char *code)
{
    static const char *const names[][2] = { { "en", "English" }, { "fr", "French" }, { "de", "German" }, { "es", "Spanish" }, { "it", "Italian" },
        { "pt", "Portuguese" }, { "nl", "Dutch" }, { "la", "Latin" }, { "fi", "Finnish" }, { "sv", "Swedish" }, { "da", "Danish" },
        { "no", "Norwegian" }, { "ru", "Russian" }, { "el", "Greek" }, { "zh", "Chinese" }, { "ja", "Japanese" }, { "pl", "Polish" }, { "hu", "Hungarian" } };
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) if (!strncmp(code, names[i][0], 2)) return names[i][1];
    return "";
}

/* HTML as plain text in place: tags gone, the common entities read, runs of space one space. */
static void plain(char *t)
{
    char *o = t;
    for (const char *p = t; *p;) {
        if (*p == '<') { p += strcspn(p, ">"), p += *p == '>'; continue; }
        if (*p == '&') {
            static const char *const named[][2] = { { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&#39;", "'" }, { "&nbsp;", " " } };
            size_t k = 0;
            while (k < 6 && strncmp(p, named[k][0], strlen(named[k][0]))) ++k;
            if (k < 6) { *o++ = *named[k][1], p += strlen(named[k][0]); continue; }
            if (p[1] == '#') {
                char *after;
                unsigned c = (unsigned)strtoul(p + 2 + (p[2] == 'x'), &after, p[2] == 'x' ? 16 : 10);
                if (*after == ';' && c) {
                    if (c < 0x80) *o++ = (char)c;
                    else if (c < 0x800) *o++ = (char)(0xc0 | c >> 6), *o++ = (char)(0x80 | (c & 63));
                    else *o++ = (char)(0xe0 | c >> 12), *o++ = (char)(0x80 | (c >> 6 & 63)), *o++ = (char)(0x80 | (c & 63));
                    p = after + 1;
                    continue;
                }
            }
        }
        char c = *p == '\n' || *p == '\t' || *p == '\r' ? ' ' : *p;
        ++p;
        if (c == ' ' && (o == t || o[-1] == ' ')) continue;
        *o++ = c;
    }
    while (o > t && o[-1] == ' ') --o;
    *o = '\0';
}

/* A book's page for Home, in /run/ereaderos/discover/about: one line of facts, tab-separated (the book's id,
 * its one-line abstract, its length in words, how easy it reads, its language, when this edition came out,
 * its readers last month, its subjects), then its description, a paragraph a line. A length that starts
 * with ~ is an estimate. */
static int write_about(const char *id, const char *abstract, const char *words, const char *ease, const char *lang,
                       const char *released, long long reads, const char *subjects, const char *description)
{
    static char text[1 << 14];
    snprintf(text, sizeof text, "%s\t%s\t%s\t%s\t%s\t%s\t%lld\t%s\n%s\n", id, abstract, words, ease, lang, released, reads, subjects, description);
    (void)ereaderos_write_file(HERE "about", text);
    state("about %s", id);
    return 0;
}

/* A Gutenberg book's page: its summary, the shelves Gutenberg keeps it on, its language and readers, and
 * its length from its text file's size (an English word is about 5.8 bytes with its space, past 19 KB of
 * the project's license), asked without its body. */
static int gutenberg_about(const char *id)
{
    char url[160], summary[3000] = "", subjects[300] = "", lang[24] = "", words[24] = "";
    size_t size, used = 0;
    int number = atoi(id + 3);
    snprintf(url, sizeof url, GUTENDEX "%d/", number);
    state("reading");
    char *page = fetch(url, 1 << 20, &size);
    if (!page) { state("failed %s", "Project Gutenberg could not be reached"); return 1; }
    char *s = strstr(page, "\"summaries\":[\""), *l = strstr(page, "\"languages\":[\""), *d = strstr(page, "\"download_count\":");
    if (s) (void)json_text(s + 14, summary, sizeof summary);
    char *made = strstr(summary, " (This is an automatically generated summary.)");
    if (made) *made = '\0';
    if (l) snprintf(lang, sizeof lang, "%s", language(l + 14));
    for (char *b = strstr(page, "\"bookshelves\":["); b && (b = strstr(b, "\"Category: ")) && used + 40 < sizeof subjects; b += 11) {
        char one[60];
        (void)json_text(b + 11, one, sizeof one);
        if (!strstr(subjects, one)) used += (size_t)snprintf(subjects + used, sizeof subjects - used, "%s%s", used ? "," : "", one);
    }
    long long reads = d ? atoll(d + 17) : 0;
    free(page);
    struct ereaderos_http h;
    snprintf(url, sizeof url, GUTENBERG "%d/pg%d.txt", number, number);
    (void)ereaderos_https_get(&h, url, 1LL << 40, nullptr, AGENT); /* past its end: the size, and no bytes */
    long long bytes = h.total;
    ereaderos_http_close(&h);
    if (bytes > 40000) snprintf(words, sizeof words, "~%lld", (bytes - 19000) * 10 / 58);
    return write_about(id, "", words, "", lang, "", reads, subjects, summary);
}

/* A Standard Ebooks book's page: its abstract, description, length, ease, language, release and subjects. */
static int about(const char *id)
{
    if (!strncmp(id, "pg:", 3)) return gutenberg_about(id);
    char url[400], abstract[500] = "", ease[60] = "", subjects[300] = "", lang[24] = "", released[24] = "", words[24] = "";
    static char description[6000];
    size_t size;
    snprintf(url, sizeof url, SITE "%s", id);
    state("reading");
    char *page = fetch(url, 1 << 21, &size);
    if (!page) { state("failed %s", "Standard Ebooks could not be reached"); return 1; }
    static const char abstract_at[] = "property=\"schema:abstract\" content=\"", words_at[] = "schema:wordCount\" content=\"",
        lang_at[] = "schema:inLanguage\" content=\"", date_at[] = "schema:datePublished\" content=\"";
    char *a = strstr(page, abstract_at), *w = strstr(page, words_at), *e = strstr(page, "reading ease of "), *g = strstr(page, lang_at), *r = strstr(page, date_at);
    if (a) a += sizeof abstract_at - 1, snprintf(abstract, sizeof abstract, "%.*s", (int)strcspn(a, "\""), a), plain(abstract);
    if (w) snprintf(words, sizeof words, "%lld", atoll(w + sizeof words_at - 1));
    if (e && (e = strchr(e, '(')) != nullptr) snprintf(ease, sizeof ease, "%.*s", (int)strcspn(e + 1, ")"), e + 1), *ease = (char)toupper((unsigned char)*ease);
    if (g) snprintf(lang, sizeof lang, "%s", language(g + sizeof lang_at - 1));
    int y, m, day;
    static const char *const months[] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
    if (r && sscanf(r + sizeof date_at - 1, "%d-%d-%d", &y, &m, &day) == 3 && m >= 1 && m <= 12) snprintf(released, sizeof released, "%d %s %d", day, months[m - 1], y);
    size_t used = 0;
    for (char *s = page; (s = strstr(s, "href=\"/subjects/")) && used + 40 < sizeof subjects; s += 16) {
        int n = (int)strcspn(s + 16, "\"");
        char name[40];
        snprintf(name, sizeof name, "%.*s", n, s + 16);
        if (!strstr(subjects, name)) used += (size_t)snprintf(subjects + used, sizeof subjects - used, "%s%s", used ? "," : "", name);
    }
    /* The description's paragraphs, after the box that asks for patrons. */
    char *from = strstr(page, "<section id=\"description\""), *to = from ? strstr(from, "</section>") : nullptr, *aside = from ? strstr(from, "</aside>") : nullptr;
    if (aside && aside < to) from = aside;
    used = 0;
    for (char *p = from; to && (p = strstr(p, "<p>")) && p < to;) {
        char *close = strstr(p, "</p>");
        if (!close || close > to) break;
        char one[2400];
        snprintf(one, sizeof one, "%.*s", (int)(close - p - 3), p + 3);
        plain(one);
        if (*one && used + strlen(one) + 2 < sizeof description) used += (size_t)snprintf(description + used, sizeof description - used, "%s%s", used ? "\n" : "", one);
        p = close + 4;
    }
    free(page);
    return write_about(id, abstract, words, ease, lang, released, 0, subjects, description);
}

int ereaderos_discover(int argc, char **argv)
{
    (void)mkdir("/run/ereaderos", 0755), (void)mkdir(HERE, 0755); /* /run is memory: nothing kept across a start */
    int number = argc == 4 ? atoi(argv[3]) : 1;
    if (number < 1 || number > 999) number = 1;
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "search")) return search(argv[2], number);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "browse")) return browse(argv[2], number);
    /* A book is Standard Ebooks' /ebooks/... or Gutenberg's pg:NUMBER, nothing else. */
    bool book = argc >= 3 && (!strncmp(argv[2], "/ebooks/", 8) || (!strncmp(argv[2], "pg:", 3) && argv[2][3] && strspn(argv[2] + 3, "0123456789") == strlen(argv[2] + 3)));
    if (argc == 3 && !strcmp(argv[1], "about") && book) return about(argv[2]);
    int format = EREADEROS_EPUB;
    if (argc == 6) while (format < EREADEROS_FORMATS && strcmp(argv[5], ereaderos_formats[format].code)) ++format;
    if ((argc == 5 || argc == 6) && format < EREADEROS_FORMATS && !strcmp(argv[1], "get") && book) return get(argv[2], argv[3], argv[4], format);
    fputs("usage: ereaderos-discover search WORDS [PAGE] | browse most-read|popular|newest|SUBJECT [PAGE] | about ID | get ID TITLE AUTHOR [epub|azw3|mobi|pdf|txt]\n", stderr);
    return 2;
}
