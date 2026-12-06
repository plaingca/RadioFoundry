// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 AETV contributors
// HR_C7000 APRS AFSK for the boards (hrc_afsk.c, hal_afsk.h, docs/spec/aprs.md 5): transmit through the modem's prompt
// FIFO, receive from its FM receive audio (fm_rx_audio.h). The board supplies the audio routing.
#ifndef HRC_AFSK_H
#define HRC_AFSK_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "hal_afsk.h"
#include "modem/hrc7000/hrc7000.h"

typedef struct {
	// Transmit routing: on puts the prompt FIFO on the modulator with the microphone muted, off undoes it. Refuses
	// (false) when the radio isn't transmitting FM. Task level
	bool (*tx_route)(bool on);
	// Receive routing while APRS listens: the FM audio stays on the HR_C7000's input (fm_rx_audio.h). May be NULL
	void (*listen)(bool on);
#if CONFIG_FM_RX_FILTER_BYPASS
	bool (*rx_filters_available)(void);
	bool (*rx_filters)(bool bypass, uint16_t *saved, uint16_t *readback);
#endif
	// PCM amplitude per level step (level 50 is the nominal 3 kHz peak; the modulator gain differs per board)
	int16_t amp_per_level;
	uint16_t tx_ram_full_scale;	// calibrated TX RAM PCM peak, 0 when unavailable
} hrc_afsk_board_t;

#if CONFIG_APRS_AFSK
// Once, from the radio init, after the modem is attached
void hrc_afsk_attach(hrc7000_t *modem, const hrc_afsk_board_t *board);

// Receive works only with CONFIG_APRS_RX and the DMR glue's system interrupt (CONFIG_DMR); otherwise rx_start is NULL
extern const hal_afsk_t hrc_afsk;
#if CONFIG_FM_SAMPLE_STREAM
void hrc_afsk_check_fm_tx_irq(void);
void hrc_afsk_prepare_fm_tx(void);
#if CONFIG_FM_RX_FILTER_BYPASS
void hrc_afsk_abort_rx_bypass(void);
#endif
#endif
#endif

#endif
