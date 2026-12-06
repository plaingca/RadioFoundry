// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 AETV contributors
// HR_C7000 APRS AFSK (hrc_afsk.h, hal_afsk.h, docs/spec/aprs.md 5).
//
// Transmit: the tones as 8 kHz PCM (afsk_mod, phase continuous) through the prompt FIFO, which feeds the FM modulator
// while transmitting (modem-hrc7000.md 8.4); the board's tx_route mutes the microphone. The DTMF tone generator that
// makes the 1750 Hz burst would need no PCM, but its deviation field tops out near 1.5 kHz, short of APRS's 3 kHz.
// Timer 4 tops the FIFO up every 2 ms, in 32-sample chunks while it has room; after the last chunk it waits a few
// ticks for the FIFO to play out before tx_busy goes false. Speaker PCM stays off the FIFO meanwhile
// (hrc_audio_pcm_hold): its chunks would land between the tones.
//
// Receive: the HR_C7000 copies its demodulated FM audio to the CPU (fm_rx_audio.c); the board's listen hook keeps the
// receiver's audio on the HR_C7000's input. Needs the DMR glue's system interrupt (CONFIG_DMR).
#include "config.h"
#if CONFIG_APRS_AFSK
#include "hrc_afsk.h"
#include "platform.h"
#include "audio_pcm.h"
#include "prompt_fifo.h"
#include "fm_rx_audio.h"
#include "aprs/afsk.h"
#include "radio/fm_stream.h"

#define TICK_US		2000u	// FIFO top-up period: 16 samples' time, half a chunk
#define DRAIN_TICKS	8u	// after the last chunk: 16 ms for what the FIFO still holds

static hrc7000_t *modem;
static const hrc_afsk_board_t *hooks;
static afsk_mod_t mod;
static const uint8_t *tones;
static uint16_t nbits;
static int16_t amp;
static volatile bool busy;
static bool routed;
static bool done;
static uint8_t drain;
static bool irq_set;
#if CONFIG_FM_SAMPLE_STREAM
#define FM_TX_VOICE_BITS ((1u << 6) | (1u << 4))
#define FM_TX_RAM_SOURCE (1u << 0)
#define FM_TX_IRQ (1u << 15)
#define FM_RX_VOICE_FILTER (1u << 6)

static bool flat_rx;
static uint32_t saved_rx_filter;
#if CONFIG_FM_RX_FILTER_BYPASS
static bool upstream_bypass;
static fm_rx_bypass_report_t bypass_report;
#endif
#define FM_TX_RAM_OFFSET 0x30u
#define FM_TX_HALF 256u

static void (*pcm_pull)(int16_t *, uint16_t);
static volatile bool ram_stream;
static uint32_t saved_voice_bits;
static fm_pcm_tx_route_t pcm_route;
static int16_t tx_half[FM_TX_HALF];
static unsigned last_cpu_half;

// Read through the existing debug link's SRAM window after a bench burst.
static volatile struct {
	uint32_t source_before_ptt, source_active, bw_active, irq_mask;
	uint32_t polls, irqs, last_address, halves;
} fm_tx_ram_probe;

static void put_tx_half(unsigned half, const int16_t *samples)
{
	volatile uint8_t *dest = &modem->buf[FM_TX_RAM_OFFSET + half * FM_TX_HALF * 2u];
	for (unsigned i = 0; i < FM_TX_HALF; ++i) {
		uint16_t sample = samples == NULL ? 0 : (uint16_t)samples[i];
		dest[2 * i] = (uint8_t)(sample >> 8);
		dest[2 * i + 1] = (uint8_t)sample;
	}
}

void hrc_afsk_prepare_fm_tx(void)
{
	if (!fm_stream_tx_ram_armed()) {
		return;
	}
	put_tx_half(0, NULL);
	put_tx_half(1, NULL);
	hrc7000_audio_bits(modem, FM_TX_RAM_SOURCE, C7_AUDIO_RING_PLAY);
	fm_tx_ram_probe.source_before_ptt = hrc7000_rd(modem, C7_AUDIO_CONTROL);
}

static void refill_ram(bool from_irq)
{
	unsigned cpu_half = hrc7000_rd(modem, C7_FM_ADDR_SW) & 3u;
	fm_tx_ram_probe.last_address = cpu_half;
	if (from_irq) {
		++fm_tx_ram_probe.irqs;
	} else {
		++fm_tx_ram_probe.polls;
	}
	if (cpu_half == 0 || cpu_half == 3 || cpu_half == last_cpu_half) {
		return;
	}
	last_cpu_half = cpu_half;
	pcm_pull(tx_half, FM_TX_HALF);
	for (unsigned i = 0; i < FM_TX_HALF; ++i) {
		tx_half[i] = (int16_t)((int32_t)tx_half[i] * hooks->tx_ram_full_scale / 32768);
	}
	// The chip's address word names the half available to the CPU (11.2.2.28).
	put_tx_half(cpu_half - 1u, tx_half);
	++fm_tx_ram_probe.halves;
}

void hrc_afsk_check_fm_tx_irq(void)
{
	if (ram_stream && (hrc7000_rd(modem, C7_SYS_INTERP_LIST) & FM_TX_IRQ)) {
		refill_ram(true);
	}
}
#endif

// Generate and push chunks while the FIFO has room (interrupt context, or task level before the timer starts). A chunk
// the full FIFO refused waits in chunk[] for the next tick: the modulator's phase has moved past it
static int16_t chunk[C7_PROMPT_CHUNK];
static bool pending;

static size_t next_chunk(void)
{
#if CONFIG_FM_SAMPLE_STREAM
	if (pcm_pull != NULL) {
		pcm_pull(chunk, C7_PROMPT_CHUNK);
		// Match this board's nominal APRS deviation at full sample scale.
		for (uint16_t i = 0; i < C7_PROMPT_CHUNK; i++) {
			chunk[i] = (int16_t)((int32_t)chunk[i] * (50 * hooks->amp_per_level) / 32768);
		}
		return C7_PROMPT_CHUNK;
	}
#endif
	return afsk_mod(&mod, tones, nbits, amp, chunk, C7_PROMPT_CHUNK);
}

static void fill(void)
{
	for (;;) {
		if (!pending) {
			if (done) {
				return;
			}
			size_t n = next_chunk();
			if (n == 0) {
				done = true;
				return;
			}
			for (size_t i = n; i < C7_PROMPT_CHUNK; i++) {
				chunk[i] = 0;
			}
			pending = true;
		}
		if (!hrc_prompt_push(modem, chunk)) {	// waits after the FIFO showed room (prompt_fifo.h)
			return;
		}
		pending = false;
	}
}

static void tick(void)
{
	hrc_timer_ack(TIMER_AFSK);
#if CONFIG_FM_SAMPLE_STREAM
	if (ram_stream) {
		refill_ram(false);
		return;
	}
#endif
	if (!busy) {
		return;
	}
	fill();
	if (done && !pending && ++drain >= DRAIN_TICKS) {
		hrc_timer_stop(TIMER_AFSK);
		busy = false;
	}
}

void hrc_afsk_attach(hrc7000_t *m, const hrc_afsk_board_t *b)
{
	modem = m;
	hooks = b;
}

// The FIFO to the modulator: speaker PCM held off it first, so no beep chunk lands between the tones
static bool route(bool on)
{
	if (on) {
		hrc_audio_pcm_hold(true);
		routed = hooks->tx_route(true);
		if (!routed) {
			hrc_audio_pcm_hold(false);
		}
		return routed;
	}
	hooks->tx_route(false);
	hrc_audio_pcm_hold(false);
	routed = false;
	return true;
}

static void start_fifo(void)
{
	done = false;
	pending = false;
	drain = 0;
	if (!irq_set) {
		hrc_irq_register(IRQ_TIMER4, tick);
		hrc_irq_enable(IRQ_TIMER4, true);
		irq_set = true;
	}
	fill();
	busy = true;
	hrc_timer_periodic(TIMER_AFSK, TICK_US);
}

#if CONFIG_FM_SAMPLE_STREAM
static fm_pcm_tx_route_t pcm_default_route(void)
{
	return hooks != NULL && hooks->tx_ram_full_scale != 0 ? FM_PCM_TX_RAM_FILTERS_OFF : FM_PCM_PROMPT_VOICE;
}

static bool pcm_start(void (*pull)(int16_t *, uint16_t), fm_pcm_tx_route_t mode)
{
	if (modem == NULL || busy || routed || !route(true)) {
		return false;
	}
	pcm_route = mode;
	pcm_pull = pull;
	uint32_t bw = hrc7000_rd(modem, C7_FM_BANDWIDTH);
	saved_voice_bits = bw & FM_TX_VOICE_BITS;
	if (mode != FM_PCM_PROMPT_VOICE) {
		hrc7000_wr(modem, C7_FM_BANDWIDTH, bw & ~FM_TX_VOICE_BITS);
	}
	if (mode == FM_PCM_TX_RAM_FILTERS_OFF) {
		uint32_t irq = hrc_irq_save();
		put_tx_half(0, NULL);
		put_tx_half(1, NULL);
		last_cpu_half = 0;
		fm_tx_ram_probe.polls = 0;
		fm_tx_ram_probe.irqs = 0;
		fm_tx_ram_probe.halves = 0;
		hrc7000_wr(modem, C7_SYS_INTERP_CLEAR, FM_TX_IRQ);
		hrc7000_audio_bits(modem, FM_TX_RAM_SOURCE, C7_AUDIO_RING_PLAY);
		ram_stream = true;
		busy = true;
		hrc7000_wr(modem, C7_SYS_INTERP_MASK, hrc7000_rd(modem, C7_SYS_INTERP_MASK) | FM_TX_IRQ);
		fm_tx_ram_probe.source_active = hrc7000_rd(modem, C7_AUDIO_CONTROL);
		fm_tx_ram_probe.bw_active = hrc7000_rd(modem, C7_FM_BANDWIDTH);
		fm_tx_ram_probe.irq_mask = hrc7000_rd(modem, C7_SYS_INTERP_MASK);
		if (!irq_set) {
			hrc_irq_register(IRQ_TIMER4, tick);
			hrc_irq_enable(IRQ_TIMER4, true);
			irq_set = true;
		}
		hrc_timer_periodic(TIMER_AFSK, TICK_US);
		hrc_irq_restore(irq);
	} else {
		start_fifo();
	}
	return true;
}
#endif

static bool tx_start(const uint8_t *t, uint16_t n, uint16_t baud, uint16_t mark, uint16_t space, uint8_t level)
{
	if (modem == NULL || busy || n == 0 || baud != AFSK_BAUD || mark != AFSK_MARK_HZ || space != AFSK_SPACE_HZ) {
		return false;	// afsk_mod makes Bell 202 only
	}
	if (!route(true)) {
		return false;
	}
	tones = t;
	nbits = n;
	int32_t a = (int32_t)level * hooks->amp_per_level;
	amp = (int16_t)(a > 32000 ? 32000 : a);
	afsk_mod_init(&mod, 8000u);
	start_fifo();
	return true;
}

static bool tx_busy(void)
{
	return busy;
}

static void tx_stop(void)
{
	uint32_t s = hrc_irq_save();
	hrc_timer_stop(TIMER_AFSK);
	busy = false;
#if CONFIG_FM_SAMPLE_STREAM
	if (ram_stream) {
		ram_stream = false;
		hrc7000_wr(modem, C7_SYS_INTERP_MASK, hrc7000_rd(modem, C7_SYS_INTERP_MASK) & ~FM_TX_IRQ);
		hrc7000_wr(modem, C7_SYS_INTERP_CLEAR, FM_TX_IRQ);
		hrc7000_audio_bits(modem, 0, FM_TX_RAM_SOURCE);
	}
	if (pcm_pull != NULL && pcm_route != FM_PCM_PROMPT_VOICE) {
		uint32_t bw = hrc7000_rd(modem, C7_FM_BANDWIDTH);
		hrc7000_wr(modem, C7_FM_BANDWIDTH, (bw & ~FM_TX_VOICE_BITS) | saved_voice_bits);
	}
	pcm_pull = NULL;
#endif
	hrc_irq_restore(s);
	if (routed) {
		route(false);
	}
}

#if CONFIG_APRS_RX && CONFIG_DMR
static bool rx_start(void)
{
	if (hooks->listen != NULL) {
		hooks->listen(true);
	}
	if (!hrc_fm_rx_start()) {
		if (hooks->listen != NULL) {
			hooks->listen(false);
		}
		return false;
	}
	return true;
}

#if CONFIG_FM_SAMPLE_STREAM
static bool rx_start_flat(void)
{
	// Select discriminator samples before arming the RX RAM interrupt. Keep the RX bandwidth bits.
	uint32_t bw = hrc7000_rd(modem, C7_FM_BANDWIDTH);
	saved_rx_filter = bw & FM_RX_VOICE_FILTER;
	hrc7000_wr(modem, C7_FM_BANDWIDTH, bw & ~FM_RX_VOICE_FILTER);
	if (!rx_start()) {
		hrc7000_wr(modem, C7_FM_BANDWIDTH, bw);
		return false;
	}
	flat_rx = true;
	return true;
}
#endif

static void rx_stop(void)
{
	hrc_fm_rx_stop();
#if CONFIG_FM_SAMPLE_STREAM
	if (flat_rx) {
		uint32_t bw = hrc7000_rd(modem, C7_FM_BANDWIDTH);
		hrc7000_wr(modem, C7_FM_BANDWIDTH, (bw & ~FM_RX_VOICE_FILTER) | saved_rx_filter);
		flat_rx = false;
	}
#endif
#if CONFIG_FM_RX_FILTER_BYPASS
	if (upstream_bypass) {
		bool restored = hooks->rx_filters(false, &bypass_report.rf_saved, &bypass_report.rf_restored);
		bypass_report.modem_restored = hrc7000_rd(modem, C7_FM_BANDWIDTH);
		bypass_report.flags = 0;
		if (restored && ((bypass_report.modem_saved ^ bypass_report.modem_restored) & FM_RX_VOICE_FILTER) == 0) {
			bypass_report.flags = FM_RX_BYPASS_RESTORED;
		}
		upstream_bypass = false;
	}
#endif
	if (hooks->listen != NULL) {
		hooks->listen(false);
	}
}

#if CONFIG_FM_RX_FILTER_BYPASS
static bool rx_bypass_available(void)
{
	return hooks != NULL && hooks->rx_filters != NULL && hooks->rx_filters_available != NULL &&
	       hooks->rx_filters_available();
}

static bool rx_start_bypass(void)
{
	if (!rx_bypass_available() || upstream_bypass) {
		return false;
	}
	bypass_report = (fm_rx_bypass_report_t){ .modem_saved = hrc7000_rd(modem, C7_FM_BANDWIDTH) };
	if (!hooks->rx_filters(true, &bypass_report.rf_saved, &bypass_report.rf_active)) {
		return false;
	}
	upstream_bypass = true;
	bool started = rx_start_flat();
	bypass_report.modem_active = hrc7000_rd(modem, C7_FM_BANDWIDTH);
	if (!started || (bypass_report.modem_active & FM_RX_VOICE_FILTER) != 0) {
		rx_stop();
		return false;
	}
	bypass_report.flags = FM_RX_BYPASS_ACTIVE;
	return true;
}

static void rx_bypass_report(fm_rx_bypass_report_t *report)
{
	*report = bypass_report;
	if (rx_bypass_available()) {
		report->flags |= FM_RX_BYPASS_AVAILABLE;
	}
}

void hrc_afsk_abort_rx_bypass(void)
{
	if (upstream_bypass) {
		rx_stop();
		fm_stream_abort_rx_bypass();
	}
}
#endif
#endif

#if CONFIG_FM_SAMPLE_STREAM
static uint32_t rx_drops(void)
{
	uint32_t halves, lost;
	hrc_fm_rx_stats(&halves, &lost);
	return lost;
}

static void pcm_stop(void)
{
	if (pcm_pull != NULL) {
		tx_stop();
	}
}
#endif

const hal_afsk_t hrc_afsk = {
	.tx_start = tx_start,
#if CONFIG_FM_SAMPLE_STREAM
	.pcm_default_route = pcm_default_route,
	.pcm_start = pcm_start,
	.pcm_stop = pcm_stop,
	.rx_drops = rx_drops,
	.rx_start_flat = rx_start_flat,
#if CONFIG_FM_RX_FILTER_BYPASS
	.rx_bypass_available = rx_bypass_available,
	.rx_start_bypass = rx_start_bypass,
	.rx_bypass_report = rx_bypass_report,
#endif
#endif
	.tx_busy = tx_busy,
	.tx_stop = tx_stop,
#if CONFIG_APRS_RX && CONFIG_DMR
	.rx_rate_hz = HRC7000_FM_RX_RATE,
	.rx_start = rx_start,
	.rx_read = hrc_fm_rx_read,
	.rx_stop = rx_stop,
#endif
};
#endif
