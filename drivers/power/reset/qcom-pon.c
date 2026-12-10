// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2017-18 Linaro Limited

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/power/power_on_reason.h>
#include <linux/reboot.h>
#include <linux/reboot-mode.h>
#include <linux/regmap.h>

#define PON_SOFT_RB_SPARE		0x8f

#define GEN1_REASON_SHIFT		2
#define GEN2_REASON_SHIFT		1

#define NO_REASON_SHIFT			0

#define GEN2_PON_REASON1		0xc0

struct qcom_pon_data {
	long reason_shift;
	unsigned int pon_reason1;	/* 0: no PON_REASON1 register known */
};

struct qcom_pon {
	struct device *dev;
	struct regmap *regmap;
	u32 baseaddr;
	struct reboot_mode_driver reboot_mode;
	long reason_shift;
	const char *power_on_reason;
};

/* PON_REASON1 bits, indexed by bit number */
static const char * const qcom_pon_reasons[] = {
	POWER_ON_REASON_HARD_RESET,
	POWER_ON_REASON_SMPL,
	POWER_ON_REASON_RTC,
	POWER_ON_REASON_DC_CHARGER,
	POWER_ON_REASON_USB_CHARGER,
	POWER_ON_REASON_SECONDARY_PMIC,
	POWER_ON_REASON_CABLE,
	POWER_ON_REASON_PWR_KEY,
};

static int qcom_pon_reboot_mode_write(struct reboot_mode_driver *reboot,
				    unsigned int magic)
{
	struct qcom_pon *pon = container_of
			(reboot, struct qcom_pon, reboot_mode);
	int ret;

	ret = regmap_update_bits(pon->regmap,
				 pon->baseaddr + PON_SOFT_RB_SPARE,
				 GENMASK(7, pon->reason_shift),
				 magic << pon->reason_shift);
	if (ret < 0)
		dev_err(pon->dev, "update reboot mode bits failed\n");

	return ret;
}

static ssize_t power_on_reason_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct qcom_pon *pon = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%s\n", pon->power_on_reason);
}
static DEVICE_ATTR_RO(power_on_reason);

static struct attribute *qcom_pon_attrs[] = {
	&dev_attr_power_on_reason.attr,
	NULL
};

static umode_t qcom_pon_attr_is_visible(struct kobject *kobj,
					struct attribute *attr, int n)
{
	struct qcom_pon *pon = dev_get_drvdata(kobj_to_dev(kobj));

	return pon->power_on_reason ? attr->mode : 0;
}

static const struct attribute_group qcom_pon_group = {
	.attrs = qcom_pon_attrs,
	.is_visible = qcom_pon_attr_is_visible,
};
__ATTRIBUTE_GROUPS(qcom_pon);

static int qcom_pon_probe(struct platform_device *pdev)
{
	const struct qcom_pon_data *data;
	struct qcom_pon *pon;
	unsigned int val;
	int error;

	pon = devm_kzalloc(&pdev->dev, sizeof(*pon), GFP_KERNEL);
	if (!pon)
		return -ENOMEM;

	pon->dev = &pdev->dev;

	pon->regmap = dev_get_regmap(pdev->dev.parent, NULL);
	if (!pon->regmap) {
		dev_err(&pdev->dev, "failed to locate regmap\n");
		return -ENODEV;
	}

	error = of_property_read_u32(pdev->dev.of_node, "reg",
				     &pon->baseaddr);
	if (error)
		return error;

	data = of_device_get_match_data(&pdev->dev);

	/*
	 * The register holds the reason for the last power-on until the next
	 * one. If several bits are set, report the highest, so that a key
	 * press wins over a charger that was also present.
	 */
	if (data->pon_reason1) {
		error = regmap_read(pon->regmap,
				    pon->baseaddr + data->pon_reason1, &val);
		if (error) {
			dev_warn(&pdev->dev, "failed to read power-on reason: %d\n",
				 error);
			val = 0;
		}
		val &= 0xff;
		pon->power_on_reason = val ? qcom_pon_reasons[fls(val) - 1] :
					     POWER_ON_REASON_UNKNOWN;
	}

	if (data->reason_shift != NO_REASON_SHIFT) {
		pon->reboot_mode.dev = &pdev->dev;
		pon->reason_shift = data->reason_shift;
		pon->reboot_mode.write = qcom_pon_reboot_mode_write;
		error = devm_reboot_mode_register(&pdev->dev, &pon->reboot_mode);
		if (error) {
			dev_err(&pdev->dev, "can't register reboot mode\n");
			return error;
		}
	}

	platform_set_drvdata(pdev, pon);

	return devm_of_platform_populate(&pdev->dev);
}

static const struct qcom_pon_data pm8916_pon_data = {
	.reason_shift = GEN1_REASON_SHIFT,
};

static const struct qcom_pon_data pm8941_pon_data = {
	.reason_shift = NO_REASON_SHIFT,
};

static const struct qcom_pon_data pm8998_pon_data = {
	.reason_shift = GEN2_REASON_SHIFT,
	.pon_reason1 = GEN2_PON_REASON1,
};

static const struct qcom_pon_data pmk8350_pon_data = {
	.reason_shift = GEN2_REASON_SHIFT,
};

static const struct of_device_id qcom_pon_id_table[] = {
	{ .compatible = "qcom,pm8916-pon", .data = &pm8916_pon_data },
	{ .compatible = "qcom,pm8941-pon", .data = &pm8941_pon_data },
	{ .compatible = "qcom,pms405-pon", .data = &pm8916_pon_data },
	{ .compatible = "qcom,pm8998-pon", .data = &pm8998_pon_data },
	{ .compatible = "qcom,pmk8350-pon", .data = &pmk8350_pon_data },
	{ }
};
MODULE_DEVICE_TABLE(of, qcom_pon_id_table);

static struct platform_driver qcom_pon_driver = {
	.probe = qcom_pon_probe,
	.driver = {
		.name = "qcom-pon",
		.of_match_table = qcom_pon_id_table,
		.dev_groups = qcom_pon_groups,
	},
};
module_platform_driver(qcom_pon_driver);

MODULE_DESCRIPTION("Qualcomm Power On driver");
MODULE_LICENSE("GPL v2");
