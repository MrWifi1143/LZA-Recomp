// nn::pl shared system fonts. The Switch's system fonts are not part of the game; in order of preference:
//  1. LARECOMP_FONT=<file> (.ttf / .otf / .ttc face 0 / .bfttf); per language LARECOMP_FONT_ZH_CN / _ZH_TW / _KO
//  2. a dump from the user's own console in fonts/: nintendo_udsg-r_std_003.bfttf (Standard, Morisawa UD Shin Go),
//     nintendo_ext_003.bfttf (NintendoExt button glyphs), nintendo_udsg-r_org_zh-cn_003.bfttf +
//     nintendo_udsg-r_ext_zh-cn_003.bfttf (Simplified Chinese), nintendo_udjxh-db_zh-tw_003.bfttf (Traditional
//     Chinese), nintendo_udsg-r_ko_003.bfttf (Korean); plain .ttf versions of those names also work
//  3. a Japanese gothic like UD Shin Go (much closer to the game's look than Arial): Hiragino Sans W4 on macOS,
//     Yu Gothic Regular / Medium on Windows; for Chinese / Korean a system font of that language (it must have
//     TrueType outlines: Microsoft YaHei / JhengHei / Malgun Gothic on Windows, Droid Sans Fallback or WenQuanYi
//     Zen Hei on Linux)
//  4. Arial (the Chinese / Korean types fall back to the Standard font, whose hanzi / hangul are mostly missing:
//     those characters then show as "?")
// .bfttf is the console's obfuscated TTF: 8-byte header (magic, size) then every u32 XORed with a fixed key.
// .ttc collections get face 0 copied out as a standalone font (the game's font engine wants one sfnt).
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <pthread.h>

#include "../hle.h"

typedef struct { uint64_t addr, size; } Font;
// SharedFontType: 0 Standard, 1 ChineseSimple, 2 ChineseSimpleExt, 3 ChineseTraditional, 4 Korean, 5 NintendoExt
static Font fonts[6];
static int loaded[6];
static struct { char path[512]; Font f; } cache[6];  // (one copy of a file two types share)
static int ncache;

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *len = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc(*len + 4);
    if (fread(p, 1, *len, f) != *len) { free(p); p = NULL; }
    fclose(f);
    return p;
}

// .bfttf -> TTF in place (returns the new length, 0 if it isn't one)
static size_t bfttf_decode(uint8_t *d, size_t len) {
    static const uint32_t KEY = 0x49621806;
    if (len < 12) return 0;
    for (int swap = 0; swap < 2; swap++) {  // the key's byte order differs between descriptions; accept both
        uint32_t k = swap ? __builtin_bswap32(KEY) : KEY;
        uint32_t w0, w1, w2;
        memcpy(&w0, d, 4); memcpy(&w1, d + 4, 4); memcpy(&w2, d + 8, 4);
        uint32_t size = w1 ^ k, ver = w2 ^ k;
        if (size == 0 || size > len - 8 || (ver != 0x00000100u && ver != 0x4F54544Fu)) continue;  // sfnt 1.0 / OTTO
        (void)w0;
        for (size_t i = 0; i + 4 <= size; i += 4) {
            uint32_t w;
            memcpy(&w, d + 8 + i, 4);
            w ^= k;
            memcpy(d + i, &w, 4);
        }
        return size;
    }
    return 0;
}

// .ttc -> face 0 as its own sfnt (table data copied, offsets rewritten)
static uint8_t *ttc_face0(const uint8_t *f, size_t len, size_t *out_len) {
    if (len < 16 || memcmp(f, "ttcf", 4)) return NULL;
    uint32_t o = be32(f + 12);
    if (o + 12 > len) return NULL;
    uint32_t nt = (uint32_t)f[o + 4] << 8 | f[o + 5];
    size_t total = 12 + 16 * nt;
    for (uint32_t i = 0; i < nt; i++) total += (be32(f + o + 12 + 16 * i + 12) + 3) & ~3u;
    uint8_t *out = calloc(1, total);
    memcpy(out, f + o, 12);
    size_t pos = 12 + 16 * nt;
    for (uint32_t i = 0; i < nt; i++) {
        const uint8_t *e = f + o + 12 + 16 * i;
        uint32_t off = be32(e + 8), n = be32(e + 12);
        if ((size_t)off + n > len) { free(out); return NULL; }
        memcpy(out + 12 + 16 * i, e, 8);  // tag, checksum
        put32(out + 12 + 16 * i + 8, (uint32_t)pos);
        put32(out + 12 + 16 * i + 12, n);
        memcpy(out + pos, f + off, n);
        pos += (n + 3) & ~3u;
    }
    *out_len = total;
    return out;
}

// A font's characters (the game's font engine reads its "cmap"): the glyph of cp in one subtable, format 4 or 12
static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static uint32_t *cmap_read(const uint8_t *t, size_t len) {  // -> [0x110000] glyphs (free it), NULL: no such subtable
    if (len < 4) return NULL;
    const uint8_t *best = NULL;
    size_t room = 0;
    int rank = 0;
    for (uint32_t i = 0, n = be16(t + 2); i < n && 12 + 8 * (size_t)i <= len; i++) {
        uint32_t pid = be16(t + 4 + 8 * i), eid = be16(t + 6 + 8 * i), off = be32(t + 8 + 8 * i);
        if ((size_t)off + 16 > len || (pid != 0 && pid != 3) || (pid == 3 && eid != 1 && eid != 10)) continue;
        int r = be16(t + off) == 12 ? 2 : be16(t + off) == 4 ? 1 : 0;
        if (r > rank) rank = r, best = t + off, room = len - off;
    }
    uint32_t *map = best ? calloc(0x110000, 4) : NULL;
    if (!map) return NULL;
    if (rank == 2) {
        for (uint32_t i = 0, n = be32(best + 12); i < n && 28 + 12 * (size_t)i <= room; i++) {
            uint32_t a = be32(best + 16 + 12 * i), b = be32(best + 20 + 12 * i), g = be32(best + 24 + 12 * i);
            for (uint32_t c = a; c <= b && c < 0x110000; c++) map[c] = g + (c - a);
        }
        return map;
    }
    uint32_t sc = be16(best + 6) / 2;
    if (16 + 8 * (size_t)sc > room) { free(map); return NULL; }
    for (uint32_t i = 0; i < sc; i++) {
        uint32_t b = be16(best + 14 + 2 * i), a = be16(best + 16 + 2 * sc + 2 * i), delta = be16(best + 16 + 4 * sc + 2 * i);
        size_t ro = 16 + 6 * (size_t)sc + 2 * i;
        uint32_t range = be16(best + ro);
        for (uint32_t c = a; c <= b && c < 0xFFFF; c++) {
            uint32_t g = c;
            if (range) {
                size_t at = ro + range + 2 * (size_t)(c - a);
                g = at + 2 <= room ? be16(best + at) : 0;
                if (!g) continue;
            }
            map[c] = (g + delta) & 0xFFFF;
        }
    }
    return map;
}

// the "cmap" of map: format 4 (3, 1) and format 12 (3, 10); NULL: too many runs for format 4
static uint8_t *cmap_write(const uint32_t *map, size_t *out_len) {
    uint32_t n4 = 1, n12 = 0;  // (format 4 ends with a run of its own for ffff)
    for (uint32_t c = 0; c < 0x110000; c++) {
        bool on = map[c] && c != 0xFFFF, cont = on && c && c != 0x10000 && map[c - 1] && map[c] == map[c - 1] + 1;
        if (on && !cont) n12++, n4 += c < 0xFFFF;
    }
    size_t l4 = 16 + 8 * (size_t)n4, l12 = 16 + 12 * (size_t)n12, at12 = (20 + l4 + 3) & ~(size_t)3;
    uint8_t *t = l4 <= 0xFFFF ? calloc(1, at12 + l12) : NULL;
    if (!t) return NULL;
    put16(t + 2, 2);
    put16(t + 4, 3), put16(t + 6, 1), put32(t + 8, 20);
    put16(t + 12, 3), put16(t + 14, 10), put32(t + 16, (uint32_t)at12);
    uint8_t *f = t + 20, *g = t + at12;
    uint32_t sr = 1, es = 0;
    while (sr * 2 <= n4) sr *= 2, es++;
    put16(f, 4), put16(f + 2, (uint32_t)l4), put16(f + 6, n4 * 2), put16(f + 8, sr * 2), put16(f + 10, es), put16(f + 12, (n4 - sr) * 2);
    put16(g, 12), put32(g + 4, (uint32_t)l12), put32(g + 12, n12);
    uint32_t i4 = 0, i12 = 0;
    for (uint32_t c = 0; c < 0x110000;) {
        if (!map[c] || c == 0xFFFF) { c++; continue; }
        uint32_t e = c;
        while (e + 1 < 0x110000 && e + 1 != 0xFFFF && e + 1 != 0x10000 && map[e + 1] == map[e] + 1) e++;
        if (c < 0xFFFF) {
            put16(f + 14 + 2 * i4, e), put16(f + 16 + 2 * n4 + 2 * i4, c), put16(f + 16 + 4 * n4 + 2 * i4, (map[c] - c) & 0xFFFF);
            i4++;
        }
        put32(g + 16 + 12 * i12, c), put32(g + 20 + 12 * i12, e), put32(g + 24 + 12 * i12, map[c]);
        i12++, c = e + 1;
    }
    put16(f + 14 + 2 * i4, 0xFFFF), put16(f + 16 + 2 * n4 + 2 * i4, 0xFFFF), put16(f + 16 + 4 * n4 + 2 * i4, 1);
    *out_len = at12 + l12;
    return t;
}

// The game's font engine takes '?' of every shared font for the characters it doesn't have, and crashes at the start
// without one (both games: signal 11 at 38, whatever the language). Debian's / Ubuntu's Droid Sans Fallback has no Latin
// at all: its full-width letters (ff01-ff5e) stand in for the ASCII it lacks. -> the font (d, or a new one and d freed),
// NULL (d freed): no '?' to be had, another font then.
static uint8_t *font_ascii(uint8_t *d, size_t *len, const char *path) {
    uint8_t *e = NULL;
    for (uint32_t i = 0, n = *len >= 12 ? be16(d + 4) : 0; i < n && 28 + 16 * (size_t)i <= *len && !e; i++)
        if (!memcmp(d + 12 + 16 * i, "cmap", 4)) e = d + 12 + 16 * i;
    if (!e || (size_t)be32(e + 8) + be32(e + 12) > *len) return d;  // (nothing we can read: as it is)
    uint32_t *map = cmap_read(d + be32(e + 8), be32(e + 12));
    if (!map || map['?']) { free(map); return d; }
    uint32_t added = 0;
    for (uint32_t c = 0x21; c < 0x7F; c++)
        if (!map[c] && map[c + 0xFEE0]) map[c] = map[c + 0xFEE0], added++;
    size_t tl = 0, at = (*len + 3) & ~(size_t)3;
    uint8_t *t = map['?'] ? cmap_write(map, &tl) : NULL, *out = t ? calloc(1, at + tl) : NULL;
    free(map);
    if (out) {
        memcpy(out, d, *len);
        memcpy(out + at, t, tl);
        uint32_t sum = 0;
        for (size_t i = 0; i < tl; i += 4) sum += be32(t + i);  // (both subtables end on 4 bytes)
        uint8_t *oe = out + (e - d);
        put32(oe + 4, sum), put32(oe + 8, (uint32_t)at), put32(oe + 12, (uint32_t)tl);
        *len = at + tl;
        LOG("[pl] %s has no Latin letters: its full-width ones used (%u)\n", path, added);
    } else LOG("[pl] %s has no '?': not used (the game's font engine needs one)\n", path);
    free(t);
    free(d);
    return out;
}

static int load_one(const char *path, Font *ft) {
    for (int i = 0; i < ncache; i++)
        if (!strcmp(cache[i].path, path)) { *ft = cache[i].f; return 1; }
    size_t len;
    uint8_t *d = read_file(path, &len);
    if (!d) return 0;
    size_t n = strlen(path);
    if (n > 6 && !strcasecmp(path + n - 6, ".bfttf")) {
        len = bfttf_decode(d, len);
        if (!len) { LOG("[pl] %s: not a valid .bfttf\n", path); free(d); return 0; }
    } else if (len >= 4 && !memcmp(d, "ttcf", 4)) {
        size_t l2;
        uint8_t *f0 = ttc_face0(d, len, &l2);
        free(d);
        if (!f0) { LOG("[pl] %s: bad font collection\n", path); return 0; }
        d = f0;
        len = l2;
    }
    if (!(d = font_ascii(d, &len, path))) return 0;
    void *p = hle_alloc(len + 16);
    memcpy(p, d, len);
    free(d);
    ft->addr = (uint64_t)p;
    ft->size = len;
    LOG("[pl] system font %s (%zu bytes)\n", path, len);
    if (ncache < 6 && strlen(path) < sizeof cache[0].path) {
        strcpy(cache[ncache].path, path);
        cache[ncache++].f = *ft;
    }
    return 1;
}

RT_ON_RESET(pl_reset) {  // (they were in the HLE heap)
    memset(fonts, 0, sizeof fonts);
    memset(loaded, 0, sizeof loaded);
    ncache = 0;
}

static int load_first(const char *const *list, size_t n, Font *ft) {
    for (size_t i = 0; i < n; i++)
        if (list[i] && load_one(list[i], ft)) return 1;
    return 0;
}
#define LOAD_FIRST(list, ft) load_first(list, sizeof list / sizeof *list, ft)

// Simplified Chinese: the console font, else a system font with TrueType outlines (not Noto Sans CJK / Source Han
// Sans: CFF, see below). Droid Sans Fallback has hanzi of both kinds and hangul (ghostscript ships it on most Linux)
static const char *const zh_cn[] = {
    "fonts/nintendo_udsg-r_org_zh-cn_003.bfttf", "fonts/nintendo_udsg-r_org_zh-cn_003.ttf",
    "C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/simhei.ttf", "C:/Windows/Fonts/simsun.ttc",
    "/System/Library/Fonts/STHeiti Light.ttc", "/System/Library/Fonts/STHeiti Medium.ttc",
    "/usr/share/fonts/wenquanyi/wqy-zenhei/wqy-zenhei.ttc", "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
    "/usr/share/fonts/wqy-zenhei/wqy-zenhei.ttc", "/usr/share/ghostscript/Resource/CIDFSubst/DroidSansFallback.ttf",
    "/usr/share/fonts/wenquanyi/wqy-microhei/wqy-microhei.ttc", "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",  // (no Latin letters of their own: last)
    "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", "/usr/share/fonts/droid/DroidSansFallbackFull.ttf",
    "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf"};
static const char *const zh_tw[] = {
    "fonts/nintendo_udjxh-db_zh-tw_003.bfttf", "fonts/nintendo_udjxh-db_zh-tw_003.ttf",
    "C:/Windows/Fonts/msjh.ttc", "C:/Windows/Fonts/mingliu.ttc"};  // (then the Simplified Chinese choice)
static const char *const ko[] = {
    "fonts/nintendo_udsg-r_ko_003.bfttf", "fonts/nintendo_udsg-r_ko_003.ttf", "C:/Windows/Fonts/malgun.ttf",
    "C:/Windows/Fonts/gulim.ttc", "/System/Library/Fonts/AppleSDGothicNeo.ttc",
    "/usr/share/fonts/truetype/nanum/NanumGothic.ttf", "/usr/share/fonts/naver-nanum/NanumGothic.ttf",
    "/usr/share/fonts/nanum/NanumGothic.ttf", "/usr/share/fonts/TTF/NanumGothic.ttf",
    "/usr/share/fonts/wenquanyi/wqy-zenhei/wqy-zenhei.ttc", "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
    "/usr/share/fonts/wqy-zenhei/wqy-zenhei.ttc", "/usr/share/ghostscript/Resource/CIDFSubst/DroidSansFallback.ttf",  // (no Latin letters of their own: last)
    "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", "/usr/share/fonts/droid/DroidSansFallbackFull.ttf",
    "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf"};

static const Font *get_locked(int t);

static void load_type(int t) {
    Font *f = &fonts[t];
    switch (t) {
    case 0: {
        const char *std[] = {getenv("LARECOMP_FONT"), "fonts/nintendo_udsg-r_std_003.bfttf", "fonts/nintendo_udsg-r_std_003.ttf",
                             "fonts/nintendo_udsgr_std_003.ttf", "fonts/nintendo_udsgr_std_003.bfttf",
                             "/System/Library/Fonts/ヒラギノ角ゴシック W4.ttc",
                             // Windows: Yu Gothic Medium and MS Gothic before Regular, whose face on some Windows 10
                             // builds crashes the game's font engine at boot (issue #1: c0000005 accessing 0x38)
                             "C:/Windows/Fonts/YuGothM.ttc", "C:/Windows/Fonts/msgothic.ttc", "C:/Windows/Fonts/YuGothR.ttc",
                             "/System/Library/Fonts/Supplemental/Arial.ttf", "C:/Windows/Fonts/arial.ttf",
                             "C:/Windows/Fonts/tahoma.ttf",
                             // Linux: DejaVu Sans (Debian / Ubuntu, Arch, Fedora), else Noto Sans / Liberation Sans
                             // (SteamOS has no DejaVu; Bazzite, Fedora without DejaVu, keeps them in google-noto/ and
                             // liberation-sans-fonts/). Not Noto Sans CJK: CFF outlines, which the game's font engine
                             // crashes on (it wants TrueType)
                             "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                             "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                             "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
                             "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
                             "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf"};
        LOAD_FIRST(std, f);
        if (!f->addr) FATAL("no usable system font substitute\n");
        return;
    }
    case 1: {
        const char *env[] = {getenv("LARECOMP_FONT_ZH_CN")};
        if (LOAD_FIRST(env, f) || LOAD_FIRST(zh_cn, f)) return;
        break;
    }
    case 2: {  // ChineseSimpleExt: a few extra hanzi on the console; any full Chinese font has them
        const char *dump[] = {"fonts/nintendo_udsg-r_ext_zh-cn_003.bfttf", "fonts/nintendo_udsg-r_ext_zh-cn_003.ttf"};
        if (LOAD_FIRST(dump, f)) return;
        *f = *get_locked(1);
        return;
    }
    case 3: {
        const char *env[] = {getenv("LARECOMP_FONT_ZH_TW")};
        if (LOAD_FIRST(env, f) || LOAD_FIRST(zh_tw, f)) return;
        *f = *get_locked(1);
        return;
    }
    case 4: {
        const char *env[] = {getenv("LARECOMP_FONT_KO")};
        if (LOAD_FIRST(env, f) || LOAD_FIRST(ko, f)) return;
        break;
    }
    case 5: {
        const char *dump[] = {"fonts/nintendo_ext_003.bfttf", "fonts/nintendo_ext_003.ttf"};
        if (LOAD_FIRST(dump, f)) return;
        break;
    }
    }
    *f = *get_locked(0);
}

static const Font *get_locked(int t) {  // (a fallback only goes to a lower type: no loops)
    if (!loaded[t]) {
        loaded[t] = 1;
        load_type(t);
        if (t) LOG("[pl] shared font type %d -> %zu bytes\n", t, (size_t)fonts[t].size);
    }
    return &fonts[t];
}

static pthread_mutex_t font_lock = PTHREAD_MUTEX_INITIALIZER;
static const Font *font_for(uint64_t type) {
    pthread_mutex_lock(&font_lock);
    const Font *f = get_locked(type < 6 ? (int)type : 0);
    pthread_mutex_unlock(&font_lock);
    return f;
}

HLE_FUNC("_ZN2nn2pl22GetSharedFontLoadStateENS0_14SharedFontTypeE", pl_get_load_state) { c->x[0] = 1; }
HLE_FUNC("_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE", pl_get_address) { c->x[0] = font_for(c->x[0])->addr; }
HLE_FUNC("_ZN2nn2pl17GetSharedFontSizeENS0_14SharedFontTypeE", pl_get_size) { c->x[0] = font_for(c->x[0])->size; }
