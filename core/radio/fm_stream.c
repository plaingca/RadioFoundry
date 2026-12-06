// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 AETV contributors
// Half-duplex local cable access. Only the radio task changes audio routing.
// Timed cable PTT is opt-in and restricted to a confirmed lowest-power simplex channel.
#include "config.h"
#if CONFIG_FM_SAMPLE_STREAM
#include <string.h>
#include "radio/fm_stream.h"
#include "debuglink/dl_frame.h"
#include "board.h"
#include "FreeRTOS.h"
#include "task.h"

enum { IDLE, RX, WAIT_PTT, TX };
enum { INFO, OPEN_RX, OPEN_TX, STATUS, READ, WRITE, STOP, CHECK_WRITE, CHECK_READ, OPEN_TX_SCALED, SCALED_INFO, TX_RAM_INFO, OPEN_TX_TIMED, FINISH_WRITE, RX_FLAT_INFO };
#if CONFIG_FM_RX_FILTER_BYPASS
enum { OPEN_RX_BYPASS = 15, RX_BYPASS_INFO };
static volatile bool rx_bypass, rx_bypass_ready;
#endif
#define CAP 2048u
#define MASK (CAP - 1u)
#define BLOCK 800u
#define TIMED_TX_MAX_MS 40000u
static int8_t ring[CAP];
static volatile uint16_t wr, rd, gaps;
static volatile uint8_t state, request;
static volatile uint32_t activity;
static volatile bool wide;
static bool primed;
static volatile bool finishing;
static uint16_t tx_peak = 32768;
static fm_pcm_tx_route_t tx_route;
static volatile bool side_ptt_active;
static volatile bool auto_ptt;
static volatile uint32_t allowed_hz;
static uint32_t auto_hz, deadline;

static fm_pcm_tx_route_t default_route(void)
{
	return board.afsk->pcm_default_route == NULL ? FM_PCM_PROMPT_VOICE : board.afsk->pcm_default_route();
}

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

// One input-task reader. A fresh side-key press after OPEN_TX becomes the
// normal PTT key event. Swallow that side key until released, including
// after STOP or timeout, so its normal long-press action cannot fire.
uint32_t fm_stream_keys(uint32_t raw, uint32_t side, uint32_t ptt)
{
	static bool previous, claimed;
	bool down = (raw & side) != 0;
	bool armed = request == WAIT_PTT && wide;
	if (down && !previous && armed && !auto_ptt) {
		claimed = true;
		side_ptt_active = true;
	}
	if (!down || !armed) {
		side_ptt_active = false;
	}
	if (!down) {
		claimed = false;
	}
	previous = down;
	if (claimed) {
		raw &= ~side;
		if (side_ptt_active) {
			raw |= ptt;
		}
	}
	if (auto_ptt && armed) {
		raw |= ptt;
	}
	return raw;
}

static uint8_t rx_gain = 1;

static uint16_t fill(void)
{
	return (uint16_t)(wr - rd);
}

static void pull(int16_t *out, uint16_t n)
{
	// Interrupt consumer. 200 ms of lead absorb USB scheduling jitter.
	if (!primed && (fill() >= 2 * BLOCK || finishing)) {
		primed = true;
	}
	uint16_t k = 0;
	if (primed) {
		for (; k < n && rd != wr; k++) {
			out[k] = (int16_t)((int32_t)ring[rd++ & MASK] * tx_peak / 128);
		}
		if (k < n) {
			if (!finishing) {
				gaps++;
			}
			primed = false;
		}
	}
	for (; k < n; k++) {
		out[k] = 0;
	}
}

bool fm_stream_tx_ram_armed(void)
{
	return request == WAIT_PTT && (side_ptt_active || auto_ptt) && tx_route == FM_PCM_TX_RAM_FILTERS_OFF;
}

bool fm_stream_timed_key_allowed(uint32_t hz, uint8_t power)
{
	return request != WAIT_PTT || !auto_ptt || (hz == auto_hz && power == 0);
}

bool fm_stream_receiving(void)
{
	return state == RX;
}

#if CONFIG_FM_RX_FILTER_BYPASS
bool fm_stream_rx_bypass(void)
{
	return rx_bypass && (request == RX || state == RX);
}

void fm_stream_rx_bypass_started(void)
{
	taskENTER_CRITICAL();
	rx_bypass_ready = rx_bypass && request == RX && state == RX;
	taskEXIT_CRITICAL();
}

void fm_stream_abort_rx_bypass(void)
{
	taskENTER_CRITICAL();
	if (fm_stream_rx_bypass()) {
		request = state = IDLE;
		rx_bypass_ready = false;
	}
	taskEXIT_CRITICAL();
}

static void put_le(uint8_t *out, uint32_t value, uint8_t bytes)
{
	for (uint8_t i = 0; i < bytes; i++, value >>= 8) {
		out[i] = (uint8_t)value;
	}
}
#endif

void fm_stream_gap(void)
{
	taskENTER_CRITICAL();
	rd = wr;
	gaps++;
	taskEXIT_CRITICAL();
}

void fm_stream_capture(const int16_t *s, uint16_t n)
{
	taskENTER_CRITICAL();
	if (state == RX) {
		if (n > CAP - fill()) {
			gaps++;
			rd = wr;	// discard stale samples, announce a discontinuity
		}
		for (uint16_t i = 0; i < n && i < CAP; i++) {
			int32_t v = (int32_t)s[i] * rx_gain / 256;
			ring[wr++ & MASK] = (int8_t)(v < -128 ? -128 : (v > 127 ? 127 : v));
		}
	}
	taskEXIT_CRITICAL();
}

void fm_stream_service(uint32_t now, bool wide_fm, bool keyed, uint32_t allowed_auto_hz)
{
	wide = wide_fm;
	taskENTER_CRITICAL();
	allowed_hz = keyed && !auto_ptt ? 0 : allowed_auto_hz;
	if (!wide || (int32_t)(now - activity) > 1000 ||
	    (auto_ptt && (allowed_auto_hz != auto_hz || (int32_t)(now - deadline) >= 0)) ||
	    (state == TX && (!keyed || !(side_ptt_active || auto_ptt))) || (state == RX && keyed)) {
		request = IDLE;
	}
	uint8_t want = request;
	taskEXIT_CRITICAL();
	if (want == IDLE) {
		if (state == TX && board.afsk->pcm_stop != NULL) {
			board.afsk->pcm_stop();
		}
		state = IDLE;
		return;
	}
	if (state == IDLE) {
		rd = wr = gaps = 0;
		primed = false;
		finishing = false;
		state = want;
	}
	if (state == WAIT_PTT && keyed && (side_ptt_active || auto_ptt)) {
		if (board.afsk->pcm_start(pull, tx_route)) {
			state = TX;
		} else {
			request = IDLE;
			state = IDLE;
		}
	}
}

size_t fm_stream_command(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap, uint32_t now)
{
	bool open_rx = len != 0 && req[0] == OPEN_RX;
#if CONFIG_FM_RX_FILTER_BYPASS
	bool bypass = len != 0 && req[0] == OPEN_RX_BYPASS;
	open_rx = open_rx || bypass;
#endif
	if (len == 0 || cap < BLOCK + 5 ||
	    ((req[0] == WRITE || req[0] == FINISH_WRITE) ? (len < 2 || len > BLOCK + 1) :
	     req[0] == CHECK_WRITE ? len != BLOCK + 1u :
	     req[0] == OPEN_TX_TIMED ? (len != 9 || le16(req + 1) == 0 || le16(req + 1) > 32768 ||
	                               le16(req + 7) < 250 || le16(req + 7) > TIMED_TX_MAX_MS) :
	     req[0] == OPEN_TX_SCALED ? ((len != 3 && len != 4) ||
	                                (len == 4 && req[3] > FM_PCM_TX_RAM_FILTERS_OFF) ||
	                                le16(req + 1) == 0 || le16(req + 1) > 32768) :
	     open_rx ? (len != 2 || req[1] < 1 || req[1] > 32) : len != 1)) {
		out[0] = DL_ST_BAD_ARG;
		return 1;
	}
	if (board.afsk == NULL || board.afsk->pcm_start == NULL || board.afsk->rx_rate_hz != 8000) {
		out[0] = DL_ST_UNAVAILABLE;
		return 1;
	}
	out[0] = DL_ST_OK;
	size_t size = 1;
	taskENTER_CRITICAL();
	switch (req[0]) {
	case INFO:
		memcpy(out + 1, "FM25\x02", 5);
		size = 6;
		break;
	case SCALED_INFO:
		memcpy(out + 1, "BBFM\x01", 5);
		size = 6;
		break;
	case TX_RAM_INFO:
		if (default_route() != FM_PCM_TX_RAM_FILTERS_OFF) {
			out[0] = DL_ST_UNAVAILABLE;
			break;
		}
		memcpy(out + 1, "RAM\x02", 4);
		size = 5;
		break;
	case RX_FLAT_INFO:
		if (board.afsk == NULL || board.afsk->rx_start_flat == NULL) {
			out[0] = DL_ST_UNAVAILABLE;
			break;
		}
		memcpy(out + 1, "RXF\x01", 4);
		size = 5;
		break;
#if CONFIG_FM_RX_FILTER_BYPASS
	case RX_BYPASS_INFO: {
		if (board.afsk->rx_bypass_report == NULL) {
			out[0] = DL_ST_UNAVAILABLE;
			break;
		}
		fm_rx_bypass_report_t r;
		board.afsk->rx_bypass_report(&r);
		out[1] = r.flags;
		put_le(out + 2, r.rf_saved, 2);
		put_le(out + 4, r.rf_active, 2);
		put_le(out + 6, r.rf_restored, 2);
		put_le(out + 8, r.modem_saved, 4);
		put_le(out + 12, r.modem_active, 4);
		put_le(out + 16, r.modem_restored, 4);
		size = 20;
		break;
	}
	case OPEN_RX_BYPASS:
#endif
	case OPEN_RX:
	case OPEN_TX:
	case OPEN_TX_SCALED:
	case OPEN_TX_TIMED: {
#if CONFIG_FM_RX_FILTER_BYPASS
		if (bypass && (board.afsk->rx_bypass_available == NULL || !board.afsk->rx_bypass_available())) {
			out[0] = DL_ST_UNAVAILABLE;
			break;
		}
#endif
		bool timed = req[0] == OPEN_TX_TIMED;
		uint32_t hz = timed ? ((uint32_t)le16(req + 3) | ((uint32_t)le16(req + 5) << 16)) : 0;
		if (!wide || request != IDLE || state != IDLE ||
		    (timed && (!hz || hz != allowed_hz || default_route() != FM_PCM_TX_RAM_FILTERS_OFF))) {
			out[0] = DL_ST_REFUSED;
			break;
		}
		if (open_rx) {
			rx_gain = req[1];
		} else {
			tx_route = len == 4 ? (fm_pcm_tx_route_t)req[3] :
			           req[0] == OPEN_TX ? FM_PCM_PROMPT_VOICE : default_route();
			tx_peak = req[0] == OPEN_TX ? 32768u : le16(req + 1);
		}
		side_ptt_active = false;	// require a new press for manual sessions
		auto_hz = hz;
		deadline = timed ? now + le16(req + 7) : 0;
		auto_ptt = timed;
#if CONFIG_FM_RX_FILTER_BYPASS
		rx_bypass = bypass;
		rx_bypass_ready = false;
#endif
		request = open_rx ? RX : WAIT_PTT;
		activity = now;
		break;
	}
	case STATUS:
		out[1] = state;
#if CONFIG_FM_RX_FILTER_BYPASS
		if (state == RX && rx_bypass && !rx_bypass_ready) {
			out[1] = IDLE;
		}
#endif
		out[2] = (uint8_t)fill();
		out[3] = (uint8_t)(fill() >> 8);
		out[4] = (uint8_t)gaps;
		out[5] = (uint8_t)(gaps >> 8);
		size = 6;
		activity = now;
		break;
	case READ:
		if (state != RX
#if CONFIG_FM_RX_FILTER_BYPASS
		    || (rx_bypass && !rx_bypass_ready)
#endif
		   ) {
			out[0] = DL_ST_REFUSED;
			break;
		}
		out[1] = (uint8_t)gaps;
		out[2] = (uint8_t)(gaps >> 8);
		size = 3;
		if (fill() < BLOCK) {
			activity = now;
			break;
		}
		while (rd != wr && size < BLOCK + 3u) {
			out[size++] = (uint8_t)ring[rd++ & MASK];
		}
		activity = now;
		break;
	case WRITE:
	case FINISH_WRITE:
		if (state != TX || finishing) {
			out[0] = DL_ST_REFUSED;
			break;
		}
		if (len - 1u > CAP - fill()) {
			out[0] = DL_ST_BUSY;
			break;
		}
		for (uint16_t i = 1; i < len; i++) {
			ring[wr++ & MASK] = (int8_t)req[i];
		}
		finishing = req[0] == FINISH_WRITE;
		out[1] = (uint8_t)fill();
		out[2] = (uint8_t)(fill() >> 8);
		out[3] = (uint8_t)gaps;
		out[4] = (uint8_t)(gaps >> 8);
		size = 5;
		activity = now;
		break;
	case CHECK_WRITE:
	case CHECK_READ:
		if (request != IDLE || state != IDLE) {
			out[0] = DL_ST_REFUSED;
			break;
		}
		if (req[0] == CHECK_WRITE) {
			memcpy(out + 1, req + 1, 4);
			size = 5;
		} else {
			out[1] = out[2] = 0;
			for (unsigned i = 0; i < BLOCK; i++) {
				out[i + 3] = (uint8_t)i;
			}
			size = BLOCK + 3u;
		}
		break;
	case STOP:
		request = IDLE;
		break;
	default:
		out[0] = DL_ST_BAD_ARG;
	}
	taskEXIT_CRITICAL();
	return size;
}
#endif
