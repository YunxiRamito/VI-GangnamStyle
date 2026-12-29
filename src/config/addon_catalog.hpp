#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace vidance {

inline constexpr int kSlotCount = 8;

struct HotkeyBinding {
    uint32_t vk = 0; // 0 = unbound
    bool ctrl = false;
    bool alt = false;
    bool shift = false;

    bool bound() const noexcept { return vk != 0; }
    bool has_modifier() const noexcept { return ctrl || alt || shift; }
    bool operator==(const HotkeyBinding& other) const noexcept = default;
};

struct LocalizedTitle {
    std::string zh_cn;
    std::string zh_tw;
    std::string en;
    std::string ja;
};

struct EmoteAddon {
    std::string id;
    std::string version = "1.0.0";
    std::string author;
    LocalizedTitle titles;
    float intro_s = 0.0f;
    float loop_s = 7.233f;
    bool loops = true;
    bool walk = false;
    float move_speed = 1.0f;
    bool forward_only = true;
    int default_slot = 0; // 1..8, or 0 = unassigned

    // Resolved absolute paths on disk (empty if optional asset absent)
    std::wstring addon_dir;
    std::wstring stand_clip_path;
    std::wstring move_clip_path;
    std::wstring intro_wav_path;
    std::wstring loop_wav_path;
    std::wstring icon_path;

    bool valid() const noexcept {
        return !id.empty() && !stand_clip_path.empty();
    }
};

struct DanceConfig {
    // Slot 1..8 -> addon id (empty string = auto-assign / unbound)
    std::array<std::string, kSlotCount> slots{};

    // Slot 1..8 -> configurable single key or modifier combo (default Ctrl+1 .. Ctrl+8)
    std::array<HotkeyBinding, kSlotCount> slot_keys{{
        {'1', true, false, false}, // Ctrl+1
        {'2', true, false, false}, // Ctrl+2
        {'3', true, false, false}, // Ctrl+3
        {'4', true, false, false}, // Ctrl+4
        {'5', true, false, false}, // Ctrl+5
        {'6', true, false, false}, // Ctrl+6
        {'7', true, false, false}, // Ctrl+7
        {'8', true, false, false}, // Ctrl+8
    }};

    // Virtual-key binding for NPC / cutscene-all dance toggle (default Ctrl+9)
    HotkeyBinding npc_toggle_key{'9', true, false, false};

    bool npc_dance_default = false;
    float npc_radius = 45.0f;
    int npc_max = 64;

    bool music_enabled = true;
    float music_volume = 0.85f;
    bool feedback_beep = true;

    bool allow_in_cutscene = true;
    // Allow playing dance animation while walking, running, sprinting, and jumping
    bool allow_move_while_dancing = true;
    // Switch to move.dat when moving if the addon provides one
    bool allow_walk_switch = true;
    // When false (default), keep full native run/sprint/jump speed while dancing;
    // when true, clamp walking speed to the emote's authored move_speed
    bool limit_move_speed = false;
    bool lock_rotation = false;
};

// Parse Launcher VI vi-menu.json compatible hotkey string:
//   "" or "none" -> unbound (returns true, out.vk = 0)
//   "[Ctrl+][Alt+][Shift+](A-Z|0-9|F1-F12|Space|Enter|Left|Right|Up|Down|Home|End|
//                           PageUp|PageDown|Insert|Delete|NumPad0-9|NumPadAdd|NumPadSubtract|
//                           NumPadMultiply|NumPadDivide|NumPadDecimal|NumPadEnter|0xXX)"
bool parse_hotkey_binding(const std::string& spec, HotkeyBinding& out);
std::string format_hotkey_binding(const HotkeyBinding& binding);

// Convenience legacy overload
bool parse_hotkey_spec(const std::string& spec, uint32_t& out_vk, bool& out_require_ctrl);
std::string format_hotkey_spec(uint32_t vk, bool require_ctrl);

// Scan `<addons_root>/<subdir>/emote.json` and return sorted valid addons.
std::vector<EmoteAddon> scan_addons(const std::wstring& addons_root);

// Parse a single `emote.json` file (relative asset paths resolved against addon_dir).
bool parse_emote_json_file(const std::wstring& json_path, const std::wstring& addon_dir, EmoteAddon& out);

// Load/write `config.ini`. Missing file returns defaults (does not fail).
bool load_config_ini(const std::wstring& ini_path, DanceConfig& cfg);
bool write_default_config_ini(const std::wstring& ini_path, const DanceConfig& cfg);

// Resolve final 8 slot bindings: keeps explicit `cfg.slots`, then places remaining discovered
// addons into their requested `default_slot` (if empty) or first empty slot.
struct ResolvedSlots {
    std::array<const EmoteAddon*, kSlotCount> slot_addons{};
    std::unordered_map<std::string, const EmoteAddon*> by_id;
};

ResolvedSlots bind_addons_to_slots(const DanceConfig& cfg, const std::vector<EmoteAddon>& addons);

} // namespace vidance
