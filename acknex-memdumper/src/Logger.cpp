#include "Logger.h"

#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace md {

std::fstream Logger::s_file;
std::mutex   Logger::s_mutex;
bool         Logger::s_initialized = false;

void Logger::Init(const std::string& logFilePath) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!logFilePath.empty()) {
        s_file.open(logFilePath, std::ios::out | std::ios::app);
        if (!s_file.is_open()) {
            std::cerr << "[Logger] Cannot open log file: " << logFilePath << "\n";
        }
    }
    s_initialized = true;
}

std::string Logger::NowTimestamp() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#if defined(_MSC_VER)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm, "%Y-%m-%d %H:%M:%S");
    return oss.str();
}

void Logger::Write(const char* level, const std::string& message) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_initialized) return;
    const std::string line = "[" + NowTimestamp() + "] [" + level + "] " + message;
    std::cout << line << "\n";
    if (s_file.is_open()) {
        s_file << line << "\n";
        s_file.flush();
    }
}

void Logger::Info(const std::string& message)  { Write("INFO",  message); }
void Logger::Warn(const std::string& message)  { Write("WARN",  message); }
void Logger::Error(const std::string& message) { Write("ERROR", message); }

void Logger::Close() {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_file.is_open()) s_file.close();
    s_initialized = false;
}

} // namespace md
