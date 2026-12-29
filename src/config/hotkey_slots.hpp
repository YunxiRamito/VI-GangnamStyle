#pragma once

#include "config/addon_catalog.hpp"

#include <array>
#include <cstdint>

namespace vidance {

struct HotkeyInput {
    bool ctrl_down = false;
    bool alt_down = false;
    bool shift_down = false;
    std::array<bool, kSlotCount> slot_key_down{}; // live down state of cfg.slot_keys[i].vk
    bool npc_key_down = false;                    // live down state of cfg.npc_toggle_key.vk
};

struct HotkeyEvents {
    bool start_or_switch = false;
    bool stop_dance = false;
    int target_slot = -1; // 0..7 when start_or_switch == true
    bool npc_mode_toggled = false;
    bool npc_mode_now = false;
};

class HotkeyStateMachine {
public:
    explicit HotkeyStateMachine(bool initial_npc_mode = false) noexcept;

    // Evaluates whether `binding` is currently satisfied given modifier state and key state.
    // Single-key bindings (no Ctrl/Alt/Shift) allow Shift (sprinting in GTA VI!) unless
    // `shift_conflicts_with_vk` is true, while rejecting Ctrl/Alt so combo bindings never bleed.
    static bool binding_active(const HotkeyBinding& binding,
                               bool key_down,
                               bool ctrl_down,
                               bool alt_down,
                               bool shift_down,
                               bool shift_conflicts_with_vk) noexcept;

    // Edge-triggered update supporting arbitrary single-key OR combo-key bindings for
    // all 8 slots plus the NPC/cutscene toggle key.
    HotkeyEvents update(const HotkeyInput& input,
                        const std::array<HotkeyBinding, kSlotCount>& slot_keys,
                        const HotkeyBinding& npc_toggle_key,
                        const std::array<bool, kSlotCount>& slot_occupied) noexcept;

    void set_active_slot(int slot_index) noexcept { active_slot_ = slot_index; }
    int active_slot() const noexcept { return active_slot_; }

    void set_npc_mode(bool on) noexcept { npc_mode_ = on; }
    bool npc_mode() const noexcept { return npc_mode_; }

private:
    std::array<bool, kSlotCount> prev_slot_active_{};
    bool prev_npc_active_ = false;
    int active_slot_ = -1;
    bool npc_mode_ = false;
};

// Reads live Win32 key states for all configured slot bindings and the NPC toggle key.
HotkeyInput poll_win32_hotkeys(const std::array<HotkeyBinding, kSlotCount>& slot_keys,
                               const HotkeyBinding& npc_toggle_key,
                               bool require_foreground = true);

} // namespace vidance
