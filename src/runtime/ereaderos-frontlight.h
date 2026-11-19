/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_FRONTLIGHT_H
#define EREADEROS_FRONTLIGHT_H
#include "ereaderos-c23.h"

enum ereaderos_frontlight_error {
    EREAD_FL_OK = 0,
    EREAD_FL_ARGUMENT = 1,
    EREAD_FL_HARDWARE = 2,
    EREAD_FL_PATH = 3,
    EREAD_FL_WRITE = 4,
    EREAD_FL_VERIFY = 5
};

enum ereaderos_frontlight_outcome {
    EREAD_FL_UNCHANGED = 0,
    EREAD_FL_APPLIED = 1,
    EREAD_FL_RESTORED = 2,
    EREAD_FL_UNCERTAIN = 3
};

/* All members are ints so the same ABI can be consumed by LuaJIT FFI.
 * Unknown observations are -1. A failed setter retains its original error;
 * rollback_code/errno separately describe restoration failure, if any. */
struct ereaderos_frontlight_result {
    int code;
    int system_errno;
    int rollback_code;
    int rollback_errno;
    int outcome;
    int previous_raw;
    int requested_raw;
    int observed_raw;
    int observed_actual;
    int level;
};

static_assert(sizeof(struct ereaderos_frontlight_result) == 10 * sizeof(int),
              "frontlight result must preserve the LuaJIT FFI layout");

/* Explicitly selected PW4 me9 day profile, not device auto detection.
 * The caller must establish the supported model/profile before using this
 * interface. The kernel maximum must be 2047 and current brightness must
 * be settled and match the measured day mapping. NULL root selects /sys;
 * fixture roots exercise identical path checks. No LIPC or vendor utility
 * calls, mode changes, power operations, or persistent configuration writes.
 * Return 0 on verified success, -1 on failure. */
[[nodiscard]] int ereaderos_frontlight_pw4_day_get(const char *sysfs_root,
                                    struct ereaderos_frontlight_result *out);

/* Legal logical levels are 0..24. A possibly-applied failed write gets one
 * attempt to restore the exact original raw value while the kernel maximum
 * still confirms this profile. Each actuator write is attempted once, including
 * the separate rollback write. EINTR and short writes retain the original
 * failure and never trigger an implicit replay of that actuator command.
 * Verification requires three matching samples
 * within a 250ms retry window; kernel I/O itself cannot be time bounded here.
 * Success is the only permission to commit
 * an application cache/event. Inspect outcome after any error; process kill
 * or power loss cannot execute an in-process rollback. */
[[nodiscard]] int ereaderos_frontlight_pw4_day_set(const char *sysfs_root, int level,
                                    struct ereaderos_frontlight_result *out);

/* Native startup only, after the caller qualifies the device and driver.
 * Preserve mapped levels; normalize a settled, valid unmapped raw value to
 * off. The setter's verification and exact raw rollback rules still apply.
 * Normal get/set and power restoration remain strict about mapped levels. */
[[nodiscard]] int ereaderos_frontlight_pw4_day_initialize(const char *sysfs_root,
                                    struct ereaderos_frontlight_result *out);

#endif
