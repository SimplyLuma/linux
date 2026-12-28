/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _Q6_CVS_H
#define _Q6_CVS_H

#include "q6voice.h"

struct q6voice_session;

struct q6voice_session *q6cvs_session_create(enum q6voice_path_type path);
int q6cvs_mute(struct q6voice_session *cvs, u16 direction, bool mute);
int q6cvs_start_record(struct q6voice_session *cvs, bool rx, bool tx);
int q6cvs_stop_record(struct q6voice_session *cvs);
int q6cvs_start_playback(struct q6voice_session *cvs);
int q6cvs_stop_playback(struct q6voice_session *cvs);
int q6cvs_register_cal(struct q6voice_session *cvs, u32 opcode, u32 mem_handle,
		       u64 addr, u32 size, const u8 *col, size_t col_len);
int q6cvs_deregister_cal(struct q6voice_session *cvs, u32 opcode);

#endif /*_Q6_CVS_H */
