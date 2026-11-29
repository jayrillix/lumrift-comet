// Small C library pieces that some emulator cores expect but the Switch's newlib lacks.
// SPDX-License-Identifier: MIT
#include <unistd.h>

__attribute__((weak)) long sysconf(int name) {
    switch (name) {
        case _SC_PAGESIZE: return 0x1000;
#ifdef _SC_NPROCESSORS_ONLN
        case _SC_NPROCESSORS_ONLN: return 4;
#endif
        default: return -1;
    }
}

// Timing helpers from libretro-common's features_cpu.c (which needs RetroArch's headers).
#include <stdint.h>
#include <switch.h>

__attribute__((weak)) int64_t cpu_features_get_time_usec(void) {
    return (int64_t)armTicksToNs(armGetSystemTick()) / 1000;
}

__attribute__((weak)) uint64_t cpu_features_get_perf_counter(void) { return armGetSystemTick(); }

// Anonymous memory maps for cores that ask for them (the Switch has no mmap for homebrew).
#include <malloc.h>
#include <string.h>
#include <sys/types.h>

__attribute__((weak)) void* mmap(void* addr, size_t len, int prot, int flags, int fd, off_t off) {
    (void)addr; (void)prot; (void)flags; (void)fd; (void)off;
    void* p = memalign(0x1000, len);
    if (!p) return (void*)-1;  // MAP_FAILED
    memset(p, 0, len);
    return p;
}

__attribute__((weak)) int munmap(void* addr, size_t len) {
    (void)len;
    free(addr);
    return 0;
}
