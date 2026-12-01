#!/usr/bin/env python3
"""Song Lab test song: an original 120 BPM electronic track built to test how much of a song the VRU
can hear, and how well MilkDrop64 fills in what it can't (bass, kick, cymbals).

Writes OUT.wav / OUT.mp3, OUT_cues.txt, and a C header (--header src/songlab_sched.h) with:
  - the sections (name, start, length, which instrument groups play)
  - per 100 ms: the "low" (kick + bass) and "mid" (what the VRU can hear: chords, lead, vocal, stabs)
    envelopes, 0..15, for the lab ROM's graphs
  - --sound intervals for the PC harness's simulated VRU (printed with --intervals)

Layout: 2 s silence, a 0.5 s 1 kHz sync beep (time 0 for the ROM after A), 2.5 s silence, then the song
(the beat grid starts at 3.0 s after the beep; one bar = 2 s).

usage: vrusong.py OUT_BASENAME [--header src/songlab_sched.h] [--intervals]
"""
import sys, wave, subprocess
import numpy as np

SR = 44100
BPM = 120.0
BEAT = 60.0 / BPM
BAR = 4 * BEAT
SONG0 = 3.0                       # song start after the sync beep (s)
rng = np.random.default_rng(1964)

# name, bars, groups: K kick, B bass, H hats, S snare/claps, P pad, L lead phrases, V vocal, T stabs
SECTIONS = [
    ("INTRO PAD",       4, "P"),
    ("BASS + KICK ONLY", 4, "KB"),
    ("VERSE",           8, "KBHSL"),
    ("CHORUS",          8, "KBHSPLV"),
    ("BREAK SILENCE",   1, ""),
    ("CLAPS ONLY",      2, "S"),
    ("DROP (STABS)",    8, "KBHST"),
    ("CHORUS 2",        8, "KBHSPLV"),
    ("OUTRO PAD",       4, "P"),
]
CHORDS = [(57, 60, 64), (53, 57, 60), (48, 52, 55), (55, 59, 62)]    # Am F C G (MIDI)
BASSN = [45, 41, 36, 43]


def hz(m):
    return 440.0 * 2 ** ((m - 69) / 12)


def adsr(n, a=0.005, r=0.05):
    e = np.ones(n)
    na, nr = min(n, int(a * SR)), min(n, int(r * SR))
    if na: e[:na] = np.linspace(0, 1, na)
    if nr: e[-nr:] *= np.linspace(1, 0, nr)
    return e


def add(buf, start_s, x, gain=1.0):
    i = int(round(start_s * SR))
    if i >= len(buf): return
    x = x[: len(buf) - i]
    buf[i:i + len(x)] += gain * x


def kick():
    n = int(0.35 * SR); t = np.arange(n) / SR
    f = 45 + 110 * np.exp(-t * 30)
    return np.sin(2 * np.pi * np.cumsum(f) / SR) * np.exp(-t * 9)


def bass(m, dur):
    n = int(dur * SR); t = np.arange(n) / SR
    x = np.sin(2 * np.pi * hz(m) * t) + 0.3 * np.sin(4 * np.pi * hz(m) * t)
    return x * adsr(n, 0.01, 0.08) * 0.7


def hat():
    n = int(0.05 * SR)
    x = rng.standard_normal(n); x = np.diff(np.concatenate([[0], x]))       # bright
    return x * np.exp(-np.arange(n) / SR * 80) * 0.25


def clap():
    n = int(0.18 * SR); t = np.arange(n) / SR
    x = rng.standard_normal(n)
    env = np.exp(-t * 25) * (1 + 0.6 * (np.sin(2 * np.pi * 90 * t) > 0))
    return x * env * 0.5


def saw(f, n):
    t = np.arange(n) / SR
    return 2 * ((t * f) % 1.0) - 1


def pad(chord, dur):
    n = int(dur * SR)
    x = sum(saw(hz(m), n) + saw(hz(m) * 1.004, n) for m in chord) / 6
    # gentle low-pass by averaging
    k = 8; x = np.convolve(x, np.ones(k) / k, mode="same")
    return x * adsr(n, 0.25, 0.4) * 0.35


def lead(m, dur):
    n = int(dur * SR); t = np.arange(n) / SR
    x = np.sign(np.sin(2 * np.pi * hz(m) * t)) * 0.5 + np.sin(2 * np.pi * hz(m) * 2 * t) * 0.3
    return x * adsr(n, 0.01, 0.06) * 0.35


def vocal(m, dur):
    """sung 'ah': harmonics shaped by vowel formants (voice band: the VRU hears this best)"""
    n = int(dur * SR); t = np.arange(n) / SR
    f0 = hz(m) * (1 + 0.012 * np.sin(2 * np.pi * 5.5 * t))
    ph = np.cumsum(f0) / SR
    x = np.zeros(n)
    for h in range(1, 30):
        fh = h * hz(m)
        if fh > 5000: break
        a = sum(np.exp(-0.5 * ((fh - F) / bw) ** 2) for F, bw in ((750, 120), (1250, 140), (2700, 200))) + 0.02
        x += a * np.sin(2 * np.pi * h * ph) / h ** 0.3
    x /= np.max(np.abs(x)) + 1e-9
    return x * adsr(n, 0.06, 0.15) * 0.45


def stab(chord):
    n = int(0.16 * SR)
    x = sum(saw(hz(m + 12), n) for m in chord) / 3
    return x * adsr(n, 0.003, 0.05) * 0.45


def build():
    total_bars = sum(b for _, b, _ in SECTIONS)
    dur = 2.0 + 0.5 + 2.5 + total_bars * BAR + 3.0
    n = int(dur * SR)
    low = np.zeros(n); mid = np.zeros(n); hi = np.zeros(n)
    beep_t = 2.0
    t = np.arange(int(0.5 * SR)) / SR
    add(mid, beep_t, np.sin(2 * np.pi * 1000 * t) * adsr(len(t), 0.005, 0.01) * 0.5)
    t_song = beep_t + SONG0
    secs = []
    bar_i = 0
    K = kick()
    for name, bars, g in SECTIONS:
        s0 = t_song + bar_i * BAR
        secs.append((name, int(round((s0 - beep_t) * 1000)), bars, g))
        for b in range(bars):
            t0 = s0 + b * BAR
            ch = CHORDS[(bar_i + b) % 4]
            if "P" in g: add(mid, t0, pad(ch, BAR * 0.98))
            for q in range(4):                                       # beats
                tb = t0 + q * BEAT
                if "K" in g: add(low, tb, K, 0.9)
                if "B" in g:
                    add(low, tb, bass(BASSN[(bar_i + b) % 4] + (12 if q == 2 else 0), BEAT * 0.85))
                if "S" in g and q in (1, 3): add(hi, tb, clap())
                for e in range(2):
                    if "H" in g: add(hi, tb + e * BEAT / 2 + BEAT / 2 * (e == 0) * 0, hat() if e else hat() * 0.6)
                if "T" in g and q in (1, 3): add(mid, tb + BEAT / 2, stab(ch))   # short stabs, 1 s apart
            if "L" in g:                                             # 1.5 bar phrases, then a rest
                if b % 2 == 0:
                    notes = [ch[2] + 12, ch[1] + 12, ch[2] + 12, ch[0] + 24, ch[2] + 12, ch[1] + 12]
                    for k, m in enumerate(notes):
                        add(mid, t0 + k * BEAT / 2, lead(m, BEAT / 2 * 0.9))
            if "V" in g:                                             # sung line: 1 bar on, 1 bar off
                if b % 2 == 1:
                    add(mid, t0, vocal(ch[0] + 12, BAR * 0.75))
        bar_i += bars
    mix = low * 0.9 + mid * 0.8 + hi * 0.7
    mix /= np.max(np.abs(mix)) * 1.12
    return mix, low, mid, hi, secs, beep_t


def env100(x, beep_t, n_frames):
    """RMS per 100 ms after the beep, scaled 0..15 against the loudest frame"""
    out = []
    for i in range(n_frames):
        a = int((beep_t + i * 0.1) * SR); b = a + int(0.1 * SR)
        seg = x[a:b]
        out.append(np.sqrt(np.mean(seg ** 2)) if len(seg) else 0.0)
    out = np.array(out)
    m = out.max() + 1e-9
    return np.clip(np.round(out / m * 15), 0, 15).astype(int)


def intervals(mid, beep_t):
    """when the VRU should hear sound: mid-band above a threshold, gaps under 0.4 s merged"""
    hop = int(0.02 * SR); thr = 0.04
    on = []
    for i in range(0, len(mid) - hop, hop):
        on.append(np.sqrt(np.mean(mid[i:i + hop] ** 2)) > thr)
    iv = []; s = None
    for k, v in enumerate(on + [False]):
        tt = k * 0.02
        if v and s is None: s = tt
        if not v and s is not None: iv.append([s, tt]); s = None
    merged = []
    for a, b in iv:
        if merged and a - merged[-1][1] < 0.4: merged[-1][1] = b
        else: merged.append([a, b])
    return [(a, b) for a, b in merged if b - a >= 0.12]


def main():
    out = sys.argv[1]
    mix, low, mid, hi, secs, beep_t = build()
    pcm = (np.clip(mix, -1, 1) * 32767).astype(np.int16)
    with wave.open(out + ".wav", "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(SR); w.writeframes(pcm.tobytes())
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", out + ".wav", "-b:a", "192k", out + ".mp3"], check=True)
    n_frames = int((len(mix) / SR - beep_t) * 10)
    elow, emid = env100(low, beep_t, n_frames), env100(mid, beep_t, n_frames)
    with open(out + "_cues.txt", "w") as f:
        f.write("Song Lab test song - %d BPM, one bar = 2 s. Times after the sync beep "
                "(the file starts with 2.0 s of silence).\n\n" % BPM)
        f.write("Groups: K kick  B bass  H hats  S claps  P pad  L lead  V vocal  T chord stabs\n")
        f.write("The VRU can hear P, L, V and T (and maybe S); K and B are below its range.\n\n")
        for i, (name, ms, bars, g) in enumerate(secs):
            f.write("%d  %6.1f s  %2d bars  %-18s %s\n" % (i + 1, ms / 1000, bars, name, g or "(silence)"))
    if "--header" in sys.argv:
        h = sys.argv[sys.argv.index("--header") + 1]
        with open(h, "w") as f:
            f.write("/* generated by tools/vrusong.py - the Song Lab test song's schedule */\n")
            f.write("#ifndef SONGLAB_SCHED_H\n#define SONGLAB_SCHED_H\n")
            f.write("#define SONG_BEAT_MS %d\n#define SONG0_MS %d\n" % (int(BEAT * 1000), int(SONG0 * 1000)))
            f.write("#define SONG_NSEC %d\n" % len(secs))
            f.write("typedef struct { const char *name; u32 start_ms; u8 bars; u8 has_low, has_mid; const char *groups; } SongSec;\n")
            f.write("static const SongSec song_sec[SONG_NSEC] = {\n")
            for name, ms, bars, g in secs:
                f.write('    { "%s", %d, %d, %d, %d, "%s" },\n' % (name, ms, bars, int("K" in g or "B" in g),
                                                                   int(any(c in g for c in "PLVT")), g))
            f.write("};\n#define SONG_NENV %d   /* 100 ms frames after the beep */\n" % n_frames)
            f.write("static const u8 song_env[SONG_NENV] = {   /* low << 4 | mid, 0..15 each */\n")
            vals = [int(a) << 4 | int(b) for a, b in zip(elow, emid)]
            for i in range(0, len(vals), 20):
                f.write("    " + ", ".join("%d" % v for v in vals[i:i + 20]) + ",\n")
            f.write("};\n#endif\n")
    if "--intervals" in sys.argv:
        print(",".join("%.2f-%.2f" % (a, b) for a, b in intervals(mid, 0.0)))
    print("song: %.1f s, %d sections" % (len(mix) / SR, len(secs)), file=sys.stderr)


if __name__ == "__main__":
    main()
