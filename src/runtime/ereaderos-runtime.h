/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_RUNTIME_H
#define EREADEROS_RUNTIME_H

#include "ereaderos-home.h"

#include <signal.h>

struct ereaderos_input {
    int fd, min_x, max_x, min_y, max_y, slots;
};

double ereaderos_now(void);
int ereaderos_input_open(const char *path, int replay,
                         struct ereaderos_input *input,
                         struct ereaderos_touch *touch);
int ereaderos_input_sync(int replay, const struct ereaderos_input *input,
                         struct ereaderos_touch *touch);
int ereaderos_input_close(struct ereaderos_input *input);
int ereaderos_hit_action(const struct ereaderos_geometry *geometry,
                         const struct ereaderos_input *input,
                         int raw_x, int raw_y);
/* Returns the app exit status. Sets result to zero on entry, or to the
 * parent stop/deadline status when parent termination is requested. Confirmation
 * is independent of the app status and covers managed process teardown only.
 * A caller must fail closed without confirmation and validate fresh devices
 * before resuming. Parent cancellation still prevents reopening. */
int ereaderos_run_app(const char *manager, const char *program,
                      const char *argument, double deadline,
                      volatile sig_atomic_t *stop, int *result,
                      int *cleanup_confirmed);

#endif
