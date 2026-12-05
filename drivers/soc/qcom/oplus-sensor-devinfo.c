// SPDX-License-Identifier: GPL-2.0-only
/*
 * Oplus sensor description for the ADSP sensor firmware
 *
 * Oplus phones describe their fitted sensor chips in an "oplus,sensor-devinfo"
 * node. The stock kernel copies that description into SMEM item 130, which the
 * bootloader allocates and the ADSP sensor firmware reads before it probes its
 * physical sensor drivers. Left zeroed, the firmware starts no accelerometer,
 * gyroscope or magnetometer.
 *
 * Layout and properties follow Oplus' oplus_sensor_devinfo driver (GPL-2.0).
 * Only the physical sensors' common fields, the magnetometer's soft-iron
 * parameters and the virtual sensors used by the Realme 6 Pro are handled.
 *
 * The item has to be filled before the ADSP boots, so load this module before
 * the remoteproc driver.
 */

#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/soc/qcom/smem.h>
#include <linux/string.h>

#define SMEM_SENSOR		130

#define REG_NUM			10
#define PARAMETER_NUM		25
#define FEATURE_NUM		10
#define SOURCE_NUM		2
#define ALGO_PARAMETER_NUM	15
#define ALGO_FEATURE_NUM	5
#define DEFAULT_CONFIG		0xff

enum {
	OPLUS_ACCEL,
	OPLUS_GYRO,
	OPLUS_MAG,
	OPLUS_LIGHT,
	OPLUS_PROXIMITY,
	OPLUS_SAR,
	OPLUS_CCT,
	OPLUS_CCT_REAR,
	OPLUS_BAROMETER,
	SENSORS_NUM
};

enum {
	OPLUS_PICKUP_DETECT,
	OPLUS_LUX_AOD,
	OPLUS_TP_GESTURE,
	OPLUS_FP_DISPLAY,
	OPLUS_FREE_FALL,
	OPLUS_CAMERA_PROTECT,
	SENSOR_ALGO_NUM
};

struct sensor_feature {
	s32 reg[REG_NUM];
	s32 parameter[PARAMETER_NUM];
	s32 feature[FEATURE_NUM];
};

struct sensor_hw {
	u8 sensor_name;
	u8 bus_number;
	u8 direction;
	u8 irq_number;
	struct sensor_feature feature;
};

struct sensor_vector {
	s32 sensor_id;
	struct sensor_hw hw[SOURCE_NUM];
};

struct sensor_algorithm {
	s32 sensor_id;
	s32 parameter[ALGO_PARAMETER_NUM];
	s32 feature[ALGO_FEATURE_NUM];
};

struct sensor_info {
	s32 magic_num;
	struct sensor_vector s_vector[SENSORS_NUM];
	struct sensor_algorithm a_vector[SENSOR_ALGO_NUM];
};

/* Identity soft-iron matrix, used when the node gives no parameters */
static const s32 soft_mag_default[18] = {
	10000, 0, 0, 0, 0, 0, 0, 0, 10000, 0, 0, 0, 0, 0, 0, 0, 10000, 0,
};

static u8 read_u8_or_default(struct device_node *np, const char *prop)
{
	u32 val;

	if (of_property_read_u32(np, prop, &val))
		return DEFAULT_CONFIG;

	return val;
}

static void parse_physical(struct sensor_info *info, struct device_node *np,
			   u32 type)
{
	struct sensor_hw *hw;
	u32 index, name = 0, n;

	if (of_property_read_u32(np, "sensor-index", &index) || index >= SOURCE_NUM)
		return;

	info->s_vector[type].sensor_id = type;
	hw = &info->s_vector[type].hw[index];

	of_property_read_u32(np, "sensor-name", &name);
	hw->sensor_name = name;
	hw->bus_number = read_u8_or_default(np, "bus-number");
	hw->direction = read_u8_or_default(np, "sensor-direction");
	hw->irq_number = read_u8_or_default(np, "irq-number");

	if (type != OPLUS_MAG)
		return;

	memcpy(hw->feature.parameter, soft_mag_default, sizeof(soft_mag_default));
	if (!of_property_read_u32(np, "parameter-number", &n) &&
	    n > 0 && n < PARAMETER_NUM)
		of_property_read_u32_array(np, "soft-mag-parameter",
					   (u32 *)hw->feature.parameter, n);
}

static void parse_virtual(struct sensor_info *info, struct device_node *np,
			  u32 type)
{
	struct sensor_algorithm *algo = &info->a_vector[type];
	u32 val;

	algo->sensor_id = type;

	switch (type) {
	case OPLUS_PICKUP_DETECT:
		if (!of_property_read_u32(np, "is-need-prox", &val))
			algo->feature[0] = val;
		if (!of_property_read_u32(np, "prox-type", &val))
			algo->parameter[0] = val;
		break;
	case OPLUS_LUX_AOD:
		if (!of_property_read_u32(np, "thrd-low", &val))
			algo->parameter[0] = val;
		if (!of_property_read_u32(np, "thrd-high", &val))
			algo->parameter[1] = val;
		if (!of_property_read_u32(np, "als-type", &val))
			algo->parameter[2] = val;
		break;
	case OPLUS_FP_DISPLAY:
		if (!of_property_read_u32(np, "prox-type", &val))
			algo->parameter[0] = val;
		break;
	}
}

static int oplus_sensor_devinfo_probe(struct platform_device *pdev)
{
	struct sensor_info *info;
	struct device_node *child;
	size_t size;
	u32 type;

	info = qcom_smem_get(QCOM_SMEM_HOST_ANY, SMEM_SENSOR, &size);
	if (IS_ERR(info))
		return dev_err_probe(&pdev->dev, PTR_ERR(info),
				     "no SMEM item %d\n", SMEM_SENSOR);

	if (size < sizeof(*info))
		return dev_err_probe(&pdev->dev, -EINVAL,
				     "SMEM item %d is %zu bytes, need %zu\n",
				     SMEM_SENSOR, size, sizeof(*info));

	memset(info, 0, sizeof(*info));

	for_each_available_child_of_node(pdev->dev.of_node, child) {
		bool is_virtual = of_property_read_bool(child, "is-virtual-sensor");

		if (of_property_read_u32(child, "sensor-type", &type))
			continue;

		if (is_virtual && type < SENSOR_ALGO_NUM)
			parse_virtual(info, child, type);
		else if (!is_virtual && type < SENSORS_NUM)
			parse_physical(info, child, type);
	}

	return 0;
}

static const struct of_device_id oplus_sensor_devinfo_of_match[] = {
	{ .compatible = "oplus,sensor-devinfo" },
	{ }
};
MODULE_DEVICE_TABLE(of, oplus_sensor_devinfo_of_match);

static struct platform_driver oplus_sensor_devinfo_driver = {
	.probe = oplus_sensor_devinfo_probe,
	.driver = {
		.name = "oplus-sensor-devinfo",
		.of_match_table = oplus_sensor_devinfo_of_match,
	},
};
module_platform_driver(oplus_sensor_devinfo_driver);

MODULE_DESCRIPTION("Oplus sensor description for the ADSP sensor firmware");
MODULE_LICENSE("GPL");
