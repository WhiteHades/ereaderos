/*
 * Copyright 2012-2014 Amazon Technologies, Inc. All Rights Reserved.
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

/* Lab126 functions for mxc_epdc
 */

#include <linux/spi/spi.h>
#include <linux/proc_fs.h>
#include <linux/zlib.h>
#include <linux/crc32.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>
#include <linux/einkwf.h>
#include <linux/fs.h>
//#include <mach/boardid.h>

static int override_panel_settings = 0;
bool wfm_using_builtin = true;
bool builtin_firmware = false; //whoever loading this module can use this param to load the default waveform

#define DISPLAY_UP_RIGHT   0

#ifdef DEVELOPMENT_MODE
/*
 * The override_panel_settings flag allows the user to ignore the eink panel
 * settings and instead use the ones defined in panel_get_default_info(). This
 * is needed to load the EPDC module when connected to a blank panel (though
 * it would also work with no panel at all). Make sure the default settings
 * are correct before enabling this flag or you will risk burning up the panel.
 */
module_param(override_panel_settings, int, 0);
MODULE_PARM_DESC(override_panel_settings, "Do not read settings from the panel.");
#endif // DEVELOPMENT_MODE

module_param(builtin_firmware, bool, 0);
MODULE_PARM_DESC(builtin_firmware, "request default waveform instead");

/************
 * Utility  *
 ************/

#define GUNZIP_HEAD_CRC       2
#define GUNZIP_EXTRA_FIELD    4
#define GUNZIP_ORIG_NAME      8
#define GUNZIP_COMMENT        0x10
#define GUNZIP_RESERVED       0xe0
#define GUNZIP_DEFLATED       8

#define WFM_DIR_FOUND_WRF     0
#define WFM_DIR_FOUND_GZ      1

unsigned char sum8(unsigned char *buf, int len);
unsigned sum32(unsigned char *buf, int len);
static int gunzip(unsigned char *dst, size_t dst_len, size_t *write_len, const unsigned char *src, size_t src_len);

extern int fp9929_get_temperature(int line);

/************
 *   eInk   *
 ************/

#define EINK_ADDR_CHECKSUM1         0x001F  // 1 byte  (checksum of bytes 0x00-0x1E)
#define EINK_ADDR_CHECKSUM2         0x002F  // 1 byte  (checksum of bytes 0x20-0x2E)
#define EINK_WAVEFORM_FILESIZE      262144  // 256K..
#define EINK_WAVEFORM_TYPE_WJ       0x15
#define EINK_WAVEFORM_TYPE_WR       0x2B
#define EINK_WAVEFORM_TYPE_AA       0x3C
#define EINK_WAVEFORM_TYPE_AC       0x4B
#define EINK_WAVEFORM_TYPE_BD       0x4C
#define EINK_WAVEFORM_TYPE_AE       0x50
#define EINK_CHECKSUM(c1, c2)       (((c2) << 16) | (c1))


/************
 * Waveform *
 ************/

#define WF_UPD_MODES_00             0       // Test waveform
#define WF_UPD_MODES_07             7       // V220 210 dpi85Hz modes
#define WF_UPD_MODES_18             18
#define WF_UPD_MODES_19             19
#define WF_UPD_MODES_24             24
#define WF_UPD_MODES_25             25

#define WF_PROC_PARENT              "eink"
#define WF_PROC_PANEL_PARENT        "eink/panel"
#define WF_PROC_PANEL_WFM_PARENT    "eink/panel/waveform"
#define WF_PROC_WFM_PARENT          "eink/waveform"

#define WAVEFORM_VERSION_STRING_MAX 64
#define CHECKSUM_STRING_MAX         64

#define WAVEFORM_AA_VCOM_SHIFT      250000

/* Steps for voltage control in uV */
#define EPDC_VC_VPOS_STEP 12500
#define EPDC_VC_VNEG_STEP -12500
#define EPDC_VC_VDDH_STEP 12500
#define EPDC_VC_VEE_STEP  -12500
#define EPDC_VC_MAX 0x7FFF

#define EPDC_VC_VCOM_OFFSET_POS_STEP 3125
#define EPDC_VC_VCOM_OFFSET_NEG_STEP -3125
#define EPDC_VC_VCOM_OFFSET_POS_MIN 0x0000
#define EPDC_VC_VCOM_OFFSET_POS_MAX 0x0FFF
#define EPDC_VC_VCOM_OFFSET_NEG_MIN 0x8000
#define EPDC_VC_VCOM_OFFSET_NEG_MAX 0x8FFF

struct update_mode {
	unsigned char mode;
	char *name;
};

struct update_modes {
	struct update_mode init;
	struct update_mode du;
	struct update_mode gc16;
	struct update_mode gcf;
	struct update_mode gl16;
	struct update_mode glf;
	struct update_mode a2;
	struct update_mode du4;
	struct update_mode gl4;
	struct update_mode glr;
	struct update_mode glrd;
	struct update_mode gldk;
	struct update_mode glr4;
};

struct panel_addrs {
	off_t cmd_sec_addr;
	off_t waveform_addr;
	off_t pnl_info_addr;
	off_t test_sec_addr;
	size_t cmd_sec_len;
	size_t waveform_len;
	size_t pnl_info_len;
	size_t test_sec_len;
	size_t flash_end;
};

/*
 * EPDC Voltage Control data handler
 */
struct epd_vc_data {
	unsigned version:16;
	unsigned vpos:16;
	unsigned vneg:16;
	unsigned vddh:16;
	unsigned vee:16;
	unsigned vcom_offset:16;
	unsigned unused_0:16;
	unsigned unused_1:8;
	u8  cs:8;
};

struct epd_vc_04_data {
	unsigned version:16;
	unsigned vddh_ext:8;
	unsigned vee_ext:8;
	unsigned xon_len:8;
	unsigned xon_delay:8;
	unsigned vddh:16;
	unsigned vee:16;
	unsigned vcom_offset:16;
	unsigned v_l:16;
	unsigned vpdd_len:8;
	u8  cs:8;
};

/*
 * Structure to hold Voltage control information in uV
 */
struct epd_vc_data_volts {
	int vpos_v;
	int vneg_v;
	int vddh_v;
	int vee_v ;
	int vcom_v;
};

extern struct mxc_epdc_fb_data *g_fb_data;

//char *wfm_name_for_mode(struct mxc_epdc_fb_data *fb_data, int mode);
char proc_msg_buf[512];

static ssize_t proc_wfm_data_read(struct file *file, char __user *buf,size_t count, loff_t *off);
static ssize_t proc_wfm_version_read(struct file *file, char __user *buf,size_t count, loff_t *off);
//static ssize_t proc_wfm_human_version_read(struct file *file, char __user *buf,size_t count, loff_t *off);
static ssize_t proc_wfm_embedded_checksum_read(struct file *file, char __user *buf,size_t count, loff_t *off);
static ssize_t proc_wfm_computed_checksum_read(struct file *file, char __user *buf,size_t count, loff_t *off);
static ssize_t proc_wfm_info_read(struct file *file, char __user *buf,size_t count, loff_t *off);
static int proc_wfm_source_read(struct seq_file *file, void *data);
char *eink_get_wfm_human_version(struct waveform_data_header *wv_header, u8 *wf_buffer, size_t wf_buffer_len, char *str, size_t str_len);


/***********
 *  Panel  *
 ***********/

/*
 * Panel flash
 */

/* All panels must locate the waveform at the default offset. Otherwise, we
 * have no way of knowing what kind of panel is attached. Additionally, all
 * panels must be greater than or equal in size to the default flash size.
 */
#define DEFAULT_WFM_ADDR      0x00886
#define DEFAULT_FLASH_SIZE    0x40000

#define WFM_HDR_SIZE          (0x30)

#define PNL_BASE_PART_NUMBER  0x00
#define PNL_SIZE_PART_NUMBER  16

#define PNL_BASE_VCOM         0x10
#define PNL_SIZE_VCOM         5
#define PNL_SIZE_VCOM_STR     (PNL_SIZE_VCOM + 1)

#define PNL_BASE_WAVEFORM     0x20
#define PNL_SIZE_WAVEFORM     23

#define PNL_BASE_FPL          0x40
#define PNL_SIZE_FPL          3

#define PNL_BASE_BCD          0x50
#define PNL_SIZE_BCD          33
#define PNL_SIZE_BCD_STR      (PNL_SIZE_BCD + 1)
#define PNL_BCD_PREFIX_LEN    3

#define PNL_BASE_RESOLUTION   0x80
#define PNL_SIZE_RESOLUTION   16
#define PNL_SIZE_RESOLUTION_STR (PNL_SIZE_RESOLUTION + 1)

#define PNL_BASE_DIMENSIONS   0x90
#define PNL_SIZE_DIMENSIONS   32
#define PNL_SIZE_DIMENSIONS_STR (PNL_SIZE_DIMENSIONS + 1)

#define PNL_BASE_VDD          0xB0
#define PNL_SIZE_VDD          16
#define PNL_SIZE_VDD_STR      (PNL_SIZE_VDD + 1)

#define PNL_BASE_VERSION      0x300
#define PNL_SIZE_VERSION      16
#define PNL_SIZE_VERSION_STR  (PNL_SIZE_VERSION + 1)

#define PNL_CHAR_UNKNOWN      '!'

/*
 * SPI Flash API
 */

#define SFM_WRSR              0x01
#define SFM_PP                0x02
#define SFM_READ              0x03
#define SFM_WRDI              0x04
#define SFM_RDSR              0x05
#define SFM_WREN              0x06
#define SFM_FAST_READ         0x0B
#define SFM_SE                0x20
#define SFM_BE                0xD8
#define SFM_RES               0xAB
#define SFM_ID                0x9F
#define SFM_WIP_MASK          BIT(0)
#define SFM_BP0_MASK          BIT(2)
#define SFM_BP1_MASK          BIT(3)

#define PNL_PAGE_SIZE         (256)
#define PNL_SECTOR_SIZE       (1024 * 4)
#define PNL_BLOCK_SIZE        (1024 * 64)
#define PNL_SIZE              (1024 * 128)

#define PANEL_ID_UNKNOWN      "????_???_??_???"
#define PNL_SIZE_ID_STR       32

#define MXC_SPI_MAX_CHARS     28
#define SFM_READ_CMD_LEN      4
#define SFM_WRITE_CMD_LEN     4

struct panel_info {
	struct panel_addrs *addrs;
	int  vcom_uV;
	long computed_checksum;
	long embedded_checksum;
	int  version_major;
	int  version_minor;
	struct eink_waveform_info_t *waveform_info;
	char human_version[WAVEFORM_VERSION_STRING_MAX];
	char version[WAVEFORM_VERSION_STRING_MAX];
	char bcd[PNL_SIZE_BCD_STR];
	char id[PNL_SIZE_ID_STR];
	char panel_info_version[PNL_SIZE_VERSION_STR];
	char resolution[PNL_SIZE_RESOLUTION_STR];
	char dimensions[PNL_SIZE_DIMENSIONS_STR];
	char vdd[PNL_SIZE_VDD_STR];
};

static struct panel_info *panel_info_cache = NULL;

static unsigned int seq_counter = 0;
//static unsigned int seq_counter_panel = 0;

static struct update_modes *panel_get_upd_modes(struct mxc_epdc_fb_data *fb_data);
static struct imx_epdc_fb_mode * panel_choose_fbmode(struct mxc_epdc_fb_data *fb_data);

extern void epdc_iomux_config_lve(void);

/***********
 *   MXC   *
 ***********/

#define mV_to_uV(mV)        ((mV) * 1000)
#define uV_to_mV(uV)        ((uV) / 1000)
#define V_to_uV(V)          (mV_to_uV((V) * 1000))
#define uV_to_V(uV)         (uV_to_mV(uV) / 1000)

/******************************************************************************
 ******************************************************************************
 **                                                                          **
 **                            Utility Functions                             **
 **                                                                          **
 ******************************************************************************
 ******************************************************************************/

/* Return the sum of the bytes buf[0..len-1]. */
unsigned sum32(unsigned char *buf, int len)
{
	unsigned c = 0;
	int n;

	for (n = 0; n < len; n++)
		c += buf[n];

	return c;
}

/* Return the sum of the bytes buf[0..len-1]. */
unsigned char sum8(unsigned char *buf, int len)
{
	unsigned char c = 0;
	int n;

	for (n = 0; n < len; n++)
		c += buf[n];

	return c;
}


/*
** This is a hack: because procfs doesn't support large write operations,
** this function gets called multiple times (in 4KB chunks). Each time a
** large write is requested, fcount is reset to some "random" value. By
** setting it to the MAGIC_TOKEN, we are able to figure out which
** invocations belong together and keep track of the offset.
*/

#define MAGIC_TOKEN 0x42975623

static int gunzip(unsigned char *dst, size_t dst_len, size_t *write_len,
                  const unsigned char *src, size_t src_len)
{
        z_stream stream = {};
        size_t i = 10, end, extra;
        unsigned int flags;
        int ret = -EINVAL;

        *write_len = 0;
        if (src_len < 18 || src[0] != 0x1f || src[1] != 0x8b ||
            src[2] != GUNZIP_DEFLATED || (src[3] & GUNZIP_RESERVED))
                return -EINVAL;
        flags = src[3];
        end = src_len - 8;
        if (flags & GUNZIP_EXTRA_FIELD) {
                if (end - i < 2)
                        return -EINVAL;
                extra = get_unaligned_le16(src + i);
                i += 2;
                if (extra > end - i)
                        return -EINVAL;
                i += extra;
        }
        if (flags & GUNZIP_ORIG_NAME) {
                while (i < end && src[i])
                        i++;
                if (i == end)
                        return -EINVAL;
                i++;
        }
        if (flags & GUNZIP_COMMENT) {
                while (i < end && src[i])
                        i++;
                if (i == end)
                        return -EINVAL;
                i++;
        }
        if (flags & GUNZIP_HEAD_CRC) {
                if (end - i < 2 ||
                    get_unaligned_le16(src + i) !=
                    ((crc32_le(~0U, src, i) ^ ~0U) & 0xffff))
                        return -EINVAL;
                i += 2;
        }
        if (i >= end)
                return -EINVAL;

        stream.workspace = kvzalloc(zlib_inflate_workspacesize(), GFP_KERNEL);
        if (!stream.workspace)
                return -ENOMEM;
        if (zlib_inflateInit2(&stream, -MAX_WBITS) != Z_OK)
                goto free_workspace;
        stream.next_in = src + i;
        stream.avail_in = end - i;
        stream.next_out = dst;
        stream.avail_out = dst_len;
        if (zlib_inflate(&stream, Z_FINISH) == Z_STREAM_END &&
            stream.avail_in == 0 && stream.total_out != 0 &&
            get_unaligned_le32(src + end) ==
            (crc32_le(~0U, dst, stream.total_out) ^ ~0U) &&
            get_unaligned_le32(src + end + 4) == stream.total_out) {
                *write_len = stream.total_out;
                ret = 0;
        }
        zlib_inflateEnd(&stream);
free_workspace:
        kvfree(stream.workspace);
        return ret;
}



/******************************************************************************
 ******************************************************************************
 **                                                                          **
 **                              eInk Functions                              **
 **                                                                          **
 ******************************************************************************
 ******************************************************************************/

unsigned long eink_get_computed_waveform_checksum(u8 *wf_buffer)
{
	unsigned long checksum = 0;

	if (wf_buffer) {
		struct waveform_data_header *header = (struct waveform_data_header *)wf_buffer;
		unsigned long filesize = header->file_length;

		if (filesize) {
			unsigned long saved_embedded_checksum;

			// Save the buffer's embedded checksum and then set it zero.
			//
			saved_embedded_checksum = header->checksum;
			header->checksum = 0;

			// Compute the checkum over the entire buffer, including
			// the zeroed-out embedded checksum area, and then restore
			// the embedded checksum.
			//
			checksum = crc32_le(~0U, wf_buffer, filesize) ^ ~0U;
			header->checksum = saved_embedded_checksum;
		} else {
			unsigned char checksum1, checksum2;
			int start, length;

			// Checksum bytes 0..(EINK_ADDR_CHECKSUM1 - 1).
			//
			start     = 0;
			length    = EINK_ADDR_CHECKSUM1;
			checksum1 = sum8((unsigned char *)wf_buffer + start, length);

			// Checksum bytes (EINK_ADDR_CHECKSUM1 + 1)..(EINK_ADDR_CHECKSUM2 - 1).
			//
			start     = EINK_ADDR_CHECKSUM1 + 1;
			length    = EINK_ADDR_CHECKSUM2 - start;
			checksum2 = sum8((unsigned char *)wf_buffer + start, length);

			checksum  = EINK_CHECKSUM(checksum1, checksum2);
		}
	}

	return checksum;
}

void eink_get_waveform_info(u8 *wf_buffer, struct eink_waveform_info_t *info)
{
	struct waveform_data_header *header = (struct waveform_data_header *)wf_buffer;

	if (info) {
		info->waveform.version         = header->wf_version;
		info->waveform.subversion      = header->wf_subversion;
		info->waveform.type            = header->wf_type;
		info->waveform.run_type        = header->run_type;
		info->fpl.platform             = header->fpl_platform;
		info->fpl.size                 = header->panel_size;
		info->fpl.adhesive_run_number  = header->fpl_lot;
		info->waveform.mode_version    = header->mode_version;
		info->waveform.mfg_code        = header->amepd_part_number;
		info->waveform.bit_depth       = ((header->luts & 0xC) == 0x4) ? 5 : 4;
		info->waveform.vcom_shift      = header->vcom_shifted;

		if (info->waveform.type == EINK_WAVEFORM_TYPE_WJ) {
			info->waveform.tuning_bias = header->wf_revision;
		} else if (info->waveform.type == EINK_WAVEFORM_TYPE_WR) {
			info->waveform.revision    = header->wf_revision;
		} else {
			info->waveform.revision    = header->wf_revision;
			info->waveform.awv         = header->advanced_wfm_flags;
		}

		info->waveform.fpl_rate        = header->frame_rate;

		info->fpl.lot                  = header->fpl_lot;

		info->checksum                 = header->checksum;
		info->filesize                 = header->file_length;
		info->waveform.serial_number   = header->serial_number;

		/* XWIA is only 3 bytes */
		info->waveform.xwia            = header->xwia;

		if (0 == info->filesize) {
			info->checksum = EINK_CHECKSUM(header->cs1, header->cs2);
			info->waveform.parse_wf_hex  = false;
		} else {
			info->waveform.parse_wf_hex  = false;
		}

		pr_debug(   "\n"
		            " Waveform version:  0x%02X\n"
		            "       subversion:  0x%02X\n"
		            "             type:  0x%02X (v%02d)\n"
		            "         run type:  0x%02X\n"
		            "     mode version:  0x%02X\n"
		            "      tuning bias:  0x%02X\n"
		            "       frame rate:  0x%02X\n"
		            "       vcom shift:  0x%02X\n"
		            "        bit depth:  0x%02X\n"
		            "\n"
		            "     FPL platform:  0x%02X\n"
		            "              lot:  0x%04X\n"
		            "             size:  0x%02X\n"
		            " adhesive run no.:  0x%02X\n"
		            "\n"
		            "        File size:  0x%08lX\n"
		            "         Mfg code:  0x%02X\n"
		            "       Serial no.:  0x%08lX\n"
		            "         Checksum:  0x%08lX\n",

		            info->waveform.version,
		            info->waveform.subversion,
		            info->waveform.type,
		            info->waveform.revision,
		            info->waveform.run_type,
		            info->waveform.mode_version,
		            info->waveform.tuning_bias,
		            info->waveform.fpl_rate,
		            info->waveform.vcom_shift,
		            info->waveform.bit_depth,

		            info->fpl.platform,
		            info->fpl.lot,
		            info->fpl.size,
		            info->fpl.adhesive_run_number,

		            info->filesize,
		            info->waveform.mfg_code,
		            info->waveform.serial_number,
		            info->checksum);
    }
}

/* function for copying the voltage control data to the allocated buffer */
int mxc_epdc_fb_fetch_vc_data( unsigned char *waveform_vcd_buffer,
		unsigned w_mode,
		unsigned w_temp_range,
		unsigned waveform_mc,
		unsigned waveform_trc,
		unsigned char **voltage_ctrl_data)
{
	if ((w_mode >= waveform_mc) || (w_temp_range >= waveform_trc))
		return -1;

	*voltage_ctrl_data = waveform_vcd_buffer + sizeof(struct epd_vc_data) * (w_mode * waveform_trc + w_temp_range);
	{
		unsigned char *temp = *voltage_ctrl_data;
		/* Verify checksum */
		unsigned i;
		u8 cs = 0;
		for (i=0; i< (sizeof(struct epd_vc_data) - 1); i++)
			cs += temp[i];
		if (cs != temp[sizeof(struct epd_vc_data) - 1])  return -1;
	}
	return 0;
}

int fetch_epdc_vdc_04_data(struct mxc_epdc_fb_data *fb_data, u32 w_mode, u32 w_temp_range)
{
	struct epd_vc_04_data *vcd=0;

	/* fetch and display the voltage control data  */
	if (!fb_data->waveform_vcd_buffer) {
		dev_info(fb_data->dev,"fb_data->waveform_vcd_buffer is NULL\n");
		return -1;
	}

	dev_info(fb_data->dev,"epd_vc_data mode=%d temp=%d size = %d waveform_mc=%d waveform_trc=%d\n",
		w_mode, w_temp_range, sizeof(*vcd), fb_data->waveform_mc, fb_data->waveform_trc);
	/* fetch the voltage control data */
	if (mxc_epdc_fb_fetch_vc_data(fb_data->waveform_vcd_buffer, w_mode, w_temp_range, fb_data->waveform_mc, fb_data->waveform_trc, (unsigned char **)&vcd) < 0)
		return -EINVAL;

	if (vcd == NULL)
		return -1;

	if (vcd->version == 4) {
		dev_info(fb_data->dev, " -- VC Data version 0x%04x : vddh_ext = 0x%04x, vee_ext = 0x%04x, xon_len = 0x%04x, xon_delay = 0x%04x, \n",
			vcd->version, vcd->vddh_ext, vcd->vee_ext,vcd->xon_len, vcd->xon_delay);
		dev_info(fb_data->dev, "vddh = 0x%04x, vee = 0x%04x, vcom_offset = 0x%04x, v_l = 0x%04x, vpdd_len = 0x%04x  cs = 0x%04x--\n",
				vcd->vddh, vcd->vee, vcd->vcom_offset, vcd->v_l, vcd->vpdd_len,vcd->cs);

		if (vcd->xon_delay != 0 && vcd->xon_len != 0xFB)
			dev_info(fb_data->dev, "!!!xon_delay = %d, xon_len=0x%x please check!!!\n",vcd->xon_delay, vcd->xon_len);

		fb_data->xon_delay= vcd->xon_delay;
		fb_data->vpdd_len = vcd->vpdd_len;
		fb_data->vee_ext = vcd->vee_ext;
		fb_data->vddh_ext = vcd->vddh_ext;
		if (vcd->xon_len == 0xfb)
			fb_data->xon_len = 0;
		else if (vcd->xon_len < 0xfb)
			fb_data->xon_len *= 10;
	}
	else {
		struct epd_vc_data *vcd_01 = (struct epd_vc_data *) vcd;

		dev_info(fb_data->dev, " -- VC Data version 0x%04x : vpos = 0x%04x, vneg = 0x%04x, vddh = 0x%04x, vee = 0x%04x, vcom_offset = 0x%04x, unused_0 = 0x%04x, unused_1 = 0x%02x --\n",
				vcd_01->version, vcd_01->vpos, vcd_01->vneg, vcd_01->vddh, vcd_01->vee, vcd_01->vcom_offset,
				vcd_01->unused_0, vcd_01->unused_1 );
	}

	return 0;

}

char *eink_get_wfm_version(u8 *wf_buffer, char *version_string, size_t version_string_len)
{
	struct eink_waveform_info_t info;

	eink_get_waveform_info(wf_buffer, &info);

	// Build up a waveform version string in the following way:
	//
	//      <FPL PLATFORM>_<RUN TYPE>_<FPL LOT NUMBER>_<FPL SIZE>_
	//      <WF TYPE><WF VERSION><WF SUBVERSION>_
	//      (<WAVEFORM REV>|<TUNING BIAS>)_<MFG CODE>_<S/N>_<FRAME RATE>_MODEVERSION
	snprintf(version_string,
	        version_string_len,
	        "%02x_%02x_%04x_%02x_%02x%02x%02x_%02x_%02x_%08x_%02x_%02x",
	        info.fpl.platform,
	        info.waveform.run_type,
	        info.fpl.lot,
	        info.fpl.size,
	        info.waveform.type,
	        info.waveform.version,
	        info.waveform.subversion,
	        (info.waveform.type == EINK_WAVEFORM_TYPE_WR) ? info.waveform.revision : info.waveform.tuning_bias,
	        info.waveform.mfg_code,
	        (unsigned int) info.waveform.serial_number,
	        info.waveform.fpl_rate,
	        info.waveform.mode_version);

	return version_string;
}




/******************************************************************************
 ******************************************************************************
 **                                                                          **
 **                            Waveform Functions                            **
 **                                                                          **
 ******************************************************************************
 ******************************************************************************/

// Test waveform only
struct update_modes panel_mode_00 = {
		.init = { .mode = 0, .name = "init" },
		.du   = { .mode = 1, .name = "du" },
		.gc16 = { .mode = 2, .name = "gc16_fast" },
		.gcf  = { .mode = 2, .name = "gc16_fast" },
		.gl16 = { .mode = 3, .name = "gl16_fast" },
		.glf  = { .mode = 3, .name = "gl16_fast" },
		.a2   = { .mode = 6, .name = "a2" },
		.du4  = { .mode = 7, .name = "gl4" },
		.gl4  = { .mode = 7, .name = "gl4" },
		.glr  = { .mode = 4, .name = "reagl" },
		.glrd = { .mode = 5, .name = "reagld" },
		.gldk = { .mode = 3, .name = "gldk" },
		.glr4 = { .mode = 8, .name = "reagl4" },

};

struct update_modes panel_mode_07 = {
		.init = { .mode = 0, .name = "init" },
		.du   = { .mode = 1, .name = "du" },
		.gc16 = { .mode = 2, .name = "gc16" },
		.gcf  = { .mode = 3, .name = "gc16_fast" },
		.gl16 = { .mode = 5, .name = "gl16" },
		.glf  = { .mode = 6, .name = "gl16_fast" },
		.a2   = { .mode = 4, .name = "a2" },
		.du4  = { .mode = 2, .name = "gc16" },
		.gl4  = { .mode = 6, .name = "gl16_fast" },
		.glr  = { .mode = 6, .name = "gl16_fast" },
		.glrd = { .mode = 3, .name = "gc16_fast" },
		.gldk = { .mode = 3, .name = "gc16_fast" },
		.glr4 = { .mode = 6, .name = "gl16_fast" },
};

struct update_modes panel_mode_18 = {
		.init = { .mode = 0, .name = "init" },
		.du   = { .mode = 1, .name = "du" },
		.gc16 = { .mode = 2, .name = "gc16" },
		.gcf  = { .mode = 3, .name = "gc16_fast" },
		.gl16 = { .mode = 5, .name = "gl16" },
		.glf  = { .mode = 6, .name = "gl16_fast" },
		.a2   = { .mode = 4, .name = "a2" },
		.du4  = { .mode = 7, .name = "du4" },
		.gl4  = { .mode = 7, .name = "du4" },
		.glr  = { .mode = 6, .name = "gl16_fast" },
		.glrd = { .mode = 3, .name = "gc16_fast" },
		.gldk = { .mode = 3, .name = "gc16_fast" },
		.glr4 = { .mode = 6, .name = "gl16_fast" },
};

struct update_modes panel_mode_19 = {
		.init = { .mode = 0, .name = "init" },
		.du   = { .mode = 1, .name = "du" },
		.gc16 = { .mode = 2, .name = "gc16_fast" },
		.gcf  = { .mode = 2, .name = "gc16_fast" },
		.gl16 = { .mode = 3, .name = "gl16_fast" },
		.glf  = { .mode = 3, .name = "gl16_fast" },
		.a2   = { .mode = 4, .name = "a2" },
		.du4  = { .mode = 2, .name = "gc16_fast" },
		.gl4  = { .mode = 3, .name = "gl16_fast" },
		.glr  = { .mode = 3, .name = "gl16_fast" },
		.glrd = { .mode = 2, .name = "gc16_fast" },
		.gldk = { .mode = 2, .name = "gc16_fast" },
		.glr4 = { .mode = 3, .name = "gl16_fast" },
};

struct update_modes panel_mode_24 = {
		.init = { .mode = 0, .name = "init" },
		.du   = { .mode = 1, .name = "du" },
		.gc16 = { .mode = 2, .name = "gc16_fast" },
		.gcf  = { .mode = 2, .name = "gc16_fast" },
		.gl16 = { .mode = 3, .name = "gl16_fast" },
		.glf  = { .mode = 3, .name = "gl16_fast" },
		.a2   = { .mode = 6, .name = "a2" },
		.du4  = { .mode = 2, .name = "gc16_fast" },
		.gl4  = { .mode = 3, .name = "gl16_fast" },
		.glr  = { .mode = 4, .name = "reagl" },
		.glrd = { .mode = 5, .name = "reagld" },
		.gldk = { .mode = 2, .name = "gc16_fast" },
		.glr4 = { .mode = 4, .name = "reagl" },
};

struct update_modes panel_mode_25 = {
		.init = { .mode = 0, .name = "init" },
		.du   = { .mode = 1, .name = "du" },
		.gc16 = { .mode = 2, .name = "gc16_fast" },
		.gcf  = { .mode = 2, .name = "gc16_fast" },
		.gl16 = { .mode = 3, .name = "gl16_fast" },
		.glf  = { .mode = 3, .name = "gl16_fast" },
		.a2   = { .mode = 6, .name = "a2" },
		.du4  = { .mode = 7, .name = "du4" },
		.gl4  = { .mode = 7, .name = "du4" },
		.glr  = { .mode = 4, .name = "reagl" },
		.glrd = { .mode = 5, .name = "reagld" },
		.gldk = { .mode = 2, .name = "gc16_fast" },
		.glr4 = { .mode = 4, .name = "reagl" },
};

struct panel_addrs waveform_addrs_WJ = {
	.cmd_sec_addr  = 0x00000,
	.waveform_addr = 0x00886,
	.pnl_info_addr = 0x30000,
	.test_sec_addr = 0x3E000,
	.cmd_sec_len   = 0x00886 - 0x00000,
	.waveform_len  = 0x30000 - 0x00886,
	.pnl_info_len  = 0x3E000 - 0x30000,
	.test_sec_len  = 0x40000 - 0x3E000,
	.flash_end     = 0x40000,
};


struct panel_addrs waveform_addrs_WR = {
	.cmd_sec_addr  = 0x00000,
	.waveform_addr = 0x00886,
	.pnl_info_addr = 0x30000,
	.test_sec_addr = 0x3E000,
	.cmd_sec_len   = 0x00886 - 0x00000,
	.waveform_len  = 0x30000 - 0x00886,
	.pnl_info_len  = 0x3E000 - 0x30000,
	.test_sec_len  = 0x40000 - 0x3E000,
	.flash_end     = 0x40000,
};

struct panel_addrs waveform_addrs_AA_AC_AE_BD = {
	.cmd_sec_addr  = 0x00000,
	.waveform_addr = 0x00886,
	.pnl_info_addr = 0x70000,
	.test_sec_addr = 0x7E000,
	.cmd_sec_len   = 0x00886 - 0x00000,
	.waveform_len  = 0x70000 - 0x00886,
	.pnl_info_len  = 0x7E000 - 0x70000,
	.test_sec_len  = 0x80000 - 0x7E000,
	.flash_end     = 0x80000,
};

static const struct proc_ops proc_wfm_data_fops = {
 .proc_read  = proc_wfm_data_read,
 .proc_write = NULL,
};



static const struct proc_ops proc_wfm_version_fops = {
 .proc_read  = proc_wfm_version_read,
 .proc_write = NULL,
};

static const struct proc_ops proc_wfm_embedded_checksum_fops = {
 .proc_read  = proc_wfm_embedded_checksum_read,
 .proc_write = NULL,
};

static const struct proc_ops proc_wfm_computed_checksum_fops = {
 .proc_read  = proc_wfm_computed_checksum_read,
 .proc_write = NULL,
};

static const struct proc_ops proc_wfm_info_fops = {
 .proc_read  = proc_wfm_info_read,
 .proc_write = NULL,
};

struct wf_proc_dir_entry {
	const char *name;
	mode_t mode;
//	read_proc_t *read_proc;
//	write_proc_t *write_proc;
	const struct proc_ops *fops;
	struct proc_dir_entry *proc_entry;
};

static struct proc_dir_entry *proc_wf_parent            = NULL;


static struct proc_dir_entry *proc_wf_waveform_parent   = NULL;

static struct proc_dir_entry *create_wf_proc_entry(const char *name,
                                                   mode_t mode,
                                                   struct proc_dir_entry *parent,
						const struct proc_ops* fops)
{
	struct proc_dir_entry *wf_proc_entry = proc_create(name, mode, parent,fops);
	return wf_proc_entry;
}

// XW: night mode bring up
static void *proc_wfm_data_seq_start(struct seq_file *file, loff_t *pos)
{
	/* beginning a new sequence ? */
	if (seq_counter == 0) {
		loff_t *data = kzalloc(sizeof(char) * ((1 << (PAGE_SHIFT-1)) + sizeof(int)), GFP_KERNEL);
		if (!data) {
			printk(KERN_ERR "%s: Could not allocate memory to read data\n", __func__);
			return NULL;
		}
		*pos = 0;
		return data;
	} else if (seq_counter < g_fb_data->working_buffer_size) {
		/* Still reading the data... */
		loff_t *data = kzalloc(sizeof(char) * ((1 << (PAGE_SHIFT-1)) + sizeof(int)), GFP_KERNEL);
		if (!data) {
			printk(KERN_ERR "%s: Could not allocate memory to read data\n", __func__);
			return NULL;
		}
		return data;
	} else if (seq_counter ==  g_fb_data->working_buffer_size) {
		/* no => it's the end of the sequence, return end to stop reading*/
		dev_info(g_fb_data->dev, "%s2: seq=%d pos=%d\n",__func__,seq_counter, (int)*pos);
		*pos = 0;
		seq_counter = 0;
		return NULL;
	} else { /* TODO: why I have to do this */
		dev_info(g_fb_data->dev,"%s3: seq=%d pos=%d\n",__func__,seq_counter, (int)*pos);
		*pos = 0;
		seq_counter = 0;
		return NULL;
	}
}

/* This function is called untill the return is NULL (which ends the sequence).
 */
static void *proc_wfm_data_seq_next(struct seq_file *file, void *data, loff_t *pos) {
	unsigned int length = 1 << (PAGE_SHIFT-1);
	unsigned int wfm_len = g_fb_data->working_buffer_size;
	char *pChar = (char *)data + sizeof(int);

	if ((seq_counter >= wfm_len) || (*(int *)data != 0)) {
		dev_dbg(g_fb_data->dev, "%s1: seq=%d pos=%d data %d\n",__func__,seq_counter, (int)*pos, (*(int*)data));
		kfree(data);
		return NULL;
	} else if (length > wfm_len - seq_counter) {
		length = wfm_len - seq_counter;
	}

	memcpy(pChar, (char *)g_fb_data->working_buffer_virt + seq_counter, length);
	seq_counter += length;
	*pos += length;
	*(int *)data = length;
	return data;
}

static void proc_wfm_data_seq_stop(struct seq_file *file, void *data) {
	if (data) {
		kfree(data);
	}
	return;
}

static int proc_wfm_data_seq_show(struct seq_file *file, void *data) {
	if (data) {
		int length = *(int *)data;
		if (length > 0) {
			memcpy(file->buf + file->count, (char *)data + sizeof(int), length);
			file->count += length;
		}
	}
	return 0;
}

static struct seq_operations proc_wfm_data_seq_ops = {
	.start = proc_wfm_data_seq_start,
	.next  = proc_wfm_data_seq_next,
	.stop  = proc_wfm_data_seq_stop,
	.show  = proc_wfm_data_seq_show,
};
static int proc_wfm_data_open(struct inode *inode, struct file *file) {
	return seq_open(file, &proc_wfm_data_seq_ops);
}

static /*const*/ struct proc_ops proc_wfm_data_ops = {
     .proc_open    = proc_wfm_data_open,
     .proc_read    = seq_read,
     .proc_lseek  = seq_lseek,
     .proc_release = seq_release,
};

static int proc_working_buffer_addr_read(struct seq_file *file, void *data)
{
	seq_printf(file, "%u\n", g_fb_data->working_buffer_phys);
	return 0;
}

static int proc_working_buffer_addr_open(struct inode *inode, struct file *file) {
	return single_open(file, &proc_working_buffer_addr_read, NULL);
}

static /*const*/ struct proc_ops proc_working_buffer_addr_ops = {
	.proc_open    = proc_working_buffer_addr_open,
	.proc_read    = seq_read,
	.proc_release = single_release,
};

/*
char * wfm_name_for_mode(struct mxc_epdc_fb_data *fb_data, int mode)
{
	struct update_modes *wf_upd_modes = panel_get_upd_modes(fb_data);
	if (mode == wf_upd_modes->init.mode) return wf_upd_modes->init.name;
	if (mode == wf_upd_modes->du.mode)   return wf_upd_modes->du.name;
	if (mode == wf_upd_modes->gc16.mode) return wf_upd_modes->gc16.name;
	if (mode == wf_upd_modes->gcf.mode)  return wf_upd_modes->gcf.name;
	if (mode == wf_upd_modes->gl16.mode) return wf_upd_modes->gl16.name;
	if (mode == wf_upd_modes->glf.mode)  return wf_upd_modes->glf.name;
	if (mode == wf_upd_modes->a2.mode)   return wf_upd_modes->a2.name;
	if (mode == wf_upd_modes->du4.mode)  return wf_upd_modes->du4.name;
	if (mode == wf_upd_modes->glr.mode)  return wf_upd_modes->glr.name;
	if (mode == wf_upd_modes->glrd.mode) return wf_upd_modes->glrd.name;
	if (mode == wf_upd_modes->gldk.mode) return wf_upd_modes->gldk.name;
	if (mode == wf_upd_modes->gl4.mode)  return wf_upd_modes->gl4.name;
	if (mode == wf_upd_modes->glr4.mode) return wf_upd_modes->glr4.name;
	if (mode == WAVEFORM_MODE_AUTO)      return "auto";
	return NULL;
}
*/

static ssize_t proc_wfm_data_read(struct file *file, char __user *buf,size_t count, loff_t *off)
{
	ssize_t length = 0;
	size_t waveform_size = g_fb_data->waveform_buffer_size + g_fb_data->wv_header_size;


	if ((*off < waveform_size) && count) {
		if (*off < g_fb_data->wv_header_size) {
			length = min((ssize_t)(g_fb_data->wv_header_size - *off), (ssize_t)count);
			length=(copy_to_user(buf, (u8 *)g_fb_data->wv_header + *off, length))?-EFAULT:length;
		} else {
			length = min((ssize_t)(waveform_size - *off), (ssize_t)count);
			length= (copy_to_user(buf, (u8 *)g_fb_data->waveform_buffer_virt + (*off - g_fb_data->wv_header_size), length))?-EFAULT:length;
		}
		*off+=length;
	} else {
		*off=0;
	}

	pr_debug("%s: off=%ld flsz=%ld count=%d \n", __func__, (long int)*off, (long int)length, (int)count);
	return length;
}

static ssize_t proc_wfm_version_read(struct file *file, char __user *buf,size_t count, loff_t *off)
//static int proc_wfm_version_read(char *page, char **start, off_t off, int count, int *eof, void *data)
{
	int result = 0;

	// We're done after one shot.
	if (0 == *off) {
		char version_str[WAVEFORM_VERSION_STRING_MAX] = "";
		result = snprintf(proc_msg_buf, count, "%s\n",
			eink_get_wfm_version((u8 *)g_fb_data->wv_header,
				version_str, WAVEFORM_VERSION_STRING_MAX));
		result=copy_to_user(buf,proc_msg_buf,count)?-EFAULT:count;
	}
	*off=0;
	return result;
}


static int proc_wfm_human_version_read(struct seq_file *file, void *data)
{
	char version_str[WAVEFORM_VERSION_STRING_MAX] = "";
	seq_printf(file, "%s\n",
		eink_get_wfm_human_version(g_fb_data->wv_header, (u8 *)g_fb_data->waveform_buffer_virt, g_fb_data->waveform_buffer_size,
			version_str, WAVEFORM_VERSION_STRING_MAX));
	return 0;
}

static int proc_wfm_human_version_open(struct inode *inode, struct file *file) {
        return single_open(file, &proc_wfm_human_version_read, NULL);
}

static const struct proc_ops proc_wfm_human_version_fops = {
// .owner = THIS_MODULE,
// .read  = proc_wfm_human_version_read,
// .write = NULL,
     .proc_open    = proc_wfm_human_version_open,
     .proc_read    = seq_read,
     .proc_release  = single_release,

};

static int proc_wfm_source_read(struct seq_file *file, void *data)
{
	seq_printf(file, "%s\n", (wfm_using_builtin ? "built-in" : "reloaded"));
	return 0;
}



static int proc_wfm_source_open(struct inode *inode, struct file *file) {
        return single_open(file, &proc_wfm_source_read, NULL);
}

#define STR_MAX (32*2)
static /*const*/ struct proc_ops proc_wfm_source_ops = {
     .proc_open    = proc_wfm_source_open,
     .proc_read    = seq_read,
     .proc_release = single_release,
};

static int proc_wfm_temp_read(struct seq_file *file, void *data)
{
	char temp_str[STR_MAX];
	int temp = 0;

	temp = fp9929_get_temperature(__LINE__);
	snprintf(temp_str, STR_MAX, "EPD(%d C)", temp);
	seq_printf(file, "temp_index=%d override=(%d C) %s\n",
		g_fb_data->temp_index,  g_fb_data->temp_override, temp_str);
	return 0;
}

static ssize_t proc_wfm_temp_write(struct file *file, const char __user *buffer, size_t count, loff_t *ppos)
{
	int temp,rc;

	rc = kstrtoint_from_user(buffer, count, 10, &temp);
	if (rc) {
		printk(KERN_ERR "Error reading temperature (err=%d)\n", rc);
		return rc;
	}

	dev_dbg(g_fb_data->dev,"%s: temperature=%d\n",__func__,temp);
	g_fb_data->temp_override = temp;
	if (temp!=TEMP_USE_AMBIENT)
		mxc_epdc_fb_set_temperature(temp,(struct fb_info*) g_fb_data);
	return count;
}

static int proc_wfm_temp_open(struct inode *inode, struct file *file) {
	return single_open(file, &proc_wfm_temp_read, NULL);
}

static int proc_wfm_algo_read(struct seq_file *file, void *data)
{
	char night_str[STR_MAX*2]="";

	snprintf(night_str, STR_MAX, "scan=%d count=%d thres=%d stren=%d scale=%d width=%d height=%d",
		g_fb_data->sw_algo.scan_lines,
		g_fb_data->sw_algo.count_thres,
		g_fb_data->sw_algo.pixel_thres,
		g_fb_data->sw_algo.str_thres,
		g_fb_data->sw_algo.scaled_factor,
		g_fb_data->sw_algo.scaled_width,
		g_fb_data->sw_algo.scaled_height);
	seq_printf(file, "sw migitation: %s\n", night_str);
	return 0;
}
static int proc_wfm_algo_open(struct inode *inode, struct file *file) {
	return single_open(file, &proc_wfm_algo_read, NULL);
}

static ssize_t proc_wfm_algo_write(struct file *file, const char __user *buffer, size_t count, loff_t *ppos)
{
	char src_str[STR_MAX + 1];
	int rc;
	size_t len;
	__u32 scan_lines, count_thres,pixel_thres, stren_thres, scale_f,scaled_w, scaled_h;

	len = min_t(size_t, count, STR_MAX);
	if (copy_from_user(src_str, buffer, len))
		return -EFAULT;
	src_str[len] = '\0';

	rc = sscanf(src_str,"scan=%d count=%d thres=%d stren=%d scale=%d width=%d height=%d\n",
		&scan_lines,&count_thres,&pixel_thres, &stren_thres,&scale_f,&scaled_w,&scaled_h);
	if (rc!=7)
		return -EINVAL;

	if (scan_lines > 32)
		scan_lines= 32;
	if (count_thres > scan_lines)
		count_thres = scan_lines;
	if (pixel_thres>50)
		pixel_thres = 50;
	printk("INPUT: scan=%d count=%d thres=%d stren=%d scale=%d width=%d height=%d\n",
		scan_lines,count_thres,pixel_thres,stren_thres,scale_f,scaled_w,scaled_h);
	g_fb_data->sw_algo.scan_lines = scan_lines;
	g_fb_data->sw_algo.count_thres = count_thres;
	g_fb_data->sw_algo.str_thres = stren_thres;
	g_fb_data->sw_algo.pixel_thres = pixel_thres;
	g_fb_data->sw_algo.scaled_factor = scale_f;
	g_fb_data->sw_algo.scaled_width = scaled_w;
	g_fb_data->sw_algo.scaled_height = scaled_h;

	return count;
}
static /*const*/ struct proc_ops proc_wfm_temp_ops = {
	.proc_open    = proc_wfm_temp_open,
	.proc_read    = seq_read,
	.proc_write   = proc_wfm_temp_write,
	.proc_release = single_release,
};

static /*const*/ struct proc_ops proc_wfm_algo_ops = {
	 .proc_open	  = proc_wfm_algo_open,
	 .proc_read	  = seq_read,
	 .proc_write = proc_wfm_algo_write,
	 .proc_release = single_release,
};
static struct wf_proc_dir_entry wfm_proc_entries[] = {
	// TODO ALEX Write
	{ "working_buffer", S_IRUGO, &proc_wfm_data_ops, NULL },
	{ "working_buffer_addr", S_IRUGO, &proc_working_buffer_addr_ops, NULL },
	{ "data", S_IRUGO, &proc_wfm_data_fops,  NULL },
	{ "version", S_IRUGO, &proc_wfm_version_fops,  NULL },
	{ "human_version", S_IRUGO, &proc_wfm_human_version_fops,  NULL },
	{ "embedded_checksum", S_IRUGO, &proc_wfm_embedded_checksum_fops,  NULL },
	// TODO ALEX computed checksum is not correct
	{ "computed_checksum", S_IRUGO, &proc_wfm_computed_checksum_fops,  NULL },
	{ "info", S_IRUGO, &proc_wfm_info_fops,  NULL },
	{ "source", S_IRUGO, &proc_wfm_source_ops,  NULL },
	{ "temperature", S_IRUGO, &proc_wfm_temp_ops, NULL },
	{ "algo", S_IRUGO, &proc_wfm_algo_ops, NULL },
};

static ssize_t proc_wfm_embedded_checksum_read(struct file *file, char __user *buf,size_t count, loff_t *off)
{
	int result = 0;

	// We're done after one shot.
	if (0 == *off) {
//		char checksum_str[CHECKSUM_STRING_MAX] = "";
//		result = snprintf(proc_msg_buf, count, "%s\n",
//		                  wfm_get_embedded_checksum((u8 *)g_fb_data->wv_header,
//		                             checksum_str, CHECKSUM_STRING_MAX));
//		result=copy_to_user(buf,proc_msg_buf,count)?-EFAULT:count;
	}
	*off=0;

	return result;
}

static ssize_t proc_wfm_computed_checksum_read(struct file *file, char __user *buf,size_t count, loff_t *off)
{
	int result = 0;

	// TODO ALEX
//	printk(KERN_ALERT "Note: The computed checksum is not accurate (Todo for Alex)\n");

	// We're done after one shot.
	//
	if (0 == *off) {
//		char checksum_str[CHECKSUM_STRING_MAX] = "";
//		result = snprintf(proc_msg_buf, count, "%s\n",
//		                  wfm_get_computed_checksum((u8 *)g_fb_data->waveform_buffer_virt,
//		                  checksum_str, CHECKSUM_STRING_MAX));
//		result=copy_to_user(buf,proc_msg_buf,count)?-EFAULT:count;
	}
	*off=0;

	return result;
}

static ssize_t proc_wfm_info_read(struct file *file, char __user *buf,size_t count, loff_t *off)
{
	int result = 0;
	struct eink_waveform_info_t info;
	eink_get_waveform_info((u8 *)g_fb_data->wv_header, &info);

	if (0 == *off) {
		result = sprintf(proc_msg_buf,
		                 " Waveform version:  0x%02X\n"
		                 "       subversion:  0x%02X\n"
		                 "             type:  0x%02X (v%02d)\n"
		                 "         run type:  0x%02X\n"
		                 "     mode version:  0x%02X\n"
		                 "      tuning bias:  0x%02X\n"
		                 "       frame rate:  0x%02X\n"
		                 "       vcom shift:  0x%02X\n"
		                 "        bit depth:  0x%02X\n"
		                 "\n"
		                 "     FPL platform:  0x%02X\n"
		                 "              lot:  0x%04X\n"
		                 "             size:  0x%02X\n"
		                 " adhesive run no.:  0x%02X\n"
		                 "\n"
		                 "        File size:  0x%08lX\n"
		                 "         Mfg code:  0x%02X\n"
		                 "       Serial no.:  0x%08lX\n"
		                 "         Checksum:  0x%08lX\n",

		                 info.waveform.version,
		                 info.waveform.subversion,
		                 info.waveform.type,
		                 info.waveform.revision,
		                 info.waveform.run_type,
		                 info.waveform.mode_version,
		                 info.waveform.tuning_bias,
		                 info.waveform.fpl_rate,
		                 info.waveform.vcom_shift,
		                 info.waveform.bit_depth,

		                 info.fpl.platform,
		                 info.fpl.lot,
		                 info.fpl.size,
		                 info.fpl.adhesive_run_number,

		                 info.filesize,
		                 info.waveform.mfg_code,
		                 info.waveform.serial_number,
		                 info.checksum);
		result=copy_to_user(buf,proc_msg_buf,count)?-EFAULT:count;
	}
	*off=0;

	return result;
}



/*
 * Decode panel data
 */



struct fbmode_override {
	char *barcode_prefix;
	int vmode_index;
	int vddh;
	int lve;
};

static struct update_modes *panel_get_upd_modes(struct mxc_epdc_fb_data *fb_data)
{
	unsigned char wf_upd_mode_version;
	struct update_modes *wf_upd_modes;

	struct eink_waveform_info_t info;
	eink_get_waveform_info((u8 *)fb_data->wv_header, &info);

	switch (info.waveform.mode_version) {
	case WF_UPD_MODES_00:
		wf_upd_mode_version = WF_UPD_MODES_00;
		wf_upd_modes = &panel_mode_00;
		break;
	case WF_UPD_MODES_07:
		wf_upd_mode_version = WF_UPD_MODES_07;
		wf_upd_modes = &panel_mode_07;
		break;
	case WF_UPD_MODES_18:
		wf_upd_mode_version = WF_UPD_MODES_18;
		wf_upd_modes = &panel_mode_18;
		break;
	case WF_UPD_MODES_19:
		wf_upd_mode_version = WF_UPD_MODES_19;
		wf_upd_modes = &panel_mode_19;
	case WF_UPD_MODES_24:
		wf_upd_mode_version = WF_UPD_MODES_24;
		wf_upd_modes = &panel_mode_24;
		break;
	case WF_UPD_MODES_25:
		wf_upd_mode_version = WF_UPD_MODES_25;
		wf_upd_modes = &panel_mode_25;
		break;
	default:
		wf_upd_mode_version = WF_UPD_MODES_07;
		wf_upd_modes = &panel_mode_07;
		printk(KERN_ERR "%s: Unknown waveform mode %x. Using MODE_07!", __func__, info.waveform.mode_version);
	}

	return wf_upd_modes;
}

static struct imx_epdc_fb_mode * panel_choose_fbmode(struct mxc_epdc_fb_data *fb_data)
{
	return &fb_data->pdata->epdc_mode[0];
}

char *eink_get_wfm_human_version(struct waveform_data_header *wv_header,
		u8 *wf_buffer, size_t wf_buffer_len, char *str, size_t str_len)
{
	size_t index, length;
	u64 offset;

	if (!str_len)
		return str;
	if (!wv_header || !wf_buffer || !wv_header->xwia ||
	    wv_header->advanced_wfm_flags > 3)
		goto invalid;
	index = (size_t)wv_header->mc + 1 + wv_header->advanced_wfm_flags;
	if (wf_buffer_len < 8 || index > (wf_buffer_len - 8) / 8)
		goto invalid;
	offset = get_unaligned_le64(wf_buffer + index * 8);
	if (offset >= wf_buffer_len)
		goto invalid;
	length = wf_buffer[(size_t)offset];
	if (length > wf_buffer_len - (size_t)offset - 1)
		goto invalid;
	length = min(length, str_len - 1);
	memmove(str, wf_buffer + (size_t)offset + 1, length);
	str[length] = '\0';
	return str;
invalid:
	snprintf(str, str_len, "?????");
	return str;
}

/******
 * proc entries
 */


/******************************************************************************
 ******************************************************************************
 **                                                                          **
 **                              MXC Functions                               **
 **                                                                          **
 ******************************************************************************
 ******************************************************************************/


int mxc_epdc_do_panel_init(struct mxc_epdc_fb_data *fb_data)
{
	struct fb_var_screeninfo tmpvar;

	// Say that we want to switch into Y8 mode:  This is where the INIT waveform
	// update occurs.
	//
	tmpvar = fb_data->info.var;
	tmpvar.bits_per_pixel = 8;
	tmpvar.grayscale = GRAYSCALE_8BIT;
	tmpvar.activate = FB_ACTIVATE_FORCE | FB_ACTIVATE_NOW ;

	// Say that we want to switch to portrait mode.
	//
	if(DISPLAY_UP_RIGHT) {
		tmpvar.rotate = FB_ROTATE_UR;
	} else {
		tmpvar.rotate = FB_ROTATE_CCW;
	}
	tmpvar.activate = FB_ACTIVATE_FORCE | FB_ACTIVATE_NOW ;
	return fb_set_var(&(fb_data->info), &tmpvar);
}

/* previously this is read from panel flash and send to the driver.
 * As the removal of panel flash this is hard coded and control by
 * display team
 * */
static void set_waveform_modes(struct mxc_epdc_fb_data *fb_data)
{
	struct mxcfb_waveform_modes waveform_modes;

	waveform_modes.mode_init      = 0;
	waveform_modes.mode_du        = 1;
	waveform_modes.mode_gc4       = 2;
	waveform_modes.mode_gc8       = 2;
	waveform_modes.mode_gc16      = 2;
	waveform_modes.mode_gc16_fast = 2;
	waveform_modes.mode_gc32      = 2;
	waveform_modes.mode_gl16      = 3;
	waveform_modes.mode_gl16_fast = 3;
	waveform_modes.mode_a2        = 6;
	waveform_modes.mode_du4       = 7;
	waveform_modes.mode_reagl     = 4;
	waveform_modes.mode_reagld    = 5;
	waveform_modes.mode_gl4       = 0;
	waveform_modes.mode_gl16_inv  = 0;

	mxc_epdc_fb_set_waveform_modes(&waveform_modes, (struct fb_info *) fb_data);
}

int mxc_epdc_waveform_init(struct mxc_epdc_fb_data *fb_data)
{
	int i;
	int sz;

// XW: night mode bring up
	//set_waveform_modes(fb_data);

	proc_wf_parent = proc_mkdir(WF_PROC_PARENT,NULL);
	if (proc_wf_parent) {

		proc_wf_waveform_parent = proc_mkdir(WF_PROC_WFM_PARENT,NULL);
		if (proc_wf_waveform_parent) {
			sz = ARRAY_SIZE(wfm_proc_entries);

			for (i = 0; i < sz; i++) {
				wfm_proc_entries[i].proc_entry = create_wf_proc_entry(
					wfm_proc_entries[i].name,
					wfm_proc_entries[i].mode,
					proc_wf_waveform_parent,
					wfm_proc_entries[i].fops);
			}
		}
	}

	return 0;
}

void mxc_epdc_waveform_done(struct mxc_epdc_fb_data *fb_data)
{
	int i;

	/* Native proc removal drains callbacks and closes seq-file openers. */
	for (i = 0; i < ARRAY_SIZE(wfm_proc_entries); i++) {
		proc_remove(wfm_proc_entries[i].proc_entry);
		wfm_proc_entries[i].proc_entry = NULL;
	}
	proc_remove(proc_wf_waveform_parent);
	proc_wf_waveform_parent = NULL;
	proc_remove(proc_wf_parent);
	proc_wf_parent = NULL;
	if (panel_info_cache) {
		kfree(panel_info_cache->waveform_info);
		kfree(panel_info_cache);
		panel_info_cache = NULL;
	}
}

#include <linux/file.h>

static char *waveform="";
#define MNT_WFM_PATH "/mnt/wfm/waveform_to_use/"
#define WFM_MAX_SIZE (4*1024*1024)

module_param(waveform, charp, 0444);
MODULE_PARM_DESC(waveform, "Waveform file name");

#define WFMDIR_LEN 96

static int match_wfm_name(const char *name, char *full_name)
{
        int kind;
        size_t len = strnlen(name, WFMDIR_LEN);

        if (!len || len >= WFMDIR_LEN - (sizeof(MNT_WFM_PATH) - 1) ||
            strchr(name, '/'))
                return -EINVAL;
        if (strstr(name, ".wrf.gz"))
                kind = WFM_DIR_FOUND_GZ;
        else if (strstr(name, ".wrf"))
                kind = WFM_DIR_FOUND_WRF;
        else
                return -ENOENT;
        snprintf(full_name, WFMDIR_LEN, "%s%s", MNT_WFM_PATH, name);
        return kind;
}

struct wfm_dir_ctx {
        struct dir_context ctx;
        char full_name[WFMDIR_LEN];
        int kind;
};

static bool wfm_find_name(struct dir_context *dir, const char *name, int namlen,
                          loff_t offset, u64 ino, unsigned int d_type)
{
        struct wfm_dir_ctx *ctx = container_of(dir, struct wfm_dir_ctx, ctx);
        char candidate[WFMDIR_LEN], basename[WFMDIR_LEN];
        int kind;

        if (namlen <= 0 || namlen >= sizeof(basename) ||
            (d_type != DT_UNKNOWN && d_type != DT_REG))
                return true;
        memcpy(basename, name, namlen);
        basename[namlen] = '\0';
        kind = match_wfm_name(basename, candidate);
        if (kind >= 0 && (ctx->kind < 0 || kind < ctx->kind)) {
                memcpy(ctx->full_name, candidate, strlen(candidate) + 1);
                ctx->kind = kind;
        }
        /* Keep scanning after gzip so plain WRF wins in every order. */
        return ctx->kind != WFM_DIR_FOUND_WRF;
}

static int wfm_list_dir(struct file *file, char *full_name)
{
        struct wfm_dir_ctx ctx = { .ctx.actor = wfm_find_name,
                                   .kind = -ENOENT };
        int ret = iterate_dir(file, &ctx.ctx);

        if (ret < 0)
                return ret;
        if (ctx.kind < 0)
                return ctx.kind;
        memcpy(full_name, ctx.full_name, strlen(ctx.full_name) + 1);
        return 0;
}

void *read_mnt_wfm_v2(struct mxc_epdc_fb_data *fb_data, size_t *wfm_size)
{
        struct file *filp;
        char full_name[WFMDIR_LEN];
        loff_t file_size, pos = 0;
        size_t done = 0, output_size;
        ssize_t count;
        void *buf = NULL, *output = NULL;
        int ret;

        *wfm_size = 0;
        ret = match_wfm_name(waveform, full_name);
        if (*waveform && ret == -EINVAL)
                return NULL;
        if (ret >= 0) {
                filp = filp_open(full_name, O_RDONLY | O_LARGEFILE | O_NOFOLLOW, 0);
                if (!IS_ERR(filp))
                        goto read_file;
                if (PTR_ERR(filp) != -ENOENT)
                        return NULL;
        }
        filp = filp_open(MNT_WFM_PATH, O_RDONLY | O_DIRECTORY, 0);
        if (IS_ERR(filp))
                return NULL;
        ret = wfm_list_dir(filp, full_name);
        filp_close(filp, NULL);
        if (ret)
                return NULL;
        filp = filp_open(full_name, O_RDONLY | O_LARGEFILE | O_NOFOLLOW, 0);
        if (IS_ERR(filp))
                return NULL;
read_file:
        file_size = i_size_read(file_inode(filp));
        if (!S_ISREG(file_inode(filp)->i_mode) || file_size <= 0 ||
            file_size > WFM_MAX_SIZE)
                goto close_file;
        buf = vmalloc(file_size);
        if (!buf)
                goto close_file;
        while (done < file_size) {
                count = kernel_read(filp, (unsigned char *)buf + done,
                                    file_size - done, &pos);
                if (count <= 0)
                        goto free_buffer;
                done += count;
        }
        if (strstr(full_name, ".gz")) {
                output = vmalloc(WFM_MAX_SIZE);
                if (!output || gunzip(output, WFM_MAX_SIZE, &output_size,
                                      buf, done) < 0)
                        goto free_buffer;
                vfree(buf);
                buf = output;
                done = output_size;
        }
        filp_close(filp, NULL);
        *wfm_size = done;
        return buf;
free_buffer:
        vfree(output);
        vfree(buf);
close_file:
        filp_close(filp, NULL);
        return NULL;
}
char waveform_mode_name[][16] =
{
	"init",
	"du",
	"gc16",
	"gl16",
	"glr16 (reagl)",
	"gld16 (reagld)",
	"a2",
	"du4",
	"gck16",
	"glkw16",
};

char *wfm_name_for_mode(struct mxc_epdc_fb_data *fb_data, unsigned int mode)
{
	if (mode == WAVEFORM_MODE_AUTO)
		return "auto";

	if (mode <= WAVEFORM_MODE_GLKW16)
		return waveform_mode_name[mode];
	else
		return "unknown";
}

#if defined(show_resample)
static unsigned char alpha_font_lower[26][7] = {

/*


    ***
       *
    ****
   *   *
    ****
*/
    { 0x00, 0x00, 0x70, 0x08, 0x78, 0x88, 0x78 },

/*
   *
   *
   ****
   *   *
   *   *
   *   *
   ****
*/
    { 0x80, 0x80, 0xF0, 0x88, 0x88, 0x88, 0xF0 },

/*


    ***
   *   *
   *
   *   *
    ***
*/
    { 0x00, 0x00, 0x70, 0x88, 0x80, 0x88, 0x70 },

/*
       *
       *
    ****
   *   *
   *   *
   *   *
    ****
*/
    { 0x08, 0x08, 0x78, 0x88, 0x88, 0x88, 0x78 },

/*


    ***
   *   *
   *****
   *
    ****
*/
    { 0x00, 0x00, 0x70, 0x88, 0xF8, 0x80, 0x78 },

/*
      **
     *
    ***
     *
     *
     *
     *
*/
    { 0x18, 0x20, 0x70, 0x20, 0x20, 0x20, 0x20 },

/*


    ****
   *   *
    ****
       *
   ****
*/
    { 0x00, 0x00, 0x78, 0x88, 0x78, 0x08, 0xF0 },

/*
   *
   *
   * **
   **  *
   *   *
   *   *
   *   *
*/
    { 0x80, 0x80, 0xB0, 0xC8, 0x88, 0x88, 0x88 },

/*
     *

     *
     *
     *
     *
     *
*/
    { 0x20, 0x00, 0x20, 0x20, 0x20, 0x20, 0x20 },

/*
      *

      *
      *
      *
    * *
     *
*/
    { 0x10, 0x00, 0x10, 0x10, 0x10, 0x50, 0x20 },

/*
    *
    *
    *  *
    * *
    **
    * *
    *  *
*/
    { 0x40, 0x40, 0x48, 0x50, 0x60, 0x50, 0x48 },

/*
     *
     *
     *
     *
     *
     *
     *
*/
    { 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20 },

/*


    * *
   * * *
   * * *
   *   *
   *   *
*/
    { 0x00, 0x00, 0x50, 0xA8, 0xA8, 0x88, 0x88 },

/*


   * **
   **  *
   *   *
   *   *
   *   *
*/
    { 0x00, 0x00, 0xB0, 0xC8, 0x88, 0x88, 0x88 },

/*


    ***
   *   *
   *   *
   *   *
    ***
*/
    { 0x00, 0x00, 0x70, 0x88, 0x88, 0x88, 0x70 },

/*


   ****
   *   *
   ****
   *
   *
*/
    { 0x00, 0x00, 0xF0, 0x88, 0xF0, 0x80, 0x80 },

/*


    ****
   *   *
    ****
       *
       *
*/
    { 0x00, 0x00, 0x78, 0x88, 0x78, 0x08, 0x08 },

/*


   * ***
   **
   *
   *
   *
*/
    { 0x00, 0x00, 0xB8, 0xC0, 0x80, 0x80, 0x80 },

/*


    ****
   *
    ***
       *
   ****
*/
    { 0x00, 0x00, 0x78, 0x80, 0x70, 0x08, 0xF0 },

/*
     *
     *
    ***
     *
     *
     *
     **
*/
    { 0x20, 0x20, 0x70, 0x20, 0x20, 0x20, 0x30 },

/*


   *   *
   *   *
   *   *
   *   *
    ***
*/
    { 0x00, 0x00, 0x88, 0x88, 0x88, 0x88, 0x70 },

/*


   *   *
   *   *
   *   *
    * *
     *
*/
    { 0x00, 0x00, 0x88, 0x88, 0x88, 0x50, 0x20},

/*


   *   *
   *   *
   * * *
   * * *
    * *
*/
    { 0x00, 0x00, 0x88, 0x88, 0xA8, 0xA8, 0x50 },

/*


   *   *
    * *
     *
    * *
   *   *
*/
    { 0x00, 0x00, 0x88, 0x50, 0x20, 0x50, 0x88 },

/*


   *   *
   *   *
    ****
       *
   ****
*/
    { 0x00, 0x00, 0x88, 0x88, 0x78, 0x08, 0xF0 },

/*


   *****
      *
     *
    *
   *****
*/
    { 0x00, 0x00, 0xF8, 0x10, 0x20, 0x40, 0xF8 }

};

unsigned char numeric_font[10][7] = {

/*
    ***
   *   *
   *  **
   * * *
   **  *
   *   *
    ***
*/
    { 0x70, 0x88, 0x98, 0xA8, 0xC8, 0x88, 0x70 },

/*
     *
    **
     *
     *
     *
     *
    ***
*/
    { 0x20, 0x60, 0x20, 0x20, 0x20, 0x20, 0x70 },

/*
    ***
   *   *
       *
      *
     *
    *
   *****
*/
    { 0x70, 0x88, 0x08, 0x10, 0x20, 0x40, 0xF8 },

/*
    ***
   *   *
       *
     **
       *
   *   *
    ***
*/
    { 0x70, 0x88, 0x08, 0x30, 0x08, 0x88, 0x70 },

/*
      *
     **
    * *
   *  *
   *****
      *
      *
*/
    { 0x10, 0x30, 0x50, 0x90, 0xF8, 0x10, 0x10 },

/*
   *****
   *
   ****
       *
       *
   *   *
    ***
*/
    { 0xF8, 0x80, 0xF0, 0x08, 0x08, 0x88, 0x70 },

/*
     **
    *
   *
   ****
   *   *
   *   *
    ***
*/
    { 0x30, 0x40, 0x80, 0xF0, 0x88, 0x88, 0x70 },

/*
   *****
       *
      *
     *
     *
     *
     *
*/
    { 0xF8, 0x08, 0x10, 0x20, 0x20, 0x20, 0x20 },

/*
    ***
   *   *
   *   *
    ***
   *   *
   *   *
    ***
*/
    { 0x70, 0x88, 0x88, 0x70, 0x88, 0x88, 0x70 },


/*
    ***
   *   *
   *   *
    ****
       *
      *
    **
*/
    { 0x70, 0x88, 0x88, 0x78, 0x08, 0x10, 0x60 }

};


// (note that "~" isn't really a tilde, but rather it is
// a "long" dash that will allow for a solid line)
static char other_font_index[22] = { " \":._-*~/,()@&+?<>=|[]" };

static unsigned char other_font[22][7] = {

/*







*/
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },

/*
    * *
    * *





*/
    { 0x50, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00 },

/*

    **
    **

    **
    **

*/
    { 0x00, 0x60, 0x60, 0x00, 0x60, 0x60, 0x00 },

/*





    **
    **
*/
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0x60 },

/*






   *****
*/
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF8 },

/*



   *****



*/
    { 0x00, 0x00, 0x00, 0xF8, 0x00, 0x00, 0x00 },

/*
     *
   * * *
    ***
   *****
    ***
   * * *
     *
*/
    { 0x20, 0xA8, 0x70, 0xF8, 0x70, 0xA8, 0x20 },

/*



   ******



*/
    { 0x00, 0x00, 0x00, 0xFC, 0x00, 0x00, 0x00 },

/*
       *
       *
      *
     *
    *
   *
   *
*/
    { 0x08, 0x08, 0x10, 0x20, 0x40, 0x80, 0x80 },

/*




    **
     *
    *
*/
    { 0x00, 0x00, 0x00, 0x00, 0x60, 0x20, 0x40 },

/*
      *
     *
    *
    *
    *
     *
      *
*/
    { 0x10, 0x20, 0x40, 0x40, 0x40, 0x20, 0x10 },

/*
    *
     *
      *
      *
      *
     *
    *
*/
    { 0x40, 0x20, 0x10, 0x10, 0x10, 0x20, 0x40 },

/*
    ***
   *   *
       *
    ** *
   * * *
   * * *
    ***
*/
    { 0x70, 0x88, 0x08, 0x68, 0xA8, 0xA8, 0x70 },

/*
     **
    *  *
    * *
     *
   * * *
    *  *
    ** *
*/
    { 0x60, 0x90, 0xA0, 0x40, 0xA8, 0x90, 0x68 },

/*

     *
     *
   *****
     *
     *

*/
    { 0x00, 0x20, 0x20, 0xF8, 0x20, 0x20, 0x00 },

/*
    ***
   *   *
       *
     *
     *

     *
*/
    { 0x70, 0x88, 0x08, 0x20, 0x20, 0x00, 0x20 },

/*
       *
      *
     *
    *
     *
      *
       *
*/

    { 0x08, 0x10, 0x20, 0x40, 0x20, 0x10, 0x08 },

/*
    *
     *
      *
       *
      *
     *
    *
*/

    { 0x40, 0x20, 0x10, 0x08, 0x10, 0x20, 0x40 },

/*


   *****

   *****


*/

    { 0x00, 0x00, 0xF8, 0x00, 0xF8, 0x00, 0x00 },

/*
   *
   *
   *
   *
   *
   *
   *
*/

    { 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20 },


/*
    ***
    *
    *
    *
    *
    *
    ***
*/

    { 0x70, 0x40, 0x40, 0x40, 0x40, 0x40, 0x70 },

/*
    ***
      *
      *
      *
      *
      *
    ***
*/

    { 0x70, 0x10, 0x10, 0x10, 0x10, 0x10, 0x70 }

};

static u8 stretch_nybble_table[16] =
{
    0x00, 0x03, 0x0C, 0x0F, 0x30, 0x33, 0x3C, 0x3F, // 0x0..
    0xC0, 0xC3, 0xCC, 0xCF, 0xF0, 0xF3, 0xFC, 0xFF, // ..0xF
};

static int shft_table_1bpp[8] =
{
    7, 6, 5, 4, 3, 2, 1, 0
};

static u8 mask_table_1bpp[8] =
{
    0x80, 0x40, 0x20, 0x10,
    0x08, 0x04, 0x02, 0x01
};

#define GET_PIXEL(a,b,c,d)  get_set_pixel_guts((a), (b), (c), (d), 1)
#define SET_PIXEL(a,b,c,d)  get_set_pixel_guts((a), (b), (c), (d), 0)

#define BITMAP_XRES             8
#define BITMAP_YRES             7

#define CHARACTER_XRES			16
#define CHARACTER_XLEN			20
#define CHARACTER_YRES			24
#define CHARACTER_WIDTH_BYTES	6
#define CHARACTER_BPP           1

static u8 character[(CHARACTER_XLEN * CHARACTER_YRES)/8] = { 0 };

struct image_t
{
    int xres,       // image's visual width, in pixels
        xlen,       // image's actual width, used for rowbyte & memory size calculations
        yres,       // image's height
        bpp;        // image's pixel (bit) depth

    u8  *start;     // pointer to start of image
};
typedef struct image_t image_t;

static image_t character_image =
{
    CHARACTER_XRES,
    CHARACTER_XLEN,
    CHARACTER_YRES,
    CHARACTER_BPP,

	character
};

static void stretch_8_to_48(u8 byte, u8 *six_bytes)
{
    if ( byte )
    {
        u8  upper_nybble = (0xF0 & byte) >> 4,
            lower_nybble = (0x0F & byte);

        // 0xXY -> 0xXX 0xYY 0xXX 0xYY 0xXX 0xYY
        //
        six_bytes[0] = stretch_nybble_table[upper_nybble];
        six_bytes[1] = stretch_nybble_table[lower_nybble];
        six_bytes[2] = stretch_nybble_table[upper_nybble];
        six_bytes[3] = stretch_nybble_table[lower_nybble];
        six_bytes[4] = six_bytes[0];
        six_bytes[5] = six_bytes[1];
    }
    else
    {
        // 0x00 -> 0x00 0x00 0x00 0x00.
        //
        six_bytes[0] = six_bytes[1] = six_bytes[2] = six_bytes[3] = six_bytes[4] = six_bytes[5] = 0;
    }
}

static void get_set_pixel_guts(int x, int y, u8 *pixel, image_t *image, int get)
{
    int bpp      = image->bpp,
        rowbytes = (image->xlen * bpp) / 8,
        rowbyte  = (x * bpp) / 8,
        byte     = (rowbytes * y) + rowbyte,
        shift    = x % (8/bpp),
        *shft_table;

    u8  bpp_mask = (2 << (bpp - 1)) - 1,
        pixels   = image->start[byte],
        *mask_table;

    switch ( bpp )
    {
        case 1:
            shft_table = shft_table_1bpp;
            mask_table = mask_table_1bpp;
        break;
        default:
            shft_table = NULL;
            mask_table = NULL;
        break;
    }

    if ( get )
    {
        // Pass the pixel(s) through if they're all zero or we're at 8bpp.
        //
        // Otherwise, extract the appropriate pixel from the byte
        // of pixels they're in.
        //
        if ( (0 == pixels) || (8 == bpp) )
            *pixel = pixels;
        else
            *pixel = (pixels >> shft_table[shift]) & bpp_mask;
    }
    else
    {
        // Just pass the pixel through if we're at 8bpp.
        //
        if ( 8 == bpp )
            pixels = *pixel;
        else
        {
            // At the other bits depths, first, clear the bits in the byte
            // where the pixel we're setting go.
            //
            pixels &= ~mask_table[shift];

            // We're done if the pixel we're setting is clear.
            //
            if ( *pixel )
            {
                u8 p = *pixel;

                // If not clear, make sure the pixel we're setting is appropriately
                // sized.
                //
                p &= bpp_mask;

                // Now, put the pixel we're setting into the right
                // place into the byte where it goes.
                //
                pixels |= p << shft_table[shift];
            }
        }

        // Finally, write the pixel(s) back out.
        //
        image->start[byte] = pixels;
    }
}

static u8 translate_pixel(int src_bpp, int dst_bpp, u8 src_pixel)
{
    u8 dst_pixel = src_pixel;

    // Pass matching src & dst bpps through, and don't bother
    // translating zero (it's zero).
    //
    if ( (src_bpp != dst_bpp) && src_pixel )
    {
        if ( src_bpp < dst_bpp )
        {
            // Stretch
            //
            switch ( dst_bpp/src_bpp )
            {
                // 1bpp -> 8bpp
                //
                case 8:
                    dst_pixel = stretch_nybble_table[dst_pixel];

                // 1bpp -> 4bpp, 2bpp -> 8bpp
                //
                case 4:
                    dst_pixel = stretch_nybble_table[dst_pixel];

                // 1bpp -> 2bpp, 2bpp -> 4bpp, 4bpp -> 8bpp
                //
                case 2:
                    dst_pixel = stretch_nybble_table[dst_pixel];
                break;
            }
        }
        else
        {
            // Shrink
            //
            printk("can't shrink %dbpp to %dbpp\n", src_bpp, dst_bpp);
        }
    }

    return ( dst_pixel );
}

static void blit_image(int x_dst, int y_dst, image_t *src, image_t *dst)
{
    // Ensure that the source image fully fits into the destination image.
    //
        int x, xres = src->xres,
            y, yres = src->yres,
            src_bpp = src->bpp,
            dst_bpp = dst->bpp;

        u8  src_pixel, dst_pixel;

        for ( y = 0; y < yres; y++ )
        {
            for ( x = 0; x < xres; x++ )
            {
                GET_PIXEL(x, y, &src_pixel, src);
                dst_pixel = translate_pixel(src_bpp, dst_bpp, src_pixel);

                SET_PIXEL((x + x_dst), (y + y_dst), &dst_pixel, dst);
            }
        }
}

// XW: show_resample
#include <linux/ctype.h>
static int paint_char(uint32_t xpos, uint32_t ypos, char ch, image_t *eink_image)
{
	uint32_t i,j;
	u8 *src=NULL, *dst = character_image.start;
	uint32_t x_start = xpos * CHARACTER_XRES,
		y_start = ypos * CHARACTER_YRES;

	if (ch >='0' && ch <='9')
		src = numeric_font[ch - '0'];
	else if (ch >= 'a' && ch <= 'z')
		src = alpha_font_lower[ch - 'a'];
	else {
	        char c = ch;
	        if (isspace((int)c)) {
	            c = ' ';
	        }

	        for (i = 0; i < (int)sizeof(other_font_index); ++i) {
			if (c == other_font_index[i]) {
				src = other_font[i];
				break;
			}
		}
	}

	if (src==NULL)
	{
		printk("character \"%c\" not available\n", ch);
		return 1;
	}

	// Stretch 8x7 bit maps into 16x20 1bpp images.
	//
	for ( i = 0, j = 0; i < BITMAP_YRES; i++, j += CHARACTER_WIDTH_BYTES )
	{
		stretch_8_to_48(src[i], &dst[j]);
	}
	// Blit character to screen at the appropriate position.
	//
	blit_image(x_start, y_start, &character_image, eink_image);
	return 0;
}

static int paint_string(struct mxc_epdc_fb_data *fb_data,uint32_t xpos, int32_t ypos, char *disp_str)
{
	static image_t eink_buffer;
	int i, len = strlen(disp_str);

	eink_buffer.bpp = 8;
	eink_buffer.start = fb_data->virt_start + xpos + ypos* fb_data->info.var.xres_virtual;
	eink_buffer.xlen = fb_data->info.var.xres_virtual;
	eink_buffer.xres = fb_data->info.var.xres;
	eink_buffer.yres = fb_data->info.var.yres;

	for (i = 0; i < len; ++i) {
		if (paint_char( i, 0, disp_str[i], &eink_buffer)) {
			return 1;
		}
	}

	return 0;
}
#endif
