// SPDX-License-Identifier: GPL-2.0-only
/*
 * Titan direct-read transport. Protocol facts from stock sensorhub.ko
 * disassembly and MediaTek's GPL sensorhub sources in serlk's port:
 * share_memory.h, transceiver.c, timesync.c, sensor_comm.h, ipi_comm.c
 * and tiny_crc8.c. This implementation uses a bitwise CRC.
 * Assisted-by: GPT-6.3 Astra and Qwen3.8 Flash
 */
#include <linux/completion.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/rtc.h>
#include <linux/sched/clock.h>
#include <linux/soc/mediatek/titan_scp.h>
#include <linux/unaligned.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <asm/arch_timer.h>
#include "titan_sensor.h"

#define CTRL_TX 29
#define CTRL_RX 30
#define NOTIFY_TX 31
#define NOTIFY_RX 32
#define HEADER 8
#define RING_HEADER 16

enum control { DISABLE = 0, ENABLE = 1, BARO_CONFIG = 4, TIME_SYNC = 10, SHARE = 11 };

static bool baro_zero_config = true;
module_param(baro_zero_config, bool, 0444);
MODULE_PARM_DESC(baro_zero_config, "Send one zero CONFIG to the verified GMP102 after LIST");
static int baro_config_status;
module_param(baro_config_status, int, 0444);
MODULE_PARM_DESC(baro_config_status, "0 disabled, 1 acknowledged, negative errno pressure unavailable");
static bool gmp102_found;
enum notify { DATA, FULL, SUPER_DATA, SUPER_FULL, HUB_READY, LIST };

struct ring {
	u8 id;
	u32 stride;
	phys_addr_t base;
	void __iomem *io;
	u32 capacity;
	u32 end;
};

static struct ring rings[] = {
	{ 2, 36 }, { 8, 76 }, { 9, 40 }, { 10, 4040 }, { 11, 64 }, { 12, 64 },
};
static int gains[DEV_ORIENT + 1];
static DEFINE_MUTEX(bus);
static DEFINE_SPINLOCK(rx_lock);
static DECLARE_COMPLETION(reply);
static DECLARE_WAIT_QUEUE_HEAD(samples);
static u8 sequence, expected_seq, expected_type, expected_cmd;
static unsigned int expected_channel;
static int reply_status;
static u32 list_end;
static unsigned long pending;
static u8 active;
static u64 last_sync;

static u8 header_crc(const u8 *p)
{
	u8 crc = 0;
	int i, bit;

	for (i = 0; i < 4; i++) {
		crc ^= p[i];
		for (bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1) ? 0x8c : 0);
	}
	return crc;
}

static int receive(struct notifier_block *nb, unsigned long channel, void *ptr)
{
	const struct titan_scp_message *msg = ptr;
	const u8 *p = (const u8 *)msg->data;
	unsigned int index;

	if (!((channel == CTRL_RX && msg->words == 2) ||
	      (channel == NOTIFY_RX && msg->words == 7)) || p[4] != header_crc(p))
		return NOTIFY_DONE;
	guard(spinlock_irqsave)(&rx_lock);
	if (channel == NOTIFY_RX && p[2] <= SUPER_FULL) {
		index = p[2] / 2;
		rings[index].end = get_unaligned_le32(p + HEADER);
		set_bit(index, &pending);
		wake_up(&samples);
		return NOTIFY_OK;
	}
	if (channel != expected_channel || p[1] != expected_type || p[2] != expected_cmd ||
	    (p[0] != expected_seq && !(channel == NOTIFY_RX && p[2] == HUB_READY)))
		return NOTIFY_DONE;
	if (channel == NOTIFY_RX && p[2] == LIST)
		list_end = get_unaligned_le32(p + HEADER);
	reply_status = 0;
	if (channel == CTRL_RX && ((s8)p[3] < 0 || (p[2] == BARO_CONFIG && p[3])))
		reply_status = -EREMOTEIO;
	expected_channel = 0;
	complete(&reply);
	return NOTIFY_OK;
}

static struct notifier_block listener = { .notifier_call = receive };

static int exchange(unsigned int channel, u8 type, u8 cmd, const void *data, size_t len)
{
	u32 packet[16] = {};
	u8 *p = (u8 *)packet;
	int ret;

	if (len > sizeof(packet) - HEADER || (channel == NOTIFY_TX && len))
		return -EINVAL;
	p[0] = sequence++;
	p[1] = type;
	p[2] = cmd;
	p[3] = len;
	p[4] = header_crc(p);
	if (len)
		memcpy(p + HEADER, data, len);
	scoped_guard(spinlock_irqsave, &rx_lock) {
		reinit_completion(&reply);
		expected_seq = p[0];
		expected_type = type;
		expected_cmd = cmd;
		expected_channel = channel + 1;
	}
	ret = titan_scp_send(channel, packet,
			     channel == NOTIFY_TX ? 7 : DIV_ROUND_UP(HEADER + len, 4));
	if (ret) {
		pr_err("titan_sensor: TX channel %u cmd %u seq %u failed: %d\n",
		       channel, cmd, p[0], ret);
	} else if (!wait_for_completion_timeout(&reply,
			msecs_to_jiffies(channel == NOTIFY_TX && cmd == HUB_READY ? 5000 : 500))) {
		pr_err("titan_sensor: RX channel %u cmd %u seq %u timeout\n",
		       channel + 1, cmd, p[0]);
		ret = -ETIMEDOUT;
	}
	guard(spinlock_irqsave)(&rx_lock);
	expected_channel = 0;
	return ret ?: reply_status;
}

static int configure(void)
{
	u8 payload[36] = {};
	unsigned int i, count = 0;
	int ret;

	for (i = 0; i < ARRAY_SIZE(rings); i++) {
		struct ring *r = &rings[i];
		size_t size;

		ret = titan_scp_sensor_region(r->id, &r->base, &size);
		if (ret)
			return ret;
		if (r->base < 0x8f000000 || r->base >= 0x8f3a0000 ||
		    size > 0x8f3a0000 - r->base || size < RING_HEADER + 2 * r->stride)
			return -EINVAL;
		r->io = ioremap_wc(r->base, size);
		if (!r->io)
			return -ENOMEM;
		r->capacity = rounddown(size - RING_HEADER, r->stride);
	}
	for (i = 0; i < ARRAY_SIZE(rings); i++) {
		struct ring *r = &rings[i];

		writel(0, r->io);
		writel(0, r->io + 4);
		writel(r->capacity, r->io + 8);
		writel(r->stride, r->io + 12);
		payload[1 + 8 * count] = i;
		put_unaligned_le32(r->base, payload + 5 + 8 * count);
		payload[0] = ++count;
		if (count == 4 || i == ARRAY_SIZE(rings) - 1) {
			wmb();
			ret = exchange(CTRL_TX, 0, SHARE, payload, sizeof(payload));
			if (ret) {
				pr_err("titan_sensor: SHARE payloads %u-%u failed: %d\n",
				       i + 1 - count, i, ret);
				return ret;
			}
			memset(payload, 0, sizeof(payload));
			count = 0;
		}
	}
	return 0;
}

static bool supported(u8 id)
{
	switch (id) {
	case LIGHT:
	case PROX:
	case ACCEL:
	case GYRO:
	case MAGN:
	case PRESSURE:
	case GRAVITY:
	case ROT_VEC:
	case GAME_ROT_VEC:
	case UNCAL_GYRO:
	case STEPS:
	case DEV_ORIENT:
		return true;
	default:
		return false;
	}
}

struct capture {
	struct titan_sample *out;
	unsigned int count;
	unsigned int used;
	bool latest;
};

static int drain(struct ring *r, u32 end, u8 id, struct capture *capture)
{
	u32 pos = readl(r->io);
	u8 item[40];
	int found = 0;
	bool invalid = false;

	if (readl(r->io + 8) != r->capacity || readl(r->io + 12) != r->stride ||
	    pos >= r->capacity || end >= r->capacity || pos % r->stride || end % r->stride)
		return -EPROTO;
	while (pos != end) {
		memcpy_fromio(item, r->io + RING_HEADER + pos, min_t(u32, sizeof(item), r->stride));
		if (r == &rings[2]) {
			u8 type = item[0];
			u32 gain = get_unaligned_le32(item + 4);

			pr_info("titan_sensor: LIST id %u name %.16s vendor %.16s gain %u\n",
				type, item + 8, item + 24, gain);
			if (!gain || gain > INT_MAX / 100) {
				pr_warn("titan_sensor: invalid gain %u for id %u\n", gain, type);
				invalid |= supported(type);
			} else if (supported(type)) {
				if (gains[type]) {
					pr_warn("titan_sensor: duplicate id %u\n", type);
					invalid = true;
				} else {
					if (type == PRESSURE)
						gmp102_found = !memcmp(item + 8, "gmp102", sizeof("gmp102"));
					gains[type] = gain;
					found++;
				}
			}
		} else if (capture && item[0] == id && !item[1] &&
			   (capture->latest || capture->used < capture->count)) {
			struct titan_sample *sample = &capture->out[capture->latest ? 0 : capture->used];

			sample->timestamp = get_unaligned_le64(item + 4);
			memcpy(sample->value, item + 12, sizeof(sample->value));
			if (id != PRESSURE || capture->count > 1 || sample->value[0] > 0) {
				if (capture->used < capture->count)
					capture->used++;
				found++;
			}
		}
		pos += r->stride;
		if (pos == r->capacity)
			pos = 0;
	}
	mb();
	writel(end, r->io);
	return invalid ? -EPROTO : found;
}

static int sync_time(void)
{
	struct timespec64 ts;
	struct rtc_time tm;
	u8 payload[48];
	u64 now = ktime_get_boottime_ns();
	int ret;

	if (last_sync && now - last_sync < 10 * NSEC_PER_SEC)
		return 0;
	put_unaligned_le64(now, payload);
	put_unaligned_le64(__arch_counter_get_cntvct(), payload + 8);
	put_unaligned_le64(sched_clock(), payload + 16);
	ktime_get_real_ts64(&ts);
	rtc_time64_to_tm(ts.tv_sec, &tm);
	put_unaligned_le32(ts.tv_nsec / 1000, payload + 24);
	put_unaligned_le32(tm.tm_sec, payload + 28);
	put_unaligned_le32(tm.tm_min, payload + 32);
	put_unaligned_le32(tm.tm_hour, payload + 36);
	put_unaligned_le32(tm.tm_mday, payload + 40);
	put_unaligned_le32(tm.tm_mon + 1, payload + 44);
	ret = exchange(CTRL_TX, 0, TIME_SYNC, payload, sizeof(payload));
	if (!ret)
		last_sync = now;
	return ret;
}

int titan_sensor_gain(u8 id)
{
	return supported(id) && gains[id] ? gains[id] : -ENODEV;
}
EXPORT_SYMBOL_GPL(titan_sensor_gain);

static int disable_active(void)
{
	int ret = exchange(CTRL_TX, active, DISABLE, NULL, 0);

	if (!ret)
		active = 0;
	else
		pr_err("titan_sensor: disable %u unconfirmed: %d\n", active, ret);
	return ret;
}

static int read_events(u8 id, struct capture *capture)
{
	bool short_read = capture->count == 1 && id != PRESSURE;
	unsigned int timeout = short_read ? 1200 : 3000;
	unsigned long deadline = jiffies + msecs_to_jiffies(capture->latest ? 250 : timeout);
	unsigned int i;

	for (;;) {
		long left = deadline - jiffies;

		if (left <= 0 || !wait_event_timeout(samples, READ_ONCE(pending), left)) {
			if (id == PRESSURE) {
				pr_warn_ratelimited("titan_sensor: pressure timeout, usable records %u/%u\n",
						    capture->used, capture->count);
				return -ENODATA;
			}
			return id == STEPS || id == DEV_ORIENT ? -ENODATA : -ETIMEDOUT;
		}
		for (i = 0; i < 2; i++) {
			u32 end;
			int ret;
			bool available;

			scoped_guard(spinlock_irqsave, &rx_lock) {
				available = test_and_clear_bit(i, &pending);
				end = rings[i].end;
			}
			if (!available)
				continue;
			ret = drain(&rings[i], end, id, capture);
			if (ret < 0)
				return ret;
			if (capture->used == capture->count)
				return 0;
		}
	}
}

static u8 watch_id;
static unsigned long watch_deadline;

static int start_sensor(u8 id)
{
	const __le64 batch[2] = { cpu_to_le64(100000000), 0 };
	unsigned int i;
	int ret;

	ret = sync_time();
	if (ret)
		return ret;
	for (i = 0; i < 2; i++) {
		u32 end;

		scoped_guard(spinlock_irqsave, &rx_lock) {
			clear_bit(i, &pending);
			end = rings[i].end;
		}
		ret = drain(&rings[i], end, 0, NULL);
		if (ret < 0)
			return ret;
	}
	active = id;
	ret = exchange(CTRL_TX, id, ENABLE, batch, sizeof(batch));
	if (ret)
		disable_active();
	return ret;
}

static int stop_watch(void)
{
	int ret;

	watch_id = 0;
	ret = disable_active();
	if (ret)
		titan_scp_fail(&listener);
	return ret;
}

static void expire_watch(struct work_struct *work)
{
	unsigned long now;

	guard(mutex)(&bus);
	if (!watch_id)
		return;
	now = jiffies;
	if (time_before(now, watch_deadline)) {
		mod_delayed_work(system_wq, to_delayed_work(work), watch_deadline - now);
		return;
	}
	stop_watch();
}
static DECLARE_DELAYED_WORK(watch_timer, expire_watch);

int titan_sensor_watch(u8 id, unsigned int seconds)
{
	int ret;

	if ((id != STEPS && id != DEV_ORIENT) || seconds > TITAN_WATCH_MAX_SECONDS)
		return -EINVAL;
	guard(mutex)(&bus);
	if (!seconds) {
		if (watch_id != id)
			return 0;
		cancel_delayed_work(&watch_timer);
		return stop_watch();
	}
	if (titan_scp_transport_state() != TITAN_ACTIVE || titan_sensor_gain(id) < 0)
		return -ENODEV;
	if (active)
		return -EBUSY;
	ret = start_sensor(id);
	if (ret) {
		titan_scp_fail(&listener);
		return ret;
	}
	watch_id = id;
	watch_deadline = jiffies + seconds * HZ;
	mod_delayed_work(system_wq, &watch_timer, seconds * HZ);
	return 0;
}
EXPORT_SYMBOL_GPL(titan_sensor_watch);

int titan_sensor_watch_event(u8 id, struct titan_sample *out)
{
	struct capture capture = { .out = out, .count = 1, .latest = true };
	int ret;

	if (!out || (id != STEPS && id != DEV_ORIENT))
		return -EINVAL;
	guard(mutex)(&bus);
	if (titan_scp_transport_state() != TITAN_ACTIVE)
		return -EIO;
	if (watch_id != id || time_after_eq(jiffies, watch_deadline))
		return -ENXIO;
	ret = read_events(id, &capture);
	if (ret && ret != -ENODATA) {
		stop_watch();
		titan_scp_fail(&listener);
	}
	return ret;
}
EXPORT_SYMBOL_GPL(titan_sensor_watch_event);

int titan_sensor_capture(u8 id, struct titan_sample *out, unsigned int count)
{
	struct capture capture = { .out = out, .count = count };
	int ret, stop;

	if (!out || !count || count > TITAN_WARMUP_COUNT || titan_sensor_gain(id) < 0)
		return -EINVAL;
	if (count > 1 && id != GYRO && id != UNCAL_GYRO && id != PRESSURE)
		return -EINVAL;
	if (!mutex_trylock(&bus))
		return -EBUSY;
	if (titan_scp_transport_state() != TITAN_ACTIVE) {
		ret = -EIO;
		goto out;
	}
	if (active) {
		ret = -EBUSY;
		goto out;
	}
	ret = start_sensor(id);
	if (!ret) {
		ret = read_events(id, &capture);
		stop = disable_active();
		if (stop)
			ret = stop;
	}
	if (ret && ret != -ENODATA)
		titan_scp_fail(&listener);
out:
	mutex_unlock(&bus);
	return ret;
}
EXPORT_SYMBOL_GPL(titan_sensor_capture);

static void __init configure_pressure(void)
{
	const __le32 zeros[2] = {};
	int ret;

	if (!baro_zero_config)
		return;
	if (!gmp102_found || gains[PRESSURE] != 100)
		ret = -ENODEV;
	else
		ret = exchange(CTRL_TX, PRESSURE, BARO_CONFIG, zeros, sizeof(zeros));
	baro_config_status = ret ?: 1;
	if (ret) {
		gains[PRESSURE] = 0;
		pr_err("titan_sensor: barometer CONFIG failed: %d; pressure disabled, no retry\n", ret);
	} else {
		pr_info("titan_sensor: GMP102 zero CONFIG acknowledged\n");
	}
}

static void shutdown_transport(void)
{
	unsigned int i;

	cancel_delayed_work_sync(&watch_timer);
	if (active)
		disable_active();
	titan_scp_unregister(&listener);
	for (i = 0; i < ARRAY_SIZE(rings); i++)
		if (rings[i].io)
			iounmap(rings[i].io);
}

static int __init transport_init(void)
{
	const char *stage = "READY";
	int ret = titan_scp_claim(&listener);

	if (ret) {
		pr_err("titan_sensor: host registration failed: %d\n", ret);
		return ret;
	}
	pr_info("titan_sensor: requesting sensor READY\n");
	ret = exchange(NOTIFY_TX, 0, HUB_READY, NULL, 0);
	if (ret)
		goto fail;
	stage = "SHARE";
	pr_info("titan_sensor: READY received; configuring shared rings\n");
	ret = configure();
	if (ret)
		goto fail;
	stage = "LIST";
	pr_info("titan_sensor: SHARE complete; requesting LIST\n");
	ret = exchange(NOTIFY_TX, 0, LIST, NULL, 0);
	if (ret)
		goto fail;
	stage = "LIST decode";
	ret = drain(&rings[2], list_end, 0, NULL);
	if (ret <= 0) {
		ret = ret ?: -ENODEV;
		goto fail;
	}
	pr_info("titan_sensor: %d supported LIST entries\n", ret);
	configure_pressure();
	stage = "activation";
	ret = titan_scp_activate(&listener);
	if (ret)
		goto fail;
	pr_info("titan_sensor: transport active until reboot\n");
	return 0;
fail:
	pr_err("titan_sensor: %s failed: %d; stop, do not retry this boot\n", stage, ret);
	shutdown_transport();
	return ret;
}
late_initcall_sync(transport_init);
MODULE_DESCRIPTION("Titan 2 Elite bounded SCP sensor transport");
MODULE_LICENSE("GPL");
