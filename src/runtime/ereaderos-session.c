#define _POSIX_C_SOURCE 200809L
#include "ereaderos-session.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TERM_GRACE_NS 300000000L
#define CHECK_INTERVAL_NS 10000000L
#define KILL_GRACE_NS 100000000L

static int group_has_live_members(pid_t group, pid_t leader)
{
    DIR *proc = opendir("/proc");
    struct dirent *entry;
    int found = 0;

    if (proc == NULL)
        return 1;
    for (;;) {
        errno = 0;
        entry = readdir(proc);
        if (entry == NULL) {
            if (errno != 0)
                found = 1;
            break;
        }
        char *end;
        long pid = strtol(entry->d_name, &end, 10);
        char path[64], line[4096], state;
        long parent, process_group;
        size_t length;
        FILE *stat_file;

        if (*entry->d_name == '\0' || *end != '\0' || pid <= 0 || pid == leader)
            continue;
        (void)snprintf(path, sizeof(path), "/proc/%ld/stat", pid);
        stat_file = fopen(path, "r");
        if (stat_file == NULL) {
            if (errno != ENOENT && errno != ESRCH)
                found = 1;
            if (found)
                break;
            continue;
        }
        /* comm may legally contain newlines; a line read is not a full stat. */
        length = fread(line, 1, sizeof(line) - 1, stat_file);
        if (length > 0 && length < sizeof(line) - 1 && !ferror(stat_file)) {
            line[length] = '\0';
            char *fields = strrchr(line, ')');
            if (fields == NULL ||
                sscanf(fields + 1, " %c %ld %ld", &state, &parent,
                       &process_group) != 3)
                found = 1;
            else if (process_group == (long)group && state != 'Z' && state != 'X')
                found = 1;
        } else
            found = 1;
        (void)fclose(stat_file);
        if (found)
            break;
    }
    (void)closedir(proc);
    return found;
}

static void sleep_for(long nanoseconds)
{
    struct timespec remaining = {0, nanoseconds};
    while (nanosleep(&remaining, &remaining) < 0 && errno == EINTR)
        ;
}

static int terminate_group(pid_t group, pid_t leader)
{
    long elapsed;

    /* Same-group cleanup is followed by a subreaper pass for detached descendants. */
    if (!group_has_live_members(group, leader))
        return 0;
    (void)kill(-group, SIGTERM);
    for (elapsed = 0; elapsed < TERM_GRACE_NS; elapsed += CHECK_INTERVAL_NS) {
        if (!group_has_live_members(group, leader))
            return 0;
        sleep_for(CHECK_INTERVAL_NS);
    }
    (void)kill(-group, SIGKILL);
    for (elapsed = 0; elapsed < KILL_GRACE_NS; elapsed += CHECK_INTERVAL_NS) {
        if (!group_has_live_members(group, leader))
            return 0;
        sleep_for(CHECK_INTERVAL_NS);
    }
    if (group_has_live_members(group, leader)) {
        errno = ETIMEDOUT;
        return -1;
    }
    return 0;
}

static int child_has_exited(pid_t child, siginfo_t *info)
{
    memset(info, 0, sizeof(*info));
    if (waitid(P_PID, (id_t)child, info, WEXITED | WNOWAIT | WNOHANG) < 0)
        return -1;
    return info->si_pid == child;
}

static int scan_owned_children(pid_t leader, int signo, int *live, int *reaped_any)
{
    char path[96];
    FILE *children;
    long raw_pid;
    int converted;

    (void)snprintf(path, sizeof(path), "/proc/self/task/%ld/children",
                   (long)getpid());
    children = fopen(path, "r");
    if (children == NULL)
        return -1;
    *live = 0;
    *reaped_any = 0;
    while ((converted = fscanf(children, "%ld", &raw_pid)) == 1) {
        pid_t child = (pid_t)raw_pid;
        siginfo_t info;
        pid_t reaped;

        if (raw_pid <= 0 || (long)child != raw_pid) {
            errno = EOVERFLOW;
            (void)fclose(children);
            return -1;
        }
        if (child == leader)
            continue;
        memset(&info, 0, sizeof(info));
        if (waitid(P_PID, (id_t)child, &info, WEXITED | WNOWAIT | WNOHANG) < 0) {
            (void)fclose(children);
            return -1;
        }
        if (info.si_pid == child) {
            do {
                reaped = waitpid(child, NULL, WNOHANG);
            } while (reaped < 0 && errno == EINTR);
            if (reaped != child) {
                if (reaped == 0)
                    errno = EAGAIN;
                (void)fclose(children);
                return -1;
            }
            *reaped_any = 1;
            continue;
        }

        ++*live;
        if (signo != 0 && kill(child, signo) < 0 && errno != ESRCH) {
            (void)fclose(children);
            return -1;
        }
    }
    if (converted != EOF || ferror(children)) {
        errno = EIO;
        (void)fclose(children);
        return -1;
    }
    (void)fclose(children);
    return 0;
}

static int terminate_owned_children(pid_t leader)
{
    long elapsed;
    int live, reaped;

    if (scan_owned_children(leader, SIGTERM, &live, &reaped) < 0)
        return -1;
    if (live == 0 && reaped == 0)
        return 0;
    for (elapsed = 0; elapsed < TERM_GRACE_NS; elapsed += CHECK_INTERVAL_NS) {
        sleep_for(CHECK_INTERVAL_NS);
        if (scan_owned_children(leader, 0, &live, &reaped) < 0)
            return -1;
        if (live == 0 && reaped == 0)
            return 0;
    }
    for (elapsed = 0; elapsed < KILL_GRACE_NS; elapsed += CHECK_INTERVAL_NS) {
        if (scan_owned_children(leader, SIGKILL, &live, &reaped) < 0)
            return -1;
        if (live == 0 && reaped == 0)
            return 0;
        sleep_for(CHECK_INTERVAL_NS);
    }
    if (scan_owned_children(leader, SIGKILL, &live, &reaped) < 0)
        return -1;
    if (live != 0 || reaped != 0) {
        errno = ETIMEDOUT;
        return -1;
    }
    return 0;
}

static int cleanup_session(pid_t group, pid_t leader)
{
    int group_result = terminate_group(group, leader);
    int group_error = errno;
    int children_result = terminate_owned_children(leader);
    int children_error = errno;

    if (group_result < 0) {
        errno = group_error;
        perror("ereaderos-session: app group teardown");
    }
    if (children_result < 0) {
        errno = children_error;
        perror("ereaderos-session: owned child teardown");
    }
    return group_result < 0 || children_result < 0 ? -1 : 0;
}

static int wait_for_child_exit(pid_t child, siginfo_t *info, const sigset_t *signals)
{
    for (;;) {
        int exited = child_has_exited(child, info);
        int signo;

        if (exited != 0)
            return exited > 0 ? 0 : -1;
        signo = sigwaitinfo(signals, NULL);
        if (signo < 0)
            return -1;
        if (signo == SIGCHLD)
            continue;

        (void)kill(-child, signo);
        sleep_for(TERM_GRACE_NS);
        exited = child_has_exited(child, info);
        if (exited < 0)
            return -1;
        if (exited == 0 && terminate_group(child, 0) < 0)
            return -1;
    }
}

static int child_status(const siginfo_t *info)
{
    if (info->si_code == CLD_EXITED)
        return info->si_status;
    return 128 + info->si_status;
}

static int cleanup_descriptor(const char *text)
{
    const char *cursor;
    char *end;
    long value;
    int flags, descriptor_flags;
    struct stat info;

    if (!*text)
        return -1;
    for (cursor = text; *cursor; ++cursor)
        if (*cursor < '0' || *cursor > '9')
            return -1;
    errno = 0;
    value = strtol(text, &end, 10);
    if (errno || *end || value < 3 || value > INT_MAX)
        return -1;
    flags = fcntl((int)value, F_GETFL);
    descriptor_flags = fcntl((int)value, F_GETFD);
    if (flags < 0 || descriptor_flags < 0 ||
        (flags & O_ACCMODE) != O_WRONLY ||
        fstat((int)value, &info) < 0 || !S_ISFIFO(info.st_mode) ||
        fcntl((int)value, F_SETFD, descriptor_flags | FD_CLOEXEC) < 0 ||
        fcntl((int)value, F_SETFL, flags | O_NONBLOCK) < 0)
        return -1;
    return (int)value;
}

static int confirm_cleanup(int fd)
{
    struct sigaction ignore;
    const char confirmation = EREADEROS_CLEANUP_CONFIRMED;
    ssize_t count;

    if (fd < 0)
        return 0;
    /* This disposition is installed only after the application is gone. */
    memset(&ignore, 0, sizeof(ignore));
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    if (sigaction(SIGPIPE, &ignore, NULL) < 0)
        return -1;
    do {
        count = write(fd, &confirmation, 1);
    } while (count < 0 && errno == EINTR);
    if (count != 1) {
        if (count >= 0)
            errno = EIO;
        return -1;
    }
    return close(fd);
}

static int create_cleanup_file(const char *path)
{
    struct stat info;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                  S_IRUSR | S_IWUSR);
    if (fd < 0)
        return -1;
    if (fstat(fd, &info) < 0 || !S_ISREG(info.st_mode) || info.st_nlink != 1 ||
        fchmod(fd, S_IRUSR | S_IWUSR) < 0) {
        int saved_errno = errno;
        (void)close(fd);
        errno = saved_errno;
        return -1;
    }
    return fd;
}

int main(int argc, char **argv)
{
    int ready[2];
    int cleanup_fd = -1, program_index = 1;
    sigset_t signals, previous_mask;
    struct sigaction previous_sigchld, default_sigchld;
    siginfo_t info;
    pid_t child;
    char result;
    ssize_t count;

    if (argc < 2) {
        fprintf(stderr, "usage: ereaderos-session PROGRAM [ARGS...]\n");
        return 2;
    }
    if (strcmp(argv[1], EREADEROS_CLEANUP_OPTION) == 0) {
        if (argc < 5 || strcmp(argv[3], "--") != 0 ||
            (cleanup_fd = cleanup_descriptor(argv[2])) < 0) {
            fprintf(stderr, "ereaderos-session: invalid cleanup descriptor or arguments\n");
            return 125;
        }
        program_index = 4;
    } else if (strcmp(argv[1], EREADEROS_CLEANUP_FILE_OPTION) == 0) {
        if (argc < 5 || strcmp(argv[3], "--") != 0 ||
            (cleanup_fd = create_cleanup_file(argv[2])) < 0) {
            fprintf(stderr, "ereaderos-session: cannot create cleanup file\n");
            return 125;
        }
        program_index = 4;
    }
    if (pipe(ready) < 0) {
        perror("ereaderos-session: pipe");
        return 125;
    }
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGHUP);
    sigaddset(&signals, SIGCHLD);
    if (sigprocmask(SIG_BLOCK, &signals, &previous_mask) < 0) {
        perror("ereaderos-session: sigprocmask");
        return 125;
    }
    if (sigaction(SIGCHLD, NULL, &previous_sigchld) < 0) {
        perror("ereaderos-session: sigaction");
        return 125;
    }
    memset(&default_sigchld, 0, sizeof(default_sigchld));
    default_sigchld.sa_handler = SIG_DFL;
    sigemptyset(&default_sigchld.sa_mask);
    if (sigaction(SIGCHLD, &default_sigchld, NULL) < 0) {
        perror("ereaderos-session: sigaction");
        return 125;
    }
    if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) < 0) {
        perror("ereaderos-session: PR_SET_CHILD_SUBREAPER");
        return 125;
    }

    child = fork();
    if (child < 0) {
        perror("ereaderos-session: fork");
        return 125;
    }
    if (child == 0) {
        int saved_errno;
        struct sigaction defaults;
        if (cleanup_fd >= 0)
            close(cleanup_fd);
        close(ready[0]);
        if (setsid() < 0) {
            result = 'E';
            (void)write(ready[1], &result, 1);
            _exit(125);
        }
        result = 'R';
        if (write(ready[1], &result, 1) != 1)
            _exit(125);
        close(ready[1]);
        memset(&defaults, 0, sizeof(defaults));
        defaults.sa_handler = SIG_DFL;
        sigemptyset(&defaults.sa_mask);
        (void)sigaction(SIGINT, &defaults, NULL);
        (void)sigaction(SIGTERM, &defaults, NULL);
        (void)sigaction(SIGHUP, &defaults, NULL);
        (void)sigaction(SIGCHLD, &previous_sigchld, NULL);
        (void)sigprocmask(SIG_SETMASK, &previous_mask, NULL);
        execvp(argv[program_index], &argv[program_index]);
        saved_errno = errno;
        (void)dprintf(STDERR_FILENO, "ereaderos-session: exec %s: %s\n",
                      argv[program_index], strerror(saved_errno));
        _exit(saved_errno == ENOENT ? 127 : 126);
    }

    close(ready[1]);
    result = 0;
    do {
        count = read(ready[0], &result, 1);
    } while (count < 0 && errno == EINTR);
    close(ready[0]);
    if (count != 1 || result != 'R') {
        int status;
        while (waitpid(child, &status, 0) < 0 && errno == EINTR)
            ;
        if (result == 'E')
            fprintf(stderr, "ereaderos-session: setsid failed\n");
        return 125;
    }

    if (wait_for_child_exit(child, &info, &signals) < 0) {
        perror("ereaderos-session: wait for app");
        if (cleanup_session(child, 0) < 0)
            return 125;
        (void)waitpid(child, NULL, 0);
        return 125;
    }

    /* WNOWAIT keeps the session leader PID reserved through group teardown. */
    if (cleanup_session(child, child) < 0)
        return 125;
    while (waitpid(child, NULL, 0) < 0) {
        if (errno != EINTR) {
            perror("ereaderos-session: waitpid");
            return 125;
        }
    }
    if (confirm_cleanup(cleanup_fd) < 0) {
        perror("ereaderos-session: cleanup confirmation");
        return 125;
    }
    return child_status(&info);
}
