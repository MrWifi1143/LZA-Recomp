// Ultrawide (Settings.ultrawide, Aspect ratio "Fill the window"): Legends: Arceus' scene camera made as wide as the
// image. With a window wider than 16:9 the render targets take the window's shape (nvn/output_scale.c: g_wide_aspect,
// the image's aspect, 0 while it is 16:9) and the interface stays in a centred 16:9 box (nvn/vulkan/exec.c draw_);
// the camera keeps its vertical field of view and sees as much more to the sides (Hor+). A window taller than 16:9
// (16:10: Steam Deck, laptops) is filled too: the camera keeps its horizontal field of view instead and sees more above
// and below (Vert+) - the vertical field of view it is given after the update is widened to match (vert_plus), the
// game's own put back before the next update (its zoom, cutscenes' lenses: the game's value goes on changing).
//
// The render camera's update 0x7002994b70 (x0 = the camera; twice a frame; the one LegendsVR drives) keeps the vertical
// field of view at +0x23c (radians) and the aspect at +0x240; the projection is made from them later in the frame (the
// matrix it holds at +0x2b0 is rebuilt, writing it does nothing). The game's own aspect is 16:9: it is replaced before
// the update and again after it (the update may set it again) - on a camera whose aspect is 16:9 or the one put there
// before (a window resized: the new shape; ultrawide off: 16:9 again); any other shape is the game's and stays. What
// is drawn is chosen from the projection too: nothing at the new sides is left out (looked at turning in the field).
// A VR plugin's shape (plugin.h set_render_shape): the plugin sets the camera itself.
// The update's hook is this one: hle/warp.c's (LARECOMP_WARP / LARECOMP_LIVE) runs from it.
#include <math.h>

#include "../gameui.h"
#include "../hle.h"
#include "../nvn/output_scale.h"

void rt_register_fnhook_at(uint64_t addr, int (*fn)(Cpu *c, uint64_t addr));
void rt_call_original(Cpu *c, uint64_t addr);
int warp_cam_hook(Cpu *c, uint64_t addr);  // (hle/warp.c)

#define PLA_CAM_UPDATE 0x7002994b70ull
#define CAM_FOV 0x23c
#define CAM_ASPECT 0x240

static float g_put;  // the aspect last put in a camera (0: none)

// Vert+ (a screen taller than 16:9): the vertical field of view each camera had from the game, and the one put there
typedef struct { uintptr_t cam; float game, ours; } TallFov;
static TallFov g_tall[8];
static TallFov *tall_of(uintptr_t cam, bool add) {
    for (int i = 0; i < 8; i++) if (g_tall[i].cam == cam) return &g_tall[i];
    if (!add) return NULL;
    for (int i = 0; i < 8; i++) if (!g_tall[i].cam) { g_tall[i].cam = cam; return &g_tall[i]; }
    g_tall[0].cam = cam;
    return &g_tall[0];
}
static void tall_before(float *cam) {  // the game's own field of view back (if it is still ours)
    TallFov *t = tall_of((uintptr_t)cam, false);
    if (t && fabsf(cam[CAM_FOV / 4] - t->ours) < 1e-6f) cam[CAM_FOV / 4] = t->game;
    if (t) t->cam = 0;
}
static void tall_after(float *cam, float want) {  // taller than 16:9: as wide as the game's at 16:9, so higher
    if (!(want > 0 && want < 16.0f / 9.0f * 0.995f)) return;
    float f = cam[CAM_FOV / 4];
    if (!(f > 0.01f && f < 3.0f)) return;
    float g = 2.0f * atanf(tanf(f * 0.5f) * (16.0f / 9.0f) / want);
    TallFov *t = tall_of((uintptr_t)cam, true);
    t->game = f, t->ours = g;
    cam[CAM_FOV / 4] = g;
}

static bool widen(float *a, float want) {  // (want 0: the game's 16:9)
    bool ours = fabsf(*a - 16.0f / 9.0f) < 0.002f || (g_put > 0 && fabsf(*a - g_put) < 0.002f);
    if (!ours) return false;
    *a = want > 0 ? want : 16.0f / 9.0f;
    return true;
}

static int cam_hook(Cpu *c, uint64_t addr) {
    warp_cam_hook(c, addr);
    extern volatile float g_plugin_render_shape;  // (runtime/plugin.c)
    float want = g_wide_aspect;
    if (g_plugin_render_shape > 0 || (!want && !g_put)) return 0;
    float *cam = (float *)(uintptr_t)c->x[0], *a = cam + CAM_ASPECT / 4;
    tall_before(cam);
    if (!widen(a, want)) return 0;
    rt_call_original(c, addr);
    widen(a, want);
    tall_after(cam, want);
    static float logged;
    if (want != logged) {
        gameui_set_screen(want > 0 ? want / (16.0f / 9.0f) : 1.0f);  // (the HUD at the real edges: hle/gameui.c)
        if (want) LOG("[wide] scene camera aspect %.4f (16:9 x %.3f; field of view %.1f degrees high%s)\n", want, want / (16.0f / 9.0f),
                      cam[CAM_FOV / 4] * 57.29578f, want < 16.0f / 9.0f ? ", taller: Vert+" : "");
        else LOG("[wide] scene camera aspect 16:9 again\n");
        logged = want;
    }
    if (want) g_put = want;  // (kept after ultrawide ends: every camera that had it gets 16:9 back)
    return 1;
}

// The interface's layouts (runtime/gameui.h, hle/gameui.c): nn::ui2d in 1.1.1 (its class tables found by their RTTI
// names, N2nn4ui2d4PaneE...; Calculate / Draw the Layout table's slots 21 / 12). Its DrawInfo doesn't say the target's
// size: the whole interface is drawn for 1920 x 1080 (the runtime fits it to the image) - the screen's shape comes from
// the camera hook above.
static void pla_gameui_init(void) {
    static const GameUiGame g = {
        .game = "pla", .layout_calc = 0x7000134e38ull, .layout_draw = 0x70001353e0ull,
        .lay_name = 0x30, .di_proj = 0x10, .di_target = 0,
        .vt = {0x700404be40ull, 0x700404c0a0ull, 0x700404c2e8ull, 0x700404c648ull, 0x700404bf78ull, 0x700404b3d8ull,
               0x700404b248ull, 0, 0x700404b510ull},
        .pane_draw = 0x7000143ed8ull,
    };
    gameui_init(&g);
}

void pla_wide_configure(void) {
    rt_register_fnhook_at(PLA_CAM_UPDATE, cam_hook);
    pla_gameui_init();
}
