// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2012-2017, The Linux Foundation. All rights reserved.
// Copyright (c) 2020, Stephan Gerhold

#include <linux/module.h>
#include <linux/of.h>
#include <linux/soc/qcom/apr.h>
#include <linux/string.h>
#include "q6cvs.h"
#include "q6mvm.h"
#include "q6voice-common.h"

#define VSS_ISTREAM_CMD_CREATE_PASSIVE_CONTROL_SESSION	0x00011140
#define VSS_IRECORD_CMD_START				0x000112BE
#define VSS_IRECORD_CMD_STOP				0x00011237
#define VSS_IRECORD_TAP_POINT_STREAM_END		0x00010F79
#define VSS_IRECORD_MODE_TX_RX_STEREO			0x00010F7A
#define VSS_IRECORD_MODE_TX_RX_MIXING			0x00010F7B
#define VSS_IPLAYBACK_CMD_START				0x000112BD
#define VSS_IPLAYBACK_CMD_STOP				0x00011239

struct vss_istream_cmd_create_passive_control_session_cmd {
	struct apr_hdr hdr;

	/* The stream name, the same the MVM session was created with */
	char name[20];
} __packed;

struct vss_irecord_cmd_start_cmd {
	struct apr_hdr hdr;
	u32 rx_tap_point;
	u32 tx_tap_point;
	u16 port_id;
	u32 mode;
} __packed;

struct vss_iplayback_cmd_start_cmd {
	struct apr_hdr hdr;
	u16 port_id;
} __packed;

/*
 * The modem owns the stream (full control); a passive session by the same name
 * gives us a handle to it, which the uplink unmute is sent to.
 */
struct q6voice_session *q6cvs_session_create(enum q6voice_path_type path)
{
	struct vss_istream_cmd_create_passive_control_session_cmd cmd = { };
	const char *session_name = q6mvm_session_name(path);

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_ISTREAM_CMD_CREATE_PASSIVE_CONTROL_SESSION;
	if (session_name)
		strscpy(cmd.name, session_name, sizeof(cmd.name));

	return q6voice_session_create(Q6VOICE_SERVICE_CVS, path, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_session_create);

/*
 * Record both directions of the call, at the end of the stream (after the
 * decoder for the downlink, before the encoder for the uplink, so a muted
 * uplink records as silence), into one AFE pseudo port: uplink left and
 * downlink right, or the two mixed into one channel. The port has to have as
 * many channels.
 */
int q6cvs_start_record(struct q6voice_session *cvs, u16 afe_port, bool mixed)
{
	struct vss_irecord_cmd_start_cmd cmd = { };

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IRECORD_CMD_START;
	cmd.rx_tap_point = VSS_IRECORD_TAP_POINT_STREAM_END;
	cmd.tx_tap_point = VSS_IRECORD_TAP_POINT_STREAM_END;
	cmd.port_id = afe_port;
	cmd.mode = mixed ? VSS_IRECORD_MODE_TX_RX_MIXING : VSS_IRECORD_MODE_TX_RX_STEREO;

	return q6voice_common_send(cvs, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_start_record);

int q6cvs_stop_record(struct q6voice_session *cvs)
{
	struct apr_hdr hdr = { };

	hdr.pkt_size = sizeof(hdr);
	hdr.opcode = VSS_IRECORD_CMD_STOP;

	return q6voice_common_send(cvs, &hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_stop_record);

/* Mix what is played into the AFE pseudo port into the call's uplink */
int q6cvs_start_playback(struct q6voice_session *cvs, u16 afe_port)
{
	struct vss_iplayback_cmd_start_cmd cmd = { };

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IPLAYBACK_CMD_START;
	cmd.port_id = afe_port;

	return q6voice_common_send(cvs, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_start_playback);

int q6cvs_stop_playback(struct q6voice_session *cvs)
{
	struct apr_hdr hdr = { };

	hdr.pkt_size = sizeof(hdr);
	hdr.opcode = VSS_IPLAYBACK_CMD_STOP;

	return q6voice_common_send(cvs, &hdr);
}
EXPORT_SYMBOL_GPL(q6cvs_stop_playback);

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
MODULE_LICENSE("GPL");
