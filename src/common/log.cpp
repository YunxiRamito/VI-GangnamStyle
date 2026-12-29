#include "log.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>

namespace vidance {

namespace {

std::mutex g_log_mutex;
FILE* g_log_file = nullptr;
std::wstring g_current_log_path;

const char* level_to_str(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Info:  return "INFO";
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERROR";
    }
    return "INFO";
}

std::wstring make_prev_log_path(const std::wstring& log_path) {
    constexpr wchar_t kExt[] = L".log";
    if (log_path.size() > 4 &&
        _wcsicmp(log_path.c_str() + log_path.size() - 4, kExt) == 0) {
        return log_path.substr(0, log_path.size() - 4) + L".prev.log";
    }
    return log_path + L".prev";
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), n, nullptr, nullptr);
    return out;
}

std::string current_host_exe_name() {
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return "unknown";
    std::wstring path(buf, n);
    const size_t slash = path.find_last_of(L"\\/");
    return wide_to_utf8(slash == std::wstring::npos ? path : path.substr(slash + 1));
}

} // namespace

void log_init(const std::wstring& log_file_path) {
    std::lock_guard<std::mutex> lock(g_log_mutex);

    if (log_file_path.empty()) {
        return;
    }

    // Idempotent within the same launch so repeated init calls never double-rotate prev log.
    if (g_log_file != nullptr && _wcsicmp(g_current_log_path.c_str(), log_file_path.c_str()) == 0) {
        return;
    }

    if (g_log_file != nullptr) {
        std::fflush(g_log_file);
        std::fclose(g_log_file);
        g_log_file = nullptr;
        g_current_log_path.clear();
    }

    std::error_code ec;
    const std::filesystem::path p(log_file_path);
    const std::filesystem::path parent = p.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }

    // Keep strictly 2 launches: rotate existing log -> *.prev.log, then start a fresh log.
    const DWORD attr = GetFileAttributesW(log_file_path.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        const std::wstring prev_path = make_prev_log_path(log_file_path);
        MoveFileExW(log_file_path.c_str(), prev_path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    }

    g_log_file = _wfopen(log_file_path.c_str(), L"wb");
    if (g_log_file != nullptr) {
        g_current_log_path = log_file_path;
        SYSTEMTIME st{};
        GetLocalTime(&st);
        const std::string exe_name = current_host_exe_name();
        std::fprintf(
            g_log_file,
            "=== VI-GangnamStyle vi_dance_core session start (%04u-%02u-%02u %02u:%02u:%02u.%03u, pid=%lu, host=%s) ===\n",
            static_cast<unsigned>(st.wYear),
            static_cast<unsigned>(st.wMonth),
            static_cast<unsigned>(st.wDay),
            static_cast<unsigned>(st.wHour),
            static_cast<unsigned>(st.wMinute),
            static_cast<unsigned>(st.wSecond),
            static_cast<unsigned>(st.wMilliseconds),
            static_cast<unsigned long>(GetCurrentProcessId()),
            exe_name.c_str()
        );
        std::fflush(g_log_file);
    }
}

void log_shutdown() {
    std::lock_guard<std::mutex> lock(g_log_mutex);

    if (g_log_file != nullptr) {
        std::fflush(g_log_file);
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }
    g_current_log_path.clear();
}

void log_write(LogLevel level, const char* fmt, ...) {
    if (fmt == nullptr) {
        return;
    }

    char stack_buf[1024];
    std::string heap_buf;
    const char* msg = stack_buf;

    va_list args;
    va_start(args, fmt);
    va_list args_copy;
    va_copy(args_copy, args);
    const int needed = std::vsnprintf(stack_buf, sizeof(stack_buf), fmt, args);
    va_end(args);

    if (needed < 0) {
        va_end(args_copy);
        return;
    }

    if (static_cast<size_t>(needed) >= sizeof(stack_buf)) {
        heap_buf.resize(static_cast<size_t>(needed) + 1);
        std::vsnprintf(heap_buf.data(), heap_buf.size(), fmt, args_copy);
        msg = heap_buf.c_str();
    }
    va_end(args_copy);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file == nullptr) {
        return;
    }

    std::fprintf(
        g_log_file,
        "[%02u:%02u:%02u.%03u] [%s] %s\n",
        static_cast<unsigned>(st.wHour),
        static_cast<unsigned>(st.wMinute),
        static_cast<unsigned>(st.wSecond),
        static_cast<unsigned>(st.wMilliseconds),
        level_to_str(level),
        msg
    );
    std::fflush(g_log_file);
}

} // namespace vidance
