/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _XOPEN_SOURCE 700

#include "ereaderos-hardware.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define ATTRIBUTE_BYTES 64

static void set_error(struct ereaderos_hardware_field_error *error,
                      enum ereaderos_hardware_error code, int system_errno)
{
    error->code = code;
    error->system_errno = system_errno;
}

static void initialize_result(struct ereaderos_pw4_battery *out,
                              enum ereaderos_hardware_error error, int system_errno)
{
    out->capacity_percent = 0;
    out->charging = 0;
    out->status = EREAD_BATTERY_UNKNOWN;
    set_error(&out->capacity_error, error, system_errno);
    set_error(&out->charging_error, error, system_errno);
    set_error(&out->status_error, error, system_errno);
}

static void initialize_backlight(struct ereaderos_pw4_backlight *out,
                                 enum ereaderos_hardware_error error, int system_errno)
{
    out->brightness = 0;
    out->actual_brightness = 0;
    out->max_brightness = 0;
    set_error(&out->brightness_error, error, system_errno);
    set_error(&out->actual_error, error, system_errno);
    set_error(&out->max_error, error, system_errno);
}

static int path_is_within_root(const char *root, const char *path)
{
    size_t root_len = strlen(root);
    if (strncmp(root, path, root_len) != 0) return 0;
    if (root_len == 1 && root[0] == '/') return path[0] == '/';
    return path[root_len] == '/' || path[root_len] == '\0';
}

static enum ereaderos_hardware_error read_attribute(const char *root,
                                                    const char *directory,
                                                    const char *name,
                                                    char *value,
                                                    size_t value_size,
                                                    int *system_errno)
{
    char candidate[PATH_MAX];
    char resolved[PATH_MAX];
    size_t used = 0;
    int fd;

    if (snprintf(candidate, sizeof(candidate),
                 "%s/%s/%s", root, directory, name) >=
        (int)sizeof(candidate)) {
        *system_errno = ENAMETOOLONG;
        return EREAD_HARDWARE_PATH;
    }

    if (realpath(candidate, resolved) == NULL) {
        *system_errno = errno;
        return errno == ENOENT ? EREAD_HARDWARE_IO : EREAD_HARDWARE_PATH;
    }
    if (!path_is_within_root(root, resolved)) {
        *system_errno = EACCES;
        return EREAD_HARDWARE_PATH;
    }

    fd = open(resolved, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        *system_errno = errno;
        return EREAD_HARDWARE_IO;
    }

    while (used < value_size - 1) {
        ssize_t count = read(fd, value + used, value_size - 1 - used);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            int saved_errno = errno;
            (void)close(fd);
            *system_errno = saved_errno;
            return EREAD_HARDWARE_IO;
        }
        if (count == 0) break;
        used += (size_t)count;
    }

    if (used == value_size - 1) {
        char extra;
        ssize_t count;
        do {
            count = read(fd, &extra, 1);
        } while (count < 0 && errno == EINTR);
        if (count < 0) {
            int saved_errno = errno;
            (void)close(fd);
            *system_errno = saved_errno;
            return EREAD_HARDWARE_IO;
        }
        if (count > 0) {
            (void)close(fd);
            *system_errno = 0;
            return EREAD_HARDWARE_TOO_LONG;
        }
    }

    if (close(fd) != 0) {
        *system_errno = errno;
        return EREAD_HARDWARE_IO;
    }
    if (memchr(value, '\0', used) != NULL) {
        *system_errno = 0;
        return EREAD_HARDWARE_MALFORMED;
    }
    value[used] = '\0';
    if (used > 0 && value[used - 1] == '\n') value[--used] = '\0';
    *system_errno = 0;
    return EREAD_HARDWARE_OK;
}

static enum ereaderos_hardware_error parse_integer(const char *text,
                                                   unsigned long max,
                                                   unsigned long *out)
{
    unsigned long value = 0;
    size_t i;
    size_t len = strlen(text);

    if (len == 0) return EREAD_HARDWARE_MALFORMED;
    for (i = 0; i < len; i++) {
        unsigned long digit;
        if (text[i] < '0' || text[i] > '9') return EREAD_HARDWARE_MALFORMED;
        digit = (unsigned long)(text[i] - '0');
        if (value > (ULONG_MAX - digit) / 10) return EREAD_HARDWARE_MALFORMED;
        value = value * 10 + digit;
    }
    if (value > max) return EREAD_HARDWARE_RANGE;
    *out = value;
    return EREAD_HARDWARE_OK;
}

static enum ereaderos_hardware_error parse_status(const char *text,
                                                  enum ereaderos_battery_status *out)
{
    if (strcmp(text, "Unknown") == 0) *out = EREAD_BATTERY_UNKNOWN;
    else if (strcmp(text, "Charging") == 0) *out = EREAD_BATTERY_CHARGING;
    else if (strcmp(text, "Discharging") == 0) *out = EREAD_BATTERY_DISCHARGING;
    else if (strcmp(text, "Not charging") == 0) *out = EREAD_BATTERY_NOT_CHARGING;
    else if (strcmp(text, "Full") == 0) *out = EREAD_BATTERY_FULL;
    else return EREAD_HARDWARE_MALFORMED;
    return EREAD_HARDWARE_OK;
}

static enum ereaderos_hardware_error read_integer_field(
    const char *root, const char *directory, const char *name,
    unsigned long max, int *out,
    struct ereaderos_hardware_field_error *field_error)
{
    char text[ATTRIBUTE_BYTES];
    unsigned long parsed = 0;
    int system_errno = 0;
    enum ereaderos_hardware_error error = read_attribute(
        root, directory, name, text, sizeof(text), &system_errno);

    if (error == EREAD_HARDWARE_OK) error = parse_integer(text, max, &parsed);
    if (error == EREAD_HARDWARE_OK) *out = (int)parsed;
    set_error(field_error, error, system_errno);
    return error;
}

int ereaderos_hardware_read_pw4_battery(const char *sysfs_root,
                                        struct ereaderos_pw4_battery *out)
{
    char resolved_root[PATH_MAX];
    char text[ATTRIBUTE_BYTES];
    int system_errno = 0;
    enum ereaderos_hardware_error error;
    int failed = 0;

    if (out == NULL) return -1;
    initialize_result(out, EREAD_HARDWARE_ARGUMENT, EINVAL);
    if (sysfs_root == NULL) sysfs_root = "/sys";
    if (realpath(sysfs_root, resolved_root) == NULL) {
        initialize_result(out, EREAD_HARDWARE_PATH, errno);
        return -1;
    }

    error = read_integer_field(resolved_root, "class/power_supply/bd71827_bat", "capacity", 100,
                               &out->capacity_percent, &out->capacity_error);
    if (error != EREAD_HARDWARE_OK) failed = 1;

    error = read_integer_field(resolved_root, "class/power_supply/bd71827_bat", "charging", 1,
                               &out->charging, &out->charging_error);
    if (error != EREAD_HARDWARE_OK) failed = 1;

    error = read_attribute(resolved_root, "class/power_supply/bd71827_bat", "status", text, sizeof(text), &system_errno);
    if (error == EREAD_HARDWARE_OK) error = parse_status(text, &out->status);
    set_error(&out->status_error, error, system_errno);
    if (error != EREAD_HARDWARE_OK) failed = 1;

    return failed ? -1 : 0;
}

int ereaderos_hardware_read_pw4_backlight(const char *sysfs_root,
                                          struct ereaderos_pw4_backlight *out)
{
    char resolved_root[PATH_MAX];
    unsigned long maximum = 0;
    int failed = 0;
    enum ereaderos_hardware_error level_errors[2];

    if (out == NULL) return -1;
    initialize_backlight(out, EREAD_HARDWARE_ARGUMENT, EINVAL);
    if (sysfs_root == NULL) sysfs_root = "/sys";
    if (realpath(sysfs_root, resolved_root) == NULL) {
        initialize_backlight(out, EREAD_HARDWARE_PATH, errno);
        return -1;
    }

    level_errors[0] = read_integer_field(resolved_root, "class/backlight/bl",
        "brightness", INT_MAX, &out->brightness, &out->brightness_error);
    if (level_errors[0] != EREAD_HARDWARE_OK) failed = 1;
    level_errors[1] = read_integer_field(resolved_root, "class/backlight/bl",
        "actual_brightness", INT_MAX, &out->actual_brightness, &out->actual_error);
    if (level_errors[1] != EREAD_HARDWARE_OK) failed = 1;
    if (read_integer_field(resolved_root, "class/backlight/bl", "max_brightness",
            INT_MAX, &out->max_brightness, &out->max_error) == EREAD_HARDWARE_OK) {
        maximum = (unsigned long)out->max_brightness;
        if (maximum == 0) {
            set_error(&out->max_error, EREAD_HARDWARE_RANGE, 0);
            failed = 1;
        }
    } else {
        failed = 1;
    }

    if (out->max_error.code != EREAD_HARDWARE_OK) {
        if (level_errors[0] == EREAD_HARDWARE_OK)
            set_error(&out->brightness_error, EREAD_HARDWARE_ARGUMENT, EINVAL);
        if (level_errors[1] == EREAD_HARDWARE_OK)
            set_error(&out->actual_error, EREAD_HARDWARE_ARGUMENT, EINVAL);
        failed = 1;
    } else {
        if (level_errors[0] == EREAD_HARDWARE_OK &&
            (unsigned long)out->brightness > maximum) {
            set_error(&out->brightness_error, EREAD_HARDWARE_RANGE, 0);
            failed = 1;
        }
        if (level_errors[1] == EREAD_HARDWARE_OK &&
            (unsigned long)out->actual_brightness > maximum) {
            set_error(&out->actual_error, EREAD_HARDWARE_RANGE, 0);
            failed = 1;
        }
    }
    return failed ? -1 : 0;
}
