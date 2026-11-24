#pragma once
#include_next <sys/socket.h>
#undef MSG_DONTWAIT
#define MSG_DONTWAIT 0
#define SO_RCVTIMEO 20
static inline int setsockopt(int fd, int level, int name, const void *value, unsigned size) { (void)fd, (void)level, (void)name, (void)value, (void)size; return -1; }
