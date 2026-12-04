#pragma once
// Thread-safe logger: timestamped lines to console + optional log file.

#include <fstream>
#include <mutex>
#include <string>

namespace md {

class Logger {
public:
    // Call once at startup. Empty path = console only.
    static void Init(const std::string& logFilePath);

    static void Info(const std::string& message);
    static void Warn(const std::string& message);
    static void Error(const std::string& message);

    static void Close();

private:
    static void Write(const char* level, const std::string& message);
    static std::string NowTimestamp();

    static std::fstream s_file;
    static std::mutex   s_mutex;
    static bool         s_initialized;
};

} // namespace md
