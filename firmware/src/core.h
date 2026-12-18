/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* FELUCCA core types: tracks, voices, engines, parameters.
 * Four tracks, each a synth part: its own engine, preset, parameters, voices and 64-step
 * pattern. The parts share one budget of NVOICE sounding voices (voice.c). Drums are the DRUM
 * engine (General MIDI map) on any part. SLICE is retired (eng_retire.c); SAMPLE PERC still maps
 * to DRUM (drum_from_perc).
 * Sections: sizes, parameters, voices and engines, tracks and the song, system. */
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------ sizes --- */
#define NVOICE 8                 /* voices per part, and the budget shared by all parts */
#define NPART 4                  /* synth parts: tracks 1..4 */
#define NTRK NPART               /* tracks (the formats and the protocol count these): every track is a part */
/* the second core (fx.c mix_block) renders parts at once: C1_NP copies of the state a part's render writes that
 * parts shared before (mod.c, voice.c SPREAD, eng_formant.c, eng_phys.c) */
#define C1_NP NPART
#define C1_PI(t) ((uint32_t)((t) - trk) % C1_NP)
/* AUDIO_RAM before a function: it runs from RAM (felucca.c: section .hot_text, app.ld; the host builds: nothing).
 * For the render's hottest code: from the flash it goes through a 32 KB cache that the render's code and tables
 * overflow, ~300 cycles a miss (fm1-emu, measured on a device). Chosen by `emu_test --profile` (docs/fm1-emu-test.md);
 * the room is RAMTEXT's (app.ld, ~31 KB). A direct call cannot reach between RAM and the flash: an AUDIO_RAM
 * function calls only AUDIO_RAM functions, and the flash calls it as AUDIO_FAR(fn)(args) (the link fails
 * otherwise: "relocation truncated to fit") */
#ifndef AUDIO_RAM
#define AUDIO_RAM
#define AUDIO_FAR(fn) fn
#endif
#define NSTEP 64
#define HALF_FRAMES 128          /* I2S half buffer: 2.9 ms at 44.1 kHz (a key waits 0..1 half, then plays 1 half later) */
#ifndef FELUCCA_SLICE
#define FELUCCA_SLICE 0          /* SLICE engine retired (eng_retire.c ENG_SLICE_GONE); keep 0 so sample/grain
                                  * stubs compile without eng_slice.c */
#endif
/* Engine table is append-only. Index 13 SLICE stays reserved (eng_retire.c): never selectable; old stores
 * load as DRUM. SAMPLE (4) and GRAIN (8) are reserved too since 5.x: their sounds load as PHYS's PIANO,
 * FLUTE or SAX (SAMPLE's CR78 kit as DRUM). NOISE (11) is live. 15: the ported Felucca drum engine (DRUMS). */
#define NENGINES 16u
#define ENGI_ANALOG 0u
#define ENGI_DIGITAL 1u          /* reserved: DIGITAL retired, its sounds load as FM6 (fm4_convert.c) */
#define ENGI_SAMPLE 4u           /* reserved: SAMPLE retired, loads as PHYS / DRUM (core.h snd_retired_e) */
#define ENGI_GRAIN 8u            /* reserved: GRAIN retired, loads as PHYS (core.h snd_retired_e) */
#define ENGI_NOISE 11u
#define ENGI_SLICE 13u           /* reserved: SLICE retired (eng_retire.c) */
#define ENGI_WT 14u              /* WAVETABLE (eng_wt.c) */
#define ENGI_DRUMS 15u           /* DRUMS: Felucca's drum engine, retired: loads as DRUM-X (eng_retire.c) */
#define NENG_SHOWN 11u           /* pickable: ANALOG FM6 WAVETABLE PHASE LOFI VOICE TRIO WHEEL PHYS NOISE DRUM */
#define UP_SLOTS 96u             /* user presets (upreset.c): six banks of 16 */
#define NELEM(a) (sizeof(a) / sizeof((a)[0]))

/* ------------------------------------------------------- parameters --- */
enum {
    F_INT, F_PCT, F_BIPCT, F_TIME, F_LFOHZ, F_CUTOFF, F_DB, F_SEMI, F_ENUM, F_BPM, F_NOTE,
    F_ONOFF, F_OCT, F_STEPS, F_CENT
};

typedef struct {
    const char *label;
    uint8_t fmt;
    int16_t min, max, def;
    const char *const *names;   /* F_ENUM */
    const char *unit;           /* F_INT / F_ENUM optional unit */
} param_desc_t;

enum {                          /* per-track parameters */
    P_LEVEL,
    P_ATK, P_DEC, P_SUS, P_REL,
    P_ED_FLT, P_ED_PIT, P_ED_SHP, P_ED_FX,     /* P_ED_FX: DIST tone, an offset on the drive-linked
                                                * cutoff (0 = follows drive). Kept at this id for the formats */
    P_LRATE, P_LWAVE, P_LPHASE, P_LFADE,
    P_LD_PIT, P_LD_FLT, P_LD_SHP, P_LD_AMP,
    P_AMODE, P_ARATE, P_AOCT, P_AGATE,
    P_ASWING, P_APROB, P_AHOLD, P_AORDER,
    P_ROOT, P_SCALE, P_QUANT, P_TRANS,
    P_SLEN, P_SDIV, P_SSWING, P_SGATE,
    P_DIST, P_CHOR, P_DLY, P_REV,              /* P_DIST: DIST drive. P_CHOR: EFFECTS DLY/REV/SLCR list slots
                                                * (fx.c; was bus CHO send). P_DLY/P_REV: send or chain mix */
    P_VOICE, P_GLIDE, P_PAN, P_MUTE,
    P_TAPEMIX, P_LSMOOTH, P_ALLOC, P_DETUNE,   /* P_TAPEMIX: the old GLMOD id, unused (TAPE MIX is G_TMIX).
                                                * P_ALLOC: STRUM/SWEEP (packed; chord.c), was inert. P_LSMOOTH was P_PRIO: the
                                                * LFO WAVE S&H's smoothing (voice.c track_lfo_end) */
    P_SLCR, P_SLPAT, P_SLRATE, P_SLDEPTH,      /* SLICER (slicer.c): MODE PAT RATE; P_SLDEPTH is MIX */
    P_M1SRC, P_M1DST, P_M1AMT,                 /* modulation matrix (mod.c): 4 slots of SRC, DST, AMT; */
    P_M2SRC, P_M2DST, P_M2AMT,                 /* new common parameters go just before P_E0 (user presets */
    P_M3SRC, P_M3DST, P_M3AMT,                 /* and projects map by count) */
    P_M4SRC, P_M4DST, P_M4AMT,
    P_FM1_ATK, P_FM1_DEC, P_FM1_SUS, P_FM1_REL, P_FM1_LEVEL,
    P_FM2_ATK, P_FM2_DEC, P_FM2_SUS, P_FM2_REL, P_FM2_LEVEL,
    P_FM3_ATK, P_FM3_DEC, P_FM3_SUS, P_FM3_REL, P_FM3_LEVEL,
    P_FM4_ATK, P_FM4_DEC, P_FM4_SUS, P_FM4_REL, P_FM4_LEVEL,
    P_CHRD, P_VOIC,                            /* chord keys (chord.c): one key plays a chord; its voicing */
    P_LN0, P_LN1, P_LN2, P_LN3, P_LN4, P_LN5, P_LN6, P_LN7,   /* DRUM lane levels (eng_drum.c, #97): KICK .. BELL */
    P_LSYNC, P_LTRIG, P_LPOL,                  /* 1.2 (#154): LFO SYNC (OFF / ON since 4.3), TRIG (NOTE, FREE), POL (BI, UNI) */
    P_SQNT,                                    /* 1.2 (#162): QUANTIZE, the steps' recorded / nudged timing (ON: none) */
    P_SPRD,                                    /* (#148): SPREAD, the voices of a POLY / UNISON track around PAN (fx.c) */
    /* insert chain (6 stages, reorderable; MIX 0 = bypass). Replaces 1.5's P_ITYPE..P_IMIX. Drive = P_DIST. */
    P_IORD,                                    /* low 10 bits: stage order 0..719 (fx.c). Bits 10..15:
                                                * that stage is a send, not in the chain */
    P_IDMODE, P_IDMIX,                         /* DIST: mode SQUASH/SOFT/../OTT, mix.
                                                * Tone is P_ED_FX: 0 follows drive, else an offset */
    P_IFTYPE, P_IFCUT, P_IFRES, P_IFMIX,       /* FILTER: LP/HP/BP/COMB */
    P_ICBITS, P_ICRATE, P_ICLPF, P_ICMIX,      /* CRUSH */
    P_IPRATE, P_IPDEP, P_IPFBK, P_IPMIX,       /* PHASR */
    P_ILRATE, P_ILDEP, P_ILMIX,                /* FLANG (fixed feedback) */
    P_IHRATE, P_IHDEP, P_IHMIX,                /* CHOR (fixed feedback) */
    P_FTYPE,                                   /* ANALOG's filter TYPE: LP / BP / HP / COMB (eng_analog.c) */
    P_ESYNC,                                   /* 1.5 (#175): ENV SYNC: ATK DEC REL as note values of the tempo (voice.c) */
    P_E0, P_E1, P_E2, P_E3, P_E4, P_E5, P_E6, P_E7,
    P_COUNT
};
/* ANALOG's OSC pages: MORPH, DRIFT and OSC B's WAVE keep their values in FM6's OP3 ATK / SUS and OP2 ATK
 * slots, unused on an ANALOG track (as JIANT did): P_COUNT is full (127), and param_desc_of names them.
 * P_WAVE2 is OSC B's WAVE, 0 = SAME (follows OSC A), 1..5 = SAW .. PWM. */
#define P_MORPH P_FM3_ATK
#define P_DRIFT P_FM3_SUS
#define P_WAVE2 P_FM2_ATK
/* P_MUTE (params.c N_PLAY). Append-only: stored 0 plays (PLAY ON), 1 is silent (PLAY OFF). */
enum { PLAY_ON = 0, PLAY_OFF = 1, PLAY_SOLO = 2 };
/* 1.5 INSERT ids (np 111): migrated to the chain in project.c / upreset.c ins_migrate */
enum { P_ITYPE_LEG = 96, P_IA_LEG = 97, P_IB_LEG = 98, P_IC_LEG = 99, P_IMIX_LEG = 100 };
enum { INS_N = 6, INS_DIST = 0, INS_FILTER = 1, INS_CRUSH = 2, INS_PHASR = 3, INS_FLANG = 4, INS_CHOR = 5,
       INS_DLY = 6, INS_REV = 7, INS_SLCR = 8, INS_TAPE = 9, FX_LIST_N = 10 }; /* DLY/REV/SLCR/TAPE: shared buses;
                                                                                * list with the six inserts */
/* Default P_IORD permutation (Lehmer): DIST, CRUSH, FILTER, PHASR, FLANG, CHOR. Stage ids stay
 * FILTER=1 / CRUSH=2 so send flags and saved orders keep their meaning; only the factory order moved. */
#define IORD_DEF 24u
/* EFFECTS DLY/REV list slots in P_CHOR (fx.c). SLCR slot is track.fx_sl_pos (FUN14 wire). */
#define FX_POS_DEF (64 + 6 + (7 << 3))           /* DLY at 6, REV at 7; SLCR defaults to 8 */
/* SEND bus knobs (no MIX): packed into reclaimed FUN13 bytes (SCALE LOCK stash + X-MOD). */
#define FX_BUS_N 19u
static const uint8_t FX_BUS_PID[FX_BUS_N] = {
    P_IDMODE, P_DIST, P_ED_FX,
    P_IFTYPE, P_IFCUT, P_IFRES,
    P_ICBITS, P_ICRATE, P_ICLPF,
    P_IPRATE, P_IPDEP, P_IPFBK,
    P_ILRATE, P_ILDEP,
    P_IHRATE, P_IHDEP,
    P_SLCR, P_SLPAT, P_SLRATE
};
/* DIST MODE, SQUASH first (the default) since 6.1. A store of before (project header bit 6, user preset UP_DSQ,
 * sequence bank meta byte 4 bit 0 clear) holds SOFT HARD FOLD FUZZ OTT SQUASH at 0..5: idm_legacy maps such a value */
enum { IDM_SQUASH, IDM_SOFT, IDM_HARD, IDM_FOLD, IDM_FUZZ, IDM_OTT, IDM_N };
static inline int16_t idm_legacy(int16_t v) { return v >= 0 && v < IDM_N ? (int16_t)((v + 1) % IDM_N) : v; }
enum { IFT_LP, IFT_HP, IFT_BP, IFT_COMB, IFT_N };

enum {                          /* global parameters */
    G_BPM, G_SWING, G_CLOCK, G_TUNE,
    G_DTIME, G_DFDBK, G_DCOLOR, G_TSPEED, /* TAPE SPEED % (was G_DMIX, retired return gain). */
    G_RSIZE, G_RDAMP, G_CRATE, G_CDEPTH,       /* G_CRATE/G_CDEPTH: was bus chorus; now DLY/REV chain owner
                                                * (0 = SEND for all, 1..4 = track). Old CRT/CDP values > 4 load as 0. */
    G_TWOW, G_DREL, G_ROUTE, G_TDROP,  /* TAPE WOW (was G_MIDI, on no page) and DROP (was G_INFO, CPU).
                                        * G_DREL (JIANT): DUCK's release; was G_SYNC, a placeholder.
                                        * G_ROUTE: MIDI IN, 0 CH1-4 (channels 1..4 -> parts 1..4, 5..16 ignored), 1 SEL;
                                        * 1.2: 2..4 CH5-8 CH9-12 CH13-16 (seq.c midi_base) */
    G_SLOT, G_NAME, G_LOAD, G_SAVE,
    G_ENGSEL, G_CLIP,           /* no page for ENGSEL: the editor switches the engine with a SET of G_ENGSEL.
                                 * G_CLIP (JIANT): master soft-clip amount on FX > MASTER */
    G_TMIX, G_TAPEMODE,          /* TAPE MASTER mix (was G_CLRSEQ, an unused GO) and its CHAIN/SEND/MASTER mode
                                  * (was G_INITSND). 0 SEND, 1..4 CHAIN owner, TAPE_MASTER: on the whole mix. */
    G_RTYPE,                    /* REVERB TYPE (SEND tank): 0 ROOM, 1 SPRING, 2 HALL (1.2 power-on), 3 SHIMR,
                                 * 4 CLOUD (JIANT) (fx.c). Was G_DRCH, the GM drum part's MIDI channel (inert since
                                 * 1.0, never read); projects of formats before FUN7 load it as ROOM
                                 * (project.c proj_rtype_room) */
    G_PUNCH, G_DUCK,            /* (JIANT) drum bus PNCH and kick DUCK of the synths (fx.c, eng_drum.c).
                                 * Was G_DRLVL / G_DRREV (GM drum part); old projects still read them in
                                 * proj_drums_to_part, which clears them after */
    G_CRTYPE, G_CRSIZE, G_CRDAMP, /* REVERB CHAIN tank (separate from SEND G_R*). Wire: FUN11 spare bytes
                                   * (project.c); older projects copy SEND on load. */
    G_SLOWN,                      /* EFFECTS SLICER: bits 0..3 = per-track SEND (1) / CHAIN (0).
                                   * Legacy 0 = all SEND, 1..4 = one CHAIN owner (others USED); sanitized to a mask. */
    G_TTEMPO,                     /* TAPE tempo: ON keeps the transport and voices at the song tempo and
                                   * leaves SPEED as the head's pitch; OFF slows the source clock with SPEED. */
    G_DGRAIN, G_DGSIZE, G_DGDENS, G_DGSPRD,   /* the delay's GRAIN mode (fx.c): 0 echoes as today, 1 GRAIN;
                                               * SIZE / DENS / SPRD 0..127 */
    G_COUNT
};
#define DFDBK_INF 121                   /* G_DFDBK: unity feedback, the line holds for ever */
#define DFDBK_FBLP 122                  /* .. and FBLP: the limited, self-oscillating loop */
#define DFDBK_MODMAX 120                /* the MOD matrix's top for FDBK: INF / LOOP are the knob's, not a target
                                         * (mod.c mod_begin: a full modulation reaches 120, never the two above) */
#define G_SYNC G_DREL                   /* (old names: formats' importers and their tests) */
#define G_ENGGO G_CLIP
#define G_DRLVL G_PUNCH
#define G_DRREV G_DUCK
#define G_DLYOWN G_CRATE                /* EFFECTS: who has delay as CHAIN (0 = SEND) */
#define G_REVOWN G_CDEPTH               /* EFFECTS: who has reverb as CHAIN (0 = SEND) */
/* EFFECTS TAPE (G_TAPEMODE): 0 SEND for all, 1..4 one track CHAIN (the others SEND), TAPE_MASTER the whole mix. */
enum { TAPE_SEND = 0, TAPE_CH1, TAPE_CH2, TAPE_CH3, TAPE_CH4, TAPE_MASTER };
#define TAPE_OWNER_OF(m) ((m) >= TAPE_CH1 && (m) <= TAPE_CH4 ? (int32_t)(m) - 1 : -1)

/* stored parameters of an older layout -> today's P_* order. A store keeps np = the P_COUNT it was
 * written with; common parameters are only ever added just before P_E0, so the first np - 8 are
 * P_LEVEL.. in order and the last 8 are P_E0..P_E7; the parameters a store does not have take def[]
 * (user presets, projects of formats 1 and 2) */
static void params_by_count(int16_t *out, const int16_t *in, uint32_t np, const int16_t *def)
{
    uint32_t i, nc = np - 8u;
    for (i = 0; i < P_E0; i++)
        out[i] = i < nc ? in[i] : def[i];
    for (i = 0; i < 8u; i++)
        out[P_E0 + i] = in[nc + i];
}

/* 1.5 (np 111): INSERT at 96..100 and FTYPE/ESYNC at 101..102 land mid-chain after params_by_count
 * (P_E0 moved). Rebuild the chain and park TYPE/ESYNC at today's ids. np > 111: no-op. */
static void ins_migrate(int16_t *p, uint32_t np)
{
    int16_t ty = 0, a = 64, b = 96, c = 96, mix = 127, ft = 0, es = 0, dist = p[P_DIST];
    uint32_t i;
    if (np > 111u)
        return;
    if (np == 111u) {
        ty = p[96];
        a = p[97];
        b = p[98];
        c = p[99];
        mix = p[100];
        ft = p[101];
        es = p[102];
    }
    for (i = P_IORD; i < P_FTYPE; i++)
        p[i] = 0;
    p[P_IORD] = (int16_t)IORD_DEF;
    p[P_CHOR] = (int16_t)FX_POS_DEF;           /* EFFECTS: DLY at 6, REV at 7 */
    p[P_IDMODE] = IDM_SOFT;
    p[P_IFTYPE] = IFT_LP;
    p[P_IFCUT] = 96;
    p[P_IFRES] = 40;
    p[P_ICBITS] = 64;
    p[P_ICRATE] = 96;
    p[P_ICLPF] = 96;
    p[P_IPRATE] = p[P_ILRATE] = p[P_IHRATE] = 64;
    p[P_IPDEP] = p[P_ILDEP] = p[P_IHDEP] = 96;
    p[P_IPFBK] = 96;
    p[P_FTYPE] = ft;
    p[P_ESYNC] = es;
    if (dist)
        p[P_IDMIX] = 127;
    if (np < 111u || ty <= 0)
        return;
    if (ty >= 1 && ty <= 4) {
        int32_t base, off;
        p[P_IDMODE] = (int16_t)(IDM_SOFT + ty - 1);   /* 1.5's TYPE 1..4: SOFT .. FUZZ */
        p[P_DIST] = a;
        p[P_IDMIX] = mix;
        /* 1.5 INSERT: P_IB was the distortion's TONE (a cutoff). The chain's cutoff follows drive;
         * the difference is P_ED_FX so the old tone comes back as closely as ±64 allows */
        base = 96 - ((a < 0 ? 0 : a > 127 ? 127 : a) >> 2);
        off = (int32_t)b - base;
        p[P_ED_FX] = (int16_t)(off < -64 ? -64 : off > 63 ? 63 : off);
    } else if (ty == 5) {
        p[P_ICBITS] = a;
        p[P_ICRATE] = b;
        p[P_ICLPF] = c;
        p[P_ICMIX] = mix;
    } else if (ty == 6) {
        p[P_IPRATE] = a;
        p[P_IPDEP] = b;
        p[P_IPFBK] = c;
        p[P_IPMIX] = mix;
    } else if (ty == 7) {
        p[P_ILRATE] = a;
        p[P_ILDEP] = b;
        p[P_ILMIX] = mix;
    } else if (ty == 8) {
        p[P_IHRATE] = a;
        p[P_IHDEP] = b;
        p[P_IHMIX] = mix;
    }
}

/* engine indices the stores name (engines.c ENGINES[]: append-only) */
#define ENGI_PHYS 9u
#define ENGI_DRUM 10u
/* PHYS MODEL DRUM (MODEL 4, before 1.0) -> the DRUM engine, its E values in place: {MODEL, TUNE, TONE, DECY,
 * SNAP, ACC, KICK 0..127, PERC 0..127} -> {MRPH, TUNE, TONE, DECY, NOIS, FM, FOLD, DRV} with the old PERC/KICK
 * packed into the first slots so stored projects stay finite (DRUM-X plays them as MRPH / FOLD). 1 = it was one
 * (its engine is ENGI_DRUM now); projects (project.c) and user presets (upreset.c) */
static int drum_from_phys(uint32_t engine, int16_t *e)
{
    if (engine != ENGI_PHYS || e[0] != 4)
        return 0;
    e[0] = (int16_t)((e[7] < 0 ? 0 : e[7] > 127 ? 127 : e[7]) >> 5);   /* PERC -> MRPH (was KIT index) */
    e[6] = (int16_t)(e[6] >= 64);                                       /* KICK -> FOLD on/off (was PUNCH/ROUND) */
    e[7] = 0;
    return 1;
}

/* SAMPLE SET 4 was PERC, the GM kit; retired after 1.0.2: its index stays
 * (SET / GRAIN SRC 4 is an alias of PIANO). A sound that selected it is the DRUM engine with
 * its default kit (same GM map). projects (proj_perc), user presets (up_migrate), favourites
 * (settings_persist.c). Idempotent. */
#define SMP_SET_PERC 4u
#define SMP_SET_CR78 8u             /* SAMPLE's fitted CR-78 kit (retired: DRUM_P_CR78) */
#define DRUM_KIT_E {64, 64, 70, 64, 64, 0, 0, 0}   /* {MRPH, TUNE, TONE, DECY, NOIS, FM ENV, FOLD, DRV} (DRUM-X) */
static int drum_from_perc(uint32_t engine, int16_t *e)
{
    static const int16_t KIT[8] = DRUM_KIT_E;
    uint32_t i;
    if (engine != ENGI_SAMPLE || e[0] != (int16_t)SMP_SET_PERC)
        return 0;
    for (i = 0; i < 8u; i++)
        e[i] = KIT[i];
    return 1;
}

/* SAMPLE (4) and GRAIN (8) retired: their SET / SRC (P_E0) says which factory sound they load as. The targets
 * are eng_phys.c PHYS_PRESETS' PIANO FLUTE SAX and, SAMPLE's CR78 kit, eng_drum.c DRUM_PRESETS' CR78.
 * Their E values (and the DRUM preset's index) live here so a stored record migrates without the engine tables
 * (upreset.c UP_HOST); eng_phys.c / eng_drum.c use these constants and the preset indices. */
#define PHYS_E_PIANO {5, 64, 64, 64, 0, 0, 0, 0}
#define PHYS_E_FLUTE {6, 64, 64, 64, 0, 0, 0, 0}
#define PHYS_E_SAX {7, 64, 64, 64, 64, 127, 127, 127}
#define DRUM_CR78_E {64, 64, 64, 64, 64, 0, 0, 0}
#define PHYS_P_PIANO 13u            /* PHYS_PRESETS: PIANO (the last three; eng_phys.c asserts it) */
#define PHYS_P_FLUTE 14u
#define PHYS_P_SAX 15u
#define PHYS_P_ICE 18u              /* PHYS_PRESETS: ICY GUITAR, appended after the three retrofitted sounds */
#define PHYS_P_DRY 19u              /* PHYS_PRESETS: DRY STING, appended after ICY GUITAR */
#define DRUM_P_CR78 18u             /* DRUM_PRESETS and DX_KITS: CR78 (both designate it; the pack kits follow) */
/* the track's settings a sound load leaves alone (ui.c apply_preset_to: the mix, ARP, SCL, the sequence
 * parameters, the SLICER). Project sound migrations use it too (project.c proj_preset_sound). */
static inline int param_kept(uint32_t i)
{
    return i == P_LEVEL || i == P_PAN || i == P_MUTE || (i >= P_AMODE && i <= P_SGATE) ||
           (i >= P_SLCR && i <= P_SLDEPTH) || i == P_CHRD || i == P_VOIC || i == P_SQNT;
}
/* d->p[P_E0] (SAMPLE SET / GRAIN SRC) -> *to engine, *pi its preset and e[] that preset's E values.
 * 1 = it was a retired SAMPLE / GRAIN sound; 0 = no (SAMPLE SET 4 is drum_from_perc's). */
static inline int snd_retired_e(uint32_t engine, int16_t *e, uint32_t *to, uint32_t *pi)
{
    static const int16_t PIANO[8] = PHYS_E_PIANO, FLUTE[8] = PHYS_E_FLUTE, SAX[8] = PHYS_E_SAX,
                        CR78[8] = DRUM_CR78_E;
    const int16_t *v;
    uint32_t i;
    if (engine == ENGI_SAMPLE) {
        if (e[0] == (int16_t)SMP_SET_PERC)
            return 0;
        if (e[0] == (int16_t)SMP_SET_CR78) {
            v = CR78; *to = ENGI_DRUM; *pi = DRUM_P_CR78;
        } else if (e[0] == 2) {
            v = FLUTE; *to = ENGI_PHYS; *pi = PHYS_P_FLUTE;
        } else if (e[0] == 3) {
            v = SAX; *to = ENGI_PHYS; *pi = PHYS_P_SAX;
        } else {
            v = PIANO; *to = ENGI_PHYS; *pi = PHYS_P_PIANO;   /* PIANO, TRANH, USR1..3 */
        }
    } else if (engine == ENGI_GRAIN) {
        if (e[0] == 2) {
            v = FLUTE; *to = ENGI_PHYS; *pi = PHYS_P_FLUTE;
        } else if (e[0] == 3) {
            v = SAX; *to = ENGI_PHYS; *pi = PHYS_P_SAX;
        } else {
            v = PIANO; *to = ENGI_PHYS; *pi = PHYS_P_PIANO;   /* PIANO, TRANH, PERC alias, USR1..3 */
        }
    } else {
        return 0;
    }
    for (i = 0; i < 8u; i++)
        e[i] = v[i];
    return 1;
}


/* ------------------------------------------------- voices, engines --- */
enum { V_POLY, V_MONO, V_LEGATO, V_UNISON };   /* P_VOICE */
typedef struct {
    uint8_t note, vel, gate, active;
    uint8_t stage;               /* env: 0 off, 1 attack, 2 decay/sustain, 3 release */
    uint8_t side;                /* SPREAD (fx.c mix_spread): 0 left of PAN, 1 right; set as the voice starts */
    uint8_t gacc;                /* glide: the fraction of a 1/16 st carried (gstep Q8, glide_set and PIT GLD) */
    uint8_t gq8;                 /* 1: gstep is Q8 (glide_set MONO / LEGATO and PIT GLD); 0: integer glide */
    int32_t env;                 /* Q24 */
    int32_t env_out;             /* last control-rate amplitude, Q15 */
    int32_t pitch16, pitch_cur;  /* 1/16 semitone, with glide */
    int32_t gstep;               /* glide TIME mode: 1/16 st per control tick, Q8 for fractional glide (glide_set
                                  * MONO / LEGATO and PIT GLD), 0 = RATE */
    int32_t fine;                /* unison detune: phase increment * (1 + fine / 4096) */
    uint32_t ph[3];
    int32_t s[8];                /* engine state (filters, envs) */
    uint32_t age;
    uint8_t mvel;                /* mod.c: the note-on velocity (before UNISON scaling) and RAND of the note */
    int16_t mrnd;
    uint16_t fin_d;              /* PIT GLD: a new note's fade-in, 1/16 st left (0: none) */
} voice_t;

typedef struct {                 /* per-voice control-rate modulation, computed in voice.c */
    uint32_t inc;                /* phase increment of the base pitch */
    int32_t pitch16;
    int32_t amp0, amp1;          /* Q15 ramp over the block */
    int32_t cutoff;              /* 0..127 << 8 */
    int32_t accent;              /* the velocity accent's part of cutoff: an engine with its own
                                  * velocity brightness (PHYS's ACC) subtracts it */
    int32_t shape;               /* 0..127 << 8 */
    int32_t envq15;              /* env value (for engines that use it as a mod source) */
    int32_t fine;                /* the residual below 1/16 semitone in inc: unison detune, TUNE, bend (1/4096) */
} vmod_t;

typedef struct {
    const char *name;
    int8_t e[8];                 /* P_E0..P_E7 (signed: an interval below the note; every value fits) */
    uint8_t env[4];              /* ATK DEC SUS REL */
    int8_t fenv;                 /* ENV -> FILTER amount (-64..63) */
    uint8_t mono;                /* 1 = MONO (bass / lead), 0 = POLY */
    /* the rest of the patch; each value is stored + 1, 0 = the default */
    uint8_t fx[4];               /* DIST, CHORUS, DELAY, REVERB sends */
} preset_t;
#define FX(d, c, dl, r) .fx = {(d) + 1, (c) + 1, (dl) + 1, (r) + 1}
/* (JIANT V10.6i) a sound's movement: pairs of a common parameter (< P_E0) and its value, -1 ends (the LFO and its DEST,
 * the MOD slots), set after the rest of the preset (ui.c apply_preset_to: preset_mods). DRUM-X's kits have one
 * (eng_drum.c DRUM_MODS), and engine presets such as CRUNCH GTR / DRY STING (eng_drum.c preset_mod: a table of its
 * own, not a field of every preset: the flash is full) */
#define MODS(...) ((const int8_t[]){__VA_ARGS__, -1})
/* the MOD slots' SRC and DEST numbers a preset names (mod.c MS_* / MD_*, checked there) */
enum { PS_LFO = 1, PS_ENV, PS_VEL, PS_KEY, PS_RAND };
enum { PD_PITCH = 1, PD_CUT, PD_SHP, PD_AMP, PD_PAN, PD_DIST, PD_CHO, PD_DLY, PD_REV, PD_LRATE, PD_VIB, PD_E1 };
#define PD_E(k) (PD_E1 + (k))    /* EDIT k (P_E0 + k: 0 the first, as the engine's edit[]) */
/* a MOD slot k (1..4): SRC DEST AMT; the LFO: WAVE, synced to a note value (LS_*: SYNC ON, RATE on that note value)
 * and its depths to PITCH FILTER */
#define MMOD(k, s, d, a) P_M##k##SRC, (s), P_M##k##DST, (d), P_M##k##AMT, (a)
#define MLFO(w, div, pit, flt) P_LWAVE, (w), P_LSYNC, 1, P_LRATE, (div), P_LD_PIT, (pit), P_LD_FLT, (flt)
enum { LW_SIN, LW_TRI, LW_SAW, LW_SQR, LW_SH };          /* P_LWAVE (params.c N_LWAVE) */
/* LFO SYNC ON: RATE's 0..127 split over LSYNC_N note values (params.c LSYNC_NAMES, 0 = 4BAR); the first RATE of b */
#define LSYNC_N 10u
#define LSYNC_RATE(b) (((b) * 128u + LSYNC_N - 1u) / LSYNC_N)
enum { LS_4BAR = LSYNC_RATE(0), LS_1BAR = LSYNC_RATE(2), LS_16TH = LSYNC_RATE(7) };   /* MLFO's div */
/* a sound's p[] stored before 4.3 (project.c proj_lsync, upreset.c up_params): SYNC held the note value k (1..10, 4BAR
 * first); it becomes SYNC ON and RATE on that note value. Other values were never a note value: kept (and fitted) */
static inline int lsync_legacy(int16_t *p)         /* 1 = p held a note value and was converted */
{
    if (p[P_LSYNC] < 1 || p[P_LSYNC] > (int16_t)LSYNC_N)
        return 0;
    p[P_LRATE] = (int16_t)LSYNC_RATE((uint32_t)p[P_LSYNC] - 1u);
    p[P_LSYNC] = 1;
    return 1;
}

struct track;
/* fx.c: the pre-FUN17 list order from P_IORD / P_CHOR / fx_sl_pos (project.c uses it on older loads) */
void fx_order_default(uint16_t iord, int16_t fchor, uint8_t slpos, uint8_t ord[FX_LIST_N]);
/* fx.c: TAPE's source-clock varispeed (MASTER / the CHAIN owner); SEND returns 0 / 1x */
int32_t tape_pitch16_for(const struct track *t);
uint32_t tape_seq_speed_q16(const struct track *t);
typedef struct {                 /* an engine (engines.c ENGINES[]; the eng_*.c files) */
    const char *name;            /* "ANALOG" (PRESETS, the editor) */
    const char *page_title[2];   /* EDIT 1 and EDIT 2 */
    param_desc_t edit[8];        /* P_E0..P_E7 */
    const preset_t *presets;
    uint8_t npresets;
    uint8_t knob[4];             /* HOME: the four parameters on KNOB 1..4 */
    uint8_t poly;                /* voice cap for POLY and UNISON, 0 = NVOICE */
    uint8_t sampled;             /* 1 = plays recorded material (a position, not a phase): voice.c keeps
                                  * no phases over a retrigger, spreads none for UNISON, renders at SUS 0 */
    uint8_t keep;                /* bit k: s[k] is kept when a sounding voice is retriggered (filters) */
    uint8_t oneshot;             /* 1 = hits (DRUM): always POLY, no glide; amp ends its voices (eng_drum.c) */
    void (*note_on)(struct track *t, voice_t *v);
    void (*render)(struct track *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m);
    /* optional (0 = none): the voice amplitude instead of the ADSR curve, once per control tick;
     * gets the ADSR value (Q15, env_tick already ran: it still gates the voice), returns Q15 */
    int32_t (*amp)(struct track *t, voice_t *v, int32_t adsr);
    /* optional: a mode-dependent descriptor of EDIT k (the same range and default as edit[k],
     * another label / value names), 0 = edit[k] */
    const param_desc_t *(*desc)(const struct track *t, uint32_t k);
    /* optional: once per block and part, before its voices (also with no voice sounding) */
    void (*block)(struct track *t);
    /* optional: the note of key k (0 = the lowest) when the engine maps the keys itself, else -1
     * (then the scale keyboard of seq.c kb_map) */
    int32_t (*keys)(const struct track *t, uint32_t k);
    /* 1 = the engine's own envelopes are the voice's amplitude (FM6): voice.c renders it at 1.0 (no ADSR, no
     * velocity; LFO -> AMP, the matrix's AMP and the fades still apply; ENV is 0) and the voice ends when
     * done() says so (once per control tick, before the render), not at the end of the ADSR's release */
    uint8_t ownenv;
    int (*done)(struct track *t, voice_t *v);
    /* bytes of the part's engine memory (engines.c eng_mem, at most ENG_MEM_PART) the engine keeps its state
     * in, 0 = none: a part plays one engine at a time, so they share one region; on a switch to the engine
     * (after the old one's fade) the region is zeroed when another engine had it (eng_mem_claim) */
    uint16_t mem;
} engine_t;

/* ------------------------------------------------- tracks, the song --- */
enum { ST_NOTE, ST_TIE, ST_REST };
#define SF_ACCENT 1u
#define SF_SLIDE 2u
#define SF_RATCH_SH 3u                   /* RATCH, where a pattern record or the wire flags word carries it: the hits
                                          * of a NOTE step - 1 (0..3: x1..x4). The step itself keeps the two bits in
                                          * bit 7 of its velocity and probability bytes */
#define SF_RATCH (3u << SF_RATCH_SH)     /* bits 3..4 of a user preset's pattern flag (4 = tie comes before it) */
#define NLANE 8                  /* drum lanes of a step (DRUM_LANE_NOTE) */
#define KB_SILENT 255u           /* a key that sounds nothing (the kit keybed's other keys, ui_dx.c) */
/* the note each lane plays (KICK SNARE CLAP HATCL HATOP TOM RIM BELL): the grid's hits, the kit keybed and the CR78
 * kit's roots. web/editor.html and projconv.js keep the same table */
static const uint8_t DRUM_LANE_NOTE[NLANE] = {36, 38, 39, 42, 46, 45, 37, 56};
/* the kit keybed (DRUM-X, a SAMPLE drum kit): the first eight white keys are the lanes in DRUM_LANE_NOTE's order, KICK
 * on the first F, every other key silent. Fixed: the octave buttons do not move it (eng_drum.c drum_keys). KIT_KEYS is
 * the same eight, bit k (F G A B C D E F): the keys glow on a kit track (ui_input.c ui_leds) */
#define KIT_KEYS 0x1AD5u
static const uint8_t KIT_KEY_NOTE[27] = {
    36u, KB_SILENT, 38u, KB_SILENT, 39u, KB_SILENT, 42u, 46u, KB_SILENT, 45u,
    KB_SILENT, 37u, 56u, KB_SILENT, KB_SILENT, KB_SILENT, KB_SILENT, KB_SILENT,
    KB_SILENT, KB_SILENT, KB_SILENT, KB_SILENT, KB_SILENT, KB_SILENT, KB_SILENT,
    KB_SILENT, KB_SILENT,
};
typedef struct {                 /* acid-style step: up to 4 notes (POLY), time, accent, slide; drum hits.
                                  * RAM is the FUN15 wire step (project.c proj_pack), 9 bytes, bit for bit:
                                  *   nb[j] = note j | nudge bit j << 7
                                  *   meta  = n | time << 3 | (SF_ACCENT | SF_SLIDE) << 5
                                  *   vel   = vel | ratchet bit 0 << 7
                                  *   hit, acc = acc & hit
                                  *   prob  = probability | ratchet bit 1 << 7
                                  * Accessors below: never index nb or read the ratchet bits directly; the two
                                  * bits are bit 7 of the vel and probability bytes, so write those
                                  * bytes through step_set_ratchet / step_set_vel / step_set_prob_raw. */
    uint8_t nb[4];
    uint8_t n : 3;               /* notes in use, 0 = empty */
    uint8_t time : 2;            /* ST_NOTE / ST_TIE / ST_REST */
    uint8_t flags : 2;           /* SF_ACCENT | SF_SLIDE */
    uint8_t vel : 7;             /* 0..127; bit 7 of the byte is ratchet bit 0 */
    uint8_t hit;                 /* bit l: lane l hits (its GM note, on any engine): the DRUM grid */
    uint8_t acc;                 /* bit l: that hit is accented (velocity 127) */
    uint8_t probability : 7;     /* 0 = legacy 100%; 1..100 = percent, 101 = silent; bit 7 is ratchet bit 1 */
} step_t;
_Static_assert(sizeof(step_t) == 9, "step_t is the 9-byte FUN15 wire step");
_Static_assert(offsetof(step_t, hit) == 6 && offsetof(step_t, acc) == 7,
               "hit and acc at 6/7 put vel in byte 5 and probability in byte 8 (step_set_vel, step_set_prob_raw)");
typedef struct {                 /* a step as formats 1..4 (projects to FUN4) stored it: no hits */
    uint8_t note[4];
    uint8_t n, time, flags, vel;
} step8_t;

/* Probability keeps zero-initialized and legacy patterns at 100%. */
static uint32_t step_chance(const step_t *s) { return !s->probability ? 100u : s->probability <= 100u ? s->probability : 0u; }
/* A 7-bit field store is free to rewrite the whole byte (bit 7 is RATCH: step_ratchet), so the
 * velocity and the probability go through here, and RATCH stays what step_set_ratchet made it. */
static void step_set_prob_raw(step_t *s, uint32_t raw)
{
    uint8_t *b = (uint8_t *)s;
    b[8] = (uint8_t)((b[8] & 0x80u) | (raw & 0x7Fu));
}
static void step_set_vel(step_t *s, uint32_t vel)
{
    uint8_t *b = (uint8_t *)s;
    b[5] = (uint8_t)((b[5] & 0x80u) | (vel & 0x7Fu));
}
static void step_set_chance(step_t *s, uint32_t chance) { step_set_prob_raw(s, chance >= 100u ? 0u : chance ? chance : 101u); }
/* RATCH: a NOTE step plays its notes and hits this many times (1..4), in equal parts of the step; every older
 * pattern holds 0 there, x1. The two bits share the top bit of vel and of probability. */
static uint32_t step_ratchet(const step_t *s)
{
    const uint8_t *b = (const uint8_t *)s;
    return ((b[5] >> 7) | (b[8] >> 6 & 2u)) + 1u;
}
static void step_set_ratchet(step_t *s, uint32_t hits)
{
    uint8_t *b = (uint8_t *)s;
    uint32_t r = hits < 1u ? 0u : hits > 4u ? 3u : hits - 1u;
    b[5] = (uint8_t)((b[5] & 0x7Fu) | ((r & 1u) << 7));
    b[8] = (uint8_t)((b[8] & 0x7Fu) | ((r >> 1) << 7));
}
/* NUDGE (1.2, #162, D98): a step's timing, in 1/NUDGE_DIV of the track's DIV, -8..+7 (half a step early .. 7/16 late);
 * live recording keeps it, SEQ > AUTOMATION's NUDGE rows and DETAIL's NUDGE set it, the track's QUANTIZE
 * OFF (P_SQNT, AUTOMATION's QUANTIZE row) plays it (seq.c seq_tick). On the drum grid, steps held + PRESETS moves
 * those steps in time; on the piano roll, PRESETS moves the note under the cursor (its ties with it).
 * One bit in bit 7 of each note byte (note j has bit j). 0 = on the step: every older pattern. A user preset's
 * pattern kept none (the user preset's 16-step copy is reserved now) */
#define NUDGE_DIV 16
static int32_t step_nudge(const step_t *s)
{
    const uint8_t *b = (const uint8_t *)s;
    uint32_t u = (uint32_t)(b[0] >> 7) | (uint32_t)(b[1] >> 6 & 2u) | (uint32_t)(b[2] >> 5 & 4u) | (uint32_t)(b[3] >> 4 & 8u);
    return (int32_t)(u ^ 8u) - 8;
}
static void step_set_nudge(step_t *s, int32_t v)
{
    uint32_t u = (uint32_t)(v < -8 ? -8 : v > 7 ? 7 : v) & 15u;
    uint8_t *b = (uint8_t *)s;
    uint32_t j;
    for (j = 0; j < 4u; j++)
        b[j] = (uint8_t)((b[j] & 0x7Fu) | ((u >> j & 1u) << 7));
}
/* Step accessors: the 7-bit note and the accent / slide bits, so UI and format code never indexes the bytes.
 * The setters are read-modify-writes of a byte the other fields (n, time, or a nudge bit) share, while the audio
 * ISR records into the same steps (seq.c rec_note / rec_hold): a main-loop edit and an ISR recording of one step
 * at the same instant can lose one of the two field updates. The 11-byte step split those fields over different
 * bytes, so this is the one new race the compact layout brings; the next block re-reads the step either way. */
static uint32_t step_note(const step_t *s, uint32_t j) { return s->nb[j] & 0x7Fu; }
static void step_set_note(step_t *s, uint32_t j, uint32_t v)
{
    s->nb[j] = (uint8_t)((s->nb[j] & 0x80u) | (v > 127u ? 127u : v));   /* keep a nudge bit, clamp the note */
}
static uint32_t step_fl(const step_t *s) { return s->flags; }
static void step_set_fl(step_t *s, uint32_t fl) { s->flags = (uint8_t)(fl & (SF_ACCENT | SF_SLIDE)); }
#define MOTION_MAX 255u          /* RAM records (motion_store_t.count is a byte); a FUN21 project saves every one */
#define MOTION_FILE_MAX_128 128u /* the pre-release FUN10..FUN12 block with np<=111: 128 records of 3 bytes */
#define MOTION_FILE_MAX_V10 110u /* FUN10 disk: 4+110*3=334; +2 B/track for P_IORD left 2 B before FM6 */
#define MOTION_FILE_MAX_V11 78u  /* FUN11 disk: 4+78*3=238; frees 96 B for the DRUM-X kit (project.c PROJ_DX_*) */
#define MOTION_FILE_MAX_V15 72u  /* FUN12..FUN15 disk: 4+72*3=220; 18 B for SCALE LOCK + pad before CRV */
#define MOTION_FILE_MAX_BODY 88u /* FUN16..FUN19 in-body wire: chain repack freed 48 B for 16 records */
#define MOTION_FILE_APPEND_MAX 40u /* FUN20 first append at 3824 (records 89..128); lane stays at 3944 */
#define MOTION_FILE_SPARE_MAX 20u  /* FUN20 spare after mark+lane_tgt (3986..): records 129..148; the matrix's
                                   * slots 5..8 take the rest (project.c PROJ_MX_OFF) */
#define MOTION_FILE_SPARE_MAX_V20 27u   /* .. a FUN20 file written before them: records 129..155 */
#define MOTION_FILE_TAIL_MAX (MOTION_MAX - MOTION_FILE_MAX_BODY - MOTION_FILE_APPEND_MAX - MOTION_FILE_SPARE_MAX)
                                   /* 107: FUN21's tail after the name's old place (project.c PROJ_MOTION_TAIL_OFF):
                                    * records 149..255 */
#define MOTION_FILE_MAX MOTION_MAX /* a FUN21 save keeps every record */
#define MOTION_FILE_MAX_V20 (MOTION_FILE_MAX_BODY + MOTION_FILE_APPEND_MAX + MOTION_FILE_SPARE_MAX_V20) /* 155: a FUN20
                                    * load takes (148 since the matrix's slots 5..8) */
/* Four tracks x64 steps fit one byte. Track values are -64..127; FX TIME retains exact milliseconds in RAM.
 * param: the P_* or MFX_* id (<128), bit 7 (MOTION_LOCK, 1.1) a parameter lock: the value
 * sounds on that step only and goes back after it (motion.c motion_step); without it an automation event, the
 * value holds until another one changes it. One record per (track, step, id), of either kind */
#define MOTION_LOCK 0x80u
/* Motion-only targets reuse ids excluded from track automation. They never index p[]. */
enum { MFX_TIME = P_M1SRC, MFX_FB, MFX_COLOR, MFX_SIZE, MFX_DAMP };
#define MFX_PARAM(id) ((id) >= MFX_TIME && (id) <= MFX_DAMP)
/* TAPE SPEED / WOW are global settings; motion reaches them through two real ids excluded from automation
 * (P_TAPEMIX is otherwise unused, P_LSMOOTH is the LFO S&H smoothing). Their motion meaning is fx_target_ptr's. */
enum { MFX_TSPEED = P_TAPEMIX, MFX_TWOW = P_LSMOOTH };
#define MFX_TAPE(id) ((id) == MFX_TSPEED || (id) == MFX_TWOW)
/* The PITCH page live bend, automation-only, stored in 1/16 semitones -32..32. Its id is the inert FM1 ATK slot on a
 * non-FM6 track (as MFX_TIME reuses a matrix id); motion_capture never turns an editor's P_FM1_ATK write into one. */
#define MFX_BEND P_FM1_ATK
#define MFX_ALL(id) (MFX_PARAM(id) || MFX_TAPE(id))
#define MSEQ_PITCH 127u                  /* lock-only (3.2): a step's chromatic semitone offset; never indexes p[] */
/* The id spaces around a track's p[] (which holds P_COUNT real parameters):
 *   MSEQ_PITCH (127)      the step's chromatic PITCH: motion only, always stored with MOTION_LOCK
 *   MFX_TIME..MFX_DAMP    aliases of P_M1SRC..: the shared delay / reverb controls as motion and UI targets; that
 *                         meaning is reached through fx_target_ptr (song.g or a bus), not as t->p[] slots
 *   EV_VEL..EV_RATCH      AUTOMATION's VEL / NUDGE / CHANCE / RATCH rows (ui_events.c, 0xFB..0xFE)
 *   PG_STRUM / PG_STROKE  CHORD's sweep rate / stroke cards (params.c, 0xFC..0xFD). Those bytes are also EV_NUDGE /
 *                         EV_CHANCE: a number is only read through the table of its own space.
 * param_id_known: the id spaces a motion record or AUTOMATION row may name, a real P_* id or the lock-only
 * PITCH. motion_param() still decides which real ones may be stored. The EV / PG numbers are UI rows. */
static inline int param_real(uint32_t id) { return id < P_COUNT; }
static inline int param_lock_only(uint32_t id) { return id == MSEQ_PITCH; }
static inline int param_auto_only(uint32_t id) { return id == MFX_BEND; }
static inline int param_id_known(uint32_t id) { return param_real(id) || param_lock_only(id); }
#define MOTION_ID(e) ((uint32_t)(e)->param & 0x7Fu)
typedef struct { uint8_t place, param; int16_t value; } motion_event_t;
typedef struct { uint8_t place, param, value; } motion_file_event_t;
typedef struct { uint8_t count, on, rsv[2]; motion_event_t event[MOTION_MAX]; } motion_store_t;
_Static_assert(sizeof(motion_store_t) == 1024u, "motion RAM layout (255 records, exact FX values)");
_Static_assert(sizeof(motion_file_event_t) == 3u, "motion disk record preserves capacity");
#define MOTION_FILE_SIZE_128 (4u + MOTION_FILE_MAX_128 * sizeof(motion_file_event_t))
#define MOTION_FILE_SIZE_V10 (4u + MOTION_FILE_MAX_V10 * sizeof(motion_file_event_t))
#define MOTION_FILE_SIZE_V11 (4u + MOTION_FILE_MAX_V11 * sizeof(motion_file_event_t))
#define MOTION_FILE_SIZE_V15 (4u + MOTION_FILE_MAX_V15 * sizeof(motion_file_event_t))
/* the in-body motion block stays 88 records so DX/FM6 offsets stay frozen; 89..128 live in the first append,
 * 129..148 in the spare after the punch-in mark (project.c; 129..155 in a FUN20 file written before the matrix's
 * slots 5..8), 149..255 in FUN21's tail. */
#define MOTION_FILE_SIZE (4u + MOTION_FILE_MAX_BODY * sizeof(motion_file_event_t))
#define MOTION_FILE_APPEND_SIZE (MOTION_FILE_APPEND_MAX * sizeof(motion_file_event_t))  /* 120 */
#define MOTION_FILE_SPARE_SIZE (MOTION_FILE_SPARE_MAX * sizeof(motion_file_event_t))    /* 60 */
#define MOTION_FILE_SPARE_SIZE_V20 (MOTION_FILE_SPARE_MAX_V20 * sizeof(motion_file_event_t))   /* 81 */
#define MOTION_FILE_TAIL_SIZE (MOTION_FILE_TAIL_MAX * sizeof(motion_file_event_t))    /* 321 */
_Static_assert(MOTION_FILE_SIZE_128 == 388u, "pre-release FUN10..FUN12 motion disk layout");
_Static_assert(MOTION_FILE_SIZE_V10 == 334u, "FUN10 motion disk layout");
_Static_assert(MOTION_FILE_SIZE_V11 == 238u, "FUN11 motion disk layout (kit before FM6)");
_Static_assert(MOTION_FILE_SIZE_V15 == 220u, "FUN12..FUN15 motion disk layout (SCALE LOCK before CRV)");
_Static_assert(MOTION_FILE_SIZE == 268u, "FUN16..FUN20 in-body motion (88 records, packed chain)");
_Static_assert(MOTION_FILE_APPEND_SIZE == 120u && MOTION_FILE_SPARE_SIZE == 60u && MOTION_FILE_TAIL_SIZE == 321u &&
               MOTION_FILE_SPARE_SIZE_V20 == 81u && MOTION_FILE_MAX_V20 == 155u, "FUN20 append + spare, FUN21 tail");
/* P_QUANT (MAP). Stored values stay append-only; the UI shows 1 as CURR (per track) and 4 as ALL
 * (every track follows ROOT/SCL while it is on). QN_CURR is the shared mode here. */
enum { QN_OFF, QN_ALL, QN_KBD, QN_SEQ, QN_CURR };
/* The old song's chain bytes in a project record: written as zeros and skipped on load. Only their sizes matter
 * (the record layout keeps the same place and extent). */
#define CHAIN_WIRE9_SIZE 36u             /* FUN6..FUN9: 4 + 16 x (slot, repeat) */
#define CHAIN_WIRE15_SIZE 84u            /* FUN10..FUN15: 4 + 16 x (4 slot bytes + repeat) */
#define CHAIN_WIRE16_SIZE 36u            /* FUN16+: 4 + 16 x (4 x 3 bits + (repeat-1) x 4 bits), a row 2 bytes */
_Static_assert(CHAIN_WIRE15_SIZE == 84u, "the old song's FUN10..FUN15 chain wire");
_Static_assert(CHAIN_WIRE16_SIZE + (MOTION_FILE_SIZE - MOTION_FILE_SIZE_V15) == CHAIN_WIRE15_SIZE,
               "FUN16: the packed chain pays for the 16 more motion records");

/* GENERATION's per-track controls; LEN uses the existing sequencer P_SLEN. */
typedef struct {
    uint8_t density[3];          /* KICK / SNARE / HAT percentages, 0..100 */
    uint8_t x, y;                /* original Grids map coordinates, 0..255 */
    uint8_t chaos;               /* variation percentage, 0..100 */
} generation_t;
_Static_assert(sizeof(generation_t) == 6u, "GENERATION controls occupy six bytes");
static const generation_t GENERATION_DEFAULT = {{50, 50, 50}, 128, 128, 0};

typedef struct track {
    int16_t p[P_COUNT];
    uint8_t engine, preset;      /* engine: what the audio ISR renders */
    uint8_t eng_req;             /* engine the UI asked for (the ISR switches at a block start) */
    uint8_t user;                /* user preset slot + 1 the sound came from (UI), 0 = none */
    voice_t v[NVOICE];
    /* LFO */
    uint32_t lfo_ph;
    int32_t lfo_val;             /* Q15 */
    int32_t lfo_fade;            /* Q15 ramp after note-on */
    uint32_t lfo_rnd;
    int16_t lfo_prev;            /* the S&H value of the cycle before (mod.c SLEW glides from it to lfo_rnd's) */
    /* keyboard / arp input: held notes in press order */
    uint8_t held[16];
    uint8_t nheld;
    uint8_t arp_phys;            /* keys physically held for the arp */
    uint8_t latched;             /* HOLD: keep notes after release */
    /* arp runtime */
    uint32_t arp_pos;            /* q8 samples into the current arp step */
    uint32_t arp_idx;
    uint8_t arp_note;            /* sounding arp note, 0 = none */
    uint8_t arp_walk;            /* WALK: the place in the note list it stands on */
    uint8_t arp_ch[15];          /* CHORD / DRONE: other notes with arp_note (up to 16), 0 = none */
    uint32_t arp_off;            /* q8 sample time of its note-off */
    /* sequencer */
    step_t step[NSTEP];
    uint32_t seq_pos;            /* q8 samples into the current step */
    uint16_t seq_idx;
    uint8_t seq_notes[4 + NLANE];   /* sounding seq notes (the step's notes, then its hits) */
    uint8_t seq_n;
    uint8_t seq_hold;            /* last step slides: keep the notes until the next step */
    uint8_t slide_glide;         /* next legato note glides (slide) */
    uint8_t rat_left;            /* RATCH: repeats of the playing step still to come (seq.c seq_ratchet) */
    uint32_t seq_off;
    uint8_t rskip_idx;           /* live recording put notes into the step about to play: */
    uint8_t rskip_n, rskip[NLANE];   /* do not trigger them again there (they sound already) */
    /* NUDGE (QUANTIZE OFF, seq.c seq_tick): a step plays at its start + its nudge. Latched as a step starts: */
    uint32_t nd_late;            /* the step playing now plays at this seq_pos + 1 (0: it played) */
    uint32_t nd_early;           /* the next step plays early, at this seq_pos + 1 of this one (0: on its start) */
    uint8_t nd_fired;            /* that step + 1 once it played early (its start then plays nothing), 0 = none */
    /* live recording of held notes (seq.c rec_hold): the steps they are held into become TIEs */
    uint8_t rh_n, rh_note[4];    /* recorded notes still held, 0 = none */
    uint8_t rh_start;            /* the step they were recorded into */
    uint8_t rh_ties;             /* TIE steps written after it */
    uint8_t rh_last;             /* the last of them; rh_bak: what it held (an early release puts it back) */
    step_t rh_bak;
    /* mono */
    uint8_t mono_stack[8];
    uint8_t nmono;
    uint8_t mono_note;           /* note the MONO / LEGATO / UNISON voice(s) play, 0 = none */
    uint8_t rr;                  /* POLY ROTATE: next voice to try */
    /* PIT GLD (voice.c / seq.c): this block's live note-ons, then the chord they became. Runtime only. */
    uint8_t lcp_n, lcp_note[8], lcp_vel[8];   /* collected in the block, paired once at its end */
    uint8_t lc_n, lc_note[8], lc_up;          /* the live chord sounding: its notes, bit per released note */
    uint32_t lc_off;             /* samples until the released notes let go (one 1/8; 0 none) */
    /* mix runtime */
    int32_t peak;
    int32_t dist_hp, dist_lp1, dist_lp2;   /* DIST insert state (fx.c) */
    uint8_t tail;                /* blocks to mix after the last voice (the DIST / INSERT tail) */
    uint8_t ins_run;             /* the INSERT still sounds (fx.c track_insert: its wet share above 0) */
    /* punch-in MIDI (pfx.c): ISR only, never saved */
    uint8_t pfx;                 /* PFX_* */
    int16_t pfx_pit;             /* OCT- / OCT+: 1/16 semitones on every voice */
    int16_t pfx_rpit;            /* RANDOM: the next note's offset (1/16 semitones) */
    uint8_t pfx_half;            /* 1/2 TEMPO: the odd sample carried; pfx_rs: let go, resync */
    uint8_t pfx_rs;
    uint16_t pfx_idx0;           /* where 1/2 TEMPO was pressed (step, samples into it) */
    uint32_t pfx_pos0, pfx_el;
    uint8_t pfx_ln[4], pfx_lv[4], pfx_lnn;   /* last notes struck together (STUTTER / ARP) */
    uint32_t pfx_lblk;           /* block they were struck in */
    uint8_t pfx_sn[4], pfx_snn;  /* notes a repeat holds now */
    uint8_t pfx_si;              /* ARP: the next of them */
    uint32_t pfx_sc;             /* samples since the last repeat */
    /* MAP = ALL's stash: ROOT / SCL restored when ALL ends (project.c FUN12+) */
    int16_t scl_stash[3];        /* ROOT / SCL (the third slot stays for older files) */
    uint8_t scl_stash_ok;        /* 1: scl_stash holds values from before a lock overwrite */
    uint8_t fx_sl_pos;           /* EFFECTS INS_SLCR list slot 0..8; RAM until FUN14 (default 8) */

    generation_t generation;
    int16_t lfo_sm;              /* WAVE S&H with SMOOTH on (voice.c track_lfo_end) */
    uint8_t mo_cur;              /* ANALOG MORPH as this block plays it (0..127, slewed from P_MORPH); this byte
                                  * and rsv_c1 below are the pads that keep track_t a multiple of 16 */
    int16_t armp, aholdp;        /* P_AMODE / P_AHOLD as last seen by the ISR */
    int16_t ahold_sv;            /* HOLD before DRONE forced it on (restored on leave) */
    /* engine switch (voice.c engine_block): the old engine's voices fade out, then it switches */
    uint8_t xf_on, xf;           /* fading; blocks of the fade still to render */
    int16_t pe_old[8];           /* P_E0..P_E7 of the sounding engine: the fade renders with these */
    uint8_t xp_n, xp_note[4], xp_vel[4];   /* note-ons during the fade, played on the new engine */
    /* modulation matrix (mod.c): MIDI performance controllers of the track's channel, 0..127 */
    uint8_t mw, at;              /* CC1 mod wheel, channel aftertouch */
    uint8_t ex_off;              /* 127 - CC11 expression (0: full, the MIDI default) */
    uint8_t m_vel, m_key, m_vi;  /* the latest note-on: velocity, note, voice index (per-block destinations) */
    uint8_t sp_alt;              /* SPREAD: the side the next voice starts on (alternating, voice.c voice_start) */
    int16_t m_rnd;               /* .. its RAND */
    int32_t m_env;               /* the amp envelope of voice m_vi, last block (Q15) */
    int16_t mx[4][3];            /* matrix slots 5..8 (SRC, DST, AMT): P_COUNT is full, so they live here; read and
                                  * written through MOD_ROW (below), saved by project.c / upreset.c, part of the sound */
    /* the second core (fx.c mix_block): what a part's render keeps of its own (was shared scratch, one part at a time) */
    uint32_t esync_k[3];         /* ATK's step, DEC's and REL's coefficient (Q16; voice.c esync_coef / env_tick) */
    uint8_t spread_on;           /* SPREAD while this part renders (voice.c / fx.c mix_part) */
    uint8_t lfo_wrap;            /* the LFO's phase wrapped this block (track_lfo_adv) */
    int16_t plk_pit;             /* the step's PITCH value (MSEQ_PITCH), semitones, absolute over TRN (seq.c) */
    uint8_t plk_fit;             /* 1: this step has a PITCH lock (0: none), so a value of 0 still overrides TRN */
    int8_t bend_auto;            /* MFX_BEND as it sounds: 1/16 semitones, -32..32 */
    uint8_t bend_fit;            /* 1: a BEND event is in effect */
    uint8_t rsv_c1[11];          /* sizeof(track_t) a multiple of 16 */
} track_t;
enum { PFX_RND = 1, PFX_HALF = 2, PFX_REP = 4, PFX_DEC = 8, PFX_ATK = 16, PFX_X2 = 32 };   /* (track_t.pfx) */
/* P_ALLOC's sweep: legacy ROT/REUSE (0/1) are OFF; else 2 + (rate - 1) * 3 + stroke.
 * Rate 1..7, stroke 0 DOWN / 1 UP / 2 ALT. Bit 5 is PIT GLD (chord glide), not part of the sweep. */
#define CGLD_BIT 0x20u
static inline int cgld_on(const track_t *t) { return (t->p[P_ALLOC] & (int16_t)CGLD_BIT) != 0; }
static inline void cgld_set(track_t *t, int on)
{
    t->p[P_ALLOC] = (int16_t)((t->p[P_ALLOC] & ~(int16_t)CGLD_BIT) | (on ? (int16_t)CGLD_BIT : 0));
}
static inline uint32_t sweep_rate(const track_t *t)
{
    uint32_t v = (uint32_t)t->p[P_ALLOC] & 31u;
    return v > 1u ? (v - 2u) / 3u + 1u : 0u;
}
static inline uint32_t sweep_stroke(const track_t *t)
{
    uint32_t v = (uint32_t)t->p[P_ALLOC] & 31u;
    return v > 1u ? (v - 2u) % 3u : 0u;
}
static inline int16_t sweep_pack(uint32_t rate, uint32_t stroke)
{
    return (int16_t)(rate ? 2u + (rate - 1u) * 3u + (stroke % 3u) : 0u);
}
/* the audio ISR indexes trk[] with a multiply by a small immediate and a shift while the size is a multiple of 16; 1.5's
 * new track parameters (the INSERT, the filter TYPE, ENV SYNC) and state would make it no multiple (the constant
 * loaded first: +3 % on the ISR's static cost, target_budget.py): one pad, rsv_sz, keeps it */
_Static_assert(sizeof(track_t) % 16u == 0, "track_t: a multiple of 16 bytes (a cheap trk[] index on the target)");
#define NMSLOT 8u
#define NMSLOT_P 4u                                              /* slots 1..4: the track parameters P_M1SRC.. */
enum { MF_SRC, MF_DST, MF_AMT };                                 /* a slot's fields, in P_M1SRC order */
/* matrix slot k (0..7) of track t: its three fields, MOD_ROW(t, k)[MF_SRC] .. [MF_AMT]; every reader and writer
 * of a slot goes through here (const when t is). Slots 1..4 are the parameters P_M1SRC..P_M4AMT (wire ids 49..60,
 * projects and presets by count); 5..8 are track_t.mx, outside p[] (P_COUNT is full). Both take
 * TP[P_M1SRC + f]'s range */
#define MOD_ROW(t, k) ((k) < NMSLOT_P ? &(t)->p[P_M1SRC + 3u * (k)] : (t)->mx[(k) - NMSLOT_P])

typedef struct {
    int16_t g[G_COUNT];
    uint8_t playing, seq_mode;
    uint8_t grid;                /* 1: the keys are the DRUM grid (ui.c grid_on): only the lane keys play (seq.c);
                                  * 2: NAME (ui_name.c): no key plays */
    uint8_t rec;                 /* live recording armed: bit per track */
    uint8_t sel;                 /* selected track 0..NTRK-1: keys, pages, editor */
    int8_t octave;
    int16_t batt_raw;            /* smoothed ADC ch3 (battery divider), 0 = not read yet; 12 bits */
    uint32_t tick;               /* sub-blocks since play */
    uint32_t cpu_q8;             /* audio ISR load, 1/256 */
    uint32_t master_q12;
} song_t;

static track_t trk[NTRK];        /* the instrument: four parts */
static uint8_t fx_order_tbl[NTRK][FX_LIST_N];   /* EFFECTS list order (FUN17 wire in the FM6 high bits) */
/* MASTER in the EFFECTS list: one track owns each stage (index+1, 0 = none; TAPE included). Inserts run
 * beside their per-track CHAIN / SEND; the shared buses are exclusive. The owner's list order is the
 * master chain's order (fx_master_order_tr). Persisted in FUN18. */
static uint8_t fx_master_tr[FX_LIST_N];
static uint8_t fx_master_order_tr;
static inline int fx_master_owned(uint32_t st, uint32_t tr)
{
    return st < FX_LIST_N && fx_master_tr[st] == (uint8_t)(tr + 1u);
}
static song_t song;
/* the kit's audition (ui.c dx_keys_on: the selected DRUM-X track's SOUND / TONE / MOVEMENT pages): the morph the
 * edited sound's hits play. KIT_AUD_KIT (255): P_E0 as stored; else the lane it is for in bits 1..3 and the side in
 * bit 0 (0 A, 127 B), so one byte carries both and the render's test is a shift and a compare. F# G# A# set it
 * (ui_input.c), and it follows the sound edited (ui_dx.c); off those pages, or MRPH turned, it is KIT_AUD_KIT again;
 * the project never stores it (eng_drum.c drum_render) */
#define KIT_AUD_KIT 255u
static volatile uint8_t kit_audition = KIT_AUD_KIT;
#define KIT_AUD(lane, side) ((uint8_t)(((lane) & 7u) << 1 | ((side) ? 1u : 0u)))
#define kit_aud_lane(a) ((a) >> 1)                        /* the lane it is for (DV_*) */
#define kit_aud_side(a) ((a) & 1u)                        /* 0: the A patch, 1: the B */
#define TSEL (&trk[song.sel])    /* the selected track */
/* The shared SEND knobs, per part (the second core renders parts at once: fx.c mix_block). mod.c mod_begin
 * fills one copy with fx_bus_trk.p and the DLY / REV bus settings of song.g, then writes the matrix's values
 * into it; the part's DSP reads the copy (mod.c mod_target_ptr, fx.c ins_param_src, slicer.c sl_run_send), so
 * two parts never write or read the same knobs and each sees its own modulation, as they did when the renders
 * ran one after another. Nothing outside a render touches the copies; the real knobs stay the UI's, motion's
 * and the bus DSP's (fx_buses after the parts). p[] is first, as track_t's: the DSP functions take a track_t
 * and read its p[] (a cast of the copy). */
typedef struct {
    int16_t p[P_COUNT];
    int16_t g[7];              /* MFX_TIME..MFX_DAMP, then TAPE SPEED / WOW */
} bus_knobs_t;
static bus_knobs_t fx_bus_trk;   /* SEND knobs in .p[] only; cast to track_t* like bus_knobs */
static bus_knobs_t bus_knobs[C1_NP];
static uint8_t bus_knobs_on[C1_NP];         /* 1: this part's copy is its render's view (mod_begin) */
_Static_assert(__builtin_offsetof(track_t, p) == 0 && __builtin_offsetof(bus_knobs_t, p) == 0 &&
               sizeof ((track_t *)0)->p == sizeof ((bus_knobs_t *)0)->p,
               "bus_knobs_t.p overlays track_t.p (the DSP reads the cast copy)");
/* the knobs a part's render reads: its copy while the matrix modulates shared ones, else the real */
static const track_t *bus_knobs_track(const track_t *t)
{
    return bus_knobs_on[C1_PI(t)] ? (const track_t *)&bus_knobs[C1_PI(t)] : (const track_t *)&fx_bus_trk;
}

/* SLICER ownership (G_SLOWN). Legacy exclusive owner is still readable until sl_own_sanitize. */
static void sl_own_sanitize(void)
{
    int32_t v = song.g[G_SLOWN];
    if (v >= 0 && v <= (int32_t)NTRK) {
        if (v == 0)
            song.g[G_SLOWN] = (int16_t)((1u << NTRK) - 1u);   /* all SEND */
        else
            song.g[G_SLOWN] = (int16_t)(((1u << NTRK) - 1u) ^ (1u << (uint32_t)(v - 1)));
    } else if (v < 0 || v > (int16_t)((1u << NTRK) - 1u))
        song.g[G_SLOWN] = (int16_t)((1u << NTRK) - 1u);
}
static int sl_trk_send(const track_t *t)
{
    int32_t v = song.g[G_SLOWN];
    uint32_t tr = (uint32_t)(t - trk);
    if (fx_master_tr[INS_SLCR])
        return 0;
    if (v >= 0 && v <= (int32_t)NTRK)
        return v == 0;                                   /* legacy: only all-SEND; else CHAIN/USED */
    return (v & (int32_t)(1u << tr)) != 0;
}
static int sl_trk_chain(const track_t *t)
{
    int32_t v = song.g[G_SLOWN];
    uint32_t tr = (uint32_t)(t - trk);
    if (fx_master_tr[INS_SLCR])
        return 0;
    if (v >= 0 && v <= (int32_t)NTRK)
        return v == (int32_t)(tr + 1u);
    return !(v & (int32_t)(1u << tr));
}
static int sl_trk_used(const track_t *t)
{
    int32_t v = song.g[G_SLOWN];
    if (fx_master_tr[INS_SLCR])
        return 1;
    if (v >= 1 && v <= (int32_t)NTRK)
        return v != (int32_t)((t - trk) + 1u);            /* legacy exclusive owner */
    return 0;                                            /* mask form: never USED */
}

/* SWING of a track's step clock: the track's own plus the global one, at most 100 (#31). The sequencer
 * (seq.c step_samples) and the SLICER (slicer.c sl_enter) both time steps with it. At 100 the even
 * steps are 1.4 x the straight length and the odd ones 0.6 x. */
#define SWING_MAX 100
static inline int32_t track_swing(const track_t *t)
{
    int32_t sw = t->p[P_SSWING] + song.g[G_SWING];
    return sw < 0 ? 0 : sw > SWING_MAX ? SWING_MAX : sw;
}
/* the length of step idx of a straight length `base`, swung: even steps longer, odd ones shorter */
static inline uint32_t swing_step_len(const track_t *t, uint32_t base, uint32_t idx)
{
    int32_t sw = track_swing(t) * (int32_t)base / 250;
    return base + (uint32_t)((idx & 1u) ? -sw : sw);
}

/* ----------------------------------------------------------- system --- */
#define RING_PUBLISH() __asm__ volatile("" ::: "memory")   /* slot store before the index update */
static volatile uint32_t fm1_ms;  /* milliseconds since boot (TIMER4-based, TIMER5 ISR in main.c) */
/* KNOB ACCEL (ui_input.c accel, panel.c's CC out): the multiplier is ACC_RATE / ms per detent, and a gap of
 * ACC_GAP ms or more starts a new turn. DTIME_ACC_RATE is the tighter one of the free-ms delay (range > 512). */
#define ACC_GAP 60u
#define ACC_RATE 80u
#define DTIME_ACC_RATE 50u
/* boot-loop guard (main.c): two boots in a row that die in the first 30 s -> UBOOT */
#define BOOTGUARD_MAGIC 0x42475244u
struct { uint32_t magic, failed, pending; } bootguard __attribute__((section(".noinit")));
