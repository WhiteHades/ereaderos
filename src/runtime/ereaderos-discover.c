/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Discover's worker, its own process so Home never waits on the network. Free books from Standard Ebooks
 * (standardebooks.org: their editions are CC0, the texts public domain in the United States) and Project
 * Gutenberg (gutenberg.org, its catalogue read through Gutendex: only books free of copyright).
 *   ereaderos-discover search WORDS [PAGE]      results to /run/ereaderos/discover/list, covers beside it
 *   ereaderos-discover browse WHAT [PAGE]       the same, for popular, newest or a subject
 *   ereaderos-discover about ID                 a book's abstract, length, ease and subjects
 *   ereaderos-discover get ID TITLE AUTHOR [FORMAT]  the book into /mnt/us/documents/Books, resumed and
 *                                               checked; FORMAT epub (the default), mobi or pdf
 * Progress and the end are one line in /run/ereaderos/discover/state: "searching", "N found",
 * "GOT TOTAL", "done PATH" or "failed WHY". */
#include "ereaderos.h"
#include "ereaderos-net.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <ftw.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/mman.h>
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
#define KEPT "/mnt/us/ereaderos/cache/discover/" /* on the card: what was read survives a restart */
#endif
#ifndef KEPT
#define KEPT HERE "kept/"
#endif
#define SITE "https://standardebooks.org"
#define AGENT "ereaderos-discover (+https://ereaderos.org)"
enum { COVER_W = 240, COVER_H = 320, RESULTS = 24 };

/* What Home reads, put down whole: written aside, then renamed over the old, so a read is one or the other. */
static void put(const char *path, const char *text)
{
    char fresh[96];
    snprintf(fresh, sizeof fresh, "%s.new", path);
    if (!ereaderos_write_file(fresh, text) && rename(fresh, path)) (void)unlink(fresh);
}

static void state(const char *format, ...)
{
    char text[600];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    put(HERE "state", text);
}

/* The whole answer, at most `max` bytes, or nullptr. */
static bool server_failed; /* the last fetch reached the server, which then failed or kept silent */
static char *fetch(const char *url, size_t max, size_t *size)
{
    struct ereaderos_http h;
    server_failed = false;
    if (ereaderos_https_get(&h, url, 0, nullptr, AGENT))
        return server_failed = h.status >= 500 || (h.error && !strcmp(h.error, "answer")), nullptr;
    char *text = malloc(max + 1);
    ssize_t n = text ? ereaderos_http_read(&h, text, max) : -1;
    bool cut = h.broken || (h.length >= 0 && n != h.length) || (size_t)n == max; /* short of its length, or past what is kept: not the answer */
    ereaderos_http_close(&h);
    if (n <= 0 || cut) { free(text); server_failed = true; return nullptr; } /* it answered, then stopped */
    text[n] = '\0', *size = (size_t)n;
    return text;
}

/* ---- Discover's own record of what it read: a source's page of books, a book's page, a cover, kept on the
 * card with when it came and its version. A repeat costs nothing while it is fresh, asks only for what
 * changed after, and a source that fails answers from what was kept. What it keeps is what it read, never
 * a site's raw page: Standard Ebooks asks that its pages are not stored. ---- */
enum { FRESH_LIST = 6 * 3600, FRESH_PAGE = 7 * 86400, FRESH_COVER = 30 * 86400, KEPT_MAX = 32 << 20 };

static void kept_name(const char *key, char out[160])
{
    unsigned long long h = 14695981039346656037ULL; /* FNV-1a */
    for (const unsigned char *c = (const unsigned char *)key; *c; ++c) h = (h ^ *c) * 1099511628211ULL;
    snprintf(out, 160, KEPT "%016llx", h);
}

/* What is kept for this key (its own memory, ended by a NUL), its age in seconds (a time ahead of the clock
 * counts as old) and its version; nullptr when nothing whole is kept. The file names its key and length,
 * so another key's file or a cut one is never taken. */
static char *kept(const char *key, size_t *size, long long *age, char version[128])
{
    char name[160];
    kept_name(key, name);
    int fd = open(name, O_RDONLY | O_CLOEXEC);
    struct stat st;
    char *all = fd >= 0 && !fstat(fd, &st) && st.st_size > 0 && st.st_size < 4 << 20 ? malloc((size_t)st.st_size + 1) : nullptr;
    ssize_t n = all ? pread(fd, all, (size_t)st.st_size, 0) : -1;
    if (fd >= 0) close(fd);
    if (n <= 0) { free(all); return nullptr; }
    all[n] = '\0';
    /* "kept 1", when, length, version (maybe empty), key: one tab between each, one line */
    /* Each number is digits only and the line's own: strtoll would skip a newline as space. */
    char *head_end = memchr(all, '\n', (size_t)n), *p = all + 7, *v = nullptr, *key_at = nullptr;
    long long stored = head_end && head_end > p && !strncmp(all, "kept 1\t", 7) && *p >= '0' && *p <= '9' ? strtoll(p, &p, 10) : 0, length = -1;
    if (stored && p < head_end && *p == '\t' && p[1] >= '0' && p[1] <= '9') length = strtoll(p + 1, &p, 10);
    if (length >= 0 && p < head_end && *p == '\t') v = p + 1, key_at = memchr(v, '\t', (size_t)(head_end - v));
    if (!key_at || (size_t)(head_end - key_at - 1) != strlen(key) || memcmp(key_at + 1, key, strlen(key)) || length != n - (head_end + 1 - all)) { free(all); return nullptr; }
    snprintf(version, 128, "%.*s", (int)(key_at - v), v);
    *size = (size_t)length;
    memmove(all, head_end + 1, (size_t)length + 1);
    long long now = (long long)time(nullptr);
    *age = stored > now + 60 ? LLONG_MAX : now - stored;
    return all;
}

static void keep(const char *key, const char *version, const char *body, size_t size)
{
    char name[160], fresh[170];
    (void)mkdir("/mnt/us/ereaderos/cache", 0755), (void)mkdir(KEPT, 0755);
    kept_name(key, name);
    snprintf(fresh, sizeof fresh, "%s.new", name);
    int fd = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    char head[600];
    int n = snprintf(head, sizeof head, "kept 1\t%lld\t%zu\t%.127s\t%s\n", (long long)time(nullptr), size, strpbrk(version, "\t\n") ? "" : version, key);
    bool ok = n > 0 && n < (int)sizeof head && !strpbrk(key, "\t\n") && write(fd, head, (size_t)n) == n && write(fd, body, size) == (ssize_t)size;
    close(fd);
    if (!ok || rename(fresh, name)) (void)unlink(fresh); /* whole or not at all */
}

/* Past its size the record loses its oldest until three quarters is left. */
static int by_time(const void *a, const void *b)
{
    time_t x = ((const struct stat *)a)->st_mtime, y = ((const struct stat *)b)->st_mtime;
    return (x > y) - (x < y);
}
static void kept_trim(void)
{
    enum { MOST = 4096 };
    static struct { struct stat st; char name[24]; } files[MOST];
    DIR *d = opendir(KEPT);
    size_t n = 0;
    long long total = 0;
    for (struct dirent *e; d && n < MOST && (e = readdir(d));) {
        char path[200];
        snprintf(path, sizeof path, KEPT "%.23s", e->d_name);
        if (*e->d_name == '.' || stat(path, &files[n].st)) continue;
        snprintf(files[n].name, sizeof files[n].name, "%.23s", e->d_name), total += files[n].st.st_size, ++n;
    }
    if (d) closedir(d);
    if (total <= KEPT_MAX) return;
    qsort(files, n, sizeof *files, by_time); /* the stat leads each entry, so it sorts them whole */
    for (size_t i = 0; i < n && total > KEPT_MAX / 4 * 3; ++i) {
        char path[200];
        snprintf(path, sizeof path, KEPT "%s", files[i].name);
        if (!unlink(path)) total -= files[i].st.st_size;
    }
}

/* An answer through the record: the kept copy while it is fresh; after, asked again with its version, so
 * an unchanged answer is a few bytes; on a failure, the kept copy however old. */
static char *fetch_kept(const char *url, size_t max, size_t *size, long long fresh)
{
    char version[128] = "";
    long long age = 0;
    size_t n = 0;
    char *copy = kept(url, &n, &age, version);
    if (copy && age < fresh) return *size = n, copy;
    struct ereaderos_http h;
    if (ereaderos_https_get(&h, url, 0, copy && *version ? version : nullptr, AGENT)) {
        if (copy && h.status == 304) keep(url, version, copy, n); /* the same: fresh again */
        if (copy) *size = n;
        return copy;
    }
    char *text = malloc(max + 1);
    ssize_t got = text ? ereaderos_http_read(&h, text, max) : -1;
    bool whole = got > 0 && (h.length < 0 || got == h.length);
    ereaderos_http_close(&h);
    if (!whole) { free(text); if (copy) *size = n; return copy; }
    text[got] = '\0', *size = (size_t)got;
    keep(url, *h.tag ? h.tag : h.modified, text, (size_t)got);
    free(copy);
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

/* One axis of a scale: output pixel i covers source pixels first[i] onwards, the k-th by w[i * most + k] 256ths
 * of it; a picture smaller than its box is spread, each output pixel one source pixel's worth, blended. */
static int *axis(int n, double scale, int offset, int most, uint16_t *w)
{
    int *first = w ? malloc(sizeof *first * (size_t)n) : nullptr;
    for (int i = 0; first && i < n; ++i) {
        double a = (i + offset) / scale, b = (i + offset + 1) / scale;
        if (b - a < 1) { double c = (a + b) / 2; a = c - 0.5, b = c + 0.5; }
        first[i] = (int)floor(a);
        for (int k = 0; k < most; ++k) {
            double lo = fmax(a, first[i] + k), hi = fmin(b, first[i] + k + 1);
            w[i * most + k] = hi > lo ? (uint16_t)lrint((hi - lo) * 256) : 0;
        }
    }
    return first;
}

/* A picture as Home draws it: gray, WIDTH x HEIGHT, its clear parts white. `fill` crops evenly to fill the
 * box (a cover); else the whole picture fits inside it (a logo). Written whole, then put in place. */
static bool gray(const uint8_t *data, size_t size, int width, int height, bool fill, const char *path)
{
    int w, h, channels;
    uint8_t *image = size < INT_MAX ? stbi_load_from_memory(data, (int)size, &w, &h, &channels, 2) : nullptr;
    if (!image) return false;
    double a = (double)width / w, b = (double)height / h, scale = fill == (a > b) ? a : b;
    int dx = (int)(w * scale - width) / 2, dy = (int)(h * scale - height) / 2, most = (int)ceil(1 / scale) + 2;
    /* Each cover pixel is the average of all the picture under it, the edge pixels by how much of them it
     * covers: no detail skipped, so no jagged edges or moiré. Outside the picture is the page: white. Done
     * one axis at a time in whole numbers (256ths of a pixel), a cover from a 1400 x 2100 picture in tens of ms. */
    uint16_t *wx = calloc((size_t)width * (size_t)most, sizeof *wx), *wy = calloc((size_t)height * (size_t)most, sizeof *wy);
    int *fx = axis(width, scale, dx, most, wx), *fy = axis(height, scale, dy, most, wy);
    uint32_t *across = malloc((size_t)h * (size_t)width * sizeof *across), *sx = calloc((size_t)width, sizeof *sx);
    uint8_t *out = malloc((size_t)width * (size_t)height);
    bool made = wx && wy && fx && fy && across && sx && out;
    for (int x = 0; made && x < width; ++x) for (int k = 0; k < most; ++k) sx[x] += wx[x * most + k];
    for (int y = 0; made && y < h; ++y) { /* each picture row, across: the page's white under clear parts */
        const uint8_t *row = image + 2 * (size_t)y * (size_t)w;
        for (int x = 0; x < width; ++x) {
            uint32_t sum = 0;
            for (int k = 0, at = fx[x]; k < most; ++k, ++at) {
                unsigned alpha = at < 0 || at >= w ? 0 : row[2 * at + 1], v = alpha == 255 ? row[2 * at] /* opaque, as a JPEG is */
                    : (((at < 0 || at >= w ? 0 : row[2 * at] * alpha) + 255 * (255 - alpha)) * 257 + 32896) >> 16; /* x / 255, rounded, with no divide: the A9 has none */
                sum += wx[x * most + k] * v;
            }
            across[(size_t)y * (size_t)width + (size_t)x] = sum;
        }
    }
    for (int y = 0; made && y < height; ++y) /* then down */
        for (int x = 0; x < width; ++x) {
            uint64_t sum = 0, area = 0;
            for (int k = 0, at = fy[y]; k < most; ++k, ++at) {
                uint16_t weight = wy[y * most + k];
                sum += (uint64_t)weight * (at < 0 || at >= h ? 255u * sx[x] : across[(size_t)at * (size_t)width + (size_t)x]), area += weight;
            }
            area *= sx[x];
            out[(size_t)y * (size_t)width + (size_t)x] = (uint8_t)(area ? (sum + area / 2) / area : 255);
        }
    free(wx), free(wy), free(fx), free(fy), free(across), free(sx);
    if (!made) free(out), out = nullptr;
    stbi_image_free(image);
    char temp[PATH_MAX];
    if ((size_t)snprintf(temp, sizeof temp, "%s.part", path) >= sizeof temp) { free(out); return false; }
    int fd = out ? open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644) : -1;
    size_t bytes = (size_t)width * (size_t)height;
    bool ok = fd >= 0 && write(fd, out, bytes) == (ssize_t)bytes;
    if (fd >= 0) close(fd);
    free(out);
    return ok && !rename(temp, path);
}

/* A cover as Home draws it, 240 x 320 gray, filled and cropped evenly: kept already made (a Kindle takes
 * about 0.1 s to make one), else made from the picture, itself kept. */
static bool cover(const char *url, const char *path)
{
    char key[460], version[128];
    long long age = 0;
    size_t size = 0;
    snprintf(key, sizeof key, "cover %s", url); /* "gray" keys hold covers made by the nearest pixel: never reused */
    char *made = kept(key, &size, &age, version);
    bool ok = made && size == COVER_W * COVER_H && age < FRESH_COVER;
    if (ok) { /* pixels, zeros among them: written by length, whole or not at all */
        char fresh[80];
        snprintf(fresh, sizeof fresh, "%s.new", path);
        int fd = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        ok = fd >= 0 && write(fd, made, size) == (ssize_t)size;
        if (fd >= 0) close(fd);
        ok = ok && !rename(fresh, path);
        if (!ok) (void)unlink(fresh);
    }
    free(made);
    if (ok) return true;
    char *jpeg = fetch_kept(url, 1 << 20, &size, FRESH_COVER);
    ok = jpeg && gray((const uint8_t *)jpeg, size, COVER_W, COVER_H, true, path);
    free(jpeg);
    static uint8_t pixels[COVER_W * COVER_H];
    int fd = ok ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (fd >= 0 && read(fd, pixels, sizeof pixels) == (ssize_t)sizeof pixels) keep(key, "", (const char *)pixels, sizeof pixels);
    if (fd >= 0) close(fd);
    return ok;
}

/* ereaderos-gray PICTURE OUT SIZE: an app's own logo, PNG or JPEG, fitted in a gray square for Home. */
static int epub_visit(const char *path, const struct stat *st, int type, struct FTW *walk);
int ereaderos_gray(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "covers")) return nftw(argv[2], epub_visit, 16, FTW_PHYS | FTW_ACTIONRETVAL) < 0;
    int side = argc == 4 ? atoi(argv[3]) : 0, fd = side > 0 && side <= 512 ? open(argv[1], O_RDONLY | O_CLOEXEC) : -1;
    struct stat st;
    uint8_t *data = fd >= 0 && !fstat(fd, &st) && st.st_size > 0 && st.st_size <= 4 << 20 ? malloc((size_t)st.st_size) : nullptr;
    bool ok = data && read(fd, data, (size_t)st.st_size) == st.st_size && gray(data, (size_t)st.st_size, side, side, false, argv[2]);
    if (fd >= 0) close(fd);
    free(data);
    if (!ok) fputs("usage: ereaderos-gray PICTURE OUT SIZE | covers LIBRARY\n", stderr);
    return !ok;
}

static unsigned u16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static size_t u32(const uint8_t *p) { return (size_t)p[0] | (size_t)p[1] << 8 | (size_t)p[2] << 16 | (size_t)p[3] << 24; }

/* A file inside a zip, by name, whole: stored or deflated. The central directory is believed only within the
 * archive; anything that points outside it, or a file over 16 MB, is no file. */
static uint8_t *zip_file(const uint8_t *z, size_t size, const char *name, size_t *got)
{
    const size_t want = strlen(name);
    size_t end = size >= 22 ? size - 22 : 0;
    while (end > 0 && size - end < 65557 && memcmp(z + end, "PK\5\6", 4)) --end;
    if (size < 22 || memcmp(z + end, "PK\5\6", 4)) return nullptr;
    size_t at = u32(z + end + 16), n = u16(z + end + 10);
    for (size_t i = 0; i < n && at + 46 <= size && !memcmp(z + at, "PK\1\2", 4); ++i) {
        size_t method = u16(z + at + 10), packed = u32(z + at + 20), whole = u32(z + at + 24), length = u16(z + at + 28);
        size_t skip = 46 + length + u16(z + at + 30) + u16(z + at + 32), local = u32(z + at + 42);
        if (at + 46 + length <= size && length == want && !memcmp(z + at + 46, name, want) && local + 30 <= size && whole <= 16 << 20) {
            size_t data = local + 30 + u16(z + local + 26) + u16(z + local + 28);
            if (data > size || packed > size - data) return nullptr;
            uint8_t *out = nullptr;
            int length_out = 0;
            if (method == 0 && (out = malloc(packed + 1))) memcpy(out, z + data, packed), length_out = (int)packed;
            else if (method == 8 && packed < INT_MAX && (out = (uint8_t *)stbi_zlib_decode_noheader_malloc((const char *)z + data, (int)packed, &length_out))) {
                uint8_t *ended = realloc(out, (size_t)length_out + 1); /* text is read as a string: it ends */
                if (ended) out = ended, out[length_out] = '\0';
                else free(out), out = nullptr;
            }
            if (out && method == 0) out[packed] = '\0';
            *got = (size_t)length_out;
            return out;
        }
        at += skip;
    }
    return nullptr;
}

/* An attribute's value inside one tag (from < to >), into out; false when the tag has none. */
static bool attribute(const char *tag, const char *end, const char *name, char *out, size_t size)
{
    size_t n = strlen(name);
    for (const char *p = tag; p + n + 2 < end; ++p)
        if ((p[-1] == ' ' || p[-1] == '\n' || p[-1] == '\t') && !strncmp(p, name, n) && p[n] == '=' && (p[n + 1] == '"' || p[n + 1] == '\'')) {
            const char *v = p + n + 2, *close = memchr(v, p[n + 1], (size_t)(end - v));
            if (!close || (size_t)(close - v) >= size) return false;
            memcpy(out, v, (size_t)(close - v)), out[close - v] = '\0';
            return true;
        }
    return false;
}

/* The next tag of this name, not one whose name only starts with it (<rootfile, not <rootfiles>). */
static const char *tag_named(const char *from, const char *name)
{
    size_t n = strlen(name);
    for (const char *t = from; (t = strstr(t, name)); t += n)
        if (t[n] == ' ' || t[n] == '\n' || t[n] == '\t' || t[n] == '\r' || t[n] == '/' || t[n] == '>') return t;
    return nullptr;
}

/* An EPUB's cover picture, as its package names it: the item marked cover-image (EPUB 3), else the one its
 * cover meta names (EPUB 2). Its path inside the zip goes to out. */
static bool epub_cover(const char *opf, const char *dir, char *out, size_t size)
{
    char id[200] = "", value[300], href[300] = "";
    for (const char *m = opf; (m = tag_named(m, "<meta")); ++m) {
        const char *end = strchr(m, '>');
        if (end && attribute(m + 1, end, "name", value, sizeof value) && !strcmp(value, "cover") && attribute(m + 1, end, "content", id, sizeof id)) break;
    }
    for (int pass = 0; pass < 2 && !*href; ++pass) /* the item marked cover-image first, wherever it is; then the meta's */
        for (const char *t = opf; !*href && (t = tag_named(t, "<item")); ++t) {
            const char *end = strchr(t, '>');
            if (!end) break;
            bool wanted = pass == 0 ? attribute(t + 1, end, "properties", value, sizeof value) && strstr(value, "cover-image")
                                    : *id && attribute(t + 1, end, "id", value, sizeof value) && !strcmp(value, id);
            if (wanted && !attribute(t + 1, end, "href", href, sizeof href)) *href = '\0';
        }
    if (!*href) return false;
    size_t n = (size_t)snprintf(out, size, "%s%s", dir, href);
    char *w = out;
    for (const char *r = out; *r; ++r) /* %20 and its kind, as the href escapes them */
        if (*r == '%' && isxdigit((unsigned char)r[1]) && isxdigit((unsigned char)r[2])) *w++ = (char)strtol((char[3]){ r[1], r[2], 0 }, nullptr, 16), r += 2;
        else *w++ = *r;
    *w = '\0';
    return n < size;
}

/* Each EPUB in the library without Home's cover gets one, read straight from the book: its package names the
 * picture, no reader is started. A book whose cover is not found is left to the reader's own pass. */
static int epub_visit(const char *path, const struct stat *st, int type, struct FTW *walk)
{
    const char *name = path + walk->base, *dot = strrchr(name, '.');
    if (type == FTW_D) return walk->level && (*name == '.' || (dot && !strcasecmp(dot, ".sdr")) || !strcmp(name, "dictionaries")) ? FTW_SKIP_SUBTREE : FTW_CONTINUE;
    if (type != FTW_F || *name == '.' || !dot || strcasecmp(dot, ".epub") || st->st_size < 22) return FTW_CONTINUE;
    char sidecar[4200], made[4240], opf_name[600] = "", cover[1000];
    snprintf(sidecar, sizeof sidecar, "%.*s.sdr", (int)(dot - path), path);
    snprintf(made, sizeof made, "%s/ereaderos-cover-fill.gray", sidecar);
    if (!access(made, F_OK)) return FTW_CONTINUE;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    uint8_t *z = fd >= 0 ? mmap(nullptr, (size_t)st->st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (fd >= 0) close(fd);
    if (z == MAP_FAILED) return FTW_CONTINUE;
    size_t got = 0, size = (size_t)st->st_size;
    char *container = (char *)zip_file(z, size, "META-INF/container.xml", &got), *opf = nullptr;
    const char *rootfile = container ? tag_named(container, "<rootfile") : nullptr, *end = rootfile ? strchr(rootfile, '>') : nullptr;
    if (end && attribute(rootfile + 1, end, "full-path", opf_name, sizeof opf_name)) opf = (char *)zip_file(z, size, opf_name, &got);
    char dir[600];
    snprintf(dir, sizeof dir, "%.*s", strrchr(opf_name, '/') ? (int)(strrchr(opf_name, '/') - opf_name + 1) : 0, opf_name);
    uint8_t *picture = opf && epub_cover(opf, dir, cover, sizeof cover) ? zip_file(z, size, cover, &got) : nullptr;
    if (picture) (void)mkdir(sidecar, 0755), (void)gray(picture, got, 240, 320, true, made);
    free(picture), free(opf), free(container);
    munmap(z, size);
    return FTW_CONTINUE;
}


/* The books a page shows, from one source or two: each source's page at most, Standard Ebooks' 24 and
 * Gutenberg's 32, a book offered by both kept once, in the edition of the source asked first. */
enum { SHOWN = EREADEROS_FOUND };
static struct { char list[SHOWN * 700], jpgs[SHOWN][400], keys[SHOWN][260]; size_t used, n; bool more; } shelf;

/* One book, a line of the list: its id, title, author, and the formats it comes in. */
static void add(const char *id, const char *title, const char *author, const char *jpg, unsigned formats)
{
    char t[256], a[256], key[260];
    if (shelf.n >= SHOWN || !*title) return;
    ereaderos_book_key(title, true, t), ereaderos_book_key(author, false, a);
    snprintf(key, sizeof key, "%.128s|%.128s", t, a);
    for (size_t i = 0; i < shelf.n; ++i) if (!strcmp(shelf.keys[i], key)) return;
    int n = snprintf(shelf.list + shelf.used, sizeof shelf.list - shelf.used, "%.200s\t%.200s\t%.200s\t%u\n", id, title, author, formats);
    if (n < 0 || (size_t)n >= sizeof shelf.list - shelf.used) { shelf.list[shelf.used] = '\0'; return; } /* a row whole, or none */
    memcpy(shelf.keys[shelf.n], key, sizeof key), snprintf(shelf.jpgs[shelf.n], sizeof shelf.jpgs[0], "%s", jpg);
    shelf.used += (size_t)n;
    ++shelf.n;
}

/* What a source's page says, as Discover keeps it: "+" or "-" (more pages or not), then a line a book:
 * id, title, author, formats, cover, tab-separated. */
static void line(char *out, size_t size, size_t *used, const char *id, const char *title, const char *author, unsigned formats, const char *jpg)
{
    char t[200], a[200];
    snprintf(t, sizeof t, "%s", title), snprintf(a, sizeof a, "%s", author);
    for (char *c = t; *c; ++c) if (*c == '\t' || *c == '\n') *c = ' ';
    for (char *c = a; *c; ++c) if (*c == '\t' || *c == '\n') *c = ' ';
    int n = snprintf(out + *used, size - *used, "%s\t%s\t%s\t%u\t%s\n", id, t, a, formats, jpg);
    if (n > 0 && (size_t)n < size - *used) *used += (size_t)n;
}

/* A page of Standard Ebooks' lists (a search, the popular or newest, a subject). */
static void standard(char *page, int number, char *out, size_t size)
{
    size_t taken = 0, used = 2;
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
        line(out, size, &used, id, title, author, ereaderos_formats_of(id), jpg), ++taken;
    }
    char next[32];
    snprintf(next, sizeof next, "page=%d&", number + 1);
    out[0] = strstr(page, next) ? '+' : '-', out[1] = '\n';
}

/* Four hex digits, read one by one so a text that ends sooner is never read past: how many there were. */
static int hex4(const char *p, unsigned *out)
{
    *out = 0;
    for (int i = 0; i < 4; ++i) {
        int d = p[i] >= '0' && p[i] <= '9' ? p[i] - '0' : (p[i] | 32) >= 'a' && (p[i] | 32) <= 'f' ? (p[i] | 32) - 'a' + 10 : -1;
        if (d < 0) return i;
        *out = *out << 4 | (unsigned)d;
    }
    return 4;
}

/* The JSON string after its opening quote, as UTF-8 on one line; past its closing quote, or nullptr. */
static const char *json_text(const char *p, char *out, size_t size)
{
    size_t n = 0;
    for (; *p && *p != '"'; ++p) {
        unsigned c = (unsigned char)*p;
        if (c == '\\' && !p[1]) break; /* cut off after its backslash: never past the text's end */
        if (c == '\\' && p[1] == 'u') {
            int got = hex4(p + 2, &c);
            if (got < 4) break; /* a cut escape ends the text where it stands */
            p += 5;
            unsigned low;
            if (c >= 0xd800 && c < 0xdc00 && p[1] == '\\' && p[2] == 'u' && hex4(p + 3, &low) == 4 && low >= 0xdc00 && low < 0xe000) /* a pair, for a character past the first plane */
                c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00), p += 6;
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
static void gutenberg(char *page, int, char *out, size_t size)
{
    size_t used = 2;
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
            | (memmem(p, span, "\"application/x-mobipocket-ebook\"", 32) ? 1u << EREADEROS_MOBI : 0)
            | (memmem(p, span, "\"application/pdf\"", 17) ? 1u << EREADEROS_PDF : 0);
        if (number > 0 && text && formats && !(c && (!next || c < next) && !strncmp(c + 12, "true", 4))) line(out, size, &used, id, title, author, formats, jpg);
        p = next ? next : p + 6;
        if (!next) break;
    }
    out[0] = strstr(page, "\"next\":\"http") ? '+' : '-', out[1] = '\n';
}

/* Gutenberg's whole catalogue, kept on the card as one line a book, "NUMBER\tTITLE\tAUTHOR", so a search of it
 * is local and takes milliseconds: Gutendex's own search can go a minute without answering. Made from the
 * catalogue the mirror publishes each week (pg_catalog.csv.gz, 5.6 MB), again when it is a month old. */
#ifndef CATALOG
#define CATALOG "/mnt/us/ereaderos/cache/gutenberg-catalog-2" /* -2: names with their dates dropped whole */
#endif
enum { CATALOG_AGE = 30 * 86400 };

/* One field of a CSV row, unquoted into out; returns where the next field starts, or nullptr at the row's end. */
static const char *csv_field(const char *p, const char *end, char *out, size_t size)
{
    size_t n = 0;
    bool quoted = p < end && *p == '"';
    for (p += quoted; p < end; ++p) {
        if (quoted && *p == '"') { if (p + 1 < end && p[1] == '"') ++p; else { quoted = false; continue; } }
        else if (!quoted && (*p == ',' || *p == '\n' || *p == '\r')) break;
        if (n + 1 < size) out[n++] = *p;
    }
    out[n] = '\0';
    if (p < end && *p == '\r') ++p;
    return p < end && *p == ',' ? p + 1 : nullptr;
}

/* The catalogue's author as the other sources name one: the first, its dates and role dropped, given name first
 * ("Shelley, Mary Wollstonecraft, 1797-1851 [Editor]; ..." reads Mary Wollstonecraft Shelley). */
static void catalog_author(char *a)
{
    a[strcspn(a, ";")] = '\0';
    char *role = strstr(a, " [");
    if (role) *role = '\0';
    for (char *comma; (comma = strrchr(a, ',')) && strpbrk(comma, "0123456789");) *comma = '\0'; /* its dates, BCE or not */
    char *comma = strstr(a, ", ");
    if (comma && !strchr(comma + 2, ',')) {
        char given[200];
        snprintf(given, sizeof given, "%s %.*s", comma + 2, (int)(comma - a), a);
        snprintf(a, 200, "%s", given);
    }
}

static bool split(const char *url, const char *part, int parts, bool say);
/* The catalogue on the card, fresh enough: made from the mirror's when it is missing or a month old, and only
 * when asked to (the first pass of a search shows what is kept and asks nothing). */
static bool catalog_ready(bool may_fetch)
{
    struct stat st;
    bool have = !stat(CATALOG, &st) && st.st_size > 0;
    if (have && time(nullptr) - st.st_mtime < CATALOG_AGE) return true;
    if (!may_fetch) return have;
    (void)unlink("/mnt/us/ereaderos/cache/gutenberg-catalog"); /* the first one, its names made the old way */
    /* The mirror sends each connection some 18 KB/s: eight at once, quietly, as a search waits on it once. */
    const char *url = "https://gutenberg.pglaf.org/cache/epub/feeds/pg_catalog.csv.gz";
    size_t got = 0;
    uint8_t *gz = nullptr;
    if (split(url, CATALOG ".gz", 8, false)) {
        int fd = open(CATALOG ".gz", O_RDONLY | O_CLOEXEC);
        struct stat z;
        if (fd >= 0 && !fstat(fd, &z) && z.st_size > 0 && (gz = malloc((size_t)z.st_size)) && read(fd, gz, (size_t)z.st_size) == z.st_size) got = (size_t)z.st_size;
        else free(gz), gz = nullptr;
        if (fd >= 0) close(fd);
        (void)unlink(CATALOG ".gz");
    }
    if (!gz) gz = (uint8_t *)fetch(url, 16 << 20, &got);
    size_t at = 10; /* the gzip wrapper: its header, then the deflated catalogue */
    if (gz && got > 18 && gz[0] == 0x1f && gz[1] == 0x8b) {
        if (gz[3] & 4) at += 2 + (size_t)(gz[10] | gz[11] << 8);
        for (int flag = 8; flag <= 16; flag <<= 1) if (gz[3] & flag) while (at < got && gz[at++]) {}
        if (gz[3] & 2) at += 2;
    }
    int length = 0;
    char *csv = gz && at < got && got - at < INT_MAX ? stbi_zlib_decode_noheader_malloc((const char *)gz + at, (int)(got - at), &length) : nullptr;
    free(gz);
    if (!csv) return have;
    size_t cap = (size_t)length / 2 + 64, used = 0;
    char *out = malloc(cap);
    const char *p = csv, *end = csv + length;
    for (p = memchr(p, '\n', (size_t)(end - p)); out && p && ++p < end;) { /* the header row first */
        char number[16], type[16], issued[16], title[400], language[64], author[200];
        const char *f = csv_field(p, end, number, sizeof number);
        f = f ? csv_field(f, end, type, sizeof type) : nullptr;
        f = f ? csv_field(f, end, issued, sizeof issued) : nullptr;
        f = f ? csv_field(f, end, title, sizeof title) : nullptr;
        f = f ? csv_field(f, end, language, sizeof language) : nullptr;
        if (f) (void)csv_field(f, end, author, sizeof author);
        else *author = '\0';
        if (f && !strcmp(type, "Text") && atoi(number) > 0) {
            title[strcspn(title, ";\r\n")] = '\0'; /* "Moby Dick; Or, The Whale" is Moby Dick */
            for (char *c = title; *c; ++c) if (*c == '\t') *c = ' ';
            catalog_author(author);
            int n = snprintf(out + used, cap - used, "%s\t%s\t%s\n", number, title, author);
            if (n > 0 && (size_t)n < cap - used) used += (size_t)n;
        }
        /* the next row: past this one's last field, quotes and all */
        bool quoted = false;
        while (p < end && (quoted || *p != '\n')) { if (*p == '"') quoted = !quoted; ++p; }
    }
    free(csv);
    if (out && used > 1000) out[used] = '\0', (void)mkdir("/mnt/us/ereaderos/cache", 0755), put(CATALOG, out);
    free(out);
    return used > 1000 || have;
}

/* A name as a reader types it on the keyboard: an accented Latin letter as its plain one (Émile is Emile,
 * Dvořák is Dvorak, Æsop is AEsop, ß is ss), every other byte as it is. The tables are Unicode's own
 * decompositions of U+00C0 to U+017F with their marks dropped. */
static size_t as_typed(const char *in, size_t n, char *out, size_t size)
{
    static const char c3[] = "AAAAAA\001CEEEEIIIIDNOOOOOxOUUUUY\002\003aaaaaa\004ceeeeiiiidnooooo/ouuuuy\005y", c4[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIi\006\007JjKkkLlLlLlL", c5[] = "lLlNnNnNnnNnOoOoOo\010\011RrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    static const char *const two[] = { "", "AE", "Th", "ss", "ae", "th", "IJ", "ij", "OE", "oe" };
    size_t k = 0;
    for (size_t i = 0; i < n && k + 3 < size; ++i) {
        unsigned char a = (unsigned char)in[i], b = i + 1 < n ? (unsigned char)in[i + 1] : 0;
        if ((a == 0xc3 || a == 0xc4 || a == 0xc5) && b >= 0x80 && b <= 0xbf) {
            char c = (a == 0xc3 ? c3 : a == 0xc4 ? c4 : c5)[b - 0x80];
            if ((unsigned char)c < 32) for (const char *t = two[(unsigned char)c]; *t; ++t) out[k++] = *t;
            else out[k++] = c;
            ++i;
        } else out[k++] = (char)a;
    }
    out[k] = '\0';
    return k;
}

/* Whether every word of the query begins a word of the text, letters in either case ("emma" is not in
 * "Dilemma"). */
static bool has_words(const char *text, size_t length, char words[][48], int count)
{
    for (int w = 0; w < count; ++w) {
        size_t n = strlen(words[w]);
        bool found = false;
        for (size_t i = 0; !found && i + n <= length; ++i) found = (!i || !isalnum((unsigned char)text[i - 1])) && !strncasecmp(text + i, words[w], n);
        if (!found) return false;
    }
    return true;
}

/* A page of Gutenberg's books for a query, from the catalogue on the card: a title that is the query first,
 * then every book with each word in its title or author, the oldest number first, which is the classic's
 * (Dickens: A Christmas Carol, 46; A Tale of Two Cities, 98). */
struct match { int rank, number; const char *line; };
static int by_rank(const void *a, const void *b)
{
    const struct match *x = a, *y = b;
    return x->rank != y->rank ? x->rank - y->rank : x->number - y->number;
}
static bool catalog_old(void)
{
    struct stat st;
    return stat(CATALOG, &st) || time(nullptr) - st.st_mtime >= CATALOG_AGE;
}
static bool catalog_search(const char *query, int number, char *out, size_t size, bool may_fetch)
{
    if (!catalog_ready(may_fetch)) return false;
    int fd = open(CATALOG, O_RDONLY | O_CLOEXEC);
    struct stat st;
    char *all = fd >= 0 && !fstat(fd, &st) && st.st_size > 0 ? mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (fd >= 0) close(fd);
    if (all == MAP_FAILED) return false;
    char words[8][48], typed[200];
    as_typed(query, strlen(query), typed, sizeof typed), query = typed;
    int count = 0;
    for (const char *q = query; *q && count < 8;) {
        q += strspn(q, " ");
        size_t n = strcspn(q, " ");
        if (n) snprintf(words[count++], 48, "%.*s", (int)(n < 47 ? n : 47), q);
        q += n;
    }
    size_t kept_n = 0, cap = 256;
    struct match *found = malloc(cap * sizeof *found);
    for (const char *l = all, *end = all + st.st_size; found && count && l < end;) {
        const char *nl = memchr(l, '\n', (size_t)(end - l)), *stop = nl ? nl : end;
        const char *t = memchr(l, '\t', (size_t)(stop - l)), *a = t ? memchr(t + 1, '\t', (size_t)(stop - t - 1)) : nullptr;
        char line[700], title[400];
        size_t length = a ? as_typed(t + 1, (size_t)(stop - t - 1), line, sizeof line) : 0, title_length = a ? as_typed(t + 1, (size_t)(a - t - 1), title, sizeof title) : 0;
        if (a && has_words(line, length, words, count)) {
            int rank = title_length == strlen(query) && !strncasecmp(title, query, title_length) ? 0 : 1;
            if (kept_n == cap) { struct match *more = realloc(found, (cap *= 2) * sizeof *found); if (!more) break; found = more; }
            found[kept_n++] = (struct match){ rank, atoi(l), l };
        }
        l = stop + 1;
    }
    if (found) qsort(found, kept_n, sizeof *found, by_rank);
    size_t used = 2, first = (size_t)(number - 1) * 32;
    for (size_t i = first; found && i < kept_n && i < first + 32; ++i) {
        const char *l = found[i].line, *stop = strchr(l, '\n');
        char row[700], id[24], jpg[160];
        snprintf(row, sizeof row, "%.*s", (int)((stop ? stop : l + strlen(l)) - l), l);
        char *title = strchr(row, '\t'), *author = title ? strchr(title + 1, '\t') : nullptr;
        if (!author) continue;
        *title++ = '\0', *author++ = '\0';
        snprintf(id, sizeof id, "pg:%d", found[i].number);
        snprintf(jpg, sizeof jpg, GUTENBERG "%d/pg%d.cover.medium.jpg", found[i].number, found[i].number);
        line(out, size, &used, id, title, author, 1u << EREADEROS_EPUB | 1u << EREADEROS_MOBI, jpg);
    }
    out[0] = found && kept_n > first + 32 ? '+' : '-', out[1] = '\n';
    free(found);
    munmap(all, (size_t)st.st_size);
    return true;
}

/* A source's page of books through the record. The first pass takes only what is kept, however old, so a
 * shelf seen before shows at once; the second takes it while fresh and asks the source only when it is
 * old, keeping the kept copy when the source fails. */
static bool missing, old, news;
static char unreached[64]; /* the source that did not answer, said under the books the others gave */
static bool take(const char *url, int number, void (*read)(char *, int, char *, size_t), int pass)
{
    char version[128];
    long long age = 0;
    size_t n = 0;
    /* A list is kept under its formats' numbering: one kept before EPUB, MOBI and PDF were numbered so is
     * never read as if it were (its AZW3 would read as MOBI, its text as nothing). */
    char key[640];
    snprintf(key, sizeof key, "formats 3 %s", url);
    static char local[SHOWN * 700];
    bool catalog = !strncmp(url, "catalog ", 8); /* Gutenberg's search, on the card: the first pass only if it is kept */
    char *copy = catalog ? nullptr : kept(key, &n, &age, version), *use = copy;
    static bool came_late; /* not on the card for the first pass: what the second finds is new */
    if (catalog) {
        if (!catalog_search(url + 8, number, local, sizeof local, pass == 1)) {
            if (pass == 0) { missing = came_late = true; return false; }
            snprintf(unreached, sizeof unreached, "Project Gutenberg");
            return false;
        }
        old |= pass == 0 && catalog_old(); /* a month old: the second pass makes it again */
        use = local, news |= pass == 1 && (came_late || local[2]); /* its books show even after another source's did */
    } else if (pass == 0) {
        if (!copy) { missing = true; return false; }
        old |= age >= FRESH_LIST;
    } else if (!copy || age >= FRESH_LIST) {
        /* A list that just failed is not waited on again for ten minutes: Gutendex's can hang 20 s. */
        char down[600], dv[128];
        long long since = 0;
        size_t dn;
        const char *host = strncmp(url, "https://", 8) ? url : url + 8;
        snprintf(down, sizeof down, "down %.*s%s", (int)strcspn(host, "/"), host, strstr(url, "search=") || strstr(url, "query=") ? " search" : ""); /* the host, and its searches apart from its lists */
        char *mark = kept(down, &dn, &since, dv);
        free(mark);
        size_t size;
        char *page = mark && since < 600 ? nullptr : fetch(url, 1 << 21, &size);
        if (!page && server_failed) keep(down, "", "", 0); /* never for no network: Wi-Fi back is tried at once */
        static char fresh[SHOWN * 700];
        if (page) {
            fresh[0] = '-', fresh[1] = '\n', fresh[2] = '\0';
            read(page, number, fresh, sizeof fresh);
            free(page);
            keep(key, "", fresh, strlen(fresh));
            news |= !copy || strcmp(copy, fresh);
            use = fresh;
        }
        if (!use) { snprintf(unreached, sizeof unreached, "%s", strstr(url, "gutendex") ? "Project Gutenberg" : "Standard Ebooks"); return false; }
    }
    shelf.more |= *use == '+';
    for (char *l = strchr(use, '\n'), *next; l && *++l; l = next) {
        next = l + strcspn(l, "\n");
        if (*next) *next = '\0'; else next = nullptr;
        char *f[5] = { l };
        for (int k = 1; k < 5 && f[k - 1]; ++k) if ((f[k] = strchr(f[k - 1], '\t'))) *f[k]++ = '\0';
        unsigned formats = f[4] ? (unsigned)atoi(f[3]) & ((1u << EREADEROS_FORMATS) - 1) : 0;
        if (formats) add(f[0], f[1], f[2], f[4], formats); /* a book in no format offered here is not offered */
        if (!next) break;
    }
    free(copy);
    return true;
}

static int publish(void);
/* A shelf from one or two source pages: what is kept shows at once; the sources are asked only for what
 * is old, and the shelf shows again only if they said something new. */
static int run(size_t count, const char *const urls[], void (*const readers[])(char *, int, char *, size_t), int number, const char *failure)
{
    bool shown = false;
    for (int pass = 0; pass < 2; ++pass) {
        memset(&shelf, 0, sizeof shelf), missing = old = news = false, *unreached = '\0';
        bool reached = false;
        for (size_t k = 0; k < count; ++k) {
            reached |= take(urls[k], number, readers[k], pass);
            /* A source that answered shows before a slower one: Gutendex's lists can take 20 s. */
            if (pass == 1 && k + 1 < count && reached && !shown) (void)publish(), shown = true, news = false;
        }
        if (pass == 0) {
            if (reached && !missing) { (void)publish(); shown = true; if (!old) return 0; }
            continue;
        }
        if (!reached) { if (shown) return 0; state("failed %s", failure); return 1; }
        if (shown && !news) return 0;
    }
    return publish();
}

/* The page for Home: the list, then the covers. The state says how many, and "more" when a source has more. */
static int publish(void)
{
    for (size_t i = 0; i < SHOWN; ++i) { /* a new shelf's covers only: none of the last one's stands in */
        char path[64];
        snprintf(path, sizeof path, HERE "%zu.gray", i);
        (void)unlink(path);
    }
    put(HERE "list", shelf.list);
    state("%zu found%s%s%s", shelf.n, shelf.more ? " more" : "", *unreached ? " - " : "", unreached); /* the books show at once; their covers follow */
    /* The covers over six connections at once, as a browser opens them: each waits on the server far
     * longer than on the wire, so six together take a sixth of the time. Home redraws when this ends. */
    enum { LANES = 6 };
    pid_t worker = getpid();
    for (int lane = 0; lane < LANES; ++lane)
        if (!fork()) {
            (void)prctl(PR_SET_PDEATHSIG, SIGTERM); /* a lane ends with its search */
            if (getppid() != worker) _exit(0); /* its search had already ended before the lane could ask */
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

/* Whether the owner keeps a source on, in Settings: Standard Ebooks on until turned off, Gutenberg off until
 * turned on. */
static bool on(const char *key)
{
    char value[8];
    return ereaderos_config_get(key, value, sizeof value) ? !strcmp(key, "discover_standard") : atoi(value);
}

/* A search asks the sources that are on, Standard Ebooks first: its editions lead, a book both have shows once. */
static int search(const char *words, int number)
{
    char query[200];
    bool standard_on = on("discover_standard"), gutenberg_on = on("discover_gutenberg");
    if (!standard_on && !gutenberg_on) { state("failed %s", "Every source is off"); return 1; }
    escaped(words, query, sizeof query);
    state("searching");
    char se[512], pg[512];
    snprintf(se, sizeof se, SITE "/ebooks?query=%s&per-page=%d&page=%d", query, RESULTS, number);
    snprintf(pg, sizeof pg, "catalog %s", words); /* searched on the card, its catalogue */
    const char *urls[2];
    void (*readers[2])(char *, int, char *, size_t);
    size_t n = 0;
    if (standard_on) urls[n] = se, readers[n++] = standard;
    if (gutenberg_on) urls[n] = pg, readers[n++] = gutenberg;
    return run(n, urls, readers, number, standard_on && gutenberg_on ? "Standard Ebooks and Project Gutenberg could not be reached"
               : standard_on ? "Standard Ebooks could not be reached" : "Project Gutenberg could not be reached");
}

/* The shelves: Gutenberg's most read, Standard Ebooks' popular or newest, or one of its subjects. */
static int browse(const char *what, int number)
{
    char url[512];
    state("searching");
    if (!on(!strcmp(what, "most-read") ? "discover_gutenberg" : "discover_standard")) { state("failed %s", "This source is off"); return 1; }
    if (!strcmp(what, "most-read")) {
        snprintf(url, sizeof url, GUTENDEX "?sort=popular&page=%d", number);
        return run(1, (const char *[]){ url }, (void (*[])(char *, int, char *, size_t)){ gutenberg }, number, "Project Gutenberg could not be reached");
    }
    if (!strcmp(what, "popular") || !strcmp(what, "newest"))
        snprintf(url, sizeof url, SITE "/ebooks?sort=%s&per-page=%d&page=%d", *what == 'p' ? "popularity" : "newest", RESULTS, number);
    else if (*what && strspn(what, "abcdefghijklmnopqrstuvwxyz-") == strlen(what))
        snprintf(url, sizeof url, SITE "/subjects/%s?per-page=%d&page=%d", what, RESULTS, number);
    else return 2;
    return run(1, (const char *[]){ url }, (void (*[])(char *, int, char *, size_t)){ standard }, number, "Standard Ebooks could not be reached");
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

/* A MOBI book begins as every Mobipocket file does, its name in the first 32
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
    return format == EREADEROS_MOBI ? whole_mobi(path) : format == EREADEROS_PDF ? whole_pdf(path) : whole_epub(path);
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

/* Only an EPUB surely names itself right in KOReader: a Kindle file can call itself by a page's name, a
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

/* A file in parts at once (a book in four, up to eight), each on its own connection and all of one version
 * (its strong ETag: the first part must carry it, the rest ask for it by If-Range and must come as parts);
 * say: its progress is the state Home shows. Gutenberg's mirror
 * sends each connection about 35 KB/s, so four take well under half the time (Moby Dick, 700 KB: 30.2 s to
 * 12.4 s). False leaves no part behind; the one-connection way then begins from nothing. */
static bool split(const char *url, const char *part, int parts, bool say)
{
    char aside[700]; /* built here and joined to the part only whole: a stopped split leaves nothing that could pass for a book */
    snprintf(aside, sizeof aside, "%s.split", part);
    enum { PARTS = 8 }; /* at most */
    parts = parts < 1 ? 1 : parts > PARTS ? PARTS : parts;
    struct ereaderos_http h;
    /* From its second byte: a part's answer names the size and the version (nginx's "past the end" names no
     * version); the connection closes before more than a buffer comes. */
    long long total = ereaderos_https_get(&h, url, 1, nullptr, AGENT) ? -1 : h.status == 206 ? h.total : -1;
    ereaderos_http_close(&h);
    char tag[128];
    snprintf(tag, sizeof tag, "%s", h.tag);
    if (total < 256 << 10 || *tag != '"') return false;
    int fd = open(aside, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    long long *done = fd >= 0 ? mmap(nullptr, sizeof *done * PARTS, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0) : MAP_FAILED;
    bool ok = done != MAP_FAILED && !ftruncate(fd, (off_t)total);
    pid_t kids[PARTS] = { 0 }, worker = getpid();
    for (int k = 0; ok && k < parts; ++k) {
        long long from = total * k / parts, end = total * (k + 1) / parts;
        if ((kids[k] = fork()) < 0) { ok = false; break; }
        if (kids[k]) continue;
        (void)prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != worker) _exit(1); /* the worker had already ended */
        struct ereaderos_http c;
        if (ereaderos_https_get(&c, url, from, from ? tag : nullptr, AGENT) || (from && c.status != 206) || strcmp(c.tag, tag)) _exit(1);
        char buffer[32768];
        for (long long at = from; at < end;) {
            ssize_t n = ereaderos_http_read(&c, buffer, (size_t)(end - at < (long long)sizeof buffer ? end - at : (long long)sizeof buffer));
            if (n <= 0 || pwrite(fd, buffer, (size_t)n, (off_t)at) != n) _exit(1);
            at += n, done[k] = at - from;
        }
        ereaderos_http_close(&c);
        _exit(0);
    }
    for (int left = ok ? parts : 0; left;) { /* the parts as they come, as one count */
        int how;
        pid_t kid = waitpid(-1, &how, WNOHANG);
        if (kid > 0) { --left, ok &= WIFEXITED(how) && !WEXITSTATUS(how); continue; }
        if (kid < 0) { ok = false; break; }
        long long got = 0;
        for (int k = 0; k < parts; ++k) got += done[k];
        if (say) state("%lld %lld", got, total);
        (void)usleep(250000);
    }
    for (int k = 0; !ok && k < parts; ++k) if (kids[k] > 0) (void)kill(kids[k], SIGTERM), (void)waitpid(kids[k], nullptr, 0);
    ok = ok && !fsync(fd);
    if (fd >= 0) close(fd);
    if (done != MAP_FAILED) munmap(done, sizeof *done * PARTS);
    ok = ok && !rename(aside, part);
    if (!ok) (void)unlink(aside);
    return ok;
}

static int get(const char *id, const char *title, const char *author, int format)
{
    char url[600], slug[300], name[300], path[620], part[640], tag_file[640], tag[128] = "";
    const char *ext = ereaderos_formats[format].ext;
    int gutenberg_id = !strncmp(id, "pg:", 3) ? atoi(id + 3) : 0;
    /* Gutenberg's mirror keeps what it makes under cache/epub/N/, and a PDF, which a volunteer made, where
     * the book itself lives: a folder for each digit but the last, then N (13309 is 1/3/3/0/13309). */
    static const char *const mirror[] = { "pg%d-images-3.epub", "pg%d-images.mobi", "%d-pdf.pdf" },
        *const own[] = { "ebooks/%d.epub3.images", "ebooks/%d.kindle.images", "files/%d/%d-pdf.pdf" };
    /* Where to ask, in order; each try that fails moves to the next. A PDF lives in the collection itself,
     * which the fast mirrors keep (xmission: a 606 KB PDF in 1.9 s against 28.6 s from pglaf); what
     * Gutenberg makes (EPUB, MOBI) only pglaf keeps. */
    char urls[3][600];
    int count = 1;
    if (gutenberg_id) {
        char digits[16], tree[64] = "";
        int n = snprintf(digits, sizeof digits, "%d", gutenberg_id), at = n == 1 ? snprintf(tree, sizeof tree, "0/") : 0;
        for (int d = 0; d + 1 < n; ++d) at += snprintf(tree + at, sizeof tree - (size_t)at, "%c/", digits[d]);
        count = 0;
        if (format == EREADEROS_PDF) snprintf(urls[count++], 600, "https://mirrors.xmission.com/gutenberg/%s%d/%d-pdf.pdf", tree, gutenberg_id, gutenberg_id);
        if (format == EREADEROS_PDF) snprintf(urls[count++], 600, "https://gutenberg.pglaf.org/%s%d/%d-pdf.pdf", tree, gutenberg_id, gutenberg_id);
        else {
            int k = snprintf(urls[count], 600, GUTENBERG "%d/", gutenberg_id);
            snprintf(urls[count++] + k, 600 - (size_t)k, mirror[format], gutenberg_id);
        }
        int k = snprintf(urls[count], 600, "https://www.gutenberg.org/");
        snprintf(urls[count++] + k, 600 - (size_t)k, own[format], gutenberg_id, gutenberg_id);
        snprintf(url, sizeof url, "%s", urls[0]);
    } else {
        if (format != EREADEROS_EPUB) { state("failed Standard Ebooks has no %s", ereaderos_formats[format].label); return 1; }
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
    char kept_line[800] = "";
    (void)ereaderos_read_file(tag_file, kept_line, sizeof kept_line);
    /* "ETAG\nADDRESS": the version holds only for the address that gave it. */
    char *from = strchr(kept_line, '\n');
    if (!from || strcmp(from + 1, url)) *kept_line = '\0';
    snprintf(tag, sizeof tag, "%.*s", (int)strcspn(kept_line, "\r\n"), kept_line); /* one line, never a header of its own */
    for (size_t n = strlen(tag); n && (tag[n - 1] == ' ' || tag[n - 1] == '\t'); --n) tag[n - 1] = '\0'; /* as answers are read */
    if (*tag != '"') *tag = '\0'; /* a strong ETag or none: a weak one or a date from before this version is no version */
    long long best = 0; /* the most bytes held this run: a turn without a retry only for real progress, 512 at most */
    /* Self healing: a cut answer resumes from the bytes kept, for the same version only; five tries, waiting
     * longer each time. */
    bool rest = false; /* a pause only after a try that failed, never before a part that follows a good one */
    /* Gutenberg's mirror, for a book not begun: four parts at once. */
    struct stat begun;
    bool parts = gutenberg_id && !strncmp(url, GUTENBERG, strlen(GUTENBERG)) && stat(part, &begun) && ((void)unlink(tag_file), split(url, part, 4, true));
    const char *why = "it did not come";
    bool move = false; /* on to the next place: only after a sure miss or a try that brought nothing */
    for (int attempt = 0, turns = 0, at = 0; attempt < 5; ++attempt) {
        if (parts) goto arrived;
        if (rest) sleep(1u << attempt);
        if (count > 1 && move) { /* a new place is a new version: what was kept from the last is no part of it */
            at = (at + 1) % count, snprintf(url, sizeof url, "%s", urls[at]);
            (void)unlink(part), (void)unlink(tag_file), *tag = '\0';
        }
        move = false, rest = true;
        struct stat st;
        /* Kept bytes resume only under a strong validator; without one they are no book of a known version. */
        long long have = *tag && !stat(part, &st) ? (long long)st.st_size : 0;
        struct ereaderos_http h;
        if (have > best) best = have; /* progress counts from what was already held */
        if (ereaderos_https_get(&h, url, have, have ? tag : nullptr, AGENT)) { /* a version only for bytes held */
            /* Past its end (416) proves neither that the bytes are whole nor which version: start over. A part that
             * cannot resume starts over too, so the server may send it whole. */
            if (have || h.status == 416) (void)unlink(part), (void)unlink(tag_file), *tag = '\0';
            move = h.status != 416; /* nothing came from this place */
            if (h.status == 404 || h.status == 410) rest = false; /* not kept there: the next place at once */
            why = h.error;
            /* the page keeps saying Downloading until the last try: failed is said once, at the end */
            continue;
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
                char line[800];
                snprintf(line, sizeof line, "%s\n%s", tag, url); /* the version, and the address it belongs to */
                if (*tag) (void)ereaderos_write_file(tag_file, line); else (void)unlink(tag_file);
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
            if (broken || (total >= 0 && got != total)) { why = "the connection was cut"; continue; } /* the next try resumes here */
        }
    arrived:
        parts = false;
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
        char kept[1200]; /* Discover's own record: which book of which shelf became which file, for "In library" */
        int line = snprintf(kept, sizeof kept, "%s\t%s\n", id, path), fd = open(GOT, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd >= 0) (void)!write(fd, kept, (size_t)line), close(fd); /* one write: a line whole or not at all */
        state("done %s", path);
        return 0;
    }
    state("failed %s", why); /* every try used: Home says so and offers another */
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
    put(HERE "about", text);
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
static int standard_about(const char *id)
{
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

/* A dictionary: fetched over HTTPS (in four parts where the server keeps versions), checked as gzip, unpacked
 * beside nothing else, and only then put where KOReader looks, in place of the one before. */
static int dictionary(const char *id)
{
    size_t i = 0;
    while (i < EREADEROS_DICTIONARIES && strcmp(ereaderos_dictionaries[i].id, id)) ++i;
    if (i == EREADEROS_DICTIONARIES) return 2;
    char part[200], fresh[200], dir[200];
    snprintf(part, sizeof part, EREADEROS_DICTS ".%s.tar.gz.part", id);
    snprintf(fresh, sizeof fresh, EREADEROS_DICTS ".%s.new", id);
    snprintf(dir, sizeof dir, EREADEROS_DICTS "%s", id);
    (void)mkdir("/mnt/us/koreader/data", 0755), (void)mkdir(EREADEROS_DICTS, 0755);
    state("0 0");
    const char *url = ereaderos_dictionaries[i].url;
    bool ok = split(url, part, 4, true);
    for (int attempt = 0; !ok && attempt < 3; ++attempt) { /* one connection, from the start each time */
        if (attempt) sleep(2u << attempt);
        struct ereaderos_http h;
        if (ereaderos_https_get(&h, url, 0, nullptr, AGENT)) { state("failed %s", h.error); continue; }
        int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        long long got = 0, total = h.total;
        char buffer[65536];
        ssize_t n;
        bool broken = fd < 0;
        while (!broken && (n = ereaderos_http_read(&h, buffer, sizeof buffer)) > 0) broken = write(fd, buffer, (size_t)n) != n, got += n, state("%lld %lld", got, total);
        ereaderos_http_close(&h);
        ok = !broken && !fsync(fd) && (total < 0 || got == total);
        if (fd >= 0) close(fd);
    }
    unsigned char magic[2] = { 0 };
    int fd = ok ? open(part, O_RDONLY | O_CLOEXEC) : -1;
    ok = fd >= 0 && read(fd, magic, 2) == 2 && magic[0] == 0x1f && magic[1] == 0x8b;
    if (fd >= 0) close(fd);
    if (ok) { /* every name stays inside: none absolute, none climbing out with .. */
        char command[600], name[1024];
        snprintf(command, sizeof command, "set -o pipefail; zcat '%s' | tar -t -f -", part);
        FILE *names = popen(command, "r");
        for (ok = names != nullptr; ok && fgets(name, sizeof name, names);)
            ok = *name != '/' && strncmp(name, "../", 3) && !strstr(name, "/../") && strcmp(name, "..\n");
        ok = names && pclose(names) == 0 && ok;
    }
    if (ok) { /* unpacked aside, so a cut one never stands in for the one there; BusyBox's tar reads no gzip itself */
        char command[700];
        snprintf(command, sizeof command, "set -o pipefail; rm -rf '%s' && mkdir '%s' && zcat '%s' | tar -x -f - -C '%s' && rm -rf '%s' && mv '%s' '%s'",
                 fresh, fresh, part, fresh, dir, fresh, dir);
        state("unpacking");
        ok = system(command) == 0;
    }
    (void)unlink(part);
    if (!ok) { snprintf(part, sizeof part, "rm -rf '%s'", fresh), (void)!system(part); state("failed %s", "the dictionary did not come whole"); return 1; }
    sync();
    state("dict done %s", id);
    return 0;
}

/* A book's page through the record: kept for a week, and kept however old when its source fails. */
static int about(const char *id)
{
    char key[300], version[128];
    long long age = 0;
    size_t n = 0;
    snprintf(key, sizeof key, "about %s", id);
    char *copy = kept(key, &n, &age, version);
    int r = copy && age < FRESH_PAGE ? 0 : !strncmp(id, "pg:", 3) ? gutenberg_about(id) : standard_about(id);
    if (copy && (age < FRESH_PAGE || r)) put(HERE "about", copy), state("about %s", id), r = 0;
    else if (!r) {
        static char text[1 << 14];
        ssize_t got = ereaderos_read_file(HERE "about", text, sizeof text);
        if (got > 0) keep(key, "", text, (size_t)got);
    }
    free(copy);
    return r;
}

int ereaderos_discover(int argc, char **argv)
{
    (void)mkdir("/run/ereaderos", 0755), (void)mkdir(HERE, 0755); /* /run is memory: nothing kept across a start */
    int number = argc == 4 ? atoi(argv[3]) : 1;
    if (number < 1 || number > 999) number = 1;
    int r = -1;
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "search")) r = search(argv[2], number);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "browse")) r = browse(argv[2], number);
    /* A book is Standard Ebooks' /ebooks/... or Gutenberg's pg:NUMBER, nothing else. */
    bool book = argc >= 3 && (!strncmp(argv[2], "/ebooks/", 8) || (!strncmp(argv[2], "pg:", 3) && argv[2][3] && strspn(argv[2] + 3, "0123456789") == strlen(argv[2] + 3)));
    if (argc == 3 && !strcmp(argv[1], "about") && book) r = about(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "dictionary")) return dictionary(argv[2]);
    if (r >= 0) { kept_trim(); return r; }
    int format = EREADEROS_EPUB;
    if (argc == 6) while (format < EREADEROS_FORMATS && strcmp(argv[5], ereaderos_formats[format].code)) ++format;
    if ((argc == 5 || argc == 6) && format < EREADEROS_FORMATS && !strcmp(argv[1], "get") && book) return get(argv[2], argv[3], argv[4], format);
    fputs("usage: ereaderos-discover search WORDS [PAGE] | browse most-read|popular|newest|SUBJECT [PAGE] | about ID | get ID TITLE AUTHOR [epub|mobi|pdf] | dictionary ID\n", stderr);
    return 2;
}
