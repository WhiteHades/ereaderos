/*
 * Copyright (C) 2014-2016 Freescale Semiconductor, Inc.
 *
 * Copyright 2017 NXP
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307 USA
 *
 */
/*
 * Based on STMP378X LCDIF
 * Copyright 2008 Embedded Alley Solutions, Inc All Rights Reserved.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kstrtox.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/fb.h>
#include <linux/init.h>
#include <linux/list.h>
#include <linux/refcount.h>
#include <linux/mutex.h>
#include <linux/rwsem.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/err.h>
#include <linux/clk.h>
#include <linux/stmp_device.h>
#include <linux/uaccess.h>
#include <linux/cpufreq.h>
#include <linux/pm_qos.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/firmware.h>
#include <linux/kthread.h>
#include <linux/dmaengine.h>
#include <linux/pxp_dma.h>
#include <linux/pm_runtime.h>
#include <linux/mxcfb.h>
#include <linux/mxcfb_epdc.h>
#include <linux/gpio/consumer.h>
#include <linux/mfd/syscon.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/mfd/max17135.h>
#include <linux/fsl_devices.h>
#include <linux/bitops.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_data/dma-imx.h>
#include <asm/cacheflush.h>
#include <linux/preempt.h>
#include <linux/hrtimer.h>
#include <linux/timekeeping.h>
#include <linux/unaligned.h>
#include <asm/io.h>
#include <linux/of_address.h>

#include "epdc_v2_regs.h"
#include "epdc-refresh-light.h"

#if defined(CONFIG_KERNEL_MODE_NEON)
#include <asm/neon.h>
extern void do_pixel_line(void *pixel_start, uint32_t *strength,  uint32_t *transition, uint32_t width);
#endif
#define EPDC_STANDARD_MODE

#define USE_PS_AS_OUTPUT

#define EINK_NIGHTMODE

#define show_resample
/* #define FIX_CURRENT_DITHER  see pxp_dma_v3.c */
#define FIX_CURRENT_RESAMPLE
/*
 * Enable this define to have a default panel
 * loaded during driver initialization
 */
/*#define DEFAULT_PANEL_HW_INIT*/
#define SG_NUM				14 /* 2+4+4+4  */
#define NUM_SCREENS_MIN	2

#define EPDC_V1_NUM_LUTS	16
#define EPDC_V1_MAX_NUM_UPDATES 20
#define EPDC_V2_NUM_LUTS	64
#define EPDC_V2_MAX_NUM_UPDATES 64
#define EPDC_MAX_NUM_BUFFERS	2
#define INVALID_LUT		(-1)
#define DRY_RUN_NO_LUT		100

/* Maximum update buffer image width due to v2.0 and v2.1 errata ERR005313. */
#define EPDC_V2_MAX_UPDATE_WIDTH	2047
#define EPDC_V2_ROTATION_ALIGNMENT	8

#define DEFAULT_TEMP_INDEX	6
#define DEFAULT_TEMP		20 /* room temp in deg Celsius */
#define EPDC_CPU_BOOST_MS	2000

#define INIT_UPDATE_MARKER	0x12345678
#define PAN_UPDATE_MARKER	0x12345679

#define POWER_STATE_OFF	0
#define POWER_STATE_ON	1

#define MERGE_OK	0
#define MERGE_FAIL	1
#define MERGE_BLOCK	2

#ifdef CONFIG_LAB126
static int mxc_epdc_debugging;
static int display_temp_c;
static int use_cmap = 0;

int fp9929_get_temperature(int line);

#define HWID_EVT12_VAL	7
#endif

static u64 used_luts = 0x1;	/* do not use LUT0 */
static unsigned long default_bpp = 8; //fred 16;
static DECLARE_WAIT_QUEUE_HEAD(wq);

struct update_marker_data {
	struct list_head full_list;
	struct list_head upd_list;
	u32 update_marker;
	struct completion update_completion;
	int lut_num;
	bool collision_test;
	refcount_t refs;
	int completion_status;
#ifdef CONFIG_LAB126
	u64 start_time;
	struct completion submit_completion;
	bool submitted;
	int submission_status;
	bool night_mode_fl;
#endif
};

/* width and height limit to replace with REAGL waveform*/
#define REAGL_WIDTH_FACTOR      3
#define REAGL_HEIGHT_FACTOR     4

u32 update_flag_fast_mode = 0;

#if defined(CONFIG_LAB126)
struct completed_marker_store {
	__u32 marker[MAX_NUM_PENDING_UPDATES];
	struct mutex store_mutex;
	unsigned char num_marker;
	unsigned char head;
	unsigned char tail;
};
#endif

struct update_desc_list {
	struct list_head list;
	struct mxcfb_update_data upd_data;/* Update parameters */
	u32 epdc_offs;		/* Added to buffer ptr to resolve alignment */
	u32 epdc_stride;	/* Depends on rotation & whether we skip PxP */
	struct list_head upd_marker_list; /* List of markers for this update */
	u32 update_order;	/* Numeric ordering value for update */
};

/* This structure represents a list node containing both
 * a memory region allocated as an output buffer for the PxP
 * update processing task, and the update description (mode, region, etc.) */
struct update_data_list {
	struct list_head list;
	dma_addr_t phys_addr;	/* Pointer to phys address of processed Y buf */
	void *virt_addr;
	struct update_desc_list *update_desc;
	int lut_num;		/* Assigned before update is processed into working buffer */
	u64 collision_mask;	/* Set when update creates collision */
				/* Mask of the LUTs the update collides with */
};
#if defined(FIX_CURRENT_RESAMPLE)
struct sw_mitigation {
	__u32 pixel_thres; /* percentage of pixel changed each line in % */
	__u32 count_thres; /* line exceed above threshold in %*/
	__u32 scaled_width;   /* resample width */
	__u32 scaled_height; /* resample height */
	__u32 scan_lines;     /* lines to be scanned */
	__u32 str_thres; /* average scanned line pixel value changed threshold in % */
	__u32 scaled_factor; /* used to calculate scaled width and height in %o*/
};
#endif

struct mxc_epdc_fb_data {
	struct fb_info info;
	struct fb_var_screeninfo epdc_fb_var; /* Internal copy of screeninfo
						so we can sync changes to it */
	u32 pseudo_palette[16];
	char fw_str[64];
	struct list_head list;
	struct imx_epdc_fb_mode *cur_mode;
	struct imx_epdc_fb_platform_data *pdata;
	int blank;
	u32 max_pix_size;
	ssize_t map_size;
	dma_addr_t phys_start;
	void *virt_start;
	u32 fb_offset;
	int default_bpp;
	int native_width;
	int native_height;
	int num_screens;
	int epdc_irq;
	struct device *dev;
	struct power_supply *battery;
	int power_state;
	int wait_for_powerdown;
	struct completion powerdown_compl;
	struct clk *epdc_clk_axi;
	struct clk *epdc_clk_pix;
	struct regulator *display_regulator;
	struct regulator *vcom_regulator;
	struct regulator *v3p3_regulator;
	bool fw_default_load;
	int rev;

#if defined(CONFIG_LAB126)
	/* night mode stuff */
	int night_mode;
	int pmic_setting_needed;

	struct gpio_desc *xon_gpio;
	struct gpio_desc *hv_gpio;
	struct gpio_desc *vcom_gpio;
	struct mxcfb_nightmode_ctrl nightmode_ctrl;

	struct epdc_refresh_light refresh_light;
	struct delayed_work epdc_xon_done_work;    /* xon_len */
	struct hrtimer vcom_timer;
#endif
	/* FB elements related to EPDC updates */
	int num_luts;
	int max_num_updates;
	bool in_init;
	bool hw_ready;
	bool hw_initializing;
	int hw_init_error;
	struct completion mode0_done;
	unsigned long init_irqs;
	bool stopping;
	bool closing;
	struct rw_semaphore callers;
	struct rw_semaphore submissions;
	bool epdc_irq_requested;
	bool probe_defio_ready;
	bool probe_i2c_registered;
	bool waiting_for_idle;
	u32 auto_mode;
	u32 upd_scheme;
	struct list_head upd_pending_list;
	struct list_head upd_buf_queue;
	struct list_head upd_buf_free_list;
	struct list_head upd_buf_collision_list;
	struct update_data_list *cur_update;
	struct mutex queue_mutex;
	struct mutex blank_mutex;
	struct mutex cpu_boost_mutex;
	struct cpufreq_policy *cpu_boost_policy;
	struct freq_qos_request cpu_boost_request;
	struct delayed_work cpu_boost_work;
	unsigned long cpu_boost_deadline;
	int trt_entries;
	int temp_index;
	u8 *temp_range_bounds;
	struct mxcfb_waveform_modes wv_modes;
	bool wv_modes_update;
	bool waveform_is_advanced;
	/* Elements related to gen2 waveform data */
	u8 *waveform_vcd_buffer;
	u8 *waveform_acd_buffer;
	size_t waveform_acd_size;
	size_t waveform_vcd_size;
	u32 waveform_magic_number;
	u8 waveform_sft;
	u8 waveform_asv;
	u32 waveform_mc;
	u32 waveform_trc;
#if defined(CONFIG_LAB126)
	u8 vee_ext;  /* setting val from waveform */
	u8 vddh_ext; /* setting val from waveform */
	u8 vpdd_len; /* setting val from waveform */
	u8 mode_sel; /* day mode 0x00, night mode 0x10 */
	int xon_len;  /* in ms */
	int xon_delay; /* setting val from waveform */
#endif
	u32 *waveform_buffer_virt;
	u32 waveform_buffer_phys;
	u32 waveform_buffer_size;
	u32 *working_buffer_virt;
	u32 working_buffer_phys;
	u32 working_buffer_size;
	bool is_working_buffer_allocated;
	u32 *tmp_working_buffer_virt;
	u32 tmp_working_buffer_phys;
	dma_addr_t *phys_addr_updbuf;
	void **virt_addr_updbuf;
	u32 upd_buffer_num;
	u32 max_num_buffers;
	dma_addr_t phys_addr_copybuf;	/* Phys address of copied update data */
	void *virt_addr_copybuf;	/* Used for PxP SW workaround */
	dma_addr_t phys_addr_y4;
	void *virt_addr_y4;
	dma_addr_t phys_addr_y4c;
	void *virt_addr_y4c;
	dma_addr_t phys_addr_black;
	void *virt_addr_black;
	u32 order_cnt;
	struct list_head full_marker_list;
	u32 *lut_update_order;		/* Array size = number of luts */
	u64 epdc_colliding_luts;
	u64 luts_complete_wb;
	u64 luts_complete;
	struct completion updates_done;
	struct delayed_work epdc_done_work;
	struct workqueue_struct *epdc_submit_workqueue;
	struct work_struct epdc_submit_work;
	struct workqueue_struct *epdc_intr_workqueue;
	struct work_struct epdc_intr_work;
	bool waiting_for_wb;
	bool waiting_for_lut;
	bool waiting_for_lut15;
	struct completion update_res_free;
	struct completion lut15_free;
	struct completion eof_event;
	int eof_sync_period;
	struct mutex power_mutex;
	bool powering_down;
	bool updates_active;
	int pwrdown_delay;
	unsigned long tce_prevent;
	bool restrict_width; /* work around rev >=2.0 width and
				stride restriction  */

	/* FB elements related to PxP DMA */
	struct completion pxp_tx_cmpl;
	int pxp_tx_result;
	struct pxp_channel *pxp_chan;
	struct pxp_config_data pxp_conf;
	dma_cookie_t cookie;
	struct scatterlist sg[SG_NUM];
	struct mutex pxp_mutex; /* protects access to PxP */
#if defined(CONFIG_LAB126)
        struct waveform_data_header *wv_header;
        unsigned long wv_header_size;
        unsigned int vcom_uV;
        int vcom_steps;//fitipower reg2
	int board_hwid;
	int panel_vcom_uv;
        int powerup_delay;
	int temp_override;
	/* for completed update record keeping */
	struct completed_marker_store marker_store;
#endif

#if defined(FIX_CURRENT_RESAMPLE)
	struct sw_mitigation sw_algo;
#endif

	/* external mode or internal mode */
	int epdc_wb_mode;
	struct pxp_collision_info col_info;
	u32 hist_status;

	struct regmap *gpr;
	u8 req_gpr;
	u8 req_bit;
};

struct waveform_data_header {
#if defined(CONFIG_LAB126)
        unsigned int checksum:32;
        unsigned int file_length:32;
        unsigned int serial_number:32;
        unsigned int run_type:8;
        unsigned int fpl_platform:8;
        unsigned int fpl_lot:16;
        unsigned int mode_version:8;
        unsigned int wf_version:8;
        unsigned int wf_subversion:8;
        unsigned int wf_type:8;
        unsigned int panel_size:8;
        unsigned int amepd_part_number:8;
        unsigned int wf_revision:8;
        unsigned int frame_rate:8;
        unsigned int reserved1_0:8;
        unsigned int vcom_shifted:8;
        unsigned int reserved1_1:16;
#else
	unsigned int wi0;
	unsigned int wi1;
	unsigned int wi2;
	unsigned int wi3;
	unsigned int wi4;
	unsigned int wi5;
	unsigned int wi6;
#endif
	unsigned int xwia:24;
	unsigned int cs1:8;
	unsigned int wmta:24;
	unsigned int fvsn:8;
	unsigned int luts:8;
	unsigned int mc:8;
	unsigned int trc:8;
#if defined (CONFIG_LAB126)
	unsigned int advanced_wfm_flags:8;
#else
	unsigned int reserved0_0:8;
#endif
	unsigned int eb:8;
	unsigned int sb:8;
	unsigned int reserved0_1:8;
	unsigned int reserved0_2:8;
	unsigned int reserved0_3:8;
	unsigned int reserved0_4:8;
	unsigned int reserved0_5:8;
	unsigned int cs2:8;
};

struct mxcfb_waveform_data_file {
	struct waveform_data_header wdh;
	u32 *data;	/* Temperature Range Table + Waveform Data */
};

#define WAVEFORM_HDR_LUT_ADVANCED_ALGO_MASK 0xc

static struct fb_videomode moonshinemode = {
	.name = "ED060KC4", //default_wfm
	.refresh = 85,
	.xres = 1448, //1072,
	.yres = 1072, //1448,
	.pixclock = 80000000,
	.left_margin = 24,
	.right_margin = 80,
	.upper_margin = 4,
	.lower_margin = 12,
	.hsync_len = 36,
	.vsync_len = 1,
	.sync = 0,
	.vmode = FB_VMODE_NONINTERLACED,
	.flag = 0,
};

static struct fb_videomode ed060xh2c1mode = {
	.name = "ED060XH2C1",
	.refresh = 85,
	.xres = 1448, //1072,
	.yres = 1072, //1448,
	.pixclock = 83333333,
	.left_margin = 20,
	.right_margin = 56,
	.upper_margin = 4,
	.lower_margin = 7,
	.hsync_len = 32,
	.vsync_len = 1,
	.sync = 0,
	.vmode = FB_VMODE_NONINTERLACED,
	.flag = 1,
};

static struct fb_videomode e60_v110_mode = {
	.name = "E60_V110",
	.refresh = 50,
	.xres = 800,
	.yres = 600,
	.pixclock = 18604700,
	.left_margin = 8,
	.right_margin = 178,
	.upper_margin = 4,
	.lower_margin = 10,
	.hsync_len = 20,
	.vsync_len = 4,
	.sync = 0,
	.vmode = FB_VMODE_NONINTERLACED,
	.flag = 0,
};

static struct fb_videomode e60_v220_mode = {
	.name = "E60_V220",
	.refresh = 85,
	.xres = 800,
	.yres = 600,
	.pixclock = 30000000,
	.left_margin = 8,
	.right_margin = 164,
	.upper_margin = 4,
	.lower_margin = 8,
	.hsync_len = 4,
	.vsync_len = 1,
	.sync = 0,
	.vmode = FB_VMODE_NONINTERLACED,
	.flag = 0,
};

static struct fb_videomode e060scm_mode = {
	.name = "E060SCM",
	.refresh = 85,
	.xres = 800,
	.yres = 600,
	.pixclock = 26666667,
	.left_margin = 8,
	.right_margin = 100,
	.upper_margin = 4,
	.lower_margin = 8,
	.hsync_len = 4,
	.vsync_len = 1,
	.sync = 0,
	.vmode = FB_VMODE_NONINTERLACED,
	.flag = 0,
};

static struct fb_videomode e97_v110_mode = {
	.name = "E97_V110",
	.refresh = 50,
	.xres = 1200,
	.yres = 825,
	.pixclock = 32000000,
	.left_margin = 12,
	.right_margin = 128,
	.upper_margin = 4,
	.lower_margin = 10,
	.hsync_len = 20,
	.vsync_len = 4,
	.sync = 0,
	.vmode = FB_VMODE_NONINTERLACED,
	.flag = 0,
};

static struct imx_epdc_fb_mode panel_modes[] = {
	{
		&moonshinemode,	/* struct fb_videomode *mode */
		4, 	/* vscan_holdoff */
		10, 	/* sdoed_width */
		20, 	/* sdoed_delay */
		10, 	/* sdoez_width */
		20, 	/* sdoez_delay */
		576, 	/* GDCLK_HP */
		637, 	/* GDSP_OFF */
		0, 	/* GDOE_OFF */
		203, 	/* gdclk_offs */
		1, 	/* num_ce */
		0,		/* sddo_width */
	},
	{
		&ed060xh2c1mode,	/* struct fb_videomode *mode */
		4, 		/* vscan_holdoff */
		10, 	/* sdoed_width */
		20, 	/* sdoed_delay */
		10, 	/* sdoez_width */
		20, 	/* sdoez_delay */
		524, 	/* GDCLK_HP */
		327, 	/* GDSP_OFF */
		0, 		/* GDOE_OFF */
		19, 	/* gdclk_offs */
		1, 		/* num_ce */
		0,		/* sddo_width */
	},
	{
		&e60_v110_mode,
		4,      /* vscan_holdoff */
		10,     /* sdoed_width */
		20,     /* sdoed_delay */
		10,     /* sdoez_width */
		20,     /* sdoez_delay */
		428,    /* gdclk_hp_offs */
		20,     /* gdsp_offs */
		0,      /* gdoe_offs */
		1,      /* gdclk_offs */
		1,      /* num_ce */
		0,		/* sddo_width */
	},
	{
		&e60_v220_mode,
		4,      /* vscan_holdoff */
		10,     /* sdoed_width */
		20,     /* sdoed_delay */
		10,     /* sdoez_width */
		20,     /* sdoez_delay */
		465,    /* gdclk_hp_offs */
		20,     /* gdsp_offs */
		0,      /* gdoe_offs */
		9,      /* gdclk_offs */
		1,      /* num_ce */
		0,		/* sddo_width */
	},
	{
		&e060scm_mode,
		4,      /* vscan_holdoff */
		10,     /* sdoed_width */
		20,     /* sdoed_delay */
		10,     /* sdoez_width */
		20,     /* sdoez_delay */
		419,    /* gdclk_hp_offs */
		263,     /* gdsp_offs */
		0,      /* gdoe_offs */
		5,      /* gdclk_offs */
		1,      /* num_ce */
		0,		/* sddo_width */
	},
	{
		&e97_v110_mode,
		8,      /* vscan_holdoff */
		10,     /* sdoed_width */
		20,     /* sdoed_delay */
		10,     /* sdoez_width */
		20,     /* sdoez_delay */
		632,    /* gdclk_hp_offs */
		20,     /* gdsp_offs */
		0,      /* gdoe_offs */
		1,      /* gdclk_offs */
		3,      /* num_ce */
		0,		/* sddo_width */
	}
};

static struct imx_epdc_fb_platform_data epdc_data = {
	.epdc_mode = panel_modes,
	.num_modes = ARRAY_SIZE(panel_modes),
};

void __iomem *epdc_v2_base;

/* halftone pattern feature */
/* A flag to indicate whether halftone pattern is needed or not */
static bool halftone_needed = false;
/* The size of the checker for the pattern */
/* Default is 4px for 300ppi and 2px for 167ppi */
#define HALFTONE_PATTERN_DEFAULT_SIZE 4
static int halftone_pattern_size = HALFTONE_PATTERN_DEFAULT_SIZE;
/* Control structure which contains areas that need to be excluded */
static struct mxcfb_halftone_data halftone_data;
/* halftone pattern feature */

static struct mxc_epdc_fb_data *g_fb_data;
static DEFINE_MUTEX(epdc_owner_mutex);

static int mxc_epdc_fb_set_temperature(int temperature, struct fb_info *info);
#ifdef CONFIG_LAB126
#include "mxc_epdc_fb_lab126.c"
static int mxc_epdc_paused = 0;


static int fp9929_write_vcom(u8);
static int mxc_epdc_hw_init(struct mxc_epdc_fb_data *fb_data);
#endif
/* forward declaration */
static int mxc_epdc_fb_get_temp_index(struct mxc_epdc_fb_data *fb_data,
						int temp);
static int mxc_epdc_fb_flush_updates(struct mxc_epdc_fb_data *fb_data);
static int mxc_epdc_fb_blank(int blank, struct fb_info *info);
static int mxc_epdc_fb_init_hw(struct fb_info *info);
static int pxp_legacy_process(struct mxc_epdc_fb_data *fb_data,
			      u32 src_width, u32 src_height,
			      struct mxcfb_rect *update_region);
static int pxp_process_dithering(struct mxc_epdc_fb_data *fb_data,
			      struct mxcfb_rect *update_region);
static int pxp_wfe_a_process(struct mxc_epdc_fb_data *fb_data,
			     struct mxcfb_rect *update_region,
			     struct update_data_list *upd_data_list);
static int pxp_wfe_b_process_update(struct mxc_epdc_fb_data *fb_data,
			      struct mxcfb_rect *update_region);
static int pxp_wfe_a_process_clear_workingbuffer(struct mxc_epdc_fb_data *fb_data,
			      u32 src_width, u32 src_height);
static int pxp_complete_update(struct mxc_epdc_fb_data *fb_data, u32 *hist_stat);
#if defined(FIX_CURRENT_RESAMPLE)
static int pxp_legacy_process_resample(struct mxcfb_update_data *upd_data, struct mxc_epdc_fb_data *fb_data,
			      u32 scaled_width, u32 scaled_height, u32 down_up);
#endif

static int draw_mode0(struct mxc_epdc_fb_data *fb_data);
static bool is_free_list_full(struct mxc_epdc_fb_data *fb_data);
static inline bool epdc_any_luts_active(int rev);

static void do_dithering_processing_Y1_v1_0(
		unsigned char *update_region_virt_ptr,
		dma_addr_t update_region_phys_ptr,
		struct mxcfb_rect *update_region,
		unsigned long update_region_stride,
		int *err_dist);
static void do_dithering_processing_Y4_v1_0(
		unsigned char *update_region_virt_ptr,
		dma_addr_t update_region_phys_ptr,
		struct mxcfb_rect *update_region,
		unsigned long update_region_stride,
		int *err_dist);
static inline void epdc_set_used_lut(u64 used_bit);
static inline void epdc_reset_used_lut(void);
static int pxp_clear_wb_work_func(struct mxc_epdc_fb_data *fb_data);
static int epdc_working_buffer_update(struct mxc_epdc_fb_data *fb_data,
				      struct update_data_list *upd_data_list,
				      struct mxcfb_rect *update_region);
static int fp9929_write_reg(u8 reg, u8 val);

extern void pxp_get_collision_info(struct pxp_collision_info *info);

/* include advance waveform buffer processing routines */
#include "mxc_epdc_v2_adwbf.c"

#ifdef DEBUG
static void dump_pxp_config(struct mxc_epdc_fb_data *fb_data,
			    struct pxp_config_data *pxp_conf)
{
	dev_info(fb_data->dev, "S0 fmt 0x%x",
		pxp_conf->s0_param.pixel_fmt);
	dev_info(fb_data->dev, "S0 width 0x%x",
		pxp_conf->s0_param.width);
	dev_info(fb_data->dev, "S0 height 0x%x",
		pxp_conf->s0_param.height);
	dev_info(fb_data->dev, "S0 ckey 0x%x",
		pxp_conf->s0_param.color_key);
	dev_info(fb_data->dev, "S0 ckey en 0x%x",
		pxp_conf->s0_param.color_key_enable);

	dev_info(fb_data->dev, "OL0 combine en 0x%x",
		pxp_conf->ol_param[0].combine_enable);
	dev_info(fb_data->dev, "OL0 fmt 0x%x",
		pxp_conf->ol_param[0].pixel_fmt);
	dev_info(fb_data->dev, "OL0 width 0x%x",
		pxp_conf->ol_param[0].width);
	dev_info(fb_data->dev, "OL0 height 0x%x",
		pxp_conf->ol_param[0].height);
	dev_info(fb_data->dev, "OL0 ckey 0x%x",
		pxp_conf->ol_param[0].color_key);
	dev_info(fb_data->dev, "OL0 ckey en 0x%x",
		pxp_conf->ol_param[0].color_key_enable);
	dev_info(fb_data->dev, "OL0 alpha 0x%x",
		pxp_conf->ol_param[0].global_alpha);
	dev_info(fb_data->dev, "OL0 alpha en 0x%x",
		pxp_conf->ol_param[0].global_alpha_enable);
	dev_info(fb_data->dev, "OL0 local alpha en 0x%x",
		pxp_conf->ol_param[0].local_alpha_enable);

	dev_info(fb_data->dev, "Out fmt 0x%x",
		pxp_conf->out_param.pixel_fmt);
	dev_info(fb_data->dev, "Out width 0x%x",
		pxp_conf->out_param.width);
	dev_info(fb_data->dev, "Out height 0x%x",
		pxp_conf->out_param.height);

	dev_info(fb_data->dev,
		"drect left 0x%x right 0x%x width 0x%x height 0x%x",
		pxp_conf->proc_data.drect.left, pxp_conf->proc_data.drect.top,
		pxp_conf->proc_data.drect.width,
		pxp_conf->proc_data.drect.height);
	dev_info(fb_data->dev,
		"srect left 0x%x right 0x%x width 0x%x height 0x%x",
		pxp_conf->proc_data.srect.left, pxp_conf->proc_data.srect.top,
		pxp_conf->proc_data.srect.width,
		pxp_conf->proc_data.srect.height);
	dev_info(fb_data->dev, "Scaling en 0x%x", pxp_conf->proc_data.scaling);
	dev_info(fb_data->dev, "HFlip en 0x%x", pxp_conf->proc_data.hflip);
	dev_info(fb_data->dev, "VFlip en 0x%x", pxp_conf->proc_data.vflip);
	dev_info(fb_data->dev, "Rotation 0x%x", pxp_conf->proc_data.rotate);
	dev_info(fb_data->dev, "BG Color 0x%x", pxp_conf->proc_data.bgcolor);
}

static void dump_epdc_reg(void)
{
	printk(KERN_DEBUG "\n\n");
	printk(KERN_DEBUG "EPDC_CTRL 0x%x\n", __raw_readl(EPDC_CTRL));
	printk(KERN_DEBUG "EPDC_WVADDR 0x%x\n", __raw_readl(EPDC_WVADDR));
	printk(KERN_DEBUG "EPDC_WB_ADDR 0x%x\n", __raw_readl(EPDC_WB_ADDR));
	printk(KERN_DEBUG "EPDC_RES 0x%x\n", __raw_readl(EPDC_RES));
	printk(KERN_DEBUG "EPDC_FORMAT 0x%x\n", __raw_readl(EPDC_FORMAT));
	printk(KERN_DEBUG "EPDC_FIFOCTRL 0x%x\n", __raw_readl(EPDC_FIFOCTRL));
	printk(KERN_DEBUG "EPDC_UPD_ADDR 0x%x\n", __raw_readl(EPDC_UPD_ADDR));
	printk(KERN_DEBUG "EPDC_UPD_STRIDE 0x%x\n", __raw_readl(EPDC_UPD_STRIDE));
	printk(KERN_DEBUG "EPDC_UPD_FIXED 0x%x\n", __raw_readl(EPDC_UPD_FIXED));
	printk(KERN_DEBUG "EPDC_UPD_CORD 0x%x\n", __raw_readl(EPDC_UPD_CORD));
	printk(KERN_DEBUG "EPDC_UPD_SIZE 0x%x\n", __raw_readl(EPDC_UPD_SIZE));
	printk(KERN_DEBUG "EPDC_UPD_CTRL 0x%x\n", __raw_readl(EPDC_UPD_CTRL));
	printk(KERN_DEBUG "EPDC_TEMP 0x%x\n", __raw_readl(EPDC_TEMP));
	printk(KERN_DEBUG "EPDC_AUTOWV_LUT 0x%x\n", __raw_readl(EPDC_AUTOWV_LUT));
	printk(KERN_DEBUG "EPDC_TCE_CTRL 0x%x\n", __raw_readl(EPDC_TCE_CTRL));
	printk(KERN_DEBUG "EPDC_TCE_SDCFG 0x%x\n", __raw_readl(EPDC_TCE_SDCFG));
	printk(KERN_DEBUG "EPDC_TCE_GDCFG 0x%x\n", __raw_readl(EPDC_TCE_GDCFG));
	printk(KERN_DEBUG "EPDC_TCE_HSCAN1 0x%x\n", __raw_readl(EPDC_TCE_HSCAN1));
	printk(KERN_DEBUG "EPDC_TCE_HSCAN2 0x%x\n", __raw_readl(EPDC_TCE_HSCAN2));
	printk(KERN_DEBUG "EPDC_TCE_VSCAN 0x%x\n", __raw_readl(EPDC_TCE_VSCAN));
	printk(KERN_DEBUG "EPDC_TCE_OE 0x%x\n", __raw_readl(EPDC_TCE_OE));
	printk(KERN_DEBUG "EPDC_TCE_POLARITY 0x%x\n", __raw_readl(EPDC_TCE_POLARITY));
	printk(KERN_DEBUG "EPDC_TCE_TIMING1 0x%x\n", __raw_readl(EPDC_TCE_TIMING1));
	printk(KERN_DEBUG "EPDC_TCE_TIMING2 0x%x\n", __raw_readl(EPDC_TCE_TIMING2));
	printk(KERN_DEBUG "EPDC_TCE_TIMING3 0x%x\n", __raw_readl(EPDC_TCE_TIMING3));
	printk(KERN_DEBUG "EPDC_PIGEON_CTRL0 0x%x\n", __raw_readl(EPDC_PIGEON_CTRL0));
	printk(KERN_DEBUG "EPDC_PIGEON_CTRL1 0x%x\n", __raw_readl(EPDC_PIGEON_CTRL1));
	printk(KERN_DEBUG "EPDC_IRQ_MASK1 0x%x\n", __raw_readl(EPDC_IRQ_MASK1));
	printk(KERN_DEBUG "EPDC_IRQ_MASK2 0x%x\n", __raw_readl(EPDC_IRQ_MASK2));
	printk(KERN_DEBUG "EPDC_IRQ1 0x%x\n", __raw_readl(EPDC_IRQ1));
	printk(KERN_DEBUG "EPDC_IRQ2 0x%x\n", __raw_readl(EPDC_IRQ2));
	printk(KERN_DEBUG "EPDC_IRQ_MASK 0x%x\n", __raw_readl(EPDC_IRQ_MASK));
	printk(KERN_DEBUG "EPDC_IRQ 0x%x\n", __raw_readl(EPDC_IRQ));
	printk(KERN_DEBUG "EPDC_STATUS_LUTS 0x%x\n", __raw_readl(EPDC_STATUS_LUTS));
	printk(KERN_DEBUG "EPDC_STATUS_LUTS2 0x%x\n", __raw_readl(EPDC_STATUS_LUTS2));
	printk(KERN_DEBUG "EPDC_STATUS_NEXTLUT 0x%x\n", __raw_readl(EPDC_STATUS_NEXTLUT));
	printk(KERN_DEBUG "EPDC_STATUS_COL1 0x%x\n", __raw_readl(EPDC_STATUS_COL));
	printk(KERN_DEBUG "EPDC_STATUS_COL2 0x%x\n", __raw_readl(EPDC_STATUS_COL2));
	printk(KERN_DEBUG "EPDC_STATUS 0x%x\n", __raw_readl(EPDC_STATUS));
	printk(KERN_DEBUG "EPDC_UPD_COL_CORD 0x%x\n", __raw_readl(EPDC_UPD_COL_CORD));
	printk(KERN_DEBUG "EPDC_UPD_COL_SIZE 0x%x\n", __raw_readl(EPDC_UPD_COL_SIZE));
	printk(KERN_DEBUG "EPDC_DEBUG 0x%x\n", __raw_readl(EPDC_DEBUG));
	printk(KERN_DEBUG "EPDC_DEBUG_LUT 0x%x\n", __raw_readl(EPDC_DEBUG_LUT));
	printk(KERN_DEBUG "EPDC_HIST1_PARAM 0x%x\n", __raw_readl(EPDC_HIST1_PARAM));
	printk(KERN_DEBUG "EPDC_HIST2_PARAM 0x%x\n", __raw_readl(EPDC_HIST2_PARAM));
	printk(KERN_DEBUG "EPDC_HIST4_PARAM 0x%x\n", __raw_readl(EPDC_HIST4_PARAM));
	printk(KERN_DEBUG "EPDC_HIST8_PARAM0 0x%x\n", __raw_readl(EPDC_HIST8_PARAM0));
	printk(KERN_DEBUG "EPDC_HIST8_PARAM1 0x%x\n", __raw_readl(EPDC_HIST8_PARAM1));
	printk(KERN_DEBUG "EPDC_HIST16_PARAM0 0x%x\n", __raw_readl(EPDC_HIST16_PARAM0));
	printk(KERN_DEBUG "EPDC_HIST16_PARAM1 0x%x\n", __raw_readl(EPDC_HIST16_PARAM1));
	printk(KERN_DEBUG "EPDC_HIST16_PARAM2 0x%x\n", __raw_readl(EPDC_HIST16_PARAM2));
	printk(KERN_DEBUG "EPDC_HIST16_PARAM3 0x%x\n", __raw_readl(EPDC_HIST16_PARAM3));
	printk(KERN_DEBUG "EPDC_GPIO 0x%x\n", __raw_readl(EPDC_GPIO));
	printk(KERN_DEBUG "EPDC_VERSION 0x%x\n", __raw_readl(EPDC_VERSION));
	printk(KERN_DEBUG "\n\n");
}

static void dump_update_data(struct device *dev,
			     struct update_data_list *upd_data_list)
{
	dev_info(dev,
		"X = %d, Y = %d, Width = %d, Height = %d, WaveMode = %d, "
		"LUT = %d, Coll Mask = 0x%llx, order = %d\n",
		upd_data_list->update_desc->upd_data.update_region.left,
		upd_data_list->update_desc->upd_data.update_region.top,
		upd_data_list->update_desc->upd_data.update_region.width,
		upd_data_list->update_desc->upd_data.update_region.height,
		upd_data_list->update_desc->upd_data.waveform_mode,
		upd_data_list->lut_num,
		upd_data_list->collision_mask,
		upd_data_list->update_desc->update_order);
}

static void dump_collision_list(struct mxc_epdc_fb_data *fb_data)
{
	struct update_data_list *plist;

	dev_info(fb_data->dev, "Collision List:\n");
	if (list_empty(&fb_data->upd_buf_collision_list))
		dev_info(fb_data->dev, "Empty");
	list_for_each_entry(plist, &fb_data->upd_buf_collision_list, list) {
		dev_info(fb_data->dev, "Virt Addr = 0x%x, Phys Addr = 0x%x ",
			(u32)plist->virt_addr, plist->phys_addr);
		dump_update_data(fb_data->dev, plist);
	}
}

static void dump_free_list(struct mxc_epdc_fb_data *fb_data)
{
	struct update_data_list *plist;

	dev_info(fb_data->dev, "Free List:\n");
	if (list_empty(&fb_data->upd_buf_free_list))
		dev_info(fb_data->dev, "Empty");
	list_for_each_entry(plist, &fb_data->upd_buf_free_list, list)
		dev_info(fb_data->dev, "Virt Addr = 0x%x, Phys Addr = 0x%x ",
			(u32)plist->virt_addr, plist->phys_addr);
}

static void dump_queue(struct mxc_epdc_fb_data *fb_data)
{
	struct update_data_list *plist;

	dev_info(fb_data->dev, "Queue:\n");
	if (list_empty(&fb_data->upd_buf_queue))
		dev_info(fb_data->dev, "Empty");
	list_for_each_entry(plist, &fb_data->upd_buf_queue, list) {
		dev_info(fb_data->dev, "Virt Addr = 0x%x, Phys Addr = 0x%x ",
			(u32)plist->virt_addr, plist->phys_addr);
		dump_update_data(fb_data->dev, plist);
	}
}

static void dump_desc_data(struct device *dev,
			     struct update_desc_list *upd_desc_list)
{
	dev_info(dev,
		"X = %d, Y = %d, Width = %d, Height = %d, WaveMode = %d, "
		"order = %d\n",
		upd_desc_list->upd_data.update_region.left,
		upd_desc_list->upd_data.update_region.top,
		upd_desc_list->upd_data.update_region.width,
		upd_desc_list->upd_data.update_region.height,
		upd_desc_list->upd_data.waveform_mode,
		upd_desc_list->update_order);
}

static void dump_pending_list(struct mxc_epdc_fb_data *fb_data)
{
	struct update_desc_list *plist;

	dev_info(fb_data->dev, "Queue:\n");
	if (list_empty(&fb_data->upd_pending_list))
		dev_info(fb_data->dev, "Empty");
	list_for_each_entry(plist, &fb_data->upd_pending_list, list)
		dump_desc_data(fb_data->dev, plist);
}

static void dump_all_updates(struct mxc_epdc_fb_data *fb_data)
{
	dump_free_list(fb_data);
	dump_queue(fb_data);
	dump_collision_list(fb_data);
	dev_info(fb_data->dev, "Current update being processed:\n");
	if (fb_data->cur_update == NULL)
		dev_info(fb_data->dev, "No current update\n");
	else
		dump_update_data(fb_data->dev, fb_data->cur_update);
}

static void dump_fw_header(struct device *dev,
			   struct mxcfb_waveform_data_file *fw)
{
	dev_dbg(dev, "Firmware Header:\n");
	dev_dbg(dev, "wi0         0x%08x\n", fw->wdh.wi0);
	dev_dbg(dev, "wi1         0x%08x\n", fw->wdh.wi1);
	dev_dbg(dev, "wi2         0x%08x\n", fw->wdh.wi2);
	dev_dbg(dev, "wi3         0x%08x\n", fw->wdh.wi3);
	dev_dbg(dev, "wi4         0x%08x\n", fw->wdh.wi4);
	dev_dbg(dev, "wi5         0x%08x\n", fw->wdh.wi5);
	dev_dbg(dev, "wi6         0x%08x\n", fw->wdh.wi6);
	dev_dbg(dev, "xwia:24     0x%06x\n", fw->wdh.xwia);
	dev_dbg(dev, "cs1:8       0x%02x\n", fw->wdh.cs1);
	dev_dbg(dev, "wmta:24     0x%06x\n", fw->wdh.wmta);
	dev_dbg(dev, "fvsn:8      0x%02x\n", fw->wdh.fvsn);
	dev_dbg(dev, "luts:8      0x%02x\n", fw->wdh.luts);
	dev_dbg(dev, "mc:8        0x%02x\n", fw->wdh.mc);
	dev_dbg(dev, "trc:8       0x%02x\n", fw->wdh.trc);
#if defined(CONFIG_LAB126)
	dev_dbg(dev, "adv_wfm_flag  0x%02x\n", fw->wdh.advanced_wfm_flags);
#else
	dev_dbg(dev, "reserved0_0 0x%02x\n", fw->wdh.reserved0_0);
#endif
	dev_dbg(dev, "eb:8        0x%02x\n", fw->wdh.eb);
	dev_dbg(dev, "sb:8        0x%02x\n", fw->wdh.sb);
	dev_dbg(dev, "reserved0_1 0x%02x\n", fw->wdh.reserved0_1);
	dev_dbg(dev, "reserved0_2 0x%02x\n", fw->wdh.reserved0_2);
	dev_dbg(dev, "reserved0_3 0x%02x\n", fw->wdh.reserved0_3);
	dev_dbg(dev, "reserved0_4 0x%02x\n", fw->wdh.reserved0_4);
	dev_dbg(dev, "reserved0_5 0x%02x\n", fw->wdh.reserved0_5);
	dev_dbg(dev, "cs2:8       0x%02x\n", fw->wdh.cs2);
}

#else
static inline void dump_pxp_config(struct mxc_epdc_fb_data *fb_data,
				   struct pxp_config_data *pxp_conf) {}
static inline void dump_epdc_reg(void) {}
static inline void dump_update_data(struct device *dev,
			     struct update_data_list *upd_data_list) {}
static inline void dump_collision_list(struct mxc_epdc_fb_data *fb_data) {}
static inline void dump_free_list(struct mxc_epdc_fb_data *fb_data) {}
static inline void dump_queue(struct mxc_epdc_fb_data *fb_data) {}
static inline void dump_all_updates(struct mxc_epdc_fb_data *fb_data) {}
static void dump_fw_header(struct device *dev,
			   struct mxcfb_waveform_data_file *fw) {}

#endif

#ifdef CONFIG_LAB126
static u64 timeofday_msec(void)
{
	struct timespec64 tv;

	ktime_get_real_ts64(&tv);
	return (u64)tv.tv_sec * 1000 + tv.tv_nsec / NSEC_PER_MSEC;
}


/* queue_mutex owns marker tokens and the night-mode configuration. */
static int epdc_marker_light_begin(struct mxc_epdc_fb_data *fb_data,
				   struct update_marker_data *marker,
				   const struct mxcfb_update_data *update)
{
	int ret;

	if (fb_data->nightmode_ctrl.disable ||
	    update->waveform_mode != WAVEFORM_MODE_GCK16 ||
	    update->update_mode != UPDATE_MODE_FULL ||
	    (update->flags & EPDC_FLAG_TEST_COLLISION))
		return 0;
	ret = epdc_refresh_light_begin(&fb_data->refresh_light,
		fb_data->nightmode_ctrl.start, fb_data->nightmode_ctrl.stride);
	if (ret == 1)
		marker->night_mode_fl = true;
	return ret < 0 ? ret : 0;
}

static void epdc_marker_light_finish(struct mxc_epdc_fb_data *fb_data,
				    struct update_marker_data *marker, bool ramp)
{
	int ret;

	if (!marker->night_mode_fl)
		return;
	marker->night_mode_fl = false;
	ret = epdc_refresh_light_finish(&fb_data->refresh_light, ramp);
	if (ret)
		dev_warn_ratelimited(fb_data->dev,
			"refresh light completion failed: %d\n", ret);
}

/* One driver reference owns both links; each waiter owns another. */
static void epdc_marker_put(struct update_marker_data *marker)
{
	if (refcount_dec_and_test(&marker->refs))
		kfree(marker);
}

/* Caller holds queue_mutex until the waiter reference is acquired. */
static struct update_marker_data *
epdc_marker_get(struct mxc_epdc_fb_data *fb_data, u32 id)
{
	struct update_marker_data *marker;

	list_for_each_entry(marker, &fb_data->full_marker_list, full_list) {
		if (marker->update_marker == id) {
			refcount_inc(&marker->refs);
			return marker;
		}
	}
	return NULL;
}

static void epdc_marker_submit(struct update_marker_data *marker)
{
	marker->submitted = true;
	marker->submission_status = 0;
	complete_all(&marker->submit_completion);
}

/* Terminal event under queue_mutex; drop the driver reference once. */
static void epdc_marker_complete(struct mxc_epdc_fb_data *fb_data,
				 struct update_marker_data *marker,
				 int status, bool ramp)
{
	list_del_init(&marker->upd_list);
	list_del_init(&marker->full_list);
	epdc_marker_light_finish(fb_data, marker, ramp);
	marker->completion_status = status;
	if (!marker->submitted) {
		marker->submitted = true;
		marker->submission_status = status;
		complete_all(&marker->submit_completion);
	}
	complete_all(&marker->update_completion);
	epdc_marker_put(marker);
}

/* The descriptor is no longer submitted; caller holds queue_mutex. */
static void epdc_abort_descriptor(struct mxc_epdc_fb_data *fb_data,
				  struct update_desc_list *desc, int status)
{
	struct update_marker_data *marker, *next;

	list_for_each_entry_safe(marker, next, &desc->upd_marker_list, upd_list)
		epdc_marker_complete(fb_data, marker, status, false);
	list_del_init(&desc->list);
	kfree(desc);
}

static void epdc_discard_update(struct mxc_epdc_fb_data *fb_data,
				struct update_data_list *update, int status)
{
	epdc_abort_descriptor(fb_data, update->update_desc, status);
	update->update_desc = NULL;
	list_add_tail(&update->list, &fb_data->upd_buf_free_list);
	if (READ_ONCE(fb_data->stopping))
		return;
	/* A failed queued update must not strand the next queued request. */
	if (fb_data->upd_scheme != UPDATE_SCHEME_SNAPSHOT &&
	    (!list_empty(&fb_data->upd_pending_list) ||
	     !list_empty(&fb_data->upd_buf_collision_list)))
		queue_work(fb_data->epdc_submit_workqueue,
			   &fb_data->epdc_submit_work);
	if (!list_empty(&fb_data->upd_pending_list) ||
	    !is_free_list_full(fb_data) || fb_data->cur_update)
		return;
	mutex_lock(&fb_data->power_mutex);
	/* Read controller status only while the controller has its clocks. */
	if (fb_data->power_state == POWER_STATE_OFF ||
	    !epdc_any_luts_active(fb_data->rev)) {
		fb_data->updates_active = false;
		if (fb_data->waiting_for_idle)
			complete(&fb_data->updates_done);
		if (fb_data->power_state == POWER_STATE_ON &&
		    fb_data->pwrdown_delay != FB_POWERDOWN_DISABLE) {
			unsigned int delay = fb_data->pwrdown_delay;

			if (!delay)
				delay = FB_POWERDOWN_DELAY_MIN_MS;
			fb_data->powering_down = true;
			schedule_delayed_work(&fb_data->epdc_done_work,
					      msecs_to_jiffies(delay));
		}
	}
	mutex_unlock(&fb_data->power_mutex);
}

static int mxc_epdc_set_nightmode(struct mxc_epdc_fb_data *fb_data,
				 const struct mxcfb_nightmode_ctrl *config)
{
	int max = fb_data->refresh_light.bd->props.max_brightness;
	int ret = 0;

	if ((config->disable != 0 && config->disable != 1) ||
	    config->start < 0 || config->start > max ||
	    config->stride < 0 || config->stride > max)
		return -EINVAL;
	mutex_lock(&fb_data->queue_mutex);
	if (READ_ONCE(fb_data->stopping)) {
		ret = -ENXIO;
		goto out;
	}
	fb_data->nightmode_ctrl = *config;
	if (config->disable)
		ret = epdc_refresh_light_restore(&fb_data->refresh_light);
out:
	mutex_unlock(&fb_data->queue_mutex);
	return ret;
}

#endif

/********************************************************
 * Start Low-Level EPDC Functions
 ********************************************************/

static inline void epdc_lut_complete_intr(int rev, u32 lut_num, bool enable)
{
	if (rev < 20) {
		if (enable)
			__raw_writel(1 << lut_num, EPDC_IRQ_MASK_SET);
		else
			__raw_writel(1 << lut_num, EPDC_IRQ_MASK_CLEAR);
	} else {
		if (enable) {
			if (lut_num < 32)
				__raw_writel(1 << lut_num, EPDC_IRQ_MASK1_SET);
			else
				__raw_writel(1 << (lut_num - 32),
					EPDC_IRQ_MASK2_SET);
		} else {
			if (lut_num < 32)
				__raw_writel(1 << lut_num,
					EPDC_IRQ_MASK1_CLEAR);
			else
				__raw_writel(1 << (lut_num - 32),
					EPDC_IRQ_MASK2_CLEAR);
		}
	}
}

static inline void epdc_working_buf_intr(bool enable)
{
	if (enable)
		__raw_writel(EPDC_IRQ_WB_CMPLT_IRQ, EPDC_IRQ_MASK_SET);
	else
		__raw_writel(EPDC_IRQ_WB_CMPLT_IRQ, EPDC_IRQ_MASK_CLEAR);
}

static inline void epdc_clear_working_buf_irq(void)
{
	__raw_writel(EPDC_IRQ_WB_CMPLT_IRQ | EPDC_IRQ_LUT_COL_IRQ,
		     EPDC_IRQ_CLEAR);
}

static inline void epdc_eof_intr(bool enable)
{
	if (enable)
		__raw_writel(EPDC_IRQ_FRAME_END_IRQ, EPDC_IRQ_MASK_SET);
	else
		__raw_writel(EPDC_IRQ_FRAME_END_IRQ, EPDC_IRQ_MASK_CLEAR);
}

static inline void epdc_clear_eof_irq(void)
{
	__raw_writel(EPDC_IRQ_FRAME_END_IRQ, EPDC_IRQ_CLEAR);
}

static inline bool epdc_signal_eof(void)
{
	return (__raw_readl(EPDC_IRQ_MASK) & __raw_readl(EPDC_IRQ)
		& EPDC_IRQ_FRAME_END_IRQ) ? true : false;
}

static inline void epdc_set_temp(u32 temp)
{
	/* used to store external panel temperature value */
	unsigned int ext_temp, ext_temp_index = temp;

#if !defined(CONFIG_LAB126)
	int ret = 0;
	if (temp == DEFAULT_TEMP_INDEX) {
		ret = max17135_reg_read(REG_MAX17135_EXT_TEMP, &ext_temp);
		if (ret == 0) {
			ext_temp = ext_temp >> 8;
			dev_dbg(g_fb_data->dev, "the current external temperature is %d\n",
				ext_temp);
			ext_temp_index = mxc_epdc_fb_get_temp_index(g_fb_data, ext_temp);
		}
	}
#else
        if (g_fb_data->temp_override == TEMP_USE_AMBIENT) {
                ext_temp = fp9929_get_temperature(__LINE__);
	}
	else
                ext_temp = g_fb_data->temp_override;
	ext_temp_index = mxc_epdc_fb_get_temp_index(g_fb_data,ext_temp);

        g_fb_data->temp_index = ext_temp_index;

        if (mxc_epdc_debugging)
		printk(KERN_INFO "DBG: g_fb_data:%p, ext_temp:%d, ext_temp_index:%d\n", g_fb_data, ext_temp, ext_temp_index);
#endif
	dev_dbg(g_fb_data->dev,"%s: temp=%d  index=%d\n",__func__,ext_temp, ext_temp_index);
	__raw_writel(ext_temp_index, EPDC_TEMP);
}

static inline void epdc_set_screen_res(u32 width, u32 height)
{
	u32 val = (height << EPDC_RES_VERTICAL_OFFSET) | width;
	__raw_writel(val, EPDC_RES);
}

static inline void epdc_set_update_addr(u32 addr)
{
#ifdef	EPDC_STANDARD_MODE
	__raw_writel(0, EPDC_UPD_ADDR);
#else
	__raw_writel(addr, EPDC_UPD_ADDR);
#endif
}

static inline void epdc_set_update_coord(u32 x, u32 y)
{
	u32 val = (y << EPDC_UPD_CORD_YCORD_OFFSET) | x;
	__raw_writel(val, EPDC_UPD_CORD);
}

static inline void epdc_set_update_dimensions(u32 width, u32 height)
{
	u32 val = (height << EPDC_UPD_SIZE_HEIGHT_OFFSET) | width;
	__raw_writel(val, EPDC_UPD_SIZE);
}

static void epdc_set_update_waveform(struct mxcfb_waveform_modes *wv_modes)
{
	u32 val;

#ifdef EPDC_STANDARD_MODE
	return;
#endif

	/* Configure the auto-waveform look-up table based on waveform modes */

	/* Entry 1 = DU, 2 = GC4, 3 = GC8, etc. */
	val = (wv_modes->mode_du << EPDC_AUTOWV_LUT_DATA_OFFSET) |
		(0 << EPDC_AUTOWV_LUT_ADDR_OFFSET);
	__raw_writel(val, EPDC_AUTOWV_LUT);
	val = (wv_modes->mode_du << EPDC_AUTOWV_LUT_DATA_OFFSET) |
		(1 << EPDC_AUTOWV_LUT_ADDR_OFFSET);
	__raw_writel(val, EPDC_AUTOWV_LUT);
	val = (wv_modes->mode_gc4 << EPDC_AUTOWV_LUT_DATA_OFFSET) |
		(2 << EPDC_AUTOWV_LUT_ADDR_OFFSET);
	__raw_writel(val, EPDC_AUTOWV_LUT);
	val = (wv_modes->mode_gc8 << EPDC_AUTOWV_LUT_DATA_OFFSET) |
		(3 << EPDC_AUTOWV_LUT_ADDR_OFFSET);
	__raw_writel(val, EPDC_AUTOWV_LUT);
	val = (wv_modes->mode_gc16 << EPDC_AUTOWV_LUT_DATA_OFFSET) |
		(4 << EPDC_AUTOWV_LUT_ADDR_OFFSET);
	__raw_writel(val, EPDC_AUTOWV_LUT);
	val = (wv_modes->mode_gc32 << EPDC_AUTOWV_LUT_DATA_OFFSET) |
		(5 << EPDC_AUTOWV_LUT_ADDR_OFFSET);
	__raw_writel(val, EPDC_AUTOWV_LUT);
}

static void epdc_set_update_stride(u32 stride)
{
#ifdef EPDC_STANDARD_MODE
	__raw_writel(0, EPDC_UPD_STRIDE);
#else
	__raw_writel(stride, EPDC_UPD_STRIDE);
#endif
}

static void epdc_submit_update(u32 lut_num, u32 waveform_mode, u32 update_mode,
			       bool use_dry_run, bool use_test_mode, u32 np_val)
{
	u32 reg_val = 0;

	if (use_test_mode) {
		reg_val |=
		    ((np_val << EPDC_UPD_FIXED_FIXNP_OFFSET) &
		     EPDC_UPD_FIXED_FIXNP_MASK) | EPDC_UPD_FIXED_FIXNP_EN;
		reg_val |=
		    ((np_val << EPDC_UPD_FIXED_FIXCP_OFFSET) &
		     EPDC_UPD_FIXED_FIXCP_MASK) | EPDC_UPD_FIXED_FIXCP_EN;

		__raw_writel(reg_val, EPDC_UPD_FIXED);

		reg_val = EPDC_UPD_CTRL_USE_FIXED;
	} else {
		__raw_writel(reg_val, EPDC_UPD_FIXED);
	}

	if (waveform_mode == WAVEFORM_MODE_AUTO)
		reg_val |= EPDC_UPD_CTRL_AUTOWV;
	else
		reg_val |= ((waveform_mode <<
				EPDC_UPD_CTRL_WAVEFORM_MODE_OFFSET) &
				EPDC_UPD_CTRL_WAVEFORM_MODE_MASK);

	reg_val |= (use_dry_run ? EPDC_UPD_CTRL_DRY_RUN : 0) |
	    ((lut_num << EPDC_UPD_CTRL_LUT_SEL_OFFSET) &
	     EPDC_UPD_CTRL_LUT_SEL_MASK) |
	    update_mode;

#ifdef EPDC_STANDARD_MODE
	reg_val |= 0x80000000;

	epdc_set_used_lut(lut_num);
#endif
	dump_epdc_reg();
	__raw_writel(reg_val, EPDC_UPD_CTRL);
}

static inline bool epdc_is_lut_complete(int rev, u32 lut_num)
{
	u32 val;
	bool is_compl;
	if (rev < 20) {
		val = __raw_readl(EPDC_IRQ);
		is_compl = val & (1 << lut_num) ? true : false;
	} else if (lut_num < 32) {
		val = __raw_readl(EPDC_IRQ1);
		is_compl = val & (1 << lut_num) ? true : false;
	} else {
		val = __raw_readl(EPDC_IRQ2);
		is_compl = val & (1 << (lut_num - 32)) ? true : false;
	}

	return is_compl;
}

static inline void epdc_clear_lut_complete_irq(int rev, u32 lut_num)
{
	if (rev < 20)
		__raw_writel(1 << lut_num, EPDC_IRQ_CLEAR);
	else if (lut_num < 32)
		__raw_writel(1 << lut_num, EPDC_IRQ1_CLEAR);
	else
		__raw_writel(1 << (lut_num - 32), EPDC_IRQ2_CLEAR);
}

static inline bool epdc_is_lut_active(u32 lut_num)
{
	u32 val;
	bool is_active;

	if (lut_num < 32) {
		val = __raw_readl(EPDC_STATUS_LUTS);
		is_active = val & (1 << lut_num) ? true : false;
	} else {
		val = __raw_readl(EPDC_STATUS_LUTS2);
		is_active = val & (1 << (lut_num - 32)) ? true : false;
	}

	return is_active;
}

static inline bool epdc_any_luts_active(int rev)
{
	bool any_active;

	if (rev < 20)
		any_active = __raw_readl(EPDC_STATUS_LUTS) ? true : false;
	else
		any_active = (__raw_readl(EPDC_STATUS_LUTS) |
			__raw_readl(EPDC_STATUS_LUTS2))	? true : false;

	return any_active;
}

static inline bool epdc_any_luts_real_available(void)
{
	if ((__raw_readl(EPDC_STATUS_LUTS) != 0xfffffffe) ||
		(__raw_readl(EPDC_STATUS_LUTS2) != ~0UL))
		return true;
	else
		return false;
}

static inline bool epdc_any_luts_available(void)
{
#ifdef EPDC_STANDARD_MODE
	if (((u32)used_luts != ~0UL) || ((u32)(used_luts >> 32) != ~0UL))
		return 1;
	else
		return 0;
#else
	bool luts_available =
	    (__raw_readl(EPDC_STATUS_NEXTLUT) &
	     EPDC_STATUS_NEXTLUT_NEXT_LUT_VALID) ? true : false;
	return luts_available;
#endif
}

static inline int epdc_get_next_lut(void)
{
	u32 val =
	    __raw_readl(EPDC_STATUS_NEXTLUT) &
	    EPDC_STATUS_NEXTLUT_NEXT_LUT_MASK;
	return val;
}

static inline void epdc_set_used_lut(u64 used_bit)
{
	used_luts |= (u64)1 << used_bit;
}

static inline void epdc_reset_used_lut(void)
{
	used_luts = 0x1;
}

static inline void epdc_force_used_luts_to_hw_val(void)
{
	used_luts = (u64)__raw_readl(EPDC_STATUS_LUTS) |
					(u64)__raw_readl(EPDC_STATUS_LUTS2) << 32;
}
#ifdef EPDC_STANDARD_MODE
/*
 * in previous flow, when all LUTs are used, the LUT cleanup operation
 * need to wait for all the LUT to finish, it will not happen util last LUT
 * is done. while in new flow, the cleanup operation does not need to wait
 * for all LUTs to finish, instead it can start when there's LUT's done.
 * The saved time is multiple LUT operation time.
 */
static int epdc_choose_next_lut(struct mxc_epdc_fb_data *fb_data, int *next_lut)
{
	int cnt = 0, ret;
	while (!epdc_any_luts_available()) {
		u64 luts_complete = fb_data->luts_complete;
		ret = pxp_clear_wb_work_func(fb_data);
		if (ret)
			return ret;
		used_luts &= ~luts_complete;
		fb_data->luts_complete &= ~luts_complete;
		/* Give chance let fb_data->luts_complete get update. */
		if(mutex_is_locked(&fb_data->queue_mutex))
		{
			mutex_unlock(&fb_data->queue_mutex);
			msleep(1);
			mutex_lock(&fb_data->queue_mutex);
			if (READ_ONCE(fb_data->stopping))
				return -ENXIO;
		}

		if(++cnt > 3)
		{
			printk(KERN_ERR "EPDC_STATUS_LUTS = 0x%x, EPDC_STATUS_LUTS2 = 0x%x\n",
				__raw_readl(EPDC_STATUS_LUTS),
				__raw_readl(EPDC_STATUS_LUTS2));
			printk(KERN_ERR "available luts lost, force used_luts to hardware val.\n");
			epdc_force_used_luts_to_hw_val();
		}
	}

	used_luts |= 0x1;

	if ((u32)used_luts != ~0UL)
		*next_lut = ffz((u32)used_luts);
	else if ((u32)(used_luts >> 32) != ~0UL)
		*next_lut = ffz((u32)(used_luts >> 32)) + 32;

	return 0;
}
#else
static int epdc_choose_next_lut(struct mxc_epdc_fb_data *fb_data, int *next_lut)
{
	u64 luts_status, unprocessed_luts, used_luts;
	/* Available LUTs are reduced to 16 in 5-bit waveform mode */
	bool format_p5n = ((__raw_readl(EPDC_FORMAT) &
	EPDC_FORMAT_BUF_PIXEL_FORMAT_MASK) ==
	EPDC_FORMAT_BUF_PIXEL_FORMAT_P5N);

	luts_status = __raw_readl(EPDC_STATUS_LUTS);
	if ((fb_data->rev < 20) || format_p5n)
		luts_status &= 0xFFFF;
	else
		luts_status |= ((u64)__raw_readl(EPDC_STATUS_LUTS2) << 32);

	if (fb_data->rev < 20) {
		unprocessed_luts = __raw_readl(EPDC_IRQ) & 0xFFFF;
	} else {
		unprocessed_luts = __raw_readl(EPDC_IRQ1) |
			((u64)__raw_readl(EPDC_IRQ2) << 32);
		if (format_p5n)
			unprocessed_luts &= 0xFFFF;
	}

	/*
	 * Note on unprocessed_luts: There is a race condition
	 * where a LUT completes, but has not been processed by
	 * IRQ handler workqueue, and then a new update request
	 * attempts to use that LUT.  We prevent that here by
	 * ensuring that the LUT we choose doesn't have its IRQ
	 * bit set (indicating it has completed but not yet been
	 * processed).
	 */
	used_luts = luts_status | unprocessed_luts;

	/*
	 * Selecting a LUT to minimize incidence of TCE Underrun Error
	 * --------------------------------------------------------
	 * We want to find the lowest order LUT that is of greater
	 * order than all other active LUTs.  If highest order LUT
	 * is active, then we want to choose the lowest order
	 * available LUT.
	 *
	 * NOTE: For EPDC version 2.0 and later, TCE Underrun error
	 *       bug is fixed, so it doesn't matter which LUT is used.
	 */

	if ((fb_data->rev < 20) || format_p5n) {
		*next_lut = fls64(used_luts);
		if (*next_lut > 15)
			*next_lut = ffz(used_luts);
	} else {
		if ((u32)used_luts != ~0UL)
			*next_lut = ffz((u32)used_luts);
		else if ((u32)(used_luts >> 32) != ~0UL)
			*next_lut = ffz((u32)(used_luts >> 32)) + 32;
		else
			*next_lut = INVALID_LUT;
	}

	if (used_luts & 0x8000)
		return 1;
	else
		return 0;
}
#endif

static inline bool epdc_is_working_buffer_busy(void)
{
	u32 val = __raw_readl(EPDC_STATUS);
	bool is_busy = (val & EPDC_STATUS_WB_BUSY) ? true : false;

	return is_busy;
}

static inline bool epdc_is_working_buffer_complete(void)
{
	u32 val = __raw_readl(EPDC_IRQ);
	bool is_compl = (val & EPDC_IRQ_WB_CMPLT_IRQ) ? true : false;

	return is_compl;
}

static inline bool epdc_is_lut_cancelled(void)
{
	u32 val = __raw_readl(EPDC_STATUS);
	bool is_void = (val & EPDC_STATUS_UPD_VOID) ? true : false;

	return is_void;
}

static inline bool epdc_is_collision(void)
{
	u32 val = __raw_readl(EPDC_IRQ);
	return (val & EPDC_IRQ_LUT_COL_IRQ) ? true : false;
}

static inline u64 epdc_get_colliding_luts(int rev)
{
	u32 val = __raw_readl(EPDC_STATUS_COL);
	if (rev >= 20)
		val |= (u64)__raw_readl(EPDC_STATUS_COL2) << 32;
	return val;
}

static void epdc_set_horizontal_timing(u32 horiz_start, u32 horiz_end,
				       u32 hsync_width, u32 hsync_line_length)
{
	u32 reg_val =
	    ((hsync_width << EPDC_TCE_HSCAN1_LINE_SYNC_WIDTH_OFFSET) &
	     EPDC_TCE_HSCAN1_LINE_SYNC_WIDTH_MASK)
	    | ((hsync_line_length << EPDC_TCE_HSCAN1_LINE_SYNC_OFFSET) &
	       EPDC_TCE_HSCAN1_LINE_SYNC_MASK);
	__raw_writel(reg_val, EPDC_TCE_HSCAN1);

	reg_val =
	    ((horiz_start << EPDC_TCE_HSCAN2_LINE_BEGIN_OFFSET) &
	     EPDC_TCE_HSCAN2_LINE_BEGIN_MASK)
	    | ((horiz_end << EPDC_TCE_HSCAN2_LINE_END_OFFSET) &
	       EPDC_TCE_HSCAN2_LINE_END_MASK);
	__raw_writel(reg_val, EPDC_TCE_HSCAN2);
}

static void epdc_set_vertical_timing(u32 vert_start, u32 vert_end,
				     u32 vsync_width)
{
	u32 reg_val =
	    ((vert_start << EPDC_TCE_VSCAN_FRAME_BEGIN_OFFSET) &
	     EPDC_TCE_VSCAN_FRAME_BEGIN_MASK)
	    | ((vert_end << EPDC_TCE_VSCAN_FRAME_END_OFFSET) &
	       EPDC_TCE_VSCAN_FRAME_END_MASK)
	    | ((vsync_width << EPDC_TCE_VSCAN_FRAME_SYNC_OFFSET) &
	       EPDC_TCE_VSCAN_FRAME_SYNC_MASK);
	__raw_writel(reg_val, EPDC_TCE_VSCAN);
}

static int epdc_init_settings(struct mxc_epdc_fb_data *fb_data)
{
	struct imx_epdc_fb_mode *epdc_mode = fb_data->cur_mode;
	struct fb_var_screeninfo *screeninfo = &fb_data->epdc_fb_var;
	u32 reg_val;
	int num_ce, ret;
#ifndef EPDC_STANDARD_MODE
	int i;
#endif
	int j;
	unsigned char *bb_p;

	ret = pinctrl_pm_select_default_state(fb_data->dev);
	if (ret)
		return ret;

	/* Only access registers while both clock references are owned. */
	ret = clk_prepare_enable(fb_data->epdc_clk_axi);
	if (ret)
		return ret;
	ret = clk_prepare_enable(fb_data->epdc_clk_pix);
	if (ret)
		goto disable_axi;
	ret = stmp_reset_block(EPDC_CTRL);
	if (ret)
		goto disable_pixel;

	/* EPDC_CTRL */
	reg_val = __raw_readl(EPDC_CTRL);
	reg_val &= ~EPDC_CTRL_UPD_DATA_SWIZZLE_MASK;
#ifdef	EPDC_STANDARD_MODE
	reg_val |= EPDC_CTRL_UPD_DATA_SWIZZLE_ALL_BYTES_SWAP;
#else
	reg_val |= EPDC_CTRL_UPD_DATA_SWIZZLE_NO_SWAP;
#endif
	reg_val &= ~EPDC_CTRL_LUT_DATA_SWIZZLE_MASK;
	reg_val |= EPDC_CTRL_LUT_DATA_SWIZZLE_NO_SWAP;
	__raw_writel(reg_val, EPDC_CTRL_SET);

	/* EPDC_FORMAT - 2bit TFT and 4bit Buf pixel format */
	reg_val = EPDC_FORMAT_TFT_PIXEL_FORMAT_2BIT
#ifdef	EPDC_STANDARD_MODE
	    | EPDC_FORMAT_WB_TYPE_WB_EXTERNAL16
#endif
	    | EPDC_FORMAT_BUF_PIXEL_FORMAT_P4N
	    | ((0x0 << EPDC_FORMAT_DEFAULT_TFT_PIXEL_OFFSET) &
	       EPDC_FORMAT_DEFAULT_TFT_PIXEL_MASK);
	__raw_writel(reg_val, EPDC_FORMAT);

#ifdef	EPDC_STANDARD_MODE
	reg_val = 0;
	if (fb_data->waveform_is_advanced) {
		reg_val =
		    ((EPDC_WB_FIELD_USAGE_PTS << EPDC_WB_FIELD_USAGE_OFFSET) &
		      EPDC_WB_FIELD_USAGE_MASK)
		    | ((0x8 << EPDC_WB_FIELD_FROM_OFFSET) &
		      EPDC_WB_FIELD_FROM_MASK)
		    | ((0x8 << EPDC_WB_FIELD_TO_OFFSET) &
		      EPDC_WB_FIELD_TO_MASK)
		    | ((0x1 << EPDC_WB_FIELD_LEN_OFFSET) &
		      EPDC_WB_FIELD_LEN_MASK);
	}
	__raw_writel(reg_val, EPDC_WB_FIELD3);
#endif

	/* EPDC_FIFOCTRL (disabled) */
	reg_val =
	    ((100 << EPDC_FIFOCTRL_FIFO_INIT_LEVEL_OFFSET) &
	     EPDC_FIFOCTRL_FIFO_INIT_LEVEL_MASK)
	    | ((200 << EPDC_FIFOCTRL_FIFO_H_LEVEL_OFFSET) &
	       EPDC_FIFOCTRL_FIFO_H_LEVEL_MASK)
	    | ((100 << EPDC_FIFOCTRL_FIFO_L_LEVEL_OFFSET) &
	       EPDC_FIFOCTRL_FIFO_L_LEVEL_MASK);
	__raw_writel(reg_val, EPDC_FIFOCTRL);

	/* EPDC_TEMP - Use default temp to get index */
	epdc_set_temp(mxc_epdc_fb_get_temp_index(fb_data, DEFAULT_TEMP));

	/* EPDC_RES */
	epdc_set_screen_res(epdc_mode->vmode->xres, epdc_mode->vmode->yres);

#ifndef EPDC_STANDARD_MODE
	/* EPDC_AUTOWV_LUT */
	/* Initialize all auto-wavefrom look-up values to 2 - GC16 */
	for (i = 0; i < 8; i++)
		__raw_writel((2 << EPDC_AUTOWV_LUT_DATA_OFFSET) |
			(i << EPDC_AUTOWV_LUT_ADDR_OFFSET), EPDC_AUTOWV_LUT);
#endif

	/*
	 * EPDC_TCE_CTRL
	 * VSCAN_HOLDOFF = 4
	 * VCOM_MODE = MANUAL
	 * VCOM_VAL = 0
	 * DDR_MODE = DISABLED
	 * LVDS_MODE_CE = DISABLED
	 * LVDS_MODE = DISABLED
	 * DUAL_SCAN = DISABLED
	 * SDDO_WIDTH = 8bit
	 * PIXELS_PER_SDCLK = 4
	 */
	if (epdc_mode->sddo_width) {
		 reg_val =
		 ((epdc_mode->vscan_holdoff << EPDC_TCE_CTRL_VSCAN_HOLDOFF_OFFSET) &
		 EPDC_TCE_CTRL_VSCAN_HOLDOFF_MASK)
		 | EPDC_TCE_CTRL_SDDO_WIDTH_16BIT
		 | EPDC_TCE_CTRL_PIXELS_PER_SDCLK_8;
	} else {
		reg_val =
		((epdc_mode->vscan_holdoff << EPDC_TCE_CTRL_VSCAN_HOLDOFF_OFFSET) &
		EPDC_TCE_CTRL_VSCAN_HOLDOFF_MASK)
		| EPDC_TCE_CTRL_PIXELS_PER_SDCLK_4;
	}
	__raw_writel(reg_val, EPDC_TCE_CTRL);
	/* EPDC_TCE_HSCAN */
	epdc_set_horizontal_timing(screeninfo->left_margin,
				   screeninfo->right_margin,
				   screeninfo->hsync_len,
				   screeninfo->hsync_len);

	/* EPDC_TCE_VSCAN */
	epdc_set_vertical_timing(screeninfo->upper_margin,
				 screeninfo->lower_margin,
				 screeninfo->vsync_len);

	/* EPDC_TCE_OE */
	reg_val =
	    ((epdc_mode->sdoed_width << EPDC_TCE_OE_SDOED_WIDTH_OFFSET) &
	     EPDC_TCE_OE_SDOED_WIDTH_MASK)
	    | ((epdc_mode->sdoed_delay << EPDC_TCE_OE_SDOED_DLY_OFFSET) &
	       EPDC_TCE_OE_SDOED_DLY_MASK)
	    | ((epdc_mode->sdoez_width << EPDC_TCE_OE_SDOEZ_WIDTH_OFFSET) &
	       EPDC_TCE_OE_SDOEZ_WIDTH_MASK)
	    | ((epdc_mode->sdoez_delay << EPDC_TCE_OE_SDOEZ_DLY_OFFSET) &
	       EPDC_TCE_OE_SDOEZ_DLY_MASK);
	__raw_writel(reg_val, EPDC_TCE_OE);

	/* EPDC_TCE_TIMING1 */
	__raw_writel(0x0, EPDC_TCE_TIMING1);

	/* EPDC_TCE_TIMING2 */
	reg_val =
	    ((epdc_mode->gdclk_hp_offs << EPDC_TCE_TIMING2_GDCLK_HP_OFFSET) &
	     EPDC_TCE_TIMING2_GDCLK_HP_MASK)
	    | ((epdc_mode->gdsp_offs << EPDC_TCE_TIMING2_GDSP_OFFSET_OFFSET) &
	       EPDC_TCE_TIMING2_GDSP_OFFSET_MASK);
	__raw_writel(reg_val, EPDC_TCE_TIMING2);

	/* EPDC_TCE_TIMING3 */
	reg_val =
	    ((epdc_mode->gdoe_offs << EPDC_TCE_TIMING3_GDOE_OFFSET_OFFSET) &
	     EPDC_TCE_TIMING3_GDOE_OFFSET_MASK)
	    | ((epdc_mode->gdclk_offs << EPDC_TCE_TIMING3_GDCLK_OFFSET_OFFSET) &
	       EPDC_TCE_TIMING3_GDCLK_OFFSET_MASK);
	__raw_writel(reg_val, EPDC_TCE_TIMING3);

	/*
	 * EPDC_TCE_SDCFG
	 * SDCLK_HOLD = 1
	 * SDSHR = 1
	 * NUM_CE = 1
	 * SDDO_REFORMAT = FLIP_PIXELS
	 * SDDO_INVERT = DISABLED
	 * PIXELS_PER_CE = display horizontal resolution
	 */
	num_ce = epdc_mode->num_ce;
	if (num_ce == 0)
		num_ce = 1;
	reg_val = EPDC_TCE_SDCFG_SDCLK_HOLD | EPDC_TCE_SDCFG_SDSHR
	    | ((num_ce << EPDC_TCE_SDCFG_NUM_CE_OFFSET) &
	       EPDC_TCE_SDCFG_NUM_CE_MASK)
	    | EPDC_TCE_SDCFG_SDDO_REFORMAT_FLIP_PIXELS
	    | ((epdc_mode->vmode->xres/num_ce << EPDC_TCE_SDCFG_PIXELS_PER_CE_OFFSET) &
	       EPDC_TCE_SDCFG_PIXELS_PER_CE_MASK);
	__raw_writel(reg_val, EPDC_TCE_SDCFG);

	/*
	 * EPDC_TCE_GDCFG
	 * GDRL = 1
	 * GDOE_MODE = 0;
	 * GDSP_MODE = 0;
	 */
	reg_val = EPDC_TCE_SDCFG_GDRL;
	__raw_writel(reg_val, EPDC_TCE_GDCFG);

	/*
	 * EPDC_TCE_POLARITY
	 * SDCE_POL = ACTIVE LOW
	 * SDLE_POL = ACTIVE HIGH
	 * SDOE_POL = ACTIVE HIGH
	 * GDOE_POL = ACTIVE HIGH
	 * GDSP_POL = ACTIVE LOW
	 */
	reg_val = EPDC_TCE_POLARITY_SDLE_POL_ACTIVE_HIGH
	    | EPDC_TCE_POLARITY_SDOE_POL_ACTIVE_HIGH
	    | EPDC_TCE_POLARITY_GDOE_POL_ACTIVE_HIGH;
	__raw_writel(reg_val, EPDC_TCE_POLARITY);

	/* EPDC_IRQ_MASK */
	__raw_writel(EPDC_IRQ_TCE_UNDERRUN_IRQ, EPDC_IRQ_MASK);

	/*
	 * EPDC_GPIO
	 * PWRCOM = ?
	 * PWRCTRL = ?
	 * BDR = ?
	 */
	reg_val = ((0 << EPDC_GPIO_PWRCTRL_OFFSET) & EPDC_GPIO_PWRCTRL_MASK)
	    | ((0 << EPDC_GPIO_BDR_OFFSET) & EPDC_GPIO_BDR_MASK);
	__raw_writel(reg_val, EPDC_GPIO);

	__raw_writel(fb_data->waveform_buffer_phys, EPDC_WVADDR);
	__raw_writel(fb_data->working_buffer_phys, EPDC_WB_ADDR);
	__raw_writel(fb_data->working_buffer_phys, EPDC_WB_ADDR_TCE);

	bb_p = (unsigned char *)fb_data->virt_addr_black;
	for (j = 0; j < fb_data->cur_mode->vmode->xres * fb_data->cur_mode->vmode->yres; j++) {
		*bb_p = 0x0;
		bb_p++;
	}

	/* clear LUT status */
	__raw_writel(0xFFFFFFFF, EPDC_STATUS_LUTS_CLEAR);
	__raw_writel(0xFFFFFFFF, EPDC_STATUS_LUTS2_CLEAR);

	ret = 0;
disable_pixel:
	clk_disable_unprepare(fb_data->epdc_clk_pix);
disable_axi:
	clk_disable_unprepare(fb_data->epdc_clk_axi);
	return ret;
}

#ifdef CONFIG_LAB126
//RS: TODO
//    WAVEFORM_MODE_GC16_FAST mapped to GL16
//    WAVEFORM_MODE_GL16_FAST mapped to GL16
//    WAVEFORM_MODE_GL4 mapped to GL16
//    WAVEFORM_MODE_GL16_INV mapped to GL16
//    (For some reason)
static inline __u32 get_waveform_by_type(struct mxc_epdc_fb_data *fb_data, __u32 waveform)
{
	switch(waveform)
	{
		case(WAVEFORM_MODE_INIT):
			return fb_data->wv_modes.mode_init;
		case(WAVEFORM_MODE_AUTO):
			return WAVEFORM_MODE_AUTO;
		case(WAVEFORM_MODE_DU):
			return fb_data->wv_modes.mode_du;
		case(WAVEFORM_MODE_GC16):
			return fb_data->wv_modes.mode_gc16;
//		case(WAVEFORM_MODE_GC16_FAST):
//			return fb_data->wv_modes.mode_gc16_fast;
		case (WAVEFORM_MODE_A2):
			return fb_data->wv_modes.mode_a2;
		case(WAVEFORM_MODE_GL16):
			return fb_data->wv_modes.mode_gl16;
//		case(WAVEFORM_MODE_GL16_FAST):
//			 return fb_data->wv_modes.mode_gl16_fast;
		case(WAVEFORM_MODE_DU4):
			return fb_data->wv_modes.mode_du4;
		case(WAVEFORM_MODE_REAGLD):
#if defined(CONFIG_LAB126) && defined(CONFIG_FB_MXC_EINK_WORK_BUFFER_B)
			return fb_data->wv_modes.mode_reagld;
#else
			// Fallthrough
#endif // CONFIG_FB_MXC_EINK_WORK_BUFFER_B
		case(WAVEFORM_MODE_REAGL):
			return fb_data->wv_modes.mode_reagl;
//		case(WAVEFORM_MODE_GL16_INV):
//			return fb_data->wv_modes.mode_gl16_inv;
//		case(WAVEFORM_MODE_GL4):
//			return fb_data->wv_modes.mode_gl4;
#if defined(EINK_NIGHTMODE)
		case (WAVEFORM_MODE_GCK16):
			return WAVEFORM_MODE_GCK16;
		case (WAVEFORM_MODE_GLKW16):
			return WAVEFORM_MODE_GLKW16;
#endif
		default:
			return WAVEFORM_MODE_AUTO;
	}
}
#endif

/* Caller holds power_mutex; retain the panel's XON discharge timing. */
static void epdc_schedule_xon_off(struct mxc_epdc_fb_data *fb_data)
{
#if defined(CONFIG_LAB126) && defined(EINK_NIGHTMODE)
	if (!fb_data->xon_gpio)
		return;
	if (fb_data->night_mode)
		mod_delayed_work(system_percpu_wq, &fb_data->epdc_xon_done_work,
			msecs_to_jiffies(fb_data->xon_delay * 5));
	else if (fb_data->board_hwid >= HWID_EVT12_VAL)
		mod_delayed_work(system_percpu_wq, &fb_data->epdc_xon_done_work,
			msecs_to_jiffies(1000 * 30));
#endif
}

static int epdc_powerup(struct mxc_epdc_fb_data *fb_data)
{
	int ret;

	mutex_lock(&fb_data->power_mutex);

	/*
	 * If power down request is pending, clear
	 * powering_down to cancel the request.
	 */
	if (fb_data->power_state == POWER_STATE_ON) {
		fb_data->powering_down = false;
		cancel_delayed_work(&fb_data->epdc_done_work);
		fp9929_get_temperature(__LINE__);
		mutex_unlock(&fb_data->power_mutex);
		return 0;
	}

	dev_dbg(fb_data->dev, "EPDC Powerup\n");

	ret = pm_runtime_resume_and_get(fb_data->dev);
	if (ret)
		goto out_unlock;
	ret = clk_prepare_enable(fb_data->epdc_clk_axi);
	if (ret)
		goto out_pm;
	ret = clk_prepare_enable(fb_data->epdc_clk_pix);
	if (ret)
		goto out_axi;

	fb_data->powering_down = false;
	cancel_delayed_work(&fb_data->epdc_done_work);
	cancel_delayed_work(&fb_data->epdc_xon_done_work);
#if defined(CONFIG_LAB126) && defined(EINK_NIGHTMODE)
	if (fb_data->xon_gpio) {
		gpiod_set_raw_value(fb_data->xon_gpio, 1);
		/* Turn on XON 30us before VEE, only for EVT1.2 and above*/
		if(fb_data->board_hwid >= HWID_EVT12_VAL)
			udelay(30);
		dev_dbg(fb_data->dev,"%s: pull high xon gpio\n",__func__);
	}

	if(	fb_data->pmic_setting_needed) { /* need to set timing and vcom step*/
		ret = fp9929_write_reg(0x0A, fb_data->vddh_ext);
		if (ret)
			goto out_rails;
		ret = fp9929_write_reg(0x0B, fb_data->vee_ext);
		if (ret)
			goto out_rails;
		ret = fp9929_write_reg(0x0C, fb_data->vpdd_len);
		if (ret)
			goto out_rails;
		ret = fp9929_write_reg(0x0D, 1); /* VPDD = 11.53% of VGH */
		if (ret)
			goto out_rails;
		ret = fp9929_write_vcom(fb_data->vcom_steps);
		if (ret)
			goto out_rails;
		/* Assuming that parameters does not change per waveform mode/temperature
		 * So we need to set the parameters only once.
		 */
		fb_data->pmic_setting_needed = 0;
	}

	fb_data->mode_sel = (fb_data->night_mode)? 0x10:0x00;

	//reset FITI
	ret = fp9929_write_reg(0x10, 0); //day mode
	if (ret)
		goto out_rails;
	dev_dbg(fb_data->dev,"%s:pull down NM. mode_sel=0x%x\n",__func__, fb_data->mode_sel);
	udelay(300);//300uS
	gpiod_set_raw_value(fb_data->hv_gpio, 1);
	if(fb_data->mode_sel) { //night mode
		udelay(1);
		ret = fp9929_write_reg(0x10, fb_data->mode_sel);
		if (ret)
			goto out_rails;
	}
#endif

	__raw_writel(EPDC_CTRL_CLKGATE, EPDC_CTRL_CLEAR);

	fb_data->updates_active = true;
	WRITE_ONCE(fb_data->power_state, POWER_STATE_ON);
#if defined(CONFIG_LAB126)
	{
		ktime_t kt;
		/* Default delay is 15ms in the most cases */
		kt = ktime_set(0, 22*NSEC_PER_MSEC);
		hrtimer_start(&fb_data->vcom_timer, kt, HRTIMER_MODE_REL);
	}
#endif

	udelay(10);
	fp9929_get_temperature(__LINE__);

	mutex_unlock(&fb_data->power_mutex);
	return 0;

#if defined(CONFIG_LAB126) && defined(EINK_NIGHTMODE)
out_rails:
	/* Setup may be partial. Retry every calibration write next time. */
	fb_data->pmic_setting_needed = 1;
	gpiod_set_raw_value(fb_data->vcom_gpio, 0);
	gpiod_set_raw_value(fb_data->hv_gpio, 0);
	epdc_schedule_xon_off(fb_data);
	clk_disable_unprepare(fb_data->epdc_clk_pix);
#endif
out_axi:
	clk_disable_unprepare(fb_data->epdc_clk_axi);
out_pm:
	pm_runtime_put_sync_suspend(fb_data->dev);
out_unlock:
	mutex_unlock(&fb_data->power_mutex);
	return ret;
}

static void epdc_powerdown(struct mxc_epdc_fb_data *fb_data)
{
	mutex_lock(&fb_data->power_mutex);


	/* If powering_down has been cleared, a powerup
	 * request is pre-empting this powerdown request.
	 */
	if (!fb_data->powering_down
		|| (fb_data->power_state == POWER_STATE_OFF)) {
		mutex_unlock(&fb_data->power_mutex);
		return;
	}
	hrtimer_cancel(&fb_data->vcom_timer);
	cancel_delayed_work(&fb_data->epdc_done_work);
	dev_dbg(fb_data->dev, "EPDC Powerdown\n");

	/* Disable clocks to EPDC */
	__raw_writel(EPDC_CTRL_CLKGATE, EPDC_CTRL_SET);
	clk_disable_unprepare(fb_data->epdc_clk_pix);
	clk_disable_unprepare(fb_data->epdc_clk_axi);

	pm_runtime_put_sync_suspend(fb_data->dev);


#if defined(CONFIG_LAB126) && defined(EINK_NIGHTMODE)
	dev_dbg(fb_data->dev,"%s: night mode = %d \n",__func__,fb_data->night_mode);
	// Make sure scheduling XON/VPDD and disabling VCOM/HV at the same time
	preempt_disable();
	epdc_schedule_xon_off(fb_data);
#endif
	gpiod_set_raw_value(fb_data->vcom_gpio, 0);
	gpiod_set_raw_value(fb_data->hv_gpio, 0);
#if defined(CONFIG_LAB126) && defined(EINK_NIGHTMODE)
	preempt_enable();
#endif
	WRITE_ONCE(fb_data->power_state, POWER_STATE_OFF);
	fb_data->powering_down = false;

	if (fb_data->wait_for_powerdown) {
		fb_data->wait_for_powerdown = false;
		complete(&fb_data->powerdown_compl);
	}

	mutex_unlock(&fb_data->power_mutex);
}

static int epdc_init_sequence(struct mxc_epdc_fb_data *fb_data)
{
	int ret;

	/* Initialize EPDC, passing pointer to EPDC registers */
	ret = epdc_init_settings(fb_data);
	if (ret)
		return ret;

	ret = epdc_powerup(fb_data);
	if (ret) {
		fb_data->in_init = false;
		return ret;
	}
	ret = draw_mode0(fb_data);
	/* Powerdown does not establish controller memory inactivity on failure. */
	fb_data->powering_down = true;
	epdc_powerdown(fb_data);
	if (!ret)
		fb_data->updates_active = false;
	return ret;
}

static int mxc_epdc_fb_mmap(struct fb_info *info, struct vm_area_struct *vma)
{
	u32 len;
	unsigned long offset = vma->vm_pgoff << PAGE_SHIFT;

	if (offset < info->fix.smem_len) {
		/* mapping framebuffer memory */
		len = info->fix.smem_len - offset;
		vma->vm_pgoff = (info->fix.smem_start + offset) >> PAGE_SHIFT;
	} else
		return -EINVAL;

	len = PAGE_ALIGN(len);
	if (vma->vm_end - vma->vm_start > len)
		return -EINVAL;

	/* make buffers bufferable */
	vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);

	vm_flags_set(vma, VM_IO | VM_DONTEXPAND | VM_DONTDUMP);

	if (remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff,
			    vma->vm_end - vma->vm_start, vma->vm_page_prot)) {
		dev_dbg(info->device, "mmap remap_pfn_range failed\n");
		return -ENOBUFS;
	}

	return 0;
}

static inline u_int _chan_to_field(u_int chan, struct fb_bitfield *bf)
{
	chan &= 0xffff;
	chan >>= 16 - bf->length;
	return chan << bf->offset;
}

static int mxc_epdc_fb_setcolreg(u_int regno, u_int red, u_int green,
				 u_int blue, u_int transp, struct fb_info *info)
{
	unsigned int val;
	int ret = 1;

	/*
	 * If greyscale is true, then we convert the RGB value
	 * to greyscale no matter what visual we are using.
	 */
	/*if (info->var.grayscale)
		red = green = blue = (19595 * red + 38470 * green +
				      7471 * blue) >> 16;*/
	switch (info->fix.visual) {
	case FB_VISUAL_TRUECOLOR:
		/*
		 * 16-bit True Colour.  We encode the RGB value
		 * according to the RGB bitfield information.
		 */
		if (regno < 16) {
			u32 *pal = info->pseudo_palette;

			val = _chan_to_field(red, &info->var.red);
			val |= _chan_to_field(green, &info->var.green);
			val |= _chan_to_field(blue, &info->var.blue);

			pal[regno] = val;
			ret = 0;
		}
		break;

	case FB_VISUAL_STATIC_PSEUDOCOLOR:
	case FB_VISUAL_PSEUDOCOLOR:
		break;
	}

	return ret;
}

static int mxc_epdc_fb_setcmap(struct fb_cmap *cmap, struct fb_info *info)
{
	int count, index, r;
	u16 *red, *green, *blue, *transp;
	u16 trans = 0xffff;
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int i;

	dev_dbg(fb_data->dev, "setcmap\n");

	if (info->fix.visual == FB_VISUAL_STATIC_PSEUDOCOLOR) {
		/* Only support an 8-bit, 256 entry lookup */
		if (cmap->len != 256)
			return 1;

		r = mxc_epdc_fb_flush_updates(fb_data);
		if (r)
			return r;

		mutex_lock(&fb_data->pxp_mutex);
		/*
		 * Store colormap in pxp_conf structure for later transmit
		 * to PxP during update process to convert gray pixels.
		 *
		 * Since red=blue=green for pseudocolor visuals, we can
		 * just use red values.
		 */
		for (i = 0; i < 256; i++)
			fb_data->pxp_conf.proc_data.lut_map[i] = cmap->red[i] & 0xFF;

		fb_data->pxp_conf.proc_data.lut_map_updated = true;
		use_cmap = 1; //Force to use cmap
		mutex_unlock(&fb_data->pxp_mutex);
	} else {
		red     = cmap->red;
		green   = cmap->green;
		blue    = cmap->blue;
		transp  = cmap->transp;
		index   = cmap->start;

		for (count = 0; count < cmap->len; count++) {
			if (transp)
				trans = *transp++;
			r = mxc_epdc_fb_setcolreg(index++, *red++, *green++, *blue++,
						trans, info);
			if (r != 0)
				return r;
		}
	}

	return 0;
}

static void adjust_coordinates(u32 xres, u32 yres, u32 rotation,
	struct mxcfb_rect *update_region, struct mxcfb_rect *adj_update_region)
{
	u32 temp;

	/* If adj_update_region == NULL, pass result back in update_region */
	/* If adj_update_region == valid, use it to pass back result */
	if (adj_update_region)
		switch (rotation) {
		case FB_ROTATE_UR:
			adj_update_region->top = update_region->top;
			adj_update_region->left = update_region->left;
			adj_update_region->width = update_region->width;
			adj_update_region->height = update_region->height;
			break;
		case FB_ROTATE_CW:
			adj_update_region->top = update_region->left;
			adj_update_region->left = yres -
				(update_region->top + update_region->height);
			adj_update_region->width = update_region->height;
			adj_update_region->height = update_region->width;
			break;
		case FB_ROTATE_UD:
			adj_update_region->width = update_region->width;
			adj_update_region->height = update_region->height;
			adj_update_region->top = yres -
				(update_region->top + update_region->height);
			adj_update_region->left = xres -
				(update_region->left + update_region->width);
			break;
		case FB_ROTATE_CCW:
			adj_update_region->left = update_region->top;
			adj_update_region->top = xres -
				(update_region->left + update_region->width);
			adj_update_region->width = update_region->height;
			adj_update_region->height = update_region->width;
			break;
		}
	else
		switch (rotation) {
		case FB_ROTATE_UR:
			/* No adjustment needed */
			break;
		case FB_ROTATE_CW:
			temp = update_region->top;
			update_region->top = update_region->left;
			update_region->left = yres -
				(temp + update_region->height);
			temp = update_region->width;
			update_region->width = update_region->height;
			update_region->height = temp;
			break;
		case FB_ROTATE_UD:
			update_region->top = yres -
				(update_region->top + update_region->height);
			update_region->left = xres -
				(update_region->left + update_region->width);
			break;
		case FB_ROTATE_CCW:
			temp = update_region->left;
			update_region->left = update_region->top;
			update_region->top = xres -
				(temp + update_region->width);
			temp = update_region->width;
			update_region->width = update_region->height;
			update_region->height = temp;
			break;
		}
}

/*
 * Set fixed framebuffer parameters based on variable settings.
 *
 * @param       info     framebuffer information pointer
 */
static int mxc_epdc_fb_set_fix(struct fb_info *info)
{
	struct fb_fix_screeninfo *fix = &info->fix;
	struct fb_var_screeninfo *var = &info->var;

	fix->line_length = var->xres_virtual * var->bits_per_pixel / 8;

	fix->type = FB_TYPE_PACKED_PIXELS;
	fix->accel = FB_ACCEL_NONE;
	if (var->grayscale)
		fix->visual = FB_VISUAL_STATIC_PSEUDOCOLOR;
	else
		fix->visual = FB_VISUAL_TRUECOLOR;
	fix->xpanstep = 1;
	fix->ypanstep = 1;

	return 0;
}

/*
 * This routine actually sets the video mode. It's in here where we
 * the hardware state info->par and fix which can be affected by the
 * change in par. For this driver it doesn't do much.
 *
 */
static int mxc_epdc_fb_set_par_locked(struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	struct pxp_config_data *pxp_conf = &fb_data->pxp_conf;
	struct pxp_proc_data *proc_data = &pxp_conf->proc_data;
	struct fb_var_screeninfo *screeninfo = &fb_data->info.var;
	struct imx_epdc_fb_mode *epdc_modes = fb_data->pdata->epdc_mode;
	int i;
	int ret;
	__u32 xoffset_old, yoffset_old;

	if (READ_ONCE(fb_data->hw_init_error))
		return READ_ONCE(fb_data->hw_init_error);

	/*
	 * Can't change the FB parameters until current updates have completed.
	 * This function returns when all active updates are done.
	 */
	ret = mxc_epdc_fb_flush_updates(fb_data);
	if (ret)
		return ret;

	mutex_lock(&fb_data->queue_mutex);
	/*
	 * Set all screeninfo except for xoffset/yoffset
	 * Subsequent call to pan_display will handle those.
	 */
	xoffset_old = fb_data->epdc_fb_var.xoffset;
	yoffset_old = fb_data->epdc_fb_var.yoffset;
	fb_data->epdc_fb_var = *screeninfo;
	fb_data->epdc_fb_var.xoffset = xoffset_old;
	fb_data->epdc_fb_var.yoffset = yoffset_old;
	mutex_unlock(&fb_data->queue_mutex);

	mutex_lock(&fb_data->pxp_mutex);

	/*
	 * Update PxP config data (used to process FB regions for updates)
	 * based on FB info and processing tasks required
	 */

	/* Initialize non-channel-specific PxP parameters */
	proc_data->drect.left = proc_data->srect.left = 0;
	proc_data->drect.top = proc_data->srect.top = 0;
	proc_data->drect.width = proc_data->srect.width = screeninfo->xres;
	proc_data->drect.height = proc_data->srect.height = screeninfo->yres;
	proc_data->scaling = 0;
	proc_data->hflip = 0;
	proc_data->vflip = 0;
	proc_data->rotate = screeninfo->rotate;
	proc_data->bgcolor = 0;
	proc_data->overlay_state = 0;
	proc_data->lut_transform = PXP_LUT_NONE;

	/*
	 * configure S0 channel parameters
	 * Parameters should match FB format/width/height
	 */
	if (screeninfo->grayscale)
		pxp_conf->s0_param.pixel_fmt = PXP_PIX_FMT_GREY;
	else {
		switch (screeninfo->bits_per_pixel) {
		case 16:
			pxp_conf->s0_param.pixel_fmt = PXP_PIX_FMT_RGB565;
			break;
		case 24:
			pxp_conf->s0_param.pixel_fmt = PXP_PIX_FMT_RGB24;
			break;
		case 32:
			pxp_conf->s0_param.pixel_fmt = PXP_PIX_FMT_RGB32;
			break;
		default:
			pxp_conf->s0_param.pixel_fmt = PXP_PIX_FMT_RGB565;
			break;
		}
	}
	pxp_conf->s0_param.width = screeninfo->xres_virtual;
	pxp_conf->s0_param.height = screeninfo->yres;
	pxp_conf->s0_param.color_key = -1;
	pxp_conf->s0_param.color_key_enable = false;

	/*
	 * Initialize Output channel parameters
	 * Output is Y-only greyscale
	 * Output width/height will vary based on update region size
	 */
	pxp_conf->out_param.width = screeninfo->xres;
	pxp_conf->out_param.height = screeninfo->yres;
	pxp_conf->out_param.pixel_fmt = PXP_PIX_FMT_GREY;

	mutex_unlock(&fb_data->pxp_mutex);

	/*
	 * If HW not yet initialized, check to see if we are being sent
	 * an initialization request.
	 */

	if (!fb_data->hw_ready) {
		struct fb_videomode mode;
		u32 xres_temp;

		fb_var_to_videomode(&mode, screeninfo);

		/* When comparing requested fb mode,
		   we need to use unrotated dimensions */
		if ((screeninfo->rotate == FB_ROTATE_CW) ||
			(screeninfo->rotate == FB_ROTATE_CCW)) {
			xres_temp = mode.xres;
			mode.xres = mode.yres;
			mode.yres = xres_temp;
		}

		/*
		* If requested video mode does not match current video
		* mode, search for a matching panel.
		*/
		if (fb_data->cur_mode &&
			!fb_mode_is_equal(fb_data->cur_mode->vmode,
			&mode)) {
			bool found_match = false;

			/* Match videomode against epdc modes */
			for (i = 0; i < fb_data->pdata->num_modes; i++) {
				if (!fb_mode_is_equal(epdc_modes[i].vmode,
					&mode))
					continue;
				fb_data->cur_mode = &epdc_modes[i];
				found_match = true;
				break;
			}

			if (!found_match) {
				dev_err(fb_data->dev,
					"Failed to match requested "
					"video mode\n");
				return EINVAL;
			}
		}

		/* Found a match - Grab timing params */
		screeninfo->left_margin = mode.left_margin;
		screeninfo->right_margin = mode.right_margin;
		screeninfo->upper_margin = mode.upper_margin;
		screeninfo->lower_margin = mode.lower_margin;
		screeninfo->hsync_len = mode.hsync_len;
		screeninfo->vsync_len = mode.vsync_len;

		fb_data->hw_initializing = true;

		/* Initialize EPDC settings and init panel */
		ret =
		    mxc_epdc_fb_init_hw((struct fb_info *)fb_data);
		if (ret) {
			fb_data->hw_initializing = false;
			dev_err(fb_data->dev,
				"Failed to load panel waveform data\n");
			return ret;
		}
	}

	/*
	 * EOF sync delay (in us) should be equal to the vscan holdoff time
	 * VSCAN_HOLDOFF time = (VSCAN_HOLDOFF value + 1) * Vertical lines
	 * Add 25us for additional margin
	 */
	fb_data->eof_sync_period = (fb_data->cur_mode->vscan_holdoff + 1) *
		1000000/(fb_data->cur_mode->vmode->refresh *
		(fb_data->cur_mode->vmode->upper_margin +
		fb_data->cur_mode->vmode->yres +
		fb_data->cur_mode->vmode->lower_margin +
		fb_data->cur_mode->vmode->vsync_len)) + 25;


	mxc_epdc_fb_set_fix(info);

	return 0;
}

/* Mode, waveform initialization and suspend share one owner boundary. */
static int mxc_epdc_fb_set_par(struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret;

	mutex_lock(&fb_data->blank_mutex);
	ret = mxc_epdc_fb_set_par_locked(info);
	mutex_unlock(&fb_data->blank_mutex);
	return ret;
}

static int mxc_epdc_fb_check_var(struct fb_var_screeninfo *var,
				 struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;

	if (!var->xres)
		var->xres = 1;
	if (!var->yres)
		var->yres = 1;

	if (var->xres_virtual < var->xoffset + var->xres)
		var->xres_virtual = var->xoffset + var->xres;
	if (var->yres_virtual < var->yoffset + var->yres)
		var->yres_virtual = var->yoffset + var->yres;

	if ((var->bits_per_pixel != 32) && (var->bits_per_pixel != 24) &&
	    (var->bits_per_pixel != 16) && (var->bits_per_pixel != 8))
		var->bits_per_pixel = default_bpp;

	switch (var->bits_per_pixel) {
	case 8:
		if (var->grayscale != 0) {
			/*
			 * For 8-bit grayscale, R, G, and B offset are equal.
			 *
			 */
			var->red.length = 8;
			var->red.offset = 0;
			var->red.msb_right = 0;

			var->green.length = 8;
			var->green.offset = 0;
			var->green.msb_right = 0;

			var->blue.length = 8;
			var->blue.offset = 0;
			var->blue.msb_right = 0;

			var->transp.length = 0;
			var->transp.offset = 0;
			var->transp.msb_right = 0;
		} else {
			var->red.length = 3;
			var->red.offset = 5;
			var->red.msb_right = 0;

			var->green.length = 3;
			var->green.offset = 2;
			var->green.msb_right = 0;

			var->blue.length = 2;
			var->blue.offset = 0;
			var->blue.msb_right = 0;

			var->transp.length = 0;
			var->transp.offset = 0;
			var->transp.msb_right = 0;
		}
		break;
	case 16:
		var->red.length = 5;
		var->red.offset = 11;
		var->red.msb_right = 0;

		var->green.length = 6;
		var->green.offset = 5;
		var->green.msb_right = 0;

		var->blue.length = 5;
		var->blue.offset = 0;
		var->blue.msb_right = 0;

		var->transp.length = 0;
		var->transp.offset = 0;
		var->transp.msb_right = 0;
		break;
	case 24:
		var->red.length = 8;
		var->red.offset = 16;
		var->red.msb_right = 0;

		var->green.length = 8;
		var->green.offset = 8;
		var->green.msb_right = 0;

		var->blue.length = 8;
		var->blue.offset = 0;
		var->blue.msb_right = 0;

		var->transp.length = 0;
		var->transp.offset = 0;
		var->transp.msb_right = 0;
		break;
	case 32:
		var->red.length = 8;
		var->red.offset = 16;
		var->red.msb_right = 0;

		var->green.length = 8;
		var->green.offset = 8;
		var->green.msb_right = 0;

		var->blue.length = 8;
		var->blue.offset = 0;
		var->blue.msb_right = 0;

		var->transp.length = 8;
		var->transp.offset = 24;
		var->transp.msb_right = 0;
		break;
	}

	switch (var->rotate) {
	case FB_ROTATE_UR:
	case FB_ROTATE_UD:
		var->xres = fb_data->native_width;
		var->yres = fb_data->native_height;
		break;
	case FB_ROTATE_CW:
	case FB_ROTATE_CCW:
		var->xres = fb_data->native_height;
		var->yres = fb_data->native_width;
		break;
	default:
		/* Invalid rotation value */
		var->rotate = 0;
		dev_dbg(fb_data->dev, "Invalid rotation request\n");
		return -EINVAL;
	}

	var->xres_virtual = ALIGN(var->xres, 32);
	var->yres_virtual = ALIGN(var->yres, 128) * fb_data->num_screens;

	var->height = -1;
	var->width = -1;

	return 0;
}

void mxc_epdc_fb_set_waveform_modes(struct mxcfb_waveform_modes *modes,
	struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data;

	mutex_lock(&epdc_owner_mutex);
	fb_data = info ? (struct mxc_epdc_fb_data *)info : g_fb_data;
	if (!fb_data || fb_data != g_fb_data || READ_ONCE(fb_data->closing))
		goto out;
	mutex_lock(&fb_data->queue_mutex);
	memcpy(&fb_data->wv_modes, modes, sizeof(*modes));
	fb_data->wv_modes_update = true;
	mutex_unlock(&fb_data->queue_mutex);
out:
	mutex_unlock(&epdc_owner_mutex);
}
EXPORT_SYMBOL(mxc_epdc_fb_set_waveform_modes);

static int mxc_epdc_fb_get_temp_index(struct mxc_epdc_fb_data *fb_data, int temp)
{
	int i;
	int index = -1;

	if (fb_data->trt_entries == 0) {
		dev_err(fb_data->dev,
			"No TRT exists...using default temp index\n");
		return DEFAULT_TEMP_INDEX;
	}
	/* Limit temperature to range [low bound, high bound] */
	if(temp < fb_data->temp_range_bounds[0])
		temp = fb_data->temp_range_bounds[0];
	if(temp >= fb_data->temp_range_bounds[fb_data->trt_entries - 1])
		temp = fb_data->temp_range_bounds[fb_data->trt_entries - 1] - 1; /* high bound-1 */

	/* Search temperature ranges for a match */
	for (i = 0; i < fb_data->trt_entries - 1; i++) {
		if ((temp >= fb_data->temp_range_bounds[i])
			&& (temp < fb_data->temp_range_bounds[i+1])) {
			index = i;
			break;
		}
	}

	if (index < 0) {
		dev_err(fb_data->dev,
			"No TRT index match...using default temp index\n");
		return DEFAULT_TEMP_INDEX;
	}

	dev_dbg(fb_data->dev, "Using temperature index %d\n", index);

	return index;
}

static int mxc_epdc_fb_set_temperature(int temperature, struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = info ?
		(struct mxc_epdc_fb_data *)info:g_fb_data;

	/* Store temp index. Used later when configuring updates. */
	mutex_lock(&fb_data->queue_mutex);
	fb_data->temp_index = mxc_epdc_fb_get_temp_index(fb_data, temperature);
	mutex_unlock(&fb_data->queue_mutex);

	return 0;
}

static int mxc_epdc_fb_set_auto_update(u32 auto_mode, struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = info ?
		(struct mxc_epdc_fb_data *)info:g_fb_data;

	dev_dbg(fb_data->dev, "Setting auto update mode to %d\n", auto_mode);

	if ((auto_mode == AUTO_UPDATE_MODE_AUTOMATIC_MODE)
		|| (auto_mode == AUTO_UPDATE_MODE_REGION_MODE))
		fb_data->auto_mode = auto_mode;
	else {
		dev_err(fb_data->dev, "Invalid auto update mode parameter.\n");
		return -EINVAL;
	}

	return 0;
}

static int mxc_epdc_fb_set_upd_scheme(u32 upd_scheme, struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = info ?
		(struct mxc_epdc_fb_data *)info:g_fb_data;

	int ret;

	dev_dbg(fb_data->dev, "Setting optimization level to %d\n", upd_scheme);

	/*
	 * Can't change the scheme until current updates have completed.
	 * This function returns when all active updates are done.
	 */
	ret = mxc_epdc_fb_flush_updates(fb_data);
	if (ret)
		return ret;

	if ((upd_scheme == UPDATE_SCHEME_SNAPSHOT)
		|| (upd_scheme == UPDATE_SCHEME_QUEUE)
		|| (upd_scheme == UPDATE_SCHEME_QUEUE_AND_MERGE))
		fb_data->upd_scheme = upd_scheme;
	else {
		dev_err(fb_data->dev, "Invalid update scheme specified.\n");
		return -EINVAL;
	}

	return 0;
}

static void copy_before_process(struct mxc_epdc_fb_data *fb_data,
	struct update_data_list *upd_data_list)
{
	struct mxcfb_update_data *upd_data =
		&upd_data_list->update_desc->upd_data;
	int i;
	unsigned char *temp_buf_ptr = fb_data->virt_addr_copybuf;
	unsigned char *src_ptr;
	struct mxcfb_rect *src_upd_region;
	int temp_buf_stride;
	int src_stride;
	int bpp = fb_data->epdc_fb_var.bits_per_pixel;
	int left_offs, right_offs;
	int x_trailing_bytes, y_trailing_bytes;
	int alt_buf_offset;

	/* Set source buf pointer based on input source, panning, etc. */
	if (upd_data->flags & EPDC_FLAG_USE_ALT_BUFFER) {
		src_upd_region = &upd_data->alt_buffer_data.alt_update_region;
		src_stride =
			upd_data->alt_buffer_data.width * bpp/8;
		alt_buf_offset = upd_data->alt_buffer_data.phys_addr -
			fb_data->info.fix.smem_start;
		src_ptr = fb_data->info.screen_base + alt_buf_offset
			+ src_upd_region->top * src_stride;
	} else {
		src_upd_region = &upd_data->update_region;
		src_stride = fb_data->epdc_fb_var.xres_virtual * bpp/8;
		src_ptr = fb_data->info.screen_base + fb_data->fb_offset
			+ src_upd_region->top * src_stride;
	}

	temp_buf_stride = ALIGN(src_upd_region->width, 8) * bpp/8;
	left_offs = src_upd_region->left * bpp/8;
	right_offs = src_upd_region->width * bpp/8;
	x_trailing_bytes = (ALIGN(src_upd_region->width, 8)
		- src_upd_region->width) * bpp/8;

	for (i = 0; i < src_upd_region->height; i++) {
		/* Copy the full line */
		memcpy(temp_buf_ptr, src_ptr + left_offs,
			src_upd_region->width * bpp/8);

		/* Clear any unwanted pixels at the end of each line */
		if (src_upd_region->width & 0x7) {
			memset(temp_buf_ptr + right_offs, 0x0,
				x_trailing_bytes);
		}

		temp_buf_ptr += temp_buf_stride;
		src_ptr += src_stride;
	}

	/* Clear any unwanted pixels at the bottom of the end of each line */
	if (src_upd_region->height & 0x7) {
		y_trailing_bytes = (ALIGN(src_upd_region->height, 8)
			- src_upd_region->height) *
			ALIGN(src_upd_region->width, 8) * bpp/8;
		memset(temp_buf_ptr, 0x0, y_trailing_bytes);
	}
}

/* Before every update to panel, we should call this
 * function to update the working buffer first.
 */
static int epdc_working_buffer_update(struct mxc_epdc_fb_data *fb_data,
				      struct update_data_list *upd_data_list,
				      struct mxcfb_rect *update_region)
{
	struct pxp_proc_data *proc_data = &fb_data->pxp_conf.proc_data;
	u32 wv_mode = upd_data_list->update_desc->upd_data.waveform_mode;
	int ret = 0, acd_version = 0;
	unsigned long adth_addr = 0;
	u32 temp_index = 0;
	u32 hist_stat;
	struct update_desc_list *upd_desc_list;

	ret = epdc_powerup(fb_data);
	if (ret)
		return ret;

	/* get PXP mutex before updating PXP params */
	mutex_lock(&fb_data->pxp_mutex);
	/* Check if we are using advance waveform with ACD data.*/
	if (fb_data->waveform_acd_buffer != NULL) {

		/* update temp index */
		if (upd_data_list->update_desc->upd_data.temp != TEMP_USE_AMBIENT) {
			temp_index = mxc_epdc_fb_get_temp_index(fb_data,
				upd_data_list->update_desc->upd_data.temp);
		}
		acd_version = epdc_get_adc_version(fb_data,
						wv_mode,
						temp_index,
						&adth_addr);
	}

	if ((acd_version == WFM_ACD_VER_REAGL)
		|| (acd_version == WFM_ACD_VER_REAGLD)
		|| (acd_version == WFM_ACD_VER_ECLIPSE)) {

		dev_info(fb_data->dev, "Algorithm processing needed %d\n", acd_version);
		proc_data->reagl_en = 1;
		proc_data->reagl_d_en = (acd_version == WFM_ACD_VER_REAGLD) ? 1 : 0;
	} else {
		proc_data->reagl_en = 0;
		proc_data->reagl_d_en = 0;
	}

	ret = pxp_wfe_a_process(fb_data, update_region, upd_data_list);
	if (ret) {
		dev_err(fb_data->dev, "Unable to submit PxP update task.\n");
		mutex_unlock(&fb_data->pxp_mutex);
		return ret;
	}
	mutex_unlock(&fb_data->pxp_mutex);


	/* This is a blocking call, so upon return PxP tx should be done */
	ret = pxp_complete_update(fb_data, &fb_data->hist_status);
	if (ret) {
		dev_err(fb_data->dev, "Unable to complete PxP update task: main process\n");
		return ret;
	}

	upd_desc_list = upd_data_list->update_desc;
	if (fb_data->epdc_wb_mode &&
		(upd_desc_list->upd_data.waveform_mode == WAVEFORM_MODE_AUTO)) {
		hist_stat = fb_data->hist_status;

		if (hist_stat & 0x1){
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_du;
		}
		else if (hist_stat & 0x2){
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_gc4;
		}
		else if (hist_stat & 0x4)
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_gc8;
		else if (hist_stat & 0x8){
#if defined(CONFIG_LAB126)
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_gc4;
#else
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_gc16;
#endif
		}else
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_gc32;

#if defined(EINK_NIGHTMODE)
		if (fb_data->epdc_fb_var.grayscale == GRAYSCALE_8BIT_INVERTED) {
			/* if nightmode, do some ad hoc wavemode selection */
			wv_mode = upd_desc_list->upd_data.waveform_mode;
			if (wv_mode == WAVEFORM_MODE_GL16) {
				upd_desc_list->upd_data.waveform_mode = WAVEFORM_MODE_GLKW16;
				upd_desc_list->upd_data.update_mode = UPDATE_MODE_PARTIAL;
			}
			else if (wv_mode == WAVEFORM_MODE_GC16)
				upd_desc_list->upd_data.waveform_mode = WAVEFORM_MODE_GCK16;
			else if (wv_mode != WAVEFORM_MODE_DU)  /* default to glkw16 */
				upd_desc_list->upd_data.waveform_mode = WAVEFORM_MODE_GLKW16;

			wv_mode = upd_desc_list->upd_data.waveform_mode;
		} else if ((!(update_flag_fast_mode & UPDATE_FLAGS_MODE_FAST_FLAG)) && (hist_stat & 0x0B) &&
			(update_region->width > fb_data->epdc_fb_var.xres / REAGL_WIDTH_FACTOR) &&
			(update_region->height > fb_data->epdc_fb_var.yres / REAGL_HEIGHT_FACTOR) ) {
			upd_desc_list->upd_data.waveform_mode = WAVEFORM_MODE_GLR16;
			upd_desc_list->upd_data.update_mode = UPDATE_MODE_FULL;
		}

#endif

#ifdef CONFIG_LAB126
		if (mxc_epdc_debugging)
			printk(KERN_INFO "hist_stat = 0x%x, new waveform = 0x%x\n",
                        hist_stat, upd_desc_list->upd_data.waveform_mode);
#endif
		dev_dbg(fb_data->dev, "hist_stat = 0x%x, new waveform = 0x%x\n",
			hist_stat, upd_desc_list->upd_data.waveform_mode);
	}

	if (proc_data->detection_only == 1) {
		dev_dbg(fb_data->dev, "collision detection only, no real update\n");
		return 0;
	}

	if (fb_data->col_info.pixel_cnt) {
		dev_dbg(fb_data->dev, "[%d] collision detected, can not do REAGl/-D\n", upd_desc_list->upd_data.update_marker);
		return 0;
	}

	/* for REAGL/-D Processing */
	if ((acd_version == WFM_ACD_VER_REAGL)
		|| (acd_version == WFM_ACD_VER_REAGLD)
		|| (acd_version == WFM_ACD_VER_ECLIPSE)) {
		/* get algo parameters SFT */
		ret = fetch_epdc_adc_data(fb_data, wv_mode, temp_index, adth_addr);
		if (ret) {
			dev_err(fb_data->dev, "Algorithm data parser error.\n");
			return ret;
		}
		proc_data->reagl_en = 1;
		proc_data->reagl_d_en = (acd_version == WFM_ACD_VER_REAGLD) ? 1 : 0;
		dev_info(fb_data->dev, "%s: %d - ACD data SFT:%d ASV:%d\n", __func__, __LINE__, proc_data->reagl_sft, proc_data->reagl_asv);
		/* This is a blocking call, so upon return PxP tx should be done */
		mutex_lock(&fb_data->pxp_mutex);
		ret = pxp_wfe_b_process_update(fb_data, update_region);
		if (ret) {
			dev_err(fb_data->dev, "Unable to submit PxP update task.\n");
			mutex_unlock(&fb_data->pxp_mutex);
			return ret;
		}
		mutex_unlock(&fb_data->pxp_mutex);


		/* This is a blocking call, so upon return PxP tx should be done */
		mutex_lock(&fb_data->pxp_mutex);
		ret = pxp_complete_update(fb_data, &hist_stat);

		if (ret) {
			dev_err(fb_data->dev, "Unable to complete PxP update task: reagl/-d process\n");
			mutex_unlock(&fb_data->pxp_mutex);
			return ret;
		}
		mutex_unlock(&fb_data->pxp_mutex);

	}

	return 0;
}

static int epdc_process_update(struct update_data_list *upd_data_list,
				   struct mxc_epdc_fb_data *fb_data)
{
	struct mxcfb_rect *src_upd_region; /* Region of src buffer for update */
	struct mxcfb_rect pxp_upd_region;
	u32 src_width, src_height;
	u32 offset_from_4, bytes_per_pixel;
	u32 post_rotation_xcoord, post_rotation_ycoord, width_pxp_blocks;
	u32 pxp_input_offs, pxp_output_offs, pxp_output_shift;
	u32 hist_stat = 0;
	int width_unaligned, height_unaligned;
	bool input_unaligned = false;
	bool line_overflow = false;
	int pix_per_line_added;
	bool use_temp_buf = false;
	struct mxcfb_rect temp_buf_upd_region;
	struct update_desc_list *upd_desc_list = upd_data_list->update_desc;

	int ret;

	ret = epdc_powerup(fb_data);
	if (ret)
		return ret;

	/*
	 * Gotta do a whole bunch of buffer ptr manipulation to
	 * work around HW restrictions for PxP & EPDC
	 * Note: Applies to pre-2.0 versions of EPDC/PxP
	 */

	/*
	 * Are we using FB or an alternate (overlay)
	 * buffer for source of update?
	 */
	if (upd_desc_list->upd_data.flags & EPDC_FLAG_USE_ALT_BUFFER) {
		src_width = upd_desc_list->upd_data.alt_buffer_data.width;
		src_height = upd_desc_list->upd_data.alt_buffer_data.height;
		src_upd_region = &upd_desc_list->upd_data.alt_buffer_data.alt_update_region;
	} else {
		src_width = fb_data->epdc_fb_var.xres_virtual;
		src_height = fb_data->epdc_fb_var.yres;
		src_upd_region = &upd_desc_list->upd_data.update_region;
	}

	bytes_per_pixel = fb_data->epdc_fb_var.bits_per_pixel/8;

	/*
	 * SW workaround for PxP limitation (for pre-v2.0 HW)
	 *
	 * There are 3 cases where we cannot process the update data
	 * directly from the input buffer:
	 *
	 * 1) PxP must process 8x8 pixel blocks, and all pixels in each block
	 * are considered for auto-waveform mode selection. If the
	 * update region is not 8x8 aligned, additional unwanted pixels
	 * will be considered in auto-waveform mode selection.
	 *
	 * 2) PxP input must be 32-bit aligned, so any update
	 * address not 32-bit aligned must be shifted to meet the
	 * 32-bit alignment.  The PxP will thus end up processing pixels
	 * outside of the update region to satisfy this alignment restriction,
	 * which can affect auto-waveform mode selection.
	 *
	 * 3) If input fails 32-bit alignment, and the resulting expansion
	 * of the processed region would add at least 8 pixels more per
	 * line than the original update line width, the EPDC would
	 * cause screen artifacts by incorrectly handling the 8+ pixels
	 * at the end of each line.
	 *
	 * Workaround is to copy from source buffer into a temporary
	 * buffer, which we pad with zeros to match the 8x8 alignment
	 * requirement. This temp buffer becomes the input to the PxP.
	 */
	width_unaligned = src_upd_region->width & 0x7;
	height_unaligned = src_upd_region->height & 0x7;

	offset_from_4 = src_upd_region->left & 0x3;
	input_unaligned = ((offset_from_4 * bytes_per_pixel % 4) != 0) ?
				true : false;

	pix_per_line_added = (offset_from_4 * bytes_per_pixel % 4)
					/ bytes_per_pixel;
	if ((((fb_data->epdc_fb_var.rotate == FB_ROTATE_UR) ||
		fb_data->epdc_fb_var.rotate == FB_ROTATE_UD)) &&
		(ALIGN(src_upd_region->width, 8) <
			ALIGN(src_upd_region->width + pix_per_line_added, 8)))
		line_overflow = true;

	/* Grab pxp_mutex here so that we protect access
	 * to copybuf in addition to the PxP structures */
	mutex_lock(&fb_data->pxp_mutex);

	if (((((width_unaligned || height_unaligned || input_unaligned) &&
		(upd_desc_list->upd_data.waveform_mode == WAVEFORM_MODE_AUTO))
		|| line_overflow) && (fb_data->rev < 20)) ||
		fb_data->restrict_width) {
		dev_dbg(fb_data->dev, "Copying update before processing.\n");

		/* Update to reflect what the new source buffer will be */
		src_width = ALIGN(src_upd_region->width, 8);
		src_height = ALIGN(src_upd_region->height, 8);

		copy_before_process(fb_data, upd_data_list);

		/*
		 * src_upd_region should now describe
		 * the new update buffer attributes.
		 */
		temp_buf_upd_region.left = 0;
		temp_buf_upd_region.top = 0;
		temp_buf_upd_region.width = src_upd_region->width;
		temp_buf_upd_region.height = src_upd_region->height;
		src_upd_region = &temp_buf_upd_region;

		use_temp_buf = true;
	}

	/*
	 * For pre-2.0 HW, input address must be 32-bit aligned
	 * Compute buffer offset to account for this PxP limitation
	 */
	offset_from_4 = src_upd_region->left & 0x3;
	input_unaligned = ((offset_from_4 * bytes_per_pixel % 4) != 0) ?
				true : false;
	if ((fb_data->rev < 20) && input_unaligned) {
		/* Leave a gap between PxP input addr and update region pixels */
		pxp_input_offs =
			(src_upd_region->top * src_width + src_upd_region->left)
			* bytes_per_pixel & 0xFFFFFFFC;
		/* Update region left changes to reflect relative position to input ptr */
		pxp_upd_region.left = (offset_from_4 * bytes_per_pixel % 4)
					/ bytes_per_pixel;
	} else {
		pxp_input_offs =
			(src_upd_region->top * src_width + src_upd_region->left)
			* bytes_per_pixel;
		pxp_upd_region.left = 0;
	}

	pxp_upd_region.top = 0;

	/*
	 * For version 2.0 and later of EPDC & PxP, if no rotation, we don't
	 * need to align width & height (rotation always requires 8-pixel
	 * width & height alignment, per PxP limitations)
	 */
	if ((fb_data->epdc_fb_var.rotate == 0) && (fb_data->rev >= 20)) {
		pxp_upd_region.width = src_upd_region->width;
		pxp_upd_region.height = src_upd_region->height;
	} else {
		/* Update region dimensions to meet 8x8 pixel requirement */
		pxp_upd_region.width = ALIGN(src_upd_region->width + pxp_upd_region.left, 8);
		pxp_upd_region.height = ALIGN(src_upd_region->height, 8);
	}

	switch (fb_data->epdc_fb_var.rotate) {
	case FB_ROTATE_UR:
	default:
		post_rotation_xcoord = pxp_upd_region.left;
		post_rotation_ycoord = pxp_upd_region.top;
		width_pxp_blocks = pxp_upd_region.width;
		break;
	case FB_ROTATE_CW:
		width_pxp_blocks = pxp_upd_region.height;
		post_rotation_xcoord = width_pxp_blocks - src_upd_region->height;
		post_rotation_ycoord = pxp_upd_region.left;
		break;
	case FB_ROTATE_UD:
		width_pxp_blocks = pxp_upd_region.width;
		post_rotation_xcoord = width_pxp_blocks - src_upd_region->width - pxp_upd_region.left;
		post_rotation_ycoord = pxp_upd_region.height - src_upd_region->height - pxp_upd_region.top;
		break;
	case FB_ROTATE_CCW:
		width_pxp_blocks = pxp_upd_region.height;
		post_rotation_xcoord = pxp_upd_region.top;
		post_rotation_ycoord = pxp_upd_region.width - src_upd_region->width - pxp_upd_region.left;
		break;
	}

	/* Update region start coord to force PxP to process full 8x8 regions */
	pxp_upd_region.top &= ~0x7;
	pxp_upd_region.left &= ~0x7;

	if (fb_data->rev < 20) {
		pxp_output_shift = ALIGN(post_rotation_xcoord, 8)
			- post_rotation_xcoord;

		pxp_output_offs = post_rotation_ycoord * width_pxp_blocks
			+ pxp_output_shift;

		upd_desc_list->epdc_offs = ALIGN(pxp_output_offs, 8);
	} else {
		pxp_output_shift = 0;
		pxp_output_offs = post_rotation_ycoord * width_pxp_blocks
			+ post_rotation_xcoord;

		upd_desc_list->epdc_offs = pxp_output_offs;
	}

	upd_desc_list->epdc_stride = width_pxp_blocks;

	/* Source address either comes from alternate buffer
	   provided in update data, or from the framebuffer. */
	if (use_temp_buf)
		sg_dma_address(&fb_data->sg[0]) =
			fb_data->phys_addr_copybuf;
	else if (upd_desc_list->upd_data.flags & EPDC_FLAG_USE_ALT_BUFFER)
		sg_dma_address(&fb_data->sg[0]) =
			upd_desc_list->upd_data.alt_buffer_data.phys_addr
				+ pxp_input_offs;
	else {
		sg_dma_address(&fb_data->sg[0]) =
			fb_data->info.fix.smem_start + fb_data->fb_offset
			+ pxp_input_offs;
		sg_set_page(&fb_data->sg[0],
			virt_to_page(fb_data->info.screen_base),
			fb_data->info.fix.smem_len,
			offset_in_page(fb_data->info.screen_base));
	}

	/* Update sg[1] to point to output of PxP proc task */
	sg_dma_address(&fb_data->sg[1]) = upd_data_list->phys_addr
						+ pxp_output_shift;
	sg_set_page(&fb_data->sg[1], virt_to_page(upd_data_list->virt_addr),
		    fb_data->max_pix_size,
		    offset_in_page(upd_data_list->virt_addr));

	/*
	 * Set PxP LUT transform type based on update flags.
	 */
	fb_data->pxp_conf.proc_data.lut_transform = 0;
	if (upd_desc_list->upd_data.flags & EPDC_FLAG_ENABLE_INVERSION)
		fb_data->pxp_conf.proc_data.lut_transform |= PXP_LUT_INVERT;
	if (upd_desc_list->upd_data.flags & EPDC_FLAG_FORCE_MONOCHROME)
		fb_data->pxp_conf.proc_data.lut_transform |=
			PXP_LUT_BLACK_WHITE;
	if ((upd_desc_list->upd_data.flags & EPDC_FLAG_USE_CMAP) || use_cmap )
		fb_data->pxp_conf.proc_data.lut_transform |=
			PXP_LUT_USE_CMAP;

	/*
	 * Toggle inversion processing if 8-bit
	 * inverted is the current pixel format.
	 */
	if (fb_data->epdc_fb_var.grayscale == GRAYSCALE_8BIT_INVERTED)
		fb_data->pxp_conf.proc_data.lut_transform ^= PXP_LUT_INVERT;

#ifdef	USE_PS_AS_OUTPUT
	/* This is a blocking call, so upon return PxP tx should be done */
	ret = pxp_legacy_process(fb_data, src_width, src_height,
		&pxp_upd_region);
	if (ret) {
		dev_err(fb_data->dev, "Unable to submit PxP update task.\n");
		mutex_unlock(&fb_data->pxp_mutex);
		return ret;
	}


	/* This is a blocking call, so upon return PxP tx should be done */
	ret = pxp_complete_update(fb_data, &hist_stat);
	if (ret) {
		dev_err(fb_data->dev, "Unable to complete PxP update task: pre_prcoess.\n");
		mutex_unlock(&fb_data->pxp_mutex);
		return ret;
	}
#endif
	pr_debug(" upd_data.dither_mode %d  \n", upd_desc_list->upd_data.dither_mode);
	fb_data->pxp_conf.proc_data.dither_mode = 0;

	/* Dithering */
	if ((EPDC_FLAG_USE_DITHERING_PASSTHROUGH < upd_desc_list->upd_data.dither_mode) &&
		(upd_desc_list->upd_data.dither_mode < EPDC_FLAG_USE_DITHERING_MAX)) {

		fb_data->pxp_conf.proc_data.dither_mode = upd_desc_list->upd_data.dither_mode;
		fb_data->pxp_conf.proc_data.quant_bit = upd_desc_list->upd_data.quant_bit;

		/* This is a blocking call, so upon return PxP tx should be done */
		ret = pxp_process_dithering(fb_data, &pxp_upd_region);
		if (ret) {
			dev_err(fb_data->dev, "Unable to submit PxP update task.\n");
			mutex_unlock(&fb_data->pxp_mutex);
			return ret;
		}


		/* This is a blocking call, so upon return PxP tx should be done */
		ret = pxp_complete_update(fb_data, &hist_stat);
		if (ret) {
			dev_err(fb_data->dev, "Unable to complete PxP update task: dithering process\n");
			mutex_unlock(&fb_data->pxp_mutex);
			return ret;
		}

	}

	mutex_unlock(&fb_data->pxp_mutex);

	/* Update waveform mode from PxP histogram results */
	if ((fb_data->rev <= 20) &&
		(upd_desc_list->upd_data.waveform_mode == WAVEFORM_MODE_AUTO)) {
		if (hist_stat & 0x1){
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_du;
		}
		else if (hist_stat & 0x2){
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_gc4;
		}
		else if (hist_stat & 0x4)
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_gc8;
		else if (hist_stat & 0x8){
#if defined(CONFIG_LAB126)
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_gc4;
#else
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_gc16;
#endif
		}
		else
			upd_desc_list->upd_data.waveform_mode =
				fb_data->wv_modes.mode_gc32;

		if ((!(update_flag_fast_mode & UPDATE_FLAGS_MODE_FAST_FLAG)) && (hist_stat & 0x0B) &&
			(src_upd_region->width > fb_data->epdc_fb_var.xres / REAGL_WIDTH_FACTOR) &&
			(src_upd_region->height > fb_data->epdc_fb_var.yres / REAGL_HEIGHT_FACTOR)) {
			upd_desc_list->upd_data.waveform_mode = WAVEFORM_MODE_GLR16;
			upd_desc_list->upd_data.update_mode = UPDATE_MODE_FULL;
		}


		dev_dbg(fb_data->dev, "hist_stat = 0x%x, new waveform = 0x%x\n",
			hist_stat, upd_desc_list->upd_data.waveform_mode);
	}

	return 0;
}

static int epdc_submit_merge(struct update_desc_list *upd_desc_list,
				struct update_desc_list *update_to_merge,
				struct mxc_epdc_fb_data *fb_data)
{
	struct mxcfb_update_data *a, *b;
	struct mxcfb_rect *arect, *brect;
	struct mxcfb_rect combine;
	bool use_flags = false;

	a = &upd_desc_list->upd_data;
	b = &update_to_merge->upd_data;
	arect = &upd_desc_list->upd_data.update_region;
	brect = &update_to_merge->upd_data.update_region;

	/* Do not merge a dry-run collision test update */
	if ((a->flags & EPDC_FLAG_TEST_COLLISION) ||
		(b->flags & EPDC_FLAG_TEST_COLLISION))
		return MERGE_BLOCK;

	/*
	 * Updates with different flags must be executed sequentially.
	 * Halt the merge process to ensure this.
	 */
	if (a->flags != b->flags) {
		/*
		 * Special exception: if update regions are identical,
		 * we may be able to merge them.
		 */
		if ((arect->left != brect->left) ||
			(arect->top != brect->top) ||
			(arect->width != brect->width) ||
			(arect->height != brect->height))
			return MERGE_BLOCK;

		use_flags = true;
	}

	if (a->update_mode != b->update_mode)
		a->update_mode = UPDATE_MODE_FULL;

	if (a->waveform_mode != b->waveform_mode)
		a->waveform_mode = WAVEFORM_MODE_AUTO;

	if (arect->left > (brect->left + brect->width) ||
		brect->left > (arect->left + arect->width) ||
		arect->top > (brect->top + brect->height) ||
		brect->top > (arect->top + arect->height))
		return MERGE_FAIL;

	combine.left = arect->left < brect->left ? arect->left : brect->left;
	combine.top = arect->top < brect->top ? arect->top : brect->top;
	combine.width = (arect->left + arect->width) >
			(brect->left + brect->width) ?
			(arect->left + arect->width - combine.left) :
			(brect->left + brect->width - combine.left);
	combine.height = (arect->top + arect->height) >
			(brect->top + brect->height) ?
			(arect->top + arect->height - combine.top) :
			(brect->top + brect->height - combine.top);

	/* Don't merge if combined width exceeds max width */
	if (fb_data->restrict_width) {
		u32 max_width = EPDC_V2_MAX_UPDATE_WIDTH;
		u32 combined_width = combine.width;
		if (fb_data->epdc_fb_var.rotate != FB_ROTATE_UR)
			max_width -= EPDC_V2_ROTATION_ALIGNMENT;
		if ((fb_data->epdc_fb_var.rotate == FB_ROTATE_CW) ||
			(fb_data->epdc_fb_var.rotate == FB_ROTATE_CCW))
			combined_width = combine.height;
		if (combined_width > max_width)
			return MERGE_FAIL;
	}

// XW: TODO - Update merging is deprecated from 7D and NXP's 6SLL codes. Double check if still needed.
//#ifdef CONFIG_LAB126
#if 0
        if (mxc_epdc_debugging)
		printk(KERN_INFO "mxc_epdc_fb: Going to merge update %d and %d. Waveforms: %d and %d\n",
				a->update_marker, b->update_marker, a->waveform_mode, b->waveform_mode);

	/* Lab126: Merge code giving priority to highest fidelity waveforms */
	if (a->waveform_mode == b->waveform_mode) {
		// Merge prefered histogram waveforms in case of AUTO
	} else if (a->waveform_mode == g_fb_data->wv_modes.mode_gc16 ||
			b->waveform_mode == g_fb_data->wv_modes.mode_gc16) {
		// First priority to GC16 updates
		a->waveform_mode = g_fb_data->wv_modes.mode_gc16;
	} else if (a->waveform_mode == g_fb_data->wv_modes.mode_gc16_fast ||
			b->waveform_mode == g_fb_data->wv_modes.mode_gc16_fast) {
		// Next priority GC16 fast
		a->waveform_mode = g_fb_data->wv_modes.mode_gc16_fast;
//RS: reagl stuff is taken care of by WFE.  Check this...
//	} else if (g_fb_data->buf_pix_fmt == EPDC_FORMAT_BUF_PIXEL_FORMAT_P5N &&
//			(a->waveform_mode == g_fb_data->wv_modes.mode_reagld ||
//			b->waveform_mode == g_fb_data->wv_modes.mode_reagld)) {
//		// Next priority to REAGLD
//		a->waveform_mode = g_fb_data->wv_modes.mode_reagld;
//	} else if (g_fb_data->buf_pix_fmt == EPDC_FORMAT_BUF_PIXEL_FORMAT_P5N &&
//			(a->waveform_mode == g_fb_data->wv_modes.mode_reagl ||
//			b->waveform_mode == g_fb_data->wv_modes.mode_reagl)) {
//		// Next priority to REAGL
//		a->waveform_mode = g_fb_data->wv_modes.mode_reagl;
	} else if (a->waveform_mode == g_fb_data->wv_modes.mode_gl16 ||
			b->waveform_mode == g_fb_data->wv_modes.mode_gl16) {
		// Next priority to GL16 updates
		a->waveform_mode = g_fb_data->wv_modes.mode_gl16;
	} else if (a->waveform_mode == g_fb_data->wv_modes.mode_gc16_fast ||
			b->waveform_mode == g_fb_data->wv_modes.mode_gc16_fast) {
		// Next priority GC16 fast
		a->waveform_mode = g_fb_data->wv_modes.mode_gc16_fast;
	} else if (a->waveform_mode == g_fb_data->wv_modes.mode_gl16_fast ||
			b->waveform_mode == g_fb_data->wv_modes.mode_gl16_fast) {
		// Next priority GL16 fast
		a->waveform_mode = g_fb_data->wv_modes.mode_gl16_fast;
	} else if (a->waveform_mode == g_fb_data->wv_modes.mode_du4 ||
			b->waveform_mode == g_fb_data->wv_modes.mode_du4) {
		// Next priority DU4
		a->waveform_mode = g_fb_data->wv_modes.mode_du4;
	} else if (a->waveform_mode == g_fb_data->wv_modes.mode_du ||
			b->waveform_mode == g_fb_data->wv_modes.mode_du) {
		// Next priority DU
		a->waveform_mode = g_fb_data->wv_modes.mode_du;
	} else if (a->waveform_mode == g_fb_data->wv_modes.mode_a2 ||
			b->waveform_mode == g_fb_data->wv_modes.mode_a2) {
		// Next priority A2
		a->waveform_mode = g_fb_data->wv_modes.mode_a2;
	} else if (a->waveform_mode == WAVEFORM_MODE_AUTO) {
		a->waveform_mode = WAVEFORM_MODE_AUTO;
	} else {
		a->waveform_mode = b->waveform_mode;
	}
//RS: double-check this
//	/* If we have a REAGL or REAGLD waveform, set the flags */
//	if (g_fb_data->buf_pix_fmt == EPDC_FORMAT_BUF_PIXEL_FORMAT_P5N &&
//			(a->waveform_mode == g_fb_data->wv_modes.mode_reagl ||
//			a->waveform_mode == g_fb_data->wv_modes.mode_reagld)) {
//		upd_desc_list->is_reagl = true;
//		upd_desc_list->wb_pause = true;
//	}

	if (mxc_epdc_debugging)
		printk(KERN_INFO "mxc_epdc_fb: Merging update %d and %d. New waveform: 0x%x (%s)\n",
				a->update_marker, b->update_marker, a->waveform_mode, wfm_name_for_mode(fb_data, a->waveform_mode));
//RS: and this
// Lab126: We want to merge prefered hist waveforms in case of collision
//	merge_hist_waveforms(a, b);

	if (a->update_mode == UPDATE_MODE_FULL || b->update_mode == UPDATE_MODE_FULL) {
		// If any of the two updates are FULL, make it a FULL update
		a->update_mode = UPDATE_MODE_FULL;
	}

#endif

	*arect = combine;

	/* Use flags of the later update */
	if (use_flags)
		a->flags = b->flags;

	/* Merge markers */
	list_splice_tail_init(&update_to_merge->upd_marker_list,
		&upd_desc_list->upd_marker_list);

	/* Merged update should take on the earliest order */
	upd_desc_list->update_order =
		(upd_desc_list->update_order > update_to_merge->update_order) ?
		upd_desc_list->update_order : update_to_merge->update_order;

	return MERGE_OK;
}

struct i2c_client *fp9929_i2c_client;

static int fp9929_write_reg(u8 reg, u8 val)
{
        int ret;

        ret = i2c_smbus_write_byte_data(fp9929_i2c_client, reg, val);
        if(ret < 0) {
                printk(KERN_ERR "cannot write vcom err=%d", ret);
        }
        return ret;
}

static int fp9929_write_vcom(u8 steps)
{
        int ret;

        ret = i2c_smbus_write_byte_data(fp9929_i2c_client, 0x2, steps);
        if(ret < 0) {
                printk(KERN_ERR "cannot write vcom err=%d", ret);
        }
        return ret;
}
//make sure fiti is on before read temperature
int fp9929_get_temperature(int line)
{
	static int sdisplay_temp = DEFAULT_TEMP;
	int ret;
	int i;
	for(i = 0; i < 3; i++) {
		ret = i2c_smbus_read_byte_data(fp9929_i2c_client, 0x00);
		if(ret > 0)
			break;
		udelay(5);
	}
	if(ret > 0) {
		sdisplay_temp = ret - 2; /*-2C offset based on lab measurement result*/
	}
#ifdef	DEBUG_DISPLAY_TEMP
	printk(KERN_DEBUG "ret=%d disp=%d line=%d i=%d\n",
	       ret, sdisplay_temp, line, i);
#endif
	return sdisplay_temp;
}

/******************************************************************
 * Halftone Pattern API start.
 *
 * Below APIs are used to apply halftone pattern to updated area.
 * Note that currently, the final pattern is not finalized yet.
 * Hence, brute-force algorithm is used here and key part of
 * the whole algorithm are splited into dedicate functions.
 * This is aimed for easy switch between different patterns and adjust parameters.
 * Before final release, there will be another CR to optimize
 * both the algorithm and the code structure as well.
 ******************************************************************/

/**
 * Algorithm to detect whether a given pixel in inside given region or not.
 * @param region The region to check whether the pixel is inside or not.
 * @param top  Top coordinate of the pixel.
 * @param left Left coordinate of the pixel.
 * @return True if pixel is inside the region.
 *         False, otherwise
 */
static inline bool halftone_is_pixel_inside_region(struct mxcfb_rect* region, uint32_t top, uint32_t left) {
	return top >= region->top && top < region->top + region->height && left >= region->left && left < region->left + region->width;
}

/**
 * Algorithm to detect whether a given pixel needs to be updated due to the pattern.
 * This API is totally depends on the halftone pattern which is not finalized.
 * Currently, use brute-force method to implement.
 * Will be further optimized after the pattern is finalized.
 * @param top  Top coordinate of the pixel.
 * @param left Left coordinate of the pixel.
 * @return True if the pixel needs to be updated due to pattern.
 *         False, otherwise
 */
static inline bool halftone_is_pixel_affected_by_pattern(uint32_t top, uint32_t left) {
	/* Currently, the pattern is a size * size black square. */
	return (top / halftone_pattern_size + left / halftone_pattern_size) & 0x1;
}

/**
 * Function to apply halftone pattern to a given buffer.
 * Due to halftone pattern is not finalized, this API is organized in a way
 * which enables easy switch and adjustment of different patterns.
 * Will be further optimized after the pattern is finalized.
 * @param update_region_virt_ptr The virtual address of the buffer.
 * @param update_region_phys_ptr The physical address of the buffer.
 * @param update_region          The region of the updated area.
 * @param update_region_stride   The stride of the buffer.
 * @param halftone_data 		 The control data of halftone pattern.
 */
static void apply_halftone(unsigned char *update_region_virt_ptr,
		dma_addr_t update_region_phys_ptr,
		struct mxcfb_rect *update_region,
		unsigned long update_region_stride,
		struct mxcfb_halftone_data *halftone_data,
		bool is_dark_mode) {

	int i = 0;
    unsigned long row, col, top, left, off_start;
    unsigned char *src_start;
    int pattern_color = is_dark_mode ? 0xff : 0x00;

    src_start = update_region_virt_ptr;

    for (row = 0; row < update_region->height; row++) {
		off_start = row * update_region_stride;
		top = update_region->top + row;
        for (col = 0; col < update_region->width; col++) {
        	left = update_region->left + col;
        	if (!halftone_is_pixel_inside_region(halftone_data->region, top, left) &&
        		!halftone_is_pixel_inside_region(halftone_data->region + 1, top, left) &&
				halftone_is_pixel_affected_by_pattern(top, left))
        	{
				update_region_virt_ptr[off_start + col] = pattern_color;
        	}
        }
    }

	flush_cache_all();
	outer_flush_range(update_region_phys_ptr, update_region_phys_ptr +
		update_region->height * update_region_stride);
}

static void epdc_submit_work_func(struct work_struct *work)
{
	int temp_index;
	struct update_data_list *next_update, *temp_update;
	struct update_desc_list *next_desc, *temp_desc;
	struct update_marker_data *next_marker, *temp_marker;
	struct mxc_epdc_fb_data *fb_data =
		container_of(work, struct mxc_epdc_fb_data, epdc_submit_work);
	struct pxp_config_data *pxp_conf = &fb_data->pxp_conf;
	struct pxp_proc_data *proc_data = &pxp_conf->proc_data;
	struct update_data_list *upd_data_list = NULL;
	struct mxcfb_rect adj_update_region, *upd_region;
	bool end_merge = false;
	bool is_transform;
	u32 update_addr;
	int *err_dist;
	int ret;
	int i = 0;

	/* Protect access to buffer queues and to update HW */
	mutex_lock(&fb_data->queue_mutex);
	if (READ_ONCE(fb_data->stopping)) {
		mutex_unlock(&fb_data->queue_mutex);
		return;
	}

	/*
	 * Are any of our collision updates able to go now?
	 * Go through all updates in the collision list and check to see
	 * if the collision mask has been fully cleared
	 */
	list_for_each_entry_safe(next_update, temp_update,
				&fb_data->upd_buf_collision_list, list) {

		if (next_update->collision_mask != 0)
			continue;

		dev_dbg(fb_data->dev, "A collision update is ready to go!\n");

		/* Force waveform mode to auto for resubmitted collisions */
		next_update->update_desc->upd_data.waveform_mode =
			WAVEFORM_MODE_AUTO;

		/*
		 * We have a collision cleared, so select it for resubmission.
		 * If an update is already selected, attempt to merge.
		 */
		if (!upd_data_list) {
			upd_data_list = next_update;
			list_del_init(&next_update->list);
			if (fb_data->upd_scheme == UPDATE_SCHEME_QUEUE)
				/* If not merging, we have our update */
				break;
		} else {
			switch (epdc_submit_merge(upd_data_list->update_desc,
						next_update->update_desc,
						fb_data)) {
			case MERGE_OK:
				dev_dbg(fb_data->dev,
					"Update merged [collision]\n");
				list_del_init(&next_update->update_desc->list);
				kfree(next_update->update_desc);
				next_update->update_desc = NULL;
				list_del_init(&next_update->list);
				/* Add to free buffer list */
				list_add_tail(&next_update->list,
					 &fb_data->upd_buf_free_list);
				break;
			case MERGE_FAIL:
				dev_dbg(fb_data->dev,
					"Update not merged [collision]\n");
				break;
			case MERGE_BLOCK:
				dev_dbg(fb_data->dev,
					"Merge blocked [collision]\n");
				end_merge = true;
				break;
			}

			if (end_merge) {
				end_merge = false;
				break;
			}
		}
	}

	/*
	 * Skip pending update list only if we found a collision
	 * update and we are not merging
	 */
	if (!((fb_data->upd_scheme == UPDATE_SCHEME_QUEUE) &&
		upd_data_list)) {
		/*
		 * If we didn't find a collision update ready to go, we
		 * need to get a free buffer and match it to a pending update.
		 */

		/*
		 * Can't proceed if there are no free buffers (and we don't
		 * already have a collision update selected)
		*/
		if (!upd_data_list &&
			list_empty(&fb_data->upd_buf_free_list)) {
			mutex_unlock(&fb_data->queue_mutex);
			return;
		}

		list_for_each_entry_safe(next_desc, temp_desc,
				&fb_data->upd_pending_list, list) {

			dev_dbg(fb_data->dev, "Found a pending update!\n");

			if (!upd_data_list) {
				if (list_empty(&fb_data->upd_buf_free_list))
					break;
				upd_data_list =
					list_entry(fb_data->upd_buf_free_list.next,
						struct update_data_list, list);
				list_del_init(&upd_data_list->list);
				upd_data_list->update_desc = next_desc;
				list_del_init(&next_desc->list);
				if (fb_data->upd_scheme == UPDATE_SCHEME_QUEUE)
					/* If not merging, we have an update */
					break;
			} else {
				switch (epdc_submit_merge(upd_data_list->update_desc,
						next_desc, fb_data)) {
				case MERGE_OK:
					dev_dbg(fb_data->dev,
						"Update merged [queue]\n");
					list_del_init(&next_desc->list);
					kfree(next_desc);
					break;
				case MERGE_FAIL:
					dev_dbg(fb_data->dev,
						"Update not merged [queue]\n");
					break;
				case MERGE_BLOCK:
					dev_dbg(fb_data->dev,
						"Merge blocked [collision]\n");
					end_merge = true;
					break;
				}

				if (end_merge)
					break;
			}
		}
	}

	/* Is update list empty? */
	if (!upd_data_list) {
		mutex_unlock(&fb_data->queue_mutex);
		return;
	}

	/*
	 * If no processing required, skip update processing
	 * No processing means:
	 *   - FB unrotated
	 *   - FB pixel format = 8-bit grayscale
	 *   - No look-up transformations (inversion, posterization, etc.)
	 *   - No scaling/flip
	 */
	is_transform =(((upd_data_list->update_desc->upd_data.flags &
		(EPDC_FLAG_ENABLE_INVERSION | EPDC_FLAG_USE_DITHERING_Y1 |
		EPDC_FLAG_USE_DITHERING_Y4 | EPDC_FLAG_FORCE_MONOCHROME |
		EPDC_FLAG_USE_CMAP)) || use_cmap) && (proc_data->scaling == 0) &&
		(proc_data->hflip == 0) && (proc_data->vflip == 0)) ?
		true : false;


#ifdef CONFIG_LAB126
	display_temp_c = fp9929_get_temperature(__LINE__);
#endif


	/*XXX if we use external mode, we should first use pxp
	 * to update upd buffer data to working buffer first.
	 */
	if ((fb_data->epdc_fb_var.rotate == FB_ROTATE_UR) &&
		(fb_data->epdc_fb_var.grayscale == GRAYSCALE_8BIT) &&
		!is_transform && (proc_data->dither_mode == 0) &&
		!(upd_data_list->update_desc->upd_data.flags &
		EPDC_FLAG_USE_ALT_BUFFER) &&
		!fb_data->restrict_width && !halftone_needed) {

		ret = epdc_powerup(fb_data);
		if (ret)
			goto out_error;

		/*
		 * Set update buffer pointer to the start of
		 * the update region in the frame buffer.
		 */
		upd_region = &upd_data_list->update_desc->upd_data.update_region;
		update_addr = fb_data->info.fix.smem_start +
			((upd_region->top * fb_data->info.var.xres_virtual) +
			upd_region->left) * fb_data->info.var.bits_per_pixel/8;
		upd_data_list->update_desc->epdc_stride =
					fb_data->info.var.xres_virtual *
					fb_data->info.var.bits_per_pixel/8;
	} else {
		/* Select from PxP output buffers */
		upd_data_list->phys_addr =
			fb_data->phys_addr_updbuf[fb_data->upd_buffer_num];
		upd_data_list->virt_addr =
			fb_data->virt_addr_updbuf[fb_data->upd_buffer_num];
		fb_data->upd_buffer_num++;
		if (fb_data->upd_buffer_num > fb_data->max_num_buffers-1)
			fb_data->upd_buffer_num = 0;

		/* Release buffer queues */
		mutex_unlock(&fb_data->queue_mutex);

		/* Perform PXP processing - EPDC power will also be enabled */
		ret = epdc_process_update(upd_data_list, fb_data);
		if (ret) {
			dev_dbg(fb_data->dev, "PXP processing error.\n");
			/* Protect access to buffer queues and to update HW */
			mutex_lock(&fb_data->queue_mutex);
			if (READ_ONCE(fb_data->stopping))
				goto out_stopping;
			epdc_discard_update(fb_data, upd_data_list, ret);
			/* Release buffer queues */
			mutex_unlock(&fb_data->queue_mutex);
			return;
		}

		/* Protect access to buffer queues and to update HW */
		mutex_lock(&fb_data->queue_mutex);
		if (READ_ONCE(fb_data->stopping))
			goto out_stopping;

		update_addr = upd_data_list->phys_addr
				+ upd_data_list->update_desc->epdc_offs;
	}

	/* Get rotation-adjusted coordinates */
	adjust_coordinates(fb_data->epdc_fb_var.xres,
		fb_data->epdc_fb_var.yres, fb_data->epdc_fb_var.rotate,
		&upd_data_list->update_desc->upd_data.update_region,
		&adj_update_region);

	/*
	 * Is the working buffer idle?
	 * If the working buffer is busy, we must wait for the resource
	 * to become free. The IST will signal this event.
	 */
	if (fb_data->cur_update != NULL) {
		dev_dbg(fb_data->dev, "working buf busy!\n");

		/* Initialize event signalling an update resource is free */
		init_completion(&fb_data->update_res_free);

		fb_data->waiting_for_wb = true;

		/* Leave spinlock while waiting for WB to complete */
		mutex_unlock(&fb_data->queue_mutex);
		wait_for_completion(&fb_data->update_res_free);
		mutex_lock(&fb_data->queue_mutex);
		if (READ_ONCE(fb_data->stopping))
			goto out_stopping;
	}

	/*
	 * Dithering Processing (Version 1.0 - for i.MX508 and i.MX6SL)
	 */
	if (upd_data_list->update_desc->upd_data.flags &
	    EPDC_FLAG_USE_DITHERING_Y1) {

		err_dist = kzalloc((fb_data->info.var.xres_virtual + 3) * 3
				* sizeof(int), GFP_KERNEL);

		/* Dithering Y8 -> Y1 */
		do_dithering_processing_Y1_v1_0(
				(uint8_t *)(upd_data_list->virt_addr +
				upd_data_list->update_desc->epdc_offs),
				upd_data_list->phys_addr +
				upd_data_list->update_desc->epdc_offs,
				&adj_update_region,
				(fb_data->rev < 20) ?
				ALIGN(adj_update_region.width, 8) :
				adj_update_region.width,
				err_dist);

		kfree(err_dist);
	} else if (upd_data_list->update_desc->upd_data.flags &
		EPDC_FLAG_USE_DITHERING_Y4) {

		err_dist = kzalloc((fb_data->info.var.xres_virtual + 3) * 3
				* sizeof(int), GFP_KERNEL);

		/* Dithering Y8 -> Y1 */
		do_dithering_processing_Y4_v1_0(
				(uint8_t *)(upd_data_list->virt_addr +
				upd_data_list->update_desc->epdc_offs),
				upd_data_list->phys_addr +
				upd_data_list->update_desc->epdc_offs,
				&adj_update_region,
				(fb_data->rev < 20) ?
				ALIGN(adj_update_region.width, 8) :
				adj_update_region.width,
				err_dist);

		kfree(err_dist);
	}

	/*
	 * Halftone Pattern Processing
	 */
	// If alter buffer is used, it is meant to clear screen tp full white,
	// Hence skip applying lightbox
	if (halftone_needed && halftone_data.halftone_mode > 0 &&
		!(upd_data_list->update_desc->upd_data.flags & EPDC_FLAG_USE_ALT_BUFFER)) {
		struct mxcfb_halftone_data adj_halftone_data;
		memcpy(&adj_halftone_data, &halftone_data, sizeof(struct mxcfb_halftone_data));

		/* At this moment, the buffer is already rotated. */
		/* Hence, rotate halftone pattern area. */
		for (i = 0; i < MAX_HALFTONE_REGION; ++i) {
			adjust_coordinates(fb_data->epdc_fb_var.xres,
				fb_data->epdc_fb_var.yres, fb_data->epdc_fb_var.rotate,
				halftone_data.region + i,
				adj_halftone_data.region + i);
		}

		apply_halftone((uint8_t *)(upd_data_list->virt_addr +
			upd_data_list->update_desc->epdc_offs),
			upd_data_list->phys_addr + upd_data_list->update_desc->epdc_offs,
			&adj_update_region,
			upd_data_list->update_desc->epdc_stride,
			&adj_halftone_data,
			fb_data->epdc_fb_var.grayscale == GRAYSCALE_8BIT_INVERTED);
		}

	/*
	 * If there are no LUTs available,
	 * then we must wait for the resource to become free.
	 * The ISR will signal this event.
	 */
	{
		bool luts_available;

		luts_available = fb_data->epdc_wb_mode ? epdc_any_luts_real_available() :
							 epdc_any_luts_available();
		if (!luts_available) {
			dev_dbg(fb_data->dev, "no luts available!\n");

			/* Initialize event signalling an update resource is free */
			init_completion(&fb_data->update_res_free);

			fb_data->waiting_for_lut = true;

			/* Leave spinlock while waiting for LUT to free up */
			mutex_unlock(&fb_data->queue_mutex);
			wait_for_completion(&fb_data->update_res_free);
			mutex_lock(&fb_data->queue_mutex);
			if (READ_ONCE(fb_data->stopping))
				goto out_stopping;
		}
	}

	ret = epdc_choose_next_lut(fb_data, &upd_data_list->lut_num);
	if (ret < 0)
		goto out_error;
	/*
	 * If LUT15 is in use (for pre-EPDC v2.0 hardware):
	 *   - Wait for LUT15 to complete is if TCE underrun prevent is enabled
	 *   - If we go ahead with update, sync update submission with EOF
	 */
	if (ret && fb_data->tce_prevent && (fb_data->rev < 20)) {
		dev_dbg(fb_data->dev, "Waiting for LUT15\n");

		/* Initialize event signalling that lut15 is free */
		init_completion(&fb_data->lut15_free);

		fb_data->waiting_for_lut15 = true;

		/* Leave spinlock while waiting for LUT to free up */
		mutex_unlock(&fb_data->queue_mutex);
		wait_for_completion(&fb_data->lut15_free);
		mutex_lock(&fb_data->queue_mutex);
		if (READ_ONCE(fb_data->stopping))
			goto out_stopping;

		ret = epdc_choose_next_lut(fb_data, &upd_data_list->lut_num);
		if (ret < 0)
			goto out_error;
	} else if (ret && (fb_data->rev < 20)) {
		/* Synchronize update submission time to reduce
		   chances of TCE underrun */
		init_completion(&fb_data->eof_event);

		epdc_eof_intr(true);

		/* Leave spinlock while waiting for EOF event */
		mutex_unlock(&fb_data->queue_mutex);
		ret = wait_for_completion_timeout(&fb_data->eof_event,
			msecs_to_jiffies(1000));
		mutex_lock(&fb_data->queue_mutex);
		if (READ_ONCE(fb_data->stopping))
			goto out_stopping;
		if (!ret) {
			dev_err(fb_data->dev, "Missed EOF event!\n");
			epdc_eof_intr(false);
		}
		udelay(fb_data->eof_sync_period);

	}

	/* Publish the owner only after working buffer processing succeeds. */
	fb_data->luts_complete_wb = 0;
	if (fb_data->epdc_wb_mode) {
		ret = epdc_working_buffer_update(fb_data, upd_data_list,
				&adj_update_region);
		if (ret)
			goto out_error;
	}

	/* LUTs are available, so we get one here */
	fb_data->cur_update = upd_data_list;


	/* If we are just testing for collision, we don't assign a LUT,
	 * so we don't need to update LUT-related resources. */
	if (!(upd_data_list->update_desc->upd_data.flags
		& EPDC_FLAG_TEST_COLLISION)) {
		/* Associate LUT with update marker */
		list_for_each_entry_safe(next_marker, temp_marker,
			&upd_data_list->update_desc->upd_marker_list, upd_list)
			next_marker->lut_num = fb_data->cur_update->lut_num;

		/* Mark LUT with order */
		fb_data->lut_update_order[upd_data_list->lut_num] =
			upd_data_list->update_desc->update_order;

		epdc_lut_complete_intr(fb_data->rev, upd_data_list->lut_num,
					true);
	}

	/* Enable Collision and WB complete IRQs */
	epdc_working_buf_intr(true);


	/* Program EPDC update to process buffer */
	if (upd_data_list->update_desc->upd_data.temp != TEMP_USE_AMBIENT) {
		temp_index = mxc_epdc_fb_get_temp_index(fb_data,
			upd_data_list->update_desc->upd_data.temp);
		epdc_set_temp(temp_index);
	} else
		epdc_set_temp(fb_data->temp_index);

	epdc_set_update_addr(update_addr);
	epdc_set_update_coord(adj_update_region.left, adj_update_region.top);
	epdc_set_update_dimensions(adj_update_region.width,
				   adj_update_region.height);
	if (fb_data->rev > 20)
		epdc_set_update_stride(upd_data_list->update_desc->epdc_stride);
	if (fb_data->wv_modes_update &&
		(upd_data_list->update_desc->upd_data.waveform_mode
			== WAVEFORM_MODE_AUTO)) {
		epdc_set_update_waveform(&fb_data->wv_modes);
		fb_data->wv_modes_update = false;
	}

#ifdef CONFIG_LAB126
	if (mxc_epdc_debugging) {
		int temp;
		printk(KERN_INFO "mxc_epdc_fb: [%d] Sending update. waveform:0x%x (%s) mode:0x%x update region top=%d, left=%d, width=%d, height=%d\n",
				fb_data->cur_update->update_desc->upd_data.update_marker,
				upd_data_list->update_desc->upd_data.waveform_mode,
				wfm_name_for_mode(fb_data, upd_data_list->update_desc->upd_data.waveform_mode),
				upd_data_list->update_desc->upd_data.update_mode,
				upd_data_list->update_desc->upd_data.update_region.top,
				upd_data_list->update_desc->upd_data.update_region.left,
				upd_data_list->update_desc->upd_data.update_region.width,
				upd_data_list->update_desc->upd_data.update_region.height);

		if (upd_data_list->update_desc->upd_data.temp == TEMP_USE_AUTO)
			temp = display_temp_c;
		else if (upd_data_list->update_desc->upd_data.temp != TEMP_USE_AMBIENT)
			temp = upd_data_list->update_desc->upd_data.temp;
		else
			temp = DEFAULT_TEMP;

		/* Overrided by user setting via temp_override*/
		if (fb_data->temp_override != TEMP_USE_AMBIENT)
			temp = fb_data->temp_override;

		printk(KERN_INFO "mxc_epdc_fb: [%d] Sending update in LUT: %d __ Temperature : %d\n",
				fb_data->cur_update->update_desc->upd_data.update_marker, fb_data->cur_update->lut_num, temp);
	}
	dev_dbg(fb_data->dev, "Sending update on LUT: %d\n", upd_data_list->lut_num);
#endif
	dev_dbg(fb_data->dev,"%s:coord left=%d,top=%d,width=%d,height=%d\n",__func__,
		adj_update_region.left, adj_update_region.top,adj_update_region.width,adj_update_region.height);
	epdc_submit_update(upd_data_list->lut_num,
			   upd_data_list->update_desc->upd_data.waveform_mode,
			   upd_data_list->update_desc->upd_data.update_mode,
			   (upd_data_list->update_desc->upd_data.flags
				& EPDC_FLAG_TEST_COLLISION) ? true : false,
			   false, 0);

	/* Release buffer queues */
	mutex_unlock(&fb_data->queue_mutex);
	return;

out_error:
	epdc_discard_update(fb_data, upd_data_list, ret);
	mutex_unlock(&fb_data->queue_mutex);
	return;

out_stopping:
	fb_data->waiting_for_wb = false;
	fb_data->waiting_for_lut = false;
	fb_data->waiting_for_lut15 = false;
	epdc_discard_update(fb_data, upd_data_list, -ENXIO);
	mutex_unlock(&fb_data->queue_mutex);
}

#ifdef CONFIG_LAB126
static void convert_gc16_to_gl16(__u32 *waveform_mode)
{
	if (*waveform_mode == WAVEFORM_MODE_GC16_FAST)
		*waveform_mode = WAVEFORM_MODE_GL16_FAST;
	else if (*waveform_mode == WAVEFORM_MODE_GC16)
		*waveform_mode = WAVEFORM_MODE_GL16;
}

#if defined(EINK_NIGHTMODE)
static void epdc_xon_done_work_func(struct work_struct *work)
{
	struct mxc_epdc_fb_data *fb_data =
		container_of(work, struct mxc_epdc_fb_data,
			epdc_xon_done_work.work);

	mutex_lock(&fb_data->power_mutex);
	/* A prior run can wait here while powerup starts a new discharge delay. */
	if (fb_data->power_state != POWER_STATE_ON &&
	    !delayed_work_pending(&fb_data->epdc_xon_done_work)) {
	   gpiod_set_raw_value(fb_data->xon_gpio, 0);
	   dev_dbg(fb_data->dev,"%s: pull down xon gpio from work power_state = %d\n",__func__, fb_data->power_state);
	}
	mutex_unlock(&fb_data->power_mutex);
}

#endif

static enum hrtimer_restart vcom_timer_func(struct hrtimer *timer)
{
	struct mxc_epdc_fb_data *fb_data =
		container_of(timer, struct mxc_epdc_fb_data,
			vcom_timer);
	if (READ_ONCE(fb_data->power_state) == POWER_STATE_ON)
		gpiod_set_raw_value(fb_data->vcom_gpio, 1);
	return HRTIMER_NORESTART;
}
#endif

#if defined(FIX_CURRENT_RESAMPLE)
#include <linux/cpufreq.h>
#define ONE_GRAY_LEVEL 15  /* in 8-bit framebuffer unit */
#define TRANSITION_THRESHOLD 49  /* 35% -> 49% */
#define STRENGTH_THREASHOLD 10   /* 10% */
#define SCAN_LINE_TOTAL 10 /* total number of line to be scanned; evenly divided in update region, scanline is one less */
#define SCAN_LINE_THRESHOLD 4 /* pass or fail threshold */
#define SCALED_FACTOR 375 /* 0.375 */
static int mxc_epdc_pixel_pre_process(struct mxcfb_update_data *upd_data, struct mxc_epdc_fb_data *fb_data)
{
	int ret;
	unsigned char *pixel_start, pixel0,pixel1;
	uint32_t top, left,width, height, stride;
	uint32_t row,col, scan_stride,norm_length;
	uint32_t transition[32], transition_total, strength,scan_line;
	uint32_t resample, count, bitmask,rescale_ratio;
	uint32_t s_avg, n_avg,avg;
	uint32_t temp_n = 1, temp_d = 1, temp_adjust = 0;
	uint32_t scaled_width, scaled_height;

	ret = epdc_powerup(fb_data);
	if (ret)
		return ret;

	if (fb_data->sw_algo.scan_lines == 0)
		return 0;

	dev_dbg(fb_data->dev,"%s: enter\n",__func__);

	top = upd_data->update_region.top;
	left = upd_data->update_region.left;
	width = upd_data->update_region.width;
	height = upd_data->update_region.height;
	stride = fb_data->info.var.xres_virtual;
	if (fb_data->info.var.rotate & 1) {
		row = width;
		norm_length = height;
	}
	else {
		row = height;
		norm_length = width;
	}
	scan_stride = ((row/fb_data->sw_algo.scan_lines) & (-2) ) + 1; /* make it a odd number to alternate even/odd line */
	if (scan_stride < fb_data->sw_algo.scan_lines)  /* skip short regions */
		return 0;

	if ( ( (width <<1) < fb_data->info.var.xres) && ( (height<<1) < fb_data->info.var.yres))
		return 0;

	strength = 0;
	if (fb_data->info.var.rotate & 1) { /* landscape mode */
		for (col=0,scan_line=0;col<(width-scan_stride);col+=scan_stride,scan_line++) { /* skip the first line on the screen */
			transition[scan_line] = 0;
			pixel_start = fb_data->virt_start + top*stride + left + col;
			for (row=0;row<height;row+=2)
			{
				uint32_t diff, tran;
				pixel0 = pixel_start[row*stride];
				pixel1 = pixel_start[(row+1)*stride];
				diff = abs((int32_t)pixel0 - (uint32_t)pixel1);
				strength+= diff;
				tran = diff > ONE_GRAY_LEVEL ? 1:0;
				transition[scan_line] += tran;
			}
			dev_dbg(fb_data->dev,"landscape transition[%d]=%d strength=%d\n",scan_line,transition[scan_line],strength);
		}
	}
	else {  /* portrait mode */
#if defined(CONFIG_KERNEL_MODE_NEON)
		if (width < 32*2) /* NEON works on 32 pixels in one shot, it's ok to skip lines less than 64 pixels wide */
			return 0;
		kernel_neon_begin();
		for (row=scan_stride,scan_line=0;row<height;row+=scan_stride,scan_line++) { /* skip the first line on the screen */
			transition[scan_line] = 0;
			pixel_start = fb_data->virt_start + (top+row)*stride + left;
			do_pixel_line((void*)pixel_start, &strength,&transition[scan_line], width );
			dev_dbg(fb_data->dev,"portrait transition neon [%d]=%d strength=%d\n",scan_line,transition[scan_line],strength);
		}
		kernel_neon_end();
#else
		for (row=scan_stride,scan_line=0;row<height;row+=scan_stride,scan_line++) { /* skip the first line on the screen */
			transition[scan_line] = 0;
			pixel_start = fb_data->virt_start + (top+row)*stride + left;
			for (col=0;col<width;col+=2)
			{
				uint32_t diff, tran;
				pixel0 = pixel_start[col];
				pixel1 = pixel_start[col+1];
				diff = abs((int32_t)pixel0 - (int32_t)pixel1);
				strength+= diff;
				tran = diff > ONE_GRAY_LEVEL ? 1:0;
				transition[scan_line] += tran;
			}
			dev_dbg(fb_data->dev,"portrait transition[%d]=%d strength=%d\n",scan_line,transition[scan_line],strength);
		}
#endif
	}

	transition_total = 0;
	count=0;bitmask=0;
	for (row=0;row<scan_line;row++) {
		if  ( (transition[row]*100) >=  (fb_data->sw_algo.pixel_thres*norm_length) ) {
			/* normalize to 50 in [0 15 0 15 ......] pattern */
			bitmask+= 1<<row;
			count++;
		}
		transition_total += transition[row];
	}

	resample = 0;
	/* for low temperature, scale dowm pixel strength and count threshold  */
	if ( (g_fb_data->temp_index<=5)  /*|| (fb_data->info.var.rotate & 1)*/) /* kind of hacky, but the book is bad */
	{
		temp_n = 3;
		temp_d = 4;
		temp_adjust=2;
	}
	if (count>=(fb_data->sw_algo.count_thres-temp_adjust))
		resample = 1;
	else if (count> (fb_data->sw_algo.count_thres/2)) {
		col = 0b11;/* check if there is any 2 sequential lines */
		for (row=0;row<fb_data->sw_algo.scan_lines -1;row++) {
			if (( (bitmask & col) >> row) == 0b11){
				resample =1;
				break;
			}
			col <<=1;
		}
	}
	else if ( (strength*100) >= ((fb_data->sw_algo.str_thres*norm_length*scan_line*255*temp_n)/temp_d) )
		/* normalize to 50 in [0 255 0 255 ......] pattern */
		resample = 1;

	/* let's work out a resize factor */
	if (resample) {
		/* average strength and transition_total */
		s_avg = (500*strength) /255 /scan_line/norm_length;
		if (s_avg>100)
			s_avg = 100;

		n_avg = transition_total*100/scan_line/norm_length;;
		dev_dbg(fb_data->dev,"%s: score n_avg= %d s_avg=%d\n",__func__,n_avg,s_avg);
		avg = (s_avg + n_avg) * fb_data->sw_algo.scaled_factor; /* ??? normalized to [0 50] */
		if (avg > 50*1000)
			avg = 50*1000;
		rescale_ratio = 100 - avg/1000;
		dev_dbg(fb_data->dev,"%s: resacle_ratio = %d\n",__func__,rescale_ratio);

		if (rescale_ratio >= 100)
			return 0;

		if (fb_data->sw_algo.scaled_width == 0 && fb_data->sw_algo.scaled_height == 0 ) {
			if (rescale_ratio >60) {
				scaled_width = (fb_data->info.var.xres_virtual * rescale_ratio /100 ) & ((uint32_t) -2);
				scaled_height = (height *rescale_ratio /100 ) & ((uint32_t) -2);
			}
			else {
				scaled_width = fb_data->info.var.xres_virtual >> 1;
				scaled_height = height  >> 1;
			}
		}
		else {
			scaled_width = fb_data->sw_algo.scaled_width;
			scaled_height = fb_data->sw_algo.scaled_height;
		}
	}

	dev_dbg(fb_data->dev,"%s: scan_stride =%d  strength=%d transition=%d count=%d bitmask=0x%x\n",__func__,
		scan_stride,strength, transition_total, count,bitmask);
	if ( (upd_data->waveform_mode== WAVEFORM_MODE_DU) || (upd_data->waveform_mode == WAVEFORM_MODE_A2)) {
		if ( (rescale_ratio > 60) && (g_fb_data->temp_index > 5))
			return 0; /* when in du/a2 mode, only catch the most serious offensive */
	}
	if (g_fb_data->temp_index <= 5)  /* for low temperature, scale dowm more because longer update time */
	{
		scaled_width  /= 2; scaled_width  &= ((uint32_t) -2);
		scaled_height /= 2; scaled_height &= ((uint32_t) -2);
	}
	if (resample && (scaled_width!=0) && (scaled_height!=0)) {
		u32 hist_stat;
		/* down sampling */
		mutex_lock(&fb_data->pxp_mutex);
		dev_dbg(fb_data->dev, "doing down sampling stuff -> [%d %d]\n", scaled_width, scaled_height);
		ret = pxp_legacy_process_resample(upd_data,fb_data,scaled_width,scaled_height,1);
		if (ret) {
			dev_err(fb_data->dev, "Unable to submit PxP down sample task.\n");
			mutex_unlock(&fb_data->pxp_mutex);
			return ret;
		}

		/* This is a blocking call, so upon return PxP tx should be done */
		ret = pxp_complete_update(fb_data, &hist_stat);
		if (ret) {
			dev_err(fb_data->dev, "Unable to complete PxP down sample task.\n");
			mutex_unlock(&fb_data->pxp_mutex);
			return ret;
		}

		/* up sampling */
		dev_dbg(fb_data->dev, "doing up sampling stuff\n");
		ret = pxp_legacy_process_resample(upd_data,fb_data, scaled_width, scaled_height,0);
		if (ret) {
			dev_err(fb_data->dev, "Unable to submit PxP up sample task.\n");
			mutex_unlock(&fb_data->pxp_mutex);
			return ret;
		}

		/* This is a blocking call, so upon return PxP tx should be done */
		ret = pxp_complete_update(fb_data, &hist_stat);
		if (ret) {
			dev_err(fb_data->dev, "Unable to complete PxP up sample task.\n");
			mutex_unlock(&fb_data->pxp_mutex);
			return ret;
		}
		dev_dbg(fb_data->dev, "done resampling\n");
		mutex_unlock(&fb_data->pxp_mutex);

		/* debug purpose */
#if defined(show_resample)
		if (mxc_epdc_debugging) {
			char disp[32]={0};

			sprintf(disp,"count = %d",count);
			paint_string(fb_data, left+width/2,top+height/2,disp);
			sprintf(disp,"strength=%d", strength);
			paint_string(fb_data, left+width/2, top+32+height/2, disp);
			sprintf(disp,"n_avg=%d s_avg=%d", n_avg, s_avg);
			paint_string(fb_data, left+width/2, top+64+height/2, disp);
			sprintf(disp,"scale factor .%d",fb_data->sw_algo.scaled_factor);
			paint_string(fb_data, left+width/2, top+96+height/2, disp);
			sprintf(disp,"res ratio %d",rescale_ratio);
			paint_string(fb_data, left+width/2, top+128+height/2, disp);
			sprintf(disp,"res w=%d h=%d",scaled_width,scaled_height);
			paint_string(fb_data, left+width/2, top+160+height/2, disp);
		}
		printk(KERN_ERR"mxc_epdc_fb:SW mitigation count=%d strength=%d res %d %d %d\n",
			count, strength, rescale_ratio, scaled_width,scaled_height);
#endif
	}

	return 0;
}

/* Check battery and temperature
 * We only do SW mitigation with threshold 49% when
 *       ( Battery<=50% && 0=<Temperature<=15 ) or
 *       ( Battery<=20% && Temperature>15 )
 */
static int mxc_epdc_sw_mitigation_needed(struct mxc_epdc_fb_data *fb_data,
					 bool *needed)
{
	union power_supply_propval value;
	s64 temperature;
	int capacity, ret, override;

	*needed = false;
	ret = power_supply_get_property(fb_data->battery,
				       POWER_SUPPLY_PROP_CAPACITY, &value);
	if (ret)
		return ret;
	capacity = value.intval;
	if (capacity < 0 || capacity > 100)
		return -ERANGE;
	override = READ_ONCE(fb_data->temp_override);
	if (override != TEMP_USE_AMBIENT) {
		temperature = (s64)override * 10;
	} else {
		/* Battery temperature is distinct from the FP9929 panel sensor. */
		ret = power_supply_get_property(fb_data->battery,
					       POWER_SUPPLY_PROP_TEMP, &value);
		if (ret)
			return ret;
		temperature = value.intval;
	}
	*needed = (capacity <= 50 && temperature >= 0 && temperature <= 150) ||
		  (capacity <= 20 && temperature > 150);
	return 0;
}

#endif // endif FIX_CURRENT_RESAMPLE

/* cpu_boost_mutex protects the request and its bounded policy reference. */
static void mxc_epdc_cpu_boost_release(struct mxc_epdc_fb_data *fb_data)
{
	int ret;

	if (!fb_data->cpu_boost_policy)
		return;
	ret = freq_qos_remove_request(&fb_data->cpu_boost_request);
	if (ret < 0)
		dev_warn_ratelimited(fb_data->dev, "CPU hint removal failed: %d\n", ret);
	cpufreq_cpu_put(fb_data->cpu_boost_policy);
	fb_data->cpu_boost_policy = NULL;
	fb_data->cpu_boost_deadline = 0;
}

static void mxc_epdc_cpu_boost_done(struct work_struct *work)
{
	struct mxc_epdc_fb_data *fb_data = container_of(to_delayed_work(work),
		struct mxc_epdc_fb_data, cpu_boost_work);
	unsigned long now;

	mutex_lock(&fb_data->cpu_boost_mutex);
	now = jiffies;
	if (fb_data->cpu_boost_policy) {
		/* A trigger may renew the deadline while this worker waits. */
		if (time_before(now, fb_data->cpu_boost_deadline))
			mod_delayed_work(system_wq, &fb_data->cpu_boost_work,
				fb_data->cpu_boost_deadline - now);
		else
			mxc_epdc_cpu_boost_release(fb_data);
	}
	mutex_unlock(&fb_data->cpu_boost_mutex);
}

static void mxc_epdc_cpu_boost(struct mxc_epdc_fb_data *fb_data)
{
	int ret;

	mutex_lock(&fb_data->cpu_boost_mutex);
	if (!fb_data->cpu_boost_policy) {
		/* PW4 has one fixed CPU policy. Keep its reference only while active. */
		fb_data->cpu_boost_policy = cpufreq_cpu_get(0);
		if (!fb_data->cpu_boost_policy)
			goto out;
		ret = freq_qos_add_request(&fb_data->cpu_boost_policy->constraints,
			&fb_data->cpu_boost_request, FREQ_QOS_MIN,
			FREQ_QOS_MIN_DEFAULT_VALUE);
		if (ret < 0) {
			cpufreq_cpu_put(fb_data->cpu_boost_policy);
			fb_data->cpu_boost_policy = NULL;
			goto failed;
		}
	}
	ret = freq_qos_update_request(&fb_data->cpu_boost_request,
		READ_ONCE(fb_data->cpu_boost_policy->max));
	if (ret < 0) {
		mxc_epdc_cpu_boost_release(fb_data);
		goto failed;
	}
	fb_data->cpu_boost_deadline = jiffies + msecs_to_jiffies(EPDC_CPU_BOOST_MS);
	mod_delayed_work(system_wq, &fb_data->cpu_boost_work,
		msecs_to_jiffies(EPDC_CPU_BOOST_MS));
	goto out;
failed:
	dev_warn_ratelimited(fb_data->dev, "CPU frequency hint failed: %d\n", ret);
out:
	mutex_unlock(&fb_data->cpu_boost_mutex);
}

/* Update admission must be closed before suspend/removal calls this helper. */
static void mxc_epdc_cpu_boost_stop(struct mxc_epdc_fb_data *fb_data)
{
	cancel_delayed_work_sync(&fb_data->cpu_boost_work);
	mutex_lock(&fb_data->cpu_boost_mutex);
	mxc_epdc_cpu_boost_release(fb_data);
	mutex_unlock(&fb_data->cpu_boost_mutex);
}

static int mxc_epdc_fb_send_single_update(struct mxcfb_update_data *upd_data,
				   struct fb_info *info, bool initializing)
{
	struct mxc_epdc_fb_data *fb_data = info ?
		(struct mxc_epdc_fb_data *)info:g_fb_data;
	struct update_data_list *upd_data_list = NULL;
	struct mxcfb_rect *screen_upd_region; /* Region on screen to update */
	int temp_index;
	int ret;
	struct update_desc_list *upd_desc;
	struct update_marker_data *marker_data, *next_marker, *temp_marker;

	/* Has EPDC HW been initialized? */
	if (!smp_load_acquire(&fb_data->hw_ready) &&
	    !(initializing && READ_ONCE(fb_data->hw_initializing) &&
	      !READ_ONCE(fb_data->hw_init_error))) {
		/* Throw message if we are not mid-initialization */
		if (!fb_data->hw_initializing)
			dev_err(fb_data->dev, "Display HW not properly"
				"initialized. Aborting update.\n");
		return -EPERM;
	}

#if defined(CONFIG_LAB126)
	if (mxc_epdc_paused) {
		dev_err(fb_data->dev, "Updates paused ... not sending to epdc\n");
		return -EPERM;
	}

	if (mxc_epdc_debugging) {
		printk(KERN_INFO "mxc_epdc_fb: [%d] Requested waveforms: mode: 0x%x (%s) __ BW: 0x%x (%s) __ Gray : 0x%x (%s)\n",
				upd_data->update_marker,
				upd_data->waveform_mode,           wfm_name_for_mode(fb_data, upd_data->waveform_mode),
				upd_data->hist_bw_waveform_mode,   wfm_name_for_mode(fb_data, upd_data->hist_bw_waveform_mode),
				upd_data->hist_gray_waveform_mode, wfm_name_for_mode(fb_data, upd_data->hist_gray_waveform_mode));
	}
#endif
	/* Check validity of update params */
	if ((upd_data->update_mode != UPDATE_MODE_PARTIAL) &&
		(upd_data->update_mode != UPDATE_MODE_FULL)) {
		dev_err(fb_data->dev,
			"Update mode 0x%x is invalid.  Aborting update.\n",
			upd_data->update_mode);
		return -EINVAL;
	}
	if ((upd_data->waveform_mode > 255) &&
		(upd_data->waveform_mode != WAVEFORM_MODE_AUTO)) {
		dev_err(fb_data->dev,
			"Update waveform mode 0x%x is invalid."
			"  Aborting update.\n",
			upd_data->waveform_mode);
		return -EINVAL;
	}

	dev_dbg(fb_data->dev,"%s:%s waveform_mode=%d temp=%d flag=%d dither=%d\n",__func__,
		upd_data->update_mode?"UPDATE_MODE_FULL":"UPDATE_MODE_PARTIAL",
		upd_data->waveform_mode, upd_data->temp, upd_data->flags, upd_data->dither_mode);
#if !defined(EINK_NIGHTMODE)
	if (upd_data->waveform_mode != WAVEFORM_MODE_AUTO && upd_data->waveform_mode > WAVEFORM_MODE_LAST) {
		dev_err(fb_data->dev,"%s: unknown waveform_mode %d, default to %d\n",__func__, upd_data->waveform_mode, WAVEFORM_MODE_GLD16);
		upd_data->waveform_mode = WAVEFORM_MODE_GLD16;
	}
#endif
	if ((upd_data->update_region.left >= fb_data->epdc_fb_var.xres) ||
		(upd_data->update_region.top >= fb_data->epdc_fb_var.yres) ||
		(upd_data->update_region.width > fb_data->epdc_fb_var.xres) ||
		(upd_data->update_region.height > fb_data->epdc_fb_var.yres) ||
		(upd_data->update_region.left + upd_data->update_region.width > fb_data->epdc_fb_var.xres) ||
		(upd_data->update_region.top + upd_data->update_region.height > fb_data->epdc_fb_var.yres)) {
		dev_err(fb_data->dev,
			"Update region is outside bounds of framebuffer."
			"Aborting update.\n");
		return -EINVAL;
	}
	if (upd_data->flags & EPDC_FLAG_USE_ALT_BUFFER) {
		if ((upd_data->update_region.width !=
			upd_data->alt_buffer_data.alt_update_region.width) ||
			(upd_data->update_region.height !=
			upd_data->alt_buffer_data.alt_update_region.height)) {
			dev_err(fb_data->dev,
				"Alternate update region dimensions must "
				"match screen update region dimensions.\n");
			return -EINVAL;
		}
		/* Validate physical address parameter */
		if ((upd_data->alt_buffer_data.phys_addr <
			fb_data->info.fix.smem_start) ||
			(upd_data->alt_buffer_data.phys_addr >
			fb_data->info.fix.smem_start + fb_data->map_size)) {
			dev_err(fb_data->dev,
				"Invalid physical address for alternate "
				"buffer.  Aborting update...\n");
			return -EINVAL;
		}
	}

#ifdef CONFIG_LAB126


// XW: TODO - Check if this conversion should be deprecated
#if 0
//TODO: Check this comment, Code was imported from 6SL driver.  see if SLL is aware of this subtlety
	/*
	 * On the i.MX6SL, convert all GC16 partial updates to GL16 partial.
	 * The silicon is not aware that pixel states 29, 30, and 31 are
	 * identical in the REAGL waveforms. As a result, pixels transitioning
	 * from 29 to 30 or 31 to 30 are included in the partial update,
	 * which results in a flashing transition when using GC16.
	 */
	if ((upd_data->update_mode == UPDATE_MODE_PARTIAL) &&
			((upd_data->waveform_mode == WAVEFORM_MODE_GC16_FAST) ||
			 (upd_data->waveform_mode == WAVEFORM_MODE_GC16) ||
			 (upd_data->waveform_mode == WAVEFORM_MODE_AUTO)))
	{
		convert_gc16_to_gl16(&upd_data->hist_bw_waveform_mode);
		convert_gc16_to_gl16(&upd_data->hist_gray_waveform_mode);
		convert_gc16_to_gl16(&upd_data->waveform_mode);
	}

	// Lab126: Convert to valid waveforms
	upd_data->waveform_mode = get_waveform_by_type(fb_data, upd_data->waveform_mode);
	upd_data->hist_bw_waveform_mode = get_waveform_by_type(fb_data, upd_data->hist_bw_waveform_mode);
	upd_data->hist_gray_waveform_mode = get_waveform_by_type(fb_data, upd_data->hist_gray_waveform_mode);

	// Lab126: Check validity of prefered waveforms and override if needed
	if (upd_data->hist_bw_waveform_mode == WAVEFORM_MODE_INIT ||
			upd_data->hist_bw_waveform_mode == WAVEFORM_MODE_AUTO)
		upd_data->hist_bw_waveform_mode = fb_data->wv_modes.mode_du;
	if (upd_data->hist_gray_waveform_mode == WAVEFORM_MODE_INIT ||
			upd_data->hist_gray_waveform_mode == WAVEFORM_MODE_AUTO)
		upd_data->hist_gray_waveform_mode = fb_data->wv_modes.mode_gc16;
#endif
#if defined(EINK_NIGHTMODE)
	/* should not have to do this if UI setup mode correctly */
	if (fb_data->epdc_fb_var.grayscale == GRAYSCALE_8BIT_INVERTED) {
		if (upd_data->waveform_mode == WAVEFORM_MODE_GLR16)
			upd_data->waveform_mode = WAVEFORM_MODE_GLKW16;
		else if (upd_data->waveform_mode == WAVEFORM_MODE_GC16)
			upd_data->waveform_mode = WAVEFORM_MODE_GCK16;
	}

	/* Looks like UI is not set wavefomr mode correctly for night mode,
	 * So I move this logic down after waveform mode converted
	 */
	if (upd_data->waveform_mode == WAVEFORM_MODE_GCK16 ||
		upd_data->waveform_mode == WAVEFORM_MODE_GLKW16) {
		fb_data->night_mode = upd_data->waveform_mode;
	}
	else
		fb_data->night_mode = 0;
#endif

	if (mxc_epdc_debugging)
	{
		printk(KERN_INFO "mxc_epdc_fb: [%d] Converted waveforms: mode: 0x%x (%s) __ BW: 0x%x (%s) __ Gray : 0x%x (%s)\n",
				upd_data->update_marker,
				upd_data->waveform_mode,           wfm_name_for_mode(fb_data, upd_data->waveform_mode),
				upd_data->hist_bw_waveform_mode,   wfm_name_for_mode(fb_data, upd_data->hist_bw_waveform_mode),
				upd_data->hist_gray_waveform_mode, wfm_name_for_mode(fb_data, upd_data->hist_gray_waveform_mode));
	}
#endif

	mutex_lock(&fb_data->queue_mutex);

	/*
	 * If we are waiting to go into suspend, or the FB is blanked,
	 * we do not accept new updates
	 */
	if (READ_ONCE(fb_data->stopping) || fb_data->waiting_for_idle ||
	    fb_data->blank != FB_BLANK_UNBLANK) {
		dev_dbg(fb_data->dev, "EPDC not active."
			"Update request abort.\n");
		mutex_unlock(&fb_data->queue_mutex);
		return -EPERM;
	}

#if defined(FIX_CURRENT_RESAMPLE)
	{
		bool mitigation;

		ret = mxc_epdc_sw_mitigation_needed(fb_data, &mitigation);
		if (ret) {
			dev_err_ratelimited(fb_data->dev,
					    "battery reading unavailable: %d\n", ret);
			mutex_unlock(&fb_data->queue_mutex);
			return ret;
		}
		mxc_epdc_cpu_boost(fb_data);
		if (mitigation && upd_data->waveform_mode != WAVEFORM_MODE_GLR16) {
			ret = mxc_epdc_pixel_pre_process(upd_data, fb_data);
			if (ret) {
				dev_err(fb_data->dev,
					"mxc_epdc_pixel_pre_process err=%d\n", ret);
				mutex_unlock(&fb_data->queue_mutex);
				return ret;
			}
		}
	}
#else
	mxc_epdc_cpu_boost(fb_data);
#endif

	if (fb_data->upd_scheme == UPDATE_SCHEME_SNAPSHOT) {
		int count = 0;
		struct update_data_list *plist;

		/*
		 * If next update is a FULL mode update, then we must
		 * ensure that all pending & active updates are complete
		 * before submitting the update.  Otherwise, the FULL
		 * mode update may cause an endless collision loop with
		 * other updates.  Block here until updates are flushed.
		 */
		if (upd_data->update_mode == UPDATE_MODE_FULL) {
			mutex_unlock(&fb_data->queue_mutex);
			ret = mxc_epdc_fb_flush_updates(fb_data);
			if (ret)
				return ret;
			mutex_lock(&fb_data->queue_mutex);
			if (READ_ONCE(fb_data->stopping)) {
				mutex_unlock(&fb_data->queue_mutex);
				return -ENXIO;
			}
		}

		/* Count buffers in free buffer list */
		list_for_each_entry(plist, &fb_data->upd_buf_free_list, list)
			count++;

		/* Use count to determine if we have enough
		 * free buffers to handle this update request */
		if (count + fb_data->max_num_buffers
			<= fb_data->max_num_updates) {
			dev_err(fb_data->dev,
				"No free intermediate buffers available.\n");
			mutex_unlock(&fb_data->queue_mutex);
			return -ENOMEM;
		}

		/* Grab first available buffer and delete from the free list */
		upd_data_list =
		    list_entry(fb_data->upd_buf_free_list.next,
			       struct update_data_list, list);

		list_del_init(&upd_data_list->list);
	}

	/*
	 * Create new update data structure, fill it with new update
	 * data and add it to the list of pending updates
	 */
	upd_desc = kzalloc(sizeof(struct update_desc_list), GFP_KERNEL);
	if (!upd_desc) {
		dev_err(fb_data->dev,
			"Insufficient system memory for update! Aborting.\n");
		if (fb_data->upd_scheme == UPDATE_SCHEME_SNAPSHOT) {
			list_add(&upd_data_list->list,
				&fb_data->upd_buf_free_list);
		}
		mutex_unlock(&fb_data->queue_mutex);
		return -EPERM;
	}
	/* Initialize per-update marker list */
	INIT_LIST_HEAD(&upd_desc->upd_marker_list);
	upd_desc->upd_data = *upd_data;
	upd_desc->update_order = fb_data->order_cnt++;
	list_add_tail(&upd_desc->list, &fb_data->upd_pending_list);

	/* If marker specified, associate it with a completion */
	if (upd_data->update_marker != 0) {
		/* Allocate new update marker and set it up */
		marker_data = kzalloc(sizeof(struct update_marker_data),
				GFP_KERNEL);
		if (!marker_data) {
			dev_err(fb_data->dev, "No memory for marker!\n");
			ret = -ENOMEM;
			goto out_update_descriptor;
		}
		refcount_set(&marker_data->refs, 1);
		init_completion(&marker_data->update_completion);
#ifdef CONFIG_LAB126
		init_completion(&marker_data->submit_completion);
#endif
		list_add_tail(&marker_data->upd_list,
			&upd_desc->upd_marker_list);
		marker_data->update_marker = upd_data->update_marker;
		if (upd_desc->upd_data.flags & EPDC_FLAG_TEST_COLLISION)
			marker_data->lut_num = DRY_RUN_NO_LUT;
		else
			marker_data->lut_num = INVALID_LUT;
		/* Add marker to master marker list */
		list_add_tail(&marker_data->full_list,
			&fb_data->full_marker_list);
#if defined(CONFIG_LAB126)
		ret = epdc_marker_light_begin(fb_data, marker_data, upd_data);
		if (ret)
			goto out_update_descriptor;


		/* Debug logging for update start */
		if (mxc_epdc_debugging) {
			marker_data->start_time = timeofday_msec();
			printk(KERN_INFO "mxc_epdc_fb: [%d] update start marker=%d, start time=%lld\n",
					marker_data->update_marker, marker_data->update_marker, marker_data->start_time);
			printk(KERN_INFO "mxc_epdc_fb: [%d] waveform=0x%x (%s) mode=0x%x temp:%d update region top=%d, left=%d, width=%d, height=%d flags=0x%x\n",
					marker_data->update_marker, upd_data->waveform_mode, wfm_name_for_mode(fb_data, upd_data->waveform_mode),
					upd_data->update_mode, upd_data->temp, upd_data->update_region.top, upd_data->update_region.left,
					upd_data->update_region.width, upd_data->update_region.height,
					upd_data->flags);
			dev_dbg(fb_data->dev,
				"powering_down=%d power_state=%d pwrdown_delay=%d\n",
				fb_data->powering_down, fb_data->power_state,
				fb_data->pwrdown_delay);
		}
#endif

	}

	if (fb_data->upd_scheme != UPDATE_SCHEME_SNAPSHOT) {
		/* Queued update scheme processing */

		/* Publish before releasing the lock shared with queue teardown. */
		queue_work(fb_data->epdc_submit_workqueue,
			&fb_data->epdc_submit_work);
		mutex_unlock(&fb_data->queue_mutex);
		return 0;
	}

	/* Snapshot update scheme processing */

	/* Set descriptor for current update, delete from pending list */
	upd_data_list->update_desc = upd_desc;
	list_del_init(&upd_desc->list);

	mutex_unlock(&fb_data->queue_mutex);

	/*
	 * Hold on to original screen update region, which we
	 * will ultimately use when telling EPDC where to update on panel
	 */
	screen_upd_region = &upd_desc->upd_data.update_region;

	/* Select from PxP output buffers */
	upd_data_list->phys_addr =
		fb_data->phys_addr_updbuf[fb_data->upd_buffer_num];
	upd_data_list->virt_addr =
		fb_data->virt_addr_updbuf[fb_data->upd_buffer_num];
	fb_data->upd_buffer_num++;
	if (fb_data->upd_buffer_num > fb_data->max_num_buffers-1)
		fb_data->upd_buffer_num = 0;

	ret = epdc_process_update(upd_data_list, fb_data);
	if (ret) {
		mutex_lock(&fb_data->queue_mutex);
		epdc_discard_update(fb_data, upd_data_list, ret);
		mutex_unlock(&fb_data->queue_mutex);
		return ret;
	}

	/* Pass selected waveform mode back to user */
	upd_data->waveform_mode = upd_desc->upd_data.waveform_mode;

	/* Get rotation-adjusted coordinates */
	adjust_coordinates(fb_data->epdc_fb_var.xres,
		fb_data->epdc_fb_var.yres, fb_data->epdc_fb_var.rotate,
		&upd_desc->upd_data.update_region, NULL);

	/* Grab lock for queue manipulation and update submission */
	mutex_lock(&fb_data->queue_mutex);
	if (READ_ONCE(fb_data->stopping)) {
		epdc_discard_update(fb_data, upd_data_list, -ENXIO);
		mutex_unlock(&fb_data->queue_mutex);
		return -ENXIO;
	}

	/*
	 * Is the working buffer idle?
	 * If either the working buffer is busy, or there are no LUTs available,
	 * then we return and let the ISR handle the update later
	 */
	{
		bool luts_available;

		luts_available = fb_data->epdc_wb_mode ? epdc_any_luts_real_available() :
							 epdc_any_luts_available();
		if ((fb_data->cur_update != NULL) || !luts_available) {
			/* Add processed Y buffer to update list */
			list_add_tail(&upd_data_list->list, &fb_data->upd_buf_queue);

			/* Return and allow the update to be submitted by the ISR. */
			mutex_unlock(&fb_data->queue_mutex);
			return 0;
		}
	}

	/* LUTs are available, so we get one here */
	ret = epdc_choose_next_lut(fb_data, &upd_data_list->lut_num);
	if (ret < 0)
		goto out_processed_update;
	if (ret && fb_data->tce_prevent && (fb_data->rev < 20)) {
		dev_dbg(fb_data->dev, "Must wait for LUT15\n");
		/* Add processed Y buffer to update list */
		list_add_tail(&upd_data_list->list, &fb_data->upd_buf_queue);

		/* Return and allow the update to be submitted by the ISR. */
		mutex_unlock(&fb_data->queue_mutex);
		return 0;
	}

	fb_data->luts_complete_wb = 0;
	if (fb_data->epdc_wb_mode) {
		ret = epdc_working_buffer_update(fb_data, upd_data_list,
				screen_upd_region);
		if (ret)
			goto out_processed_update;
	}

	/* Dry-run completion and teardown also need the current node owner. */
	fb_data->cur_update = upd_data_list;
	if (!(upd_data_list->update_desc->upd_data.flags
		& EPDC_FLAG_TEST_COLLISION)) {


		/* Associate LUT with update marker */
		list_for_each_entry_safe(next_marker, temp_marker,
			&upd_data_list->update_desc->upd_marker_list, upd_list)
			next_marker->lut_num = upd_data_list->lut_num;

		/* Mark LUT as containing new update */
		fb_data->lut_update_order[upd_data_list->lut_num] =
			upd_desc->update_order;

		epdc_lut_complete_intr(fb_data->rev, upd_data_list->lut_num,
					true);
	}

	/* Clear status and Enable LUT complete and WB complete IRQs */
	epdc_working_buf_intr(true);


	/* Program EPDC update to process buffer */
	epdc_set_update_addr(upd_data_list->phys_addr + upd_desc->epdc_offs);
	epdc_set_update_coord(screen_upd_region->left, screen_upd_region->top);
	epdc_set_update_dimensions(screen_upd_region->width,
		screen_upd_region->height);
	if (fb_data->rev > 20)
		epdc_set_update_stride(upd_desc->epdc_stride);
	if (upd_desc->upd_data.temp != TEMP_USE_AMBIENT) {
		temp_index = mxc_epdc_fb_get_temp_index(fb_data,
			upd_desc->upd_data.temp);
		epdc_set_temp(temp_index);
	} else
		epdc_set_temp(fb_data->temp_index);
	if (fb_data->wv_modes_update &&
		(upd_desc->upd_data.waveform_mode == WAVEFORM_MODE_AUTO)) {
		epdc_set_update_waveform(&fb_data->wv_modes);
		fb_data->wv_modes_update = false;
	}

	dev_err(fb_data->dev,"%s: waveform_mode=%d\n",__func__, upd_desc->upd_data.waveform_mode);

	epdc_submit_update(upd_data_list->lut_num,
			   upd_desc->upd_data.waveform_mode,
			   upd_desc->upd_data.update_mode,
			   (upd_desc->upd_data.flags
				& EPDC_FLAG_TEST_COLLISION) ? true : false,
			   false, 0);

	mutex_unlock(&fb_data->queue_mutex);
	return 0;

out_processed_update:
	epdc_discard_update(fb_data, upd_data_list, ret);
	mutex_unlock(&fb_data->queue_mutex);
	return ret;

out_update_descriptor:
	epdc_abort_descriptor(fb_data, upd_desc, ret);
	if (fb_data->upd_scheme == UPDATE_SCHEME_SNAPSHOT)
		list_add_tail(&upd_data_list->list, &fb_data->upd_buf_free_list);
	mutex_unlock(&fb_data->queue_mutex);
	return ret;
}

static int mxc_epdc_fb_send_update_owned(struct mxcfb_update_data *upd_data,
				   struct fb_info *info, bool initializing)
{
	struct mxc_epdc_fb_data *fb_data = info ?
		(struct mxc_epdc_fb_data *)info:g_fb_data;

	if (!fb_data->restrict_width) {
		/* No width restriction, send entire update region */
		return mxc_epdc_fb_send_single_update(upd_data, info, initializing);
	} else {
		int ret;
		__u32 width, left;
		__u32 marker;
		__u32 *region_width, *region_left;
		u32 max_upd_width = EPDC_V2_MAX_UPDATE_WIDTH;

		/* Further restrict max width due to pxp rotation
		  * alignment requirement
		  */
		if (fb_data->epdc_fb_var.rotate != FB_ROTATE_UR)
			max_upd_width -= EPDC_V2_ROTATION_ALIGNMENT;

		/* Select split of width or height based on rotation */
		if ((fb_data->epdc_fb_var.rotate == FB_ROTATE_UR) ||
			(fb_data->epdc_fb_var.rotate == FB_ROTATE_UD)) {
			region_width = &upd_data->update_region.width;
			region_left = &upd_data->update_region.left;
		} else {
			region_width = &upd_data->update_region.height;
			region_left = &upd_data->update_region.top;
		}

		if (*region_width <= max_upd_width)
			return mxc_epdc_fb_send_single_update(upd_data, info, initializing);

		width = *region_width;
		left = *region_left;
		marker = upd_data->update_marker;
		upd_data->update_marker = 0;

		do {
			*region_width = max_upd_width;
			*region_left = left;
			ret = mxc_epdc_fb_send_single_update(upd_data, info, initializing);
			if (ret)
				return ret;
			width -= max_upd_width;
			left += max_upd_width;
		} while (width > max_upd_width);

		*region_width = width;
		*region_left = left;
		upd_data->update_marker = marker;
		return mxc_epdc_fb_send_single_update(upd_data, info, initializing);
	}
}

static int mxc_epdc_fb_send_update_internal(struct mxcfb_update_data *upd_data,
				   struct fb_info *info, bool initializing)
{
	struct mxc_epdc_fb_data *fb_data = info ?
		(struct mxc_epdc_fb_data *)info : g_fb_data;
	int ret;

	if (!down_read_trylock(&fb_data->submissions))
		return -ENXIO;
	if (READ_ONCE(fb_data->closing)) {
		up_read(&fb_data->submissions);
		return -ENXIO;
	}
	ret = mxc_epdc_fb_send_update_owned(upd_data, info, initializing);
	up_read(&fb_data->submissions);
	return ret;
}

static int mxc_epdc_fb_send_update(struct mxcfb_update_data *upd_data,
				 struct fb_info *info)
{
	return mxc_epdc_fb_send_update_internal(upd_data, info, false);
}

static int mxc_epdc_fb_wait_update_complete(struct mxcfb_update_marker_data *marker_data,
						struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = info ?
		(struct mxc_epdc_fb_data *)info : g_fb_data;
	struct update_marker_data *marker;
	int ret;

	if (!marker_data->update_marker)
		return -EINVAL;
	mutex_lock(&fb_data->queue_mutex);
	if (READ_ONCE(fb_data->stopping)) {
		mutex_unlock(&fb_data->queue_mutex);
		return -ENXIO;
	}
	marker = epdc_marker_get(fb_data, marker_data->update_marker);
	mutex_unlock(&fb_data->queue_mutex);
	/* Preserve the existing already-completed/missing marker contract. */
	if (!marker)
		return 0;

	ret = wait_for_completion_timeout(&marker->update_completion,
					 msecs_to_jiffies(5000));
	if (!ret) {
		ret = -ETIMEDOUT;
	} else {
		mutex_lock(&fb_data->queue_mutex);
		marker_data->collision_test = marker->collision_test;
		if (marker->completion_status)
			ret = marker->completion_status;
		mutex_unlock(&fb_data->queue_mutex);
	}
	epdc_marker_put(marker);
	return ret;
}

static int mxc_epdc_fb_set_pwrdown_delay(u32 pwrdown_delay,
					    struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = info ?
		(struct mxc_epdc_fb_data *)info:g_fb_data;

	fb_data->pwrdown_delay = pwrdown_delay;

	return 0;
}

static int mxc_epdc_get_pwrdown_delay(struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = info ?
		(struct mxc_epdc_fb_data *)info:g_fb_data;

	return fb_data->pwrdown_delay;
}

#if defined(CONFIG_LAB126)
static int mxc_epdc_fb_wait_update_submission(u32 update_marker,
						struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = info ?
		(struct mxc_epdc_fb_data *)info : g_fb_data;
	struct update_marker_data *marker;
	bool submitted;
	int ret;

	if (!update_marker)
		return -EINVAL;
	mutex_lock(&fb_data->queue_mutex);
	if (READ_ONCE(fb_data->stopping)) {
		mutex_unlock(&fb_data->queue_mutex);
		return -ENXIO;
	}
	marker = epdc_marker_get(fb_data, update_marker);
	submitted = marker && marker->submitted;
	ret = submitted ? marker->submission_status : 0;
	mutex_unlock(&fb_data->queue_mutex);
	if (!marker)
		return 0;
	if (!submitted) {
		ret = wait_for_completion_timeout(&marker->submit_completion,
						 msecs_to_jiffies(5000));
		if (!ret) {
			ret = -ETIMEDOUT;
		} else {
			mutex_lock(&fb_data->queue_mutex);
			if (marker->submission_status)
				ret = marker->submission_status;
			mutex_unlock(&fb_data->queue_mutex);
		}
	}
	epdc_marker_put(marker);
	return ret;
}

#endif

static int mxc_epdc_fb_ioctl(struct fb_info *info, unsigned int cmd,
			     unsigned long arg)
{
	void __user *argp = (void __user *)arg;
	int ret = -EINVAL;

	switch (cmd) {
	case MXCFB_SET_WAVEFORM_MODES:
		{
			struct mxcfb_waveform_modes modes;
			if (!copy_from_user(&modes, argp, sizeof(modes))) {
				mxc_epdc_fb_set_waveform_modes(&modes, info);
				ret = 0;
			}
			break;
		}
	case MXCFB_SET_TEMPERATURE:
		{
			int temperature;
			if (!get_user(temperature, (int32_t __user *) arg)) {
				struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
				fb_data->temp_override = temperature;
				if (temperature!=TEMP_USE_AMBIENT)
					ret = mxc_epdc_fb_set_temperature(temperature,info);
			}
			break;
		}
	case MXCFB_SET_AUTO_UPDATE_MODE:
		{
			u32 auto_mode = 0;
			if (!get_user(auto_mode, (__u32 __user *) arg))
				ret = mxc_epdc_fb_set_auto_update(auto_mode,
					info);
			break;
		}
	case MXCFB_SET_UPDATE_SCHEME:
		{
			u32 upd_scheme = 0;
			if (!get_user(upd_scheme, (__u32 __user *) arg))
				ret = mxc_epdc_fb_set_upd_scheme(upd_scheme,
					info);
			break;
		}
	case MXCFB_SET_HALFTONE: {
		if (!copy_from_user(&halftone_data, argp,
				sizeof(halftone_data))) {
			/* Enable applying halftone pattern when the exclude region is not empty. */
			/* LIGL will ensure that the array will have non-empty region in front. */
			/* Hence, only need to check the first region. */
			halftone_needed = (halftone_data.region[0].width > 0 &&
							   halftone_data.region[0].height > 0);

			/* Halftone Mode: 0:None, 1:Turn on and change to default checker size */
			/* Others: Custom, checker size = mode - 1 */
			switch (halftone_data.halftone_mode) {
				case 0:
					halftone_needed = false;
					break;
				case 1:
					halftone_pattern_size = HALFTONE_PATTERN_DEFAULT_SIZE;
					break;
				default:
					halftone_pattern_size = halftone_data.halftone_mode - 1;
					break;
			}
		} else {
			ret = -EFAULT;
		}
		break;
	}
	case MXCFB_SEND_UPDATE:
		{
			struct mxcfb_update_data upd_data;
			if (!copy_from_user(&upd_data, argp,
				sizeof(upd_data))) {
				ret = mxc_epdc_fb_send_update(&upd_data, info);
				if (ret == 0 && copy_to_user(argp, &upd_data,
					sizeof(upd_data)))
					ret = -EFAULT;
			} else {
				ret = -EFAULT;
			}

			break;
		}
	case MXCFB_WAIT_FOR_UPDATE_COMPLETE:
		{
			struct mxcfb_update_marker_data upd_marker_data;
			if (!copy_from_user(&upd_marker_data, argp,
				sizeof(upd_marker_data))) {
				ret = mxc_epdc_fb_wait_update_complete(
					&upd_marker_data, info);
				if (copy_to_user(argp, &upd_marker_data,
					sizeof(upd_marker_data)))
					ret = -EFAULT;
			} else {
				ret = -EFAULT;
			}

			break;
		}

	case MXCFB_SET_PWRDOWN_DELAY:
		{
			int delay = 0;
			if (!get_user(delay, (__u32 __user *) arg))
				ret =
				    mxc_epdc_fb_set_pwrdown_delay(delay, info);
			break;
		}

	case MXCFB_GET_PWRDOWN_DELAY:
		{
			int pwrdown_delay = mxc_epdc_get_pwrdown_delay(info);
			if (put_user(pwrdown_delay,
				(int __user *)argp))
				ret = -EFAULT;
			ret = 0;
			break;
		}

	case MXCFB_GET_WORK_BUFFER:
		{
			/* copy the epdc working buffer to the user space */
			struct mxc_epdc_fb_data *fb_data = info ?
				(struct mxc_epdc_fb_data *)info:g_fb_data;
			flush_cache_all();
			outer_flush_range(fb_data->working_buffer_phys,
				fb_data->working_buffer_phys +
				fb_data->working_buffer_size);
			if (copy_to_user((void __user *)arg,
				(const void *) fb_data->working_buffer_virt,
				fb_data->working_buffer_size))
				ret = -EFAULT;
			else
				ret = 0;
			flush_cache_all();
			outer_flush_range(fb_data->working_buffer_phys,
				fb_data->working_buffer_phys +
				fb_data->working_buffer_size);
			break;
		}
#if defined(CONFIG_LAB126)
	case MXCFB_GET_WAVEFORM_TYPE:
		{
			struct mxc_epdc_fb_data *fb_data = info ?
				(struct mxc_epdc_fb_data *)info:g_fb_data;
			u32 waveform_type = fb_data->waveform_is_advanced?
				WAVEFORM_TYPE_5BIT:WAVEFORM_TYPE_4BIT;
			if (put_user(waveform_type, (u32 __user *)argp) )
				ret = -EFAULT;
			else
				ret = 0;
			break;
		}
	case MXCFB_GET_MATERIAL_TYPE:
		{
			u32 material = EPD_MATERIAL_CARTA_1_2;
			if (put_user(material, (u32 __user *)argp) )
				ret = -EFAULT;
			else
				ret = 0;
			break;
		}
	case MXCFB_SET_NIGHTMODE:
		{
			struct mxc_epdc_fb_data *fb_data = info ? (struct mxc_epdc_fb_data *)info:g_fb_data;
			struct mxcfb_nightmode_ctrl config;

			if (copy_from_user(&config, argp, sizeof(config)))
				ret = -EFAULT;
			else
				ret = mxc_epdc_set_nightmode(fb_data, &config);
			break;
		}
	case MXCFB_GET_TEMPERATURE:
		{
			struct mxc_epdc_fb_data *fb_data = info ? (struct mxc_epdc_fb_data *)info:g_fb_data;
			int temp;

			if (fb_data->temp_override != TEMP_USE_AMBIENT)
				temp = fb_data->temp_override;
			else {
				struct mxc_epdc_fb_data *fb_data = info ? (struct mxc_epdc_fb_data *)info:g_fb_data;
				mutex_lock(&fb_data->power_mutex);
				if(fb_data->power_state != POWER_STATE_ON){
					gpiod_set_raw_value(fb_data->hv_gpio, 1);
					udelay(10);
				}
				temp=fp9929_get_temperature(__LINE__);
				if(fb_data->power_state != POWER_STATE_ON)
					gpiod_set_raw_value(fb_data->hv_gpio, 0);
				mutex_unlock(&fb_data->power_mutex);
			}
			ret = 0;
			if (put_user(temp, (int __user *)argp))
				ret = -EFAULT;
			break;
		}
	case MXCFB_WAIT_FOR_UPDATE_SUBMISSION:
		{
			u32 update_marker = 0;
			if (!get_user(update_marker, (__u32 __user *) arg))
				ret = mxc_epdc_fb_wait_update_submission(update_marker, info);
			break;
		}
	case MXCFB_SET_PAUSE:
		{
			mxc_epdc_paused = 1;
			ret = 0;
			break;
		}
	case MXCFB_GET_PAUSE:
		{
			if (put_user(mxc_epdc_paused, (int __user *)argp))
				ret = -EFAULT;
			else
				ret = 0;
			break;
		}
	case MXCFB_SET_RESUME:
		{
			mxc_epdc_paused = 0;
			ret = 0;
			break;
		}
	case MXCFB_WAIT_FOR_ANY_UPDATE_COMPLETE:
		{
			u32 flag;
			int ix;
			unsigned char index;
			char __user *buf = (char __user *)argp;
			struct mxc_epdc_fb_data *fb_data = info ?
				(struct mxc_epdc_fb_data *)info:g_fb_data;

			if (!get_user(flag, (__u32 __user *) arg)) {
				if (flag == FLAG_CHECK) {
					ret = 0;
					break;
				}
			}
			else {
				ret = -EFAULT;
				break;
			}

			unlock_fb_info(info);

			wait_event_interruptible_timeout(wq,
				fb_data->marker_store.num_marker > 0 ||
				READ_ONCE(fb_data->closing), msecs_to_jiffies(2000));
			lock_fb_info(info);
			if (READ_ONCE(fb_data->closing)) {
				ret = -ENXIO;
				break;
			}

                        dev_dbg(fb_data->dev, "copying %d completed markers to user space, head = %d, tail = %d\n",
				fb_data->marker_store.num_marker, fb_data->marker_store.head, fb_data->marker_store.tail);

			mutex_lock(&fb_data->marker_store.store_mutex);

			for (ix = 0; ix < fb_data->marker_store.num_marker; ix++) {
				index = (fb_data->marker_store.head + ix) % MAX_NUM_PENDING_UPDATES;
				if (copy_to_user(buf, &fb_data->marker_store.marker[index], sizeof(__u32))) {
					ret = -EFAULT;
					break;
				}
				buf += sizeof(__u32);
			}
			if (ret != -EFAULT) {
				ret = fb_data->marker_store.num_marker * sizeof(__u32);
				fb_data->marker_store.head = 0;
				fb_data->marker_store.tail = 0;
				fb_data->marker_store.num_marker = 0;
			}
			mutex_unlock(&fb_data->marker_store.store_mutex);
			break;
		}
	case MXCFB_SET_UPDATE_FLAGS:
		{
			u32 new_flags, param;
			struct mxc_epdc_fb_data *fb_data = info ?
				(struct mxc_epdc_fb_data *)info:g_fb_data;

			if (get_user(new_flags, (__u32 __user *) arg)) {
				return -EFAULT;
                        }
			switch(new_flags&UPDATE_FLAGS_MASK_PARAM)
			{
				case UPDATE_FLAGS_FAST_MODE:
					update_flag_fast_mode = new_flags & UPDATE_FLAGS_FAST_MODE_PARAM;
					 dev_dbg(fb_data->dev, "fast_mode_flag = 0x%2x\n", update_flag_fast_mode);
					break;
				default:
					//print warning message for invalid parameter
					break;
			}
			ret = 0;
			break;
		}
	 case MXCFB_GET_UPDATE_FLAGS:
                {
			u32 new_flags, param = 0;

			if (get_user(new_flags, (__u32 __user *) arg)) {
				return -EFAULT;
                        	}

			switch(new_flags&UPDATE_FLAGS_MASK_PARAM)
			{
				case UPDATE_FLAGS_FAST_MODE:
					param = update_flag_fast_mode  & UPDATE_FLAGS_FAST_MODE_PARAM;
					break;
				default:
					//print warning message for invalid parameter
					break;
			}

			if (put_user(param, (u32 __user *)argp))
                                ret = -EFAULT;
			ret = 0;
                        break;
                }
#endif

	default:
		printk(KERN_ERR"%s: 0x%x not handled\n",__func__,cmd);
		break;
	}
	return ret;
}

static void mxc_epdc_fb_update_pages(struct mxc_epdc_fb_data *fb_data,
				     u16 y1, u16 y2)
{
	struct mxcfb_update_data update;

	/* Do partial screen update, Update full horizontal lines */
	update.update_region.left = 0;
	update.update_region.width = fb_data->epdc_fb_var.xres;
	update.update_region.top = y1;
	update.update_region.height = y2 - y1;
	update.waveform_mode = WAVEFORM_MODE_AUTO;
	update.update_mode = UPDATE_MODE_FULL;
	update.update_marker = 0;
	update.temp = TEMP_USE_AMBIENT;
	update.flags = 0;

	mxc_epdc_fb_send_update(&update, &fb_data->info);
}

#ifdef CONFIG_FB_MXC_EINK_AUTO_UPDATE_MODE
#ifndef CONFIG_FB_DEFERRED_IO
#error "Automatic EPDC updates require framebuffer deferred I/O"
#endif
/* this is called back from the deferred io workqueue */
static void mxc_epdc_fb_deferred_io(struct fb_info *info,
				    struct list_head *pagelist)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	struct fb_deferred_io_pageref *pageref;
	unsigned long beg, end;
	int y1, y2, miny, maxy;

	if (fb_data->auto_mode != AUTO_UPDATE_MODE_AUTOMATIC_MODE ||
	    list_empty(pagelist) || !info->fix.line_length || !fb_data->epdc_fb_var.yres)
		return;

	miny = INT_MAX;
	maxy = 0;
	list_for_each_entry(pageref, pagelist, list) {
		beg = pageref->offset;
		end = beg + PAGE_SIZE - 1;
		y1 = beg / info->fix.line_length;
		y2 = end / info->fix.line_length;
		if (y2 >= fb_data->epdc_fb_var.yres)
			y2 = fb_data->epdc_fb_var.yres - 1;
		if (miny > y1)
			miny = y1;
		if (maxy < y2)
			maxy = y2;
	}

	mxc_epdc_fb_update_pages(fb_data, miny, maxy);
}
#endif

int mxc_epdc_fb_flush_updates(struct mxc_epdc_fb_data *fb_data)
{
	int ret = 0;

	/* Internal panel startup skips flushing until its IRQ clears in_init. */
	if (READ_ONCE(fb_data->in_init))
		return 0;

	/* Grab queue lock to prevent any new updates from being submitted */
	mutex_lock(&fb_data->queue_mutex);
	if (READ_ONCE(fb_data->stopping)) {
		mutex_unlock(&fb_data->queue_mutex);
		return -ENXIO;
	}

	/*
	 * 3 places to check for updates that are active or pending:
	 *   1) Updates in the pending list
	 *   2) Update buffers in use (e.g., PxP processing)
	 *   3) Active updates to panel - We can key off of EPDC
	 *      power state to know if we have active updates.
	 */
	if (!list_empty(&fb_data->upd_pending_list) ||
		!is_free_list_full(fb_data) ||
		(fb_data->updates_active == true)) {
		/* Initialize event signalling updates are done */
		init_completion(&fb_data->updates_done);
		fb_data->waiting_for_idle = true;

		mutex_unlock(&fb_data->queue_mutex);
		/* Wait for any currently active updates to complete */
		ret = wait_for_completion_timeout(&fb_data->updates_done,
						msecs_to_jiffies(8000));
		if (!ret)
			dev_err(fb_data->dev,
				"Flush updates timeout! ret = 0x%x\n", ret);
		ret = ret ? 0 : -ETIMEDOUT;

		mutex_lock(&fb_data->queue_mutex);
		fb_data->waiting_for_idle = false;
		if (!ret && (!list_empty(&fb_data->upd_pending_list) ||
		    !is_free_list_full(fb_data) || fb_data->updates_active))
			ret = -EBUSY;
	}
	if (READ_ONCE(fb_data->stopping))
		ret = -ENXIO;

	mutex_unlock(&fb_data->queue_mutex);
	return ret;
}

/* Caller holds blank_mutex through the complete display transaction. */
static int mxc_epdc_fb_blank_locked(int blank, struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret, old_blank;

	dev_dbg(fb_data->dev, "blank = %d\n", blank);

	mutex_lock(&fb_data->queue_mutex);
	if (blank == FB_BLANK_POWERDOWN && READ_ONCE(fb_data->in_init)) {
		mutex_unlock(&fb_data->queue_mutex);
		ret = -EBUSY;
		goto out_blank;
	}
	old_blank = fb_data->blank;
	if (old_blank == blank && (blank != FB_BLANK_POWERDOWN ||
	    READ_ONCE(fb_data->power_state) == POWER_STATE_OFF)) {
		mutex_unlock(&fb_data->queue_mutex);
		ret = 0;
		goto out_blank;
	}
	fb_data->blank = blank;
	mutex_unlock(&fb_data->queue_mutex);

	switch (blank) {
	case FB_BLANK_POWERDOWN:
		ret = mxc_epdc_fb_flush_updates(fb_data);
		if (ret)
			goto restore_blank;
		/* Wait for powerdown */
		mutex_lock(&fb_data->power_mutex);
		if ((fb_data->power_state == POWER_STATE_ON) &&
			(fb_data->pwrdown_delay == FB_POWERDOWN_DISABLE)) {

			/* Powerdown disabled, so we disable EPDC manually */
			int count = 0;
			int sleep_ms = 10;

			mutex_unlock(&fb_data->power_mutex);

			/* If any active updates, wait for them to complete */
			while (fb_data->updates_active) {
				/* Timeout after 1 sec */
				if ((count * sleep_ms) > 1000) {
					ret = -ETIMEDOUT;
					goto restore_blank;
				}
				msleep(sleep_ms);
				count++;
			}

			mutex_lock(&fb_data->power_mutex);
			fb_data->powering_down = true;
			mutex_unlock(&fb_data->power_mutex);
			epdc_powerdown(fb_data);
			cancel_delayed_work(&fb_data->epdc_xon_done_work);
			gpiod_set_raw_value(fb_data->xon_gpio, 0);
			dev_dbg(fb_data->dev, "blank = %d power down and cancel xon timer power_state=%d\n", blank, fb_data->power_state);
		} else if (fb_data->power_state != POWER_STATE_OFF) {
			cancel_delayed_work(&fb_data->epdc_xon_done_work);
			gpiod_set_raw_value(fb_data->xon_gpio, 0);
			dev_dbg(fb_data->dev, "blank = %d cancel xon timer and wait for update, power_state=%d\n", blank, fb_data->power_state);
			fb_data->wait_for_powerdown = true;
			init_completion(&fb_data->powerdown_compl);
			mutex_unlock(&fb_data->power_mutex);
			ret = wait_for_completion_timeout(&fb_data->powerdown_compl,
				msecs_to_jiffies(5000));
			if (!ret) {
				mutex_lock(&fb_data->power_mutex);
				fb_data->wait_for_powerdown = false;
				ret = fb_data->power_state == POWER_STATE_OFF ?
					0 : -ETIMEDOUT;
				mutex_unlock(&fb_data->power_mutex);
				if (ret) {
					dev_err(fb_data->dev,
						"No powerdown received!\n");
					goto restore_blank;
				}
			}
		} else {

			cancel_delayed_work(&fb_data->epdc_xon_done_work);
			gpiod_set_raw_value(fb_data->xon_gpio, 0);
			dev_dbg(fb_data->dev, "blank = %d cancel xon timer power_state=%d\n", blank, fb_data->power_state);
			mutex_unlock(&fb_data->power_mutex);
		}
		break;
	case FB_BLANK_VSYNC_SUSPEND:
	case FB_BLANK_HSYNC_SUSPEND:
	case FB_BLANK_NORMAL:
		ret = mxc_epdc_fb_flush_updates(fb_data);
		if (ret)
			goto restore_blank;
		break;
	}
	ret = 0;
	goto out_blank;

restore_blank:
	mutex_lock(&fb_data->queue_mutex);
	fb_data->blank = old_blank;
	mutex_unlock(&fb_data->queue_mutex);

out_blank:
	return ret;
}

static int mxc_epdc_fb_blank(int blank, struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret;

	mutex_lock(&fb_data->blank_mutex);
	ret = mxc_epdc_fb_blank_locked(blank, info);
	mutex_unlock(&fb_data->blank_mutex);
	return ret;
}

static int mxc_epdc_fb_pan_display(struct fb_var_screeninfo *var,
				   struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	u_int y_bottom;

	dev_dbg(info->device, "%s: var->yoffset %d, info->var.yoffset %d\n",
		 __func__, var->yoffset, info->var.yoffset);
	/* check if var is valid; also, xpan is not supported */
	if (!var || (var->xoffset != info->var.xoffset) ||
	    (var->yoffset + var->yres > var->yres_virtual)) {
		dev_dbg(info->device, "x panning not supported\n");
		return -EINVAL;
	}

	if ((fb_data->epdc_fb_var.xoffset == var->xoffset) &&
		(fb_data->epdc_fb_var.yoffset == var->yoffset))
		return 0;	/* No change, do nothing */

	y_bottom = var->yoffset;

	if (!(var->vmode & FB_VMODE_YWRAP))
		y_bottom += var->yres;

	if (y_bottom > info->var.yres_virtual)
		return -EINVAL;

	mutex_lock(&fb_data->queue_mutex);

	fb_data->fb_offset = (var->yoffset * var->xres_virtual + var->xoffset)
		* (var->bits_per_pixel) / 8;

	fb_data->epdc_fb_var.xoffset = var->xoffset;
	fb_data->epdc_fb_var.yoffset = var->yoffset;

	if (var->vmode & FB_VMODE_YWRAP)
		info->var.vmode |= FB_VMODE_YWRAP;
	else
		info->var.vmode &= ~FB_VMODE_YWRAP;

	mutex_unlock(&fb_data->queue_mutex);

	return 0;
}

/* Never wait behind teardown while a caller holds the framebuffer lock. */
static bool epdc_call_begin(struct mxc_epdc_fb_data *fb_data)
{
	if (!down_read_trylock(&fb_data->callers))
		return false;
	if (READ_ONCE(fb_data->closing)) {
		up_read(&fb_data->callers);
		return false;
	}
	return true;
}

static void epdc_close_callers(struct mxc_epdc_fb_data *fb_data)
{
	WRITE_ONCE(fb_data->closing, true);
	wake_up_interruptible(&wq);
	down_write(&fb_data->callers);
	down_write(&fb_data->submissions);
	up_write(&fb_data->submissions);
	up_write(&fb_data->callers);
}

/* Reboot refusal retains existing callers and every hardware owner. */
static int epdc_shutdown_close_callers(struct mxc_epdc_fb_data *fb_data)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(2000);

	WRITE_ONCE(fb_data->closing, true);
	wake_up_interruptible(&wq);
	do {
		if (down_write_trylock(&fb_data->callers)) {
			bool idle = false;

			if (down_write_trylock(&fb_data->submissions)) {
				if (mutex_trylock(&fb_data->queue_mutex)) {
					idle = smp_load_acquire(&fb_data->hw_ready) &&
						!READ_ONCE(fb_data->hw_initializing) &&
						!READ_ONCE(fb_data->hw_init_error) &&
						!READ_ONCE(fb_data->in_init) &&
						!READ_ONCE(fb_data->stopping) &&
						list_empty(&fb_data->upd_pending_list) &&
						is_free_list_full(fb_data) &&
						!READ_ONCE(fb_data->updates_active) &&
						!fb_data->cur_update;
					mutex_unlock(&fb_data->queue_mutex);
				}
				up_write(&fb_data->submissions);
			}
			up_write(&fb_data->callers);
			if (idle)
				return 0;
		}
		msleep(1);
	} while (time_before(jiffies, deadline));
	return -ETIMEDOUT;
}

static int epdc_call_check_var(struct fb_var_screeninfo *var, struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret;

	if (!epdc_call_begin(fb_data))
		return -ENXIO;
	ret = mxc_epdc_fb_check_var(var, info);
	up_read(&fb_data->callers);
	return ret;
}

static int epdc_call_set_par(struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret;

	if (!epdc_call_begin(fb_data))
		return -ENXIO;
	ret = mxc_epdc_fb_set_par(info);
	up_read(&fb_data->callers);
	return ret;
}

static int epdc_call_setcmap(struct fb_cmap *cmap, struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret;

	if (!epdc_call_begin(fb_data))
		return -ENXIO;
	ret = mxc_epdc_fb_setcmap(cmap, info);
	up_read(&fb_data->callers);
	return ret;
}

static int epdc_call_setcolreg(u_int regno, u_int red, u_int green, u_int blue,
			      u_int transp, struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret;

	if (!epdc_call_begin(fb_data))
		return -ENXIO;
	ret = mxc_epdc_fb_setcolreg(regno, red, green, blue, transp, info);
	up_read(&fb_data->callers);
	return ret;
}

static int epdc_call_pan_display(struct fb_var_screeninfo *var, struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret;

	if (!epdc_call_begin(fb_data))
		return -ENXIO;
	ret = mxc_epdc_fb_pan_display(var, info);
	up_read(&fb_data->callers);
	return ret;
}

static int epdc_call_ioctl(struct fb_info *info, unsigned int cmd, unsigned long arg)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret;

	if (!epdc_call_begin(fb_data))
		return -ENXIO;
	ret = mxc_epdc_fb_ioctl(info, cmd, arg);
	up_read(&fb_data->callers);
	return ret;
}

static int epdc_call_mmap(struct fb_info *info, struct vm_area_struct *vma)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret;

	if (!epdc_call_begin(fb_data))
		return -ENXIO;
	ret = mxc_epdc_fb_mmap(info, vma);
	up_read(&fb_data->callers);
	return ret;
}

static int epdc_call_blank(int blank, struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret;

	if (!epdc_call_begin(fb_data))
		return -ENXIO;
	ret = mxc_epdc_fb_blank(blank, info);
	up_read(&fb_data->callers);
	return ret;
}

/* Native fb_info/file references also retain mappings after fd close. */
static void mxc_epdc_fb_destroy(struct fb_info *info)
{
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	struct device *dev = fb_data->dev;

	if (info->screen_base)
		dma_free_wc(dev, fb_data->map_size, info->screen_base,
			    fb_data->phys_start);
	framebuffer_release(info);
	put_device(dev);
}

static struct fb_ops mxc_epdc_fb_ops = {
	.owner = THIS_MODULE,
	.fb_check_var = epdc_call_check_var,
	.fb_set_par = epdc_call_set_par,
	.fb_setcmap = epdc_call_setcmap,
	.fb_setcolreg = epdc_call_setcolreg,
	.fb_pan_display = epdc_call_pan_display,
	.fb_ioctl = epdc_call_ioctl,
	.fb_mmap = epdc_call_mmap,
	.fb_destroy = mxc_epdc_fb_destroy,
	.fb_blank = epdc_call_blank,
	.fb_fillrect = cfb_fillrect,
	.fb_copyarea = cfb_copyarea,
	.fb_imageblit = cfb_imageblit,
};

#ifdef CONFIG_FB_MXC_EINK_AUTO_UPDATE_MODE
static struct fb_deferred_io mxc_epdc_fb_defio = {
	.delay = HZ,
	.deferred_io = mxc_epdc_fb_deferred_io,
};
#endif

static void epdc_done_work_func(struct work_struct *work)
{
	struct mxc_epdc_fb_data *fb_data =
		container_of(work, struct mxc_epdc_fb_data,
			epdc_done_work.work);
	epdc_powerdown(fb_data);
}


static bool is_free_list_full(struct mxc_epdc_fb_data *fb_data)
{
	int count = 0;
	struct update_data_list *plist;

	/* Count buffers in free buffer list */
	list_for_each_entry(plist, &fb_data->upd_buf_free_list, list)
		count++;

	/* Check to see if all buffers are in this list */
	if (count == fb_data->max_num_updates)
		return true;
	else
		return false;
}

/* Fresh LUT completion ends fixed mode0, not panel readiness or DMA ownership. */
static bool epdc_handle_init_irq(struct mxc_epdc_fb_data *fb_data)
{
	if (!READ_ONCE(fb_data->in_init))
		return false;
	if (__raw_readl(EPDC_IRQ) & EPDC_IRQ_TCE_UNDERRUN_IRQ) {
		dev_err_ratelimited(fb_data->dev, "Mode0 TCE underrun\n");
		__raw_writel(EPDC_IRQ_TCE_UNDERRUN_IRQ, EPDC_IRQ_CLEAR);
	}
	if (epdc_is_working_buffer_complete()) {
		epdc_working_buf_intr(false);
		epdc_clear_working_buf_irq();
		set_bit(0, &fb_data->init_irqs);
	}
	if (epdc_is_lut_complete(fb_data->rev, 0)) {
		epdc_lut_complete_intr(fb_data->rev, 0, false);
		epdc_clear_lut_complete_irq(fb_data->rev, 0);
		set_bit(1, &fb_data->init_irqs);
		complete(&fb_data->mode0_done);
	}
	return true;
}

static irqreturn_t mxc_epdc_irq_handler(int irq, void *dev_id)
{
	struct mxc_epdc_fb_data *fb_data = dev_id;
	u32 ints_fired, luts1_ints_fired, luts2_ints_fired;

	if (READ_ONCE(fb_data->stopping))
		return IRQ_HANDLED;

	/*
	 * If we just completed one-time panel init, bypass
	 * queue handling, clear interrupt and return
	 */
	if (epdc_handle_init_irq(fb_data))
		return IRQ_HANDLED;

	ints_fired = __raw_readl(EPDC_IRQ_MASK) & __raw_readl(EPDC_IRQ);
	if (fb_data->rev < 20) {
		luts1_ints_fired = 0;
		luts2_ints_fired = 0;
	} else {
		luts1_ints_fired = __raw_readl(EPDC_IRQ_MASK1) & __raw_readl(EPDC_IRQ1);
		luts2_ints_fired = __raw_readl(EPDC_IRQ_MASK2) & __raw_readl(EPDC_IRQ2);
	}

	if (!(ints_fired || luts1_ints_fired || luts2_ints_fired))
		return IRQ_HANDLED;

	if (__raw_readl(EPDC_IRQ) & EPDC_IRQ_TCE_UNDERRUN_IRQ) {
		dev_err(fb_data->dev,
			"TCE underrun! Will continue to update panel\n");
		/* Clear TCE underrun IRQ */
		__raw_writel(EPDC_IRQ_TCE_UNDERRUN_IRQ, EPDC_IRQ_CLEAR);
	}

	/* Check if we are waiting on EOF to sync a new update submission */
	if (epdc_signal_eof()) {
		epdc_eof_intr(false);
		epdc_clear_eof_irq();
		complete(&fb_data->eof_event);
	}

	/*
	 * Workaround for EPDC v2.0/v2.1 errata: Must read collision status
	 * before clearing IRQ, or else collision status for bits 16:63
	 * will be automatically cleared.  So we read it here, and there is
	 * no conflict with using it in epdc_intr_work_func since the
	 * working buffer processing flow is strictly sequential (i.e.,
	 * only one WB processing done at a time, so the data grabbed
	 * here should be up-to-date and accurate when the WB processing
	 * completes.  Also, note that there is no impact to other versions
	 * of EPDC by reading LUT status here.
	 */
	if (fb_data->cur_update != NULL)
		fb_data->epdc_colliding_luts = epdc_get_colliding_luts(fb_data->rev);

	/* Clear the interrupt mask for any interrupts signalled */
	__raw_writel(ints_fired, EPDC_IRQ_MASK_CLEAR);
	__raw_writel(luts1_ints_fired, EPDC_IRQ_MASK1_CLEAR);
	__raw_writel(luts2_ints_fired, EPDC_IRQ_MASK2_CLEAR);

	dev_dbg(fb_data->dev, "EPDC interrupts fired = 0x%x, "
		"LUTS1 fired = 0x%x, LUTS2 fired = 0x%x\n",
		ints_fired, luts1_ints_fired, luts2_ints_fired);

	queue_work(fb_data->epdc_intr_workqueue,
		&fb_data->epdc_intr_work);

	return IRQ_HANDLED;
}

static void epdc_intr_work_func(struct work_struct *work)
{
	struct mxc_epdc_fb_data *fb_data =
		container_of(work, struct mxc_epdc_fb_data, epdc_intr_work);
	struct update_data_list *collision_update, *next_update;
	struct mxcfb_rect *next_upd_region;
	struct update_marker_data *next_marker;
	struct update_marker_data *temp;
	int temp_index;
	u64 temp_mask;
	u32 lut;
	bool ignore_collision = false;
	int i;
	bool wb_lut_done = false;
	bool free_update = true;
	int next_lut, epdc_next_lut_15, ret;
	u32 epdc_luts_active, epdc_wb_busy, epdc_luts_avail, epdc_lut_cancelled;
	u32 epdc_collision;
	u64 epdc_irq_stat;
	bool epdc_waiting_on_wb;
	u32 coll_coord, coll_size;
	struct mxcfb_rect coll_region;

	/* Protect access to buffer queues and to update HW */
	mutex_lock(&fb_data->queue_mutex);
	if (READ_ONCE(fb_data->stopping)) {
		mutex_unlock(&fb_data->queue_mutex);
		return;
	}

	/* Capture EPDC status one time to limit exposure to race conditions */
	epdc_luts_active = epdc_any_luts_active(fb_data->rev);
	epdc_wb_busy = epdc_is_working_buffer_busy();

	/*XXX unsupport update cancelled in external mode temporarily */
	if (fb_data->epdc_wb_mode)
		epdc_lut_cancelled = 0;
	else
		epdc_lut_cancelled = epdc_is_lut_cancelled();

	if (fb_data->epdc_wb_mode)
		epdc_luts_avail = epdc_any_luts_real_available();
	else
		epdc_luts_avail = epdc_any_luts_available();

	if (fb_data->epdc_wb_mode)
		epdc_collision = fb_data->col_info.pixel_cnt ? 1 : 0;
	else
		epdc_collision = epdc_is_collision();

	if (fb_data->rev < 20)
		epdc_irq_stat = __raw_readl(EPDC_IRQ);
	else
		epdc_irq_stat = (u64)__raw_readl(EPDC_IRQ1) |
			((u64)__raw_readl(EPDC_IRQ2) << 32);
	epdc_waiting_on_wb = (fb_data->cur_update != NULL) ? true : false;

	/* Free any LUTs that have completed */
	for (i = 0; i < fb_data->num_luts; i++) {
		if ((epdc_irq_stat & (1ULL << i)) == 0)
			continue;

		dev_dbg(fb_data->dev, "LUT %d completed\n", i);

		/* Disable IRQ for completed LUT */
		epdc_lut_complete_intr(fb_data->rev, i, false);

		/*
		 * Go through all updates in the collision list and
		 * unmask any updates that were colliding with
		 * the completed LUT.
		 */
		list_for_each_entry(collision_update,
				    &fb_data->upd_buf_collision_list, list) {
			collision_update->collision_mask =
			    collision_update->collision_mask & ~(1ULL << i);
		}

		epdc_clear_lut_complete_irq(fb_data->rev, i);

		fb_data->luts_complete_wb |= 1ULL << i;
		if (i != 0)
			fb_data->luts_complete |= 1ULL << i;

		fb_data->lut_update_order[i] = 0;

		/* Signal completion if submit workqueue needs a LUT */
		if (fb_data->waiting_for_lut) {
			complete(&fb_data->update_res_free);
			fb_data->waiting_for_lut = false;
		}

		/* Signal completion if LUT15 free and is needed */
		if (fb_data->waiting_for_lut15 && (i == 15)) {
			complete(&fb_data->lut15_free);
			fb_data->waiting_for_lut15 = false;
		}

		/* Detect race condition where WB and its LUT complete
		   (i.e. full update completes) in one swoop */
		if (epdc_waiting_on_wb &&
			(i == fb_data->cur_update->lut_num))
			wb_lut_done = true;

		/* Signal completion if anyone waiting on this LUT */
		if (!wb_lut_done)
			list_for_each_entry_safe(next_marker, temp,
				&fb_data->full_marker_list,
				full_list) {
				if (next_marker->lut_num != i)
					continue;

				/* Found marker to signal - remove from list */

#if defined(CONFIG_LAB126)
				if (mxc_epdc_debugging && next_marker->update_marker) {
					long long end_time = timeofday_msec();
					printk(KERN_INFO "mxc_epdc_fb: [%d] update end marker=%u, end time=%lld, time taken=%lld ms\n",
						next_marker->update_marker, next_marker->update_marker, end_time, end_time - next_marker->start_time);
				}

				/* update the completed update store */
				mutex_lock(&fb_data->marker_store.store_mutex);
				fb_data->marker_store.marker[fb_data->marker_store.tail] = next_marker->update_marker;
				fb_data->marker_store.tail = (fb_data->marker_store.tail + 1) % MAX_NUM_PENDING_UPDATES;
				if (fb_data->marker_store.num_marker < MAX_NUM_PENDING_UPDATES) {
					fb_data->marker_store.num_marker++;
				}
				if (fb_data->marker_store.tail == fb_data->marker_store.head) {
					fb_data->marker_store.head = (fb_data->marker_store.head + 1) % MAX_NUM_PENDING_UPDATES;
				}
				mutex_unlock(&fb_data->marker_store.store_mutex);

#endif

				/* Signal completion of update */
				dev_dbg(fb_data->dev, "Signaling marker %d\n",
					next_marker->update_marker);
				epdc_marker_complete(fb_data, next_marker, 0, true);
			}
	}

	/* Check to see if all updates have completed */
	if (list_empty(&fb_data->upd_pending_list) &&
		is_free_list_full(fb_data) &&
		!epdc_waiting_on_wb &&
		!epdc_luts_active) {

		fb_data->updates_active = false;

		if (fb_data->pwrdown_delay != FB_POWERDOWN_DISABLE) {
			unsigned int msdelay;
			/*
			 * Set variable to prevent overlapping
			 * enable/disable requests
			 */
			msdelay = fb_data->pwrdown_delay;
			if(msdelay==0)
				msdelay = FB_POWERDOWN_DELAY_MIN_MS;
			mutex_lock(&fb_data->power_mutex);
			fb_data->powering_down = true;

			/* Schedule task to disable EPDC HW until next update */
			hrtimer_cancel(&fb_data->vcom_timer);
			cancel_delayed_work(&fb_data->epdc_done_work);
			schedule_delayed_work(&fb_data->epdc_done_work,
				msecs_to_jiffies(msdelay));
			mutex_unlock(&fb_data->power_mutex);

			/* Reset counter to reduce chance of overflow */
			fb_data->order_cnt = 0;
		}

		if (fb_data->waiting_for_idle)
			complete(&fb_data->updates_done);
	}

	/* Is Working Buffer busy? */
	if (epdc_wb_busy) {
		/* Can't submit another update until WB is done */
		mutex_unlock(&fb_data->queue_mutex);
		return;
	}

	/*
	 * Were we waiting on working buffer?
	 * If so, update queues and check for collisions
	 */
	if (epdc_waiting_on_wb) {
		dev_dbg(fb_data->dev, "\nWorking buffer completed\n");

		/* Signal completion if submit workqueue was waiting on WB */
		if (fb_data->waiting_for_wb) {
			complete(&fb_data->update_res_free);
			fb_data->waiting_for_wb = false;
		}

		if (fb_data->cur_update->update_desc->upd_data.flags
			& EPDC_FLAG_TEST_COLLISION) {
			/* This was a dry run to test for collision */

			/* Signal marker */
			list_for_each_entry_safe(next_marker, temp,
				&fb_data->full_marker_list,
				full_list) {
				if (next_marker->lut_num != DRY_RUN_NO_LUT)
					continue;

				if (epdc_collision)
					next_marker->collision_test = true;
				else
					next_marker->collision_test = false;

				dev_dbg(fb_data->dev,
					"In IRQ, collision_test = %d\n",
					next_marker->collision_test);

				/* Found marker to signal - remove from list */

				/* Signal completion of update */
				dev_dbg(fb_data->dev, "Signaling marker "
					"for dry-run - %d\n",
					next_marker->update_marker);
				epdc_marker_complete(fb_data, next_marker, 0, false);
			}
			memset(&fb_data->col_info, 0x0, sizeof(struct pxp_collision_info));
		} else if (epdc_lut_cancelled && !epdc_collision) {
			/*
			* Note: The update may be cancelled (void) if all
			* pixels collided. In that case we handle it as a
			* collision, not a cancel.
			*/

			/* Clear LUT status (might be set if no AUTOWV used) */

			/*
			 * Disable and clear IRQ for the LUT used.
			 * Even though LUT is cancelled in HW, the LUT
			 * complete bit may be set if AUTOWV not used.
			 */
			epdc_lut_complete_intr(fb_data->rev,
					fb_data->cur_update->lut_num, false);
			epdc_clear_lut_complete_irq(fb_data->rev,
					fb_data->cur_update->lut_num);

			fb_data->lut_update_order[fb_data->cur_update->lut_num] = 0;

			/* Signal completion if submit workqueue needs a LUT */
			if (fb_data->waiting_for_lut) {
				complete(&fb_data->update_res_free);
				fb_data->waiting_for_lut = false;
			}

			list_for_each_entry_safe(next_marker, temp,
				&fb_data->cur_update->update_desc->upd_marker_list,
				upd_list) {

				/* Del from per-update & full list */


				/* Signal completion of update */
				dev_dbg(fb_data->dev,
					"Signaling marker (cancelled) %d\n",
					next_marker->update_marker);
				/* A hardware void update preserves successful completion. */
				epdc_marker_complete(fb_data, next_marker, 0, false);
			}
		} else if (epdc_collision) {
			/* Real update (no dry-run), collision occurred */

			/* Check list of colliding LUTs, and add to our collision mask */
			if (fb_data->epdc_wb_mode)
				fb_data->epdc_colliding_luts = (u64)fb_data->col_info.victim_luts[0] |
					(((u64)fb_data->col_info.victim_luts[1]) << 32);

			fb_data->cur_update->collision_mask =
			    fb_data->epdc_colliding_luts;

			/* Clear collisions that completed since WB began */
			fb_data->cur_update->collision_mask &=
				~fb_data->luts_complete_wb;

			dev_dbg(fb_data->dev, "Collision mask = 0x%llx\n",
			       fb_data->epdc_colliding_luts);

			/* For EPDC 2.0 and later, minimum collision bounds
			   are provided by HW.  Recompute new bounds here. */
			if ((fb_data->upd_scheme != UPDATE_SCHEME_SNAPSHOT)
				&& (fb_data->rev >= 20)) {
				u32 xres, yres, rotate;
				struct mxcfb_rect adj_update_region;
				struct mxcfb_rect *cur_upd_rect =
					&fb_data->cur_update->update_desc->upd_data.update_region;

				if (fb_data->epdc_wb_mode) {
					adjust_coordinates(fb_data->epdc_fb_var.xres,
						fb_data->epdc_fb_var.yres, fb_data->epdc_fb_var.rotate,
						cur_upd_rect, &adj_update_region);

					coll_region.left = fb_data->col_info.rect_min_x + adj_update_region.left;
					coll_region.top  = fb_data->col_info.rect_min_y + adj_update_region.top;
					coll_region.width  = fb_data->col_info.rect_max_x - fb_data->col_info.rect_min_x + 1;
					coll_region.height = fb_data->col_info.rect_max_y - fb_data->col_info.rect_min_y + 1;
					memset(&fb_data->col_info, 0x0, sizeof(struct pxp_collision_info));
				} else {
				/* Get collision region coords from EPDC */
					coll_coord = __raw_readl(EPDC_UPD_COL_CORD);
					coll_size = __raw_readl(EPDC_UPD_COL_SIZE);
					coll_region.left =
						(coll_coord & EPDC_UPD_COL_CORD_XCORD_MASK)
						>> EPDC_UPD_COL_CORD_XCORD_OFFSET;
					coll_region.top =
						(coll_coord & EPDC_UPD_COL_CORD_YCORD_MASK)
						>> EPDC_UPD_COL_CORD_YCORD_OFFSET;
					coll_region.width =
						(coll_size & EPDC_UPD_COL_SIZE_WIDTH_MASK)
						>> EPDC_UPD_COL_SIZE_WIDTH_OFFSET;
					coll_region.height =
						(coll_size & EPDC_UPD_COL_SIZE_HEIGHT_MASK)
						>> EPDC_UPD_COL_SIZE_HEIGHT_OFFSET;
				}
				dev_dbg(fb_data->dev, "Coll region: l = %d, "
					"t = %d, w = %d, h = %d\n",
					coll_region.left, coll_region.top,
					coll_region.width, coll_region.height);

				/* Convert coords back to orig orientation */
				switch (fb_data->epdc_fb_var.rotate) {
				case FB_ROTATE_CW:
					xres = fb_data->epdc_fb_var.yres;
					yres = fb_data->epdc_fb_var.xres;
					rotate = FB_ROTATE_CCW;
					break;
				case FB_ROTATE_UD:
					xres = fb_data->epdc_fb_var.xres;
					yres = fb_data->epdc_fb_var.yres;
					rotate = FB_ROTATE_UD;
					break;
				case FB_ROTATE_CCW:
					xres = fb_data->epdc_fb_var.yres;
					yres = fb_data->epdc_fb_var.xres;
					rotate = FB_ROTATE_CW;
					break;
				default:
					xres = fb_data->epdc_fb_var.xres;
					yres = fb_data->epdc_fb_var.yres;
					rotate = FB_ROTATE_UR;
					break;
				}
				adjust_coordinates(xres, yres, rotate,
						&coll_region, cur_upd_rect);

				dev_dbg(fb_data->dev, "Adj coll region: l = %d, "
					"t = %d, w = %d, h = %d\n",
					cur_upd_rect->left, cur_upd_rect->top,
					cur_upd_rect->width,
					cur_upd_rect->height);
			}

			/*
			 * If we collide with newer updates, then
			 * we don't need to re-submit the update. The
			 * idea is that the newer updates should take
			 * precedence anyways, so we don't want to
			 * overwrite them.
			 */
			for (temp_mask = fb_data->cur_update->collision_mask, lut = 0;
				temp_mask != 0;
				lut++, temp_mask = temp_mask >> 1) {
				if (!(temp_mask & 0x1))
					continue;

				if (fb_data->lut_update_order[lut] >=
					fb_data->cur_update->update_desc->update_order) {
					dev_dbg(fb_data->dev,
						"Ignoring collision with"
						"newer update.\n");
					ignore_collision = true;
					break;
				}
			}

			if (!ignore_collision) {
				free_update = false;
				/*
				 * If update has markers, clear the LUTs to
				 * avoid signalling that they have completed.
				 */
				list_for_each_entry_safe(next_marker, temp,
					&fb_data->cur_update->update_desc->upd_marker_list,
					upd_list)
					next_marker->lut_num = INVALID_LUT;

				/* Move to collision list */
				list_add_tail(&fb_data->cur_update->list,
					 &fb_data->upd_buf_collision_list);
			}
		}

#if defined(CONFIG_LAB126)
		/*
		 * The update has made it to the working buffer.
		 * Signal anyone waiting on the submission
		 */
		if (!list_empty(&fb_data->cur_update->update_desc->upd_marker_list)) {
			list_for_each_entry_safe(next_marker, temp, &fb_data->cur_update->update_desc->upd_marker_list, 	upd_list) {
				if (next_marker->update_marker != 0) {
					epdc_marker_submit(next_marker);
				}
			}
		}
#endif

		/* Do we need to free the current update descriptor? */
		if (free_update) {
			/* Handle condition where WB & LUT are both complete */
			if (wb_lut_done)
				list_for_each_entry_safe(next_marker, temp,
					&fb_data->cur_update->update_desc->upd_marker_list,
					upd_list) {

					/* Del from per-update & full list */

#if defined(CONFIG_LAB126)
					if (mxc_epdc_debugging && next_marker->update_marker) {
						long long end_time = timeofday_msec();
						printk(KERN_INFO "mxc_epdc_fb: [%d] update end marker=%u, end time=%lld, time taken=%lld ms\n",
							next_marker->update_marker, next_marker->update_marker, end_time, end_time - next_marker->start_time);
					}

					/* update the completed update store */
					mutex_lock(&fb_data->marker_store.store_mutex);
					fb_data->marker_store.marker[fb_data->marker_store.tail] = next_marker->update_marker;
					fb_data->marker_store.tail = (fb_data->marker_store.tail + 1) % MAX_NUM_PENDING_UPDATES;
					if (fb_data->marker_store.num_marker < MAX_NUM_PENDING_UPDATES) {
						fb_data->marker_store.num_marker++;
					}
					if (fb_data->marker_store.tail == fb_data->marker_store.head) {
						fb_data->marker_store.head = (fb_data->marker_store.head + 1) % MAX_NUM_PENDING_UPDATES;
					}
					mutex_unlock(&fb_data->marker_store.store_mutex);
#endif

					/* Signal completion of update */
					dev_dbg(fb_data->dev,
						"Signaling marker (wb) %d\n",
						next_marker->update_marker);
					epdc_marker_complete(fb_data, next_marker, 0, true);
				}

			list_for_each_entry_safe(next_marker, temp,
				&fb_data->cur_update->update_desc->upd_marker_list, upd_list)
				list_del_init(&next_marker->upd_list);

			/* Free marker list and update descriptor */
			kfree(fb_data->cur_update->update_desc);
			fb_data->cur_update->update_desc = NULL;

			/* Add to free buffer list */
			list_add_tail(&fb_data->cur_update->list,
				 &fb_data->upd_buf_free_list);

			/* Check to see if all updates have completed */
			if (list_empty(&fb_data->upd_pending_list) &&
				is_free_list_full(fb_data) &&
				!epdc_luts_active) {

				fb_data->updates_active = false;

				if (fb_data->pwrdown_delay !=
						FB_POWERDOWN_DISABLE) {
					unsigned int  msdelay = 0;
					msdelay = fb_data->pwrdown_delay;
					if(msdelay==0)
						msdelay = FB_POWERDOWN_DELAY_MIN_MS;

					/*
					 * Set variable to prevent overlapping
					 * enable/disable requests
					 */

					mutex_lock(&fb_data->power_mutex);
					fb_data->powering_down = true;

					/* Schedule EPDC disable */
					hrtimer_cancel(&fb_data->vcom_timer);
					cancel_delayed_work(&fb_data->epdc_done_work);
					schedule_delayed_work(&fb_data->epdc_done_work,
						msecs_to_jiffies(msdelay));
					mutex_unlock(&fb_data->power_mutex);

					/* Reset counter to reduce chance of overflow */
					fb_data->order_cnt = 0;
				}

				if (fb_data->waiting_for_idle)
					complete(&fb_data->updates_done);
			}
		}

		/* Clear current update */
		fb_data->cur_update = NULL;

		/* Clear IRQ for working buffer */
		epdc_working_buf_intr(false);
		epdc_clear_working_buf_irq();
	}

	if (fb_data->upd_scheme != UPDATE_SCHEME_SNAPSHOT) {
		/* Queued update scheme processing */

		/* Schedule task to submit collision and pending update */
		if (!fb_data->powering_down)
			queue_work(fb_data->epdc_submit_workqueue,
				&fb_data->epdc_submit_work);

		/* Release buffer queues */
		mutex_unlock(&fb_data->queue_mutex);
#if defined(CONFIG_LAB126)
		if (fb_data->marker_store.num_marker > 0) {
			wake_up_interruptible(&wq);
		}
#endif

		return;
	}

	/* Snapshot update scheme processing */

	/* Check to see if any LUTs are free */
	if (!epdc_luts_avail) {
		dev_dbg(fb_data->dev, "No luts available.\n");
		mutex_unlock(&fb_data->queue_mutex);
		return;
	}

next_snapshot_update:
	if (READ_ONCE(fb_data->stopping)) {
		mutex_unlock(&fb_data->queue_mutex);
		return;
	}
	next_update = NULL;

	/*
	 * Are any of our collision updates able to go now?
	 * Go through all updates in the collision list and check to see
	 * if the collision mask has been fully cleared
	 */
	list_for_each_entry(collision_update,
			    &fb_data->upd_buf_collision_list, list) {

		if (collision_update->collision_mask != 0)
			continue;

		dev_dbg(fb_data->dev, "A collision update is ready to go!\n");
		/*
		 * We have a collision cleared, so select it
		 * and we will retry the update
		 */
		next_update = collision_update;
		list_del_init(&next_update->list);
		break;
	}

	/*
	 * If we didn't find a collision update ready to go,
	 * we try to grab one from the update queue
	 */
	if (next_update == NULL) {
		/* Is update list empty? */
		if (list_empty(&fb_data->upd_buf_queue)) {
			dev_dbg(fb_data->dev, "No pending updates.\n");

			/* No updates pending, so we are done */
			mutex_unlock(&fb_data->queue_mutex);
			return;
		} else {
			dev_dbg(fb_data->dev, "Found a pending update!\n");

			/* Process next item in update list */
			next_update =
			    list_entry(fb_data->upd_buf_queue.next,
				       struct update_data_list, list);
			list_del_init(&next_update->list);
		}
	}

	epdc_next_lut_15 = epdc_choose_next_lut(fb_data, &next_lut);
	if (epdc_next_lut_15 < 0) {
		epdc_discard_update(fb_data, next_update, epdc_next_lut_15);
		goto next_snapshot_update;
	}
	/* Check to see if there is a valid LUT to use */
	if (epdc_next_lut_15 > 0 && fb_data->tce_prevent && (fb_data->rev < 20)) {
		dev_dbg(fb_data->dev, "Must wait for LUT15\n");
		list_add_tail(&next_update->list, &fb_data->upd_buf_queue);
		mutex_unlock(&fb_data->queue_mutex);
		return;
	}

	/* Use LUT selected above */
	next_update->lut_num = next_lut;

	next_upd_region = &next_update->update_desc->upd_data.update_region;
	fb_data->luts_complete_wb = 0;
	if (fb_data->epdc_wb_mode) {
		ret = epdc_working_buffer_update(fb_data, next_update,
				next_upd_region);
		if (ret) {
			epdc_discard_update(fb_data, next_update, ret);
			goto next_snapshot_update;
		}
	}
	fb_data->cur_update = next_update;

	/* Associate LUT with update markers */
	list_for_each_entry_safe(next_marker, temp,
		&next_update->update_desc->upd_marker_list, upd_list)
		next_marker->lut_num = next_update->lut_num;

	/* Mark LUT as containing new update */
	fb_data->lut_update_order[next_update->lut_num] =
		next_update->update_desc->update_order;

	/* Enable Collision and WB complete IRQs */
	epdc_working_buf_intr(true);
	epdc_lut_complete_intr(fb_data->rev, next_update->lut_num, true);

	/* Program EPDC update to process buffer */


	if (next_update->update_desc->upd_data.temp
		!= TEMP_USE_AMBIENT) {
		temp_index = mxc_epdc_fb_get_temp_index(fb_data,
			next_update->update_desc->upd_data.temp);
		epdc_set_temp(temp_index);
	} else
		epdc_set_temp(fb_data->temp_index);
	epdc_set_update_addr(next_update->phys_addr +
				next_update->update_desc->epdc_offs);
	epdc_set_update_coord(next_upd_region->left, next_upd_region->top);
	epdc_set_update_dimensions(next_upd_region->width,
				   next_upd_region->height);
	if (fb_data->rev > 20)
		epdc_set_update_stride(next_update->update_desc->epdc_stride);
	if (fb_data->wv_modes_update &&
		(next_update->update_desc->upd_data.waveform_mode
			== WAVEFORM_MODE_AUTO)) {
		epdc_set_update_waveform(&fb_data->wv_modes);
		fb_data->wv_modes_update = false;
	}

	epdc_submit_update(next_update->lut_num,
			   next_update->update_desc->upd_data.waveform_mode,
			   next_update->update_desc->upd_data.update_mode,
			   false, false, 0);

	/* Release buffer queues */
	mutex_unlock(&fb_data->queue_mutex);

	return;
}

static int draw_mode0(struct mxc_epdc_fb_data *fb_data)
{
	struct fb_var_screeninfo *screeninfo = &fb_data->epdc_fb_var;
	u32 xres, yres;

	epdc_working_buf_intr(false);
	epdc_lut_complete_intr(fb_data->rev, 0, false);
	synchronize_irq(fb_data->epdc_irq);
	epdc_clear_working_buf_irq();
	epdc_clear_lut_complete_irq(fb_data->rev, 0);
	reinit_completion(&fb_data->mode0_done);
	WRITE_ONCE(fb_data->init_irqs, 0);
	WRITE_ONCE(fb_data->in_init, true);
	epdc_working_buf_intr(true);
	epdc_lut_complete_intr(fb_data->rev, 0, true);

	/* Use unrotated (native) width/height */
	if ((screeninfo->rotate == FB_ROTATE_CW) ||
		(screeninfo->rotate == FB_ROTATE_CCW)) {
		xres = screeninfo->yres;
		yres = screeninfo->xres;
	} else {
		xres = screeninfo->xres;
		yres = screeninfo->yres;
	}

	/* Program EPDC update to process buffer */
	epdc_set_update_addr(fb_data->phys_start);
	epdc_set_update_coord(0, 0);
	epdc_set_update_dimensions(xres, yres);
	if (fb_data->rev > 20)
		epdc_set_update_stride(0);
	epdc_submit_update(0, fb_data->wv_modes.mode_init, UPDATE_MODE_FULL,
		false, true, 0xFF);

	if (!wait_for_completion_timeout(&fb_data->mode0_done,
					 msecs_to_jiffies(4000))) {
		dev_err(fb_data->dev,
			"ereaderos_epdc_mode0_timeout seen=%lx ctrl=%#x irq=%#x mask=%#x irq1=%#x mask1=%#x status=%#x luts=%#x\n",
			READ_ONCE(fb_data->init_irqs), __raw_readl(EPDC_CTRL),
			__raw_readl(EPDC_IRQ), __raw_readl(EPDC_IRQ_MASK),
			fb_data->rev >= 20 ? __raw_readl(EPDC_IRQ1) : 0,
			fb_data->rev >= 20 ? __raw_readl(EPDC_IRQ_MASK1) : 0,
			__raw_readl(EPDC_STATUS), __raw_readl(EPDC_STATUS_LUTS));
		WRITE_ONCE(fb_data->hw_init_error, -ETIMEDOUT);
		return -ETIMEDOUT;
	}
	/* Retain init IRQ ownership until pending causes have been drained. */
	epdc_working_buf_intr(false);
	epdc_lut_complete_intr(fb_data->rev, 0, false);
	synchronize_irq(fb_data->epdc_irq);
	epdc_clear_working_buf_irq();
	epdc_clear_lut_complete_irq(fb_data->rev, 0);
	/* Admission guards only; the caller still owns all controller memory. */
	if (epdc_is_working_buffer_busy() || epdc_any_luts_active(fb_data->rev)) {
		WRITE_ONCE(fb_data->hw_init_error, -EIO);
		return -EIO;
	}
	WRITE_ONCE(fb_data->in_init, false);
	return 0;
}


/* The caller owns display quiescence. Candidate allocations never replace live
 * waveform owners until the whole input has passed validation. */
static void mxc_epdc_release_waveform(struct mxc_epdc_fb_data *state)
{
	state->pxp_conf.proc_data.reagl_params_valid = false;
	state->pxp_conf.proc_data.reagl_sft = 0;
	state->pxp_conf.proc_data.reagl_asv = 0;
	kfree(state->temp_range_bounds);
	kfree(state->waveform_acd_buffer);
	kfree(state->waveform_vcd_buffer);
#ifdef CONFIG_LAB126
	kfree(state->wv_header);
#endif
	if (state->waveform_buffer_virt)
		dma_free_coherent(state->dev, state->waveform_buffer_size,
			state->waveform_buffer_virt, state->waveform_buffer_phys);
	state->temp_range_bounds = NULL;
	state->trt_entries = 0;
	state->temp_index = 0;
	state->waveform_acd_buffer = NULL;
	state->waveform_vcd_buffer = NULL;
	state->waveform_acd_size = 0;
	state->waveform_vcd_size = 0;
	state->waveform_buffer_virt = NULL;
	state->waveform_buffer_phys = 0;
	state->waveform_buffer_size = 0;
	state->waveform_is_advanced = false;
	state->waveform_magic_number = 0;
	state->waveform_mc = 0;
	state->waveform_trc = 0;
#ifdef CONFIG_LAB126
	state->wv_header = NULL;
	state->wv_header_size = 0;
#endif
}

static int mxc_epdc_prepare_waveform(struct mxc_epdc_fb_data *fb_data,
				   const void *data, size_t size)
{
	struct waveform_data_header header;
	struct mxc_epdc_fb_data *next;
	size_t offset, entries;
	int ret = -ENOMEM;

	/* Failed startup may still own the currently programmed waveform. */
	if (READ_ONCE(fb_data->hw_init_error))
		return READ_ONCE(fb_data->hw_init_error);

	if (!data || size < sizeof(header) || size > 4 * 1024 * 1024)
		return -EINVAL;
	/* Header input need not be naturally aligned. */
	memcpy(&header, data, sizeof(header));
	entries = header.trc + 1;
	offset = sizeof(header) + entries + 1;
	if (offset >= size || header.advanced_wfm_flags > 3)
		return -EINVAL;

	next = kzalloc(sizeof(*next), GFP_KERNEL);
	if (!next)
		return -ENOMEM;
	next->dev = fb_data->dev;
	next->trt_entries = entries;
	next->temp_range_bounds = kmalloc(entries, GFP_KERNEL);
	if (!next->temp_range_bounds)
		goto failed;
	memcpy(next->temp_range_bounds, (const u8 *)data + sizeof(header), entries);
	next->temp_index = mxc_epdc_fb_get_temp_index(next, DEFAULT_TEMP);
	next->waveform_buffer_size = size - offset;
	next->waveform_buffer_virt = dma_alloc_coherent(next->dev,
		next->waveform_buffer_size, &next->waveform_buffer_phys,
		GFP_DMA | GFP_KERNEL);
	if (!next->waveform_buffer_virt)
		goto failed;
	memcpy(next->waveform_buffer_virt, (const u8 *)data + offset, size - offset);
#ifdef CONFIG_LAB126
	next->wv_header = kmalloc(offset, GFP_KERNEL);
	if (!next->wv_header)
		goto failed;
	next->wv_header_size = offset;
	memcpy(next->wv_header, data, offset);
#endif
	next->waveform_is_advanced = header.advanced_wfm_flags != 0;
	if (next->waveform_is_advanced) {
		ret = epdc_parse_awf_data(next, &header,
					(u8 *)next->waveform_buffer_virt);
		if (ret)
			goto failed;
	}

	/* No fallible operation remains. Transfer only waveform state, never locks
	 * or unrelated device state from the temporary owner. */
	mxc_epdc_release_waveform(fb_data);
	fb_data->trt_entries = next->trt_entries;
	fb_data->temp_range_bounds = next->temp_range_bounds;
	fb_data->temp_index = next->temp_index;
	fb_data->waveform_buffer_virt = next->waveform_buffer_virt;
	fb_data->waveform_buffer_phys = next->waveform_buffer_phys;
	fb_data->waveform_buffer_size = next->waveform_buffer_size;
	fb_data->waveform_is_advanced = next->waveform_is_advanced;
	fb_data->waveform_acd_buffer = next->waveform_acd_buffer;
	fb_data->waveform_vcd_buffer = next->waveform_vcd_buffer;
	fb_data->waveform_acd_size = next->waveform_acd_size;
	fb_data->waveform_vcd_size = next->waveform_vcd_size;
	fb_data->waveform_mc = next->waveform_mc;
	fb_data->waveform_trc = next->waveform_trc;
	fb_data->waveform_magic_number = next->waveform_magic_number;
#ifdef CONFIG_LAB126
	fb_data->wv_header = next->wv_header;
	fb_data->wv_header_size = next->wv_header_size;
#endif
	kfree(next);
	return 0;
failed:
	mxc_epdc_release_waveform(next);
	kfree(next);
	return ret;
}

static int mxc_epdc_apply_firmware(const struct firmware *fw,
				  struct mxc_epdc_fb_data *fb_data)
{
	const void *data;
	size_t size;
	int ret;
#ifdef CONFIG_LAB126
	void *mounted = NULL;
#endif
	if (!fw)
		return -ENOENT;
	data = fw->data;
	size = fw->size;
#ifdef CONFIG_LAB126
	mounted = read_mnt_wfm_v2(fb_data, &size);
	if (mounted)
		data = mounted;
	else
		size = fw->size;
#endif
	ret = mxc_epdc_prepare_waveform(fb_data, data, size);
#ifdef CONFIG_LAB126
	vfree(mounted);
#endif
	release_firmware(fw);
	if (ret) {
		dev_err(fb_data->dev, "Invalid or unavailable waveform: %d\n", ret);
		return ret;
	}
#ifdef CONFIG_LAB126
	if (fb_data->waveform_vcd_buffer) {
		fetch_epdc_vdc_04_data(fb_data, fb_data->waveform_mc - 1,
			fb_data->waveform_trc - 1);
		if (fb_data->waveform_mc > 1)
			fetch_epdc_vdc_04_data(fb_data, fb_data->waveform_mc - 2,
				fb_data->waveform_trc - 1);
	}
#endif
	return mxc_epdc_hw_init(fb_data);
}

static void mxc_epdc_fb_fw_handler(const struct firmware *fw, void *context)
{
	struct mxc_epdc_fb_data *fb_data = context;
	int ret;

	if (fw) {
		mxc_epdc_apply_firmware(fw, fb_data);
		return;
	}
	if (fb_data->fw_default_load)
		return;
	fb_data->fw_default_load = true;
	ret = request_firmware_nowait(THIS_MODULE, true,
		"imx/epdc/epdc.fw", fb_data->dev, GFP_KERNEL, fb_data,
		mxc_epdc_fb_fw_handler);
	if (ret)
		dev_err(fb_data->dev, "Fallback waveform request failed: %d\n", ret);
}


/* Success transfers one enabled AXI and pixel clock reference to the caller. */
static int mxc_epdc_enable_init_clocks(struct mxc_epdc_fb_data *fb_data)
{
	struct clk *epdc_parent;
	unsigned long target_pix_clk, epdc_pix_rate;
	long rounded_parent_rate, rounded_pix_clk, expected_parent_rate;
	int ret;

	if (!fb_data->cur_mode || !fb_data->cur_mode->vmode ||
	    IS_ERR_OR_NULL(fb_data->epdc_clk_axi) ||
	    IS_ERR_OR_NULL(fb_data->epdc_clk_pix))
		return -EINVAL;
	target_pix_clk = fb_data->cur_mode->vmode->pixclock;
	if (!target_pix_clk || target_pix_clk > LONG_MAX)
		return -EINVAL;
	ret = clk_prepare_enable(fb_data->epdc_clk_axi);
	if (ret)
		return ret;

	rounded_pix_clk = clk_round_rate(fb_data->epdc_clk_pix, target_pix_clk);
	if (rounded_pix_clk <= 0) {
		ret = rounded_pix_clk ? rounded_pix_clk : -ERANGE;
		goto disable_axi;
	}
	if (rounded_pix_clk > target_pix_clk + target_pix_clk / 100 ||
	    rounded_pix_clk < target_pix_clk - target_pix_clk / 100) {
		epdc_parent = clk_get_parent(fb_data->epdc_clk_pix);
		if (IS_ERR_OR_NULL(epdc_parent)) {
			ret = -ENODEV;
			goto disable_axi;
		}
		rounded_parent_rate = clk_round_rate(epdc_parent, target_pix_clk);
		if (rounded_parent_rate <= 0) {
			ret = rounded_parent_rate ? rounded_parent_rate : -ERANGE;
			goto disable_axi;
		}
		epdc_pix_rate = target_pix_clk;
		/* Positive signed rounding bounds every doubling below ULONG_MAX. */
		while (epdc_pix_rate < rounded_parent_rate)
			epdc_pix_rate *= 2;
		expected_parent_rate = clk_round_rate(epdc_parent, epdc_pix_rate);
		if (expected_parent_rate <= 0) {
			ret = expected_parent_rate ? expected_parent_rate : -ERANGE;
			goto disable_axi;
		}
		ret = clk_set_rate(epdc_parent, epdc_pix_rate);
		if (ret)
			goto disable_axi;
		/* CCF does not propagate provider set_rate errors. */
		if (clk_get_rate(epdc_parent) != expected_parent_rate) {
			ret = -EIO;
			goto disable_axi;
		}
		rounded_pix_clk = clk_round_rate(fb_data->epdc_clk_pix, target_pix_clk);
		if (rounded_pix_clk <= 0) {
			ret = rounded_pix_clk ? rounded_pix_clk : -ERANGE;
			goto disable_axi;
		}
	}
	if (rounded_pix_clk > target_pix_clk + target_pix_clk / 100 ||
	    rounded_pix_clk < target_pix_clk - target_pix_clk / 100) {
		ret = -ERANGE;
		goto disable_axi;
	}
	ret = clk_set_rate(fb_data->epdc_clk_pix, rounded_pix_clk);
	if (ret)
		goto disable_axi;
	if (clk_get_rate(fb_data->epdc_clk_pix) != rounded_pix_clk) {
		ret = -EIO;
		goto disable_axi;
	}
	ret = clk_prepare_enable(fb_data->epdc_clk_pix);
	if (!ret)
		return 0;
disable_axi:
	clk_disable_unprepare(fb_data->epdc_clk_axi);
	return ret;
}

static int mxc_epdc_hw_init(struct mxc_epdc_fb_data *fb_data)
{
	struct mxcfb_update_data update;
	struct mxcfb_update_marker_data upd_marker_data;
	struct fb_var_screeninfo *screeninfo = &fb_data->epdc_fb_var;
	u32 xres, yres;
	int ret;

	if (READ_ONCE(fb_data->hw_init_error))
		return READ_ONCE(fb_data->hw_init_error);
	WRITE_ONCE(fb_data->hw_initializing, true);

	ret = mxc_epdc_enable_init_clocks(fb_data);
	if (ret) {
		fb_data->hw_initializing = false;
		return dev_err_probe(fb_data->dev, ret,
				     "Display clock initialization failed\n");
	}
	ret = epdc_init_sequence(fb_data);

	/* Disable clocks */
	clk_disable_unprepare(fb_data->epdc_clk_pix);
	clk_disable_unprepare(fb_data->epdc_clk_axi);
	if (ret) {
		fb_data->hw_initializing = false;
		return dev_err_probe(fb_data->dev, ret,
				     "Display controller reset failed\n");
	}

	/* Use unrotated (native) width/height */
	if ((screeninfo->rotate == FB_ROTATE_CW) ||
		(screeninfo->rotate == FB_ROTATE_CCW)) {
		xres = screeninfo->yres;
		yres = screeninfo->xres;
	} else {
		xres = screeninfo->xres;
		yres = screeninfo->yres;
	}

	update.update_region.left = 0;
	update.update_region.width = xres;
	update.update_region.top = 0;
	update.update_region.height = yres;
	update.update_mode = UPDATE_MODE_FULL;
	update.waveform_mode = WAVEFORM_MODE_AUTO;
	update.update_marker = INIT_UPDATE_MARKER;
	update.temp = TEMP_USE_AMBIENT;
	update.flags = 0;
	update.dither_mode = 0;

	upd_marker_data.update_marker = update.update_marker;

	ret = mxc_epdc_fb_send_update_internal(&update, &fb_data->info, true);
	if (ret)
		goto failed_submission;

	/* Block on initial update */
	ret = mxc_epdc_fb_wait_update_complete(&upd_marker_data,
		&fb_data->info);
	if (ret < 0)
		dev_err(fb_data->dev,
			"Wait for initial update complete failed."
			" Error = 0x%x", ret);
	if (ret < 0)
		goto failed_submission;
	smp_store_release(&fb_data->hw_ready, true);
	WRITE_ONCE(fb_data->hw_initializing, false);
	return 0;
failed_submission:
	/* Do not allow a failed/partially submitted first refresh to reload DMA. */
	WRITE_ONCE(fb_data->hw_init_error, ret);
	WRITE_ONCE(fb_data->hw_ready, false);
	WRITE_ONCE(fb_data->hw_initializing, false);
	return ret;
}

static int request_builtin_firmware(struct mxc_epdc_fb_data *fb_data)
{
        int ret;
        const struct firmware *fw;
        wfm_using_builtin = true;
        ret = request_firmware(&fw, "imx/epdc/epdc_builtin.fw.gz", fb_data->dev);
        if (ret) {
                dev_err(fb_data->dev, "Failed to load default fw!\n");
                return ret;
        }
        return mxc_epdc_apply_firmware(fw, fb_data);
}

static int mxc_epdc_fb_init_hw(struct fb_info *info)
{
        struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
        int ret;
        const struct firmware *fw;
        if (READ_ONCE(fb_data->hw_init_error))
                return READ_ONCE(fb_data->hw_init_error);
        /*
         * Create fw search string based on ID string in selected videomode.
         * Format is "imx/epdc_[panel string].fw"
         */
        if (!fb_data->cur_mode || !fb_data->cur_mode->vmode ||
            !fb_data->cur_mode->vmode->name)
                return -EINVAL;
        ret = snprintf(fb_data->fw_str, sizeof(fb_data->fw_str),
                       "imx/epdc/epdc_%s.fw", fb_data->cur_mode->vmode->name);
        if (ret < 0 || (size_t)ret >= sizeof(fb_data->fw_str))
                return -ENAMETOOLONG;

        fb_data->fw_default_load = false;
        if(builtin_firmware) {
                return request_builtin_firmware(fb_data);
        } else {
		printk(KERN_ERR "requesting waveform %s\n", fb_data->fw_str);
                ret = request_firmware(&fw, fb_data->fw_str, fb_data->dev);

                if (ret) {
                        dev_err(fb_data->dev,
                                "Failed request_firmware err %d\n", ret);

                        return request_builtin_firmware(fb_data);
                }
                ret = mxc_epdc_apply_firmware(fw, fb_data);
        }
        return ret;

#if 0
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	int ret;

	/*
	 * Create fw search string based on ID string in selected videomode.
	 * Format is "imx/epdc/epdc_[panel string].fw"
	 */
	if (fb_data->cur_mode) {
		strcat(fb_data->fw_str, "imx/epdc/epdc_");
		strcat(fb_data->fw_str, fb_data->cur_mode->vmode->name);
		strcat(fb_data->fw_str, ".fw");
	}

	fb_data->fw_default_load = false;

	ret = request_firmware_nowait(THIS_MODULE, true,
				fb_data->fw_str, fb_data->dev, GFP_KERNEL,
				fb_data, mxc_epdc_fb_fw_handler);
	if (ret)
		dev_dbg(fb_data->dev,
			"Failed request_firmware_nowait err %d\n", ret);

	return ret;
#endif
}

static const struct of_device_id imx_epdc_dt_ids[] = {
	{ .compatible = "fsl,imx7d-epdc", },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, imx_epdc_dt_ids);

static ssize_t mxc_epdc_temperature_show(struct device *dev, struct device_attribute *attr,
                char *buf)
{
        struct fb_info *info = dev_get_drvdata(dev);
        struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	if(fb_data->temp_override == TEMP_USE_AMBIENT)
		return sprintf(buf, "Using Ambient temp: %d\n", fp9929_get_temperature(__LINE__));
	else
		return sprintf(buf, "Using overridden temp: %d\n", fb_data->temp_override);
}

static ssize_t mxc_epdc_temperature_store(struct device *dev, struct device_attribute *attr,
                                                      const char *buf, size_t size)
{
        int value = TEMP_USE_AUTO;
        struct fb_info *info = dev_get_drvdata(dev);
        struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;

        if (sscanf(buf, "%d", &value) <= 0) {
                printk(KERN_ERR "Error in epdc temperature value\n");
                return -EINVAL;
        }

        fb_data->temp_override = value;
        return size;
}

static DEVICE_ATTR(temperature_override, S_IRUSR | S_IWUSR, mxc_epdc_temperature_show, mxc_epdc_temperature_store);

static ssize_t mxc_epdc_debug_show(struct device *dev, struct device_attribute *attr,
		char *buf)
{
	struct fb_info *info = dev_get_drvdata(dev);
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;

	clk_prepare_enable(fb_data->epdc_clk_axi);
	dump_epdc_reg();
	dump_pxp_config(fb_data, &(fb_data->pxp_conf));
	clk_disable_unprepare(fb_data->epdc_clk_axi);

	return sprintf(buf, "mxc_epdc_debugging: %d\n", mxc_epdc_debugging);
}

static ssize_t mxc_epdc_debug_store(struct device *dev, struct device_attribute *attr,
		const char *buf, size_t size)
{
	struct mxc_epdc_fb_data *fb_data = dev_get_drvdata(dev);
	int value = 0;
	if (sscanf(buf, "%d", &value) <= 0) {
		printk(KERN_ERR "Error in epdc debug value\n");
		return -EINVAL;
	}

	switch(value) {
		case 0:
		case 1:
			mxc_epdc_debugging = value;
			break;

		case 6:
			printk(KERN_ERR "gpiod_set_raw_value(fb_data->hv_gpio, 1);");
			gpiod_set_raw_value(fb_data->hv_gpio, 1);
			break;

		case 7:
			printk(KERN_ERR "gpiod_set_raw_value(fb_data->vcom_gpio, 1);");
			gpiod_set_raw_value(fb_data->vcom_gpio, 1);
			break;

		case 8:
			printk(KERN_ERR "gpiod_set_raw_value(fb_data->hv_gpio, 0);");
			gpiod_set_raw_value(fb_data->hv_gpio, 0);
			break;

		case 9:
			printk(KERN_ERR "gpiod_set_raw_value(fb_data->vcom_gpio, 0);");
			gpiod_set_raw_value(fb_data->vcom_gpio, 0);
			break;

		default:
			break;
	}

	return size;
}

static DEVICE_ATTR(mxc_epdc_debug, S_IRUSR | S_IWUSR, mxc_epdc_debug_show, mxc_epdc_debug_store);

static ssize_t mxc_epdc_vcom_show(struct device *dev, struct device_attribute *attr,
                                   char *buf)
{

        struct fb_info *info = dev_get_drvdata(dev);
        struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;

        return sprintf(buf, "vcom_steps:%d (%dmV)\n", fb_data->vcom_steps, (25000-215*(116-fb_data->vcom_steps))/10);
}

static int fp9929_i2c_probe(struct i2c_client *i2c)
{
	fp9929_i2c_client = i2c;
	fp9929_i2c_client->addr = 0x48;
	return 0;
}
#define FP9929_DR_NAME "fp9929"
static const struct i2c_device_id fp9929_i2c_id[] = {
	{ FP9929_DR_NAME, 0},
	{},
};

static struct i2c_driver fp9929_driver = {
	.driver = {
	.name = FP9929_DR_NAME,
	},
	.probe    = fp9929_i2c_probe,
	.id_table = fp9929_i2c_id,
};

static ssize_t mxc_epdc_vcom_store(struct device *dev, struct device_attribute *attr,
                                    const char *buf, size_t size)
{
	int vcom_mv;
	struct fb_info *info = dev_get_drvdata(dev);
	struct mxc_epdc_fb_data *fb_data = (struct mxc_epdc_fb_data *)info;
	if (sscanf(buf, " %d", &vcom_mv) <= 0) {
		printk(KERN_ERR "Error in epdc debug value\n");
		return -EINVAL;
	}

	if(vcom_mv > 5002 ) {
		printk(KERN_ERR "%d %s VCOM %d out of range!! capping to 5002", __LINE__, __func__, vcom_mv);
		vcom_mv = 5002;
	}
	if(vcom_mv < 625 ) {
		printk(KERN_ERR "%d %s VCOM %d out of range!! capping to 625", __LINE__, __func__, vcom_mv);
		vcom_mv = 625;
	}

	fb_data->vcom_steps = 116 - DIV_ROUND_CLOSEST((25000 - vcom_mv*10), 215) ;

	printk(KERN_INFO "New vcom_steps to set:0x%x\n", fb_data->vcom_steps);
//DEBUG
//
//
	{
	int temp;
	int ret;
	struct i2c_client* i2c = fp9929_i2c_client;

	gpiod_set_raw_value(fb_data->hv_gpio, 1);
	msleep(1);
	if(i2c) {
		temp = i2c_smbus_read_byte_data(i2c, 0x2);
		if(temp < 0) {
			printk(KERN_ERR "cannot read vcom err=%d ", temp);
		} else
			printk(KERN_INFO "vcom_steps was: 0x%x\n", temp);
		ret = i2c_smbus_write_byte_data(i2c, 0x2, fb_data->vcom_steps);
		if(ret < 0) {
			printk(KERN_ERR "cannot write vcom err=%d", ret);
		}
	} else
		printk(KERN_ERR "Cannot set vcom, fp9929 i2c not ready\n");

	gpiod_set_raw_value(fb_data->hv_gpio, 0);

	}
//DEBUG
return size;
}

static DEVICE_ATTR(vcom_mv, S_IRUSR | S_IWUSR, mxc_epdc_vcom_show, mxc_epdc_vcom_store);

//Set default CMAP, same as platform/bin/lxinit/cmap_lab126.h
static int set_default_cmap(struct fb_cmap *pcmap)
{
	static __u16 s_grey_level[256];
	int i;
	__u16 val = 0;

	for (i=0; i < 256; i++){
		if( (i > 16) && (i % 17) == 0)
			val += 0x1111;
		s_grey_level[i]= val;
	}
	pcmap->len = 256;
	pcmap->start = 0;
	pcmap->red = pcmap->green = pcmap->blue= s_grey_level;
	pcmap->transp = NULL;
	return 0;
}



static int mxc_epdc_acquire_power_gpios(struct device *dev,
				      struct gpio_desc **hv_out,
				      struct gpio_desc **vcom_out)
{
	struct gpio_desc *hv, *vcom;
	int ret;

	hv = devm_gpiod_get(dev, "hv", GPIOD_ASIS);
	if (IS_ERR(hv))
		return dev_err_probe(dev, PTR_ERR(hv), "missing panel HV GPIO\n");
	vcom = devm_gpiod_get(dev, "vcom", GPIOD_ASIS);
	if (IS_ERR(vcom))
		return dev_err_probe(dev, PTR_ERR(vcom), "missing panel VCOM GPIO\n");
	if (gpiod_cansleep(hv) || gpiod_cansleep(vcom))
		return dev_err_probe(dev, -EINVAL, "panel power GPIOs must not sleep\n");
	ret = gpiod_direction_output_raw(hv, 0);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set panel HV output\n");
	ret = gpiod_direction_output_raw(vcom, 0);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set panel VCOM output\n");
	*hv_out = hv;
	*vcom_out = vcom;
	return 0;
}

static int mxc_epdc_read_board_value(const char *path, int *value)
{
	struct device_node *node;
	const char *text;
	int ret;

	node = of_find_node_by_path(path);
	if (!node)
		return -ENODEV;
	ret = of_property_read_string(node, "value", &text);
	if (!ret)
		ret = kstrtoint(text, 10, value);
	of_node_put(node);
	return ret;
}

static int mxc_epdc_read_panel_metadata(int *hwid, int *vcom_uv, int *steps)
{
	int board_hwid, panel_uv, tenths_mv, ret;

	ret = mxc_epdc_read_board_value("/idme/hwid", &board_hwid);
	if (ret)
		return ret;
	ret = mxc_epdc_read_board_value("/idme/vcom", &panel_uv);
	if (ret)
		return ret;
	if (board_hwid < 0 || panel_uv < -5002099 || panel_uv > -625000)
		return -ERANGE;
	tenths_mv = -panel_uv / 100;
	*steps = 116 - DIV_ROUND_CLOSEST(25000 - tenths_mv, 215);
	*hwid = board_hwid;
	*vcom_uv = panel_uv;
	return 0;
}

static void mxc_epdc_probe_init_async(struct mxc_epdc_fb_data *fb_data)
{
	init_rwsem(&fb_data->callers);
	init_rwsem(&fb_data->submissions);
	mutex_init(&fb_data->info.lock);
	mutex_init(&fb_data->info.mm_lock);
	mutex_init(&fb_data->cpu_boost_mutex);
	mutex_init(&fb_data->queue_mutex);
	mutex_init(&fb_data->blank_mutex);
	mutex_init(&fb_data->pxp_mutex);
	mutex_init(&fb_data->power_mutex);
	INIT_LIST_HEAD(&fb_data->upd_pending_list);
	INIT_LIST_HEAD(&fb_data->upd_buf_queue);
	INIT_LIST_HEAD(&fb_data->upd_buf_free_list);
	INIT_LIST_HEAD(&fb_data->upd_buf_collision_list);
	INIT_LIST_HEAD(&fb_data->full_marker_list);
	init_completion(&fb_data->updates_done);
	init_completion(&fb_data->mode0_done);
	init_completion(&fb_data->update_res_free);
	init_completion(&fb_data->lut15_free);
	init_completion(&fb_data->eof_event);
	init_completion(&fb_data->powerdown_compl);
	init_completion(&fb_data->pxp_tx_cmpl);
	INIT_DELAYED_WORK(&fb_data->cpu_boost_work, mxc_epdc_cpu_boost_done);
	INIT_DELAYED_WORK(&fb_data->epdc_done_work, epdc_done_work_func);
	INIT_WORK(&fb_data->epdc_submit_work, epdc_submit_work_func);
	INIT_WORK(&fb_data->epdc_intr_work, epdc_intr_work_func);
#if defined(CONFIG_LAB126)
	hrtimer_setup(&fb_data->vcom_timer, vcom_timer_func,
		      CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	INIT_DELAYED_WORK(&fb_data->epdc_xon_done_work, epdc_xon_done_work_func);
	mutex_init(&fb_data->marker_store.store_mutex);
#endif
}

static int mxc_epdc_probe_create_queues(struct mxc_epdc_fb_data *fb_data)
{
	fb_data->epdc_submit_workqueue = alloc_workqueue("EPDC Submit",
		WQ_MEM_RECLAIM | WQ_HIGHPRI | WQ_CPU_INTENSIVE | WQ_UNBOUND, 1);
	if (!fb_data->epdc_submit_workqueue)
		return -ENOMEM;
	fb_data->epdc_intr_workqueue = alloc_workqueue("EPDC Interrupt",
		WQ_MEM_RECLAIM | WQ_HIGHPRI | WQ_CPU_INTENSIVE | WQ_UNBOUND, 1);
	return fb_data->epdc_intr_workqueue ? 0 : -ENOMEM;
}

/* Close interrupt-owned waits before draining producers and releasing DMA. */
static void mxc_epdc_probe_stop_async(struct platform_device *pdev,
				    struct mxc_epdc_fb_data *fb_data)
{
	struct update_marker_data *marker, *next;

	epdc_close_callers(fb_data);
	mutex_lock(&fb_data->queue_mutex);
	if (READ_ONCE(fb_data->stopping)) {
		mutex_unlock(&fb_data->queue_mutex);
		return;
	}
	WRITE_ONCE(fb_data->stopping, true);
	complete_all(&fb_data->update_res_free);
	complete_all(&fb_data->lut15_free);
	complete_all(&fb_data->eof_event);
	mutex_unlock(&fb_data->queue_mutex);
	if (fb_data->epdc_irq_requested) {
		devm_free_irq(&pdev->dev, fb_data->epdc_irq, fb_data);
		fb_data->epdc_irq_requested = false;
	}
#ifdef CONFIG_FB_MXC_EINK_AUTO_UPDATE_MODE
	if (fb_data->probe_defio_ready) {
		lock_fb_info(&fb_data->info);
		fb_deferred_io_cleanup(&fb_data->info);
		fb_data->info.fbdefio = NULL;
		fb_data->probe_defio_ready = false;
		unlock_fb_info(&fb_data->info);
	}
#endif
	/* Interrupt work may queue submit work; its producers are closed first. */
	cancel_work_sync(&fb_data->epdc_intr_work);
	cancel_work_sync(&fb_data->epdc_submit_work);
	mutex_lock(&fb_data->queue_mutex);
	list_for_each_entry_safe(marker, next, &fb_data->full_marker_list, full_list)
		epdc_marker_complete(fb_data, marker, -ENXIO, false);
	mutex_unlock(&fb_data->queue_mutex);
	if (fb_data->pxp_chan) {
		dma_release_channel(&fb_data->pxp_chan->dma_chan);
		fb_data->pxp_chan = NULL;
	}
	cancel_delayed_work_sync(&fb_data->epdc_done_work);
#if defined(CONFIG_LAB126)
	if (epdc_refresh_light_stop(&fb_data->refresh_light))
		dev_warn(fb_data->dev, "refresh light stop restore failed\n");
	cancel_delayed_work_sync(&fb_data->epdc_xon_done_work);
	hrtimer_cancel(&fb_data->vcom_timer);
#endif
	mxc_epdc_cpu_boost_stop(fb_data);
	if (fb_data->epdc_intr_workqueue) {
		destroy_workqueue(fb_data->epdc_intr_workqueue);
		fb_data->epdc_intr_workqueue = NULL;
	}
	if (fb_data->epdc_submit_workqueue) {
		destroy_workqueue(fb_data->epdc_submit_workqueue);
		fb_data->epdc_submit_workqueue = NULL;
	}
}

/* All callers, IRQ/work producers and DMA channel users are already drained. */
static void mxc_epdc_free_updates(struct mxc_epdc_fb_data *fb_data)
{
	struct list_head *heads[] = { &fb_data->upd_buf_free_list,
		&fb_data->upd_buf_queue, &fb_data->upd_buf_collision_list };
	struct update_data_list *update, *next;
	struct update_desc_list *desc, *next_desc;
	unsigned int i;

	if (fb_data->cur_update) {
		list_move_tail(&fb_data->cur_update->list,
			       &fb_data->upd_buf_free_list);
		fb_data->cur_update = NULL;
	}
	for (i = 0; i < ARRAY_SIZE(heads); i++)
		list_for_each_entry_safe(update, next, heads[i], list) {
			list_del(&update->list);
			kfree(update->update_desc);
			kfree(update);
		}
	list_for_each_entry_safe(desc, next_desc, &fb_data->upd_pending_list, list) {
		list_del(&desc->list);
		kfree(desc);
	}
}

static void mxc_epdc_free_scratch(struct mxc_epdc_fb_data *fb_data)
{
	struct device *dev = fb_data->dev;
	unsigned int i;

	kfree(fb_data->pxp_conf.proc_data.lut_map);
	fb_data->pxp_conf.proc_data.lut_map = NULL;
	kfree(fb_data->lut_update_order);
	fb_data->lut_update_order = NULL;
	if (fb_data->tmp_working_buffer_virt)
		dma_free_coherent(dev, fb_data->working_buffer_size,
			fb_data->tmp_working_buffer_virt, fb_data->tmp_working_buffer_phys);
	fb_data->tmp_working_buffer_virt = NULL;
	if (fb_data->working_buffer_virt) {
		if (fb_data->is_working_buffer_allocated)
			dma_free_coherent(dev, fb_data->working_buffer_size,
				fb_data->working_buffer_virt, fb_data->working_buffer_phys);
		else
			iounmap(fb_data->working_buffer_virt);
	}
	fb_data->working_buffer_virt = NULL;
	if (fb_data->virt_addr_black)
		dma_free_coherent(dev, fb_data->max_pix_size * 2,
			fb_data->virt_addr_black, fb_data->phys_addr_black);
	fb_data->virt_addr_black = NULL;
	if (fb_data->virt_addr_y4c)
		dma_free_coherent(dev, fb_data->max_pix_size * 2,
			fb_data->virt_addr_y4c, fb_data->phys_addr_y4c);
	fb_data->virt_addr_y4c = NULL;
	if (fb_data->virt_addr_y4)
		dma_free_coherent(dev, fb_data->max_pix_size * 2,
			fb_data->virt_addr_y4, fb_data->phys_addr_y4);
	fb_data->virt_addr_y4 = NULL;
	if (fb_data->virt_addr_copybuf)
		dma_free_coherent(dev, fb_data->max_pix_size * 2,
			fb_data->virt_addr_copybuf, fb_data->phys_addr_copybuf);
	fb_data->virt_addr_copybuf = NULL;
	for (i = 0; fb_data->virt_addr_updbuf && i < fb_data->max_num_buffers; i++)
		kfree(fb_data->virt_addr_updbuf[i]);
	kfree(fb_data->virt_addr_updbuf);
	fb_data->virt_addr_updbuf = NULL;
	kfree(fb_data->phys_addr_updbuf);
	fb_data->phys_addr_updbuf = NULL;
}

static void mxc_epdc_put_battery(void *data)
{
	power_supply_put(data);
}

static struct power_supply *mxc_epdc_get_battery(struct device *dev)
{
	struct fwnode_handle *supplier;
	struct power_supply *battery;
	struct device *supplier_dev;
	int ret;

	supplier = fwnode_find_reference(dev_fwnode(dev), "battery-supply", 0);
	if (IS_ERR(supplier))
		return ERR_CAST(supplier);
	supplier_dev = bus_find_device_by_fwnode(&platform_bus_type, supplier);
	fwnode_handle_put(supplier);
	if (!supplier_dev)
		return ERR_PTR(-EPROBE_DEFER);
	/* Link first: supplier unbind drops its lock while waiting for probes. */
	if (!device_link_add(dev, supplier_dev,
			     DL_FLAG_AUTOPROBE_CONSUMER)) {
		put_device(supplier_dev);
		return ERR_PTR(-ENOMEM);
	}
	device_lock(supplier_dev);
	if (!device_is_bound(supplier_dev) ||
	    READ_ONCE(supplier_dev->links.status) != DL_DEV_DRIVER_BOUND) {
		ret = -EPROBE_DEFER;
		goto unlock_supplier;
	}
	/* Both BD71827 supplies have the same parent, so a name is required. */
	battery = power_supply_get_by_name("bd71827_bat");
	if (!battery) {
		ret = -EPROBE_DEFER;
		goto unlock_supplier;
	}
	if (battery->desc->type != POWER_SUPPLY_TYPE_BATTERY ||
	    battery->dev.parent != supplier_dev) {
		power_supply_put(battery);
		ret = -EINVAL;
		goto unlock_supplier;
	}
	ret = devm_add_action_or_reset(dev, mxc_epdc_put_battery, battery);
unlock_supplier:
	device_unlock(supplier_dev);
	put_device(supplier_dev);
	return ret ? ERR_PTR(ret) : battery;
}

static int mxc_epdc_acquire_bus_clocks(struct device *dev)
{
	static const char * const names[] = {
		"epdc_axi", "epdc_bus_ahb", "epdc_bus_ddr",
	};
	static const unsigned long minimum_hz[] = {
		264000000, 132000000, 396000000,
	};
	struct clk *clk;
	unsigned long rate;
	int i, ret;

	/* Keep the normal bus policy; changing live DDR needs an IRAM owner. */
	for (i = 0; i < ARRAY_SIZE(names); i++) {
		clk = devm_clk_get(dev, names[i]);
		if (IS_ERR(clk))
			return dev_err_probe(dev, PTR_ERR(clk),
					     "missing bus clock %s\n", names[i]);
		ret = devm_clk_rate_exclusive_get(dev, clk);
		if (ret)
			return dev_err_probe(dev, ret,
					     "bus clock ownership failed: %s\n", names[i]);
		rate = clk_get_rate(clk);
		if (rate < minimum_hz[i])
			return dev_err_probe(dev, -ERANGE,
					     "bus clock %s below %lu Hz: %lu Hz\n",
					     names[i], minimum_hz[i], rate);
	}
	return 0;
}

static int mxc_epdc_fb_probe(struct platform_device *pdev)
{
	int ret = 0;
	bool fb_registered = false;
	struct pinctrl *pinctrl;
#ifdef CONFIG_LAB126
	struct backlight_device *backlight;
#endif
	struct mxc_epdc_fb_data *fb_data;
	struct power_supply *battery;
	struct resource *res;
	struct fb_info *info;
	char *panel_str = NULL;
	struct fb_videomode *vmode;
	int xres_virt, yres_virt, buf_size;
	int xres_virt_rot, yres_virt_rot, pix_size_rot;
	struct fb_var_screeninfo *var_info;
	struct fb_fix_screeninfo *fix_info;
	struct pxp_config_data *pxp_conf;
	struct pxp_proc_data *proc_data;
	struct scatterlist *sg;
	struct update_data_list *upd_list;
	int i;
	unsigned long x_mem_size = 0;
	u32 val;
	int irq;
	struct device_node *np = pdev->dev.of_node;
	struct device_node *node;
	phandle phandle;
	u32 out_val[3];
	struct gpio_desc *enable_gpio;
	struct gpio_desc *hv_gpio, *vcom_gpio;
#if defined(EINK_NIGHTMODE)
	struct gpio_desc *xon_gpio;
#endif
	unsigned short *wk_p;
	int board_hwid, panel_vcom_uv, panel_vcom_steps;


	if (!np)
		return -EINVAL;
	ret = mxc_epdc_acquire_bus_clocks(&pdev->dev);
	if (ret)
		return ret;
	battery = mxc_epdc_get_battery(&pdev->dev);
	if (IS_ERR(battery))
		return dev_err_probe(&pdev->dev, PTR_ERR(battery),
				     "battery supplier unavailable\n");
#ifdef CONFIG_LAB126
	backlight = devm_of_find_backlight(&pdev->dev);
	if (IS_ERR(backlight))
		return dev_err_probe(&pdev->dev, PTR_ERR(backlight),
				     "frontlight supplier unavailable\n");
	if (!backlight)
		return dev_err_probe(&pdev->dev, -EINVAL,
				     "missing frontlight supplier phandle\n");
#endif
	ret = mxc_epdc_read_panel_metadata(&board_hwid, &panel_vcom_uv,
					 &panel_vcom_steps);
	if (ret)
		return dev_err_probe(&pdev->dev, ret,
				     "missing or invalid panel calibration\n");

	/* Acquire without driving either line before probe owns its buffers. */
	enable_gpio = devm_gpiod_get_optional(&pdev->dev, "en", GPIOD_ASIS);
	if (IS_ERR(enable_gpio))
		return dev_err_probe(&pdev->dev, PTR_ERR(enable_gpio),
				     "failed to acquire EPDC enable GPIO\n");
#if defined(EINK_NIGHTMODE)
	xon_gpio = devm_gpiod_get_optional(&pdev->dev, "xon", GPIOD_ASIS);
	if (IS_ERR(xon_gpio))
		return dev_err_probe(&pdev->dev, PTR_ERR(xon_gpio),
				     "failed to acquire EPDC XON GPIO\n");
	if (xon_gpio && gpiod_cansleep(xon_gpio))
		return dev_err_probe(&pdev->dev, -EINVAL,
				     "EPDC XON GPIO must not sleep\n");
#endif

	ret = mxc_epdc_acquire_power_gpios(&pdev->dev, &hv_gpio, &vcom_gpio);
	if (ret)
		return ret;

	fb_data = (struct mxc_epdc_fb_data *)framebuffer_alloc(
			sizeof(struct mxc_epdc_fb_data), &pdev->dev);
	if (fb_data == NULL) {
		ret = -ENOMEM;
		goto out;
	}
	fb_data->battery = battery;
	mxc_epdc_probe_init_async(fb_data);
#ifdef CONFIG_LAB126
	epdc_refresh_light_init(&fb_data->refresh_light, backlight);
#endif
	fb_data->dev = get_device(&pdev->dev);
	ret = i2c_add_driver(&fp9929_driver);
	if (ret)
		goto out_fbdata;
	fb_data->probe_i2c_registered = true;
	fb_data->hv_gpio = hv_gpio;
	fb_data->vcom_gpio = vcom_gpio;
	fb_data->board_hwid = board_hwid;
	fb_data->panel_vcom_uv = panel_vcom_uv;
	fb_data->vcom_steps = panel_vcom_steps;

	ret = of_property_read_u32_array(np, "epdc-ram", out_val, 3);
	if (ret) {
		dev_dbg(&pdev->dev, "no epdc-ram property found\n");
	} else {
		phandle = *out_val;

		node = of_find_node_by_phandle(phandle);
		if (!node) {
			dev_dbg(&pdev->dev, "not find gpr node by phandle\n");
			ret = PTR_ERR(node);
			goto out_fbdata;
		}
		fb_data->gpr = syscon_node_to_regmap(node);
		if (IS_ERR(fb_data->gpr)) {
			dev_err(&pdev->dev, "failed to get gpr regmap\n");
			ret = PTR_ERR(fb_data->gpr);
			goto out_fbdata;
		}
		of_node_put(node);
		fb_data->req_gpr = out_val[1];
		fb_data->req_bit = out_val[2];

		regmap_update_bits(fb_data->gpr, fb_data->req_gpr,
			1 << fb_data->req_bit, 0);
	}

	if (enable_gpio) {
		/* Logical active preserves the flag-selected initial physical level. */
		ret = gpiod_direction_output(enable_gpio, 1);
		if (ret) {
			dev_err_probe(&pdev->dev, ret,
				      "failed to drive EPDC enable GPIO\n");
			goto out_fbdata;
		}
	}

	/* Get platform data and check validity */
	fb_data->pdata = &epdc_data;
	if ((fb_data->pdata == NULL) || (fb_data->pdata->num_modes < 1)
		|| (fb_data->pdata->epdc_mode == NULL)
		|| (fb_data->pdata->epdc_mode->vmode == NULL)) {
		ret = -EINVAL;
		goto out_fbdata;
	}

	dev_info(&pdev->dev, "Panel VCOM %d uV, hardware revision %d\n",
		 fb_data->panel_vcom_uv, fb_data->board_hwid);


/*
	if (fb_get_options(name, &options)) {
		ret = -ENODEV;
		goto out_fbdata;
	}
*/
	fb_data->epdc_wb_mode = 1;
	fb_data->tce_prevent = 0;
/*
	if (options)
		while ((opt = strsep(&options, ",")) != NULL) {
			if (!*opt)
				continue;

			if (!strncmp(opt, "bpp=", 4))
				fb_data->default_bpp =
					simple_strtoul(opt + 4, NULL, 0);
			else if (!strncmp(opt, "x_mem=", 6))
				x_mem_size = memparse(opt + 6, NULL);
			else if (!strncmp(opt, "tce_prevent", 11))
				fb_data->tce_prevent = 1;
			else
				panel_str = opt;
		}
*/
	x_mem_size = (6 << 10) << 10;

	mutex_lock(&epdc_owner_mutex);
	g_fb_data = fb_data;
	mutex_unlock(&epdc_owner_mutex);
	if (!fb_data->default_bpp)
		fb_data->default_bpp = 8; //Fred bringup change 16;

	/* Set default (first defined mode) before searching for a match */
	fb_data->cur_mode = &fb_data->pdata->epdc_mode[0];

	if (panel_str)
		for (i = 0; i < fb_data->pdata->num_modes; i++)
			if (!strcmp(fb_data->pdata->epdc_mode[i].vmode->name,
						panel_str)) {
				fb_data->cur_mode =
					&fb_data->pdata->epdc_mode[i];
				break;
			}

	vmode = fb_data->cur_mode->vmode;

	platform_set_drvdata(pdev, fb_data);
	info = &fb_data->info;

	set_default_cmap(&info->cmap);

	dev_dbg(&pdev->dev, "resolution %dx%d, bpp %d\n",
		vmode->xres, vmode->yres, fb_data->default_bpp);

	/*
	 * GPU alignment restrictions dictate framebuffer parameters:
	 * - 32-byte alignment for buffer width
	 * - 128-byte alignment for buffer height
	 * => 4K buffer alignment for buffer start
	 */
	xres_virt = ALIGN(vmode->xres, 32);
	yres_virt = ALIGN(vmode->yres, 128);
	fb_data->max_pix_size = PAGE_ALIGN(xres_virt * yres_virt);

	/*
	 * Have to check to see if aligned buffer size when rotated
	 * is bigger than when not rotated, and use the max
	 */
	xres_virt_rot = ALIGN(vmode->yres, 32);
	yres_virt_rot = ALIGN(vmode->xres, 128);
	pix_size_rot = PAGE_ALIGN(xres_virt_rot * yres_virt_rot);
	fb_data->max_pix_size = (fb_data->max_pix_size > pix_size_rot) ?
				fb_data->max_pix_size : pix_size_rot;

	buf_size = fb_data->max_pix_size * fb_data->default_bpp/8;

	/* Compute the number of screens needed based on X memory requested */
	if (x_mem_size > 0) {
		fb_data->num_screens = DIV_ROUND_UP(x_mem_size, buf_size);
		if (fb_data->num_screens < NUM_SCREENS_MIN)
			fb_data->num_screens = NUM_SCREENS_MIN;
		else if (buf_size * fb_data->num_screens > SZ_16M)
			fb_data->num_screens = SZ_16M / buf_size;
	} else
		fb_data->num_screens = NUM_SCREENS_MIN;

	fb_data->map_size = buf_size * fb_data->num_screens;
	dev_dbg(&pdev->dev, "memory to allocate: %d\n", fb_data->map_size);

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (res == NULL) {
		ret = -ENODEV;
		goto out_cmap;
	}

	epdc_v2_base = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(epdc_v2_base)) {
		ret = PTR_ERR(epdc_v2_base);
		goto out_cmap;
	}

	/* Allocate FB memory */
	info->screen_base = dma_alloc_wc(&pdev->dev,
						  fb_data->map_size,
						  &fb_data->phys_start,
						  GFP_DMA | GFP_KERNEL);

	if (info->screen_base == NULL) {
		ret = -ENOMEM;
		goto out_cmap;
	}
	dev_dbg(&pdev->dev, "allocated at %p:0x%x\n", info->screen_base,
		fb_data->phys_start);

#if defined(FIX_CURRENT_RESAMPLE)
	fb_data->virt_start = info->screen_base;
#endif
	var_info = &info->var;
	var_info->activate = FB_ACTIVATE_TEST;
	var_info->bits_per_pixel = fb_data->default_bpp;
	var_info->xres = vmode->xres;
	var_info->yres = vmode->yres;
	var_info->xres_virtual = xres_virt;
	/* Additional screens allow for panning  and buffer flipping */
	var_info->yres_virtual = yres_virt * fb_data->num_screens;

	var_info->pixclock = vmode->pixclock;
	var_info->left_margin = vmode->left_margin;
	var_info->right_margin = vmode->right_margin;
	var_info->upper_margin = vmode->upper_margin;
	var_info->lower_margin = vmode->lower_margin;
	var_info->hsync_len = vmode->hsync_len;
	var_info->vsync_len = vmode->vsync_len;
	var_info->vmode = FB_VMODE_NONINTERLACED;

	switch (fb_data->default_bpp) {
	case 32:
	case 24:
		var_info->red.offset = 16;
		var_info->red.length = 8;
		var_info->green.offset = 8;
		var_info->green.length = 8;
		var_info->blue.offset = 0;
		var_info->blue.length = 8;
		break;

	case 16:
		var_info->red.offset = 11;
		var_info->red.length = 5;
		var_info->green.offset = 5;
		var_info->green.length = 6;
		var_info->blue.offset = 0;
		var_info->blue.length = 5;
		break;

	case 8:
		/*
		 * For 8-bit grayscale, R, G, and B offset are equal.
		 *
		 */
		var_info->grayscale = GRAYSCALE_8BIT;

		var_info->red.length = 8;
		var_info->red.offset = 0;
		var_info->red.msb_right = 0;
		var_info->green.length = 8;
		var_info->green.offset = 0;
		var_info->green.msb_right = 0;
		var_info->blue.length = 8;
		var_info->blue.offset = 0;
		var_info->blue.msb_right = 0;
		break;

	default:
		dev_err(&pdev->dev, "unsupported bitwidth %d\n",
			fb_data->default_bpp);
		ret = -EINVAL;
		goto out_dma_fb;
	}

	fix_info = &info->fix;

	strcpy(fix_info->id, "mxc_epdc_fb");
	fix_info->type = FB_TYPE_PACKED_PIXELS;
	fix_info->visual = FB_VISUAL_TRUECOLOR;
	fix_info->xpanstep = 0;
	fix_info->ypanstep = 0;
	fix_info->ywrapstep = 0;
	fix_info->accel = FB_ACCEL_NONE;
	fix_info->smem_start = fb_data->phys_start;
	fix_info->smem_len = fb_data->map_size;
	fix_info->ypanstep = 0;

	fb_data->native_width = vmode->xres;
	fb_data->native_height = vmode->yres;

	info->fbops = &mxc_epdc_fb_ops;
	info->var.activate = FB_ACTIVATE_NOW;
	info->pseudo_palette = fb_data->pseudo_palette;
	info->screen_size = info->fix.smem_len;
	info->flags = 0;

	mxc_epdc_fb_set_fix(info);

	fb_data->auto_mode = AUTO_UPDATE_MODE_REGION_MODE;
	fb_data->upd_scheme = UPDATE_SCHEME_QUEUE_AND_MERGE;

	/* Initialize our internal copy of the screeninfo */
	fb_data->epdc_fb_var = *var_info;
	fb_data->fb_offset = 0;
	fb_data->eof_sync_period = 0;

	fb_data->epdc_clk_axi = devm_clk_get(fb_data->dev, "epdc_axi");
	if (IS_ERR(fb_data->epdc_clk_axi)) {
		dev_err(&pdev->dev, "Unable to get EPDC AXI clk."
			"err = %d\n", (int)fb_data->epdc_clk_axi);
		ret = -ENODEV;
		goto out_dma_fb;
	}
	fb_data->epdc_clk_pix = devm_clk_get(fb_data->dev, "epdc_pix");
	if (IS_ERR(fb_data->epdc_clk_pix)) {
		dev_err(&pdev->dev, "Unable to get EPDC pix clk."
			"err = %d\n", (int)fb_data->epdc_clk_pix);
		ret = -ENODEV;
		goto out_dma_fb;
	}

	clk_prepare_enable(fb_data->epdc_clk_axi);
	clk_prepare_enable(fb_data->epdc_clk_pix);
	val = __raw_readl(EPDC_VERSION);
	clk_disable_unprepare(fb_data->epdc_clk_pix);
	clk_disable_unprepare(fb_data->epdc_clk_axi);
	fb_data->rev = ((val & EPDC_VERSION_MAJOR_MASK) >>
				EPDC_VERSION_MAJOR_OFFSET) * 10
			+ ((val & EPDC_VERSION_MINOR_MASK) >>
				EPDC_VERSION_MINOR_OFFSET);
	dev_dbg(&pdev->dev, "EPDC version = %d\n", fb_data->rev);

	if (fb_data->rev < 20) {
		fb_data->num_luts = EPDC_V1_NUM_LUTS;
		fb_data->max_num_updates = EPDC_V1_MAX_NUM_UPDATES;
	} else {
		fb_data->num_luts = EPDC_V2_NUM_LUTS;
		fb_data->max_num_updates = EPDC_V2_MAX_NUM_UPDATES;
		if (vmode->xres > EPDC_V2_MAX_UPDATE_WIDTH)
			fb_data->restrict_width = true;
	}
	fb_data->max_num_buffers = EPDC_MAX_NUM_BUFFERS;

	/*
	 * Initialize lists for pending updates,
	 * active update requests, update collisions,
	 * and freely available updates.
	 */

	/* Allocate update buffers and add them to the list */
	for (i = 0; i < fb_data->max_num_updates; i++) {
		upd_list = kzalloc(sizeof(*upd_list), GFP_KERNEL);
		if (upd_list == NULL) {
			ret = -ENOMEM;
			goto out_upd_lists;
		}

		/* Add newly allocated buffer to free list */
		list_add(&upd_list->list, &fb_data->upd_buf_free_list);
	}

	fb_data->virt_addr_updbuf =
		kzalloc(sizeof(void *) * fb_data->max_num_buffers, GFP_KERNEL);
	fb_data->phys_addr_updbuf =
		kzalloc(sizeof(dma_addr_t) * fb_data->max_num_buffers,
			GFP_KERNEL);
	if (!fb_data->virt_addr_updbuf || !fb_data->phys_addr_updbuf) {
		ret = -ENOMEM;
		goto out_upd_buffers;
	}
	for (i = 0; i < fb_data->max_num_buffers; i++) {
		/*
		 * Allocate memory for PxP output buffer.
		 * Each update buffer is 1 byte per pixel, and can
		 * be as big as the full-screen frame buffer
		 */
		fb_data->virt_addr_updbuf[i] =
			kmalloc(fb_data->max_pix_size, GFP_KERNEL);
		if (fb_data->virt_addr_updbuf[i] == NULL) {
			ret = -ENOMEM;
			goto out_upd_buffers;
		}
		fb_data->phys_addr_updbuf[i] =
			virt_to_phys(fb_data->virt_addr_updbuf[i]);

		dev_dbg(fb_data->info.device, "allocated %d bytes @ 0x%08X\n",
			fb_data->max_pix_size, fb_data->phys_addr_updbuf[i]);
	}

	/* Counter indicating which update buffer should be used next. */
	fb_data->upd_buffer_num = 0;

	/*
	 * Allocate memory for PxP SW workaround buffer
	 * These buffers are used to hold copy of the update region,
	 * before sending it to PxP for processing.
	 */
	fb_data->virt_addr_copybuf =
	    dma_alloc_coherent(fb_data->info.device, fb_data->max_pix_size*2,
			       &fb_data->phys_addr_copybuf,
			       GFP_DMA | GFP_KERNEL);
	if (fb_data->virt_addr_copybuf == NULL) {
		ret = -ENOMEM;
		goto out_upd_buffers;
	}

	fb_data->virt_addr_y4 =
	    dma_alloc_coherent(fb_data->info.device, fb_data->max_pix_size*2,
			       &fb_data->phys_addr_y4,
			       GFP_DMA | GFP_KERNEL);
	if (fb_data->virt_addr_y4 == NULL) {
		ret = -ENOMEM;
		goto out_copybuffer;
	}

	fb_data->virt_addr_y4c =
	    dma_alloc_coherent(fb_data->info.device, fb_data->max_pix_size*2,
			       &fb_data->phys_addr_y4c,
			       GFP_DMA | GFP_KERNEL);
	if (fb_data->virt_addr_y4c == NULL) {
		ret = -ENOMEM;
		goto out_copybuffer;
	}

	fb_data->virt_addr_black =
	    dma_alloc_coherent(fb_data->info.device, fb_data->max_pix_size*2,
			       &fb_data->phys_addr_black,
			       GFP_DMA | GFP_KERNEL);
	if (fb_data->virt_addr_black == NULL) {
		ret = -ENOMEM;
		goto out_copybuffer;
	}

	fb_data->working_buffer_size = vmode->yres * vmode->xres * 2;

	while (1) {
		/* Try to find reserved working buffer */
		node = of_parse_phandle(np, "reserved-working-buffer", 0);
		if (node) {
			u32 addr;
			__be32 *prop;

			prop = of_get_address(node, 0, NULL, NULL);
			if (prop) {
				addr = of_translate_address(node, prop);
				if (addr) {
					fb_data->working_buffer_phys = addr;
					fb_data->working_buffer_virt = ioremap_cache(addr, fb_data->working_buffer_size);
					dev_info(fb_data->info.device, "use reserved working buffer @ 0x%x\n", addr);
					fb_data->is_working_buffer_allocated = false;
					break;
				}
			}
		}

		/* Allocate memory for EPDC working buffer */
		fb_data->working_buffer_virt =
			dma_alloc_coherent(&pdev->dev, fb_data->working_buffer_size,
					&fb_data->working_buffer_phys,
					GFP_DMA | GFP_KERNEL);
		if (fb_data->working_buffer_virt == NULL) {
			dev_err(&pdev->dev, "Can't allocate mem for working buf!\n");
			ret = -ENOMEM;
			goto out_copybuffer;
		}

		dev_info(fb_data->info.device, "allocated working buffer @ 0x%x\n", fb_data->working_buffer_phys);
		fb_data->is_working_buffer_allocated = true;
		break;
	}

	/* initialize the working buffer */
	wk_p = (unsigned short *)fb_data->working_buffer_virt;
	for (i = 0; i < fb_data->cur_mode->vmode->xres *
			fb_data->cur_mode->vmode->yres; i++) {
		*wk_p = 0x00F0;
		wk_p++;
	}

	fb_data->tmp_working_buffer_virt =
	    dma_alloc_coherent(&pdev->dev, fb_data->working_buffer_size,
			       &fb_data->tmp_working_buffer_phys,
			       GFP_DMA | GFP_KERNEL);
	if (fb_data->tmp_working_buffer_virt == NULL) {
		dev_err(&pdev->dev, "Can't allocate mem for tmp working buf!\n");
		ret = -ENOMEM;
		goto out_dma_work_buf;
	}

	/* Initialize EPDC pins */
	pinctrl = devm_pinctrl_get_select_default(&pdev->dev);
	if (IS_ERR(pinctrl)) {
		dev_err(&pdev->dev, "can't get/select pinctrl\n");
		ret = PTR_ERR(pinctrl);
		goto out_dma_work_buf;
	}

	fb_data->in_init = false;

	fb_data->hw_ready = false;
	fb_data->hw_initializing = false;

	/*
	 * Set default waveform mode values.
	 * Should be overwritten via ioctl.
	 */
	fb_data->wv_modes.mode_init = 0;
	fb_data->wv_modes.mode_du = 1;
	fb_data->wv_modes.mode_gc4 = 3;
	fb_data->wv_modes.mode_gc8 = 2;
	fb_data->wv_modes.mode_gc16 = 2;
	fb_data->wv_modes.mode_gc32 = 2;
	fb_data->wv_modes_update = true;

	/* Initialize marker list */

	/* Initialize all LUTs to inactive */
	fb_data->lut_update_order =
		kzalloc(fb_data->num_luts * sizeof(u32 *), GFP_KERNEL);
	if (!fb_data->lut_update_order) {
		ret = -ENOMEM;
		goto out_dma_work_buf;
	}
	for (i = 0; i < fb_data->num_luts; i++)
		fb_data->lut_update_order[i] = 0;

#if defined(EINK_NIGHTMODE)
	fb_data->nightmode_ctrl.start = 217; //at step index 4
	fb_data->xon_gpio = xon_gpio;
	if (xon_gpio) {
		/* Keep the original point at which XON becomes an active output. */
		ret = gpiod_direction_output(xon_gpio, 1);
		if (ret) {
			dev_err_probe(&pdev->dev, ret,
				      "failed to drive EPDC XON GPIO\n");
			goto out_dma_work_buf;
		}
	}

#endif /* end of EINK_NIGHTMODE */
#if defined(CONFIG_LAB126)
	fb_data->mode_sel = 0; /* day mode by default*/
	fb_data->pmic_setting_needed = 1; /* need to set timing and vcom step*/
#endif

	ret = mxc_epdc_probe_create_queues(fb_data);
	if (ret)
		goto out_dma_work_buf;

	fb_data->cur_update = NULL;


	/*
	 * Fill out PxP config data structure based on FB info and
	 * processing tasks required
	 */
	pxp_conf = &fb_data->pxp_conf;
	proc_data = &pxp_conf->proc_data;
	proc_data->pxp_legacy = true;

	/* Initialize non-channel-specific PxP parameters */
	proc_data->drect.left = proc_data->srect.left = 0;
	proc_data->drect.top = proc_data->srect.top = 0;
	proc_data->drect.width = proc_data->srect.width = fb_data->info.var.xres;
	proc_data->drect.height = proc_data->srect.height = fb_data->info.var.yres;
	proc_data->scaling = 0;
	proc_data->hflip = 0;
	proc_data->vflip = 0;
	proc_data->rotate = 0;
	proc_data->bgcolor = 0;
	proc_data->overlay_state = 0;
	proc_data->lut_transform = PXP_LUT_NONE;
	proc_data->lut_map = NULL;

	/*
	 * We initially configure PxP for RGB->YUV conversion,
	 * and only write out Y component of the result.
	 */

	/*
	 * Initialize S0 channel parameters
	 * Parameters should match FB format/width/height
	 */
	pxp_conf->s0_param.pixel_fmt = PXP_PIX_FMT_RGB565;
	pxp_conf->s0_param.width = fb_data->info.var.xres_virtual;
	pxp_conf->s0_param.height = fb_data->info.var.yres;
	pxp_conf->s0_param.color_key = -1;
	pxp_conf->s0_param.color_key_enable = false;

	/*
	 * Initialize OL0 channel parameters
	 * No overlay will be used for PxP operation
	 */
	for (i = 0; i < ARRAY_SIZE(pxp_conf->ol_param); i++) {
		pxp_conf->ol_param[i].combine_enable = false;
		pxp_conf->ol_param[i].width = 0;
		pxp_conf->ol_param[i].height = 0;
		pxp_conf->ol_param[i].pixel_fmt = PXP_PIX_FMT_RGB565;
		pxp_conf->ol_param[i].color_key_enable = false;
		pxp_conf->ol_param[i].color_key = -1;
		pxp_conf->ol_param[i].global_alpha_enable = false;
		pxp_conf->ol_param[i].global_alpha = 0;
		pxp_conf->ol_param[i].local_alpha_enable = false;
	}

	/*
	 * Initialize Output channel parameters
	 * Output is Y-only greyscale
	 * Output width/height will vary based on update region size
	 */
	pxp_conf->out_param.width = fb_data->info.var.xres;
	pxp_conf->out_param.height = fb_data->info.var.yres;
	pxp_conf->out_param.stride = pxp_conf->out_param.width;
	pxp_conf->out_param.pixel_fmt = PXP_PIX_FMT_GREY;

	/* Initialize color map for conversion of 8-bit gray pixels */
	fb_data->pxp_conf.proc_data.lut_map = kmalloc(256, GFP_KERNEL);
	if (fb_data->pxp_conf.proc_data.lut_map == NULL) {
		dev_err(&pdev->dev, "Can't allocate mem for lut map!\n");
		ret = -ENOMEM;
		goto out_dma_work_buf;
	}
	for (i = 0; i < 256; i++)
		fb_data->pxp_conf.proc_data.lut_map[i] = i;

	fb_data->pxp_conf.proc_data.lut_map_updated = true;

	/*
	 * Ensure this is set to NULL here...we will initialize pxp_chan
	 * later in our thread.
	 */
	fb_data->pxp_chan = NULL;

	/* Initialize Scatter-gather list containing 2 buffer addresses. */
	sg = fb_data->sg;
	sg_init_table(sg, SG_NUM);

	/*
	 * For use in PxP transfers:
	 * sg[0] holds the FB buffer pointer
	 * sg[1] holds the Output buffer pointer (configured before TX request)
	 */
	sg_dma_address(&sg[0]) = info->fix.smem_start;
	sg_set_page(&sg[0], virt_to_page(info->screen_base),
		    info->fix.smem_len, offset_in_page(info->screen_base));

	fb_data->order_cnt = 0;
	fb_data->waiting_for_wb = false;
	fb_data->waiting_for_lut = false;
	fb_data->waiting_for_lut15 = false;
	fb_data->waiting_for_idle = false;
	fb_data->blank = FB_BLANK_UNBLANK;
	fb_data->power_state = POWER_STATE_OFF;
	fb_data->powering_down = false;
	fb_data->wait_for_powerdown = false;
	fb_data->updates_active = false;
	fb_data->pwrdown_delay = 0;


#if defined(CONFIG_LAB126)

#if defined(FIX_CURRENT_RESAMPLE)
	fb_data->sw_algo.scan_lines = SCAN_LINE_TOTAL;
	fb_data->sw_algo.count_thres = SCAN_LINE_THRESHOLD;
	fb_data->sw_algo.pixel_thres = TRANSITION_THRESHOLD;
	fb_data->sw_algo.str_thres = STRENGTH_THREASHOLD;
	fb_data->sw_algo.scaled_width = 0;
	fb_data->sw_algo.scaled_height = 0;
	fb_data->sw_algo.scaled_factor = SCALED_FACTOR;
#endif
        fb_data->temp_override = TEMP_USE_AMBIENT;

#endif

#ifdef CONFIG_FB_MXC_EINK_AUTO_UPDATE_MODE
	info->fbdefio = &mxc_epdc_fb_defio;
	ret = fb_deferred_io_init(info);
	if (ret) {
		info->fbdefio = NULL;
		goto out_lutmap;
	}
	fb_data->probe_defio_ready = true;
#endif
	/* Retrieve EPDC IRQ num */
	irq = platform_get_irq(pdev, 0);
	if (irq < 0) {
		dev_err(&pdev->dev, "cannot get IRQ resource\n");
		ret = -ENODEV;
		goto out_dma_work_buf;
	}
	fb_data->epdc_irq = irq;

	/* Register IRQ handler */
	ret = devm_request_irq(&pdev->dev, fb_data->epdc_irq,
				mxc_epdc_irq_handler, 0, "epdc", fb_data);
	if (ret) {
		dev_err(&pdev->dev, "request_irq (%d) failed with error %d\n",
			fb_data->epdc_irq, ret);
		ret = -ENODEV;
		goto out_dma_work_buf;
	}

	fb_data->epdc_irq_requested = true;

	/* fbcon can synchronously initialize the panel during publication. */
	ret = devm_pm_runtime_enable(fb_data->dev);
	if (ret)
		goto out_lutmap;

	/* Register FB */
	ret = register_framebuffer(info);
	/* fbcon may fail after the core has published its registration ref. */
	fb_registered = refcount_read(&info->count) != 0;
	if (ret) {
		dev_err(&pdev->dev,
			"register_framebuffer failed with error %d\n", ret);
		goto out_lutmap;
	}


#ifdef DEFAULT_PANEL_HW_INIT
#if defined(CONFIG_LAB126)
	ret = mxc_epdc_fb_set_par((struct fb_info *)fb_data);
#else
	mutex_lock(&fb_data->blank_mutex);
	ret = mxc_epdc_fb_init_hw((struct fb_info *)fb_data);
	mutex_unlock(&fb_data->blank_mutex);
#endif
	if (ret) {
		dev_err(&pdev->dev, "Failed to initialize HW!\n");
	}
#endif
	ret = mxc_epdc_do_panel_init(fb_data);
	if (ret)
		dev_err(&pdev->dev, "Panel startup refused: %d\n", ret);
	mxc_epdc_waveform_init(fb_data);
	/* Startup snapshot only; framebuffer registration is not readiness. */
	dev_info(&pdev->dev,
		 "ereaderos_epdc_startup ready=%u error=%d panel_ret=%d\n",
		 smp_load_acquire(&fb_data->hw_ready),
		 READ_ONCE(fb_data->hw_init_error), ret);
	/* Keep post-submission failure bound; probe failure would release devres. */
	ret = 0;

        if (device_create_file(&pdev->dev, &dev_attr_temperature_override)<0)
                dev_err(&pdev->dev, "Unable to create mxc_temperature_override file\n");
        if (device_create_file(&pdev->dev, &dev_attr_vcom_mv) < 0)
                dev_err(&pdev->dev, "Unable to create vcom_mv file\n");
#ifdef CONFIG_LAB126
	if (device_create_file(&pdev->dev, &dev_attr_mxc_epdc_debug) < 0)
		dev_err(&pdev->dev, "Unable to create mxc_epdc_debug file\n");
#endif

	goto out;

out_lutmap:
out_dma_work_buf:
out_copybuffer:
out_upd_buffers:
out_upd_lists:
out_dma_fb:
out_cmap:
out_fbdata:
	mxc_epdc_probe_stop_async(pdev, fb_data);
	mxc_epdc_free_updates(fb_data);
	mxc_epdc_free_scratch(fb_data);
	if (fb_data->probe_i2c_registered) {
		i2c_del_driver(&fp9929_driver);
		fp9929_i2c_client = NULL;
	}
	platform_set_drvdata(pdev, NULL);
	mutex_lock(&epdc_owner_mutex);
	if (g_fb_data == fb_data)
		g_fb_data = NULL;
	mutex_unlock(&epdc_owner_mutex);
	if (fb_registered)
		unregister_framebuffer(&fb_data->info);
	else
		mxc_epdc_fb_destroy(&fb_data->info);
out:
	return ret;
}

static void mxc_epdc_fb_remove(struct platform_device *pdev)
{
	struct mxc_epdc_fb_data *fb_data = platform_get_drvdata(pdev);

	epdc_close_callers(fb_data);
	device_remove_file(&pdev->dev, &dev_attr_temperature_override);
	device_remove_file(&pdev->dev, &dev_attr_vcom_mv);
#ifdef CONFIG_LAB126
	device_remove_file(&pdev->dev, &dev_attr_mxc_epdc_debug);
	mxc_epdc_waveform_done(fb_data);
#endif
	mxc_epdc_fb_blank(FB_BLANK_POWERDOWN, &fb_data->info);

	/* Close IRQ/submit/ramp producers before dropping the supplier ref. */
	mxc_epdc_probe_stop_async(pdev, fb_data);

	mxc_epdc_cpu_boost_stop(fb_data);
	mxc_epdc_release_waveform(fb_data);

	mxc_epdc_free_updates(fb_data);
	mxc_epdc_free_scratch(fb_data);

	if (!IS_ERR_OR_NULL(fb_data->gpr))
		regmap_update_bits(fb_data->gpr, fb_data->req_gpr,
			1 << fb_data->req_bit, 1 << fb_data->req_bit);
	platform_set_drvdata(pdev, NULL);
        i2c_del_driver(&fp9929_driver);
	mutex_lock(&epdc_owner_mutex);
	if (g_fb_data == fb_data)
		g_fb_data = NULL;
	mutex_unlock(&epdc_owner_mutex);
	/* This may call fb_destroy immediately. Do not access fb_data after it. */
	unregister_framebuffer(&fb_data->info);
}

#ifdef CONFIG_PM_SLEEP
/* Caller holds blank_mutex; a failed restore keeps updates closed. */
static int mxc_epdc_fb_resume_locked(struct device *dev, int blank, bool was_ready)
{
	struct mxc_epdc_fb_data *data = dev_get_drvdata(dev);
	int ret;

	WRITE_ONCE(data->hw_ready, false);
	ret = epdc_init_settings(data);
	if (ret)
		return ret;
	ret = mxc_epdc_fb_blank_locked(blank, &data->info);
	if (ret)
		return ret;
	data->updates_active = false;
	smp_store_release(&data->hw_ready, was_ready);
	return 0;
}

static int mxc_epdc_fb_suspend(struct device *dev)
{
	struct mxc_epdc_fb_data *data = dev_get_drvdata(dev);
	int ret, rollback, old_delay, old_blank;
	bool was_ready;

	mutex_lock(&data->blank_mutex);
	was_ready = READ_ONCE(data->hw_ready);
	mutex_lock(&data->queue_mutex);
	old_blank = data->blank;
	mutex_unlock(&data->queue_mutex);
	mutex_lock(&data->power_mutex);
	old_delay = data->pwrdown_delay;
	data->pwrdown_delay = FB_POWERDOWN_DISABLE;
	mutex_unlock(&data->power_mutex);
	ret = mxc_epdc_fb_blank_locked(FB_BLANK_POWERDOWN, &data->info);
	if (ret)
		goto restore_delay;

	ret = pinctrl_pm_select_sleep_state(dev);
	if (ret) {
		/* The PM core will not resume a device whose suspend failed. */
		rollback = mxc_epdc_fb_resume_locked(dev, old_blank, was_ready);
		if (rollback)
			dev_err(dev, "Sleep pin rollback failed: %d\n", rollback);
		goto restore_delay;
	}
	mxc_epdc_cpu_boost_stop(data);
	data->mode_sel = 0;
	data->pmic_setting_needed = 1;
	goto out_unlock;

restore_delay:
	mutex_lock(&data->power_mutex);
	data->pwrdown_delay = old_delay;
	mutex_unlock(&data->power_mutex);
out_unlock:
	mutex_unlock(&data->blank_mutex);
	return ret;
}

static int mxc_epdc_fb_resume(struct device *dev)
{
	struct mxc_epdc_fb_data *data = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&data->blank_mutex);
	ret = mxc_epdc_fb_resume_locked(dev, FB_BLANK_UNBLANK,
		READ_ONCE(data->hw_ready));
	if (!ret) {
		mutex_lock(&data->power_mutex);
		data->pwrdown_delay = 0;
		mutex_unlock(&data->power_mutex);
	}
	mutex_unlock(&data->blank_mutex);
	return ret;
}

#else
#define mxc_epdc_fb_suspend	NULL
#define mxc_epdc_fb_resume	NULL
#endif

static const struct dev_pm_ops mxc_epdc_fb_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(mxc_epdc_fb_suspend, mxc_epdc_fb_resume)
};

static void mxc_epdc_fb_shutdown(struct platform_device *pdev)
{
	struct mxc_epdc_fb_data *fb_data = platform_get_drvdata(pdev);
	int ret;

	ret = epdc_shutdown_close_callers(fb_data);
	if (ret) {
		dev_err(&pdev->dev, "EPDC shutdown updates did not drain: %d\n", ret);
		return;
	}

	/* Register access requires both references owned by this callback. */
	ret = clk_prepare_enable(fb_data->epdc_clk_axi);
	if (ret)
		goto failed;
	ret = clk_prepare_enable(fb_data->epdc_clk_pix);
	if (ret)
		goto disable_axi;
	__raw_writel(EPDC_CTRL_CLKGATE, EPDC_CTRL_SET);
	clk_disable_unprepare(fb_data->epdc_clk_pix);
	clk_disable_unprepare(fb_data->epdc_clk_axi);
	return;

disable_axi:
	clk_disable_unprepare(fb_data->epdc_clk_axi);
failed:
	dev_err(&pdev->dev, "EPDC shutdown clock acquisition failed: %d\n", ret);
}

static struct platform_driver mxc_epdc_fb_driver = {
	.probe = mxc_epdc_fb_probe,
	.remove = mxc_epdc_fb_remove,
	.shutdown = mxc_epdc_fb_shutdown,
	.driver = {
		   .name = "imx_epdc_v2_fb",
		   .owner = THIS_MODULE,
		   .of_match_table = of_match_ptr(imx_epdc_dt_ids),
		   .pm = &mxc_epdc_fb_pm_ops,
		   },
};

/* Callback function triggered after PxP receives an EOF interrupt */
static void pxp_dma_done(void *arg, const struct dmaengine_result *result)
{
	struct pxp_tx_desc *tx_desc = to_tx_desc(arg);
	struct dma_chan *chan = tx_desc->txd.chan;
	struct pxp_channel *pxp_chan = to_pxp_channel(chan);
	struct mxc_epdc_fb_data *fb_data = pxp_chan->client;

	/* Copy provider-owned status before publishing completion. */
	fb_data->pxp_tx_result = result->result;
	if (result->result == DMA_TRANS_NOERROR) {
		/*
		 * if epd works in external mode, we should queue epdc_intr_workqueue
		 * after a wfe_a process finishes.
		 */
		if (!READ_ONCE(fb_data->stopping) && fb_data->epdc_wb_mode &&
		    (tx_desc->proc_data.engine_enable & PXP_ENABLE_WFE_A)) {
			pxp_get_collision_info(&fb_data->col_info);
			queue_work(fb_data->epdc_intr_workqueue,
				   &fb_data->epdc_intr_work);
		}

		/* The provider frees its descriptor after this callback returns. */
		fb_data->hist_status = tx_desc->hist_status;
	}

	complete(&fb_data->pxp_tx_cmpl);
}

static bool chan_filter(struct dma_chan *chan, void *arg)
{
	if (imx_dma_is_pxp(chan))
		return true;
	else
		return false;
}

/* Function to request PXP DMA channel */
static int pxp_chan_init(struct mxc_epdc_fb_data *fb_data)
{
	dma_cap_mask_t mask;
	struct dma_chan *chan;

	/*
	 * Request a free channel
	 */
	dma_cap_zero(mask);
	dma_cap_set(DMA_SLAVE, mask);
	dma_cap_set(DMA_PRIVATE, mask);
	chan = dma_request_channel(mask, chan_filter, NULL);
	if (!chan) {
		dev_err(fb_data->dev, "Unsuccessfully received channel!!!!\n");
		return -EBUSY;
	}

	fb_data->pxp_chan = to_pxp_channel(chan);
	fb_data->pxp_chan->client = fb_data;

	init_completion(&fb_data->pxp_tx_cmpl);

	return 0;
}

static int pxp_wfe_a_process_clear_workingbuffer(struct mxc_epdc_fb_data *fb_data,
			      u32 panel_width, u32 panel_height)
{
	dma_cookie_t cookie;
	struct scatterlist *sg = fb_data->sg;
	struct dma_chan *dma_chan;
	struct pxp_tx_desc *desc;
	struct dma_async_tx_descriptor *txd;
	struct pxp_config_data *pxp_conf = &fb_data->pxp_conf;
	struct pxp_proc_data *proc_data = &fb_data->pxp_conf.proc_data;
	int i, j = 0, ret;
	int length;

	dev_dbg(fb_data->dev, "Starting PxP WFE_A process for clearing WB.\n");

	/* First, check to see that we have acquired a PxP Channel object */
	if (fb_data->pxp_chan == NULL) {
		/*
		 * PxP Channel has not yet been created and initialized,
		 * so let's go ahead and try
		 */
		ret = pxp_chan_init(fb_data);
		if (ret) {
			/*
			 * PxP channel init failed, and we can't use the
			 * PxP until the PxP DMA driver has loaded, so we abort
			 */
			dev_err(fb_data->dev, "PxP chan init failed\n");
			return -ENODEV;
		}
	}

	/*
	 * Init completion, so that we
	 * can be properly informed of the completion
	 * of the PxP task when it is done.
	 */
	init_completion(&fb_data->pxp_tx_cmpl);

	dma_chan = &fb_data->pxp_chan->dma_chan;

	txd = dma_chan->device->device_prep_slave_sg(dma_chan, sg, 2 + 4,
						     DMA_MEM_TO_DEV,
						     DMA_PREP_INTERRUPT,
						     NULL);
	if (!txd) {
		dev_err(fb_data->info.device,
			"Error preparing a DMA transaction descriptor.\n");
		return -EIO;
	}

	txd->callback_param = txd;
	txd->callback_result = pxp_dma_done;

	proc_data->working_mode = PXP_MODE_STANDARD;
	proc_data->engine_enable = PXP_ENABLE_WFE_A;
	proc_data->lut = 0;
	proc_data->detection_only = 0;
	proc_data->reagl_en = 0;
	proc_data->partial_update = 0;
	proc_data->alpha_en = 1;
	proc_data->lut_sels = fb_data->luts_complete;
	proc_data->lut_cleanup = 1;

	pxp_conf->wfe_a_fetch_param[0].stride = panel_width;
	pxp_conf->wfe_a_fetch_param[0].width = panel_width;
	pxp_conf->wfe_a_fetch_param[0].height = panel_height;
	pxp_conf->wfe_a_fetch_param[0].paddr = fb_data->phys_addr_black;
	pxp_conf->wfe_a_fetch_param[1].stride = panel_width;
	pxp_conf->wfe_a_fetch_param[1].width = panel_width;
	pxp_conf->wfe_a_fetch_param[1].height = panel_height;
	pxp_conf->wfe_a_fetch_param[1].paddr = fb_data->working_buffer_phys;
	pxp_conf->wfe_a_fetch_param[0].left = 0;
	pxp_conf->wfe_a_fetch_param[0].top = 0;
	pxp_conf->wfe_a_fetch_param[1].left = 0;
	pxp_conf->wfe_a_fetch_param[1].top = 0;

	pxp_conf->wfe_a_store_param[0].stride = panel_width;
	pxp_conf->wfe_a_store_param[0].width = panel_width;
	pxp_conf->wfe_a_store_param[0].height = panel_height;
	pxp_conf->wfe_a_store_param[0].paddr = fb_data->phys_addr_y4c;
	pxp_conf->wfe_a_store_param[1].stride = panel_width;
	pxp_conf->wfe_a_store_param[1].width = panel_width;
	pxp_conf->wfe_a_store_param[1].height = panel_height;
	pxp_conf->wfe_a_store_param[1].paddr = fb_data->working_buffer_phys;
	pxp_conf->wfe_a_store_param[0].left = 0;
	pxp_conf->wfe_a_store_param[0].top = 0;
	pxp_conf->wfe_a_store_param[1].left = 0;
	pxp_conf->wfe_a_store_param[1].top = 0;

	desc = to_tx_desc(txd);
	length = desc->len;

	memcpy(&desc->proc_data, proc_data, sizeof(struct pxp_proc_data));
	for (i = 0; i < length; i++) {
		if (i == 0 || i == 1) {/* wfe_a won't use s0 or output at all */
			desc = desc->next;

		} else if ((pxp_conf->proc_data.engine_enable & PXP_ENABLE_WFE_A) && (j < 4)) {
			for (j = 0; j < 4; j++) {
				if (j == 0) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->wfe_a_fetch_param[0],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_WFE_A_FETCH0;
				} else if (j == 1) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->wfe_a_fetch_param[1],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_WFE_A_FETCH1;
				} else if (j == 2) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->wfe_a_store_param[0],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_WFE_A_STORE0;
				} else if (j == 3) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->wfe_a_store_param[1],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_WFE_A_STORE1;
				}

				desc = desc->next;
			}

			i += 4;
		}
	}

	/* Submitting our TX starts the PxP processing task */
	cookie = txd->tx_submit(txd);
	if (cookie < 0) {
		dev_err(fb_data->info.device, "Error sending FB through PxP\n");
		return -EIO;
	}


	/* trigger ePxP */
	dma_async_issue_pending(dma_chan);

	return 0;
}

static int pxp_clear_wb_work_func(struct mxc_epdc_fb_data *fb_data)
{
	unsigned int hist_stat;
	int ret;

	dev_dbg(fb_data->dev, "PxP WFE to clear working buffer.\n");

	ret = epdc_powerup(fb_data);
	if (ret)
		return ret;

	mutex_lock(&fb_data->pxp_mutex);
	ret = pxp_wfe_a_process_clear_workingbuffer(fb_data, fb_data->cur_mode->vmode->xres, fb_data->cur_mode->vmode->yres);
	if (ret) {
		dev_err(fb_data->dev, "Unable to submit PxP update task.\n");
		mutex_unlock(&fb_data->pxp_mutex);
		return ret;
	}
	mutex_unlock(&fb_data->pxp_mutex);


	/* This is a blocking call, so upon return PxP tx should be done */
	mutex_lock(&fb_data->pxp_mutex);
	ret = pxp_complete_update(fb_data, &hist_stat);
	if (ret) {
		dev_err(fb_data->dev, "Unable to complete PxP update task: clear wb process\n");
		mutex_unlock(&fb_data->pxp_mutex);
		return ret;
	}
	mutex_unlock(&fb_data->pxp_mutex);

	return 0;
}


#if defined(FIX_CURRENT_RESAMPLE)
struct local_pxp_config_data {
	struct pxp_layer_param s0_param;
	struct pxp_layer_param out_param;
	struct pxp_proc_data proc_data;
};
static int pxp_legacy_process_resample(struct mxcfb_update_data *upd_data, struct mxc_epdc_fb_data *fb_data,
			      u32 scaled_width, u32 scaled_height, u32 down_up)
{
	int i, ret;
	int length;
	struct dma_async_tx_descriptor *txd;
	struct scatterlist *sg = fb_data->sg;
	struct dma_chan *dma_chan;
	struct local_pxp_config_data local_pxp_conf;
	struct local_pxp_config_data *pxp_conf=&local_pxp_conf;
	struct pxp_proc_data *proc_data = &local_pxp_conf.proc_data;
	struct pxp_tx_desc *desc;
	dma_cookie_t cookie;

	if (mxc_epdc_debugging)
		printk(KERN_INFO"mxc_epdc_fb:Starting PxP resample process.\n");

	/* First, check to see that we have acquired a PxP Channel object */
	if (fb_data->pxp_chan == NULL) {
		/*
		 * PxP Channel has not yet been created and initialized,
		 * so let's go ahead and try
		 */
		ret = pxp_chan_init(fb_data);
		if (ret) {
			/*
			 * PxP channel init failed, and we can't use the
			 * PxP until the PxP DMA driver has loaded, so we abort
			 */
			dev_err(fb_data->dev, "PxP chan init failed\n");
			return -ENODEV;
		}
	}

	/*
	 * Init completion, so that we
	 * can be properly informed of the completion
	 * of the PxP task when it is done.
	 */
	init_completion(&fb_data->pxp_tx_cmpl);

	dma_chan = &fb_data->pxp_chan->dma_chan;

	txd = dma_chan->device->device_prep_slave_sg(dma_chan, sg, 2,
							 DMA_MEM_TO_DEV,
							 DMA_PREP_INTERRUPT,
							 NULL);
	if (!txd) {
		dev_err(fb_data->info.device,
			"Error preparing a DMA transaction descriptor.\n");
		return -EIO;
	}

	txd->callback_param = txd;
	txd->callback_result = pxp_dma_done;

	memset(pxp_conf,0,sizeof(*pxp_conf));
	proc_data->pxp_legacy = true;
	proc_data->lut_map = fb_data->pxp_conf.proc_data.lut_map;

	/* doing scaling for a larger update region coverring the whole line */
	if (down_up) { /* down sample from frame 0 to frame 1 */
		proc_data->srect.width = fb_data->info.var.xres_virtual;
		proc_data->srect.height = upd_data->update_region.height;
		proc_data->drect.width =  scaled_width;
		proc_data->drect.height = scaled_height;

		pxp_conf->s0_param.pixel_fmt =PXP_PIX_FMT_GREY;
		pxp_conf->s0_param.width = fb_data->info.var.xres_virtual;
		pxp_conf->s0_param.height = upd_data->update_region.height;
		pxp_conf->s0_param.stride = fb_data->info.var.xres_virtual;
		pxp_conf->s0_param.paddr = fb_data->phys_start +
			upd_data->update_region.top*fb_data->info.var.xres_virtual;

		pxp_conf->out_param.pixel_fmt = PXP_PIX_FMT_GREY;
		pxp_conf->out_param.width = scaled_width;
		pxp_conf->out_param.height =scaled_height;
		pxp_conf->out_param.stride = scaled_width;
		pxp_conf->out_param.paddr = fb_data->phys_addr_updbuf[0];
	} else { /* up sample from frame 1 to frame 0 */
		proc_data->srect.width =  scaled_width;
		proc_data->srect.height = scaled_height;
		proc_data->drect.width = fb_data->info.var.xres_virtual;
		proc_data->drect.height = upd_data->update_region.height;

		pxp_conf->s0_param.pixel_fmt =PXP_PIX_FMT_GREY;
		pxp_conf->s0_param.width = scaled_width;
		pxp_conf->s0_param.height = scaled_height;
		pxp_conf->s0_param.stride = scaled_width;
		pxp_conf->s0_param.paddr = fb_data->phys_addr_updbuf[0];

		pxp_conf->out_param.pixel_fmt = PXP_PIX_FMT_GREY;
		pxp_conf->out_param.width = fb_data->info.var.xres_virtual;
		pxp_conf->out_param.height = upd_data->update_region.height;
		pxp_conf->out_param.stride = fb_data->info.var.xres_virtual;
		pxp_conf->out_param.paddr = fb_data->phys_start +
			upd_data->update_region.top*fb_data->info.var.xres_virtual;
	}

	/* we should pass the rotated values to PXP */
	if ((proc_data->rotate == 90) || (proc_data->rotate == 270)) {
	} else {
	}

	desc = to_tx_desc(txd);
	length = desc->len;
	for (i = 0; i < length; i++) {
		if (i == 0) {	/* S0 */
			memcpy(&desc->proc_data, &pxp_conf->proc_data, sizeof(struct pxp_proc_data));
			memcpy(&desc->layer_param.s0_param, &pxp_conf->s0_param, sizeof(struct pxp_layer_param));
			desc = desc->next;
		} else if (i == 1) {	/* Output */
			memcpy(&desc->layer_param.out_param, &pxp_conf->out_param, sizeof(struct pxp_layer_param));
			desc = desc->next;
		} else if (i == 2) {
			/* OverLay */
			//memcpy(&desc->layer_param.ol_param, &pxp_conf->ol_param, sizeof(struct pxp_layer_param));
			//desc = desc->next;
		}
	}

	/* Submitting our TX starts the PxP processing task */
	cookie = txd->tx_submit(txd);
	if (cookie < 0) {
		dev_err(fb_data->info.device, "Error sending FB through PxP\n");
		return -EIO;
	}


	/* trigger ePxP */
	dma_async_issue_pending(dma_chan);

	return 0;
}
#endif

/* PS_AS_OUT */
static int pxp_legacy_process(struct mxc_epdc_fb_data *fb_data,
			      u32 src_width, u32 src_height,
			      struct mxcfb_rect *update_region)
{
	dma_cookie_t cookie;
	struct scatterlist *sg = fb_data->sg;
	struct dma_chan *dma_chan;
	struct pxp_tx_desc *desc;
	struct dma_async_tx_descriptor *txd;
	struct pxp_config_data *pxp_conf = &fb_data->pxp_conf;
	struct pxp_proc_data *proc_data = &fb_data->pxp_conf.proc_data;
	int i, ret;
	int length;

	dev_dbg(fb_data->dev, "Starting PxP legacy process.\n");

	/* First, check to see that we have acquired a PxP Channel object */
	if (fb_data->pxp_chan == NULL) {
		/*
		 * PxP Channel has not yet been created and initialized,
		 * so let's go ahead and try
		 */
		ret = pxp_chan_init(fb_data);
		if (ret) {
			/*
			 * PxP channel init failed, and we can't use the
			 * PxP until the PxP DMA driver has loaded, so we abort
			 */
			dev_err(fb_data->dev, "PxP chan init failed\n");
			return -ENODEV;
		}
	}

	/*
	 * Init completion, so that we
	 * can be properly informed of the completion
	 * of the PxP task when it is done.
	 */
	init_completion(&fb_data->pxp_tx_cmpl);

	dma_chan = &fb_data->pxp_chan->dma_chan;

	txd = dma_chan->device->device_prep_slave_sg(dma_chan, sg, 2,
						     DMA_MEM_TO_DEV,
						     DMA_PREP_INTERRUPT,
						     NULL);
	if (!txd) {
		dev_err(fb_data->info.device,
			"Error preparing a DMA transaction descriptor.\n");
		return -EIO;
	}

	txd->callback_param = txd;
	txd->callback_result = pxp_dma_done;

	proc_data->working_mode = PXP_MODE_LEGACY;
	proc_data->engine_enable = PXP_ENABLE_PS_AS_OUT;

	/*
	 * Configure PxP for processing of new update region
	 * The rest of our config params were set up in
	 * probe() and should not need to be changed.
	 */
	pxp_conf->s0_param.width = src_width;
	pxp_conf->s0_param.height = src_height;
	proc_data->srect.top = update_region->top;
	proc_data->srect.left = update_region->left;
	proc_data->srect.width = update_region->width;
	proc_data->srect.height = update_region->height;
	proc_data->lut_cleanup = 0;

	/*
	 * Because only YUV/YCbCr image can be scaled, configure
	 * drect equivalent to srect, as such do not perform scaling.
	 */
	proc_data->drect.top = 0;
	proc_data->drect.left = 0;

	/* PXP expects rotation in terms of degrees */
	proc_data->rotate = fb_data->epdc_fb_var.rotate * 90;
	if (proc_data->rotate > 270)
		proc_data->rotate = 0;

	/* we should pass the rotated values to PXP */
	if ((proc_data->rotate == 90) || (proc_data->rotate == 270)) {
		proc_data->drect.width = proc_data->srect.height;
		proc_data->drect.height = proc_data->srect.width;
		pxp_conf->out_param.width = update_region->height;
		pxp_conf->out_param.height = update_region->width;
		pxp_conf->out_param.stride = update_region->height;
	} else {
		proc_data->drect.width = proc_data->srect.width;
		proc_data->drect.height = proc_data->srect.height;
		pxp_conf->out_param.width = update_region->width;
		pxp_conf->out_param.height = update_region->height;
		pxp_conf->out_param.stride = update_region->width;
	}

	/* For EPDC v2.0, we need output to be 64-bit
	 * aligned since EPDC stride does not work. */
	if (fb_data->rev <= 20)
		pxp_conf->out_param.stride = ALIGN(pxp_conf->out_param.stride, 8);

	desc = to_tx_desc(txd);
	length = desc->len;

	for (i = 0; i < length; i++) {
		if (i == 0) {/* S0 */
			memcpy(&desc->proc_data, proc_data, sizeof(struct pxp_proc_data));
			pxp_conf->s0_param.paddr = sg_dma_address(&sg[0]);
			memcpy(&desc->layer_param.s0_param, &pxp_conf->s0_param,
				sizeof(struct pxp_layer_param));
			desc = desc->next;

		} else if (i == 1) {
			pxp_conf->out_param.paddr = sg_dma_address(&sg[1]);
			memcpy(&desc->layer_param.out_param, &pxp_conf->out_param,
				sizeof(struct pxp_layer_param));
			desc = desc->next;
		}
	}

	/* Submitting our TX starts the PxP processing task */
	cookie = txd->tx_submit(txd);
	if (cookie < 0) {
		dev_err(fb_data->info.device, "Error sending FB through PxP\n");
		return -EIO;
	}


	/* trigger ePxP */
	dma_async_issue_pending(dma_chan);

	return 0;
}

static int pxp_process_dithering(struct mxc_epdc_fb_data *fb_data,
			      struct mxcfb_rect *update_region)
{
	dma_cookie_t cookie;
	struct scatterlist *sg = fb_data->sg;
	struct dma_chan *dma_chan;
	struct pxp_tx_desc *desc;
	struct dma_async_tx_descriptor *txd;
	struct pxp_config_data *pxp_conf = &fb_data->pxp_conf;
	struct pxp_proc_data *proc_data = &fb_data->pxp_conf.proc_data;
	int i, j = 0, ret;
	int length;

	dev_dbg(fb_data->dev, "Starting PxP Dithering process.\n");

	/* First, check to see that we have acquired a PxP Channel object */
	if (fb_data->pxp_chan == NULL) {
		/*
		 * PxP Channel has not yet been created and initialized,
		 * so let's go ahead and try
		 */
		ret = pxp_chan_init(fb_data);
		if (ret) {
			/*
			 * PxP channel init failed, and we can't use the
			 * PxP until the PxP DMA driver has loaded, so we abort
			 */
			dev_err(fb_data->dev, "PxP chan init failed\n");
			return -ENODEV;
		}
	}

	/*
	 * Init completion, so that we
	 * can be properly informed of the completion
	 * of the PxP task when it is done.
	 */
	init_completion(&fb_data->pxp_tx_cmpl);

	dma_chan = &fb_data->pxp_chan->dma_chan;

	txd = dma_chan->device->device_prep_slave_sg(dma_chan, sg, 2 + 4,
						     DMA_MEM_TO_DEV,
						     DMA_PREP_INTERRUPT,
						     NULL);
	if (!txd) {
		dev_err(fb_data->info.device,
			"Error preparing a DMA transaction descriptor.\n");
		return -EIO;
	}

	txd->callback_param = txd;
	txd->callback_result = pxp_dma_done;

	proc_data->working_mode = PXP_MODE_STANDARD;
	proc_data->engine_enable = PXP_ENABLE_DITHER;

	pxp_conf->dither_fetch_param[0].stride = update_region->width;
	pxp_conf->dither_fetch_param[0].width = update_region->width;
	pxp_conf->dither_fetch_param[0].height = update_region->height;
#ifdef USE_PS_AS_OUTPUT
	pxp_conf->dither_fetch_param[0].paddr = sg_dma_address(&sg[1]);
#else
	pxp_conf->dither_fetch_param[0].paddr = sg_dma_address(&sg[0]);
#endif
	pxp_conf->dither_fetch_param[1].stride = update_region->width;
	pxp_conf->dither_fetch_param[1].width = update_region->width;
	pxp_conf->dither_fetch_param[1].height = update_region->height;
	pxp_conf->dither_fetch_param[1].paddr = pxp_conf->dither_fetch_param[0].paddr;

	pxp_conf->dither_store_param[0].stride = update_region->width;
	pxp_conf->dither_store_param[0].width = update_region->width;
	pxp_conf->dither_store_param[0].height = update_region->height;
	pxp_conf->dither_store_param[0].paddr = fb_data->phys_addr_y4;
	pxp_conf->dither_store_param[1].stride = update_region->width;
	pxp_conf->dither_store_param[1].width = update_region->width;
	pxp_conf->dither_store_param[1].height = update_region->height;
	pxp_conf->dither_store_param[1].paddr = pxp_conf->dither_store_param[0].paddr;

	desc = to_tx_desc(txd);
	length = desc->len;

	for (i = 0; i < length; i++) {
		if (i == 0) {/* S0 */
			memcpy(&desc->proc_data, proc_data, sizeof(struct pxp_proc_data));
			pxp_conf->s0_param.paddr = sg_dma_address(&sg[0]);
			memcpy(&desc->layer_param.s0_param, &pxp_conf->s0_param,
				sizeof(struct pxp_layer_param));
			desc = desc->next;
		} else if (i == 1) {
			pxp_conf->out_param.paddr = sg_dma_address(&sg[1]);
			memcpy(&desc->layer_param.out_param, &pxp_conf->out_param,
				sizeof(struct pxp_layer_param));
			desc = desc->next;
		} else if ((pxp_conf->proc_data.engine_enable & PXP_ENABLE_DITHER) && (j < 4)) {
			for (j = 0; j < 4; j++) {
				if (j == 0) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->dither_fetch_param[0],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_DITHER_FETCH0;
				} else if (j == 1) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->dither_fetch_param[1],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_DITHER_FETCH1;
				} else if (j == 2) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->dither_store_param[0],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_DITHER_STORE0;
				} else if (j == 3) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->dither_store_param[1],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_DITHER_STORE1;
				}

				desc = desc->next;
			}

			i += 4;
		}
	}

	/* Submitting our TX starts the PxP processing task */
	cookie = txd->tx_submit(txd);
	if (cookie < 0) {
		dev_err(fb_data->info.device, "Error sending FB through PxP\n");
		return -EIO;
	}


	/* trigger ePxP */
	dma_async_issue_pending(dma_chan);

	return 0;
}

/*
 * Function to call PxP DMA driver and send our latest FB update region
 * through the PxP and out to an intermediate buffer.
 * Note: This is a blocking call, so upon return the PxP tx should be complete.
 */
static int pxp_wfe_a_process(struct mxc_epdc_fb_data *fb_data,
			     struct mxcfb_rect *update_region,
			     struct update_data_list *upd_data_list)
{
	dma_cookie_t cookie;
	struct scatterlist *sg = fb_data->sg;
	struct dma_chan *dma_chan;
	struct pxp_tx_desc *desc;
	struct dma_async_tx_descriptor *txd;
	struct pxp_config_data *pxp_conf = &fb_data->pxp_conf;
	struct pxp_proc_data *proc_data = &fb_data->pxp_conf.proc_data;
	int i, j = 0, ret;
	int length;
	bool is_transform;

	dev_dbg(fb_data->dev, "Starting PxP WFE_A process.\n");

	/* First, check to see that we have acquired a PxP Channel object */
	if (fb_data->pxp_chan == NULL) {
		/*
		 * PxP Channel has not yet been created and initialized,
		 * so let's go ahead and try
		 */
		ret = pxp_chan_init(fb_data);
		if (ret) {
			/*
			 * PxP channel init failed, and we can't use the
			 * PxP until the PxP DMA driver has loaded, so we abort
			 */
			dev_err(fb_data->dev, "PxP chan init failed\n");
			return -ENODEV;
		}
	}

	/*
	 * Init completion, so that we
	 * can be properly informed of the completion
	 * of the PxP task when it is done.
	 */
	init_completion(&fb_data->pxp_tx_cmpl);

	dma_chan = &fb_data->pxp_chan->dma_chan;

	txd = dma_chan->device->device_prep_slave_sg(dma_chan, sg, 2 + 4,
						     DMA_MEM_TO_DEV,
						     DMA_PREP_INTERRUPT,
						     NULL);
	if (!txd) {
		dev_err(fb_data->info.device,
			"Error preparing a DMA transaction descriptor.\n");
		return -EIO;
	}

	txd->callback_param = txd;
	txd->callback_result = pxp_dma_done;

	proc_data->working_mode = PXP_MODE_STANDARD;
	proc_data->engine_enable = PXP_ENABLE_WFE_A;
	proc_data->lut = upd_data_list->lut_num;
	proc_data->alpha_en = 0;
	proc_data->lut_sels = fb_data->luts_complete;
	proc_data->lut_status_1 = __raw_readl(EPDC_STATUS_LUTS);
	proc_data->lut_status_2 = __raw_readl(EPDC_STATUS_LUTS2);
	proc_data->lut_cleanup = 0;

	if (upd_data_list->update_desc->upd_data.flags & EPDC_FLAG_TEST_COLLISION) {
		proc_data->detection_only = 1;
		dev_dbg(fb_data->info.device,
			 "collision test_only send to pxp\n");
	} else
		proc_data->detection_only = 0;

	if (upd_data_list->update_desc->upd_data.update_mode == UPDATE_MODE_PARTIAL)
		proc_data->partial_update = 1;
	else
		proc_data->partial_update = 0;

	/* fetch0 is upd buffer */
	pxp_conf->wfe_a_fetch_param[0].stride = upd_data_list->update_desc->epdc_stride;
	pxp_conf->wfe_a_fetch_param[0].width = update_region->width;
	pxp_conf->wfe_a_fetch_param[0].height = update_region->height;
	/* upd buffer left and top should be always 0 */
	pxp_conf->wfe_a_fetch_param[0].left = 0;
	pxp_conf->wfe_a_fetch_param[0].top = 0;
	if (proc_data->dither_mode) {
		pxp_conf->wfe_a_fetch_param[0].paddr = fb_data->phys_addr_y4;
	} else {
		is_transform = (((upd_data_list->update_desc->upd_data.flags &
			(EPDC_FLAG_ENABLE_INVERSION | EPDC_FLAG_USE_DITHERING_Y1 |
			EPDC_FLAG_USE_DITHERING_Y4 | EPDC_FLAG_FORCE_MONOCHROME |
			EPDC_FLAG_USE_CMAP)) || use_cmap) && (proc_data->scaling == 0) &&
			(proc_data->hflip == 0) && (proc_data->vflip == 0)) ?
			true : false;


		if ((fb_data->epdc_fb_var.rotate == FB_ROTATE_UR) &&
			(fb_data->epdc_fb_var.grayscale == GRAYSCALE_8BIT) &&
			!is_transform && (proc_data->dither_mode == 0) &&
			!(upd_data_list->update_desc->upd_data.flags &
			EPDC_FLAG_USE_ALT_BUFFER) &&
			!fb_data->restrict_width && !halftone_needed) {
			sg_dma_address(&sg[0]) = fb_data->info.fix.smem_start;
			sg_set_page(&sg[0],
				virt_to_page(fb_data->info.screen_base),
				fb_data->info.fix.smem_len,
				offset_in_page(fb_data->info.screen_base));
			pxp_conf->wfe_a_fetch_param[0].paddr =
				sg_dma_address(&sg[0]);
			pxp_conf->wfe_a_fetch_param[0].left = update_region->left;
			pxp_conf->wfe_a_fetch_param[0].top = update_region->top;
		} else
			pxp_conf->wfe_a_fetch_param[0].paddr =
				upd_data_list->phys_addr + upd_data_list->update_desc->epdc_offs;
	}

	/* fetch1 is working buffer */
	pxp_conf->wfe_a_fetch_param[1].stride = fb_data->cur_mode->vmode->xres;
	pxp_conf->wfe_a_fetch_param[1].width = update_region->width;
	pxp_conf->wfe_a_fetch_param[1].height = update_region->height;
	pxp_conf->wfe_a_fetch_param[1].paddr = fb_data->working_buffer_phys;
	pxp_conf->wfe_a_fetch_param[1].left = update_region->left;
	pxp_conf->wfe_a_fetch_param[1].top = update_region->top;

	/* store0 is y4c buffer */
	pxp_conf->wfe_a_store_param[0].stride = fb_data->cur_mode->vmode->xres;
	pxp_conf->wfe_a_store_param[0].width = update_region->width;
	pxp_conf->wfe_a_store_param[0].height = update_region->height;
	pxp_conf->wfe_a_store_param[0].paddr = fb_data->phys_addr_y4c;

	/* store1 is (temp) working buffer */
	pxp_conf->wfe_a_store_param[1].stride = fb_data->cur_mode->vmode->xres;
	pxp_conf->wfe_a_store_param[1].width = update_region->width;
	pxp_conf->wfe_a_store_param[1].height = update_region->height;
	if (proc_data->reagl_en)
		pxp_conf->wfe_a_store_param[1].paddr = fb_data->tmp_working_buffer_phys;
	else
		pxp_conf->wfe_a_store_param[1].paddr = fb_data->working_buffer_phys;
	pxp_conf->wfe_a_store_param[1].left = update_region->left;
	pxp_conf->wfe_a_store_param[1].top = update_region->top;

	desc = to_tx_desc(txd);
	length = desc->len;

	memcpy(&desc->proc_data, proc_data, sizeof(struct pxp_proc_data));
	for (i = 0; i < length; i++) {
		if (i == 0 || i == 1) {/* wfe_a won't use s0 or output at all */
			desc = desc->next;
		} else if ((pxp_conf->proc_data.engine_enable & PXP_ENABLE_WFE_A) && (j < 4)) {
			for (j = 0; j < 4; j++) {
				if (j == 0) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->wfe_a_fetch_param[0],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_WFE_A_FETCH0;
				} else if (j == 1) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->wfe_a_fetch_param[1],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_WFE_A_FETCH1;
				} else if (j == 2) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->wfe_a_store_param[0],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_WFE_A_STORE0;
				} else if (j == 3) {
					memcpy(&desc->layer_param.processing_param,
					       &pxp_conf->wfe_a_store_param[1],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.flag = PXP_BUF_FLAG_WFE_A_STORE1;
				}

				desc = desc->next;
			}

			i += 4;
		}
	}

	/* Submitting our TX starts the PxP processing task */
	cookie = txd->tx_submit(txd);
	if (cookie < 0) {
		dev_err(fb_data->info.device, "Error sending FB through PxP\n");
		return -EIO;
	}


	/* trigger ePxP */
	dma_async_issue_pending(dma_chan);

	return 0;
}

/* For REAGL/-D processing */
static int pxp_wfe_b_process_update(struct mxc_epdc_fb_data *fb_data,
			      struct mxcfb_rect *update_region)
{
	dma_cookie_t cookie;
	struct scatterlist *sg = fb_data->sg;
	struct dma_chan *dma_chan;
	struct pxp_tx_desc *desc;
	struct dma_async_tx_descriptor *txd;
	struct pxp_config_data *pxp_conf = &fb_data->pxp_conf;
	struct pxp_proc_data *proc_data = &fb_data->pxp_conf.proc_data;
	int i, j = 0, ret;
	int length;

	dev_dbg(fb_data->dev, "Starting PxP WFE_B process.\n");

	/* First, check to see that we have acquired a PxP Channel object */
	if (fb_data->pxp_chan == NULL) {
		/*
		 * PxP Channel has not yet been created and initialized,
		 * so let's go ahead and try
		 */
		ret = pxp_chan_init(fb_data);
		if (ret) {
			/*
			 * PxP channel init failed, and we can't use the
			 * PxP until the PxP DMA driver has loaded, so we abort
			 */
			dev_err(fb_data->dev, "PxP chan init failed\n");
			return -ENODEV;
		}
	}

	/*
	 * Init completion, so that we
	 * can be properly informed of the completion
	 * of the PxP task when it is done.
	 */
	init_completion(&fb_data->pxp_tx_cmpl);

	dma_chan = &fb_data->pxp_chan->dma_chan;

	txd = dma_chan->device->device_prep_slave_sg(dma_chan, sg, 2 + 4,
						     DMA_MEM_TO_DEV,
						     DMA_PREP_INTERRUPT,
						     NULL);
	if (!txd) {
		dev_err(fb_data->info.device,
			"Error preparing a DMA transaction descriptor.\n");
		return -EIO;
	}

	txd->callback_param = txd;
	txd->callback_result = pxp_dma_done;

	proc_data->working_mode = PXP_MODE_STANDARD;
	proc_data->engine_enable = PXP_ENABLE_WFE_B;
	proc_data->lut_update = false;
	proc_data->lut_cleanup = 0;

	pxp_conf->wfe_b_fetch_param[0].stride = fb_data->cur_mode->vmode->xres;
	pxp_conf->wfe_b_fetch_param[0].width = fb_data->cur_mode->vmode->xres;
	pxp_conf->wfe_b_fetch_param[0].height = fb_data->cur_mode->vmode->yres;
	pxp_conf->wfe_b_fetch_param[0].paddr = fb_data->phys_addr_black;
	pxp_conf->wfe_b_fetch_param[1].stride = fb_data->cur_mode->vmode->xres;
	pxp_conf->wfe_b_fetch_param[1].width = update_region->width;
	pxp_conf->wfe_b_fetch_param[1].height = update_region->height;
	pxp_conf->wfe_b_fetch_param[1].top = update_region->top;
	pxp_conf->wfe_b_fetch_param[1].left = update_region->left;
	pxp_conf->wfe_b_fetch_param[1].paddr = fb_data->tmp_working_buffer_phys;

	pxp_conf->wfe_b_store_param[0].stride = fb_data->cur_mode->vmode->xres;
	pxp_conf->wfe_b_store_param[0].width = update_region->width;
	pxp_conf->wfe_b_store_param[0].height = update_region->height;
	pxp_conf->wfe_b_store_param[0].top = update_region->top;
	pxp_conf->wfe_b_store_param[0].left = update_region->left;
	pxp_conf->wfe_b_store_param[0].paddr = fb_data->working_buffer_phys;
	pxp_conf->wfe_b_store_param[1].stride = fb_data->cur_mode->vmode->xres;
	pxp_conf->wfe_b_store_param[1].width = update_region->width;
	pxp_conf->wfe_b_store_param[1].height = update_region->height;
	pxp_conf->wfe_b_store_param[1].paddr = 0;

	desc = to_tx_desc(txd);
	length = desc->len;

	for (i = 0; i < length; i++) {
		if (i == 0) {	/* S0 */
			memcpy(&desc->proc_data, proc_data,
			       sizeof(struct pxp_proc_data));
			pxp_conf->s0_param.paddr = sg_dma_address(&sg[0]);
			memcpy(&desc->layer_param.s0_param, &pxp_conf->s0_param,
			       sizeof(struct pxp_layer_param));
			desc = desc->next;
		} else if (i == 1) {
			pxp_conf->out_param.paddr = sg_dma_address(&sg[1]);
			memcpy(&desc->layer_param.out_param,
			       &pxp_conf->out_param,
			       sizeof(struct pxp_layer_param));
			desc = desc->next;
		} else
		    if ((pxp_conf->proc_data.engine_enable & PXP_ENABLE_WFE_B)
			&& (j < 4)) {
			for (j = 0; j < 4; j++) {
				if (j == 0) {
					memcpy(&desc->layer_param.
					       processing_param,
					       &pxp_conf->wfe_b_fetch_param[0],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.
					    flag = PXP_BUF_FLAG_WFE_B_FETCH0;
				} else if (j == 1) {
					memcpy(&desc->layer_param.
					       processing_param,
					       &pxp_conf->wfe_b_fetch_param[1],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.
					    flag = PXP_BUF_FLAG_WFE_B_FETCH1;
				} else if (j == 2) {
					memcpy(&desc->layer_param.
					       processing_param,
					       &pxp_conf->wfe_b_store_param[0],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.
					    flag = PXP_BUF_FLAG_WFE_B_STORE0;
				} else if (j == 3) {
					memcpy(&desc->layer_param.
					       processing_param,
					       &pxp_conf->wfe_b_store_param[1],
					       sizeof(struct pxp_layer_param));
					desc->layer_param.processing_param.
					    flag = PXP_BUF_FLAG_WFE_B_STORE1;
				}

				desc = desc->next;
			}

			i += 4;
		}
	}

	/* Submitting our TX starts the PxP processing task */
	cookie = txd->tx_submit(txd);
	if (cookie < 0) {
		dev_err(fb_data->info.device, "Error sending FB through PxP\n");
		return -EIO;
	}


	/* trigger ePxP */
	dma_async_issue_pending(dma_chan);

	return 0;
}

static int pxp_complete_update(struct mxc_epdc_fb_data *fb_data, u32 *hist_stat)
{
	int ret;
	/*
	 * Wait for completion event, which will be set
	 * through our TX callback function.
	 */
	ret = wait_for_completion_timeout(&fb_data->pxp_tx_cmpl, HZ * 2);
	if (ret <= 0) {
		dev_info(fb_data->info.device,
			 "PxP operation failed due to %s\n",
			 ret < 0 ? "user interrupt" : "timeout");
		dma_release_channel(&fb_data->pxp_chan->dma_chan);
		fb_data->pxp_chan = NULL;
		return ret ? : -ETIMEDOUT;
	}

	if (fb_data->pxp_tx_result != DMA_TRANS_NOERROR) {
		dma_release_channel(&fb_data->pxp_chan->dma_chan);
		fb_data->pxp_chan = NULL;
		return -EIO;
	}

	if ((fb_data->pxp_conf.proc_data.lut_transform & PXP_LUT_USE_CMAP) &&
		fb_data->pxp_conf.proc_data.lut_map_updated)
		fb_data->pxp_conf.proc_data.lut_map_updated = false;

	*hist_stat = fb_data->hist_status;
	dma_release_channel(&fb_data->pxp_chan->dma_chan);
	fb_data->pxp_chan = NULL;

	dev_dbg(fb_data->dev, "TX completed\n");

	return 0;
}

/*
 * Different dithering algorithm can be used. We chose
 * to implement Bill Atkinson's algorithm as an example
 * Thanks Bill Atkinson for his dithering algorithm.
 */

/*
 * Dithering algorithm implementation - Y8->Y1 version 1.0 for i.MX
 */
static void do_dithering_processing_Y1_v1_0(
		unsigned char *update_region_virt_ptr,
		dma_addr_t update_region_phys_ptr,
		struct mxcfb_rect *update_region,
		unsigned long update_region_stride,
		int *err_dist)
{

	/* create a temp error distribution array */
	int bwPix;
	int y;
	int col;
	int *err_dist_l0, *err_dist_l1, *err_dist_l2, distrib_error;
	int width_3 = update_region->width + 3;
	char *y8buf;
	int x_offset = 0;

	/* prime a few elements the error distribution array */
	for (y = 0; y < update_region->height; y++) {
		/* Dithering the Y8 in sbuf to BW suitable for A2 waveform */
		err_dist_l0 = err_dist + (width_3) * (y % 3);
		err_dist_l1 = err_dist + (width_3) * ((y + 1) % 3);
		err_dist_l2 = err_dist + (width_3) * ((y + 2) % 3);

		y8buf = update_region_virt_ptr + x_offset;

		/* scan the line and convert the Y8 to BW */
		for (col = 1; col <= update_region->width; col++) {
			bwPix = *(err_dist_l0 + col) + *y8buf;

			if (bwPix >= 128) {
				*y8buf++ = 0xff;
				distrib_error = (bwPix - 255) >> 3;
			} else {
				*y8buf++ = 0;
				distrib_error = bwPix >> 3;
			}

			/* modify the error distribution buffer */
			*(err_dist_l0 + col + 2) += distrib_error;
			*(err_dist_l1 + col + 1) += distrib_error;
			*(err_dist_l0 + col + 1) += distrib_error;
			*(err_dist_l1 + col - 1) += distrib_error;
			*(err_dist_l1 + col) += distrib_error;
			*(err_dist_l2 + col) = distrib_error;
		}
		x_offset += update_region_stride;
	}

	flush_cache_all();
	outer_flush_range(update_region_phys_ptr, update_region_phys_ptr +
			update_region->height * update_region->width);
}

/*
 * Dithering algorithm implementation - Y8->Y4 version 1.0 for i.MX
 */

static void do_dithering_processing_Y4_v1_0(
		unsigned char *update_region_virt_ptr,
		dma_addr_t update_region_phys_ptr,
		struct mxcfb_rect *update_region,
		unsigned long update_region_stride,
		int *err_dist)
{

	/* create a temp error distribution array */
	int gcPix;
	int y;
	int col;
	int *err_dist_l0, *err_dist_l1, *err_dist_l2, distrib_error;
	int width_3 = update_region->width + 3;
	char *y8buf;
	int x_offset = 0;

	/* prime a few elements the error distribution array */
	for (y = 0; y < update_region->height; y++) {
		/* Dithering the Y8 in sbuf to Y4 */
		err_dist_l0 = err_dist + (width_3) * (y % 3);
		err_dist_l1 = err_dist + (width_3) * ((y + 1) % 3);
		err_dist_l2 = err_dist + (width_3) * ((y + 2) % 3);

		y8buf = update_region_virt_ptr + x_offset;

		/* scan the line and convert the Y8 to Y4 */
		for (col = 1; col <= update_region->width; col++) {
			gcPix = *(err_dist_l0 + col) + *y8buf;

			if (gcPix > 255)
				gcPix = 255;
			else if (gcPix < 0)
				gcPix = 0;

			distrib_error = (*y8buf - (gcPix & 0xf0)) >> 3;

			*y8buf++ = gcPix & 0xf0;

			/* modify the error distribution buffer */
			*(err_dist_l0 + col + 2) += distrib_error;
			*(err_dist_l1 + col + 1) += distrib_error;
			*(err_dist_l0 + col + 1) += distrib_error;
			*(err_dist_l1 + col - 1) += distrib_error;
			*(err_dist_l1 + col) += distrib_error;
			*(err_dist_l2 + col) = distrib_error;
		}
		x_offset += update_region_stride;
	}

	flush_cache_all();
	outer_flush_range(update_region_phys_ptr, update_region_phys_ptr +
			update_region->height * update_region->width);
}

static int __init mxc_epdc_fb_init(void)
{
	return platform_driver_register(&mxc_epdc_fb_driver);
}
late_initcall(mxc_epdc_fb_init);

static void __exit mxc_epdc_fb_exit(void)
{
	platform_driver_unregister(&mxc_epdc_fb_driver);
}
module_exit(mxc_epdc_fb_exit);


MODULE_AUTHOR("Freescale Semiconductor, Inc.");
MODULE_DESCRIPTION("MXC EPDC V2 framebuffer driver");
MODULE_LICENSE("GPL");
