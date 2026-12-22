// Lumrift Comet on PC (Windows, and Linux for testing): the few Switch (libnx) calls Comet makes,
// done with SDL instead. Controllers are SDL game controllers (Xbox layout) mapped to the Switch's
// buttons by position, plus the keyboard for player 1.
// SPDX-License-Identifier: MIT
#pragma once
#include <string>
#include <vector>
#include <SDL2/SDL.h>
#include <cstdint>
#include <cstdio>
#include <string>

typedef uint64_t u64;
typedef uint32_t u32;
typedef uint32_t Result;
#define R_SUCCEEDED(r) ((r) == 0)

// The Switch's button bits (same values as libnx), so Comet's code reads the same on both.
enum : uint64_t {
    HidNpadButton_A = 1ull << 0, HidNpadButton_B = 1ull << 1, HidNpadButton_X = 1ull << 2, HidNpadButton_Y = 1ull << 3,
    HidNpadButton_StickL = 1ull << 4, HidNpadButton_StickR = 1ull << 5, HidNpadButton_L = 1ull << 6,
    HidNpadButton_R = 1ull << 7, HidNpadButton_ZL = 1ull << 8, HidNpadButton_ZR = 1ull << 9,
    HidNpadButton_Plus = 1ull << 10, HidNpadButton_Minus = 1ull << 11, HidNpadButton_Left = 1ull << 12,
    HidNpadButton_Up = 1ull << 13, HidNpadButton_Right = 1ull << 14, HidNpadButton_Down = 1ull << 15,
    HidNpadButton_StickLLeft = 1ull << 16, HidNpadButton_StickLUp = 1ull << 17,
    HidNpadButton_StickLRight = 1ull << 18, HidNpadButton_StickLDown = 1ull << 19,
    HidNpadButton_AnyLeft = HidNpadButton_Left | HidNpadButton_StickLLeft,
    HidNpadButton_AnyUp = HidNpadButton_Up | HidNpadButton_StickLUp,
    HidNpadButton_AnyRight = HidNpadButton_Right | HidNpadButton_StickLRight,
    HidNpadButton_AnyDown = HidNpadButton_Down | HidNpadButton_StickLDown,
};

struct HidAnalogStickState { int32_t x = 0, y = 0; };  // -0x7fff..0x7fff, +y is up (like the Switch)

struct PadState {
    int index = 0;               // player number (0-3)
    uint64_t cur = 0, prev = 0;
    HidAnalogStickState sticks[2];
    bool connected = false;
};

enum { HidNpadIdType_No1, HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4, HidNpadIdType_Handheld };
enum { HidNpadStyleSet_NpadStandard };
inline void padConfigureInput(int, int) {}
void padInitializeIndex(PadState* p, int index);
template <typename... T> inline void padInitialize(PadState* p, int first, T...) { padInitializeIndex(p, first); }
void padUpdate(PadState* p);
inline uint64_t padGetButtons(const PadState* p) { return p->cur; }
inline uint64_t padGetButtonsDown(const PadState* p) { return p->cur & ~p->prev; }
inline HidAnalogStickState padGetStickPos(const PadState* p, int i) { return p->sticks[i ? 1 : 0]; }
inline bool padIsConnected(const PadState* p) { return p->connected; }
// Controllers on a PC: rumble, names in player order, and moving one to another player.
void pcRumble(int player, uint16_t strong, uint16_t weak);
std::vector<std::string> pcPadNames();

// Light guns on a PC. The mouse, in Comet's 1280x720 layout: where it is, its buttons (bit 0 left,
// 1 right, 2 middle), and whether it moved or clicked since the last call.
bool pcMouse(int& x, int& y, uint32_t& buttons);
// Player 1's controller gyro (PlayStation, Switch Pro...), radians per second (pitch, yaw, roll).
// False when it has none.
bool pcGyro(float out[3]);
int pcPadPressedSouth();  // the player whose controller's bottom button was just pressed, or -1
void pcMovePad(int from, int to);

// Window events; false once the window is closed.
bool appletMainLoop();
enum AppletFocusHandlingMode { AppletFocusHandlingMode_NoSuspend };
inline void appletSetFocusHandlingMode(AppletFocusHandlingMode) {}
enum AppletType { AppletType_Application, AppletType_SystemApplication, AppletType_LibraryApplet };
inline AppletType appletGetAppletType() { return AppletType_Application; }

// No Switch system font on a PC: Comet uses Lumrift's fonts, or Windows' own.
enum PlServiceType { PlServiceType_User };
enum PlSharedFontType { PlSharedFontType_Standard };
struct PlFontData { void* address = nullptr; size_t size = 0; };
inline Result plInitialize(PlServiceType) { return 0; }
inline void plExit() {}
inline Result plGetSharedFontByType(PlFontData*, PlSharedFontType) { return 1; }

enum { InfoType_TotalMemorySize, InfoType_UsedMemorySize };
#define CUR_PROCESS_HANDLE 0
inline Result svcGetInfo(u64* out, int, int, int) { *out = 0; return 0; }

// Launchers on a PC wait for Comet to close; there's nothing to load next.
inline bool envHasNextLoad() { return false; }
inline Result envSetNextLoad(const char*, const char*) { return 0; }
inline Result socketInitializeDefault() { return 0; }
inline void socketExit() {}

// The keyboard for computer systems (Amiga, MSX, ZX Spectrum...): libretro key codes.
bool pcKeyHeld(unsigned retroKey);
// Called for every key press and release (cores that take typed keys through a callback).
extern void (*g_pcKeyEvent)(bool down, unsigned retroKey, uint32_t character, uint16_t mods);

// Where Comet's log lines go (set by Comet), for the crash handler.
extern void (*g_pcLog)(const char*);

// Lumrift's folder (Documents\Lumrift, or wherever Lumrift is portable): "sdmc:/" paths point here.
std::string pcBase();
std::string sdPath(const std::string& p);
#define SD(p) sdPath(p).c_str()

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define mkdir(p, m) _mkdir(p)
#define fsync(fd) _commit(fd)
#endif
