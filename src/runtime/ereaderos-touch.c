/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ereaderos-home.h"

#include <string.h>

static void clear_contacts(struct ereaderos_touch *touch)
{
    memset(touch->slots, 0, sizeof(touch->slots));
    touch->slot = 0;
    touch->multi = 0;
    touch->pending = 0;
    touch->pending_x = 0;
    touch->pending_y = 0;
}

void ereaderos_touch_reset(struct ereaderos_touch *touch)
{
    if (touch == NULL)
        return;
    memset(touch, 0, sizeof(*touch));
}

static int active_contacts(const struct ereaderos_touch *touch)
{
    int i, count = 0;
    for (i = 0; i < EREADEROS_TOUCH_SLOTS; ++i)
        if (touch->slots[i].active)
            ++count;
    return count;
}

static void quarantine(struct ereaderos_touch *touch)
{
    clear_contacts(touch);
    touch->dropped = 1;
}

static void update_position(struct ereaderos_touch_slot *slot, int x_axis, int value)
{
    long long dx, dy;

    if (x_axis) {
        slot->x = value;
        slot->have_x = 1;
    } else {
        slot->y = value;
        slot->have_y = 1;
    }
    if (!slot->active || !slot->started || !slot->have_x || !slot->have_y)
        return;
    if (slot->moved)
        return;
    dx = (long long)slot->x - slot->start_x;
    dy = (long long)slot->y - slot->start_y;
    if (dx > 60 || dx < -60 || dy > 60 || dy < -60 ||
        dx * dx + dy * dy > 3600)
        slot->moved = 1;
}

int ereaderos_touch_feed(struct ereaderos_touch *touch,
                        const struct input_event *event, int *x, int *y)
{
    struct ereaderos_touch_slot *slot;
    int active;

    if (touch == NULL || event == NULL)
        return 0;
    if (event->type == EV_SYN && event->code == SYN_DROPPED) {
        quarantine(touch);
        return 0;
    }
    if (touch->dropped) {
        if (event->type == EV_SYN && event->code == SYN_REPORT) {
            clear_contacts(touch);
            touch->dropped = 0;
        }
        return 0;
    }
    if (event->type == EV_SYN && event->code == SYN_REPORT) {
        int i;
        for (i = 0; i < EREADEROS_TOUCH_SLOTS; ++i) {
            slot = &touch->slots[i];
            if (slot->active && !slot->started && slot->have_x && slot->have_y) {
                slot->start_x = slot->x;
                slot->start_y = slot->y;
                slot->started = 1;
            }
        }
        int emit = touch->pending && !touch->multi && active_contacts(touch) == 0;
        if (emit && x != NULL && y != NULL) {
            *x = touch->pending_x;
            *y = touch->pending_y;
        } else {
            emit = 0;
        }
        touch->pending = 0;
        if (touch->multi && active_contacts(touch) == 0)
            touch->multi = 0;
        return emit;
    }
    if (event->type != EV_ABS)
        return 0;

    if (event->code == ABS_MT_SLOT) {
        if (event->value < 0 || event->value >= EREADEROS_TOUCH_SLOTS) {
            quarantine(touch);
            return 0;
        }
        touch->slot = event->value;
        return 0;
    }
    slot = &touch->slots[touch->slot];
    if (event->code == ABS_MT_TRACKING_ID) {
        if (event->value < -1 || (event->value >= 0 && slot->active)) {
            quarantine(touch);
            return 0;
        }
        if (event->value == -1) {
            if (slot->active && !slot->started && slot->have_x && slot->have_y) {
                slot->start_x = slot->x;
                slot->start_y = slot->y;
                slot->started = 1;
            }
            if (slot->active && !touch->multi && slot->started &&
                slot->have_x && slot->have_y && !slot->moved) {
                touch->pending = 1;
                touch->pending_x = slot->start_x;
                touch->pending_y = slot->start_y;
            }
            slot->active = 0;
            slot->started = 0;
            slot->moved = 0;
            return 0;
        }
        active = active_contacts(touch);
        if (active != 0 || touch->pending) {
            touch->multi = 1;
            touch->pending = 0;
        }
        slot->active = 1;
        slot->started = 0;
        slot->moved = 0;
        return 0;
    }
    if (event->code == ABS_MT_POSITION_X) {
        update_position(slot, 1, event->value);
        return 0;
    }
    if (event->code == ABS_MT_POSITION_Y) {
        update_position(slot, 0, event->value);
        return 0;
    }
    return 0;
}
