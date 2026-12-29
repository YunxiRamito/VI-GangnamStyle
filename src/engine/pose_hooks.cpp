// Standalone RAGE9 pose-frame hook engine (eval_pose, fast_pose_job, cloth_job, expr_job).
// Adapted with MIT attribution from skicarver522/VI-Emotes (kerosene_addon/src/pose_engine.cpp).
// Uses cross-compiler VEH fault_guard (MinGW-W64 GCC 16.2.0 & MSVC compatible) and zero VISE/ViceHook.

#include "engine/pose_hooks.hpp"
#include "engine/game_runtime.hpp"
#include "common/fault_guard.hpp"
#include "common/game_locator.hpp"
#include "common/log.hpp"

#include "pose_core.hpp"
#include "MinHook.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace vidance {

namespace {

using namespace vip;

// Verified GTA VI 1.0.2.1 hook RVAs & prologues (skicarver522/VI-Emotes, MIT)
constexpr uint64_t kFastPoseJobRva = 0x048AB040u;
constexpr uint8_t kFastPoseJobStart[12] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53};
constexpr uint64_t kClothJobRva = 0x048B0590u;
constexpr uint8_t kClothJobStart[12] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53};
constexpr uint64_t kExprJobRva = 0x0435EC20u;
constexpr uint8_t kExprJobStart[12] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC};
constexpr uint64_t kSkelCompIdxRva = 0x0AB7F600u;
constexpr uint64_t kPedPoolPtrRva = 0x0ABB6918u;

using EvalPoseFn = uintptr_t (*)(void* state, float* frame, uint8_t* records, uintptr_t defaults);
using JobFn = uint8_t (*)(void* job);

enum PassKind : int { kPassPose = 0, kPassCloth = 1, kPassExpr = 2, kPassFastPose = 3 };

constexpr float kBlendIn = 0.30f;
constexpr float kBlendSwitch = 0.30f;
constexpr float kBlendOut = 0.35f;
constexpr float kHelperFadeIn = 0.40f;
constexpr float kHelperMaxDeg = 75.0f;
constexpr float kHelperMaxM = 0.080f;
constexpr int kMaxBones = 4096;
constexpr int kSlots = 128;
constexpr int kMaxObserved = 128;
constexpr double kFreeAfter = 4.0;
constexpr double kDormantPlayerMax = 2.0;
constexpr double kDormantNpcMax = 15.0;

struct SkelPrefixGrp {
    const uint8_t* ptr = nullptr;
    uint16_t cnt = 0;
};

// Exact hash used by game function 0x144E2AC50 to verify cached rec_holder at owner+0x88
uint64_t rec_holder_sig(uint64_t frame_desc_sig, uint64_t skel_data_sig) noexcept {
    constexpr uint64_t kMul = 0x9DDFEA08EB382D69ull;
    uint64_t a = (frame_desc_sig + 0x651E95C4D06FBFB1ull) ^ skel_data_sig;
    a *= kMul;
    const uint64_t b = skel_data_sig ^ a;
    a = ((a >> 47) ^ b) * kMul;
    return ((a >> 47) ^ a) * kMul;
}

// ---- Fault-guarded RAGE9 memory accessors (POD-only bodies for VEH guarded_exec) ----

bool fg_fast_pose_extract(const void* job, void** out_state, float** out_frame, uint8_t** out_records, int* out_fast_n) noexcept {
    bool ok = false;
    guarded_exec([&]() noexcept {
        const auto* j = static_cast<const uint8_t*>(job);
        if (!is_valid_ptr(j))
            return;
        float* frame = *reinterpret_cast<float* const*>(j + 0x28);
        void* state = *reinterpret_cast<void* const*>(j + 0x30);
        uint8_t* records = *reinterpret_cast<uint8_t* const*>(j + 0x38);
        if (!is_valid_frame_ptr(frame) || !is_valid_ptr(state) || !is_valid_ptr(records))
            return;
        const int fast_n = *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(state) + 0x1D4);
        if (fast_n <= 0 || fast_n > kMaxBones)
            return;
        *out_state = state;
        *out_frame = frame;
        *out_records = records;
        *out_fast_n = fast_n;
        ok = true;
    });
    return ok;
}

int fg_bone_count(const uint8_t* state) noexcept {
    int result = -2;
    guarded_exec([&]() noexcept {
        if (!is_valid_ptr(state)) {
            result = -1;
            return;
        }
        const uint32_t groups = *reinterpret_cast<const uint32_t*>(state + 0x14);
        if (groups == 0 || groups > 64) {
            result = -1;
            return;
        }
        int n = 0;
        for (uint32_t gi = 0; gi < groups; ++gi) {
            const uint8_t* grp = *reinterpret_cast<uint8_t* const*>(state + 0x18 + 8 * gi);
            if (!is_valid_ptr(grp)) {
                result = -1;
                return;
            }
            n += *reinterpret_cast<const uint16_t*>(grp + 0x6C);
        }
        result = n;
    });
    return result;
}

bool fg_bone_posed_mask(const uint8_t* state, int n, int mask_n, uint8_t* out_mask) noexcept {
    bool ok = false;
    guarded_exec([&]() noexcept {
        if (!is_valid_ptr(state) || n <= 0 || mask_n <= 0)
            return;
        const uint8_t* base = *reinterpret_cast<uint8_t* const*>(state);
        if (!is_valid_ptr(base))
            return;
        const uint32_t posed = *reinterpret_cast<const uint32_t*>(state + 0x1D8);
        if (posed == 0 || posed > static_cast<uint32_t>(kMaxBones))
            return;
        const auto* slots = reinterpret_cast<const int16_t*>(base + static_cast<size_t>(posed) * 0x60u + 0x30u);
        const int lim = (mask_n < n) ? mask_n : n;
        for (int b = 0; b < lim; ++b)
            out_mask[b] = (slots[b] != -1) ? 1u : 0u;
        for (int b = lim; b < n; ++b)
            out_mask[b] = 0u;
        ok = true;
    });
    return ok;
}

// Snapshot prefix bone groups covering [0..max_bone_needed] so dynamic trailing weapon/prop
// bone groups (e.g., 902 <-> 904 on movement, weapon sling, or cutscene prop attach/detach)
// never invalidate our dance override.
int fg_read_prefix(const uint8_t* state, int max_bone_needed, SkelPrefixGrp* out, int out_cap,
                   int* out_total, int* out_covered, int* out_grp0_cnt) noexcept {
    int result = -2;
    guarded_exec([&]() noexcept {
        if (!is_valid_ptr(state)) {
            result = -1;
            return;
        }
        const uint32_t groups = *reinterpret_cast<const uint32_t*>(state + 0x14);
        if (groups == 0 || groups > 64) {
            result = -1;
            return;
        }
        int total = 0, used = 0, covered = 0, g0 = 0;
        for (uint32_t gi = 0; gi < groups; ++gi) {
            const uint8_t* grp = *reinterpret_cast<uint8_t* const*>(state + 0x18 + 8 * gi);
            if (!is_valid_ptr(grp)) {
                result = -1;
                return;
            }
            const uint16_t cnt = *reinterpret_cast<const uint16_t*>(grp + 0x6C);
            if (gi == 0)
                g0 = cnt;
            if (max_bone_needed < 0 || total <= max_bone_needed) {
                if (out && used >= out_cap) {
                    result = -1;
                    return;
                }
                if (out)
                    out[used] = {grp, cnt};
                ++used;
                covered += cnt;
            }
            total += cnt;
        }
        if (out_total) *out_total = total;
        if (out_covered) *out_covered = covered;
        if (out_grp0_cnt) *out_grp0_cnt = g0;
        result = used;
    });
    return result;
}

bool fg_check_prefix(const uint8_t* state, const SkelPrefixGrp* exp, int exp_cnt, int min_bones,
                     int* out_cur_bc) noexcept {
    bool ok = false;
    guarded_exec([&]() noexcept {
        if (!is_valid_ptr(state) || exp_cnt <= 0)
            return;
        const uint32_t groups = *reinterpret_cast<const uint32_t*>(state + 0x14);
        if (groups < static_cast<uint32_t>(exp_cnt) || groups > 64)
            return;
        int total = 0;
        for (uint32_t gi = 0; gi < groups; ++gi) {
            const uint8_t* grp = *reinterpret_cast<uint8_t* const*>(state + 0x18 + 8 * gi);
            if (!is_valid_ptr(grp))
                return;
            const uint16_t cnt = *reinterpret_cast<const uint16_t*>(grp + 0x6C);
            if (gi < static_cast<uint32_t>(exp_cnt) && (grp != exp[gi].ptr || cnt != exp[gi].cnt))
                return;
            total += cnt;
        }
        if (out_cur_bc)
            *out_cur_bc = total;
        ok = (total >= min_bones);
    });
    return ok;
}

// Reads crBoneData name (def+0x30) for bone index b; returns 1 = muscle/roll helper (MH_/BM_/RB_),
// 0 = other valid named bone, -1 = unreadable.
int fg_classify_helper_bone(const uint8_t* state, int b) noexcept {
    int result = -1;
    guarded_exec([&]() noexcept {
        if (!is_valid_ptr(state) || b < 0)
            return;
        const uint32_t groups = *reinterpret_cast<const uint32_t*>(state + 0x14);
        if (groups == 0 || groups > 64)
            return;
        int base = 0;
        for (uint32_t gi = 0; gi < groups; ++gi) {
            const uint8_t* grp = *reinterpret_cast<uint8_t* const*>(state + 0x18 + 8 * gi);
            if (!is_valid_ptr(grp))
                return;
            const int cnt = *reinterpret_cast<const uint16_t*>(grp + 0x6C);
            if (b < base + cnt) {
                const uint8_t* def = *reinterpret_cast<uint8_t* const*>(grp + 0x28);
                if (!is_valid_ptr(def))
                    return;
                const uint8_t* rec = def + 0x50 * (b - base);
                const char* nm = *reinterpret_cast<const char* const*>(rec + 0x30);
                if (!is_valid_ptr(nm))
                    return;
                int k = 0;
                while (k < 63 && nm[k] >= 0x20 && nm[k] <= 0x7E)
                    ++k;
                if (k < 3)
                    return;
                const bool ok_pfx = (nm[0] == 'M' && nm[1] == 'H' && nm[2] == '_') ||
                                    (nm[0] == 'B' && nm[1] == 'M' && nm[2] == '_') ||
                                    (nm[0] == 'R' && nm[1] == 'B' && nm[2] == '_');
                result = ok_pfx ? 1 : 0;
                return;
            }
            base += cnt;
        }
    });
    return result;
}

// Resolves bone indices directly from `pose_state*` crBoneData records (rec+0x1C hash & rec+0x30 name),
// enabling cutscene actor binding even for pure CCutSceneAnimatedActor skeletons outside ped pools.
bool fg_resolve_bones_from_state(const uint8_t* state,
                                 const uint32_t* req_tags,
                                 const uint32_t* req_alts,
                                 int req_count,
                                 int* out_indices,
                                 int* out_skel_root,
                                 int out_rb_arm[2],
                                 int out_rb_fore[2],
                                 bool* out_is_humanoid) noexcept {
    bool ok = false;
    guarded_exec([&]() noexcept {
        *out_skel_root = -1;
        out_rb_arm[0] = out_rb_arm[1] = -1;
        out_rb_fore[0] = out_rb_fore[1] = -1;
        *out_is_humanoid = false;
        for (int e = 0; e < req_count; ++e)
            out_indices[e] = -1;

        if (!is_valid_ptr(state))
            return;
        const uint32_t groups = *reinterpret_cast<const uint32_t*>(state + 0x14);
        if (groups == 0 || groups > 64)
            return;

        const uint32_t kPelvis = joaat("SKEL_Pelvis");
        const uint32_t kHead = joaat("SKEL_Head");
        const uint32_t kLFoot = joaat("SKEL_L_Foot");
        const uint32_t kRFoot = joaat("SKEL_R_Foot");
        const uint32_t kSkelRoot = joaat("SKEL_ROOT");
        const uint32_t kRbLArm = joaat("RB_L_ArmRoll");
        const uint32_t kRbRArm = joaat("RB_R_ArmRoll");
        const uint32_t kRbLFore = joaat("RB_L_ForeArmRoll");
        const uint32_t kRbRFore = joaat("RB_R_ForeArmRoll");

        auto hash_bone_name = [](const char* nm) noexcept -> uint32_t {
            if (!is_valid_ptr(nm))
                return 0;
            uint32_t h = 0;
            for (int k = 0; k < 63; ++k) {
                const unsigned char c = static_cast<unsigned char>(nm[k]);
                if (c == 0)
                    break;
                if (c < 0x20 || c > 0x7E)
                    return 0;
                const unsigned char lo = (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + 32) : c;
                h += lo;
                h += (h << 10);
                h ^= (h >> 6);
            }
            if (h == 0)
                return 0;
            h += (h << 3);
            h ^= (h >> 11);
            h += (h << 15);
            return h;
        };

        bool has_pelvis = false, has_head = false, has_lf = false, has_rf = false;
        int b = 0;
        for (uint32_t gi = 0; gi < groups; ++gi) {
            const uint8_t* grp = *reinterpret_cast<uint8_t* const*>(state + 0x18 + 8 * gi);
            if (!is_valid_ptr(grp))
                return;
            const int cnt = *reinterpret_cast<const uint16_t*>(grp + 0x6C);
            const uint8_t* def = *reinterpret_cast<uint8_t* const*>(grp + 0x28);
            if (cnt > 0 && !is_valid_ptr(def))
                return;
            for (int i = 0; i < cnt && b < kMaxBones; ++i, ++b) {
                const uint8_t* rec = def + 0x50 * i;
                const uint32_t h1 = *reinterpret_cast<const uint32_t*>(rec + 0x1C);
                const uint32_t h2 = hash_bone_name(*reinterpret_cast<const char* const*>(rec + 0x30));
                auto match = [&](uint32_t tag) noexcept -> bool {
                    return tag != 0 && (h1 == tag || h2 == tag);
                };
                if (match(kPelvis)) has_pelvis = true;
                if (match(kHead)) has_head = true;
                if (match(kLFoot)) has_lf = true;
                if (match(kRFoot)) has_rf = true;
                if (*out_skel_root < 0 && match(kSkelRoot)) *out_skel_root = b;
                if (out_rb_arm[0] < 0 && match(kRbLArm)) out_rb_arm[0] = b;
                if (out_rb_arm[1] < 0 && match(kRbRArm)) out_rb_arm[1] = b;
                if (out_rb_fore[0] < 0 && match(kRbLFore)) out_rb_fore[0] = b;
                if (out_rb_fore[1] < 0 && match(kRbRFore)) out_rb_fore[1] = b;

                for (int e = 0; e < req_count; ++e) {
                    if (out_indices[e] < 0 && match(req_tags[e]))
                        out_indices[e] = b;
                }
            }
        }
        // Second pass for alt tags if any entry missed primary tag
        if (has_pelvis && has_head && has_lf && has_rf) {
            bool any_missing = false;
            for (int e = 0; e < req_count; ++e) {
                if (out_indices[e] < 0 && req_alts[e] != 0) {
                    any_missing = true;
                    break;
                }
            }
            if (any_missing) {
                int b2 = 0;
                for (uint32_t gi = 0; gi < groups; ++gi) {
                    const uint8_t* grp = *reinterpret_cast<uint8_t* const*>(state + 0x18 + 8 * gi);
                    const int cnt = *reinterpret_cast<const uint16_t*>(grp + 0x6C);
                    const uint8_t* def = *reinterpret_cast<uint8_t* const*>(grp + 0x28);
                    for (int i = 0; i < cnt && b2 < kMaxBones; ++i, ++b2) {
                        const uint8_t* rec = def + 0x50 * i;
                        const uint32_t h1 = *reinterpret_cast<const uint32_t*>(rec + 0x1C);
                        const uint32_t h2 = hash_bone_name(*reinterpret_cast<const char* const*>(rec + 0x30));
                        for (int e = 0; e < req_count; ++e) {
                            if (out_indices[e] < 0 && req_alts[e] != 0 &&
                                (h1 == req_alts[e] || h2 == req_alts[e]))
                                out_indices[e] = b2;
                        }
                    }
                }
            }
        }
        *out_is_humanoid = (has_pelvis && has_head && has_lf && has_rf);
        ok = true;
    });
    return ok;
}

bool fg_read_bind(const uint8_t* state, int n, float* rot4, float* pos3, float* scl4, int* parent,
                  const GameRuntime* rt) noexcept {
    bool ok = false;
    guarded_exec([&]() noexcept {
        const uint32_t groups = *reinterpret_cast<const uint32_t*>(state + 0x14);
        int b = 0;
        for (uint32_t gi = 0; gi < groups; ++gi) {
            const uint8_t* grp = *reinterpret_cast<uint8_t* const*>(state + 0x18 + 8 * gi);
            if (!is_valid_ptr(grp))
                return;
            const int cnt = *reinterpret_cast<const uint16_t*>(grp + 0x6C);
            const uint8_t* def = *reinterpret_cast<uint8_t* const*>(grp + 0x28);
            if (cnt > 0 && !is_valid_ptr(def))
                return;
            for (int i = 0; i < cnt && b < n; ++i, ++b) {
                const float* r = reinterpret_cast<const float*>(def + 0x50 * i);
                std::memcpy(rot4 + 4 * b, r, 16);
                std::memcpy(pos3 + 3 * b, r + 4, 12);
                if (scl4)
                    std::memcpy(scl4 + 4 * b, r + 8, 16);
            }
        }
        ok = (b == n);
    });
    if (!ok || !rt)
        return false;
    for (int i = 0; i < n; ++i)
        parent[i] = rt->parent_of(const_cast<uint8_t*>(state), i);
    return true;
}

bool fg_read_records(const uint8_t* records, int n, const int* bones, int count, int which, int* out) noexcept {
    return guarded_exec([&]() noexcept {
        for (int i = 0; i < count; ++i) {
            const int b = bones[i];
            out[i] = (b >= 0 && b < n) ? *reinterpret_cast<const uint16_t*>(records + 12 * b + which) : 0xFFFF;
        }
    });
}

bool fg_count_channel_readers(const uint8_t* records, int n, int which, const int* idx, int count, int* readers) noexcept {
    return guarded_exec([&]() noexcept {
        for (int i = 0; i < count; ++i)
            readers[i] = 0;
        for (int b = 0; b < n; ++b) {
            const int r = *reinterpret_cast<const uint16_t*>(records + 12 * b + which) & 0x7FFF;
            for (int i = 0; i < count; ++i)
                if (idx[i] == r)
                    ++readers[i];
        }
    });
}

bool fg_read_channel(const float* frame, int idx, size_t frame_bytes, const float* bind, float* out, int n) noexcept {
    bool ok = false;
    guarded_exec([&]() noexcept {
        if (!is_valid_frame_ptr(frame) || idx < 0 || (idx & 3) != 0 || idx >= 0x7FFC)
            return;
        if (frame_bytes > 0 && (static_cast<size_t>(idx) + 4u) * 4u > frame_bytes)
            return;
        const float* ch = frame + idx;
        uint32_t bits[4];
        std::memcpy(bits, ch, 16);
        const bool use_default = (bits[0] & bits[1] & bits[2] & bits[3]) == 0xFFFFFFFFu;
        const float* src = use_default ? bind : ch;
        for (int k = 0; k < n; ++k)
            out[k] = src[k];
        ok = true;
    });
    return ok;
}

bool fg_read_raw16(const float* frame, int idx, size_t frame_bytes, uint32_t out[4]) noexcept {
    bool ok = false;
    guarded_exec([&]() noexcept {
        if (!is_valid_frame_ptr(frame) || idx < 0 || (idx & 3) != 0 || idx >= 0x7FFC)
            return;
        if (frame_bytes > 0 && (static_cast<size_t>(idx) + 4u) * 4u > frame_bytes)
            return;
        std::memcpy(out, frame + idx, 16);
        ok = true;
    });
    return ok;
}

bool fg_blend_channel(float* frame, int idx, size_t frame_bytes, const float* bind, const float* ours, float w, int n,
                      uint32_t* out_written_bits = nullptr) noexcept {
    bool ok = false;
    guarded_exec([&]() noexcept {
        if (!is_valid_frame_ptr(frame) || idx < 0 || (idx & 3) != 0 || idx >= 0x7FFC)
            return;
        if (frame_bytes > 0 && (static_cast<size_t>(idx) + 4u) * 4u > frame_bytes)
            return;
        float* ch = frame + idx;
        uint32_t bits[4];
        std::memcpy(bits, ch, 16);
        const bool use_default = (bits[0] & bits[1] & bits[2] & bits[3]) == 0xFFFFFFFFu;
        float orig[4];
        std::memcpy(orig, use_default ? bind : ch, 16);
        if (n == 4) {
            const Q bq{bind[0], bind[1], bind[2], bind[3]};
            Q target{ours[0], ours[1], ours[2], ours[3]};
            if (qdot(target, bq) < 0.0f)
                target = {-target.x, -target.y, -target.z, -target.w};
            Q q;
            if (w >= 0.999f) {
                q = target;
            } else {
                q = slerp(Q{orig[0], orig[1], orig[2], orig[3]}, target, w);
                if (qdot(q, bq) < 0.0f)
                    q = {-q.x, -q.y, -q.z, -q.w};
            }
            ch[0] = q.x;
            ch[1] = q.y;
            ch[2] = q.z;
            ch[3] = q.w;
        } else {
            for (int k = 0; k < 3; ++k)
                ch[k] = orig[k] + (ours[k] - orig[k]) * w;
            if (use_default)
                ch[3] = bind[3];
        }
        if (out_written_bits)
            std::memcpy(out_written_bits, ch, 16);
        ok = true;
    });
    return ok;
}

bool fg_job_extract(const void* job, uintptr_t base, PassKind pass, void** out_state, float** out_frame,
                    uint8_t** out_records, int* out_rec_count, size_t* out_frame_bytes,
                    void** out_solver = nullptr) noexcept {
    bool ok = false;
    guarded_exec([&]() noexcept {
        if (out_solver)
            *out_solver = nullptr;
        const auto* j = static_cast<const uint8_t*>(job);
        if (!is_valid_ptr(j))
            return;
        if (pass == kPassCloth && out_solver) {
            void* sv = *reinterpret_cast<void* const*>(j + 0x40);
            if (is_valid_ptr(sv))
                *out_solver = sv;
        }
        float* frame = *reinterpret_cast<float* const*>(j + 0x28);
        if (!is_valid_frame_ptr(frame))
            return;
        const size_t owner_off = (pass == kPassCloth) ? 0x38u : 0x30u;
        const uint8_t* owner = *reinterpret_cast<const uint8_t* const*>(j + owner_off);
        if (!is_valid_ptr(owner))
            return;
        const uint8_t* frame_desc = nullptr;
        size_t frame_bytes = 0;
        if (pass == kPassCloth) {
            frame_desc = *reinterpret_cast<const uint8_t* const*>(j + 0x30);
            if (!is_valid_ptr(frame_desc))
                return;
            frame_bytes = *reinterpret_cast<const uint32_t*>(frame_desc + 0x34);
        } else {
            frame_desc = owner + 8;
            frame_bytes = *reinterpret_cast<const uint16_t*>(frame_desc + 0x34);
        }
        if (frame_bytes < 16u || frame_bytes > 0x100000u)
            return;
        const uint8_t* comp_container = *reinterpret_cast<const uint8_t* const*>(owner + 0x98);
        if (!is_valid_ptr(comp_container))
            return;
        const uint8_t skel_comp_id = *reinterpret_cast<const uint8_t*>(base + kSkelCompIdxRva);
        const uint8_t slot_idx = comp_container[0xC0 + skel_comp_id];
        if (slot_idx == 0xFFu)
            return;
        const uint8_t* skel_comp =
            *reinterpret_cast<const uint8_t* const*>(comp_container + 0x10 + static_cast<size_t>(slot_idx) * 8);
        if (!is_valid_ptr(skel_comp))
            return;
        void* state = *reinterpret_cast<void* const*>(skel_comp + 0x60);
        if (!is_valid_ptr(state))
            return;
        *out_state = state;
        const uint8_t* rec_holder = *reinterpret_cast<const uint8_t* const*>(owner + 0x88);
        if (!is_valid_ptr(rec_holder))
            return;
        const uint64_t f_sig = *reinterpret_cast<const uint64_t*>(frame_desc + 0x28);
        const uint64_t s_sig = *reinterpret_cast<const uint64_t*>(static_cast<const uint8_t*>(state) + 0x1B8);
        if (*reinterpret_cast<const uint64_t*>(rec_holder) != rec_holder_sig(f_sig, s_sig))
            return;
        const uint32_t rec_bytes = *reinterpret_cast<const uint32_t*>(rec_holder + 0x18);
        const int rec_count = static_cast<int>(rec_bytes / 12u);
        if (rec_count <= 0 || rec_count > kMaxBones)
            return;
        *out_frame = frame;
        *out_records = const_cast<uint8_t*>(rec_holder + 0x20);
        *out_rec_count = rec_count;
        *out_frame_bytes = frame_bytes;
        ok = true;
    });
    return ok;
}

bool fg_solver_reset_begin(void* solver, bool* out_had_bit) noexcept {
    bool ok = false;
    guarded_exec([&]() noexcept {
        if (out_had_bit)
            *out_had_bit = false;
        auto* s = static_cast<uint8_t*>(solver);
        if (!is_valid_ptr(s))
            return;
        if (!is_valid_ptr(*reinterpret_cast<void* const*>(s + 0x60)))
            return;
        const uint8_t cur = s[0x207];
        if (out_had_bit)
            *out_had_bit = (cur & 0x10u) != 0;
        s[0x207] = static_cast<uint8_t>(cur | 0x10u);
        ok = true;
    });
    return ok;
}

void fg_solver_reset_end(void* solver, bool had_bit) noexcept {
    if (had_bit)
        return;
    guarded_exec([&]() noexcept {
        auto* s = static_cast<uint8_t*>(solver);
        if (is_valid_ptr(s))
            s[0x207] = static_cast<uint8_t>(s[0x207] & ~0x10u);
    });
}

// ---- Active dance instance & slot structures ----

struct Active {
    static constexpr int kMaxPrefixGrps = 8;

    std::shared_ptr<const Clip> clip_ref;
    const Clip* clip = nullptr;
    std::wstring clip_path;
    ActiveClipSpec spec{};
    bool use_move_clip = false;
    std::vector<int> entry_bone;
    int skel_root_bone = -1;
    int rb_arm[2]{-1, -1};
    int rb_fore[2]{-1, -1};
    std::vector<int> arm_helpers;
    const uint8_t* hlp_cached_records = nullptr;
    int hlp_cached_rec_n = 0;
    std::vector<int> hlp_rot_idx;
    std::vector<int> hlp_pos_idx;
    bool blend_reset_done = false;
    double hlp_live_t = -1.0;

    SkelPrefixGrp prefix_grps[kMaxPrefixGrps]{};
    int prefix_cnt = 0;
    int used_max_bone = 0;
    int grp0_cnt = 0;

    Handle16 handle{};
    void* ped = nullptr;
    void* state = nullptr;
    bool is_player = false;
    bool is_cutscene_bound = false;
    bool is_cutscene_fallback = false;
    double dormant_t = 0.0;

    double t_start = 0.0;
    double t_created = 0.0;
    float blend_in = kBlendIn;
    std::atomic<float> rate{1.0f};
    std::atomic<bool> airborne{false};
    bool rate_driven = false;
    double anim_t = 0.0;
    double last_eval_now = 0.0;
    std::atomic<double> t_stop{0.0};
    std::atomic<double> t_stop_wall{0.0};
    std::atomic<bool> finished{false};
    std::atomic<int> in_use{0};
    double retired_at = 0.0;

    std::mutex mtx;
    std::atomic<int> prep{0}; // 0 pending, 1 ready, -1 failed
    std::atomic<int> bail{0};
    std::atomic<bool> logged_prep{false};
    Skeleton skel;
    Retarget rt;
    std::vector<Q> live_lrot;
    std::vector<V3> live_lpos;
    std::vector<int> chosen_pos;
    bool live_legs_complete = false;
    std::vector<Q> rot;
    std::vector<V3> pos;
    std::vector<int> rot_index;
    std::vector<int> shared_check;
    std::vector<int> masked;
    std::vector<uint8_t> writable;
    std::vector<Q> fallback_lrot;
    std::vector<uint8_t> posed_mask;

    std::atomic<int> calls{0};
    std::atomic<int> expr_calls{0};
};

int compute_used_max_bone(const Active& a) noexcept {
    int mx = 0;
    for (int b : a.rt.write)
        if (b > mx) mx = b;
    for (int b : a.chosen_pos)
        if (b > mx) mx = b;
    for (int s = 0; s < 2; ++s) {
        if (a.rb_arm[s] > mx) mx = a.rb_arm[s];
        if (a.rb_fore[s] > mx) mx = a.rb_fore[s];
    }
    for (int b : a.arm_helpers)
        if (b > mx) mx = b;
    return mx;
}

struct Slot {
    std::atomic<Active*> cur{nullptr};
    std::atomic<Active*> prev{nullptr};
    std::mutex frame_mtx;
    const float* last_frame = nullptr;
    double last_write_time = 0.0;
    int last_ch_idx = -1;
    uint32_t last_ch_bits[4]{};
    std::atomic<uint32_t> reset_gen{0};
    uint32_t reset_done_gen = 0;
    void* reset_done_solvers[8]{};
    int reset_done_cnt = 0;
    double rearm_t = 0.0;
    int dbg_bc = 0;
    int dbg_bail = 0;
};

struct ObservedState {
    void* state = nullptr;
    double last_seen_wall = 0.0;
};

struct CutsceneBroadcast {
    bool enabled = false;
    bool protagonist_only = false;
    uint32_t player_model_hash = 0;
    void* player_ped = nullptr;
    float px = 0.0f;
    float py = 0.0f;
    float pz = 0.0f;
    ActiveClipSpec spec{};
    std::vector<uint32_t> seen_player_hashes;
};

} // namespace

struct PoseHooks::Impl {
    GameRuntime* runtime = nullptr;
    uintptr_t base = 0;
    bool ready = false;

    EvalPoseFn eval_orig = nullptr;
    JobFn fast_orig = nullptr;
    JobFn cloth_orig = nullptr;
    JobFn expr_orig = nullptr;

    void* eval_target = nullptr;
    void* fast_target = nullptr;
    void* cloth_target = nullptr;
    void* expr_target = nullptr;

    Slot slots[kSlots];
    std::atomic<int> slot_hi{0};
    std::mutex ctl_mtx; // serializes start/stop/tick/clip cache on controller thread
    std::vector<Active*> retired;
    std::map<std::wstring, std::shared_ptr<const Clip>> clip_cache;

    // Pausable animation clock
    mutable std::mutex pause_mtx;
    std::atomic<bool> paused{false};
    std::atomic<double> pause_start{0.0};
    std::atomic<double> pause_accum{0.0};

    // Player pose heartbeat & observed pose_state table for cutscene character recruitment
    std::atomic<double> player_pose_seen_wall{0.0};
    std::atomic<bool> observe_enabled{false};
    std::mutex obs_mtx;
    ObservedState observed[kMaxObserved]{};
    CutsceneBroadcast cutscene{};

    double anim_now() const noexcept {
        if (paused.load(std::memory_order_acquire))
            return pause_start.load(std::memory_order_relaxed) - pause_accum.load(std::memory_order_relaxed);
        return GameRuntime::wall_now_s() - pause_accum.load(std::memory_order_acquire);
    }

    void record_observed_state(void* state) noexcept {
        if (!observe_enabled.load(std::memory_order_acquire) || !is_valid_ptr(state))
            return;
        const double now = GameRuntime::wall_now_s();
        std::unique_lock<std::mutex> lk(obs_mtx, std::try_to_lock);
        if (!lk.owns_lock())
            return;
        int empty_idx = -1;
        int oldest_idx = 0;
        double oldest_t = observed[0].last_seen_wall;
        for (int i = 0; i < kMaxObserved; ++i) {
            if (observed[i].state == state) {
                observed[i].last_seen_wall = now;
                return;
            }
            if (!observed[i].state && empty_idx < 0)
                empty_idx = i;
            if (observed[i].last_seen_wall < oldest_t) {
                oldest_t = observed[i].last_seen_wall;
                oldest_idx = i;
            }
        }
        const int dst = (empty_idx >= 0) ? empty_idx : oldest_idx;
        observed[dst].state = state;
        observed[dst].last_seen_wall = now;
    }

    std::shared_ptr<const Clip> load_clip_cached(const std::wstring& path) {
        if (path.empty())
            return nullptr;
        auto it = clip_cache.find(path);
        if (it != clip_cache.end())
            return it->second;
        auto clip = std::make_shared<Clip>();
        std::string err;
        if (!clip->load(path.c_str(), err)) {
            log_write(LogLevel::Error, "pose_hooks: failed to load clip (%s)", err.c_str());
            return nullptr;
        }
        clip_cache.emplace(path, clip);
        return clip;
    }

    bool prepare_active(Active& a, const float* frame, const uint8_t* records, int fast_n) const {
        const auto* st = static_cast<const uint8_t*>(a.state);
        const int n = fg_bone_count(st);
        if (n <= 0 || n > kMaxBones)
            return false;
        std::vector<float> rot(4 * n), pos(3 * n), scl(4 * n);
        std::vector<int> parent(n);
        if (!fg_read_bind(st, n, rot.data(), pos.data(), scl.data(), parent.data(), runtime))
            return false;
        a.skel.parent = parent;
        a.skel.bind_rot.resize(n);
        a.skel.bind_pos.resize(n);
        for (int b = 0; b < n; ++b) {
            a.skel.bind_rot[b] = {rot[4 * b], rot[4 * b + 1], rot[4 * b + 2], rot[4 * b + 3]};
            a.skel.bind_pos[b] = {pos[3 * b], pos[3 * b + 1], pos[3 * b + 2]};
            if (parent[b] >= b)
                return false;
        }
        a.skel.entry_bone = a.entry_bone;
        for (int& b : a.skel.entry_bone)
            if (b >= n)
                b = -1;
        if (!a.rt.prepare(*a.clip, a.skel))
            return false;

        auto has_dedicated_pos = [&](int b) -> bool {
            if (b < 0 || b >= n || !records)
                return false;
            int pidx = 0;
            if (!fg_read_records(records, n, &b, 1, 0, &pidx) || (pidx & 0x8000))
                return false;
            const int masked = pidx & 0x7FFF;
            int readers = 0;
            return fg_count_channel_readers(records, n, 0, &masked, 1, &readers) && readers == 1;
        };
        auto is_common_ancestor = [&](int cand) -> bool {
            if (cand < 0 || cand >= n)
                return false;
            for (int ob : a.rt.offset_bones)
                if (ob != cand && !a.rt.is_ancestor(a.skel, cand, ob))
                    return false;
            return true;
        };

        std::vector<int> chosen_pos;
        if (a.skel_root_bone >= 0 && is_common_ancestor(a.skel_root_bone) && has_dedicated_pos(a.skel_root_bone)) {
            chosen_pos.push_back(a.skel_root_bone);
        } else {
            for (int anc = a.rt.root_bone; anc >= 0; anc = a.skel.parent[anc]) {
                if (is_common_ancestor(anc) && has_dedicated_pos(anc)) {
                    chosen_pos.push_back(anc);
                    break;
                }
            }
        }
        if (chosen_pos.empty()) {
            for (int ob : a.rt.offset_bones)
                if (has_dedicated_pos(ob))
                    chosen_pos.push_back(ob);
        }

        std::vector<Q> live_lrot = a.skel.bind_rot;
        std::vector<V3> live_lpos = a.skel.bind_pos;
        std::vector<uint8_t> got_rot(n, 0);
        if (is_valid_frame_ptr(frame) && is_valid_ptr(records)) {
            std::vector<uint8_t> pm(n, 1);
            if (fast_n > 0) {
                for (int b = 0; b < n; ++b)
                    pm[b] = (b < fast_n) ? 1u : 0u;
            } else {
                fg_bone_posed_mask(st, n, n, pm.data());
            }
            const int rec_lim = (fast_n > 0 && fast_n < n) ? fast_n : n;
            std::vector<int> to_read = a.rt.body_chain;
            for (int b : chosen_pos)
                to_read.push_back(b);
            for (int b : to_read) {
                if (b < 0 || b >= rec_lim || !pm[b])
                    continue;
                int ridx = 0, pidx = 0;
                if (fg_read_records(records, rec_lim, &b, 1, 2, &ridx) && !(ridx & 0x8000)) {
                    const Q& bq = a.skel.bind_rot[b];
                    const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
                    float out[4]{};
                    if (fg_read_channel(frame, ridx & 0x7FFF, 0, bind, out, 4)) {
                        live_lrot[b] = qnorm(Q{out[0], out[1], out[2], out[3]});
                        got_rot[b] = 1u;
                    }
                }
                if (fg_read_records(records, rec_lim, &b, 1, 0, &pidx) && !(pidx & 0x8000)) {
                    const V3& bp = a.skel.bind_pos[b];
                    const float bind[4] = {bp.x, bp.y, bp.z, 0.0f};
                    float out[3]{};
                    if (fg_read_channel(frame, pidx & 0x7FFF, 0, bind, out, 3))
                        live_lpos[b] = {out[0], out[1], out[2]};
                }
            }
        }
        bool legs_complete = true;
        for (int idx_leg : {0, 1, 2, 4, 5, 6}) {
            const int lb = a.rt.leg_bones[idx_leg];
            if (lb >= 0 && lb < n && !got_rot[lb])
                legs_complete = false;
        }
        a.live_lrot = std::move(live_lrot);
        a.live_lpos = std::move(live_lpos);
        a.chosen_pos = std::move(chosen_pos);
        a.live_legs_complete = legs_complete;
        a.rt.configure_grounding(*a.clip, a.skel, a.chosen_pos, a.live_lrot, a.live_lpos, a.live_legs_complete, true);

        // Collect unwritten shoulder/arm muscle-helper subtrees (restricted to master group 0,
        // excluding weapon/prop/IK attachment bones PH_*/IK_*, matching VI-Emotes 1.0.62).
        a.arm_helpers.clear();
        {
            auto is_arm_anchor = [&](int p) -> bool {
                if (p < 0)
                    return false;
                for (int s = 0; s < 2; ++s) {
                    if (p == a.rt.arm_clav[s] || p == a.rt.arm_bones[s][0] ||
                        p == a.rt.arm_bones[s][1] || p == a.rt.arm_bones[s][2])
                        return true;
                }
                return false;
            };
            int g0_cnt = n;
            fg_read_prefix(st, 0, nullptr, 0, nullptr, nullptr, &g0_cnt);
            const int hlp_lim = (g0_cnt > 0 && g0_cnt < n) ? g0_cnt : n;
            std::vector<uint8_t> excl_sub(n, 0);
            if (is_valid_ptr(a.ped) && runtime) {
                static const uint32_t kExclTags[] = {
                    joaat("PH_L_Hand"), joaat("PH_R_Hand"), joaat("IK_L_Hand"), joaat("IK_R_Hand"),
                };
                for (uint32_t tag : kExclTags) {
                    const int eb = runtime->bone_index_of(a.ped, tag);
                    if (eb >= 0 && eb < n)
                        excl_sub[eb] = 1u;
                }
            }
            std::vector<uint8_t> in_arm_hlp(n, 0);
            for (int b = 0; b < hlp_lim; ++b) {
                const int p = a.skel.parent[b];
                if (p >= 0 && p < n && excl_sub[p])
                    excl_sub[b] = 1u;
                if (excl_sub[b] || a.rt.in_write[b])
                    continue;
                if (is_arm_anchor(p) || (p >= 0 && in_arm_hlp[p])) {
                    in_arm_hlp[b] = 1u;
                    const int cls = fg_classify_helper_bone(st, b);
                    if (cls == 1 || cls == -1)
                        a.arm_helpers.push_back(b);
                }
            }
        }
        a.used_max_bone = compute_used_max_bone(a);
        a.prefix_cnt = fg_read_prefix(st, a.used_max_bone, a.prefix_grps, Active::kMaxPrefixGrps,
                                      nullptr, nullptr, &a.grp0_cnt);
        if (a.prefix_cnt <= 0)
            return false;
        return true;
    }

    bool prepare_from_cached(Active& a, const Active& old) const {
        const auto* st = static_cast<const uint8_t*>(a.state);
        const int n = static_cast<int>(old.skel.parent.size());
        if (n <= 0 || n > kMaxBones || old.live_lrot.size() != static_cast<size_t>(n) ||
            old.live_lpos.size() != static_cast<size_t>(n) || old.prefix_cnt <= 0)
            return false;
        // Never adopt a cached skeleton if the live skeleton's prefix groups already changed.
        if (!fg_check_prefix(st, old.prefix_grps, old.prefix_cnt, old.used_max_bone + 1, nullptr))
            return false;
        a.skel.parent = old.skel.parent;
        a.skel.bind_rot = old.skel.bind_rot;
        a.skel.bind_pos = old.skel.bind_pos;
        a.skel.entry_bone = a.entry_bone;
        for (int& b : a.skel.entry_bone)
            if (b >= n)
                b = -1;
        if (!a.rt.prepare(*a.clip, a.skel))
            return false;
        a.live_lrot = old.live_lrot;
        a.live_lpos = old.live_lpos;
        a.chosen_pos = old.chosen_pos;
        a.live_legs_complete = old.live_legs_complete;
        a.rt.configure_grounding(*a.clip, a.skel, a.chosen_pos, a.live_lrot, a.live_lpos, a.live_legs_complete, true);

        // Recompute arm_helpers & prefix groups for the new clip's bone set
        a.arm_helpers.clear();
        {
            auto is_arm_anchor = [&](int p) -> bool {
                if (p < 0) return false;
                for (int s = 0; s < 2; ++s)
                    if (p == a.rt.arm_clav[s] || p == a.rt.arm_bones[s][0] ||
                        p == a.rt.arm_bones[s][1] || p == a.rt.arm_bones[s][2])
                        return true;
                return false;
            };
            const int hlp_lim = (old.grp0_cnt > 0 && old.grp0_cnt < n) ? old.grp0_cnt : n;
            std::vector<uint8_t> excl_sub(n, 0);
            if (is_valid_ptr(a.ped) && runtime) {
                static const uint32_t kExclTags[] = {
                    joaat("PH_L_Hand"), joaat("PH_R_Hand"), joaat("IK_L_Hand"), joaat("IK_R_Hand"),
                };
                for (uint32_t tag : kExclTags) {
                    const int eb = runtime->bone_index_of(a.ped, tag);
                    if (eb >= 0 && eb < n)
                        excl_sub[eb] = 1u;
                }
            }
            std::vector<uint8_t> in_arm_hlp(n, 0);
            for (int b = 0; b < hlp_lim; ++b) {
                const int p = a.skel.parent[b];
                if (p >= 0 && p < n && excl_sub[p]) excl_sub[b] = 1u;
                if (excl_sub[b] || a.rt.in_write[b]) continue;
                if (is_arm_anchor(p) || (p >= 0 && in_arm_hlp[p])) {
                    in_arm_hlp[b] = 1u;
                    const int cls = fg_classify_helper_bone(st, b);
                    if (cls == 1 || cls == -1)
                        a.arm_helpers.push_back(b);
                }
            }
        }
        a.used_max_bone = compute_used_max_bone(a);
        a.prefix_cnt = fg_read_prefix(st, a.used_max_bone, a.prefix_grps, Active::kMaxPrefixGrps,
                                      nullptr, nullptr, &a.grp0_cnt);
        if (a.prefix_cnt <= 0)
            return false;
        a.hlp_cached_records = nullptr;
        a.hlp_cached_rec_n = 0;
        return true;
    }

    static float compute_weight(const Active& a, double now) noexcept {
        const float elapsed = static_cast<float>(now - a.t_created);
        float w = std::fmin(1.0f, std::fmax(0.0f, elapsed) / a.blend_in);
        const double ts = a.t_stop.load(std::memory_order_acquire);
        if (ts > 0.0)
            w *= std::fmin(1.0f, std::fmax(0.0f, 1.0f - static_cast<float>(now - ts) / kBlendOut));
        return w;
    }

    void reset_arm_helpers(Active& a, float* frame, const uint8_t* records, int rec_n,
                           size_t frame_bytes, float w, double now) const {
        if (a.arm_helpers.empty() || !is_valid_frame_ptr(frame) || !is_valid_ptr(records) || w <= 1e-4f)
            return;
        float fw = 0.0f;
        if (compute_weight(a, now) < 0.999f) {
            a.hlp_live_t = -1.0;
            fw = 1.0f;
        } else {
            if (a.hlp_live_t < 0.0)
                a.hlp_live_t = now;
            const float u = std::fmin(1.0f, std::fmax(0.0f, static_cast<float>(now - a.hlp_live_t) / kHelperFadeIn));
            fw = 1.0f - u * u * (3.0f - 2.0f * u);
        }
        const size_t nh = a.arm_helpers.size();
        if (a.hlp_cached_records != records || a.hlp_cached_rec_n != rec_n || a.hlp_rot_idx.size() != nh) {
            a.hlp_cached_records = records;
            a.hlp_cached_rec_n = rec_n;
            a.hlp_rot_idx.assign(nh, -1);
            a.hlp_pos_idx.assign(nh, -1);
            std::vector<int> raw_r(nh, 0xFFFF), raw_p(nh, 0xFFFF);
            std::vector<int> m_r(nh, 0), m_p(nh, 0), cnt_r(nh, 0), cnt_p(nh, 0);
            if (fg_read_records(records, rec_n, a.arm_helpers.data(), static_cast<int>(nh), 2, raw_r.data()) &&
                fg_read_records(records, rec_n, a.arm_helpers.data(), static_cast<int>(nh), 0, raw_p.data())) {
                for (size_t k = 0; k < nh; ++k) {
                    m_r[k] = raw_r[k] & 0x7FFF;
                    m_p[k] = raw_p[k] & 0x7FFF;
                }
                if (fg_count_channel_readers(records, rec_n, 2, m_r.data(), static_cast<int>(nh), cnt_r.data()) &&
                    fg_count_channel_readers(records, rec_n, 0, m_p.data(), static_cast<int>(nh), cnt_p.data())) {
                    for (size_t k = 0; k < nh; ++k) {
                        if (!(raw_r[k] & 0x8000) && cnt_r[k] == 1)
                            a.hlp_rot_idx[k] = m_r[k];
                        if (!(raw_p[k] & 0x8000) && cnt_p[k] == 1)
                            a.hlp_pos_idx[k] = m_p[k];
                    }
                }
            }
        }
        for (size_t k = 0; k < nh; ++k) {
            const int hb = a.arm_helpers[k];
            if (hb < 0 || hb >= rec_n || (hb < static_cast<int>(a.posed_mask.size()) && !a.posed_mask[hb]))
                continue;
            const int rch = a.hlp_rot_idx[k];
            if (rch >= 0) {
                const Q bq = qnorm(a.skel.bind_rot[hb]);
                const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
                float out[4]{};
                if (fg_read_channel(frame, rch, frame_bytes, bind, out, 4)) {
                    const Q lq = qnorm(Q{out[0], out[1], out[2], out[3]});
                    const float deg = 2.0f * std::acos(std::fmin(1.0f, std::fabs(qdot(lq, bq)))) * 57.29578f;
                    if (deg > kHelperMaxDeg || fw > 1e-4f) {
                        Q lim = (deg > kHelperMaxDeg && deg > 1e-3f) ? qnorm(slerp(bq, lq, kHelperMaxDeg / deg)) : lq;
                        if (fw > 1e-4f)
                            lim = qnorm(slerp(lim, bq, fw));
                        const float ours[4] = {lim.x, lim.y, lim.z, lim.w};
                        fg_blend_channel(frame, rch, frame_bytes, bind, ours, w, 4);
                    }
                }
            }
            const int pch = a.hlp_pos_idx[k];
            if (pch >= 0) {
                const V3& bp = a.skel.bind_pos[hb];
                const float bind[4] = {bp.x, bp.y, bp.z, 0.0f};
                float out[3]{};
                if (fg_read_channel(frame, pch, frame_bytes, bind, out, 3)) {
                    const V3 d{out[0] - bp.x, out[1] - bp.y, out[2] - bp.z};
                    const float dm = len(d);
                    if (dm > kHelperMaxM || fw > 1e-4f) {
                        const float keep = ((dm > kHelperMaxM && dm > 1e-6f) ? (kHelperMaxM / dm) : 1.0f) * (1.0f - fw);
                        const V3 lim = bp + d * keep;
                        const float ours[4] = {lim.x, lim.y, lim.z, 0.0f};
                        fg_blend_channel(frame, pch, frame_bytes, bind, ours, w, 3);
                    }
                }
            }
        }
    }

    void apply_active(Active& a, float* frame, uint8_t* records, int rec_count, size_t frame_bytes, PassKind pass,
                      double now, int* out_marker_idx, uint32_t out_marker_bits[4],
                      float weight_override = -1.0f, float hlp_w_override = -1.0f) {
        std::unique_lock<std::mutex> lock(a.mtx);
        if ((pass == kPassPose || pass == kPassFastPose) && a.prep.load(std::memory_order_relaxed) == 0)
            a.prep.store(prepare_active(a, frame, records, pass == kPassFastPose ? rec_count : 0) ? 1 : -1,
                         std::memory_order_release);
        if (a.prep.load(std::memory_order_relaxed) != 1)
            return;
        if (!is_valid_frame_ptr(frame) || !is_valid_ptr(records))
            return;

        const auto* st = static_cast<const uint8_t*>(a.state);
        const int n = static_cast<int>(a.skel.parent.size());
        int cur_bc = 0;
        if (!fg_check_prefix(st, a.prefix_grps, a.prefix_cnt, a.used_max_bone + 1, &cur_bc)) {
            a.bail.store(3, std::memory_order_relaxed);
            return;
        }
        const int eff_n = (cur_bc < n) ? cur_bc : n;
        const int rec_n = (rec_count > 0 && rec_count < eff_n) ? rec_count : eff_n;
        a.posed_mask.assign(n, 0);
        if (pass == kPassFastPose) {
            for (int b = 0; b < rec_n; ++b)
                a.posed_mask[b] = 1u;
        } else if (!fg_bone_posed_mask(st, n, eff_n, a.posed_mask.data())) {
            a.bail.store(4, std::memory_order_relaxed);
            return;
        }
        a.bail.store(0, std::memory_order_relaxed);

        const float raw_w = compute_weight(a, now);
        const double ts = a.t_stop.load(std::memory_order_acquire);
        if (ts > 0.0 && raw_w <= 0.0f && weight_override < 0.0f) {
            a.finished.store(true, std::memory_order_release);
            return;
        }
        const float w = (weight_override >= 0.0f) ? weight_override : raw_w;

        const float cur_rate = a.rate.load(std::memory_order_relaxed);
        if (!a.rate_driven && std::fabs(cur_rate - 1.0f) < 1e-4f) {
            a.anim_t = std::fmax(0.0, now - a.t_start);
            a.last_eval_now = now;
        } else {
            if (!a.rate_driven) {
                a.rate_driven = true;
                a.anim_t = std::fmax(0.0, now - a.t_start);
                a.last_eval_now = now;
            }
            double dt = now - a.last_eval_now;
            if (dt > 0.0) {
                if (dt > 0.1)
                    dt = 0.1;
                a.anim_t += dt * static_cast<double>(cur_rate);
                a.last_eval_now = now;
            }
        }

        const int count = static_cast<int>(a.rt.write.size());
        a.rot_index.resize(count);
        if (!fg_read_records(records, rec_n, a.rt.write.data(), count, 2, a.rot_index.data()))
            return;
        a.shared_check.resize(count);
        a.masked.resize(count);
        for (int i = 0; i < count; ++i)
            a.masked[i] = a.rot_index[i] & 0x7FFF;
        if (!fg_count_channel_readers(records, rec_n, 2, a.masked.data(), count, a.shared_check.data()))
            return;

        // Cancel live SKEL_ROOT tilt/roll in real time
        Q live_root_rot = a.skel.bind_rot[0];
        if (rec_n > 0 && a.posed_mask[0]) {
            int r0 = 0;
            const int b0 = 0;
            if (fg_read_records(records, rec_n, &b0, 1, 2, &r0) && !(r0 & 0x8000)) {
                const Q& bq = a.skel.bind_rot[0];
                const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
                float out[4]{};
                if (fg_read_channel(frame, r0 & 0x7FFF, frame_bytes, bind, out, 4))
                    live_root_rot = qnorm(Q{out[0], out[1], out[2], out[3]});
            }
        }

        a.writable.resize(count);
        a.fallback_lrot.resize(count);
        for (int i = 0; i < count; ++i) {
            const int b = a.rt.write[i];
            const bool has_track = !(a.rot_index[i] & 0x8000);
            const bool is_shared = has_track && a.shared_check[i] > 1;
            const bool ok_w = has_track && !is_shared && b >= 0 && b < rec_n && a.posed_mask[b];
            a.writable[i] = ok_w ? 1u : 0u;
            if (!ok_w) {
                Q actual = (b >= 0 && b < n) ? a.skel.bind_rot[b] : Q{};
                if (has_track && b >= 0 && b < rec_n && a.posed_mask[b]) {
                    const float bind[4] = {actual.x, actual.y, actual.z, actual.w};
                    float out[4]{};
                    if (fg_read_channel(frame, a.masked[i], frame_bytes, bind, out, 4))
                        actual = qnorm(Q{out[0], out[1], out[2], out[3]});
                }
                a.fallback_lrot[i] = actual;
            }
        }

        a.rt.use_foot_ik = !a.airborne.load(std::memory_order_relaxed);
        a.rt.evaluate(*a.clip, a.skel, static_cast<float>(std::fmax(0.0, a.anim_t)), a.rot, a.pos,
                      &live_root_rot, a.writable.data(), a.fallback_lrot.data(), nullptr);

        int written = 0;
        for (int i = 0; i < count; ++i) {
            if (!a.writable[i])
                continue;
            const int b = a.rt.write[i];
            const Q& bq = a.skel.bind_rot[b];
            const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
            const float ours[4] = {a.rot[i].x, a.rot[i].y, a.rot[i].z, a.rot[i].w};
            uint32_t wbits[4]{};
            if (fg_blend_channel(frame, a.masked[i], frame_bytes, bind, ours, w, 4, wbits)) {
                if (written == 0 && out_marker_idx && out_marker_bits) {
                    *out_marker_idx = a.masked[i];
                    std::memcpy(out_marker_bits, wbits, 16);
                }
                ++written;
            }
        }

        // Drive RB_* roll bones on LOD peds whose crExpressions job never runs
        if (a.clip->version >= 3 && a.expr_calls.load(std::memory_order_relaxed) == 0) {
            auto twist_x_of = [](Q q) -> float {
                q = qnorm(q);
                if (q.w < 0.0f)
                    q = {-q.x, -q.y, -q.z, -q.w};
                const float l = std::hypot(q.x, q.w);
                return l < 1e-6f ? 0.0f : 2.0f * std::atan2(q.x / l, q.w / l);
            };
            auto write_rb = [&](int rb, Q target_q) {
                if (rb < 0 || rb >= rec_n || !a.posed_mask[rb])
                    return;
                int ridx = 0;
                if (!fg_read_records(records, rec_n, &rb, 1, 2, &ridx) || (ridx & 0x8000))
                    return;
                const int rmasked = ridx & 0x7FFF;
                int rcnt = 0;
                if (!fg_count_channel_readers(records, rec_n, 2, &rmasked, 1, &rcnt) || rcnt != 1)
                    return;
                const Q& bq = a.skel.bind_rot[rb];
                const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
                const float ours[4] = {target_q.x, target_q.y, target_q.z, target_q.w};
                fg_blend_channel(frame, rmasked, frame_bytes, bind, ours, w, 4);
            };
            for (int side = 0; side < 2; ++side) {
                const int wi_u = a.rt.arm_write_idx[side][0];
                const int wi_h = a.rt.arm_write_idx[side][2];
                const int bu = a.rt.arm_bones[side][0];
                const int bf = a.rt.arm_bones[side][1];
                const int bh = a.rt.arm_bones[side][2];
                if (a.rb_arm[side] >= 0 && wi_u >= 0 && bu >= 0 && a.writable[wi_u] &&
                    a.skel.parent[a.rb_arm[side]] == bu) {
                    const float half = -0.5f * twist_x_of(mul(conj(a.skel.bind_rot[bu]), a.rot[wi_u]));
                    const Q rx{std::sin(0.5f * half), 0.0f, 0.0f, std::cos(0.5f * half)};
                    write_rb(a.rb_arm[side], qnorm(mul(a.skel.bind_rot[a.rb_arm[side]], rx)));
                }
                if (a.rb_fore[side] >= 0 && wi_h >= 0 && bh >= 0 && bf >= 0 && a.writable[wi_h] &&
                    a.skel.parent[a.rb_fore[side]] == bf) {
                    const float half = 0.5f * twist_x_of(mul(conj(a.skel.bind_rot[bh]), a.rot[wi_h]));
                    const Q rx{std::sin(0.5f * half), 0.0f, 0.0f, std::cos(0.5f * half)};
                    write_rb(a.rb_fore[side], qnorm(mul(a.skel.bind_rot[a.rb_fore[side]], rx)));
                }
            }
        }

        // Write body height / sway offset
        for (size_t k = 0; k < a.rt.pos_bones.size() && k < a.pos.size(); ++k) {
            int pidx = 0;
            const int pb = a.rt.pos_bones[k];
            if (pb < 0 || pb >= rec_n || !a.posed_mask[pb])
                continue;
            if (fg_read_records(records, rec_n, &pb, 1, 0, &pidx) && !(pidx & 0x8000)) {
                const int pmasked = pidx & 0x7FFF;
                int preaders = 0;
                if (fg_count_channel_readers(records, rec_n, 0, &pmasked, 1, &preaders) && preaders <= 1) {
                    const V3& bp = a.skel.bind_pos[pb];
                    const float bind[4] = {bp.x, bp.y, bp.z, 0.0f};
                    const float ours[4] = {a.pos[k].x, a.pos[k].y, a.pos[k].z, 0.0f};
                    fg_blend_channel(frame, pmasked, frame_bytes, bind, ours, w, 3);
                }
            }
        }

        if (pass == kPassPose) {
            const float hw = (hlp_w_override >= 0.0f) ? hlp_w_override : w;
            reset_arm_helpers(a, frame, records, rec_n, frame_bytes, hw, now);
            if (a.clip && w >= 0.999f && !a.blend_reset_done && a.t_stop.load(std::memory_order_relaxed) == 0.0) {
                a.blend_reset_done = true;
                const int hi_s = slot_hi.load(std::memory_order_relaxed);
                for (int si = 0; si < hi_s; ++si) {
                    if (slots[si].cur.load(std::memory_order_relaxed) == &a) {
                        slots[si].reset_gen.fetch_add(1u, std::memory_order_release);
                        break;
                    }
                }
            }
        }

        if (pass == kPassExpr)
            a.expr_calls.fetch_add(1, std::memory_order_relaxed);
        else if (pass == kPassPose || pass == kPassFastPose)
            a.calls.fetch_add(1, std::memory_order_relaxed);
    }

    void apply_guarded(Active* a, void* state, float* frame, uint8_t* records, int rec_count, size_t frame_bytes,
                       PassKind pass, double now, int* out_marker_idx, uint32_t out_marker_bits[4],
                       float weight_override = -1.0f, float hlp_w_override = -1.0f) {
        if (!a || a->state != state || a->finished.load(std::memory_order_acquire))
            return;
        if (pass != kPassPose && pass != kPassFastPose && a->prep.load(std::memory_order_acquire) != 1)
            return;
        a->in_use.fetch_add(1, std::memory_order_acq_rel);
        apply_active(*a, frame, records, rec_count, frame_bytes, pass, now, out_marker_idx, out_marker_bits,
                     weight_override, hlp_w_override);
        a->in_use.fetch_sub(1, std::memory_order_acq_rel);
    }

    void apply_slot(Slot& sl, void* state, float* frame, uint8_t* records, int rec_count, size_t frame_bytes, PassKind pass) {
        Active* cur = sl.cur.load(std::memory_order_acquire);
        if (!cur || cur->state != state)
            return;
        if (cur->is_player && (pass == kPassPose || pass == kPassFastPose))
            player_pose_seen_wall.store(GameRuntime::wall_now_s(), std::memory_order_relaxed);

        if ((pass == kPassPose || pass == kPassFastPose) && cur->prep.load(std::memory_order_acquire) == 0) {
            cur->in_use.fetch_add(1, std::memory_order_acq_rel);
            {
                std::unique_lock<std::mutex> lk(cur->mtx);
                if (cur->prep.load(std::memory_order_relaxed) == 0)
                    cur->prep.store(prepare_active(*cur, frame, records, pass == kPassFastPose ? rec_count : 0) ? 1 : -1,
                                    std::memory_order_release);
            }
            cur->in_use.fetch_sub(1, std::memory_order_acq_rel);
        }

        std::unique_lock<std::mutex> slot_lock(sl.frame_mtx);
        cur = sl.cur.load(std::memory_order_acquire);
        if (!cur || cur->state != state)
            return;

        const double now = anim_now();
        const bool cur_ready = cur->prep.load(std::memory_order_acquire) == 1;
        const float w_cur = cur_ready ? compute_weight(*cur, now) : 0.0f;
        Active* prev = sl.prev.load(std::memory_order_acquire);
        const bool prev_alive = prev && prev->state == state && !prev->finished.load(std::memory_order_acquire) &&
                                prev->prep.load(std::memory_order_acquire) == 1;
        const bool switching = cur_ready && prev_alive && w_cur < 0.999f &&
                               cur->t_stop.load(std::memory_order_acquire) == 0.0;
        const float hlp_w = switching ? 1.0f : w_cur;

        const bool allow_dedup = (pass == kPassCloth) || !cur_ready || (w_cur < 0.999f);
        if (allow_dedup && sl.last_frame == frame && sl.last_ch_idx >= 0 && (now - sl.last_write_time) < 0.015) {
            uint32_t cur_bits[4]{};
            if (fg_read_raw16(frame, sl.last_ch_idx, frame_bytes, cur_bits) &&
                std::memcmp(cur_bits, sl.last_ch_bits, 16) == 0) {
                if (pass == kPassPose && cur_ready && hlp_w > 1e-4f) {
                    cur->in_use.fetch_add(1, std::memory_order_acq_rel);
                    {
                        std::unique_lock<std::mutex> lk(cur->mtx);
                        const int n = static_cast<int>(cur->skel.parent.size());
                        int bc = 0;
                        if (fg_check_prefix(static_cast<const uint8_t*>(state), cur->prefix_grps, cur->prefix_cnt,
                                            cur->used_max_bone + 1, &bc)) {
                            const int eff_n = (bc < n) ? bc : n;
                            const int rec_n = (rec_count > 0 && rec_count < eff_n) ? rec_count : eff_n;
                            reset_arm_helpers(*cur, frame, records, rec_n, frame_bytes, hlp_w, now);
                        }
                    }
                    cur->in_use.fetch_sub(1, std::memory_order_acq_rel);
                }
                if (pass == kPassPose || pass == kPassFastPose)
                    sl.last_frame = nullptr;
                return;
            }
        }

        int marker_idx = -1;
        uint32_t marker_bits[4]{};
        if (cur_ready) {
            if (switching) {
                const double pts = prev->t_stop.load(std::memory_order_acquire);
                const float prev_w = (pts <= 0.0 || pts >= now - 0.05) ? 1.0f : -1.0f;
                apply_guarded(prev, state, frame, records, rec_count, frame_bytes, pass, now,
                              &marker_idx, marker_bits, prev_w, 0.0f);
            }
            apply_guarded(cur, state, frame, records, rec_count, frame_bytes, pass, now,
                          &marker_idx, marker_bits, -1.0f, hlp_w);
        } else if (prev_alive) {
            apply_guarded(prev, state, frame, records, rec_count, frame_bytes, pass, now,
                          &marker_idx, marker_bits, 1.0f, 1.0f);
        }

        if (pass == kPassPose || pass == kPassFastPose) {
            sl.last_frame = nullptr;
        } else if (marker_idx >= 0) {
            sl.last_frame = frame;
            sl.last_write_time = now;
            sl.last_ch_idx = marker_idx;
            std::memcpy(sl.last_ch_bits, marker_bits, 16);
        }
    }

    void apply_job_frame(void* job, PassKind pass, void** out_reset_solver = nullptr) {
        if (out_reset_solver)
            *out_reset_solver = nullptr;
        void* state = nullptr;
        float* frame = nullptr;
        uint8_t* records = nullptr;
        int rec_count = 0;
        size_t frame_bytes = 0;
        void* solver = nullptr;
        const bool ok = fg_job_extract(job, base, pass, &state, &frame, &records, &rec_count, &frame_bytes, &solver);
        if (!state)
            return;

        if (pass == kPassExpr)
            record_observed_state(state);

        const int hi = slot_hi.load(std::memory_order_acquire);
        for (int i = 0; i < hi; ++i) {
            Slot& sl = slots[i];
            Active* cur = sl.cur.load(std::memory_order_acquire);
            if (!cur || cur->state != state)
                continue;
            if (ok)
                apply_slot(sl, state, frame, records, rec_count, frame_bytes, pass);
            if (pass == kPassCloth && solver && out_reset_solver) {
                const uint32_t gen = sl.reset_gen.load(std::memory_order_acquire);
                if (gen > 0) {
                    std::unique_lock<std::mutex> lk(sl.frame_mtx);
                    if (sl.reset_done_gen != gen) {
                        sl.reset_done_gen = gen;
                        sl.reset_done_cnt = 0;
                    }
                    bool already = false;
                    for (int k = 0; k < sl.reset_done_cnt; ++k) {
                        if (sl.reset_done_solvers[k] == solver) {
                            already = true;
                            break;
                        }
                    }
                    if (!already && sl.reset_done_cnt < 8) {
                        sl.reset_done_solvers[sl.reset_done_cnt++] = solver;
                        *out_reset_solver = solver;
                    }
                }
            }
            break;
        }
    }

    void clean_arm_helpers_after_cloth(void* job) {
        const int hi = slot_hi.load(std::memory_order_acquire);
        if (hi <= 0)
            return;
        void* state = nullptr;
        float* frame = nullptr;
        uint8_t* records = nullptr;
        int rec_count = 0;
        size_t frame_bytes = 0;
        if (!fg_job_extract(job, base, kPassCloth, &state, &frame, &records, &rec_count, &frame_bytes) || !state)
            return;
        for (int i = 0; i < hi; ++i) {
            Slot& sl = slots[i];
            Active* cur = sl.cur.load(std::memory_order_acquire);
            if (!cur || cur->state != state)
                continue;
            std::unique_lock<std::mutex> slot_lock(sl.frame_mtx);
            cur = sl.cur.load(std::memory_order_acquire);
            if (!cur || cur->state != state || cur->finished.load(std::memory_order_acquire) ||
                cur->prep.load(std::memory_order_acquire) != 1)
                break;
            cur->in_use.fetch_add(1, std::memory_order_acq_rel);
            {
                std::unique_lock<std::mutex> lk(cur->mtx);
                const int n = static_cast<int>(cur->skel.parent.size());
                int bc = 0;
                if (fg_check_prefix(static_cast<const uint8_t*>(state), cur->prefix_grps, cur->prefix_cnt,
                                    cur->used_max_bone + 1, &bc)) {
                    const int eff_n = (bc < n) ? bc : n;
                    const int rec_n = (rec_count > 0 && rec_count < eff_n) ? rec_count : eff_n;
                    const double now = anim_now();
                    Active* prev = sl.prev.load(std::memory_order_acquire);
                    const bool prev_alive = prev && prev->state == state && !prev->finished.load(std::memory_order_acquire) &&
                                            prev->prep.load(std::memory_order_acquire) == 1;
                    const float w_cur = compute_weight(*cur, now);
                    const bool switching = cur->t_stop.load(std::memory_order_acquire) == 0.0 && prev_alive && w_cur < 0.999f;
                    reset_arm_helpers(*cur, frame, records, rec_n, frame_bytes, switching ? 1.0f : w_cur, now);
                }
            }
            cur->in_use.fetch_sub(1, std::memory_order_acq_rel);
            break;
        }
    }

    void retire_locked(Active* a) {
        if (!a)
            return;
        a->retired_at = GameRuntime::wall_now_s();
        retired.push_back(a);
    }

    void retire_slot_locked(Slot& sl) {
        {
            std::unique_lock<std::mutex> lk(sl.frame_mtx);
            sl.last_frame = nullptr;
            sl.last_ch_idx = -1;
        }
        retire_locked(sl.prev.exchange(nullptr, std::memory_order_acq_rel));
        retire_locked(sl.cur.exchange(nullptr, std::memory_order_acq_rel));
    }

    void stop_slot_locked(Slot& sl) {
        Active* cur = sl.cur.load(std::memory_order_acquire);
        if (!cur)
            return;
        double zero = 0.0;
        const double anow = anim_now();
        if (cur->t_stop.compare_exchange_strong(zero, anow, std::memory_order_acq_rel))
            cur->t_stop_wall.store(GameRuntime::wall_now_s(), std::memory_order_release);
    }

    bool resolve_bones(void* ped, void* state, const Clip& clip,
                       std::vector<int>& out_entry_bone, int& out_skel_root,
                       int out_rb_arm[2], int out_rb_fore[2]) const {
        out_entry_bone.assign(clip.entries.size(), -1);
        out_skel_root = -1;
        out_rb_arm[0] = out_rb_arm[1] = -1;
        out_rb_fore[0] = out_rb_fore[1] = -1;

        if (is_valid_ptr(ped) && runtime) {
            if (runtime->bone_index_of(ped, joaat("SKEL_Pelvis")) >= 0 &&
                runtime->bone_index_of(ped, joaat("SKEL_Head")) >= 0 &&
                runtime->bone_index_of(ped, joaat("SKEL_L_Foot")) >= 0 &&
                runtime->bone_index_of(ped, joaat("SKEL_R_Foot")) >= 0) {
                for (size_t e = 0; e < clip.entries.size(); ++e) {
                    int b = runtime->bone_index_of(ped, clip.entries[e].tag);
                    if (b < 0 && clip.entries[e].alt_tag != 0)
                        b = runtime->bone_index_of(ped, clip.entries[e].alt_tag);
                    out_entry_bone[e] = b;
                }
                out_skel_root = runtime->bone_index_of(ped, joaat("SKEL_ROOT"));
                out_rb_arm[0] = runtime->bone_index_of(ped, joaat("RB_L_ArmRoll"));
                out_rb_arm[1] = runtime->bone_index_of(ped, joaat("RB_R_ArmRoll"));
                out_rb_fore[0] = runtime->bone_index_of(ped, joaat("RB_L_ForeArmRoll"));
                out_rb_fore[1] = runtime->bone_index_of(ped, joaat("RB_R_ForeArmRoll"));
                return true;
            }
        }

        if (!is_valid_ptr(state))
            return false;

        std::vector<uint32_t> tags(clip.entries.size());
        std::vector<uint32_t> alts(clip.entries.size());
        for (size_t e = 0; e < clip.entries.size(); ++e) {
            tags[e] = clip.entries[e].tag;
            alts[e] = clip.entries[e].alt_tag;
        }
        bool is_humanoid = false;
        if (!fg_resolve_bones_from_state(static_cast<const uint8_t*>(state),
                                         tags.data(), alts.data(), static_cast<int>(tags.size()),
                                         out_entry_bone.data(), &out_skel_root,
                                         out_rb_arm, out_rb_fore, &is_humanoid)) {
            return false;
        }
        return is_humanoid;
    }

    bool start_ped_locked(void* ped, void* state, const ActiveClipSpec& spec, bool is_player,
                          bool use_move_clip, bool keep_phase, bool sync_to_player,
                          bool cutscene_bound, bool cutscene_fallback = false, float blend_override = -1.0f) {
        if (!runtime || !is_valid_ptr(state))
            return false;
        if (!cutscene_bound && !is_valid_ptr(ped))
            return false;
        const std::wstring& clip_path = (use_move_clip && !spec.move_path.empty()) ? spec.move_path : spec.stand_path;
        auto clip = load_clip_cached(clip_path);
        if (!clip)
            return false;

        std::vector<int> entry_bone;
        int skel_root_bone = -1;
        int rb_arm[2]{-1, -1};
        int rb_fore[2]{-1, -1};
        if (!resolve_bones(ped, state, *clip, entry_bone, skel_root_bone, rb_arm, rb_fore))
            return false;

        // Find existing slot for this ped/state or allocate a new one (slot 0 reserved for gameplay player)
        int target_idx = is_player ? 0 : -1;
        if (!is_player) {
            for (int i = 1; i < kSlots; ++i) {
                Active* cur = slots[i].cur.load(std::memory_order_acquire);
                if (cur && (cur->state == state || (is_valid_ptr(ped) && cur->ped == ped))) {
                    target_idx = i;
                    break;
                }
            }
            if (target_idx < 0) {
                for (int i = 1; i < kSlots; ++i) {
                    if (!slots[i].cur.load(std::memory_order_acquire)) {
                        target_idx = i;
                        break;
                    }
                }
            }
        }
        if (target_idx < 0)
            return false;

        Slot& sl = slots[target_idx];
        Active* old = sl.cur.load(std::memory_order_acquire);

        auto* a = new Active();
        a->clip_ref = clip;
        a->clip = clip.get();
        a->clip_path = clip_path;
        a->spec = spec;
        a->use_move_clip = use_move_clip;
        a->ped = is_valid_ptr(ped) ? ped : nullptr;
        if (a->ped)
            runtime->entity_to_handle(a->ped, a->handle);
        a->state = state;
        a->is_player = is_player;
        a->is_cutscene_bound = cutscene_bound;
        a->is_cutscene_fallback = cutscene_fallback;
        a->entry_bone = std::move(entry_bone);
        a->skel_root_bone = skel_root_bone;
        a->rb_arm[0] = rb_arm[0];
        a->rb_arm[1] = rb_arm[1];
        a->rb_fore[0] = rb_fore[0];
        a->rb_fore[1] = rb_fore[1];

        const double anow = anim_now();
        a->t_created = anow;
        a->t_start = anow;
        if (blend_override > 0.0f) {
            a->blend_in = blend_override;
        } else if (cutscene_bound) {
            a->blend_in = 0.08f;
        } else {
            a->blend_in = (old && old->state == state) ? kBlendSwitch : kBlendIn;
        }

        if (old) {
            a->airborne.store(old->airborne.load(std::memory_order_relaxed), std::memory_order_relaxed);
            a->rate.store(old->rate.load(std::memory_order_relaxed), std::memory_order_relaxed);
            a->rate_driven = old->rate_driven;
        }

        if (keep_phase && old) {
            a->t_start = old->t_start;
        } else if (sync_to_player) {
            Active* p0 = slots[0].cur.load(std::memory_order_acquire);
            if (p0 && p0->t_stop.load(std::memory_order_relaxed) == 0.0)
                a->t_start = p0->t_start;
        }

        // Instant cached preparation ONLY when switching clips on the exact same validated skeleton
        bool cached_ok = false;
        if (old && old->state == state && old->prep.load(std::memory_order_acquire) == 1) {
            std::unique_lock<std::mutex> lk(old->mtx);
            if (prepare_from_cached(*a, *old)) {
                a->prep.store(1, std::memory_order_release);
                cached_ok = true;
            }
        }

        if (old && old->state == state && cached_ok) {
            Active* prev_old = sl.prev.exchange(old, std::memory_order_acq_rel);
            retire_locked(prev_old);
            sl.cur.store(a, std::memory_order_release);
        } else {
            retire_slot_locked(sl);
            sl.cur.store(a, std::memory_order_release);
        }

        int hi = slot_hi.load(std::memory_order_relaxed);
        if (target_idx + 1 > hi)
            slot_hi.store(target_idx + 1, std::memory_order_release);
        return true;
    }

    bool rebind_or_rearm_slot_locked(int idx, Slot& sl, Active* old, void* ped, void* st, const char* reason) {
        if (!old || !old->clip_ref || !is_valid_ptr(st))
            return false;
        std::vector<int> entry_bone;
        int skel_root_bone = -1;
        int rb_arm[2]{-1, -1};
        int rb_fore[2]{-1, -1};
        if (!resolve_bones(ped, st, *old->clip, entry_bone, skel_root_bone, rb_arm, rb_fore))
            return false;

        auto* nb = new Active();
        nb->clip_ref = old->clip_ref;
        nb->clip = old->clip;
        nb->clip_path = old->clip_path;
        nb->spec = old->spec;
        nb->use_move_clip = old->use_move_clip;
        nb->handle = old->handle;
        nb->ped = is_valid_ptr(ped) ? ped : nullptr;
        if (nb->ped && !nb->handle.valid() && runtime)
            runtime->entity_to_handle(nb->ped, nb->handle);
        nb->state = st;
        nb->is_player = old->is_player;
        nb->is_cutscene_bound = old->is_cutscene_bound;
        nb->is_cutscene_fallback = old->is_cutscene_fallback;
        nb->entry_bone = std::move(entry_bone);
        nb->skel_root_bone = skel_root_bone;
        nb->rb_arm[0] = rb_arm[0];
        nb->rb_arm[1] = rb_arm[1];
        nb->rb_fore[0] = rb_fore[0];
        nb->rb_fore[1] = rb_fore[1];
        nb->t_start = old->t_start;
        nb->t_created = anim_now();
        nb->blend_in = 0.08f;
        nb->rate.store(old->rate.load(std::memory_order_relaxed), std::memory_order_relaxed);
        nb->airborne.store(old->airborne.load(std::memory_order_relaxed), std::memory_order_relaxed);
        nb->rate_driven = old->rate_driven;

        retire_slot_locked(sl);
        sl.cur.store(nb, std::memory_order_release);
        if (idx == 0) {
            log_write(LogLevel::Info, "pose_hooks: slot 0 %s (state=0x%llX bc=%d clip=%s)",
                      reason, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(st)),
                      fg_bone_count(static_cast<const uint8_t*>(st)), old->spec.id.c_str());
        }
        return true;
    }

    bool state_recently_observed(void* st, double max_age_s) {
        if (!st)
            return false;
        const double now_w = GameRuntime::wall_now_s();
        std::lock_guard<std::mutex> lk(obs_mtx);
        for (int i = 0; i < kMaxObserved; ++i) {
            if (observed[i].state == st && (now_w - observed[i].last_seen_wall) <= max_age_s)
                return true;
        }
        return false;
    }

    void recruit_cutscene_actors_locked() {
        if (!cutscene.enabled || !runtime || !base)
            return;

        const double now_w = GameRuntime::wall_now_s();
        const bool player_stale = (now_w - player_pose_seen_wall.load(std::memory_order_relaxed)) > 0.10;

        // If protagonist_only mode is active and gameplay slot 0 is actively being posed again,
        // release any Tier-2 proximity/blind fallback slots while keeping Tier-1 exact-hash clones.
        if (cutscene.protagonist_only && !player_stale) {
            const int hi = slot_hi.load(std::memory_order_relaxed);
            for (int s = 1; s < hi; ++s) {
                Active* cur = slots[s].cur.load(std::memory_order_relaxed);
                if (cur && cur->is_cutscene_bound && cur->is_cutscene_fallback &&
                    cur->t_stop.load(std::memory_order_relaxed) == 0.0) {
                    stop_slot_locked(slots[s]);
                }
            }
        }

        // Gather recently observed pose_states that are not yet dancing in any non-stopping slot
        std::vector<void*> fresh_states;
        {
            std::lock_guard<std::mutex> lk(obs_mtx);
            for (int i = 0; i < kMaxObserved; ++i) {
                void* st = observed[i].state;
                if (!st || (now_w - observed[i].last_seen_wall) > 0.45)
                    continue;
                bool already = false;
                const int hi = slot_hi.load(std::memory_order_relaxed);
                for (int s = 0; s < hi; ++s) {
                    Active* cur = slots[s].cur.load(std::memory_order_relaxed);
                    if (cur && cur->state == st && cur->t_stop.load(std::memory_order_relaxed) == 0.0) {
                        already = true;
                        break;
                    }
                }
                if (!already)
                    fresh_states.push_back(st);
            }
        }
        if (fresh_states.empty())
            return;

        // Map fresh pose_states -> live CPed* across ALL ped pools (spatial grid + entity pools + fwPool)
        std::vector<void*> all_peds;
        runtime->collect_all_peds(cutscene.player_ped, cutscene.px, cutscene.py, cutscene.pz, all_peds);

        struct StatePedMatch {
            void* state = nullptr;
            void* ped = nullptr;
            uint32_t model_hash = 0;
            float dist_sq = 1e18f;
        };
        std::vector<StatePedMatch> matches;
        matches.reserve(fresh_states.size());

        for (void* st : fresh_states) {
            StatePedMatch m{};
            m.state = st;
            for (void* ped : all_peds) {
                if (runtime->ped_skeleton_of(ped) == st) {
                    m.ped = ped;
                    m.model_hash = runtime->read_entity_model_hash(ped);
                    float x = 0.0f, y = 0.0f, z = 0.0f;
                    if (runtime->read_entity_pos(ped, x, y, z)) {
                        const float dx = x - cutscene.px, dy = y - cutscene.py, dz = z - cutscene.pz;
                        m.dist_sq = dx * dx + dy * dy + dz * dz;
                    }
                    break;
                }
            }
            matches.push_back(m);
        }

        // Cutscene-All mode (Ctrl+9 ON): bind EVERY fresh humanoid skeleton (pool ped OR direct state*)
        if (!cutscene.protagonist_only) {
            int bound_now = 0;
            for (const auto& m : matches) {
                if (start_ped_locked(m.ped, m.state, cutscene.spec, false, false, false, true, true, false, 0.08f))
                    ++bound_now;
            }
            if (bound_now > 0) {
                log_write(LogLevel::Info, "pose_hooks: cutscene-all bound %d actor(s) (total active=%d)",
                          bound_now, active_slot_count_locked());
            }
            return;
        }

        // Protagonist-Only mode (Ctrl+9 OFF):
        // Check if we already have an actively-evaluating cutscene-bound slot
        bool has_active_cutscene_protag = false;
        {
            const int hi = slot_hi.load(std::memory_order_relaxed);
            for (int s = 1; s < hi; ++s) {
                Active* cur = slots[s].cur.load(std::memory_order_relaxed);
                if (cur && cur->is_cutscene_bound && cur->t_stop.load(std::memory_order_relaxed) == 0.0 &&
                    state_recently_observed(cur->state, 0.20)) {
                    has_active_cutscene_protag = true;
                    break;
                }
            }
        }

        auto is_exact_player_hash = [&](uint32_t mh) -> bool {
            if (mh == 0) return false;
            if (cutscene.player_model_hash != 0 && mh == cutscene.player_model_hash)
                return true;
            for (uint32_t sh : cutscene.seen_player_hashes)
                if (sh == mh) return true;
            return false;
        };

        // Tier 1 (ALWAYS runs in cutscene, even when off-camera slot 0 still ticks):
        // bind cutscene clones matching the exact gameplay player model hash (Jason / Lucia).
        for (const auto& m : matches) {
            if (m.ped && is_exact_player_hash(m.model_hash)) {
                if (start_ped_locked(m.ped, m.state, cutscene.spec, false, false, false, true, true, false, 0.08f)) {
                    log_write(LogLevel::Info,
                              "pose_hooks: cutscene protagonist clone bound (tier1 hash=0x%08X state=0x%llX)",
                              static_cast<unsigned>(m.model_hash),
                              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(m.state)));
                    has_active_cutscene_protag = true;
                }
            }
        }

        if (!player_stale || has_active_cutscene_protag)
            return;

        // Tier 2a: Known Jason/Lucia cutscene archetype names
        static const uint32_t kProtagFallbacks[] = {
            joaat("player_zero"), joaat("player_one"),
            joaat("cs_jason"), joaat("cs_lucia"),
            joaat("ig_jason"), joaat("ig_lucia"),
            joaat("p_m_jason"), joaat("p_f_lucia"),
            joaat("cs_jason_01"), joaat("cs_lucia_01"),
        };
        for (const auto& m : matches) {
            if (!m.ped || m.model_hash == 0)
                continue;
            bool hit = false;
            for (uint32_t fb : kProtagFallbacks) {
                if (m.model_hash == fb) {
                    hit = true;
                    break;
                }
            }
            if (hit && start_ped_locked(m.ped, m.state, cutscene.spec, false, false, false, true, true, false, 0.08f)) {
                log_write(LogLevel::Info,
                          "pose_hooks: cutscene protagonist bound (tier2a hash=0x%08X state=0x%llX)",
                          static_cast<unsigned>(m.model_hash),
                          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(m.state)));
                return;
            }
        }

        // Tier 2b: Closest fresh humanoid CPed* within 8 m of the hidden gameplay player anchor
        std::sort(matches.begin(), matches.end(), [](const StatePedMatch& a, const StatePedMatch& b) {
            return a.dist_sq < b.dist_sq;
        });
        for (const auto& m : matches) {
            if (m.ped && m.dist_sq <= 64.0f) {
                if (start_ped_locked(m.ped, m.state, cutscene.spec, false, false, false, true, true, true, 0.08f)) {
                    log_write(LogLevel::Info,
                              "pose_hooks: cutscene protagonist bound (tier2b anchor dist=%.2fm hash=0x%08X state=0x%llX)",
                              std::sqrt(m.dist_sq), static_cast<unsigned>(m.model_hash),
                              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(m.state)));
                    return;
                }
            }
        }

        // Tier 2c: Pure CCutSceneAnimatedActor fallback (not in ped pools): bind first fresh humanoid state*
        for (const auto& m : matches) {
            if (!m.ped) {
                if (start_ped_locked(nullptr, m.state, cutscene.spec, false, false, false, true, true, true, 0.08f)) {
                    log_write(LogLevel::Info,
                              "pose_hooks: cutscene actor bound directly via state* (tier2c state=0x%llX)",
                              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(m.state)));
                    return;
                }
            }
        }
    }

    int active_slot_count_locked() const noexcept {
        int n = 0;
        const int hi = slot_hi.load(std::memory_order_relaxed);
        for (int i = 0; i < hi; ++i)
            if (slots[i].cur.load(std::memory_order_relaxed))
                ++n;
        return n;
    }

    static inline std::atomic<Impl*> active_impl{nullptr};
    static uintptr_t on_eval_pose(void* state, float* frame, uint8_t* records, uintptr_t defaults);
    static uint8_t on_fast_pose_job(void* job);
    static uint8_t on_cloth_job(void* job);
    static uint8_t on_expr_job(void* job);
};

uintptr_t PoseHooks::Impl::on_eval_pose(void* state, float* frame, uint8_t* records, uintptr_t defaults) {
    Impl* im = active_impl.load(std::memory_order_acquire);
    if (!im || !im->eval_orig)
        return 0;

    im->record_observed_state(state);

    const int hi = im->slot_hi.load(std::memory_order_acquire);
    if (hi > 0 && is_valid_frame_ptr(frame) && is_valid_ptr(records)) {
        for (int i = 0; i < hi; ++i) {
            Slot& sl = im->slots[i];
            Active* cur = sl.cur.load(std::memory_order_acquire);
            if (!cur || cur->state != state)
                continue;
            im->apply_slot(sl, state, frame, records, 0, 0, kPassPose);
            break;
        }
    }
    return im->eval_orig(state, frame, records, defaults);
}

uint8_t PoseHooks::Impl::on_fast_pose_job(void* job) {
    Impl* im = active_impl.load(std::memory_order_acquire);
    if (!im || !im->fast_orig)
        return 0;

    void* state = nullptr;
    float* frame = nullptr;
    uint8_t* records = nullptr;
    int fast_n = 0;
    if (fg_fast_pose_extract(job, &state, &frame, &records, &fast_n)) {
        im->record_observed_state(state);
        const int hi = im->slot_hi.load(std::memory_order_acquire);
        for (int i = 0; i < hi; ++i) {
            Slot& sl = im->slots[i];
            Active* cur = sl.cur.load(std::memory_order_acquire);
            if (!cur || cur->state != state)
                continue;
            im->apply_slot(sl, state, frame, records, fast_n, 0, kPassFastPose);
            break;
        }
    }
    return im->fast_orig(job);
}

uint8_t PoseHooks::Impl::on_cloth_job(void* job) {
    Impl* im = active_impl.load(std::memory_order_acquire);
    if (!im || !im->cloth_orig)
        return 0;

    void* reset_solver = nullptr;
    if (im->slot_hi.load(std::memory_order_acquire) > 0)
        im->apply_job_frame(job, kPassCloth, &reset_solver);

    bool had_bit = false;
    bool did_reset = false;
    if (reset_solver)
        did_reset = fg_solver_reset_begin(reset_solver, &had_bit);

    const uint8_t ret = im->cloth_orig(job);

    if (did_reset)
        fg_solver_reset_end(reset_solver, had_bit);
    if (im->slot_hi.load(std::memory_order_acquire) > 0)
        im->clean_arm_helpers_after_cloth(job);
    return ret;
}

uint8_t PoseHooks::Impl::on_expr_job(void* job) {
    Impl* im = active_impl.load(std::memory_order_acquire);
    if (!im || !im->expr_orig)
        return 0;

    const uint8_t ret = im->expr_orig(job);
    if (im->slot_hi.load(std::memory_order_acquire) > 0 || im->observe_enabled.load(std::memory_order_acquire))
        im->apply_job_frame(job, kPassExpr);
    return ret;
}

PoseHooks::PoseHooks() : impl_(new Impl()) {}
PoseHooks::~PoseHooks() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool PoseHooks::init(GameRuntime* runtime) {
    if (!impl_ || !runtime || !runtime->ready())
        return false;
    fault_guard_install();

    impl_->runtime = runtime;
    impl_->base = runtime->game_base();
    Impl::active_impl.store(impl_, std::memory_order_release);

    const MH_STATUS mh_st = MH_Initialize();
    if (mh_st != MH_OK && mh_st != MH_ERROR_ALREADY_INITIALIZED) {
        log_write(LogLevel::Error, "pose_hooks: MH_Initialize failed (%d)", static_cast<int>(mh_st));
        return false;
    }

    auto hook_rva = [&](uint64_t rva, const uint8_t* sig, size_t sig_n, void* detour, void** orig_out,
                        void*& target_out, const char* name) -> bool {
        if (!verify_signature(impl_->base, rva, sig, sig_n)) {
            log_write(LogLevel::Warn, "pose_hooks: %s signature mismatch at +0x%llX",
                      name, static_cast<unsigned long long>(rva));
            return false;
        }
        void* target = reinterpret_cast<void*>(impl_->base + static_cast<uintptr_t>(rva));
        if (MH_CreateHook(target, detour, orig_out) != MH_OK) {
            log_write(LogLevel::Warn, "pose_hooks: MH_CreateHook failed for %s", name);
            return false;
        }
        if (MH_EnableHook(target) != MH_OK) {
            MH_RemoveHook(target);
            log_write(LogLevel::Warn, "pose_hooks: MH_EnableHook failed for %s", name);
            return false;
        }
        target_out = target;
        return true;
    };

    if (!hook_rva(kEvalPoseRva, kEvalPoseStart, sizeof(kEvalPoseStart),
                  reinterpret_cast<void*>(&Impl::on_eval_pose), reinterpret_cast<void**>(&impl_->eval_orig),
                  impl_->eval_target, "eval_pose")) {
        return false;
    }

    bool fast_ok = false, cloth_ok = false, expr_ok = false;
    if (runtime->has_enqueue_pose()) {
        fast_ok = hook_rva(kFastPoseJobRva, kFastPoseJobStart, sizeof(kFastPoseJobStart),
                           reinterpret_cast<void*>(&Impl::on_fast_pose_job), reinterpret_cast<void**>(&impl_->fast_orig),
                           impl_->fast_target, "fast_pose_job");
        cloth_ok = hook_rva(kClothJobRva, kClothJobStart, sizeof(kClothJobStart),
                            reinterpret_cast<void*>(&Impl::on_cloth_job), reinterpret_cast<void**>(&impl_->cloth_orig),
                            impl_->cloth_target, "cloth_job");
        expr_ok = hook_rva(kExprJobRva, kExprJobStart, sizeof(kExprJobStart),
                           reinterpret_cast<void*>(&Impl::on_expr_job), reinterpret_cast<void**>(&impl_->expr_orig),
                           impl_->expr_target, "expr_job");
    }

    impl_->ready = true;
    log_write(LogLevel::Info, "pose_hooks: ready (eval_pose%s%s%s)",
              fast_ok ? ", fast_pose" : "", expr_ok ? ", expr" : "", cloth_ok ? ", cloth" : "");
    return true;
}

void PoseHooks::shutdown() {
    if (!impl_)
        return;
    impl_->ready = false;
    impl_->observe_enabled.store(false, std::memory_order_release);

    auto unhook = [](void*& target) {
        if (target) {
            MH_DisableHook(target);
            MH_RemoveHook(target);
            target = nullptr;
        }
    };
    unhook(impl_->eval_target);
    unhook(impl_->fast_target);
    unhook(impl_->cloth_target);
    unhook(impl_->expr_target);

    if (Impl::active_impl.load(std::memory_order_acquire) == impl_)
        Impl::active_impl.store(nullptr, std::memory_order_release);

    std::lock_guard<std::mutex> lk(impl_->ctl_mtx);
    for (Slot& sl : impl_->slots)
        impl_->retire_slot_locked(sl);
    impl_->slot_hi.store(0, std::memory_order_release);
    for (Active* a : impl_->retired) {
        if (a->in_use.load(std::memory_order_acquire) == 0)
            delete a;
    }
    impl_->retired.clear();
    impl_->clip_cache.clear();
}

bool PoseHooks::ready() const noexcept { return impl_ && impl_->ready; }

void PoseHooks::set_paused(bool want) {
    if (!impl_)
        return;
    std::lock_guard<std::mutex> lk(impl_->pause_mtx);
    const bool cur = impl_->paused.load(std::memory_order_relaxed);
    if (cur == want)
        return;
    const double t = GameRuntime::wall_now_s();
    if (want) {
        impl_->pause_start.store(t, std::memory_order_relaxed);
        impl_->paused.store(true, std::memory_order_release);
    } else {
        const double dt = std::fmax(0.0, t - impl_->pause_start.load(std::memory_order_relaxed));
        impl_->pause_accum.store(impl_->pause_accum.load(std::memory_order_relaxed) + dt, std::memory_order_release);
        impl_->paused.store(false, std::memory_order_release);
    }
}

bool PoseHooks::is_paused() const noexcept {
    return impl_ && impl_->paused.load(std::memory_order_acquire);
}

double PoseHooks::anim_now_s() const noexcept {
    return impl_ ? impl_->anim_now() : 0.0;
}

bool PoseHooks::start_ped(void* ped, const ActiveClipSpec& spec, bool is_player,
                          bool use_move_clip, bool keep_phase, bool sync_to_player) {
    if (!impl_ || !impl_->ready || !impl_->runtime || !is_valid_ptr(ped))
        return false;
    void* state = impl_->runtime->ped_skeleton_of(ped);
    if (!is_valid_ptr(state))
        return false;
    std::lock_guard<std::mutex> lk(impl_->ctl_mtx);
    return impl_->start_ped_locked(ped, state, spec, is_player, use_move_clip, keep_phase, sync_to_player, false);
}

void PoseHooks::stop_ped(void* ped) {
    if (!impl_ || !is_valid_ptr(ped))
        return;
    std::lock_guard<std::mutex> lk(impl_->ctl_mtx);
    const int hi = impl_->slot_hi.load(std::memory_order_relaxed);
    for (int i = 0; i < hi; ++i) {
        Active* cur = impl_->slots[i].cur.load(std::memory_order_acquire);
        if (cur && cur->ped == ped)
            impl_->stop_slot_locked(impl_->slots[i]);
    }
}

void PoseHooks::stop_all_npcs() {
    if (!impl_)
        return;
    std::lock_guard<std::mutex> lk(impl_->ctl_mtx);
    for (int i = 1; i < kSlots; ++i)
        impl_->stop_slot_locked(impl_->slots[i]);
}

void PoseHooks::stop_all() {
    if (!impl_)
        return;
    std::lock_guard<std::mutex> lk(impl_->ctl_mtx);
    impl_->cutscene.enabled = false;
    impl_->observe_enabled.store(false, std::memory_order_release);
    for (int i = 0; i < kSlots; ++i)
        impl_->stop_slot_locked(impl_->slots[i]);
}

bool PoseHooks::is_ped_active(void* ped) const {
    if (!impl_ || !impl_->runtime || !is_valid_ptr(ped))
        return false;
    void* live_state = impl_->runtime->ped_skeleton_of(ped);
    const double wnow = GameRuntime::wall_now_s();
    const int hi = impl_->slot_hi.load(std::memory_order_acquire);
    for (int i = 0; i < hi; ++i) {
        Active* cur = impl_->slots[i].cur.load(std::memory_order_acquire);
        if (!cur || cur->ped != ped || cur->t_stop.load(std::memory_order_relaxed) != 0.0)
            continue;
        if (cur->prep.load(std::memory_order_acquire) < 0)
            return false;
        if (cur->state == nullptr) {
            // Brief dormant grace during 1-frame skeleton swap
            return (wnow - cur->dormant_t) < 0.5;
        }
        if (is_valid_ptr(live_state) && cur->state != live_state)
            return false;
        return true;
    }
    return false;
}

void PoseHooks::set_ped_rate(void* ped, float rate) {
    if (!impl_ || !is_valid_ptr(ped) || !(rate > 0.0f) || rate != rate)
        return;
    const float clamped = std::fmax(0.25f, std::fmin(2.20f, rate));
    const int hi = impl_->slot_hi.load(std::memory_order_acquire);
    for (int i = 0; i < hi; ++i) {
        Active* cur = impl_->slots[i].cur.load(std::memory_order_acquire);
        if (cur && cur->ped == ped) {
            cur->rate.store(clamped, std::memory_order_relaxed);
            break;
        }
    }
}

void PoseHooks::set_ped_airborne(void* ped, bool airborne) {
    if (!impl_ || !is_valid_ptr(ped))
        return;
    const int hi = impl_->slot_hi.load(std::memory_order_acquire);
    for (int i = 0; i < hi; ++i) {
        Active* cur = impl_->slots[i].cur.load(std::memory_order_acquire);
        if (cur && cur->ped == ped) {
            cur->airborne.store(airborne, std::memory_order_relaxed);
            break;
        }
    }
}

int PoseHooks::active_slot_count() const noexcept {
    if (!impl_)
        return 0;
    int n = 0;
    const int hi = impl_->slot_hi.load(std::memory_order_acquire);
    for (int i = 0; i < hi; ++i)
        if (impl_->slots[i].cur.load(std::memory_order_relaxed))
            ++n;
    return n;
}

void PoseHooks::set_cutscene_broadcast(bool enabled, const ActiveClipSpec& spec,
                                       bool protagonist_only, uint32_t player_model_hash,
                                       void* player_ped, float px, float py, float pz) {
    if (!impl_)
        return;
    std::lock_guard<std::mutex> lk(impl_->ctl_mtx);
    const bool spec_changed = impl_->cutscene.enabled && (impl_->cutscene.spec.id != spec.id);
    const bool switched_to_protag = impl_->cutscene.enabled && !impl_->cutscene.protagonist_only && protagonist_only;

    impl_->cutscene.enabled = enabled;
    impl_->cutscene.spec = spec;
    impl_->cutscene.protagonist_only = protagonist_only;
    if (player_model_hash != 0) {
        impl_->cutscene.player_model_hash = player_model_hash;
        auto& hashes = impl_->cutscene.seen_player_hashes;
        if (std::find(hashes.begin(), hashes.end(), player_model_hash) == hashes.end() && hashes.size() < 8)
            hashes.push_back(player_model_hash);
    }
    impl_->cutscene.player_ped = player_ped;
    impl_->cutscene.px = px;
    impl_->cutscene.py = py;
    impl_->cutscene.pz = pz;
    impl_->observe_enabled.store(enabled, std::memory_order_release);

    if (enabled && switched_to_protag) {
        for (int i = 1; i < kSlots; ++i) {
            Active* cur = impl_->slots[i].cur.load(std::memory_order_acquire);
            if (cur && cur->is_cutscene_bound)
                impl_->stop_slot_locked(impl_->slots[i]);
        }
    } else if (enabled && spec_changed) {
        // Immediately switch all already-bound cutscene actors to the newly selected dance clip!
        const int hi = impl_->slot_hi.load(std::memory_order_relaxed);
        for (int i = 1; i < hi; ++i) {
            Active* cur = impl_->slots[i].cur.load(std::memory_order_acquire);
            if (!cur || !cur->is_cutscene_bound || cur->t_stop.load(std::memory_order_relaxed) != 0.0)
                continue;
            if (is_valid_ptr(cur->state)) {
                impl_->start_ped_locked(cur->ped, cur->state, spec, false, false, false, true,
                                        true, cur->is_cutscene_fallback, 0.12f);
            }
        }
    }
}

void PoseHooks::clear_cutscene_broadcast() {
    if (!impl_)
        return;
    std::lock_guard<std::mutex> lk(impl_->ctl_mtx);
    impl_->cutscene.enabled = false;
    impl_->observe_enabled.store(false, std::memory_order_release);
    for (int i = 1; i < kSlots; ++i) {
        Active* cur = impl_->slots[i].cur.load(std::memory_order_acquire);
        if (cur && cur->is_cutscene_bound)
            impl_->stop_slot_locked(impl_->slots[i]);
    }
}

double PoseHooks::player_pose_last_seen_s() const noexcept {
    return impl_ ? impl_->player_pose_seen_wall.load(std::memory_order_relaxed) : 0.0;
}

void PoseHooks::tick(double /*dt*/) {
    if (!impl_ || !impl_->ready)
        return;

    std::lock_guard<std::mutex> lk(impl_->ctl_mtx);

    const double wnow = GameRuntime::wall_now_s();
    const double anow = impl_->anim_now();

    for (int i = 0; i < kSlots; ++i) {
        Slot& sl = impl_->slots[i];
        Active* cur = sl.cur.load(std::memory_order_acquire);
        if (!cur)
            continue;
        const double tsw = cur->t_stop_wall.load(std::memory_order_acquire);
        const bool timed_out_stop = (tsw > 0.0 && (wnow - tsw) > static_cast<double>(kBlendOut) + 0.5);
        if (cur->finished.load(std::memory_order_acquire) || timed_out_stop) {
            impl_->retire_slot_locked(sl);
            continue;
        }
        // Retire finished outgoing switch clip
        Active* prev = sl.prev.load(std::memory_order_acquire);
        if (prev && cur->prep.load(std::memory_order_acquire) == 1 &&
            Impl::compute_weight(*cur, anow) >= 0.999f) {
            if (sl.prev.compare_exchange_strong(prev, nullptr, std::memory_order_acq_rel))
                impl_->retire_locked(prev);
        }

        const bool stopping = (cur->t_stop.load(std::memory_order_acquire) > 0.0);
        const int prep_val = cur->prep.load(std::memory_order_acquire);

        // Log slot 0 prepare & bail diagnostics once per state transition (zero per-frame spam)
        if (i == 0) {
            if (prep_val != 0 && !cur->logged_prep.exchange(true, std::memory_order_acq_rel)) {
                if (prep_val == 1) {
                    std::unique_lock<std::mutex> plk(cur->mtx, std::try_to_lock);
                    if (plk.owns_lock()) {
                        log_write(LogLevel::Info,
                                  "pose_hooks: slot 0 prepared (%s: bc=%zu mapped=%d write=%zu prefix=%d grp0=%d helpers=%zu)",
                                  cur->spec.id.c_str(), cur->skel.parent.size(), cur->rt.mapped,
                                  cur->rt.write.size(), cur->prefix_cnt, cur->grp0_cnt, cur->arm_helpers.size());
                    }
                } else {
                    log_write(LogLevel::Warn, "pose_hooks: slot 0 prepare FAILED (%s, state=0x%llX)",
                              cur->spec.id.c_str(),
                              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(cur->state)));
                }
            }
            const int bail_now = cur->bail.load(std::memory_order_relaxed);
            if (bail_now != sl.dbg_bail) {
                if (bail_now != 0 || sl.dbg_bail != 0)
                    log_write(LogLevel::Warn, "pose_hooks: slot 0 bail %d -> %d (%s)",
                              sl.dbg_bail, bail_now, cur->spec.id.c_str());
                sl.dbg_bail = bail_now;
            }
        }

        if (stopping)
            continue;

        // Maintain live skeleton binding & prefix invariance (fixes movement / weapon-sling / scene-cut drops)
        if (cur->ped != nullptr || cur->handle.valid()) {
            void* ped = cur->handle.valid() ? impl_->runtime->handle_to_entity(cur->handle) : cur->ped;
            if (!is_valid_ptr(ped))
                ped = nullptr;
            void* st = ped ? impl_->runtime->ped_skeleton_of(ped) : nullptr;
            if (!is_valid_ptr(st))
                st = nullptr;

            if (i == 0) {
                const int bc_now = st ? fg_bone_count(static_cast<const uint8_t*>(st)) : 0;
                if (bc_now != sl.dbg_bc) {
                    if (sl.dbg_bc != 0 || bc_now == 0)
                        log_write(LogLevel::Info, "pose_hooks: slot 0 bone count %d -> %d (%s)",
                                  sl.dbg_bc, bc_now, cur->spec.id.c_str());
                    sl.dbg_bc = bc_now;
                }
            }

            const bool dormant = (cur->state == nullptr);
            if (st != cur->state) {
                const double dorm_max = (i == 0) ? kDormantPlayerMax : kDormantNpcMax;
                if (!st) {
                    if (!dormant) {
                        auto* nb = new Active();
                        nb->clip_ref = cur->clip_ref;
                        nb->clip = cur->clip;
                        nb->clip_path = cur->clip_path;
                        nb->spec = cur->spec;
                        nb->use_move_clip = cur->use_move_clip;
                        nb->handle = cur->handle;
                        nb->ped = ped;
                        nb->state = nullptr;
                        nb->is_player = cur->is_player;
                        nb->is_cutscene_bound = cur->is_cutscene_bound;
                        nb->is_cutscene_fallback = cur->is_cutscene_fallback;
                        nb->dormant_t = wnow;
                        nb->t_start = cur->t_start;
                        nb->t_created = anow;
                        nb->blend_in = 0.08f;
                        nb->rate.store(cur->rate.load(std::memory_order_relaxed), std::memory_order_relaxed);
                        nb->airborne.store(cur->airborne.load(std::memory_order_relaxed), std::memory_order_relaxed);
                        nb->rate_driven = cur->rate_driven;
                        impl_->retire_slot_locked(sl);
                        sl.cur.store(nb, std::memory_order_release);
                        if (i == 0)
                            log_write(LogLevel::Info, "pose_hooks: slot 0 entered brief dormant grace");
                    } else if ((wnow - cur->dormant_t) >= dorm_max) {
                        impl_->retire_slot_locked(sl);
                        if (i == 0)
                            log_write(LogLevel::Warn, "pose_hooks: slot 0 skeleton missing for %.1fs, retiring", dorm_max);
                    }
                    continue;
                }
                // New live skeleton pointer on the same ped -> rebind immediately in-sync!
                if (!impl_->rebind_or_rearm_slot_locked(i, sl, cur, ped, st, "skeleton rebound")) {
                    impl_->retire_slot_locked(sl);
                }
                continue;
            }

            if (dormant) {
                const double dorm_max = (i == 0) ? kDormantPlayerMax : kDormantNpcMax;
                if ((wnow - cur->dormant_t) >= dorm_max)
                    impl_->retire_slot_locked(sl);
                continue;
            }

            // Same state pointer: verify prefix groups haven't changed and recover from failed prep/bail
            bool need_rearm = (prep_val < 0);
            if (!need_rearm && prep_val == 1) {
                std::unique_lock<std::mutex> plk(cur->mtx, std::try_to_lock);
                if (plk.owns_lock()) {
                    if (!fg_check_prefix(static_cast<const uint8_t*>(st), cur->prefix_grps, cur->prefix_cnt,
                                         cur->used_max_bone + 1, nullptr)) {
                        need_rearm = true;
                    }
                }
            }
            if (!need_rearm && i == 0 && cur->bail.load(std::memory_order_relaxed) != 0)
                need_rearm = true;

            if (need_rearm && (wnow - sl.rearm_t) > 0.25) {
                sl.rearm_t = wnow;
                impl_->rebind_or_rearm_slot_locked(i, sl, cur, ped, st, "prefix/prep re-armed");
            }
        } else if (cur->is_cutscene_bound && cur->state != nullptr) {
            // Pure state*-bound cutscene actor (no CPed*): retire once no longer evaluated so we never touch freed memory
            if (!impl_->state_recently_observed(cur->state, 0.60)) {
                impl_->retire_slot_locked(sl);
                continue;
            }
            bool need_rearm = (prep_val < 0);
            if (!need_rearm && prep_val == 1) {
                std::unique_lock<std::mutex> plk(cur->mtx, std::try_to_lock);
                if (plk.owns_lock()) {
                    if (!fg_check_prefix(static_cast<const uint8_t*>(cur->state), cur->prefix_grps, cur->prefix_cnt,
                                         cur->used_max_bone + 1, nullptr)) {
                        need_rearm = true;
                    }
                }
            }
            if (need_rearm && (wnow - sl.rearm_t) > 0.25) {
                sl.rearm_t = wnow;
                impl_->rebind_or_rearm_slot_locked(i, sl, cur, nullptr, cur->state, "cutscene state re-armed");
            }
        }
    }

    if (impl_->cutscene.enabled)
        impl_->recruit_cutscene_actors_locked();

    int new_hi = 0;
    for (int i = 0; i < kSlots; ++i) {
        if (impl_->slots[i].cur.load(std::memory_order_relaxed))
            new_hi = i + 1;
    }
    impl_->slot_hi.store(new_hi, std::memory_order_release);

    // Free retired Active objects once no pose thread can reference them
    for (size_t i = 0; i < impl_->retired.size();) {
        Active* a = impl_->retired[i];
        if ((wnow - a->retired_at) > kFreeAfter && a->in_use.load(std::memory_order_acquire) == 0) {
            delete a;
            impl_->retired[i] = impl_->retired.back();
            impl_->retired.pop_back();
        } else {
            ++i;
        }
    }
}

} // namespace vidance
