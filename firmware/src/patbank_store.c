/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* The sequence banks in flash (patbank.c): store s (0..3 the projects A..D, PB_LIVE the music as it is now) has six
 * objects OBJ_PB0 + 6 s + o, each an A/B pair of storage.c. Format 5 (eight tracks, one shared space):
 *   object 4        the meta object: 8 bytes {'P', 'B', 5, 4, the chain masks of tracks 1..4}, the sequence each of them
 *                   plays, their 32 LENs, automation, the chord packs, and last the TABLE (PB_TAB bytes): where each
 *                   track's section is, and which copy (A/B), length and CRC of each data object belong to this save.
 *   objects 0..3, 5 the five data objects: 8 bytes {'P', 'B', 5, o}, then whole track sections, packed by size.
 *   a section       tracks 1..4: GEN's GS_N knobs, then the track's eight sequence lists. Tracks 5..8: engine, preset,
 *                   the sequence played, CHAIN mask, GS_N knobs, P_COUNT values, the FM6 patch, eight LENs, the lists.
 *                   A list: its bitmap size B, the bitmap (step i has something), then those steps, each a mask byte and
 *                   the bytes that differ from the empty step (patbank.c pb_pack_step).
 * Power cuts: a save writes only copies the current meta object does NOT name, then the meta object (the commit). Torn
 * anywhere, the previous meta and every copy it names are untouched. Stores of formats 1..4 are not read. */
#if FELUCCA_PATBANK && FELUCCA_FLASH
#define PB_NBIN 5u                                          /* the data objects of a store */
#define PB_CAP (PB_OBJ_MAX - PB_HDR)                        /* a data object's room for sections */
#define PB_X_FM6 (sizeof ((project_t *)0)->fm6[0])
static uint32_t pb_sec_pre(uint32_t t);                     /* a track's section without its lists */
static uint32_t pb_sec_size(uint32_t t);
#define PB_META_FIX (PB_HDR + NSAV + PB_NSEQ + 2u * PB_NSEQ)
#define PB_OLD_META_FIX (PB_HDR + 2u * PB_OLD_PAT_B + NSAV + PB_NSEQ + 2u * PB_NSEQ)
#define PB_CPK_B ((1u + CPK_USER) * (uint32_t)sizeof(cpack_t))   /* the chord packs (chord.c), after the records */
#define PB_REC_B 3u                              /* an automation record on flash: place (track << 6 | step), id, value (as the project record's) */
#define PB_UX_HDR 6u                             /* 1.9, the sections after the chord packs: 'U', 'X', 1, 0, the count (2 bytes), then per record 4 bytes: */
#define PB_UX_REC 4u                             /* the sequence q (track * 8 + slot), the step (NSTEP_REC..127), id, value: the records of the steps from 64 up */
/* The object's RAM is the project staging RAM (project.c proj_wire_u): a save, a load and the autosave already take turns with
 * it, and a backup noticing proj_wire_gen knows it was reused. It is not kept a 3.8 KB buffer of its own: the pool is full */
#define pb_wire (proj_wire_u.raw)
_Static_assert(sizeof proj_wire_u.raw >= PB_OBJ_MAX, "the sequence bank objects fit the project staging RAM");
_Static_assert(GS_HDR <= 4u && NSAV <= 4u, "the four bytes of an object's header");
_Static_assert(PB_BM <= 16u, "a bitmap is at most 16 bytes");
#define PB_WIRE_USE() (proj_wire_gen++)

/* a record on flash (steps below NSTEP_REC: the 3 bytes the project record has) <-> as it is in RAM */
static void pb_rec_put(uint8_t *d, const motion_event_t *e)
{
    d[0] = (uint8_t)(MO_TRK(e->place) << 6 | MO_STEP(e->place));
    d[1] = e->param;
    d[2] = (uint8_t)e->value;
}
static void pb_rec_get(motion_event_t *e, const uint8_t *d)
{
    e->place = MO_PLACE(d[0] >> 6, d[0] & 63u);
    e->param = d[1];
    e->value = (int8_t)d[2];
}
static uint32_t pb_lo_n(uint32_t q)              /* sequence q's records on steps below NSTEP_REC (not playing: its mirror) */
{
    uint32_t i, n = 0;
    for (i = 0; i < pb_mo[q].count && i < PB_MO_MAX; i++)
        n += pb_mo[q].ev[i].step < NSTEP_REC;
    return n;
}
static uint32_t pb_hi_n(void)                    /* the records from step NSTEP_REC up: of the sequences not playing, and of the playing ones (the live ones) */
{
    uint32_t q, i, n = 0;
    for (q = 0; q < PB_NSEQ; q++)
        if (q % PB_N != pb_cur[q / PB_N])
            for (i = 0; i < pb_mo[q].count && i < PB_MO_MAX; i++)
                n += pb_mo[q].ev[i].step >= NSTEP_REC;
    for (i = 0; i < motion.count; i++)
        n += MO_STEP(motion.event[i].place) >= NSTEP_REC;
    return n;
}
static uint32_t pb_meta_bytes(void)              /* the meta object as pb_build writes it */
{
    uint32_t q, lo = 0, hi = pb_hi_n();
    for (q = 0; q < PB_NSEQ; q++)
        if (q % PB_N != pb_cur[q / PB_N])
            lo += pb_lo_n(q);
    return PB_META_FIX + PB_REC_B * lo + PB_CPK_B + (hi ? PB_UX_HDR + PB_UX_REC * hi : 0u);
}
static int pb_meta_ok(void) { return pb_meta_bytes() + 2u + 5u * NTRK + 7u * 5u <= PB_OBJ_MAX; }

/* ---- objects ---- */
#define PB_G2_B (2u + GS_N - GS_HDR)         /* "G3" and GEN's Tessera / generated track settings, after the sequences (only if set) */
static int pb_g2_used(uint32_t t)
{
    uint32_t k;
    for (k = GS_HDR; k < GS_N; k++)
        if (gen_set[t][k])
            return 1;
    return 0;
}
static uint32_t pb_track_size(uint32_t t)
{
    uint32_t k, n = PB_HDR;
    for (k = 0; k < PB_N; k++)
        n += pb_list_size(t, k);
    if (pb_g2_used(t))
        n += PB_G2_B;
    return n;
}

/* 0..100: how full what holds the sequences is: the arena (the sequences not playing: a switch that finds it full is refused) or a
 * track's flash object (its eight sequences: a SAVE that finds it full is refused), the fuller of the two. The header shows it
 * (ui_draw.c); it is worked out again when the sequences changed (pb_gen) or the arena did */
static uint32_t pb_use_pct(void)
{
    static uint32_t gen = ~0u, au = ~0u, worst;
    uint32_t t, a = pb_aused();
    if (gen != pb_gen || au != a) {
        gen = pb_gen;
        au = a;
        worst = (a * 100u + PB_ARENA_B - 1u) / PB_ARENA_B;
        {                                               /* one track's section, and all of them in the five objects */
            uint32_t sum = 0, free_b = 0, p;
            for (t = 0; t < NTRK; t++) {
                uint32_t n = pb_sec_size(t), e = pb_sec_pre(t) + PB_N * (1u + PB_BM);
                p = n > e ? ((n - e) * 100u + (PB_CAP - e) - 1u) / (PB_CAP - e) : 0u;
                if (p > worst)
                    worst = p;
                sum += n - e;
                free_b += e;
            }
            p = (sum * 100u + 5u * PB_CAP - free_b - 1u) / (5u * PB_CAP - free_b);
            if (p > worst)
                worst = p;
        }
        if (worst > 100u)
            worst = 100u;
    }
    return worst;
}

static void pb_head(uint32_t kind)
{
    memset(pb_wire, 0, PB_HDR);
    pb_wire[0] = 'P'; pb_wire[1] = 'B'; pb_wire[2] = (uint8_t)PB_FMT; pb_wire[3] = (uint8_t)kind;
}
static int pb_hdr_ok(uint32_t kind)         /* pb_wire holds an object of the new format, of this kind */
{
    return pb_wire[0] == 'P' && pb_wire[1] == 'B' && pb_wire[2] == PB_FMT && pb_wire[3] == kind;
}

/* object o -> pb_wire; its length */
static uint32_t pb_build(uint32_t o)
{
    PB_WIRE_USE();
    uint32_t pos = PB_HDR, q, k;
    pb_head(o);
    for (q = 0; q < NSAV; q++)                          /* CHAIN: per track the mask of the chained sequences */
        pb_wire[4u + q] = pb_cmask[q];
    memcpy(pb_wire + pos, pb_cur, NSAV); pos += NSAV;
    memcpy(pb_wire + pos, pb_len, PB_NSEQ); pos += PB_NSEQ;
    for (q = 0; q < PB_NSEQ; q++) {
        int on = q % PB_N != pb_cur[q / PB_N];
        pb_wire[pos++] = on ? (uint8_t)pb_lo_n(q) : 0;
        pb_wire[pos++] = on ? pb_mo[q].on : 0;
    }
    for (q = 0; q < PB_NSEQ; q++)
        if (q % PB_N != pb_cur[q / PB_N])
            for (k = 0; k < pb_mo[q].count && k < PB_MO_MAX; k++)
                if (pb_mo[q].ev[k].step < NSTEP_REC) {
                    motion_event_t ev;
                    pb_ev_to(&ev, q / PB_N, &pb_mo[q].ev[k]);
                    pb_rec_put(pb_wire + pos, &ev);
                    pos += PB_REC_B;
                }
    memcpy(pb_wire + pos, &cpk, sizeof cpk); pos += (uint32_t)sizeof cpk;           /* the chord packs: what the black keys do, the user's */
    for (q = 0; q < CPK_USER; q++) {
        memcpy(pb_wire + pos, &cpk_user[q], sizeof(cpack_t));
        pos += (uint32_t)sizeof(cpack_t);
    }
    {   /* 1.9: the records of the steps from NSTEP_REC up (a project record and a firmware before hold none of them; they ignore this) */
        uint32_t hi = pb_hi_n(), cnt = 0, i;
        if (hi) {
            pb_wire[pos] = 'U'; pb_wire[pos + 1u] = 'X'; pb_wire[pos + 2u] = 1; pb_wire[pos + 3u] = 0;
            pb_wire[pos + 4u] = (uint8_t)hi; pb_wire[pos + 5u] = (uint8_t)(hi >> 8);
            pos += PB_UX_HDR;
            for (q = 0; q < PB_NSEQ; q++) {
                int playing = q % PB_N == pb_cur[q / PB_N];
                if (!playing)
                    for (i = 0; i < pb_mo[q].count && i < PB_MO_MAX; i++) {
                        const pb_ev_t *e = &pb_mo[q].ev[i];
                        if (e->step >= NSTEP_REC && cnt < hi) {
                            pb_wire[pos++] = (uint8_t)q; pb_wire[pos++] = e->step;
                            pb_wire[pos++] = e->param; pb_wire[pos++] = (uint8_t)e->value;
                            cnt++;
                        }
                    }
                else
                    for (i = 0; i < motion.count; i++) {
                        const motion_event_t *e = &motion.event[i];
                        if (MO_TRK(e->place) == q / PB_N && MO_STEP(e->place) >= NSTEP_REC && cnt < hi) {
                            pb_wire[pos++] = (uint8_t)q; pb_wire[pos++] = (uint8_t)MO_STEP(e->place);
                            pb_wire[pos++] = e->param; pb_wire[pos++] = (uint8_t)e->value;
                            cnt++;
                        }
                    }
            }
        }
    }
    return pos;
}

/* ---- the data objects ---- */
#define PB_TAB (2u + 5u * NTRK + 7u * PB_NBIN)
static const uint8_t PB_BIN_O[PB_NBIN] = {0, 1, 2, 3, 5};
typedef struct {
    uint8_t ok;                                             /* there is a committed save */
    uint8_t bin[NTRK];
    uint16_t off[NTRK], len[NTRK];
    struct { uint8_t copy; uint16_t len; uint32_t crc; } d[PB_NBIN];
} pb_tab_t;
static pb_tab_t pb_tab;                                     /* the table of the store last looked at */

/* a track's section without its lists */
static uint32_t pb_sec_pre(uint32_t t) { return t < NSAV ? GS_N : 4u + GS_N + 2u * P_COUNT + PB_X_FM6 + PB_N; }
static uint32_t pb_sec_size(uint32_t t)
{
    uint32_t k, n = pb_sec_pre(t);
    for (k = 0; k < PB_N; k++)
        n += pb_list_size(t, k);
    return n;
}
static uint32_t pb_sec_put(uint8_t *d, uint32_t t)
{
    const track_t *tr = &trk[t];
    uint32_t j, k, pos = 0;
    if (t >= NSAV) {
        d[pos++] = tr->eng_req;
        d[pos++] = tr->preset;
        d[pos++] = pb_cur[t];
        d[pos++] = pb_cmask[t];
    }
    for (j = 0; j < GS_N; j++)
        d[pos++] = gen_set[t][j];
    if (t >= NSAV) {
        for (j = 0; j < P_COUNT; j++) {
            d[pos++] = (uint8_t)(uint16_t)tr->p[j];
            d[pos++] = (uint8_t)((uint16_t)tr->p[j] >> 8);
        }
        fm6_pack(fm6_patch[t], d + pos); pos += PB_X_FM6;
        for (k = 0; k < PB_N; k++)
            d[pos++] = pb_len[t * PB_N + k];
    }
    for (k = 0; k < PB_N; k++)
        pos += pb_list_put(d + pos, t, k);
    return pos;
}

/* store s's committed meta object -> pb_wire, its table -> pb_tab: the meta's length without the table, or -1 */
static int pb_new_meta(uint32_t s)
{
    uint32_t i, p;
    int n = st_load(OBJ_PB0 + s * PB_NOBJ + PB_META_O, pb_wire, sizeof pb_wire);
    pb_tab.ok = 0;
    if (n < (int)(PB_META_FIX + PB_TAB) || !pb_hdr_ok(PB_META_O))
        return -1;
    n -= (int)PB_TAB;
    p = (uint32_t)n;
    if (pb_wire[p] != 'T' || pb_wire[p + 1u] != 'B')
        return -1;
    p += 2u;
    for (i = 0; i < NTRK; i++, p += 5u) {
        pb_tab.bin[i] = pb_wire[p];
        pb_tab.off[i] = (uint16_t)(pb_wire[p + 1u] | pb_wire[p + 2u] << 8);
        pb_tab.len[i] = (uint16_t)(pb_wire[p + 3u] | pb_wire[p + 4u] << 8);
        if (pb_tab.bin[i] >= PB_NBIN || pb_tab.off[i] < PB_HDR || (uint32_t)pb_tab.off[i] + pb_tab.len[i] > PB_OBJ_MAX)
            return -1;
    }
    for (i = 0; i < PB_NBIN; i++, p += 7u) {
        pb_tab.d[i].copy = pb_wire[p] & 1u;
        pb_tab.d[i].len = (uint16_t)(pb_wire[p + 1u] | pb_wire[p + 2u] << 8);
        memcpy(&pb_tab.d[i].crc, pb_wire + p + 3u, 4);
    }
    pb_tab.ok = 1;
    return n;
}
static int pb_meta_for(uint32_t s) { return pb_new_meta(s); }
/* is the copy the table names for bin b still that data? (its commit record) */
static int pb_bin_there(uint32_t s, uint32_t b)
{
    st_hdr_t h;
    uint32_t obj = OBJ_PB0 + s * PB_NOBJ + PB_BIN_O[b];
    return !st_head(obj, pb_tab.d[b].copy, &h) && h.len == pb_tab.d[b].len && h.crc == pb_tab.d[b].crc &&
           !st_body(obj, pb_tab.d[b].copy, &h);
}
/* track t's section of the committed save -> pb_wire (at its offset): 1 */
static int pb_sec_load(uint32_t s, uint32_t t)
{
    uint32_t b;
    if (!pb_tab.ok)
        return 0;
    b = pb_tab.bin[t];
    if (!pb_bin_there(s, b) || (uint32_t)pb_tab.off[t] + pb_tab.len[t] > pb_tab.d[b].len)
        return 0;
    memcpy(pb_wire, st_buf, pb_tab.d[b].len);
    return 1;
}
/* the eight lists from p, ending by `end`, all parse: 1 */
static int pb_lists_ok(uint32_t p, uint32_t end)
{
    uint32_t k, sz;
    uint8_t sc[PB_PAT_B];
    for (k = 0; k < PB_N; k++) {
        if (p >= end || !(sz = pb_seq_get(sc, pb_wire + p, end - p)))
            return 0;
        p += sz;
    }
    return 1;
}
/* bins for the sections: where they were if that still fits, else biggest first. 0 = they do not fit */
static int pb_pack_bins(const uint32_t *size, uint8_t *bin)
{
    uint32_t used[PB_NBIN] = {0}, t, b, done = 0, i;
    if (pb_tab.ok) {
        for (t = 0; t < NTRK; t++) {
            bin[t] = pb_tab.bin[t];
            used[bin[t]] += size[t];
        }
        for (b = 0; b < PB_NBIN && used[b] <= PB_CAP; b++) {}
        if (b == PB_NBIN)
            return 1;
        memset(used, 0, sizeof used);
    }
    for (i = 0; i < NTRK; i++) {
        uint32_t big = NTRK;
        for (t = 0; t < NTRK; t++)
            if (!(done >> t & 1u) && (big == NTRK || size[t] > size[big]))
                big = t;
        for (b = 0; b < PB_NBIN && used[b] + size[big] > PB_CAP; b++) {}
        if (b == PB_NBIN)
            return 0;
        bin[big] = (uint8_t)b;
        used[b] += size[big];
        done |= 1u << big;
    }
    return 1;
}

/* store s: the whole music; only what changed is written (`mask` is not needed: every object is compared). 0 ok, 2 a
 * flash error, 3 too much automation, 4 the sequences do not fit (nothing is written). Syncs the playing ones first */
static int pb_store_save(uint32_t s, uint32_t mask)
{
    PB_WIRE_USE();
    uint32_t t, b, size[NTRK], n, p;
    uint8_t bin[NTRK];
    pb_tab_t nt;
    (void)mask;
    pb_need();
    pb_sync_all();
    if (!pb_meta_ok())
        return 3;
    (void)pb_new_meta(s);
    for (t = 0; t < NTRK; t++)
        size[t] = pb_sec_size(t);
    if (!pb_pack_bins(size, bin))
        return 4;
    memset(&nt, 0, sizeof nt);
    for (b = 0; b < PB_NBIN; b++) {
        uint32_t obj = OBJ_PB0 + s * PB_NOBJ + PB_BIN_O[b], crc;
        st_hdr_t h;
        int to;
        pb_head(PB_BIN_O[b]);
        n = PB_HDR;
        for (t = 0; t < NTRK; t++)
            if (bin[t] == b) {
                nt.bin[t] = (uint8_t)b;
                nt.off[t] = (uint16_t)n;
                nt.len[t] = (uint16_t)size[t];
                n += pb_sec_put(pb_wire + n, t);
            }
        crc = st_crc32(pb_wire, n);
        if (pb_tab.ok && pb_tab.d[b].len == n && pb_tab.d[b].crc == crc && pb_bin_there(s, b)) {
            nt.d[b].copy = pb_tab.d[b].copy;
        } else {
            to = pb_tab.ok ? 1 - pb_tab.d[b].copy : (!st_head(obj, 0, &h) ? 1 : 0);   /* never a committed copy */
            if (st_save_to(obj, pb_wire, n, to))
                return 2;
            nt.d[b].copy = (uint8_t)to;
        }
        nt.d[b].len = (uint16_t)n;
        nt.d[b].crc = crc;
    }
    n = pb_build(PB_META_O);
    p = n;
    pb_wire[p++] = 'T'; pb_wire[p++] = 'B';
    for (t = 0; t < NTRK; t++) {
        pb_wire[p++] = nt.bin[t];
        pb_wire[p++] = (uint8_t)nt.off[t]; pb_wire[p++] = (uint8_t)(nt.off[t] >> 8);
        pb_wire[p++] = (uint8_t)nt.len[t]; pb_wire[p++] = (uint8_t)(nt.len[t] >> 8);
    }
    for (b = 0; b < PB_NBIN; b++) {
        pb_wire[p++] = nt.d[b].copy;
        pb_wire[p++] = (uint8_t)nt.d[b].len; pb_wire[p++] = (uint8_t)(nt.d[b].len >> 8);
        memcpy(pb_wire + p, &nt.d[b].crc, 4); p += 4u;
    }
    {
        uint32_t len;
        const uint8_t *v = st_view(OBJ_PB0 + s * PB_NOBJ + PB_META_O, &len);
        if (v && len == p && !memcmp(v, pb_wire, p))
            return 0;                                       /* (nothing changed) */
    }
    return st_save(OBJ_PB0 + s * PB_NOBJ + PB_META_O, pb_wire, p) ? 2 : 0;
}
static int pb_sixth_free(uint32_t s) { (void)s; return 0; }  /* (the sixth object is a data object) */
static void pb_convert_all(void) {}                          /* (formats 1..4 are not read) */


/* the upper records (PB_UX_*) of the meta object in pb_wire (n bytes, its records end at `pos`): the section's offset, 0 none */
static uint32_t pb_ux_pos(uint32_t n)
{
    uint32_t q, tot = 0, p, cnt;
    for (q = 0; q < PB_NSEQ; q++)
        tot += pb_wire[PB_HDR + NSAV + PB_NSEQ + 2u * q];
    p = PB_META_FIX + PB_REC_B * tot + PB_CPK_B;
    if (p + PB_UX_HDR > n || pb_wire[p] != 'U' || pb_wire[p + 1u] != 'X' || pb_wire[p + 2u] != 1u)
        return 0;
    cnt = pb_wire[p + 4u] | (uint32_t)pb_wire[p + 5u] << 8;
    return p + PB_UX_HDR + PB_UX_REC * cnt <= n ? p : 0u;
}
static uint32_t pb_ux_count(uint32_t p) { return pb_wire[p + 4u] | (uint32_t)pb_wire[p + 5u] << 8; }

/* a record of a playing sequence from the bank (step NSTEP_REC up) into the live automation: not twice, not past MOTION_MAX */
static void pb_motion_add(const motion_event_t *e)
{
    uint32_t i, f;
    if (!motion_param(MOTION_ID(e)) || e->value < -64 || e->value > 127)
        return;
    f = motion_guard();
    for (i = 0; i < motion.count; i++)
        if (motion.event[i].place == e->place && MOTION_ID(&motion.event[i]) == MOTION_ID(e))
            break;
    if (i == motion.count && motion.count < MOTION_MAX) {
        motion.event[motion.count] = *e;
        RING_PUBLISH();
        motion.count++;
    }
    motion_unguard(f);
}

/* store s -> the mirror, after the music (steps, LEN, automation: the playing sequences) was loaded; 0: no such store
 * (the mirror holds just the loaded music, pb_reset_to_live) */
static int pb_store_load(uint32_t s)
{
    PB_WIRE_USE();
    uint32_t q, t, pos, n, k;
    uint8_t cur[NSAV], len[PB_NSEQ], cnt[PB_NSEQ], on[PB_NSEQ];
    int nn;
    pb_reset_to_live();
    nn = pb_meta_for(s);
    if (nn < 0)
        return 0;
    n = (uint32_t)nn;
    pos = PB_HDR;
    memcpy(cur, pb_wire + pos, NSAV); pos += NSAV;
    memcpy(len, pb_wire + pos, PB_NSEQ); pos += PB_NSEQ;
    for (q = 0; q < PB_NSEQ; q++) {
        cnt[q] = pb_wire[pos++];
        on[q] = pb_wire[pos++];
    }
    for (t = 0; t < NSAV; t++)
        if (cur[t] >= PB_N)
            return 0;
    {   /* the records, checked against the length before any of it is kept */
        uint32_t tot = 0;
        for (q = 0; q < PB_NSEQ; q++) {
            if (cnt[q] > PB_MO_MAX) return 0;
            tot += cnt[q];
        }
        if (pos + tot * PB_REC_B > n) return 0;
    }
    for (t = 0; t < NSAV; t++)                          /* CHAIN: the masks */
        pb_cmask[t] = pb_wire[4u + t];
    for (q = 0; q < PB_NSEQ; q++) {
        pb_mo[q].count = 0;
        if (!cnt[q])
            continue;
        pb_mo[q].on = on[q] != 0u;
        for (k = 0; k < cnt[q]; k++, pos += PB_REC_B)
            { motion_event_t ev; pb_rec_get(&ev, pb_wire + pos); pb_ev_from(&pb_mo[q].ev[k], &ev); }
        pb_mo[q].count = cnt[q];
    }
    {   /* 1.9: the records from step NSTEP_REC up: of the sequences not playing into their mirror, of the playing ones into the live automation */
        uint32_t ux = pb_ux_pos(n), j;
        if (ux)
            for (j = 0; j < pb_ux_count(ux); j++) {
                const uint8_t *r = pb_wire + ux + PB_UX_HDR + PB_UX_REC * j;
                uint32_t qq = r[0];
                motion_event_t e;
                if (qq >= PB_NSEQ || r[1] < NSTEP_REC || r[1] >= NSTEP)
                    continue;
                e.place = MO_PLACE(qq / PB_N, r[1]); e.param = r[2]; e.value = (int8_t)r[3];
                if (qq % PB_N == cur[qq / PB_N])
                    pb_motion_add(&e);
                else if (pb_mo[qq].count < PB_MO_MAX && motion_param(MOTION_ID(&e))) {
                    pb_ev_from(&pb_mo[qq].ev[pb_mo[qq].count++], &e);
                    pb_mo[qq].on = on[qq] != 0u;
                }
            }
    }
    if (pos + PB_CPK_B <= n) {                          /* the chord packs (a store converted from format 1 / 2: the built in ones pb_reset_to_live set) */
        cpack_t pk[1u + CPK_USER];
        uint32_t ok = 1;
        memcpy(pk, pb_wire + pos, sizeof pk);
        for (q = 0; q < 1u + CPK_USER; q++)
            ok &= (uint32_t)cpk_valid(&pk[q]);
        if (ok) {
            cpk = pk[0];
            for (q = 0; q < CPK_USER; q++)
                cpk_user[q] = pk[1u + q];
        }
    }
    for (q = 0; q < PB_NSEQ; q++)
        pb_len[q] = len[q] >= (uint32_t)TP[P_SLEN].min && len[q] <= (uint32_t)TP[P_SLEN].max ? len[q] : (uint8_t)TP[P_SLEN].def;
    memset(pb_asz, 0, sizeof pb_asz);                   /* (the arena: every sequence empty, the objects fill it) */
    for (t = NSAV; t < NTRK; t++)                       /* (tracks 5, 6: their banks go with the arena) */
        pb_cur[t] = pb_next[t] = pb_cmask[t] = 0;
    for (t = 0; t < NTRK; t++) {                        /* the tracks' sections; one that does not read stays empty */
        uint32_t end, i, pc = 0, lens = 0;
        uint8_t pat[PB_PAT_B];
        track_t *tr = &trk[t];
        if (!pb_sec_load(s, t))
            continue;
        pos = pb_tab.off[t];
        end = pos + pb_tab.len[t];
        if (pb_sec_pre(t) > pb_tab.len[t] || !pb_lists_ok(pos + pb_sec_pre(t), end))
            continue;
        if (t >= NSAV) {
            uint32_t e = pb_wire[pos], preset = pb_wire[pos + 1u];
            if (pb_wire[pos + 2u] >= PB_N)
                continue;
            if (!eng_ok(e))
                e = 0;
            pb_cur[t] = pb_wire[pos + 2u];
            pb_cmask[t] = pb_wire[pos + 3u];
            pos += 4u;
            fm1_irq_off();
            tr->eng_req = (uint8_t)e;
            tr->preset = (uint8_t)preset;
            tr->user = 0;
            fm1_irq_on();
        }
        for (k = 0; k < GS_N; k++, pos++)
            gen_set[t][k] = pb_wire[pos] < 128u ? pb_wire[pos] : 0u;
        if (t >= NSAV) {
            uint8_t v[FP_SIZE + 1u];
            uint32_t e = tr->eng_req;
            pc = pos;
            fm1_irq_off();
            for (i = 0; i < P_COUNT; i++)
                tr->p[i] = (int16_t)param_fit(param_desc_of(e, i), (int16_t)(pb_wire[pc + 2u * i] | (uint32_t)pb_wire[pc + 2u * i + 1u] << 8));
            fm1_irq_on();
            pos += 2u * P_COUNT;
            fm6_unpack(pb_wire + pos, v);
            fm1_irq_off();
            fm6_set_patch(t, v);
            fm6_adopt(t);
            fm1_irq_on();
            pos += PB_X_FM6;
            lens = pos;
            pos += PB_N;
            for (k = 0; k < PB_N; k++)
                pb_len[t * PB_N + k] = pb_wire[lens + k];
        }
        for (k = 0; k < PB_N; k++) {
            pos += pb_seq_get(pat, pb_wire + pos, end - pos);
            if (t < NSAV && k == cur[t]) {                  /* 1.9: the playing one: its steps from NSTEP_REC up are the bank's (the project record holds the first NSTEP_REC) */
                uint32_t f = motion_guard();
                for (i = NSTEP_REC; i < NSTEP; i++)
                    if (!pb_unpack_step(&tr->step[i], pat + i * PB_STEP_B))
                        step_clear(&tr->step[i]);
                motion_unguard(f);
                continue;
            }
            (void)pb_mput(t * PB_N + k, pat);               /* (the arena full: the sequence is not kept) */
            if (t >= NSAV && k == pb_cur[t]) {              /* (5..8 have no record: the whole playing one) */
                for (i = 0; i < NSTEP; i++)
                    step_clear(&tr->step[i]);
                (void)pb_unpack_pat(tr->step, pat);
            }
        }
        if (t >= NSAV) {
            pat_sig[t] = ~steps_sig(tr);
            pb_rehash(t);
            pb_sync(t);
        }
    }
    for (t = 0; t < NSAV; t++) {            /* the sequence a track plays is the loaded music's (the record) */
        pb_cur[t] = cur[t];
        pb_mo[t * PB_N + cur[t]].count = 0;
        {   /* 1.9: its LEN of 128 (the record holds 127) */
            uint32_t qq = t * PB_N + cur[t], f = motion_guard();
            if (trk[t].p[P_SLEN] >= (int16_t)LEN_REC && pb_len[qq] > LEN_REC)
                trk[t].p[P_SLEN] = (int16_t)clamp((int32_t)pb_len[qq], TP[P_SLEN].min, TP[P_SLEN].max);
            motion_unguard(f);
        }
        pb_rehash(t);
        pb_sync(t);
    }
    pb_dirty = PB_ALLOBJ;
    pb_gen++;
    return 1;
}


/* A song (song_chain.c, project.c chain_prepare) plays other projects' sequences: store s's sequence the project was saved on
 * for each track (its record plays that one); 0 when there is no such store (the record's is "sequence 1") */
static int pb_store_saved(uint32_t s, uint8_t *cur)
{
    PB_WIRE_USE();
    uint32_t t;
    memset(cur, 0, NSAV);
    if (pb_meta_for(s) < 0)
        return 0;
    for (t = 0; t < NSAV; t++)
        cur[t] = pb_wire[PB_HDR + t] < PB_N ? pb_wire[PB_HDR + t] : 0u;
    return 1;
}
/* store s's sequence q of track k, for a song: its steps (st, NSTEP), LEN and automation (mo: the track's records). 0 done;
 * 1 no such store or object (the sequence is empty, LEN the default) */
static int pb_store_fetch(uint32_t s, uint32_t k, uint32_t q, step_t *st, uint8_t *len, pb_mo_t *mo)
{
    PB_WIRE_USE();
    uint32_t n, qi = k * PB_N + q, pos, i, skip = 0, cnt, p, sz;
    uint8_t pat[PB_PAT_B];
    int nn;
    for (i = 0; i < NSTEP; i++)
        step_clear(&st[i]);
    *len = (uint8_t)TP[P_SLEN].def;
    memset(mo, 0, sizeof *mo);
    nn = pb_meta_for(s);
    if (nn < 0)
        return 1;
    n = (uint32_t)nn;
    pos = PB_HDR + NSAV;
    if (pb_wire[pos + qi] >= (uint32_t)TP[P_SLEN].min && pb_wire[pos + qi] <= (uint32_t)TP[P_SLEN].max)
        *len = pb_wire[pos + qi];
    pos += PB_NSEQ;                                      /* the (count, ON) pairs, then the records of those with some */
    for (i = 0; i < qi; i++)
        skip += pb_wire[pos + 2u * i];
    cnt = pb_wire[pos + 2u * qi];
    if (cnt && cnt <= PB_MO_MAX && pos + 2u * PB_NSEQ + (skip + cnt) * PB_REC_B <= n) {
        for (i = 0; i < cnt; i++)
            { motion_event_t ev; pb_rec_get(&ev, pb_wire + pos + 2u * PB_NSEQ + (skip + i) * PB_REC_B); pb_ev_from(&mo->ev[i], &ev); }
        mo->count = (uint8_t)cnt;
        mo->on = pb_wire[pos + 2u * qi + 1u] != 0u;
    }
    {   /* 1.9: and the records from step NSTEP_REC up (for the sequence a project was saved on, only these: its others are in the project record) */
        uint32_t ux = pb_ux_pos(n), j;
        if (ux)
            for (j = 0; j < pb_ux_count(ux) && mo->count < PB_MO_MAX; j++) {
                const uint8_t *r = pb_wire + ux + PB_UX_HDR + PB_UX_REC * j;
                if (r[0] != qi || r[1] < NSTEP_REC || r[1] >= NSTEP)
                    continue;
                mo->ev[mo->count].step = r[1];
                mo->ev[mo->count].param = r[2];
                mo->ev[mo->count].value = (int8_t)r[3];
                mo->count++;
                mo->on = mo->on || pb_wire[pos + 2u * qi + 1u] != 0u;
            }
    }
    if (!pb_sec_load(s, k) || !pb_lists_ok(pb_tab.off[k] + GS_N, (uint32_t)pb_tab.off[k] + pb_tab.len[k]))
        return 0;
    p = pb_tab.off[k] + GS_N;
    n = (uint32_t)pb_tab.off[k] + pb_tab.len[k];
    for (i = 0; i < q; i++)                              /* (the lists before it) */
        p += pb_seq_get(pat, pb_wire + p, n - p);
    sz = pb_seq_get(pat, pb_wire + p, n - p);
    if (sz)
        (void)pb_unpack_pat(st, pat);
    return 0;
}

/* the autosave's companion (project.c autosave_poll): the live store, the objects that changed; 0 ok */
static int pb_flush_live(void)
{
    if (pb_store_save(PB_LIVE, PB_ALLOBJ))
        return 1;
    pb_dirty = 0;
    return 0;
}
#endif
