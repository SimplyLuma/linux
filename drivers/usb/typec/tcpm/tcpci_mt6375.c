// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6375 USB Type-C port controller, used as a 5 V sink
 *
 * The port controller is a TCPCI device with its own I2C address behind the
 * MT6375 interrupt controller. It tells the charger of the same chip how much
 * current the attached source advertises on CC. Any doubt about that value
 * takes the charger back to 500 mA. A connector that is too hot stops charging.
 *
 * Not supported: Power Delivery, sourcing VBUS or VCONN, dual role, and the
 * water and foreign object detection of the chip.
 *
 * Based on the Titan 2 driver by Serlk
 *   https://github.com/Serlk/titan2-linux
 * whose structure follows tcpci_mt6370.c
 *   Copyright (C) 2022 Richtek Technology Corp.
 *   Author: ChiYuan Huang <cy_huang@richtek.com>
 * Registers, initial values and interrupt handling are from the MediaTek
 * driver tcpc_mt6375.c
 *   Copyright (c) 2020 MediaTek Inc.
 * as published by Nothing for the CMF Phone 1.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/cleanup.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/iopoll.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeirq.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/string.h>
#include <linux/time64.h>
#include <linux/timekeeping.h>
#include <linux/usb/tcpci.h>
#include <linux/usb/tcpm.h>
#include <linux/workqueue.h>

#define MT6375_TCPC_I2C_ADDR	0x4e
#define MT6375_VENDOR_ID	0x29cf
#define MT6375_PRODUCT_ID	0x6375

/* Vendor registers of the port controller */
#define MT6375_REG_PHYCTRL1	0x80
#define MT6375_REG_PHYCTRL2	0x81
#define MT6375_REG_PHYCTRL3	0x82
#define MT6375_REG_PHYCTRL7	0x86
#define MT6375_REG_VCONCTRL3	0x8c
#define MT6375_REG_SYSCTRL1	0x8f
#define MT6375_REG_SYSCTRL2	0x90
#define MT6375_REG_MTMASK1	0x91
#define MT6375_REG_MTINT1	0x98
#define MT6375_REG_MTST1	0x9f
#define MT6375_REG_PHYCTRL9	0xac
#define MT6375_REG_SYSCTRL3	0xb0
#define MT6375_REG_TCPCCTRL1	0xb1
#define MT6375_REG_TCPCCTRL2	0xb2
#define MT6375_REG_TCPCCTRL3	0xb3
#define MT6375_REG_HILOCTRL9	0xc8
#define MT6375_REG_SHIELDCTRL1	0xca
#define MT6375_REG_TYPECOTPCTRL	0xcd

/* SYSCTRL2 */
#define MT6375_BMCIOOSC_EN	BIT(0)
#define MT6375_VBUSDET_EN	BIT(1)
/* SYSCTRL3 */
#define MT6375_SWRESET		BIT(0)
/* SHIELDCTRL1 */
#define MT6375_OPEN40MS_EN	BIT(4)
/* TYPECOTPCTRL */
#define MT6375_TYPECOTP_FWEN	BIT(2)

/* MTMASK1 and MTINT1 are events, MTST1 holds the state behind them */
#define MT6375_WAKEUP		BIT(0)
#define MT6375_VBUS80		BIT(1)	/* VBUS below 0.8 V */
#define MT6375_TYPECOTP		BIT(2)
#define MT6375_VBUSVALID	BIT(5)
#define MT6375_VBUS_STATE	(MT6375_VBUSVALID | MT6375_VBUS80 | MT6375_TYPECOTP)

#define MT6375_NUM_VEND_INT	7

/* The PMU bank of the parent latches the port controller interrupt */
#define MT6375_PMU_REG_EVT15	0xdf
#define MT6375_PMU_PD_EVT	BIT(0)

/* ALERT: a vendor event */
#define MT6375_ALERT_VENDOR	BIT(15)

/* TCPC_CTRL: the TCPCI watchdog, which this driver does not service */
#define MT6375_TCPC_CTRL_WDT_EN	BIT(5)

/* TCPC_FAULT_STATUS without the note that a reset has taken place */
#define MT6375_FAULTS		((u8)~TCPC_FAULT_STATUS_ALL_REG_RST_TO_DEFAULT)

#define MT6375_RD_RD		(FIELD_PREP_CONST(TCPC_ROLE_CTRL_CC1, TCPC_ROLE_CTRL_CC_RD) | \
				 FIELD_PREP_CONST(TCPC_ROLE_CTRL_CC2, TCPC_ROLE_CTRL_CC_RD))

#define MT6375_DEFAULT_MA	500

/* tCCDebounce minimum of 100 ms and some margin */
#define MT6375_RP_SETTLE_MS	150
/* Time for CC to settle after the charger has seen VBUS */
#define MT6375_ATTACH_MS	200
#define MT6375_MAX_DRAIN	8
/* A choice, as it is not known how long the detector takes to start */
#define MT6375_DETECTOR_START	HZ
/* Charging and more than 500 mA wait this long after the connector was too hot */
#define MT6375_COOL_DOWN_S	60

struct mt6375_tcpc {
	struct device *dev;
	struct tcpci *tcpci;
	struct tcpci_data tdata;
	struct regmap *pmu;
	struct power_supply *charger;
	struct notifier_block charger_nb;
	int charger_online;
	struct delayed_work monitor;
	struct delayed_work resample;
	struct delayed_work heat;
	struct mutex drain_lock;	/* reading and clearing the event registers */
	struct mutex lock;		/* the members below, nests in drain_lock */
	unsigned int requested_ma;	/* for the present source, 0 if there is none */
	unsigned int applied_ua;	/* last limit the charger accepted */
	bool failed;			/* no trust in the port, 500 mA until reboot */
	int hot;			/* what the charger was told, -1 for nothing yet */
	bool cooling;			/* cool again, but charging still waits */
	bool detector_on;		/* seen on at the last look */
	unsigned long detector_since;	/* jiffies when it was first seen on */
	time64_t cool_down_end;		/* in seconds since boot, with sleep */
};

/* The implemented bits of MTINT1..7, write 1 to clear */
static const u8 mt6375_vend_int_all[MT6375_NUM_VEND_INT] = {
	0x3f, 0xfd, 0xf0, 0xe3, 0xff, 0xf8, 0x3f,
};

static const u8 mt6375_vend_int_enable[MT6375_NUM_VEND_INT] = {
	MT6375_VBUS_STATE | MT6375_WAKEUP,
};

static const struct reg_sequence mt6375_tcpc_init_seq[] = {
	REG_SEQ0(TCPC_ROLE_CTRL, MT6375_RD_RD),
	/* tTCPCFilter 250 us */
	REG_SEQ0(MT6375_REG_TCPCCTRL1, 0x0a),
	/* DRP toggle cycle 51.2 ms, Rp duty (308 + 1) / 1024 */
	REG_SEQ0(MT6375_REG_TCPCCTRL2, 0x00),
	REG_SEQ0(MT6375_REG_TCPCCTRL3, 308 & 0xff),
	REG_SEQ0(MT6375_REG_TCPCCTRL3 + 1, 308 >> 8),
	/* transition toggle count 7, oscillator config 1, no RX glitch filter */
	REG_SEQ0(MT6375_REG_PHYCTRL1, 0x74),
	/* PHY CDR threshold */
	REG_SEQ0(MT6375_REG_PHYCTRL2, 0x3a),
	/* transition window 43.29 us */
	REG_SEQ0(MT6375_REG_PHYCTRL3, 0x82),
	/* BMC decoder idle time 17.982 us */
	REG_SEQ0(MT6375_REG_PHYCTRL7, 0x36),
	/* retry period 26.208 us */
	REG_SEQ0(MT6375_REG_PHYCTRL9, 0x3c),
	/* VCONN current limit mode, OCP 100 mA, analog OVP */
	REG_SEQ0(MT6375_REG_VCONCTRL3, 0x11),
	/* high/low CC filter 250 us */
	REG_SEQ0(MT6375_REG_HILOCTRL9, 0xaa),
};

static struct mt6375_tcpc *tdata_to_mt6375(struct tcpci_data *tdata)
{
	return container_of(tdata, struct mt6375_tcpc, tdata);
}

static void mt6375_set_failed(struct mt6375_tcpc *priv)
{
	guard(mutex)(&priv->lock);
	priv->failed = true;
}

/*
 * The interrupt only fires again once every event behind it is cleared, and
 * events can be latched again meanwhile. Clear them from the source to the
 * summary (fault and vendor events, ALERT, PMU) until all of them read zero.
 */
static int mt6375_drain(struct mt6375_tcpc *priv)
{
	struct regmap *rm = priv->tdata.regmap;
	u8 events[MT6375_NUM_VEND_INT];
	unsigned int pending, fault;
	__le16 alert;
	int i;

	guard(mutex)(&priv->drain_lock);

	for (i = 0; i < MT6375_MAX_DRAIN; i++) {
		if (regmap_raw_read(rm, TCPC_ALERT, &alert, sizeof(alert)) ||
		    regmap_raw_read(rm, MT6375_REG_MTINT1, events, sizeof(events)) ||
		    regmap_read(rm, TCPC_FAULT_STATUS, &fault) ||
		    regmap_read(priv->pmu, MT6375_PMU_REG_EVT15, &pending))
			return -EIO;

		pending &= MT6375_PMU_PD_EVT;
		if (!alert && !fault && !pending &&
		    !memchr_inv(events, 0, sizeof(events)))
			return 0;

		if (fault & MT6375_FAULTS) {
			dev_err(priv->dev, "fault 0x%02x, 500 mA until reboot\n", fault);
			mt6375_set_failed(priv);
		}

		if ((fault && regmap_write(rm, TCPC_FAULT_STATUS, fault)) ||
		    regmap_raw_write(rm, MT6375_REG_MTINT1, events, sizeof(events)) ||
		    (alert && regmap_raw_write(rm, TCPC_ALERT, &alert, sizeof(alert))) ||
		    (pending && regmap_write(priv->pmu, MT6375_PMU_REG_EVT15, pending)))
			return -EIO;
	}

	return -EBUSY;
}

static int mt6375_tcpc_reset(struct regmap *rm)
{
	unsigned int val;
	int ret;

	ret = regmap_write(rm, MT6375_REG_SYSCTRL3, MT6375_SWRESET);
	if (ret)
		return ret;

	/* The chip needs 1 to 2 ms after the reset command. */
	usleep_range(1000, 2000);

	return regmap_read_poll_timeout(rm, TCPC_POWER_STATUS, val,
					!(val & TCPC_POWER_STATUS_UNINIT),
					1000, 50000);
}

static int mt6375_tcpc_setup(struct regmap *rm)
{
	int ret;

	ret = regmap_multi_reg_write(rm, mt6375_tcpc_init_seq,
				     ARRAY_SIZE(mt6375_tcpc_init_seq));
	if (ret)
		return ret;

	/* CC open for 40 ms when the PMIC sees system undervoltage */
	ret = regmap_set_bits(rm, MT6375_REG_SHIELDCTRL1, MT6375_OPEN40MS_EN);
	if (ret)
		return ret;

	/* CC status alert when Looking4Connection changes */
	ret = regmap_set_bits(rm, TCPC_TCPC_CTRL, TCPC_TCPC_CTRL_EN_LK4CONN_ALRT);
	if (ret)
		return ret;

	/* The bleed discharge costs about 2 mA. */
	ret = regmap_clear_bits(rm, TCPC_POWER_CTRL, TCPC_POWER_CTRL_BLEED_DISCHARGE);
	if (ret)
		return ret;

	/* shipping mode off, auto idle on, idle timeout 6.4 ms */
	ret = regmap_write(rm, MT6375_REG_SYSCTRL1, 0xb8);
	if (ret)
		return ret;
	usleep_range(1000, 2000);

	return regmap_set_bits(rm, MT6375_REG_TYPECOTPCTRL, MT6375_TYPECOTP_FWEN);
}

/* VBUS comes from the vendor events, so the standard POWER_STATUS is masked. */
static int mt6375_tcpc_setup_events(struct regmap *rm)
{
	__le16 all = cpu_to_le16(0xffff);
	int ret;

	ret = regmap_write(rm, TCPC_POWER_STATUS_MASK, 0);
	if (ret)
		return ret;

	ret = regmap_raw_write(rm, MT6375_REG_MTINT1, mt6375_vend_int_all,
			       sizeof(mt6375_vend_int_all));
	if (ret)
		return ret;

	ret = regmap_raw_write(rm, TCPC_ALERT, &all, sizeof(all));
	if (ret)
		return ret;

	return regmap_raw_write(rm, MT6375_REG_MTMASK1, mt6375_vend_int_enable,
				sizeof(mt6375_vend_int_enable));
}

static int mt6375_init_port(struct tcpci *tcpci, struct tcpci_data *tdata)
{
	struct mt6375_tcpc *priv = tdata_to_mt6375(tdata);
	__le16 mask = cpu_to_le16(MT6375_ALERT_VENDOR | TCPC_ALERT_CC_STATUS);
	struct regmap *rm = tdata->regmap;
	unsigned int ctrl;
	int ret;

	/* The port manager registers the port even if this fails. */
	ret = mt6375_tcpc_reset(rm);
	if (!ret)
		ret = mt6375_tcpc_setup(rm);
	if (!ret)
		ret = mt6375_tcpc_setup_events(rm);
	if (ret) {
		dev_err(priv->dev, "failed to set up the port: %d, 500 mA until reboot\n", ret);
		mt6375_set_failed(priv);
		return ret;
	}

	if (regmap_read(rm, TCPC_TCPC_CTRL, &ctrl) || (ctrl & MT6375_TCPC_CTRL_WDT_EN)) {
		dev_err(priv->dev, "watchdog on or unreadable, 500 mA until reboot\n");
		mt6375_set_failed(priv);
	}

	ret = regmap_raw_write(rm, TCPC_ALERT_MASK, &mask, sizeof(mask));
	if (!ret)
		ret = mt6375_drain(priv);
	if (ret) {
		dev_err(priv->dev, "failed to enable events: %d, 500 mA until reboot\n", ret);
		mt6375_set_failed(priv);
	}

	return ret;
}

static int mt6375_set_sink_rd(struct tcpci *tcpci, struct tcpci_data *tdata)
{
	struct mt6375_tcpc *priv = tdata_to_mt6375(tdata);
	struct regmap *rm = tdata->regmap;
	unsigned int role;
	int ret;

	/* VBUS detection and the BMC oscillator on: low power mode off */
	ret = regmap_write(rm, MT6375_REG_SYSCTRL2,
			   MT6375_VBUSDET_EN | MT6375_BMCIOOSC_EN);
	if (!ret)
		ret = regmap_set_bits(rm, TCPC_TCPC_CTRL,
				      TCPC_TCPC_CTRL_EN_LK4CONN_ALRT);
	if (!ret)
		ret = regmap_write(rm, TCPC_ROLE_CTRL, MT6375_RD_RD);
	/* Only checks that the chip still answers. */
	if (!ret)
		ret = regmap_read(rm, TCPC_ROLE_CTRL, &role);
	if (!ret)
		ret = mt6375_drain(priv);
	if (ret) {
		dev_err(priv->dev, "failed to apply Rd: %d, 500 mA until reboot\n", ret);
		mt6375_set_failed(priv);
	}

	return ret;
}

/*
 * VBUS valid, not below 0.8 V, and no overtemperature at the connector, now or
 * within the last minute. The port manager takes the source for gone until then
 * and attaches it again afterwards, which brings back its current limit.
 */
static bool mt6375_vbus_ok(struct mt6375_tcpc *priv, unsigned int st)
{
	return (st & MT6375_VBUS_STATE) == MT6375_VBUSVALID &&
	       ktime_get_boottime_seconds() >= READ_ONCE(priv->cool_down_end);
}

static int mt6375_get_vbus(struct tcpci *tcpci, struct tcpci_data *tdata)
{
	unsigned int st;

	if (regmap_read(tdata->regmap, MT6375_REG_MTST1, &st))
		return 0;

	return mt6375_vbus_ok(tdata_to_mt6375(tdata), st);
}

/* The charger input takes VBUS on its own, there is nothing to switch. */
static int mt6375_set_vbus(struct tcpci *tcpci, struct tcpci_data *tdata,
			   bool source, bool sink)
{
	return source ? -EOPNOTSUPP : 1;
}

/* Called with priv->lock held. A limit of 0 means that the source is unknown. */
static int mt6375_apply_limit(struct mt6375_tcpc *priv, unsigned int ua)
{
	union power_supply_propval val = { .intval = ua };
	int ret;

	ret = power_supply_set_property(priv->charger,
					POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT, &val);
	if (ret)
		dev_err_ratelimited(priv->dev, "failed to set charger limit %u uA: %d\n",
				    ua, ret);
	priv->applied_ua = ret ? 0 : ua;

	return ret;
}

/*
 * Called with priv->lock held. The detector only reports while it is on. The
 * setup may have failed before it was switched on, or the chip may have reset
 * itself. Returns -EINPROGRESS with a valid state while the detector has not
 * been on for long enough to believe that the connector is not too hot.
 */
static int mt6375_read_state(struct mt6375_tcpc *priv, unsigned int *st)
{
	struct regmap *rm = priv->tdata.regmap;
	unsigned int ctrl;
	int ret;

	ret = regmap_read(rm, MT6375_REG_TYPECOTPCTRL, &ctrl);
	if (ret)
		return ret;

	if (!(ctrl & MT6375_TYPECOTP_FWEN)) {
		priv->detector_on = false;
		ret = regmap_set_bits(rm, MT6375_REG_TYPECOTPCTRL, MT6375_TYPECOTP_FWEN);
		if (ret)
			return ret;
	}
	if (!priv->detector_on) {
		priv->detector_on = true;
		priv->detector_since = jiffies;
	}

	ret = regmap_read(rm, MT6375_REG_MTST1, st);
	if (ret || (*st & MT6375_TYPECOTP))
		return ret;

	/* It was found on at each look since then. */
	if (time_before(jiffies, priv->detector_since + MT6375_DETECTOR_START))
		return -EINPROGRESS;

	return 0;
}

/*
 * Called with priv->lock held and with the result of mt6375_read_state(). A
 * connector that cannot be read may be hot, but only a real overtemperature
 * starts the pause. Without charging the charger draws less, but the system
 * still runs from the source.
 */
static void mt6375_update_hot(struct mt6375_tcpc *priv, int err, unsigned int st)
{
	bool otp = !err && (st & MT6375_TYPECOTP);
	time64_t now = ktime_get_boottime_seconds();
	union power_supply_propval val;
	bool cooling, hot;
	int ret;

	if (otp)
		WRITE_ONCE(priv->cool_down_end, now + MT6375_COOL_DOWN_S);

	cooling = !err && !otp && now < priv->cool_down_end;
	if (cooling && !priv->cooling)
		dev_info_ratelimited(priv->dev, "connector no longer too hot, charging waits for %lld s\n",
				     priv->cool_down_end - now);
	priv->cooling = cooling;

	hot = err || otp || cooling;
	if (hot && priv->applied_ua)
		mt6375_apply_limit(priv, 0);
	if (hot == priv->hot)
		return;

	val.intval = hot ? POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE :
			   POWER_SUPPLY_CHARGE_BEHAVIOUR_AUTO;
	ret = power_supply_set_property(priv->charger,
					POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR, &val);
	if (ret) {
		dev_err_ratelimited(priv->dev, "failed to %s charging: %d\n",
				    hot ? "stop" : "allow", ret);
		return;
	}

	if (err == -EINPROGRESS)
		dev_info(priv->dev, "charging waits for the connector temperature detector\n");
	else if (err)
		dev_warn(priv->dev, "connector temperature not readable: %d, charging stopped\n",
			 err);
	else if (otp)
		dev_warn(priv->dev, "connector too hot, charging stopped\n");
	else if (hot)
		dev_warn(priv->dev, "connector still cooling down, charging stopped\n");
	else if (priv->hot > 0)
		dev_info(priv->dev, "connector temperature fine, charging allowed\n");
	priv->hot = hot;
}

static int mt6375_limit(struct mt6375_tcpc *priv, u32 max_ma, u32 mv)
{
	guard(mutex)(&priv->lock);

	cancel_delayed_work(&priv->monitor);
	priv->requested_ma = 0;
	if (priv->failed || mv != 5000)
		return mt6375_apply_limit(priv, 0);

	/* A decrease applies now, an increase once the monitor has seen it. */
	priv->requested_ma = max_ma == 3000 || max_ma == 1500 ? max_ma : MT6375_DEFAULT_MA;
	mod_delayed_work(system_freezable_wq, &priv->monitor,
			 msecs_to_jiffies(MT6375_RP_SETTLE_MS));
	if (priv->requested_ma * 1000 < priv->applied_ua)
		return mt6375_apply_limit(priv, MT6375_DEFAULT_MA * 1000);

	return 0;
}

static int mt6375_set_current_limit(struct tcpci *tcpci, struct tcpci_data *tdata,
				    u32 max_ma, u32 mv)
{
	return mt6375_limit(tdata_to_mt6375(tdata), max_ma, mv);
}

/* The current of a source on exactly one CC pin, 0 for anything else */
static unsigned int mt6375_rp_to_ma(unsigned int cc)
{
	unsigned int cc1 = FIELD_GET(TCPC_CC_STATUS_CC1, cc);
	unsigned int cc2 = FIELD_GET(TCPC_CC_STATUS_CC2, cc);

	if ((cc & TCPC_CC_STATUS_TOGGLING) || !cc1 == !cc2)
		return 0;

	switch (tcpci_to_typec_cc(cc1 ?: cc2, true)) {
	case TYPEC_CC_RP_3_0:
		return 3000;
	case TYPEC_CC_RP_1_5:
		return 1500;
	case TYPEC_CC_RP_DEF:
		return MT6375_DEFAULT_MA;
	default:
		return 0;
	}
}

/*
 * Apply the requested limit once CC has settled, then check every second for
 * as long as the source is attached that it is still what the source
 * advertises. A lost interrupt must not leave a limit of 3 A behind.
 *
 * More than 500 mA needs a connector that was just read and is not too hot. If
 * the port cannot be read, or the charger does not take a setting, the request
 * stays and is tried again: the port manager would not repeat it.
 */
static void mt6375_monitor(struct work_struct *work)
{
	struct mt6375_tcpc *priv = container_of(to_delayed_work(work),
						struct mt6375_tcpc, monitor);
	struct regmap *rm = priv->tdata.regmap;
	unsigned int cc, st = 0, ctrl, fault, ua;
	int ret;

	guard(mutex)(&priv->lock);

	if (!priv->requested_ma || priv->failed)
		return;

	ret = mt6375_read_state(priv, &st);
	mt6375_update_hot(priv, ret, st);
	if (!ret)
		ret = regmap_read(rm, TCPC_CC_STATUS, &cc);
	if (!ret)
		ret = regmap_read(rm, TCPC_TCPC_CTRL, &ctrl);
	if (!ret)
		ret = regmap_read(rm, TCPC_FAULT_STATUS, &fault);

	if (ret || (!(ctrl & MT6375_TCPC_CTRL_WDT_EN) && !(fault & MT6375_FAULTS) &&
		    mt6375_vbus_ok(priv, st) && mt6375_rp_to_ma(cc) == priv->requested_ma)) {
		ua = priv->requested_ma * 1000;
		if (ret || priv->hot ||
		    (ua != priv->applied_ua && mt6375_apply_limit(priv, ua)))
			mt6375_apply_limit(priv, 0);
		queue_delayed_work(system_freezable_wq, &priv->monitor, HZ);
		return;
	}

	dev_warn_ratelimited(priv->dev, "source changed, back to 500 mA\n");
	priv->requested_ma = 0;
	mt6375_apply_limit(priv, 0);
	tcpm_cc_change(tcpci_get_tcpm_port(priv->tcpci));
	tcpm_vbus_change(tcpci_get_tcpm_port(priv->tcpci));
}

static int mt6375_refresh(struct mt6375_tcpc *priv)
{
	struct tcpm_port *port = tcpci_get_tcpm_port(priv->tcpci);
	struct regmap *rm = priv->tdata.regmap;
	unsigned int st = 0, cc;
	int drained, ret;

	drained = mt6375_drain(priv);
	scoped_guard(mutex, &priv->lock) {
		ret = mt6375_read_state(priv, &st);
		mt6375_update_hot(priv, ret, st);
	}
	/* The detector is still starting, but the port has been read. */
	if (!ret || ret == -EINPROGRESS)
		ret = drained;
	if (!ret)
		ret = regmap_read(rm, TCPC_CC_STATUS, &cc);
	if (ret) {
		mt6375_set_failed(priv);
		dev_err_ratelimited(priv->dev, "failed to read events: %d, 500 mA until reboot\n",
				    ret);
		mt6375_limit(priv, 0, 0);
		return ret;
	}

	/* Do not wait for the port manager to notice that the source is gone. */
	if (READ_ONCE(priv->failed) || !mt6375_vbus_ok(priv, st) || !mt6375_rp_to_ma(cc))
		mt6375_limit(priv, 0, 0);

	tcpm_vbus_change(port);
	tcpm_cc_change(port);

	return 0;
}

/*
 * Look at the temperature every second for as long as the charger sees VBUS.
 * This must not depend on an interrupt, on the port manager having attached the
 * source, or on the state of the port.
 */
static void mt6375_watch_heat(struct work_struct *work)
{
	struct mt6375_tcpc *priv = container_of(to_delayed_work(work),
						struct mt6375_tcpc, heat);
	bool was_hot, hot;
	unsigned int st = 0;
	int ret;

	if (!READ_ONCE(priv->charger_online))
		return;

	scoped_guard(mutex, &priv->lock) {
		was_hot = priv->hot > 0;
		ret = mt6375_read_state(priv, &st);
		mt6375_update_hot(priv, ret, st);
		hot = priv->hot;
	}

	/* The port manager took the source for gone, it has to look again. */
	if (was_hot && !hot)
		queue_delayed_work(system_freezable_wq, &priv->resample, 0);

	queue_delayed_work(system_freezable_wq, &priv->heat, HZ);
}

static irqreturn_t mt6375_tcpc_irq(int irq, void *data)
{
	/* The line stays asserted if the events cannot be cleared. */
	if (mt6375_refresh(data))
		disable_irq_nosync(irq);

	return IRQ_HANDLED;
}

static void mt6375_resample(struct work_struct *work)
{
	struct mt6375_tcpc *priv = container_of(to_delayed_work(work),
						struct mt6375_tcpc, resample);

	mt6375_refresh(priv);
}

/*
 * The charger has its own VBUS interrupts. Look at the port again when they
 * report a change, in case the port controller has missed it.
 */
static int mt6375_charger_changed(struct notifier_block *nb, unsigned long event,
				  void *psy)
{
	struct mt6375_tcpc *priv = container_of(nb, struct mt6375_tcpc, charger_nb);
	union power_supply_propval online;

	if (psy != priv->charger || event != PSY_EVENT_PROP_CHANGED ||
	    power_supply_get_property(priv->charger, POWER_SUPPLY_PROP_ONLINE, &online))
		return NOTIFY_DONE;

	if (xchg(&priv->charger_online, online.intval) != online.intval) {
		mod_delayed_work(system_freezable_wq, &priv->resample,
				 online.intval ? msecs_to_jiffies(MT6375_ATTACH_MS) : 0);
		mod_delayed_work(system_freezable_wq, &priv->heat, 0);
	}

	return NOTIFY_OK;
}

static void mt6375_stop_resample(void *data)
{
	struct mt6375_tcpc *priv = data;

	power_supply_unreg_notifier(&priv->charger_nb);
	cancel_delayed_work_sync(&priv->heat);
	cancel_delayed_work_sync(&priv->resample);
}

/* Nothing looks at the temperature any more, so the battery must not charge. */
static void mt6375_unregister_port(void *data)
{
	union power_supply_propval val = {
		.intval = POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE,
	};
	struct mt6375_tcpc *priv = data;
	int ret;

	mt6375_set_failed(priv);
	cancel_delayed_work_sync(&priv->monitor);
	mt6375_limit(priv, 0, 0);
	ret = power_supply_set_property(priv->charger,
					POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR, &val);
	if (ret)
		dev_err(priv->dev, "failed to stop charging: %d\n", ret);
	tcpci_unregister_port(priv->tcpci);
}

static int mt6375_tcpc_check_id(struct mt6375_tcpc *priv)
{
	struct regmap *rm = priv->tdata.regmap;
	__le16 vid, pid;
	int ret;

	/* The battery is not charged without this driver, so do not give up early. */
	read_poll_timeout(regmap_raw_read, ret, !ret, 100 * USEC_PER_MSEC,
			  USEC_PER_SEC, false, rm, TCPC_VENDOR_ID, &vid, sizeof(vid));
	if (!ret)
		read_poll_timeout(regmap_raw_read, ret, !ret, 100 * USEC_PER_MSEC,
				  USEC_PER_SEC, false, rm, TCPC_PRODUCT_ID, &pid, sizeof(pid));
	if (ret)
		return dev_err_probe(priv->dev, ret, "failed to read IDs\n");

	if (le16_to_cpu(vid) != MT6375_VENDOR_ID ||
	    le16_to_cpu(pid) != MT6375_PRODUCT_ID)
		return dev_err_probe(priv->dev, -ENODEV,
				     "unexpected vendor/product 0x%04x/0x%04x\n",
				     le16_to_cpu(vid), le16_to_cpu(pid));

	return 0;
}

/* PD messages are not handled, so the port manager must not start PD. */
static int mt6375_tcpc_check_connector(struct device *dev)
{
	struct fwnode_handle *connector __free(fwnode_handle) =
		device_get_named_child_node(dev, "connector");

	if (fwnode_property_match_string(connector, "power-role", "sink") < 0 ||
	    !fwnode_property_read_bool(connector, "pd-disable"))
		return dev_err_probe(dev, -EINVAL, "only a sink without PD is supported\n");

	return 0;
}

static int mt6375_tcpc_probe(struct platform_device *pdev)
{
	static const struct regmap_config config = { .reg_bits = 8, .val_bits = 8 };
	struct device *dev = &pdev->dev;
	struct mt6375_tcpc *priv;
	struct i2c_client *client;
	int irq, ret;

	ret = mt6375_tcpc_check_connector(dev);
	if (ret)
		return ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dev = dev;
	priv->charger_online = -1;
	priv->hot = -1;
	priv->charger_nb.notifier_call = mt6375_charger_changed;
	INIT_DELAYED_WORK(&priv->monitor, mt6375_monitor);
	INIT_DELAYED_WORK(&priv->resample, mt6375_resample);
	INIT_DELAYED_WORK(&priv->heat, mt6375_watch_heat);

	ret = devm_mutex_init(dev, &priv->drain_lock);
	if (ret)
		return ret;
	ret = devm_mutex_init(dev, &priv->lock);
	if (ret)
		return ret;

	priv->pmu = dev_get_regmap(dev->parent, NULL);
	if (!priv->pmu)
		return dev_err_probe(dev, -ENODEV, "failed to get PMU regmap\n");

	priv->charger = devm_power_supply_get_by_reference(dev, "mediatek,charger");
	if (IS_ERR(priv->charger))
		return dev_err_probe(dev, PTR_ERR(priv->charger), "failed to get charger\n");
	if (!priv->charger)
		return dev_err_probe(dev, -EPROBE_DEFER, "charger not ready\n");

	client = devm_i2c_new_dummy_device(dev, to_i2c_client(dev->parent)->adapter,
					   MT6375_TCPC_I2C_ADDR);
	if (IS_ERR(client))
		return dev_err_probe(dev, PTR_ERR(client), "failed to add I2C address\n");

	priv->tdata.regmap = devm_regmap_init_i2c(client, &config);
	if (IS_ERR(priv->tdata.regmap))
		return dev_err_probe(dev, PTR_ERR(priv->tdata.regmap), "failed to init regmap\n");

	ret = mt6375_tcpc_check_id(priv);
	if (ret)
		return ret;

	irq = platform_get_irq_byname(pdev, "pd-evt");
	if (irq < 0)
		return irq;

	priv->tdata.init_port = mt6375_init_port;
	priv->tdata.get_vbus = mt6375_get_vbus;
	priv->tdata.set_sink_rd = mt6375_set_sink_rd;
	priv->tdata.set_vbus = mt6375_set_vbus;
	priv->tdata.set_current_limit = mt6375_set_current_limit;

	priv->tcpci = tcpci_register_port(dev, &priv->tdata);
	if (IS_ERR(priv->tcpci))
		return dev_err_probe(dev, PTR_ERR(priv->tcpci), "failed to register port\n");

	ret = devm_add_action_or_reset(dev, mt6375_unregister_port, priv);
	if (ret)
		return ret;

	ret = devm_request_threaded_irq(dev, irq, NULL, mt6375_tcpc_irq,
					IRQF_ONESHOT, dev_name(dev), priv);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request irq\n");

	ret = power_supply_reg_notifier(&priv->charger_nb);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, mt6375_stop_resample, priv);
	if (ret)
		return ret;
	/* The charger may have seen VBUS before the notifier was in place. */
	mt6375_charger_changed(&priv->charger_nb, PSY_EVENT_PROP_CHANGED, priv->charger);

	ret = devm_device_init_wakeup(dev);
	if (ret)
		return ret;

	return devm_pm_set_wake_irq(dev, irq);
}

static const struct of_device_id mt6375_tcpc_of_match[] = {
	{ .compatible = "mediatek,mt6375-tcpc" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6375_tcpc_of_match);

static struct platform_driver mt6375_tcpc_driver = {
	.driver = {
		.name = "mt6375-tcpc",
		.of_match_table = mt6375_tcpc_of_match,
		.suppress_bind_attrs = true,
	},
	.probe = mt6375_tcpc_probe,
};
module_platform_driver(mt6375_tcpc_driver);

MODULE_DESCRIPTION("MediaTek MT6375 USB Type-C port controller driver");
MODULE_LICENSE("GPL");
