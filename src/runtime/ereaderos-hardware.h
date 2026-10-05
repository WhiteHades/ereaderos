/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREAD_EROS_HARDWARE_H
#define EREAD_EROS_HARDWARE_H
#include "ereaderos-c23.h"

enum ereaderos_hardware_error {
    EREAD_HARDWARE_OK = 0,
    EREAD_HARDWARE_ARGUMENT,
    EREAD_HARDWARE_PATH,
    EREAD_HARDWARE_IO,
    EREAD_HARDWARE_TOO_LONG,
    EREAD_HARDWARE_MALFORMED,
    EREAD_HARDWARE_RANGE
};

struct ereaderos_hardware_field_error {
    enum ereaderos_hardware_error code;
    int system_errno;
};

enum ereaderos_battery_status {
    EREAD_BATTERY_UNKNOWN = 0,
    EREAD_BATTERY_CHARGING,
    EREAD_BATTERY_DISCHARGING,
    EREAD_BATTERY_NOT_CHARGING,
    EREAD_BATTERY_FULL
};

struct ereaderos_pw4_battery {
    int capacity_percent; /* Valid only when capacity_error.code == OK. */
    int charging;         /* 0 or 1; valid only when charging_error.code == OK. */
    enum ereaderos_battery_status status; /* Valid only when status_error.code == OK. */
    struct ereaderos_hardware_field_error capacity_error;
    struct ereaderos_hardware_field_error charging_error;
    struct ereaderos_hardware_field_error status_error;
};

struct ereaderos_pw4_backlight {
    int brightness;        /* Valid only when brightness_error.code == OK. */
    int actual_brightness; /* Valid only when actual_error.code == OK. */
    int max_brightness;    /* Valid only when max_error.code == OK. */
    struct ereaderos_hardware_field_error brightness_error;
    struct ereaderos_hardware_field_error actual_error;
    struct ereaderos_hardware_field_error max_error;
};

/*
 * Read only the PW4 bd71827_bat sysfs telemetry. Passing NULL selects /sys;
 * another root exists only to let filesystem fixtures exercise the same path
 * resolution and parser. No LIPC calls or writes are performed.
 *
 * Returns 0 when all three fields are valid, -1 otherwise. On partial failure,
 * each field's error remains independently available in `out`.
 * Attribute reads do not retry EINTR; that field reports IO/EINTR. The caller
 * supervises blocking kernel I/O and may request a fresh read after recovery.
 */
[[nodiscard]] int ereaderos_hardware_read_pw4_battery(const char *sysfs_root,
                                        struct ereaderos_pw4_battery *out);

/* Read /sys/class/backlight/bl/{brightness,actual_brightness,max_brightness}
 * without writing. Returns 0 only when every field parses and each level is
 * <= a positive max. Independent failures are retained. If max is invalid,
 * otherwise-valid level fields receive EREAD_HARDWARE_ARGUMENT/EINVAL because
 * their cross-field range cannot be established; a level's own read/parse
 * error takes precedence. A field value is meaningful only when its error is
 * OK. Attribute reads do not retry EINTR, including the overflow probe. */
[[nodiscard]] int ereaderos_hardware_read_pw4_backlight(const char *sysfs_root,
                                          struct ereaderos_pw4_backlight *out);

#endif
