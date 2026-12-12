// SPDX-License-Identifier: GPL-2.0-only
/*
 * Broadcom BCM47765 GNSS receiver, SSI transport over SPI.
 *
 * Wire protocol derived from Google's BCM47765 driver, originally
 * Copyright 2015 Broadcom Corporation.
 */

#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/gnss.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/iopoll.h>
#include <linux/kfifo.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/spi/spi.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>

#define BCM47765_SSI_STREAM	0x50	/* full duplex, 16-bit length */
#define BCM47765_SSI_HEADER	3	/* command/status and LE16 length */
#define BCM47765_RX_CHUNK	512
#define BCM47765_RX_BUDGET	8
#define BCM47765_WAKE_US	200000
#define BCM47765_CREDIT_POLLS	200	/* ~0.5 s of 2-3 ms polls */
#define BCM47765_POLL_MS	4	/* retry while the read FIFO is full */
#define BCM47765_TX_CHUNK	60	/* Stay below stock's 64-byte DMA threshold. */
#define BCM47765_PZC_ERROR	BIT(6)

struct bcm47765 {
	struct spi_device *spi;
	struct gnss_device *gnss;
	struct gpio_desc *standby;
	struct gpio_desc *host_req;
	struct gpio_desc *mcu_req;
	struct gpio_desc *mcu_resp;
	struct mutex lock;
	struct mutex io_lock;
	struct delayed_work poll;
	bool rx_paused;		/* IRQ held off until the read FIFO has room */
	bool opened;
	bool fault;
	u8 *tx;
	u8 *rx;
};

static int bcm47765_wake(struct bcm47765 *bcm)
{
	int level, ret;

	gpiod_set_value_cansleep(bcm->mcu_req, 1);
	ret = read_poll_timeout(gpiod_get_value_cansleep, level, level != 0,
				1000, BCM47765_WAKE_US, false, bcm->mcu_resp);
	return ret ? ret : min(level, 0);
}

static int bcm47765_exchange(struct bcm47765 *bcm, unsigned int len)
{
	struct spi_transfer xfer = {
		.tx_buf = bcm->tx,
		.rx_buf = bcm->rx,
		.bits_per_word = 8,
		.len = len,
	};

	return spi_sync_transfer(bcm->spi, &xfer, 1);
}

/*
 * Free space in the GNSS core read FIFO. We are its only producer, so the
 * value can only grow under us. Bytes we do not clock stay on the chip.
 */
static unsigned int bcm47765_room(struct bcm47765 *bcm)
{
	return kfifo_avail(&bcm->gnss->read_fifo);
}

static int bcm47765_receive(struct bcm47765 *bcm)
{
	unsigned int available, room;
	int ret;

	/* The zero TX length both queries and clocks RX without an SSI write. */
	ret = bcm47765_exchange(bcm, BCM47765_SSI_HEADER);
	if (ret)
		return ret;
	available = get_unaligned_le16(bcm->rx + 1);
	if (available == U16_MAX)
		return -EPROTO;
	if (!available)
		return -ENODATA;

	room = bcm47765_room(bcm);
	if (!room)
		return -ENOBUFS;
	available = min3(available, (unsigned int)BCM47765_RX_CHUNK, room);
	ret = bcm47765_exchange(bcm, BCM47765_SSI_HEADER + available);
	if (ret)
		return ret;
	if (get_unaligned_le16(bcm->rx + 1) == U16_MAX)
		return -EPROTO;
	available = min_t(unsigned int, available, get_unaligned_le16(bcm->rx + 1));
	if (!available)
		return -EPROTO;

	if (gnss_insert_raw(bcm->gnss, bcm->rx + BCM47765_SSI_HEADER,
			    available) != available)
		return -ENOSPC;
	return 0;
}

/* Caller owns io_lock. Keep the IRQ stopped until the device is closed. */
static void bcm47765_fault(struct bcm47765 *bcm, int ret)
{
	disable_irq_nosync(bcm->spi->irq);
	bcm->fault = true;
	gpiod_set_value_cansleep(bcm->standby, 1);
	dev_warn(&bcm->spi->dev, "SSI stopped: %d\n", ret);
}

/*
 * Caller owns io_lock. The read FIFO is full: hold the IRQ off and let the
 * worker drain the chip once the reader has made room.
 */
static void bcm47765_pause(struct bcm47765 *bcm)
{
	if (!bcm->rx_paused) {
		disable_irq_nosync(bcm->spi->irq);
		bcm->rx_paused = true;
	}
	mod_delayed_work(system_dfl_wq, &bcm->poll, msecs_to_jiffies(BCM47765_POLL_MS));
}

static int bcm47765_write_raw(struct gnss_device *gnss, const unsigned char *buf,
			      size_t count)
{
	static const unsigned int block_sizes[] = { 32, 256, 2048, 16384 };
	struct bcm47765 *bcm = gnss_get_drvdata(gnss);
	unsigned int credit, available, sent;
	u8 status;
	int attempt, ret;

	if (!count)
		return 0;

	mutex_lock(&bcm->lock);
	mutex_lock(&bcm->io_lock);
	if (!bcm->opened || bcm->fault) {
		ret = -EIO;
		goto unlock;
	}

	ret = bcm47765_wake(bcm);
	if (ret)
		goto finish;

	/*
	 * Zero credit means the chip's RX buffer is full, or our read FIFO is.
	 * Wait for them to drain, dropping io_lock between polls so the IRQ
	 * path keeps reading and the reader can empty the FIFO. The writer
	 * blocks for at most ~0.5 s and then gets -EAGAIN.
	 */
	for (attempt = 0; ; attempt++) {
		ret = bcm47765_exchange(bcm, BCM47765_SSI_HEADER);
		if (ret)
			goto finish;
		status = bcm->rx[0];
		if (status & BCM47765_PZC_ERROR ||
		    get_unaligned_le16(bcm->rx + 1) == U16_MAX) {
			ret = -EPROTO;
			goto finish;
		}
		credit = block_sizes[(status >> 3) & 3] * (status & 7);
		/* The write clocks RX too: never take back more than the read FIFO holds. */
		credit = min(credit, bcm47765_room(bcm));
		if (credit)
			break;
		if (attempt >= BCM47765_CREDIT_POLLS) {
			dev_warn_ratelimited(&bcm->spi->dev, "SSI no credit or read room after %d polls\n",
					     attempt);
			ret = -EAGAIN;
			goto finish;
		}
		if (!attempt) {
			/* Stock re-polls once after 1-2 ms with the MCU kept awake. */
			usleep_range(1000, 2000);
			continue;
		}
		gpiod_set_value_cansleep(bcm->mcu_req, 0);
		mutex_unlock(&bcm->io_lock);
		usleep_range(2000, 3000);
		mutex_lock(&bcm->io_lock);
		if (!bcm->opened || bcm->fault) {
			ret = -EIO;
			goto unlock;
		}
		ret = bcm47765_wake(bcm);
		if (ret)
			goto finish;
	}

	sent = min_t(size_t, count, min(credit, (unsigned int)BCM47765_TX_CHUNK));
	put_unaligned_le16(sent, bcm->tx + 1);
	memcpy(bcm->tx + BCM47765_SSI_HEADER, buf, sent);
	ret = bcm47765_exchange(bcm, BCM47765_SSI_HEADER + sent);
	/* Restore a zero-length, zero-padded request for the receive path. */
	memzero_explicit(bcm->tx + 1, sent + BCM47765_SSI_HEADER - 1);
	if (ret)
		goto finish;

	available = get_unaligned_le16(bcm->rx + 1);
	if ((bcm->rx[0] & BCM47765_PZC_ERROR) || available == U16_MAX) {
		ret = -EPROTO;
		goto finish;
	}
	/* Deliver only bytes actually clocked. */
	if (min(available, sent) &&
	    gnss_insert_raw(gnss, bcm->rx + BCM47765_SSI_HEADER,
			    min(available, sent)) != min(available, sent)) {
		ret = -ENOSPC;
		goto finish;
	}
	/*
	 * The chip does not raise HOST_REQ again for bytes it already announced
	 * in this header, so drain them while it is awake.
	 */
	for (attempt = 0; available > sent && attempt < BCM47765_RX_BUDGET; attempt++) {
		ret = bcm47765_receive(bcm);
		if (ret == -ENODATA)
			break;
		if (ret == -ENOBUFS) {
			bcm47765_pause(bcm);
			break;
		}
		if (ret)
			goto finish;
	}
	ret = sent;

finish:
	gpiod_set_value_cansleep(bcm->mcu_req, 0);
	if (ret < 0 && ret != -EAGAIN)
		bcm47765_fault(bcm, ret);
unlock:
	mutex_unlock(&bcm->io_lock);
	mutex_unlock(&bcm->lock);
	return ret;
}

/*
 * Paused on a full read FIFO: once the reader has made room, drain the chip
 * until it has nothing left, then hand back to the IRQ.
 */
static void bcm47765_poll(struct work_struct *work)
{
	struct bcm47765 *bcm = container_of(to_delayed_work(work), struct bcm47765, poll);
	int i, ret;

	mutex_lock(&bcm->io_lock);
	if (!bcm->opened || bcm->fault || !bcm->rx_paused)
		goto unlock;

	ret = bcm47765_room(bcm) ? bcm47765_wake(bcm) : -ENOBUFS;
	for (i = 0; !ret && i < BCM47765_RX_BUDGET; i++)
		ret = bcm47765_receive(bcm);
	gpiod_set_value_cansleep(bcm->mcu_req, 0);
	if (!ret || ret == -ENOBUFS) {
		/* Budget spent or FIFO full again: more may be waiting. */
		mod_delayed_work(system_dfl_wq, &bcm->poll, msecs_to_jiffies(BCM47765_POLL_MS));
	} else if (ret != -ENODATA) {
		bcm47765_fault(bcm, ret);
	} else {
		bcm->rx_paused = false;
		enable_irq(bcm->spi->irq);
	}
unlock:
	mutex_unlock(&bcm->io_lock);
}

static irqreturn_t bcm47765_irq(int irq, void *data)
{
	struct bcm47765 *bcm = data;
	int i, level, ret;

	mutex_lock(&bcm->io_lock);
	if (bcm->fault)
		goto unlock;

	ret = bcm47765_wake(bcm);
	if (!ret) {
		for (i = 0; i < BCM47765_RX_BUDGET; i++) {
			level = gpiod_get_value_cansleep(bcm->host_req);
			if (level <= 0) {
				ret = level;
				break;
			}
			ret = bcm47765_receive(bcm);
			if (ret == -ENODATA)
				ret = 0;
			if (ret)
				break;
		}
		if (ret == -ENOBUFS) {
			bcm47765_pause(bcm);
			ret = 0;
		}
		/*
		 * Budget spent with HOST_REQ still high is normal while the
		 * engine streams: the level-triggered IRQ fires again.
		 */
	}
	gpiod_set_value_cansleep(bcm->mcu_req, 0);
	if (ret)
		bcm47765_fault(bcm, ret);
unlock:
	mutex_unlock(&bcm->io_lock);
	return IRQ_HANDLED;
}

static int bcm47765_open(struct gnss_device *gnss)
{
	struct bcm47765 *bcm = gnss_get_drvdata(gnss);
	int ret;

	mutex_lock(&bcm->lock);
	gpiod_set_value_cansleep(bcm->standby, 0);

	/* Give the receiver time to start after standby release. */
	fsleep(20000);

	/* The receiver may already have MCU_RESP high after standby release. */
	ret = bcm47765_wake(bcm);

	if (ret)
		dev_warn(&bcm->spi->dev,
			 "MCU wake handshake failed: %d (raw nSTANDBY=%d MCU_REQ=%d MCU_RESP=%d HOST_REQ=%d)\n",
			 ret, gpiod_get_raw_value_cansleep(bcm->standby),
			 gpiod_get_raw_value_cansleep(bcm->mcu_req),
			 gpiod_get_raw_value_cansleep(bcm->mcu_resp),
			 gpiod_get_raw_value_cansleep(bcm->host_req));

	gpiod_set_value_cansleep(bcm->mcu_req, 0);
	if (ret) {
		gpiod_set_value_cansleep(bcm->standby, 1);
	} else {
		bcm->opened = true;
		enable_irq(bcm->spi->irq);
		dev_dbg(&bcm->spi->dev, "MCU wake handshake complete\n");
	}
	mutex_unlock(&bcm->lock);

	return ret;
}

static void bcm47765_close(struct gnss_device *gnss)
{
	struct bcm47765 *bcm = gnss_get_drvdata(gnss);

	mutex_lock(&bcm->lock);
	if (bcm->opened) {
		disable_irq(bcm->spi->irq);
		cancel_delayed_work_sync(&bcm->poll);
		if (bcm->rx_paused) {
			enable_irq(bcm->spi->irq);
			bcm->rx_paused = false;
		}
		if (bcm->fault) {
			/* Remove the IRQ thread's extra disable, keeping ours. */
			enable_irq(bcm->spi->irq);
			bcm->fault = false;
		}
		gpiod_set_value_cansleep(bcm->mcu_req, 0);
		gpiod_set_value_cansleep(bcm->standby, 1);
		bcm->opened = false;
	}
	mutex_unlock(&bcm->lock);
}

static const struct gnss_operations bcm47765_gnss_ops = {
	.open = bcm47765_open,
	.close = bcm47765_close,
	.write_raw = bcm47765_write_raw,
};

static int bcm47765_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct bcm47765 *bcm;
	int ret;

	if (spi->irq <= 0)
		return dev_err_probe(dev, -EINVAL, "missing HOST_REQ interrupt\n");

	bcm = devm_kzalloc(dev, sizeof(*bcm), GFP_KERNEL);
	if (!bcm)
		return -ENOMEM;
	bcm->spi = spi;
	mutex_init(&bcm->lock);
	mutex_init(&bcm->io_lock);
	ret = devm_delayed_work_autocancel(dev, &bcm->poll, bcm47765_poll);
	if (ret)
		return ret;
	spi_set_drvdata(spi, bcm);

	bcm->standby = devm_gpiod_get(dev, "nstandby", GPIOD_OUT_HIGH);
	if (IS_ERR(bcm->standby))
		return dev_err_probe(dev, PTR_ERR(bcm->standby), "nstandby GPIO\n");
	bcm->mcu_req = devm_gpiod_get(dev, "mcu-req", GPIOD_OUT_LOW);
	if (IS_ERR(bcm->mcu_req))
		return dev_err_probe(dev, PTR_ERR(bcm->mcu_req), "MCU_REQ GPIO\n");
	bcm->mcu_resp = devm_gpiod_get(dev, "mcu-resp", GPIOD_IN);
	if (IS_ERR(bcm->mcu_resp))
		return dev_err_probe(dev, PTR_ERR(bcm->mcu_resp), "MCU_RESP GPIO\n");
	bcm->host_req = devm_gpiod_get(dev, "host-req", GPIOD_IN);
	if (IS_ERR(bcm->host_req))
		return dev_err_probe(dev, PTR_ERR(bcm->host_req), "HOST_REQ GPIO\n");

	bcm->tx = devm_kzalloc(dev, BCM47765_RX_CHUNK + BCM47765_SSI_HEADER, GFP_KERNEL);
	bcm->rx = devm_kmalloc(dev, BCM47765_RX_CHUNK + BCM47765_SSI_HEADER, GFP_KERNEL);
	if (!bcm->tx || !bcm->rx)
		return -ENOMEM;
	bcm->tx[0] = BCM47765_SSI_STREAM;

	ret = devm_request_threaded_irq(dev, spi->irq, NULL, bcm47765_irq,
					IRQF_ONESHOT | IRQF_NO_AUTOEN,
					dev_name(dev), bcm);
	if (ret)
		return dev_err_probe(dev, ret, "HOST_REQ interrupt\n");

	bcm->gnss = gnss_allocate_device(dev);
	if (!bcm->gnss)
		return -ENOMEM;
	bcm->gnss->ops = &bcm47765_gnss_ops;
	bcm->gnss->type = GNSS_TYPE_BCM;
	gnss_set_drvdata(bcm->gnss, bcm);

	ret = gnss_register_device(bcm->gnss);
	if (ret)
		gnss_put_device(bcm->gnss);

	return ret;
}

static void bcm47765_remove(struct spi_device *spi)
{
	struct bcm47765 *bcm = spi_get_drvdata(spi);

	gnss_deregister_device(bcm->gnss);
	gnss_put_device(bcm->gnss);
}

static void bcm47765_shutdown(struct spi_device *spi)
{
	struct bcm47765 *bcm = spi_get_drvdata(spi);

	bcm47765_close(bcm->gnss);
}

static int bcm47765_suspend(struct device *dev)
{
	struct bcm47765 *bcm = dev_get_drvdata(dev);
	int ret;

	/* The receiver keeps no state across sleep: its user must close it first. */
	mutex_lock(&bcm->lock);
	ret = bcm->opened ? -EBUSY : 0;
	mutex_unlock(&bcm->lock);

	return ret;
}

static DEFINE_SIMPLE_DEV_PM_OPS(bcm47765_pm_ops, bcm47765_suspend, NULL);

static const struct of_device_id bcm47765_of_match[] = {
	{ .compatible = "brcm,bcm47765" },
	{}
};
MODULE_DEVICE_TABLE(of, bcm47765_of_match);

static const struct spi_device_id bcm47765_spi_ids[] = {
	{ "bcm47765" },
	{}
};
MODULE_DEVICE_TABLE(spi, bcm47765_spi_ids);

static struct spi_driver bcm47765_driver = {
	.driver = {
		.name = "bcm47765-gnss",
		.of_match_table = bcm47765_of_match,
		.pm = pm_sleep_ptr(&bcm47765_pm_ops),
	},
	.id_table = bcm47765_spi_ids,
	.probe = bcm47765_probe,
	.remove = bcm47765_remove,
	.shutdown = bcm47765_shutdown,
};
module_spi_driver(bcm47765_driver);

MODULE_DESCRIPTION("Broadcom BCM47765 SPI GNSS transport");
MODULE_LICENSE("GPL");
