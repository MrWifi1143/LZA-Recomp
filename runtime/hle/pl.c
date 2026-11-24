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
    "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", "/usr/share/fonts/droid/DroidSansFallbackFull.ttf",
    "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf",
    "/usr/share/fonts/wenquanyi/wqy-zenhei/wqy-zenhei.ttc", "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
    "/usr/share/fonts/wqy-zenhei/wqy-zenhei.ttc", "/usr/share/ghostscript/Resource/CIDFSubst/DroidSansFallback.ttf",
    "/usr/share/fonts/wenquanyi/wqy-microhei/wqy-microhei.ttc", "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc"};
static const char *const zh_tw[] = {
    "fonts/nintendo_udjxh-db_zh-tw_003.bfttf", "fonts/nintendo_udjxh-db_zh-tw_003.ttf",
    "C:/Windows/Fonts/msjh.ttc", "C:/Windows/Fonts/mingliu.ttc"};  // (then the Simplified Chinese choice)
static const char *const ko[] = {
    "fonts/nintendo_udsg-r_ko_003.bfttf", "fonts/nintendo_udsg-r_ko_003.ttf", "C:/Windows/Fonts/malgun.ttf",
    "C:/Windows/Fonts/gulim.ttc", "/System/Library/Fonts/AppleSDGothicNeo.ttc",
    "/usr/share/fonts/truetype/nanum/NanumGothic.ttf", "/usr/share/fonts/naver-nanum/NanumGothic.ttf",
    "/usr/share/fonts/nanum/NanumGothic.ttf", "/usr/share/fonts/TTF/NanumGothic.ttf",
    "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", "/usr/share/fonts/droid/DroidSansFallbackFull.ttf",
    "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf",
    "/usr/share/fonts/wenquanyi/wqy-zenhei/wqy-zenhei.ttc", "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
    "/usr/share/fonts/wqy-zenhei/wqy-zenhei.ttc", "/usr/share/ghostscript/Resource/CIDFSubst/DroidSansFallback.ttf"};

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
