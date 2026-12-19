/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ereaderos.h"
#include "ereaderos-crcmemo.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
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

/* The touch panel's event node, found by the name the device gives it. */
int ereaderos_touch_open(int flags)
{
    for (int i = 0; i < 8; ++i) {
        char path[24], name[64] = "";
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, flags | O_CLOEXEC);
        if (fd < 0) continue;
        if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) >= 0 && strstr(name, ereaderos_device()->touch)) return fd;
        close(fd);
    }
    return -1;
}

/* Reading apps stay warm. One that leaves for Home leaves its pid in EREADEROS_LEFT, and the shell shows
 * Home at once while the app, drawing nothing more, saves and stops itself: it keeps its memory and its
 * open book at no processor cost, and the next opening of the same program resumes it with the book asked
 * for. One warm app at most: another program, a helper that changes the books, a restart of the shell or
 * a power-down ends it, and the kernel may take it back when memory runs short. */
/* The warm app: its pid and start time (together an identity no later process can take), whether its
 * stop was seen, its program, and the book it opened hidden, if it did. EREADEROS_WARM holds "pid start". */
static struct { pid_t pid; unsigned long long since; bool stopped; char exec[256], file[4096]; } warm;

/* A process's state letter and start time (field 22 of its stat); 0 when it is gone. */
char ereaderos_process(pid_t pid, unsigned long long *since)
{
    char path[32], stat[512], *at;
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    if (pid <= 1 || ereaderos_read_file(path, stat, sizeof stat) <= 0 || !(at = strrchr(stat, ')')) || at[1] != ' ') return 0;
    char *field = at + 2; /* the state, field 3 */
    for (int n = 3; n < 22 && field; ++n) field = strchr(field, ' '), field = field ? field + 1 : nullptr;
    *since = field ? strtoull(field, nullptr, 10) : 0;
    return at[2];
}

static void warm_keep(pid_t pid, const char *exec, const char *file)
{
    char text[48];
    warm = (typeof(warm)){ .pid = pid };
    (void)ereaderos_process(pid, &warm.since);
    snprintf(warm.exec, sizeof warm.exec, "%s", exec);
    snprintf(warm.file, sizeof warm.file, "%s", file);
    snprintf(text, sizeof text, "%d %llu", (int)pid, warm.since);
    (void)ereaderos_write_file(EREADEROS_WARM, text);
}

/* Ended by force: reaped within 2 s, else later by the shell's reaper (it may hang in storage). */
static void reap_killed(pid_t pid)
{
    struct timespec pause = { 0, 10000000 };
    kill(pid, SIGKILL);
    for (int waited = 0; waited < 200 && waitpid(pid, NULL, WNOHANG) == 0; ++waited) nanosleep(&pause, NULL);
}

/* The warm app done leaving or opening hidden: true once it stopped itself, false when it is gone. A stop is
 * reported once. One that has not stopped within 20 s (a hidden dialog, a fault) is ended: nobody waits on it.
 * Only this process's own warm app is looked at; the marker of another's is left for ereaderos_warm_end. */
static bool warm_ready(void)
{
    struct timespec pause = { 0, 10000000 };
    int status;
    if (!warm.pid) return false;
    for (int waited = 0; warm.pid && !warm.stopped; ++waited) {
        pid_t got = waitpid(warm.pid, &status, WUNTRACED | WNOHANG);
        if (got == warm.pid) { if (WIFSTOPPED(status)) warm.stopped = true; else warm.pid = 0; }
        else if (got < 0 && errno != EINTR) warm.pid = 0;
        else if (waited == 2000) reap_killed(warm.pid), warm.pid = 0;
        else nanosleep(&pause, NULL);
    }
    if (warm.pid && waitpid(warm.pid, &status, WNOHANG) == warm.pid) warm.pid = 0; /* taken back */
    if (!warm.pid) (void)unlink(EREADEROS_WARM);
    return warm.pid != 0;
}

/* Tells a resumed app to look at EREADEROS_OPEN: a press of F6 into EREADEROS_WAKE, a pipe the app reads
 * as one more input device, so it works on every Kindle whatever keys its touch panel declares. False when
 * nobody reads the pipe: that app cannot be resumed. */
static bool wake(void)
{
    int fd = open(EREADEROS_WAKE, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    struct input_event e[] = { { .type = EV_KEY, .code = KEY_F6, .value = 1 }, { .type = EV_SYN, .code = SYN_REPORT },
                               { .type = EV_KEY, .code = KEY_F6, .value = 0 }, { .type = EV_SYN, .code = SYN_REPORT } };
    bool told = fd >= 0 && write(fd, e, sizeof e) == (ssize_t)sizeof e;
    if (fd >= 0) close(fd);
    return told;
}

/* Only a warm app, stopped, is ended: a pid left by another shell is ended only while it names the same
 * process, and is given a second to finish leaving. It is asked to close, so it saves what only closing
 * saves (KOReader's layout of the book, which makes the next opening fast); after 3 s it is ended by force. */
void (*ereaderos_warm_tick)(void); /* the daemon's watchdog, kept fed while a reader finishes */
void ereaderos_warm_end(void)
{
    struct timespec pause = { 0, 50000000 };
    char text[48];
    unsigned long long since = 0, now = 0;
    bool mine = warm_ready();
    pid_t pid = mine ? warm.pid : 0;
    if (mine) since = warm.since;
    else if (ereaderos_read_file(EREADEROS_WARM, text, sizeof text) <= 0 || sscanf(text, "%d %llu", &pid, &since) != 2) pid = 0;
    /* One another shell left may still be saving: five tries, 2 s apart, so 12 s before it is taken as stuck. */
    for (int waited = 0; !mine && pid && ereaderos_process(pid, &now) && now == since && ereaderos_process(pid, &now) != 'T' && waited < 240; ++waited) {
        if (ereaderos_warm_tick) ereaderos_warm_tick();
        nanosleep(&pause, NULL);
    }
    if (pid && ereaderos_process(pid, &now) == 'T' && now == since) {
        (void)ereaderos_write_file(EREADEROS_OPEN, ":close");
        bool told = wake();
        kill(pid, SIGCONT);
        for (int waited = 0; told && waited < 60; ++waited) {
            if (ereaderos_warm_tick) ereaderos_warm_tick();
            if (mine ? waitpid(pid, NULL, WNOHANG) == pid : !ereaderos_process(pid, &now) || now != since) { pid = 0; break; } /* its start time, not a reused pid */
            nanosleep(&pause, NULL);
        }
        if (pid && mine) reap_killed(pid);
        else if (pid && ereaderos_process(pid, &now) && now == since) kill(pid, SIGKILL);
        (void)unlink(EREADEROS_OPEN); /* a request no reader took is no request for the next one */
    }
    warm.pid = 0;
    (void)unlink(EREADEROS_WARM);
}

static int wait_app(pid_t pid, const char *exec);

/* Apps get the XDG base directories on the user partition, as any Linux app
 * expects, then own the screen and input until they exit. */
static pid_t spawn(char *const argv[], bool warmable, bool hidden)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (warmable) setenv("EREADEROS_WARM", "1", 1);
        if (hidden) setenv("EREADEROS_PREWARM", "1", 1), (void)setpriority(PRIO_PROCESS, 0, 19);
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
    return pid;
}

static int run(char *const argv[], bool warmable)
{
    pid_t pid = spawn(argv, warmable, false);
    return pid < 0 ? 125 : wait_app(pid, argv[0]);
}

/* The book being read, opened hidden at the lowest priority in an app that declares it can be: it draws
 * nothing, and once the book is ready it stops itself as a warm app does. The first opening resumes it. */
void ereaderos_app_prewarm(char *const argv[], const char *file)
{
    if (warm.pid) return;
    (void)unlink(EREADEROS_OPEN); /* a hidden opening waits for a request made to it */
    pid_t pid = spawn(argv, true, true);
    if (pid > 0) warm_keep(pid, argv[0], file);
}

/* The app said it left for Home: it saves and stops itself next, out of the shell's way. */
static bool left_home(pid_t pid, const char *exec)
{
    char left[16];
    if (ereaderos_read_file(EREADEROS_LEFT, left, sizeof left) <= 0 || atoi(left) != pid) return false;
    (void)unlink(EREADEROS_LEFT);
    warm_keep(pid, exec, "");
    return true;
}

/* Until the app ends (its pidfd) or says it left for Home (EREADEROS_LEFT written: an inotify wake). The
 * marker is read once the watch is armed, so one written before is not missed; without a watch, every
 * 100 ms; without a pidfd, waitpid decides. */
static int wait_app(pid_t pid, const char *exec)
{
    int status, ended = (int)syscall(434 /* pidfd_open */, pid, 0), told = inotify_init1(IN_CLOEXEC);
    if (told >= 0 && inotify_add_watch(told, EREADEROS_RUN, IN_CLOSE_WRITE | IN_MOVED_TO) < 0) close(told), told = -1;
    bool asked = false;
    for (bool gone = false; !gone;) {
        /* Locked at a wake, or LocalSend asking: the reader steps aside to Home without drawing; for the lock any other
         * app ends, and the question waits for it. */
        bool reader = strstr(exec, "ereaderos-reader"), locked = !access(EREADEROS_LOCKED, F_OK);
        if (!asked && (locked || (reader && !access(EREADEROS_RUN "/localsend-ask", F_OK)))) {
            asked = true;
            if (!reader || ereaderos_write_file(EREADEROS_OPEN, ":home") || !wake()) (void)kill(pid, SIGTERM);
        }
        if (left_home(pid, exec)) {
            if (ended >= 0) close(ended);
            if (told >= 0) close(told);
            return 88; /* Home */
        }
        struct pollfd p[] = { { ended, POLLIN, 0 }, { told, POLLIN, 0 } };
        int ready = poll(p, 2, told >= 0 && ended >= 0 ? -1 : 100);
        if (ready < 0 && errno != EINTR) break;
        if (ready > 0 && p[1].revents) { alignas(struct inotify_event) char events[512]; (void)!read(told, events, sizeof events); }
        gone = p[0].revents || (ended < 0 && waitpid(pid, &status, WNOHANG) == pid);
        if (gone && ended < 0) goto done;
    }
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) { status = 125 << 8; break; }
done:
    if (ended >= 0) close(ended);
    if (told >= 0) close(told);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

/* A helper changes what a warm app holds in memory: it ends first, having saved when it stopped. */
int ereaderos_app_run(char *const argv[])
{
    ereaderos_warm_end();
    return run(argv, false);
}

/* An app opened by the reader: the warm one when it is the same program and a book is asked for, else a new
 * one (without a book the app opens as it is set to, not on the page it left). 85 asks for a restart. */
int ereaderos_app_open(char *const argv[], const char *file)
{
    int status;
    if (warm.pid && !warm.stopped && *warm.file && file && strcmp(file, warm.file)) /* another book: the hidden opening is not worth its wait */
        reap_killed(warm.pid), warm.pid = 0, (void)unlink(EREADEROS_WARM);
    if (warm.pid && !warm.stopped) (void)setpriority(PRIO_PROCESS, (id_t)warm.pid, 0); /* still opening hidden: it is awaited now */
    /* A reader still saving its layout on the way out stops saving: it is waited for now, not in a minute. */
    bool hurried = warm.pid && !warm.stopped && !ereaderos_write_file(EREADEROS_RUN "/hurry", "");
    bool ready = warm_ready();
    if (hurried) (void)unlink(EREADEROS_RUN "/hurry");
    if (ready && (strcmp(warm.exec, argv[0]) || !file || !*file)) ereaderos_warm_end();
    pid_t pid = warm.pid;
    if (pid) {
        warm.pid = 0;
        (void)unlink(EREADEROS_WARM);
        (void)ereaderos_write_file(EREADEROS_OPEN, file);
        if (wake()) kill(pid, SIGCONT);
        else reap_killed(pid), pid = 0, (void)unlink(EREADEROS_OPEN); /* it cannot hear: a fresh start, with no request left */
    }
    status = pid ? wait_app(pid, argv[0]) : run(argv, true);
    while (status == 85) status = run(argv, true);
    return status;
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

/* The local end is an address the kernel picks (autobind): no file to leave behind when a process ends. */
int ereaderos_wpa_open(void)
{
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un local = { .sun_family = AF_UNIX }, peer = { .sun_family = AF_UNIX };
    memcpy(peer.sun_path, EREADEROS_WPA, sizeof EREADEROS_WPA);
    if (fd >= 0 && !bind(fd, (struct sockaddr *)&local, sizeof local.sun_family) && !connect(fd, (struct sockaddr *)&peer, sizeof peer))
        return fd;
    if (fd >= 0) close(fd);
    return -1;
}

ssize_t ereaderos_wpa(const char *command, char *reply, size_t size)
{
    int fd = ereaderos_wpa_open();
    if (fd < 0) return -1;
    struct timeval limit = { 10, 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    ssize_t n = -1;
    if (send(fd, command, strlen(command), 0) >= 0)
        while ((n = recv(fd, reply, size - 1, 0)) > 0 && reply[0] == '<') {}
    close(fd);
    if (n < 0) return -1;
    reply[n] = '\0';
    return n;
}


/* After a start, the reader's memo of book checksums is read whole again for the books an earlier boot
 * remembered, at the lowest CPU and disk priority, so a book switch after a boot is fast again and a book
 * rewritten outside this boot is never trusted (ereaderos-crcmemo.h). Once per process; a grandchild that
 * init reaps, so the caller waits on nothing. */
#ifndef SYS_close_range
#define SYS_close_range 436 /* the same on every architecture; older headers lack the name */
#endif
void ereaderos_memo_verify(const char *dir)
{
    static bool done;
    if (done) return;
    done = true;
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {
            (void)syscall(SYS_close_range, 3, ~0U, 0); /* nothing of its parent's: a grabbed touch panel kept open here would starve the reader */
            (void)setpriority(PRIO_PROCESS, 0, 19);
            (void)syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, 0, 3 << 13 /* IOPRIO_CLASS_IDLE */);
            crc_memo_verify(dir);
        }
        _exit(0);
    }
    if (pid > 0) (void)waitpid(pid, nullptr, 0);
}
