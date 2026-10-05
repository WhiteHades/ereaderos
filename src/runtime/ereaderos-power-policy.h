/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_POWER_POLICY_H
#define EREADEROS_POWER_POLICY_H
#include "ereaderos-c23.h"
#include <stdint.h>

enum ereaderos_power_stage {
    EREAD_POWER_ACTIVE, EREAD_POWER_SAVING, EREAD_POWER_DRAINING,
    EREAD_POWER_DARKENING, EREAD_POWER_ARMING_WAKE, EREAD_POWER_SUSPENDING,
    EREAD_POWER_RESTORING, EREAD_POWER_FAULT
};
enum ereaderos_power_action {
    EREAD_POWER_NONE, EREAD_POWER_SAVE, EREAD_POWER_DRAIN,
    EREAD_POWER_LIGHT_OFF, EREAD_POWER_ARM_WAKE, EREAD_POWER_SUSPEND,
    EREAD_POWER_RESTORE
};
enum ereaderos_power_event_kind {
    EREAD_POWER_IDLE, EREAD_POWER_MANUAL, EREAD_POWER_SAVED,
    EREAD_POWER_DISPLAY_READY, EREAD_POWER_LIGHT_READY, EREAD_POWER_WAKE_READY,
    EREAD_POWER_SUSPEND_RETURNED, EREAD_POWER_RESTORED,
    EREAD_POWER_FAILURE, EREAD_POWER_CANCEL, EREAD_POWER_RECOVERED
};
enum ereaderos_power_transition {
    EREAD_POWER_ADVANCED, EREAD_POWER_IGNORED, EREAD_POWER_BLOCKED,
    EREAD_POWER_BUSY, EREAD_POWER_INVALID
};
struct ereaderos_power_policy {
    bool development_awake; /* Blocks automatic idle sleep only. */
    bool storage_busy; /* Blocks sleep during storage handover or export. */
};
struct ereaderos_power_state {
    enum ereaderos_power_stage stage;
    uint64_t transaction;
    uint64_t next_transaction;
    bool automatic_request;
};
struct ereaderos_power_event {
    enum ereaderos_power_event_kind kind;
    uint64_t transaction; /* Requests use zero; acknowledgements use current ID. */
    enum ereaderos_power_stage failed_stage; /* FAILURE identifies its action. */
};
struct ereaderos_power_result {
    struct ereaderos_power_state state;
    enum ereaderos_power_action action;
};

void ereaderos_power_init(struct ereaderos_power_state *state);

/* Pure policy, with caller-owned values and no allocation or hardware effects.
 * The caller assigns result.state after each successful call and executes its
 * one requested action exactly once. An adapter must bound each action, then
 * acknowledge completion with the transaction ID or send FAILURE with that
 * action's stage on error or timeout. Only SUSPEND_RETURNED acknowledges the blocking kernel suspend call
 * returning after wake. It is not evidence that sleep happened successfully.
 * RESTORE must undo acquired display/light/network/input state, even if SAVE
 * failed. A failed restore enters FAULT: only externally verified RECOVERED
 * can clear it. Storage ownership must never be transferred before ACTIVE.
 *
 * Delayed or out-of-order acknowledgements are ignored. Requests while busy
 * are rejected; CANCEL cannot revoke an already committed suspend syscall.
 * On invalid non-null input, out receives the unchanged state and no action.
 * Invalid null input leaves out untouched. ID exhaustion rejects new sleep.
 * O(1) time and space. Separate adapters provide actual kernel/board support.
 */
[[nodiscard]] enum ereaderos_power_transition ereaderos_power_step(
    const struct ereaderos_power_state *state,
    const struct ereaderos_power_policy *policy,
    const struct ereaderos_power_event *event,
    struct ereaderos_power_result *out);
#endif
