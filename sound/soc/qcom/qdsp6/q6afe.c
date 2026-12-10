// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2011-2017, The Linux Foundation. All rights reserved.
// Copyright (c) 2018, Linaro Limited

#include <dt-bindings/sound/qcom,q6afe.h>
#include <linux/slab.h>
#include <linux/kernel.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/jiffies.h>
#include <linux/sched.h>
#include <linux/module.h>
#include <linux/kref.h>
#include <linux/of.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/of_platform.h>
#include <linux/spinlock.h>
#include <linux/delay.h>
#include <linux/stdarg.h>
#include <linux/workqueue.h>
#include <linux/fs.h>
#include <linux/debugfs.h>
#include <linux/printk.h>
#include <linux/dma-mapping.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <asm/io.h>
#include <linux/soc/qcom/apr.h>
#include <sound/soc.h>

static bool core_topo_early_armed;
static bool core_topo_early_done;

static void ct_log(const char *fmt, ...)
{
	struct file *lf;
	va_list ap;
	char buf[192];
	loff_t pos;
	int off, n;

	off = snprintf(buf, sizeof(buf), "[%llu] ", (unsigned long long)jiffies_64);
	va_start(ap, fmt);
	n = vsnprintf(buf + off, sizeof(buf) - off, fmt, ap);
	va_end(ap);
	if (n <= 0)
		return;
	if (n > (int)sizeof(buf) - off - 1)
		n = (int)sizeof(buf) - off - 1;
	lf = filp_open("/var/lib/luma-bringup/calboot/core-topo-early.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
	if (IS_ERR(lf))
		return;
	pos = i_size_read(file_inode(lf));
	kernel_write(lf, buf, off + n, &pos);
	vfs_fsync(lf, 0);
	filp_close(lf, NULL);
	pr_info("%s", buf);
}


#include <sound/soc-dai.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include "q6dsp-errno.h"
#include "q6core.h"
#include "q6afe.h"

/* AFE CMDs */
#define AFE_PORT_CMD_DEVICE_START	0x000100E5
#define AFE_PORT_CMD_DEVICE_STOP	0x000100E6
#define AFE_PORT_CMD_SET_PARAM_V2	0x000100EF
#define AFE_SVC_CMD_SET_PARAM		0x000100f3
#define AFE_SVC_CMD_SET_PARAM_V2	0x000100FC
#define AFE_PORT_CMDRSP_GET_PARAM_V2	0x00010106
#define AFE_PORT_CMD_GET_PARAM_V2 0x000100F0
#define AFE_MODULE_LOOPBACK 0x00010205
#define AFE_PARAM_ID_LOOPBACK_CONFIG 0x0001020B

/* reatoll H4 observables: debugfs-gated, inert unless written */
struct q6afe;
static struct q6afe *g_afe_dbg;
static DECLARE_WAIT_QUEUE_HEAD(afe_dbg_wq);
static bool afe_dbg_rsp_valid;
static u32 afe_dbg_rsp_size;
static u8 afe_dbg_rsp[512];

#define AFE_PARAM_ID_HDMI_CONFIG	0x00010210
#define AFE_MODULE_AUDIO_DEV_INTERFACE	0x0001020C
#define AFE_MODULE_TDM			0x0001028A

#define AFE_PARAM_ID_CDC_SLIMBUS_SLAVE_CFG 0x00010235
#define AFE_PARAM_ID_USB_AUDIO_DEV_PARAMS    0x000102A5
#define AFE_PARAM_ID_USB_AUDIO_DEV_LPCM_FMT 0x000102AA

#define AFE_PARAM_ID_LPAIF_CLK_CONFIG	0x00010238
#define AFE_PARAM_ID_INT_DIGITAL_CDC_CLK_CONFIG	0x00010239

#define AFE_PARAM_ID_SLIMBUS_CONFIG    0x00010212
#define AFE_PARAM_ID_I2S_CONFIG	0x0001020D
#define AFE_PARAM_ID_TDM_CONFIG	0x0001029D
#define AFE_PARAM_ID_PORT_SLOT_MAPPING_CONFIG	0x00010297
#define AFE_PARAM_ID_CODEC_DMA_CONFIG	0x000102B8
#define AFE_PARAM_ID_USB_AUDIO_CONFIG    0x000102A4
#define AFE_CMD_REMOTE_LPASS_CORE_HW_VOTE_REQUEST	0x000100f4
#define AFE_CMD_RSP_REMOTE_LPASS_CORE_HW_VOTE_REQUEST   0x000100f5
#define AFE_CMD_REMOTE_LPASS_CORE_HW_DEVOTE_REQUEST	0x000100f6

/* I2S config specific */
#define AFE_API_VERSION_I2S_CONFIG	0x1
#define AFE_PORT_I2S_SD0		0x1
#define AFE_PORT_I2S_SD1		0x2
#define AFE_PORT_I2S_SD2		0x3
#define AFE_PORT_I2S_SD3		0x4
#define AFE_PORT_I2S_SD0_MASK		BIT(0x0)
#define AFE_PORT_I2S_SD1_MASK		BIT(0x1)
#define AFE_PORT_I2S_SD2_MASK		BIT(0x2)
#define AFE_PORT_I2S_SD3_MASK		BIT(0x3)
#define AFE_PORT_I2S_SD0_1_MASK		GENMASK(1, 0)
#define AFE_PORT_I2S_SD2_3_MASK		GENMASK(3, 2)
#define AFE_PORT_I2S_SD0_1_2_MASK	GENMASK(2, 0)
#define AFE_PORT_I2S_SD0_1_2_3_MASK	GENMASK(3, 0)
#define AFE_PORT_I2S_QUAD01		0x5
#define AFE_PORT_I2S_QUAD23		0x6
#define AFE_PORT_I2S_6CHS		0x7
#define AFE_PORT_I2S_8CHS		0x8
#define AFE_PORT_I2S_MONO		0x0
#define AFE_PORT_I2S_STEREO		0x1
#define AFE_PORT_CONFIG_I2S_WS_SRC_EXTERNAL	0x0
#define AFE_PORT_CONFIG_I2S_WS_SRC_INTERNAL	0x1
#define AFE_LINEAR_PCM_DATA				0x0

#define AFE_API_MINOR_VERSION_USB_AUDIO_CONFIG 0x1

/* Port IDs */
#define AFE_API_VERSION_HDMI_CONFIG	0x1
#define AFE_PORT_ID_MULTICHAN_HDMI_RX	0x100E
#define AFE_PORT_ID_HDMI_OVER_DP_RX	0x6020

/* USB AFE port */
#define AFE_PORT_ID_USB_RX                       0x7000

#define AFE_API_VERSION_SLIMBUS_CONFIG 0x1
/* Clock set API version */
#define AFE_API_VERSION_CLOCK_SET 1
#define Q6AFE_LPASS_CLK_CONFIG_API_VERSION	0x1
#define AFE_MODULE_CLOCK_SET		0x0001028F
#define AFE_PARAM_ID_CLOCK_SET		0x00010290

/* SLIMbus Rx port on channel 0. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_0_RX      0x4000
/* SLIMbus Tx port on channel 0. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_0_TX      0x4001
/* SLIMbus Rx port on channel 1. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_1_RX      0x4002
/* SLIMbus Tx port on channel 1. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_1_TX      0x4003
/* SLIMbus Rx port on channel 2. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_2_RX      0x4004
/* SLIMbus Tx port on channel 2. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_2_TX      0x4005
/* SLIMbus Rx port on channel 3. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_3_RX      0x4006
/* SLIMbus Tx port on channel 3. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_3_TX      0x4007
/* SLIMbus Rx port on channel 4. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_4_RX      0x4008
/* SLIMbus Tx port on channel 4. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_4_TX      0x4009
/* SLIMbus Rx port on channel 5. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_5_RX      0x400a
/* SLIMbus Tx port on channel 5. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_5_TX      0x400b
/* SLIMbus Rx port on channel 6. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_6_RX      0x400c
/* SLIMbus Tx port on channel 6. */
#define AFE_PORT_ID_SLIMBUS_MULTI_CHAN_6_TX      0x400d
#define AFE_PORT_ID_PRIMARY_MI2S_RX         0x1000
#define AFE_PORT_ID_PRIMARY_MI2S_TX         0x1001
#define AFE_PORT_ID_SECONDARY_MI2S_RX       0x1002
#define AFE_PORT_ID_SECONDARY_MI2S_TX       0x1003
#define AFE_PORT_ID_TERTIARY_MI2S_RX        0x1004
#define AFE_PORT_ID_TERTIARY_MI2S_TX        0x1005
#define AFE_PORT_ID_QUATERNARY_MI2S_RX      0x1006
#define AFE_PORT_ID_QUATERNARY_MI2S_TX      0x1007
#define AFE_PORT_ID_QUINARY_MI2S_RX	    0x1016
#define AFE_PORT_ID_QUINARY_MI2S_TX	    0x1017
#define AFE_PORT_ID_SENARY_MI2S_RX          0x1018
#define AFE_PORT_ID_SENARY_MI2S_TX          0x1019

/* Start of the range of port IDs for TDM devices. */
#define AFE_PORT_ID_TDM_PORT_RANGE_START	0x9000

/* End of the range of port IDs for TDM devices. */
#define AFE_PORT_ID_TDM_PORT_RANGE_END \
	(AFE_PORT_ID_TDM_PORT_RANGE_START+0x50-1)

/* Size of the range of port IDs for TDM ports. */
#define AFE_PORT_ID_TDM_PORT_RANGE_SIZE \
	(AFE_PORT_ID_TDM_PORT_RANGE_END - \
	AFE_PORT_ID_TDM_PORT_RANGE_START+1)

#define AFE_PORT_ID_PRIMARY_TDM_RX \
	(AFE_PORT_ID_TDM_PORT_RANGE_START + 0x00)
#define AFE_PORT_ID_PRIMARY_TDM_RX_1 \
	(AFE_PORT_ID_PRIMARY_TDM_RX + 0x02)
#define AFE_PORT_ID_PRIMARY_TDM_RX_2 \
	(AFE_PORT_ID_PRIMARY_TDM_RX + 0x04)
#define AFE_PORT_ID_PRIMARY_TDM_RX_3 \
	(AFE_PORT_ID_PRIMARY_TDM_RX + 0x06)
#define AFE_PORT_ID_PRIMARY_TDM_RX_4 \
	(AFE_PORT_ID_PRIMARY_TDM_RX + 0x08)
#define AFE_PORT_ID_PRIMARY_TDM_RX_5 \
	(AFE_PORT_ID_PRIMARY_TDM_RX + 0x0A)
#define AFE_PORT_ID_PRIMARY_TDM_RX_6 \
	(AFE_PORT_ID_PRIMARY_TDM_RX + 0x0C)
#define AFE_PORT_ID_PRIMARY_TDM_RX_7 \
	(AFE_PORT_ID_PRIMARY_TDM_RX + 0x0E)

#define AFE_PORT_ID_PRIMARY_TDM_TX \
	(AFE_PORT_ID_TDM_PORT_RANGE_START + 0x01)
#define AFE_PORT_ID_PRIMARY_TDM_TX_1 \
	(AFE_PORT_ID_PRIMARY_TDM_TX + 0x02)
#define AFE_PORT_ID_PRIMARY_TDM_TX_2 \
	(AFE_PORT_ID_PRIMARY_TDM_TX + 0x04)
#define AFE_PORT_ID_PRIMARY_TDM_TX_3 \
	(AFE_PORT_ID_PRIMARY_TDM_TX + 0x06)
#define AFE_PORT_ID_PRIMARY_TDM_TX_4 \
	(AFE_PORT_ID_PRIMARY_TDM_TX + 0x08)
#define AFE_PORT_ID_PRIMARY_TDM_TX_5 \
	(AFE_PORT_ID_PRIMARY_TDM_TX + 0x0A)
#define AFE_PORT_ID_PRIMARY_TDM_TX_6 \
	(AFE_PORT_ID_PRIMARY_TDM_TX + 0x0C)
#define AFE_PORT_ID_PRIMARY_TDM_TX_7 \
	(AFE_PORT_ID_PRIMARY_TDM_TX + 0x0E)

#define AFE_PORT_ID_SECONDARY_TDM_RX \
	(AFE_PORT_ID_TDM_PORT_RANGE_START + 0x10)
#define AFE_PORT_ID_SECONDARY_TDM_RX_1 \
	(AFE_PORT_ID_SECONDARY_TDM_RX + 0x02)
#define AFE_PORT_ID_SECONDARY_TDM_RX_2 \
	(AFE_PORT_ID_SECONDARY_TDM_RX + 0x04)
#define AFE_PORT_ID_SECONDARY_TDM_RX_3 \
	(AFE_PORT_ID_SECONDARY_TDM_RX + 0x06)
#define AFE_PORT_ID_SECONDARY_TDM_RX_4 \
	(AFE_PORT_ID_SECONDARY_TDM_RX + 0x08)
#define AFE_PORT_ID_SECONDARY_TDM_RX_5 \
	(AFE_PORT_ID_SECONDARY_TDM_RX + 0x0A)
#define AFE_PORT_ID_SECONDARY_TDM_RX_6 \
	(AFE_PORT_ID_SECONDARY_TDM_RX + 0x0C)
#define AFE_PORT_ID_SECONDARY_TDM_RX_7 \
	(AFE_PORT_ID_SECONDARY_TDM_RX + 0x0E)

#define AFE_PORT_ID_SECONDARY_TDM_TX \
	(AFE_PORT_ID_TDM_PORT_RANGE_START + 0x11)
#define AFE_PORT_ID_SECONDARY_TDM_TX_1 \
	(AFE_PORT_ID_SECONDARY_TDM_TX + 0x02)
#define AFE_PORT_ID_SECONDARY_TDM_TX_2 \
	(AFE_PORT_ID_SECONDARY_TDM_TX + 0x04)
#define AFE_PORT_ID_SECONDARY_TDM_TX_3 \
	(AFE_PORT_ID_SECONDARY_TDM_TX + 0x06)
#define AFE_PORT_ID_SECONDARY_TDM_TX_4 \
	(AFE_PORT_ID_SECONDARY_TDM_TX + 0x08)
#define AFE_PORT_ID_SECONDARY_TDM_TX_5 \
	(AFE_PORT_ID_SECONDARY_TDM_TX + 0x0A)
#define AFE_PORT_ID_SECONDARY_TDM_TX_6 \
	(AFE_PORT_ID_SECONDARY_TDM_TX + 0x0C)
#define AFE_PORT_ID_SECONDARY_TDM_TX_7 \
	(AFE_PORT_ID_SECONDARY_TDM_TX + 0x0E)

#define AFE_PORT_ID_TERTIARY_TDM_RX \
	(AFE_PORT_ID_TDM_PORT_RANGE_START + 0x20)
#define AFE_PORT_ID_TERTIARY_TDM_RX_1 \
	(AFE_PORT_ID_TERTIARY_TDM_RX + 0x02)
#define AFE_PORT_ID_TERTIARY_TDM_RX_2 \
	(AFE_PORT_ID_TERTIARY_TDM_RX + 0x04)
#define AFE_PORT_ID_TERTIARY_TDM_RX_3 \
	(AFE_PORT_ID_TERTIARY_TDM_RX + 0x06)
#define AFE_PORT_ID_TERTIARY_TDM_RX_4 \
	(AFE_PORT_ID_TERTIARY_TDM_RX + 0x08)
#define AFE_PORT_ID_TERTIARY_TDM_RX_5 \
	(AFE_PORT_ID_TERTIARY_TDM_RX + 0x0A)
#define AFE_PORT_ID_TERTIARY_TDM_RX_6 \
	(AFE_PORT_ID_TERTIARY_TDM_RX + 0x0C)
#define AFE_PORT_ID_TERTIARY_TDM_RX_7 \
	(AFE_PORT_ID_TERTIARY_TDM_RX + 0x0E)

#define AFE_PORT_ID_TERTIARY_TDM_TX \
	(AFE_PORT_ID_TDM_PORT_RANGE_START + 0x21)
#define AFE_PORT_ID_TERTIARY_TDM_TX_1 \
	(AFE_PORT_ID_TERTIARY_TDM_TX + 0x02)
#define AFE_PORT_ID_TERTIARY_TDM_TX_2 \
	(AFE_PORT_ID_TERTIARY_TDM_TX + 0x04)
#define AFE_PORT_ID_TERTIARY_TDM_TX_3 \
	(AFE_PORT_ID_TERTIARY_TDM_TX + 0x06)
#define AFE_PORT_ID_TERTIARY_TDM_TX_4 \
	(AFE_PORT_ID_TERTIARY_TDM_TX + 0x08)
#define AFE_PORT_ID_TERTIARY_TDM_TX_5 \
	(AFE_PORT_ID_TERTIARY_TDM_TX + 0x0A)
#define AFE_PORT_ID_TERTIARY_TDM_TX_6 \
	(AFE_PORT_ID_TERTIARY_TDM_TX + 0x0C)
#define AFE_PORT_ID_TERTIARY_TDM_TX_7 \
	(AFE_PORT_ID_TERTIARY_TDM_TX + 0x0E)

#define AFE_PORT_ID_QUATERNARY_TDM_RX \
	(AFE_PORT_ID_TDM_PORT_RANGE_START + 0x30)
#define AFE_PORT_ID_QUATERNARY_TDM_RX_1 \
	(AFE_PORT_ID_QUATERNARY_TDM_RX + 0x02)
#define AFE_PORT_ID_QUATERNARY_TDM_RX_2 \
	(AFE_PORT_ID_QUATERNARY_TDM_RX + 0x04)
#define AFE_PORT_ID_QUATERNARY_TDM_RX_3 \
	(AFE_PORT_ID_QUATERNARY_TDM_RX + 0x06)
#define AFE_PORT_ID_QUATERNARY_TDM_RX_4 \
	(AFE_PORT_ID_QUATERNARY_TDM_RX + 0x08)
#define AFE_PORT_ID_QUATERNARY_TDM_RX_5 \
	(AFE_PORT_ID_QUATERNARY_TDM_RX + 0x0A)
#define AFE_PORT_ID_QUATERNARY_TDM_RX_6 \
	(AFE_PORT_ID_QUATERNARY_TDM_RX + 0x0C)
#define AFE_PORT_ID_QUATERNARY_TDM_RX_7 \
	(AFE_PORT_ID_QUATERNARY_TDM_RX + 0x0E)

#define AFE_PORT_ID_QUATERNARY_TDM_TX \
	(AFE_PORT_ID_TDM_PORT_RANGE_START + 0x31)
#define AFE_PORT_ID_QUATERNARY_TDM_TX_1 \
	(AFE_PORT_ID_QUATERNARY_TDM_TX + 0x02)
#define AFE_PORT_ID_QUATERNARY_TDM_TX_2 \
	(AFE_PORT_ID_QUATERNARY_TDM_TX + 0x04)
#define AFE_PORT_ID_QUATERNARY_TDM_TX_3 \
	(AFE_PORT_ID_QUATERNARY_TDM_TX + 0x06)
#define AFE_PORT_ID_QUATERNARY_TDM_TX_4 \
	(AFE_PORT_ID_QUATERNARY_TDM_TX + 0x08)
#define AFE_PORT_ID_QUATERNARY_TDM_TX_5 \
	(AFE_PORT_ID_QUATERNARY_TDM_TX + 0x0A)
#define AFE_PORT_ID_QUATERNARY_TDM_TX_6 \
	(AFE_PORT_ID_QUATERNARY_TDM_TX + 0x0C)
#define AFE_PORT_ID_QUATERNARY_TDM_TX_7 \
	(AFE_PORT_ID_QUATERNARY_TDM_TX + 0x0E)

#define AFE_PORT_ID_QUINARY_TDM_RX \
	(AFE_PORT_ID_TDM_PORT_RANGE_START + 0x40)
#define AFE_PORT_ID_QUINARY_TDM_RX_1 \
	(AFE_PORT_ID_QUINARY_TDM_RX + 0x02)
#define AFE_PORT_ID_QUINARY_TDM_RX_2 \
	(AFE_PORT_ID_QUINARY_TDM_RX + 0x04)
#define AFE_PORT_ID_QUINARY_TDM_RX_3 \
	(AFE_PORT_ID_QUINARY_TDM_RX + 0x06)
#define AFE_PORT_ID_QUINARY_TDM_RX_4 \
	(AFE_PORT_ID_QUINARY_TDM_RX + 0x08)
#define AFE_PORT_ID_QUINARY_TDM_RX_5 \
	(AFE_PORT_ID_QUINARY_TDM_RX + 0x0A)
#define AFE_PORT_ID_QUINARY_TDM_RX_6 \
	(AFE_PORT_ID_QUINARY_TDM_RX + 0x0C)
#define AFE_PORT_ID_QUINARY_TDM_RX_7 \
	(AFE_PORT_ID_QUINARY_TDM_RX + 0x0E)

#define AFE_PORT_ID_QUINARY_TDM_TX \
	(AFE_PORT_ID_TDM_PORT_RANGE_START + 0x41)
#define AFE_PORT_ID_QUINARY_TDM_TX_1 \
	(AFE_PORT_ID_QUINARY_TDM_TX + 0x02)
#define AFE_PORT_ID_QUINARY_TDM_TX_2 \
	(AFE_PORT_ID_QUINARY_TDM_TX + 0x04)
#define AFE_PORT_ID_QUINARY_TDM_TX_3 \
	(AFE_PORT_ID_QUINARY_TDM_TX + 0x06)
#define AFE_PORT_ID_QUINARY_TDM_TX_4 \
	(AFE_PORT_ID_QUINARY_TDM_TX + 0x08)
#define AFE_PORT_ID_QUINARY_TDM_TX_5 \
	(AFE_PORT_ID_QUINARY_TDM_TX + 0x0A)
#define AFE_PORT_ID_QUINARY_TDM_TX_6 \
	(AFE_PORT_ID_QUINARY_TDM_TX + 0x0C)
#define AFE_PORT_ID_QUINARY_TDM_TX_7 \
	(AFE_PORT_ID_QUINARY_TDM_TX + 0x0E)

/* AFE WSA Codec DMA Rx port 0 */
#define AFE_PORT_ID_WSA_CODEC_DMA_RX_0	0xB000
/* AFE WSA Codec DMA Tx port 0 */
#define AFE_PORT_ID_WSA_CODEC_DMA_TX_0	0xB001
/* AFE WSA Codec DMA Rx port 1 */
#define AFE_PORT_ID_WSA_CODEC_DMA_RX_1	0xB002
/* AFE WSA Codec DMA Tx port 1 */
#define AFE_PORT_ID_WSA_CODEC_DMA_TX_1	0xB003
/* AFE WSA Codec DMA Tx port 2 */
#define AFE_PORT_ID_WSA_CODEC_DMA_TX_2	0xB005
/* AFE VA Codec DMA Tx port 0 */
#define AFE_PORT_ID_VA_CODEC_DMA_TX_0	0xB021
/* AFE VA Codec DMA Tx port 1 */
#define AFE_PORT_ID_VA_CODEC_DMA_TX_1	0xB023
/* AFE VA Codec DMA Tx port 2 */
#define AFE_PORT_ID_VA_CODEC_DMA_TX_2	0xB025
/* AFE Rx Codec DMA Rx port 0 */
#define AFE_PORT_ID_RX_CODEC_DMA_RX_0	0xB030
/* AFE Tx Codec DMA Tx port 0 */
#define AFE_PORT_ID_TX_CODEC_DMA_TX_0	0xB031
/* AFE Rx Codec DMA Rx port 1 */
#define AFE_PORT_ID_RX_CODEC_DMA_RX_1	0xB032
/* AFE Tx Codec DMA Tx port 1 */
#define AFE_PORT_ID_TX_CODEC_DMA_TX_1	0xB033
/* AFE Rx Codec DMA Rx port 2 */
#define AFE_PORT_ID_RX_CODEC_DMA_RX_2	0xB034
/* AFE Tx Codec DMA Tx port 2 */
#define AFE_PORT_ID_TX_CODEC_DMA_TX_2	0xB035
/* AFE Rx Codec DMA Rx port 3 */
#define AFE_PORT_ID_RX_CODEC_DMA_RX_3	0xB036
/* AFE Tx Codec DMA Tx port 3 */
#define AFE_PORT_ID_TX_CODEC_DMA_TX_3	0xB037
/* AFE Rx Codec DMA Rx port 4 */
#define AFE_PORT_ID_RX_CODEC_DMA_RX_4	0xB038
/* AFE Tx Codec DMA Tx port 4 */
#define AFE_PORT_ID_TX_CODEC_DMA_TX_4	0xB039
/* AFE Rx Codec DMA Rx port 5 */
#define AFE_PORT_ID_RX_CODEC_DMA_RX_5	0xB03A
/* AFE Tx Codec DMA Tx port 5 */
#define AFE_PORT_ID_TX_CODEC_DMA_TX_5	0xB03B
/* AFE Rx Codec DMA Rx port 6 */
#define AFE_PORT_ID_RX_CODEC_DMA_RX_6	0xB03C
/* AFE Rx Codec DMA Rx port 7 */
#define AFE_PORT_ID_RX_CODEC_DMA_RX_7	0xB03E

#define Q6AFE_LPASS_MODE_CLK1_VALID 1
#define Q6AFE_LPASS_MODE_CLK2_VALID 2
#define Q6AFE_LPASS_CLK_SRC_INTERNAL 1
#define Q6AFE_LPASS_CLK_ROOT_DEFAULT 0
#define AFE_API_VERSION_TDM_CONFIG              1
#define AFE_API_VERSION_SLOT_MAPPING_CONFIG	1
#define AFE_API_VERSION_CODEC_DMA_CONFIG	1

#define TIMEOUT_MS 3000
#define AFE_PARAM_ID_SET_TOPOLOGY		0x0001025A
#define AFE_SVC_CMD_SHARED_MEM_MAP_REGIONS	0x000100EA
#define AFE_SVC_CMDRSP_SHARED_MEM_MAP_REGIONS	0x000100EB
#define AFE_CMD_RESP_AVAIL 0
#define AFE_CMD_RESP_NONE 1
#define AFE_CLK_TOKEN 1024
#define AFE_CAL_TOKEN 2048
#define ADSP_MEMORY_MAP_SHMEM8_4K_POOL 3
#define AFE_PARAM_ID_USB_AUDIO_SVC_INTERVAL     0x000102B7
#define AFE_CMD_ADD_TOPOLOGIES 0x000100f8
#define AFE_PORT_CMD_SET_PARAM_V3 0x000100fa
struct afe_cal_cmd_set_param_v3_cal {
	struct apr_hdr hdr;
	u16 port_id;
	u16 reserved;
	u32 payload_address_lsw;
	u32 payload_address_msw;
	u32 mem_map_handle;
	u32 payload_size;
} __packed;

struct q6afe {
	struct apr_device *apr;
	struct device *dev;
	struct q6core_svc_api_info ainfo;
	struct mutex lock;
	struct aprv2_ibasic_rsp_result_t result;
	wait_queue_head_t wait;
	struct list_head port_list;
	spinlock_t port_list_lock;
};

struct afe_port_cmd_device_start {
	u16 port_id;
	u16 reserved;
} __packed;

struct afe_port_cmd_device_stop {
	u16 port_id;
	u16 reserved;
/* Reserved for 32-bit alignment. This field must be set to 0.*/
} __packed;

struct afe_port_param_data_v2 {
	u32 module_id;
	u32 param_id;
	u16 param_size;
	u16 reserved;
} __packed;

struct afe_svc_cmd_set_param {
	uint32_t payload_size;
	uint32_t payload_address_lsw;
	uint32_t payload_address_msw;
	uint32_t mem_map_handle;
} __packed;

struct afe_port_cmd_set_param_v2 {
	u16 port_id;
	u16 payload_size;
	u32 payload_address_lsw;
	u32 payload_address_msw;
	u32 mem_map_handle;
} __packed;

struct afe_svc_map_regions {
	u16 mem_pool_id;
	u16 num_regions;
	u32 property_flag;
	u32 shm_addr_lsw;
	u32 shm_addr_msw;
	u32 mem_size_bytes;
} __packed;

struct afe_param_id_topology {
	u32 minor_version;
	u32 topology_id;
} __packed;

#define AFE_PARAM_ID_DEVICE_HW_DELAY 0x00010243
struct afe_param_id_hw_delay {
	u32 minor_version;
	u32 delay_in_us;
} __packed;
#define AFE_CAL_BUF_SZ 65536
static u32 afe_cal_map_handle;
static int afe_cal_skip_map;
extern void *q6asm_dbg_cal_va;
extern u64 q6asm_dbg_cal_pa;
extern u32 q6asm_dbg_cal_handle;
static int afe_cal_map_err;
static void *afe_cal_va;
static dma_addr_t afe_cal_pa;
static struct device *afe_cal_map_dev;
static bool afe_cal_tagged;

struct afe_param_id_hdmi_multi_chan_audio_cfg {
	u32 hdmi_cfg_minor_version;
	u16 datatype;
	u16 channel_allocation;
	u32 sample_rate;
	u16 bit_width;
	u16 reserved;
} __packed;

struct afe_param_id_slimbus_cfg {
	u32                  sb_cfg_minor_version;
/* Minor version used for tracking the version of the SLIMBUS
 * configuration interface.
 * Supported values: #AFE_API_VERSION_SLIMBUS_CONFIG
 */

	u16                  slimbus_dev_id;
/* SLIMbus hardware device ID, which is required to handle
 * multiple SLIMbus hardware blocks.
 * Supported values: - #AFE_SLIMBUS_DEVICE_1 - #AFE_SLIMBUS_DEVICE_2
 */
	u16                  bit_width;
/* Bit width of the sample.
 * Supported values: 16, 24
 */
	u16                  data_format;
/* Data format supported by the SLIMbus hardware. The default is
 * 0 (#AFE_SB_DATA_FORMAT_NOT_INDICATED), which indicates the
 * hardware does not perform any format conversions before the data
 * transfer.
 */
	u16                  num_channels;
/* Number of channels.
 * Supported values: 1 to #AFE_PORT_MAX_AUDIO_CHAN_CNT
 */
	u8  shared_ch_mapping[AFE_PORT_MAX_AUDIO_CHAN_CNT];
/* Mapping of shared channel IDs (128 to 255) to which the
 * master port is to be connected.
 * Shared_channel_mapping[i] represents the shared channel assigned
 * for audio channel i in multichannel audio data.
 */
	u32              sample_rate;
/* Sampling rate of the port.
 * Supported values:
 * - #AFE_PORT_SAMPLE_RATE_8K
 * - #AFE_PORT_SAMPLE_RATE_16K
 * - #AFE_PORT_SAMPLE_RATE_48K
 * - #AFE_PORT_SAMPLE_RATE_96K
 * - #AFE_PORT_SAMPLE_RATE_192K
 */
} __packed;

struct afe_clk_cfg {
	u32                  i2s_cfg_minor_version;
	u32                  clk_val1;
	u32                  clk_val2;
	u16                  clk_src;
	u16                  clk_root;
	u16                  clk_set_mode;
	u16                  reserved;
} __packed;

struct afe_digital_clk_cfg {
	u32                  i2s_cfg_minor_version;
	u32                  clk_val;
	u16                  clk_root;
	u16                  reserved;
} __packed;

struct afe_param_id_i2s_cfg {
	u32	i2s_cfg_minor_version;
	u16	bit_width;
	u16	channel_mode;
	u16	mono_stereo;
	u16	ws_src;
	u32	sample_rate;
	u16	data_format;
	u16	reserved;
} __packed;

struct afe_param_id_tdm_cfg {
	u32	tdm_cfg_minor_version;
	u32	num_channels;
	u32	sample_rate;
	u32	bit_width;
	u16	data_format;
	u16	sync_mode;
	u16	sync_src;
	u16	nslots_per_frame;
	u16	ctrl_data_out_enable;
	u16	ctrl_invert_sync_pulse;
	u16	ctrl_sync_data_delay;
	u16	slot_width;
	u32	slot_mask;
} __packed;

struct afe_param_id_cdc_dma_cfg {
	u32	cdc_dma_cfg_minor_version;
	u32	sample_rate;
	u16	bit_width;
	u16	data_format;
	u16	num_channels;
	u16	active_channels_mask;
} __packed;

struct afe_param_id_usb_cfg {
/* Minor version used for tracking USB audio device configuration.
 * Supported values: AFE_API_MINOR_VERSION_USB_AUDIO_CONFIG
 */
	u32	cfg_minor_version;
/* Sampling rate of the port.
 * Supported values:
 * - AFE_PORT_SAMPLE_RATE_8K
 * - AFE_PORT_SAMPLE_RATE_11025
 * - AFE_PORT_SAMPLE_RATE_12K
 * - AFE_PORT_SAMPLE_RATE_16K
 * - AFE_PORT_SAMPLE_RATE_22050
 * - AFE_PORT_SAMPLE_RATE_24K
 * - AFE_PORT_SAMPLE_RATE_32K
 * - AFE_PORT_SAMPLE_RATE_44P1K
 * - AFE_PORT_SAMPLE_RATE_48K
 * - AFE_PORT_SAMPLE_RATE_96K
 * - AFE_PORT_SAMPLE_RATE_192K
 */
	u32	sample_rate;
/* Bit width of the sample.
 * Supported values: 16, 24
 */
	u16	bit_width;
/* Number of channels.
 * Supported values: 1 and 2
 */
	u16	num_channels;
/* Data format supported by the USB. The supported value is
 * 0 (#AFE_USB_AUDIO_DATA_FORMAT_LINEAR_PCM).
 */
	u16	data_format;
/* this field must be 0 */
	u16	reserved;
/* device token of actual end USB audio device */
	u32	dev_token;
/* endianness of this interface */
	u32	endian;
/* service interval */
	u32	service_interval;
} __packed;

struct afe_param_id_usb_audio_dev_params {
	u32	cfg_minor_version;
	u32	dev_token;
} __packed;

struct afe_param_id_usb_audio_dev_lpcm_fmt {
	u32	cfg_minor_version;
	u32	endian;
} __packed;

struct afe_param_id_usb_audio_svc_interval {
	u32	cfg_minor_version;
	u32	svc_interval;
} __packed;

struct afe_clk_set {
	uint32_t clk_set_minor_version;
	uint32_t clk_id;
	uint32_t clk_freq_in_hz;
	uint16_t clk_attri;
	uint16_t clk_root;
	uint32_t enable;
};

struct afe_param_id_slot_mapping_cfg {
	u32	minor_version;
	u16	num_channels;
	u16	bitwidth;
	u32	data_align_type;
	u16	ch_mapping[AFE_PORT_MAX_AUDIO_CHAN_CNT];
} __packed;

union afe_port_config {
	struct afe_param_id_hdmi_multi_chan_audio_cfg hdmi_multi_ch;
	struct afe_param_id_slimbus_cfg           slim_cfg;
	struct afe_param_id_i2s_cfg	i2s_cfg;
	struct afe_param_id_tdm_cfg	tdm_cfg;
	struct afe_param_id_cdc_dma_cfg	dma_cfg;
	struct afe_param_id_usb_cfg usb_cfg;
} __packed;

struct q6afe_port {
	wait_queue_head_t wait;
	union afe_port_config port_cfg;
	struct afe_param_id_slot_mapping_cfg *scfg;
	struct aprv2_ibasic_rsp_result_t result;
	int token;
	int id;
	int cfg_type;
	struct q6afe *afe;
	struct kref refcount;
	struct list_head node;
};

struct afe_cmd_remote_lpass_core_hw_vote_request {
	uint32_t  hw_block_id;
	char client_name[8];
} __packed;

struct afe_cmd_remote_lpass_core_hw_devote_request {
	uint32_t  hw_block_id;
	uint32_t client_handle;
} __packed;

struct afe_port_map {
	int port_id;
	int token;
	int is_rx;
	int is_dig_pcm;
};

struct afe_svc_cmdrsp_shared_mem_map_regions {
	u32 mem_map_handle;
} __packed;

static struct afe_port_map port_maps[AFE_PORT_MAX] = {
	[HDMI_RX] = { AFE_PORT_ID_MULTICHAN_HDMI_RX, HDMI_RX, 1, 1},
	[SLIMBUS_0_RX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_0_RX,
				SLIMBUS_0_RX, 1, 1},
	[SLIMBUS_1_RX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_1_RX,
				SLIMBUS_1_RX, 1, 1},
	[SLIMBUS_2_RX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_2_RX,
				SLIMBUS_2_RX, 1, 1},
	[SLIMBUS_3_RX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_3_RX,
				SLIMBUS_3_RX, 1, 1},
	[SLIMBUS_4_RX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_4_RX,
				SLIMBUS_4_RX, 1, 1},
	[SLIMBUS_5_RX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_5_RX,
				SLIMBUS_5_RX, 1, 1},
	[SLIMBUS_6_RX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_6_RX,
				SLIMBUS_6_RX, 1, 1},
	[SLIMBUS_0_TX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_0_TX,
				SLIMBUS_0_TX, 0, 1},
	[SLIMBUS_1_TX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_1_TX,
				SLIMBUS_1_TX, 0, 1},
	[SLIMBUS_2_TX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_2_TX,
				SLIMBUS_2_TX, 0, 1},
	[SLIMBUS_3_TX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_3_TX,
				SLIMBUS_3_TX, 0, 1},
	[SLIMBUS_4_TX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_4_TX,
				SLIMBUS_4_TX, 0, 1},
	[SLIMBUS_5_TX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_5_TX,
				SLIMBUS_5_TX, 0, 1},
	[SLIMBUS_6_TX] = { AFE_PORT_ID_SLIMBUS_MULTI_CHAN_6_TX,
				SLIMBUS_6_TX, 0, 1},
	[PRIMARY_MI2S_RX] = { AFE_PORT_ID_PRIMARY_MI2S_RX,
				PRIMARY_MI2S_RX, 1, 1},
	[PRIMARY_MI2S_TX] = { AFE_PORT_ID_PRIMARY_MI2S_TX,
				PRIMARY_MI2S_RX, 0, 1},
	[SECONDARY_MI2S_RX] = { AFE_PORT_ID_SECONDARY_MI2S_RX,
				SECONDARY_MI2S_RX, 1, 1},
	[SECONDARY_MI2S_TX] = { AFE_PORT_ID_SECONDARY_MI2S_TX,
				SECONDARY_MI2S_TX, 0, 1},
	[TERTIARY_MI2S_RX] = { AFE_PORT_ID_TERTIARY_MI2S_RX,
				TERTIARY_MI2S_RX, 1, 1},
	[TERTIARY_MI2S_TX] = { AFE_PORT_ID_TERTIARY_MI2S_TX,
				TERTIARY_MI2S_TX, 0, 1},
	[QUATERNARY_MI2S_RX] = { AFE_PORT_ID_QUATERNARY_MI2S_RX,
				QUATERNARY_MI2S_RX, 1, 1},
	[QUATERNARY_MI2S_TX] = { AFE_PORT_ID_QUATERNARY_MI2S_TX,
				QUATERNARY_MI2S_TX, 0, 1},
	[QUINARY_MI2S_RX]  =  { AFE_PORT_ID_QUINARY_MI2S_RX,
				QUINARY_MI2S_RX, 1, 1},
	[QUINARY_MI2S_TX] =   { AFE_PORT_ID_QUINARY_MI2S_TX,
				QUINARY_MI2S_TX, 0, 1},
	[SENARY_MI2S_RX]  =  { AFE_PORT_ID_SENARY_MI2S_RX,
				SENARY_MI2S_RX, 1, 1},
	[SENARY_MI2S_TX] =   { AFE_PORT_ID_SENARY_MI2S_TX,
				SENARY_MI2S_TX, 0, 1},
	[PRIMARY_TDM_RX_0] =  { AFE_PORT_ID_PRIMARY_TDM_RX,
				PRIMARY_TDM_RX_0, 1, 1},
	[PRIMARY_TDM_TX_0] =  { AFE_PORT_ID_PRIMARY_TDM_TX,
				PRIMARY_TDM_TX_0, 0, 1},
	[PRIMARY_TDM_RX_1] =  { AFE_PORT_ID_PRIMARY_TDM_RX_1,
				PRIMARY_TDM_RX_1, 1, 1},
	[PRIMARY_TDM_TX_1] =  { AFE_PORT_ID_PRIMARY_TDM_TX_1,
				PRIMARY_TDM_TX_1, 0, 1},
	[PRIMARY_TDM_RX_2] =  { AFE_PORT_ID_PRIMARY_TDM_RX_2,
				PRIMARY_TDM_RX_2, 1, 1},
	[PRIMARY_TDM_TX_2] =  { AFE_PORT_ID_PRIMARY_TDM_TX_2,
				PRIMARY_TDM_TX_2, 0, 1},
	[PRIMARY_TDM_RX_3] =  { AFE_PORT_ID_PRIMARY_TDM_RX_3,
				PRIMARY_TDM_RX_3, 1, 1},
	[PRIMARY_TDM_TX_3] =  { AFE_PORT_ID_PRIMARY_TDM_TX_3,
				PRIMARY_TDM_TX_3, 0, 1},
	[PRIMARY_TDM_RX_4] =  { AFE_PORT_ID_PRIMARY_TDM_RX_4,
				PRIMARY_TDM_RX_4, 1, 1},
	[PRIMARY_TDM_TX_4] =  { AFE_PORT_ID_PRIMARY_TDM_TX_4,
				PRIMARY_TDM_TX_4, 0, 1},
	[PRIMARY_TDM_RX_5] =  { AFE_PORT_ID_PRIMARY_TDM_RX_5,
				PRIMARY_TDM_RX_5, 1, 1},
	[PRIMARY_TDM_TX_5] =  { AFE_PORT_ID_PRIMARY_TDM_TX_5,
				PRIMARY_TDM_TX_5, 0, 1},
	[PRIMARY_TDM_RX_6] =  { AFE_PORT_ID_PRIMARY_TDM_RX_6,
				PRIMARY_TDM_RX_6, 1, 1},
	[PRIMARY_TDM_TX_6] =  { AFE_PORT_ID_PRIMARY_TDM_TX_6,
				PRIMARY_TDM_TX_6, 0, 1},
	[PRIMARY_TDM_RX_7] =  { AFE_PORT_ID_PRIMARY_TDM_RX_7,
				PRIMARY_TDM_RX_7, 1, 1},
	[PRIMARY_TDM_TX_7] =  { AFE_PORT_ID_PRIMARY_TDM_TX_7,
				PRIMARY_TDM_TX_7, 0, 1},
	[SECONDARY_TDM_RX_0] =  { AFE_PORT_ID_SECONDARY_TDM_RX,
				SECONDARY_TDM_RX_0, 1, 1},
	[SECONDARY_TDM_TX_0] =  { AFE_PORT_ID_SECONDARY_TDM_TX,
				SECONDARY_TDM_TX_0, 0, 1},
	[SECONDARY_TDM_RX_1] =  { AFE_PORT_ID_SECONDARY_TDM_RX_1,
				SECONDARY_TDM_RX_1, 1, 1},
	[SECONDARY_TDM_TX_1] =  { AFE_PORT_ID_SECONDARY_TDM_TX_1,
				SECONDARY_TDM_TX_1, 0, 1},
	[SECONDARY_TDM_RX_2] =  { AFE_PORT_ID_SECONDARY_TDM_RX_2,
				SECONDARY_TDM_RX_2, 1, 1},
	[SECONDARY_TDM_TX_2] =  { AFE_PORT_ID_SECONDARY_TDM_TX_2,
				SECONDARY_TDM_TX_2, 0, 1},
	[SECONDARY_TDM_RX_3] =  { AFE_PORT_ID_SECONDARY_TDM_RX_3,
				SECONDARY_TDM_RX_3, 1, 1},
	[SECONDARY_TDM_TX_3] =  { AFE_PORT_ID_SECONDARY_TDM_TX_3,
				SECONDARY_TDM_TX_3, 0, 1},
	[SECONDARY_TDM_RX_4] =  { AFE_PORT_ID_SECONDARY_TDM_RX_4,
				SECONDARY_TDM_RX_4, 1, 1},
	[SECONDARY_TDM_TX_4] =  { AFE_PORT_ID_SECONDARY_TDM_TX_4,
				SECONDARY_TDM_TX_4, 0, 1},
	[SECONDARY_TDM_RX_5] =  { AFE_PORT_ID_SECONDARY_TDM_RX_5,
				SECONDARY_TDM_RX_5, 1, 1},
	[SECONDARY_TDM_TX_5] =  { AFE_PORT_ID_SECONDARY_TDM_TX_5,
				SECONDARY_TDM_TX_5, 0, 1},
	[SECONDARY_TDM_RX_6] =  { AFE_PORT_ID_SECONDARY_TDM_RX_6,
				SECONDARY_TDM_RX_6, 1, 1},
	[SECONDARY_TDM_TX_6] =  { AFE_PORT_ID_SECONDARY_TDM_TX_6,
				SECONDARY_TDM_TX_6, 0, 1},
	[SECONDARY_TDM_RX_7] =  { AFE_PORT_ID_SECONDARY_TDM_RX_7,
				SECONDARY_TDM_RX_7, 1, 1},
	[SECONDARY_TDM_TX_7] =  { AFE_PORT_ID_SECONDARY_TDM_TX_7,
				SECONDARY_TDM_TX_7, 0, 1},
	[TERTIARY_TDM_RX_0] =  { AFE_PORT_ID_TERTIARY_TDM_RX,
				TERTIARY_TDM_RX_0, 1, 1},
	[TERTIARY_TDM_TX_0] =  { AFE_PORT_ID_TERTIARY_TDM_TX,
				TERTIARY_TDM_TX_0, 0, 1},
	[TERTIARY_TDM_RX_1] =  { AFE_PORT_ID_TERTIARY_TDM_RX_1,
				TERTIARY_TDM_RX_1, 1, 1},
	[TERTIARY_TDM_TX_1] =  { AFE_PORT_ID_TERTIARY_TDM_TX_1,
				TERTIARY_TDM_TX_1, 0, 1},
	[TERTIARY_TDM_RX_2] =  { AFE_PORT_ID_TERTIARY_TDM_RX_2,
				TERTIARY_TDM_RX_2, 1, 1},
	[TERTIARY_TDM_TX_2] =  { AFE_PORT_ID_TERTIARY_TDM_TX_2,
				TERTIARY_TDM_TX_2, 0, 1},
	[TERTIARY_TDM_RX_3] =  { AFE_PORT_ID_TERTIARY_TDM_RX_3,
				TERTIARY_TDM_RX_3, 1, 1},
	[TERTIARY_TDM_TX_3] =  { AFE_PORT_ID_TERTIARY_TDM_TX_3,
				TERTIARY_TDM_TX_3, 0, 1},
	[TERTIARY_TDM_RX_4] =  { AFE_PORT_ID_TERTIARY_TDM_RX_4,
				TERTIARY_TDM_RX_4, 1, 1},
	[TERTIARY_TDM_TX_4] =  { AFE_PORT_ID_TERTIARY_TDM_TX_4,
				TERTIARY_TDM_TX_4, 0, 1},
	[TERTIARY_TDM_RX_5] =  { AFE_PORT_ID_TERTIARY_TDM_RX_5,
				TERTIARY_TDM_RX_5, 1, 1},
	[TERTIARY_TDM_TX_5] =  { AFE_PORT_ID_TERTIARY_TDM_TX_5,
				TERTIARY_TDM_TX_5, 0, 1},
	[TERTIARY_TDM_RX_6] =  { AFE_PORT_ID_TERTIARY_TDM_RX_6,
				TERTIARY_TDM_RX_6, 1, 1},
	[TERTIARY_TDM_TX_6] =  { AFE_PORT_ID_TERTIARY_TDM_TX_6,
				TERTIARY_TDM_TX_6, 0, 1},
	[TERTIARY_TDM_RX_7] =  { AFE_PORT_ID_TERTIARY_TDM_RX_7,
				TERTIARY_TDM_RX_7, 1, 1},
	[TERTIARY_TDM_TX_7] =  { AFE_PORT_ID_TERTIARY_TDM_TX_7,
				TERTIARY_TDM_TX_7, 0, 1},
	[QUATERNARY_TDM_RX_0] =  { AFE_PORT_ID_QUATERNARY_TDM_RX,
				QUATERNARY_TDM_RX_0, 1, 1},
	[QUATERNARY_TDM_TX_0] =  { AFE_PORT_ID_QUATERNARY_TDM_TX,
				QUATERNARY_TDM_TX_0, 0, 1},
	[QUATERNARY_TDM_RX_1] =  { AFE_PORT_ID_QUATERNARY_TDM_RX_1,
				QUATERNARY_TDM_RX_1, 1, 1},
	[QUATERNARY_TDM_TX_1] =  { AFE_PORT_ID_QUATERNARY_TDM_TX_1,
				QUATERNARY_TDM_TX_1, 0, 1},
	[QUATERNARY_TDM_RX_2] =  { AFE_PORT_ID_QUATERNARY_TDM_RX_2,
				QUATERNARY_TDM_RX_2, 1, 1},
	[QUATERNARY_TDM_TX_2] =  { AFE_PORT_ID_QUATERNARY_TDM_TX_2,
				QUATERNARY_TDM_TX_2, 0, 1},
	[QUATERNARY_TDM_RX_3] =  { AFE_PORT_ID_QUATERNARY_TDM_RX_3,
				QUATERNARY_TDM_RX_3, 1, 1},
	[QUATERNARY_TDM_TX_3] =  { AFE_PORT_ID_QUATERNARY_TDM_TX_3,
				QUATERNARY_TDM_TX_3, 0, 1},
	[QUATERNARY_TDM_RX_4] =  { AFE_PORT_ID_QUATERNARY_TDM_RX_4,
				QUATERNARY_TDM_RX_4, 1, 1},
	[QUATERNARY_TDM_TX_4] =  { AFE_PORT_ID_QUATERNARY_TDM_TX_4,
				QUATERNARY_TDM_TX_4, 0, 1},
	[QUATERNARY_TDM_RX_5] =  { AFE_PORT_ID_QUATERNARY_TDM_RX_5,
				QUATERNARY_TDM_RX_5, 1, 1},
	[QUATERNARY_TDM_TX_5] =  { AFE_PORT_ID_QUATERNARY_TDM_TX_5,
				QUATERNARY_TDM_TX_5, 0, 1},
	[QUATERNARY_TDM_RX_6] =  { AFE_PORT_ID_QUATERNARY_TDM_RX_6,
				QUATERNARY_TDM_RX_6, 1, 1},
	[QUATERNARY_TDM_TX_6] =  { AFE_PORT_ID_QUATERNARY_TDM_TX_6,
				QUATERNARY_TDM_TX_6, 0, 1},
	[QUATERNARY_TDM_RX_7] =  { AFE_PORT_ID_QUATERNARY_TDM_RX_7,
				QUATERNARY_TDM_RX_7, 1, 1},
	[QUATERNARY_TDM_TX_7] =  { AFE_PORT_ID_QUATERNARY_TDM_TX_7,
				QUATERNARY_TDM_TX_7, 0, 1},
	[QUINARY_TDM_RX_0] =  { AFE_PORT_ID_QUINARY_TDM_RX,
				QUINARY_TDM_RX_0, 1, 1},
	[QUINARY_TDM_TX_0] =  { AFE_PORT_ID_QUINARY_TDM_TX,
				QUINARY_TDM_TX_0, 0, 1},
	[QUINARY_TDM_RX_1] =  { AFE_PORT_ID_QUINARY_TDM_RX_1,
				QUINARY_TDM_RX_1, 1, 1},
	[QUINARY_TDM_TX_1] =  { AFE_PORT_ID_QUINARY_TDM_TX_1,
				QUINARY_TDM_TX_1, 0, 1},
	[QUINARY_TDM_RX_2] =  { AFE_PORT_ID_QUINARY_TDM_RX_2,
				QUINARY_TDM_RX_2, 1, 1},
	[QUINARY_TDM_TX_2] =  { AFE_PORT_ID_QUINARY_TDM_TX_2,
				QUINARY_TDM_TX_2, 0, 1},
	[QUINARY_TDM_RX_3] =  { AFE_PORT_ID_QUINARY_TDM_RX_3,
				QUINARY_TDM_RX_3, 1, 1},
	[QUINARY_TDM_TX_3] =  { AFE_PORT_ID_QUINARY_TDM_TX_3,
				QUINARY_TDM_TX_3, 0, 1},
	[QUINARY_TDM_RX_4] =  { AFE_PORT_ID_QUINARY_TDM_RX_4,
				QUINARY_TDM_RX_4, 1, 1},
	[QUINARY_TDM_TX_4] =  { AFE_PORT_ID_QUINARY_TDM_TX_4,
				QUINARY_TDM_TX_4, 0, 1},
	[QUINARY_TDM_RX_5] =  { AFE_PORT_ID_QUINARY_TDM_RX_5,
				QUINARY_TDM_RX_5, 1, 1},
	[QUINARY_TDM_TX_5] =  { AFE_PORT_ID_QUINARY_TDM_TX_5,
				QUINARY_TDM_TX_5, 0, 1},
	[QUINARY_TDM_RX_6] =  { AFE_PORT_ID_QUINARY_TDM_RX_6,
				QUINARY_TDM_RX_6, 1, 1},
	[QUINARY_TDM_TX_6] =  { AFE_PORT_ID_QUINARY_TDM_TX_6,
				QUINARY_TDM_TX_6, 0, 1},
	[QUINARY_TDM_RX_7] =  { AFE_PORT_ID_QUINARY_TDM_RX_7,
				QUINARY_TDM_RX_7, 1, 1},
	[QUINARY_TDM_TX_7] =  { AFE_PORT_ID_QUINARY_TDM_TX_7,
				QUINARY_TDM_TX_7, 0, 1},
	[DISPLAY_PORT_RX] = { AFE_PORT_ID_HDMI_OVER_DP_RX,
				DISPLAY_PORT_RX, 1, 1},
	[WSA_CODEC_DMA_RX_0] = { AFE_PORT_ID_WSA_CODEC_DMA_RX_0,
				WSA_CODEC_DMA_RX_0, 1, 1},
	[WSA_CODEC_DMA_TX_0] = { AFE_PORT_ID_WSA_CODEC_DMA_TX_0,
				WSA_CODEC_DMA_TX_0, 0, 1},
	[WSA_CODEC_DMA_RX_1] = { AFE_PORT_ID_WSA_CODEC_DMA_RX_1,
				WSA_CODEC_DMA_RX_1, 1, 1},
	[WSA_CODEC_DMA_TX_1] = { AFE_PORT_ID_WSA_CODEC_DMA_TX_1,
				WSA_CODEC_DMA_TX_1, 0, 1},
	[WSA_CODEC_DMA_TX_2] = { AFE_PORT_ID_WSA_CODEC_DMA_TX_2,
				WSA_CODEC_DMA_TX_2, 0, 1},
	[VA_CODEC_DMA_TX_0] = { AFE_PORT_ID_VA_CODEC_DMA_TX_0,
				VA_CODEC_DMA_TX_0, 0, 1},
	[VA_CODEC_DMA_TX_1] = { AFE_PORT_ID_VA_CODEC_DMA_TX_1,
				VA_CODEC_DMA_TX_1, 0, 1},
	[VA_CODEC_DMA_TX_2] = { AFE_PORT_ID_VA_CODEC_DMA_TX_2,
				VA_CODEC_DMA_TX_2, 0, 1},
	[RX_CODEC_DMA_RX_0] = { AFE_PORT_ID_RX_CODEC_DMA_RX_0,
				RX_CODEC_DMA_RX_0, 1, 1},
	[TX_CODEC_DMA_TX_0] = { AFE_PORT_ID_TX_CODEC_DMA_TX_0,
				TX_CODEC_DMA_TX_0, 0, 1},
	[RX_CODEC_DMA_RX_1] = { AFE_PORT_ID_RX_CODEC_DMA_RX_1,
				RX_CODEC_DMA_RX_1, 1, 1},
	[TX_CODEC_DMA_TX_1] = { AFE_PORT_ID_TX_CODEC_DMA_TX_1,
				TX_CODEC_DMA_TX_1, 0, 1},
	[RX_CODEC_DMA_RX_2] = { AFE_PORT_ID_RX_CODEC_DMA_RX_2,
				RX_CODEC_DMA_RX_2, 1, 1},
	[TX_CODEC_DMA_TX_2] = { AFE_PORT_ID_TX_CODEC_DMA_TX_2,
				TX_CODEC_DMA_TX_2, 0, 1},
	[RX_CODEC_DMA_RX_3] = { AFE_PORT_ID_RX_CODEC_DMA_RX_3,
				RX_CODEC_DMA_RX_3, 1, 1},
	[TX_CODEC_DMA_TX_3] = { AFE_PORT_ID_TX_CODEC_DMA_TX_3,
				TX_CODEC_DMA_TX_3, 0, 1},
	[RX_CODEC_DMA_RX_4] = { AFE_PORT_ID_RX_CODEC_DMA_RX_4,
				RX_CODEC_DMA_RX_4, 1, 1},
	[TX_CODEC_DMA_TX_4] = { AFE_PORT_ID_TX_CODEC_DMA_TX_4,
				TX_CODEC_DMA_TX_4, 0, 1},
	[RX_CODEC_DMA_RX_5] = { AFE_PORT_ID_RX_CODEC_DMA_RX_5,
				RX_CODEC_DMA_RX_5, 1, 1},
	[TX_CODEC_DMA_TX_5] = { AFE_PORT_ID_TX_CODEC_DMA_TX_5,
				TX_CODEC_DMA_TX_5, 0, 1},
	[RX_CODEC_DMA_RX_6] = { AFE_PORT_ID_RX_CODEC_DMA_RX_6,
				RX_CODEC_DMA_RX_6, 1, 1},
	[RX_CODEC_DMA_RX_7] = { AFE_PORT_ID_RX_CODEC_DMA_RX_7,
				RX_CODEC_DMA_RX_7, 1, 1},
	[USB_RX] = { AFE_PORT_ID_USB_RX, USB_RX, 1, 1},
};

static struct q6afe_port *q6afe_find_port(struct q6afe *afe, int token)
{
	struct q6afe_port *p;
	struct q6afe_port *ret = NULL;

	guard(spinlock_irqsave)(&afe->port_list_lock);
	list_for_each_entry(p, &afe->port_list, node)
		if (p->token == token) {
			ret = p;
			kref_get(&p->refcount);
			break;
		}

	return ret;
}

static void q6afe_port_free(struct kref *ref)
{
	struct q6afe_port *port;
	struct q6afe *afe;

	port = container_of(ref, struct q6afe_port, refcount);
	afe = port->afe;
	scoped_guard(spinlock_irqsave, &afe->port_list_lock)
		list_del(&port->node);
	kfree(port->scfg);
	kfree(port);
}

static int q6afe_callback(struct apr_device *adev, const struct apr_resp_pkt *data)
{
	struct q6afe *afe = dev_get_drvdata(&adev->dev);
	const struct aprv2_ibasic_rsp_result_t *res;
	const struct apr_hdr *hdr = &data->hdr;
	struct q6afe_port *port;

	if (!data->payload_size)
		return 0;

	res = data->payload;
	dev_info(afe->dev, "DBG afe rx op=0x%08x r1=0x%08x r2=0x%08x tok=0x%08x\n",
		hdr->opcode, res->opcode, res->status, hdr->token);
	switch (hdr->opcode) {
	case APR_BASIC_RSP_RESULT: {
		if (res->status) {
			dev_err(afe->dev, "cmd = 0x%x returned error = 0x%x\n",
				res->opcode, res->status);
		}
		switch (res->opcode) {
		case AFE_PORT_CMD_SET_PARAM_V2:
		case AFE_PORT_CMD_SET_PARAM_V3:
		case AFE_PORT_CMD_DEVICE_STOP:
		case AFE_PORT_CMD_DEVICE_START:
		case AFE_SVC_CMD_SET_PARAM:
		case AFE_SVC_CMD_SET_PARAM_V2:
			port = q6afe_find_port(afe, hdr->token);
			if (port) {
				port->result = *res;
				wake_up(&port->wait);
				kref_put(&port->refcount, q6afe_port_free);
			} else if (hdr->token == AFE_CLK_TOKEN) {
				afe->result = *res;
				wake_up(&afe->wait);
			}
			break;
		case AFE_SVC_CMD_SHARED_MEM_MAP_REGIONS:
			afe_cal_map_err = res->status ? (int)res->status : -EIO;
			wake_up(&afe->wait);
		break;
		case AFE_CMD_ADD_TOPOLOGIES:
			afe->result = *res;
			wake_up(&afe->wait);
		break;
		default:
			dev_err(afe->dev, "Unknown cmd 0x%x\n",	res->opcode);
			break;
		}
	}
		break;
		case AFE_SVC_CMDRSP_SHARED_MEM_MAP_REGIONS: {
		const struct afe_svc_cmdrsp_shared_mem_map_regions *rsp = data->payload;
		afe_cal_map_handle = rsp->mem_map_handle;
		afe->result.opcode = hdr->opcode;
		afe->result.status = 0;
		wake_up(&afe->wait);
		break;
	}
case AFE_CMD_RSP_REMOTE_LPASS_CORE_HW_VOTE_REQUEST:
		afe->result.opcode = hdr->opcode;
		/* The payload is only the client handle, there is no status word */
		afe->result.status = 0;
		wake_up(&afe->wait);
		break;
	case AFE_PORT_CMDRSP_GET_PARAM_V2: {
		u32 sz = data->payload_size;

		if (sz > sizeof(afe_dbg_rsp))
			sz = sizeof(afe_dbg_rsp);
		memcpy(afe_dbg_rsp, data->payload, sz);
		afe_dbg_rsp_size = sz;
		afe_dbg_rsp_valid = true;
		wake_up(&afe_dbg_wq);
		break;
	}
	default:
		break;
	}

	return 0;
}


static int afe_apr_send_pkt(struct q6afe *afe, struct apr_pkt *pkt,
				struct q6afe_port *port, uint32_t rsp_opcode)
{
	wait_queue_head_t *wait;
	struct aprv2_ibasic_rsp_result_t *result;
	int ret;

	mutex_lock(&afe->lock);
	if (port) {
		wait = &port->wait;
		result = &port->result;
	} else {
		result = &afe->result;
		wait = &afe->wait;
	}

	result->opcode = 0;
	result->status = 0;

	ret = apr_send_pkt(afe->apr, pkt);
	if (ret < 0) {
		dev_err(afe->dev, "packet not transmitted (%d)\n", ret);
		ret = -EINVAL;
		goto err;
	}

	ret = wait_event_timeout(*wait, (result->opcode == rsp_opcode),
				 msecs_to_jiffies(TIMEOUT_MS));
	if (!ret) {
		ret = -ETIMEDOUT;
	} else if (result->status > 0) {
		dev_err(afe->dev, "DSP returned error[%x]\n",
			result->status);
		ret = -EINVAL;
	} else {
		ret = 0;
	}

err:
	mutex_unlock(&afe->lock);

	return ret;
}

static int q6afe_set_param(struct q6afe *afe, struct q6afe_port *port,
			   void *data, int param_id, int module_id, int psize,
			   int token)
{
	struct afe_svc_cmd_set_param *param;
	struct afe_port_param_data_v2 *pdata;
	struct apr_pkt *pkt;
	int ret, pkt_size = APR_HDR_SIZE + sizeof(*param) + sizeof(*pdata) + psize;
	void *pl;

	void *p __free(kfree) = kzalloc(pkt_size, GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	pkt = p;
	param = p + APR_HDR_SIZE;
	pdata = p + APR_HDR_SIZE + sizeof(*param);
	pl = p + APR_HDR_SIZE + sizeof(*param) + sizeof(*pdata);
	memcpy(pl, data, psize);

	pkt->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					   APR_HDR_LEN(APR_HDR_SIZE),
					   APR_PKT_VER);
	pkt->hdr.pkt_size = pkt_size;
	pkt->hdr.src_port = 0;
	pkt->hdr.dest_port = 0;
	pkt->hdr.token = token;
	pkt->hdr.opcode = AFE_SVC_CMD_SET_PARAM;

	param->payload_size = sizeof(*pdata) + psize;
	param->payload_address_lsw = 0x00;
	param->payload_address_msw = 0x00;
	param->mem_map_handle = 0x00;
	pdata->module_id = module_id;
	pdata->param_id = param_id;
	pdata->param_size = psize;

	ret = afe_apr_send_pkt(afe, pkt, port, AFE_SVC_CMD_SET_PARAM);
	if (ret)
		dev_err(afe->dev, "AFE set params failed %d\n", ret);

	return ret;
}

static int q6afe_port_set_param(struct q6afe_port *port, void *data,
				int param_id, int module_id, int psize)
{
	return q6afe_set_param(port->afe, port, data, param_id, module_id,
			       psize, port->token);
}

static int q6afe_port_set_param_v2(struct q6afe_port *port, void *data,
				   int param_id, int module_id, int psize)
{
	struct afe_port_cmd_set_param_v2 *param;
	struct afe_port_param_data_v2 *pdata;
	struct q6afe *afe = port->afe;
	struct apr_pkt *pkt;
	u16 port_id = port->id;
	int ret, pkt_size = APR_HDR_SIZE + sizeof(*param) + sizeof(*pdata) + psize;
	void *pl;

	void *p __free(kfree) = kzalloc(pkt_size, GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	pkt = p;
	param = p + APR_HDR_SIZE;
	pdata = p + APR_HDR_SIZE + sizeof(*param);
	pl = p + APR_HDR_SIZE + sizeof(*param) + sizeof(*pdata);
	memcpy(pl, data, psize);

	pkt->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					   APR_HDR_LEN(APR_HDR_SIZE),
					   APR_PKT_VER);
	pkt->hdr.pkt_size = pkt_size;
	pkt->hdr.src_port = 0;
	pkt->hdr.dest_port = 0;
	pkt->hdr.token = port->token;
	pkt->hdr.opcode = AFE_PORT_CMD_SET_PARAM_V2;

	param->port_id = port_id;
	param->payload_size = sizeof(*pdata) + psize;
	param->payload_address_lsw = 0x00;
	param->payload_address_msw = 0x00;
	param->mem_map_handle = 0x00;
	pdata->module_id = module_id;
	pdata->param_id = param_id;
	pdata->param_size = psize;

	ret = afe_apr_send_pkt(afe, pkt, port, AFE_PORT_CMD_SET_PARAM_V2);
	if (ret)
		dev_err(afe->dev, "AFE enable for port 0x%x failed %d\n",
		       port_id, ret);

	return ret;
}

static int q6afe_port_set_lpass_clock(struct q6afe_port *port,
				 struct afe_clk_cfg *cfg)
{
	return q6afe_port_set_param_v2(port, cfg,
				       AFE_PARAM_ID_LPAIF_CLK_CONFIG,
				       AFE_MODULE_AUDIO_DEV_INTERFACE,
				       sizeof(*cfg));
}

static int q6afe_set_lpass_clock_v2(struct q6afe_port *port,
				 struct afe_clk_set *cfg)
{
	return q6afe_port_set_param(port, cfg, AFE_PARAM_ID_CLOCK_SET,
				    AFE_MODULE_CLOCK_SET, sizeof(*cfg));
}

static int q6afe_set_digital_codec_core_clock(struct q6afe_port *port,
					      struct afe_digital_clk_cfg *cfg)
{
	return q6afe_port_set_param_v2(port, cfg,
				       AFE_PARAM_ID_INT_DIGITAL_CDC_CLK_CONFIG,
				       AFE_MODULE_AUDIO_DEV_INTERFACE,
				       sizeof(*cfg));
}

/*
 * reatoll port: techpack ADSP firmware compatibility for LPASS clock sets.
 *
 * The stock ADSP firmware on this device is driven by the Android audio HAL
 * with instance-ID support enabled, so it only acts on
 * AFE_PARAM_ID_CLOCK_SET payloads packed as param_hdr_v3 and sent through
 * AFE_SVC_CMD_SET_PARAM_V2, exactly like techpack's q6afe_clk_set_params_v2().
 * The legacy AFE_SVC_CMD_SET_PARAM form is acked but silently ignored by
 * this firmware. Send both to stay compatible with mainline ADSP firmware.
 */
struct afe_param_hdr_v3 {
	u32 module_id;
	u16 instance_id;
	u16 reserved;
	u32 param_id;
	u32 param_size;
};

struct afe_svc_cmd_set_param_v2 {
	u32 payload_address_lsw;
	u32 payload_address_msw;
	u32 mem_map_handle;
	u32 payload_size;
	u8 param_data[];
};

static int q6afe_set_lpass_clock_tp(struct q6afe *afe, struct afe_clk_set *cset)
{
	struct afe_svc_cmd_set_param_v2 *param;
	struct afe_param_hdr_v3 *phdr;
	struct apr_pkt *pkt;
	int psize = sizeof(*phdr) + sizeof(*cset);
	int pkt_size = APR_HDR_SIZE + sizeof(*param) + psize;
	void *pl;
	int ret;

	void *p __free(kfree) = kzalloc(pkt_size, GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	pkt = p;
	param = p + APR_HDR_SIZE;
	phdr = p + APR_HDR_SIZE + sizeof(*param);
	pl = phdr + 1;
	memcpy(pl, cset, sizeof(*cset));

	pkt->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					   APR_HDR_LEN(APR_HDR_SIZE),
					   APR_PKT_VER);
	pkt->hdr.pkt_size = pkt_size;
	pkt->hdr.src_port = 0;
	pkt->hdr.dest_port = 0;
	pkt->hdr.token = AFE_CLK_TOKEN;
	pkt->hdr.opcode = AFE_SVC_CMD_SET_PARAM_V2;

	param->payload_size = psize;
	phdr->module_id = AFE_MODULE_CLOCK_SET;
	phdr->instance_id = 0;
	phdr->reserved = 0;
	phdr->param_id = AFE_PARAM_ID_CLOCK_SET;
	phdr->param_size = sizeof(*cset);

	ret = afe_apr_send_pkt(afe, pkt, NULL, AFE_SVC_CMD_SET_PARAM_V2);
	if (ret)
		dev_err(afe->dev, "AFE lpass clk tp set failed %d\n", ret);

	return ret;
}

int q6afe_set_lpass_clock(struct device *dev, int clk_id, int attri,
			  int clk_root, unsigned int freq)
{
	struct q6afe *afe = dev_get_drvdata(dev->parent);
	struct afe_clk_set cset = {0,};
	int ret, ret2;

	cset.clk_set_minor_version = AFE_API_VERSION_CLOCK_SET;
	cset.clk_id = clk_id;
	cset.clk_freq_in_hz = freq;
	cset.clk_attri = attri;
	cset.clk_root = clk_root;
	cset.enable = !!freq;

	ret = q6afe_set_param(afe, NULL, &cset, AFE_PARAM_ID_CLOCK_SET,
			       AFE_MODULE_CLOCK_SET, sizeof(cset), AFE_CLK_TOKEN);
	ret2 = q6afe_set_lpass_clock_tp(afe, &cset);

	/*
	 * reatoll port: stock techpack enables the VA NPL clock together with
	 * the VA core clock (bolero-clk-rsc request_clock_app enables both
	 * clk[clk_id] and its NPL partner). The mainline sm8250 va_macro has
	 * no npl clock, so mirror the stock pairing here: AFE clk 0x310
	 * whenever 0x30B is set.
	 */
	if (clk_id == 0x30B) {
		int ret3, ret4;

		cset.clk_id = 0x310;
		ret3 = q6afe_set_param(afe, NULL, &cset, AFE_PARAM_ID_CLOCK_SET,
				       AFE_MODULE_CLOCK_SET, sizeof(cset),
				       AFE_CLK_TOKEN);
		ret4 = q6afe_set_lpass_clock_tp(afe, &cset);
		pr_info_ratelimited("q6afe lpass npl id=0x310 freq=%u v1=%d tp=%d\n",
				    freq, ret3, ret4);
	}

	pr_info_ratelimited("q6afe lpass clk id=0x%x freq=%u v1=%d tp=%d\n",
			    clk_id, freq, ret, ret2);

	return ret && ret2 ? ret2 : 0;
}
EXPORT_SYMBOL_GPL(q6afe_set_lpass_clock);

int q6afe_port_set_sysclk(struct q6afe_port *port, int clk_id,
			  int clk_src, int clk_root,
			  unsigned int freq, int dir)
{
	struct afe_clk_cfg ccfg = {0,};
	struct afe_clk_set cset = {0,};
	struct afe_digital_clk_cfg dcfg = {0,};
	int ret;

	switch (clk_id) {
	case LPAIF_DIG_CLK:
		dcfg.i2s_cfg_minor_version = AFE_API_VERSION_I2S_CONFIG;
		dcfg.clk_val = freq;
		dcfg.clk_root = clk_root;
		ret = q6afe_set_digital_codec_core_clock(port, &dcfg);
		break;
	case LPAIF_BIT_CLK:
		ccfg.i2s_cfg_minor_version = AFE_API_VERSION_I2S_CONFIG;
		ccfg.clk_val1 = freq;
		ccfg.clk_src = clk_src;
		ccfg.clk_root = clk_root;
		ccfg.clk_set_mode = Q6AFE_LPASS_MODE_CLK1_VALID;
		ret = q6afe_port_set_lpass_clock(port, &ccfg);
		break;

	case LPAIF_OSR_CLK:
		ccfg.i2s_cfg_minor_version = AFE_API_VERSION_I2S_CONFIG;
		ccfg.clk_val2 = freq;
		ccfg.clk_src = clk_src;
		ccfg.clk_root = clk_root;
		ccfg.clk_set_mode = Q6AFE_LPASS_MODE_CLK2_VALID;
		ret = q6afe_port_set_lpass_clock(port, &ccfg);
		break;
	case Q6AFE_LPASS_CLK_ID_PRI_MI2S_IBIT ... Q6AFE_LPASS_CLK_ID_QUI_MI2S_OSR:
	case Q6AFE_LPASS_CLK_ID_MCLK_1 ... Q6AFE_LPASS_CLK_ID_INT_MCLK_1:
	case Q6AFE_LPASS_CLK_ID_PRI_TDM_IBIT ... Q6AFE_LPASS_CLK_ID_QUIN_TDM_EBIT:
	case Q6AFE_LPASS_CLK_ID_WSA_CORE_MCLK ... Q6AFE_LPASS_CLK_ID_VA_CORE_2X_MCLK:
		cset.clk_set_minor_version = AFE_API_VERSION_CLOCK_SET;
		cset.clk_id = clk_id;
		cset.clk_freq_in_hz = freq;
		cset.clk_attri = clk_src;
		cset.clk_root = clk_root;
		cset.enable = !!freq;
		ret = q6afe_set_lpass_clock_v2(port, &cset);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	return ret;
}
EXPORT_SYMBOL_GPL(q6afe_port_set_sysclk);

/**
 * q6afe_port_stop() - Stop a afe port
 *
 * @port: Instance of port to stop
 *
 * Return: Will be an negative on packet size on success.
 */
int q6afe_port_stop(struct q6afe_port *port)
{
	struct afe_port_cmd_device_stop *stop;
	struct q6afe *afe = port->afe;
	struct apr_pkt *pkt;
	int port_id = port->id;
	int ret = 0;
	int index, pkt_size;

	index = port->token;
	if (index < 0 || index >= AFE_PORT_MAX) {
		dev_err(afe->dev, "AFE port index[%d] invalid!\n", index);
		return -EINVAL;
	}

	pkt_size = APR_HDR_SIZE + sizeof(*stop);
	void *p __free(kfree) = kzalloc(pkt_size, GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	pkt = p;
	stop = p + APR_HDR_SIZE;

	pkt->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					   APR_HDR_LEN(APR_HDR_SIZE),
					   APR_PKT_VER);
	pkt->hdr.pkt_size = pkt_size;
	pkt->hdr.src_port = 0;
	pkt->hdr.dest_port = 0;
	pkt->hdr.token = index;
	pkt->hdr.opcode = AFE_PORT_CMD_DEVICE_STOP;
	stop->port_id = port_id;
	stop->reserved = 0;

	ret = afe_apr_send_pkt(afe, pkt, port, AFE_PORT_CMD_DEVICE_STOP);
	if (ret)
		dev_err(afe->dev, "AFE close failed %d\n", ret);

	return ret;
}
EXPORT_SYMBOL_GPL(q6afe_port_stop);

/**
 * q6afe_slim_port_prepare() - Prepare slim afe port.
 *
 * @port: Instance of afe port
 * @cfg: SLIM configuration for the afe port
 *
 */
void q6afe_slim_port_prepare(struct q6afe_port *port,
			     struct q6afe_slim_cfg *cfg)
{
	union afe_port_config *pcfg = &port->port_cfg;

	pcfg->slim_cfg.sb_cfg_minor_version = AFE_API_VERSION_SLIMBUS_CONFIG;
	pcfg->slim_cfg.sample_rate = cfg->sample_rate;
	pcfg->slim_cfg.bit_width = cfg->bit_width;
	pcfg->slim_cfg.num_channels = cfg->num_channels;
	pcfg->slim_cfg.data_format = cfg->data_format;
	pcfg->slim_cfg.shared_ch_mapping[0] = cfg->ch_mapping[0];
	pcfg->slim_cfg.shared_ch_mapping[1] = cfg->ch_mapping[1];
	pcfg->slim_cfg.shared_ch_mapping[2] = cfg->ch_mapping[2];
	pcfg->slim_cfg.shared_ch_mapping[3] = cfg->ch_mapping[3];

}
EXPORT_SYMBOL_GPL(q6afe_slim_port_prepare);

/**
 * q6afe_tdm_port_prepare() - Prepare tdm afe port.
 *
 * @port: Instance of afe port
 * @cfg: TDM configuration for the afe port
 *
 */
void q6afe_tdm_port_prepare(struct q6afe_port *port,
			     struct q6afe_tdm_cfg *cfg)
{
	union afe_port_config *pcfg = &port->port_cfg;

	pcfg->tdm_cfg.tdm_cfg_minor_version = AFE_API_VERSION_TDM_CONFIG;
	pcfg->tdm_cfg.num_channels = cfg->num_channels;
	pcfg->tdm_cfg.sample_rate = cfg->sample_rate;
	pcfg->tdm_cfg.bit_width = cfg->bit_width;
	pcfg->tdm_cfg.data_format = cfg->data_format;
	pcfg->tdm_cfg.sync_mode = cfg->sync_mode;
	pcfg->tdm_cfg.sync_src = cfg->sync_src;
	pcfg->tdm_cfg.nslots_per_frame = cfg->nslots_per_frame;

	pcfg->tdm_cfg.slot_width = cfg->slot_width;
	pcfg->tdm_cfg.slot_mask = cfg->slot_mask;
	port->scfg = kzalloc_obj(*port->scfg);
	if (!port->scfg)
		return;

	port->scfg->minor_version = AFE_API_VERSION_SLOT_MAPPING_CONFIG;
	port->scfg->num_channels = cfg->num_channels;
	port->scfg->bitwidth = cfg->bit_width;
	port->scfg->data_align_type = cfg->data_align_type;
	memcpy(port->scfg->ch_mapping, cfg->ch_mapping,
			sizeof(u16) * AFE_PORT_MAX_AUDIO_CHAN_CNT);
}
EXPORT_SYMBOL_GPL(q6afe_tdm_port_prepare);

/**
 * afe_port_send_usb_dev_param() - Send USB dev token
 *
 * @port: Instance of afe port
 * @cardidx: USB SND card index to reference
 * @pcmidx: USB SND PCM device index to reference
 *
 * The USB dev token carries information about which USB SND card instance and
 * PCM device to execute the offload on.  This information is carried through
 * to the stream enable QMI request, which is handled by the offload class
 * driver.  The information is parsed to determine which USB device to query
 * the required resources for.
 */
int afe_port_send_usb_dev_param(struct q6afe_port *port, int cardidx, int pcmidx)
{
	struct afe_param_id_usb_audio_dev_params usb_dev;
	int ret;

	memset(&usb_dev, 0, sizeof(usb_dev));

	usb_dev.cfg_minor_version = AFE_API_MINOR_VERSION_USB_AUDIO_CONFIG;
	usb_dev.dev_token = (cardidx << 16) | (pcmidx << 8);
	ret = q6afe_port_set_param_v2(port, &usb_dev,
				      AFE_PARAM_ID_USB_AUDIO_DEV_PARAMS,
				      AFE_MODULE_AUDIO_DEV_INTERFACE,
				      sizeof(usb_dev));
	if (ret)
		dev_err(port->afe->dev, "%s: AFE device param cmd failed %d\n",
			__func__, ret);

	return ret;
}
EXPORT_SYMBOL_GPL(afe_port_send_usb_dev_param);

static int afe_port_send_usb_params(struct q6afe_port *port, struct q6afe_usb_cfg *cfg)
{
	union afe_port_config *pcfg = &port->port_cfg;
	struct afe_param_id_usb_audio_dev_lpcm_fmt lpcm_fmt;
	struct afe_param_id_usb_audio_svc_interval svc_int;
	int ret;

	if (!pcfg) {
		dev_err(port->afe->dev, "%s: Error, no configuration data\n", __func__);
		return -EINVAL;
	}

	memset(&lpcm_fmt, 0, sizeof(lpcm_fmt));
	memset(&svc_int, 0, sizeof(svc_int));

	lpcm_fmt.cfg_minor_version = AFE_API_MINOR_VERSION_USB_AUDIO_CONFIG;
	lpcm_fmt.endian = pcfg->usb_cfg.endian;
	ret = q6afe_port_set_param_v2(port, &lpcm_fmt,
				      AFE_PARAM_ID_USB_AUDIO_DEV_LPCM_FMT,
				      AFE_MODULE_AUDIO_DEV_INTERFACE, sizeof(lpcm_fmt));
	if (ret) {
		dev_err(port->afe->dev, "%s: AFE device param cmd LPCM_FMT failed %d\n",
			__func__, ret);
		return ret;
	}

	svc_int.cfg_minor_version = AFE_API_MINOR_VERSION_USB_AUDIO_CONFIG;
	svc_int.svc_interval = pcfg->usb_cfg.service_interval;
	ret = q6afe_port_set_param_v2(port, &svc_int,
				      AFE_PARAM_ID_USB_AUDIO_SVC_INTERVAL,
				      AFE_MODULE_AUDIO_DEV_INTERFACE, sizeof(svc_int));
	if (ret)
		dev_err(port->afe->dev, "%s: AFE device param cmd svc_interval failed %d\n",
			__func__, ret);

	return ret;
}

/**
 * q6afe_usb_port_prepare() - Prepare usb afe port.
 *
 * @port: Instance of afe port
 * @cfg: USB configuration for the afe port
 *
 */
void q6afe_usb_port_prepare(struct q6afe_port *port,
			    struct q6afe_usb_cfg *cfg)
{
	union afe_port_config *pcfg = &port->port_cfg;

	pcfg->usb_cfg.cfg_minor_version = AFE_API_MINOR_VERSION_USB_AUDIO_CONFIG;
	pcfg->usb_cfg.sample_rate = cfg->sample_rate;
	pcfg->usb_cfg.num_channels = cfg->num_channels;
	pcfg->usb_cfg.bit_width = cfg->bit_width;

	afe_port_send_usb_params(port, cfg);
}
EXPORT_SYMBOL_GPL(q6afe_usb_port_prepare);

/**
 * q6afe_hdmi_port_prepare() - Prepare hdmi afe port.
 *
 * @port: Instance of afe port
 * @cfg: HDMI configuration for the afe port
 *
 */
void q6afe_hdmi_port_prepare(struct q6afe_port *port,
			     struct q6afe_hdmi_cfg *cfg)
{
	union afe_port_config *pcfg = &port->port_cfg;

	pcfg->hdmi_multi_ch.hdmi_cfg_minor_version =
					AFE_API_VERSION_HDMI_CONFIG;
	pcfg->hdmi_multi_ch.datatype = cfg->datatype;
	pcfg->hdmi_multi_ch.channel_allocation = cfg->channel_allocation;
	pcfg->hdmi_multi_ch.sample_rate = cfg->sample_rate;
	pcfg->hdmi_multi_ch.bit_width = cfg->bit_width;
}
EXPORT_SYMBOL_GPL(q6afe_hdmi_port_prepare);

/**
 * q6afe_i2s_port_prepare() - Prepare i2s afe port.
 *
 * @port: Instance of afe port
 * @cfg: I2S configuration for the afe port
 * Return: Will be an negative on error and zero on success.
 */
int q6afe_i2s_port_prepare(struct q6afe_port *port, struct q6afe_i2s_cfg *cfg)
{
	union afe_port_config *pcfg = &port->port_cfg;
	struct device *dev = port->afe->dev;
	int num_sd_lines;

	pcfg->i2s_cfg.i2s_cfg_minor_version = AFE_API_VERSION_I2S_CONFIG;
	pcfg->i2s_cfg.sample_rate = cfg->sample_rate;
	pcfg->i2s_cfg.bit_width = cfg->bit_width;
	pcfg->i2s_cfg.data_format = AFE_LINEAR_PCM_DATA;

	switch (cfg->fmt & SND_SOC_DAIFMT_CLOCK_PROVIDER_MASK) {
	case SND_SOC_DAIFMT_BP_FP:
		pcfg->i2s_cfg.ws_src = AFE_PORT_CONFIG_I2S_WS_SRC_INTERNAL;
		break;
	case SND_SOC_DAIFMT_BC_FC:
		/* CPU is slave */
		pcfg->i2s_cfg.ws_src = AFE_PORT_CONFIG_I2S_WS_SRC_EXTERNAL;
		break;
	default:
		break;
	}

	num_sd_lines = hweight_long(cfg->sd_line_mask);

	switch (num_sd_lines) {
	case 0:
		dev_err(dev, "no line is assigned\n");
		return -EINVAL;
	case 1:
		switch (cfg->sd_line_mask) {
		case AFE_PORT_I2S_SD0_MASK:
			pcfg->i2s_cfg.channel_mode = AFE_PORT_I2S_SD0;
			break;
		case AFE_PORT_I2S_SD1_MASK:
			pcfg->i2s_cfg.channel_mode = AFE_PORT_I2S_SD1;
			break;
		case AFE_PORT_I2S_SD2_MASK:
			pcfg->i2s_cfg.channel_mode = AFE_PORT_I2S_SD2;
			break;
		case AFE_PORT_I2S_SD3_MASK:
			pcfg->i2s_cfg.channel_mode = AFE_PORT_I2S_SD3;
			break;
		default:
			dev_err(dev, "Invalid SD lines\n");
			return -EINVAL;
		}
		break;
	case 2:
		switch (cfg->sd_line_mask) {
		case AFE_PORT_I2S_SD0_1_MASK:
			pcfg->i2s_cfg.channel_mode = AFE_PORT_I2S_QUAD01;
			break;
		case AFE_PORT_I2S_SD2_3_MASK:
			pcfg->i2s_cfg.channel_mode = AFE_PORT_I2S_QUAD23;
			break;
		default:
			dev_err(dev, "Invalid SD lines\n");
			return -EINVAL;
		}
		break;
	case 3:
		switch (cfg->sd_line_mask) {
		case AFE_PORT_I2S_SD0_1_2_MASK:
			pcfg->i2s_cfg.channel_mode = AFE_PORT_I2S_6CHS;
			break;
		default:
			dev_err(dev, "Invalid SD lines\n");
			return -EINVAL;
		}
		break;
	case 4:
		switch (cfg->sd_line_mask) {
		case AFE_PORT_I2S_SD0_1_2_3_MASK:
			pcfg->i2s_cfg.channel_mode = AFE_PORT_I2S_8CHS;

			break;
		default:
			dev_err(dev, "Invalid SD lines\n");
			return -EINVAL;
		}
		break;
	default:
		dev_err(dev, "Invalid SD lines\n");
		return -EINVAL;
	}

	switch (cfg->num_channels) {
	case 1:
	case 2:
		switch (pcfg->i2s_cfg.channel_mode) {
		case AFE_PORT_I2S_QUAD01:
		case AFE_PORT_I2S_6CHS:
		case AFE_PORT_I2S_8CHS:
			pcfg->i2s_cfg.channel_mode = AFE_PORT_I2S_SD0;
			break;
		case AFE_PORT_I2S_QUAD23:
				pcfg->i2s_cfg.channel_mode = AFE_PORT_I2S_SD2;
			break;
		}

		if (cfg->num_channels == 2)
			pcfg->i2s_cfg.mono_stereo = AFE_PORT_I2S_STEREO;
		else
			pcfg->i2s_cfg.mono_stereo = AFE_PORT_I2S_MONO;

		break;
	case 3:
	case 4:
		if (pcfg->i2s_cfg.channel_mode < AFE_PORT_I2S_QUAD01) {
			dev_err(dev, "Invalid Channel mode\n");
			return -EINVAL;
		}
		break;
	case 5:
	case 6:
		if (pcfg->i2s_cfg.channel_mode < AFE_PORT_I2S_6CHS) {
			dev_err(dev, "Invalid Channel mode\n");
			return -EINVAL;
		}
		break;
	case 7:
	case 8:
		if (pcfg->i2s_cfg.channel_mode < AFE_PORT_I2S_8CHS) {
			dev_err(dev, "Invalid Channel mode\n");
			return -EINVAL;
		}
		break;
	default:
		break;
	}

	return 0;
}
EXPORT_SYMBOL_GPL(q6afe_i2s_port_prepare);

/**
 * q6afe_cdc_dma_port_prepare() - Prepare dma afe port.
 *
 * @port: Instance of afe port
 * @cfg: DMA configuration for the afe port
 *
 */
void q6afe_cdc_dma_port_prepare(struct q6afe_port *port,
				struct q6afe_cdc_dma_cfg *cfg)
{
	union afe_port_config *pcfg = &port->port_cfg;
	struct afe_param_id_cdc_dma_cfg *dma_cfg = &pcfg->dma_cfg;

	dma_cfg->cdc_dma_cfg_minor_version = AFE_API_VERSION_CODEC_DMA_CONFIG;
	dma_cfg->sample_rate = cfg->sample_rate;
	dma_cfg->bit_width = cfg->bit_width;
	dma_cfg->data_format = cfg->data_format;
	dma_cfg->num_channels = cfg->num_channels;
	if (!cfg->active_channels_mask)
		dma_cfg->active_channels_mask = (1 << cfg->num_channels) - 1;
}
EXPORT_SYMBOL_GPL(q6afe_cdc_dma_port_prepare);
static int q6afe_cal_mem_map(struct q6afe *afe, u32 map_size)
{
	struct apr_pkt *pkt;
	struct afe_svc_map_regions *mr;
	int pkt_size = APR_HDR_SIZE + sizeof(*mr);
	int ret;
	void *p __free(kfree) = kzalloc(pkt_size, GFP_KERNEL);

	if (!p)
		return -ENOMEM;
	pkt = p;
	mr = p + APR_HDR_SIZE;
	pkt->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					   APR_HDR_LEN(APR_HDR_SIZE),
					   APR_PKT_VER);
	pkt->hdr.pkt_size = pkt_size;
	pkt->hdr.src_port = 0;
	pkt->hdr.dest_port = 0;
	pkt->hdr.token = AFE_CAL_TOKEN;
	pkt->hdr.opcode = AFE_SVC_CMD_SHARED_MEM_MAP_REGIONS;
	mr->mem_pool_id = ADSP_MEMORY_MAP_SHMEM8_4K_POOL;
	mr->num_regions = 1;
	mr->property_flag = 0;
	{
		dma_addr_t send_addr = afe_cal_pa | (afe_cal_tagged ? 0x100000000ULL : 0);

		mr->shm_addr_lsw = lower_32_bits(send_addr);
		mr->shm_addr_msw = upper_32_bits(send_addr);
	}
	mr->mem_size_bytes = map_size;

	afe_cal_map_handle = 0;
	afe_cal_map_err = 0;
	ret = apr_send_pkt(afe->apr, pkt);
	if (ret < 0) {
		dev_err(afe->dev, "cal mem map tx failed %d\n", ret);
		return ret;
	}
	ret = wait_event_timeout(afe->wait, afe_cal_map_handle != 0 ||
				 afe_cal_map_err != 0, msecs_to_jiffies(TIMEOUT_MS));
	if (!ret) {
		dev_err(afe->dev, "cal mem map rsp timeout\n");
		return -ETIMEDOUT;
	}
	if (!afe_cal_map_handle) {
		dev_err(afe->dev, "cal mem map ADSP err 0x%x\n", afe_cal_map_err);
		return -EIO;
	}
	dev_info(afe->dev, "q6afe cal mem mapped pa=0x%llx size=%u handle=0x%x\n",
		 (unsigned long long)afe_cal_pa, map_size, afe_cal_map_handle);
	return 0;
}

static int afe_cal_any_child(struct device *dev, const void *data)
{
	return 1;
}

static u32 afe_cal_map_size = 8192;

static int q6afe_cal_prep_size(struct q6afe *afe, u32 needed)
{
	int ret;

	afe_cal_map_size = PAGE_ALIGN(needed);
	if (!afe_cal_va) {
		char mode[16] = "child";
		struct file *mf = filp_open("/tmp/afe-cal-allocdev", O_RDONLY, 0);

		if (!IS_ERR(mf)) {
			loff_t p = 0;
			ssize_t r = kernel_read(mf, mode, sizeof(mode) - 1, &p);

			filp_close(mf, NULL);
			if (r <= 0)
				mode[0] = 0;
			else if (r < (ssize_t)sizeof(mode) - 1)
				mode[r] = 0;
			else
				mode[sizeof(mode) - 1] = 0;
			while (r > 0 && mode[r - 1] == '\n')
				mode[--r] = 0;
		}
		if (!strcmp(mode, "afe")) {
			afe_cal_va = dma_alloc_coherent(afe->dev, AFE_CAL_BUF_SZ,
							&afe_cal_pa, GFP_KERNEL);
			if (afe_cal_va)
				dev_info(afe->dev, "cal buf afe dev pa 0x%llx\n",
					 (unsigned long long)afe_cal_pa);
		} else if (!strcmp(mode, "parent")) {
			if (afe->dev->parent)
				afe_cal_va = dma_alloc_coherent(afe->dev->parent,
								AFE_CAL_BUF_SZ,
								&afe_cal_pa, GFP_KERNEL);
			if (afe_cal_va)
				dev_info(afe->dev, "cal buf parent pa 0x%llx\n",
					 (unsigned long long)afe_cal_pa);
		} else if (!strcmp(mode, "pages32")) {
			afe_cal_va = alloc_pages_exact(AFE_CAL_BUF_SZ,
								GFP_DMA32 | __GFP_ZERO);
			if (afe_cal_va) {
				afe_cal_pa = virt_to_phys(afe_cal_va);
				afe_cal_map_dev = device_find_child(afe->dev, NULL,
								afe_cal_any_child);
				dev_info(afe->dev, "cal buf pages32 pa 0x%llx\n",
								(unsigned long long)afe_cal_pa);
			}
		} else if (!strcmp(mode, "pages")) {
			int try;

			for (try = 0; try < 8; try++) {
				afe_cal_va = alloc_pages_exact(AFE_CAL_BUF_SZ,
																GFP_KERNEL | __GFP_ZERO);
				if (!afe_cal_va)
					break;
				afe_cal_pa = virt_to_phys(afe_cal_va);
				if (afe_cal_pa >= 0x100000000ULL || try == 7)
					break;
				free_pages_exact(afe_cal_va, AFE_CAL_BUF_SZ);
				afe_cal_va = NULL;
			}
			if (afe_cal_va) {
				afe_cal_map_dev = device_find_child(afe->dev, NULL,
																afe_cal_any_child);
				dev_info(afe->dev, "cal buf pages pa 0x%llx try %d\n",
									(unsigned long long)afe_cal_pa, try);
			}
		} else if (!strcmp(mode, "asmdai")) {
		struct device_node *anp = of_find_compatible_node(NULL, NULL, "qcom,q6asm-dais");
		struct device *sdev = anp ? bus_find_device_by_of_node(&platform_bus_type, anp) : NULL;

		if (anp)
			of_node_put(anp);
		if (sdev)
			afe_cal_va = dma_alloc_coherent(sdev, AFE_CAL_BUF_SZ, &afe_cal_pa, GFP_KERNEL);
		if (afe_cal_va) {
			afe_cal_tagged = true;
			dev_info(afe->dev, "cal buf asmdai da 0x%llx SID-tagged\n",
				  (unsigned long long)afe_cal_pa);
		} else {
			dev_err(afe->dev, "cal buf asmdai alloc failed\n");
		}
	} else if (!strcmp(mode, "atomic")) {
			struct device *cdev = device_find_child(afe->dev, NULL,
								afe_cal_any_child);

			if (cdev)
				afe_cal_va = dma_alloc_coherent(cdev, AFE_CAL_BUF_SZ,
								&afe_cal_pa, GFP_ATOMIC);
			if (afe_cal_va)
				dev_info(afe->dev, "cal buf atomic pa 0x%llx\n",
								(unsigned long long)afe_cal_pa);
		} else if (!strcmp(mode, "hi")) {
			afe_cal_va = alloc_pages_exact(AFE_CAL_BUF_SZ,
								GFP_KERNEL | __GFP_ZERO);
			if (afe_cal_va) {
				afe_cal_pa = virt_to_phys(afe_cal_va);
				dev_info(afe->dev, "cal buf hi pa 0x%llx\n",
								(unsigned long long)afe_cal_pa);
			}
		} else if (!strcmp(mode, "uc")) {
			void *pg = alloc_pages_exact(AFE_CAL_BUF_SZ,
						GFP_KERNEL | __GFP_ZERO);

			if (pg) {
				int npg = AFE_CAL_BUF_SZ >> PAGE_SHIFT;
				struct page **pgs;
				int i;

				afe_cal_pa = virt_to_phys(pg);
				pgs = kmalloc_array(npg, sizeof(*pgs), GFP_KERNEL);
				if (pgs) {
					unsigned long pfn = afe_cal_pa >> PAGE_SHIFT;

					for (i = 0; i < npg; i++)
						pgs[i] = pfn_to_page(pfn + i);
					afe_cal_va = vmap(pgs, npg, VM_MAP,
							pgprot_writecombine(PAGE_KERNEL));
				kfree(pgs);
				}
				if (afe_cal_va) {
					struct device *cdev = device_find_child(afe->dev, NULL,
									afe_cal_any_child);
					afe_cal_map_dev = cdev;
					if (cdev)
						dma_sync_single_for_device(cdev, afe_cal_pa,
							PAGE_ALIGN(AFE_CAL_BUF_SZ),
							DMA_TO_DEVICE);
					wmb();
				}
				dev_info(afe->dev, "cal buf uc%s pa 0x%llx\n",
					afe_cal_va ? "" : "-fail",
					(unsigned long long)afe_cal_pa);
			}
		} else {
			struct device *cdev = device_find_child(afe->dev, NULL,
							       afe_cal_any_child);

			if (cdev) {
				afe_cal_va = dma_alloc_coherent(cdev, AFE_CAL_BUF_SZ,
								&afe_cal_pa, GFP_KERNEL);
				if (afe_cal_va)
					dev_info(afe->dev, "cal buf child %s pa 0x%llx\n",
						 dev_name(cdev),
						 (unsigned long long)afe_cal_pa);
			}
			if (!afe_cal_va && afe->dev->parent) {
				afe_cal_va = dma_alloc_coherent(afe->dev->parent,
								AFE_CAL_BUF_SZ,
								&afe_cal_pa, GFP_KERNEL);
				if (afe_cal_va)
					dev_info(afe->dev, "cal buf parent dev pa 0x%llx\n",
						 (unsigned long long)afe_cal_pa);
			}
			if (!afe_cal_va) {
				afe_cal_va = alloc_pages_exact(AFE_CAL_BUF_SZ,
								GFP_KERNEL | __GFP_ZERO);
				if (afe_cal_va) {
					afe_cal_pa = virt_to_phys(afe_cal_va);
					dev_info(afe->dev, "cal buf fallback pages pa 0x%llx\n",
						 (unsigned long long)afe_cal_pa);
				}
			}
		}
		if (!afe_cal_va)
			return -ENOMEM;
	}
	if (afe_cal_skip_map)
		return 0;
	if (!afe_cal_map_handle) {
		ret = q6afe_cal_mem_map(afe, afe_cal_map_size);
		if (ret)
			return ret;
	}
	return 0;
}

static int q6afe_cal_prep(struct q6afe *afe)
{
	return q6afe_cal_prep_size(afe, 8192);
}

static void q6afe_cal_sync(u32 size)
{
	wmb();
	if (afe_cal_map_dev && afe_cal_va)
		dma_sync_single_for_device(afe_cal_map_dev, afe_cal_pa,
							PAGE_ALIGN(size), DMA_TO_DEVICE);
}

static int afe_custom_topology_done;

static int q6afe_send_custom_topology_path(struct q6afe *afe, const char *path)
{
    struct cmd_add_topologies {
        struct apr_pkt pkt;
        u32 payload_addr_lsw;
        u32 payload_addr_msw;
        u32 mem_map_handle;
        u32 payload_size;
    } __packed *topo;
    struct file *fp;
    loff_t isize;
    loff_t pos = 0;
    ssize_t rd;
    int ret, pkt_size;
    void *p __free(kfree) = NULL;

    fp = filp_open(path, O_RDONLY, 0);
    if (IS_ERR(fp))
        return 0;
    isize = i_size_read(file_inode(fp));
    if (isize <= 0 || isize > 65500) {
        dev_err(afe->dev, "afe-custom-topology.bin bad size %lld",
            (long long)isize);
        filp_close(fp, NULL);
        return -EINVAL;
    }
    afe_cal_skip_map = 1;
    ret = q6afe_cal_prep_size(afe, (u32)isize + 64);
    afe_cal_skip_map = 0;
    if (ret) {
        filp_close(fp, NULL);
        return ret;
    }
    rd = kernel_read(fp, afe_cal_va, isize, &pos);
    filp_close(fp, NULL);
    if (rd != isize) {
        dev_err(afe->dev, "afe-custom-topology.bin read failed %zd", rd);
        return -EIO;
    }
    q6afe_cal_sync((u32)isize);
    p = kzalloc(sizeof(*topo), GFP_KERNEL);
    if (!p)
        return -ENOMEM;
    topo = p;
    topo->pkt.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
                        APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
    topo->pkt.hdr.pkt_size = sizeof(*topo);
    topo->pkt.hdr.src_port = 0;
    topo->pkt.hdr.dest_port = 0;
    topo->pkt.hdr.token = 0;
    topo->pkt.hdr.opcode = AFE_CMD_ADD_TOPOLOGIES;
    topo->payload_size = (u32)isize;
    topo->payload_addr_lsw = lower_32_bits(afe_cal_pa);
    topo->payload_addr_msw = upper_32_bits(afe_cal_pa);
    topo->mem_map_handle = 0;

    ret = afe_apr_send_pkt(afe, &topo->pkt, NULL, AFE_CMD_ADD_TOPOLOGIES);
    if (ret) {
        dev_err(afe->dev, "AFE add custom topology failed %d", ret);
    } else {
        afe_custom_topology_done = 1;
        dev_info(afe->dev, "q6afe custom topology RAWPA added size %lld pa 0x%llx",
             (long long)isize, (unsigned long long)afe_cal_pa);
    }
        return ret;
}

static int q6afe_send_custom_topology(struct q6afe *afe)
{
    struct file *sf;

    sf = filp_open("/tmp/afe-custom-topology.send", O_RDONLY, 0);
    if (IS_ERR(sf))
        return 0;
    filp_close(sf, NULL);
    return q6afe_send_custom_topology_path(afe, "/tmp/afe-custom-topology.bin");
}

static int q6afe_send_cal_blob(struct q6afe *afe, struct q6afe_port *port)
{
	struct afe_port_cmd_set_param_v2 *param;
	struct apr_pkt *pkt;
	struct file *fp;
	loff_t isize;
	loff_t pos = 0;
	ssize_t rd;
	int ret = 0, pkt_size;
	u8 *blob __free(kfree) = NULL;
	u32 off = 0;

	fp = filp_open("/tmp/afe-cal.bin", O_RDONLY, 0);
	if (IS_ERR(fp))
		return 0;
	isize = i_size_read(file_inode(fp));
	if (isize <= 0 || isize > 65500) {
		dev_err(afe->dev, "afe-cal.bin bad size %lld\n", (long long)isize);
		filp_close(fp, NULL);
		return -EINVAL;
	}
	blob = kzalloc(isize, GFP_KERNEL);
	if (!blob) {
		filp_close(fp, NULL);
		return -ENOMEM;
	}
	rd = kernel_read(fp, blob, isize, &pos);
	filp_close(fp, NULL);
	if (rd != isize) {
		dev_err(afe->dev, "afe-cal.bin read failed %zd\n", rd);
		return -EIO;
	}

	/* parse param_hdr_v3 blocks, send each in-band as its own V2 cmd */
	while (off + 16 <= (u32)isize) {
		u32 module_id, param_id, psize;
		void *p __free(kfree) = NULL;

		memcpy(&module_id, blob + off, 4);
		memcpy(&param_id, blob + off + 8, 4);
		memcpy(&psize, blob + off + 12, 4);
		if (!psize || (u64)off + 16 + psize > (u64)isize) {
			dev_err(afe->dev, "afe-cal.bin bad block at off %u\n", off);
			return -EINVAL;
		}
		pkt_size = APR_HDR_SIZE + sizeof(*param) +
			  sizeof(struct afe_port_param_data_v2) + (int)psize;
		p = kzalloc(pkt_size, GFP_KERNEL);
		if (!p)
			return -ENOMEM;
		pkt = p;
		param = p + APR_HDR_SIZE;
		pkt->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
						   APR_HDR_LEN(APR_HDR_SIZE),
						   APR_PKT_VER);
		pkt->hdr.pkt_size = pkt_size;
		pkt->hdr.src_port = 0;
		pkt->hdr.dest_port = 0;
		pkt->hdr.token = port->token;
		pkt->hdr.opcode = AFE_PORT_CMD_SET_PARAM_V2;
		param->port_id = port->id;
		param->payload_size = (u16)(sizeof(struct afe_port_param_data_v2) + psize);
		param->payload_address_lsw = 0;
		param->payload_address_msw = 0;
		param->mem_map_handle = 0;
		{
			struct afe_port_param_data_v2 *ph = (void *)(param + 1);
			ph->module_id = module_id;
			ph->param_id = param_id;
			ph->param_size = (u16)psize;
			ph->reserved = 0;
			memcpy(ph + 1, blob + off + 16, psize);
		}
		ret = afe_apr_send_pkt(afe, pkt, port, AFE_PORT_CMD_SET_PARAM_V2);
		if (ret)
			dev_err(afe->dev, "q6afe cal blk mod 0x%x param 0x%x port 0x%x failed %d\n",
				module_id, param_id, port->id, ret);
		else
			dev_info(afe->dev, "q6afe cal blk sent mod 0x%x param 0x%x sz %u port 0x%x\n",
				 module_id, param_id, psize, port->id);
		off += 16 + psize;
	}
	if (off != (u32)isize)
		dev_err(afe->dev, "afe-cal.bin trailing bytes at off %u\n", off);
	return ret;
}
static int q6afe_send_blob_mem_at(struct q6afe *afe, struct q6afe_port *port,
			      const void *data, u32 size, u64 pa,
			      u32 handle)
{
	struct afe_port_cmd_set_param_v2 *param;
	struct apr_pkt *pkt;
	int ret, pkt_size;
	void *p __free(kfree) = NULL;

	if (size == 0 || size > AFE_CAL_BUF_SZ)
		return -EINVAL;
	msleep(2000);
	dev_info(afe->dev, "cal memtest sending size %u pa 0x%llx handle 0x%x\n",
		size, (unsigned long long)pa, handle);
	pkt_size = APR_HDR_SIZE + 16;
	p = kzalloc(pkt_size, GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	pkt = p;
	param = p + APR_HDR_SIZE;
	pkt->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					   APR_HDR_LEN(APR_HDR_SIZE),
					   APR_PKT_VER);
	pkt->hdr.pkt_size = pkt_size;
	pkt->hdr.src_port = 0;
	pkt->hdr.dest_port = 0;
	pkt->hdr.token = port->token;
	pkt->hdr.opcode = AFE_PORT_CMD_SET_PARAM_V2;
	param->port_id = port->id;
	param->payload_size = (u16)size;
	param->payload_address_lsw = lower_32_bits(pa);
	param->payload_address_msw = upper_32_bits(pa);
	param->mem_map_handle = handle;
	ret = afe_apr_send_pkt(afe, pkt, port, AFE_PORT_CMD_SET_PARAM_V2);
	if (ret)
		dev_err(afe->dev, "q6afe mem blob port 0x%x size %u failed %d\n",
			port->id, size, ret);
	else
		dev_info(afe->dev, "q6afe mem blob sent port 0x%x size %u\n",
			 port->id, size);
	return ret;
}

static int q6afe_send_blob_mem(struct q6afe *afe, struct q6afe_port *port,
			      const void *data, u32 size)
{
	int ret;

	ret = q6afe_cal_prep_size(afe, size + 64);
	if (ret)
		return ret;
	memcpy(afe_cal_va, data, size);
	q6afe_cal_sync(size);
	return q6afe_send_blob_mem_at(afe, port, data, size,
			      (u64)afe_cal_pa, afe_cal_map_handle);
}

static int q6afe_send_blob_rawpa(struct q6afe *afe, struct q6afe_port *port,
			const void *data, u32 size)
{
	int ret;

	afe_cal_skip_map = 1;
	ret = q6afe_cal_prep_size(afe, size + 64);
	afe_cal_skip_map = 0;
	if (ret)
		return ret;
	memcpy(afe_cal_va, data, size);
	q6afe_cal_sync(size);
	return q6afe_send_blob_mem_at(afe, port, data, size,
				(u64)afe_cal_pa, 0);
}

static int q6afe_send_blob_mem_v3(struct q6afe *afe, struct q6afe_port *port,
																		const void *data, u32 size)
{
	struct apr_pkt *pkt;
	int ret, pkt_size;
	void *p __free(kfree) = NULL;
	struct {
		u16 port_id;
		u16 reserved;
		u32 addr_lsw;
		u32 addr_msw;
		u32 map_handle;
		u32 payload_size;
	} __packed *param;

	if (size == 0 || size > AFE_CAL_BUF_SZ)
		return -EINVAL;
	ret = q6afe_cal_prep_size(afe, size + 64);
	if (ret)
		return ret;
	memcpy(afe_cal_va, data, size);
	q6afe_cal_sync(size);
	msleep(2000);
	dev_info(afe->dev, "cal memtest v3 sending size %u pa 0x%llx handle 0x%llx\n",
			size, (unsigned long long)afe_cal_pa, afe_cal_map_handle);
	pkt_size = APR_HDR_SIZE + 20;
	p = kzalloc(pkt_size, GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	pkt = p;
	param = p + APR_HDR_SIZE;
	pkt->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
												APR_HDR_LEN(APR_HDR_SIZE),
												APR_PKT_VER);
	pkt->hdr.pkt_size = pkt_size;
	pkt->hdr.src_port = 0;
	pkt->hdr.dest_port = 0;
	pkt->hdr.token = port->token;
	pkt->hdr.opcode = AFE_PORT_CMD_SET_PARAM_V3;
	param->port_id = port->id;
	param->reserved = 0;
	param->addr_lsw = lower_32_bits(afe_cal_pa);
	param->addr_msw = upper_32_bits(afe_cal_pa);
	param->map_handle = afe_cal_map_handle;
	param->payload_size = size;
	ret = afe_apr_send_pkt(afe, pkt, port, AFE_PORT_CMD_SET_PARAM_V3);
	if (ret)
		dev_err(afe->dev, "q6afe v3 mem blob port 0x%x size %u failed %d\n",
		port->id, size, ret);
	else
		dev_info(afe->dev, "q6afe v3 mem blob sent port 0x%x size %u\n",
			port->id, size);
	return ret;
}

static int q6afe_send_cal_mem_hooks(struct q6afe *afe, struct q6afe_port *port)
{
	struct file *fp;
	loff_t isize;
	loff_t pos = 0;
	ssize_t rd;
	u8 *buf __free(kfree) = NULL;
	int ret;

	/* transport test: map only, no param send */
	fp = filp_open("/tmp/afe-cal-maponly", O_RDONLY, 0);
	if (!IS_ERR(fp)) {
		filp_close(fp, NULL);
		ret = q6afe_cal_prep_size(afe, 64);
		dev_info(afe->dev, "q6afe memtest maponly prep ret %d pa 0x%llx handle 0x%llx\n",
				ret, (unsigned long long)afe_cal_pa,
				(unsigned long long)afe_cal_map_handle);
	}

	/* transport test: hw delay param via mem-mapped V2 */
	fp = filp_open("/tmp/afe-cal-memtest", O_RDONLY, 0);
	if (!IS_ERR(fp)) {
		struct {
			u32 module_id;
			u16 instance_id;
			u16 reserved;
			u32 param_id;
			u32 param_size;
			u32 minor_version;
			u32 delay_in_us;
		} __packed payload = {
			.module_id = AFE_MODULE_AUDIO_DEV_INTERFACE,
			.instance_id = 0,
			.reserved = 0,
			.param_id = AFE_PARAM_ID_DEVICE_HW_DELAY,
			.param_size = 8,
			.minor_version = 1,
			.delay_in_us = 578,
		};
		filp_close(fp, NULL);
		{
			struct file *uf = filp_open("/tmp/afe-cal-useasm", O_RDONLY, 0);

		if (!IS_ERR(uf)) {
			filp_close(uf, NULL);
			if (q6asm_dbg_cal_handle && q6asm_dbg_cal_va) {
				memcpy(q6asm_dbg_cal_va, &payload, sizeof(payload));
				ret = q6afe_send_blob_mem_at(afe, port, &payload,
						sizeof(payload), q6asm_dbg_cal_pa,
						q6asm_dbg_cal_handle);
			} else {
				dev_info(afe->dev, "q6afe memtest asm cal not ready\n");
				ret = -ENODEV;
			}
		} else {
		struct file *vf = filp_open("/tmp/afe-cal-v3", O_RDONLY, 0);

			if (!IS_ERR(vf)) {
				filp_close(vf, NULL);
				ret = q6afe_send_blob_mem_v3(afe, port, &payload,
								sizeof(payload));
			} else {
				ret = q6afe_send_blob_rawpa(afe, port, &payload,
								sizeof(payload));
			}
		}
		}
		dev_info(afe->dev, "q6afe memtest hw-delay ret %d\n", ret);
	}

	/* whole-blob cal via mem-mapped V2 (vendor form) */
	fp = filp_open("/tmp/afe-cal-mem", O_RDONLY, 0);
	if (IS_ERR(fp))
		return 0;
	isize = i_size_read(file_inode(fp));
	if (isize <= 0 || isize > 65500) {
		filp_close(fp, NULL);
		return -EINVAL;
	}
	buf = kzalloc(isize, GFP_KERNEL);
	if (!buf) {
		filp_close(fp, NULL);
		return -ENOMEM;
	}
	rd = kernel_read(fp, buf, isize, &pos);
	filp_close(fp, NULL);
	if (rd != isize)
		return -EIO;
	return q6afe_send_blob_mem(afe, port, buf, (u32)isize);
}

static int q6afe_send_core_topology(struct q6afe *afe)
{
	struct file *sf;
	struct file *fp;
	loff_t isize;
	loff_t pos = 0;
	ssize_t rd;
	int ret;

	sf = filp_open("/tmp/core-topology.send", O_RDONLY, 0);
	if (IS_ERR(sf))
		return 0;
	filp_close(sf, NULL);

	fp = filp_open("/tmp/core-custom-topology.bin", O_RDONLY, 0);
	if (IS_ERR(fp)) {
		dev_err(afe->dev, "core-topology.send present but no core-custom-topology.bin\n");
		return 0;
	}
	isize = i_size_read(file_inode(fp));
	if (isize <= 0 || isize > 65500) {
		dev_err(afe->dev, "core-custom-topology.bin bad size %lld\n",
			(long long)isize);
		filp_close(fp, NULL);
		return -EINVAL;
	}
	afe_cal_skip_map = 1;
	ret = q6afe_cal_prep_size(afe, (u32)isize + 64);
	afe_cal_skip_map = 0;
	if (ret) {
		filp_close(fp, NULL);
		return ret;
	}
	rd = kernel_read(fp, afe_cal_va, isize, &pos);
	filp_close(fp, NULL);
	if (rd != isize) {
		dev_err(afe->dev, "core-custom-topology.bin read failed %zd\n", rd);
		return -EIO;
	}
	q6afe_cal_sync((u32)isize);
	{
		struct file *ab = filp_open("/tmp/core-topo-asmdai", O_RDONLY, 0);

		if (!IS_ERR(ab)) {
			static void *topo_va;
			static dma_addr_t topo_da;
			static size_t topo_len;
			struct device_node *np;
			struct device *sdev = NULL;

			filp_close(ab, NULL);
			np = of_find_compatible_node(NULL, NULL, "qcom,q6asm-dais");
			if (np) {
				sdev = bus_find_device_by_of_node(&platform_bus_type, np);
				of_node_put(np);
			}
			if (!sdev) {
				dev_err(afe->dev, "core-topo: q6asm-dais dev not found");
				ret = -ENODEV;
			} else {
				if (!topo_va || topo_len < (size_t)isize) {
					if (topo_va)
						dma_free_coherent(sdev, topo_len, topo_va, topo_da);
					topo_len = PAGE_ALIGN((size_t)isize);
					topo_va = dma_alloc_coherent(sdev, topo_len, &topo_da, GFP_KERNEL);
					dev_info(afe->dev, "core-topo: asmdai alloc len %zu va %p da 0x%llx",
						 topo_len, topo_va, (unsigned long long)topo_da);
				}
				if (!topo_va) {
					ret = -ENOMEM;
				} else {
					memcpy(topo_va, afe_cal_va, (size_t)isize);
					{
						dma_addr_t da_send = topo_da;
						struct file *nt = filp_open("/var/lib/luma-bringup/calboot/core-topo-notag", O_RDONLY, 0);

						if (!IS_ERR(nt)) {
							filp_close(nt, NULL);
						} else {
							/* vendor msm_audio_ion ORs smmu_sid (0x1001 & 0xf = 1)
							 * << 32 into every audio IOVA: the ADSP reads mapped
							 * buffers via SID-in-address. Untagged IOVAs fault.
							 */
							da_send |= 0x100000000ULL;
						}
						pr_info("core-topo: da 0x%llx send 0x%llx\n",
							 (unsigned long long)topo_da, (unsigned long long)da_send);
						ret = q6core_register_topologies(da_send, NULL, (u32)isize, 2);
					}
				}
			}
		} else {
		struct file *ib = filp_open("/tmp/core-topo-inband", O_RDONLY, 0);

		if (!IS_ERR(ib)) {
			filp_close(ib, NULL);
			ret = q6core_register_topologies(0, afe_cal_va, (u32)isize, 1);
		} else {
			struct file *mb = filp_open("/tmp/core-topo-memmap", O_RDONLY, 0);

			if (!IS_ERR(mb)) {
				filp_close(mb, NULL);
				ret = q6core_register_topologies(afe_cal_pa, NULL, (u32)isize, 2);
			} else {
				ret = q6core_register_topologies(afe_cal_pa, NULL, (u32)isize, 0);
			}
		}
		}
	}
	if (ret)
		dev_err(afe->dev, "q6core register topologies failed %d\n", ret);
	else
		dev_info(afe->dev, "q6core custom topology registered size %lld pa 0x%llx\n",
			 (long long)isize, (unsigned long long)afe_cal_pa);
	return ret;
}

/**
 * q6afe_port_start() - Start a afe port
 *
 * @port: Instance of port to start
 *
 * Return: Will be an negative on packet size on success.
 */
int q6afe_port_start(struct q6afe_port *port)
{
	struct afe_port_cmd_device_start *start;
	struct q6afe *afe = port->afe;
	int port_id = port->id;
	int ret, param_id = port->cfg_type;
	struct apr_pkt *pkt;
	int pkt_size;

    if (param_id == AFE_PARAM_ID_CODEC_DMA_CONFIG && port_id == 0xb030) {
        struct file *tfp = filp_open("/tmp/afe-topology", O_RDONLY, 0);
        if (!IS_ERR(tfp)) {
            struct afe_param_id_topology topo = {
                .minor_version = 1,
                .topology_id = 0x112f9, /* vendor AFE topology for handset acdb_id 8 (libacdbloader RE) */
            };
            u32 tid = 0;
            loff_t tpos = 0;
            if (kernel_read(tfp, &tid, sizeof(tid), &tpos) == sizeof(tid) && tid)
                topo.topology_id = tid;
            filp_close(tfp, NULL);
            dev_info(afe->dev, "afe-topology file: 0x%x", tid);
            if (core_topo_early_armed) {
            	dev_info(afe->dev, "CORE custom topology skipped (early mode done=%d)", core_topo_early_done);
            } else {
            	ret = q6afe_send_core_topology(afe);
            	if (ret)
            		dev_err(afe->dev, "CORE custom topology failed %d", ret);
            }
            if (!afe_custom_topology_done) {
                ret = q6afe_send_custom_topology(afe);
                if (ret)
                    dev_err(afe->dev, "AFE custom topology port 0x%x failed %d",
                        port_id, ret);
            }
            ret = q6afe_port_set_param_v2(port, &topo,
                      AFE_PARAM_ID_SET_TOPOLOGY,
                      AFE_MODULE_AUDIO_DEV_INTERFACE,
                      sizeof(topo));
            if (ret) {
                dev_err(afe->dev, "AFE topology for port 0x%x failed %d",
                    port_id, ret);
            } else {
                dev_info(afe->dev, "q6afe topology 0x%x set for port 0x%x",
                     topo.topology_id, port_id);
            }
        } else {
            dev_info(afe->dev, "q6afe topology skipped (no /tmp/afe-topology) port 0x%x",
                 port_id);
        }
ret = q6afe_send_cal_blob(afe, port);
		if (ret)
			dev_err(afe->dev, "AFE cal for port 0x%x failed %d\n",
				port_id, ret);
		q6afe_send_cal_mem_hooks(afe, port);
		{
			struct afe_param_id_hw_delay hd = {
				.minor_version = 1,
				.delay_in_us = 578,
			};
			ret = q6afe_port_set_param_v2(port, &hd,
				AFE_PARAM_ID_DEVICE_HW_DELAY,
				AFE_MODULE_AUDIO_DEV_INTERFACE,
				sizeof(hd));
			if (ret)
				dev_err(afe->dev, "AFE hw delay for port 0x%x failed %d\n",
					port_id, ret);
			else
				dev_info(afe->dev, "q6afe hw delay 578us set for port 0x%x\n",
					 port_id);
		}
	}

	ret  = q6afe_port_set_param_v2(port, &port->port_cfg, param_id,
				       AFE_MODULE_AUDIO_DEV_INTERFACE,
				       sizeof(port->port_cfg));
	if (ret) {
		dev_err(afe->dev, "AFE enable for port 0x%x failed %d\n",
			port_id, ret);
		return ret;
	}

	if (port->scfg) {
		ret  = q6afe_port_set_param_v2(port, port->scfg,
					AFE_PARAM_ID_PORT_SLOT_MAPPING_CONFIG,
					AFE_MODULE_TDM, sizeof(*port->scfg));
		if (ret) {
			dev_err(afe->dev, "AFE enable for port 0x%x failed %d\n",
			port_id, ret);
			return ret;
		}
	}

	pkt_size = APR_HDR_SIZE + sizeof(*start);
	void *p __free(kfree) = kzalloc(pkt_size, GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	pkt = p;
	start = p + APR_HDR_SIZE;

	pkt->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					    APR_HDR_LEN(APR_HDR_SIZE),
					    APR_PKT_VER);
	pkt->hdr.pkt_size = pkt_size;
	pkt->hdr.src_port = 0;
	pkt->hdr.dest_port = 0;
	pkt->hdr.token = port->token;
	pkt->hdr.opcode = AFE_PORT_CMD_DEVICE_START;

	start->port_id = port_id;

	ret = afe_apr_send_pkt(afe, pkt, port, AFE_PORT_CMD_DEVICE_START);
	if (ret)
		dev_err(afe->dev, "AFE enable for port 0x%x failed %d\n",
			port_id, ret);

	return ret;
}
EXPORT_SYMBOL_GPL(q6afe_port_start);

/**
 * q6afe_get_port_id() - Get the afe port id for a port index
 *
 * @index: port index
 *
 * Return: Will be an afe port id or a negative value on error
 */
int q6afe_get_port_id(int index)
{
	if (index < 0 || index >= AFE_PORT_MAX)
		return -EINVAL;

	return port_maps[index].port_id;
}
EXPORT_SYMBOL_GPL(q6afe_get_port_id);
/**
 * q6afe_port_get_from_id() - Get port instance from a port id
 *
 * @dev: Pointer to afe child device.
 * @id: port id
 *
 * Return: Will be an error pointer on error or a valid afe port
 * on success.
 */
struct q6afe_port *q6afe_port_get_from_id(struct device *dev, int id)
{
	int port_id;
	struct q6afe *afe = dev_get_drvdata(dev->parent);
	struct q6afe_port *port;
	int cfg_type;

	if (id < 0 || id >= AFE_PORT_MAX) {
		dev_err(dev, "AFE port token[%d] invalid!\n", id);
		return ERR_PTR(-EINVAL);
	}

	/* if port is multiple times bind/unbind before callback finishes */
	port = q6afe_find_port(afe, id);
	if (port) {
		dev_err(dev, "AFE Port already open\n");
		return port;
	}

	port_id = port_maps[id].port_id;

	switch (port_id) {
	case AFE_PORT_ID_MULTICHAN_HDMI_RX:
	case AFE_PORT_ID_HDMI_OVER_DP_RX:
		cfg_type = AFE_PARAM_ID_HDMI_CONFIG;
		break;
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_0_TX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_1_TX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_2_TX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_3_TX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_4_TX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_5_TX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_6_TX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_0_RX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_1_RX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_2_RX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_3_RX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_4_RX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_5_RX:
	case AFE_PORT_ID_SLIMBUS_MULTI_CHAN_6_RX:
		cfg_type = AFE_PARAM_ID_SLIMBUS_CONFIG;
		break;

	case AFE_PORT_ID_PRIMARY_MI2S_RX:
	case AFE_PORT_ID_PRIMARY_MI2S_TX:
	case AFE_PORT_ID_SECONDARY_MI2S_RX:
	case AFE_PORT_ID_SECONDARY_MI2S_TX:
	case AFE_PORT_ID_TERTIARY_MI2S_RX:
	case AFE_PORT_ID_TERTIARY_MI2S_TX:
	case AFE_PORT_ID_QUATERNARY_MI2S_RX:
	case AFE_PORT_ID_QUATERNARY_MI2S_TX:
	case AFE_PORT_ID_QUINARY_MI2S_RX:
	case AFE_PORT_ID_QUINARY_MI2S_TX:
	case AFE_PORT_ID_SENARY_MI2S_RX:
	case AFE_PORT_ID_SENARY_MI2S_TX:
		cfg_type = AFE_PARAM_ID_I2S_CONFIG;
		break;
	case AFE_PORT_ID_PRIMARY_TDM_RX ... AFE_PORT_ID_QUINARY_TDM_TX_7:
		cfg_type = AFE_PARAM_ID_TDM_CONFIG;
		break;
	case AFE_PORT_ID_WSA_CODEC_DMA_RX_0 ... AFE_PORT_ID_RX_CODEC_DMA_RX_7:
		cfg_type = AFE_PARAM_ID_CODEC_DMA_CONFIG;
		break;
	case AFE_PORT_ID_USB_RX:
		cfg_type = AFE_PARAM_ID_USB_AUDIO_CONFIG;
		break;
	default:
		dev_err(dev, "Invalid port id 0x%x\n", port_id);
		return ERR_PTR(-EINVAL);
	}

	port = kzalloc(sizeof(*port), GFP_KERNEL);
	if (!port)
		return ERR_PTR(-ENOMEM);

	init_waitqueue_head(&port->wait);

	port->token = id;
	port->id = port_id;
	port->afe = afe;
	port->cfg_type = cfg_type;
	kref_init(&port->refcount);

	scoped_guard(spinlock_irqsave, &afe->port_list_lock)
		list_add_tail(&port->node, &afe->port_list);

	return port;

}
EXPORT_SYMBOL_GPL(q6afe_port_get_from_id);

/**
 * q6afe_port_put() - Release port reference
 *
 * @port: Instance of port to put
 */
void q6afe_port_put(struct q6afe_port *port)
{
	kref_put(&port->refcount, q6afe_port_free);
}
EXPORT_SYMBOL_GPL(q6afe_port_put);

int q6afe_unvote_lpass_core_hw(struct device *dev, uint32_t hw_block_id,
			       uint32_t client_handle)
{
	struct q6afe *afe = dev_get_drvdata(dev->parent);
	struct afe_cmd_remote_lpass_core_hw_devote_request *vote_cfg;
	struct apr_pkt *pkt;
	int ret = 0;
	int pkt_size = APR_HDR_SIZE + sizeof(*vote_cfg);

	void *p __free(kfree) = kzalloc(pkt_size, GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	pkt = p;
	vote_cfg = p + APR_HDR_SIZE;

	pkt->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					   APR_HDR_LEN(APR_HDR_SIZE),
					   APR_PKT_VER);
	pkt->hdr.pkt_size = pkt_size;
	pkt->hdr.src_port = 0;
	pkt->hdr.dest_port = 0;
	pkt->hdr.token = hw_block_id;
	pkt->hdr.opcode = AFE_CMD_REMOTE_LPASS_CORE_HW_DEVOTE_REQUEST;
	vote_cfg->hw_block_id = hw_block_id;
	vote_cfg->client_handle = client_handle;

	ret = apr_send_pkt(afe->apr, pkt);
	if (ret < 0)
		dev_err(afe->dev, "AFE failed to unvote (%d)\n", hw_block_id);

	pr_info_ratelimited("q6afe unvote id=%u ret=%d\n", hw_block_id, ret);
	return ret;
}
EXPORT_SYMBOL(q6afe_unvote_lpass_core_hw);

int q6afe_vote_lpass_core_hw(struct device *dev, uint32_t hw_block_id,
			     const char *client_name, uint32_t *client_handle)
{
	struct q6afe *afe = dev_get_drvdata(dev->parent);
	struct afe_cmd_remote_lpass_core_hw_vote_request *vote_cfg;
	struct apr_pkt *pkt;
	int ret = 0;
	int pkt_size = APR_HDR_SIZE + sizeof(*vote_cfg);

	void *p __free(kfree) = kzalloc(pkt_size, GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	pkt = p;
	vote_cfg = p + APR_HDR_SIZE;

	pkt->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					   APR_HDR_LEN(APR_HDR_SIZE),
					   APR_PKT_VER);
	pkt->hdr.pkt_size = pkt_size;
	pkt->hdr.src_port = 0;
	pkt->hdr.dest_port = 0;
	pkt->hdr.token = hw_block_id;
	pkt->hdr.opcode = AFE_CMD_REMOTE_LPASS_CORE_HW_VOTE_REQUEST;
	vote_cfg->hw_block_id = hw_block_id;
	strscpy(vote_cfg->client_name, client_name,
			sizeof(vote_cfg->client_name));

	ret = afe_apr_send_pkt(afe, pkt, NULL,
			       AFE_CMD_RSP_REMOTE_LPASS_CORE_HW_VOTE_REQUEST);
	if (ret)
		dev_err(afe->dev, "AFE failed to vote (%d)\n", hw_block_id);

	pr_info_ratelimited("q6afe vote id=%u ret=%d\n", hw_block_id, ret);
	return ret;
}
EXPORT_SYMBOL(q6afe_vote_lpass_core_hw);

static void q6afe_core_topo_early_work(struct work_struct *w);
static DECLARE_DELAYED_WORK(core_topo_early_work, q6afe_core_topo_early_work);
static int core_topo_early_attempts;

#define CORE_TOPO_EARLY_TRIGGER "/var/lib/luma-bringup/calboot/core-topo-early"
#define CORE_TOPO_EARLY_BLOB "/var/lib/luma-bringup/calboot/afe-custom-topology.bin"

static void q6afe_core_topo_early_work(struct work_struct *w)
{
	struct device_node *np;
	struct device *sdev = NULL;
	struct file *fp;
	loff_t isize, pos = 0;
	static void *topo_va;
	static dma_addr_t topo_da;
	static size_t topo_len;
	ssize_t rd;
	int ret;

	ct_log("early: work run\n");
	np = of_find_compatible_node(NULL, NULL, "qcom,q6asm-dais");
	if (np) {
		sdev = bus_find_device_by_of_node(&platform_bus_type, np);
		of_node_put(np);
	}
	if (!sdev) {
		if (++core_topo_early_attempts < 10) {
			ct_log("early: no q6asm-dais yet, retry %d\n", core_topo_early_attempts);
			schedule_delayed_work(&core_topo_early_work, msecs_to_jiffies(5000));
			return;
		}
		pr_err("core-topo early: q6asm-dais device never appeared\n");
		return;
	}

	fp = filp_open("/var/lib/luma-bringup/calboot/core-topo-override.bin", O_RDONLY, 0);
	if (IS_ERR(fp))
		fp = filp_open(CORE_TOPO_EARLY_BLOB, O_RDONLY, 0);
	if (IS_ERR(fp)) {
		pr_err("core-topo early: no blob file\n");
		return;
	}
	isize = i_size_read(file_inode(fp));
	ct_log("early: blob size %lld\n", (long long)isize);	if (isize <= 0 || isize > 65500) {
		pr_err("core-topo early: bad blob size %lld\n", (long long)isize);
		filp_close(fp, NULL);
		return;
	}
	if (!topo_va || topo_len < (size_t)isize) {
		if (topo_va)
			dma_free_coherent(sdev, topo_len, topo_va, topo_da);
		topo_len = PAGE_ALIGN((size_t)isize);
		topo_va = dma_alloc_coherent(sdev, topo_len, &topo_da, GFP_KERNEL);
		pr_info("core-topo early: asmdai alloc len %zu va %p da 0x%llx\n",
			topo_len, topo_va, (unsigned long long)topo_da);
		ct_log("early: alloc da 0x%llx\n", (unsigned long long)topo_da);	}
	if (!topo_va) {
		filp_close(fp, NULL);
		pr_err("core-topo early: alloc failed\n");
		return;
	}
	rd = kernel_read(fp, topo_va, isize, &pos);
	filp_close(fp, NULL);
	if (rd != isize) {
		pr_err("core-topo early: read failed %zd\n", rd);
		ct_log("early: read failed %zd\n", rd);		return;
	}
	ct_log("early: calling register size %lld\n", (long long)isize);
	{
		dma_addr_t da_send = topo_da;
		struct file *nt = filp_open("/var/lib/luma-bringup/calboot/core-topo-notag", O_RDONLY, 0);

		if (!IS_ERR(nt)) {
			filp_close(nt, NULL);
		} else {
			/* vendor msm_audio_ion ORs smmu_sid (0x1001 & 0xf = 1)
			 * << 32 into every audio IOVA: the ADSP reads mapped
			 * buffers via SID-in-address. Untagged IOVAs fault.
			 */
			da_send |= 0x100000000ULL;
		}
		pr_info("core-topo: da 0x%llx send 0x%llx\n",
			 (unsigned long long)topo_da, (unsigned long long)da_send);
		ret = q6core_register_topologies(da_send, NULL, (u32)isize, 2);
	}
	ct_log("early: register ret %d\n", ret);
	if (ret) {
		pr_err("core-topo early: register failed %d\n", ret);
		return;
	}
	core_topo_early_done = true;
	ct_log("early: DONE registered\n");	pr_info("core-topo early: registered %lld bytes\n", (long long)isize);
}

static struct q6afe_port *q6afe_dbg_get_port(u16 afe_port_id)
{
	struct q6afe_port *p, *ret = NULL;

	if (!g_afe_dbg)
		return NULL;
	guard(spinlock_irqsave)(&g_afe_dbg->port_list_lock);
	list_for_each_entry(p, &g_afe_dbg->port_list, node) {
		if (p->id == afe_port_id) {
			kref_get(&p->refcount);
			ret = p;
			break;
		}
	}
	return ret;
}

static int q6afe_dbg_get_param(u16 afe_port_id, u32 module_id, u32 param_id)
{
	struct q6afe_port *port = q6afe_dbg_get_port(afe_port_id);
	struct {
		struct apr_hdr hdr;
		u16 port_id;
		u16 payload_size;
		u32 payload_address_lsw;
		u32 payload_address_msw;
		u32 mem_map_handle;
		u32 module_id;
		u32 param_id;
		u32 ph_module_id;
		u32 ph_param_id;
		u16 ph_param_size;
		u16 ph_reserved;
	} __packed cmd;
	int ret;

	if (!port)
		return -ENODEV;
	memset(&cmd, 0, sizeof(cmd));
	cmd.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					  APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.src_port = 0;
	cmd.hdr.dest_port = 0;
	cmd.hdr.token = port->token;
	cmd.hdr.opcode = AFE_PORT_CMD_GET_PARAM_V2;
	cmd.port_id = afe_port_id;
	cmd.payload_size = sizeof(afe_dbg_rsp);
	cmd.module_id = module_id;
	cmd.param_id = param_id;
	cmd.ph_module_id = module_id;
	cmd.ph_param_id = param_id;
	cmd.ph_param_size = sizeof(afe_dbg_rsp);
	cmd.ph_reserved = 0;

	afe_dbg_rsp_valid = false;
	afe_dbg_rsp_size = 0;
	ret = apr_send_pkt(port->afe->apr, (struct apr_pkt *)&cmd);
	if (ret < 0)
		goto done;
	ret = wait_event_timeout(afe_dbg_wq, afe_dbg_rsp_valid,
				 msecs_to_jiffies(1000));
	if (!ret || !afe_dbg_rsp_valid) {
		pr_info("afe-dbg GET TIMEOUT port 0x%x mod 0x%x param 0x%x\n", afe_port_id, module_id, param_id);
		ret = -ETIMEDOUT;
		goto done;
	}
	pr_info("afe-dbg GET port 0x%x mod 0x%x param 0x%x rsp %u bytes\n", afe_port_id, module_id, param_id, afe_dbg_rsp_size);
	print_hex_dump(KERN_INFO, "afe-dbg rsp ", DUMP_PREFIX_OFFSET, 16, 4,
		       afe_dbg_rsp, afe_dbg_rsp_size, false);
	ret = 0;
done:
	kref_put(&port->refcount, q6afe_port_free);
	return ret;
}

static int q6afe_dbg_loopback(u32 src_port_id, u16 dst_port_id, int enable)
{
	struct q6afe_port *port = q6afe_dbg_get_port(src_port_id);
	struct {
		u32 minor_version;
		u16 dst_port_id;
		u16 routing_mode;
		u16 enable;
		u16 reserved;
	} __packed cfg = {
		.minor_version = 1,
		.dst_port_id = dst_port_id,
		.routing_mode = 1,
		.enable = enable,
		.reserved = 0,
	};
	int ret;

	if (!port)
		return -ENODEV;
	ret = q6afe_port_set_param_v2(port, &cfg, AFE_PARAM_ID_LOOPBACK_CONFIG,
				      AFE_MODULE_LOOPBACK, sizeof(cfg));
	kref_put(&port->refcount, q6afe_port_free);
	pr_info("afe-dbg loopback %d src 0x%x dst 0x%x ret %d\n", enable, src_port_id, dst_port_id, ret);
	return ret;
}

static ssize_t afe_dbg_getparam_write(struct file *file,
				      const char __user *ubuf,
				      size_t count, loff_t *ppos)
{
	char buf[64];
	u32 mod = 0, prm = 0;

	if (count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = 0;
	if (sscanf(buf, "%x %x", &mod, &prm) != 2)
		return -EINVAL;
	return q6afe_dbg_get_param(0xb030, mod, prm) < 0 ? -EIO : count;
}

static ssize_t afe_dbg_loopback_write(struct file *file,
				     const char __user *ubuf,
				     size_t count, loff_t *ppos)
{
	char buf[32];
	u32 src = 0xb031, dst = 0xb030;
	int en;

	if (count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = 0;
	if (sscanf(buf, "%x %x %d", &src, &dst, &en) != 3) {
		if (sscanf(buf, "%d", &en) != 1)
			return -EINVAL;
	}
	return q6afe_dbg_loopback(src, dst, en ? 1 : 0) < 0 ? -EIO : count;
}

static const struct file_operations afe_dbg_getparam_fops = {
	.write = afe_dbg_getparam_write,
	.llseek = default_llseek,
};

static const struct file_operations afe_dbg_loopback_fops = {
	.write = afe_dbg_loopback_write,
	.llseek = default_llseek,
};


static int q6afe_probe(struct apr_device *adev)
{
	struct q6afe *afe;
	struct device *dev = &adev->dev;

	afe = devm_kzalloc(dev, sizeof(*afe), GFP_KERNEL);
	if (!afe)
		return -ENOMEM;

	q6core_get_svc_api_info(adev->svc_id, &afe->ainfo);
	afe->apr = adev;
	mutex_init(&afe->lock);
	init_waitqueue_head(&afe->wait);
	afe->dev = dev;
	INIT_LIST_HEAD(&afe->port_list);
	spin_lock_init(&afe->port_list_lock);

	dev_set_drvdata(dev, afe);
	g_afe_dbg = afe;
	debugfs_create_file("afe-dbg-getparam", 0200, NULL, NULL,
		&afe_dbg_getparam_fops);
	debugfs_create_file("afe-dbg-loopback", 0200, NULL, NULL,
		&afe_dbg_loopback_fops);

	{
		struct file *ef = filp_open(CORE_TOPO_EARLY_TRIGGER, O_RDONLY, 0);

		if (!IS_ERR(ef)) {
			char c = 0;
			loff_t p = 0;

			kernel_read(ef, &c, 1, &p);
			filp_close(ef, NULL);
			if (c == '1') {
				struct file *wf = filp_open(CORE_TOPO_EARLY_TRIGGER, O_WRONLY, 0);

				if (!IS_ERR(wf)) {
					loff_t p2 = 0;

					kernel_write(wf, "0", 1, &p2);
					filp_close(wf, NULL);
				}
				core_topo_early_armed = true;
				ct_log("=== armed at probe ===\n");
				schedule_delayed_work(&core_topo_early_work, msecs_to_jiffies(20000));
				dev_info(dev, "core-topo early armed\n");
			}
		}
	}

	return devm_of_platform_populate(dev);

}

#ifdef CONFIG_OF
static const struct of_device_id q6afe_device_id[]  = {
	{ .compatible = "qcom,q6afe" },
	{},
};
MODULE_DEVICE_TABLE(of, q6afe_device_id);
#endif

static struct apr_driver qcom_q6afe_driver = {
	.probe = q6afe_probe,
	.callback = q6afe_callback,
	.driver = {
		.name = "qcom-q6afe",
		.of_match_table = of_match_ptr(q6afe_device_id),

	},
};

module_apr_driver(qcom_q6afe_driver);
MODULE_DESCRIPTION("Q6 Audio Front End");
MODULE_LICENSE("GPL v2");
