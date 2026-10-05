/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_POWER_KERNEL_H
#define EREADEROS_POWER_KERNEL_H
#include "ereaderos-c23.h"
#include <stdint.h>

enum ereaderos_power_kernel_error {
    EREAD_KERNEL_OK, EREAD_KERNEL_ARGUMENT, EREAD_KERNEL_BUSY,
    EREAD_KERNEL_STALE, EREAD_KERNEL_IO, EREAD_KERNEL_FORMAT,
    EREAD_KERNEL_UNSUPPORTED
};
struct ereaderos_power_kernel {
    uint64_t transaction;
    uint32_t wake_count;
    int directory_fd;
};

void ereaderos_power_kernel_init(struct ereaderos_power_kernel *kernel);
/* Initialized caller-owned transaction; no heap allocations. Root defaults to
 * /sys. Caller supplies a trusted stable tree and exclusive power ownership.
 * Capture verifies mem support and reads wakeup_count BEFORE save/drain/light
 * preparation. Its read may block in the kernel: run in a supervised worker
 * with interrupting, non-SA_RESTART signals for cancellation/deadlines. Repeat
 * delivery until the worker completes: one signal before read cannot cancel a
 * subsequent blocking read. Signal handlers must not mutate this transaction.
 * No EINTR retry. Do not reinitialize an occupied transaction or reuse tokens.
 * Enter is called only AFTER all preparation and wake sources are confirmed.
 * It writes the captured count once, then writes mem only if that succeeds.
 * The pinned power-directory FD prevents caller path changes between stages.
 * Both enter and cancel consume the transaction and close its FD, including
 * on I/O failure. Wrong tokens leave it unchanged. Enter may block until wake;
 * its successful return means syscall completion, not proof of real sleep.
 * Caller always restores acquired hardware/app state on return or failure.
 * Calls on one object must not overlap. No fork/exec with an occupied object.
 */
[[nodiscard]] enum ereaderos_power_kernel_error ereaderos_power_kernel_capture(
    const char *root, uint64_t transaction, struct ereaderos_power_kernel *kernel);
[[nodiscard]] enum ereaderos_power_kernel_error ereaderos_power_kernel_enter(
    uint64_t transaction, struct ereaderos_power_kernel *kernel);
[[nodiscard]] enum ereaderos_power_kernel_error ereaderos_power_kernel_cancel(
    uint64_t transaction, struct ereaderos_power_kernel *kernel);
#endif
