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
