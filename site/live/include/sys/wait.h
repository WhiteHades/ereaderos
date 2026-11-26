/* A page has one process and no signals: every call that needs more fails. */
#pragma once
#include <signal.h>
#include <stdint.h>
#include <sys/types.h>
typedef int idtype_t;
typedef struct { int si_code; } siginfo_t;
#define CLD_EXITED 1
#define SIG_BLOCK 0
#define SIG_SETMASK 2
#define SFD_CLOEXEC 1
#define WEXITED 4
#define WNOHANG 1
#define WIFEXITED(status) 1
#define WEXITSTATUS(status) (status)
static inline int sigemptyset(sigset_t *s) { (void)s; return 0; }
static inline int sigaddset(sigset_t *s, int n) { (void)s, (void)n; return 0; }
static inline int sigprocmask(int how, const sigset_t *s, sigset_t *old) { (void)how, (void)s, (void)old; return 0; }
static inline int signalfd(int fd, const sigset_t *s, int flags) { (void)fd, (void)s, (void)flags; return -1; }
static inline pid_t fork(void) { return -1; }
static inline int execl(const char *path, const char *arg, ...) { (void)path, (void)arg; return -1; }
static inline int execv(const char *path, char *const argv[]) { (void)path, (void)argv; return -1; }
static inline pid_t waitpid(pid_t pid, int *status, int options) { (void)pid, (void)options; if (status) *status = 1; return -1; }
static inline int waitid(idtype_t type, int id, siginfo_t *info, int options) { (void)type, (void)id, (void)info, (void)options; return -1; }
static inline int kill(pid_t pid, int signal) { (void)pid, (void)signal; return -1; }
static inline int setpgid(pid_t pid, pid_t group) { (void)pid, (void)group; return -1; }
static inline int pipe2(int fd[2], int flags) { (void)fd, (void)flags; return -1; }
static inline int dup2(int from, int to) { (void)from, (void)to; return -1; }
static inline long syscall(long number, ...) { (void)number; return -1; }
static inline pid_t getppid(void) { return 0; }
static inline int nice(int step) { (void)step; return -1; }
static inline pid_t live_getpid(void) { return 1; }
#define getpid live_getpid /* WASI has no process ids; a page is process 1, with no parent */
