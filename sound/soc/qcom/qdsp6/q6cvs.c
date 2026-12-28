// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2012-2017, The Linux Foundation. All rights reserved.
// Copyright (c) 2020, Stephan Gerhold

#include <linux/module.h>
#include <linux/of.h>
#include <linux/soc/qcom/apr.h>
#include "q6cvs.h"
#include "q6voice-common.h"

#define VSS_ISTREAM_CMD_CREATE_PASSIVE_CONTROL_SESSION	0x00011140

struct vss_istream_cmd_create_passive_control_session_cmd {
	struct apr_hdr hdr;

	/* A variable-sized stream name. */
	char name[20];
} __packed;

static inline const char *q6cvs_session_name(enum q6voice_path_type path)
{
	switch (path) {
	case Q6VOICE_PATH_VOICE:
		return q6voice_get_session_name();
	default:
		return NULL;
	}
}

/*
 * The stream carries the vocoder: without it the MVM session runs and the
 * vocproc wires up the ports, but nothing bridges the modem, so the call is
 * silent.
 */
struct q6voice_session *q6cvs_session_create(enum q6voice_path_type path)
{
	struct vss_istream_cmd_create_passive_control_session_cmd cmd;
	const char *session_name;

	memset(&cmd, 0, sizeof(cmd));
	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_ISTREAM_CMD_CREATE_PASSIVE_CONTROL_SESSION;

	session_name = q6cvs_session_name(path);
	if (session_name)
		strscpy(cmd.name, session_name, sizeof(cmd.name));

	return q6voice_session_create(Q6VOICE_SERVICE_CVS, path, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_session_create);

#define VSS_IVOLUME_CMD_MUTE_V2		0x0001138B
#define VSS_IVOLUME_DIRECTION_TX	0
#define VSS_IVOLUME_DIRECTION_RX	1

struct vss_ivolume_cmd_mute_v2_t {
	u16 direction;
	u16 mute_flag;
	u16 ramp_duration_ms;
} __packed;

struct cvs_set_mute_cmd {
	struct apr_hdr hdr;
	struct vss_ivolume_cmd_mute_v2_t mute;
} __packed;

int q6cvs_mute(struct q6voice_session *cvs, u16 direction, bool mute)
{
	struct cvs_set_mute_cmd cmd;

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IVOLUME_CMD_MUTE_V2;

	cmd.mute.direction = direction;
	cmd.mute.mute_flag = mute;
	cmd.mute.ramp_duration_ms = 0;

	return q6voice_common_send(cvs, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_mute);

#define Q6CVS_MAX_COL_INFO_SIZE		324

/*
 * VSS_ISTREAM_CMD_REGISTER_CALIBRATION_DATA_V2 and, with per-vocoder
 * calibration, VSS_ISTREAM_CMD_REGISTER_STATIC_CALIBRATION_DATA: same payload,
 * the caller picks the opcode.
 */
struct cvs_register_cal_cmd {
	struct apr_hdr hdr;
	u32 cal_mem_handle;
	u32 cal_mem_address_lsw;
	u32 cal_mem_address_msw;
	u32 cal_mem_size;
	u8 column_info[Q6CVS_MAX_COL_INFO_SIZE];
} __packed;

int q6cvs_register_cal(struct q6voice_session *cvs, u32 opcode, u32 mem_handle,
		       u64 addr, u32 size, const u8 *col, size_t col_len)
{
	struct cvs_register_cal_cmd cmd;

	memset(&cmd, 0, sizeof(cmd));
	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = opcode;
	cmd.cal_mem_handle = mem_handle;
	cmd.cal_mem_address_lsw = lower_32_bits(addr);
	cmd.cal_mem_address_msw = upper_32_bits(addr);
	cmd.cal_mem_size = size;
	memcpy(cmd.column_info, col, min_t(size_t, col_len, sizeof(cmd.column_info)));

	return q6voice_common_send(cvs, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_register_cal);

int q6cvs_deregister_cal(struct q6voice_session *cvs, u32 opcode)
{
	struct apr_pkt cmd;

	cmd.hdr.pkt_size = APR_HDR_SIZE;
	cmd.hdr.opcode = opcode;

	return q6voice_common_send(cvs, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_deregister_cal);

static int q6cvs_probe(struct apr_device *adev)
{
	return q6voice_common_probe(adev, Q6VOICE_SERVICE_CVS);
}

static const struct of_device_id q6cvs_device_id[]  = {
	{ .compatible = "qcom,q6cvs" },
	{},
};
MODULE_DEVICE_TABLE(of, q6cvs_device_id);

static struct apr_driver qcom_q6cvs_driver = {
	.probe = q6cvs_probe,
	.remove = q6voice_common_remove,
	.callback = q6voice_common_callback,
	.driver = {
		.name = "qcom-q6cvs",
		.of_match_table = of_match_ptr(q6cvs_device_id),
	},
};

module_apr_driver(qcom_q6cvs_driver);

MODULE_AUTHOR("Stephan Gerhold <stephan@gerhold.net>");
MODULE_DESCRIPTION("Q6 Core Voice Stream");
MODULE_LICENSE("GPL v2");

/*
 * In-call recording and playback.
 *
 * These are what make the call's audio reachable from the CPU at all. On this
 * SoC the voice path never crosses the CPU - modem to DSP to the physical
 * ports - so anything that needs the conversation as PCM (a recorder, or
 * bridging the call to a Bluetooth headset over HCI) has nowhere to tap.
 *
 * The DSP can copy the stream to pseudo ports for exactly this: 0x8003 carries
 * what the far end says, 0x8004 what the microphone picks up, and 0x8005 is an
 * input mixed into what the far end hears. The vendor stack uses the same
 * three for call recording and for "in-call music delivery".
 */
#define VSS_IRECORD_CMD_START			0x000112BE
/* Not START+1: the stop opcodes sit in a different range entirely. */
#define VSS_IRECORD_CMD_STOP			0x00011237
#define VSS_IRECORD_PORT_ID_DEFAULT		0x0000FFFF
#define VSS_IRECORD_TAP_POINT_NONE		0x00010F78
#define VSS_IRECORD_TAP_POINT_STREAM_END	0x00010F79
#define VSS_IRECORD_MODE_TX_RX_STEREO		0x00010F7A
#define VSS_IRECORD_MODE_TX_RX_MIXING		0x00010F7B

struct vss_irecord_cmd_start_t {
	u32 rx_tap_point;
	u32 tx_tap_point;
	u16 port_id;
	u32 mode;
} __packed;

struct cvs_start_record_cmd {
	struct apr_hdr hdr;
	struct vss_irecord_cmd_start_t rec;
} __packed;

/**
 * q6cvs_start_record() - start copying the conversation to the record ports
 * @cvs: the stream session
 * @rx: tap the downlink (what the far end says) to pseudo port 0x8003
 * @tx: tap the uplink (the microphone) to pseudo port 0x8004
 *
 * Tapping the uplink has been seen to take the microphone away from the modem
 * instead of copying it, while the downlink copies cleanly.
 */
int q6cvs_start_record(struct q6voice_session *cvs, bool rx, bool tx)
{
	struct cvs_start_record_cmd cmd;

	memset(&cmd, 0, sizeof(cmd));
	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IRECORD_CMD_START;

	cmd.rec.rx_tap_point = rx ? VSS_IRECORD_TAP_POINT_STREAM_END
				  : VSS_IRECORD_TAP_POINT_NONE;
	cmd.rec.tx_tap_point = tx ? VSS_IRECORD_TAP_POINT_STREAM_END
				  : VSS_IRECORD_TAP_POINT_NONE;
	/* Each direction keeps its own pseudo port; the mode is ignored then. */
	cmd.rec.port_id = VSS_IRECORD_PORT_ID_DEFAULT;

	return q6voice_common_send(cvs, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_start_record);

int q6cvs_stop_record(struct q6voice_session *cvs)
{
	struct apr_hdr hdr = {
		.pkt_size = sizeof(hdr),
		.opcode = VSS_IRECORD_CMD_STOP,
	};

	return q6voice_common_send(cvs, &hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_stop_record);

#define VSS_IPLAYBACK_CMD_START		0x000112BD
#define VSS_IPLAYBACK_CMD_STOP		0x00011239
#define VSS_IPLAYBACK_PORT_ID_VOICE	0x00008005

struct vss_iplayback_cmd_start_t {
	u16 port_id;
} __packed;

struct cvs_start_playback_cmd {
	struct apr_hdr hdr;
	struct vss_iplayback_cmd_start_t play;
} __packed;

/**
 * q6cvs_start_playback() - mix audio from pseudo port 0x8005 into the uplink
 * @cvs: the stream session
 *
 * Whatever is written to that port is heard by the far end, which is how a
 * Bluetooth headset's microphone can reach the call without the DSP ever
 * talking to the headset itself.
 */
int q6cvs_start_playback(struct q6voice_session *cvs)
{
	struct cvs_start_playback_cmd cmd;

	memset(&cmd, 0, sizeof(cmd));
	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IPLAYBACK_CMD_START;
	cmd.play.port_id = VSS_IPLAYBACK_PORT_ID_VOICE;

	return q6voice_common_send(cvs, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_start_playback);

int q6cvs_stop_playback(struct q6voice_session *cvs)
{
	struct apr_hdr hdr = {
		.pkt_size = sizeof(hdr),
		.opcode = VSS_IPLAYBACK_CMD_STOP,
	};

	return q6voice_common_send(cvs, &hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_stop_playback);
