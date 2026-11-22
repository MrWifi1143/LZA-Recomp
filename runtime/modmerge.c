// Mods that change the same game file, merged instead of the first one winning (runtime/mods.h mod_romfs_merged).
// Each quest mod Legends Studio writes carries a whole copy of the files it adds to - the quest list
// (ik_event/bin/quest/sub_quest.bin), the message files with its titles and names (ik_message/dat/<language>/...),
// and the pack index (arc/data.trpfd, without the files it has loose) - so two of them at once would each lose
// the other's quests. Merged here, by what the files are:
//   ik_event/bin/quest/*_quest.bin   FlatBuffers {0 [quest {0 id, ...}]}: the first mod's quests, then each later
//                                    mod's quests with ids the result doesn't have yet. The new root and its vector
//                                    sit in front of the mods' files copied whole (FlatBuffers offsets point
//                                    forward, so the copies' own tables stay as they are).
//   ik_message/**.dat + .tbl         the first mod's lines (and labels), then each later mod's lines with labels the
//                                    result doesn't have (re-keyed for their new place; the "_max" label stays last).
//                                    A line two mods both change: the first one's.
//   arc/data.trpfd                   {0 [u64 file hash], 1 [pack names], 2 [{0 pack}]}: a file stays in it only when
//                                    every mod's copy has it (each mod takes out the files it has loose).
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

// ------------------------------------------------------------------ a little FlatBuffers reading
static uint32_t rd32(const Blob *b, uint64_t o) { uint32_t v = 0; if (o + 4 <= b->n) memcpy(&v, b->b + o, 4); return v; }
static uint16_t rd16(const Blob *b, uint64_t o) { uint16_t v = 0; if (o + 2 <= b->n) memcpy(&v, b->b + o, 2); return v; }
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

// ------------------------------------------------------------------ quest lists: by id
static bool merge_quests(const char *rel, Blob *in, const char *const *who, int n, Blob *out) {
    typedef struct { int src; uint64_t table; const char *id; uint32_t idlen; uint64_t work_s; uint32_t work_n; } Ent;
    Ent *e = NULL;
    int ne = 0, cap = 0, added = 0;
    for (int m = 0; m < n; m++) {
        uint64_t data;
        uint32_t cnt;
        if (!fb_vec(&in[m], fb_root(&in[m]), 0, &data, &cnt)) { LOG("[mods] %s of %s: not a quest list - left out\n", rel, who[m]); continue; }
        for (uint32_t k = 0; k < cnt; k++) {
            uint64_t t = fb_deref(&in[m], data + 4ull * k);
            const char *id, *w = NULL;
            uint32_t il, wl = 0;
            if (!t || !fb_str(&in[m], fb_field(&in[m], t, 0), &id, &il)) continue;
            if (!fb_str(&in[m], fb_field(&in[m], t, 5), &w, &wl)) w = NULL, wl = 0;
            bool have = false;
            for (int j = 0; j < ne && !have; j++) have = e[j].idlen == il && !memcmp(e[j].id, id, il);
            if (have) continue;
            if (m > 0 && w)  // (two quests on one work: each changes the other's progress)
                for (int j = 0; j < ne; j++)
                    if (e[j].work_n == wl && !memcmp((const char *)in[e[j].src].b + e[j].work_s, w, wl))
                        LOG("[mods] %s: %.*s of %s and %.*s of %s both use %.*s - their progress mixes\n", rel, (int)il, id, who[m],
                            (int)e[j].idlen, e[j].id, who[e[j].src], (int)wl, w);
            if (ne == cap) cap = cap ? cap * 2 : 512, e = realloc(e, sizeof *e * (size_t)cap);
            e[ne++] = (Ent){m, t, id, il, w ? (uint64_t)(w - (const char *)in[m].b) : 0, wl};
            if (m > 0) added++;
        }
    }
    if (!ne) { free(e); return false; }
    // [root offset][vtable 6/8/4][root table][vector count + offsets] then each mod's file at a 16-aligned place
    uint64_t head = 20 + 4ull * (uint64_t)ne, at[MODS_MAX], size;
    head = (head + 15) & ~15ull;
    size = head;
    for (int m = 0; m < n; m++) at[m] = size, size = (size + in[m].n + 15) & ~15ull;
    uint8_t *o = calloc(1, (size_t)size);
    uint32_t root = 12, cnt = (uint32_t)ne, vecoff = 20 - 16;
    int32_t so = 12 - 4;
    uint16_t vt[4] = {6, 8, 4, 0};
    memcpy(o, &root, 4), memcpy(o + 4, vt, 8), memcpy(o + 12, &so, 4), memcpy(o + 16, &vecoff, 4), memcpy(o + 20, &cnt, 4);
    for (int k = 0; k < ne; k++) {
        uint64_t slot = 24 + 4ull * (uint64_t)k;
        uint32_t rel32 = (uint32_t)(at[e[k].src] + e[k].table - slot);
        memcpy(o + slot, &rel32, 4);
    }
    for (int m = 0; m < n; m++) memcpy(o + at[m], in[m].b, in[m].n);
    out->b = o, out->n = size;
    LOG("[mods] %s merged: %d quests, %d of them from mods after %s\n", rel, ne, added, who[0]);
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

// ------------------------------------------------------------------ the pack index: files every mod's copy keeps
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

// ------------------------------------------------------------------ the merged files, made once per boot
typedef struct { char rel[512]; Blob b; } Merged;
static Merged *g_merged;
static int g_nmerged;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static bool ends(const char *s, const char *e) { size_t a = strlen(s), b = strlen(e); return a >= b && !strcmp(s + a - b, e); }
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

bool mod_romfs_merged(const char *rel, const uint8_t **data, uint64_t *size) {
    bool quests = !strncmp(rel, "ik_event/bin/quest/", 19) && ends(rel, "_quest.bin");
    bool msg = !strncmp(rel, "ik_message/", 11) && (ends(rel, ".dat") || ends(rel, ".tbl"));
    bool trpfd = !strcmp(rel, "arc/data.trpfd");
    if (!quests && !msg && !trpfd) return false;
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
            if (quests) { Blob o; if ((made = merge_quests(rel, a, who, n, &o))) remember(rel, o); }
            else if (trpfd) { Blob o; if ((made = merge_trpfd(a, who, n, &o))) remember(rel, o); }
            else {
                Blob od, ot;
                char kd[520], kt[520];
                snprintf(kd, sizeof kd, "%s.dat", key), snprintf(kt, sizeof kt, "%s.tbl", key);
                if ((made = merge_messages(kd, a, t, who, n, &od, &ot))) remember(kd, od), remember(kt, ot);
            }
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
