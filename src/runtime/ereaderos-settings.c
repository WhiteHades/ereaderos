/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos.h"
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
    int replay;
};

enum settings_page { ROOT, DISPLAY, BATTERY, POWER, DEVELOPER };

static volatile sig_atomic_t stop_signal;

static void on_signal(int signo)
{
    stop_signal = signo;
}

static int parse_options(int argc, char **argv, struct options *options)
{
    int index;
    memset(options, 0, sizeof(*options));
    options->input = NULL;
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
        else return -1;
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

static int draw_root(void)
{
    static const char *const labels[EREADEROS_ACTION_COUNT] = {
        "Display & brightness", "Battery & charging", "Sleep & power",
        "Developer access", "", "Home"
    };
    return ereaderos_display_draw_settings_page("Settings", labels,
        "Choose a setting.",
        (1U << 0) | (1U << 1) | (1U << 2) | (1U << 3) | (1U << 5), 0);
}

static int draw_display(const struct options *options, int use_level_override,
                        int level_override, const char *operation_status)
{
    char labels[EREADEROS_ACTION_COUNT][128];
    int level = -1;
    unsigned int enabled = (1U << 5);
    unsigned int information = 1U << 0;
    const char *view[EREADEROS_ACTION_COUNT];
    if (use_level_override) {
        if (valid_frontlight_level(level_override)) level = level_override;
    } else {
        (void)read_frontlight_level(options, &level);
    }
    if (valid_frontlight_level(level)) {
        (void)snprintf(labels[0], sizeof(labels[0]), "Brightness %d / 24", level);
        if (level > 0) enabled |= 1U << 1;
        if (level < 24) enabled |= 1U << 2;
    } else {
        (void)snprintf(labels[0], sizeof(labels[0]), "Brightness unavailable");
    }
    (void)snprintf(labels[1], sizeof(labels[1]), "Dimmer");
    (void)snprintf(labels[2], sizeof(labels[2]), "Brighter");
    labels[3][0] = '\0';
    labels[4][0] = '\0';
    (void)snprintf(labels[5], sizeof(labels[5]), "Back");
    for (size_t index = 0; index < EREADEROS_ACTION_COUNT; ++index)
        view[index] = labels[index];
    return ereaderos_display_draw_settings_page("Display & brightness",
        view, operation_status ? operation_status : "Adjust the reading light.",
        enabled, information);
}

static int draw_battery(const struct options *options)
{
    struct ereaderos_pw4_battery battery;
    char labels[EREADEROS_ACTION_COUNT][128];
    const char *view[EREADEROS_ACTION_COUNT];
    const char *status = "Connect a cable to charge.";
    unsigned int information = (1U << 0) | (1U << 1);
    (void)ereaderos_hardware_read_pw4_battery(options->sysfs, &battery);
    if (battery.capacity_error.code == EREAD_HARDWARE_OK)
        (void)snprintf(labels[0], sizeof(labels[0]), "Battery %d%%",
                       battery.capacity_percent);
    else
        (void)snprintf(labels[0], sizeof(labels[0]), "Battery unavailable");
    if (battery.status_error.code == EREAD_HARDWARE_OK)
        (void)snprintf(labels[1], sizeof(labels[1]), "%s",
                       battery_status(battery.status));
    else
        (void)snprintf(labels[1], sizeof(labels[1]), "Charge status unavailable");
    labels[2][0] = '\0';
    labels[3][0] = '\0';
    (void)snprintf(labels[4], sizeof(labels[4]), "Refresh");
    (void)snprintf(labels[5], sizeof(labels[5]), "Back");
    for (size_t index = 0; index < EREADEROS_ACTION_COUNT; ++index)
        view[index] = labels[index];
    return ereaderos_display_draw_settings_page("Battery & charging",
        view, status, (1U << 4) | (1U << 5), information);
}

/* Auto-sleep steps in minutes; 0 keeps the device awake. */
static const unsigned sleep_steps[] = { 0, 2, 5, 10, 15, 30, 60 };

static unsigned sleep_minutes(void)
{
    char value[16];
    return ereaderos_config_get("idle_minutes", value, sizeof value) ? 10
        : (unsigned)strtoul(value, NULL, 10);
}

static int draw_power(const char *message)
{
    char first[64];
    unsigned minutes = sleep_minutes();
    if (minutes) (void)snprintf(first, sizeof first, "Sleep after %u minutes", minutes);
    else (void)snprintf(first, sizeof first, "Automatic sleep off");
    const char *const labels[EREADEROS_ACTION_COUNT] = {
        first, "Sooner", "Later", "Restart", "Power off", "Back"
    };
    unsigned enabled = (1U << 3) | (1U << 4) | (1U << 5);
    if (minutes != sleep_steps[0]) enabled |= 1U << 1;
    if (minutes != sleep_steps[sizeof sleep_steps / sizeof *sleep_steps - 1]) enabled |= 1U << 2;
    return ereaderos_display_draw_settings_page("Sleep & power", labels,
        message ? message : "The power button sleeps and wakes.", enabled, 1U << 0);
}

static const char *step_sleep(int direction)
{
    unsigned minutes = sleep_minutes();
    size_t count = sizeof sleep_steps / sizeof *sleep_steps, index = 0;
    while (index + 1 < count && sleep_steps[index] < minutes) ++index;
    if (direction < 0 && index > 0) --index;
    else if (direction > 0 && sleep_steps[index] <= minutes && index + 1 < count) ++index;
    char value[16], request[32], reply[96];
    (void)snprintf(value, sizeof value, "%u", sleep_steps[index]);
    (void)snprintf(request, sizeof request, "idle %u", sleep_steps[index]);
    if (ereaderos_config_set("idle_minutes", value)) return "Setting not saved.";
    return ereaderos_request(request, reply, sizeof reply) ? "Saved; applies after restart." : NULL;
}

static int draw_developer(void)
{
    static const char *const labels[EREADEROS_ACTION_COUNT] = {
        "USB network 192.168.7.2", "SSH port 2233, paired key only", "", "", "", "Back"
    };
    return ereaderos_display_draw_settings_page("Developer access", labels,
        "Connect with a USB data cable.", 1U << 5, 0x03U);
}

static int draw_page(const struct options *options, enum settings_page page)
{
    switch (page) {
    case DISPLAY: return draw_display(options, 0, -1, NULL);
    case BATTERY: return draw_battery(options);
    case POWER: return draw_power(NULL);
    case DEVELOPER: return draw_developer();
    case ROOT: break;
    }
    return draw_root();
}

int ereaderos_settings_main(int argc, char **argv)
{
    struct options options;
    struct ereaderos_geometry geometry;
    struct ereaderos_input input = {.fd = -1};
    struct ereaderos_touch touch;
    struct input_event event;
    struct sigaction action;
    size_t filled = 0;
    int result = 0, display_open = 0;
    enum settings_page current_page = ROOT;

    if (parse_options(argc, argv, &options) < 0) {
        fprintf(stderr, "usage: ereaderos-settings [--sysfs ROOT] [--input DEVICE]\n");
        return 2;
    }
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) < 0 ||
        sigaction(SIGTERM, &action, NULL) < 0 ||
        sigaction(SIGHUP, &action, NULL) < 0)
        return 125;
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
    if (draw_root() < 0) {
        result = 125;
        goto done;
    }

    while (!stop_signal) {
        struct pollfd descriptor = {input.fd, POLLIN, 0};
        int ready, x, y, selected;
        ssize_t count;
        ready = ereaderos_poll_input(&descriptor, -1, &stop_signal);
        if (ready < 0) {
            if (stop_signal) break;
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
        if (current_page == ROOT) {
            static const enum settings_page pages[] = { DISPLAY, BATTERY, POWER, DEVELOPER };
            if (selected == 5) break;
            if (selected < 0 || selected > 3) continue;
            current_page = pages[selected];
            if (draw_page(&options, current_page) < 0) { result = 125; break; }
            continue;
        }
        if (current_page == POWER && selected >= 1 && selected <= 4) {
            char reply[96];
            if (selected == 3 || selected == 4) {
                if (draw_power(selected == 3 ? "Restarting." : "Powering off.") < 0) { result = 125; break; }
                (void)ereaderos_request(selected == 3 ? "reboot" : "poweroff", reply, sizeof reply);
                continue;
            }
            if (draw_power(step_sleep(selected == 1 ? -1 : 1)) < 0) { result = 125; break; }
            continue;
        }
        if (selected == 5) {
            current_page = ROOT;
            if (draw_root() < 0) {
                result = 125;
                break;
            }
            continue;
        }
        if (current_page == BATTERY && selected == 4) {
            if (draw_battery(&options) < 0) {
                result = 125;
                break;
            }
        } else if (current_page == DISPLAY &&
                   (selected == 1 || selected == 2)) {
            struct ereaderos_frontlight_result change;
            int previous_level = -1;
            int desired_level;
            int level_override = -1;
            const char *message;

            if (read_frontlight_level(&options, &previous_level) < 0) {
                message = "Brightness unavailable";
            } else if ((selected == 1 && previous_level == 0) ||
                       (selected == 2 && previous_level == 24)) {
                /* Enforce bounds in the event handler as well as the UI mask. */
                level_override = previous_level;
                message = NULL;
            } else {
                desired_level = previous_level + (selected == 1 ? -1 : 1);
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
                    message = "Brightness failed";
                }
            }
            if (draw_display(&options, 1, level_override, message) < 0) {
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
