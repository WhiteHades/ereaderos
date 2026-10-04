/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-runtime.h"
#include "ereaderos-hardware.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct options {
    const char *sysfs;
    const char *input;
    int seconds;
    int replay;
};

static volatile sig_atomic_t stop_signal;

static void on_signal(int signo)
{
    stop_signal = signo;
}

static int parse_options(int argc, char **argv, struct options *options)
{
    int index;
    memset(options, 0, sizeof(*options));
    options->input = "/dev/input/event2";
    for (index = 1; index < argc; index += 2) {
        const char *key = argv[index];
        const char *value;
        if (index + 1 >= argc) return -1;
        value = argv[index + 1];
        if (!strcmp(key, "--sysfs")) options->sysfs = value;
        else if (!strcmp(key, "--input")) options->input = value;
#ifdef EREADEROS_REPLAY
        else if (!strcmp(key, "--replay")) {
            options->input = value;
            options->replay = 1;
        }
#endif
        else if (!strcmp(key, "--seconds")) {
            char *end;
            long seconds;
            errno = 0;
            seconds = strtol(value, &end, 10);
            if (errno || !*value || *end || seconds < 0 || seconds > 86400)
                return -1;
            options->seconds = (int)seconds;
        } else return -1;
    }
    return 0;
}

static const char *battery_status(enum ereaderos_battery_status status)
{
    switch (status) {
    case EREAD_BATTERY_CHARGING: return "Charging";
    case EREAD_BATTERY_DISCHARGING: return "Discharging";
    case EREAD_BATTERY_NOT_CHARGING: return "Not charging";
    case EREAD_BATTERY_FULL: return "Full";
    case EREAD_BATTERY_UNKNOWN: return "Unknown";
    }
    return "Unknown";
}

static int draw_settings(const struct options *options)
{
    struct ereaderos_pw4_battery battery;
    struct ereaderos_pw4_backlight light;
    char labels[EREADEROS_ACTION_COUNT][128];
    const char *view[EREADEROS_ACTION_COUNT];
    size_t index;
    int unavailable = 0;

    (void)ereaderos_hardware_read_pw4_battery(options->sysfs, &battery);
    (void)ereaderos_hardware_read_pw4_backlight(options->sysfs, &light);
    if (battery.capacity_error.code == EREAD_HARDWARE_OK) {
        (void)snprintf(labels[0], sizeof(labels[0]), "Battery %d%%",
                       battery.capacity_percent);
    } else {
        (void)snprintf(labels[0], sizeof(labels[0]), "Battery unavailable");
        unavailable = 1;
    }
    if (battery.status_error.code == EREAD_HARDWARE_OK) {
        (void)snprintf(labels[1], sizeof(labels[1]), "%s",
                       battery_status(battery.status));
    } else {
        (void)snprintf(labels[1], sizeof(labels[1]), "Charge state unavailable");
        unavailable = 1;
    }
    if (light.brightness_error.code == EREAD_HARDWARE_OK &&
        light.max_error.code == EREAD_HARDWARE_OK) {
        (void)snprintf(labels[2], sizeof(labels[2]), "Frontlight raw %d / %d",
                       light.brightness, light.max_brightness);
    } else {
        (void)snprintf(labels[2], sizeof(labels[2]), "Frontlight unavailable");
        unavailable = 1;
    }
    if (light.actual_error.code == EREAD_HARDWARE_OK) {
        (void)snprintf(labels[3], sizeof(labels[3]), "Actual light %d",
                       light.actual_brightness);
    } else {
        (void)snprintf(labels[3], sizeof(labels[3]), "Actual light unavailable");
        unavailable = 1;
    }
    (void)snprintf(labels[4], sizeof(labels[4]), "Refresh");
    (void)snprintf(labels[5], sizeof(labels[5]), "Return home");
    for (index = 0; index < EREADEROS_ACTION_COUNT; ++index)
        view[index] = labels[index];
    return ereaderos_display_draw_menu("Settings", view,
        unavailable ? "Some readings unavailable." : "Kernel hardware readings.",
        /* The menu mask controls unavailable label decoration. Telemetry
         * labels carry their own availability; rows 0..3 never dispatch. */
        (1U << EREADEROS_ACTION_COUNT) - 1U);
}

int main(int argc, char **argv)
{
    struct options options;
    struct ereaderos_geometry geometry;
    struct ereaderos_input input = {.fd = -1};
    struct ereaderos_touch touch;
    struct input_event event;
    struct sigaction action;
    size_t filled = 0;
    double deadline = 0;
    int result = 0, display_open = 0;

    if (parse_options(argc, argv, &options) < 0) {
        fprintf(stderr, "usage: ereaderos-settings [--sysfs ROOT] [--input DEVICE] [--seconds N]\n");
        return 2;
    }
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) < 0 ||
        sigaction(SIGTERM, &action, NULL) < 0 ||
        sigaction(SIGHUP, &action, NULL) < 0)
        return 125;
    if (options.seconds > 0) {
        deadline = ereaderos_now();
        if (deadline < 0) return 125;
        deadline += options.seconds;
    }
    ereaderos_touch_reset(&touch);
    if (stop_signal) goto done;
    if (ereaderos_display_open(&geometry) < 0) {
        result = 125;
        goto done;
    }
    display_open = 1;
    if (geometry.width <= 1 || geometry.height <= 1 ||
        ereaderos_input_open(options.input, options.replay, &input, &touch) < 0) {
        result = 125;
        goto done;
    }
    if (stop_signal) goto done;
    if (draw_settings(&options) < 0) {
        result = 125;
        goto done;
    }

    while (!stop_signal) {
        struct pollfd descriptor = {input.fd, POLLIN, 0};
        int timeout = -1, ready, x, y, selected;
        ssize_t count;
        if (deadline > 0) {
            double current = ereaderos_now(), remaining;
            if (current < 0) { result = 125; break; }
            remaining = deadline - current;
            if (remaining <= 0) { result = 124; break; }
            timeout = remaining > INT_MAX / 1000.0 ? INT_MAX
                : (int)(remaining * 1000.0) + 1;
        }
        ready = poll(&descriptor, 1, timeout);
        if (ready < 0) {
            if (errno == EINTR) continue;
            result = 125;
            break;
        }
        if (ready == 0) continue;
        if (descriptor.revents & (POLLERR | POLLNVAL)) {
            result = 125;
            break;
        }
        count = read(input.fd, (char *)&event + filled, sizeof(event) - filled);
        if (count < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            result = 125;
            break;
        }
        if (count == 0) { result = 125; break; }
        filled += (size_t)count;
        if (filled != sizeof(event)) continue;
        filled = 0;
        {
            int dropped = touch.dropped;
            int tapped = ereaderos_touch_feed(&touch, &event, &x, &y);
            if (dropped && !touch.dropped) {
                if (ereaderos_input_sync(options.replay, &input, &touch) < 0) {
                    result = 125;
                    break;
                }
                continue;
            }
            if (!tapped) continue;
        }
        if (stop_signal) break;
        selected = ereaderos_hit_action(&geometry, &input, x, y);
        if (selected == 5) break;
        if (selected == 4 && draw_settings(&options) < 0) {
            result = 125;
            break;
        }
    }
done:
    if (stop_signal && result == 0) result = 128 + stop_signal;
    if (ereaderos_input_close(&input) < 0) result = 125;
    if (display_open && ereaderos_display_close() < 0) result = 125;
    return result;
}
