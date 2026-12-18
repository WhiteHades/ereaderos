/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The hardware ereaderOS runs on, as data. A new device is a new entry here,
 * a device tree and a kernel configuration; `ereaderosctl probe` prints what
 * an entry needs. Also linked into KOReader's library for the light. */
#include "ereaderos.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static const struct ereaderos_device devices[] = {
    {
        .compatible = "amzn,imx6sll-rex", .name = "Kindle Paperwhite (10th generation)",
        .panel = "mxc_epdc_fb", .touch = "Goodix", .touch_irq = "gt967", .power_key = "bd71827-power", .cover = "cover",
        .light = "/sys/class/backlight/bl/brightness", .battery = "/sys/class/power_supply/bd71827_bat/",
        .charger = "/sys/class/power_supply/bd71827_ac/online",
        .rtc = "bd71827", .udc = "ci_hdrc.0", .wifi_driver = "/sys/bus/platform/drivers/sdhci-esdhc-imx/",
        .wifi_host = "2190000.mmc", .wifi_module = "brcmfmac",
        /* The handshake in wpa_supplicant, not the chip: its firmware reports a wrong password as a timeout. */
        .wifi_options = "feature_disable=0x2000",
        /* The stock system's 25 day levels, in the backlight driver's units. */
        .levels = { 0, 20, 45, 95, 177, 250, 395, 496, 572, 756, 873, 944, 1014,
                    1084, 1155, 1225, 1295, 1368, 1441, 1515, 1588, 1662, 1735, 1809, 1882 },
    },
};

const struct ereaderos_device *ereaderos_device(void)
{
    static const struct ereaderos_device *found;
    char text[256];
    ssize_t n = found ? 0 : ereaderos_read_file("/sys/firmware/devicetree/base/compatible", text, sizeof text);
    for (size_t i = 0; !found && n > 0 && i < sizeof devices / sizeof *devices; ++i)
        for (const char *c = text; c < text + n; c += strlen(c) + 1)
            if (!strcmp(c, devices[i].compatible)) found = &devices[i];
    return found ? found : &devices[0];
}

int ereaderos_light_get(void)
{
    char text[16];
    const struct ereaderos_device *d = ereaderos_device();
    if (ereaderos_read_file(d->light, text, sizeof text) <= 0) return -1;
    int level = 0, raw = atoi(text);
    while (level < EREADEROS_LIGHT_MAX && d->levels[level + 1] <= raw) ++level;
    return level;
}

/* The panel's light at a level, not yet remembered: a finger sliding shows each step. */
int ereaderos_light_show(int level)
{
    char text[8];
    const struct ereaderos_device *d = ereaderos_device();
    if (level < 0 || level > EREADEROS_LIGHT_MAX) return -1;
    snprintf(text, sizeof text, "%d", d->levels[level]);
    return ereaderos_write_file(d->light, text);
}

/* Every level is remembered, so Settings, KOReader and the next boot agree on it. */
int ereaderos_light_set(int level)
{
    char text[8];
    if (level < 0 || level > EREADEROS_LIGHT_MAX) return -1;
    snprintf(text, sizeof text, "%d", level);
    /* Remembered first: a sleep that stops this between the two writes still wakes to the new level. */
    return ereaderos_config_set("frontlight", text) || ereaderos_light_show(level) ? -1 : 0;
}

bool ereaderos_battery(struct ereaderos_battery *b)
{
    static const char *const files[] = { "capacity", "voltage_now", "status" };
    char path[96], text[3][16];
    for (size_t i = 0; i < 3; ++i) {
        snprintf(path, sizeof path, "%s%s", ereaderos_device()->battery, files[i]);
        if (ereaderos_read_file(path, text[i], sizeof text[i]) <= 0) return false;
    }
    char cable[4] = "";
    (void)ereaderos_read_file(ereaderos_device()->charger, cable, sizeof cable);
    *b = (struct ereaderos_battery){ atoi(text[0]), (int)(atol(text[1]) / 1000),
                                     !strncmp(text[2], "Charging", 8), !strncmp(text[2], "Discharging", 11), *cable == '1' };
    return true;
}

/* The panel driver starts, and comes back from sleep, in landscape. */
int ereaderos_panel_portrait(int fd)
{
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    if (ioctl(fd, FBIOGET_FSCREENINFO, &fix) || strncmp(fix.id, ereaderos_device()->panel, sizeof fix.id) ||
        ioctl(fd, FBIOGET_VSCREENINFO, &var)) return -1;
    if (var.rotate != FB_ROTATE_CCW) {
        var.rotate = FB_ROTATE_CCW;
        var.activate = FB_ACTIVATE_NOW;
        if (ioctl(fd, FBIOPUT_VSCREENINFO, &var) || ioctl(fd, FBIOGET_VSCREENINFO, &var)) return -1;
    }
    return var.rotate == FB_ROTATE_CCW && var.bits_per_pixel == 8 ? 0 : -1;
}
