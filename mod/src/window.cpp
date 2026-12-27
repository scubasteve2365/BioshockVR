// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// The eye-size picture and the window on the monitor. In its default borderless mode the game asks Windows for the desktop
// size and makes the window and the back buffer that big. We answer those questions with the eye size, for calls from the
// game's exe only. Once the picture exists the real window becomes a normal 1920x1080 one in the middle of the monitor,
// and the game goes on believing its window is eye size. Its display mode stays borderless whatever its options menu or
// its ini say, because any other mode would swap the eye-size picture for a monitor-size one.
#include "common.h"
#include <MinHook.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

static int g_ew = 0, g_eh = 0; static bool g_fixed = false;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static HANDLE g_ready;   // set when the game code hooks below are in, or can't be
static HWND g_hwnd; static WNDPROC g_proc; static std::atomic<int> g_cw{0}, g_ch{0};   // the real client area once it is a window
static int(WINAPI* o_metrics)(int); static BOOL(WINAPI* o_rect)(HWND, RECT*); static BOOL(WINAPI* o_move)(HWND, int, int, int, int, BOOL);
static BOOL(WINAPI* o_client)(HWND, RECT*); static BOOL(WINAPI* o_toClient)(HWND, POINT*); static BOOL(WINAPI* o_toScreen)(HWND, POINT*);
static int(WINAPI* o_map)(HWND, HWND, POINT*, UINT); static BOOL(WINAPI* o_clip)(const RECT*); static BOOL(WINAPI* o_pos)(HWND, HWND, int, int, int, int, UINT);

// The first question waits for the headset's answer. That is the one moment the game waits, before it has a window.
static BOOL CALLBACK Decide(PINIT_ONCE, PVOID, PVOID*) {
    if (!g_fixed) {
        int w, h; double t0 = NowMs();
        if (!XrWaitSize(&w, &h, 45000)) { Log("WINDOW no eye size (VR did not start): the game keeps the desktop size"); return TRUE; }
        int p = g_set.resolution; int ew = (w * p / 100 + 4) / 8 * 8, eh = (h * p / 100 + 4) / 8 * 8;
        int top = ew > eh ? ew : eh; if (top > 8192) { ew = ew * 8192 / top / 8 * 8; eh = eh * 8192 / top / 8 * 8; }
        g_ew = ew; g_eh = eh;
        Log("WINDOW eye size %dx%d = %d%% of the headset's %dx%d, waited %.0f ms", g_ew, g_eh, p, w, h, NowMs() - t0);
    }
    if (WaitForSingleObject(g_ready, 10000) != WAIT_OBJECT_0) Log("WINDOW the display mode hooks are late");
    return TRUE;
}
static bool Eye() { InitOnceExecuteOnce(&g_once, Decide, nullptr, nullptr); return g_ew > 0; }

// ------------------------------------------------------------------------------------------------ the game's questions
// The monitor shows the middle of the eye picture with the 16:9 menu page over all of it. The game places its mouse on a
// page as high as its picture, so a spot on the monitor is turned into the spot of that page the game knows.
static void ToGame(POINT* p) { p->x = lround(g_ew * 0.5 + ((p->x + 0.5) / g_cw - 0.5) * g_eh * 16 / 9); p->y = lround((p->y + 0.5) / g_ch * g_eh); }
static void FromGame(POINT* p) { p->x = lround(((p->x - g_ew * 0.5) * 9 / 16 / g_eh + 0.5) * g_cw); p->y = lround((double)p->y / g_eh * g_ch); }
static bool Mine(HWND h) { return g_cw && h && h == g_hwnd; }

static int WINAPI hkMetrics(int i) { return (i == SM_CXSCREEN || i == SM_CYSCREEN) && Eye() ? (i == SM_CXSCREEN ? g_ew : g_eh) : o_metrics(i); }
static BOOL WINAPI hkRect(HWND h, RECT* r) {
    if (r && h == GetDesktopWindow() && Eye()) { *r = {0, 0, g_ew, g_eh}; return TRUE; }
    return o_rect(h, r);
}
static BOOL WINAPI hkClient(HWND h, RECT* r) { if (r && Mine(h)) { *r = {0, 0, g_ew, g_eh}; return TRUE; } return o_client(h, r); }
static BOOL WINAPI hkToClient(HWND h, POINT* p) { BOOL r = o_toClient(h, p); if (r && Mine(h)) ToGame(p); return r; }
static BOOL WINAPI hkToScreen(HWND h, POINT* p) { if (p && Mine(h)) FromGame(p); return o_toScreen(h, p); }
static int WINAPI hkMap(HWND a, HWND b, POINT* p, UINT n) {
    if (p && Mine(a)) for (UINT i = 0; i < n; i++) FromGame(p + i);
    int r = o_map(a, b, p, n);
    if (p && Mine(b)) for (UINT i = 0; i < n; i++) ToGame(p + i);
    return r;
}
static BOOL WINAPI hkClip(const RECT* r) {   // the game locks the mouse to its window: the real one
    RECT c; if (!r || !g_cw || !GetClientRect(g_hwnd, &c)) return o_clip(r);
    MapWindowPoints(g_hwnd, nullptr, (POINT*)&c, 2); return o_clip(&c);
}
// Windows cuts a window down to the monitor's size unless it is told not to ask the window.
static BOOL WINAPI hkMove(HWND h, int x, int y, int w, int ht, BOOL paint) {
    if (Mine(h)) return TRUE;
    if (g_ew && w == g_ew && ht == g_eh) return SetWindowPos(h, nullptr, x, y, w, ht, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING | (paint ? 0 : SWP_NOREDRAW));
    return o_move(h, x, y, w, ht, paint);
}
static BOOL WINAPI hkPos(HWND h, HWND after, int x, int y, int w, int ht, UINT f) { return o_pos(h, after, x, y, w, ht, Mine(h) ? f | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER : f); }

static bool Import(const char* dll, const char* fn, void* to, void** orig) {
    auto* nt = (IMAGE_NT_HEADERS*)(g_base + ((IMAGE_DOS_HEADER*)g_base)->e_lfanew);
    auto* d = (IMAGE_IMPORT_DESCRIPTOR*)(g_base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; d->Name; d++) {
        if (_stricmp((char*)g_base + d->Name, dll) || !d->OriginalFirstThunk) continue;
        auto* n = (IMAGE_THUNK_DATA*)(g_base + d->OriginalFirstThunk); auto* a = (IMAGE_THUNK_DATA*)(g_base + d->FirstThunk);
        for (; n->u1.AddressOfData; n++, a++) {
            if (IMAGE_SNAP_BY_ORDINAL(n->u1.Ordinal) || strcmp(((IMAGE_IMPORT_BY_NAME*)(g_base + n->u1.AddressOfData))->Name, fn)) continue;
            DWORD old; if (!VirtualProtect(&a->u1.Function, 4, PAGE_READWRITE, &old)) return false;
            *orig = (void*)a->u1.Function; a->u1.Function = (DWORD)(uintptr_t)to;
            VirtualProtect(&a->u1.Function, 4, old, &old);
            return true;
        }
    }
    return false;
}
static bool g_answers = false;   // every question about the window is ours to answer, so it may differ from what the game thinks

void WindowInit() {
    g_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    // Lab: vrlab_size.txt beside the exe holds "width height" and replaces the headset's size.
    int w = 0, h = 0;
    if (FILE* f = _wfopen((std::wstring(g_dir) + L"vrlab_size.txt").c_str(), L"r")) { if (fscanf(f, "%d %d", &w, &h) != 2) w = h = 0; fclose(f); }
    if (w >= 640 && h >= 480 && w <= 8192 && h <= 8192) { g_ew = w; g_eh = h; g_fixed = true; Log("WINDOW lab size %dx%d", w, h); }
    bool a = Import("user32.dll", "GetSystemMetrics", (void*)hkMetrics, (void**)&o_metrics);
    bool b = Import("user32.dll", "GetWindowRect", (void*)hkRect, (void**)&o_rect), c = Import("user32.dll", "MoveWindow", (void*)hkMove, (void**)&o_move);
    struct { const char* n; void* to; void** o; } rest[] = {{"GetClientRect", (void*)hkClient, (void**)&o_client}, {"ScreenToClient", (void*)hkToClient, (void**)&o_toClient}, {"ClientToScreen", (void*)hkToScreen, (void**)&o_toScreen},
        {"MapWindowPoints", (void*)hkMap, (void**)&o_map}, {"ClipCursor", (void*)hkClip, (void**)&o_clip}, {"SetWindowPos", (void*)hkPos, (void**)&o_pos}};
    g_answers = a && b && c;
    for (auto& i : rest) if (!Import("user32.dll", i.n, i.to, i.o)) { g_answers = false; Log("WINDOW %s is not in hand", i.n); }
    Log("WINDOW desktop questions answered: size %s, area %s, move %s, all %s", a ? "yes" : "NO", b ? "yes" : "NO", c ? "yes" : "NO", g_answers ? "yes" : "NO");
}

// ------------------------------------------------------------------------------------------------ the game's display mode
typedef bool(__thiscall* ModeFn)(void*, int);
typedef int(__thiscall* SetResFn)(void*, uint8_t*, int, int, int, int, int, int);
typedef void(__thiscall* ResizeFn)(uint8_t*, HWND, int, int, int, int, int);
static ModeFn o_mode; static SetResFn o_setRes; static ResizeFn o_resize; static bool g_modeSafe = false, g_made = false;
static bool __fastcall hkMode(void* self, void*, int mode) {   // Apply in the options, and its "go back" countdown
    if (Eye() && mode != 2) { Log("WINDOW the game's options asked for display mode %d: kept borderless", mode); mode = 2; }
    return o_mode(self, mode);
}
static int __fastcall hkSetRes(void* self, void*, uint8_t* vp, int w, int h, int full, int a, int b, int c) {
    if (Eye()) {
        if (g_made) { Log("WINDOW the game asked for %dx%d, full screen %d: the picture stays as it is", w, h, full); return 1; }
        w = g_ew; h = g_eh; full = 0;
    }
    int r = o_setRes(self, vp, w, h, full, a, b, c);
    if (Eye() && !g_made) {   // the swap chain exists now: the opening films go to the headset and the window too
        uint8_t* holder = *(uint8_t**)((uint8_t*)self + 0xD4); uint8_t* dev = holder ? *(uint8_t**)(holder + 4) : nullptr; auto* swap = dev ? *(IDXGISwapChain**)(dev + 0x224) : nullptr;
        if (swap) { g_made = true; PictureAttach(swap); }
        Log("WINDOW picture made %dx%d, swap chain %p", w, h, swap);
    }
    return r;
}
static void __fastcall hkResize(uint8_t* vp, void*, HWND parent, int full, int w, int h, int x, int y) {
    if (Eye()) {
        uint8_t* client = *(uint8_t**)(vp + 0x1C); int* mode = client ? (int*)(client + 0xE4) : nullptr;
        Log("WINDOW the game sizes its window: full screen %d, %dx%d, display mode %d", full, w, h, mode ? *mode : -1);
        if (mode && *mode != 2) { Log("WINDOW display mode %d from the game's settings: borderless instead", *mode); *mode = 2; }
        full = 0; w = g_ew; h = g_eh;
    }
    o_resize(vp, parent, full, w, h, x, y);
}
void WindowHooks(bool minhook) {
    auto put = [&](const char* name, void* to, void** orig) {
        uint8_t* at = minhook ? Sig(name) : nullptr; bool ok = at && MH_CreateHook(at, to, orig) == MH_OK && MH_EnableHook(at) == MH_OK;
        Log("HOOK %s: %s", name, ok ? "in place" : "off"); return ok;
    };
    bool a = put("UWindowsViewport::ResizeViewport", (void*)hkResize, (void**)&o_resize), b = put("Options: apply display mode", (void*)hkMode, (void**)&o_mode), c = put("UD3DRenderDevice11::SetRes", (void*)hkSetRes, (void**)&o_setRes);
    g_modeSafe = a && b && c;
    SetEvent(g_ready);
}

// ------------------------------------------------------------------------------------------------ the real window, keys and mouse
static UINT g_msg; static bool g_shaping = false;
static void Shape(HWND h) {   // on the window's own thread
    // Real pixels, also when Windows scales the desktop.
    typedef DPI_AWARENESS_CONTEXT(WINAPI * SetDpi)(DPI_AWARENESS_CONTEXT);
    auto setDpi = (SetDpi)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext");
    DPI_AWARENESS_CONTEXT was = setDpi ? setDpi(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) : nullptr;
    MONITORINFO mi{}; mi.cbSize = sizeof mi; GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi); RECT wa = mi.rcWork; int ww = wa.right - wa.left, wh = wa.bottom - wa.top;
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE; int cw = g_set.windowW; RECT o;
    for (int t = 0;; t++) { o = {0, 0, cw, cw * 9 / 16}; AdjustWindowRect(&o, style, FALSE); if (t == 12 || (o.right - o.left <= ww && o.bottom - o.top <= wh)) break; cw = cw > 1600 ? 1600 : cw > 1280 ? 1280 : cw * 4 / 5; }
    int ow = o.right - o.left, oh = o.bottom - o.top;
    g_shaping = true;
    SetWindowLongPtrW(h, GWL_STYLE, style);
    SetWindowPos(h, HWND_NOTOPMOST, wa.left + (ww - ow) / 2, wa.top + (wh - oh) / 2, ow, oh, SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOSENDCHANGING | SWP_SHOWWINDOW);
    // The frame can be another size than Windows said (scaled desktops), so the picture's area is corrected once.
    RECT c{}; GetClientRect(h, &c);
    if (c.right != cw || c.bottom != cw * 9 / 16) { SetWindowPos(h, nullptr, 0, 0, ow + cw - c.right, oh + cw * 9 / 16 - c.bottom, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING); GetClientRect(h, &c); }
    SetWindowTextW(h, L"BioShock Remastered");
    g_shaping = false;
    if (was) setDpi(was);
    RECT seen{}; GetClientRect(h, &seen);   // in the units the game's own calls use
    if (seen.right < 200 || seen.bottom < 100) { Log("WINDOW could not be made: client area %ldx%ld", c.right, c.bottom); return; }
    g_ch = seen.bottom; g_cw = seen.right;
    Log("WINDOW on the monitor: %ldx%ld (%ldx%ld in the game's units), work area %dx%d, the game's picture stays %dx%d", c.right, c.bottom, seen.right, seen.bottom, ww, wh, g_ew, g_eh);
}
static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (g_msg && m == g_msg) { Shape(h); return 0; }
    if (g_shaping || g_cw) switch (m) {   // the game must not hear that its window has another size
        case WM_SIZE: case WM_SIZING: case WM_WINDOWPOSCHANGING: case WM_WINDOWPOSCHANGED: case WM_GETMINMAXINFO: case WM_STYLECHANGING: case WM_STYLECHANGED: case WM_NCCALCSIZE: case WM_DISPLAYCHANGE:
            return DefWindowProcW(h, m, w, l);
        case WM_SYSKEYDOWN: if (w == VK_RETURN) return 0; break;   // Alt+Enter
    }
    // Releases always go through, so nothing the game holds down gets stuck.
    if (m == WM_KEYDOWN && w == VK_INSERT) return 0;   // the mod menu's key; the menu reads it itself
    if (MenuBlocksGame()) switch (m) {
        case WM_KEYDOWN: case WM_CHAR: case WM_DEADCHAR: case WM_MOUSEMOVE: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: case WM_INPUT:
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK: case WM_MBUTTONDBLCLK: case WM_XBUTTONDBLCLK:
            return m == WM_INPUT ? DefWindowProcW(h, m, w, l) : 0;
    }
    if (g_cw && m >= WM_MOUSEFIRST && m <= WM_XBUTTONDBLCLK && m != WM_MOUSEWHEEL) { POINT p{(short)LOWORD(l), (short)HIWORD(l)}; ToGame(&p); l = MAKELPARAM((WORD)(short)p.x, (WORD)(short)p.y); }
    return CallWindowProcW(g_proc, h, m, w, l);
}
void WindowKeys(HWND game) {
    if (!game || game == g_hwnd) return;
    g_cw = g_ch = 0; g_hwnd = game; g_proc = (WNDPROC)SetWindowLongPtrW(game, GWLP_WNDPROC, (LONG_PTR)Proc);
    Log("WINDOW %p messages %s", game, g_proc ? "in hand" : "NOT in hand: the mod menu can't keep keys from the game");
    if (g_proc && g_ew && g_answers && g_modeSafe && g_set.windowW) { g_msg = RegisterWindowMessageW(L"BioShockVR.Window"); PostMessageW(game, g_msg, 0, 0); }
    else Log("WINDOW stays as the game made it (VR width %d, questions %d, display mode in hand %d, wanted width %d)", g_ew, g_answers, g_modeSafe, g_set.windowW.load());
}
