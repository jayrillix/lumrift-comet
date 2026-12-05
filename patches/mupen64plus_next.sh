#!/usr/bin/env bash
# Mupen64Plus-Next: its Switch JIT mapping (switch/mman.h) calls virtmemReserve(), which libnx
# replaced with virtmemFindAslr() under virtmemLock(). Same behaviour, current API. Also makes the
# header's one global static, so including it twice doesn't define it twice.
set -euo pipefail

# The Switch build keeps its OpenGL functions in variables named like the functions (glClear...).
# Comet also links Mesa, which has real functions by those names, and a link can pick Mesa's:
# then filling in the variables writes over Mesa's code and every game crashes as graphics start.
# Giving the variables names of their own (nxsym_glClear...) keeps the two apart.
h=libretro-common/include/glsym/switch/nx_glsym.h
if [ -f "$h" ] && ! grep -q nxsym_ "$h"; then
python3 - "$h" <<'PY'
import re, sys
p = sys.argv[1]
lines = open(p).read().split("\n")
names = [m.group(1) for l in lines for m in [re.match(r"^RGLSYM\w+\s+(gl\w+);", l)] if m]
first = next(i for i, l in enumerate(lines) if re.match(r"^RGLSYM\w+\s+gl\w+;", l))
defines = ["/* Lumrift Comet: own names, apart from Mesa's functions */"] + ["#define %s nxsym_%s" % (n, n) for n in names]
lines[first:first] = defines
open(p, "w").write("\n".join(lines))
print("renamed %d GL variables" % len(names))
PY
fi

f=switch/mman.h
grep -q virtmemReserve "$f" || exit 0
python3 - "$f" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
s = s.replace("void* ptr_rw = NULL;", """static void* ptr_rw = NULL;

static inline void *lr_virtmem_reserve(size_t size)
{
    virtmemLock();
    void *p = virtmemFindAslr(size, 0x1000);
    virtmemUnlock();
    return p;
}""")
s = s.replace("ptr_rw = virtmemReserve(size);", "ptr_rw = lr_virtmem_reserve(size);")
open(p, "w").write(s)
PY
echo "patched $f"
