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
#include <sys/syscall.h>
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

/* glibc 2.20 has no getrandom(); up to 256 bytes come whole from the kernel. */
void ereaderos_random(void *out, size_t size)
{
    (void)syscall(SYS_getrandom, out, size, 0);
}

uint64_t ereaderos_device_id(void)
{
    static uint64_t id;
    char serial[64] = "";
    if (id) return id;
    (void)ereaderos_read_file("/sys/devices/soc0/serial_number", serial, sizeof serial);
    id = 0xcbf29ce484222325ULL;
    for (const char *c = serial; *c > ' '; ++c) id = (id ^ (uint8_t)*c) * 0x100000001b3ULL;
    return id;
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

/* ---- U-Boot environment (8 KiB, one copy, CRC32 first) ------------------ */

enum { ENV_OFFSET = 0x80000, ENV_SIZE = 0x2000 };
#ifndef EREADEROS_ENV_DEVICE
#define EREADEROS_ENV_DEVICE "/dev/mmcblk1"
#endif
static const char env_device[] = EREADEROS_ENV_DEVICE;

uint32_t ereaderos_crc32(const void *bytes, size_t length)
{
    const uint8_t *data = bytes;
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

/* Reads one field of IDME, the factory data, without writing it: entries of a
 * 16-byte name, then size, export flag and permissions, then the value. */
int ereaderos_idme_get(const char *name, char *value, size_t size)
{
    uint8_t data[4096];
    int fd = open("/dev/mmcblk1boot1", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = pread(fd, data, sizeof data, 0);
    close(fd);
    for (size_t at = 16; n > 0 && at + 28 < (size_t)n;) {
        uint32_t length;
        memcpy(&length, data + at + 16, 4);
        if (!data[at] || length > (size_t)n - at - 28) break;
        if (!strncmp((const char *)data + at, name, 16)) {
            snprintf(value, size, "%.*s", (int)strnlen((const char *)data + at + 28, length), (const char *)data + at + 28);
            return 0;
        }
        at += 28 + length;
    }
    return -1;
}

ssize_t ereaderos_boot_env_read(char *text, size_t size)
{
    uint8_t env[ENV_SIZE];
    uint32_t stored;
    int fd = open(env_device, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    bool ok = pread(fd, env, sizeof env, ENV_OFFSET) == (ssize_t)sizeof env;
    close(fd);
    memcpy(&stored, env, 4);
    if (!ok || ereaderos_crc32(env + 4, ENV_SIZE - 4) != stored) return -1;
    size_t used = 0;
    for (size_t at = 4; at < ENV_SIZE && env[at];) {
        size_t length = strnlen((const char *)env + at, ENV_SIZE - at);
        if (used + length + 2 > size) return -1;
        memcpy(text + used, env + at, length);
        used += length;
        text[used++] = '\n';
        at += length + 1;
    }
    if (size) text[used] = '\0';
    return (ssize_t)used;
}

/* Copies the value of one variable of the stored environment; 0 when found. */
int ereaderos_boot_env_get(const char *name, char *value, size_t size)
{
    char text[ENV_SIZE];
    size_t n = strlen(name);
    if (ereaderos_boot_env_read(text, sizeof text) < 0) return -1;
    for (char *line = text; *line; line += strcspn(line, "\n") + 1)
        if (!strncmp(line, name, n) && line[n] == '=') {
            snprintf(value, size, "%.*s", (int)(strcspn(line, "\n") - n - 1), line + n + 1);
            return 0;
        }
    return -1;
}

/* Applies "name=value" lines (an empty value deletes) to the stored
 * environment and writes it back only when it changed. */
int ereaderos_boot_env_update(const char *assignments, bool create)
{
    uint8_t env[ENV_SIZE], next[ENV_SIZE] = {};
    int fd = open(env_device, O_RDWR | O_CLOEXEC | O_SYNC);
    if (fd < 0) return -1;
    int result = -1;
    uint32_t stored;
    if (pread(fd, env, sizeof env, ENV_OFFSET) != (ssize_t)sizeof env) goto done;
    memcpy(&stored, env, 4);
    /* No saved environment yet (a Kindle as it left the factory): only a
     * caller that supplies the whole environment may start one. */
    if (ereaderos_crc32(env + 4, ENV_SIZE - 4) != stored) {
        if (!create) goto done;
        memset(env, 0, sizeof env);
    }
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
    stored = ereaderos_crc32(next + 4, ENV_SIZE - 4);
    memcpy(next, &stored, 4);
    result = !memcmp(next, env, sizeof env) ? 0 :
        pwrite(fd, next, sizeof next, ENV_OFFSET) == (ssize_t)sizeof next && !fsync(fd) ? 0 : -1;
done:
    close(fd);
    return result;
}

/* The trial pointed bootcmd back at the previous slot before it booted; a
 * healthy trial points it at itself so the next boot keeps it. A system that
 * could not get a file it needs (ereaderos-boot leaves EREADEROS_INCOMPLETE)
 * never does, whoever asks. */
int ereaderos_boot_confirm(void)
{
    char slot[64], line[96];
    if (!trial_slot(slot) || !access(EREADEROS_INCOMPLETE, F_OK)) return -1;
    snprintf(line, sizeof line, "bootcmd=run %s\nereaderos_trying=\n", slot);
    return ereaderos_boot_env_update(line, false);
}

/* ---- apps ---------------------------------------------------------------- */

/* Apps get the XDG base directories on the user partition, as any Linux app
 * expects, then own the screen and input until they exit. */
int ereaderos_app_run(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) return 125;
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        signal(SIGCHLD, SIG_DFL);
        setenv("HOME", "/mnt/us", 0);
        setenv("XDG_CONFIG_HOME", "/mnt/us/.config", 0);
        setenv("XDG_DATA_HOME", "/mnt/us/.local/share", 0);
        setenv("XDG_CACHE_HOME", "/mnt/us/.cache", 0);
        setenv("XDG_DATA_DIRS", "/usr/share", 0);
        execvp(argv[0], argv);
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

int ereaderos_wpa_open(const char *tag)
{
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un local = { .sun_family = AF_UNIX }, peer = { .sun_family = AF_UNIX };
    snprintf(local.sun_path, sizeof local.sun_path, EREADEROS_RUN "/wpa-%s-%d", tag, getpid());
    memcpy(peer.sun_path, EREADEROS_WPA, sizeof EREADEROS_WPA);
    (void)unlink(local.sun_path);
    if (fd >= 0 && !bind(fd, (struct sockaddr *)&local, sizeof local) && !connect(fd, (struct sockaddr *)&peer, sizeof peer))
        return fd;
    if (fd >= 0) close(fd);
    (void)unlink(local.sun_path);
    return -1;
}

ssize_t ereaderos_wpa(const char *command, char *reply, size_t size)
{
    int fd = ereaderos_wpa_open("cmd");
    if (fd < 0) return -1;
    struct timeval limit = { 10, 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    ssize_t n = -1;
    if (send(fd, command, strlen(command), 0) >= 0)
        while ((n = recv(fd, reply, size - 1, 0)) > 0 && reply[0] == '<') {}
    struct sockaddr_un local;
    socklen_t length = sizeof local;
    if (!getsockname(fd, (struct sockaddr *)&local, &length)) (void)unlink(local.sun_path);
    close(fd);
    if (n < 0) return -1;
    reply[n] = '\0';
    return n;
}

