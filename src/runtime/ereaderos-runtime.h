/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_RUNTIME_H
#define EREADEROS_RUNTIME_H

#include "ereaderos-home.h"

#include <signal.h>

struct ereaderos_input {
    int fd, min_x, max_x, min_y, max_y, slots;
};

double ereaderos_now(void);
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
/* Returns the app exit status. Sets result to zero on entry, or to the
 * parent stop/deadline status, or 125 for a parent infrastructure error. Confirmation
 * is independent of the app status and covers managed process teardown only.
 * A caller must fail closed without confirmation and validate fresh devices
 * before resuming. Parent cancellation or an infrastructure error prevents
 * reopening even when graceful manager teardown has been confirmed. Failure
 * cleanup never forcibly kills the manager that owns the app tree. The caller
 * is single threaded and exclusively owns direct child reaping and its signal
 * mask. A private stack object owns session descriptors and manager identity;
 * its implementation is shared by Home, Files and Settings. */
int ereaderos_run_app(const char *manager, const char *program,
                      const char *argument, double deadline,
                      volatile sig_atomic_t *stop, int *result,
                      int *cleanup_confirmed);

/* Controlled form with an exclusively owned app-side power endpoint. Takes
 * ownership of app_fd on entry and closes it on success or failure, including
 * validation failures for descriptors >=3. Never pass a borrowed UI Input or
 * controller descriptor. -1 selects the existing uncontrolled launch; other
 * values below 3 are rejected without closing standard streams. The valid
 * endpoint is connected AF_UNIX/SOCK_SEQPACKET, nonblocking, and below 1024.
 * Caller owns the peer and sets it CLOEXEC before entering this function.
 * No parent/manager copy of app_fd survives app startup. The controller and
 * its worker lifetime remain caller responsibilities; EOF is not teardown
 * proof. Caller must serialize foreground ownership and finish hardware
 * restoration before it resumes a freshly acquired foreground display. */
int ereaderos_run_app_power(const char *manager, const char *program,
                            const char *argument, double deadline,
                            volatile sig_atomic_t *stop, int *result,
                            int *cleanup_confirmed, int app_fd);

#endif
