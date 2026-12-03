// Lumrift Comet on PC: the OpenGL calls Comet makes for GPU cores (N64, PSP, Dreamcast...), looked
// up from the graphics driver at run time (Windows only exports OpenGL 1.1 directly).
// SPDX-License-Identifier: MIT
#pragma once
#include <SDL2/SDL.h>

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLubyte;
typedef unsigned int GLbitfield;

#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_TEXTURE_2D 0x0DE1
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_LINEAR 0x2601
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_COMPONENT16 0x81A5
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_VERSION 0x1F02
#define GL_PACK_ALIGNMENT 0x0D05

#if defined(_WIN32) && !defined(_WIN64)
#define COMET_GLAPI __stdcall
#else
#define COMET_GLAPI
#endif

struct PcGL {
    void(COMET_GLAPI* GenFramebuffers)(GLsizei, GLuint*);
    void(COMET_GLAPI* BindFramebuffer)(GLenum, GLuint);
    void(COMET_GLAPI* GenTextures)(GLsizei, GLuint*);
    void(COMET_GLAPI* BindTexture)(GLenum, GLuint);
    void(COMET_GLAPI* TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
    void(COMET_GLAPI* TexParameteri)(GLenum, GLenum, GLint);
    void(COMET_GLAPI* FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    void(COMET_GLAPI* GenRenderbuffers)(GLsizei, GLuint*);
    void(COMET_GLAPI* BindRenderbuffer)(GLenum, GLuint);
    void(COMET_GLAPI* RenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
    void(COMET_GLAPI* FramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
    GLenum(COMET_GLAPI* CheckFramebufferStatus)(GLenum);
    const GLubyte*(COMET_GLAPI* GetString)(GLenum);
    void(COMET_GLAPI* PixelStorei)(GLenum, GLint);
    void(COMET_GLAPI* ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
};
inline PcGL& pcGL() {
    static PcGL g{};
    return g;
}

// With a context current: look everything up. False if the driver lacks something.
inline bool pcGLLoad() {
    PcGL& g = pcGL();
#define COMET_GL(field, name) *(void**)&g.field = SDL_GL_GetProcAddress(name);
    COMET_GL(GenFramebuffers, "glGenFramebuffers")
    COMET_GL(BindFramebuffer, "glBindFramebuffer")
    COMET_GL(GenTextures, "glGenTextures")
    COMET_GL(BindTexture, "glBindTexture")
    COMET_GL(TexImage2D, "glTexImage2D")
    COMET_GL(TexParameteri, "glTexParameteri")
    COMET_GL(FramebufferTexture2D, "glFramebufferTexture2D")
    COMET_GL(GenRenderbuffers, "glGenRenderbuffers")
    COMET_GL(BindRenderbuffer, "glBindRenderbuffer")
    COMET_GL(RenderbufferStorage, "glRenderbufferStorage")
    COMET_GL(FramebufferRenderbuffer, "glFramebufferRenderbuffer")
    COMET_GL(CheckFramebufferStatus, "glCheckFramebufferStatus")
    COMET_GL(GetString, "glGetString")
    COMET_GL(PixelStorei, "glPixelStorei")
    COMET_GL(ReadPixels, "glReadPixels")
#undef COMET_GL
    void** p = (void**)&g;
    for (size_t i = 0; i < sizeof(PcGL) / sizeof(void*); i++)
        if (!p[i]) return false;
    return true;
}

#define glGenFramebuffers pcGL().GenFramebuffers
#define glBindFramebuffer pcGL().BindFramebuffer
#define glGenTextures pcGL().GenTextures
#define glBindTexture pcGL().BindTexture
#define glTexImage2D pcGL().TexImage2D
#define glTexParameteri pcGL().TexParameteri
#define glFramebufferTexture2D pcGL().FramebufferTexture2D
#define glGenRenderbuffers pcGL().GenRenderbuffers
#define glBindRenderbuffer pcGL().BindRenderbuffer
#define glRenderbufferStorage pcGL().RenderbufferStorage
#define glFramebufferRenderbuffer pcGL().FramebufferRenderbuffer
#define glCheckFramebufferStatus pcGL().CheckFramebufferStatus
#define glGetString pcGL().GetString
#define glPixelStorei pcGL().PixelStorei
#define glReadPixels pcGL().ReadPixels
