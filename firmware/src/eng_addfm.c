/* SPDX-License-Identifier: GPL-3.0-only */
/* ADDFM (in ADDCOMB's slot 7): two additive banks, one phase-modulating
 * the other, then an analog-style SVF (FILTER page, borrowed FM1 slots:
 * CUT RES KTR + P_FTYPE).
 *
 * Both banks render the same additive recipe (SPEC/NHARM/TILT) from one
 * shared single-cycle wavetable; bank B is a second phase accumulator
 * playing that recipe at its own ratio, so there is no second table and
 * no delay lines: per-part state is ~2.1 KB (was ~8.3 KB).
 *
 *   E0 SPEC   SAW SQR TRI SIN FLAT ODD EVN (odd/even partials only), shared
 *   E1 NHARM  1..16, shared
 *   E2 TILT   spectral tilt, -64..63, shared. LFO/ENV -> SHP moves it
 *             (direct-summation fallback, as for high notes)
 *   E3 BMIX   bank B level in the output, 0..127 (0 = pure FM'd bank A)
 *   E4 FM     cross-FM amount/direction, -64..63:
 *             >0 B modulates A, <0 A modulates B (one-way; the
 *             reverse/mutual path was removed, it sounded harsh)
 *   E5 BRAT   bank B pitch offset, semitones -12..+24 (12 = octave up)
 *   E6 FBK    bank B self-feedback, 0..127, square-law: morphs B's
 *             waveform via the previous sample. Not affected by FENV
 *   E7 FENV   forward FM depth decay, 0..127: 0 = constant depth;
 *             higher decays the depth faster and deeper, to a floor
 *             of 100%..12.5% over the note (state in v->s[2])
 *
 * Depth: at |FM| = 63, a full-scale bank output deviates the other
 * bank's phase by ~0.49 cycle before FENV scaling. Per-bank partials
 * are capped at Nyquist (bank B at its own, higher, pitch).
 *
 * Standard host ADSR (ownenv=0): presets, ENV/LFO -> FLT (into CUT via
 * m->cutoff) work as on PHASE; -> SHP moves TILT as described above.
 * No comb floor: unlike the old engine, low notes track fully. */
#define ADDFM_POLY 4 /* for safety. 5 can be done but I want to avoid any clipping */
#define ADDFM_MAXH 16
#define ADDFM_TRIM 24576 /* L1 norm target (vs 32767): loudness */

typedef struct {
    int32_t pa, pb; /* previous sample of bank A / bank B, clamped +-32767 */
} addfm_note_t;

/* one cycle of the additive sum, shared by both banks and a part's voices:
 * it changes only with SPEC, NHARM and TILT */
#define ADDFM_WT 512u /* points a cycle; pow2 */
#define ADDFM_CHUNK 32u /* points built per voice per block (a sine series: half is built,
                                       * the other half mirrored), so a change costs no CPU spike */
typedef struct {
    addfm_note_t note[ADDFM_POLY];
    int16_t wt[2][ADDFM_WT + 1u];   /* wt[cur]: sounding; wt[cur ^ 1]: being built */
    uint32_t key; /* SPEC / NHARM / TILT wt[cur] is for; 0 = none yet */
    uint32_t pkey; /* SPEC / NHARM / TILT wt[cur ^ 1] is for; 0 = idle */
    uint32_t built; /* 0..ADDFM_WT/2 built in wt[cur ^ 1] */
    uint32_t cur; /* sounding bank: 0 or 1 */
    uint32_t gkey; /* cache key for gq[]; 0 = empty */
    uint32_t hold; /* voice-renders to wait before building */
    int16_t gq[ADDFM_MAXH + 1]; /* cached addfm_gains() result for gkey */
} addfm_mem_t;
ENG_MEM_FITS("ADDFM", sizeof(addfm_mem_t));

static const char *const N_ADD_SPEC[] = {"SAW", "SQR", "TRI", "SIN", "FLAT", "ODD", "EVN"};

static const int16_t ADDFM_LOG2K[ADDFM_MAXH + 1] = { /* log2(k) in Q8 */
    0, 0, 256, 406, 512, 594, 662, 719, 768, 812, 850, 886, 918, 947, 975, 1000};
static const int16_t ADDFM_POW2_16[17] = { /* 2^(i/16) in Q8 */
    256, 267, 279, 292, 304, 318, 332, 347, 362, 378, 395, 412, 431, 450, 470, 490, 512};

/* 2^(e/256) in Q8, e in [-640, 640] */
static int32_t addfm_pow2q8(int32_t e)
{
    int32_t n, f, i, g;
    if (e < 0)
        return 65536 / addfm_pow2q8(-e);
    n = e >> 8; f = e & 255; i = f >> 4;
    g = ADDFM_POW2_16[i] + (((int32_t)ADDFM_POW2_16[i + 1] - ADDFM_POW2_16[i]) * (f & 15) >> 4);
    return g << n;
}

static addfm_note_t *addfm_note_of(track_t *t, voice_t *v)
{
    uint32_t i;
    if (t < &trk[0] || t >= &trk[NPART])
        return 0;
    i = (uint32_t)(v - t->v);
    return i < ADDFM_POLY ? &((addfm_mem_t *)ENG_MEM(t - trk))->note[i] : 0;
}

static void addfm_note_on(track_t *t, voice_t *v)
{
    addfm_note_t *n = addfm_note_of(t, v);
    v->ph[1] = v->ph[2] = 0; /* ph[0] (bank A) and ph[1] (bank B) are phases; ph[2] spare */
    v->s[0] = v->s[1] = 0; /* post-filter state */
    v->s[2] = 256; /* FENV level, Q8: 256 = full FM depth */
    if (n)
        memset(n, 0, sizeof *n); /* flush cross-FM/FBK state */
}

/* the filter TYPE taps (eng_analog.c analog_tap): 0 LP, 1 BP, 2 HP */
static inline int32_t addfm_tap(const tsvf_t *c, int32_t k, int32_t in, int32_t *ic1, int32_t *ic2, uint32_t ft)
{
    int32_t v3 = in - *ic2;
    int32_t v1 = (c->a1 * *ic1 + c->a2 * v3) >> 13;
    int32_t v2 = *ic2 + ((c->a2 * *ic1 + c->a3 * v3) >> 13);
    *ic1 = clamp(2 * v1 - *ic1, -150000, 150000);
    *ic2 = clamp(2 * v2 - *ic2, -150000, 150000);
    if (!ft)
        return v2;
    return ft == 1u ? v1 : in - ((k * v1) >> 12) - v2;
}
#define ADDFM_K(res) (8192 - (res) * 7600 / 127) /* tsvf damping tap, Q12 */

/* partial gains for nh harmonics, L1-normalised to ADDFM_TRIM */
static void addfm_gains(int32_t *gq, int32_t spec, int32_t nh, int32_t tilt)
{
    int32_t k, sum = 0;
    for (k = 1; k <= ADDFM_MAXH; k++) {
        int32_t base, tg;
        gq[k] = 0;
        if (k > nh)
            continue;
        tg = addfm_pow2q8((tilt * ADDFM_LOG2K[k]) >> 7); /* tilt, Q8 */
        switch (spec) {
        case 1:  base = (k & 1) ? 256 / k : 0; break; /* SQR */
        case 2:  base = (k & 1) ? (((k - 1) / 2 & 1) ? -256 / (k * k) : 256 / (k * k)) : 0; break; /* TRI */
        case 3:  base = (k == 1) ? 256 : 0; break; /* SIN */
        case 4:  base = 256; break; /* FLAT */
        case 5:  base = (k & 1) ? 256 : 0; break; /* ODD: all equal */
        case 6:  base = !(k & 1) ? 256 / k : 0; break; /* EVN */
        default: base = 256 / k; break; /* SAW */
        }
        gq[k] = (base * tg) >> 8;
        sum += gq[k] < 0 ? -gq[k] : gq[k];
    }
    if (sum > 0)
        for (k = 1; k <= ADDFM_MAXH; k++)
            gq[k] = (int32_t)(((int64_t)gq[k] * ADDFM_TRIM) / sum);
}

static void addfm_gains_cached(addfm_mem_t *am, int32_t *gq,
                               int32_t spec, int32_t nh, int32_t tilt)
{
    uint32_t key = (uint32_t)(nh << 16 | spec << 8 | (tilt + 64));
    int32_t tmp[ADDFM_MAXH + 1];
    int32_t k;

    if (am->gkey != key) {
        addfm_gains(tmp, spec, nh, tilt);
        am->gq[0] = 0;
        for (k = 1; k <= ADDFM_MAXH; k++)
            am->gq[k] = (int16_t)tmp[k];   /* |gain| <= ADDFM_TRIM */
        am->gkey = key;
    }
    gq[0] = 0;
    for (k = 1; k <= ADDFM_MAXH; k++)
        gq[k] = am->gq[k];
}

/* points [from, to) of the first half cycle, and their mirror images */
static void addfm_build(int16_t *wt, const int32_t *gq, int32_t nh, uint32_t from, uint32_t to)
{
    uint32_t j;
    int32_t k;
    for (j = from; j < to; j++) {
        int32_t x = 0;
        for (k = 1; k <= nh; k++)
            x += (SINE[(j * (uint32_t)k * (1024u / ADDFM_WT)) & 1023u] * gq[k]) >> 15;
        wt[j] = (int16_t)x;
        wt[ADDFM_WT - j] = (int16_t)-x;
    }
    if (to == ADDFM_WT / 2u)
        wt[to] = 0; /* sin(k*pi) */
}

static void addfm_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    addfm_note_t *nt = addfm_note_of(t, v);
    int32_t gq[ADDFM_MAXH + 1];
    int32_t spec = clamp(p[P_E0], 0, 6);
    int32_t nh   = clamp(p[P_E1], 1, ADDFM_MAXH);
    int32_t tilt = clamp(p[P_E2], -64, 63);
    int32_t bmix = clamp(p[P_E3], 0, 127) * 258; /* BMIX -> Q15 */
    int32_t fm   = clamp(p[P_E4], -64, 63);
    int32_t br16 = clamp(p[P_E5], -12, 24) * 16; /* BRAT: whole semitones -> pitch16 grid */
    int32_t fbk_pct = clamp(p[P_E6], 0, 127); /* FBK (was BDET) */
    int32_t fenv = clamp(p[P_E7], 0, 127); /* FENV (was MUTL/FMRV) */
    int32_t fbk = ((fbk_pct * fbk_pct) / 127) * 80 / 127; /* 0..80, same units as dBA/dAB */
    int32_t dBA = 0, dAB = 0; /* B->A and A->B FM depths, 0..126 */
    int32_t cut  = (p[P_FM1_SUS] << 8) + m->cutoff + ((p[P_FM1_ATK] * (v->pitch16 - 60 * 16)) >> 4);
    int32_t res  = clamp(p[P_FM1_REL], 0, 127);
    uint32_t ft  = (uint32_t)p[P_FTYPE];
    int32_t fk   = ft ? ADDFM_K(res) : 0;
    int32_t ga[ADDFM_MAXH], gb[ADDFM_MAXH]; /* direct path: per-bank partial lists */
    uint32_t ka[ADDFM_MAXH], kb[ADDFM_MAXH];
    int32_t na = 0, nb = 0, k, nhA, nhB;
    const int16_t *wt = 0;
    uint32_t incB, phA, phB, i;
    int32_t pa = 0, pb = 0; /* previous bank outputs (FM/FBK sources) */
    tsvf_t flt;
    int32_t ic1 = v->s[0], ic2 = v->s[1];
    int32_t mod  = (p[P_LD_SHP] || p[P_ED_SHP]) ? m->shape - (64 << 8) : 0;  /* LFO / ENV -> SHP */
    int32_t mix  = clamp((mod < 0 ? -mod : mod) * 2, 0, 32767); /* toward that end, Q15 */
    int32_t side = mod > 0;
    int32_t shp  = (p[P_LD_SHP] || p[P_ED_SHP]);

    if (ft > 2u)
        ft = 0;
    if (fm > 0) {          /* B -> A dominant */
        dBA = fm * 2;
    } else if (fm < 0) {   /* A -> B dominant */
        dAB = -fm * 2;
    }

    /* FENV: forward depth decays exponentially to a floor, once per
     * control block (CTL samples). Floor 100% -> 12.5% as fenv goes
     * 0 -> 127; time constant ~0.5 s at fenv=64, ~0.12 s at 127.
     * FBK is deliberately not enveloped. */
    {
        int32_t flev = v->s[2];
        if (flev <= 0 || flev > 256)
            flev = 256; /* stale/zeroed state: start full */
        if (!fenv) {
            flev += (256 - flev) >> 3; /* recover smoothly, no snap */
        } else {
            int32_t floor_lev = 256 - (fenv * 224) / 127;
            int32_t rate = ((fenv * fenv) / 127 * 25) / 127; /* square law, 0..25 per block */
            flev += ((floor_lev - flev) * rate) >> 12;
        }
        v->s[2] = flev;
        dBA = (dBA * flev) >> 8;
        dAB = (dAB * flev) >> 8;
    }

    incB = pitch_inc(clamp(m->pitch16 + br16, 0, 2047));
    if (!incB)
        incB = m->inc ? m->inc : 1;

    {   /* anti-alias: per-bank partial caps (bank B at its own pitch) */
        uint32_t kmaxA = m->inc ? 0x80000000u / m->inc : ADDFM_MAXH;
        uint32_t kmaxB = 0x80000000u / incB;
        nhA = nh > (int32_t)kmaxA ? (kmaxA < 1 ? 1 : (int32_t)kmaxA) : nh;
        nhB = nh > (int32_t)kmaxB ? (kmaxB < 1 ? 1 : (int32_t)kmaxB) : nh;
    }

    /* the table holds NHARM partials for both banks; if either bank's pitch
     * would alias some of them, or SHP is moving TILT, sum directly instead.
     * Otherwise play the finished bank and build its replacement in the
     * other bank, exactly as the comb version did. */
    if (nt && !shp && nhA == nh && nhB == nh) {
        addfm_mem_t *am = (addfm_mem_t *)ENG_MEM(t - trk);
        uint32_t key = (uint32_t)(nh << 16 | spec << 8 | (tilt + 64));
        if (key != am->pkey) {
            /* new target, or knob moved again: (re)start its build (or cancel if back to live) */
            am->pkey = (key == am->key) ? 0 : key;
            am->built = 0;
            am->hold = ADDFM_POLY;  /* don't build yet: knob may still be moving */
        } else if (am->pkey && am->built < ADDFM_WT / 2u) {
            if (am->hold) {
                am->hold--; /* wait for the knob to settle first */
            } else {
                uint32_t to = am->built + ADDFM_CHUNK;
                if (to > ADDFM_WT / 2u)
                    to = ADDFM_WT / 2u;
                addfm_gains_cached(am, gq, spec, nh, tilt);
                addfm_build(am->wt[am->cur ^ 1u], gq, nh, am->built, to);
                am->built = to;
                if (am->built == ADDFM_WT / 2u) {
                    am->cur ^= 1u;
                    am->key = am->pkey;
                    am->pkey = 0;
                    am->built = 0;
                }
            }
        }
        if (am->key)
            wt = am->wt[am->cur];
    }

    if (!wt) {
        if (shp) /* direct: SHP moves TILT itself */
            tilt += (((side ? 63 : -64) - tilt) * mix) >> 15;
        if (nt)
            addfm_gains_cached((addfm_mem_t *)ENG_MEM(t - trk),
                               gq, spec, nh, tilt);
        else
            addfm_gains(gq, spec, nh, tilt);
        for (k = 1; k <= nh; k++)
            if (gq[k]) {
                if (k <= nhA) { ka[na] = (uint32_t)k; ga[na++] = gq[k]; }
                if (k <= nhB) { kb[nb] = (uint32_t)k; gb[nb++] = gq[k]; }
            }
    }

    tsvf_coef(&flt, cut, res);
    if (nt) {
        pa = nt->pa;
        pb = nt->pb;
    }
    phA = v->ph[0];
    phB = v->ph[1];
    for (i = 0; i < n; i++) {
        /* phase deviation: pb/pa clamped to +-32767, so the shifted
         * products stay in int64 and wrap correctly into uint32 phase
         * (~0.49 cycle at full forward depth) */
        uint32_t rA = phA + (uint32_t)(dBA ? (int32_t)(((int64_t)pb * dBA) << 9) : 0);
        uint32_t rB = phB + (uint32_t)((dAB || fbk) ? (((int64_t)pa * dAB + (int64_t)pb * fbk) << 9) : 0);
        int32_t a, b, s, kk;
        if (wt) {
            uint32_t j = rA >> 23; /* 9 bits: ADDFM_WT */
            int32_t fr = (int32_t)((rA >> 8) & 0x7FFFu);
            a = wt[j] + (((wt[j + 1u] - wt[j]) * fr) >> 15);
            j = rB >> 23;
            fr = (int32_t)((rB >> 8) & 0x7FFFu);
            b = wt[j] + (((wt[j + 1u] - wt[j]) * fr) >> 15);
        } else {
            a = 0;
            for (kk = 0; kk < na; kk++)
                a += (sine_i(rA * ka[kk]) * ga[kk]) >> 15;
            b = 0;
            for (kk = 0; kk < nb; kk++)
                b += (sine_i(rB * kb[kk]) * gb[kk]) >> 15;
        }
        phA += m->inc;
        phB += incB;
        pa = clamp(a, -32767, 32767);
        pb = clamp(b, -32767, 32767);
        s = pa + ((pb * bmix) >> 15);
        /* analog filter + soft knee (input >>1, *2 back, as ANALOG) */
        s = soft_knee(addfm_tap(&flt, fk, clamp(s, -32767, 32767) >> 1, &ic1, &ic2, ft), 16000) * 2;
        out[i] += voice_amp(s, m, i) * 2;
    }
    v->ph[0] = phA;
    v->ph[1] = phB;
    v->s[0] = ic1; v->s[1] = ic2;
    if (nt) {
        nt->pa = pa;
        nt->pb = pb;
    }
}

/* borrowed FM1 slots as/filter descriptors (params.c eng_xdesc -> here) */
static const param_desc_t ADDFM_CUT_DESC = {"CUT", F_CUTOFF, 0, 127, 127, 0, 0};
static const param_desc_t ADDFM_RES_DESC = {"RES", F_PCT, 0, 127,   0, 0, 0};
static const param_desc_t ADDFM_KTR_DESC = {"KTR", F_PCT, 0, 127,   0, 0, 0};
static const param_desc_t *addfm_xdesc(uint32_t id)
{
    switch (id) {
    case P_FM1_SUS: return &ADDFM_CUT_DESC;
    case P_FM1_REL: return &ADDFM_RES_DESC;
    case P_FM1_ATK: return &ADDFM_KTR_DESC;
    default: return 0;
    }
}

/* e[] = {SPEC, NHARM, TILT, BMIX, FM, BRAT, FBK, FENV} */
static const preset_t ADDFM_PRESETS[] = {
    {"SAWBOW",  {0, 16,  20, 32, 24,  12, 40,  64}, {20, 70, 90, 50},  20, 0, FX(0, 20, 20, 40), PAT(5)},
    {"TWANG",   {4, 16,   0, 18, 40,   0, 85,  32}, {0, 90, 0, 70}, 40, 0, FX(0, 0, 30, 50),  PAT(3)},
    {"ORGAN",   {1, 12,   0,  0,  0,  12,  0,   0}, {0, 127, 127, 30},  0, 0, FX(0, 40, 0, 30),  PAT(6)},
    {"GLASS",   {4, 16,  30, 24, 36,  19, 60,  96}, {0, 95, 0, 90}, 0, 0, FX(0, 0, 30, 70),  PAT(7)},
    {"HOLLOW",  {6, 16, -15, 40, 16, -12, 30,  64}, {10, 80, 80, 60},   10, 0, FX(0, 30, 20, 50), PAT(5)},
    {"SUB+",    {3,  8, -20, 48,  0, -12,  0,   0}, {0, 60, 100, 20},   0, 1, FX(0, 0, 10, 10),  PAT(8)},
    {"METAL",   {5, 16,  30, 32, 44,   7, 95, 110}, {0, 80, 10, 60}, 0, 0, FX(10, 0, 40, 30), PAT(1)},
    {"PURE ADD",{0, 16,  15,  0,  0,  12,  0,   0}, {15, 75, 85, 55},   15, 0, FX(0, 20, 20, 45), PAT(6)},
};

static const engine_t ENG_ADDFM = {
    .name = "ADDFM",
    .page_title = {"ADD", "FM"},
    .edit = {
        {"SPEC",   F_ENUM,  0,   6,  0, N_ADD_SPEC, 0},
        {"NHARM",  F_INT,   1,  16,  16, 0, 0},
        {"TILT",   F_BIPCT,-64,  63,   0, 0, 0},
        {"BMIX",   F_PCT,   0, 127,  32, 0, 0},
        {"FM",  F_BIPCT,-64,  63,   0, 0, 0},
        {"BRAT",  F_INT, -12,  24,  12, 0, "st"},
        {"FBK",  F_PCT,    0, 127,   0, 0, 0},
        {"FENV",  F_PCT,    0, 127,  64, 0, 0},
    },
    .presets = ADDFM_PRESETS,
    .npresets = NELEM(ADDFM_PRESETS),
    .note_on = addfm_note_on,
    .render = addfm_render,
    .knob = {P_E2, P_E4, P_E3, P_REL}, /* TILT FM BMIX REL */
    .keep = 0x03, /* the filter state in v->s[0..1]; v->s[2] (FENV) is reset in note_on */
    .poly = ADDFM_POLY,
    .mem = sizeof(addfm_mem_t),
};

