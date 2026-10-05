/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_POWER_CYCLE_H
#define EREADEROS_POWER_CYCLE_H
#include "ereaderos-power-policy.h"
#include "ereaderos-power-light.h"
#include "ereaderos-power-kernel.h"
#include <signal.h>

enum ereaderos_power_cycle_error {
    EREAD_CYCLE_OK, EREAD_CYCLE_ARGUMENT, EREAD_CYCLE_BUSY,
    EREAD_CYCLE_BLOCKED, EREAD_CYCLE_ACTION, EREAD_CYCLE_RESTORE,
    EREAD_CYCLE_CANCELLED
};
struct ereaderos_power_hooks {
    int (*save)(void *context);
    int (*drain)(void *context);
    int (*verify_wake)(void *context);
    int (*restore)(void *context);
    void *context;
};
struct ereaderos_power_cycle {
    struct ereaderos_power_state state;
    struct ereaderos_power_light light;
    struct ereaderos_power_kernel kernel;
    enum ereaderos_power_stage failed_stage;
    bool kernel_cancel_uncertain;
};

void ereaderos_power_cycle_init(struct ereaderos_power_cycle *cycle);
/* Caller owns initialized storage and exclusive power/display/app control.
 * Hooks return zero ONLY on verified completion; nonzero aborts preparation.
 * Save must report durable results; drain must confirm panel completion;
 * verify_wake must qualify actual board wake sources. Restore is idempotent
 * and undoes partially acquired app/display/network/input state. It may
 * release application quiescence only after all such state is verified ready,
 * and returns zero only after that confirmation. The cycle cancels the kernel
 * lease and verifies native light restoration before calling Restore. A failed
 * native restoration suppresses that callback and retains recovery state. If
 * kernel cancellation or entry reports an error after consuming its descriptor,
 * the cycle keeps cancellation uncertain and suppresses Restore in recovery;
 * this interface cannot safely revalidate that consumed kernel lease. A failed
 * callback does not prevent native hardware restoration. No callback may
 * mutate cycle, transfer storage ownership or recursively invoke this interface.
 *
 * Run synchronously in the supervised worker required by power-kernel.h.
 * All preparation callbacks need bounded execution and cancellation there.
 * Policy is copied at entry; the owner serializes storage/development-policy
 * changes until return, or has its callbacks reject the pending preparation.
 * prepare_only executes complete preparation/restoration without entering
 * kernel sleep. This mode proves handover, not suspend. Run consumes a unique
 * policy token; failed restoration retains FAULT and snapshots for recover.
 * The caller retains storage, hooks/context and trusted root through recovery.
 * Recover retries restoration without recapture or another suspend attempt.
 * Never reinitialize an occupied/faulted cycle to discard recovery state.
 * No heap allocation. Root defaults to /sys; qualification roots use native I/O.
 */
[[nodiscard]] enum ereaderos_power_cycle_error ereaderos_power_cycle_run(
    const char *root, bool manual, bool prepare_only,
    const struct ereaderos_power_policy *policy,
    const struct ereaderos_power_hooks *hooks, struct ereaderos_power_cycle *cycle);
/* Cancellation belongs to the supervising worker. The borrowed signal-safe
 * scalar stays alive through run; only its signal handler may set it during
 * preparation. Observe it between preparation actions, including immediately
 * before kernel entry. Do not reset it during a run. A signal after that final
 * check cannot revoke an already committed syscall. Repeated non-SA_RESTART
 * interrupts and external deadlines remain the supervisor's responsibility.
 * Cancellation never skips restoration; failed restoration retains FAULT.
 * CANCELLED means preparation stopped and verified restoration finished.
 */
[[nodiscard]] enum ereaderos_power_cycle_error ereaderos_power_cycle_run_cancel(
    const char *root, bool manual, bool prepare_only,
    const struct ereaderos_power_policy *policy,
    const struct ereaderos_power_hooks *hooks, struct ereaderos_power_cycle *cycle,
    const volatile sig_atomic_t *cancelled);
[[nodiscard]] enum ereaderos_power_cycle_error ereaderos_power_cycle_recover(
    const char *root, const struct ereaderos_power_hooks *hooks,
    struct ereaderos_power_cycle *cycle);
#endif
