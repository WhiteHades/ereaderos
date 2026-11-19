/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int ereaderos_poll_events(struct pollfd *descriptors, nfds_t count, int timeout,
                          const volatile sig_atomic_t *stop)
{
    sigset_t signals, previous, waiting;
    struct timespec duration = {0};
    int result, saved_error;
    if (!stop || (!descriptors && count) || timeout < -1) {
        errno = EINVAL;
        return -1;
    }
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGHUP);
    if (sigprocmask(SIG_BLOCK, &signals, &previous) < 0) return -1;
    waiting = previous;
    sigdelset(&waiting, SIGINT);
    sigdelset(&waiting, SIGTERM);
    sigdelset(&waiting, SIGHUP);
    if (*stop) {
        result = -1;
        errno = EINTR;
    } else {
        if (timeout >= 0) {
            duration.tv_sec = timeout / 1000;
            duration.tv_nsec = (timeout % 1000) * 1000000L;
        }
        /* Deliver cancellation atomically with entering the input wait. */
        result = ppoll(descriptors, count, timeout < 0 ? NULL : &duration, &waiting);
    }
    saved_error = errno;
    if (sigprocmask(SIG_SETMASK, &previous, NULL) < 0) return -1;
    errno = saved_error;
    return result;
}

int ereaderos_poll_input(struct pollfd *descriptor, int timeout,
                         const volatile sig_atomic_t *stop)
{
    return ereaderos_poll_events(descriptor, 1, timeout, stop);
}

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
    unsigned int count = g->action_count ? g->action_count : EREADEROS_ACTION_COUNT;
    if (count > EREADEROS_MAX_ACTION_COUNT) return -1;
    for(i=0;i<(int)count;i++) {
        const struct ereaderos_rect *r=&g->actions[i];
        if(x>=r->left && x<r->right && y>=r->top && y<r->bottom) return i;
    }
    return -1;
}
