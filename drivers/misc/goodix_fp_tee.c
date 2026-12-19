// SPDX-License-Identifier: GPL-2.0-only
/*
 * Goodix fingerprint sensor driven by a trusted app
 *
 * The sensor's SPI bus belongs to the secure world, where Goodix' trusted app
 * talks to it. Linux only powers and resets the sensor and passes on its
 * interrupt, through /dev/goodix_fp. The ioctl numbers follow Goodix' own
 * gf_spi driver.
 *
 * read() blocks until the sensor raises an interrupt not yet read and returns
 * the number of interrupts so far as a native-endian u32.
 *
 * Waking the phone from suspend on a touch is behind the device's "wake"
 * sysfs attribute: it arms enable_irq_wake() on the interrupt, and every
 * interrupt reports a wakeup event so suspend aborts when the sensor fires.
 * Ioctls that only matter to the stock HAL (SPI clock power, chip info,
 * navigation events, remove) are accepted and ignored.
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/device.h>
#include <linux/miscdevice.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/poll.h>
#include <linux/regulator/consumer.h>
#include <linux/suspend.h>
#include <linux/sysfs.h>
#include <linux/kstrtox.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/netlink.h>
#include <net/netlink.h>
#include <net/netns/generic.h>
#include <net/net_namespace.h>

#define GF_IOC_MAGIC		'g'
#define GF_IOC_INIT		_IOR(GF_IOC_MAGIC, 0, u8)
#define GF_IOC_EXIT		_IO(GF_IOC_MAGIC, 1)
#define GF_IOC_RESET		_IO(GF_IOC_MAGIC, 2)
#define GF_IOC_ENABLE_IRQ	_IO(GF_IOC_MAGIC, 3)
#define GF_IOC_DISABLE_IRQ	_IO(GF_IOC_MAGIC, 4)
#define GF_IOC_ENABLE_SPI_CLK	_IOW(GF_IOC_MAGIC, 5, u32)
#define GF_IOC_DISABLE_SPI_CLK	_IO(GF_IOC_MAGIC, 6)
#define GF_IOC_ENABLE_POWER	_IO(GF_IOC_MAGIC, 7)
#define GF_IOC_DISABLE_POWER	_IO(GF_IOC_MAGIC, 8)
#define GF_IOC_INPUT_KEY_EVENT	_IOW(GF_IOC_MAGIC, 9, u64) /* struct gf_key */
#define GF_IOC_ENTER_SLEEP_MODE	_IO(GF_IOC_MAGIC, 10)
#define GF_IOC_GET_FW_INFO	_IOR(GF_IOC_MAGIC, 11, u8)
#define GF_IOC_REMOVE		_IO(GF_IOC_MAGIC, 12)
struct gf_ioc_chip_info {	/* stock gf_spi.h, 8 bytes */
	u8 vendor_id;
	u8 mode;
	u8 operation;
	u8 reserved[5];
};
#define GF_IOC_CHIP_INFO	_IOW(GF_IOC_MAGIC, 13, struct gf_ioc_chip_info)
#define GF_IOC_NAV_EVENT	_IOW(GF_IOC_MAGIC, 14, u64)
#define GF_IOC_POWER_RESET	_IO(GF_IOC_MAGIC, 17)
#define GF_IOC_WAKELOCK_TIMEOUT_ENABLE		_IO(GF_IOC_MAGIC, 18)
#define GF_IOC_WAKELOCK_TIMEOUT_DISABLE	_IO(GF_IOC_MAGIC, 19)
#define GF_IOC_CLEAN_TOUCH_FLAG	_IO(GF_IOC_MAGIC, 20)

struct goodix_fp {
	struct device *dev;
	struct miscdevice misc;
	struct mutex lock;
	struct regulator *vdd;
	struct gpio_desc *reset;
	int irq;
	bool powered;
	bool irq_enabled;
	bool wake_on_irq;

	wait_queue_head_t wait;
	atomic_t irq_count;
	u32 read_count;
};

static u32 goodix_fp_nl_pid;

static void goodix_fp_nl_input(struct sk_buff *skb)
{
	/* The 64-bit Oplus HAL (libgf_hal_G3.so) hardcodes Device+0x18 = 25
	 * as its netlink protocol: NetlinkRoutingThread::threadLoop does
	 * socket(AF_NETLINK, SOCK_RAW, 25), binds nl_pid=getpid() and sends
	 * a 32-byte registration to the kernel, then blocks in recvmsg and
	 * hands the first payload byte (offset 0x10, after the nlmsghdr) to
	 * Device::handleNetlinkMessage(). Without a listener for protocol 25
	 * socket() fails with EPROTONOSUPPORT and the HAL's device_enable
	 * never completes. Stock (gf_netlink.c) never replies to the
	 * registration: nl_data_ready() only records nlh->nlmsg_pid so the
	 * kernel can later push events (GF_NET_EVENT_*) to the HAL. Do the
	 * same. */
	struct nlmsghdr *nlh = nlmsg_hdr(skb);

	if (skb->len >= NLMSG_SPACE(0) && nlh)
		goodix_fp_nl_pid = nlh->nlmsg_pid;
}

/* The stock kernel ships oplus_nf_hooks which registers the Goodix netlink
 * protocol (the 64-bit HAL's g_netlink_route, hardcoded 25 — see
 * goodix_fp_nl_input above) in every network namespace. Mainline lacks it,
 * and the Oplus fingerprint HAL spins retrying the netlink socket without it.
 * Register a no-op handler for protocol 25 in each netns, tracking the socket
 * in per-netns generic data so every netns (lxc containers create their own)
 * is always released on exit. A leaked kernel socket keeps nl_table[25]
 * registered with a stale ->module pointer, which makes every later
 * userspace socket(25) fail with EPROTONOSUPPORT. */
static unsigned int goodix_fp_nl_net_id;

static int goodix_fp_nl_net_init(struct net *net)
{
	struct netlink_kernel_cfg cfg = {
		.input = goodix_fp_nl_input,
	};
	struct sock *sk = netlink_kernel_create(net, 25, &cfg);

	if (IS_ERR(sk))
		return PTR_ERR(sk);
	*((struct sock **)net_generic(net, goodix_fp_nl_net_id)) = sk;
	return 0;
}

static void goodix_fp_nl_net_exit(struct net *net)
{
	struct sock **sk = net_generic(net, goodix_fp_nl_net_id);

	if (*sk) {
		netlink_kernel_release(*sk);
		*sk = NULL;
	}
}

static struct pernet_operations goodix_fp_nl_ops = {
	.init = goodix_fp_nl_net_init,
	.exit = goodix_fp_nl_net_exit,
	.id = &goodix_fp_nl_net_id,
	.size = sizeof(struct sock *),
};

/*
 * Optional netlink event push (stock gf_netlink.c pushes 1=IRQ,
 * 2/3=FB black/unblack, 6=UI_READY to the HAL's routing thread). The gfenu
 * evidence says a working stack needs none of them, so these are staged
 * candidates only: off unless a session turns them on.
 */
static bool netlink_irq_events;
module_param(netlink_irq_events, bool, 0644);
MODULE_PARM_DESC(netlink_irq_events,
		 "push netlink event 1 (IRQ) on every sensor interrupt");

static void goodix_fp_nl_push(u32 event)
{
	struct sock **sk, *sock;
	struct sk_buff *skb;
	struct nlmsghdr *nlh;
	u32 payload = event;
	gfp_t gfp = in_atomic() ? GFP_ATOMIC : GFP_KERNEL;

	if (!goodix_fp_nl_pid)
		return;

	sk = net_generic(&init_net, goodix_fp_nl_net_id);
	sock = *sk;
	if (!sock)
		return;

	skb = nlmsg_new(NLMSG_HDRLEN + sizeof(payload), gfp);
	if (!skb)
		return;

	nlh = nlmsg_put(skb, 0, 0, NLMSG_DONE, sizeof(payload), 0);
	if (!nlh) {
		nlmsg_free(skb);
		return;
	}
	memcpy(NLMSG_DATA(nlh), &payload, sizeof(payload));

	/* Stock gf_netlink.c parity: unicast to the registered pid (goodix_fp_nl_pid).
	 * The old netlink_broadcast(sock, skb, 0, 0, gfp) used group mask 0, which
	 * do_one_broadcast rejects for every socket (group - 1 underflows) -
	 * the push never delivered to anyone. */
	netlink_unicast(sock, skb, goodix_fp_nl_pid, gfp);
}

static int netlink_event_get(char *buf, const struct kernel_param *kp)
{
	return sprintf(buf, "0\n");
}

static int netlink_event_set(const char *val, const struct kernel_param *kp)
{
	unsigned long v;

	if (kstrtoul(val, 0, &v))
		return -EINVAL;

	goodix_fp_nl_push((u32)v);
	return 0;
}

static const struct kernel_param_ops netlink_event_ops = {
	.set = netlink_event_set,
	.get = netlink_event_get,
};
module_param_cb(netlink_event, &netlink_event_ops, NULL, 0644);
MODULE_PARM_DESC(netlink_event,
		 "write an event id (1 IRQ, 2/3 FB black/unblack, 6 UI_READY) to push it once");

/* Stock POWER_RESET performs a full power cycle (~80-100 ms) instead of a
 * bare reset pulse; staged as the sensor-config mismatch candidate. */
static bool power_reset_cycle;
module_param(power_reset_cycle, bool, 0644);
MODULE_PARM_DESC(power_reset_cycle,
		 "GF_IOC_POWER_RESET does a full rail power cycle like stock instead of a reset pulse");

static irqreturn_t goodix_fp_irq(int irq, void *data)
{
	struct goodix_fp *fp = data;

	atomic_inc(&fp->irq_count);
	pm_wakeup_event(fp->dev, 0);
	wake_up_interruptible(&fp->wait);

	if (netlink_irq_events)
		goodix_fp_nl_push(1);

	return IRQ_HANDLED;
}

static void goodix_fp_reset(struct goodix_fp *fp)
{
	gpiod_set_value_cansleep(fp->reset, 1);
	usleep_range(5000, 6000);
	gpiod_set_value_cansleep(fp->reset, 0);
	usleep_range(3000, 4000);
}

static int goodix_fp_power(struct goodix_fp *fp, bool on)
{
	int ret;

	if (fp->powered == on)
		return 0;

	if (on) {
		ret = regulator_enable(fp->vdd);
		if (ret)
			return ret;
		msleep(30);
		goodix_fp_reset(fp);
	} else {
		gpiod_set_value_cansleep(fp->reset, 1);
		regulator_disable(fp->vdd);
	}

	fp->powered = on;
	return 0;
}

static void goodix_fp_set_irq(struct goodix_fp *fp, bool on)
{
	if (fp->irq_enabled == on)
		return;

	if (on)
		enable_irq(fp->irq);
	else
		disable_irq(fp->irq);
	fp->irq_enabled = on;
}

static long goodix_fp_ioctl(struct file *file, unsigned int cmd,
			    unsigned long arg)
{
	struct goodix_fp *fp = container_of(file->private_data,
					    struct goodix_fp, misc);
	long ret = 0;

	mutex_lock(&fp->lock);

	switch (cmd) {
	case GF_IOC_RESET:
		goodix_fp_reset(fp);
		break;
	case GF_IOC_ENABLE_IRQ:
		goodix_fp_set_irq(fp, true);
		break;
	case GF_IOC_DISABLE_IRQ:
		goodix_fp_set_irq(fp, false);
		break;
	case GF_IOC_ENABLE_SPI_CLK:
	case GF_IOC_DISABLE_SPI_CLK:
	case GF_IOC_REMOVE:
	case GF_IOC_CHIP_INFO:
	case GF_IOC_NAV_EVENT:
	case GF_IOC_EXIT:
	case GF_IOC_INPUT_KEY_EVENT:
	case GF_IOC_ENTER_SLEEP_MODE:
	case GF_IOC_WAKELOCK_TIMEOUT_ENABLE:
	case GF_IOC_WAKELOCK_TIMEOUT_DISABLE:
	case GF_IOC_CLEAN_TOUCH_FLAG:
		/* Only the stock HAL needs these; accept and ignore */
		break;
	case GF_IOC_INIT: {
		/* Stock goodix drivers return their netlink protocol here
		 * (the HAL stores it as g_netlink_route and opens it for
		 * its netlink routing thread). Must match the protocol this
		 * driver registers (25) or the HAL gets EPROTONOSUPPORT. */
		u8 route = 25;

		if (copy_to_user((void __user *)arg, &route, sizeof(route)))
			ret = -EFAULT;
		break;
	}
	case GF_IOC_GET_FW_INFO:
		/* Stock also writes nothing back: the HAL keeps whatever it
		 * pre-initialized in the buffer (its fw_info/mode flag).
		 * Overwriting it with 0 derails the sensor config. */
		break;
	case GF_IOC_POWER_RESET:
		if (power_reset_cycle) {
			/* Stock gf_spi.c POWER_RESET: cycle the L18 rail
			 * (~80-100 ms total), not just pulse reset. */
			goodix_fp_power(fp, false);
			msleep(30);
			goodix_fp_power(fp, true);
		} else {
			goodix_fp_reset(fp);
		}
		break;
	case GF_IOC_ENABLE_POWER:
		ret = goodix_fp_power(fp, true);
		break;
	case GF_IOC_DISABLE_POWER:
		ret = goodix_fp_power(fp, false);
		break;
	default:
		ret = -ENOTTY;
	}

	mutex_unlock(&fp->lock);

	return ret;
}

static ssize_t goodix_fp_read(struct file *file, char __user *buf,
			      size_t count, loff_t *ppos)
{
	struct goodix_fp *fp = container_of(file->private_data,
					    struct goodix_fp, misc);
	u32 n;
	int ret;

	if (count < sizeof(n))
		return -EINVAL;

	if (file->f_flags & O_NONBLOCK) {
		if (atomic_read(&fp->irq_count) == fp->read_count)
			return -EAGAIN;
	} else {
		ret = wait_event_interruptible(fp->wait,
				atomic_read(&fp->irq_count) != fp->read_count);
		if (ret)
			return ret;
	}

	n = atomic_read(&fp->irq_count);
	fp->read_count = n;
	if (copy_to_user(buf, &n, sizeof(n)))
		return -EFAULT;

	return sizeof(n);
}

static __poll_t goodix_fp_poll(struct file *file, poll_table *wait)
{
	struct goodix_fp *fp = container_of(file->private_data,
					    struct goodix_fp, misc);

	poll_wait(file, &fp->wait, wait);

	return atomic_read(&fp->irq_count) != fp->read_count ?
	       EPOLLIN | EPOLLRDNORM : 0;
}

/* Touches wake the phone from suspend while this is set. */
static ssize_t goodix_fp_wake_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct goodix_fp *fp = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", fp->wake_on_irq);
}

static ssize_t goodix_fp_wake_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct goodix_fp *fp = dev_get_drvdata(dev);
	bool on;
	int ret;

	ret = kstrtobool(buf, &on);
	if (ret)
		return ret;

	mutex_lock(&fp->lock);

	if (fp->wake_on_irq != on) {
		if (on)
			ret = enable_irq_wake(fp->irq);
		else
			disable_irq_wake(fp->irq);

		if (ret >= 0)
			fp->wake_on_irq = on;
	}

	mutex_unlock(&fp->lock);

	return ret ?: count;
}

static DEVICE_ATTR(wake, 0600, goodix_fp_wake_show, goodix_fp_wake_store);

static const struct file_operations goodix_fp_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = goodix_fp_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
	.read = goodix_fp_read,
	.poll = goodix_fp_poll,
};

static int goodix_fp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct goodix_fp *fp;
	int ret;

	fp = devm_kzalloc(dev, sizeof(*fp), GFP_KERNEL);
	if (!fp)
		return -ENOMEM;

	fp->dev = dev;
	mutex_init(&fp->lock);
	init_waitqueue_head(&fp->wait);

	fp->vdd = devm_regulator_get(dev, "vdd");
	if (IS_ERR(fp->vdd))
		return dev_err_probe(dev, PTR_ERR(fp->vdd), "no vdd supply\n");

	/* Held in reset until powered */
	fp->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(fp->reset))
		return dev_err_probe(dev, PTR_ERR(fp->reset), "no reset gpio\n");

	fp->irq = platform_get_irq(pdev, 0);
	if (fp->irq < 0)
		return fp->irq;

	ret = devm_request_threaded_irq(dev, fp->irq, NULL, goodix_fp_irq,
					IRQF_ONESHOT | IRQF_NO_AUTOEN,
					"goodix_fp", fp);
	if (ret)
		return ret;

	fp->misc.minor = MISC_DYNAMIC_MINOR;
	fp->misc.name = "goodix_fp";
	fp->misc.fops = &goodix_fp_fops;
	fp->misc.mode = 0600;
	fp->misc.parent = dev;
	platform_set_drvdata(pdev, fp);

	ret = misc_register(&fp->misc);
	if (ret)
		return ret;

	device_init_wakeup(dev, true);

	ret = sysfs_create_file(&dev->kobj, &dev_attr_wake.attr);
	if (ret)
		dev_err(dev, "wake attribute: %d\n", ret);

	return 0;
}

static void goodix_fp_remove(struct platform_device *pdev)
{
	struct goodix_fp *fp = platform_get_drvdata(pdev);

	sysfs_remove_file(&pdev->dev.kobj, &dev_attr_wake.attr);
	misc_deregister(&fp->misc);
	goodix_fp_set_irq(fp, false);
	goodix_fp_power(fp, false);
}

static const struct of_device_id goodix_fp_of_match[] = {
	{ .compatible = "goodix,gf3626" },
	{ }
};
MODULE_DEVICE_TABLE(of, goodix_fp_of_match);

static struct platform_driver goodix_fp_driver = {
	.probe = goodix_fp_probe,
	.remove = goodix_fp_remove,
	.driver = {
		.name = "goodix-fp-tee",
		.of_match_table = goodix_fp_of_match,
	},
};
static int __init goodix_fp_init(void)
{
	int ret = register_pernet_subsys(&goodix_fp_nl_ops);

	if (ret)
		return ret;
	return platform_driver_register(&goodix_fp_driver);
}

static void __exit goodix_fp_exit(void)
{
	platform_driver_unregister(&goodix_fp_driver);
	unregister_pernet_subsys(&goodix_fp_nl_ops);
}

module_init(goodix_fp_init);
module_exit(goodix_fp_exit);

MODULE_DESCRIPTION("Goodix fingerprint sensor driven by a trusted app");
MODULE_LICENSE("GPL");
