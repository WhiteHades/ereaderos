/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-device-profile.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void print_result(const struct ereaderos_device_profile *profile,
                         const struct ereaderos_device_mode *mode)
{
    printf("{\"stage\":%d,\"errno\":%d,\"model_code\":%d,"
           "\"led_profile\":%d,\"als_available\":%d,"
           "\"cafl_available\":%d,\"frontlight_level\":%d,"
           "\"frontlight_raw\":%d,\"frontlight_max\":%d,"
           "\"mode_stage\":%d,\"mode_errno\":%d,"
           "\"bits_per_pixel\":%d,\"grayscale\":%d,"
           "\"active_y8\":%d}\n",
           profile->stage, profile->system_errno, profile->model_code,
           profile->led_profile, profile->als_available, profile->cafl_available,
           profile->frontlight_level, profile->frontlight_raw,
           profile->frontlight_max, mode->stage, mode->system_errno,
           mode->bits_per_pixel, mode->grayscale, mode->active_y8);
}

int main(int argc, char **argv)
{
    const char *root = "/";
    const char *framebuffer = "/dev/fb0";
    const char *platform = getenv("EREADEROS_PLATFORM");
    bool native_platform = platform != NULL && strcmp(platform, "pw4-native-v1") == 0;
    if (platform != NULL && platform[0] != '\0' && !native_platform) {
        fputs("ereaderos-device-profile: unsupported platform\n", stderr);
        return 2;
    }
    int index = 1, fd, status;
    struct ereaderos_device_profile profile;
    struct ereaderos_device_mode mode = {0};
    while (index < argc) {
        if (index + 1 >= argc) return 2;
        if (strcmp(argv[index], "--root") == 0) root = argv[index + 1];
        else if (strcmp(argv[index], "--fb") == 0) framebuffer = argv[index + 1];
        else return 2;
        index += 2;
    }
    status = native_platform ? ereaderos_device_profile_qualify_native(root, &profile)
                            : ereaderos_device_profile_qualify(root, &profile);
    if (status == 0) {
        fd = open(framebuffer, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) {
            mode.stage = EREAD_PROFILE_FRAMEBUFFER;
            mode.system_errno = errno;
            mode.active_y8 = -1;
            mode.bits_per_pixel = mode.grayscale = -1;
        } else {
            (void)ereaderos_device_profile_read_mode(fd, &mode);
            if (close(fd) < 0 && mode.stage == EREAD_PROFILE_OK) {
                mode.stage = EREAD_PROFILE_FRAMEBUFFER;
                mode.system_errno = errno;
                mode.active_y8 = -1;
            }
        }
    } else {
        mode.stage = EREAD_PROFILE_ARGUMENT;
        mode.system_errno = 0;
        mode.bits_per_pixel = mode.grayscale = mode.active_y8 = -1;
    }
    print_result(&profile, &mode);
    return status == 0 && mode.stage == EREAD_PROFILE_OK ? 0 : 1;
}
