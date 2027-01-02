#include "audio/audio.h"

#include "miniaudio.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <vector>

namespace rts {

struct AudioImpl {
    ma_engine                               engine{};
    std::vector<std::unique_ptr<ma_sound>>  voices;
};

namespace {

std::filesystem::path resolve_audio_path(const AudioSystem* audio, const std::string& name_or_path) {
    namespace fs = std::filesystem;
    fs::path p(name_or_path);
    if (fs::exists(p)) return p;
    if (audio && !audio->content_root.empty()) {
        fs::path in_content = fs::path(audio->content_root) / "audio" / name_or_path;
        if (fs::exists(in_content)) return in_content;
    }
    return {};
}

void reap_finished_voices(AudioImpl* impl) {
    auto& voices = impl->voices;
    voices.erase(
        std::remove_if(voices.begin(), voices.end(), [](const std::unique_ptr<ma_sound>& s) {
            if (!ma_sound_at_end(s.get())) return false;
            ma_sound_uninit(s.get());
            return true;
        }),
        voices.end());
}

} // namespace

bool audio_init(AudioSystem* audio, const std::string& content_root) {
    if (!audio) return false;
    audio_shutdown(audio);
    audio->content_root = content_root;

    auto* impl = new AudioImpl();
    ma_result res = ma_engine_init(nullptr, &impl->engine);
    if (res != MA_SUCCESS) {
        std::fprintf(stderr, "audio_init: ma_engine_init failed (%d); continuing without audio\n", static_cast<int>(res));
        delete impl;
        return false;
    }

    audio->impl   = impl;
    audio->active = true;
    return true;
}

void audio_shutdown(AudioSystem* audio) {
    if (!audio || !audio->impl) return;
    audio_stop_all(audio);
    ma_engine_uninit(&audio->impl->engine);
    delete audio->impl;
    audio->impl   = nullptr;
    audio->active = false;
}

void audio_set_master_volume(AudioSystem* audio, float volume) {
    if (!audio || !audio->active || !audio->impl) return;
    ma_engine_set_volume(&audio->impl->engine, std::max(0.0f, volume));
}

bool audio_play_file(AudioSystem* audio, const std::string& name_or_path, float volume) {
    if (!audio || !audio->active || !audio->impl) return false;

    reap_finished_voices(audio->impl);

    std::filesystem::path resolved = resolve_audio_path(audio, name_or_path);
    if (resolved.empty()) {
        std::fprintf(stderr, "audio_play_file: file not found: %s\n", name_or_path.c_str());
        return false;
    }

    auto sound = std::make_unique<ma_sound>();
    const std::string path_str = resolved.string();
    ma_result res = ma_sound_init_from_file(
        &audio->impl->engine,
        path_str.c_str(),
        MA_SOUND_FLAG_NO_SPATIALIZATION,
        nullptr,
        nullptr,
        sound.get());
    if (res != MA_SUCCESS) {
        std::fprintf(stderr, "audio_play_file: failed to load '%s' (%d)\n", path_str.c_str(), static_cast<int>(res));
        return false;
    }

    ma_sound_set_volume(sound.get(), std::max(0.0f, volume));
    res = ma_sound_start(sound.get());
    if (res != MA_SUCCESS) {
        ma_sound_uninit(sound.get());
        std::fprintf(stderr, "audio_play_file: failed to start '%s' (%d)\n", path_str.c_str(), static_cast<int>(res));
        return false;
    }

    audio->impl->voices.push_back(std::move(sound));
    return true;
}

void audio_stop_all(AudioSystem* audio) {
    if (!audio || !audio->impl) return;
    for (auto& s : audio->impl->voices) {
        ma_sound_uninit(s.get());
    }
    audio->impl->voices.clear();
}

} // namespace rts
