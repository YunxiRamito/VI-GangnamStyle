#pragma once

#include <string>

namespace vidance {

class MusicPlayer {
public:
    MusicPlayer();
    ~MusicPlayer();

    MusicPlayer(const MusicPlayer&) = delete;
    MusicPlayer& operator=(const MusicPlayer&) = delete;

    bool init();
    void shutdown();

    bool available() const noexcept;
    bool is_playing() const noexcept;

    // Asynchronous gapless WAV playback (intro optional, loop required or standalone).
    bool play(const std::wstring& intro_wav, const std::wstring& loop_wav, bool should_loop, float volume);
    void stop();
    void set_volume(float volume);
    void set_paused(bool paused);

    // Subtle non-blocking confirmation tone (e.g. when toggling F9 NPC mode).
    void play_toggle_cue(bool enabled);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace vidance
