/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ereaderosctl: drive the device from a shell, locally or over SSH.
 *   status | sleep [SECONDS] | idle MINUTES | wifi on|off | localsend on|off
 *   restart-ui | boot-confirm | kindle-software
 *   reboot | poweroff        go to ereaderosd
 *   tap X Y                  one touch at screen pixels, sent to every reader
 *   hold X Y                 one touch held still for 0.8 s
 *   swipe X Y TO_X TO_Y      one contact moved across the screen
 *   light [LEVEL]            the reading light, 0 to 24; prints the level
 *   idme NAME                print one field of the factory data
 *   boot-env [--create] FILE apply name=value lines to the U-Boot environment;
 *                            --create starts one when none is saved
 *   screenshot               the visible screen as a PGM image on stdout */
#include "ereaderos.h"
#include "ereaderos-frontlight.h"

#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static int touch_device(void)
{
    for (int i = 0; i < 8; ++i) {
        char path[32], name[64] = "";
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_WRONLY | O_CLOEXEC);
        if (fd < 0) continue;
        if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) >= 0 && strstr(name, "Goodix")) return fd;
        close(fd);
    }
    return -1;
}

/* One contact from (x, y) to (to_x, to_y) in eight moves; a tap does not move. */
static int gesture(int x, int y, int to_x, int to_y, unsigned hold_us)
{
    int fd = touch_device();
    if (fd < 0) { perror("ereaderosctl: touch device"); return 1; }
    const struct input_event e[] = {
        { .type = EV_ABS, .code = ABS_MT_SLOT, .value = 0 },
        { .type = EV_ABS, .code = ABS_MT_TRACKING_ID, .value = 1000 },
        { .type = EV_ABS, .code = ABS_MT_POSITION_X, .value = x },
        { .type = EV_ABS, .code = ABS_MT_POSITION_Y, .value = y },
        { .type = EV_KEY, .code = BTN_TOUCH, .value = 1 },
        { .type = EV_SYN, .code = SYN_REPORT },
    };
    bool ok = write(fd, e, sizeof e) == (ssize_t)sizeof e;
    for (int step = 1; step <= 8 && (x != to_x || y != to_y); ++step) {
        const struct input_event move[] = {
            { .type = EV_ABS, .code = ABS_MT_POSITION_X, .value = x + (to_x - x) * step / 8 },
            { .type = EV_ABS, .code = ABS_MT_POSITION_Y, .value = y + (to_y - y) * step / 8 },
            { .type = EV_SYN, .code = SYN_REPORT },
        };
        usleep(15000);
        ok = write(fd, move, sizeof move) == (ssize_t)sizeof move && ok;
    }
    usleep(hold_us);
    const struct input_event up[] = {
        { .type = EV_ABS, .code = ABS_MT_SLOT, .value = 0 },
        { .type = EV_ABS, .code = ABS_MT_TRACKING_ID, .value = -1 },
        { .type = EV_KEY, .code = BTN_TOUCH, .value = 0 },
        { .type = EV_SYN, .code = SYN_REPORT },
    };
    ok = write(fd, up, sizeof up) == (ssize_t)sizeof up && ok;
    close(fd);
    return ok ? 0 : 1;
}

/* The EPDC framebuffer refuses read(); map it and copy the visible rows. */
static int screenshot(void)
{
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    int fd = open("/dev/fb0", O_RDONLY | O_CLOEXEC);
    if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &var) || ioctl(fd, FBIOGET_FSCREENINFO, &fix) ||
        var.bits_per_pixel != 8) { perror("ereaderosctl: framebuffer"); return 1; }
    const uint8_t *pixels = mmap(NULL, fix.smem_len, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (pixels == MAP_FAILED) { perror("ereaderosctl: framebuffer map"); return 1; }
    printf("P5\n%u %u\n255\n", var.xres, var.yres);
    size_t first = (size_t)var.yoffset * fix.line_length + var.xoffset;
    for (unsigned row = 0; row < var.yres; ++row)
        if (fwrite(pixels + first + (size_t)row * fix.line_length, 1, var.xres, stdout) != var.xres) return 1;
    return fflush(stdout) ? 1 : 0;
}

/* Sets the light when a level is given, then reports the verified level. */
static int light(const char *level)
{
    struct ereaderos_frontlight_result r;
    char *end = nullptr;
    long value = level ? strtol(level, &end, 10) : 0;
    if (level && (*end || value < 0 || value > 24)) return 2;
    if (level ? ereaderos_frontlight_pw4_day_set(nullptr, (int)value, &r) : ereaderos_frontlight_pw4_day_get(nullptr, &r)) {
        fprintf(stderr, "ereaderosctl: light failed (code %d)\n", r.code);
        return 1;
    }
    printf("%d\n", r.level);
    return 0;
}

int ereaderos_ctl_main(int argc, char **argv)
{
    if ((argc == 2 || argc == 3) && !strcmp(argv[1], "light")) return light(argc == 3 ? argv[2] : nullptr);
    if (argc == 2 && !strcmp(argv[1], "screenshot")) return screenshot();
    if (argc == 4 && !strcmp(argv[1], "tap")) return gesture(atoi(argv[2]), atoi(argv[3]), atoi(argv[2]), atoi(argv[3]), 60000);
    if (argc == 4 && !strcmp(argv[1], "hold")) return gesture(atoi(argv[2]), atoi(argv[3]), atoi(argv[2]), atoi(argv[3]), 800000);
    if (argc == 6 && !strcmp(argv[1], "swipe"))
        return gesture(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]), 60000);
    if (argc == 3 && !strcmp(argv[1], "idme")) {
        char value[256];
        if (ereaderos_idme_get(argv[2], value, sizeof value)) return 1;
        puts(value);
        return 0;
    }
    bool create = argc == 4 && !strcmp(argv[2], "--create");
    if ((argc == 3 || create) && !strcmp(argv[1], "boot-env")) {
        char lines[6144];
        if (ereaderos_read_file(argv[argc - 1], lines, sizeof lines) <= 0 || ereaderos_boot_env_update(lines, create)) {
            perror("ereaderosctl: boot-env");
            return 1;
        }
        return 0;
    }
    if (argc < 2) {
        fputs("usage: ereaderosctl status|sleep [S]|idle M|wifi on|off|localsend on|off|restart-ui|boot-confirm|kindle-software|reboot|poweroff|tap X Y|hold X Y|swipe X Y X2 Y2|light [L]|idme NAME|boot-env [--create] FILE|screenshot\n", stderr);
        return 2;
    }
    char request[256] = "";
    size_t used = 0;
    for (int i = 1; i < argc; ++i) {
        int n = snprintf(request + used, sizeof request - used, "%s%s", i > 1 ? " " : "", argv[i]);
        if (n < 0 || (size_t)n >= sizeof request - used) return 2;
        used += (size_t)n;
    }
    char reply[256];
    if (ereaderos_request(request, reply, sizeof reply)) {
        perror("ereaderosctl: ereaderosd");
        return 1;
    }
    puts(reply);
    return strncmp(reply, "unknown", 7) && strncmp(reply, "failed", 6) ? 0 : 1;
}
