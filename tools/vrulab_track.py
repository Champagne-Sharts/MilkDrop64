#!/usr/bin/env python3
"""VRU lab test track: writes the audio (WAV + MP3) and src/vrulab_sched.h with the same schedule,
so the lab ROM can label every VRU result with the sound that caused it.

Track layout: 2 s of silence, a 0.5 s 1 kHz sync beep (time 0 for the ROM: the first sound the VRU
hears after you press A), then the test segments. Every segment is followed by silence (the VRU ends
a word after 0.4 s of silence and needs a moment to be re-armed).

usage: vrulab_track.py OUT_BASENAME [--header src/vrulab_sched.h]
"""
import sys, wave, subprocess, os
import numpy as np

SR = 44100
rng = np.random.default_rng(64)


def ramp(x, ms=10):
    n = min(len(x) // 2, int(SR * ms / 1000))
    if n > 0:
        w = 0.5 - 0.5 * np.cos(np.linspace(0, np.pi, n))
        x[:n] *= w
        x[-n:] *= w[::-1]
    return x


def db(v):
    return 10 ** (v / 20)


def t_(dur):
    return np.arange(int(SR * dur)) / SR


def tone(f, dur, level=-12):
    return ramp(db(level) * np.sin(2 * np.pi * f * t_(dur)))


def norm_rms(x, rms_db):
    r = np.sqrt(np.mean(x ** 2)) + 1e-12
    x = x * (db(rms_db) / r)
    return np.clip(x, -1, 1)


def vowel(dur, f0=150, formants=((700, 110), (1200, 120), (2600, 160)), rms=-18):
    t = t_(dur)
    x = np.zeros_like(t)
    vib = 1 + 0.01 * np.sin(2 * np.pi * 5 * t)
    for h in range(1, int(4000 / f0)):
        fh = h * f0
        a = sum(np.exp(-0.5 * ((fh - F) / bw) ** 2) for F, bw in formants) + 0.02
        x += a * np.sin(2 * np.pi * fh * np.cumsum(vib) / SR) / h ** 0.3
    return ramp(norm_rms(x, rms), 30)


def syllables(dur, rate=4.0, rms=-18):
    x = vowel(dur, rms=rms)
    t = t_(dur)
    env = np.clip(np.sin(np.pi * rate * t), 0, 1) ** 1.5   # "ba-ba-ba": rate syllables per second
    return norm_rms(x * env, rms)


def am_tone(f, dur, rate=4.0, level=-12):
    t = t_(dur)
    return ramp(db(level) * np.sin(2 * np.pi * f * t) * (0.5 - 0.5 * np.cos(2 * np.pi * rate * t)))


def chirp(f0, f1, dur, level=-12):
    t = t_(dur)
    k = np.log(f1 / f0) / dur
    ph = 2 * np.pi * f0 * (np.exp(k * t) - 1) / k
    return ramp(db(level) * np.sin(ph))


def white(dur, rms=-18):
    return ramp(norm_rms(rng.standard_normal(int(SR * dur)), rms))


def pink(dur, rms=-18):
    n = int(SR * dur)
    X = np.fft.rfft(rng.standard_normal(n))
    f = np.fft.rfftfreq(n, 1 / SR)
    f[0] = 1
    return ramp(norm_rms(np.fft.irfft(X / np.sqrt(f), n), rms))


def drums(dur, bpm=120, rms=-16):
    n = int(SR * dur)
    x = np.zeros(n)
    beat = 60 / bpm
    def add(at, sig):
        i = int(at * SR)
        if i < n:
            m = min(len(sig), n - i)
            x[i:i + m] += sig[:m]
    kt = t_(0.25)
    kick = np.sin(2 * np.pi * (50 + 80 * np.exp(-kt * 30)) * kt) * np.exp(-kt * 12)
    st = t_(0.2)
    snare = rng.standard_normal(len(st)) * np.exp(-st * 20) * 0.6 + np.sin(2 * np.pi * 190 * st) * np.exp(-st * 25) * 0.5
    ht = t_(0.05)
    hat = np.diff(rng.standard_normal(len(ht) + 1)) * np.exp(-ht * 80) * 0.25
    b = 0
    while b * beat < dur:
        add(b * beat, kick if b % 2 == 0 else snare)
        add(b * beat, hat)
        add(b * beat + beat / 2, hat)
        b += 1
    return ramp(norm_rms(x, rms))


def chords(dur, rms=-16):
    t = t_(dur)
    x = np.zeros_like(t)
    prog = [(220, 277.2, 329.6), (196, 246.9, 293.7), (174.6, 220, 261.6), (196, 246.9, 293.7)]
    seg = dur / len(prog)
    for i, ch in enumerate(prog):
        m = (t >= i * seg) & (t < (i + 1) * seg)
        for f in ch:
            ph = (f * t) % 1.0
            x[m] += (2 * ph[m] - 1) * 0.3          # sawtooth
    return ramp(norm_rms(x, rms), 20)


# (label shown on the N64, signal, silence after)
SEGS = []
for f in (100, 150, 200, 300, 400, 500, 700, 1000, 1500, 2000, 3000, 4000, 5000, 6000, 8000, 10000):
    SEGS.append(("%d HZ -12DB" % f, tone(f, 2.0, -12), 2.0))
for lv in (-48, -42, -36, -30, -24, -18, -12, -6, 0):
    SEGS.append(("1K %dDB" % lv, tone(1000, 2.0, lv), 2.0))
for d in (0.1, 0.2, 0.4, 0.8, 1.6, 3.2, 6.4):
    SEGS.append(("1K %dMS" % int(d * 1000), tone(1000, d, -12), 2.0))
SEGS += [
    ("VOWEL A 150HZ", vowel(1.5), 2.0),
    ("BA-BA-BA 4/S", syllables(2.0), 2.0),
    ("1K AM 4HZ", am_tone(1000, 2.0), 2.0),
    ("CHIRP 100-8K", chirp(100, 8000, 2.0), 2.0),
    ("PINK NOISE", pink(2.0), 2.0),
    ("WHITE NOISE", white(2.0), 2.0),
    ("DRUMS 120BPM", drums(4.0), 2.0),
    ("SAW CHORDS", chords(4.0), 2.0),
    ("1K 12S (>10S)", tone(1000, 12.0, -12), 3.0),
]

LEAD = 2.0
sync = tone(1000, 0.5, -6)
parts = [np.zeros(int(SR * LEAD)), sync, np.zeros(int(SR * 2.5))]
t = 0.5 + 2.5                      # time since the sync beep started
sched = []
for label, sig, gap in SEGS:
    sched.append((int(round(t * 1000)), int(round(len(sig) / SR * 1000)), label))
    parts += [sig, np.zeros(int(SR * gap))]
    t += len(sig) / SR + gap
parts.append(np.zeros(int(SR * 2)))
audio = np.concatenate(parts)
pcm = (np.clip(audio, -1, 1) * 32767).astype(np.int16)

out = sys.argv[1]
with wave.open(out + ".wav", "wb") as w:
    w.setnchannels(1)
    w.setsampwidth(2)
    w.setframerate(SR)
    w.writeframes(pcm.tobytes())
subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-i", out + ".wav", "-codec:a", "libmp3lame", "-b:a", "320k", out + ".mp3"], check=True)

hdr = sys.argv[sys.argv.index("--header") + 1] if "--header" in sys.argv else None
if hdr:
    with open(hdr, "w") as h:
        h.write("/* generated by tools/vrulab_track.py: the VRU lab test track's segments, ms after the sync beep */\n")
        h.write("typedef struct { u32 start_ms, dur_ms; const char *label; } LabSeg;\n")
        h.write("#define LAB_NSEG %d\n" % len(sched))
        h.write("static const LabSeg lab_seg[LAB_NSEG] = {\n")
        for s0, d, lb in sched:
            h.write('    { %d, %d, "%s" },\n' % (s0, d, lb))
        h.write("};\n")

with open(out + "_cues.txt", "w") as c:
    c.write("VRU lab test track - cue sheet (times after the sync beep; the file starts with %.1f s of silence)\n\n" % LEAD)
    for i, (s0, d, lb) in enumerate(sched):
        c.write("%2d  %6.1f s  %5.1f s  %s\n" % (i + 1, s0 / 1000, d / 1000, lb))
print("track: %.1f s, %d segments" % (len(audio) / SR, len(sched)))
