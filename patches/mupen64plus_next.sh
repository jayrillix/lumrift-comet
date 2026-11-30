#!/usr/bin/env bash
# Mupen64Plus-Next: its Switch JIT mapping (switch/mman.h) calls virtmemReserve(), which libnx
# replaced with virtmemFindAslr() under virtmemLock(). Same behaviour, current API. Also makes the
# header's one global static, so including it twice doesn't define it twice.
set -euo pipefail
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
