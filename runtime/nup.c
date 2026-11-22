// NUP containers -> game files (runtime/nup.h). The format (SPEC.md v1 of github.com/a55uka/nup, all little-endian):
//   0x00 superblock (0x80): "NUP\x01", header_size, header_version, toc_offset (== header_size), toc_size,
//        toc_sha256, blob_offset (16-aligned, after the TOC), file_size, package_count, flags (0), uuid, reserved (0).
//   TOC: "TOC\x01", package_count, dir_count, file_count, string_pool_off, string_pool_size, reserved, then the
//        package records (0x40: title_id, root/exefs/romfs dir, version, kind 0 base / 1 update / 2 addon, flags bit 0
//        standalone_update, meta block), dir records (0x18: name, first_child, child_count), file records (0x50: name,
//        size, extent offset / stored size, SHA-256 of the content, codec 0 raw / 1 one zstd frame), the children
//        array (u32 node ids: < dir_count a directory, else a file) and the string pool (names, not 0-terminated).
//   Blob region: the extents, 16-byte aligned; per-package meta TLVs (0x0004 = the display version) after them.
// Read as the format's reader rules ask (SPEC §6.1): the superblock checked, the TOC hashed before anything in it is
// used, every offset and size bounds-checked, unknown codecs / kinds / flags refused, names never trusted as paths.
// Each file's content is hashed as it is written and compared with its SHA-256.
// Updates are full trees: the RomFS is the base game's files with the update's laid over them by path (SPEC
// appendix A), the exefs the update's own (the base game's when the update has none).
#include "nup.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "nxpkg.h"  // (nx_sha256_*)
#include "platform.h"  // (Windows: POSIX mkdir)
#include "romfs_build.h"
#include "rt.h"
#include "zstd_dec.h"

#ifdef _WIN32
#define xseek(f, o) _fseeki64(f, (long long)(o), SEEK_SET)
#define xsize(f) (_fseeki64(f, 0, SEEK_END), (uint64_t)_ftelli64(f))
#else
#define xseek(f, o) fseeko(f, (off_t)(o), SEEK_SET)
#define xsize(f) (fseeko(f, 0, SEEK_END), (uint64_t)ftello(f))
#endif

#define NO_DIR 0xFFFFFFFFu
#define MAX_BOX 32
#define MAX_TOC (512ull << 20)
#define BUF (4u << 20)
enum { K_BASE, K_UPDATE, K_ADDON, K_ADDON_UPDATE, K_SYSTEM, K_COUNT };

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t u64(const uint8_t *p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }
static bool zero(const uint8_t *p, size_t n) { for (size_t i = 0; i < n; i++) if (p[i]) return false; return true; }

typedef struct {  // one .nup file
    char path[1024];
    FILE *f;
    uint64_t size, blob;
    uint8_t *toc;
    uint64_t toc_size, ndir, nfile, nslot;
    uint32_t npkg;
    uint64_t pkg_at, dir_at, file_at, slot_at, pool_at, pool_size;  // (offsets in toc)
} Box;

typedef struct {  // a package record
    int box;
    uint64_t title;
    uint32_t root, exefs, romfs, version;
    uint8_t kind, flags;
    char disp[32];  // (its display version TLV, "" none)
} Pkg;

struct Nup {
    Box box[MAX_BOX];
    int nbox;
    Pkg *pk;
    int npk;
    int base, upd[16], nupd, dlc;  // (indexes into pk; dlc -1 none)
    uint64_t title;
    int damaged;
    char damaged_file[256];
    uint8_t *buf, *zbuf;
    ZSTD_DStream *zs;
};

static bool ext_nup(const char *p) {
    size_t n = strlen(p);
    return n > 4 && p[n - 4] == '.' && tolower((unsigned char)p[n - 3]) == 'n' && tolower((unsigned char)p[n - 2]) == 'u' &&
           tolower((unsigned char)p[n - 1]) == 'p';
}
static const char *base_name(const char *p) {
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static char g_more[4][1024];  // (nup_add_path)
static int g_nmore;
void nup_add_path(const char *path) {
    if (!path || !*path || g_nmore >= 4) return;
    snprintf(g_more[g_nmore], sizeof g_more[0], "%s", path);
    for (char *c = g_more[g_nmore]; *c; c++) if (*c == '\\') *c = '/';
    g_nmore++;
}

// .nup files in path (a file, or a folder a few levels deep), into list (sorted per folder: the same order each time)
typedef struct { char (*p)[1024]; int n; } Found;
static int by_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void scan(const char *path, int depth, Found *fo) {
    struct stat st;
    if (stat(path, &st) != 0) return;
    if (S_ISREG(st.st_mode)) {
        if (!ext_nup(path) || fo->n >= MAX_BOX) return;
        if (fo->p) {  // (NULL: only counted - nup_any)
            for (int i = 0; i < fo->n; i++) if (!strcmp(fo->p[i], path)) return;
            snprintf(fo->p[fo->n], 1024, "%s", path);
        }
        fo->n++;
        return;
    }
    if (!S_ISDIR(st.st_mode) || depth > 4) return;
    DIR *d = opendir(path);
    if (!d) return;
    char **names = NULL;
    int nn = 0;
    for (struct dirent *e; (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        names = realloc(names, sizeof *names * (size_t)(nn + 1));
        names[nn++] = strdup(e->d_name);
    }
    closedir(d);
    if (nn) qsort(names, (size_t)nn, sizeof *names, by_str);
    for (int i = 0; i < nn; i++) {
        char p[1100];
        snprintf(p, sizeof p, "%s/%s", path, names[i]);
        if (strcmp(names[i], "extracted") && strcmp(names[i], "extracted.unpack")) scan(p, depth + 1, fo);  // (our own)
        free(names[i]);
    }
    free(names);
}

bool nup_any(const char *path) {
    Found fo = {0};
    scan(path, 0, &fo);
    return fo.n > 0;
}

// ------------------------------------------------------------------ opening one container
static bool rd(FILE *f, uint64_t off, void *b, size_t n) { return !xseek(f, off) && fread(b, 1, n, f) == n; }

static bool name_ref(const Box *b, const uint8_t *rec, const uint8_t **name, uint32_t *len) {
    uint32_t off = u32(rec), n = u32(rec + 4);
    if ((uint64_t)off + n > b->pool_size) return false;
    *name = b->toc + b->pool_at + off, *len = n;
    return true;
}
static const uint8_t *dir_rec(const Box *b, uint32_t i) { return b->toc + b->dir_at + 0x18ull * i; }
static const uint8_t *file_rec(const Box *b, uint64_t i) { return b->toc + b->file_at + 0x50ull * i; }
static uint32_t slot(const Box *b, uint64_t i) { return u32(b->toc + b->slot_at + 4 * i); }

#define BAD(...) do { snprintf(why, wn, __VA_ARGS__); return false; } while (0)
static bool open_box(Box *b, const char *path, char *why, size_t wn) {
    snprintf(b->path, sizeof b->path, "%s", path);
    if (!(b->f = fopen(path, "rb"))) BAD("%s: can't open it", path);
    b->size = xsize(b->f);
    uint8_t h[0x80];
    if (!rd(b->f, 0, h, sizeof h)) BAD("%s: shorter than a NUP header", path);
    if (memcmp(h, "NUP", 3)) BAD("%s: not a NUP container (no NUP magic)", path);
    if (h[3] != 1) BAD("%s: NUP format version %u - this reads version 1", path, h[3]);
    uint16_t hsize = u16(h + 4);
    uint64_t toc_off = u64(h + 8), toc_size = u64(h + 0x10), blob = u64(h + 0x38), fsize = u64(h + 0x40);
    uint32_t npkg = u32(h + 0x48), flags = u32(h + 0x4c);
    if (hsize < 0x80) BAD("%s: header size 0x%x", path, hsize);
    if (!zero(h + 0x60, 32)) BAD("%s: reserved header bytes not zero", path);
    if (flags) BAD("%s: unknown container flags 0x%x", path, flags);
    if (fsize != b->size) BAD("%s: %llu bytes, its header says %llu (cut short or damaged)", path, (unsigned long long)b->size,
                              (unsigned long long)fsize);
    if (toc_off != hsize || toc_size < 0x30 || toc_size > MAX_TOC || toc_size > fsize - toc_off || (blob & 15) ||
        blob < toc_off + toc_size || blob > fsize)
        BAD("%s: table of contents / blob region outside the file", path);
    if (npkg < 1) BAD("%s: no packages", path);
    if (!(b->toc = malloc(toc_size))) BAD("out of memory");
    if (!rd(b->f, toc_off, b->toc, toc_size)) BAD("%s: can't read its table of contents", path);
    uint8_t dg[32];
    NxSha256 sc;
    nx_sha256_init(&sc), nx_sha256_update(&sc, b->toc, toc_size), nx_sha256_final(&sc, dg);
    if (memcmp(dg, h + 0x18, 32)) BAD("%s: its table of contents doesn't match its SHA-256 (damaged or altered)", path);
    const uint8_t *t = b->toc;
    if (memcmp(t, "TOC\x01", 4)) BAD("%s: no TOC magic", path);
    if (u32(t + 4) != npkg) BAD("%s: package counts differ", path);
    uint64_t ndir = u64(t + 8), nfile = u64(t + 0x10), pool_off = u64(t + 0x18), pool_size = u64(t + 0x20);
    if (ndir > toc_size / 0x18 || nfile > toc_size / 0x50 || npkg > toc_size / 0x40 || ndir >= NO_DIR) BAD("%s: record counts too big", path);
    uint64_t need = 0x30 + 0x40ull * npkg + 0x18 * ndir + 0x50 * nfile;
    if (need > toc_size || pool_off < need || pool_off > toc_size || pool_size > toc_size - pool_off || (pool_off - need) % 4)
        BAD("%s: table of contents laid out wrong", path);
    b->npkg = npkg, b->ndir = ndir, b->nfile = nfile, b->toc_size = toc_size, b->blob = blob;
    b->pkg_at = 0x30, b->dir_at = 0x30 + 0x40ull * npkg, b->file_at = b->dir_at + 0x18 * ndir, b->slot_at = need;
    b->nslot = (pool_off - need) / 4, b->pool_at = pool_off, b->pool_size = pool_size;
    // files: names in the pool, extents in the blob region (aligned), known codecs, sizes that fit them
    for (uint64_t i = 0; i < nfile; i++) {
        const uint8_t *r = file_rec(b, i), *nm;
        uint32_t nl;
        uint64_t size = u64(r + 8), eoff = u64(r + 0x10), esz = u64(r + 0x18);
        if (!name_ref(b, r, &nm, &nl)) BAD("%s: file %llu's name outside the string pool", path, (unsigned long long)i);
        if (r[0x40] > 1) BAD("%s: file %llu: unknown codec %u", path, (unsigned long long)i, r[0x40]);
        if (r[0x41]) BAD("%s: file %llu: unknown codec flags", path, (unsigned long long)i);
        if (!size) {
            if (eoff || esz || r[0x40]) BAD("%s: empty file %llu with an extent", path, (unsigned long long)i);
            continue;
        }
        if (!esz || eoff < blob || eoff > fsize || esz > fsize - eoff || (eoff & 15))
            BAD("%s: file %llu's data outside the blob region", path, (unsigned long long)i);
        if (r[0x40] == 0 && esz != size) BAD("%s: file %llu stored raw with another size", path, (unsigned long long)i);
    }
    uint64_t used = 0;
    for (uint64_t i = 0; i < ndir; i++) {
        const uint8_t *r = dir_rec(b, (uint32_t)i), *nm;
        uint32_t nl;
        if (!name_ref(b, r, &nm, &nl)) BAD("%s: directory %llu's name outside the string pool", path, (unsigned long long)i);
        uint64_t first = u32(r + 8), cnt = u32(r + 12);
        if (first + cnt > b->nslot) BAD("%s: directory %llu's children outside the children array", path, (unsigned long long)i);
        used += cnt;
    }
    if (used != b->nslot) BAD("%s: children array of %llu slots, the directories use %llu", path, (unsigned long long)b->nslot,
                              (unsigned long long)used);
    for (uint64_t i = 0; i < b->nslot; i++)
        if (slot(b, i) >= ndir + nfile) BAD("%s: a child node id out of range", path);
    bool has_base = false;
    for (uint32_t i = 0; i < npkg; i++) has_base |= t[b->pkg_at + 0x40ull * i + 0x18] == K_BASE;
    for (uint32_t i = 0; i < npkg; i++) {
        const uint8_t *p = t + b->pkg_at + 0x40ull * i;
        uint32_t root = u32(p + 8), ex = u32(p + 12), ro = u32(p + 16);
        uint64_t mo = u64(p + 0x20), ms = u32(p + 0x28);
        if (p[0x18] >= K_COUNT) BAD("%s: package %u: unknown kind %u", path, i, p[0x18]);
        if (u16(p + 0x1a) || u32(p + 0x1c)) BAD("%s: package %u: reserved bytes not zero", path, i);
        if (p[0x19] & ~1u) BAD("%s: package %u: unknown flags 0x%x", path, i, p[0x19]);
        if (root >= ndir || (ex != NO_DIR && ex >= ndir) || (ro != NO_DIR && ro >= ndir)) BAD("%s: package %u: directory out of range", path, i);
        if (ms && (mo > fsize || ms > fsize - mo)) BAD("%s: package %u: meta block outside the file", path, i);
        if (p[0x18] == K_UPDATE && !has_base && !(p[0x19] & 1)) BAD("%s: package %u: an update without a base and not marked standalone", path, i);
    }
    return true;
}

static void box_close(Box *b) {
    if (b->f) fclose(b->f);
    free(b->toc);
    memset(b, 0, sizeof *b);
}

// The package's display version (meta TLV 0x0004), for the log only. (The reference tool as of 2026-11 numbers its TLVs
// from 0 - its display version lands in 0x0003, its title name in 0x0004 -, so whichever of the two looks like a
// version, digits and dots, is taken.)
static bool version_text(const uint8_t *t, uint32_t n) {
    if (!n || n > 31 || !isdigit(t[0])) return false;
    for (uint32_t i = 0; i < n; i++) if (!isdigit(t[i]) && t[i] != '.') return false;
    return true;
}
static void display_version(const Box *b, const uint8_t *p, char *out, size_t n) {
    out[0] = 0;
    uint64_t mo = u64(p + 0x20), ms = u32(p + 0x28);
    if (!ms || ms > (1u << 20)) return;
    uint8_t *m = malloc(ms);
    if (m && rd(b->f, mo, m, ms))
        for (uint64_t at = 0; at + 8 <= ms;) {
            uint32_t sz = u32(m + at + 4), t = u16(m + at);
            if (sz > ms - at - 8) break;
            if ((t == 4 || t == 3) && version_text(m + at + 8, sz) && (t == 4 || !out[0]))
                snprintf(out, n, "%.*s", (int)(sz < n - 1 ? sz : n - 1), (const char *)m + at + 8);
            at += 8 + sz;
        }
    free(m);
}

// ------------------------------------------------------------------ opening the player's containers
static int pkg_find(const Nup *N, int kind, uint64_t title) {
    for (int i = 0; i < N->npk; i++)
        if (N->pk[i].kind == kind && N->pk[i].title == title) return i;
    return -1;
}
static bool is_update_of(uint64_t tid, uint64_t base) { return tid == base || tid == (base | 0x800); }  // (the patch's id)
static bool is_addon_of(uint64_t tid, uint64_t base) { return (tid & ~0xFFFull) == base + 0x1000; }
static const char *kind_name(int k) {
    static const char *const n[] = {"base", "update", "addon", "addon_update", "system"};
    return k >= 0 && k < K_COUNT ? n[k] : "?";
}

Nup *nup_open(const char *path, const uint64_t *titles, int *err, char *why, size_t wn) {
    *err = NUP_READ_ERROR;
    why[0] = 0;
    char (*list)[1024] = calloc(MAX_BOX, 1024);
    Nup *N = calloc(1, sizeof *N);
    if (!list || !N) { free(list), free(N); snprintf(why, wn, "out of memory"); return NULL; }
    Found fo = {list, 0};
    scan(path, 0, &fo);
    for (int i = 0; i < g_nmore; i++) scan(g_more[i], 0, &fo);
    N->dlc = -1, N->base = -1;
    for (int i = 0; i < fo.n; i++) {
        Box *b = &N->box[N->nbox];
        if (!open_box(b, list[i], why, wn)) {
            LOG("[nup] %s\n", why);
            *err = strstr(why, "out of memory") ? NUP_READ_ERROR : NUP_BAD;
            box_close(b), free(list), nup_close(N);
            return NULL;
        }
        LOG("[nup] %s: %llu bytes, %u packages, %llu directories, %llu files (table of contents checked)\n", b->path,
            (unsigned long long)b->size, b->npkg, (unsigned long long)b->ndir, (unsigned long long)b->nfile);
        N->pk = realloc(N->pk, sizeof *N->pk * (size_t)(N->npk + b->npkg));
        for (uint32_t k = 0; k < b->npkg; k++) {
            const uint8_t *p = b->toc + b->pkg_at + 0x40ull * k;
            Pkg *q = &N->pk[N->npk++];
            memset(q, 0, sizeof *q);
            q->box = N->nbox, q->title = u64(p), q->root = u32(p + 8), q->exefs = u32(p + 12), q->romfs = u32(p + 16);
            q->version = u32(p + 0x14), q->kind = p[0x18], q->flags = p[0x19];
            display_version(b, p, q->disp, sizeof q->disp);
            LOG("[nup]   %s %016llx v%u%s%s%s, exefs %s, romfs %s\n", kind_name(q->kind), (unsigned long long)q->title, q->version,
                q->disp[0] ? " (display version " : "", q->disp, q->disp[0] ? ")" : "", q->exefs != NO_DIR ? "yes" : "no",
                q->romfs != NO_DIR ? "yes" : "no");
        }
        N->nbox++;
    }
    free(list);
    if (!N->nbox) { snprintf(why, wn, "no .nup files in %s", path); *err = NUP_NO_GAME; nup_close(N); return NULL; }
    for (const uint64_t *t = titles; *t && N->base < 0; t++) {
        int b = pkg_find(N, K_BASE, *t);
        if (b >= 0 && N->pk[b].exefs != NO_DIR) N->base = b, N->title = *t;
    }
    if (N->base < 0) {
        bool part = false;
        for (const uint64_t *t = titles; *t; t++)
            for (int i = 0; i < N->npk; i++)
                part |= (N->pk[i].kind == K_UPDATE && is_update_of(N->pk[i].title, *t)) || (N->pk[i].kind == K_ADDON && is_addon_of(N->pk[i].title, *t));
        *err = part ? NUP_ONLY_UPDATE : NUP_NO_GAME;
        snprintf(why, wn, part ? "an update or add-on content of the game, but not its base game" : "no base game of this game in them");
        nup_close(N);
        return NULL;
    }
    // updates, newest first (one per version); the first add-on content with a RomFS
    for (int i = 0; i < N->npk; i++) {
        const Pkg *q = &N->pk[i];
        if (q->kind == K_UPDATE && is_update_of(q->title, N->title) && N->nupd < 16) {
            bool dup = false;
            for (int k = 0; k < N->nupd; k++) dup |= N->pk[N->upd[k]].version == q->version;
            if (!dup) N->upd[N->nupd++] = i;
        }
        if (q->kind == K_ADDON && is_addon_of(q->title, N->title) && q->romfs != NO_DIR && N->dlc < 0) N->dlc = i;
    }
    for (int i = 1; i < N->nupd; i++)
        for (int k = i; k > 0 && N->pk[N->upd[k]].version > N->pk[N->upd[k - 1]].version; k--) {
            int x = N->upd[k];
            N->upd[k] = N->upd[k - 1], N->upd[k - 1] = x;
        }
    N->buf = malloc(BUF), N->zbuf = malloc(BUF), N->zs = ZSTD_createDStream();
    if (!N->buf || !N->zbuf || !N->zs) { snprintf(why, wn, "out of memory"); nup_close(N); return NULL; }
    ZSTD_DCtx_setParameter(N->zs, ZSTD_d_windowLogMax, 30);  // (the format's frames: one per file, any window)
    LOG("[nup] base game %016llx v%u, %d update%s, add-on content: %s - plain files, no keys needed\n", (unsigned long long)N->title,
        N->pk[N->base].version, N->nupd, N->nupd == 1 ? "" : "s", N->dlc >= 0 ? "yes" : "none");
    *err = NUP_OK;
    return N;
}

void nup_close(Nup *N) {
    if (!N) return;
    for (int i = 0; i < N->nbox; i++) box_close(&N->box[i]);
    if (N->zs) ZSTD_freeDStream(N->zs);
    free(N->pk), free(N->buf), free(N->zbuf), free(N);
}

uint64_t nup_title(const Nup *N) { return N->title; }
int nup_update_count(const Nup *N) { return N->nupd; }
uint32_t nup_update_version(const Nup *N, int upd) { return upd > 0 && upd <= N->nupd ? N->pk[N->upd[upd - 1]].version : 0; }
int nup_damaged(const Nup *N, const char **file) {
    if (file) *file = N->damaged_file;
    return N->damaged;
}
static const Pkg *program(const Nup *N, int upd) { return &N->pk[upd > 0 && upd <= N->nupd ? N->upd[upd - 1] : N->base]; }

// ------------------------------------------------------------------ the files
// A file's content, written to out as it is read (and unpacked), hashed on the way and checked against its SHA-256.
// side: who it belongs to (nup_damaged).
static bool put_file(Nup *N, int box, uint64_t fi, const char *name, int side, FILE *out, uint64_t *done, uint64_t total,
                     void (*progress)(uint64_t, uint64_t), char *why, size_t wn) {
    Box *b = &N->box[box];
    const uint8_t *r = file_rec(b, fi);
    uint64_t size = u64(r + 8), eoff = u64(r + 0x10), esz = u64(r + 0x18), got = 0;
    NxSha256 sc;
    nx_sha256_init(&sc);
    bool damaged = false;
    #define WR(p, n) do { if (fwrite(p, 1, n, out) != (n)) { snprintf(why, wn, "write failed (disk full?)"); return false; } \
        nx_sha256_update(&sc, p, n), got += (n), *done += (n); if (progress) progress(*done, total); } while (0)
    if (size && r[0x40] == 0) {
        for (uint64_t left = esz, at = eoff; left;) {
            size_t k = left < BUF ? (size_t)left : BUF;
            if (!rd(b->f, at, N->buf, k)) { snprintf(why, wn, "%s: can't read %s", b->path, name); return false; }
            WR(N->buf, k);
            left -= k, at += k;
        }
    } else if (size) {
        ZSTD_DCtx_reset(N->zs, ZSTD_reset_session_only);
        size_t ret = 1;
        for (uint64_t left = esz, at = eoff; left && !damaged;) {
            size_t k = left < BUF ? (size_t)left : BUF;
            if (!rd(b->f, at, N->buf, k)) { snprintf(why, wn, "%s: can't read %s", b->path, name); return false; }
            left -= k, at += k;
            ZSTD_inBuffer in = {N->buf, k, 0};
            while (in.pos < in.size && !damaged) {
                ZSTD_outBuffer o = {N->zbuf, BUF, 0};
                ret = ZSTD_decompressStream(N->zs, &o, &in);
                if (ZSTD_isError(ret) || got + o.pos > size) { damaged = true; break; }
                if (o.pos) WR(N->zbuf, o.pos);
                if (ret == 0 && (in.pos < in.size || left)) damaged = true;  // (data after the frame)
            }
        }
        while (!damaged && ret != 0) {  // (what's still in the decoder)
            ZSTD_inBuffer in = {N->buf, 0, 0};
            ZSTD_outBuffer o = {N->zbuf, BUF, 0};
            ret = ZSTD_decompressStream(N->zs, &o, &in);
            if (ZSTD_isError(ret) || !o.pos || got + o.pos > size) { damaged = true; break; }  // (no output: cut short)
            WR(N->zbuf, o.pos);
        }
    }
    #undef WR
    uint8_t dg[32];
    nx_sha256_final(&sc, dg);
    if (damaged || got != size || memcmp(dg, r + 0x20, 32)) {
        N->damaged = side;
        snprintf(N->damaged_file, sizeof N->damaged_file, "%s", base_name(b->path));
        snprintf(why, wn, "%s: %s is damaged or altered (%s)", b->path, name,
                 damaged || got != size ? "its compressed data doesn't unpack to its size" : "its content doesn't match its SHA-256");
        LOG("[nup] %s\n", why);
        return false;
    }
    return true;
}

// A name usable as one path part (SPEC §6.1: names are labels, never paths)
static bool safe_name(const uint8_t *n, uint32_t len) {
    if (!len || len > 255 || (len == 1 && n[0] == '.') || (len == 2 && n[0] == '.' && n[1] == '.')) return false;
    for (uint32_t i = 0; i < len; i++)
        if (n[i] == '/' || n[i] == '\\' || n[i] == 0 || n[i] == ':') return false;
    return true;
}

// Every file under directory d of box: its path (from d, '/' between names) and record
typedef struct { char *path; int box, side, prio; uint64_t fi; uint64_t size; } Ent;
typedef struct { Ent *e; int n, cap; } Ents;
static bool walk(const Box *b, int box, uint32_t d, const char *prefix, int depth, int side, int prio, Ents *L, uint64_t *visits,
                 char *why, size_t wn) {
    if (depth > 64 || ++*visits > 4 * (b->ndir + b->nfile) + 16) BAD("%s: its directory tree loops", b->path);
    const uint8_t *r = dir_rec(b, d);
    uint64_t first = u32(r + 8), cnt = u32(r + 12);
    for (uint64_t s = first; s < first + cnt; s++) {
        uint32_t id = slot(b, s);
        bool dir = id < b->ndir;
        const uint8_t *nr = dir ? dir_rec(b, id) : file_rec(b, id - b->ndir), *nm;
        uint32_t nl;
        name_ref(b, nr, &nm, &nl);
        if (!safe_name(nm, nl)) BAD("%s: a name that isn't a file name (\"%.*s\")", b->path, (int)(nl < 64 ? nl : 64), (const char *)nm);
        size_t pl = strlen(prefix);
        char *p = malloc(pl + nl + 2);
        if (!p) BAD("out of memory");
        snprintf(p, pl + nl + 2, "%s%s%.*s", prefix, pl ? "/" : "", (int)nl, (const char *)nm);
        if (dir) {
            bool ok = walk(b, box, id, p, depth + 1, side, prio, L, visits, why, wn);
            free(p);
            if (!ok) return false;
            continue;
        }
        if (L->n == L->cap) L->e = realloc(L->e, sizeof *L->e * (size_t)(L->cap = L->cap ? 2 * L->cap : 1024));
        L->e[L->n++] = (Ent){p, box, side, prio, id - b->ndir, u64(nr + 8)};
    }
    return true;
}
static bool collect(const Nup *N, const Pkg *q, uint32_t d, int side, int prio, Ents *L, char *why, size_t wn) {
    uint64_t visits = 0;
    return walk(&N->box[q->box], q->box, d, "", 0, side, prio, L, &visits, why, wn);
}
static void ents_free(Ents *L) {
    for (int i = 0; i < L->n; i++) free(L->e[i].path);
    free(L->e);
    memset(L, 0, sizeof *L);
}

bool nup_write_exefs(Nup *N, int upd, const char *dir, char *why, size_t wn) {
    const Pkg *q = program(N, upd);
    int side = q == &N->pk[N->base] ? 1 : 2;
    if (q->exefs == NO_DIR) q = &N->pk[N->base], side = 1;  // (an update without program files: the base game's)
    if (q->exefs == NO_DIR) BAD("the base game has no exefs");
    Ents L = {0};
    if (!collect(N, q, q->exefs, side, 0, &L, why, wn)) { ents_free(&L); return false; }
    mkdir(dir, 0755);
    bool ok = true;
    for (int i = 0; ok && i < L.n; i++) {
        if (strchr(L.e[i].path, '/')) continue;  // (exefs is flat: main, main.npdm, rtld, sdk, subsdk*)
        char p[1400];
        snprintf(p, sizeof p, "%s/%s", dir, L.e[i].path);
        FILE *o = fopen(p, "wb");
        if (!o) { snprintf(why, wn, "can't write %s", p), ok = false; break; }
        uint64_t done = 0;
        ok = put_file(N, L.e[i].box, L.e[i].fi, L.e[i].path, side, o, &done, 0, NULL, why, wn);
        if (fclose(o) != 0 && ok) snprintf(why, wn, "write failed (disk full?)"), ok = false;
    }
    ents_free(&L);
    return ok;
}

typedef struct { Nup *N; Ents *L; } WCtx;
static bool write_ent(void *ctx, int i, FILE *out, uint64_t *done, uint64_t total, void (*progress)(uint64_t, uint64_t), char *why,
                      size_t wn) {
    WCtx *c = ctx;
    const Ent *e = &c->L->e[i];
    return put_file(c->N, e->box, e->fi, e->path, e->side, out, done, total, progress, why, wn);
}
static int by_path_prio(const void *a, const void *b) {
    const Ent *x = a, *y = b;
    int c = strcmp(x->path, y->path);
    return c ? c : y->prio - x->prio;  // (the update's first)
}

// The RomFS image of these entries (laid over by path: the higher prio wins)
static bool write_image(Nup *N, Ents *L, const char *out, void (*progress)(uint64_t, uint64_t), char *why, size_t wn) {
    if (!L->n) BAD("no RomFS files");
    qsort(L->e, (size_t)L->n, sizeof *L->e, by_path_prio);
    int k = 0, over = 0;
    for (int i = 0; i < L->n; i++) {
        if (k && !strcmp(L->e[k - 1].path, L->e[i].path)) { over += L->e[i].prio != L->e[k - 1].prio; free(L->e[i].path); continue; }
        L->e[k++] = L->e[i];
    }
    L->n = k;
    const char **paths = malloc(sizeof *paths * (size_t)k);
    uint64_t *sizes = malloc(sizeof *sizes * (size_t)k);
    if (!paths || !sizes) { free(paths), free(sizes); BAD("out of memory"); }
    int from_upd = 0;
    for (int i = 0; i < k; i++) paths[i] = L->e[i].path, sizes[i] = L->e[i].size, from_upd += L->e[i].prio > 0;
    LOG("[nup] RomFS image %s: %d files (%d from the update, %d of them over the base game's)\n", out, k, from_upd, over);
    WCtx c = {N, L};
    bool ok = romfs_build_list(paths, sizes, k, write_ent, &c, out, progress, why, wn);
    free(paths), free(sizes);
    return ok;
}

bool nup_write_romfs(Nup *N, int upd, const char *out, void (*progress)(uint64_t, uint64_t), char *why, size_t wn) {
    N->damaged = 0, N->damaged_file[0] = 0;
    const Pkg *b = &N->pk[N->base], *u = upd > 0 && upd <= N->nupd ? &N->pk[N->upd[upd - 1]] : NULL;
    Ents L = {0};
    bool ok = true;
    if (b->romfs != NO_DIR) ok = collect(N, b, b->romfs, 1, 0, &L, why, wn);
    if (ok && u && u->romfs != NO_DIR) ok = collect(N, u, u->romfs, 2, 1, &L, why, wn);
    if (ok) ok = write_image(N, &L, out, progress, why, wn);
    if (!ok) remove(out);
    ents_free(&L);
    return ok;
}

bool nup_write_dlc(Nup *N, const char *out, char *why, size_t wn) {
    N->damaged = 0, N->damaged_file[0] = 0;
    if (N->dlc < 0) BAD("no add-on content");
    const Pkg *q = &N->pk[N->dlc];
    Ents L = {0};
    bool ok = collect(N, q, q->romfs, 3, 0, &L, why, wn) && write_image(N, &L, out, NULL, why, wn);
    if (ok) LOG("[nup] add-on content %016llx written\n", (unsigned long long)q->title);
    if (!ok) remove(out);
    ents_free(&L);
    return ok;
}
