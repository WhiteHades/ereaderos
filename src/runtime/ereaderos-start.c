/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-c23.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

static const char *const programs[] = {
    "/usr/bin/ereaderos-home", "/usr/bin/ereaderos-session",
    "/usr/bin/ereaderos-reader", "/usr/bin/ereaderos-terminal",
    "/usr/bin/ereaderos-files", "/usr/bin/ereaderos-settings",
    "/opt/koreader/luajit"
};

static int make_path(const char *root, const char *name, char path[PATH_MAX])
{
    int count = snprintf(path, PATH_MAX, "%s%s", root, name);
    if (count < 0 || count >= PATH_MAX) { errno = ENAMETOOLONG; return -1; }
    return 0;
}

static int close_checked(int fd, int result)
{
    int saved = errno;
    if (close(fd) < 0 && result == 0) return -1;
    errno = saved;
    return result;
}

static int check_program(const char *root, const char *name)
{
    char path[PATH_MAX];
    struct stat info;
    if (make_path(root, name, path) < 0) return -1;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    int result = fstat(fd, &info);
    if (result == 0 && (!S_ISREG(info.st_mode) || !(info.st_mode & 0111))) {
        errno = EACCES;
        result = -1;
    }
    return close_checked(fd, result);
}

static int open_directory(int parent, const char *name, bool create)
{
    if (create && mkdirat(parent, name, 0700) < 0 && errno != EEXIST)
        return -1;
    return openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

static int prepare_state(int store, bool create)
{
    const char *const names[] = { "documents", "koreader", "ereaderos" };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        int fd = open_directory(store, names[i], create);
        /* Check mode accepts absent state, which startup will create. */
        if (fd < 0 && !create && errno == ENOENT) continue;
        if (fd < 0) return -1;
        if (i == 2) {
            int terminal = open_directory(fd, "terminal", create);
            if (terminal < 0 && !create && errno == ENOENT) {
                if (close_checked(fd, 0) < 0) return -1;
                continue;
            }
            if (terminal < 0) return close_checked(fd, -1);
            if (close_checked(terminal, 0) < 0) return close_checked(fd, -1);
        }
        if (close_checked(fd, 0) < 0) return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    bool check = false;
    const char *root = "";
    if (argc == 2 && strcmp(argv[1], "--check") == 0) check = true;
    else if (argc == 4 && strcmp(argv[1], "--check") == 0 &&
             strcmp(argv[2], "--root") == 0 && argv[3][0] == '/') {
        check = true;
        root = strcmp(argv[3], "/") == 0 ? "" : argv[3];
    } else if (argc != 1) {
        fprintf(stderr, "usage: ereaderos-start [--check [--root DIRECTORY]]\n");
        return 2;
    }
    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); ++i) {
        if (check_program(root, programs[i]) < 0) {
            fprintf(stderr, "ereaderos-start: %s: %s\n", programs[i], strerror(errno));
            return 125;
        }
    }
    char path[PATH_MAX];
    if (make_path(root, "/mnt", path) < 0) { perror("ereaderos-start: path"); return 125; }
    int parent = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (parent < 0) { perror("ereaderos-start: mount parent"); return 125; }
    int store = open_directory(parent, "us", false);
    struct stat parent_info, store_info;
    struct statvfs filesystem;
    int result = -1;
    if (store >= 0 && fstat(parent, &parent_info) == 0 &&
        fstat(store, &store_info) == 0 && fstatvfs(store, &filesystem) == 0) {
        if (parent_info.st_dev == store_info.st_dev) errno = ENODEV;
        else if (filesystem.f_flag & ST_RDONLY) errno = EROFS;
        else if (filesystem.f_bavail == 0) errno = ENOSPC;
        else result = prepare_state(store, !check);
    }
    if (store >= 0) result = close_checked(store, result);
    result = close_checked(parent, result);
    if (result < 0) { perror("ereaderos-start: writable userstore/state"); return 125; }
    if (check) { puts("ereaderos-start: ready"); return 0; }
    execl(programs[0], programs[0],
          "--reader", programs[2], "--terminal", programs[3],
          "--files", programs[4], "--settings", programs[5],
          "--session", programs[1], "--library", "/mnt/us/documents",
          (char *)NULL);
    perror("ereaderos-start: Home exec");
    return 125;
}
