/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _Q6_CVP_H
#define _Q6_CVP_H

#include "q6voice.h"

struct q6voice_session;

struct q6voice_session *q6cvp_session_create(enum q6voice_path_type path,
					     u16 tx_port, u16 rx_port);
int q6cvp_enable(struct q6voice_session *cvp, bool enable);
int q6cvp_set_rx_volume(struct q6voice_session *cvp, u32 step);

/* Vendor vocproc setup: channel info, topology commit, media format, calibration */
int q6cvp_set_channel_info(struct q6voice_session *cvp, u32 param_id,
			   u32 num_channels, u32 bits_per_sample, const u8 *map);
int q6cvp_topology_commit(struct q6voice_session *cvp);
int q6cvp_set_endpoint_media_format(struct q6voice_session *cvp, u32 param_id,
				    u32 port_id, u16 num_channels,
				    u16 bits_per_sample, u32 sample_rate,
				    const u8 *map);
int q6cvp_register_dev_cfg(struct q6voice_session *cvp, u32 mem_handle,
			   u64 addr, u32 size);
int q6cvp_register_cal(struct q6voice_session *cvp, u32 opcode, u32 mem_handle,
		       u64 addr, u32 size, const u8 *col, size_t col_len);
int q6cvp_deregister(struct q6voice_session *cvp, u32 opcode);

#endif /*_Q6_CVP_H */
