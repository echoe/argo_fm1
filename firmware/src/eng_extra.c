/* SPDX-License-Identifier: GPL-3.0-only */
/* Three small engines with no engine memory (state in the voice only): PULSAR (18), TERRAIN (19), BYTE (20).
 * m->shape (LFO / ENV -> SHP, centre 64 << 8) moves PULSAR's FORM, TERRAIN's ZOOM and BYTE's A.
 * m->cutoff (LFO / ENV -> FLT) is added to each engine's TONE.
 * s[4] is the TONE low-pass, s[5] the DC blocker: both kept over a retrigger. */

/* DC blocker, then a one-pole low-pass at TONE (127 = open). x is about Q15 */
static inline int32_t xt_coef(int32_t tone, const vmod_t *m)   /* Q15 */
{
    int32_t c = clamp((tone << 8) + m->cutoff, 0, 127 << 8) >> 8;
    return 600 + ((c * c * 2) & ~1);                           /* 600 .. 32858 */
}
static inline int32_t xt_tone(voice_t *v, int32_t x, int32_t k)
{
    int32_t y;
    v->s[5] += ((x * 256) - v->s[5]) >> 10;
    y = clamp(x - (v->s[5] >> 8), -32767, 32767);
    if (k >= 32768)
        return v->s[4] = y;
    v->s[4] += ((y - v->s[4]) * (k >> 1)) >> 14;
    return v->s[4];
}

/* ------------------------------------------------------------- PULSAR --- */
/* One "pulsaret" (CYC cycles of a formant wave under a window) per note period, silence after it.
 *   E0 FORM  formant frequency, not key-tracked    E1 CYC   cycles in a pulsaret, 1..8
 *   E2 WAVE  SIN TRI FOLD SQR                      E3 WIND  HANN PERC RECT
 *   E4 MASK  chance a pulse is dropped             E5 BRST  on:off pulse pattern
 *   E6 ALT   every other pulse's formant, semitones up      E7 TONE
 * s[0] random, s[1] pulse count, s[2] this pulse sounds, s[3] formant ratio (Q8) */
static const char *const N_PLS_WAVE[] = {"SIN", "TRI", "FOLD", "SQR"};
static const char *const N_PLS_WIND[] = {"HANN", "PERC", "RECT"};
static const char *const N_PLS_BRST[] = {"OFF", "1:1", "2:1", "3:1", "3:2", "4:4", "5:3", "7:1"};
static const uint8_t PLS_BRST[8][2] = {{1, 0}, {1, 1}, {2, 1}, {3, 1}, {3, 2}, {4, 4}, {5, 3}, {7, 1}};

static void pulsar_pulse(const int16_t *p, voice_t *v, const vmod_t *m)   /* latch the next pulse */
{
    uint32_t cnt = (uint32_t)v->s[1], r = noise32(&v->s[0]), k = clamp(p[P_E5], 0, 7);
    int32_t form = clamp((p[P_E0] << 8) + m->shape - (64 << 8), 0, 127 << 8);
    int32_t pit = 576 + ((form * 12) >> 8) + ((cnt & 1u) ? clamp(p[P_E6], 0, 36) * 16 : 0);
    uint32_t ratio = pitch_inc(clamp(pit, 0, 2047)) / ((m->inc >> 8) + 1u);
    uint32_t cyc = (uint32_t)clamp(p[P_E1], 1, 8);
    v->s[3] = (int32_t)(ratio < (cyc << 8) ? cyc << 8 : ratio > 65535u ? 65535u : ratio);
    v->s[2] = (cnt % (uint32_t)(PLS_BRST[k][0] + PLS_BRST[k][1])) < PLS_BRST[k][0] &&
              (int32_t)(r & 127u) >= clamp(p[P_E4], 0, 120);
    v->s[1] = (int32_t)(cnt + 1u);
}
static void pulsar_note_on(track_t *t, voice_t *v)
{
    (void)t;
    v->s[0] = (int32_t)(v->age * 2654435761u) | 1;
    v->s[1] = v->s[2] = v->s[3] = 0;
}
static void pulsar_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    uint32_t cyc = (uint32_t)clamp(p[P_E1], 1, 8), wave = clamp(p[P_E2], 0, 3), wind = clamp(p[P_E3], 0, 2);
    uint32_t recip = 65536u / cyc, ph = v->ph[0], i;
    int32_t k = xt_coef(p[P_E7], m);
    if (!v->s[3])
        pulsar_pulse(p, v, m);
    for (i = 0; i < n; i++) {
        uint64_t loc = (uint64_t)ph * (uint32_t)v->s[3] >> 8;   /* cycles into the pulsaret, Q32 */
        int32_t x = 0;
        if (v->s[2] && (uint32_t)(loc >> 32) < cyc) {
            uint32_t f = (uint32_t)loc;                                        /* phase in the cycle */
            uint32_t wp = (uint32_t)((loc >> 16) * recip);                     /* phase in the window */
            int32_t w = 32767;
            if (wave == 0u)
                x = sine_i(f);
            else if (wave == 1u)
                x = osc_tri(f + 0x40000000u);
            else if (wave == 2u)
                x = sine_i((uint32_t)sine_i(f) << 17);
            else
                x = softclip(sine_i(f) * 4) * 3 / 4;
            if (!wind)
                w = (32767 - sine_i(wp + 0x40000000u)) >> 1;
            else if (wind == 1u) {
                w = 32767 - (int32_t)(wp >> 17);
                w = (w * w) >> 15;
                if (wp < (1u << 27))                           /* short attack: no click */
                    w = (w * (int32_t)(wp >> 12)) >> 15;
            }
            x = (x * w) >> 15;
        }
        out[i] += voice_amp(xt_tone(v, x, k), m, i) * 2;
        ph += m->inc;
        if (ph < m->inc)
            pulsar_pulse(p, v, m);
    }
    v->ph[0] = ph;
}
/* {FORM, CYC, WAVE, WIND, MASK, BRST, ALT, TONE} */
static const preset_t PULSAR_PRESETS[] = {
    {"VOXPULSE", {62, 3, 0, 0, 0, 0, 0, 110},   {25, 70, 100, 50}, 0, 0, FX(0, 20, 20, 35)},
    {"ZAPBASS",  {55, 2, 2, 1, 0, 0, 0, 100},   {0, 70, 80, 25},   0, 1, FX(10, 0, 0, 10)},
    {"GEIGER",   {82, 6, 0, 2, 45, 0, 7, 120},  {0, 90, 90, 60},   0, 0, FX(0, 0, 45, 45)},
    {"MORSE",    {70, 4, 1, 0, 0, 4, 12, 105},  {0, 70, 110, 30},  0, 1, FX(0, 0, 40, 25)},
    {"TWOTONE",  {60, 4, 0, 0, 0, 1, 19, 115},  {5, 80, 90, 55},   0, 0, FX(0, 30, 30, 40)},
    {"BUZZCHOIR",{68, 6, 3, 0, 15, 0, 0, 80},   {75, 90, 105, 85}, 0, 0, FX(0, 60, 20, 70)},
};
static const engine_t ENG_PULSAR = {
    .name = "PULSAR", .page_title = {"PULSE", "PATTERN"},
    .edit = {
        {"FORM", F_PCT,  0, 127, 62, 0, 0}, {"CYC",  F_INT,  1, 8, 3, 0, 0},
        {"WAVE", F_ENUM, 0, 3, 0, N_PLS_WAVE, 0}, {"WIND", F_ENUM, 0, 2, 0, N_PLS_WIND, 0},
        {"MASK", F_PCT,  0, 120, 0, 0, 0}, {"BRST", F_ENUM, 0, 7, 0, N_PLS_BRST, 0},
        {"ALT",  F_INT,  0, 36, 0, 0, "st"}, {"TONE", F_PCT, 0, 127, 110, 0, 0},
    },
    .presets = PULSAR_PRESETS, .npresets = NELEM(PULSAR_PRESETS),
    .note_on = pulsar_note_on, .render = pulsar_render,
    .knob = {P_E0, P_E4, P_E5, P_REL}, .keep = 0x30,
};

/* ------------------------------------------------------------ TERRAIN --- */
/* Wave terrain: a point circles over a 2-D surface; the height under it is the sound.
 *   E0 MAP   RIPL WEAV SADL FOLD BITS      E1 ZOOM  surface detail (limited on high notes)
 *   E2 RATIO y speed against x             E3 SIZE  orbit radius
 *   E4 X, E5 Y  orbit centre               E6 DRFT  the centre wanders
 *   E7 TONE
 * ph[0] x, ph[1] y, ph[2] drift */
static const char *const N_TER_MAP[] = {"RIPL", "WEAV", "SADL", "FOLD", "BITS"};
static const char *const N_TER_RAT[] = {"1", "2", "3", "3/2", "1+", "4", "5", "1/2"};
static const uint16_t TER_RAT[8] = {256, 512, 768, 384, 257, 1024, 1280, 128};   /* Q8 */

/* x, y Q15; z = zoom in Q8 cycles per unit */
static inline int32_t terrain_at(uint32_t map, int32_t x, int32_t y, uint32_t z)
{
    uint32_t px = (uint32_t)x * z << 9, py = (uint32_t)y * z << 9;   /* z cycles over 0..1 */
    switch (map) {
    case 0:                                                          /* rings */
        return sine_i((uint32_t)((x * x >> 16) + (y * y >> 16)) * z << 10);
    case 1:
        return (sine_i(px) * sine_i(py + 0x40000000u)) >> 15;
    case 2:                                                          /* saddle */
        return sine_i((uint32_t)((x * y) >> 15) * z << 10);
    case 3:
        return sine_i(px + ((uint32_t)sine_i(py) << 16));
    default:                                                         /* digital */
        return (int32_t)((((px >> 24) ^ (py >> 24)) & 0xF0u) << 8) - 30720;
    }
}
static void terrain_note_on(track_t *t, voice_t *v)
{
    (void)t;
    v->ph[0] = v->ph[1] = 0;
    v->ph[2] = v->age * 2654435761u;
}
static void terrain_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    uint32_t map = clamp(p[P_E0], 0, 4), ratio = TER_RAT[clamp(p[P_E2], 0, 7)];
    uint32_t ph = v->ph[0], qh = v->ph[1], qinc = (uint32_t)(((uint64_t)m->inc * ratio) >> 8), i;
    int32_t zoom = clamp((p[P_E1] << 8) + m->shape - (64 << 8), 0, 127 << 8) >> 4;   /* 0..2032 */
    int32_t zmax = (int32_t)(0x40000000u / ((m->inc >> 8) + qinc / 256u + 1u));
    int32_t rad = clamp(p[P_E3], 0, 127) * 180, drift = clamp(p[P_E6], 0, 127);
    int32_t cx = clamp(p[P_E4], -64, 63) * 256, cy = clamp(p[P_E5], -64, 63) * 256;
    uint32_t z;
    int32_t k = xt_coef(p[P_E7], m);
    z = (uint32_t)(96 + (zoom < zmax ? zoom : zmax));
    v->ph[2] += (uint32_t)drift * 40000u;                            /* up to ~1.7 Hz */
    cx += (sine_i(v->ph[2]) * drift) >> 9;
    cy += (sine_i((v->ph[2] >> 1) * 3u) * drift) >> 9;
    for (i = 0; i < n; i++) {
        int32_t x = clamp(cx + ((sine_i(ph) * rad) >> 15), -32767, 32767);
        int32_t y = clamp(cy + ((sine_i(qh + 0x40000000u) * rad) >> 15), -32767, 32767);
        int32_t s = terrain_at(map, x, y, z) * 3 / 4;
        out[i] += voice_amp(xt_tone(v, s, k), m, i) * 2;
        ph += m->inc;
        qh += qinc;
    }
    v->ph[0] = ph;
    v->ph[1] = qh;
}
/* {MAP, ZOOM, RATIO, SIZE, X, Y, DRFT, TONE} */
static const preset_t TERRAIN_PRESETS[] = {
    {"POND",     {0, 40, 0, 90, 20, 10, 30, 105}, {40, 90, 100, 80}, 0, 0, FX(0, 40, 25, 60)},
    {"LOOM",     {1, 45, 1, 100, 0, 0, 0, 100},   {0, 75, 60, 40},   0, 0, FX(0, 20, 30, 35)},
    {"SADDLE",   {2, 55, 4, 110, 0, 0, 0, 110},   {20, 80, 100, 60}, 0, 0, FX(0, 30, 20, 45)},
    {"FOLDBASS", {3, 30, 0, 80, 8, -12, 0, 85},   {0, 70, 80, 20},   0, 1, FX(15, 0, 0, 10)},
    {"CIRCUIT",  {4, 38, 3, 105, 5, 9, 10, 100},  {0, 65, 40, 30},   0, 0, FX(0, 0, 40, 25)},
    {"MIRAGE",   {3, 50, 2, 70, -10, 20, 100, 90},{90, 90, 110, 95}, 0, 0, FX(0, 60, 30, 75)},
};
static const engine_t ENG_TERRAIN = {
    .name = "TERRAIN", .page_title = {"LAND", "ORBIT"},
    .edit = {
        {"MAP",  F_ENUM, 0, 4, 0, N_TER_MAP, 0}, {"ZOOM", F_PCT, 0, 127, 40, 0, 0},
        {"RATIO",F_ENUM, 0, 7, 0, N_TER_RAT, 0}, {"SIZE", F_PCT, 0, 127, 90, 0, 0},
        {"X",    F_BIPCT,-64, 63, 0, 0, 0},      {"Y",    F_BIPCT,-64, 63, 0, 0, 0},
        {"DRFT", F_PCT,  0, 127, 0, 0, 0},       {"TONE", F_PCT, 0, 127, 105, 0, 0},
    },
    .presets = TERRAIN_PRESETS, .npresets = NELEM(TERRAIN_PRESETS),
    .note_on = terrain_note_on, .render = terrain_render,
    .knob = {P_E1, P_E3, P_E6, P_REL}, .keep = 0x30,
};

/* --------------------------------------------------------------- BYTE --- */
/* Bytebeat, played in tune: t counts 256 steps a note period, so the low 8 bits are the pitch and the
 * higher ones (periods) make the timbre move.
 *   E0 ALGO  XOR AND MULT TRI OR SHFT     E1 A, E2 B  the formula's numbers
 *   E3 EVOL  how fast it moves (0: still) E4 BITS  1..8
 *   E5 BODY  blend towards a sine         E6 TONE
 *   E7 SUB   an octave-down square
 * ph[0] phase, s[0] periods */
static const char *const N_BYTE_ALGO[] = {"XOR", "AND", "MULT", "TRI", "OR", "SHFT"};

static inline uint32_t byte_at(uint32_t algo, uint32_t x, uint32_t ev, uint32_t a, uint32_t b)
{
    switch (algo) {
    case 0:  return (x ^ (a * 2u + ev)) + (x & (b * 2u));
    case 1:  return (x * (1u + (a >> 4))) & (ev + b + (x >> 2)) << 1;
    case 2:  return ((x * x * (1u + (a >> 3))) >> 7) ^ (b + ev);
    case 3:  return ((x < 128u ? x : 255u - x) * (2u + (a >> 4))) ^ ((ev * (b >> 3)) & x);
    case 4:  return ((x * (1u + (a >> 5))) & 255u) | (((x * (2u + (b >> 5)) + ev) & 255u) >> 1);
    default: return (((ev << 8 | x) * (1u + (a >> 4))) >> (b >> 5)) ^ (x >> 1);
    }
}
static void byte_note_on(track_t *t, voice_t *v)
{
    (void)t;
    v->ph[0] = v->ph[1] = 0;
    v->s[0] = 0;
}
static void byte_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    uint32_t algo = clamp(p[P_E0], 0, 5), b = clamp(p[P_E2], 0, 127), i, j;
    uint32_t a = (uint32_t)(clamp((p[P_E1] << 8) + m->shape - (64 << 8), 0, 127 << 8) >> 8);
    uint32_t evol = clamp(p[P_E3], 0, 127), mask = 0xFFu & (0xFF00u >> clamp(p[P_E4], 1, 8));
    uint32_t ph = v->ph[0], half = m->inc >> 1;
    int32_t body = clamp(p[P_E5], 0, 127), sub = clamp(p[P_E7], 0, 127);
    int32_t k = xt_coef(p[P_E6], m);
    for (i = 0; i < n; i++) {
        int32_t s = 0, x;
        for (j = 0; j < 2u; j++) {                       /* two points a sample: less harsh aliasing */
            uint32_t ev = evol ? ((uint32_t)v->s[0] * evol) >> 10 : 0u;
            s += (int32_t)(byte_at(algo, ph >> 24, ev & 255u, a, b) & mask) - 128;
            ph += half;
            if (ph < half)
                v->s[0]++;
        }
        x = s * 96;                                      /* (s is -256..254) */
        x += ((sine_i(ph) * 3 / 4 - x) * body) >> 7;
        x += (((v->s[0] & 1) ? 12000 : -12000) * sub) >> 7;
        out[i] += voice_amp(xt_tone(v, clamp(x, -32767, 32767), k), m, i) * 2;
    }
    v->ph[0] = ph;
}
/* {ALGO, A, B, EVOL, BITS, BODY, TONE, SUB} */
static const preset_t BYTE_PRESETS[] = {
    {"CARTRIDGE", {0, 32, 16, 0, 8, 20, 100, 0},   {0, 75, 70, 30},  0, 0, FX(0, 0, 30, 25)},
    {"GLITCHBAS", {1, 40, 30, 20, 8, 40, 90, 60},  {0, 70, 90, 20},  0, 1, FX(0, 0, 10, 10)},
    {"SQUARED",   {2, 20, 8, 12, 8, 30, 95, 0},    {10, 80, 90, 50}, 0, 0, FX(0, 40, 30, 40)},
    {"ARCADE",    {3, 48, 50, 45, 6, 10, 110, 0},  {0, 85, 60, 40},  0, 0, FX(0, 0, 45, 30)},
    {"MODEM",     {4, 70, 100, 90, 8, 0, 100, 0},  {0, 90, 100, 30}, 0, 1, FX(0, 0, 35, 20)},
    {"SLOWROT",   {5, 30, 40, 8, 8, 40, 95, 30},   {80, 90, 110, 95},0, 0, FX(0, 50, 30, 70)},
};
static const engine_t ENG_BYTE = {
    .name = "BYTE", .page_title = {"CODE", "OUT"},
    .edit = {
        {"ALGO", F_ENUM, 0, 5, 0, N_BYTE_ALGO, 0}, {"A",    F_INT, 0, 127, 32, 0, 0},
        {"B",    F_INT,  0, 127, 16, 0, 0},        {"EVOL", F_PCT, 0, 127, 0, 0, 0},
        {"BITS", F_INT,  1, 8, 8, 0, 0},           {"BODY", F_PCT, 0, 127, 20, 0, 0},
        {"TONE", F_PCT,  0, 127, 100, 0, 0},       {"SUB",  F_PCT, 0, 127, 0, 0, 0},
    },
    .presets = BYTE_PRESETS, .npresets = NELEM(BYTE_PRESETS),
    .note_on = byte_note_on, .render = byte_render,
    .knob = {P_E1, P_E2, P_E3, P_REL}, .keep = 0x30,
};
