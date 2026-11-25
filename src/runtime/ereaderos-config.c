/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Small file helpers and the one settings store, /mnt/us/ereaderos/config.
 * Linked into the multi-call binary and the frontlight library, so Settings,
 * KOReader and ereaderosd share it. */
#include "ereaderos.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

ssize_t ereaderos_read_file(const char *path, char *buffer, size_t size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || size == 0) { if (fd >= 0) close(fd); return -1; }
    size_t filled = 0;
    while (filled < size - 1) {
        ssize_t n = read(fd, buffer + filled, size - 1 - filled);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        filled += (size_t)n;
    }
    close(fd);
    buffer[filled] = 0;
    return (ssize_t)filled;
}

int ereaderos_write_file(const char *path, const char *value)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t length = strlen(value);
    ssize_t n = write(fd, value, length);
    return close(fd) || n != (ssize_t)length ? -1 : 0;
}

int ereaderos_config_get(const char *key, char *value, size_t size)
{
    char text[2048];
    if (ereaderos_read_file(EREADEROS_CONFIG, text, sizeof text) <= 0) return -1;
    size_t length = strlen(key);
    for (char *line = text; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        if (strncmp(line, key, length) || line[length] != '=') continue;
        char *start = line + length + 1;
        size_t n = strcspn(start, "\n");
        if (n >= size) return -1;
        memcpy(value, start, n);
        value[n] = 0;
        return 0;
    }
    return -1;
}

static int config_write(const char *key, const char *value);
int ereaderos_config_set(const char *key, const char *value)
{
    char current[64];
    /* Unchanged values cost no write: KOReader's slider sets often. */
    if (ereaderos_config_get(key, current, sizeof current) == 0 && !strcmp(current, value))
        return 0;
    /* One writer at a time, KOReader's included: each reads, changes and replaces the file whole. */
    (void)mkdir("/mnt/us/ereaderos", 0755);
    int lock = open(EREADEROS_CONFIG ".lock", O_RDONLY | O_CREAT | O_CLOEXEC, 0644);
#ifndef __wasi__
    if (lock >= 0) (void)flock(lock, LOCK_EX);
#endif
    int done = config_write(key, value);
    if (lock >= 0) close(lock); /* closing lets the next writer in */
    return done;
}

static int config_write(const char *key, const char *value)
{
    char text[2048] = "", out[2048];
    (void)ereaderos_read_file(EREADEROS_CONFIG, text, sizeof text);
    size_t length = strlen(key), used = 0;
    for (char *line = text; *line;) {
        size_t n = strcspn(line, "\n");
        bool same = n > length && !strncmp(line, key, length) && line[length] == '=';
        if (!same && n && used + n + 1 < sizeof out) {
            memcpy(out + used, line, n);
            used += n;
            out[used++] = '\n';
        }
        line += n + (line[n] == '\n');
    }
    int added = snprintf(out + used, sizeof out - used, "%s=%s\n", key, value);
    if (added < 0 || (size_t)added >= sizeof out - used) return -1;
    used += (size_t)added;
    char temporary[64]; /* a name of its own, so even an unlocked writer never cuts another's */
#ifdef __wasi__
    snprintf(temporary, sizeof temporary, EREADEROS_CONFIG ".new"); /* one writer in the page */
#else
    snprintf(temporary, sizeof temporary, EREADEROS_CONFIG ".new.%d", (int)getpid());
#endif
    int fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    bool ok = write(fd, out, used) == (ssize_t)used && fsync(fd) == 0;
    if (close(fd) || !ok || rename(temporary, EREADEROS_CONFIG)) { (void)unlink(temporary); return -1; }
    /* The rename lives in the directory: make it durable too. */
    int directory = open("/mnt/us/ereaderos", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    ok = directory >= 0 && fsync(directory) == 0;
    if (directory >= 0) close(directory);
    return ok ? 0 : -1;
}

static int hour_setting(const char *key, int fallback)
{
    char value[8];
    return ereaderos_config_get(key, value, sizeof value) ? fallback : atoi(value);
}

bool ereaderos_dark(void)
{
    int dark = hour_setting("dark", 0);
    if (dark != 2) return dark == 1;
    time_t now = time(NULL);
    struct tm tm;
    /* Quick controls hold the other state until the schedule next changes: "until:state". */
    char hold[32];
    long long until = 0;
    int held = 0;
    if (!ereaderos_config_get("dark_hold", hold, sizeof hold) && sscanf(hold, "%lld:%d", &until, &held) == 2 && now < (time_t)until)
        return held;
    int from = hour_setting("dark_from", 20), to = hour_setting("dark_to", 7);
    if (!localtime_r(&now, &tm)) return false;
    return from < to ? tm.tm_hour >= from && tm.tm_hour < to : tm.tm_hour >= from || tm.tm_hour < to;
}
