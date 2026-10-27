/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_POWER_ALARM_H
#define EREADEROS_POWER_ALARM_H

#include "ereaderos-c23.h"
#include <stdint.h>
#include <sys/types.h>

enum ereaderos_power_alarm_error {
    EREAD_POWER_ALARM_OK,
    EREAD_POWER_ALARM_ARGUMENT,
    EREAD_POWER_ALARM_BUSY,
    EREAD_POWER_ALARM_STALE,
    EREAD_POWER_ALARM_ROOT,
    EREAD_POWER_ALARM_HARDWARE,
    EREAD_POWER_ALARM_FORMAT,
    EREAD_POWER_ALARM_UNSUPPORTED,
    EREAD_POWER_ALARM_CONFLICT,
    EREAD_POWER_ALARM_RANGE,
    EREAD_POWER_ALARM_EXPIRED
};

enum ereaderos_power_alarm_state {
    EREAD_POWER_ALARM_IDLE = 0,
    EREAD_POWER_ALARM_UNCERTAIN,
    EREAD_POWER_ALARM_ARMED
};

struct ereaderos_power_alarm {
    uint64_t transaction;
    dev_t root_device;
    ino_t root_inode;
    dev_t rtc_device;
    ino_t rtc_inode;
    uint64_t delay_seconds;
    int64_t expected_deadline;
    int64_t owned_deadline;
    enum ereaderos_power_alarm_state state;
};

enum {
    EREAD_POWER_ALARM_MIN_DELAY_SECONDS = 5,
    EREAD_POWER_ALARM_MAX_DELAY_SECONDS = 86400
};

void ereaderos_power_alarm_init(struct ereaderos_power_alarm *alarm);

/* Caller owns initialized storage and exclusive RTC alarm ownership. The
 * lease arms only replacement-kernel PW4 rtc0 SNVS wakealarm; it does not issue suspend or prove
 * that the board wakes from suspend. Root defaults to /sys. Qualification
 * roots use the same openat-based native I/O. The caller supplies a unique,
 * nonzero transaction token and a delay in the documented range. Only relative
 * delays are accepted; deadlines use the verified RTC's own epoch.
 *
 * The module pins the root and rtc0 directories for each call, checks their
 * identities across arm/cancel, and retains no descriptors or heap memory.
 * The caller must keep the trusted tree stable and serialize calls. Do not
 * reinitialize an occupied lease. A failed actuator write retains an
 * uncertain lease; cancel consumes it only if wakealarm is empty. A confirmed
 * lease is canceled only when wakealarm is empty or exactly equals the
 * accepted deadline. Foreign values and all failed cleanup paths retain state
 * for caller recovery. Run these synchronous sysfs operations off UI threads.
 * Verify rechecks root/RTC identity, enabled wakeup, exact alarm ownership and
 * RTC epoch immediately before a caller enters native mem; it returns the
 * remaining whole RTC seconds and leaves the output untouched on failure.
 * Attribute reads and actuator writes do not retry EINTR. Interrupted reads
 * return HARDWARE; occupied leases remain retained on failed verify/cancel.
 * The supervising worker must interrupt blocking I/O and retain cleanup state;
 * uninterruptible kernel waits cannot be bounded by this module.
 */
[[nodiscard]] enum ereaderos_power_alarm_error ereaderos_power_alarm_arm(
    const char *root, uint64_t transaction, uint64_t delay_seconds,
    struct ereaderos_power_alarm *alarm);
[[nodiscard]] enum ereaderos_power_alarm_error ereaderos_power_alarm_cancel(
    const char *root, uint64_t transaction,
    struct ereaderos_power_alarm *alarm);
[[nodiscard]] enum ereaderos_power_alarm_error ereaderos_power_alarm_verify(
    const char *root, uint64_t transaction,
    const struct ereaderos_power_alarm *alarm, uint64_t *remaining_seconds);

#endif
