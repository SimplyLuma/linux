/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _Q6_VOICE_COMMON_H
#define _Q6_VOICE_COMMON_H

#include <linux/soc/qcom/apr.h>
#include "q6voice.h"

enum q6voice_service_type {
	Q6VOICE_SERVICE_MVM,
	Q6VOICE_SERVICE_CVP,
	Q6VOICE_SERVICE_CVS,
	Q6VOICE_SERVICE_COUNT
};

struct q6voice_service;

struct q6voice_session {
	struct device *dev;
	struct q6voice_service *svc;
	struct kref refcount;

	u16 port;
	u16 handle;

	wait_queue_head_t wait;

	/* Protect expected_opcode, resp_opcode, resp_data and result */
	spinlock_t lock;
	u32 expected_opcode;
	u32 result;

	/*
	 * Some commands (VSS_IMEMORY_CMD_MAP_PHYSICAL) are not acked with the
	 * generic APR_BASIC_RSP_RESULT: the DSP replies with its own opcode
	 * carrying data (a memory handle). q6voice_common_send_resp() waits
	 * for resp_opcode and hands the payload back.
	 */
	u32 resp_opcode;
	u32 resp_data[4];
};

int q6voice_common_probe(struct apr_device *adev, enum q6voice_service_type type);
void q6voice_common_remove(struct apr_device *adev);

int q6voice_common_callback(struct apr_device *adev, const struct apr_resp_pkt *data);
int q6voice_common_send(struct q6voice_session *s, struct apr_hdr *hdr);
int q6voice_common_send_resp(struct q6voice_session *s, struct apr_hdr *hdr,
			     u32 resp_opcode, u32 *resp_data, size_t resp_words);

struct q6voice_session *q6voice_session_create(enum q6voice_service_type type,
					       enum q6voice_path_type path,
					       struct apr_hdr *hdr);
void q6voice_session_release(struct q6voice_session *s);

/*
 * Name used for the passive MVM/CVS sessions - CVD pairs them with the
 * modem's session by this name. Runtime-writable module parameter of
 * q6voice_common (see the definition for the full story).
 */
const char *q6voice_get_session_name(void);

#endif /*_Q6_VOICE_COMMON_H */
