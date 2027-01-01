// Lumrift Comet: a small libretro player for Nintendo Switch homebrew and Windows.
//
// Each comet-<core>.nro is this player built together with one libretro core. Lumrift (or any
// launcher) starts it with a game path; Comet runs the game with its own pause menu and, when
// you quit, returns to the program that launched it.
//
//   comet-<core>.nro "<game path>" [--return "<nro to load on quit>"]
//
// On a PC (COMET_PC) there's one comet.exe, and the core is a separate file it loads:
//   comet.exe -L "<core>_libretro.dll" "<game path>"
//
// Copyright (C) 2026 Jayrillix and the Lumrift Comet contributors.
// SPDX-License-Identifier: MIT

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <dirent.h>
#ifdef COMET_PC
#include "pc/switch_pc.h"
#include "pc/gl_pc.h"
#else
#include <GLES2/gl2.h>
#include <switch.h>
#define SD(p) (p)
#endif
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <algorithm>
#include <ctime>
#include <cmath>
#include <cstdlib>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <exception>
#include <new>

#include "libretro.h"
#include "achievements.h"
#include "phonepad.h"
#include "riftplay.h"
#include "qr.h"
#ifdef COMET_PC
#include "pc/core_dl.h"
#endif

#ifndef COMET_CORE
#define COMET_CORE "core"
#endif
#ifndef COMET_VERSION
#define COMET_VERSION "dev"
#endif

// What everything is laid out on: 1280x720, stretched to the screen. On a wider screen
// it's wider too. When the screen is taller than it's wide (a phone held
// upright) it's 720 wide and as tall as the screen: the game on top, the buttons underneath. See orient().
static int W = 1280, H = 720;
static bool upright() { return H > W; }
static const char* DEFAULT_RETURN = "sdmc:/switch/lumrift/lumrift.nro";
#ifdef COMET_PC
#define ROOT SD("sdmc:/config/lumrift-comet")  // in Lumrift's folder on the PC
// Button names on a PC (Xbox-style pads; Esc on the keyboard).
#define TXT_MENU_HINT "Press both sticks in (or Esc) for the menu"
#define TXT_REWIND "Hold LT to go back a few seconds, or RT to speed up."
#else
static const char* ROOT = "sdmc:/config/lumrift-comet";
#define TXT_MENU_HINT "Press + and \xe2\x88\x92 together for the menu"
#define TXT_REWIND "Hold ZL to go back a few seconds, or ZR to speed up."
#endif

static bool g_traceEnv = false;  // while the core sets up its graphics: log every request it makes

// --- small helpers ---------------------------------------------------------------------------
static void mkdirs(const std::string& dir) {
    for (size_t i = dir.find('/', 6); ; i = dir.find('/', i + 1)) {
        mkdir(dir.substr(0, i).c_str(), 0777);
        if (i == std::string::npos) break;
    }
}

static bool exists(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

// The plain file name from a path inside a zip, on every system. "" when nothing is left.
static std::string safeFileName(const std::string& p) {
    size_t s = p.find_last_of("/\\");
    std::string b = s == std::string::npos ? p : p.substr(s + 1);
    while (!b.empty() && (b.back() == '.' || b.back() == ' ')) b.pop_back();
    if (b.empty() || b == "." || b == "..") return "";
    for (char& c : b)
        if (c == ':' || (unsigned char)c < 0x20) c = '_';
    return b;
}

static std::string baseName(const std::string& p) {
    size_t s = p.find_last_of("/\\");
    std::string b = s == std::string::npos ? p : p.substr(s + 1);
    size_t d = b.find_last_of('.');
    return d == std::string::npos ? b : b.substr(0, d);
}

static std::string extOf(const std::string& p) {
    size_t d = p.find_last_of('.');
    std::string e = d == std::string::npos ? "" : p.substr(d + 1);
    for (char& c : e) c = (char)tolower((unsigned char)c);
    return e;
}

static bool readFile(const std::string& p, std::vector<uint8_t>& out) {
    FILE* f = fopen(p.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? n : 0);
    bool ok = n <= 0 || fread(out.data(), 1, n, f) == (size_t)n;
    fclose(f);
    return ok;
}

static bool writeFile(const std::string& p, const void* data, size_t n) {
    std::string tmp = p + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, n, f) == n;
    ok = (fclose(f) == 0) && ok;
    if (ok) {
        remove(p.c_str());
        ok = rename(tmp.c_str(), p.c_str()) == 0;
    }
    return ok;
}

// Unpacks the first file of a .zip (for cores that can't read zips themselves).
static bool unzipFirst(const std::vector<uint8_t>& zip, std::vector<uint8_t>& out, std::string& name) {
    if (zip.size() < 30 || memcmp(zip.data(), "PK\3\4", 4)) return false;
    const uint8_t* p = zip.data();
    auto le16 = [](const uint8_t* q) { return (uint32_t)(q[0] | q[1] << 8); };
    auto le32 = [](const uint8_t* q) { return (uint32_t)(q[0] | q[1] << 8 | q[2] << 16 | (uint32_t)q[3] << 24); };
    uint32_t method = le16(p + 8), csize = le32(p + 18), usize = le32(p + 22), nl = le16(p + 26), xl = le16(p + 28);
    if (le16(p + 6) & 8) {  // sizes are in the central directory
        for (size_t i = zip.size() - 22; i > 0; i--)
            if (le32(&zip[i]) == 0x06054b50) {
                const size_t at = le32(&zip[i + 16]);
                if (at + 46 > zip.size()) return false;  // damaged
                const uint8_t* cd = &zip[at];
                csize = le32(cd + 20);
                usize = le32(cd + 24);
                break;
            }
    }
    size_t off = 30 + nl + xl;
    if (off + csize > zip.size() || (method == 0 && usize > csize) || usize > (512u << 20)) return false;
    name.assign((const char*)p + 30, nl);
    out.resize(usize);
    if (method == 0) {
        memcpy(out.data(), p + off, usize);
        return true;
    }
    if (method != 8) return false;
    z_stream z{};
    if (inflateInit2(&z, -MAX_WBITS) != Z_OK) return false;
    z.next_in = (Bytef*)(p + off);
    z.avail_in = csize;
    z.next_out = out.data();
    z.avail_out = usize;
    int r = inflate(&z, Z_FINISH);
    inflateEnd(&z);
    return r == Z_STREAM_END;
}

// --- player state ----------------------------------------------------------------------------
struct Option {
    std::string desc;
    std::vector<std::string> values;
    size_t cur = 0;
};

static struct {
    SDL_Window* win = nullptr;
    SDL_Renderer* ren = nullptr;
    SDL_Texture* tex = nullptr;
    int texW = 0, texH = 0;
    Uint32 texFmt = SDL_PIXELFORMAT_RGB565;
    retro_pixel_format fmt = RETRO_PIXEL_FORMAT_0RGB1555;
    float aspect = 4.f / 3.f;
    SDL_AudioDeviceID audio = 0;
    double sampleRate = 0;
    std::vector<int16_t> audioBuf;
    PadState pads[4];
    uint64_t held[4] = {}, menuHeld = 0;
    HidAnalogStickState sticks[4][2] = {};
    unsigned padDevice[4] = {RETRO_DEVICE_JOYPAD, RETRO_DEVICE_JOYPAD, RETRO_DEVICE_JOYPAD, RETRO_DEVICE_JOYPAD};
    std::map<std::string, Option> options;
    std::map<std::string, std::string> overrides;
    std::vector<std::string> optionOrder;
    bool optionsChanged = false;
    std::string systemDir, saveDir, gameBase, gamePath;
    TTF_Font* font = nullptr;
    TTF_Font* bigFont = nullptr;
    // The menus': rows, small print, and headings (Unbounded) in two sizes.
    TTF_Font *ui = nullptr, *small = nullptr, *headFont = nullptr, *headSmall = nullptr;
    retro_system_info sys{};
    retro_system_av_info av{};
    std::vector<uint8_t> gameData;
    bool running = true;
    char toast[160] = "";
    Uint32 toastUntil = 0;
} P;

// --- light guns ------------------------------------------------------------------------------
// The NES Zapper, Super Scope, Menacer, GunCon... when the core offers one, "Light gun" in the
// pause menu plugs it in. Aim: the Joy-Con or Pro Controller's motion (Switch; on a PC a
// controller with a gyro), nudged by the right stick, or the mouse (PC). ZR / left click shoots,
// ZL / right click shoots off-screen (reload), R / middle click recentres.
static struct {
    unsigned device = 0;   // the core's light-gun type (0: it has none)
    unsigned port = 0;     // the port it plugs into
    std::string name;      // "Zapper"
    float yaw = 0, pitch = 0;  // degrees from where it was centred
    float x = 0, y = 0;    // aim on the game's picture, -1..1
    bool trigger = false, reload = false;
    bool motion = false;   // the controller's motion is being read
    Uint32 last = 0;
} GUN;

static void toast(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(P.toast, sizeof P.toast, fmt, ap);
    va_end(ap);
    P.toastUntil = SDL_GetTicks() + 2500;
}

// What happened on the last run, step by step, so a crash can be traced:
// sdmc:/config/lumrift-comet/last-run.log (rewritten every launch, flushed after each line).
static FILE* g_log = nullptr;
static int g_logLines = 0, g_coreLines = 0;

// Comet's own lines. They have a limit of their own, far above what a session writes: Lumrift takes
// a log without "quitting" and "closed" for a crash, however much the core had to say before them.
static void logLine(const char* fmt, ...) {
    if (!g_log || g_logLines > 20000) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    size_t n = strlen(fmt);
    if (!n || fmt[n - 1] != '\n') fputc('\n', g_log);
    fflush(g_log);
    fsync(fileno(g_log));
    g_logLines++;
}

static void logCb(enum retro_log_level level, const char* fmt, ...) {
    if (!g_log || g_coreLines > 3000) return;
    static const char* L[] = {"debug", "info", "warn", "error"};
    fprintf(g_log, "[core %s] ", L[std::min((int)level, 3)]);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    size_t n = strlen(fmt);
    if (!n || fmt[n - 1] != '\n') fputc('\n', g_log);
    fflush(g_log);
    fsync(fileno(g_log));
    g_coreLines++;
}

// --- per-game settings -----------------------------------------------------------------------
// Kept in sdmc:/config/lumrift-comet/games/<core>/<game>.ini.
enum { SCREEN_ORIGINAL, SCREEN_SMOOTH, SCREEN_SCANLINES, SCREEN_COUNT };
enum { SIZE_FIT, SIZE_INTEGER, SIZE_STRETCH, SIZE_COUNT };
static const char* SCREEN_NAMES[] = {"Original", "Smooth", "Scanlines"};
static const char* SIZE_NAMES[] = {"Fit", "Pixel perfect", "Stretch"};

// Systems whose pads have no ZL/ZR of their own: those buttons rewind and fast-forward by default.
// (PlayStation and the 3D systems use ZL/ZR themselves.)
static bool hwRendering();
static bool hotkeysByDefault() { return strcmp(COMET_CORE, "pcsx_rearmed") != 0 && !hwRendering(); }

static struct {
    int screen = SCREEN_ORIGINAL, size = SIZE_FIT;
    bool hotkeys = true, swapAB = false;
    bool fast3d = true;   // 3D games go straight to the screen (see hwPresentDirect)
    bool fps = false;     // frame rate in the corner
    bool gun = false;     // light gun (when the core has one)
    bool timeMachine = true;  // a save point every ten minutes
} G;

static std::string gameIniPath();

static void loadGameSettings() {
    G.hotkeys = hotkeysByDefault();
    FILE* f = fopen(gameIniPath().c_str(), "r");
    if (!f) return;
    char k[64], v[64];
    while (fscanf(f, " %63[^= ] = %63s", k, v) == 2) {
        if (!strcmp(k, "screen")) G.screen = std::clamp(atoi(v), 0, SCREEN_COUNT - 1);
        else if (!strcmp(k, "size")) G.size = std::clamp(atoi(v), 0, SIZE_COUNT - 1);
        else if (!strcmp(k, "hotkeys")) G.hotkeys = atoi(v) != 0;
        else if (!strcmp(k, "swap_ab")) G.swapAB = atoi(v) != 0;
        else if (!strcmp(k, "fast3d")) G.fast3d = atoi(v) != 0;
        else if (!strcmp(k, "fps")) G.fps = atoi(v) != 0;
        else if (!strcmp(k, "light_gun")) G.gun = atoi(v) != 0;
        else if (!strcmp(k, "timemachine")) G.timeMachine = atoi(v) != 0;
    }
    fclose(f);
}

static void saveGameSettings();

// --- libretro callbacks ----------------------------------------------------------------------
static void setTexture(int w, int h) {
    if (P.tex && w <= P.texW && h <= P.texH) return;
    if (P.tex) SDL_DestroyTexture(P.tex);
    P.texW = std::max(w, P.texW);
    P.texH = std::max(h, P.texH);
    P.texFmt = P.fmt == RETRO_PIXEL_FORMAT_XRGB8888 ? SDL_PIXELFORMAT_ARGB8888
               : P.fmt == RETRO_PIXEL_FORMAT_RGB565 ? SDL_PIXELFORMAT_RGB565
                                                    : SDL_PIXELFORMAT_ARGB1555;
    P.tex = SDL_CreateTexture(P.ren, P.texFmt, SDL_TEXTUREACCESS_STREAMING, P.texW, P.texH);

}

static int lastW = 0, lastH = 0;

// --- hardware rendering (GPU cores: N64 and other 3D systems) ---------------------------------
// The core draws with OpenGL in a context of its own, into a framebuffer Comet gives it. Each
// frame is read back and shown through the same path as software cores, so the pause menu,
// screen options and everything else work the same for both.
static struct {
    bool on = false;
    retro_hw_render_callback cb{};
    SDL_GLContext coreCtx = nullptr, sdlCtx = nullptr;
    GLuint fbo = 0, color = 0, depth = 0;
    int w = 0, h = 0;          // framebuffer size
    std::vector<uint8_t> px;   // the last frame, RGBA
    int frameW = 0, frameH = 0;
    bool fresh = false;
    SDL_Texture* out = nullptr;
    // Switch: the frame is read at the start of the next one (see hwFrameDone).
    bool readPending = false;
    unsigned readW = 0, readH = 0;
    // Straight to the screen (see hwPresentDirect): the last frame's size, and whether the
    // picture the menus draw (out) is older than it.
    bool directOk = false;
    unsigned directW = 0, directH = 0;
    bool outStale = false;
} HW;

// This frame goes straight to the screen (decided before each frame runs).
static bool g_direct = false;
#ifdef COMET_PC
static bool g_pace = false;  // Comet times frames itself (see setupPacing)
#endif

// Reading each frame back used to make the CPU wait for the GPU to finish it (glReadPixels into
// memory), 60 times a second: the two never worked at the same time, and N64 games stuttered.
// Now the GPU copies the frame into one of two buffers by itself (pixel buffer objects), and
// Comet picks it up a frame later, by which time it's long done. Falls back to the old way if
// the driver lacks what it needs (or COMET_SYNC_READBACK is set, for comparing).
#if defined(_WIN32) && !defined(_WIN64)
#define LR_GLAPI __stdcall
#else
#define LR_GLAPI
#endif
#ifndef GL_PIXEL_PACK_BUFFER
#define GL_PIXEL_PACK_BUFFER 0x88EB
#endif
#ifndef GL_PIXEL_PACK_BUFFER_BINDING
#define GL_PIXEL_PACK_BUFFER_BINDING 0x88ED
#endif
#ifndef GL_STREAM_READ
#define GL_STREAM_READ 0x88E1
#endif
#ifndef GL_MAP_READ_BIT
#define GL_MAP_READ_BIT 0x0001
#endif
static struct {
    void(LR_GLAPI* gen)(GLsizei, GLuint*) = nullptr;
    void(LR_GLAPI* bind)(GLenum, GLuint) = nullptr;
    void(LR_GLAPI* data)(GLenum, ptrdiff_t, const void*, GLenum) = nullptr;
    void*(LR_GLAPI* map)(GLenum, ptrdiff_t, ptrdiff_t, GLbitfield) = nullptr;
    unsigned char(LR_GLAPI* unmap)(GLenum) = nullptr;
    void(LR_GLAPI* getInt)(GLenum, GLint*) = nullptr;
    GLuint buf[2] = {0, 0};
    int w[2] = {0, 0}, h[2] = {0, 0};
    bool pending[2] = {false, false};
    int next = 0;
    bool on = false;
} PBO;

static void pboSetup(int w, int h, const char* version) {
    PBO.on = false;
#if !defined(COMET_PC) || defined(COMET_TEST_SWITCH_READ)
    // Not on the Switch: with its graphics driver the background copy left the picture frozen
    // while the game (and its sound) went on (Lumrift 0.20.2, N64). The Switch reads each frame
    // the old way; PCs, where it was tested, keep the background copy.
    (void)w; (void)h; (void)version;
    return;
#endif
    if (getenv("COMET_SYNC_READBACK") || (version && strncmp(version, "OpenGL ES 2", 11) == 0)) return;
    *(void**)&PBO.gen = SDL_GL_GetProcAddress("glGenBuffers");
    *(void**)&PBO.bind = SDL_GL_GetProcAddress("glBindBuffer");
    *(void**)&PBO.data = SDL_GL_GetProcAddress("glBufferData");
    *(void**)&PBO.map = SDL_GL_GetProcAddress("glMapBufferRange");
    *(void**)&PBO.unmap = SDL_GL_GetProcAddress("glUnmapBuffer");
    *(void**)&PBO.getInt = SDL_GL_GetProcAddress("glGetIntegerv");
    if (!PBO.gen || !PBO.bind || !PBO.data || !PBO.map || !PBO.unmap || !PBO.getInt) return;
    GLint prev = 0;
    PBO.getInt(GL_PIXEL_PACK_BUFFER_BINDING, &prev);
    PBO.gen(2, PBO.buf);
    for (GLuint b : PBO.buf) {
        PBO.bind(GL_PIXEL_PACK_BUFFER, b);
        PBO.data(GL_PIXEL_PACK_BUFFER, (ptrdiff_t)w * h * 4, nullptr, GL_STREAM_READ);
    }
    PBO.bind(GL_PIXEL_PACK_BUFFER, (GLuint)prev);
    PBO.pending[0] = PBO.pending[1] = false;
    PBO.next = 0;
    PBO.on = PBO.buf[0] && PBO.buf[1];
}

// Copies a finished readback into the frame Comet shows. Its pixel buffer must be bound.
static bool pboCollect(int j);

// --- 3D games straight to the screen ------------------------------------------------------------
// Every 3D frame used to travel from the GPU to the CPU and back (read, then uploaded to SDL's
// texture) and the CPU waited for it: N64 games ran well under 30 fps on the Switch. Now, while
// a 3D game plays with nothing drawn over it, the frame is copied on the GPU from the core's
// framebuffer to the screen (glBlitFramebuffer) and shown. Menus, messages and achievement
// banners still go through SDL: for those frames it's read back as before. "3D output:
// Compatible" in the pause menu turns this off for a game.
#ifndef GL_READ_FRAMEBUFFER
#define GL_READ_FRAMEBUFFER 0x8CA8
#endif
#ifndef GL_DRAW_FRAMEBUFFER
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#endif
#ifndef GL_READ_FRAMEBUFFER_BINDING
#define GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#endif
#ifndef GL_DRAW_FRAMEBUFFER_BINDING
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_COLOR_BUFFER_BIT
#define GL_COLOR_BUFFER_BIT 0x4000
#endif
#ifndef GL_SCISSOR_TEST
#define GL_SCISSOR_TEST 0x0C11
#endif
#ifndef GL_SCISSOR_BOX
#define GL_SCISSOR_BOX 0x0C10
#endif
#ifndef GL_COLOR_CLEAR_VALUE
#define GL_COLOR_CLEAR_VALUE 0x0C22
#endif
#ifndef GL_NEAREST
#define GL_NEAREST 0x2600
#endif
static struct {
    void(LR_GLAPI* blit)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) = nullptr;
    void(LR_GLAPI* bindFb)(GLenum, GLuint) = nullptr;
    void(LR_GLAPI* clear)(GLbitfield) = nullptr;
    void(LR_GLAPI* clearColor)(float, float, float, float) = nullptr;
    void(LR_GLAPI* enable)(GLenum) = nullptr;
    void(LR_GLAPI* disable)(GLenum) = nullptr;
    unsigned char(LR_GLAPI* isEnabled)(GLenum) = nullptr;
    void(LR_GLAPI* getInt)(GLenum, GLint*) = nullptr;
    void(LR_GLAPI* getFloat)(GLenum, float*) = nullptr;
    void(LR_GLAPI* scissor)(GLint, GLint, GLsizei, GLsizei) = nullptr;
    void(LR_GLAPI* colorMask)(unsigned char, unsigned char, unsigned char, unsigned char) = nullptr;
} DG;

static bool directSetup(const char* version) {
    if (getenv("COMET_NO_DIRECT") || (version && strncmp(version, "OpenGL ES 2", 11) == 0)) return false;
    *(void**)&DG.blit = SDL_GL_GetProcAddress("glBlitFramebuffer");
    *(void**)&DG.bindFb = SDL_GL_GetProcAddress("glBindFramebuffer");
    *(void**)&DG.clear = SDL_GL_GetProcAddress("glClear");
    *(void**)&DG.clearColor = SDL_GL_GetProcAddress("glClearColor");
    *(void**)&DG.enable = SDL_GL_GetProcAddress("glEnable");
    *(void**)&DG.disable = SDL_GL_GetProcAddress("glDisable");
    *(void**)&DG.isEnabled = SDL_GL_GetProcAddress("glIsEnabled");
    *(void**)&DG.getInt = SDL_GL_GetProcAddress("glGetIntegerv");
    *(void**)&DG.getFloat = SDL_GL_GetProcAddress("glGetFloatv");
    *(void**)&DG.scissor = SDL_GL_GetProcAddress("glScissor");
    *(void**)&DG.colorMask = SDL_GL_GetProcAddress("glColorMask");
    return DG.blit && DG.bindFb && DG.clear && DG.clearColor && DG.enable && DG.disable && DG.isEnabled &&
           DG.getInt && DG.getFloat && DG.scissor && DG.colorMask;
}

static bool hwRendering() { return HW.on; }
static uintptr_t hwFramebuffer() { return HW.fbo; }
static retro_proc_address_t hwProc(const char* sym) { return (retro_proc_address_t)SDL_GL_GetProcAddress(sym); }
static void coreContext() { if (HW.on && HW.coreCtx) SDL_GL_MakeCurrent(P.win, HW.coreCtx); }
static void menuContext() { if (HW.on && HW.sdlCtx) SDL_GL_MakeCurrent(P.win, HW.sdlCtx); }

static bool hwStart(std::string& err) {
    HW.sdlCtx = SDL_GL_GetCurrentContext();
    const retro_hw_render_callback& cb = HW.cb;
    SDL_GL_ResetAttributes();
    switch (cb.context_type) {
        case RETRO_HW_CONTEXT_OPENGLES2:
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
            break;
        case RETRO_HW_CONTEXT_OPENGLES3:
        case RETRO_HW_CONTEXT_OPENGLES_VERSION:
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, cb.version_major ? cb.version_major : 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, cb.version_major ? cb.version_minor : 0);
            break;
        case RETRO_HW_CONTEXT_OPENGL_CORE:
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, cb.version_major ? cb.version_major : 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, cb.version_major ? cb.version_minor : 3);
            break;
        default:  // RETRO_HW_CONTEXT_OPENGL: the old fixed profile
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
            break;
    }
#ifdef COMET_PC
    // A PC driver gives desktop OpenGL: cores asking for OpenGL ES get a compatibility context.
    if (cb.context_type == RETRO_HW_CONTEXT_OPENGLES2 || cb.context_type == RETRO_HW_CONTEXT_OPENGLES3 ||
        cb.context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    }
#endif
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    HW.coreCtx = SDL_GL_CreateContext(P.win);
    if (!HW.coreCtx) {
        err = std::string("Couldn't start the graphics for this emulator: ") + SDL_GetError();
        SDL_GL_MakeCurrent(P.win, HW.sdlCtx);
        return false;
    }
    SDL_GL_MakeCurrent(P.win, HW.coreCtx);
#ifdef COMET_PC
    if (!pcGLLoad()) {
        err = "This PC's graphics driver is missing OpenGL features this emulator needs";
        SDL_GL_MakeCurrent(P.win, HW.sdlCtx);
        return false;
    }
#endif
    HW.w = std::clamp((int)std::max(P.av.geometry.max_width, P.av.geometry.base_width), 320, 1920);
    HW.h = std::clamp((int)std::max(P.av.geometry.max_height, P.av.geometry.base_height), 240, 1080);
    glGenFramebuffers(1, &HW.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, HW.fbo);
    glGenTextures(1, &HW.color);
    glBindTexture(GL_TEXTURE_2D, HW.color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, HW.w, HW.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, HW.color, 0);
    if (cb.depth) {
        glGenRenderbuffers(1, &HW.depth);
        glBindRenderbuffer(GL_RENDERBUFFER, HW.depth);
        const GLenum DEPTH24_STENCIL8 = 0x88F0, DEPTH_STENCIL_ATTACHMENT = 0x821A;
        if (cb.stencil) {
            glRenderbufferStorage(GL_RENDERBUFFER, DEPTH24_STENCIL8, HW.w, HW.h);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, HW.depth);
        } else {
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, HW.w, HW.h);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, HW.depth);
        }
    }
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    logLine("hardware rendering: context type %d v%u.%u, framebuffer %dx%d status 0x%x, GL %s", (int)cb.context_type,
            cb.version_major, cb.version_minor, HW.w, HW.h, (unsigned)status, (const char*)glGetString(GL_VERSION));
    HW.px.resize((size_t)HW.w * HW.h * 4);
    pboSetup(HW.w, HW.h, (const char*)glGetString(GL_VERSION));
    HW.directOk = directSetup((const char*)glGetString(GL_VERSION));
    logLine("3D output: %s", HW.directOk ? "straight to the screen" : "through SDL");
#if !defined(COMET_PC) || defined(COMET_TEST_SWITCH_READ)
    logLine("frame readback: just before the next frame");
#else
    logLine("frame readback: %s", PBO.on ? "in the background (pixel buffers)" : "waits for each frame");
#endif
    // GPU cores keep a cache of compiled shaders (N64's GLideN64: <BIOS folder>/Mupen64plus/*.shaders).
    // A damaged one crashes the core while it sets up its graphics, for every game. A marker file
    // shows when the last start died right there: then the cache is cleared and rebuilt.
    std::string marker = P.saveDir + "/.graphics-starting";
    if (exists(marker)) {
        int cleared = 0;
        for (const std::string& dir : {P.systemDir + "/Mupen64plus", P.systemDir}) {
            if (DIR* d = opendir(dir.c_str())) {
                while (dirent* e = readdir(d)) {
                    std::string n = e->d_name;
                    if (n.find(".shaders") != std::string::npos && remove((dir + "/" + n).c_str()) == 0) cleared++;
                }
                closedir(d);
            }
        }
        logLine("the last start crashed while setting up the graphics: cleared %d shader cache file(s)", cleared);
    }
    writeFile(marker, "", 0);
    g_traceEnv = true;
    if (cb.context_reset) cb.context_reset();
    g_traceEnv = false;
    remove(marker.c_str());
    logLine("core graphics context ready");
    SDL_GL_MakeCurrent(P.win, HW.sdlCtx);
    HW.out = SDL_CreateTexture(P.ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, HW.w, HW.h);
    return HW.out != nullptr;
}

// Called by the core (inside retro_run, its context current) when a GPU frame is done.
static void hwReadNow(unsigned w, unsigned h);

static void hwFrameDone(unsigned w, unsigned h) {
    w = std::min<unsigned>(w, HW.w);
    h = std::min<unsigned>(h, HW.h);
    if (!w || !h) return;
    if (g_direct) {  // it stays on the GPU; hwPresentDirect copies it to the screen
        HW.directW = w;
        HW.directH = h;
        HW.outStale = true;
        HW.readPending = false;
        return;
    }
    if (HW.outStale) {  // back to SDL after direct frames: this one is needed now, not next time
        HW.outStale = false;
        HW.readPending = false;
        hwReadNow(w, h);
        return;
    }
#if !defined(COMET_PC) || defined(COMET_TEST_SWITCH_READ)
    // Switch: read this frame just before the next one runs, not now. In between Comet draws its
    // screen and waits for the display, which gives the GPU time to finish the frame, so the
    // read hardly waits (it used to hold the CPU until the GPU was done, every frame).
    HW.readW = w;
    HW.readH = h;
    HW.readPending = true;
    return;
#endif
    glBindFramebuffer(GL_FRAMEBUFFER, HW.fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    if (PBO.on) {
        GLint prev = 0;
        PBO.getInt(GL_PIXEL_PACK_BUFFER_BINDING, &prev);  // the core may use pixel buffers too
        int i = PBO.next;
        PBO.bind(GL_PIXEL_PACK_BUFFER, PBO.buf[i]);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);  // queued: returns at once
        PBO.w[i] = (int)w;
        PBO.h[i] = (int)h;
        PBO.pending[i] = true;
        PBO.next = i ^ 1;
        if (PBO.pending[PBO.next]) {  // the frame before: the GPU has had a whole frame to finish it
            PBO.bind(GL_PIXEL_PACK_BUFFER, PBO.buf[PBO.next]);
            pboCollect(PBO.next);
        }
        PBO.bind(GL_PIXEL_PACK_BUFFER, (GLuint)prev);
        if (PBO.on) return;
    }
    GLint packBuf = 0;
    if (PBO.getInt) PBO.getInt(GL_PIXEL_PACK_BUFFER_BINDING, &packBuf);
    if (packBuf) PBO.bind(GL_PIXEL_PACK_BUFFER, 0);  // into memory, not a buffer the core has bound
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, HW.px.data());
    if (packBuf) PBO.bind(GL_PIXEL_PACK_BUFFER, (GLuint)packBuf);
    HW.frameW = w;
    HW.frameH = h;
    HW.fresh = true;
}

static bool pboCollect(int j) {
    PBO.pending[j] = false;
    size_t n = (size_t)PBO.w[j] * PBO.h[j] * 4;
    void* p = n <= HW.px.size() ? PBO.map(GL_PIXEL_PACK_BUFFER, 0, (ptrdiff_t)n, GL_MAP_READ_BIT) : nullptr;
    if (!p) {
        PBO.on = false;  // the driver can't: read frames the old way from now on
        logLine("frame readback: pixel buffers failed, waiting for each frame instead");
        return false;
    }
    memcpy(HW.px.data(), p, n);
    PBO.unmap(GL_PIXEL_PACK_BUFFER);
    HW.frameW = PBO.w[j];
    HW.frameH = PBO.h[j];
    HW.fresh = true;
    return true;
}

// The core repeated its last frame (nothing new drawn): show the one still waiting, if any.
static void hwDupe() {
    if (!HW.on || !PBO.on) return;
    int j = PBO.next ^ 1;  // the newest readback
    if (!PBO.pending[j]) return;
    GLint prev = 0;
    PBO.getInt(GL_PIXEL_PACK_BUFFER_BINDING, &prev);
    PBO.bind(GL_PIXEL_PACK_BUFFER, PBO.buf[j]);
    pboCollect(j);
    PBO.bind(GL_PIXEL_PACK_BUFFER, (GLuint)prev);
}

// With the menu's context current again: hand the frame to the texture that gets drawn.
static void hwPresent() {
    if (!HW.on || !HW.fresh || !HW.out) return;
    HW.fresh = false;
    SDL_Rect r{0, 0, HW.frameW, HW.frameH};
    SDL_UpdateTexture(HW.out, &r, HW.px.data(), HW.frameW * 4);
    lastW = HW.frameW;
    lastH = HW.frameH;
}

// Reads the core's framebuffer straight away (the CPU waits for the GPU): for the menus, a
// resume point's picture, and the first frame after direct ones.
static void hwReadNow(unsigned w, unsigned h) {
    GLint packBuf = 0;
    if (PBO.getInt) PBO.getInt(GL_PIXEL_PACK_BUFFER_BINDING, &packBuf);
    if (packBuf) PBO.bind(GL_PIXEL_PACK_BUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, HW.fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, HW.px.data());
    if (packBuf) PBO.bind(GL_PIXEL_PACK_BUFFER, (GLuint)packBuf);
    HW.frameW = w;
    HW.frameH = h;
    HW.fresh = true;
}

// The frame the core finished last time (Switch), read before the core draws over it.
static void hwReadPending() {
    if (!HW.readPending) return;
    HW.readPending = false;
    glBindFramebuffer(GL_FRAMEBUFFER, HW.fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, HW.readW, HW.readH, GL_RGBA, GL_UNSIGNED_BYTE, HW.px.data());
    HW.frameW = HW.readW;
    HW.frameH = HW.readH;
    HW.fresh = true;
}

// One emulated frame, whichever way the core draws.
static void writeCheats();
static void runCore() {
    static int runs = 0;
    if (runs < 2) logLine(runs == 0 ? "running the first frame" : "second frame");  // traces a crash at the start
    coreContext();
    hwReadPending();
    writeCheats();
    retro_run();
    if (!g_direct) {
        menuContext();
        hwPresent();
    }
    if (runs < 2 && ++runs == 1) logLine("first frame done");
}

static void videoCb(const void* data, unsigned w, unsigned h, size_t pitch) {
    if (data == RETRO_HW_FRAME_BUFFER_VALID) {
        if (HW.on) hwFrameDone(w, h);
        return;
    }
    if (!data) { hwDupe(); return; }  // duplicate frame: keep the last one
    setTexture(w, h);
    int bpp = P.fmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
    void* px;
    int texPitch;
    SDL_Rect r{0, 0, (int)w, (int)h};
    if (SDL_LockTexture(P.tex, &r, &px, &texPitch) == 0) {
        for (unsigned y = 0; y < h; y++)
            memcpy((uint8_t*)px + y * texPitch, (const uint8_t*)data + y * pitch, w * bpp);
        if (P.fmt == RETRO_PIXEL_FORMAT_XRGB8888)  // X byte isn't guaranteed to be opaque
            for (unsigned y = 0; y < h; y++) {
                uint32_t* row = (uint32_t*)((uint8_t*)px + y * texPitch);
                for (unsigned x = 0; x < w; x++) row[x] |= 0xff000000;
            }
        else if (P.fmt == RETRO_PIXEL_FORMAT_0RGB1555)
            for (unsigned y = 0; y < h; y++) {
                uint16_t* row = (uint16_t*)((uint8_t*)px + y * texPitch);
                for (unsigned x = 0; x < w; x++) row[x] |= 0x8000;
            }
        SDL_UnlockTexture(P.tex);
    }
    lastW = w;
    lastH = h;
}

// Sound goes to the Switch a frame's worth at a time. An emulator's frame rate never exactly
// matches the screen's 60 Hz (SNES 60.1, many NTSC systems 59.94), and some frames take longer
// than others (N64), so the waiting sound slowly drains or piles up; dropping or running out made
// pops and static. Instead the pace is nudged (at most half a percent, too little to hear) to keep
// about 70 ms waiting: each frame's sound is stretched or squeezed a little to fit.
static struct {
    double pos = 0;            // where the next output sample falls in the incoming sound
    int16_t last[2] = {0, 0};  // the previous frame's last sample, to blend from
    bool primed = false;
} AR;

static void audioReset() {
    AR = {};
}

static void queueAudio(const int16_t* d, size_t frames) {
    if (!P.audio || !frames) return;
    const double perSec = P.sampleRate * 4;  // bytes of sound a second (16-bit stereo)
    double waiting = SDL_GetQueuedAudioSize(P.audio) / perSec;
    if (waiting > 0.25) return;  // far too much (after a pause or fast-forward): let it play out
    const double target = 0.07;
    if (waiting < 0.005 && !AR.primed) {  // empty (start, or after a stall): a little silence first
        static int16_t quiet[2 * 1024];
        size_t pad = std::min<size_t>(1024, (size_t)(P.sampleRate * 0.03));
        SDL_QueueAudio(P.audio, quiet, (Uint32)(pad * 4));
        waiting += pad * 4 / perSec;
    }
    AR.primed = waiting > 0.005;
    double adjust = std::clamp((target - waiting) / target, -1.0, 1.0) * 0.005;
    double step = 1.0 / (1.0 + adjust);  // input samples per output sample
    static std::vector<int16_t> out;
    out.clear();
    out.reserve((size_t)(frames / step) * 2 + 8);
    // Linear blend between neighbouring samples; position -1 is the previous frame's last sample.
    double pos = AR.pos;
    while (pos < (double)frames - 1) {
        long i = (long)std::floor(pos);
        double f = pos - i;
        for (int c = 0; c < 2; c++) {
            double a = i < 0 ? AR.last[c] : d[i * 2 + c];
            double b = d[(i + 1) * 2 + c];
            out.push_back((int16_t)std::lround(a + (b - a) * f));
        }
        pos += step;
    }
    AR.pos = pos - (double)(frames - 1) - 1.0;  // carried into the next frame (relative to its first sample, minus one)
    AR.last[0] = d[(frames - 1) * 2];
    AR.last[1] = d[(frames - 1) * 2 + 1];
    if (!out.empty()) SDL_QueueAudio(P.audio, out.data(), (Uint32)(out.size() * 2));
}

static void audioSampleCb(int16_t l, int16_t r) {
    P.audioBuf.push_back(l);
    P.audioBuf.push_back(r);
}

static size_t audioBatchCb(const int16_t* d, size_t frames) {
    P.audioBuf.insert(P.audioBuf.end(), d, d + frames * 2);  // queued once per shown frame
    return frames;
}

// Switch buttons to RetroPad by position (the Switch's A is on the right, like the RetroPad's A).
static const struct {
    uint64_t nx;
    unsigned id;
} BUTTONS[] = {
    {HidNpadButton_B, RETRO_DEVICE_ID_JOYPAD_B},       {HidNpadButton_Y, RETRO_DEVICE_ID_JOYPAD_Y},
    {HidNpadButton_Minus, RETRO_DEVICE_ID_JOYPAD_SELECT}, {HidNpadButton_Plus, RETRO_DEVICE_ID_JOYPAD_START},
    {HidNpadButton_Up, RETRO_DEVICE_ID_JOYPAD_UP},     {HidNpadButton_Down, RETRO_DEVICE_ID_JOYPAD_DOWN},
    {HidNpadButton_Left, RETRO_DEVICE_ID_JOYPAD_LEFT}, {HidNpadButton_Right, RETRO_DEVICE_ID_JOYPAD_RIGHT},
    {HidNpadButton_A, RETRO_DEVICE_ID_JOYPAD_A},       {HidNpadButton_X, RETRO_DEVICE_ID_JOYPAD_X},
    {HidNpadButton_L, RETRO_DEVICE_ID_JOYPAD_L},       {HidNpadButton_R, RETRO_DEVICE_ID_JOYPAD_R},
    {HidNpadButton_ZL, RETRO_DEVICE_ID_JOYPAD_L2},     {HidNpadButton_ZR, RETRO_DEVICE_ID_JOYPAD_R2},
    {HidNpadButton_StickL, RETRO_DEVICE_ID_JOYPAD_L3}, {HidNpadButton_StickR, RETRO_DEVICE_ID_JOYPAD_R3},
};

static void inputPollCb() {}

// --- button layouts ----------------------------------------------------------------------------
// Which physical button (an entry of BUTTONS, by position) presses each RetroPad button, and which
// ones repeat by themselves while held (turbo). Saved for every game of a system
// (remaps/<core>.ini, which Lumrift syncs to your other devices through your account) or for one
// game (games/<core>/<game>.remap, which wins). The line is "layout = <16 hex bytes>:<turbo mask>".
static const int NBUTTONS = (int)(sizeof(BUTTONS) / sizeof(BUTTONS[0]));
static struct {
    uint8_t src[16];       // RetroPad id -> BUTTONS index (0xff: nothing)
    uint16_t turbo = 0;    // RetroPad ids that repeat while held
    bool game = false;     // this game's own layout (otherwise the system's)
    bool custom = false;   // differs from the default
} RM;
static unsigned g_frame = 0;  // counts shown frames (turbo's rhythm)

static void remapDefault() {
    for (int r = 0; r < 16; r++) {
        RM.src[r] = 0xff;
        for (int i = 0; i < NBUTTONS; i++)
            if ((int)BUTTONS[i].id == r) RM.src[r] = (uint8_t)i;
    }
    RM.turbo = 0;
}

static std::string remapSystemPath() { return std::string(ROOT) + "/remaps/" + COMET_CORE + ".ini"; }
static std::string remapGamePath();

static bool remapParse(const std::string& path) {
    std::vector<uint8_t> d;
    if (!readFile(path, d)) return false;
    std::string t(d.begin(), d.end());
    size_t p = t.find("layout = ");
    if (p == std::string::npos) return false;
    std::string v = t.substr(p + 9, 37);
    if (v.size() < 37 || v[32] != ':') return false;
    for (int r = 0; r < 16; r++) {
        unsigned b = (unsigned)strtoul(v.substr(r * 2, 2).c_str(), nullptr, 16);
        RM.src[r] = b < (unsigned)NBUTTONS ? (uint8_t)b : 0xff;
    }
    RM.turbo = (uint16_t)strtoul(v.substr(33, 4).c_str(), nullptr, 16);
    return true;
}

// The built-in players kept a game's layout as "<RetroPad id> = <button bits>": read once, then saved as Comet's own.
static bool remapFromEngine();

static void remapLoad() {
    remapDefault();
    RM.game = remapParse(remapGamePath()) || remapFromEngine();
    if (!RM.game && !remapParse(remapSystemPath())) remapDefault();
    uint8_t def[16];
    uint16_t t = RM.turbo;
    memcpy(def, RM.src, 16);
    remapDefault();
    RM.custom = memcmp(def, RM.src, 16) != 0 || t != 0;
    memcpy(RM.src, def, 16);
    RM.turbo = t;
}

static void remapSave() {
    char line[64];
    int n = 0;
    for (int r = 0; r < 16; r++) n += snprintf(line + n, sizeof line - n, "%02x", RM.src[r]);
    snprintf(line + n, sizeof line - n, ":%04x", RM.turbo);
    std::string body = std::string("# Lumrift Comet button layout (Controls in the pause menu)\nlayout = ") + line + "\n";
    if (RM.game) {
        mkdirs(std::string(ROOT) + "/games/" + COMET_CORE);
        writeFile(remapGamePath(), body.data(), body.size());
    } else {
        mkdirs(std::string(ROOT) + "/remaps");
        writeFile(remapSystemPath(), body.data(), body.size());
    }
}

// The RetroPad buttons a set of physical buttons presses, with the layout and turbo applied.
static uint16_t retroMaskOf(uint64_t h) {
    uint16_t m = 0;
    bool turboOn = (g_frame / 3) % 2 == 0;  // ten presses a second at 60 fps
    for (int r = 0; r < 16; r++) {
        uint8_t i = RM.src[r];
        if (i >= NBUTTONS || !(h & BUTTONS[i].nx)) continue;
        if ((RM.turbo & (1u << r)) && !turboOn) continue;
        m |= (uint16_t)(1u << r);
    }
    return m;
}

// What the core calls each button (from its input descriptors), for the Controls menu.
static std::string g_buttonNames[16];
static void noteDescriptors(const retro_input_descriptor* d) {
    for (; d && d->description; d++)
        if (d->port == 0 && (d->device & RETRO_DEVICE_MASK) == RETRO_DEVICE_JOYPAD && d->id < 16 && g_buttonNames[d->id].empty())
            g_buttonNames[d->id] = d->description;
}

// --- rumble ------------------------------------------------------------------------------------
static uint16_t g_rumble[4][2];  // [port][strong, weak], as the core last asked
static uint16_t g_rumbleSent[4][2];
#ifndef COMET_PC
static HidVibrationDeviceHandle g_vib[4][2];
static u32 g_vibStyle[4];
#endif

static bool RETRO_CALLCONV rumbleSet(unsigned port, enum retro_rumble_effect effect, uint16_t strength) {
    if (port > 3 || (effect != RETRO_RUMBLE_STRONG && effect != RETRO_RUMBLE_WEAK)) return false;
    g_rumble[port][effect == RETRO_RUMBLE_STRONG ? 0 : 1] = strength;
    return true;
}

// Sends rumble changes to the controllers (once a frame). stop: everything off (menus, quitting).
static void rumbleApply(bool stop = false) {
    for (int p = 0; p < 4; p++) {
        uint16_t strong = stop ? 0 : g_rumble[p][0], weak = stop ? 0 : g_rumble[p][1];
#ifdef COMET_PC
        static Uint32 refreshed[4];
        bool on = strong || weak;
        if (strong == g_rumbleSent[p][0] && weak == g_rumbleSent[p][1] && !(on && SDL_GetTicks() - refreshed[p] > 400)) continue;
        refreshed[p] = SDL_GetTicks();
        pcRumble(p, strong, weak);
#else
        if (strong == g_rumbleSent[p][0] && weak == g_rumbleSent[p][1]) continue;
        // Player 1 may be handheld; the others are Pro Controllers or Joy-Con pairs.
        u32 style = padGetStyleSet(&P.pads[p]);
        if (!style) { g_rumbleSent[p][0] = strong; g_rumbleSent[p][1] = weak; continue; }
        if (style != g_vibStyle[p]) {
            HidNpadIdType id = (p == 0 && (style & HidNpadStyleTag_NpadHandheld)) ? HidNpadIdType_Handheld : (HidNpadIdType)(HidNpadIdType_No1 + p);
            HidNpadStyleTag tag = (style & HidNpadStyleTag_NpadHandheld) ? HidNpadStyleTag_NpadHandheld
                                : (style & HidNpadStyleTag_NpadFullKey) ? HidNpadStyleTag_NpadFullKey : HidNpadStyleTag_NpadJoyDual;
            if (R_FAILED(hidInitializeVibrationDevices(g_vib[p], tag == HidNpadStyleTag_NpadFullKey ? 1 : 2, id, tag))) continue;
            g_vibStyle[p] = style;
        }
        int n = (g_vibStyle[p] & HidNpadStyleTag_NpadFullKey) && !(g_vibStyle[p] & HidNpadStyleTag_NpadHandheld) ? 1 : 2;
        HidVibrationValue v[2];
        for (int k = 0; k < 2; k++) {
            v[k].amp_low = strong / 65535.f;
            v[k].freq_low = 160.f;
            v[k].amp_high = weak / 65535.f;
            v[k].freq_high = 320.f;
        }
        hidSendVibrationValues(g_vib[p], v, n);
#endif
        g_rumbleSent[p][0] = strong;
        g_rumbleSent[p][1] = weak;
    }
}

// Systems whose games read a real analog stick. On every other system the left stick moves like
// the D-pad, as it does in Lumrift's built-in engine.
static bool analogCore() {
    static const char* const ANALOG[] = {"mupen64plus_next", "ppsspp", "flycast", "pcsx_rearmed"};
    for (const char* c : ANALOG)
        if (!strcmp(COMET_CORE, c)) return true;
    return false;
}

// The left stick as D-pad directions: past a third of the way, so diagonals still register.
static uint64_t stickAsDpad(unsigned port) {
    const HidAnalogStickState& s = P.sticks[port][0];
    const int t = 0x7fff / 3;
    uint64_t d = 0;
    if (s.x < -t) d |= HidNpadButton_Left;
    if (s.x > t) d |= HidNpadButton_Right;
    if (s.y > t) d |= HidNpadButton_Up;
    if (s.y < -t) d |= HidNpadButton_Down;
    return d;
}

// One player's controller as the game sees it: this device's own buttons and sticks, or in a
// Riftplay game the two players' (port 1 the host's, port 2 the friend's).
static bool g_netFrame = false;
static riftplay::Pad g_net[2];
static bool g_netGuest = false;  // playing the Riftplay host's game: none of its saves are this player's

static riftplay::Pad padOf(unsigned port) {
    riftplay::Pad p;
    uint64_t h = P.held[port];
    if (!analogCore()) h |= stickAsDpad(port);
    if (G.swapAB) {
        uint64_t a = h & HidNpadButton_A, b = h & HidNpadButton_B;
        h = (h & ~(uint64_t)(HidNpadButton_A | HidNpadButton_B)) | (a ? HidNpadButton_B : 0) | (b ? HidNpadButton_A : 0);
    }
    if (port == 0 && G.hotkeys) h &= ~(uint64_t)(HidNpadButton_ZL | HidNpadButton_ZR);  // they rewind / fast-forward
    p.mask = retroMaskOf(h);
    for (int s = 0; s < 2; s++) {
        p.ax[s * 2] = (int16_t)std::clamp((int)P.sticks[port][s].x, -0x7fff, 0x7fff);
        p.ax[s * 2 + 1] = (int16_t)std::clamp(-(int)P.sticks[port][s].y, -0x7fff, 0x7fff);  // libretro: +y is down
    }
    return p;
}

static int16_t inputStateCb(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port > 3) return 0;
    if (G.gun && GUN.device && port == GUN.port) {
        unsigned dev = device & RETRO_DEVICE_MASK;
        const bool off = GUN.reload || GUN.x < -1 || GUN.x > 1 || GUN.y < -1 || GUN.y > 1;
        const int16_t sx = (int16_t)std::clamp(GUN.x * 32767.f, -32767.f, 32767.f), sy = (int16_t)std::clamp(GUN.y * 32767.f, -32767.f, 32767.f);
        if (dev == RETRO_DEVICE_LIGHTGUN) {
            switch (id) {
                case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X: return off ? -32768 : sx;
                case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y: return off ? -32768 : sy;
                case RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN: return off ? 1 : 0;
                case RETRO_DEVICE_ID_LIGHTGUN_TRIGGER: return GUN.trigger || GUN.reload ? 1 : 0;
                case RETRO_DEVICE_ID_LIGHTGUN_RELOAD: return GUN.reload ? 1 : 0;
                case RETRO_DEVICE_ID_LIGHTGUN_AUX_A: return P.held[0] & HidNpadButton_A ? 1 : 0;
                case RETRO_DEVICE_ID_LIGHTGUN_AUX_B: return P.held[0] & HidNpadButton_B ? 1 : 0;
                case RETRO_DEVICE_ID_LIGHTGUN_START: return P.held[0] & HidNpadButton_Plus ? 1 : 0;
                case RETRO_DEVICE_ID_LIGHTGUN_SELECT: return P.held[0] & HidNpadButton_Minus ? 1 : 0;
                default: return 0;
            }
        }
        if (dev == RETRO_DEVICE_POINTER) {
            if (id == RETRO_DEVICE_ID_POINTER_X) return sx;
            if (id == RETRO_DEVICE_ID_POINTER_Y) return sy;
            if (id == RETRO_DEVICE_ID_POINTER_PRESSED) return GUN.trigger ? 1 : 0;
            if (id == RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN) return off ? 1 : 0;
            return 0;
        }
        if (port != 0) return 0;  // the gun's own port has no pad
    }
    riftplay::Pad p;
    if (g_netFrame) {
        if (port < 2) p = g_net[port];
    } else {
        p = padOf(port);
    }
    device &= RETRO_DEVICE_MASK;
    if (device == RETRO_DEVICE_JOYPAD) {
        if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return (int16_t)p.mask;
        return id < 16 && (p.mask & (1u << id)) ? 1 : 0;
    }
#ifdef COMET_PC
    if (device == RETRO_DEVICE_KEYBOARD) return port == 0 && !g_netFrame && pcKeyHeld(id) ? 1 : 0;  // computer systems
#endif
    if (device == RETRO_DEVICE_ANALOG) {
        if (index == RETRO_DEVICE_INDEX_ANALOG_BUTTON) return id < 16 && (p.mask & (1u << id)) ? 0x7fff : 0;
        int s = index == RETRO_DEVICE_INDEX_ANALOG_RIGHT ? 1 : 0;
        return p.ax[s * 2 + (id == RETRO_DEVICE_ID_ANALOG_X ? 0 : 1)];
    }
    return 0;
}

// Comet in place of one of Lumrift's built-in players (switch/lumrift/cores/<core>): it keeps using that player's folder,
// sdmc:/config/lumrift, for saves, states, cheats, BIOS files and options, so nothing has to move.
static std::string g_engineDir;
static bool g_builtIn = false;

static void loadOverrides(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        std::string l = line;
        size_t eq = l.find('=');
        if (l.empty() || l[0] == '#' || eq == std::string::npos) continue;
        auto trim = [](std::string t) {
            size_t a = t.find_first_not_of(" \t\r\n\""), b = t.find_last_not_of(" \t\r\n\"");
            return a == std::string::npos ? std::string() : t.substr(a, b - a + 1);
        };
        P.overrides[trim(l.substr(0, eq))] = trim(l.substr(eq + 1));
    }
    fclose(f);
}

#include "cheatfind.h"  // codes Comet writes into memory itself, and the cheat finder

static bool envCb(unsigned cmd, void* data) {
    if (g_traceEnv) logLine("  core request %u", cmd & ~RETRO_ENVIRONMENT_EXPERIMENTAL);
    switch (cmd & ~RETRO_ENVIRONMENT_EXPERIMENTAL) {
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
            ((retro_log_callback*)data)->log = logCb;
            return true;
        case RETRO_ENVIRONMENT_GET_CAN_DUPE:
            *(bool*)data = true;
            return true;
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
            retro_pixel_format f = *(const retro_pixel_format*)data;
            if (f > RETRO_PIXEL_FORMAT_RGB565) return false;
            P.fmt = f;
            if (P.tex) {
                SDL_DestroyTexture(P.tex);
                P.tex = nullptr;
                P.texW = P.texH = 0;
            }
            return true;
        }
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
            *(const char**)data = P.systemDir.c_str();
            return true;
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
            *(const char**)data = P.saveDir.c_str();
            return true;
        case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
            *(unsigned*)data = 0;  // classic options; every core supports them
            return true;
        case RETRO_ENVIRONMENT_SET_VARIABLES: {
            for (const retro_variable* v = (const retro_variable*)data; v && v->key; v++) {
                // "Description; first|second|third"
                std::string s = v->value ? v->value : "";
                Option o;
                size_t semi = s.find("; ");
                o.desc = semi == std::string::npos ? s : s.substr(0, semi);
                std::string vals = semi == std::string::npos ? "" : s.substr(semi + 2);
                for (size_t a = 0, b; a <= vals.size(); a = b + 1) {
                    b = vals.find('|', a);
                    if (b == std::string::npos) b = vals.size();
                    if (b > a) o.values.push_back(vals.substr(a, b - a));
                }
                // Overrides from sdmc:/config/lumrift-comet/options/<core>.opt ("key = value" lines),
                // which a launcher can write (for example, to skip a BIOS intro).
                auto ov = P.overrides.find(v->key);
                if (ov != P.overrides.end())
                    for (size_t k = 0; k < o.values.size(); k++)
                        if (o.values[k] == ov->second) o.cur = k;
                if (!P.options.count(v->key)) P.optionOrder.push_back(v->key);
                P.options[v->key] = o;
            }
            return true;
        }
        case RETRO_ENVIRONMENT_GET_VARIABLE: {
            retro_variable* v = (retro_variable*)data;
            auto it = P.options.find(v->key ? v->key : "");
            if (it == P.options.end() || it->second.values.empty()) {
                v->value = nullptr;
                return false;
            }
            v->value = it->second.values[it->second.cur].c_str();
            return true;
        }
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
            *(bool*)data = P.optionsChanged;
            P.optionsChanged = false;
            return true;
        case RETRO_ENVIRONMENT_SET_GEOMETRY: {
            const retro_game_geometry* g = (const retro_game_geometry*)data;
            P.av.geometry.base_width = g->base_width;
            P.av.geometry.base_height = g->base_height;
            P.aspect = g->aspect_ratio > 0 ? g->aspect_ratio : (float)g->base_width / g->base_height;
            return true;
        }
        case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
            P.av = *(const retro_system_av_info*)data;
            P.aspect = P.av.geometry.aspect_ratio > 0 ? P.av.geometry.aspect_ratio
                                                      : (float)P.av.geometry.base_width / P.av.geometry.base_height;
            return true;
        case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
            return true;
        case RETRO_ENVIRONMENT_GET_LANGUAGE:
            *(unsigned*)data = RETRO_LANGUAGE_ENGLISH;
            return true;
        case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO: {
            // Prefer a pad with sticks when the core offers one (PlayStation: DualShock), so
            // games that use the sticks get them.
            const retro_controller_info* info = (const retro_controller_info*)data;
            // A light gun? Port 2 first: that's where the Zapper (Duck Hunt), Super Scope and
            // Menacer plug in; the first port only when the core offers one nowhere else.
            for (unsigned port : {1u, 0u, 2u, 3u}) {
                unsigned nports = 0;
                while (info && nports < 4 && info[nports].types) nports++;
                if (port >= nports || GUN.device) continue;
                for (unsigned t = 0; t < info[port].num_types; t++) {
                    const retro_controller_description& d = info[port].types[t];
                    std::string n = d.desc ? d.desc : "";
                    bool gun = (d.id & RETRO_DEVICE_MASK) == RETRO_DEVICE_LIGHTGUN;
                    for (const char* w : {"Zapper", "Scope", "Menacer", "Justifier", "GunCon", "Light Gun", "Lightgun", "Light Phaser"})
                        if (n.find(w) != std::string::npos) gun = true;
                    if (gun) {
                        GUN.device = d.id;
                        GUN.port = port;
                        GUN.name = n.empty() ? "Light gun" : n;
                        break;
                    }
                }
            }
            for (unsigned port = 0; info && info[port].types && port < 4; port++)
                for (unsigned t = 0; t < info[port].num_types; t++) {
                    const retro_controller_description& d = info[port].types[t];
                    std::string n = d.desc ? d.desc : "";
                    // Only the pads made for this, by name (any case: PCSX ReARMed says "dualshock"):
                    // the PlayStation's DualShock, and Doom's and Quake's twin-stick "Gamepad Modern".
                    // Anything else of the "analog" type can be a paddle, sports pad, steering wheel or
                    // analog joystick that games ignore (Genesis listed a paddle first, so its games
                    // didn't respond); those systems keep the standard pad.
                    for (char& c : n) c = (char)tolower((unsigned char)c);
                    if (n.find("dualshock") != std::string::npos || n.find("gamepad modern") != std::string::npos) {
                        P.padDevice[port] = d.id;
                        break;
                    }
                }
            return true;
        }
        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
            noteDescriptors((const retro_input_descriptor*)data);
            return true;
        case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
            ((retro_rumble_interface*)data)->set_rumble_state = rumbleSet;
            return true;
        case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
        case RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO:
            return true;  // noted, nothing to do (these aren't memory maps: reading them as one crashed N64)
        case RETRO_ENVIRONMENT_SET_MEMORY_MAPS & ~RETRO_ENVIRONMENT_EXPERIMENTAL:  // (the flag is stripped from cmd above)
            ra::setMemoryMap((const retro_memory_map*)data);
            keepMemoryMap((const retro_memory_map*)data);
            return true;
        case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
            return true;
        case RETRO_ENVIRONMENT_SET_MESSAGE: {
            const retro_message* m = (const retro_message*)data;
            if (m && m->msg) toast("%s", m->msg);
            return true;
        }
        case RETRO_ENVIRONMENT_SHUTDOWN:
            P.running = false;
            return true;
#ifdef COMET_PC
        case 0x800003: {  // RetroArch's GET_CLEAR_ALL_THREAD_WAITS_CB: N64 (mupen64plus) calls it unchecked
            *(retro_environment_t*)data = [](unsigned, void*) -> bool { return true; };
            return true;
        }
#endif
#ifdef COMET_PC
        case RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK: {  // typed keys for computer systems
            static retro_keyboard_event_t kb = nullptr;
            const retro_keyboard_callback* k = (const retro_keyboard_callback*)data;
            kb = k ? k->callback : nullptr;
            if (kb) g_pcKeyEvent = [](bool down, unsigned key, uint32_t ch, uint16_t mods) { kb(down, key, ch, mods); };
            else g_pcKeyEvent = nullptr;
            return true;
        }
#endif
        case RETRO_ENVIRONMENT_SET_HW_RENDER: {
            retro_hw_render_callback* cb = (retro_hw_render_callback*)data;
            if (cb->context_type != RETRO_HW_CONTEXT_OPENGL && cb->context_type != RETRO_HW_CONTEXT_OPENGL_CORE &&
                cb->context_type != RETRO_HW_CONTEXT_OPENGLES2 && cb->context_type != RETRO_HW_CONTEXT_OPENGLES3 &&
                cb->context_type != RETRO_HW_CONTEXT_OPENGLES_VERSION)
                return false;  // Vulkan and the rest: not offered
            cb->get_current_framebuffer = hwFramebuffer;
            cb->get_proc_address = hwProc;
            HW.cb = *cb;
            HW.on = true;
            return true;
        }
        default:
            {  // note each request Comet doesn't handle, once (helps trace a core that misbehaves)
                static std::vector<unsigned> seen;
                unsigned c = cmd & ~RETRO_ENVIRONMENT_EXPERIMENTAL;
                if (std::find(seen.begin(), seen.end(), c) == seen.end() && seen.size() < 64) {
                    seen.push_back(c);
                    logLine("core asked for %u (not supported)", c);
                }
            }
            return false;
    }
}

// --- saves -----------------------------------------------------------------------------------
// --saves-from <folder>: a game that Lumrift's built-in engine usually plays (SNES), here for
// Riftplay. Its in-game save and resume point stay where that engine keeps them, so there's only
// ever one of each. Save states made in Comet's menu are still Comet's.
static std::string g_gameExt;  // the real file type, also for zipped games
static std::string sramPath() {
    if (!g_engineDir.empty()) return g_engineDir + "/saves/" + COMET_CORE + "/" + P.gameBase + ".srm";
    return P.saveDir + "/" + P.gameBase + ".srm";
}
// Slot 0 is ".state", others ".state1".."state9"; slot -1 is the automatic one saved on quit.
static std::string statePath(int slot) {
    if (slot < 0 && !g_engineDir.empty()) return g_engineDir + "/states/" + COMET_CORE + "/" + P.gameBase + ".auto";
    if (g_builtIn) return g_engineDir + "/states/" + COMET_CORE + "/" + P.gameBase + ".st" + std::to_string(slot);
    return P.saveDir + "/" + P.gameBase + (slot < 0 ? ".auto" : ".state" + (slot ? std::to_string(slot) : ""));
}

static std::string gameIniPath() { return std::string(ROOT) + "/games/" + COMET_CORE + "/" + P.gameBase + ".ini"; }
static std::string remapGamePath() { return std::string(ROOT) + "/games/" + COMET_CORE + "/" + P.gameBase + ".remap"; }

static bool remapFromEngine() {
    std::vector<uint8_t> d;
    if (!g_builtIn || !readFile(g_engineDir + "/engine/remaps/" + COMET_CORE + "/" + P.gameBase + ".ini", d)) return false;
    d.push_back(0);
    bool any = false;
    for (char* l = strtok((char*)d.data(), "\r\n"); l; l = strtok(nullptr, "\r\n")) {
        int id;
        unsigned long long nx;
        if (sscanf(l, " %d = %llu", &id, &nx) != 2 || id < 0 || id >= 16) continue;
        for (int i = 0; i < NBUTTONS; i++) if (BUTTONS[i].nx & nx) { RM.src[id] = (uint8_t)i; any = true; break; }
    }
    return any;
}

static void saveGameSettings() {
    mkdirs(std::string(ROOT) + "/games/" + COMET_CORE);
    char buf[200];
    int n = snprintf(buf, sizeof buf, "screen = %d\nsize = %d\nhotkeys = %d\nswap_ab = %d\nfast3d = %d\nfps = %d\ntimemachine = %d\nlight_gun = %d\n", G.screen,
                     G.size, G.hotkeys ? 1 : 0, G.swapAB ? 1 : 0, G.fast3d ? 1 : 0, G.fps ? 1 : 0, G.timeMachine ? 1 : 0, G.gun ? 1 : 0);
    writeFile(gameIniPath(), buf, n);
}

static void loadSram() {
    size_t n = retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    void* p = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    std::vector<uint8_t> d;
    if (n && p && readFile(sramPath(), d)) memcpy(p, d.data(), std::min(n, d.size()));
}

static void saveSram() {
    if (g_netGuest) return;
    size_t n = retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    void* p = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    if (!n || !p) return;
    std::vector<uint8_t> old;  // don't rewrite an unchanged save (kinder to the SD card)
    if (readFile(sramPath(), old) && old.size() == n && !memcmp(old.data(), p, n)) return;
    writeFile(sramPath(), p, n);
}

#include "fromretroarch.h"  // saves from RetroArch, copied the first time

// The save state buffer is made once, near the start (stateBuffer() after the first frames),
// and kept: by the time a player quits, a big game can have used nearly all the memory, and asking
// for 16 MB then failed and crashed Comet on the way back to Lumrift (Castlevania, Harvest Moon 64).
// (Plain malloc: the Switch build has C++ exceptions off, so a failed allocation is a return value.)
struct StateBuf {
    uint8_t* p = nullptr;
    size_t cap = 0;
    uint8_t* data() { return p; }
};
static StateBuf g_stateBuf;
static bool stateBuffer(size_t n) {
    if (g_stateBuf.cap >= n) return true;
    size_t want = n + n / 8;  // a little room in case the state grows
    uint8_t* q = (uint8_t*)realloc(g_stateBuf.p, want);
    if (!q) {
        logLine("not enough memory for a save state (%u KB)", (unsigned)(n >> 10));
        return false;
    }
    g_stateBuf.p = q;
    g_stateBuf.cap = want;
    return true;
}

static bool saveState(int slot) {
    size_t n = retro_serialize_size();
    if (!n || !stateBuffer(n)) return false;
    coreContext();
    bool ok = retro_serialize(g_stateBuf.data(), n);
    menuContext();
    return ok && writeFile(statePath(slot), g_stateBuf.data(), n);
}

// Next to the resume point: where it was made ("<game>.auto.from": platform and time), for
// Lumrift's Continue row ("From your PC"), and a small picture of the moment ("<game>.auto.bmp").
// While a menu is open the game slides over, so more of it shows beside the panel. How much of the
// screen the panel covers (panel() below); 0 when there isn't one.
static int g_covered = 0;
static float g_coveredK = 0;  // 0 to 1 while the panel slides in
static void drawGame();
static SDL_Surface* snapshot() {  // a 320x180 picture of the game as it is, without any menu
    int w = 0, h = 0;
    SDL_GetRendererOutputSize(P.ren, &w, &h);
    if (w <= 0 || h <= 0) return nullptr;
    const int covered = std::exchange(g_covered, 0);
    drawGame();
    g_covered = covered;
    SDL_Surface* full = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Surface* small = SDL_CreateRGBSurfaceWithFormat(0, 320, 180, 32, SDL_PIXELFORMAT_ARGB8888);
    bool ok = full && small && SDL_RenderReadPixels(P.ren, nullptr, SDL_PIXELFORMAT_ARGB8888, full->pixels, full->pitch) == 0 &&
              SDL_BlitScaled(full, nullptr, small, nullptr) == 0;
    if (full) SDL_FreeSurface(full);
    if (!ok && small) { SDL_FreeSurface(small); small = nullptr; }
    return small;
}
static void writeResumeInfo() {
    char from[96];
#ifdef COMET_PC
    const char* platform = "PC";
#else
    const char* platform = "Switch";
#endif
    int n = snprintf(from, sizeof from, "%s\t%lld\n", platform, (long long)time(nullptr));
    // (Not next to the built-in engine's: that engine wouldn't keep the note up to date.)
    if (g_engineDir.empty()) writeFile(statePath(-1) + ".from", from, n);
    if (SDL_Surface* small = snapshot()) {
        SDL_SaveBMP(small, (statePath(-1) + ".bmp").c_str());
        SDL_FreeSurface(small);
    }
}


// A resume point made without quitting: when the Switch's Home button is pressed (or the system
// takes the screen) and when the battery is nearly empty, so a dead battery or a closed app never
// loses the session. Lumrift's Continue picks it up, on this device or another.
// Riftplay that never got going (the friend didn't come) and was soon closed again: the game only
// sat at its start, so the resume point from before is worth more than one of that.
static bool g_riftAsked = false, g_riftPlayed = false;
static bool keepOldResume() { return g_riftAsked && !g_riftPlayed && g_frame < 4 * 60 * 60 && exists(statePath(-1)); }

static bool g_safetyReady = false;  // only once the game (and any resume point) is running
static Uint32 g_safetyLast = 0;
static bool tvWatching();
static void safetySave(const char* why) {
    if (g_netGuest || tvWatching()) return;  // Retro TV: nothing is saved while watching
    if (!g_safetyReady || (g_safetyLast && SDL_GetTicks() - g_safetyLast < 20000)) return;
    g_safetyLast = SDL_GetTicks();
    saveSram();
    if (keepOldResume()) return;
    bool ok = saveState(-1);
    if (ok) writeResumeInfo();
    logLine("safety resume point (%s): %s", why, ok ? "saved" : "failed");
    if (ok && strcmp(why, "battery") == 0) toast("Battery low: saved a resume point");
}

// Battery: checked every 30 seconds; at 5% or less and not charging, save once.
static void batteryCheck() {
    static Uint32 next = 0;
    static bool done = false;
    if (done || SDL_GetTicks() < next) return;
    next = SDL_GetTicks() + 30000;
    int pct = 100;
    bool charging = true;
#ifdef COMET_PC
    SDL_PowerState st = SDL_GetPowerInfo(nullptr, &pct);
    charging = st != SDL_POWERSTATE_ON_BATTERY;
#else
    u32 p = 100;
    PsmChargerType ct = PsmChargerType_Unconnected;
    if (R_FAILED(psmGetBatteryChargePercentage(&p))) return;
    psmGetChargerType(&ct);
    pct = (int)p;
    charging = ct != PsmChargerType_Unconnected;
#endif
    if (!charging && pct >= 0 && pct <= 5) {
        done = true;
        g_safetyLast = 0;
        safetySave("battery");
    }
}

static bool loadState(int slot) {
    FILE* f = fopen(statePath(slot).c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    bool ok = n > 0 && stateBuffer((size_t)n) && fread(g_stateBuf.data(), 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    if (!ok) return false;
    coreContext();
    ok = retro_unserialize(g_stateBuf.data(), (size_t)n);
    menuContext();
    return ok;
}

// Lumrift's colors (the same as lumrift.com).
static const SDL_Color C_TEXT{244, 238, 255, 255}, C_DIM{169, 156, 196, 255}, C_ACCENT{204, 119, 255, 255};

// --- rewind ----------------------------------------------------------------------------------
// Recent moments, compressed, in a ring of about 48 MB. Hold ZL to go back.
struct Rewind {
    std::vector<std::vector<uint8_t>> ring;
    size_t bytes = 0, head = 0, count = 0;
    std::vector<uint8_t> raw;
    int frame = 0, every = 2;
    static const size_t BUDGET = 48u << 20;

    void reset() { ring.clear(); bytes = head = count = 0; }
    bool off = false;  // turned off for this game when memory ran out (see outOfMemory)
    void capture() {
        if (off) return;
        size_t n = retro_serialize_size();
        if (!n) return;
        every = n > (512u << 10) ? 8 : n > (128u << 10) ? 4 : 2;
        if (++frame % every) return;
        raw.resize(n);
        if (!retro_serialize(raw.data(), n)) return;
        uLongf cap = compressBound(n);
        std::vector<uint8_t> z(cap + 8);
        memcpy(z.data(), &n, 8);
        if (compress2(z.data() + 8, &cap, raw.data(), n, 1) != Z_OK) return;
        z.resize(cap + 8);
        z.shrink_to_fit();
        size_t slots = std::max<size_t>(16, BUDGET / std::max<size_t>(1, z.size()));
        if (ring.size() != slots) { reset(); ring.resize(slots); }
        bytes -= ring[head].size();
        bytes += z.size();
        ring[head] = std::move(z);
        head = (head + 1) % ring.size();
        count = std::min(count + 1, ring.size());
    }
    bool step() {  // back one capture; false when nothing older is kept
        if (!count) return false;
        head = (head + ring.size() - 1) % ring.size();
        std::vector<uint8_t>& z = ring[head];
        count--;
        if (z.size() < 8) return false;
        size_t n;
        memcpy(&n, z.data(), 8);
        raw.resize(n);
        uLongf out = n;
        if (uncompress(raw.data(), &out, z.data() + 8, z.size() - 8) != Z_OK) return false;
        return retro_unserialize(raw.data(), n);
    }
} RW;

// --- time machine ----------------------------------------------------------------------------
// A quiet save point every ten minutes of play, with a small picture, kept for the last dozen:
//   sdmc:/config/lumrift-comet/timemachine/<core>/<game>/<unix time>.ltm  (and .bmp)
// The emulator's state is copied between two frames; packing it and writing it to the SD card happen
// on another thread, so the game doesn't hitch. If there's no memory to spare, that point is skipped.
// An .ltm file is "LTM1", the state's size (8 bytes), then the state (zlib).
struct TimePoint { long long at = 0; };
static struct TimeMachine {
    static const int KEEP = 12;
    static const long long MAX_BYTES = 96ll << 20;  // per game: N64 and PSP states are big
    struct Job { uint8_t* raw; size_t n; SDL_Surface* pic; std::string base, dir; };
    SDL_Thread* th = nullptr;
    SDL_atomic_t busy{};
    Uint32 played = 0, last = 0;  // ms of play since the last point

    static std::string dir() { return std::string(ROOT) + "/timemachine/" + COMET_CORE + "/" + P.gameBase; }
    static Uint32 every() {
        static const Uint32 ms = getenv("COMET_TM_SECONDS") ? (Uint32)atoi(getenv("COMET_TM_SECONDS")) * 1000 : 600000;
        return ms;
    }
    static std::vector<TimePoint> list() {  // newest first
        std::vector<TimePoint> v;
        if (DIR* d = opendir(dir().c_str())) {
            while (dirent* e = readdir(d)) {
                std::string n = e->d_name;
                if (n.size() > 4 && n.compare(n.size() - 4, 4, ".ltm") == 0 && atoll(n.c_str()) > 0) v.push_back({atoll(n.c_str())});
            }
            closedir(d);
        }
        std::sort(v.begin(), v.end(), [](const TimePoint& a, const TimePoint& b) { return a.at > b.at; });
        return v;
    }
    static void prune() {
        long long total = 0;
        int i = 0;
        for (auto& t : list()) {
            std::string b = dir() + "/" + std::to_string(t.at);
            struct stat st;
            if (stat((b + ".ltm").c_str(), &st) == 0) total += st.st_size;
            if (i++ >= KEEP || (total > MAX_BYTES && i > 2)) { remove((b + ".ltm").c_str()); remove((b + ".bmp").c_str()); }
        }
    }
    static int work(void* arg) {
        Job* j = (Job*)arg;
        uLongf zn = compressBound(j->n);
        uint8_t* z = (uint8_t*)malloc(zn + 12);
        bool ok = false;
        if (z && compress2(z + 12, &zn, j->raw, j->n, 1) == Z_OK) {
            memcpy(z, "LTM1", 4);
            uint64_t n = j->n;
            memcpy(z + 4, &n, 8);
            mkdirs(j->dir);
            // Under another name until it's whole, so a Switch turned off halfway leaves no broken point.
            std::string tmp = j->base + ".tmp", fin = j->base + ".ltm";
            ok = writeFile(tmp, z, zn + 12) && rename(tmp.c_str(), fin.c_str()) == 0;
            if (ok && j->pic) SDL_SaveBMP(j->pic, (j->base + ".bmp").c_str());
            if (ok) prune(); else remove(tmp.c_str());
        }
        free(z);
        free(j->raw);
        if (j->pic) SDL_FreeSurface(j->pic);
        delete j;
        SDL_AtomicSet(&TM_busy(), 0);
        return ok;
    }
    static SDL_atomic_t& TM_busy();
    void wait() { if (th) { SDL_WaitThread(th, nullptr); th = nullptr; } }

    bool capture() {
        if (SDL_AtomicGet(&busy)) return false;
        wait();
        size_t n = retro_serialize_size();
        {   // The state, its packed copy and room to spare: opened from the Album, the Switch gives Comet
            // little memory, and an emulator that can't get its own memory later would crash the game.
            // (The system's memory count can't tell: homebrew gets all its memory up front, so it always
            // looks full. Asking for the room, then giving it straight back, can.)
            void* room = malloc(n * 3 + (64u << 20));
            if (!room) return false;
            free(room);
        }
        uint8_t* raw = n ? (uint8_t*)malloc(n) : nullptr;
        if (!raw) return false;
        coreContext();
        bool ok = retro_serialize(raw, n);
        menuContext();
        if (!ok) { free(raw); return false; }
        Job* j = new Job{raw, n, snapshot(), "", dir()};
        long long now = (long long)time(nullptr);
        while (exists(j->dir + "/" + std::to_string(now) + ".ltm")) now++;
        j->base = j->dir + "/" + std::to_string(now);
        SDL_AtomicSet(&busy, 1);
        th = SDL_CreateThread(work, "timemachine", j);
        if (!th) work(j);  // no thread to be had: do it here
        return true;
    }
    // Called once a frame while the game runs.
    void tick() {
        Uint32 now = SDL_GetTicks(), dt = last ? now - last : 0;
        last = now;
        played += std::min<Uint32>(dt, 100);  // time in menus or asleep isn't play
        if (played < every()) return;
        if (SDL_AtomicGet(&busy)) return;
        played = 0;
        if (!capture()) logLine("time machine: no room for a save point, skipped");
    }
    // Read first, then load: keeping where the player is (which may prune the oldest point) comes between.
    static bool read(long long at, std::vector<uint8_t>& z) { return readFile(dir() + "/" + std::to_string(at) + ".ltm", z); }
    static bool load(const std::vector<uint8_t>& z, std::string& err) {
        uint64_t n = 0;
        if (z.size() < 12 || memcmp(z.data(), "LTM1", 4)) { err = "That save point couldn't be read"; return false; }
        memcpy(&n, z.data() + 4, 8);
        if (!n || n > (256u << 20) || !stateBuffer((size_t)n)) { err = "Not enough memory to go back"; return false; }
        uLongf out = (uLongf)n;
        if (uncompress(g_stateBuf.data(), &out, z.data() + 12, z.size() - 12) != Z_OK || out != n) { err = "That save point is damaged"; return false; }
        coreContext();
        bool ok = retro_unserialize(g_stateBuf.data(), (size_t)n);
        menuContext();
        if (!ok) err = "That save point is from another version of the emulator";
        return ok;
    }
} TMACHINE;
SDL_atomic_t& TimeMachine::TM_busy() { return TMACHINE.busy; }

// --- cheats ----------------------------------------------------------------------------------
// libretro cheat files (.cht): Lumrift downloads them for each game from libretro's database
// into sdmc:/config/lumrift-comet/cheats/<core>/<game>.cht. The emulator applies the codes
// (Game Genie, Action Replay, GameShark...). Which ones are on is kept in <game>.cht.on.
struct Cheat {
    std::string desc, code;
    bool on = false;
    std::vector<Poke> pokes;  // what Comet writes itself (cheatfind.h)
    std::string rest;         // what the emulator gets
};
static std::vector<Cheat> CHEATS;

static std::string cheatDir() { return (g_builtIn ? g_engineDir : std::string(ROOT)) + "/cheats/" + COMET_CORE; }
static std::string cheatPath() { return cheatDir() + "/" + P.gameBase + ".cht"; }

static std::string chtValue(const std::string& line) {
    size_t eq = line.find('=');
    if (eq == std::string::npos) return "";
    std::string v = line.substr(eq + 1);
    size_t a = v.find_first_not_of(" \t\""), b = v.find_last_not_of(" \t\r\n\"");
    return a == std::string::npos ? "" : v.substr(a, b - a + 1);
}

static void applyCheats() {
    retro_cheat_reset();
    for (size_t i = 0; i < CHEATS.size(); i++)
        if (CHEATS[i].on && !CHEATS[i].rest.empty()) retro_cheat_set((unsigned)i, true, CHEATS[i].rest.c_str());
}
// Before every frame, like a GameShark. Not with a friend: both games have to stay the same.
static void writeCheats() {
    if (g_netFrame) return;
    for (const Cheat& c : CHEATS)
        if (c.on) for (const Poke& k : c.pokes)
            if (uint8_t* b = k.ram ? memoryAt(RETRO_MEMORY_SYSTEM_RAM, k.addr) : gameAddress(k.addr)) *b = k.value;
}

static void loadCheats() {
    CHEATS.clear();
    FILE* f = fopen(cheatPath().c_str(), "r");
    if (!f) return;
    std::map<int, Cheat> byIndex;
    char buf[1024];
    while (fgets(buf, sizeof buf, f)) {
        std::string l = buf;
        int idx;
        char field[32];
        if (sscanf(l.c_str(), "cheat%d_%31[a-z]", &idx, field) != 2 || idx < 0 || idx > 9999) continue;
        if (!strcmp(field, "desc")) byIndex[idx].desc = chtValue(l);
        else if (!strcmp(field, "code")) byIndex[idx].code = chtValue(l);
        else if (!strcmp(field, "enable")) byIndex[idx].on = !strncasecmp(chtValue(l).c_str(), "true", 4);
    }
    fclose(f);
    for (auto& kv : byIndex)
        if (!kv.second.code.empty()) {
            readCode(kv.second.code, kv.second.pokes, kv.second.rest);
            CHEATS.push_back(kv.second);
        }
    if (FILE* on = fopen((cheatPath() + ".on").c_str(), "r")) {
        for (Cheat& c : CHEATS) c.on = false;  // the choices made here win over the file's
        int i;
        while (fscanf(on, "%d", &i) == 1)
            if (i >= 0 && i < (int)CHEATS.size()) CHEATS[i].on = true;
        fclose(on);
    }
    applyCheats();
}

static void saveCheatsOn() {
    std::string s;
    for (size_t i = 0; i < CHEATS.size(); i++)
        if (CHEATS[i].on) s += std::to_string(i) + "\n";
    writeFile(cheatPath() + ".on", s.data(), s.size());
}
// A new code goes at the end, so the on/off list still counts right.
static void addCheat(const std::string& desc, const std::string& code) {
    Cheat c;
    c.desc = desc;
    c.code = code;
    c.on = true;
    readCode(code, c.pokes, c.rest);
    CHEATS.push_back(c);
    std::string b = "cheats = " + std::to_string(CHEATS.size()) + "\n\n";
    for (size_t i = 0; i < CHEATS.size(); i++) {
        const std::string k = "cheat" + std::to_string(i) + "_";
        b += k + "desc = \"" + CHEATS[i].desc + "\"\n" + k + "code = \"" + CHEATS[i].code + "\"\n" + k + "enable = " + (CHEATS[i].on ? "true" : "false") + "\n\n";
    }
    mkdirs(cheatDir());
    writeFile(cheatPath(), b.data(), b.size());
    saveCheatsOn();
    applyCheats();
}

// --- drawing ---------------------------------------------------------------------------------
static void text(TTF_Font* f, const std::string& s, int x, int y, SDL_Color c, bool center = false) {
    if (!f || s.empty()) return;
    SDL_Surface* surf = TTF_RenderUTF8_Blended(f, s.c_str(), c);
    if (!surf) return;
    SDL_Texture* t = SDL_CreateTextureFromSurface(P.ren, surf);
    SDL_Rect r{center ? x - surf->w / 2 : x, y, surf->w, surf->h};
    SDL_RenderCopy(P.ren, t, nullptr, &r);
    SDL_DestroyTexture(t);
    SDL_FreeSurface(surf);
}

static void fill(int x, int y, int w, int h, SDL_Color c) {
    SDL_SetRenderDrawBlendMode(P.ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(P.ren, c.r, c.g, c.b, c.a);
    SDL_Rect r{x, y, w, h};
    SDL_RenderFillRect(P.ren, &r);
}

// Call this before laying anything out: the screen may have been turned.
static void orient() {
#ifdef COMET_PC
    int ww = 0, wh = 0;
    SDL_GetWindowSize(P.win, &ww, &wh);
    if (ww <= 0 || wh <= 0) return;
    const bool up = wh > ww * 1.15f;
    // a phone on its side is much wider than a television: use the room
    const int w = up ? 720 : ww > wh * 1.85f ? std::min((int)(720.f * ww / wh + 0.5f), 1720) : 1280, h = up ? std::clamp((int)(720.f * wh / ww + 0.5f), 1120, 1680) : 720;
    if (w == W && h == H) return;
    W = w;
    H = h;
    SDL_RenderSetLogicalSize(P.ren, W, H);
#endif
}
static int fitW(int w) { return upright() ? W : w; }                      // a menu's width: all of an upright screen
static int rowTall(int h, int least = 64) { return upright() ? std::max(h, least) : h; }  // rows a thumb can hit
namespace touch { static int room(); }  // how much of the bottom of the screen the buttons take

// Where the game goes on the screen, for the chosen Size.
static int besideMenu(const SDL_Rect& r) {
    if (!g_covered || upright()) return r.x;
    const int room = W - g_covered, to = r.w <= room ? g_covered + (room - r.w) / 2 : std::max(r.x, W - r.w);
    return r.x + (int)((to - r.x) * g_coveredK + .5f);
}

static SDL_Rect gameRect(int fw, int fh) {
    const int h = H - touch::room();
    int dw, dh;
    if (G.size == SIZE_STRETCH) {
        dw = W;
        dh = h;
    } else {
        dh = h;
        dw = (int)(h * P.aspect + 0.5f);
        if (dw > W) { dw = W; dh = (int)(W / P.aspect + 0.5f); }
        if (G.size == SIZE_INTEGER && fh > 0) {  // whole multiples of the game's height: every pixel the same size
            int k = std::max(1, (upright() ? dh : h) / fh);
            dh = fh * k;
            dw = (int)(dh * P.aspect + 0.5f);
        }
    }
    (void)fw;
    return SDL_Rect{(W - dw) / 2, (h - dh) / 2, dw, dh};
}

static void drawGame() {
    if (HW.on && HW.outStale && HW.directW) {  // the menus need the newest frame in SDL's texture
        HW.outStale = false;
        HW.readPending = false;
        coreContext();
        hwReadNow(HW.directW, HW.directH);
        menuContext();
        hwPresent();
    }
    SDL_SetRenderDrawColor(P.ren, 0, 0, 0, 255);
    SDL_RenderClear(P.ren);
    SDL_Texture* shown = HW.on ? HW.out : P.tex;
    if (!shown || !lastW) return;
    SDL_Rect dst = gameRect(lastW, lastH);
    dst.x = besideMenu(dst);
    int dw = dst.w, dh = dst.h;
    // 3D frames are smooth unless Pixel-sharp is asked for; 2D ones sharp unless Smooth is.
    bool smooth = HW.on ? G.screen != SCREEN_ORIGINAL || lastH * 2 > dh : G.screen == SCREEN_SMOOTH;
    SDL_SetTextureScaleMode(shown, smooth ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
    SDL_Rect src{0, 0, lastW, lastH};
    // OpenGL's rows start at the bottom
    SDL_RenderCopyEx(P.ren, shown, &src, &dst, 0, nullptr,
                     HW.on && HW.cb.bottom_left_origin ? SDL_FLIP_VERTICAL : SDL_FLIP_NONE);
    if (G.screen == SCREEN_SCANLINES && dh >= lastH * 2) {
        SDL_SetRenderDrawBlendMode(P.ren, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(P.ren, 0, 0, 0, 90);
        float step = (float)dh / lastH;
        for (int i = 0; i < lastH; i++) {
            int y = dst.y + (int)(i * step + step * 0.55f);
            SDL_Rect line{dst.x, y, dw, std::max(1, (int)(step * 0.4f))};
            SDL_RenderFillRect(P.ren, &line);
        }
    }
}

static void textRight(TTF_Font* f, const std::string& s, int right, int y, SDL_Color c) {
    int w = 0, h = 0;
    if (f) TTF_SizeUTF8(f, s.c_str(), &w, &h);
    text(f, s, right - w, y, c);
}

static void textClipped(TTF_Font* f, std::string s, int x, int y, int maxW, SDL_Color c) {
    int w = 0, h = 0;
    if (!f) return;
    TTF_SizeUTF8(f, s.c_str(), &w, &h);
    if (w > maxW) {
        while (s.size() > 4 && w > maxW) {
            s.pop_back();
            while (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0x80) s.pop_back();  // whole UTF-8 chars
            TTF_SizeUTF8(f, (s + "...").c_str(), &w, &h);
        }
        s += "...";
    }
    text(f, s, x, y, c);
}

// --- the menus' look -------------------------------------------------------------------------
// The same as lumrift.com: a dark panel with a few stars, Unbounded headings, a purple button for the
// chosen row. Every menu is a panel on the left, so the game stays in view beside it.
static const SDL_Color C_BG{7, 6, 13, 246}, C_CARD{21, 18, 31, 255}, C_LINE{42, 37, 64, 255}, C_INK{18, 8, 31, 255};

static SDL_Texture* maskTexture(const std::vector<uint8_t>& a, int n) {  // white, with this alpha
    std::vector<uint32_t> px(a.size());
    for (size_t i = 0; i < a.size(); i++) px[i] = 0xFFFFFFu | (uint32_t)a[i] << 24;
    SDL_Texture* t = SDL_CreateTexture(P.ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, n, n);
    if (!t) return nullptr;
    SDL_UpdateTexture(t, nullptr, px.data(), n * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    return t;
}

// A rectangle with smooth round corners: a circle cut into quarters, and straight pieces between them.
static void roundFill(int x, int y, int w, int h, int r, SDL_Color c) {
    const int n = 64;
    static SDL_Texture* disc = nullptr;
    if (!disc) {
        std::vector<uint8_t> a((size_t)n * n);
        for (int i = 0; i < n * n; i++) {
            float dx = i % n + .5f - n / 2, dy = i / n + .5f - n / 2;
            a[i] = (uint8_t)(255 * std::clamp(n / 2 - sqrtf(dx * dx + dy * dy) + .5f, 0.f, 1.f));
        }
        disc = maskTexture(a, n);
    }
    r = std::min(r, std::min(w, h) / 2);
    if (!disc || r < 1) return fill(x, y, w, h, c);
    SDL_SetTextureColorMod(disc, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(disc, c.a);
    for (int i = 0; i < 4; i++) {
        SDL_Rect s{i % 2 * n / 2, i / 2 * n / 2, n / 2, n / 2}, d{i % 2 ? x + w - r : x, i / 2 ? y + h - r : y, r, r};
        SDL_RenderCopy(P.ren, disc, &s, &d);
    }
    if (w > 2 * r) fill(x + r, y, w - 2 * r, h, c);
    if (h > 2 * r) {
        fill(x, y + r, r, h - 2 * r, c);
        fill(x + w - r, y + r, r, h - 2 * r, c);
    }
}

static void card(int x, int y, int w, int h, int r, SDL_Color in, SDL_Color line) {
    roundFill(x, y, w, h, r, line);
    roundFill(x + 1, y + 1, w - 2, h - 2, r - 1, in);
}

// Lumrift's star.
static void drawStar(int x, int y, int size) {
    static SDL_Texture* t = nullptr;
    const int n = 96;
    if (!t) {
        std::vector<uint32_t> px((size_t)n * n);
        for (int py = 0; py < n; py++)
            for (int qx = 0; qx < n; qx++) {
                float r = 0, g = 0, b = 0;
                int hit = 0;
                for (int s = 0; s < 16; s++) {
                    float u = fabsf((qx + (s % 4 + .5f) / 4) / n * 100 - 50), v = fabsf((py + (s / 4 + .5f) / 4) / n * 100 - 50);
                    float d = sqrtf(u * u + v * v), k = (float)(qx + py) / (2 * n);
                    // Inside the point: below the line from (0,49) to (9,9), or the one from (9,9) to (49,0).
                    bool in = (u <= 9 && v <= 49 - u * 40 / 9) || (v <= 9 && u <= 49 - v * 40 / 9);
                    if (!in && d > 8) continue;
                    hit++;
                    if (d <= 5.4f) { r += 22; g += 13; b += 40; }
                    else if (d <= 8) { r += 244; g += 238; b += 255; }
                    else { r += 224 - 70 * k; g += 163 - 65 * k; b += 255; }
                }
                if (hit) px[(size_t)py * n + qx] = (uint32_t)(hit * 255 / 16) << 24 | (uint32_t)(r / hit) << 16 | (uint32_t)(g / hit) << 8 | (uint32_t)(b / hit);
            }
        t = SDL_CreateTexture(P.ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, n, n);
        if (!t) return;
        SDL_UpdateTexture(t, nullptr, px.data(), n * 4);
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    }
    SDL_Rect d{x, y, size, size};
    SDL_RenderCopy(P.ren, t, nullptr, &d);
}

static int textW(TTF_Font* f, const std::string& s) {
    int w = 0;
    if (f) TTF_SizeUTF8(f, s.c_str(), &w, nullptr);
    return w;
}

// Where text has to start for its capitals to be centred on cy, whatever font is in use.
static int midY(TTF_Font* f, int cy) {
    int top = 0;
    if (!f) return cy;
    TTF_GlyphMetrics(f, 'H', nullptr, nullptr, nullptr, &top, nullptr);
    return cy - TTF_FontAscent(f) + top / 2;
}

#include "events.h"  // the same snow and lights as lumrift.com, when there's an event

static const int PAD = 28, TOP = 137;  // of a panel: its margin, and where rows start
#define FOOT (H - 56)                 // the middle of the hints

// The panel and its heading. w is its width; k slides it in (0 to 1).
// Where the rows and hints are, for tapping them (touch.h).
namespace touch { static void page(int w); static void rowAt(int x, int y, int w, int h, bool on); static void hintAt(int x, int y, int w, int h, const char* key); }

static void panel(int w, std::string title, const std::string& sub, float k = 1) {
    touch::page(w);
    g_covered = w < W ? w : 0;
    g_coveredK = k;
    fill(0, 0, W, H, {7, 6, 13, (Uint8)(90 * k)});
    const int x = (int)(-w * (1 - k));
    fill(x, 0, w, H, C_BG);
    if (w < W) fill(x + w, 0, 1, H, C_LINE);
    uint32_t s = 7;
    for (int i = 0; i < 44; i++) {  // the stars: the same few every time
        s = s * 1103515245u + 12345u;
        int sx = (int)((s >> 16) % (unsigned)w), sy = (int)((s >> 5) % H), d = i % 5 ? 1 : 2;
        fill(x + sx, sy, d, d, {244, 238, 255, (Uint8)(40 + (s >> 24) % 90)});
    }
    if (k >= 1) {  // an event stays inside the menu: the game beside it is left alone
        const SDL_Rect inside{0, 0, w, H};
        SDL_RenderSetClipRect(P.ren, &inside);
        events::behind(P.ren);
        events::lights(P.ren, w);
        SDL_RenderSetClipRect(P.ren, nullptr);
    }
    // Lumrift's logo, as at the top of lumrift.com, then what this page is.
    drawStar(x + PAD, 27, 30);
    text(P.headSmall, "Lumrift", x + PAD + 39, midY(P.headSmall, 42), C_ACCENT);
    TTF_Font* f = P.headFont;
    if (textW(f, title) > w - PAD * 2) f = P.headSmall;
    const int room = w - PAD * 2;
    if (textW(f, title) > room) {  // a long name goes over two lines, and what's under it moves up beside the logo
        size_t cut = std::string::npos;
        for (size_t i = title.find(' '); i != std::string::npos; i = title.find(' ', i + 1))
            if (textW(f, title.substr(0, i)) <= room) cut = i;
        if (cut != std::string::npos) {
            std::string rest = title.substr(cut + 1);
            if (rest.rfind("- ", 0) == 0) rest = rest.substr(2);  // "Turtles IV - Turtles in Time": no dash at the start of a line
            std::string first = title.substr(0, cut);
            if (first.size() > 2 && first.compare(first.size() - 2, 2, " -") == 0) first.resize(first.size() - 2);
            text(f, first, x + PAD, midY(f, 74), C_TEXT);
            textClipped(f, rest, x + PAD, midY(f, 103), room, C_TEXT);
            const int from = PAD + 39 + textW(P.headSmall, "Lumrift") + 24, sw = std::min(textW(P.small, sub), w - PAD - from);
            textClipped(P.small, sub, x + w - PAD - sw, midY(P.small, 42), sw, C_DIM);
            return;
        }
    }
    textClipped(f, title, x + PAD, midY(f, 79), room, C_TEXT);
    textClipped(P.small, sub, x + PAD, midY(P.small, 105), room, C_DIM);
}

// One row: a purple button when it's the chosen one. y is its top. Returns the colour its text should be.
static SDL_Color rowBack(int x, int y, int w, int h, bool on) {
    touch::rowAt(x, y, w, h, on);
    if (on) {
        roundFill(x + PAD - 12, y, w - PAD * 2 + 24, h, 9, C_ACCENT);
        events::onRow(P.ren, (float)(x + PAD - 12), (float)y, (float)(w - PAD * 2 + 24));
    }
    return on ? C_INK : C_TEXT;
}
static void row(int x, int y, int w, int h, bool on, const std::string& label, const std::string& value = "", bool strong = false) {
    SDL_Color c = rowBack(x, y, w, h, on);
    int ty = midY(P.ui, y + h / 2), vw = value.empty() ? 0 : textW(P.ui, value) + 20;
    textClipped(P.ui, label, x + PAD + 6, ty, w - PAD * 2 - 12 - std::min(vw, w * 2 / 3), c);
    if (!value.empty()) textRight(P.ui, value, x + w - PAD - 6, ty, on ? C_INK : strong ? C_TEXT : C_DIM);
}

// Which buttons do what, along the bottom of the panel: {"A", "Select"}, ...
static void hints(std::initializer_list<std::pair<const char*, const char*>> list, int x = 0) {
    x += PAD;
    for (auto& h : list) {
        int bw = std::max(30, textW(P.small, h.first) + 18);
        card(x, FOOT - 15, bw, 30, 15, C_CARD, C_LINE);
        text(P.small, h.first, x + bw / 2, midY(P.small, FOOT), C_TEXT, true);
        text(P.small, h.second, x + bw + 9, midY(P.small, FOOT), C_DIM);
        const int tw = bw + 9 + textW(P.small, h.second);
        touch::hintAt(x - 10, FOOT - 30, tw + 20, 60, h.first);
        x += tw + 24;
    }
}

// How far down a long list is.
static void scrollBar(int w, int y, int h, int scroll, int rows, int n) {
    if (n <= rows) return;
    int bh = std::max(30, h * rows / n);
    roundFill(w - 9, y, 4, h, 2, C_CARD);
    roundFill(w - 9, y + (h - bh) * scroll / (n - rows), 4, bh, 2, C_DIM);
}

// "Conker's Bad Fur Day (USA)" -> the name, and what's in the brackets.
static std::string gameTitle(std::string* tags = nullptr) {
    std::string s = P.gameBase, t;
    size_t cut = s.find_first_of("([", 1);
    if (cut != std::string::npos && cut > 1) {
        for (size_t i = cut; i < s.size(); i++) {
            char c = s[i];
            if (c == '(' || c == '[') { if (!t.empty()) t += ", "; }
            else if (c != ')' && c != ']' && !(c == ' ' && (i + 1 == s.size() || s[i + 1] == '(' || s[i + 1] == '['))) t += c;
        }
        s.resize(cut);
        while (!s.empty() && s.back() == ' ') s.pop_back();
    }
    if (tags) *tags = t;
    return s;
}

static void drawToast() {
    if (!P.toast[0] || SDL_GetTicks() > P.toastUntil) return;
    int w = textW(P.ui, P.toast) + 48;
    const int y = H - 92 - touch::room();
    TTF_Font* f = P.ui;
    if (w > W - 24) { f = P.small; w = std::min(W - 24, textW(f, P.toast) + 36); }
    card(W / 2 - w / 2, y, w, 52, 10, C_CARD, C_ACCENT);
    if (textW(f, P.toast) > w - 24) textClipped(f, P.toast, W / 2 - w / 2 + 14, midY(f, y + 26), w - 28, C_TEXT);
    else text(f, P.toast, W / 2, midY(f, y + 26), C_TEXT, true);
}

// --- light guns: aiming ---------------------------------------------------------------------
static bool tvWatching();
static bool gunOn() { return G.gun && GUN.device && !tvWatching(); }

#ifndef COMET_PC
// Player 1's motion sensor: handheld, Pro Controller, or the right Joy-Con of a pair.
static HidSixAxisSensorHandle g_six[2];
static int g_sixN = 0;
static u32 g_sixStyle = 0;
static bool readGyro(float& pitch, float& yaw) {  // revolutions per second
    u32 style = padGetStyleSet(&P.pads[0]);
    if (style != g_sixStyle) {
        for (int i = 0; i < g_sixN; i++) hidStopSixAxisSensor(g_six[i]);
        g_sixStyle = style;
        g_sixN = 0;
        if (style & HidNpadStyleTag_NpadHandheld) {
            if (R_SUCCEEDED(hidGetSixAxisSensorHandles(&g_six[0], 1, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld))) g_sixN = 1;
        } else if (style & HidNpadStyleTag_NpadFullKey) {
            if (R_SUCCEEDED(hidGetSixAxisSensorHandles(&g_six[0], 1, HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey))) g_sixN = 1;
        } else if (style & HidNpadStyleTag_NpadJoyDual) {
            if (R_SUCCEEDED(hidGetSixAxisSensorHandles(g_six, 2, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual))) g_sixN = 2;
        }
        for (int i = 0; i < g_sixN; i++) hidStartSixAxisSensor(g_six[i]);
        if (g_sixN) logLine("light gun: motion from controller style %x", (unsigned)style);
    }
    if (!g_sixN) return false;
    HidSixAxisSensorState st;
    if (hidGetSixAxisSensorStates(g_six[g_sixN - 1], &st, 1) < 1) return false;
    pitch = st.angular_velocity.x;
    yaw = st.angular_velocity.z;
    return true;
}
#endif

static SDL_Rect gameRect(int fw, int fh);
static void aimUpdate() {
    if (!gunOn()) {
        GUN.last = 0;
        return;
    }
    const Uint32 now = SDL_GetTicks();
    const float dt = GUN.last ? std::min(0.1f, (now - GUN.last) / 1000.f) : 0.f;
    GUN.last = now;
    const uint64_t h = P.held[0];
    static uint64_t prev = 0;
    const uint64_t down = h & ~prev;
    prev = h;
#ifndef COMET_PC
    float gp = 0, gy = 0;
    GUN.motion = readGyro(gp, gy);
    if (GUN.motion) {
        GUN.yaw -= gy * 360.f * dt;
        GUN.pitch += gp * 360.f * dt;
    }
#else
    float g[3];
    GUN.motion = pcGyro(g);
    if (GUN.motion) {
        GUN.yaw -= g[1] * 57.2958f * dt;
        GUN.pitch += g[0] * 57.2958f * dt;
    }
#endif
    // the right stick nudges the aim (and is the only way without motion, on a Switch Lite)
    float rx = P.sticks[0][1].x / 32767.f, ry = P.sticks[0][1].y / 32767.f;
    if (std::fabs(rx) > 0.15f) GUN.yaw += rx * 50.f * dt;
    if (std::fabs(ry) > 0.15f) GUN.pitch += ry * 30.f * dt;
    if (down & HidNpadButton_R) GUN.yaw = GUN.pitch = 0;  // recentre: point at the middle, press R
    GUN.trigger = h & HidNpadButton_ZR;
    GUN.reload = h & HidNpadButton_ZL;
#ifdef COMET_PC
    int mx = 0, my = 0;
    uint32_t mb = 0;
    if (pcMouse(mx, my, mb) && lastW && lastH) {  // the mouse points straight at the picture
        SDL_Rect r = gameRect(lastW, lastH);
        GUN.yaw = ((mx - r.x) / (float)r.w * 2 - 1) * 25.f;
        GUN.pitch = -((my - r.y) / (float)r.h * 2 - 1) * 15.f;
    }
    if (mb & 1) GUN.trigger = true;
    if (mb & 2) GUN.reload = true;
    if (mb & 4) GUN.yaw = GUN.pitch = 0;
#endif
    GUN.yaw = std::clamp(GUN.yaw, -40.f, 40.f);
    GUN.pitch = std::clamp(GUN.pitch, -30.f, 30.f);
    GUN.x = GUN.yaw / 25.f;      // 25 degrees either way reaches the sides
    GUN.y = -GUN.pitch / 15.f;   // 15 degrees up or down reaches the top or bottom
}

// --- Retro TV ----------------------------------------------------------------------------------
// Lumrift's Retro TV (--tv <seconds>): the game plays hands-off, its title screen and demos, like
// an old TV channel. The buttons don't reach the game: A plays the game on screen (from then on
// it's a normal game, saving as usual), B (or + or -) turns the TV off; anything else shows the
// channel again. After <seconds> it's the next channel. While watching, nothing is saved: no
// in-game saves, no resume point. Lumrift learns how it ended from tv-result.txt.
static std::string tvNowPath() {  // written by Lumrift
#ifdef COMET_PC
    return sdPath("sdmc:/config/lumrift/tv-now.txt");
#else
    return "sdmc:/config/lumrift/tv-now.txt";
#endif
}
// Lumrift looks for this name inside the program to tell whether a Comet knows Retro TV, so it has
// to be there in one piece (volatile: the compiler can't fold it into the code around it).
static const char* const volatile TV_FILE = "/tv-result.txt";
static std::string tvResultPath() { return std::string(ROOT) + TV_FILE; }
static const Uint32 TV_TUNE_MS = 2500;  // static while the game runs fast past its logos
static struct {
    bool on = false;       // a Retro TV channel
    bool played = false;   // A was pressed: a normal game from then on
    bool swallow = false;  // that A doesn't reach the game until it's let go
    int seconds = 75;
    int channel = 0;
    std::string title, system;
    Uint32 start = 0, shown = 0, playFrom = 0;
    uint64_t lastHeld = 0;
} TV;

static bool tvWatching() { return TV.on && !TV.played; }
static bool tvTuning() { return tvWatching() && SDL_GetTicks() - TV.start < TV_TUNE_MS; }

static void tvLoad() {  // channel, title, system, (Lumrift's key)
    std::vector<uint8_t> d;
    if (!readFile(tvNowPath(), d)) return;
    std::string l(d.begin(), d.end());
    std::vector<std::string> f;
    size_t a = 0;
    for (size_t b; (b = l.find_first_of("\t\n", a)) != std::string::npos; a = b + 1) f.push_back(l.substr(a, b - a));
    if (f.size() >= 3) {
        TV.channel = atoi(f[0].c_str());
        TV.title = f[1];
        TV.system = f[2];
    }
}

static void tvResult(const std::string& r) {
    std::string line = r + "\n";
    writeFile(tvResultPath(), line.data(), line.size());
    logLine("retro tv: %s", r.c_str());
}

static void tvCaption() {
    if (TV.title.empty()) toast("Retro TV  \xc2\xb7  A to play this game, B to turn the TV off");
    else toast("CH %02d  \xc2\xb7  %s  \xc2\xb7  %s      A play  \xc2\xb7  B TV off", TV.channel, TV.title.c_str(), TV.system.c_str());
    P.toastUntil = SDL_GetTicks() + 5000;  // long enough to read the channel
}

static void drawTvStatic() {
    static SDL_Texture* noise = nullptr;
    if (!noise) noise = SDL_CreateTexture(P.ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 320, 180);
    SDL_SetRenderDrawColor(P.ren, 0, 0, 0, 255);
    SDL_RenderClear(P.ren);
    if (noise) {
        void* px = nullptr;
        int pitch = 0;
        if (SDL_LockTexture(noise, nullptr, &px, &pitch) == 0) {
            static uint32_t seed = 0x9e3779b9u;
            for (int y = 0; y < 180; y++) {
                uint32_t* row = (uint32_t*)((uint8_t*)px + y * pitch);
                for (int x = 0; x < 320; x++) {
                    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
                    uint32_t v = 40 + (seed & 0x9f);
                    row[x] = 0xff000000u | (v << 16) | (v << 8) | v;
                }
            }
            SDL_UnlockTexture(noise);
        }
        SDL_RenderCopy(P.ren, noise, nullptr, nullptr);
    }
    if (TV.channel) {
        char ch[16];
        snprintf(ch, sizeof ch, "CH %02d", TV.channel);
        text(P.bigFont ? P.bigFont : P.font, ch, 70, 50, SDL_Color{120, 255, 140, 255});
    }
}

// Buttons while a channel is on. Returns false when Comet should close (TV off, or next channel).
static bool tvInput() {
    uint64_t all = P.held[0] | P.held[1] | P.held[2] | P.held[3];
    if (TV.played) {
        if (TV.swallow) {
            if (all) for (int i = 0; i < 4; i++) P.held[i] = 0;
            else TV.swallow = false;
        }
        return true;
    }
    uint64_t sticks = HidNpadButton_StickLLeft | HidNpadButton_StickLRight | HidNpadButton_StickLUp | HidNpadButton_StickLDown;
#ifndef COMET_PC
    sticks |= HidNpadButton_StickRLeft | HidNpadButton_StickRRight | HidNpadButton_StickRUp | HidNpadButton_StickRDown;
#endif
    uint64_t down = all & ~TV.lastHeld & ~sticks;
    TV.lastHeld = all;
    for (int i = 0; i < 4; i++) {
        P.held[i] = 0;
        P.sticks[i][0] = P.sticks[i][1] = HidAnalogStickState{};
    }
    if (down & HidNpadButton_A) {
        TV.played = true;
        TV.swallow = true;
        TV.playFrom = SDL_GetTicks();
        toast("Playing %s. Your progress saves as usual", TV.title.empty() ? "it" : TV.title.c_str());
        return true;
    }
    if (down & (HidNpadButton_B | HidNpadButton_Plus | HidNpadButton_Minus)) {
        tvResult("stop");
        return false;
    }
    if (down) tvCaption();
    if (TV.shown && SDL_GetTicks() - TV.shown > (Uint32)TV.seconds * 1000u) {
        tvResult("next");
        return false;
    }
    return true;
}

// --- frame rate ------------------------------------------------------------------------------
// Frames shown in the last second ("Frame rate" in the pause menu).
static int g_fpsShown = 0;
static float g_fpsAverage = 0;  // over the last minute or so, for problem reports

// How the game runs, for lumrift.com/compatibility: Lumrift reads session.txt when the game closes
// (its Settings: Share how games run). Only whole seconds of ordinary play count: none with the
// menu, rewind, fast-forward or Retro TV in them, and none played over Riftplay.
static struct {
    long secs = 0, slow = 0;  // seconds measured, and how many of them fell behind
    double frames = 0;        // over those seconds, never more than the game asks for
    bool skip = true;         // something else happened in this second (the first one is loading)
} PERF;

static void writeSession() {
    if (!PERF.secs) return;
    char b[400];
    int n = snprintf(b, sizeof b, "seconds\t%ld\nfps\t%.2f\ntarget\t%.2f\nslow\t%ld\ncore\t%s\ngame\t", PERF.secs,
                     PERF.frames / PERF.secs, P.av.timing.fps, PERF.slow, COMET_CORE);
    std::string out = std::string(b, n) + P.gamePath.substr(P.gamePath.find_last_of("/\\") + 1) + "\n";
    writeFile(std::string(ROOT) + "/session.txt", out.data(), out.size());
    logLine("ran at %.1f of %.1f fps (%ld seconds measured, %ld slow)", PERF.frames / PERF.secs, P.av.timing.fps, PERF.secs, PERF.slow);
}

static void countFrame() {
    static Uint32 start = 0;
    static int n = 0;
    Uint32 now = SDL_GetTicks();
    if (!start) start = now;
    n++;
    if (now - start >= 1000) {
        const double target = P.av.timing.fps;
        if (!PERF.skip && target > 1 && now - start < 1500) {
            const double fps = std::min(n * 1000.0 / (now - start), target);
            PERF.secs++;
            PERF.frames += fps;
            if (fps < target * 0.95) PERF.slow++;
        }
        PERF.skip = false;
        g_fpsShown = (int)(n * 1000.0 / (now - start) + 0.5);
        if (now - start < 3000) g_fpsAverage = g_fpsAverage > 0 ? g_fpsAverage * 0.97f + g_fpsShown * 0.03f : (float)g_fpsShown;
        n = 0;
        start = now;
    }
}

static void drawFps() {  // through SDL
    if (!G.fps || !g_fpsShown) return;
    char t[16];
    snprintf(t, sizeof t, "%d fps", g_fpsShown);
    card(14, 14, textW(P.ui, t) + 28, 42, 9, C_CARD, C_LINE);
    text(P.ui, t, 28, midY(P.ui, 35), C_ACCENT);
}

// The light gun's crosshair, through SDL.
static void drawCrosshair() {
    if (!gunOn() || !lastW) return;
    if (GUN.x < -1 || GUN.x > 1 || GUN.y < -1 || GUN.y > 1) return;
    SDL_Rect r = gameRect(lastW, lastH);
    int cx = r.x + (int)((GUN.x + 1) / 2 * r.w), cy = r.y + (int)((GUN.y + 1) / 2 * r.h);
    SDL_Color dark{0, 0, 0, 200}, light = GUN.trigger ? SDL_Color{255, 90, 90, 255} : SDL_Color{255, 255, 255, 255};
    fill(cx - 13, cy - 3, 26, 6, dark);
    fill(cx - 3, cy - 13, 6, 26, dark);
    fill(cx - 12, cy - 1, 24, 2, light);
    fill(cx - 1, cy - 12, 2, 24, light);
}

// Digits drawn with nothing but cleared rectangles (3x5 cells each), for frames that go straight
// to the screen. x, y: top left in window pixels; ph: the window's height (GL counts from the bottom).
static void drawFpsGL(int x, int y, int cell, int ph) {
    static const char* DIG[10] = {"111101101101111", "010110010010111", "111001111100111", "111001111001111",
                                  "101101111001001", "111100111001111", "111100111101111", "111001001001001",
                                  "111101111101111", "111101111001111"};
    char t[8];
    int n = snprintf(t, sizeof t, "%d", std::clamp(g_fpsShown, 0, 999));
    auto box = [&](int bx, int by, int bw, int bh, float r, float g, float b) {
        DG.scissor(bx, ph - by - bh, bw, bh);
        DG.clearColor(r, g, b, 1);
        DG.clear(GL_COLOR_BUFFER_BIT);
    };
    DG.enable(GL_SCISSOR_TEST);
    box(x - cell * 2, y - cell * 2, (n * 4 - 1) * cell + cell * 4, cell * 9, 0.12f, 0.08f, 0.24f);
    for (int i = 0; i < n; i++)
        for (int r = 0; r < 5; r++)
            for (int c = 0; c < 3; c++)
                if (DIG[t[i] - '0'][r * 3 + c] == '1')
                    box(x + (i * 4 + c) * cell, y + r * cell, cell, cell, 0.8f, 0.47f, 1.f);
}

// A 3D frame straight to the screen: copied on the GPU from the core's framebuffer, then shown.
namespace touchgl { static void draw(int pw, int ph, float k, int ox, int oy); }
static void hwPresentDirect() {
    static bool interval = false;
    if (!interval) {  // the core's context presents now: it waits for the display like SDL's does
        interval = true;
#ifdef COMET_PC
        SDL_GL_SetSwapInterval(g_pace ? 0 : 1);
#else
        SDL_GL_SetSwapInterval(1);
#endif
    }
    int pw = 0, ph = 0;
    SDL_GL_GetDrawableSize(P.win, &pw, &ph);
    if (pw <= 0 || ph <= 0) return;
    const float k = std::min(pw / (float)W, ph / (float)H);  // 1280x720 layout, letterboxed
    const int ox = (int)((pw - W * k) / 2), oy = (int)((ph - H * k) / 2);
    GLint readFb = 0, drawFb = 0, box[4] = {}, mask[4] = {1, 1, 1, 1};
    float cc[4] = {};
    const bool scissorOn = DG.isEnabled(GL_SCISSOR_TEST);
    DG.getInt(GL_READ_FRAMEBUFFER_BINDING, &readFb);
    DG.getInt(GL_DRAW_FRAMEBUFFER_BINDING, &drawFb);
    DG.getInt(GL_SCISSOR_BOX, box);
    DG.getInt(0x0C23 /* GL_COLOR_WRITEMASK */, mask);
    DG.getFloat(GL_COLOR_CLEAR_VALUE, cc);

    DG.disable(GL_SCISSOR_TEST);
    DG.colorMask(1, 1, 1, 1);
    DG.bindFb(GL_DRAW_FRAMEBUFFER, 0);
    DG.clearColor(0, 0, 0, 1);
    DG.clear(GL_COLOR_BUFFER_BIT);
    if (HW.directW && HW.directH) {
        lastW = (int)HW.directW;
        lastH = (int)HW.directH;
        SDL_Rect d = gameRect(lastW, lastH);
        const int x0 = ox + (int)(d.x * k), x1 = ox + (int)((d.x + d.w) * k);
        const int top = oy + (int)(d.y * k), bottom = oy + (int)((d.y + d.h) * k);
        const bool smooth = G.screen != SCREEN_ORIGINAL || lastH * 2 > d.h;
        DG.bindFb(GL_READ_FRAMEBUFFER, HW.fbo);
        // GL counts rows from the bottom; a core whose rows start at the top is flipped
        if (HW.cb.bottom_left_origin)
            DG.blit(0, 0, lastW, lastH, x0, ph - bottom, x1, ph - top, GL_COLOR_BUFFER_BIT, smooth ? GL_LINEAR : GL_NEAREST);
        else
            DG.blit(0, 0, lastW, lastH, x0, ph - top, x1, ph - bottom, GL_COLOR_BUFFER_BIT, smooth ? GL_LINEAR : GL_NEAREST);
    }
    if (gunOn() && HW.directW && GUN.x >= -1 && GUN.x <= 1 && GUN.y >= -1 && GUN.y <= 1) {  // the crosshair
        SDL_Rect d = gameRect(lastW, lastH);
        int cx = ox + (int)((d.x + (GUN.x + 1) / 2 * d.w) * k), cy = oy + (int)((d.y + (GUN.y + 1) / 2 * d.h) * k);
        int len = std::max(8, (int)(12 * k)), th = std::max(1, (int)(1 * k + 0.5f));
        auto box = [&](int bx, int by, int bw, int bh, float r, float g, float b) {
            DG.scissor(bx, ph - by - bh, bw, bh);
            DG.clearColor(r, g, b, 1);
            DG.clear(GL_COLOR_BUFFER_BIT);
        };
        DG.enable(GL_SCISSOR_TEST);
        box(cx - len - 1, cy - th - 2, 2 * len + 2, 2 * th + 4, 0, 0, 0);
        box(cx - th - 2, cy - len - 1, 2 * th + 4, 2 * len + 2, 0, 0, 0);
        float cr = 1, cg = GUN.trigger ? 0.35f : 1, cb = GUN.trigger ? 0.35f : 1;
        box(cx - len, cy - th, 2 * len, 2 * th, cr, cg, cb);
        box(cx - th, cy - len, 2 * th, 2 * len, cr, cg, cb);
        DG.disable(GL_SCISSOR_TEST);
    }
    if (G.fps && g_fpsShown) {
        int cell = std::max(2, (int)(4 * k + 0.5f));
        drawFpsGL(ox + (int)(26 * k), oy + (int)(22 * k), cell, ph);
        DG.disable(GL_SCISSOR_TEST);
    }

    touchgl::draw(pw, ph, k, ox, oy);
    DG.bindFb(GL_READ_FRAMEBUFFER, (GLuint)readFb);
    DG.bindFb(GL_DRAW_FRAMEBUFFER, (GLuint)drawFb);
    DG.scissor(box[0], box[1], box[2], box[3]);
    if (scissorOn) DG.enable(GL_SCISSOR_TEST);
    DG.colorMask(mask[0] ? 1 : 0, mask[1] ? 1 : 0, mask[2] ? 1 : 0, mask[3] ? 1 : 0);
    DG.clearColor(cc[0], cc[1], cc[2], cc[3]);
    SDL_GL_SwapWindow(P.win);
}

#include "touch.h"  // buttons on the screen, and tapping in the menus
#include "touchgl.h"  // the same buttons over 3D games

// --- pause menu ------------------------------------------------------------------------------
enum MenuResult { MENU_RESUME, MENU_QUIT };

// Holding a direction (or L and R) keeps moving through a list, faster the longer it's held. True while
// down comes from holding: then a list stops at its ends instead of going round (goUp, goDown).
static bool g_repeat = false;
static uint64_t heldRepeat(uint64_t held, bool sideways) {
    static uint64_t was = 0;
    static Uint32 since = 0, next = 0, last = 0;
    const Uint32 now = SDL_GetTicks();
    const uint64_t dir = held & (HidNpadButton_AnyUp | HidNpadButton_AnyDown | HidNpadButton_L | HidNpadButton_R |
                                 (sideways ? HidNpadButton_AnyLeft | HidNpadButton_AnyRight : 0));
    const bool paused = now - last > 300;  // another screen was open in between
    last = now;
    if (dir != was || !dir || paused) {
        was = dir;
        since = now;
        next = now + 380;
        return 0;
    }
    if ((Sint32)(now - next) < 0) return 0;
    const Uint32 t = now - since;
    next = now + (t < 1000 ? 100 : t < 2200 ? 55 : t < 4000 ? 32 : 16);
    return dir;
}
static int goUp(int sel, int n) { return sel > 0 ? sel - 1 : g_repeat ? 0 : n - 1; }
static int goDown(int sel, int n) { return sel < n - 1 ? sel + 1 : g_repeat ? n - 1 : 0; }

// sideways: left and right repeat as well (not where they change a setting).
static uint64_t readButtons(uint64_t* downOut, bool sideways = false) {  // menus: any controller
    orient();
#ifdef COMET_PC
    SDL_Delay(8);  // menus redraw at about the screen's pace instead of as fast as the PC can
#endif
    uint64_t held = 0, down = 0;
    for (int i = 0; i < 4; i++) {
        padUpdate(&P.pads[i]);
        held |= padGetButtons(&P.pads[i]);
        down |= padGetButtonsDown(&P.pads[i]);
    }
#ifdef COMET_PC
    // Menus on a PC: the bottom face button (Xbox A, keyboard Z or Enter) selects and the right
    // one (Xbox B, keyboard X or Backspace) goes back, as Windows players expect.
    auto swapAB = [](uint64_t v) {
        uint64_t a = v & HidNpadButton_A, b = v & HidNpadButton_B;
        return (v & ~(uint64_t)(HidNpadButton_A | HidNpadButton_B)) | (a ? HidNpadButton_B : 0) | (b ? HidNpadButton_A : 0);
    };
    held = swapAB(held);
    down = swapAB(down);
    static bool enterWas = false, backWas = false;
    const Uint8* k = SDL_GetKeyboardState(nullptr);
    bool enter = k[SDL_SCANCODE_RETURN] || k[SDL_SCANCODE_KP_ENTER], back = k[SDL_SCANCODE_BACKSPACE];
    if (enter) { held = (held & ~(uint64_t)HidNpadButton_Plus) | HidNpadButton_A; if (!enterWas) down = (down & ~(uint64_t)HidNpadButton_Plus) | HidNpadButton_A; }
    if (back) { held |= HidNpadButton_B; if (!backWas) down |= HidNpadButton_B; }
    enterWas = enter;
    backWas = back;
#endif
    g_repeat = false;
    if (downOut && !down)
        if (const uint64_t more = heldRepeat(held, sideways)) { down = more; g_repeat = true; }
    if (down && !g_repeat) heldRepeat(held, sideways);  // a new press starts the wait
    const uint64_t tapped = touch::menu();
    held |= tapped;
    down |= tapped;
    if (downOut) *downOut = down;
    return held;
}

// Cheat list: A turns a code on or off, B goes back.
// Typing a code: letters and numbers in a grid, so it works with a controller, a finger or a keyboard's arrows alike.
static bool typeCode(std::string& out) {
    static const char KEYS[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ:-+?";
    const int n = (int)sizeof KEYS, cols = 8;  // the last one is Done
    int sel = 0;
    out.clear();
    while (appletMainLoop()) {
        uint64_t down;
        readButtons(&down, true);
        const int tapped = touch::cell();
        if (tapped >= 0) { sel = tapped; down = HidNpadButton_A; }
        if (down & HidNpadButton_B) { if (out.empty()) return false; out.pop_back(); }
        if (down & HidNpadButton_AnyLeft) sel = goUp(sel, n);
        if (down & HidNpadButton_AnyRight) sel = goDown(sel, n);
        if (down & HidNpadButton_AnyUp) sel = sel >= cols ? sel - cols : g_repeat ? sel : n - 1;
        if (down & HidNpadButton_AnyDown) sel = sel == n - 1 ? (g_repeat ? sel : 0) : std::min(sel + cols, n - 1);
        if ((down & HidNpadButton_A) && sel == n - 1) { if (!out.empty()) return true; }
        else if ((down & HidNpadButton_A) && out.size() < 60) out += KEYS[sel];
        if ((down & HidNpadButton_X) && out.size() < 60) out += ' ';
        if ((down & HidNpadButton_Plus) && !out.empty()) return true;
        drawGame();
        const int pw = fitW(760), size = (pw - PAD * 2) / cols;
        panel(pw, "Enter a code", std::string(cheatDevices()) + (*cheatDevices() ? ". " : "") + "A + joins two parts");
        roundFill(PAD, TOP, pw - PAD * 2, 60, 10, C_CARD);
        const std::string show = textW(P.ui, out) > pw - PAD * 2 - 40 ? "..." + out.substr(out.size() - 24) : out;
        text(P.ui, show + "_", PAD + 16, midY(P.ui, TOP + 30), C_TEXT);
        for (int i = 0; i < n; i++) {
            const int x = PAD + i % cols * size, y = TOP + 84 + i / cols * 68;
            const SDL_Color c = i == sel ? C_INK : C_TEXT;
            const int w = i == n - 1 ? size * cols - 6 : size - 6;
            roundFill(x, y, w, 62, 10, i == sel ? C_ACCENT : C_CARD);
            text(P.ui, i == n - 1 ? "Done" : std::string(1, KEYS[i]), x + w / 2, midY(P.ui, y + 31), c, true);
            touch::cellAt(x, y, w, 62);
        }
        hints({{"A", "Type"}, {"B", out.empty() ? "Back" : "Delete"}, {"X", "Space"}, {"+", "Done"}});
        SDL_RenderPresent(P.ren);
    }
    return false;
}

static void finderMenu() {
    static const char* const OPS[] = {"It's this number now", "It went down", "It went up", "It stayed the same", "It changed"};
    enum { R_VALUE = 0, R_OPS = 1, R_AGAIN = 6, R_FIXED = 7, MOST = 6 };
    int sel = 0;
    while (appletMainLoop()) {
        uint64_t down;
        readButtons(&down, sel == R_VALUE);
        const int list = FIND.active && FIND.hits.size() <= MOST ? (int)FIND.hits.size() : 0, n = R_FIXED + list;
        sel = std::min(sel, n - 1);
        if (down & HidNpadButton_B) break;
        if (down & HidNpadButton_AnyUp) sel = goUp(sel, n);
        if (down & HidNpadButton_AnyDown) sel = goDown(sel, n);
        const int by = down & (HidNpadButton_L | HidNpadButton_R) ? 10 : 1;
        if (sel == R_VALUE && (down & (HidNpadButton_AnyRight | HidNpadButton_R | HidNpadButton_A))) FIND.value = (FIND.value + by) & 255;
        if (sel == R_VALUE && (down & (HidNpadButton_AnyLeft | HidNpadButton_L))) FIND.value = (FIND.value - by) & 255;
        if ((down & HidNpadButton_A) && sel >= R_OPS && sel < R_AGAIN && !findStep((FindOp)(sel - R_OPS))) toast("This system doesn't share its memory, so it can't be searched");
        if ((down & HidNpadButton_A) && sel == R_AGAIN) { FIND.active = false; FIND.hits.clear(); FIND.before.clear(); }
        if ((down & HidNpadButton_A) && sel >= R_FIXED && sel - R_FIXED < list) {
            char code[40], name[60];
            snprintf(code, sizeof code, "ram:%X=%02X", (unsigned)FIND.hits[sel - R_FIXED], FIND.value);
            snprintf(name, sizeof name, "Found: always %d", FIND.value);
            addCheat(name, code);
            toast("Locked at %d. It's in your cheats", FIND.value);
        }
        drawGame();
        const int pw = fitW(760), rowH = upright() ? 64 : 38;
        panel(pw, "Cheat finder", !FIND.active ? "Search, play a little, then search again" : FIND.hits.empty() ? "Nothing fits. Start again" :
              std::to_string(FIND.hits.size()) + (FIND.hits.size() == 1 ? " possible place" : " possible places"));
        for (int i = 0; i < R_FIXED + list; i++) {
            std::string label, val;
            char b[60];
            if (i == R_VALUE) { label = "Number to look for, or lock to"; val = "\xe2\x80\xb9 " + std::to_string(FIND.value) + " \xe2\x80\xba"; }
            else if (i < R_AGAIN) label = OPS[i - R_OPS];
            else if (i == R_AGAIN) label = "Start again";
            else {
                const uint8_t* m = memoryAt(RETRO_MEMORY_SYSTEM_RAM, FIND.hits[i - R_FIXED]);
                snprintf(b, sizeof b, "Lock place %X to %d", (unsigned)FIND.hits[i - R_FIXED], FIND.value);
                label = b;
                val = "now " + std::to_string(m ? *m : 0);
            }
            row(0, TOP + i * rowH, pw, rowH - 4, i == sel, label, val, i == R_VALUE);
        }
        hints({{"A", sel == R_VALUE ? "Up" : "Select"}, {"B", "Back"}, {"L R", "By ten"}});
        drawToast();
        SDL_RenderPresent(P.ren);
    }
    while (appletMainLoop() && (readButtons(nullptr) & HidNpadButton_B)) SDL_Delay(10);
}

static void cheatMenu() {
    int sel = 0, scroll = 0;
    const int rows = 10;
    while (appletMainLoop()) {
        uint64_t down;
        readButtons(&down);
        const int rowH = rowTall(50), pw = fitW(760), n = (int)CHEATS.size() + 2;
        if (down & HidNpadButton_B) break;
        if (down & HidNpadButton_AnyUp) sel = goUp(sel, n);
        if (down & HidNpadButton_AnyDown) sel = goDown(sel, n);
        if (down & HidNpadButton_L) sel = std::max(0, sel - rows);
        if (down & HidNpadButton_R) sel = std::min(n - 1, sel + rows);
        if (down & HidNpadButton_A) {
            std::string code;
            if (sel == 0) { if (typeCode(code)) {
                std::vector<Poke> pokes;
                std::string rest;
                readCode(code, pokes, rest);
                if (isGameBoy() && !rest.empty()) toast("That isn't a Game Boy code: 8 letters and numbers, like 01630AC1");
                else { addCheat(code, code); toast("Added and switched on"); }
            } continue; }
            if (sel == 1) { finderMenu(); continue; }
            CHEATS[sel - 2].on = !CHEATS[sel - 2].on;
            applyCheats();
            saveCheatsOn();
        }
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + rows) scroll = sel - rows + 1;

        drawGame();
        int on = 0;
        for (auto& c : CHEATS) on += c.on;
        panel(pw, "Cheats", n > 2 ? std::to_string(n - 2) + (n == 3 ? " code, " : " codes, ") + std::to_string(on) + " on" : "No codes for this game yet");
        for (int r = 0; r < rows && scroll + r < n; r++) {
            const int i = scroll + r, y = TOP + r * rowH;
            if (i == 0) row(0, y, pw, rowH - 4, i == sel, "Enter a code", cheatDevices());
            else if (i == 1) row(0, y, pw, rowH - 4, i == sel, "Cheat finder", "Search the game's memory");
            else { const Cheat& c = CHEATS[i - 2]; row(0, y, pw, rowH - 4, i == sel, c.desc.empty() ? c.code : c.desc, c.on ? "On" : "Off", c.on); }
        }
        scrollBar(pw, TOP, rows * rowH - 4, scroll, rows, n);
        hints({{"A", sel < 2 ? "Open" : "On/off"}, {"B", "Back"}, {"L R", "Page"}});
        drawToast();
        SDL_RenderPresent(P.ren);
    }
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_A | HidNpadButton_B))) SDL_Delay(10);
}

// RetroAchievements pop-up: slides down from the top. Unlocks get the accent bar and stay longer.
static struct { std::string title, detail; bool big = false; Uint32 start = 0, until = 0; } BANNER;

static void drawBanner() {
    Uint32 now = SDL_GetTicks();
    if (now > BANNER.until) {
        std::string t, d;
        bool big;
        if (!ra::popMessage(t, d, big)) return;
        BANNER = {t, d, big, now, now + (big ? 5000u : 3500u)};
    }
    float in = std::min(1.f, (now - BANNER.start) / 250.f), out = std::min(1.f, (BANNER.until - now) / 250.f);
    float k = std::min(in, out);
    int w = std::min(W - 120, std::max(textW(P.ui, BANNER.title), textW(P.small, BANNER.detail)) + 116), h = BANNER.detail.empty() ? 60 : 84;
    int x = W / 2 - w / 2, y = (int)(-h + (h + 24) * k);
    card(x, y, w, h, 12, C_CARD, BANNER.big ? C_ACCENT : C_LINE);
    drawStar(x + 20, y + h / 2 - 22, 44);
    textClipped(P.ui, BANNER.title, x + 80, midY(P.ui, y + (BANNER.detail.empty() ? h / 2 : 30)), w - 100, C_TEXT);
    if (!BANNER.detail.empty()) textClipped(P.small, BANNER.detail, x + 80, midY(P.small, y + 58), w - 100, C_DIM);
}

// Something SDL has to draw over the game this frame (a message or an achievement), or a look
// only SDL gives (scanlines): that frame goes the old way.
static bool overlayWanted() {
    Uint32 now = SDL_GetTicks();
    return (P.toast[0] && now <= P.toastUntil) || now <= BANNER.until || ra::hasMessage() || (touch::shown() && !touchgl::ready()) || G.screen == SCREEN_SCANLINES;
}

static void achievementsMenu() {
    std::vector<ra::Entry> list = ra::list();
    int sel = 0, scroll = 0;
    const int rows = 7;
    int rowH = 72, pw = 760;
    while (appletMainLoop()) {
        uint64_t down;
        readButtons(&down);
        rowH = rowTall(72);
        pw = fitW(760);
        int n = (int)list.size();
        if (down & (HidNpadButton_B | HidNpadButton_A)) break;
        if (n && (down & HidNpadButton_AnyUp)) sel = goUp(sel, n);
        if (n && (down & HidNpadButton_AnyDown)) sel = goDown(sel, n);
        if (n && (down & HidNpadButton_L)) sel = std::max(0, sel - rows);
        if (n && (down & HidNpadButton_R)) sel = std::min(n - 1, sel + rows);
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + rows) scroll = sel - rows + 1;
        ra::idle();

        drawGame();
        panel(pw, "Achievements", ra::summary() + " unlocked  \xc2\xb7  RetroAchievements (softcore)");
        for (int r = 0; r < rows && scroll + r < n; r++) {
            int i = scroll + r, y = TOP + r * rowH;
            const ra::Entry& e = list[i];
            const bool on = i == sel;
            SDL_Color c = rowBack(0, y, pw, rowH - 4, on);
            if (e.unlocked) {
                if (on) roundFill(PAD - 2, y + 15, 40, 40, 20, C_INK);  // the star is purple too
                drawStar(PAD, y + 17, 36);
            }
            else {  // not yet: an empty ring
                roundFill(PAD + 7, y + 24, 22, 22, 11, on ? C_INK : C_DIM);
                roundFill(PAD + 9, y + 26, 18, 18, 9, on ? C_ACCENT : C_BG);
            }
            textClipped(P.ui, e.title, PAD + 50, midY(P.ui, y + 24), pw - 210, on || e.unlocked ? c : C_DIM);
            textClipped(P.small, e.description, PAD + 50, midY(P.small, y + 51), pw - 130, on ? C_INK : C_DIM);
            textRight(P.ui, std::to_string(e.points), pw - PAD - 6, midY(P.ui, y + 24), on || e.unlocked ? c : C_DIM);
        }
        scrollBar(pw, TOP, rows * rowH - 4, scroll, rows, n);
        hints({{"B", "Back"}, {"L R", "Page"}});
        SDL_RenderPresent(P.ren);
    }
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_A | HidNpadButton_B))) SDL_Delay(10);
}

// --- Controls ----------------------------------------------------------------------------------
static const char* RETRO_NAMES[16] = {"B", "Y", "Select", "Start", "Up", "Down", "Left", "Right",
                                      "A", "X", "L", "R", "L2", "R2", "L3", "R3"};

// A physical button's name, as printed on this device's controller.
static std::string physName(int i) {
    if (i < 0 || i >= NBUTTONS) return "None";
    uint64_t nx = BUTTONS[i].nx;
#ifdef COMET_PC
    // Xbox-style pads by position (the Switch's B is the bottom button: Xbox A).
    static const struct { uint64_t nx; const char* n; } PC[] = {
        {HidNpadButton_B, "A (bottom)"}, {HidNpadButton_A, "B (right)"}, {HidNpadButton_Y, "X (left)"}, {HidNpadButton_X, "Y (top)"},
        {HidNpadButton_L, "LB"}, {HidNpadButton_R, "RB"}, {HidNpadButton_ZL, "LT"}, {HidNpadButton_ZR, "RT"},
        {HidNpadButton_Minus, "View"}, {HidNpadButton_Plus, "Menu"}, {HidNpadButton_StickL, "Left stick press"},
        {HidNpadButton_StickR, "Right stick press"}, {HidNpadButton_Up, "D-pad up"}, {HidNpadButton_Down, "D-pad down"},
        {HidNpadButton_Left, "D-pad left"}, {HidNpadButton_Right, "D-pad right"}};
#else
    static const struct { uint64_t nx; const char* n; } PC[] = {
        {HidNpadButton_B, "B"}, {HidNpadButton_A, "A"}, {HidNpadButton_Y, "Y"}, {HidNpadButton_X, "X"},
        {HidNpadButton_L, "L"}, {HidNpadButton_R, "R"}, {HidNpadButton_ZL, "ZL"}, {HidNpadButton_ZR, "ZR"},
        {HidNpadButton_Minus, "Minus"}, {HidNpadButton_Plus, "Plus"}, {HidNpadButton_StickL, "Left stick press"},
        {HidNpadButton_StickR, "Right stick press"}, {HidNpadButton_Up, "D-pad up"}, {HidNpadButton_Down, "D-pad down"},
        {HidNpadButton_Left, "D-pad left"}, {HidNpadButton_Right, "D-pad right"}};
#endif
    for (auto& e : PC)
        if (e.nx == nx) return e.n;
    return "?";
}

// The physical buttons newly pressed on any controller (not swapped for menus).
static uint64_t rawDown() {
    uint64_t down = 0;
    for (int i = 0; i < 4; i++) {
        padUpdate(&P.pads[i]);
        down |= padGetButtonsDown(&P.pads[i]);
    }
    return down;
}

// Waits for the button that should press "r": the first one pressed in the next five seconds.
static void captureButton(int r, const std::string& name) {
    while (appletMainLoop()) {  // let go of the button that opened this first
        uint64_t held = 0;
        for (int i = 0; i < 4; i++) { padUpdate(&P.pads[i]); held |= padGetButtons(&P.pads[i]); }
        if (!held) break;
        SDL_Delay(10);
    }
    Uint32 until = SDL_GetTicks() + 5000;
    while (appletMainLoop() && SDL_GetTicks() < until) {
        uint64_t d = rawDown();
        for (int i = 0; i < NBUTTONS; i++)
            if (d & BUTTONS[i].nx) {
                RM.src[r] = (uint8_t)i;
                return;
            }
        drawGame();
        panel(fitW(760), "Press a button", "for " + name);
        int left = (int)((until - SDL_GetTicks()) / 1000 + 1);
        text(P.headFont, std::to_string(std::clamp(left, 1, 5)), PAD + 6, TOP + 20, C_ACCENT);
        text(P.ui, "Wait to keep it as it was.", PAD + 6, TOP + 76, C_DIM);
        SDL_RenderPresent(P.ren);
#ifdef COMET_PC
        SDL_Delay(8);
#endif
    }
}

#ifdef COMET_PC
// Which controller is which player: press the bottom button on each, in order.
static void playerOrderMenu() {
    int next = 0;
    std::vector<std::string> names = pcPadNames();
    while (appletMainLoop() && next < 4) {
        uint64_t down;
        readButtons(&down);
        if (down & HidNpadButton_B) break;
        int who = pcPadPressedSouth();
        if (who >= 0) {
            pcMovePad(who, next);
            next++;
            names = pcPadNames();
        }
        drawGame();
        const int pw = fitW(760);
        panel(pw, "Player order", "Player " + std::to_string(next + 1) + ": press the bottom button (Xbox A) on its controller");
        for (int i = 0; i < 4; i++)
            row(0, TOP + i * 56, pw, 52, i == next, "Player " + std::to_string(i + 1),
                i < (int)names.size() && !names[i].empty() ? names[i] : (i == 0 ? "Keyboard" : "None"), i < next);
        hints({{"B", "Done"}});
        SDL_RenderPresent(P.ren);
    }
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_A | HidNpadButton_B))) SDL_Delay(10);
}
#endif


// --- pictures ---------------------------------------------------------------------------------
// A PNG of the game as it is now (no menu): saved in screenshots/ and offered to a phone.
static void pngChunk(std::string& out, const char* type, const std::string& data) {
    uint32_t n = (uint32_t)data.size();
    char len[4] = {(char)(n >> 24), (char)(n >> 16), (char)(n >> 8), (char)n};
    out.append(len, 4);
    std::string td = std::string(type, 4) + data;
    out += td;
    uLong c = crc32(0L, (const Bytef*)td.data(), (uInt)td.size());
    char cc[4] = {(char)(c >> 24), (char)(c >> 16), (char)(c >> 8), (char)c};
    out.append(cc, 4);
}

static std::string encodePng(const uint8_t* argb, int w, int h, int pitch) {
    std::string raw;
    raw.reserve((size_t)h * (w * 3 + 1));
    for (int y = 0; y < h; y++) {
        raw += (char)0;
        const uint32_t* row = (const uint32_t*)(argb + (size_t)y * pitch);
        for (int x = 0; x < w; x++) {
            uint32_t p = row[x];
            raw += (char)(p >> 16); raw += (char)(p >> 8); raw += (char)p;
        }
    }
    uLongf zn = compressBound(raw.size());
    std::string z(zn, '\0');
    if (compress2((Bytef*)&z[0], &zn, (const Bytef*)raw.data(), raw.size(), 6) != Z_OK) return "";
    z.resize(zn);
    std::string out("\x89PNG\r\n\x1a\n", 8), ihdr;
    uint32_t v[2] = {(uint32_t)w, (uint32_t)h};
    for (uint32_t x : v) { ihdr += (char)(x >> 24); ihdr += (char)(x >> 16); ihdr += (char)(x >> 8); ihdr += (char)x; }
    ihdr += std::string("\x08\x02\x00\x00\x00", 5);  // 8-bit RGB
    pngChunk(out, "IHDR", ihdr);
    pngChunk(out, "IDAT", z);
    pngChunk(out, "IEND", "");
    return out;
}

[[maybe_unused]] static bool takePicture() {
    int w = 0, h = 0;
    SDL_GetRendererOutputSize(P.ren, &w, &h);
    if (w <= 0 || h <= 0) return false;
    drawGame();
    std::vector<uint8_t> px((size_t)w * h * 4);
    if (SDL_RenderReadPixels(P.ren, nullptr, SDL_PIXELFORMAT_ARGB8888, px.data(), w * 4) != 0) return false;
    std::string png = encodePng(px.data(), w, h, w * 4);
    if (png.empty()) return false;
    char stamp[32];
    time_t t = time(nullptr);
    strftime(stamp, sizeof stamp, "%Y-%m-%d %H.%M.%S", localtime(&t));
    std::string name = P.gameBase + " " + stamp + ".png";
    std::string dir = std::string(ROOT) + "/screenshots";
    mkdirs(dir);
    writeFile(dir + "/" + name, png.data(), png.size());
    phonepad::addPicture(png, name);
    logLine("picture: %s (%dx%d)", name.c_str(), w, h);
    return true;
}

// Phone as a controller (or, with pics, the pictures page): a QR code to scan with a phone on the same Wi-Fi.
static void phoneMenu(bool pics = false) {
    std::string url, err;
    bool ok = phonepad::start(url, err);
    if (ok && pics) url += "/pics";
    QrCode qr;
    if (ok) qrEncode(url, qr);
    while (appletMainLoop()) {
        uint64_t down;
        readButtons(&down);
        if (down & (HidNpadButton_B | HidNpadButton_A)) break;
        drawGame();
        const int pw = fitW(820), x = PAD + 6;
        panel(pw, pics ? "Picture saved" : "Phone as a controller", "");
        auto line = [&](TTF_Font* f, int y, const std::string& t, SDL_Color c, int w) { textClipped(f, t, x, midY(f, y), w, c); };
        if (!ok) {
            line(P.ui, TOP + 30, err, C_DIM, pw - x * 2);
        } else {
            const int cell = std::max(4, 340 / std::max(1, qr.size + 8)), qs = (qr.size + 8) * cell, qx = upright() ? (pw - qs) / 2 : pw - qs - PAD, qy = upright() ? TOP + 330 : TOP + 6;
            roundFill(qx, qy, qs, qs, 12, {255, 255, 255, 255});
            for (int y = 0; y < qr.size; y++)
                for (int c = 0; c < qr.size; c++)
                    if (qr.at(c, y)) fill(qx + (c + 4) * cell, qy + (y + 4) * cell, cell, cell, {0, 0, 0, 255});
            const int tw = upright() ? pw - x * 2 : pw - qs - PAD * 2 - 30, n = phonepad::phones();
            line(P.ui, TOP + 30, "1. Phone on the same Wi-Fi", C_TEXT, tw);
            line(P.ui, TOP + 78, "2. Scan the code", C_TEXT, tw);
            line(P.ui, TOP + 126, pics ? "3. Tap and hold to save it" : "3. Turn it sideways to play", C_TEXT, tw);
            line(P.small, TOP + 190, url, C_DIM, tw);
            if (pics) {
                line(P.small, TOP + 222, "Your last 12 pictures are there.", C_DIM, tw);
                line(P.small, TOP + 254, "Also saved on this device.", C_DIM, tw);
            } else {
                line(P.small, TOP + 222, "Up to 3 phones: players 2 to 4.", C_DIM, tw);
                line(P.ui, TOP + 280, n ? std::to_string(n) + (n == 1 ? " phone connected" : " phones connected") : "Waiting for a phone...", n ? C_ACCENT : C_DIM, tw);
            }
        }
        hints({{"B", "Back"}});
        SDL_RenderPresent(P.ren);
    }
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_A | HidNpadButton_B))) SDL_Delay(10);
}

// Controls: swap A/B, the button layout (for this system or this game), turbo, player order.
static void controlsMenu() {
    enum { C_SWAP, C_SCOPE, C_PLAYERS, C_PHONE, C_RESET, C_FIRST };
    int sel = 0, scroll = 0;
    const int rows = 10;
    int rowH = 50, pw = 760;
    bool dirty = false;
    while (appletMainLoop()) {
        uint64_t down;
        readButtons(&down);
        rowH = rowTall(50);
        pw = fitW(760);
        int n = C_FIRST + 16;
        if (down & HidNpadButton_B) break;
        if (down & HidNpadButton_AnyUp) sel = goUp(sel, n);
        if (down & HidNpadButton_AnyDown) sel = goDown(sel, n);
        if (down & HidNpadButton_L) sel = std::max(0, sel - rows);
        if (down & HidNpadButton_R) sel = std::min(n - 1, sel + rows);
        bool a = down & HidNpadButton_A;
        bool side = down & (HidNpadButton_AnyLeft | HidNpadButton_AnyRight);
        if (sel == C_SWAP && (a || side)) { G.swapAB = !G.swapAB; saveGameSettings(); }
        if (sel == C_SCOPE && (a || side)) {
            if (dirty) remapSave();  // keep what was changed where it was being changed
            dirty = false;
            RM.game = !RM.game;
            // Switching to "this game" starts from the system's layout; back to the system's drops the game's own.
            if (!RM.game) { remove(remapGamePath().c_str()); remapLoad(); }
            else remapSave();
        }
#ifdef COMET_PC
        if (sel == C_PLAYERS && a) playerOrderMenu();
#else
        if (sel == C_PLAYERS && a) {
            HidLaControllerSupportArg arg;
            hidLaCreateControllerSupportArg(&arg);
            arg.hdr.player_count_max = 4;
            HidLaControllerSupportResultInfo info;
            hidLaShowControllerSupport(&info, &arg);  // the Switch's own "Change grip/order" screen
        }
#endif
        if (sel == C_RESET && a) { remapDefault(); dirty = true; toast("Default buttons"); }
        if (sel == C_PHONE && a) phoneMenu();
        if (sel >= C_FIRST) {
            int r = sel - C_FIRST;
            std::string name = g_buttonNames[r].empty() ? RETRO_NAMES[r] : g_buttonNames[r];
            if (a) { captureButton(r, name); dirty = true; }
            if (down & HidNpadButton_X) { RM.turbo ^= (uint16_t)(1u << r); dirty = true; }
            if (down & HidNpadButton_Y) { RM.src[r] = 0xff; dirty = true; }
        }
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + rows) scroll = sel - rows + 1;

        drawGame();
        panel(pw, "Controls", RM.game ? "This game's own button layout" : std::string("Button layout for every ") +
                     (P.sys.library_name ? P.sys.library_name : COMET_CORE) + " game");
        for (int r = 0; r < rows && scroll + r < n; r++) {
            int i = scroll + r;
            std::string label, val;
            if (i == C_SWAP) { label = "Swap A and B"; val = G.swapAB ? "On" : "Off"; }
            else if (i == C_SCOPE) { label = "Layout is for"; val = RM.game ? "This game only" : "All games of this system"; }
            else if (i == C_PLAYERS) { label = "Player order"; val = "Choose"; }
            else if (i == C_PHONE) {
                label = "Phone as a controller";
                int ph = phonepad::phones();
                val = ph ? std::to_string(ph) + " connected" : "Show the code";
            }
            else if (i == C_RESET) { label = "Default buttons"; val = ""; }
            else {
                int b = i - C_FIRST;
                label = g_buttonNames[b].empty() ? RETRO_NAMES[b] : g_buttonNames[b];
                val = physName(RM.src[b] == 0xff ? -1 : RM.src[b]) + ((RM.turbo & (1u << b)) ? "  (turbo)" : "");
            }
            row(0, TOP + r * rowH, pw, rowH - 4, i == sel, label, val, i >= C_FIRST);
        }
        scrollBar(pw, TOP, rows * rowH - 4, scroll, rows, n);
        if (sel >= C_FIRST) hints({{"A", "Change"}, {"X", "Turbo"}, {"Y", "None"}, {"B", "Back"}});
        else hints({{"A", "Select"}, {"B", "Back"}});
        drawToast();
        SDL_RenderPresent(P.ren);
    }
    if (dirty) remapSave();
    remapLoad();
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_A | HidNpadButton_B))) SDL_Delay(10);
}

static std::string agoText(long long at) {
    long long s = std::max(0ll, (long long)time(nullptr) - at);
    if (s < 90) return "A moment ago";
    if (s < 5400) return std::to_string((s + 30) / 60) + " minutes ago";
    if (s < 12 * 3600) { long long h = (s + 1800) / 3600; return h == 1 ? "An hour ago" : std::to_string(h) + " hours ago"; }
    char b[48];
    time_t t = (time_t)at;
    strftime(b, sizeof b, "%b %d, %H:%M", localtime(&t));
    return b;
}

// The timeline: save points as pictures, oldest on the left. True when the game went back.
static bool timeMachineMenu() {
    TMACHINE.wait();
    std::vector<TimePoint> v = TimeMachine::list();
    std::reverse(v.begin(), v.end());
    std::vector<SDL_Texture*> pics(v.size(), nullptr);
    for (size_t i = 0; i < v.size(); i++)
        if (SDL_Surface* s = SDL_LoadBMP((TimeMachine::dir() + "/" + std::to_string(v[i].at) + ".bmp").c_str())) {
            pics[i] = SDL_CreateTextureFromSurface(P.ren, s);
            SDL_FreeSurface(s);
        }
    const int n = (int)v.size();
    int sel = n - 1;
    float shown = (float)sel;  // the strip slides to the chosen picture
    bool went = false, open = true;
    while (open && appletMainLoop()) {
        uint64_t down;
        readButtons(&down, true);
        if (down & HidNpadButton_B) break;
        if (n && (down & HidNpadButton_AnyLeft)) sel = std::max(0, sel - 1);
        if (n && (down & HidNpadButton_AnyRight)) sel = std::min(n - 1, sel + 1);
        if (down & HidNpadButton_Y) { G.timeMachine = !G.timeMachine; saveGameSettings(); }
        if (n && (down & HidNpadButton_A)) {
            // Keep where the player is now too, so going back can be undone from this same screen.
            std::vector<uint8_t> z;
            std::string err;
            bool have = TimeMachine::read(v[sel].at, z), kept = have && TMACHINE.capture();
            TMACHINE.wait();
            if (have && TimeMachine::load(z, err)) {
                toast(kept ? "Went back. Where you were is in Time machine too" : "Went back");
                RW.reset();
                ra::reset();
                TMACHINE.played = 0;
                went = true;
            } else {
                toast("%s", err.empty() ? "That save point is gone" : err.c_str());
            }
            open = false;
        }
        shown += ((float)sel - shown) * 0.25f;
        drawGame();
        const int px = 0, pw = W, py = 80;
        panel(W, "Time machine", G.timeMachine ? "A save point every 10 minutes you play" : "Off for this game");
        if (!n) {
            text(upright() ? P.small : P.ui, G.timeMachine ? "Nothing here yet. The first save point comes after 10 minutes." : "Turn it on to keep a save point every 10 minutes you play.",
                 W / 2, py + 240, C_DIM, true);
        } else {
            SDL_Rect clip{px, py + 90, pw, 340};
            SDL_RenderSetClipRect(P.ren, &clip);
            for (int pass = 0; pass < 2; pass++)  // the chosen one last, on top
                for (int i = 0; i < n; i++) {
                    if ((i == sel) != (pass == 1)) continue;
                    float off = (float)i - shown, k = std::max(0.f, 1.f - std::min(1.f, fabsf(off)));
                    int w = (int)(300 + 148 * k), h = w * 9 / 16, x = (int)(W / 2 + off * 340 + (off > 0 ? 1 : -1) * std::min(1.f, fabsf(off)) * 60) - w / 2, y = py + 245 - h / 2;
                    if (x > px + pw || x + w < px) continue;
                    if (i == sel) roundFill(x - 5, y - 5, w + 10, h + 10, 9, C_ACCENT);
                    fill(x, y, w, h, {20, 12, 34, 255});
                    SDL_Rect r{x, y, w, h};
                    if (pics[i]) {
                        SDL_SetTextureColorMod(pics[i], (Uint8)(120 + 135 * k), (Uint8)(120 + 135 * k), (Uint8)(120 + 135 * k));
                        SDL_RenderCopy(P.ren, pics[i], nullptr, &r);
                    } else text(P.small, "No picture", x + w / 2, midY(P.small, y + h / 2), C_DIM, true);
                }
            SDL_RenderSetClipRect(P.ren, nullptr);
            text(P.ui, agoText(v[sel].at), W / 2, py + 392, C_TEXT, true);
            const int tw = std::min(pw - 160, n * 60);  // the line underneath
            fill(W / 2 - tw / 2, py + 462, tw, 2, C_LINE);
            for (int i = 0; i < n; i++) {
                int x = n > 1 ? W / 2 - tw / 2 + tw * i / (n - 1) : W / 2;
                int d = i == sel ? 16 : 8;
                roundFill(x - d / 2, py + 463 - d / 2, d, d, d / 2, i == sel ? C_ACCENT : C_DIM);
            }
        }
        if (n) hints({{"A", "Go back to here"}, {"Y", G.timeMachine ? "Turn off" : "Turn on"}, {"B", "Back"}});
        else hints({{"Y", G.timeMachine ? "Turn off" : "Turn on"}, {"B", "Back"}});
        SDL_RenderPresent(P.ren);
    }
    for (SDL_Texture* t : pics) if (t) SDL_DestroyTexture(t);
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_A | HidNpadButton_B))) SDL_Delay(10);
    return went;
}

// Report a problem: what's wrong, for things that aren't crashes. Nothing is sent from here: a file
// goes in sdmc:/config/lumrift-comet/problems/ and Lumrift sends it when the player is back there.
static bool reportMenu() {
    static const char* KINDS[][2] = {{"sound", "Sound crackles or is missing"}, {"slow", "Slow or stuttering"}, {"picture", "Wrong or missing graphics"},
                                     {"stuck", "Frozen or stuck"}, {"controls", "Buttons don't do what they should"}, {"saves", "Saves don't work"}, {"other", "Something else"}};
    const int n = (int)(sizeof KINDS / sizeof KINDS[0]), rowH = 52;
    int sel = 0;
    bool sent = false;
    while (appletMainLoop()) {
        uint64_t down;
        readButtons(&down);
        if (down & HidNpadButton_B) break;
        if (down & HidNpadButton_AnyUp) sel = goUp(sel, n);
        if (down & HidNpadButton_AnyDown) sel = goDown(sel, n);
        if (down & HidNpadButton_A) {
            std::vector<uint8_t> log;
            readFile(std::string(ROOT) + "/last-run.log", log);
            size_t from = log.size() > 30000 ? log.size() - 30000 : 0;
            char head[700];
            int hn = snprintf(head, sizeof head, "problem\t%s\ngame\t%s%s\ncore\t%s\ncoreVersion\t%s\ncomet\t%s\nfps\t%.1f of %.1f\nminutes\t%u\nsettings\tscreen %d, size %d, hotkeys %d, fast3d %d, riftplay %d\n\n",
                              KINDS[sel][0], P.gameBase.substr(0, 150).c_str(), g_gameExt.empty() ? "" : ("." + g_gameExt.substr(0, 10)).c_str(), COMET_CORE,
                              P.sys.library_version ? std::string(P.sys.library_version).substr(0, 40).c_str() : "", COMET_VERSION, g_fpsAverage, P.av.timing.fps,
                              (unsigned)(g_frame / 3600), G.screen, G.size, G.hotkeys ? 1 : 0, G.fast3d ? 1 : 0, riftplay::playing() ? 1 : 0);
            std::string all(head, std::min<size_t>(hn > 0 ? hn : 0, sizeof head - 1));
            all.append((const char*)log.data() + from, log.size() - from);
            std::string dir = std::string(ROOT) + "/problems";
            mkdirs(dir);
            sent = writeFile(dir + "/" + std::to_string((long long)time(nullptr)) + ".txt", all.data(), all.size());
            toast(sent ? "Thanks! It's sent when you're back in Lumrift" : "Couldn't save the report");
            break;
        }
        drawGame();
        const int pw = fitW(760);
        panel(pw, "Report a problem", "What's wrong with this game?");
        for (int i = 0; i < n; i++) row(0, TOP + i * rowH, pw, rowH - 4, i == sel, KINDS[i][1]);
        text(P.small, "Sends the game's name, your choice and Comet's log.", PAD + 6, TOP + n * rowH + 24, C_DIM);
        text(P.small, "Not your name or your account.", PAD + 6, TOP + n * rowH + 54, C_DIM);
        hints({{"A", "Send"}, {"B", "Back"}});
        SDL_RenderPresent(P.ren);
    }
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_A | HidNpadButton_B))) SDL_Delay(10);
    return sent;
}

// How this game looks and plays. The panel leaves the game in view, so a change shows right away.
static void settingsMenu() {
    enum { S_SCREEN, S_SIZE, S_FAST3D, S_FPS, S_HOTKEYS, S_TOUCH, S_TSIZE, S_TFADE, S_GUN, S_COUNT };
    std::vector<int> items;
    for (int i = 0; i < S_COUNT; i++)
        if (!(i == S_FAST3D && !(HW.on && HW.directOk)) && !(i >= S_TOUCH && i <= S_TFADE && !touch::possible()) && !(i == S_GUN && !GUN.device)) items.push_back(i);
    const int n = (int)items.size();
    int sel = 0;
    while (appletMainLoop()) {
        uint64_t down;
        readButtons(&down);
        const int pw = fitW(560), rowH = rowTall(52, H >= 1360 ? 64 : 56);
        ra::idle();
        if (down & HidNpadButton_B) break;
        if (down & HidNpadButton_AnyUp) sel = goUp(sel, n);
        if (down & HidNpadButton_AnyDown) sel = goDown(sel, n);
        const int dir = down & (HidNpadButton_AnyRight | HidNpadButton_A) ? 1 : down & HidNpadButton_AnyLeft ? -1 : 0;
        if (dir) {
            switch (items[sel]) {
                case S_SCREEN: G.screen = (G.screen + SCREEN_COUNT + dir) % SCREEN_COUNT; break;
                case S_SIZE: G.size = (G.size + SIZE_COUNT + dir) % SIZE_COUNT; break;
                case S_FAST3D: G.fast3d = !G.fast3d; break;
                case S_FPS: G.fps = !G.fps; break;
                case S_HOTKEYS: G.hotkeys = !G.hotkeys; break;
                case S_TOUCH: touch::SET.on = !touch::SET.on; touch::save(); break;
                case S_TSIZE: touch::SET.size = (touch::SET.size + 3 + dir) % 3; touch::save(); break;
                case S_TFADE: touch::SET.look = (touch::SET.look + 3 + dir) % 3; touch::save(); break;
                case S_GUN:
                    G.gun = !G.gun;
                    retro_set_controller_port_device(GUN.port, G.gun ? GUN.device : P.padDevice[GUN.port]);
                    GUN.yaw = GUN.pitch = 0;
#ifdef COMET_PC
                    if (G.gun) toast("Aim with the mouse (or a controller's motion) \xc2\xb7 click or RT shoots \xc2\xb7 right click or LT reloads");
#else
                    if (G.gun) toast("Aim by tilting the controller or with the right stick \xc2\xb7 ZR shoots \xc2\xb7 ZL reloads \xc2\xb7 R recentres");
#endif
                    break;
                default: break;
            }
            saveGameSettings();
        }
        drawGame();
        if (items[sel] >= S_TOUCH && items[sel] <= S_TFADE && !upright()) touch::draw(true);  // see the change as it's made
        panel(pw, "Settings", "Kept for this game");
        const char* help = "";
        for (int r = 0; r < n; r++) {
            std::string label, val;
            const char* about = "";
            switch (items[r]) {
                case S_SCREEN: label = "Screen"; val = SCREEN_NAMES[G.screen]; about = "Sharp pixels, a softer picture, or old TV lines."; break;
                case S_SIZE: label = "Size"; val = SIZE_NAMES[G.size]; about = "Pixel perfect keeps every pixel the same size. Stretch fills the screen."; break;
                case S_FAST3D: label = "3D output"; val = G.fast3d ? "Fast" : "Compatible"; about = "Try Compatible if the picture is wrong or missing."; break;
                case S_FPS: label = "Frame rate"; val = G.fps ? "Shown" : "Hidden"; about = "Shows how fast the game is running, in the corner."; break;
                case S_HOTKEYS: label = "Rewind and fast-forward"; val = G.hotkeys ? "On" : "Off"; about = TXT_REWIND; break;
                case S_TOUCH: label = "Touch controls"; val = touch::SET.on ? "On" : "Off"; about = "Touch the screen for buttons. Pressing a real one hides them. For every game."; break;
                case S_TSIZE: label = "Touch button size"; val = touch::SIZES[touch::SET.size]; about = "How big the buttons on the screen are. For every game."; break;
                case S_TFADE: label = "Touch button look"; val = touch::LOOKS[touch::SET.look]; about = "How much of the game shows through the buttons. For every game."; break;
                case S_GUN: label = "Light gun"; val = G.gun ? "On" : "Off"; about = "For games made for a light gun."; break;
            }
            if (r == sel) { val = "\xe2\x80\xb9  " + val + "  \xe2\x80\xba"; help = about; }
            row(0, TOP + r * rowH, pw, rowH - 4, r == sel, label, val);
        }
        // What the chosen one does, in up to three lines.
        std::string line, word;
        int y = TOP + n * rowH + 26;
        for (const char* c = help;; c++) {
            if (*c && *c != ' ') { word += *c; continue; }
            if (!line.empty() && textW(P.small, line + " " + word) > pw - PAD * 2 - 12) { text(P.small, line, PAD + 6, y, C_DIM); y += 28; line.clear(); }
            line += (line.empty() ? "" : " ") + word;
            word.clear();
            if (!*c) break;
        }
        text(P.small, line, PAD + 6, y, C_DIM);
        if (items[sel] >= S_TOUCH && items[sel] <= S_TFADE && upright()) touch::draw(true);
        hints({{"A", "Change"}, {"B", "Back"}});
        drawToast();
        SDL_RenderPresent(P.ren);
    }
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_A | HidNpadButton_B))) SDL_Delay(10);
}

static MenuResult pauseMenu() {
    if (P.audio) SDL_PauseAudioDevice(P.audio, 1);
    static int slot = 0;
    int sel = 0;
    MenuResult result = MENU_RESUME;
    bool open = true;
    enum { M_RESUME, M_SAVE, M_LOAD, M_TIME, M_SETTINGS, M_CONTROLS, M_CHEATS, M_ACHIEVEMENTS, M_REPORT, M_RESET, M_QUIT, M_COUNT };
    events::open();
    const Uint32 opened = SDL_GetTicks();
    // Wait for the menu combo to be released so it doesn't act straight away.
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_Plus | HidNpadButton_Minus))) SDL_Delay(10);
    while (open && appletMainLoop()) {
        uint64_t down;
        readButtons(&down);
        ra::idle();
        if (down & HidNpadButton_AnyUp) sel = goUp(sel, M_COUNT);
        if (down & HidNpadButton_AnyDown) sel = goDown(sel, M_COUNT);
        const int cur = sel;
        bool left = down & HidNpadButton_AnyLeft, right = down & HidNpadButton_AnyRight, a = down & HidNpadButton_A;
        if (down & (HidNpadButton_B | HidNpadButton_Plus)) open = false;
        if ((cur == M_SAVE || cur == M_LOAD) && (left || right)) slot = (slot + (right ? 1 : 9)) % 10;
        if (a) {
            switch (cur) {
                case M_RESUME: open = false; break;
                case M_SAVE:
                    toast(saveState(slot) ? "Saved to slot %d" : "Couldn't save to slot %d", slot);
                    open = false;
                    break;
                case M_LOAD:
                    if (riftplay::playing()) {  // the two games would no longer match
                        toast("Load state is off while you play with a friend");
                        open = false;
                        break;
                    }
                    toast(loadState(slot) ? "Loaded slot %d" : "Nothing saved in slot %d", slot);
                    RW.reset();
                    ra::reset();
                    open = false;
                    break;
                case M_TIME:
                    if (riftplay::playing()) {  // the two games would no longer match
                        toast("Time machine is off while you play with a friend");
                        open = false;
                    } else if (timeMachineMenu()) open = false;
                    break;
                case M_REPORT: if (reportMenu()) open = false; break;
                case M_CHEATS: cheatMenu(); break;
                case M_CONTROLS: controlsMenu(); break;
                case M_SETTINGS: settingsMenu(); break;
                case M_ACHIEVEMENTS:
                    if (ra::active()) achievementsMenu();
                    else toast("Sign in to RetroAchievements in Lumrift's Settings");
                    break;
                case M_RESET:
                    coreContext(); retro_reset(); menuContext();
                    RW.reset();
                    ra::reset();
                    toast("Game reset");
                    open = false;
                    break;
                case M_QUIT:
                    result = MENU_QUIT;
                    open = false;
                    break;
                default: break;
            }
        }

        drawGame();
        const int pw = fitW(560), rowH = rowTall(43, 72);
        const float t = std::min(1.f, (SDL_GetTicks() - opened) / 140.f), k = 1 - (1 - t) * (1 - t);
        const int x = (int)(-pw * (1 - k));
        std::string tags, title = gameTitle(&tags), core = P.sys.library_name ? P.sys.library_name : COMET_CORE;
        panel(pw, title, tags.empty() ? core : core + "  \xc2\xb7  " + tags, k);
        int on = 0;
        for (auto& c : CHEATS) on += c.on;
        std::string vals[M_COUNT];
        vals[M_SAVE] = vals[M_LOAD] = "Slot " + std::to_string(slot);
        if (sel == M_SAVE || sel == M_LOAD) vals[sel] = "\xe2\x80\xb9  " + vals[sel] + "  \xe2\x80\xba";
        vals[M_TIME] = G.timeMachine ? "" : "Off";
        vals[M_CHEATS] = CHEATS.empty() ? "None" : on ? std::to_string(on) + " on" : std::to_string(CHEATS.size());
        vals[M_CONTROLS] = RM.game ? "This game's layout" : RM.custom ? "Custom" : G.swapAB ? "A and B swapped" : "";
        vals[M_ACHIEVEMENTS] = ra::active() ? ra::summary() : "Off";
        static const char* labels[M_COUNT] = {"Resume", "Save state", "Load state", "Time machine", "Settings", "Controls", "Cheats",
                                              "Achievements", "Report a problem", "Reset game", "Quit to Lumrift"};
        int y = TOP - 2;
        for (int i = 0; i < M_COUNT; i++) {
            if (i == M_SETTINGS || i == M_REPORT) {  // a thin line between the groups
                fill(x + PAD - 12, y + 5, pw - PAD * 2 + 24, 1, C_LINE);
                y += 12;
            }
            row(x, y, pw, rowH - 3, i == sel, labels[i], vals[i]);
            y += rowH;
        }
        hints({{"A", "Select"}, {"B", "Resume"}}, x);
        drawToast();
        drawBanner();
        SDL_RenderPresent(P.ren);
    }
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Plus)))
        SDL_Delay(10);
    if (P.audio) {
        { SDL_ClearQueuedAudio(P.audio); audioReset(); }
        SDL_PauseAudioDevice(P.audio, 0);
    }
    return result;
}

static void errorScreen(const std::string& msg) {
    while (appletMainLoop()) {
        uint64_t down;
        readButtons(&down);
        if (down & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Plus)) break;
        SDL_SetRenderDrawColor(P.ren, 23, 12, 41, 255);
        SDL_RenderClear(P.ren);
        const char* head = "Lumrift Comet couldn't start this game";
        text(textW(P.bigFont, head) > W - 40 ? P.font : P.bigFont, head, W / 2, 260, {255, 255, 255, 255}, true);
        int y = 330;
        std::string line, word;
        for (const char* c = msg.c_str();; c++) {  // over as many lines as it needs
            if (*c && *c != ' ') { word += *c; continue; }
            if (!line.empty() && textW(P.font, line + " " + word) > W - 60) { text(P.font, line, W / 2, y, {200, 205, 230, 255}, true); y += 36; line.clear(); }
            line += (line.empty() ? "" : " ") + word;
            word.clear();
            if (!*c) break;
        }
        text(P.font, line, W / 2, y, {200, 205, 230, 255}, true);
        text(P.font, upright() ? "Tap to go back" : "Press A to go back", W / 2, y + 90, C_ACCENT, true);
        SDL_RenderPresent(P.ren);
    }
}

#ifdef COMET_PC
// --- frame pacing (PC) -----------------------------------------------------------------------
// The Switch's screen is always 60 Hz, so vsync paces games there. PC screens run at 60, 75, 144
// Hz and more: when the screen's rate matches the game's, vsync paces it; otherwise Comet times
// each frame itself (vsync off), so games never run too fast or too slow.
static double g_frameTime = 1.0 / 60;

static void setupPacing() {
    double fps = P.av.timing.fps > 1 ? P.av.timing.fps : 60;
    g_frameTime = 1.0 / fps;
    SDL_DisplayMode m{};
    int idx = SDL_GetWindowDisplayIndex(P.win);
    bool match = SDL_GetCurrentDisplayMode(idx < 0 ? 0 : idx, &m) == 0 && m.refresh_rate > 0 &&
                 std::abs(m.refresh_rate - fps) < 1.5;
    g_pace = !match;
    SDL_RenderSetVSync(P.ren, g_pace ? 0 : 1);
    logLine("game %.2f fps, screen %d Hz: %s", fps, m.refresh_rate, g_pace ? "timed by Comet" : "vsync");
}

static void paceFrame() {
    if (!g_pace) return;
    static Uint64 next = 0;
    const Uint64 freq = SDL_GetPerformanceFrequency(), per = (Uint64)(freq * g_frameTime);
    Uint64 now = SDL_GetPerformanceCounter();
    if (!next || now > next + per * 4) next = now;  // first frame, or after a pause: start over
    next += per;
    while ((now = SDL_GetPerformanceCounter()) < next) {
        double ms = (double)(next - now) * 1000.0 / freq;
        if (ms > 2) SDL_Delay((Uint32)(ms - 1.5));
    }
}
#endif

// --- startup ---------------------------------------------------------------------------------
// Lumrift's typeface (Space Grotesk, SIL Open Font License) when Lumrift is installed; otherwise
// the Switch's own font.
static bool openFonts() {
    std::string regS = SD("sdmc:/config/lumrift/fonts/SpaceGrotesk-Regular.ttf");
    std::string boldS = SD("sdmc:/config/lumrift/fonts/SpaceGrotesk-Bold.ttf");
#if defined(COMET_PC) && defined(_WIN32)
    if (!exists(regS)) regS = "C:/Windows/Fonts/segoeui.ttf";  // without Lumrift's fonts: Windows' own
    if (!exists(boldS)) boldS = "C:/Windows/Fonts/segoeuib.ttf";
#elif defined(COMET_PC)
    // Without Lumrift's fonts: a common Linux one (Debian/Ubuntu, then Arch and SteamOS paths).
    static const char* const linuxFonts[][2] = {
        {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"},
        {"/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"},
        {"/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf"},
        {"/usr/share/fonts/liberation/LiberationSans-Regular.ttf", "/usr/share/fonts/liberation/LiberationSans-Bold.ttf"}};
    for (auto& f : linuxFonts) {
        if (!exists(regS) && exists(f[0])) regS = f[0];
        if (!exists(boldS) && exists(f[1])) boldS = f[1];
    }
#endif
    const char* reg = regS.c_str();
    const char* bold = boldS.c_str();
    if (exists(reg)) P.font = TTF_OpenFont(reg, 30);
    if (exists(bold)) P.bigFont = TTF_OpenFont(bold, 42);
    else if (exists(reg) && (P.bigFont = TTF_OpenFont(reg, 42))) TTF_SetFontStyle(P.bigFont, TTF_STYLE_BOLD);
    PlFontData f;
    bool sys = R_SUCCEEDED(plGetSharedFontByType(&f, PlSharedFontType_Standard));
    if (!P.font && sys) P.font = TTF_OpenFontRW(SDL_RWFromConstMem(f.address, f.size), 1, 30);
    if (!P.bigFont && sys && (P.bigFont = TTF_OpenFontRW(SDL_RWFromConstMem(f.address, f.size), 1, 42)))
        TTF_SetFontStyle(P.bigFont, TTF_STYLE_BOLD);
    std::string head = SD("sdmc:/config/lumrift/fonts/Unbounded-Bold.ttf");
    const bool unbounded = exists(head);
    auto open = [&](const char* path, int size) {
        if (exists(path)) return TTF_OpenFont(path, size);
        return sys ? TTF_OpenFontRW(SDL_RWFromConstMem(f.address, f.size), 1, size) : nullptr;
    };
    P.ui = open(reg, 26);
    P.small = open(reg, 20);
    P.headFont = open(unbounded ? head.c_str() : bold, unbounded ? 27 : 34);  // it runs wide
    P.headSmall = open(unbounded ? head.c_str() : bold, unbounded ? 20 : 26);
    if (!P.ui) P.ui = P.font;
    if (!P.small) P.small = P.font;
    if (!P.headFont) P.headFont = P.bigFont;
    if (!P.headSmall) P.headSmall = P.headFont;
    return P.font && P.bigFont;
}


static std::string loadGame(const std::string& path) {
    retro_game_info gi{};
    gi.path = path.c_str();
    std::string ext = extOf(path);
    g_gameExt = ext;
    std::string valid = P.sys.valid_extensions ? P.sys.valid_extensions : "";
    bool coreTakesZip = ("|" + valid + "|").find("|zip|") != std::string::npos;
    if (!P.sys.need_fullpath || (ext == "zip" && !coreTakesZip)) {
        if (!readFile(path, P.gameData)) return "Can't read " + path;
        if (ext == "zip" && !coreTakesZip) {
            std::vector<uint8_t> inner;
            std::string name;
            if (!unzipFirst(P.gameData, inner, name)) return "Can't open the zip file";
            g_gameExt = extOf(name);
            P.gameData.swap(inner);
            if (P.sys.need_fullpath) {  // the core wants a real file: unpack next to our data
                std::string leaf = safeFileName(name);
                if (leaf.empty()) return "Can't unpack the zip file";
                std::string tmp = std::string(ROOT) + "/tmp/" + leaf;
                mkdirs(std::string(ROOT) + "/tmp");
                if (!writeFile(tmp, P.gameData.data(), P.gameData.size())) return "Can't unpack the zip file";
                P.gameData.clear();
                P.gamePath = tmp;
                gi.path = P.gamePath.c_str();
            }
        }
        if (!P.gameData.empty()) {
            gi.data = P.gameData.data();
            gi.size = P.gameData.size();
        }
    }
    if (!retro_load_game(&gi)) return "The emulator couldn't load this game";
    return "";
}

// --- Riftplay ------------------------------------------------------------------------------------
// The host's emulator settings go with its game, so both run the same way.
static std::string optionsText() {
    std::string t;
    for (auto& kv : P.options)
        if (kv.second.cur < kv.second.values.size()) t += kv.first + "=" + kv.second.values[kv.second.cur] + "\n";
    return t;
}
static void applyOptions(const std::string& t) {
    size_t at = 0;
    while (at < t.size()) {
        size_t nl = t.find('\n', at);
        std::string line = t.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? t.size() : nl + 1;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto it = P.options.find(line.substr(0, eq));
        if (it == P.options.end()) continue;
        auto& v = it->second.values;
        auto f = std::find(v.begin(), v.end(), line.substr(eq + 1));
        if (f != v.end() && (size_t)(f - v.begin()) != it->second.cur) {
            it->second.cur = (size_t)(f - v.begin());
            P.optionsChanged = true;  // for this game only: nothing is saved
        }
    }
}

// Which emulator build this is, for Riftplay: both players need the very same one. Comet's own
// builds know their core's commit (the Switch from its build, a PC from the .source.txt the Store
// puts next to the core); any other core gives its name and version.
static std::string coreBuild(const std::string& corePath) {
#ifdef COMET_PC
    std::string p = SD(corePath.c_str());
    size_t dot = p.find_last_of('.');
    std::vector<uint8_t> txt;
    if (dot != std::string::npos && readFile(p.substr(0, dot) + ".source.txt", txt)) {
        std::string t(txt.begin(), txt.end());
        size_t sp = t.find(' ');
        if (sp != std::string::npos) {
            std::string repo = t.substr(0, sp), sha = t.substr(sp + 1);
            while (!sha.empty() && (sha.back() == '\n' || sha.back() == '\r' || sha.back() == ' ')) sha.pop_back();
            if (!repo.empty() && sha.size() >= 7) return repo + "@" + sha;
        }
    }
#else
    (void)corePath;
#ifdef COMET_CORE_SOURCE
    if (strcmp(COMET_CORE_SOURCE, "unknown") != 0) return COMET_CORE_SOURCE;
#endif
#endif
    return std::string(COMET_CORE) + " " + (P.sys.library_version ? P.sys.library_version : "");
}

// 3D systems: their emulators turn the game's code into the processor's own and lean on its
// decimals, and a Switch (ARM) and a PC (x86) don't do those exactly alike, so the two games drift
// apart. They play between two of the same kind only (Lumrift asks the same before inviting: keep
// its list, rift3D in main.cpp, the same as this one).
static bool sameDeviceOnly() {
    static const char* const CORES[] = {"pcsx_rearmed", "mupen64plus_next", "flycast", "ppsspp", "picodrive",
                                        "yabause", "melonds", "tyrquake"};
    for (const char* c : CORES)
        if (!strcmp(COMET_CORE, c)) return true;
    return false;
}
// The build, and for those systems the kind of device ("#switch" / "#pc").
static std::string coreIdentity(const std::string& corePath) {
#ifdef COMET_PC
    const char* kind = "#pc";
#else
    const char* kind = "#switch";
#endif
    return coreBuild(corePath) + (sameDeviceOnly() ? kind : "");
}

// A fingerprint of the game's memory, to check both Riftplay games are still the same.
static bool memoryHash(uint32_t& out) {
    size_t n = retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM);
    const uint8_t* d = (const uint8_t*)retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
    if (!n || !d) return false;
    out = (uint32_t)crc32(crc32(0L, Z_NULL, 0), d, (uInt)n);
    return true;
}

// While Riftplay waits (for the friend, the game, or their buttons): the screen with what it's
// waiting for, without running the game.
static void riftWaitScreen() {
    std::string w = riftplay::waitingFor();
    if (!w.empty() && strcmp(P.toast, w.c_str()) != 0) toast("%s", w.c_str());
    if (!w.empty()) P.toastUntil = SDL_GetTicks() + 1500;
    if (w.empty() && g_direct) {  // a moment's wait while the game draws itself: nothing to add
        SDL_Delay(1);
        return;
    }
    drawGame();
    drawToast();
    drawBanner();
    SDL_RenderPresent(P.ren);
}

#ifdef COMET_PC
static std::string coreBeside(const char* program) {
    std::string p = program;
    const size_t slash = p.find_last_of("/\\"), dot = p.rfind('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) p.resize(dot);
#ifdef _WIN32
    p += "_libretro.dll";
#else
    p += "_libretro.so";
#endif
    return exists(p) ? p : "";
}
#endif

int main(int argc, char** argv) {
    std::string game, ret = DEFAULT_RETURN, corePath, riftUrl, riftName;
    bool resume = false, riftHost = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--return" && i + 1 < argc) ret = argv[++i];
        else if (a == "--resume") resume = true;  // Lumrift's Continue: start from the resume point
        else if (a == "--tv" && i + 1 < argc) {  // a Retro TV channel, shown this many seconds
            TV.on = true;
            TV.seconds = std::clamp(atoi(argv[++i]), 15, 600);
        }
        else if (a == "--riftplay" && i + 1 < argc) riftUrl = argv[++i];  // a game with a friend (riftplay.h)
        else if (a == "--riftplay-host") riftHost = true;
        else if (a == "--saves-from" && i + 1 < argc) g_engineDir = SD(argv[++i]);
        else if (a == "--riftplay-name" && i + 1 < argc) riftName = argv[++i];
        else if ((a == "-L" || a == "--core") && i + 1 < argc) corePath = argv[++i];  // PC: the core file
        else if (game.empty()) game = a;
    }
#ifdef COMET_PC
    if (corePath.empty() && argc > 0) {  // a program called <core> with <core>_libretro next to it: built into Lumrift
        corePath = coreBeside(argv[0]);
        if (!corePath.empty()) { g_builtIn = true; g_engineDir = SD("sdmc:/config/lumrift"); }
    }
    std::string coreErr;
    bool coreOk = !corePath.empty() && coreLoad(corePath, coreErr);
    if (corePath.empty()) coreErr = "No emulator core was given. Start games from Lumrift.";
#endif

#ifndef COMET_PC
    if (argc > 0 && strstr(argv[0], "/lumrift/cores/")) { g_builtIn = true; g_engineDir = "sdmc:/config/lumrift"; }
#endif
    plInitialize(PlServiceType_User);
    padConfigureInput(4, HidNpadStyleSet_NpadStandard);
    padInitialize(&P.pads[0], HidNpadIdType_No1, HidNpadIdType_Handheld);  // player 1 also gets handheld mode
    padInitialize(&P.pads[1], HidNpadIdType_No2);
    padInitialize(&P.pads[2], HidNpadIdType_No3);
    padInitialize(&P.pads[3], HidNpadIdType_No4);
    appletSetFocusHandlingMode(AppletFocusHandlingMode_NoSuspend);

    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO);
    TTF_Init();
#ifdef COMET_PC
    // Full screen at the desktop's size; Comet still lays everything out at 1280x720. OpenGL
    // draws it, so GPU cores can render into the same window.
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
    int testW = W, testH = H;  // testing: COMET_WINDOWED=720x1440 is a phone held upright
    if (const char* z = getenv("COMET_WINDOWED")) if (sscanf(z, "%dx%d", &testW, &testH) != 2) testW = W, testH = H;
    P.win = SDL_CreateWindow("Lumrift Comet", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, testW, testH,
                             getenv("COMET_WINDOWED") ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
    P.ren = SDL_CreateRenderer(P.win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!P.ren) P.ren = SDL_CreateRenderer(P.win, -1, 0);
    SDL_RenderSetLogicalSize(P.ren, W, H);
    SDL_ShowCursor(SDL_DISABLE);
#else
    P.win = SDL_CreateWindow("Lumrift Comet", 0, 0, W, H, SDL_WINDOW_FULLSCREEN);
    P.ren = SDL_CreateRenderer(P.win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
#endif
    openFonts();
    orient();
    touch::init();

    {
        std::string own = SD("sdmc:/config/lumrift-comet/system");
        P.systemDir = exists(own) ? own : SD("sdmc:/retroarch/system");
        if (!exists(P.systemDir) && exists(SD("sdmc:/retroarch/cores/system"))) P.systemDir = SD("sdmc:/retroarch/cores/system");  // where RetroArch puts it on the Switch
#ifdef COMET_PC
        if (!exists(own)) {  // on a PC: Comet's own BIOS folder, made on first run
            mkdirs(own);
            P.systemDir = own;
        }
#endif
    }
    P.saveDir = std::string(ROOT) + "/saves/" + COMET_CORE;
    if (g_builtIn) { P.systemDir = g_engineDir + "/system"; P.saveDir = g_engineDir + "/saves/" + COMET_CORE; mkdirs(P.systemDir); mkdirs(g_engineDir + "/cheats/" + COMET_CORE); }
#ifdef COMET_PC
    if (coreOk)
#endif
    {
        mkdirs(P.saveDir);
        if (!g_engineDir.empty()) {
            mkdirs(g_engineDir + "/saves/" + COMET_CORE);
            mkdirs(g_engineDir + "/states/" + COMET_CORE);
        }
    }
    remove((std::string(ROOT) + "/session.txt").c_str());  // the last game's, if Lumrift didn't take it
    g_log = fopen((std::string(ROOT) + "/last-run.log").c_str(), "w");
    {
        u64 total = 0, used = 0;
        svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
        svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
        AppletType at = appletGetAppletType();
        logLine("Lumrift Comet %s (%s)", COMET_VERSION, COMET_CORE);
        logLine("game: %s", game.c_str());
        logLine("mode: %s, memory %llu MB (%llu MB used)",
                at == AppletType_Application || at == AppletType_SystemApplication ? "full (title takeover)" : "applet (album, limited memory)",
                (unsigned long long)(total >> 20), (unsigned long long)(used >> 20));
    }
    P.gameBase = baseName(game);
    logLine("BIOS folder: %s", P.systemDir.c_str());
    P.gamePath = game;
#ifdef COMET_PC
    if (!coreOk) {
        logLine("core: %s", coreErr.c_str());
        errorScreen(coreErr);
        if (g_log) fclose(g_log);
        TTF_Quit();
        SDL_Quit();
        return 1;
    }
    logLine("core file: %s", corePath.c_str());
#endif

    if (g_builtIn) loadOverrides(g_engineDir + "/core-options/" + COMET_CORE + ".ini");
    loadOverrides(std::string(ROOT) + "/options/" + COMET_CORE + ".opt");
#ifdef COMET_PC
    g_pcLog = [](const char* l) { logLine("%s", l); };
    logLine("setting up the core");
#endif
    retro_set_environment(envCb);
    retro_set_video_refresh(videoCb);
    retro_set_audio_sample(audioSampleCb);
    retro_set_audio_sample_batch(audioBatchCb);
    retro_set_input_poll(inputPollCb);
    retro_set_input_state(inputStateCb);
    logLine("core set up");
    retro_get_system_info(&P.sys);
    const int brought = game.empty() ? 0 : retroarch::bringSaves(game);
    logLine("calling retro_init");
    retro_init();
    logLine("retro_init done");

    logLine("core: %s %s, needs full path: %d, extensions: %s", P.sys.library_name ? P.sys.library_name : "?",
            P.sys.library_version ? P.sys.library_version : "", P.sys.need_fullpath ? 1 : 0,
            P.sys.valid_extensions ? P.sys.valid_extensions : "");
    logLine("loading the game");
    std::string err = game.empty() ? "No game was given. Start games from Lumrift." : loadGame(game);
    logLine("load result: %s", err.empty() ? "ok" : err.c_str());
    if (!err.empty()) {
        errorScreen(err);
        retro_deinit();
    } else {
        retro_get_system_av_info(&P.av);
        P.aspect = P.av.geometry.aspect_ratio > 0 ? P.av.geometry.aspect_ratio
                                                  : (float)P.av.geometry.base_width / P.av.geometry.base_height;
        for (unsigned port = 0; port < 4; port++) {
            retro_set_controller_port_device(port, P.padDevice[port]);
            if (P.padDevice[port] != RETRO_DEVICE_JOYPAD) logLine("port %u: controller type %u (with sticks)", port + 1, P.padDevice[port]);
        }
        if (HW.on) {
            std::string hwErr;
            if (!hwStart(hwErr)) {
                logLine("hardware rendering failed: %s", hwErr.c_str());
                errorScreen(hwErr.empty() ? "Couldn't start the graphics for this emulator" : hwErr);
                P.running = false;
            }
        }
#ifdef COMET_PC
        setupPacing();
#endif
        P.sampleRate = P.av.timing.sample_rate > 0 ? P.av.timing.sample_rate : 48000;
        SDL_AudioSpec want{}, have{};
        want.freq = (int)(P.sampleRate + 0.5);
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 1024;
        P.audio = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);  // SDL converts to the Switch's rate
        // If anything ever goes badly wrong, stop the sound thread before leaving: left running, it
        // went on into freed code and turned a clean exit back to Lumrift into a Switch crash.
        // Memory running out mid-game: give back the rewind history first (often ~48 MB) and turn
        // rewind off for this game, instead of crashing. Only if there's nothing left to give does
        // it become a fatal error (handled just below).
        std::set_new_handler([] {
            if (!RW.ring.empty() || !RW.raw.empty()) {
                std::vector<std::vector<uint8_t>>().swap(RW.ring);
                std::vector<uint8_t>().swap(RW.raw);
                RW.bytes = RW.head = RW.count = 0;
                RW.off = true;
                logLine("memory ran low: rewind turned off for this game");
                return;  // the allocation is tried again
            }
            std::set_new_handler(nullptr);
        });
        std::set_terminate([] {
            logLine("fatal error: closing");
            if (P.audio) { SDL_PauseAudioDevice(P.audio, 1); SDL_CloseAudioDevice(P.audio); P.audio = 0; }
            abort();
        });
        if (P.audio) SDL_PauseAudioDevice(P.audio, 0);
        loadSram();
        if (brought) toast("Your RetroArch save is here too");
        loadGameSettings();
        if (G.gun && GUN.device) retro_set_controller_port_device(GUN.port, GUN.device);  // this game's light gun
        if (GUN.device) logLine("light gun available: %s (port %u)%s", GUN.name.c_str(), GUN.port + 1, G.gun ? ", plugged in" : "");
        remapLoad();
        loadCheats();
        if (TV.on) {
            resume = false;  // a channel always starts the game fresh
            tvLoad();
            remove(tvResultPath().c_str());
            TV.start = SDL_GetTicks();
        } else {
            toast(TXT_MENU_HINT);
        }
        // The resume point (made here or on another device, Cloud saves bring it over) is loaded
        // once the game has run a few frames: some emulators (N64) can't take a state before.
        bool resumePending = resume && exists(statePath(-1));
#ifndef COMET_PC
        psmInitialize();
        bool wasFocused = true;
#endif
        if (!TV.on) ra::start(P.gamePath, g_gameExt, P.gameData.data(), P.gameData.size());
        logLine("achievements: %s", ra::signedIn() ? "signing in" : "off (not signed in)");

        bool rift = false;
        if (!riftUrl.empty()) {
            g_riftAsked = true;
            std::string rerr;
            rift = riftplay::start(riftUrl, riftHost, riftName, coreIdentity(corePath), rerr);
            if (!rift) toast("%s", rerr.c_str());
            resumePending = false;  // Riftplay starts from the host's game as it is
            logLine("riftplay: %s (%s)", rift ? "started" : rerr.c_str(), riftHost ? "host" : "friend");
        }

        Uint32 lastSave = SDL_GetTicks();
        while (P.running && appletMainLoop()) {
            for (int i = 0; i < 4; i++) {
                padUpdate(&P.pads[i]);
                P.held[i] = padGetButtons(&P.pads[i]);
                P.sticks[i][0] = padGetStickPos(&P.pads[i], 0);
                P.sticks[i][1] = padGetStickPos(&P.pads[i], 1);
            }
            // Player 1 is whichever controller is actually in use: when the Switch has put the
            // Pro Controller (or a pair of Joy-Cons) in a later slot, its input still reaches the game.
            if (!padIsConnected(&P.pads[0])) {
                for (int i = 1; i < 4; i++)
                    if (padIsConnected(&P.pads[i])) {
                        P.held[0] = P.held[i];
                        P.sticks[0][0] = P.sticks[i][0];
                        P.sticks[0][1] = P.sticks[i][1];
                        P.held[i] = 0;
                        P.sticks[i][0] = P.sticks[i][1] = HidAnalogStickState{};
                        break;
                    }
            }
            if (phonepad::running())
                for (int i = 1; i < 4; i++) P.held[i] |= phonepad::held(i);  // phones are players 2-4
            orient();
            const bool touchMenu = touch::play(P.held[0], P.sticks[0]);
            if (TV.on && !tvInput()) break;
            aimUpdate();
            uint64_t combo = HidNpadButton_Plus | HidNpadButton_Minus;
            if ((P.held[0] & combo) == combo || (touchMenu && !tvWatching())) {
                rumbleApply(true);
                PERF.skip = true;
                const MenuResult chose = pauseMenu();
                g_covered = 0;  // the game goes back to the middle
                if (chose == MENU_QUIT) break;
                touch::lift();
                continue;
            }
            g_netFrame = false;
            if (rift) {
                std::string m = riftplay::takeMessage();
                if (!m.empty()) {
                    toast("%s", m.c_str());
                    logLine("riftplay: %s", m.c_str());
                }
                if (!riftplay::active()) {
                    rift = false;  // ended: this player goes on alone, told why
                    for (std::string why; !(why = riftplay::takeMessage()).empty();) {
                        toast("%s", why.c_str());
                        logLine("riftplay: %s", why.c_str());
                    }
                    if (g_netGuest) toast("Playing on your own. It's your friend's game, so nothing in it is saved");
                } else if (!riftplay::playing()) {
                    if (g_frame >= 3) {  // the first frames run as usual: some emulators can't save a state before
                        riftplay::ready();
                        if (riftplay::stateWanted()) {
                            size_t n = retro_serialize_size();
                            coreContext();
                            bool ok = n && stateBuffer(n) && retro_serialize(g_stateBuf.data(), n);
                            menuContext();
                            if (ok) riftplay::sendState(g_stateBuf.data(), n, optionsText());
                            logLine("riftplay: game sent (%u KB)", (unsigned)(n >> 10));
                        }
                        if (size_t n = riftplay::stateArrived()) {
                            std::string opts;
                            if (stateBuffer(n) && riftplay::takeState(g_stateBuf.data(), n, opts)) {
                                applyOptions(opts);
                                if (P.optionsChanged) runCore();  // the emulator takes the host's settings on a frame
                                P.audioBuf.clear();
                                coreContext();
                                bool ok = retro_unserialize(g_stateBuf.data(), n);
                                menuContext();
                                logLine("riftplay: host's game %s", ok ? "loaded" : "couldn't be loaded");
                                if (ok) {
                                    g_netGuest = true;
                                    RW.reset();
                                    ra::reset();
                                    riftplay::stateLoaded();
                                } else {
                                    riftplay::stop();
                                    rift = false;
                                    toast("Riftplay: couldn't load the game. Check that you both have the same game");
                                }
                            }
                        }
                        if (rift) {
                            riftWaitScreen();
                            continue;
                        }
                    }
                } else {
                    if (!riftplay::frame(padOf(0), g_net[0], g_net[1])) {
                        riftWaitScreen();
                        continue;
                    }
                    g_netFrame = g_riftPlayed = true;
                }
            }
            g_frame++;
            g_direct = HW.on && HW.directOk && G.fast3d && !overlayWanted() && !tvTuning();
            // No rewinding or fast-forward with a friend (both games have to stay the same), or with a
            // light gun (those buttons shoot).
            bool rewinding = !g_netFrame && G.hotkeys && !gunOn() && (P.held[0] & HidNpadButton_ZL);
            bool fast = !g_netFrame && G.hotkeys && !gunOn() && (P.held[0] & HidNpadButton_ZR) && !rewinding;
            if (rewinding) {
                // Step back and show that moment (no sound while rewinding).
                if (RW.step()) {
                    runCore();
                    P.audioBuf.clear();
                    if (P.audio) { SDL_ClearQueuedAudio(P.audio); audioReset(); }
                }
            } else {
                const bool tuning = tvTuning();
                int runs = tuning ? 8 : fast ? 3 : 1;  // Retro TV tuning in: past the logos, quietly
                for (int r = 0; r < runs; r++) {
                    runCore();
                    if (g_netFrame && riftplay::hashDue()) {  // both games still the same?
                        uint32_t h;
                        if (memoryHash(h)) riftplay::frameHash(riftplay::lastFrame(), h);
                    }
                    ra::frame();
                    if (G.hotkeys && !g_netFrame) RW.capture();  // no rewind history unless rewind is on
                    if (r < runs - 1) P.audioBuf.clear();  // fast-forward: keep one frame's sound
                }
                if (tuning) P.audioBuf.clear();
                if (!P.audioBuf.empty()) {
                    queueAudio(P.audioBuf.data(), P.audioBuf.size() / 2);
                    P.audioBuf.clear();
                }
                if (tvWatching() && !tuning && !TV.shown) {  // the picture appears: say which channel this is
                    TV.shown = SDL_GetTicks();
                    tvCaption();
                }
            }
            if (resumePending && g_frame >= 3) {
                resumePending = false;
                bool ok = loadState(-1);
                logLine("resume point: %s", ok ? "loaded" : "couldn't be loaded");
                toast(ok ? "Continued where you left off" : "Couldn't continue from the resume point: started the game fresh");
                RW.reset();
                ra::reset();
            }
            if (g_frame == 3) stateBuffer(retro_serialize_size());  // while there's memory to spare
            if (!resumePending && g_frame >= 3) g_safetyReady = true;
            batteryCheck();
            if (g_safetyReady && G.timeMachine && !tvWatching() && !rewinding && !g_netFrame && !g_netGuest) TMACHINE.tick();
            else TMACHINE.last = 0;
#ifndef COMET_PC
            bool focused = appletGetFocusState() == AppletFocusState_InFocus;
            if (wasFocused && !focused) safetySave("home");
            wasFocused = focused;
#endif
            rumbleApply();
            if (rewinding || fast || g_netFrame || rift || tvWatching()) PERF.skip = true;
            countFrame();
            if (tvTuning()) {
                drawTvStatic();
                SDL_RenderPresent(P.ren);
            } else if (g_direct) {
                hwPresentDirect();
            } else {
                drawGame();
                touch::draw();
                drawToast();
                drawBanner();
                drawCrosshair();
                drawFps();
                SDL_RenderPresent(P.ren);
                if (HW.on && HW.directOk && touch::shown()) touchgl::make();  // from the next frame, straight to the screen
            }
#ifdef COMET_PC
            paceFrame();
#endif
            static int frames = 0;
            if (++frames == 1 || frames == 60 || frames == 600) {
                logLine("frame %d shown (%dx%d)", frames, lastW, lastH);
                if (HW.on && getenv("COMET_DEBUG") && !HW.px.empty() && lastW && lastH) {  // testing: the frame's middle pixel
                    const uint8_t* m = &HW.px[((size_t)(lastH / 2) * lastW + lastW / 2) * 4];
                    logLine("middle pixel %02x%02x%02x", m[0], m[1], m[2]);
                }
            }
            if (!tvWatching() && SDL_GetTicks() - lastSave > 10000) {  // keep in-game saves safe even if the Switch is turned off
                saveSram();
                lastSave = SDL_GetTicks();
            }
        }
        logLine("quitting");
        TMACHINE.wait();
        riftplay::stop();  // tells the friend
        g_safetyReady = false;
#ifndef COMET_PC
        psmExit();
#endif
        rumbleApply(true);
        phonepad::stop();
        if (TV.on && TV.played) tvResult("play " + std::to_string((SDL_GetTicks() - TV.playFrom) / 1000));
        writeSession();
        if (!tvWatching()) {  // Retro TV: nothing saved from watching
            saveSram();
            logLine("saving the resume state");
            if (!g_netGuest && !keepOldResume() && saveState(-1)) writeResumeInfo();  // so Lumrift can offer "continue where you left off", on any device
        }
        ra::shutdown();
        // Sound off first: if a core fails while closing, SDL's sound thread isn't left running.
        if (P.audio) {
            SDL_CloseAudioDevice(P.audio);
            P.audio = 0;
        }
        coreContext();
        // RetroArch's order: unload the game and close the core while its graphics still exist,
        // then take them down (N64's GLideN64 crashed when its graphics went first).
        logLine("unloading the game");
        retro_unload_game();
        logLine("closing the core");
        retro_deinit();  // N64 closes the ROM here, which still uses its graphics
        logLine("closing the game's graphics");
        if (HW.on && HW.cb.context_destroy) HW.cb.context_destroy();
        menuContext();
    }

    if (P.audio) SDL_CloseAudioDevice(P.audio);
    if (P.tex) SDL_DestroyTexture(P.tex);
    if (P.headSmall && P.headSmall != P.headFont) TTF_CloseFont(P.headSmall);
    if (P.headFont && P.headFont != P.bigFont) TTF_CloseFont(P.headFont);
    if (P.small && P.small != P.font) TTF_CloseFont(P.small);
    if (P.ui && P.ui != P.font) TTF_CloseFont(P.ui);
    if (P.font) TTF_CloseFont(P.font);
    if (P.bigFont) TTF_CloseFont(P.bigFont);
    TTF_Quit();
    SDL_DestroyRenderer(P.ren);
    SDL_DestroyWindow(P.win);
    SDL_Quit();
    logLine("closed");  // Lumrift treats a log that got this far as a clean run
    plExit();

    // Go back to whatever launched us (Lumrift by default).
    if (envHasNextLoad() && exists(ret)) envSetNextLoad(ret.c_str(), ("\"" + ret + "\"").c_str());
    return 0;
}
