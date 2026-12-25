// SPDX-License-Identifier: GPL-2.0
/*
 * Awinic AW9523B used as a key-matrix scanner (Unihertz Titan 2 Elite).
 *
 * Rows are the expander inputs (P0_0..P1_0 by default), columns are driven
 * low one at a time by switching that pin from input to output (its output
 * latch is held low). At rest every column is driven low so any key press
 * changes an input and raises the expander interrupt.
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/matrix_keypad.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/workqueue.h>

#define AW9523_IN0		0x00
#define AW9523_OUT0		0x02
#define AW9523_CFG0		0x04
#define AW9523_INT0		0x06
#define AW9523_ID		0x10
#define AW9523_GCR		0x11
#define AW9523_LEDMODE0		0x12
#define AW9523_SWRST		0x7f
#define AW9523_ID_VAL		0x23

#define AW9523_MAX_ROWS		16
#define AW9523_MAX_COLS		16
#define AW9523_POLL_MS		15
#define AW9523_RESCAN_MS	12

#define AW9523_MAX_LAYER_KEYS	4
#define AW9523_MAX_LAYER_MAP	64
#define AW9523_LAYER_CTRL		BIT(17)
#define AW9523_LAYER_SHIFT	BIT(16)	/* linux,layer-keymap: send with Shift held */
#define AW9523_LAYER_FLAGS	(AW9523_LAYER_SHIFT | AW9523_LAYER_CTRL)
#define AW9523_DOUBLE_TAP_MS	400

struct aw9523b_keypad {
	struct i2c_client *client;
	struct input_dev *input;
	unsigned int fn_held;
	u16 refs[KEY_CNT];	/* shared outputs, including synthetic modifiers */
	struct mutex lock; /* serialize key scans */
	struct delayed_work rescan;
	bool suspended;
	u16 row_mask;
	u16 col_mask;
	unsigned int nrows;
	unsigned int ncols;
	u8 row_bit[AW9523_MAX_ROWS];
	u8 col_bit[AW9523_MAX_COLS];
	u16 state[AW9523_MAX_COLS];	/* pressed rows (bitmap by row index) per column */
	unsigned short keycodes[AW9523_MAX_ROWS * AW9523_MAX_COLS];
	/* Second layer (the symbols printed on the keys), while a layer key is held. */
	u32 layer_keys[AW9523_MAX_LAYER_KEYS];
	unsigned int nlayer_keys;
	u32 layer_map[2 * AW9523_MAX_LAYER_MAP];
	unsigned int nlayer_map;
	unsigned int layer_held;
	u32 sent[AW9523_MAX_ROWS * AW9523_MAX_COLS];	/* what each pressed key reported */
	/* Double-tapping Shift toggles Caps Lock (the keyboard has no Caps Lock key). */
	unsigned long shift_tap;	/* jiffies of the last clean Shift tap, 0 if none */
	bool shift_used;		/* another key went down since Shift did */
};

/*
 * Port 0/1 register pairs are accessed one byte at a time: a 16-bit read
 * does not reach the port 1 input register, which then never releases the
 * interrupt.
 */
static int aw9523b_write16(struct aw9523b_keypad *kp, u8 reg, u16 val)
{
	int ret = i2c_smbus_write_byte_data(kp->client, reg, val & 0xff);

	if (ret)
		return ret;
	return i2c_smbus_write_byte_data(kp->client, reg + 1, val >> 8);
}

static int aw9523b_read16(struct aw9523b_keypad *kp, u8 reg, u16 *val)
{
	int lo, hi;

	lo = i2c_smbus_read_byte_data(kp->client, reg);
	if (lo < 0)
		return lo;
	hi = i2c_smbus_read_byte_data(kp->client, reg + 1);
	if (hi < 0)
		return hi;
	*val = (hi << 8) | lo;
	return 0;
}

/* Inputs: rows and every column except @drive; columns stay latched low. */
static int aw9523b_drive(struct aw9523b_keypad *kp, int drive)
{
	u16 cfg = 0xffff;

	if (drive < 0)
		cfg &= ~kp->col_mask;
	else
		cfg &= ~BIT(kp->col_bit[drive]);
	return aw9523b_write16(kp, AW9523_CFG0, cfg);
}

static bool aw9523b_is_layer_key(struct aw9523b_keypad *kp, unsigned short keycode)
{
	for (unsigned int i = 0; i < kp->nlayer_keys; i++)
		if (kp->layer_keys[i] == keycode)
			return true;
	return false;
}

static u32 aw9523b_layer_code(struct aw9523b_keypad *kp, unsigned short keycode)
{
	for (unsigned int i = 0; i < kp->nlayer_map; i++)
		if (kp->layer_map[2 * i] == keycode)
			return kp->layer_map[2 * i + 1];
	return keycode;
}

static bool fn_navigation;
module_param(fn_navigation, bool, 0644);
MODULE_PARM_DESC(fn_navigation, "Use Fn for navigation and shortcuts, Alt for symbols");

static u32 aw9523b_fn(unsigned short key)
{
	static const u16 map[] = {
		[KEY_W] = KEY_UP, [KEY_A] = KEY_LEFT,
		[KEY_S] = KEY_DOWN, [KEY_D] = KEY_RIGHT,
		[KEY_Q] = KEY_ESC, [KEY_E] = KEY_TAB, [KEY_SPACE] = KEY_TAB,
		[KEY_BACKSPACE] = KEY_DELETE,
		[KEY_U] = KEY_HOME, [KEY_O] = KEY_END,
		[KEY_Y] = KEY_PAGEUP, [KEY_H] = KEY_PAGEDOWN,
		[KEY_T] = KEY_LEFTBRACE, [KEY_G] = KEY_RIGHTBRACE,
		[KEY_B] = KEY_BACKSLASH, [KEY_N] = KEY_GRAVE,
		[KEY_M] = KEY_SEMICOLON, [KEY_P] = KEY_EQUAL,
	};

	if (key < ARRAY_SIZE(map) && map[key])
		return map[key];
	if ((key >= KEY_Q && key <= KEY_P) ||
	    (key >= KEY_A && key <= KEY_L) ||
	    (key >= KEY_Z && key <= KEY_M))
		return AW9523_LAYER_CTRL | key;
	return key;
}

/* Several physical keys can share a synthetic modifier or output key. */
static void aw9523b_send(struct aw9523b_keypad *kp, unsigned short key, bool down)
{
	if (!key || key > KEY_MAX)
		return;
	if (down) {
		if (!kp->refs[key]++)
			input_report_key(kp->input, key, 1);
	} else if (kp->refs[key] && !--kp->refs[key]) {
		input_report_key(kp->input, key, 0);
	}
}

static u32 aw9523b_output(struct aw9523b_keypad *kp, unsigned short key)
{
	if (key == KEY_LEFTSHIFT || key == KEY_RIGHTSHIFT)
		return key;
	if (kp->fn_held && kp->layer_held)
		return AW9523_LAYER_CTRL | key;
	if (kp->fn_held)
		return aw9523b_fn(key);
	if (kp->layer_held)
		return aw9523b_layer_code(kp, key);
	return key;
}

/*
 * Report one key. A layer key only switches the layer; another key sends its
 * layer symbol while one is held. A release always ends what its press sent,
 * whichever key is let go first.
 */
static void aw9523b_report(struct aw9523b_keypad *kp, unsigned int code, bool down)
{
	struct input_dev *input = kp->input;
	unsigned short keycode = kp->keycodes[code];
	u32 out;

	/*
	 * Without fn_navigation Fn is what the device tree makes of it. How it
	 * was pressed decides its release: the parameter may change in between.
	 */
	if (keycode == KEY_FN) {
		if (down && READ_ONCE(fn_navigation)) {
			kp->fn_held++;
			return;
		}
		if (!down && kp->fn_held && !kp->sent[code]) {
			kp->fn_held--;
			return;
		}
	}

	if (aw9523b_is_layer_key(kp, keycode)) {
		if (down)
			kp->layer_held++;
		else if (kp->layer_held)
			kp->layer_held--;
		return;
	}

	if (keycode == KEY_LEFTSHIFT || keycode == KEY_RIGHTSHIFT) {
		if (down) {
			kp->shift_used = false;
		} else if (!kp->shift_used) {
			if (kp->shift_tap &&
			    time_before(jiffies, kp->shift_tap + msecs_to_jiffies(AW9523_DOUBLE_TAP_MS))) {
				input_report_key(input, KEY_CAPSLOCK, 1);
				input_report_key(input, KEY_CAPSLOCK, 0);
				kp->shift_tap = 0;
			} else {
				kp->shift_tap = jiffies;
			}
		}
	} else if (down) {
		kp->shift_used = true;
		kp->shift_tap = 0;
	}

	if (down) {
		out = aw9523b_output(kp, keycode);
		kp->sent[code] = out;
		if (out & AW9523_LAYER_CTRL)
			aw9523b_send(kp, KEY_LEFTCTRL, true);
		if (out & AW9523_LAYER_SHIFT)
			aw9523b_send(kp, KEY_LEFTSHIFT, true);
		aw9523b_send(kp, out & ~AW9523_LAYER_FLAGS, true);
	} else {
		out = kp->sent[code];
		kp->sent[code] = 0;
		aw9523b_send(kp, out & ~AW9523_LAYER_FLAGS, false);
		if (out & AW9523_LAYER_SHIFT)
			aw9523b_send(kp, KEY_LEFTSHIFT, false);
		if (out & AW9523_LAYER_CTRL)
			aw9523b_send(kp, KEY_LEFTCTRL, false);
	}
}

static int aw9523b_parse_layer(struct aw9523b_keypad *kp, struct device *dev)
{
	int n;

	n = device_property_count_u32(dev, "linux,layer-keys");
	if (n <= 0)
		return 0;
	if (n > AW9523_MAX_LAYER_KEYS)
		return dev_err_probe(dev, -EINVAL, "too many linux,layer-keys\n");
	device_property_read_u32_array(dev, "linux,layer-keys", kp->layer_keys, n);
	kp->nlayer_keys = n;

	n = device_property_count_u32(dev, "linux,layer-keymap");
	if (n < 0)
		n = 0;
	if (n % 2 || n > 2 * AW9523_MAX_LAYER_MAP)
		return dev_err_probe(dev, -EINVAL, "bad linux,layer-keymap\n");
	device_property_read_u32_array(dev, "linux,layer-keymap", kp->layer_map, n);
	kp->nlayer_map = n / 2;

	for (unsigned int i = 0; i < kp->nlayer_map; i++) {
		u32 to = kp->layer_map[2 * i + 1];

		if ((to & ~AW9523_LAYER_SHIFT) >= KEY_MAX)
			return dev_err_probe(dev, -EINVAL, "bad layer key %u\n", to);
		input_set_capability(kp->input, EV_KEY, to & ~AW9523_LAYER_SHIFT);
	}
	input_set_capability(kp->input, EV_KEY, KEY_LEFTSHIFT);
	return 0;
}

static void aw9523b_set_extra_keys(struct aw9523b_keypad *kp)
{
	static const unsigned short extra[] = {
		KEY_CAPSLOCK, KEY_LEFTCTRL, KEY_ESC, KEY_TAB, KEY_DELETE,
		KEY_HOME, KEY_END, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
		KEY_PAGEUP, KEY_PAGEDOWN, KEY_LEFTBRACE, KEY_RIGHTBRACE,
		KEY_BACKSLASH, KEY_GRAVE, KEY_SEMICOLON, KEY_EQUAL,
	};

	for (unsigned int i = 0; i < ARRAY_SIZE(extra); i++)
		input_set_capability(kp->input, EV_KEY, extra[i]);
}

/*
 * Resolve each snapshot independently of electrical column order.
 * End previous chords before new ones, pressing modifiers first and
 * releasing them last. A held key keeps its original output on release.
 */
static void aw9523b_apply(struct aw9523b_keypad *kp, u16 *next)
{
	for (int pass = 0; pass < 4; pass++) {
		for (unsigned int c = 0; c < kp->ncols; c++) {
			u16 changed = next[c] ^ kp->state[c];

			while (changed) {
				unsigned int r = __ffs(changed);
				unsigned int code = MATRIX_SCAN_CODE(r, c,
							     get_count_order(AW9523_MAX_COLS));
				unsigned short key = kp->keycodes[code];
				bool down = next[c] & BIT(r);
				bool mod = key == KEY_LEFTSHIFT || key == KEY_RIGHTSHIFT ||
					   key == KEY_FN || aw9523b_is_layer_key(kp, key);
				int order = down ? 3 - mod : mod;

				changed &= changed - 1;
				if (order != pass)
					continue;
				input_event(kp->input, EV_MSC, MSC_SCAN, code);
				aw9523b_report(kp, code, down);
			}
		}
	}
	memcpy(kp->state, next, kp->ncols * sizeof(*next));
	input_sync(kp->input);
}

/* Return true while the matrix may still contain a pressed key. */
static bool aw9523b_scan_locked(struct aw9523b_keypad *kp)
{
	u16 next[AW9523_MAX_COLS] = {};
	unsigned int c, r;
	u16 in, rows, active = 0;
	int ret, restore;

	/*
	 * Driving one column at a time changes the row inputs whenever a key
	 * is held, which would re-raise the interrupt: mask it while scanning.
	 */
	ret = aw9523b_write16(kp, AW9523_INT0, 0xffff);
	for (c = 0; !ret && c < kp->ncols; c++) {
		ret = aw9523b_drive(kp, c);
		if (!ret)
			ret = aw9523b_read16(kp, AW9523_IN0, &in);
		if (ret)
			break;

		rows = 0;
		for (r = 0; r < kp->nrows; r++)
			if (!(in & BIT(kp->row_bit[r])))
				rows |= BIT(r);
		active |= rows;
		next[c] = rows;
	}
	if (!ret)
		aw9523b_apply(kp, next);

	/* Also catch a press after its column was sampled but before rearming. */
	restore = aw9523b_drive(kp, -1);
	if (!restore)
		restore = aw9523b_read16(kp, AW9523_IN0, &in);
	if (aw9523b_write16(kp, AW9523_INT0, (u16)~kp->row_mask) || ret || restore) {
		dev_err_ratelimited(&kp->client->dev, "matrix scan failed, retrying\n");
		return true;
	}

	return active || (~in & kp->row_mask);
}

/*
 * With all columns low the IRQ sees the OR of the switches on each row.
 * Rolling between two keys on that row can hide both the second press
 * and the first release. Keep sampling until a complete scan and the
 * at-rest inputs both agree the keyboard is idle.
 */
static void aw9523b_scan(struct aw9523b_keypad *kp)
{
	guard(mutex)(&kp->lock);
	if (kp->suspended)
		return;

	if (aw9523b_scan_locked(kp) && kp->client->irq > 0)
		mod_delayed_work(system_freezable_wq, &kp->rescan,
				 msecs_to_jiffies(AW9523_RESCAN_MS));
}

static void aw9523b_rescan(struct work_struct *work)
{
	struct aw9523b_keypad *kp = container_of(to_delayed_work(work),
						 struct aw9523b_keypad, rescan);

	aw9523b_scan(kp);
}

static irqreturn_t aw9523b_irq(int irq, void *data)
{
	struct aw9523b_keypad *kp = data;

	usleep_range(3000, 4000);	/* debounce */
	aw9523b_scan(kp);
	return IRQ_HANDLED;
}

static void aw9523b_poll(struct input_dev *input)
{
	aw9523b_scan(input_get_drvdata(input));
}

static int aw9523b_hw_init(struct aw9523b_keypad *kp)
{
	u16 in;
	int ret;

	ret = i2c_smbus_read_byte_data(kp->client, AW9523_ID);
	if (ret < 0)
		return ret;
	if (ret != AW9523_ID_VAL)
		return dev_err_probe(&kp->client->dev, -ENODEV, "unexpected ID 0x%02x\n", ret);

	ret = i2c_smbus_write_byte_data(kp->client, AW9523_SWRST, 0);
	if (ret)
		return ret;
	usleep_range(1000, 2000);

	/* GPIO mode on all pins, P0 push-pull, output latches low. */
	ret = aw9523b_write16(kp, AW9523_LEDMODE0, 0xffff);
	if (!ret)
		ret = i2c_smbus_write_byte_data(kp->client, AW9523_GCR, BIT(4));
	if (!ret)
		ret = aw9523b_write16(kp, AW9523_OUT0, 0x0000);
	if (!ret)
		ret = aw9523b_drive(kp, -1);
	/* Interrupt on row changes only (0 = enabled). */
	if (!ret)
		ret = aw9523b_write16(kp, AW9523_INT0, (u16)~kp->row_mask);
	if (!ret)
		ret = aw9523b_read16(kp, AW9523_IN0, &in);
	return ret;
}

static int aw9523b_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct aw9523b_keypad *kp;
	struct gpio_desc *reset;
	struct input_dev *input;
	u32 mask;
	int ret, i;

	kp = devm_kzalloc(dev, sizeof(*kp), GFP_KERNEL);
	if (!kp)
		return -ENOMEM;
	kp->client = client;
	i2c_set_clientdata(client, kp);
	mutex_init(&kp->lock);

	kp->row_mask = device_property_read_u32(dev, "awinic,row-mask", &mask) ? 0x01ff : mask;
	kp->col_mask = device_property_read_u32(dev, "awinic,col-mask", &mask) ? 0xfe00 : mask;
	if (kp->row_mask & kp->col_mask)
		return dev_err_probe(dev, -EINVAL, "row and column masks overlap\n");
	for (i = 0; i < 16; i++) {
		if (kp->row_mask & BIT(i))
			kp->row_bit[kp->nrows++] = i;
		if (kp->col_mask & BIT(i))
			kp->col_bit[kp->ncols++] = i;
	}

	ret = devm_regulator_get_enable_optional(dev, "vio");
	if (ret && ret != -ENODEV)
		return dev_err_probe(dev, ret, "cannot enable vio supply\n");

	reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(reset))
		return dev_err_probe(dev, PTR_ERR(reset), "cannot get reset gpio\n");
	if (reset) {
		usleep_range(1000, 2000);
		gpiod_set_value_cansleep(reset, 0);
		usleep_range(5000, 6000);
	}

	ret = aw9523b_hw_init(kp);
	if (ret)
		return dev_err_probe(dev, ret, "chip init failed\n");

	input = devm_input_allocate_device(dev);
	if (!input)
		return -ENOMEM;
	kp->input = input;
	input->name = "AW9523B keyboard";
	input->phys = "aw9523b/input0";
	input->id.bustype = BUS_I2C;
	input_set_drvdata(input, kp);

	ret = matrix_keypad_build_keymap(NULL, NULL, kp->nrows, AW9523_MAX_COLS,
					 kp->keycodes, input);
	if (ret)
		return dev_err_probe(dev, ret, "bad keymap\n");
	input_set_capability(input, EV_MSC, MSC_SCAN);
	__set_bit(EV_REP, input->evbit);

	ret = aw9523b_parse_layer(kp, dev);
	if (ret)
		return ret;
	aw9523b_set_extra_keys(kp);

	if (client->irq <= 0) {
		ret = input_setup_polling(input, aw9523b_poll);
		if (ret)
			return ret;
		input_set_poll_interval(input, AW9523_POLL_MS);
	}

	ret = input_register_device(input);
	if (ret)
		return ret;

	if (client->irq > 0) {
		/* On detach, free the IRQ before cancelling work and dropping input. */
		ret = devm_delayed_work_autocancel(dev, &kp->rescan, aw9523b_rescan);
		if (ret)
			return ret;

		ret = devm_request_threaded_irq(dev, client->irq, NULL, aw9523b_irq,
						IRQF_ONESHOT, dev_name(dev), kp);
		if (ret)
			return dev_err_probe(dev, ret, "cannot request irq\n");

		/* A key held during probe may already have been latched. */
		aw9523b_scan(kp);
	}

	dev_info(dev, "%ux%u matrix, %s\n", kp->nrows, kp->ncols,
		 client->irq > 0 ? "interrupt driven" : "polled");
	return 0;
}

static int aw9523b_suspend(struct device *dev)
{
	struct aw9523b_keypad *kp = dev_get_drvdata(dev);

	scoped_guard(mutex, &kp->lock)
		kp->suspended = true;

	if (kp->client->irq > 0)
		cancel_delayed_work_sync(&kp->rescan);
	return 0;
}

static int aw9523b_resume(struct device *dev)
{
	struct aw9523b_keypad *kp = dev_get_drvdata(dev);

	scoped_guard(mutex, &kp->lock)
		kp->suspended = false;

	if (kp->client->irq > 0)
		aw9523b_scan(kp);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(aw9523b_pm_ops, aw9523b_suspend, aw9523b_resume);

static const struct of_device_id aw9523b_keypad_of_match[] = {
	{ .compatible = "awinic,aw9523b-keypad" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, aw9523b_keypad_of_match);

static struct i2c_driver aw9523b_keypad_driver = {
	.driver = {
		.name = "aw9523b-keypad",
		.pm = pm_sleep_ptr(&aw9523b_pm_ops),
		.of_match_table = aw9523b_keypad_of_match,
	},
	.probe = aw9523b_probe,
};
module_i2c_driver(aw9523b_keypad_driver);

MODULE_DESCRIPTION("Awinic AW9523B key matrix scanner");
MODULE_LICENSE("GPL");
