#include "common/log.hpp"
#include "config/addon_catalog.hpp"
#include "config/hotkey_slots.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

struct TempDirGuard {
    fs::path root;
    explicit TempDirGuard(fs::path p) : root(std::move(p)) {
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root, ec);
    }
    ~TempDirGuard() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

void write_text_file(const fs::path& p, const std::string& content) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream ofs(p, std::ios::binary);
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void test_hotkey_bindings() {
    vidance::HotkeyBinding b{};

    // Single keys
    CHECK(vidance::parse_hotkey_binding("F9", b));
    CHECK(b.vk == 0x78u && !b.ctrl && !b.alt && !b.shift);
    CHECK(vidance::format_hotkey_binding(b) == "F9");

    CHECK(vidance::parse_hotkey_binding("g", b));
    CHECK(b.vk == static_cast<uint32_t>('G') && !b.has_modifier());
    CHECK(vidance::format_hotkey_binding(b) == "G");

    CHECK(vidance::parse_hotkey_binding("NumPad1", b));
    CHECK(b.vk == 0x61u && !b.has_modifier());
    CHECK(vidance::format_hotkey_binding(b) == "NumPad1");

    CHECK(vidance::parse_hotkey_binding("Space", b));
    CHECK(b.vk == 0x20u && !b.has_modifier());
    CHECK(vidance::format_hotkey_binding(b) == "Space");

    // Combo keys (Ctrl / Alt / Shift)
    CHECK(vidance::parse_hotkey_binding("Ctrl+F1", b));
    CHECK(b.vk == 0x70u && b.ctrl && !b.alt && !b.shift);
    CHECK(vidance::format_hotkey_binding(b) == "Ctrl+F1");

    CHECK(vidance::parse_hotkey_binding("Alt+Shift+G", b));
    CHECK(b.vk == static_cast<uint32_t>('G') && !b.ctrl && b.alt && b.shift);
    CHECK(vidance::format_hotkey_binding(b) == "Alt+Shift+G");

    CHECK(vidance::parse_hotkey_binding("  ctrl + alt + shift + f12 ", b));
    CHECK(b.vk == 0x7Bu && b.ctrl && b.alt && b.shift);
    CHECK(vidance::format_hotkey_binding(b) == "Ctrl+Alt+Shift+F12");

    // Empty / none -> unbound
    CHECK(vidance::parse_hotkey_binding("", b));
    CHECK(!b.bound());
    CHECK(vidance::format_hotkey_binding(b).empty());

    CHECK(vidance::parse_hotkey_binding("none", b));
    CHECK(!b.bound());

    // Hex fallback
    CHECK(vidance::parse_hotkey_binding("0x78", b));
    CHECK(b.vk == 0x78u);
    CHECK(vidance::format_hotkey_binding(b) == "F9");

    // Invalid specs
    CHECK(!vidance::parse_hotkey_binding("F0", b));
    CHECK(!vidance::parse_hotkey_binding("F13", b));
    CHECK(!vidance::parse_hotkey_binding("Win+F1", b));
    CHECK(!vidance::parse_hotkey_binding("Ctrl+", b));
    CHECK(!vidance::parse_hotkey_binding("Ctrl+Ctrl+F1", b));
    CHECK(!vidance::parse_hotkey_binding("0x00", b));
    CHECK(!vidance::parse_hotkey_binding("0x100", b));
    CHECK(!vidance::parse_hotkey_binding("0xZZ", b));
}

void test_emote_json_parsing(const fs::path& tmp_root) {
    const fs::path addon_dir = tmp_root / L"valid_gangnam";
    write_text_file(addon_dir / L"stand.dat", "STAND");
    write_text_file(addon_dir / L"move.dat", "MOVE");
    write_text_file(addon_dir / L"loop.wav", "RIFF");
    write_text_file(addon_dir / L"icon.png", "PNG");

    const std::string valid_json = R"({
      "schema": 1,
      "id": "gangnamstyle",
      "version": "1.2.3",
      "author": "VI-GangnamStyle",
      "titles": {
        "zh-CN": "\u6c5f\u5357Style",
        "zh-TW": "\u6c5f\u5357Style",
        "en": "Gangnam Style",
        "ja": "\u30ab\u30f3\u30ca\u30e0\u30b9\u30bf\u30a4\u30eb"
      },
      "intro_s": 0.5,
      "loop_s": 7.233,
      "loops": true,
      "walk": true,
      "move_speed": 1.066,
      "forward_only": true,
      "default_slot": 1,
      "files": {
        "stand": "stand.dat",
        "move": "move.dat",
        "loop_audio": "loop.wav",
        "intro_audio": "",
        "icon": "icon.png"
      }
    })";
    write_text_file(addon_dir / L"emote.json", valid_json);

    vidance::EmoteAddon addon;
    CHECK(vidance::parse_emote_json_file((addon_dir / L"emote.json").wstring(), addon_dir.wstring(), addon));
    CHECK(addon.valid());
    CHECK(addon.id == "gangnamstyle");
    CHECK(addon.version == "1.2.3");
    CHECK(addon.titles.en == "Gangnam Style");
    CHECK(!addon.titles.zh_cn.empty());
    CHECK(std::fabs(addon.intro_s - 0.5f) < 1e-4f);
    CHECK(std::fabs(addon.loop_s - 7.233f) < 1e-4f);
    CHECK(addon.loops && addon.walk && addon.forward_only);
    CHECK(std::fabs(addon.move_speed - 1.066f) < 1e-4f);
    CHECK(addon.default_slot == 1);
    CHECK(!addon.stand_clip_path.empty());
    CHECK(!addon.move_clip_path.empty());
    CHECK(addon.intro_wav_path.empty());
    CHECK(!addon.loop_wav_path.empty());
    CHECK(!addon.icon_path.empty());

    // Path traversal rejection on stand
    const fs::path evil_dir = tmp_root / L"evil_traversal";
    write_text_file(tmp_root / L"evil.dat", "EVIL");
    write_text_file(evil_dir / L"emote.json", R"({
      "schema": 1, "id": "evil",
      "files": { "stand": "../evil.dat" }
    })");
    vidance::EmoteAddon bad;
    CHECK(!vidance::parse_emote_json_file((evil_dir / L"emote.json").wstring(), evil_dir.wstring(), bad));

    // Path traversal rejection on optional move
    const fs::path evil_opt_dir = tmp_root / L"evil_opt";
    write_text_file(evil_opt_dir / L"stand.dat", "STAND");
    write_text_file(evil_opt_dir / L"emote.json", R"({
      "schema": 1, "id": "evil_opt",
      "files": { "stand": "stand.dat", "move": "..\\evil.dat" }
    })");
    CHECK(!vidance::parse_emote_json_file((evil_opt_dir / L"emote.json").wstring(), evil_opt_dir.wstring(), bad));

    // Missing required stand.dat
    const fs::path missing_stand_dir = tmp_root / L"missing_stand";
    write_text_file(missing_stand_dir / L"emote.json", R"({
      "schema": 1, "id": "missing_stand",
      "files": { "stand": "nonexistent.dat" }
    })");
    CHECK(!vidance::parse_emote_json_file((missing_stand_dir / L"emote.json").wstring(), missing_stand_dir.wstring(), bad));
}

void test_scan_and_bind_slots(const fs::path& tmp_root) {
    const fs::path addons_root = tmp_root / L"addons";

    auto make_addon = [&](const std::string& id, int default_slot) {
        const fs::path dir = addons_root / id;
        write_text_file(dir / L"stand.dat", "S");
        const std::string json =
            "{\"schema\":1,\"id\":\"" + id + "\",\"default_slot\":" +
            std::to_string(default_slot) + ",\"files\":{\"stand\":\"stand.dat\"}}";
        write_text_file(dir / L"emote.json", json);
    };

    make_addon("z_unassigned", 0);
    make_addon("a_unassigned", 0);
    make_addon("gangnamstyle", 1);
    make_addon("dance_slot3", 3);
    make_addon("dance_slot3_conflict", 3);
    make_addon("dance_extra_1", 0);
    make_addon("dance_extra_2", 0);
    make_addon("dance_extra_3", 0);
    make_addon("dance_extra_4", 0);
    make_addon("dance_extra_5", 0);

    const auto addons = vidance::scan_addons(addons_root.wstring());
    CHECK(addons.size() == 10);
    CHECK(addons[0].id == "gangnamstyle");
    CHECK(addons[1].id == "dance_slot3");

    vidance::DanceConfig cfg{};
    cfg.slots[0] = "z_unassigned";
    cfg.slots[7] = "gangnamstyle";
    cfg.slots[6] = "nonexistent_addon";

    const auto resolved = vidance::bind_addons_to_slots(cfg, addons);
    CHECK(resolved.by_id.size() == 10);
    CHECK(resolved.slot_addons[0] != nullptr && resolved.slot_addons[0]->id == "z_unassigned");
    CHECK(resolved.slot_addons[7] != nullptr && resolved.slot_addons[7]->id == "gangnamstyle");
    CHECK(resolved.slot_addons[2] != nullptr && resolved.slot_addons[2]->id == "dance_slot3");
    for (int i = 0; i < vidance::kSlotCount; ++i) {
        CHECK(resolved.slot_addons[static_cast<size_t>(i)] != nullptr);
    }
}

void test_config_ini(const fs::path& tmp_root) {
    const fs::path missing_ini = tmp_root / L"does_not_exist.ini";
    vidance::DanceConfig def_cfg{};
    def_cfg.npc_max = 999;
    CHECK(vidance::load_config_ini(missing_ini.wstring(), def_cfg));
    // Default config: Ctrl+1..Ctrl+8 for slots, Ctrl+9 for NPC toggle
    CHECK(def_cfg.npc_toggle_key.vk == static_cast<uint32_t>('9') && def_cfg.npc_toggle_key.ctrl &&
          !def_cfg.npc_toggle_key.alt && !def_cfg.npc_toggle_key.shift);
    CHECK(def_cfg.slot_keys[0].vk == static_cast<uint32_t>('1') && def_cfg.slot_keys[0].ctrl);
    CHECK(def_cfg.slot_keys[7].vk == static_cast<uint32_t>('8') && def_cfg.slot_keys[7].ctrl);
    CHECK(vidance::format_hotkey_binding(def_cfg.slot_keys[0]) == "Ctrl+1");
    CHECK(vidance::format_hotkey_binding(def_cfg.npc_toggle_key) == "Ctrl+9");
    CHECK(def_cfg.allow_move_while_dancing);
    CHECK(!def_cfg.limit_move_speed);
    CHECK(def_cfg.npc_max == 64);

    // Round-trip write & load with single-key slot + combo slot + movement flags
    vidance::DanceConfig write_cfg{};
    write_cfg.slots[0] = "gangnamstyle";
    write_cfg.slots[1] = "moonwalk";
    write_cfg.slot_keys[0] = vidance::HotkeyBinding{static_cast<uint32_t>('G'), false, false, false}; // single key!
    write_cfg.slot_keys[1] = vidance::HotkeyBinding{0x71u, false, true, true}; // Alt+Shift+F2
    write_cfg.slot_keys[2] = vidance::HotkeyBinding{}; // unbound
    write_cfg.npc_toggle_key = vidance::HotkeyBinding{0x78u, true, false, false}; // Ctrl+F9
    write_cfg.npc_dance_default = true;
    write_cfg.npc_radius = 120.5f;
    write_cfg.npc_max = 96;
    write_cfg.music_enabled = false;
    write_cfg.music_volume = 1.25f;
    write_cfg.feedback_beep = false;
    write_cfg.allow_in_cutscene = false;
    write_cfg.allow_move_while_dancing = false;
    write_cfg.allow_walk_switch = false;
    write_cfg.limit_move_speed = true;
    write_cfg.lock_rotation = true;

    const fs::path ini_path = tmp_root / L"cfg" / L"config.ini";
    CHECK(vidance::write_default_config_ini(ini_path.wstring(), write_cfg));

    vidance::DanceConfig read_cfg{};
    CHECK(vidance::load_config_ini(ini_path.wstring(), read_cfg));
    CHECK(read_cfg.slots[0] == "gangnamstyle");
    CHECK(read_cfg.slots[1] == "moonwalk");
    CHECK(read_cfg.slot_keys[0] == write_cfg.slot_keys[0]);
    CHECK(read_cfg.slot_keys[1] == write_cfg.slot_keys[1]);
    CHECK(!read_cfg.slot_keys[2].bound());
    CHECK(read_cfg.npc_toggle_key == write_cfg.npc_toggle_key);
    CHECK(read_cfg.npc_dance_default);
    CHECK(std::fabs(read_cfg.npc_radius - 120.5f) < 1e-2f);
    CHECK(read_cfg.npc_max == 96);
    CHECK(!read_cfg.music_enabled);
    CHECK(std::fabs(read_cfg.music_volume - 1.25f) < 1e-3f);
    CHECK(!read_cfg.feedback_beep);
    CHECK(!read_cfg.allow_in_cutscene);
    CHECK(!read_cfg.allow_move_while_dancing);
    CHECK(!read_cfg.allow_walk_switch);
    CHECK(read_cfg.limit_move_speed);
    CHECK(read_cfg.lock_rotation);
}

void test_hotkey_state_machine() {
    vidance::DanceConfig cfg{};
    // Slot 0: default Ctrl+1, Slot 1: single key G, Slot 2: single key 1 (shares VK with Slot 0!),
    // NPC toggle: default Ctrl+9
    cfg.slot_keys[1] = vidance::HotkeyBinding{static_cast<uint32_t>('G'), false, false, false};
    cfg.slot_keys[2] = vidance::HotkeyBinding{static_cast<uint32_t>('1'), false, false, false}; // single key 1

    std::array<bool, 8> occupied{};
    occupied[0] = true;
    occupied[1] = true;
    occupied[2] = true;

    vidance::HotkeyStateMachine sm(false);
    CHECK(sm.active_slot() == -1);
    CHECK(!sm.npc_mode());

    // 1. Ctrl+1 starts slot 0 and does NOT trigger single-key 1 (slot 2)
    vidance::HotkeyInput in{};
    in.ctrl_down = true;
    in.slot_key_down[0] = true;
    in.slot_key_down[2] = true; // same VK '1'
    auto ev = sm.update(in, cfg.slot_keys, cfg.npc_toggle_key, occupied);
    CHECK(ev.start_or_switch && !ev.stop_dance && ev.target_slot == 0);
    CHECK(sm.active_slot() == 0);

    // 2. Holding Ctrl+1 across multiple ticks must NOT re-trigger
    for (int i = 0; i < 5; ++i) {
        ev = sm.update(in, cfg.slot_keys, cfg.npc_toggle_key, occupied);
        CHECK(!ev.start_or_switch && !ev.stop_dance && !ev.npc_mode_toggled);
    }

    // 3. Release and re-press Ctrl+1 -> stops dance
    in = {};
    sm.update(in, cfg.slot_keys, cfg.npc_toggle_key, occupied);
    in.ctrl_down = true;
    in.slot_key_down[0] = true;
    in.slot_key_down[2] = true;
    ev = sm.update(in, cfg.slot_keys, cfg.npc_toggle_key, occupied);
    CHECK(ev.stop_dance && !ev.start_or_switch && sm.active_slot() == -1);

    // 4. Release, then press single-key G WHILE holding Shift (sprinting in GTA VI!) -> works!
    in = {};
    sm.update(in, cfg.slot_keys, cfg.npc_toggle_key, occupied);
    in.shift_down = true;
    in.slot_key_down[1] = true;
    ev = sm.update(in, cfg.slot_keys, cfg.npc_toggle_key, occupied);
    CHECK(ev.start_or_switch && ev.target_slot == 1 && sm.active_slot() == 1);

    // 5. Bare 9 (without Ctrl) must NOT trigger default Ctrl+9 NPC toggle
    in.npc_key_down = true;
    ev = sm.update(in, cfg.slot_keys, cfg.npc_toggle_key, occupied);
    CHECK(!ev.npc_mode_toggled && !sm.npc_mode());

    // 6. Release, then press Ctrl+9 -> toggles NPC mode ON
    in = {};
    sm.update(in, cfg.slot_keys, cfg.npc_toggle_key, occupied);
    in.ctrl_down = true;
    in.npc_key_down = true;
    ev = sm.update(in, cfg.slot_keys, cfg.npc_toggle_key, occupied);
    CHECK(ev.npc_mode_toggled && ev.npc_mode_now && sm.npc_mode());
    CHECK(sm.active_slot() == 1);

    // 7. Single-key 1 (without Ctrl) triggers slot 2
    in = {};
    sm.update(in, cfg.slot_keys, cfg.npc_toggle_key, occupied);
    in.slot_key_down[0] = true;
    in.slot_key_down[2] = true;
    ev = sm.update(in, cfg.slot_keys, cfg.npc_toggle_key, occupied);
    CHECK(ev.start_or_switch && ev.target_slot == 2 && sm.active_slot() == 2);
}

void test_logger(const fs::path& tmp_root) {
    const fs::path log_path = tmp_root / L"logs" / L"test.log";
    const fs::path prev_path = tmp_root / L"logs" / L"test.prev.log";

    auto read_all = [](const fs::path& p) {
        std::ifstream ifs(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    };

    // Launch 1: only test.log exists (no prev yet)
    vidance::log_init(log_path.wstring());
    vidance::log_write(vidance::LogLevel::Info, "run1 hello %d", 42);
    // Repeated log_init on same path within same session must NOT double-rotate
    vidance::log_init(log_path.wstring());
    vidance::log_write(vidance::LogLevel::Warn, "run1 warning");
    vidance::log_shutdown();

    CHECK(fs::exists(log_path));
    CHECK(!fs::exists(prev_path));
    const std::string r1 = read_all(log_path);
    CHECK(r1.find("session start") != std::string::npos);
    CHECK(r1.find("[INFO] run1 hello 42") != std::string::npos);
    CHECK(r1.find("[WARN] run1 warning") != std::string::npos);

    // Launch 2: test.log -> run2, test.prev.log -> run1
    vidance::log_init(log_path.wstring());
    vidance::log_write(vidance::LogLevel::Error, "run2 error");
    vidance::log_shutdown();

    CHECK(fs::exists(log_path) && fs::exists(prev_path));
    CHECK(read_all(log_path).find("[ERROR] run2 error") != std::string::npos);
    CHECK(read_all(log_path).find("run1") == std::string::npos);
    CHECK(read_all(prev_path).find("run1 hello 42") != std::string::npos);

    // Launch 3: test.log -> run3, test.prev.log -> run2 (run1 evicted; strictly 2 launches kept)
    vidance::log_init(log_path.wstring());
    vidance::log_write(vidance::LogLevel::Info, "run3 fresh");
    vidance::log_shutdown();

    CHECK(fs::exists(log_path) && fs::exists(prev_path));
    CHECK(read_all(log_path).find("run3 fresh") != std::string::npos);
    CHECK(read_all(prev_path).find("run2 error") != std::string::npos);
    CHECK(read_all(prev_path).find("run1") == std::string::npos);
}

} // namespace

int main() {
    const fs::path tmp_root = fs::current_path() / L".tmp_test_addons_slots";
    TempDirGuard guard(tmp_root);

    test_hotkey_bindings();
    test_emote_json_parsing(tmp_root);
    test_scan_and_bind_slots(tmp_root);
    test_config_ini(tmp_root);
    test_hotkey_state_machine();
    test_logger(tmp_root);

    if (g_failures == 0) {
        std::cout << "[PASS] All addon, slot, config, hotkey, and logger tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " test assertion(s) failed.\n";
    return 1;
}
