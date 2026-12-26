// SPDX-License-Identifier: MIT
#include "achievements.h"

#ifdef COMET_PC
#include "pc/switch_pc.h"
#else
#include <switch.h>
#define SD(p) (p)
#endif
#include <curl/curl.h>
#include "libretro.h"
#ifdef COMET_PC
#include "pc/core_dl.h"
#define COMET_PLATFORM "Windows"
#else
#define COMET_PLATFORM "Nintendo Switch"
#endif
#include "rc_client.h"
#include "rc_libretro.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

namespace ra {
namespace {

rc_client_t* client = nullptr;
rc_libretro_memory_regions_t memory{};
std::atomic<bool> memoryReady{false}, gameLoaded{false};
std::atomic<int> inFlight{0};
uint32_t consoleId = 0;

bool haveMap = false;
retro_memory_map mapCopy{};
std::vector<retro_memory_descriptor> descriptors;

struct Message { std::string title, detail; bool big; };
std::mutex msgMu;
std::deque<Message> messages;

void push(const std::string& title, const std::string& detail, bool big = false) {
    std::lock_guard<std::mutex> l(msgMu);
    messages.push_back({title, detail, big});
}

#define INI SD("sdmc:/config/lumrift/retroachievements.ini")
#define CA SD("sdmc:/config/lumrift/cacert.pem")

std::string iniValue(const std::string& key) {
    FILE* f = fopen(INI, "r");
    if (!f) return "";
    char line[512];
    std::string out;
    while (fgets(line, sizeof(line), f)) {
        std::string l = line;
        size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        std::string k = l.substr(0, eq), v = l.substr(eq + 1);
        while (!k.empty() && isspace((unsigned char)k.back())) k.pop_back();
        while (!v.empty() && isspace((unsigned char)v.front())) v.erase(0, 1);
        while (!v.empty() && isspace((unsigned char)v.back())) v.pop_back();
        if (k == key) out = v;
    }
    fclose(f);
    return out;
}

// --- memory -----------------------------------------------------------------------------------
void coreMemoryInfo(uint32_t id, rc_libretro_core_memory_info_t* info) {
    info->data = (uint8_t*)retro_get_memory_data(id);
    info->size = retro_get_memory_size(id);
}

// Only ever called on the game's own thread, between frames (rc_client_set_allow_background_memory_reads): asking the
// emulator for its memory from a network thread can catch it mid-frame (N64 crashed). rcheevos first reads while it's
// still loading the game, to check every address: an achievement whose address gives nothing is switched off for good,
// so the memory has to be there from that very first read.
uint32_t readMemory(uint32_t address, uint8_t* buffer, uint32_t n, rc_client_t* c) {
    if (!memoryReady) {
        const rc_client_game_t* g = rc_client_get_game_info(c);
        if (!g) return 0;
        consoleId = g->console_id;
        rc_libretro_memory_init(&memory, haveMap ? &mapCopy : nullptr, coreMemoryInfo, consoleId);
        memoryReady = true;
    }
    return rc_libretro_memory_read(&memory, address, buffer, n);
}

// --- network: one short-lived thread per request, so the game never waits on the server -------
size_t toString(void* p, size_t s, size_t n, void* u) {
    ((std::string*)u)->append((char*)p, s * n);
    return s * n;
}

void serverCall(const rc_api_request_t* req, rc_client_server_callback_t done, void* data, rc_client_t* c) {
    std::string url = req->url ? req->url : "";
    std::string post = req->post_data ? req->post_data : "";
    std::string type = req->content_type ? req->content_type : "application/x-www-form-urlencoded";
    char clause[128] = "";
    rc_client_get_user_agent_clause(c, clause, sizeof(clause));
    std::string agent = std::string("LumriftComet/") + COMET_VERSION + " (" COMET_PLATFORM "; " + COMET_CORE + ") " + clause;
    bool hasPost = req->post_data != nullptr;
    inFlight++;
    std::thread([=] {
        std::string body;
        long code = 0;
        CURL* h = curl_easy_init();
        if (h) {
            struct curl_slist* hl = curl_slist_append(nullptr, ("Content-Type: " + type).c_str());
            curl_easy_setopt(h, CURLOPT_URL, url.c_str());
            curl_easy_setopt(h, CURLOPT_USERAGENT, agent.c_str());
            curl_easy_setopt(h, CURLOPT_HTTPHEADER, hl);
            curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
            curl_easy_setopt(h, CURLOPT_TIMEOUT, 30L);
            curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
            FILE* ca = fopen(CA, "r");
            if (ca) { fclose(ca); curl_easy_setopt(h, CURLOPT_CAINFO, CA); }
            if (hasPost) {
                curl_easy_setopt(h, CURLOPT_POSTFIELDS, post.c_str());
                curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, (long)post.size());
            }
            curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, toString);
            curl_easy_setopt(h, CURLOPT_WRITEDATA, &body);
            if (curl_easy_perform(h) == CURLE_OK) curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
            curl_slist_free_all(hl);
            curl_easy_cleanup(h);
        }
        rc_api_server_response_t r{};
        r.body = body.c_str();
        r.body_length = body.size();
        // No answer at all: tell rcheevos to try again later (unlocks are queued, not lost).
        r.http_status_code = code ? (int)code : RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
        done(&r, data);
        inFlight--;
    }).detach();
}

// --- events -----------------------------------------------------------------------------------
void onEvent(const rc_client_event_t* e, rc_client_t*) {
    switch (e->type) {
        case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
            push(std::string("Achievement unlocked: ") + e->achievement->title,
                 std::string(e->achievement->description) + "  ·  " + std::to_string(e->achievement->points) + " points", true);
            break;
        case RC_CLIENT_EVENT_GAME_COMPLETED: push("Every achievement unlocked!", "Mastered on RetroAchievements", true); break;
        case RC_CLIENT_EVENT_SERVER_ERROR:
            if (e->server_error && e->server_error->error_message) push("RetroAchievements", e->server_error->error_message);
            break;
        case RC_CLIENT_EVENT_DISCONNECTED: push("RetroAchievements offline", "Unlocks will be sent when you're back online"); break;
        case RC_CLIENT_EVENT_RECONNECTED: push("RetroAchievements back online", ""); break;
        default: break;
    }
}

void onGameLoaded(int result, const char* error, rc_client_t* c, void*) {
    if (result == RC_NO_GAME_LOADED) return;  // not in RetroAchievements' list: stay quiet
    if (result != RC_OK) {
        push("RetroAchievements", error ? error : "Couldn't load this game's achievements");
        return;
    }
    const rc_client_game_t* g = rc_client_get_game_info(c);
    gameLoaded = true;
    rc_client_user_game_summary_t s{};
    rc_client_get_user_game_summary(c, &s);
    if (s.num_core_achievements)
        push(g && g->title ? g->title : "RetroAchievements",
             std::to_string(s.num_unlocked_achievements) + " of " + std::to_string(s.num_core_achievements) +
                 " achievements unlocked  ·  softcore");
}

struct LoadArgs { std::string path; std::vector<uint8_t> data; uint32_t console; };
LoadArgs pending;

void onLogin(int result, const char* error, rc_client_t* c, void*) {
    if (result != RC_OK) {
        push("RetroAchievements sign-in failed", error ? error : "Sign in again in Lumrift's Settings");
        return;
    }
    rc_client_begin_identify_and_load_game(c, pending.console, pending.data.empty() ? pending.path.c_str() : nullptr,
                                           pending.data.empty() ? nullptr : pending.data.data(), pending.data.size(),
                                           onGameLoaded, nullptr);
}

// Which RetroAchievements console a game is, from the core and the file type.
uint32_t consoleFor(const std::string& ext) {
    std::string core = COMET_CORE;
    if (core == "fceumm") return RC_CONSOLE_NINTENDO;
    if (core == "pcsx_rearmed") return RC_CONSOLE_PLAYSTATION;
    if (core == "mupen64plus_next") return RC_CONSOLE_NINTENDO_64;
    if (core == "ppsspp") return RC_CONSOLE_PSP;
    if (core == "flycast") return RC_CONSOLE_DREAMCAST;
    if (core == "stella2014") return RC_CONSOLE_ATARI_2600;
    if (core == "mednafen_ngp") return RC_CONSOLE_NEOGEO_POCKET;
    if (core == "mednafen_wswan") return RC_CONSOLE_WONDERSWAN;
    if (core == "mednafen_pce_fast") return ext == "cue" || ext == "chd" || ext == "ccd" ? RC_CONSOLE_PC_ENGINE_CD : RC_CONSOLE_PC_ENGINE;
    if (ext == "sms") return RC_CONSOLE_MASTER_SYSTEM;
    if (ext == "gg") return RC_CONSOLE_GAME_GEAR;
    if (ext == "32x") return RC_CONSOLE_SEGA_32X;
    if (ext == "cue" || ext == "chd" || ext == "iso") return RC_CONSOLE_SEGA_CD;
    if (ext == "md" || ext == "gen" || ext == "smd" || ext == "bin") return RC_CONSOLE_MEGA_DRIVE;
    return RC_CONSOLE_UNKNOWN;
}

}  // namespace

void setMemoryMap(const retro_memory_map* map) {
    if (!map || !map->descriptors) return;
    descriptors.assign(map->descriptors, map->descriptors + map->num_descriptors);
    mapCopy.descriptors = descriptors.data();
    mapCopy.num_descriptors = (unsigned)descriptors.size();
    haveMap = true;
}

void start(const std::string& path, const std::string& ext, const uint8_t* data, size_t size) {
    std::string user = iniValue("user"), token = iniValue("token");
    if (user.empty() || token.empty()) return;  // not signed in: achievements stay off
    socketInitializeDefault();
    curl_global_init(CURL_GLOBAL_DEFAULT);
    client = rc_client_create(readMemory, serverCall);
    if (!client) return;
    rc_client_set_event_handler(client, onEvent);
    rc_client_set_allow_background_memory_reads(client, 0);  // see readMemory
    rc_client_set_hardcore_enabled(client, 0);  // softcore: save states, rewind and cheats stay available
    pending.path = path;
    pending.console = consoleFor(ext);
    if (data && size) pending.data.assign(data, data + size);
    rc_client_begin_login_with_token(client, user.c_str(), token.c_str(), onLogin, nullptr);
}

void frame() {
    if (!client) return;
    rc_client_do_frame(client);
}

void idle() {
    if (client) rc_client_idle(client);
}

void reset() {
    if (client && gameLoaded) rc_client_reset(client);
}

void shutdown() {
    if (!client) return;
    // An unlock may still be on its way to the server: give it a few seconds.
    for (int i = 0; i < 50 && inFlight > 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (inFlight == 0) {
        rc_client_destroy(client);
        if (memoryReady) rc_libretro_memory_destroy(&memory);
    }
    client = nullptr;
    memoryReady = false;
    if (inFlight == 0) {
        curl_global_cleanup();
        socketExit();
    }
}

bool active() { return client && gameLoaded; }
bool signedIn() { return client != nullptr; }

std::string summary() {
    if (!active()) return "";
    rc_client_user_game_summary_t s{};
    rc_client_get_user_game_summary(client, &s);
    return std::to_string(s.num_unlocked_achievements) + " of " + std::to_string(s.num_core_achievements);
}

bool hasMessage() {
    std::lock_guard<std::mutex> l(msgMu);
    return !messages.empty();
}

bool popMessage(std::string& title, std::string& detail, bool& big) {
    std::lock_guard<std::mutex> l(msgMu);
    if (messages.empty()) return false;
    title = messages.front().title;
    detail = messages.front().detail;
    big = messages.front().big;
    messages.pop_front();
    return true;
}

std::vector<Entry> list() {
    std::vector<Entry> out;
    if (!active()) return out;
    rc_client_achievement_list_t* l =
        rc_client_create_achievement_list(client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
    if (!l) return out;
    for (uint32_t b = 0; b < l->num_buckets; b++)
        for (uint32_t i = 0; i < l->buckets[b].num_achievements; i++) {
            const rc_client_achievement_t* a = l->buckets[b].achievements[i];
            out.push_back({a->title ? a->title : "", a->description ? a->description : "", a->points,
                           a->unlocked != RC_CLIENT_ACHIEVEMENT_UNLOCKED_NONE});
        }
    rc_client_destroy_achievement_list(l);
    return out;
}

}  // namespace ra
