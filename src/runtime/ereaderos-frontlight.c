/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _XOPEN_SOURCE 700
#include "ereaderos.h"
#include "ereaderos-frontlight.h"
#include "ereaderos-hardware.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* Measured through all 25 public levels in both directions on PW4 me9 day.
 * These are kernel raw units; 24 is the legal UI maximum, not the kernel max. */
static const int day_raw[25] = {
    0, 20, 45, 95, 177, 250, 395, 496, 572, 756, 873, 944, 1014,
    1084, 1155, 1225, 1295, 1368, 1441, 1515, 1588, 1662, 1735, 1809, 1882
};

static void initialize(struct ereaderos_frontlight_result *out)
{
    memset(out, 0, sizeof(*out));
    out->previous_raw = out->requested_raw = -1;
    out->observed_raw = out->observed_actual = out->level = -1;
}

static int logical_level(int raw)
{
    int level;
    for (level = 0; level < 25; ++level)
        if (day_raw[level] == raw) return level;
    return -1;
}

static void observe(const struct ereaderos_pw4_backlight *light,
                    struct ereaderos_frontlight_result *out)
{
    out->observed_raw = light->brightness_error.code == EREAD_HARDWARE_OK
        ? light->brightness : -1;
    out->observed_actual = light->actual_error.code == EREAD_HARDWARE_OK
        ? light->actual_brightness : -1;
    out->level = light->max_error.code == EREAD_HARDWARE_OK &&
        light->max_brightness == 2047 && out->observed_raw >= 0 &&
        out->observed_raw == out->observed_actual
        ? logical_level(out->observed_raw) : -1;
}

static int read_light(const char *root, struct ereaderos_pw4_backlight *light,
                      struct ereaderos_frontlight_result *out, int *error)
{
    int result = ereaderos_hardware_read_pw4_backlight(root, light);
    observe(light, out);
    if (result < 0) {
        *error = light->brightness_error.code != EREAD_HARDWARE_OK
            ? light->brightness_error.system_errno
            : light->actual_error.code != EREAD_HARDWARE_OK
            ? light->actual_error.system_errno : light->max_error.system_errno;
        return EREAD_FL_HARDWARE;
    }
    if (light->max_brightness != 2047) {
        *error = ENOTSUP;
        return EREAD_FL_HARDWARE;
    }
    return EREAD_FL_OK;
}

int ereaderos_frontlight_pw4_day_get(const char *root,
                                    struct ereaderos_frontlight_result *out)
{
    struct ereaderos_pw4_backlight light;
    int error = 0, code;
    if (!out) return -1;
    initialize(out);
    code = read_light(root, &light, out, &error);
    if (code == EREAD_FL_OK && out->observed_raw != out->observed_actual) {
        code = EREAD_FL_VERIFY;
        error = EAGAIN;
    }
    if (code == EREAD_FL_OK && out->level < 0) {
        code = EREAD_FL_HARDWARE;
        error = ERANGE;
    }
    out->code = code;
    out->system_errno = error;
    if (code == EREAD_FL_OK) out->previous_raw = light.brightness;
    return code == EREAD_FL_OK ? 0 : -1;
}

static int within_root(const char *root, const char *path)
{
    size_t size = strlen(root);
    if (strncmp(root, path, size)) return 0;
    return (size == 1 && root[0] == '/') || path[size] == '/' || path[size] == '\0';
}

static int store(const char *root, int raw, int *possible, int *error)
{
    char resolved_root[PATH_MAX], candidate[PATH_MAX], path[PATH_MAX], value[32];
    int fd, length, code = EREAD_FL_OK;
    ssize_t written;
    *possible = 0;
    *error = 0;
    if (!root) root = "/sys";
    if (!realpath(root, resolved_root)) {
        *error = errno;
        return EREAD_FL_PATH;
    }
    if (snprintf(candidate, sizeof(candidate), "%s/class/backlight/bl/brightness",
                 resolved_root) >= (int)sizeof(candidate)) {
        *error = ENAMETOOLONG;
        return EREAD_FL_PATH;
    }
    if (!realpath(candidate, path)) {
        *error = errno;
        return EREAD_FL_PATH;
    }
    if (!within_root(resolved_root, path)) {
        *error = EACCES;
        return EREAD_FL_PATH;
    }
    fd = open(path, O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        *error = errno;
        return EREAD_FL_WRITE;
    }
    length = snprintf(value, sizeof(value), "%d\n", raw);
    *possible = 1;
    written = write(fd, value, (size_t)length);
    if (written != length) {
        *error = written < 0 ? errno : EIO;
        code = EREAD_FL_WRITE;
    }
    /* Linux close must not be retried after EINTR: the fd may be released. */
    if (close(fd) < 0 && code == EREAD_FL_OK) {
        *error = errno;
        code = EREAD_FL_WRITE;
    }
    return code;
}

static int verify(const char *root, int target,
                  struct ereaderos_frontlight_result *out, int *error)
{
    struct timespec start, now;
    const struct timespec delay = {0, 10000000};
    struct ereaderos_pw4_backlight light;
    int code, consecutive = 0;
    if (clock_gettime(CLOCK_MONOTONIC, &start) < 0) {
        *error = errno;
        return EREAD_FL_VERIFY;
    }
    for (;;) {
        code = read_light(root, &light, out, error);
        if (code != EREAD_FL_OK) return code;
        if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
            *error = errno;
            return EREAD_FL_VERIFY;
        }
        if ((double)(now.tv_sec - start.tv_sec) +
            (double)(now.tv_nsec - start.tv_nsec) / 1000000000.0 >= 0.25) {
            *error = ETIMEDOUT;
            return EREAD_FL_VERIFY;
        }
        if (light.brightness == target && light.actual_brightness == target) {
            if (++consecutive == 3) return EREAD_FL_OK;
        } else {
            consecutive = 0;
        }
        if (nanosleep(&delay, NULL) < 0 && errno != EINTR) {
            *error = errno;
            return EREAD_FL_VERIFY;
        }
    }
}

static int set_level(const char *root, int level, bool initialize_unmapped,
                     struct ereaderos_frontlight_result *out)
{
    int code, error = 0, possible = 0, ignored = 0;
    struct ereaderos_pw4_backlight light;
    if (!out) return -1;
    initialize(out);
    if (level < 0 || level > 24) {
        out->code = EREAD_FL_ARGUMENT;
        out->system_errno = EINVAL;
        return -1;
    }
    if (ereaderos_frontlight_pw4_day_get(root, out) < 0) {
        if (!initialize_unmapped || out->code != EREAD_FL_HARDWARE ||
            out->system_errno != ERANGE || out->observed_raw < 0 ||
            out->observed_raw > 2047 || out->observed_raw != out->observed_actual)
            return -1;
        out->previous_raw = out->observed_raw;
        out->code = EREAD_FL_OK;
        out->system_errno = 0;
    } else if (initialize_unmapped) {
        return 0;
    }
    out->requested_raw = day_raw[level];
    if (out->previous_raw == out->requested_raw) return 0;
    code = store(root, out->requested_raw, &possible, &error);
    if (code == EREAD_FL_OK) code = verify(root, out->requested_raw, out, &error);
    if (code == EREAD_FL_OK) {
        out->outcome = EREAD_FL_APPLIED;
        return 0;
    }
    out->code = code;
    out->system_errno = error;
    if (!possible) return -1;
    out->outcome = EREAD_FL_UNCERTAIN;
    /* Do not restore through a changed or unreadable hardware profile. */
    (void)ereaderos_hardware_read_pw4_backlight(root, &light);
    observe(&light, out);
    if (light.max_error.code != EREAD_HARDWARE_OK || light.max_brightness != 2047) {
        out->rollback_code = EREAD_FL_HARDWARE;
        out->rollback_errno = light.max_error.code != EREAD_HARDWARE_OK
            ? light.max_error.system_errno : ENOTSUP;
        return -1;
    }
    out->rollback_code = store(root, out->previous_raw, &ignored, &out->rollback_errno);
    if (out->rollback_code == EREAD_FL_OK) {
        out->rollback_code = verify(root, out->previous_raw, out, &out->rollback_errno);
        if (out->rollback_code == EREAD_FL_OK) out->outcome = EREAD_FL_RESTORED;
    } else {
        (void)ereaderos_hardware_read_pw4_backlight(root, &light);
        observe(&light, out);
    }
    return -1;
}

/* Every applied level is remembered, so Settings, KOReader and the next boot
 * agree on it. */
int ereaderos_frontlight_pw4_day_set(const char *root, int level,
                                    struct ereaderos_frontlight_result *out)
{
    if (set_level(root, level, false, out) < 0) return -1;
    char value[8];
    snprintf(value, sizeof value, "%d", level);
    (void)ereaderos_config_set("frontlight", value);
    return 0;
}

/* Boot: map unknown hardware to a level, then apply the remembered one. */
int ereaderos_frontlight_pw4_day_initialize(const char *root,
                                           struct ereaderos_frontlight_result *out)
{
    char value[8];
    int level = 0;
    if (ereaderos_config_get("frontlight", value, sizeof value) == 0 &&
        sscanf(value, "%d", &level) == 1 && (level < 0 || level > 24)) level = 0;
    if (set_level(root, level, true, out) < 0) return -1;
    return out->outcome == EREAD_FL_APPLIED ? 0 : set_level(root, level, false, out);
}
