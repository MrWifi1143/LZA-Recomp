// LAS Recomp entry: load modules, set up the kernel, run nn::init::Start on the main thread.
#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>  // (rt_restart_process: CreateProcess)
#endif
#ifdef __linux__
#include <sys/prctl.h>
#endif

#include "gamelib.h"
#include "gamesetup.h"
#include "paths.h"
#include "settings.h"
#include "hle.h"
#include "kernel.h"
#include "nup.h"
#include "nxpkg.h"

const char *g_romfs_dir;

// rtld normally passes these to nn::init::Start: run every module's init/fini arrays.
static void run_array(Cpu *c, uint64_t arr, uint64_t size) {
    for (uint64_t i = 0; i < size / 8; i++) {
        uint64_t fn = ((uint64_t *)arr)[i];
        if (fn) guest_call(c, fn);
    }
}

// nn::init::Start calls x2 right after nnosInitialize and x3 after nninitStartup, just before
// nnMain: SDK constructors run early, the game's run once nninitStartup has set up its heap.
// rtld runs a module's DT_INIT, which registers it (and its TLS template) with musl via
// __nnmusl_init_dso and then runs its init_array; fall back to the array if there is no DT_INIT.
static void module_init(Cpu *c, Module *m) {
    LOG("init %s (DT_INIT %llx, %llu init_array entries)\n", m->name, m->init, m->init_array_sz / 8);
    if (m->init) guest_call(c, m->init);
    else run_array(c, m->init_array, m->init_array_sz);
}

static void rtld_init_sdk(Cpu *c) {  // the SDK, then the subsdk modules that link against it
    for (int i = 1; i < g_nmodules; i++) module_init(c, &g_modules[i]);
}
static void rtld_init_main(Cpu *c) { module_init(c, &g_modules[0]); }
static void rtld_fini(Cpu *c) { (void)c; }  // newer SDKs (PLA): called after nnMain returns

// Claim the guest address range before anything else can map there. The host allocator places
// regions at random addresses in the same window; on a collision, re-exec for a fresh layout.
__attribute__((constructor(101))) static void reserve_guest_space(void) {
    if (plat_reserve_guest(GUEST_LO, GUEST_HI)) return;
    const char *tries = getenv("LARECOMP_REEXEC");
    int n = tries ? atoi(tries) : 0;
    if (n >= 20) {
        fprintf(stderr, "FATAL: guest address range %llx-%llx is not free\n", GUEST_LO, GUEST_HI);
        exit(1);
    }
    char buf[16];
    snprintf(buf, sizeof buf, "%d", n + 1);
    setenv("LARECOMP_REEXEC", buf, 1);
    plat_exec(NULL);
    perror("re-exec");
    exit(1);
}

// ------------------------------------------------------------------ boot / in-place reboot
// Switching seeds (or vanilla) and going back to the start screen reboot the game inside this process: the window,
// GPU device, settings and shader caches stay. rt_request_reboot (menu, any thread) makes ui_run return on the
// main thread, which then: stops every guest thread (kernel_stop_threads: each unwinds at its next svc / HLE call /
// wait), resets the renderer (textures, address-keyed caches) and all per-boot host state (RT_ON_RESET hooks:
// services, HLE features, seed data, audio), empties the kernel, wipes guest memory, and boots again.
static _Atomic int g_reboot;
void rt_request_reboot(int kind) {
    LOG("[reboot] requested (%s)\n", kind == RT_REBOOT_TITLE ? "start screen" : "boot");
    g_reboot = kind;
}
int rt_reboot_requested(void) { return g_reboot; }

// LARECOMP_REBOOT_AT=<frame>:<seed | vanilla | title>[,...] (test): at that presented frame, switch to the seed /
// vanilla in place, or go back to the start screen (with LARECOMP_LAUNCHER_AUTOPLAY it plays the saved choice).
// Frames count on across reboots. Called by the presenter every frame.
void reboot_test_frame(uint64_t frame) {
    {   // LARECOMP_RESTART_AT=<frame>:<game | launcher> (test): the in-game box's "Title screen" / "Launcher" at that frame
        static int init;
        static uint64_t at;
        static int to_launcher;
        if (!init) {
            init = 1;
            const char *e = getenv("LARECOMP_RESTART_AT");
            if (e && strchr(e, ':')) at = strtoull(e, NULL, 10), to_launcher = !strcmp(strchr(e, ':') + 1, "launcher");
        }
        if (at && frame == at) {
#ifdef _WIN32
            _putenv("LARECOMP_RESTART_AT=");
#else
            unsetenv("LARECOMP_RESTART_AT");  // (the new process: no test again)
#endif
            rt_restart_process(to_launcher);
        }
    }
    static const char *next;
    static int init;
    if (!init) { init = 1; next = getenv("LARECOMP_REBOOT_AT"); }
    long at;
    char what[128];
    if (!next || !*next || sscanf(next, "%ld:%127[^,]", &at, what) != 2 || (long)frame < at) return;
    next = strchr(next, ',');
    if (next) next++;
    if (!strcmp(what, "title")) { rt_request_reboot(RT_REBOOT_TITLE); return; }
    rt_request_reboot(RT_REBOOT_GAME);
}

#ifdef __APPLE__
extern const ResetFn __start_resets[] __asm__("section$start$__DATA$__rt_reset");
extern const ResetFn __stop_resets[] __asm__("section$end$__DATA$__rt_reset");
#elif defined(__linux__)
extern const ResetFn __start_resets[], __stop_resets[];  // (ELF: defined by the linker)
#else
// PE/COFF: .rst$a < .rst$m (entries, hle.h) < .rst$z (the linker sorts by the text after '$')
__attribute__((section(".rst$a"), used)) static const ResetFn __start_resets[1];
__attribute__((section(".rst$z"), used)) static const ResetFn __stop_resets[1];
#endif

void backend_reset(void);             // renderer: GPU idle, game textures and address-keyed caches dropped
void backend_guest_memory_reset(void);  // renderer: guest memory was replaced (re-wrap the heap)
void backend_clear_window(void);      // a black frame while the game is down

static void reboot_idle(void) {  // (main thread, while guest threads stop) keep the window alive
    SDL_Event e;
    while (SDL_PollEvent(&e))
        if (e.type == SDL_EVENT_QUIT) { LOG("window closed\n"); exit(0); }
}

static void teardown(void) {
    uint64_t t0 = plat_now_ns();
    kernel_stop_threads(reboot_idle);
    backend_clear_window();
    backend_reset();
    const ResetFn *start = __start_resets, *stop = __stop_resets;
    __asm__("" : "+r"(start), "+r"(stop));  // separate objects: keep the compiler from reasoning about them
    int n = 0;
    for (const ResetFn *p = start; p < stop; p++)
        if (*p) { (*p)(); n++; }
    kernel_reset();
    if (!plat_reset_guest(GUEST_LO, GUEST_HI)) FATAL("cannot reset guest memory\n");
    backend_guest_memory_reset();
    g_nmodules = 0;
    g_reboot = RT_REBOOT_NONE;
    LOG("[reboot] game torn down in %llums (%d reset hooks)\n", (unsigned long long)((plat_now_ns() - t0) / 1000000), n);
}

static bool g_oodle_server;  // --oodle-server: runtime/oodle_server.c
static bool g_extract_shaders;  // --extract-shaders: the same file (the shader warm-up's first step on Z-A)
static const char *g_build_trees;  // --build-trees <mod>: the same file (a mod's trees made from the game's files)
static FILE *g_prepare;  // --prepare: the setup without a window (a launcher's setup step: gamesetup.h setup_prepare)
static const char *g_game;  // --game <folder or .nsp / .xci / .nup>: the game picked for --prepare (more --game: the update, the DLC)

static void boot(const char *root) {
    char exefs[1024], romfs[1024], npdm_path[1024];
    snprintf(exefs, sizeof exefs, "%s/exefs", root);
    snprintf(romfs, sizeof romfs, "%s/romfs", root);
    snprintf(npdm_path, sizeof npdm_path, "%s/main.npdm", exefs);
    if (!g_romfs_dir) g_romfs_dir = strdup(romfs);

    char why[512];
    if (!gamelib_load(root, why, sizeof why)) FATAL("%s\n", why);
    loader_load(exefs);
    if (g_oodle_server) { extern void oodle_server_install(const char *exefs); oodle_server_install(exefs); }
    if (g_extract_shaders) { extern void extract_shaders_install(const char *exefs, const char *romfs); extract_shaders_install(exefs, romfs); }
    if (g_build_trees) { extern void build_trees_install(const char *exefs, const char *mod); build_trees_install(exefs, g_build_trees); }
    { extern void libcfast_configure(void); libcfast_configure(); }  // (runtime/hle/libcfast.c)
    { extern void ngc_configure(void); ngc_configure(); }  // (runtime/services/misc.c: the SDK's profanity filter)
    { extern void settings_load(void); settings_load(); }
    if (!g_oodle_server && !g_extract_shaders && !g_build_trees) { extern void pkm_link_apply(void); pkm_link_apply(); }  // (PKHeX Link, if on: hle/pkm_link.c)
    kernel_init();
    dispatch_init();

    uint32_t stack_size = 0x100000;
    int prio = 44;
    FILE *f = fopen(npdm_path, "rb");
    if (f) {
        uint8_t meta[0x80];
        if (fread(meta, 1, sizeof meta, f) == sizeof meta && !memcmp(meta, "META", 4)) {
            prio = meta[0xE];
            stack_size = *(uint32_t *)(meta + 0x1C);
            g_system_resource_size = *(uint32_t *)(meta + 0x14);
            uint8_t aci[0x18];  // ACI0 (offset at META+0x70): the program id at +0x10 (svcGetInfo 18)
            if (!fseek(f, *(uint32_t *)(meta + 0x70), SEEK_SET) && fread(aci, 1, sizeof aci, f) == sizeof aci &&
                !memcmp(aci, "ACI0", 4))
                g_program_id = *(uint64_t *)(aci + 0x10);
        }
        fclose(f);
    }
    LOG("main thread: prio %d, stack 0x%x, program id %016llx, system resource %#llx\n", prio, stack_size,
        (unsigned long long)g_program_id, (unsigned long long)g_system_resource_size);
    if (!g_oodle_server && !g_extract_shaders && !g_build_trees) {  // (an online server account's save sync, before the game reads its save: runtime/acct.c)
        extern void acct_boot_sync(uint64_t program_id);
        acct_boot_sync(g_program_id);
        extern void pla_world_settings(void);  // (the shared world, when the launcher's Online tab has it on: hle/pla_world.c)
        pla_world_settings();
    }

    // older SDKs: nn::init::Start(thread_handle, args_region, init_sdk, init_main); newer ones (PLA) add a third
    // callback run after nnMain returns
    uint64_t start = loader_find_symbol("_ZN2nn4init5StartEmmPFvvES2_S2_");
    if (!start) start = loader_find_symbol("_ZN2nn4init5StartEmmPFvvES2_");
    if (!start) FATAL("nn::init::Start not found\n");
    uint64_t init_fn = hle_register("<rtld_init_sdk>", rtld_init_sdk);
    uint64_t main_fn = hle_register("<rtld_init_main>", rtld_init_main);
    uint64_t fini_fn = hle_register("<rtld_fini>", rtld_fini);
    KThread *t = kernel_create_main_thread(start, stack_size, prio);
    kernel_run_main(t, t->handle, 0, init_fn, main_fn, fini_fn);
}

static int g_argc;
static char **g_argv;

void rt_restart_process(int to_launcher) {
    const char *args[64];
    int n = 0;
    for (int i = 1; i < g_argc && n < 60; i++)
        if (strcmp(g_argv[i], "--play")) args[n++] = g_argv[i];
    if (!to_launcher) args[n++] = "--play";
    LOG("[restart] starting again (%s)\n", to_launcher ? "the launcher" : "the game");
    // (the launcher even with "skip the start screen" on: launcher_lg.mm)
#ifdef _WIN32
    _putenv(to_launcher ? "LARECOMP_SHOW_LAUNCHER=1" : "LARECOMP_SHOW_LAUNCHER=");
#else
    if (to_launcher) setenv("LARECOMP_SHOW_LAUNCHER", "1", 1);
    else unsetenv("LARECOMP_SHOW_LAUNCHER");
#endif
#ifdef _WIN32
    char exe[1024], cmd[8192];
    DWORD el = GetModuleFileNameA(NULL, exe, sizeof exe);
    if (!el || el >= sizeof exe) { LOG("[restart] no exe path\n"); return; }
    int k = snprintf(cmd, sizeof cmd, "\"%s\"", exe);
    for (int i = 0; i < n && k < (int)sizeof cmd - 4; i++) k += snprintf(cmd + k, sizeof cmd - k, " \"%s\"", args[i]);
    STARTUPINFOA si = {.cb = sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { LOG("[restart] CreateProcess failed (%lu)\n", GetLastError()); return; }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
#else
    char *av[66], self[4096];
    // (the program's own path - plat_exe_path: under the Linux release's launcher /proc/self/exe is its bundled loader,
    // lib/ld-linux-x86-64.so.2, and the program comes from LARECOMP_SELF; plat_exec then starts it through that loader
    // again. execv of /proc/self/exe itself would name the new process "exe".)
    if (!plat_exe_path(self, sizeof self)) snprintf(self, sizeof self, "%s", g_argv[0]);
    av[0] = self;
    // (an AppImage: the AppImage file again - this program's path is inside its mount, gone once this one exits, and
    // an update (runtime/update.c) has put the new version in the AppImage's place)
    const char *appimage = getenv("APPIMAGE");
    bool in_appimage = appimage && *appimage;
    if (in_appimage) snprintf(self, sizeof self, "%s", appimage);
    for (int i = 0; i < n; i++) av[i + 1] = (char *)args[i];
    av[n + 1] = NULL;
    pid_t pid = fork();
    if (pid == 0) {  // (a new process: this one's GPU device, audio and files close with it)
        if (in_appimage) execv(self, av);
        else plat_exec(av);  // (through the bundled loader when this one was started through it)
        av[0] = g_argv[0];
        execvp(g_argv[0], av);
        _exit(127);
    }
    if (pid < 0) { LOG("[restart] fork failed\n"); return; }
#endif
    SDL_Event q = {0};
    q.type = SDL_EVENT_QUIT;  // (this one closes the way the window's close button does)
    SDL_PushEvent(&q);
}

int main(int argc, char **argv) {
    g_argc = argc, g_argv = argv;
#if defined(__linux__) && defined(PR_SET_PTRACER)
    // A hang can be looked at while it hangs (eu-stack / gdb -p): Yama's ptrace_scope 1 lets only a debugger that
    // started the game attach; any of the user's own processes may now (LARECOMP_DEBUGGABLE=0: as the system says)
    if (!getenv("LARECOMP_DEBUGGABLE") || atoi(getenv("LARECOMP_DEBUGGABLE")) != 0) prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);
#endif
#if defined(__linux__) && defined(PR_SET_TIMERSLACK)
    // Timed sleeps wake when asked, not up to 50 us later (Linux's default timer slack, which every thread made from here
    // inherits): the present pacing's sleep lands close to the frame's time, so its last-moment spin can be short
    // (nvn/objects.c present_pace). LARECOMP_TIMER_SLACK_NS=<n>: another slack (research).
    prctl(PR_SET_TIMERSLACK, getenv("LARECOMP_TIMER_SLACK_NS") ? strtoul(getenv("LARECOMP_TIMER_SLACK_NS"), NULL, 10) : 1ul, 0, 0, 0);
#endif
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--oodle-server")) {  // (its replies use the real stdout, which plat_init points at the log)
            extern int g_oodle_out_fd;
            g_oodle_server = true;
            g_oodle_out_fd = dup(1);
            setenv("LARECOMP_LOG_STDERR", "1", 1);  // (and the player's lasrecomp.log is left alone)
        } else if (!strcmp(argv[i], "--extract-shaders")) {
            g_extract_shaders = true;
            setenv("LARECOMP_LOG_STDERR", "1", 1);
        } else if (!strcmp(argv[i], "--build-trees") && i + 1 < argc) {
            g_build_trees = argv[i + 1];
            argv[++i] = "--";  // (the mod's name: not the game root)
            setenv("LARECOMP_LOG_STDERR", "1", 1);
        } else if (!strcmp(argv[i], "--prepare")) {  // (its progress lines go to the real stdout; the log after the last run's)
            int fd = dup(1);
            g_prepare = fd >= 0 ? fdopen(fd, "w") : NULL;
            if (!g_prepare) g_prepare = stderr;  // (no stdout: into the log)
            setenv("LASRECOMP_LOG_APPEND", "1", 1);
        } else if (!strncmp(argv[i], "--game", 6) || !strncmp(argv[i], "--keys", 6)) {  // (--game <path> or --game=<path>)
            const char *v = argv[i][6] == '=' ? argv[i] + 7 : !argv[i][6] && i + 1 < argc ? argv[i + 1] : NULL;
            bool keys = argv[i][2] == 'k';
            if (!v) continue;
            if (!argv[i][6]) argv[++i] = "--";  // (the path: not the game root)
            if (keys) nxpkg_set_keys(v);  // (prod.keys for the .nsp / .xci: runtime/nxpkg.c)
            else if (!g_game) g_game = v;
            else nxpkg_add_path(v), nup_add_path(v), setup_prepare_input(v);  // (each reads its own: .nsp / .xci, .nup - runtime/nup.c; recorded for extracted.stamp)
        }
    plat_init();
#ifdef _WIN32
    setvbuf(stderr, NULL, _IONBF, 0);  // the Windows CRT treats _IOLBF as full buffering
#else
    setvbuf(stderr, NULL, _IOLBF, 0);
#endif
    const char *root = "extracted";  // (in the data root)
    bool skip_launcher = getenv("LARECOMP_NO_LAUNCHER") || getenv("LARECOMP_INPUT");  // tests boot straight in
    bool force_launcher = getenv("LARECOMP_FORCE_LAUNCHER") != NULL;  // (tests of the start screen's own steps: the shader warm-up)
    static char arg_root[1024];
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--play")) skip_launcher = true;
        else if (argv[i][0] != '-' && !realpath(argv[i], arg_root)) root = argv[i];  // (relative to where we started)
        else if (argv[i][0] != '-') root = arg_root;
    }
    rt_paths_init();  // the data root becomes the working directory (runtime/paths.h)
    if (g_prepare) exit(setup_prepare(g_game, g_prepare));
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--account")) {  // (an online server account without a window: runtime/acct.c, tests)
            extern int acct_cli(int argc, char **argv);
            exit(acct_cli(argc, argv));
        } else if (!strcmp(argv[i], "--add-to-steam")) {  // (the start screen's Add to Steam, without a window: runtime/steam_shortcut.c)
            extern int steam_shortcut_add_now(void);
            exit(steam_shortcut_add_now());
        }
    if (g_oodle_server || g_extract_shaders || g_build_trees) {  // (Legends Studio's decoder / the warm-up's extraction / a mod's trees, runtime/oodle_server.c: no window)
        boot(root);
        for (;;) SDL_Delay(1000);
    }
    {
        extern void plugins_load(void);
        plugins_load();  // (runtime/plugin.h: before the Vulkan backend, whose instance / device they may extend)
        extern void team_start(void);
        team_start();  // (teams on an online server: hle/team.c - nothing without the relay plugin's server)
    }
    { extern void discord_start(void); discord_start(); }  // (runtime/discord.c: Discord Rich Presence, if Discord runs)
    // (Legends: Arceus files of another version - set up by an older release, say - don't boot: the runtime's hooks would
    // land in other code. The start screen comes up instead and says which version is needed.)
    char boot_exefs[1100];
    snprintf(boot_exefs, sizeof boot_exefs, "%s/exefs", root);
    if (skip_launcher && game_pla_unsupported(boot_exefs)) {
        LOG("[boot] %s: Legends: Arceus, but not 1.1.1 - the start screen instead of the game\n", boot_exefs);
        skip_launcher = false;
    }
    // (a RomFS image whose tables don't find the game's own files - a base game dump the update wasn't made for: the
    // game would stop at its first file, "exception ... accessing 0" while the shaders load. The start screen says why.)
    if (skip_launcher && !strcmp(root, "extracted") && game_romfs_broken()) {
        LOG("[boot] extracted/romfs.bin: the game's files can't be found by name in it - the start screen instead of the game\n");
        skip_launcher = false;
    }
    for (bool title = !skip_launcher || force_launcher;;) {
        if (title) {  // start screen: resolution, fullscreen, anti-aliasing, translation, keys (runtime/ui/launcher_lg.mm)
            extern void discord_set_screen(int screen);
            discord_set_screen(0);
            extern void launcher_lg_run(const char *root);
            launcher_lg_run(root);
        } else {  // no start screen: the warm-up, if needed, in the background while the game runs
            extern bool warmup_needed(const char *root);
            extern void warmup_start(void);
            extern void warmup_start_background(void);
            extern int warmup_progress(int *done, int *total);
            if (warmup_needed(root)) {
                if (getenv("LARECOMP_WARMUP") && atoi(getenv("LARECOMP_WARMUP")) == 1) {  // (before the game, logged)
                    warmup_start();
                    int done, total;
                    while (warmup_progress(&done, &total) != 3) SDL_Delay(50);
                } else warmup_start_background();
            }
        }
        {
            extern void warmup_cleanup_start(void);  // (old shader caches: runtime/nvn/vulkan/warmup.c)
            warmup_cleanup_start();
        }
        {   // (a mod's trees from the game's files, once: runtime/oodle_server.c - Lush Foliage)
            extern void settings_load(void);
            settings_load();
            extern void trees_prepare(const char *root);
            trees_prepare(root);
        }
        {  // (runtime/fnhook.c: the runtime's hooks, in the address tables of the known builds)
            extern void rt_fnhook_set_build(int build);
            char exefs[1100];
            snprintf(exefs, sizeof exefs, "%s/exefs", root);
            int build = game_build(exefs);
            rt_fnhook_set_build(build);
            extern const char *g_game_version;  // (runtime/services/am.c)
            g_game_version = game_version(exefs);
            char mid[17];
            game_module_id(exefs, mid);
            if (build == GAME_BUILD_PLA_111) LOG("[boot] %s: Legends: Arceus 1.1.1 (main %s), the supported version\n", exefs, mid);
            else if (game_pla_unsupported(exefs))
                LOG("[boot] %s: Legends: Arceus, but an unsupported version (main %s) - this build needs Arceus 1.1.1 (main AEE8F150DDA1B5A8)\n", exefs, mid);
            else if (build == GAME_BUILD_OTHER) LOG("[boot] %s: not a known build (main %s)\n", exefs, mid);
        }
        { extern void fps60_configure(void); fps60_configure(); }  // (runtime/hle/fps60.c: the launcher's 60 fps option)
        {   // (runtime/hle/fps60.c: the same option, Legends: Arceus)
            extern void pla60_configure(const char *exefs);
            char exefs[1100];
            snprintf(exefs, sizeof exefs, "%s/exefs", root);
            pla60_configure(exefs);
            extern void pla_cmdpool_configure(void);  // (research: LARECOMP_PLA_CMDPOOL)
            pla_cmdpool_configure();
            extern void pla_drawdist_configure(void);  // (hle/pla_drawdist.c: Settings.detail)
            pla_drawdist_configure();
            extern void pla_wide_configure(void);  // (hle/pla_wide.c: Settings.ultrawide's camera)
            pla_wide_configure();
        }
        { extern void wildbattle_configure(void); wildbattle_configure(); }  // (runtime/hle/wildbattle.c: the wild battles option)
        { extern void plugins_game_start(void); plugins_game_start(); }  // (runtime/plugin.h: the runtime's hooks are set)
        { extern void discord_set_screen(int screen); discord_set_screen(1); }
        boot(root);
        int kind = ui_run();  // window and input on the main thread; returns when a reboot is requested
        teardown();
        title = kind == RT_REBOOT_TITLE;
    }
}
