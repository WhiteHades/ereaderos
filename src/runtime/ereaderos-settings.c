/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-runtime.h"
#include "ereaderos-hardware.h"
#include "ereaderos-frontlight.h"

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

static int valid_frontlight_level(int level)
{
    return level >= 0 && level <= 24;
}

static int read_frontlight_level(const struct options *options, int *level)
{
    struct ereaderos_frontlight_result result;
    if (ereaderos_frontlight_pw4_day_get(options->sysfs, &result) == 0 &&
        result.code == EREAD_FL_OK && valid_frontlight_level(result.level)) {
        *level = result.level;
        return 0;
    }
    *level = -1;
    return -1;
}

static int draw_settings(const struct options *options, int use_level_override,
                         int level_override, const char *operation_status)
{
    struct ereaderos_pw4_battery battery;
    char labels[EREADEROS_ACTION_COUNT][128];
    char status[128];
    const char *view[EREADEROS_ACTION_COUNT];
    size_t index;
    int level = -1;
    unsigned int enabled = (1U << 0) | (1U << 1) |
                           (1U << 4) | (1U << 5);
    const char *charge;

    (void)ereaderos_hardware_read_pw4_battery(options->sysfs, &battery);
    if (battery.capacity_error.code == EREAD_HARDWARE_OK) {
        (void)snprintf(labels[0], sizeof(labels[0]), "Battery %d%%",
                       battery.capacity_percent);
    } else {
        (void)snprintf(labels[0], sizeof(labels[0]), "Battery unavailable");
    }
    if (use_level_override) {
        if (valid_frontlight_level(level_override)) level = level_override;
    } else {
        (void)read_frontlight_level(options, &level);
    }
    if (valid_frontlight_level(level)) {
        (void)snprintf(labels[1], sizeof(labels[1]), "Brightness %d / 24", level);
    } else {
        (void)snprintf(labels[1], sizeof(labels[1]), "Brightness unavailable");
    }
    (void)snprintf(labels[2], sizeof(labels[2]), "Dimmer");
    (void)snprintf(labels[3], sizeof(labels[3]), "Brighter");
    (void)snprintf(labels[4], sizeof(labels[4]), "Refresh");
    (void)snprintf(labels[5], sizeof(labels[5]), "Return home");
    if (valid_frontlight_level(level)) {
        if (level > 0) enabled |= 1U << 2;
        if (level < 24) enabled |= 1U << 3;
    }
    if (battery.status_error.code == EREAD_HARDWARE_OK)
        charge = battery_status(battery.status);
    else
        charge = "Charge status unavailable";
    if (operation_status != NULL)
        (void)snprintf(status, sizeof(status), "%s. %s", charge,
                       operation_status);
    else
        (void)snprintf(status, sizeof(status), "%s", charge);
    for (index = 0; index < EREADEROS_ACTION_COUNT; ++index)
        view[index] = labels[index];
    return ereaderos_display_draw_menu("Settings", view, status, enabled);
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
    if (draw_settings(&options, 0, -1, NULL) < 0) {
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
        if (selected == 4) {
            if (draw_settings(&options, 0, -1, NULL) < 0) {
                result = 125;
                break;
            }
        } else if (selected == 2 || selected == 3) {
            struct ereaderos_frontlight_result change;
            int previous_level = -1;
            int desired_level;
            int level_override = -1;
            const char *message;

            if (read_frontlight_level(&options, &previous_level) < 0) {
                message = "Brightness unavailable";
            } else if ((selected == 2 && previous_level == 0) ||
                       (selected == 3 && previous_level == 24)) {
                /* Enforce bounds in the event handler as well as the UI mask. */
                continue;
            } else {
                desired_level = previous_level + (selected == 2 ? -1 : 1);
                if (ereaderos_frontlight_pw4_day_set(options.sysfs,
                        desired_level, &change) == 0 &&
                    change.code == EREAD_FL_OK &&
                    (change.outcome == EREAD_FL_UNCHANGED ||
                     change.outcome == EREAD_FL_APPLIED) &&
                    valid_frontlight_level(change.level)) {
                    /* The checked setter returns its verified readback level. */
                    level_override = change.level;
                    message = NULL;
                } else if ((change.outcome == EREAD_FL_UNCHANGED ||
                            change.outcome == EREAD_FL_RESTORED) &&
                           change.observed_raw >= 0 &&
                           change.observed_raw == change.observed_actual &&
                           valid_frontlight_level(change.level)) {
                    /* Only the setter's confirmed snapshot can survive a race. */
                    level_override = change.level;
                    message = "Brightness unchanged";
                } else {
                    message = "Brightness update failed; state unavailable";
                }
            }
            if (draw_settings(&options, 1, level_override, message) < 0) {
                result = 125;
                break;
            }
        }
    }
done:
    if (stop_signal && result == 0) result = 128 + stop_signal;
    if (ereaderos_input_close(&input) < 0) result = 125;
    if (display_open && ereaderos_display_close() < 0) result = 125;
    return result;
}
