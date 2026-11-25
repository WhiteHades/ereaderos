/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The part of FBInk's interface ereaderos-ui.c uses, over a panel in memory. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t FG_COLOR_INDEX_T;
enum { WFM_DU, WFM_GC16, FNT_REGULAR = 0, FNT_ITALIC, FNT_BOLD, NO_PADDING = 0 };
#define LAST_MARKER 0u
typedef struct {
    bool is_quiet, no_viewport, no_refresh, is_bgless, is_nightmode, is_flashing, is_inverted, is_centered, is_halfway;
    uint8_t wfm_mode, fg_color;
} FBInkConfig;
typedef struct { uint32_t scanline_stride, screen_width, screen_height, bpp; } FBInkState;
typedef struct {
    struct { short top, bottom, left, right; } margins;
    unsigned short size_px;
    bool no_truncation, compute_only;
    uint8_t padding, style;
} FBInkOTConfig;
typedef struct { unsigned short computed_lines; bool truncated; struct { unsigned short width, height; } bbox; } FBInkOTFit;
int fbink_open(void);
int fbink_close(int fd);
int fbink_init_ereaderos_native_pw4(int fd, const FBInkConfig *c);
void fbink_get_state(const FBInkConfig *c, FBInkState *s);
int fbink_add_ot_font(const char *path, int style);
int fbink_free_ot_fonts(void);
uint8_t *fbink_get_fb_pointer(int fd, size_t *size);
int fbink_print_ot(int fd, const char *text, const FBInkOTConfig *o, const FBInkConfig *c, FBInkOTFit *fit);
static inline int fbink_update_pen_colors(const FBInkConfig *) { return 0; } /* text takes its own gray here */
int fbink_refresh(int fd, uint32_t top, uint32_t left, uint32_t width, uint32_t height, const FBInkConfig *c);
int fbink_wait_for_complete(int fd, uint32_t marker);
