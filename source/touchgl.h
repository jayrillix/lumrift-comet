// The touch buttons over a 3D game that goes straight to the screen (hwPresentDirect). Part of comet.cpp.
//
// SDL can't draw there, and going through SDL means copying every frame back from the GPU, which 3D games feel. So the
// buttons are drawn once with SDL, unpressed and pressed, handed to the game's own OpenGL context as textures, and laid
// over each frame there. They're only drawn again when the layout changes. Everything the emulator had set in OpenGL is
// put back afterwards, because many keep track of it themselves.
// SPDX-License-Identifier: MIT
#pragma once

#ifndef GL_BLEND  // the PC build looks OpenGL up by itself and has only the names it needed so far
typedef unsigned char GLboolean;
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_BLEND 0x0BE2
#define GL_DEPTH_TEST 0x0B71
#define GL_CULL_FACE 0x0B44
#define GL_STENCIL_TEST 0x0B90
#define GL_CURRENT_PROGRAM 0x8B8D
#define GL_ARRAY_BUFFER_BINDING 0x8894
#define GL_ACTIVE_TEXTURE 0x84E0
#define GL_VIEWPORT 0x0BA2
#define GL_BLEND_SRC_RGB 0x80C9
#define GL_BLEND_DST_RGB 0x80C8
#define GL_BLEND_SRC_ALPHA 0x80CB
#define GL_BLEND_DST_ALPHA 0x80CA
#define GL_BLEND_EQUATION_RGB 0x8009
#define GL_BLEND_EQUATION_ALPHA 0x883D
#define GL_TEXTURE0 0x84C0
#define GL_TEXTURE_BINDING_2D 0x8069
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_ONE 1
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_FUNC_ADD 0x8006
#define GL_ARRAY_BUFFER 0x8892
#define GL_STREAM_DRAW 0x88E0
#define GL_FLOAT 0x1406
#define GL_TRIANGLES 0x0004
#define GL_FALSE 0
#endif

#ifndef LR_GLAPI
#define LR_GLAPI
#endif

namespace touchgl {

static std::vector<uint8_t> g_px[3];  // unpressed, pressed, and the sticks' caps
static int g_w = 0, g_h = 0, g_cell = 0;
static uint64_t g_made = 0, g_sent = 0;  // which layout they show, and which one the GPU has
static bool g_broken = false, g_es = false;
static GLuint g_tex[3] = {}, g_prog = 0, g_buf = 0, g_vao = 0;

#define TOUCH_GL(X) \
    X(GLuint, CreateShader, (GLenum)) X(void, ShaderSource, (GLuint, GLsizei, const char* const*, const GLint*)) X(void, CompileShader, (GLuint)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint*)) X(GLuint, CreateProgram, (void)) X(void, AttachShader, (GLuint, GLuint)) \
    X(void, BindAttribLocation, (GLuint, GLuint, const char*)) X(void, LinkProgram, (GLuint)) X(void, GetProgramiv, (GLuint, GLenum, GLint*)) \
    X(void, UseProgram, (GLuint)) X(void, GenBuffers, (GLsizei, GLuint*)) X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BufferData, (GLenum, ptrdiff_t, const void*, GLenum)) X(void, GenVertexArrays, (GLsizei, GLuint*)) X(void, BindVertexArray, (GLuint)) \
    X(void, EnableVertexAttribArray, (GLuint)) X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)) \
    X(void, ActiveTexture, (GLenum)) X(void, BindTexture, (GLenum, GLuint)) X(void, GenTextures, (GLsizei, GLuint*)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, PixelStorei, (GLenum, GLint)) X(void, BlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum)) X(void, BlendEquationSeparate, (GLenum, GLenum)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) X(void, DrawArrays, (GLenum, GLint, GLsizei)) X(const unsigned char*, GetString, (GLenum)) X(GLenum, GetError, (void))
#define X(ret, name, args) static ret(LR_GLAPI* name) args = nullptr;
TOUCH_GL(X)
#undef X
static void(LR_GLAPI* BindSampler)(GLuint, GLuint) = nullptr;  // newer than the rest; not needed where it doesn't exist

static uint64_t layoutId() {
    touch::layout();
    uint64_t h = 1469598103934665603ull;
    auto add = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    add(W); add(H); add(touch::SET.size); add(touch::SET.look); add(touch::g_stick.on); add(touch::g_stick2.on);
    for (const touch::Button& b : touch::g_buttons) { add(b.nx); add((uint64_t)(b.x * 8)); add((uint64_t)(b.y * 8)); add((uint64_t)(b.w * 8)); }
    return h | 1;
}
static bool ready() { return g_made && g_made == layoutId(); }

// With SDL's own OpenGL context, on a frame that went through SDL anyway.
static void make() {
    if (g_broken || ready()) return;
    const uint64_t id = layoutId();
    const uint64_t pressed = touch::g_pressed;
    const float sx[2] = {touch::g_sx[0], touch::g_sx[1]}, sy[2] = {touch::g_sy[0], touch::g_sy[1]};
    g_cell = (int)(std::max(touch::g_stick.r, touch::g_stick2.r) * 0.95f) + 6;
    bool ok = true;
    for (int i = 0; i < 3 && ok; i++) {
        const int w = i < 2 ? W : g_cell * 4, h = i < 2 ? H : g_cell;
        SDL_Texture* t = SDL_CreateTexture(P.ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, w, h);
        ok = t && SDL_SetRenderTarget(P.ren, t) == 0;
        if (ok) {
            SDL_SetRenderDrawColor(P.ren, 0, 0, 0, 0);
            SDL_RenderClear(P.ren);
            if (i < 2) { touch::g_pressed = i ? ~0ull : 0; touch::draw(false, false); }
            else for (int c = 0; c < 4; c++) if ((c < 2 ? touch::g_stick : touch::g_stick2).on) touch::capAt(c / 2, (c + 0.5f) * g_cell, g_cell / 2.f, c & 1);
            g_px[i].resize((size_t)w * h * 4);
            ok = SDL_RenderReadPixels(P.ren, nullptr, SDL_PIXELFORMAT_ABGR8888, g_px[i].data(), w * 4) == 0;
        }
        SDL_SetRenderTarget(P.ren, nullptr);
        if (t) SDL_DestroyTexture(t);
    }
    touch::g_pressed = pressed;
    for (int i = 0; i < 2; i++) { touch::g_sx[i] = sx[i]; touch::g_sy[i] = sy[i]; }
    g_w = W;
    g_h = H;
    if (ok) g_made = id;
    else { g_broken = true; logLine("touch buttons: drawn through SDL (%s)", SDL_GetError()); }
}

static bool load() {  // in the emulator's context, the first time
#define X(ret, name, args) *(void**)&name = SDL_GL_GetProcAddress("gl" #name); if (!name) return false;
    TOUCH_GL(X)
#undef X
    *(void**)&BindSampler = SDL_GL_GetProcAddress("glBindSampler");
    const char* version = (const char*)GetString(GL_VERSION);
    g_es = version && strstr(version, "OpenGL ES");
    if (!g_es && BindSampler && !(version && (version[0] > '3' || (version[0] == '3' && version[2] >= '3')))) BindSampler = nullptr;
    return true;
}
static bool setup() {
    const bool es = g_es, modern = !es && HW.cb.context_type == RETRO_HW_CONTEXT_OPENGL_CORE;
    const std::string head = es ? "#version 100\nprecision mediump float;\n" : modern ? "#version 330 core\n" : "#version 120\n";
    const std::string vs = head + (modern ? "in vec4 at;\nout vec2 uv;\n" : "attribute vec4 at;\nvarying vec2 uv;\n") + "void main() { uv = at.zw; gl_Position = vec4(at.xy, 0.0, 1.0); }\n";
    const std::string fs = head + "uniform sampler2D pic;\n" + (modern ? "in vec2 uv;\nout vec4 color;\nvoid main() { color = texture(pic, uv); }\n" : "varying vec2 uv;\nvoid main() { gl_FragColor = texture2D(pic, uv); }\n");
    g_prog = CreateProgram();
    for (int i = 0; i < 2; i++) {
        const GLuint s = CreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        const char* src = i ? fs.c_str() : vs.c_str();
        GLint ok = 0;
        ShaderSource(s, 1, &src, nullptr);
        CompileShader(s);
        GetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) return false;
        AttachShader(g_prog, s);
    }
    BindAttribLocation(g_prog, 0, "at");
    LinkProgram(g_prog);
    GLint ok = 0;
    GetProgramiv(g_prog, GL_LINK_STATUS, &ok);
    if (!ok) return false;
    GenVertexArrays(1, &g_vao);
    GenBuffers(1, &g_buf);
    GenTextures(3, g_tex);
    return g_vao && g_buf && g_tex[2];
}

struct Quad { int tex; float x, y, w, h, u, v; };  // on the screen (Comet's layout), and where in the texture

static void quads(std::vector<Quad>& out) {
    using namespace touch;
    auto same = [&](int tex, float x, float y, float w, float h) { out.push_back({tex, x, y, w, h, x, y}); };
    const bool under = room() > 0;  // upright: the whole bottom of the screen, then only what's pressed
    if (under) same(0, 0, (float)(H - room()), (float)W, (float)room());
    if (g_pad.on) {
        const float r = g_pad.r + 9, a = g_pad.r * 0.33f;
        const float at[4] = {-r, -a, a, r};
        const uint64_t arm[3][3] = {{0, HidNpadButton_Up, 0}, {HidNpadButton_Left, 0, HidNpadButton_Right}, {0, HidNpadButton_Down, 0}};
        for (int y = 0; y < 3; y++) for (int x = 0; x < 3; x++) {
            const bool on = g_pressed & arm[y][x];
            if (on || !under) same(on, g_pad.x + at[x], g_pad.y + at[y], at[x + 1] - at[x], at[y + 1] - at[y]);
        }
    }
    for (const Button& b : g_buttons) {
        const bool on = g_pressed & b.nx;
        if (on || !under) same(on, b.x - b.w / 2 - 1, b.y - b.h / 2 - 1, b.w + 2, b.h + 2);
    }
    for (int s = 0; s < 2; s++) {
        const Round& r = s ? g_stick2 : g_stick;
        if (!r.on) continue;
        if (!under) same(0, r.x - r.r - 1, r.y - r.r - 1, r.r * 2 + 2, r.r * 2 + 2);
        const float c = (float)g_cell;
        out.push_back({2, r.x + g_sx[s] * r.r * 0.5f - c / 2, r.y + g_sy[s] * r.r * 0.5f - c / 2, c, c, c * (s * 2 + stickMoved(s)), 0});
    }
}

// Over the game, on its way to the screen. The screen's framebuffer is already bound.
static void draw(int pw, int ph, float k, int ox, int oy) {
    static bool tried = false;
    if (g_broken || !touch::shown() || !ready()) return;
    if (!tried) {
        tried = true;
        if (!load()) { g_broken = true; logLine("touch buttons: this emulator's OpenGL can't show them, so they're drawn through SDL"); return; }
    }
    GLint prog = 0, vao = 0, buf = 0, active = 0, tex = 0, sampler = 0, view[4], fn[4], eq[2], unpack = 0, align = 4, rowLen = 0;
    const GLenum FLAGS[] = {GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_STENCIL_TEST, 0x8DB9 /* GL_FRAMEBUFFER_SRGB */};
    const int flags = g_es ? 4 : 5;
    bool had[5] = {};
    DG.getInt(GL_CURRENT_PROGRAM, &prog);
    DG.getInt(0x85B5 /* GL_VERTEX_ARRAY_BINDING */, &vao);
    DG.getInt(GL_ARRAY_BUFFER_BINDING, &buf);
    DG.getInt(GL_ACTIVE_TEXTURE, &active);
    DG.getInt(GL_VIEWPORT, view);
    DG.getInt(GL_BLEND_SRC_RGB, &fn[0]);
    DG.getInt(GL_BLEND_DST_RGB, &fn[1]);
    DG.getInt(GL_BLEND_SRC_ALPHA, &fn[2]);
    DG.getInt(GL_BLEND_DST_ALPHA, &fn[3]);
    DG.getInt(GL_BLEND_EQUATION_RGB, &eq[0]);
    DG.getInt(GL_BLEND_EQUATION_ALPHA, &eq[1]);
    for (int i = 0; i < flags; i++) had[i] = DG.isEnabled(FLAGS[i]);

    ActiveTexture(GL_TEXTURE0);
    DG.getInt(GL_TEXTURE_BINDING_2D, &tex);
    if (BindSampler) { DG.getInt(0x8919 /* GL_SAMPLER_BINDING */, &sampler); BindSampler(0, 0); }
    if (!g_prog) {
        g_broken = !setup();
        logLine(g_broken ? "touch buttons: this emulator's OpenGL can't show them, so they're drawn through SDL" : "touch buttons: drawn over the 3D picture");
    }
    if (!g_broken) {
        if (g_sent != g_made) {
            DG.getInt(0x88EF /* GL_PIXEL_UNPACK_BUFFER_BINDING */, &unpack);
            DG.getInt(GL_UNPACK_ALIGNMENT, &align);
            DG.getInt(0x0CF2 /* GL_UNPACK_ROW_LENGTH */, &rowLen);
            BindBuffer(0x88EC /* GL_PIXEL_UNPACK_BUFFER */, 0);
            PixelStorei(GL_UNPACK_ALIGNMENT, 4);
            PixelStorei(0x0CF2, 0);
            for (int i = 0; i < 3; i++) {
                BindTexture(GL_TEXTURE_2D, g_tex[i]);
                TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, i < 2 ? g_w : g_cell * 4, i < 2 ? g_h : g_cell, 0, GL_RGBA, GL_UNSIGNED_BYTE, g_px[i].data());
            }
            BindBuffer(0x88EC, (GLuint)unpack);
            PixelStorei(GL_UNPACK_ALIGNMENT, align);
            PixelStorei(0x0CF2, rowLen);
            g_sent = g_made;
        }
        std::vector<Quad> q;
        quads(q);
        std::vector<float> v;
        for (const Quad& a : q) {
            const float tw = a.tex < 2 ? (float)g_w : g_cell * 4.f, th = a.tex < 2 ? (float)g_h : (float)g_cell;
            const float x0 = (ox + a.x * k) / pw * 2 - 1, x1 = (ox + (a.x + a.w) * k) / pw * 2 - 1, y0 = 1 - (oy + a.y * k) / ph * 2, y1 = 1 - (oy + (a.y + a.h) * k) / ph * 2;
            const float u0 = a.u / tw, u1 = (a.u + a.w) / tw, v0 = a.v / th, v1 = (a.v + a.h) / th;
            const float six[24] = {x0, y0, u0, v0, x1, y0, u1, v0, x0, y1, u0, v1, x1, y0, u1, v0, x1, y1, u1, v1, x0, y1, u0, v1};
            v.insert(v.end(), six, six + 24);
        }
        for (int i = 0; i < flags; i++) if (i) DG.disable(FLAGS[i]); else DG.enable(FLAGS[i]);
        BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);  // SDL left the colors already multiplied
        BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        Viewport(0, 0, pw, ph);
        UseProgram(g_prog);
        BindVertexArray(g_vao);
        BindBuffer(GL_ARRAY_BUFFER, g_buf);
        BufferData(GL_ARRAY_BUFFER, (ptrdiff_t)(v.size() * sizeof(float)), v.data(), GL_STREAM_DRAW);
        EnableVertexAttribArray(0);
        VertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
        for (size_t i = 0; i < q.size();) {
            size_t e = i;
            while (e < q.size() && q[e].tex == q[i].tex) e++;
            BindTexture(GL_TEXTURE_2D, g_tex[q[i].tex]);
            DrawArrays(GL_TRIANGLES, (GLint)i * 6, (GLsizei)(e - i) * 6);
            i = e;
        }
    }
    BindTexture(GL_TEXTURE_2D, (GLuint)tex);
    if (BindSampler) BindSampler(0, (GLuint)sampler);
    ActiveTexture((GLenum)active);
    BindVertexArray((GLuint)vao);
    BindBuffer(GL_ARRAY_BUFFER, (GLuint)buf);
    UseProgram((GLuint)prog);
    Viewport(view[0], view[1], view[2], view[3]);
    BlendFuncSeparate((GLenum)fn[0], (GLenum)fn[1], (GLenum)fn[2], (GLenum)fn[3]);
    BlendEquationSeparate((GLenum)eq[0], (GLenum)eq[1]);
    for (int i = 0; i < flags; i++) if (had[i]) DG.enable(FLAGS[i]); else DG.disable(FLAGS[i]);
}

}  // namespace touchgl
