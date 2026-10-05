/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "ereaderos-power-kernel.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

void ereaderos_power_kernel_init(struct ereaderos_power_kernel *kernel)
{
    if (kernel) *kernel = (struct ereaderos_power_kernel){.directory_fd = -1};
}

static ssize_t read_value(int directory, const char *name, char *out, size_t size)
{
    int fd = openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    ssize_t n = read(fd, out, size);
    int closed = close(fd);
    return closed == 0 ? n : -1;
}

static bool supports_mem(const char *text, size_t length)
{
    for (size_t i = 0; i < length;) {
        while (i < length && (text[i] == ' ' || text[i] == '\n' || text[i] == '\t')) ++i;
        size_t start = i;
        while (i < length && text[i] != ' ' && text[i] != '\n' && text[i] != '\t') ++i;
        if (i - start == 3 && memcmp(text + start, "mem", 3) == 0) return true;
    }
    return false;
}

enum ereaderos_power_kernel_error ereaderos_power_kernel_capture(
    const char *root, uint64_t transaction, struct ereaderos_power_kernel *kernel)
{
    if (!kernel || !transaction) return EREAD_KERNEL_ARGUMENT;
    if (kernel->transaction || kernel->directory_fd != -1) return EREAD_KERNEL_BUSY;
    int parent = open(root ? root : "/sys", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (parent < 0) return EREAD_KERNEL_IO;
    int directory = openat(parent, "power", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (close(parent) != 0) {
        if (directory >= 0) (void)close(directory);
        return EREAD_KERNEL_IO;
    }
    if (directory < 0) return EREAD_KERNEL_IO;
    char text[64];
    enum ereaderos_power_kernel_error error = EREAD_KERNEL_IO;
    ssize_t n = read_value(directory, "state", text, sizeof text);
    if (n <= 0) goto failed;
    error = EREAD_KERNEL_FORMAT;
    if ((size_t)n == sizeof text || text[n - 1] != '\n') goto failed;
    error = EREAD_KERNEL_UNSUPPORTED;
    if (!supports_mem(text, (size_t)n)) goto failed;
    error = EREAD_KERNEL_IO;
    n = read_value(directory, "wakeup_count", text, sizeof text);
    if (n <= 0) goto failed;
    error = EREAD_KERNEL_FORMAT;
    if (n < 2 || n > 11 || text[n - 1] != '\n') goto failed;
    uint32_t count = 0;
    for (ssize_t i = 0; i < n - 1; ++i) {
        if (text[i] < '0' || text[i] > '9') goto failed;
        unsigned int digit = (unsigned int)(text[i] - '0');
        if (count > (UINT32_MAX - digit) / 10) goto failed;
        count = count * 10 + digit;
    }
    *kernel = (struct ereaderos_power_kernel){transaction, count, directory};
    return EREAD_KERNEL_OK;
failed:
    (void)close(directory);
    return error;
}

static bool write_value(int directory, const char *name, const char *text, size_t length)
{
    int fd = openat(directory, name, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    /* Sysfs commands are single writes. Never retry a partial/interrupted
     * command, since its side effects may already have occurred. */
    ssize_t n = write(fd, text, length);
    int closed = close(fd);
    return n == (ssize_t)length && closed == 0;
}

enum ereaderos_power_kernel_error ereaderos_power_kernel_cancel(
    uint64_t transaction, struct ereaderos_power_kernel *kernel)
{
    if (!kernel || !transaction) return EREAD_KERNEL_ARGUMENT;
    if (kernel->transaction != transaction || kernel->directory_fd < 0) return EREAD_KERNEL_STALE;
    int result = close(kernel->directory_fd);
    ereaderos_power_kernel_init(kernel);
    return result == 0 ? EREAD_KERNEL_OK : EREAD_KERNEL_IO;
}

enum ereaderos_power_kernel_error ereaderos_power_kernel_enter(
    uint64_t transaction, struct ereaderos_power_kernel *kernel)
{
    if (!kernel || !transaction) return EREAD_KERNEL_ARGUMENT;
    if (kernel->transaction != transaction || kernel->directory_fd < 0) return EREAD_KERNEL_STALE;
    char count[12];
    int length = snprintf(count, sizeof count, "%u\n", (unsigned int)kernel->wake_count);
    static_assert(sizeof(unsigned int) == sizeof(uint32_t));
    bool done = length > 0 && (size_t)length < sizeof count &&
        write_value(kernel->directory_fd, "wakeup_count", count, (size_t)length) &&
        write_value(kernel->directory_fd, "state", "mem\n", 4);
    enum ereaderos_power_kernel_error released = ereaderos_power_kernel_cancel(transaction, kernel);
    return done && released == EREAD_KERNEL_OK ? EREAD_KERNEL_OK : EREAD_KERNEL_IO;
}
