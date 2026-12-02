// Game file setup on the start screen (runtime/gamesetup.c): the player picks the folder with their own
// Pokémon Legends: Arceus 1.1.1 - the dumped .nsp / .xci of the base game and the update (read with their prod.keys,
// runtime/nxpkg.c), a .nup holding them (runtime/nup.c, no keys), or extracted files (exefs/ and romfs/, or a
// romfs.bin image) -, it is checked, set up in
// <data root>/extracted (exefs copied, the RomFS image built) and the game code is recompiled there from it
// (runtime/gamebuild.c). Runs on a background thread; the launcher polls its state.
#pragma once
#include <stdbool.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SETUP_IDLE,         // nothing running
    SETUP_LOOKING,      // looking for the game files in the picked folder
    SETUP_UNPACKING,    // reading them out of the .nsp / .xci / .nup (the RomFS image with the update applied)
    SETUP_COPYING,      // copying exefs / the RomFS image
    SETUP_IMAGE,        // building the RomFS image from romfs/
    SETUP_READING,      // generator: translating the game code
    SETUP_COMPILING,    // compiler
    SETUP_FINISHING,    // linking
    SETUP_DONE,         // ready to play
    // failures (setup_state)
    SETUP_FAIL_NOT_FOUND,   // no exefs/main + romfs in that folder
    SETUP_FAIL_PACKAGE,     // compressed packages (.nsz / .xcz)
    SETUP_FAIL_VERSION,     // not Let's Go, Eevee! / Pikachu! (main.npdm's program id)
    SETUP_FAIL_COPY,        // disk full / unreadable files
    SETUP_FAIL_BUILD,       // the game code didn't build
    SETUP_FAIL_TOOLS,       // the generator / compiler are missing from this copy
    SETUP_FAIL_KEYS,        // packages, but no prod.keys found
    SETUP_FAIL_KEYS_OLD,    // the keys can't open them (older than the game, or no ticket / title key)
    SETUP_FAIL_NO_BASE,     // the update's package without the base game's
    SETUP_FAIL_UNPACK,      // a package couldn't be read (damaged, or a layout runtime/nxpkg.c doesn't read)
    SETUP_FAIL_PLA_VERSION, // Legends: Arceus, but not 1.1.1 (game_pla_unsupported; last: --prepare's exit codes stay)
    SETUP_FAIL_ROMFS,       // the RomFS image's tables don't find the game's own files (romfs_check: a base game dump
                            // the update doesn't fit), or a set-up image like that (game_romfs_broken)
    // (from .nsp / .xci: nxpkg_check)
    SETUP_FAIL_DAMAGED_BASE,    // the base game's file is damaged or altered (an NCA's SHA-256 isn't its content id)
    SETUP_FAIL_DAMAGED_UPDATE,  // the update's
    SETUP_FAIL_MISMATCH,        // both fine, but the image isn't (its hash tree or romfs_check): they don't fit
                                // together, or a packing nxpkg doesn't read right (details in the log, for a report)
};
// The damaged file's name (SETUP_FAIL_DAMAGED_*), "" otherwise.
const char *setup_fail_file(void);

// While the game code is compiled: the estimated minutes left (from the pace so far), -1 before there is one.
int setup_minutes_left(void);
// The game files in <data root>/extracted: ready to play (exefs, romfs.bin and game code built for this version).
bool setup_ready(void);
// The game in that exefs/ folder: "Eevee", "Pikachu" or NULL.
const char *game_name(const char *exefs);
// The build of that exefs/main: one with address tables (runtime/fnhook.c, tools/patches.py) - the 60 fps and wild
// battles options and the generator's patches - or GAME_BUILD_OTHER (an update, say: those stay off). Legends: Arceus:
// 1.1.1 (main AEE8F150DDA1B5A8), the build the runtime's Arceus fixes are written for.
enum { GAME_BUILD_OTHER, GAME_BUILD_EEVEE_100, GAME_BUILD_PIKACHU_100, GAME_BUILD_PLA_111 };
int game_build(const char *exefs);
// Legends: Arceus, but not 1.1.1 (the base game alone, an older update): not played - the runtime's hooks are at
// 1.1.1's addresses, other code in any other build (SETUP_FAIL_PLA_VERSION).
bool game_pla_unsupported(const char *exefs);
// <data root>/extracted/romfs.bin is there but the game wouldn't find its own files in it (romfs_check, once per file
// size / time): not played - the game would stop at its first file (SETUP_FAIL_ROMFS).
bool game_romfs_broken(void);
// That exefs/main's module id (the NSO header's build id, its first 8 bytes) in hex, "?" (false) when unreadable.
bool game_module_id(const char *exefs, char out[17]);
// Its version ("1.0.0", "1.0.2"...: the builds known by their build id; "1.0.0" otherwise), told to the game (am).
const char *game_version(const char *exefs);
// Starts a setup from the picked folder (NULL: only rebuild the game code from files set up already).
void setup_start(const char *folder);
// The setup without a window, for a launcher's setup step (runtime/main.c --prepare --game <path> [--game <update>]
// [--keys <prod.keys>]): `game` is the folder or the .nsp / .xci / .nup picked; lines "progress <0..1> <step>" go to
// out as it runs. Set up already from that same copy (<data root>/extracted.stamp: the --game paths and sizes of the last full
// setup a launcher ran; no `game`: whatever is set up): "progress 1 Already built" at once, or only the game code again
// when it's another version's (the game files kept in extracted/). Another copy, or none recorded: set up again from
// `game`. Returns the exit code: 0 ready to play, 20 + (SETUP_FAIL_* - SETUP_FAIL_NOT_FOUND) when it failed.
int setup_prepare(const char *game, FILE *out);
// The --game paths after the first (the update, the DLC): recorded with it in extracted.stamp.
void setup_prepare_input(const char *path);
int setup_state(void);         // SETUP_*
float setup_progress(void);    // 0..1 while running
bool setup_running(void);

#ifdef __cplusplus
}
#endif
