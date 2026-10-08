/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREAD_EROS_DEVICE_PROFILE_H
#define EREAD_EROS_DEVICE_PROFILE_H

#include "ereaderos-c23.h"
#include <linux/fb.h>

enum ereaderos_device_profile_stage {
    EREAD_PROFILE_OK = 0,
    EREAD_PROFILE_ARGUMENT = 1,
    EREAD_PROFILE_MODEL = 2,
    EREAD_PROFILE_BOARD = 3,
    EREAD_PROFILE_DEVICE_TREE = 4,
    EREAD_PROFILE_DRIVER = 5,
    EREAD_PROFILE_BACKLIGHT = 6,
    EREAD_PROFILE_FRAMEBUFFER = 7
};

enum ereaderos_qualified_model {
    EREAD_MODEL_UNKNOWN = 0,
    EREAD_MODEL_PW4_0PP = 1
};

enum ereaderos_qualified_led_profile {
    EREAD_LED_UNKNOWN = 0,
    EREAD_LED_PW4_ME9_DAY = 1
};

/* All fields are ints for straightforward LuaJIT FFI use. Capability values
 * are known only when qualification returns zero. */
struct ereaderos_device_profile {
    int stage;
    int system_errno;
    int model_code;
    int led_profile;
    int als_available;
    int cafl_available;
    int frontlight_level;
    int frontlight_raw;
    int frontlight_max;
};

/* This describes the current kernel mode. It does not describe the saved
 * vendor preference. Unknown/rejected fields remain -1. */
struct ereaderos_device_mode {
    int stage;
    int system_errno;
    int bits_per_pixel;
    int grayscale;
    int xres;
    int yres;
    int rotate;
    int active_y8;
};

/* Read-only qualification. `root` is / on-device or a root-shaped fixture
 * containing proc/ and sys/. It is canonicalized before use. No serial bytes
 * are retained: only bytes 4..6 of /proc/usid are sampled and reported as a
 * nonunique model enum. */
[[nodiscard]] int ereaderos_device_profile_qualify(
    const char *root, struct ereaderos_device_profile *out);

/* Qualifies the configured native-PW4 device-tree profile and live
 * backlight. The configured profile does not independently prove silicon
 * identity; image calibration admission is a separate check. */
[[nodiscard]] int ereaderos_device_profile_qualify_native(
    const char *root, struct ereaderos_device_profile *out);

/* Read-only ioctls on a caller-owned framebuffer descriptor. The descriptor
 * remains open and owned by the caller. */
[[nodiscard]] int ereaderos_device_profile_read_mode(
    int framebuffer_fd, struct ereaderos_device_mode *out);

/* Pure validator seam for a bounded ioctl sample or host consumer fixture. */
[[nodiscard]] int ereaderos_device_profile_mode_from_info(
    const struct fb_var_screeninfo *variable,
    const struct fb_fix_screeninfo *fixed,
    struct ereaderos_device_mode *out);

#endif
