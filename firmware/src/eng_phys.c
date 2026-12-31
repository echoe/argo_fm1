/* SPDX-License-Identifier: GPL-3.0-only */
/* MODAL (in PHYS's slot 9): modal resonator banks, no delay lines anywhere.
 * The DSP is the px_modal/px_memb bank in phys_dsp.c (DaisySP's ModalVoice/
 * Rings resonator, MIT): 12 band-pass SVF modes struck by an impulse through
 * a low-pass, or sustained by random Dust hits (BOW > 0). Per-voice state is
 * one px_modal_t (~116 B); models differ only in their mode-ratio table,
 * so BELL/BAR/PLATE/STRNG below are built by modal_family_block() in this
 * file, reusing the exciter, Q and SVF helpers from phys_dsp.c.
 *
 * MODEL values are stored: append only (the slot-3 SYMP value is retired
 * and falls back to MODAL, as in the MODAL/MEMB-only build).
 *   E0 MODEL  MODAL STRNG MEMB SYMP BELL BAR PLATE
 *   E1        STRC (MODAL/STRNG) HARM (MEMB) INHM (BELL) TUNE (BAR) RECT (PLATE)
 *   E2 BRIT   exciter cutoff + high-mode Q (ENV/LFO -> FLT adds)
 *   E3 DAMP   decay: mode Q (127 rings on)
 *   E4 POS    strike position (mode gains ~ cos(2 pi pos i)); STRNG: pluck
 *             position along the string, 0.08..0.38 (gains ~ sin(k pi x)/k)
 *   E5 ACC    accent at full velocity (brighter, longer, louder strike)
 *   E6 BOW    sustain level by random hits (MEMB: BEND pitch drop, STRNG too)
 *   E7 EXC    exciter (mallet/pick) mixed into the output
 *
 * BELL: ratios blend INHM 0 -> harmonic half-steps (0.5 1 1.5 ...) to a
 * church bell (hum prime tierce quint nominal 2.74 3 3.36 4.07 ...).
 * BAR: TUNE 0 -> free-free bar (1 2.76 5.40 8.93 ...), 127 -> tuned bar
 * (1 4 10 ... marimba/vibraphone arch tuning).
 * PLATE: simply-supported square plate (modes ~ m^2+n^2, degenerate pairs
 * at 2.5 5 6.5 8.5); RECT splits the pairs (0 at RECT=64, the square plate).
 * STRNG: harmonic modes with stiff-string stretch k sqrt(1+B k^2), plucked.
 * Presets hold SUS=127 so the modes' own decay is heard; REL damps on key-off. */
#include "phys_dsp.c" /* px_modal_*, px_memb_block (MIT, DaisySP port).
                         phys_symp.c is no longer included: nothing uses it. */

enum { MM_MODAL, MM_STRNG, MM_MEMB, MM_SYMP, MM_BELL, MM_BAR, MM_PLATE, MM_COUNT };
#define MODAL_POLY 4 /* px_modal_t is ~116 B a voice; drop to 3 or 2 if CPU bites */

/* a project or user preset saved before 1.0 (MODEL 2 was DUST): its E values as today's.
 * Only called on ver==1 presets / pre-PROJ_PHYS projects, so a current MEMB value of 2 never reaches it. */
static void phys_legacy(int16_t *e)
{
    if (e[0] == 2) { /* DUST -> MODAL bowed (random hits into resonators) */
        e[0] = MM_MODAL;
        e[6] = 64; /* BOW */
    }
}

/* the model a stored value plays (retired SYMP falls back to MODAL) */
static uint32_t modal_effective(int32_t raw)
{
    switch (raw) {
    case MM_MODAL: case MM_STRNG: case MM_MEMB:
    case MM_BELL: case MM_BAR: case MM_PLATE:
        return (uint32_t)raw;
    default:
        return MM_MODAL;
    }
}

static uint32_t modal_model_of(const track_t *t)
{
    return modal_effective(t->p[P_E0]);
}

typedef struct {
    uint8_t model;  /* MM_* (effective) the state is set up for */
    px_modal_t m;
} modal_slot_t;     /* 120 B a voice */

ENG_MEM_FITS("PHYS", sizeof(modal_slot_t) * MODAL_POLY); /* 480 B: never sizes the pool */

static const char *const N_MODAL_MODEL[] = {"MODAL", "STRNG", "MEMB", "SYMP", "BELL", "BAR", "PLATE"};

static const param_desc_t MODAL_D_HARM = {"HARM", F_PCT, 0, 127, 64, 0, 0};
static const param_desc_t MODAL_D_BEND = {"BEND", F_PCT, 0, 127,  0, 0, 0};
static const param_desc_t MODAL_D_INHM = {"INHM", F_PCT, 0, 127, 80, 0, 0};
static const param_desc_t MODAL_D_TUNE = {"TUNE", F_PCT, 0, 127, 96, 0, 0};
static const param_desc_t MODAL_D_RECT = {"RECT", F_PCT, 0, 127, 64, 0, 0};
static const param_desc_t *const MODAL_DESC[MM_COUNT][8] = {
    [MM_MEMB]  = {0, &MODAL_D_HARM, 0, 0, 0, 0, &MODAL_D_BEND, 0},
    [MM_BELL]  = {0, &MODAL_D_INHM, 0, 0, 0, 0, 0, 0},
    [MM_BAR]   = {0, &MODAL_D_TUNE, 0, 0, 0, 0, 0, 0},
    [MM_PLATE] = {0, &MODAL_D_RECT, 0, 0, 0, 0, 0, 0},
};

static const param_desc_t *modal_desc(const track_t *t, uint32_t k)
{
    return k < 8u ? MODAL_DESC[modal_model_of(t)][k] : 0;
}

static modal_slot_t *modal_slot_of(track_t *t, voice_t *v)
{
    uint32_t i;
    if (t < &trk[0] || t >= &trk[NPART])
        return 0;
    i = (uint32_t)(v - t->v);
    return i < MODAL_POLY ? (modal_slot_t *)ENG_MEM(t - trk) + i : 0;
}

static void modal_reset(modal_slot_t *S, uint32_t md)
{
    uint32_t seed = S->m.rng; /* keep the sequence running across resets */
    memset(S, 0, sizeof *S);
    S->model = (uint8_t)md;
    S->m.rng = (seed ? seed : rng()) | 1u;
}

static void modal_note_on(track_t *t, voice_t *v)
{
    modal_slot_t *S = modal_slot_of(t, v);
    uint32_t md = modal_model_of(t);
    if (!S)
        return;
    if ((!v->env && !v->env_out) || S->model != md) /* fresh voice: from rest */
        modal_reset(S, md);
    S->m.trig = 1; /* a retrigger strikes the ringing body again */
}

/* ----- fixed-ratio families (ratios to f0, Q16 = 1.0) ----- */
/* BELL: INHM blends the harmonic half-steps into a minor-third bell */
static const uint32_t MODAL_BELL_BASE[PX_NMODE] = {
    32768, 65536, 98304, 131072, 163840, 196608, 229376, 262144, 294912, 327680, 360448, 393216};
static const uint32_t MODAL_BELL_TGT[PX_NMODE] = { /* hum prime tierce quint nominal ... */
    32768, 65536, 77988, 98304, 131072, 179579, 196608, 220201, 266732, 298844, 355860, 444989};
/* BAR: TUNE blends a free-free bar into an arch-tuned (marimba) bar */
static const uint32_t MODAL_BAR_FREE[PX_NMODE] = {
    65536, 180617, 354156, 585433, 874578, 1221591, 1626604, 2088632, 2615542, 3188326, 3823370, 4522367};
static const uint32_t MODAL_BAR_TUNE[PX_NMODE] = { /* 1 4 10, then ~quadratically */
    65536, 262144, 655360, 1179648, 1835008, 2621440, 3538944, 4587520, 5767168, 7077888, 8519680, 10092544};
/* PLATE: square plate, f ~ m^2+n^2 (degenerate pairs); split signs for RECT */
static const uint32_t MODAL_PLATE[PX_NMODE] = {
    65536, 163840, 163840, 262144, 327680, 327680, 425984, 425984, 557056, 557056, 589824, 655360};
static const int8_t MODAL_PLATE_SPLIT[PX_NMODE] = {0, -1, 1, 0, -1, 1, -1, 1, -1, 1, 0, -1};
static const uint32_t MODAL_INVK[PX_NMODE] = { /* 65536/k, for STRNG's pluck gains */
    65536, 32768, 21845, 16384, 13107, 10923, 9362, 8192, 7282, 6554, 5958, 5461};

/* px_modal_block with a fixed ratio table (and, for STRNG, computed ratios
 * and pluck-position gains). structure/brightness/damping/accent/bow: Q16.
 * pos: Q16 0..1 (strike notch for BELL/BAR/PLATE, pluck point for STRNG). */
static __attribute__((noinline)) void modal_family_block(px_modal_blk_t *B, px_modal_t *M, uint32_t f0, uint32_t md,
                                                         int32_t structure, int32_t brightness, int32_t damping,
                                                         int32_t accent, int32_t pos, int32_t bow)
{
    int32_t b = brightness + px_m(accent >> 2, 65536 - brightness, 16);
    int32_t d = damping + px_m(accent >> 2, 65536 - damping, 16);
    int32_t qstruct = structure, ql;
    uint32_t i, phs = 0, dphs = (uint32_t)(pos >> 2) << 16; /* POS_COS: pos 0..1/4 turn per mode */
    uint32_t fc = f0 > 0x40000000u ? 0x40000000u : f0;
    int32_t x = 5243 + px_m(pos, 19661, 16); /* STRNG: pluck at 0.08..0.38 of the string */
    uint64_t q8;
    if (md == MM_BAR)
        qstruct = 0; /* high bar modes ring on BRIT/DAMP alone */
    else if (md == MM_PLATE)
        qstruct = 16384;
    px_modal_exciter(B, M, fc, brightness, b, d, accent, bow);
    q8 = px_modal_q(qstruct, b, d, &ql);
    for (i = 0; i < PX_NMODE; i++) {
        uint32_t ratio;
        uint64_t mf;
        int32_t att, amp;
        if (md == MM_BELL) {
            int32_t diff = (int32_t)MODAL_BELL_TGT[i] - (int32_t)MODAL_BELL_BASE[i];
            ratio = MODAL_BELL_BASE[i] + (uint32_t)px_m(diff, structure, 16);
        } else if (md == MM_BAR) {
            int32_t diff = (int32_t)MODAL_BAR_TUNE[i] - (int32_t)MODAL_BAR_FREE[i];
            ratio = MODAL_BAR_FREE[i] + (uint32_t)px_m(diff, structure, 16);
        } else if (md == MM_PLATE) { /* RECT: split the degenerate pairs about 64 */
            int32_t mult = 65536 + (int32_t)MODAL_PLATE_SPLIT[i] * ((structure - 32768) >> 2);
            ratio = (uint32_t)(((uint64_t)MODAL_PLATE[i] * (uint32_t)mult) >> 16);
        } else { /* STRNG: k sqrt(1 + B k^2), centred harmonic at STRC ~ 0.25 */
            uint32_t k = i + 1u;
            int32_t off = (int32_t)(((int64_t)(structure - 16384) * (int32_t)(k * k)) >> 10);
            ratio = (uint32_t)(((uint64_t)k * 65536u * (uint32_t)(65536 + off)) >> 16);
        }
        mf = ((uint64_t)f0 * ratio) >> 16;
        if (mf >= 2143260078u)
            break; /* at/above Nyquist: silent, as px_modal_block */
        att = 65536 - (int32_t)(mf >> 15); /* 1 - 2 f */
        if (md == MM_STRNG) { /* sin(k pi x) / k */
            uint32_t ph = (uint32_t)(((uint64_t)(uint32_t)x * (i + 1u)) << 15);
            amp = px_m(px_m(px_sin(ph), 16384, 16), (int32_t)MODAL_INVK[i], 16);
        } else { /* cos(2 pi pos i), as px_modal_block */
            amp = px_m(px_sin(phs + 0x40000000u), 16384, 16);
            phs += dphs;
        }
        {
            px_svf_t c;
            px_svf_coef(&c, (uint32_t)mf, (uint32_t)(256u + ((mf * q8) >> 32)));
            B->m[i].g = c.g;
            B->m[i].rpg = c.rpg;
            B->m[i].gh = c.gh;
            B->m[i].a = px_m(amp, att, 18); /* Q28, as px_modal_block */
        }
        q8 = (q8 * (uint32_t)ql) >> 16;
    }
    B->n = i;
    for (; i < PX_NMODE; i++) /* out of the band: silent */
        M->s[i][0] = M->s[i][1] = 0;
    for (i = 0; i < B->n; i++) { /* bound the states, as px_modal_block */
        M->s[i][0] = px_clamp(M->s[i][0], -(1 << 28), 1 << 28);
        M->s[i][1] = px_clamp(M->s[i][1], -(1 << 28), 1 << 28);
    }
}

static const int32_t MODAL_GAIN[MM_COUNT] = { /* model 1.0 -> VOICE_FS scale */
    [MM_MODAL] = 28000, [MM_STRNG] = 20000, [MM_MEMB] = 90000,
    [MM_BELL] = 21000, [MM_BAR] = 24000, [MM_PLATE] = 22000,
};

static void modal_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    modal_slot_t *S = modal_slot_of(t, v);
    uint32_t md = modal_model_of(t), i;
    int32_t y[CTL], ax[CTL];
    int32_t strc = p[P_E1] * 516, brit = clamp(p[P_E2] * 516 + m->cutoff * 2, 0, 65536);
    int32_t damp = p[P_E3] * 516, pos = p[P_E4];
    int32_t bow  = p[P_E6] * 206; /* BOW (MEMB: BEND, below) */
    int32_t acc  = clamp(p[P_E5] * v->vel * 4, 0, 65536);
    int32_t exc  = p[P_E7] * 258; /* EXC: Q15 */
    int32_t g = MODAL_GAIN[md];
    px_modal_blk_t B;

    if (!S)
        return;
    if (n > CTL)
        n = CTL;
    if (S->model != md) /* MODEL changed under a sounding note */
        modal_reset(S, md);
    if (!S->m.rng)
        S->m.rng = rng() | 1u;

    if (md == MM_MEMB)
        px_memb_block(&B, &S->m, m->inc, strc, brit, damp, acc, pos * 516, p[P_E6] * 6192);
    else if (md == MM_MODAL)
        px_modal_block(&B, &S->m, m->inc, strc, brit, damp, acc, pos * 129, bow);
    else
        modal_family_block(&B, &S->m, m->inc, md, strc, brit, damp, acc, pos * 516, bow);
    px_modal_run(&B, &S->m, y, ax, n);

    for (i = 0; i < n; i++) {
        int32_t s = px_m(y[i] + px_m(ax[i], exc, 15), g, 20), a = s < 0 ? -s : s;
        if (a > 24000) { /* soft knee: only peaks saturate */
            a = 24000 + (softclip(clamp(a - 24000, 0, 1 << 20) * 2) >> 1);
            s = s < 0 ? -a : a;
        }
        out[i] += voice_amp(s, m, i) * 2;
    }
}

/* name, {MODEL, E1, BRIT, DAMP, POS, ACC, BOW/BEND, EXC}, {A D S R}, fenv, mono */
static const preset_t MODAL_PRESETS[] = {
    {"BELL TREE",   {MM_MODAL,  70, 100, 106, 12, 100,  0,  6}, {0, 100, 127, 96}, 0, 0, FX(0, 20, 30, 60), PAT(7)},
    {"BOWED METAL", {MM_MODAL,  98,  70, 112, 10,  80, 90,  0}, {60, 90, 127, 90}, 0, 0, FX(0, 40, 20, 70), PAT(5)},
    {"KALIMBA",     {MM_MODAL,  34,  16,  56, 100, 90,  0, 48}, {0, 100, 127, 60}, 0, 0, FX(0, 10, 20, 40), PAT(7)},
    {"GUITAR",      {MM_STRNG,  30, 72,  84, 48,  96,  0,  0}, {0, 100, 127, 58}, 0, 0, FX(0, 10, 30, 30), PAT(3)},
    {"PIANO",       {MM_STRNG,  78, 58,  68, 35,  90,  0,  4}, {0,  95, 127, 62}, 0, 0, FX(0, 10, 25, 35), PAT(6)},
    {"PLUCK",       {MM_STRNG,  52, 72,  84, 42,  96, 12,  0}, {0, 100, 127, 58}, 0, 0, FX(0, 10, 30, 30), PAT(3)},
    {"HAND DRUM",   {MM_MEMB,  112,  76,  56, 44, 100, 14, 24}, {0, 100, 127, 64}, 0, 0, FX(0,  0, 10, 30), PAT(6)},
    {"TOMS",        {MM_MEMB,    0,  52,  40, 30, 100, 40, 30}, {0, 100, 127, 70}, 0, 0, FX(0,  0,  0, 40), PAT(2)},
    {"BELL",        {MM_BELL,   95,  85, 105, 12,  90,  0, 10}, {0, 100, 127, 96}, 0, 0, FX(0, 20, 30, 60), PAT(7)},
    {"CHIME",       {MM_BELL,   55,  70, 115, 30,  85, 30,  5}, {40,  95, 127, 88}, 0, 0, FX(0, 30, 25, 65), PAT(5)},
    {"MARIMBA",     {MM_BAR,   105,  42,  42, 24,  90,  0, 24}, {0,  90, 127, 52}, 0, 0, FX(0,  0, 15, 30), PAT(6)},
    {"XYLO",        {MM_BAR,    10,  75,  28, 30,  96,  0, 30}, {0, 100, 127, 40}, 0, 0, FX(0,  0, 10, 25), PAT(6)},
    {"PLATE",       {MM_PLATE,  64,  65,  85, 50,  85,  0, 12}, {0, 100, 127, 80}, 0, 0, FX(0, 15, 20, 55), PAT(7)},
    {"SHEET",       {MM_PLATE, 115,  55, 100, 72,  80, 25,  8}, {20,  95, 127, 85}, 0, 0, FX(5, 10, 25, 60), PAT(1)},
};

static const engine_t ENG_PHYS = {
    .name = "PHYS", /* slot 9 / editor compat; rename only if the web editor doesn't key on the name */
    .page_title = {"MODAL", "EXCT"},
    .edit = {
        {"MODEL", F_ENUM, 0, MM_COUNT - 1, 0, N_MODAL_MODEL, 0},
        {"STRC",  F_PCT,  0, 127, 64, 0, 0},
        {"BRIT",  F_PCT,  0, 127, 80, 0, 0},
        {"DAMP",  F_PCT,  0, 127, 80, 0, 0},
        {"POS",   F_PCT,  0, 127, 20, 0, 0},
        {"ACC",   F_PCT,  0, 127, 90, 0, 0},
        {"BOW",   F_PCT,  0, 127,  0, 0, 0},
        {"EXC",   F_PCT,  0, 127,  0, 0, 0},
    },
    .presets = MODAL_PRESETS,
    .npresets = NELEM(MODAL_PRESETS),
    .note_on = modal_note_on,
    .render = modal_render,
    .knob = {P_E1, P_E2, P_E3, P_E4}, /* E1 (per-model name) BRIT DAMP POS */
    .poly = MODAL_POLY,
    .desc = modal_desc,
    .mem = sizeof(modal_slot_t) * MODAL_POLY,
};

