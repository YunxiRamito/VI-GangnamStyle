#pragma once

#include <cstdint>
#include <string>

namespace vidance {

class GameRuntime;

struct ActiveClipSpec {
    std::string id;
    std::wstring stand_path;
    std::wstring move_path;
    bool loops = true;
    float intro_s = 0.0f;
    float loop_s = 7.233f;
    bool walk = false;
};

// Standalone RAGE9 pose-frame hook engine (eval_pose, fast_pose_job, cloth_job, expr_job).
// Adapted from skicarver522/VI-Emotes (MIT) with added cutscene-character broadcast &
// protagonist fallback support, zero VISE / zero ViceHook dependency.
class PoseHooks {
public:
    PoseHooks();
    ~PoseHooks();

    PoseHooks(const PoseHooks&) = delete;
    PoseHooks& operator=(const PoseHooks&) = delete;

    bool init(GameRuntime* runtime);
    void shutdown();

    bool ready() const noexcept;

    // Synchronizes the pausable animation clock with game pause state.
    void set_paused(bool paused);
    bool is_paused() const noexcept;
    double anim_now_s() const noexcept;

    // Starts/switches an emote clip on `ped` (keyed by its live pose_state pointer).
    bool start_ped(void* ped, const ActiveClipSpec& spec, bool is_player,
                   bool use_move_clip = false, bool keep_phase = false, bool sync_to_player = false);
    void stop_ped(void* ped);
    void stop_all_npcs();
    void stop_all();

    bool is_ped_active(void* ped) const;
    void set_ped_rate(void* ped, float rate);
    // Disables Foot IK ground pinning while ped is airborne / jumping so feet never stretch down.
    void set_ped_airborne(void* ped, bool airborne);
    int active_slot_count() const noexcept;

    // Cutscene broadcast mode:
    // - When `protagonist_only == false` (Ctrl+9 NPC mode ON during cutscene): automatically binds
    //   and dances EVERY humanoid pose_state observed in eval_pose / expr_job / fast_pose_job
    //   (via ped pools OR direct state* bone-table lookup for pure cutscene actors).
    // - When `protagonist_only == true` (Ctrl+9 NPC mode OFF during cutscene): binds matching
    //   protagonist cutscene clones across scene cuts, with anchor-proximity & state* fallback if
    //   gameplay player's pose_state stops evaluating (>0.10s).
    void set_cutscene_broadcast(bool enabled, const ActiveClipSpec& spec,
                                bool protagonist_only, uint32_t player_model_hash,
                                void* player_ped = nullptr,
                                float px = 0.0f, float py = 0.0f, float pz = 0.0f);
    void clear_cutscene_broadcast();

    // Wall-clock timestamp when player's gameplay pose_state was last evaluated by eval_pose.
    double player_pose_last_seen_s() const noexcept;

    // Periodic maintenance (retires finished slots, frees retired Active objects, refreshes slot_hi).
    void tick(double dt);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace vidance
