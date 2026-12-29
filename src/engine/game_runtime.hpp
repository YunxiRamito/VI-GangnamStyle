#pragma once

#include <cstdint>
#include <vector>

namespace vidance {

struct Handle16 {
    uint64_t a = 0;
    uint64_t b = 0;

    bool valid() const noexcept { return a != 0 || b != 0; }
    bool operator==(const Handle16& o) const noexcept { return a == o.a && b == o.b; }
    bool operator!=(const Handle16& o) const noexcept { return !(*this == o); }
};

// Verified GTA VI 1.0.2.1 scrNativeCallContext layout (from 0x000NULL/vicehook core.h, MIT)
struct NativeContext {
    uint64_t* args = nullptr;
    uint64_t* ret = nullptr;
    int32_t argc = 0;
    int32_t retc = 0;
};

struct PlayerSnapshot {
    Handle16 handle{};
    void* ped = nullptr;
    void* pose_state = nullptr;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    uint32_t model_hash = 0;
    bool in_cutscene = false;
    bool is_dead = false;
    bool in_vehicle = false;
    bool is_ragdoll = false;
    bool is_in_air = false;
    bool is_jumping = false;
    bool valid = false;
    double last_script_tick_s = 0.0;
};

// Standalone GTA VI 1.0.2.1 runtime bridge (zero VISE / zero ViceHook).
// Captures player ped handle & cutscene/state from a lightweight PLAYER_PED_ID hook,
// and provides direct memory readers for entity pools, spatial ped grid, pause flags,
// skeleton/bone lookup, and packed entity coordinates.
class GameRuntime {
public:
    GameRuntime();
    ~GameRuntime();

    GameRuntime(const GameRuntime&) = delete;
    GameRuntime& operator=(const GameRuntime&) = delete;

    bool init(uintptr_t game_base);
    void shutdown();

    bool ready() const noexcept;
    uintptr_t game_base() const noexcept;
    bool has_enqueue_pose() const noexcept;

    PlayerSnapshot snapshot() const;

    // Direct memory pause check (fwTimer pause flags + audio engine pause mask).
    bool is_game_paused() const;

    // Cutscene state (from ANIMSCENE::_IS_CUTSCENE_PLAYING on script thread, with safe fallback).
    bool is_in_cutscene() const;

    // Optional walking-speed cap applied ONLY inside PLAYER_PED_ID script-thread hook outside cutscenes.
    void set_walk_speed_override(bool enabled, float max_ratio);

    // Direct memory nearby ped scanner using spatial ped grid + entity pools / ped pool.
    // Excludes `player_ped` and returns up to `max_count` unique ped pointers, closest-first.
    void scan_nearby_peds(void* player_ped, float cx, float cy, float cz, float radius, int max_count,
                          std::vector<void*>& out_peds) const;

    // Collects live CPed* pointers across ALL ped pools (g_EntityPools + fwPool + spatial grid)
    // for cutscene actor resolution (includes `player_ped` if present, deduplicated).
    void collect_all_peds(void* player_ped, float cx, float cy, float cz,
                          std::vector<void*>& out_peds) const;

    // Safe wrappers around verified 1.0.2.1 game functions.
    void* handle_to_entity(const Handle16& h) const;
    bool entity_to_handle(void* ped, Handle16& out) const;
    void* ped_skeleton_of(void* ped) const;
    int bone_index_of(void* ped, uint32_t tag) const;
    int parent_of(void* state, int bone) const;

    // Direct memory entity metadata readers (+0x70/+0x7C packed pos, +0x20 -> +0x60 model hash).
    bool read_entity_pos(void* entity, float& x, float& y, float& z) const;
    uint32_t read_entity_model_hash(void* entity) const;

    static double wall_now_s() noexcept;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace vidance
