# Replace PHYS VIOLA with the solo sound

The target is [solo.wav](solo.wav), the isolated synthetic viola the player picked. This branch carries the reference only. Start from the existing PHYS preset 10, named VIOLA, on base commit `c11c275`. Keep that slot, name and legato playing. Each key should sound its own pitch for as long as it is held. The player chose to replace the old tone. No additional preset, recorded phrase playback, drone or new project format.

## What to listen for

- The first note swells. As it gets louder, the vibrato almost stops. The middle harmonics stay strong and change relative to one another.
- At 3.12 s there is a brief catch of bow hair and a dip in level as E4 changes to F4. The second note starts steady, then the vibrato comes back around 3.65 s. The sound thins as the bow lifts.
- Keep this movement playable at different pitches, velocities and note lengths. Avoid a fixed two-note sequence or a constant pitch wobble tied to loudness. Include a short dry room tail.

## Measure the gap

I used the host mixer on the base commit. Load `host_preset(&trk[0], 9, 10)`, play MIDI 64 at velocity 100 at zero, play 65 at 100 at 3.12 s, release 64 at 3.14 s, release 65 at 7.20 s and render through 9 s. Round events down to the containing CTL block. See `tests/phys_test.c` lines 294–313 and 355–370 for the demo writer and note calls. Its built-in demo plays a different phrase.

| Window | Third harmonic relative to fundamental, old → solo | Fundamental share of first ten harmonics, old → solo |
| --- | --- | --- |
| 0.50–1.25 s | −12.6 → +1.9 dB | 65% → 18% |
| 2.30–3.00 s | −12.7 → −0.5 dB | 66% → 29% |
| 3.70–5.50 s | −14.3 → −0.3 dB | 81% → 26% |

These are medians using 80 ms Hann windows every 10 ms. Average the two channels' FFT powers and sum bins within 60 Hz of each multiple of 330 Hz, then 350 Hz for F4. Use these as listening guides. Don't tune to one FFT frame or transpose the reference's tuning error to every key.

## How the offline solo was made

[controls.csv](controls.csv) holds the synth controls every 5 ms, before random variation, saturation and room sound. All amplitudes are linear. Interpolate between rows. The WAV and CSV are development references. Keep both out of the firmware image.

- Integrate `hz` into one continuous phase. Sum 25 sines at integer multiples of that phase, scaled by `h1` through `h25`. The partials have independent starting phases, small slow phase drift and irregular amplitude changes. The first note's pitch spans roughly 328.5–334.3 Hz early and 330.6–331.2 Hz near the peak (5th to 95th percentiles).
- Add filtered noise weighted by `grit` times the root sum of squares of the partial amplitudes. Emphasize 1.25–4.4 kHz and pulse it a little at the string frequency. Grit peaks at the bow change.
- Apply `gain` to the combined sound. It includes a 108 ms onset, a brief 56% dip at 3.106 s and a 520 ms release. Soft saturate with tanh(1.52 x) / 1.52, then add a small amount of room sound. The reference is stereo 44.1 kHz, about −18 LUFS.

## Windows implementation

Use Claude Code with DeepSeek and the grunt plugin. Read AGENTS.md. Follow the test-first and code-writer workflows. Start with the smallest change that gets close. Check preset controls and insert filtering first. Keep other PHYS sounds and custom BOWED patches intact where possible.

- `firmware/src/eng_phys.c` lines 224–227 and 268–269 dispatch BOWED and define VIOLA.
- `firmware/src/eng_drum.c` lines 456–468 set VIOLA modulation. The adjacent guitar presets show how to use the insert filter.
- `firmware/src/phys_bow.c` lines 54–89 and 110–145 set the string, body and rosin response. Reuse existing DSP where practical. The offline oscillator bank is expensive.

Use BUILDING.md for Windows Git Bash. A fresh worktree needs its own build dependencies. Reuse the installed toolchain and SDK, keeping generated files separate. Run the host PHYS test, check pitch and stability across the keyboard, exercise short, sustained and legato notes, and compare loudness-matched old, new and reference WAVs. Inspect any golden changes, especially `tests/golden.txt` line 76. Build and follow the repository gates for the actual diff, including device load when applicable. Report flash, RAMTEXT, CPU and any missing checks. Leave implementation changes for review and listening before pushing them.
