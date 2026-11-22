// Game files from a .nup (runtime/nup.c): NUP, the open container format for unencrypted Switch game dumps
// (github.com/a55uka/nup, SPEC.md v1, MIT): one file holding the base game, its updates and add-on content as plain
// file trees (exefs/, romfs/), each file stored as is or zstd-compressed with its SHA-256. No keys are needed. The same
// files as from the .nsp / .xci (runtime/nxpkg.h) are written out: the program's exefs files, the RomFS image (the
// base game's RomFS files with the update's laid over them by path, built by romfs_build_list) and the add-on
// content's RomFS image. Never made here: the player brings the .nup (made with the format's own tools).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NUP_OK,
    NUP_NO_GAME,      // .nup files found, but no base game of a wanted title in them
    NUP_ONLY_UPDATE,  // a wanted title's update (or add-on content) without its base game
    NUP_BAD,          // not a NUP v1 container this reads (damaged, cut short, a newer format version...)
    NUP_READ_ERROR,   // unreadable, out of memory, or the output couldn't be written
};

typedef struct Nup Nup;

// True when `path` is a .nup or a folder holding one (searched a few levels deep).
bool nup_any(const char *path);
// More .nup files read along with `path` (runtime/main.c: the --game paths after the first - a split container's
// update or add-on file, say).
void nup_add_path(const char *path);
// Opens every .nup in `path` (a file, or a folder searched a few levels deep) and the nup_add_path ones, each checked
// as the format says (its table of contents against its SHA-256, every offset against the file), and picks the base
// game of the first wanted title found (titles: base program ids, best first, 0-terminated). NULL = failed: *err
// (NUP_*) and why (for the log).
Nup *nup_open(const char *path, const uint64_t *titles, int *err, char *why, size_t why_size);
void nup_close(Nup *n);
uint64_t nup_title(const Nup *n);
// Updates found for it, newest first (index 1..count; 0 = the base game alone), and their versions (v65536 = 1.0.1...).
int nup_update_count(const Nup *n);
uint32_t nup_update_version(const Nup *n, int upd);
// Writes the program's exefs files (update upd's, 0 = the base game's) into the folder dir (created).
bool nup_write_exefs(Nup *n, int upd, const char *dir, char *why, size_t why_size);
// Writes the RomFS image (the base game's files, update upd's laid over them) to the file out. progress may be NULL.
bool nup_write_romfs(Nup *n, int upd, const char *out, void (*progress)(uint64_t done, uint64_t total), char *why,
                     size_t why_size);
// Writes the add-on content's RomFS image (the first found for the title) to out; false = none found or failed.
bool nup_write_dlc(Nup *n, const char *out, char *why, size_t why_size);
// After a write failed: the file read whose content didn't match its SHA-256 (damaged or altered) - 1 the base game's,
// 2 an update's, 3 the add-on content's, 0 none (another failure) - and the .nup it is in (its file name).
int nup_damaged(const Nup *n, const char **nup_file);

#ifdef __cplusplus
}
#endif
