/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ereaderos.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

uint64_t ereaderos_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_BOOTTIME, &now);
    return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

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
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t length = strlen(value);
    ssize_t n = write(fd, value, length);
    return close(fd) || n != (ssize_t)length ? -1 : 0;
}

int ereaderos_net_up(const char *interface, const char *address, int prefix)
{
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct ifreq request = {};
    snprintf(request.ifr_name, sizeof request.ifr_name, "%s", interface);
    struct sockaddr_in *in = (struct sockaddr_in *)&request.ifr_addr;
    in->sin_family = AF_INET;
    int result = inet_pton(AF_INET, address, &in->sin_addr) == 1 ? 0 : -1;
    if (!result) result = ioctl(fd, SIOCSIFADDR, &request);
    if (!result) {
        in->sin_addr.s_addr = htonl(prefix ? ~0U << (32 - prefix) : 0);
        result = ioctl(fd, SIOCSIFNETMASK, &request);
    }
    if (!result) result = ioctl(fd, SIOCGIFFLAGS, &request);
    if (!result) {
        request.ifr_flags |= IFF_UP | IFF_RUNNING;
        result = ioctl(fd, SIOCSIFFLAGS, &request);
    }
    close(fd);
    return result;
}

/* ---- config: small key=value file on the user partition ---------------- */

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

int ereaderos_config_set(const char *key, const char *value)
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
    static const char temporary[] = EREADEROS_CONFIG ".new";
    (void)mkdir("/mnt/us/ereaderos", 0755);
    int fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    bool ok = write(fd, out, used) == (ssize_t)used && fsync(fd) == 0;
    if (close(fd) || !ok) return -1;
    return rename(temporary, EREADEROS_CONFIG);
}

/* ---- U-Boot environment (8 KiB, one copy, CRC32 first) ------------------ */

enum { ENV_OFFSET = 0x80000, ENV_SIZE = 0x2000 };
#ifndef EREADEROS_ENV_DEVICE
#define EREADEROS_ENV_DEVICE "/dev/mmcblk1"
#endif
static const char env_device[] = EREADEROS_ENV_DEVICE;

static uint32_t crc32_bytes(const uint8_t *data, size_t length)
{
    uint32_t crc = ~0U;
    while (length--) {
        crc ^= *data++;
        for (int bit = 0; bit < 8; ++bit) crc = crc >> 1 ^ (0xEDB88320U & -(crc & 1U));
    }
    return ~crc;
}

static bool trial_slot(char slot[64])
{
    char line[1024];
    if (ereaderos_read_file("/proc/cmdline", line, sizeof line) <= 0) return false;
    char *found = strstr(line, "ereaderos.trial=");
    if (!found) return false;
    found += sizeof "ereaderos.trial=" - 1;
    size_t n = strcspn(found, " \n");
    if (!n || n >= 64) return false;
    memcpy(slot, found, n);
    slot[n] = 0;
    return true;
}

bool ereaderos_boot_is_trial(void)
{
    char slot[64];
    return trial_slot(slot);
}

/* Applies "name=value" lines (an empty value deletes) to the stored
 * environment and writes it back only when it changed. */
int ereaderos_boot_env_update(const char *assignments)
{
    uint8_t env[ENV_SIZE], next[ENV_SIZE] = {};
    int fd = open(env_device, O_RDWR | O_CLOEXEC | O_SYNC);
    if (fd < 0) return -1;
    int result = -1;
    uint32_t stored;
    if (pread(fd, env, sizeof env, ENV_OFFSET) != (ssize_t)sizeof env) goto done;
    memcpy(&stored, env, 4);
    if (crc32_bytes(env + 4, ENV_SIZE - 4) != stored) goto done;
    size_t used = 4;
    /* Keep every entry that no assignment names, in its stored order. */
    for (size_t at = 4; at < ENV_SIZE && env[at];) {
        const char *entry = (const char *)env + at;
        size_t length = strnlen(entry, ENV_SIZE - at), name = strcspn(entry, "=");
        if (at + length >= ENV_SIZE) goto done;
        bool replaced = false;
        for (const char *line = assignments; *line; line += strcspn(line, "\n") + (line[strcspn(line, "\n")] == '\n'))
            if (!strncmp(line, entry, name + 1)) replaced = true;
        if (!replaced) {
            if (used + length + 1 >= ENV_SIZE) goto done;
            memcpy(next + used, entry, length + 1);
            used += length + 1;
        }
        at += length + 1;
    }
    for (const char *line = assignments; *line;) {
        size_t length = strcspn(line, "\n"), name = strcspn(line, "=");
        if (name < length && name + 1 < length) {
            if (used + length + 1 >= ENV_SIZE) goto done;
            memcpy(next + used, line, length);
            used += length + 1;
        }
        line += length + (line[length] == '\n');
    }
    stored = crc32_bytes(next + 4, ENV_SIZE - 4);
    memcpy(next, &stored, 4);
    result = !memcmp(next, env, sizeof env) ? 0 :
        pwrite(fd, next, sizeof next, ENV_OFFSET) == (ssize_t)sizeof next && !fsync(fd) ? 0 : -1;
done:
    close(fd);
    return result;
}

/* The trial pointed bootcmd back at the previous slot before it booted; a
 * healthy trial points it at itself so the next boot keeps it. */
int ereaderos_boot_confirm(void)
{
    char slot[64], line[96];
    if (!trial_slot(slot)) return -1;
    snprintf(line, sizeof line, "bootcmd=run %s\n", slot);
    return ereaderos_boot_env_update(line);
}

/* ---- apps ---------------------------------------------------------------- */

int ereaderos_app_run(const char *program, const char *argument)
{
    pid_t pid = fork();
    if (pid < 0) return 125;
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        signal(SIGCHLD, SIG_DFL);
        execl(program, program, argument, (char *)NULL);
        _exit(127);
    }
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) return 125;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

int ereaderos_request(const char *request, char *reply, size_t size)
{
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    memcpy(address.sun_path, EREADEROS_CONTROL, sizeof EREADEROS_CONTROL);
    if (fd < 0 || connect(fd, (struct sockaddr *)&address, sizeof address)) {
        if (fd >= 0) close(fd);
        return -1;
    }
    size_t length = strlen(request);
    ssize_t n = write(fd, request, length) == (ssize_t)length ? read(fd, reply, size - 1) : -1;
    close(fd);
    if (n <= 0) return -1;
    reply[n] = 0;
    return 0;
}
