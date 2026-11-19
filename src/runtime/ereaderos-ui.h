/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The e-ink surface: the PW4's portrait 8-bit framebuffer drawn in place,
 * FBInk only for text and panel refreshes, and one Goodix gesture reader. */
#ifndef EREADEROS_UI_H
#define EREADEROS_UI_H
#include "ereaderos-c23.h"
#include <linux/input.h>
#include <stddef.h>
#include <stdint.h>

constexpr int UI_W = 1072, UI_H = 1448;

struct ui_box { int x, y, w, h; };
enum ui_font : uint8_t { UI_REGULAR, UI_BOLD, UI_ICON };
enum ui_align : uint8_t { UI_LEFT, UI_CENTER, UI_RIGHT };
/* FAST: black and white, not awaited. CLEAN: grayscale, awaited. FLASH: clears ghosts. */
enum ui_wave : uint8_t { UI_FAST, UI_CLEAN, UI_FLASH };
/* HOLD: a contact kept still for half a second, reported on release. */
enum ui_gesture : uint8_t { UI_NONE, UI_TAP, UI_HOLD, UI_LEFT_SWIPE, UI_RIGHT_SWIPE, UI_DOWN_SWIPE, UI_UP_SWIPE };
struct ui_touch { enum ui_gesture gesture; int x, y; };

/* Font Awesome 4 code points in KOReader's symbols font, as UTF-8. */
#define UI_HOME "\uf015"
#define UI_BOOKS "\uf02d"
#define UI_FOLDER "\uf07b"
#define UI_FILE "\uf016"
#define UI_MORE "\uf141"
#define UI_LIGHT "\uf185"
#define UI_MINUS "\uf068"
#define UI_PLUS "\uf067"
#define UI_BOLT "\uf0e7"
#define UI_BACK "\uf053"
#define UI_NEXT "\uf054"
#define UI_DOWN "\uf078"
#define UI_UP "\uf077"
#define UI_APPS "\uf009"
#define UI_GEAR "\uf013"
#define UI_SEARCH "\uf002"
#define UI_GRID "\uf00a"
#define UI_LIST "\uf03a"
#define UI_TRASH "\uf1f8"
#define UI_MOON "\uf186"
#define UI_FONT "\uf031"
#define UI_CLOCK "\uf017"
#define UI_INFO "\uf05a"
#define UI_TERMINAL "\uf120"
#define UI_RESTART "\uf021"
#define UI_POWER "\uf011"
#define UI_BATTERY "\uf240"
#define UI_ERASE "\uf060"
/* A text chevron for a row that opens a page, drawn in the interface font. */
#define UI_NEXT_TEXT "\u203a"

int ui_open(void);
/* Dark mode: the panel inverts every update in hardware, at no drawing cost. */
void ui_night(bool on);
void ui_close(void);
bool ui_inside(struct ui_box box, int x, int y);
void ui_fill(struct ui_box box, uint8_t gray);
/* A rounded rectangle; a radius of half the height gives a pill or a disc. */
void ui_round(struct ui_box box, int radius, uint8_t gray);
/* The pressed state: a border inside the box that keeps its label readable. */
void ui_frame(struct ui_box box, int width, uint8_t gray);
/* Fits text into at most `lines` lines of the box, ending in an ellipsis when
 * cut; one line is centred vertically. Returns the box the text covers. */
struct ui_box ui_text(struct ui_box box, const char *text, int px, enum ui_font font,
                      enum ui_align align, uint8_t gray, int lines);
/* Bilinear scale of a row-major grayscale image into the box. */
void ui_image(struct ui_box box, const uint8_t *pixels, int width, int height);
int ui_show(struct ui_box box, enum ui_wave wave);
uint8_t *ui_pixels(size_t *bytes);

/* The touch panel, opened non-blocking; feed it every event read. */
int ui_input_open(void);
bool ui_input_feed(const struct input_event *event, struct ui_touch *touch);
#endif
