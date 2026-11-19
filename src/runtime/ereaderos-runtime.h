/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_RUNTIME_H
#define EREADEROS_RUNTIME_H

#include "ereaderos-home.h"

#include <poll.h>
#include <signal.h>
#include <stdint.h>

/* Native Reader status after saving and closing; nested launchers return Home. */
#define EREADEROS_APP_HOME_EXIT 88

struct ereaderos_input {
    int fd, min_x, max_x, min_y, max_y, slots;
};

double ereaderos_now(void);
/* Single-threaded UI wait; preserve the signal mask and avoid a stop/poll race. */
int ereaderos_poll_events(struct pollfd *descriptors, nfds_t count, int timeout,
                          const volatile sig_atomic_t *stop);
int ereaderos_poll_input(struct pollfd *descriptor, int timeout,
                         const volatile sig_atomic_t *stop);
/* NULL selects exactly one named Goodix among event0..7; keep its opened fd.
 * A supplied path selects only that device. Production nodes must be character
 * devices without a final symlink. Replay retains the explicit FIFO path.
 * Slots and the exact legacy/modern axis pair must validate before state sync.
 * The caller supplies a fresh input with fd=-1 and owns a successful fd. */
int ereaderos_input_open(const char *path, int replay,
                         struct ereaderos_input *input,
                         struct ereaderos_touch *touch);
int ereaderos_input_sync(int replay, const struct ereaderos_input *input,
                         struct ereaderos_touch *touch);
int ereaderos_input_close(struct ereaderos_input *input);
int ereaderos_hit_action(const struct ereaderos_geometry *geometry,
                         const struct ereaderos_input *input,
                         int raw_x, int raw_y);

#endif
