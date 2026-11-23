// Mods that change the same game file, merged instead of the first one winning (runtime/mods.h mod_romfs_merged).
// Each quest mod Legends Studio writes carries a whole copy of the files it adds to - the quest / request list, the
// message files with its titles and names, and (Z-A) the pack index without the files it has loose, (Arceus) the Pokémon
// presets, the event scripts' list and a field pack with its marker zones - so two of them at once would each lose the
// other's quests. Merged here, by what the files are (the same file in both games; each game's paths below):
//   Z-A ik_event/bin/quest/*_quest.bin      FlatBuffers {0 [quest {0 id, ...}]}: by id (two quests on one work: logged)
//   Arceus bin/event/event_progress/quest_list_*.bin  {0 [request {1 FNV of its name, 2 number, ...}]}: by name; a
//                                           later mod's request numbered as one already in: the next free number
//   Arceus bin/pokemon/data/poke_add.bin    {0 [preset {0 name, ...}]}: by name
//   Arceus bin/event/script_id_record_release.bin  {0 [record {0 class, ...}]}: by class
//   A list of those: the first mod's entries, then each later mod's with keys the result doesn't have yet. The new root
//   and its vector sit in front of the mods' files copied whole (FlatBuffers offsets point forward, so the copies' own
//   tables stay as they are). A key two mods both add (not the game's own): the first one's, logged.
//   Z-A ik_message/**.dat + .tbl,           the first mod's lines (and labels), then each later mod's lines with labels
//   Arceus bin/message/**.dat + .tbl        the result doesn't have (re-keyed for their new place; the "_max" label
//                                           stays last). A line two mods both change: the first one's.
//   Z-A arc/data.trpfd                      {0 [u64 file hash], 1 [pack names], 2 [{0 pack}]}: a file stays in it only
//                                           when every mod's copy has it (each mod takes out the files it has loose).
//   Z-A world/**.trscn                      a scene: the first mod's, each placement registry with the rows later mods
//                                           add (the trigger zones Studio's quests mark their stages with) - by name.
//   Arceus **.gfpak                         a pack of files (GFLXPACK): the first mod's copy, with each later mod's
//                                           entries that differ from the game's own (fs.c hands the game's file over:
//                                           mod_romfs_merge_base) laid in; an entry two mods both changed and that is a
//                                           list as above keyed by a name (a field's marker zones, pos.bin, the area and
//                                           door tables of resident_release.gfpak) or by a u64 at field 0 (its bg_parts
//                                           model table) merged by that key, stored as an
//                                           uncompressed LZ4 block; any other: the first one's. Files a later mod adds
//                                           (a new map's placement files, models, collision) are added to the pack
//                                           with their folders (the tables rebuilt, the data shifted after them).
// Anything else: the first mod's copy, as before.
#include "mods.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "hle.h"

typedef struct { uint8_t *b; uint64_t n; } Blob;

static bool slurp(const char *p, Blob *o) {
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > (256l << 20)) { fclose(f); return false; }
    o->b = malloc((size_t)n), o->n = (uint64_t)n;
    bool ok = fread(o->b, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    if (!ok) free(o->b), o->b = NULL;
    return ok;
}

// the game's own copy of a file (Arceus fs.c: from the RomFS image), to tell what a mod changed in a pack
static bool (*g_base_read)(const char *path, uint8_t **data, uint64_t *size);
void mod_romfs_merge_base(bool (*read)(const char *path, uint8_t **data, uint64_t *size)) { g_base_read = read; }

// ------------------------------------------------------------------ a little FlatBuffers reading
static uint32_t rd32(const Blob *b, uint64_t o) { uint32_t v = 0; if (o + 4 <= b->n) memcpy(&v, b->b + o, 4); return v; }
static uint16_t rd16(const Blob *b, uint64_t o) { uint16_t v = 0; if (o + 2 <= b->n) memcpy(&v, b->b + o, 2); return v; }
static uint64_t rd64(const Blob *b, uint64_t o) { uint64_t v = 0; if (o + 8 <= b->n) memcpy(&v, b->b + o, 8); return v; }
static uint64_t fb_root(const Blob *b) { return rd32(b, 0); }
static uint64_t fb_field(const Blob *b, uint64_t t, int i) {  // (where field i is in table t; 0 = absent)
    if (t + 4 > b->n) return 0;
    int32_t so;
    memcpy(&so, b->b + t, 4);
    uint64_t vt = (uint64_t)((int64_t)t - so);
    if (vt + 4 > b->n) return 0;
    uint16_t vsz = rd16(b, vt);
    if (4 + 2 * (unsigned)i >= vsz) return 0;
    uint16_t fo = rd16(b, vt + 4 + 2 * (uint64_t)i);
    return fo ? t + fo : 0;
}
static uint64_t fb_deref(const Blob *b, uint64_t at) { return at ? at + rd32(b, at) : 0; }  // (an offset field's target)
// a vector field: its first element's position and its count (false: absent / broken)
static bool fb_vec(const Blob *b, uint64_t t, int i, uint64_t *data, uint32_t *count) {
    uint64_t v = fb_deref(b, fb_field(b, t, i));
    if (!v || v + 4 > b->n) return false;
    *count = rd32(b, v), *data = v + 4;
    return *data + 4ull * *count <= b->n;
}
static bool fb_str(const Blob *b, uint64_t at, const char **s, uint32_t *len) {  // (a string field)
    uint64_t p = fb_deref(b, at);
    if (!p || p + 4 > b->n) return false;
    *len = rd32(b, p), *s = (const char *)b->b + p + 4;
    return p + 4 + *len <= b->n;
}
static bool fb_one_list(const Blob *b) {  // (a root table with only field 0, a list)
    uint64_t r = fb_root(b);
    if (r + 4 > b->n) return false;
    int32_t so;
    memcpy(&so, b->b + r, 4);
    uint64_t vt = (uint64_t)((int64_t)r - so);
    return vt + 6 <= b->n && rd16(b, vt) == 6;
}

// ------------------------------------------------------------------ lists of tables: by a key
typedef struct {
    const char *what;   // ("quests", "presets"...: the log)
    bool u64_key;       // (the key a u64 field - else a string)
    int key, work, number;  // (fields: the key; a work two entries mustn't share (Z-A) / -1; a number kept unique / -1)
} ListRule;
typedef struct { int src; uint64_t table; const char *s; uint32_t sl; uint64_t u; uint64_t work_s; uint32_t work_n; } Ent;

static bool ent_key(const Blob *b, uint64_t t, const ListRule *r, Ent *e) {
    if (r->u64_key) {
        uint64_t a = fb_field(b, t, r->key);
        if (!a) return false;
        e->u = rd64(b, a), e->s = NULL, e->sl = 0;
        return true;
    }
    return fb_str(b, fb_field(b, t, r->key), &e->s, &e->sl);
}
static bool same_key(const Ent *a, const Ent *b, bool u) { return u ? a->u == b->u : a->sl == b->sl && !memcmp(a->s, b->s, a->sl); }
// in: the mods' copies (in order), base: the game's own (NULL: not known); out: the merged list
static bool merge_list(const char *rel, const Blob *in, const char *const *who, int n, const Blob *base, const ListRule *r, Blob *out) {
    Ent *e = NULL, *be = NULL;
    int ne = 0, cap = 0, added = 0, nbe = 0;
    uint64_t data;
    uint32_t cnt;
    if (base && fb_vec(base, fb_root(base), 0, &data, &cnt)) {  // (the game's own keys: a later mod's copy of one is no clash)
        be = calloc(cnt ? cnt : 1, sizeof *be);
        for (uint32_t k = 0; k < cnt; k++) {
            uint64_t t = fb_deref(base, data + 4ull * k);
            if (t && ent_key(base, t, r, &be[nbe])) nbe++;
        }
    }
    for (int m = 0; m < n; m++) {
        if (!fb_one_list(&in[m]) || !fb_vec(&in[m], fb_root(&in[m]), 0, &data, &cnt)) {
            LOG("[mods] %s of %s: not a list of %s - left out\n", rel, who[m], r->what);
            continue;
        }
        for (uint32_t k = 0; k < cnt; k++) {
            uint64_t t = fb_deref(&in[m], data + 4ull * k);
            Ent x = {m, t, NULL, 0, 0, 0, 0};
            if (!t || !ent_key(&in[m], t, r, &x)) continue;
            const char *w = NULL;
            uint32_t wl = 0;
            if (r->work >= 0 && !fb_str(&in[m], fb_field(&in[m], t, r->work), &w, &wl)) w = NULL, wl = 0;
            int have = -1;
            for (int j = 0; j < ne && have < 0; j++) if (same_key(&e[j], &x, r->u64_key)) have = j;
            if (have >= 0) {
                if (e[have].src != m) {  // (another mod has it too: the game's own - or a clash of two mods' new ones)
                    bool game = false;
                    for (int j = 0; j < nbe && !game; j++) game = same_key(&be[j], &x, r->u64_key);
                    if (!game && base) {
                        if (r->u64_key) LOG("[mods] %s: %s and %s both add #%016llx - %s's is kept\n", rel, who[e[have].src], who[m], (unsigned long long)x.u, who[e[have].src]);
                        else LOG("[mods] %s: %s and %s both add %.*s - %s's is kept\n", rel, who[e[have].src], who[m], (int)x.sl, x.s, who[e[have].src]);
                    }
                }
                continue;
            }
            if (m > 0 && w)  // (two quests on one work: each changes the other's progress)
                for (int j = 0; j < ne; j++)
                    if (e[j].work_n == wl && !memcmp((const char *)in[e[j].src].b + e[j].work_s, w, wl))
                        LOG("[mods] %s: %.*s of %s and %.*s of %s both use %.*s - their progress mixes\n", rel, (int)x.sl, x.s, who[m],
                            (int)e[j].sl, e[j].s, who[e[j].src], (int)wl, w);
            x.work_s = w ? (uint64_t)(w - (const char *)in[m].b) : 0, x.work_n = wl;
            if (ne == cap) cap = cap ? cap * 2 : 512, e = realloc(e, sizeof *e * (size_t)cap);
            e[ne++] = x;
            if (m > 0) added++;
        }
    }
    free(be);
    if (!ne) { free(e); return false; }
    // [root offset][vtable 6/8/4][root table][vector count + offsets] then each mod's file at a 16-aligned place
    uint64_t head = 24 + 4ull * (uint64_t)ne, at[MODS_MAX], size;
    head = (head + 15) & ~15ull;
    size = head;
    for (int m = 0; m < n; m++) at[m] = size, size = (size + in[m].n + 15) & ~15ull;
    uint8_t *o = calloc(1, (size_t)size);
    uint32_t root = 12, count = (uint32_t)ne, vecoff = 20 - 16;
    int32_t so = 12 - 4;
    uint16_t vt[4] = {6, 8, 4, 0};
    memcpy(o, &root, 4), memcpy(o + 4, vt, 8), memcpy(o + 12, &so, 4), memcpy(o + 16, &vecoff, 4), memcpy(o + 20, &count, 4);
    for (int k = 0; k < ne; k++) {
        uint64_t slot = 24 + 4ull * (uint64_t)k;
        uint32_t rel32 = (uint32_t)(at[e[k].src] + e[k].table - slot);
        memcpy(o + slot, &rel32, 4);
    }
    for (int m = 0; m < n; m++) memcpy(o + at[m], in[m].b, in[m].n);
    if (r->number >= 0) {  // (numbers kept unique: a later mod's entry on a number already in gets the next free one)
        uint32_t top = 0;
        for (int k = 0; k < ne; k++) {
            uint64_t a = fb_field(&in[e[k].src], e[k].table, r->number);
            uint32_t v = a ? rd32(&in[e[k].src], a) : 0;
            if (v > top && v < 100000) top = v;
        }
        for (int k = 0; k < ne; k++) {
            uint64_t a = fb_field(&in[e[k].src], e[k].table, r->number);
            if (!a || e[k].src == 0) continue;
            uint32_t v = rd32(&in[e[k].src], a);
            bool taken = false;
            for (int j = 0; j < k && !taken; j++) {
                uint64_t b2 = fb_field(&in[e[j].src], e[j].table, r->number);
                uint32_t w2;
                if (!b2) continue;
                memcpy(&w2, o + at[e[j].src] + b2, 4);  // (as it is in the result: renumbered ones too)
                taken = w2 == v;
            }
            if (!taken) continue;
            uint32_t nv = ++top;
            memcpy(o + at[e[k].src] + a, &nv, 4);
            LOG("[mods] %s: %s's entry numbered %u as one already in - now %u\n", rel, who[e[k].src], v, nv);
        }
    }
    out->b = o, out->n = size;
    LOG("[mods] %s merged: %d %s, %d of them from mods after %s\n", rel, ne, r->what, added, who[0]);
    free(e);
    return true;
}

// ------------------------------------------------------------------ message files: by label
typedef struct { uint16_t *u; uint16_t len, flags; uint64_t hash; char *label; } MLine;
typedef struct { MLine *l; int n; MLine *extra; int nextra; } Msg;
static void msg_free(Msg *m) {
    for (int i = 0; i < m->n; i++) free(m->l[i].u), free(m->l[i].label);
    for (int i = 0; i < m->nextra; i++) free(m->extra[i].label);
    free(m->l), free(m->extra);
    memset(m, 0, sizeof *m);
}
static bool msg_parse(const Blob *d, const Blob *t, Msg *m) {
    memset(m, 0, sizeof *m);
    if (d->n < 0x14 || rd16(d, 0) != 1) return false;
    uint32_t n = rd16(d, 2), so = rd32(d, 12);
    if (so + 4 + 8ull * n > d->n) return false;
    m->l = calloc(n ? n : 1, sizeof *m->l);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t off = rd32(d, so + 4 + 8ull * i);
        uint16_t len = rd16(d, so + 8 + 8ull * i), fl = rd16(d, so + 10 + 8ull * i);
        if (so + off + 2ull * len > d->n) { msg_free(m); return false; }
        MLine *l = &m->l[m->n++];
        l->u = malloc(2u * (len ? len : 1)), l->len = len, l->flags = fl;
        uint16_t key = (uint16_t)(0x7C89 + 0x2983 * i);
        for (uint32_t k = 0; k < len; k++) {
            l->u[k] = rd16(d, so + off + 2ull * k) ^ key;
            key = (uint16_t)((key << 3) | (key >> 13));
        }
    }
    if (t->n < 8 || memcmp(t->b, "AHTB", 4)) { msg_free(m); return false; }
    uint32_t cnt = rd32(t, 4);
    uint64_t p = 8;
    for (uint32_t i = 0; i < cnt && p + 10 <= t->n; i++) {
        uint64_t h;
        memcpy(&h, t->b + p, 8);
        uint16_t ln = rd16(t, p + 8);
        if (p + 10 + ln > t->n) break;
        char *name = malloc(ln + 1u);
        memcpy(name, t->b + p + 10, ln), name[ln ? ln - 1 : 0] = 0;
        p += 10 + ln;
        if (i < (uint32_t)m->n) m->l[i].hash = h, m->l[i].label = name;
        else {
            m->extra = realloc(m->extra, sizeof *m->extra * (size_t)(m->nextra + 1));
            m->extra[m->nextra++] = (MLine){NULL, 0, 0, h, name};
        }
    }
    return true;
}
static void msg_write(const Msg *m, Blob *dat, Blob *tbl) {
    uint64_t sec = 4 + 8ull * (uint64_t)m->n, cap = sec;
    for (int i = 0; i < m->n; i++) cap += 2ull * m->l[i].len + 4;
    uint8_t *s = calloc(1, (size_t)cap + 0x10);
    uint8_t *b = s + 0x10;
    for (int i = 0; i < m->n; i++) {
        sec = (sec + 3) & ~3ull;
        uint32_t off = (uint32_t)sec;
        memcpy(b + 4 + 8ull * i, &off, 4), memcpy(b + 8 + 8ull * i, &m->l[i].len, 2), memcpy(b + 10 + 8ull * i, &m->l[i].flags, 2);
        uint16_t key = (uint16_t)(0x7C89 + 0x2983 * i);
        for (uint16_t k = 0; k < m->l[i].len; k++) {
            uint16_t x = m->l[i].u[k] ^ key;
            memcpy(b + sec, &x, 2), sec += 2;
            key = (uint16_t)((key << 3) | (key >> 13));
        }
    }
    sec = (sec + 3) & ~3ull;
    uint32_t sz = (uint32_t)sec, key0 = 0, so = 0x10;
    uint16_t one = 1, cnt = (uint16_t)m->n;
    memcpy(b, &sz, 4);
    memcpy(s, &one, 2), memcpy(s + 2, &cnt, 2), memcpy(s + 4, &sz, 4), memcpy(s + 8, &key0, 4), memcpy(s + 12, &so, 4);
    dat->b = s, dat->n = 0x10 + sec;
    uint64_t tn = 8;
    for (int i = 0; i < m->n; i++) tn += 11 + strlen(m->l[i].label ? m->l[i].label : "");
    for (int i = 0; i < m->nextra; i++) tn += 11 + strlen(m->extra[i].label);
    uint8_t *t = malloc((size_t)tn);
    memcpy(t, "AHTB", 4);
    uint32_t c = (uint32_t)(m->n + m->nextra);
    memcpy(t + 4, &c, 4);
    uint64_t p = 8;
    for (int k = 0; k < m->n + m->nextra; k++) {
        const MLine *l = k < m->n ? &m->l[k] : &m->extra[k - m->n];
        const char *name = l->label ? l->label : "";
        uint16_t ln = (uint16_t)(strlen(name) + 1);
        memcpy(t + p, &l->hash, 8), memcpy(t + p + 8, &ln, 2), memcpy(t + p + 10, name, ln);
        p += 10 + ln;
    }
    tbl->b = t, tbl->n = p;
}
static bool merge_messages(const char *rel, Blob *dats, Blob *tbls, const char *const *who, int n, Blob *od, Blob *ot) {
    Msg r;
    if (!msg_parse(&dats[0], &tbls[0], &r)) { LOG("[mods] %s of %s: not a message file - not merged\n", rel, who[0]); return false; }
    int added = 0;
    for (int m = 1; m < n; m++) {
        Msg x;
        if (!msg_parse(&dats[m], &tbls[m], &x)) { LOG("[mods] %s of %s: not a message file - left out\n", rel, who[m]); continue; }
        for (int i = 0; i < x.n; i++) {
            if (!x.l[i].label) continue;
            bool have = false;
            for (int k = 0; k < r.n && !have; k++) have = r.l[k].hash == x.l[i].hash;
            for (int k = 0; k < r.nextra && !have; k++) have = r.extra[k].hash == x.l[i].hash;
            if (have) continue;
            if (r.n >= 0xffff) break;
            r.l = realloc(r.l, sizeof *r.l * (size_t)(r.n + 1));
            r.l[r.n++] = x.l[i];
            x.l[i].u = NULL, x.l[i].label = NULL;  // (moved)
            added++;
        }
        msg_free(&x);
    }
    msg_write(&r, od, ot);
    LOG("[mods] %s merged: %d lines, %d of them from mods after %s\n", rel, r.n, added, who[0]);
    msg_free(&r);
    return true;
}

// ------------------------------------------------------------------ Z-A: the pack index: files every mod's copy keeps
static int u64_cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static bool merge_trpfd(Blob *in, const char *const *who, int n, Blob *out) {
    uint64_t hp, ip;
    uint32_t hc, ic;
    uint64_t root = fb_root(&in[0]);
    if (!fb_vec(&in[0], root, 0, &hp, &hc) || !fb_vec(&in[0], root, 2, &ip, &ic) || hc != ic || hp + 8ull * hc > in[0].n) {
        LOG("[mods] arc/data.trpfd of %s: unexpected layout - not merged\n", who[0]);
        return false;
    }
    uint64_t *other[MODS_MAX] = {0};
    uint32_t on[MODS_MAX] = {0};
    for (int m = 1; m < n; m++) {
        uint64_t p, q;
        uint32_t c, d;
        uint64_t r2 = fb_root(&in[m]);
        if (!fb_vec(&in[m], r2, 0, &p, &c) || !fb_vec(&in[m], r2, 2, &q, &d) || p + 8ull * c > in[m].n) { LOG("[mods] arc/data.trpfd of %s: unexpected layout - left out\n", who[m]); continue; }
        other[m] = malloc(8ull * (c ? c : 1)), on[m] = c;
        memcpy(other[m], in[m].b + p, 8ull * c);
        qsort(other[m], c, 8, u64_cmp);
    }
    uint8_t *o = malloc((size_t)in[0].n);
    memcpy(o, in[0].b, (size_t)in[0].n);
    uint32_t k = 0;
    for (uint32_t i = 0; i < hc; i++) {
        uint64_t h;
        memcpy(&h, o + hp + 8ull * i, 8);
        bool keep = true;
        for (int m = 1; m < n && keep; m++) if (other[m]) keep = bsearch(&h, other[m], on[m], 8, u64_cmp) != NULL;
        if (!keep) continue;
        if (k != i) {  // (as Legends Studio's trpfd_without: moved down, a table vector's offsets grow by the distance)
            memcpy(o + hp + 8ull * k, &h, 8);
            uint32_t rel;
            memcpy(&rel, o + ip + 4ull * i, 4);
            rel += 4 * (i - k);
            memcpy(o + ip + 4ull * k, &rel, 4);
        }
        k++;
    }
    memcpy(o + hp - 4, &k, 4), memcpy(o + ip - 4, &k, 4);
    for (int m = 1; m < n; m++) free(other[m]);
    out->b = o, out->n = in[0].n;
    LOG("[mods] arc/data.trpfd merged: %u of %u packed files left (each mod's loose files out)\n", k, hc);
    return true;
}

// ------------------------------------------------------------------ Arceus: packs (GFLXPACK)
// Header: "GFLXPACK", u32 version, u32 relocated, i32 files, i32 folders, i64 file table, i64 path hashes, i64 folder
// offsets[folders]. File table: files x {u16 level, u16 compression (0 none, 1 zlib, 2 LZ4, 3+ Oodle), i32 size,
// i32 packed size, i32 pad, i64 offset}. Path hashes: u64[files].
typedef struct { int32_t nf; uint64_t ftab, hashes; } Gf;
static bool gf_open(const Blob *b, Gf *g) {
    if (b->n < 0x28 || memcmp(b->b, "GFLXPACK", 8)) return false;
    int32_t nf;
    memcpy(&nf, b->b + 0x10, 4);
    g->nf = nf, g->ftab = rd64(b, 0x18), g->hashes = rd64(b, 0x20);
    return nf >= 0 && nf < 1000000 && g->ftab + 0x18ull * (uint64_t)nf <= b->n && g->hashes + 8ull * (uint64_t)nf <= b->n;
}
static int gf_find(const Blob *b, const Gf *g, uint64_t h) {
    for (int i = 0; i < g->nf; i++) if (rd64(b, g->hashes + 8ull * (uint64_t)i) == h) return i;
    return -1;
}
typedef struct { uint16_t codec; uint32_t size, packed; uint64_t off; } GfRec;
static GfRec gf_rec(const Blob *b, const Gf *g, int i) {
    uint64_t o = g->ftab + 0x18ull * (uint64_t)i;
    GfRec r = {rd16(b, o + 2), rd32(b, o + 4), rd32(b, o + 8), rd64(b, o + 0x10)};
    if (r.off > b->n || r.packed > b->n - r.off) r.packed = 0;
    return r;
}
static bool gf_same(const Blob *a, GfRec ra, const Blob *b, GfRec rb) {  // (the same bytes, wherever they sit)
    return ra.codec == rb.codec && ra.size == rb.size && ra.packed == rb.packed && !memcmp(a->b + ra.off, b->b + rb.off, ra.packed);
}
static bool lz4_block(const uint8_t *s, uint64_t sn, uint8_t *d, uint64_t dn) {  // (an LZ4 block, exactly dn bytes out)
    uint64_t i = 0, o = 0;
    while (i < sn) {
        uint8_t t = s[i++];
        uint64_t ll = t >> 4;
        if (ll == 15) for (uint8_t c = 255; c == 255 && i < sn;) c = s[i++], ll += c;
        if (i + ll > sn || o + ll > dn) return false;
        memcpy(d + o, s + i, ll), i += ll, o += ll;
        if (i >= sn) break;
        if (i + 2 > sn) return false;
        uint64_t off = s[i] | (uint64_t)s[i + 1] << 8;
        i += 2;
        uint64_t ml = t & 15;
        if (ml == 15) for (uint8_t c = 255; c == 255 && i < sn;) c = s[i++], ml += c;
        ml += 4;
        if (!off || off > o || o + ml > dn) return false;
        for (uint64_t k = 0; k < ml; k++, o++) d[o] = d[o - off];
    }
    return o == dn;
}
static bool gf_unpack(const Blob *b, GfRec r, Blob *out) {  // (none / LZ4 only: Studio's own entries are LZ4)
    if (r.codec != 0 && r.codec != 2) return false;
    out->b = malloc(r.size ? r.size : 1), out->n = r.size;
    if (r.codec == 0 ? (r.packed == r.size && (memcpy(out->b, b->b + r.off, r.size), true)) : lz4_block(b->b + r.off, r.packed, out->b, r.size)) return true;
    free(out->b), out->b = NULL;
    return false;
}
static uint64_t lz4_literal_size(uint64_t n) { return 1 + (n >= 15 ? (n - 15) / 255 + 1 : 0) + n; }
static uint64_t lz4_literal(uint8_t *d, const uint8_t *s, uint64_t n) {  // (one block of literals only: valid LZ4)
    uint64_t o = 0;
    d[o++] = (uint8_t)((n >= 15 ? 15 : n) << 4);
    if (n >= 15) {
        uint64_t r = n - 15;
        for (; r >= 255; r -= 255) d[o++] = 255;
        d[o++] = (uint8_t)r;
    }
    memcpy(d + o, s, n);
    return o + n;
}
static const ListRule k_named = {"entries", false, 0, -1, -1};  // (a list of tables keyed by a name: pos.bin's zones...)
static const ListRule k_hashed = {"entries", true, 0, -1, -1};  // (keyed by a u64 at field 0: the bg_parts model table)
// which of the two a list is: field 0 of its first entries a printable string -> by name, else by the u64 there
static const ListRule *list_rule_of(const Blob *b) {
    uint64_t data;
    uint32_t cnt;
    if (!fb_one_list(b) || !fb_vec(b, fb_root(b), 0, &data, &cnt) || !cnt) return &k_named;
    for (uint32_t k = 0; k < cnt && k < 8; k++) {
        Ent x;
        uint64_t t = fb_deref(b, data + 4ull * k);
        if (!t || !ent_key(b, t, &k_named, &x) || !x.sl || x.sl > 256) return &k_hashed;
        for (uint32_t i = 0; i < x.sl; i++)
            if ((unsigned char)x.s[i] < 0x20 || (unsigned char)x.s[i] > 0x7e) return &k_hashed;
    }
    return &k_named;
}

// A file a later mod adds to a pack (new maps: their placement files, models, collision): laid in with its folder and name
typedef struct { uint64_t path, name, folder; uint8_t rec[0x18]; const uint8_t *data; uint32_t packed; } GfAdd;
static bool gf_entry_folder(const Blob *b, int idx, uint64_t *folder, uint64_t *name) {  // (the folder and name hash of entry idx)
    int32_t nd;
    memcpy(&nd, b->b + 0x14, 4);
    for (int f = 0; f < nd && f < 100000; f++) {
        uint64_t fo = rd64(b, 0x28 + 8ull * (uint64_t)f);
        if (fo + 0x10 > b->n) return false;
        int32_t cnt;
        memcpy(&cnt, b->b + fo + 8, 4);
        if (cnt < 0 || fo + 0x10 + 0x10ull * (uint64_t)cnt > b->n) return false;
        for (int k = 0; k < cnt; k++) {
            int32_t ix;
            memcpy(&ix, b->b + fo + 0x10 + 0x10ull * (uint64_t)k + 8, 4);
            if (ix == idx) { *folder = rd64(b, fo), *name = rd64(b, fo + 0x10 + 0x10ull * (uint64_t)k); return true; }
        }
    }
    return false;
}
// pack p (malloc'd, *n bytes) with files added: the tables rebuilt in the game's order (header, folder offsets, path hashes,
// folders, file table, data), the old data shifted after them, the new files' data at the end (as Legends Studio's
// Gfpak::add_entries)
static bool gf_add(uint8_t **pp, uint64_t *pn, const GfAdd *add, int na) {
    Blob b = {*pp, *pn};
    Gf g;
    if (!gf_open(&b, &g)) return false;
    int32_t nd;
    memcpy(&nd, b.b + 0x14, 4);
    if (nd <= 0 || nd > 100000) return false;
    uint64_t data0 = ~0ull;
    for (int i = 0; i < g.nf; i++) { uint64_t off = rd64(&b, g.ftab + 0x18ull * (uint64_t)i + 0x10); if (off < data0) data0 = off; }
    if (!g.nf) data0 = b.n;
    if (data0 > b.n) return false;
    // folders: the pack's, then any new ones the added files need
    int ndn = nd;
    uint64_t *fh = malloc(sizeof(uint64_t) * (size_t)(nd + na)), *fo = malloc(sizeof(uint64_t) * (size_t)(nd + na));
    int32_t *fc = calloc((size_t)(nd + na), sizeof(int32_t));
    for (int f = 0; f < nd; f++) {
        fo[f] = rd64(&b, 0x28 + 8ull * (uint64_t)f), fh[f] = rd64(&b, fo[f]);
        memcpy(&fc[f], b.b + fo[f] + 8, 4);
    }
    int *af = malloc(sizeof(int) * (size_t)(na ? na : 1));
    for (int a = 0; a < na; a++) {
        int f = 0;
        while (f < ndn && fh[f] != add[a].folder) f++;
        if (f == ndn) fh[ndn] = add[a].folder, fo[ndn] = 0, fc[ndn] = 0, ndn++;
        af[a] = f;
    }
    int32_t nf2 = g.nf + na;
    uint64_t o = 0x28 + 8ull * (uint64_t)ndn, h2 = o;
    o += 8ull * (uint64_t)nf2;
    uint64_t *fo2 = malloc(sizeof(uint64_t) * (size_t)ndn);
    for (int f = 0; f < ndn; f++) {
        int extra = 0;
        for (int a = 0; a < na; a++) extra += af[a] == f;
        fo2[f] = o, o += 0x10 + 0x10ull * (uint64_t)(fc[f] + extra);
    }
    uint64_t ft2 = o;
    o += 0x18ull * (uint64_t)nf2;
    uint64_t d2 = (o + 15) & ~15ull, tail = b.n - data0, end = d2 + tail;
    uint64_t total = end;
    for (int a = 0; a < na; a++) total = ((total + 15) & ~15ull) + add[a].packed;
    uint8_t *q = calloc(1, total);
    int64_t delta = (int64_t)d2 - (int64_t)data0;
    memcpy(q, b.b, 0x10);
    memcpy(q + 0x10, &nf2, 4), memcpy(q + 0x14, &ndn, 4), memcpy(q + 0x18, &ft2, 8), memcpy(q + 0x20, &h2, 8);
    for (int f = 0; f < ndn; f++) memcpy(q + 0x28 + 8ull * (uint64_t)f, &fo2[f], 8);
    memcpy(q + h2, b.b + g.hashes, 8ull * (uint64_t)g.nf);
    memcpy(q + ft2, b.b + g.ftab, 0x18ull * (uint64_t)g.nf);
    for (int i = 0; i < g.nf; i++) {  // (the old payloads move by delta)
        uint64_t off = rd64(&b, g.ftab + 0x18ull * (uint64_t)i + 0x10) + (uint64_t)delta;
        memcpy(q + ft2 + 0x18ull * (uint64_t)i + 0x10, &off, 8);
    }
    memcpy(q + d2, b.b + data0, tail);
    for (int f = 0; f < ndn; f++) {
        uint8_t *fp = q + fo2[f];
        int32_t cnt = fc[f];
        memcpy(fp, &fh[f], 8);
        if (f < nd) memcpy(fp + 0x10, b.b + fo[f] + 0x10, 0x10ull * (uint64_t)fc[f]);
        for (int a = 0; a < na; a++) {
            if (af[a] != f) continue;
            int32_t ix = g.nf + a;
            memcpy(fp + 0x10 + 0x10ull * (uint64_t)cnt, &add[a].name, 8), memcpy(fp + 0x10 + 0x10ull * (uint64_t)cnt + 8, &ix, 4);
            cnt++;
        }
        memcpy(fp + 8, &cnt, 4);
    }
    uint64_t at = end;
    for (int a = 0; a < na; a++) {
        at = (at + 15) & ~15ull;
        int32_t ix = g.nf + a;
        memcpy(q + h2 + 8ull * (uint64_t)ix, &add[a].path, 8);
        uint8_t *r = q + ft2 + 0x18ull * (uint64_t)ix;
        memcpy(r, add[a].rec, 0x18), memcpy(r + 0x10, &at, 8);
        memcpy(q + at, add[a].data, add[a].packed);
        at += add[a].packed;
    }
    free(fh), free(fo), free(fc), free(af), free(fo2);
    free(*pp);
    *pp = q, *pn = at;
    return true;
}

static bool merge_gfpak(const char *rel, Blob *in, const char *const *who, int n, const Blob *base, Blob *out) {
    Gf g0, gb;
    if (!gf_open(&in[0], &g0)) { LOG("[mods] %s of %s: not a pack - not merged\n", rel, who[0]); return false; }
    bool have_base = base && gf_open(base, &gb);
    // the result: mod 0's pack, grown at its end with the entries laid in
    uint64_t cap = in[0].n + (1 << 20), size = in[0].n;
    for (int m = 1; m < n; m++) cap += in[m].n;
    uint8_t *o = malloc(cap);
    memcpy(o, in[0].b, in[0].n);
    Blob ob = {o, size};
    int8_t *owner = malloc((size_t)g0.nf + 1);  // (who changed each entry so far: -1 nobody, the game's)
    for (int i = 0; i < g0.nf; i++) {
        GfRec r = gf_rec(&in[0], &g0, i);
        int bi = have_base ? gf_find(base, &gb, rd64(&in[0], g0.hashes + 8ull * (uint64_t)i)) : -1;
        bool changed = have_base ? bi < 0 || !gf_same(&in[0], r, base, gf_rec(base, &gb, bi)) : r.codec <= 2;
        owner[i] = changed ? 0 : -1;
    }
    int laid = 0, merged = 0, kept = 0, nadd = 0, cadd = 0;
    GfAdd *adds = NULL;
    for (int m = 1; m < n; m++) {
        Gf gm;
        if (!gf_open(&in[m], &gm)) { LOG("[mods] %s of %s: not a pack - left out\n", rel, who[m]); continue; }
        for (int j = 0; j < gm.nf; j++) {
            GfRec r = gf_rec(&in[m], &gm, j);
            uint64_t h = rd64(&in[m], gm.hashes + 8ull * (uint64_t)j);
            int bi = have_base ? gf_find(base, &gb, h) : -1;
            bool changed = have_base ? bi < 0 || !gf_same(&in[m], r, base, gf_rec(base, &gb, bi)) : r.codec <= 2;
            if (!changed || !r.packed) continue;
            int i = gf_find(&in[0], &g0, h);
            if (i < 0) {  // (a file of the mod's own the first mod's pack lacks: added after, with its folder - unless one is in)
                bool dup = false;
                for (int a = 0; a < nadd; a++) dup = dup || adds[a].path == h;
                GfAdd ad = {h, 0, 0, {0}, in[m].b + r.off, r.packed};
                if (dup || !gf_entry_folder(&in[m], j, &ad.folder, &ad.name)) {
                    LOG("[mods] %s: %s adds file #%016llx to the pack - %s\n", rel, who[m], (unsigned long long)h, dup ? "another mod added it first" : "its folder wasn't found: left out");
                    continue;
                }
                memcpy(ad.rec, in[m].b + gm.ftab + 0x18ull * (uint64_t)j, 0x18);
                if (nadd == cadd) cadd = cadd ? 2 * cadd : 16, adds = realloc(adds, sizeof(GfAdd) * (size_t)cadd);
                adds[nadd++] = ad;
                continue;
            }
            ob.n = size;
            GfRec cur = gf_rec(&ob, &g0, i);
            const uint8_t *src = in[m].b + r.off;
            uint64_t pk = r.packed;
            uint32_t usize = r.size;
            uint16_t codec = r.codec;
            uint8_t *made = NULL;
            if (owner[i] >= 0) {  // (two mods changed it: merged when it's a list keyed by name - else the first one's)
                Blob a = {0}, b = {0}, mm = {0};
                bool ok = gf_unpack(&ob, cur, &a) && gf_unpack(&in[m], r, &b);
                if (ok) {
                    Blob two[2] = {a, b};
                    const char *names[2] = {who[owner[i]], who[m]};
                    Blob bb = {0}, *bp = NULL;
                    if (have_base && bi >= 0) {  // (the game's copy: decoded only when it is none / LZ4 - else no clash log)
                        if (gf_unpack(base, gf_rec(base, &gb, bi), &bb)) bp = &bb;
                    }
                    char what[600];
                    snprintf(what, sizeof what, "%s #%016llx", rel, (unsigned long long)h);
                    ok = fb_one_list(&a) && fb_one_list(&b) && merge_list(what, two, names, 2, bp, list_rule_of(bp ? bp : &a), &mm);
                    free(bb.b);
                }
                free(a.b), free(b.b);
                if (!ok) {
                    LOG("[mods] %s: file #%016llx changed by %s and %s - %s's is kept\n", rel, (unsigned long long)h, who[owner[i]], who[m], who[owner[i]]);
                    kept++;
                    continue;
                }
                made = malloc(lz4_literal_size(mm.n));
                pk = lz4_literal(made, mm.b, mm.n), usize = (uint32_t)mm.n, codec = 2;
                free(mm.b);
                src = made;
                merged++;
            } else laid++;
            uint64_t at = (size + 15) & ~15ull;
            if (at + pk > cap) cap = at + pk + (1 << 20), o = realloc(o, cap), ob.b = o;
            memset(o + size, 0, at - size);
            memcpy(o + at, src, pk);
            size = at + pk;
            free(made);
            uint64_t e = g0.ftab + 0x18ull * (uint64_t)i;
            uint32_t pk32 = (uint32_t)pk;
            memcpy(o + e + 2, &codec, 2), memcpy(o + e + 4, &usize, 4), memcpy(o + e + 8, &pk32, 4), memcpy(o + e + 0x10, &at, 8);
            owner[i] = (int8_t)m;
        }
    }
    free(owner);
    if (nadd && !gf_add(&o, &size, adds, nadd)) {
        LOG("[mods] %s: the %d files later mods add couldn't be laid in - left out\n", rel, nadd);
        nadd = 0;
    }
    free(adds);
    out->b = o, out->n = size;
    LOG("[mods] %s merged: %d files laid in from mods after %s, %d added, %d merged by name, %d left as the first one's%s\n", rel, laid, who[0], nadd,
        merged, kept, have_base ? "" : " (the game's copy not known: LZ4 / plain entries taken as changed)");
    return true;
}

// ------------------------------------------------------------------ Z-A: scenes (.trscn) - their placement registries
// A scene: {0 name, 1 label, 4 [entry {0 type, 1 [ubyte] the component's own FlatBuffer, 2 [entry] kids, 3 u64 id}], ...}.
// A trinity_PlacementRegistry component {.., 1 {0 [row {0 name, ...}]}} holds the field's placed objects' rows (a trigger
// zone's shape, its variants, its places - Studio's marker zones pos_lzq_...). The first mod's scene, each registry
// with the rows later mods add (names it doesn't have) - the registry made anew as [its own bytes, the root's row list
// pointed at a new list][the list][a copy of its bytes][a copy of the later mod's] and laid at the scene file's end, the
// entry's component pointed there (FlatBuffers offsets point forward: both are past what points at them).
typedef struct { uint64_t entry, data; uint32_t len; uint64_t id; bool has_id; } Reg;
static void scene_regs(const Blob *b, uint64_t vec_at, int depth, Reg **out, int *n, int *cap) {
    uint64_t d;
    uint32_t c;
    if (depth > 32 || !vec_at) return;
    uint64_t v = fb_deref(b, vec_at);
    if (!v || v + 4 > b->n) return;
    c = rd32(b, v), d = v + 4;
    if (d + 4ull * c > b->n) return;
    for (uint32_t i = 0; i < c; i++) {
        uint64_t t = fb_deref(b, d + 4ull * i);
        if (!t || t + 4 > b->n) continue;
        const char *ty;
        uint32_t tl;
        uint64_t dv = fb_deref(b, fb_field(b, t, 1));
        if (fb_str(b, fb_field(b, t, 0), &ty, &tl) && tl == 25 && !memcmp(ty, "trinity_PlacementRegistry", 25) && dv && dv + 4 <= b->n &&
            dv + 4 + rd32(b, dv) <= b->n) {
            if (*n == *cap) *cap = *cap ? *cap * 2 : 64, *out = realloc(*out, sizeof **out * (size_t)*cap);
            uint64_t ia = fb_field(b, t, 3);
            (*out)[(*n)++] = (Reg){t, dv + 4, rd32(b, dv), ia ? rd64(b, ia) : 0, ia != 0};
        }
        scene_regs(b, fb_field(b, t, 2), depth + 1, out, n, cap);
    }
}
// a registry's rows: where its list is (the root's table 1, field 0), each row's table and name
static bool reg_rows(const Blob *r, uint64_t *slot, uint64_t *data, uint32_t *count) {
    uint64_t t1 = fb_deref(r, fb_field(r, fb_root(r), 1));
    if (!t1) return false;
    *slot = fb_field(r, t1, 0);
    return *slot && fb_vec(r, t1, 0, data, count);
}
static bool merge_trscn(const char *rel, Blob *in, const char *const *who, int n, Blob *out) {
    Reg *ra = NULL;
    int na = 0, ca = 0;
    scene_regs(&in[0], fb_field(&in[0], fb_root(&in[0]), 4), 0, &ra, &na, &ca);
    if (!na) { free(ra); return false; }
    Blob *cur = calloc((size_t)na, sizeof *cur);  // (each registry as merged so far: NULL its own)
    int rows_added = 0;
    for (int m = 1; m < n; m++) {
        Reg *rb = NULL;
        int nb = 0, cb = 0;
        scene_regs(&in[m], fb_field(&in[m], fb_root(&in[m]), 4), 0, &rb, &nb, &cb);
        if (nb != na) LOG("[mods] %s of %s: %d placement registries, %s's has %d - matched by place\n", rel, who[m], nb, who[0], na);
        for (int k = 0; k < na && k < nb; k++) {
            if (ra[k].has_id && rb[k].has_id && ra[k].id != rb[k].id) continue;
            Blob a = cur[k].b ? cur[k] : (Blob){in[0].b + ra[k].data, ra[k].len};
            Blob b = {in[m].b + rb[k].data, rb[k].len};
            uint64_t as, ad, bs, bd;
            uint32_t ac, bc;
            if (!reg_rows(&a, &as, &ad, &ac) || !reg_rows(&b, &bs, &bd, &bc)) continue;
            uint64_t *add = malloc(8ull * (bc ? bc : 1));
            uint32_t nadd = 0;
            for (uint32_t i = 0; i < bc; i++) {
                uint64_t t = fb_deref(&b, bd + 4ull * i);
                const char *nm;
                uint32_t nl;
                if (!t || !fb_str(&b, fb_field(&b, t, 0), &nm, &nl)) continue;
                bool have = false;
                for (uint32_t j = 0; j < ac && !have; j++) {
                    uint64_t u = fb_deref(&a, ad + 4ull * j);
                    const char *an;
                    uint32_t al;
                    have = u && fb_str(&a, fb_field(&a, u, 0), &an, &al) && al == nl && !memcmp(an, nm, nl);
                }
                if (!have) add[nadd++] = t;
            }
            if (!nadd) { free(add); continue; }
            uint64_t vec = (a.n + 3) & ~3ull, cpa = (vec + 4 + 4ull * (ac + nadd) + 15) & ~15ull, cpb = (cpa + a.n + 15) & ~15ull;
            uint64_t size = cpb + b.n;
            uint8_t *o = calloc(1, (size_t)size);
            memcpy(o, a.b, a.n);
            uint32_t rel32 = (uint32_t)(vec - as), cnt = ac + nadd;
            memcpy(o + as, &rel32, 4);  // (the rows' list: the new one)
            memcpy(o + vec, &cnt, 4);
            for (uint32_t j = 0; j < ac; j++) {
                uint64_t slot = vec + 4 + 4ull * j, t = fb_deref(&a, ad + 4ull * j);
                rel32 = (uint32_t)(cpa + t - slot);
                memcpy(o + slot, &rel32, 4);
            }
            for (uint32_t j = 0; j < nadd; j++) {
                uint64_t slot = vec + 4 + 4ull * (ac + j);
                rel32 = (uint32_t)(cpb + add[j] - slot);
                memcpy(o + slot, &rel32, 4);
            }
            memcpy(o + cpa, a.b, a.n), memcpy(o + cpb, b.b, b.n);
            free(cur[k].b);
            cur[k] = (Blob){o, size};
            rows_added += (int)nadd;
            free(add);
        }
        free(rb);
    }
    bool any = false;
    uint64_t size = in[0].n;
    for (int k = 0; k < na; k++) if (cur[k].b) any = true, size = ((size + 4 + 15) & ~15ull) + cur[k].n;
    if (!any) { free(ra), free(cur); return false; }
    uint8_t *o = calloc(1, (size_t)size + 64);
    memcpy(o, in[0].b, in[0].n);
    uint64_t end = in[0].n;
    for (int k = 0; k < na; k++) {
        if (!cur[k].b) continue;
        uint64_t at = ((end + 4 + 15) & ~15ull) - 4;  // (the length, then the bytes 16-aligned: a nested FlatBuffer)
        uint32_t len = (uint32_t)cur[k].n, rel32 = (uint32_t)(at - fb_field(&in[0], ra[k].entry, 1));
        memcpy(o + at, &len, 4), memcpy(o + at + 4, cur[k].b, cur[k].n);
        memcpy(o + fb_field(&in[0], ra[k].entry, 1), &rel32, 4);
        end = at + 4 + cur[k].n;
        free(cur[k].b);
    }
    out->b = o, out->n = end;
    LOG("[mods] %s merged: %d placement rows from mods after %s\n", rel, rows_added, who[0]);
    free(ra), free(cur);
    return true;
}

// ------------------------------------------------------------------ the merged files, made once per boot
typedef struct { char rel[512]; Blob b; } Merged;
static Merged *g_merged;
static int g_nmerged;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static bool ends(const char *s, const char *e) { size_t a = strlen(s), b = strlen(e); return a >= b && !strcmp(s + a - b, e); }
static bool starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }
static bool is_file(const char *p) { struct stat sb; return !stat(p, &sb) && S_ISREG(sb.st_mode); }
static void remember(const char *rel, Blob b) {
    g_merged = realloc(g_merged, sizeof *g_merged * (size_t)(g_nmerged + 1));
    snprintf(g_merged[g_nmerged].rel, sizeof g_merged[0].rel, "%s", rel);
    g_merged[g_nmerged++].b = b;
}
static const Merged *cached(const char *rel) {
    for (int i = 0; i < g_nmerged; i++) if (!strcmp(g_merged[i].rel, rel)) return &g_merged[i];
    return NULL;
}
static const char *mod_name_of(const char *root) {  // ("mods/<name>/romfs" -> "<name>", for the log)
    static char names[MODS_MAX][128];
    static int k;
    const char *a = strncmp(root, "mods/", 5) ? root : root + 5;
    const char *s = strchr(a, '/');
    char *o = names[k++ % MODS_MAX];
    snprintf(o, 128, "%.*s", (int)(s ? s - a : (long)strlen(a)), a);
    return o;
}

// the lists of the games' (by path)
static const ListRule k_za_quests = {"quests", false, 0, 5, -1};
static const ListRule k_pla_quests = {"requests", true, 1, -1, 2};
static const ListRule k_pla_presets = {"presets", false, 0, -1, -1};
static const ListRule k_pla_scripts = {"scripts", false, 0, -1, -1};
static const ListRule *list_rule(const char *rel) {
    if (starts(rel, "ik_event/bin/quest/") && ends(rel, "_quest.bin")) return &k_za_quests;
    if (starts(rel, "bin/event/event_progress/quest_list_") && ends(rel, ".bin")) return &k_pla_quests;
    if (!strcmp(rel, "bin/pokemon/data/poke_add.bin")) return &k_pla_presets;
    if (!strcmp(rel, "bin/event/script_id_record_release.bin")) return &k_pla_scripts;
    return NULL;
}

// ------------------------------------------------------------------ clothing data (Legends Studio's Outfit Builder): by a key,
// the root's other fields kept. Each outfit mod carries whole copies of the clothing files it adds to; two of them merge
// into one list per file - the first mod's entries, then each later mod's with keys not in yet:
//   Z-A  world/exl/dress_up_data/dress_up_data/dress_up_data.bin   {0 [item {0 u32 id, ...}]} by id, SORTED by id (the
//        game looks items up by it); dress_up_group_data.bin {0 [{0 name}]}; ik_chara/savm_pc/**.ccdatam {0 [{0 look}]};
//        ik_chara/sav_pc/**.ccdata {0 parts, 1, 3 [variant {0 name}]}; ik_chara/model_pc/**.trmmt {2 [variation {0 name}]};
//        world/exl/shop/shop_dress_up_lineup/... {0 [lineup {0 name, 1 [item {0 u32 id}]}]}: a lineup two mods add to gets
//        the items of both (by id)
//   Arceus bin/chara/table/dressup_table_p1.bin / _p2.bin        {0 [item {0 name}]} by name
typedef struct {
    const char *what;
    int list, key, ksize;   // (the root's list field; its entries' key field; 0 a string, 4 a u32)
    bool sorted;            // (the result sorted by the u32 key)
    uint32_t root_offs;     // (the root's other offset fields, as a bit mask: kept, pointing at the first mod's)
    int sub, sub_key;       // (lineups: a list in each entry merged too, by this u32 key; -1 none)
} KeyRule;
typedef struct { int src; uint64_t t; const char *s; uint32_t sl; uint32_t u; } KEnt;
static bool kent(const Blob *b, uint64_t t, int key, int ksize, KEnt *e) {
    if (ksize == 4) { uint64_t a = fb_field(b, t, key); e->u = a ? rd32(b, a) : 0; e->s = NULL, e->sl = 0; return a != 0; }
    return fb_str(b, fb_field(b, t, key), &e->s, &e->sl);
}
static bool kent_same(const KEnt *a, const KEnt *b, int ksize) { return ksize == 4 ? a->u == b->u : a->sl == b->sl && !memcmp(a->s, b->s, a->sl); }
static int kent_cmp(const void *x, const void *y) { const KEnt *a = x, *b = y; return a->u < b->u ? -1 : a->u > b->u; }
// the entries of a list (each mod's, in order), first key kept
static int kcollect(const Blob *in, int n, int m0, const uint64_t *lists, int key, int ksize, KEnt **out) {
    KEnt *e = NULL;
    int ne = 0, cap = 0;
    for (int m = m0; m < n; m++) {
        if (!lists[m]) continue;
        uint64_t data = lists[m] + 4;
        uint32_t cnt = rd32(&in[m], lists[m]);
        if (data + 4ull * cnt > in[m].n) continue;
        for (uint32_t k = 0; k < cnt; k++) {
            KEnt x = {m, fb_deref(&in[m], data + 4ull * k), NULL, 0, 0};
            if (!x.t || !kent(&in[m], x.t, key, ksize, &x)) continue;
            bool have = false;
            for (int j = 0; j < ne && !have; j++) have = kent_same(&e[j], &x, ksize);
            if (have) continue;
            if (ne == cap) cap = cap ? cap * 2 : 1024, e = realloc(e, sizeof *e * (size_t)cap);
            e[ne++] = x;
        }
    }
    *out = e;
    return ne;
}
typedef struct { uint8_t *b; uint64_t n, cap; } Out;
static uint64_t oput(Out *o, const void *p, uint64_t n, uint64_t align) {
    uint64_t at = (o->n + align - 1) & ~(align - 1);
    if (at + n > o->cap) { o->cap = (at + n) * 2 + 4096; o->b = realloc(o->b, o->cap); }
    memset(o->b + o->n, 0, at - o->n);
    if (p) memcpy(o->b + at, p, n); else memset(o->b + at, 0, n);
    o->n = at + n;
    return at;
}
static void oset32(Out *o, uint64_t at, uint32_t v) { memcpy(o->b + at, &v, 4); }
static bool merge_keyed(const char *rel, Blob *in, const char *const *who, int n, const KeyRule *r, Blob *out) {
    uint64_t lists[MODS_MAX] = {0}, roots[MODS_MAX];
    for (int m = 0; m < n; m++) {
        roots[m] = fb_root(&in[m]);
        lists[m] = fb_deref(&in[m], fb_field(&in[m], roots[m], r->list));
        if (!lists[m] || lists[m] + 4 > in[m].n) LOG("[mods] %s of %s: no %s list - left out\n", rel, who[m], r->what), lists[m] = 0;
    }
    if (!lists[0]) return false;
    KEnt *e;
    int ne = kcollect(in, n, 0, lists, r->key, r->ksize, &e);
    if (r->sorted) qsort(e, (size_t)ne, sizeof *e, kent_cmp);
    // the head: [root offset][the first mod's root vtable + table, its list field and offsets re-pointed][the list]
    // [lineups made new: vtable, table, their items' list]; then each mod's file whole, 16-aligned
    Out o = {0};
    uint64_t r0 = roots[0];
    int32_t so;
    memcpy(&so, in[0].b + r0, 4);
    uint64_t vt0 = (uint64_t)((int64_t)r0 - so);
    uint16_t vsz = rd16(&in[0], vt0), tsz = rd16(&in[0], vt0 + 2);
    oput(&o, NULL, 4, 4);
    uint64_t vt_at = oput(&o, in[0].b + vt0, vsz, 2);
    uint64_t root_at = oput(&o, in[0].b + r0, tsz, 8);
    int32_t nso = (int32_t)(root_at - vt_at);
    memcpy(o.b + root_at, &nso, 4), oset32(&o, 0, (uint32_t)root_at);
    uint64_t vec_at = oput(&o, NULL, 4 + 4ull * (uint64_t)ne, 4);
    oset32(&o, vec_at, (uint32_t)ne);
    // (lineups both mods have: new tables with the items of both)
    uint64_t *made = calloc((size_t)(ne ? ne : 1), sizeof *made);
    struct { int k; uint64_t vec; KEnt *items; int ni; } *sub = calloc((size_t)(ne ? ne : 1), sizeof *sub);
    int nsub = 0;
    if (r->sub >= 0)
        for (int k = 0; k < ne; k++) {
            uint64_t sl[MODS_MAX] = {0};
            int holders = 0;
            for (int m = 0; m < n; m++) {
                if (!lists[m]) continue;
                uint64_t data = lists[m] + 4;
                uint32_t cnt = rd32(&in[m], lists[m]);
                for (uint32_t q = 0; q < cnt; q++) {
                    KEnt x = {m, fb_deref(&in[m], data + 4ull * q), NULL, 0, 0};
                    if (x.t && kent(&in[m], x.t, r->key, r->ksize, &x) && kent_same(&e[k], &x, r->ksize)) {
                        sl[m] = fb_deref(&in[m], fb_field(&in[m], x.t, r->sub));
                        holders++;
                        break;
                    }
                }
            }
            if (holders < 2) continue;
            KEnt *it;
            int ni = kcollect(in, n, 0, sl, r->sub_key, 4, &it);
            uint16_t lvt[6] = {8, 12, 4, 8, 0, 0};  // (a lineup: {0 name, 1 items})
            uint64_t lvt_at = oput(&o, lvt, 8, 2), lt_at = oput(&o, NULL, 12, 4);
            int32_t lso = (int32_t)(lt_at - lvt_at);
            memcpy(o.b + lt_at, &lso, 4);
            uint64_t iv_at = oput(&o, NULL, 4 + 4ull * (uint64_t)ni, 4);
            oset32(&o, iv_at, (uint32_t)ni);
            oset32(&o, lt_at + 8, (uint32_t)(iv_at - (lt_at + 8)));
            made[k] = lt_at;
            sub[nsub].k = k, sub[nsub].vec = iv_at, sub[nsub].items = it, sub[nsub].ni = ni, nsub++;
        }
    uint64_t at[MODS_MAX];
    o.n = (o.n + 15) & ~15ull;
    for (int m = 0; m < n; m++) at[m] = oput(&o, in[m].b, in[m].n, 16);
    // the root's fields: the list -> the new one; the other offset fields -> the first mod's targets
    for (int f = 0; 4 + 2 * f < vsz; f++) {
        uint16_t fo = rd16(&in[0], vt0 + 4 + 2 * (uint64_t)f);
        if (!fo) continue;
        uint64_t slot = root_at + fo;
        if (f == r->list) oset32(&o, slot, (uint32_t)(vec_at - slot));
        else if (r->root_offs & (1u << f)) oset32(&o, slot, (uint32_t)(at[0] + fb_deref(&in[0], r0 + fo) - slot));
    }
    for (int k = 0; k < ne; k++) {
        uint64_t slot = vec_at + 4 + 4ull * (uint64_t)k;
        if (made[k]) {
            oset32(&o, slot, (uint32_t)(made[k] - slot));
            // (its name: the first holder's string)
            uint64_t ns = fb_field(&in[e[k].src], e[k].t, r->key);
            uint64_t target = at[e[k].src] + fb_deref(&in[e[k].src], ns);
            oset32(&o, made[k] + 4, (uint32_t)(target - (made[k] + 4)));
        } else oset32(&o, slot, (uint32_t)(at[e[k].src] + e[k].t - slot));
    }
    int added_items = 0;
    for (int q = 0; q < nsub; q++) {
        for (int i = 0; i < sub[q].ni; i++) {
            uint64_t slot = sub[q].vec + 4 + 4ull * (uint64_t)i;
            oset32(&o, slot, (uint32_t)(at[sub[q].items[i].src] + sub[q].items[i].t - slot));
            added_items += sub[q].items[i].src > 0;
        }
        free(sub[q].items);
    }
    int added = 0;
    for (int k = 0; k < ne; k++) added += e[k].src > 0;
    LOG("[mods] %s merged: %d %s, %d from mods after %s%s\n", rel, ne, r->what, added, who[0], nsub ? " (lineups of several mods joined)" : "");
    if (added_items) LOG("[mods] %s: %d lineup items from later mods\n", rel, added_items);
    free(e), free(made), free(sub);
    out->b = o.b, out->n = o.n;
    return true;
}
static const KeyRule k_za_dressup = {"items", 0, 0, 4, true, 0, -1, -1};
static const KeyRule k_za_groups = {"groups", 0, 0, 0, false, 0, -1, -1};
static const KeyRule k_za_ccdatam = {"looks", 0, 0, 0, false, 0, -1, -1};
static const KeyRule k_za_ccdata = {"variants", 3, 0, 0, false, (1u << 0) | (1u << 1), -1, -1};
static const KeyRule k_za_trmmt = {"variations", 2, 0, 0, false, 0, -1, -1};
static const KeyRule k_za_lineups = {"lineups", 0, 0, 0, false, 0, 1, 0};
static const KeyRule k_pla_dressup = {"dress-up items", 0, 0, 0, false, 0, -1, -1};
static const KeyRule *key_rule(const char *rel) {
    if (!strcmp(rel, "world/exl/dress_up_data/dress_up_data/dress_up_data.bin")) return &k_za_dressup;
    if (!strcmp(rel, "world/exl/dress_up_data/dress_up_group_data/dress_up_group_data.bin")) return &k_za_groups;
    if (!strcmp(rel, "world/exl/shop/shop_dress_up_lineup/shop_dress_up_lineup.bin")) return &k_za_lineups;
    if (starts(rel, "ik_chara/savm_pc") && ends(rel, ".ccdatam")) return &k_za_ccdatam;
    if (starts(rel, "ik_chara/sav_pc/") && ends(rel, ".ccdata")) return &k_za_ccdata;
    if (starts(rel, "ik_chara/model_pc/") && ends(rel, ".trmmt")) return &k_za_trmmt;
    if (starts(rel, "bin/chara/table/dressup_table_p") && ends(rel, ".bin")) return &k_pla_dressup;
    return NULL;
}

bool mod_romfs_merged(const char *rel, const uint8_t **data, uint64_t *size) {
    const ListRule *lr = list_rule(rel);
    const KeyRule *kr = key_rule(rel);
    bool msg = (starts(rel, "ik_message/") || starts(rel, "bin/message/")) && (ends(rel, ".dat") || ends(rel, ".tbl"));
    bool trpfd = !strcmp(rel, "arc/data.trpfd");
    bool gfpak = ends(rel, ".gfpak");
    bool trscn = starts(rel, "world/") && ends(rel, ".trscn");
    if (!lr && !kr && !msg && !trpfd && !gfpak && !trscn) return false;
    const char *dirs[MODS_MAX];
    int nd = mod_romfs_dirs(dirs, MODS_MAX);
    if (nd < 2) return false;
    pthread_mutex_lock(&g_lock);
    const Merged *c = cached(rel);
    if (!c) {
        char key[512];  // (a message pair: made and remembered together, under both names)
        snprintf(key, sizeof key, "%s", rel);
        if (msg) key[strlen(key) - 4] = 0;
        const char *who[MODS_MAX];
        Blob a[MODS_MAX] = {0}, t[MODS_MAX] = {0};
        int n = 0;
        for (int i = 0; i < nd; i++) {
            char p[1400], q[1400];
            if (msg) {
                snprintf(p, sizeof p, "%s/%s.dat", dirs[i], key), snprintf(q, sizeof q, "%s/%s.tbl", dirs[i], key);
                if (!is_file(p) && !is_file(q)) continue;
                if (!is_file(p) || !is_file(q)) {  // (lines changed with no labels: can't be matched - the first such mod's stands alone)
                    if (!n) { n = -1; break; }
                    LOG("[mods] %s of %s: .dat and .tbl not both there - left out of the merge\n", key, mod_name_of(dirs[i]));
                    continue;
                }
                if (!slurp(p, &a[n]) || !slurp(q, &t[n])) { free(a[n].b), free(t[n].b); a[n].b = t[n].b = NULL; continue; }
            } else {
                snprintf(p, sizeof p, "%s/%s", dirs[i], rel);
                if (!is_file(p) || !slurp(p, &a[n])) continue;
            }
            who[n++] = mod_name_of(dirs[i]);
        }
        bool made = false;
        if (n >= 2) {
            Blob base = {0};
            bool hb = (lr || gfpak) && g_base_read && g_base_read(rel, &base.b, &base.n);
            if (lr) { Blob o; if ((made = merge_list(rel, a, who, n, hb ? &base : NULL, lr, &o))) remember(rel, o); }
            else if (kr) { Blob o; if ((made = merge_keyed(rel, a, who, n, kr, &o))) remember(rel, o); }
            else if (trpfd) { Blob o; if ((made = merge_trpfd(a, who, n, &o))) remember(rel, o); }
            else if (trscn) { Blob o; if ((made = merge_trscn(rel, a, who, n, &o))) remember(rel, o); }
            else if (gfpak) { Blob o; if ((made = merge_gfpak(rel, a, who, n, hb ? &base : NULL, &o))) remember(rel, o); }
            else {
                Blob od, ot;
                char kd[520], kt[520];
                snprintf(kd, sizeof kd, "%s.dat", key), snprintf(kt, sizeof kt, "%s.tbl", key);
                if ((made = merge_messages(kd, a, t, who, n, &od, &ot))) remember(kd, od), remember(kt, ot);
            }
            free(base.b);
        }
        for (int i = 0; i < (n > 0 ? n : 0); i++) free(a[i].b), free(t[i].b);
        if (!made) remember(rel, (Blob){NULL, 0});  // (asked again: the first mod's copy, at once)
        if (msg && !made) {
            char other[520];
            snprintf(other, sizeof other, "%s%s", key, ends(rel, ".dat") ? ".tbl" : ".dat");
            if (!cached(other)) remember(other, (Blob){NULL, 0});
        }
        c = cached(rel);
    }
    bool ok = c && c->b.b;
    if (ok) *data = c->b.b, *size = c->b.n;
    pthread_mutex_unlock(&g_lock);
    return ok;
}

void mod_romfs_merged_reset(void) {
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_nmerged; i++) free(g_merged[i].b.b);
    free(g_merged);
    g_merged = NULL, g_nmerged = 0;
    pthread_mutex_unlock(&g_lock);
}
