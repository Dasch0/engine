#pragma once

#include <string>

namespace rts {

struct AudioImpl;

struct AudioSystem {
    AudioImpl*  impl = nullptr;
    std::string content_root;
    bool        active = false;
};

bool audio_init(AudioSystem* audio, const std::string& content_root);
void audio_shutdown(AudioSystem* audio);
void audio_set_master_volume(AudioSystem* audio, float volume);
bool audio_play_file(AudioSystem* audio, const std::string& name_or_path, float volume = 1.0f);
void audio_stop_all(AudioSystem* audio);

} // namespace rts
