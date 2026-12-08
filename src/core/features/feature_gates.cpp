#include "core/features/feature_gates.hpp"

#include <Windows.h>

#include <string>

namespace
{
constexpr ULONGLONG kPollIntervalMs = 500;

struct MarkerCache
{
    ULONGLONG lastCheckMs = 0;
    bool value = false;
};

// Polls %APPDATA%\Orion\<name> at most twice a second.
bool poll_marker(const char* name, bool invert, MarkerCache& cache)
{
    const ULONGLONG now = GetTickCount64();
    if (cache.lastCheckMs == 0 || now - cache.lastCheckMs >= kPollIntervalMs)
    {
        cache.lastCheckMs = now;
        bool present = false;

        char appdata[MAX_PATH] = {};
        if (GetEnvironmentVariableA(("APPDATA"), appdata, MAX_PATH) && appdata[0] != '\0')
        {
            std::string marker = appdata;
            marker += "\\Orion\\";
            marker += name;
            present = GetFileAttributesA(marker.c_str()) != INVALID_FILE_ATTRIBUTES;
        }
        cache.value = invert ? !present : present;
    }
    return cache.value;
}
} // namespace

namespace FeatureGates
{
bool InternalUI()
{
    static MarkerCache cache;
    return poll_marker("internal-ui.on", false, cache);
}

bool Logs()
{
    static MarkerCache cache;
    return poll_marker("logs.on", false, cache);
}

bool Raknet()
{
    static MarkerCache cache;
    return poll_marker("raknet.off", true, cache);
}

bool Oth()
{
    static MarkerCache cache;
    return poll_marker("oth.off", true, cache);
}

bool Purchases()
{
    static MarkerCache cache;
    return poll_marker("purchases.on", false, cache);
}
} // namespace FeatureGates
