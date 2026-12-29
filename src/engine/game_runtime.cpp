// Standalone GTA VI 1.0.2.1 runtime bridge (zero VISE / zero ViceHook).
// Offsets and calling conventions adapted with attribution from:
//   - skicarver522/VI-Emotes (MIT)
//   - letilav0/VISE (MIT)
//   - 0x000NULL/vicehook (MIT)

#include "engine/game_runtime.hpp"
#include "common/fault_guard.hpp"
#include "common/game_locator.hpp"
#include "common/log.hpp"

#include "MinHook.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace vidance {

namespace {

struct GameFnSig {
    uint64_t rva;
    uint8_t start[10];
};

// Verified GTA VI 1.0.2.1 RVAs & prologue signatures (from VI-Emotes pose_engine.cpp, MIT)
constexpr GameFnSig kHandleToEntitySig{0x0526E340u, {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x86, 0x8F, 0x1C, 0xFB}};
constexpr GameFnSig kEntityToHandleSig{0x01FBBAC0u, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0xC5, 0xF8, 0x57}};
constexpr GameFnSig kPedSkeletonSig{0x04E258A0u, {0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCE, 0xE8, 0x43}};
constexpr GameFnSig kBoneIndexSig{0x04BEA240u, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x85, 0xC9, 0x74}};
constexpr GameFnSig kParentOfSig{0x04DA5A50u, {0x4C, 0x8B, 0x41, 0x18, 0x8B, 0x81, 0xD0, 0x01, 0x00, 0x00}};
constexpr GameFnSig kEnqueuePoseSig{0x048AA630u, {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x20}};
constexpr GameFnSig kGetClosestPedSig{0x04BEB910u, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57}};
constexpr GameFnSig kQueryPedGridSig{0x04F8D270u, {0x48, 0x83, 0xEC, 0x58, 0xC4, 0xE2, 0x79, 0x18, 0xC2, 0x4C}};
constexpr GameFnSig kGetNearbyPedsSig{0x04BEAD50u, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57}};

constexpr uint64_t kPedSpatialGridPtrRva = 0x0AB72E08u;
constexpr uint64_t kEntityPoolsRva = 0x0ABBE7C0u;
constexpr uint64_t kPedPoolPtrRva = 0x0ABB6918u; // VISE entity_pools.hpp (stride 0x100, [ent+0x30] == 3)

// Pause flags (GTA VI 1.0.2.1)
constexpr uint64_t kPauseTimerFlagRva = 0x07446278u;
constexpr uint64_t kPauseUserFlagRva = 0x0ABBE2E0u;
constexpr uint64_t kPauseSysFlagRva = 0x0ABBE2E1u;
constexpr uint64_t kAudioEnginePtrRva = 0x074F8AB8u;
constexpr GameFnSig kPauseTimerFnSig{0x04F7B6A0u, {0x80, 0x3D, 0xD1, 0xAB, 0x4C, 0x02, 0x00, 0x0F, 0x95, 0xC0}};
constexpr GameFnSig kPauseUserFnSig{0x0523C900u, {0x8A, 0x05, 0xDA, 0x19, 0x98, 0x05, 0xC3, 0xCC, 0xCC, 0xCC}};
constexpr GameFnSig kPauseSysFnSig{0x0523C910u, {0x0F, 0xB6, 0x05, 0xCA, 0x19, 0x98, 0x05, 0xC3, 0xCC, 0xCC}};
constexpr GameFnSig kAudioEngineFnSig{0x052459F0u, {0x48, 0x8B, 0x05, 0xC1, 0x30, 0x2B, 0x02, 0xC3, 0xCC, 0xCC}};

// Verified 1.0.2.1 Native Handler RVAs (from VISE profiles/natives.1.0.2.1.json, MIT)
constexpr uint64_t kPlayerPedIdNativeRva = 0x04504480u;
constexpr uint64_t kIsCutscenePlayingNativeRva = 0x04BF56C0u;
constexpr uint64_t kIsPedDeadOrDyingNativeRva = 0x04BD0030u;
constexpr uint64_t kIsPedInAnyVehicleNativeRva = 0x04BF5E90u;
constexpr uint64_t kIsPedRagdollNativeRva = 0x04BD1410u;
constexpr uint64_t kIsEntityInAirNativeRva = 0x03C0DED0u;
constexpr uint64_t kIsPedJumpingNativeRva = 0x04BD0EA0u;
constexpr uint64_t kSetPedMaxMoveBlendRatioNativeRva = 0x04BD9930u;

using HandleToEntityFn = void* (*)(const void* handle16);
using EntityToHandleFn = void (*)(void* entity, void* out_handle16, int type);
using PedSkeletonFn = void* (*)(void* ped);
using BoneIndexFn = int (*)(void* ped, uint32_t tag);
using ParentOfFn = int (*)(void* state, int bone);
using QueryPedGridFn = int (*)(void* grid, const float* center_vec4, float radius, void* out_entries, int max_results,
                               uint8_t flag);
using NativeHandlerFn = void (*)(NativeContext* ctx);

struct alignas(16) GridHit {
    const uint8_t* node;
    float dist_sq;
    uint32_t pad;
};
static_assert(sizeof(GridHit) == 16, "GridHit must be 16 bytes");

bool check_sig(uintptr_t base, const GameFnSig& sig, const char* name) {
    if (!verify_signature(base, sig.rva, sig.start, sizeof(sig.start))) {
        log_write(LogLevel::Warn, "game_runtime: %s signature mismatch at +0x%llX",
                  name, static_cast<unsigned long long>(sig.rva));
        return false;
    }
    return true;
}

bool is_executable_code(uintptr_t addr) noexcept {
    if (addr < 0x10000u)
        return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)))
        return false;
    const DWORD exec_mask = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & exec_mask) == 0 || (mbi.Protect & PAGE_GUARD) != 0)
        return false;
    uint8_t b[8]{};
    if (!safe_read_bytes(addr, b, sizeof(b)))
        return false;
    // Reject all-zero or all-0xCC padding
    bool all_zero = true, all_cc = true;
    for (uint8_t x : b) {
        if (x != 0x00) all_zero = false;
        if (x != 0xCC) all_cc = false;
    }
    return !all_zero && !all_cc;
}

bool invoke_native_bool_0(NativeHandlerFn fn, bool& out_val) noexcept {
    if (!fn)
        return false;
    uint64_t args[4]{};
    uint64_t ret[4]{};
    NativeContext ctx{args, ret, 0, 4};
    if (!guarded_exec([&]() noexcept { fn(&ctx); }))
        return false;
    out_val = (ret[0] & 0xFFu) != 0;
    return true;
}

bool invoke_native_bool_handle(NativeHandlerFn fn, const Handle16& h, int extra_zeros, bool& out_val) noexcept {
    if (!fn || !h.valid())
        return false;
    uint64_t args[8]{};
    uint64_t ret[4]{};
    args[0] = h.a;
    args[1] = h.b;
    const int32_t argc = 2 + extra_zeros;
    NativeContext ctx{args, ret, argc, 4};
    if (!guarded_exec([&]() noexcept { fn(&ctx); }))
        return false;
    out_val = (ret[0] & 0xFFu) != 0;
    return true;
}

void invoke_native_handle_f32(NativeHandlerFn fn, const Handle16& h, float v) noexcept {
    if (!fn || !h.valid())
        return;
    uint64_t args[4]{};
    uint64_t ret[4]{};
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    args[0] = h.a;
    args[1] = h.b;
    args[2] = bits;
    NativeContext ctx{args, ret, 3, 4};
    guarded_exec([&]() noexcept { fn(&ctx); });
}

} // namespace

struct GameRuntime::Impl {
    uintptr_t base = 0;
    bool ready = false;
    bool has_enqueue_pose = false;
    bool ped_grid_ready = false;
    bool entity_pools_ready = false;
    bool pause_flags_ready = false;
    bool audio_pause_ready = false;

    HandleToEntityFn handle_to_entity = nullptr;
    EntityToHandleFn entity_to_handle = nullptr;
    PedSkeletonFn ped_skeleton = nullptr;
    BoneIndexFn bone_index = nullptr;
    ParentOfFn parent_of = nullptr;
    QueryPedGridFn query_ped_grid = nullptr;

    NativeHandlerFn orig_player_ped_id = nullptr;
    void* hook_player_ped_id_target = nullptr;
    NativeHandlerFn fn_is_cutscene_playing = nullptr;
    NativeHandlerFn fn_is_ped_dead_or_dying = nullptr;
    NativeHandlerFn fn_is_ped_in_any_vehicle = nullptr;
    NativeHandlerFn fn_is_ped_ragdoll = nullptr;
    NativeHandlerFn fn_is_entity_in_air = nullptr;
    NativeHandlerFn fn_is_ped_jumping = nullptr;
    NativeHandlerFn fn_set_ped_max_move_blend = nullptr;

    std::atomic<bool> walk_override_on{false};
    std::atomic<float> walk_override_ratio{1.0f};
    std::atomic<bool> in_cutscene_atomic{false};

    mutable std::mutex snap_mtx;
    PlayerSnapshot snap{};

    std::atomic_flag tick_busy = ATOMIC_FLAG_INIT;
    std::atomic<double> last_hook_sample_s{0.0};

    static inline std::atomic<GameRuntime*> active_runtime{nullptr};
    static inline std::atomic<Impl*> active_impl{nullptr};
    static void on_player_ped_id_detour(NativeContext* ctx);
};

void GameRuntime::Impl::on_player_ped_id_detour(NativeContext* ctx) {
    GameRuntime::Impl* im = active_impl.load(std::memory_order_acquire);
    GameRuntime* rt = active_runtime.load(std::memory_order_acquire);
    if (!im || !im->orig_player_ped_id)
        return;

    im->orig_player_ped_id(ctx);

    if (!im->ready || !rt || !is_valid_ptr(ctx) || !is_valid_ptr(ctx->ret))
        return;

    const double now = GameRuntime::wall_now_s();
    const double last = im->last_hook_sample_s.load(std::memory_order_relaxed);
    if ((now - last) < 0.015)
        return;
    if (im->tick_busy.test_and_set(std::memory_order_acq_rel))
        return;

    im->last_hook_sample_s.store(now, std::memory_order_relaxed);

    Handle16 h{};
    guarded_exec([&]() noexcept {
        h.a = ctx->ret[0];
        h.b = ctx->ret[1];
    });

    bool in_cutscene = false;
    if (im->fn_is_cutscene_playing) {
        bool cs = false;
        if (invoke_native_bool_0(im->fn_is_cutscene_playing, cs))
            in_cutscene = cs;
    }
    im->in_cutscene_atomic.store(in_cutscene, std::memory_order_release);

    void* ped = h.valid() ? rt->handle_to_entity(h) : nullptr;
    void* skel = ped ? rt->ped_skeleton_of(ped) : nullptr;
    float px = 0.0f, py = 0.0f, pz = 0.0f;
    const bool has_pos = ped && rt->read_entity_pos(ped, px, py, pz);
    const uint32_t mhash = ped ? rt->read_entity_model_hash(ped) : 0u;

    bool is_dead = false;
    bool in_veh = false;
    bool is_rag = false;
    bool in_air = false;
    bool is_jump = false;
    if (!in_cutscene && h.valid()) {
        if (im->fn_is_ped_dead_or_dying)
            invoke_native_bool_handle(im->fn_is_ped_dead_or_dying, h, 1, is_dead);
        if (im->fn_is_ped_in_any_vehicle)
            invoke_native_bool_handle(im->fn_is_ped_in_any_vehicle, h, 3, in_veh);
        if (im->fn_is_ped_ragdoll)
            invoke_native_bool_handle(im->fn_is_ped_ragdoll, h, 0, is_rag);
        if (im->fn_is_entity_in_air)
            invoke_native_bool_handle(im->fn_is_entity_in_air, h, 0, in_air);
        if (im->fn_is_ped_jumping)
            invoke_native_bool_handle(im->fn_is_ped_jumping, h, 0, is_jump);

        if (im->walk_override_on.load(std::memory_order_acquire) && im->fn_set_ped_max_move_blend) {
            const float ratio = im->walk_override_ratio.load(std::memory_order_relaxed);
            invoke_native_handle_f32(im->fn_set_ped_max_move_blend, h, ratio);
        }
    }

    {
        std::lock_guard<std::mutex> lk(im->snap_mtx);
        if (h.valid())
            im->snap.handle = h;
        im->snap.ped = ped;
        im->snap.pose_state = skel;
        if (has_pos) {
            im->snap.x = px;
            im->snap.y = py;
            im->snap.z = pz;
        }
        if (mhash != 0u)
            im->snap.model_hash = mhash;
        im->snap.in_cutscene = in_cutscene;
        im->snap.is_dead = is_dead;
        im->snap.in_vehicle = in_veh;
        im->snap.is_ragdoll = is_rag;
        im->snap.is_in_air = in_air;
        im->snap.is_jumping = is_jump;
        im->snap.valid = (ped != nullptr);
        im->snap.last_script_tick_s = now;
    }

    im->tick_busy.clear(std::memory_order_release);
}

double GameRuntime::wall_now_s() noexcept {
    static const double inv_freq = []() noexcept {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? (1.0 / static_cast<double>(f.QuadPart)) : 0.0;
    }();
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * inv_freq;
}

GameRuntime::GameRuntime() : impl_(new Impl()) {}
GameRuntime::~GameRuntime() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool GameRuntime::init(uintptr_t game_base) {
    if (!impl_ || !game_base)
        return false;
    fault_guard_install();

    impl_->base = game_base;

    if (!check_sig(game_base, kHandleToEntitySig, "handle_to_entity") ||
        !check_sig(game_base, kPedSkeletonSig, "ped_skeleton") ||
        !check_sig(game_base, kBoneIndexSig, "bone_index") ||
        !check_sig(game_base, kParentOfSig, "parent_of")) {
        log_write(LogLevel::Error, "game_runtime: required 1.0.2.1 core signatures missing");
        return false;
    }

    impl_->handle_to_entity = reinterpret_cast<HandleToEntityFn>(game_base + kHandleToEntitySig.rva);
    impl_->ped_skeleton = reinterpret_cast<PedSkeletonFn>(game_base + kPedSkeletonSig.rva);
    impl_->bone_index = reinterpret_cast<BoneIndexFn>(game_base + kBoneIndexSig.rva);
    impl_->parent_of = reinterpret_cast<ParentOfFn>(game_base + kParentOfSig.rva);

    if (check_sig(game_base, kEntityToHandleSig, "entity_to_handle"))
        impl_->entity_to_handle = reinterpret_cast<EntityToHandleFn>(game_base + kEntityToHandleSig.rva);

    impl_->has_enqueue_pose = check_sig(game_base, kEnqueuePoseSig, "enqueue_pose");

    if (check_sig(game_base, kGetClosestPedSig, "get_closest_ped") &&
        check_sig(game_base, kQueryPedGridSig, "query_ped_grid")) {
        impl_->query_ped_grid = reinterpret_cast<QueryPedGridFn>(game_base + kQueryPedGridSig.rva);
        impl_->ped_grid_ready = true;
    }
    if (check_sig(game_base, kGetNearbyPedsSig, "get_nearby_peds"))
        impl_->entity_pools_ready = true;

    if (check_sig(game_base, kPauseTimerFnSig, "pause_timer") &&
        check_sig(game_base, kPauseUserFnSig, "pause_user") &&
        check_sig(game_base, kPauseSysFnSig, "pause_sys")) {
        impl_->pause_flags_ready = true;
    }
    if (check_sig(game_base, kAudioEngineFnSig, "audio_engine"))
        impl_->audio_pause_ready = true;

    // Resolve optional native handlers (verified executable before use)
    auto bind_native = [&](uint64_t rva, const char* name) -> NativeHandlerFn {
        const uintptr_t addr = game_base + static_cast<uintptr_t>(rva);
        if (is_executable_code(addr))
            return reinterpret_cast<NativeHandlerFn>(addr);
        log_write(LogLevel::Warn, "game_runtime: native %s at +0x%llX not executable",
                  name, static_cast<unsigned long long>(rva));
        return nullptr;
    };

    impl_->fn_is_cutscene_playing = bind_native(kIsCutscenePlayingNativeRva, "ANIMSCENE::_IS_CUTSCENE_PLAYING");
    impl_->fn_is_ped_dead_or_dying = bind_native(kIsPedDeadOrDyingNativeRva, "PED::IS_PED_DEAD_OR_DYING");
    impl_->fn_is_ped_in_any_vehicle = bind_native(kIsPedInAnyVehicleNativeRva, "PED::IS_PED_IN_ANY_VEHICLE");
    impl_->fn_is_ped_ragdoll = bind_native(kIsPedRagdollNativeRva, "PED::IS_PED_RAGDOLL");
    impl_->fn_is_entity_in_air = bind_native(kIsEntityInAirNativeRva, "ENTITY::IS_ENTITY_IN_AIR");
    impl_->fn_is_ped_jumping = bind_native(kIsPedJumpingNativeRva, "PED::IS_PED_JUMPING");
    impl_->fn_set_ped_max_move_blend = bind_native(kSetPedMaxMoveBlendRatioNativeRva, "PED::SET_PED_MAX_MOVE_BLEND_RATIO");

    // Hook PLAYER_PED_ID via MinHook to capture live player handle & script-thread cutscene/state
    const MH_STATUS mh_st = MH_Initialize();
    if (mh_st != MH_OK && mh_st != MH_ERROR_ALREADY_INITIALIZED) {
        log_write(LogLevel::Error, "game_runtime: MH_Initialize failed (%d)", static_cast<int>(mh_st));
        return false;
    }

    Impl::active_runtime.store(this, std::memory_order_release);
    Impl::active_impl.store(impl_, std::memory_order_release);
    const uintptr_t ppid_addr = game_base + static_cast<uintptr_t>(kPlayerPedIdNativeRva);
    if (is_executable_code(ppid_addr)) {
        void* target = reinterpret_cast<void*>(ppid_addr);
        if (MH_CreateHook(target, reinterpret_cast<void*>(&Impl::on_player_ped_id_detour),
                          reinterpret_cast<void**>(&impl_->orig_player_ped_id)) == MH_OK &&
            MH_EnableHook(target) == MH_OK) {
            impl_->hook_player_ped_id_target = target;
            log_write(LogLevel::Info, "game_runtime: hooked PLAYER_PED_ID at +0x%llX",
                      static_cast<unsigned long long>(kPlayerPedIdNativeRva));
        } else {
            log_write(LogLevel::Warn, "game_runtime: could not hook PLAYER_PED_ID (running in memory-only fallback)");
        }
    }

    impl_->ready = true;
    log_write(LogLevel::Info, "game_runtime: initialized (grid=%d pools=%d pause=%d audio_pause=%d cutscene_native=%d)",
              impl_->ped_grid_ready ? 1 : 0, impl_->entity_pools_ready ? 1 : 0,
              impl_->pause_flags_ready ? 1 : 0, impl_->audio_pause_ready ? 1 : 0,
              impl_->fn_is_cutscene_playing ? 1 : 0);
    return true;
}

void GameRuntime::shutdown() {
    if (!impl_)
        return;
    impl_->ready = false;
    if (impl_->hook_player_ped_id_target) {
        MH_DisableHook(impl_->hook_player_ped_id_target);
        MH_RemoveHook(impl_->hook_player_ped_id_target);
        impl_->hook_player_ped_id_target = nullptr;
    }
    if (Impl::active_runtime.load(std::memory_order_acquire) == this) {
        Impl::active_runtime.store(nullptr, std::memory_order_release);
        Impl::active_impl.store(nullptr, std::memory_order_release);
    }
    impl_->orig_player_ped_id = nullptr;
}

bool GameRuntime::ready() const noexcept { return impl_ && impl_->ready; }
uintptr_t GameRuntime::game_base() const noexcept { return impl_ ? impl_->base : 0; }
bool GameRuntime::has_enqueue_pose() const noexcept { return impl_ && impl_->has_enqueue_pose; }

void GameRuntime::set_walk_speed_override(bool enabled, float max_ratio) {
    if (!impl_)
        return;
    impl_->walk_override_ratio.store(std::fmax(0.2f, std::fmin(3.0f, max_ratio)), std::memory_order_relaxed);
    impl_->walk_override_on.store(enabled, std::memory_order_release);
}

PlayerSnapshot GameRuntime::snapshot() const {
    PlayerSnapshot out{};
    if (!impl_)
        return out;
    {
        std::lock_guard<std::mutex> lk(impl_->snap_mtx);
        out = impl_->snap;
    }
    // Pure-memory fallback refresh if PLAYER_PED_ID isn't ticking recently (e.g., during some cutscenes)
    const double now = wall_now_s();
    if (out.handle.valid() && (now - out.last_script_tick_s) > 0.25) {
        void* ped = handle_to_entity(out.handle);
        if (is_valid_ptr(ped)) {
            out.ped = ped;
            out.pose_state = ped_skeleton_of(ped);
            read_entity_pos(ped, out.x, out.y, out.z);
            const uint32_t mh = read_entity_model_hash(ped);
            if (mh != 0)
                out.model_hash = mh;
            out.valid = true;
        }
    }
    return out;
}

bool GameRuntime::is_in_cutscene() const {
    if (!impl_)
        return false;
    return impl_->in_cutscene_atomic.load(std::memory_order_acquire);
}

bool GameRuntime::is_game_paused() const {
    if (!impl_ || !impl_->base)
        return false;
    if (!impl_->pause_flags_ready && !impl_->audio_pause_ready)
        return false;

    uint32_t bits = 0;
    const uintptr_t base = impl_->base;
    const bool timer_ok = impl_->pause_flags_ready;
    const bool aud_ok = impl_->audio_pause_ready;
    guarded_exec([&]() noexcept {
        if (timer_ok) {
            if (*reinterpret_cast<const volatile uint8_t*>(base + kPauseTimerFlagRva) != 0)
                bits |= 0x1u;
            if (*reinterpret_cast<const volatile uint8_t*>(base + kPauseUserFlagRva) != 0)
                bits |= 0x2u;
            if (*reinterpret_cast<const volatile uint8_t*>(base + kPauseSysFlagRva) != 0)
                bits |= 0x4u;
        }
        if (aud_ok) {
            const uintptr_t aud = *reinterpret_cast<const volatile uintptr_t*>(base + kAudioEnginePtrRva);
            if (aud >= 0x10000u && aud < 0x00007FFFFFFFFFFFull) {
                const uint8_t active = *reinterpret_cast<const volatile uint8_t*>(aud + 0x08u);
                if (active == 1u) {
                    const uint32_t mask = *reinterpret_cast<const volatile uint32_t*>(aud + 0x0Cu);
                    if ((mask & 0x0Cu) != 0)
                        bits |= ((mask & 0xFFu) << 8);
                }
            }
        }
    });
    return bits != 0;
}

void* GameRuntime::handle_to_entity(const Handle16& h) const {
    if (!impl_ || !impl_->handle_to_entity || !h.valid())
        return nullptr;
    uint8_t raw[16]{};
    std::memcpy(raw, &h.a, 8);
    std::memcpy(raw + 8, &h.b, 8);
    void* res = nullptr;
    auto fn = impl_->handle_to_entity;
    if (!guarded_exec([&]() noexcept { res = fn(raw); }))
        return nullptr;
    return is_valid_ptr(res) ? res : nullptr;
}

bool GameRuntime::entity_to_handle(void* ped, Handle16& out) const {
    out = Handle16{};
    if (!impl_ || !impl_->entity_to_handle || !is_valid_ptr(ped))
        return false;
    uint8_t raw[16]{};
    auto fn = impl_->entity_to_handle;
    if (!guarded_exec([&]() noexcept { fn(ped, raw, 2); }))
        return false;
    std::memcpy(&out.a, raw, 8);
    std::memcpy(&out.b, raw + 8, 8);
    return out.valid();
}

void* GameRuntime::ped_skeleton_of(void* ped) const {
    if (!impl_ || !impl_->ped_skeleton || !is_valid_ptr(ped))
        return nullptr;
    void* res = nullptr;
    auto fn = impl_->ped_skeleton;
    if (!guarded_exec([&]() noexcept { res = fn(ped); }))
        return nullptr;
    return is_valid_ptr(res) ? res : nullptr;
}

int GameRuntime::bone_index_of(void* ped, uint32_t tag) const {
    if (!impl_ || !impl_->bone_index || !is_valid_ptr(ped))
        return -1;
    int res = -1;
    auto fn = impl_->bone_index;
    if (!guarded_exec([&]() noexcept { res = fn(ped, tag); }))
        return -1;
    return res;
}

int GameRuntime::parent_of(void* state, int bone) const {
    if (!impl_ || !impl_->parent_of || !is_valid_ptr(state) || bone < 0)
        return -1;
    int res = -1;
    auto fn = impl_->parent_of;
    if (!guarded_exec([&]() noexcept { res = fn(state, bone); }))
        return -1;
    return res;
}

bool GameRuntime::read_entity_pos(void* entity, float& x, float& y, float& z) const {
    if (!is_valid_ptr(entity))
        return false;
    // Verified 1.0.2.1 packed world position (from VISE entity_pools.hpp):
    // +0x70: local float3 (x, y, z)
    // +0x7C: uint32_t sector (low int16 = sector_x, high int16 = sector_y; world = local + 32.0f * sector)
    const uintptr_t addr = reinterpret_cast<uintptr_t>(entity);
    float local[3]{};
    uint32_t sector = 0;
    if (!safe_read_bytes(addr + 0x70u, local, sizeof(local)))
        return false;
    if (!safe_read(addr + 0x7Cu, sector))
        return false;
    const int16_t sx = static_cast<int16_t>(sector & 0xFFFFu);
    const int16_t sy = static_cast<int16_t>((sector >> 16) & 0xFFFFu);
    const float wx = local[0] + 32.0f * static_cast<float>(sx);
    const float wy = local[1] + 32.0f * static_cast<float>(sy);
    const float wz = local[2];
    if (!std::isfinite(wx) || !std::isfinite(wy) || !std::isfinite(wz))
        return false;
    x = wx;
    y = wy;
    z = wz;
    return true;
}

uint32_t GameRuntime::read_entity_model_hash(void* entity) const {
    if (!is_valid_ptr(entity))
        return 0;
    const uintptr_t addr = reinterpret_cast<uintptr_t>(entity);
    uintptr_t archetype = 0;
    if (!safe_read(addr + 0x20u, archetype) || !is_valid_ptr(reinterpret_cast<void*>(archetype)))
        return 0;
    uint32_t model_hash = 0;
    if (!safe_read(archetype + 0x60u, model_hash))
        return 0;
    return model_hash;
}

void GameRuntime::scan_nearby_peds(void* player_ped, float cx, float cy, float cz, float radius, int max_count,
                                   std::vector<void*>& out_peds) const {
    out_peds.clear();
    if (!impl_ || !impl_->base || max_count <= 0 || radius <= 0.0f)
        return;

    struct Cand {
        void* ped = nullptr;
        float d2 = 0.0f;
    };
    std::vector<Cand> cands;
    cands.reserve(256);
    const float r2 = radius * radius;
    const uintptr_t base = impl_->base;

    // Source 1: Official GTA VI spatial ped grid (closest & fastest)
    if (impl_->ped_grid_ready && impl_->query_ped_grid) {
        std::vector<void*> gpeds(512, nullptr);
        std::vector<float> gd2(512, 0.0f);
        int count = 0;
        auto qfn = impl_->query_ped_grid;
        guarded_exec([&]() noexcept {
            void* grid = *reinterpret_cast<void* const*>(base + kPedSpatialGridPtrRva);
            if (!is_valid_ptr(grid))
                return;
            alignas(16) float center[4] = {cx, cy, cz, 0.0f};
            alignas(16) GridHit hits[512]{};
            int n = qfn(grid, center, radius, hits, 512, 0);
            if (n <= 0)
                return;
            if (n > 512)
                n = 512;
            for (int i = 0; i < n; ++i) {
                const uint8_t* node = hits[i].node;
                if (!is_valid_ptr(node))
                    continue;
                const uint64_t raw = *reinterpret_cast<const uint64_t*>(node - 0x20);
                void* ped = reinterpret_cast<void*>(raw & ~0xFull);
                if (!is_valid_ptr(ped))
                    continue;
                gpeds[count] = ped;
                gd2[count] = hits[i].dist_sq;
                ++count;
            }
        });
        for (int i = 0; i < count; ++i) {
            if (gpeds[i] && gpeds[i] != player_ped && gd2[i] <= r2)
                cands.push_back({gpeds[i], gd2[i]});
        }
    }

    // Source 2: Entity pool via g_EntityPools[32] (when player_ped is known)
    if (impl_->entity_pools_ready && is_valid_ptr(player_ped)) {
        std::vector<void*> ppeds(512, nullptr);
        int count = 0;
        guarded_exec([&]() noexcept {
            const uint32_t player_id = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(player_ped) + 0x9C);
            const uint32_t player_slot = player_id & 0x1FFFFu;
            const uint32_t pool_idx = (player_id >> 17) & 0x1Fu;
            const uint8_t* const* pools = reinterpret_cast<const uint8_t* const*>(base + kEntityPoolsRva);
            const uint8_t* pool = pools[pool_idx];
            if (!is_valid_ptr(pool))
                return;
            const uint8_t* storage = *reinterpret_cast<const uint8_t* const*>(pool + 0x00);
            const uint32_t elem_size = *reinterpret_cast<const uint32_t*>(pool + 0x08);
            const uint32_t cap = *reinterpret_cast<const uint32_t*>(pool + 0x0C);
            const uint32_t* flags = *reinterpret_cast<const uint32_t* const*>(pool + 0x28);
            const uint32_t alive_mask = *reinterpret_cast<const uint32_t*>(pool + 0x30);
            if (!is_valid_ptr(storage) || !is_valid_ptr(flags) || elem_size < 0x100u || elem_size > 65536u ||
                cap == 0 || cap > 4096u || player_slot >= cap)
                return;
            if (storage + static_cast<size_t>(player_slot) * elem_size != static_cast<const uint8_t*>(player_ped))
                return;
            for (uint32_t i = 0; i < cap && count < 512; ++i) {
                const uint32_t fl = flags[i];
                if ((fl & alive_mask) != alive_mask)
                    continue;
                const uint8_t* ped = storage + static_cast<size_t>(i) * elem_size;
                const uint32_t eid = *reinterpret_cast<const uint32_t*>(ped + 0x9C);
                if ((eid & 0x1FFFFu) != i || ((eid >> 17) & 0x1Fu) != pool_idx)
                    continue;
                if ((eid >> 22) != ((fl >> 17) & 0x3FFu))
                    continue;
                ppeds[count++] = const_cast<uint8_t*>(ped);
            }
        });
        for (int i = 0; i < count; ++i) {
            void* p = ppeds[i];
            if (!p || p == player_ped)
                continue;
            float px = 0, py = 0, pz = 0;
            if (!read_entity_pos(p, px, py, pz))
                continue;
            const float dx = px - cx, dy = py - cy, dz = pz - cz;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 <= r2)
                cands.push_back({p, d2});
        }
    }

    // Source 3: Direct fwPool fallback via kPedPoolPtrRva (0x0ABB6918, stride 0x100, [ent+0x30] == 3)
    if (cands.empty()) {
        std::vector<void*> fpeds(512, nullptr);
        int count = 0;
        guarded_exec([&]() noexcept {
            const uint8_t* pool = *reinterpret_cast<const uint8_t* const*>(base + kPedPoolPtrRva);
            if (!is_valid_ptr(pool))
                return;
            const uint8_t* storage = *reinterpret_cast<const uint8_t* const*>(pool + 0x00);
            const uint32_t stride = *reinterpret_cast<const uint32_t*>(pool + 0x08);
            const uint32_t cap = *reinterpret_cast<const uint32_t*>(pool + 0x0C);
            const uint32_t* slots = *reinterpret_cast<const uint32_t* const*>(pool + 0x28);
            const uint32_t mask = *reinterpret_cast<const uint32_t*>(pool + 0x30);
            if (!is_valid_ptr(storage) || !is_valid_ptr(slots) || stride < 0x100u || stride > 65536u ||
                cap == 0 || cap > 8192u || mask == 0)
                return;
            for (uint32_t i = 0; i < cap && count < 512; ++i) {
                if ((slots[i] & mask) != mask)
                    continue;
                const uint8_t* ent = storage + static_cast<size_t>(i) * stride;
                if (ent[0x30] != 3u)
                    continue;
                fpeds[count++] = const_cast<uint8_t*>(ent);
            }
        });
        for (int i = 0; i < count; ++i) {
            void* p = fpeds[i];
            if (!p || p == player_ped)
                continue;
            float px = 0, py = 0, pz = 0;
            if (!read_entity_pos(p, px, py, pz))
                continue;
            const float dx = px - cx, dy = py - cy, dz = pz - cz;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 <= r2)
                cands.push_back({p, d2});
        }
    }

    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.d2 < b.d2; });
    out_peds.reserve(static_cast<size_t>(std::min<int>(max_count, static_cast<int>(cands.size()))));
    for (const Cand& c : cands) {
        if (std::find(out_peds.begin(), out_peds.end(), c.ped) != out_peds.end())
            continue;
        out_peds.push_back(c.ped);
        if (static_cast<int>(out_peds.size()) >= max_count)
            break;
    }
}

void GameRuntime::collect_all_peds(void* player_ped, float cx, float cy, float cz,
                                   std::vector<void*>& out_peds) const {
    out_peds.clear();
    if (!impl_ || !impl_->base)
        return;

    const uintptr_t base = impl_->base;
    auto push_unique = [&](void* p) {
        if (!is_valid_ptr(p))
            return;
        if (std::find(out_peds.begin(), out_peds.end(), p) == out_peds.end())
            out_peds.push_back(p);
    };

    if (is_valid_ptr(player_ped))
        push_unique(player_ped);

    // Source 1: Spatial ped grid (wide 120m radius around player/cutscene origin)
    if (impl_->ped_grid_ready && impl_->query_ped_grid) {
        void* gpeds[512]{};
        int count = 0;
        auto qfn = impl_->query_ped_grid;
        guarded_exec([&]() noexcept {
            void* grid = *reinterpret_cast<void* const*>(base + kPedSpatialGridPtrRva);
            if (!is_valid_ptr(grid))
                return;
            alignas(16) float center[4] = {cx, cy, cz, 0.0f};
            alignas(16) GridHit hits[512]{};
            int n = qfn(grid, center, 120.0f, hits, 512, 0);
            if (n <= 0)
                return;
            if (n > 512)
                n = 512;
            for (int i = 0; i < n; ++i) {
                const uint8_t* node = hits[i].node;
                if (!is_valid_ptr(node))
                    continue;
                const uint64_t raw = *reinterpret_cast<const uint64_t*>(node - 0x20);
                void* ped = reinterpret_cast<void*>(raw & ~0xFull);
                if (is_valid_ptr(ped))
                    gpeds[count++] = ped;
            }
        });
        for (int i = 0; i < count; ++i)
            push_unique(gpeds[i]);
    }

    // Source 2: Entity pool via g_EntityPools[32] (same pool as player_ped)
    if (impl_->entity_pools_ready && is_valid_ptr(player_ped)) {
        void* ppeds[1024]{};
        int count = 0;
        guarded_exec([&]() noexcept {
            const uint32_t player_id = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(player_ped) + 0x9C);
            const uint32_t player_slot = player_id & 0x1FFFFu;
            const uint32_t pool_idx = (player_id >> 17) & 0x1Fu;
            const uint8_t* const* pools = reinterpret_cast<const uint8_t* const*>(base + kEntityPoolsRva);
            const uint8_t* pool = pools[pool_idx];
            if (!is_valid_ptr(pool))
                return;
            const uint8_t* storage = *reinterpret_cast<const uint8_t* const*>(pool + 0x00);
            const uint32_t elem_size = *reinterpret_cast<const uint32_t*>(pool + 0x08);
            const uint32_t cap = *reinterpret_cast<const uint32_t*>(pool + 0x0C);
            const uint32_t* flags = *reinterpret_cast<const uint32_t* const*>(pool + 0x28);
            const uint32_t alive_mask = *reinterpret_cast<const uint32_t*>(pool + 0x30);
            if (!is_valid_ptr(storage) || !is_valid_ptr(flags) || elem_size < 0x100u || elem_size > 65536u ||
                cap == 0 || cap > 4096u || player_slot >= cap)
                return;
            if (storage + static_cast<size_t>(player_slot) * elem_size != static_cast<const uint8_t*>(player_ped))
                return;
            for (uint32_t i = 0; i < cap && count < 1024; ++i) {
                const uint32_t fl = flags[i];
                if ((fl & alive_mask) != alive_mask)
                    continue;
                const uint8_t* ped = storage + static_cast<size_t>(i) * elem_size;
                const uint32_t eid = *reinterpret_cast<const uint32_t*>(ped + 0x9C);
                if ((eid & 0x1FFFFu) != i || ((eid >> 17) & 0x1Fu) != pool_idx)
                    continue;
                if ((eid >> 22) != ((fl >> 17) & 0x3FFu))
                    continue;
                ppeds[count++] = const_cast<uint8_t*>(ped);
            }
        });
        for (int i = 0; i < count; ++i)
            push_unique(ppeds[i]);
    }

    // Source 3: Direct fwPool via kPedPoolPtrRva (up to 1024 live peds)
    {
        void* fpeds[1024]{};
        int count = 0;
        guarded_exec([&]() noexcept {
            const uint8_t* pool = *reinterpret_cast<const uint8_t* const*>(base + kPedPoolPtrRva);
            if (!is_valid_ptr(pool))
                return;
            const uint8_t* storage = *reinterpret_cast<const uint8_t* const*>(pool + 0x00);
            const uint32_t stride = *reinterpret_cast<const uint32_t*>(pool + 0x08);
            const uint32_t cap = *reinterpret_cast<const uint32_t*>(pool + 0x0C);
            const uint32_t* slots = *reinterpret_cast<const uint32_t* const*>(pool + 0x28);
            const uint32_t mask = *reinterpret_cast<const uint32_t*>(pool + 0x30);
            if (!is_valid_ptr(storage) || !is_valid_ptr(slots) || stride < 0x100u || stride > 65536u ||
                cap == 0 || cap > 8192u || mask == 0)
                return;
            for (uint32_t i = 0; i < cap && count < 1024; ++i) {
                if ((slots[i] & mask) != mask)
                    continue;
                const uint8_t* ent = storage + static_cast<size_t>(i) * stride;
                if (ent[0x30] != 3u)
                    continue;
                fpeds[count++] = const_cast<uint8_t*>(ent);
            }
        });
        for (int i = 0; i < count; ++i)
            push_unique(fpeds[i]);
    }
}

} // namespace vidance
