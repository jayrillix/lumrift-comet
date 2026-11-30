// Lumrift Comet: a small libretro player for Nintendo Switch homebrew.
//
// Each comet-<core>.nro is this player built together with one libretro core. Lumrift (or any
// launcher) starts it with a game path; Comet runs the game with its own pause menu and, when
// you quit, returns to the program that launched it.
//
//   comet-<core>.nro "<game path>" [--return "<nro to load on quit>"]
//
// Copyright (C) 2026 Jayrillix and the Lumrift Comet contributors.
// SPDX-License-Identifier: MIT

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <dirent.h>
#include <switch.h>
#include <sys/stat.h>
#include <zlib.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "libretro.h"

#ifndef COMET_CORE
#define COMET_CORE "core"
#endif
#ifndef COMET_VERSION
#define COMET_VERSION "dev"
#endif

static const int W = 1280, H = 720;
static const char* DEFAULT_RETURN = "sdmc:/switch/lumrift/lumrift.nro";
static const char* ROOT = "sdmc:/config/lumrift-comet";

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

static std::string baseName(const std::string& p) {
    size_t s = p.find_last_of('/');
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
                const uint8_t* cd = &zip[le32(&zip[i + 16])];
                csize = le32(cd + 20);
                usize = le32(cd + 24);
                break;
            }
    }
    size_t off = 30 + nl + xl;
    if (off + csize > zip.size()) return false;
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
    std::map<std::string, Option> options;
    std::map<std::string, std::string> overrides;
    std::vector<std::string> optionOrder;
    bool optionsChanged = false;
    std::string systemDir, saveDir, gameBase, gamePath;
    TTF_Font* font = nullptr;
    TTF_Font* bigFont = nullptr;
    retro_system_info sys{};
    retro_system_av_info av{};
    std::vector<uint8_t> gameData;
    bool running = true;
    char toast[160] = "";
    Uint32 toastUntil = 0;
} P;

static void toast(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(P.toast, sizeof P.toast, fmt, ap);
    va_end(ap);
    P.toastUntil = SDL_GetTicks() + 2500;
}

static void logCb(enum retro_log_level level, const char* fmt, ...) {
    (void)level;
#ifdef COMET_DEBUG
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
#else
    (void)fmt;
#endif
}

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
    SDL_SetTextureScaleMode(P.tex, SDL_ScaleModeLinear);
}

static int lastW = 0, lastH = 0;

static void videoCb(const void* data, unsigned w, unsigned h, size_t pitch) {
    if (!data || data == RETRO_HW_FRAME_BUFFER_VALID) return;  // duplicate frame: keep the last one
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

static void queueAudio(const int16_t* d, size_t frames) {
    if (!P.audio) return;
    // Keep latency bounded: if more than ~120 ms is waiting, drop this batch.
    Uint32 queued = SDL_GetQueuedAudioSize(P.audio);
    if (queued > (Uint32)(P.sampleRate * 4 * 0.12)) return;
    SDL_QueueAudio(P.audio, d, (Uint32)(frames * 4));
}

static void audioSampleCb(int16_t l, int16_t r) {
    P.audioBuf.push_back(l);
    P.audioBuf.push_back(r);
}

static size_t audioBatchCb(const int16_t* d, size_t frames) {
    queueAudio(d, frames);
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

static int16_t inputStateCb(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port > 3) return 0;
    uint64_t h = P.held[port];
    device &= RETRO_DEVICE_MASK;
    if (device == RETRO_DEVICE_JOYPAD) {
        if (id == RETRO_DEVICE_ID_JOYPAD_MASK) {
            int16_t m = 0;
            for (auto& b : BUTTONS)
                if (h & b.nx) m |= (int16_t)(1 << b.id);
            return m;
        }
        for (auto& b : BUTTONS)
            if (b.id == id) return (h & b.nx) ? 1 : 0;
        return 0;
    }
    if (device == RETRO_DEVICE_ANALOG) {
        if (index == RETRO_DEVICE_INDEX_ANALOG_BUTTON) {
            for (auto& b : BUTTONS)
                if (b.id == id) return (h & b.nx) ? 0x7fff : 0;
            return 0;
        }
        const HidAnalogStickState& s = P.sticks[port][index == RETRO_DEVICE_INDEX_ANALOG_RIGHT ? 1 : 0];
        int v = id == RETRO_DEVICE_ID_ANALOG_X ? s.x : -s.y;  // libretro: +y is down
        return (int16_t)std::clamp(v, -0x7fff, 0x7fff);
    }
    return 0;
}

static void loadOverrides() {
    FILE* f = fopen((std::string(ROOT) + "/options/" + COMET_CORE + ".opt").c_str(), "r");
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

static bool envCb(unsigned cmd, void* data) {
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
        case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
        case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
        case RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO:
        case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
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
        default:
            return false;  // includes hardware rendering, which this build doesn't offer yet
    }
}

// --- saves -----------------------------------------------------------------------------------
static std::string sramPath() { return P.saveDir + "/" + P.gameBase + ".srm"; }
// Slot 0 is ".state", others ".state1".."state9"; slot -1 is the automatic one saved on quit.
static std::string statePath(int slot) {
    return P.saveDir + "/" + P.gameBase + (slot < 0 ? ".auto" : ".state" + (slot ? std::to_string(slot) : ""));
}

static void loadSram() {
    size_t n = retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    void* p = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    std::vector<uint8_t> d;
    if (n && p && readFile(sramPath(), d)) memcpy(p, d.data(), std::min(n, d.size()));
}

static void saveSram() {
    size_t n = retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    void* p = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    if (!n || !p) return;
    std::vector<uint8_t> old;  // don't rewrite an unchanged save (kinder to the SD card)
    if (readFile(sramPath(), old) && old.size() == n && !memcmp(old.data(), p, n)) return;
    writeFile(sramPath(), p, n);
}

static bool saveState(int slot) {
    size_t n = retro_serialize_size();
    if (!n) return false;
    std::vector<uint8_t> d(n);
    return retro_serialize(d.data(), n) && writeFile(statePath(slot), d.data(), n);
}

static bool loadState(int slot) {
    std::vector<uint8_t> d;
    return readFile(statePath(slot), d) && retro_unserialize(d.data(), d.size());
}

// Lumrift's colors (the same as lumrift.com).
static const SDL_Color C_TEXT{244, 238, 255, 255}, C_DIM{169, 156, 196, 255}, C_ACCENT{204, 119, 255, 255},
    C_PANEL{30, 20, 60, 238}, C_HILITE{150, 90, 220, 235};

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

static void drawGame() {
    SDL_SetRenderDrawColor(P.ren, 0, 0, 0, 255);
    SDL_RenderClear(P.ren);
    if (!P.tex || !lastW) return;
    int dh = H, dw = (int)(H * P.aspect + 0.5f);
    if (dw > W) { dw = W; dh = (int)(W / P.aspect + 0.5f); }
    SDL_Rect src{0, 0, lastW, lastH}, dst{(W - dw) / 2, (H - dh) / 2, dw, dh};
    SDL_RenderCopy(P.ren, P.tex, &src, &dst);
}

static void drawToast() {
    if (!P.toast[0] || SDL_GetTicks() > P.toastUntil) return;
    int w = 0, h = 0;
    TTF_SizeUTF8(P.font, P.toast, &w, &h);
    fill(W / 2 - w / 2 - 20, H - 90, w + 40, h + 16, C_PANEL);
    fill(W / 2 - w / 2 - 20, H - 90, w + 40, 3, C_ACCENT);
    text(P.font, P.toast, W / 2, H - 82, {255, 255, 255, 255}, true);
}

// --- pause menu ------------------------------------------------------------------------------
enum MenuResult { MENU_RESUME, MENU_QUIT };

static uint64_t readButtons(uint64_t* downOut) {
    padUpdate(&P.pads[0]);
    if (downOut) *downOut = padGetButtonsDown(&P.pads[0]);
    return padGetButtons(&P.pads[0]);
}

// Lumrift's look: deep purple panel with an accent line on top, the game and emulator names,
// a purple highlight, values on the right and the button hints underneath.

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

static MenuResult pauseMenu() {
    if (P.audio) SDL_PauseAudioDevice(P.audio, 1);
    static int slot = 0;
    int sel = 0;
    MenuResult result = MENU_RESUME;
    bool open = true;
    enum { M_RESUME, M_SAVE, M_LOAD, M_SLOT, M_RESET, M_QUIT, M_COUNT };
    // Wait for the menu combo to be released so it doesn't act straight away.
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_Plus | HidNpadButton_Minus))) SDL_Delay(10);
    while (open && appletMainLoop()) {
        uint64_t down;
        readButtons(&down);
        if (down & HidNpadButton_AnyUp) sel = (sel + M_COUNT - 1) % M_COUNT;
        if (down & HidNpadButton_AnyDown) sel = (sel + 1) % M_COUNT;
        bool left = down & HidNpadButton_AnyLeft, right = down & HidNpadButton_AnyRight;
        if (sel == M_SLOT && (left || right)) slot = (slot + (right ? 1 : 9)) % 10;
        if (down & (HidNpadButton_B | HidNpadButton_Plus)) open = false;
        if (down & HidNpadButton_A) {
            switch (sel) {
                case M_RESUME: open = false; break;
                case M_SAVE:
                    toast(saveState(slot) ? "Saved to slot %d" : "Couldn't save to slot %d", slot);
                    open = false;
                    break;
                case M_LOAD:
                    toast(loadState(slot) ? "Loaded slot %d" : "Nothing saved in slot %d", slot);
                    open = false;
                    break;
                case M_SLOT: slot = (slot + 1) % 10; break;
                case M_RESET:
                    retro_reset();
                    toast("Game reset");
                    open = false;
                    break;
                case M_QUIT:
                    result = MENU_QUIT;
                    open = false;
                    break;
            }
        }

        drawGame();
        fill(0, 0, W, H, {8, 4, 20, 110});
        const int px = 150, pw = 980, rowH = 62, top = 70;
        int ph = 150 + M_COUNT * rowH + 20;
        int py = (H - ph) / 2 - 20;
        fill(px, py, pw, ph, C_PANEL);
        fill(px, py, pw, 5, C_ACCENT);
        textClipped(P.bigFont, P.gameBase, px + 44, py + 28, pw - 88, C_TEXT);
        text(P.font, P.sys.library_name ? P.sys.library_name : COMET_CORE, px + 46, py + 82, C_DIM);
        const char* labels[M_COUNT] = {"Resume", "Save state", "Load state", "State slot", "Reset game", "Quit to Lumrift"};
        for (int i = 0; i < M_COUNT; i++) {
            int y = py + 132 + i * rowH;
            if (i == sel) fill(px + 30, y - 6, pw - 60, rowH - 8, C_HILITE);
            text(P.font, labels[i], px + 48, y + 2, C_TEXT);
            if (i == M_SLOT) textRight(P.font, (i == sel ? "\xe2\x86\x90 " : "") + std::to_string(slot) + (i == sel ? " \xe2\x86\x92" : ""), px + pw - 50, y + 2, C_TEXT);
        }
        (void)top;
        text(P.font, "B  Resume       A  Select", W / 2, py + ph + 18, C_TEXT, true);
        drawToast();
        SDL_RenderPresent(P.ren);
    }
    while (appletMainLoop() && (readButtons(nullptr) & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Plus)))
        SDL_Delay(10);
    if (P.audio) {
        SDL_ClearQueuedAudio(P.audio);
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
        text(P.bigFont, "Lumrift Comet couldn't start this game", W / 2, 260, {255, 255, 255, 255}, true);
        text(P.font, msg, W / 2, 330, {200, 205, 230, 255}, true);
        text(P.font, "Press A to go back", W / 2, 420, C_ACCENT, true);
        SDL_RenderPresent(P.ren);
    }
}

// --- startup ---------------------------------------------------------------------------------
// Lumrift's typeface (Space Grotesk, SIL Open Font License) when Lumrift is installed; otherwise
// the Switch's own font.
static bool openFonts() {
    const char* reg = "sdmc:/config/lumrift/fonts/SpaceGrotesk-Regular.ttf";
    const char* bold = "sdmc:/config/lumrift/fonts/SpaceGrotesk-Bold.ttf";
    if (exists(reg)) P.font = TTF_OpenFont(reg, 30);
    if (exists(bold)) P.bigFont = TTF_OpenFont(bold, 42);
    else if (exists(reg) && (P.bigFont = TTF_OpenFont(reg, 42))) TTF_SetFontStyle(P.bigFont, TTF_STYLE_BOLD);
    PlFontData f;
    bool sys = R_SUCCEEDED(plGetSharedFontByType(&f, PlSharedFontType_Standard));
    if (!P.font && sys) P.font = TTF_OpenFontRW(SDL_RWFromConstMem(f.address, f.size), 1, 30);
    if (!P.bigFont && sys && (P.bigFont = TTF_OpenFontRW(SDL_RWFromConstMem(f.address, f.size), 1, 42)))
        TTF_SetFontStyle(P.bigFont, TTF_STYLE_BOLD);
    return P.font && P.bigFont;
}

static std::string loadGame(const std::string& path) {
    retro_game_info gi{};
    gi.path = path.c_str();
    std::string ext = extOf(path);
    std::string valid = P.sys.valid_extensions ? P.sys.valid_extensions : "";
    bool coreTakesZip = ("|" + valid + "|").find("|zip|") != std::string::npos;
    if (!P.sys.need_fullpath || (ext == "zip" && !coreTakesZip)) {
        if (!readFile(path, P.gameData)) return "Can't read " + path;
        if (ext == "zip" && !coreTakesZip) {
            std::vector<uint8_t> inner;
            std::string name;
            if (!unzipFirst(P.gameData, inner, name)) return "Can't open the zip file";
            P.gameData.swap(inner);
            if (P.sys.need_fullpath) {  // the core wants a real file: unpack next to our data
                std::string tmp = std::string(ROOT) + "/tmp/" + name.substr(name.find_last_of('/') + 1);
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

int main(int argc, char** argv) {
    std::string game, ret = DEFAULT_RETURN;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--return" && i + 1 < argc) ret = argv[++i];
        else if (game.empty()) game = a;
    }

    plInitialize(PlServiceType_User);
    padConfigureInput(4, HidNpadStyleSet_NpadStandard);
    padInitialize(&P.pads[0], HidNpadIdType_No1, HidNpadIdType_Handheld);  // player 1 also gets handheld mode
    padInitialize(&P.pads[1], HidNpadIdType_No2);
    padInitialize(&P.pads[2], HidNpadIdType_No3);
    padInitialize(&P.pads[3], HidNpadIdType_No4);
    appletSetFocusHandlingMode(AppletFocusHandlingMode_NoSuspend);

    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO);
    TTF_Init();
    P.win = SDL_CreateWindow("Lumrift Comet", 0, 0, W, H, SDL_WINDOW_FULLSCREEN);
    P.ren = SDL_CreateRenderer(P.win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    openFonts();

    P.systemDir = exists("sdmc:/config/lumrift-comet/system") ? "sdmc:/config/lumrift-comet/system" : "sdmc:/retroarch/system";
    P.saveDir = std::string(ROOT) + "/saves/" + COMET_CORE;
    mkdirs(P.saveDir);
    P.gameBase = baseName(game);
    P.gamePath = game;

    loadOverrides();
    retro_set_environment(envCb);
    retro_set_video_refresh(videoCb);
    retro_set_audio_sample(audioSampleCb);
    retro_set_audio_sample_batch(audioBatchCb);
    retro_set_input_poll(inputPollCb);
    retro_set_input_state(inputStateCb);
    retro_get_system_info(&P.sys);
    retro_init();

    std::string err = game.empty() ? "No game was given. Start games from Lumrift." : loadGame(game);
    if (!err.empty()) {
        errorScreen(err);
        retro_deinit();
    } else {
        retro_get_system_av_info(&P.av);
        P.aspect = P.av.geometry.aspect_ratio > 0 ? P.av.geometry.aspect_ratio
                                                  : (float)P.av.geometry.base_width / P.av.geometry.base_height;
        for (unsigned port = 0; port < 4; port++) retro_set_controller_port_device(port, RETRO_DEVICE_JOYPAD);
        P.sampleRate = P.av.timing.sample_rate > 0 ? P.av.timing.sample_rate : 48000;
        SDL_AudioSpec want{}, have{};
        want.freq = (int)(P.sampleRate + 0.5);
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 1024;
        P.audio = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);  // SDL converts to the Switch's rate
        if (P.audio) SDL_PauseAudioDevice(P.audio, 0);
        loadSram();
        toast("Press + and \xe2\x88\x92 together for the menu");

        Uint32 lastSave = SDL_GetTicks();
        while (P.running && appletMainLoop()) {
            for (int i = 0; i < 4; i++) {
                padUpdate(&P.pads[i]);
                P.held[i] = padGetButtons(&P.pads[i]);
                P.sticks[i][0] = padGetStickPos(&P.pads[i], 0);
                P.sticks[i][1] = padGetStickPos(&P.pads[i], 1);
            }
            uint64_t combo = HidNpadButton_Plus | HidNpadButton_Minus;
            if ((P.held[0] & combo) == combo) {
                if (pauseMenu() == MENU_QUIT) break;
                continue;
            }
            retro_run();
            if (!P.audioBuf.empty()) {
                queueAudio(P.audioBuf.data(), P.audioBuf.size() / 2);
                P.audioBuf.clear();
            }
            drawGame();
            drawToast();
            SDL_RenderPresent(P.ren);
            if (SDL_GetTicks() - lastSave > 10000) {  // keep in-game saves safe even if the Switch is turned off
                saveSram();
                lastSave = SDL_GetTicks();
            }
        }
        saveSram();
        saveState(-1);  // so a launcher can offer "continue where you left off"
        retro_unload_game();
        retro_deinit();
    }

    if (P.audio) SDL_CloseAudioDevice(P.audio);
    if (P.tex) SDL_DestroyTexture(P.tex);
    if (P.font) TTF_CloseFont(P.font);
    if (P.bigFont) TTF_CloseFont(P.bigFont);
    TTF_Quit();
    SDL_DestroyRenderer(P.ren);
    SDL_DestroyWindow(P.win);
    SDL_Quit();
    plExit();

    // Go back to whatever launched us (Lumrift by default).
    if (envHasNextLoad() && exists(ret)) envSetNextLoad(ret.c_str(), ("\"" + ret + "\"").c_str());
    return 0;
}
