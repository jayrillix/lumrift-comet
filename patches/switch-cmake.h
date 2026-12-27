/* Force-included when building some libretro cores for the Switch: newlib provides strtof_l
 * but only declares it for some feature-test settings. */
#pragma once
#include <locale.h>
#include <stdlib.h>
float strtof_l(const char* __restrict, char** __restrict, locale_t);

/* mGBA's libretro target leaves out the file backend when CMake sees a UNIX-like toolchain,
 * though vfs-fd.c is built in that case; select it explicitly. */
#ifndef ENABLE_VFS_FD
#define ENABLE_VFS_FD 1
#endif
