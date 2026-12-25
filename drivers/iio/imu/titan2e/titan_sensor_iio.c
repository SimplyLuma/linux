// SPDX-License-Identifier: GPL-2.0-only
/*
 * Titan direct-read IIO implementation. LIST gains, units and proximity
 * semantics from stock libhfmanager.so disassembly (facts only) and
 * serlk's GPL-2.0-only mtk-hf-iio.c.
 * Assisted-by: GPT-6.3 Astra and Qwen3.8 Flash
 */
#include <linux/iio/iio.h>
#include <linux/soc/mediatek/titan_scp.h>
#include <linux/module.h>
#include "titan_sensor.h"

static ssize_t read_xyz(struct iio_dev *dev, uintptr_t private,
			const struct iio_chan_spec *chan, char *buf);

static ssize_t read_warmup(struct iio_dev *dev, uintptr_t private,
			   const struct iio_chan_spec *chan, char *buf);

static const struct iio_chan_spec_ext_info gyro_attrs[] = {
	{ .name = "xyz_bias_raw", .shared = IIO_SHARED_BY_TYPE, .read = read_xyz, .private = 6 },
	{ .name = "warmup_raw", .shared = IIO_SHARED_BY_TYPE, .read = read_warmup },
	{ .name = "xyz_raw", .shared = IIO_SHARED_BY_TYPE, .read = read_xyz },
	{}
};

static const struct iio_chan_spec_ext_info pressure_attrs[] = {
	{ .name = "warmup_raw", .shared = IIO_SHARED_BY_TYPE, .read = read_warmup },
	{}
};

static const struct iio_chan_spec_ext_info vector_attrs[] = {
	{ .name = "xyz_raw", .shared = IIO_SHARED_BY_TYPE, .read = read_xyz },
	{}
};

#define AXIS(kind, axis, index) { .type = kind, .modified = 1, .channel2 = IIO_MOD_##axis, \
	.address = index, .ext_info = vector_attrs, .info_mask_separate = BIT(IIO_CHAN_INFO_RAW), \
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE) }
#define XYZ(kind) { AXIS(kind, X, 0), AXIS(kind, Y, 1), AXIS(kind, Z, 2) }
#define QUATERNION { { .type = IIO_ROT, .modified = 1, .channel2 = IIO_MOD_QUATERNION, \
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW), \
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE) } }

struct sensor {
	u8 id;
	const char *name;
	unsigned int count;
	struct iio_chan_spec channels[3];
	struct iio_dev *dev;
	int gain;
};

static ssize_t set_watch(struct iio_dev *dev, uintptr_t private,
			 const struct iio_chan_spec *chan, const char *buf, size_t len)
{
	struct sensor *s = iio_device_get_drvdata(dev);
	unsigned int seconds;
	int ret = kstrtouint(buf, 10, &seconds);

	if (ret)
		return ret;
	ret = titan_sensor_watch(s->id, seconds);
	if (ret)
		return ret;
	return len;
}

static ssize_t read_watch_event(struct iio_dev *dev, uintptr_t private,
				const struct iio_chan_spec *chan, char *buf)
{
	struct sensor *s = iio_device_get_drvdata(dev);
	struct titan_sample sample;
	int ret = titan_sensor_watch_event(s->id, &sample);

	if (ret)
		return ret;
	if (s->id == STEPS && sample.value[0] < 0)
		return -ERANGE;
	return sysfs_emit(buf, "%lld %d\n", sample.timestamp, sample.value[0]);
}

static const struct iio_chan_spec_ext_info watch_attrs[] = {
	{ .name = "watch_seconds", .shared = IIO_SHARED_BY_TYPE, .write = set_watch },
	{ .name = "watch_event", .shared = IIO_SHARED_BY_TYPE, .read = read_watch_event },
	{}
};

static struct sensor sensors[] = {
	{ LIGHT, "hub-light", 1, {{ .type = IIO_LIGHT,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) | BIT(IIO_CHAN_INFO_SCALE) }} },
	{ PROX, "hub-prox", 1, {{ .type = IIO_PROXIMITY,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) }} },
	{ ACCEL, "hub-accel", 3, XYZ(IIO_ACCEL) },
	{ GYRO, "hub-gyro", 3, XYZ(IIO_ANGL_VEL) },
	{ UNCAL_GYRO, "hub-uncali-gyro", 3, XYZ(IIO_ANGL_VEL) },
	{ MAGN, "hub-magn", 3, XYZ(IIO_MAGN) },
	{ PRESSURE, "hub-pressure", 1, {{ .type = IIO_PRESSURE, .ext_info = pressure_attrs,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) | BIT(IIO_CHAN_INFO_SCALE) }} },
	{ GRAVITY, "hub-gravity", 3, XYZ(IIO_GRAVITY) },
	{ ROT_VEC, "hub-rot-vec", 1, QUATERNION },
	{ GAME_ROT_VEC, "hub-game-rot-vec", 1, QUATERNION },
	{ STEPS, "hub-step-count", 1, {{ .type = IIO_STEPS, .ext_info = watch_attrs,
		.info_mask_separate = BIT(IIO_CHAN_INFO_PROCESSED) }} },
	{ DEV_ORIENT, "hub-dev-orient", 1, {{ .type = IIO_ROT, .ext_info = watch_attrs,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) }} },
};

static ssize_t read_xyz(struct iio_dev *dev, uintptr_t private,
			const struct iio_chan_spec *chan, char *buf)
{
	struct sensor *s = iio_device_get_drvdata(dev);
	struct titan_sample sample;
	s32 *v = sample.value;
	int ret = titan_sensor_capture(s->id, &sample, 1);

	if (ret)
		return ret;
	if (private == 6)
		return sysfs_emit(buf, "%d %d %d %d %d %d\n", v[0], v[1], v[2], v[3], v[4], v[5]);
	return sysfs_emit(buf, "%d %d %d\n", v[0], v[1], v[2]);
}

static ssize_t read_warmup(struct iio_dev *dev, uintptr_t private,
			   const struct iio_chan_spec *chan, char *buf)
{
	struct sensor *s = iio_device_get_drvdata(dev);
	struct titan_sample samples[TITAN_WARMUP_COUNT];
	int ret, i, j, len = 0;

	ret = titan_sensor_capture(s->id, samples, ARRAY_SIZE(samples));
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(samples); i++) {
		len += sysfs_emit_at(buf, len, "%lld", samples[i].timestamp);
		for (j = 0; j < (s->id == GYRO ? 3 : 6); j++)
			len += sysfs_emit_at(buf, len, " %d", samples[i].value[j]);
		len += sysfs_emit_at(buf, len, "\n");
	}
	return len;
}

static int read_sensor(struct iio_dev *dev, const struct iio_chan_spec *chan,
		       int *val, int *val2, long mask)
{
	struct sensor *s = iio_device_get_drvdata(dev);
	struct titan_sample event;
	s32 *sample = event.value;
	int ret;

	if (mask == IIO_CHAN_INFO_SCALE) {
		*val = 1;
		*val2 = s->gain;
		if (s->id == MAGN)
			*val2 *= 100;
		if (s->id == PRESSURE)
			*val2 *= 10;
		return IIO_VAL_FRACTIONAL;
	}
	if (mask != (s->id == STEPS ? IIO_CHAN_INFO_PROCESSED : IIO_CHAN_INFO_RAW))
		return -EINVAL;
	ret = titan_sensor_capture(s->id, &event, 1);
	if (ret)
		return ret;
	if (s->id == STEPS && sample[0] < 0)
		return -ERANGE;
	if (s->id == PROX)
		*val = 5 - clamp(sample[0] / s->gain, 0, 5);
	else
		*val = sample[chan->address];
	return IIO_VAL_INT;
}

static int read_quaternion(struct iio_dev *dev, const struct iio_chan_spec *chan,
			   int max_len, int *vals, int *len, long mask)
{
	struct sensor *s = iio_device_get_drvdata(dev);
	struct titan_sample sample;
	int ret;

	if (max_len < 4)
		return -EINVAL;
	if (mask == IIO_CHAN_INFO_SCALE) {
		*len = 2;
		vals[0] = 1;
		vals[1] = s->gain;
		return IIO_VAL_FRACTIONAL;
	}
	if (mask != IIO_CHAN_INFO_RAW)
		return -EINVAL;
	ret = titan_sensor_capture(s->id, &sample, 1);
	if (ret)
		return ret;
	memcpy(vals, sample.value, 4 * sizeof(*vals));
	*len = 4;
	return IIO_VAL_INT_MULTIPLE;
}

static const struct iio_info info = { .read_raw = read_sensor };
static const struct iio_info quaternion_info = { .read_raw_multi = read_quaternion };

static void sensors_exit(void)
{
	int i;

	for (i = ARRAY_SIZE(sensors) - 1; i >= 0; i--) {
		if (!sensors[i].dev)
			continue;
		iio_device_unregister(sensors[i].dev);
		if (sensors[i].id == STEPS || sensors[i].id == DEV_ORIENT)
			titan_sensor_watch(sensors[i].id, 0);
		iio_device_free(sensors[i].dev);
	}
}

static int __init sensors_init(void)
{
	int i, ret;

	if (titan_scp_transport_state() != TITAN_ACTIVE)
		return -ENODEV;

	for (i = 0; i < ARRAY_SIZE(sensors); i++) {
		struct sensor *s = &sensors[i];
		struct iio_dev *dev;

		s->gain = titan_sensor_gain(s->id);
		if (s->gain < 0)
			continue;
		dev = iio_device_alloc(NULL, 0);
		if (!dev) {
			ret = -ENOMEM;
			goto fail;
		}
		if (s->id == GYRO || s->id == UNCAL_GYRO) {
			int axis;

			for (axis = 0; axis < s->count; axis++)
				s->channels[axis].ext_info = &gyro_attrs[s->id == GYRO];
		}
		iio_device_set_drvdata(dev, s);
		dev->name = s->name;
		dev->info = s->id == ROT_VEC || s->id == GAME_ROT_VEC ? &quaternion_info : &info;
		dev->modes = INDIO_DIRECT_MODE;
		dev->channels = s->channels;
		dev->num_channels = s->count;
		ret = iio_device_register(dev);
		if (ret) {
			iio_device_free(dev);
			goto fail;
		}
		s->dev = dev;
	}
	return 0;
fail:
	sensors_exit();
	return ret;
}
late_initcall_sync(sensors_init);
MODULE_DESCRIPTION("Titan 2 Elite direct-read SCP IIO sensors");
MODULE_LICENSE("GPL");
