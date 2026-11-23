// Z-A: a save made inside a mod's map, loaded without that mod (runtime/savefix.h). The save's place block names the
// level the player stands in; a level the game has no row for (world/ik_data/field/area/field_scene_area/
// field_scene_area_array.bin) loads into a black void with no way out. Such a save is handed to the game with its place
// moved somewhere safe - the file on disk stays as it is (turn the mod back on and the save is inside its map again):
//   1. outside the door that led into the missing map: mods/<mod>/maps.ini (Legends Studio writes it with the map's door:
//      "<map> = <outside map> x y z yaw", where to stand) - remembered in <save root>/lzr_maps.txt whenever the mod is on,
//      so it is still known after the mod is gone;
//   2. else the last place in one of the game's own levels this save was seen in (also kept in lzr_maps.txt);
//   3. else Lumiose's start (t1's default start position).
// The save format (Game Freak's "SwishCrypto", as Legends Studio's formats/za_save.cpp reads it): blocks XORed with a
// 127-byte pad, each block {u32 key, then - XORed with a XorShift32 stream from the key - type, length, value}, then a
// SHA-256 of (64 intro bytes + the stored blocks + 64 outro bytes). The place block 0x910D381F: char level[32], x y z 0,
// quaternion x y z w.
#include "savefix.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "hle.h"
#include "mods.h"
#include "mbedtls/sha256.h"
#include "cpu.h"

#define ZA_PROGRAM 0x0100F43008C44000ull
#define PLACE_KEY 0x910D381Fu

static const uint8_t INTRO[64] = {
    0x9E, 0xC9, 0x9C, 0xD7, 0x0E, 0xD3, 0x3C, 0x44, 0xFB, 0x93, 0x03, 0xDC, 0xEB, 0x39, 0xB4, 0x2A, 0x19, 0x47, 0xE9, 0x63, 0x4B, 0xA2,
    0x33, 0x44, 0x16, 0xBF, 0x82, 0xA2, 0xBA, 0x63, 0x55, 0xB6, 0x3D, 0x9D, 0xF2, 0x4B, 0x5F, 0x7B, 0x6A, 0xB2, 0x62, 0x1D, 0xC2, 0x1B,
    0x68, 0xE5, 0xC8, 0xB5, 0x3A, 0x05, 0x90, 0x00, 0xE8, 0xA8, 0x10, 0x3D, 0xE2, 0xEC, 0xF0, 0x0C, 0xB2, 0xED, 0x4F, 0x6D};
static const uint8_t OUTRO[64] = {
    0xD6, 0xC0, 0x1C, 0x59, 0x8B, 0xC8, 0xB8, 0xCB, 0x46, 0xE1, 0x53, 0xFC, 0x82, 0x8C, 0x75, 0x75, 0x13, 0xE0, 0x45, 0xDF, 0x32, 0x69,
    0x3C, 0x75, 0xF0, 0x59, 0xF8, 0xD9, 0xA2, 0x5F, 0xB2, 0x17, 0xE0, 0x80, 0x52, 0xDB, 0xEA, 0x89, 0x73, 0x99, 0x75, 0x79, 0xAF, 0xCB,
    0x2E, 0x80, 0x07, 0xE6, 0xF1, 0x26, 0xE0, 0x03, 0x0A, 0xE6, 0x6F, 0xF6, 0x41, 0xBF, 0x7E, 0x59, 0xC2, 0xAE, 0x55, 0xFD};
static const uint8_t PAD[127] = {
    0xA0, 0x92, 0xD1, 0x06, 0x07, 0xDB, 0x32, 0xA1, 0xAE, 0x01, 0xF5, 0xC5, 0x1E, 0x84, 0x4F, 0xE3, 0x53, 0xCA, 0x37, 0xF4, 0xA7, 0xB0,
    0x4D, 0xA0, 0x18, 0xB7, 0xC2, 0x97, 0xDA, 0x5F, 0x53, 0x2B, 0x75, 0xFA, 0x48, 0x16, 0xF8, 0xD4, 0x8A, 0x6F, 0x61, 0x05, 0xF4, 0xE2,
    0xFD, 0x04, 0xB5, 0xA3, 0x0F, 0xFC, 0x44, 0x92, 0xCB, 0x32, 0xE6, 0x1B, 0xB9, 0xB1, 0x2E, 0x01, 0xB0, 0x56, 0x53, 0x36, 0xD2, 0xD1,
    0x50, 0x3D, 0xDE, 0x5B, 0x2E, 0x0E, 0x52, 0xFD, 0xDF, 0x2F, 0x7B, 0xCA, 0x63, 0x50, 0xA4, 0x67, 0x5D, 0x23, 0x17, 0xC0, 0x52, 0xE1,
    0xA6, 0x30, 0x7C, 0x2B, 0xB6, 0x70, 0x36, 0x5B, 0x2A, 0x27, 0x69, 0x33, 0xF5, 0x63, 0x7B, 0x36, 0x3F, 0x26, 0x9B, 0xA3, 0xED, 0x7A,
    0x53, 0x00, 0xA4, 0x48, 0xB3, 0x50, 0x9E, 0x14, 0xA0, 0x52, 0xDE, 0x7E, 0x10, 0x2B, 0x1B, 0x77, 0x6E};

// The game's own levels (field_scene_area_array.bin's areaName rows, Z-A 2.0.2): a save in any of these is never moved.
static const char *const VANILLA[] = {
    "ba_battle_area_0003_01", "ba_battle_area_0009_01", "ba_battle_area_0015_01", "ba_battle_area_0071_01", "ba_battle_area_0080_01",
    "ba_battle_area_0121_01", "ba_battle_area_0149_01", "ba_battle_area_0181_01", "ba_battle_area_0248_01", "ba_battle_area_0303_01",
    "ba_battle_area_0323_01", "ba_battle_area_0334_01", "ba_battle_area_0354_01", "ba_battle_area_0359_01", "ba_battle_area_0359_z_01",
    "ba_battle_area_0382_01", "ba_battle_area_0383_01", "ba_battle_area_0384_01", "ba_battle_area_0398_01", "ba_battle_area_0448_01",
    "ba_battle_area_0478_01", "ba_battle_area_0485_01", "ba_battle_area_0491_01", "ba_battle_area_0678_01", "ba_battle_area_0689_01",
    "ba_battle_area_0701_01", "ba_battle_area_0718_01", "ba_battle_area_0807_01", "ba_battle_area_0952_01", "t1", "t1_battle1",
    "t1_battle2", "t1_battle3", "t1_battle4", "t1_battle5", "t1_ev001", "t1_ev004", "t1_i001", "t1_i001_2", "t1_i001_3", "t1_i001_4",
    "t1_i001_5", "t1_i001_6", "t1_i003", "t1_i004", "t1_i004a", "t1_i004b", "t1_i004b_subq", "t1_i004c", "t1_i004d", "t1_i005",
    "t1_i006_1", "t1_i006_2", "t1_i006_3", "t1_i007a", "t1_i007b", "t1_i007c", "t1_i007d", "t1_i007e", "t1_i008_1",
    "t1_i008_1_sub180", "t1_i011", "t1_i011_sub147", "t1_i012_1", "t1_i012_2", "t1_i013", "t1_i014", "t1_i014_1", "t1_i014_2",
    "t1_i015", "t1_last_battle", "t1_net_battle1", "t1_net_battle2", "t1_net_battle3", "t1_net_battle4", "t1_net_battle5", "t2", "t3",
    "t3_2", "t4_01", "t4_01_chapter0", "t4_01_sub202", "t4_02", "t4_02_chapter6", "t4_02_sp04", "t4_02_sp05", "t4_02_sub168", "t4_03",
    "t4_03_sub200", "t4_04", "t4_04_sp06", "t4_04_sp07", "t4_04_sub165", "t4_05", "t4_05_sub124", "t4_05_sub166", "t4_06",
    "t4_06_sp01", "t4_06_sp02", "t4_06_sp03", "t4_06_sub167", "t4_06_sub169", "t4_06_sub181", "t4_07", "t4_07_sub125",
    "t4_07_sub161", "t4_ev001", "t4_i004b", "t4_i004b_sub170", "t4_i004c", "t4_i004c_sub164", "t4_i007a", "t4_i007a_sub163",
    "t4_i007a_subgift", "t4_sp01", "t4_sp02", "t4_sp02_sub198", "t4_sp03", "t4_sp03_sub196", "t4_sp04", "t4_sp05", "t4_sp06", "t5",
    "t5_2", "t5_sub162"};
static bool vanilla(const char *lv) {
    for (size_t i = 0; i < sizeof VANILLA / sizeof *VANILLA; i++)
        if (!strcmp(VANILLA[i], lv)) return true;
    return false;
}

// ------------------------------------------------------------------ the save's blocks
typedef struct { uint32_t s; int c; } Xs;
static uint32_t xs_adv(uint32_t v) { v ^= v << 2; v ^= v >> 15; v ^= v << 13; return v; }
static void xs_init(Xs *x, uint32_t key) { x->s = key, x->c = 0; for (uint32_t k = key; k; k &= k - 1) x->s = xs_adv(x->s); }
static uint8_t xs_next(Xs *x) {
    uint8_t r = (uint8_t)(x->s >> (x->c * 8));
    if (x->c == 3) x->s = xs_adv(x->s), x->c = 0;
    else x->c++;
    return r;
}
static uint32_t xs_next32(Xs *x) { uint32_t a = xs_next(x), b = xs_next(x), c = xs_next(x), d = xs_next(x); return a | b << 8 | c << 16 | d << 24; }
static int value_size(uint8_t t) {
    switch (t) {
    case 3: case 8: case 12: return 1;
    case 9: case 13: return 2;
    case 10: case 14: case 16: return 4;
    case 11: case 15: case 17: return 8;
    default: return -1;
    }
}
static uint8_t unpad(const uint8_t *f, size_t i) { return f[i] ^ PAD[i % 127]; }
static uint32_t unpad32(const uint8_t *f, size_t i) { return unpad(f, i) | unpad(f, i + 1) << 8 | unpad(f, i + 2) << 16 | (uint32_t)unpad(f, i + 3) << 24; }

static void save_hash(const uint8_t *stored, size_t n, uint8_t out[32]) {
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0);
    mbedtls_sha256_update(&c, INTRO, 64);
    mbedtls_sha256_update(&c, stored, n);
    mbedtls_sha256_update(&c, OUTRO, 64);
    mbedtls_sha256_finish(&c, out);
    mbedtls_sha256_free(&c);
}

// Where the place block's value sits (file offset) and its key stream state there; false: not a Z-A save / no place
typedef struct { size_t at, len; Xs x; } Place;
static bool find_place(const uint8_t *f, size_t size, Place *pl) {
    if (size < 96) return false;
    size_t n = size - 32, o = 0;
    uint8_t h[32];
    save_hash(f, n, h);
    if (memcmp(h, f + n, 32)) return false;
    while (o + 5 <= n) {
        uint32_t key = unpad32(f, o);
        o += 4;
        Xs x;
        xs_init(&x, key);
        uint8_t type = unpad(f, o++) ^ xs_next(&x);
        size_t len;
        if (type == 1 || type == 2) len = 0;
        else if (type == 4) {
            if (o + 4 > n) return false;
            len = unpad32(f, o) ^ xs_next32(&x), o += 4;
        } else if (type == 5) {
            if (o + 5 > n) return false;
            uint32_t count = unpad32(f, o) ^ xs_next32(&x);
            o += 4;
            int es = value_size(unpad(f, o++) ^ xs_next(&x));
            if (es < 0) return false;
            len = (size_t)count * (size_t)es;
        } else {
            int es = value_size(type);
            if (es < 0) return false;
            len = (size_t)es;
        }
        if (o + len > n) return false;
        if (key == PLACE_KEY && type == 4 && len >= 64) { pl->at = o, pl->len = len, pl->x = x; return true; }
        o += len;
    }
    return false;
}
static void place_read(const uint8_t *f, const Place *pl, uint8_t v[64]) {
    Xs x = pl->x;
    for (size_t i = 0; i < 64; i++) v[i] = unpad(f, pl->at + i) ^ xs_next(&x);
}
static void place_write(uint8_t *f, size_t size, const Place *pl, const uint8_t v[64]) {
    Xs x = pl->x;
    for (size_t i = 0; i < 64; i++) f[pl->at + i] = v[i] ^ xs_next(&x) ^ PAD[(pl->at + i) % 127];
    save_hash(f, size - 32, f + size - 32);
}

// ------------------------------------------------------------------ the active mods' maps
static bool fb_ok(size_t n, uint64_t o, uint64_t len) { return o + len <= n; }
static uint32_t rd32(const uint8_t *b, size_t n, uint64_t o) { uint32_t v = 0; if (fb_ok(n, o, 4)) memcpy(&v, b + o, 4); return v; }
static uint64_t fb_field(const uint8_t *b, size_t n, uint64_t t, int i) {  // (a field's position in table t; 0 absent)
    if (!fb_ok(n, t, 4)) return 0;
    int32_t so;
    memcpy(&so, b + t, 4);
    uint64_t vt = t - (uint64_t)(int64_t)so;
    uint16_t vs = 0, fo = 0;
    if (!fb_ok(n, vt, 4)) return 0;
    memcpy(&vs, b + vt, 2);
    if (4 + 2 * (uint64_t)i + 2 > vs || !fb_ok(n, vt + 4 + 2 * (uint64_t)i, 2)) return 0;
    memcpy(&fo, b + vt + 4 + 2 * i, 2);
    return fo ? t + fo : 0;
}
static uint64_t fb_deref(const uint8_t *b, size_t n, uint64_t at) { return at ? at + rd32(b, n, at) : 0; }
// every areaName of a field_scene_area_array.bin: {0 [area {0 info {0 areaName}}]} -> cb(name)
static int area_names(const uint8_t *b, size_t n, void (*cb)(const char *, void *), void *u) {
    uint64_t root = rd32(b, n, 0), vec = fb_deref(b, n, fb_field(b, n, root, 0));
    if (!vec) return 0;
    uint32_t cnt = rd32(b, n, vec);
    int got = 0;
    for (uint32_t i = 0; i < cnt && fb_ok(n, vec + 4 + 4 * (uint64_t)i, 4); i++) {
        uint64_t area = fb_deref(b, n, vec + 4 + 4 * (uint64_t)i);
        uint64_t info = fb_deref(b, n, fb_field(b, n, area, 0));
        uint64_t s = fb_deref(b, n, fb_field(b, n, info, 0));
        uint32_t l = rd32(b, n, s);
        if (!s || !l || l > 63 || !fb_ok(n, s + 4, l)) continue;
        char nm[64];
        memcpy(nm, b + s + 4, l), nm[l] = 0;
        cb(nm, u), got++;
    }
    return got;
}

typedef struct { char name[64], to[64]; float p[3], yaw; bool door; } MapRec;
static MapRec *g_known;  // (names any active mod's row table has; door: from a maps.ini)
static int g_nknown, g_capknown;
static bool g_loaded;
static MapRec *known_find(const char *nm) {
    for (int i = 0; i < g_nknown; i++)
        if (!strcmp(g_known[i].name, nm)) return &g_known[i];
    return NULL;
}
static MapRec *known_add(const char *nm) {
    MapRec *r = known_find(nm);
    if (r) return r;
    if (g_nknown == g_capknown) g_capknown = g_capknown ? g_capknown * 2 : 64, g_known = realloc(g_known, sizeof *g_known * g_capknown);
    r = &g_known[g_nknown++];
    memset(r, 0, sizeof *r);
    snprintf(r->name, sizeof r->name, "%s", nm);
    return r;
}
static void add_name(const char *nm, void *u) { (void)u; known_add(nm); }

static uint8_t *slurp(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = sz > 0 ? malloc((size_t)sz) : NULL;
    if (b && fread(b, 1, (size_t)sz, f) != (size_t)sz) free(b), b = NULL;
    fclose(f);
    *n = b ? (size_t)sz : 0;
    return b;
}

// "<map> = <outside map> x y z yaw" lines (maps.ini, lzr_maps.txt's "map" lines without the word)
static bool parse_door(const char *ln, MapRec *r) {
    char nm[64], to[64];
    float p[3], yaw;
    if (sscanf(ln, " %63[^ =] = %63s %f %f %f %f", nm, to, &p[0], &p[1], &p[2], &yaw) != 6) return false;
    snprintf(r->name, sizeof r->name, "%s", nm), snprintf(r->to, sizeof r->to, "%s", to);
    memcpy(r->p, p, sizeof p), r->yaw = yaw, r->door = true;
    return true;
}

// The registry kept beside the saves: doors of maps seen in mods ("map" lines), each save's last place in the game's
// own levels ("last" lines)
typedef struct { char slot[64], level[64]; float p[3], yaw; } LastRec;
static MapRec *g_reg;  // (doors from lzr_maps.txt)
static int g_nreg;
static LastRec *g_last;
static int g_nlast;
static char g_reg_path[1100];

static void reg_write(void) {
    FILE *f = fopen(g_reg_path, "w");
    if (!f) return;
    fprintf(f, "# PL:Z-A Recomp: where the doors into mods' maps stand, and each save's last place in the game's own levels -\n"
               "# used when a save made inside a mod's map is loaded without that mod (runtime/savefix.c)\n");
    for (int i = 0; i < g_nreg; i++)
        fprintf(f, "map %s = %s %.3f %.3f %.3f %.2f\n", g_reg[i].name, g_reg[i].to, g_reg[i].p[0], g_reg[i].p[1], g_reg[i].p[2], g_reg[i].yaw);
    for (int i = 0; i < g_nlast; i++)
        fprintf(f, "last %s = %s %.3f %.3f %.3f %.2f\n", g_last[i].slot, g_last[i].level, g_last[i].p[0], g_last[i].p[1], g_last[i].p[2], g_last[i].yaw);
    fclose(f);
}
static void reg_door(const MapRec *d) {
    for (int i = 0; i < g_nreg; i++)
        if (!strcmp(g_reg[i].name, d->name)) {
            bool same = !strcmp(g_reg[i].to, d->to) && !memcmp(g_reg[i].p, d->p, sizeof d->p) && g_reg[i].yaw == d->yaw;
            g_reg[i] = *d;
            return (void)(same ? 0 : (reg_write(), 0));
        }
    g_reg = realloc(g_reg, sizeof *g_reg * (g_nreg + 1));
    g_reg[g_nreg++] = *d;
    reg_write();
}

static void load_known(void) {
    if (g_loaded) return;
    g_loaded = true;
    snprintf(g_reg_path, sizeof g_reg_path, "%s/lzr_maps.txt", g_save_dir);
    FILE *f = fopen(g_reg_path, "r");
    char ln[512];
    while (f && fgets(ln, sizeof ln, f)) {
        MapRec r;
        LastRec l;
        if (!strncmp(ln, "map ", 4) && parse_door(ln + 4, &r)) {
            g_reg = realloc(g_reg, sizeof *g_reg * (g_nreg + 1)), g_reg[g_nreg++] = r;
        } else if (!strncmp(ln, "last ", 5) && sscanf(ln + 5, " %63[^ =] = %63s %f %f %f %f", l.slot, l.level, &l.p[0], &l.p[1], &l.p[2], &l.yaw) == 6) {
            g_last = realloc(g_last, sizeof *g_last * (g_nlast + 1)), g_last[g_nlast++] = l;
        }
    }
    if (f) fclose(f);
    const char *dirs[MODS_MAX];
    int nd = mod_romfs_dirs(dirs, MODS_MAX);
    for (int i = 0; i < nd; i++) {
        char p[1200];
        size_t n;
        snprintf(p, sizeof p, "%s/world/ik_data/field/area/field_scene_area/field_scene_area_array.bin", dirs[i]);
        uint8_t *b = slurp(p, &n);
        if (b) LOG("[savefix] %s: %d maps\n", p, area_names(b, n, add_name, NULL)), free(b);
        snprintf(p, sizeof p, "%s/../maps.ini", dirs[i]);  // (the mod's folder: Legends Studio's list of its maps' doors)
        FILE *mf = fopen(p, "r");
        while (mf && fgets(ln, sizeof ln, mf)) {
            MapRec r;
            if (ln[0] == '#' || ln[0] == ';' || !parse_door(ln, &r)) continue;
            MapRec *k = known_add(r.name);
            *k = r;
            reg_door(&r);
            LOG("[savefix] %s: map %s, its door in %s at %.2f %.2f %.2f\n", p, r.name, r.to, r.p[0], r.p[1], r.p[2]);
        }
        if (mf) fclose(mf);
    }
}

static bool level_exists(const char *lv) { return vanilla(lv) || known_find(lv); }

static void slot_of(const char *path, char *slot, size_t cap) {  // (".../save_0/main" -> "save_0")
    const char *e = strrchr(path, '/'), *s = e;
    while (s && s > path && s[-1] != '/') s--;
    snprintf(slot, cap, "%.*s", e && s ? (int)(e - s) : 0, s ? s : "");
}

static void remember_last(const char *slot, const char *lv, const float p[3], float yaw) {
    for (int i = 0; i < g_nlast; i++)
        if (!strcmp(g_last[i].slot, slot)) {
            if (!strcmp(g_last[i].level, lv) && !memcmp(g_last[i].p, p, 12)) return;
            snprintf(g_last[i].level, sizeof g_last[i].level, "%s", lv), memcpy(g_last[i].p, p, 12), g_last[i].yaw = yaw;
            reg_write();
            return;
        }
    g_last = realloc(g_last, sizeof *g_last * (g_nlast + 1));
    LastRec *l = &g_last[g_nlast++];
    snprintf(l->slot, sizeof l->slot, "%s", slot), snprintf(l->level, sizeof l->level, "%s", lv), memcpy(l->p, p, 12), l->yaw = yaw;
    reg_write();
}

static bool is_save_file(const char *path) {
    if (g_program_id != ZA_PROGRAM) return false;
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    if (strcmp(b, "main") && strcmp(b, "backup")) return false;
    size_t sl = strlen(g_save_dir);
    return !strncmp(path, g_save_dir, sl) && path[sl] == '/';
}

// ------------------------------------------------------------------ the map the player is in (mod API 10: Lua game.level())
// The field's level object (vtable 0x7003da4248) keeps the current map's areaName at +0x40 (char[32]); f_7002add6fc writes
// it as a map loads (a hardware watch on it, going through a door: Hotel Z's lobby -> a mod's room). Its hook remembers the
// object (whichever argument is it), and the name is read live from there.
#define ZA_LEVEL_WRITER 0x7002add6fcull
#define ZA_LEVEL_VTABLE 0x7003da4248ull
static _Atomic uint64_t g_level_obj;
static bool level_obj_ok(uint64_t o) {
    return o >= 0x7000000000ull && o < 0x8000000000ull && !(o & 7) && *(const uint64_t *)(uintptr_t)o == ZA_LEVEL_VTABLE;
}
static int level_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    for (int i = 0; i < 4; i++)
        if (level_obj_ok(c->x[i])) {
            if (atomic_exchange(&g_level_obj, c->x[i]) != c->x[i]) LOG("[savefix] the field's level object: %llx\n", (unsigned long long)c->x[i]);
            break;
        }
    return 0;
}
static void level_hook_on(void) {
    static bool on;
    if (on || g_program_id != ZA_PROGRAM) return;
    on = true;
    extern void rt_register_fnhook_at(uint64_t addr, int (*fn)(Cpu *c, uint64_t addr));
    rt_register_fnhook_at(ZA_LEVEL_WRITER, level_hook);
}
int savefix_level(char *out, int cap) {
    if (cap > 0) out[0] = 0;
    uint64_t o = atomic_load(&g_level_obj);
    if (!o || !level_obj_ok(o) || cap <= 0) return 0;
    const char *s = (const char *)(uintptr_t)(o + 0x40);
    int n = 0;
    while (n < 31 && n < cap - 1 && s[n] && s[n] >= 0x20 && s[n] < 0x7f) out[n] = s[n], n++;
    out[n] = 0;
    return n > 0;
}

uint8_t *savefix_open(const char *path, size_t *size) {
    level_hook_on();  // (the save is read before the first map loads)
    if (!is_save_file(path)) return NULL;
    load_known();
    size_t n;
    uint8_t *f = slurp(path, &n);
    Place pl;
    if (!f || !find_place(f, n, &pl)) { free(f); return NULL; }
    uint8_t v[64];
    place_read(f, &pl, v);
    char lv[33];
    memcpy(lv, v, 32), lv[32] = 0;
    float q[8];
    memcpy(q, v + 32, 32);
    char slot[64];
    slot_of(path, slot, sizeof slot);
    if (!lv[0] || level_exists(lv)) {
        if (vanilla(lv) && !strcmp(strrchr(path, '/') + 1, "main")) remember_last(slot, lv, q, 2 * atan2f(q[5], q[7]) * 57.2957795f);
        free(f);
        return NULL;
    }
    // the level is gone: a safe place
    const char *to = "t1", *why = "Lumiose's start (nothing better known)";
    float p[3] = {-789.134f, 0.156f, -896.159f}, yaw = 36.794f;
    const MapRec *d = NULL;  // (a door that is itself in a gone map - room B entered from room A: that map's door, up to 8 rooms out)
    const char *want = lv;
    for (int hop = 0; hop < 8; hop++) {
        d = NULL;
        for (int i = 0; i < g_nreg && !d; i++)
            if (!strcmp(g_reg[i].name, want)) d = &g_reg[i];
        if (!d || level_exists(d->to)) break;
        want = d->to;
    }
    const LastRec *l = NULL;
    for (int i = 0; i < g_nlast && !l; i++)
        if (!strcmp(g_last[i].slot, slot) && vanilla(g_last[i].level)) l = &g_last[i];
    if (d && level_exists(d->to)) to = d->to, memcpy(p, d->p, sizeof p), yaw = d->yaw, why = "outside the door into it";
    else if (l) to = l->level, memcpy(p, l->p, sizeof p), yaw = l->yaw, why = "this save's last place in the game's own levels";
    memset(v, 0, 32);
    memcpy(v, to, strlen(to));
    float h = yaw * 3.14159265f / 360.f;
    float nq[8] = {p[0], p[1], p[2], 0, 0, sinf(h), 0, cosf(h)};
    memcpy(v + 32, nq, 32);
    place_write(f, n, &pl, v);
    LOG("[savefix] %s: saved in the map \"%s\", which no mod that is on has (a mod taken out?) - loaded in %s at %.2f %.2f %.2f facing "
        "%.1f: %s. The file itself is unchanged: turn the mod back on to be inside again.\n",
        path, lv, to, p[0], p[1], p[2], yaw, why);
    *size = n;
    return f;
}

void savefix_committed(const char *root) {  // (root: the mounted save, <save root>/save_<n>)
    if (g_program_id != ZA_PROGRAM) return;
    load_known();
    char p[1200], slot[64];
    snprintf(p, sizeof p, "%s/main", root);
    slot_of(p, slot, sizeof slot);
    size_t n;
    uint8_t *f = slurp(p, &n);
    Place pl;
    if (f && find_place(f, n, &pl)) {
        uint8_t v[64];
        place_read(f, &pl, v);
        char lv[33];
        memcpy(lv, v, 32), lv[32] = 0;
        float q[8];
        memcpy(q, v + 32, 32);
        if (vanilla(lv)) remember_last(slot, lv, q, 2 * atan2f(q[5], q[7]) * 57.2957795f);
    }
    free(f);
}

void savefix_reset(void) {
    atomic_store(&g_level_obj, 0);
    free(g_known), free(g_reg), free(g_last);
    g_known = NULL, g_reg = NULL, g_last = NULL;
    g_nknown = g_capknown = g_nreg = g_nlast = 0;
    g_loaded = false;
}
