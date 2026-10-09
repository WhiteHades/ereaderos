/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-runtime.h"
#include "ereaderos-session.h"
#include "ereaderos-launch-markers.h"
#include "ereaderos-power-app-ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

double ereaderos_now(void)
{
    struct timespec value;
    if (clock_gettime(CLOCK_MONOTONIC, &value) < 0) return -1;
    return (double)value.tv_sec + (double)value.tv_nsec / 1000000000.0;
}

int ereaderos_input_sync(int replay, const struct ereaderos_input *input,
                         struct ereaderos_touch *touch)
{
    struct input_absinfo current_slot;
    int x[EREADEROS_TOUCH_SLOTS+1]={ABS_MT_POSITION_X};
    int y[EREADEROS_TOUCH_SLOTS+1]={ABS_MT_POSITION_Y};
    int id[EREADEROS_TOUCH_SLOTS+1]={ABS_MT_TRACKING_ID};
    int i;
    ereaderos_touch_reset(touch);
#ifdef EREADEROS_REPLAY
    if(replay) return 0;
#else
    (void)replay;
#endif
    if(ioctl(input->fd,EVIOCGABS(ABS_MT_SLOT),&current_slot)<0 ||
       ioctl(input->fd,EVIOCGMTSLOTS(sizeof(x)),x)<0 ||
       ioctl(input->fd,EVIOCGMTSLOTS(sizeof(y)),y)<0 ||
       ioctl(input->fd,EVIOCGMTSLOTS(sizeof(id)),id)<0) return -1;
    if(current_slot.value<0 || current_slot.value>=input->slots) {
        errno=ENODEV; return -1;
    }
    touch->slot=current_slot.value;
    for(i=0;i<input->slots;i++) {
        struct ereaderos_touch_slot *slot=&touch->slots[i];
        slot->x=x[i+1]; slot->y=y[i+1];
        slot->have_x=slot->x>=input->min_x && slot->x<=input->max_x;
        slot->have_y=slot->y>=input->min_y && slot->y<=input->max_y;
        /* Contacts already held when home opens must lift before a new tap. */
        slot->active=id[i+1]>=0;
        slot->moved=slot->active;
        slot->started=slot->active;
        if(slot->active) touch->multi=1;
    }
    return 0;
}

static int input_is_goodix(int fd)
{
    struct stat info;
    char name[128] = {0};
    int count;

    if (fstat(fd, &info) < 0) return -1;
    if (!S_ISCHR(info.st_mode)) { errno = ENODEV; return -1; }
    count = ioctl(fd, EVIOCGNAME(sizeof(name)), name);
    if (count < 0) return -1;
    if (count <= 0 || count > (int)sizeof(name) ||
        strnlen(name, sizeof(name)) + 1 != (size_t)count) {
        errno = ENODEV;
        return -1;
    }
    return !strcmp(name, "goodix-ts") ||
           !strcmp(name, "Goodix Capacitive TouchScreen");
}

static int input_find_goodix(void)
{
    int selected = -1;

    for (int event = 0; event < 8; ++event) {
        char path[32];
        int fd, match;
        (void)snprintf(path, sizeof(path), "/dev/input/event%d", event);
        fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) {
            if (errno == ENOENT) continue;
            goto fail;
        }
        match = input_is_goodix(fd);
        if (match < 0 || (match && selected >= 0)) {
            int saved = match < 0 ? errno : ENODEV;
            (void)close(fd);
            errno = saved;
            goto fail;
        }
        if (match) selected = fd;
        else if (close(fd) < 0) goto fail;
    }
    if (selected < 0) errno = ENODEV;
    return selected;
fail:
    {
        int saved = errno;
        if (selected >= 0) (void)close(selected);
        errno = saved;
    }
    return -1;
}

int ereaderos_input_open(const char *path, int replay,
                         struct ereaderos_input *input,
                         struct ereaderos_touch *touch)
{
    struct input_absinfo x, y, slots;
#ifdef EREADEROS_REPLAY
    if (replay) {
        struct stat info;
        char old[512];
        input->fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (input->fd < 0) return -1;
        if (fstat(input->fd, &info) < 0 || !S_ISFIFO(info.st_mode)) {
            errno = EINVAL;
            goto fail;
        }
        /* Emulate a fresh evdev subscription rather than stale FIFO data. */
        while (read(input->fd, old, sizeof(old)) > 0) ;
        input->min_x=0; input->max_x=1072;
        input->min_y=0; input->max_y=1448;
        input->slots=EREADEROS_TOUCH_SLOTS;
        return ereaderos_input_sync(replay,input,touch);
    }
#else
    (void)replay;
#endif
    input->fd = path ? open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW)
                     : input_find_goodix();
    if (input->fd < 0) return -1;
    if (path) {
        int match = input_is_goodix(input->fd);
        if (match <= 0) {
            if (match == 0) errno = ENODEV;
            goto fail;
        }
    }
    if (ioctl(input->fd, EVIOCGABS(ABS_MT_SLOT), &slots) < 0 ||
        ioctl(input->fd, EVIOCGABS(ABS_MT_POSITION_X), &x) < 0 ||
        ioctl(input->fd, EVIOCGABS(ABS_MT_POSITION_Y), &y) < 0 ||
        slots.minimum != 0 || slots.maximum < 0 ||
        slots.maximum >= EREADEROS_TOUCH_SLOTS ||
        x.minimum != 0 || y.minimum != 0 ||
        ((x.maximum != 1072 || y.maximum != 1448) &&
         (x.maximum != 1071 || y.maximum != 1447))) {
        errno = ENODEV;
        goto fail;
    }
    input->min_x=x.minimum; input->max_x=x.maximum;
    input->min_y=y.minimum; input->max_y=y.maximum;
    input->slots=slots.maximum+1;
    if(ereaderos_input_sync(replay,input,touch)<0) goto fail;
    return 0;
fail:
    {
        int saved = errno;
        (void)close(input->fd); input->fd=-1; errno=saved;
    }
    return -1;
}

int ereaderos_input_close(struct ereaderos_input *input)
{
    int result = 0;
    if (input->fd >= 0) { result=close(input->fd); input->fd=-1; }
    return result;
}

int ereaderos_hit_action(const struct ereaderos_geometry *g,
                         const struct ereaderos_input *input,
                         int raw_x, int raw_y)
{
    int i, x, y;
    if (raw_x<input->min_x || raw_x>input->max_x ||
        raw_y<input->min_y || raw_y>input->max_y) return -1;
    x=(int)((long long)(raw_x-input->min_x)*(g->width-1)/(input->max_x-input->min_x));
    y=(int)((long long)(raw_y-input->min_y)*(g->height-1)/(input->max_y-input->min_y));
    for(i=0;i<EREADEROS_ACTION_COUNT;i++) {
        const struct ereaderos_rect *r=&g->actions[i];
        if(x>=r->left && x<r->right && y>=r->top && y<r->bottom) return i;
    }
    return -1;
}

/* Private session object. Callers cannot mutate its process or pipe ownership.
 * Storage belongs to run_app's stack; no allocation or shared global state. */
struct ereaderos_app_session {
    pid_t manager;
    int report[2];
    int power_fd;
    bool reaped, stopping;
    double cleanup_deadline;
};

static void app_session_init(struct ereaderos_app_session *session)
{
    *session = (struct ereaderos_app_session) {
        .manager = -1, .report = {-1, -1}, .power_fd = -1
    };
}

static void app_session_close_io(struct ereaderos_app_session *session)
{
    for (int i = 0; i < 2; ++i) {
        if (session->report[i] >= 0) {
            (void)close(session->report[i]);
            session->report[i] = -1;
        }
    }
    if (session->power_fd >= 0) {
        (void)close(session->power_fd);
        session->power_fd = -1;
    }
}

static int app_session_start(struct ereaderos_app_session *session,
                              const char *manager, const char *program,
                              const char *argument, const sigset_t *previous)
{
    int flags;
    char descriptor[32], power_descriptor[32];

    if (pipe(session->report) < 0) return -1;
    if (fcntl(session->report[0], F_SETFD, FD_CLOEXEC) < 0 ||
        fcntl(session->report[1], F_SETFD, FD_CLOEXEC) < 0) goto fail;
    flags = fcntl(session->report[0], F_GETFL);
    if (flags < 0 || fcntl(session->report[0], F_SETFL, flags | O_NONBLOCK) < 0)
        goto fail;
    (void)snprintf(descriptor, sizeof(descriptor), "%d", session->report[1]);
    (void)snprintf(power_descriptor, sizeof(power_descriptor), "%d", session->power_fd);
    session->manager = fork();
    if (session->manager < 0) goto fail;
    if (session->manager == 0) {
        (void)close(session->report[0]);
        ereaderos_launch_mark("app_supervisor_spawned");
        if (fcntl(session->report[1], F_SETFD, 0) < 0) _exit(125);
        if (session->power_fd >= 0 &&
            fcntl(session->power_fd, F_SETFD, 0) < 0) _exit(125);
        (void)sigprocmask(SIG_SETMASK, previous, NULL);
        if (session->power_fd >= 0 && argument)
            execlp(manager, manager, EREADEROS_CLEANUP_OPTION, descriptor,
                   EREADEROS_POWER_OPTION, power_descriptor, "--",
                   program, argument, (char *)NULL);
        else if (session->power_fd >= 0)
            execlp(manager, manager, EREADEROS_CLEANUP_OPTION, descriptor,
                   EREADEROS_POWER_OPTION, power_descriptor, "--",
                   program, (char *)NULL);
        else if (argument)
            execlp(manager, manager, EREADEROS_CLEANUP_OPTION, descriptor, "--",
                   program, argument, (char *)NULL);
        else
            execlp(manager, manager, EREADEROS_CLEANUP_OPTION, descriptor, "--",
                   program, (char *)NULL);
        _exit(errno == ENOENT ? 127 : 126);
    }
    (void)close(session->report[1]);
    session->report[1] = -1;
    if (session->power_fd >= 0) {
        (void)close(session->power_fd);
        session->power_fd = -1;
    }
    return 0;
fail:
    app_session_close_io(session);
    return -1;
}

static int app_session_recover(struct ereaderos_app_session *session)
{
    pid_t child = session->manager;
    siginfo_t identity = {0};
    int attempt, probe;

    /* A failed wait is not permission to signal a possibly reused PID. An
     * unreaped direct child keeps its identity while this single threaded
     * caller owns it. Leave all resources unconfirmed if that cannot be proved. */
    for (attempt = 0; attempt < 32; ++attempt) {
        probe = waitid(P_PID, (id_t)child, &identity,
                       WEXITED | WNOHANG | WNOWAIT);
        if (probe == 0 || errno != EINTR) break;
    }
    if (probe < 0) return -1;
    if (identity.si_pid == 0 && kill(child, SIGTERM) < 0 && errno != ESRCH)
        return -1;

    /* Clock and signal-wait APIs may be the failure being recovered from.
     * These scheduled waits are used only during error cleanup, never at idle.
     * Do not kill the manager forcibly: it still owns the app's teardown. */
    for (attempt = 0; attempt < 200; ++attempt) {
        int status;
        pid_t waited = waitpid(child, &status, WNOHANG);
        if (waited == child) { session->reaped = true; return 0; }
        if (waited < 0 && errno != EINTR) return -1;
        if (poll(NULL, 0, 10) < 0 && errno != EINTR) return -1;
    }
    errno = ETIMEDOUT;
    return -1;
}

static int app_session_confirm(const struct ereaderos_app_session *session)
{
    char confirmation[2];
    ssize_t count;
    int fd = session->report[0];
    if (!session->reaped || fd < 0) return 0;
    do { count = read(fd, confirmation, sizeof(confirmation)); }
    while (count < 0 && errno == EINTR);
    if (count != 1 || confirmation[0] != EREADEROS_CLEANUP_CONFIRMED)
        return 0;
    do { count = read(fd, confirmation, sizeof(confirmation)); }
    while (count < 0 && errno == EINTR);
    return count == 0;
}

/* Sleep on child/signal events. The home causes no periodic wakes while an app
 * runs. Signals and the optional session deadline start bounded supervision. */
int ereaderos_run_app_power(const char *manager, const char *program,
                            const char *argument, double deadline,
                            volatile sig_atomic_t *stop, int *home_result,
                            int *cleanup_confirmed, int app_fd)
{
    sigset_t signals, previous;
    struct ereaderos_app_session session;
    int status, result=125;
    app_session_init(&session);
    *home_result=0;
    *cleanup_confirmed=0;
    if (app_fd >= 3) session.power_fd = app_fd;
    if (app_fd != -1 && (app_fd < 3 ||
        ereaderos_app_power_configure(app_fd) != EREAD_APP_OK)) {
        app_session_close_io(&session);
        *home_result=125;
        return 125;
    }
    sigemptyset(&signals);
    sigaddset(&signals,SIGCHLD); sigaddset(&signals,SIGINT); sigaddset(&signals,SIGTERM);
    sigaddset(&signals,SIGHUP);
    if (sigprocmask(SIG_BLOCK,&signals,&previous)<0) {
        app_session_close_io(&session);
        *home_result=125;
        return 125;
    }
    if(app_session_start(&session,manager,program,argument,&previous)<0) {
        *home_result=125;
        goto done;
    }
    for(;;) {
        pid_t waited=waitpid(session.manager,&status,WNOHANG);
        int wait_error=errno;
        double current=ereaderos_now(), limit;
        int signo;
        struct timespec remaining, *timeout=NULL;
        if(waited==session.manager) {
            session.reaped=true;
            result=WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);
            *cleanup_confirmed=app_session_confirm(&session);
            break;
        }
        if(waited<0 && wait_error==EINTR) continue;
        if(waited<0 || current<0) break;
        if(!session.stopping && (*stop || (deadline>0 && current>=deadline))) {
            session.stopping=true;
            *home_result=*stop?128+*stop:124;
            (void)kill(session.manager,*stop?*stop:SIGTERM);
            session.cleanup_deadline=current+2.0;
        }
        limit=session.stopping?session.cleanup_deadline:deadline;
        if(limit>0) {
            double delta=limit-current;
            if(delta<=0) { if(session.stopping) break; else continue; }
            remaining.tv_sec=(time_t)delta;
            remaining.tv_nsec=(long)((delta-(double)remaining.tv_sec)*1000000000.0);
            timeout=&remaining;
        }
        signo=timeout?sigtimedwait(&signals,NULL,timeout):sigwaitinfo(&signals,NULL);
        if(signo==SIGINT || signo==SIGTERM || signo==SIGHUP) *stop=signo;
        else if(signo<0 && errno!=EAGAIN && errno!=EINTR) break;
    }
    if(!session.reaped) {
        if(*home_result==0) *home_result=125;
        if(app_session_recover(&session)==0)
            *cleanup_confirmed=app_session_confirm(&session);
    }
done:
    app_session_close_io(&session);
    (void)sigprocmask(SIG_SETMASK,&previous,NULL);
    return result;
}

int ereaderos_run_app(const char *manager, const char *program,
                      const char *argument, double deadline,
                      volatile sig_atomic_t *stop, int *home_result,
                      int *cleanup_confirmed)
{
    return ereaderos_run_app_power(manager, program, argument, deadline, stop,
                                   home_result, cleanup_confirmed, -1);
}
