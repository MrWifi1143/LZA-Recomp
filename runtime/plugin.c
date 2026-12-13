// Runtime plugins (runtime/plugin.h): dlopen'd at startup, hooks called from the Vulkan backend.
#include <dirent.h>
#include <pthread.h>
#include <stdarg.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modapi.h"
#include "worldapi.h"
#include "mods.h"
#include "paths.h"
#include "plugin.h"
#include "rt.h"
#include "settings.h"

#ifdef _WIN32
#include <windows.h>
#define PLUGIN_EXT ".dll"
static void *dl_open(const char *p) { return (void *)LoadLibraryA(p); }
static void *dl_sym(void *h, const char *n) { return (void *)GetProcAddress((HMODULE)h, n); }
static void dl_close(void *h) { FreeLibrary((HMODULE)h); }
static const char *dl_error(void) { static char b[32]; snprintf(b, sizeof b, "error %lu", GetLastError()); return b; }
#else
#include <dlfcn.h>
#define PLUGIN_EXT ".so"
static void *dl_open(const char *p) { return dlopen(p, RTLD_NOW | RTLD_LOCAL); }
static void *dl_sym(void *h, const char *n) { return dlsym(h, n); }
static void dl_close(void *h) { dlclose(h); }
static const char *dl_error(void) { return dlerror(); }
#endif

typedef int (*FnHook)(struct Cpu *c, uint64_t addr);
void rt_register_fnhook_at(uint64_t addr, FnHook fn);
void rt_call_original(struct Cpu *c, uint64_t addr);
uint64_t game_title_id(void);

#define MAX_PLUGINS 8
static LarecompPluginHooks g_hooks[MAX_PLUGINS];
static LarecompSceneDrawFn g_scene[MAX_PLUGINS];  // (each one's larecomp_plugin_scene_draw, optional: plugin.h)
static int g_n;
static void *g_handles[MAX_PLUGINS];

// A function a loaded plugin exports by name (the first that has it; NULL: none) - optional extras outside the API
// struct (the Steam relay's larecomp_relay_invite / larecomp_relay_join: runtime/discord.c)
void *plugins_symbol(const char *name) {
    for (int i = 0; i < g_n; i++) {
        void *f = g_handles[i] ? dl_sym(g_handles[i], name) : NULL;
        if (f) return f;
    }
    return NULL;
}

static pthread_mutex_t g_queue = PTHREAD_MUTEX_INITIALIZER;

void vk_queue_lock(void) { pthread_mutex_lock(&g_queue); }
void vk_queue_unlock(void) { pthread_mutex_unlock(&g_queue); }

static void plugin_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

static volatile int g_window_frame;  // (plugins_window_frame running: the window's image - upright, not the game's)
static int origin_lower_left(void) {
    bool renderer_origin_lower_left(void);  // runtime/nvn/renderer.h
    return g_window_frame ? 0 : renderer_origin_lower_left();
}

void input_plugin_pad(uint64_t buttons, int32_t lx, int32_t ly, int32_t rx, int32_t ry);  // runtime/hle/input.c
volatile uint32_t g_plugin_render_height;  // (runtime/nvn/output_scale.c)
static void set_render_height(uint32_t lines) { g_plugin_render_height = lines >= 360 && lines <= 8640 ? lines : 0; }


// A plugin's hook where the runtime has one already (a fix): the plugin's first, then - when it doesn't skip the
// function - the runtime's, so a script never switches a fix off by hooking the same function
FnHook rt_fnhook_get(uint64_t addr);
// Several plugins on one function (the VR mod and a Lua script): each in the order they hooked it, and a plugin's
// call_original from inside its hook runs the next plugin's hook first - the game's function runs once, after all of
// them (it used to be the last plugin's hook only: a Lua script on the VR mod's camera turn switched snap turns off).
#define NCHAIN 256
#define NPLUG 8
static struct { uint64_t addr; FnHook plugin[NPLUG], runtime; int n; } g_chain[NCHAIN];
static int g_nchain;
static __thread int t_entry = -1, t_pos;  // (the chain and the plugin hook running on this thread)
static int chain_from(struct Cpu *c, uint64_t addr, int e, int k) {
    int pe = t_entry, pp = t_pos, r = 0;
    int n = __atomic_load_n(&g_chain[e].n, __ATOMIC_ACQUIRE);
    for (int i = k; i < n && !r; i++) t_entry = e, t_pos = i, r = g_chain[e].plugin[i](c, addr);
    t_entry = pe, t_pos = pp;
    FnHook rt = __atomic_load_n(&g_chain[e].runtime, __ATOMIC_ACQUIRE);
    return r ? 1 : rt ? rt(c, addr) : 0;
}
static int chained(struct Cpu *c, uint64_t addr) {
    for (int i = 0; i < __atomic_load_n(&g_nchain, __ATOMIC_ACQUIRE); i++)
        if (g_chain[i].addr == addr) return chain_from(c, addr, i, 0);
    return 0;
}
// (runtime/fnhook.c: the runtime's own hook on a chained address - registered before or after the plugins')
static void chain_runtime(uint64_t addr, FnHook fn) {
    for (int i = 0; i < g_nchain; i++)
        if (g_chain[i].addr == addr) { __atomic_store_n(&g_chain[i].runtime, fn, __ATOMIC_RELEASE); return; }
}
extern FnHook g_plugin_chain_fn;
extern void (*g_plugin_chain_runtime)(uint64_t addr, FnHook fn);
static void plugin_call_original(struct Cpu *c, uint64_t addr) {
    if (t_entry >= 0 && g_chain[t_entry].addr == addr && chain_from(c, addr, t_entry, t_pos + 1)) return;
    rt_call_original(c, addr);
}
static void plugin_register_fnhook(uint64_t addr, FnHook fn) {
    for (int i = 0; i < g_nchain; i++)
        if (g_chain[i].addr == addr) {
            for (int k = 0; k < g_chain[i].n; k++) if (g_chain[i].plugin[k] == fn) return;
            int k = g_chain[i].n;  // (the hook stored before the count is published: readers on game threads)
            if (k < NPLUG) g_chain[i].plugin[k] = fn, __atomic_store_n(&g_chain[i].n, k + 1, __ATOMIC_RELEASE);
            return;
        }
    if (g_nchain == NCHAIN) return;
    g_plugin_chain_fn = chained, g_plugin_chain_runtime = chain_runtime;
    g_chain[g_nchain].plugin[0] = fn, g_chain[g_nchain].n = 1, g_chain[g_nchain].runtime = rt_fnhook_get(addr);
    g_chain[g_nchain].addr = addr;  // (published by g_nchain's release store below)
    __atomic_store_n(&g_nchain, g_nchain + 1, __ATOMIC_RELEASE);
    rt_register_fnhook_at(addr, chained);
}

uint64_t renderer_present_count(void);
struct LdnRelay;  // (runtime/services/ldn.c: local play, a relay mod carries it - mods/steamrelay)
void ldn_relay_set(const struct LdnRelay *r);
uint32_t ldn_relay_local(void);
static void relay_set(const void *r) { ldn_relay_set((const struct LdnRelay *)r); }
void hwwatch_arm(uint64_t addr, uint64_t len);  // (runtime/hle/hwwatch.c)
void hwwatch_reset(void);
static void set_stereo(int on);
static void set_render_shape(float w_over_h);
static void set_overlay_parallax(float px);
volatile float g_plugin_overlay_scale;  // (nvn/vulkan/exec.c: the interface box's scale; 0 none)
static void set_overlay_scale(float s) { g_plugin_overlay_scale = s >= 0.2f && s < 1.0f ? s : 0; }
static const LarecompPluginApi g_api = {
    .abi = LARECOMP_PLUGIN_ABI, .log = plugin_log, .register_fnhook = plugin_register_fnhook,
    .call_original = plugin_call_original, .title_id = game_title_id, .queue_lock = vk_queue_lock, .queue_unlock = vk_queue_unlock,
    .image_origin_lower_left = origin_lower_left, .set_pad = input_plugin_pad, .set_render_height = set_render_height,
    .ldn_relay_set = relay_set, .ldn_relay_local = ldn_relay_local,
    .guest_call = guest_call, .data_root = rt_data_root, .present_count = renderer_present_count,
    .watch = hwwatch_arm, .watch_reset = hwwatch_reset, .set_stereo = set_stereo, .set_render_shape = set_render_shape, .set_overlay_parallax = set_overlay_parallax, .set_overlay_scale = set_overlay_scale,
};

volatile int g_plugins_cbuf;
volatile int g_plugins_scene;

static void load_one(const char *path) {
    if (g_n == MAX_PLUGINS) return;
    void *h = dl_open(path);
    if (!h) { LOG("[plugin] %s: %s\n", path, dl_error()); return; }
    LarecompPluginInitFn init = (LarecompPluginInitFn)dl_sym(h, "larecomp_plugin_init");
    if (!init) { LOG("[plugin] %s: no larecomp_plugin_init\n", path); dl_close(h); return; }
    LarecompPluginHooks hk = {0};
    int r = init(&g_api, &hk);
    if (r) { LOG("[plugin] %s stays out (%d)\n", path, r); dl_close(h); return; }
    g_handles[g_n] = h;
    g_scene[g_n] = (LarecompSceneDrawFn)dl_sym(h, "larecomp_plugin_scene_draw");
    if (g_scene[g_n]) g_plugins_scene = 1;
    g_hooks[g_n++] = hk;
    if (hk.cbuf_bound) g_plugins_cbuf = 1;
    // (the mod API - npc / player / ui for scripts, runtime/modapi.h: to a plugin that asks for it)
    void (*take)(const LarecompModApi *) = (void (*)(const LarecompModApi *))dl_sym(h, "larecomp_plugin_modapi");
    if (take) take(modapi_get());
    // (the world API - networking, the player held, the party, battles, traces, weather, runtime/worldapi.h: the same way)
    void (*take_w)(const LarecompWorldApi *) = (void (*)(const LarecompWorldApi *))dl_sym(h, "larecomp_plugin_worldapi");
    if (take_w) take_w(worldapi_get());
    LOG("[plugin] loaded %s\n", path);
}

// name (a file in plugins/) is in the comma-separated list
bool plugin_listed(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *p = list; *p; p += strcspn(p, ",") + (p[strcspn(p, ",")] == ',')) {
        while (*p == ' ') p++;
        if (!strncmp(p, name, n) && (p[n] == ',' || p[n] == 0 || p[n] == ' ')) return true;
    }
    return false;
}

// Plugins that are off until the player switches them on (the start screen's Mods page): ones that change what the
// game does with other people or the PC - the Steam relay (Steam shows "Playing Spacewar"), Legends Lua (runs scripts)
bool plugin_opt_in(const char *name) { return strstr(name, "steamrelay") != NULL || strstr(name, "legendslua") != NULL; }
// A mod that is on and carries scripts (mods/<name>/lua/) brings Legends Lua with it: a mod is switched on for what it
// does, its scripts included - without such a mod nothing is loaded (no cost)
static bool mods_need_lua(void) {
    char dirs[MODS_MAX][256];
    return mod_lua_dirs(dirs, MODS_MAX) > 0;
}
bool plugin_enabled(const char *name) {
    if (strstr(name, "legendslua") && mods_need_lua()) return true;
    return plugin_opt_in(name) ? plugin_listed(g_settings.plugins_on, name) : !plugin_listed(g_settings.plugins_off, name);
}

// Where the plugins are: plugins/ in the data root (the Windows zip and the Linux folder: the data root is the game's
// folder), else plugins/ beside the program - the AppImage keeps its data in ~/.local/share/<game>, and its plugins
// (the Steam relay, Legends Lua) inside the read-only image, next to lasrecomp.
#include <sys/stat.h>
bool rt_resource(const char *name, const char *dev_rel, char *out, size_t n);
static const char *plugins_dir(void) {
    static char dir[1100];
    if (!dir[0]) {
        struct stat st;
        if (!(stat("plugins", &st) == 0 && S_ISDIR(st.st_mode)) && rt_resource("plugins", NULL, dir, sizeof dir)) {}
        else snprintf(dir, sizeof dir, "plugins");
    }
    return dir;
}

// The plugin files in plugins/ (names only, sorted), on or off: what the start screen lists
int plugins_files(char (*names)[64], int max) {
    int n = 0;
    DIR *d = opendir(plugins_dir());
    if (!d) return 0;
    for (struct dirent *e; (e = readdir(d)) && n < max;) {
        size_t k = strlen(e->d_name);
        if (k > strlen(PLUGIN_EXT) && k < 64 && !strcmp(e->d_name + k - strlen(PLUGIN_EXT), PLUGIN_EXT)) snprintf(names[n++], 64, "%s", e->d_name);
    }
    closedir(d);
    qsort(names, (size_t)n, 64, (int (*)(const void *, const void *))strcmp);
    return n;
}

// The start screen's choice: plugins/ files names[i] on or off -> ini plugins_on / plugins_off (an opt-in one listed in
// plugins_on when on, any other in plugins_off when off; names of files not there kept, should they come back)
void plugins_choose(char (*names)[64], const bool *on, int n) {
    char lists[2][sizeof g_settings.plugins_on], *was[2] = {g_settings.plugins_on, g_settings.plugins_off};
    for (int l = 0; l < 2; l++) {
        lists[l][0] = 0;
        for (const char *p = was[l]; *p; p += strcspn(p, ",") + (p[strcspn(p, ",")] == ',')) {  // (the absent ones)
            char nm[64];
            snprintf(nm, sizeof nm, "%.*s", (int)strcspn(p, ","), p);
            bool here = !nm[0];
            for (int i = 0; i < n && !here; i++) here = !strcmp(names[i], nm);
            if (!here && strlen(lists[l]) + strlen(nm) + 2 < sizeof lists[l]) strcat(lists[l], lists[l][0] ? "," : ""), strcat(lists[l], nm);
        }
    }
    for (int i = 0; i < n; i++) {
        int l = plugin_opt_in(names[i]) ? 0 : 1;
        if ((l == 0) == on[i] && strlen(lists[l]) + strlen(names[i]) + 2 < sizeof lists[l])
            strcat(lists[l], lists[l][0] ? "," : ""), strcat(lists[l], names[i]);
    }
    memcpy(g_settings.plugins_on, lists[0], sizeof lists[0]), memcpy(g_settings.plugins_off, lists[1], sizeof lists[1]);
}

void plugins_shutdown(void);
void plugins_load(void) {
    static int done;
    if (done++) return;
    const char *env = getenv("LARECOMP_PLUGINS");
    if (env) {
        char buf[4096];
        snprintf(buf, sizeof buf, "%s", env);
#ifdef _WIN32
        for (char *p = strtok(buf, ";"); p; p = strtok(NULL, ";")) load_one(p);  // (';': Windows paths have a ':')
#else
        for (char *p = strtok(buf, ":"); p; p = strtok(NULL, ":")) load_one(p);
#endif
    }
    settings_load();  // (plugins_off; the working directory is the data root)
    DIR *d = opendir(plugins_dir());
    for (struct dirent *e; d && (e = readdir(d));) {  // (ones removed on the start screen while loaded: gone now)
        size_t n = strlen(e->d_name);
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", plugins_dir(), e->d_name);
        if (n > 8 && !strcmp(e->d_name + n - 8, ".removed")) remove(path);
    }
    if (d) closedir(d), d = opendir(plugins_dir());
    if (d) {
        for (struct dirent *e; (e = readdir(d));) {
            size_t n = strlen(e->d_name);
            if (n > 4 && !strcmp(e->d_name + n - strlen(PLUGIN_EXT), PLUGIN_EXT)) {
                if (!plugin_enabled(e->d_name)) {  // (switched off on the start screen, or not switched on)
                    LOG("[plugin] plugins/%s is switched off\n", e->d_name);
                    continue;
                }
                if (strstr(e->d_name, "legendslua") && !plugin_listed(g_settings.plugins_on, e->d_name))
                    LOG("[plugin] plugins/%s: on for the scripts of the mods that are on\n", e->d_name);
                char path[1024];
                snprintf(path, sizeof path, "%s/%s", plugins_dir(), e->d_name);
                load_one(path);
            }
        }
        closedir(d);
    }
    if (g_n) atexit(plugins_shutdown);  // (hooks.shutdown: Steam must close its connections before the process goes)
}

int plugins_count(void) { return g_n; }

uint32_t plugins_vk_instance_extensions(const char **out, uint32_t max) {
    uint32_t n = 0;
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].vk_instance_extensions) n += g_hooks[i].vk_instance_extensions(out + n, max - n);
    return n;
}

VkPhysicalDevice plugins_vk_physical_device(VkInstance instance) {
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].vk_physical_device) {
            VkPhysicalDevice pd = g_hooks[i].vk_physical_device(instance);
            if (pd) return pd;
        }
    return VK_NULL_HANDLE;
}

uint32_t plugins_vk_device_extensions(VkPhysicalDevice pd, const char **out, uint32_t max) {
    uint32_t n = 0;
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].vk_device_extensions) n += g_hooks[i].vk_device_extensions(pd, out + n, max - n);
    return n;
}

void plugins_vk_ready(VkInstance instance, VkPhysicalDevice pd, VkDevice dev, uint32_t qfam, VkQueue queue) {
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].vk_ready) g_hooks[i].vk_ready(instance, pd, dev, qfam, queue);
}

void plugins_frame(VkCommandBuffer cb, VkImage image, VkFormat fmt, uint32_t w, uint32_t h) {
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].frame) g_hooks[i].frame(cb, image, fmt, w, h);
}

// The window's own image (GENERAL layout) as the frame, while the runtime's menu or the keyboard dialog is up - a VR
// mod shows what the window shows then (the game's last frame with the dialog over it), not nothing
void plugins_window_frame(VkCommandBuffer cb, VkImage image, VkFormat fmt, uint32_t w, uint32_t h) {
    g_window_frame = 1;
    plugins_frame(cb, image, fmt, w, h);
    g_window_frame = 0;
}

volatile int g_plugin_stereo;
static void set_stereo(int on) { g_plugin_stereo = on != 0; }
volatile float g_plugin_render_shape;  // (nvn/output_scale.c)
volatile float g_plugin_overlay_px;     // (nvn/vulkan/exec.c)
static void set_overlay_parallax(float px) { g_plugin_overlay_px = fabsf(px) < 4096 ? px : 0; }
static void set_render_shape(float w_over_h) { g_plugin_render_shape = w_over_h > 0.2f && w_over_h < 5.0f ? w_over_h : 0; }
void plugins_frame_eye(VkCommandBuffer cb, VkImage image, VkFormat fmt, uint32_t w, uint32_t h, int eye) {
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].frame_eye) g_hooks[i].frame_eye(cb, image, fmt, w, h, eye);
        else if (eye == 0 && g_hooks[i].frame) g_hooks[i].frame(cb, image, fmt, w, h);
}
int plugins_stereo_cbuf(int stage, uint64_t addr, uint32_t size, const void *in, void *out) {
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].stereo_cbuf && g_hooks[i].stereo_cbuf(stage, addr, size, in, out)) return 1;
    return 0;
}

void plugins_frame_submitted(void) {
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].frame_submitted) g_hooks[i].frame_submitted();
}

void plugins_cbuf_bound(int stage, uint64_t addr, uint32_t size) {
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].cbuf_bound) g_hooks[i].cbuf_bound(stage, addr, size);
}

void plugins_scene_draw(const LarecompSceneDraw *s) {
    for (int i = 0; i < g_n; i++)
        if (g_scene[i]) g_scene[i](s);
}

void plugins_game_start(void) {
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].game_start) g_hooks[i].game_start();
}

void plugins_game_frame(uint64_t frame) {
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].game_frame) g_hooks[i].game_frame(frame);
}

void plugins_shutdown(void) {
    for (int i = 0; i < g_n; i++)
        if (g_hooks[i].shutdown) g_hooks[i].shutdown();
}
