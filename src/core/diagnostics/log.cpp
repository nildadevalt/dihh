#include "core/diagnostics/log.hpp"

#include "core/features/feature_gates.hpp"

#include <Windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace
{
constexpr uint32_t RgbaU32(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) | (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

constexpr DWORD kMaxLogBytes = 5u * 1024u * 1024u;

struct LogFileState
{
    CRITICAL_SECTION lock;
    HANDLE handle;
    char path[MAX_PATH];
    char prevPath[MAX_PATH];
    bool initialized;
    unsigned pendingWrites;
};

std::atomic<uint8_t>& LevelStorage()
{
#ifdef _DEBUG
    static std::atomic<uint8_t> level{static_cast<uint8_t>(LogLevel::Trace)};
#else
    static std::atomic<uint8_t> level{static_cast<uint8_t>(LogLevel::Info)};
#endif
    return level;
}

LogFileState MakeState()
{
    LogFileState state{};
    InitializeCriticalSection(&state.lock);
    state.handle = INVALID_HANDLE_VALUE;

    char module_path[MAX_PATH]{};
    HMODULE module = nullptr;

    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&MakeState), &module) &&
        module)
    {
        GetModuleFileNameA(module, module_path, MAX_PATH);
    }

    char* slash = strrchr(module_path, '\\');
    if (slash)
    {
        slash[1] = '\0';
        snprintf(state.path, MAX_PATH, "%sLogs.log", module_path);
        snprintf(state.prevPath, MAX_PATH, "%sLogs.prev.log", module_path);

        state.handle = CreateFileA(state.path, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
    }

    // Fallback for manual-mapped DLLs or read-only directories: %LOCALAPPDATA%\Orion\Logs.log
    if (state.handle == INVALID_HANDLE_VALUE)
    {
        char localAppData[MAX_PATH]{};
        DWORD len = GetEnvironmentVariableA("LOCALAPPDATA", localAppData, MAX_PATH);
        if (len > 0 && len < MAX_PATH - 32)
        {
            char dirPath[MAX_PATH]{};
            snprintf(dirPath, MAX_PATH, "%s\\Orion", localAppData);
            CreateDirectoryA(dirPath, nullptr);
            snprintf(state.path, MAX_PATH, "%s\\Logs.log", dirPath);
            snprintf(state.prevPath, MAX_PATH, "%s\\Logs.prev.log", dirPath);

            state.handle = CreateFileA(state.path, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
        }
    }

    if (state.handle != INVALID_HANDLE_VALUE)
        SetFilePointer(state.handle, 0, nullptr, FILE_END);

    return state;
}

LogFileState& GetState()
{
    static LogFileState state = MakeState();
    return state;
}

void RotateIfNeededLocked(LogFileState& state)
{
    if (state.handle == INVALID_HANDLE_VALUE || state.path[0] == '\0')
        return;

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(state.handle, &size) || size.QuadPart < static_cast<LONGLONG>(kMaxLogBytes))
        return;

    CloseHandle(state.handle);
    state.handle = INVALID_HANDLE_VALUE;

    MoveFileExA(state.path, state.prevPath, MOVEFILE_REPLACE_EXISTING);

    state.handle = CreateFileA(state.path, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    state.pendingWrites = 0;
}
} // namespace

LogManager log_mgr;

void LogManager::add_log(const std::string& msg, uint32_t color)
{
    std::lock_guard<std::mutex> lk(mtx);
    entries.push_back({msg, color, true});
    version.fetch_add(1, std::memory_order_relaxed);
    if (entries.size() > 5000)
        entries.erase(entries.begin(), entries.begin() + 1000);
}

void LogManager::clear_log_info()
{
    std::lock_guard<std::mutex> lk(mtx);
    entries.clear();
    version.fetch_add(1, std::memory_order_relaxed);
}

const std::vector<LogEntry>& LogManager::snapshot()
{
    const uint64_t current = version.load(std::memory_order_relaxed);
    if (current != cached_version)
    {
        std::lock_guard<std::mutex> lk(mtx);
        cached = entries;
        cached_version = current;
    }
    return cached;
}

const char* LogLevelToString(LogLevel level)
{
    switch (level)
    {
    case LogLevel::Trace:
        return "TRACE";
    case LogLevel::Debug:
        return "DEBUG";
    case LogLevel::Info:
        return "INFO";
    case LogLevel::Warn:
        return "WARN";
    case LogLevel::Error:
        return "ERROR";
    case LogLevel::Fatal:
        return "FATAL";
    default:
        return "OFF";
    }
}

uint32_t LogLevelColor(LogLevel level)
{
    switch (level)
    {
    case LogLevel::Trace:
        return RgbaU32(150, 150, 150, 255);
    case LogLevel::Debug:
        return RgbaU32(100, 200, 255, 255);
    case LogLevel::Info:
        return RgbaU32(220, 240, 220, 255);
    case LogLevel::Warn:
        return RgbaU32(255, 200, 80, 255);
    case LogLevel::Error:
        return RgbaU32(255, 95, 95, 255);
    case LogLevel::Fatal:
        return RgbaU32(255, 45, 85, 255);
    default:
        return RgbaU32(255, 255, 255, 255);
    }
}

namespace LogFile
{
void SetLevel(LogLevel level)
{
    LevelStorage().store(static_cast<uint8_t>(level), std::memory_order_relaxed);
}

LogLevel GetLevel()
{
    return static_cast<LogLevel>(LevelStorage().load(std::memory_order_relaxed));
}

bool Enabled()
{
    return LOG_ENABLED && FeatureGates::Logs();
}

bool ShouldLog(LogLevel level)
{
    return Enabled() && static_cast<uint8_t>(level) >= LevelStorage().load(std::memory_order_relaxed) &&
           level != LogLevel::Off;
}

void Write(const char* text, int length)
{
    if (!text || length <= 0 || !Enabled())
        return;

    LogFileState& state = GetState();
    if (state.handle == INVALID_HANDLE_VALUE)
        return;

    EnterCriticalSection(&state.lock);
    RotateIfNeededLocked(state);
    if (state.handle != INVALID_HANDLE_VALUE)
    {
        // A session banner precedes the first line written, whenever the gate opens.
        if (!state.initialized)
        {
            state.initialized = true;
            char ts[32]{};
            FormatTimestamp(ts, sizeof(ts));
            char banner[256]{};
            const int bannerLen = snprintf(banner, sizeof(banner), "\n=== Session Start %s | PID=%lu ===\n", ts,
                                           GetCurrentProcessId());
            DWORD bannerWritten = 0;
            WriteFile(state.handle, banner, static_cast<DWORD>(bannerLen), &bannerWritten, nullptr);
        }

        DWORD written = 0;
        WriteFile(state.handle, text, static_cast<DWORD>(length), &written, nullptr);
        FlushFileBuffers(state.handle);
        state.pendingWrites = 0;
    }
    LeaveCriticalSection(&state.lock);
}

void FormatTimestamp(char* buf, size_t bufSize)
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    snprintf(buf, bufSize, "%04u-%02u-%02u %02u:%02u:%02u.%03u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
             st.wSecond, st.wMilliseconds);
}

void Init()
{
    // Creates Logs.log up front when the gate is already open; Write() also opens it
    // lazily if the marker appears after attach.
    if (!Enabled())
        return;
    (void)GetState();
}

const char* Path()
{
    return GetState().path;
}

void Call(const char* name)
{
    if (!name || !ShouldLog(LogLevel::Trace))
        return;

    char ts[32]{};
    FormatTimestamp(ts, sizeof(ts));
    char line[576]{};
    const int length =
        snprintf(line, sizeof(line), "[%s] [TID:%04lu] [TRACE] CALL %s\n", ts, GetCurrentThreadId(), name);
    Write(line, length);
}

void Message(const char* source, const char* text)
{
    if (!text)
        return;

    char ts[32]{};
    FormatTimestamp(ts, sizeof(ts));
    char line[2400]{};
    const int length = snprintf(line, sizeof(line), "[%s] [TID:%04lu] [%s] %s\n", ts, GetCurrentThreadId(),
                                source ? source : "log", text);
    Write(line, length);
}
} // namespace LogFile

void Log_Level(LogLevel level, const char* source, const char* fmt, ...)
{
    if (!LogFile::ShouldLog(level))
        return;

    char msg[2048]{};
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    char ts[32]{};
    LogFile::FormatTimestamp(ts, sizeof(ts));
    const DWORD tid = GetCurrentThreadId();
    const char* lvl = LogLevelToString(level);
    const char* src = source ? source : "log";

    char full[2400]{};
    const int len = snprintf(full, sizeof(full), "[%s] [TID:%04lu] [%s] [%s] %s\n", ts, tid, lvl, src, msg);

    if (IsDebuggerPresent())
        OutputDebugStringA(full);
    log_mgr.add_log(full, LogLevelColor(level));
    LogFile::Write(full, len);
}

void Log_Internal(const char* source, const char* fmt, ...)
{
    if (!LogFile::ShouldLog(LogLevel::Info))
        return;

    char msg[2048]{};
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    Log_Level(LogLevel::Info, source, "%s", msg);
}

void Log_Hex(LogLevel level, const char* source, const char* label, const void* data, size_t size)
{
    if (!LogFile::ShouldLog(level) || !data || size == 0)
        return;

    const auto* bytes = static_cast<const uint8_t*>(data);
    const size_t capped = size > 512 ? 512 : size;
    Log_Level(level, source, "%s (%zu bytes%s):", label ? label : "hexdump", size, size > 512 ? ", truncated" : "");

    for (size_t off = 0; off < capped; off += 16)
    {
        char hex[64]{};
        char asc[20]{};
        size_t hpos = 0;
        size_t apos = 0;
        for (size_t i = 0; i < 16; ++i)
        {
            if (off + i < capped)
            {
                const uint8_t b = bytes[off + i];
                hpos += static_cast<size_t>(snprintf(hex + hpos, sizeof(hex) - hpos, "%02X ", b));
                asc[apos++] = (b >= 32 && b < 127) ? static_cast<char>(b) : '.';
            }
            else
            {
                hpos += static_cast<size_t>(snprintf(hex + hpos, sizeof(hex) - hpos, "   "));
            }
        }
        asc[apos] = '\0';
        Log_Level(level, source, "  %04zX: %-48s |%s|", off, hex, asc);
    }
}

ScopedLog::ScopedLog(const char* fn) : func(fn)
{
    if (LogFile::ShouldLog(LogLevel::Trace))
        Log_Level(LogLevel::Trace, "Scope", "-> %s", func);
}

ScopedLog::~ScopedLog()
{
    if (LogFile::ShouldLog(LogLevel::Trace))
        Log_Level(LogLevel::Trace, "Scope", "<- %s", func);
}
