# GRAIN engine -> grain delay (plan)

Removing the built-in sample sets (PIANO, FLUTE, SAX, CR78: `SMP_DATA`, ~115 KB of flash) leaves the
GRAIN engine (`firmware/src/eng_grain.c`, engine slot 8) with no factory source. The engine goes; its sound
comes back as a grain mode of the delay, which grains the live delay line (`fx.c` `dly_buf`, 1.49 s)
instead of a recording.

## Decided

- One DELAY page. K4 already switches TIME between divisions and free ms (`ui_input.c` `dly_knob`);
  it gets a third step, GRAIN, left of the divisions: GRAIN <- divisions (default) -> free ms. GRAIN is
  stored in the global `G_DGRAIN` (project tail, `project.c` `PROJ_DGRAIN_OFF`); free ms stays in the
  G_DTIME word as today, so GRAIN and back returns to the same division or ms.

  | K4 | K1 | K2 | K3 |
  | --- | --- | --- | --- |
  | GRAIN | SIZE | DENS | SPRD |
  | divisions (default) | TIME (RATE) | FDBK | COLR |
  | free ms | TIME (ms) | FDBK | COLR |

  - GRAIN ignores TIME, FDBK and COLR: a fixed read point, no feedback, no freeze, a fixed tone (50 %).
    The read point sits 300 ms behind the write head (`fx.c` `DG_CENTRE`); SPRD scatters grains up to
    +-300 ms around it. SIZE, DENS and SPRD keep the GRAIN engine's ranges and defaults (80, 80, 30).
  - The delay's shared motion ids follow the mode (`fx.c` `fx_target_ptr` / `fx_target_desc`): in GRAIN,
    MOD destinations DTIME / DFBK / DCOL, parameter locks and automation events resolve to SIZE / DENS /
    SPRD (the MOD and AUTOMATION lists name them so), and TIME's milliseconds conversion does not apply.
  - No POS (no recording to read through), no TONE, no PTCH, no RAND (random detune / reverse).
    Pitch comes from an LFO: STRETCH's -12 and SHIMMER's +12 become the source played or modulated
    an octave away. FROZEN's held spot has no equivalent (no freeze).
- Projects with a GRAIN track (engine 8) load the recreated instrument preset for their SRC, with the
  delay in grain mode set from the track's GRAIN params. The retire path is `project.c` `proj_retire`
  (and `upreset.c` for user presets). Done on `feat/factory-synth`: the PHYS recreations exist and
  `proj_retire` sets `G_DGRAIN` with the track's SIZE / DENS / SPRD.

## Open

- The SAMPLE engine (and its CR78 kit) is removed and remade on another branch; this branch only adds
  the grain delay.
- SRC 0, 1, 4 (PIANO), 3 (SAX) and the retired user sets: what each loads once the sets are gone.

## The GRAIN presets (to recreate; `eng_grain.c` GRAIN_PRESETS)

SRC: 0, 1, 4 PIANO, 2 FLUTE, 3 SAX. Params {SRC, POS, SIZE, DENS, PTCH, SPRD, RAND, TONE}, env {A D S R}.

| Preset | SRC | POS | SIZE | DENS | PTCH | SPRD | RAND | TONE | A D S R | FX |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| CLOUD PAD | FLUTE | 50 | 92 | 88 | 0 | 40 | 14 | 100 | 70 90 120 90 | FX(0, 40, 25, 85) |
| GLITCH | SAX | 64 | 24 | 112 | 0 | 100 | 90 | 127 | 0 70 100 30 | FX(10, 0, 50, 25) |
| FROZEN | PIANO | 40 | 108 | 72 | 0 | 0 | 10 | 92 | 50 100 127 100 | FX(0, 30, 20, 95) |
| SHIMMER | PIANO | 30 | 70 | 100 | +12 | 30 | 24 | 110 | 30 90 110 90 | FX(0, 50, 40, 90) |
| STRETCH | FLUTE | 100 | 127 | 18 | -12 | 20 | 60 | 70 | 60 95 120 100 | FX(0, 30, 35, 85) |
