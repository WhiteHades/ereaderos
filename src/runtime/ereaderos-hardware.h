/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREAD_EROS_HARDWARE_H
#define EREAD_EROS_HARDWARE_H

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

/*
 * Read only the PW4 bd71827_bat sysfs telemetry. Passing NULL selects /sys;
 * another root exists only to let filesystem fixtures exercise the same path
 * resolution and parser. No LIPC calls or writes are performed.
 *
 * Returns 0 when all three fields are valid, -1 otherwise. On partial failure,
 * each field's error remains independently available in `out`.
 */
int ereaderos_hardware_read_pw4_battery(const char *sysfs_root,
                                        struct ereaderos_pw4_battery *out);

#endif
