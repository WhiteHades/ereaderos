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
#include "ereaderos-book-state.h"
#include "ereaderos-device-profile.h"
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
    "Library",
    "Terminal",
    "Files",
    "Settings",
    "Sleep",
};

static int framebuffer_fd = -1;
static bool display_active;
static bool first_draw;
static bool home_layout;
static unsigned int previous_enabled;
static unsigned int previous_information;
static bool ot_fonts_initialized;
static int display_error;
static FBInkConfig base_config;
static FBInkState fb_state;
static struct ereaderos_geometry layout;
static struct ereaderos_rect heading_rect;
static struct ereaderos_rect status_rect;
static char previous_status[512];
static char previous_title[512];
static char previous_labels[EREADEROS_MAX_ACTION_COUNT][512];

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
    home_layout = false;
    previous_enabled = 0;
    previous_information = 0;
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

static int paint_rect(const struct ereaderos_rect *rect, uint8_t gray)
{
    FBInkRect area = {
        .left = (unsigned short int)rect->left,
        .top = (unsigned short int)rect->top,
        .width = (unsigned short int)(rect->right - rect->left),
        .height = (unsigned short int)(rect->bottom - rect->top),
    };
    return fbink_fill_rect_gray(framebuffer_fd, &base_config, &area, false, gray);
}

static int home_text(const char *text, struct ereaderos_rect rect,
                     FONT_STYLE_T style, unsigned int size, bool inverted);
static void home_text_copy(char output[256], const char *input);

static int format_action_label(const char *label, bool available, char output[512])
{
    char bounded[256];
    home_text_copy(bounded, label);
    (void)snprintf(output, 512, "%s%s",
                   bounded[0] && !available ? "Unavailable: " : "", bounded);
    return 0;
}

static int validate_layout(struct ereaderos_geometry *geometry)
{
    unsigned int width = fb_state.screen_width;
    unsigned int height = fb_state.screen_height;
    unsigned int inset = fb_state.font_w;
    unsigned int header = 56U;
    unsigned int footer = 34U;
    unsigned int available;
    unsigned int top;
    unsigned int row_height;

    if (width == 0 || height == 0 || inset == 0 || footer == 0 ||
        width > SHRT_MAX || height > SHRT_MAX ||
        fb_state.max_cols < 22 || fb_state.max_rows < 14 ||
        (uint64_t)fb_state.max_cols * inset > width ||
        (uint64_t)fb_state.max_rows * footer > height ||
        (uint64_t)inset * 3U >= width ||
        (uint64_t)fb_state.font_h * (3U + 2U * EREADEROS_ACTION_COUNT) > height ||
        height <= header + footer + EREADEROS_ACTION_COUNT)
        return -ERANGE;
    available = height - header - footer;
    memset(&layout, 0, sizeof(layout));
    layout.action_count = EREADEROS_ACTION_COUNT;
    layout.width = (int)width;
    layout.height = (int)height;
    heading_rect = (struct ereaderos_rect){ (int)inset, 0,
                                          (int)(width - inset), (int)header };
    status_rect = (struct ereaderos_rect){ (int)inset, (int)(height - footer),
                                         (int)(width - inset), (int)height };
    row_height = fb_state.font_h * 3U;
    if (row_height > available / 7U) row_height = available / 7U;
    if (row_height == 0) return -ERANGE;
    top = header;
    for (unsigned int index = 0; index < EREADEROS_ACTION_COUNT - 1; ++index) {
        layout.actions[index] = (struct ereaderos_rect){
            (int)inset, (int)top, (int)(width - inset), (int)(top + row_height)
        };
        top += row_height;
    }
    layout.actions[EREADEROS_ACTION_COUNT - 1] = (struct ereaderos_rect){
        (int)inset, (int)(height - footer - row_height), (int)(width - inset),
        (int)(height - footer)
    };
    *geometry = layout;
    return 0;
}

int ereaderos_display_open(struct ereaderos_geometry *geometry)
{
    int fd;
    int flags;
    int result;
    if (geometry == NULL)
        return -EINVAL;
    if (display_active || framebuffer_fd >= 0)
        return -EBUSY;
    display_error = 0;
    {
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

    {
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
    result = fbink_init_ereaderos_native_pw4(framebuffer_fd, &base_config);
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
        "/opt/koreader/fonts/noto/NotoSans-Regular.ttf", FNT_REGULAR);
    if (result < 0) {
        int close_result = close_active();
        return close_result < 0 ? close_result : result;
    }

    result = fbink_add_ot_font(
        "/opt/koreader/fonts/noto/NotoSans-Bold.ttf", FNT_BOLD);
    if (result < 0) {
        int close_result = close_active();
        return close_result < 0 ? close_result : result;
    }

    display_active = true;
    first_draw = true;
    previous_enabled = 0;
    previous_information = 0;
    previous_status[0] = '\0';
    previous_title[0] = '\0';
    memset(previous_labels, 0, sizeof(previous_labels));
    return 0;
}

/* Home geometry is independent of the unchanged six-row menus. */
int ereaderos_display_open_home(struct ereaderos_geometry *geometry)
{
    int result = ereaderos_display_open(geometry);
    if (result < 0) return result;
    const struct ereaderos_rect rows[EREADEROS_HOME_ACTION_COUNT] = {
        {40,500,1032,580}, {288,1260,624,1348}, {40,1132,516,1244},
        {556,1132,1032,1244}, {656,1260,1032,1348}, {688,1360,1032,1432},
        {40,668,344,1076}, {384,668,688,1076}, {728,668,1032,1076}
    };
    memcpy(layout.actions, rows, sizeof(rows));
    layout.action_count = EREADEROS_HOME_ACTION_COUNT;
    heading_rect = (struct ereaderos_rect){40,16,1032,64};
    status_rect = (struct ereaderos_rect){40,1360,656,1432};
    *geometry = layout;
    home_layout = true;
    return 0;
}

int ereaderos_display_open_files(struct ereaderos_geometry *geometry)
{
    int result = ereaderos_display_open(geometry);
    if (result < 0) return result;
    const struct ereaderos_rect rows[EREADEROS_FILES_ACTION_COUNT] = {
        {40,96,1032,236}, {40,236,1032,376}, {40,376,1032,516},
        {40,516,1032,656}, {40,656,1032,796}, {40,796,1032,936},
        {40,936,1032,1076}, {40,1076,1032,1216},
        {40,1256,344,1376}, {384,1256,688,1376}, {728,1256,1032,1376}
    };
    memcpy(layout.actions, rows, sizeof(rows));
    layout.action_count = EREADEROS_FILES_ACTION_COUNT;
    heading_rect = (struct ereaderos_rect){40,16,1032,80};
    status_rect = (struct ereaderos_rect){40,1392,1032,1432};
    *geometry = layout;
    home_layout = false;
    return 0;
}

struct home_book_view {
    char title[256], author[256];
    int progress;
    bool has_cover;
    uint8_t cover[EREADEROS_COVER_BYTES];
};
static struct home_book_view previous_books[4];
static size_t previous_book_count;

/* Copy bounded printable UTF-8 without cutting a multibyte character. Invalid
 * bytes and row controls become spaces. Upstream metadata is already checked. */
static void home_text_copy(char output[256], const char *input)
{
    size_t read = 0, written = 0;
    if (input == NULL) input = "";
    while (read < 255 && input[read] && written < 255) {
        unsigned char c = (unsigned char)input[read];
        size_t n = c < 128 ? 1 : c >= 194 && c <= 223 ? 2 :
                   c >= 224 && c <= 239 ? 3 : c >= 240 && c <= 244 ? 4 : 0;
        bool valid = n != 0 && read + n <= 255 && written + n <= 255;
        for (size_t j = 1; valid && j < n; ++j)
            valid = ((unsigned char)input[read+j] & 192U) == 128U;
        if (valid && n >= 3) {
            unsigned char second = (unsigned char)input[read+1];
            valid = !(c == 224 && second < 160) && !(c == 237 && second >= 160) &&
                    !(c == 240 && second < 144) && !(c == 244 && second >= 144);
        }
        if (!valid || c < 32 || c == 127) { output[written++] = ' '; ++read; }
        else { memcpy(output+written,input+read,n); written += n; read += n; }
    }
    output[written] = '\0';
}

static int home_text(const char *text, struct ereaderos_rect rect,
                     FONT_STYLE_T style, unsigned int size, bool inverted)
{
    char bounded[256];
    home_text_copy(bounded,text);
    if (!bounded[0]) return 0;
    FBInkConfig config = base_config;
    FBInkOTConfig ot = {0};
    FBInkOTFit fit = {0};
    ot.margins.top = (short int)rect.top;
    ot.margins.bottom = (short int)(layout.height-rect.bottom);
    ot.margins.left = (short int)rect.left;
    ot.margins.right = (short int)(layout.width-rect.right);
    ot.size_px = (unsigned short int)size;
    ot.style = style;
    ot.padding = NO_PADDING;
    ot.no_truncation = true;
    config.is_centered = false;
    config.is_halfway = true;
    config.is_inverted = inverted;
    config.is_bgless = true;
    /* Keep fitting text on the one-measurement path. When it overflows,
     * search complete UTF-8 prefixes with an ellipsis using the same font. */
    ot.compute_only = true;
    int result = fbink_print_ot(framebuffer_fd,bounded,&ot,&config,&fit);
    if (result < 0 && result != -ENOSPC) return result;
    if (result < 0 || fit.computed_lines > 1 || fit.truncated) {
        size_t boundaries[256];
        size_t count = 0;
        size_t length = strlen(bounded);
        for (size_t i = 1; i < length && i + 3 < sizeof(bounded); ++i)
            if (((unsigned char)bounded[i] & 192U) != 128U)
                boundaries[++count] = i;
        size_t low = 1, high = count, best = 0;
        char candidate[256];
        while (low <= high) {
            size_t middle = low + (high-low)/2;
            size_t bytes = boundaries[middle];
            memcpy(candidate,bounded,bytes);
            memcpy(candidate+bytes,"...",4);
            result = fbink_print_ot(framebuffer_fd,candidate,&ot,&config,&fit);
            if (result < 0 && result != -ENOSPC) return result;
            if (result >= 0 && fit.computed_lines <= 1 && !fit.truncated) {
                best = middle;
                low = middle+1;
            } else high = middle-1;
        }
        if (!best) return -ENOSPC;
        memcpy(bounded+boundaries[best],"...",4);
    }
    ot.compute_only = false;
    result = fbink_print_ot(framebuffer_fd,bounded,&ot,&config,&fit);
    if (result < 0) return result;
    return fit.rendered_lines == 1 && !fit.truncated ? 0 : -ENOSPC;
}

static int home_stroke(int x,int y,int width,int height,uint8_t gray)
{
    struct ereaderos_rect rect = {x,y,x+width,y+height};
    return paint_rect(&rect,gray);
}
static int home_cover(const struct home_book_view *book,int x,int y,int w,int h)
{
    if (book->has_cover) {
        FBInkConfig config = base_config;
        config.scaled_width = (short int)w;
        config.scaled_height = (short int)h;
        config.ignore_alpha = true;
        config.is_centered = false;
        return fbink_print_raw_data(framebuffer_fd,book->cover,EREADEROS_COVER_WIDTH,
            EREADEROS_COVER_HEIGHT,EREADEROS_COVER_BYTES,(short int)x,(short int)y,&config);
    }
    int result = home_stroke(x,y,w,2,112);
    if (result >= 0) result = home_stroke(x,y+h-2,w,2,112);
    if (result >= 0) result = home_stroke(x,y,2,h,112);
    if (result >= 0) result = home_stroke(x+w-2,y,2,h,112);
    if (result >= 0) result = home_stroke(x+12,y+12,2,h-24,112);
    return result;
}

static int home_draw_continue(const struct home_book_view *book,bool available)
{
    struct ereaderos_rect section = {40,80,1032,594};
    bool has_book = book->title[0] != '\0';
    int result = paint_rect(&section,255);
    if (result >= 0) result = home_text(has_book ? "Continue reading" : "Start reading",
        (struct ereaderos_rect){40,80,1032,142},FNT_BOLD,44,false);
    if (has_book) {
        if (result >= 0) result = home_cover(book,40,156,240,320);
        if (result >= 0) result = home_text(book->title,
            (struct ereaderos_rect){336,170,1032,250},FNT_BOLD,44,false);
        if (result >= 0) result = home_text(book->author,
            (struct ereaderos_rect){336,252,1032,306},FNT_REGULAR,32,false);
    } else if (result >= 0) {
        result = home_text("Choose a book from your library.",
            (struct ereaderos_rect){40,164,1032,224},FNT_REGULAR,32,false);
    }
    if (result >= 0 && has_book && book->progress >= 0) {
        char progress[32];
        snprintf(progress,sizeof(progress),"%d%%",book->progress/100);
        result = home_stroke(336,344,544,12,208);
        int fill = book->progress * 544 / 10000;
        if (result >= 0 && fill) result = home_stroke(336,344,fill,12,0);
        if (result >= 0) result = home_text(progress,(struct ereaderos_rect){912,322,1032,378},FNT_REGULAR,32,false);
    }
    struct ereaderos_rect cta = {40,500,1032,580};
    struct ereaderos_rect cta_text = {72,500,1000,580};
    if (result >= 0) result = paint_rect(&cta,available?0:224);
    if (result >= 0) result = home_text(!available ? (has_book ? "Read (unavailable)" : "Open library (unavailable)") :
        (has_book ? "Read" : "Open library"), cta_text,FNT_BOLD,36,available);
    return result;
}
static int home_draw_recent(const struct home_book_view *books,size_t count,unsigned int enabled)
{
    struct ereaderos_rect section = {40,600,1032,1092};
    int result = paint_rect(&section,255);
    if (result >= 0) result = home_stroke(40,600,992,2,144);
    if (result >= 0) result = home_text("Recent books",(struct ereaderos_rect){40,606,1032,662},FNT_BOLD,38,false);
    if (count < 2 && result >= 0) result = home_text(count == 1 ? "No other recent books yet." : "Books you open appear here.",
        (struct ereaderos_rect){40,744,1032,814},FNT_REGULAR,30,false);
    for (size_t i = 1; result >= 0 && i < count; ++i) {
        int x = 40+(int)(i-1)*344;
        result = home_cover(&books[i],x+24,676,240,320);
        if (result >= 0) result = home_text(books[i].title,(struct ereaderos_rect){x,998,x+304,1040},FNT_BOLD,28,false);
        if (result >= 0) result = home_text((enabled & (1U << (i+5))) ? books[i].author : "Unavailable",
            (struct ereaderos_rect){x,1042,x+304,1076},FNT_REGULAR,24,false);
    }
    return result;
}
static int home_outline(int x,int y,int w,int h)
{
    int result=home_stroke(x,y,w,3,0);
    if(result>=0)result=home_stroke(x,y+h-3,w,3,0);
    if(result>=0)result=home_stroke(x,y,3,h,0);
    if(result>=0)result=home_stroke(x+w-3,y,3,h,0);
    return result;
}
static int home_tool_icon(bool terminal,int x,int y)
{
    int result=home_outline(x,y+12,64,48);
    if(terminal) {
        for(int i=0;result>=0 && i<6;++i) {
            result=home_stroke(x+12+i*3,y+24+i*3,4,4,0);
            if(result>=0)result=home_stroke(x+12+i*3,y+48-i*3,4,4,0);
        }
        if(result>=0)result=home_stroke(x+36,y+48,16,3,0);
    } else if(result>=0) result=home_outline(x,y,28,15);
    return result;
}
static int home_draw_tools(unsigned int enabled)
{
    struct ereaderos_rect section = {40,1096,1032,1352};
    int result = paint_rect(&section,255);
    if (result >= 0) result = home_stroke(40,1096,992,2,144);
    const unsigned int indexes[] = {EREADEROS_TERMINAL,EREADEROS_FILES,EREADEROS_BOOKS,EREADEROS_SETTINGS};
    const char *labels[] = {"Terminal","Files","Library","Settings"};
    const char *details[] = {"Linux shell","Browse files","",""};
    for (unsigned int i=0; result>=0 && i<4; ++i) {
        struct ereaderos_rect r = layout.actions[indexes[i]];
        int left=r.left+16;
        if(i<2) { result=home_tool_icon(i==0,left,r.top+10);left+=92; }
        if(result>=0)result = home_text(labels[i],(struct ereaderos_rect){left,r.top,r.right-16,r.top+58},FNT_BOLD,34,false);
        if (result>=0) result = home_text(enabled & (1U << indexes[i]) ? details[i] : "Unavailable",
            (struct ereaderos_rect){left,r.top+58,r.right-16,r.bottom},FNT_REGULAR,26,false);
    }
    if (result>=0) result = home_text("Home",(struct ereaderos_rect){56,1260,240,1320},FNT_BOLD,34,false);
    if (result>=0) result = home_stroke(56,1336,168,4,0);
    return result;
}

int ereaderos_display_draw_home_books(const struct ereaderos_book_state *state,
    const char *fallback_title,const char *status,unsigned int enabled)
{
    if (!display_active || framebuffer_fd < 0) return -ENODEV;
    if (!home_layout) return -EINVAL;
    struct home_book_view books[4] = {0};
    size_t count = state ? state->count : 0;
    int result = 0;
    if (count > 4) { result = -EINVAL; goto failed; }
    for (size_t i=0;i<4;++i) books[i].progress = -1;
    for (size_t i=0;i<count;++i) {
        home_text_copy(books[i].title,state->books[i].title);
        if (!books[i].title[0]) {
            size_t length=strnlen(state->books[i].path,EREADEROS_BOOK_PATH_BYTES);
            if(length<EREADEROS_BOOK_PATH_BYTES) {
                const char *basename=state->books[i].path;
                for(size_t j=0;j<length;++j)if(state->books[i].path[j]=='/')basename=state->books[i].path+j+1;
                home_text_copy(books[i].title,basename);
            }
        }
        home_text_copy(books[i].author,state->books[i].author);
        books[i].progress = state->books[i].progress;
        if (books[i].progress < -1 || books[i].progress > 10000) { result=-EINVAL; goto failed; }
        books[i].has_cover = state->books[i].has_cover;
        if (books[i].has_cover) memcpy(books[i].cover,state->books[i].cover,EREADEROS_COVER_BYTES);
    }
    if (!books[0].title[0]) home_text_copy(books[0].title,fallback_title);
    char safe_status[256]; home_text_copy(safe_status,status ? status : "Ready");
    enabled &= (1U << EREADEROS_HOME_ACTION_COUNT)-1;
    bool current_changed = first_draw || memcmp(&books[0],&previous_books[0],sizeof(books[0])) || ((enabled^previous_enabled)&1);
    bool recent_changed = first_draw || count!=previous_book_count || memcmp(&books[1],&previous_books[1],3*sizeof(books[0])) || ((enabled^previous_enabled)&448);
    bool tools_changed = first_draw || ((enabled^previous_enabled)&30);
    bool footer_changed = first_draw || strcmp(safe_status,previous_status) || ((enabled^previous_enabled)&32);
    if (!current_changed && !recent_changed && !tools_changed && !footer_changed) return 0;
    uint32_t top=UINT32_MAX,bottom=0;
    if (first_draw) {
        result = fbink_fill_rect_gray(framebuffer_fd,&base_config,NULL,false,255);
        if (result>=0) result=home_text("ereaderOS",heading_rect,FNT_REGULAR,30,false);
        top=0;bottom=1448;
    }
    if (result>=0 && current_changed) { result=home_draw_continue(&books[0],(enabled&1)!=0); if(top>80)top=80;if(bottom<594)bottom=594; }
    if (result>=0 && recent_changed) { result=home_draw_recent(books,count,enabled);if(top>600)top=600;if(bottom<1092)bottom=1092; }
    if (result>=0 && tools_changed) { result=home_draw_tools(enabled);if(top>1096)top=1096;if(bottom<1352)bottom=1352; }
    if (result>=0 && footer_changed) {
        struct ereaderos_rect footer={40,1356,1032,1448};
        result=paint_rect(&footer,255);
        if(result>=0)result=home_text(safe_status,status_rect,FNT_REGULAR,24,false);
        if(result>=0)result=home_text("Development",(struct ereaderos_rect){704,1356,1032,1388},FNT_REGULAR,20,false);
        if(result>=0)result=home_text(enabled&32 ? "Sleep" : "Unavailable",(struct ereaderos_rect){704,1388,1032,1432},FNT_REGULAR,28,false);
        if(top>1356)top=1356;bottom=1448;
    }
    if(result<0)goto failed;
    FBInkConfig config=base_config;config.is_flashing=first_draw;
    result=fbink_refresh(framebuffer_fd,top,0,1072,bottom-top,&config);
    if(result<0) { goto failed; }
    result=fbink_wait_for_complete(framebuffer_fd,LAST_MARKER);
    
    if(result<0)goto failed;
    memcpy(previous_books,books,sizeof(books));previous_book_count=count;
    memcpy(previous_status,safe_status,strlen(safe_status)+1);
    previous_enabled=enabled;first_draw=false;
    return 0;
failed:
    { int close_result=close_active();display_error=close_result<0?close_result:result;return display_error; }
}

static int display_draw_menu(const char *title, const char *const *labels,
                             unsigned int count, const char *status,
                             unsigned int enabled, unsigned int information)
{
    char safe_title[256], safe_status[256];
    char safe_labels[EREADEROS_MAX_ACTION_COUNT][512];
    unsigned int valid_mask = (1U << count) - 1U;
    unsigned int index;
    bool title_changed;
    bool status_changed;
    bool label_changed[EREADEROS_MAX_ACTION_COUNT];
    uint32_t dirty_top = UINT32_MAX;
    uint32_t dirty_bottom = 0;
    FBInkConfig refresh_config = base_config;
    int result;

    if (!display_active || framebuffer_fd < 0 || labels == NULL)
        return labels == NULL ? -EINVAL : -ENODEV;
    if (layout.action_count != count) return -EINVAL;
    enabled &= valid_mask;
    information &= valid_mask;
    if (enabled & information) return -EINVAL;
    home_text_copy(safe_title, title && title[0] ? title : "ereaderOS");
    home_text_copy(safe_status, status && status[0] ? status : "Ready");

    title_changed = first_draw || strcmp(previous_title, safe_title) != 0;
    status_changed = first_draw || strcmp(previous_status, safe_status) != 0;
    for (index = 0; index < count; ++index) {
        result = format_action_label(labels[index],
                                     (enabled & (1U << index)) != 0 ||
                                     (information & (1U << index)) != 0,
                                     safe_labels[index]);
        if (result < 0)
            goto failed;
        label_changed[index] = first_draw ||
            strcmp(previous_labels[index], safe_labels[index]) != 0 ||
            ((previous_enabled ^ enabled) & (1U << index)) != 0 ||
            ((previous_information ^ information) & (1U << index)) != 0;
    }

    if (!title_changed && !status_changed) {
        bool any_label_changed = false;
        for (index = 0; index < count; ++index)
            any_label_changed = any_label_changed || label_changed[index];
        if (!any_label_changed)
            return 0;
    }

    if (first_draw) {
        result = fbink_fill_rect_gray(framebuffer_fd, &base_config, NULL, false, UINT8_MAX);
        if (result < 0)
            goto failed;
    }
    if (title_changed) {
        result = paint_rect(&heading_rect, UINT8_MAX);
        if (result >= 0) result = home_text(safe_title, heading_rect,FNT_BOLD,44,false);
        if (result < 0)
            goto failed;
        dirty_top = (uint32_t)heading_rect.top;
        dirty_bottom = (uint32_t)heading_rect.bottom;
    }

    for (index = 0; index < count; ++index) {
        if (label_changed[index]) {
            const struct ereaderos_rect *rect = &layout.actions[index];
            result = paint_rect(rect, UINT8_MAX);
            if (result >= 0 && safe_labels[index][0])
                result = home_text(safe_labels[index], *rect,FNT_REGULAR,
                                   count == EREADEROS_FILES_ACTION_COUNT && index >= EREADEROS_FILES_PAGE_SIZE ? 32 : 36,false);
            if (result >= 0 && safe_labels[index][0] &&
                !(information & (1U << index))) {
                struct ereaderos_rect edge = *rect;
                edge.top = edge.bottom - 1;
                result = paint_rect(&edge, 0);
            }
            if (result < 0)
                goto failed;
            if ((uint32_t)rect->top < dirty_top)
                dirty_top = (uint32_t)rect->top;
            if ((uint32_t)rect->bottom > dirty_bottom)
                dirty_bottom = (uint32_t)rect->bottom;
        }
    }

    if (status_changed) {
        result = paint_rect(&status_rect, UINT8_MAX);
        if (result >= 0) result = home_text(safe_status,status_rect,FNT_REGULAR,26,false);
        if (result < 0) {
            goto failed;
        }
        if ((uint32_t)status_rect.top < dirty_top)
            dirty_top = (uint32_t)status_rect.top;
        if ((uint32_t)status_rect.bottom > dirty_bottom)
            dirty_bottom = (uint32_t)status_rect.bottom;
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
    result = fbink_refresh(framebuffer_fd, dirty_top, 0,
                           fb_state.screen_width, dirty_bottom - dirty_top,
                           &refresh_config);
    if (result < 0) {
        goto failed;
    }
    result = fbink_wait_for_complete(framebuffer_fd, LAST_MARKER);
    if (result < 0) {
        goto failed;
    }

    memcpy(previous_title, safe_title, strlen(safe_title) + 1);
    for (index = 0; index < count; ++index)
        memcpy(previous_labels[index], safe_labels[index],
               strlen(safe_labels[index]) + 1);
    memcpy(previous_status, safe_status, strlen(safe_status) + 1);
    previous_enabled = enabled;
    previous_information = information;
    first_draw = false;
    return 0;

failed:
    {
        int close_result = close_active();
        display_error = close_result < 0 ? close_result : result;
        return display_error;
    }
}

int ereaderos_display_draw_menu(const char *title,
                               const char *const labels[EREADEROS_ACTION_COUNT],
                               const char *status, unsigned int enabled)
{
    return display_draw_menu(title, labels, EREADEROS_ACTION_COUNT, status, enabled, 0);
}

int ereaderos_display_draw_settings_page(
    const char *title, const char *const labels[EREADEROS_ACTION_COUNT],
    const char *status, unsigned int enabled, unsigned int information)
{
    return display_draw_menu(title, labels, EREADEROS_ACTION_COUNT, status,
                             enabled, information);
}

int ereaderos_display_draw_files(const char *const labels[EREADEROS_FILES_ACTION_COUNT],
                                 const char *status, unsigned int enabled)
{
    return display_draw_menu("Files", labels, EREADEROS_FILES_ACTION_COUNT,
                             status, enabled, 0);
}

int ereaderos_display_draw_home(const char *book_title, const char *status,
                                unsigned int enabled)
{
    return ereaderos_display_draw_home_books(NULL,book_title,status,enabled);
}

int ereaderos_display_draw(const char *status, unsigned int enabled)
{
    return home_layout ? ereaderos_display_draw_home(NULL,status,enabled) :
        layout.action_count == EREADEROS_ACTION_COUNT ?
        ereaderos_display_draw_menu("ereaderOS",action_labels,status,enabled) : -EINVAL;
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

/* The panel keeps the last frame while the Kindle sleeps, so a calm band at
 * the bottom says it is asleep. The visible screen is saved first and put back
 * on wake, whichever app drew it. Used only by ereaderosd. */
static unsigned char *sleep_saved;
static size_t sleep_saved_bytes;
static const struct ereaderos_rect sleep_band = {0, 1320, 1072, 1448};

static int sleep_band_refresh(void)
{
    FBInkConfig config = base_config;
    int result = fbink_refresh(framebuffer_fd, (uint32_t)sleep_band.top, 0,
        (uint32_t)(sleep_band.right - sleep_band.left),
        (uint32_t)(sleep_band.bottom - sleep_band.top), &config);
    return result < 0 ? result : fbink_wait_for_complete(framebuffer_fd, LAST_MARKER);
}

int ereaderos_display_sleep_banner(bool show)
{
    struct ereaderos_geometry geometry;
    if (!show && !sleep_saved) return 0;
    int result = ereaderos_display_open(&geometry);
    if (result < 0) return result;
    size_t size = 0;
    unsigned char *pixels = fbink_get_fb_pointer(framebuffer_fd, &size);
    size_t visible = (size_t)fb_state.scanline_stride * fb_state.screen_height;
    if (!pixels || size < visible) { result = -EIO; goto done; }
    if (show) {
        free(sleep_saved);
        sleep_saved = malloc(visible);
        if (!sleep_saved) { result = -ENOMEM; goto done; }
        memcpy(sleep_saved, pixels, visible);
        sleep_saved_bytes = visible;
        result = paint_rect(&sleep_band, 255);
        if (result >= 0)
            result = paint_rect(&(struct ereaderos_rect){40, sleep_band.top, 1032, sleep_band.top + 2}, 0);
        if (result >= 0)
            result = home_text("Sleeping. Press the power button to wake.",
                (struct ereaderos_rect){40, sleep_band.top + 36, 1032, sleep_band.bottom - 20},
                FNT_REGULAR, 30, false);
    } else {
        if (sleep_saved_bytes == visible) memcpy(pixels, sleep_saved, visible);
        free(sleep_saved);
        sleep_saved = NULL;
        sleep_saved_bytes = 0;
    }
    if (result >= 0) result = sleep_band_refresh();
done:
    {
        int closed = ereaderos_display_close();
        return result < 0 ? result : closed;
    }
}
