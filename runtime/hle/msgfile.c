// Game Freak message files (both Legends games; the format as Legends Studio reads it: src/formats/message.h) - a line's
// words by its label, for the runtime's own screens (teams' shared missions, hle/team.c). <name>.dat: u16 sections (1),
// u16 lines, u32 section size, u32 0, u32 section offset; the section: u32 size, per line {u32 offset, u16 length (UTF-16
// units), u16 flags}, the lines XORed unit by unit with a key starting at 0x7C89 + 0x2983 * line, rotated left 3 after
// each unit; 0x10 n w1..wn = a control code (names, colours: left out here). <name>.tbl: "AHTB", u32 count, per label
// {u64 FNV-1a 64 of its name, u16 length with its NUL, the name}. Also: a RomFS file read whole (loose or romfs.bin).
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../platform.h"  // (Windows: pread)

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

uint64_t msg_fnv64(const char *s) {
    uint64_t h = 0xcbf29ce484222645ull;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
    return h;
}

// The line labelled `hash` as UTF-8 (control codes left out, line breaks as spaces): 1 found
int msg_line(const uint8_t *dat, size_t dn, const uint8_t *tbl, size_t tn, uint64_t hash, char *out, size_t cap) {
    if (!dat || !tbl || dn < 0x14 || tn < 8 || memcmp(tbl, "AHTB", 4) || !cap) return 0;
    uint32_t cnt = rd32(tbl + 4), idx = 0xffffffffu;
    size_t p = 8;
    for (uint32_t i = 0; i < cnt && p + 10 <= tn; i++) {
        uint64_t h;
        memcpy(&h, tbl + p, 8);
        uint16_t ln = rd16(tbl + p + 8);
        if (h == hash) { idx = i; break; }
        p += 10 + (size_t)ln;
    }
    uint16_t nlines = rd16(dat + 2);
    uint32_t so = rd32(dat + 12);
    if (idx >= nlines || so + 4 + 8ull * nlines > dn) return 0;
    uint32_t off = rd32(dat + so + 4 + 8 * idx);
    uint16_t len = rd16(dat + so + 8 + 8 * idx);
    if ((uint64_t)so + off + 2ull * len > dn) return 0;
    uint16_t key = (uint16_t)(0x7C89 + 0x2983 * idx);
    size_t k = 0;
    for (uint32_t i = 0; i < len; i++) {
        uint16_t u = (uint16_t)(rd16(dat + so + off + 2 * i) ^ key);
        key = (uint16_t)((key << 3) | (key >> 13));
        if (!u) break;
        if (u == 0x10 && i + 1 < len) {  // (a control code: its length next; its words skipped, keys turned for each)
            uint16_t n = (uint16_t)(rd16(dat + so + off + 2 * (i + 1)) ^ key);
            key = (uint16_t)((key << 3) | (key >> 13));
            for (uint16_t q = 0; q < n && i + 2 + q < len; q++) key = (uint16_t)((key << 3) | (key >> 13));
            i += 1 + n;
            continue;
        }
        uint32_t c = u;
        if (c == '\n' || c == '\r') c = ' ';
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < len) {
            uint16_t lo = (uint16_t)(rd16(dat + so + off + 2 * (i + 1)) ^ key);
            key = (uint16_t)((key << 3) | (key >> 13));
            c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00u), i++;
        }
        char b[4];
        int bn = c < 0x80 ? (b[0] = (char)c, 1) : c < 0x800 ? (b[0] = (char)(0xc0 | c >> 6), b[1] = (char)(0x80 | (c & 63)), 2)
               : c < 0x10000 ? (b[0] = (char)(0xe0 | c >> 12), b[1] = (char)(0x80 | ((c >> 6) & 63)), b[2] = (char)(0x80 | (c & 63)), 3)
                             : (b[0] = (char)(0xf0 | c >> 18), b[1] = (char)(0x80 | ((c >> 12) & 63)), b[2] = (char)(0x80 | ((c >> 6) & 63)), b[3] = (char)(0x80 | (c & 63)), 4);
        if (k + (size_t)bn + 1 > cap) break;
        memcpy(out + k, b, (size_t)bn), k += (size_t)bn;
    }
    while (k && out[k - 1] == ' ') k--;
    out[k] = 0;
    return k > 0;
}

// A RomFS file whole: loose under the romfs folder, or its range of the romfs.bin image (an install). NULL: none.
extern const char *g_romfs_dir;
bool romfs_image_file(const char *path, int *fd, uint64_t *off, uint64_t *size);  // runtime/services/fs.c
uint8_t *romfs_read_all(const char *rel, size_t *n) {
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", g_romfs_dir ? g_romfs_dir : "extracted/romfs", rel);
    FILE *f = fopen(p, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *b = sz > 0 && sz < (64l << 20) ? malloc((size_t)sz) : NULL;
        if (b && fread(b, 1, (size_t)sz, f) != (size_t)sz) free(b), b = NULL;
        fclose(f);
        if (b) *n = (size_t)sz;
        return b;
    }
    int fd;
    uint64_t off, size;
    if (!romfs_image_file(rel, &fd, &off, &size) || size > (64u << 20)) return NULL;
    uint8_t *b = malloc(size ? size : 1);
    for (uint64_t done = 0; b && done < size;) {
        ssize_t r = pread(fd, b + done, size - done, (off_t)(off + done));
        if (r <= 0) { free(b); return NULL; }
        done += (uint64_t)r;
    }
    *n = size;
    return b;
}
