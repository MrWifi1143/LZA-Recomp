// Z-A: saves made inside a mod's map that is gone (runtime/savefix.c). fs.c asks savefix_open for every save file the
// game opens: a copy with the player's place moved somewhere safe (NULL: the save is fine - read it as it is), and
// tells savefix_committed when the game has committed its save (each save's last place in the game's own levels).
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const char *g_save_dir;
uint8_t *savefix_open(const char *path, size_t *size);  // (malloc'd; the caller frees it)
void savefix_committed(const char *root);
void savefix_reset(void);

#ifdef __cplusplus
}
#endif
