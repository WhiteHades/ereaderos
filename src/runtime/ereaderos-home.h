/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_HOME_H
#define EREADEROS_HOME_H
#include "ereaderos-c23.h"
#include <linux/input.h>

#define EREADEROS_ACTION_COUNT 6
#define EREADEROS_TOUCH_SLOTS 16

static_assert(EREADEROS_ACTION_COUNT <= sizeof(unsigned int) * CHAR_BIT,
              "every action must fit the enabled action mask");

enum ereaderos_action {
    EREADEROS_CONTINUE, EREADEROS_BOOKS, EREADEROS_TERMINAL,
    EREADEROS_FILES, EREADEROS_SETTINGS, EREADEROS_EXIT
};
struct ereaderos_rect { int left, top, right, bottom; };
struct ereaderos_geometry {
    int width, height;
    struct ereaderos_rect actions[EREADEROS_ACTION_COUNT];
};
/* Single foreground display owner. Negative return means failure. */
int ereaderos_display_open(struct ereaderos_geometry *geometry);
int ereaderos_display_draw(const char *status, unsigned int enabled);
int ereaderos_display_draw_menu(const char *title,
                                const char *const labels[EREADEROS_ACTION_COUNT],
                                const char *status, unsigned int enabled);
int ereaderos_display_close(void);

struct ereaderos_touch_slot {
    int active, have_x, have_y, x, y, start_x, start_y, moved, started;
};
struct ereaderos_touch {
    struct ereaderos_touch_slot slots[EREADEROS_TOUCH_SLOTS];
    int slot, dropped, multi, pending, pending_x, pending_y;
};
void ereaderos_touch_reset(struct ereaderos_touch *touch);
/* Return 1 once per single contact tap at SYN_REPORT, otherwise 0.
 * Drag, multi contact and dropped-event frames never launch an action. */
int ereaderos_touch_feed(struct ereaderos_touch *touch,
                        const struct input_event *event, int *x, int *y);
#endif
