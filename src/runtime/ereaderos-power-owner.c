/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-power-owner.h"
#include <limits.h>
#include <time.h>

static bool now_ms(uint64_t *out)
{
    struct timespec stamp;
    if (clock_gettime(CLOCK_MONOTONIC, &stamp) != 0 || stamp.tv_sec < 0 ||
        stamp.tv_nsec < 0 || stamp.tv_nsec >= 1000000000 ||
        (uint64_t)stamp.tv_sec > (UINT64_MAX - 999) / 1000) return false;
    *out = (uint64_t)stamp.tv_sec * 1000 + (uint64_t)stamp.tv_nsec / 1000000;
    return true;
}

enum ereaderos_power_owner_error ereaderos_power_owner_init(
    int app_fd, struct ereaderos_power_owner *out)
{
    if (!out) return EREAD_OWNER_ARGUMENT;
    if (ereaderos_app_power_configure(app_fd) != EREAD_APP_OK)
        return EREAD_OWNER_CHANNEL;
    *out = (struct ereaderos_power_owner){
        .app_fd = app_fd, .next_request = 1, .app_state = EREAD_OWNER_APP_ACTIVE
    };
    ereaderos_power_cycle_init(&out->cycle);
    ereaderos_power_alarm_init(&out->alarm);
    return EREAD_OWNER_OK;
}

static bool remaining(struct ereaderos_power_owner *owner, unsigned *out)
{
    uint64_t now;
    if (!now_ms(&now) || now >= owner->deadline_ms) return false;
    uint64_t budget = owner->deadline_ms - now;
    *out = budget > EREAD_OWNER_REQUEST_MS ? EREAD_OWNER_REQUEST_MS : (unsigned)budget;
    return true;
}

static bool cancellation_requested(const struct ereaderos_power_owner *owner)
{
    return owner->cancelled && *owner->cancelled != 0;
}

static int request(struct ereaderos_power_owner *owner, uint16_t operation)
{
    unsigned budget;
    if (operation != EREAD_APP_RESTORE && cancellation_requested(owner))
        return -1;
    if (owner->app_state == EREAD_OWNER_APP_UNCERTAIN ||
        owner->app_state == EREAD_OWNER_APP_STOPPED ||
        !owner->next_request || owner->next_request > INT32_MAX ||
        !remaining(owner, &budget)) return -1;
    const uint32_t id = owner->next_request++;
    const enum ereaderos_power_owner_app before = owner->app_state;
    /* A failed atomic send or receive does not prove what the peer observed. */
    owner->app_state = EREAD_OWNER_APP_UNCERTAIN;
    owner->last_ipc_error = ereaderos_app_power_send_request(owner->app_fd, operation, id);
    if (owner->last_ipc_error != EREAD_APP_OK) return -1;
    owner->last_ipc_error = ereaderos_app_power_receive_reply(owner->app_fd,
        operation, id, &owner->last_app_status, budget);
    if (owner->last_ipc_error != EREAD_APP_OK) return -1;
    unsigned unused;
    if (!remaining(owner, &unused)) {
        owner->last_ipc_error = EREAD_APP_TIMEOUT;
        return -1;
    }
    if (operation == EREAD_APP_SAVE)
        owner->app_state = owner->last_app_status == EREAD_APP_ACK ?
            EREAD_OWNER_APP_PAUSED : EREAD_OWNER_APP_ACTIVE;
    else if (operation == EREAD_APP_DRAIN)
        owner->app_state = before;
    else if (owner->last_app_status == EREAD_APP_ACK)
        owner->app_state = EREAD_OWNER_APP_ACTIVE;
    return owner->last_app_status == EREAD_APP_ACK ? 0 : -1;
}

static int save(void *context)
{
    struct ereaderos_power_owner *owner = context;
    uint64_t now;
    if (!now_ms(&now) || now > UINT64_MAX - EREAD_OWNER_LEASE_MS) return -1;
    owner->deadline_ms = now + EREAD_OWNER_LEASE_MS;
    return request(owner, EREAD_APP_SAVE);
}

static int drain(void *context)
{
    struct ereaderos_power_owner *owner = context;
    return owner->app_state == EREAD_OWNER_APP_PAUSED ?
        request(owner, EREAD_APP_DRAIN) : -1;
}

static int verify_wake(void *context)
{
    struct ereaderos_power_owner *owner = context;
    unsigned budget;
    if (cancellation_requested(owner) || !remaining(owner, &budget)) return -1;
    owner->last_alarm_error = ereaderos_power_alarm_arm(owner->root,
        owner->cycle.state.transaction, owner->wake_delay_seconds, &owner->alarm);
    if (owner->last_alarm_error != EREAD_POWER_ALARM_OK ||
        cancellation_requested(owner)) return -1;
    if (owner->platform && owner->platform->verify_wake(owner->platform->context) != 0)
        return -1;
    if (cancellation_requested(owner)) return -1;
    uint64_t seconds;
    owner->last_alarm_error = ereaderos_power_alarm_verify(owner->root,
        owner->cycle.state.transaction, &owner->alarm, &seconds);
    if (owner->last_alarm_error != EREAD_POWER_ALARM_OK ||
        seconds < EREAD_POWER_ALARM_MIN_DELAY_SECONDS ||
        !remaining(owner, &budget)) return -1;
    return 0;
}

static int restore(void *context)
{
    struct ereaderos_power_owner *owner = context;
    if (owner->alarm.transaction) {
        owner->last_alarm_error = ereaderos_power_alarm_cancel(owner->root,
            owner->alarm.transaction, &owner->alarm);
        if (owner->last_alarm_error != EREAD_POWER_ALARM_OK) return -1;
    }
    if (owner->platform && owner->platform->restore(owner->platform->context) != 0)
        return -1;
    if (owner->app_state == EREAD_OWNER_APP_ACTIVE ||
        owner->app_state == EREAD_OWNER_APP_STOPPED) return 0;
    return owner->app_state == EREAD_OWNER_APP_PAUSED ?
        request(owner, EREAD_APP_RESTORE) : -1;
}

static struct ereaderos_power_hooks hooks(struct ereaderos_power_owner *owner)
{
    return (struct ereaderos_power_hooks){save, drain, verify_wake, restore, owner};
}

enum ereaderos_power_cycle_error ereaderos_power_owner_run_cancel(
    const char *root, bool manual, bool prepare_only, uint64_t wake_delay_seconds,
    const struct ereaderos_power_policy *policy,
    const struct ereaderos_power_owner_platform *platform,
    struct ereaderos_power_owner *owner,
    const volatile sig_atomic_t *cancelled)
{
    if (!owner || !policy || wake_delay_seconds < EREAD_POWER_ALARM_MIN_DELAY_SECONDS ||
        wake_delay_seconds > EREAD_POWER_ALARM_MAX_DELAY_SECONDS)
        return EREAD_CYCLE_ARGUMENT;
    if ((!prepare_only && !platform) ||
        (platform && (!platform->verify_wake || !platform->restore)))
        return EREAD_CYCLE_ARGUMENT;
    if (owner->cycle.state.stage != EREAD_POWER_ACTIVE || owner->alarm.transaction ||
        owner->app_state != EREAD_OWNER_APP_ACTIVE) return EREAD_CYCLE_BUSY;
    /* Reserve all three IDs before touching hardware or sending SAVE. */
    if (!owner->next_request || owner->next_request > (uint32_t)INT32_MAX - 2)
        return EREAD_CYCLE_ARGUMENT;
    if (cancelled && *cancelled) return EREAD_CYCLE_CANCELLED;
    owner->root = root;
    owner->platform = platform;
    owner->wake_delay_seconds = wake_delay_seconds;
    owner->cancelled = cancelled;
    struct ereaderos_power_hooks callbacks = hooks(owner);
    return ereaderos_power_cycle_run_cancel(root, manual, prepare_only, policy,
                                            &callbacks, &owner->cycle, cancelled);
}

enum ereaderos_power_cycle_error ereaderos_power_owner_run(
    const char *root, bool manual, bool prepare_only, uint64_t wake_delay_seconds,
    const struct ereaderos_power_policy *policy,
    const struct ereaderos_power_owner_platform *platform,
    struct ereaderos_power_owner *owner)
{
    return ereaderos_power_owner_run_cancel(root, manual, prepare_only,
        wake_delay_seconds, policy, platform, owner, NULL);
}

enum ereaderos_power_cycle_error ereaderos_power_owner_recover(
    struct ereaderos_power_owner *owner)
{
    if (!owner) return EREAD_CYCLE_ARGUMENT;
    struct ereaderos_power_hooks callbacks = hooks(owner);
    return ereaderos_power_cycle_recover(owner->root, &callbacks, &owner->cycle);
}

bool ereaderos_power_owner_app_stop_required(const struct ereaderos_power_owner *owner)
{
    return owner && owner->cycle.state.stage == EREAD_POWER_FAULT &&
        (owner->app_state == EREAD_OWNER_APP_PAUSED ||
         owner->app_state == EREAD_OWNER_APP_UNCERTAIN);
}

enum ereaderos_power_owner_error ereaderos_power_owner_app_stopped(
    struct ereaderos_power_owner *owner)
{
    if (!owner) return EREAD_OWNER_ARGUMENT;
    if (!ereaderos_power_owner_app_stop_required(owner)) return EREAD_OWNER_BUSY;
    owner->app_state = EREAD_OWNER_APP_STOPPED;
    return EREAD_OWNER_OK;
}
