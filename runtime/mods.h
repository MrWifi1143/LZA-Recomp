// Mods: game files replaced or added from a folder, as Atmosphere's LayeredFS (fan translations come this way), and
// the game's language. runtime/mods.c; the start screen (runtime/ui/launcher_lg.mm) picks both.
//
//   mods/<name>/romfs/...                                  the game's RomFS paths (bin/message/English/...)
//   mods/<name>/texpack/<key>.png                          a texture pack (runtime/nvn/vulkan/texpack.c)
//   mods/<name>/lua/*.lua                                  scripts (contrib/legendslua: Legends Lua is loaded for them)
//   mods/<name>/mod.ini                                    recomp features the mod turns on (key = value lines:
//                                                           plant_density, plant_spread, tree_patch - Lush Foliage)
//   mods/<name>/ui/<layout>.ini                            the game's interface edited (runtime/gameui.h)
//   mods/<name>/atmosphere/contents/<title id>/romfs/...   (or any folder holding a romfs/ up to 4 levels down:
//                                                           a download unpacked as it came)
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MODS_MAX 32
// The folders under mods/ that hold a romfs/ (or a texpack/, mod.ini, lua/): names[i] (up to MODS_MAX). Returns how many.
int mods_list(char names[][128], int max);
// The mods that are on, in load order (LARECOMP_MOD, else g_settings.mod: names separated by commas; the first wins
// where two change the same file): names[i]. Returns how many.
int mods_active(char names[][128], int max);
// Their romfs/ folders, in that order (mods without one - a texture pack alone - left out). Returns how many.
int mod_romfs_dirs(const char *dirs[], int max);
const char *mod_romfs_dir(void);  // (the first of them, or NULL)
// Their texture packs, mods/<name>/texpack/ (<key>.dds / .png replacements: Legends Studio's texexport, tools/
// texpack_upscale.py, texpackbuild; runtime/nvn/vulkan/texpack.c loads them), in that order. Returns how many.
int mod_texpack_dirs(char dirs[][160], int max);
// A value from the active mods' mod.ini files (the first mod that sets key): true with it in out.
bool mod_ini_value(const char *key, char *out, size_t cap);
// The same from one mod's mod.ini (mods/<name>/mod.ini)
bool mod_ini_get(const char *name, const char *key, char *out, size_t cap);
// Forget the mods' romfs/ folders found so far (one was made since: the trees a mod builds, runtime/oodle_server.c)
void mods_forget(void);
// Their scripts' folders, mods/<name>/lua/ (Legends Lua runs them: contrib/legendslua, docs/lua-api.md), in that order.
// Returns how many.
int mod_lua_dirs(char dirs[][256], int max);
// path: a RomFS path ("bin/message/English/..."). True with the host file when a mod replaces it (the first that has it).
bool mod_romfs_override(const char *path, char *out, size_t cap);
// Two or more mods with the same file, merged instead of the first one winning (runtime/modmerge.c): request lists
// (bin/event/event_progress/quest_list_*.bin: by name, numbers kept unique), Pokémon presets (poke_add.bin), the event
// scripts' list (script_id_record_release.bin), message files (bin/message/**.dat + .tbl: by label) and packs (*.gfpak:
// each mod's changed entries; marker zones two mods add to one field merged by name). True with the merged bytes (kept
// until mod_romfs_merged_reset); false: not such a file, or only one mod has it - mod_romfs_override's copy then.
bool mod_romfs_merged(const char *path, const uint8_t **data, uint64_t *size);
void mod_romfs_merged_reset(void);
// The game's own copy of a file, for the merge (fs.c: read from the RomFS image; *data malloc'd)
void mod_romfs_merge_base(bool (*read)(const char *path, uint8_t **data, uint64_t *size));
// The language whose texts a mod replaces (its romfs/bin/message/<language>/), as a language code ("en-US"), or NULL
// (none, or several).
const char *mod_language(const char *name);
// Installs a mod from a file the player downloaded (.zip / .rar / .7z, unpacked with Windows' tar) or a folder, on a
// background thread: its romfs/ (Let's Go Eevee's first) is copied to mods/<file name>/romfs.
enum { MOD_INSTALL_IDLE, MOD_INSTALL_RUNNING, MOD_INSTALL_DONE, MOD_INSTALL_FAIL_UNPACK, MOD_INSTALL_FAIL_NOT_MOD };
void mod_install_start(const char *src);
int mod_install_state(void);
const char *mod_install_name(void);  // after MOD_INSTALL_DONE: the mods/ folder name
// The language the game is told (nn::settings / applet "desired language"): the active mod's, else g_settings.game_lang.
const char *game_language(void);

#ifdef __cplusplus
}
#endif
