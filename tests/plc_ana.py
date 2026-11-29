#!/usr/bin/env python3
# compare the recordings of plc_live.sh (labels "old" = without, "plc" = with the patch); usage: plc_ana.py <dir>; needs numpy, ffmpeg
import struct, subprocess, sys, wave
import numpy as np
D = sys.argv[1]
ALAW = np.zeros(256, np.int16)
for c in range(256):
    a = c ^ 0x55; t = (a & 0x0f) << 4; seg = (a & 0x70) >> 4
    t = t + 8 if seg == 0 else (t + 0x108) << (seg - 1)
    ALAW[c] = t if a & 0x80 else -t
def payloads(p):
    d = open(p, "rb").read(); o = 0; out = []
    while o + 6 <= len(d):
        n, i = struct.unpack(">HI", d[o:o + 6]); out.append(d[o + 6:o + 6 + n]); o += 6 + n
    return b"".join(out)
def pcm(label, case):
    raw = payloads("%s/rec-%s-%s.bin" % (D, label, case))
    if case.startswith("g722"):   # callee pcma
        return ALAW[np.frombuffer(raw, np.uint8)].astype(float), 8000
    r = subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "g722", "-i", "-", "-f", "s16le", "-"], input=raw, capture_output=True).stdout
    return np.frombuffer(r, np.int16).astype(float), 16000
def save(x, rate, name):
    w = wave.open("%s/%s.wav" % (D, name), "wb"); w.setnchannels(1); w.setsampwidth(2); w.setframerate(rate)
    w.writeframes(np.clip(x, -32768, 32767).astype(np.int16).tobytes()); w.close()
def align(x, ref):
    n = min(len(ref), len(x), 4 * 16000)
    c = np.correlate(x[:n], ref[:n // 2], "full")[n // 2 - 1:]
    return int(np.argmax(c[: n // 2]))
for case in ("g722", "pcma"):
    ref, rate = pcm("plc", case + "-0")
    f = rate // 50
    print("== %s -> %s (output %d Hz)" % (case, "PCMA" if case == "g722" else "G.722", rate))
    for label in ("old", "plc"):
        x, _ = pcm(label, case + "-10")
        r0, _ = pcm(label, case + "-0")
        save(x, rate, "%s-%s-loss10" % (label, case))
        print("   %-3s: lossless call %.2f s, with 10%% loss %.2f s (%+.0f ms)" % (label, len(r0) / rate, len(x) / rate, (len(x) - len(r0)) * 1000 / rate))
    save(ref, rate, "ref-%s" % case)
    # PLC run: align to the lossless run, compare the lost 20 ms slots with silence (what a gap would give)
    x, _ = pcm("plc", case + "-10")
    best = None
    for o in range(-400, 401):
        a = x[max(0, o):]; b = ref[max(0, -o):]; n = min(len(a), len(b), 3 * rate)
        if n <= 0: continue
        e = np.sum((a[:n] - b[:n]) ** 2)
        if best is None or e < best[0]: best = (e, o)
    o = best[1]; a = x[max(0, o):]; b = ref[max(0, -o):]; n = min(len(a), len(b))
    a, b = a[:n], b[:n]
    err = (a - b) ** 2
    # the lost slots are where the error is largest per 20 ms (packets idx % 10 == 3)
    slots = n // f; per = np.array([err[i * f:(i + 1) * f].sum() for i in range(slots)])
    eref = np.array([(b[i * f:(i + 1) * f] ** 2).sum() for i in range(slots)])
    phase = max(range(10), key=lambda p: per[p::10].sum())
    lost = np.arange(phase, slots, 10)
    voiced = lost[eref[lost] > np.percentile(eref, 40)]
    snr_plc = 10 * np.log10(eref[voiced].sum() / per[voiced].sum())
    better = np.mean(per[voiced] < eref[voiced]) * 100
    rest = np.setdiff1d(np.arange(slots), lost)
    rest = rest[eref[rest] > np.percentile(eref, 40)]
    snr_rest = 10 * np.log10(eref[rest] / (per[rest] + 1e-9))
    print("        other speech slots vs. the lossless call: median %.1f dB, %.0f %% above 25 dB" % (np.median(snr_rest), np.mean(snr_rest > 25) * 100))
