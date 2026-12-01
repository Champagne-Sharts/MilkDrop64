/* "Virtual audio": the N64 has no audio input, and the VRU only tells us whether sound
   is present. This module produces what MilkDrop presets expect (bass/mid/treb levels,
   a waveform, a spectrum) from a procedural groove:
   - PRETEND: a full song-like groove (tempo, sections, kick/snare/hats, bass line, chords).
   - REAL:    the same instruments, but gated by the VRU: energy follows "sound present",
              loudness follows the VRU level, and each sound onset fires a big hit.
   - SILENT:  quiet breathing values, near-flat waveform.
   Outputs are cross-faded when the drive changes. */
#include "audio.h"
#include "mathf.h"

AudioFrame g_audio;

static u32 rng;
static float frand(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (float)(s32)(rng >> 8) * (1.0f / 16777216.0f); }

static float sintab[257];
static inline float fsin01(float ph) {            /* ph in cycles */
    ph -= (float)(int)ph;                 /* ph >= 0 always */
    float f = ph * 256.0f; int i = (int)f & 255; float fr = f - (float)(int)f;
    return sintab[i] + (sintab[i + 1] - sintab[i]) * fr;
}

/* groove state */
static float bpm = 124, beat_pos;      /* beat_pos in 16th steps */
static int step_i = -1, bar, section_bars, chord_i;
static u16 pat_kick, pat_snare, pat_hat, pat_open;
static float e_kick, e_snare, e_hat, e_open, e_bass, e_chord, e_lead, e_crash;
static float bass_note = 55, lead_note = 440, chord_root = 220;
static float ph_kick, ph_bass, ph_ch[3], ph_lead, kick_freq;
static float energy = 0;               /* overall gate (0..1) */
static float avg[3] = { 0.5f, 0.5f, 0.5f };
static float att[3] = { 1, 1, 1 };
static float drive_mix[3] = { 1, 0, 0 };   /* silent / real / pretend weights */
static float real_gate, real_level = 0.85f;
static float t_total;
static float sens = 4.0f;               /* response to the VRU: 1 = as before Nov 23, 1..8, 4 = default */
void audio_set_sensitivity(float g) { sens = g; }

/* VRU inference (REAL drive). The VRU only hears the voice band (about 300 Hz-3 kHz): kick and bass are
   invisible to it, and with music it reports little more than "sound present". The groove generator
   synthesises the missing low end, steered by what the VRU does report:
   - a sound starting after >= 1 s of quiet (the music or a phrase starting) is put on a downbeat;
   - sounds starting after shorter gaps (phrases, stabs) nudge the beat phase and, from the intervals
     between them, set the tempo;
   - how continuously the VRU hears sound over the last ~6 s picks the pattern: sparse, groove or full. */
static int infer = 1, real_mode, was_heard;
static float t_quiet = 99.0f, t_heard, quiet_before, dens;
static float last_onset_t = -100.0f, ioi[5];
static int n_ioi, ioi_pos, locked;     /* locked: three onset intervals agreed on the tempo */
static float onset_lag = 0.15f;         /* the VRU reports a sound about this late (s); the Song Lab measures it */
void audio_set_onset_lag(float s) { onset_lag = s; }
float audio_onset_lag(void) { return onset_lag; }
void audio_set_inference(int on) { infer = on; }
int audio_inference(void) { return infer; }
float audio_density(void) { return dens; }
float audio_energy(void) { return energy; }
static int section;
int audio_section(void) { return section; }
static u32 n_kicks;
u32 audio_kicks(void) { return n_kicks; }   /* audible synthetic kicks so far (for the Song Lab) */
/* real mode: continuous sound = full, mostly = groove, phrases with gaps = sparse, isolated sounds =
   breakdown (no kick: chords and light hats only) */
static int want_section(void) { return dens > 0.85f ? 2 : dens > 0.7f ? 1 : dens > 0.35f ? 0 : 3; }
static int calmer(int a, int b) { static const int rank[4] = { 1, 2, 3, 0 }; return rank[a] < rank[b]; }

static const float prog[4][3] = {          /* chord progressions (semitones over root) */
    { 0, 3, 7 }, { -4, 0, 3 }, { -2, 2, 5 }, { -5, -1, 2 } };
static const int roots[4] = { 0, -4, -2, -5 };

static float note_hz(float semi) { return 110.0f * m_exp(semi * 0.057762265f); }   /* 2^(s/12) */

static void new_section(void) {
    int r = (int)(frand() * 100.0f);
    if (infer && real_mode) { section = want_section(); section_bars = 4; }   /* follow the VRU */
    else {
    if (section == 3 || r < 35) section = 2;            /* drop */
    else if (r < 65) section = 1;                       /* groove */
    else if (r < 85) section = 3;                       /* breakdown */
    else section = 0;                                   /* sparse */
    section_bars = (frand() < 0.5f) ? 8 : 4;
    if (section == 2 && frand() < 0.4f) section_bars = 16;
    }
    static const u16 kicks[] = { 0x1111, 0x1111, 0x1191, 0x1115, 0x9111, 0x1131 };
    static const u16 hats[] = { 0x4444, 0x5555, 0xFFFF, 0x5555, 0xDDDD, 0x4444 };
    pat_kick = kicks[(int)(frand() * 6.0f) % 6];
    pat_snare = (frand() < 0.8f) ? 0x1010 : 0x1012;
    pat_hat = hats[(int)(frand() * 6.0f) % 6];
    pat_open = (frand() < 0.5f) ? 0x4040 : 0x0000;
    if (section == 0) { pat_kick = 0x0101; pat_snare = 0x0000; pat_hat = 0x4444; }
    if (section == 3) { pat_kick = 0x0000; pat_snare = (frand() < 0.5f) ? 0x1000 : 0x0000; pat_hat = 0x1111; }
    if (!(infer && real_mode) && frand() < 0.25f) { bpm += (frand() - 0.5f) * 30.0f; bpm = clampf(bpm, 92.0f, 150.0f); }
    e_crash = 1.0f;
}

void audio_init(u32 seed) {
    rng = seed ? seed : 0x9E3779B9u;
    for (int i = 0; i <= 256; i++) sintab[i] = m_sin((float)i * (6.2831853f / 256.0f));
    bpm = 108.0f + frand() * 36.0f;
    section = 1; new_section();
    md_memset(&g_audio, 0, sizeof g_audio);
    g_audio.bass = g_audio.mid = g_audio.treb = 0.5f;
    g_audio.bass_att = g_audio.mid_att = g_audio.treb_att = 0.5f;
}

/* patterns: bit s = 16th step s of the bar (0x1111 = kick on every beat, 0x1010 = snare on 2 and 4,
   0x4444 = offbeat hats). This read bit 15 - s before Nov 23, which put every hit three 16ths late. */
static int bit(u16 p, int s) { return (p >> (s & 15)) & 1; }

static void on_step(int s) {
    int real = drive_mix[1] > drive_mix[2];
    if (s == 0) {
        bar++;
        if (bar >= section_bars || (infer && real_mode && want_section() != section)) { bar = 0; new_section(); }
    } else if ((s & 3) == 0 && infer && real_mode && calmer(want_section(), section)) {
        new_section(); e_crash = 0;         /* calming down: at the next beat, not the next bar */
    }
    if (s == 0) {
        chord_i = (bar >> 1) & 3;
        chord_root = note_hz((float)roots[chord_i]);
    }
    float humanize = 0.85f + 0.3f * frand();
    if (bit(pat_kick, s)) { e_kick = humanize; kick_freq = 140.0f; ph_kick = 0; if (energy > 0.3f && (s & 3) == 0) n_kicks++; }
    if (bit(pat_snare, s)) e_snare = humanize;
    if (bit(pat_hat, s)) e_hat = 0.5f + 0.4f * frand();
    if (bit(pat_open, s)) e_open = 0.8f;
    if ((s & 3) == 0 || (section == 2 && (s & 1) == 0 && frand() < 0.5f)) {
        static const int bl[8] = { 0, 0, 12, 0, 7, 0, 10, 12 };
        bass_note = 0.5f * note_hz((float)(roots[chord_i] + bl[(s >> 1) & 7]));
        e_bass = (section == 3) ? 0.3f : 0.9f;
    }
    if ((s & 1) == 0 && section >= 1 && frand() < 0.6f) {
        int k = (int)(frand() * 3.0f) % 3;
        lead_note = 4.0f * note_hz((float)roots[chord_i] + prog[chord_i][k] + (frand() < 0.3f ? 12.0f : 0.0f));
        e_lead = 0.6f + 0.4f * frand();
    }
    if (s == 0 || s == 8) e_chord = (section == 3) ? 1.0f : 0.7f;
    /* fills: last bar of a section */
    if (bar == section_bars - 1 && s >= 12 && section != 0 && frand() < 0.6f) e_snare = 0.7f + 0.3f * frand();
    (void)real;
}

static void decay_env(float dt) {
    e_kick *= m_exp(-dt * 9.0f);
    e_snare *= m_exp(-dt * 12.0f);
    e_hat *= m_exp(-dt * 30.0f);
    e_open *= m_exp(-dt * 6.0f);
    e_bass *= m_exp(-dt * 3.0f);
    e_chord *= m_exp(-dt * 1.2f);
    e_lead *= m_exp(-dt * 5.0f);
    e_crash *= m_exp(-dt * 1.5f);
    kick_freq = 45.0f + (kick_freq - 45.0f) * m_exp(-dt * 25.0f);
}

void audio_update(float dt, int drive, float level, int onset) {
    if (dt > 0.1f) dt = 0.1f;
    t_total += dt;
    /* drive cross-fade (~0.8 s) */
    for (int i = 0; i < 3; i++) {
        float target = (i == drive) ? 1.0f : 0.0f;
        drive_mix[i] += (target - drive_mix[i]) * (1.0f - m_exp(-dt * 4.0f));
    }
    /* real-mode gate follows "sound present" */
    float gate_target = (drive == DRIVE_REAL) ? 1.0f : 0.0f;
    real_gate += (gate_target - real_gate) * (1.0f - m_exp(-dt * ((gate_target > real_gate) ? 12.0f : 10.0f)));   /* release: 3 before Nov 23 (about 1 s to calm) */
    /* MilkDrop normalises bass/mid/treb to about 1.0 whatever the volume, and many presets depend on that
       (alpha faded in by volume, thresholds like bass > 1): louder sound only lifts the level a little */
    if (drive == DRIVE_REAL) {
        float lv = clampf(level * sens, 0.0f, 1.0f);           /* louder counts sens times as much */
        real_level += (clampf(0.8f + 0.3f * lv, 0.8f, 1.0f) - real_level) * (1.0f - m_exp(-dt * 2.0f));
    }
    int heard = drive == DRIVE_REAL;
    real_mode = drive_mix[1] > drive_mix[2];
    if (heard && !was_heard) quiet_before = t_quiet;
    if (heard) { t_heard += dt; t_quiet = 0; } else { t_quiet += dt; t_heard = 0; }
    was_heard = heard;
    /* density: falls faster than it rises (2 s / 4 s; 6 s both ways before Nov 23), so when the beat drops
       out and the music has gaps (vocal lines), the pattern calms within a bar or two */
    dens += ((heard ? 1.0f : 0.0f) - dens) * (1.0f - m_exp(-dt * (heard ? 0.25f : 0.5f)));
    if (onset && !infer) { e_kick = 1.2f; kick_freq = 160.0f; ph_kick = 0; e_crash = 1.0f; e_snare = 0.8f; }
    int late = onset == 2;             /* the VRU found it already playing: its timing is unknown */
    if (onset && infer && late) { if (e_snare < 0.7f) e_snare = 0.7f; if (e_chord < 0.8f) e_chord = 0.8f; }
    if (onset && infer && !late) {
        float lag = onset_lag * bpm / 60.0f * 4.0f;          /* in 16th steps */
        float b = (beat_pos - lag) * 0.25f, fr = b - (float)(int)b;
        float err = fr > 0.5f ? fr - 1.0f : fr;                 /* beats from the nearest beat; > 0: ours came early */
        float aerr = err < 0 ? -err : err;
        if (quiet_before >= 1.0f && locked && quiet_before < 20.0f && aerr > 0.3f) {
            /* after a pause, but the tempo is known and the beat kept running: an off-beat sound
               (a stab, a pickup) - keep the beat, just pull it a little towards the half-beat */
            float e2 = err > 0 ? err - 0.5f : err + 0.5f;
            beat_pos -= e2 * 4.0f * 0.25f;
            e_crash = 0.6f;
            if (real_gate < 0.8f) real_gate = 0.8f;
        } else if (quiet_before >= 1.0f && locked && quiet_before < 20.0f) {
            /* after a pause, on the running beat: line it up exactly, keep the bar position */
            beat_pos -= err * 4.0f;
            e_crash = 1.0f;
            if (real_gate < 0.8f) real_gate = 0.8f;
        } else if (quiet_before >= 1.0f) {
            /* music or a phrase starts after a pause: a downbeat onset_lag ago; the next step is a bar's
               first, so the kick, a crash and a fresh section (picked from the density) come at once */
            int nb = ((step_i >> 4) + 1) * 16;
            step_i = nb - 1; beat_pos = (float)nb + lag;
            bar = section_bars - 1;
            e_crash = 1.0f;
            if (real_gate < 0.8f) real_gate = 0.8f;             /* full sound at once, so the first kick hits */
            if (n_ioi < 3) bpm = 120.0f;                        /* no tempo learned yet: the commonest one */
        } else {
            /* inside the music: pull the beat phase towards a beat at the onset (off-beat sounds towards
               the half-beat), and accent it */
            if (aerr > 0.3f) err = err > 0 ? err - 0.5f : err + 0.5f;
            beat_pos -= err * 4.0f * (aerr > 0.3f ? 0.25f : 0.75f);
            if (e_snare < 0.7f) e_snare = 0.7f;
            if (e_chord < 0.8f) e_chord = 0.8f;
        }
        if (quiet_before >= 0.3f) {                             /* tempo from onset intervals */
            float d = t_total - last_onset_t;
            if (d > 0.35f && d < 8.5f) {
                while (d > 0.75f) d *= 0.5f;                    /* fold into 80-150 BPM */
                while (d < 0.4f) d *= 2.0f;
                ioi[ioi_pos] = d; ioi_pos = (ioi_pos + 1) % 5; if (n_ioi < 5) n_ioi++;
                /* the newest interval and those of the last five that agree with it (within 6%): when
                   at least three agree, move the tempo halfway to their average */
                float sum = 0; int agree = 0;
                for (int i = 0; i < n_ioi; i++) { float dd = ioi[i] - d; if (dd < 0) dd = -dd; if (dd < 0.06f * d) { sum += ioi[i]; agree++; } }
                if (agree >= 3) {
                    float target = clampf(60.0f * (float)agree / sum, 80.0f, 150.0f);
                    if (locked) target = clampf(target, bpm * 0.985f, bpm * 1.015f);   /* locked: small steps */
                    bpm += (target - bpm) * (locked ? 0.3f : 0.5f); locked = 1;
                }
            }
            last_onset_t = t_total;
        }
    }

    /* sequencer runs in REAL and PRETEND */
    float run = drive_mix[1] + drive_mix[2];
    if (t_quiet > 20.0f) locked = 0;                         /* a long silence: the next music may be another song */
    if (run > 0.02f || (infer && locked)) {                  /* a locked beat keeps running through pauses (silently) */
        beat_pos += dt * bpm / 60.0f * 4.0f;
        int s = (int)beat_pos;
        if (s != step_i) {
            if (s > step_i + 4) s = step_i + 1;
            while (step_i < s) { step_i++; on_step(step_i & 15); }
            if (beat_pos > 4096.0f) { beat_pos -= 4096.0f; step_i -= 4096; }
        }
    }
    decay_env(dt);
    energy = drive_mix[2] + drive_mix[1] * real_gate * real_level;

    /* band energies (instantaneous) */
    float qb = 0.25f + 0.25f * m_sin(t_total * 0.7f);   /* silent breathing */
    float ib = (e_kick * 1.1f + e_bass * 0.35f + e_crash * 0.1f) * energy + qb * 0.15f * drive_mix[0];
    float im = (e_snare * 0.9f + e_chord * 0.35f + e_lead * 0.3f + e_crash * 0.2f) * energy + qb * 0.12f * drive_mix[0];
    float it = (e_hat * 0.8f + e_open * 0.5f + e_snare * 0.35f + e_crash * 0.4f + e_lead * 0.15f) * energy + qb * 0.1f * drive_mix[0];
    float imm[3] = { ib, im, it };
    float *outs[3] = { &g_audio.bass, &g_audio.mid, &g_audio.treb };
    float *atts[3] = { &g_audio.bass_att, &g_audio.mid_att, &g_audio.treb_att };
    for (int i = 0; i < 3; i++) {
        /* MilkDrop: value relative to recent average; avg floor keeps silence low */
        avg[i] += (imm[i] - avg[i]) * (1.0f - m_exp(-dt * 0.35f));
        float denom = maxf(avg[i], 0.28f);
        float rel = imm[i] / denom;
        float v = rel * (0.35f + 0.65f * clampf(energy * 1.3f, 0.0f, 1.0f));
        /* sensitivity: while the VRU hears sound, swings around the average are sens times as big */
        float k = 1.0f + (sens - 1.0f) * drive_mix[1] * real_gate;
        v = 1.0f + (v - 1.0f) * k;
        v = clampf(v, 0.0f, 3.2f);
        *outs[i] = v;
        att[i] += (v - att[i]) * (1.0f - m_exp(-dt * 3.0f));
        *atts[i] = att[i];
    }
    g_audio.vol = (g_audio.bass + g_audio.mid + g_audio.treb) * (1.0f / 3.0f);
    g_audio.beat = (e_kick > 0.85f && energy > 0.3f);
    g_audio.bpm = bpm;

    /* waveform: ~23 ms window at 22 kHz */
    const float sr = 11025.0f;
    float fb = bass_note / sr, fk0 = kick_freq / sr, fl = lead_note / sr;
    float fc[3];
    for (int k = 0; k < 3; k++) fc[k] = 2.0f * note_hz((float)roots[chord_i] + prog[chord_i][k]) / sr;
    float ak = e_kick * 0.9f * energy, ab = e_bass * 0.35f * energy, al = e_lead * 0.18f * energy;
    float ac = e_chord * 0.12f * energy, an = (e_snare * 0.45f + e_hat * 0.25f + e_open * 0.15f + e_crash * 0.1f) * energy;
    float sil = 0.02f * drive_mix[0];
    float pk = ph_kick, pb = ph_bass, pl = ph_lead, pc0 = ph_ch[0], pc1 = ph_ch[1], pc2 = ph_ch[2];
    /* every 4th sample is synthesised, the rest interpolated (the visuals use at most ~110 points) */
    fk0 *= 2.0f; fb *= 2.0f; fl *= 2.0f; fc[0] *= 2.0f; fc[1] *= 2.0f; fc[2] *= 2.0f;
    for (int i = 0; i < WAVE_N / 4; i++) {
        float kick = fsin01(pk) * ak;
        float bassv = (2.0f * (pb - (float)(int)pb) - 1.0f) * ab;              /* saw */
        float lead = fsin01(pl) * al + fsin01(pl * 2.0f) * al * 0.3f;
        float ch = (fsin01(pc0) + fsin01(pc1) + fsin01(pc2)) * ac;
        float nz = (frand() * 2.0f - 1.0f) * (an + sil);
        float l = kick + bassv + lead * 0.8f + ch + nz;
        float r = kick + bassv * 0.9f + lead + ch * 1.1f + nz * 0.9f;
        g_audio.wave[0][i * 4] = clampf(l, -1, 1);
        g_audio.wave[1][i * 4] = clampf(r, -1, 1);
        pk += fk0; pb += fb; pl += fl; pc0 += fc[0]; pc1 += fc[1]; pc2 += fc[2];
    }
    for (int c = 0; c < 2; c++) {
        float *w = g_audio.wave[c];
        for (int i = 0; i < WAVE_N; i += 4) {
            float a = w[i], b = (i + 4 < WAVE_N) ? w[i + 4] : w[i];
            w[i + 1] = a + (b - a) * 0.25f; w[i + 2] = a + (b - a) * 0.5f; w[i + 3] = a + (b - a) * 0.75f;
        }
    }
    fk0 *= 0.5f; fb *= 0.5f; fl *= 0.5f; fc[0] *= 0.5f; fc[1] *= 0.5f; fc[2] *= 0.5f;
    /* advance oscillators by one frame of real time */
    float adv = dt * sr;
    ph_kick += fk0 * adv; ph_bass += fb * adv; ph_lead += fl * adv;
    for (int k = 0; k < 3; k++) ph_ch[k] += fc[k] * adv;
    ph_kick -= m_floor(ph_kick); ph_bass -= m_floor(ph_bass); ph_lead -= m_floor(ph_lead);
    for (int k = 0; k < 3; k++) ph_ch[k] -= m_floor(ph_ch[k]);

    /* spectrum: bumps at the voices' frequencies, noise in the highs (bin = 43 Hz) */
    for (int c = 0; c < 2; c++) {
        float *sp = g_audio.spec[c];
        for (int i = 0; i < SPEC_N; i++) sp[i] = 0.004f + sil;
        float hz[6] = { kick_freq, bass_note, lead_note, fc[0] * sr, fc[1] * sr, fc[2] * sr };
        float amp[6] = { ak * 1.4f, ab * 1.2f, al * 2.0f, ac * 1.5f, ac * 1.5f, ac * 1.5f };
        for (int v = 0; v < 6; v++) {
            for (int h = 1; h <= 3; h++) {
                int b = (int)(hz[v] * (float)h / 43.0f);
                float a = amp[v] / (float)h;
                for (int d = -2; d <= 2; d++) {
                    int bi = b + d; if (bi < 0 || bi >= SPEC_N) continue;
                    sp[bi] += a * (d == 0 ? 1.0f : (d == 1 || d == -1) ? 0.5f : 0.15f);
                }
            }
        }
        float hn = an * 0.6f;
        for (int i = SPEC_N / 3; i < SPEC_N; i++) sp[i] += hn * (0.5f + frand()) * (1.0f - (float)i / (float)(SPEC_N * 2));
    }
}
