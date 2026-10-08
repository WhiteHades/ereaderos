/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _XOPEN_SOURCE 700
#include "ereaderos-device-profile.h"
#include "ereaderos-frontlight.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static const unsigned char fdt_compatible[] =
    "amzn,imx6sll-rex\0fsl,imx6sll\0";
static const unsigned char native_model[] =
    "ereaderOS Paperwhite 4 native display development\0";
static const unsigned char native_hwid[] = "12\0";
static const unsigned char of_compatible[] = "ti,lm3695-backlight\0";
static const char legacy_driver_suffix[] =
    "/bus/platform/drivers/lm3695-backlight";
static const char native_driver_suffix[] =
    "/bus/platform/drivers/lm3695-backlight-native";
static const char framebuffer_id[] = "mxc_epdc_fb";
/* MXCFB's public enum value from the captured target UAPI is 1. */
enum { EREAD_MXCFB_GRAYSCALE_8BIT = 1 };

static void init_profile(struct ereaderos_device_profile *out)
{
    memset(out, 0, sizeof(*out));
    out->stage = EREAD_PROFILE_ARGUMENT;
    out->system_errno = EINVAL;
    out->model_code = EREAD_MODEL_UNKNOWN;
    out->led_profile = EREAD_LED_UNKNOWN;
    out->als_available = -1;
    out->cafl_available = -1;
    out->frontlight_level = -1;
    out->frontlight_raw = -1;
    out->frontlight_max = -1;
}

static void init_mode(struct ereaderos_device_mode *out)
{
    memset(out, 0, sizeof(*out));
    out->stage = EREAD_PROFILE_ARGUMENT;
    out->system_errno = EINVAL;
    out->bits_per_pixel = -1;
    out->grayscale = -1;
    out->xres = -1;
    out->yres = -1;
    out->rotate = -1;
    out->active_y8 = -1;
}

static int make_path(const char *root, const char *relative,
                     char path[PATH_MAX])
{
    size_t root_size = strlen(root);
    const char *separator = root_size > 0 && root[root_size - 1] == '/' ? "" : "/";
    int length = snprintf(path, PATH_MAX, "%s%s%s", root, separator, relative);
    if (length < 0 || length >= PATH_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

static int read_exact_file(const char *path, const unsigned char *expected,
                           size_t expected_size)
{
    unsigned char buffer[128];
    size_t offset = 0;
    if (expected_size > sizeof(buffer)) {
        errno = EOVERFLOW;
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    while (offset < expected_size) {
        ssize_t count = read(fd, buffer + offset, expected_size - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            int saved = count < 0 ? errno : EINVAL;
            (void)close(fd);
            errno = saved;
            return -1;
        }
        offset += (size_t)count;
    }
    unsigned char extra;
    ssize_t count;
    do { count = read(fd, &extra, 1); } while (count < 0 && errno == EINTR);
    int saved = count < 0 ? errno : 0;
    if (close(fd) < 0 && saved == 0) saved = errno;
    if (saved != 0) {
        errno = saved;
        return -1;
    }
    if (count != 0 || memcmp(buffer, expected, expected_size) != 0) {
        errno = EPROTO;
        return -1;
    }
    return 0;
}

static int read_model_code(const char *path)
{
    unsigned char model_code[3];
    unsigned char discard;
    size_t offset = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    while (offset < 3) {
        ssize_t count = read(fd, &discard, 1);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            int saved = count < 0 ? errno : EINVAL;
            (void)close(fd);
            errno = saved;
            return -1;
        }
        ++offset;
    }
    offset = 0;
    while (offset < sizeof(model_code)) {
        ssize_t count = read(fd, model_code + offset, sizeof(model_code) - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            int saved = count < 0 ? errno : EINVAL;
            (void)close(fd);
            errno = saved;
            return -1;
        }
        offset += (size_t)count;
    }
    int saved = close(fd) < 0 ? errno : 0;
    if (saved != 0) {
        errno = saved;
        return -1;
    }
    if (memcmp(model_code, "0PP", sizeof(model_code)) != 0) {
        errno = ENOTSUP;
        return -1;
    }
    return EREAD_MODEL_PW4_0PP;
}

static int board_matches(const char *path)
{
    char prefix[6];
    size_t offset = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    while (offset < sizeof(prefix)) {
        ssize_t count = read(fd, prefix + offset, sizeof(prefix) - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            int saved = errno;
            (void)close(fd);
            errno = saved;
            return -1;
        }
        if (count == 0) {
            (void)close(fd);
            errno = ENOTSUP;
            return -1;
        }
        offset += (size_t)count;
    }
    int saved = close(fd) < 0 ? errno : 0;
    if (saved != 0) {
        errno = saved;
        return -1;
    }
    if (memcmp(prefix, "P001F2", sizeof(prefix)) == 0) return 1;
    errno = ENOTSUP;
    return -1;
}

static int resolve_idme_target(const char *root, const char *proc_name,
                               const char *idme_name, char target[PATH_MAX])
{
    char candidate[PATH_MAX], expected[PATH_MAX], resolved[PATH_MAX];
    char proc_relative[64], idme_relative[64];
    int length = snprintf(proc_relative, sizeof(proc_relative), "proc/%s", proc_name);
    if (length < 0 || (size_t)length >= sizeof(proc_relative)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    length = snprintf(idme_relative, sizeof(idme_relative), "proc/idme/%s", idme_name);
    if (length < 0 || (size_t)length >= sizeof(idme_relative)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (make_path(root, proc_relative, candidate) < 0 ||
        make_path(root, idme_relative, expected) < 0)
        return -1;
    if (!realpath(candidate, resolved)) return -1;
    if (strcmp(resolved, expected) != 0) {
        errno = EPROTO;
        return -1;
    }
    memcpy(target, resolved, strlen(resolved) + 1);
    return 0;
}

static int driver_matches(const char *root, const char *expected_suffix)
{
    char candidate[PATH_MAX], resolved[PATH_MAX];
    if (make_path(root, "sys/class/backlight/bl/device/driver", candidate) < 0)
        return -1;
    if (!realpath(candidate, resolved)) return -1;
    size_t root_size = strlen(root);
    if (strncmp(root, resolved, root_size) != 0 ||
        (root_size > 1 && resolved[root_size] != '/')) {
        errno = EACCES;
        return -1;
    }
    size_t resolved_size = strlen(resolved);
    size_t suffix_size = strlen(expected_suffix);
    if (resolved_size < suffix_size ||
        strcmp(resolved + resolved_size - suffix_size, expected_suffix) != 0) {
        errno = EPROTO;
        return -1;
    }
    return 0;
}

static int fail_profile(struct ereaderos_device_profile *out, int stage,
                        int error)
{
    out->stage = stage;
    out->system_errno = error;
    return -1;
}

static int qualify_backlight(const char *root,
                            struct ereaderos_device_profile *out,
                            const char *expected_driver_suffix)
{
    char path[PATH_MAX], sys_root[PATH_MAX];
    struct ereaderos_frontlight_result light;
    int length;
    if (driver_matches(root, expected_driver_suffix) < 0)
        return fail_profile(out, EREAD_PROFILE_DRIVER, errno);
    if (make_path(root,
            "sys/class/backlight/bl/device/of_node/compatible", path) < 0)
        return fail_profile(out, EREAD_PROFILE_DRIVER, errno);
    if (read_exact_file(path, of_compatible, sizeof(of_compatible) - 1) < 0)
        return fail_profile(out, EREAD_PROFILE_DRIVER, errno);
    length = snprintf(sys_root, sizeof(sys_root), "%s/sys", root);
    if (length < 0 || length >= (int)sizeof(sys_root))
        return fail_profile(out, EREAD_PROFILE_BACKLIGHT, ENAMETOOLONG);
    if (ereaderos_frontlight_pw4_day_get(sys_root, &light) < 0)
        return fail_profile(out, EREAD_PROFILE_BACKLIGHT,
            light.system_errno == 0 ? EIO : light.system_errno);
    out->frontlight_level = light.level;
    out->frontlight_raw = light.observed_raw;
    out->frontlight_max = 2047;
    return 0;
}

int ereaderos_device_profile_qualify(
    const char *root, struct ereaderos_device_profile *out)
{
    char canonical_root[PATH_MAX], path[PATH_MAX];
    if (out == NULL) return -1;
    init_profile(out);
    if (root == NULL) root = "/";
    if (!realpath(root, canonical_root))
        return fail_profile(out, EREAD_PROFILE_ARGUMENT, errno);

    if (resolve_idme_target(canonical_root, "usid", "serial", path) < 0)
        return fail_profile(out, EREAD_PROFILE_MODEL, errno);
    int model = read_model_code(path);
    if (model != EREAD_MODEL_PW4_0PP)
        return fail_profile(out, EREAD_PROFILE_MODEL, model < 0 ? errno : ENOTSUP);

    if (resolve_idme_target(canonical_root, "board_id", "board_id", path) < 0)
        return fail_profile(out, EREAD_PROFILE_BOARD, errno);
    if (board_matches(path) != 1)
        return fail_profile(out, EREAD_PROFILE_BOARD, errno == 0 ? ENOTSUP : errno);

    if (make_path(canonical_root, "sys/firmware/devicetree/base/compatible", path) < 0)
        return fail_profile(out, EREAD_PROFILE_DEVICE_TREE, errno);
    if (read_exact_file(path, fdt_compatible, sizeof(fdt_compatible) - 1) < 0)
        return fail_profile(out, EREAD_PROFILE_DEVICE_TREE, errno);

    if (qualify_backlight(canonical_root, out, legacy_driver_suffix) < 0)
        return -1;

    out->stage = EREAD_PROFILE_OK;
    out->system_errno = 0;
    out->model_code = model;
    /* Qualified tuple from the single captured 0PP/P001F2 oracle. These
     * capability values are not decoded from the backlight driver's name. */
    out->led_profile = EREAD_LED_PW4_ME9_DAY;
    out->als_available = 0;
    out->cafl_available = 0;
    return 0;
}

int ereaderos_device_profile_qualify_native(
    const char *root, struct ereaderos_device_profile *out)
{
    char canonical_root[PATH_MAX], path[PATH_MAX];
    if (out == NULL) return -1;
    init_profile(out);
    if (root == NULL) root = "/";
    if (!realpath(root, canonical_root))
        return fail_profile(out, EREAD_PROFILE_ARGUMENT, errno);
    if (make_path(canonical_root, "sys/firmware/devicetree/base/model", path) < 0)
        return fail_profile(out, EREAD_PROFILE_DEVICE_TREE, errno);
    if (read_exact_file(path, native_model, sizeof(native_model) - 1) < 0)
        return fail_profile(out, EREAD_PROFILE_DEVICE_TREE, errno);
    if (make_path(canonical_root,
            "sys/firmware/devicetree/base/compatible", path) < 0)
        return fail_profile(out, EREAD_PROFILE_DEVICE_TREE, errno);
    if (read_exact_file(path, fdt_compatible, sizeof(fdt_compatible) - 1) < 0)
        return fail_profile(out, EREAD_PROFILE_DEVICE_TREE, errno);
    if (make_path(canonical_root,
            "sys/firmware/devicetree/base/idme/hwid/value", path) < 0)
        return fail_profile(out, EREAD_PROFILE_BOARD, errno);
    if (read_exact_file(path, native_hwid, sizeof(native_hwid) - 1) < 0)
        return fail_profile(out, EREAD_PROFILE_BOARD, errno);
    if (qualify_backlight(canonical_root, out, native_driver_suffix) < 0)
        return -1;
    out->stage = EREAD_PROFILE_OK;
    out->system_errno = 0;
    out->model_code = EREAD_MODEL_PW4_0PP;
    out->led_profile = EREAD_LED_PW4_ME9_DAY;
    out->als_available = 0;
    out->cafl_available = 0;
    return 0;
}

int ereaderos_device_profile_mode_from_info(
    const struct fb_var_screeninfo *variable,
    const struct fb_fix_screeninfo *fixed,
    struct ereaderos_device_mode *out)
{
    if (out == NULL) return -1;
    init_mode(out);
    if (variable == NULL || fixed == NULL) return -1;
    if (variable->bits_per_pixel > INT_MAX || variable->grayscale > INT_MAX ||
        variable->xres > INT_MAX || variable->yres > INT_MAX ||
        variable->rotate > INT_MAX) {
        out->stage = EREAD_PROFILE_FRAMEBUFFER;
        out->system_errno = ERANGE;
        return -1;
    }
    out->bits_per_pixel = (int)variable->bits_per_pixel;
    out->grayscale = (int)variable->grayscale;
    out->xres = (int)variable->xres;
    out->yres = (int)variable->yres;
    out->rotate = (int)variable->rotate;
    if (memcmp(fixed->id, framebuffer_id, sizeof(framebuffer_id)) != 0 ||
        variable->xres != 1072 || variable->yres != 1448) {
        out->stage = EREAD_PROFILE_FRAMEBUFFER;
        out->system_errno = ENODEV;
        return -1;
    }
    if (variable->rotate > 3) {
        out->stage = EREAD_PROFILE_FRAMEBUFFER;
        out->system_errno = ENOTSUP;
        return -1;
    }
    if (variable->bits_per_pixel != 8 ||
        variable->grayscale != EREAD_MXCFB_GRAYSCALE_8BIT) {
        out->stage = EREAD_PROFILE_FRAMEBUFFER;
        out->system_errno = ENOTSUP;
        return -1;
    }
    out->stage = EREAD_PROFILE_OK;
    out->system_errno = 0;
    out->active_y8 = 1;
    return 0;
}

int ereaderos_device_profile_read_mode(
    int framebuffer_fd, struct ereaderos_device_mode *out)
{
    struct stat metadata;
    struct fb_var_screeninfo variable = {0};
    struct fb_fix_screeninfo fixed = {0};
    if (out == NULL) return -1;
    init_mode(out);
    if (framebuffer_fd < 0) return -1;
    if (fstat(framebuffer_fd, &metadata) < 0) {
        out->stage = EREAD_PROFILE_FRAMEBUFFER;
        out->system_errno = errno;
        return -1;
    }
    if (!S_ISCHR(metadata.st_mode)) {
        out->stage = EREAD_PROFILE_FRAMEBUFFER;
        out->system_errno = ENODEV;
        return -1;
    }
    if (ioctl(framebuffer_fd, FBIOGET_VSCREENINFO, &variable) < 0) {
        out->stage = EREAD_PROFILE_FRAMEBUFFER;
        out->system_errno = errno;
        return -1;
    }
    if (ioctl(framebuffer_fd, FBIOGET_FSCREENINFO, &fixed) < 0) {
        out->stage = EREAD_PROFILE_FRAMEBUFFER;
        out->system_errno = errno;
        return -1;
    }
    return ereaderos_device_profile_mode_from_info(&variable, &fixed, out);
}
