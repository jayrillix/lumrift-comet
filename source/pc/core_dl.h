// Lumrift Comet on PC: the emulator core is a separate file (<core>_libretro.dll), loaded at start
// instead of being built into Comet. Include after libretro.h; the retro_* calls in Comet then go
// through the loaded core.
// SPDX-License-Identifier: MIT
#pragma once
#include <string>

struct CoreFns {
    void (*set_environment)(retro_environment_t);
    void (*set_video_refresh)(retro_video_refresh_t);
    void (*set_audio_sample)(retro_audio_sample_t);
    void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
    void (*set_input_poll)(retro_input_poll_t);
    void (*set_input_state)(retro_input_state_t);
    void (*init)(void);
    void (*deinit)(void);
    unsigned (*api_version)(void);
    void (*get_system_info)(struct retro_system_info*);
    void (*get_system_av_info)(struct retro_system_av_info*);
    void (*set_controller_port_device)(unsigned, unsigned);
    void (*reset)(void);
    void (*run)(void);
    size_t (*serialize_size)(void);
    bool (*serialize)(void*, size_t);
    bool (*unserialize)(const void*, size_t);
    void (*cheat_reset)(void);
    void (*cheat_set)(unsigned, bool, const char*);
    bool (*load_game)(const struct retro_game_info*);
    void (*unload_game)(void);
    void* (*get_memory_data)(unsigned);
    size_t (*get_memory_size)(unsigned);
};
extern CoreFns CORE;
extern const char* g_coreName;  // "fceumm" for fceumm_libretro.dll

// Loads the core; on failure returns false with a message for the player.
bool coreLoad(const std::string& path, std::string& err);

#define retro_set_environment (*CORE.set_environment)
#define retro_set_video_refresh (*CORE.set_video_refresh)
#define retro_set_audio_sample (*CORE.set_audio_sample)
#define retro_set_audio_sample_batch (*CORE.set_audio_sample_batch)
#define retro_set_input_poll (*CORE.set_input_poll)
#define retro_set_input_state (*CORE.set_input_state)
#define retro_init (*CORE.init)
#define retro_deinit (*CORE.deinit)
#define retro_get_system_info (*CORE.get_system_info)
#define retro_get_system_av_info (*CORE.get_system_av_info)
#define retro_set_controller_port_device (*CORE.set_controller_port_device)
#define retro_reset (*CORE.reset)
#define retro_run (*CORE.run)
#define retro_serialize_size (*CORE.serialize_size)
#define retro_serialize (*CORE.serialize)
#define retro_unserialize (*CORE.unserialize)
#define retro_cheat_reset (*CORE.cheat_reset)
#define retro_cheat_set (*CORE.cheat_set)
#define retro_load_game (*CORE.load_game)
#define retro_unload_game (*CORE.unload_game)
#define retro_get_memory_data (*CORE.get_memory_data)
#define retro_get_memory_size (*CORE.get_memory_size)

#define COMET_CORE g_coreName
