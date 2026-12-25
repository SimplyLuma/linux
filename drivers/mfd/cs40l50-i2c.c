// SPDX-License-Identifier: GPL-2.0
/*
 * CS40L50 Advanced Haptic Driver with waveform memory,
 * integrated DSP, and closed-loop algorithms
 *
 * Copyright 2024 Cirrus Logic, Inc.
 *
 * Author: James Ogletree <james.ogletree@cirrus.com>
 */

#include <linux/i2c.h>
#include <linux/mfd/cs40l50.h>

/*
 * cs_dsp writes firmware regions of up to 20 KiB in one raw write; the Exynos
 * HSI2C times these out. Keep each message (4-byte address + data) within a
 * 64-byte controller FIFO. regmap-i2c takes transfer limits from adapter
 * quirks only, so use a small bus that sets them.
 */
#define CS40L50_I2C_MAX_RAW	56

static int cs40l50_i2c_write(void *context, const void *data, size_t count)
{
	struct i2c_client *i2c = to_i2c_client(context);
	int ret;

	ret = i2c_master_send(i2c, data, count);
	if (ret == count)
		return 0;

	return ret < 0 ? ret : -EIO;
}

static int cs40l50_i2c_read(void *context, const void *reg, size_t reg_size,
			    void *val, size_t val_size)
{
	struct i2c_client *i2c = to_i2c_client(context);
	struct i2c_msg xfer[2] = {
		{ .addr = i2c->addr, .len = reg_size, .buf = (u8 *)reg },
		{ .addr = i2c->addr, .flags = I2C_M_RD, .len = val_size, .buf = val },
	};
	int ret;

	ret = i2c_transfer(i2c->adapter, xfer, ARRAY_SIZE(xfer));
	if (ret == ARRAY_SIZE(xfer))
		return 0;

	return ret < 0 ? ret : -EIO;
}

static const struct regmap_bus cs40l50_i2c_bus = {
	.write = cs40l50_i2c_write,
	.read = cs40l50_i2c_read,
	.max_raw_read = CS40L50_I2C_MAX_RAW,
	.max_raw_write = CS40L50_I2C_MAX_RAW,
};

static int cs40l50_i2c_probe(struct i2c_client *i2c)
{
	struct cs40l50 *cs40l50;

	cs40l50 = devm_kzalloc(&i2c->dev, sizeof(*cs40l50), GFP_KERNEL);
	if (!cs40l50)
		return -ENOMEM;

	i2c_set_clientdata(i2c, cs40l50);

	cs40l50->dev = &i2c->dev;
	cs40l50->irq = i2c->irq;

	cs40l50->regmap = devm_regmap_init(&i2c->dev, &cs40l50_i2c_bus, &i2c->dev,
					   &cs40l50_regmap);
	if (IS_ERR(cs40l50->regmap))
		return dev_err_probe(cs40l50->dev, PTR_ERR(cs40l50->regmap),
				     "Failed to initialize register map\n");

	return cs40l50_probe(cs40l50);
}

static void cs40l50_i2c_remove(struct i2c_client *i2c)
{
	struct cs40l50 *cs40l50 = i2c_get_clientdata(i2c);

	cs40l50_remove(cs40l50);
}

static const struct i2c_device_id cs40l50_id_i2c[] = {
	{ "cs40l50" },
	{}
};
MODULE_DEVICE_TABLE(i2c, cs40l50_id_i2c);

static const struct of_device_id cs40l50_of_match[] = {
	{ .compatible = "cirrus,cs40l50" },
	{ .compatible = "cirrus,cs40l26a", .data = (void *)CS40L26 },
	{}
};
MODULE_DEVICE_TABLE(of, cs40l50_of_match);

static struct i2c_driver cs40l50_i2c_driver = {
	.driver = {
		.name = "cs40l50",
		.of_match_table = cs40l50_of_match,
		.pm = pm_ptr(&cs40l50_pm_ops),
	},
	.id_table = cs40l50_id_i2c,
	.probe = cs40l50_i2c_probe,
	.remove = cs40l50_i2c_remove,
};
module_i2c_driver(cs40l50_i2c_driver);

MODULE_DESCRIPTION("CS40L50 I2C Driver");
MODULE_AUTHOR("James Ogletree, Cirrus Logic Inc. <james.ogletree@cirrus.com>");
MODULE_LICENSE("GPL");
