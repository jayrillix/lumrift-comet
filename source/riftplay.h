// Riftplay: two players, one game, over the internet. Lumrift starts Comet with
// --riftplay <room address> [--riftplay-host] --riftplay-name <friend>.
//
// Both Comets run the same game in lockstep: every frame runs only once both players' buttons for
// it are here, so the two games stay identical without sending any pictures. The host (player 1)
// sends its game's state once at the start; after that only buttons travel, about 60 a second.
//
// Getting connected needs nothing from the players (no router settings):
//  1. Both join the room on lumrift.com (a WebSocket), which introduces them.
//  2. Each finds the addresses it can be reached at: on the home network, as the internet sees it
//     (asked of a public STUN server), and through a port the router opens on request (UPnP, if
//     the router allows it). The two swap them through the room.
//  3. Both send to each other's addresses at the same moment, which opens a direct path through
//     most home routers ("hole punching"). Buttons then go directly, player to player.
//  4. If no direct path opens, everything goes through the room instead (lumrift.com limits how
//     long). If a direct path drops mid-game, play carries on through the room.
// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace riftplay {

// One player's controller for one frame, already in libretro's terms.
struct Pad {
    uint16_t mask = 0;               // RetroPad buttons
    int16_t ax[4] = {0, 0, 0, 0};    // left x, left y, right x, right y (libretro: +y is down)
};

// coreId: which emulator build this is ("<repo>@<commit>" for Comet's own builds): both players need the same.
// Ending in "#switch" or "#pc": a 3D system, which also needs the same kind of device on both sides.
bool start(const std::string& roomUrl, bool host, const std::string& friendName, const std::string& coreId, std::string& err);
bool active();    // a Riftplay game (connecting, starting or playing)
bool playing();   // in lockstep: frames run only with both players' buttons
bool isHost();

// Starting. The host's Comet sends its game once the friend is ready for it; the friend's loads it.
void ready();                                    // this Comet has run its first frames (can save and load states)
bool stateWanted();                              // host: the friend is ready, send the state now
void sendState(const uint8_t* state, size_t size, const std::string& options);
size_t stateArrived();                           // friend: the host's game is here (its size), 0 until then
bool takeState(uint8_t* out, size_t size, std::string& options);  // friend: unpacks it into out
void stateLoaded();                              // friend: loaded; play starts

// Each frame while playing: this player's buttons in; true once both players' buttons for the next
// frame are here (p1 is the host's, p2 the friend's), false to wait.
bool frame(const Pad& mine, Pad& p1, Pad& p2);

// Staying in sync: after a frame for which hashDue() is true, give a hash of the game's memory.
// If the two games turn out different, the host's game is sent again and play goes on from it.
bool hashDue();
uint32_t lastFrame();
void frameHash(uint32_t frame, uint32_t hash);

std::string waitingFor();   // while play can't go on: what it waits for, for the screen ("" otherwise)
std::string takeMessage();  // something to show once ("Sam joined", "Playing directly")
void stop();                // leaving: tells the friend, closes everything

}  // namespace riftplay
