#include "music_player.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <mmreg.h>
#include <xaudio2.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace vidance {

namespace {

using PFN_XAudio2Create = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);

struct WavData {
    std::vector<uint8_t> format_bytes; // Raw WAVEFORMATEX (or WAVEFORMATEXTENSIBLE)
    std::vector<uint8_t> pcm_bytes;

    const WAVEFORMATEX* format() const noexcept {
        if (format_bytes.size() < sizeof(WAVEFORMATEX)) {
            return nullptr;
        }
        return reinterpret_cast<const WAVEFORMATEX*>(format_bytes.data());
    }

    bool valid() const noexcept {
        return format() != nullptr && !pcm_bytes.empty();
    }
};

uint16_t read_u16_le(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_u32_le(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

bool load_wav_file(const std::wstring& path, WavData& out) {
    out = WavData{};
    if (path.empty()) {
        return false;
    }

    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) {
        return false;
    }
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        return false;
    }
    const long file_size = std::ftell(f);
    if (file_size < 44 || file_size > 128 * 1024 * 1024) {
        std::fclose(f);
        return false;
    }
    std::rewind(f);

    std::vector<uint8_t> buf(static_cast<size_t>(file_size));
    if (std::fread(buf.data(), 1, buf.size(), f) != buf.size()) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);

    if (std::memcmp(buf.data(), "RIFF", 4) != 0 ||
        std::memcmp(buf.data() + 8, "WAVE", 4) != 0) {
        return false;
    }

    bool have_fmt = false;
    bool have_data = false;

    size_t offset = 12;
    while (offset + 8 <= buf.size()) {
        const uint8_t* hdr = buf.data() + offset;
        const uint32_t chunk_size = read_u32_le(hdr + 4);
        offset += 8;

        if (offset + chunk_size > buf.size()) {
            break;
        }

        if (std::memcmp(hdr, "fmt ", 4) == 0 && chunk_size >= 16) {
            const uint16_t format_tag = read_u16_le(buf.data() + offset);
            const bool supported =
                (format_tag == WAVE_FORMAT_PCM) ||
                (format_tag == WAVE_FORMAT_IEEE_FLOAT) ||
                (format_tag == WAVE_FORMAT_EXTENSIBLE && chunk_size >= sizeof(WAVEFORMATEXTENSIBLE));

            if (supported) {
                const size_t alloc_size = std::max<size_t>(chunk_size, sizeof(WAVEFORMATEX));
                out.format_bytes.assign(alloc_size, 0);
                std::memcpy(out.format_bytes.data(), buf.data() + offset, chunk_size);
                if (chunk_size == 16) {
                    auto* wfx = reinterpret_cast<WAVEFORMATEX*>(out.format_bytes.data());
                    wfx->cbSize = 0;
                }
                have_fmt = true;
            }
        } else if (std::memcmp(hdr, "data", 4) == 0 && chunk_size > 0) {
            out.pcm_bytes.assign(buf.data() + offset, buf.data() + offset + chunk_size);
            have_data = true;
        }

        // RIFF chunks are padded to even byte boundaries
        offset += chunk_size + (chunk_size & 1u);
    }

    return have_fmt && have_data && out.valid();
}

bool formats_match(const WAVEFORMATEX* a, const WAVEFORMATEX* b) noexcept {
    if (!a || !b) return false;
    return a->wFormatTag == b->wFormatTag &&
           a->nChannels == b->nChannels &&
           a->nSamplesPerSec == b->nSamplesPerSec &&
           a->wBitsPerSample == b->wBitsPerSample &&
           a->nBlockAlign == b->nBlockAlign;
}

enum class CommandType {
    Play,
    Stop,
    SetVolume,
    SetPaused,
    ToggleCue,
    Shutdown,
};

struct Command {
    CommandType type = CommandType::Stop;
    std::wstring intro_wav;
    std::wstring loop_wav;
    bool should_loop = true;
    float volume = 0.85f;
    bool flag = false;
};

} // namespace

struct MusicPlayer::Impl {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<Command> queue;
    std::thread worker;

    std::atomic<bool> available{false};
    std::atomic<bool> playing{false};
    bool init_done = false;
    bool started = false;

    // Worker-thread-only state
    HMODULE xaudio_dll = nullptr;
    IXAudio2* xaudio = nullptr;
    IXAudio2MasteringVoice* master_voice = nullptr;

    IXAudio2SourceVoice* music_voice = nullptr;
    std::vector<uint8_t> intro_pcm;
    std::vector<uint8_t> loop_pcm;
    bool paused = false;
    float current_volume = 0.85f;

    IXAudio2SourceVoice* cue_voice = nullptr;
    std::vector<int16_t> cue_pcm;

    void destroy_music_voice() {
        if (music_voice) {
            music_voice->Stop(0);
            music_voice->FlushSourceBuffers();
            music_voice->DestroyVoice();
            music_voice = nullptr;
        }
        intro_pcm.clear();
        loop_pcm.clear();
        paused = false;
        playing.store(false, std::memory_order_release);
    }

    void destroy_cue_voice() {
        if (cue_voice) {
            cue_voice->Stop(0);
            cue_voice->FlushSourceBuffers();
            cue_voice->DestroyVoice();
            cue_voice = nullptr;
        }
        cue_pcm.clear();
    }

    void handle_play(const Command& cmd) {
        destroy_music_voice();
        if (!xaudio) {
            return;
        }

        WavData intro_data;
        WavData loop_data;
        const bool has_intro = !cmd.intro_wav.empty() && load_wav_file(cmd.intro_wav, intro_data);
        const bool has_loop = !cmd.loop_wav.empty() && load_wav_file(cmd.loop_wav, loop_data);

        if (!has_intro && !has_loop) {
            return;
        }

        const WAVEFORMATEX* fmt = nullptr;
        bool use_intro = false;
        bool use_loop = false;

        if (has_intro && has_loop) {
            if (formats_match(intro_data.format(), loop_data.format())) {
                fmt = intro_data.format();
                use_intro = true;
                use_loop = true;
            } else {
                // Mismatched formats: prefer loop track
                fmt = loop_data.format();
                use_loop = true;
            }
        } else if (has_loop) {
            fmt = loop_data.format();
            use_loop = true;
        } else {
            fmt = intro_data.format();
            use_intro = true;
        }

        IXAudio2SourceVoice* voice = nullptr;
        if (FAILED(xaudio->CreateSourceVoice(&voice, fmt)) || !voice) {
            return;
        }

        current_volume = std::clamp(cmd.volume, 0.0f, 2.0f);
        voice->SetVolume(current_volume);

        if (use_intro) {
            intro_pcm = std::move(intro_data.pcm_bytes);
            XAUDIO2_BUFFER buf{};
            buf.AudioBytes = static_cast<UINT32>(intro_pcm.size());
            buf.pAudioData = intro_pcm.data();
            if (!use_loop) {
                buf.Flags = XAUDIO2_END_OF_STREAM;
                buf.LoopCount = cmd.should_loop ? XAUDIO2_LOOP_INFINITE : 0;
            }
            if (FAILED(voice->SubmitSourceBuffer(&buf))) {
                voice->DestroyVoice();
                intro_pcm.clear();
                return;
            }
        }

        if (use_loop) {
            loop_pcm = std::move(loop_data.pcm_bytes);
            XAUDIO2_BUFFER buf{};
            buf.AudioBytes = static_cast<UINT32>(loop_pcm.size());
            buf.pAudioData = loop_pcm.data();
            buf.Flags = XAUDIO2_END_OF_STREAM;
            buf.LoopCount = cmd.should_loop ? XAUDIO2_LOOP_INFINITE : 0;
            if (FAILED(voice->SubmitSourceBuffer(&buf))) {
                voice->DestroyVoice();
                intro_pcm.clear();
                loop_pcm.clear();
                return;
            }
        }

        if (FAILED(voice->Start(0))) {
            voice->DestroyVoice();
            intro_pcm.clear();
            loop_pcm.clear();
            return;
        }

        music_voice = voice;
        paused = false;
        playing.store(true, std::memory_order_release);
    }

    void handle_toggle_cue(bool enabled) {
        if (!xaudio) {
            return;
        }
        destroy_cue_voice();

        constexpr uint32_t kSampleRate = 44100;
        constexpr uint32_t kDurationMs = 60;
        constexpr size_t kSampleCount = (kSampleRate * kDurationMs) / 1000;
        constexpr size_t kRampSamples = (kSampleRate * 5) / 1000;
        constexpr double kTwoPi = 6.28318530717958647692;
        const double freq = enabled ? 880.0 : 523.25;

        cue_pcm.resize(kSampleCount);
        for (size_t i = 0; i < kSampleCount; ++i) {
            double env = 1.0;
            if (i < kRampSamples) {
                env = static_cast<double>(i) / static_cast<double>(kRampSamples);
            } else if (i + kRampSamples > kSampleCount) {
                env = static_cast<double>(kSampleCount - i) / static_cast<double>(kRampSamples);
            }
            const double sample = std::sin(kTwoPi * freq * static_cast<double>(i) / static_cast<double>(kSampleRate));
            cue_pcm[i] = static_cast<int16_t>(sample * env * 12000.0);
        }

        WAVEFORMATEX wfx{};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = 1;
        wfx.nSamplesPerSec = kSampleRate;
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = 2;
        wfx.nAvgBytesPerSec = kSampleRate * 2;
        wfx.cbSize = 0;

        IXAudio2SourceVoice* voice = nullptr;
        if (FAILED(xaudio->CreateSourceVoice(&voice, &wfx)) || !voice) {
            cue_pcm.clear();
            return;
        }

        XAUDIO2_BUFFER buf{};
        buf.AudioBytes = static_cast<UINT32>(cue_pcm.size() * sizeof(int16_t));
        buf.pAudioData = reinterpret_cast<const BYTE*>(cue_pcm.data());
        buf.Flags = XAUDIO2_END_OF_STREAM;

        voice->SetVolume(0.35f);
        if (FAILED(voice->SubmitSourceBuffer(&buf)) || FAILED(voice->Start(0))) {
            voice->DestroyVoice();
            cue_pcm.clear();
            return;
        }

        cue_voice = voice;
    }

    void worker_main() {
        const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool com_inited = SUCCEEDED(com_hr);

        bool ok = false;
        xaudio_dll = LoadLibraryW(L"xaudio2_9.dll");
        if (!xaudio_dll) {
            xaudio_dll = LoadLibraryW(L"xaudio2_8.dll");
        }
        if (xaudio_dll) {
            const FARPROC raw_proc = GetProcAddress(xaudio_dll, "XAudio2Create");
            auto pfn_create = reinterpret_cast<PFN_XAudio2Create>(
                reinterpret_cast<void*>(raw_proc)
            );
            if (pfn_create && SUCCEEDED(pfn_create(&xaudio, 0, XAUDIO2_DEFAULT_PROCESSOR)) && xaudio) {
                if (SUCCEEDED(xaudio->CreateMasteringVoice(&master_voice)) && master_voice) {
                    ok = true;
                }
            }
        }

        available.store(ok, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(mutex);
            init_done = true;
        }
        cv.notify_all();

        if (ok) {
            bool running = true;
            while (running) {
                Command cmd;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    cv.wait(lock, [this]() { return !queue.empty(); });
                    cmd = std::move(queue.front());
                    queue.pop_front();
                }

                switch (cmd.type) {
                    case CommandType::Play:
                        handle_play(cmd);
                        break;
                    case CommandType::Stop:
                        destroy_music_voice();
                        break;
                    case CommandType::SetVolume:
                        current_volume = std::clamp(cmd.volume, 0.0f, 2.0f);
                        if (music_voice) {
                            music_voice->SetVolume(current_volume);
                        }
                        break;
                    case CommandType::SetPaused:
                        if (music_voice && paused != cmd.flag) {
                            paused = cmd.flag;
                            if (paused) {
                                music_voice->Stop(0);
                            } else {
                                music_voice->Start(0);
                            }
                        }
                        break;
                    case CommandType::ToggleCue:
                        handle_toggle_cue(cmd.flag);
                        break;
                    case CommandType::Shutdown:
                        running = false;
                        break;
                }
            }
        }

        destroy_music_voice();
        destroy_cue_voice();
        if (master_voice) {
            master_voice->DestroyVoice();
            master_voice = nullptr;
        }
        if (xaudio) {
            xaudio->Release();
            xaudio = nullptr;
        }
        if (xaudio_dll) {
            FreeLibrary(xaudio_dll);
            xaudio_dll = nullptr;
        }
        if (com_inited) {
            CoUninitialize();
        }
        available.store(false, std::memory_order_release);
    }

    void post(Command&& cmd) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            queue.push_back(std::move(cmd));
        }
        cv.notify_one();
    }
};

MusicPlayer::MusicPlayer() : impl_(new Impl()) {}

MusicPlayer::~MusicPlayer() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool MusicPlayer::init() {
    if (!impl_) {
        return false;
    }
    if (impl_->started) {
        return impl_->available.load(std::memory_order_acquire);
    }

    impl_->init_done = false;
    impl_->started = true;
    impl_->worker = std::thread([this]() { impl_->worker_main(); });

    {
        std::unique_lock<std::mutex> lock(impl_->mutex);
        impl_->cv.wait(lock, [this]() { return impl_->init_done; });
    }

    if (!impl_->available.load(std::memory_order_acquire)) {
        if (impl_->worker.joinable()) {
            impl_->worker.join();
        }
        impl_->started = false;
        return false;
    }
    return true;
}

void MusicPlayer::shutdown() {
    if (!impl_ || !impl_->started) {
        return;
    }
    Command cmd;
    cmd.type = CommandType::Shutdown;
    impl_->post(std::move(cmd));
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
    impl_->started = false;
    impl_->playing.store(false, std::memory_order_release);
}

bool MusicPlayer::available() const noexcept {
    return impl_ && impl_->available.load(std::memory_order_acquire);
}

bool MusicPlayer::is_playing() const noexcept {
    return impl_ && impl_->playing.load(std::memory_order_acquire);
}

bool MusicPlayer::play(
    const std::wstring& intro_wav,
    const std::wstring& loop_wav,
    bool should_loop,
    float volume
) {
    if (!available()) {
        return false;
    }
    if (intro_wav.empty() && loop_wav.empty()) {
        return false;
    }
    Command cmd;
    cmd.type = CommandType::Play;
    cmd.intro_wav = intro_wav;
    cmd.loop_wav = loop_wav;
    cmd.should_loop = should_loop;
    cmd.volume = volume;
    impl_->post(std::move(cmd));
    return true;
}

void MusicPlayer::stop() {
    if (!available()) {
        return;
    }
    Command cmd;
    cmd.type = CommandType::Stop;
    impl_->post(std::move(cmd));
}

void MusicPlayer::set_volume(float volume) {
    if (!available()) {
        return;
    }
    Command cmd;
    cmd.type = CommandType::SetVolume;
    cmd.volume = volume;
    impl_->post(std::move(cmd));
}

void MusicPlayer::set_paused(bool paused) {
    if (!available()) {
        return;
    }
    Command cmd;
    cmd.type = CommandType::SetPaused;
    cmd.flag = paused;
    impl_->post(std::move(cmd));
}

void MusicPlayer::play_toggle_cue(bool enabled) {
    if (!available()) {
        return;
    }
    Command cmd;
    cmd.type = CommandType::ToggleCue;
    cmd.flag = enabled;
    impl_->post(std::move(cmd));
}

} // namespace vidance
