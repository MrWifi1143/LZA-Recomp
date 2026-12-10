// .nup packages (nup.h), read as SPEC.md of https://github.com/a55uka/nup lays them out: a 0x80-byte superblock, the
// table of contents (its SHA-256 in the superblock, checked before anything in it is used: packages, directories,
// files, the children array and the string pool) and the files' extents, each raw or one zstd frame. Every offset,
// size and name is bounds-checked; names are labels, never used as paths as they are ("/", "\", ":", "." and ".."
// refused). Each file is checked against its own SHA-256 as it's written.
// The base game's exefs/ and romfs/ trees are laid over by the update's (the newer file wins at each path), as the
// update's NCAs replace the base game's on a Switch; the add-on content's romfs/ is the DLC.
#include "nup.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "nxpkg.h"  // (SHA-256)
#include "platform.h"  // (Windows: POSIX mkdir)
#include "romfs_build.h"

// zstd's single-file decoder (third_party/zstd, zstd 1.5.7, BSD): the files of a .nup are zstd frames by default
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif
#include "zstd/zstddeclib.c"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#ifdef _WIN32
#define xseek(f, o) _fseeki64(f, (long long)(o), SEEK_SET)
#define xsize(f) (_fseeki64(f, 0, SEEK_END), (uint64_t)_ftelli64(f))
#else
#define xseek(f, o) fseeko(f, (off_t)(o), SEEK_SET)
#define xsize(f) (fseeko(f, 0, SEEK_END), (uint64_t)ftello(f))
#endif

#define NONE 0xFFFFFFFFu
#define MAX_FILES 8
#define KIND_BASE 0
#define KIND_UPDATE 1
#define KIND_ADDON 2

typedef struct {
    char path[1024];
    const char *name;  // (its file name, in path)
    FILE *f;
    uint64_t size, blob;
    uint8_t *toc;
    uint64_t toc_size, ndirs, nfiles, nchild, pkgs, dirs, files, children, pool, pool_size;
    uint32_t npkg;
} NupFile;
typedef struct { int nf; uint64_t title; uint32_t version, exefs, romfs; } Pkg;
struct Nup {
    NupFile f[MAX_FILES];
    int nf;
    Pkg base, upd[16], dlc[16];
    bool has_base;
    int nupd, ndlc, damaged;
    const char *damaged_file;
};

static uint16_t u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

// ------------------------------------------------------------------ finding them
static char g_more[4][1024];
static int g_nmore;
void nup_add_path(const char *path) {
    if (path && *path && g_nmore < 4) {
        snprintf(g_more[g_nmore], sizeof g_more[0], "%s", path);
        for (char *c = g_more[g_nmore]; *c; c++) if (*c == '\\') *c = '/';
        g_nmore++;
    }
}

static bool is_nup_name(const char *n) {
    size_t len = strlen(n);
    return len > 4 && n[len - 4] == '.' && tolower((unsigned char)n[len - 3]) == 'n' &&
           tolower((unsigned char)n[len - 2]) == 'u' && tolower((unsigned char)n[len - 1]) == 'p';
}

// the .nup files in path (the file itself, or a folder a few levels deep), added to list (unless there already)
static void find(const char *path, int depth, char list[][1024], int *n) {
    struct stat st;
    if (*n >= MAX_FILES || depth > 4 || stat(path, &st) != 0) return;
    if (S_ISREG(st.st_mode)) {
        if (!is_nup_name(path)) return;
        for (int i = 0; i < *n; i++) if (!strcmp(list[i], path)) return;
        snprintf(list[(*n)++], 1024, "%s", path);
        return;
    }
    if (!S_ISDIR(st.st_mode)) return;
    DIR *d = opendir(path);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        char p[1100];
        snprintf(p, sizeof p, "%s/%s", path, e->d_name);
        find(p, depth + 1, list, n);
    }
    closedir(d);
}
static int find_all(const char *path, char list[][1024]) {
    int n = 0;
    if (path && *path) find(path, 0, list, &n);
    for (int i = 0; i < g_nmore; i++) find(g_more[i], 0, list, &n);
    return n;
}

static bool open_file(NupFile *n, const char *path, char *why, size_t wn);
bool nup_any(const char *path, const uint64_t *titles) {
    char list[MAX_FILES][1024];
    int n = 0;
    struct stat st;
    if (path && *path) find(path, 0, list, &n);
    if (!n) return false;
    if (!stat(path, &st) && S_ISREG(st.st_mode)) return true;  // (the .nup picked itself: another game's gets its own message)
    for (int i = 0; i < n; i++) {  // (in a folder: only one holding the game, so another game's beside .nsp / .xci files is passed by)
        NupFile f = {0};
        char why[256];
        bool hit = !open_file(&f, list[i], why, sizeof why);  // (one that can't be read: read anyway, its message said)
        for (uint32_t k = 0; !hit && k < f.npkg; k++) {
            const uint8_t *r = f.toc + f.pkgs + 0x40 * k;
            for (int w = 0; (r[0x18] == KIND_BASE || r[0x18] == KIND_UPDATE) && titles && titles[w] && !hit; w++)
                hit = (u64(r) & ~0x800ull) == titles[w];
        }
        if (f.f) fclose(f.f);
        free(f.toc);
        if (hit) return true;
    }
    return false;
}

// ------------------------------------------------------------------ reading one
static bool open_file(NupFile *n, const char *path, char *why, size_t wn) {
    #define BAD(...) do { snprintf(why, wn, __VA_ARGS__); return false; } while (0)
    snprintf(n->path, sizeof n->path, "%s", path);
    const char *sl = strrchr(n->path, '/');
    n->name = sl ? sl + 1 : n->path;
    if (!(n->f = fopen(path, "rb"))) BAD("%s: can't open it", n->name);
    uint8_t sb[0x80];
    if (fread(sb, 1, sizeof sb, n->f) != sizeof sb || memcmp(sb, "NUP\x01", 4)) BAD("%s: not a .nup (version 1)", n->name);
    uint64_t hs = u16(sb + 4), toc_off = u64(sb + 8);
    n->toc_size = u64(sb + 0x10), n->blob = u64(sb + 0x38), n->npkg = u32(sb + 0x48), n->size = xsize(n->f);
    if (hs < 0x80 || toc_off != hs || n->blob % 16 || n->toc_size < 0x30 || n->toc_size > (1ull << 30) ||
        n->toc_size > n->size || toc_off > n->size - n->toc_size || toc_off + n->toc_size > n->blob || n->blob > n->size ||
        u64(sb + 0x40) != n->size || u32(sb + 0x4C) != 0 || n->npkg < 1)
        BAD("%s: its header doesn't fit the file (cut off, or not a .nup)", n->name);
    if (!(n->toc = malloc(n->toc_size)) || xseek(n->f, toc_off) || fread(n->toc, 1, n->toc_size, n->f) != n->toc_size)
        BAD("%s: can't read its table of contents", n->name);
    NxSha *h = nxpkg_sha_new();
    if (!h) BAD("out of memory");
    uint8_t sum[32];
    nxpkg_sha_update(h, n->toc, n->toc_size);
    nxpkg_sha_final(h, sum);
    if (memcmp(sum, sb + 0x18, 32)) BAD("%s: its table of contents is damaged (SHA-256)", n->name);
    const uint8_t *t = n->toc;
    if (memcmp(t, "TOC\x01", 4) || u32(t + 4) != n->npkg) BAD("%s: its table of contents isn't one", n->name);
    n->ndirs = u64(t + 8), n->nfiles = u64(t + 0x10), n->pool = u64(t + 0x18), n->pool_size = u64(t + 0x20);
    if (n->ndirs > n->toc_size || n->nfiles > n->toc_size || n->pool > n->toc_size || n->pool_size > n->toc_size - n->pool)
        BAD("%s: table sizes out of range", n->name);
    n->pkgs = 0x30, n->dirs = n->pkgs + 0x40ull * n->npkg, n->files = n->dirs + 0x18 * n->ndirs, n->children = n->files + 0x50 * n->nfiles;
    if (n->children > n->toc_size) BAD("%s: tables out of range", n->name);
    n->nchild = (n->toc_size - n->children) / 4;
    for (uint64_t i = 0; i < n->ndirs; i++) {
        const uint8_t *d = t + n->dirs + 0x18 * i;
        if (u32(d + 8) > n->nchild || u32(d + 12) > n->nchild - u32(d + 8) || u32(d) > n->pool_size || u32(d + 4) > n->pool_size - u32(d))
            BAD("%s: directory %llu out of range", n->name, (unsigned long long)i);
    }
    for (uint64_t i = 0; i < n->nfiles; i++) {
        const uint8_t *f = t + n->files + 0x50 * i;
        uint64_t size = u64(f + 8), off = u64(f + 0x10), esz = u64(f + 0x18);
        if (u32(f) > n->pool_size || u32(f + 4) > n->pool_size - u32(f) || f[0x40] > 1 ||
            (esz && (off < n->blob || esz > n->size || off > n->size - esz)) || (f[0x40] == 0 && esz != size))
            BAD("%s: file %llu out of range (or packed in a way not read here)", n->name, (unsigned long long)i);
    }
    for (uint32_t i = 0; i < n->npkg; i++) {
        const uint8_t *p = t + n->pkgs + 0x40 * i;
        if (p[0x18] >= 5) BAD("%s: package %u of an unknown kind", n->name, i);
        for (int k = 0; k < 3; k++)
            if (u32(p + 8 + 4 * k) != NONE && u32(p + 8 + 4 * k) >= n->ndirs) BAD("%s: package %u out of range", n->name, i);
    }
    return true;
    #undef BAD
}

// ------------------------------------------------------------------ the packages in them
static int by_version_desc(const void *a, const void *b) {
    uint32_t x = ((const Pkg *)a)->version, y = ((const Pkg *)b)->version;
    return x < y ? 1 : x > y ? -1 : 0;
}
static int by_title(const void *a, const void *b) {
    uint64_t x = ((const Pkg *)a)->title, y = ((const Pkg *)b)->title;
    return x < y ? -1 : x > y ? 1 : 0;
}

Nup *nup_open(const char *path, const uint64_t *titles, char *why, size_t wn) {
    char list[MAX_FILES][1024];
    int nl = find_all(path, list);
    if (!nl) { snprintf(why, wn, "no .nup there"); return NULL; }
    Nup *p = calloc(1, sizeof *p);
    if (!p) { snprintf(why, wn, "out of memory"); return NULL; }
    for (int i = 0; i < nl; i++, p->nf++)
        if (!open_file(&p->f[p->nf], list[i], why, wn)) { p->nf++; nup_close(p); return NULL; }
    // the base game: the first of the wanted titles found, else the first; updates and add-on content for its title
    Pkg all[64];
    int kinds[64], na = 0;
    for (int i = 0; i < p->nf; i++)
        for (uint32_t k = 0; k < p->f[i].npkg && na < 64; k++, na++) {
            const uint8_t *r = p->f[i].toc + p->f[i].pkgs + 0x40 * k;
            all[na] = (Pkg){i, u64(r), u32(r + 0x14), u32(r + 0x0C), u32(r + 0x10)};
            kinds[na] = r[0x18];
        }
    uint64_t prog = 0;
    for (int w = 0; titles && titles[w] && !prog; w++)
        for (int i = 0; i < na && !prog; i++)
            if ((kinds[i] == KIND_BASE || kinds[i] == KIND_UPDATE) && (all[i].title & ~0x800ull) == titles[w]) prog = titles[w];
    for (int i = 0; i < na && !prog; i++)
        if (kinds[i] == KIND_BASE || kinds[i] == KIND_UPDATE) prog = all[i].title & ~0x800ull;
    for (int i = 0; i < na; i++) {
        uint64_t t = all[i].title;
        if (kinds[i] == KIND_BASE && t == prog && !p->has_base) p->base = all[i], p->has_base = true;
        else if (kinds[i] == KIND_UPDATE && (t & ~0x800ull) == prog && p->nupd < 16) {
            bool dup = false;  // (one per version: the first found)
            for (int k = 0; k < p->nupd; k++) dup |= p->upd[k].version == all[i].version;
            if (!dup) p->upd[p->nupd++] = all[i];
        } else if (kinds[i] == KIND_ADDON && all[i].romfs != NONE && p->ndlc < 16 && prog &&
                   (t & ~0xFFFull) == (prog & ~0xFFFull) + 0x1000)
            p->dlc[p->ndlc++] = all[i];
    }
    if (!prog) {  // (add-on content alone: no program to say whose it is - each add-on's own)
        for (int i = 0; i < na && p->ndlc < 16; i++)
            if (kinds[i] == KIND_ADDON && all[i].romfs != NONE) p->dlc[p->ndlc++] = all[i];
    }
    qsort(p->upd, p->nupd, sizeof *p->upd, by_version_desc);
    qsort(p->dlc, p->ndlc, sizeof *p->dlc, by_title);
    if (!p->has_base && !p->nupd && !p->ndlc) {
        snprintf(why, wn, "no game, update or add-on content in the .nup");
        nup_close(p);
        return NULL;
    }
    return p;
}

void nup_close(Nup *p) {
    if (!p) return;
    for (int i = 0; i < p->nf; i++) {
        if (p->f[i].f) fclose(p->f[i].f);
        free(p->f[i].toc);
    }
    free(p);
}

bool nup_has_base(const Nup *p) { return p->has_base; }
int nup_update_count(const Nup *p) { return p->nupd; }
uint32_t nup_update_version(const Nup *p, int upd) {
    return upd >= 1 && upd <= p->nupd ? p->upd[upd - 1].version : p->has_base ? p->base.version : 0;
}
bool nup_has_dlc(const Nup *p) { return p->ndlc > 0; }
int nup_damaged(const Nup *p, const char **file) {
    if (file) *file = p->damaged_file ? p->damaged_file : "";
    return p->damaged;
}

// ------------------------------------------------------------------ trees
typedef struct { int nf, kind; uint64_t fi; } Src;
typedef struct { char *path; uint64_t size; Src src; int layer; } Ent;
typedef struct { Ent *e; int n, cap; } List;

static bool name_ok(const char *s, uint32_t len) {
    if (!len || len > 255 || (len == 1 && s[0] == '.') || (len == 2 && s[0] == '.' && s[1] == '.')) return false;
    for (uint32_t i = 0; i < len; i++)
        if (s[i] == '/' || s[i] == '\\' || s[i] == ':' || !s[i]) return false;
    return true;
}

// the files under directory dir of file nf, as paths below it ("arc/data.trpfs")
static void collect(const Nup *p, int nf, uint32_t dir, const char *prefix, int kind, int layer, int depth, List *l) {
    const NupFile *n = &p->f[nf];
    if (depth > 32 || dir >= n->ndirs) return;
    const uint8_t *d = n->toc + n->dirs + 0x18 * (uint64_t)dir;
    for (uint32_t s = u32(d + 8), end = s + u32(d + 12); s < end; s++) {
        uint64_t id = u32(n->toc + n->children + 4ull * s);
        bool is_dir = id < n->ndirs;
        if (!is_dir && id - n->ndirs >= n->nfiles) continue;
        const uint8_t *r = is_dir ? n->toc + n->dirs + 0x18 * id : n->toc + n->files + 0x50 * (id - n->ndirs);
        const char *name = (const char *)n->toc + n->pool + u32(r);
        uint32_t len = u32(r + 4);
        if (!name_ok(name, len)) continue;
        size_t pl = strlen(prefix) + len + 2;
        char *path = malloc(pl);
        if (!path) continue;
        snprintf(path, pl, "%s%s%.*s", prefix, *prefix ? "/" : "", (int)len, name);
        if (is_dir) {
            collect(p, nf, (uint32_t)id, path, kind, layer, depth + 1, l);
            free(path);
            continue;
        }
        if (l->n == l->cap) {
            Ent *e = realloc(l->e, sizeof *l->e * (l->cap = l->cap ? l->cap * 2 : 256));
            if (!e) { free(path); continue; }
            l->e = e;
        }
        l->e[l->n++] = (Ent){path, u64(r + 8), {nf, kind, id - n->ndirs}, layer};
    }
}
static int by_path_layer(const void *a, const void *b) {
    const Ent *x = a, *y = b;
    int c = strcmp(x->path, y->path);
    return c ? c : x->layer - y->layer;
}
// the update's files over the base game's: one per path, the later layer's
static void overlay(List *l) {
    qsort(l->e, l->n, sizeof *l->e, by_path_layer);
    int k = 0;
    for (int i = 0; i < l->n; i++) {
        if (i + 1 < l->n && !strcmp(l->e[i].path, l->e[i + 1].path)) { free(l->e[i].path); continue; }
        l->e[k++] = l->e[i];
    }
    l->n = k;
}
static void list_free(List *l) {
    for (int i = 0; i < l->n; i++) free(l->e[i].path);
    free(l->e);
}
// exefs (which 0) or romfs (1) of the base game with update upd's laid over it
static void program_tree(const Nup *p, int upd, int which, List *l) {
    if (p->has_base) {
        uint32_t d = which ? p->base.romfs : p->base.exefs;
        if (d != NONE) collect(p, p->base.nf, d, "", 1, 0, 0, l);
    }
    if (upd >= 1 && upd <= p->nupd) {
        const Pkg *u = &p->upd[upd - 1];
        uint32_t d = which ? u->romfs : u->exefs;
        if (d != NONE) collect(p, u->nf, d, "", 2, 1, 0, l);
    }
    overlay(l);
}

// ------------------------------------------------------------------ writing a file out (checked against its SHA-256)
#define CHUNK (4u << 20)
static bool write_src(void *ctx, const void *src, FILE *out, uint64_t *done, uint64_t total, void (*progress)(uint64_t, uint64_t)) {
    Nup *p = ctx;
    const Src *s = src;
    NupFile *n = &p->f[s->nf];
    const uint8_t *r = n->toc + n->files + 0x50 * s->fi;
    uint64_t size = u64(r + 8), off = u64(r + 0x10), left = u64(r + 0x18), got = 0;
    bool zstd = r[0x40] == 1, ok = false;
    uint8_t *in = malloc(CHUNK), *ob = zstd ? malloc(CHUNK) : NULL, sum[32];
    NxSha *h = nxpkg_sha_new();
    ZSTD_DCtx *z = zstd ? ZSTD_createDCtx() : NULL;
    if (!in || !h || (zstd && (!ob || !z))) goto out;
    if (left && xseek(n->f, off)) goto out;
    ZSTD_inBuffer ib = {in, 0, 0};
    for (;;) {
        if (ib.pos == ib.size && left) {
            size_t want = left < CHUNK ? (size_t)left : CHUNK;
            if (fread(in, 1, want, n->f) != want) goto out;
            ib.size = want, ib.pos = 0, left -= want;
        }
        const uint8_t *data = in;
        size_t dn;
        size_t ret = 0;
        if (zstd) {
            ZSTD_outBuffer o = {ob, CHUNK, 0};
            ret = ZSTD_decompressStream(z, &o, &ib);
            if (ZSTD_isError(ret)) goto out;
            data = ob, dn = o.pos;
            if (ret && !dn && ib.pos == ib.size && !left) goto out;  // (cut off: the frame wants more than there is)
        } else {
            dn = ib.size - ib.pos, ib.pos = ib.size;
        }
        if (dn > size - got || fwrite(data, 1, dn, out) != dn) goto out;
        nxpkg_sha_update(h, data, dn);
        got += dn, *done += dn;
        if (progress && dn) progress(*done, total);
        if (zstd ? ret == 0 : !left) break;
    }
    ok = got == size && !left && ib.pos == ib.size;
out:
    free(in), free(ob);
    if (z) ZSTD_freeDCtx(z);
    if (h) {
        nxpkg_sha_final(h, sum);
        if (ok && memcmp(sum, r + 0x20, 32)) {
            ok = false;
            p->damaged = s->kind, p->damaged_file = n->name;
        }
    }
    return ok;
}

static void mkdirs_for(char *path) {  // (the folders above a file to write)
    for (char *c = path + 1; *c; c++)
        if (*c == '/') *c = 0, mkdir(path, 0755), *c = '/';
}

bool nup_write_exefs(Nup *p, int upd, const char *dir, char *why, size_t wn) {
    List l = {0};
    program_tree(p, upd, 0, &l);
    bool ok = l.n > 0;
    if (!ok) snprintf(why, wn, "no exefs in the .nup");
    mkdir(dir, 0755);
    uint64_t done = 0;
    for (int i = 0; ok && i < l.n; i++) {
        char path[1300];
        snprintf(path, sizeof path, "%s/%s", dir, l.e[i].path);
        mkdirs_for(path);
        FILE *f = fopen(path, "wb");
        ok = f && write_src(p, &l.e[i].src, f, &done, 0, NULL);
        if (f && fclose(f)) ok = false;
        if (!ok) snprintf(why, wn, "exefs/%s: %s", l.e[i].path, p->damaged ? "damaged or altered (SHA-256)" : "can't read or write it");
    }
    list_free(&l);
    return ok;
}

static bool write_image(Nup *p, List *l, const char *out, void (*progress)(uint64_t, uint64_t), char *why, size_t wn) {
    const char **paths = malloc(sizeof *paths * (l->n + 1));
    uint64_t *sizes = malloc(sizeof *sizes * (l->n + 1));
    const void **srcs = malloc(sizeof *srcs * (l->n + 1));
    bool ok = paths && sizes && srcs;
    for (int i = 0; ok && i < l->n; i++) paths[i] = l->e[i].path, sizes[i] = l->e[i].size, srcs[i] = &l->e[i].src;
    if (ok) ok = romfs_build_list(l->n, paths, sizes, srcs, write_src, p, out, progress, why, wn);
    if (!ok && p->damaged) {
        size_t k = strlen(why);
        snprintf(why + k, wn - k, " (damaged or altered: its SHA-256 doesn't match)");
    }
    free(paths), free(sizes), free(srcs);
    return ok;
}

bool nup_write_romfs(Nup *p, int upd, const char *out, void (*progress)(uint64_t, uint64_t), char *why, size_t wn) {
    List l = {0};
    program_tree(p, upd, 1, &l);
    bool ok = l.n > 0 ? write_image(p, &l, out, progress, why, wn) : (snprintf(why, wn, "no romfs in the .nup"), false);
    list_free(&l);
    return ok;
}

bool nup_write_dlc(Nup *p, const char *out, char *why, size_t wn) {
    if (!p->ndlc) { snprintf(why, wn, "no add-on content in the .nup"); return false; }
    List l = {0};
    collect(p, p->dlc[0].nf, p->dlc[0].romfs, "", 3, 0, 0, &l);
    overlay(&l);
    bool ok = l.n > 0 ? write_image(p, &l, out, NULL, why, wn) : (snprintf(why, wn, "the add-on content's romfs is empty"), false);
    list_free(&l);
    return ok;
}
