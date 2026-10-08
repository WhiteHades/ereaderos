/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PRIVATE_WLAN_OWNER_H
#define PRIVATE_WLAN_OWNER_H
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
enum owner_code { OWNER_OK,OWNER_INVALID,OWNER_COMMAND,OWNER_TIMEOUT,
                  OWNER_PROTOCOL,OWNER_CHILD,OWNER_CLEANUP,OWNER_FAULTED,OWNER_LINK };
/* ON is logical interface/control activation, never network readiness. */
enum owner_state { OWNER_STOPPED,OWNER_STARTING,OWNER_ON,OWNER_OFF,
                   OWNER_STOPPING,OWNER_FAULT };
enum owner_operation { OWNER_ACTIVATE=1,OWNER_DEACTIVATE,OWNER_STATUS,OWNER_STOP };
/* Private trusted configuration, never accepted over production IPC.
 * The caller provides exclusive child supervision in this foreground process.
 * Operation IDs start at 1 and increase by exactly one; no wrap.
 * Init is called once on unused storage. Paths and storage remain unchanged through stop/recovery. No concurrent calls.
 * Child executables must stay in their assigned process group; no daemonizing.
 */
struct owner_link_observation {
    uint64_t generation,operation;
    unsigned flags;
    int system_errno,close_errno;
};
/* Read-only synchronous driver. It must not mutate owner storage. Context and
 * function remain stable through recovery; results are generation checked. */
typedef enum owner_code (*owner_link_reader)(void *,uint64_t,uint64_t,int64_t,
                                            struct owner_link_observation *);
struct owner_config {
    const char *ip,*supplicant,*cli,*config,*control;
    owner_link_reader read_link;
    void *link_context;
};
struct owner_child { pid_t pid; int output; bool grouped; };
struct owner {
    enum owner_state state;
    uint64_t generation,last_operation,supp_generation;
    unsigned reaped;
    owner_link_reader read_link;
    void *link_context;
    bool peer_pending;
    dev_t peer_device;
    ino_t peer_inode;
    char peer[108];
    struct owner_child supp,command;
    char ip[512],supplicant[512],cli[512],config[512],control[104];
};
struct owner_result { enum owner_code code; enum owner_state state; bool ready; };
enum owner_code owner_init(struct owner *,const struct owner_config *,uint64_t);
struct owner_result owner_call(struct owner *,unsigned,uint64_t,int64_t);
int64_t owner_now_ms(void);
const char *owner_notice(enum owner_code);
#endif
