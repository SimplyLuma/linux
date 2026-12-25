/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Titan sensor client interface; sensor numbers follow MediaTek's protocol.
 * Assisted-by: GPT-6.3 Astra and Qwen3.8 Flash
 */
#ifndef TITAN_SENSOR_H
#define TITAN_SENSOR_H

#include <linux/types.h>

enum titan_sensor_id {
	ACCEL = 1, MAGN = 2, GYRO = 4, LIGHT = 5, PRESSURE = 6, PROX = 8,
	GRAVITY = 9, ROT_VEC = 11, GAME_ROT_VEC = 15, UNCAL_GYRO = 16,
	STEPS = 19, DEV_ORIENT = 27,
};

#define TITAN_WARMUP_COUNT 12

struct titan_sample {
	s64 timestamp;
	s32 value[6];
};

#define TITAN_WATCH_MAX_SECONDS 120

int titan_sensor_watch(u8 id, unsigned int seconds);
int titan_sensor_watch_event(u8 id, struct titan_sample *out);
int titan_sensor_gain(u8 id);
int titan_sensor_capture(u8 id, struct titan_sample *out, unsigned int count);

#endif
