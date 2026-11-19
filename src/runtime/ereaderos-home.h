/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_HOME_H
#define EREADEROS_HOME_H
#include "ereaderos-c23.h"
#include <linux/input.h>

#define EREADEROS_ACTION_COUNT 6
#define EREADEROS_HOME_ACTION_COUNT 9
#define EREADEROS_FILES_PAGE_SIZE 8
#define EREADEROS_FILES_ACTION_COUNT (EREADEROS_FILES_PAGE_SIZE + 3)
#define EREADEROS_MAX_ACTION_COUNT EREADEROS_FILES_ACTION_COUNT
#define EREADEROS_TOUCH_SLOTS 16

static_assert(EREADEROS_MAX_ACTION_COUNT < sizeof(unsigned int) * CHAR_BIT,
              "every action must fit the enabled action mask");
static_assert(EREADEROS_HOME_ACTION_COUNT <= EREADEROS_MAX_ACTION_COUNT,
              "geometry must contain every Home action");

enum ereaderos_action {
    EREADEROS_CONTINUE, EREADEROS_BOOKS, EREADEROS_TERMINAL,
    EREADEROS_FILES, EREADEROS_SETTINGS, EREADEROS_EXIT,
    EREADEROS_RECENT1 = 6, EREADEROS_RECENT2 = 7, EREADEROS_RECENT3 = 8
};
struct ereaderos_rect { int left, top, right, bottom; };
struct ereaderos_geometry {
    int width, height;
    unsigned int action_count;
    struct ereaderos_rect actions[EREADEROS_MAX_ACTION_COUNT];
};
/* Single foreground display owner. Negative return means failure. */
int ereaderos_display_open(struct ereaderos_geometry *geometry);
int ereaderos_display_open_home(struct ereaderos_geometry *geometry);
int ereaderos_display_open_files(struct ereaderos_geometry *geometry);
int ereaderos_display_draw(const char *status, unsigned int enabled);
/* Borrowed checked basename; nullable when no current book resolves. */
int ereaderos_display_draw_home(const char *book_title, const char *status,
                                unsigned int enabled);
int ereaderos_display_draw_menu(const char *title,
                                const char *const labels[EREADEROS_ACTION_COUNT],
                                const char *status, unsigned int enabled);
/* Information rows are readable, have no action divider and cannot be enabled. */
int ereaderos_display_draw_settings_page(const char *title,
    const char *const labels[EREADEROS_ACTION_COUNT], const char *status,
    unsigned int enabled, unsigned int information);
int ereaderos_display_draw_files(
    const char *const labels[EREADEROS_FILES_ACTION_COUNT],
    const char *status, unsigned int enabled);
struct ereaderos_book_state;
int ereaderos_display_draw_home_books(const struct ereaderos_book_state *books,
    const char *fallback_title, const char *status, unsigned int enabled);
int ereaderos_display_close(void);
/* ereaderosd only: show before sleep, hide after wake. */
int ereaderos_display_sleep_banner(bool show);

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
