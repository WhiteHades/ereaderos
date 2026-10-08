/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Text renderer backed by FBInk.
 *
 * FBInk is Copyright (C) NiLuJe and contributors, licensed under
 * GNU GPL version 3 or later. This file links against that GPL library;
 * it does not claim an MIT license for the linked work.
 */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-home.h"
#include "ereaderos-device-profile.h"
#include "ereaderos-launch-markers.h"
#include "fbink.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const action_labels[EREADEROS_ACTION_COUNT] = {
    "Continue reading",
    "Books",
    "Terminal",
    "Files",
    "Settings",
    "End session",
};

static int framebuffer_fd = -1;
static bool display_active;
static bool first_draw;
static bool ot_fonts_initialized;
static int display_error;
static FBInkConfig base_config;
static FBInkState fb_state;
static int action_start_row;
static int action_slot_rows;
static char previous_status[512];
static char previous_title[512];
static char previous_labels[EREADEROS_ACTION_COUNT][512];

static int negative_errno(int fallback)
{
    return -(errno != 0 ? errno : fallback);
}

static int close_active(void)
{
    int fd = framebuffer_fd;
    int result = 0;

    framebuffer_fd = -1;
    display_active = false;
    first_draw = false;
    memset(&base_config, 0, sizeof(base_config));
    memset(&fb_state, 0, sizeof(fb_state));
    memset(previous_status, 0, sizeof(previous_status));
    memset(previous_title, 0, sizeof(previous_title));
    memset(previous_labels, 0, sizeof(previous_labels));
    if (ot_fonts_initialized) {
        int free_result = fbink_free_ot_fonts();
        ot_fonts_initialized = false;
        if (free_result < 0)
            result = free_result;
    }
    if (fd >= 0) {
        int close_result = fbink_close(fd);
        if (result == 0 && close_result < 0)
            result = close_result;
    }
    if (result < 0)
        display_error = result;
    return result;
}

static int print_line(const char *text, int row, bool clear)
{
    FBInkConfig config = base_config;
    FBInkOTConfig ot_config = { 0 };
    FBInkOTFit fit = { 0 };
    uint64_t top;
    uint64_t bottom;
    uint64_t requested_size;
    int result;

    if (row < 0 || row > SHRT_MAX || fb_state.font_w == 0 ||
        fb_state.font_h == 0 || fb_state.screen_height == 0)
        return -ERANGE;
    top = (uint64_t)(unsigned int)row * fb_state.font_h;
    if (top + fb_state.font_h > fb_state.screen_height || top > SHRT_MAX)
        return -ERANGE;
    bottom = fb_state.screen_height - top - fb_state.font_h;
    if (bottom > SHRT_MAX)
        return -ERANGE;

    /* Preserve the existing fixed-cell row as the exact OT drawing rectangle.
     * 1.5x the old cell width is a conservative monospace pixel-size estimate;
     * reject unexpected wrap/truncation below rather than touching other rows. */
    requested_size = ((uint64_t)fb_state.font_w * 3U) / 2U;
    if (requested_size > fb_state.font_h)
        requested_size = fb_state.font_h;
    if (requested_size == 0 || requested_size > USHRT_MAX)
        return -ERANGE;
    ot_config.margins.top = (short int)top;
    ot_config.margins.bottom = (short int)bottom;
    ot_config.size_px = (unsigned short int)requested_size;
    ot_config.is_centered = true;
    ot_config.padding = FULL_PADDING;
    ot_config.no_truncation = true;

    config.is_cleared = clear;
    config.is_centered = true;
    config.is_halfway = true;
    config.is_quiet = true;
    config.no_refresh = true;
    result = fbink_print_ot(framebuffer_fd, text, &ot_config, &config, &fit);
    if (result < 0)
        return result;
    /* FBInk returns zero after a valid final line when no further line fits. */
    if (fit.rendered_lines != 1U || fit.truncated)
        return -ENOSPC;
    return 0;
}

static int sanitize_ascii(const char *text, char output[512], size_t limit,
                          const char *fallback, bool mark_truncated)
{
    size_t input = 0;
    size_t written = 0;

    if (limit >= 512)
        return -ERANGE;
    if (text == NULL || text[0] == '\0')
        text = fallback;
    while (text[input] != '\0' && written < limit) {
        unsigned char byte = (unsigned char)text[input++];

        /* Keep one printable cell per byte and prohibit injected rows. */
        output[written++] = byte >= 0x20 && byte <= 0x7e ? (char)byte : '?';
    }
    if (mark_truncated && text[input] != '\0' && written > 0)
        output[written - 1] = '~';
    output[written] = '\0';
    if (written == 0)
        return -EINVAL;
    return 0;
}

static int format_action_label(const char *label, bool available, char output[512])
{
    static const char unavailable[] = " (unavailable)";
    size_t suffix_length = available ? 0 : sizeof(unavailable) - 1;
    size_t base_limit = (size_t)fb_state.max_cols - suffix_length;
    size_t base_length;
    int result;

    /* An empty dynamic entry cell means visually blank, even when disabled. */
    if (label != NULL && label[0] == '\0') {
        output[0] = ' ';
        output[1] = '\0';
        return 0;
    }

    result = sanitize_ascii(label, output, base_limit, "Unnamed action", true);
    if (result < 0)
        return result;
    base_length = strlen(output);
    if (suffix_length != 0) {
        memcpy(output + base_length, unavailable, suffix_length + 1);
        base_length += suffix_length;
    }
    if (base_length > fb_state.max_cols)
        return -ERANGE;
    return 0;
}

static int render_action(int index, const char *label)
{
    int row;
    row = action_start_row + index * action_slot_rows + action_slot_rows / 2;
    return print_line(label, row, false);
}

static int validate_layout(struct ereaderos_geometry *geometry)
{
    unsigned int rows = fb_state.max_rows;
    unsigned int cols = fb_state.max_cols;
    unsigned int slot_rows;
    unsigned int available_rows;
    unsigned int slack;
    unsigned int first_row;
    unsigned int index;
    uint64_t needed_height;
    uint64_t needed_width;

    if (fb_state.screen_width == 0 || fb_state.screen_height == 0 ||
        fb_state.font_w == 0 || fb_state.font_h == 0 || rows == 0 || cols == 0)
        return -ERANGE;
    if (fb_state.screen_width > INT_MAX || fb_state.screen_height > INT_MAX ||
        rows > SHRT_MAX || cols < 22)
        return -ERANGE;

    needed_height = (uint64_t)rows * (uint64_t)fb_state.font_h;
    needed_width = (uint64_t)cols * (uint64_t)fb_state.font_w;
    if (needed_height > fb_state.screen_height || needed_width > fb_state.screen_width)
        return -ERANGE;

    /* One heading row, one status row, and at least two rows per action. */
    if (rows < 14)
        return -ERANGE;
    available_rows = rows - 2;
    slot_rows = available_rows / EREADEROS_ACTION_COUNT;
    if (slot_rows < 2)
        return -ERANGE;
    slack = available_rows - slot_rows * EREADEROS_ACTION_COUNT;
    first_row = 1 + slack / 2;
    if (first_row + slot_rows * EREADEROS_ACTION_COUNT > rows - 1)
        return -ERANGE;

    if (geometry != NULL) {
        geometry->width = (int)fb_state.screen_width;
        geometry->height = (int)fb_state.screen_height;
        for (index = 0; index < EREADEROS_ACTION_COUNT; ++index) {
            uint64_t top = (uint64_t)(first_row + index * slot_rows) * fb_state.font_h;
            uint64_t bottom = top + (uint64_t)slot_rows * fb_state.font_h;

            if (top >= bottom || bottom > fb_state.screen_height || bottom > INT_MAX)
                return -ERANGE;
            geometry->actions[index].left = 0;
            geometry->actions[index].top = (int)top;
            geometry->actions[index].right = (int)fb_state.screen_width;
            geometry->actions[index].bottom = (int)bottom;
        }
    }

    action_start_row = (int)first_row;
    action_slot_rows = (int)slot_rows;
    return 0;
}

int ereaderos_display_open(struct ereaderos_geometry *geometry)
{
    int fd;
    int flags;
    int result;
    const char *platform = getenv("EREADEROS_PLATFORM");
    bool native = platform != NULL && strcmp(platform, "pw4-native-v1") == 0;

    if (geometry == NULL)
        return -EINVAL;
    if (display_active || framebuffer_fd >= 0)
        return -EBUSY;
    display_error = 0;
    if (platform != NULL && platform[0] != '\0' && !native)
        return -ENOTSUP;
    if (native) {
        struct ereaderos_device_profile profile;
        if (ereaderos_device_profile_qualify_native("/", &profile) < 0)
            return -(profile.system_errno != 0 ? profile.system_errno : ENOTSUP);
    }

    fd = fbink_open();
    if (fd < 0)
        return fd;
    framebuffer_fd = fd;
    flags = fcntl(fd, F_GETFD);
    if (flags < 0 || fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0) {
        result = negative_errno(EIO);
        {
            int close_result = close_active();
            return close_result < 0 ? close_result : result;
        }
    }

    if (native) {
        struct ereaderos_device_mode mode;
        if (ereaderos_device_profile_read_mode(fd, &mode) < 0 ||
            !mode.active_y8 || mode.rotate != 3) {
            result = -(mode.system_errno != 0 ? mode.system_errno : ENOTSUP);
            int close_result = close_active();
            return close_result < 0 ? close_result : result;
        }
    }

    memset(&base_config, 0, sizeof(base_config));
    /* On the measured 300 DPI PW4 this gives 48 pixel text cells. */
    base_config.fontmult = 6;
    base_config.is_centered = true;
    base_config.is_quiet = true;
    base_config.no_viewport = true;
    base_config.no_refresh = true;
    result = native ? fbink_init_ereaderos_native_pw4(framebuffer_fd, &base_config)
                    : fbink_init(framebuffer_fd, &base_config);
    if (result < 0) {
        int close_result = close_active();
        return close_result < 0 ? close_result : result;
    }

    memset(&fb_state, 0, sizeof(fb_state));
    fbink_get_state(&base_config, &fb_state);
    /* PW4 reports native rotation 3 for its portrait 1072x1448 buffer. FBInk
     * treats modern Kindle buffer coordinates directly. This pilot supports
     * that measured native state and the raw portrait touch axes only.
     * Refuse a different orientation before drawing instead of exposing wrong
     * hit targets. A later device-qualified transform can widen this contract. */
    if (fb_state.screen_width != 1072 || fb_state.screen_height != 1448 ||
        strcmp(fb_state.device_name,"PaperWhite 4") || fb_state.bpp != 8 ||
        fb_state.current_rota != 3 || fb_state.touch_swap_axes ||
        fb_state.touch_mirror_x || fb_state.touch_mirror_y ||
        fb_state.is_ntx_quirky_landscape) {
        int close_result = close_active();
        return close_result < 0 ? close_result : -ENOTSUP;
    }
    memset(geometry, 0, sizeof(*geometry));
    result = validate_layout(geometry);
    if (result < 0) {
        int close_result = close_active();
        return close_result < 0 ? close_result : result;
    }
    ot_fonts_initialized = true;
    result = fbink_add_ot_font(
        "/opt/koreader/fonts/ereaderos/JetBrainsMono-Regular.ttf", FNT_REGULAR);
    if (result < 0) {
        int close_result = close_active();
        return close_result < 0 ? close_result : result;
    }

    display_active = true;
    first_draw = true;
    previous_status[0] = '\0';
    previous_title[0] = '\0';
    memset(previous_labels, 0, sizeof(previous_labels));
    return 0;
}

int ereaderos_display_draw_menu(const char *title,
                               const char *const labels[EREADEROS_ACTION_COUNT],
                               const char *status, unsigned int enabled)
{
    char safe_title[512], safe_status[512];
    char safe_labels[EREADEROS_ACTION_COUNT][512];
    unsigned int valid_mask = (1U << EREADEROS_ACTION_COUNT) - 1U;
    unsigned int index;
    bool title_changed;
    bool status_changed;
    bool label_changed[EREADEROS_ACTION_COUNT];
    uint32_t dirty_top = UINT32_MAX;
    uint32_t dirty_bottom = 0;
    FBInkConfig refresh_config = base_config;
    int result;

    if (!display_active || framebuffer_fd < 0 || labels == NULL)
        return labels == NULL ? -EINVAL : -ENODEV;
    enabled &= valid_mask;
    result = sanitize_ascii(title, safe_title, fb_state.max_cols,
                            "ereaderOS", true);
    if (result < 0)
        goto failed;
    result = sanitize_ascii(status, safe_status, fb_state.max_cols,
                            "Ready", false);
    if (result < 0)
        goto failed;

    title_changed = first_draw || strcmp(previous_title, safe_title) != 0;
    status_changed = first_draw || strcmp(previous_status, safe_status) != 0;
    for (index = 0; index < EREADEROS_ACTION_COUNT; ++index) {
        result = format_action_label(labels[index],
                                     (enabled & (1U << index)) != 0,
                                     safe_labels[index]);
        if (result < 0)
            goto failed;
        label_changed[index] = first_draw ||
            strcmp(previous_labels[index], safe_labels[index]) != 0;
    }

    if (!title_changed && !status_changed) {
        bool any_label_changed = false;
        for (index = 0; index < EREADEROS_ACTION_COUNT; ++index)
            any_label_changed = any_label_changed || label_changed[index];
        if (!any_label_changed)
            return 0;
    }

    if (title_changed) {
        result = print_line(safe_title, 0, first_draw);
        if (result < 0)
            goto failed;
        dirty_top = 0;
        dirty_bottom = fb_state.font_h;
    }

    for (index = 0; index < EREADEROS_ACTION_COUNT; ++index) {
        if (label_changed[index]) {
            unsigned int text_row = (unsigned int)action_start_row +
                                    index * (unsigned int)action_slot_rows +
                                    (unsigned int)action_slot_rows / 2U;

            result = render_action((int)index, safe_labels[index]);
            if (result < 0)
                goto failed;
            if ((uint64_t)(text_row + 1U) * fb_state.font_h > fb_state.screen_height) {
                result = -ERANGE;
                goto failed;
            }
            if ((uint32_t)(text_row * fb_state.font_h) < dirty_top)
                dirty_top = (uint32_t)(text_row * fb_state.font_h);
            if ((uint32_t)((text_row + 1U) * fb_state.font_h) > dirty_bottom)
                dirty_bottom = (uint32_t)((text_row + 1U) * fb_state.font_h);
        }
    }

    if (status_changed) {
        unsigned int status_row = fb_state.max_rows - 1U;

        ereaderos_launch_mark("display_status_print_begin");
        result = print_line(safe_status, (int)status_row, false);
        if (result < 0) {
            ereaderos_launch_mark("display_status_print_error");
            goto failed;
        }
        ereaderos_launch_mark("display_status_print_end");
        if ((uint64_t)(status_row + 1U) * fb_state.font_h > fb_state.screen_height) {
            result = -ERANGE;
            goto failed;
        }
        if ((uint32_t)(status_row * fb_state.font_h) < dirty_top)
            dirty_top = (uint32_t)(status_row * fb_state.font_h);
        if ((uint32_t)((status_row + 1U) * fb_state.font_h) > dirty_bottom)
            dirty_bottom = (uint32_t)((status_row + 1U) * fb_state.font_h);
    }

    if (first_draw) {
        dirty_top = 0;
        dirty_bottom = fb_state.screen_height;
    }
    if (dirty_top == UINT32_MAX || dirty_bottom <= dirty_top) {
        result = -ERANGE;
        goto failed;
    }
    refresh_config.is_cleared = false;
    /* Erase the previous app's eInk image once, then use partial refreshes. */
    refresh_config.is_flashing = first_draw;
    ereaderos_launch_mark("display_refresh_begin");
    result = fbink_refresh(framebuffer_fd, dirty_top, 0,
                           fb_state.screen_width, dirty_bottom - dirty_top,
                           &refresh_config);
    if (result < 0) {
        ereaderos_launch_mark("display_refresh_error");
        goto failed;
    }
    ereaderos_launch_mark("display_refresh_submitted");
    ereaderos_launch_mark("display_wait_begin");
    result = fbink_wait_for_complete(framebuffer_fd, LAST_MARKER);
    if (result < 0) {
        ereaderos_launch_mark("display_wait_error");
        goto failed;
    }
    ereaderos_launch_mark("display_wait_complete");

    memcpy(previous_title, safe_title, strlen(safe_title) + 1);
    for (index = 0; index < EREADEROS_ACTION_COUNT; ++index)
        memcpy(previous_labels[index], safe_labels[index],
               strlen(safe_labels[index]) + 1);
    memcpy(previous_status, safe_status, strlen(safe_status) + 1);
    first_draw = false;
    return 0;

failed:
    {
        int close_result = close_active();
        display_error = close_result < 0 ? close_result : result;
        return display_error;
    }
}

int ereaderos_display_draw(const char *status, unsigned int enabled)
{
    return ereaderos_display_draw_menu("ereaderOS", action_labels,
                                       status, enabled);
}

int ereaderos_display_close(void)
{
    if (!display_active && framebuffer_fd < 0)
        return display_error;
    {
        int result = close_active();
        return result < 0 ? result : display_error;
    }
}
