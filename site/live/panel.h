/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
/* The size the panel has on the page, in the page's pixels; a blank one, for the interface to draw again. */
void panel_size(int width, int height);
/* All of it counts as changed: something else was drawn over the page. */
void panel_whole(void);
/* What changed since the last call, in the page's pixels: how many boxes, of 8. */
int panel_changed(int32_t boxes[][4]);
/* RGBA, as a canvas takes it. */
const uint32_t *panel_pixels(void);
/* A cover: a JPEG as 8-bit gray, or nullptr. */
uint8_t *panel_jpeg(const uint8_t *bytes, int size, int *width, int *height);
