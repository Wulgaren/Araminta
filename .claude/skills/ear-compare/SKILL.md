---
name: ear-compare
description: Measure how our render differs from a reference recording (bands, harmonics, pitch, attack, decay, noise, clicks) with tools/ear_compare.py, and tune parameters against it. Use first when matching a sound to a reference WAV, when comparing two renders, or when checking that a change left a sound alone.
---

# Ear compare

You cannot hear audio, so you _measure_ it. The tool turns two WAVs into numbers and a picture you can Read. The user's ear has the final say.

Work in `build/ear/<topic>/` (ignored by git): `ref.wav`, `r0.wav`, then `rN.wav` per round.

If `build/ear-venv` is missing, run the Setup line at the top of `tools/ear_compare.py`. The repo's `.venv` belongs to the MIDI and flash tools: leave it alone.

## 1. Get a fair pair

- `ref.wav`: one held note, trimmed to that note. Harmonics, pitch and noise are measured only on a single steady pitch; a phrase or chord still gets the band table and the picture.
- `r0.wav`: the same note at the same length. `build/host/hostsim ENGINE PRESET MONO OUT.wav` with `NOTE=k` (7 = C4, held until 0.5 s before the end), `OCT`, `SECS`, `PRESET=1`; the header of `tests/hostsim.c` lists the rest.

The tool aligns the onsets and matches loudness itself.

Done when the pitch note in the output shows both clips within a semitone, or the target has no single pitch.

## 2. Measure

```
build/ear-venv/bin/python tools/ear_compare.py REF.wav OURS.wav --png build/ear/<topic>/rN.png
```

Read the PNG as well as the text: the numbers average over time, and the picture shows vibrato, wobble, and late partials that they hide. Pass `--f0 HZ` when the printed pitch is an octave off.

Done when you can name the biggest difference and the code or parameter (`path:line`) that causes it.

## 3. Change one cause, then rank

For a value to tune, render several (`PSET=id:value` sets a parameter without a rebuild) and pass them all: the tool ranks them by distance and reports on the closest. The id is the position in the parameter enum in `firmware/src/core.h`, from `P_LEVEL` = 0 (the "P_E0 = 61" comment in `hostsim.c` is out of date). Equal distances mean the id changed nothing.

_Distance_ is the mean dB error over the spectrogram, 0 for identical. It only compares renders against the same reference. For a sound with noise or random phase, compare two reference takes first: that distance is the floor, and gains below it mean nothing.

Repeat until the biggest remaining difference is one the engine cannot make, or the distance stops falling.

## 4. Hand over an A/B

Give the user the paths of `ref.wav`, the first render and the best one, with the main measured changes. A smaller distance can still sound worse, so report it as closer, and let the user judge better.

Go to the `astra-listen` skill when the numbers match and the user still hears a difference, or when the target is words with no recording.

A kept change goes through the gates in `AGENTS.md` like any other.
