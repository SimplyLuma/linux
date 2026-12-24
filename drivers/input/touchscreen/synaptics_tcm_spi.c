// SPDX-License-Identifier: GPL-2.0-only
/*
 * Synaptics TouchComm (TCM v1) SPI touchscreen driver.
 *
 * Clean-room Linux input driver for Synaptics S3910/S3908-class controllers
 * speaking the TouchComm v1 packet protocol over SPI (no CRC / no extra RC).
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>
#include <linux/spi/spi.h>
#include <linux/unaligned.h>

#define TCM_MESSAGE_MARKER		0xa5
#define TCM_MESSAGE_PADDING		0x5a

#define TCM_STATUS_IDLE			0x00
#define TCM_STATUS_OK			0x01
#define TCM_STATUS_CONTINUED_READ	0x03

#define TCM_CMD_IDENTIFY		0x02
#define TCM_CMD_ENABLE_REPORT		0x05
#define TCM_CMD_DISABLE_REPORT		0x06
#define TCM_CMD_RUN_APP_FW		0x14
#define TCM_CMD_GET_APP_INFO		0x20
#define TCM_CMD_GET_TOUCH_REPORT_CFG	0x25

#define TCM_REPORT_IDENTIFY		0x10
#define TCM_REPORT_TOUCH		0x11

#define TCM_MODE_APPLICATION		0x01

/* Touch report configuration descriptor codes */
#define TOUCH_END			0x00
#define TOUCH_FOREACH_ACTIVE_OBJECT	0x01
#define TOUCH_FOREACH_OBJECT		0x02
#define TOUCH_FOREACH_END		0x03
#define TOUCH_PAD_TO_NEXT_BYTE		0x04
#define TOUCH_TIMESTAMP			0x05
#define TOUCH_OBJECT_N_INDEX		0x06
#define TOUCH_OBJECT_N_CLASSIFICATION	0x07
#define TOUCH_OBJECT_N_X_POSITION	0x08
#define TOUCH_OBJECT_N_Y_POSITION	0x09
#define TOUCH_OBJECT_N_Z		0x0a
#define TOUCH_OBJECT_N_X_WIDTH		0x0b
#define TOUCH_OBJECT_N_Y_WIDTH		0x0c

#define TOUCH_CLASS_LIFT		0
#define TOUCH_CLASS_FINGER		1
#define TOUCH_CLASS_GLOVED		2
#define TOUCH_CLASS_STYLUS		3
#define TOUCH_CLASS_ERASER		4
#define TOUCH_CLASS_SMALL_OBJECT	5
#define TOUCH_CLASS_PALM		6

#define TCM_MAX_MSG_SIZE		2048
#define TCM_MAX_TOUCH_CFG_SIZE		256
#define TCM_MAX_SLOTS			10

struct syna_tcm_id_info {
	u8 version;
	u8 mode;
	u8 part_number[16];
	__le32 build_id;
	__le16 max_write_size;
} __packed;

struct syna_tcm_app_info {
	__le16 version;
	__le16 status;
	__le16 static_config_size;
	__le16 dynamic_config_size;
	__le16 app_config_start_write_block;
	__le16 app_config_size;
	__le16 max_touch_report_config_size;
	__le16 max_touch_report_payload_size;
	u8 customer_config_id[16];
	__le16 max_x;
	__le16 max_y;
	__le16 max_objects;
	__le16 num_of_buttons;
	__le16 num_of_image_rows;
	__le16 num_of_image_cols;
	__le16 has_hybrid_data;
} __packed;

struct syna_tcm_spi {
	struct spi_device *spi;
	struct input_dev *input;
	struct touchscreen_properties prop;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[2];
	struct mutex io_lock;

	u8 *tx_buf;
	u8 *rx_buf;

	u8 touch_cfg[TCM_MAX_TOUCH_CFG_SIZE];
	unsigned int touch_cfg_len;
	unsigned int max_x;
	unsigned int max_y;
	unsigned int max_objects;
};

static int syna_tcm_spi_xfer(struct syna_tcm_spi *tcm, const u8 *tx, u8 *rx,
			     size_t len)
{
	struct spi_transfer xfer = {
		.tx_buf = tcm->tx_buf,
		.rx_buf = rx ? tcm->rx_buf : NULL,
		.len = len,
	};
	int ret;

	if (len > TCM_MAX_MSG_SIZE)
		return -EMSGSIZE;

	if (tx)
		memcpy(tcm->tx_buf, tx, len);
	else
		memset(tcm->tx_buf, 0x00, len);

	ret = spi_sync_transfer(tcm->spi, &xfer, 1);
	if (ret < 0)
		return ret;

	if (rx && rx != tcm->rx_buf)
		memcpy(rx, tcm->rx_buf, len);

	return 0;
}

static int syna_tcm_read_message(struct syna_tcm_spi *tcm, u8 *code_out,
				 u8 *payload, size_t max_payload,
				 size_t *len_out)
{
	size_t copy_len, msg_len, chunk, done;
	u8 hdr[4];
	u16 payload_len;
	int ret, attempt;

	for (attempt = 0; attempt < 5; attempt++) {
		ret = syna_tcm_spi_xfer(tcm, NULL, hdr, sizeof(hdr));
		if (ret < 0)
			return ret;

		if (hdr[0] == TCM_MESSAGE_MARKER)
			break;

		usleep_range(1000, 2000);
	}

	if (hdr[0] != TCM_MESSAGE_MARKER)
		return -EAGAIN;

	*code_out = hdr[1];
	payload_len = get_unaligned_le16(&hdr[2]);

	if (payload_len == 0) {
		*len_out = 0;
		return 0;
	}

	/*
	 * In TCM v1 over SPI, a continued read begins with [0xA5, 0x03]. The
	 * payload and a 1-byte 0x5A footer follow, split over several continued
	 * reads when they don't fit in one transfer. Read the message to its end
	 * even if the caller has no room for it: the controller keeps its
	 * interrupt line active until then.
	 */
	copy_len = payload ? min_t(size_t, payload_len, max_payload) : 0;
	msg_len = payload_len + 1;

	for (done = 0; done < msg_len; done += chunk) {
		chunk = min_t(size_t, msg_len - done, TCM_MAX_MSG_SIZE - 2);

		ret = syna_tcm_spi_xfer(tcm, NULL, tcm->rx_buf, chunk + 2);
		if (ret < 0)
			return ret;

		if (tcm->rx_buf[0] != TCM_MESSAGE_MARKER ||
		    tcm->rx_buf[1] != TCM_STATUS_CONTINUED_READ) {
			dev_dbg(&tcm->spi->dev,
				"Unexpected continued-read header: %02x %02x (code=0x%02x len=%u)\n",
				tcm->rx_buf[0], tcm->rx_buf[1], hdr[1], payload_len);
			return -EPROTO;
		}

		if (done < copy_len)
			memcpy(payload + done, &tcm->rx_buf[2],
			       min(chunk, copy_len - done));
	}

	/* Report what was copied: the caller's buffer may be the smaller one */
	*len_out = copy_len;

	return 0;
}

static int syna_tcm_send_cmd_poll(struct syna_tcm_spi *tcm, u8 cmd,
				  const u8 *arg, u16 arg_len,
				  u8 *resp, size_t max_resp, size_t *resp_len)
{
	u8 cmd_buf[16];
	u8 code;
	size_t len = 0;
	int ret, retry;

	if (3 + arg_len > sizeof(cmd_buf))
		return -EINVAL;

	cmd_buf[0] = cmd;
	put_unaligned_le16(arg_len, &cmd_buf[1]);
	if (arg && arg_len)
		memcpy(&cmd_buf[3], arg, arg_len);

	ret = syna_tcm_spi_xfer(tcm, cmd_buf, NULL, 3 + arg_len);
	if (ret < 0)
		return ret;

	for (retry = 0; retry < 50; retry++) {
		msleep(10);
		ret = syna_tcm_read_message(tcm, &code, resp, max_resp, &len);
		if (ret == -EAGAIN)
			continue;
		if (ret < 0)
			return ret;

		if (code == TCM_STATUS_IDLE)
			continue;

		if (code == TCM_STATUS_OK) {
			if (resp_len)
				*resp_len = len;
			return 0;
		}

		/* Skip asynchronous reports (0x10..0xFF) while waiting for reply */
		if (code >= 0x10)
			continue;

		dev_err(&tcm->spi->dev, "TCM cmd 0x%02x failed with status 0x%02x\n",
			cmd, code);
		return -EIO;
	}

	return -ETIMEDOUT;
}

static u32 syna_tcm_extract_bits(const u8 *data, size_t data_len,
				 unsigned int bit_offset, unsigned int nbits)
{
	u32 val = 0;
	unsigned int i;

	if (!nbits || nbits > 32)
		return 0;

	if ((bit_offset + nbits) > (data_len * 8))
		return 0;

	for (i = 0; i < nbits; i++) {
		unsigned int pos = bit_offset + i;

		if (data[pos >> 3] & BIT(pos & 7))
			val |= BIT(i);
	}

	return val;
}

static void syna_tcm_parse_touch_report(struct syna_tcm_spi *tcm,
					const u8 *data, size_t data_len)
{
	unsigned int cfg_idx = 0;
	unsigned int bit_off = 0;
	unsigned int total_bits = data_len * 8;
	unsigned int loop_start = 0;
	unsigned int loop_iter = 0;
	unsigned int after_loop_bits = 0;
	bool in_loop = false;
	bool active_only = false;

	int obj_idx = -1;
	int obj_class = TOUCH_CLASS_FINGER;
	int obj_x = 0, obj_y = 0, obj_z = 0, obj_wx = 0, obj_wy = 0;
	bool have_coords = false;

	/* Precompute trailing fixed bits after TOUCH_FOREACH_END (if any). */
	for (unsigned int i = 0; i < tcm->touch_cfg_len; i++) {
		u8 c = tcm->touch_cfg[i];

		if (c == TOUCH_END)
			break;
		if (c == TOUCH_FOREACH_END) {
			for (unsigned int j = i + 1; j < tcm->touch_cfg_len; j++) {
				u8 tc = tcm->touch_cfg[j];

				if (tc == TOUCH_END)
					break;
				if (tc == TOUCH_PAD_TO_NEXT_BYTE)
					continue;
				if (j + 1 < tcm->touch_cfg_len)
					after_loop_bits += tcm->touch_cfg[++j];
			}
			break;
		}
		if (c != TOUCH_FOREACH_ACTIVE_OBJECT &&
		    c != TOUCH_FOREACH_OBJECT &&
		    c != TOUCH_PAD_TO_NEXT_BYTE)
			i++;
	}

	while (cfg_idx < tcm->touch_cfg_len) {
		u8 code = tcm->touch_cfg[cfg_idx++];
		u8 bits;

		if (code == TOUCH_END)
			break;

		switch (code) {
		case TOUCH_FOREACH_ACTIVE_OBJECT:
			in_loop = true;
			active_only = true;
			loop_start = cfg_idx;
			loop_iter = 0;
			obj_idx = -1;
			obj_class = TOUCH_CLASS_FINGER;
			have_coords = false;
			break;

		case TOUCH_FOREACH_OBJECT:
			in_loop = true;
			active_only = false;
			loop_start = cfg_idx;
			loop_iter = 0;
			obj_idx = -1;
			obj_class = TOUCH_CLASS_FINGER;
			have_coords = false;
			break;

		case TOUCH_FOREACH_END:
			if (!in_loop)
				break;

			if (obj_idx < 0)
				obj_idx = loop_iter;

			if (obj_idx >= 0 && obj_idx < (int)tcm->max_objects) {
				bool active = (obj_class != TOUCH_CLASS_LIFT &&
					       obj_class != TOUCH_CLASS_PALM &&
					       have_coords);

				input_mt_slot(tcm->input, obj_idx);
				input_mt_report_slot_state(tcm->input,
							   MT_TOOL_FINGER,
							   active);
				if (active) {
					touchscreen_report_pos(tcm->input,
							       &tcm->prop,
							       obj_x, obj_y,
							       true);
					if (obj_wx || obj_wy) {
						input_report_abs(tcm->input,
								 ABS_MT_TOUCH_MAJOR,
								 max(obj_wx, obj_wy));
						input_report_abs(tcm->input,
								 ABS_MT_TOUCH_MINOR,
								 min(obj_wx, obj_wy));
					}
					if (obj_z)
						input_report_abs(tcm->input,
								 ABS_MT_PRESSURE,
								 obj_z);
				}
			}

			loop_iter++;
			obj_idx = -1;
			obj_class = TOUCH_CLASS_FINGER;
			obj_x = obj_y = obj_z = obj_wx = obj_wy = 0;
			have_coords = false;

			if (active_only) {
				if (bit_off + after_loop_bits < total_bits &&
				    loop_iter < tcm->max_objects)
					cfg_idx = loop_start;
				else
					in_loop = false;
			} else {
				if (loop_iter < tcm->max_objects &&
				    bit_off < total_bits)
					cfg_idx = loop_start;
				else
					in_loop = false;
			}
			break;

		case TOUCH_PAD_TO_NEXT_BYTE:
			bit_off = round_up(bit_off, 8);
			break;

		default:
			if (cfg_idx >= tcm->touch_cfg_len)
				break;
			bits = tcm->touch_cfg[cfg_idx++];
			if (bit_off + bits > total_bits) {
				cfg_idx = tcm->touch_cfg_len;
				break;
			}

			switch (code) {
			case TOUCH_OBJECT_N_INDEX:
				obj_idx = syna_tcm_extract_bits(data, data_len,
								bit_off, bits);
				break;
			case TOUCH_OBJECT_N_CLASSIFICATION:
				obj_class = syna_tcm_extract_bits(data, data_len,
								  bit_off, bits);
				break;
			case TOUCH_OBJECT_N_X_POSITION:
				obj_x = syna_tcm_extract_bits(data, data_len,
							      bit_off, bits);
				have_coords = true;
				break;
			case TOUCH_OBJECT_N_Y_POSITION:
				obj_y = syna_tcm_extract_bits(data, data_len,
							      bit_off, bits);
				have_coords = true;
				break;
			case TOUCH_OBJECT_N_Z:
				obj_z = syna_tcm_extract_bits(data, data_len,
							      bit_off, bits);
				break;
			case TOUCH_OBJECT_N_X_WIDTH:
				obj_wx = syna_tcm_extract_bits(data, data_len,
							       bit_off, bits);
				break;
			case TOUCH_OBJECT_N_Y_WIDTH:
				obj_wy = syna_tcm_extract_bits(data, data_len,
							       bit_off, bits);
				break;
			default:
				break;
			}

			bit_off += bits;
			break;
		}
	}

	input_mt_sync_frame(tcm->input);
	input_sync(tcm->input);
}

static irqreturn_t syna_tcm_irq_thread(int irq, void *dev_id)
{
	struct syna_tcm_spi *tcm = dev_id;
	u8 payload[512];
	u8 code = 0;
	size_t len = 0;
	int ret;

	mutex_lock(&tcm->io_lock);
	ret = syna_tcm_read_message(tcm, &code, payload, sizeof(payload), &len);
	mutex_unlock(&tcm->io_lock);

	if (ret < 0)
		return IRQ_HANDLED;

	if (code == TCM_REPORT_TOUCH && len > 0)
		syna_tcm_parse_touch_report(tcm, payload, len);

	return IRQ_HANDLED;
}

static void syna_tcm_hw_reset(struct syna_tcm_spi *tcm)
{
	if (!tcm->reset_gpio)
		return;

	gpiod_set_value_cansleep(tcm->reset_gpio, 1);
	msleep(10);
	gpiod_set_value_cansleep(tcm->reset_gpio, 0);
	msleep(200);
}

static void syna_tcm_power_off(void *data)
{
	struct syna_tcm_spi *tcm = data;

	if (tcm->reset_gpio)
		gpiod_set_value_cansleep(tcm->reset_gpio, 1);
	regulator_bulk_disable(ARRAY_SIZE(tcm->supplies), tcm->supplies);
}

static int syna_tcm_spi_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct syna_tcm_spi *tcm;
	struct syna_tcm_id_info id_info;
	struct syna_tcm_app_info app_info;
	u8 code = 0;
	u8 report_id = TCM_REPORT_TOUCH;
	size_t resp_len = 0;
	int ret;

	tcm = devm_kzalloc(dev, sizeof(*tcm), GFP_KERNEL);
	if (!tcm)
		return -ENOMEM;

	tcm->spi = spi;
	mutex_init(&tcm->io_lock);
	spi_set_drvdata(spi, tcm);

	tcm->tx_buf = devm_kzalloc(dev, TCM_MAX_MSG_SIZE, GFP_KERNEL);
	tcm->rx_buf = devm_kzalloc(dev, TCM_MAX_MSG_SIZE, GFP_KERNEL);
	if (!tcm->tx_buf || !tcm->rx_buf)
		return -ENOMEM;

	spi->mode = SPI_MODE_0;
	spi->bits_per_word = 8;
	ret = spi_setup(spi);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Failed to setup SPI\n");

	tcm->supplies[0].supply = "iovdd";
	tcm->supplies[1].supply = "avdd";
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(tcm->supplies),
				      tcm->supplies);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Failed to get regulators\n");

	tcm->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(tcm->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(tcm->reset_gpio),
				     "Failed to get reset GPIO\n");

	ret = regulator_bulk_enable(ARRAY_SIZE(tcm->supplies), tcm->supplies);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Failed to enable regulators\n");

	ret = devm_add_action_or_reset(dev, syna_tcm_power_off, tcm);
	if (ret < 0)
		return ret;

	msleep(50);
	syna_tcm_hw_reset(tcm);

	/* Read power-on IDENTIFY report, or request it explicitly. */
	memset(&id_info, 0, sizeof(id_info));
	ret = syna_tcm_read_message(tcm, &code, (u8 *)&id_info,
				    sizeof(id_info), &resp_len);
	if (ret < 0 || code != TCM_REPORT_IDENTIFY || resp_len < sizeof(id_info)) {
		ret = syna_tcm_send_cmd_poll(tcm, TCM_CMD_IDENTIFY, NULL, 0,
					     (u8 *)&id_info, sizeof(id_info),
					     &resp_len);
		if (ret < 0)
			return dev_err_probe(dev, ret,
					     "Failed to identify Synaptics TCM controller\n");
	}

	dev_info(dev, "Synaptics TCM v%u mode=0x%02x part=%.16s build=%u\n",
		 id_info.version, id_info.mode, id_info.part_number,
		 le32_to_cpu(id_info.build_id));

	if (id_info.mode != TCM_MODE_APPLICATION) {
		ret = syna_tcm_send_cmd_poll(tcm, TCM_CMD_RUN_APP_FW, NULL, 0,
					     NULL, 0, NULL);
		if (ret < 0)
			return dev_err_probe(dev, ret,
					     "Failed to switch controller to application FW\n");
		msleep(200);
	}

	memset(&app_info, 0, sizeof(app_info));
	ret = syna_tcm_send_cmd_poll(tcm, TCM_CMD_GET_APP_INFO, NULL, 0,
				     (u8 *)&app_info, sizeof(app_info),
				     &resp_len);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Failed to query TCM app info\n");

	tcm->max_x = le16_to_cpu(app_info.max_x);
	tcm->max_y = le16_to_cpu(app_info.max_y);
	tcm->max_objects = le16_to_cpu(app_info.max_objects);
	if (!tcm->max_x)
		tcm->max_x = 1439;
	if (!tcm->max_y)
		tcm->max_y = 3199;
	if (!tcm->max_objects || tcm->max_objects > TCM_MAX_SLOTS)
		tcm->max_objects = TCM_MAX_SLOTS;

	dev_info(dev, "TCM app info: max_x=%u max_y=%u max_objects=%u\n",
		 tcm->max_x, tcm->max_y, tcm->max_objects);

	ret = syna_tcm_send_cmd_poll(tcm, TCM_CMD_GET_TOUCH_REPORT_CFG, NULL, 0,
				     tcm->touch_cfg, sizeof(tcm->touch_cfg),
				     &resp_len);
	if (ret < 0)
		return dev_err_probe(dev, ret,
				     "Failed to query TCM touch report config\n");

	tcm->touch_cfg_len = min_t(size_t, resp_len, sizeof(tcm->touch_cfg));
	dev_info(dev, "TCM touch report config (%u bytes): %*ph\n",
		 tcm->touch_cfg_len, min_t(unsigned int, tcm->touch_cfg_len, 48),
		 tcm->touch_cfg);

	/*
	 * Xiaomi S3910 firmware defaults to streaming raw THP frames (0xc0)
	 * at ~120 Hz for userspace touchfeature. Disable 0xc0 so only standard
	 * TCM touch reports (0x11) are emitted.
	 */
	report_id = 0xc0;
	ret = syna_tcm_send_cmd_poll(tcm, TCM_CMD_DISABLE_REPORT, &report_id, 1,
				     NULL, 0, NULL);
	if (ret < 0)
		dev_warn(dev, "DISABLE_REPORT(0xc0) returned %d (continuing)\n", ret);

	report_id = TCM_REPORT_TOUCH;
	ret = syna_tcm_send_cmd_poll(tcm, TCM_CMD_ENABLE_REPORT, &report_id, 1,
				     NULL, 0, NULL);
	if (ret < 0)
		dev_warn(dev, "ENABLE_REPORT(0x11) returned %d (continuing)\n", ret);

	tcm->input = devm_input_allocate_device(dev);
	if (!tcm->input)
		return -ENOMEM;

	tcm->input->name = "Synaptics TCM SPI Touchscreen";
	tcm->input->id.bustype = BUS_SPI;
	tcm->input->dev.parent = dev;

	input_set_abs_params(tcm->input, ABS_MT_POSITION_X, 0, tcm->max_x, 0, 0);
	input_set_abs_params(tcm->input, ABS_MT_POSITION_Y, 0, tcm->max_y, 0, 0);
	input_set_abs_params(tcm->input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_abs_params(tcm->input, ABS_MT_TOUCH_MINOR, 0, 255, 0, 0);
	input_set_abs_params(tcm->input, ABS_MT_PRESSURE, 0, 255, 0, 0);
	touchscreen_parse_properties(tcm->input, true, &tcm->prop);

	ret = input_mt_init_slots(tcm->input, tcm->max_objects,
				  INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Failed to init MT slots\n");

	ret = input_register_device(tcm->input);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Failed to register input device\n");

	ret = devm_request_threaded_irq(dev, spi->irq, NULL,
					syna_tcm_irq_thread,
					IRQF_ONESHOT, dev_name(dev), tcm);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Failed to request touch IRQ\n");

	return 0;
}

static const struct of_device_id syna_tcm_spi_of_match[] = {
	{ .compatible = "synaptics,s3910-spi" },
	{ .compatible = "synaptics,tcm-spi" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, syna_tcm_spi_of_match);

static const struct spi_device_id syna_tcm_spi_id[] = {
	{ "s3910-spi" },
	{ "tcm-spi" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(spi, syna_tcm_spi_id);

static struct spi_driver syna_tcm_spi_driver = {
	.driver = {
		.name = "synaptics_tcm_spi",
		.of_match_table = syna_tcm_spi_of_match,
	},
	.id_table = syna_tcm_spi_id,
	.probe = syna_tcm_spi_probe,
};
module_spi_driver(syna_tcm_spi_driver);

MODULE_DESCRIPTION("Synaptics TouchComm (TCM v1) SPI touchscreen driver");
MODULE_LICENSE("GPL");
