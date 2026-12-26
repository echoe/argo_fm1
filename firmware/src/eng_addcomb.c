/* SPDX-License-Identifier: GPL-3.0-only */
/* ADDCOMB: additive synthesis (<=16 harmonics, spectrum + tilt shaped) through
 * two series feedback comb filters with in-loop damping, then an analog-style
 * SVF (FILTER page, borrowed FM1 slots: CUT RES KTR + P_FTYPE).
 *
 *   E0 SPEC   SAW SQR TRI SIN FLAT ODD EVN (odd/even partials only)
 *   E1 NHARM  1..16
 *   E2 TILT   spectral tilt, -64..63 (gain of partial k *= 2^(tilt*log2(k)/128))
 *   E3 CMIX   comb wet/dry, 0 = pure additive (combs still flushed on note-on)
 *   E4 CFB    comb feedback, -64..63 (comb 2 runs at 7/8 of comb 1's)
 *   E5 CTUNE  comb 1 tuning only, semitones off the note; comb 2 stays at
 *             the note's octave (pitch + 12 st), also 100% key-tracked
 *   E6 CFM    cross-FM of the comb delays, -64..63:
 *               >0 comb 1 output modulates comb 2's delay (feedforward)
 *               <0 comb 2 output (previous sample) modulates comb 1's delay
 *                  at half depth, inverted (coupled resonators)
 *             depth is proportional to delay: max ~+/-25% of period (>0)
 *   E7 DAMP   in-loop damping of both combs
 *
 * Standard host ADSR (ownenv=0): presets, ENV/LFO -> FLT (into CUT via
 * m->cutoff) and -> SHP all work as on PHASE.
 * Limits: comb delay clamps to ADDCOMB_LEN samples (~174 Hz period at
 * unison), so very low notes / CTUNE down clamp instead of tracking. */
#define ADDCOMB_POLY 4             /* for safety. 5 can be done but I want to avoid any clipping */
#define ADDCOMB_LEN  256u             /* per comb, per voice; pow2 for & mask */
#define ADDCOMB_MAXH 16
#define ADDCOMB_DMIN (1u << 8)        /* shortest delay, Q8 samples */
#define ADDCOMB_DMAX ((ADDCOMB_LEN - 2u) << 8)
#define ADDCOMB_TRIM 24576            /* L1 norm target (vs 32767): loudness */

typedef struct {
    int16_t dl0[ADDCOMB_LEN], dl1[ADDCOMB_LEN];
    int32_t ds0, ds1;                 /* damped delayed-signal state */
    uint16_t w0, w1;
    int32_t xm0, xm1;                 /* smoothed comb1 out (-> comb2 delay),
                                       * smoothed comb2 out, previous sample
                                       * (-> comb1 delay, CFM < 0) */
} addcomb_note_t;

/* one cycle of the additive sum, shared by a part's voices: it changes only with SPEC, NHARM and TILT */
#define ADDCOMB_WT    512u            /* points a cycle; pow2 */
#define ADDCOMB_CHUNK 32u             /* points built per voice per block (a sine series: half is built,
                                       * the other half mirrored), so a change costs no CPU spike */
typedef struct {
    addcomb_note_t note[ADDCOMB_POLY];
    int16_t wt[2][ADDCOMB_WT + 1u];   /* wt[cur]: sounding; wt[cur ^ 1]: being built */
    uint32_t key;                     /* SPEC / NHARM / TILT wt[cur] is for; 0 = none yet */
    uint32_t pkey;                    /* SPEC / NHARM / TILT wt[cur ^ 1] is for; 0 = idle */
    uint32_t built;                   /* 0..ADDCOMB_WT/2 built in wt[cur ^ 1] */
    uint32_t cur;                     /* sounding bank: 0 or 1 */
    uint32_t gkey;                    /* cache key for gq[]; 0 = empty */
    uint32_t hold;                    /* voice-renders to wait before building */
    int16_t end[2][ADDCOMB_WT + 1u];  /* SHP targets: [0] TILT -64, [1] TILT 63 */
    uint32_t ekey;                    /* SPEC / NHARM end[] is for; 0 = none */
    uint32_t ebuilt;                  /* 0..ADDCOMB_WT: both halves of end[] built when it gets there */
    int16_t gq[ADDCOMB_MAXH + 1];     /* cached addcomb_gains() result for gkey */
} addcomb_mem_t;
ENG_MEM_FITS("ADDCOMB", sizeof(addcomb_mem_t));

static const char *const N_ADD_SPEC[] = {"SAW", "SQR", "TRI", "SIN", "FLAT", "ODD", "EVN"};

static const int16_t ADDCOMB_LOG2K[ADDCOMB_MAXH + 1] = { /* log2(k) in Q8 */
    0, 0, 256, 406, 512, 594, 662, 719, 768, 812, 850, 886, 918, 947, 975, 1000};
static const int16_t ADDCOMB_POW2_16[17] = { /* 2^(i/16) in Q8 */
    256, 267, 279, 292, 304, 318, 332, 347, 362, 378, 395, 412, 431, 450, 470, 490, 512};

/* 2^(e/256) in Q8, e in [-640, 640] */
static int32_t addcomb_pow2q8(int32_t e)
{
    int32_t n, f, i, g;
    if (e < 0)
        return 65536 / addcomb_pow2q8(-e);
    n = e >> 8; f = e & 255; i = f >> 4;
    g = ADDCOMB_POW2_16[i] + (((int32_t)ADDCOMB_POW2_16[i + 1] - ADDCOMB_POW2_16[i]) * (f & 15) >> 4);
    return g << n;
}

static addcomb_note_t *addcomb_note_of(track_t *t, voice_t *v)
{
    uint32_t i;
    if (t < &trk[0] || t >= &trk[NPART])
        return 0;
    i = (uint32_t)(v - t->v);
    return i < ADDCOMB_POLY ? &((addcomb_mem_t *)ENG_MEM(t - trk))->note[i] : 0;
}

static void addcomb_note_on(track_t *t, voice_t *v)
{
    addcomb_note_t *n = addcomb_note_of(t, v);
    v->ph[1] = v->ph[2] = 0;
    v->s[0] = v->s[1] = 0;            /* post-filter state */
    if (n)
        memset(n, 0, sizeof *n);      /* flush both lines + cross-FM state */
}

/* one comb stage: y = x/2 + fb * damp(delay(x)); returns the written value */
static inline int32_t addcomb_stage(int16_t *dl, uint16_t *w, int32_t *ds,
                                    int32_t x, uint32_t dq8, int32_t fb, int32_t damp)
{
    uint32_t i0 = (*w - (dq8 >> 8)) & (ADDCOMB_LEN - 1u);
    int32_t d = dl[i0];
    int32_t y;
    d += (((int32_t)dl[(i0 - 1u) & (ADDCOMB_LEN - 1u)] - d) * (int32_t)(dq8 & 255u)) >> 8;
    *ds += ((d - *ds) * (32768 - damp)) >> 15;   /* damp 0: ds=d; ->28702: dark/short */
    y = clamp((x >> 1) + ((*ds * fb) >> 15), -32767, 32767);
    dl[*w] = (int16_t)y;
    *w = (*w + 1u) & (ADDCOMB_LEN - 1u);
    return y;
}

/* delay d (Q8) modulated by sig; coef = (d * depth) >> 15 precomputed per
 * block, depth 0..127: at full depth and |sig| = 32767 this is +/-25% of d */
static inline uint32_t addcomb_xdelay(uint32_t d, int32_t coef, int32_t sig)
{
    int32_t e = (int32_t)d + ((coef * sig) >> 9);
    return e < (int32_t)ADDCOMB_DMIN ? ADDCOMB_DMIN
         : e > (int32_t)ADDCOMB_DMAX ? ADDCOMB_DMAX : (uint32_t)e;
}

/* comb period (Q8 samples) for a pitch offset in 1/16 semitones */
static uint32_t addcomb_period(const vmod_t *m, int32_t st16)
{
    uint32_t ti = pitch_inc(clamp(m->pitch16 + st16, 0, 2047));
    uint32_t d;
    if (!ti)
        return ADDCOMB_DMIN;
    d = (uint32_t)(((uint64_t)1u << 40) / ti);   /* 2^40/inc: period in Q8 samples */
    return d < ADDCOMB_DMIN ? ADDCOMB_DMIN : d > ADDCOMB_DMAX ? ADDCOMB_DMAX : d;
}

/* the filter TYPE taps (eng_analog.c analog_tap): 0 LP, 1 BP, 2 HP */
static inline int32_t addcomb_tap(const tsvf_t *c, int32_t k, int32_t in, int32_t *ic1, int32_t *ic2, uint32_t ft)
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
#define ADDCOMB_K(res) (8192 - (res) * 7600 / 127) /* tsvf damping tap, Q12 */

/* partial gains for nh harmonics, L1-normalised to ADDCOMB_TRIM */
static void addcomb_gains(int32_t *gq, int32_t spec, int32_t nh, int32_t tilt)
{
    int32_t k, sum = 0;
    for (k = 1; k <= ADDCOMB_MAXH; k++) {
        int32_t base, tg;
        gq[k] = 0;
        if (k > nh)
            continue;
        tg = addcomb_pow2q8((tilt * ADDCOMB_LOG2K[k]) >> 7); /* tilt, Q8 */
        switch (spec) {
        case 1:  base = (k & 1) ? 256 / k : 0; break;                        /* SQR */
        case 2:  base = (k & 1) ? (((k - 1) / 2 & 1) ? -256 / (k * k)        /* TRI */
                                                  :  256 / (k * k)) : 0; break;
        case 3:  base = (k == 1) ? 256 : 0; break;                           /* SIN */
        case 4:  base = 256; break;                                          /* FLAT */
        case 5:  base = (k & 1) ? 256 : 0; break;                            /* ODD: all equal */
        case 6:  base = !(k & 1) ? 256 / k : 0; break;                       /* EVN */
        default: base = 256 / k; break;                                      /* SAW */
        }
        gq[k] = (base * tg) >> 8;
        sum += gq[k] < 0 ? -gq[k] : gq[k];
    }
    if (sum > 0)
        for (k = 1; k <= ADDCOMB_MAXH; k++)
            gq[k] = (int32_t)(((int64_t)gq[k] * ADDCOMB_TRIM) / sum);
}

static void addcomb_gains_cached(addcomb_mem_t *am, int32_t *gq,
                                 int32_t spec, int32_t nh, int32_t tilt)
{
    uint32_t key = (uint32_t)(nh << 16 | spec << 8 | (tilt + 64));
    int32_t tmp[ADDCOMB_MAXH + 1];
    int32_t k;

    if (am->gkey != key) {
        addcomb_gains(tmp, spec, nh, tilt);
        am->gq[0] = 0;
        for (k = 1; k <= ADDCOMB_MAXH; k++)
            am->gq[k] = (int16_t)tmp[k];   /* |gain| <= ADDCOMB_TRIM */
        am->gkey = key;
    }
    gq[0] = 0;
    for (k = 1; k <= ADDCOMB_MAXH; k++)
        gq[k] = am->gq[k];
}

/* points [from, to) of the first half cycle, and their mirror images */
static void addcomb_build(int16_t *wt, const int32_t *gq, int32_t nh, uint32_t from, uint32_t to)
{
    uint32_t j;
    int32_t k;
    for (j = from; j < to; j++) {
        int32_t x = 0;
        for (k = 1; k <= nh; k++)
            x += (SINE[(j * (uint32_t)k * (1024u / ADDCOMB_WT)) & 1023u] * gq[k]) >> 15;
        wt[j] = (int16_t)x;
        wt[ADDCOMB_WT - j] = (int16_t)-x;
    }
    if (to == ADDCOMB_WT / 2u)
        wt[to] = 0;                    /* sin(k*pi) */
}

static void addcomb_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    addcomb_note_t *nt = addcomb_note_of(t, v);
    int32_t gq[ADDCOMB_MAXH + 1];
    int32_t spec = clamp(p[P_E0], 0, 6);
    int32_t nh   = clamp(p[P_E1], 1, ADDCOMB_MAXH);
    int32_t tilt = clamp(p[P_E2], -64, 63);
    int32_t wet  = clamp(p[P_E3], 0, 127) * 258;              /* CMIX -> Q15 */
    int32_t fb   = clamp(p[P_E4], -64, 63) * 450;             /* CFB -> Q15, +-0.88 */
    int32_t fb2  = fb * 7 / 8;                                /* comb 2 feedback (was inline) */
    int32_t wcomp = 32768;                                    /* wet makeup, Q15 (below) */
    int32_t cfm  = clamp(p[P_E6], -64, 63);
    int32_t damp = clamp(p[P_E7], 0, 127) * 226;              /* DAMP -> 0..28702 */
    int32_t cut  = (p[P_FM1_SUS] << 8) + m->cutoff + ((p[P_FM1_ATK] * (v->pitch16 - 60 * 16)) >> 4);
    int32_t res  = clamp(p[P_FM1_REL], 0, 127);
    uint32_t ft  = (uint32_t)p[P_FTYPE];
    int32_t fk   = ft ? ADDCOMB_K(res) : 0;
    int32_t k, na = 0, nh_set = nh;
    int32_t ga[ADDCOMB_MAXH];                                 /* direct path: the partials that sound */
    uint32_t ka[ADDCOMB_MAXH];
    const int16_t *wt = 0;
    uint32_t d1, d2, ph, i;
    int32_t kx12 = 0, kx21 = 0;                               /* cross-FM coefficients */
    tsvf_t flt;
    int32_t ic1 = v->s[0], ic2 = v->s[1];
    int32_t mod  = (p[P_LD_SHP] || p[P_ED_SHP]) ? m->shape - (64 << 8) : 0;  /* LFO / ENV -> SHP */
    int32_t mix  = clamp((mod < 0 ? -mod : mod) * 2, 0, 32767);              /* toward that end, Q15 */
    int32_t side = mod > 0;
    const int16_t *wte = 0;

    if (ft > 2u)
        ft = 0;
    {   /* anti-alias: no partial at/above Nyquist */
        uint32_t kmax = m->inc ? 0x80000000u / m->inc : ADDCOMB_MAXH;
        if (nh > (int32_t)kmax)
            nh = kmax < 1 ? 1 : (int32_t)kmax;
    }

    /* the table holds NHARM partials; a note so high that some are cut (above ~1.4 kHz) sums directly.
     * Otherwise play the finished bank and build its replacement in the other bank: a knob still
     * moving restarts the build, but never invalidates the bank that is sounding, so a TILT,
     * SPEC or NHARM change costs no direct-synthesis fallback. Banks swap only at a voice
     * boundary, when the new one is complete. */
    if (nt && nh == nh_set) {
        addcomb_mem_t *am = (addcomb_mem_t *)ENG_MEM(t - trk);
        uint32_t key = (uint32_t)(nh << 16 | spec << 8 | (tilt + 64));
        if (key != am->pkey) {
            /* new target, or knob moved again: (re)start its build (or cancel if back to live) */
            am->pkey = (key == am->key) ? 0 : key;
            am->built = 0;
            am->hold = ADDCOMB_POLY;  /* don't build yet: knob may still be moving */
        } else if (am->pkey && am->built < ADDCOMB_WT / 2u) {
            if (am->hold) {
                am->hold--;           /* wait for the knob to settle first */
            } else {
                uint32_t to = am->built + ADDCOMB_CHUNK;
                if (to > ADDCOMB_WT / 2u)
                    to = ADDCOMB_WT / 2u;
                addcomb_gains_cached(am, gq, spec, nh, tilt);
                addcomb_build(am->wt[am->cur ^ 1u], gq, nh, am->built, to);
                am->built = to;
                if (am->built == ADDCOMB_WT / 2u) {
                    am->cur ^= 1u;
                    am->key = am->pkey;
                    am->pkey = 0;
                    am->built = 0;
                }
            }
        }
        if (am->key)
            wt = am->wt[am->cur];

        if (p[P_LD_SHP] || p[P_ED_SHP]) {
            uint32_t ek = (uint32_t)(nh << 16 | (spec + 1) << 8);
            if (am->ekey != ek) {
                am->ekey = ek;
                am->ebuilt = 0;
            }
            if (am->ebuilt < ADDCOMB_WT && !am->pkey) {       /* one build a block at most */
                uint32_t e = am->ebuilt / (ADDCOMB_WT / 2u), from = am->ebuilt % (ADDCOMB_WT / 2u);
                addcomb_gains(gq, spec, nh, e ? 63 : -64);
                addcomb_build(am->end[e], gq, nh, from, from + ADDCOMB_CHUNK);
                am->ebuilt += ADDCOMB_CHUNK;
            }
            if (wt && mix && am->ebuilt == ADDCOMB_WT)
                wte = am->end[side];
        }
    }

    if (!wt)                                                  /* direct: SHP moves TILT itself */
        tilt += (((side ? 63 : -64) - tilt) * mix) >> 15;

    if (!wt) {
        if (nt)
            addcomb_gains_cached((addcomb_mem_t *)ENG_MEM(t - trk),
                                 gq, spec, nh, tilt);
        else
            addcomb_gains(gq, spec, nh, tilt);
        for (k = 1; k <= nh; k++)
            if (gq[k]) {
                ka[na] = (uint32_t)k;
                ga[na++] = gq[k];
            }
    }

    d1 = addcomb_period(m, clamp(p[P_E5], -12, 12) * 16);     /* CTUNE: comb 1 only */
    d2 = addcomb_period(m, 192);                              /* comb 2: note + octave */
    if (!nt)
        wet = 0;                                              /* no state: additive only */
    if (cfm > 0)                                              /* comb1 -> comb2 */
        kx12 = (int32_t)(((uint32_t)d2 * (uint32_t)(cfm << 1)) >> 15);
    else if (cfm < 0)                                         /* comb2 -> comb1, half depth */
        kx21 = (int32_t)(((uint32_t)d1 * (uint32_t)(-cfm)) >> 15);
    tsvf_coef(&flt, cut, res);
    if (fb > 0) {
        /* cy<<2 assumes fb = 0. At a resonance the combs already gain
         * 1/((1-fb1)(1-fb2)), so scale the makeup down by exactly that:
         * wet stays at unity at resonance instead of getting louder
         * as CFB rises. No-op for fb <= 0. */
        wcomp = (int32_t)(((int64_t)(32768 - fb) * (32768 - fb2)) >> 15);
        if (wcomp > 32768)
            wcomp = 32768;
    }
    ph = v->ph[0];
    for (i = 0; i < n; i++) {
        int32_t x = 0, s;
        if (wt) {
            uint32_t j = ph >> 23;                            /* 9 bits: ADDCOMB_WT */
            int32_t fr = (int32_t)((ph >> 8) & 0x7FFFu);
            x = wt[j] + (((wt[j + 1u] - wt[j]) * fr) >> 15);
            if (wte) {
                int32_t y = wte[j] + (((wte[j + 1u] - wte[j]) * fr) >> 15);
                x += ((y - x) * mix) >> 15;
            }
        } else
            for (k = 0; k < na; k++)
                x += (sine_i(ph * ka[k]) * ga[k]) >> 15;
        ph += m->inc;
        if (wet) {
            int32_t cy1, cy;
            uint32_t dd1 = d1, dd2 = d2;
            if (kx21)                                         /* xm1: previous sample */
                dd1 = addcomb_xdelay(d1, kx21, -nt->xm1);
            cy1 = addcomb_stage(nt->dl0, &nt->w0, &nt->ds0, x, dd1, fb, damp);
            nt->xm0 += (cy1 - nt->xm0) >> 2;                  /* smoothed comb1 out */
            if (kx12)
                dd2 = addcomb_xdelay(d2, kx12, nt->xm0);
            cy = addcomb_stage(nt->dl1, &nt->w1, &nt->ds1, cy1, dd2, fb2, damp);
            nt->xm1 += (cy - nt->xm1) >> 2;
            s = x + (((clamp((cy * wcomp) >> 13, -32767, 32767) - x) * wet) >> 15);
        } else
            s = x;
        /* analog filter + soft knee (input >>1, *2 back, as ANALOG) */
        s = soft_knee(addcomb_tap(&flt, fk, clamp(s, -32767, 32767) >> 1, &ic1, &ic2, ft), 16000) * 2;
        out[i] += voice_amp(s, m, i) * 2;
    }
    v->ph[0] = ph;
    v->s[0] = ic1; v->s[1] = ic2;
}

/* borrowed FM1 slots as/filter descriptors (params.c eng_xdesc -> here) */
static const param_desc_t ADDCOMB_CUT_DESC = {"CUT", F_CUTOFF, 0, 127, 127, 0, 0};
static const param_desc_t ADDCOMB_RES_DESC = {"RES", F_PCT,    0, 127,   0, 0, 0};
static const param_desc_t ADDCOMB_KTR_DESC = {"KTR", F_PCT,    0, 127,   0, 0, 0};
static const param_desc_t *addcomb_xdesc(uint32_t id)
{
    switch (id) {
    case P_FM1_SUS: return &ADDCOMB_CUT_DESC;
    case P_FM1_REL: return &ADDCOMB_RES_DESC;
    case P_FM1_ATK: return &ADDCOMB_KTR_DESC;
    default:        return 0;
    }
}

/* e[] = {SPEC, NHARM, TILT, CMIX, CFB, CTUNE, CFM, DAMP} */
static const preset_t ADDCOMB_PRESETS[] = {
    {"SAWBOW",  {0, 16,  20, 55, 32,  0,   0, 40}, {20, 70, 90, 50},  20, 0, FX(0, 20, 20, 40), PAT(5)},
    {"KARPLUS", {4, 16,   0, 90, 48,  0,  25, 30}, {0, 90, 0, 70},    40, 0, FX(0, 0, 30, 50),  PAT(3)},
    {"ORGAN",   {1, 12,   0, 30,  0,  0,   0, 64}, {0, 127, 127, 30},  0, 0, FX(0, 40, 0, 30),  PAT(6)},
    {"GLASS",   {4, 16,  30, 70, 56,  0,  40, 10}, {0, 95, 0, 90},     0, 0, FX(0, 0, 30, 70),  PAT(7)},
    {"HOLLOW",  {6, 16, -15, 80, 20,  0,   0, 50}, {10, 80, 80, 60},   10, 0, FX(0, 30, 20, 50), PAT(5)},
    {"SUB+",    {3,  8, -20, 45,-16,  0,   0, 32}, {0, 60, 100, 20},   0, 1, FX(0, 0, 10, 10),  PAT(8)},
    {"METAL",   {5, 16,  30, 85, 58, -1,  50,  0}, {0, 80, 10, 60},    0, 0, FX(10, 0, 40, 30), PAT(1)},
    {"PURE ADD",{0, 16,  15,  0, 40,  0,   0, 40}, {15, 75, 85, 55},   15, 0, FX(0, 20, 20, 45), PAT(6)},
};

static const engine_t ENG_ADDCOMB = {
    .name = "ADDCOMB",
    .page_title = {"ADD", "COMB"},
    .edit = {
        {"SPEC",   F_ENUM,  0,   6,  0, N_ADD_SPEC, 0},
        {"NHARM",  F_INT,   1,  16,  16, 0, 0},
        {"TILT",   F_BIPCT,-64,  63,   0, 0, 0},
        {"CMIX",   F_PCT,   0, 127,  48, 0, 0},
        {"CFB",    F_BIPCT,-64,  63,  32, 0, 0},
        {"CTUNE",  F_INT, -12,  12,   0, 0, "st"},
        {"CFM",    F_BIPCT,-64,  63,   0, 0, 0},
        {"DAMP",   F_PCT,   0, 127,  32, 0, 0},
    },
    .presets = ADDCOMB_PRESETS,
    .npresets = NELEM(ADDCOMB_PRESETS),
    .note_on = addcomb_note_on,
    .render = addcomb_render,
    .knob = {P_E2, P_E4, P_E3, P_REL}, /* TILT CFB CMIX REL (swap P_E6 in for CFM if you prefer it on HOME) */
    .keep = 0x03, /* the filter state in v->s[0..1] */
    .poly = ADDCOMB_POLY,
    .mem = sizeof(addcomb_mem_t),
};

