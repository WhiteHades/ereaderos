/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PRIVATE_WLAN_LINK_READBACK_H
#define PRIVATE_WLAN_LINK_READBACK_H
#include "owner.h"
/* No interface/configuration parameter. Reads administrative flags of wlan0.
 * A successful snapshot is not association, RUNNING, DHCP or readiness.
 * No retries of ioctl/close. Caller rejects expired/stale snapshots. */
enum owner_code owner_ioctl_link_read(void *,uint64_t,uint64_t,int64_t,
                                     struct owner_link_observation *);
#endif
