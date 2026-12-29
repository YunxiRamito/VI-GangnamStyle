#pragma once

#include <windows.h>

#include <atomic>
#include <csetjmp>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace vidance {

inline bool is_valid_ptr(const void* p) noexcept {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    return a >= 0x10000u && a < 0x00007FFFFFFFFFFFull;
}

inline bool is_valid_frame_ptr(const void* p) noexcept {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    return a >= 0x10000u && a < 0x00007FFFFFFFFFFFull && (a & 0xFu) == 0;
}

namespace detail {

inline thread_local bool t_guard_active = false;
inline thread_local jmp_buf* t_guard_jmp = nullptr;
inline std::atomic<void*> g_veh_handle{nullptr};
inline std::atomic<int> g_veh_refs{0};

inline LONG CALLBACK fault_guard_veh(PEXCEPTION_POINTERS info) noexcept {
    if (!info || !info->ExceptionRecord || !info->ContextRecord)
        return EXCEPTION_CONTINUE_SEARCH;
    if (!t_guard_active || !t_guard_jmp)
        return EXCEPTION_CONTINUE_SEARCH;
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_IN_PAGE_ERROR)
        return EXCEPTION_CONTINUE_SEARCH;

    t_guard_active = false;
#if defined(_WIN64)
    // Restore the exact CPU context captured by setjmp directly into ContextRecord and
    // return EXCEPTION_CONTINUE_EXECUTION so NtContinue resumes cleanly at setjmp() == 1
    // without invoking RtlUnwindEx from inside the VEH frame.
    const auto* jb = reinterpret_cast<const _JUMP_BUFFER*>(t_guard_jmp);
    CONTEXT* ctx = info->ContextRecord;
    ctx->Rbx = jb->Rbx;
    ctx->Rsp = jb->Rsp;
    ctx->Rbp = jb->Rbp;
    ctx->Rsi = jb->Rsi;
    ctx->Rdi = jb->Rdi;
    ctx->R12 = jb->R12;
    ctx->R13 = jb->R13;
    ctx->R14 = jb->R14;
    ctx->R15 = jb->R15;
    ctx->Rip = jb->Rip;
    ctx->MxCsr = jb->MxCsr;
    ctx->Rax = 1;
    std::memcpy(&ctx->Xmm6, &jb->Xmm6, 16u * 10u);
    return EXCEPTION_CONTINUE_EXECUTION;
#else
    std::longjmp(*t_guard_jmp, 1);
    return EXCEPTION_CONTINUE_SEARCH;
#endif
}

#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
inline bool guarded_invoke_impl(void (*fn)(void*) noexcept, void* arg) noexcept {
    jmp_buf local_buf{};
    jmp_buf* volatile prev_jmp = t_guard_jmp;
    const volatile bool prev_active = t_guard_active;

    t_guard_jmp = &local_buf;
    if (setjmp(local_buf) == 0) {
        t_guard_active = true;
        fn(arg);
        t_guard_active = prev_active;
        t_guard_jmp = prev_jmp;
        return true;
    }

    t_guard_active = prev_active;
    t_guard_jmp = prev_jmp;
    return false;
}

} // namespace detail

inline void fault_guard_install() noexcept {
    if (detail::g_veh_refs.fetch_add(1, std::memory_order_acq_rel) == 0) {
        void* h = AddVectoredExceptionHandler(1, &detail::fault_guard_veh);
        detail::g_veh_handle.store(h, std::memory_order_release);
    }
}

inline void fault_guard_uninstall() noexcept {
    const int prev = detail::g_veh_refs.fetch_sub(1, std::memory_order_acq_rel);
    if (prev == 1) {
        void* h = detail::g_veh_handle.exchange(nullptr, std::memory_order_acq_rel);
        if (h)
            RemoveVectoredExceptionHandler(h);
    } else if (prev <= 0) {
        detail::g_veh_refs.store(0, std::memory_order_release);
    }
}

// Executes a POD-only body (no C++ objects with destructors inside!) under VEH fault protection.
// Returns true if fn() completed without an access violation or in-page error; false on fault.
template <typename Fn>
inline bool guarded_exec(Fn&& fn) noexcept {
    if (detail::g_veh_handle.load(std::memory_order_acquire) == nullptr)
        fault_guard_install();

    auto thunk = [](void* p) noexcept {
        (*static_cast<Fn*>(p))();
    };
    return detail::guarded_invoke_impl(thunk, &fn);
}

template <typename T>
inline bool safe_read(uintptr_t addr, T& out) noexcept {
    if (addr < 0x10000u || addr >= 0x00007FFFFFFFFFFFull)
        return false;
    T tmp{};
    const bool ok = guarded_exec([&]() noexcept {
        std::memcpy(&tmp, reinterpret_cast<const void*>(addr), sizeof(T));
    });
    if (ok)
        out = tmp;
    return ok;
}

inline bool safe_read_bytes(uintptr_t addr, void* dst, size_t n) noexcept {
    if (!dst || n == 0 || addr < 0x10000u || addr >= 0x00007FFFFFFFFFFFull)
        return false;
    return guarded_exec([&]() noexcept {
        std::memcpy(dst, reinterpret_cast<const void*>(addr), n);
    });
}

} // namespace vidance
