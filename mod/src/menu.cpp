// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// The mod menu, Phase 1 rows only. It runs on its own small thread, so it works on every screen of the game; the XR
// thread draws it (menudraw.cpp). Opens with both sticks held for half a second, or Insert, which the game only uses on
// its warning and photo grading screens. While it is open the game gets no pad, key or mouse input, and after closing
// nothing reaches the game until every key and button is released.
#include "common.h"
#include <Xinput.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

enum Id { Recenter, HudMode, AimMode, Pitch, Resolution, Close, Size, Horizontal, Vertical, Distance, Scale, Snap, SnapTurn, TurnSpeed, HeadBob, Helmet, Part, Show, PartReset, Picture, Controller, MenuSounds, SmoothEdges, Baseline, Fastest, ViewFwd, ViewUp };
struct Row { Id id; const char* label; bool button; };
static const char* kPart[kParts + 1] = {"Whole HUD", "Health and EVE", "Weapon and ammo", "Money and messages", "Prompts", "Subtitles and tips", "Radio picture"};
static std::atomic<int> g_part{0};   // the HUD tab's rows are about this
static const int kTabCount = 5, kHudTab = 3, kModTab = 4;
static const char* kTabs[kTabCount] = {"General", "Graphics", "Comfort", "HUD", "Mod Menu"};
static std::vector<Row> Rows(int tab) {
    if (tab == 0) {
        return {{Recenter, "Recenter", true}, {HudMode, "HUD mode", false}, {AimMode, "Aim mode", false}, {Pitch, "Decoupled pitch", false}, {Scale, "World scale", false}, {Snap, "Take snapshot", true}, {Close, "Close", true}};
    }
    if (tab == 1) return {{Resolution, "Resolution", false}, {SmoothEdges, "Smooth edges", false}, {Baseline, "Load VR baseline settings", true}, {Fastest, "Load best VR performance", true}};
    if (tab == 2) return {{ViewFwd, "View forward", false}, {ViewUp, "View height", false}, {SnapTurn, "Snap turn", false}, {TurnSpeed, "Turn speed", false}, {HeadBob, "Head bob", false}, {Helmet, "Diving helmet", false}};
    if (tab == kHudTab && g_part) return {{Part, "HUD part", false}, {Show, "Show", false}, {Size, "Size", false}, {Horizontal, "Horizontal position", false}, {Vertical, "Vertical position", false}, {Distance, "Distance", false}, {PartReset, "Put this part back", true}};
    std::vector<Row> r = {{Size, "Size", false}, {Horizontal, "Horizontal position", false}, {Vertical, "Vertical position", false}, {Distance, "Distance", false}};
    if (tab == kHudTab) { r.insert(r.begin(), {Part, "HUD part", false}); }
    else { r.push_back({Picture, "Picture", false}); r.push_back({Controller, "Controller", false}); r.push_back({MenuSounds, "Menu sounds", false}); }
    return r;
}
static std::atomic<bool> g_open{false}, g_block{false};
static int g_tab = 0, g_row = 0; static bool g_keyboard = false; static double g_snapAt = 0;
static int g_armed = 0, g_done = 0;   // the settings button that waits for its second press, and the one just used
static std::mutex g_mx; static MenuSnapshot g_out;
bool MenuBlocksGame() { return g_block; }
void MenuGet(MenuSnapshot* o) { std::lock_guard<std::mutex> lk(g_mx); *o = g_out; }

static bool OnePart() { return g_tab == kHudTab && g_part; }
static std::atomic<int>& Placement(Id id) {
    bool m = g_tab == kModTab;
    if (OnePart()) { auto& p = g_set.part[g_part - 1]; return id == Size ? p.size : id == Horizontal ? p.x : id == Vertical ? p.y : p.dist; }
    return id == Size ? (m ? g_set.menuSize : g_set.hudSize) : id == Horizontal ? (m ? g_set.menuX : g_set.hudX) : id == Vertical ? (m ? g_set.menuY : g_set.hudY) : (m ? g_set.menuDist : g_set.hudDist);
}
static void Value(Id id, char* o, size_t n) {
    o[0] = 0;
    switch (id) {
        case HudMode: strcpy_s(o, n, g_set.hudMode ? "Follows Head" : "Fixed"); break;
        case AimMode: strcpy_s(o, n, g_set.aimMode ? "Head Aim" : "Traditional controls"); break;
        case Pitch: strcpy_s(o, n, g_set.flatPitch ? "On" : "Off"); break;
        case Picture: if (g_set.picture) strcpy_s(o, n, g_set.picture == 1 ? "Steady" : "Panel"); else sprintf_s(o, n, "Auto (%s)", XrOnVirtualDesktop() ? "Steady" : "Panel"); break;
        case Baseline: case Fastest: strcpy_s(o, n, g_armed == id ? "Press again" : g_done == id ? "Done" : ""); break;
        case SmoothEdges: strcpy_s(o, n, g_set.edges == 0 ? "Off" : g_set.edges == 1 ? "On" : "On, sharper"); break;
        case MenuSounds: { static const char* const k[4] = {"Off", "Low", "Medium", "High"}; strcpy_s(o, n, k[g_set.sound & 3]); break; }
        case Controller: if (g_set.controller) strcpy_s(o, n, g_set.controller == 1 ? "Xbox" : "PlayStation"); else sprintf_s(o, n, "Auto (%s)", PadNamesPlayStation() ? "PlayStation" : "Xbox"); break;
        case Resolution: sprintf_s(o, n, "%d%%", g_set.resolution.load()); break;
        case Scale: sprintf_s(o, n, "%d%%", g_set.worldScale.load()); break;
        case Size: sprintf_s(o, n, "%d%%", Placement(id).load()); break;
        case Part: strcpy_s(o, n, kPart[g_part]); break;
        case Show: strcpy_s(o, n, g_set.part[g_part - 1].show ? "On" : "Off"); break;
        case Horizontal: { int v = Placement(id); if (v) sprintf_s(o, n, "%d\xC2\xB0 %s", abs(v), v < 0 ? "left" : "right"); else strcpy_s(o, n, OnePart() ? "As the game has it" : "Centre"); break; }
        case Vertical: { int v = Placement(id); if (v) sprintf_s(o, n, "%d\xC2\xB0 %s", abs(v), v < 0 ? "down" : "up"); else strcpy_s(o, n, OnePart() ? "As the game has it" : "Eye height"); break; }
        case SnapTurn: if (g_set.snapTurn) sprintf_s(o, n, "%d\xC2\xB0", g_set.snapTurn.load()); else strcpy_s(o, n, "Off"); break;
        case TurnSpeed: sprintf_s(o, n, "%d%%", g_set.turnSpeed.load()); break;
        case HeadBob: strcpy_s(o, n, g_set.headBob ? "On" : "Off"); break;
        case Helmet: strcpy_s(o, n, g_set.helmet == 0 ? "Wide" : g_set.helmet == 1 ? "Original" : "Hidden"); break;
        case ViewFwd: { int v = g_set.viewFwd; if (v) sprintf_s(o, n, "%d cm %s", abs(v), v < 0 ? "back" : "forward"); else strcpy_s(o, n, "0"); break; }
        case ViewUp: { int v = g_set.viewUp; if (v) sprintf_s(o, n, "%d cm %s", abs(v), v < 0 ? "down" : "up"); else strcpy_s(o, n, "0"); break; }
        case Distance: if (OnePart()) sprintf_s(o, n, "%d%%", Placement(id).load()); else sprintf_s(o, n, "%.1f m", Placement(id) / 100.f); break;
        default: break;
    }
}
static void Explain(Id id, char* o, size_t n) {
    const char* what = g_tab == kModTab ? "this menu" : OnePart() ? "this part" : "the HUD";
    switch (id) {
        case Recenter: strcpy_s(o, n, "Puts the view, the HUD and this menu straight in front of where you are looking now. Your headset's own recenter does the same."); break;
        case HudMode: strcpy_s(o, n, g_set.hudMode ? "Follows Head: the HUD moves with your head and is always in front of you. The game's own menus still stand still in the room."
                                                  : "Fixed: the HUD stands still in the room, straight ahead. It does not move when you move your head."); break;
        case AimMode: strcpy_s(o, n, g_set.aimMode ? "Head Aim: the weapon points where you look, and you walk where you look. The stick or mouse still turns your body."
                                                   : "Traditional controls: the right stick or the mouse aims and turns. Your head looks around freely and never moves the aim."); break;
        case Pitch: strcpy_s(o, n, g_set.flatPitch ? "On: aiming up and down moves only the weapon and the crosshair. The world stays level."
                                                   : "Off: aiming up and down with the stick or mouse also tilts the view, as in the normal game."); break;
        case Resolution: {
            int w, h, rw = 0, rh = 0; PictureSize(&w, &h); XrWaitSize(&rw, &rh, 0); int p = g_set.resolution;
            sprintf_s(o, n, "Sharpness of each eye. 100%% is the size your headset asks for. Takes effect the next time you start the game. Now: %d x %d. Next start: %d x %d.", w, h, (rw * p / 100 + 4) / 8 * 8, (rh * p / 100 + 4) / 8 * 8); break; }
        case Scale: strcpy_s(o, n, "How big the world feels. Lower makes everything smaller, higher makes everything bigger. At 100% your eyes are about 1.7 metres above the floor. It changes at once."); break;
        case Snap: strcpy_s(o, n, "Closes the menu, waits three seconds, then saves both eyes and the HUD as pictures in the game's vrlab_snaps folder."); break;
        case Picture: strcpy_s(o, n, g_set.picture == 1 ? "Steady: the HUD and menus are drawn into the picture of each eye. Choose this if they smear or lean when you turn your head."
                                                 : g_set.picture == 2 ? "Panel: your headset's software shows the HUD and menus itself. The sharpest choice. If they smear or lean when you turn your head, choose Steady."
                                                 : "Auto: Steady with Virtual Desktop, Panel with everything else. Changes how the HUD, the game's menus and this menu are shown."); break;
        case Baseline: strcpy_s(o, n, "Puts the game's graphics back to what this mod starts with: Distortion, Real Time Reflection, Water Ripple, bloom and Vertical Sync off, shadows and glow on, Anisotropic Filter 4x, Smooth edges On, sharper. Your HUD, menu and comfort settings stay. Press twice."); break;
        case Fastest: strcpy_s(o, n, "The same as VR baseline, but with moving shadows and the glow around lights off too and Smooth edges Off, for the highest frame rate. Load VR baseline settings brings them back. Your HUD, menu and comfort settings stay. Press twice."); break;
        case SmoothEdges: strcpy_s(o, n, g_set.edges == 0 ? "Off: jagged edges stay as they are, unless you turn on Antialiasing in the game's own graphics options." : g_set.edges == 1 ? "On: smooths jagged edges with the game's own Antialiasing. The picture gets a little softer."
                                                     : "On, sharper: smooths jagged edges and then sharpens the picture a little, so it does not look soft."); break;
        case MenuSounds: strcpy_s(o, n, "How loud this menu's own clicks are. Off makes it silent. The game's sounds are not changed."); break;
        case Controller: strcpy_s(o, n, "Which button names this menu shows. Auto follows the controller you are using. Xbox and PlayStation controllers both work whatever you choose. The game's own screens do not change."); break;
        case Close: strcpy_s(o, n, "Closes this menu. Holding both sticks or pressing Insert also opens and closes it."); break;
        case Part: strcpy_s(o, n, "Choose what the rows below change: the whole HUD, or one part of it. Parts you have not changed stay where the game has them. All parts move with the whole HUD."); break;
        case Show: strcpy_s(o, n, g_set.part[g_part - 1].show ? "On: this part is shown whenever the game shows it." : g_part == 4 ? "Off: prompts are never shown, so you won't see what you can pick up or use." : "Off: this part is never shown."); break;
        case PartReset: strcpy_s(o, n, "Shows this part again at its normal place, size and distance."); break;
        case Size: if (OnePart()) strcpy_s(o, n, "How big this part looks. 100% is the game's own size on the HUD."); else sprintf_s(o, n, "How big %s looks. 100%% is about 50 degrees wide.", what); break;
        case Horizontal: sprintf_s(o, n, "Moves %s left or right.", what); break;
        case Vertical: sprintf_s(o, n, "Moves %s up or down.", what); break;
        case SnapTurn: strcpy_s(o, n, g_set.aimMode ? "Turns your body in steps when you flick the right stick sideways, instead of smoothly."
                                                    : "Turns your body in steps instead of smoothly. Only works with Aim mode on Head Aim, because with Traditional controls the right stick also aims."); break;
        case TurnSpeed: strcpy_s(o, n, "How fast the right stick turns you. 100% is the game's own speed. It does not change the mouse or looking up and down."); break;
        case HeadBob: strcpy_s(o, n, g_set.headBob ? "On: the view moves a little with each step, as in the normal game." : "Off: the view stays steady while you walk."); break;
        case Helmet: strcpy_s(o, n, g_set.helmet == 0 ? "The helmet you wear late in the game, with a window wide enough for both eyes." : g_set.helmet == 1 ? "The helmet as the game made it for one eye. Each eye sees a different part of the window." : "The helmet is not shown."); break;
        case ViewFwd: strcpy_s(o, n, "Moves your eyes forward or back. 0 is where a recenter puts you. Your weapon moves with you. Walls stop it, so you never look through them."); break;
        case ViewUp: strcpy_s(o, n, "Raises or lowers your eyes, so you feel taller or shorter. 0 is where a recenter puts you. Your weapon moves with you. Ceilings stop it. World scale also changes how tall you feel."); break;
        case Distance: if (OnePart()) strcpy_s(o, n, "How far away this part stands, compared with the whole HUD. It keeps the size you see."); else sprintf_s(o, n, "How far away %s stands. It keeps the size you see.", what); break;
    }
}
static void Publish() {
    MenuSnapshot s; auto rows = Rows(g_tab);
    s.open = g_open; s.problem = XrState() == 3; s.tab = g_tab; s.tabs = kTabCount; s.row = g_row; s.rows = (int)rows.size();
    for (int i = 0; i < kTabCount; i++) strcpy_s(s.tabName[i], kTabs[i]);
    for (int i = 0; i < s.rows; i++) { strcpy_s(s.r[i].label, rows[i].label); Value(rows[i].id, s.r[i].value, sizeof s.r[i].value); s.r[i].button = rows[i].button; }
    if (s.problem) strcpy_s(s.explain, XrProblemText()); else Explain(rows[g_row].id, s.explain, sizeof s.explain);
    strcpy_s(s.hint, g_keyboard ? "Page Up / Page Down: tabs     Arrows: choose and change     Enter: select     Esc: close" : PadNamesPlayStation() ? "L1 / R1: tabs     Up / Down: choose     Left / Right: change     Cross: select     Circle: close" : "LB / RB: tabs     Up / Down: choose     Left / Right: change     A: select     B: close");
    int w, h; PictureSize(&w, &h); double p = XrPeriod();
    if (s.problem) { strcpy_s(s.hint, g_keyboard ? "Press Enter to play without VR" : PadNamesPlayStation() ? "Press Cross to play without VR" : "Press A to play without VR"); sprintf_s(s.readout, "%s   BioShock Remastered VR %s", XrProblem(), MOD_VERSION); } else
    sprintf_s(s.readout, "%s   %.0f Hz   %d x %d per eye   BioShock Remastered VR %s", XrRuntime(), p > 0 ? 1 / p : 0.0, w, h, MOD_VERSION);
    std::lock_guard<std::mutex> lk(g_mx); g_out = s;
}

static void Open(bool on, const char* how) {
    if (on == g_open) return;
    g_open = on; g_armed = g_done = 0; if (on) g_block = true;
    MenuSound(on ? Sound::Open : Sound::Close);
    Log("MENU %s (%s)", on ? "opened" : "closed", how);
}
static bool Step(std::atomic<int>& v, int by, int lo, int hi) { int n = v + by; n = n < lo ? lo : n > hi ? hi : n; if (n == v) return false; v = n; return true; }
static void Change(const Row& r, int d) {
    bool c = false;
    switch (r.id) {
        case HudMode: g_set.hudMode = !g_set.hudMode; c = true; break;
        case AimMode: g_set.aimMode = !g_set.aimMode; c = true; break;
        case Pitch: g_set.flatPitch = !g_set.flatPitch; c = true; break;
        case Picture: g_set.picture = (g_set.picture + d + 3) % 3; c = true; break;
        case SmoothEdges: g_set.edges = (g_set.edges + d + 3) % 3; c = true; break;
        case MenuSounds: c = Step(g_set.sound, d, 0, 3); break;
        case Controller: g_set.controller = (g_set.controller + d + 3) % 3; c = true; break;
        case Resolution: c = Step(g_set.resolution, d * 5, 50, 150); break;
        case Scale: c = Step(g_set.worldScale, d * 5, 30, 200); SettingsScale(); break;
        case Part: g_part = (g_part + d + kParts + 1) % (kParts + 1); MenuSound(Sound::Change); return;
        case Show: { auto& s = g_set.part[g_part - 1].show; s = !s; c = true; break; }
        case Size: if (OnePart()) c = Step(Placement(r.id), d * 5, 40, 250); else c = Step(Placement(r.id), d * 5, g_tab == kModTab ? 50 : 40, g_tab == kModTab ? 160 : 200); break;
        case Horizontal: case Vertical: c = Step(Placement(r.id), d, OnePart() ? -60 : -45, OnePart() ? 60 : 45); break;
        case SnapTurn: c = Step(g_set.snapTurn, d * 15, 0, 90); break;
        case TurnSpeed: c = Step(g_set.turnSpeed, d * 5, 25, 200); break;
        case HeadBob: g_set.headBob = !g_set.headBob; c = true; break;
        case Helmet: c = Step(g_set.helmet, d, 0, 2); break;
        case ViewFwd: c = Step(g_set.viewFwd, d * 5, -100, 100); break;
        case ViewUp: c = Step(g_set.viewUp, d * 5, -100, 100); break;
        case Distance: if (OnePart()) c = Step(Placement(r.id), d * 5, 40, 300); else c = Step(Placement(r.id), d * 10, 50, g_tab == kModTab ? 500 : 1000); break;
        default: break;
    }
    MenuSound(c ? Sound::Change : Sound::Refuse); if (!c) return;
    char v[48]; Value(r.id, v, sizeof v); Log("MENU %s%s%s, %s: %s", kTabs[g_tab], OnePart() ? ", " : "", OnePart() ? kPart[g_part] : "", r.label, v);
    SettingsSave();
}
static void Press(const Row& r) {
    if (r.id == Recenter) { XrRecenter("menu"); MenuSound(Sound::Change); }
    else if (r.id == Close) Open(false, "Close row");
    else if (r.id == Snap) { Open(false, "snapshot"); g_snapAt = NowMs() + 3000; }
    else if (r.id == Baseline || r.id == Fastest) {
        if (g_armed != r.id) { g_armed = r.id; g_done = 0; MenuSound(Sound::Move); return; }
        g_armed = 0; g_done = r.id; Log("MENU %s: %s", kTabs[g_tab], r.label); GraphicsLoad(r.id == Baseline ? 1 : 2); MenuSound(Sound::Change);
    }
    else if (r.id == PartReset) { auto& p = g_set.part[g_part - 1]; p.show = 1; p.size = p.dist = 100; p.x = p.y = 0; Log("MENU HUD, %s: put back", kPart[g_part]); SettingsSave(); MenuSound(Sound::Change); }
    else Change(r, 1);
}

// First step at once, then after 0.4 s every 0.1 s.
struct Repeat { double since = 0, last = 0; bool Go(bool held, double now) { if (!held) { since = 0; return false; } if (!since) { since = last = now; return true; } if (now - since > 400 && now - last > 100) { last = now; return true; } return false; } };
struct Edge { bool was = false; bool Go(bool now) { bool r = now && !was; was = now; return r; } };

static DWORD WINAPI Loop(void*) {
    Repeat up, down, left, right; Edge a, b, lb, rb, lt, rt, ins, enter, esc, back, pu, pd; double both = 0; bool used = false;
    for (;;) {
        Sleep(g_open ? 6 : 12);
        double now = NowMs();
        XINPUT_GAMEPAD p{}; bool pad = false;
        for (DWORD i = 0; i < 4; i++) { XINPUT_STATE s{}; if (PadRead(i, &s) == ERROR_SUCCESS && (!pad || (!PadUsed(&p) && PadUsed(&s.Gamepad)))) { p = s.Gamepad; pad = true; } }   // the pad in use, or the first one
        if (!pad) { XINPUT_STATE s{}; if (PadFromOther(&s)) { p = s.Gamepad; pad = true; } }
        DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid); bool front = pid == GetCurrentProcessId();
        auto key = [&](int vk) { return front && (GetAsyncKeyState(vk) & 0x8000); };
        // Open and close
        bool sticks = (p.wButtons & (XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB)) == (XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB);
        if (!sticks) { both = 0; used = false; } else if (!both) both = now;
        if (sticks && !used && now - both >= 500) { used = true; g_keyboard = false; Open(!g_open, PadNamesPlayStation() ? "both sticks, PlayStation names" : "both sticks"); }
        if (ins.Go(key(VK_INSERT))) { g_keyboard = true; Open(!g_open, "Insert"); }
        bool u = key(VK_UP) || (p.wButtons & XINPUT_GAMEPAD_DPAD_UP) || p.sThumbLY > 18000, d = key(VK_DOWN) || (p.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) || p.sThumbLY < -18000;
        bool l = key(VK_LEFT) || (p.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) || p.sThumbLX < -18000, r = key(VK_RIGHT) || (p.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) || p.sThumbLX > 18000;
        bool eA = a.Go(p.wButtons & XINPUT_GAMEPAD_A), eB = b.Go(p.wButtons & XINPUT_GAMEPAD_B), eEnter = enter.Go(key(VK_RETURN)), eEsc = esc.Go(key(VK_ESCAPE)), eBack = back.Go(key(VK_BACK));
        bool prev = lb.Go(p.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) | lt.Go(p.bLeftTrigger > 100) | pu.Go(key(VK_PRIOR)), next = rb.Go(p.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) | rt.Go(p.bRightTrigger > 100) | pd.Go(key(VK_NEXT));
        bool sU = up.Go(u && !d, now), sD = down.Go(d && !u, now), sL = left.Go(l && !r, now), sR = right.Go(r && !l, now);
        if (p.wButtons || p.bLeftTrigger > 100 || p.bRightTrigger > 100) g_keyboard = false;
        static bool told = false; if (!told && XrState() == 3 && PictureUp()) { told = true; g_keyboard = !pad; Open(true, "VR did not start"); }   // a flat game is never silent
        if (g_open && XrState() == 3) {
            if (eEnter || eEsc) g_keyboard = true;
            if (eA || eB || eEnter || eEsc || eBack) Open(false, "the message was read");
            Publish();
        } else if (g_open) {
            if (key(VK_UP) || key(VK_DOWN) || key(VK_LEFT) || key(VK_RIGHT) || eEnter || key(VK_PRIOR) || key(VK_NEXT)) g_keyboard = true;
            if (prev || next) { g_tab = (g_tab + (next ? 1 : kTabCount - 1)) % kTabCount; g_row = 0; MenuSound(Sound::Tab); }
            auto rows = Rows(g_tab); int n = (int)rows.size(); if (g_row >= n) g_row = n - 1;
            if (sU) g_row = (g_row + n - 1) % n;
            if (sD) g_row = (g_row + 1) % n;
            if (sU || sD || prev || next) g_armed = g_done = 0;
            if (sU || sD) MenuSound(Sound::Move);
            if ((sL || sR) && !rows[g_row].button) Change(rows[g_row], sR ? 1 : -1);
            if (eA || eEnter) Press(rows[g_row]);
            if (eB || eEsc || eBack) Open(false, eB ? "B" : "key");
            Publish();
        } else if (g_block) {
            // Hold the game's input back until everything is let go.
            bool held = p.wButtons || p.bLeftTrigger > 30 || p.bRightTrigger > 30 || abs(p.sThumbLX) > 9000 || abs(p.sThumbLY) > 9000 || abs(p.sThumbRX) > 9000 || abs(p.sThumbRY) > 9000;
            for (int vk = 1; vk < 0xFF && !held; vk++) if (vk != VK_LBUTTON && vk != VK_RBUTTON && vk != VK_CAPITAL && vk != VK_NUMLOCK && vk != VK_SCROLL && key(vk)) held = true;
            if (!held) g_block = false;
            Publish();
        }
        if (g_snapAt && now >= g_snapAt) {
            g_snapAt = 0; SYSTEMTIME t; GetLocalTime(&t); char name[64];
            sprintf_s(name, "BioShockVR_%04d%02d%02d_%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond); PictureSnapshot(name);
        }
    }
}
void MenuStart() { Publish(); CloseHandle(CreateThread(nullptr, 0, Loop, nullptr, 0, nullptr)); }
