/*
 * @file bd71827.c  --  RoHM BD71827 mfd driver
 * 
 *  This program is free software; you can redistribute it and/or modify it
 *  under  the terms of the GNU General  Public License as published by the
 *  Free Software Foundation;  either version 2 of the License, or (at your
 *  option) any later version.
 *
 * @author: cpham2403@gmail.com
 * Copyright 2016.
 */
/* #define DEBUG */
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/init.h>
#include <linux/slab.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/gpio/consumer.h>
#include <linux/regmap.h>
#include <linux/of_device.h>
#include <linux/mfd/core.h>
#include <linux/mfd/bd71827.h>
#include <linux/delay.h>

static int bd71827_capture_reset_reason(struct bd71827 *mfd)
{
	int ret;
	u16 reason = 0;
	int r;
	unsigned long addr;
	u8 events_recorder[TOTAL_IRQ_STATUS_REGS+2];

	int i;

	/* read and clean the software reset flag register */
	r = bd71827_reg_read(mfd, BD71827_REG_RESERVE_0);
	if (r < 0)
		return r;
	ret = bd71827_reg_write(mfd, BD71827_REG_RESERVE_0, 0x00);
	if (ret)
		return ret;


	if (r == BD71827_RESET_MARKER_SOFTWARE) {
		reason |= BIT(RR_SOFTWARE_RESTART);	/* software reset */
		dev_dbg(mfd->dev, "The last system restart was initiated by software !!!!!\n");
	} else if (r == BD71827_RESET_MARKER_POWER_OFF) {
		reason |= BIT(RR_POWER_OFF);		/* power off */
		dev_dbg(mfd->dev, "The system was powered off !!!!!\n");
	} else if (r == BD71827_RESET_MARKER_HIBERNATION) {
		reason |= BIT(RR_HIBERNATION);		/* hibernation */
		dev_dbg(mfd->dev, "The system was in hibernation !!!!!\n");
	}

	/* record and clear all INT_STAT */
	/* bd71827 has another interrupt stat 13 */
	for (i = 0; i <= TOTAL_IRQ_STATUS_REGS+1; i++) {
		if (i == TOTAL_IRQ_STATUS_REGS+1)
			addr = BD71827_REG_INT_STAT_13;
		else
			addr = BD71827_REG_INT_STAT + i;
		r = bd71827_reg_read(mfd, addr);
		if (r < 0)
			return r;
		events_recorder[i] = r;
		ret = bd71827_reg_write(mfd, addr, events_recorder[i]);
		if (ret)
			return ret;
		dev_notice(mfd->dev, "BD71827_REG_INT_STAT_%02d=0x%02X ", i, events_recorder[i]);
	}

	if ((events_recorder[3] & BIT(6)) && (!(reason & BIT(RR_SOFTWARE_RESTART))))
		reason |= BIT(RR_WATCHDOG_RST);		/* watchdog reset */

	if (events_recorder[3] & BIT(2))
		reason |= BIT(RR_PWRON_LONGPRESS);	/* power button long press reset */

	if (events_recorder[4] & BIT(3))
		reason |= BIT(RR_LOW_BAT_SHUTDOWN);	/* battery low voltage reset */

	if (events_recorder[11] & BIT(3))
		reason |= BIT(RR_THERMAL_SHUTDOWN); 	/* battery temperature high reset */

	mfd->reset_reason = reason;
	bd71827_log_reset_reason(mfd);
	return ret;
}

/** @brief bd71827 irq resource */
static const struct resource rtc_resources[] = {
	{
		.start  = BD71827_IRQ_ALARM_12,
		.end    = BD71827_IRQ_ALARM_12,
		.flags  = IORESOURCE_IRQ,
	}
};

static const struct resource power_resources[] = {
	// irq# 0
	{
		.start	= BD71827_IRQ_DCIN_03,
		.end	= BD71827_IRQ_DCIN_03,
		.flags	= IORESOURCE_IRQ,
	},
	// irq# 1
	{
		.start	= BD71827_IRQ_BAT_MON_08,
		.end	= BD71827_IRQ_BAT_MON_08,
		.flags	= IORESOURCE_IRQ,
	},
	// irq# 2
	{
		.start	= BD71827_IRQ_TEMPERATURE_11,
		.end	= BD71827_IRQ_TEMPERATURE_11,
		.flags	= IORESOURCE_IRQ,
	},
	// irq# 3
	{
		.start	= BD71827_IRQ_VSYS_04,
		.end	= BD71827_IRQ_VSYS_04,
		.flags	= IORESOURCE_IRQ,
	}
};

/** @brief bd71827 multi function cells */
static int bd71827_prepare_power_node(struct device *dev)
{
	struct device_node *node;
	int ret;

	node = of_get_compatible_child(dev->of_node, "rohm,bd71827-power");
	if (!node)
		return -ENODEV;
	/* Child recreation must restore edges consumed by its previous bind. */
	ret = fwnode_call_int_op(of_fwnode_handle(node), add_links);
	of_node_put(node);
	return ret;
}

static const struct mfd_cell bd71827_mfd_cells[] = {
	{
		.name = "bd71827-pmic",
	},
	{
		.name = "bd71827-power",
		.of_compatible = "rohm,bd71827-power",
		.num_resources = ARRAY_SIZE(power_resources),
		.resources = &power_resources[0],
	},
	{
		.name = "bd71827-gpo",
	},
	{
		.name = "bd71827-rtc",
		.num_resources = ARRAY_SIZE(rtc_resources),
		.resources = &rtc_resources[0],
	},
	{
		.name = "bd71827-led",
	},
};

/** @brief bd71827 irqs */
static const struct regmap_irq bd71827_irqs[] = {
	[BD71827_IRQ_BUCK_01] = {
		.mask = BD71827_INT_EN_01_BUCKAST_MASK,
		.reg_offset = 1,
	},
	[BD71827_IRQ_DCIN_02] = {
		.mask = BD71827_INT_EN_02_DCINAST_MASK,
		.reg_offset = 2,
	},
	[BD71827_IRQ_DCIN_03] = {
		.mask = BD71827_INT_EN_03_DCINAST_MASK,
		.reg_offset = 3,
	},
	[BD71827_IRQ_VSYS_04] = {
		.mask = BD71827_INT_EN_04_VSYSAST_MASK,
		.reg_offset = 4,
	},
	[BD71827_IRQ_CHARGE_05] = {
		.mask = BD71827_INT_EN_05_CHGAST_MASK,
		.reg_offset = 5,
	},
	[BD71827_IRQ_BAT_06] = {
		.mask = BD71827_INT_EN_06_BATAST_MASK,
		.reg_offset = 6,
	},
	[BD71827_IRQ_BAT_MON_07] = {
		.mask = BD71827_INT_EN_07_BMONAST_MASK,
		.reg_offset = 7,
	},
	[BD71827_IRQ_BAT_MON_08] = {
		.mask = BD71827_INT_EN_08_BMONAST_MASK,
		.reg_offset = 8,
	},
	[BD71827_IRQ_BAT_MON_09] = {
		.mask = BD71827_INT_EN_09_BMONAST_MASK,
		.reg_offset = 9,
	},
	[BD71827_IRQ_BAT_MON_10] = {
		.mask = BD71827_INT_EN_10_BMONAST_MASK,
		.reg_offset = 10,
	},
	[BD71827_IRQ_TEMPERATURE_11] = {
		.mask = BD71827_INT_EN_11_TMPAST_MASK,
		.reg_offset = 11,
	},
	[BD71827_IRQ_ALARM_12] = {
		.mask = BD71827_INT_EN_12_ALMAST_MASK,
		.reg_offset = 12,
	},
};

/** @brief bd71827 irq chip definition */
static const struct regmap_irq_chip bd71827_irq_chip = {
	.name = "bd71827",
	.irqs = bd71827_irqs,
	.num_irqs = ARRAY_SIZE(bd71827_irqs),
	.num_regs = 13,
	.irq_reg_stride = 1,
	.status_base = BD71827_REG_INT_STAT,
	.unmask_base = BD71827_REG_INT_EN_01 - 1,
	// .ack_base = BD71827_REG_INT_STAT_00,
};

/** @brief bd71827 irq initialize
 *  @param bd71827 bd71827 device to init
 *  @param bdinfo platform init data
 *  @retval 0 probe success
 *  @retval negative error number
 */
static int bd71827_irq_init(struct bd71827 *bd71827,
			    const struct bd71827_board *bdinfo)
{
	struct gpio_desc *intb;
	int irq;
	int ret = 0;

	if (!bdinfo) {
		dev_warn(bd71827->dev, "No interrupt support, no pdata\n");
		return -EINVAL;
	}

	/* read and clear INT_STAT before requesting irq */
	ret = bd71827_capture_reset_reason(bd71827);
	if (unlikely(ret)) {
		dev_err(bd71827->dev, "failed to clear INT_STAT [%d]\n", ret);
		return ret;
	}

	/* XXX: INT_13 is not handled in kernel driver, so keep it disabled */
	ret = bd71827_reg_write(bd71827, BD71827_REG_INT_EN_13, 0x0);
	if (unlikely(ret)) {
		dev_err(bd71827->dev, "failed to diable INT_13 [%d]\n", ret);
		return ret;
	}

	/* The modern DT binding uses the gpio_intr-gpios descriptor property. */
	intb = devm_gpiod_get(bd71827->dev, "gpio_intr", GPIOD_IN);
	if (IS_ERR(intb)) {
		ret = PTR_ERR(intb);
		dev_err(bd71827->dev, "failed to request INTB GPIO [%d]\n", ret);
		return ret;
	}

	irq = gpiod_to_irq(intb);
	if (irq < 0)
		return irq;

	bd71827->chip_irq = irq;
	dev_info(bd71827->dev, "chip_irq=%d \n", bd71827->chip_irq);
	ret = devm_regmap_add_irq_chip(bd71827->dev, bd71827->regmap,
				       bd71827->chip_irq,
				       IRQF_ONESHOT | IRQF_TRIGGER_LOW,
				       bdinfo->irq_base, &bd71827_irq_chip,
				       &bd71827->irq_data);
	if (ret < 0) {
		dev_err(bd71827->dev, "Failed to add irq_chip: %d\n", ret);
		return ret;
	}
	/* Configure wakeup capable */
	device_set_wakeup_capable(bd71827->dev, 1);
	device_set_wakeup_enable(bd71827->dev , 1);
	return ret;
}

/** @brief bd71827 irq initialize
 *  @param bd71827 bd71827 device to init
 *  @retval 0 probe success
 *  @retval negative error number
 */
/** @brief check whether volatile register 
 *  @param dev kernel device pointer
 *  @param reg register index
 */
static bool is_volatile_reg(struct device *dev, unsigned int reg)
{
	// struct bd71827 *bd71827 = dev_get_drvdata(dev);

	/*
	 * Caching all regulator registers.
	 */
	return true;
}

/** @brief regmap configures */
static const struct regmap_config bd71827_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.volatile_reg = is_volatile_reg,
	.max_register = BD71827_MAX_REGISTER - 1,
	.cache_type = REGCACHE_RBTREE,
};

static void bd71827_clear_clientdata(void *data)
{
	i2c_set_clientdata(data, NULL);
}

#if defined(BD71827_NONE_DTB)
static struct bd71827_board *bd71827_parse_fix_table(struct i2c_client *client,
						int *chip_id)
{
	struct bd71827_board *board_info;

	*chip_id  = 0;

	board_info = devm_kzalloc(&client->dev, sizeof(*board_info),
			GFP_KERNEL);
	if (!board_info) {
		dev_err(&client->dev, "Failed to allocate pdata\n");
		return ERR_PTR(-ENOMEM);
	}

	board_info->irq_base = -1;

	return board_info;

}
#else /* BD71827_NONE_DTB */
#ifdef CONFIG_OF
static const struct of_device_id bd71827_of_match[] = {
	{ .compatible = "rohm,bd71827", .data = (void *)0},
	{ },
};
MODULE_DEVICE_TABLE(of, bd71827_of_match);


/** @brief parse device tree data of bd71827
 *  @param client client object provided by system
 *  @param chip_id return chip id back to caller
 *  @return board initialize data
 */
static struct bd71827_board *bd71827_parse_dt(struct i2c_client *client,
						int *chip_id)
{
	struct device_node *np = client->dev.of_node;
	struct bd71827_board *board_info;
	unsigned int prop;
	const struct of_device_id *match;
	int r;

	match = of_match_device(bd71827_of_match, &client->dev);
	if (!match) {
		dev_err(&client->dev, "Failed to find matching dt id\n");
		return ERR_PTR(-ENODEV);
	}

	*chip_id  = (int)match->data;

	board_info = devm_kzalloc(&client->dev, sizeof(*board_info),
			GFP_KERNEL);
	if (!board_info) {
		dev_err(&client->dev, "Failed to allocate pdata\n");
		return ERR_PTR(-ENOMEM);
	}

	r = of_property_read_u32(np, "irq_base", &prop);
	if (!r) {
		board_info->irq_base = prop;
	} else {
		board_info->irq_base = -1;
	}

	return board_info;

}
#else
static inline
struct bd71827_board *bd71827_parse_dt(struct i2c_client *client,
					 int *chip_id)
{
	return ERR_PTR(-ENODEV);
}
#endif
#endif /* BD71827_NONE_DTB */

/** @brief probe bd71827 device
 *  @param i2c client object provided by system
 *  @param id chip id
 *  @retval 0 probe success
 *  @retval negative error number
 */
/* Interrupt enables saved across sleep: only the power key may wake the SoC. */
#define BD71827_WAKE_ENABLES 12

struct bd71827_private {
	struct bd71827 chip;
	u8 enables[BD71827_WAKE_ENABLES];
	bool enables_saved;
	bool irq_wake_owned;
	bool off_sequence_restore_pending;
	int pm_fault;
};

static int bd71827_i2c_probe(struct i2c_client *i2c)
{
	struct bd71827_private *priv;
	struct bd71827 *bd71827;
	struct bd71827_board *pmic_plat_data;
	struct bd71827_board *of_pmic_plat_data = NULL;
	const struct i2c_device_id *id = i2c_client_get_device_id(i2c);
	int chip_id = id ? id->driver_data : 0;
	int ret = 0;

	pmic_plat_data = dev_get_platdata(&i2c->dev);

#if defined(BD71827_NONE_DTB)
	if (!pmic_plat_data) {
		pmic_plat_data = bd71827_parse_fix_table(i2c, &chip_id);
		of_pmic_plat_data = pmic_plat_data;
	}
#else
	if (!pmic_plat_data && i2c->dev.of_node) {
		pmic_plat_data = bd71827_parse_dt(i2c, &chip_id);
		if (IS_ERR(pmic_plat_data))
			return PTR_ERR(pmic_plat_data);
		of_pmic_plat_data = pmic_plat_data;
	}
#endif
	if (!pmic_plat_data)
		return -EINVAL;

	priv = devm_kzalloc(&i2c->dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;
	bd71827 = &priv->chip;

	bd71827->of_plat_data = of_pmic_plat_data;
	i2c_set_clientdata(i2c, bd71827);
	bd71827->dev = &i2c->dev;
	bd71827->i2c_client = i2c;
	bd71827->id = chip_id;
	mutex_init(&bd71827->io_mutex);
	ret = devm_add_action_or_reset(&i2c->dev, bd71827_clear_clientdata, i2c);
	if (ret)
		return ret;

	bd71827->regmap = devm_regmap_init_i2c(i2c, &bd71827_regmap_config);
	if (IS_ERR(bd71827->regmap)) {
		ret = PTR_ERR(bd71827->regmap);
		dev_err(&i2c->dev, "regmap initialization failed: %d\n", ret);
		return ret;
	}

	ret = bd71827_reg_read(bd71827, BD71827_REG_DEVICE);
	if(ret < 0) {
		dev_err(bd71827->dev, "%s(): Read BD71827_REG_DEVICE failed!\n", __func__);
		return ret;
	}
	dev_info(bd71827->dev, "Device ID=0x%X\n", ret);

	if (of_pmic_plat_data) {
		ret = bd71827_irq_init(bd71827, of_pmic_plat_data);
		if (ret)
			return ret;
	}

	ret = bd71827_prepare_power_node(bd71827->dev);
	if (ret)
		return ret;

	return devm_mfd_add_devices(bd71827->dev, PLATFORM_DEVID_AUTO,
				    bd71827_mfd_cells,
				    ARRAY_SIZE(bd71827_mfd_cells),
				    NULL, 0,
				    regmap_irq_get_domain(bd71827->irq_data));
}

#ifdef CONFIG_PM_SLEEP

/*
 * This function will be used to perform the workarounds suggested by ROHM
 * to be able to suspend and resume the SOC. The suggested sequence
 * requires 5+ I2C writes and must be conducted under PMIC test mode.
 * The sequence goes like this:
 * - Enter the PMIC test mode
 * - workaround 1: adjust the power sequence register
 * - workaround X...: if more
 * - (IMPORTANT) Exit test mode and back to PMIC normal mode.
 * During the duration of this process, all other I2C registers access
 * are invalid hence we need to do this "atomically".
 */
static int bd71827_suspend_resume_testmode_workaround(struct bd71827 *bd71827, int suspend)
{
	struct bd71827_private *priv = container_of(bd71827, struct bd71827_private, chip);
	struct i2c_client *client = bd71827->i2c_client;
	int ret, exit_ret;

	if (unlikely(!client))
		return -EINVAL;
#ifdef CONFIG_FALCON
	extern int in_falcon(void);
	if (in_falcon())
		return priv->off_sequence_restore_pending ? -EBUSY : 0;
#endif
	i2c_lock_bus(client->adapter, I2C_LOCK_ROOT_ADAPTER);
	ret = bd71827_enter_test_mode(client);
	if (!ret) {
		/* A failed transfer can still have changed the target register. */
		if (suspend)
			priv->off_sequence_restore_pending = true;
		ret = bd71827_write_i2c_reg(client, BD71827_TEST_REG_POWER_SEQ_REG,
				suspend ? BD71827_TEST_REG_DISABLE_OFF_SEQUENCE :
				BD71827_TEST_REG_ENABLE_OFF_SEQUENCE);
	}
	/* Entry failure can leave the PMIC in test mode. */
	exit_ret = bd71827_exit_test_mode(client);
	if (exit_ret)
		priv->pm_fault = exit_ret;
	i2c_unlock_bus(client->adapter, I2C_LOCK_ROOT_ADAPTER);
	if (ret)
		dev_err(bd71827->dev, "PM %s sequence failed: %d\n",
			suspend ? "suspend" : "resume", ret);
	if (exit_ret)
		dev_err(bd71827->dev, "PM test-mode exit failed: %d\n", exit_ret);
	if (!ret)
		ret = exit_ret;
	if (!ret) {
		if (!suspend)
			priv->off_sequence_restore_pending = false;
		udelay(2000);
	}
	return ret;
}

/*
 * DCIN_03 carries both the power key and the charger monitor. Leaving the
 * monitor, battery, voltage and temperature sources enabled wakes the SoC at
 * once, because entering sleep itself changes the USB charge current.
 */
static int bd71827_wake_mask(struct bd71827 *bd71827, bool sleeping)
{
	struct bd71827_private *priv = container_of(bd71827, struct bd71827_private, chip);
	int i, ret = 0, value;

	if (sleeping) {
		for (i = 0; i < BD71827_WAKE_ENABLES; i++) {
			value = bd71827_reg_read(bd71827, BD71827_REG_INT_EN_01 + i);
			if (value < 0)
				return value;
			priv->enables[i] = value;
		}
		priv->enables_saved = true;
		for (i = 0; i < BD71827_WAKE_ENABLES && !ret; i++)
			ret = bd71827_reg_write(bd71827, BD71827_REG_INT_EN_01 + i,
				BD71827_REG_INT_EN_01 + i == BD71827_REG_INT_EN_03 ?
				priv->enables[i] & (POWERON_PRESS | POWERON_SHORT |
						    POWERON_MID | POWERON_LONG) : 0);
		/* Clear a charger event that is already pending. */
		if (!ret)
			ret = bd71827_reg_write(bd71827, BD71827_REG_INT_STAT_03,
						DCIN_MON_DET | DCIN_MON_RES);
		return ret;
	}
	if (!priv->enables_saved)
		return 0;
	for (i = 0; i < BD71827_WAKE_ENABLES && !ret; i++)
		ret = bd71827_reg_write(bd71827, BD71827_REG_INT_EN_01 + i, priv->enables[i]);
	if (!ret)
		priv->enables_saved = false;
	return ret;
}

static int bd71827_i2c_suspend_late(struct device *dev)
{
	struct bd71827 *bd71827 = dev_get_drvdata(dev);
	struct bd71827_private *priv;
	int ret, rollback;

	if (!bd71827)
		return -EINVAL;
	priv = container_of(bd71827, struct bd71827_private, chip);
	if (priv->pm_fault || priv->irq_wake_owned || priv->off_sequence_restore_pending)
		return -EBUSY;
	ret = bd71827_wake_mask(bd71827, true);
	if (ret)
		dev_err(dev, "PM wake mask failed: %d\n", ret);
	if (!ret)
		ret = bd71827_suspend_resume_testmode_workaround(bd71827, 1);
	if (!ret) {
		ret = enable_irq_wake(bd71827->chip_irq);
		if (!ret) {
			priv->irq_wake_owned = true;
			return 0;
		}
		dev_err(dev, "PM wake enable failed: %d\n", ret);
	}
	/* PM core does not resume a device whose late suspend failed. */
	if (bd71827_wake_mask(bd71827, false))
		dev_err(dev, "PM wake mask restore failed\n");
	if (priv->off_sequence_restore_pending && !priv->pm_fault) {
		rollback = bd71827_suspend_resume_testmode_workaround(bd71827, 0);
		if (rollback) {
			priv->pm_fault = rollback;
			dev_err(dev, "PM suspend rollback failed: %d\n", rollback);
		}
	}
	return ret;
}

static int bd71827_i2c_resume_early(struct device *dev)
{
	struct bd71827 *bd71827 = dev_get_drvdata(dev);
	struct bd71827_private *priv;
	int ret, disable_ret;

	if (!bd71827)
		return -EINVAL;
	priv = container_of(bd71827, struct bd71827_private, chip);
	ret = priv->pm_fault;
	if (priv->off_sequence_restore_pending && !priv->pm_fault) {
		ret = bd71827_suspend_resume_testmode_workaround(bd71827, 0);
		if (ret) {
			priv->pm_fault = ret;
			dev_err(dev, "PM resume restoration failed: %d\n", ret);
		}
	}
	disable_ret = bd71827_wake_mask(bd71827, false);
	if (disable_ret) {
		dev_err(dev, "PM wake mask restore failed: %d\n", disable_ret);
		if (!ret)
			ret = disable_ret;
	}
	if (priv->irq_wake_owned) {
		disable_ret = disable_irq_wake(bd71827->chip_irq);
		if (!disable_ret)
			priv->irq_wake_owned = false;
		else {
			if (!priv->pm_fault)
				priv->pm_fault = disable_ret;
			dev_err(dev, "PM wake disable failed: %d\n", disable_ret);
		}
		if (!ret)
			ret = disable_ret;
	}
	return ret;
}
#endif
//static SIMPLE_DEV_PM_OPS(bd71827_i2c_pm_ops, bd71827_i2c_suspend, bd71827_i2c_resume);
#ifdef CONFIG_PM_SLEEP
static const struct dev_pm_ops bd71827_i2c_pm_ops = {
        .suspend_late = bd71827_i2c_suspend_late,
        .resume_early = bd71827_i2c_resume_early,
};
#endif
static const struct i2c_device_id bd71827_i2c_id[] = {
	{ "bd71827", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, bd71827_i2c_id);

static struct i2c_driver bd71827_i2c_driver = {
	.driver = {
		.name = "bd71827",
		.owner = THIS_MODULE,
#ifdef CONFIG_PM_SLEEP
		.pm = &bd71827_i2c_pm_ops,
#endif
#if !defined(BD71827_NONE_DTB)
		.of_match_table = of_match_ptr(bd71827_of_match),
#endif
	},
	.probe = bd71827_i2c_probe,
	.id_table = bd71827_i2c_id,
};

static int __init bd71827_i2c_init(void)
{
	return i2c_add_driver(&bd71827_i2c_driver);
}
/* init early so consumer devices can complete system boot */
subsys_initcall(bd71827_i2c_init);

static void __exit bd71827_i2c_exit(void)
{
	i2c_del_driver(&bd71827_i2c_driver);
}
module_exit(bd71827_i2c_exit);

MODULE_AUTHOR("Cong Pham <cpham2403@gmail.com>");
MODULE_DESCRIPTION("BD71827 chip multi-function driver");
MODULE_LICENSE("GPL");
