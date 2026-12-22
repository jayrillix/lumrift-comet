// Lumrift Comet on PC: controllers, keyboard, the Lumrift folder and loading the core.
// SPDX-License-Identifier: MIT
#include "libretro.h"
#include "switch_pc.h"
#include "core_dl.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

CoreFns CORE{};
void (*g_pcLog)(const char*) = nullptr;

#ifdef _WIN32
// A crash on Windows: write where it happened (which program or core, and where in it) to the
// log before Windows closes Comet, so it can be traced.
static LONG WINAPI onCrash(EXCEPTION_POINTERS* ep) {
    if (g_pcLog && ep && ep->ExceptionRecord) {
        void* addr = ep->ExceptionRecord->ExceptionAddress;
        HMODULE mod = nullptr;
        char name[MAX_PATH] = "?";
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)addr, &mod);
        if (mod) GetModuleFileNameA(mod, name, sizeof name);
        const char* file = strrchr(name, '\\');
        char line[512];
        snprintf(line, sizeof line, "CRASH: exception 0x%08lx in %s at +0x%llx%s", (unsigned long)ep->ExceptionRecord->ExceptionCode,
                 file ? file + 1 : name, (unsigned long long)((char*)addr - (char*)mod),
                 ep->ExceptionRecord->ExceptionCode == 0xC00000FD ? " (ran out of stack)" : "");
        g_pcLog(line);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static const bool g_crashHandler = (SetUnhandledExceptionFilter(onCrash), true);
#endif
const char* g_coreName = "core";
static std::string g_coreNameStore;

// --- folders ---------------------------------------------------------------------------------
// Comet lives in <Lumrift>/emulators/comet/, so Lumrift's folder is two levels up. A
// LUMRIFT_DIR environment variable overrides it (handy for testing).
static std::string exeDir() {
#ifdef _WIN32
    char buf[MAX_PATH * 2] = "";
    GetModuleFileNameA(nullptr, buf, sizeof buf);
    std::string p = buf;
#else
    char buf[4096] = "";
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    std::string p = n > 0 ? std::string(buf, n) : ".";
#endif
    std::replace(p.begin(), p.end(), '\\', '/');
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? "." : p.substr(0, s);
}

std::string pcBase() {
    static std::string base;
    if (!base.empty()) return base;
    if (const char* env = getenv("LUMRIFT_DIR"); env && *env) {
        base = env;
    } else {
        std::string d = exeDir();
        for (int up = 0; up < 2; up++) {
            size_t s = d.find_last_of('/');
            if (s != std::string::npos && s > 2) d = d.substr(0, s);
        }
        base = d;
    }
    std::replace(base.begin(), base.end(), '\\', '/');
    while (base.size() > 3 && base.back() == '/') base.pop_back();
    return base;
}

std::string sdPath(const std::string& p) {
    if (p.compare(0, 6, "sdmc:/") == 0) return pcBase() + "/" + p.substr(6);
    return p;
}

// --- the core --------------------------------------------------------------------------------
bool coreLoad(const std::string& pathIn, std::string& err) {
    std::string path = sdPath(pathIn);
    std::string file = path.substr(path.find_last_of("/\\") + 1);
    std::string name = file.substr(0, file.find('.'));
    size_t lr = name.rfind("_libretro");
    if (lr != std::string::npos) name = name.substr(0, lr);
    g_coreNameStore = name.empty() ? "core" : name;
    g_coreName = g_coreNameStore.c_str();
#ifdef _WIN32
    std::string dir = path.substr(0, path.find_last_of("/\\"));
    std::replace(dir.begin(), dir.end(), '/', '\\');
    SetDllDirectoryA(dir.c_str());  // for any DLLs the core needs next to it
    std::string winp = path;
    std::replace(winp.begin(), winp.end(), '/', '\\');
    HMODULE h = LoadLibraryA(winp.c_str());
    if (!h) {
        err = "Couldn't open the emulator core " + file + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    auto sym = [&](const char* n) { return (void*)GetProcAddress(h, n); };
#else
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        const char* e = dlerror();
        err = "Couldn't open the emulator core " + file + (e ? std::string(": ") + e : "");
        return false;
    }
    auto sym = [&](const char* n) { return dlsym(h, n); };
#endif
    bool ok = true;
#define LOAD(field, n)                                       \
    *(void**)&CORE.field = sym(n);                           \
    if (!CORE.field) { ok = false; err = std::string(n) + " is missing from " + file; }
    LOAD(set_environment, "retro_set_environment");
    LOAD(set_video_refresh, "retro_set_video_refresh");
    LOAD(set_audio_sample, "retro_set_audio_sample");
    LOAD(set_audio_sample_batch, "retro_set_audio_sample_batch");
    LOAD(set_input_poll, "retro_set_input_poll");
    LOAD(set_input_state, "retro_set_input_state");
    LOAD(init, "retro_init");
    LOAD(deinit, "retro_deinit");
    LOAD(api_version, "retro_api_version");
    LOAD(get_system_info, "retro_get_system_info");
    LOAD(get_system_av_info, "retro_get_system_av_info");
    LOAD(set_controller_port_device, "retro_set_controller_port_device");
    LOAD(reset, "retro_reset");
    LOAD(run, "retro_run");
    LOAD(serialize_size, "retro_serialize_size");
    LOAD(serialize, "retro_serialize");
    LOAD(unserialize, "retro_unserialize");
    LOAD(cheat_reset, "retro_cheat_reset");
    LOAD(cheat_set, "retro_cheat_set");
    LOAD(load_game, "retro_load_game");
    LOAD(unload_game, "retro_unload_game");
    LOAD(get_memory_data, "retro_get_memory_data");
    LOAD(get_memory_size, "retro_get_memory_size");
#undef LOAD
    if (ok && CORE.api_version() != RETRO_API_VERSION) {
        err = file + " is for a different libretro version";
        ok = false;
    }
    return ok;
}

// --- keyboard (computer systems) --------------------------------------------------------------
// libretro's key codes are SDL 1.2's: ASCII keys match SDL2's key codes, the rest are listed.
void (*g_pcKeyEvent)(bool, unsigned, uint32_t, uint16_t) = nullptr;

static const struct { unsigned rk; SDL_Scancode sc; } SPECIAL[] = {
    {RETROK_UP, SDL_SCANCODE_UP}, {RETROK_DOWN, SDL_SCANCODE_DOWN}, {RETROK_LEFT, SDL_SCANCODE_LEFT},
    {RETROK_RIGHT, SDL_SCANCODE_RIGHT}, {RETROK_INSERT, SDL_SCANCODE_INSERT}, {RETROK_HOME, SDL_SCANCODE_HOME},
    {RETROK_END, SDL_SCANCODE_END}, {RETROK_PAGEUP, SDL_SCANCODE_PAGEUP}, {RETROK_PAGEDOWN, SDL_SCANCODE_PAGEDOWN},
    {RETROK_DELETE, SDL_SCANCODE_DELETE}, {RETROK_RSHIFT, SDL_SCANCODE_RSHIFT}, {RETROK_LSHIFT, SDL_SCANCODE_LSHIFT},
    {RETROK_RCTRL, SDL_SCANCODE_RCTRL}, {RETROK_LCTRL, SDL_SCANCODE_LCTRL}, {RETROK_RALT, SDL_SCANCODE_RALT},
    {RETROK_LALT, SDL_SCANCODE_LALT}, {RETROK_CAPSLOCK, SDL_SCANCODE_CAPSLOCK}, {RETROK_KP_ENTER, SDL_SCANCODE_KP_ENTER},
    {RETROK_KP_PLUS, SDL_SCANCODE_KP_PLUS}, {RETROK_KP_MINUS, SDL_SCANCODE_KP_MINUS},
    {RETROK_KP_MULTIPLY, SDL_SCANCODE_KP_MULTIPLY}, {RETROK_KP_DIVIDE, SDL_SCANCODE_KP_DIVIDE},
    {RETROK_KP_PERIOD, SDL_SCANCODE_KP_PERIOD},
};

static SDL_Scancode scanFor(unsigned rk) {
    if (rk >= RETROK_F1 && rk <= RETROK_F12) return (SDL_Scancode)(SDL_SCANCODE_F1 + (rk - RETROK_F1));
    if (rk >= RETROK_KP0 && rk <= RETROK_KP9)
        return rk == RETROK_KP0 ? SDL_SCANCODE_KP_0 : (SDL_Scancode)(SDL_SCANCODE_KP_1 + (rk - RETROK_KP1));
    for (auto& s : SPECIAL)
        if (s.rk == rk) return s.sc;
    if (rk > 0 && rk < 128) return SDL_GetScancodeFromKey((SDL_Keycode)rk);
    return SDL_SCANCODE_UNKNOWN;
}

bool pcKeyHeld(unsigned rk) {
    SDL_Scancode sc = scanFor(rk);
    return sc != SDL_SCANCODE_UNKNOWN && SDL_GetKeyboardState(nullptr)[sc];
}

static unsigned retroKeyFor(const SDL_Keysym& k) {
    if (k.sym > 0 && k.sym < 128) return (unsigned)k.sym;
    for (unsigned rk = RETROK_F1; rk <= RETROK_F12; rk++)
        if (scanFor(rk) == k.scancode) return rk;
    for (unsigned rk = RETROK_KP0; rk <= RETROK_KP9; rk++)
        if (scanFor(rk) == k.scancode) return rk;
    for (auto& s : SPECIAL)
        if (s.sc == k.scancode) return s.rk;
    return RETROK_UNKNOWN;
}

static uint16_t retroMods(Uint16 m) {
    uint16_t r = 0;
    if (m & KMOD_SHIFT) r |= RETROKMOD_SHIFT;
    if (m & KMOD_CTRL) r |= RETROKMOD_CTRL;
    if (m & KMOD_ALT) r |= RETROKMOD_ALT;
    if (m & KMOD_CAPS) r |= RETROKMOD_CAPSLOCK;
    return r;
}

// --- controllers -----------------------------------------------------------------------------
// Xbox-style pads by position: the bottom face button is the Switch's B, the right one its A, the
// left one Y and the top one X, so games get the same buttons as on the Switch.
static SDL_GameController* g_pads[4] = {};
static bool g_quit = false;

static void openPads() {
    for (int i = 0; i < 4; i++)
        if (g_pads[i] && !SDL_GameControllerGetAttached(g_pads[i])) {
            SDL_GameControllerClose(g_pads[i]);
            g_pads[i] = nullptr;
        }
    for (int j = 0; j < SDL_NumJoysticks(); j++) {
        if (!SDL_IsGameController(j)) continue;
        SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(j);
        bool have = false;
        for (int i = 0; i < 4; i++)
            if (g_pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pads[i])) == id) have = true;
        if (have) continue;
        for (int i = 0; i < 4; i++)
            if (!g_pads[i]) {
                g_pads[i] = SDL_GameControllerOpen(j);
                break;
            }
    }
}

// --- mouse and gyro, for light guns --------------------------------------------------------
static int g_mouseX = 640, g_mouseY = 360;
static uint32_t g_mouseButtons = 0;
static bool g_mouseNews = false;

bool pcMouse(int& x, int& y, uint32_t& buttons) {
    x = g_mouseX;
    y = g_mouseY;
    buttons = g_mouseButtons;
    bool news = g_mouseNews;
    g_mouseNews = false;
    return news;
}

bool pcGyro(float out[3]) {
    SDL_GameController* c = g_pads[0];
    if (!c || !SDL_GameControllerHasSensor(c, SDL_SENSOR_GYRO)) return false;
    if (!SDL_GameControllerIsSensorEnabled(c, SDL_SENSOR_GYRO)) SDL_GameControllerSetSensorEnabled(c, SDL_SENSOR_GYRO, SDL_TRUE);
    return SDL_GameControllerGetSensorData(c, SDL_SENSOR_GYRO, out, 3) == 0;
}

void pcRumble(int player, uint16_t strong, uint16_t weak) {
    if (player < 0 || player > 3 || !g_pads[player]) return;
    SDL_GameControllerRumble(g_pads[player], strong, weak, 1000);  // re-sent while it lasts
}

std::vector<std::string> pcPadNames() {
    std::vector<std::string> n(4);
    for (int i = 0; i < 4; i++)
        if (g_pads[i]) {
            const char* s = SDL_GameControllerName(g_pads[i]);
            n[i] = s ? s : "Controller";
        }
    return n;
}

int pcPadPressedSouth() {
    static bool was[4];
    int who = -1;
    for (int i = 0; i < 4; i++) {
        bool now = g_pads[i] && SDL_GameControllerGetButton(g_pads[i], SDL_CONTROLLER_BUTTON_A);
        if (now && !was[i] && who < 0) who = i;
        was[i] = now;
    }
    return who;
}

void pcMovePad(int from, int to) {
    if (from < 0 || from > 3 || to < 0 || to > 3 || from == to) return;
    std::swap(g_pads[from], g_pads[to]);
}

// More controllers than SDL knows by itself: the community list (SDL_GameControllerDB) ships
// next to Milky Way as gamecontrollerdb.txt; a copy in the Lumrift folder wins, for new pads.
static void loadControllerDb() {
    std::string base = pcBase();
    for (const std::string& f : {base + "/config/lumrift/gamecontrollerdb.txt", base + "/gamecontrollerdb.txt"}) {
        int n = SDL_GameControllerAddMappingsFromFile(f.c_str());
        if (n > 0) {
            if (g_pcLog) {
                char line[512];
                snprintf(line, sizeof line, "controller list: %d controllers from %s", n, f.c_str());
                g_pcLog(line);
            }
            break;
        }
    }
}

bool appletMainLoop() {
    static bool started = false;
    if (!started) {
        started = true;
        SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);
        loadControllerDb();
        openPads();
    }
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT) g_quit = true;
        else if (e.type == SDL_CONTROLLERDEVICEADDED || e.type == SDL_CONTROLLERDEVICEREMOVED) openPads();
        else if (e.type == SDL_MOUSEMOTION) {  // in Comet's 1280x720 layout (the renderer's logical size)
            g_mouseX = e.motion.x;
            g_mouseY = e.motion.y;
            g_mouseNews = true;
        } else if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) {
            uint32_t bit = e.button.button == SDL_BUTTON_LEFT ? 1 : e.button.button == SDL_BUTTON_RIGHT ? 2 : e.button.button == SDL_BUTTON_MIDDLE ? 4 : 0;
            if (e.type == SDL_MOUSEBUTTONDOWN) g_mouseButtons |= bit;
            else g_mouseButtons &= ~bit;
            g_mouseX = e.button.x;
            g_mouseY = e.button.y;
            g_mouseNews = true;
        }
        else if ((e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) && g_pcKeyEvent && !e.key.repeat) {
            unsigned rk = retroKeyFor(e.key.keysym);
            uint32_t ch = 0;
            if (e.type == SDL_KEYDOWN && e.key.keysym.sym >= 32 && e.key.keysym.sym < 127) {
                ch = (uint32_t)e.key.keysym.sym;
                if ((e.key.keysym.mod & KMOD_SHIFT) && ch >= 'a' && ch <= 'z') ch -= 32;
            }
            if (rk != RETROK_UNKNOWN) g_pcKeyEvent(e.type == SDL_KEYDOWN, rk, ch, retroMods(e.key.keysym.mod));
        }
    }
    return !g_quit;
}

void padInitializeIndex(PadState* p, int index) {
    p->index = index == HidNpadIdType_Handheld ? 0 : std::clamp(index, 0, 3);
}

static int16_t axis(SDL_GameController* c, SDL_GameControllerAxis a) {
    int v = SDL_GameControllerGetAxis(c, a);
    return (int16_t)std::clamp(v, -0x7fff, 0x7fff);
}

void padUpdate(PadState* p) {
    p->prev = p->cur;
    uint64_t b = 0;
    p->sticks[0] = p->sticks[1] = HidAnalogStickState{};
    SDL_GameController* c = g_pads[p->index];
    p->connected = c != nullptr || p->index == 0;  // player 1 always has the keyboard
    if (c) {
        static const struct { SDL_GameControllerButton sdl; uint64_t nx; } MAP[] = {
            {SDL_CONTROLLER_BUTTON_A, HidNpadButton_B},          {SDL_CONTROLLER_BUTTON_B, HidNpadButton_A},
            {SDL_CONTROLLER_BUTTON_X, HidNpadButton_Y},          {SDL_CONTROLLER_BUTTON_Y, HidNpadButton_X},
            {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, HidNpadButton_L}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, HidNpadButton_R},
            {SDL_CONTROLLER_BUTTON_START, HidNpadButton_Plus},   {SDL_CONTROLLER_BUTTON_BACK, HidNpadButton_Minus},
            {SDL_CONTROLLER_BUTTON_LEFTSTICK, HidNpadButton_StickL}, {SDL_CONTROLLER_BUTTON_RIGHTSTICK, HidNpadButton_StickR},
            {SDL_CONTROLLER_BUTTON_DPAD_UP, HidNpadButton_Up},   {SDL_CONTROLLER_BUTTON_DPAD_DOWN, HidNpadButton_Down},
            {SDL_CONTROLLER_BUTTON_DPAD_LEFT, HidNpadButton_Left}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, HidNpadButton_Right},
        };
        for (auto& m : MAP)
            if (SDL_GameControllerGetButton(c, m.sdl)) b |= m.nx;
        // Comet's menu: press both sticks in (L3 + R3). Windows 11 keeps the Xbox button for its Game
        // Bar and task switcher, and by default treats View + Menu as the Xbox button too ("Use View +
        // Menu as Guide button in apps"), so those brought Windows' overlay up over the menu.
        // View + Menu still works for anyone who turns that Windows setting off.
        const uint64_t sticks = HidNpadButton_StickL | HidNpadButton_StickR;
        if ((b & sticks) == sticks) b = (b & ~sticks) | HidNpadButton_Plus | HidNpadButton_Minus;
        if (SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 0x4000) b |= HidNpadButton_ZL;
        if (SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 0x4000) b |= HidNpadButton_ZR;
        p->sticks[0] = {axis(c, SDL_CONTROLLER_AXIS_LEFTX), (int16_t)-axis(c, SDL_CONTROLLER_AXIS_LEFTY)};
        p->sticks[1] = {axis(c, SDL_CONTROLLER_AXIS_RIGHTX), (int16_t)-axis(c, SDL_CONTROLLER_AXIS_RIGHTY)};
    }
    if (p->index == 0) {
        // Keyboard: arrows, Z (bottom) X (right) A (left) S (top), Q W shoulders, 1 3 triggers,
        // Enter Start, Right Shift Select, Esc the pause menu.
        const Uint8* k = SDL_GetKeyboardState(nullptr);
        static const struct { SDL_Scancode sc; uint64_t nx; } KEYS[] = {
            {SDL_SCANCODE_UP, HidNpadButton_Up},     {SDL_SCANCODE_DOWN, HidNpadButton_Down},
            {SDL_SCANCODE_LEFT, HidNpadButton_Left}, {SDL_SCANCODE_RIGHT, HidNpadButton_Right},
            {SDL_SCANCODE_Z, HidNpadButton_B},       {SDL_SCANCODE_X, HidNpadButton_A},
            {SDL_SCANCODE_A, HidNpadButton_Y},       {SDL_SCANCODE_S, HidNpadButton_X},
            {SDL_SCANCODE_Q, HidNpadButton_L},       {SDL_SCANCODE_W, HidNpadButton_R},
            {SDL_SCANCODE_1, HidNpadButton_ZL},      {SDL_SCANCODE_3, HidNpadButton_ZR},
            {SDL_SCANCODE_RETURN, HidNpadButton_Plus}, {SDL_SCANCODE_RSHIFT, HidNpadButton_Minus},
            {SDL_SCANCODE_ESCAPE, HidNpadButton_Plus | HidNpadButton_Minus},
        };
        for (auto& m : KEYS)
            if (k[m.sc]) b |= m.nx;
    }
    // The left stick also counts as directions (menus use these).
    const int t = 0x7fff / 2;
    if (p->sticks[0].x < -t) b |= HidNpadButton_StickLLeft;
    if (p->sticks[0].x > t) b |= HidNpadButton_StickLRight;
    if (p->sticks[0].y > t) b |= HidNpadButton_StickLUp;
    if (p->sticks[0].y < -t) b |= HidNpadButton_StickLDown;
    p->cur = b;
}
