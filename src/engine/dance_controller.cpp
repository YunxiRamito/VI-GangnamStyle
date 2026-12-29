#include "engine/dance_controller.hpp"
#include "engine/game_runtime.hpp"
#include "engine/pose_hooks.hpp"
#include "audio/music_player.hpp"
#include "common/log.hpp"
#include "config/addon_catalog.hpp"
#include "config/hotkey_slots.hpp"

#include <windows.h>

#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace vidance {

namespace {

std::wstring module_dir(HMODULE mod) {
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD n = GetModuleFileNameW(mod, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf))
        return L".";
    std::wstring path(buf, n);
    const size_t slash = path.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? L"." : path.substr(0, slash);
}

bool dir_exists(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool file_exists(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

ActiveClipSpec make_clip_spec(const EmoteAddon& addon) {
    ActiveClipSpec spec{};
    spec.id = addon.id;
    spec.stand_path = addon.stand_clip_path;
    spec.move_path = addon.move_clip_path;
    spec.loops = addon.loops;
    spec.intro_s = addon.intro_s;
    spec.loop_s = addon.loop_s;
    spec.walk = addon.walk;
    return spec;
}

} // namespace

struct DanceController::Impl {
    bool ready = false;
    std::wstring data_dir;
    std::wstring addons_dir;
    std::wstring config_path;

    DanceConfig cfg{};
    std::vector<EmoteAddon> addons;
    ResolvedSlots resolved{};
    std::array<bool, kSlotCount> slot_occupied{};

    HotkeyStateMachine hotkeys{false};
    MusicPlayer music;
    GameRuntime runtime;
    PoseHooks pose;

    const EmoteAddon* active_addon = nullptr;
    bool using_move_clip = false;
    bool was_in_cutscene = false;
    double cutscene_grace_s = 0.0;
    bool last_paused = false;
    bool last_airborne = false;

    double npc_scan_accum = 0.0;
    bool has_prev_pos = false;
    float prev_x = 0.0f;
    float prev_y = 0.0f;
    float prev_z = 0.0f;
    double move_hysteresis_s = 0.0;

    void stop_current_dance() {
        active_addon = nullptr;
        using_move_clip = false;
        last_airborne = false;
        has_prev_pos = false;
        move_hysteresis_s = 0.0;
        hotkeys.set_active_slot(-1);
        runtime.set_walk_speed_override(false, 1.0f);
        pose.clear_cutscene_broadcast();
        pose.stop_all();
        music.stop();
    }

    void recruit_nearby_npcs(const PlayerSnapshot& snap) {
        if (!active_addon || !hotkeys.npc_mode())
            return;
        if (!snap.valid || !snap.ped)
            return;
        std::vector<void*> peds;
        runtime.scan_nearby_peds(snap.ped, snap.x, snap.y, snap.z, cfg.npc_radius, cfg.npc_max, peds);
        const ActiveClipSpec spec = make_clip_spec(*active_addon);
        int added = 0;
        for (void* npc : peds) {
            if (!pose.is_ped_active(npc) && pose.start_ped(npc, spec, false, false, false, true))
                ++added;
        }
        if (added > 0) {
            log_write(LogLevel::Info, "dance_controller: recruited %d nearby NPC(s) (total active slots=%d)",
                      added, pose.active_slot_count());
        }
    }

    void start_slot(int slot_idx, const PlayerSnapshot& snap, bool effective_cutscene) {
        if (slot_idx < 0 || slot_idx >= kSlotCount)
            return;
        const EmoteAddon* addon = resolved.slot_addons[static_cast<size_t>(slot_idx)];
        if (!addon || !addon->valid())
            return;

        if (effective_cutscene && !cfg.allow_in_cutscene) {
            hotkeys.set_active_slot(-1);
            return;
        }

        const bool same_switch = (active_addon != nullptr);
        active_addon = addon;
        using_move_clip = false;
        last_airborne = false;
        has_prev_pos = false;
        move_hysteresis_s = 0.0;

        const ActiveClipSpec spec = make_clip_spec(*addon);

        if (snap.valid && snap.ped) {
            pose.start_ped(snap.ped, spec, true, false, false, false);
            pose.set_ped_airborne(snap.ped, false);
        }

        if (cfg.music_enabled && (!addon->intro_wav_path.empty() || !addon->loop_wav_path.empty())) {
            music.play(addon->intro_wav_path, addon->loop_wav_path, addon->loops, cfg.music_volume);
            if (last_paused)
                music.set_paused(true);
        } else {
            music.stop();
        }

        if (effective_cutscene) {
            pose.set_cutscene_broadcast(true, spec, !hotkeys.npc_mode(), snap.model_hash,
                                        snap.ped, snap.x, snap.y, snap.z);
        } else {
            pose.clear_cutscene_broadcast();
            if (hotkeys.npc_mode()) {
                if (same_switch)
                    pose.stop_all_npcs();
                recruit_nearby_npcs(snap);
            }
        }

        log_write(LogLevel::Info,
                  "dance_controller: started slot %d (%s, cutscene=%d, npc_mode=%d, ped=0x%llX, hash=0x%08X)",
                  slot_idx + 1, addon->id.c_str(), effective_cutscene ? 1 : 0, hotkeys.npc_mode() ? 1 : 0,
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(snap.ped)),
                  static_cast<unsigned>(snap.model_hash));
    }
};

DanceController::DanceController() : impl_(new Impl()) {}
DanceController::~DanceController() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool DanceController::init(HMODULE self_module, uintptr_t game_base) {
    if (!impl_ || !game_base)
        return false;

    const std::wstring dll_dir = module_dir(self_module);
    // Standard layout: `<game>\mods\vi_dance_core.dll` with data in `<game>\mods\vi_dance\`.
    // Also supports `<dll_dir>\mods\vi_dance\` if loaded from game root.
    if (dir_exists(dll_dir + L"\\vi_dance")) {
        impl_->data_dir = dll_dir + L"\\vi_dance";
    } else if (dir_exists(dll_dir + L"\\mods\\vi_dance")) {
        impl_->data_dir = dll_dir + L"\\mods\\vi_dance";
    } else {
        impl_->data_dir = dll_dir + L"\\vi_dance";
        CreateDirectoryW(impl_->data_dir.c_str(), nullptr);
    }

    log_init(impl_->data_dir + L"\\vi_dance.log");
    log_write(LogLevel::Info, "dance_controller: initializing (game_base=0x%llX)",
              static_cast<unsigned long long>(game_base));

    impl_->config_path = impl_->data_dir + L"\\config.ini";
    impl_->addons_dir = impl_->data_dir + L"\\addons";
    if (!dir_exists(impl_->addons_dir))
        CreateDirectoryW(impl_->addons_dir.c_str(), nullptr);

    if (!file_exists(impl_->config_path)) {
        write_default_config_ini(impl_->config_path, impl_->cfg);
    }
    load_config_ini(impl_->config_path, impl_->cfg);

    impl_->addons = scan_addons(impl_->addons_dir);
    impl_->resolved = bind_addons_to_slots(impl_->cfg, impl_->addons);
    for (int i = 0; i < kSlotCount; ++i)
        impl_->slot_occupied[static_cast<size_t>(i)] = (impl_->resolved.slot_addons[static_cast<size_t>(i)] != nullptr);

    impl_->hotkeys.set_npc_mode(impl_->cfg.npc_dance_default);

    log_write(LogLevel::Info, "dance_controller: discovered %zu addon(s), npc_toggle=%s, npc_default=%d, radius=%.1f, max=%d, cutscene=%d, move_while_dancing=%d, walk_switch=%d, limit_speed=%d, music=%d (vol=%.2f)",
              impl_->addons.size(),
              format_hotkey_binding(impl_->cfg.npc_toggle_key).c_str(),
              impl_->cfg.npc_dance_default ? 1 : 0,
              static_cast<double>(impl_->cfg.npc_radius),
              impl_->cfg.npc_max,
              impl_->cfg.allow_in_cutscene ? 1 : 0,
              impl_->cfg.allow_move_while_dancing ? 1 : 0,
              impl_->cfg.allow_walk_switch ? 1 : 0,
              impl_->cfg.limit_move_speed ? 1 : 0,
              impl_->cfg.music_enabled ? 1 : 0,
              static_cast<double>(impl_->cfg.music_volume));

    for (int i = 0; i < kSlotCount; ++i) {
        const EmoteAddon* a = impl_->resolved.slot_addons[static_cast<size_t>(i)];
        const std::string hk = format_hotkey_binding(impl_->cfg.slot_keys[static_cast<size_t>(i)]);
        if (a) {
            log_write(LogLevel::Info, "dance_controller: slot %d [%s] -> %s (loop=%.3fs, move=%d, audio=%d)",
                      i + 1, hk.empty() ? "unbound" : hk.c_str(), a->id.c_str(),
                      static_cast<double>(a->loop_s),
                      !a->move_clip_path.empty() ? 1 : 0,
                      (!a->loop_wav_path.empty() || !a->intro_wav_path.empty()) ? 1 : 0);
        }
    }

    const bool audio_ok = impl_->music.init();
    log_write(audio_ok ? LogLevel::Info : LogLevel::Warn,
              "dance_controller: XAudio2 music player %s", audio_ok ? "ready" : "unavailable");

    if (!impl_->runtime.init(game_base)) {
        log_write(LogLevel::Error, "dance_controller: GameRuntime init failed");
        return false;
    }

    if (!impl_->pose.init(&impl_->runtime)) {
        log_write(LogLevel::Error, "dance_controller: PoseHooks init failed");
        impl_->runtime.shutdown();
        return false;
    }

    impl_->ready = true;
    log_write(LogLevel::Info, "dance_controller: ready");
    return true;
}

void DanceController::tick(double dt) {
    if (!impl_ || !impl_->ready)
        return;

    // 1. Synchronize pause state across PoseHooks animation clock and MusicPlayer in lockstep
    const bool paused = impl_->runtime.is_game_paused();
    if (paused != impl_->last_paused) {
        impl_->last_paused = paused;
        impl_->pose.set_paused(paused);
        impl_->music.set_paused(paused);
    }

    const PlayerSnapshot snap = impl_->runtime.snapshot();
    // If PLAYER_PED_ID has stopped ticking while unpaused (e.g., scripted cinematic cutscene),
    // treat as cutscene fallback so protagonist/all-cast skeleton capture still activates.
    const bool script_stalled_cutscene = !paused && snap.valid &&
        (GameRuntime::wall_now_s() - snap.last_script_tick_s) > 0.35;
    const bool raw_cutscene = snap.in_cutscene || script_stalled_cutscene;
    // Hold cutscene mode across brief 1-5 frame ANIMSCENE flickers during shot/scene cuts
    // so cutscene-bound actors are never dropped mid-transition.
    if (raw_cutscene) {
        impl_->cutscene_grace_s = 0.45;
    } else if (!paused && impl_->cutscene_grace_s > 0.0) {
        impl_->cutscene_grace_s = std::max(0.0, impl_->cutscene_grace_s - dt);
    }
    const bool effective_cutscene = raw_cutscene || (impl_->cutscene_grace_s > 0.0);

    // 2. Poll configurable single-key / combo hotkeys (slot 1..8 + NPC/cutscene-all toggle)
    const HotkeyInput input = poll_win32_hotkeys(impl_->cfg.slot_keys, impl_->cfg.npc_toggle_key, true);
    const HotkeyEvents ev = impl_->hotkeys.update(input, impl_->cfg.slot_keys, impl_->cfg.npc_toggle_key, impl_->slot_occupied);

    if (ev.npc_mode_toggled) {
        log_write(LogLevel::Info, "dance_controller: NPC/Cutscene-All mode %s", ev.npc_mode_now ? "ON" : "OFF");
        if (impl_->cfg.feedback_beep)
            impl_->music.play_toggle_cue(ev.npc_mode_now);

        if (impl_->active_addon) {
            const ActiveClipSpec spec = make_clip_spec(*impl_->active_addon);
            if (effective_cutscene && impl_->cfg.allow_in_cutscene) {
                if (!ev.npc_mode_now)
                    impl_->pose.stop_all_npcs();
                impl_->pose.set_cutscene_broadcast(true, spec, !ev.npc_mode_now, snap.model_hash,
                                                   snap.ped, snap.x, snap.y, snap.z);
            } else {
                if (ev.npc_mode_now)
                    impl_->recruit_nearby_npcs(snap);
                else
                    impl_->pose.stop_all_npcs();
            }
        }
    }

    if (ev.stop_dance) {
        log_write(LogLevel::Info, "dance_controller: stopping dance");
        impl_->stop_current_dance();
    } else if (ev.start_or_switch) {
        impl_->start_slot(ev.target_slot, snap, effective_cutscene);
    }

    // 3. Active dance maintenance (cutscene transitions, walk/stand switching, NPC recruitment)
    if (impl_->active_addon) {
        const ActiveClipSpec spec = make_clip_spec(*impl_->active_addon);

        if (effective_cutscene != impl_->was_in_cutscene) {
            log_write(LogLevel::Info,
                      "dance_controller: cutscene %d -> %d (ped=0x%llX state=0x%llX hash=0x%08X)",
                      impl_->was_in_cutscene ? 1 : 0, effective_cutscene ? 1 : 0,
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(snap.ped)),
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(snap.pose_state)),
                      static_cast<unsigned>(snap.model_hash));
        }

        if (effective_cutscene) {
            if (impl_->cfg.allow_in_cutscene) {
                impl_->runtime.set_walk_speed_override(false, 1.0f);
                // Keep slot 0 continuously rebound to live PLAYER_PED_ID & its live pose_state
                // across scene cuts and Jason<->Lucia switches inside cutscenes!
                if (snap.valid && snap.ped && !impl_->pose.is_ped_active(snap.ped)) {
                    log_write(LogLevel::Info,
                              "dance_controller: rebinding slot 0 during cutscene (ped=0x%llX state=0x%llX)",
                              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(snap.ped)),
                              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(snap.pose_state)));
                    impl_->pose.start_ped(snap.ped, spec, true, false, true, false);
                    impl_->pose.set_ped_airborne(snap.ped, false);
                }
                impl_->pose.set_cutscene_broadcast(true, spec, !impl_->hotkeys.npc_mode(), snap.model_hash,
                                                   snap.ped, snap.x, snap.y, snap.z);
            } else {
                impl_->stop_current_dance();
            }
        } else {
            if (impl_->was_in_cutscene) {
                impl_->pose.clear_cutscene_broadcast();
                impl_->has_prev_pos = false;
                impl_->move_hysteresis_s = 0.0;
                if (snap.valid && snap.ped && !impl_->pose.is_ped_active(snap.ped)) {
                    log_write(LogLevel::Info,
                              "dance_controller: rebinding slot 0 after cutscene exit (ped=0x%llX state=0x%llX)",
                              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(snap.ped)),
                              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(snap.pose_state)));
                    impl_->pose.start_ped(snap.ped, spec, true, impl_->using_move_clip, true, false);
                }
            }

            // Outside cutscene: stop if player dies, ragdolls, or enters a vehicle
            if (snap.is_dead || snap.is_ragdoll || snap.in_vehicle) {
                log_write(LogLevel::Info, "dance_controller: auto-stopping (dead=%d ragdoll=%d veh=%d)",
                          snap.is_dead ? 1 : 0, snap.is_ragdoll ? 1 : 0, snap.in_vehicle ? 1 : 0);
                impl_->stop_current_dance();
            } else if (snap.valid && snap.ped) {
                // Rebind smoothly if the player ped pointer or skeleton state swapped
                if (!impl_->pose.is_ped_active(snap.ped)) {
                    log_write(LogLevel::Info,
                              "dance_controller: rebinding slot 0 in gameplay (ped=0x%llX state=0x%llX move=%d)",
                              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(snap.ped)),
                              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(snap.pose_state)),
                              impl_->using_move_clip ? 1 : 0);
                    impl_->pose.start_ped(snap.ped, spec, true, impl_->using_move_clip, true, false);
                }
                float h_speed = 0.0f;
                float v_speed = 0.0f;
                if (impl_->has_prev_pos && dt > 1e-4 && !paused) {
                    const float dx = snap.x - impl_->prev_x;
                    const float dy = snap.y - impl_->prev_y;
                    const float dz = snap.z - impl_->prev_z;
                    h_speed = std::hypot(dx, dy) / static_cast<float>(dt);
                    v_speed = dz / static_cast<float>(dt);
                }
                impl_->prev_x = snap.x;
                impl_->prev_y = snap.y;
                impl_->prev_z = snap.z;
                impl_->has_prev_pos = true;

                const bool is_airborne = snap.is_in_air || snap.is_jumping || (std::fabs(v_speed) > 0.65f);
                const bool is_moving = (h_speed > 0.35f) || is_airborne;

                // Disable Foot IK ground pinning whenever jumping / airborne so feet never stretch down
                impl_->pose.set_ped_airborne(snap.ped, is_airborne);
                impl_->last_airborne = is_airborne;

                if (!impl_->cfg.allow_move_while_dancing) {
                    impl_->runtime.set_walk_speed_override(false, 1.0f);
                    if (is_moving && !paused) {
                        log_write(LogLevel::Info, "dance_controller: auto-stopping on movement (allow_move_while_dancing=0)");
                        impl_->stop_current_dance();
                    }
                } else {
                    // Allow free walking, running, sprinting, and jumping at native speed unless limit_move_speed=true
                    if (impl_->cfg.limit_move_speed && impl_->active_addon->walk && !paused)
                        impl_->runtime.set_walk_speed_override(true, impl_->active_addon->move_speed);
                    else
                        impl_->runtime.set_walk_speed_override(false, 1.0f);

                    // Seamlessly switch stand.dat <-> move.dat on the same musical beat when moving/jumping
                    if (impl_->cfg.allow_walk_switch && !impl_->active_addon->move_clip_path.empty() && !paused) {
                        if (is_moving != impl_->using_move_clip) {
                            impl_->move_hysteresis_s += dt;
                            if (impl_->move_hysteresis_s >= 0.10) {
                                impl_->using_move_clip = is_moving;
                                impl_->move_hysteresis_s = 0.0;
                                impl_->pose.start_ped(snap.ped, spec, true, is_moving, true, false);
                                impl_->pose.set_ped_airborne(snap.ped, is_airborne);
                            }
                        } else {
                            impl_->move_hysteresis_s = 0.0;
                        }
                    }
                }

                // Periodic nearby NPC recruitment when NPC toggle mode is ON
                if (impl_->active_addon && impl_->hotkeys.npc_mode()) {
                    impl_->npc_scan_accum += dt;
                    if (impl_->npc_scan_accum >= 0.5) {
                        impl_->npc_scan_accum = 0.0;
                        impl_->recruit_nearby_npcs(snap);
                    }
                }
            }
        }
    }

    impl_->was_in_cutscene = effective_cutscene;
    impl_->pose.tick(dt);
}

void DanceController::shutdown() {
    if (!impl_)
        return;
    impl_->ready = false;
    impl_->stop_current_dance();
    impl_->pose.shutdown();
    impl_->runtime.shutdown();
    impl_->music.shutdown();
    log_write(LogLevel::Info, "dance_controller: shutdown complete");
    log_shutdown();
}

bool DanceController::ready() const noexcept { return impl_ && impl_->ready; }

} // namespace vidance
