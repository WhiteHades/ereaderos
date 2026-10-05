/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ereaderos-power-policy.h"
#include <stddef.h>

void ereaderos_power_init(struct ereaderos_power_state *state)
{
    if (state != NULL)
        *state = (struct ereaderos_power_state){
            .stage = EREAD_POWER_ACTIVE, .next_transaction = 1
        };
}

enum ereaderos_power_transition ereaderos_power_step(
    const struct ereaderos_power_state *state,
    const struct ereaderos_power_policy *policy,
    const struct ereaderos_power_event *event,
    struct ereaderos_power_result *out)
{
    if (state == NULL || policy == NULL || event == NULL || out == NULL)
        return EREAD_POWER_INVALID;
    /* Copy inputs before writing out, allowing out.state to alias state. */
    struct ereaderos_power_state next = *state;
    const struct ereaderos_power_policy rules = *policy;
    const struct ereaderos_power_event input = *event;
    *out = (struct ereaderos_power_result){.state = next};
    if (next.stage < EREAD_POWER_ACTIVE || next.stage > EREAD_POWER_FAULT ||
        input.kind < EREAD_POWER_IDLE || input.kind > EREAD_POWER_RECOVERED ||
        (next.stage == EREAD_POWER_ACTIVE && next.transaction != 0) ||
        (next.stage != EREAD_POWER_ACTIVE && next.transaction == 0))
        return EREAD_POWER_INVALID;

    if (input.kind == EREAD_POWER_IDLE || input.kind == EREAD_POWER_MANUAL) {
        if (input.transaction != 0) return EREAD_POWER_INVALID;
        if (next.stage != EREAD_POWER_ACTIVE) return EREAD_POWER_BUSY;
        if (rules.storage_busy ||
            (input.kind == EREAD_POWER_IDLE && rules.development_awake))
            return EREAD_POWER_BLOCKED;
        if (next.next_transaction == 0) return EREAD_POWER_INVALID;
        next.transaction = next.next_transaction;
        next.automatic_request = input.kind == EREAD_POWER_IDLE;
        next.next_transaction = next.transaction == UINT64_MAX
            ? 0 : next.transaction + 1;
        next.stage = EREAD_POWER_SAVING;
        out->action = EREAD_POWER_SAVE;
    } else {
        if (next.stage == EREAD_POWER_ACTIVE || input.transaction == 0 ||
            input.transaction != next.transaction)
            return EREAD_POWER_IGNORED;
        if (input.kind == EREAD_POWER_FAILURE) {
            if (input.failed_stage != next.stage) return EREAD_POWER_IGNORED;
            if (next.stage == EREAD_POWER_FAULT) return EREAD_POWER_IGNORED;
            if (next.stage == EREAD_POWER_RESTORING) {
                next.stage = EREAD_POWER_FAULT;
            } else {
                next.stage = EREAD_POWER_RESTORING;
                out->action = EREAD_POWER_RESTORE;
            }
        } else if (input.kind == EREAD_POWER_RECOVERED &&
                   next.stage == EREAD_POWER_FAULT) {
            next.stage = EREAD_POWER_ACTIVE;
            next.transaction = 0;
            next.automatic_request = false;
        } else if (input.kind == EREAD_POWER_RESTORED &&
                   next.stage == EREAD_POWER_RESTORING) {
            next.stage = EREAD_POWER_ACTIVE;
            next.transaction = 0;
            next.automatic_request = false;
        } else if (input.kind == EREAD_POWER_SUSPEND_RETURNED &&
                   next.stage == EREAD_POWER_SUSPENDING) {
            next.stage = EREAD_POWER_RESTORING;
            out->action = EREAD_POWER_RESTORE;
        } else if (input.kind == EREAD_POWER_CANCEL) {
            if (next.stage == EREAD_POWER_SUSPENDING ||
                next.stage == EREAD_POWER_FAULT)
                return EREAD_POWER_BUSY;
            if (next.stage == EREAD_POWER_RESTORING) return EREAD_POWER_IGNORED;
            next.stage = EREAD_POWER_RESTORING;
            out->action = EREAD_POWER_RESTORE;
        } else {
            enum ereaderos_power_event_kind expected;
            switch (next.stage) {
            case EREAD_POWER_SAVING: expected = EREAD_POWER_SAVED; break;
            case EREAD_POWER_DRAINING: expected = EREAD_POWER_DISPLAY_READY; break;
            case EREAD_POWER_DARKENING: expected = EREAD_POWER_LIGHT_READY; break;
            case EREAD_POWER_ARMING_WAKE: expected = EREAD_POWER_WAKE_READY; break;
            default: return EREAD_POWER_IGNORED;
            }
            if (input.kind != expected) return EREAD_POWER_IGNORED;
            if (rules.storage_busy ||
                (rules.development_awake && next.automatic_request)) {
                next.stage = EREAD_POWER_RESTORING;
                out->action = EREAD_POWER_RESTORE;
            } else {
                switch (next.stage) {
                case EREAD_POWER_SAVING:
                    next.stage = EREAD_POWER_DRAINING;
                    out->action = EREAD_POWER_DRAIN;
                    break;
                case EREAD_POWER_DRAINING:
                    next.stage = EREAD_POWER_DARKENING;
                    out->action = EREAD_POWER_LIGHT_OFF;
                    break;
                case EREAD_POWER_DARKENING:
                    next.stage = EREAD_POWER_ARMING_WAKE;
                    out->action = EREAD_POWER_ARM_WAKE;
                    break;
                case EREAD_POWER_ARMING_WAKE:
                    next.stage = EREAD_POWER_SUSPENDING;
                    out->action = EREAD_POWER_SUSPEND;
                    break;
                default: return EREAD_POWER_INVALID;
                }
            }
        }
    }
    out->state = next;
    return EREAD_POWER_ADVANCED;
}
