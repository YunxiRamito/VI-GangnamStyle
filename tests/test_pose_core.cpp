#include "common/fault_guard.hpp"
#include "pose_core.hpp"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] %s\n", msg);
        ++g_failures;
    } else {
        std::printf("[PASS] %s\n", msg);
    }
}

std::wstring utf8_to_wide(const char* s) {
    if (!s || !*s)
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 1)
        return {};
    std::wstring out(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), n);
    return out;
}

bool file_exists_w(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool is_unit_quat(const vip::Q& q) {
    if (!std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) || !std::isfinite(q.w))
        return false;
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return std::fabs(n - 1.0f) < 1e-2f;
}

bool is_finite_v3(const vip::V3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

void test_fault_guard() {
    vidance::fault_guard_install();

    int valid_val = 42;
    int read_back = 0;
    const bool ok_valid = vidance::guarded_exec([&]() noexcept {
        read_back = valid_val;
    });
    check(ok_valid && read_back == 42, "fault_guard: normal execution succeeds");

    volatile int* null_ptr = nullptr;
    volatile int sink = 0;
    const bool ok_null = vidance::guarded_exec([&]() noexcept {
        sink = *null_ptr;
    });
    (void)sink;
    check(!ok_null, "fault_guard: nullptr dereference caught cleanly without crashing");

    uint64_t bad_out = 0xDEADBEEFull;
    check(!vidance::safe_read<uint64_t>(0u, bad_out) && bad_out == 0xDEADBEEFull,
          "fault_guard: safe_read(0) returns false and preserves output");

    uint64_t src = 0x123456789ABCDEF0ull;
    uint64_t dst = 0;
    check(vidance::safe_read<uint64_t>(reinterpret_cast<uintptr_t>(&src), dst) && dst == src,
          "fault_guard: safe_read(valid) returns true with exact value");

    vidance::fault_guard_uninstall();
}

vip::Skeleton build_synthetic_humanoid(const vip::Clip& clip) {
    struct BoneDef {
        const char* name;
        int parent;
        vip::V3 pos;
    };
    // Parents-first minimal humanoid RAGE skeleton (Z-up, +Y forward, +X right)
    static const BoneDef kBones[] = {
        {"SKEL_ROOT",       -1, { 0.00f, 0.00f, 0.00f}}, // 0
        {"SKEL_Pelvis",      0, { 0.00f, 0.00f, 0.95f}}, // 1
        {"SKEL_Spine_Root",  1, { 0.00f, 0.00f, 0.10f}}, // 2
        {"SKEL_Spine0",      2, { 0.00f, 0.00f, 0.12f}}, // 3
        {"SKEL_Spine1",      3, { 0.00f, 0.00f, 0.12f}}, // 4
        {"SKEL_Spine2",      4, { 0.00f, 0.00f, 0.12f}}, // 5
        {"SKEL_Spine3",      5, { 0.00f, 0.00f, 0.12f}}, // 6
        {"SKEL_Neck_1",      6, { 0.00f, 0.00f, 0.10f}}, // 7
        {"SKEL_Head",        7, { 0.00f, 0.00f, 0.12f}}, // 8
        {"SKEL_L_Clavicle",  6, {-0.08f, 0.00f, 0.04f}}, // 9
        {"SKEL_L_UpperArm",  9, {-0.12f, 0.00f, 0.00f}}, // 10
        {"SKEL_L_Forearm",  10, {-0.28f, 0.00f, 0.00f}}, // 11
        {"SKEL_L_Hand",     11, {-0.25f, 0.00f, 0.00f}}, // 12
        {"SKEL_R_Clavicle",  6, { 0.08f, 0.00f, 0.04f}}, // 13
        {"SKEL_R_UpperArm", 13, { 0.12f, 0.00f, 0.00f}}, // 14
        {"SKEL_R_Forearm",  14, { 0.28f, 0.00f, 0.00f}}, // 15
        {"SKEL_R_Hand",     15, { 0.25f, 0.00f, 0.00f}}, // 16
        {"SKEL_L_Thigh",     1, {-0.10f, 0.00f, -0.05f}}, // 17
        {"SKEL_L_Calf",     17, { 0.00f, 0.00f, -0.42f}}, // 18
        {"SKEL_L_Foot",     18, { 0.00f, 0.00f, -0.40f}}, // 19
        {"SKEL_L_Toe0",     19, { 0.00f, 0.12f, -0.05f}}, // 20
        {"SKEL_R_Thigh",     1, { 0.10f, 0.00f, -0.05f}}, // 21
        {"SKEL_R_Calf",     21, { 0.00f, 0.00f, -0.42f}}, // 22
        {"SKEL_R_Foot",     22, { 0.00f, 0.00f, -0.40f}}, // 23
        {"SKEL_R_Toe0",     23, { 0.00f, 0.12f, -0.05f}}, // 24
    };
    constexpr int kN = static_cast<int>(sizeof(kBones) / sizeof(kBones[0]));

    vip::Skeleton s{};
    s.parent.resize(kN);
    s.bind_rot.resize(kN, vip::Q{0.0f, 0.0f, 0.0f, 1.0f});
    s.bind_pos.resize(kN);
    for (int i = 0; i < kN; ++i) {
        s.parent[i] = kBones[i].parent;
        s.bind_pos[i] = kBones[i].pos;
    }

    s.entry_bone.assign(clip.entries.size(), -1);
    for (size_t e = 0; e < clip.entries.size(); ++e) {
        for (int b = 0; b < kN; ++b) {
            const uint32_t h = vip::joaat(kBones[b].name);
            if (clip.entries[e].tag == h || (clip.entries[e].alt_tag != 0 && clip.entries[e].alt_tag == h)) {
                s.entry_bone[e] = b;
                break;
            }
        }
    }
    return s;
}

void verify_clip_and_retarget(const vip::Clip& clip, const char* label) {
    char msg[256];
    std::snprintf(msg, sizeof(msg), "%s: version in [2..4] (v=%u)", label, clip.version);
    check(clip.version >= 2 && clip.version <= 4, msg);

    std::snprintf(msg, sizeof(msg), "%s: non-zero duration (%.3fs, %u frames @ %.1f fps)",
                  label, clip.duration(), clip.frames, clip.fps);
    check(clip.duration() > 0.5f && clip.frames > 10, msg);

    std::snprintf(msg, sizeof(msg), "%s: non-empty bone tracks (%zu entries)", label, clip.entries.size());
    check(clip.entries.size() >= 10, msg);

    bool all_samples_ok = true;
    std::vector<vip::Q> qs;
    vip::V3 off{};
    const float dur = clip.duration();
    for (int i = 0; i <= 30; ++i) {
        const float t = dur * (static_cast<float>(i) / 30.0f);
        clip.sample(t, off, qs);
        if (!is_finite_v3(off) || qs.size() != clip.entries.size()) {
            all_samples_ok = false;
            break;
        }
        for (const auto& q : qs) {
            if (!is_unit_quat(q)) {
                all_samples_ok = false;
                break;
            }
        }
        if (!all_samples_ok)
            break;
    }
    std::snprintf(msg, sizeof(msg), "%s: sampled 31 timestamps -> finite unit quaternions", label);
    check(all_samples_ok, msg);

    vip::Skeleton skel = build_synthetic_humanoid(clip);
    vip::Retarget rt{};
    const bool prep_ok = rt.prepare(clip, skel);
    std::snprintf(msg, sizeof(msg), "%s: synthetic humanoid Retarget::prepare() (mapped=%d, write=%zu)",
                  label, rt.mapped, rt.write.size());
    check(prep_ok && rt.mapped >= 8 && !rt.write.empty(), msg);

    if (prep_ok) {
        bool eval_ok = true;
        std::vector<vip::Q> out_rot;
        std::vector<vip::V3> out_pos;
        for (int i = 0; i <= 10; ++i) {
            const float t = dur * (static_cast<float>(i) / 10.0f);
            rt.evaluate(clip, skel, t, out_rot, out_pos);
            if (out_rot.size() != rt.write.size()) {
                eval_ok = false;
                break;
            }
            for (const auto& q : out_rot) {
                if (!is_unit_quat(q)) {
                    eval_ok = false;
                    break;
                }
            }
            for (const auto& p : out_pos) {
                if (!is_finite_v3(p)) {
                    eval_ok = false;
                    break;
                }
            }
            if (!eval_ok)
                break;
        }
        std::snprintf(msg, sizeof(msg), "%s: synthetic humanoid Retarget::evaluate() finite unit outputs", label);
        check(eval_ok, msg);
    }
}

vip::Clip make_synthetic_clip() {
    vip::Clip c{};
    c.version = 3;
    c.fps = 30.0f;
    c.frames = 60;
    c.loop = true;
    c.loop_start = 0;
    c.flags = vip::kClipMetres;
    c.body = {0.0f, 0.0f, 0.0f, 1.0f};
    const char* names[] = {
        "SKEL_Pelvis", "SKEL_Spine0", "SKEL_Head",
        "SKEL_L_UpperArm", "SKEL_L_Forearm", "SKEL_L_Hand",
        "SKEL_R_UpperArm", "SKEL_R_Forearm", "SKEL_R_Hand",
        "SKEL_L_Thigh", "SKEL_L_Calf", "SKEL_L_Foot",
        "SKEL_R_Thigh", "SKEL_R_Calf", "SKEL_R_Foot",
    };
    constexpr int nb = static_cast<int>(sizeof(names) / sizeof(names[0]));
    c.entries.resize(nb);
    for (int i = 0; i < nb; ++i) {
        c.entries[i].tag = vip::joaat(names[i]);
        c.entries[i].flags = vip::kAlignAxis | (i == 0 ? vip::kPelvis : 0u);
        c.entries[i].dir = {1.0f, 0.0f, 0.0f};
    }
    c.data.resize(c.stride() * c.frames, 0.0f);
    for (uint32_t f = 0; f < c.frames; ++f) {
        float* p = &c.data[f * c.stride()];
        const float ang = 0.25f * std::sin(static_cast<float>(f) * 0.2f);
        p[0] = 0.0f;
        p[1] = 0.0f;
        p[2] = 0.02f * std::sin(static_cast<float>(f) * 0.2f);
        for (int i = 0; i < nb; ++i) {
            p[3 + 4 * i + 0] = 0.0f;
            p[3 + 4 * i + 1] = 0.0f;
            p[3 + 4 * i + 2] = std::sin(0.5f * ang);
            p[3 + 4 * i + 3] = std::cos(0.5f * ang);
        }
    }
    return c;
}

} // namespace

int main(int argc, char** argv) {
    test_fault_guard();

    bool tested_real = false;
    if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
        std::wstring dir = utf8_to_wide(argv[1]);
        if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/')
            dir.push_back(L'\\');

        const std::wstring stand_path = dir + L"stand.dat";
        const std::wstring move_path = dir + L"move.dat";

        if (file_exists_w(stand_path)) {
            vip::Clip stand{};
            std::string err;
            check(stand.load(stand_path.c_str(), err), "load Gangnam Style stand.dat");
            if (stand.frames > 0) {
                check(stand.duration() > 5.0f && stand.duration() < 12.0f,
                      "stand.dat duration ~7.233s");
                verify_clip_and_retarget(stand, "stand.dat");
                tested_real = true;
            }
        }
        if (file_exists_w(move_path)) {
            vip::Clip move{};
            std::string err;
            check(move.load(move_path.c_str(), err), "load Gangnam Style move.dat");
            if (move.frames > 0) {
                check(move.duration() > 5.0f && move.duration() < 12.0f,
                      "move.dat duration ~7.233s");
                verify_clip_and_retarget(move, "move.dat");
                tested_real = true;
            }
        }
    }

    for (int argi = 2; argi < argc; ++argi) {
        if (!argv[argi] || argv[argi][0] == '\0')
            continue;
        std::wstring addon_dir = utf8_to_wide(argv[argi]);
        if (!addon_dir.empty() && addon_dir.back() != L'\\' && addon_dir.back() != L'/')
            addon_dir.push_back(L'\\');
        const std::wstring extra_stand = addon_dir + L"stand.dat";
        if (!file_exists_w(extra_stand))
            continue;

        vip::Clip extra{};
        std::string err;
        std::string label = std::string(argv[argi]) + "/stand.dat";
        const size_t pos = label.find("addons");
        if (pos != std::string::npos)
            label = label.substr(pos);
        std::string load_msg = "load " + label;
        check(extra.load(extra_stand.c_str(), err), load_msg.c_str());
        if (extra.frames > 0) {
            verify_clip_and_retarget(extra, label.c_str());
            tested_real = true;
        }
    }

    if (!tested_real) {
        vip::Clip synth = make_synthetic_clip();
        verify_clip_and_retarget(synth, "synthetic_v3");
    }

    if (g_failures > 0) {
        std::fprintf(stderr, "\n%d test(s) FAILED.\n", g_failures);
        return 1;
    }
    std::printf("\nAll pose_core & fault_guard tests PASSED.\n");
    return 0;
}
