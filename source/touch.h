// Touch controls: see-through buttons over the game, and tapping in the menus. For the Switch's own screen, tablets and
// touch-screen PCs, and later phones. Part of comet.cpp (included once, after the drawing helpers).
//
// The first touch only shows the buttons, so brushing the screen never presses anything. Pressing a real button hides
// them again. Only buttons the emulator says it uses are there, in the player's own layout (Controls in the pause menu).
// SPDX-License-Identifier: MIT
#pragma once

namespace touch {

struct Finger { long long id; float x, y; };  // in Comet's own layout (W by H)

static std::vector<Finger> read() {
    std::vector<Finger> out;
#ifdef COMET_PC
    int ww = 0, wh = 0;
    SDL_GetWindowSize(P.win, &ww, &wh);
    if (ww <= 0 || wh <= 0) return out;
    const float k = std::min(ww / (float)W, wh / (float)H), ox = (ww - W * k) / 2, oy = (wh - H * k) / 2;
    for (int d = 0; d < SDL_GetNumTouchDevices(); d++) {
        const SDL_TouchID dev = SDL_GetTouchDevice(d);
        if (SDL_GetTouchDeviceType(dev) != SDL_TOUCH_DEVICE_DIRECT) continue;  // not a laptop's touchpad
        for (int i = 0; i < SDL_GetNumTouchFingers(dev); i++)
            if (const SDL_Finger* f = SDL_GetTouchFinger(dev, i)) out.push_back({(long long)f->id, (f->x * ww - ox) / k, (f->y * wh - oy) / k});
    }
#else
    HidTouchScreenState st = {};
    if (hidGetTouchScreenStates(&st, 1))
        for (int i = 0; i < st.count && i < 10; i++) out.push_back({(long long)st.touches[i].finger_id, (float)st.touches[i].x, (float)st.touches[i].y});
#endif
    return out;
}

static void load();
static void init() {
    load();
#ifndef COMET_PC
    hidInitializeTouchScreen();
#endif
}
static bool possible() {  // is there a screen to touch?
#ifdef COMET_PC
    for (int d = 0; d < SDL_GetNumTouchDevices(); d++)
        if (SDL_GetTouchDeviceType(SDL_GetTouchDevice(d)) == SDL_TOUCH_DEVICE_DIRECT) return true;
    return false;
#else
    return true;
#endif
}

// --- the buttons over the game ---------------------------------------------------------------
enum Zone { NONE, PAD, STICK, STICK2, KEYS };
struct Button { uint64_t nx; const char* label; float x, y, w, h; };  // the middle, and how big
struct Round { bool on = false; float x = 0, y = 0, r = 0; };         // the D-pad and sticks

static const uint64_t MENU = 1ull << 62;  // not a button of any controller: opens the pause menu
static std::vector<Button> g_buttons;
static Round g_pad, g_stick, g_stick2;
static std::map<long long, Zone> g_zone;  // what each finger went down on: a thumb may slide off the D-pad and still steer
static bool g_on = false, g_wait = false, g_was = false;  // showing; waiting for every finger to lift
static uint64_t g_pressed = 0;
static float g_sx[2] = {}, g_sy[2] = {};

// The same for every game: sdmc:/config/lumrift-comet/touch.ini
static struct { bool on = true; int size = 1, look = 1; } SET;
static const char* const SIZES[3] = {"Small", "Normal", "Large"};
static const char* const LOOKS[3] = {"Faint", "Normal", "Solid"};
static std::string path() { return std::string(ROOT) + "/touch.ini"; }
static void save() {
    char b[64];
    int n = snprintf(b, sizeof b, "on = %d\nsize = %d\nlook = %d\n", SET.on ? 1 : 0, SET.size, SET.look);
    writeFile(path(), b, n);
}
static void load() {
    FILE* f = fopen(path().c_str(), "r");
    if (!f) return;
    char k[32];
    int v;
    while (fscanf(f, " %31[^= ] = %d", k, &v) == 2) {
        if (!strcmp(k, "on")) SET.on = v != 0;
        else if (!strcmp(k, "size")) SET.size = std::clamp(v, 0, 2);
        else if (!strcmp(k, "look")) SET.look = std::clamp(v, 0, 2);
    }
    fclose(f);
}

static bool shown() { return g_on && SET.on; }
// Upright, the buttons have the bottom of the screen to themselves and are there from the start.
static int room() { return upright() && shown() ? (analogCore() ? 720 : 650) : 0; }
static void lift() { g_wait = true; g_zone.clear(); g_pressed = 0; }  // whatever is touching now doesn't count

static bool used(uint64_t nx) {
    bool named = false;
    for (const std::string& s : g_buttonNames) named |= !s.empty();
    for (int r = 0; r < 16; r++)
        if (RM.src[r] < NBUTTONS && (BUTTONS[RM.src[r]].nx & nx) && (!named || !g_buttonNames[r].empty())) return true;
    return false;
}

static void layout() {
    g_buttons.clear();
    const bool sticks = analogCore(), hot = G.hotkeys && !gunOn();
    // Everything grows or shrinks around the middle of the D-pad and of A and B, so thumbs stay where they were.
    const float k = std::min(SET.size == 0 ? 0.84f : SET.size == 2 ? 1.16f : 1.f, sticks ? 1.f : 2.f);
    // Upright: the same arrangement, moved to the bottom of the screen, with Select and Start in the middle.
    const bool tall = upright();
    const float top = tall ? H - (sticks ? 720.f : 650.f) - 12 : 0, mid = 196 + (tall ? top : 0);
    const float lx = 150, rx = W - 150.f, low = tall ? (sticks ? top + 492 : H - 340.f) : 492, up = low - 118 * k - 17 - 31 * k, down = std::min(low + 118 * k + 34 + 26 * k, H - 6 - 26 * k);
    g_pad = {true, lx, sticks ? mid : low, (sticks ? 80.f : 118.f) * k};
    g_stick = {sticks, lx, low, 112 * k};
    g_stick2 = {!strcmp(COMET_CORE, "mupen64plus_next") || !strcmp(COMET_CORE, "pcsx_rearmed"), rx, mid, 80 * k};
    auto add = [&](uint64_t nx, const char* label, float x, float y, float w, float h) { if (used(nx)) g_buttons.push_back({nx, label, x, y, w * k, h * k}); };
    if (used(HidNpadButton_X) || used(HidNpadButton_Y)) {
        add(HidNpadButton_A, "A", rx + 80 * k, low, 92, 92);
        add(HidNpadButton_B, "B", rx, low + 80 * k, 92, 92);
        add(HidNpadButton_X, "X", rx, low - 80 * k, 92, 92);
        add(HidNpadButton_Y, "Y", rx - 80 * k, low, 92, 92);
    } else {
        add(HidNpadButton_A, "A", rx + 66 * k, low - 26 * k, 116, 116);
        add(HidNpadButton_B, "B", rx - 66 * k, low + 26 * k, 116, 116);
    }
    const bool zl = !hot && used(HidNpadButton_ZL), zr = !hot && used(HidNpadButton_ZR);
    add(HidNpadButton_L, "L", zl ? lx - 62 * k : lx, up, zl ? 110 : 170, 62);
    add(HidNpadButton_R, "R", zr ? rx + 62 * k : rx, up, zr ? 110 : 170, 62);
    if (zl) add(HidNpadButton_ZL, "ZL", lx + 62 * k, up, 110, 62);
    if (zr) add(HidNpadButton_ZR, "ZR", rx - 62 * k, up, 110, 62);
    add(HidNpadButton_Minus, "Select", tall ? W / 2 - 78.f : lx, down, 130, 52);
    add(HidNpadButton_Plus, "Start", tall ? W / 2 + 78.f : rx, down, 130, 52);
    g_buttons.push_back({MENU, "Menu", 78, top + 52, 116, 56});
    if (hot) {
        g_buttons.push_back({HidNpadButton_ZL, "\xc2\xab", W - 190.f, top + 52, 84, 56});  // rewind
        g_buttons.push_back({HidNpadButton_ZR, "\xc2\xbb", W - 82.f, top + 52, 84, 56});   // fast-forward
    }
}

static bool within(const Round& r, const Finger& f, float more) { return r.on && hypotf(f.x - r.x, f.y - r.y) < r.r + more; }
static uint64_t keysAt(const Finger& f) {  // a thumb between two buttons presses both
    uint64_t m = 0;
    for (const Button& b : g_buttons)
        if (fabsf(f.x - b.x) < b.w / 2 + 12 && fabsf(f.y - b.y) < b.h / 2 + 12) {
            if (b.w != b.h || hypotf(f.x - b.x, f.y - b.y) < b.w / 2 + 12) m |= b.nx;
        }
    return m;
}

// Once a frame, with the real controller's buttons. Adds what's touched to player 1's; true: open the menu.
static bool play(uint64_t& held, HidAnalogStickState sticks[2]) {
    const std::vector<Finger> now = read();
    static bool first = true;
    if (first || (upright() && !g_was)) { if (upright()) g_on = true; first = false; }
    g_was = upright();
    if (held) { if (g_on) lift(); g_on = false; }
    if (!SET.on || gunOn()) { g_on = false; return false; }
    if (now.empty()) { g_wait = false; g_zone.clear(); g_pressed = 0; g_sx[0] = g_sx[1] = g_sy[0] = g_sy[1] = 0; return false; }
    if (!g_on && !g_wait && !held) { g_on = true; lift(); }
    if (!g_on || g_wait) return false;
    layout();
    std::map<long long, Zone> zones;
    const uint64_t before = g_pressed;
    g_pressed = 0;
    g_sx[0] = g_sx[1] = g_sy[0] = g_sy[1] = 0;
    for (const Finger& f : now) {
        auto old = g_zone.find(f.id);
        Zone z = old != g_zone.end() && old->second != NONE ? old->second
                 : keysAt(f) ? KEYS : within(g_pad, f, 30) ? PAD : within(g_stick, f, 40) ? STICK : within(g_stick2, f, 24) ? STICK2 : NONE;
        zones[f.id] = z;
        if (z == KEYS) g_pressed |= keysAt(f);
        else if (z == PAD) {
            const float dx = f.x - g_pad.x, dy = f.y - g_pad.y;
            if (hypotf(dx, dy) < g_pad.r * 0.2f) continue;
            // eight directions, the straight ones a little wider than the diagonals
            if (fabsf(dx) > fabsf(dy) * 0.45f) g_pressed |= dx < 0 ? HidNpadButton_Left : HidNpadButton_Right;
            if (fabsf(dy) > fabsf(dx) * 0.45f) g_pressed |= dy < 0 ? HidNpadButton_Up : HidNpadButton_Down;
        } else if (z == STICK || z == STICK2) {
            const int s = z == STICK2;
            const Round& r = s ? g_stick2 : g_stick;
            float dx = (f.x - r.x) / (r.r * 0.8f), dy = (f.y - r.y) / (r.r * 0.8f), l = hypotf(dx, dy);
            if (l > 1) { dx /= l; dy /= l; }
            if (l < 0.12f) dx = dy = 0;
            g_sx[s] = dx;
            g_sy[s] = dy;
            sticks[s].x = (int32_t)(dx * 0x7fff);
            sticks[s].y = (int32_t)(-dy * 0x7fff);  // +y is up
        }
    }
    g_zone.swap(zones);
    if ((g_pressed & MENU) && !(before & MENU)) { lift(); return true; }
    held |= g_pressed & ~MENU;
    return false;
}

static void label(const char* s, float x, float y, SDL_Color c) {  // kept, so nothing is written out again every frame
    struct Word { SDL_Texture* t; int w, h; };
    static std::map<std::string, Word> words;
    auto it = words.find(s);
    if (it == words.end()) {
        SDL_Surface* f = TTF_RenderUTF8_Blended(P.ui, s, {255, 255, 255, 255});
        if (!f) return;
        it = words.emplace(s, Word{SDL_CreateTextureFromSurface(P.ren, f), f->w, f->h}).first;
        SDL_FreeSurface(f);
    }
    if (!it->second.t) return;
    SDL_SetTextureColorMod(it->second.t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(it->second.t, c.a);
    SDL_Rect r{(int)(x - it->second.w / 2.f), (int)(y - it->second.h / 2.f), it->second.w, it->second.h};
    SDL_RenderCopy(P.ren, it->second.t, nullptr, &r);
}

static void plate(float x, float y, float w, float h, float r, bool on) {
    if (on) { roundFill((int)(x - w / 2), (int)(y - h / 2), (int)w, (int)h, (int)r, {204, 119, 255, 190}); return; }
    roundFill((int)(x - w / 2), (int)(y - h / 2), (int)w, (int)h, (int)r, {233, 210, 255, (Uint8)(SET.look == 0 ? 30 : SET.look == 2 ? 90 : 46)});
    roundFill((int)(x - w / 2) + 2, (int)(y - h / 2) + 2, (int)w - 4, (int)h - 4, (int)r - 2, {24, 16, 44, (Uint8)(SET.look == 0 ? 50 : SET.look == 2 ? 225 : 120)});
}

// The part of a stick that moves.
static bool stickMoved(int s) { return g_sx[s] != 0 || g_sy[s] != 0; }
static void capAt(int s, float x, float y, bool on) {
    const float cap = (s ? g_stick2 : g_stick).r * 0.95f;
    plate(x, y, cap, cap, cap / 2, on);
    if (s && !strcmp(COMET_CORE, "mupen64plus_next")) label("C", x, y, {244, 238, 255, (Uint8)(SET.look == 0 ? 120 : SET.look == 2 ? 240 : 190)});
}

static void draw(bool preview = false, bool caps = true) {
    if (!shown() && !preview) return;
    layout();
    if (!preview && room()) {  // the night sky the menus have, under the game
        const int y0 = H - room();
        fill(0, y0, W, room(), {13, 9, 24, 255});
        fill(0, y0, W, 1, {42, 37, 64, 255});
        uint32_t s = 11;
        for (int i = 0; i < 46; i++) {
            s = s * 1103515245u + 12345u;
            const int d = i % 6 ? 1 : 2;
            fill((int)((s >> 16) % (unsigned)W), y0 + 2 + (int)((s >> 5) % (unsigned)(room() - 4)), d, d, {244, 238, 255, (Uint8)(30 + (s >> 24) % 80)});
        }
    }
    const SDL_Color quiet{244, 238, 255, (Uint8)(SET.look == 0 ? 120 : SET.look == 2 ? 240 : 190)}, lit{24, 12, 40, 255};
    if (g_pad.on) {
        const float x = g_pad.x, y = g_pad.y, r = g_pad.r, a = r * 0.64f, m = r * 0.66f;
        plate(x, y, r * 2 + 14, r * 2 + 14, r + 7, false);
        const struct { uint64_t nx; float dx, dy; } arms[4] = {{HidNpadButton_Up, 0, -1}, {HidNpadButton_Down, 0, 1}, {HidNpadButton_Left, -1, 0}, {HidNpadButton_Right, 1, 0}};
        for (auto& k : arms) {
            const bool on = g_pressed & k.nx;
            const float cx = x + k.dx * m, cy = y + k.dy * m;
            plate(cx, cy, a, a, 12, on);
            const SDL_Color c = on ? lit : quiet;  // an arrow, drawn as lines getting shorter
            const int n = (int)(r * 0.15f);
            for (int i = 0; i < n; i++) {
                const int half = i, off = i - n / 2;
                if (k.dx != 0) fill((int)(cx + k.dx * -off), (int)cy - half, 1, half * 2 + 1, c);
                else fill((int)cx - half, (int)(cy + k.dy * -off), half * 2 + 1, 1, c);
            }
        }
    }
    for (int s = 0; s < 2; s++) {
        const Round& r = s ? g_stick2 : g_stick;
        if (!r.on) continue;
        plate(r.x, r.y, r.r * 2, r.r * 2, r.r, false);
        if (caps) capAt(s, r.x + g_sx[s] * r.r * 0.5f, r.y + g_sy[s] * r.r * 0.5f, stickMoved(s));
    }
    for (const Button& b : g_buttons) {
        const bool on = g_pressed & b.nx;
        plate(b.x, b.y, b.w, b.h, std::min(b.w, b.h) / 2, on);
        label(b.label, b.x, b.y, on ? lit : quiet);
    }
}

// --- the menus -------------------------------------------------------------------------------
// Tapping a row moves to it and selects it, by pressing the same buttons a player would, so every page works without
// knowing about touch. Dragging up or down moves through a list, a swipe sideways is Left or Right, a tap on one of the
// hints at the bottom presses that button, and a tap beside the menu goes back.
struct Place { SDL_Rect r; bool on; uint64_t nx; };
static std::vector<Place> g_rows, g_hints;
static int g_menuW = 0;
static std::vector<uint64_t> g_queue;  // buttons still to press, one a frame

static std::vector<SDL_Rect> g_cells;  // a grid's squares (typing a code)
static int g_cell = -1;
static void page(int w) { g_rows.clear(); g_hints.clear(); g_cells.clear(); g_menuW = w; }
static void cellAt(int x, int y, int w, int h) { g_cells.push_back({x, y, w, h}); }
static int cell() { const int c = g_cell; g_cell = -1; return c; }
static void rowAt(int x, int y, int w, int h, bool on) { g_rows.push_back({{x, y, w, h}, on, 0}); }
static void hintAt(int x, int y, int w, int h, const char* key) {
    static const struct { const char* k; uint64_t nx; } K[] = {{"A", HidNpadButton_A}, {"B", HidNpadButton_B}, {"X", HidNpadButton_X}, {"Y", HidNpadButton_Y},
                                                              {"L", HidNpadButton_L}, {"R", HidNpadButton_R}, {"+", HidNpadButton_Plus}};
    for (auto& k : K) if (!strcmp(k.k, key)) g_hints.push_back({{x, y, w, h}, false, k.nx});
}

static uint64_t menu() {  // the button to press this frame, if any
    static bool down = false, moved = false, skip = true;
    static float x0 = 0, y0 = 0, x = 0, y = 0, step = 0;
    static Uint32 last = 0;
    const Uint32 t = SDL_GetTicks();
    if (t - last > 300) { skip = true; down = false; g_queue.clear(); }  // the menu just opened: the finger that opened it doesn't count
    last = t;
    const std::vector<Finger> now = read();
    if (skip) { if (now.empty()) skip = false; return 0; }
    if (!now.empty()) {
        x = now[0].x;
        y = now[0].y;
        if (!down) { down = true; moved = false; x0 = x; y0 = step = y; }
        if (hypotf(x - x0, y - y0) > 26) moved = true;
        if (moved && fabsf(y - y0) > fabsf(x - x0))
            for (; fabsf(y - step) >= 48; step += y > step ? 48 : -48) g_queue.push_back(y > step ? HidNpadButton_Up : HidNpadButton_Down);
    } else if (down) {
        down = false;
        const SDL_Point p{(int)x, (int)y};
        if (moved) {
            if (fabsf(x - x0) > 70 && fabsf(x - x0) > fabsf(y - y0) * 1.5f) g_queue.push_back(x > x0 ? HidNpadButton_Left : HidNpadButton_Right);
        } else {
            int at = -1, on = -1;
            uint64_t key = 0;
            for (size_t i = 0; i < g_rows.size(); i++) {
                if (g_rows[i].on) on = (int)i;
                if (SDL_PointInRect(&p, &g_rows[i].r)) at = (int)i;
            }
            for (const Place& h : g_hints) if (SDL_PointInRect(&p, &h.r)) key = h.nx;
            for (size_t i = 0; i < g_cells.size(); i++) if (SDL_PointInRect(&p, &g_cells[i])) g_cell = (int)i;
            if (key) g_queue.push_back(key);
            else if (g_cell >= 0) {}
            else if (at >= 0 && on >= 0) {
                for (int i = on; i != at; i += at > on ? 1 : -1) g_queue.push_back(at > on ? HidNpadButton_Down : HidNpadButton_Up);
                g_queue.push_back(HidNpadButton_A);
            } else if (g_rows.empty() && g_hints.empty() && g_cells.empty()) g_queue.push_back(HidNpadButton_A);  // a message
            else if (x > g_menuW) g_queue.push_back(HidNpadButton_B);
        }
    }
    if (g_queue.empty()) return 0;
    const uint64_t nx = g_queue.front();
    g_queue.erase(g_queue.begin());
    return nx;
}

}  // namespace touch
