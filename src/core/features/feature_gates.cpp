#include "core/features/feature_gates.hpp"

#include <Windows.h>

#include <atomic>
#include <string>

namespace FeatureGates
{
namespace
{
std::wstring AppDataDirectory()
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return L".";

    std::wstring path(buffer, len);
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/'))
        path.pop_back();
    return path;
}

std::wstring OrionDataDirectory()
{
    return AppDataDirectory() + L"\\Orion";
}

std::wstring MarkerPath(const wchar_t* name)
{
    return OrionDataDirectory() + L"\\" + name;
}

bool MarkerPresent(const wchar_t* name)
{
    const std::wstring path = MarkerPath(name);
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES;
}

// One cached marker poll: present is refreshed at most every 500 ms, and only
// the caller that claims the tick slot pays the GetFileAttributes call.
struct PolledMarker
{
    std::atomic<bool> present{false};
    std::atomic<ULONGLONG> lastPollTick{0};
};

bool PollMarker(PolledMarker& marker, const wchar_t* name)
{
    const ULONGLONG now = GetTickCount64();
    ULONGLONG last = marker.lastPollTick.load(std::memory_order_acquire);
    if (now - last >= 500 && marker.lastPollTick.compare_exchange_strong(last, now, std::memory_order_acq_rel))
        marker.present.store(MarkerPresent(name), std::memory_order_release);
    return marker.present.load(std::memory_order_acquire);
}

void SetMarkerPresent(const wchar_t* name, bool present)
{
    const std::wstring dir = OrionDataDirectory();
    CreateDirectoryW(dir.c_str(), nullptr);

    const std::wstring path = MarkerPath(name);
    if (!present)
    {
        DeleteFileW(path.c_str());
        return;
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE && GetLastError() != ERROR_ALREADY_EXISTS)
    {
        file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
}
} // namespace

bool OthEnabled()
{
    return !MarkerPresent(L"oth.off");
}

bool RaknetEnabled()
{
    return !MarkerPresent(L"raknet.off");
}

bool Logs()
{
    static PolledMarker marker;
    return PollMarker(marker, L"logs.on");
}

bool InternalUI()
{
    // Default ON: enabled unless the app explicitly writes internal-ui.off.
    // (The old opt-in internal-ui.on marker is still honored implicitly: its
    // absence no longer disables the panel.)
    static PolledMarker marker;
    return !PollMarker(marker, L"internal-ui.off");
}

void SetOthEnabled(bool enabled)
{
    SetMarkerPresent(L"oth.off", !enabled);
}

void SetRaknetEnabled(bool enabled)
{
    SetMarkerPresent(L"raknet.off", !enabled);
}
} // namespace FeatureGates
