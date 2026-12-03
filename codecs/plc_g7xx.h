/*
 * asterisk-plc: packet loss concealment for the G.711 and G.722 decoders of Asterisk
 *
 * The concealer is the waveform-substitution algorithm of main/plc.c (SpanDSP, Steve Underwood,
 * in the spirit of ITU-T G.711 Appendix I): on a loss, the pitch period is estimated (AMDF) from
 * the last 20 ms, one period is repeated with a 1/4-period overlap-add at both ends, and the
 * substitute fades out by 2.5 % per millisecond (silent after 50 ms). Here it is parameterised
 * by the sample rate (8 or 16 kHz); at 8 kHz it gives exactly the output of main/plc.c.
 *
 * Losses are detected in the decoder itself (Asterisk's generic PLC needs a jitter buffer and only
 * works for slin at 8 kHz): from gaps in the RTP sequence number, limited by the RTP timestamp.
 * A timestamp gap without a sequence gap is DTX / silence suppression and is not concealed.
 * Interpolated (empty) frames of a jitter buffer are concealed as well (native_plc).
 *
 * Copyright (C) 2004 Steve Underwood (main/plc.c)
 * Copyright (C) 2026 asterisk-plc contributors
 *
 * This program is free software, distributed under the terms of the GNU General Public License
 * Version 2. See the LICENSE file.
 */

#ifndef ASTERISK_PLC_G7XX_H
#define ASTERISK_PLC_G7XX_H

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define G7XX_PLC_MAX_RATE      16000
#define G7XX_PLC_PITCH_MIN     (120 * (G7XX_PLC_MAX_RATE / 8000))  /* longest period (66 Hz), samples */
#define G7XX_PLC_HISTORY_MAX   (160 * (G7XX_PLC_MAX_RATE / 8000) + G7XX_PLC_PITCH_MIN)
#define G7XX_MAX_CONCEAL_MS    100   /* longest gap that is filled (a longer one is an outage) */

struct g7xx_plc {
	int pitch_min;          /* longest pitch period (66 Hz) */
	int pitch_max;          /* shortest pitch period (200 Hz) */
	int span;               /* AMDF correlation span (20 ms) */
	int hist_len;           /* span + pitch_min */
	int rate_factor;        /* 1 at 8 kHz, 2 at 16 kHz. No double in this struct: it would need 8-byte alignment,
	                         * but Asterisk places the codec state only 4-byte aligned on 32-bit ARM (SIGBUS) */
	int missing_samples;    /* consecutive concealed samples */
	int pitch_offset;
	int pitch;
	float pitchbuf[G7XX_PLC_PITCH_MIN];
	int16_t history[G7XX_PLC_HISTORY_MAX];
	int buf_ptr;
};

static inline void g7xx_plc_init(struct g7xx_plc *s, int rate)
{
	const int r = rate >= 16000 ? 2 : 1;

	memset(s, 0, sizeof(*s));
	s->pitch_min = 120 * r;
	s->pitch_max = 40 * r;
	s->span = 160 * r;
	s->hist_len = s->span + s->pitch_min;
	s->rate_factor = r;
}

/* attenuation per sample (2.5 % per ms) */
static inline double g7xx_att(const struct g7xx_plc *s)
{
	return 0.0025 / s->rate_factor;
}

static inline int16_t g7xx_fsaturate(double damp)
{
	if (damp > 32767.0) {
		return INT16_MAX;
	}
	if (damp < -32768.0) {
		return INT16_MIN;
	}
	return (int16_t) rint(damp);
}

static inline void g7xx_save_history(struct g7xx_plc *s, int16_t *buf, int len)
{
	if (len >= s->hist_len) {
		memcpy(s->history, buf + len - s->hist_len, sizeof(int16_t) * s->hist_len);
		s->buf_ptr = 0;
		return;
	}
	if (s->buf_ptr + len > s->hist_len) {
		memcpy(s->history + s->buf_ptr, buf, sizeof(int16_t) * (s->hist_len - s->buf_ptr));
		len -= (s->hist_len - s->buf_ptr);
		memcpy(s->history, buf + (s->hist_len - s->buf_ptr), sizeof(int16_t) * len);
		s->buf_ptr = len;
		return;
	}
	memcpy(s->history + s->buf_ptr, buf, sizeof(int16_t) * len);
	s->buf_ptr += len;
}

static inline void g7xx_normalise_history(struct g7xx_plc *s)
{
	int16_t tmp[G7XX_PLC_HISTORY_MAX];

	if (s->buf_ptr == 0) {
		return;
	}
	memcpy(tmp, s->history, sizeof(int16_t) * s->buf_ptr);
	memmove(s->history, s->history + s->buf_ptr, sizeof(int16_t) * (s->hist_len - s->buf_ptr));
	memcpy(s->history + s->hist_len - s->buf_ptr, tmp, sizeof(int16_t) * s->buf_ptr);
	s->buf_ptr = 0;
}

static inline int g7xx_amdf_pitch(int min_pitch, int max_pitch, const int16_t amp[], int len)
{
	int i, j, acc, min_acc = INT_MAX, pitch = min_pitch;

	for (i = max_pitch; i <= min_pitch; i++) {
		acc = 0;
		for (j = 0; j < len; j++) {
			acc += abs(amp[i + j] - amp[j]);
		}
		if (acc < min_acc) {
			min_acc = acc;
			pitch = i;
		}
	}
	return pitch;
}

/* a block of received (decoded) audio; after a concealment its start is blended with the substitute */
static inline void g7xx_plc_rx(struct g7xx_plc *s, int16_t amp[], int len)
{
	int i, pitch_overlap;
	float old_step, new_step, old_weight, new_weight, gain;

	if (s->missing_samples) {
		pitch_overlap = s->pitch >> 2;
		if (pitch_overlap > len) {
			pitch_overlap = len;
		}
		gain = 1.0 - s->missing_samples * g7xx_att(s);
		if (gain < 0.0) {
			gain = 0.0;
		}
		new_step = 1.0 / pitch_overlap;
		old_step = new_step * gain;
		new_weight = new_step;
		old_weight = (1.0 - new_step) * gain;
		for (i = 0; i < pitch_overlap; i++) {
			amp[i] = g7xx_fsaturate(old_weight * s->pitchbuf[s->pitch_offset] + new_weight * amp[i]);
			if (++s->pitch_offset >= s->pitch) {
				s->pitch_offset = 0;
			}
			new_weight += new_step;
			old_weight -= old_step;
			if (old_weight < 0.0) {
				old_weight = 0.0;
			}
		}
		s->missing_samples = 0;
	}
	g7xx_save_history(s, amp, len);
}

/* len missing samples: synthesise a substitute */
static inline void g7xx_plc_fillin(struct g7xx_plc *s, int16_t amp[], int len)
{
	const int hl = s->hist_len;
	int i, pitch_overlap;
	float old_step, new_step, old_weight, new_weight, gain;

	if (s->missing_samples == 0) {
		g7xx_normalise_history(s);
		s->pitch = g7xx_amdf_pitch(s->pitch_min, s->pitch_max, s->history + hl - s->span - s->pitch_min, s->span);
		pitch_overlap = s->pitch >> 2;
		for (i = 0; i < s->pitch - pitch_overlap; i++) {
			s->pitchbuf[i] = s->history[hl - s->pitch + i];
		}
		new_step = 1.0 / pitch_overlap;
		new_weight = new_step;
		for (; i < s->pitch; i++) {
			s->pitchbuf[i] = s->history[hl - s->pitch + i] * (1.0 - new_weight) + s->history[hl - 2 * s->pitch + i] * new_weight;
			new_weight += new_step;
		}
		gain = 1.0;
		new_step = 1.0 / pitch_overlap;
		old_step = new_step;
		new_weight = new_step;
		old_weight = 1.0 - new_step;
		for (i = 0; i < pitch_overlap && i < len; i++) {
			amp[i] = g7xx_fsaturate(old_weight * s->history[hl - 1 - i] + new_weight * s->pitchbuf[i]);
			new_weight += new_step;
			old_weight -= old_step;
			if (old_weight < 0.0) {
				old_weight = 0.0;
			}
		}
		s->pitch_offset = i;
	} else {
		gain = 1.0 - s->missing_samples * g7xx_att(s);
		i = 0;
	}
	for (; gain > 0.0 && i < len; i++) {
		amp[i] = s->pitchbuf[s->pitch_offset] * gain;
		gain -= g7xx_att(s);
		if (++s->pitch_offset >= s->pitch) {
			s->pitch_offset = 0;
		}
	}
	for (; i < len; i++) {
		amp[i] = 0;
	}
	s->missing_samples += len;
	g7xx_save_history(s, amp, len);
}

/* ---- loss detection from the RTP sequence number and timestamp (ms) of the frames ---- */
struct g7xx_gap {
	int have_seq;
	unsigned short last_seq;
	int have_ts;
	long next_ts;   /* ms: timestamp the next frame should have */
	long last_len;  /* ms: length of the last frame (packet) */
	long plc_ms;    /* ms concealed for interpolated frames since the last packet */
};

/*
 * A received frame: returns the milliseconds to conceal before it, or -1 if it is a duplicate or
 * arrived too late (its time has passed: drop it). has_ts is 0 for frames without RTP timing (the
 * sample frames of the translator cost calculation, which all carry seqno 0): nothing is detected.
 */
static inline long g7xx_gap_check(struct g7xx_gap *g, int has_ts, unsigned short seqno, long ts, long len)
{
	long lost_packets = 0, lost = 0;

	if (!has_ts) {
		return 0;
	}
	if (g->have_seq) {
		short d = (short) (seqno - g->last_seq);

		if (d <= 0 && d > -100) {
			/* duplicate or late, unless the timestamp moves on (a sender with a constant number) */
			if (!g->have_ts || ts < g->next_ts - g->last_len / 2) {
				return -1;
			}
			d = 1;
		}
		if (d > 1) {
			lost_packets = d - 1;
		}
	}
	g->have_seq = 1;
	g->last_seq = seqno;

	if (g->have_ts) {
		const long gap = ts - g->next_ts;

		if (gap < -G7XX_MAX_CONCEAL_MS || gap > 60000) {
			lost_packets = 0; /* timestamp jump (new stream, resync) */
		} else if (lost_packets) {
			/* the timestamp limits it: several frames per packet, or a sender that skips numbers */
			lost = lost_packets * g->last_len;
			if (lost > gap) {
				lost = gap > 0 ? gap : 0;
			}
		}
	} else {
		lost_packets = 0;
	}
	lost -= g->plc_ms; /* already concealed for interpolated frames of a jitter buffer */
	if (lost < 0) {
		lost = 0;
	}
	if (lost > G7XX_MAX_CONCEAL_MS) {
		lost = 0; /* an outage, not a loss: do not stretch the stream */
	}
	g->plc_ms = 0;
	g->have_ts = 1;
	g->next_ts = ts + len;
	g->last_len = len > 0 ? len : 20;
	return lost;
}

/* an interpolated (empty) frame of a jitter buffer of len ms */
static inline void g7xx_gap_interpolated(struct g7xx_gap *g, long len)
{
	g->plc_ms += len; /* subtracted from the next detected gap (the timestamp still shows it) */
}

#ifdef _ASTERISK_TRANSLATE_H
/*
 * For the framein callback of a decoder to slin at rate (8000/16000) that writes f's samples at
 * pvt->outbuf.i16 + pvt->samples after this: conceals what was lost before f, or the whole of an
 * interpolated frame. Returns 1 if f is done (interpolated, or dropped as duplicate/late),
 * 0 to decode it now (then call g7xx_plc_rx() on the decoded samples).
 */
static inline int g7xx_plc_framein(struct ast_trans_pvt *pvt, struct g7xx_plc *plc, struct g7xx_gap *gap,
	struct ast_frame *f, int rate)
{
	const int per_ms = rate / 1000;
	const int out = (int) ((long) f->samples * rate / pvt->t->src_codec.sample_rate);
	long ms;
	int n;

	if (!f->datalen || !f->data.ptr) {
		if (out > 0 && pvt->samples + out <= pvt->t->buffer_samples) {
			g7xx_plc_fillin(plc, pvt->outbuf.i16 + pvt->samples, out);
			pvt->samples += out;
			pvt->datalen += out * sizeof(int16_t);
			g7xx_gap_interpolated(gap, out / per_ms);
		}
		return 1;
	}
	ms = g7xx_gap_check(gap, (f->flags & AST_FRFLAG_HAS_TIMING_INFO) != 0, f->seqno, f->ts, f->len);
	if (ms < 0) {
		return 1;
	}
	n = ms * per_ms;
	if (n > 0 && pvt->samples + n + out <= pvt->t->buffer_samples) {
		g7xx_plc_fillin(plc, pvt->outbuf.i16 + pvt->samples, n);
		pvt->samples += n;
		pvt->datalen += n * sizeof(int16_t);
	}
	return 0;
}
#endif

#endif /* ASTERISK_PLC_G7XX_H */
