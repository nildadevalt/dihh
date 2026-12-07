#include "client/env/libs/misc/misc.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/closures/closures.hpp"
#include "client/env/libs/http/http.hpp"
#include "client/env/libs/script/script.hpp"
#include "client/env/yielding/yielding.hpp"
#include "core/diagnostics/log.hpp"
#include "core/execution/execution.hpp"
#include "core/globals.hpp"
#include "core/roblox/offsets/fflags.hpp"
#include "core/scheduler/scheduler.hpp"
#include "utils/utils.hpp"

#include <Windows.h>

#include <cpr/cpr.h>
#include <lgc.h>
#include <lmem.h>
#include <lstate.h>
#include <ltable.h>
#include <lualib.h>
#include <nlohmann/json.hpp>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Miscellaneous
{

// Tovek local decompiler client
namespace Tovek
{
static std::mutex LaunchMutex;
static bool Launched = false;

static std::wstring ModuleDirectory()
{
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ModuleDirectory), &module))
        return {};
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return {};
    std::wstring full(path, length);
    const size_t slash = full.find_last_of(L"\\/");
    if (slash == std::wstring::npos)
        return {};
    return full.substr(0, slash);
}
std::wstring DecompilerPath()
{
    static const std::wstring cached = []() -> std::wstring
    {
        const std::wstring directory = ModuleDirectory();
        if (!directory.empty())
        {
            const std::wstring candidate = directory + L"\\" + kExeName;
            if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES)
                return candidate;
        }
        wchar_t executable[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
        if (length > 0 && length < MAX_PATH)
        {
            std::wstring full(executable, length);
            const size_t slash = full.find_last_of(L"\\/");
            if (slash != std::wstring::npos)
            {
                const std::wstring candidate = full.substr(0, slash) + L"\\" + kExeName;
                if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES)
                    return candidate;
            }
        }
        return {};
    }();
    return cached;
}
bool LaunchServer(std::wstring& error)
{
    const std::lock_guard<std::mutex> lock(LaunchMutex);
    const std::wstring path = DecompilerPath();
    if (path.empty())
    {
        error = L"decompiler.exe not found next to Module.dll";
        return false;
    }
    if (Launched)
        return true;
    std::wstring command = L"\"" + path + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    const BOOL ok = CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE,
                                   CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &startup, &process);
    if (!ok)
    {
        error = L"CreateProcessW failed (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    Launched = true;
    return true;
}
static int RetryAfterSeconds(const cpr::Header& header, int fallback)
{
    const auto it = header.find("Retry-After");
    if (it == header.end())
        return fallback;
    char* end = nullptr;
    const long value = std::strtol(it->second.c_str(), &end, 10);
    if (end == it->second.c_str() || value <= 0)
        return fallback;
    return static_cast<int>(value > 30 ? 30 : value);
}

// One round-trip: spawn/wait for the server if it is down, honour 503
// backpressure, then report the server's answer.
// status: HTTP status, 0 = never reached, -1 = decompiler.exe unusable.
static std::string Send(const std::string& payload, const std::string& scriptName, unsigned encodeKey, int& status)
{
    status = 0;
    cpr::Header header{
        {"Content-Type", "application/octet-stream"},
        {"X-Encode-Key", std::to_string(encodeKey)},
    };
    if (!scriptName.empty())
        header["X-Script-Name"] = scriptName;
    const std::wstring path = DecompilerPath();
    if (path.empty())
    {
        status = -1;
        return "decompiler.exe not found next to Module.dll";
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kDeadlineSeconds);
    while (true)
    {
        cpr::Response response =
            cpr::Post(cpr::Url{kRawUrl}, header, cpr::Body{payload}, cpr::Timeout{kRequestTimeoutMs});

        // 0 = libcurl never got a response: the server isn't up yet.
        if (response.status_code == 0)
        {
            std::wstring error;
            if (!LaunchServer(error))
            {
                status = -1;
                return "-- decompiler.exe failed to start";
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                status = 0;
                return "-- local decompiler (127.0.0.1:3000) did not answer in time";
            }
            Sleep(30);
            continue;
        }

        if (response.status_code == 503)
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                status = 503;
                return response.text;
            }
            Sleep(static_cast<DWORD>(RetryAfterSeconds(response.header, 1)) * 1000);
            continue;
        }
        status = response.status_code;
        return response.text;
    }
}
std::string Request(const std::string& bytecode, const std::string& scriptName, int& status)
{
    status = 0;
    if (bytecode.empty())
    {
        status = -1;
        return "empty bytecode";
    }
    std::string result;
    int finalStatus = 0;
    bool done = false;

    // First "this isn't parseable Luau bytecode" answer. Kept so a
    // completely hopeless upload still reports why it was rejected.
    std::string shapeError;
    int shapeErrorStatus = 0;
    auto tryVariant = [&](const std::string& payload, unsigned encodeKey)
    {
        if (done)
            return;
        int attemptStatus = 0;
        std::string body = Send(payload, scriptName, encodeKey, attemptStatus);
        if (attemptStatus == 200)
        {
            done = true;
            finalStatus = 200;
            result = std::move(body);
            return;
        }

        // Wrong header/key shape: the bytes themselves are still worth
        // re-sending as other plausible readings of the same script.
        if (attemptStatus == 400 && body.find("deserialize") != std::string::npos)
        {
            if (shapeError.empty())
            {
                shapeError = std::move(body);
                shapeErrorStatus = attemptStatus;
            }
            return;
        }

        // Anything else (transport failure, 500, unsupported version
        done = true;
        finalStatus = attemptStatus;
        result = std::move(body);
    };

    // 1. as stored by Roblox (opcode-encoded, key 203), then plain.
    tryVariant(bytecode, kEncodeKey);
    tryVariant(bytecode, 1);

    // 2. Byte 0 of a fetched script gets rewritten to the executor's
    // compiler version before it ever reaches us, which desyncs a
    // v10-v14 chunk. Restoring it is a one-byte fix, so sweep every
    // version the server understands until one parses.
    if (!done && !shapeError.empty())
    {
        const unsigned char original = static_cast<unsigned char>(bytecode[0]);
        for (const unsigned encodeKey : {kEncodeKey, 1u})
        {
            for (unsigned char version = kMinVersion; version <= kMaxVersion; ++version)
            {
                if (version == original)
                    continue;
                std::string fixed = bytecode;
                fixed[0] = static_cast<char>(version);
                tryVariant(fixed, encodeKey);
                if (done)
                    break;
            }
            if (done)
                break;
        }
    }
    if (!done)
    {
        finalStatus = shapeErrorStatus;
        result = shapeError;
    }
    status = finalStatus;
    return result;
}

} // namespace Tovek

// Existing functions
int SetIdentity(lua_State* L)
{
    lua_normalisestack(L, 1);
    if (lua_type(L, 1) != LUA_TNUMBER)
        luaL_typeerrorL(L, 1, lua_typename(L, LUA_TNUMBER));
    int identity = (int)lua_tointeger(L, 1);
    task_scheduler::SetThreadCapabilities(L, identity, identity == 8 ? MaxCapabilities : identity);
    return 0;
}
int setthreadidentity(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TNUMBER);
    int identity = (int)lua_tointeger(L, 1);
    if (!L->userdata)
        return 0;
    uint64_t caps = 0xFFFFFFFFFFFFFF00 | Roblox::GetCapabilities(&identity);
    if (identity >= 7)
    {
        caps = MaxCapabilities;
    }
    L->userdata->Identity = identity;
    L->userdata->Capabilities = caps;

    // Myriad calls setthreadidentity from spawned/deferred threads and with
    // extreme values. The TLS identity pointer can be null there; calling
    // the engine getter with null faults the client. Skip the engine write
    // The engine exposes the identity block through a global TLS pointer
    // that is temporarily null on newly spawned threads. Cache the last
    // valid address so identity changes still reach the engine on those
    // threads instead of silently regressing to identity 2.
    static uintptr_t cachedIdentityData = 0;
    uintptr_t identityData = *reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr);
    if (!identityData)
        identityData = cachedIdentityData;
    if (!identityData)
        return 0;
    cachedIdentityData = identityData;
    const uintptr_t identity_ptr = Roblox::GetIdentityStruct(identityData);
    if (identity_ptr)
    {
        *reinterpret_cast<uint64_t*>(identity_ptr) = identity;
        *reinterpret_cast<uint64_t*>(identity_ptr + Offsets::Capabilities::Capabilities) = caps;
    }
    return 0;
}
int getthreadidentity(lua_State* L)
{
    if (!L->userdata)
    {
        lua_pushinteger(L, 0);
        return 1;
    }
    lua_pushinteger(L, L->userdata->Identity);
    return 1;
}
static int g_genvProxyRef = LUA_NOREF;
static global_State* g_genvProxyGlobal = nullptr;
static LuaTable* g_genvProxyGt = nullptr;

int getgenv(lua_State* L)
{
    lua_State* Owner = Shared::ExploitThread;
    if (Owner && Owner->gt && Owner->global == L->global)
    {
        if (g_genvProxyGlobal != L->global || g_genvProxyGt != Owner->gt)
        {
            g_genvProxyRef = LUA_NOREF;
            g_genvProxyGlobal = L->global;
            g_genvProxyGt = Owner->gt;
        }

        if (g_genvProxyRef == LUA_NOREF)
        {
            lua_rawcheckstack(L, 6);
            luaC_threadbarrier(L);

            lua_newtable(L);
            const int proxyIdx = lua_gettop(L);

            lua_newtable(L);
            const int mtIdx = lua_gettop(L);

            sethvalue(L, L->top, Owner->gt);
            incr_top(L);
            const int gtIdx = lua_gettop(L);

            lua_pushstring(L, "__index");
            lua_pushvalue(L, gtIdx);
            lua_rawset(L, mtIdx);

            lua_pushstring(L, "__newindex");
            lua_pushvalue(L, gtIdx);
            lua_pushcclosure(
                L,
                [](lua_State* LS) -> int
                {
                    if (lua_type(LS, 2) == LUA_TSTRING && std::strcmp(lua_tostring(LS, 2), "getoriginalenv") == 0)
                        luaL_error(LS, "getoriginalenv is read-only");
                    lua_pushvalue(LS, 2);
                    lua_pushvalue(LS, 3);
                    lua_settable(LS, lua_upvalueindex(1));
                    return 0;
                },
                "genv_proxy_newindex", 1);
            lua_rawset(L, mtIdx);

            lua_pushstring(L, "__iter");
            lua_pushvalue(L, gtIdx);
            lua_pushcclosure(
                L,
                [](lua_State* LS) -> int
                {
                    lua_getglobal(LS, "next");
                    lua_pushvalue(LS, lua_upvalueindex(1));
                    lua_pushnil(LS);
                    return 3;
                },
                "genv_proxy_iter", 1);
            lua_rawset(L, mtIdx);

            lua_pop(L, 1);
            lua_setmetatable(L, proxyIdx);

            g_genvProxyRef = lua_ref(L, -1);
            lua_pop(L, 1);
        }

        lua_getref(L, g_genvProxyRef);
        return 1;
    }

    lua_pushvalue(L, LUA_GLOBALSINDEX);
    return 1;
}
int identifyexecutor(lua_State* L)
{
    lua_pushstring(L, ModuleInfo::ExecutorName);
    lua_pushstring(L, ModuleInfo::Version);
    return 2;
}
int getexecutorname(lua_State* L)
{
    lua_pushstring(L, ModuleInfo::ExecutorName);
    return 1;
}
int GetObjects(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    luaL_checktype(L, 2, LUA_TSTRING);
    lua_getglobal(L, ("game"));
    lua_getfield(L, -1, ("GetService"));
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 2);
        luaL_error(L, ("game:GetService is unavailable"));
        return 0;
    }
    lua_pushvalue(L, -2);
    lua_pushstring(L, ("InsertService"));
    if (lua_pcall(L, 2, 1, 0) != LUA_OK)
    {
        const char* err = lua_tostring(L, -1);
        char message[512];
        strncpy_s(message, err ? err : ("failed to get InsertService"), _TRUNCATE);
        luaL_error(L, ("%s"), message);
        return 0;
    }
    lua_remove(L, -2);
    lua_getfield(L, -1, ("LoadLocalAsset"));
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 2);
        luaL_error(L, ("InsertService:LoadLocalAsset is unavailable"));
        return 0;
    }
    lua_pushvalue(L, -2);
    lua_pushvalue(L, 2);
    if (lua_pcall(L, 2, 1, NULL) != LUA_OK)
    {
        const char* err = lua_tostring(L, -1);
        char message[512];
        strncpy_s(message, err ? err : ("LoadLocalAsset failed"), _TRUNCATE);
        luaL_error(L, ("%s"), message);
        return 0;
    }
    if (lua_type(L, -1) == LUA_TSTRING)
        luaL_error(L, lua_tostring(L, -1));
    lua_createtable(L, 1, NULL);
    lua_pushvalue(L, -2);
    lua_rawseti(L, -2, 1);
    lua_remove(L, -3);
    lua_remove(L, -2);
    return 1;
}
int setfpscap(lua_State* L)
{
    double fps = luaL_checknumber(L, 1);
    luaL_argcheck(L, std::isfinite(fps) && fps >= 0 && fps <= INT32_MAX, 1, "FPS cap is outside the supported range");

    // This build's native getter reads an int32 flag; zero selects its default.
    __try
    {
        *reinterpret_cast<int32_t*>(Offsets::Flags::TaskSchedulerTargetFps) = static_cast<int32_t>(fps);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        luaL_error(L, "FPS cap storage is unavailable");
    }
    return 0;
}
int getfpscap(lua_State* L)
{
    __try
    {
        const int32_t cap = *reinterpret_cast<int32_t*>(Offsets::Flags::TaskSchedulerTargetFps);
        lua_pushinteger(L, cap > 0 ? cap : 0);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        lua_pushinteger(L, 0);
    }
    return 1;
}

// // The client keeps every flag in the FastFlag list rooted at
// FFlagList::Pointer; each node carries the flag name at +ToFlag and
// the flag value at +ToValue. Names are matched case-sensitively and
// values are read/written in their string form.
namespace FFlagAccess
{
inline bool SafeRead(uintptr_t addr, void* out, size_t size)
{
    if (!addr || !out || !size)
        return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) == 0)
        return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    __try
    {
        memcpy(out, reinterpret_cast<void*>(addr), size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}
inline bool SafeWrite(uintptr_t addr, const void* in, size_t size)
{
    if (!addr || !in || !size)
        return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) == 0)
        return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    if (!(mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return false;
    __try
    {
        memcpy(reinterpret_cast<void*>(addr), in, size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// MSVC std::string layout (x64): buf/ptr +16, size +24 capacity.
inline bool ReadStdString(uintptr_t addr, std::string& out)
{
    size_t size = 0, capacity = 0;
    if (!SafeRead(addr + 16, &size, sizeof(size)))
        return false;
    if (!SafeRead(addr + 24, &capacity, sizeof(capacity)))
        return false;
    if (size > 0x10000 || capacity > 0x10000 || size > capacity)
        return false;
    if (capacity < 16)
    // SSO: bytes live inline
    {
        char buffer[17] = {};
        if (!SafeRead(addr, buffer, size ? size : 1))
            return false;
        buffer[size] = '\0';
        out.assign(buffer, size);
        return true;
    }
    uintptr_t ptr = 0;
    if (!SafeRead(addr, &ptr, sizeof(ptr)) || !ptr)
        return false;
    out.resize(size);
    if (size && !SafeRead(ptr, out.data(), size))
        return false;
    return true;
}
inline bool WriteStdString(uintptr_t addr, const std::string& value)
{
    size_t size = 0, capacity = 0;
    if (!SafeRead(addr + 16, &size, sizeof(size)))
        return false;
    if (!SafeRead(addr + 24, &capacity, sizeof(capacity)))
        return false;
    if (value.size() > capacity || capacity > 0x10000)
        return false;

    // can't grow the buffer safely
    if (capacity < 16)
    // SSO
    {
        char buffer[16] = {};
        memcpy(buffer, value.data(), value.size());
        if (!SafeWrite(addr, buffer, 16))
            return false;
        size_t newSize = value.size();
        return SafeWrite(addr + 16, &newSize, sizeof(newSize));
    }
    uintptr_t ptr = 0;
    if (!SafeRead(addr, &ptr, sizeof(ptr)) || !ptr)
        return false;
    if (value.size() && !SafeWrite(ptr, value.data(), value.size()))
        return false;
    char term = '\0';
    SafeWrite(ptr + value.size(), &term, 1);
    const size_t newSize = value.size();
    return SafeWrite(addr + 16, &newSize, sizeof(size_t));
}
inline bool LooksLikeFlagName(const std::string& s)
{
    if (s.size() < 4 || s.size() > 128)
        return false;
    for (char c : s)
    {
        if (!isalnum(static_cast<unsigned char>(c)) && c != '_')
            return false;
    }
    return s[0] != '_' && isalpha(static_cast<unsigned char>(s[0]));
}

// Reads a flag name from a node using either representation
// (std::string at +ToFlag, or a raw const char* there).
inline bool ReadNodeName(uintptr_t node, std::string& out)
{
    for (const uintptr_t offset : {ClientOffsets::Flags::Reg::NodeKey, FFlagOffsets::FFlagList::ToFlag})
    {
        const uintptr_t nameAddr = node + offset;
        if (ReadStdString(nameAddr, out) && LooksLikeFlagName(out))
            return true;
        uintptr_t asCString = 0;
        if (SafeRead(nameAddr, &asCString, sizeof(asCString)) && asCString)
        {
            char buffer[129] = {};
            if (SafeRead(asCString, buffer, 128))
            {
                buffer[128] = '\0';
                out.assign(buffer);
                if (LooksLikeFlagName(out))
                    return true;
            }
        }
    }
    return false;
}
inline uintptr_t FindFlagNodeExact(const std::string& name)
{
    uintptr_t head = 0;
    uintptr_t headAddr = 0;
    uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (!base)
        return 0;
    headAddr = ClientOffsets::Flags::Registry;
    uintptr_t indirectRegistry = 0;
    SafeRead(headAddr, &indirectRegistry, sizeof(indirectRegistry));
    for (uintptr_t registry : {headAddr, indirectRegistry})
    {
        if (!registry || !SafeRead(registry + ClientOffsets::Flags::Reg::ListHead, &head, sizeof(head)) || !head)
            continue;
        uintptr_t node = 0;
        if (!SafeRead(head + ClientOffsets::Flags::Reg::NodeNext, &node, sizeof(node)))
            continue;
        std::string nodeName;
        for (size_t steps = 0; node && node != head && steps < ClientOffsets::Flags::Reg::MaxFlags; ++steps)
        {
            if (ReadNodeName(node, nodeName) && nodeName == name)
                return node;
            uintptr_t next = 0;
            if (!SafeRead(node + ClientOffsets::Flags::Reg::NodeNext, &next, sizeof(next)))
                break;
            if (next == node)
                break;
            node = next;
        }
    }
    return 0;
}

// The registry may be stored directly or behind its singleton pointer.
// Callers sometimes pass prefixed names ("DFIntFoo") when the registry
// stores the bare name ("Foo"), so fall back to stripping known prefixes.
inline uintptr_t FindFlagNode(const std::string& name)
{
    if (uintptr_t exact = FindFlagNodeExact(name))
        return exact;
    static constexpr const char* kPrefixes[] = {"DFFlag",  "FFlag",  "DFInt", "FInt",    "DFString",
                                                "FString", "SFFlag", "SFInt", "SFString"};
    for (const char* prefix : kPrefixes)
    {
        const size_t len = strlen(prefix);
        if (name.size() > len && name.compare(0, len, prefix) == 0)
        {
            if (uintptr_t stripped = FindFlagNodeExact(name.substr(len)))
                return stripped;
        }
    }
    return 0;
}
inline uintptr_t ValueAddr(uintptr_t node)
{
    uintptr_t entry = 0;
    uintptr_t storage = 0;
    if (!node || !SafeRead(node + ClientOffsets::Flags::Reg::NodeEntry, &entry, sizeof(entry)) || !entry ||
        !SafeRead(entry + ClientOffsets::Flags::Reg::EntryStorage, &storage, sizeof(storage)))
        return 0;
    return storage;
}
enum class FlagKind
{
    Unknown,
    Boolean,
    Integer,
    String
};
inline FlagKind GetFlagKind(uintptr_t node)
{
    uintptr_t entry = 0;
    uintptr_t vtable = 0;
    if (!SafeRead(node + ClientOffsets::Flags::Reg::NodeEntry, &entry, sizeof(entry)) || !entry ||
        !SafeRead(entry, &vtable, sizeof(vtable)))
        return FlagKind::Unknown;
    if (vtable == ClientOffsets::Flags::ValueGetSetBoolVftable ||
        vtable == ClientOffsets::Flags::ValueGetSetDynamicBoolVftable || vtable == REBASE(0x7298380))
        return FlagKind::Boolean;
    if (vtable == ClientOffsets::Flags::ValueGetSetIntVftable ||
        vtable == ClientOffsets::Flags::ValueGetSetDynamicIntVftable)
        return FlagKind::Integer;
    if (vtable == ClientOffsets::Flags::ValueGetSetStringVftable)
        return FlagKind::String;
    return FlagKind::Unknown;
}

// Registry vtables identify storage types independently of name prefixes.
inline bool ReadValueAsString(uintptr_t node, const std::string& name, std::string& out)
{
    const uintptr_t valueAddr = ValueAddr(node);
    if (!valueAddr)
        return false;
    const FlagKind kind = GetFlagKind(node);
    const bool boolFlag = kind == FlagKind::Boolean;
    const bool intFlag = kind == FlagKind::Integer;

    // std::string header can false-positive on small values
    if (boolFlag)
    {
        unsigned char b = 0;
        if (SafeRead(valueAddr, &b, sizeof(b)))
        {
            out = b ? "true" : "false";
            return true;
        }
        return false;
    }
    if (intFlag)
    {
        int32_t v = 0;
        if (SafeRead(valueAddr, &v, sizeof(v)))
        {
            out = std::to_string(v);
            return true;
        }
        return false;
    }

    // FString / string-form registry entries
    if (kind == FlagKind::String && ReadStdString(valueAddr, out))
        return true;
    return false;
}
inline bool WriteValueFromString(uintptr_t node, const std::string& name, const std::string& value)
{
    const uintptr_t valueAddr = ValueAddr(node);
    if (!valueAddr)
        return false;
    const FlagKind kind = GetFlagKind(node);
    const bool boolFlag = kind == FlagKind::Boolean;
    const bool intFlag = kind == FlagKind::Integer;
    if (boolFlag)
    {
        if (_stricmp(value.c_str(), "true") != 0 && _stricmp(value.c_str(), "false") != 0 && value != "0" &&
            value != "1")
            return false;
        unsigned char b = (_stricmp(value.c_str(), "true") == 0 || value == "1") ? 1 : 0;
        return SafeWrite(valueAddr, &b, sizeof(b));
    }
    if (intFlag)
    {
        char* end = nullptr;
        errno = 0;
        long long parsed = _strtoi64(value.c_str(), &end, 10);
        if (errno == ERANGE || end == value.c_str() || end != value.c_str() + value.size() || parsed < INT32_MIN ||
            parsed > INT32_MAX)
            return false;
        int32_t v32 = static_cast<int32_t>(parsed);
        return SafeWrite(valueAddr, &v32, sizeof(v32));
    }

    // FString / string-form entries: write through the existing
    return kind == FlagKind::String && WriteStdString(valueAddr, value);
}

} // namespace FFlagAccess
namespace FFlagAccess
{
struct DirectFFlag
{
    const char* name;
    bool isBool;
    uintptr_t addr;
};
inline const DirectFFlag* FindDirectFFlag(const std::string& rawName)
{
    std::string stripped = rawName;
    static constexpr const char* kPrefixes[] = {"DFFlag",  "FFlag",  "DFInt", "FInt",    "DFString",
                                                "FString", "SFFlag", "SFInt", "SFString"};
    for (const char* prefix : kPrefixes)
    {
        const size_t len = strlen(prefix);
        if (stripped.size() > len && stripped.compare(0, len, prefix) == 0)
        {
            stripped = stripped.substr(len);
            break;
        }
    }
    static const DirectFFlag kDirectFlags[] = {
        {"S2PhysicsSenderRate", false, FFlagOffsets::FFlags::S2PhysicsSenderRate},
        {"FallHeightToggle", true, FFlagOffsets::FFlags::FallHeightToggle},
        {"TaskSchedulerTargetFps", false, FFlagOffsets::FFlags::TaskSchedulerTargetFps},
    };
    for (const auto& entry : kDirectFlags)
    {
        if (stripped == entry.name)
            return &entry;
    }
    return nullptr;
}

} // namespace FFlagAccess
int setfflag(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    const char* value = lua_isboolean(L, 2) ? (lua_toboolean(L, 2) ? "true" : "false") : luaL_checkstring(L, 2);
    const uintptr_t node = FFlagAccess::FindFlagNode(name);
    if (!node || FFlagAccess::GetFlagKind(node) == FFlagAccess::FlagKind::Unknown)
    {
        if (const auto* direct = FFlagAccess::FindDirectFFlag(name))
        {
            if (direct->isBool)
            {
                if (_stricmp(value, "true") != 0 && _stricmp(value, "false") != 0 && strcmp(value, "0") != 0 &&
                    strcmp(value, "1") != 0)
                {
                    lua_pushboolean(L, 0);
                    return 1;
                }
                const unsigned char b = (_stricmp(value, "true") == 0 || strcmp(value, "1") == 0) ? 1 : 0;
                lua_pushboolean(L, FFlagAccess::SafeWrite(direct->addr, &b, sizeof(b)) ? 1 : 0);
                return 1;
            }
            char* end = nullptr;
            errno = 0;
            const long long parsed = _strtoi64(value, &end, 10);
            if (errno == ERANGE || end == value || *end != '\0' || parsed < INT32_MIN || parsed > INT32_MAX)
            {
                lua_pushboolean(L, 0);
                return 1;
            }
            const int32_t v32 = static_cast<int32_t>(parsed);
            lua_pushboolean(L, FFlagAccess::SafeWrite(direct->addr, &v32, sizeof(v32)) ? 1 : 0);
            return 1;
        }
        if (!node)
        {
            lua_pushboolean(L, 0);
            return 1;
        }
    }
    lua_pushboolean(L, FFlagAccess::WriteValueFromString(node, name, value) ? 1 : 0);
    return 1;
}
int getfflag(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    const uintptr_t node = FFlagAccess::FindFlagNode(name);
    if (!node || FFlagAccess::GetFlagKind(node) == FFlagAccess::FlagKind::Unknown)
    {
        if (const auto* direct = FFlagAccess::FindDirectFFlag(name))
        {
            if (direct->isBool)
            {
                unsigned char b = 0;
                if (!FFlagAccess::SafeRead(direct->addr, &b, sizeof(b)))
                {
                    lua_pushnil(L);
                    return 1;
                }
                lua_pushstring(L, b ? "true" : "false");
                return 1;
            }
            int32_t v32 = 0;
            if (!FFlagAccess::SafeRead(direct->addr, &v32, sizeof(v32)))
            {
                lua_pushnil(L);
                return 1;
            }
            const std::string out = std::to_string(v32);
            lua_pushlstring(L, out.data(), out.size());
            return 1;
        }
        if (!node)
        {
            lua_pushnil(L);
            return 1;
        }
    }
    std::string value;
    if (!FFlagAccess::ReadValueAsString(node, name, value))
    {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, value.data(), value.size());
    return 1;
}
int getfflagtype(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    const uintptr_t node = FFlagAccess::FindFlagNode(name);
    if (!node || FFlagAccess::GetFlagKind(node) == FFlagAccess::FlagKind::Unknown)
    {
        if (const auto* direct = FFlagAccess::FindDirectFFlag(name))
        {
            lua_pushstring(L, direct->isBool ? "bool" : "int");
            return 1;
        }
        lua_pushstring(L, "unknown");
        return 1;
    }
    switch (FFlagAccess::GetFlagKind(node))
    {
    case FFlagAccess::FlagKind::Boolean:
        lua_pushstring(L, "bool");
        return 1;
    case FFlagAccess::FlagKind::Integer:
        lua_pushstring(L, "int");
        return 1;
    case FFlagAccess::FlagKind::String:
        lua_pushstring(L, "string");
        return 1;
    default:
        lua_pushstring(L, "unknown");
        return 1;
    }
}
int getexecutorversion(lua_State* L)
{
    lua_pushstring(L, ModuleInfo::Version);
    return 1;
}
int get_process_identifier(lua_State* L)
{
    lua_pushinteger(L, static_cast<int>(GetCurrentProcessId()));
    return 1;
}
int getobjects(lua_State* L)
{
    if (lua_type(L, 1) == LUA_TNUMBER)
    {
        const std::string url = "rbxassetid://" + std::to_string(static_cast<long long>(lua_tonumber(L, 1)));
        lua_pushlstring(L, url.data(), url.size());
        lua_replace(L, 1);
    }
    if (lua_type(L, 1) == LUA_TSTRING)
    {
        lua_getglobal(L, "game");
        lua_insert(L, 1);
    }
    return GetObjects(L);
}
int queueonteleport(lua_State* L)
{
    size_t length = 0;
    const char* code = luaL_checklstring(L, 1, &length);
    std::lock_guard<std::mutex> lock(Shared::TeleportQueueMutex);
    Shared::TeleportQueue.emplace_back(code, length);
    return 0;
}
int clearteleportqueue(lua_State*)
{
    std::lock_guard<std::mutex> lock(Shared::TeleportQueueMutex);
    Shared::TeleportQueue.clear();
    return 0;
}
int gethui(lua_State* L)
{
    static int hiddenGuiRef = LUA_NOREF;
    static uint64_t hiddenGuiGeneration = 0;

    const uint64_t generation = Shared::StateGeneration.load();
    if (hiddenGuiGeneration != generation)
    {
        hiddenGuiRef = LUA_NOREF;
        hiddenGuiGeneration = generation;
        Shared::HiddenGuiPtr.store(0, std::memory_order_release);
        Shared::HiddenGuiRef.store(LUA_NOREF, std::memory_order_release);
    }

    if (hiddenGuiRef != LUA_NOREF)
    {
        lua_getref(L, hiddenGuiRef);
        if (lua_isuserdata(L, -1))
        {
            lua_getfield(L, -1, ("Parent"));
            const bool stillParented = !lua_isnil(L, -1);
            lua_pop(L, 1);
            if (stillParented)
                return 1;
        }
        lua_pop(L, 1);
        lua_unref(L, hiddenGuiRef);
        hiddenGuiRef = LUA_NOREF;
        Shared::HiddenGuiPtr.store(0, std::memory_order_release);
        Shared::HiddenGuiRef.store(LUA_NOREF, std::memory_order_release);
    }

    lua_settop(L, 0);
    lua_getglobal(L, ("Instance"));
    lua_getfield(L, -1, ("new"));
    lua_pushstring(L, ("ScreenGui"));
    if (lua_pcall(L, 1, 1, 0) != LUA_OK || !lua_isuserdata(L, -1))
    {
        lua_settop(L, 0);
        lua_pushnil(L);
        return 1;
    }
    const int guiIdx = lua_gettop(L);

    lua_pushstring(L, ModuleInfo::HiddenGuiName);
    lua_setfield(L, guiIdx, ("Name"));

    lua_getglobal(L, ("game"));
    lua_getfield(L, -1, ("GetService"));
    lua_pushvalue(L, -2);
    lua_pushstring(L, ("CoreGui"));
    if (lua_pcall(L, 2, 1, 0) == LUA_OK && lua_isuserdata(L, -1))
    {
        lua_setfield(L, guiIdx, ("Parent"));
    }
    else
    {
        lua_pop(L, 1);
    }
    lua_pop(L, 1); // game

    if (lua_isuserdata(L, guiIdx))
        Shared::HiddenGuiPtr.store(*static_cast<uintptr_t*>(lua_touserdata(L, guiIdx)), std::memory_order_release);

    lua_pushvalue(L, guiIdx);
    hiddenGuiRef = lua_ref(L, -1);
    Shared::HiddenGuiRef.store(hiddenGuiRef, std::memory_order_release);
    lua_pop(L, 1);

    lua_settop(L, guiIdx);
    return 1;
}

// Full in-game path of an Instance, used as X-Script-Name so the chunk is
// named after the script instead of an anonymous buffer.
static bool GetInstancePath(lua_State* L, int index, std::string& out)
{
    index = lua_absindex(L, index);
    lua_getfield(L, index, ("GetFullName"));
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 1);
        return false;
    }
    lua_pushvalue(L, index);
    if (lua_pcall(L, 1, 1, 0) != LUA_OK || !lua_isstring(L, -1))
    {
        lua_pop(L, 1);
        return false;
    }
    const char* value = lua_tostring(L, -1);
    out = value ? value : "";
    lua_pop(L, 1);
    return !out.empty();
}

// Reads the bytecode straight off the Instance, exactly as Roblox stores
// it. getscriptbytecode() is deliberately not used: it rewrites byte 0 to
// the executor's compiler version before handing the script over, which
// desynchronises a v10-v14 game chunk and leaves nothing parseable.
static bool BytecodeFromInstance(lua_State* L, int index, std::string& out, std::string& error)
{
    std::string className;
    if (!Script::GetInstanceClassName(L, index, className) || !Script::IsScriptClass(className))
    {
        error = "LocalScript, ModuleScript or Script expected";
        return false;
    }
    void** userdata = static_cast<void**>(lua_touserdata(L, index));
    if (!userdata || !*userdata)
    {
        error = "invalid instance";
        return false;
    }
    const std::uintptr_t script = reinterpret_cast<std::uintptr_t>(*userdata);
    bool read = false;
    try
    {
        read = Script::FetchBytecode(script, className == "ModuleScript", out);
    }
    catch (...)
    {
        read = false;
    }
    if (!read || out.empty())
    {
        out.clear();
        error = "could not read script bytecode";
        return false;
    }
    return true;
}
int decompile(lua_State* L)
{
    if (!lua_isuserdata(L, 1) && lua_type(L, 1) != LUA_TSTRING)
        luaL_typeerrorL(L, 1, ("Instance or bytecode string"));
    auto start = std::chrono::steady_clock::now();
    std::string bytecode;
    std::string scriptName;
    std::string readError;
    if (lua_isuserdata(L, 1))
    {
        if (!BytecodeFromInstance(L, 1, bytecode, readError))
        {
            lua_pushlstring(L, readError.c_str(), readError.size());
            return 1;
        }
        if (lua_type(L, 2) == LUA_TSTRING)
            scriptName = lua_tostring(L, 2);
        else
            GetInstancePath(L, 1, scriptName);
    }
    else
    {
        size_t length = 0;
        const char* data = luaL_checklstring(L, 1, &length);
        bytecode.assign(data, length);
        if (lua_type(L, 2) == LUA_TSTRING)
            scriptName = lua_tostring(L, 2);
    }
    if (lua_isyieldable(L))
    {
        return Yielding::YieldExecution(
            L,
            [bytecode = std::move(bytecode), scriptName = std::move(scriptName),
             start]() -> std::function<int(lua_State*)>
            {
                int status = 0;
                std::string source = Tovek::Request(bytecode, scriptName, status);
                double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                std::string output;
                if (status == 200)
                {
                    char header[96];
                    std::snprintf(header, sizeof(header), "-- Seliware: Decompiled in %.1fs\n\n", elapsed);
                    output = std::string(header) + source;
                }
                else
                {
                    output = "-- decompile failed";
                    if (status > 0)
                        output += " (HTTP " + std::to_string(status) + ")";
                    output += ": " + source;
                }
                return [out = std::move(output)](lua_State* rL) -> int
                {
                    lua_pushlstring(rL, out.c_str(), out.size());
                    return 1;
                };
            });
    }

    int status = 0;
    std::string source = Tovek::Request(bytecode, scriptName, status);
    double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (status == 200)
    {
        char header[96];
        std::snprintf(header, sizeof(header), "-- Seliware: Decompiled in %.1fs\n\n", elapsed);
        std::string result = std::string(header) + source;
        lua_pushlstring(L, result.c_str(), result.size());
        return 1;
    }
    std::string message = "-- decompile failed";
    if (status > 0)
        message += " (HTTP " + std::to_string(status) + ")";
    message += ": " + source;
    lua_pushlstring(L, message.c_str(), message.size());
    return 1;
}
static std::string escape_string(const char* s)
{
    if (!s)
        return "";
    std::string result;
    for (const char* p = s; *p; ++p)
    {
        switch (*p)
        {
        case '\\':
            result += "\\\\";
            break;
        case '"':
            result += "\\\"";
            break;
        case '\n':
            result += "\\n";
            break;
        case '\r':
            result += "\\r";
            break;
        case '\t':
            result += "\\t";
            break;
        default:
            result += *p;
            break;
        }
    }
    return result;
}
static void serialize_instance(lua_State* L, int instanceIdx, int depth, std::string& out, bool noscripts = false)
{
    instanceIdx = lua_absindex(L, instanceIdx);
    if (!lua_isuserdata(L, instanceIdx))
        return;
    lua_getfield(L, instanceIdx, "ClassName");
    const char* className = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
    if (!className)
    {
        lua_pop(L, 1);
        return;
    }
    std::string cn(className);
    lua_pop(L, 1);
    if (noscripts && cn.find("Script") != std::string::npos)
        return;
    lua_getfield(L, instanceIdx, "Name");
    const char* instName = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
    std::string nameStr = escape_string(instName);
    lua_pop(L, 1);

    std::string indent(depth * 4, ' ');
    std::string varName = "inst_" + std::to_string(reinterpret_cast<uintptr_t>(lua_touserdata(L, instanceIdx)));
    out.append(indent).append("local ").append(varName).append(" = Instance.new(\"").append(cn).append("\")\n");
    out.append(indent).append(varName).append(".Name = \"").append(nameStr).append("\"\n");

    if (cn == "Part" || cn == "MeshPart" || cn == "UnionOperation" || cn == "SpawnLocation" || cn == "WedgePart" ||
        cn == "CornerWedgePart")
    {
        lua_getfield(L, instanceIdx, "Position");
        if (lua_istable(L, -1))
        {
            lua_getfield(L, -1, "X");
            double px = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "Y");
            double py = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "Z");
            double pz = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_pop(L, 1);
            char buf[256];
            snprintf(buf, sizeof(buf), "%s%s.Position = Vector3.new(%g, %g, %g)\n", indent.c_str(), varName.c_str(), px,
                     py, pz);
            out += buf;
        }
        else
        {
            lua_pop(L, 1);
        }
        lua_getfield(L, instanceIdx, "Size");
        if (lua_istable(L, -1))
        {
            lua_getfield(L, -1, "X");
            double sx = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "Y");
            double sy = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "Z");
            double sz = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_pop(L, 1);
            char buf[256];
            snprintf(buf, sizeof(buf), "%s%s.Size = Vector3.new(%g, %g, %g)\n", indent.c_str(), varName.c_str(), sx, sy,
                     sz);
            out += buf;
        }
        else
        {
            lua_pop(L, 1);
        }
        lua_getfield(L, instanceIdx, "BrickColor");
        if (!lua_isnil(L, -1) && !lua_isnone(L, -1))
        {
            lua_getfield(L, -1, "Name");
            const char* bc = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
            lua_pop(L, 1);
            lua_pop(L, 1);
            if (bc)
            {
                out.append(indent).append(varName).append(".BrickColor = BrickColor.new(\"").append(bc).append("\")\n");
            }
        }
        else
        {
            lua_pop(L, 1);
        }
        lua_getfield(L, instanceIdx, "Anchored");
        if (!lua_isnil(L, -1))
        {
            out.append(indent).append(varName).append(".Anchored = ").append(lua_toboolean(L, -1) ? "true\n" : "false\n");
        }
        lua_pop(L, 1);
    }
    out += '\n';
}
static void serialize_children(lua_State* L, int instanceIdx, int getChildrenIdx, int depth, std::string& out,
                               bool noscripts = false)
{
    lua_pushvalue(L, getChildrenIdx);
    lua_pushvalue(L, instanceIdx);
    if (lua_pcall(L, 1, 1, 0) != LUA_OK)
    {
        lua_pop(L, 1);
        return;
    }
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    int tableIdx = lua_gettop(L);
    int len = (int)lua_objlen(L, tableIdx);
    for (int i = 1; i <= len; ++i)
    {
        lua_rawgeti(L, tableIdx, i);
        if (lua_isuserdata(L, -1))
        {
            if (depth == 1)
            {
                lua_getfield(L, -1, "ClassName");
                const char* cls = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
                const bool skipService = cls && (strcmp(cls, "CoreGui") == 0 || strcmp(cls, "CorePackages") == 0);
                lua_pop(L, 1);
                if (skipService)
                {
                    lua_pop(L, 1);
                    continue;
                }
            }
            const int childIdx = lua_gettop(L);
            serialize_instance(L, childIdx, depth, out, noscripts);
            serialize_children(L, childIdx, getChildrenIdx, depth + 1, out, noscripts);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
}
int saveinstance(lua_State* L)
{
    const char* savePath = nullptr;
    bool noscripts = false;
    int top = lua_gettop(L);
    if (top >= 2 && lua_istable(L, 2))
    {
        lua_getfield(L, 2, "FileName");
        if (lua_isstring(L, -1))
        {
            savePath = lua_tostring(L, -1);
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "noscripts");
        if (lua_isboolean(L, -1))
        {
            noscripts = lua_toboolean(L, -1) != 0;
        }
        lua_pop(L, 1);
    }
    else if (top >= 1 && lua_isstring(L, 1))
    {
        savePath = lua_tostring(L, 1);
    }
    lua_getglobal(L, "game");
    if (!lua_isuserdata(L, -1))
    {
        lua_pop(L, 1);
        luaL_error(L, ("game not found"));
        return 0;
    }
    int gameIdx = lua_gettop(L);
    std::string output;
    output.reserve(256 * 1024);
    output += "<roblox version=\"5.1\" xmlns=\"http://www.roblox.com/roblox/xml/namespace\">\n";
    output += "-- Generated by executor saveinstance\n";
    output += "local game = game\n";
    lua_getfield(L, gameIdx, "PlaceId");
    char buf[256];
    snprintf(buf, sizeof(buf), "local PlaceId = %g\n", lua_tonumber(L, -1));
    output += buf;
    lua_pop(L, 1);
    output += "\n";
    serialize_instance(L, gameIdx, 0, output, noscripts);
    lua_getfield(L, gameIdx, "GetChildren");
    if (lua_isfunction(L, -1))
    {
        const int getChildrenIdx = lua_gettop(L);
        serialize_children(L, gameIdx, getChildrenIdx, 1, output, noscripts);
    }
    lua_pop(L, 2); // GetChildren + game
    output += "\n</roblox>\n";

    // The filesystem API resolves paths relative to Shared::workspace_folder
    // and rejects absolute paths with "Path outside workspace". Write inside
    // that root and return a relative path so isfile/readfile can open it.
    std::string relativePath = (savePath && savePath[0]) ? savePath : "savefile.lua";
    wchar_t pathBuf[MAX_PATH] = {};
    if (!Shared::workspace_folder.empty())
    {
        std::wstring wsFolder = Shared::workspace_folder.wstring();
        wcscpy_s(pathBuf, MAX_PATH, wsFolder.c_str());
        wcscat_s(pathBuf, MAX_PATH, L"\\");
    }
    else
    {
        wchar_t desktop[MAX_PATH] = {};
        SHGetFolderPathW(NULL, CSIDL_DESKTOP, NULL, 0, desktop);
        wcscpy_s(pathBuf, MAX_PATH, desktop);
        wcscat_s(pathBuf, MAX_PATH, L"\\");
    }
    wchar_t fileName[MAX_PATH] = {};
    MultiByteToWideChar(CP_UTF8, 0, relativePath.c_str(), -1, fileName, MAX_PATH);
    wcscat_s(pathBuf, MAX_PATH, fileName);
    std::ofstream file(pathBuf);
    if (file.is_open())
    {
        file << output;
        file.close();
        lua_pushlstring(L, relativePath.c_str(), relativePath.size());
    }
    else
    {
        lua_pushboolean(L, false);
    }
    return 1;
}

// Registration
static int g_originalEnvRef = LUA_NOREF;
static global_State* g_originalEnvGlobal = nullptr;

static void ProtectSnapshotValue(lua_State* L, int valIdx, std::unordered_set<LuaTable*>& seenTables)
{
    valIdx = lua_absindex(L, valIdx);
    const int tt = lua_type(L, valIdx);
    if (tt == LUA_TFUNCTION)
    {
        Closure* src = clvalue(luaA_toobject(L, valIdx));
        Closures::push_clone(L, src);
        Closure* cloned = clvalue(luaA_toobject(L, -1));
        if (cloned)
            Closures::ProtectedClosures.insert(cloned);
        lua_replace(L, valIdx);
    }
    else if (tt == LUA_TTABLE)
    {
        LuaTable* origTbl = hvalue(luaA_toobject(L, valIdx));
        if (!origTbl || seenTables.contains(origTbl))
            return;

        LuaTable* clonedTbl = luaH_clone(L, origTbl);
        seenTables.insert(clonedTbl);

        lua_rawcheckstack(L, 4);
        luaC_threadbarrier(L);
        sethvalue(L, L->top, clonedTbl);
        incr_top(L);
        const int clonedIdx = lua_gettop(L);

        lua_pushnil(L);
        while (lua_next(L, clonedIdx) != 0)
        {
            if (lua_isfunction(L, -1))
            {
                Closure* src = clvalue(luaA_toobject(L, -1));
                Closures::push_clone(L, src);
                Closure* cloned = clvalue(luaA_toobject(L, -1));
                if (cloned)
                    Closures::ProtectedClosures.insert(cloned);
                lua_remove(L, -2);
                lua_pushvalue(L, -2);
                lua_pushvalue(L, -2);
                lua_rawset(L, clonedIdx);
                lua_pop(L, 1);
            }
            else
            {
                lua_pop(L, 1);
            }
        }

        clonedTbl->readonly = 1;
        lua_replace(L, valIdx);
    }
}

static void PushUnhookedClosure(lua_State* L, int idx)
{
    idx = lua_absindex(L, idx);
    if (lua_isfunction(L, idx))
    {
        Closure* cl = clvalue(luaA_toobject(L, idx));
        auto it = Closures::HookRecords.find(cl);
        if (it != Closures::HookRecords.end() && it->second.OriginalRef != LUA_NOREF)
        {
            lua_getref(L, it->second.OriginalRef);
            return;
        }
    }
    lua_pushvalue(L, idx);
}

static bool IsOriginalProxy(lua_State* L, int idx)
{
    if (!lua_getmetatable(L, idx))
        return false;
    lua_rawgetfield(L, -1, ("__original_target"));
    const bool ok = !lua_isnil(L, -1);
    lua_pop(L, 2);
    return ok;
}

static void UnwrapOriginalTarget(lua_State* L, int idx)
{
    idx = lua_absindex(L, idx);
    if (lua_getmetatable(L, idx))
    {
        lua_rawgetfield(L, -1, ("__original_target"));
        if (!lua_isnil(L, -1))
        {
            lua_remove(L, -2);
            return;
        }
        lua_pop(L, 2);
    }
    lua_pushvalue(L, idx);
}

static void PushOriginalInstanceProxy(lua_State* L, int instIdx);

static int OriginalMethodThunk(lua_State* L)
{
    const int nargs = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1)); // unhooked method
    if (nargs >= 1)
    {
        if (IsOriginalProxy(L, 1))
            UnwrapOriginalTarget(L, 1);
        else
            lua_pushvalue(L, 1);
        for (int i = 2; i <= nargs; ++i)
            lua_pushvalue(L, i);
    }
    lua_call(L, nargs, LUA_MULTRET);
    return lua_gettop(L) - nargs;
}

static void ReadOriginalIndex(lua_State* L, int targetIdx, int keyIdx)
{
    targetIdx = lua_absindex(L, targetIdx);
    keyIdx = lua_absindex(L, keyIdx);

    if (!lua_getmetatable(L, targetIdx))
    {
        if (lua_istable(L, targetIdx))
        {
            lua_pushvalue(L, keyIdx);
            lua_rawget(L, targetIdx);
        }
        else
        {
            lua_pushnil(L);
        }
        return;
    }
    const int origMtIdx = lua_gettop(L);
    lua_rawgetfield(L, origMtIdx, ("__index"));
    const int idxType = lua_type(L, -1);
    if (idxType == LUA_TFUNCTION)
    {
        PushUnhookedClosure(L, -1);
        lua_remove(L, -2); // pop hooked __index
        lua_remove(L, -2); // pop origMtIdx
        lua_pushvalue(L, targetIdx);
        lua_pushvalue(L, keyIdx);
        lua_call(L, 2, 1);
        return;
    }
    if (idxType == LUA_TTABLE)
    {
        lua_remove(L, -2); // pop origMtIdx
        lua_pushvalue(L, keyIdx);
        lua_gettable(L, -2);
        lua_remove(L, -2); // pop __index table
        return;
    }
    lua_pop(L, 2);
    lua_pushnil(L);
}

static void PushOriginalInstanceProxy(lua_State* L, int instIdx)
{
    instIdx = lua_absindex(L, instIdx);
    lua_newuserdata(L, 0);
    const int proxyIdx = lua_gettop(L);

    lua_newtable(L);
    const int mtIdx = lua_gettop(L);

    lua_pushstring(L, ("__type"));
    lua_pushstring(L, ("Instance"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__original_target"));
    lua_pushvalue(L, instIdx);
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__index"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);
            ReadOriginalIndex(LS, realIdx, 2);
            const int resIdx = lua_gettop(LS);

            if (lua_isfunction(LS, resIdx))
            {
                PushUnhookedClosure(LS, resIdx);
                lua_pushcclosure(LS, OriginalMethodThunk, ("orig_method"), 1);
                return 1;
            }
            const char* tn = luaL_typename(LS, resIdx);
            if (tn && std::strcmp(tn, ("Instance")) == 0)
            {
                PushOriginalInstanceProxy(LS, resIdx);
                return 1;
            }
            return 1;
        },
        ("orig_inst_index"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__namecall"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            const char* method = lua_namecallatom(LS, nullptr);
            if (!method)
                luaL_error(LS, ("missing namecall method"));

            const int nargs = lua_gettop(LS);
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);

            lua_pushstring(LS, method);
            const int keyIdx = lua_gettop(LS);
            ReadOriginalIndex(LS, realIdx, keyIdx);
            if (!lua_isfunction(LS, -1))
                luaL_error(LS, ("%s is not a valid member"), method);

            PushUnhookedClosure(LS, -1);
            lua_pushvalue(LS, realIdx);
            for (int i = 2; i <= nargs; ++i)
                lua_pushvalue(LS, i);
            lua_call(LS, nargs, LUA_MULTRET);
            return lua_gettop(LS) - (keyIdx + 1);
        },
        ("orig_inst_namecall"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__newindex"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);
            if (lua_getmetatable(LS, realIdx))
            {
                lua_rawgetfield(LS, -1, ("__newindex"));
                if (lua_isfunction(LS, -1))
                {
                    PushUnhookedClosure(LS, -1);
                    lua_pushvalue(LS, realIdx);
                    lua_pushvalue(LS, 2);
                    lua_pushvalue(LS, 3);
                    lua_call(LS, 3, 0);
                    return 0;
                }
            }
            lua_pushvalue(LS, 2);
            lua_pushvalue(LS, 3);
            lua_settable(LS, realIdx);
            return 0;
        },
        ("orig_inst_newindex"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__tostring"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            luaL_tolstring(LS, -1, nullptr);
            return 1;
        },
        ("orig_inst_tostring"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__eq"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            UnwrapOriginalTarget(LS, 2);
            lua_pushboolean(LS, lua_equal(LS, -2, -1) != 0);
            return 1;
        },
        ("orig_inst_eq"));
    lua_rawset(L, mtIdx);

    lua_setmetatable(L, proxyIdx);
}

static void PushOriginalTableProxy(lua_State* L, int tblIdx)
{
    tblIdx = lua_absindex(L, tblIdx);
    lua_newtable(L);
    const int proxyIdx = lua_gettop(L);

    lua_newtable(L);
    const int mtIdx = lua_gettop(L);

    lua_pushstring(L, ("__original_target"));
    lua_pushvalue(L, tblIdx);
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__index"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);
            lua_pushvalue(LS, 2);
            if (lua_rawget(LS, realIdx) != LUA_TNIL)
                return 1;
            lua_pop(LS, 1);
            ReadOriginalIndex(LS, realIdx, 2);
            return 1;
        },
        ("orig_tbl_index"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__newindex"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);
            if (lua_getmetatable(LS, realIdx))
            {
                lua_rawgetfield(LS, -1, ("__newindex"));
                if (lua_isfunction(LS, -1))
                {
                    PushUnhookedClosure(LS, -1);
                    lua_pushvalue(LS, realIdx);
                    lua_pushvalue(LS, 2);
                    lua_pushvalue(LS, 3);
                    lua_call(LS, 3, 0);
                    return 0;
                }
            }
            lua_pushvalue(LS, 2);
            lua_pushvalue(LS, 3);
            lua_rawset(LS, realIdx);
            return 0;
        },
        ("orig_tbl_newindex"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__call"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            const int nargs = lua_gettop(LS);
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);
            if (lua_getmetatable(LS, realIdx))
            {
                lua_rawgetfield(LS, -1, ("__call"));
                if (lua_isfunction(LS, -1))
                {
                    PushUnhookedClosure(LS, -1);
                    lua_pushvalue(LS, realIdx);
                    for (int i = 2; i <= nargs; ++i)
                        lua_pushvalue(LS, i);
                    lua_call(LS, nargs, LUA_MULTRET);
                    return lua_gettop(LS) - (realIdx + 2);
                }
            }
            luaL_error(LS, ("attempt to call a table value"));
            return 0;
        },
        ("orig_tbl_call"));
    lua_rawset(L, mtIdx);

    lua_setmetatable(L, proxyIdx);
}

int getoriginalenv(lua_State* L)
{
    if (lua_gettop(L) >= 1 && !lua_isnil(L, 1))
    {
        const int t = lua_type(L, 1);
        if (t == LUA_TTABLE)
        {
            PushOriginalTableProxy(L, 1);
            return 1;
        }
        const char* tn = luaL_typename(L, 1);
        if (t == LUA_TUSERDATA && tn && std::strcmp(tn, ("Instance")) == 0)
        {
            PushOriginalInstanceProxy(L, 1);
            return 1;
        }
        luaL_argerror(L, 1, ("expected table, Instance, or nil"));
    }

    if (g_originalEnvGlobal != L->global)
    {
        g_originalEnvRef = LUA_NOREF;
        g_originalEnvGlobal = L->global;
    }

    if (g_originalEnvRef == LUA_NOREF)
    {
        lua_State* RobloxState = L->global->mainthread;
        lua_rawcheckstack(L, 6);
        luaC_threadbarrier(L);
        luaC_threadbarrier(RobloxState);

        LuaTable* snap = luaH_clone(L, RobloxState->gt);
        sethvalue(L, L->top, snap);
        incr_top(L);
        const int snapIdx = lua_gettop(L);

        if (Shared::ExploitThread && Shared::ExploitThread->gt)
        {
            sethvalue(L, L->top, Shared::ExploitThread->gt);
            incr_top(L);
            const int genvIdx = lua_gettop(L);

            lua_pushnil(L);
            while (lua_next(L, genvIdx) != 0)
            {
                lua_pushvalue(L, -2);
                lua_pushvalue(L, -2);
                lua_rawset(L, snapIdx);
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
        }

        lua_getglobal(L, ("getoriginalenv"));
        if (!lua_isnil(L, -1))
        {
            lua_pushstring(L, ("getoriginalenv"));
            lua_pushvalue(L, -2);
            lua_rawset(L, snapIdx);
        }
        lua_pop(L, 1);

        std::unordered_set<LuaTable*> seenTables;
        seenTables.insert(snap);

        lua_pushnil(L);
        while (lua_next(L, snapIdx) != 0)
        {
            const int vtt = lua_type(L, -1);
            if (vtt == LUA_TFUNCTION || vtt == LUA_TTABLE)
            {
                const char* keyStr = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : nullptr;
                if (!keyStr || (std::strcmp(keyStr, "_G") != 0 && std::strcmp(keyStr, "shared") != 0))
                {
                    ProtectSnapshotValue(L, -1, seenTables);
                    lua_pushvalue(L, -2);
                    lua_pushvalue(L, -2);
                    lua_rawset(L, snapIdx);
                }
            }
            lua_pop(L, 1);
        }

        snap->readonly = 1;
        lua_pushvalue(L, snapIdx);
        g_originalEnvRef = lua_ref(L, -1);
        lua_pop(L, 2);
    }

    lua_getref(L, g_originalEnvRef);
    return 1;
}

static bool TValueContainsTarget(const TValue* val, const TValue* target)
{
    if (!val || !target)
        return false;
    if (ttisupval(val))
        val = upvalue(val)->v;
    return luaO_rawequalObj(val, target) != 0;
}

static int FindObjectReferencesImpl(lua_State* L)
{
    const TValue* target = luaA_toobject(L, 1);
    lua_newtable(L);
    const int resultIdx = lua_gettop(L);
    LuaTable* resultTable = hvalue(luaA_toobject(L, resultIdx));

    struct RefCtx
    {
        lua_State* L;
        const TValue* target;
        LuaTable* resultTable;
        int resultIdx;
        int outCount;
    } ctx{L, target, resultTable, resultIdx, 0};

    const size_t oldThreshold = L->global->GCthreshold;
    L->global->GCthreshold = SIZE_MAX;

    luaM_visitgco(L, &ctx,
                  [](void* rawCtx, lua_Page*, GCObject* obj) -> bool
                  {
                      auto* c = static_cast<RefCtx*>(rawCtx);
                      if (isdead(c->L->global, obj))
                          return false;

                      bool matches = false;
                      if (obj->gch.tt == LUA_TTABLE)
                      {
                          LuaTable* t = gco2h(obj);
                          if (t == c->resultTable)
                              return false;

                          for (int i = 0; i < t->sizearray && !matches; ++i)
                          {
                              if (TValueContainsTarget(&t->array[i], c->target))
                                  matches = true;
                          }
                          const int nodeCount = sizenode(t);
                          for (int i = 0; i < nodeCount && !matches; ++i)
                          {
                              const LuaNode* n = &t->node[i];
                              if (ttisnil(&n->val))
                                  continue;
                              if (TValueContainsTarget(&n->val, c->target))
                                  matches = true;
                          }
                          if (matches)
                          {
                              lua_rawcheckstack(c->L, 3);
                              luaC_threadbarrier(c->L);
                              lua_pushinteger(c->L, ++c->outCount);
                              sethvalue(c->L, c->L->top, t);
                              incr_top(c->L);
                              lua_rawset(c->L, c->resultIdx);
                          }
                      }
                      else if (obj->gch.tt == LUA_TFUNCTION)
                      {
                          Closure* cl = gco2cl(obj);
                          if (cl->isC)
                          {
                              for (int i = 0; i < cl->nupvalues && !matches; ++i)
                              {
                                  if (TValueContainsTarget(&cl->c.upvals[i], c->target))
                                      matches = true;
                              }
                          }
                          else
                          {
                              for (int i = 0; i < cl->nupvalues && !matches; ++i)
                              {
                                  if (TValueContainsTarget(&cl->l.uprefs[i], c->target))
                                      matches = true;
                              }
                          }
                          if (matches)
                          {
                              lua_rawcheckstack(c->L, 3);
                              luaC_threadbarrier(c->L);
                              lua_pushinteger(c->L, ++c->outCount);
                              setclvalue(c->L, c->L->top, cl);
                              incr_top(c->L);
                              lua_rawset(c->L, c->resultIdx);
                          }
                      }
                      return false;
                  });

    L->global->GCthreshold = oldThreshold;
    lua_pushvalue(L, resultIdx);
    return 1;
}

int getobjectreferences(lua_State* L)
{
    luaL_checkany(L, 1);
    return FindObjectReferencesImpl(L);
}

int getfunctionreferences(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    return FindObjectReferencesImpl(L);
}

static void RegisterMessageBoxGlobal(lua_State* L)
{
    static const char* const kMessageBoxLua = R"LUA(
local MessageBox = {}
MessageBox.Icons = {
    Error = 0x10,
    Question = 0x20,
    Warning = 0x30,
    Information = 0x40,
}

function MessageBox.new(options)
    options = typeof(options) == "table" and options or {}
    local shouldYield = options.Yield ~= false
    local duration = typeof(options.Duration) == "number" and options.Duration or nil
    local callbacks = {}
    if typeof(options.Callback) == "function" then
        table.insert(callbacks, options.Callback)
    end

    local closed = false
    local doneEvent = Instance.new("BindableEvent")
    local delayThread = nil

    local function resolve(choice)
        if closed then
            return
        end
        closed = true
        if delayThread then
            pcall(task.cancel, delayThread)
            delayThread = nil
        end
        for _, cb in ipairs(callbacks) do
            task.spawn(cb, choice)
        end
        doneEvent:Fire(choice)
    end

    local box = {}
    function box:OnChoice(fn)
        if typeof(fn) == "function" then
            table.insert(callbacks, fn)
        end
    end

    function box:Show()
        if closed then
            return nil
        end
        if duration and duration > 0 then
            delayThread = task.delay(duration, function()
                resolve("TimedOut")
            end)
        end
        if shouldYield then
            return doneEvent.Event:Wait()
        end
        return nil
    end

    function box:Close()
        resolve("ForceClosed")
    end

    return box
end

return MessageBox
)LUA";

    std::string bytecode = Execution::CompileScript(kMessageBoxLua);
    if (luau_load(L, "=MessageBox", bytecode.data(), bytecode.size(), 0) != LUA_OK)
    {
        lua_pop(L, 1);
        return;
    }
    if (Closure* cl = clvalue(luaA_toobject(L, -1)))
        if (cl && cl->l.p)
            task_scheduler::SetProtoCapabilities(cl->l.p, &MaxCapabilities);

    if (lua_pcall(L, 0, 1, 0) == LUA_OK)
        lua_setglobal(L, "MessageBox");
    else
        lua_pop(L, 1);
}

void register_lib(lua_State* L)
{
    Environment->make_global(L, ("getgenv"), getgenv, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("decompile"), decompile, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("saveinstance"), saveinstance, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("identifyexecutor"), identifyexecutor, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getexecutorname"), getexecutorname, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getexecutorversion"), getexecutorversion, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("get_process_identifier"), get_process_identifier, Miscellaneous::funcnameinc++);
    Environment->make_aliases(L, setthreadidentity, Miscellaneous::funcnameinc,
                              {("setthreadidentity"), ("set_thread_identity"), ("setidentity"), ("setthreadcontext")});
    Environment->make_aliases(L, getthreadidentity, Miscellaneous::funcnameinc,
                              {("getthreadidentity"), ("get_thread_identity"), ("getidentity"), ("getthreadcontext")});
    Environment->make_global(L, ("setfpscap"), setfpscap, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getfpscap"), getfpscap, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("setfflag"), setfflag, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getfflag"), getfflag, Miscellaneous::funcnameinc++);
    Environment->make_aliases(L, getfflagtype, Miscellaneous::funcnameinc, {("getfflagtype"), ("getfastflagtype")});
    Environment->make_global(L, ("GetObjects"), GetObjects, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getobjects"), getobjects, Miscellaneous::funcnameinc++);
    Environment->make_aliases(L, queueonteleport, Miscellaneous::funcnameinc,
                              {("queueonteleport"), ("queue_on_teleport"), ("queueteleport")});
    Environment->make_aliases(L, clearteleportqueue, Miscellaneous::funcnameinc,
                              {("clearteleportqueue"), ("clear_teleport_queue"), ("clearqueueonteleport")});
    Environment->make_aliases(L, gethui, Miscellaneous::funcnameinc,
                              {("gethui"), ("get_hidden_ui"), ("get_hidden_gui")});
    Environment->make_global(L, ("getoriginalenv"), getoriginalenv, Miscellaneous::funcnameinc++);
    lua_getglobal(L, ("getoriginalenv"));
    if (lua_isfunction(L, -1))
        Closures::ProtectedClosures.insert(clvalue(luaA_toobject(L, -1)));
    lua_pop(L, 1);

    Environment->make_global(L, ("getobjectreferences"), getobjectreferences, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getfunctionreferences"), getfunctionreferences, Miscellaneous::funcnameinc++);
    RegisterMessageBoxGlobal(L);

    // Prewarm the local decompiler server off-thread so the first decompile() call
    // does not pay for process spawn + server bind. Detached: it must never block
    // or outlive teardown. A 150 ms probe is cheap and the server ignores GET /.
    std::thread(
        []()
        {
            if (Tovek::DecompilerPath().empty())
                return;
            cpr::Response probe = cpr::Get(cpr::Url{ModuleInfo::DecompilerProbeUrl}, cpr::Timeout{150});
            if (probe.status_code == 0)
            {
                std::wstring err;
                Tovek::LaunchServer(err);
            }
        })
        .detach();
}

void ResetLibraryState()
{
    g_genvProxyRef = LUA_NOREF;
    g_genvProxyGlobal = nullptr;
    g_genvProxyGt = nullptr;
    g_originalEnvRef = LUA_NOREF;
    g_originalEnvGlobal = nullptr;
}
} // namespace Miscellaneous
