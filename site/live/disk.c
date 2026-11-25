/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Kindle's disk, in memory: what the C library asks of the system, answered
 * here, so the page needs no glue. Paths are kept whole and looked up in order;
 * a few dozen files make that the fastest way too. */
#include "disk.h"

#include <stdlib.h>
#include <string.h>
#include <wasi/api.h>

enum { FILES = 256, OPEN = 32, ROOT = 3 };
static struct file { char *path; uint8_t *data; size_t size, room; uint64_t time; bool dir; } files[FILES];
static struct { struct file *file; size_t at; bool append; } fds[OPEN];
#ifdef CHECK
double live_now(void); /* the checker keeps its own time */
#else
extern double live_now(void) __attribute__((import_module("live"), import_name("now")));
#endif

static uint64_t now(void) { return (uint64_t)(live_now() * 1e6); }

static struct file *find(const char *path, size_t n)
{
    while (n && path[n - 1] == '/') --n;
    for (struct file *f = files; f < files + FILES; ++f)
        if (f->path && strlen(f->path) == n && !memcmp(f->path, path, n)) return f;
    return nullptr;
}

static struct file *make(const char *path, size_t n, bool dir)
{
    for (struct file *f = files; f < files + FILES; ++f) if (!f->path) {
        *f = (struct file){ .path = strndup(path, n), .time = now(), .dir = dir };
        return f;
    }
    return nullptr;
}

static bool parent(const char *path, size_t n)
{
    while (n && path[n - 1] != '/') --n;
    struct file *f = n ? find(path, n - 1) : nullptr;
    return !n || (f && f->dir);
}

static bool grow(struct file *f, size_t size)
{
    if (size > f->room) {
        uint8_t *more = realloc(f->data, size + size / 2 + 64);
        if (!more) return false;
        memset(more + (f->data ? f->size : 0), 0, size + size / 2 + 64 - (f->data ? f->size : 0));
        f->data = more, f->room = size + size / 2 + 64;
    }
    return true;
}

void disk_put(const char *path, const void *data, size_t size, uint64_t seconds)
{
    if (*path == '/') ++path;
    for (const char *p = path; (p = strchr(p, '/')); ++p) if (!find(path, (size_t)(p - path))) make(path, (size_t)(p - path), true);
    struct file *f = find(path, strlen(path));
    if (!f && !(f = make(path, strlen(path), false))) return;
    if (data && grow(f, size)) memcpy(f->data, data, size);
    f->size = size;
    if (seconds) f->time = seconds * 1000000000;
}

/* ---- what the C library calls ---- */

#define ask(name) __imported_wasi_snapshot_preview1_##name
typedef int32_t W;
static struct file *opened(W fd) { return fd > ROOT && fd < OPEN ? fds[fd].file : nullptr; }

static struct file *under(W fd, W at, W n, char path[512])
{
    const struct file *dir = opened(fd);
    size_t k = dir ? strlen(dir->path) : 0;
    if (k + (size_t)n + 2 > 512) return nullptr;
    if (k) memcpy(path, dir->path, k), path[k++] = '/';
    memcpy(path + k, (const char *)at, (size_t)n);
    k += (size_t)n;
    while (k && (path[k - 1] == '/' || path[k - 1] == '.') && (path[k - 1] == '/' || k == 1 || path[k - 2] == '/')) --k;
    path[k] = '\0';
    return k ? find(path, k) : nullptr;
}

static W stat_of(const struct file *f, W out)
{
    __wasi_filestat_t s = { .dev = 1, .ino = f ? (uint64_t)(f - files + 2) : 1, .nlink = 1,
        .filetype = !f || f->dir ? __WASI_FILETYPE_DIRECTORY : __WASI_FILETYPE_REGULAR_FILE,
        .size = f ? f->size : 0, .atim = f ? f->time : 0, .mtim = f ? f->time : 0, .ctim = f ? f->time : 0 };
    memcpy((void *)out, &s, sizeof s);
    return 0;
}

W ask(fd_prestat_get)(W fd, W out)
{
    if (fd != ROOT) return __WASI_ERRNO_BADF;
    *(__wasi_prestat_t *)out = (__wasi_prestat_t){ .tag = __WASI_PREOPENTYPE_DIR, .u.dir.pr_name_len = 1 };
    return 0;
}
W ask(fd_prestat_dir_name)(W, W out, W) { *(char *)out = '/'; return 0; }

W ask(path_open)(W dir, W, W at, W n, W how, int64_t, int64_t, W flags, W out)
{
    char path[512];
    struct file *f = under(dir, at, n, path);
    if (f && how & __WASI_OFLAGS_EXCL) return __WASI_ERRNO_EXIST;
    if (!f && *path && !(how & __WASI_OFLAGS_CREAT)) return __WASI_ERRNO_NOENT;
    if (!f && *path && (!parent(path, strlen(path)) || !(f = make(path, strlen(path), false)))) return __WASI_ERRNO_NOENT;
    if (f && !f->dir && how & __WASI_OFLAGS_DIRECTORY) return __WASI_ERRNO_NOTDIR;
    if (f && how & __WASI_OFLAGS_TRUNC) f->size = 0, f->time = now();
    static struct file root = { .path = "", .dir = true };
    for (W fd = ROOT + 1; fd < OPEN; ++fd) if (!fds[fd].file) {
        fds[fd] = (typeof(fds[0])){ f ? f : &root, 0, flags & __WASI_FDFLAGS_APPEND };
        *(W *)out = fd;
        return 0;
    }
    return __WASI_ERRNO_MFILE;
}
W ask(fd_close)(W fd) { if (!opened(fd)) return __WASI_ERRNO_BADF; fds[fd].file = nullptr; return 0; }

static W move(W fd, W list, W n, size_t *at, bool out, W done)
{
    struct file *f = opened(fd);
    if (!f) return fd > ROOT ? __WASI_ERRNO_BADF : 0; /* what is printed goes nowhere */
    size_t total = 0;
    for (const __wasi_ciovec_t *v = (const __wasi_ciovec_t *)list; n--; ++v) {
        size_t k = v->buf_len;
        if (!out && k > (*at < f->size ? f->size - *at : 0)) k = *at < f->size ? f->size - *at : 0;
        if (out && !grow(f, *at + k)) return __WASI_ERRNO_NOSPC;
        if (out) memcpy(f->data + *at, v->buf, k);
        else if (f->data) memcpy((void *)v->buf, f->data + *at, k);
        else memset((void *)v->buf, 0, k); /* a book's size without its pages */
        *at += k, total += k;
        if (out && *at > f->size) f->size = *at;
    }
    if (out) f->time = now();
    *(W *)done = (W)total;
    return 0;
}
W ask(fd_read)(W fd, W list, W n, W done) { return opened(fd) ? move(fd, list, n, &fds[fd].at, false, done) : __WASI_ERRNO_BADF; }
W ask(fd_pread)(W fd, W list, W n, int64_t at, W done) { size_t from = (size_t)at; return move(fd, list, n, &from, false, done); }
W ask(fd_write)(W fd, W list, W n, W done)
{
    if (!opened(fd)) { W total = 0; for (const __wasi_ciovec_t *v = (const __wasi_ciovec_t *)list; n--; ++v) total += (W)v->buf_len; *(W *)done = total; return 0; }
    if (fds[fd].append) fds[fd].at = fds[fd].file->size;
    return move(fd, list, n, &fds[fd].at, true, done);
}
W ask(fd_seek)(W fd, int64_t by, W from, W out)
{
    struct file *f = opened(fd);
    if (!f) return __WASI_ERRNO_SPIPE;
    int64_t at = by + (from == __WASI_WHENCE_SET ? 0 : from == __WASI_WHENCE_CUR ? (int64_t)fds[fd].at : (int64_t)f->size);
    if (at < 0) return __WASI_ERRNO_INVAL;
    *(int64_t *)out = at, fds[fd].at = (size_t)at;
    return 0;
}
W ask(fd_fdstat_get)(W fd, W out)
{
    const struct file *f = opened(fd);
    if (fd > ROOT && !f) return __WASI_ERRNO_BADF;
    *(__wasi_fdstat_t *)out = (__wasi_fdstat_t){ .fs_filetype = fd < ROOT ? __WASI_FILETYPE_CHARACTER_DEVICE : fd == ROOT || f->dir ? __WASI_FILETYPE_DIRECTORY : __WASI_FILETYPE_REGULAR_FILE,
        .fs_flags = fd > ROOT && fds[fd].append ? __WASI_FDFLAGS_APPEND : 0, .fs_rights_base = ~0ull, .fs_rights_inheriting = ~0ull };
    return 0;
}
W ask(fd_fdstat_set_flags)(W, W) { return 0; }
W ask(fd_filestat_get)(W fd, W out) { const struct file *f = opened(fd); return fd == ROOT || f ? stat_of(f && *f->path ? f : nullptr, out) : __WASI_ERRNO_BADF; }
W ask(path_filestat_get)(W dir, W, W at, W n, W out)
{
    char path[512];
    const struct file *f = under(dir, at, n, path);
    return f || !*path ? stat_of(f, out) : __WASI_ERRNO_NOENT;
}
W ask(path_filestat_set_times)(W dir, W, W at, W n, int64_t, int64_t time, W)
{
    char path[512];
    struct file *f = under(dir, at, n, path);
    if (f) f->time = (uint64_t)time;
    return f ? 0 : __WASI_ERRNO_NOENT;
}
W ask(path_create_directory)(W dir, W at, W n)
{
    char path[512];
    if (under(dir, at, n, path)) return __WASI_ERRNO_EXIST;
    return parent(path, strlen(path)) && make(path, strlen(path), true) ? 0 : __WASI_ERRNO_NOENT;
}
static void drop(struct file *f) { free(f->path), free(f->data); *f = (struct file){}; }
static bool holds(const struct file *dir)
{
    size_t n = strlen(dir->path);
    for (struct file *f = files; f < files + FILES; ++f) if (f->path && !strncmp(f->path, dir->path, n) && f->path[n] == '/') return true;
    return false;
}
W ask(path_unlink_file)(W dir, W at, W n)
{
    char path[512];
    struct file *f = under(dir, at, n, path);
    if (!f) return __WASI_ERRNO_NOENT;
    if (f->dir) return __WASI_ERRNO_ISDIR;
    drop(f);
    return 0;
}
W ask(path_remove_directory)(W dir, W at, W n)
{
    char path[512];
    struct file *f = under(dir, at, n, path);
    if (!f || !f->dir) return __WASI_ERRNO_NOENT;
    if (holds(f)) return __WASI_ERRNO_NOTEMPTY;
    drop(f);
    return 0;
}
W ask(path_rename)(W from, W a, W an, W to, W b, W bn)
{
    char old[512], new[512];
    struct file *f = under(from, a, an, old), *over = under(to, b, bn, new);
    if (!f || f->dir || (over && over->dir)) return __WASI_ERRNO_NOENT;
    if (over && over != f) drop(over);
    free(f->path);
    f->path = strdup(new);
    return 0;
}
W ask(fd_readdir)(W fd, W out, W room, int64_t cookie, W done)
{
    const struct file *dir = opened(fd);
    if (!dir) return __WASI_ERRNO_BADF;
    size_t k = strlen(dir->path), used = 0;
    for (size_t i = (size_t)cookie; i < FILES && used < (size_t)room; ++i) {
        const struct file *f = &files[i];
        if (!f->path || (k && (strncmp(f->path, dir->path, k) || f->path[k] != '/'))) continue;
        const char *name = f->path + k + (k > 0);
        if (strchr(name, '/')) continue;
        __wasi_dirent_t d = { .d_next = i + 1, .d_ino = i + 2, .d_namlen = strlen(name), .d_type = f->dir ? __WASI_FILETYPE_DIRECTORY : __WASI_FILETYPE_REGULAR_FILE };
        const void *parts[] = { &d, name };
        const size_t sizes[] = { sizeof d, strlen(name) };
        for (int p = 0; p < 2; ++p) {
            size_t n = sizes[p] < (size_t)room - used ? sizes[p] : (size_t)room - used;
            memcpy((char *)out + used, parts[p], n);
            used += n;
        }
    }
    *(W *)done = (W)used;
    return 0;
}
W ask(clock_time_get)(W, int64_t, W out) { *(uint64_t *)out = now(); return 0; }
W ask(random_get)(W out, W n)
{
    static uint64_t x;
    if (!x) x = now() | 1;
    for (uint8_t *p = (uint8_t *)out; n--; ++p) x ^= x << 13, x ^= x >> 7, x ^= x << 17, *p = (uint8_t)(x >> 32);
    return 0;
}
W ask(environ_sizes_get)(W count, W size) { *(W *)count = *(W *)size = 0; return 0; }
W ask(environ_get)(W, W) { return 0; }
W ask(poll_oneoff)(W, W, W, W done) { *(W *)done = 0; return __WASI_ERRNO_NOTSUP; }
W ask(sched_yield)(void) { return 0; }
W ask(fd_sync)(W) { return 0; }
_Noreturn void ask(proc_exit)(W) { __builtin_trap(); }
