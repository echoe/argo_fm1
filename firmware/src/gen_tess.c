/* SPDX-License-Identifier: GPL-3.0-only */
/* Tessera's generators (tessera/gen.c, Copyright (C) 2026 Theo Dainis, v3.7.8's, unchanged) as GEN styles,  This file is only the adapter: it sets each generator from DENS, SHAPE and EVOLVE, ticks it once a
 * step, and maps its raw note into the track's scale. Included by seq.c, before gen_fire.
 *   DENS    how full (the generator's own density where it has one, else it thins steps)
 *   SHAPE   the generator's main control (docs/GEN_TESSERA.md)
 *   EVOLVE  how much changes each loop
 */
#define GEN_CELLS 1      /* CELLS and GROW too */
#include "tessera/gen.h"
#include "tessera/gen.c"

typedef struct {
    union {
        gen_turing_t turing; gen_euclid_t euclid; gen_markov_t markov; gen_morph_t morph; gen_grids_t grids;
        gen_bounce_t bounce; gen_awake_t awake; gen_poly_t poly; gen_quad_t quad; gen_constel_t stars;
        gen_series_t series; gen_chord_t chord; gen_cells_t cells; gen_grow_t grow;
    } u;
    uint32_t rnd, seed;
    uint8_t kind;                       /* TG_* + 1; 0: not made */
} tg_lane_t;
static tg_lane_t tg[NTRK];
typedef struct { uint8_t dens, shape, evolve; } tg_knob_t;
static tg_knob_t tg_arp_knob(uint32_t tr)
{
    tg_knob_t k = {gen_set[tr][GS_DENS], (uint8_t)gen_shape(tr), gen_set[tr][GS_EVOLVE]};
    return k;
}
static uint8_t tg_hold[NTRK];           /* CHORDS: steps lane A's chord is still held */
/* the parameters that follow the knobs, set every step */
static void tg_set(tg_lane_t *l, uint32_t kind, tg_knob_t kn)
{
    uint32_t dens = kn.dens, s = kn.shape, ev = kn.evolve;
    uint32_t pct = dens * 100u / 127u, k;
    switch (kind) {
    case TG_TURING:
        l->u.turing.len = (uint8_t)clamp((int32_t)(s / 8u), 2, 16);
        l->u.turing.prob = (uint8_t)(ev * 100u / 127u);
        break;
    case TG_EUCLID:
        l->u.euclid.pulses = (uint8_t)((dens * 16u + 63u) / 127u);
        l->u.euclid.rot = (uint8_t)(s / 8u);
        break;
    case TG_MARKOV:
        l->u.markov.tension = (uint8_t)(s * 100u / 127u);
        l->u.markov.density = (uint8_t)(pct ? pct : 1u);
        break;
    case TG_MORPH:
        l->u.morph.morph_pos = (uint8_t)s;
        break;
    case TG_ATLAS:
        l->u.grids.x = (uint8_t)(s * 2u);
        l->u.grids.dens = (uint8_t)pct;
        l->u.grids.chaos = (uint8_t)(ev * 100u / 127u);
        break;
    case TG_BOUNCE:
    case TG_FALL:
        l->u.bounce.angle = (uint8_t)(s * 90u / 127u);
        break;
    case TG_AWAKE:
        l->u.awake.len_a = (uint8_t)clamp((int32_t)(s / 8u), 1, 16);
        l->u.awake.prob = (uint8_t)pct;
        break;
    case TG_POLY: {
        static const uint8_t DIV[8][4] = {{1, 0, 0, 0}, {2, 3, 0, 0}, {3, 4, 0, 0}, {2, 3, 5, 0},
                                          {3, 4, 5, 0}, {3, 4, 5, 7}, {2, 5, 7, 9}, {5, 7, 11, 13}};
        for (k = 0; k < 4u; k++)
            l->u.poly.div[k] = DIV[s / 16u][k];
        break;
    }
    case TG_QUAD:
        l->u.quad.dir = (uint8_t)(s * GEN_QD_HOLD / 128u);
        l->u.quad.prob = (uint8_t)pct;
        break;
    case TG_STARS:
        l->u.stars.y = (uint8_t)(s * (GEN_CS_ROWS - 1u) / 127u);
        l->u.stars.dens = (uint8_t)pct;
        l->u.stars.keep = (uint8_t)(l->u.stars.col < 16u ? 0u : 100u - ev * 100u / 127u);   /* (lock: once the loop is filled) */
        break;
    case TG_SERIES:
        l->u.series.start = (uint8_t)s;
        break;
    case TG_CHORDS:
        l->u.chord.prog = (uint8_t)(s * GEN_CH_USER / 128u);   /* (every progression but USER) */
        l->u.chord.hit = dens >= 96u ? GEN_CH_STEP : dens >= 64u ? GEN_CH_BEAT : GEN_CH_HOLD;
        break;
    case TG_CELLS:
        l->u.cells.rule = (uint8_t)(s * GEN_CL_RULES / 128u);
        l->u.cells.dens = (uint8_t)(pct ? pct : 1u);
        break;
    case TG_GROW:
        k = s * GEN_GW_PLANTS / 128u;
        if (k != l->u.grow.plant) {
            l->u.grow.plant = (uint8_t)k;
            gen_grow_start(&l->u.grow);
        }
        break;
    default:
        break;
    }
}
static void tg_restart(tg_lane_t *l)     /* PLAY: from the first step again (the material stays) */
{
    switch (l->kind - 1) {
    case TG_EUCLID: l->u.euclid.step_idx = 0; break;
    case TG_MORPH: l->u.morph.step_idx = 0x0Fu; break;
    case TG_ATLAS: l->u.grids.step_idx = 0; break;
    case TG_AWAKE: l->u.awake.pos_a = l->u.awake.pos_b = 0; break;
    case TG_POLY: l->u.poly.tick = 0; l->u.poly.pos = 0; break;
    case TG_QUAD: l->u.quad.pos = 4; break;
    case TG_STARS: gen_constel_start(&l->u.stars); break;
    case TG_SERIES: gen_series_start(&l->u.series); break;
    case TG_CHORDS: gen_chord_start(&l->u.chord); break;
    case TG_CELLS: gen_cells_start(&l->u.cells); break;
    case TG_GROW: gen_grow_start(&l->u.grow); break;
    default: break;
    }
}
static __attribute__((noinline)) void tg_make(tg_lane_t *l, uint32_t kind, tg_knob_t kn)
{
    uint32_t sd;
    memset(l, 0, sizeof *l);
    sd = l->seed = (((uint32_t)rng() << 16) ^ (uint32_t)rng()) | 1u;
    l->rnd = gen_stream(sd);
    l->kind = (uint8_t)(kind + 1u);
    switch (kind) {
    case TG_TURING: l->u.turing.reg = gen_turing_pick(sd); l->u.turing.oct_span = 2; break;
    case TG_EUCLID: l->u.euclid.steps = 16; l->u.euclid.pitch_seed = (uint8_t)(1u + sd % 255u); break;
    case TG_MARKOV: l->u.markov.oct_span = 2; break;
    case TG_MORPH:
        l->u.morph.snap_a = GEN_MORPH_PRESETS[sd & 7u];
        l->u.morph.snap_b = GEN_MORPH_PRESETS[(sd >> 8) & 7u];
        l->u.morph.oct_span = 2;
        break;
    case TG_ATLAS: l->u.grids.y = (uint8_t)(sd >> 8); l->u.grids.toms = 30; break;
    case TG_BOUNCE:
    case TG_FALL:
        l->u.bounce.speed = kind == TG_FALL ? 12 : 23;
        l->u.bounce.balls = kind == TG_FALL ? GEN_BOUNCE_FALL : 2;
        l->u.bounce.angle = 45;
        gen_bounce_serve(&l->u.bounce, sd);
        break;
    case TG_AWAKE: gen_awake_fill(&l->u.awake, sd); l->u.awake.len_b = 5; break;
    case TG_POLY: l->u.poly.span = 2; gen_poly_fill(&l->u.poly, sd); break;
    case TG_QUAD: gen_quad_fill(&l->u.quad, sd); break;
    case TG_STARS: l->u.stars.size = 2; l->u.stars.len = 16; gen_constel_fill(&l->u.stars, sd); break;
    case TG_SERIES: l->u.series.intv = 1; break;
    case TG_CHORDS: l->u.chord.bars = 1; gen_chord_fill(&l->u.chord, sd); break;
    case TG_CELLS: l->u.cells.span = 2; l->u.cells.dens = GEN_CL_DENS; gen_cells_fill(&l->u.cells, sd); break;
    case TG_GROW: l->u.grow.gens = 3; l->u.grow.ang = 1; gen_grow_fill(&l->u.grow, sd); break;
    default: break;
    }
    tg_set(l, kind, kn);
    tg_restart(l);
}
/* lane l's step: made (again) if it is not of this kind */
static void tg_tick(tg_lane_t *l, uint32_t kind, tg_knob_t kn, uint32_t pos, uint32_t period, gen_out_t *o)
{
    gen_clock_t c;
    uint32_t spb = 4u * beat_steps(period);
    if (l->kind != kind + 1u)
        tg_make(l, kind, kn);
    tg_set(l, kind, kn);
    c.pos = (uint8_t)pos;
    c.steps_per_bar = (uint8_t)(spb > 64u ? 64u : spb ? spb : 1u);
    c.root = 0;                          /* (the track's ROOT is added by gen_note) */
    memset(o, 0, sizeof *o);
    o->note = 60; o->vel = 100;
    switch (kind) {
    case TG_TURING: gen_turing_tick(&l->u.turing, &c, &l->rnd, o); break;
    case TG_EUCLID: gen_euclid_tick(&l->u.euclid, &c, &l->rnd, o); break;
    case TG_MARKOV: gen_markov_tick(&l->u.markov, &c, &l->rnd, o); break;
    case TG_MORPH: gen_morph_tick(&l->u.morph, &c, &l->rnd, o); break;
    case TG_ATLAS: gen_grids_tick(&l->u.grids, &c, &l->rnd, o); break;
    case TG_BOUNCE: gen_bounce_tick(&l->u.bounce, &c, &l->rnd, o); break;
    case TG_FALL: gen_fall_tick(&l->u.bounce, &l->rnd, o); break;
    case TG_AWAKE: gen_awake_tick(&l->u.awake, &c, &l->rnd, o); break;
    case TG_POLY: gen_poly_tick(&l->u.poly, &c, &l->rnd, o); break;
    case TG_QUAD: gen_quad_tick(&l->u.quad, &c, &l->rnd, o); break;
    case TG_STARS: gen_constel_tick(&l->u.stars, &c, &l->rnd, o); break;
    case TG_SERIES: gen_series_tick(&l->u.series, o); break;
    case TG_CHORDS: gen_chord_tick(&l->u.chord, &c, o); break;
    case TG_CELLS: gen_cells_tick(&l->u.cells, o, &l->rnd); break;
    case TG_GROW: gen_grow_tick(&l->u.grow, o); break;
    default: break;
    }
    /* the generators with no density of their own: DENS thins them, the same steps each loop */
    if ((kind == TG_TURING || kind == TG_MORPH || kind == TG_BOUNCE || kind == TG_FALL || kind == TG_POLY ||
         kind == TG_SERIES || kind == TG_GROW) &&
        kn.dens < 127u && ((pos * 53u + (l->seed >> 3)) & 127u) >= kn.dens)
        o->gate = 0;
    if (!kn.dens)
        o->gate = 0;
}
static void tg_evolve(tg_lane_t *l, uint32_t evolve)  /* a loop ended */
{
    uint32_t amt = evolve * 100u / 127u;
    if (!amt || !l->kind)
        return;
    switch (l->kind - 1) {               /* (TURING, ATLAS and STARS take EVOLVE every step: tg_set) */
    case TG_EUCLID: gen_euclid_mutate(&l->u.euclid, amt, &l->rnd); break;
    case TG_MARKOV: gen_markov_mutate(&l->u.markov, amt, &l->rnd); break;
    case TG_MORPH: gen_morph_mutate(&l->u.morph, amt, &l->rnd); break;
    case TG_BOUNCE:
    case TG_FALL: gen_bounce_mutate(&l->u.bounce, amt, &l->rnd); break;
    case TG_AWAKE: gen_awake_mutate(&l->u.awake, amt, &l->rnd); break;
    case TG_POLY: gen_poly_mutate(&l->u.poly, amt, &l->rnd); break;
    case TG_QUAD: gen_quad_mutate(&l->u.quad, amt, &l->rnd); break;
    case TG_SERIES: gen_series_mutate(&l->u.series, amt, &l->rnd); break;
    case TG_CHORDS: gen_chord_mutate(&l->u.chord, amt, &l->rnd); break;
    case TG_CELLS: gen_cells_mutate(&l->u.cells, amt, &l->rnd); break;
    case TG_GROW: gen_grow_mutate(&l->u.grow, amt, &l->rnd); break;
    default: break;
    }
}
/* a generator's raw note (natural minor from C2, 36) as a degree of the track's scale of n notes, within r */
static uint32_t tg_degree(uint32_t note, uint32_t n, uint32_t r)
{
    static const uint8_t IDX[12] = {0, 0, 1, 2, 2, 3, 3, 4, 5, 5, 6, 6};
    uint32_t s = note > 36u ? note - 36u : 0u;
    return (s / 12u * n + IDX[s % 12u] * n / 7u) % (r ? r : 1u);
}
static int tg_is_kit(const track_t *t) { return t->eng_req % NENGINES == ENGI_DRUM; }
/* the notes of a step's result into nt[] (at most 4), how many; *deg: the first one's degree (the picture's) */
static uint32_t tg_notes(const track_t *t, uint32_t kind, const gen_out_t *o, uint8_t *nt, uint32_t *deg)
{
    uint8_t iv[12];
    uint32_t n = gen_scale(t, iv), r = gen_range(n, t), k, c = 0, d, raw;
    int kit = tg_is_kit(t);
    *deg = 0;
    if (kind == TG_ATLAS) {
        static const uint8_t KIT[3] = {36, 38, 42};
        for (k = 0; k < GEN_GRIDS_PARTS && c < 4u; k++) {
            if (!(o->parts >> k & 1u))
                continue;
            d = k == 0u ? 0u : k == 1u ? 4u * n / 7u : k == 2u ? n : 2u * n / 7u;
            if (!c)
                *deg = d % r;
            nt[c++] = (uint8_t)(kit ? (k < 3u ? KIT[k] : 45u) : gen_note(t, iv, n, d % r));
        }
        return c;
    }
    for (k = 0; k <= o->more_n && k < 3u; k++) {
        raw = k ? o->more[k - 1u] : o->note;
        d = kind == TG_CHORDS ? (uint32_t)o->note * n / 7u % r : tg_degree(raw, n, r);
        if (!k)
            *deg = d;
        nt[c++] = (uint8_t)(kit ? DRUM_LANE_NOTE[d % NLANE] : gen_note(t, iv, n, d));
    }
    return c;
}
/* lane A's step for a Tessera style: notes as arp_note / arp_ch, CHORD stacked on a single note */
static __attribute__((noinline)) void tg_fire_a(track_t *t, gen_t *g, uint32_t kind, uint32_t i, uint32_t period)
{
    uint32_t tr = trk_index(t), c, k, deg, nc = 0, n, r;
    uint8_t nt[7], iv[12], off[3];
    gen_out_t o;
    tg_tick(&tg[tr], kind, tg_arp_knob(tr), i, period, &o);
    g->thr[i] = 127; g->cthr[i] = 127;
    if (!o.gate || (uint32_t)(rng() & 127u) > (uint32_t)t->p[P_APROB])
        return;
    if (t->arp_note)                     /* (a new note ends a held chord) */
        arp_off(t);
    if (!(c = tg_notes(t, kind, &o, nt, &deg)))
        return;
    n = gen_scale(t, iv);
    r = gen_range(n, t);
    if (c == 1u && !tg_is_kit(t)) {
        g->aux[i] = (uint8_t)(tg[tr].seed >> (i & 15u));
        g->cthr[i] = 0;
        nc = gen_chord(g, i, (uint32_t)gen_set[tr][GS_CHORD], off);
        for (k = 0; k < nc; k++)
            nt[c++] = (uint8_t)gen_note(t, iv, n, deg + off[k]);
    }
    g->deg[i] = (uint8_t)(deg < r ? deg : r - 1u);
    g->thr[i] = 0;
    if (!nc)
        g->cthr[i] = 127;
    t->arp_off = period * (uint32_t)t->p[P_AGATE] / 128u;
    if (o.len)
        t->arp_off = t->arp_off * o.len / 4u;
    if (o.hold > 1u) {
        tg_hold[tr] = (uint8_t)(o.hold > 255u ? 254u : o.hold - 1u);
        t->arp_off += period * tg_hold[tr];
    }
    for (k = 0; k < c && k < 4u; k++) {
        if (k && nt[k] == t->arp_note)
            continue;
        if (!t->arp_note)
            t->arp_note = nt[k];
        else
            t->arp_ch[k - 1u] = nt[k];
        if (rec_on(t))
            rec_note(t, nt[k], o.vel);
        trk_note_on(t, nt[k], o.vel);
    }
}
