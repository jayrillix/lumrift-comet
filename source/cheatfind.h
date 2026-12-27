// Cheats Comet puts into the game's memory itself, and the cheat finder. Part of comet.cpp.
//
// Most emulators take GameShark and Game Genie codes themselves. Some don't take any (Game Boy), and none can lock a
// value the player found, so these are written into memory before every frame, as a GameShark did.
//   ram:1F4=63        what the finder makes: a place in the console's main memory
//   C0A1:63           an address as the game sees it (systems below)
//   01630AC1          GameShark for Game Boy; Pro Action Replay for SNES
// SPDX-License-Identifier: MIT
#pragma once

struct Poke { bool ram; size_t addr; uint8_t value; };
struct MemPart { uint8_t* ptr; size_t start, select, disconnect, len; };
static std::vector<MemPart> g_memParts;  // the emulator's own map of the game's memory

static void keepMemoryMap(const retro_memory_map* m) {
    g_memParts.clear();
    for (unsigned i = 0; m && i < m->num_descriptors; i++) {
        const retro_memory_descriptor& d = m->descriptors[i];
        if (d.ptr && d.len && !(d.flags & RETRO_MEMDESC_CONST)) g_memParts.push_back({(uint8_t*)d.ptr + d.offset, d.start, d.select, d.disconnect, d.len});
    }
}
static bool coreIs(std::initializer_list<const char*> names) {
    for (const char* n : names) if (!strcmp(COMET_CORE, n)) return true;
    return false;
}
// The cheat devices each console really had, for the menu. Empty: it never had one (codes and the finder still work).
static const char* cheatDevices() {
    if (coreIs({"pcsx_rearmed", "mupen64plus_next", "sameboy", "lumrift_gb"})) return "GameShark";
    if (coreIs({"mgba", "yabause", "flycast"})) return "GameShark, Action Replay";
    if (coreIs({"snes9x"})) return "Game Genie, Pro Action Replay";
    if (coreIs({"fceumm", "lumrift_nes"})) return "Game Genie";
    if (coreIs({"genesis_plus_gx", "picodrive"})) return "Game Genie, Action Replay";
    return "";
}
static bool isGameBoy() { return coreIs({"sameboy", "lumrift_gb"}); }

static uint8_t* memoryAt(unsigned id, size_t off) {
    uint8_t* mem = (uint8_t*)retro_get_memory_data(id);
    return mem && off < retro_get_memory_size(id) ? mem + off : nullptr;
}
static uint8_t* gameAddress(size_t a) {
    for (const MemPart& d : g_memParts) {
        if (d.select ? (a & d.select) != (d.start & d.select) : a < d.start || a >= d.start + d.len) continue;
        size_t off = a - d.start;
        for (size_t mask = d.disconnect; mask; mask = (mask & (mask - 1)) >> 1) {  // address lines that aren't connected
            const size_t low = (mask - 1) & ~mask;
            off = (off & low) | ((off >> 1) & ~low);
        }
        while (off >= d.len) {  // repeats of the same memory
            size_t top = 1;
            while (top * 2 <= off) top *= 2;
            off -= top;
        }
        return d.ptr + off;
    }
    if (isGameBoy()) return a >= 0xC000 && a < 0xE000 ? memoryAt(RETRO_MEMORY_SYSTEM_RAM, a - 0xC000) : a >= 0xA000 && a < 0xC000 ? memoryAt(RETRO_MEMORY_SAVE_RAM, a - 0xA000) : nullptr;
    if (coreIs({"snes9x"})) {
        const size_t bank = a >> 16, low = a & 0xFFFF;
        if (bank == 0x7E || bank == 0x7F) return memoryAt(RETRO_MEMORY_SYSTEM_RAM, a - 0x7E0000);
        return (bank & 0x7F) <= 0x3F && low < 0x2000 ? memoryAt(RETRO_MEMORY_SYSTEM_RAM, low) : nullptr;
    }
    return memoryAt(RETRO_MEMORY_SYSTEM_RAM, a);
}

static bool hexOf(const std::string& s, unsigned long& out) {
    if (s.empty() || s.size() > 8 || s.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return false;
    out = strtoul(s.c_str(), nullptr, 16);
    return true;
}
// One part of a code, if it's a kind Comet writes itself.
static bool pokeOf(const std::string& code, std::vector<Poke>& out) {
    const bool found = !strncasecmp(code.c_str(), "ram:", 4);
    const std::string t = found ? code.substr(4) : code;
    unsigned long a = 0, v = 0;
    const size_t sep = t.find_first_of(found ? "=" : ":=");
    if (found || (sep != std::string::npos && coreIs({"sameboy", "lumrift_gb", "snes9x", "mgba", "handy", "gw", "np2kai", "tic80"}))) {
        if (sep == std::string::npos || !hexOf(t.substr(0, sep), a) || !hexOf(t.substr(sep + 1), v) || v > 0xFF) return false;
        out.push_back({found, (size_t)a, (uint8_t)v});
        return true;
    }
    if (t.size() != 8 || !hexOf(t, a)) return false;
    if (isGameBoy()) {  // type, value, address (low byte first)
        const unsigned type = a >> 24 & 0xFF, at = (a & 0xFF) << 8 | (a >> 8 & 0xFF);
        if (type > 1 && (type & 0xE0) != 0x80) return false;
        if (at < 0xA000 || at >= 0xE000) return false;
        out.push_back({false, at, (uint8_t)(a >> 16)});
        return true;
    }
    if (coreIs({"snes9x"})) {  // address, value: only for work memory; the emulator does the rest
        const unsigned long at = a >> 8, bank = at >> 16;
        if (bank != 0x7E && bank != 0x7F && !((bank & 0x7F) <= 0x3F && (at & 0xFFFF) < 0x2000)) return false;
        out.push_back({false, (size_t)at, (uint8_t)a});
        return true;
    }
    return false;
}
// Splits "part+part" into what Comet writes and what the emulator gets.
static void readCode(const std::string& code, std::vector<Poke>& pokes, std::string& rest) {
    pokes.clear();
    rest.clear();
    for (size_t p = 0; p <= code.size();) {
        const size_t plus = std::min(code.find('+', p), code.size());
        std::string part = code.substr(p, plus - p);
        while (!part.empty() && part.front() == ' ') part.erase(0, 1);
        while (!part.empty() && part.back() == ' ') part.pop_back();
        if (!part.empty() && !pokeOf(part, pokes)) rest += (rest.empty() ? "" : "+") + part;
        p = plus + 1;
    }
}

// --- the finder: which byte of the game's memory holds your lives, coins or health? --------------
static struct {
    std::vector<uint8_t> before;
    std::vector<uint32_t> hits;
    bool active = false;
    int value = 3;
} FIND;
enum FindOp { FIND_EQUAL, FIND_DOWN, FIND_UP, FIND_SAME, FIND_CHANGED };

static bool findStep(FindOp op) {
    const uint8_t* mem = (const uint8_t*)retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
    const size_t n = mem ? retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM) : 0;
    if (!n) return false;
    const bool fresh = !FIND.active || FIND.before.size() != n;
    if (fresh) {
        FIND.active = true;
        FIND.hits.resize(n);
        for (size_t i = 0; i < n; i++) FIND.hits[i] = (uint32_t)i;
        FIND.before.assign(mem, mem + n);
        if (op != FIND_EQUAL) return true;  // the first look only remembers everything
    }
    FIND.hits.erase(std::remove_if(FIND.hits.begin(), FIND.hits.end(), [&](uint32_t i) {
        const uint8_t now = mem[i], was = FIND.before[i];
        return !(op == FIND_EQUAL ? now == FIND.value : op == FIND_DOWN ? now < was : op == FIND_UP ? now > was : op == FIND_SAME ? now == was : now != was);
    }), FIND.hits.end());
    FIND.before.assign(mem, mem + n);
    return true;
}
