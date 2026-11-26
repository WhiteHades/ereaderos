/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The CRC32 of a whole book, remembered so a book opened before is not read whole again.

   crengine finds a book's saved layout by the CRC32 of the whole file, which reads all of
   it: 5 s for a 247 MB manga. The memo keeps that CRC in crc32.memo in crengine's cache
   folder, one line per file, newest first:

       crc dev id mtime_sec mtime_nsec ctime_sec ctime_nsec size sample boot path

   A line is used only while every field matches the open file:
   - id is the file's creation time in nanoseconds where the file system keeps one, else
     its inode: FAT, the Kindle's book storage, makes inode numbers up on each load.
   - ctime changes on every write through this kernel, and nothing can set it back.
   - sample is the CRC32 of the first and last 64 KiB and 14 blocks of 4 KiB between.
   - boot is this boot's: a line is trusted only in the boot that read its whole file,
     because outside it (another system on the same storage, a computer over USB) a book
     can be rewritten in place with its size and times kept. Home verifies the lines of a
     new boot in the background (crc_memo_verify), so the next switch is fast again.
     Within a boot, FAT keeps no change time a write cannot fake, so ereaderosd watches
     the folders of the files the memo names and drops a file's line the moment it is
     written, replaced or removed (crc_memo_forget).
   The memo holds at most CRC_MEMO_LINES lines in CRC_MEMO_BYTES bytes, is changed only
   under its lock and replaced whole by a rename, so a torn write leaves the old memo or a
   new one. Lines that do not parse are dropped. Plain C, for crengine, the runtime and a
   host test alike. */
#ifndef EREADEROS_CRCMEMO_H
#define EREADEROS_CRCMEMO_H

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef SYS_statx /* older C libraries name it not */
#if defined(__arm__)
#define SYS_statx 397
#elif defined(__aarch64__)
#define SYS_statx 291
#elif defined(__x86_64__)
#define SYS_statx 332
#endif
#endif

#define CRC_MEMO_NAME "crc32.memo"
#define CRC_MEMO_LINES 64
#define CRC_MEMO_BYTES 65536
#define CRC_MEMO_PATH 1024

struct crc_memo {
    uint32_t crc, sample, boot;
    unsigned long long dev, id, size;
    long long sec, csec;
    long nsec, cnsec;
    char path[CRC_MEMO_PATH];
};

/* The CRC32 zlib computes (and crengine with it): crc_memo_crc32(0, ...) starts one. */
static inline uint32_t crc_memo_crc32(uint32_t crc, const void * data, size_t n)
{
    static uint32_t table[256];
    const unsigned char * p = (const unsigned char *)data;
    if (!table[1])
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    crc = ~crc;
    while (n--)
        crc = table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

/* This boot, as the first 32 bits of the kernel's boot id; 0 when it cannot be read. */
static inline uint32_t crc_memo_boot(void)
{
    static uint32_t boot;
    char text[40] = "";
    FILE * f;
    if (boot)
        return boot;
    if ((f = fopen("/proc/sys/kernel/random/boot_id", "re"))) {
        if (!fgets(text, sizeof text, f))
            *text = '\0';
        fclose(f);
    }
    return boot = (uint32_t)strtoul(text, NULL, 16);
}

/* The creation time of the file open as fd in nanoseconds; 0 when it is not kept. */
static inline unsigned long long crc_memo_born(int fd)
{
#ifdef SYS_statx
    struct { uint32_t mask, blksize; uint64_t attributes; uint32_t nlink, uid, gid; uint16_t mode, pad;
        uint64_t ino, size, blocks, attributes_mask;
        struct { int64_t sec; uint32_t nsec; int32_t reserved; } atime, btime, ctime, mtime;
        uint64_t spare[16]; } sx; /* the kernel's struct statx, 256 bytes */
    if (!syscall(SYS_statx, fd, "", 0x1000 /* AT_EMPTY_PATH */, 0x800 /* STATX_BTIME */, &sx) && (sx.mask & 0x800))
        return (unsigned long long)sx.btime.sec * 1000000000ull + sx.btime.nsec;
#endif
    (void)fd;
    return 0;
}

/* The CRC32 of the sampled bytes of the file open as fd, of the given size; 1 with it in *sample. */
static inline int crc_memo_sample(int fd, unsigned long long size, uint32_t * sample)
{
    unsigned char block[65536];
    uint32_t crc = 0;
    for (int i = 0; i < 16; ++i) {
        unsigned long long at = i == 0 ? 0 : i == 15 ? (size > sizeof block ? size - sizeof block : 0) : size / 15 * (unsigned long long)i;
        ssize_t got = pread(fd, block, i == 0 || i == 15 ? sizeof block : 4096, (off_t)at);
        if (got < 0)
            return 0;
        crc = crc_memo_crc32(crc, block, (size_t)got);
    }
    *sample = crc;
    return 1;
}

/* The identity of the file open as fd at path, in this boot; 0 when it cannot be had. */
static inline int crc_memo_identity(int fd, const char * path, struct crc_memo * m)
{
    struct stat st;
    size_t n = strlen(path);
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || n == 0 || n >= CRC_MEMO_PATH || strchr(path, '\n'))
        return 0;
    m->crc = 0;
    m->boot = crc_memo_boot();
    m->dev = (unsigned long long)st.st_dev;
    m->id = crc_memo_born(fd);
    if (!m->id)
        m->id = (unsigned long long)st.st_ino;
    m->size = (unsigned long long)st.st_size;
    m->sec = (long long)st.st_mtim.tv_sec, m->nsec = (long)st.st_mtim.tv_nsec;
    m->csec = (long long)st.st_ctim.tv_sec, m->cnsec = (long)st.st_ctim.tv_nsec;
    memcpy(m->path, path, n + 1);
    return m->boot && crc_memo_sample(fd, m->size, &m->sample);
}

/* The CRC32 of the whole file open as fd; 1 with it in *crc. */
static inline int crc_memo_whole(int fd, uint32_t * crc)
{
    unsigned char block[65536];
    uint32_t c = 0;
    off_t at = 0;
    for (ssize_t got; (got = pread(fd, block, sizeof block, at)) != 0; at += got) {
        if (got < 0)
            return 0;
        c = crc_memo_crc32(c, block, (size_t)got);
    }
    *crc = c;
    return 1;
}

static inline void crc_memo_name(char * out, size_t size, const char * dir, const char * what)
{
    snprintf(out, size, "%s/" CRC_MEMO_NAME "%s", dir, what);
}

/* The memo's lines, read whole into buf (CRC_MEMO_BYTES + 1 bytes); their length. */
static inline size_t crc_memo_read(const char * dir, char * buf)
{
    char name[CRC_MEMO_PATH + 32];
    size_t got = 0;
    ssize_t r = 0;
    int fd;
    buf[0] = 0;
    crc_memo_name(name, sizeof name, dir, "");
    fd = open(name, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    while (got < CRC_MEMO_BYTES && (r = read(fd, buf + got, CRC_MEMO_BYTES - got)) > 0)
        got += (size_t)r;
    close(fd);
    buf[got] = 0;
    return r < 0 ? 0 : got;
}

/* The next whole line from *at into m; 0 at the end. A line that does not parse is skipped. */
static inline int crc_memo_next(char ** at, struct crc_memo * m, char ** line, size_t * length)
{
    while (**at) {
        char * start = *at, * end = strchr(start, '\n');
        int used = -1;
        size_t n;
        if (!end)
            return 0; /* a torn last line */
        *at = end + 1;
        if (sscanf(start, "%8x %llu %llu %lld %ld %lld %ld %llu %8x %8x %n", &m->crc, &m->dev, &m->id, &m->sec, &m->nsec,
                   &m->csec, &m->cnsec, &m->size, &m->sample, &m->boot, &used) < 10
                || used < 0 || start + used >= end || (n = (size_t)(end - start - used)) >= CRC_MEMO_PATH)
            continue;
        memcpy(m->path, start + used, n);
        m->path[n] = 0;
        *line = start;
        *length = (size_t)(end - start + 1);
        return 1;
    }
    return 0;
}

/* The same file, as far as anything but its bytes can tell: all but crc and boot. */
static inline int crc_memo_same(const struct crc_memo * a, const struct crc_memo * b)
{
    return a->dev == b->dev && a->id == b->id && a->size == b->size && a->sample == b->sample && a->sec == b->sec
        && a->nsec == b->nsec && a->csec == b->csec && a->cnsec == b->cnsec && !strcmp(a->path, b->path);
}

static inline int crc_memo_line(char * out, size_t size, const struct crc_memo * m)
{
    return snprintf(out, size, "%08x %llu %llu %lld %ld %lld %ld %llu %08x %08x %s\n", (unsigned)m->crc, m->dev, m->id, m->sec,
                    m->nsec, m->csec, m->cnsec, m->size, (unsigned)m->sample, (unsigned)m->boot, m->path);
}

/* Fills m->crc from a line read whole in this boot that matches m; 1 then. */
static inline int crc_memo_find(const char * dir, struct crc_memo * m)
{
    char * buf = (char *)malloc(CRC_MEMO_BYTES + 1), * at = buf, * line;
    struct crc_memo seen;
    size_t length;
    int found = 0;
    if (!buf)
        return 0;
    crc_memo_read(dir, buf);
    while (!found && crc_memo_next(&at, &seen, &line, &length))
        if (seen.boot == m->boot && crc_memo_same(&seen, m))
            m->crc = seen.crc, found = 1;
    free(buf);
    return found;
}

/* The memo rewritten under its lock: put (if any) first, then every line `keep` keeps, as it says
   to (it may stamp a line with this boot), up to the bounds. */
static inline void crc_memo_rewrite(const char * dir, const struct crc_memo * put,
                                    int (*keep)(struct crc_memo * line, void * with), void * with)
{
    char * old = (char *)malloc(CRC_MEMO_BYTES + 1), * out = (char *)malloc(CRC_MEMO_BYTES), * at = old, * line;
    char name[CRC_MEMO_PATH + 32], temp[CRC_MEMO_PATH + 32], lock[CRC_MEMO_PATH + 32];
    struct crc_memo seen;
    size_t length, used = 0;
    int lines = 0, fd, n, held = -1;
    if (!old || !out)
        goto done;
    crc_memo_name(lock, sizeof lock, dir, ".lock");
    if ((held = open(lock, O_RDWR | O_CREAT | O_CLOEXEC, 0644)) < 0 || flock(held, LOCK_EX))
        goto done;
    if (put) {
        n = crc_memo_line(out, CRC_MEMO_BYTES, put);
        if (n <= 0 || n >= CRC_MEMO_BYTES)
            goto done;
        used = (size_t)n, lines = 1;
    }
    crc_memo_read(dir, old);
    while (lines < CRC_MEMO_LINES && crc_memo_next(&at, &seen, &line, &length)) {
        if ((put && !strcmp(seen.path, put->path)) || !keep(&seen, with))
            continue;
        n = crc_memo_line(out + used, CRC_MEMO_BYTES - used, &seen);
        if (n <= 0 || used + (size_t)n >= CRC_MEMO_BYTES)
            break;
        used += (size_t)n, ++lines;
    }
    crc_memo_name(name, sizeof name, dir, "");
    crc_memo_name(temp, sizeof temp, dir, ".tmp");
    fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        goto done;
    if (write(fd, out, used) == (ssize_t)used && !fsync(fd)) {
        close(fd);
        if (rename(temp, name))
            unlink(temp);
    } else {
        close(fd);
        unlink(temp);
    }
done:
    if (held >= 0)
        close(held);
    free(old);
    free(out);
}

static inline int crc_memo_keep_all(struct crc_memo * line, void * with) { (void)line, (void)with; return 1; }

/* Puts m first in the memo in dir, keeping the newest other lines that fit. */
static inline void crc_memo_store(const char * dir, const struct crc_memo * m)
{
    crc_memo_rewrite(dir, m, crc_memo_keep_all, NULL);
}

static inline int crc_memo_other_path(struct crc_memo * line, void * path) { return strcmp(line->path, (const char *)path) != 0; }

/* Drops the line for path, if any: its file was written, replaced or removed in this boot. */
static inline void crc_memo_forget(const char * dir, const char * path)
{
    char * buf = (char *)malloc(CRC_MEMO_BYTES + 1), * at = buf, * line;
    struct crc_memo seen;
    size_t length;
    int held = 0;
    if (!buf)
        return;
    crc_memo_read(dir, buf);
    while (!held && crc_memo_next(&at, &seen, &line, &length))
        held = !strcmp(seen.path, path);
    free(buf);
    if (held)
        crc_memo_rewrite(dir, NULL, crc_memo_other_path, (void *)path);
}

/* What a verification found: each line of an earlier boot read whole again now, with its verdict. */
struct crc_memo_checked { struct crc_memo line; int good; };
struct crc_memo_verdicts { struct crc_memo_checked * of; int n; };

static inline int crc_memo_judge(struct crc_memo * line, void * with)
{
    struct crc_memo_verdicts * v = (struct crc_memo_verdicts *)with;
    for (int i = 0; i < v->n; ++i)
        if (v->of[i].line.boot == line->boot && v->of[i].line.crc == line->crc && crc_memo_same(&v->of[i].line, line)) {
            if (!v->of[i].good)
                return 0; /* its bytes changed: read whole at its next opening */
            line->boot = crc_memo_boot();
            return 1;
        }
    return 1; /* new since the verification began, or this boot's own already */
}

/* Reads whole again every file a line of an earlier boot names, newest first; a file whose CRC still
   matches is stamped with this boot, any other line is dropped. Slow and meant for an idle,
   low-priority process. */
static inline void crc_memo_verify(const char * dir)
{
    char * buf = (char *)malloc(CRC_MEMO_BYTES + 1), * at = buf, * line;
    struct crc_memo_checked * of = (struct crc_memo_checked *)calloc(CRC_MEMO_LINES, sizeof *of);
    struct crc_memo_verdicts v = { of, 0 };
    struct crc_memo seen, now;
    size_t length;
    uint32_t boot = crc_memo_boot(), crc;
    if (!buf || !of || !boot)
        goto done;
    crc_memo_read(dir, buf);
    while (v.n < CRC_MEMO_LINES && crc_memo_next(&at, &seen, &line, &length)) {
        int fd;
        if (seen.boot == boot)
            continue;
        of[v.n].line = seen, of[v.n].good = 0;
        if ((fd = open(seen.path, O_RDONLY | O_CLOEXEC)) >= 0) {
            of[v.n].good = crc_memo_identity(fd, seen.path, &now) && crc_memo_same(&now, &seen) && crc_memo_whole(fd, &crc) && crc == seen.crc;
            close(fd);
        }
        ++v.n;
    }
    if (v.n)
        crc_memo_rewrite(dir, NULL, crc_memo_judge, &v);
done:
    free(buf);
    free(of);
}

#endif /* EREADEROS_CRCMEMO_H */
