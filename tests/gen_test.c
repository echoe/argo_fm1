/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* The ARP's GEN mode (seq.c gen_*, 1.6_sequences), on the real sequencer and UI sources (with the stubs of tests/ui_test.c):
 *   pitch     every note in the track's SCALE over ROOT + OCT octaves (TRN added), re-pitched as they are turned
 *   density   DENS 0 nothing, 127 every step; a lower DENS plays a subset of what a higher one plays (the same loop)
 *   chord     CHORD 0 single notes; from 1 a fifth or a third, triads, sevenths, 9ths and quartals as it grows; all in the scale
 *   evolve    EVOLVE 0 the same loop every time; more changes more of the steps each loop
 *   style     the ALGO knob is the STYLE (its byte >> 4, 8 of them): FREE the walk's own notes; POWER, BOUNCE and DRUMS the fifths,
 *              the bounce and the drum's pattern (the old marks 42 / 84 / 127 still land on them); DRIFT soft and sparse; ACID
 *              16ths with the off-beat accents and a root pedal; EUCLID evenly spread hits that only grow with DENS; MOTIF an
 *              8-step motif repeated; picking one loads its knobs and makes the pattern again
 *   play      only while the music plays, from the first step; the keys play as with the arp OFF; leaving GEN starts it over
 * Built and run by tests/run_tests.sh. */
#define UI_TEST_NO_MAIN 1
#include "ui_test.c"

#define LOOP_N 16u
static track_t *gen_track(void)
{
    track_t *t;
    ui_power_on();
    song.sel = 0;
    t = &trk[0];
    track_defaults_steps(t);
    motion_clear(t);
    memset(gen, 0, sizeof gen);
    gen_defaults();
    t->p[P_AMODE] = AM_GEN; t->p[P_ARATE] = 2; t->p[P_AOCT] = 2; t->p[P_AGATE] = 64; t->p[P_APROB] = 127; t->p[P_ASWING] = 0;
    t->p[P_SLEN] = (int16_t)LOOP_N; t->p[P_ROOT] = 0; t->p[P_SCALE] = 1; t->p[P_TRANS] = 0; t->p[P_VOICE] = V_POLY;
    song.g[G_SWING] = 0; song.g[G_BPM] = 120;
    gen_set[0][GS_DENS] = 127; gen_set[0][GS_CHORD] = 0; gen_set[0][GS_EVOLVE] = 0;
    song.playing = 1;
    t->arp_pos = 0xFFFFFFF; t->arp_idx = 0xFFFFFFFFu; t->armp = AM_GEN;
    return t;
}
/* the note-ons of `loops` loops of the track: (arp step, note, velocity) triples; returns how many */
typedef struct { uint8_t step, note, vel; } hit_t;
static uint32_t listen(track_t *t, uint32_t loops, hit_t *h, uint32_t hmax)
{
    uint32_t blocks = loops * LOOP_N * div_samples(2) / CTL + 2u, b, n = 0, i;
    for (b = 0; b < blocks; b++) {
        uint32_t v0 = vage;
        arp_tick(t, CTL);
        for (; v0 < vage; v0++)
            for (i = 0; i < NVOICE; i++)
                if (t->v[i].age == v0 + 1u && n < hmax) {
                    h[n].step = (uint8_t)(t->arp_idx % LOOP_N);
                    h[n].note = t->v[i].note;
                    h[n++].vel = t->v[i].vel;
                }
    }
    return n;
}
static uint32_t in_scale(const track_t *t, uint32_t note)
{
    return (scale_mask(t) >> (((int32_t)note - t->p[P_ROOT] - t->p[P_TRANS] + 120) % 12)) & 1u;
}
static uint32_t steps_mask(const hit_t *h, uint32_t n)
{
    uint32_t m = 0, i;
    for (i = 0; i < n; i++)
        m |= 1u << h[i].step;
    return m;
}

int main(void)
{
    int bad = 0, ok;
    static hit_t h[1024], h2[1024];
    track_t *t;
    uint32_t n, i, m0, m1, m2, m3;

    t = gen_track();
    n = listen(t, 1, h, 1024);
    ok = n == LOOP_N;
    for (i = 0; i < n; i++)
        ok &= in_scale(t, h[i].note) && h[i].note >= 48 && h[i].note < 48 + 24;
    bad += check("GEN: DENS 127 plays every step of the loop, each note in the scale, over OCT octaves from C3", ok);

    t = gen_track();
    t->p[P_ROOT] = 2; t->p[P_SCALE] = 5; t->p[P_TRANS] = 7; t->p[P_AOCT] = 3;      /* D, pentatonic, +7, 3 octaves */
    n = listen(t, 2, h, 1024);
    ok = n == 2u * LOOP_N;
    for (i = 0; i < n; i++)
        ok &= in_scale(t, h[i].note) && h[i].note >= 48 + 2 + 7 && h[i].note <= 48 + 2 + 7 + 36;
    bad += check("GEN: ROOT, SCALE, TRN and OCT set the pitches (D pentatonic up a fifth over three octaves)", ok);

    /* density: the same loop at several DENS; a lower DENS plays a subset of a higher one's steps */
    t = gen_track();
    gen_set[0][GS_DENS] = 0;
    n = listen(t, 1, h, 1024); ok = n == 0;
    t->arp_pos = 0xFFFFFFF; t->arp_idx = 0xFFFFFFFFu; gen_set[0][GS_DENS] = 40;
    n = listen(t, 1, h, 1024); m0 = steps_mask(h, n);
    t->arp_pos = 0xFFFFFFF; t->arp_idx = 0xFFFFFFFFu; gen_set[0][GS_DENS] = 80;
    n = listen(t, 1, h, 1024); m1 = steps_mask(h, n);
    t->arp_pos = 0xFFFFFFF; t->arp_idx = 0xFFFFFFFFu; gen_set[0][GS_DENS] = 120;
    n = listen(t, 1, h, 1024); m2 = steps_mask(h, n);
    ok &= (m0 & ~m1) == 0 && (m1 & ~m2) == 0 && __builtin_popcount(m0) < __builtin_popcount(m2) && __builtin_popcount(m2) >= 12;
    bad += check("GEN: DENS 0 plays nothing; more DENS adds steps to the same loop, never moves them", ok);

    /* chord */
    t = gen_track();
    n = listen(t, 1, h, 1024);
    ok = n == LOOP_N;                                       /* CHORD 0: one note a step */
    t->arp_pos = 0xFFFFFFF; t->arp_idx = 0xFFFFFFFFu; gen_set[0][GS_CHORD] = 127;
    n = listen(t, 1, h, 1024);
    {
        uint32_t per[LOOP_N] = {0}, mx = 0, mn = 99;
        for (i = 0; i < n; i++) { per[h[i].step]++; ok &= in_scale(t, h[i].note); }
        for (i = 0; i < LOOP_N; i++) { if (per[i] > mx) mx = per[i]; if (per[i] < mn) mn = per[i]; }
        ok &= n > 2u * LOOP_N && mn >= 3u && mx <= 4u;       /* every step a chord of 3 or 4 notes at CHORD 127 */
    }
    t->arp_pos = 0xFFFFFFF; t->arp_idx = 0xFFFFFFFFu; gen_set[0][GS_CHORD] = 40;
    n = listen(t, 1, h, 1024);
    {
        uint32_t per[LOOP_N] = {0}, mx = 0;
        for (i = 0; i < n; i++) per[h[i].step]++;
        for (i = 0; i < LOOP_N; i++) if (per[i] > mx) mx = per[i];
        ok &= mx == 3u;                                      /* triads at 32..63 */
    }
    t->arp_pos = 0xFFFFFFF; t->arp_idx = 0xFFFFFFFFu; gen_set[0][GS_CHORD] = 8;
    n = listen(t, 1, h, 1024);
    {
        uint32_t per[LOOP_N] = {0}, mx = 0;
        for (i = 0; i < n; i++) per[h[i].step]++;
        for (i = 0; i < LOOP_N; i++) if (per[i] > mx) mx = per[i];
        ok &= mx <= 2u;                                      /* a fifth or a third below 32 */
    }
    bad += check("GEN: CHORD 0 single notes; low a fifth or third, then triads, sevenths and extended chords (3..4 notes), all in the scale", ok);

    /* evolve */
    t = gen_track();
    gen_set[0][GS_DENS] = 127; gen_set[0][GS_EVOLVE] = 0;
    n = listen(t, 3, h, 1024);
    ok = n == 3u * LOOP_N;
    for (i = 0; i < LOOP_N; i++)
        ok &= h[i].note == h[LOOP_N + i].note && h[i].note == h[2u * LOOP_N + i].note;      /* the same loop three times */
    {
        uint32_t chg_lo = 0, chg_hi = 0, loops = 16u, l, k;
        t = gen_track(); gen_set[0][GS_EVOLVE] = 24;
        n = listen(t, loops, h, 1024);
        for (l = 1; l < loops && n >= (l + 1u) * LOOP_N; l++)
            for (k = 0; k < LOOP_N; k++)
                chg_lo += h[l * LOOP_N + k].note != h[(l - 1u) * LOOP_N + k].note;
        t = gen_track(); gen_set[0][GS_EVOLVE] = 127;
        n = listen(t, loops, h2, 1024);
        for (l = 1; l < loops && n >= (l + 1u) * LOOP_N; l++)
            for (k = 0; k < LOOP_N; k++)
                chg_hi += h2[l * LOOP_N + k].note != h2[(l - 1u) * LOOP_N + k].note;
        ok &= chg_lo > 0u && chg_hi > chg_lo * 2u && chg_lo < (loops - 1u) * LOOP_N / 2u;    /* gentle at 24, much more at 127 */
        for (i = 0; i < n; i++) ok &= in_scale(t, h2[i].note);
    }
    bad += check("GEN: EVOLVE 0 repeats the loop; some steps change each loop at 24, many more at 127, always in the scale", ok);

    /* algo: 0 the walk's own notes (above); at the marks the fifths, the bounce and the drum's pattern; between, a steady blend */
    t = gen_track();
    gen_set[0][GS_ALGO] = 42;
    n = listen(t, 1, h, 1024);
    ok = n == LOOP_N;
    for (i = 0; i < n; i++) {
        int32_t pc = (int32_t)h[i].note - 48 - t->p[P_ROOT] - t->p[P_TRANS];
        ok &= (pc % 12) == 0 || (pc % 12) == 7;            /* a root or a fifth */
    }
    bad += check("GEN: ALGO at its first mark every note a root or a fifth of the scale", ok);

    t = gen_track();
    gen_set[0][GS_ALGO] = 84;
    n = listen(t, 1, h, 1024);
    ok = n == LOOP_N;
    for (i = 0; i < n; i++) {
        int32_t oct = ((int32_t)h[i].note - 48 - t->p[P_ROOT] - t->p[P_TRANS]) / 12;
        ok &= oct == (int32_t)(h[i].step & 1u);            /* the lower half on the even steps, the upper on the odd */
    }
    bad += check("GEN: ALGO at its second mark the bounce: the lower octave on the even steps, the upper on the odd", ok);

    t = gen_track();
    gen_set[0][GS_ALGO] = 127;
    n = listen(t, 1, h, 1024);
    {
        uint32_t iv0 = 0, base;
        while (!((scale_mask(t) >> iv0) & 1u))
            iv0++;
        base = 48u + (uint32_t)t->p[P_ROOT] + iv0 + (uint32_t)t->p[P_TRANS];
        ok = n == LOOP_N;
        for (i = 0; i < n; i++)
            ok &= h[i].note == (h[i].step & 1u ? base + 12u : base) && h[i].vel == (h[i].step & 1u ? 80u : 116u);
    }
    bad += check("GEN: ALGO at the most the drum's pattern: the root on the even steps, an octave up on the odd, the even strong, the odd soft", ok);

    /* styles: picking one loads its knobs and starts the pattern over; each plays in the scale, steadily loop after loop */
    t = gen_track();
    gen_style_pick(0, 4);
    ok = gen_style_of(0) == 4u && gen_set[0][GS_DENS] == GSTYLE[4].dens && gen_set[0][GS_CHORD] == GSTYLE[4].chord &&
         gen_set[0][GS_EVOLVE] == GSTYLE[4].evolve && !gen[0].ready;
    gen_style_pick(0, 99);                                  /* (out of the list: the last) */
    ok &= gen_style_of(0) == GEN_ALL - 1u;
    gen_set[0][GS_TSTY] = 0; gen_set[0][GS_ALGO] = 255;       /* (a damaged byte: the last of the eight, no overrun) */
    ok &= gen_style_of(0) == GEN_STYLES - 1u;
    gen_set[0][GS_ALGO] = 42; ok &= gen_style_of(0) == 2u;
    gen_set[0][GS_ALGO] = 84; ok &= gen_style_of(0) == 5u;
    gen_set[0][GS_ALGO] = 127; ok &= gen_style_of(0) == 7u;
    bad += check("GEN STYLE: picking one loads its DENS, CHORD, EVOLVE and remakes the pattern; the old ALGO marks keep their algorithms", ok);

    {
        uint32_t s0;
        ok = 1;
        for (s0 = 0; s0 < GEN_STYLES; s0++) {
            t = gen_track();
            gen_style_pick(0, s0);
            gen_set[0][GS_DENS] = 126; gen_set[0][GS_EVOLVE] = 0; gen_set[0][GS_CHORD] = 0;
            n = listen(t, 2, h, 1024);
            ok &= n >= LOOP_N;
            for (i = 0; i < n; i++)
                ok &= in_scale(t, h[i].note);
            {
                uint32_t j = 1;                             /* the loop's hits, then the same again (a rest keeps its place: by step) */
                while (j < n && h[j].step > h[j - 1u].step)
                    j++;
                ok &= j < n && n >= 2u * j;
                for (i = 0; i < j && 2u * j <= n; i++)
                    ok &= h[i].note == h[j + i].note && h[i].step == h[j + i].step;
            }
        }
    }
    bad += check("GEN STYLE: every style plays in the scale, the same notes loop after loop at EVOLVE 0", ok);

    t = gen_track(); gen_style_pick(0, 1);                  /* DRIFT: soft */
    gen_set[0][GS_DENS] = 126; gen_set[0][GS_EVOLVE] = 0;
    n = listen(t, 1, h, 1024);
    for (ok = n > 0, i = 0; i < n; i++)
        ok &= h[i].vel <= 84u;
    t = gen_track(); gen_style_pick(0, 3);                  /* ACID: the off-beat 8ths (step 2 of each 4) strong, the rest not */
    gen_set[0][GS_DENS] = 126; gen_set[0][GS_EVOLVE] = 0;
    n = listen(t, 1, h, 1024);
    for (ok &= n > 0, i = 0; i < n; i++)
        ok &= (h[i].step & 3u) == 2u ? h[i].vel >= 111u : h[i].vel <= 96u;
    bad += check("GEN STYLE: DRIFT stays soft; ACID accents the off-beat 8ths", ok);

    {
        uint32_t cnt[3], d, k;
        for (k = 0; k < 3; k++) {                           /* EUCLID at DENS 24, 56, 126 (the same loop: a growing set of steps) */
            static const uint8_t DD[3] = {24, 56, 126};
            t = gen_track();
            if (!k) { gen_style_pick(0, 4); gen_set[0][GS_EVOLVE] = 0; }
            gen_set[0][GS_DENS] = DD[k];
            t->arp_pos = 0xFFFFFFF; t->arp_idx = 0xFFFFFFFFu;
            if (k) { gen_style_pick(0, 4); gen_set[0][GS_EVOLVE] = 0; gen_set[0][GS_DENS] = DD[k]; }
            n = listen(t, 1, h, 1024);
            cnt[k] = (uint32_t)__builtin_popcount(steps_mask(h, n));
        }
        ok = cnt[0] == 3u && cnt[1] == 7u && cnt[2] == LOOP_N;       /* 8 DENS to a hit */
        t = gen_track(); gen_style_pick(0, 4); gen_set[0][GS_EVOLVE] = 0; gen_set[0][GS_DENS] = 56;   /* spread: no gap over 5 steps */
        n = listen(t, 1, h, 1024); m0 = steps_mask(h, n);
        for (d = 0, k = 0, i = 0; i < 2u * LOOP_N; i++) {
            if ((m0 >> (i % LOOP_N)) & 1u) k = 0; else k++;
            d = k > d ? k : d;
        }
        ok &= d <= 5u;
        bad += check("GEN STYLE: EUCLID spreads its hits (no long gaps) and DENS only adds steps", ok);
    }

    t = gen_track(); gen_style_pick(0, 6);                  /* MOTIF: steps 8..15 repeat 0..7's rhythm, a degree or two off */
    gen_set[0][GS_DENS] = 100; gen_set[0][GS_EVOLVE] = 0; gen_set[0][GS_CHORD] = 0;
    n = listen(t, 1, h, 1024);
    m0 = steps_mask(h, n);
    ok = (m0 & 0xFFu) == ((m0 >> 8) & 0xFFu) && __builtin_popcount(m0 & 0xFFu) >= 3;
    for (i = 0; i < n; i++)
        if (h[i].step >= 8u) {
            uint32_t k;
            for (k = 0; k < n; k++)
                if (h[k].step == h[i].step - 8u) {
                    int32_t dn = (int32_t)h[i].note - (int32_t)h[k].note;
                    ok &= dn >= 0 && dn <= 5;               /* two scale degrees up (a third, or 0 at the top of the range) */
                }
        }
    bad += check("GEN STYLE: MOTIF repeats its first 8 steps, rhythm and notes, a scale step or two higher", ok);

    /* play: only while the music plays, from the first step; keys play as with the arp off */
    t = gen_track();
    song.playing = 0;
    n = listen(t, 1, h, 1024);
    ok = n == 0 && t->arp_idx == 0xFFFFFFFFu;
    song.playing = 1;
    n = listen(t, 1, h, 1024);
    ok &= n == LOOP_N && h[0].step == 0;
    {
        uint32_t v0 = vage, k, hit = 0;
        input_on(t, 61, 100);
        for (k = 0; k < NVOICE; k++)
            hit |= t->v[k].age > v0 && t->v[k].note == 61u;
        ok &= t->nheld == 0 && hit;                          /* a key plays itself (it is not fed to the arp) */
    }
    input_off(t, 61);
    t->p[P_AMODE] = AM_UP; input_on(t, 61, 100);
    ok &= t->nheld == 1;                                     /* another mode: as before */
    input_off(t, 61);
    bad += check("GEN: silent while stopped, starts on its first step at PLAY; the keys play as with the arp OFF", ok);

    {
        uint32_t st, k, held, silent = 0, stuck = 0, off = 0, total;
        for (st = GEN_STYLES; st < GEN_ALL; st++) {
            total = 0;
            for (k = 0; k < 4u; k++) {                      /* four seeds, SHAPE at several places, evolving */
                t = gen_track();
                gen_style_pick(0, st);
                gen_set[0][GS_SHAPE] = (uint8_t)(k * 37u);
                gen_set[0][GS_EVOLVE] = 60;
                n = listen(t, 4, h, 1024);
                total += n;
                for (i = 0; i < n; i++)
                    off += !in_scale(t, h[i].note);
                song.playing = 0;
                arp_tick(t, CTL);
                stuck += t->arp_note != 0;
            }
            if (!total) { printf("  silent: %s\n", gen_style_name(st)); silent++; }
            else printf("  %-8s %u notes\n", gen_style_name(st), total);
        }
        (void)held;
        bad += check("GEN TESSERA: every generator plays, in the scale, and STOP leaves no note", !silent && !off && !stuck);
    }
    {
        uint32_t kick = 0, other = 0, k_i;
        t = gen_track();
        t->eng_req = ENGI_DRUM;
        gen_style_pick(0, GEN_STYLES + TG_ATLAS);
        t->arp_pos = 0xFFFFFFF;
        for (k_i = 0; k_i < 200000u / CTL; k_i++) {
            arp_tick(t, CTL);
            kick += t->arp_note == 36; other += t->arp_note == 38 || t->arp_note == 42;
        }
        bad += check("GEN ATLAS on a drum kit plays kick, snare and hat notes", kick && other);
    }

    printf(bad ? "gen test FAILED\n" : "gen tests passed\n");
    return bad != 0;
}
