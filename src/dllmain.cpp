#include "common/fault_guard.hpp"
#include "common/game_locator.hpp"
#include "common/log.hpp"
#include "engine/dance_controller.hpp"
#include "engine/game_runtime.hpp"

#include "MinHook.h"

#include <windows.h>

#include <atomic>
#include <string>

namespace {

HMODULE g_self_module = nullptr;
HANDLE g_worker_thread = nullptr;
std::atomic<bool> g_stop_requested{false};

bool detect_conflicting_pose_plugin() {
    return GetModuleHandleW(L"vi-emotes-pose.asi") != nullptr ||
           GetModuleHandleW(L"VIEmotes.asi") != nullptr;
}

bool dir_exists_w(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring resolve_log_path(HMODULE mod) {
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD n = GetModuleFileNameW(mod, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring dll_dir = L".";
    if (n > 0 && n < std::size(buf)) {
        std::wstring path(buf, n);
        const size_t slash = path.find_last_of(L"\\/");
        if (slash != std::wstring::npos)
            dll_dir = path.substr(0, slash);
    }
    if (dir_exists_w(dll_dir + L"\\vi_dance"))
        return dll_dir + L"\\vi_dance\\vi_dance.log";
    if (dir_exists_w(dll_dir + L"\\mods\\vi_dance"))
        return dll_dir + L"\\mods\\vi_dance\\vi_dance.log";
    return dll_dir + L"\\vi_dance\\vi_dance.log";
}

DWORD WINAPI worker_thread_proc(LPVOID) {
    vidance::fault_guard_install();
    vidance::log_init(resolve_log_path(g_self_module));
    vidance::log_write(vidance::LogLevel::Info, "vi_dance_core: worker started (retains current vi_dance.log + previous vi_dance.prev.log)");

    if (detect_conflicting_pose_plugin()) {
        vidance::log_write(vidance::LogLevel::Warn,
                           "vi_dance_core: detected VI-Emotes pose plugin loaded; yielding to avoid hook conflict");
        vidance::log_shutdown();
        vidance::fault_guard_uninstall();
        return 0;
    }

    // Poll port-agnostic game image locator until GTA VI 1.0.2.1 is mapped
    vidance::GameImageInfo img{};
    int poll_count = 0;
    while (!g_stop_requested.load(std::memory_order_acquire)) {
        if (detect_conflicting_pose_plugin()) {
            vidance::log_write(vidance::LogLevel::Warn,
                               "vi_dance_core: VI-Emotes loaded during startup; yielding cleanly");
            vidance::log_shutdown();
            vidance::fault_guard_uninstall();
            return 0;
        }
        img = vidance::locate_game_image();
        if (img.found)
            break;
        if (poll_count == 0 || (poll_count % 40) == 0) {
            vidance::log_write(vidance::LogLevel::Info,
                               "vi_dance_core: waiting for GTA VI 1.0.2.1 game image (attempt %d)...", poll_count + 1);
        }
        ++poll_count;
        Sleep(250);
    }

    if (g_stop_requested.load(std::memory_order_acquire) || !img.found) {
        vidance::log_write(vidance::LogLevel::Warn, "vi_dance_core: exiting before game image ready");
        vidance::log_shutdown();
        vidance::fault_guard_uninstall();
        return 0;
    }

    vidance::log_write(vidance::LogLevel::Info,
                       "vi_dance_core: located game image base=0x%llX size=0x%zX pdb=%s",
                       static_cast<unsigned long long>(img.base),
                       img.size,
                       img.manually_mapped ? "<mapped PE>" :
                       (img.pdb_name.empty() ? "<sig-fallback>" : img.pdb_name.c_str()));

    vidance::DanceController controller;
    if (!controller.init(g_self_module, img.base)) {
        vidance::log_write(vidance::LogLevel::Error, "vi_dance_core: DanceController init failed; shutting down");
        vidance::log_shutdown();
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
        Sleep(8);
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
