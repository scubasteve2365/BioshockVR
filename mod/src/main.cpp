// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// Start, log, command file and the stats lines.
#include "common.h"
#include <psapi.h>
#include <timeapi.h>
#include <share.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

wchar_t g_dir[MAX_PATH];
uint8_t* g_base;
Settings g_set;
static FILE* g_log;
static CRITICAL_SECTION g_logCs;
static LARGE_INTEGER g_qpf, g_qp0;
bool SigsKnownExe();

double NowMs() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (t.QuadPart - g_qp0.QuadPart) * 1000.0 / g_qpf.QuadPart; }

void Log(const char* fmt, ...) {
    char b[1600]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    EnterCriticalSection(&g_logCs);
    if (g_log) { fprintf(g_log, "%9.3f %5lu %s\n", NowMs() / 1000, GetCurrentThreadId(), b); fflush(g_log); }
    LeaveCriticalSection(&g_logCs);
}

static LONG CALLBACK OnException(EXCEPTION_POINTERS* e) {
    DWORD c = e->ExceptionRecord->ExceptionCode;
    static volatile LONG n = 0, cpp = 0;   // C++ errors are often caught and harmless, so they have their own small count
    if (c == 0xE06D7363 ? InterlockedIncrement(&cpp) <= 6 : (c >> 28) == 0xC && InterlockedIncrement(&n) <= 8) {
        HMODULE m = nullptr; char name[MAX_PATH] = "?";
        void* at = e->ExceptionRecord->ExceptionAddress;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)at, &m);
        if (m) GetModuleFileNameA(m, name, MAX_PATH);
        const char* s = strrchr(name, '\\');
        Log("EXCEPTION %08lx at %s+%lX, address %08lx, eax %08lx ecx %08lx esi %08lx edi %08lx, tick %u", c, s ? s + 1 : name, (unsigned long)((uint8_t*)at - (uint8_t*)m),
            e->ExceptionRecord->NumberParameters > 1 ? (unsigned long)e->ExceptionRecord->ExceptionInformation[1] : 0ul,
            e->ContextRecord->Eax, e->ContextRecord->Ecx, e->ContextRecord->Esi, e->ContextRecord->Edi, g_tick.load());
        if (c == EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
        // Likely callers: values on the stack that point just behind a call in the exe.
        char t[300] = ""; int k = 0, got = 0; auto* sp = (uint32_t*)e->ContextRecord->Esp; auto* top = (uint32_t*)((NT_TIB*)NtCurrentTeb())->StackBase;
        uint32_t lo = (uint32_t)g_base + 0x1010, hi = (uint32_t)g_base + ((IMAGE_NT_HEADERS*)(g_base + ((IMAGE_DOS_HEADER*)g_base)->e_lfanew))->OptionalHeader.SizeOfCode;
        for (int i = 0; i < 1000 && sp + i < top && got < 16; i++) {
            uint32_t a = sp[i]; if (a < lo || a >= hi) continue;
            auto* p = (uint8_t*)a; if (p[-5] == 0xE8 || p[-2] == 0xFF || p[-3] == 0xFF || p[-6] == 0xFF) { k += snprintf(t + k, sizeof t - k, " +%X", (unsigned)(a - (uint32_t)g_base)); got++; }
        }
        Log("EXCEPTION callers%s", t);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void Run(char* line) {
    char* cmd = strtok(line, " \t\r\n");
    if (!cmd) return;
    char* args = strtok(nullptr, "\r\n");
    char none[] = "";
    if (!args) args = none;
    float v[4] = {}; sscanf(args, "%f %f %f %f", &v[0], &v[1], &v[2], &v[3]);
    Log("CMD %s %s", cmd, args);
    if (!strcmp(cmd, "part")) {   // part N show size x y dist
        int k[6] = {0, 1, 100, 0, 0, 100}; sscanf(args, "%d %d %d %d %d %d", &k[0], &k[1], &k[2], &k[3], &k[4], &k[5]); if (k[0] < 0 || k[0] >= kParts) return;
        auto& p = g_set.part[k[0]]; p.show = k[1]; p.size = k[2]; p.x = k[3]; p.y = k[4]; p.dist = k[5]; return;
    }
    struct { const char* n; std::atomic<int>* p; } ints[] = {{"inline", &g_set.forceInline}, {"stereo", &g_set.stereo}, {"test", &g_set.test}, {"view", &g_set.view},
        {"lens", &g_set.lens}, {"hud", &g_set.hud}, {"headlook", &g_set.headLook}, {"keepdrawing", &g_set.keepDrawing}, {"flatpitch", &g_set.flatPitch}, {"noheadset", &g_set.noHeadset}, {"aim", &g_set.aimMode}, {"hudmode", &g_set.hudMode}, {"picture", &g_set.picture},
        {"hudsize", &g_set.hudSize}, {"hudx", &g_set.hudX}, {"hudy", &g_set.hudY}, {"huddist", &g_set.hudDist}, {"developer", &g_set.developer}, {"monitor", &g_set.monitor}, {"guard", &g_set.guard}, {"trail", &g_set.trail}, {"bars", &g_set.bars}, {"fades", &g_set.fades}, {"edges", &g_set.edges}, {"gputimer", &g_set.gpuTimer}, {"nopanel", &g_set.noPanel},
        {"snapturn", &g_set.snapTurn}, {"turnspeed", &g_set.turnSpeed}, {"headbob", &g_set.headBob}, {"helmet", &g_set.helmet}, {"arrowup", &g_set.arrowUp}, {"arrowside", &g_set.arrowSide}, {"arrowdist", &g_set.arrowDist}, {"viewfwd", &g_set.viewFwd}, {"viewup", &g_set.viewUp}, {"solidflat", &g_set.solidFlat}, {"sleeve", &g_set.sleeve}, {"reach", &g_set.reach}, {"shimmer", &g_set.shimmer}};
    for (auto& i : ints) if (!strcmp(cmd, i.n)) { *i.p = (int)v[0]; return; }
    if (!strcmp(cmd, "worldscale")) { g_set.worldScale = (int)v[0]; SettingsScale(); return; }
    if (!strcmp(cmd, "scale")) { g_set.scale = v[0]; return; }
    if (!strcmp(cmd, "ipd")) { g_set.ipd = v[0]; return; }
    if (!strcmp(cmd, "cap")) { g_set.cap = v[0]; return; }
    if (!strcmp(cmd, "move")) { for (int i = 0; i < 3; i++) g_set.move[i] = v[i]; return; }
    if (!strcmp(cmd, "turn")) { for (int i = 0; i < 3; i++) g_set.turn[i] = v[i]; return; }
    if (!strcmp(cmd, "fakelens")) { for (int i = 0; i < 3; i++) g_set.fakeLens[i] = v[i]; return; }
    if (!strcmp(cmd, "fov")) { for (int i = 0; i < 4; i++) g_set.fov[i] = v[i]; return; }
    if (!strcmp(cmd, "graphics")) { GraphicsLoad((int)v[0]); return; }
    if (!strcmp(cmd, "padhook")) { PadHookTest(); return; }
    if (!strcmp(cmd, "padfeed")) { PadFeed(args); return; }
    if (!strcmp(cmd, "dump")) { PictureDump(args); return; }
    if (!strcmp(cmd, "menushot")) { MenuShot(args); return; }
    if (!strcmp(cmd, "snapshot")) { PictureSnapshot(args); return; }
    if (!strcmp(cmd, "labhead")) { XrLabHead(v[0]); return; }
    if (!strcmp(cmd, "panelalpha")) { XrPanelAlpha((int)v[0]); return; }
    if (!strcmp(cmd, "recenter")) { XrRecenter("lab"); return; }
    if (!strcmp(cmd, "note")) return;
    EngineCommand(cmd, args);
}

static void RunFile(const wchar_t* name, bool remove) {
    std::wstring p = std::wstring(g_dir) + name, t = p;
    if (remove) { t += L".run"; if (!MoveFileExW(p.c_str(), t.c_str(), MOVEFILE_REPLACE_EXISTING)) return; }
    FILE* f = _wfopen(t.c_str(), L"r");
    if (!f) return;
    char l[600];
    while (fgets(l, sizeof l, f)) Run(l);
    fclose(f);
    if (remove) DeleteFileW(t.c_str());
}

static DWORD WINAPI Main(void*) {
    timeBeginPeriod(1);
    Log("BioShock Remastered VR %s, built %s %s", MOD_VERSION, __DATE__, __TIME__);
    SettingsLoad();
    PadStart();
    XrStart();
    MenuStart();
    SigsScan();
    EngineInit();
    InputStart();
    SigsKnownExe();
    // The command file is a lab tool. It is only read when the lab's start file is there, which no player has.
    bool lab = GetFileAttributesW((std::wstring(g_dir) + L"vrlab_start.txt").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (lab) RunFile(L"vrlab_start.txt", false);
    double last = NowMs();
    for (;;) {
        Sleep(50);
        if (lab) RunFile(L"vrlab_command.txt", true);
        double now = NowMs();
        if (now - last >= 5000) {
            double s = (now - last) / 1000; last = now;
            EngineStats(s); PictureStats(s); XrStats(s);
            PROCESS_MEMORY_COUNTERS_EX m{}; m.cb = sizeof m;
            GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&m, sizeof m);
            MEMORYSTATUSEX g{}; g.dwLength = sizeof g; GlobalMemoryStatusEx(&g);
            Log("MEM private %u MB, address space free %u of %u MB", (unsigned)(m.PrivateUsage >> 20), (unsigned)(g.ullAvailVirtual >> 20), (unsigned)(g.ullTotalVirtual >> 20));
        }
    }
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        InitializeCriticalSection(&g_logCs);
        QueryPerformanceFrequency(&g_qpf); QueryPerformanceCounter(&g_qp0);
        GetModuleFileNameW(nullptr, g_dir, MAX_PATH);
        wchar_t* s = wcsrchr(g_dir, L'\\');
        bool game = s && !_wcsicmp(s + 1, L"BioshockHD.exe");
        if (s) s[1] = 0;
        g_base = (uint8_t*)GetModuleHandleW(nullptr);
        if (!game) return TRUE;  // some other program loaded this DLL: be a plain XInput
        MoveFileExW((std::wstring(g_dir) + L"BioShockVR.log").c_str(), (std::wstring(g_dir) + L"BioShockVR_previous.log").c_str(), MOVEFILE_REPLACE_EXISTING);   // a crash's log survives the next start
        g_log = _wfsopen((std::wstring(g_dir) + L"BioShockVR.log").c_str(), L"w", _SH_DENYNO);
        AddVectoredExceptionHandler(1, OnException);
        StreamRaise();
        WindowInit();
        CloseHandle(CreateThread(nullptr, 0, Main, nullptr, 0, nullptr));
    } else if (reason == DLL_PROCESS_DETACH && g_log && TryEnterCriticalSection(&g_logCs)) {   // missing after a hard crash
        fprintf(g_log, "%9.3f END the game's process closed in the normal way\n", NowMs() / 1000); fflush(g_log); LeaveCriticalSection(&g_logCs);
    }
    return TRUE;
}
