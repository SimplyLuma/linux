/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _Q6_CVS_H
#define _Q6_CVS_H

#include <linux/types.h>
#include "q6voice.h"

struct q6voice_session;

struct q6voice_session *q6cvs_session_create(enum q6voice_path_type path);
int q6cvs_start_record(struct q6voice_session *cvs, u16 afe_port, bool mixed);
int q6cvs_stop_record(struct q6voice_session *cvs);
int q6cvs_start_playback(struct q6voice_session *cvs, u16 afe_port);
int q6cvs_stop_playback(struct q6voice_session *cvs);

#endif /* _Q6_CVS_H */
