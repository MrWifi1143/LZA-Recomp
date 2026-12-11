// In-game overlay (Dear ImGui on the Vulkan renderer; input fed from SDL events): the "close the game?" question
// (Esc, F1 or Minus + Plus on a controller), the name entry the game asks for (runtime/hle/swkbd.c), the FPS counter
// and the controller's finger on the touch screen (runtime/hle/input.c). Everything else is set on the start screen
// (runtime/ui/launcher_lg.mm).
//
// Threads: SDL events arrive on the main thread and are queued; the overlay is laid out and drawn on the render
// thread inside backend_present, after the game image, into the same window image.
#include <SDL3/SDL.h>
#include <math.h>
#include <pthread.h>
#include <atomic>
#include <vector>

#include "imgui.h"
#include "imgui_impl_vulkan.h"
#include "osk.h"
extern "C" bool vk_imgui_backend_init(void);  // runtime/nvn/vulkan/imgui_glue.cpp
extern "C" double vk_gpu_ms(void);            // nvn/vulkan/exec.c: GPU time per frame (the FPS counter: if it is well below
                                              // the frame time, the GPU isn't what limits the frame rate)

extern "C" {
#include "../hle.h"
#include "../settings.h"
#include "menu.h"
#include "../paths.h"
#include "../bubble.h"
#include "../team.h"
#include "../update.h"
void input_reset(void);
bool input_finger_cursor(float *x, float *y, bool *down);  // runtime/hle/input.c
bool input_mouse_cursor(float *x, float *y);               // runtime/hle/input.c (our pointer in a game menu)
int bind_in_menu(void);                                    // runtime/hle/bindings.c (one of the game's menus is up)
void input_rec_text(const char *text);                   // (LARECOMP_REC / LARECOMP_REPLAY: the names typed)
bool input_replay_text(char *out, int cap);
uint64_t renderer_game_frame(void);  // runtime/nvn: presents the game has made (the fps counter)
}

// ------------------------------------------------------------------ language
// The overlay speaks English, Portuguese or Russian (issue #1), from the system's language; LARECOMP_LANG=en|pt|ru
// chooses. The launcher has its own strings (runtime/ui/launcher_lg.mm).
static int g_mlang;  // 0 English, 1 Portuguese, 2 Russian
static void pick_menu_language(void) {
    const char *e = getenv("LARECOMP_LANG"), *lang = e && *e ? e : "";
    SDL_Locale **l = NULL;
    int n = 0;
    if (!*lang && (l = SDL_GetPreferredLocales(&n)) && n > 0 && l[0]->language) lang = l[0]->language;
    g_mlang = !strncmp(lang, "pt", 2) ? 1 : !strncmp(lang, "ru", 2) ? 2 : 0;
    SDL_free(l);
}
#define M(en, pt, ru) (g_mlang == 2 ? (ru) : g_mlang == 1 ? (pt) : (en))

// ------------------------------------------------------------------ state shared with the main thread
static std::atomic<bool> g_open{false};  // the "close the game?" question is up
static std::atomic<bool> g_want_fullscreen_apply{false};
extern "C" void menu_apply_fullscreen(void) { g_want_fullscreen_apply.store(true); }  // (g_settings.fullscreen, set elsewhere)

struct QEvent {
    enum { KEY, ANALOG, MOUSE_POS, MOUSE_BUTTON, WHEEL, TEXT } kind;
    ImGuiKey key;
    bool down;
    float value, x, y;
    int button;
    char text[32];
};
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static std::vector<QEvent> q_events;
static float g_pixel_density = 1;

static void push(const QEvent &e) {
    pthread_mutex_lock(&q_lock);
    q_events.push_back(e);
    pthread_mutex_unlock(&q_lock);
}

bool menu_is_open(void) { return g_open.load(); }
static void set_open(bool open) {
    if (open == g_open.load()) return;
    g_open.store(open);
    input_reset();  // nothing held while the question had focus leaks into the game
    if (!open) settings_save();
}
extern "C" void menu_test_open(void) { set_open(true); }  // (LARECOMP_MENU_AT: runtime/nvn/vulkan/device.c)

static ImGuiKey key_from_scancode(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_UP: return ImGuiKey_UpArrow;
    case SDL_SCANCODE_DOWN: return ImGuiKey_DownArrow;
    case SDL_SCANCODE_LEFT: return ImGuiKey_LeftArrow;
    case SDL_SCANCODE_RIGHT: return ImGuiKey_RightArrow;
    case SDL_SCANCODE_RETURN: return ImGuiKey_Enter;
    case SDL_SCANCODE_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDL_SCANCODE_SPACE: return ImGuiKey_Space;
    case SDL_SCANCODE_TAB: return ImGuiKey_Tab;
    case SDL_SCANCODE_BACKSPACE: return ImGuiKey_Backspace;
    case SDL_SCANCODE_DELETE: return ImGuiKey_Delete;
    case SDL_SCANCODE_HOME: return ImGuiKey_Home;
    case SDL_SCANCODE_END: return ImGuiKey_End;
    case SDL_SCANCODE_LSHIFT: return ImGuiKey_LeftShift;
    case SDL_SCANCODE_RSHIFT: return ImGuiKey_RightShift;
    case SDL_SCANCODE_LCTRL: return ImGuiKey_LeftCtrl;
    case SDL_SCANCODE_RCTRL: return ImGuiKey_RightCtrl;
    case SDL_SCANCODE_A: return ImGuiKey_A;
    case SDL_SCANCODE_C: return ImGuiKey_C;
    case SDL_SCANCODE_V: return ImGuiKey_V;
    case SDL_SCANCODE_X: return ImGuiKey_X;
    case SDL_SCANCODE_Z: return ImGuiKey_Z;
    default: return ImGuiKey_None;
    }
}

// Nintendo layout: the right face button (A) confirms, the bottom one (B) goes back.
static ImGuiKey key_from_pad(Uint8 b) {
    switch (b) {
    case SDL_GAMEPAD_BUTTON_EAST: return ImGuiKey_GamepadFaceDown;   // activate
    case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceRight; // cancel / back
    case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
    case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

// ---- software keyboard (runtime/hle/swkbd.c: the game's name entry) ------------------------------------------
// The game thread waits in menu_keyboard_run (re-presenting the last frame); this dialog takes the text: typed
// directly when the player last used a keyboard, an on-screen keyboard (d-pad + A, B deletes, Start / + OK) when
// they last used a controller.
static std::atomic<int> g_kbd{0};  // 1 open, 2 confirmed, 3 cancelled
static std::atomic<bool> g_last_pad{false};
static char g_kbd_text[512];  // (a script's text prompt may take up to 120 characters: menu_text_prompt)
static int g_kbd_max = 8;
static char g_kbd_title[256];  // (the game's heading for it: swkbd.c)
static std::atomic<bool> g_kbd_script{false};  // (the dialog is a script's text prompt: menu_text_prompt, not the game's)
static bool capturing() { return g_open.load() || g_kbd.load() == 1; }
extern "C" bool scriptinput_grabbed(void);  // (runtime/hle/scriptinput.c: a script's menu has the input)
// The game gets no input while this is true (runtime/hle/input.c): the question or the name entry is up.
extern "C" bool menu_input_captured(void) { return capturing(); }

bool menu_handle_event(const SDL_Event *e) {
    static bool back_down, start_down;
    if (e->type == SDL_EVENT_KEY_DOWN) g_last_pad = false;
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) g_last_pad = true;
    bool typing = g_kbd.load() == 1;  // (the name entry: keys are text, not shortcuts)
    if (typing && e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {  // Enter confirms, Esc cancels
        if (e->key.scancode == SDL_SCANCODE_RETURN || e->key.scancode == SDL_SCANCODE_KP_ENTER) { g_kbd = 2; return true; }
        if (e->key.scancode == SDL_SCANCODE_ESCAPE) { g_kbd = 3; return true; }
    }
    if (typing && e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e->gbutton.button == SDL_GAMEPAD_BUTTON_START) {
        g_kbd = 2;
        return true;
    }
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
        // (Esc in one of the game's menus is the game's: back - g_bind_menu; F1 opens this anywhere)
        if (!e->key.repeat && (e->key.scancode == SDL_SCANCODE_F1 ||
                               (e->key.scancode == SDL_SCANCODE_ESCAPE && !g_open.load() && !(scriptinput_grabbed() && !typing) && !bind_in_menu()))) {
            if (!typing) set_open(!g_open.load());  // (Esc with the question up goes to it below: "Não")
            return true;
        }
        if (!e->key.repeat && (e->key.scancode == SDL_SCANCODE_F11 ||
                               (e->key.scancode == SDL_SCANCODE_RETURN && (e->key.mod & (SDL_KMOD_ALT | SDL_KMOD_GUI))))) {
            g_settings.fullscreen = !g_settings.fullscreen;
            g_want_fullscreen_apply.store(true);
            settings_save();
            return true;
        }
        /* fallthrough */
    case SDL_EVENT_KEY_UP: {
        if (!capturing()) return false;
        bool down = e->type == SDL_EVENT_KEY_DOWN;
        if (down && e->key.scancode == SDL_SCANCODE_ESCAPE) {
            QEvent q = {};
            q.kind = QEvent::KEY; q.key = ImGuiKey_Escape; q.down = true; push(q);
            q.down = false; push(q);
            return true;
        }
        ImGuiKey k = key_from_scancode(e->key.scancode);
        if (k != ImGuiKey_None) { QEvent q = {}; q.kind = QEvent::KEY; q.key = k; q.down = down; push(q); }
        return true;
    }
    case SDL_EVENT_TEXT_INPUT:
        if (!capturing()) return false;
        { QEvent q = {}; q.kind = QEvent::TEXT; strlcpy(q.text, e->text.text, sizeof q.text); push(q); }
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        bool down = e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_BACK) back_down = down;
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_START) start_down = down;
        if (down && !typing && ((back_down && start_down) || e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE)) {
            set_open(!g_open.load());
            return true;
        }
        if (!capturing()) return false;
        ImGuiKey k = key_from_pad(e->gbutton.button);
        if (k != ImGuiKey_None) { QEvent q = {}; q.kind = QEvent::KEY; q.key = k; q.down = down; push(q); }
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        if (!capturing()) return false;
        float v = e->gaxis.value / 32767.0f;
        QEvent q = {};
        q.kind = QEvent::ANALOG;
        switch (e->gaxis.axis) {
        case SDL_GAMEPAD_AXIS_LEFTX:
            q.key = ImGuiKey_GamepadLStickLeft; q.value = v < -0.3f ? -v : 0; push(q);
            q.key = ImGuiKey_GamepadLStickRight; q.value = v > 0.3f ? v : 0; push(q);
            break;
        case SDL_GAMEPAD_AXIS_LEFTY:
            q.key = ImGuiKey_GamepadLStickUp; q.value = v < -0.3f ? -v : 0; push(q);
            q.key = ImGuiKey_GamepadLStickDown; q.value = v > 0.3f ? v : 0; push(q);
            break;
        default: break;
        }
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION:
        if (!capturing()) return false;
        { QEvent q = {}; q.kind = QEvent::MOUSE_POS; q.x = e->motion.x * g_pixel_density; q.y = e->motion.y * g_pixel_density; push(q); }
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
        if (!capturing()) return false;
        {
            QEvent q = {};
            q.kind = QEvent::MOUSE_BUTTON;
            q.button = e->button.button == SDL_BUTTON_LEFT ? 0 : e->button.button == SDL_BUTTON_RIGHT ? 1 : 2;
            q.down = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            push(q);
        }
        return true;
    case SDL_EVENT_MOUSE_WHEEL:
        if (!capturing()) return false;
        { QEvent q = {}; q.kind = QEvent::WHEEL; q.x = e->wheel.x; q.y = e->wheel.y; push(q); }
        return true;
    default:
        return false;
    }
}

void menu_apply_window_requests(void *win) {
    SDL_Window *w = (SDL_Window *)win;
    g_pixel_density = SDL_GetWindowPixelDensity(w);
    static bool text_input;
    bool want_text = capturing();
    if (want_text != text_input) {
        if (want_text) SDL_StartTextInput(w);
        else SDL_StopTextInput(w);
        text_input = want_text;
    }
    static bool first = true;
    if (first || g_want_fullscreen_apply.exchange(false)) {
        first = false;
        bool ok = SDL_SetWindowFullscreen(w, g_settings.fullscreen);
        LOG("[window] fullscreen %d: %s (%s)\n", g_settings.fullscreen, ok ? "asked" : SDL_GetError(), SDL_GetCurrentVideoDriver());
    }
}

// ------------------------------------------------------------------ render thread
static bool g_inited;
static ImGuiContext *g_ctx;  // ours: the start screen has its own context
static ImFont *g_font, *g_font_big;  // the FPS counter and the name entry
static ImFont *g_menu_font;          // the "close the game?" question (Baloo 2, as on the start screen)

static void style_init(void) {
    ImGuiStyle &s = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    s.WindowRounding = 14; s.FrameRounding = 8; s.GrabRounding = 8;
    s.WindowPadding = ImVec2(28, 24); s.FramePadding = ImVec2(14, 8); s.ItemSpacing = ImVec2(14, 12);
    s.WindowBorderSize = 0;
    ImVec4 *c = s.Colors;
    ImVec4 gold(0.93f, 0.76f, 0.33f, 1), green(0.15f, 0.36f, 0.25f, 1);
    c[ImGuiCol_WindowBg] = ImVec4(0.06f, 0.09f, 0.08f, 0.94f);
    c[ImGuiCol_PopupBg] = ImVec4(0.07f, 0.10f, 0.09f, 0.98f);
    c[ImGuiCol_Text] = ImVec4(0.96f, 0.94f, 0.88f, 1);
    c[ImGuiCol_TextDisabled] = ImVec4(0.62f, 0.64f, 0.58f, 1);
    c[ImGuiCol_FrameBg] = ImVec4(0.13f, 0.19f, 0.16f, 1);
    c[ImGuiCol_FrameBgHovered] = green;
    c[ImGuiCol_FrameBgActive] = ImVec4(0.19f, 0.45f, 0.31f, 1);
    c[ImGuiCol_Button] = ImVec4(0.14f, 0.22f, 0.18f, 1);
    c[ImGuiCol_ButtonHovered] = green;
    c[ImGuiCol_ButtonActive] = ImVec4(0.21f, 0.50f, 0.34f, 1);
    c[ImGuiCol_NavCursor] = gold;
}

// scripts' overlay (runtime/ui/hud.mm): their fonts, draw list and the frame's size
void hud_fonts_merge(ImGuiIO &io, ImFont *into, float size);
void hud_fonts_ready(ImFont *font, ImFont *big);
bool hud_wanted(void);
void hud_frame_size(float w, float h);
void hud_render(ImGuiIO &io, float scale);
void hud_render_stats(uint64_t bubbles_ns, uint64_t hud_ns, uint64_t all_ns, int vertices, bool menu);

static void init(void) {
    IMGUI_CHECKVERSION();
    pick_menu_language();
    g_ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.IniFilename = NULL;
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    static const ImWchar ranges[] = {0x20, 0xFF, 0x400, 0x45F, 0x2010, 0x205E, 0x20AC, 0x20AC, 0x2122, 0x2122, 0};  // (Latin-1:
    // Portuguese accents; Cyrillic; dashes, quotes, ellipsis, euro)
    const char *paths[] = {"C:/Windows/Fonts/segoeui.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                           "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"};
    for (const char *p : paths) {
        if (FILE *f = fopen(p, "rb")) fclose(f);  // a missing file is an assertion in ImGui, not a NULL return
        else continue;
        g_font = io.Fonts->AddFontFromFileTTF(p, 34, &cfg, ranges);
        g_font_big = io.Fonts->AddFontFromFileTTF(p, 56, &cfg, ranges);
        break;
    }
    hud_fonts_merge(io, g_font, 34);  // (Japanese / Chinese and emoji for scripts' text and speech bubbles: runtime/ui/hud.mm)
    char baloo[1024];
    if (rt_resource("Baloo2-SemiBold.ttf", "third_party/fonts/Baloo2/Baloo2-SemiBold.ttf", baloo, sizeof baloo))
        g_menu_font = io.Fonts->AddFontFromFileTTF(baloo, 39, &cfg, ranges);
    if (!g_font) g_font = io.Fonts->AddFontDefault();
    if (!g_font_big) g_font_big = g_font;
    if (!g_menu_font) g_menu_font = g_font;
    style_init();
    vk_imgui_backend_init();
    g_inited = true;
}

static void drain_events(ImGuiIO &io) {
    pthread_mutex_lock(&q_lock);
    std::vector<QEvent> ev;
    ev.swap(q_events);
    pthread_mutex_unlock(&q_lock);
    for (const QEvent &q : ev) {
        switch (q.kind) {
        case QEvent::KEY: io.AddKeyEvent(q.key, q.down); break;
        case QEvent::ANALOG: io.AddKeyAnalogEvent(q.key, q.value > 0.1f, q.value); break;
        case QEvent::MOUSE_POS: io.AddMousePosEvent(q.x, q.y); break;
        case QEvent::MOUSE_BUTTON: io.AddMouseButtonEvent(q.button, q.down); break;
        case QEvent::WHEEL: io.AddMouseWheelEvent(q.x, q.y); break;
        case QEvent::TEXT: io.AddInputCharactersUTF8(q.text); break;
        }
    }
}

// Reboot (runtime/main.c): the game is gone - the question and the name entry close; the ImGui context stays.
RT_ON_RESET(menu_reset) {
    set_open(false);
    g_kbd = 0;
    g_kbd_script = false;
    osk_cancel();
    pthread_mutex_lock(&q_lock);
    q_events.clear();
    pthread_mutex_unlock(&q_lock);
}

static void keyboard_draw(ImGuiIO &io, float scale) {
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 120));
    float w = fminf(io.DisplaySize.x * 0.9f, 1100 * scale);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, 0), ImGuiCond_Always);
    ImGui::Begin("##kbd", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PushFont(g_font_big);
    ImGui::TextColored(ImVec4(0.93f, 0.76f, 0.33f, 1), "%s", g_kbd_title[0] ? g_kbd_title : M("Enter a name", "Digite o nome", "Введите имя"));
    ImGui::PopFont();
    static bool was_open, was_pad;
    bool pad = g_last_pad.load(), appearing = !was_open || pad != was_pad;  // (switching device: focus the new one)
    was_open = true, was_pad = pad;
    if (!pad) {  // keyboard: type straight into the field
        if (appearing) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1);
        ImGui::PushFont(g_font_big);
        ImGui::InputText("##name", g_kbd_text, (size_t)(g_kbd_max * 4 + 1 < (int)sizeof g_kbd_text ? g_kbd_max * 4 + 1 : sizeof g_kbd_text),
                         ImGuiInputTextFlags_CallbackCharFilter,
                         [](ImGuiInputTextCallbackData *d) -> int { return d->EventChar < 0x20 ? 1 : 0; });
        ImGui::PopFont();
        if ((int)strlen(g_kbd_text) > g_kbd_max) g_kbd_text[g_kbd_max] = 0;
        ImGui::TextDisabled("%s      (%d / %d)", M("Enter  confirms      Esc  cancels", "Enter  confirma      Esc  cancela",
                                                   "Enter  готово      Esc  отмена"),
                            (int)strlen(g_kbd_text), g_kbd_max);
    } else {  // controller: on-screen keyboard (osk.mm)
        int r = osk_keys(g_kbd_text, sizeof g_kbd_text, g_kbd_max, appearing, scale, g_font_big);
        if (r) g_kbd = r > 0 ? 2 : 3;  // (Start / + confirms in menu_handle_event too)
    }
    ImGui::End();
    if (g_kbd.load() != 1) was_open = false;
}

// The next name / code entry answered at once with this (runtime/hle/pla_world.c: the walk-up trade's Link Code)
extern "C" char g_kbd_auto_once[32];
char g_kbd_auto_once[32];

// Game thread (runtime/hle/swkbd.c): show the dialog, re-present the last frame until it's answered.
// Returns 1 confirmed (out = text, UTF-8), 0 cancelled.
extern "C" int menu_keyboard_run(const char *initial, int max_len, const char *title, char *out, int cap) {
    extern void backend_represent(void);
    snprintf(g_kbd_text, sizeof g_kbd_text, "%s", initial ? initial : "");
    snprintf(g_kbd_title, sizeof g_kbd_title, "%s", title ? title : "");
    g_kbd_max = max_len > 0 && max_len < (int)sizeof g_kbd_text / 4 ? max_len : 8;
    input_reset();
    g_kbd = 1;
    // (test) LARECOMP_KBD_AUTO=<text>: answer at once
    if (g_kbd_auto_once[0]) { snprintf(g_kbd_text, sizeof g_kbd_text, "%s", g_kbd_auto_once); g_kbd_auto_once[0] = 0; g_kbd = 2; }
    // (test) LARECOMP_KBD_AUTO=@: answer at once with the text it opened with (a Discord invite's Link Code)
    else if (getenv("LARECOMP_KBD_AUTO") && !strcmp(getenv("LARECOMP_KBD_AUTO"), "@")) g_kbd = 2;
    // (test) LARECOMP_KBD_AUTO=/path: answer at once with that file's first line, read now (a Private Battle's passcode,
    // known only once the other copy's room is up)
    else if (getenv("LARECOMP_KBD_AUTO") && getenv("LARECOMP_KBD_AUTO")[0] == '/') {
        FILE *f = fopen(getenv("LARECOMP_KBD_AUTO"), "r");
        if (f && fgets(g_kbd_text, sizeof g_kbd_text, f)) g_kbd_text[strcspn(g_kbd_text, "\r\n")] = 0, g_kbd = 2;
        if (f) fclose(f);
    }
    else if (getenv("LARECOMP_KBD_AUTO")) { snprintf(g_kbd_text, sizeof g_kbd_text, "%s", getenv("LARECOMP_KBD_AUTO")); g_kbd = 2; }
    else if (input_replay_text(g_kbd_text, (int)sizeof g_kbd_text)) g_kbd = 2;  // (LARECOMP_REPLAY: the recorded name)
    while (g_kbd.load() == 1 && !g_rt_unwind) {  // ~60 Hz (a reboot cancels)
        uint64_t t0 = SDL_GetTicks();
        backend_represent();
        uint64_t dt = SDL_GetTicks() - t0;
        if (dt < 16) SDL_Delay((uint32_t)(16 - dt));
    }
    bool ok = g_kbd.load() == 2 && g_kbd_text[0];
    if (ok) snprintf(out, cap, "%s", g_kbd_text);
    if (ok) input_rec_text(g_kbd_text);  // (LARECOMP_REC)
    g_kbd = 0;
    input_reset();
    return ok;
}

// The Team panel (from "Leave the game?" > Team, on an online server with teams - runtime/team.h, hle/team.c): make a
// team, join one with its code (the name entry's keyboard / on-screen keyboard), see who is in it, hand the lead over,
// leave. In a team the leader's mission is shared (the HUD's SHARING line) and Link Codes / passcodes are filled in.
extern "C" int menu_text_prompt(const char *title, const char *text, int max_chars);
extern "C" int menu_text_prompt_poll(char *out, int cap);
static bool g_team_view;
static int g_team_kbd;  // (1: the code being typed)
static void team_draw(ImGuiIO &io, float scale) {
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 110));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::Begin("##team", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                     ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PushFont(g_menu_font);
    float bw = 260 * scale;
    TeamView tv;
    uint64_t self = 0;
    int n = team_ui_get(&tv, &self);
    static bool focus;
    if (!focus) { ImGui::SetKeyboardFocusHere(); focus = true; }
    bool back = false;
    if (n <= 0) {
        ImGui::TextUnformatted("Team");
        ImGui::TextDisabled("%s", "Up to 4 players: trade and battle without typing codes, and the leader's mission is shared.");
        ImGui::Spacing();
        if (ImGui::Button("Make a team", ImVec2(bw, 0))) team_ui_make();
        ImGui::SameLine();
        if (ImGui::Button("Join a team...", ImVec2(bw, 0))) {
            if (menu_text_prompt("Your teammate's team code (6 letters)", "", 6)) g_team_kbd = 1;
        }
    } else {
        bool lead = false;
        for (int i = 0; i < n && i < 4; i++) lead |= tv.id[i] == self && tv.lead[i];
        ImGui::Text("Team %s", tv.code);
        ImGui::TextDisabled("%s", "Teammates join with this code (Team > Join a team).");
        ImGui::Spacing();
        for (int i = 0; i < n && i < 4; i++) {
            ImGui::PushID(i);
            ImGui::Text("%s%s%s", tv.name[i], tv.lead[i] ? "  (leader)" : "", tv.id[i] == self ? "  - you" : "");
            if (lead && tv.id[i] != self) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Make leader")) team_ui_lead(tv.id[i]);
            }
            ImGui::PopID();
        }
        ImGui::Spacing();
        ImGui::TextDisabled("%s", lead ? "You lead: your mission is shared with the team." :
                                          "The leader's mission is shared: help out for its rewards; if you're at the same\n"
                                          "step of the same mission, yours moves on too (catch / defeat / collect / reach).");
        if (ImGui::Button("Leave the team", ImVec2(bw, 0))) team_ui_leave();
        ImGui::SameLine();
    }
    if (ImGui::Button("Back", ImVec2(n > 0 ? bw : 2 * bw + ImGui::GetStyle().ItemSpacing.x, 0))) back = true;
    if (g_team_kbd) {  // (the code typed)
        char code[64];
        int r = menu_text_prompt_poll(code, sizeof code);
        if (r != 0) {
            g_team_kbd = 0;
            if (r == 1) team_ui_join(code);
        }
    }
    const char *e = team_ui_error();
    static char err[160];
    static uint64_t err_until;
    if (e[0]) snprintf(err, sizeof err, "%s", e), err_until = SDL_GetTicks() + 5000;
    if (SDL_GetTicks() < err_until) ImGui::TextColored(ImVec4(1, 0.6f, 0.4f, 1), "%s", err);
    if (back || (!g_team_kbd && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))) {
        g_team_view = false;
        focus = false;
    }
    ImGui::PopFont();
    ImGui::End();
}

// The leader's shared mission (hle/team.c team_hud): a box at the top middle - "SHARING", whose mission and its
// objective, and how it stands for us
static void share_hud_draw(ImGuiIO &io, float scale) {
    char title[160], text[220], own[120];
    if (!team_hud(title, sizeof title, text, sizeof text, own, sizeof own)) return;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, 12 * scale), 0, ImVec2(0.5f, 0));  // (top middle: both games'
    ImGui::SetNextWindowBgAlpha(0.55f);                                                         //  maps are in the corners)
    ImGui::Begin("##share", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                      ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1), "SHARING");
    ImGui::SameLine();
    ImGui::TextUnformatted(title);
    ImGui::TextUnformatted(text);
    ImGui::TextDisabled("%s", own);
    ImGui::End();
}

// "Leave the game?" (Esc, F1, Minus+Plus): back to the game's title screen or to the launcher (the program starts
// again: main.c rt_restart_process), or quit. "Keep playing" has the focus first (Enter / A by reflex keeps
// playing); B / Esc keep playing too.
static void quit_draw(ImGuiIO &io, float scale) {
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 110));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::Begin("##quit", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                     ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PushFont(g_mlang == 2 ? g_font : g_menu_font);  // (Baloo has no Cyrillic: Segoe UI for Russian)
    ImGui::TextUnformatted(M("Leave the game?", "Sair do jogo?", "Выйти из игры?"));
    ImGui::TextDisabled("%s", M("Progress since the last save will be lost.", "O progresso desde o último save será perdido.",
                                "Прогресс после последнего сохранения будет потерян."));
    ImGui::Spacing();
    float bw = 220 * scale;
    static bool focus_no;
    bool keep = false;
    if (!focus_no) { ImGui::SetKeyboardFocusHere(); focus_no = true; }
    keep = ImGui::Button(M("Keep playing", "Continuar jogando", "Продолжить игру"), ImVec2(bw, 0));
    ImGui::SameLine();
    if (ImGui::Button(M("Title screen", "Tela de título", "Титульный экран"), ImVec2(bw, 0))) {
        settings_save();
        rt_restart_process(0);
        keep = true;
    }
    if (ImGui::Button(M("Launcher", "Launcher", "Лаунчер"), ImVec2(bw, 0))) {
        settings_save();
        rt_restart_process(1);
        keep = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(M("Quit", "Fechar o jogo", "Закрыть игру"), ImVec2(bw, 0))) {
        settings_save();
        SDL_Event q = {};
        q.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&q);
    }
    if (team_ui_available()) {  // (an online server with teams: hle/team.c)
        ImGui::Spacing();
        if (ImGui::Button("Team...", ImVec2(2 * bw + ImGui::GetStyle().ItemSpacing.x, 0))) g_team_view = true;
    }
    if (keep || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        set_open(false);
        focus_no = false;
    }
    ImGui::PopFont();
    ImGui::End();
}

// A short notice in the corner for a few seconds (the screenshot key: runtime/nvn/vulkan/device.c). Any thread.
static char g_notice[320];
static std::atomic<uint64_t> g_notice_until{0};
extern "C" void menu_notice_for(const char *text, unsigned ms) {
    snprintf(g_notice, sizeof g_notice, "%s", text);
    g_notice_until.store(SDL_GetTicks() + ms);
}
extern "C" void menu_notice(const char *text) { menu_notice_for(text, 2500); }

// A newer release, when the launcher was skipped (its update line never showed): once, 15 s into the game, for 12 s -
// the update itself is a click in the launcher ("Leave the game?" -> Launcher)
extern "C" bool g_launcher_skipped;  // (ui/launcher_lg.mm)
static void update_notice_once(void) {
    static uint64_t first;
    static bool told;
    if (told || !g_launcher_skipped) return;
    uint64_t now = SDL_GetTicks();
    if (!first) first = now;
    if (now - first < 15000 || update_state() != UPD_AVAILABLE) return;
    told = true;
    char t[192];
    snprintf(t, sizeof t, M("%s %s is out - update from the launcher (Esc -> Launcher)",
                            "%s %s saiu - atualize pelo launcher (Esc -> Launcher)",
                            "Вышла версия %s %s - обновите в лаунчере (Esc -> Лаунчер)"),
             RT_APP_NAME, update_version());
    menu_notice_for(t, 12000);
    fprintf(stderr, "[update] told in the game: %s\n", t);
}

// A script's text prompt (the mod API's text_prompt: Lua input.text): the name entry's dialog - typed with a keyboard,
// the on-screen keyboard with a controller - without holding the game up. 1 opened, 0 busy (another one is up).
extern "C" int menu_text_prompt(const char *title, const char *text, int max_chars) {
    int idle = 0;
    if (!g_kbd.compare_exchange_strong(idle, 4)) return 0;  // (4: being set up)
    snprintf(g_kbd_text, sizeof g_kbd_text, "%s", text ? text : "");
    snprintf(g_kbd_title, sizeof g_kbd_title, "%s", title ? title : "");
    g_kbd_max = max_chars > 0 && max_chars <= 120 ? max_chars : 60;
    if ((int)strlen(g_kbd_text) > g_kbd_max) g_kbd_text[g_kbd_max] = 0;
    g_kbd_script = true;
    g_kbd = 1;
    return 1;
}
// 0 still typing, 1 confirmed (out: the text), -1 cancelled, -2 no prompt of a script's
extern "C" int menu_text_prompt_poll(char *out, int cap) {
    if (!g_kbd_script.load()) return -2;
    {   // (testing) LARECOMP_LIVE=<dir>: <dir>/kbd answers the open prompt with its first line ("" / "\x1b": cancelled)
        static const char *dir = (const char *)1;
        if (dir == (const char *)1) dir = getenv("LARECOMP_LIVE");
        char p[1100], line[512];
        if (dir && g_kbd.load() == 1) {
            snprintf(p, sizeof p, "%s/kbd", dir);
            if (FILE *f = fopen(p, "r")) {
                if (!fgets(line, sizeof line, f)) line[0] = 0;
                fclose(f);
                remove(p);
                line[strcspn(line, "\r\n")] = 0;
                if (line[0] && line[0] != 0x1b) snprintf(g_kbd_text, sizeof g_kbd_text, "%s", line), g_kbd = 2;
                else g_kbd = 3;
            }
        }
    }
    int k = g_kbd.load();
    if (k == 1 || k == 4) return 0;
    g_kbd_script = false;
    if (k == 2 && out) snprintf(out, (size_t)cap, "%s", g_kbd_text);
    g_kbd = 0;
    return k == 2 ? 1 : -1;
}

// Speech bubbles over characters (runtime/bubble.h): a white box with a tail at the spot bubble_draw_list gives, the
// text wrapped and centred (about 26 characters a line), the townspeople's look. Boxes that would overlap are stacked:
// the nearer one keeps its place, the farther one goes above it (its tail then a thin line down to its character). One
// over a spot (no character under it) is a sign: no tail, no line, centred on the spot (2026-11-20: lines down to
// nothing read as the air talking).
static void bubbles_draw(ImGuiIO &io, float scale) {
    static BubbleDraw d[BUBBLE_MAX];
    int n = bubble_draw_list(d, BUBBLE_MAX, io.DisplaySize.x, io.DisplaySize.y);
    if (!n) return;
    ImDrawList *dl = ImGui::GetBackgroundDrawList();  // (under the menu and notices)
    ImFont *f = g_font;
    float fs = 30 * scale, wrap = 430 * scale, pad_x = 18 * scale, pad_y = 11 * scale, tail = 13 * scale, round = 18 * scale;
    float m = 6 * scale, gap = 4 * scale, lh = fs * 1.12f;
    struct Box { float x0, y0, w, h; int nl; const char *ls[8], *le[8]; float lw[8]; };
    static Box bx[BUBBLE_MAX];
    for (int i = 0; i < n; i++) {
        Box &b = bx[i];
        const char *s = d[i].text, *end = s + strlen(s);
        float wmax = 0;
        b.nl = 0;
        while (s < end && b.nl < 8) {  // (the lines: words wrapped at the width, "\n" breaks one)
            const char *e = f->CalcWordWrapPositionA(fs / f->FontSize, s, end, wrap);
            if (e == s) e = s + 1;
            const char *nlp = (const char *)memchr(s, '\n', (size_t)(e - s));
            if (nlp) e = nlp;
            const char *te = e;
            while (te > s && te[-1] == ' ') te--;
            b.ls[b.nl] = s, b.le[b.nl] = te;
            b.lw[b.nl] = f->CalcTextSizeA(fs, FLT_MAX, 0, s, te).x;
            if (b.lw[b.nl] > wmax) wmax = b.lw[b.nl];
            b.nl++;
            s = e;
            if (s < end && *s == '\n') s++;
            while (s < end && *s == ' ') s++;
        }
        b.w = fmaxf(wmax + 2 * pad_x, 3 * tail + 2 * round), b.h = b.nl * lh + 2 * pad_y;
        b.x0 = fminf(fmaxf(d[i].x - b.w * 0.5f, m), io.DisplaySize.x - m - b.w);  // (kept on the screen)
        b.y0 = d[i].spot ? d[i].y - b.h * 0.5f : d[i].y - tail - b.h;
    }
    for (int i = n - 2; i >= 0; i--)  // (nearest first - the list is farthest first: each one above those it overlaps)
        for (int pass = 0; pass < BUBBLE_MAX; pass++) {
            bool moved = false;
            for (int j = n - 1; j > i; j--) {
                const Box &o = bx[j];
                Box &b = bx[i];
                if (b.x0 < o.x0 + o.w + gap && o.x0 < b.x0 + b.w + gap && b.y0 < o.y0 + o.h + gap && o.y0 < b.y0 + b.h + gap)
                    b.y0 = o.y0 - gap - b.h, moved = true;
            }
            if (!moved) break;
        }
    for (int i = 0; i < n; i++) {
        Box &b = bx[i];
        if (b.y0 < m) continue;  // (pushed off the top: not drawn)
        float x0 = b.x0, y0 = b.y0, y1 = y0 + b.h, x = d[i].x, y = d[i].y;
        int a = (int)(d[i].alpha * 255.0f + 0.5f);
        ImU32 fill = IM_COL32(255, 255, 255, (int)(a * 0.96f)), edge = IM_COL32(205, 205, 210, a), ink = IM_COL32(40, 40, 46, a);
        ImU32 shade = IM_COL32(0, 0, 0, (int)(a * 0.22f));
        float tx = fminf(fmaxf(x, x0 + round + tail), x0 + b.w - round - tail), tip = fminf(y, y1 + tail);
        bool spot = d[i].spot != 0;
        if (!spot && y > tip + 1) dl->AddLine(ImVec2(tx, tip), ImVec2(x, y), IM_COL32(255, 255, 255, (int)(a * 0.7f)), 2 * scale);
        dl->AddRectFilled(ImVec2(x0 + 2 * scale, y0 + 3 * scale), ImVec2(x0 + b.w + 2 * scale, y1 + 3 * scale), shade, round);
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + b.w, y1), fill, round);
        dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + b.w, y1), edge, round, 0, 1.5f * scale);
        if (!spot && tip > y1)  // (the tail, down to the character)
            dl->AddTriangleFilled(ImVec2(tx - tail, y1 - 1), ImVec2(tx + tail, y1 - 1), ImVec2(y > tip + 1 ? tx : fminf(fmaxf(x, tx - tail), tx + tail), tip), fill);
        for (int k = 0; k < b.nl; k++)
            dl->AddText(f, fs, ImVec2(x0 + (b.w - b.lw[k]) * 0.5f, y0 + pad_y + k * lh), ink, b.ls[k], b.le[k]);
    }
}

void menu_render(void *cmd, uint32_t target_w, uint32_t target_h) {
    bool open = g_open.load(), kbd = g_kbd.load() == 1;
    float fx, fy;
    bool fdown, finger = !open && input_finger_cursor(&fx, &fy, &fdown);
    update_notice_once();
    float mx, my;
    bool mcur = !open && !kbd && input_mouse_cursor(&mx, &my);  // (our pointer: the held mouse in a game menu)
    bool notice = SDL_GetTicks() < g_notice_until.load(), bubbles = bubble_count() > 0, hud = hud_wanted();
    char st[8], sx[8], so[8];
    bool sharing = team_hud(st, sizeof st, sx, sizeof sx, so, sizeof so) != 0;  // (the leader's mission: hle/team.c)
    if (!open && !kbd && !g_settings.show_fps && !finger && !notice && !bubbles && !hud && !mcur && !sharing) {
        if (g_inited) { pthread_mutex_lock(&q_lock); q_events.clear(); pthread_mutex_unlock(&q_lock); }
        return;
    }
    uint64_t t_all = SDL_GetTicksNS();  // (the overlay's cost on the render thread: hud_render_stats, LARECOMP_HUD_STATS)
    if (!g_inited) init();
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)target_w, (float)target_h);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    static double last;
    double now = SDL_GetTicks() / 1000.0;
    io.DeltaTime = last > 0 && now > last ? (float)(now - last) : 1.0f / 60;
    last = now;
    drain_events(io);
    // fonts are built for a ~1080 px tall output; scale to the window (spacing / rounding too)
    float scale = (float)(target_h / 1080.0);
    if (scale < 0.45f) scale = 0.45f;
    io.FontGlobalScale = scale;
    static ImGuiStyle base;
    static float style_scale = -1;
    if (style_scale < 0) base = ImGui::GetStyle();
    if (fabsf(style_scale - scale) > 0.01f) {
        ImGui::GetStyle() = base;
        ImGui::GetStyle().ScaleAllSizes(scale);
        style_scale = scale;
    }
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    hud_frame_size((float)target_w, (float)target_h);
    uint64_t t_b = SDL_GetTicksNS();
    if (bubbles) bubbles_draw(io, scale);
    uint64_t t_h = SDL_GetTicksNS();
    if (hud) hud_render(io, scale);
    uint64_t t_e = SDL_GetTicksNS();
    hud_fonts_ready(g_font, g_font_big);  // (built by now: scripts may measure text)

    if (notice) {
        ImGui::SetNextWindowPos(ImVec2(16 * scale, io.DisplaySize.y - 16 * scale), 0, ImVec2(0, 1));
        ImGui::SetNextWindowBgAlpha(0.6f);
        ImGui::Begin("##notice", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                           ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::TextUnformatted(g_notice);
        ImGui::End();
    }
    if (g_settings.show_fps) {
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 16 * scale, 16 * scale), 0, ImVec2(1, 0));
        ImGui::SetNextWindowBgAlpha(0.5f);
        ImGui::Begin("##fps", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
        // The game's own frames (renderer_game_frame), not the window's refresh: twice a second, frames per second and
        // the average frame time
        static uint64_t t0, f0;
        static float fps_shown;
        uint64_t now = SDL_GetTicksNS(), f = renderer_game_frame();
        if (!t0 || f < f0) t0 = now, f0 = f;
        else if (now - t0 >= 500000000ull) {
            fps_shown = (float)((double)(f - f0) * 1e9 / (double)(now - t0));
            t0 = now, f0 = f;
        }
        double gms = vk_gpu_ms();
        if (fps_shown > 0 && gms >= 0) ImGui::Text("%.0f fps  %.1f ms  GPU %.1f ms", fps_shown, 1000.0f / fps_shown, gms);
        else if (fps_shown > 0) ImGui::Text("%.0f fps  %.1f ms", fps_shown, 1000.0f / fps_shown);
        else ImGui::Text("-- fps");
        ImGui::End();
    }
    if (finger) {  // the controller's finger on the touch screen (right stick moves it, ZR touches)
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        float r = 26 * scale;
        dl->AddCircleFilled(ImVec2(fx, fy), r, fdown ? IM_COL32(255, 255, 255, 170) : IM_COL32(255, 255, 255, 60));
        dl->AddCircle(ImVec2(fx, fy), r, IM_COL32(255, 255, 255, 235), 0, 4 * scale);
    }
    if (mcur) {  // our pointer: an arrow, its tip on the point, in the game's own menu colours (Z-A: white, navy edge,
        // the lime of its selection marker inside; Arceus: cream, dark brown edge, the gold of its chevron) and a soft
        // shadow, so it shows on any menu
        static const bool za = strstr(RT_APP_NAME, "Z-A") != NULL;
        const ImU32 fill = za ? IM_COL32(255, 255, 255, 250) : IM_COL32(246, 240, 216, 250);
        const ImU32 edge = za ? IM_COL32(24, 32, 74, 255) : IM_COL32(58, 44, 28, 255);
        const ImU32 accent = za ? IM_COL32(176, 222, 52, 255) : IM_COL32(222, 190, 64, 255);
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        float k = 1.5f * scale;
        // three filled shapes, no strokes (thick lines at the arrow's sharp inner corners drew spikes and a blob at its
        // back): the arrow 1.3 bigger in the edge colour, the arrow in the accent, 1.1 smaller in the fill colour
        // (clockwise on screen, as ImGui's fill needs: counter-clockwise, its triangulator dropped the arrow's tail)
        static const float out[][2] = {{-1.3f, -3.14f}, {18.14f, 16.3f}, {10.55f, 16.3f}, {14.25f, 24.16f}, {8.33f, 26.7f},
                                       {4.58f, 18.26f}, {-1.3f, 24.14f}};
        static const float mid[][2] = {{0, 0}, {15, 15}, {8.5f, 15}, {12.5f, 23.5f}, {9, 25}, {5, 16}, {0, 21}};
        static const float in[][2] = {{1.1f, 2.66f}, {12.34f, 13.9f}, {6.77f, 13.9f}, {11.02f, 22.94f}, {9.56f, 23.56f},
                                      {5.35f, 14.09f}, {1.1f, 18.34f}};
        ImVec2 p[7];
        auto shape = [&](const float (*v)[2], float dx, float dy, ImU32 col) {
            for (int i = 0; i < 7; i++) p[i] = ImVec2(mx + (v[i][0] + dx) * k, my + (v[i][1] + dy) * k);
            dl->AddConcavePolyFilled(p, 7, col);
        };
        shape(out, 1.6f, 2, IM_COL32(0, 0, 0, 60));  // (the shadow)
        shape(out, 0, 0, edge);
        shape(mid, 0, 0, accent);
        shape(in, 0, 0, fill);
    }
    if (!open) g_team_view = false;
    if (sharing) share_hud_draw(io, scale);
    if (open && g_team_view) team_draw(io, scale);
    else if (open) quit_draw(io, scale);
    if (kbd) keyboard_draw(io, scale);
    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), (VkCommandBuffer)cmd);  // inside the window image's rendering
    hud_render_stats(t_h - t_b, t_e - t_h, SDL_GetTicksNS() - t_all, ImGui::GetDrawData()->TotalVtxCount, open || kbd);
}
