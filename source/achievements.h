// RetroAchievements in Lumrift Comet, through rcheevos (MIT, github.com/RetroAchievements/rcheevos).
// Signs in with the token Lumrift saved (sdmc:/config/lumrift/retroachievements.ini), identifies
// the game, watches its memory every frame and reports unlocks to retroachievements.org.
// SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct retro_memory_map;

namespace ra {
void setMemoryMap(const retro_memory_map* map);   // from RETRO_ENVIRONMENT_SET_MEMORY_MAPS
void start(const std::string& path, const std::string& ext, const uint8_t* data, size_t size);
void frame();      // after every retro_run
void idle();       // while paused
void reset();      // after a reset or a loaded state
void shutdown();   // before quitting: lets unlocks that are still being sent finish

bool active();
bool signedIn();  // a RetroAchievements account is set up (achievements start for this game)     // signed in and the game has achievements
std::string summary();  // "12 of 40 unlocked"

// Pop-ups for the player, oldest first. big = an unlock.
bool popMessage(std::string& title, std::string& detail, bool& big);
bool hasMessage();  // something waiting to be shown (without taking it)

struct Entry { std::string title, description; unsigned points; bool unlocked; };
std::vector<Entry> list();
}
