#include "core/scheduler/scheduler.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/actor/actor.hpp"
#include "client/env/libs/closures/closures.hpp"
#include "client/env/libs/drawing/drawing.hpp"
#include "client/env/libs/drawing/helpers/immediate.hpp"
#include "client/env/libs/misc/misc.hpp"
#include "client/env/libs/oth/oth.hpp"
#include "client/env/libs/raknet/raknet.hpp"
#include "client/env/libs/reflection/reflection.hpp"
#include "client/env/libs/signals/signals.hpp"
#include "client/env/libs/websocket/websocket.hpp"
#include "client/env/yielding/yielding.hpp"
#include "core/diagnostics/log.hpp"
#include "core/execution/execution.hpp"
#include "core/globals.hpp"
#include "core/roblox/security/xorstr.hpp"
#include "renderer/ui/ui.hpp"
#include "utils/utils.hpp"

#include <TlHelp32.h>
#include <Windows.h>

#include <TlHelp32.h>
#include <d3d11.h>
#include <imgui.h>
#include <imgui/addons/TextEditor.h>
#include <imgui/addons/imgui_notify.h>
#include <imgui/backends/imgui_impl_dx11.h>
#include <imgui/backends/imgui_impl_win32.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <chrono>
#include <string>
#include <thread>

namespace
{
thread_local std::string LastSchedulerError;
thread_local const char* InitializationPhase = "not started";

void ReportSchedulerError(const char* Message)
{
    if (LastSchedulerError == Message)
        return;

    LastSchedulerError = Message;
    LOGF("TaskScheduler", "%s", Message);
}
} // namespace

void task_scheduler::SetProtoCapabilities(Proto* Root, uintptr_t* Capabilities)
{
    if (!Root)
        return;

    std::vector<Proto*> Pending{Root};
    while (!Pending.empty())
    {
        Proto* Current = Pending.back();
        Pending.pop_back();
        if (!Current)
            continue;

        Current->userdata = Capabilities;
        if (Current->sizep < 0 || Current->sizep > 100000 || (!Current->p && Current->sizep != 0))
            continue;

        for (int Index = 0; Index < Current->sizep; ++Index)
            if (Current->p[Index])
                Pending.push_back(Current->p[Index]);
    }
}

void task_scheduler::SetThreadCapabilities(lua_State* L, int Level, uintptr_t Capabilities)
{
    if (!L || !L->userdata)
        return;

    L->userdata->Identity = Level;
    L->userdata->Capabilities = Capabilities;
}

void task_scheduler::SetIdentity(lua_State* Thread, int Identity, bool IsInstance)
{
    if (!Thread)
    {
        return;
    }
    if (!Thread->userdata)
    {
        return;
    }

    RobloxExtraSpace* basedData = reinterpret_cast<RobloxExtraSpace*>(Thread->userdata);
    basedData->Identity = Identity;
    basedData->Capabilities = Roblox::GetCapabilities(&Identity);

    if (IsInstance)
    {
        try
        {
            uintptr_t IdentityPointer = *reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr);
            if (!IdentityPointer || IdentityPointer > 0xFFFFFFFFFFFF)
            {
                return;
            }
            uintptr_t IdentityStructure = Roblox::GetIdentityStruct(IdentityPointer);
            if (!IdentityStructure)
            {
                return;
            }
            *reinterpret_cast<int32_t*>(IdentityStructure) = Identity;
            *reinterpret_cast<uintptr_t*>(IdentityStructure + Offsets::Capabilities::Capabilities) =
                Roblox::GetCapabilities(&Identity);
        }
        catch (...)
        {
        }
    }
}

uintptr_t task_scheduler::GetDataModel()
{
    __try
    {
        uintptr_t FakeDataModel = *reinterpret_cast<uintptr_t*>(Offsets::DataModel::FakeDataModelPointer);
        if (!FakeDataModel)
            return 0;
        return *reinterpret_cast<uintptr_t*>(FakeDataModel + Offsets::DataModel::FakeDataModelToDataModel);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}

uintptr_t task_scheduler::GetScriptContext(uintptr_t DataModel)
{
    if (!DataModel)
        return 0;
    __try
    {
        const auto lookup = [DataModel]()
        { return task_scheduler::GetJobByTypeName("WaitingHybridScriptsJob", DataModel); };
        const uintptr_t Job = lookup();
        if (!Job)
        {
            ReportSchedulerError("ScriptContext lookup: waiting hybrid job is missing");
            return 0;
        }
        const uintptr_t Context = *reinterpret_cast<uintptr_t*>(Job + ClientOffsets::jobs_offsets::scriptContext);
        if (!Context)
        {
            ReportSchedulerError("ScriptContext lookup: job context is null");
            return 0;
        }
        const uintptr_t ContextDataModel =
            *reinterpret_cast<uintptr_t*>(Context + ClientOffsets::ScriptContext::DataModel);
        if (ContextDataModel != DataModel &&
            ContextDataModel + ClientOffsets::DataModel::InstanceSubobject != DataModel)
        {
            char Message[256]{};
            snprintf(Message, sizeof(Message),
                     "ScriptContext DataModel mismatch: job=%p context=%p contextDataModel=%p expected=%p",
                     reinterpret_cast<void*>(Job), reinterpret_cast<void*>(Context),
                     reinterpret_cast<void*>(ContextDataModel), reinterpret_cast<void*>(DataModel));
            ReportSchedulerError(Message);
            return 0;
        }
        return Context;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ReportSchedulerError("ScriptContext lookup raised a memory exception");
        return 0;
    }
}

inline bool CheckMemory(uintptr_t address)
{
    if (address < 0x10000 || address > 0x7FFFFFFFFFFF)
        return false;

    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(reinterpret_cast<void*>(address), &mbi, sizeof(mbi)) == 0)
        return false;

    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD) || mbi.State != MEM_COMMIT)
        return false;

    return true;
}

inline lua_State* GetLuaStateForInstance(uintptr_t sc)
{
    if (!sc)
        return nullptr;
    __try
    {
        uintptr_t identity = 2;
        uintptr_t script = 0;
        lua_State* state = Roblox::GetLuaStateForInstance(sc, &identity, &script);
        if (!state || !CheckMemory(reinterpret_cast<uintptr_t>(state)) || state->tt != LUA_TTHREAD || !state->global)
            return nullptr;
        return state;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return nullptr;
    }
}

lua_State* task_scheduler::GetLuaState(uintptr_t ScriptContext, uintptr_t Identity, uintptr_t Script)
{
    return Roblox::GetLuaStateForInstance(ScriptContext, &Identity, &Script);
}

static bool IsGameLoaded(uintptr_t Datamodel)
{
    if (!Datamodel)
        return 0;
    __try
    {
        return *reinterpret_cast<int64_t*>(Datamodel + ClientOffsets::DataModel::PlaceId) > 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}

// Whole queue per tick: handing out one script per step made a batch of N
// scripts cost N frames before the last one even loaded.
static void DrainExecutionQueue(lua_State* L)
{
    std::vector<std::string> PendingSource;
    std::vector<std::string> PendingBytecode;
    {
        std::lock_guard<std::mutex> lock(Shared::ExecutionRequestsMutex);
        if (!L || (Shared::ExecutionRequests.empty() && Shared::CompiledExecutionRequests.empty()))
            return;

        PendingSource.swap(Shared::ExecutionRequests);
        PendingBytecode.swap(Shared::CompiledExecutionRequests);
    }

    for (const std::string& Bytecode : PendingBytecode)
    {
        if (!Bytecode.empty())
            Execution::ExecuteBytecode(L, Bytecode);
    }
    for (std::string& Script : PendingSource)
    {
        if (!Script.empty())
            Execution::ExecuteScript(L, std::move(Script));
    }
}

int ScriptsHandler(lua_State* L)
{
    lua_State* BoundExecutorThread = static_cast<lua_State*>(lua_touserdata(L, lua_upvalueindex(1)));
    if (!BoundExecutorThread || BoundExecutorThread != Shared::ExploitThread)
        return 0;

    DrainExecutionQueue(BoundExecutorThread);

    Raknet::ProcessCallbacks(BoundExecutorThread);

    Yielding::RunYield();

    return 0;
}

static void RestoreJobVtableSafely()
{
    __try
    {
        if (Shared::LastWaitingHybridScriptsJob && Shared::OriginalHybridJobVtable &&
            CheckMemory(Shared::LastWaitingHybridScriptsJob) &&
            *reinterpret_cast<uintptr_t**>(Shared::LastWaitingHybridScriptsJob) == Shared::HybridJobVtable)
        {
            *reinterpret_cast<uintptr_t**>(Shared::LastWaitingHybridScriptsJob) = Shared::OriginalHybridJobVtable;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

static std::mutex g_StepHookMutex;
static int g_InitExceptionCount = 0;
constexpr int kMaxInitExceptions = 3;

static std::atomic<uint64_t> g_LastStepTickMs{0};
static std::atomic<DWORD> g_StepThreadId{0};
static std::atomic<const char*> g_StepPhase{"idle"};
static std::atomic<bool> g_InStepHook{false};
#ifdef _DEBUG
static std::atomic<bool> g_WatchdogStarted{false};

static void DescribeAddress(uintptr_t addr, char* out, size_t outSize)
{
    HMODULE mod = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(addr), &mod) &&
        mod)
    {
        char path[MAX_PATH]{};
        GetModuleFileNameA(mod, path, MAX_PATH);
        const char* base = strrchr(path, '\\');
        base = base ? base + 1 : path;
        snprintf(out, outSize, "%s+0x%llX", base,
                 static_cast<unsigned long long>(addr - reinterpret_cast<uintptr_t>(mod)));
        return;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) && mbi.AllocationBase)
    {
        snprintf(out, outSize, "alloc(0x%p)+0x%llX", mbi.AllocationBase,
                 static_cast<unsigned long long>(addr - reinterpret_cast<uintptr_t>(mbi.AllocationBase)));
        return;
    }
    snprintf(out, outSize, "unknown");
}

static bool TryDumpLuaStateStack(uintptr_t cand, char* out, size_t outSize)
{
    if (!CheckMemory(cand) || !CheckMemory(cand + sizeof(lua_State)))
        return false;
    __try
    {
        auto* L = reinterpret_cast<lua_State*>(cand);
        if (L->tt != LUA_TTHREAD)
            return false;
        if (!L->global || !CheckMemory(reinterpret_cast<uintptr_t>(L->global)))
            return false;
        if (!L->base_ci || !L->ci || L->ci < L->base_ci || (L->ci - L->base_ci) > 512)
            return false;
        if (!CheckMemory(reinterpret_cast<uintptr_t>(L->ci)))
            return false;

        size_t pos = 0;
        pos += static_cast<size_t>(
            snprintf(out + pos, outSize - pos, "L=%p depth=%td [", L, L->ci - L->base_ci));
        int frames = 0;
        for (CallInfo* ci = L->ci; ci >= L->base_ci && frames < 12 && pos + 64 < outSize; --ci, ++frames)
        {
            if (!CheckMemory(reinterpret_cast<uintptr_t>(ci)) || !ci->func ||
                !CheckMemory(reinterpret_cast<uintptr_t>(ci->func)))
                break;
            if (!ttisfunction(ci->func))
                continue;
            Closure* cl = clvalue(ci->func);
            if (!cl || !CheckMemory(reinterpret_cast<uintptr_t>(cl)))
                continue;
            if (cl->isC)
            {
                TString* dnTs = static_cast<TString*>(cl->c.debugname);
                const char* dn = (dnTs && CheckMemory(reinterpret_cast<uintptr_t>(dnTs))) ? getstr(dnTs) : "?";
                char fdesc[64]{};
                DescribeAddress(reinterpret_cast<uintptr_t>(static_cast<lua_CFunction>(cl->c.f)), fdesc, sizeof(fdesc));
                pos += static_cast<size_t>(
                    snprintf(out + pos, outSize - pos, "C:%s(%s) <- ", dn, fdesc));
            }
            else
            {
                Proto* p = cl->l.p;
                if (p && CheckMemory(reinterpret_cast<uintptr_t>(p)))
                {
                    TString* srcTs = static_cast<TString*>(p->source);
                    const char* src = (srcTs && CheckMemory(reinterpret_cast<uintptr_t>(srcTs))) ? getstr(srcTs) : "?";
                    TString* dnTs = static_cast<TString*>(p->debugname);
                    const char* dn = (dnTs && CheckMemory(reinterpret_cast<uintptr_t>(dnTs))) ? getstr(dnTs) : "";
                    int pc = -1;
                    Instruction* code = static_cast<Instruction*>(p->code);
                    if (ci->savedpc && code && ci->savedpc >= code && (ci->savedpc - code) < p->sizecode)
                        pc = static_cast<int>(ci->savedpc - code);
                    pos += static_cast<size_t>(
                        snprintf(out + pos, outSize - pos, "L:%s:%d(%s)@pc=%d <- ", src, p->linedefined, dn, pc));
                }
            }
        }
        if (pos + 2 < outSize)
            snprintf(out + pos, outSize - pos, "]");
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static void DumpLuaStackFromContext(const CONTEXT& ctx, DWORD tid)
{
    const uintptr_t regs[] = {
        ctx.Rax, ctx.Rbx, ctx.Rcx, ctx.Rdx, ctx.Rsi, ctx.Rdi, ctx.Rbp, ctx.Rsp,
        ctx.R8,  ctx.R9,  ctx.R10, ctx.R11, ctx.R12, ctx.R13, ctx.R14, ctx.R15,
    };
    char buf[1024]{};
    for (uintptr_t r : regs)
    {
        if (TryDumpLuaStateStack(r, buf, sizeof(buf)))
        {
            LOGF("Watchdog", "  LuaStack(reg) tid=%lu %s", static_cast<unsigned long>(tid), buf);
            return;
        }
    }
    if (ctx.Rsp > 0x10000)
    {
        const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(ctx.Rsp);
        for (int s = 0; s < 64; ++s)
        {
            uintptr_t val = 0;
            __try
            {
                val = sp[s];
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                break;
            }
            if (TryDumpLuaStateStack(val, buf, sizeof(buf)))
            {
                LOGF("Watchdog", "  LuaStack(rsp+%d) tid=%lu %s", s * 8, static_cast<unsigned long>(tid), buf);
                return;
            }
        }
    }
}

static void StartHangWatchdogOnce()
{
    if (g_WatchdogStarted.exchange(true))
        return;

    std::thread(
        []()
        {
            bool reported = false;
            while (true)
            {
                Sleep(1000);
                if (!Shared::IsInitializedOnGame || Shared::JobStepLocked)
                {
                    reported = false;
                    continue;
                }
                const uint64_t last = g_LastStepTickMs.load(std::memory_order_acquire);
                const uint64_t now = GetTickCount64();
                if (last == 0 || now <= last)
                {
                    reported = false;
                    continue;
                }
                const uint64_t stalledMs = now - last;
                if (stalledMs < 3000)
                {
                    reported = false;
                    continue;
                }
                if (reported)
                    continue;
                reported = true;

                const DWORD tid = g_StepThreadId.load(std::memory_order_acquire);
                const char* phase = g_StepPhase.load(std::memory_order_acquire);
                const bool inHook = g_InStepHook.load(std::memory_order_acquire);

                uintptr_t rip = 0;
                uintptr_t rip2 = 0;
                uintptr_t rsp = 0;
                char ripDesc[128] = "unavailable";
                char rip2Desc[128] = "unavailable";
                if (tid != 0)
                {
                    HANDLE hThread =
                        OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
                    if (hThread)
                    {
                        auto sampleRip = [&](uintptr_t& outRip, uintptr_t& outRsp, char* desc, size_t descSz)
                        {
                            if (SuspendThread(hThread) != static_cast<DWORD>(-1))
                            {
                                CONTEXT ctx{};
                                ctx.ContextFlags = CONTEXT_CONTROL;
                                if (GetThreadContext(hThread, &ctx))
                                {
                                    outRip = static_cast<uintptr_t>(ctx.Rip);
                                    outRsp = static_cast<uintptr_t>(ctx.Rsp);
                                    DescribeAddress(outRip, desc, descSz);
                                }
                                ResumeThread(hThread);
                            }
                        };
                        sampleRip(rip, rsp, ripDesc, sizeof(ripDesc));
                        Sleep(200);
                        uintptr_t rsp2 = 0;
                        sampleRip(rip2, rsp2, rip2Desc, sizeof(rip2Desc));
                        CloseHandle(hThread);
                    }
                }

                LOGF("Watchdog",
                     "HANG DETECTED (%llums): phase=%s inStepHook=%d tid=%lu rip1=0x%llX (%s) rip2=0x%llX (%s) %s "
                     "rsp=0x%llX",
                     static_cast<unsigned long long>(stalledMs), phase ? phase : "null", inHook ? 1 : 0,
                     static_cast<unsigned long>(tid), static_cast<unsigned long long>(rip), ripDesc,
                     static_cast<unsigned long long>(rip2), rip2Desc,
                     (rip != 0 && rip == rip2) ? "[STUCK/BLOCKED]" : "[SPINNING]",
                     static_cast<unsigned long long>(rsp));

                // Dump any thread in this process that is spinning outside ntdll/win32u
                // OR has a return address inside Module.dll on its stack.
                HMODULE selfMod = nullptr;
                GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCSTR>(&DescribeAddress), &selfMod);
                uintptr_t selfStart = reinterpret_cast<uintptr_t>(selfMod);
                uintptr_t selfEnd = 0;
                if (selfMod)
                {
                    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(selfMod);
                    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(selfStart + dos->e_lfanew);
                    selfEnd = selfStart + nt->OptionalHeader.SizeOfImage;
                }

                const DWORD myPid = GetCurrentProcessId();
                const DWORD myTid = GetCurrentThreadId();
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                if (snap != INVALID_HANDLE_VALUE)
                {
                    THREADENTRY32 te{};
                    te.dwSize = sizeof(te);
                    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
                    {
                        if (te.th32OwnerProcessID != myPid || te.th32ThreadID == myTid)
                            continue;
                        HANDLE hT = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                               FALSE, te.th32ThreadID);
                        if (!hT)
                            continue;
                        if (SuspendThread(hT) != static_cast<DWORD>(-1))
                        {
                            CONTEXT tctx{};
                            tctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
                            if (GetThreadContext(hT, &tctx))
                            {
                                const uintptr_t tRip = static_cast<uintptr_t>(tctx.Rip);
                                char tDesc[128]{};
                                DescribeAddress(tRip, tDesc, sizeof(tDesc));

                                char modHits[256]{};
                                size_t hitPos = 0;
                                if (selfStart && selfEnd && tctx.Rsp > 0x10000)
                                {
                                    const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(tctx.Rsp);
                                    for (int s = 0; s < 128 && hitPos + 24 < sizeof(modHits); ++s)
                                    {
                                        uintptr_t val = 0;
                                        __try
                                        {
                                            val = sp[s];
                                        }
                                        __except (EXCEPTION_EXECUTE_HANDLER)
                                        {
                                            break;
                                        }
                                        if (val >= selfStart && val < selfEnd)
                                        {
                                            hitPos += static_cast<size_t>(
                                                snprintf(modHits + hitPos, sizeof(modHits) - hitPos, "+0x%llX ",
                                                         static_cast<unsigned long long>(val - selfStart)));
                                        }
                                    }
                                }

                                const bool inSystemWait = strstr(tDesc, "ntdll.dll") != nullptr ||
                                                          strstr(tDesc, "win32u.dll") != nullptr ||
                                                          strstr(tDesc, "KERNELBASE.dll") != nullptr;
                                if (!inSystemWait || hitPos > 0)
                                {
                                    LOGF("Watchdog", "  Thread tid=%lu rip=%s moduleStack=[%s]",
                                         static_cast<unsigned long>(te.th32ThreadID), tDesc, modHits);
                                    if (!inSystemWait)
                                        DumpLuaStackFromContext(tctx, te.th32ThreadID);
                                }
                            }
                            ResumeThread(hT);
                        }
                        CloseHandle(hT);
                    }
                    CloseHandle(snap);
                }
            }
        })
        .detach();
}
#else
static void StartHangWatchdogOnce() {}
#endif

static std::mutex g_ArmedTpMutex;
static std::vector<std::string> g_ArmedTpScripts;

void Reset()
{
    Shared::JobStepLocked = true;
    Shared::IsInitializedOnGame = false;
    g_InitExceptionCount = 0;
    Shared::StateGeneration.fetch_add(1);

    std::lock_guard<std::mutex> stepLock(g_StepHookMutex);

    RestoreJobVtableSafely();

    Websocket::teardown();
    Drawing::ResetLibraryState();
    Closures::ResetLibraryState();
    Signals::ResetLibraryState();
    Reflection::ResetLibraryState();
    Actor::ResetLibraryState();
    Miscellaneous::ResetLibraryState();
    Oth::ResetLibrary();

    Shared::ExploitThread = nullptr;
    Shared::RobloxState = nullptr;
    Shared::ScriptContext = 0;

    {
        std::lock_guard<std::mutex> lock(Shared::YieldQueueMutex);
        std::queue<std::function<void()>> empty;
        Shared::YieldQueue.swap(empty);
    }
    {
        std::lock_guard<std::mutex> lock(Shared::ExecutionRequestsMutex);
        Shared::ExecutionRequests.clear();
        Shared::CompiledExecutionRequests.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_ArmedTpMutex);
        g_ArmedTpScripts.clear();
    }
    {
        std::unique_lock<std::shared_mutex> lock(Shared::ExecutorClosuresMutex);
        Shared::ExecutorClosures.clear();
    }
    Raknet::ResetHook(false);

    // ImGui belongs to the render thread; this runs on the game thread.
    module::core::graphics::ui::c_ui::queue_toast("TPHandler", "Cleanup done");
}

static int RunArmedTeleportScripts(lua_State*)
{
    std::vector<std::string> scripts;
    {
        std::lock_guard<std::mutex> lock(g_ArmedTpMutex);
        scripts.swap(g_ArmedTpScripts);
    }
    for (std::string& script : scripts)
    {
        if (!script.empty())
            task_scheduler::RequestExecution(std::move(script));
    }
    return 0;
}

static void DispatchTeleportQueue()
{
    std::vector<std::string> pendingTeleportScripts;
    {
        std::lock_guard<std::mutex> lock(Shared::TeleportQueueMutex);
        pendingTeleportScripts.swap(Shared::TeleportQueue);
    }
    if (pendingTeleportScripts.empty())
        return;

    {
        std::lock_guard<std::mutex> lock(g_ArmedTpMutex);
        for (std::string& script : pendingTeleportScripts)
        {
            if (!script.empty())
                g_ArmedTpScripts.push_back(std::move(script));
        }
        if (g_ArmedTpScripts.empty())
            return;
    }

    if (Shared::ExploitThread)
    {
        std::string dispatchGlobal = XORSTR("__orion_dispatch_tp");
        lua_pushcclosure(Shared::ExploitThread, RunArmedTeleportScripts, dispatchGlobal.c_str(), 0);
        lua_setglobal(Shared::ExploitThread, dispatchGlobal.c_str());
    }

    LOGF("TaskScheduler", "Arming %zu queued teleport script(s) for post-load dispatch", pendingTeleportScripts.size());
    task_scheduler::RequestExecution(
        XORSTR("if not game:IsLoaded() then game.Loaded:Wait() end\n"
               "local p = game:GetService('Players')\n"
               "local t0 = os.clock()\n"
               "while not p.LocalPlayer and (os.clock() - t0) < 10 do task.wait() end\n"
               "task.wait(0.25)\n"
               "if __orion_dispatch_tp then __orion_dispatch_tp() end"));
}

static bool InitializeGameImpl()
{
    if (Shared::IsInitializedOnGame)
        return true;

    InitializationPhase = "ScriptContext lookup";
    uintptr_t ScriptContext = task_scheduler::GetScriptContext(Shared::LastDataModel);

    if (!ScriptContext)
        return false;
    InitializationPhase = "native Lua state lookup";
    lua_State* MainThread = nullptr;
    __try
    {
        MainThread = GetLuaStateForInstance(ScriptContext);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }

    if (!MainThread)
    {
        ReportSchedulerError("Native Lua state lookup returned no valid thread");
        return false;
    }

    Shared::RobloxState = MainThread;

    Shared::RobloxState = reinterpret_cast<lua_State*>(MainThread);
    if (!Shared::RobloxState)
        return false;

    InitializationPhase = "sync Luau flags";
    SyncClientLuauFlags();

    InitializationPhase = "lua_newthread";
    Shared::ExploitThread = lua_newthread(Shared::RobloxState);
    if (!Shared::ExploitThread)
    {
        ReportSchedulerError("lua_newthread returned null");
        return false;
    }

    InitializationPhase = "sandbox thread";
    luaL_sandboxthread(Shared::ExploitThread);
    task_scheduler::SetThreadCapabilities(Shared::ExploitThread, 8, MaxCapabilities);
    InitializationPhase = "environment initialization";
    Environment->initalizeEnvironment(Shared::ExploitThread);

    Shared::IsInitializedOnGame = true;
    g_InitExceptionCount = 0;
    LastSchedulerError.clear();
    LOGF("TaskScheduler", "Execution initialized: context=%p main=%p executor=%p",
         reinterpret_cast<void*>(ScriptContext), MainThread, Shared::ExploitThread);

    DispatchTeleportQueue();

    return true;
}

static bool InitializeGame()
{
    __try
    {
        return InitializeGameImpl();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        Shared::IsInitializedOnGame = false;
        Shared::RobloxState = nullptr;
        Shared::ExploitThread = nullptr;
        ++g_InitExceptionCount;
        char Message[256]{};
        if (g_InitExceptionCount >= kMaxInitExceptions)
        {
            Shared::JobStepLocked = true;
            snprintf(Message, sizeof(Message),
                     "Initialization exception 0x%08lX during %s (%d/%d) — locking step hook to stop retries",
                     GetExceptionCode(), InitializationPhase, g_InitExceptionCount, kMaxInitExceptions);
        }
        else
        {
            snprintf(Message, sizeof(Message), "Initialization exception 0x%08lX during %s (%d/%d)", GetExceptionCode(),
                     InitializationPhase, g_InitExceptionCount, kMaxInitExceptions);
        }
        ReportSchedulerError(Message);
        return false;
    }
}

static bool ExecuteGameImpl()
{
    g_StepPhase.store("DrainExecutionQueue", std::memory_order_release);
    DrainExecutionQueue(Shared::ExploitThread);

    // UI callbacks are queued by the render thread and run here, on the thread
    // that owns the Lua state.
    g_StepPhase.store("RunPendingCallbacks", std::memory_order_release);
    module::core::graphics::ui::c_ui::run_pending_callbacks(Shared::ExploitThread);

    g_StepPhase.store("DrawingImmediate::Render", std::memory_order_release);
    DrawingImmediate::Render(Shared::ExploitThread);
    g_StepPhase.store("Raknet", std::memory_order_release);
    if (!Raknet::hooked)
    {
        if (uintptr_t peerJob = task_scheduler::GetJobByTypeName(ClientOffsets::RakNet::JobNameSend, 0))
            Raknet::InitializeHook(peerJob);
    }
    if (Raknet::NeedsDiagScan())
        Raknet::DiagScan(Shared::ExploitThread,
                         task_scheduler::GetJobByTypeName(ClientOffsets::RakNet::JobNameRecv, 0));
    Raknet::ProcessCallbacks(Shared::ExploitThread);
    g_StepPhase.store("Yielding::RunYield", std::memory_order_release);
    Yielding::RunYield();
    g_StepPhase.store("ExecuteGameImpl_done", std::memory_order_release);
    return true;
}

static bool ExecuteGame()
{
    __try
    {
        return ExecuteGameImpl();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ReportSchedulerError("Script dispatch raised a memory exception");
        return false;
    }
}

static uintptr_t stepHook(uintptr_t Job, uintptr_t Stats)
{
    if (!Shared::OriginalStepFunction)
        return 0;

    g_StepThreadId.store(GetCurrentThreadId(), std::memory_order_release);
    g_LastStepTickMs.store(GetTickCount64(), std::memory_order_release);
    g_InStepHook.store(true, std::memory_order_release);

    if (!Shared::JobStepLocked)
    {
        g_StepPhase.store("wait_StepHookMutex", std::memory_order_release);
        std::lock_guard<std::mutex> stepLock(g_StepHookMutex);
        if (!Shared::JobStepLocked)
        {
            if (!Shared::IsInitializedOnGame)
            {
                g_StepPhase.store("InitializeGame", std::memory_order_release);
                InitializeGame();
            }
            else
            {
                ExecuteGame();
            }
        }
    }

    g_StepPhase.store("OriginalStepFunction", std::memory_order_release);
    g_InStepHook.store(false, std::memory_order_release);
    const uintptr_t res = Shared::OriginalStepFunction(Job, Stats);
    g_LastStepTickMs.store(GetTickCount64(), std::memory_order_release);
    g_StepPhase.store("between_steps", std::memory_order_release);
    return res;
}

void task_scheduler::TeleportHandler()
{
    StartHangWatchdogOnce();
    constexpr size_t kJobVtableSlots = 9;

    while (true)
    {
        LOGF("TaskScheduler", "Waiting for a loaded DataModel");
        Shared::IsInitializedOnGame = false;

        uintptr_t DataModel = task_scheduler::GetDataModel();
        while (!IsGameLoaded(DataModel))
        {
            Sleep(100);
            DataModel = task_scheduler::GetDataModel();
        }

        Shared::LastDataModel = DataModel;

        uintptr_t GameWHSJ = 0;
        LOGF("TaskScheduler", "Loaded DataModel=%p; waiting for hybrid script job",
             reinterpret_cast<void*>(Shared::LastDataModel));
        while (!(GameWHSJ = task_scheduler::GetJobByTypeName("WaitingHybridScriptsJob", Shared::LastDataModel)))
        {
            if (task_scheduler::GetDataModel() != Shared::LastDataModel || !IsGameLoaded(Shared::LastDataModel))
                break;
            Sleep(50);
        }

        if (!GameWHSJ)
        {
            Reset();
            Shared::LastDataModel = 0;
            continue;
        }

        Shared::LastWaitingHybridScriptsJob = GameWHSJ;
        LOGF("TaskScheduler", "Hybrid script job=%p", reinterpret_cast<void*>(GameWHSJ));

        const auto jobVFtable = *reinterpret_cast<uintptr_t**>(Shared::LastWaitingHybridScriptsJob);
        if (Shared::HybridJobVtable == nullptr || Shared::OriginalHybridJobVtable != jobVFtable)
        {
            auto* newVFtable = new uintptr_t[kJobVtableSlots]{};
            for (size_t i = 0; i < kJobVtableSlots; ++i)
            {
                if (!CheckMemory(reinterpret_cast<uintptr_t>(jobVFtable + i)))
                    break;
                newVFtable[i] = jobVFtable[i];
            }

            Shared::OriginalHybridJobVtable = jobVFtable;
            Shared::OriginalStepFunction = reinterpret_cast<Shared::JobStep_t>(jobVFtable[8]);
            newVFtable[8] = reinterpret_cast<uintptr_t>(&stepHook);

            delete[] Shared::HybridJobVtable;
            Shared::HybridJobVtable = newVFtable;
        }

        Shared::JobStepLocked = false;

        *reinterpret_cast<uintptr_t**>(Shared::LastWaitingHybridScriptsJob) =
            static_cast<uintptr_t*>(Shared::HybridJobVtable);
        LOGF("TaskScheduler", "Installed job step callback; original=%p", Shared::OriginalStepFunction);

        while (true)
        {
            uintptr_t currentDatamodel = task_scheduler::GetDataModel();

            if (currentDatamodel != Shared::LastDataModel || !IsGameLoaded(currentDatamodel))
            {
                LOGF("TaskScheduler", "DataModel changed/left (old=%p new=%p); resetting",
                     reinterpret_cast<void*>(Shared::LastDataModel), reinterpret_cast<void*>(currentDatamodel));
                Reset();
                Shared::LastDataModel = 0;
                Shared::LastWaitingHybridScriptsJob = 0;
                break;
            }

            Sleep(10);
        }
    }
}

void task_scheduler::RequestExecution(std::string Script)
{
    if (Script.empty())
        return;

    // Compile off the game thread so large scripts never stall a render/step frame.
    std::thread(
        [src = std::move(Script)]() mutable
        {
            std::string bytecode = Execution::CompileScript(std::move(src));
            std::lock_guard<std::mutex> lock(Shared::ExecutionRequestsMutex);
            Shared::CompiledExecutionRequests.push_back(std::move(bytecode));
        })
        .detach();
}

uintptr_t task_scheduler::GetJobByTypeName(const std::string& TypeName, uintptr_t DataModel)
{
    __try
    {
        uintptr_t task_scheduler = *reinterpret_cast<uintptr_t*>(Offsets::Scheduler::TaskScheduler);

        if (!task_scheduler)
            return 0;

        uintptr_t JobsStart = *reinterpret_cast<uintptr_t*>(task_scheduler + Offsets::Scheduler::JobStart);

        uintptr_t JobsEnd = *reinterpret_cast<uintptr_t*>(task_scheduler + Offsets::Scheduler::JobEnd);

        if (!JobsStart || !JobsEnd || JobsStart >= JobsEnd || (JobsEnd - JobsStart) % 0x10 != 0 ||
            (JobsEnd - JobsStart) / 0x10 > 65536)
            return 0;

        const size_t nameLen = TypeName.size();
        if (nameLen == 0 || nameLen >= 0x100)
            return 0;

        for (uintptr_t Current = JobsStart; Current < JobsEnd; Current += 0x10)
        {
            uintptr_t Job = *reinterpret_cast<uintptr_t*>(Current);

            if (!Job)
                continue;

            const uintptr_t nameAddress = Job + Offsets::Scheduler::JobTypeName;
            if (!CheckMemory(nameAddress + 0x18))
                continue;
            const size_t size = *reinterpret_cast<const size_t*>(nameAddress + 0x10);
            const size_t capacity = *reinterpret_cast<const size_t*>(nameAddress + 0x18);
            if (size != nameLen || capacity < size)
                continue;
            const char* candidate = capacity < 16 ? reinterpret_cast<const char*>(nameAddress)
                                                  : *reinterpret_cast<const char* const*>(nameAddress);
            if (candidate && CheckMemory(reinterpret_cast<uintptr_t>(candidate)) &&
                CheckMemory(reinterpret_cast<uintptr_t>(candidate) + nameLen))
            {
                if (memcmp(candidate, TypeName.c_str(), nameLen) != 0)
                    continue;
                if (DataModel)
                {
                    const uintptr_t Context =
                        *reinterpret_cast<uintptr_t*>(Job + ClientOffsets::jobs_offsets::scriptContext);
                    if (!Context || !CheckMemory(Context + ClientOffsets::ScriptContext::DataModel))
                        continue;
                    const uintptr_t Owner =
                        *reinterpret_cast<uintptr_t*>(Context + ClientOffsets::ScriptContext::DataModel);
                    if (Owner != DataModel && Owner + ClientOffsets::DataModel::InstanceSubobject != DataModel)
                        continue;
                }
                return Job;
            }
        }

        return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}
