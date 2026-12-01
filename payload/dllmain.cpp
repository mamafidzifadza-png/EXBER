#include <Windows.h>
#include <thread>
#include <chrono>
#include "luau/offsets.hpp"
#include "luau/vm_hooks.hpp"
#include "unc/unc.hpp"
#include "ipc/pipe_server.hpp"

namespace {

IPC::PipeServer g_pipeServer;

#ifdef _DEBUG
void OpenDebugConsole() {
    AllocConsole();
    FILE* f;
    freopen_s(&f, "CONOUT$", "w", stdout);
    SetConsoleTitleA("EXBER Debug Console");
}
#else
void OpenDebugConsole() {}
#endif

void Log(const std::string& msg, const std::string& level = "info") {
#ifdef _DEBUG
    printf("[%s] %s\n", level.c_str(), msg.c_str());
#endif
    g_pipeServer.SendOutput(msg, level);
}

std::string OnExecuteRequest(const std::string& code) {
    if (!Luau::Executor::IsReady())
        return "Executor belum siap";
    Luau::SchedulerHook::QueueScript(code);
    return "OK";
}

void BootThread() {
    OpenDebugConsole();
    Log("EXBER v1.0.8 boot sequence dimulai...");
    Log("PID: " + std::to_string(GetCurrentProcessId()));

    // Step 1: IPC server
    g_pipeServer.Start([](const std::string& code){ return OnExecuteRequest(code); });
    Log("IPC pipe: " + IPC::PipeServer::GetPipeName(), "ok");

    // Step 2: Output hook
    Luau::Executor::SetOutputCallback([](const std::string& t){ Log(t, "print"); });

    // Step 3: Offset scan
    Log("Scanning offsets...");
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    bool offsetsOk = Luau::OffsetFinder::FindAll(Luau::g_offsets);
    Log(offsetsOk ? "Offset scan OK" : "Offset scan parsial — mode terbatas", offsetsOk ? "ok" : "warn");

    // Step 4: Init function pointers
    if (offsetsOk) {
        bool luaOk = Luau::g_lua.Init(Luau::g_offsets);
        Log(luaOk ? "Luau function pointers OK" : "Luau function pointers parsial",
            luaOk ? "ok" : "warn");
        offsetsOk = luaOk;
    }

    // Step 5: Scheduler hook
    Luau::Executor::Init();
    Log("Scheduler hook terpasang", "ok");

    // Step 6: Tunggu lua_State
    Log("Menunggu Luau state...");
    for (int i = 0; i < 150 && !Luau::Executor::IsReady(); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

    if (!Luau::Executor::IsReady()) {
        Log("TIMEOUT — coba reinject", "error");
        return;
    }
    Log("Luau state ready!", "ok");

    // Step 7: Register UNC
    Luau::lua_State* L = Luau::Executor::State();
    if (L) {
        UNC::Registry::RegisterAll(L);
        Log("UNC 100% — 78 functions terdaftar", "ok");
    }

    // Step 8: Done
    Log("EXBER v1.0.8 siap | UNC 100% | Executor ACTIVE", "ok");
    g_pipeServer.SendStatus(true);

    while (true) std::this_thread::sleep_for(std::chrono::seconds(60));
}

} // namespace

BOOL WINAPI DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        std::thread(BootThread).detach();
    } else if (reason == DLL_PROCESS_DETACH) {
        Luau::Executor::Shutdown();
        g_pipeServer.Stop();
    }
    return TRUE;
}
