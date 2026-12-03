# asterisk-plc – packet loss concealment for G.711 and G.722 in Asterisk

**Native packet loss concealment for Asterisk's G.711 (A-law, µ-law) and G.722 decoders, with its own loss
detection from the RTP sequence numbers – no jitter buffer needed.** Tested with Asterisk 24.0.0 (Debian 13,
x86_64); GPL-2.0 like Asterisk.

Asterisk's G.711 (A-law, µ-law) and G.722 decoders have no packet loss concealment of their own. A lost
RTP packet simply produces no audio: when Asterisk decodes (transcoding to another codec, recording,
voicemail, conferences), the stream gets shorter by the lost packets and has a hard cut at every loss.
Asterisk's generic PLC (`genericplc` in `codecs.conf`) only works together with a jitter buffer and
only for 8 kHz signed linear, so it never covers G.722 (16 kHz).

## Part of a set

Five repositories for Asterisk 24 that are used together on a production system (VoLTE and SIP trunks, DECT
phones, softphones). Each one also works on its own; [asterisk-hd-voice](https://github.com/gongsearch/asterisk-hd-voice)
builds, tests and installs all of them with one script.

[![build](https://github.com/gongsearch/asterisk-plc/actions/workflows/build.yml/badge.svg)](https://github.com/gongsearch/asterisk-plc/actions/workflows/build.yml)
(every push: Asterisk 24.0.0 with the whole set built and tested)

| Repository | What it adds |
|---|---|
| [asterisk-amr](https://github.com/gongsearch/asterisk-amr) (branch `asterisk-24`) | AMR and AMR-WB: transcoding and pass-through, the complete RFC 4867 payload format, redundancy and CMR rate adaptation |
| [asterisk-evs](https://github.com/gongsearch/asterisk-evs) (branch `asterisk-24`) | 3GPP EVS (the VoLTE codec): transcoding and pass-through, channel-aware mode, CMR, EVS AMR-WB IO <-> AMR-WB |
| [asterisk-opus](https://github.com/gongsearch/asterisk-opus) (branch `asterisk-24`) | open-source Opus transcoding with libopus 1.6: FEC, DRED, deep PLC, FEC adapted to the reported loss |
| **asterisk-plc** (this repository) | packet loss concealment for G.711 and G.722 |
| [asterisk-codec-align](https://github.com/gongsearch/asterisk-codec-align) | re-INVITEs bridged call legs to a common codec, so Asterisk does not transcode; comfort noise for DTX legs, RTCP quality samples |
| [asterisk-hd-voice](https://github.com/gongsearch/asterisk-hd-voice) | `compile.sh`: builds, tests and installs Asterisk 24 with all five |

**Packet loss across the set:** every decoder conceals lost packets itself (no jitter buffer needed), so
Asterisk's `genericplc` can stay off.

| Codec | Recovery and concealment |
|---|---|
| Opus | in-band FEC of the next packet, then Deep REDundancy (DRED, up to 1 s from later packets), then the neural deep PLC of libopus; the FEC strength follows the loss the peer reports via RTCP |
| EVS | redundant frames (switched on by the reported loss; partial copies of a peer's channel-aware mode are used), then the concealment of the 3GPP decoder; comfort noise in DTX pauses |
| AMR, AMR-WB | redundant frames (RFC 4867, switched on by the reported loss), then the concealment of the OpenCORE decoder; CMR asks the peer for a lower bit rate (against congestion) |
| G.711, G.722 | waveform substitution in the spirit of ITU-T G.711 Appendix I, at 8 and 16 kHz |

Which protection pays off at which loss was measured with ViSQOL: [measured speech quality](https://github.com/gongsearch/asterisk-hd-voice#measured-speech-quality).

## What this repository contains

| File | Purpose |
|---|---|
| `codec_plc.patch` | `codecs/codec_alaw.c`, `codec_ulaw.c`, `codec_g722.c`: loss detection and concealment in the decoders (based on the fixed `codec_g722.c`, see below) |
| `codec_g722_offset.patch` | the G.722 decoder offset fix ([asterisk/asterisk#2361](https://github.com/asterisk/asterisk/pull/2361)), only for Asterisk versions that do not contain it yet |
| `codecs/plc_g7xx.h` | the concealer for 8 and 16 kHz (at 8 kHz bit-identical to Asterisk's `main/plc.c`) |
| `tests/` | unit tests (`test_plc.c`) and live test calls with analysis (`plc_live.sh`, `plc_ana.py`) |

## Features

This patch gives the three decoders a native PLC:

* **Concealment:** the waveform substitution of Asterisk's own `main/plc.c` (SpanDSP, in the spirit of
  ITU-T G.711 Appendix I): the pitch period of the last 20 ms is estimated, one period is repeated with
  an overlap-add at both ends, and the substitute fades out by 2.5 % per millisecond (silent after
  50 ms); the first packet after a loss is blended in. `codecs/plc_g7xx.h` has it for 8 and 16 kHz;
  at 8 kHz its output is bit-identical to `main/plc.c`.
* **Loss detection in the decoder:** from gaps in the RTP sequence number, limited by the RTP timestamp
  (several frames per packet, ptime changes). A timestamp gap *without* a sequence gap is DTX / silence
  suppression and is not concealed. Duplicates and late (reordered) packets are dropped. Gaps of more
  than 100 ms are treated as an outage and not filled. Frames without RTP timing (file playback, the
  sample frames of the translator cost calculation) are not affected. No jitter buffer is needed.
* **Jitter buffer:** the decoders set `native_plc`, so interpolated frames of `JITTERBUFFER()` are
  concealed as well (and not counted twice).
* **Fix:** `g722tolin_framein()` wrote at twice the buffer offset. Fixed upstream by
  [asterisk/asterisk#2361](https://github.com/asterisk/asterisk/pull/2361) (merged 2026-12-02, cherry-picked to
  20, 22, 23 and 24); for older versions `codec_g722_offset.patch` carries the same one-line fix.

Changed translators: `alawtolin`, `ulawtolin` (8 kHz), `g722tolin` (8 kHz) and `g722tolin16` (16 kHz).
Not changed: the encoders, and the direct A-law <-> µ-law translator (`codec_a_mu`).

## Results

Test calls through Asterisk 24.0.0 with German speech (12 s, 20 ms packets, every 10th packet dropped
by the sender), G.722 -> A-law and A-law -> G.722:

| | without the patch | with the patch |
|---|---|---|
| received audio (lossless call: 12.00 s) | 10.80 s – 1.2 s missing, a hard cut at every loss | 11.98 s |
| A-law: speech frames not hit by a loss | – | median 43 dB vs. the lossless call (only the frame after a loss is blended) |
| G.722: speech frames after a loss | – | back to 35 dB after ~7 frames (see below) |

The substitute itself is not phase-exact (SNR around 0 dB against the lost original, like any waveform
substitution); its benefit is that the stream keeps its timing and the loss is no longer a click and a
hole.

**G.722 recovery:** G.722 is ADPCM. After a lost packet the decoder's predictor and step size no longer
match the encoder's, so the frames after a loss deviate from a lossless decoding for a while (here:
4 dB in the first frame after the loss, 18 dB after 80 ms, 35 dB after 140 ms). An update of the
decoder state with the re-encoded substitute (as in G.722 Appendix III/IV) was tested and gained only
1-2 dB, at the cost of an encoder running alongside every decoder, so it is not included.

## Installing the patch

Asterisk 24.0.0 (other versions: the patch touches only `codec_alaw.c`, `codec_ulaw.c` and
`codec_g722.c`). Independent of [asterisk-amr](https://github.com/gongsearch/asterisk-amr) and
[asterisk-evs](https://github.com/gongsearch/asterisk-evs).

	cd /usr/src/asterisk-24.0.0
	git clone https://github.com/gongsearch/asterisk-plc.git
	cp ./asterisk-plc/codecs/plc_g7xx.h ./codecs/
	# the G.722 offset fix, only if this Asterisk version does not contain asterisk/asterisk#2361 yet
	patch -p0 -R --dry-run -s <./asterisk-plc/codec_g722_offset.patch >/dev/null 2>&1 \
		|| patch -p0 <./asterisk-plc/codec_g722_offset.patch
	patch -p0 <./asterisk-plc/codec_plc.patch
	make && make install

`codec_plc.patch` expects the fixed `codec_g722.c`: on a version without the fix, apply
`codec_g722_offset.patch` first (the reverse dry run above decides that; it is safe to run again).

## Testing

* `tests/test_plc.c` – unit tests of `plc_g7xx.h`: bit-identical to `main/plc.c` at 8 kHz (300 random
  runs with block sizes 10-40 ms and 15-55 % loss), 16 kHz behaviour (closer to the signal than silence,
  silent after 50 ms, no clicks at the joins), and the loss detection (loss, reordering, duplicates,
  DTX, sequence wrap-around, ptime change, outage, jitter buffer, constant sequence numbers):

	sed '/^static int reload_module/,$d' <asterisk>/main/plc.c > plc_core.c
	gcc -O1 -fsanitize=address,undefined -Itests/stub -I<asterisk>/include -Icodecs \
	    -o test_plc tests/test_plc.c plc_core.c -lm && ./test_plc

* `tests/plc_live.sh` – test calls through a running Asterisk (caller and callee from asterisk-amr's
  `tests/`: `sip_amr_test.py` with the variants `g722`/`pcma`, `uas.py`), recordings of the callee;
  `tests/plc_ana.py` compares them with the lossless call.

## License

GPL-2.0 (like Asterisk; the concealer is derived from Asterisk's `main/plc.c`), see `LICENSE`.
