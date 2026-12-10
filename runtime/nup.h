// Game files from a .nup package (runtime/nup.c): the NX package format (https://github.com/a55uka/nup, SPEC.md), one
// unencrypted file that can hold the base game with its updates and add-on content - no prod.keys or title keys. A
// player makes one from their own dump with the NUP tool. What's written out is what the .nsp / .xci path writes
// (runtime/nxpkg.c): the program's exefs files, the RomFS image (the base game's tree with the update's laid over it)
// and the add-on content's RomFS image.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Nup Nup;

// A .nup given on the command line after the game (runtime/main.c: the --game paths after the first, a launcher's
// update and DLC inputs): read along with the game's.
void nup_add_path(const char *path);
// True when `path` is a .nup file, or a folder with a .nup (searched a few levels deep) whose base game or update is one
// of titles (0-terminated), or that can't be read.
bool nup_any(const char *path, const uint64_t *titles);
// Opens every .nup in `path` (NULL: none) and in the paths given with nup_add_path. titles: the wanted base program ids, best
// first, 0-terminated. NULL = no .nup, or one that couldn't be read (why: a short message for the log).
Nup *nup_open(const char *path, const uint64_t *titles, char *why, size_t why_size);
void nup_close(Nup *p);
// The base game is in it (else only updates or add-on content).
bool nup_has_base(const Nup *p);
// Updates for it, newest first (index 1..count; 0 = the base game alone), and their versions (v65536 = 1.0.1...).
int nup_update_count(const Nup *p);
uint32_t nup_update_version(const Nup *p, int upd);
// Writes the program's exefs files (the base game's, with update upd's laid over them; 0 = none) into the folder dir.
bool nup_write_exefs(Nup *p, int upd, const char *dir, char *why, size_t why_size);
// Writes the RomFS image (the base game's tree, with update upd's laid over it) to the file out. progress may be NULL.
bool nup_write_romfs(Nup *p, int upd, const char *out, void (*progress)(uint64_t done, uint64_t total), char *why,
                     size_t why_size);
// The add-on content (DLC) for the game is in it.
bool nup_has_dlc(const Nup *p);
// Writes the add-on content's RomFS image (the first found for the game) to out; false = none, or failed.
bool nup_write_dlc(Nup *p, const char *out, char *why, size_t why_size);
// After a write failed: a file in the .nup isn't what its own SHA-256 says (damaged or altered). 1 = in the base game,
// 2 = in an update, 3 = in the add-on content, 0 = not that; file: the .nup's file name.
int nup_damaged(const Nup *p, const char **file);

#ifdef __cplusplus
}
#endif
