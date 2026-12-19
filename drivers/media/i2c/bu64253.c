// SPDX-License-Identifier: GPL-2.0
/*
 * ROHM BU64253GWZ voice-coil motor driver for camera autofocus.
 *
 * Recreated after the original patched source was lost. The hardware
 * interface was recovered by disassembling the deployed bu64253.ko
 * (7.3.3-sm7125):
 *  - V4L2_CID_FOCUS_ABSOLUTE: 0..1023, step 1, default 512
 *  - position transfer: 2-byte i2c payload, no register address:
 *      byte0 = 0xC0 | ((pos >> 8) & 0x3), byte1 = pos & 0xff
 *  - vio + vdd bulk supplies, enabled at runtime resume, position
 *    re-applied ~100us after power-up
 *  - runtime suspend parks the lens: ramp position down in steps of
 *    64 with ~1ms delay, park at 0, then disable supplies
 *
 * The 0xC0 position encoding is also present in Sony's public
 * cam_actuator_core.c; that source does not contain this board-specific
 * supply, settling, or park sequence:
 * https://github.com/sonyxperiadev/kernel-techpack-camera/blob/acad3e1b7ab2a568ee03c2c6163c5c213bec2c71/drivers/cam_sensor_module/cam_actuator/cam_actuator_core.c
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mod_devicetable.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>

#include <media/v4l2-ctrls.h>
#include <media/v4l2-subdev.h>

struct bu64253 {
	struct v4l2_subdev sd;
	struct v4l2_ctrl_handler ctrls;
	struct regulator_bulk_data supplies[2];
	bool powered;
	u32 pos;
};

static inline struct bu64253 *sd_to_bu64253(struct v4l2_subdev *sd)
{
	return container_of(sd, struct bu64253, sd);
}

static int bu64253_i2c_write(struct bu64253 *bu, u32 pos)
{
	struct i2c_client *client = v4l2_get_subdevdata(&bu->sd);
	u8 data[2];
	int ret;

	data[0] = 0xC0 | ((pos >> 8) & 0x3);
	data[1] = pos & 0xFF;

	ret = i2c_master_send(client, data, 2);
	if (ret < 0)
		return ret;
	if (ret != 2)
		return -EIO;

	return 0;
}

static int bu64253_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct bu64253 *bu = container_of(ctrl->handler, struct bu64253, ctrls);

	if (ctrl->id != V4L2_CID_FOCUS_ABSOLUTE)
		return -EINVAL;

	bu->pos = ctrl->val;

	if (!bu->powered)
		return 0;

	return bu64253_i2c_write(bu, bu->pos);
}

static const struct v4l2_ctrl_ops bu64253_ctrl_ops = {
	.s_ctrl = bu64253_set_ctrl,
};

static int bu64253_open(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	return pm_runtime_resume_and_get(sd->dev);
}

static int bu64253_close(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	pm_runtime_put_sync(sd->dev);

	return 0;
}

static const struct v4l2_subdev_internal_ops bu64253_int_ops = {
	.open = bu64253_open,
	.close = bu64253_close,
};

static const struct v4l2_subdev_ops bu64253_ops = {
};

static int bu64253_runtime_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct bu64253 *bu = sd_to_bu64253(sd);
	int ret;

	ret = regulator_bulk_enable(2, bu->supplies);
	if (ret)
		return ret;

	/* Power-up settling time before the first DAC write. */
	usleep_range(100, 110);

	ret = bu64253_i2c_write(bu, bu->pos);
	if (ret) {
		regulator_bulk_disable(2, bu->supplies);
		return ret;
	}

	bu->powered = true;

	return 0;
}

static int bu64253_runtime_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct bu64253 *bu = sd_to_bu64253(sd);
	int pos;

	if (!bu->powered)
		return 0;

	/* Ramp the lens down gently to the park position. */
	for (pos = bu->pos & ~0x3F; pos > 0; pos -= 0x40) {
		bu64253_i2c_write(bu, pos);
		usleep_range(1000, 1010);
	}
	bu64253_i2c_write(bu, 0);

	regulator_bulk_disable(2, bu->supplies);
	bu->powered = false;

	return 0;
}

static const struct dev_pm_ops bu64253_pm_ops = {
	SET_RUNTIME_PM_OPS(bu64253_runtime_suspend,
			   bu64253_runtime_resume, NULL)
};

static int bu64253_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct bu64253 *bu;
	int ret;

	bu = devm_kzalloc(dev, sizeof(*bu), GFP_KERNEL);
	if (!bu)
		return -ENOMEM;

	bu->pos = 512;
	bu->supplies[0].supply = "vio";
	bu->supplies[1].supply = "vdd";
	ret = devm_regulator_bulk_get(dev, 2, bu->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get regulators");

	v4l2_ctrl_handler_init(&bu->ctrls, 1);
	v4l2_ctrl_new_std(&bu->ctrls, &bu64253_ctrl_ops,
			 V4L2_CID_FOCUS_ABSOLUTE, 0, 1023, 1, 512);
	bu->sd.ctrl_handler = &bu->ctrls;
	if (bu->ctrls.error) {
		ret = bu->ctrls.error;
		goto free_ctrls;
	}

	v4l2_i2c_subdev_init(&bu->sd, client, &bu64253_ops);
	bu->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	bu->sd.entity.function = MEDIA_ENT_F_LENS;
	bu->sd.internal_ops = &bu64253_int_ops;

	pm_runtime_enable(dev);

	ret = v4l2_async_register_subdev(&bu->sd);
	if (ret < 0)
		goto disable_pm;

	return 0;

disable_pm:
	pm_runtime_disable(dev);
free_ctrls:
	v4l2_ctrl_handler_free(&bu->ctrls);

	return ret;
}

static void bu64253_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct bu64253 *bu = sd_to_bu64253(sd);

	v4l2_async_unregister_subdev(sd);
	pm_runtime_disable(&client->dev);
	v4l2_ctrl_handler_free(&bu->ctrls);
}

static const struct of_device_id bu64253_of_table[] = {
	{ .compatible = "rohm,bu64253gwz" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, bu64253_of_table);

static struct i2c_driver bu64253_i2c_driver = {
	.driver = {
		.name = "bu64253",
		.pm = &bu64253_pm_ops,
		.of_match_table = bu64253_of_table,
	},
	.probe = bu64253_probe,
	.remove = bu64253_remove,
};
module_i2c_driver(bu64253_i2c_driver);

MODULE_AUTHOR("Davide Ariel Rossolato");
MODULE_DESCRIPTION("ROHM BU64253GWZ VCM driver");
MODULE_LICENSE("GPL");
