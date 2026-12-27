// Saves made in RetroArch, for systems Lumrift used to play there. Part of comet.cpp.
//
// The first time a game starts without a save of its own in Comet, its RetroArch save is copied over. The emulator is the
// same one, so the file is too. Nothing in RetroArch's folders is changed, and a save Comet already has is never replaced.
// SPDX-License-Identifier: MIT
#pragma once

namespace retroarch {

static std::string setting(const std::string& cfg, const char* key) {  // key = "value"
    const size_t n = strlen(key);
    for (size_t p = 0; p < cfg.size();) {
        const size_t e = std::min(cfg.find('\n', p), cfg.size());
        if (!cfg.compare(p, n, key) && p + n < e && (cfg[p + n] == ' ' || cfg[p + n] == '=')) {
            const size_t a = cfg.find('"', p + n), b = a < e ? cfg.find('"', a + 1) : std::string::npos;
            return b < e ? cfg.substr(a + 1, b - a - 1) : "";
        }
        p = e + 1;
    }
    return "";
}

static bool copyFile(const std::string& from, const std::string& to) {
    std::vector<uint8_t> d;
    return readFile(from, d) && !d.empty() && writeFile(to, d.data(), d.size());
}

// A folder an emulator keeps for itself (arcade high scores and settings, 3DO saves).
static int copyFolder(const std::string& from, const std::string& to, int deep = 0) {
    int n = 0;
    DIR* d = deep < 4 ? opendir(from.c_str()) : nullptr;
    if (!d) return 0;
    std::vector<std::string> names;
    while (dirent* e = readdir(d)) if (e->d_name[0] != '.') names.push_back(e->d_name);
    closedir(d);
    if (!names.empty()) mkdirs(to);
    for (const std::string& name : names) {
        struct stat st;
        const std::string a = from + "/" + name, b = to + "/" + name;
        if (stat(a.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) n += copyFolder(a, b, deep + 1);
        else if (!exists(b) && st.st_size < (16 << 20)) n += copyFile(a, b);
    }
    return n;
}

// BIOS files these systems need, when the player only put them in RetroArch's folder.
static void bringBios(const std::string& root, const std::string& cfg) {
    static const struct { const char* core; const char* file; } NEEDS[] = {
        {"yabause", "saturn_bios.bin"}, {"yabause", "sega_101.bin"}, {"yabause", "mpr-17933.bin"},
        {"opera", "panafz1.bin"}, {"opera", "panafz1-kanji.bin"}, {"opera", "panafz10.bin"}, {"opera", "panafz10-norsa.bin"}, {"opera", "panafz10e-anvil.bin"},
        {"opera", "panafz10e-anvil-norsa.bin"}, {"opera", "goldstar.bin"}, {"opera", "sanyotry.bin"}, {"opera", "3do_arcade_saot.bin"},
        {"fbneo", "neogeo.zip"}, {"fbneo", "neocdz.zip"}, {"fbneo", "pgm.zip"}, {"prosystem", "7800 BIOS (U).rom"}, {"prosystem", "7800 BIOS (E).rom"}};
    std::string own = setting(cfg, "system_directory");
    if (!own.empty() && own[0] == '/') own = "sdmc:" + own;
    for (auto& b : NEEDS) {
        if (strcmp(b.core, COMET_CORE) || exists(P.systemDir + "/" + b.file)) continue;
        for (const std::string& d : {std::string(SD(own)), root + "/system", root + "/cores/system"})
            if (d.size() > 6 && exists(d + "/" + b.file)) { mkdirs(P.systemDir); copyFile(d + "/" + b.file, P.systemDir + "/" + b.file); break; }
    }
}

// Before the emulator starts: some read their saves as soon as they load a game. How many files came over.
static int bringSaves(const std::string& game) {
    const std::string root = SD("sdmc:/retroarch");
    if (!exists(root) || g_netGuest) return 0;
    std::vector<uint8_t> raw;
    readFile(root + "/retroarch.cfg", raw);
    const std::string cfg(raw.begin(), raw.end());

    bringBios(root, cfg);

    // Where RetroArch puts saves: a folder of the player's choice or one of its own, then, by its settings, a folder
    // named after the emulator, after the game's folder, or both.
    std::vector<std::string> tops = {root + "/cores/savefiles", root + "/saves"};  // the Switch's own default first
    std::string own = setting(cfg, "savefile_directory");
    if (!own.empty() && own != "default") {
        if (own[0] == '/') own = "sdmc:" + own;
        while (own.size() > 6 && own.back() == '/') own.pop_back();
        tops.insert(tops.begin(), SD(own));
    }
    const size_t slash = game.find_last_of('/');
    const std::string folder = slash == std::string::npos ? "" : game.substr(0, slash);
    const std::string content = folder.substr(folder.find_last_of('/') + 1), core = P.sys.library_name ? P.sys.library_name : "";
    std::vector<std::string> dirs;
    for (const std::string& t : tops)
        for (const std::string& s : {"/" + core, "/" + content + "/" + core, "/" + content, std::string()}) dirs.push_back(t + s);
    if (setting(cfg, "savefiles_in_content_dir") == "true") dirs.push_back(folder);

    int n = 0;
    const std::string mine = sramPath();
    if (!exists(mine)) {
        std::string best;  // the newest, if there's more than one
        time_t when = 0;
        for (const std::string& d : dirs) {
            struct stat st;
            const std::string p = d + "/" + P.gameBase + ".srm";
            if (p != mine && stat(p.c_str(), &st) == 0 && st.st_size > 0 && (best.empty() || st.st_mtime > when)) { best = p; when = st.st_mtime; }
        }
        if (!best.empty() && copyFile(best, mine)) { n++; logLine("save brought over from %s", best.c_str()); }
    }
    static const struct { const char* core; const char* folder; } KEEPS[] = {{"fbneo", "fbneo"}, {"mame2003_plus", "mame2003-plus"}, {"opera", "opera"}};
    for (auto& k : KEEPS) {
        const std::string done = P.saveDir + "/.from-retroarch";
        if (strcmp(k.core, COMET_CORE) || exists(done)) continue;
        int f = 0;
        for (const std::string& d : dirs) f += copyFolder(d + "/" + k.folder, P.saveDir + "/" + k.folder);
        writeFile(done, "", 0);  // once: later on, Comet's are the newer ones
        if (f) logLine("%d save file(s) brought over from RetroArch's %s folder", f, k.folder);
        n += f;
    }
    return n;
}

}  // namespace retroarch
