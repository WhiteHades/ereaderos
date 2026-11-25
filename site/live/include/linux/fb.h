#pragma once
#include <stdint.h>
struct fb_var_screeninfo { uint32_t grayscale, rotate, activate, bits_per_pixel, yres_virtual, yoffset; };
struct fb_fix_screeninfo { char id[16]; };
enum { FB_ROTATE_CCW = 3, FB_ACTIVATE_NOW = 0, FBIOGET_VSCREENINFO = 0x4600, FBIOPUT_VSCREENINFO, FBIOGET_FSCREENINFO, FBIOPAN_DISPLAY = 0x4606 };
