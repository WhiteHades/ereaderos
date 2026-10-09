#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if __STDC_VERSION__ < 202311L
#error "Final C23 is required"
#endif
#if !defined(DEADLINE_TEST_BUILD) && (!defined(__arm__) || !defined(__ARM_EABI__))
#error "The production syscall constants require ARM EABI"
#endif
static_assert(sizeof(pid_t) == 4, "32-bit pid ABI required");
enum { PIDFD_OPEN_ARM = 434, PIDFD_SEND_SIGNAL_ARM = 424, BUDGET_MS = 120000 };
static const char ready_line[] = "EREADEROS_RECOVERY_DEADLINE_READY\n";

static bool decimal(const char *s, uint64_t *out)
{
    if (!s || !*s || (s[0] == '0' && s[1])) return false;
    uint64_t n = 0;
    for (size_t i = 0; s[i]; ++i) {
        if (i >= 20 || s[i] < '0' || s[i] > '9') return false;
        unsigned digit = (unsigned)(s[i] - '0');
        if (n > (UINT64_MAX - digit) / 10) return false;
        n = n * 10 + digit;
    }
    *out = n;
    return true;
}

static size_t format_decimal(uint64_t n, char out[21])
{
    char reverse[20];
    size_t len = 0;
    do { reverse[len++] = (char)('0' + n % 10); n /= 10; } while (n);
    for (size_t i = 0; i < len; ++i) out[i] = reverse[len - i - 1];
    out[len] = 0;
    return len;
}

static bool log_bytes(int fd, const char *s, size_t len)
{
    for (unsigned calls = 0; len && calls < 128; ++calls) {
        ssize_t n = write(fd, s, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || (size_t)n > len) return false;
        s += (size_t)n;
        len -= (size_t)n;
    }
    return len == 0;
}

static int refuse(void)
{
    static const char line[] = "EREADEROS_RECOVERY_DEADLINE_REFUSED\n";
    (void)log_bytes(STDERR_FILENO, line, sizeof line - 1);
    return 1;
}

static bool monotonic_ms(uint64_t *out)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) || t.tv_sec < 0 ||
        t.tv_nsec < 0 || t.tv_nsec >= 1000000000L) return false;
    uint64_t secs = (uint64_t)t.tv_sec;
    uint64_t fraction = (uint64_t)t.tv_nsec / 1000000;
    if (secs > (UINT64_MAX - fraction) / 1000) return false;
    *out = secs * 1000 + fraction;
    return true;
}

static bool remaining(uint64_t deadline, uint64_t now)
{
    return deadline > now && deadline - now <= BUDGET_MS;
}

static bool proc_path(pid_t pid, const char *suffix, char out[64])
{
    char digits[21];
    size_t n = format_decimal((uint64_t)pid, digits);
    size_t tail = strlen(suffix);
    if (6 + n + tail >= 64) return false;
    memcpy(out, "/proc/", 6);
    memcpy(out + 6, digits, n);
    memcpy(out + 6 + n, suffix, tail + 1);
    return true;
}

/* Read to EOF, including a one-byte overflow discriminator. Short reads and
 * EINTR are accepted; finite buffers and call limits refuse incomplete input. */
static bool read_complete(const char *path, char *buf, size_t cap, size_t *len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t used = 0;
    bool complete = false;
    for (size_t calls = 0; calls < cap + 64; ++calls) {
        char extra;
        size_t room = cap - used;
        ssize_t n = read(fd, room ? buf + used : &extra, room ? room : 1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) break;
        if (n == 0) { complete = true; break; }
        if (!room || (size_t)n > room) break;
        used += (size_t)n;
    }
    int closed = close(fd);
    if (!complete || closed || !used) return false;
    *len = used;
    return true;
}

static bool stat_identity(pid_t pid, uint64_t ticks)
{
    char path[64], buf[4097];
    size_t len;
    if (!proc_path(pid, "/stat", path) ||
        !read_complete(path, buf, sizeof buf - 1, &len) ||
        memchr(buf, 0, len) || buf[len - 1] != '\n') return false;
    buf[len] = 0;
    char *space = strchr(buf, ' ');
    if (!space || space[1] != '(') return false;
    *space = 0;
    uint64_t stat_pid;
    if (!decimal(buf, &stat_pid) || stat_pid != (uint64_t)pid) return false;
    /* comm may contain spaces, newlines and closing parentheses (session.c). */
    char *end = strrchr(space + 2, ')');
    if (!end || end[1] != ' ' || !end[2] || end[3] != ' ' ||
        end[2] == 'Z' || end[2] == 'X' || end[2] == 'x') return false;
    const char *states = "RSDTtWKIP";
    if (!strchr(states, end[2])) return false;
    char *p = end + 4;
    for (unsigned field = 4; field <= 22; ++field) {
        char *start = p;
        while (*p && *p != ' ' && *p != '\n') ++p;
        if (p == start) return false;
        char separator = *p;
        *p = 0;
        if (field == 22) {
            uint64_t got;
            return decimal(start, &got) && got == ticks && separator == ' ';
        }
        if (separator != ' ') return false;
        ++p;
    }
    return false;
}

static bool root_credentials(pid_t pid)
{
    char path[64], buf[8193];
    size_t len;
    if (!proc_path(pid, "/status", path) ||
        !read_complete(path, buf, sizeof buf - 1, &len) ||
        memchr(buf, 0, len) || buf[len - 1] != '\n') return false;
    buf[len] = 0;
    unsigned matches = 0;
    for (char *line = buf; *line;) {
        char *end = strchr(line, '\n');
        if (!end) return false;
        *end = 0;
        if (!strncmp(line, "Uid:", 4)) {
            ++matches;
            char *p = line + 4;
            for (unsigned i = 0; i < 4; ++i) {
                if (*p != ' ' && *p != '\t') return false;
                while (*p == ' ' || *p == '\t') ++p;
                if (*p++ != '0') return false;
            }
            while (*p == ' ' || *p == '\t') ++p;
            if (*p) return false;
        }
        line = end + 1;
    }
    return matches == 1;
}

static bool feeder_identity(pid_t pid, uint64_t ticks)
{
    static const char argv[] = "/bin/busybox\0watchdog\0-F\0-T8\0-t1\0/dev/watchdog0";
    char path[64], buf[256];
    size_t len;
    if (!stat_identity(pid, ticks) || !root_credentials(pid) ||
        !proc_path(pid, "/cmdline", path) ||
        !read_complete(path, buf, sizeof buf, &len) ||
        len != sizeof argv || memcmp(buf, argv, sizeof argv)) return false;
    if (!proc_path(pid, "/exe", path)) return false;
    ssize_t n = readlink(path, buf, sizeof buf);
    static const char exe[] = "/bin/busybox";
    if (n != (ssize_t)(sizeof exe - 1) || memcmp(buf, exe, sizeof exe - 1)) return false;
    struct stat dev, held;
    if (stat("/dev/watchdog0", &dev) || !S_ISCHR(dev.st_mode) ||
        !proc_path(pid, "/fd/3", path) || stat(path, &held) ||
        !S_ISCHR(held.st_mode) || held.st_rdev != dev.st_rdev) return false;
    return true;
}

static int recover(int pidfd)
{
    /* Never substitute kill(numeric_pid). Reboot is requested even on ESRCH. */
    (void)syscall(PIDFD_SEND_SIGNAL_ARM, pidfd, SIGKILL, (void *)0, 0U);
    (void)reboot(RB_AUTOBOOT);
    static const char failed[] = "EREADEROS_RECOVERY_DEADLINE_REBOOT_RETURNED\n";
    (void)log_bytes(STDERR_FILENO, failed, sizeof failed - 1);
    (void)close(pidfd);
    return 1;
}

static void log_expiry(uint64_t now, uint64_t deadline)
{
    static const char prefix[] = "EREADEROS_RECOVERY_DEADLINE_EXPIRED:";
    static const char separator[] = ":ABSOLUTE:";
    char line[96];
    static_assert(sizeof prefix - 1 + 20 + sizeof separator - 1 + 20 + 1 <= sizeof line,
                  "Expiry log must fit two uint64 values");
    size_t len = sizeof prefix - 1;
    memcpy(line, prefix, len);
    len += format_decimal(now, line + len);
    memcpy(line + len, separator, sizeof separator - 1);
    len += sizeof separator - 1;
    len += format_decimal(deadline, line + len);
    line[len++] = '\n';
    (void)log_bytes(STDERR_FILENO, line, len);
}

static int wait_deadline(int pidfd, uint64_t deadline)
{
    for (;;) {
        uint64_t now;
        if (!monotonic_ms(&now)) return recover(pidfd);
        if (now >= deadline) {
            log_expiry(now, deadline);
            return recover(pidfd);
        }
        if (deadline - now > BUDGET_MS) return recover(pidfd);
        struct pollfd p = { .fd = pidfd, .events = POLLIN, .revents = 0 };
        int result = poll(&p, 1, (int)(deadline - now));
        if (result < 0 && errno == EINTR) continue;
        if (result < 0 || result > 0 || p.revents) return recover(pidfd);
    }
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--deadline")) {
        uint64_t now;
        if (!monotonic_ms(&now) || now > UINT64_MAX - BUDGET_MS) return refuse();
        char digits[22];
        size_t len = format_decimal(now + BUDGET_MS, digits);
        digits[len++] = '\n';
        return log_bytes(STDOUT_FILENO, digits, len) ? 0 : 1;
    }
    uint64_t pid_number, ticks, deadline, now;
    if (argc != 4 || getuid() != 0 || geteuid() != 0 ||
        !decimal(argv[1], &pid_number) || pid_number <= 1 || pid_number > INT_MAX ||
        pid_number == (uint64_t)getpid() || !decimal(argv[2], &ticks) || !ticks ||
        !decimal(argv[3], &deadline) || !monotonic_ms(&now) ||
        !remaining(deadline, now)) return refuse();
    pid_t pid = (pid_t)pid_number;
    if (!feeder_identity(pid, ticks)) return refuse();
    long opened = syscall(PIDFD_OPEN_ARM, pid, 0U);
    if (opened < 0 || opened > INT_MAX) return refuse();
    int pidfd = (int)opened;
    struct pollfd p = { .fd = pidfd, .events = POLLIN, .revents = 0 };
    bool accepted = feeder_identity(pid, ticks) && poll(&p, 1, 0) == 0 &&
                    p.revents == 0 && feeder_identity(pid, ticks) &&
                    monotonic_ms(&now) && remaining(deadline, now);
    if (!accepted || !log_bytes(STDOUT_FILENO, ready_line, sizeof ready_line - 1)) {
        (void)close(pidfd);
        return refuse();
    }
    /* No pathname operations occur below this point. */
    return wait_deadline(pidfd, deadline);
}
