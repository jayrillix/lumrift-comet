// Riftplay (see riftplay.h for how it works).
// SPDX-License-Identifier: MIT
#include "riftplay.h"

#include <curl/curl.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <thread>

#ifdef COMET_PC
#include "pc/switch_pc.h"
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef int socklen_t;
#define CLOSESOCK closesocket
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#define CLOSESOCK close
#endif
#else
#include <switch.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#define CLOSESOCK close
#define SD(p) (p)
#endif

namespace riftplay {
namespace {

// --- settings ----------------------------------------------------------------------------------
const int RING = 1024;                  // frames of buttons kept (both players)
const int RESEND = 24;                  // each button packet repeats this many unconfirmed frames
const uint32_t PUNCH_FOR_MS = 12000;    // how long to try for a direct path
const uint32_t DIRECT_LOST_MS = 2500;   // nothing heard directly for this long: back to the room
const uint32_t JOIN_WAIT_MS = 3 * 60 * 1000;  // the friend has this long to arrive
const uint32_t GONE_MS = 15000;         // mid-game, the friend silent this long: they're gone
const size_t CHUNK = 192 * 1024;        // state pieces through the room (it takes up to 1 MB a message)
const char* STUN_SERVERS[][2] = {{"stun.cloudflare.com", "3478"}, {"stun.l.google.com", "19302"}};

uint32_t nowMs() {
    using namespace std::chrono;
    static const steady_clock::time_point t0 = steady_clock::now();
    return (uint32_t)duration_cast<milliseconds>(steady_clock::now() - t0).count();
}

void put32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; i++) s += (char)(v >> (8 * i));
}
uint32_t get32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

std::string addrText(const sockaddr_in& a) {
    char b[64];
    inet_ntop(AF_INET, &a.sin_addr, b, sizeof b);
    return std::string(b) + ":" + std::to_string(ntohs(a.sin_port));
}
bool parseAddr(const std::string& t, sockaddr_in& a) {
    size_t c = t.rfind(':');
    if (c == std::string::npos) return false;
    a = sockaddr_in{};
    a.sin_family = AF_INET;
    int port = atoi(t.c_str() + c + 1);
    if (port <= 0 || port > 65535 || inet_pton(AF_INET, t.substr(0, c).c_str(), &a.sin_addr) != 1) return false;
    a.sin_port = htons((uint16_t)port);
    return true;
}
bool sameAddr(const sockaddr_in& a, const sockaddr_in& b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

void nonBlocking(int s) {
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
}

bool resolve(const char* host, const char* port, sockaddr_in& out) {
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res) return false;
    out = *(sockaddr_in*)res->ai_addr;
    freeaddrinfo(res);
    return true;
}

// This device's address on the home network (the route out picks it; nothing is sent).
std::string lanIp() {
    int s = (int)socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return "";
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    inet_pton(AF_INET, "1.1.1.1", &to.sin_addr);
    std::string ip;
    if (connect(s, (sockaddr*)&to, sizeof to) == 0) {
        sockaddr_in me{};
        socklen_t len = sizeof me;
        if (getsockname(s, (sockaddr*)&me, &len) == 0) {
            char b[64];
            inet_ntop(AF_INET, &me.sin_addr, b, sizeof b);
            ip = b;
        }
    }
    CLOSESOCK(s);
#ifndef COMET_PC
    if (ip.empty() || ip == "0.0.0.0") {  // the Switch's own answer
        in_addr a;
        a.s_addr = (in_addr_t)gethostid();
        if (a.s_addr && a.s_addr != htonl(INADDR_LOOPBACK)) ip = inet_ntoa(a);
    }
#endif
    return ip == "0.0.0.0" ? "" : ip;
}

std::string caFile() {
    std::string ca = SD("sdmc:/config/lumrift/cacert.pem");
    FILE* f = fopen(ca.c_str(), "r");
    if (!f) return "";
    fclose(f);
    return ca;
}

// --- the room: a WebSocket to lumrift.com, over curl's TLS ---------------------------------------
struct Room {
    CURL* c = nullptr;
    std::string in;        // bytes received, not yet a whole message
    std::string frag;      // a message arriving in pieces
    std::mt19937 rng{std::random_device{}()};
    bool open = false;

    bool sendRaw(const std::string& d) {
        size_t off = 0;
        uint32_t t0 = nowMs();
        while (off < d.size()) {
            size_t n = 0;
            CURLcode rc = curl_easy_send(c, d.data() + off, d.size() - off, &n);
            if (rc == CURLE_AGAIN) {
                if (nowMs() - t0 > 20000) return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            if (rc != CURLE_OK) return false;
            off += n;
        }
        return true;
    }

    bool connect(const std::string& url, std::string& err) {
        // wss://host/path?query
        std::string rest = url.substr(url.find("://") + 3);
        size_t slash = rest.find('/');
        std::string host = rest.substr(0, slash), path = slash == std::string::npos ? "/" : rest.substr(slash);
        c = curl_easy_init();
        if (!c) { err = "Couldn't start the connection"; return false; }
        curl_easy_setopt(c, CURLOPT_URL, ("https://" + host + path).c_str());
        curl_easy_setopt(c, CURLOPT_CONNECT_ONLY, 1L);
        curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
        std::string ca = caFile();
        if (!ca.empty()) curl_easy_setopt(c, CURLOPT_CAINFO, ca.c_str());
        if (curl_easy_perform(c) != CURLE_OK) { err = "Couldn't reach lumrift.com. Check the internet connection"; return false; }
        static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string key;
        for (int i = 0; i < 21; i++) key += B64[rng() % 64];
        key += "Q==";  // 16 random bytes in base64 end like this
        std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host +
                          "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " + key +
                          "\r\nUser-Agent: LumriftComet-Riftplay\r\n\r\n";
        if (!sendRaw(req)) { err = "Couldn't reach lumrift.com"; return false; }
        uint32_t t0 = nowMs();
        while (nowMs() - t0 < 10000) {
            pump();
            size_t end = in.find("\r\n\r\n");
            if (end == std::string::npos) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            std::string head = in.substr(0, end);
            in.erase(0, end + 4);
            if (head.find(" 101") == std::string::npos) {
                err = head.find(" 403") != std::string::npos ? "This Riftplay invite has run out. Send a new one from Lumrift"
                    : head.find(" 404") != std::string::npos ? "This Riftplay room is gone. Send a new invite from Lumrift"
                    : "lumrift.com didn't let Riftplay in right now. Try again in a moment";
                return false;
            }
            open = true;
            return true;
        }
        err = "lumrift.com didn't answer";
        return false;
    }

    // Reads whatever has arrived; false once the connection is closed.
    bool pump() {
        char buf[16384];
        while (true) {
            size_t n = 0;
            CURLcode rc = curl_easy_recv(c, buf, sizeof buf, &n);
            if (rc == CURLE_AGAIN) return true;
            if (rc != CURLE_OK || n == 0) { open = false; return false; }
            in.append(buf, n);
        }
    }

    // The next whole message, if there is one.
    bool next(std::string& msg) {
        while (in.size() >= 2) {
            const uint8_t* p = (const uint8_t*)in.data();
            bool fin = p[0] & 0x80;
            int op = p[0] & 0x0f;
            uint64_t len = p[1] & 0x7f;
            size_t h = 2;
            if (len == 126) {
                if (in.size() < 4) return false;
                len = (uint64_t)p[2] << 8 | p[3];
                h = 4;
            } else if (len == 127) {
                if (in.size() < 10) return false;
                len = 0;
                for (int i = 0; i < 8; i++) len = len << 8 | p[2 + i];
                h = 10;
            }
            bool masked = p[1] & 0x80;
            size_t mk = h;
            if (masked) h += 4;
            if (len > 8u * 1024 * 1024) { open = false; return false; }  // never this big
            if (in.size() < h + len) return false;
            std::string data = in.substr(h, (size_t)len);
            if (masked)
                for (size_t i = 0; i < data.size(); i++) data[i] ^= in[mk + i % 4];
            in.erase(0, h + (size_t)len);
            if (op == 8) { open = false; return false; }               // closed
            if (op == 9) { send(data, 0xA); continue; }                // ping: pong
            if (op == 0xA) continue;
            if (op == 0) frag += data;
            else frag = data;
            if (!fin) continue;
            msg.swap(frag);
            frag.clear();
            return true;
        }
        return false;
    }

    bool send(const std::string& data, int op = 2) {
        if (!c || !open) return false;
        std::string f;
        f += (char)(0x80 | op);
        size_t n = data.size();
        if (n < 126) f += (char)(0x80 | n);
        else if (n < 65536) { f += (char)(0x80 | 126); f += (char)(n >> 8); f += (char)n; }
        else { f += (char)(0x80 | 127); for (int i = 7; i >= 0; i--) f += (char)((uint64_t)n >> (8 * i)); }
        uint8_t m[4];
        for (uint8_t& b : m) b = (uint8_t)rng();
        f.append((const char*)m, 4);
        size_t at = f.size();
        f += data;
        for (size_t i = 0; i < n; i++) f[at + i] ^= m[i % 4];
        return sendRaw(f);
    }

    void close() {
        if (c) {
            if (open) send("", 8);
            curl_easy_cleanup(c);
        }
        c = nullptr;
        open = false;
    }
};

// --- UPnP: ask the router to open the port (most home routers allow it) --------------------------
struct Upnp {
    std::string control, service;  // where to ask, and which kind of router service
    std::string lan;
    int port = 0;
    bool mapped = false;
};
Upnp g_upnp;

size_t toString(char* p, size_t s, size_t n, void* ud) {
    std::string* out = (std::string*)ud;
    if (out->size() < 256 * 1024) out->append(p, s * n);
    return s * n;
}

std::string httpGet(const std::string& url, const std::string& soapAction = "", const std::string& body = "") {
    std::string out;
    CURL* c = curl_easy_init();
    if (!c) return out;
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 2L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 3L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, toString);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &out);
    struct curl_slist* hl = nullptr;
    if (!soapAction.empty()) {
        hl = curl_slist_append(hl, "Content-Type: text/xml; charset=\"utf-8\"");
        hl = curl_slist_append(hl, ("SOAPAction: \"" + soapAction + "\"").c_str());
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, hl);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)body.size());
    }
    long code = 0;
    if (curl_easy_perform(c) != CURLE_OK || (curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code), code != 200)) out.clear();
    if (hl) curl_slist_free_all(hl);
    curl_easy_cleanup(c);
    return out;
}

std::string between(const std::string& s, const std::string& a, const std::string& b, size_t from = 0) {
    size_t i = s.find(a, from);
    if (i == std::string::npos) return "";
    i += a.size();
    size_t j = s.find(b, i);
    return j == std::string::npos ? "" : s.substr(i, j - i);
}

std::string soap(const std::string& action, const std::string& args) {
    std::string body = "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                       "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:" + action + " xmlns:u=\"" +
                       g_upnp.service + "\">" + args + "</u:" + action + "></s:Body></s:Envelope>";
    return httpGet(g_upnp.control, g_upnp.service + "#" + action, body);
}

// Finds the router, opens the port for 2 hours, and gives the address the internet reaches it at.
std::string upnpOpen(int port, const std::string& lan) {
    int s = (int)socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return "";
    nonBlocking(s);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(1900);
    inet_pton(AF_INET, "239.255.255.250", &to.sin_addr);
    std::string location;
    for (const char* st : {"urn:schemas-upnp-org:device:InternetGatewayDevice:1", "urn:schemas-upnp-org:service:WANIPConnection:1"}) {
        std::string q = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\nST: ") + st + "\r\n\r\n";
        sendto(s, q.data(), (int)q.size(), 0, (sockaddr*)&to, sizeof to);
    }
    uint32_t t0 = nowMs();
    while (location.empty() && nowMs() - t0 < 2000) {
        char buf[2048];
        int n = (int)recv(s, buf, sizeof buf - 1, 0);
        if (n <= 0) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
        buf[n] = 0;
        std::string r = buf, low = r;
        std::transform(low.begin(), low.end(), low.begin(), ::tolower);
        size_t i = low.find("\nlocation:");
        if (i == std::string::npos) continue;
        size_t e = r.find("\r", i);
        location = r.substr(i + 10, e == std::string::npos ? std::string::npos : e - i - 10);
        location.erase(0, location.find_first_not_of(' '));
    }
    CLOSESOCK(s);
    if (location.rfind("http://", 0) != 0) return "";
    std::string desc = httpGet(location);
    if (desc.empty()) return "";
    for (const char* kind : {"urn:schemas-upnp-org:service:WANIPConnection:2", "urn:schemas-upnp-org:service:WANIPConnection:1",
                             "urn:schemas-upnp-org:service:WANPPPConnection:1"}) {
        size_t at = desc.find(std::string(">") + kind + "<");
        if (at == std::string::npos) continue;
        std::string ctl = between(desc, "<controlURL>", "</controlURL>", at);
        if (ctl.empty()) continue;
        std::string base = location.substr(0, location.find('/', 7));
        g_upnp.control = ctl.rfind("http", 0) == 0 ? ctl : base + (ctl[0] == '/' ? "" : "/") + ctl;
        g_upnp.service = kind;
        break;
    }
    if (g_upnp.control.empty()) return "";
    std::string p = std::to_string(port);
    std::string r = soap("AddPortMapping",
                         "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + p + "</NewExternalPort><NewProtocol>UDP</NewProtocol>"
                         "<NewInternalPort>" + p + "</NewInternalPort><NewInternalClient>" + lan + "</NewInternalClient>"
                         "<NewEnabled>1</NewEnabled><NewPortMappingDescription>Lumrift Riftplay</NewPortMappingDescription>"
                         "<NewLeaseDuration>7200</NewLeaseDuration>");
    if (r.empty()) return "";
    g_upnp.mapped = true;
    g_upnp.port = port;
    std::string ext = between(soap("GetExternalIPAddress", ""), "<NewExternalIPAddress>", "</NewExternalIPAddress>");
    sockaddr_in a;
    if (ext.empty() || !parseAddr(ext + ":" + p, a)) return "";
    return ext + ":" + p;
}

void upnpClose() {
    if (!g_upnp.mapped) return;
    soap("DeletePortMapping", "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(g_upnp.port) +
                                  "</NewExternalPort><NewProtocol>UDP</NewProtocol>");
    g_upnp.mapped = false;
}

// --- shared state (the network thread and the game) ---------------------------------------------
std::mutex g_mu;
std::thread g_th, g_upnpTh;
std::atomic<bool> g_run{false};
bool g_active = false, g_host = false, g_playing = false;
std::string g_friend, g_url;
uint8_t g_nonce[8];                       // from the room's name: both know it, strangers don't

// Starting
bool g_friendHere = false, g_selfReady = false, g_askSent = false, g_stateWanted = false;
bool g_stateSent = false, g_stateIn = false, g_startSent = false;
std::string g_stateBuf, g_options;        // friend: the host's state (compressed) as it arrives
uint32_t g_stateRaw = 0, g_stateSize = 0;
std::vector<uint8_t> g_stateOut;          // host: to send
std::string g_optionsOut;
uint32_t g_waitSince = 0;

// Same emulator on both sides ("repo@commit" of its core, or its name and version)
std::string g_coreId, g_theirCoreId;
bool g_versionOk = false;

// Staying in sync: both hash the game's memory every HASH_EVERY frames and compare. If the games
// drift apart (it can happen between a Switch and a PC), the host sends its game again ("epoch":
// each fresh start has its own number, so leftovers from before are ignored).
const uint32_t HASH_EVERY = 180;
uint8_t g_epoch = 0;
std::map<uint32_t, uint32_t> g_myHash, g_theirHash;
int g_resyncs = 0;
uint32_t g_resyncWindow = 0;

// Playing
riftplay::Pad g_mine[RING], g_theirs[RING];
uint32_t g_nextMine = 0;     // frames of my buttons decided
uint32_t g_haveTheirs = 0;   // frames of the friend's buttons here (all before it)
uint32_t g_theyHave = 0;     // frames of mine the friend has confirmed
uint32_t g_cur = 0;          // the next frame to run
int g_delay = 3;             // my buttons count this many frames later (time for them to travel)
uint32_t g_heard = 0;        // last time anything came from the friend
uint32_t g_stallSince = 0;
bool g_buttonsChanged = false;

// Paths
int g_udp = -1;
sockaddr_in g_stun[2];
bool g_stunOk[2] = {false, false};
std::vector<std::string> g_myAddrs;
std::vector<sockaddr_in> g_theirAddrs;
bool g_direct = false;
sockaddr_in g_peer{};
uint32_t g_lastDirect = 0, g_punchStart = 0;
int g_rtt = 0;               // round trip in ms, measured
bool g_addrsChanged = false;

std::deque<std::string> g_messages, g_roomOut;
std::string g_endWhy;

void say(const std::string& m) { g_messages.push_back(m); }

void addMyAddr(const std::string& a) {
    if (a.empty() || std::find(g_myAddrs.begin(), g_myAddrs.end(), a) != g_myAddrs.end()) return;
    g_myAddrs.push_back(a);
    g_addrsChanged = true;
}

// Riftplay ends; the game goes on for this player alone.
void endLocked(const std::string& why) {
    if (!g_active) return;
    g_active = false;
    g_playing = false;
    say(why);
}

// --- messages between the two Comets ---------------------------------------------------------------
// I buttons: first frame (4), count (1), count x 10 bytes, frames of yours I have (4)
// P/Q ping and its answer (4: time) · C addresses, text "ip:port ip:port"
// A friend ready for the state · Z state coming: raw size, compressed size, options text
// S a piece of the state: offset (4), bytes · R friend loaded it, start · B leaving
// Over the direct path only: H hello and K its answer, each with the room's 8 bytes and the role.
// From the room itself: J the other player is here, L they left, x a message from lumrift.com.

std::string buttonsPacket() {
    uint32_t from = std::max(g_theyHave, g_nextMine > (uint32_t)RESEND ? g_nextMine - RESEND : 0u);
    uint32_t n = std::min<uint32_t>(g_nextMine - from, 255);
    std::string m = "I";
    m += (char)g_epoch;
    put32(m, from);
    m += (char)n;
    for (uint32_t f = from; f < from + n; f++) {
        const riftplay::Pad& p = g_mine[f % RING];
        m += (char)p.mask;
        m += (char)(p.mask >> 8);
        for (int a = 0; a < 4; a++) { m += (char)p.ax[a]; m += (char)((uint16_t)p.ax[a] >> 8); }
    }
    put32(m, g_haveTheirs);
    return m;
}

void sendDirect(const std::string& m) {
    if (g_udp >= 0) sendto(g_udp, m.data(), (int)m.size(), 0, (sockaddr*)&g_peer, sizeof g_peer);
}

// Buttons and pings go directly when that works, through the room otherwise.
void sendFast(const std::string& m) {
    if (g_direct) sendDirect(m);
    else g_roomOut.push_back(m);
}

// My buttons start a few frames late: the time they need to reach the friend (measured while the
// game was sent; a direct path needs less). Both players count frames from 0, from the moment the
// friend has loaded the host's game; buttons that arrive early just wait.
void startPlaying() {
    int oneWay = (g_rtt ? g_rtt : 80) / 2;
    g_delay = std::clamp(oneWay / 16 + 2, 2, 10);
    for (int f = 0; f < g_delay; f++) g_mine[g_nextMine++ % RING] = riftplay::Pad{};
    g_buttonsChanged = true;
    g_playing = true;
    g_heard = nowMs();
}

// A fresh start of lockstep (the first, or after getting back in sync).
void resetFrames() {
    g_cur = g_nextMine = g_haveTheirs = g_theyHave = 0;
    g_myHash.clear();
    g_theirHash.clear();
    g_stallSince = 0;
}

// The games no longer match: the host sends its game again (the friend asks the host to).
void outOfSync() {
    if (!g_playing) return;
    uint32_t now = nowMs();
    if (!g_resyncWindow || now - g_resyncWindow > 5 * 60000) { g_resyncWindow = now; g_resyncs = 0; }
    if (++g_resyncs > 4) {
        endLocked("Riftplay: this game keeps drifting apart between your two devices. You're playing on your own now");
        return;
    }
    if (g_host) {
        g_epoch++;
        g_playing = false;
        resetFrames();
        g_stateWanted = true;
        g_stateSent = false;
        say("Riftplay: getting back in sync with " + g_friend);
    } else {
        std::string y = "Y";
        y += (char)g_epoch;
        g_roomOut.push_back(y);
    }
}

void compareHashes() {
    for (auto it = g_myHash.begin(); it != g_myHash.end();) {
        auto t = g_theirHash.find(it->first);
        if (t == g_theirHash.end()) { ++it; continue; }
        bool same = t->second == it->second;
        g_theirHash.erase(t);
        it = g_myHash.erase(it);
        if (!same) { outOfSync(); return; }
    }
    while (g_myHash.size() > 64) g_myHash.erase(g_myHash.begin());
    while (g_theirHash.size() > 64) g_theirHash.erase(g_theirHash.begin());
}

// Different versions of an emulator can't play together. Unknown versions (an emulator not from
// Comet's own builds) are let through: the memory check catches games that drift.
bool sameEmulator(const std::string& a, const std::string& b) {
    bool ka = a.find('@') != std::string::npos, kb = b.find('@') != std::string::npos;
    if (ka && kb) return a == b;
    return true;
}

// 3D systems say what they run on ("#switch", "#pc"): those only stay in step on the same kind.
bool sameDevice(const std::string& a, const std::string& b) {
    size_t ka = a.rfind('#'), kb = b.rfind('#');
    return ka == std::string::npos || kb == std::string::npos || a.compare(ka, std::string::npos, b, kb, std::string::npos) == 0;
}

const uint32_t STATE_MOST = 256u << 20;  // no emulator's state is near this; a bigger one is a mistake

void handle(const std::string& m, bool direct) {
    if (m.empty()) return;
    const uint8_t* p = (const uint8_t*)m.data();
    g_heard = nowMs();
    switch (m[0]) {
    case 'J':
        if (!g_friendHere) say(g_friend + " joined");
        g_friendHere = true;
        g_addrsChanged = !g_myAddrs.empty();  // tell them where to find us
        g_askSent = false;                     // a friend who joined again asks again
        g_roomOut.push_back("V" + g_coreId);
        break;
    case 'V':
        g_theirCoreId = m.substr(1);
        if (!sameDevice(g_coreId, g_theirCoreId)) {
            g_roomOut.push_back("V" + g_coreId);  // so they see it too
            endLocked("Riftplay: 3D systems play together on two Switches or two PCs, and " + g_friend + " is on the other kind. 2D systems work between both");
        } else if (!sameEmulator(g_coreId, g_theirCoreId)) {
            g_roomOut.push_back("V" + g_coreId);  // so they see it too
            endLocked("Riftplay: you and " + g_friend + " have different versions of this emulator. Update Comet in the Store on both, then try again");
        } else {
            if (!g_versionOk && !g_host) g_roomOut.push_back("V" + g_coreId);  // the host hears ours too
            g_versionOk = true;
        }
        break;
    case 'Y':
        if (g_host && g_playing && m.size() >= 2 && (uint8_t)m[1] == g_epoch) outOfSync();
        break;
    case 'D':
        if (m.size() >= 10 && (uint8_t)m[1] == g_epoch && g_playing) {
            g_theirHash[get32(p + 2)] = get32(p + 6);
            compareHashes();
        }
        break;
    case 'L':
        g_friendHere = false;
        if (g_playing || g_stateIn || g_stateSent) endLocked(g_friend + " left. You're playing on your own now");
        break;
    case 'B':
        endLocked(g_friend + " left the game. You're playing on your own now");
        break;
    case 'x':
        g_endWhy = m.substr(1);
        endLocked(g_endWhy);
        break;
    case 'C': {
        std::string t = m.substr(1);
        size_t at = 0;
        while (at < t.size()) {
            size_t sp = t.find(' ', at);
            std::string one = t.substr(at, sp == std::string::npos ? std::string::npos : sp - at);
            at = sp == std::string::npos ? t.size() : sp + 1;
            sockaddr_in a;
            if (!parseAddr(one, a)) continue;
            bool known = false;
            for (auto& b : g_theirAddrs) known |= sameAddr(a, b);
            if (!known && g_theirAddrs.size() < 16) g_theirAddrs.push_back(a);
        }
        if (!g_direct && !g_punchStart) g_punchStart = nowMs();
        break;
    }
    case 'P':
        if (m.size() >= 5) {
            std::string q = "Q" + m.substr(1, 4);
            if (direct) sendDirect(q); else g_roomOut.push_back(q);
        }
        break;
    case 'Q':
        if (m.size() >= 5) {
            int r = (int)(nowMs() - get32(p + 1));
            if (r >= 0 && r < 60000) g_rtt = g_rtt ? (g_rtt * 3 + r) / 4 : r;
        }
        break;
    case 'A':
        if (g_host) g_stateWanted = true, g_stateSent = false;
        break;
    case 'Z':
        if (!g_host && m.size() >= 10 && get32(p + 2) <= STATE_MOST && get32(p + 6) <= STATE_MOST) {
            if ((uint8_t)m[1] != g_epoch || g_playing) {  // the host sends its game again: back in sync
                g_epoch = (uint8_t)m[1];
                g_playing = false;
                g_startSent = false;
                resetFrames();
                say("Riftplay: getting back in sync with " + g_friend);
            }
            g_stateRaw = get32(p + 2);
            g_stateSize = get32(p + 6);
            g_options = m.substr(10);
            g_stateBuf.clear();
            g_stateBuf.reserve(g_stateSize);
        }
        break;
    case 'S':
        if (!g_host && m.size() >= 5 && get32(p + 1) == g_stateBuf.size() && g_stateSize) {
            g_stateBuf.append(m, 5, std::string::npos);
            if (g_stateBuf.size() >= g_stateSize) g_stateIn = true;
        }
        break;
    case 'R':
        if (g_host && !g_playing && g_active && m.size() >= 2 && (uint8_t)m[1] == g_epoch) {
            startPlaying();
            say("Riftplay: playing with " + g_friend + (g_direct ? " (directly)" : ""));
        }
        break;
    case 'I': {
        if (m.size() < 11 || (uint8_t)m[1] != g_epoch) break;  // from before getting back in sync
        p++;
        uint32_t from = get32(p + 1), n = p[5];
        if (m.size() < 7 + n * 10 + 4) break;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t f = from + i;
            if (f < g_haveTheirs || f >= g_haveTheirs + RING / 2) continue;
            if (f != g_haveTheirs) continue;  // in order only (packets repeat, so a gap fills next time)
            const uint8_t* q = p + 6 + i * 10;
            riftplay::Pad& d = g_theirs[f % RING];
            d.mask = (uint16_t)(q[0] | q[1] << 8);
            for (int a = 0; a < 4; a++) d.ax[a] = (int16_t)(q[2 + a * 2] | q[3 + a * 2] << 8);
            g_haveTheirs++;
        }
        uint32_t has = get32(p + 6 + n * 10);
        if (has > g_theyHave && has <= g_nextMine) g_theyHave = has;
        break;
    }
    default:
        break;
    }
}

// What arrived on the UDP socket: STUN answers, the friend's hellos, and buttons.
void readUdp() {
    while (g_udp >= 0) {
        uint8_t buf[4096];
        sockaddr_in from{};
        socklen_t len = sizeof from;
        int n = (int)recvfrom(g_udp, (char*)buf, sizeof buf, 0, (sockaddr*)&from, &len);
        if (n <= 0) return;
        // STUN binding answer: the address the internet sees us at.
        if (n >= 20 && buf[0] == 0x01 && buf[1] == 0x01 && get32(buf + 4) == 0x42A41221) {
            size_t at = 20;
            while (at + 4 <= (size_t)n) {
                int type = buf[at] << 8 | buf[at + 1], alen = buf[at + 2] << 8 | buf[at + 3];
                if (at + 4 + (size_t)alen > (size_t)n) break;
                const uint8_t* v = buf + at + 4;
                if ((type == 0x0020 || type == 0x0001) && alen >= 8 && v[1] == 1) {
                    uint16_t port = (uint16_t)(v[2] << 8 | v[3]);
                    uint32_t ip = (uint32_t)v[4] << 24 | v[5] << 16 | v[6] << 8 | v[7];
                    if (type == 0x0020) { port ^= 0x2112; ip ^= 0x2112A442; }
                    sockaddr_in a{};
                    a.sin_family = AF_INET;
                    a.sin_port = htons(port);
                    a.sin_addr.s_addr = htonl(ip);
                    std::lock_guard<std::mutex> l(g_mu);
                    addMyAddr(addrText(a));
                    break;
                }
                at += 4 + ((alen + 3) & ~3);
            }
            continue;
        }
        std::lock_guard<std::mutex> l(g_mu);
        if ((buf[0] == 'H' || buf[0] == 'K') && n >= 10 && !memcmp(buf + 1, g_nonce, 8) && buf[9] != (g_host ? 'h' : 'g')) {
            if (buf[0] == 'H') {  // answer, so they know their way to us works
                std::string k = "K";
                k.append((const char*)g_nonce, 8);
                k += g_host ? 'h' : 'g';
                sendto(g_udp, k.data(), (int)k.size(), 0, (sockaddr*)&from, sizeof from);
            }
            if (buf[0] == 'K' || g_direct) {  // our hello got there and back: this path works both ways
                if (!g_direct) {
                    g_direct = true;
                    say(g_playing ? "Riftplay: now playing directly" : "Riftplay: connected directly to " + g_friend);
                }
                g_peer = from;
            }
            if (g_direct && sameAddr(from, g_peer)) g_lastDirect = nowMs();
            g_heard = nowMs();
            continue;
        }
        if (g_direct && sameAddr(from, g_peer) && (buf[0] == 'I' || buf[0] == 'P' || buf[0] == 'Q' || buf[0] == 'B' || buf[0] == 'D')) {
            g_lastDirect = nowMs();
            handle(std::string((const char*)buf, n), true);
        }
    }
}

void stunAsk() {
    uint8_t req[20] = {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
    for (int i = 8; i < 20; i++) req[i] = (uint8_t)rand();
    for (int i = 0; i < 2; i++)
        if (g_stunOk[i]) sendto(g_udp, (const char*)req, sizeof req, 0, (sockaddr*)&g_stun[i], sizeof g_stun[i]);
}

void run() {
    std::string err;
    Room room;
    if (!room.connect(g_url, err)) {
        room.close();
        std::lock_guard<std::mutex> l(g_mu);
        endLocked("Riftplay: " + err);
        return;
    }
    // The UDP socket for the direct path, and where the internet sees it.
    g_udp = (int)socket(AF_INET, SOCK_DGRAM, 0);
    int port = 0;
    std::string lan = lanIp();
    if (g_udp >= 0) {
        sockaddr_in me{};
        me.sin_family = AF_INET;
        me.sin_addr.s_addr = htonl(INADDR_ANY);
        for (int tries = 0; tries < 10; tries++) {  // a port in Riftplay's range when it's free
            me.sin_port = htons((uint16_t)(tries < 9 ? 41660 + rand() % 1000 : 0));  // any free port, last
            if (bind(g_udp, (sockaddr*)&me, sizeof me) == 0) break;
        }
        socklen_t len = sizeof me;
        getsockname(g_udp, (sockaddr*)&me, &len);
        port = ntohs(me.sin_port);
        nonBlocking(g_udp);
        for (int i = 0; i < 2; i++) g_stunOk[i] = resolve(STUN_SERVERS[i][0], STUN_SERVERS[i][1], g_stun[i]);
        stunAsk();
        std::lock_guard<std::mutex> l(g_mu);
        if (!lan.empty() && port) addMyAddr(lan + ":" + std::to_string(port));
    }
    if (g_udp >= 0 && port && !lan.empty())
        g_upnpTh = std::thread([port, lan] {
            std::string ext = upnpOpen(port, lan);
            if (ext.empty()) return;
            std::lock_guard<std::mutex> l(g_mu);
            addMyAddr(ext);
        });

    uint32_t lastPing = 0, lastPunch = 0, lastButtons = 0, lastHello = 0, lastStun = nowMs();
    int stunTries = 1;
    while (g_run) {
        // Read the room.
        if (!room.pump()) {
            std::lock_guard<std::mutex> l(g_mu);
            if (!g_direct || !g_playing) endLocked("Riftplay: lost the connection to lumrift.com");
            if (!g_active) break;
        }
        {
            std::string m;
            while (room.next(m)) {
                std::lock_guard<std::mutex> l(g_mu);
                handle(m, false);
            }
        }
        readUdp();

        std::vector<std::string> out;
        {
            std::lock_guard<std::mutex> l(g_mu);
            if (!g_active) break;
            uint32_t now = nowMs();
            if (g_udp >= 0 && stunTries < 4 && now - lastStun > 700) { stunAsk(); stunTries++; lastStun = now; }
            // Addresses to the friend once they're here (and again if more were found).
            if (g_addrsChanged && g_friendHere && !g_myAddrs.empty()) {
                std::string c = "C";
                for (auto& a : g_myAddrs) c += a + " ";
                c.pop_back();
                g_roomOut.push_back(c);
                g_addrsChanged = false;
            }
            // Punch: hello to every address they gave, from the moment we have them.
            if (!g_direct && g_punchStart && now - g_punchStart < PUNCH_FOR_MS && now - lastPunch > 80) {
                std::string h = "H";
                h.append((const char*)g_nonce, 8);
                h += g_host ? 'h' : 'g';
                for (auto& a : g_theirAddrs) sendto(g_udp, h.data(), (int)h.size(), 0, (sockaddr*)&a, sizeof a);
                lastPunch = now;
            }
            if (g_direct) {
                if (now - lastHello > 1000) {  // keeps the router's door open
                    std::string h = "H";
                    h.append((const char*)g_nonce, 8);
                    h += g_host ? 'h' : 'g';
                    sendDirect(h);
                    lastHello = now;
                }
                if (now - g_lastDirect > DIRECT_LOST_MS) {
                    g_direct = false;
                    g_punchStart = now;  // and look for a way back
                    if (g_playing) say("Riftplay: playing through lumrift.com");
                }
            }
            // The friend asks for the game once both are ready.
            if (!g_host && g_friendHere && g_selfReady && g_versionOk && !g_askSent) {
                g_roomOut.push_back("A");
                g_askSent = true;
            }
            // Host: the state, in pieces.
            if (g_host && !g_stateOut.empty()) {
                std::string z = "Z";
                z += (char)g_epoch;
                put32(z, g_stateRaw);
                put32(z, (uint32_t)g_stateOut.size());
                z += g_optionsOut;
                g_roomOut.push_back(z);
                for (size_t off = 0; off < g_stateOut.size(); off += CHUNK) {
                    std::string s = "S";
                    put32(s, (uint32_t)off);
                    s.append((const char*)g_stateOut.data() + off, std::min(CHUNK, g_stateOut.size() - off));
                    g_roomOut.push_back(s);
                }
                std::vector<uint8_t>().swap(g_stateOut);
            }
            if (now - lastPing > 500 && g_friendHere) {
                std::string p = "P";
                put32(p, now);
                sendFast(p);
                lastPing = now;
            }
            // Buttons: whenever there are new ones, and every 16 ms while any aren't confirmed.
            if (g_playing && (g_buttonsChanged || (g_theyHave < g_nextMine && now - lastButtons > 16) || now - lastButtons > 250)) {
                sendFast(buttonsPacket());
                g_buttonsChanged = false;
                lastButtons = now;
            }
            if (g_friendHere || g_playing) {
                if (g_playing && now - g_heard > GONE_MS) endLocked(g_friend + " stopped answering. You're playing on your own now");
            } else if (!g_stateIn && !g_playing && now - g_waitSince > JOIN_WAIT_MS) {
                endLocked(g_friend + " didn't join. You're playing on your own");
            }
            out.assign(g_roomOut.begin(), g_roomOut.end());
            g_roomOut.clear();
        }
        for (auto& m : out)
            if (!room.send(m)) break;
        // Sleep until something arrives (or 2 ms).
        if (g_udp >= 0) {
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(g_udp, &fds);
            timeval tv{0, 2000};
            select(g_udp + 1, &fds, nullptr, nullptr, &tv);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    // Leaving: anything still to say (such as our version, when they don't match), then goodbye both ways.
    {
        std::deque<std::string> left;
        {
            std::lock_guard<std::mutex> l(g_mu);
            left.swap(g_roomOut);
        }
        for (auto& m : left)
            if (room.open && m[0] != 'I' && m[0] != 'P') room.send(m);
    }
    if (room.open) room.send("B");
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (g_direct) sendDirect("B");
    }
    room.close();
}

}  // namespace

bool start(const std::string& roomUrl, bool host, const std::string& friendName, const std::string& coreId, std::string& err) {
    if (g_run) return true;
    g_coreId = coreId;
    if (roomUrl.rfind("wss://", 0) != 0 || roomUrl.find("/api/riftplay/") == std::string::npos) {
        err = "Riftplay: this isn't a Riftplay room";
        return false;
    }
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#elif !defined(COMET_PC)
    socketInitializeDefault();  // harmless if achievements or the phone pad already did
#endif
    curl_global_init(CURL_GLOBAL_DEFAULT);
    srand((unsigned)time(nullptr) ^ (unsigned)(uintptr_t)&g_mu);
    g_url = roomUrl;
    g_host = host;
    g_friend = friendName.empty() ? "Your friend" : friendName;
    // The room's name (in the address) is known to both players only.
    std::string room = roomUrl.substr(roomUrl.find("/api/riftplay/") + 14, 24);
    uint32_t h1 = 2166136261u, h2 = 0x9e3779b9u;
    for (char ch : room) { h1 = (h1 ^ (uint8_t)ch) * 16777619u; h2 = (h2 ^ (uint8_t)ch) * 2654435761u; }
    memcpy(g_nonce, &h1, 4);
    memcpy(g_nonce + 4, &h2, 4);
    g_active = true;
    g_waitSince = g_heard = nowMs();
    g_run = true;
    g_th = std::thread(run);
    say(host ? "Riftplay: waiting for " + g_friend + " to join" : "Riftplay: connecting to " + g_friend);
    return true;
}

bool active() { std::lock_guard<std::mutex> l(g_mu); return g_active; }
bool playing() { std::lock_guard<std::mutex> l(g_mu); return g_active && g_playing; }
bool isHost() { return g_host; }

void ready() { std::lock_guard<std::mutex> l(g_mu); g_selfReady = true; }

bool stateWanted() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_active && g_host && g_stateWanted && !g_stateSent && g_versionOk;
}

void sendState(const uint8_t* state, size_t size, const std::string& options) {
    uLongf n = compressBound((uLong)size);
    std::vector<uint8_t> z(n);
    if (compress2(z.data(), &n, state, (uLong)size, 1) != Z_OK) return;
    z.resize(n);
    std::lock_guard<std::mutex> l(g_mu);
    g_stateRaw = (uint32_t)size;
    g_stateOut.swap(z);
    g_optionsOut = options;
    g_stateSent = true;
    g_stateWanted = false;
}

size_t stateArrived() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_active && !g_host && g_stateIn && !g_startSent ? g_stateRaw : 0;
}

bool takeState(uint8_t* out, size_t size, std::string& options) {
    std::string z;
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (!g_stateIn || size != g_stateRaw) return false;
        z.swap(g_stateBuf);
        options = g_options;
        g_stateIn = false;
    }
    uLongf n = (uLongf)size;
    if (uncompress(out, &n, (const Bytef*)z.data(), (uLong)z.size()) == Z_OK && n == size) return true;
    std::lock_guard<std::mutex> l(g_mu);
    endLocked("Riftplay: the game from " + g_friend + " didn't arrive whole. Try again");
    return false;
}

void stateLoaded() {
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_active) return;
    startPlaying();
    std::string r = "R";
    r += (char)g_epoch;
    g_roomOut.push_back(r);
    g_startSent = true;
    say("Riftplay: playing with " + g_friend + (g_direct ? " (directly)" : ""));
}

bool frame(const Pad& mine, Pad& p1, Pad& p2) {
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_active || !g_playing) return false;
    if (g_nextMine < g_cur + g_delay + 1 && g_nextMine - g_theyHave < (uint32_t)RING / 2) {
        g_mine[g_nextMine++ % RING] = mine;
        g_buttonsChanged = true;
    }
    if (g_cur >= g_haveTheirs || g_cur >= g_nextMine) {
        if (!g_stallSince) g_stallSince = nowMs();
        return false;
    }
    const Pad& a = g_mine[g_cur % RING];
    const Pad& b = g_theirs[g_cur % RING];
    p1 = g_host ? a : b;
    p2 = g_host ? b : a;
    g_cur++;
    g_stallSince = 0;
    return true;
}

uint32_t lastFrame() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_cur ? g_cur - 1 : 0;
}

bool hashDue() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_playing && g_cur && (g_cur - 1) % HASH_EVERY == HASH_EVERY - 1;
}

void frameHash(uint32_t frame, uint32_t hash) {
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_playing) return;
    g_myHash[frame] = hash;
    std::string d = "D";
    d += (char)g_epoch;
    put32(d, frame);
    put32(d, hash);
    sendFast(d);
    compareHashes();
}

std::string waitingFor() {
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_active) return "";
    if (!g_playing) {
        if (!g_friendHere) return g_host ? "Waiting for " + g_friend + " to join" : "Waiting for " + g_friend;
        if (g_host) return g_stateSent ? "Sending the game to " + g_friend : "Getting ready";
        return g_stateSize ? "Getting the game from " + g_friend + " (" +
                                 std::to_string((int)(100.0 * g_stateBuf.size() / std::max<uint32_t>(g_stateSize, 1))) + "%)"
                           : "Getting the game from " + g_friend;
    }
    if (g_stallSince && nowMs() - g_stallSince > 400) return "Waiting for " + g_friend;
    return "";
}

std::string takeMessage() {
    std::lock_guard<std::mutex> l(g_mu);
    if (g_messages.empty()) return "";
    std::string m = g_messages.front();
    g_messages.pop_front();
    return m;
}

void stop() {
    if (!g_run) return;
    g_run = false;
    if (g_th.joinable()) g_th.join();
    if (g_upnpTh.joinable()) g_upnpTh.join();
    upnpClose();
    if (g_udp >= 0) CLOSESOCK(g_udp);
    g_udp = -1;
    std::lock_guard<std::mutex> l(g_mu);
    g_active = g_playing = false;
}

}  // namespace riftplay
