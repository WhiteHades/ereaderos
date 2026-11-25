/* The panel answers as the device's does; nothing else is asked. */
#pragma once
#include <linux/fb.h>
#include <string.h>
#define ioctl(fd, request, out) page_ioctl(request, (void *)(uintptr_t)(out))
static inline int page_ioctl(unsigned long request, void *out)
{
    if (request == FBIOGET_FSCREENINFO) memcpy(out, "mxc_epdc_fb", 12);
    else if (request == FBIOGET_VSCREENINFO) *(struct fb_var_screeninfo *)out = (struct fb_var_screeninfo){ 1, FB_ROTATE_CCW, 0, 8 };
    else return -1;
    return 0;
}
