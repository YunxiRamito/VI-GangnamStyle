#include "config/hotkey_slots.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace vidance {

HotkeyStateMachine::HotkeyStateMachine(bool initial_npc_mode) noexcept
    : npc_mode_(initial_npc_mode) {}

bool HotkeyStateMachine::binding_active(const HotkeyBinding& binding,
                                        bool key_down,
                                        bool ctrl_down,
                                        bool alt_down,
                                        bool shift_down,
                                        bool shift_conflicts_with_vk) noexcept {
    if (!binding.bound() || !key_down) {
        return false;
    }
    if (binding.has_modifier()) {
        return (ctrl_down == binding.ctrl) &&
               (alt_down == binding.alt) &&
               (shift_down == binding.shift);
    }
    // Single-key binding: reject Ctrl/Alt so Ctrl+Key or Alt+Key combos never double-fire.
    // Permit Shift (sprinting in GTA VI!) unless another binding explicitly uses Shift+<same VK>.
    if (ctrl_down || alt_down) {
        return false;
    }
    if (shift_down && shift_conflicts_with_vk) {
        return false;
    }
    return true;
}

HotkeyEvents HotkeyStateMachine::update(const HotkeyInput& input,
                                        const std::array<HotkeyBinding, kSlotCount>& slot_keys,
                                        const HotkeyBinding& npc_toggle_key,
                                        const std::array<bool, kSlotCount>& slot_occupied) noexcept {
    HotkeyEvents events{};

    auto has_shift_combo_for = [&](uint32_t vk) noexcept -> bool {
        if (vk == 0) return false;
        for (int i = 0; i < kSlotCount; ++i) {
            if (slot_keys[static_cast<size_t>(i)].vk == vk &&
                slot_keys[static_cast<size_t>(i)].shift) {
                return true;
            }
        }
        return npc_toggle_key.vk == vk && npc_toggle_key.shift;
    };

    // Check slot hotkeys (first newly triggered occupied slot wins per tick)
    bool slot_action_emitted = false;
    for (int i = 0; i < kSlotCount; ++i) {
        const size_t idx = static_cast<size_t>(i);
        const bool shift_conflict = has_shift_combo_for(slot_keys[idx].vk);
        const bool active = binding_active(slot_keys[idx],
                                           input.slot_key_down[idx],
                                           input.ctrl_down,
                                           input.alt_down,
                                           input.shift_down,
                                           shift_conflict);
        const bool rising = active && !prev_slot_active_[idx];
        prev_slot_active_[idx] = active;

        if (rising && !slot_action_emitted && slot_occupied[idx]) {
            slot_action_emitted = true;
            if (active_slot_ == i) {
                events.stop_dance = true;
                active_slot_ = -1;
            } else {
                events.start_or_switch = true;
                events.target_slot = i;
                active_slot_ = i;
            }
        }
    }

    // Independent NPC / cutscene-all toggle hotkey
    const bool npc_shift_conflict = has_shift_combo_for(npc_toggle_key.vk);
    const bool npc_active = binding_active(npc_toggle_key,
                                           input.npc_key_down,
                                           input.ctrl_down,
                                           input.alt_down,
                                           input.shift_down,
                                           npc_shift_conflict);
    const bool npc_rising = npc_active && !prev_npc_active_;
    prev_npc_active_ = npc_active;

    if (npc_rising) {
        npc_mode_ = !npc_mode_;
        events.npc_mode_toggled = true;
        events.npc_mode_now = npc_mode_;
    }

    return events;
}

HotkeyInput poll_win32_hotkeys(const std::array<HotkeyBinding, kSlotCount>& slot_keys,
                               const HotkeyBinding& npc_toggle_key,
                               bool require_foreground) {
    HotkeyInput out{};

    if (require_foreground) {
        HWND fg = GetForegroundWindow();
        if (!fg) {
            return out;
        }
        DWORD fg_pid = 0;
        GetWindowThreadProcessId(fg, &fg_pid);
        if (fg_pid != GetCurrentProcessId()) {
            return out;
        }
    }

    auto key_down = [](uint32_t vk) noexcept -> bool {
        if (vk == 0 || vk > 0xFEu) return false;
        return (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0;
    };

    out.ctrl_down = key_down(VK_CONTROL);
    out.alt_down = key_down(VK_MENU);
    out.shift_down = key_down(VK_SHIFT);

    for (int i = 0; i < kSlotCount; ++i) {
        out.slot_key_down[static_cast<size_t>(i)] = key_down(slot_keys[static_cast<size_t>(i)].vk);
    }
    out.npc_key_down = key_down(npc_toggle_key.vk);

    return out;
}

} // namespace vidance
