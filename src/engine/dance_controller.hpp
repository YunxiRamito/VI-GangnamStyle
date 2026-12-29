#pragma once

#include <windows.h>

#include <string>

namespace vidance {

// Top-level orchestrator for the standalone VI-GangnamStyle / VI-Dance mod pack:
// - Resolves `mods/vi_dance/` beside `vi_dance_core.dll`
// - Loads/creates `config.ini` and scans `addons/*/emote.json`
// - Drives HotkeyStateMachine (Ctrl+F1..F8 emote slots, F9 NPC / cutscene-all toggle)
// - Keeps MusicPlayer, PoseHooks, and GameRuntime pause & cutscene states in lockstep
class DanceController {
public:
    DanceController();
    ~DanceController();

    DanceController(const DanceController&) = delete;
    DanceController& operator=(const DanceController&) = delete;

    bool init(HMODULE self_module, uintptr_t game_base);
    void tick(double dt);
    void shutdown();

    bool ready() const noexcept;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace vidance
