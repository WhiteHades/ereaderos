#pragma once
#include <stdint.h>
struct inotify_event { int wd; uint32_t mask, cookie, len; char name[]; };
enum { IN_CLOSE_WRITE = 8, IN_MOVED_FROM = 64, IN_MOVED_TO = 128, IN_DELETE = 512, IN_DELETE_SELF = 1024, IN_MOVE_SELF = 2048, IN_NONBLOCK = 1, IN_CLOEXEC = 2 };
static inline int inotify_init1(int flags) { (void)flags; return -1; }
static inline int inotify_add_watch(int fd, const char *path, uint32_t mask) { (void)fd, (void)path, (void)mask; return -1; }
static inline int inotify_rm_watch(int fd, int wd) { (void)fd, (void)wd; return -1; }
