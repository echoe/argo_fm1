/* PULSAR, TERRAIN, BYTE: every preset's level, peak and cost, and every parameter at its corners (run with
 * -fsanitize=undefined). With a folder as argument: a WAV of each preset. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#define main hostsim_main
#include "hostsim.c"
#undef main

#define LEN (FS * 2)
static double play(uint32_t e, uint32_t pi, int flat, uint32_t note, int16_t *wav, double *peak)
{
    static int32_t b[CTL];
    double sq = 0, pk = 0;
    uint32_t i, k;
    memset(trk, 0, sizeof trk);
    host_tracks_init();
    host_preset(&trk[0], e, pi);
    trk[0].p[P_VOICE] = V_POLY;
    trk[0].p[P_CHOR] = trk[0].p[P_DLY] = trk[0].p[P_REV] = 0;
    if (flat) { trk[0].p[P_ATK] = 0; trk[0].p[P_SUS] = 127; trk[0].p[P_ED_FLT] = 0; }
    trk_note_on(&trk[0], note, 100);
    for (i = 0; i < LEN / CTL; i++) {
        memset(b, 0, sizeof b);
        track_render(&trk[0], b, CTL);
        for (k = 0; k < CTL; k++) {
            double x = b[k] / 32768.0;
            sq += x * x;
            if (fabs(x) > pk) pk = fabs(x);
            if (wav) wav[i * CTL + k] = (int16_t)clamp(b[k] * 3, -32767, 32767);
        }
    }
    if (peak) *peak = pk;
    return sqrt(sq / (LEN / CTL * CTL));
}
int main(int argc, char **argv)
{
    static const uint32_t E[3] = {ENGI_PULSAR, ENGI_TERRAIN, ENGI_BYTE};
    static int16_t wav[LEN];
    uint32_t i, pi, k, q;
    int bad = 0;
    double pk, ref = play(0, 0, 1, 60, 0, &pk);
    for (i = 0; i < 4; i++) {
        uint32_t e = i < 3 ? E[i] : 0;
        clock_t c = clock();
        for (q = 0; q < 200; q++) play(e, 0, 1, 60, 0, 0);
        printf("cost %-8s %.2f s\n", ENGINES[e]->name, (double)(clock() - c) / CLOCKS_PER_SEC);
    }
    for (i = 0; i < 3; i++)
        for (pi = 0; pi < ENGINES[E[i]]->npresets; pi++) {
            const char *nm = ENGINES[E[i]]->presets[pi].name;
            double db = 20 * log10(play(E[i], pi, 1, 60, 0, &pk) / ref + 1e-9);
            int ok = db > -6 && db < 4;
            bad += !ok;
            printf("%-8s %-10s %+5.1f dB peak %.2f %s\n", ENGINES[E[i]]->name, nm, db, pk, ok ? "" : "LEVEL");
            if (argc > 1) {
                char path[256];
                FILE *f;
                uint32_t h[11] = {0x46464952u, 36 + sizeof wav, 0x45564157u, 0x20746d66u, 16, 0x10001u, FS, FS * 2, 0x100002u, 0x61746164u, sizeof wav};
                play(E[i], pi, 0, ENGINES[E[i]]->presets[pi].mono ? 40 : 60, wav, 0);
                snprintf(path, sizeof path, "%s/%s_%s.wav", argv[1], ENGINES[E[i]]->name, nm);
                if ((f = fopen(path, "wb"))) { fwrite(h, 1, 44, f); fwrite(wav, 1, sizeof wav, f); fclose(f); }
            }
        }
    srand(1);
    for (i = 0; i < 3; i++)
        for (q = 0; q < 400; q++) {
            static int32_t b[CTL];
            memset(trk, 0, sizeof trk);
            host_tracks_init();
            host_preset(&trk[0], E[i], 0);
            for (k = 0; k < 8; k++) {
                const param_desc_t *d = &ENGINES[E[i]]->edit[k];
                int r = rand() % 3;
                trk[0].p[P_E0 + k] = (int16_t)(r == 0 ? d->min : r == 1 ? d->max : d->min + rand() % (d->max - d->min + 1));
            }
            trk_note_on(&trk[0], (uint32_t)(rand() % 128), 127);
            for (k = 0; k < 100; k++) { memset(b, 0, sizeof b); track_render(&trk[0], b, CTL); }
        }
    printf(bad ? "extra: %d level failures\n" : "extra: ok\n", bad);
    return bad != 0;
}
