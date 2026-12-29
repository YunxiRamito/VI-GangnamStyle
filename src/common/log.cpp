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

const char* level_to_str(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Info:  return "INFO";
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERROR";
    }
    return "INFO";
}

} // namespace

void log_init(const std::wstring& log_file_path) {
    std::lock_guard<std::mutex> lock(g_log_mutex);

    if (g_log_file != nullptr) {
        std::fflush(g_log_file);
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }

    if (log_file_path.empty()) {
        return;
    }

    std::error_code ec;
    const std::filesystem::path p(log_file_path);
    const std::filesystem::path parent = p.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }

    g_log_file = _wfopen(log_file_path.c_str(), L"wb");
}

void log_shutdown() {
    std::lock_guard<std::mutex> lock(g_log_mutex);

    if (g_log_file != nullptr) {
        std::fflush(g_log_file);
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }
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
