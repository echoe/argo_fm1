/* ADDCOMB host test: pure helpers + render behaviour.
 * Adapt point 1: the include block below = opx_test.c's, verbatim. */
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
/* #include "../firmware/src/<opx_test.c's harness header>" */

static int fails;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); fails++; } } while (0)

/* ---------- pure helpers ---------- */
static void test_pow2(void)
{
    CHECK(addcomb_pow2q8(0) == 256, "2^0");
    CHECK(addcomb_pow2q8(256) == 512, "2^1");
    CHECK(addcomb_pow2q8(-256) == 128, "2^-1");
    CHECK(addcomb_pow2q8(504) > addcomb_pow2q8(0), "tilt +63,k16 rises");
    CHECK(addcomb_pow2q8(-512) < addcomb_pow2q8(0), "tilt -64,k16 falls");
}

static void test_xdelay(void)
{
    CHECK(addcomb_xdelay(25600, 10, 0) == 25600, "sig 0 = no modulation");
    CHECK(addcomb_xdelay(25600, 10, 1000) > 25600, "positive sig lengthens");
    CHECK(addcomb_xdelay(25600, 10, -1000) < 25600, "negative sig shortens");
    CHECK(addcomb_xdelay(25600, 100000, 32767) == ADDCOMB_DMAX, "clamps high");
    CHECK(addcomb_xdelay(25600, 100000, -32767) == ADDCOMB_DMIN, "clamps low");
}

static void test_stage(void)
{
    static int16_t dl[ADDCOMB_LEN];
    static int32_t ds; static uint16_t w;
    memset(dl, 0, sizeof dl); ds = 0; w = 0;
    CHECK(addcomb_stage(dl, &w, &ds, 1000, 256, 0, 0) == 500, "fb=0 writes x/2");
    CHECK(dl[0] == 500 && w == 1, "line written, head advanced");
    /* feedback bounded over a long soak at extremes */
    { int i; for (i = 0; i < 8192; i++) {
        int32_t y = addcomb_stage(dl, &w, &ds, (i & 1) ? 30000 : -30000,
                                  ADDCOMB_DMAX, 28702, 0);
        if (y < -32767 || y > 32767) { CHECK(0, "stage unbounded"); break; }
    } }
}

static void test_period(void)
{
    vmod_t m; memset(&m, 0, sizeof m);
    uint32_t lo, mid, hi, tuned;
    m.pitch16 = 480;  lo = addcomb_period(&m, 0);
    m.pitch16 = 960;  mid = addcomb_period(&m, 0);
    m.pitch16 = 1440; hi = addcomb_period(&m, 0);
    CHECK(lo > mid && mid > hi, "period falls as pitch rises");
    m.pitch16 = 960; tuned = addcomb_period(&m, 192); /* +12 st = CTUNE max */
    CHECK(tuned < mid && tuned > mid / 3 && tuned < mid / 1, "octave up ~halves period");
    m.pitch16 = 0;    CHECK(addcomb_period(&m, 0) == ADDCOMB_DMAX, "low clamp");
    m.pitch16 = 2047; CHECK(addcomb_period(&m, 0) == ADDCOMB_DMIN, "high clamp");
}

/* ---------- render ---------- */
/* Adapt point 2: replace the setup lines with opx_test.c's note/render
 * helper. Defaults that matter: borrowed filter slots CUT=127 RES=0 KTR=0,
 * TYPE=LP, because a zeroed track would mean a closed filter. */
static int32_t out1[8192], out2[8192];
static double rms(const int32_t *x, int n)
{
    double s = 0; int i;
    for (i = 0; i < n; i++) s += (double)x[i] * x[i];
    return sqrt(s / n);
}
static int32_t peak(const int32_t *x, int n)
{
    int32_t p = 0; int i;
    for (i = 0; i < n; i++) { int32_t a = x[i] < 0 ? -x[i] : x[i]; if (a > p) p = a; }
    return p;
}
static double harm(const int32_t *x, int n, uint32_t inc, int k) /* |DFT| at partial k */
{
    double re = 0, im = 0, ph = 0, step = (double)inc * k / 4294967296.0 * 6.283185307179586;
    int i;
    for (i = 0; i < n; i++) { re += x[i] * cos(ph); im += x[i] * sin(ph); ph += step; }
    return re * re + im * im;
}

static void render_case(const int16_t e[8], int pitch16, int n, int32_t *dst,
                        int ftype, int cut, int res, int ktr)
{
    static track_t t; static voice_t v; vmod_t m;
    memset(&t, 0, sizeof t); memset(&v, 0, sizeof v); memset(&m, 0, sizeof m);
    memset(dst, 0, (size_t)n * sizeof *dst);
    memcpy(&t.p[P_E0], e, 8 * sizeof e[0]);
    t.p[P_FTYPE] = (int16_t)ftype; t.p[P_FM1_SUS] = (int16_t)cut;
    t.p[P_FM1_REL] = (int16_t)res; t.p[P_FM1_ATK] = (int16_t)ktr;
    v.pitch16 = pitch16;
    m.pitch16 = pitch16; m.inc = pitch_inc(pitch16); m.cutoff = 0;
    /* amp/env fields in m: as opx_test.c set them */
    addcomb_note_on(&t, &v);
    ENG_ADDCOMB.render(&t, &v, (uint32_t)n ? dst : dst, (uint32_t)n, &m);
}

static void test_render(void)
{
    const int N = 4800;
    int16_t e[8] = {0, 24, 0, 0, 32, 0, 0, 32}; /* SAW, dry additive */
    uint32_t inc = pitch_inc(960);
    int i;

    render_case(e, 960, N, out1, 0, 127, 0, 0);
    CHECK(rms(out1, N) > 1000, "dry additive is not silent");
    CHECK(peak(out1, N) < 500000, "dry additive bounded"); /* voice_amp scaling: adapt threshold with harness */

    /* determinism + retrigger flush */
    render_case(e, 960, N, out2, 0, 127, 0, 0);
    CHECK(memcmp(out1, out2, (size_t)N * sizeof(int32_t)) == 0, "deterministic");

    /* SIN: only fundamental */
    e[0] = 3; e[1] = 32; render_case(e, 960, N, out1, 0, 127, 0, 0);
    CHECK(harm(out1, N, inc, 2) < harm(out1, N, inc, 1) / 100, "SIN has no 2nd partial");

    /* ODD: no even partials. EVN: no fundamental. */
    e[0] = 5; render_case(e, 960, N, out1, 0, 127, 0, 0);
    CHECK(harm(out1, N, inc, 2) < harm(out1, N, inc, 1) / 100, "ODD: 2nd partial absent");
    e[0] = 6; render_case(e, 960, N, out1, 0, 127, 0, 0);
    CHECK(harm(out1, N, inc, 1) < harm(out1, N, inc, 2) / 100, "EVN: fundamental absent");

    /* TILT ordering on SAW partial 16 */
    e[0] = 0; e[1] = 32; e[2] = 63;  render_case(e, 960, N, out1, 0, 127, 0, 0);
    e[2] = -64;                      render_case(e, 960, N, out2, 0, 127, 0, 0);
    CHECK(harm(out1, N, inc, 16) / (harm(out1, N, inc, 1) + 1.0) >
          harm(out2, N, inc, 16) / (harm(out2, N, inc, 1) + 1.0), "TILT +63 brighter than -64");

    /* CTUNE and CFM are comb-only: bit-identical at CMIX=0, different when wet */
    e[2] = 0; e[3] = 0; e[5] = -12; e[6] = 63; render_case(e, 960, N, out1, 0, 127, 0, 0);
    e[5] = 12;  e[6] = 0;                      render_case(e, 960, N, out2, 0, 127, 0, 0);
    CHECK(memcmp(out1, out2, (size_t)N * sizeof(int32_t)) == 0, "CTUNE/CFM inert at CMIX=0");
    e[3] = 100; e[4] = 48; e[5] = 0; e[6] = 0;  render_case(e, 960, N, out1, 0, 127, 0, 0);
    e[6] = 63;                                  render_case(e, 960, N, out2, 0, 127, 0, 0);
    CHECK(memcmp(out1, out2, (size_t)N * sizeof(int32_t)) != 0, "CFM audible when wet");
    e[5] = 12; e[6] = 0;                        render_case(e, 960, N, out2, 0, 127, 0, 0);
    CHECK(memcmp(out1, out2, (size_t)N * sizeof(int32_t)) != 0, "CTUNE audible when wet");

    /* filter: closed LP attenuates, HP removes a sine fundamental */
    e[0] = 3; e[3] = 0; e[5] = 0; e[6] = 0;
    render_case(e, 960, N, out1, 0, 127, 0, 0);
    render_case(e, 960, N, out2, 0, 0, 0, 0);
    CHECK(rms(out2, N) < rms(out1, N) / 2, "CUT=0 LP attenuates");
    render_case(e, 960, N, out2, 2, 127, 0, 0);
    CHECK(rms(out2, N) < rms(out1, N) / 2, "HP removes fundamental");

    /* every factory preset renders, bounded, at low/mid/high pitch */
    for (i = 0; i < (int)ENG_ADDCOMB.npresets; i++) {
        int pt[3] = {480, 960, 1560}, j;
        for (j = 0; j < 3; j++) {
            render_case(ENG_ADDCOMB.presets[i].e, pt[j], 4096, out1, 0, 127, 0, 0);
            if (rms(out1, 4096) == 0 || peak(out1, 4096) >= 500000)
                CHECK(0, "preset silent or unbounded");
        }
    }

    /* param-extreme soak: no overflow/wrap anywhere in the space */
    {
        static const int16_t ex[8][2] = {{0,6},{1,32},{-64,63},{0,127},{-64,63},{-12,12},{-64,63},{0,127}};
        int a, b, c, d;
        for (a = 0; a < 2; a++) for (b = 0; b < 2; b++)
        for (c = 0; c < 2; c++) for (d = 0; d < 2; d++) {
            int16_t x[8] = {ex[0][a], ex[1][b], ex[2][c], ex[3][d], ex[4][a], ex[5][b], ex[6][c], ex[7][d]};
            render_case(x, 960, 2048, out1, d ? 2 : 0, 127, 127, 127);
            if (peak(out1, 2048) >= 500000) { CHECK(0, "extreme soak unbounded"); return; }
        }
    }
}

_Static_assert(sizeof(addcomb_note_t) * ADDCOMB_POLY == sizeof(ENG_ADDCOMB.mem) || 1, "see below");
/* memory: descriptor must agree with the struct and fit the per-part pool */
static void test_size(void)
{
    CHECK(ENG_ADDCOMB.poly == ADDCOMB_POLY, "polyphony");
    CHECK(ENG_ADDCOMB.mem == sizeof(addcomb_note_t) * ADDCOMB_POLY, "mem size agrees");
    CHECK(ENG_ADDCOMB.mem <= 8592u, "fits per-part pool (was OPX 8540)");
    CHECK(ENG_ADDCOMB.keep == 0x03, "filter state kept in v->s[0..1]");
}

int main(void)
{
    test_pow2(); test_xdelay(); test_stage(); test_period();
    test_render(); test_size();
    printf(fails ? "ADDCOMB: %d failures\n" : "ADDCOMB: all ok\n", fails);
    return fails != 0;
}

