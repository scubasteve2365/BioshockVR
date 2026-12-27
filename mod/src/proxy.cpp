// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// xinput1_3.dll proxy: every export forwards to the real DLL. If xinput1_3_chain.dll sits next to the game (another
// mod that also wanted this name), that one is loaded instead of the system copy.
#include "common.h"
#include <string>
#include <mutex>
#include <MinHook.h>
#define DIRECTINPUT_VERSION 0x0800
#include <initguid.h>
#include <dinput.h>

static HMODULE g_real = nullptr;
static FARPROC g_fn[11] = {};
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK LoadReal(PINIT_ONCE, PVOID, PVOID*) {
    std::wstring chain = std::wstring(g_dir) + L"xinput1_3_chain.dll";
    if (GetFileAttributesW(chain.c_str()) != INVALID_FILE_ATTRIBUTES) {
        g_real = LoadLibraryW(chain.c_str());
        Log("PROXY chain xinput1_3_chain.dll %s", g_real ? "loaded" : "FAILED to load, using the system copy");
    }
    if (!g_real) {
        wchar_t sys[MAX_PATH];
        if (!GetSystemWow64DirectoryW(sys, MAX_PATH)) GetSystemDirectoryW(sys, MAX_PATH);
        for (const wchar_t* n : {L"\\xinput1_3.dll", L"\\xinput1_4.dll", L"\\xinput9_1_0.dll"}) {
            g_real = LoadLibraryW((std::wstring(sys) + n).c_str());
            if (g_real) { Log("PROXY real XInput is %ls%ls", sys, n); break; }
        }
    }
    if (!g_real) { Log("PROXY no real XInput found: no pad"); return TRUE; }
    const int ords[] = {2, 3, 4, 5, 6, 7, 8, 100, 101, 102, 103};
    for (int i = 0; i < 11; i++) g_fn[i] = GetProcAddress(g_real, MAKEINTRESOURCEA(ords[i]));
    return TRUE;
}
static FARPROC Fn(int i) { InitOnceExecuteOnce(&g_once, LoadReal, nullptr, nullptr); return g_fn[i]; }
template <class... A> static DWORD Call(int i, A... a) {
    FARPROC f = Fn(i);
    return f ? reinterpret_cast<DWORD(WINAPI*)(A...)>(f)(a...) : ERROR_DEVICE_NOT_CONNECTED;
}

// Empty pad slots are only asked once a second: XInput on an empty slot is slow.
static DWORD g_emptyUntil[4];
static bool PlayStationSlot(DWORD user) {   // the first slot without an Xbox pad
    for (DWORD i = 0; i < 4; i++) if (g_emptyUntil[i]) return i == user;
    return false;
}
DWORD PadRead(DWORD user, void* state) {
    if (user > 3) return ERROR_BAD_ARGUMENTS;
    DWORD now = GetTickCount(), r = ERROR_DEVICE_NOT_CONNECTED;
    if (!g_emptyUntil[user] || (int)(g_emptyUntil[user] - now) <= 0) {
        r = Call(0, user, state);
        g_emptyUntil[user] = r == ERROR_DEVICE_NOT_CONNECTED ? ((now + 1000) | 1) : 0;
    }
    if (r == ERROR_SUCCESS && state) PadXboxSeen((uint8_t*)state + 4);
    else if (state && PlayStationSlot(user) && PadPlayStation(state)) r = ERROR_SUCCESS;
    return r;
}
// Both sticks together open the mod menu, so the game must not see that as crouch and zoom. A single stick click reaches the
// game 70 ms late, or as a short press when it was let go sooner; two together never do.
static WORD Clicks(DWORD user, WORD now) {
    static struct { DWORD down[2], pulse[2]; bool given[2], both; } st[4]; auto& c = st[user]; const WORD bit[2] = {0x40, 0x80}; DWORD t = GetTickCount() | 1; WORD out = 0;
    if ((now & 0xC0) == 0xC0) c.both = true;
    if (!(now & 0xC0)) { if (c.both) { c.both = false; c.down[0] = c.down[1] = 0; } }
    for (int i = 0; i < 2; i++) {
        bool d = (now & bit[i]) != 0;
        if (d && !c.down[i]) { c.down[i] = t; c.given[i] = false; }
        if (c.both) { if (c.given[i] && d) out |= bit[i]; continue; }   // one that was already held stays held
        if (d && t - c.down[i] >= 70) { c.given[i] = true; out |= bit[i]; }
        if (!d && c.down[i]) { if (!c.given[i]) c.pulse[i] = t; c.down[i] = 0; }
        if (c.pulse[i]) { if (t - c.pulse[i] < 50) out |= bit[i]; else c.pulse[i] = 0; }
    }
    return out;
}
static thread_local bool g_ran = false;
static void ForGame(DWORD user, void* state) {   // what the game may see of this pad
    WORD* buttons = (WORD*)((uint8_t*)state + 4); WORD clicks = Clicks(user, *buttons);
    if (MenuBlocksGame()) memset(buttons, 0, 12);   // an idle pad while the mod menu is open
    else *buttons = (WORD)((*buttons & ~0xC0) | clicks);
    short* rightX = (short*)((uint8_t*)state + 12); if (PadLook(user, *buttons, *rightX)) *rightX = 0;
}
extern "C" {
DWORD WINAPI XInputGetState(DWORD user, void* state) {
    g_ran = true; DWORD r = PadRead(user, state); if (r == ERROR_SUCCESS && state) ForGame(user, state);
    return r;
}
DWORD WINAPI XInputSetState(DWORD user, void* v) {
    static int said = 0; if (v && *(DWORD*)v && said < 5) { said++; Log("PAD the game asks pad %lu to vibrate: %u %u", user, ((WORD*)v)[0], ((WORD*)v)[1]); }
    if (v && user < 4 && PadHasPlayStation() && PlayStationSlot(user)) { PadRumble(((WORD*)v)[0], ((WORD*)v)[1]); return ERROR_SUCCESS; }
    return Call(1, user, v);
}
DWORD WINAPI XInputGetCapabilities(DWORD user, DWORD flags, void* c) { return Call(2, user, flags, c); }
void WINAPI XInputEnable(BOOL on) { Call(3, on); }
DWORD WINAPI XInputGetDSoundAudioDeviceGuids(DWORD user, void* a, void* b) { return Call(4, user, a, b); }
DWORD WINAPI XInputGetBatteryInformation(DWORD user, BYTE type, void* i) { return Call(5, user, (DWORD)type, i); }
DWORD WINAPI XInputGetKeystroke(DWORD user, DWORD r, void* k) { return Call(6, user, r, k); }
DWORD WINAPI XInputGetStateEx(DWORD user, void* s) { return Call(7, user, s); }
DWORD WINAPI XInputWaitForGuideButton(DWORD a, DWORD b, void* c) { return Call(8, a, b, c); }
DWORD WINAPI XInputCancelGuideButtonWait(DWORD a) { return Call(9, a); }
DWORD WINAPI XInputPowerOffController(DWORD a) { return Call(10, a); }
}

// Steam's overlay (and other tools) can put a hook of their own on the function above and answer the game themselves. Then
// nothing we do in it counts, and the pad moved the player behind the open mod menu. So the game's import
// is led here first: this asks the function as the game did, hook and all, and looks whether our part ran.
static DWORD(WINAPI* volatile g_ask)(DWORD, void*) = XInputGetState;
static struct { std::atomic<DWORD> at{0}; uint8_t s[16]; std::mutex mx; } g_other;
static DWORD WINAPI GamePad(DWORD user, void* state) {
    g_ran = false; DWORD r = g_ask(user, state); static std::atomic<int> told{0};
    if (g_ran || r != ERROR_SUCCESS || !state) { if (g_ran && !(told.fetch_or(1) & 1)) Log("PAD the game's pad calls reach the mod"); return r; }
    if (!(told.fetch_or(2) & 2)) Log("PAD something else (Steam's overlay?) answers the game's pad calls: the mod now sits before it");
    { std::lock_guard<std::mutex> lk(g_other.mx); memcpy(g_other.s, state, 16); g_other.at = GetTickCount() | 1; }
    ForGame(user, state); return r;
}
bool PadFromOther(void* state) {   // a pad only that other hook knows, for the mod menu
    DWORD t = g_other.at; if (!t || GetTickCount() - t > 500) return false;
    std::lock_guard<std::mutex> lk(g_other.mx); memcpy(state, g_other.s, 16); return true;
}
static void PadImport() {
    auto* b = (uint8_t*)GetModuleHandleW(nullptr); auto* nt = (IMAGE_NT_HEADERS*)(b + ((IMAGE_DOS_HEADER*)b)->e_lfanew); int n = 0;
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress) for (auto* d = (IMAGE_IMPORT_DESCRIPTOR*)(b + dir.VirtualAddress); d->Name; d++) {
        if (_strnicmp((char*)b + d->Name, "xinput", 6) || !d->OriginalFirstThunk) continue;
        auto *o = (IMAGE_THUNK_DATA*)(b + d->OriginalFirstThunk), *f = (IMAGE_THUNK_DATA*)(b + d->FirstThunk);
        for (; o->u1.AddressOfData; o++, f++) {
            bool mine = IMAGE_SNAP_BY_ORDINAL(o->u1.Ordinal) ? IMAGE_ORDINAL(o->u1.Ordinal) == 2 : !strcmp(((IMAGE_IMPORT_BY_NAME*)(b + o->u1.AddressOfData))->Name, "XInputGetState");
            if (!mine) continue;
            DWORD was; if (!VirtualProtect(&f->u1.Function, 4, PAGE_READWRITE, &was)) continue;
            g_ask = (DWORD(WINAPI*)(DWORD, void*))f->u1.Function; f->u1.Function = (DWORD)GamePad; VirtualProtect(&f->u1.Function, 4, was, &was); n++;
        }
    }
    Log("PAD the game's pad import: %s", n ? "in hand" : "NOT found, only the mod's own function holds the pad back");
}

// ------------------------------------------------------------------------------------------------ mouse and keys through DirectInput
// While the mod menu is open the game sees a mouse and keyboard at rest. Releases still pass, so nothing sticks.
typedef HRESULT(__stdcall* GetState_t)(void*, DWORD, void*);
typedef HRESULT(__stdcall* GetData_t)(void*, DWORD, DIDEVICEOBJECTDATA*, DWORD*, DWORD);
static GetState_t o_state[2]; static GetData_t o_data[2]; static std::atomic<int> g_seen{0};
static void Saw(int bit, const char* how) { if (!(g_seen.fetch_or(bit) & bit)) Log("INPUT the game reads DirectInput %s", how); }
template <int N> static HRESULT __stdcall hkState(void* d, DWORD n, void* o) {
    HRESULT r = o_state[N](d, n, o); if (n == 256) Saw(1, "keys by state"); else Saw(2, "mouse by state");
    if (SUCCEEDED(r) && o && MenuBlocksGame()) memset(o, 0, n);
    return r;
}
template <int N> static HRESULT __stdcall hkData(void* d, DWORD sz, DIDEVICEOBJECTDATA* o, DWORD* n, DWORD flags) {
    HRESULT r = o_data[N](d, sz, o, n, flags); Saw(4, "by events");
    if (SUCCEEDED(r) && o && n && MenuBlocksGame()) { DWORD k = 0; for (DWORD i = 0; i < *n; i++) { auto* e = (DIDEVICEOBJECTDATA*)((uint8_t*)o + i * sz); if (!e->dwData) { if (k != i) memmove((uint8_t*)o + k * sz, e, sz); k++; } } *n = k; }
    return r;
}
// Lab only: padhook 1 answers the game's pad calls in our function's place, as Steam's overlay can.
static DWORD WINAPI FakeOther(DWORD user, void* state) { return PadRead(user, state); }
void PadHookTest() { void* o; Log("PAD lab hook on our function: %d", MH_CreateHook((void*)XInputGetState, (void*)FakeOther, &o) == MH_OK && MH_EnableHook((void*)XInputGetState) == MH_OK); }
void InputStart() {
    PadImport();
    HMODULE m = LoadLibraryW(L"dinput8.dll"); auto make = m ? (HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, void**, IUnknown*))GetProcAddress(m, "DirectInput8Create") : nullptr; if (!make) return;
    void* seen = nullptr;
    for (int w = 0; w < 2; w++) {
        IUnknown* di = nullptr; if (FAILED(make(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, w ? IID_IDirectInput8W : IID_IDirectInput8A, (void**)&di, nullptr))) continue;
        IUnknown* dev = nullptr; void** vt = *(void***)di;
        if (SUCCEEDED(((HRESULT(__stdcall*)(void*, REFGUID, void**, IUnknown*))vt[3])(di, GUID_SysMouse, (void**)&dev, nullptr))) {
            void** v = *(void***)dev;
            if (v[9] != seen) {
                seen = v[9]; void* s = v[9]; void* e = v[10];
                bool ok = MH_CreateHook(s, w ? (void*)hkState<1> : (void*)hkState<0>, (void**)&o_state[w]) == MH_OK && MH_CreateHook(e, w ? (void*)hkData<1> : (void*)hkData<0>, (void**)&o_data[w]) == MH_OK && MH_EnableHook(s) == MH_OK && MH_EnableHook(e) == MH_OK;
                Log("INPUT DirectInput %s: %s", w ? "W" : "A", ok ? "in hand" : "NOT hooked, the mouse reaches the game while the menu is open");
            }
            dev->Release();
        }
        di->Release();
    }
}
