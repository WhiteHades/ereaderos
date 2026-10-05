/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ereaderos-power-cycle.h"
#include <stddef.h>

void ereaderos_power_cycle_init(struct ereaderos_power_cycle *cycle)
{
    if (!cycle) return;
    *cycle = (struct ereaderos_power_cycle){0};
    ereaderos_power_init(&cycle->state);
    ereaderos_power_light_init(&cycle->light);
    ereaderos_power_kernel_init(&cycle->kernel);
}

static bool hooks_valid(const struct ereaderos_power_hooks *hooks)
{
    return hooks && hooks->save && hooks->drain && hooks->verify_wake && hooks->restore;
}

static bool advance(struct ereaderos_power_cycle *cycle,
    const struct ereaderos_power_policy *policy, enum ereaderos_power_event_kind kind)
{
    struct ereaderos_power_event event = {
        .kind = kind, .transaction = cycle->state.transaction,
        .failed_stage = cycle->state.stage
    };
    struct ereaderos_power_result result;
    if (ereaderos_power_step(&cycle->state, policy, &event, &result) != EREAD_POWER_ADVANCED)
        return false;
    cycle->state = result.state;
    return true;
}

static bool restore(const char *root, const struct ereaderos_power_hooks *hooks,
    struct ereaderos_power_cycle *cycle)
{
    bool kernel_restored = !cycle->kernel_cancel_uncertain;
    if (cycle->kernel.transaction &&
        ereaderos_power_kernel_cancel(cycle->kernel.transaction, &cycle->kernel) != EREAD_KERNEL_OK) {
        cycle->kernel_cancel_uncertain = true;
        kernel_restored = false;
    }
    bool light_restored = true;
    struct ereaderos_frontlight_result hw = {0};
    if (cycle->light.transaction &&
        ereaderos_power_light_restore(root, cycle->light.transaction, &cycle->light, &hw) != EREAD_LIGHT_OK)
        light_restored = false;
    if (!kernel_restored || !light_restored) return false;
    return hooks->restore(hooks->context) == 0;
}

enum ereaderos_power_cycle_error ereaderos_power_cycle_recover(
    const char *root, const struct ereaderos_power_hooks *hooks,
    struct ereaderos_power_cycle *cycle)
{
    if (!cycle || !hooks_valid(hooks)) return EREAD_CYCLE_ARGUMENT;
    if (cycle->state.stage != EREAD_POWER_FAULT) return EREAD_CYCLE_BUSY;
    if (!restore(root, hooks, cycle)) return EREAD_CYCLE_RESTORE;
    const struct ereaderos_power_policy policy = {0};
    return advance(cycle, &policy, EREAD_POWER_RECOVERED) ? EREAD_CYCLE_OK : EREAD_CYCLE_RESTORE;
}

static bool cancellation_requested(const volatile sig_atomic_t *cancelled)
{
    return cancelled && *cancelled != 0;
}

enum ereaderos_power_cycle_error ereaderos_power_cycle_run_cancel(
    const char *root, bool manual, bool prepare_only,
    const struct ereaderos_power_policy *policy,
    const struct ereaderos_power_hooks *hooks, struct ereaderos_power_cycle *cycle,
    const volatile sig_atomic_t *cancelled)
{
    if (!cycle || !policy || !hooks_valid(hooks)) return EREAD_CYCLE_ARGUMENT;
    if (cycle->state.stage != EREAD_POWER_ACTIVE || cycle->light.transaction ||
        cycle->kernel.directory_fd != -1 || cycle->kernel.transaction)
        return EREAD_CYCLE_BUSY;
    if (cancellation_requested(cancelled)) return EREAD_CYCLE_CANCELLED;
    const struct ereaderos_power_policy rules = *policy;
    struct ereaderos_power_event request = {.kind = manual ? EREAD_POWER_MANUAL : EREAD_POWER_IDLE};
    struct ereaderos_power_result result;
    enum ereaderos_power_transition status = ereaderos_power_step(&cycle->state, &rules, &request, &result);
    if (status == EREAD_POWER_BLOCKED) return EREAD_CYCLE_BLOCKED;
    if (status != EREAD_POWER_ADVANCED) return EREAD_CYCLE_ARGUMENT;
    cycle->state = result.state;
    cycle->failed_stage = EREAD_POWER_ACTIVE;
    uint64_t token = cycle->state.transaction;
    bool preparation_cancelled = false;
    struct ereaderos_frontlight_result hw = {0};
    if (cancellation_requested(cancelled) ||
        ereaderos_power_kernel_capture(root, token, &cycle->kernel) != EREAD_KERNEL_OK ||
        cancellation_requested(cancelled) ||
        ereaderos_power_light_capture(root, token, &cycle->light, &hw) != EREAD_LIGHT_OK ||
        cancellation_requested(cancelled))
        goto failed;
    if (hooks->save(hooks->context) != 0 || cancellation_requested(cancelled)) goto failed;
    if (!advance(cycle, &rules, EREAD_POWER_SAVED)) goto failed;
    if (cancellation_requested(cancelled) || hooks->drain(hooks->context) != 0 ||
        cancellation_requested(cancelled)) goto failed;
    if (!advance(cycle, &rules, EREAD_POWER_DISPLAY_READY)) goto failed;
    if (cancellation_requested(cancelled) ||
        ereaderos_power_light_darken(root, token, &cycle->light, &hw) != EREAD_LIGHT_OK ||
        cancellation_requested(cancelled))
        goto failed;
    if (!advance(cycle, &rules, EREAD_POWER_LIGHT_READY)) goto failed;
    if (cancellation_requested(cancelled) || hooks->verify_wake(hooks->context) != 0 ||
        cancellation_requested(cancelled)) goto failed;
    if (prepare_only) {
        if (!advance(cycle, &rules, EREAD_POWER_CANCEL)) goto failed;
    } else {
        if (!advance(cycle, &rules, EREAD_POWER_WAKE_READY)) goto failed;
        if (cancellation_requested(cancelled)) goto failed;
        if (ereaderos_power_kernel_enter(token, &cycle->kernel) != EREAD_KERNEL_OK) {
            cycle->kernel_cancel_uncertain = true;
            goto failed;
        }
        if (!advance(cycle, &rules, EREAD_POWER_SUSPEND_RETURNED)) goto failed;
    }
    if (!restore(root, hooks, cycle)) goto restoration_failed;
    return advance(cycle, &rules, EREAD_POWER_RESTORED) ? EREAD_CYCLE_OK : EREAD_CYCLE_RESTORE;
failed:
    preparation_cancelled = cancellation_requested(cancelled);
    cycle->failed_stage = cycle->state.stage;
    if (!advance(cycle, &rules, EREAD_POWER_FAILURE)) return EREAD_CYCLE_RESTORE;
    if (!restore(root, hooks, cycle)) goto restoration_failed;
    if (!advance(cycle, &rules, EREAD_POWER_RESTORED)) return EREAD_CYCLE_RESTORE;
    return preparation_cancelled ? EREAD_CYCLE_CANCELLED : EREAD_CYCLE_ACTION;
restoration_failed:
    cycle->failed_stage = EREAD_POWER_RESTORING;
    (void)advance(cycle, &rules, EREAD_POWER_FAILURE);
    return EREAD_CYCLE_RESTORE;
}

enum ereaderos_power_cycle_error ereaderos_power_cycle_run(
    const char *root, bool manual, bool prepare_only,
    const struct ereaderos_power_policy *policy,
    const struct ereaderos_power_hooks *hooks, struct ereaderos_power_cycle *cycle)
{
    return ereaderos_power_cycle_run_cancel(root, manual, prepare_only, policy,
                                           hooks, cycle, NULL);
}
