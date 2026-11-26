/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Discover's worker, its own process so Home never waits on the network. Free books from Standard Ebooks
 * (standardebooks.org: their editions are CC0, the texts public domain in the United States).
 *   ereaderos-discover search WORDS [PAGE]      results to /run/ereaderos/discover/list, covers beside it
 *   ereaderos-discover browse WHAT [PAGE]       the same, for popular, newest or a subject
 *   ereaderos-discover about ID                 a book's abstract, length, ease and subjects
 *   ereaderos-discover get ID TITLE AUTHOR       the book into /mnt/us/documents/Books, resumed and checked
 * Progress and the end are one line in /run/ereaderos/discover/state: "searching", "N found",
 * "GOT TOTAL", "done PATH" or "failed WHY". */
#include "ereaderos.h"
#include "ereaderos-net.h"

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

/* Words as a URL takes them. */
static void escaped(const char *words, char *out, size_t size)
{
    size_t n = 0;
    *out = '\0';
    for (const unsigned char *w = (const unsigned char *)words; *w && n + 4 < size; ++w)
        n += (size_t)(*w == ' ' ? snprintf(out + n, 4, "+") : strchr("-_.~", *w) || (*w >= '0' && *w <= '9') || ((*w | 32) >= 'a' && (*w | 32) <= 'z')
            ? snprintf(out + n, 4, "%c", *w) : snprintf(out + n, 4, "%%%02X", *w));
}

/* One page of books from the site's lists (a search, the popular or newest, a subject): the list for
 * Home, then their covers. The state says how many, and "more" when the site has a next page. */
static int books(const char *url, int number)
{
    size_t size;
    state("searching");
    char *page = fetch(url, 1 << 21, &size);
    if (!page) { state("failed %s", "Standard Ebooks could not be reached"); return 1; }
    char list[RESULTS * 700] = "", jpgs[RESULTS][400];
    size_t used = 0, found = 0;
    for (char *p = page; found < RESULTS && (p = strstr(p, "typeof=\"schema:Book\" about=\""));) {
        char id[200], title[200] = "", author[200] = "", jpg[400] = "", path[64];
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
        snprintf(path, sizeof path, HERE "%zu.gray", found);
        (void)unlink(path); /* no cover is better than the last search's */
        memcpy(jpgs[found], jpg, sizeof jpg);
        used += (size_t)snprintf(list + used, sizeof list - used, "%s\t%s\t%s\n", id, title, author);
        ++found;
    }
    char next[32];
    snprintf(next, sizeof next, "page=%d&", number + 1);
    bool more = strstr(page, next) != nullptr;
    free(page);
    (void)ereaderos_write_file(HERE "list", list);
    state("%zu found%s", found, more ? " more" : ""); /* the books show at once; their covers follow */
    /* The covers over six connections at once, as a browser opens them: each waits on the server far
     * longer than on the wire, so six together take a sixth of the time. Home redraws when this ends. */
    enum { LANES = 6 };
    for (int lane = 0; lane < LANES; ++lane)
        if (!fork()) {
            (void)prctl(PR_SET_PDEATHSIG, SIGTERM); /* a lane ends with its search */
            for (size_t i = (size_t)lane; i < found; i += LANES) {
                char path[64];
                snprintf(path, sizeof path, HERE "%zu.gray", i);
                if (*jpgs[i]) (void)cover(jpgs[i], path);
            }
            _exit(0);
        }
    while (wait(nullptr) > 0) {}
    return 0;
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

static int get(const char *id, const char *title, const char *author)
{
    char url[600], slug[300], name[300], path[620], part[640], tag_file[640], tag[128] = "";
    snprintf(slug, sizeof slug, "%s", id + 8);
    for (char *c = slug; *c; ++c) if (*c == '/') *c = '_';
    snprintf(url, sizeof url, SITE "%s/downloads/%s.epub?source=download", id, slug);
    ereaderos_book_name(name, sizeof name, title, author); /* names the card can hold */
    (void)mkdir(BOOKS, 0755);
    snprintf(part, sizeof part, BOOKS "/%s.epub.part", name);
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
        rest = true;
        struct stat st;
        /* Kept bytes resume only under a strong validator; without one they are no book of a known version. */
        long long have = *tag && !stat(part, &st) ? (long long)st.st_size : 0;
        struct ereaderos_http h;
        if (have > best) best = have; /* progress counts from what was already held */
        if (ereaderos_https_get(&h, url, have, tag, AGENT)) {
            if (h.status == 416 && !whole_epub(part)) (void)unlink(part), (void)unlink(tag_file), *tag = '\0'; /* asked past its end */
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
        if (!whole_epub(part)) { (void)unlink(part), (void)unlink(tag_file), *tag = '\0'; state("failed %s", "the book arrived damaged"); continue; }
        /* Never over a book already there: the owner's own edition keeps its name, this one takes the next. */
        int moved = -1;
        for (int k = 1; moved && k < 100; ++k) { /* one step that fails on a name taken, even at the last moment */
            if (k == 1) snprintf(path, sizeof path, BOOKS "/%s.epub", name);
            else snprintf(path, sizeof path, BOOKS "/%s (%d).epub", name, k);
            moved = (int)syscall(SYS_renameat2, AT_FDCWD, part, AT_FDCWD, path, RENAME_NOREPLACE);
            if (moved && errno != EEXIST) break;
        }
        if (moved) { state("failed %s", strerror(errno)); return 1; }
        (void)unlink(tag_file);
        char kept[1200]; /* Discover's own record: which book of which shelf became which file, for "On this Kindle" */
        int line = snprintf(kept, sizeof kept, "%s\t%s\n", id, path), fd = open(GOT, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd >= 0) (void)!write(fd, kept, (size_t)line), close(fd); /* one write: a line whole or not at all */
        state("done %s", path);
        return 0;
    }
    return 1;
}

static int search(const char *words, int number)
{
    char url[512], query[200];
    escaped(words, query, sizeof query);
    snprintf(url, sizeof url, SITE "/ebooks?query=%s&per-page=%d&page=%d", query, RESULTS, number);
    return books(url, number);
}

/* The site's own shelves: popular, newest, or one of its subjects (a name of letters and dashes). */
static int browse(const char *what, int number)
{
    char url[512];
    if (!strcmp(what, "popular") || !strcmp(what, "newest"))
        snprintf(url, sizeof url, SITE "/ebooks?sort=%s&per-page=%d&page=%d", *what == 'p' ? "popularity" : "newest", RESULTS, number);
    else if (*what && strspn(what, "abcdefghijklmnopqrstuvwxyz-") == strlen(what))
        snprintf(url, sizeof url, SITE "/subjects/%s?per-page=%d&page=%d", what, RESULTS, number);
    else return 2;
    return books(url, number);
}

/* A book's page, in one line for Home: its one-line abstract, its length in words, how easy it reads,
 * and its subjects, tab-separated, in /run/ereaderos/discover/about. */
static int about(const char *id)
{
    char url[400], line[1200] = "", abstract[500] = "", ease[60] = "", subjects[300] = "";
    size_t size;
    snprintf(url, sizeof url, SITE "%s", id);
    state("reading");
    char *page = fetch(url, 1 << 21, &size);
    if (!page) { state("failed %s", "Standard Ebooks could not be reached"); return 1; }
    static const char abstract_at[] = "property=\"schema:abstract\" content=\"", words_at[] = "schema:wordCount\" content=\"";
    char *a = strstr(page, abstract_at), *w = strstr(page, words_at), *e = strstr(page, "reading ease of ");
    if (a) a += sizeof abstract_at - 1, snprintf(abstract, sizeof abstract, "%.*s", (int)strcspn(a, "\""), a);
    long long words = w ? atoll(w + sizeof words_at - 1) : 0;
    if (e && (e = strchr(e, '(')) != nullptr) snprintf(ease, sizeof ease, "%.*s", (int)strcspn(e + 1, ")"), e + 1);
    size_t used = 0;
    for (char *s = page; (s = strstr(s, "href=\"/subjects/")) && used + 40 < sizeof subjects; s += 16) {
        int n = (int)strcspn(s + 16, "\"");
        char name[40];
        snprintf(name, sizeof name, "%.*s", n, s + 16);
        if (!strstr(subjects, name)) used += (size_t)snprintf(subjects + used, sizeof subjects - used, "%s%s", used ? "," : "", name);
    }
    free(page);
    for (char *c = abstract; *c; ++c) if (*c == '\t' || *c == '\n') *c = ' ';
    snprintf(line, sizeof line, "%s\t%lld\t%s\t%s\n", abstract, words, ease, subjects);
    (void)ereaderos_write_file(HERE "about", line);
    state("about %s", id);
    return 0;
}

int ereaderos_discover(int argc, char **argv)
{
    (void)mkdir("/run/ereaderos", 0755), (void)mkdir(HERE, 0755); /* /run is memory: nothing kept across a start */
    int number = argc == 4 ? atoi(argv[3]) : 1;
    if (number < 1 || number > 999) number = 1;
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "search")) return search(argv[2], number);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "browse")) return browse(argv[2], number);
    if (argc == 3 && !strcmp(argv[1], "about") && !strncmp(argv[2], "/ebooks/", 8)) return about(argv[2]);
    if (argc == 5 && !strcmp(argv[1], "get") && !strncmp(argv[2], "/ebooks/", 8)) return get(argv[2], argv[3], argv[4]);
    fputs("usage: ereaderos-discover search WORDS [PAGE] | browse popular|newest|SUBJECT [PAGE] | about ID | get ID TITLE AUTHOR\n", stderr);
    return 2;
}
