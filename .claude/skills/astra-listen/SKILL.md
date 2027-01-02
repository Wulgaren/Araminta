---
name: astra-listen
description: Sound-design loop with GPT-6.3-Astra as the ear. Render our sound, Astra listens and writes exact code instructions, we implement them and render its version for an A/B. Use when the target is a described timbre with no recording, when ear-compare's numbers match a reference but it still sounds wrong, or when the user asks Astra or Codex to listen.
---

# Astra listen

You cannot hear audio. GPT-6.3-Astra, run through `codex exec`, can. Each **round** goes like this: Astra listens to the latest render, prescribes code changes, you apply them as written and render the result. The user's ear has the final say. Astra advises.

Everything lives in `build/astra/<topic>/`: `ref.wav`, `r0.wav`, `prompt.md`, `codex.log`, then per round `rN-astra.md`, `rN.patch`, `rN-notes.md`, `rN.wav`.

## 1. Pin the target and the render

- **Target**, in one line: a reference file and the time range that matters, or the user's own words ("darker, more bow scrape").
- **Code path**: the engine file and the preset row that produce the sound, as `path:line`.
- **Render command**: one command that writes the sound to WAV, using `build/host/hostsim` (usage is in the header of `tests/hostsim.c`; `tests/run_tests.sh` builds it with the `$CC` line under `u_hostsim`). For a phrase hostsim can't play, write a driver that includes `hostsim.c`, like `tests/viola_phrase.c`.

Done when the command, run twice, gives byte-identical WAVs (`cmp`).

## 2. Render round 0

Write `r0.wav` with the same notes, pitch and length as the reference, if there is one. Trim `ref.wav` to the passage that matters. Keep every clip at 10 s or less: Astra hears mono 24 kHz, and a longer clip's base64 gets truncated. Level-match all clips to the same loudness (`ffmpeg -af loudnorm=I=-19:TP=-1`) so Astra judges timbre rather than volume.

Done when `ref.wav` (if any) and `r0.wav` exist and are level-matched.

## 3. Consult Astra

Fill in `prompt.md`:

````
You are the ear in a sound-design loop. Target: <one line>.
In build/astra/<topic>/: ref.wav = <what it is>, r<N>.wav = our render of <notes, length>. All clips are level-matched.
The sound is made by <path:line, path:line>. Render command: <command>.

1. Listen to every file. In your exec tool, per file:
   let r=await tools.exec_command({cmd:"ffmpeg -v error -i build/astra/<topic>/FILE -ac 1 -ar 24000 -t 10 -f wav - | base64 | tr -d '\\n'",max_output_tokens:700000});
   if(r.output.startsWith('UklG')&&!r.output.includes('truncated'))audio({type:'audio',mimeType:'audio/wav',data:r.output.trim()});else text(r.output.slice(0,200))
   Judge by ear first. Measure only to confirm what you heard.
2. List the audible differences from the target, biggest first.
3. For each difference, write an instruction we can apply without interpretation: file:line, the current code, the replacement code, and what it should change in the sound. Extend existing constants and code paths.
You are read-only: deliver instructions, we make the edits.
````

Run it from the repo root in the background (medium effort usually takes minutes):

```
codex exec -m gpt-6.3-astra -c model_reasoning_effort=medium -s read-only \
  -o build/astra/<topic>/rN-astra.md - < build/astra/<topic>/prompt.md > build/astra/<topic>/codex.log 2>&1
```

Use plain `codex exec` for round 1. For later rounds, resume the session so Astra keeps what it heard: `codex exec resume <session-id> -o … - < prompt.md`. The session id is on the `session id:` line of the round-1 `codex.log`. A resumed prompt names the new render and the instructions it came from, and asks whether the sound moved toward the target.

If `codex.log` shows `usage limit`, stop. Tell the user the reset time it prints.

Done when `rN-astra.md` holds instructions with `file:line` and replacement code.

## 4. Implement Astra's version as written

Apply every instruction literally. If one can't apply as written (the line moved, it breaks a flash or CPU budget, it fails a test), use the closest faithful reading and record the deviation in `rN-notes.md`. Save `git diff > rN.patch`, then render `rN.wav` with the step-1 command and level-match it.

Done when `rN.wav` exists and every instruction is either applied or listed in `rN-notes.md`.

## 5. A/B with the user

Give the user the paths to `ref.wav`, the previous render and `rN.wav`, plus Astra's one-line summary of each change and any deviations. The user picks. If they keep the earlier render, `git apply -R rN.patch`. Run another round (step 3, resumed) from whichever version they picked, until the user says the sound is there.

A kept round is an ordinary code change: the gates in `AGENTS.md` (§ Host tests, golden updates, flash headroom) apply before commit.
