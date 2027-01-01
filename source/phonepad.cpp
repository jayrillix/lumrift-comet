// Phone as a controller (see phonepad.h). Plain HTTP on the local network only: the page and the
// WebSocket are on http://<this device>:7878/<random code>/, so only someone who scanned the code
// can join. Each phone becomes the next free player (2, 3, 4).
#include "phonepad.h"

#include <atomic>
#include <cstdlib>
#include <ctime>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <chrono>
#if !defined(_WIN32)
#include <pthread.h>
#endif
#include <vector>

#ifdef COMET_PC
#include "pc/switch_pc.h"
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef int socklen_t;
#define CLOSESOCK closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#define CLOSESOCK close
#endif
#else
#include <switch.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#define CLOSESOCK close
#endif

namespace phonepad {
namespace {
const int PORT = 7878;
std::atomic<bool> g_run{false};
std::thread g_th;
#if !defined(_WIN32)
pthread_t g_srv;
bool g_srvOn = false;
#endif
int g_listen = -1;
std::string g_code;
std::mutex g_mu;
uint64_t g_held[4];
std::atomic<int> g_phones{0};
bool g_taken[4];
struct Pic { std::string png, name; };
std::vector<Pic> g_pics;  // newest last, guarded by g_mu
int g_picBase = 0;         // number of the oldest kept picture

// --- SHA-1 and base64, for the WebSocket handshake ---------------------------------------------
std::string sha1(const std::string& msg) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::string m = msg;
    uint64_t bits = (uint64_t)msg.size() * 8;
    m += (char)0x80;
    while (m.size() % 64 != 56) m += (char)0;
    for (int i = 7; i >= 0; i--) m += (char)(bits >> (i * 8));
    auto rol = [](uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)(uint8_t)m[off + i * 4] << 24) | ((uint32_t)(uint8_t)m[off + i * 4 + 1] << 16) |
                   ((uint32_t)(uint8_t)m[off + i * 4 + 2] << 8) | (uint32_t)(uint8_t)m[off + i * 4 + 3];
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    std::string out;
    for (uint32_t v : h)
        for (int i = 3; i >= 0; i--) out += (char)(v >> (i * 8));
    return out;
}

std::string base64(const std::string& in) {
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        uint32_t v = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8) | (uint8_t)in[i + 2];
        out += T[v >> 18]; out += T[(v >> 12) & 63]; out += T[(v >> 6) & 63]; out += T[v & 63];
    }
    if (i < in.size()) {
        uint32_t v = (uint8_t)in[i] << 16;
        if (i + 1 < in.size()) v |= (uint8_t)in[i + 1] << 8;
        out += T[v >> 18]; out += T[(v >> 12) & 63];
        out += i + 1 < in.size() ? T[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

bool sendAll(int fd, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
        int n = (int)send(fd, s.data() + off, (int)(s.size() - off), 0);
        if (n <= 0) return false;
        off += (size_t)n;
    }
    return true;
}

// The controller page: D-pad, A B X Y where they are on a Switch, L R ZL ZR, - and +.
// Sends the held buttons (as Switch button bits) whenever they change.
const char* PAGE = R"HTML(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no">
<title>Lumrift controller</title><style>
html,body{margin:0;height:100%;background:#120a24;color:#f4eeff;font-family:system-ui,sans-serif;overflow:hidden;touch-action:none;-webkit-user-select:none;user-select:none}
#top{position:absolute;top:8px;left:0;right:0;text-align:center;font-size:14px;opacity:.75}
.b{position:absolute;display:flex;align-items:center;justify-content:center;border-radius:50%;background:#2a1a52;border:2px solid #cc77ff55;font-weight:700;font-size:22px}
.b.on{background:#cc77ff;color:#120a24}
.s{border-radius:14px;font-size:16px}
#rot{display:none;position:absolute;inset:0;background:#120a24;align-items:center;justify-content:center;text-align:center;padding:30px;font-size:20px}
@media (orientation:portrait){#rot{display:flex}}
</style></head><body>
<div id="top">Lumrift controller · <span id="st">connecting…</span></div>
<div id="rot">Turn your phone sideways to play.</div>
<div id="pad"></div>
<script>
const BITS={A:1,B:2,X:4,Y:8,L:64,R:128,ZL:256,ZR:512,PLUS:1024,MINUS:2048,LEFT:4096,UP:8192,RIGHT:16384,DOWN:32768};
// [name,label,x%,y%,size(vh),square]
const L=[["UP","▲",17,38,15,1],["DOWN","▼",17,74,15,1],["LEFT","◀",7,56,15,1],["RIGHT","▶",27,56,15,1],
["X","X",83,38,16],["B","B",83,74,16],["Y","Y",73,56,16],["A","A",93,56,16],
["L","L",10,14,10,1],["ZL","ZL",24,14,10,1],["ZR","ZR",76,14,10,1],["R","R",90,14,10,1],
["MINUS","−",42,80,9,1],["PLUS","+",58,80,9,1]];
const pad=document.getElementById('pad'),els=[];
for(const [n,t,x,y,s,sq] of L){const e=document.createElement('div');e.className='b'+(sq?' s':'');e.textContent=t;
e.style.cssText+=`left:calc(${x}% - ${s/2}vh);top:calc(${y}% - ${s/2}vh);width:${s}vh;height:${s}vh`;e.dataset.n=n;pad.appendChild(e);els.push(e);}
let ws,mask=0,sent=-1;
function connect(){ws=new WebSocket('ws://'+location.host+location.pathname.replace(/\/?$/,'/')+'ws');
ws.onopen=()=>{st.textContent='connected';sent=-1;push()};ws.onmessage=m=>{st.textContent=m.data};
ws.onclose=()=>{st.textContent='reconnecting…';setTimeout(connect,1000)}}
function push(){if(ws&&ws.readyState==1&&mask!==sent){ws.send('p '+mask);sent=mask}}
function update(ev){ev.preventDefault();let m=0;for(const t of ev.touches){const el=document.elementFromPoint(t.clientX,t.clientY);
if(el&&el.dataset&&el.dataset.n)m|=BITS[el.dataset.n]}
for(const e of els)e.classList.toggle('on',!!(m&BITS[e.dataset.n]));
if((m&~mask)&&navigator.vibrate)navigator.vibrate(8);mask=m;push()}
for(const ev of['touchstart','touchmove','touchend','touchcancel'])document.addEventListener(ev,update,{passive:false});
setInterval(()=>{sent=-1;push()},1000);connect();
</script></body></html>)HTML";

uint64_t pageBits(unsigned m) {  // the page's bits -> HidNpadButton_*
    static const struct { unsigned page; uint64_t nx; } MAP[] = {
        {1, HidNpadButton_A}, {2, HidNpadButton_B}, {4, HidNpadButton_X}, {8, HidNpadButton_Y},
        {64, HidNpadButton_L}, {128, HidNpadButton_R}, {256, HidNpadButton_ZL}, {512, HidNpadButton_ZR},
        {1024, HidNpadButton_Plus}, {2048, HidNpadButton_Minus}, {4096, HidNpadButton_Left}, {8192, HidNpadButton_Up},
        {16384, HidNpadButton_Right}, {32768, HidNpadButton_Down}};
    uint64_t out = 0;
    for (auto& e : MAP)
        if (m & e.page) out |= e.nx;
    return out;
}

// Starting a thread on the Switch can fail (it has a small allowance of them); with C++
// exceptions off, a failed std::thread ends the program, and that took the whole Switch down when
// a phone opened the pictures page (one thread per picture). So: threads only where they're needed
// (the server, and one per connected phone), started with pthread so a refusal is just an error.
#if !defined(_WIN32)
static bool spawn(void (*fn)(int), int arg, size_t stack = 128 * 1024) {
    struct Job { void (*fn)(int); int arg; };
    Job* j = new Job{fn, arg};
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, stack);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    int rc = pthread_create(&t, &at, [](void* p) -> void* {
        Job job = *(Job*)p;
        delete (Job*)p;
        job.fn(job.arg);
        return nullptr;
    }, j);
    pthread_attr_destroy(&at);
    if (rc != 0) { delete j; return false; }
    return true;
}
#else
static bool spawn(void (*fn)(int), int arg, size_t = 0) {
    std::thread(fn, arg).detach();
    return true;
}
#endif

// A short wait for slow clients (0 = none), so one stuck phone can't hold up the server.
static void recvTimeout(int fd, int ms) {
#ifdef _WIN32
    DWORD t = (DWORD)ms;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&t, sizeof t);
#else
    struct timeval tv{ms / 1000, (ms % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof tv);
#endif
}

void websocket(int fd) {
    int player = -1;
    {
        std::lock_guard<std::mutex> l(g_mu);
        for (int p = 1; p < 4 && player < 0; p++)
            if (!g_taken[p]) { g_taken[p] = true; player = p; }
    }
    if (player < 0) { CLOSESOCK(fd); return; }
    g_phones++;
    std::string hello = "Player " + std::to_string(player + 1);
    std::string frame = std::string("\x81") + (char)hello.size() + hello;
    sendAll(fd, frame);
    std::vector<uint8_t> buf;
    uint8_t tmp[512];
    // The page sends its buttons every second. Gone quiet (out of Wi-Fi range, screen off), its buttons are let go
    // after three seconds, and its player is free for someone else after fifteen. The page joins again by itself.
    auto heard = std::chrono::steady_clock::now();
    while (g_run) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(fd, &fds);
        struct timeval tv{0, 200000};
        int r = select(fd + 1, &fds, nullptr, nullptr, &tv);
        if (r < 0) break;
        if (r == 0) {
            auto quiet = std::chrono::steady_clock::now() - heard;
            if (quiet > std::chrono::seconds(15)) break;
            if (quiet > std::chrono::seconds(3)) { std::lock_guard<std::mutex> l(g_mu); g_held[player] = 0; }
            continue;
        }
        heard = std::chrono::steady_clock::now();
        int n = (int)recv(fd, (char*)tmp, sizeof tmp, 0);
        if (n <= 0) break;
        buf.insert(buf.end(), tmp, tmp + n);
        bool closed = false;
        while (buf.size() >= 2) {  // client frames are always masked
            uint8_t op = buf[0] & 0x0f;
            uint64_t len = buf[1] & 0x7f;
            size_t hdr = 2;
            if (len == 126) { if (buf.size() < 4) break; len = (buf[2] << 8) | buf[3]; hdr = 4; }
            else if (len == 127) { closed = true; break; }  // never this big
            if (buf.size() < hdr + 4 + len) break;
            const uint8_t* mask = &buf[hdr];
            std::string msg;
            for (uint64_t i = 0; i < len; i++) msg += (char)(buf[hdr + 4 + i] ^ mask[i % 4]);
            buf.erase(buf.begin(), buf.begin() + (long)(hdr + 4 + len));
            if (op == 8) { closed = true; break; }
            if (op == 9 && msg.size() < 126) { std::string pong = std::string("\x8a") + (char)msg.size() + msg; sendAll(fd, pong); continue; }
            if (op == 1 && msg.size() > 2 && msg[0] == 'p') {
                unsigned m = (unsigned)strtoul(msg.c_str() + 2, nullptr, 10);
                std::lock_guard<std::mutex> l(g_mu);
                g_held[player] = pageBits(m);
            }
        }
        if (closed) break;
    }
    {
        std::lock_guard<std::mutex> l(g_mu);
        g_held[player] = 0;
        g_taken[player] = false;
    }
    g_phones--;
    CLOSESOCK(fd);
}

void handle(int fd) {
    std::string head;
    char tmp[1024];
    while (head.find("\r\n\r\n") == std::string::npos && head.size() < 8192) {
        int n = (int)recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0) { CLOSESOCK(fd); return; }
        head.append(tmp, (size_t)n);
    }
    size_t sp1 = head.find(' '), sp2 = sp1 == std::string::npos ? sp1 : head.find(' ', sp1 + 1);
    std::string path = sp2 == std::string::npos ? "" : head.substr(sp1 + 1, sp2 - sp1 - 1);
    std::string base = "/" + g_code;
    if (path == base + "/ws") {
        std::string key;
        size_t k = head.find("Sec-WebSocket-Key:");
        if (k == std::string::npos) k = head.find("sec-websocket-key:");
        if (k != std::string::npos) {
            size_t e = head.find("\r\n", k);
            key = head.substr(k + 18, e - k - 18);
            while (!key.empty() && key[0] == ' ') key.erase(0, 1);
        }
        std::string accept = base64(sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
        sendAll(fd, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                        accept + "\r\n\r\n");
        recvTimeout(fd, 0);  // phones stay connected
        if (!spawn(websocket, fd)) CLOSESOCK(fd);  // no room for another phone
        return;
    }
    if (path == base + "/pics" || path.rfind(base + "/pic/", 0) == 0) {
        std::lock_guard<std::mutex> l(g_mu);
        if (path == base + "/pics") {
            std::string body = "<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
                "<title>Lumrift pictures</title><style>body{margin:0;background:#0f0a1f;color:#f4eeff;font:16px system-ui,sans-serif;padding:16px}"
                "h1{font-size:20px;margin:4px 0 4px}p{color:#a99cc4;margin:0 0 16px}img{width:100%;border-radius:10px;display:block}"
                "a{color:#cc77ff}figure{margin:0 0 18px}figcaption{color:#a99cc4;font-size:14px;margin-top:6px}</style></head><body>"
                "<h1>Pictures from Lumrift</h1><p>Tap and hold a picture to save or share it.</p>";
            if (g_pics.empty()) body += "<p>No pictures yet.</p>";
            for (int i = (int)g_pics.size() - 1; i >= 0; i--) {
                std::string u = base + "/pic/" + std::to_string(g_picBase + i) + ".png";
                body += "<figure><a href=\"" + u + "\" download=\"" + g_pics[i].name + "\"><img src=\"" + u + "\" alt=\"\"></a><figcaption>" +
                        g_pics[i].name + "</figcaption></figure>";
            }
            body += "</body></html>";
            sendAll(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        } else {
            int n = atoi(path.c_str() + base.size() + 5) - g_picBase;
            if (n >= 0 && n < (int)g_pics.size())
                sendAll(fd, "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: " + std::to_string(g_pics[n].png.size()) +
                                "\r\nConnection: close\r\n\r\n" + g_pics[n].png);
            else sendAll(fd, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        }
        CLOSESOCK(fd);
        return;
    }
    if (path == base || path == base + "/") {
        std::string body = PAGE;
        sendAll(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\nContent-Length: " +
                        std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
    } else {
        // Wrong code (or wrong page): answer slowly, so guessing codes one by one takes far
        // longer than a game session. Real phones only ever ask for the right address.
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        sendAll(fd, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }
    CLOSESOCK(fd);
}

void serve() {
    while (g_run) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(g_listen, &fds);
        struct timeval tv{0, 200000};
        if (select(g_listen + 1, &fds, nullptr, nullptr, &tv) <= 0) continue;
        int fd = (int)accept(g_listen, nullptr, nullptr);
        if (fd < 0) continue;
        int yes = 1;
        setsockopt(fd, IPPROTO_TCP, 1 /* TCP_NODELAY */, (const char*)&yes, sizeof yes);
        recvTimeout(fd, 3000);
        handle(fd);  // pages and pictures are answered one at a time, right here
    }
}

// This device's address on the local network.
std::string localIp() {
#ifdef COMET_PC
    int s = (int)socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return "";
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    inet_pton(AF_INET, "192.168.1.1", &to.sin_addr);  // no packet is sent: this only picks the route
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
    return ip == "0.0.0.0" ? "" : ip;
#else
    struct in_addr ip;
    ip.s_addr = (in_addr_t)gethostid();
    if (ip.s_addr == 0 || ip.s_addr == htonl(INADDR_LOOPBACK)) return "";
    return inet_ntoa(ip);
#endif
}
}  // namespace

bool start(std::string& url, std::string& err) {
    static std::string started;
    if (g_run) { url = started; return true; }
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#elif !defined(COMET_PC)
    socketInitializeDefault();  // harmless if achievements already did
#endif
    std::string ip = localIp();
    if (ip.empty()) { err = "Connect to Wi-Fi first"; return false; }
    g_listen = (int)socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen < 0) { err = "Couldn't open a network socket"; return false; }
    int yes = 1;
    setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof yes);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(g_listen, (sockaddr*)&addr, sizeof addr) < 0 || listen(g_listen, 8) < 0) {
        CLOSESOCK(g_listen);
        g_listen = -1;
        err = "Port 7878 is busy";
        return false;
    }
    static const char* A = "abcdefghjkmnpqrstuvwxyz23456789";
    g_code.clear();
    // A proper random code, not one guessed from the clock: the Switch's own random source
    // there, the system's on a PC. Eight characters, picked without favouring any letter.
    for (int i = 0; i < 8; i++) {
#if !defined(COMET_PC)
        unsigned r = (unsigned)(randomGet64() % 31);
#else
        static std::random_device rd;
        unsigned r = std::uniform_int_distribution<unsigned>(0, 30)(rd);
#endif
        g_code += A[r];
    }
    url = started = "http://" + ip + ":" + std::to_string(PORT) + "/" + g_code;
    g_run = true;
#if !defined(_WIN32)
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 * 1024);
    int rc = pthread_create(&g_srv, &at, [](void*) -> void* { serve(); return nullptr; }, nullptr);
    pthread_attr_destroy(&at);
    if (rc != 0) {
        g_run = false;
        CLOSESOCK(g_listen);
        g_listen = -1;
        err = "The Switch couldn't start the phone link";
        return false;
    }
    g_srvOn = true;
#else
    g_th = std::thread(serve);
#endif
    return true;
}

void stop() {
    if (!g_run) return;
    g_run = false;
#if !defined(_WIN32)
    if (g_srvOn) { pthread_join(g_srv, nullptr); g_srvOn = false; }
#else
    if (g_th.joinable()) g_th.join();
#endif
    if (g_listen >= 0) CLOSESOCK(g_listen);
    g_listen = -1;
}

bool running() { return g_run; }
int phones() { return g_phones; }

void addPicture(const std::string& png, const std::string& name) {
    std::lock_guard<std::mutex> l(g_mu);
    g_pics.push_back({png, name});
    while (g_pics.size() > 12) { g_pics.erase(g_pics.begin()); g_picBase++; }
}

uint64_t held(int player) {
    if (player < 0 || player > 3) return 0;
    std::lock_guard<std::mutex> l(g_mu);
    return g_held[player];
}
}  // namespace phonepad
