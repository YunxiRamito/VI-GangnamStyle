#pragma once

#include <cstdarg>
#include <string>

namespace vidance {

enum class LogLevel : int {
    Info = 0,
    Warn = 1,
    Error = 2,
};

void log_init(const std::wstring& log_file_path);
void log_shutdown();
void log_write(LogLevel level, const char* fmt, ...);

} // namespace vidance
