#include "common/fault_guard.hpp"
#include "common/game_locator.hpp"
#include "common/log.hpp"
#include "engine/dance_controller.hpp"
#include "engine/game_runtime.hpp"

#include "MinHook.h"

#include <windows.h>

#include <atomic>

namespace {

HMODULE g_self_module = nullptr;
HANDLE g_worker_thread = nullptr;
std::atomic<bool> g_stop_requested{false};

bool detect_conflicting_pose_plugin() {
    return GetModuleHandleW(L"vi-emotes-pose.asi") != nullptr ||
           GetModuleHandleW(L"VIEmotes.asi") != nullptr;
}

DWORD WINAPI worker_thread_proc(LPVOID) {
    vidance::fault_guard_install();

    if (detect_conflicting_pose_plugin()) {
        vidance::log_write(vidance::LogLevel::Warn,
                           "vi_dance_core: detected VI-Emotes pose plugin loaded; yielding to avoid hook conflict");
        vidance::fault_guard_uninstall();
        return 0;
    }

    // Poll port-agnostic game image locator until GTA VI 1.0.2.1 is mapped
    vidance::GameImageInfo img{};
    while (!g_stop_requested.load(std::memory_order_acquire)) {
        if (detect_conflicting_pose_plugin()) {
            vidance::log_write(vidance::LogLevel::Warn,
                               "vi_dance_core: VI-Emotes loaded during startup; yielding cleanly");
            vidance::fault_guard_uninstall();
            return 0;
        }
        img = vidance::locate_game_image();
        if (img.found)
            break;
        Sleep(250);
    }

    if (g_stop_requested.load(std::memory_order_acquire) || !img.found) {
        vidance::fault_guard_uninstall();
        return 0;
    }

    vidance::DanceController controller;
    if (!controller.init(g_self_module, img.base)) {
        vidance::fault_guard_uninstall();
        return 0;
    }

    double last_t = vidance::GameRuntime::wall_now_s();
    while (!g_stop_requested.load(std::memory_order_acquire)) {
        const double now = vidance::GameRuntime::wall_now_s();
        double dt = now - last_t;
        last_t = now;
        if (dt < 0.0)
            dt = 0.0;
        else if (dt > 0.1)
            dt = 0.1;

        controller.tick(dt);
        Sleep(16);
    }

    controller.shutdown();
    MH_Uninitialize();
    vidance::fault_guard_uninstall();
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_self_module = hModule;
        DisableThreadLibraryCalls(hModule);
        g_stop_requested.store(false, std::memory_order_release);
        g_worker_thread = CreateThread(nullptr, 0, &worker_thread_proc, nullptr, 0, nullptr);
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        g_stop_requested.store(true, std::memory_order_release);
        if (g_worker_thread) {
            // Only wait when unloaded via FreeLibrary (lpReserved == nullptr); during process
            // termination waiting inside DllMain would deadlock on the OS loader lock.
            if (lpReserved == nullptr)
                WaitForSingleObject(g_worker_thread, 2000);
            CloseHandle(g_worker_thread);
            g_worker_thread = nullptr;
        }
    }
    return TRUE;
}
