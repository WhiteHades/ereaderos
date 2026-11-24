/*
 * Copyright 2016-2017 NXP Semiconductor, Inc. All Rights Reserved.
 */

/*
 * The code contained herein is licensed under the GNU General Public
 * License Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 */

/*!
 * @defgroup Advanced waveform buffer processing routines.
 */

/*!
 * @file mxc_epdc_v2_adwbf.c
 *
 * @brief MXC EPDC V2 driver extension
 *
 * @ingroup Framebuffer
 */

/* Algorithm control data version defines */
#define WFM_ACD_VER_REAGL				1
#define WFM_ACD_VER_REAGLD				2
#define WFM_ACD_VER_ECLIPSE				6

static u8 wbf_checksum(const u8 *data, size_t length)
{
	size_t i;
	u8 cs = 0;

	for (i = 0; i < length; i++)
		cs += data[i];
	return cs;
}

static u16 wbf_get_le16(const u8 *data)
{
	return (u16)data[0] | ((u16)data[1] << 8);
}

static u32 wbf_get_le24(const u8 *data)
{
	return (u32)data[0] | ((u32)data[1] << 8) | ((u32)data[2] << 16);
}

static u64 wbf_get_le64(const u8 *data)
{
	return (u64)data[0] | ((u64)data[1] << 8) |
	       ((u64)data[2] << 16) | ((u64)data[3] << 24) |
	       ((u64)data[4] << 32) | ((u64)data[5] << 40) |
	       ((u64)data[6] << 48) | ((u64)data[7] << 56);
}

static int wbf_validate_acd(const u8 *data, size_t size, u32 mode_count,
			    u32 trc, u32 magic)
{
	size_t table_size, entry, adth_offset, adp_offset;
	size_t payload_offset;
	u32 address, np, i;
	u16 length;

	if (mode_count && trc > (size_t)-1 / 4 / mode_count)
		return -EINVAL;
	table_size = (size_t)4 * mode_count * trc;
	if (table_size > size)
		return -EINVAL;
	for (entry = 0; entry < table_size; entry += 4) {
		address = wbf_get_le24(data + entry);
		if (!address)
			continue;
		if (wbf_checksum(data + entry, 3) != data[entry + 3] ||
		    address < magic)
			return -EINVAL;
		if ((size_t)(address - magic) > size - table_size)
			return -EINVAL;
		adth_offset = table_size + (address - magic);
		if (adth_offset > size || size - adth_offset < 4)
			return -EINVAL;
		if (wbf_checksum(data + adth_offset, 3) != data[adth_offset + 3])
			return -EINVAL;
		np = data[adth_offset + 2];
		if ((size_t)np > (size - adth_offset - 4) / 4)
			return -EINVAL;

		for (i = 1; i <= np; i++) {
			adp_offset = adth_offset + (size_t)4 * i;
			if (wbf_checksum(data + adp_offset, 3) != data[adp_offset + 3])
				return -EINVAL;
			address = wbf_get_le24(data + adp_offset);
			if (address < magic)
				return -EINVAL;
			payload_offset = table_size + (address - magic);
			if (payload_offset > size || size - payload_offset < 3)
				return -EINVAL;
			length = wbf_get_le16(data + payload_offset);
			if (!length || (size_t)length > size - payload_offset - 3)
				return -EINVAL;
			if (wbf_checksum(data + payload_offset,
					 (size_t)length + 2) != data[payload_offset + length + 2])
				return -EINVAL;
		}
	}
	return 0;
}

static int epdc_parse_awf_data(struct mxc_epdc_fb_data *fb_data,
				struct waveform_data_header *wv_header,
				u8 *wf_buffer)
{
	u32 mode_count, trc, table_entries;
	u64 offset_table_size, first_offset, xwi_offset;
	u64 avc_offset = 0, acd_offset = 0, end_offset;
	u64 magic_number = 0;
	u64 expected_vcd_size = 0, vcd_size = 0, acd_size = 0;
	u8 *acd = NULL, *vcd = NULL;
	u32 i;

	if (!fb_data || !wv_header || !wf_buffer || !fb_data->waveform_buffer_size)
		return -EINVAL;
	mode_count = (u32)wv_header->mc + 1;
	trc = (u32)wv_header->trc + 1;
	if (wv_header->advanced_wfm_flags > 3)
		return -EINVAL;
	table_entries = mode_count;
	if (wv_header->advanced_wfm_flags == 1)
		table_entries += 2;
	else if (wv_header->advanced_wfm_flags == 2)
		table_entries += wv_header->xwia ? 3 : 2;
	else if (wv_header->advanced_wfm_flags == 3)
		table_entries += wv_header->xwia ? 4 : 3;
	else if (wv_header->xwia)
		table_entries++;
	offset_table_size = (u64)table_entries * sizeof(u64);
	if (offset_table_size > fb_data->waveform_buffer_size)
		return -EINVAL;
	first_offset = wbf_get_le64(wf_buffer);
	if (first_offset < offset_table_size ||
	    first_offset > fb_data->waveform_buffer_size)
		return -EINVAL;

	/* Validate every mode offset without assuming an ordering between modes. */
	for (i = 0; i < mode_count; i++) {
		u64 offset = wbf_get_le64(wf_buffer + (size_t)i * 8);

		if (offset < offset_table_size || offset > fb_data->waveform_buffer_size)
			return -EINVAL;
	}
	xwi_offset = wv_header->xwia ?
		wbf_get_le64(wf_buffer + (size_t)(mode_count +
			wv_header->advanced_wfm_flags) * 8) :
		fb_data->waveform_buffer_size;
	if (xwi_offset < first_offset || xwi_offset > fb_data->waveform_buffer_size)
		return -EINVAL;

	if (wv_header->advanced_wfm_flags == 1 ||
	    wv_header->advanced_wfm_flags == 3) {
		avc_offset = wbf_get_le64(wf_buffer + (size_t)mode_count * 8);
		end_offset = wbf_get_le64(wf_buffer + (size_t)(mode_count + 1) * 8);
		if (avc_offset < first_offset || avc_offset > end_offset ||
		    end_offset > fb_data->waveform_buffer_size)
			return -EINVAL;
		vcd_size = end_offset - avc_offset;
		if ((u64)mode_count > (u64)-1 / trc / 16)
			return -EINVAL;
		expected_vcd_size = (u64)mode_count * trc * 16;
		if (vcd_size != expected_vcd_size || vcd_size > (size_t)-1)
			return -EINVAL;
	}
	if (wv_header->advanced_wfm_flags == 2 ||
	    wv_header->advanced_wfm_flags == 3) {
		/* Flags 2/3 store the ACD start after the mode offsets. */
		acd_offset = wbf_get_le64(wf_buffer + (size_t)mode_count * 8 +
			(wv_header->advanced_wfm_flags == 3 ? 8 : 0));
		if (acd_offset < first_offset || acd_offset > xwi_offset)
			return -EINVAL;
		acd_size = xwi_offset - acd_offset;
		magic_number = wbf_get_le64(wf_buffer + (size_t)(mode_count +
			(wv_header->advanced_wfm_flags == 3 ? 2 : 1)) * 8);
		if (magic_number > 0xffffffffULL || acd_size > (size_t)-1 ||
		    wbf_validate_acd(wf_buffer + (size_t)acd_offset,
				     (size_t)acd_size, mode_count, trc,
				     (u32)magic_number))
			return -EINVAL;
	}
	if (wv_header->advanced_wfm_flags == 3 && end_offset != acd_offset)
		return -EINVAL;

	if (vcd_size) {
		vcd = kmalloc((size_t)vcd_size, GFP_KERNEL);
		if (!vcd)
			goto nomem;
		memcpy(vcd, wf_buffer + (size_t)avc_offset, (size_t)vcd_size);
	}
	if (acd_size) {
		acd = kmalloc((size_t)acd_size, GFP_KERNEL);
		if (!acd)
			goto nomem;
		memcpy(acd, wf_buffer + (size_t)acd_offset, (size_t)acd_size);
	}

	fb_data->waveform_vcd_buffer = vcd;
	fb_data->waveform_vcd_size = (size_t)vcd_size;
	fb_data->waveform_acd_buffer = acd;
	fb_data->waveform_acd_size = (size_t)acd_size;
	fb_data->waveform_magic_number = (u32)magic_number;
	fb_data->waveform_mc = mode_count;
	fb_data->waveform_trc = trc;
	return 0;

nomem:
	kfree(acd);
	kfree(vcd);
	return -ENOMEM;
}

static int epdc_get_adc_version(struct mxc_epdc_fb_data *fb_data, u32 w_mode,
				u32 w_temp_range, unsigned long *adth_addr)
{
	size_t table_size, entry, adth_offset;
	u32 address;
	u8 *data;

	if (!fb_data || !adth_addr)
		return -EINVAL;
	*adth_addr = 0;
	if (!fb_data->waveform_acd_buffer ||
	    w_mode >= fb_data->waveform_mc || w_temp_range >= fb_data->waveform_trc ||
	    (fb_data->waveform_mc && fb_data->waveform_trc >
		(size_t)-1 / 4 / fb_data->waveform_mc))
		return -EINVAL;
	table_size = (size_t)4 * fb_data->waveform_mc * fb_data->waveform_trc;
	if (table_size > fb_data->waveform_acd_size)
		return -EINVAL;
	entry = (size_t)4 * ((size_t)w_mode * fb_data->waveform_trc + w_temp_range);
	data = fb_data->waveform_acd_buffer;
	address = wbf_get_le24(data + entry);
	if (!address)
		return 0;
	if (wbf_checksum(data + entry, 3) != data[entry + 3] ||
	    address < fb_data->waveform_magic_number)
		return -EINVAL;
	if ((size_t)(address - fb_data->waveform_magic_number) >
	    fb_data->waveform_acd_size - table_size)
		return -EINVAL;
	adth_offset = table_size + (address - fb_data->waveform_magic_number);
	if (adth_offset > fb_data->waveform_acd_size ||
	    fb_data->waveform_acd_size - adth_offset < 4 ||
	    wbf_checksum(data + adth_offset, 3) != data[adth_offset + 3])
		return -EINVAL;
	*adth_addr = (unsigned long)(data + adth_offset);
	return wbf_get_le16(data + adth_offset);
}

static int fetch_epdc_adc_data(struct mxc_epdc_fb_data *fb_data,
				u32 w_mode, u32 w_temp_range,
				unsigned long adth_addr)
{
	struct pxp_proc_data *proc_data;
	size_t table_size, adth_offset, adp_offset, payload_offset;
	u8 *data;
	u32 adte, np, address;
	u16 version, length;
	unsigned int sft = 2, asv = 0;

	if (fb_data)
		fb_data->pxp_conf.proc_data.reagl_params_valid = false;

	if (!fb_data || !fb_data->waveform_acd_buffer || !adth_addr ||
	    w_mode >= fb_data->waveform_mc || w_temp_range >= fb_data->waveform_trc ||
	    (unsigned long)fb_data->waveform_acd_buffer > adth_addr)
		return -EINVAL;
	if (fb_data->waveform_mc && fb_data->waveform_trc >
	    (size_t)-1 / 4 / fb_data->waveform_mc)
		return -EINVAL;
	table_size = (size_t)4 * fb_data->waveform_mc * fb_data->waveform_trc;
	if (table_size > fb_data->waveform_acd_size ||
	    adth_addr - (unsigned long)fb_data->waveform_acd_buffer >
		fb_data->waveform_acd_size)
		return -EINVAL;
	adth_offset = adth_addr - (unsigned long)fb_data->waveform_acd_buffer;
	if (adth_offset < table_size || adth_offset > fb_data->waveform_acd_size ||
	    fb_data->waveform_acd_size - adth_offset < 4)
		return -EINVAL;
	data = fb_data->waveform_acd_buffer;
	if (wbf_checksum(data + adth_offset, 3) != data[adth_offset + 3])
		return -EINVAL;
	version = wbf_get_le16(data + adth_offset);
	np = data[adth_offset + 2];
	if ((size_t)np > (fb_data->waveform_acd_size - adth_offset - 4) / 4)
		return -EINVAL;
	proc_data = &fb_data->pxp_conf.proc_data;
	if (version != WFM_ACD_VER_REAGL && version != WFM_ACD_VER_ECLIPSE)
		goto parsed;
	for (adte = 1; adte <= np; adte++) {
		adp_offset = adth_offset + (size_t)4 * adte;
		if (wbf_checksum(data + adp_offset, 3) != data[adp_offset + 3])
			return -EINVAL;
		address = wbf_get_le24(data + adp_offset);
		if (address < fb_data->waveform_magic_number)
			return -EINVAL;
		if ((size_t)(address - fb_data->waveform_magic_number) >
		    fb_data->waveform_acd_size - table_size)
			return -EINVAL;
		payload_offset = table_size + (address - fb_data->waveform_magic_number);
		if (payload_offset > fb_data->waveform_acd_size ||
		    fb_data->waveform_acd_size - payload_offset < 3)
			return -EINVAL;
		length = wbf_get_le16(data + payload_offset);
		if (!length || (size_t)length > fb_data->waveform_acd_size - payload_offset - 3 ||
		    wbf_checksum(data + payload_offset, (size_t)length + 2) !=
			data[payload_offset + length + 2])
			return -EINVAL;
		if (adte == 1)
			sft = data[payload_offset + 2];
		else if (adte == 2)
			asv = data[payload_offset + 2];
	}
parsed:
	proc_data->reagl_sft = sft;
	proc_data->reagl_asv = asv;
	proc_data->reagl_params_valid = true;
	return 0;
}
