// SPDX-License-Identifier: GPL-2.0-only
/*
 * Regulator driver for the Will Semiconductor WL2866D camera PMIC.
 *
 * The WL2866D provides two digital (DVDD1/DVDD2, sourced from VIN1) and two
 * analog (AVDD1/AVDD2, sourced from VIN2) LDOs, intended to supply the camera
 * sensors of a phone. Everything is controlled over I2C.
 */

#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>

#define WL2866D_REG_CHIP_REV		0x00
#define WL2866D_REG_DISCHARGE		0x02
#define WL2866D_REG_DVDD1_VOUT		0x03
#define WL2866D_REG_DVDD2_VOUT		0x04
#define WL2866D_REG_AVDD1_VOUT		0x05
#define WL2866D_REG_AVDD2_VOUT		0x06
#define WL2866D_REG_DVDD_SEQ		0x0a
#define WL2866D_REG_AVDD_SEQ		0x0b
#define WL2866D_REG_ENABLE		0x0e
#define WL2866D_REG_SEQ_STATUS		0x0f

/*
 * The upper nibble of the enable register is a soft reset: writing 1011 to it
 * restores every register to its power-on value. Only ever touch this register
 * through regmap_update_bits() with one of the enable bits masked in.
 */
#define WL2866D_ENABLE_MASK(n)		BIT(n)

#define WL2866D_DVDD_MIN_UV		600000
#define WL2866D_DVDD_STEP_UV		6000
#define WL2866D_DVDD_N_VOLTAGES		201	/* 0x00..0xc8, up to 1.8V */

#define WL2866D_AVDD_MIN_UV		1200000
#define WL2866D_AVDD_STEP_UV		12500
#define WL2866D_AVDD_N_VOLTAGES		249	/* 0x00..0xf8, up to 4.3V */

static const struct regulator_ops wl2866d_regulator_ops = {
	.list_voltage = regulator_list_voltage_linear,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.enable = regulator_enable_regmap,
	.disable = regulator_disable_regmap,
	.is_enabled = regulator_is_enabled_regmap,
};

#define WL2866D_LDO(_id, _name, _supply, _vreg, _min, _step, _n)	\
	{								\
		.name		= (_name),				\
		.of_match	= of_match_ptr(_name),			\
		.regulators_node = of_match_ptr("regulators"),		\
		.supply_name	= (_supply),				\
		.id		= (_id),				\
		.type		= REGULATOR_VOLTAGE,			\
		.owner		= THIS_MODULE,				\
		.ops		= &wl2866d_regulator_ops,		\
		.min_uV		= (_min),				\
		.uV_step	= (_step),				\
		.n_voltages	= (_n),					\
		.vsel_reg	= (_vreg),				\
		.vsel_mask	= 0xff,					\
		.enable_reg	= WL2866D_REG_ENABLE,			\
		.enable_mask	= WL2866D_ENABLE_MASK(_id),		\
	}

/*
 * The enable bits in WL2866D_REG_ENABLE are, from bit 0 up: DVDD1, DVDD2,
 * AVDD1, AVDD2. The ids below match that order so enable_mask can be derived
 * from the id directly.
 */
enum wl2866d_regulator_id {
	WL2866D_DVDD1,
	WL2866D_DVDD2,
	WL2866D_AVDD1,
	WL2866D_AVDD2,
	WL2866D_NUM_REGULATORS,
};

static const struct regulator_desc wl2866d_regulators[WL2866D_NUM_REGULATORS] = {
	WL2866D_LDO(WL2866D_DVDD1, "dvdd1", "vin1", WL2866D_REG_DVDD1_VOUT,
		    WL2866D_DVDD_MIN_UV, WL2866D_DVDD_STEP_UV, WL2866D_DVDD_N_VOLTAGES),
	WL2866D_LDO(WL2866D_DVDD2, "dvdd2", "vin1", WL2866D_REG_DVDD2_VOUT,
		    WL2866D_DVDD_MIN_UV, WL2866D_DVDD_STEP_UV, WL2866D_DVDD_N_VOLTAGES),
	WL2866D_LDO(WL2866D_AVDD1, "avdd1", "vin2", WL2866D_REG_AVDD1_VOUT,
		    WL2866D_AVDD_MIN_UV, WL2866D_AVDD_STEP_UV, WL2866D_AVDD_N_VOLTAGES),
	WL2866D_LDO(WL2866D_AVDD2, "avdd2", "vin2", WL2866D_REG_AVDD2_VOUT,
		    WL2866D_AVDD_MIN_UV, WL2866D_AVDD_STEP_UV, WL2866D_AVDD_N_VOLTAGES),
};

static const struct regmap_config wl2866d_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = WL2866D_REG_SEQ_STATUS,
};

static int wl2866d_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct regulator_config config = { };
	struct gpio_desc *enable_gpio;
	struct regmap *regmap;
	unsigned int i;

	regmap = devm_regmap_init_i2c(client, &wl2866d_regmap_config);
	if (IS_ERR(regmap))
		return dev_err_probe(dev, PTR_ERR(regmap),
				     "failed to init regmap\n");

	enable_gpio = devm_gpiod_get_optional(dev, "enable", GPIOD_OUT_HIGH);
	if (IS_ERR(enable_gpio))
		return dev_err_probe(dev, PTR_ERR(enable_gpio),
				     "failed to get enable gpio\n");

	config.dev = dev;
	config.regmap = regmap;

	for (i = 0; i < WL2866D_NUM_REGULATORS; i++) {
		struct regulator_dev *rdev;

		rdev = devm_regulator_register(dev, &wl2866d_regulators[i],
					       &config);
		if (IS_ERR(rdev))
			return dev_err_probe(dev, PTR_ERR(rdev),
					     "failed to register %s\n",
					     wl2866d_regulators[i].name);
	}

	return 0;
}

static const struct of_device_id wl2866d_of_match[] = {
	{ .compatible = "willsemi,wl2866d" },
	{ }
};
MODULE_DEVICE_TABLE(of, wl2866d_of_match);

static const struct i2c_device_id wl2866d_i2c_id[] = {
	{ "wl2866d" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, wl2866d_i2c_id);

static struct i2c_driver wl2866d_driver = {
	.driver = {
		.name = "wl2866d-regulator",
		.of_match_table = wl2866d_of_match,
	},
	.probe = wl2866d_probe,
	.id_table = wl2866d_i2c_id,
};
module_i2c_driver(wl2866d_driver);

MODULE_DESCRIPTION("Will Semiconductor WL2866D camera PMIC regulator driver");
MODULE_LICENSE("GPL");
