/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-home.h"
#include "ereaderos-runtime.h"
#include "ereaderos-launch-markers.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct options {
    const char *reader, *terminal, *files, *settings, *book, *library;
    const char *session, *input;
    int seconds, replay;
};
static volatile sig_atomic_t stop_signal;

static void on_signal(int signo)
{
    if (signo != SIGCHLD) stop_signal = signo;
}
static int parse_options(int argc, char **argv, struct options *o)
{
    int i;
    memset(o, 0, sizeof(*o));
    o->session = "/usr/bin/ereaderos-session";
    o->input = "/dev/input/event2";
    o->library = "/mnt/us/documents";
    for (i = 1; i < argc; i += 2) {
        const char *key = argv[i], *value;
        if (i + 1 >= argc) return -1;
        value = argv[i + 1];
        if (!strcmp(key, "--reader")) o->reader = value;
        else if (!strcmp(key, "--terminal")) o->terminal = value;
        else if (!strcmp(key, "--files")) o->files = value;
        else if (!strcmp(key, "--settings")) o->settings = value;
        else if (!strcmp(key, "--book")) o->book = value;
        else if (!strcmp(key, "--library")) o->library = value;
        else if (!strcmp(key, "--session")) o->session = value;
        else if (!strcmp(key, "--input")) o->input = value;
#ifdef EREADEROS_REPLAY
        else if (!strcmp(key, "--replay")) { o->input = value; o->replay = 1; }
#endif
        else if (!strcmp(key, "--seconds")) {
            char *end;
            long seconds;
            errno = 0;
            seconds = strtol(value, &end, 10);
            if (errno || !*value || *end || seconds < 0 || seconds > 86400)
                return -1;
            o->seconds = (int)seconds;
        } else return -1;
    }
    return 0;
}
static unsigned int enabled_actions(const struct options *o)
{
    unsigned int mask=1U<<EREADEROS_EXIT;
    struct stat file;
    if(o->reader) mask|=1U<<EREADEROS_BOOKS;
    if(o->reader && o->book && stat(o->book,&file)==0 && S_ISREG(file.st_mode))
        mask|=1U<<EREADEROS_CONTINUE;
    if(o->terminal) mask|=1U<<EREADEROS_TERMINAL;
    if(o->files) mask|=1U<<EREADEROS_FILES;
    if(o->settings) mask|=1U<<EREADEROS_SETTINGS;
    return mask;
}
int main(int argc, char **argv)
{
    struct options o;
    struct ereaderos_geometry geometry;
    struct ereaderos_input input={.fd=-1};
    struct ereaderos_touch touch;
    struct input_event event;
    struct sigaction action;
    size_t filled=0;
    double deadline=0;
    char status[96]="Choose reading or a tool.";
    int result=0, display_open=0, cleanup_confirmed=0;
    unsigned int enabled;
    if(parse_options(argc,argv,&o)<0) {
        fprintf(stderr,"usage: ereaderos-home [--reader PROGRAM] [--terminal PROGRAM] [--files PROGRAM] [--settings PROGRAM] [--book FILE] [--library DIR] [--session PROGRAM] [--input DEVICE] [--seconds N]\n");
        return 2;
    }
    memset(&action,0,sizeof(action)); action.sa_handler=on_signal;
    sigemptyset(&action.sa_mask);
    if(sigaction(SIGINT,&action,NULL)<0 || sigaction(SIGTERM,&action,NULL)<0 ||
       sigaction(SIGHUP,&action,NULL)<0 || sigaction(SIGCHLD,&action,NULL)<0) return 125;
    if(o.seconds) { deadline=ereaderos_now(); if(deadline<0) return 125; deadline+=o.seconds; }
    enabled=enabled_actions(&o);
    ereaderos_touch_reset(&touch);
reopen:
    if(stop_signal || result) goto done;
    if(deadline>0) {
        double current=ereaderos_now();
        if(current<0) { result=125; goto done; }
        if(current>=deadline) { result=124; goto done; }
    }
    {
        int error=ereaderos_display_open(&geometry);
        if(error<0) {
            fprintf(stderr,"ereaderos-home: display open failed: %d\n",error);
            result=125; goto done;
        }
    }
    display_open=1;
    if(geometry.width<=1 || geometry.height<=1) {
        fprintf(stderr,"ereaderos-home: invalid display geometry\n");
        result=125; goto done;
    }
    if(ereaderos_input_open(o.input,o.replay,&input,&touch)<0) {
        perror("ereaderos-home: input open or state query");
        result=125; goto done;
    }
    {
        int error=ereaderos_display_draw(status,enabled);
        if(error<0) {
            fprintf(stderr,"ereaderos-home: initial draw failed: %d\n",error);
            result=125; goto done;
        }
    }
    filled=0;
    while(!stop_signal) {
        struct pollfd pfd={input.fd,POLLIN,0};
        int timeout=-1, ready, x,y,selected;
        ssize_t count;
        const char *program=NULL,*argument=NULL;
        if(deadline>0) {
            double current=ereaderos_now(), remaining;
            if(current<0) { result=125; break; }
            remaining=deadline-current;
            if(remaining<=0) { result=124; break; }
            timeout=remaining>INT_MAX/1000.0?INT_MAX:(int)(remaining*1000.0)+1;
        }
        ready=poll(&pfd,1,timeout);
        if(ready<0) { if(errno==EINTR) continue; result=125; break; }
        if(ready==0) continue;
        if(pfd.revents&(POLLERR|POLLNVAL)) { result=125; break; }
        count=read(input.fd,(char *)&event+filled,sizeof(event)-filled);
        if(count<0) { if(errno==EINTR || errno==EAGAIN) continue; result=125; break; }
        if(count==0) { result=125; break; }
        filled+=(size_t)count;
        if(filled!=sizeof(event)) continue;
        filled=0;
        {
            int dropped=touch.dropped;
            int tapped=ereaderos_touch_feed(&touch,&event,&x,&y);
            if(dropped && !touch.dropped) {
                if(ereaderos_input_sync(o.replay,&input,&touch)<0) { result=125; break; }
                continue;
            }
            if(!tapped) continue;
        }
        selected=ereaderos_hit_action(&geometry,&input,x,y);
        fprintf(stderr,"ereaderos-home: tap x=%d y=%d action=%d enabled=%u\n",
                x,y,selected,enabled);
        if(stop_signal) break;
        if(selected<0) continue;
        if(!(enabled&(1U<<(unsigned int)selected))) {
            (void)snprintf(status,sizeof(status),"This action is unavailable.");
            if(ereaderos_display_draw(status,enabled)<0) { result=125; break; }
            continue;
        }
        if(selected==EREADEROS_EXIT) goto done;
        if(selected==EREADEROS_TERMINAL)
            ereaderos_launch_mark("terminal_tap_accepted");
        if(selected==EREADEROS_CONTINUE) { program=o.reader; argument=o.book; }
        else if(selected==EREADEROS_BOOKS) { program=o.reader; argument=o.library; }
        else if(selected==EREADEROS_TERMINAL) program=o.terminal;
        else if(selected==EREADEROS_FILES) { program=o.files; argument=o.library; }
        else if(selected==EREADEROS_SETTINGS) program=o.settings;
        if(!program) { result=125; break; }
        fprintf(stderr,"ereaderos-home: starting action=%d program=%s\n",
                selected,program);
        {
            static const char *const opening[] = {
                "Opening book...", "Opening Books...", "Opening Terminal...",
                "Opening Files...", "Opening Settings..."
            };
            if(selected==EREADEROS_TERMINAL)
                ereaderos_launch_mark("terminal_opening_draw_begin");
            if(ereaderos_display_draw(opening[selected],enabled)<0) {
                result=125;
                break;
            }
            if(selected==EREADEROS_TERMINAL)
                ereaderos_launch_mark("terminal_opening_draw_return");
        }
        if(ereaderos_input_close(&input)<0) { result=125; break; }
        if(ereaderos_display_close()<0) { display_open=0; result=125; break; }
        display_open=0;
        selected=ereaderos_run_app(o.session,program,argument,deadline,&stop_signal,
                                   &result,&cleanup_confirmed);
        fprintf(stderr,"ereaderos-home: app exit=%d home exit=%d\n",selected,result);
        if(!cleanup_confirmed) {
            fprintf(stderr,"ereaderos-home: app session failed; cleanup not confirmed\n");
            result=125; goto done;
        }
        if(result || stop_signal) goto done;
        if(selected==0) (void)snprintf(status,sizeof(status),"Choose reading or a tool.");
        else if(selected==126 || selected==127)
            (void)snprintf(status,sizeof(status),"App unavailable. Check files.");
        else (void)snprintf(status,sizeof(status),"App exited with code %d.",selected);
        goto reopen;
    }
done:
    if(ereaderos_input_close(&input)<0) result=125;
    if(display_open && ereaderos_display_close()<0) result=125;
    if(result==0 && stop_signal) result=128+stop_signal;
    if(result==125) fprintf(stderr,"ereaderos-home: session stopped on runtime error\n");
    return result;
}
