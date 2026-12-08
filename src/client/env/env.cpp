#include "client/env/env.hpp"

#include "client/env/hooks/hooks.hpp"
#include "client/env/libs/drawing/helpers/immediate.hpp"
#include "core/diagnostics/log.hpp"
#include "core/features/feature_gates.hpp"
#include "core/globals.hpp"
#include "core/roblox/offsets/update.hpp"
#include "handler/tp_handler.hpp"
#include "utils/utils.hpp"

#include <cstring>

// Global EnvironmentAPI instance
EnvironmentAPI _g_Environment;
EnvironmentAPI* Environment = &_g_Environment;
void EnvironmentAPI::TrackClosure(Closure* c)
{
    if (!c)
        return;
    {
        std::unique_lock<std::shared_mutex> lk(Shared::ExecutorClosuresMutex);
        Shared::ExecutorClosures.insert(c);
    }
    if (c->isC && c->c.f)
    {
        std::unique_lock<std::shared_mutex> lk(c_functions_mutex);
        c_functions.insert(c->c.f);
    }
}

bool EnvironmentAPI::IsTrackedCFunction(lua_CFunction f)
{
    if (!f)
        return false;
    std::shared_lock<std::shared_mutex> lk(c_functions_mutex);
    return c_functions.contains(f);
}
static void PushNativeFunction(lua_State* L, lua_CFunction func, const char* debugname)
{
    lua_pushcclosure(L, func, debugname, 0);

    // Native exports use thread globals through the API, not their own
    // environment. Keep that metadata separate from both script sandboxes
    // and the mutable client globals.
    lua_newtable(L);
    lua_setfenv(L, -2);
}
void EnvironmentAPI::make_global(lua_State* L, const char* name, lua_CFunction func, int id)
{
    PushNativeFunction(L, func, name);
    TrackClosure(clvalue(index2addr(L, -1)));
    lua_setglobal(L, name);
}
void EnvironmentAPI::make_table_function(lua_State* L, const char* name, lua_CFunction func, int id)
{
    PushNativeFunction(L, func, name);
    TrackClosure(clvalue(index2addr(L, -1)));
    lua_setfield(L, -2, name);
}
// Signal and other environment libraries used to be assigned through
// getgenv(), which now returns the calling script's sandbox. Write them into
// the executor's shared globals so every script sees the same library.

// Scoped ScriptContext require bypass: enabled only while one of our own
// scripts is inside require(), so the client-wide byte reads clear to
// integrity scanners between calls.
static int SetRequireBypass(lua_State* L)
{
    const bool Enable = lua_toboolean(L, 1) != 0;
    const uintptr_t ScriptContext = task_scheduler::GetScriptContext(Shared::LastDataModel);
    if (ScriptContext)
        *reinterpret_cast<BOOLEAN*>(ScriptContext + Offsets::ExtraSpace::RequireBypass) = Enable ? TRUE : FALSE;
    return 0;
}
static int SetSharedGlobal(lua_State* L)
{
    const char* Name = luaL_checkstring(L, 1);
    lua_State* Owner = Shared::ExploitThread;
    if (!Owner || !Owner->gt || Owner->global != L->global)
        return 0;
    lua_pushvalue(Owner, LUA_GLOBALSINDEX);
    lua_xmove(Owner, L, 1);
    lua_pushvalue(L, 2);
    lua_setfield(L, -2, Name);
    lua_pop(L, 1);
    return 0;
}
void EnvironmentAPI::make_aliases(lua_State* L, lua_CFunction func, int id, std::initializer_list<const char*> aliases)
{
    for (const char* alias : aliases)
    {
        PushNativeFunction(L, func, alias);
        TrackClosure(clvalue(index2addr(L, -1)));
        lua_setglobal(L, alias);
    }
}
void EnvironmentAPI::ResetState()
{
    {
        std::unique_lock<std::shared_mutex> lk(Shared::ExecutorClosuresMutex);
        Shared::ExecutorClosures.clear();
    }
    function_array.clear();
    {
        std::unique_lock<std::shared_mutex> lk(c_functions_mutex);
        c_functions.clear();
    }
    {
        std::lock_guard<std::mutex> lock(Shared::YieldQueueMutex);
        std::queue<std::function<void()>> empty;
        Shared::YieldQueue.swap(empty);
    }
    {
        std::lock_guard<std::mutex> lock(Shared::ExecutionRequestsMutex);
        Shared::ExecutionRequests.clear();
    }
    DrawingImmediate::ClearAll();
}

#include "client/env/libs/actor/actor.hpp"
#include "client/env/libs/bit/bit.hpp"
#include "client/env/libs/cache/cache.hpp"
#include "client/env/libs/closures/closures.hpp"
#include "client/env/libs/crypt/crypt.hpp"
#include "client/env/libs/debug/debug.hpp"
#include "client/env/libs/drawing/drawing.hpp"
#include "client/env/libs/drawing/helpers/immediate.hpp"
#include "client/env/libs/file_dialog/file_dialog.hpp"
#include "client/env/libs/filesystem/filesystem.hpp"
#include "client/env/libs/http/http.hpp"
#include "client/env/libs/input/input.hpp"
#include "client/env/libs/instance/instance.hpp"
#include "client/env/libs/lua_state_proxy/lua_state_proxy.hpp"
#include "client/env/libs/metatable/metatable.hpp"
#include "client/env/libs/misc/misc.hpp"
#include "client/env/libs/oth/oth.hpp"
#include "client/env/libs/raknet/raknet.hpp"
#include "client/env/libs/rconsole/rconsole.hpp"
#include "client/env/libs/reflection/reflection.hpp"
#include "client/env/libs/regex/regex.hpp"
#include "client/env/libs/script/script.hpp"
#include "client/env/libs/signals/signals.hpp"
#include "client/env/libs/websocket/websocket.hpp"

#define LuaState L
namespace module::core::environment
{
namespace Bit = ::Bit;
namespace Cache = ::Cache;
namespace Closures = ::Closures;
namespace Crypt = ::Crypt;
namespace Debug = ::Debug;
namespace Drawing = ::Drawing;
namespace DrawingImmediate = ::DrawingImmediate;
namespace FileDialog = ::FileDialog;
namespace Filesystem = ::Filesystem;
namespace Input = ::Input;
namespace Instance = ::Instance;
namespace LuaStateProxy = ::LuaStateProxy;
namespace Metatable = ::Metatable;
namespace Miscellaneous = ::Miscellaneous;
namespace Oth = ::Oth;
namespace Raknet = ::Raknet;
namespace RConsole = ::RConsole;
namespace Reflection = ::Reflection;
namespace Regex = ::Regex;
namespace Script = ::Script;
namespace Signals = ::Signals;
namespace Websocket = ::Websocket;
namespace Actor = ::Actor;
} // namespace module::core::environment
LUAU_FASTFLAG(LuauCIProto)
void ApplyLuauFlags()
{
    // The dump marks its FFlags read-only, so writing is only legal when the
    // vendored Luau was built with writable flags.
#if defined(LUAU_FFLAG_WRITABLE)
    FFlag::LuauCIProto.value = true;
#endif
}
// Client Luau FFlag mirror
LUAU_FASTFLAG(LuauBufferCage)
LUAU_FASTFLAG(LuauBufferSweep)
LUAU_FASTFLAG(LuauCageSplitData)
LUAU_FASTFLAG(LuauCoroutineFinally)
LUAU_FASTFLAG(LuauGcTraceUdata)
LUAU_FASTFLAG(LuauIsYieldableSimplify)
LUAU_FASTFLAG(LuauLoadExplicitGcDisable)
LUAU_FASTFLAG(LuauPcallErrorContinuationReentry)
LUAU_FASTFLAG(LuauPromoteProto)
LUAU_FASTFLAG(LuauRuntimeFeedback)
LUAU_FASTFLAG(LuauSaltedInterningTable)
LUAU_FASTFLAG(LuauSandboxFreezesVectorMetatable)
LUAU_FASTFLAG(LuauSkipDebugLocked)
LUAU_FASTFLAG(DebugLuauBufferVectorLibrary)
LUAU_FASTFLAG(DebugLuauUserDefinedClassesRuntime)
LUAU_FASTFLAG(FixMathNoisePrecision)
LUAU_DYNAMIC_FASTFLAG(LuauGcHeapShrinkFix)
LUAU_DYNAMIC_FASTFLAG(LuauOptimizeStringGsub)
LUAU_DYNAMIC_FASTFLAG(LuauOptimizeStringSplit)
LUAU_FASTINT(LuauInlineHitsThreshold)
namespace
{
enum class ClientFlagKind
{
    Unknown,
    Boolean,
    Integer,
};
// Small POD-only readers: MSVC forbids __try in functions that need object	// unwinding, so nothing here may hold a
// std::string or other RAII type.
bool SafeReadFlag(uintptr_t Address, void* Out, size_t Size)
{
    if (!Address || !Out || !Size)
        return false;
    MEMORY_BASIC_INFORMATION Info{};
    if (VirtualQuery(reinterpret_cast<void*>(Address), &Info, sizeof(Info)) == 0)
        return false;
    if (Info.State != MEM_COMMIT || (Info.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    __try
    {
        memcpy(Out, reinterpret_cast<void*>(Address), Size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}
// The registry stores each flag name as an MSVC std::string at NodeKey.
bool ReadFlagKey(uintptr_t Node, char* Out, size_t OutSize)
{
    if (!Out || OutSize < 2)
        return false;
    const uintptr_t Key = Node + ClientOffsets::Flags::Reg::NodeKey;
    size_t Size = 0;
    size_t Capacity = 0;
    if (!SafeReadFlag(Key + 16, &Size, sizeof(Size)) || !SafeReadFlag(Key + 24, &Capacity, sizeof(Capacity)))
        return false;
    if (Size == 0 || Size >= OutSize || Size > 0x10000 || Capacity > 0x10000 || Size > Capacity)
        return false;
    uintptr_t Data = Key;
    if (Capacity >= 16 && (!SafeReadFlag(Key, &Data, sizeof(Data)) || !Data))
        return false;
    if (!SafeReadFlag(Data, Out, Size))
        return false;
    Out[Size] = '\0';
    return true;
}
// Walks the client's FFlag registry (the same structure getfflag reads) and
// resolves a flag name to the address of its value storage.
uintptr_t FindClientFlagStorage(const char* Name, ClientFlagKind& Kind)
{
    Kind = ClientFlagKind::Unknown;
    const size_t NameLength = strlen(Name);
    uintptr_t IndirectRegistry = 0;
    SafeReadFlag(ClientOffsets::Flags::Registry, &IndirectRegistry, sizeof(IndirectRegistry));
    const uintptr_t Registries[2] = {ClientOffsets::Flags::Registry, IndirectRegistry};
    for (uintptr_t Registry : Registries)
    {
        uintptr_t Head = 0;
        if (!Registry || !SafeReadFlag(Registry + ClientOffsets::Flags::Reg::ListHead, &Head, sizeof(Head)) || !Head)
            continue;
        uintptr_t Node = 0;
        if (!SafeReadFlag(Head + ClientOffsets::Flags::Reg::NodeNext, &Node, sizeof(Node)))
            continue;
        for (size_t Step = 0; Node && Node != Head && Step < ClientOffsets::Flags::Reg::MaxFlags; ++Step)
        {
            char Key[128]{};
            if (ReadFlagKey(Node, Key, sizeof(Key)) && strncmp(Key, Name, NameLength + 1) == 0)
            {
                uintptr_t Entry = 0;
                uintptr_t Storage = 0;
                uintptr_t Vtable = 0;
                if (!SafeReadFlag(Node + ClientOffsets::Flags::Reg::NodeEntry, &Entry, sizeof(Entry)) || !Entry)
                    return 0;
                if (!SafeReadFlag(Entry, &Vtable, sizeof(Vtable)))
                    return 0;
                if (!SafeReadFlag(Entry + ClientOffsets::Flags::Reg::EntryStorage, &Storage, sizeof(Storage)) ||
                    !Storage)
                    return 0;
                if (Vtable == ClientOffsets::Flags::ValueGetSetBoolVftable ||
                    Vtable == ClientOffsets::Flags::ValueGetSetDynamicBoolVftable)
                    Kind = ClientFlagKind::Boolean;
                else if (Vtable == ClientOffsets::Flags::ValueGetSetIntVftable ||
                         Vtable == ClientOffsets::Flags::ValueGetSetDynamicIntVftable)
                    Kind = ClientFlagKind::Integer;
                return Storage;
            }
            uintptr_t Next = 0;
            if (!SafeReadFlag(Node + ClientOffsets::Flags::Reg::NodeNext, &Next, sizeof(Next)) || Next == Node)
                break;
            Node = Next;
        }
    }
    return 0;
}
} // namespace
// Direct flag storage in the client image. The registry scan below cannot
// see every flag (some are optimised out of the FFlag registry), so the VM-
// critical ones are read from their storage bytes instead.
namespace LuauClientFlags
{
static uintptr_t SaltedInterningTable = REBASE(0x82d8270);
static uintptr_t BufferCage = REBASE(0x82d7400);
static uintptr_t IsYieldableSimplify = REBASE(0x82d73c0);
static uintptr_t LoadExplicitGcDisable = REBASE(0x82d74a0);
static uintptr_t GcTraceUdata = REBASE(0x82d7460);
static uintptr_t RuntimeFeedback = REBASE(0x82d7440);
static uintptr_t GcHeapShrinkFix = REBASE(0x82d7420);
} // namespace LuauClientFlags

static bool ReadLuauClientFlag(uintptr_t Address)
{
    __try
    {
        return *reinterpret_cast<const std::uint8_t*>(Address) != 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

void SyncClientLuauFlags()
{
    static bool AlreadySynced = false;
    if (AlreadySynced)
        return;
    AlreadySynced = true;

    FFlag::LuauSaltedInterningTable.value = ReadLuauClientFlag(LuauClientFlags::SaltedInterningTable);
    FFlag::LuauBufferCage.value = ReadLuauClientFlag(LuauClientFlags::BufferCage);
    FFlag::LuauIsYieldableSimplify.value = ReadLuauClientFlag(LuauClientFlags::IsYieldableSimplify);
    FFlag::LuauLoadExplicitGcDisable.value = ReadLuauClientFlag(LuauClientFlags::LoadExplicitGcDisable);
    FFlag::LuauGcTraceUdata.value = ReadLuauClientFlag(LuauClientFlags::GcTraceUdata);
    FFlag::LuauRuntimeFeedback.value = ReadLuauClientFlag(LuauClientFlags::RuntimeFeedback);
    DFFlag::LuauGcHeapShrinkFix.value = ReadLuauClientFlag(LuauClientFlags::GcHeapShrinkFix);

    LOGF("Environment",
         "Luau VM flags: salted=%d buffcage=%d yieldable=%d gcdisable=%d gcudata=%d feedback=%d gcshrink=%d",
         FFlag::LuauSaltedInterningTable.value ? 1 : 0, FFlag::LuauBufferCage.value ? 1 : 0,
         FFlag::LuauIsYieldableSimplify.value ? 1 : 0, FFlag::LuauLoadExplicitGcDisable.value ? 1 : 0,
         FFlag::LuauGcTraceUdata.value ? 1 : 0, FFlag::LuauRuntimeFeedback.value ? 1 : 0,
         DFFlag::LuauGcHeapShrinkFix.value ? 1 : 0);

    struct BoolFlagBinding
    {
        const char* Name;
        Luau::FValue<bool>* Local;
    };
    struct IntFlagBinding
    {
        const char* Name;
        Luau::FValue<int>* Local;
    };
    static const BoolFlagBinding kBoolFlags[] = {
        {"LuauPcallErrorContinuationReentry", &FFlag::LuauPcallErrorContinuationReentry},
        {"LuauPromoteProto", &FFlag::LuauPromoteProto},
        {"LuauSandboxFreezesVectorMetatable", &FFlag::LuauSandboxFreezesVectorMetatable},
        {"LuauSkipDebugLocked", &FFlag::LuauSkipDebugLocked},
        {"DebugLuauBufferVectorLibrary", &FFlag::DebugLuauBufferVectorLibrary},
        {"DebugLuauUserDefinedClassesRuntime", &FFlag::DebugLuauUserDefinedClassesRuntime},
        {"FixMathNoisePrecision", &FFlag::FixMathNoisePrecision},
        {"LuauOptimizeStringGsub", &DFFlag::LuauOptimizeStringGsub},
        {"LuauOptimizeStringSplit", &DFFlag::LuauOptimizeStringSplit},

    };
    static const IntFlagBinding kIntFlags[] = {
        {"LuauInlineHitsThreshold", &FInt::LuauInlineHitsThreshold},

    };

    int Matched = 0;
    int Changed = 0;
    int Missing = 0;
    for (const BoolFlagBinding& Binding : kBoolFlags)
    {
        ClientFlagKind Kind = ClientFlagKind::Unknown;
        const uintptr_t Storage = FindClientFlagStorage(Binding.Name, Kind);
        unsigned char ClientValue = 0;
        if (Kind != ClientFlagKind::Boolean || !SafeReadFlag(Storage, &ClientValue, sizeof(ClientValue)))
        {
            ++Missing;
            continue;
        }
        ++Matched;
        const bool ClientBool = ClientValue != 0;
        if (Binding.Local->value != ClientBool)
        {
            ++Changed;
            Binding.Local->value = ClientBool;
        }
    }
    for (const IntFlagBinding& Binding : kIntFlags)
    {
        ClientFlagKind Kind = ClientFlagKind::Unknown;
        const uintptr_t Storage = FindClientFlagStorage(Binding.Name, Kind);
        int ClientValue = 0;
        if (Kind != ClientFlagKind::Integer || !SafeReadFlag(Storage, &ClientValue, sizeof(ClientValue)))
        {
            ++Missing;
            continue;
        }
        ++Matched;
        if (Binding.Local->value != ClientValue)
        {
            ++Changed;
            Binding.Local->value = ClientValue;
        }
    }
    LOGF("Environment", "Luau flags: %d matched, %d changed, %d unavailable", Matched, Changed, Missing);
}

struct InstanceFastPathInfo
{
    int Tag = -1;
    void* Index = nullptr;
    void* NewIndex = nullptr;
    void* Namecall = nullptr;
    bool Cleared = false;
    unsigned long FaultCode = 0;
};
// POD-only helper: MSVC forbids C++ unwinding in a function that uses __try.
static void ClearInstanceFastPathsImpl(lua_State* L, InstanceFastPathInfo* Info)
{
    lua_getglobal(L, "game");
    Info->Tag = lua_userdatatag(L, -1);
    lua_pop(L, 1);
    if (Info->Tag < 0 || Info->Tag >= UTAG_INTERNAL_LIMIT)
        return;
    __try
    {

        // Keep the VM's rooted metamethod values and native property paths.
        // Instance method calls need metatable dispatch for explicit hooks.
        auto& direct = L->global->udatadirect[Info->Tag];
        Info->Index = reinterpret_cast<void*>(direct.index);
        Info->NewIndex = reinterpret_cast<void*>(direct.newindex);
        Info->Namecall = reinterpret_cast<void*>(direct.namecall);
        direct.index = nullptr;
        direct.newindex = nullptr;
        direct.namecall = nullptr;
        Info->Cleared = true;
    }
    __except ((Info->FaultCode = GetExceptionCode()), EXCEPTION_EXECUTE_HANDLER)
    {
    }
}
static void ClearInstanceFastPaths(lua_State* L)
{
    InstanceFastPathInfo Info{};
    ClearInstanceFastPathsImpl(L, &Info);
    LOGF("Environment", "ClearInstanceFastPaths: game tag=%d (limit=%d)", Info.Tag, UTAG_INTERNAL_LIMIT);
    if (Info.FaultCode)
        LOGF("Environment", "ClearInstanceFastPaths: faulted 0x%08lX", Info.FaultCode);
    else if (Info.Cleared)
        LOGF("Environment", "ClearInstanceFastPaths: cleared tag %d index=%p newindex=%p namecall=%p", Info.Tag,
             Info.Index, Info.NewIndex, Info.Namecall);
}
// twice (writefile and write_file, mouse1click and mouse1_click). Scripts written against those names simply fail here,
// so each existing global is mirrored under its snake_case spelling.
static void RegisterSnakeCaseAliases(lua_State* L)
{
    static const char* kAliases[][2] = {
        {"append_file", "appendfile"},
        {"append_file_async", "appendfileasync"},
        {"can_signal_replicate", "cansignalreplicate"},
        {"check_caller", "checkcaller"},
        {"check_closure", "checkclosure"},
        {"check_parallel", "checkparallel"},
        {"clone_ref", "cloneref"},
        {"clone_reference", "clonereference"},
        {"compare_function", "comparefunction"},
        {"compare_functions", "comparefunctions"},
        {"compare_instances", "compareinstances"},
        {"del_file", "delfile"},
        {"del_folder", "delfolder"},
        {"do_file", "dofile"},
        {"filter_gc", "filtergc"},
        {"fire_click_detector", "fireclickdetector"},
        {"fire_proximity_prompt", "fireproximityprompt"},
        {"fire_signal", "firesignal"},
        {"fire_touch_interest", "firetouchinterest"},
        {"get_actor_states", "getactorstates"},
        {"get_all_threads", "getallthreads"},
        {"get_calling_script", "getcallingscript"},
        {"get_connections", "getconnections"},
        {"get_custom_asset", "getcustomasset"},
        {"get_executor_name", "getexecutorname"},
        {"get_executor_version", "getexecutorversion"},
        {"get_fps_cap", "getfpscap"},
        {"get_function_hash", "getfunctionhash"},
        {"get_gc", "getgc"},
        {"get_hui", "gethui"},
        {"get_hwid", "gethwid"},
        {"get_instances", "getinstances"},
        {"get_loaded_modules", "getloadedmodules"},
        {"get_menv", "getmenv"},
        {"get_metafield", "getmetafield"},
        {"get_namecall_method", "getnamecallmethod"},
        {"get_nil_instances", "getnilinstances"},
        {"get_raw_metatable", "getrawmetatable"},
        {"get_reg", "getreg"},
        {"get_render_stepped_list", "getrendersteppedlist"},
        {"get_running_scripts", "getrunningscripts"},
        {"get_script_bytecode", "getscriptbytecode"},
        {"get_script_closure", "getscriptclosure"},
        {"get_script_from_thread", "getscriptfromthread"},
        {"get_script_function", "getscriptfunction"},
        {"get_script_globals", "getscriptglobals"},
        {"get_script_hash", "getscripthash"},
        {"get_script_thread", "getscriptthread"},
        {"get_scripts", "getscripts"},
        {"get_senv", "getsenv"},
        {"get_signal_arguments", "getsignalarguments"},
        {"get_signal_arguments_info", "getsignalargumentsinfo"},
        {"get_signal_whitelist", "getsignalwhitelist"},
        {"get_simulation_radius", "getsimulationradius"},
        {"get_tenv", "gettenv"},
        {"get_thread_context", "getthreadcontext"},
        {"has_metafield", "hasmetafield"},
        {"has_metatable", "hasmetatable"},
        {"hook_func", "hookfunc"},
        {"hook_meta_method", "hookmetamethod"},
        {"hook_metamethod", "hookmetamethod"},
        {"hook_signal", "hooksignal"},
        {"identify_executor", "identifyexecutor"},
        {"is_c_closure", "iscclosure"},
        {"is_cclosure", "iscclosure"},
        {"is_executor_closure", "isexecutorclosure"},
        {"is_executor_function", "isexecutorfunction"},
        {"is_file", "isfile"},
        {"is_folder", "isfolder"},
        {"is_function_hooked", "isfunctionhooked"},
        {"is_game_active", "isgameactive"},
        {"is_hidden_stack", "ishiddenstack"},
        {"is_l_closure", "islclosure"},
        {"is_lclosure", "islclosure"},
        {"is_network_owner", "isnetworkowner"},
        {"is_new_c_closure", "isnewcclosure"},
        {"is_newc_closure", "isnewcclosure"},
        {"is_newcclosure", "isnewcclosure"},
        {"is_our_closure", "isourclosure"},
        {"is_parallel", "isparallel"},
        {"is_rbx_active", "isrbxactive"},
        {"is_readonly", "isreadonly"},
        {"is_untouched", "isuntouched"},
        {"is_valid_level", "isvalidlevel"},
        {"key_click", "keyclick"},
        {"key_press", "keypress"},
        {"key_release", "keyrelease"},
        {"list_files", "listfiles"},
        {"load_file", "loadfile"},
        {"load_file_async", "loadfileasync"},
        {"lz4_compress", "lz4compress"},
        {"lz4_decompress", "lz4decompress"},
        {"make_folder", "makefolder"},
        {"make_readonly", "makereadonly"},
        {"make_writeable", "makewriteable"},
        {"message_box", "messagebox"},
        {"mouse1_click", "mouse1click"},
        {"mouse1_press", "mouse1press"},
        {"mouse1_release", "mouse1release"},
        {"mouse2_click", "mouse2click"},
        {"mouse2_press", "mouse2press"},
        {"mouse2_release", "mouse2release"},
        {"mouse_move_abs", "mousemoveabs"},
        {"mouse_move_rel", "mousemoverel"},
        {"mouse_scroll", "mousescroll"},
        {"new_c_closure", "newcclosure"},
        {"new_cclosure", "newcclosure"},
        {"read_file", "readfile"},
        {"read_file_async", "readfileasync"},
        {"replace_closure", "replaceclosure"},
        {"replicate_signal", "replicatesignal"},
        {"restore_func", "restorefunc"},
        {"restore_function", "restorefunction"},
        {"save_instance", "saveinstance"},
        {"set_clipboard", "setclipboard"},
        {"set_fps_cap", "setfpscap"},
        {"set_hidden_stack", "sethiddenstack"},
        {"set_namecall_method", "setnamecallmethod"},
        {"set_raw_metatable", "setrawmetatable"},
        {"set_rbx_clipboard", "setrbxclipboard"},
        {"set_readonly", "setreadonly"},
        {"set_simulation_radius", "setsimulationradius"},
        {"set_thread_context", "setthreadcontext"},
        {"set_untouched", "setuntouched"},
        {"write_file", "writefile"},
        {"write_file_async", "writefileasync"},
    };
    for (const auto& alias : kAliases)
    {
        lua_getglobal(L, alias[1]);
        if (lua_isnil(L, -1))
        {
            lua_pop(L, 1);
            continue;
        }
        lua_setglobal(L, alias[0]);
    }
}
// The sandbox proxy created by luaL_sandboxthread only reaches the client's
// globals through its __index metatable. Copying the keys over makes the
// executor environment independent of that chain (and survives hashing
/// atom differences between our VM build and the client's).
int EnvironmentAPI::ImportClientGlobals(lua_State* L, LuaTable* Source)
{
    if (!L || !Source || L->gt == Source)
        return 0;
    luaC_threadbarrier(L);
    lua_checkstack(L, 4);

    // Push the real client global table: LUA_GLOBALSINDEX is the proxy now.
    sethvalue(L, L->top, Source);
    L->top++;
    int Imported = 0;
    int Skipped = 0;
    lua_pushnil(L);
    while (lua_next(L, -2) != 0)
    {

        // stack: source, key, value
        const char* KeyName = (lua_type(L, -2) == LUA_TSTRING) ? lua_tostring(L, -2) : nullptr;
        const bool Excluded =
            KeyName && (strcmp(KeyName, "_G") == 0 || strcmp(KeyName, "_ENV") == 0 || strcmp(KeyName, "script") == 0);
        const bool ValueIsSource =
            (lua_type(L, -1) == LUA_TTABLE) && (lua_topointer(L, -1) == reinterpret_cast<const void*>(Source));
        lua_pushvalue(L, -2);
        const int ExistingType = lua_rawget(L, LUA_GLOBALSINDEX);
        if (ExistingType == LUA_TNIL && !Excluded && !ValueIsSource)
        {
            lua_pop(L, 1);

            // drop nil result
            lua_pushvalue(L, -2);

            // key
            lua_insert(L, -2);

            // key, value
            lua_rawset(L, LUA_GLOBALSINDEX);
            Imported++;
        }
        else
        {
            lua_pop(L, 2);

            // drop result and value, keep key for lua_next
            Skipped++;
        }
    }
    lua_pop(L, 1);

    // drop source table
    LOGF("Environment", "Imported %d client global(s) into executor proxy (skipped %d)", Imported, Skipped);
    return Imported;
}
void EnvironmentAPI::initalizeEnvironment(lua_State* L)
{
    SyncClientLuauFlags();
    LOGF("Environment", "initalizeEnvironment stage=%d (fastpaths=%d hooks=%d)", Shared::InitStage,
         Shared::InitStage >= 5 ? 1 : 0, Shared::InitStage >= 6 ? 1 : 0);
    if (Shared::InitStage >= 5)
        ClearInstanceFastPaths(L);
    Closures::ResetLibraryState();
    Signals::ResetLibraryState();
    Reflection::ResetLibraryState();
    Oth::ResetLibrary();
    Websocket::teardown();
    Shared::RobloxPcallRef = LUA_NOREF;
    lua_getglobal(L, "pcall");
    if (lua_isfunction(L, -1))
        Shared::RobloxPcallRef = lua_ref(L, -1);
    lua_pop(L, 1);
    ResetState();
    module::core::environment::c_http::register_lib(LuaState);
    module::core::environment::Crypt::register_lib(LuaState);
    module::core::environment::Input::register_lib(LuaState);
    module::core::environment::Debug::register_lib(LuaState);
    module::core::environment::Cache::register_lib(LuaState);
    module::core::environment::Signals::register_lib(LuaState);
    module::core::environment::Script::register_lib(LuaState);
    module::core::environment::Drawing::register_lib(LuaState);
    module::core::environment::Closures::register_lib(LuaState);
    module::core::environment::Instance::register_lib(LuaState);
    module::core::environment::Metatable::register_lib(LuaState);
    module::core::environment::Filesystem::register_lib(LuaState);
    module::core::environment::Miscellaneous::register_lib(LuaState);
    LOGF("Environment", "initalizeEnvironment: Miscellaneous done");
    module::core::environment::Regex::register_lib(LuaState);
    module::core::environment::FileDialog::register_lib(LuaState);
    module::core::environment::Bit::register_lib(LuaState);
    module::core::environment::Reflection::register_lib(LuaState);
    if (FeatureGates::Oth())
        module::core::environment::Oth::register_lib(LuaState);
    if (FeatureGates::Raknet())
        module::core::environment::Raknet::register_lib(LuaState);
    module::core::environment::DrawingImmediate::register_lib(LuaState);
    module::core::environment::LuaStateProxy::register_lib(LuaState);
    module::core::environment::Actor::register_lib(LuaState);
    module::core::environment::RConsole::register_lib(LuaState);
    module::core::environment::Websocket::register_lib(LuaState);
    if (Shared::InitStage >= 6)
        initialize_hooks(LuaState);
    else
        LOGF("Environment", "initialize_hooks skipped (stage %d)", Shared::InitStage);
    LOGF("Environment", "initalizeEnvironment: hooks done");
    lua_pushvalue(L, LUA_GLOBALSINDEX);
    lua_setglobal(L, ("_G"));
    lua_newtable(L);
    lua_setglobal(L, ("shared"));
    lua_pushcclosure(L, SetSharedGlobal, ("__orion_set_shared"), 0);
    lua_setglobal(L, ("__orion_set_shared"));
    lua_pushcclosure(L, SetRequireBypass, ("__orion_require_bypass"), 0);
    lua_setglobal(L, ("__orion_require_bypass"));

    // Signal library (Lua bootstrap)
    std::string signal = R"LUA(local Signal = {}
Signal.__index = Signal

function Signal.new()
    local self = setmetatable({}, Signal)
    self._connections = {}
    return self
end

function Signal:Connect(callback)
    if type(callback) ~= "function" then
        error("Signal:Connect expects a function", 2)
    end

    local connections = self._connections
    local conn = {
        Connected = true,
        _connected = true,
        _callback = callback,
        _signal = self,
    }

    local function disconnect()
        if not conn.Connected then
            return
        end
        conn.Connected = false
        conn._connected = false
        for i = #connections, 1, -1 do
            if connections[i] == conn then
                table.remove(connections, i)
                break
            end
        end
    end

    conn.Disconnect = disconnect
    conn.Destroy = disconnect
    table.insert(connections, conn)
    return conn
end

function Signal:Once(callback)
    if type(callback) ~= "function" then
        error("Signal:Once expects a function", 2)
    end

    local conn
    conn = self:Connect(function(...)
        if conn then
            conn:Disconnect()
        end
        callback(...)
    end)
    return conn
end

function Signal:Fire(...)
    local snapshot = table.clone(self._connections)
    for i = 1, #snapshot do
        local conn = snapshot[i]
        if conn.Connected then
            task.spawn(conn._callback, ...)
        end
    end
end

function Signal:Wait()
    local thread = coroutine.running()
    local conn
    conn = self:Connect(function(...)
        if conn then
            conn:Disconnect()
        end
        if coroutine.status(thread) == "suspended" then
            task.spawn(thread, ...)
        end
    end)
    return coroutine.yield()
end

function Signal:DisconnectAll()
    local connections = self._connections
    for i = #connections, 1, -1 do
        local conn = connections[i]
        conn.Connected = false
        conn._connected = false
        connections[i] = nil
    end
end

Signal.Destroy = Signal.DisconnectAll

getgenv().Signal = Signal)LUA";
    std::string websocketScript = R"LUA(
do
    local WebSocket = {}

    function WebSocket.connect(url)
        local id, openErr = __ws_open(url)
        if type(id) ~= "number" then
            error(tostring(openErr or "WebSocket.connect failed"), 2)
        end

        local function makeEvent()
            local ok, inst = pcall(function()
                return Instance.new("BindableEvent")
            end)
            if ok and inst and inst.Event then
                return {
                    Event = inst.Event,
                    Fire = function(self, ...)
                        inst:Fire(...)
                    end
                }
            end
            local sig = Signal.new()
            return {
                Event = sig,
                Fire = function(self, ...)
                    sig:Fire(...)
                end
            }
        end

        local messages = makeEvent()
        local closed = makeEvent()

        local socket = {}
        socket.IsClosed = false
        socket.OnMessage = messages.Event
        socket.OnClose = closed.Event

        function socket.Send(self, message)
            if self ~= socket then
                message = self
            end
            if type(message) == "string" then
                __ws_send(id, message)
            else
                __ws_send(id, tostring(message))
            end
        end

        function socket.Close(self)
            socket.IsClosed = true
            __ws_close(id)
        end

        socket.send = socket.Send
        socket.close = socket.Close

        task.spawn(function()
            while true do
                local inbox, done = __ws_poll(id)

                if inbox then
                    for index = 1, #inbox do
                        messages:Fire(inbox[index])
                    end
                end

                if done then
                    socket.IsClosed = true
                    closed:Fire()
                    break
                end

                task.wait(0.03)
            end
        end)

        return socket
    end

    WebSocket.Connect = WebSocket.connect
    WebSocket.New = WebSocket.connect
    WebSocket.new = WebSocket.connect

    local genv = getgenv and getgenv() or _G
    genv.WebSocket = WebSocket
    genv.websocket = WebSocket

    if type(genv.syn) ~= "table" then
        genv.syn = {}
    end

    genv.syn.websocket = WebSocket
    if type(request) == "function" then
        genv.syn.request = request
        genv.syn.http_request = request
    end
    if type(set_thread_identity) == "function" then
        genv.syn.set_thread_identity = set_thread_identity
    end
    if type(get_thread_identity) == "function" then
        genv.syn.get_thread_identity = get_thread_identity
    end
    if type(queue_on_teleport) == "function" then
        genv.syn.queue_on_teleport = queue_on_teleport
    end

    -- CoreGui is the only container game scripts cannot reach, so moving the
    -- GUI there is what actually protects it. Resolve gethui at call time:
    -- asking for it while the environment is still initialising would create
    -- the hidden container before the client finishes booting.
    genv.syn.protect_gui = function(gui)
        if typeof(gui) == "Instance" then
            pcall(function() gui.Parent = gethui() end)
        end
        return gui
    end
    genv.syn.unprotect_gui = function(gui)
        if typeof(gui) == "Instance" then
            pcall(function() gui.Parent = game:GetService("Players").LocalPlayer.PlayerGui end)
        end
        return gui
    end

    _G.WebSocket = WebSocket
    _G.websocket = WebSocket
    shared.WebSocket = WebSocket
    shared.websocket = WebSocket
end
)LUA";

    // Injected last so it runs after the libraries above exist: prints a
    // one-line banner whenever the module (re)initialises on a place, so the
    // console shows the executor is alive without needing to run a script.
    std::string bannerScript = R"LUA(
pcall(function()
    local out = (typeof(print) == "function") and print or warn
    pcall(out, "Module are working")
end)
)LUA";

    // Input through Roblox's own VirtualInputManager. Raw SendInput can only
    // reach a foreground window, and Windows refuses to let a background
    // process steal focus (SetForegroundWindow returns FALSE), so every click
    // and key press landed in whatever app the user had in front. VirtualInput-
    // Manager feeds the client's input pipeline directly: IsMouseButtonPressed
    // turns true, InputBegan fires and GetMouseLocation reports the exact
    // position, all while the client sits behind another window.
    std::string inputScript = R"LUA(
pcall(task.defer, function()
    local genv = getgenv()
    if genv.__rxs_input_vim then
        return
    end

    local vim
    local function getVim()
        if vim then return vim end
        pcall(function()
            vim = game:GetService("VirtualInputManager")
        end)
        return vim
    end
    genv.__rxs_input_vim = true

    local uis = game:GetService("UserInputService")

    -- A held button leaks into the next test: debUNC refuses to run any input
    -- test while IsMouseButtonPressed is true, so every click releases inside
    -- the same call and the watchdog clears anything left behind.
    local buttonTypes = {
        Enum.UserInputType.MouseButton1,
        Enum.UserInputType.MouseButton2,
        Enum.UserInputType.MouseButton3,
    }

    local orig = {}
    for _, name in ipairs({
        "mousemoveabs", "mousemoverel", "mousescroll",
        "mouse1click", "mouse1press", "mouse1release",
        "mouse2click", "mouse2press", "mouse2release",
        "keypress", "keyrelease", "keyclick",
    }) do
        orig[name] = genv[name]
    end

    local function cursor()
        local p = uis:GetMouseLocation()
        local x, y = math.floor(p.X + 0.5), math.floor(p.Y + 0.5)
        if x < 0 or y < 0 then
            local vp = workspace.CurrentCamera.ViewportSize
            x, y = math.floor(vp.X / 2), math.floor(vp.Y / 2)
        end
        return x, y
    end

    -- Feeding the client's own input pipeline can flip the camera into a locked
    -- mouse mode, and debUNC refuses to test any input while MouseBehavior is
    -- not Default, so every injected action hands the mouse straight back.
    local function unlock()
        if uis.MouseBehavior ~= Enum.MouseBehavior.Default then
            pcall(function()
                uis.MouseBehavior = Enum.MouseBehavior.Default
            end)
        end
    end

    -- Games lock the camera the moment the cursor sits in the viewport, and a
    -- locked mouse makes every executor input test refuse to run. Only a lock
    -- that survives without any input at all is treated as stale: while the
    -- player is actually moving the mouse nothing is touched, so a real
    -- first-person camera keeps working.
    local function move(x, y)
        if __client_focused and __client_focused() and orig.mousemoveabs then
            return orig.mousemoveabs(x, y)
        end
        local v = getVim()
        if not v then return orig.mousemoveabs(x, y) end
        if not pcall(v.SendMouseMoveEvent, v, x, y, game) then
            pcall(v.SendMouseMove, v, x, y)
        end
        unlock()
    end

    local function button(index, down)
        local x, y = cursor()
        pcall(vim.SendMouseButtonEvent, vim, x, y, index, down, game, 1)
        unlock()
    end

    -- KeyCode values in this environment do not follow the Windows virtual-key
    -- numbers Roblox uses (E is 101 here, 69 there), so scripts that pass a raw
    -- VK code - and every executor does - matched nothing. Try the value table
    -- first (what Enum.KeyCode.X.Value gives here) and fall back to a real VK
    -- name map.
    local vkNames = {
        [0x08] = "Backspace", [0x09] = "Tab", [0x0D] = "Return", [0x10] = "LeftShift",
        [0x11] = "LeftControl", [0x12] = "LeftAlt", [0x13] = "Pause", [0x14] = "CapsLock",
        [0x1B] = "Escape", [0x20] = "Space", [0x21] = "PageUp", [0x22] = "PageDown",
        [0x23] = "End", [0x24] = "Home", [0x25] = "Left", [0x26] = "Up",
        [0x27] = "Right", [0x28] = "Down", [0x2C] = "Print", [0x2D] = "Insert",
        [0x2E] = "Delete", [0x5B] = "LeftSuper", [0x5C] = "RightSuper", [0x5D] = "Menu",
        [0x90] = "NumLock", [0x91] = "ScrollLock", [0xA0] = "LeftShift", [0xA1] = "RightShift",
        [0xA2] = "LeftControl", [0xA3] = "RightControl", [0xA4] = "LeftAlt", [0xA5] = "RightAlt",
    }
    for i = 0, 9 do
        vkNames[0x30 + i] = ({ "Zero", "One", "Two", "Three", "Four", "Five", "Six", "Seven", "Eight", "Nine" })[i + 1]
    end
    for i = 0, 25 do
        vkNames[0x41 + i] = string.char(65 + i)
    end
    for i = 0, 23 do
        vkNames[0x70 + i] = "F" .. (i + 1)   -- F1..F24 (F13 = 0x7C, used by tests)
    end

    local function keyEnum(code)
        if typeof(code) == "EnumItem" then
            return code
        end
        if typeof(code) == "string" then
            local ok, item = pcall(function()
                return Enum.KeyCode[code]
            end)
            if ok and typeof(item) == "EnumItem" then
                return item
            end
            return nil
        end

        -- The Windows virtual-key map has to win over the value scan: this
        -- environment numbers KeyCode items differently (Pipe happens to be
        -- 0x7C = VK_F13), so scanning values first turned every F13 keystroke
        -- into a Pipe press and the input tests rejected it as foreign input.
        local name = vkNames[code]
        if name then
            local ok, item = pcall(function()
                return Enum.KeyCode[name]
            end)
            if ok and typeof(item) == "EnumItem" then
                return item
            end
        end

        for _, item in ipairs(Enum.KeyCode:GetEnumItems()) do
            if item.Value == code then
                return item
            end
        end
    end

    local function keyEvent(code, down)
        if __client_focused and __client_focused() then
            local fn = down and orig.keypress or orig.keyrelease
            if fn then return fn(code) end
        end
        local v = getVim()
        if not v then return false end
        local enum = keyEnum(code)
        if not enum then
            return false
        end
        local ok = pcall(v.SendKeyEvent, v, down, enum, false, game)
        unlock()
        return ok
    end

    local releaseStale = function() end

    genv.mousemoveabs = function(x, y)
        releaseStale()
        move(math.floor(x + 0.5), math.floor(y + 0.5))
    end

    -- kept for diagnostics: the raw OS wheel path (SendInput + window message)
    genv.__mousescroll_os = orig.mousescroll

    -- Mouse buttons were still going through the raw OS path, which needs the
    -- game to own the foreground and produced no InputBegan at all when it did
    -- not. The VirtualInputManager route works unfocused and, with
    -- gameProcessedEvent cleared, also updates IsMouseButtonPressed.
    -- VirtualInputManager numbers the buttons from zero: 0 is the left button,
    -- 1 the right and 2 the middle. Passing the usual 1/2/3 made mouse1press fire
    -- a MouseButton2 event, which every detection harness flags as foreign input
    -- and then skips the test with "the mouse was being used".
    local function pressButton(index, down)
        if __client_focused and __client_focused() then
            local map = {
                [1] = down and orig.mouse1press or orig.mouse1release,
                [2] = down and orig.mouse2press or orig.mouse2release,
            }
            if map[index] then
                return map[index]()
            end
        end
        local v = getVim()
        if not v then return false end
        local x, y = cursor()
        local ok = pcall(v.SendMouseButtonEvent, v, x, y, index - 1, down, game, 0)
        if not ok then
            ok = pcall(v.SendMouseButtonEvent, v, x, y, index - 1, down, game, 1)
        end
        unlock()
        return ok
    end

    genv.mouse1press = function() pressButton(1, true) end
    genv.mouse1release = function() pressButton(1, false) end
    genv.mouse1click = function()
        pressButton(1, true)
        pressButton(1, false)
    end
    genv.mouse2press = function() pressButton(2, true) end
    genv.mouse2release = function() pressButton(2, false) end
    genv.mouse2click = function()
        pressButton(2, true)
        pressButton(2, false)
    end
    genv.mouse3press = function() pressButton(3, true) end
    genv.mouse3release = function() pressButton(3, false) end
    genv.mouse3click = function()
        pressButton(3, true)
        pressButton(3, false)
    end

    -- Scripts commonly reach for services as bare globals (UserInputService,
    -- Players, RunService...). Without them the first `UserInputService.InputBegan`
    -- line dies with "attempt to index nil", which is exactly what hubs report.
    for _, serviceName in ipairs({
        "Players", "UserInputService", "RunService", "TweenService", "HttpService",
        "Lighting", "ReplicatedStorage", "ReplicatedFirst", "StarterGui", "StarterPack",
        "SoundService", "ContentProvider", "ContextActionService", "GuiService",
        "TextService", "TeleportService", "CollectionService", "PathfindingService",
        "Teams", "Chat", "MarketplaceService", "LocalizationService",
        "HapticService", "VRService", "Stats", "GroupService", "BadgeService",
    }) do
        if genv[serviceName] == nil then
            local ok, service = pcall(function()
                return game:GetService(serviceName)
            end)
            if ok and service ~= nil then
                genv[serviceName] = service
            end
        end
    end

    genv.mousemoverel = function(dx, dy)
        local x, y = cursor()
        move(x + math.floor(dx + 0.5), y + math.floor(dy + 0.5))
    end

    genv.mousescroll = function(delta)
        -- A wheel event only reaches UserInputService while the window owns the
        -- foreground, and VirtualInputManager clamps every notch to +1 so a
        -- scroll down zoomed in exactly like a scroll up. Use the real Win32
        -- wheel directly when the client is already in front, otherwise borrow
        -- the foreground for a single frame through the native cycle helper and
        -- give it straight back.
        if __client_focused and __client_focused() then
            return orig.mousescroll(delta)
        end
        if __wheel_os_cycle and __wheel_os_cycle(delta) then
            return
        end
        -- Last resort: no foreground could be taken, so send the VirtualInputManager
        -- event (magnitude is lost, but the direction at least reaches the game).
        local v = getVim()
        local x, y = cursor()
        if not v or not pcall(v.SendMouseWheelEvent, v, x, y, delta, game) then
            return orig.mousescroll(delta)
        end
        unlock()
    end

    genv.keypress = function(code)
        if not keyEvent(code, true) then
            return orig.keypress(code)
        end
    end

    genv.keyrelease = function(code)
        if not keyEvent(code, false) then
            return orig.keyrelease(code)
        end
    end

    genv.keyclick = function(code)
        if not keyEvent(code, true) then
            return orig.keyclick(code)
        end
        task.wait()
        keyEvent(code, false)
    end
end)
)LUA";

    // getloadedmodules' GCO pass only sees modules with an executor closure.
    // Add the engine-loaded PlayerModule at call time. Do NOT keep a table of
    // every ModuleScript in _G: that roots thousands of instances from the old
    // DataModel across a teleport and turns the next teardown into a UAF crash.
    std::string loadedModulesScript = R"LUA(pcall(task.defer, function()
    local original = _G.getloadedmodules
    _G.getloadedmodules = function(...)
        local result = original(...)
        local seen = {}
        for _, module in ipairs(result) do seen[module] = true end
        local player = game:GetService("Players").LocalPlayer
        local playerScripts = player and player:FindFirstChild("PlayerScripts")
        local candidates = {
            game:GetService("StarterPlayer"):FindFirstChild("PlayerModule", true),
            playerScripts and player:FindFirstChild("PlayerScripts") and playerScripts:FindFirstChild("PlayerModule", true),
        }
        for _, module in ipairs(candidates) do
            if typeof(module) == "Instance" and module:IsA("ModuleScript") and not seen[module] then
                seen[module] = true
                result[#result + 1] = module
            end
        end
        return result
    end
end))LUA";
    RegisterSnakeCaseAliases(L);
    LOGF("Environment", "initalizeEnvironment: aliases done");
    task_scheduler::RequestExecution(inputScript);
    task_scheduler::RequestExecution(loadedModulesScript);
    task_scheduler::RequestExecution(signal);
    task_scheduler::RequestExecution(websocketScript);
    task_scheduler::RequestExecution(bannerScript);
    ApplyLuauFlags();
}
