#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// Compiled into every configuration; switched at runtime by FeatureGates::Logs()
// (%APPDATA%\Orion\logs.on). A shipped Release build can produce Logs.log while a
// test runs without being rebuilt with _DEBUG.
#ifndef LOG_ENABLED
#define LOG_ENABLED 1
#endif

struct LogEntry
{
    std::string content;
    uint32_t color;
    bool visible;
};

class LogManager
{
  public:
    void add_log(const std::string& msg, uint32_t color = 0xFFFFFFFFu);
    void clear_log_info();
    const std::vector<LogEntry>& snapshot();

  private:
    std::vector<LogEntry> entries;
    std::vector<LogEntry> cached;
    std::mutex mtx;
    std::atomic<uint64_t> version{0};
    uint64_t cached_version = 0;
};

extern LogManager log_mgr;

enum class LogLevel : uint8_t
{
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4,
    Fatal = 5,
    Off = 6
};

const char* LogLevelToString(LogLevel level);
uint32_t LogLevelColor(LogLevel level);

namespace LogFile
{
bool Enabled();
void SetLevel(LogLevel level);
LogLevel GetLevel();
bool ShouldLog(LogLevel level);
void Init();
const char* Path();
void Write(const char* text, int length);
void FormatTimestamp(char* buf, size_t bufSize);
void Call(const char* name);
void Message(const char* source, const char* text);
} // namespace LogFile

void Log_Level(LogLevel level, const char* source, const char* fmt, ...);
void Log_Internal(const char* source, const char* fmt, ...);
void Log_Hex(LogLevel level, const char* source, const char* label, const void* data, size_t size);

struct ScopedLog
{
    const char* func;
    explicit ScopedLog(const char* fn);
    ~ScopedLog();
};

#if LOG_ENABLED
#define LOG() LogFile::Call(__FUNCTION__)
#define LOG_SCOPE() ScopedLog _scoped_log_guard_##__LINE__(__FUNCTION__)
#define LOGF(source, ...) Log_Level(LogLevel::Info, source, __VA_ARGS__)
#define LOG_TRACE(source, ...) Log_Level(LogLevel::Trace, source, __VA_ARGS__)
#define LOG_DEBUG(source, ...) Log_Level(LogLevel::Debug, source, __VA_ARGS__)
#define LOG_INFO(source, ...) Log_Level(LogLevel::Info, source, __VA_ARGS__)
#define LOG_WARN(source, ...) Log_Level(LogLevel::Warn, source, __VA_ARGS__)
#define LOG_ERROR(source, ...) Log_Level(LogLevel::Error, source, __VA_ARGS__)
#define LOG_FATAL(source, ...) Log_Level(LogLevel::Fatal, source, __VA_ARGS__)
#define LOG_HEX(source, label, ptr, len) Log_Hex(LogLevel::Debug, source, label, ptr, len)
#else
#define LOG() ((void)0)
#define LOG_SCOPE() ((void)0)
#define LOGF(source, ...) ((void)0)
#define LOG_TRACE(source, ...) ((void)0)
#define LOG_DEBUG(source, ...) ((void)0)
#define LOG_INFO(source, ...) ((void)0)
#define LOG_WARN(source, ...) ((void)0)
#define LOG_ERROR(source, ...) ((void)0)
#define LOG_FATAL(source, ...) ((void)0)
#define LOG_HEX(source, label, ptr, len) ((void)0)
#endif
