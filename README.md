# MILKDROP64

A MilkDrop-style music visualizer for the Nintendo 64, written from scratch in C. It uses no
Nintendo SDK and no libdragon runtime. It runs MilkDrop's core model on the N64's RDP:

- a feedback warp mesh driven by per-frame and per-pixel equations
- waveforms, custom waves and custom shapes
- borders and motion vectors
- video echo and gamma
- smooth blending between presets

It ships with 35 original presets, **296 presets from the MilkDrop 2 collection** that comes with
Winamp and **333 presets from MilkDrop 1.04b** (the release whose source Nullsoft published
under a permissive zlib-style licence). It also includes a compiler for standard `.milk` preset files.

The ROMs and test files are on the [Releases](../../releases) page.

| File | What it is |
|---|---|
| `MilkDrop64_libdragon_boot.z64` | **Use this on a real console** (EverDrive etc.). All 664 visualizations; starts with the MilkDrop 1 set (Start → VISUALS changes it). The MilkDrop 1 and 2 presets belong to their authors (see Credits and licences). |
| `MilkDrop64_originals_libdragon_boot.z64` | Same, with only the 35 original visualizations, all written for this project. |
| `MilkDrop64.z64` | Base ROM for emulators (all visualizations). Contains an unsigned boot stub, so a real console shows a black screen. |
| `MilkDrop64_preview.mp4` | Two minutes of the presets cycling (demo mode). |
| `ipl3_transplant.html` | Offline page that puts working boot code into a rebuilt base ROM. |
| `VRU_Lab_libdragon_boot.z64`, `vrulab_track.mp3`, `vrulab_track_cues.txt` | VRU test ROM, its test track and cue sheet (see VRU lab below). |
| `Song_Lab_libdragon_boot.z64`, `vru_song.mp3`, `vru_song_cues.txt` | Song test ROM, its test song and section list (see Song Lab below). |

## Controls (controller in port 1)

| Button | Action |
|---|---|
| **C-Left / C-Right** | Previous / next visualization (smooth blend) |
| **C-Up / C-Down** | Cycle-rate menu: 5 s, 10 s, **15 s (default)**, 20 s, 30 s, 45 s, 1 min, 90 s, 2 min, off. C-Up/C-Down, the **D-pad** or the **analog stick** move the selection (hold the stick to scroll), **A selects and closes immediately**, and the menu hides itself 5 s after the last press. |
| **Start** | **Options menu**: cycle rate, show names on/off, **quality**, **frame rate**, **perf readout**, **RDP benchmark**, audio source, visual set (all / originals / MilkDrop 2 / **MilkDrop 1, the default**), **flashing visuals (show / skip)**, **VRU type (US / Japan, experimental)**, **sensitivity (1X-8X)**, VRU diagnostics, controls. D-pad or analog stick up/down picks, left/right changes (takes effect at once), **A confirms and closes immediately** (on an ON/OFF item you haven't changed, A flips it), B closes. |
| D-Down | Visualization names on / off (the name in the bottom-left corner; **off by default**) |
| A / B, D-Left / D-Right | Next / previous visualization (alternatives) |
| Z | Random visualization (hard cut) |
| R | Lock / unlock the current visualization |
| L | Audio source mode: AUTO → DEMO → VRU ONLY |
| D-Up | VRU diagnostics page |
| Z + Start | Calibration screen (see below) |

Menu panels are drawn by the RDP and the text by the CPU without reading back the picture.
Measured in the test emulator, an open menu now costs about 10% of the frame rate; the old
CPU-blended panels cost about 70%. Opaque and translucent panels measured the same, so the
panels stay slightly see-through.

## Audio: the Hey You, Pikachu! VRU

Plug the VRU into **controller port 4**, like Hey You, Pikachu! (the other ports are checked too).

**Start → VRU TYPE** picks the unit: **US** (default; the US "Hey You, Pikachu!" VRU, tested on a
console) or **JAPAN (EXP)** for the Japanese VRS ("Pikachu Genki Dechu", "Densha de Go! 64"),
untested because no Japanese unit was available. Changing it restarts the VRU. The two units take
different dictionary formats:

- **US:** one word ("sorry" from Hey You, Pikachu!: `0003 0000 0009 0003 03FC 023A 0024 F99A 0000`
  as little-endian 16-bit words, right-aligned in an 80-byte buffer, sent as four 20-byte chunks).
- **Japan:** one katakana word (オンガク, "music"; hiragana as the fallback) in libultra's own
  `osVoiceSetWord` layout (decompiled), one 20-byte chunk, which is what Nintendo's library sends
  to a Japanese unit.

Everything else (A/D setup, clear `02 00 01 00`, start `05 00 00 00`, result request `00 00 06 00`,
stop `00 00 07 00`, the result block) is the same, as in libultra. If the word is refused, the
driver listens without a dictionary as a last resort. The diagnostics page shows which type is set.

**What the VRU can and can't do.** The VRU does speech recognition on its own chip and never
sends audio to the console. The N64 only receives:

- a status: listening, *hearing sound*, noise rejected, or finished
- after each sound, a loudness value and the best-matching words

MilkDrop64 uses it as a **sound-present sensor**:

- **While the VRU hears sound**, the visuals run at full energy. Each new sound after a pause
  fires a big "hit", and the loudness of the last sound sets the overall intensity.
- **When the sound stops**, the visuals calm down straight away: about 0.6 s after the music stops,
  0.4 s of which is the VRU itself (it reports the end of a sound after 0.4 s of quiet). Before Nov 23
  it took about 1.4 s, because "sound present" was held for 20 frames after every report, so gaps
  shorter than about 1.1 s (between vocal lines, after the beat drops out) never showed at all.
- **After 10 seconds with no sound** (or with no VRU plugged in), the visualizer pretends music
  is playing. A built-in groove generator drives the visuals with tempo, kick, snare, hats,
  bass line, chords, song sections, fills and a matching fake waveform and spectrum.
- **As soon as the VRU hears something again**, it switches back to real-sound mode.

A short message in the top-left corner announces each switch: `SOUND DETECTED (VRU)`,
`NO SOUND FOR 10 S - PRETEND MODE`, `LISTENING...`.

**Start → SENSITIVITY** (1X to 8X, **4X by default**) sets how strongly the visuals react while the
VRU hears sound: the bass/mid/treble swings the presets respond to are scaled around their average
(1X is the response before Nov 23), and the VRU's loudness counts that many times as much. Measured in
the PC harness, the bass swing (standard deviation) is 0.63 at 1X, 1.05 at 2X, 1.28 at 4X and 1.41 at 8X:
above about 4X the values sit at their limits (0 and 3.2) more and more, so the visuals pulse on and
off harder rather than swinging wider. It does not change what the VRU itself can hear: its threshold
is fixed in the unit.

**Filling in what the VRU can't hear (Nov 23).** The VRU hears about 300 Hz-3 kHz, so kick drums and
bass never reach it, and with music it reports little more than "sound present", sound starts, and a
loudness value when a sound ends. The groove generator synthesises the low end, now steered by that
timing:
- A sound starting after at least 1 s of quiet (the music or a phrase starting) becomes a downbeat:
  the kick, a crash and a fresh pattern come at once.
- The intervals between sound starts give the tempo (folded into 80-150 BPM; three agreeing intervals
  set it), and each start pulls the beat phase towards it (off-beat sounds, like chord stabs, towards
  the half-beat instead).
- Once the tempo is locked, the beat keeps running silently through pauses, so the music coming back
  lands on the same grid (on or off the beat); after 20 s of silence it starts over.
- Re-arming the VRU (after its 10 s limit or a chop) no longer counts as a new sound.
- The VRU reports a sound about 0.15 s late (an estimate; the Song Lab lets you tune it).
- The pattern follows how much of the last few seconds the VRU heard: continuous sound gets the full
  pattern, mostly-continuous the groove, phrases with gaps a sparse one (kick on 1 and 3) and isolated
  sounds no kick at all. It calms at the next beat and builds up again over a few bars (Nov 23: before,
  continuous vocals after the beat stopped kept the fullest pattern for about 6 s).

What this can't do: the VRU does not hear kick drums or bass, so music with a beat and a vocal line
over silence look the same to it whenever the vocal has no gaps. In the Song Lab test song, the verse
(drums under a phrase every 4 s) and the drop (kick under short stabs) now pulse with the phrases and
stabs instead of keeping a steady beat; the synthetic kicks still land 17 ms from the song's beat in the
PC harness. Real snares are usually loud enough in the VRU's band to keep it hearing sound.

In the PC harness with the Song Lab test song, the synthetic kicks landed 17 ms from the song's beat
on average in every section with a kick the VRU could follow (verse, chorus, drop, second chorus),
against 118-135 ms before (125 ms is random). Part of that was an old bug: the drum patterns were read
in the wrong bit order, so every kick, snare and hat (also in pretend mode) fell three 16ths late.

The beats and waveform you see always come from the groove generator, because the VRU provides
no beat or frequency information. What the VRU controls is *whether* there is sound and *how
loud* it was.

The VRU only listens up to about 10 seconds of continuous sound before it rejects the input as
noise. MilkDrop64 re-arms it automatically, so continuous music still reads as "sound present".
The VRU is tuned for a child's voice. If music isn't detected, point the microphone at the
speaker and turn the volume up.

**Experimental.** The VRU's wire protocol isn't publicly documented. The driver
(`src/vru.c`) is a reconstruction. It auto-tries several variants for the parts I couldn't
confirm. If the VRU doesn't react:

1. Press **D-Up** to open the diagnostics page.
2. Make some noise near the microphone.
3. Take a photo of the screen.

It shows the port, the identify bytes, the raw status replies, which variant was accepted, event
counters (BUSY / END / CANCEL) and the last result block. That's enough to fix the protocol.
Without a working VRU, AUTO mode simply goes to pretend mode after 10 s.

### VRU lab (test ROM)

`VRU_Lab_libdragon_boot.z64` is a separate test ROM for working out what the VRU reports, using
`vrulab_track.mp3` (3 minutes; `vrulab_track_cues.txt` lists every segment). The VRU never sends
audio or frequencies, only a status and, after each sound, a 36-byte result block (in libultra:
warning flags, number of candidates, `voice_level`, `voice_sn` (level relative to noise),
`voice_time` in ms, five candidate words and their distances). The track is built so those fields
can be identified and measured: 16 tones from 100 Hz to 10 kHz, 1 kHz at nine levels from -48 to
0 dB, seven lengths from 0.1 to 6.4 s, a vowel, "ba-ba-ba" syllables, a 4 Hz pulsing tone, a
chirp, pink and white noise, a drum loop, saw chords, and a 12 s tone (past the VRU's ~10 s limit).
Each sound is followed by 2 s of silence (the VRU ends a word after 0.4 s of silence).

1. VRU in port 4, microphone plugged in. Wait for `LISTEN` on the LIVE page.
2. Press **A**, then play the track into the microphone (a speaker close to the mic is safest;
   if you wire a line output into the mic input, attenuate it heavily). The track's first sound,
   a beep, becomes time 0, so every result is labelled with the sound that caused it.
3. Leave the volume alone until the track ends.
4. **SUMMARY** (L/R changes page): one line per sound with how often it started recognition (ON),
   gave a result (EN) or was rejected as noise (CA), how long the VRU stayed busy, and the three
   result words that vary most. D-Down scrolls (3 screens). **RESULTS** shows every result block
   in full, **BUS** the raw joybus traffic, **LIVE** the status timeline and the latest result.

Build it with `APP=vrulab ROM=VRU_Lab ./build.sh`; the track and `src/vrulab_sched.h` come from
`python3 tools/vrulab_track.py build/vrulab_track --header src/vrulab_sched.h`.

Driver changes found while writing it (also in the main ROM): the init now sends the
`0C 00 00 00 00 01 00` write that libultra's osVoiceInit sends after the A/D setup (the VRU's
reply, 97, matches our CRC), and if the VRU refuses every word format the driver tries (they are
Japanese kana; a US VRU may want another format), it now listens without a dictionary instead of
giving up: status and level still work that way.

**First console test (Nov 23, US VRU):** the VRU answered, but many commands got no reply and the
start command was refused (error 04) every time, so it never reached LISTEN. Published captures
note that a US VRU needs about 50 ms between commands (a Japanese one 0.5 ms), and the driver sent
them 5-35 ms apart. Now every transaction is at least 60 ms after the previous one, a failed one is
retried three times before the VRU is reset, and after a word or clear command the driver waits
while the VRU reports itself busy (bit 7 of the first status byte). If the start is still refused,
the driver works through 60 layouts of the clear / word / start commands (word-count byte
position, word placement or no word at all, start byte position) without resetting the VRU; the
lab's LIVE page shows which one it is on (`TRY n/60`) and which one worked.

**Second console test (Nov 23):** the copy step had put the previous lab ROM on the PC, so this ran
the old driver. Every command was answered, but the VRU's ID reply after a reset ended in `03`, and
every status read after the setup commands returned `00 01` (error 01), so the old driver kept
resetting. libultra asks for that status byte before each command and does not send while bit 1
is set. The driver now does the same: before each setup command and each status read it polls
the ID command until bit 1 clears (giving up after about 3 s and sending anyway). If setup still
ends in an error it resets up to 3 more times, then continues to the layout search anyway so the
bus log shows what the VRU says next. Repeated identical status polls are folded into one bus-page
line with a count (`X12`). The lab's header reads `VRU LAB B3`, so you can tell this build apart.

**Third console test (Nov 23, build B3, line-out cable instead of the VRU microphone):** the
status byte stayed `03` the whole time and every command came back with error 01. In the first
test, with the VRU's own microphone, the same byte read `01` after a reset. The decompiled libultra
VRU code (in the Majora's Mask decompilation, `src/libultra/voice/`) explains the bits: bit 0 =
no answer ready yet (don't read the status word), bit 1 = busy (don't send a command), bit 2 = retry.
`osVoiceInit` itself gives up if bit 1 is still set after the A/D setup, so with the cable even
Nintendo's library could not start the VRU. It probably needs its own microphone (or something
electrically like it) on that jack. Play the track through a speaker near the microphone.

**Fourth test (B4, microphone back in):** still `03` from the first reset onwards, so the cable was
not the cause. The only run that saw `01` was the very first one, before the old driver sent the
VRU a misplaced start command and word. The VRU keeps power through the console's reset button, so
it has probably been stuck busy since then. Next step: switch the N64 off, unplug the VRU for
10 s, plug it back in and boot the lab (build B5, whose busy hint now says this).

**Fifth test (B5, after a power cycle):** the VRU came back healthy (status byte `01`), accepted the
clear command with no error, and answered the word upload, but then stayed at `80 00` ("still
taking the word") and refused the start command (status word `80 04`). Zoinkity's VRU notes and
mupen64plus's VRU emulation explain why: a **US VRU** works differently from the Japanese one that
libultra was written for:
- The `01` in the second status byte is the "US unit" flag (status word bit `0x0100`), not an error.
- US words are not kana but lists of 16-bit sound indices, as in Hey You, Pikachu!'s word table
  (e.g. "sorry" = `03FC 023A 0024`, 9 frames). They go in an 80-byte buffer, right-aligned:
  `03`, two header bytes (the frame count), the number of indices, the indices, `00 00`, and the
  buffer is always sent as four 20-byte chunks. The driver sent one chunk, so the VRU kept waiting.
- Bit 0 of the ID status byte only means "status read since the last write", so the driver no
  longer waits for it.
- A US unit sits in status 1 after a reset; the US game sends stop (`00 00 07 00`) before
  clearing the dictionary, and the driver now does too.
- `05 00 00 00` (start, data CRC `4E`) is what mupen64plus treats as "microphone on" and
  `00 00 07 00` (CRC `EF`) as "off", matching libultra.

Build B6 detects a US unit from that flag, uploads "sorry" in the US format (trying the four
byte-order combinations of its header and indices if the VRU refuses one, then no dictionary), and
uses the fixed libultra clear and start commands, so `TRY n/5` replaces `TRY n/60`. Japanese units
keep the libultra kana path.

**Sixth test (B6):** the US flag did not appear, so B6 sent the Japanese one-chunk kana word, and
the VRU refused it (`80 04`, and `00 02` = "bad character" for the second layout). After a clear for
one word it reports `80 00` (waiting for the word), so it does parse what it gets. Build B7 no
longer relies on the flag: it tries six US layouts first ("sorry" with the frame bytes `09 00`,
`00 00` or `00 09`, indices little- or big-endian), then the two Japanese ones, then no dictionary
(`TRY n/9`), and logs the VRU's reply to each refused word (`WORD n REFUSED: xx xx`).

**Seventh test (B7):** every US layout was refused, but the replies (matched to layouts through the
chunk CRCs on the bus) separate cleanly: a nonzero byte right after the `03` gave error `40`, a zero
there gave error `04`, whatever the index byte order. So the VRU reads the buffer as 16-bit
little-endian words: `09` after `03` turned the command word `0003` into `0903` (unknown command),
and with `0003` intact it checked the record and rejected it. The missing piece was a checksum: in
Hey You, Pikachu!'s word table (The Cutting Room Floor), the Chk column makes frames + count +
indices + Chk = 0 mod 65536 (sorry: `F99A`, sorry2: `F7B9`, I'm sorry 2: `EE9D`, all verified). Build B8
sends `0003 0000 0009 0003 03FC 023A 0024 F99A 0000` as little-endian words, right-aligned in the
80-byte buffer (the Japanese layout's `0003 0000` prefix and closing `0000`, the count as the 4th
word after `0003` as mupen64plus reads it), with three fallbacks: big-endian words, no closing
`0000`, and no `0000` after `0003` (`TRY n/7`).

**Eighth test (B8): working.** The VRU accepted the US word, reached LISTEN and followed the whole
test track. First real result block (sound starting at 33.2 s, ending at 41.7 s), decoded as
little-endian 16-bit words with libultra's `osVoiceGetReadData` layout:

| Bytes | Value | Meaning |
|---|---|---|
| 0-3 | `80 00 0F 00` | fixed header (Zoinkity: "80000F00") |
| 4-5 | `0x8000` | warning: too much noise |
| 6 | 1 | number of candidates |
| 8-9 | 1036 | `voice_level` |
| 10-11 | 3 | `voice_sn` (level above the noise floor: very low) |
| 12-13 | 8176 | `voice_time`, ms (the VRU heard one 8.2 s sound) |
| 14-17 | word 0, distance 742 | best match: "sorry", the only registered word |
| 18-33 | `7FFF` / 868 | empty candidates |
| 34-35 | `0x0040` | status flags, normal |

What happened over the track: the VRU went busy at a sound and then stayed busy for about 10 s,
through the 2 s silences between segments, until it rejected the input as noise (CANCEL); the
driver re-armed it and the next sound started the next cycle. That is why only segments 19, 24,
28, 32, 35, 39 and 41 show a start (each 12-20 s apart) and only one sound produced a result. The
result's low `voice_sn` and "too much noise" warning say the gaps were not quiet enough at the
microphone for the VRU to hear silence. For MilkDrop64 this is fine: music reads as BUSY/CANCEL
cycles, which the main ROM treats as "sound present", and the driver re-arms after each cancel.
To measure individual segments, rerun the track in a quiet room with the speaker about 30 cm from
the microphone at a moderate volume.

**Ninth test (B8, line-level cable straight into the VRU's microphone jack):** with a working setup
the cable is fine, and with no room noise every sound was measured separately (summary columns:
lab-measured busy time in ms, then result words 2, 6 and 10):

- **Frequency:** 300, 500, 700, 1000, 1500, 2000 and 3000 Hz at -12 dB were heard; 100, 150, 200
  and 400 Hz and 4 kHz and up were not. The VRU is a speech recogniser, so roughly the voice band.
- **Level (1 kHz):** -48 to -24 dB not heard, -18 dB and louder heard. Its threshold is about
  20 dB below the track's full level at your playback volume.
- **Duration:** every length from 100 ms to 6.4 s was heard. `voice_time` (word 6) is the length
  plus about 0.2-0.35 s (100 ms → 448, 1.6 s → 1920, 6.4 s → 6608). The lab's busy time is about
  0.6 s longer than the sound (the 0.4 s end-of-word silence plus polling).
- **Other sounds:** the vowel, "ba-ba-ba", the 4 Hz pulsing tone, the chirp and the saw chords
  were each heard once; pink and white noise were ignored completely; the drum loop started three
  times, gave one result and two cancels; the 12 s tone was cancelled at the ~10 s limit.
- **Warning (word 2):** `0x8000` on most results, 0 on the louder tones (2-3 kHz, 1 kHz at -6 and
  0 dB), `0xC000` on the chirp. Zoinkity lists `8000` as "too much noise" and `4000` as "no valid
  matches", so `8000` probably means "low signal to noise" here.

For MilkDrop64: the VRU reports the start of a sound within a few polls and its exact length on
the result, but only for voice-band sounds about 20 dB above its threshold; broadband noise (hi-hats,
cymbals) is invisible to it. Music needs to be played loud, and its melody, vocals and chords carry
the detection.

**Tenth test (B8, VRU microphone, speaker nearby, quiet room):** 30 starts, 24 results, 6 cancels.
Result words 4, 5 and 6 (`voice_level`, `voice_sn`, `voice_time`):

| Sound | Result | level | S/N | time ms |
|---|---|---|---|---|
| 1 kHz -36 dB | started, cancelled | | | |
| 1 kHz -30 / -24 / -18 / -12 / -6 / 0 dB | yes | 267 / 296 / 356 / 394 / 404 / 482 | 234 / 269 / 325 / 409 / 484 / 541 | ~2320 |
| 700 Hz / 1 kHz / 2 kHz / 3 kHz, -12 dB | yes | 278 / 574 / 518 / 811 | 213 / 331 / 700 / 1106 | ~2340 |
| 100-500 Hz, 1500 Hz, 4-10 kHz | not heard (300 Hz: cancelled) | | | |
| 1 kHz 100 ms | started, cancelled | | | |
| 1 kHz 200 / 400 / 800 / 1600 / 3200 / 6400 ms | yes | 301-371 | 328-416 | 560 / 752 / 1168 / 1936 / 3504 / 6624 |
| vowel / ba-ba-ba / 4 Hz pulsing / chirp | yes | 424 / 562 / 299 / 1100 | 644 / 284 / 163 / 538 | 1824 / 2032 / 2240 / 1456 |
| pink / white noise | yes (unlike the cable run) | 245 / 267 | 181 / 263 | ~2310 |
| drums | 2 starts, 1 result | 179 | 84 | 448 |
| saw chords | yes | 181 | 119 | 4240 |
| 12 s tone | cancelled at ~10 s | | | |

- `voice_level` rises about 7 per dB (267 at -30 dB to 482 at 0 dB); `voice_sn` about 10 per dB,
  so it is probably the signal-to-noise ratio in 0.1 dB steps.
- `voice_time` is the sound's length plus about 0.2-0.35 s; sounds of 100 ms are rejected.
- The microphone and speaker favour higher frequencies (3 kHz reads 811, 700 Hz 278).
- The word match (word 7) is always 0 ("sorry", the only word) with a distance of 450-750, and
  the empty candidates read `7FFF` with distance 677-868.

MilkDrop64 now maps `voice_level` 150-800 to its loudness 0-1 (it divided by 3500 before, so even
the loudest result only reached 0.3).

The decompiled code also confirmed the command words, CRCs and A/D setup bytes, and showed three
things the driver had wrong, now fixed (build B4):
- **Word upload:** `osVoiceSetWord` puts each 2-byte character swapped, one byte earlier than the
  driver did, and the `03` marker 5 bytes before the word.
- **Result fetch:** a result is requested with `0C .. 00 00 06 00` before the 36-byte read, then the
  driver waits until the status word reads READY. Re-arming after a rejected sound sends the stop
  command (`00 00 07 00`) first.
- **Ready checks:** the status word is only read when bit 0 of the status byte is clear, and
  commands are only sent when bit 1 is clear. If the VRU is still busy after setup, the driver
  resets and logs `BUSY AFTER SETUP: VRU MIC IN?`. The LIVE page shows a red hint while the VRU
  reports busy.

The result block is little-endian 16-bit words, as `osVoiceGetReadData` decodes it: warning at
bytes 4-5, number of candidates at 6, `voice_level` at 8-9, `voice_sn` at 10-11, `voice_time` at 12-13,
then five (word, distance) pairs from byte 14, and the status at byte 34.

### Song Lab (test ROM)

`Song_Lab_libdragon_boot.z64` with `vru_song.mp3` (an original 120 BPM test song, 1:42; the sections
are in `vru_song_cues.txt`) shows, as the song plays, what the song really contains, what the VRU
heard, and what MilkDrop64's audio model synthesises from it. The sections are built for this:

| Section | Plays | Tests |
|---|---|---|
| intro pad | chords only | continuous sound the VRU hears |
| bass + kick only | kick, bass | what the VRU can't hear at all |
| verse | kick, bass, hats, claps, lead phrases (1.5 s on, 2.5 s off) | phrase starts → downbeats, tempo |
| chorus | everything, sung "ah" line | dense music, the VRU's 10 s limit |
| break, claps only | silence, then claps | the beat running through a pause |
| drop | kick, bass, hats, short chord stabs between the beats | off-beat sounds, tempo from 1 s intervals |
| chorus 2, outro | as above | |

1. VRU in port 4 with its microphone; wait for LISTEN.
2. Press **A**, then play `vru_song.mp3` (speaker near the mic). Its beep starts the clock.
3. **LIVE** shows the last 20 s: the song's low and mid content (from the song file), the VRU's status
   (green hearing, blue waiting, yellow line = a new sound, white tick = a result), and the synthesised
   bass and mid. The **KICK** box flashes with every synthetic kick: with **D-Up / D-Down** set the
   onset lag until it flashes with the kick you hear in the verse and the drop.
4. **SECTIONS** (after the song): per section, how much the VRU heard, new sounds, results and their
   level, the average synthesised bass, and **ERR**: how far the synthetic kicks were from the beat.
5. **C-Up** switches the VRU sampling: NORMAL, or CHOP 1.0 S / 0.5 S (while the VRU hears sound, stop it
   and fetch a result, to get loudness readings during long sounds; untested on a console). **C-Down**
   switches the synthesis NEW / OLD for comparison; **C-Left / C-Right** the sensitivity.

**First console runs (Nov 23, B1, line input into the VRU's microphone jack):**

| Section | ERR at 40% volume | ERR at 35% volume |
|---|---|---|
| bass + kick only | 65 | 41 |
| verse | 33 | 15 |
| chorus | 25 | 35 |
| drop (stabs) | 69 | 48 |
| chorus 2 | 118 | 47 |

(125 ms = random; the old synthesis was random everywhere.) Phrase starts lock well. In the drop the
VRU caught only 6-7 of the 16 stabs: after each one it reports the end 0.4 s later, and fetching the
result and restarting took long enough that the next stab was often already playing, so it was found
late, and those late times pulled the beat off; chorus 2 (continuous, nothing to correct with) carried
that error on. The levels over the line input were 1000-3600 against 180-1100 through the microphone.
Build B2: sounds found already playing when listening (re)starts only accent and no longer move the
beat or the tempo; the result request, stop and start skip the status check once listening works
(about 0.1-0.2 s faster); a locked tempo changes in steps of at most 1.5%; and the level is scaled
against its running average (an average sound = 0.5), so microphone and line input both work.

B2 on the console (35% line input), two runs: verse 39 / 17, chorus 53 / 31, drop **22 / 14** (B1: 48,
the VRU now catching 10 of 16 stabs instead of 6), chorus 2 **32 / 20** (B1: 47), bass + kick only 89 / 6.
Averaged over verse, chorus, drop and chorus 2: 36.5 and 20.5 ms (B1: 36), so runs vary by about
15 ms. At 35% the VRU missed most of the quiet intro pad (heard 0-20%; 98% at 40%): it is the quietest
part of the song and sits at the VRU's threshold.

ERR is measured against the beat as the VRU reports it (the clock starts at the reported beep), so a
wrong onset lag doesn't show in ERR; the KICK box is how to get the lag right. Build it with
`APP=songlab ROM=Song_Lab ./build.sh`; the song and `src/songlab_sched.h` come from
`python3 tools/vrusong.py build/vru_song --header src/songlab_sched.h`.

## What you'll see on the console

- **Blue start-up screen** listing each start-up stage. If it stops at a stage, that stage is
  the problem.
- **Red crash screen** with the exception type and addresses if the CPU faults. Please
  photograph it.
- **Black screen**: the boot code never ran. Use the libdragon-boot ROM.

The start-up screen also runs an **RSP self-test** (`RSP SELF-TEST: OK` or `FAILED`). It runs a
small microcode on the N64's vector coprocessor and checks the results on the CPU, as groundwork
for moving work onto the RSP.

## Performance readout

**Start → PERF READOUT → ON** shows a timing box in the top-left corner (it costs about 1–2 ms per
frame, so turn it off for normal viewing; at LOW it also switches the display to full size, which
costs more). Times are milliseconds per frame, averaged over half
a second:

| Line | Meaning |
|---|---|
| `FPS` / `Q` / `#` | frame rate, quality level in use, visualization number |
| `FRAME` / `WORST` | average frame time; slowest single frame in the last 2 seconds |
| `EQU` | per-frame and per-vertex equations and the warp mesh (CPU) |
| `WARP` | building the feedback-warp RDP commands (CPU) |
| `SHAPE` | shapes, waves, motion vectors (CPU) |
| `COMP` | final composite and waiting for the RDP to finish |
| `TEXT` / `PAD` | on-screen text; controller and VRU polling |
| `RDP WAIT` | CPU stalled waiting for the RDP (graphics chip) |
| `VSYNC` | idle time waiting for the TV |
| `W:` | the slowest frame's breakdown (E/W/S/C/R/P = EQU/WARP/SHAPE/COMP/RDP WAIT/PAD) |
| `LAST LOAD` | time to load and start the last visualization |
| `MESH` | time spent on the warp mesh (per-vertex equations), then `BATCH` or `SCALAR` (which equation engine ran) and the grid the equations run on: `FULL`, `HALF` or `QUARTER` (see Performance). Replaced by `RSP FAIL ...` if the start-up RSP self-test failed |

**Start → RDP BENCHMARK** times individual kinds of graphics-chip work at the current render size
(plain copy, filtering, blending, mirrored echo, blended triangles and lines, texture loads, the
warp) and shows a table: wall time, the RDP's own busy counter and its texture-load counter, in ms
per run. It takes about a second. **A** then opens a second page, **CPU BENCHMARK**: FPU latency,
float array work, cache misses (also while the RDP is busy), instruction-cache misses, `sin`, and
the engine's own mesh code (Unchained - Spinal Mixdown 2, batched and scalar) and a heavy warp.
Each line shows the console's result, the test emulator's figure for the same test, and the
ratio, so a photo of it shows where the emulator's timing model is off. (The emulator figures are
for MEDIUM, 240x180, the default quality.) Any button closes it.

If `RDP WAIT` is a large part of `FRAME`, the graphics chip is the bottleneck; if `EQU`, `WARP`
and `SHAPE` make up most of it, the CPU is.

## Calibration (only if the picture slides)

The feedback effect re-samples the previous frame every frame. If the real RDP samples textures
half a texel differently than my reference model, static images will slowly slide or blur.

1. Hold **Z** and press **Start**. A test pattern appears under an identity warp; it must stay
   perfectly still.
2. If it drifts, press the D-pad *against* the drift until it stops. Each press is 1/32 texel.
   **A** redraws the pattern.
3. Tell me the numbers shown (for example `S +16/32 T +16/32`) and I'll build them in.
   Values aren't saved yet.
4. **Z + Start** exits.

In my tests (emulator and reference renderer) the identity warp is bit-exact with no drift.

## Original visualizations

35 originals, written for this project (`presets/`). 25-35 were added on Nov 19: ocean swell,
lava lamp, equalizer city, double helix, snowfall, petal mandala, square tunnel, electric storm
(lightning on strong beats), vinyl groove, moire and comet trails. All 35 hold 30 fps at MEDIUM
in the test emulator. Adding them moved every MilkDrop 2 visualization's bank number up by 11.

## The MilkDrop 2 collection

All 552 presets from the MilkDrop 2 install were compiled and rendered, then screened:

- **3 left out because they form faces** (Zylot & Idiot - Face BDRV; and, since the Nov 19 engine
  fix made them visible, Geiss - Inkblot and Cerebral Demons - Phat + Eo.S. Moire Remix).
- **13 more left out by request after a shader-dependence scan** (Nov 19: preset files checked for
  blur, noise and image textures and large warp/composite shaders, combined with a render check for
  dark, washed-out or static pictures): Goody - Lights in the Sky, Aurora Totalis, both Vertigo
  versions; Flexi + Martin - astral projection; ORB - Starfish, Supernova Meltdown, Acid Sunrise and
  both Planetary Alignment versions; Washing Machine (V2); Julian Sploosh; Geiss + Flexi + Martin -
  disconnected. Then Goody - Need and Eo.S. + flexi + Krash - glowsticks & proton lights (washed
  out to white), and Rovastar - Fractopia (Upspoken Mix)_Phat_Speak_When_Spoken_2.
- **9 more left out by request after reviewing a sheet of dim presets** (Nov 19): Blurred Echoes,
  witchcraft [graffitti attack], stitchcraft, nematodes E daemon, Temporal singularities, va ultramix
  #148, moonlight splash, and the Desire and Transcendance remixes of Goody - Need.
- **16 left out by request**: Rovastar - Xtal (its background strobes at 30 fps); Rovastar + Loadus + Geiss - FractalDrop (Spinning Mix), shifter - tumbling cubes (ripples) Phat_parallel_planes_mix and Stahlregen + Flexi - gimme color (Bubble Spinner Mix) (Nov 23); Yin - 290 - Sonic brainstorm; Rovastar - Jester's Surreal Tornado (its border colour floods the
  screen); Aderrasi - Songflower (Moss Posy); Goody - LSD Zoomtunnel; Flexi + Geiss -
  antagonizing beat detection codes; Zylot - Crosshair Dimension (Light of Ages); Phat_remix_Eo.S. - zion square_mix;
  fiShbRaiN + Flexi - witchcraft unleashed; fiShbRaiN - toffee cream and icing sugar; Flexi +
  Rovastar - landing on Fractopia; and both Stahlregen & Boz + Eo.S + Geiss + Phat + Rovastar +
  Zylot - Machine Code presets (Relief Block Mix and [Jelly], which show the same shortened name).
- **212 left out because they don't work without MilkDrop's HLSL shaders**. Without those shaders
  they render black, washed-out white or a flat colour. (Thirteen were added on Nov 18 after console tests and a brightness scan of every preset: Flexi -
  intention focus, Flexi - 100% shader fractal [origami edit] and 11 more that show a black or
  near-black screen without their shaders; the two Flexi - Milkcore presets were also added after a console test: their fractal fern is built by the warp shader from
  thin seed shapes, which without it show as a big green bar.)

The exclusion list, with reasons, is `presets_md2_exclude.txt` in the source. Edit it and rebuild
to change the selection.

The shader stages are still missing for the presets that were kept, so many look simpler than in
Winamp. They do get MilkDrop 1-style warping, waves, custom shapes (including **textured
shapes**, which sample the previous frame), borders, echo, gamma and **texture wrap**
(`bTexWrap`).

The visual set can be switched in the options menu: all, originals only, MilkDrop 2 only or
MilkDrop 1 only.

## The MilkDrop 1.04b collection

MilkDrop 1.04b's source code (`milkdropfs.cpp`, `plugin.cpp`) is under a zlib-style licence, and it shipped
with 436 presets. They are in `presets_md1/`, bank set 2 ("MILKDROP 1" in the visual-set option),
after the MilkDrop 2 presets, so MilkDrop 2 bank numbers did not change.

- **65 left out because MilkDrop 2 already has them**: the same name, or the same equations under
  another name (`presets_md1_doubles.txt` lists each pair).
- **36 left out after rendering every preset** for 12 s with sound and reviewing contact sheets
  (`presets_md1_exclude.txt`):
  - 26 that stay black or nearly empty (their wave sits on a screen edge, or they need louder
    input than the VRU gives);
  - 6 that wash out to white;
  - 4 flat colour fields (the three Slow Shift Matrix presets, Cataract Slipstream).

Rovastar - Braindance 1 and Unchained - Bad Karma Oddnezz Style (rendered as a broken blue screen) were also removed by request (Nov 23). That leaves 333. (12 whose mirror symmetry can form faces or figures, such as Godhead,
Cerebral Demons and the Rainbow Orb Peacock family, were left out at first and put back by request.) They use no shaders, so they look much as they did in Winamp. The preset files are not in the
repository (they belong to their authors); unpack MilkDrop 1.04b's `presets.zip` into `presets_md1/`
to rebuild with them.

Adding them led to three engine changes that also affect the MilkDrop 2 presets and the originals:

- **Per-frame variables reset every frame.** MilkDrop restores `zoom`, `rot`, `decay`, `wave_x`
  and the other built-in variables to the preset's values before each frame's equations run, so
  `wave_x = wave_x + 0.01` wobbles instead of drifting off-screen. The engine kept the previous
  frame's values. Custom waves and shapes get the same reset.
- **The main waveform follows MilkDrop 1.04's DrawWave()**: the eight modes use its formulas
  (circle radius from the right channel, the momentum-smoothed horizontal line, the angled and
  split lines of modes 6/7 clipped to the screen, the faint dot clouds of modes 2, 3 and 5).
- **Audio levels are normalised like MilkDrop's** (bass/mid/treb about 1.0 on average while sound
  plays). Electric storm's lightning threshold was raised to match. Many presets fade their wave in by volume or trigger on `bass > 1`; with the old,
  quieter levels they stayed black.

**Smoother transitions (Nov 19).** Settings that can't be interpolated used to switch to the
incoming preset's value the moment a transition began, before anything visibly moved: invert and
darken (the whole picture flipped or dimmed in one frame), brighten, the video-echo orientation
(the mirrored echo layer jumped) and texture wrap. Now invert/darken fade in as a second
composite layer (only drawn while the two presets differ), brighten blends with gamma, the old
echo fades out before the new orientation fades in (as MilkDrop does), and each warp cell keeps
the old wrap setting until its own mesh is half way through the blend.

Heavy presets slow the frame rate. When a preset falls below about 26 fps, an adaptive detail
level automatically reduces wave resolution, textured-shape detail and shape instances, then
restores them when there is headroom. The QUALITY option (below) does the rest.

## Flashing visuals

Some visualizations flash or strobe quickly. **Start → FLASHING → SKIP** leaves them out of the
rotation (and moves on at once if one is playing); **SHOW** (the default) keeps them in.

The list is `presets_flashing.txt` (12 visualizations). Every visualization was rendered for 12 s
at MEDIUM and 30 fps with sound, and the whole screen and each quarter-screen window were checked
for luminance swings of 10% or more and colour swings of a quarter of the full range. A
visualization is flagged when its worst second has more than 3 flashes, the limit in the WCAG
accessibility guidelines: Geiss - Aieeeeee!!!, Idiot - What Shall Come, Mstress - Acoustic Nerve
Impulses, Rovastar - Dark Ritual (Star Of Destiny Denied), Fractopia (Upspoken Mix),
Paradigm Sphere and Starquake (Sunquake Mix), Rozzor & Esotic - Pixie Party Light (With Liquid
...), Stahlregen + Flexi - dots (layered), Zylot & Idiot24-7 - ATan2 Demo, Zylot - Block Of Sound
(Abstract Architecture) and Zylot - Rainbow Planet Under Attack. Flashes that follow the music can
vary from run to run, so the scan is a guide rather than a guarantee. Rovastar - Xtal, which
strobes the same way, was removed on request.

## Quality and frame rate

Both are in the options menu (Start), changed with D-Left / D-Right.

**QUALITY** sets the resolution the visualization is drawn at. The picture is always shown
full screen at 320×240; lower settings draw fewer pixels and scale up, which looks softer on a
CRT but runs much faster.

| Setting | Drawn at | Notes |
|---|---|---|
| **AUTO** | per preset | During the visible part of a transition (a blend runs 2-3.5 s; the new picture starts showing partway in) it runs at MEDIUM, or LOW if the frame rate still falls below about 25 fps, then returns as soon as the blend has finished. Otherwise each visualization starts at HIGH; once its blend is over AUTO watches the frame rate for about 1.25 s and steps down a level if it averages below 25 fps (HIGH to MEDIUM, then MEDIUM to LOW; straight to LOW below 18 fps). The choice is remembered per visualization until power-off, so it only measures once. The menu shows the level in use, e.g. `AUTO (MED)`. |
| **HIGH** | 320×240 | Full detail. |
| **MEDIUM** (default) | 240×180 | About 1.3 to 1.6 times faster on heavy presets. |
| **LOW** | 160×120 | About 2 to 3 times faster on heavy presets. |

Wave, shape and motion-vector detail also scale with the resolution, so lines stay the same
thickness on screen. Below HIGH the picture is shown at the render size and the video interface
scales it up. Text is handled so it isn't distorted by that scaling:
- **MEDIUM:** while any text is on screen (the visualization name for ~4 s after a change,
  messages, `LOCKED`, menus, the perf readout) the display switches to full 320x240, so text is
  pixel-identical to HIGH. That costs about 1.5-3 ms per frame while it lasts (permanently while a
  visualization is locked).
- **LOW:** the name, `LOCKED` and messages use a small 3x5-pixel font (about 1.3x the HIGH text size
  instead of 2x) and the picture stays at 160x120; menus and the perf readout switch to 320x240.

**FRAME RATE**
- **30 FPS CAP** (default): frames are shown on every second video field, so motion is steady
  instead of alternating between 30 and 60 fps.
- **UNLOCKED**: shows each frame as soon as it is done (up to 60 fps on light presets).

Other speed-ups in this version: the outgoing preset in a blend is animated at half rate, thin
lines (waves, borders, motion vectors) are drawn as one RDP primitive instead of two triangles,
and texture loads the RDP already has are reused.

## Your own presets

```
MD2_DIR=/path/to/milkdrop2/presets ./build.sh     # originals + MilkDrop 2 (minus presets_md2_exclude.txt)
                                                  #   + MilkDrop 1 from presets_md1/ if present (minus presets_md1_exclude.txt)
./build.sh                                        # originals only
```

**Supported:**
- all standard preset parameters
- `per_frame_init`, `per_frame` and `per_pixel` equations (ns-eel syntax: `if`, `equal`,
  `above`, `below`, `sqr`, `pow`, `sin`, `atan2`, `rand`, `loop`, `while`, `megabuf`,
  `reg00-99`, `q1-q32`, `t1-t8`, ...)
- 8 waveform modes
- 4 custom waves with per-point code and spectrum mode
- 4 custom shapes with instances (`num_inst`)
- borders, darken-center, motion vectors
- video echo (zoom, alpha, orientation), gamma, invert, darken, brighten

**Not supported:**
- HLSL warp and composite shaders (presets that rely on them look different)
- blur and user textures (textured shapes sample the previous frame instead)
- sprites

Presets whose names start with `zz_` are hidden from cycling.

## Performance

**How it was measured:** perf-readout captures and the RDP benchmark on a real console (Nov 2026),
then the bundled test emulator recalibrated to them (its RDP and CPU timing now land within about
10% of the console on the measured visualizations).

**What the console showed:** blended triangles and lines and texture loads are the costly RDP
work (a blended triangle costs about as much as 400 plain pixels, because the RDP reads each
framebuffer row back; texture loads that start on an odd texel cost about twice as much); plain
copies, filtering and scaling are cheap. On the CPU, the preset equations and the warp setup
were the biggest costs.

**Changes:**
- **Equation engine:** per-vertex (per-pixel) code and custom-wave per-point code run batched:
  each instruction is executed for every vertex/point before the next one, and anything that is
  the same for all vertices (expressions of time, bass, q values...) is computed once. Branches
  on such values skip the untaken side. Programs that depend on vertex order (loops, writes to
  reg00-99/megabuf, values carried from one vertex to the next) keep the original interpreter.
  Output is pixel-identical to the original interpreter (except presets that call `rand()`).
- **Warp:** below HIGH, cells that need heavy minification sample the mip chain instead of being
  cut into many small pieces; texture loads start on even texels; cheaper fixed-point conversion.
- **Shapes and lines:** flat-colour shapes are drawn as horizontal bands (each row once) instead
  of a fan of triangles; gradient shapes use fewer sides below HIGH; wave dots are small flat
  rectangles; motion vectors are thinned further below HIGH.
- **Display:** below HIGH the picture is shown at the render size and the video interface scales
  it up; the final pass writes 16-bit dithered colour.

**Second console pass (Nov 18):** the perf readout on the console showed the per-vertex
equations taking about 2× the emulator's estimate on the batched visualizations (Unchained -
Spinal Mixdown 2: 44 ms vs 17.5 ms), and the warp taking about 1.6× on the zoom-out fractals
(VooV's Organic Light, Harlequin's Dynamic Fractal 3: 28 ms vs 17). Interpreter-heavy code
matched within about 10%. The cause is not clear from the emulator, so this build adds the CPU
benchmark page above to measure it, plus:
- **Coarse equation grid:** when a visualization's per-vertex code still costs more than about
  6 ms per frame and frames run long, its equations run on every other column (`HALF`), then also
  every other row (`QUARTER`); the vertices in between are interpolated. Side-by-side renders of
  the heaviest presets look the same. Emulator: Spinal Mixdown 2 went from 39 to 33 ms per frame (EQU 17.5 → 6.4 ms);
  VooV's Movement EQU 13.6 → 7.9 ms.
- **Faster text:** on-screen text is written straight into the 16-bit display rows (about 3× faster;
  the perf readout's own cost dropped from about 7 ms to 2.5 ms in the emulator).
- The test emulator now also models the VR4300's trap on NaN/denormal float inputs and an
  adjustable dirty-line write-back cost.

**Third console pass (Nov 18, CPU benchmark page):** every CPU test landed within 0.7–1.3× of
the emulator, including the batched mesh code (16.9 ms console, 16.8 ms emulator), so the
emulator's CPU model is sound. The earlier gap came from the emulator runs being too short to
reach the music. With the coarse grid, EQU now stays at 4–9 ms on the console. What remained
slow was the warp on zoomed-out, wrapping presets (Stahlregen + Flexi - gimme color: 27 ms).
- **Wrap mip:** the previous frame is also shrunk to 32×32, a size the RDP can wrap by itself.
  Warp cells under texture wrap whose source footprint is at least one texel of that copy per
  screen pixel are drawn from it, in one piece each and from one shared texture load, instead
  of being cut at every wrap seam and sampling the mip chain piece by piece. A heavy zoom-out warp
  went from 34.7 to 6.7 ms in the emulator; on gimme color the pieces per frame went from about
  530 to about 150. It is only built when at least 8 cells need it. Strongly zoomed-out fractal
  presets (Harlequin's Dynamic Fractal 3) look a little softer and bolder with it.

Note: removing visualizations shifts the bank numbers (`#` in the readout) of those after them.

**Emulator estimates, MEDIUM, 30 fps cap** (frame time in ms; 33 ms = 30 fps):

| Visualization (bank #) | before | now |
|---|---|---|
| 211 Rovastar - Dark Ritual (Star Of Destiny Denied) | 76 | 38 |
| 72 Eo.S.+Phat Emergent factors - Bitcore Tweak | 63 | 42 |
| 295 | 58 | 34 |
| 169 ORB - Supernova Meltdown | 51 | 35 |
| 73 Eo.S.+Phat Fractical_dancer_v2d | 50 | 35 |
| 120 Goody - Clouded Reason - revisited | 49 | 39 |
| 230 | 48 | 33 |
| 176 | 42 | 33 |
| 92 Flexi - psychenapping | 37 | 33 |

Across all 378 visualizations (before the latest removals) (emulator, MEDIUM, after each has settled): median **30 fps**, 80%
at 28 fps or more, 92% at 25 or more, 98% at 20 or more; all 24 originals at 30. About 27 fps
while a new visualization blends in.

Every visualization was run in the emulator: no CPU exceptions, no odd-register FPU use, no RDP
errors. With the new NaN/denormal trap model, a 40 s run of the normal rotation shows about 50
skipped float instructions per second (handled by the trap handler; negligible time). Memory-checked (AddressSanitizer) runs of the PC harness over every preset,
and with repeated quality changes, were clean. The calibration pattern stays bit-exact at all
three quality levels.

## Emulators

**ares** (recommended), **simple64**, or **RetroArch Mupen64Plus-Next with ParaLLEl-RDP**.
HLE graphics plugins may not show the on-screen text, which the CPU draws.

simple64 has its own VRU emulation, but it is high-level and may not answer the reconstructed
protocol. Don't treat its behaviour as proof either way.

## Credits and licences

MilkDrop64's own code and its 35 original presets are released under the **GNU General Public
License v3.0** (`LICENSE`). The parts listed below keep their own licences.

MilkDrop was created by **Ryan Geiss** (Nullsoft, Inc.); MilkDrop64 is an independent N64
reimplementation of its model and is not affiliated with Nullsoft or Winamp. Its main-waveform code
(`draw_main_wave()` in `src/engine.c`) and the rules for blending invert/darken/echo between
presets are altered ports from the MilkDrop 1.04b source code, copyright (C) 1999-2002 Nullsoft,
Inc., used under its zlib-style licence; the licence text is kept with that code and in
`THIRD_PARTY_NOTICES.txt`. No MilkDrop 2 source code is used. The MilkDrop 1 and 2 presets belong to
their authors (named in each preset's title). They are not in this repository; the full ROM on the
Releases page includes them compiled, as projectM and Debian's projectM package redistribute the
same collections. Preset authors who want theirs removed can open an issue. The boot code in the hardware ROM is libdragon's IPL3
(Unlicense).

## Building

You need clang + ld.lld (LLVM 18, MIPS target) and Python 3 (Pillow and numpy are only used for
tests and previews).

```
./build.sh       # bank + ROMs + PC harness (build/MilkDrop64.z64, build/host)
gcc -O2 -Isrc -o build/emu tools/emu.c tools/rdp_ref.c tools/rsp.c host/fakevru.c -lm
gcc -O2 -Isrc -o build/rsptest tools/rsptest.c tools/rsp.c src/rsp_selftest.c -lm
./build/rsptest  # RSP self-test on the interpreter
```

`build.sh` assembles `rsp/selftest.S` with `tools/rspasm.py` into `src/rsp_selftest_ucode.h`.
The emulator runs the RSP at 62.5 MHz alongside the CPU (one instruction per cycle, DMA
transfers take time and land when they finish) and reports RSP instructions, busy time, DMA
bytes and any unimplemented opcodes. The RSP model follows the publicly documented behaviour
used by accurate emulators; the on-console self-test checks it against the real chip.

If `build/donor_ipl3.bin` exists, the build also produces the hardware ROM. That file holds bytes
0x40 to the `TOC0` table of a libdragon ROM. Otherwise, patch afterwards with either:

```
python3 tools/patch_ipl3.py build/MilkDrop64.z64 donor.z64
```

or `tools/ipl3_transplant.html` (offline, works in any browser). Both accept:
- libdragon ROMs (copies the two-stage IPL3, 0x40 to `TOC0`)
- CIC-6102 homebrew demos (copies 0x40 to 0xFFF). That boot code is Nintendo's, so keep that
  ROM to yourself.

**Layout:**
- `src/`: platform-independent engine
  - `engine.c`: warp mesh, waves, shapes, composite, blending
  - `vm.c`: equation bytecode VM
  - `audio.c`: VRU-driven and pretend groove
  - `vru.c`: VRU driver
  - `rdp.c`: RDP command builder and triangle setup
  - `app.c`: controls, modes, HUD, performance readout
  - `rsp_selftest.c`: RSP self-test inputs and CPU-side checks
- `n64/`: boot stub, crt0 and exception vectors, linker script, register-level hardware layer
  (VI 32-bit, SI/PIF joybus, PI, DP)
- `rsp/`: RSP microcode (`selftest.S`)
- `host/`: PC harness running the same code against `tools/rdp_ref.c`, plus a simulated VRU
- `tools/`:
  - `milkc.py`: .milk compiler
  - `mkrom.py`: ROM packer and CIC-6102 checksum
  - `emu.c`: test emulator with a write-back D-cache data model, deferred RDP, **RSP**, PIF joybus
    and simulated VRU; `--elfboot` mimics libdragon's loader, `--peek addr len` dumps RAM
  - `rsp.c`: RSP interpreter (scalar unit, vector unit with accumulator/flags/divide tables,
    SP DMA with transfer timing, COP0 SP/DP registers, XBUS RDP commands). Used by `emu.c`,
    the PC harness and `rsptest`
  - `rspasm.py`: RSP microcode assembler (scalar + vector instructions, labels, `.data`);
    writes C headers for the ROM
  - `rsptest.c`: runs `rsp/selftest.S` on the interpreter alone and lists each test
  - `check_fpu.py`, `patch_ipl3.py`, `ipl3_transplant.html`, `profmap.py`

**ROM layout:**

| Offset | Contents |
|---|---|
| 0x40 | boot code |
| 0x1000 | flat program image (6102 path) |
| 0x16000 | stripped ELF (libdragon IPL3 path) |
| 0x100000 | preset bank |

**Technical notes:**
- 320×240 RGBA8888 framebuffers
- 16×12 warp cells, each loading its source rectangle of the previous frame into TMEM
  (subdivided when it doesn't fit)
- the RDP's 3-point filter
- texture coordinates snapped to the RDP's 1/32-texel grid, with round-to-nearest fixed point,
  so an identity warp is exact
