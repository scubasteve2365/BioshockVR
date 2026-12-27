// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// Before VR starts: is there a 32-bit OpenXR runtime this game can load, and which add-ons (API layers) come with it.
// After a failure: what to tell the player. Everything here is for this game's process only, nothing in Windows changes.
#include "common.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static std::vector<std::string> g_keptOff;   // off switches of the add-ons left on
static std::string g_kept, g_stuck;          // names of add-ons left on: with an off switch, without one

static std::string Text(const std::string& path) {
    std::string t; if (FILE* f = fopen(path.c_str(), "rb")) { char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) t.append(b, n); fclose(f); }
    return t;
}
// The value behind a key: a text, or the first text of a list. Enough for these small files.
static std::string Json(const std::string& t, const char* key) {
    size_t at = t.find("\"" + std::string(key) + "\""); if (at == std::string::npos) return "";
    at = t.find(':', at + strlen(key) + 2); if (at == std::string::npos) return "";
    at = t.find_first_not_of(" \t\r\n[", at + 1); if (at == std::string::npos || t[at] != '"') {   // an object: {"NAME": "1"}
        if (at == std::string::npos || t[at] != '{') return "";
        at = t.find('"', at); if (at == std::string::npos) return "";
    }
    std::string o; for (at++; at < t.size() && t[at] != '"'; at++) { if (t[at] == '\\' && at + 1 < t.size()) at++; o += t[at]; }
    return o;
}
static std::string Beside(const std::string& manifest, const std::string& lib) {   // a DLL path may be relative to its manifest
    if (lib.empty() || (lib.size() > 1 && lib[1] == ':') || lib[0] == '\\' || lib[0] == '/') return lib;
    size_t cut = manifest.find_last_of("\\/"); return (cut == std::string::npos ? std::string() : manifest.substr(0, cut + 1)) + lib;
}
static int Bits(const std::string& dll) {   // 32, 64, 1 for anything else, 0 when it can't be read
    FILE* f = dll.empty() ? nullptr : fopen(dll.c_str(), "rb"); if (!f) return 0;
    IMAGE_DOS_HEADER d{}; DWORD sig = 0; IMAGE_FILE_HEADER h{};
    bool ok = fread(&d, sizeof d, 1, f) == 1 && d.e_magic == IMAGE_DOS_SIGNATURE && !fseek(f, d.e_lfanew, SEEK_SET) && fread(&sig, 4, 1, f) == 1 && sig == IMAGE_NT_SIGNATURE && fread(&h, sizeof h, 1, f) == 1;
    fclose(f); return !ok ? 0 : h.Machine == IMAGE_FILE_MACHINE_I386 ? 32 : h.Machine == IMAGE_FILE_MACHINE_AMD64 ? 64 : 1;
}
static std::string Problem(const std::string& manifest) {   // empty when this 32-bit game can load the runtime
    std::string t = Text(manifest); if (t.empty()) return "its file is missing or empty";
    int b = Bits(Beside(manifest, Json(t, "library_path"))); return b == 32 ? "" : b ? "its DLL is not 32-bit" : "its DLL is missing";
}
static bool Lab(const char* name) { char b[8]; return GetEnvironmentVariableA(name, b, sizeof b) != 0; }

void RuntimeCheck() {
    char v[1024]; if (GetEnvironmentVariableA("BIOSHOCKVR_LAB_RUNTIME", v, sizeof v)) SetEnvironmentVariableA("XR_RUNTIME_JSON", v);   // lab: lab.py sets its own
    DWORD n = GetEnvironmentVariableA("XR_RUNTIME_JSON", v, sizeof v), s = sizeof v; const char* from = "XR_RUNTIME_JSON";
    if (!n || n >= sizeof v) {
        from = "Windows";
        if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Khronos\\OpenXR\\1", "ActiveRuntime", RRF_RT_REG_SZ, nullptr, v, &s)) { Log("XR no 32-bit OpenXR runtime is set in Windows"); return; }
    }
    std::string p = Problem(v); Log("XR 32-bit runtime (set by %s) %s: %s", from, v, p.empty() ? "looks fine" : p.c_str());
}
// SteamVR's own 32-bit runtime, wherever SteamVR is. False when there is none this game can load.
bool RuntimeUseSteamVr() {
    char b[MAX_PATH]; std::string found; DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", b, sizeof b), s = sizeof b;
    if (n && n < sizeof b) {
        std::string r = Json(Text(std::string(b) + "\\openvr\\openvrpaths.vrpath"), "runtime");
        if (!r.empty() && Problem(r + "\\steamxr_win32.json").empty()) found = r + "\\steamxr_win32.json";
    }
    if (found.empty() && !RegGetValueA(HKEY_CURRENT_USER, "Software\\Valve\\Steam", "SteamPath", RRF_RT_REG_SZ, nullptr, b, &s)) {
        std::string r = std::string(b) + "\\steamapps\\common\\SteamVR\\steamxr_win32.json"; for (auto& c : r) if (c == '/') c = '\\';
        if (Problem(r).empty()) found = r;
    }
    if (Lab("BIOSHOCKVR_NO_FALLBACK")) found.clear();   // lab: test the message
    if (found.empty()) { Log("XR SteamVR has no 32-bit runtime this game can load"); return false; }
    Log("XR using SteamVR's runtime for this game only: %s", found.c_str()); return SetEnvironmentVariableA("XR_RUNTIME_JSON", found.c_str()) != 0;
}

static void Layer(const std::string& manifest, const char* root, bool offInWindows) {
    std::string t = Text(manifest), name = Json(t, "name"), off = Json(t, "disable_environment"), dll = Beside(manifest, Json(t, "library_path")); int b = Bits(dll);
    if (name.empty()) name = manifest;
    char kind[24]; if (b > 1) sprintf_s(kind, "%d-bit", b); else strcpy_s(kind, b ? "not for this PC" : "unreadable");
    const char* did = offInWindows ? "already off in Windows" : b == 32 ? "left on" : off.empty() ? "can't be loaded and has no off switch" : "switched off for this game";
    Log("XR add-on %s (%s), %s, %s. DLL %s, off switch %s", name.c_str(), root, kind, did, dll.c_str(), off.empty() ? "none" : off.c_str());
    if (offInWindows) return;
    if (b != 32 && !off.empty()) { SetEnvironmentVariableA(off.c_str(), "1"); return; }
    std::string& list = off.empty() ? g_stuck : g_kept; list += (list.empty() ? "" : ", ") + name; if (!off.empty()) g_keptOff.push_back(off);
}
void RuntimeLayers() {
    for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        HKEY key;   // a 32-bit process reads the 32-bit registry view, where this game's add-ons are
        if (RegOpenKeyExA(root, "SOFTWARE\\Khronos\\OpenXR\\1\\ApiLayers\\Implicit", 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; i++) {
            char m[1024]; DWORD nl = sizeof m, type = 0, data = 0, dl = sizeof data; LONG r = RegEnumValueA(key, i, m, &nl, nullptr, &type, (BYTE*)&data, &dl);
            if (r == ERROR_NO_MORE_ITEMS) break;
            if (r == ERROR_SUCCESS) Layer(m, root == HKEY_LOCAL_MACHINE ? "HKLM" : "HKCU", type == REG_DWORD && data != 0);
        }
        RegCloseKey(key);
    }
    char v[1024]; DWORD n = GetEnvironmentVariableA("BIOSHOCKVR_TEST_ADDON", v, sizeof v); if (n && n < sizeof v) Layer(v, "lab", false);   // lab: one more manifest to judge
    n = GetEnvironmentVariableA("XR_ENABLE_API_LAYERS", v, sizeof v);
    if (n && n < sizeof v) { Log("XR add-ons asked for with XR_ENABLE_API_LAYERS: %s", v); g_kept += (g_kept.empty() ? "" : ", ") + std::string(v); }
}
// An add-on failed to load. False when there is nothing left to switch off.
bool RuntimeWithoutLayers() {
    bool asked = GetEnvironmentVariableA("XR_ENABLE_API_LAYERS", nullptr, 0) != 0;
    if (Lab("BIOSHOCKVR_NO_FALLBACK") || (g_keptOff.empty() && !asked)) return false;
    for (auto& s : g_keptOff) SetEnvironmentVariableA(s.c_str(), "1");
    SetEnvironmentVariableA("XR_ENABLE_API_LAYERS", nullptr); return true;
}

// Plain words for the player: what is wrong and one thing to do.
void RuntimeExplain(int error, bool noLoader, char* o, size_t n) {
    std::string who = g_stuck.empty() ? g_kept : g_kept.empty() ? g_stuck : g_stuck + ", " + g_kept; if (who.size() > 300) who = who.substr(0, 297) + "...";
    if (noLoader) strcpy_s(o, n, "A file of the VR mod is missing: openxr_loader.dll.\n\nWhat to do: install the mod again, then start the game again.");
    else if (error == -51) strcpy_s(o, n, "This is a 32-bit game, and no VR software that works with 32-bit games was found on this PC.\n\nWhat to do: install SteamVR from Steam, or let Steam update it. Start SteamVR once, then start the game again.");
    else if (error == -32 || error == -36) sprintf_s(o, n, "An OpenXR add-on from another program can't be loaded and stops VR%s%s.\n\nWhat to do: switch that add-on off or uninstall it, then start the game again.", who.empty() ? "" : ": ", who.c_str());
    else if (error == -35) strcpy_s(o, n, "No headset was found.\n\nWhat to do: switch the headset on and connect it to the PC (SteamVR, or Virtual Desktop on a Quest). Wait until you see its home, then start the game again.");
    else if (error == -2) strcpy_s(o, n, "The headset's VR software reported a fault.\n\nWhat to do: close the game, restart SteamVR or Virtual Desktop and the headset, then start the game again.");
    else strcpy_s(o, n, "VR could not be set up.\n\nWhat to do: close the game, restart the headset and its software, then start the game again. If it keeps happening, send the file BioShockVR.log from the game's Build\\Final folder with your report.");
}
