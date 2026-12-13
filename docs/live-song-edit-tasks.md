# Tasks: live SONG page editing

## Decision

While the song plays (or counts in), the SONG page locks **only the section that is playing**
(`arr_run.sec`) or cued for a count-in (`arr_run.nsec`). Everything else is live:

- the cursor moves on every section;
- entries and PLAYS of any other section can be changed, including the section the player has
  already pre-readied for the next boundary;
- a section can be added (appended) and built while the playing section runs, and it joins at the
  natural end of the pass the playing section is in — the point where it would have ended had the
  new section existed all along. A one-section song becomes a real two-section song mid-run.

Chosen deliberately: natural end, not "one full section counted from the add" (which would cut
mid-pass at the offset where the add happened). Natural end needs the steps the playing section's
clock track has already started (`seq_nstart` vs `arr_play.base`); that is one subtraction, and it
is what makes the first lap sound right.

Not covered: edits to the playing section (deletes, PLAYS changes, keyed entries) stay refused with
`STOP TO EDIT`; insert-after-cursor does not exist (`arr_sec_add` appends after the last section).

## Current state (checked)

- Guard points: `firmware/src/ui_input.c:1150` (`song_knob`, blocks cursor moves too),
  `:1476` (OCT+ delete section), `:2220` (OCT- delete entry), `:2255` (`song_keys`).
- Player cache: `arrange.c:arr_ready` latches the next section's clock/length a section ahead;
  `arrange.c:298` latches `bound` (`arr.nsec > 1`), and `seq.c:1967-1972` only counts a section down
  while `bound`, so a section readied as a one-section song never ends.
- `arr_run` lives in `seq.c` but is visible to `arrange.c` (both reach the same TU via
  `felucca.c` including `seq.c` then `ui.c` including `arrange.c`).
- Test coverage: the song player (arr_cue/arr_poll traces) is in `tests/patbank_test.c`; SONG page
  handlers in `tests/ui_test.c` (`test_song_input`, case 6 asserts the old blanket guard).
  `tests/laws_test.c` and `tests/motion_test.c` have no arrange coverage — nothing to change there.
  `tests/ui_render.c`'s SONG state (`S_SONG_EMPTY`) runs with `song.playing = 0`, so the golden
  render is unaffected unless a playing-state case is added.

## Tasks

### 1. Extract the section clock helper

**Type**: WRITE
**Output**: `arr_clock(sec, &clk, &steps)` in `firmware/src/arrange.c`; `arr_ready`,
`arr_sec_steps` and `arr_sec_time` use it; build green, no behaviour change.
**Depends on**: none

The "longest list in time, ties keep the first track" loop is written three times in `arrange.c`.
Fold it into one helper returning the clock track and its step count. Task 2 needs the playing
section's clock track, which only this loop produces, so no behaviour change is allowed here.
Touch only `arrange.c`.

### 2. Player: re-ready and adopt the boundary on edits

**Type**: WRITE
**Output**: `arr_edit_done()` and `arr_sec_locked(sec)` in `firmware/src/arrange.c`, called from
`arr_touch()`; player correct when the song is edited while playing or counting in.
**Depends on**: 1

`arr_sec_locked(sec)` answers whether the song is running and `sec` is the playing section
(`arr_run.sec` while `song.playing`, `arr_run.nsec` while counting in). The UI uses it in task 3.

`arr_edit_done()` re-readies the pre-readied section after any edit: when playing at least one
section ahead, `arr_ready(arr_run.nsec)`; when counting in, re-ready the cued section's ready state
so the start uses current data.

If the song was latched as one section (`arr_run.bound == 0`) and an edit makes `arr.nsec > 1`
while running, adopt the boundary for the playing (or cued) section: set `bound`, set its clock
from `arr_clock`, and set `left` (or `nleft` during the count-in) to the steps of the current pass
still to start — the section's full step count less the steps its clock track has already started
(`seq_nstart[clk] - arr_play.base[clk]`, clamped at 0). During the count-in the section has not
started, so the full count is already the remaining one. `left` is the number of clock-track step
starts still to come, so the boundary fires on the start after the pass's last step — its natural
end. Never leave `left` at 0 with `bound` set unless the pass really is over: the boundary fires
on the next clock step.

Also remap the player's section indices on `arr_sec_del`: a section deleted before the playing or
pre-readied one shifts both down by one. Keep the clamp behaviour of `arr_cur_clamp` for the cursor.

Put the call in `arr_touch()`, the funnel every SONG edit already goes through; it must do nothing
when stopped and not cued. Keep `arrange.c`'s header comment in step with the new rule.

### 3. UI: gate per section instead of per page

**Type**: WRITE
**Output**: `firmware/src/ui_input.c` allows cursor moves and non-playing-section edits while the
song runs; the playing section still answers `STOP TO EDIT`.
**Depends on**: 2

- `song_knob` (~:1148): move the guard inside the switch — SECTION/TRACK/ENTRY navigate always;
  ENTRY's ADD and PLAYS refuse only when `arr_sec_locked(arr_ui_sec)`.
- `song_keys` call site (~:2255): drop the blanket `!song.playing && !seq_counting()` and skip only
  when the cursor's section is locked. Keep the other conditions (home/menu/confirm).
- OCT- delete entry (~:2220) and OCT+ delete section (~:1476): refuse only the locked section.
- Keep the existing messages; no new strings.

The UI must never call the arrange edit API for a locked section — the lock lives here, not in
`arrange.c` (matching the existing pattern).

### 4. Draw: dim by the cursor's section

**Type**: WRITE
**Output**: `firmware/src/ui_draw.c` `song_cards` dims the four columns only when
`arr_sec_locked(arr_ui_sec)`, so an editable section reads as editable while the song plays.
**Depends on**: 2

Replace the `song.playing ? T_DIM : VAL(n)` ternaries with the per-section lock. Check whether the
SONG timeline (`ui_graph.c`, GR_SONG) needs the same treatment; it already distinguishes the
playing section, so likely no change — state the finding in the task's commit note.

### 5. Tests: SONG page handlers

**Type**: TEST
**Output**: `tests/ui_test.c` `test_song_input` case 6 rewritten; new cases for live editing.
**Depends on**: 3, 4

Cover: cursor moves while playing; a key and a PLAYS turn edit another section while one plays and
the store is touched; the same edits on the playing section still answer `STOP TO EDIT`; OCT- and
OCT+ on a non-playing section work while playing; the count-in locks the cued section. Keep the
existing cases (1-5, 7-8) passing unchanged.

### 6. Tests: player under mid-run edits

**Type**: TEST
**Output**: `tests/patbank_test.c` covers the player side with the existing `song_run` trace
harness, extended to apply an edit between blocks.
**Depends on**: 2

Add three cases, using `mix_block` + `arr_poll` directly where `song_run`'s single-shot shape does
not fit:

1. Edit the pre-readied next section's PLAYS mid-run: the boundary uses the edited value.
2. One-section song playing, add a section mid-run: the first section ends at the exact block its
   pass would have ended had the section existed from the start (add near the end of the pass:
   a short wait, not a full lap), and the second section's entries then play. Assert against the
   section's own start, not the add.
3. Playing section 1 of three, delete section 0: playback continues on the same musical content,
   no 8-bit underflow of the section indices.

### 7. Gate

**Type**: CONFIG
**Output**: every required suite green.
**Depends on**: 5, 6

`tests/run_one.sh ui ui_render patbank` first; then `tests/run_tests.sh` with `SANITIZE=0` (no
stored-format, signed-audio or second-core rows are touched; CI runs the sanitizers anyway). Run
the native build once (`JIELI_DOCKER=0 JIELI_TOOLCHAIN=build/deps/pi32v2-open ./build.sh`).
