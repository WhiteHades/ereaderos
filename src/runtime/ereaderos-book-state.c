/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ereaderos-book-state.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool same_file(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
        a->st_mode == b->st_mode && a->st_nlink == b->st_nlink &&
        a->st_size == b->st_size &&
        a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
        a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
        a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
        a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

/* Reject overlong encodings, surrogates, controls and Unicode noncharacters. */
static bool printable_utf8(const unsigned char *p, size_t length)
{
    for (size_t i = 0; i < length;) {
        unsigned c = p[i++], cp = c, continuation = 0, minimum = 0;
        if (c >= 0xc2 && c <= 0xdf) { cp = c & 31; continuation = 1; minimum = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { cp = c & 15; continuation = 2; minimum = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { cp = c & 7; continuation = 3; minimum = 0x10000; }
        else if (c >= 0x80) return false;
        if (continuation > length - i) return false;
        for (unsigned j = 0; j < continuation; ++j) {
            c = p[i++];
            if ((c & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (c & 63);
        }
        if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff) ||
            cp < 0x20 || (cp >= 0x7f && cp <= 0x9f) ||
            (cp >= 0xfdd0 && cp <= 0xfdef) || (cp & 0xffff) >= 0xfffe ||
            cp == 0x2028 || cp == 0x2029) return false;
    }
    return true;
}

static bool decimal(const unsigned char **p, const unsigned char *end,
                    unsigned maximum, unsigned char separator, unsigned *value)
{
    const unsigned char *start = *p;
    unsigned result = 0;
    if (start == end || *start < '0' || *start > '9') return false;
    do {
        unsigned digit = **p - '0';
        if (result > maximum / 10 || (result == maximum / 10 && digit > maximum % 10))
            return false;
        result = result * 10 + digit;
        ++*p;
    } while (*p < end && **p >= '0' && **p <= '9');
    if ((*p - start > 1 && *start == '0') || *p == end || **p != separator)
        return false;
    ++*p;
    *value = result;
    return true;
}

static int book_identity(int root, const char *library, const char *path,
                         struct stat *identity)
{
    char resolved[EREADEROS_BOOK_PATH_BYTES], relative[EREADEROS_BOOK_PATH_BYTES];
    size_t length = strlen(library);
    if (!realpath(path, resolved)) return -errno;
    if (strcmp(path, resolved) != 0 || strncmp(path, library, length) != 0 ||
        (length != 1 && path[length] != '/')) return -EINVAL;
    const char *suffix = path + length;
    if (*suffix == '/') ++suffix;
    if (!*suffix) return -EINVAL;
    memcpy(relative, suffix, strlen(suffix) + 1);
    int directory = dup(root);
    if (directory < 0) return -errno;
    char *component = relative;
    int result = 0;
    for (;;) {
        char *slash = strchr(component, '/');
        if (slash) *slash = '\0';
        int fd = openat(directory, component, O_RDONLY | O_NOFOLLOW | O_NONBLOCK |
                        O_CLOEXEC | (slash ? O_DIRECTORY : 0));
        if (fd < 0) { result = -errno; break; }
        close(directory);
        directory = fd;
        if (!slash) break;
        component = slash + 1;
    }
    struct stat after, named;
    if (!result && fstat(directory, identity) < 0) result = -errno;
    if (!result && !S_ISREG(identity->st_mode)) result = -EINVAL;
    if (!result && (lstat(path, &named) < 0 || fstat(directory, &after) < 0)) result = -errno;
    if (!result && (!same_file(identity, &named) || !same_file(identity, &after))) result = -ESTALE;
    close(directory);
    return result;
}

int ereaderos_book_state_load(const char *home, const char *library,
                             struct ereaderos_book_state *state)
{
    if (!state) return -EINVAL;
    memset(state, 0, sizeof(*state));
    if (!home || !library) return -EINVAL;
    char snapshot[EREADEROS_BOOK_PATH_BYTES], canonical[EREADEROS_BOOK_PATH_BYTES];
    int length = snprintf(snapshot, sizeof(snapshot), "%s/ereaderos-book-state", home);
    if (length < 0 || (size_t)length >= sizeof(snapshot)) return -ENAMETOOLONG;
    int fd = open(snapshot, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -errno;
    int root = -1, result = 0;
    unsigned char *bytes = NULL;
    struct stat before, after, named, root_before, root_after;
    struct stat books[EREADEROS_BOOK_STATE_COUNT];
    if (fstat(fd, &before) < 0) { result = -errno; goto done; }
    if (!S_ISREG(before.st_mode) || before.st_nlink != 1) { result = -EINVAL; goto done; }
    if (before.st_size < 7 || (uintmax_t)before.st_size > EREADEROS_BOOK_STATE_BYTES) {
        result = -EFBIG; goto done;
    }
    bytes = malloc((size_t)before.st_size + 1);
    if (!bytes) { result = -ENOMEM; goto done; }
    size_t used = 0, capacity = (size_t)before.st_size + 1;
    while (used < capacity) {
        ssize_t count = read(fd, bytes + used, capacity - used);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) { result = -errno; goto done; }
        if (count == 0) break;
        used += (size_t)count;
    }
    if (used != (size_t)before.st_size) { result = -ESTALE; goto done; }
    if (fstat(fd, &after) < 0 || lstat(snapshot, &named) < 0) { result = -errno; goto done; }
    if (!same_file(&before, &after) || !same_file(&before, &named)) { result = -ESTALE; goto done; }
    const unsigned char *p = bytes, *end = bytes + used;
    unsigned count;
    if (memcmp(p, "EBS1\n", 5)) { result = -EINVAL; goto done; }
    p += 5;
    if (!decimal(&p, end, EREADEROS_BOOK_STATE_COUNT, '\n', &count)) { result = -EINVAL; goto done; }
    if (!realpath(library, canonical)) { result = -errno; goto done; }
    root = open(canonical, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0 || fstat(root, &root_before) < 0) { result = -errno; goto done; }
    for (unsigned i = 0; i < count; ++i) {
        unsigned path_length, title_length, author_length, progress, cover_length;
        struct ereaderos_book *book = &state->books[i];
        if (!decimal(&p, end, EREADEROS_BOOK_PATH_BYTES - 1, ' ', &path_length) || !path_length ||
            !decimal(&p, end, EREADEROS_BOOK_TEXT_BYTES - 1, ' ', &title_length) ||
            !decimal(&p, end, EREADEROS_BOOK_TEXT_BYTES - 1, ' ', &author_length)) { result = -EINVAL; goto done; }
        if ((size_t)(end - p) >= 3 && !memcmp(p, "-1 ", 3)) { book->progress = -1; p += 3; }
        else if (decimal(&p, end, 10000, ' ', &progress)) book->progress = (int)progress;
        else { result = -EINVAL; goto done; }
        if (!decimal(&p, end, EREADEROS_COVER_BYTES, '\n', &cover_length) ||
            (cover_length && cover_length != EREADEROS_COVER_BYTES)) { result = -EINVAL; goto done; }
        size_t total = (size_t)path_length + title_length + author_length + cover_length;
        if ((size_t)(end - p) <= total || p[total] != '\n' || *p != '/' ||
            memchr(p, '\0', path_length) || !printable_utf8(p, path_length) ||
            !printable_utf8(p + path_length, title_length) ||
            !printable_utf8(p + path_length + title_length, author_length)) { result = -EINVAL; goto done; }
        memcpy(book->path, p, path_length); p += path_length;
        memcpy(book->title, p, title_length); p += title_length;
        memcpy(book->author, p, author_length); p += author_length;
        if (cover_length) { memcpy(book->cover, p, cover_length); book->has_cover = true; }
        p += cover_length + 1;
        result = book_identity(root, canonical, book->path, &books[i]);
        if (result) goto done;
        for (unsigned j = 0; j < i; ++j)
            if (books[i].st_dev == books[j].st_dev && books[i].st_ino == books[j].st_ino) {
                result = -EINVAL; goto done;
            }
    }
    if (p != end) { result = -EINVAL; goto done; }
    for (unsigned i = 0; i < count; ++i) {
        struct stat identity;
        result = book_identity(root, canonical, state->books[i].path, &identity);
        if (result) goto done;
        if (!same_file(&books[i], &identity)) { result = -ESTALE; goto done; }
    }
    if (lstat(canonical, &root_after) < 0 || lstat(snapshot, &named) < 0 || fstat(fd, &after) < 0) {
        result = -errno; goto done;
    }
    if (root_before.st_dev != root_after.st_dev || root_before.st_ino != root_after.st_ino ||
        !S_ISDIR(root_after.st_mode) || !same_file(&before, &after) || !same_file(&before, &named)) {
        result = -ESTALE; goto done;
    }
    state->count = count;
done:
    if (root >= 0) close(root);
    if (close(fd) < 0 && !result) result = -errno;
    free(bytes);
    if (result) memset(state, 0, sizeof(*state));
    return result;
}
