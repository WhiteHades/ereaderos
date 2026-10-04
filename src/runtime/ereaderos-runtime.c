/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-runtime.h"
#include "ereaderos-session.h"

#include <errno.h>
#include <fcntl.h>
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

int ereaderos_input_open(const char *path, int replay,
                         struct ereaderos_input *input,
                         struct ereaderos_touch *touch)
{
    struct input_absinfo x, y, slots;
    char name[128] = {0};
    input->fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (input->fd < 0) return -1;
#ifdef EREADEROS_REPLAY
    if (replay) {
        struct stat info;
        char old[512];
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
    if (ioctl(input->fd, EVIOCGNAME(sizeof(name)), name) < 0 ||
        strcmp(name, "goodix-ts") ||
        ioctl(input->fd, EVIOCGABS(ABS_MT_SLOT), &slots) < 0 ||
        ioctl(input->fd, EVIOCGABS(ABS_MT_POSITION_X), &x) < 0 ||
        ioctl(input->fd, EVIOCGABS(ABS_MT_POSITION_Y), &y) < 0 ||
        slots.minimum != 0 || slots.maximum < 0 ||
        slots.maximum >= EREADEROS_TOUCH_SLOTS ||
        x.minimum != 0 || x.maximum != 1072 ||
        y.minimum != 0 || y.maximum != 1448) {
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

/* Sleep on child/signal events. The home causes no periodic wakes while an app
 * runs. Signals and the optional session deadline start bounded supervision. */
int ereaderos_run_app(const char *manager, const char *program,
                      const char *argument, double deadline,
                      volatile sig_atomic_t *stop, int *home_result,
                      int *cleanup_confirmed)
{
    sigset_t signals, previous;
    pid_t child;
    int status, stopping=0, result=125;
    int report[2], flags;
    char descriptor[32];
    double cleanup_deadline=0;
    *home_result=0;
    *cleanup_confirmed=0;
    sigemptyset(&signals);
    sigaddset(&signals,SIGCHLD); sigaddset(&signals,SIGINT); sigaddset(&signals,SIGTERM);
    sigaddset(&signals,SIGHUP);
    if (sigprocmask(SIG_BLOCK,&signals,&previous)<0) return 125;
    if(pipe(report)<0) goto done;
    if(fcntl(report[0],F_SETFD,FD_CLOEXEC)<0 ||
       fcntl(report[1],F_SETFD,FD_CLOEXEC)<0) goto close_pipe;
    flags=fcntl(report[0],F_GETFL);
    if(flags<0 || fcntl(report[0],F_SETFL,flags|O_NONBLOCK)<0) goto close_pipe;
    (void)snprintf(descriptor,sizeof(descriptor),"%d",report[1]);
    child=fork();
    if(child<0) goto close_pipe;
    if(child==0) {
        (void)close(report[0]);
        if(fcntl(report[1],F_SETFD,0)<0) _exit(125);
        (void)sigprocmask(SIG_SETMASK,&previous,NULL);
        if(argument)
            execlp(manager,manager,EREADEROS_CLEANUP_OPTION,descriptor,"--",
                   program,argument,(char *)NULL);
        else execlp(manager,manager,EREADEROS_CLEANUP_OPTION,descriptor,"--",
                    program,(char *)NULL);
        _exit(errno==ENOENT?127:126);
    }
    (void)close(report[1]);
    for(;;) {
        pid_t waited=waitpid(child,&status,WNOHANG);
        double current=ereaderos_now(), limit;
        int signo;
        struct timespec remaining, *timeout=NULL;
        if(waited==child) {
            char confirmation[2];
            ssize_t count;
            result=WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);
            do { count=read(report[0],confirmation,sizeof(confirmation)); }
            while(count<0 && errno==EINTR);
            if(count==1 && confirmation[0]==EREADEROS_CLEANUP_CONFIRMED) {
                do { count=read(report[0],confirmation,sizeof(confirmation)); }
                while(count<0 && errno==EINTR);
                *cleanup_confirmed=count==0;
            }
            break;
        }
        if(waited<0 && errno==EINTR) continue;
        if(waited<0 || current<0) break;
        if(!stopping && (*stop || (deadline>0 && current>=deadline))) {
            stopping=1;
            *home_result=*stop?128+*stop:124;
            (void)kill(child,*stop?*stop:SIGTERM);
            cleanup_deadline=current+2.0;
        }
        limit=stopping?cleanup_deadline:deadline;
        if(limit>0) {
            double delta=limit-current;
            if(delta<=0) { if(stopping) break; else continue; }
            remaining.tv_sec=(time_t)delta;
            remaining.tv_nsec=(long)((delta-(double)remaining.tv_sec)*1000000000.0);
            timeout=&remaining;
        }
        signo=timeout?sigtimedwait(&signals,NULL,timeout):sigwaitinfo(&signals,NULL);
        if(signo==SIGINT || signo==SIGTERM || signo==SIGHUP) *stop=signo;
        else if(signo<0 && errno!=EAGAIN && errno!=EINTR) break;
    }
    goto close_reader;
close_pipe:
    (void)close(report[1]);
close_reader:
    (void)close(report[0]);
done:
    (void)sigprocmask(SIG_SETMASK,&previous,NULL);
    return result;
}
