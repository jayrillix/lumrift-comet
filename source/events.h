// Lumrift's special events (snow, Christmas lights, petals and so on) in the pause menu. The same effects, drawn the
// same way, as Lumrift's own events.h and lumrift.com. Part of comet.cpp (included once, after the drawing helpers).
//
// Nothing is asked of the internet here: Lumrift keeps what's on in its cache, with the day it ends, and this reads
// it when the menu opens. Turning special events or animations off in Lumrift's Settings turns them off here too.
// SPDX-License-Identifier: MIT
#pragma once
#include <functional>

namespace events {

static int g_motion = 0;  // Lumrift's Animations setting: 0 full, 1 calm, 2 off

enum Shape { FLAKE, PAPER, HEART, PETAL, LEAF, BAT, STAR, SHAPES };
struct Kind { const char* id; Shape shape; float size0, size1, fall0, fall1, sway; int count; bool lights; std::vector<SDL_Color> colors; };
static const std::vector<Kind>& kinds() {
    static const std::vector<Kind> k = {
        {"snow", FLAKE, 5, 20, 20, 92, 18, 120, false, {{238, 234, 255, 255}}},
        {"christmas", FLAKE, 5, 20, 20, 92, 18, 120, true, {{238, 234, 255, 255}}},
        {"confetti", PAPER, 7, 12, 40, 90, 20, 60, false, {{204, 119, 255, 255}, {255, 212, 71, 255}, {92, 255, 176, 255}, {255, 139, 160, 255}, {123, 199, 255, 255}}},
        {"hearts", HEART, 12, 24, 16, 38, 18, 26, false, {{255, 139, 180, 255}, {204, 119, 255, 255}, {255, 111, 145, 255}}},
        {"petals", PETAL, 10, 18, 22, 46, 36, 34, false, {{255, 183, 213, 255}, {255, 159, 200, 255}, {244, 214, 255, 255}}},
        {"leaves", LEAF, 14, 24, 26, 54, 38, 30, false, {{255, 159, 77, 255}, {226, 112, 58, 255}, {255, 203, 92, 255}}},
        {"bats", BAT, 30, 54, -30, -12, 55, 14, false, {{92, 72, 136, 255}, {112, 90, 160, 255}}},
        {"stars", STAR, 10, 20, 14, 34, 14, 30, false, {{204, 119, 255, 255}, {165, 102, 255, 255}, {233, 210, 255, 255}}},
    };
    return k;
}
static const Kind* find(const std::string& id) {
    for (const Kind& k : kinds()) if (id == k.id) return &k;
    return nullptr;
}

static std::string line(FILE* f) {
    char b[200];
    if (!fgets(b, sizeof b, f)) return "";
    std::string s = b;
    while (!s.empty() && (unsigned char)s.back() <= ' ') s.pop_back();
    return s;
}

// --- drawing ---------------------------------------------------------------------------------------------
struct Bit { float x, y, r, v, w, s, spin; Uint8 a; int shape; SDL_Color c; };
static std::vector<Bit> bits;
static const Kind* showing = nullptr;
static float level = 0;                          // fades in and out as an event begins and ends
static float grown = 0;                          // how much snow has settled, 0 to 1
static float drift[W / 8 + 2];                   // snow along the bottom, every 8 pixels
static const int DRIFTS = W / 8 + 2;
static Uint32 last = 0;                          // when the last frame was

static float rnd() { return (float)rand() / (float)RAND_MAX; }
static float noise(int i, int seed) { float v = std::sin(i * 91.7f + seed * 13.1f) * 43758.5f; return v - std::floor(v); }
static SDL_Color mix(SDL_Color a, SDL_Color b, float k) {
    auto m = [k](Uint8 p, Uint8 q) { return (Uint8)(p + (q - p) * k); };
    return {m(a.r, b.r), m(a.g, b.g), m(a.b, b.b), m(a.a, b.a)};
}
static SDL_Color withAlpha(SDL_Color c, Uint8 a) { c.a = a; return c; }

// The menu is opening: what's on today?
static void open() {
    const Kind* want = nullptr;
    bool off = false;
    g_motion = 0;
    if (FILE* f = fopen(SD("sdmc:/config/lumrift/settings.ini"), "r")) {
        while (!feof(f)) {
            std::string l = line(f);
            if (l == "special_events = false") off = true;
            else if (l.compare(0, 13, "animations = ") == 0) g_motion = atoi(l.c_str() + 13);
        }
        fclose(f);
    }
    if (FILE* f = off || g_motion >= 2 ? nullptr : fopen(SD("sdmc:/config/lumrift/cache/event.txt"), "r")) {
        std::string effect = line(f), name = line(f), until = line(f);
        fclose(f);
        char day[16] = "";
        time_t t = time(nullptr);
        if (struct tm* lt = localtime(&t)) strftime(day, sizeof day, "%Y-%m-%d", lt);
        if (until.size() == 10 && until >= day) want = find(effect);
    }
    if (want != showing) { bits.clear(); grown = 0; }
    showing = want;
    level = 0;
    last = SDL_GetTicks();
}

// White pictures, tinted when they're drawn. Made once for each renderer.
static SDL_Texture* picture(SDL_Renderer* ren, int w, int h, const std::function<void(float, float, float*)>& at) {
    SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_RGBA32);
    if (!s) return nullptr;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float sum[4] = {0, 0, 0, 0};
            for (int k = 0; k < 9; k++) {
                float c[4] = {1, 1, 1, 0};
                at((x + (k % 3 + 0.5f) / 3) / w * 2 - 1, (y + (k / 3 + 0.5f) / 3) / h * 2 - 1, c);
                for (int n = 0; n < 3; n++) sum[n] += c[n] * c[3];
                sum[3] += c[3];
            }
            Uint8* p = (Uint8*)s->pixels + y * s->pitch + x * 4;
            for (int n = 0; n < 3; n++) p[n] = sum[3] > 0 ? (Uint8)(std::clamp(sum[n] / sum[3], 0.f, 1.f) * 255) : 255;
            p[3] = (Uint8)(std::clamp(sum[3] / 9, 0.f, 1.f) * 255);
        }
    SDL_Texture* t = SDL_CreateTextureFromSurface(ren, s);
    SDL_FreeSurface(s);
    if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    return t;
}
struct Art { SDL_Texture *flake[3] = {}, *shape[SHAPES] = {}, *glow = nullptr, *bulb = nullptr, *cap = nullptr; };
static const int CAP_W = 320, CAP_H = 24, CAP_END = 26;

static Art& art(SDL_Renderer* ren) {
    static SDL_Renderer* owner = nullptr;
    static Art a;
    if (owner == ren) return a;
    owner = ren;  // a new renderer: the old pictures went with the old one
    a = Art{};
    for (int f = 0; f < 3; f++) {  // clumps with no clear edge
        float ox[5], oy[5];
        for (int i = 0; i < 5; i++) { float q = noise(i, f + 3) * 6.28f, d = 0.15f + noise(i, f + 9) * 0.3f; ox[i] = std::cos(q) * d; oy[i] = std::sin(q) * d; }
        a.flake[f] = picture(ren, 32, 32, [&](float x, float y, float* c) {
            float v = std::max(0.f, 1 - std::sqrt(x * x + y * y) / 0.75f);
            v = v * v * 1.3f;
            for (int i = 0; i < 5; i++) { float d = std::max(0.f, 1 - std::hypot(x - ox[i], y - oy[i]) / 0.42f); v += d * d * 0.6f; }
            c[3] = std::min(1.f, v);
        });
    }
    a.shape[PAPER] = picture(ren, 24, 24, [](float x, float y, float* c) { c[3] = std::fabs(x) < 0.85f && std::fabs(y) < 0.5f; });
    a.shape[HEART] = picture(ren, 40, 40, [](float x, float y, float* c) { x *= 1.2f; y = -y * 1.2f + 0.1f; float q = x * x + y * y - 0.75f; c[3] = q * q * q - x * x * y * y * y * 1.6f <= 0; });
    a.shape[PETAL] = picture(ren, 32, 32, [](float x, float y, float* c) { float w = 0.55f * (1 - y * y) * (1 + 0.25f * y); c[3] = std::fabs(x) < w; c[1] = c[2] = 0.9f + 0.1f * y; });
    a.shape[LEAF] = picture(ren, 40, 40, [](float x, float y, float* c) { float w = 0.6f * std::sin(std::clamp((y + 0.95f) / 1.6f, 0.f, 1.f) * 3.14f); c[3] = std::fabs(x) < w || (y > 0.5f && std::fabs(x) < 0.05f); float v = std::fabs(x) < 0.05f || std::fabs(std::fmod(std::fabs(x) + y + 2.f, 0.4f)) < 0.05f ? 0.8f : 1.f; c[0] = c[1] = c[2] = v; });
    a.shape[BAT] = picture(ren, 64, 32, [](float x, float y, float* c) {
        float ax = std::fabs(x), top = ax < 0.1f ? -0.55f : -0.1f - 0.5f * std::sin(std::min(1.f, (ax - 0.1f) / 0.9f) * 2.6f), bottom = 0.55f - 0.55f * ax - 0.28f * std::fabs(std::sin(ax * 9.4f));
        c[3] = y > top && y < std::max(bottom, top + 0.04f) && ax < 0.97f; });
    a.shape[STAR] = picture(ren, 40, 40, [](float x, float y, float* c) { c[3] = std::pow(std::fabs(x), 0.55f) + std::pow(std::fabs(y), 0.55f) < 0.98f; });
    a.glow = picture(ren, 64, 64, [](float x, float y, float* c) { float v = std::max(0.f, 1 - std::sqrt(x * x + y * y)); c[3] = v * v; });
    if (a.glow) SDL_SetTextureBlendMode(a.glow, SDL_BLENDMODE_ADD);
    a.bulb = picture(ren, 16, 24, [](float x, float y, float* c) {
        float t = (y + 0.55f) / 1.5f;
        if (t < 0) { c[3] = std::fabs(x) < 0.38f && y > -1; c[0] = 0.2f; c[1] = 0.32f; c[2] = 0.26f; return; }  // the socket
        float w = 0.92f * std::sqrt(std::max(0.f, std::sin(std::pow(std::min(1.f, t), 0.72f) * 3.14f)));
        c[3] = std::fabs(x) < w;
        float shine = std::hypot((x + 0.3f) / 0.2f, (y + 0.1f) / 0.28f) < 1 ? 1.f : 0.f;
        c[0] = c[1] = c[2] = shine > 0 ? 1.f : 0.86f; });
    a.cap = picture(ren, CAP_W, CAP_H, [](float x, float y, float* c) {
        float px = (x + 1) / 2 * CAP_W, py = (y + 1) / 2 * CAP_H, e = std::sqrt(std::clamp(std::min(px, CAP_W - px) / 18.f, 0.f, 1.f));
        float wob = std::sin(px / 23) * 0.9f + std::sin(px / 9 + 2) * 0.45f + (noise((int)(px / 2), 5) - 0.5f) * 0.7f;
        float up = 17 - (9 + wob) * e, down = 17.5f + (0.8f + std::max(0.f, std::sin(px / 17 + 3)) * 2.4f) * e;
        c[3] = py > up && py < down;
        float t = std::clamp((py - up) / std::max(1.f, down - up), 0.f, 1.f), g = (noise((int)px + (int)py * 331, 7) - 0.5f) * 0.05f;
        c[0] = 0.985f - 0.42f * t * t + g; c[1] = 0.98f - 0.42f * t * t + g; c[2] = 1.f - 0.23f * t * t + g; });
    return a;
}

static bool snowy() { return showing && showing->shape == FLAKE && level > 0.01f; }

static Bit fresh(const Kind& k, bool anywhere) {
    Bit b;
    float z = k.shape == FLAKE ? std::pow(rnd(), 2.2f) : rnd();
    b.r = k.size0 + (k.size1 - k.size0) * z;
    b.v = k.fall0 + (k.fall1 - k.fall0) * z;
    b.w = k.sway * (0.3f + rnd() * 0.9f);
    b.s = rnd() * 7;
    b.spin = rnd() * 360;
    b.a = (Uint8)(k.shape == FLAKE ? 90 + 130 * std::min(1.f, z * 3) * (z > 0.75f ? 0.6f : 1.f) : 110 + 100 * z);
    b.shape = k.shape == FLAKE ? rand() % 3 : (int)k.shape;
    b.c = k.colors[rand() % k.colors.size()];
    b.x = rnd() * W;
    b.y = anywhere ? rnd() * H : b.v > 0 ? -30.f : H + 30.f;
    return b;
}

// Once a frame, behind the menu's words: everything falling, and the snow that has settled along the bottom.
static void behind(SDL_Renderer* ren) {
    const Uint32 ms = SDL_GetTicks();
    const float dt = std::min(0.1f, (ms - last) / 1000.f);
    last = ms;
    if (!showing) return;
    level = std::min(1.f, level + dt / 0.6f);
    const Kind& k = *showing;
    Art& p = art(ren);
    const size_t count = (size_t)(g_motion == 1 ? k.count / 2 : k.count);
    while (bits.size() < count) bits.push_back(fresh(k, true));
    if (bits.size() > count) bits.resize(count);
    const float t = ms / 1000.f, slow = g_motion == 1 ? 0.55f : 1.f;
    const float wind = k.shape == FLAKE && g_motion == 0 ? std::sin(t / 7) * 10 + std::sin(t / 2.3f) * 5 : 0;
    if (k.shape == FLAKE) grown = std::min(1.f, grown + dt / 25);
    for (Bit& b : bits) {
        b.y += b.v * dt * slow;
        b.s += dt * 0.7f * slow;
        b.x += wind * dt * b.r * 0.2f;
        b.spin += dt * slow * (k.shape == FLAKE ? 12.f : k.shape == PAPER ? 90.f : 24.f);
        if (b.x < -60) b.x += W + 120;
        if (b.x > W + 60) b.x -= W + 120;
        if (b.v > 0 ? b.y > H + 34 : b.y < -34) { b = fresh(k, false); continue; }
        SDL_Texture* tex = k.shape == FLAKE ? p.flake[b.shape] : p.shape[b.shape];
        if (!tex) continue;
        float x = b.x + std::sin(b.s) * b.w, w = b.r, h = b.r, angle = b.spin;
        if (k.shape == PAPER) h *= 0.35f + 0.65f * std::fabs(std::cos(b.s * 2));
        if (k.shape == BAT) { h *= 0.62f * (0.6f + 0.4f * std::fabs(std::sin(b.s * 9))); angle = std::sin(b.s) * 12; }
        if (k.shape == HEART || k.shape == STAR) angle = std::sin(b.s) * 18;
        SDL_FRect r{x - w / 2, b.y - h / 2, w, h};
        SDL_SetTextureColorMod(tex, b.c.r, b.c.g, b.c.b);
        SDL_SetTextureAlphaMod(tex, (Uint8)(b.a * level * 0.8f));
        SDL_RenderCopyExF(ren, tex, nullptr, &r, angle, nullptr, SDL_FLIP_NONE);
    }
    if (!snowy()) return;
    // Two banks of snow: one further back in the shade, one in front in the light.
    for (int i = 0; i < DRIFTS; i++) {
        float x = i * 8.f;
        drift[i] = (15 + 6 * std::sin(x / 190 + 1) + 3.5f * std::sin(x / 71 + 3) + 2 * std::sin(x / 33 + 5) + (noise(i, 2) - 0.5f) * 1.6f) * (0.35f + 0.65f * grown);
    }
    static std::vector<SDL_Vertex> v;
    static std::vector<int> ix;
    for (int bank = 0; bank < 2; bank++) {
        v.clear();
        ix.clear();
        for (int i = 0; i < DRIFTS; i++) {
            auto at = [&](int n) { n = std::clamp(n, 0, DRIFTS - 1); return bank ? drift[n] : drift[(n + 57) % DRIFTS] * 0.8f + drift[n] * 0.45f; };
            float x = i * 8.f, h = at(i), slope = (at(i + 1) - at(i - 1)) / 16.f;
            float light = std::clamp(0.72f + slope * 1.5f + (noise(i, 11) - 0.5f) * 0.05f, 0.35f, 1.f);
            SDL_Color lit = bank ? mix({122, 120, 184, 255}, {250, 248, 255, 255}, light) : mix({66, 60, 110, 255}, {150, 146, 200, 255}, light);
            SDL_Color low = bank ? mix({108, 104, 170, 255}, lit, 0.35f) : SDL_Color{70, 64, 116, 255};
            Uint8 full = (Uint8)(255 * level);
            v.push_back({{x, H - h - 1.6f}, withAlpha(lit, 0), {0, 0}});
            v.push_back({{x, H - h + 0.4f}, withAlpha(lit, full), {0, 0}});
            v.push_back({{x, H - h * 0.55f}, withAlpha(mix(low, lit, 0.7f), full), {0, 0}});
            v.push_back({{x, (float)H + 1}, withAlpha(low, full), {0, 0}});
            if (i) for (int q = 0; q < 3; q++) {
                int b = i * 4 + q, a = b - 4;
                for (int n : {a, b, a + 1, b, b + 1, a + 1}) ix.push_back(n);
            }
        }
        SDL_RenderGeometry(ren, nullptr, v.data(), (int)v.size(), ix.data(), (int)ix.size());
    }
}

// A little snow along the top edge of the chosen row, like the buttons on lumrift.com.
static void onRow(SDL_Renderer* ren, float x, float y, float w) {
    SDL_Texture* t = snowy() ? art(ren).cap : nullptr;
    if (!t) return;
    const float thick = 0.3f + 0.3f * grown, h = CAP_H * thick, top = y - 17.f * thick, end = CAP_END;
    SDL_SetTextureAlphaMod(t, (Uint8)(255 * level));
    const int mid = CAP_W - CAP_END * 2;
    const SDL_Rect s[3] = {{0, 0, CAP_END, CAP_H}, {CAP_END, 0, mid, CAP_H}, {CAP_W - CAP_END, 0, CAP_END, CAP_H}};
    const SDL_FRect d[3] = {{x, top, end, h}, {x + end, top, w - end * 2, h}, {x + w - end, top, end, h}};
    for (int i = 0; i < 3; i++) SDL_RenderCopyF(ren, t, &s[i], &d[i]);
}

// Christmas lights, along the top of the menu, w wide. The game beside it is left alone.
static void lights(SDL_Renderer* ren, int w) {
    if (!showing || !showing->lights || level < 0.01f) return;
    static const SDL_Color BULBS[] = {{255, 77, 94, 255}, {255, 201, 51, 255}, {61, 255, 158, 255}, {89, 180, 255, 255}, {204, 119, 255, 255}};
    Art& p = art(ren);
    const int swags = std::max(1, (w + 100) / 200), per = 4, y = -4;
    const float left = 0, span = w / (float)swags, t = g_motion ? 0.f : SDL_GetTicks() / 1000.f;
    auto sag = [&](float q, int i) { return 4 * q * (1 - q) * (8 + i * 5 % 3 + std::sin(t / 2.6f + i) * 0.8f); };
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, 58, 96, 78, (Uint8)(255 * level));
    for (int i = 0; i < swags; i++)
        for (int k = 0; k < 16; k++)
            for (int thick = 0; thick < 2; thick++)
                SDL_RenderDrawLineF(ren, left + (i + k / 16.f) * span, y + sag(k / 16.f, i) + thick, left + (i + (k + 1) / 16.f) * span, y + sag((k + 1) / 16.f, i) + thick);
    for (int i = 0, n = 0; i < swags; i++)
        for (int k = 0; k < per; k++, n++) {
            float q = (k + 0.5f) / per, x = left + (i + q) * span, by = y + sag(q, i), lit = 0.6f + 0.4f * std::sin(t / 1.3f + n * 2.4f);
            SDL_Color c = BULBS[n % 5];
            if (p.glow) {
                float z = 46 + lit * 16;
                SDL_FRect r{x - z / 2, by + 9 - z / 2, z, z};
                SDL_SetTextureColorMod(p.glow, c.r, c.g, c.b);
                SDL_SetTextureAlphaMod(p.glow, (Uint8)(170 * lit * level));
                SDL_RenderCopyF(ren, p.glow, nullptr, &r);
            }
            if (p.bulb) {
                SDL_FRect r{x - 6, by - 1, 12, 18};
                SDL_Color b = mix({(Uint8)(c.r / 2), (Uint8)(c.g / 2), (Uint8)(c.b / 2), 255}, c, lit);
                SDL_SetTextureColorMod(p.bulb, b.r, b.g, b.b);
                SDL_SetTextureAlphaMod(p.bulb, (Uint8)(255 * level));
                SDL_RenderCopyExF(ren, p.bulb, nullptr, &r, std::sin(t / 1.7f + n) * 7, nullptr, SDL_FLIP_NONE);
            }
        }
}

}  // namespace events
