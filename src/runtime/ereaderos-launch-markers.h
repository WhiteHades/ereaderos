/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_LAUNCH_MARKERS_H
#define EREADEROS_LAUNCH_MARKERS_H

#include <fcntl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* Optional, append-only monotonic trace. No file work when unset. */
static void ereaderos_launch_mark(const char *stage)
{
    const char *path = getenv("EREADEROS_LAUNCH_TRACE");
    struct timespec now;
    char line[192];
    int fd, length, saved_errno = errno;
    struct stat st;

    if (path == NULL || path[0] == '\0' ||
        clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        goto done;
    length = snprintf(line, sizeof(line),
                      "EREADEROS_LAUNCH v=1 stage=%s mono_ns=%lld pid=%ld\n",
                      stage, (long long)now.tv_sec * 1000000000LL + now.tv_nsec,
                      (long)getpid());
    if (length <= 0 || (size_t)length >= sizeof(line))
        goto done;
    fd = open(path, O_WRONLY | O_APPEND | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        goto done;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
        st.st_uid == geteuid() && st.st_nlink == 1 &&
        (st.st_mode & 07777) == 0600)
        (void)write(fd, line, (size_t)length);
    (void)close(fd);
done:
    errno = saved_errno;
}

#endif
