// SPDX-License-Identifier: GPL-2.0-only
/*
 * TI LM3695 Backlight Driver
 *
 * Copyright 2015 Texas Instruments
 * Author: Milo Kim <milo.kim@ti.com>
 * Native Linux backlight port.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2.
 */
#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/fwnode.h>
#include <linux/mfd/ti-lmu.h>
#include <linux/mfd/ti-lmu-register.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/regmap.h>

#define LM3695_MAX_BRIGHTNESS	2047
#define LM3695_BOOST_FREQ_SEL_MASK	BIT(5)
#define LM3695_OVP_SEL_MASK		BIT(4)
#define LM3695_BL_STRING_MASK		BIT(3)
#define LM3695_BL_TWO_STRINGS		0
#define LM3695_BL_ONE_STRING		BIT(3)
#define LM3695_RAMP_DISABLE_MASK	BIT(1)
#define LM3695_BRT_LSB_MASK		GENMASK(2, 0)
#define LM3695_BRT_MSB_SHIFT		3
#define LM3695_CONFIG_MASK		(LM3695_BOOST_FREQ_SEL_MASK | \
					 LM3695_OVP_SEL_MASK | \
					 LM3695_BL_STRING_MASK | \
					 LM3695_RAMP_DISABLE_MASK)
struct lm3695_bl {
	struct device *dev;
	struct regmap *regmap;
	struct backlight_device *backlight;
	u8 config;
	u8 original_gp;
	bool disable_on_release;
	int refresh_limit;
};

static int lm3695_set_brightness(struct lm3695_bl *priv, int brightness)
{
	int ret;

	if (brightness < 0 || brightness > LM3695_MAX_BRIGHTNESS)
		return -EINVAL;
	ret = regmap_update_bits(priv->regmap, LM3695_REG_BRT_LSB,
				 LM3695_BRT_LSB_MASK,
				 brightness & LM3695_BRT_LSB_MASK);
	if (ret)
		return ret;
	return regmap_write(priv->regmap, LM3695_REG_BRT_MSB,
			    brightness >> 3);
}

static int lm3695_get_brightness(struct lm3695_bl *priv)
{
	unsigned int msb, lsb;
	int ret;

	ret = regmap_read(priv->regmap, LM3695_REG_BRT_MSB, &msb);
	if (ret)
		return ret;
	ret = regmap_read(priv->regmap, LM3695_REG_BRT_LSB, &lsb);
	if (ret)
		return ret;
	return (msb << 3) | (lsb & LM3695_BRT_LSB_MASK);
}

static int lm3695_bl_update_status(struct backlight_device *backlight)
{
	struct lm3695_bl *priv = bl_get_data(backlight);
	int requested = backlight->props.brightness;
	unsigned int brightness;
	unsigned int old, next;
	int ret;

	if (requested < 0 || requested > LM3695_MAX_BRIGHTNESS)
		return -EINVAL;
	brightness = backlight_is_blank(backlight) ? 0 :
		     min_t(int, requested, priv->refresh_limit);
	ret = regmap_read(priv->regmap, LM3695_REG_GP, &old);
	if (ret)
		return ret;
	next = (priv->config & ~LM3695_BL_EN_MASK) |
	       (brightness ? LM3695_BL_EN_MASK : 0);
	if (next != old) {
		ret = regmap_write(priv->regmap, LM3695_REG_GP, next);
		if (ret)
			return ret;
		usleep_range(600, 700);
	}
	return lm3695_set_brightness(priv, brightness);
}

static int lm3695_bl_set_refresh_limit(struct backlight_device *backlight,
				     int limit)
{
	struct lm3695_bl *priv = bl_get_data(backlight);

	if (limit < 0 || limit > LM3695_MAX_BRIGHTNESS)
		return -EINVAL;
	priv->refresh_limit = limit;
	return lm3695_bl_update_status(backlight);
}

static int lm3695_bl_get_brightness(struct backlight_device *backlight)
{
	return lm3695_get_brightness(bl_get_data(backlight));
}

static int lm3695_validate_strings(bool hvled1, bool hvled2, bool hvled3,
				   bool pwm_present, u32 pwm_period)
{
	if (hvled3 || (!hvled1 && !hvled2))
		return -EINVAL;
	if (pwm_present && pwm_period)
		return -EINVAL;
	return 0;
}

static int lm3695_validate_name(bool present, int read_status,
				const char *name)
{
	if (!present)
		return 0;
	if (read_status)
		return read_status;
	return name && *name ? 0 : -EINVAL;
}

static const struct backlight_ops lm3695_bl_ops = {
	.options = BL_CORE_SUSPENDRESUME,
	.update_status = lm3695_bl_update_status,
	.get_brightness = lm3695_bl_get_brightness,
	.set_refresh_limit = lm3695_bl_set_refresh_limit,
};

static void lm3695_disable(void *data)
{
	struct lm3695_bl *priv = data;
	unsigned int old;
	unsigned int next;
	int ret;

	if (!priv->disable_on_release)
		return;

	ret = regmap_read(priv->regmap, LM3695_REG_GP, &old);
	if (ret)
		goto report;

	next = priv->config & ~LM3695_BL_EN_MASK;
	if (next == old)
		return;

	ret = regmap_write(priv->regmap, LM3695_REG_GP, next);
	if (!ret)
		usleep_range(600, 700);
report:
	if (ret)
		dev_err(priv->dev, "failed to disable backlight: %d\n", ret);
}

static int lm3695_parse_config(struct device *dev, u8 *config, const char **name)
{
	struct fwnode_handle *panel;
	u32 pwm_period;
	int ret;

	if (device_get_child_node_count(dev) != 1)
		return -EINVAL;

	panel = device_get_next_child_node(dev, NULL);
	if (!panel)
		return -EINVAL;
	if (fwnode_get_child_node_count(panel)) {
		ret = -EINVAL;
		goto out;
	}

	{
		bool hvled1 = fwnode_property_read_bool(panel, "hvled1-used");
		bool hvled2 = fwnode_property_read_bool(panel, "hvled2-used");
		bool hvled3 = fwnode_property_present(panel, "hvled3-used");
		bool pwm_present = fwnode_property_present(panel, "pwm-period");

		pwm_period = 0;
		if (pwm_present) {
			ret = fwnode_property_read_u32(panel, "pwm-period",
							&pwm_period);
			if (ret)
				goto out;
		}
		ret = lm3695_validate_strings(hvled1, hvled2, hvled3,
					      pwm_present, pwm_period);
		if (ret)
			goto out;
	}

	*config = LM3695_BOOST_FREQ_SEL_MASK | LM3695_OVP_SEL_MASK |
		  LM3695_BRT_RW_MASK | LM3695_RAMP_DISABLE_MASK;
	if (fwnode_property_read_bool(panel, "hvled1-used") &&
	    fwnode_property_read_bool(panel, "hvled2-used"))
		*config |= LM3695_BL_TWO_STRINGS;
	else
		*config |= LM3695_BL_ONE_STRING;

	if (!fwnode_property_present(panel, "backlight-name")) {
		*name = "lcd-backlight";
	} else {
		ret = fwnode_property_read_string(panel, "backlight-name", name);
		ret = lm3695_validate_name(true, ret, ret ? NULL : *name);
		if (ret)
			goto out;
	}
	ret = 0;
out:
	fwnode_handle_put(panel);
	return ret;
}

static int lm3695_bl_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct ti_lmu *lmu;
	struct backlight_properties props = { 0 };
	struct lm3695_bl *priv;
	const char *name;
	unsigned int gp, msb, lsb;
	int brightness, ret;

	if (!dev->parent)
		return -ENODEV;
	lmu = dev_get_drvdata(dev->parent);
	if (!lmu || !lmu->regmap)
		return -ENODEV;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;
	priv->dev = dev;
	priv->refresh_limit = LM3695_MAX_BRIGHTNESS;
	priv->regmap = lmu->regmap;
	ret = lm3695_parse_config(dev, &priv->config, &name);
	if (ret)
		return dev_err_probe(dev, ret, "invalid backlight configuration\n");

	/* Retain the enable bit while initializing RW mode and channel fields. */
	ret = regmap_read(priv->regmap, LM3695_REG_GP, &gp);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read GP register\n");
	priv->original_gp = gp;
	ret = regmap_update_bits(priv->regmap, LM3695_REG_GP,
				 LM3695_BRT_RW_MASK, LM3695_BRT_RW_MASK);
	if (ret)
		goto restore_gp;
	ret = regmap_update_bits(priv->regmap, LM3695_REG_GP,
				 LM3695_CONFIG_MASK, priv->config);
	if (ret)
		goto restore_gp;

	ret = regmap_read(priv->regmap, LM3695_REG_BRT_MSB, &msb);
	if (ret)
		goto restore_gp;
	ret = regmap_read(priv->regmap, LM3695_REG_BRT_LSB, &lsb);
	if (ret)
		goto restore_gp;
	brightness = (msb << LM3695_BRT_MSB_SHIFT) |
		     (lsb & LM3695_BRT_LSB_MASK);
	ret = devm_add_action(dev, lm3695_disable, priv);
	if (ret)
		goto restore_gp;

	props.type = BACKLIGHT_PLATFORM;
	props.max_brightness = LM3695_MAX_BRIGHTNESS;
	props.brightness = brightness;
	props.power = gp & LM3695_BL_EN_MASK ?
		      BACKLIGHT_POWER_ON : BACKLIGHT_POWER_OFF;
	priv->backlight = devm_backlight_device_register(dev, name, dev, priv,
							 &lm3695_bl_ops, &props);
	if (IS_ERR(priv->backlight)) {
		ret = PTR_ERR(priv->backlight);
		goto restore_gp;
	}
	priv->disable_on_release = true;
	platform_set_drvdata(pdev, priv);
	return 0;

restore_gp:
	priv->disable_on_release = false;
	if (regmap_write(priv->regmap, LM3695_REG_GP, priv->original_gp))
		dev_err(dev, "failed to restore GP register after probe error\n");
	return dev_err_probe(dev, ret, "backlight probe failed\n");
}

static const struct of_device_id lm3695_bl_of_match[] = {
	{ .compatible = "ti,lm3695-backlight" },
	{ }
};
MODULE_DEVICE_TABLE(of, lm3695_bl_of_match);

static struct platform_driver lm3695_bl_driver = {
	.probe = lm3695_bl_probe,
	.driver = {
		.name = "lm3695-backlight-native",
		.of_match_table = lm3695_bl_of_match,
	},
};
module_platform_driver(lm3695_bl_driver);

MODULE_DESCRIPTION("TI LM3695 native backlight child driver");
MODULE_LICENSE("GPL");
