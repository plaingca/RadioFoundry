// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 AETV contributors
#ifndef FM_STREAM_H
#define FM_STREAM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
uint32_t fm_stream_keys(uint32_t raw, uint32_t side, uint32_t ptt);
void fm_stream_service(uint32_t now_ms, bool wide_fm, bool keyed, uint32_t allowed_auto_hz);
bool fm_stream_receiving(void);
#if CONFIG_FM_RX_FILTER_BYPASS
bool fm_stream_rx_bypass(void);
void fm_stream_rx_bypass_started(void);
void fm_stream_abort_rx_bypass(void);
#endif
bool fm_stream_tx_ram_armed(void);
bool fm_stream_timed_key_allowed(uint32_t hz, uint8_t power);
void fm_stream_gap(void);
void fm_stream_capture(const int16_t *samples, uint16_t n);
size_t fm_stream_command(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap, uint32_t now);
#endif
