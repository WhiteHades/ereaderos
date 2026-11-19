// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * BD71827 real-time clock: the PMIC's battery-backed calendar, which keeps
 * time while the SoC's own RTC restarts at zero on every boot. Time only; the
 * Kindle wakes through the SoC RTC and the power key.
 *
 * Seven BCD registers from SEC; the hour register carries the 24-hour flag.
 * CONF.PON marks a PMIC that lost power: its time is invalid until set.
 */
#include <linux/bcd.h>
#include <linux/mfd/bd71827.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/rtc.h>

static struct regmap *bd71827_rtc_regmap(struct device *dev)
{
	return ((struct bd71827 *)dev_get_drvdata(dev->parent))->regmap;
}

static int bd71827_rtc_read_time(struct device *dev, struct rtc_time *tm)
{
	struct regmap *map = bd71827_rtc_regmap(dev);
	u8 r[7];
	unsigned int conf;
	int ret = regmap_read(map, BD71827_REG_CONF, &conf);

	if (!ret)
		ret = regmap_bulk_read(map, BD71827_REG_SEC, r, sizeof(r));
	if (ret)
		return ret;
	if ((conf & BD71827_REG_CONF_PON) || !(r[2] & HOUR_24HOUR))
		return -EINVAL;
	*tm = (struct rtc_time){
		.tm_sec = bcd2bin(r[0] & 0x7f),
		.tm_min = bcd2bin(r[1] & 0x7f),
		.tm_hour = bcd2bin(r[2] & 0x3f),
		.tm_mday = bcd2bin(r[4] & 0x3f),
		.tm_mon = bcd2bin(r[5] & 0x1f) - 1,
		.tm_year = bcd2bin(r[6]) + 100,
	};
	return 0;
}

static int bd71827_rtc_set_time(struct device *dev, struct rtc_time *tm)
{
	struct regmap *map = bd71827_rtc_regmap(dev);
	const u8 r[7] = {
		bin2bcd(tm->tm_sec), bin2bcd(tm->tm_min), HOUR_24HOUR | bin2bcd(tm->tm_hour),
		bin2bcd(tm->tm_wday), bin2bcd(tm->tm_mday), bin2bcd(tm->tm_mon + 1),
		bin2bcd(tm->tm_year - 100),
	};
	int ret = regmap_bulk_write(map, BD71827_REG_SEC, r, sizeof(r));

	return ret ? ret : regmap_update_bits(map, BD71827_REG_CONF, BD71827_REG_CONF_PON, 0);
}

static const struct rtc_class_ops bd71827_rtc_ops = {
	.read_time = bd71827_rtc_read_time,
	.set_time = bd71827_rtc_set_time,
};

static int bd71827_rtc_probe(struct platform_device *pdev)
{
	struct rtc_device *rtc = devm_rtc_allocate_device(&pdev->dev);

	if (IS_ERR(rtc))
		return PTR_ERR(rtc);
	rtc->ops = &bd71827_rtc_ops;
	rtc->range_min = RTC_TIMESTAMP_BEGIN_2000;
	rtc->range_max = RTC_TIMESTAMP_END_2099;
	return devm_rtc_register_device(rtc);
}

static struct platform_driver bd71827_rtc_driver = {
	.driver = { .name = "bd71827-rtc" },
	.probe = bd71827_rtc_probe,
};
module_platform_driver(bd71827_rtc_driver);

MODULE_DESCRIPTION("ROHM BD71827 real-time clock");
MODULE_LICENSE("GPL");
MODULE_ALIAS("platform:bd71827-rtc");
