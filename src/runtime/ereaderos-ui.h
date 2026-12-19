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
/* FAST: black and white, not awaited. CLEAN: grayscale, awaited. SETTLE: CLEAN, not awaited. FLASH: clears ghosts. */
enum ui_wave : uint8_t { UI_FAST, UI_SETTLE, UI_CLEAN, UI_FLASH };
/* HOLD: a contact kept still for half a second, reported on release. */
enum ui_gesture : uint8_t { UI_NONE, UI_TAP, UI_HOLD, UI_LEFT_SWIPE, UI_RIGHT_SWIPE, UI_DOWN_SWIPE, UI_UP_SWIPE, UI_LIFT, UI_DRAG, UI_PRESS, UI_KEY, UI_KEYUP };
/* Where a contact began, and where it is now. */
struct ui_touch { enum ui_gesture gesture; int x, y, to_x, to_y; };
void ui_input_keys(struct ui_box box); /* the keyboard: fingers on it are keys, down and up; empty for none */

/* The icons are drawn for ereaderOS: tools/icons makes this font of only these
 * glyphs, with the line metrics of Noto Sans, so an icon is centred on the
 * digits and letters beside it. */
/* The ereaderOS mark: an e whose crossbar runs on like a line of text. */
#define UI_LOGO "\uf000"
/* The mascot: the mark with eyes, for the moments the system speaks for itself. */
#define UI_MASCOT "\uf001"
/* The sleeper, with its z: one mark for sleep everywhere, from a row in Settings to the whole sleep screen. */
#define UI_ASLEEP "\uf003"
#define UI_HOME "\ue0f5"
#define UI_BOOKS "\ue54e"
#define UI_BOOK "\ue05f"
#define UI_FOLDER "\ue0d7"
#define UI_FILE "\ue0c0"
#define UI_APPS "\ue0ff"
#define UI_APP "\ue426"
#define UI_GEAR "\ue154"
#define UI_SEARCH "\ue151"
#define UI_LIST "\ue1d9"
#define UI_RECEIVE "\ue0b2"
#define UI_DISCOVER "\ue87a" /* a compass: books to find and read */
#define UI_UPDATE "\ue145"
#define UI_CLOCK "\ue087"
#define UI_INK "\ue0b4"
#define UI_GRIP "\ue0eb"
#define UI_NEXT "\ue06f"
#define UI_BACK "\ue06e"
#define UI_DOWN "\ue06d"
#define UI_UP "\ue070"
#define UI_MOON "\ue11e"
#define UI_SUN "\ue178"
#define UI_SUN_DIM "\ue299"
#define UI_TIMER "\ue1e0"
#define UI_TRASH "\ue18e"
#define UI_TERMINAL "\ue20a"
#define UI_ERASE "\ue0ae"
#define UI_CHECK "\ue226"
#define UI_WIFI "\ue1ae"
#define UI_LOCK "\ue10b"
#define UI_SHIFT "\ue1e4"
/* A battery's level in tenths, from this one, empty, to the tenth after it, full; then the same while it charges. */
#define UI_BATTERY_0 "\uf010"

int ui_open(void);
/* No app has the screen: a reader that crashed in night mode left the panel inverting. */
bool ui_own(void);
/* Dark mode: the panel inverts every update in hardware, at no drawing cost. */
void ui_night(bool on);
/* High contrast: gray text is drawn black. */
void ui_contrast(bool on);
void ui_close(void);
bool ui_inside(struct ui_box box, int x, int y);
/* Nothing is drawn from this row down; text ends at a whole line. */
void ui_clip(int bottom);
void ui_fill(struct ui_box box, uint8_t gray);
/* A rounded rectangle; a radius of half the height gives a pill or a disc. */
void ui_round(struct ui_box box, int radius, uint8_t gray);
/* The pressed state: a rounded border inside the box that keeps its label readable. */
void ui_frame(struct ui_box box, int width, int radius, uint8_t gray);
/* Rounds an image's corners by painting what lies outside them. */
void ui_corners(struct ui_box box, int radius, uint8_t gray);
/* Fits text into at most `lines` lines of the box, ending in an ellipsis when
 * cut; one line is centred vertically. Returns the box the text covers. */
struct ui_box ui_text(struct ui_box box, const char *text, int px, enum ui_font font,
                      enum ui_align align, uint8_t gray, int lines);
/* Whether each word of the text fits the width whole at this size: a word too wide is cut letter by letter. */
bool ui_words_fit(const char *text, int width, int px, enum ui_font font);
/* How many lines the text takes at this width and size, drawing nothing. */
int ui_text_lines(const char *text, int width, int px, enum ui_font font);
/* Where one line of text at this size, centred in the box, puts its baseline. */
int ui_baseline(struct ui_box box, int px);
/* A mark whose ink, `height` px tall, is centred on the line `middle`, as a digit's is on its own, and placed
 * across the box as align says: low and high are its ink in the icon font's units. Returns the box it covers. */
struct ui_box ui_mark(struct ui_box box, int middle, const char *mark, int low, int high, int height, enum ui_align align, uint8_t gray);
/* A photo (a cover, a picture) as it is, night or not: the panel inverts night pages, so a photo goes down
 * inverted first and comes out as it was. Icons and logos stay with ui_image and invert with the page. */
void ui_picture(struct ui_box box, const uint8_t *pixels, int width, int height);
/* Bilinear scale of a row-major grayscale image into the box. */
void ui_image(struct ui_box box, const uint8_t *pixels, int width, int height);
int ui_show(struct ui_box box, enum ui_wave wave);
void ui_record(const char *path); /* every refresh kept in this file, or none when null */
uint8_t *ui_pixels(size_t *bytes);
/* A whole screen shown from the framebuffer's second screen, the first left as it is to be read; false
 * when the panel cannot pan. ui_show_back returns to the first screen once it holds what is shown. */
bool ui_show_aside(const uint8_t *image, enum ui_wave wave);
void ui_show_back(void);

/* The touch panel, opened non-blocking; feed it every event read. */
int ui_input_open(void);
bool ui_input_feed(const struct input_event *event, struct ui_touch *touch);
/* A contact that starts from this row down lifts at once: it may slide to a choice. */
void ui_input_grab(int top, struct ui_box box);
void ui_input_forget(int fd);
/* A still contact lifts what is under it: the milliseconds until then, 0 when it does now, -1 without one. */
int ui_input_lift(int64_t now_us, struct ui_touch *touch);
#endif
