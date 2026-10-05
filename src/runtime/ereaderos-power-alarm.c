/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "ereaderos-power-alarm.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char rtc_name[] = "20cc000.snvs:snvs-r";
static const char rtc_path[] =
    "/sys/devices/soc0/soc/2000000.aips-bus/20cc000.snvs/20cc000.snvs:snvs-rtc-lp/rtc/rtc1";

struct rtc_paths {
    int root_fd;
    int rtc_fd;
    struct stat root_stat;
    struct stat rtc_stat;
};

enum file_read_result { FILE_READ_OK, FILE_READ_IO, FILE_READ_FORMAT };

static enum file_read_result read_at(int directory_fd, const char *name,
                                     char *buffer, size_t capacity)
{
    int fd = openat(directory_fd, name, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return FILE_READ_IO;
    size_t used = 0;
    bool failed = false;
    while (used < capacity - 1) {
        ssize_t count = read(fd, buffer + used, capacity - used - 1);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) { failed = true; break; }
        if (count == 0) break;
        used += (size_t)count;
    }
    if (!failed && used == capacity - 1) {
        char extra;
        ssize_t count;
        do { count = read(fd, &extra, 1); } while (count < 0 && errno == EINTR);
        if (count != 0) failed = true;
    }
    int saved_errno = errno;
    if (close(fd) != 0) failed = true;
    errno = saved_errno;
    if (failed) return FILE_READ_IO;
    if (memchr(buffer, '\0', used) != NULL) return FILE_READ_FORMAT;
    if (used > 0 && buffer[used - 1] == '\n') --used;
    if (memchr(buffer, '\n', used) != NULL || memchr(buffer, '\r', used) != NULL)
        return FILE_READ_FORMAT;
    buffer[used] = '\0';
    return FILE_READ_OK;
}

static bool parse_decimal(const char *text, int64_t *value)
{
    if (text == NULL || value == NULL || *text == '\0') return false;
    int64_t parsed = 0;
    for (const char *p = text; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') return false;
        int digit = *p - '0';
        if (parsed > (INT64_MAX - digit) / 10) return false;
        parsed = parsed * 10 + digit;
    }
    *value = parsed;
    return true;
}

static bool alarm_empty(const char *text)
{
    return text[0] == '\0' || strcmp(text, "0") == 0;
}

static enum ereaderos_power_alarm_error open_rtc(const char *root,
                                                  struct rtc_paths *paths)
{
    const char *root_path = root == NULL ? "/sys" : root;
    paths->root_fd = -1;
    paths->rtc_fd = -1;
    paths->root_fd = open(root_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (paths->root_fd < 0 || fstat(paths->root_fd, &paths->root_stat) != 0 ||
        !S_ISDIR(paths->root_stat.st_mode)) return EREAD_POWER_ALARM_ROOT;
    paths->rtc_fd = openat(paths->root_fd, "class/rtc/rtc1",
                           O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (paths->rtc_fd < 0 || fstat(paths->rtc_fd, &paths->rtc_stat) != 0 ||
        !S_ISDIR(paths->rtc_stat.st_mode)) return EREAD_POWER_ALARM_HARDWARE;
    if (root == NULL || strcmp(root, "/sys") == 0) {
        char fd_path[64], resolved[256];
        int length = snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%d", paths->rtc_fd);
        if (length < 0 || (size_t)length >= sizeof(fd_path))
            return EREAD_POWER_ALARM_HARDWARE;
        ssize_t resolved_length = readlink(fd_path, resolved, sizeof(resolved) - 1);
        if (resolved_length < 0 || (size_t)resolved_length >= sizeof(resolved) - 1)
            return EREAD_POWER_ALARM_HARDWARE;
        resolved[resolved_length] = '\0';
        if (strcmp(resolved, rtc_path) != 0) return EREAD_POWER_ALARM_UNSUPPORTED;
    }
    return EREAD_POWER_ALARM_OK;
}

static bool close_rtc(struct rtc_paths *paths)
{
    bool ok = true;
    if (paths->rtc_fd >= 0 && close(paths->rtc_fd) != 0) ok = false;
    if (paths->root_fd >= 0 && close(paths->root_fd) != 0) ok = false;
    paths->rtc_fd = -1;
    paths->root_fd = -1;
    return ok;
}

static enum ereaderos_power_alarm_error validate_device(struct rtc_paths *paths)
{
    char value[64];
    enum file_read_result result = read_at(paths->rtc_fd, "name", value, sizeof(value));
    if (result == FILE_READ_IO) return EREAD_POWER_ALARM_HARDWARE;
    if (result != FILE_READ_OK) return EREAD_POWER_ALARM_FORMAT;
    if (strcmp(value, rtc_name) != 0) return EREAD_POWER_ALARM_UNSUPPORTED;
    result = read_at(paths->rtc_fd, "device/power/wakeup", value, sizeof(value));
    if (result == FILE_READ_IO) return EREAD_POWER_ALARM_HARDWARE;
    if (result != FILE_READ_OK) return EREAD_POWER_ALARM_FORMAT;
    return strcmp(value, "enabled") == 0
        ? EREAD_POWER_ALARM_OK : EREAD_POWER_ALARM_UNSUPPORTED;
}

static enum ereaderos_power_alarm_error read_alarm(struct rtc_paths *paths,
                                                    char *text, size_t capacity)
{
    enum file_read_result result = read_at(paths->rtc_fd, "wakealarm", text, capacity);
    if (result == FILE_READ_IO) return EREAD_POWER_ALARM_HARDWARE;
    if (result != FILE_READ_OK) return EREAD_POWER_ALARM_FORMAT;
    if (!alarm_empty(text)) {
        int64_t value;
        if (!parse_decimal(text, &value)) return EREAD_POWER_ALARM_FORMAT;
    }
    return EREAD_POWER_ALARM_OK;
}

static bool alarm_matches(const char *text, int64_t deadline)
{
    int64_t value;
    return parse_decimal(text, &value) && value == deadline;
}

static bool valid_lease_deadlines(const struct ereaderos_power_alarm *alarm)
{
    if (alarm->delay_seconds < EREAD_POWER_ALARM_MIN_DELAY_SECONDS ||
        alarm->delay_seconds > EREAD_POWER_ALARM_MAX_DELAY_SECONDS ||
        alarm->expected_deadline < (int64_t)alarm->delay_seconds ||
        alarm->expected_deadline == INT64_MAX)
        return false;
    if (alarm->state == EREAD_POWER_ALARM_UNCERTAIN)
        return alarm->owned_deadline == -1;
    return alarm->state == EREAD_POWER_ALARM_ARMED &&
           alarm->owned_deadline >= alarm->expected_deadline &&
           alarm->owned_deadline <= alarm->expected_deadline + 1;
}

static enum ereaderos_power_alarm_error read_epoch(struct rtc_paths *paths,
                                                    int64_t *epoch)
{
    char text[64];
    enum file_read_result result = read_at(paths->rtc_fd, "since_epoch", text, sizeof(text));
    if (result == FILE_READ_IO) return EREAD_POWER_ALARM_HARDWARE;
    if (result != FILE_READ_OK || !parse_decimal(text, epoch))
        return EREAD_POWER_ALARM_FORMAT;
    return EREAD_POWER_ALARM_OK;
}

static enum ereaderos_power_alarm_error write_alarm(struct rtc_paths *paths,
                                                     const char *value,
                                                     bool *write_attempted)
{
    int fd = openat(paths->rtc_fd, "wakealarm", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return EREAD_POWER_ALARM_HARDWARE;
    *write_attempted = true;
    size_t length = strlen(value);
    ssize_t count = write(fd, value, length);
    int saved_errno = errno;
    bool closed = close(fd) == 0;
    errno = saved_errno;
    if (count < 0 || (size_t)count != length || !closed)
        return EREAD_POWER_ALARM_HARDWARE;
    return EREAD_POWER_ALARM_OK;
}

void ereaderos_power_alarm_init(struct ereaderos_power_alarm *alarm)
{
    if (alarm != NULL) *alarm = (struct ereaderos_power_alarm){0};
}

enum ereaderos_power_alarm_error ereaderos_power_alarm_arm(
    const char *root, uint64_t transaction, uint64_t delay_seconds,
    struct ereaderos_power_alarm *alarm)
{
    if (alarm == NULL || transaction == 0) return EREAD_POWER_ALARM_ARGUMENT;
    if (alarm->state != EREAD_POWER_ALARM_IDLE) return EREAD_POWER_ALARM_BUSY;
    if (delay_seconds < EREAD_POWER_ALARM_MIN_DELAY_SECONDS ||
        delay_seconds > EREAD_POWER_ALARM_MAX_DELAY_SECONDS)
        return EREAD_POWER_ALARM_RANGE;

    struct rtc_paths paths;
    enum ereaderos_power_alarm_error error = open_rtc(root, &paths);
    if (error != EREAD_POWER_ALARM_OK) {
        (void)close_rtc(&paths);
        return error;
    }
    error = validate_device(&paths);
    char current[64];
    if (error == EREAD_POWER_ALARM_OK) error = read_alarm(&paths, current, sizeof(current));
    if (error == EREAD_POWER_ALARM_OK && !alarm_empty(current))
        error = EREAD_POWER_ALARM_CONFLICT;
    int64_t epoch = 0;
    if (error == EREAD_POWER_ALARM_OK) error = read_epoch(&paths, &epoch);
    if (error == EREAD_POWER_ALARM_OK &&
        (epoch > INT64_MAX - (int64_t)delay_seconds - 1))
        error = EREAD_POWER_ALARM_RANGE;
    if (error != EREAD_POWER_ALARM_OK) {
        (void)close_rtc(&paths);
        return error;
    }

    *alarm = (struct ereaderos_power_alarm){
        .transaction = transaction,
        .root_device = paths.root_stat.st_dev,
        .root_inode = paths.root_stat.st_ino,
        .rtc_device = paths.rtc_stat.st_dev,
        .rtc_inode = paths.rtc_stat.st_ino,
        .delay_seconds = delay_seconds,
        .expected_deadline = epoch + (int64_t)delay_seconds,
        .owned_deadline = -1,
        .state = EREAD_POWER_ALARM_UNCERTAIN
    };

    char relative[32];
    int length = snprintf(relative, sizeof(relative), "+%" PRIu64, delay_seconds);
    if (length < 0 || (size_t)length >= sizeof(relative)) {
        ereaderos_power_alarm_init(alarm);
        (void)close_rtc(&paths);
        return EREAD_POWER_ALARM_RANGE;
    }
    bool attempted = false;
    error = write_alarm(&paths, relative, &attempted);
    if (!attempted) ereaderos_power_alarm_init(alarm);
    if (error == EREAD_POWER_ALARM_OK) {
        error = read_alarm(&paths, current, sizeof(current));
        int64_t deadline = 0;
        if (error == EREAD_POWER_ALARM_OK &&
            !parse_decimal(current, &deadline)) error = EREAD_POWER_ALARM_FORMAT;
        if (error == EREAD_POWER_ALARM_OK &&
            (deadline < alarm->expected_deadline ||
             deadline > alarm->expected_deadline + 1))
            error = EREAD_POWER_ALARM_CONFLICT;
        if (error == EREAD_POWER_ALARM_OK) {
            alarm->owned_deadline = deadline;
            alarm->state = EREAD_POWER_ALARM_ARMED;
        }
    }
    if (!close_rtc(&paths) && error == EREAD_POWER_ALARM_OK)
        error = EREAD_POWER_ALARM_HARDWARE;
    return error;
}

enum ereaderos_power_alarm_error ereaderos_power_alarm_cancel(
    const char *root, uint64_t transaction,
    struct ereaderos_power_alarm *alarm)
{
    if (alarm == NULL || transaction == 0) return EREAD_POWER_ALARM_ARGUMENT;
    if (alarm->state == EREAD_POWER_ALARM_IDLE || alarm->transaction != transaction)
        return EREAD_POWER_ALARM_STALE;
    if (!valid_lease_deadlines(alarm)) return EREAD_POWER_ALARM_FORMAT;

    struct rtc_paths paths;
    enum ereaderos_power_alarm_error error = open_rtc(root, &paths);
    if (error != EREAD_POWER_ALARM_OK) {
        (void)close_rtc(&paths);
        return error;
    }
    if (paths.root_stat.st_dev != alarm->root_device ||
        paths.root_stat.st_ino != alarm->root_inode) error = EREAD_POWER_ALARM_ROOT;
    if (error == EREAD_POWER_ALARM_OK &&
        (paths.rtc_stat.st_dev != alarm->rtc_device ||
         paths.rtc_stat.st_ino != alarm->rtc_inode)) error = EREAD_POWER_ALARM_ROOT;
    if (error == EREAD_POWER_ALARM_OK) error = validate_device(&paths);
    char current[64];
    bool consume_lease = false;
    if (error == EREAD_POWER_ALARM_OK) error = read_alarm(&paths, current, sizeof(current));
    if (error == EREAD_POWER_ALARM_OK && alarm_empty(current)) {
        consume_lease = true;
    } else if (error == EREAD_POWER_ALARM_OK && alarm->state != EREAD_POWER_ALARM_ARMED) {
        error = EREAD_POWER_ALARM_CONFLICT;
    } else if (error == EREAD_POWER_ALARM_OK &&
               !alarm_matches(current, alarm->owned_deadline)) {
        error = EREAD_POWER_ALARM_CONFLICT;
    } else if (error == EREAD_POWER_ALARM_OK) {
        bool attempted = false;
        error = write_alarm(&paths, "0", &attempted);
        if (error == EREAD_POWER_ALARM_OK) {
            error = read_alarm(&paths, current, sizeof(current));
            if (error == EREAD_POWER_ALARM_OK && !alarm_empty(current))
                error = EREAD_POWER_ALARM_CONFLICT;
            if (error == EREAD_POWER_ALARM_OK) consume_lease = true;
        }
    }
    if (!close_rtc(&paths) && error == EREAD_POWER_ALARM_OK)
        error = EREAD_POWER_ALARM_HARDWARE;
    if (error == EREAD_POWER_ALARM_OK && consume_lease)
        ereaderos_power_alarm_init(alarm);
    return error;
}

enum ereaderos_power_alarm_error ereaderos_power_alarm_verify(
    const char *root, uint64_t transaction,
    const struct ereaderos_power_alarm *alarm, uint64_t *remaining_seconds)
{
    if (alarm == NULL || remaining_seconds == NULL || transaction == 0)
        return EREAD_POWER_ALARM_ARGUMENT;
    if (alarm->state == EREAD_POWER_ALARM_IDLE || alarm->transaction != transaction)
        return EREAD_POWER_ALARM_STALE;
    if (alarm->state != EREAD_POWER_ALARM_ARMED)
        return EREAD_POWER_ALARM_CONFLICT;
    if (!valid_lease_deadlines(alarm)) return EREAD_POWER_ALARM_FORMAT;

    struct rtc_paths paths;
    enum ereaderos_power_alarm_error error = open_rtc(root, &paths);
    if (error != EREAD_POWER_ALARM_OK) {
        (void)close_rtc(&paths);
        return error;
    }
    if (paths.root_stat.st_dev != alarm->root_device ||
        paths.root_stat.st_ino != alarm->root_inode ||
        paths.rtc_stat.st_dev != alarm->rtc_device ||
        paths.rtc_stat.st_ino != alarm->rtc_inode)
        error = EREAD_POWER_ALARM_ROOT;
    if (error == EREAD_POWER_ALARM_OK) error = validate_device(&paths);
    char current[64];
    if (error == EREAD_POWER_ALARM_OK) error = read_alarm(&paths, current, sizeof(current));
    int64_t epoch = 0;
    if (error == EREAD_POWER_ALARM_OK) error = read_epoch(&paths, &epoch);
    uint64_t remaining = 0;
    bool exact_alarm = error == EREAD_POWER_ALARM_OK &&
        alarm_matches(current, alarm->owned_deadline);
    if (error == EREAD_POWER_ALARM_OK && !alarm_empty(current) && !exact_alarm)
        error = EREAD_POWER_ALARM_CONFLICT;
    int64_t arm_epoch = alarm->expected_deadline - (int64_t)alarm->delay_seconds;
    if (error == EREAD_POWER_ALARM_OK && epoch < arm_epoch)
        error = EREAD_POWER_ALARM_RANGE;
    if (error == EREAD_POWER_ALARM_OK && epoch >= alarm->owned_deadline)
        error = EREAD_POWER_ALARM_EXPIRED;
    if (error == EREAD_POWER_ALARM_OK && !exact_alarm)
        error = EREAD_POWER_ALARM_CONFLICT;
    if (error == EREAD_POWER_ALARM_OK) {
        remaining = (uint64_t)(alarm->owned_deadline - epoch);
        if (remaining > alarm->delay_seconds + 1)
            error = EREAD_POWER_ALARM_RANGE;
    }
    if (!close_rtc(&paths) && error == EREAD_POWER_ALARM_OK)
        error = EREAD_POWER_ALARM_HARDWARE;
    if (error == EREAD_POWER_ALARM_OK) *remaining_seconds = remaining;
    return error;
}
