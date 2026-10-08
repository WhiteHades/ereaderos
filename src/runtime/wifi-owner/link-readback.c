/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "link-readback.h"
#include <errno.h>
#include <net/if.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#if __STDC_VERSION__ != 202311L
#error "This prototype requires final C23 mode"
#endif
static_assert(IFNAMSIZ>=sizeof("wlan0"));
static_assert(sizeof(struct ifreq)==32,"Qualified ARM32 ifreq ABI required");
static_assert(sizeof(((struct ifreq *)0)->ifr_flags)==sizeof(short));
enum owner_code owner_ioctl_link_read(void *context,uint64_t generation,uint64_t operation,
                                     int64_t deadline,struct owner_link_observation *out) {
    (void)context;
    if (!out) return OWNER_INVALID;
    memset(out,0,sizeof(*out));
    if (!generation || !operation) return OWNER_INVALID;
    int64_t now=owner_now_ms();
    if (now<0) {out->system_errno=EIO;return OWNER_LINK;}
    if (now>=deadline) return OWNER_TIMEOUT;
    int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
    if (fd<0) {out->system_errno=errno;return OWNER_LINK;}
    enum owner_code code=OWNER_OK;
    struct ifreq request={0};
    memcpy(request.ifr_name,"wlan0",sizeof("wlan0"));
    now=owner_now_ms();
    if (now<0) {out->system_errno=EIO;code=OWNER_LINK;}
    else if (now>=deadline) code=OWNER_TIMEOUT;
    else if (ioctl(fd,SIOCGIFFLAGS,&request)<0) {
        out->system_errno=errno;code=OWNER_LINK;
    }
    unsigned flags=(unsigned short)request.ifr_flags;
    /* Linux close consumes the descriptor even on EINTR. Do not retry. */
    int owned=fd;fd=-1;
    if (close(owned)<0) {
        out->close_errno=errno;
        if (code==OWNER_OK) code=OWNER_CLEANUP;
    }
    now=owner_now_ms();
    if (code==OWNER_OK && now<0) {out->system_errno=EIO;code=OWNER_LINK;}
    if (now>=deadline) code=OWNER_TIMEOUT;
    if (code==OWNER_OK) {
        out->generation=generation;out->operation=operation;out->flags=flags;
    }
    return code;
}
