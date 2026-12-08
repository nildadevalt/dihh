#include "client/env/libs/raknet/raknet.hpp"
#include "core/communication/communication.hpp"
#include "core/diagnostics/crash_handler.hpp"
#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "core/module_info.hpp"
#include "core/scheduler/scheduler.hpp"
#include "handler/tp_handler.hpp"
#include "renderer/graphics.hpp"
#include "utils/utils.hpp"

#include <windows.h>

#include <filesystem>
#include <thread>

void raknetwatcher()
{
    while (true)
    {
        uintptr_t RakNet = 0;
        while (!(RakNet = task_scheduler::GetJobByTypeName("Net Peer Send")))
        {
            Sleep(250);
        }

        Raknet::InitializeHook(RakNet);

        while (task_scheduler::GetJobByTypeName("Net Peer Send") != 0)
        {
        }

        Raknet::ResetHook();
    }
}

void MainThread(HMODULE hModule)
{
    // Logs.log is runtime gated: %APPDATA%\Orion\logs.on must exist. See FeatureGates::Logs().
    LogFile::Init();
    LOGF("Module", "Execution diagnostics build started; pid=%lu", GetCurrentProcessId());
    char appdata[MAX_PATH] = {};
    if (GetEnvironmentVariableA(("APPDATA"), appdata, MAX_PATH) && appdata[0] != '\0')
        Shared::workspace_folder =
            std::filesystem::path(appdata) / ModuleInfo::ExecutorName / ModuleInfo::WorkspaceSubdir;
    else
        Shared::workspace_folder = std::filesystem::path(ModuleInfo::WorkspaceSubdir);

    {
        std::error_code ec;
        if (!std::filesystem::exists(Shared::workspace_folder, ec))
            std::filesystem::create_directories(Shared::workspace_folder, ec);
    }

    Communication::Initialize();

    TpHandler::Initialize();

    module::core::graphics::graphics->initialize();

    // Disabled at startup to test whether RakPeer vtable hook / busy-wait triggers Error 268.
    // std::thread(raknetwatcher).detach();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
    if (ul_reason_for_call == DLL_PROCESS_ATTACH)
    {

        DisableThreadLibraryCalls(hModule);

        // creates Logs.log next to Module.dll

#ifdef _DEBUG
        CrashHandler::Initialize();
#endif

        std::thread(MainThread, hModule).detach();
    }

    return TRUE;
}
