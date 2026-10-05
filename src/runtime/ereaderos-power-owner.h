/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_POWER_OWNER_H
#define EREADEROS_POWER_OWNER_H
#include "ereaderos-power-cycle.h"
#include "ereaderos-power-alarm.h"
#include "ereaderos-power-app-ipc.h"

enum ereaderos_power_owner_error {
    EREAD_OWNER_OK, EREAD_OWNER_ARGUMENT, EREAD_OWNER_CHANNEL,
    EREAD_OWNER_BUSY
};
enum ereaderos_power_owner_app {
    EREAD_OWNER_APP_ACTIVE, EREAD_OWNER_APP_PAUSED,
    EREAD_OWNER_APP_UNCERTAIN, EREAD_OWNER_APP_STOPPED
};
enum {
    EREAD_OWNER_LEASE_MS = 25000,
    EREAD_OWNER_REQUEST_MS = 5000
};
struct ereaderos_power_owner_platform {
    int (*verify_wake)(void *context);
    int (*restore)(void *context);
    void *context;
};
struct ereaderos_power_owner {
    struct ereaderos_power_cycle cycle;
    struct ereaderos_power_alarm alarm;
    int app_fd; /* Borrowed; never closed or duplicated by this module. */
    uint32_t next_request;
    uint64_t deadline_ms;
    uint64_t wake_delay_seconds;
    const char *root; /* Borrowed and stable through run/recovery. */
    const struct ereaderos_power_owner_platform *platform; /* Borrowed. */
    const volatile sig_atomic_t *cancelled; /* Borrowed worker signal flag. */
    enum ereaderos_power_owner_app app_state;
    enum ereaderos_app_power_error last_ipc_error;
    enum ereaderos_power_alarm_error last_alarm_error;
    uint16_t last_app_status;
};

/* Initialize fresh caller-owned storage only. Configure the exclusively owned
 * broker endpoint of a connected nonblocking local SOCK_SEQPACKET pair. On
 * error, out is unchanged. No heap allocation or retained native descriptors.
 * Never reinitialize occupied/faulted storage or reuse a channel's IDs. The
 * caller keeps this FD open, unreused and exclusive through recovery.
 */
[[nodiscard]] enum ereaderos_power_owner_error ereaderos_power_owner_init(
    int app_fd, struct ereaderos_power_owner *out);

/* This binding executes real checked app SAVE/DRAIN/RESTORE and an owned RTC
 * lease through the native cycle. It does not launch, supervise or stop apps.
 * The caller supplies exclusive app/display/power/RTC ownership and stable
 * trusted sysfs; all calls are serialized. root defaults to /sys and is borrowed
 * through recovery. Policy is fixed during a run. Manual requests still respect
 * storage exclusion. IDs are reserved before any action, with no wrap or reuse.
 *
 * Run in the supervised worker required by power-kernel.h. The owner uses one
 * 25-second monotonic app budget, starting before SAVE, and bounded 5-second
 * request waits. The caller must also bound/interrupt native blocking I/O and
 * restore or terminate/reap the foreground app before its 30-second lease
 * expires. Never kill an occupied worker or assume IPC EOF means app teardown.
 * Platform callbacks and their context remain alive and unchanged through
 * recovery. verify_wake returns zero only after checking qualified board wake
 * sources, active worker supervision and quiesced network/input/display state.
 * restore is idempotent and returns zero only after those platform resources
 * are ready. Both are bounded, serialized and forbidden to mutate the owner.
 *
 * Native kernel/light restoration precedes alarm cancellation and app release.
 * Any uncertain send/reply prevents additional messages on that channel.
 * Failed SAVE aborts without pausing; failed DRAIN is restored while paused.
 * A failed native or app restoration retains FAULT. Recover uses the retained
 * snapshots and deadline, never recaptures or enters sleep again.
 *
 * prepare_only runs component preparation/restoration without kernel mem; NULL
 * platform permits this component-only mode, not full board qualification.
 * Actual sleep requires both platform callbacks and rejects their absence before
 * effects. RTC acceptance alone does not prove board wake or worker supervision.
 * No caller may mutate this storage
 * or fork/exec with an occupied native transaction.
 */
[[nodiscard]] enum ereaderos_power_cycle_error ereaderos_power_owner_run(
    const char *root, bool manual, bool prepare_only, uint64_t wake_delay_seconds,
    const struct ereaderos_power_policy *policy,
    const struct ereaderos_power_owner_platform *platform,
    struct ereaderos_power_owner *owner);
/* Same ownership and supervision contract as run. NULL preserves legacy
 * behavior. A non-NULL flag stays alive through run/recovery and must not be
 * reset during preparation. Cancellation prevents new SAVE/DRAIN requests;
 * restoration and recovery deliberately ignore it. CANCELLED never hides
 * native or IPC uncertainty: failed cleanup still retains FAULT.
 */
[[nodiscard]] enum ereaderos_power_cycle_error ereaderos_power_owner_run_cancel(
    const char *root, bool manual, bool prepare_only, uint64_t wake_delay_seconds,
    const struct ereaderos_power_policy *policy,
    const struct ereaderos_power_owner_platform *platform,
    struct ereaderos_power_owner *owner,
    const volatile sig_atomic_t *cancelled);
[[nodiscard]] enum ereaderos_power_cycle_error ereaderos_power_owner_recover(
    struct ereaderos_power_owner *owner);

/* True means app teardown is required to avoid unverified UI resumption during
 * FAULT. The caller can attempt prompt recovery first, within the SAME deadline.
 * app_stopped acknowledges externally VERIFIED manager cleanup (confirmation
 * byte plus EOF and completed process teardown), not a request to kill an app.
 * It lets subsequent recovery omit app IPC after native cleanup; it never clears
 * native faults or claims recovery. The stopped channel cannot be used again.
 */
[[nodiscard]] bool ereaderos_power_owner_app_stop_required(
    const struct ereaderos_power_owner *owner);
[[nodiscard]] enum ereaderos_power_owner_error ereaderos_power_owner_app_stopped(
    struct ereaderos_power_owner *owner);
#endif
