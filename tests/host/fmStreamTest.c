// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 AETV contributors
// Sequential radio task, host task and FIFO interrupt for cable-protocol tests.
#include <assert.h>
#include <string.h>
#include "board.h"
#include "radio/fm_stream.h"
#include "debuglink/dl_frame.h"
static void (*consume)(int16_t *, uint16_t);
static fm_pcm_tx_route_t mode;
static bool start(void (*cb)(int16_t *, uint16_t), fm_pcm_tx_route_t route)
{
	consume = cb;
	mode = route;
	return true;
}
static void stop(void) { consume = NULL; }
static fm_pcm_tx_route_t default_route(void) { return FM_PCM_TX_RAM_FILTERS_OFF; }
static bool flat_rx(void) { return true; }
static const hal_afsk_t af = { .pcm_default_route = default_route, .pcm_start = start, .pcm_stop = stop, .rx_rate_hz = 8000, .rx_start_flat = flat_rx };
const board_t board = { .afsk = &af };

static uint8_t req[801], resp[1024];
static size_t call(uint8_t op, uint16_t n)
{
	req[0] = op;
	return fm_stream_command(req, n, resp, sizeof(resp), 100);
}

static void scaled_tx(void)
{
	assert(call(10, 1) == 6 && memcmp(resp + 1, "BBFM\x01", 5) == 0);
	req[1] = req[2] = 0;
	assert(call(9, 3) == 1 && resp[0] == DL_ST_BAD_ARG);
	req[1] = 5; req[2] = 128;
	assert(call(9, 3) == 1 && resp[0] == DL_ST_BAD_ARG);
	req[1] = 0x40; req[2] = 0x06; // PCM full scale 1600
	req[3] = FM_PCM_TX_RAM_FILTERS_OFF + 1;
	assert(call(9, 4) == 1 && resp[0] == DL_ST_BAD_ARG);
	req[3] = FM_PCM_PROMPT_FILTERS_OFF;
	assert(call(9, 4) == 1 && resp[0] == DL_ST_OK);
	fm_stream_service(200, true, false, 432750000u);
	assert(fm_stream_keys(0, 4, 8) == 0);
	assert(fm_stream_keys(4, 4, 8) == 8);
	fm_stream_service(200, true, true, 432750000u);
	assert(consume != NULL && mode == FM_PCM_PROMPT_FILTERS_OFF);
	for (unsigned i = 0; i < 800; ++i) req[i + 1] = i;
	assert(call(5, 801) == 5 && resp[0] == 0);
	assert(call(5, 801) == 5 && resp[0] == 0);
	int16_t pcm[800];
	consume(pcm, 800);
	for (unsigned i = 0; i < 800; ++i) assert(pcm[i] == ((int8_t)i * 1600 / 128));
	call(6, 1);
	fm_stream_service(201, true, true, 432750000u);
	assert(consume == NULL);
}

static void ram_tx(void)
{
	assert(fm_stream_keys(0, 4, 8) == 0);
	fm_stream_service(201, true, false, 432750000u);
	req[1] = 0x40;
	req[2] = 0x06;
	req[3] = FM_PCM_TX_RAM_FILTERS_OFF;
	assert(call(9, 4) == 1 && resp[0] == DL_ST_OK);
	assert(!fm_stream_tx_ram_armed());
	fm_stream_service(201, true, false, 432750000u);
	assert(fm_stream_keys(4, 4, 8) == 8);
	assert(fm_stream_tx_ram_armed());
	fm_stream_service(201, true, true, 432750000u);
	assert(consume != NULL && mode == FM_PCM_TX_RAM_FILTERS_OFF);
	call(6, 1);
	fm_stream_service(201, true, true, 432750000u);
	assert(consume == NULL && !fm_stream_tx_ram_armed());
	assert(fm_stream_keys(0, 4, 8) == 0);
}

static void timed_tx(void)
{
	const uint32_t hz = 432750000u;
	assert(call(11, 1) == 5 && memcmp(resp + 1, "RAM\x02", 4) == 0);
	req[1] = 0x40;
	req[2] = 0x06;
	for (unsigned i = 0; i < 4; ++i) req[3 + i] = (uint8_t)(hz >> (8 * i));
	req[7] = 0x2c;
	req[8] = 1; // 300 ms, absolute deadline is 400 in this test
	fm_stream_service(100, true, false, hz + 1);
	assert(call(12, 9) == 1 && resp[0] == DL_ST_REFUSED);
	assert(fm_stream_keys(0, 4, 8) == 0);
	fm_stream_service(100, true, false, hz);
	assert(call(12, 9) == 1 && resp[0] == DL_ST_OK);
	assert(fm_stream_keys(0, 4, 8) == 8 && fm_stream_tx_ram_armed());
	assert(fm_stream_timed_key_allowed(hz, 0));
	assert(!fm_stream_timed_key_allowed(hz + 25000u, 0));
	assert(!fm_stream_timed_key_allowed(hz, 1));
	fm_stream_service(200, true, true, hz);
	assert(consume != NULL && mode == FM_PCM_TX_RAM_FILTERS_OFF);
	req[1] = 32;
	assert(call(13, 2) == 5 && resp[0] == 0);
	int16_t tail[32];
	consume(tail, 32);
	assert(tail[0] == 400 && tail[1] == 0);
	consume(tail, 32);
	assert(call(3, 1) == 6 && resp[4] == 0);
	fm_stream_service(400, true, true, hz);
	assert(consume == NULL && fm_stream_keys(0, 4, 8) == 0);
}

int main(void)
{
	assert(call(0, 1) == 6 && memcmp(resp + 1, "FM25\x02", 5) == 0);
	assert(call(14, 1) == 5 && memcmp(resp + 1, "RXF\x01", 4) == 0);
	call(2, 1);
	assert(resp[0] == DL_ST_REFUSED);
	fm_stream_service(100, true, false, 432750000u);
	assert(call(7, 801) == 5 && resp[0] == 0);
	assert(call(8, 1) == 803 && resp[0] == 0 && resp[802] == 31);
	// A side key already down when armed keeps its ordinary function.
	assert(fm_stream_keys(4, 4, 8) == 4);
	call(2, 1);
	assert(resp[0] == 0);
	fm_stream_service(100, true, false, 432750000u);
	assert(consume == NULL);
	call(5, 801);
	assert(resp[0] == DL_ST_REFUSED);
	fm_stream_service(100, true, true, 432750000u);
	assert(consume == NULL && fm_stream_keys(4, 4, 8) == 4);
	assert(fm_stream_keys(0, 4, 8) == 0);
	assert(fm_stream_keys(6, 4, 8) == 10);
	fm_stream_service(100, true, true, 432750000u);
	assert(consume != NULL);
	assert(call(8, 1) == 1 && resp[0] == DL_ST_REFUSED);
	int16_t pcm[800];
	consume(pcm, 32);
	for (unsigned i = 0; i < 32; i++) assert(pcm[i] == 0);
	for (unsigned i = 0; i < 800; i++) req[i + 1] = (uint8_t)i;
	assert(call(5, 801) == 5 && resp[0] == 0);
	assert(call(5, 801) == 5 && resp[0] == 0);
	call(5, 801);
	assert(resp[0] == DL_ST_BUSY);
	consume(pcm, 800);
	for (unsigned i = 0; i < 800; i++) assert(pcm[i] == (int8_t)i * 256);
	consume(pcm, 800);
	consume(pcm, 32);
	call(3, 1);
	assert(resp[4] == 1);
	fm_stream_service(1200, true, true, 432750000u);
	assert(consume == NULL && fm_stream_keys(4, 4, 8) == 0);
	assert(fm_stream_keys(0, 4, 8) == 0 && fm_stream_keys(4, 4, 8) == 4);
	req[1] = 1;
	call(1, 2);
	assert(resp[0] == 0);
	fm_stream_service(100, true, false, 432750000u);
	assert(fm_stream_receiving());
	for (unsigned i = 0; i < 800; i++) pcm[i] = (int8_t)i * 256;
	fm_stream_capture(pcm, 800);
	assert(call(4, 1) == 803 && resp[0] == 0);
	for (unsigned i = 0; i < 800; i++) assert(resp[i + 3] == (uint8_t)i);
	for (int i = 0; i < 3; i++) fm_stream_capture(pcm, 800);
	assert(call(4, 1) == 803 && resp[1] == 1);
	call(6, 1);
	fm_stream_service(100, true, false, 432750000u);
	assert(!fm_stream_receiving());
	assert(fm_stream_keys(0, 4, 8) == 0);
	call(2, 1);
	assert(fm_stream_keys(4, 4, 8) == 8);
	fm_stream_service(200, true, true, 432750000u);
	assert(consume != NULL);
	call(6, 1);
	fm_stream_service(201, true, true, 432750000u);
	assert(consume == NULL);
	call(2, 1);
	assert(fm_stream_keys(4, 4, 8) == 0);
	assert(fm_stream_keys(0, 4, 8) == 0);
	assert(fm_stream_keys(4, 4, 8) == 8);
	fm_stream_service(205, true, true, 432750000u);
	assert(consume != NULL);
	assert(fm_stream_keys(0, 4, 8) == 0);
	fm_stream_service(210, true, false, 432750000u);
	assert(consume == NULL);
	scaled_tx();
	ram_tx();
	timed_tx();
	return 0;
}
