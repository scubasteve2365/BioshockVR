// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// PlayStation pads. The game only knows Xbox pads (XInput), so the mod reads a DualSense, DualSense Edge or DualShock 4 itself
// over HID, by cable or Bluetooth, and hands it to the game in the first free Xbox slot. Report layouts are public (Linux
// hid-playstation, SDL). It only reads: a wireless pad is never asked for anything, because that changes its report format for every
// other program too. An Xbox pad that is in use always wins, so one pad seen twice (Steam Input turned on) never counts double.
#include "common.h"
#include <Xinput.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

static std::mutex g_mx; static XINPUT_GAMEPAD g_now{}; static DWORD g_packet = 0;   // what the PlayStation pad says
static std::atomic<bool> g_here{false}; static std::atomic<DWORD> g_dsUsed{0}, g_xUsed{0}; static std::atomic<int> g_kind{-1};
static std::atomic<uint32_t> g_rumble{0}; static HANDLE g_wake = nullptr, g_looked = nullptr;

static bool Pushed(short v) { return v > 8000 || v < -8000; }
bool PadUsed(const void* gamepad) {
    auto& p = *(const XINPUT_GAMEPAD*)gamepad;
    return p.wButtons || p.bLeftTrigger > 30 || p.bRightTrigger > 30 || Pushed(p.sThumbLX) || Pushed(p.sThumbLY) || Pushed(p.sThumbRX) || Pushed(p.sThumbRY);
}
static int Ago(DWORD t) { return t ? std::max((int)(GetTickCount() - t), 0) : 0x7FFFFFFF; }   // the stored time can be 1 ahead
void PadXboxSeen(const void* gamepad) { if (!PadUsed(gamepad)) return; g_xUsed = GetTickCount() | 1; if (Ago(g_dsUsed) > 300) g_kind = 0; }
bool PadPlayStation(void* state) {
    if (g_looked && WaitForSingleObject(g_looked, 1000) == WAIT_TIMEOUT) SetEvent(g_looked);   // the game asks once at its start whether there is a pad
    if (!g_here) return false;
    auto* s = (XINPUT_STATE*)state;
    { std::lock_guard<std::mutex> lk(g_mx); s->Gamepad = g_now; s->dwPacketNumber = g_packet; }
    if (Ago(g_xUsed) < 250) memset(&s->Gamepad, 0, sizeof s->Gamepad);
    return true;
}
bool PadHasPlayStation() { return g_here; }
void PadRumble(unsigned low, unsigned high) { uint32_t v = (low >> 8 & 255) << 8 | (high >> 8 & 255); if (g_rumble.exchange(v) != v && g_wake) SetEvent(g_wake); }
bool PadNamesPlayStation() { int row = g_set.controller; return row ? row == 2 : g_kind < 0 ? g_here.load() : g_kind == 1; }

// ------------------------------------------------------------------------------------------------ reports
static short Axis(int v, bool flip) { v = flip ? 255 - v : v; return (short)std::clamp((v - 128) * 32767 / 127, -32768, 32767); }
static bool Decode(const uint8_t* r, DWORD n, bool ds4, XINPUT_GAMEPAD* o) {
    const uint8_t *s, *b, *t;   // sticks, buttons, triggers
    if (r[0] == 0x01 && n >= 64 && n < 78 && !ds4) { s = r + 1; b = r + 8; t = r + 5; }
    else if (r[0] == 0x31 && n >= 64 && !ds4) { s = r + 2; b = r + 9; t = r + 6; }
    else if (r[0] == 0x11 && n >= 64 && ds4) { s = r + 3; b = r + 7; t = r + 10; }
    else if (r[0] == 0x01 && n >= 10) { s = r + 1; b = r + 5; t = r + 8; }   // DualShock 4 by cable, and both pads in Bluetooth's simple mode, which Windows pads to the longest report (78 bytes)
    else return false;
    static const WORD hat[8] = {1, 1 | 8, 8, 2 | 8, 2, 2 | 4, 4, 1 | 4};
    WORD w = (b[0] & 15) < 8 ? hat[b[0] & 15] : 0;
    static const struct { int at; uint8_t bit; WORD to; } k[] = {
        {0, 0x20, XINPUT_GAMEPAD_A}, {0, 0x40, XINPUT_GAMEPAD_B}, {0, 0x10, XINPUT_GAMEPAD_X}, {0, 0x80, XINPUT_GAMEPAD_Y},
        {1, 0x01, XINPUT_GAMEPAD_LEFT_SHOULDER}, {1, 0x02, XINPUT_GAMEPAD_RIGHT_SHOULDER}, {1, 0x10, XINPUT_GAMEPAD_BACK}, {1, 0x20, XINPUT_GAMEPAD_START},
        {1, 0x40, XINPUT_GAMEPAD_LEFT_THUMB}, {1, 0x80, XINPUT_GAMEPAD_RIGHT_THUMB}, {2, 0x02, XINPUT_GAMEPAD_BACK}};   // the last one is the touchpad's click
    for (auto& e : k) if (b[e.at] & e.bit) w |= e.to;
    *o = {w, t[0], t[1], Axis(s[0], false), Axis(s[1], true), Axis(s[2], false), Axis(s[3], true)};
    return true;
}
static const char* Format(const uint8_t* r, DWORD n, bool ds4) {
    if (r[0] == 0x31 || r[0] == 0x11) return "Bluetooth, full";
    return r[0] != 0x01 ? "unknown" : ds4 ? n == 64 ? "cable" : "Bluetooth, simple" : n >= 64 && n < 78 ? "cable" : "Bluetooth, simple";
}
static int g_lastId = -1; static DWORD g_lastLen = 0; static bool g_first = true;
static void Take(const uint8_t* r, DWORD n, bool ds4) {   // one report, whoever read it
    static int ids = 0, unknown = 0;
    if ((r[0] != g_lastId || n != g_lastLen) && ids++ < 20) Log("PAD report %02X, %lu bytes: %s", r[0], n, Format(r, n, ds4));
    g_lastId = r[0]; g_lastLen = n; XINPUT_GAMEPAD p{};
    if (!Decode(r, n, ds4, &p)) { if (unknown++ < 5) Log("PAD unknown report %02X, %lu bytes", r[0], n); return; }
    if (PadUsed(&p)) { if (g_first) { g_first = false; Log("PAD first input: buttons %04X", p.wButtons); } g_dsUsed = GetTickCount() | 1; g_kind = 1; }
    { std::lock_guard<std::mutex> lk(g_mx); if (memcmp(&p, &g_now, sizeof p)) { g_now = p; g_packet++; } }
    g_here = true; SetEvent(g_looked);
}
static void Gone() { g_here = false; std::lock_guard<std::mutex> lk(g_mx); g_now = {}; }
static uint32_t Crc(const uint8_t* p, int n) {   // the pads check it over Bluetooth, with 0xA2 in front
    uint32_t c = 0xFFFFFFFF;
    auto add = [&](uint8_t b) { c ^= b; for (int i = 0; i < 8; i++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0); };
    add(0xA2); for (int i = 0; i < n; i++) add(p[i]);
    return ~c;
}
static DWORD RumbleReport(uint8_t* o, bool ds4, bool bt, uint8_t big, uint8_t little) {
    memset(o, 0, 80); static uint8_t seq = 0; DWORD n; uint8_t* c = bt ? o + 3 : o + 1;
    if (ds4) { o[0] = bt ? 0x11 : 0x05; if (bt) o[1] = 0xC0; c[0] = 1; c[3] = little; c[4] = big; n = bt ? 78 : 32; }
    else { o[0] = bt ? 0x31 : 0x02; if (bt) { o[1] = (uint8_t)(seq++ << 4); o[2] = 0x10; } c[0] = 3; c[2] = little; c[3] = big; n = bt ? 78 : 48; }
    if (bt) { uint32_t k = Crc(o, 74); memcpy(o + 74, &k, 4); }
    return n;
}

// ------------------------------------------------------------------------------------------------ the pad
struct Found { std::wstring path; const char* name = nullptr; bool ds4 = false; };
static Found Find() {
    Found f; GUID hid; HidD_GetHidGuid(&hid);
    HDEVINFO set = SetupDiGetClassDevsW(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return f;
    SP_DEVICE_INTERFACE_DATA d{sizeof d};
    for (DWORD i = 0; !f.name && SetupDiEnumDeviceInterfaces(set, nullptr, &hid, i, &d); i++) {
        DWORD need = 0; SetupDiGetDeviceInterfaceDetailW(set, &d, nullptr, 0, &need, nullptr); std::vector<uint8_t> m(need + 8);
        auto* det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)m.data(); det->cbSize = sizeof *det;
        if (!SetupDiGetDeviceInterfaceDetailW(set, &d, det, need, nullptr, nullptr)) continue;
        // Windows is asked who it is: the path reads "vid_054c&pid_0ce6" by cable but "vid&0002054c_pid&0ce6" by Bluetooth.
        HANDLE h = CreateFileW(det->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr); if (h == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES a{sizeof a}; BOOL known = HidD_GetAttributes(h, &a); CloseHandle(h); if (!known || a.VendorID != 0x054C) continue;
        static const struct { USHORT id; const char* name; bool ds4; } k[] = {{0x0CE6, "DualSense", false}, {0x0DF2, "DualSense Edge", false},
            {0x05C4, "DualShock 4", true}, {0x09CC, "DualShock 4", true}, {0x0BA0, "DualShock 4 (USB adapter)", true}};
        for (auto& e : k) if (e.id == a.ProductID) { f.path = det->DevicePath; f.name = e.name; f.ds4 = e.ds4; }
    }
    SetupDiDestroyDeviceInfoList(set);
    return f;
}
static void Use(const Found& f) {   // until the pad goes away
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE; static int told = 0;
    HANDLE h = CreateFileW(f.path.c_str(), GENERIC_READ | GENERIC_WRITE, share, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr); bool canWrite = h != INVALID_HANDLE_VALUE;
    if (!canWrite) h = CreateFileW(f.path.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) { if (told++ < 3) Log("PAD %s found but Windows would not open it, error %lu", f.name, GetLastError()); return; }
    HIDP_CAPS caps{}; PHIDP_PREPARSED_DATA pp = nullptr;
    if (HidD_GetPreparsedData(h, &pp)) { HidP_GetCaps(pp, &caps); HidD_FreePreparsedData(pp); }
    bool bt = caps.InputReportByteLength > 64;
    Log("PAD %s connected by %s, usage %X/%X, report %u bytes, rumble %s", f.name, bt ? "Bluetooth" : "cable", caps.UsagePage, caps.Usage, caps.InputReportByteLength, !canWrite ? "not possible" : bt ? "only while it sends full reports" : "on");
    std::vector<uint8_t> r(std::max<int>(caps.InputReportByteLength, 64)); OVERLAPPED in{}, out{};
    in.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); out.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    uint32_t shaking = 0; bool pending = false; DWORD err = 0; g_lastId = -1; g_first = true;
    for (;;) {
        if (!pending) {
            ResetEvent(in.hEvent);
            if (!ReadFile(h, r.data(), (DWORD)r.size(), nullptr, &in) && GetLastError() != ERROR_IO_PENDING) { err = GetLastError(); break; }
            pending = true;
        }
        HANDLE w[2] = {in.hEvent, g_wake};
        if (WaitForMultipleObjects(2, w, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
            uint32_t v = g_rumble; if (!canWrite || v == shaking || (bt && g_lastId == 0x01)) continue;   // a write would switch a wireless pad out of its simple format
            uint8_t o[80]; DWORD n = RumbleReport(o, f.ds4, bt, (uint8_t)(v >> 8), (uint8_t)v), wrote = 0; ResetEvent(out.hEvent);
            if (!WriteFile(h, o, n, nullptr, &out) && GetLastError() != ERROR_IO_PENDING) { Log("PAD rumble could not be sent, error %lu", GetLastError()); canWrite = false; continue; }
            if (WaitForSingleObject(out.hEvent, 200) != WAIT_OBJECT_0) CancelIoEx(h, &out);
            if (!GetOverlappedResult(h, &out, &wrote, TRUE)) { Log("PAD rumble was not taken, error %lu", GetLastError()); canWrite = false; continue; }
            static int said = 0; if (!shaking && said++ < 3) Log("PAD rumble %u %u sent", v >> 8, v & 255);
            shaking = v; continue;
        }
        DWORD n = 0; if (!GetOverlappedResult(h, &in, &n, FALSE)) { err = GetLastError(); pending = false; break; }
        pending = false; Take(r.data(), n, f.ds4);
    }
    Gone();
    Log("PAD %s gone, error %lu", f.name, err);
    CloseHandle(in.hEvent); CloseHandle(out.hEvent); CloseHandle(h);
}
static DWORD WINAPI Loop(void*) {
    for (;;) { Found f = Find(); if (f.name) Use(f); SetEvent(g_looked); Sleep(1000); }
}
// Lab: each line of the file is "milliseconds report-in-hex". The report is repeated every 8 ms for that long, like a DualSense
// does, through the same reader as a real pad's. Only the lab's command file can start it.
static DWORD WINAPI Feed(void* v) {
    std::string name = (char*)v; free(v); FILE* f = fopen(name.c_str(), "r"); if (!f) { Log("PAD feed: no file %s", name.c_str()); return 0; }
    Log("PAD feed %s", name.c_str()); g_lastId = -1; g_first = true; char l[600];
    while (fgets(l, sizeof l, f)) {
        int ms = 0, at = 0, k = 0; unsigned b; uint8_t r[128] = {}; DWORD n = 0; if (sscanf(l, "%d %n", &ms, &at) != 1) continue;
        while (n < sizeof r && sscanf(l + at, "%2x%n", &b, &k) == 1) { r[n++] = (uint8_t)b; at += k; }
        for (double end = NowMs() + ms; n && NowMs() < end; Sleep(8)) Take(r, n, false);
    }
    fclose(f); Gone(); Log("PAD feed done"); return 0;
}
void PadFeed(const char* file) { CloseHandle(CreateThread(nullptr, 0, Feed, _strdup(file), 0, nullptr)); }
void PadStart() {
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr); g_looked = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CloseHandle(CreateThread(nullptr, 0, Loop, nullptr, 0, nullptr));
}
