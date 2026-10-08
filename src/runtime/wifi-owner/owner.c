/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "owner.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define COMMAND_LIMIT_MS 2000
#define OUTPUT_MAX 4096
/* Scheduling allowance inside the caller's deadline, not a device policy. */
#define REAP_RESERVE_MS 30

int64_t owner_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC,&ts)<0 || ts.tv_sec<0) return -1;
    return (int64_t)ts.tv_sec*1000+ts.tv_nsec/1000000;
}
static int remaining(int64_t deadline) {
    int64_t now=owner_now_ms();
    if (now<0 || now>=deadline) return 0;
    int64_t left=deadline-now;
    return left>INT_MAX ? INT_MAX : (int)left;
}
static void pause_until(int64_t deadline,int max_ms) {
    int left=remaining(deadline);
    if (left>max_ms) left=max_ms;
    if (left>0) (void)poll(NULL,0,left);
}
const char *owner_notice(enum owner_code code) {
    static const char *const names[]={
        "", "Invalid owner request", "Command failed", "Timed out",
        "Invalid control reply", "Owned child exited", "Cleanup uncertain", "Owner faulted", "Interface state unavailable"
    };
    return code>=OWNER_OK && code<=OWNER_LINK ? names[code] : "Invalid owner result";
}
static bool copy_path(char *to,size_t size,const char *from) {
    if (!from || from[0]!='/' || strnlen(from,size)>=size ||
        strpbrk(from,"\r\n") || strstr(from,"/../") || strstr(from,"/./")) return false;
    memcpy(to,from,strlen(from)+1);
    return true;
}
enum owner_code owner_init(struct owner *o,const struct owner_config *cfg,uint64_t generation) {
    if (!o || !cfg || !generation || !cfg->read_link) return OWNER_INVALID;
    memset(o,0,sizeof(*o));
    o->supp.output=o->command.output=-1;
    if (!copy_path(o->ip,sizeof(o->ip),cfg->ip) ||
        !copy_path(o->supplicant,sizeof(o->supplicant),cfg->supplicant) ||
        !copy_path(o->cli,sizeof(o->cli),cfg->cli) ||
        !copy_path(o->config,sizeof(o->config),cfg->config) ||
        !copy_path(o->control,sizeof(o->control),cfg->control)) return OWNER_INVALID;
    struct stat st;
    if (lstat(o->config,&st)<0 || !S_ISREG(st.st_mode) || st.st_uid!=geteuid() ||
        (st.st_mode&0077)!=0) return OWNER_INVALID;
    if (lstat(o->control,&st)<0 || !S_ISDIR(st.st_mode) || st.st_uid!=geteuid() ||
        (st.st_mode&0777)!=0700) return OWNER_INVALID;
    int length=snprintf(o->peer,sizeof(o->peer),"%s/wlan0",o->control);
    if (length<0 || (size_t)length>=sizeof(o->peer)) return OWNER_INVALID;
    /* This private process owns all spawned descendants. Production embedding
     * must explicitly preserve this contract; do not add to an arbitrary UI. */
    if (prctl(PR_SET_CHILD_SUBREAPER,1,0,0,0)<0) return OWNER_INVALID;
    o->generation=generation;
    o->read_link=cfg->read_link;o->link_context=cfg->link_context;
    o->state=OWNER_STOPPED;
    return OWNER_OK;
}
static enum owner_code spawn(struct owner_child *child,const char *program,char *const argv[]) {
    if (child->pid!=0) return OWNER_CLEANUP;
    int p[2];
    if (pipe2(p,O_CLOEXEC|O_NONBLOCK)<0) return OWNER_COMMAND;
    pid_t pid=fork();
    if (pid<0) { close(p[0]);close(p[1]);return OWNER_COMMAND; }
    if (pid==0) {
        if (setpgid(0,0)<0) _exit(126);
        close(p[0]);
        int flags=fcntl(p[1],F_GETFL);
        if (flags<0 || fcntl(p[1],F_SETFL,flags&~O_NONBLOCK)<0) _exit(126);
        if (dup2(p[1],STDOUT_FILENO)<0 || dup2(p[1],STDERR_FILENO)<0) _exit(126);
        close(p[1]);
        execv(program,argv);
        _exit(127);
    }
    child->pid=pid;
    child->grouped=false;
    child->output=p[0];
    close(p[1]);
    if (setpgid(pid,pid)<0 && getpgid(pid)!=pid) return OWNER_CLEANUP;
    child->grouped=true;
    return OWNER_OK;
}
static int exited(const struct owner_child *child,int *exit_code) {
    if (!child->pid) return 1;
    siginfo_t info;
    memset(&info,0,sizeof(info));
    if (waitid(P_PID,(id_t)child->pid,&info,WEXITED|WNOHANG|WNOWAIT)<0) return -1;
    if (!info.si_pid) return 0;
    *exit_code=info.si_code==CLD_EXITED ? info.si_status : 128+info.si_status;
    return 1;
}
static enum owner_code cleanup(struct owner *o,struct owner_child *child,int64_t deadline) {
    if (!child->pid) return OWNER_OK;
    /* Retain the unreaped leader's PID until group signals finish. Never signal
     * an adopted numeric PID or use a process-name kill. */
    enum owner_code code=OWNER_OK;
    pid_t target=child->grouped ? -child->pid : child->pid;
    if (kill(target,SIGTERM)<0 && errno!=ESRCH) code=OWNER_CLEANUP;
    pause_until(deadline,5);
    if (kill(target,SIGKILL)<0 && errno!=ESRCH) code=OWNER_CLEANUP;
    for (;;) {
        int status;
        pid_t got=waitpid(target,&status,WNOHANG);
        if (got>0) { o->reaped++;continue; }
        if (got<0 && errno==EINTR) {
            if (!remaining(deadline)) return OWNER_CLEANUP;
            continue;
        }
        if (got<0 && errno==ECHILD) {
            child->pid=0;child->grouped=false;
            if (child->output>=0) {
                int fd=child->output;
                child->output=-1;
                /* Linux close consumes the descriptor even on EINTR: no retry. */
                if (close(fd)<0) code=OWNER_CLEANUP;
            }
            return code;
        }
        if (got<0 || !remaining(deadline)) return OWNER_CLEANUP;
        pause_until(deadline,1);
    }
}
static enum owner_code snapshot_peer(struct owner *o) {
    struct stat st;
    if (lstat(o->peer,&st)<0 || !S_ISSOCK(st.st_mode) || st.st_uid!=geteuid())
        return OWNER_PROTOCOL;
    if (o->peer_inode && (st.st_dev!=o->peer_device || st.st_ino!=o->peer_inode))
        return OWNER_CLEANUP;
    o->peer_device=st.st_dev;o->peer_inode=st.st_ino;
    return OWNER_OK;
}
static enum owner_code cleanup_supp(struct owner *o,int64_t deadline) {
    enum owner_code code=cleanup(o,&o->supp,deadline);
    if (o->supp.pid || !o->peer_pending) return code;
    struct stat st;
    if (lstat(o->peer,&st)<0) {
        if (errno!=ENOENT) return OWNER_CLEANUP;
    } else {
        /* With no captured inode, an initially empty exclusive runtime parent
         * and this stopped generation establish ownership. No other writer is
         * allowed by this private API. Once pinned, never unlink a replacement. */
        if (!S_ISSOCK(st.st_mode) || st.st_uid!=geteuid() ||
            (o->peer_inode && (st.st_dev!=o->peer_device || st.st_ino!=o->peer_inode)) ||
            unlink(o->peer)<0) return OWNER_CLEANUP;
    }
    o->peer_pending=false;o->peer_inode=0;o->peer_device=0;
    return code;
}
static enum owner_code discard_logs(struct owner_child *child) {
    char scratch[256];
    for (unsigned i=0;i<16;i++) {
        ssize_t n=read(child->output,scratch,sizeof(scratch));
        if (n>0) continue;
        if (n==0 || (n<0 && (errno==EAGAIN || errno==EWOULDBLOCK))) return OWNER_OK;
        if (errno==EINTR) continue;
        return OWNER_CHILD;
    }
    return OWNER_OK;
}
static enum owner_code check_supp(struct owner *o,int64_t deadline) {
    if (!o->supp.pid) return OWNER_CHILD;
    int status=0;
    int done=exited(&o->supp,&status);
    enum owner_code code=done<0 ? OWNER_CLEANUP : OWNER_CHILD;
    if (done==0) {
        code=discard_logs(&o->supp);
        if (code==OWNER_OK) {
            if (o->state==OWNER_STARTING) return OWNER_OK;
            code=snapshot_peer(o);
            if (code==OWNER_OK) return OWNER_OK;
        }
    }
    (void)cleanup_supp(o,deadline);
    o->state=OWNER_FAULT;
    return code;
}
static enum owner_code command(struct owner *o,char *const argv[],const char *expected,int64_t deadline) {
    int64_t now=owner_now_ms();
    if (now<0 || deadline-now<=REAP_RESERVE_MS) return OWNER_TIMEOUT;
    int64_t end=deadline-REAP_RESERVE_MS;
    if (end-now>COMMAND_LIMIT_MS) end=now+COMMAND_LIMIT_MS;
    enum owner_code code=spawn(&o->command,argv[0],argv);
    char output[OUTPUT_MAX+1];
    size_t used=0;
    if (code==OWNER_OK) for (;;) {
        if (!remaining(end)) { code=OWNER_TIMEOUT;break; }
        if (o->supp.pid && discard_logs(&o->supp)!=OWNER_OK) { code=OWNER_CHILD;break; }
        for (unsigned i=0;i<16;i++) {
            ssize_t n=read(o->command.output,output+used,OUTPUT_MAX-used);
            if (n>0) {
                used+=(size_t)n;
                if (used==OUTPUT_MAX) { code=OWNER_PROTOCOL;break; }
                continue;
            }
            if (n<0 && errno==EINTR) continue;
            if (n<0 && errno!=EAGAIN && errno!=EWOULDBLOCK) code=OWNER_COMMAND;
            break;
        }
        if (code!=OWNER_OK) break;
        int status=0,done=exited(&o->command,&status);
        if (done<0) { code=OWNER_CLEANUP;break; }
        if (done>0) {
            /* Finish bounded queued output before validating the complete reply. */
            for (unsigned i=0;i<16 && used<OUTPUT_MAX;i++) {
                ssize_t n=read(o->command.output,output+used,OUTPUT_MAX-used);
                if (n<=0) break;
                used+=(size_t)n;
            }
            output[used]='\0';
            code=!remaining(end) ? OWNER_TIMEOUT : status!=0 ? OWNER_COMMAND :
                 (used==OUTPUT_MAX || used!=strlen(expected) ||
                  memcmp(output,expected,used)!=0) ? OWNER_PROTOCOL : OWNER_OK;
            break;
        }
        int left=remaining(end);
        if (!left) { code=OWNER_TIMEOUT;break; }
        if (left>10) left=10;
        struct pollfd p={o->command.output,POLLIN,0};
        if (poll(&p,1,left)<0 && errno!=EINTR) { code=OWNER_COMMAND;break; }
    }
    enum owner_code closed=cleanup(o,&o->command,deadline);
    if (closed!=OWNER_OK) { o->state=OWNER_FAULT; if (code==OWNER_OK) code=closed; }
    if (code==OWNER_OK && !remaining(deadline)) code=OWNER_TIMEOUT;
    return code;
}
static enum owner_code read_link(struct owner *o,bool up,int64_t deadline) {
    if (!remaining(deadline)) return OWNER_TIMEOUT;
    const uint64_t generation=o->generation,operation=o->last_operation;
    const owner_link_reader reader=o->read_link;
    void *const context=o->link_context;
    struct owner_link_observation observed={0};
    enum owner_code code=reader(context,generation,operation,deadline,&observed);
    if (!remaining(deadline)) return OWNER_TIMEOUT;
    if (o->generation!=generation || o->last_operation!=operation ||
        o->read_link!=reader || o->link_context!=context) return OWNER_INVALID;
    if (code<OWNER_OK || code>OWNER_LINK) return OWNER_LINK;
    if (code!=OWNER_OK) return code;
    if (observed.generation!=generation || observed.operation!=operation) return OWNER_INVALID;
    if (observed.system_errno || observed.close_errno) return OWNER_LINK;
    return ((observed.flags&IFF_UP)!=0)==up ? OWNER_OK : OWNER_LINK;
}
static enum owner_code link_command(struct owner *o,bool up,int64_t deadline) {
    const uint64_t generation=o->generation,operation=o->last_operation;
    char *argv[]={o->ip,"link","set","dev","wlan0",up?"up":"down",NULL};
    enum owner_code code=command(o,argv,"",deadline);
    if (code!=OWNER_OK) return code;
    if (o->generation!=generation || o->last_operation!=operation) return OWNER_INVALID;
    return read_link(o,up,deadline);
}
static enum owner_code control_command(struct owner *o,bool ping,int64_t deadline) {
    char *argv[]={o->cli,"-p",o->control,"-i","wlan0",ping?"ping":"disconnect",NULL};
    return command(o,argv,ping?"PONG\n":"OK\n",deadline);
}
static enum owner_code activate(struct owner *o,int64_t deadline) {
    if (o->state==OWNER_FAULT || o->command.pid) return OWNER_FAULTED;
    if (o->state==OWNER_ON) {
        enum owner_code code=check_supp(o,deadline);
        if (code==OWNER_OK) code=read_link(o,true,deadline);
        if (code==OWNER_OK) code=check_supp(o,deadline);
        if (code!=OWNER_OK) o->state=OWNER_FAULT;
        return code;
    }
    if (o->supp_generation==UINT64_MAX) return OWNER_INVALID;
    if (!o->supp.pid) {
        struct stat st;
        if (lstat(o->peer,&st)==0 || errno!=ENOENT) return OWNER_INVALID;
    }
    o->state=OWNER_STARTING;
    enum owner_code code=link_command(o,true,deadline);
    if (code==OWNER_OK && !remaining(deadline)) code=OWNER_TIMEOUT;
    if (code==OWNER_OK && !o->supp.pid) {
        char *argv[]={o->supplicant,"-i","wlan0","-D","nl80211","-c",o->config,NULL};
        o->supp_generation++;
        code=spawn(&o->supp,o->supplicant,argv);
        if (o->supp.pid) o->peer_pending=true;
    }
    if (code==OWNER_OK) {
        int64_t end=owner_now_ms()+COMMAND_LIMIT_MS;
        if (end>deadline) end=deadline;
        do {
            code=check_supp(o,end);
            if (code!=OWNER_OK) break;
            code=control_command(o,true,end);
            if (code!=OWNER_COMMAND) break;
            pause_until(end,10);
        } while (remaining(end)>REAP_RESERVE_MS);
    }
    if (code==OWNER_OK) code=check_supp(o,deadline);
    if (code==OWNER_OK) code=snapshot_peer(o);
    if (code==OWNER_OK) code=read_link(o,true,deadline);
    if (code==OWNER_OK) code=check_supp(o,deadline);
    if (code==OWNER_OK && !remaining(deadline)) code=OWNER_TIMEOUT;
    if (code==OWNER_OK) { o->state=OWNER_ON;return code; }
    /* Activation failure never publishes ON; do not hide rollback failure. */
    enum owner_code down=link_command(o,false,deadline);
    enum owner_code closed=cleanup_supp(o,deadline);
    o->state=(down==OWNER_OK && closed==OWNER_OK && !o->command.pid) ?
              OWNER_STOPPED : OWNER_FAULT;
    return code;
}
static enum owner_code deactivate(struct owner *o,int64_t deadline) {
    if (o->state==OWNER_STOPPED) return OWNER_OK;
    if (o->state==OWNER_OFF) {
        enum owner_code code=check_supp(o,deadline);
        if (code==OWNER_OK) code=read_link(o,false,deadline);
        if (code==OWNER_OK) code=check_supp(o,deadline);
        if (code!=OWNER_OK) o->state=OWNER_FAULT;
        return code;
    }
    o->state=OWNER_STOPPING;
    enum owner_code code=OWNER_OK;
    if (o->supp.pid) {
        code=check_supp(o,deadline);
        if (code==OWNER_OK) code=control_command(o,false,deadline);
    }
    enum owner_code down=link_command(o,false,deadline);
    if (code==OWNER_OK) code=down;
    if (code==OWNER_OK) code=o->supp.pid ? check_supp(o,deadline) : OWNER_CHILD;
    o->state=code==OWNER_OK ? OWNER_OFF : OWNER_FAULT;
    return code;
}
struct owner_result owner_call(struct owner *o,unsigned operation,uint64_t id,int64_t deadline) {
    if (!o || !o->generation) return (struct owner_result){.code=OWNER_INVALID,.state=OWNER_FAULT,.ready=false};
    if (operation<OWNER_ACTIVATE || operation>OWNER_STOP || id==0 ||
        id!=o->last_operation+1 || (id==UINT64_MAX && operation!=OWNER_STOP))
        return (struct owner_result){.code=OWNER_INVALID,.state=o->state,.ready=false};
    o->last_operation=id;
    if (owner_now_ms()<0 || !remaining(deadline))
        return (struct owner_result){.code=OWNER_TIMEOUT,.state=o->state,.ready=false};
    enum owner_code code=OWNER_OK;
    if (operation==OWNER_ACTIVATE) code=activate(o,deadline);
    else if (operation==OWNER_DEACTIVATE) code=deactivate(o,deadline);
    else if (operation==OWNER_STATUS) {
        if (o->supp.pid) code=check_supp(o,deadline);
        if (o->state==OWNER_FAULT && code==OWNER_OK) code=OWNER_FAULTED;
        if (code==OWNER_OK && (o->state==OWNER_ON || o->state==OWNER_OFF)) {
            code=read_link(o,o->state==OWNER_ON,deadline);
            if (code==OWNER_OK) code=check_supp(o,deadline);
            if (code!=OWNER_OK) o->state=OWNER_FAULT;
        }
    } else {
        /* Cleanup is attempted even after a failed disconnect/link-down. */
        enum owner_code command_closed=cleanup(o,&o->command,deadline);
        code=o->supp.pid ? deactivate(o,deadline) :
             o->state==OWNER_STOPPED ? OWNER_OK : link_command(o,false,deadline);
        enum owner_code supp_closed=cleanup_supp(o,deadline);
        if (code==OWNER_OK) code=command_closed;
        if (code==OWNER_OK) code=supp_closed;
        o->state=code==OWNER_OK && !o->supp.pid && !o->command.pid ?
                 OWNER_STOPPED : OWNER_FAULT;
    }
    if (code==OWNER_OK && !remaining(deadline)) {
        code=OWNER_TIMEOUT;
        if (operation!=OWNER_STATUS) o->state=OWNER_FAULT;
    }
    return (struct owner_result){.code=code,.state=o->state,.ready=false};
}
