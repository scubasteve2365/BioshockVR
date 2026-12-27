// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// The game side: draws both eyes in one game tick, moves the camera, sets the lens, brackets the Flash HUD and keeps
// the tick at the headset's rate. The way in (draw twice from the gameplay call only, draw on the game thread) was
// learned from the notes of VR-Stereo-Hub/bioshock-trilogy-vr (MIT, commit 41f004b). The code and addresses are our own.
#include "common.h"
#include "trace.h"
#include <MinHook.h>
#include <intrin.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

std::atomic<uint32_t> g_tick{0};
static const float kPi = 3.14159265f;

// ------------------------------------------------------------------------------------------------ safe reads
static bool Peek(const void* p, void* out, size_t n) {
    __try { memcpy(out, p, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
template <class T> static T Rd(const void* base, uint32_t off, T def = T()) {
    T v; return base && Peek((const uint8_t*)base + off, &v, sizeof v) ? v : def;
}
static uint8_t* Ptr(const void* base, uint32_t off) { return Rd<uint8_t*>(base, off, nullptr); }
template <class T> static bool Wr(void* base, uint32_t off, T v) { __try { *(T*)((uint8_t*)base + off) = v; return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
// The class name the compiler left in front of an object's function table, so no table address is needed.
static bool IsClass(const void* obj, const char* name) {
    uint8_t *vt = Ptr(obj, 0), *col = vt ? Ptr(vt - 4, 0) : nullptr, *type = Ptr(col, 12); char n[64] = {};
    return type && Peek(type + 8, n, sizeof n - 1) && !strncmp(n, ".?AV", 4) && !strncmp(n + 4, name, strlen(name)) && !strcmp(n + 4 + strlen(name), "@@");
}

// ------------------------------------------------------------------------------------------------ hooks and state
typedef int(__fastcall* DrawFn)(void*, void*, uint8_t* viewport, int a2, int a3, int a4);
typedef void(__fastcall* CalcViewFn)(void*, void*, void** actor, float* loc, int* rot);
typedef void(__fastcall* FinishFn)(uint8_t*, void*);
typedef float*(__fastcall* ProjFn)(float*, void*, float, float, float, float, float, float);
typedef void(__fastcall* FlushFn)(void*, void*, uint8_t* scene, uint32_t* group);
typedef void(__fastcall* DrainFn)(uint8_t*, void*);
typedef void(__fastcall* BeginFn)(void*, void*, int, int, int, int, int, float, float, float, float);
typedef void(__fastcall* EndFn)(void*, void*);
static DrawFn o_draw; static CalcViewFn o_calc; static FinishFn o_finish; static ProjFn o_proj; static FlushFn o_flush;
static DrainFn g_drain; static BeginFn o_begin; static EndFn o_end;
static uint8_t *g_drawRet, *g_calcRet, **g_mgr, **g_engine, **g_platform;
typedef void*(__thiscall* TraceFn)(void*, void* source, const float* start, const float* end, const float* extent, unsigned flags); typedef void*(__thiscall* TraceNextFn)(void*); typedef void(__thiscall* TraceEndFn)(void*);
static TraceFn g_traceFn; static TraceNextFn g_traceNext; static TraceEndFn g_traceEnd;

static struct { std::atomic<uint32_t> steady, other, pairs, calc, finish, proj, flush, threaded, begin, end, beginOutside, woken; } C;

static DWORD g_thread;            // the thread inside our gameplay Draw, 0 when none
static int g_eye = -1;            // the eye being drawn, -1 one picture
static bool g_raw = false;        // this draw must go through untouched (tests)
static bool g_zero = false;       // this draw runs through every hook but changes nothing
static int g_inFinish = 0;
static Views g_views;             // the views this tick is drawn with
static bool g_probe = false;
static float g_axes[9];           // the camera axes we asked for: forward, right, up
static float g_lastLoc[3];        // where the last eye stood
static FrameInfo g_info;          // what the headset has to know about this tick
static uint8_t *g_pc, *g_actor;   // the player's controller and the actor the camera sits on
static bool g_menuUp = false;     // a game menu is open
static bool Ours() { return g_thread && g_thread == GetCurrentThreadId(); }

// ------------------------------------------------------------------------------------------------ maths
struct V3 { float x, y, z; };
static V3 Turn(const float q[4], V3 v) {
    V3 t{2 * (q[1] * v.z - q[2] * v.y), 2 * (q[2] * v.x - q[0] * v.z), 2 * (q[0] * v.y - q[1] * v.x)};
    return {v.x + q[3] * t.x + (q[1] * t.z - q[2] * t.y), v.y + q[3] * t.y + (q[2] * t.x - q[0] * t.z), v.z + q[3] * t.z + (q[0] * t.y - q[1] * t.x)};
}
// Unreal: x forward, y right, z up. Angles are 65536 to the turn.
static void Axes(const int rot[3], V3 a[3]) {
    float k = 2 * kPi / 65536;
    float sp = sinf(rot[0] * k), cp = cosf(rot[0] * k), sy = sinf(rot[1] * k), cy = cosf(rot[1] * k), sr = sinf(rot[2] * k), cr = cosf(rot[2] * k);
    a[0] = {cp * cy, cp * sy, sp};
    a[1] = {sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp};
    a[2] = {-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp};
}
static void FromAxes(const V3 a[3], int rot[3]) {
    float k = 65536 / (2 * kPi);
    float pitch = atan2f(a[0].z, sqrtf(a[0].x * a[0].x + a[0].y * a[0].y)), yaw = atan2f(a[0].y, a[0].x);
    float yx = -sinf(yaw), yy = cosf(yaw);
    float roll = atan2f(a[2].x * yx + a[2].y * yy, a[1].x * yx + a[1].y * yy);
    rot[0] = (int)lroundf(pitch * k) & 0xFFFF; rot[1] = (int)lroundf(yaw * k) & 0xFFFF; rot[2] = (int)lroundf(roll * k) & 0xFFFF;
}
static V3 Mix(const V3 a[3], V3 c) {
    return {a[0].x * c.x + a[1].x * c.y + a[2].x * c.z, a[0].y * c.x + a[1].y * c.y + a[2].y * c.z, a[0].z * c.x + a[1].z * c.y + a[2].z * c.z};
}

// ------------------------------------------------------------------------------------------------ aim
static const int kLimit = 16000;   // 88 degrees, a little short of straight up
static int Signed(int a) { return (int16_t)(a & 0xFFFF); }
// The head in the body's frame, as Unreal axes (forward, right, up), with the lab's pretend turn in front.
static void HeadAxes(const float q0[4], V3 h[3], V3* pos) {
    float q[4] = {0, 0, 0, 1}; if (g_set.headLook) memcpy(q, q0, sizeof q);
    V3 f = Turn(q, {0, 0, -1}), r = Turn(q, {1, 0, 0}), u = Turn(q, {0, 1, 0});
    h[0] = {-f.z, f.x, f.y}; h[1] = {-r.z, r.x, r.y}; h[2] = {-u.z, u.x, u.y};
    int test[3]; bool turned = false;
    for (int i = 0; i < 3; i++) { test[i] = (int)lroundf(g_set.turn[i] * 65536 / 360); turned |= test[i] != 0; }
    if (!turned) return;
    V3 t[3], n[3]; Axes(test, t); for (int i = 0; i < 3; i++) n[i] = Mix(t, h[i]);
    if (pos) *pos = Mix(t, *pos); memcpy(h, n, sizeof n);
}
// Head Aim: the controller's own rotation is set to where the head looks, before the eyes are drawn. Shots, the use key,
// hands and walking all read that one rotation, so they follow. What the stick, the mouse or the game itself added since
// our last write is the body's turn. The view is drawn as body times head, so looking around never turns the body.
static struct { bool on = false; int pitch = 0, yaw = 0, last[2] = {}, seen[2] = {}, stuck = 0; } A;
static void HeadAim() {
    int now[2] = {Rd<int>(g_pc, 0x1E4), Rd<int>(g_pc, 0x1E8)};
    bool own = g_actor && Ptr(g_actor, 0x450) == g_pc && !g_menuUp && g_views.valid;   // the camera sits on the player's own body
    bool want = g_set.aimMode == 1 && g_pc && (own || (A.on && g_menuUp));
    if (!want) {
        if (A.on && g_pc && own) { Wr(g_pc, 0x1E4, A.pitch & 0xFFFF); Wr(g_pc, 0x1E8, A.yaw & 0xFFFF); }   // back to the body's heading, so the view doesn't jump
        if (A.on) Log("AIM Head Aim off");
        A.on = false; return;
    }
    if (!A.on) { A = {}; A.on = true; A.pitch = Signed(now[0]); A.yaw = now[1]; A.last[0] = now[0]; A.last[1] = now[1]; Log("AIM Head Aim on"); }
    // A scene that holds the rotation still overwrites ours every tick. Reading that as stick input would spin the body.
    bool same = now[0] == A.seen[0] && now[1] == A.seen[1] && (Signed(now[0] - A.last[0]) || Signed(now[1] - A.last[1]));
    A.stuck = same ? A.stuck + 1 : 0; A.seen[0] = now[0]; A.seen[1] = now[1];
    if (A.stuck > 2) { A.pitch = Signed(now[0]); A.yaw = now[1]; }
    else { A.pitch += Signed(now[0] - A.last[0]); A.yaw += Signed(now[1] - A.last[1]); }
    if (g_set.flatPitch) A.pitch = 0;
    A.pitch = A.pitch > kLimit ? kLimit : A.pitch < -kLimit ? -kLimit : A.pitch;
    V3 b[3], h[3]; int body[3] = {A.pitch, A.yaw, 0}; Axes(body, b); HeadAxes(g_views.eye[0].rot, h, nullptr);
    V3 out[3]; for (int i = 0; i < 3; i++) out[i] = Mix(b, h[i]);
    int rot[3]; FromAxes(out, rot); int pitch = Signed(rot[0]); pitch = pitch > kLimit ? kLimit : pitch < -kLimit ? -kLimit : pitch;
    A.last[0] = pitch & 0xFFFF; A.last[1] = rot[1];
    Wr(g_pc, 0x1E4, A.last[0]); Wr(g_pc, 0x1E8, A.last[1]);
}
// The right stick's sideways turn. Turn speed changes what the stick added to the heading since the last tick; the mouse
// and turns the game makes itself are left alone. Snap turn keeps the stick from the game and turns the body in steps. It
// needs Head Aim: with Traditional controls the same stick aims.
static std::atomic<int> g_stick{0}; static std::atomic<bool> g_snapOk{false};
bool PadLook(DWORD user, unsigned buttons, short rightX) {
    static std::atomic<DWORD> who{0};   // the pad in use, when there are two
    if (user != who && abs(rightX) > 12000) who = user;
    bool wheel = (buttons & 0x300) != 0;   // a held bumper is the weapon or plasmid wheel, which the right stick may steer
    if (user == who) g_stick = wheel || MenuBlocksGame() ? 0 : rightX;
    return g_snapOk && !wheel;
}
static struct { bool valid = false, flicked = false; int last = 0; float rest = 0; } T;
static bool OwnBody() { return g_pc && g_actor && Ptr(g_actor, 0x450) == g_pc && !g_menuUp && g_views.valid; }
static void StickTurn() {
    int snap = g_set.aimMode == 1 ? g_set.snapTurn.load() : 0, speed = g_set.turnSpeed, x = g_stick; bool own = OwnBody();
    g_snapOk = own && snap;
    if (!own || (!snap && speed == 100)) { T.valid = false; T.flicked = abs(x) > 12000; return; }
    int now = Rd<int>(g_pc, 0x1E8), add = 0;
    if (snap) {
        if (abs(x) < 12000) T.flicked = false;
        else if (abs(x) > 20000 && !T.flicked) { T.flicked = true; add = (x > 0 ? 1 : -1) * snap * 65536 / 360; }
    } else if (T.valid && abs(x) > 6000) {
        int d = Signed(now - T.last);
        if (d && (d > 0) == (x > 0) && abs(d) < 4000) { float f = d * (speed - 100) / 100.f + T.rest; add = (int)f; T.rest = f - add; }
    }
    if (add) Wr(g_pc, 0x1E8, (now + add) & 0xFFFF);
}
static void StickTurnDone() { T.valid = OwnBody(); if (T.valid) T.last = Rd<int>(g_pc, 0x1E8); }
// How far the shot flies: the game's own line trace, with the flags and the rules its weapons use for the aim point.
static float ShotDistance(const float* from, V3 dir, float reach) {
    if (!g_traceFn || !g_actor) return 0;
    float end[3] = {from[0] + dir.x * reach, from[1] + dir.y * reach, from[2] + dir.z * reach}, zero[3] = {}, best = 0; uint8_t it[64] = {};
    __try {
        g_traceFn(it, g_actor, from, end, zero, 0x50093);
        for (int guard = 0; guard < 64; guard++) {
            uint8_t* who = *(uint8_t**)(it + 0x18); if (!who) break;
            uint8_t kind = who[0x91];
            if (who != g_actor && !(who[0xCC] & 0x40) && kind != 0 && kind != 0xA) {
                const float* at = (const float*)(*(uint8_t**)(it + 0x14) + 8); float x = at[0] - from[0], y = at[1] - from[1], z = at[2] - from[2]; best = sqrtf(x * x + y * y + z * z); break;
            }
            g_traceNext(it);
        }
        g_traceEnd(it);
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("AIM the line trace failed: crosshair at a fixed distance from now on"); g_traceFn = nullptr; return 0; }
    return best;
}
static float g_shot = 0;
// View forward and View height: the eyes stand away from the game's own camera, level with the floor whatever the pitch. The
// line trace the weapons use finds what is in the way, so the eyes stop short of walls and ceilings and never see through
// them. They give way at once and come back at walking speed.
static V3 g_off{0, 0, 0}; static uint8_t* g_handsRet = nullptr;
static float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static void ViewOffset(const float* cam, int yaw) {
    static float part = 0; static double last = 0; double now = NowMs(); float dt = (float)std::clamp((now - last) / 1000, 0.0, 0.1); last = now; g_off = {0, 0, 0};
    float f = g_set.viewFwd * 0.01f * g_set.scale, u = (g_set.viewUp + kViewUp) * 0.01f * g_set.scale; bool body = g_pc && g_actor && Ptr(g_actor, 0x450) == g_pc;
    if ((f == 0 && u == 0) || !body) { part = 1; return; }
    float a = yaw * 2 * kPi / 65536; V3 to{cosf(a) * f, sinf(a) * f, u}; float len = sqrtf(Dot(to, to)); V3 dir{to.x / len, to.y / len, to.z / len};
    const float room = 14; float hit = ShotDistance(cam, dir, len + room), can = hit > 0 ? std::clamp((hit - room) / len, 0.f, 1.f) : 1.f;
    part = can < part ? can : std::min(can, part + dt * 150 / len);
    g_off = {to.x * part, to.y * part, to.z * part};
}
// With a large view offset the hands' own place is behind or below the eyes, and the game leaves out what it thinks is out of
// view: hands and weapon would vanish. So the size it reckons with, the bounds kept in each held model (box at 0x40, set flag
// at 0x58, ball at 0x5C), is made larger. Bounds only decide what is drawn. A model is found by its class name and its bounds
// must make sense, or it is left alone.
static uint8_t* g_hands = nullptr; static const float kReach = 400;
static void Widen(uint8_t* actor) {
    static uint8_t* done[32]; static float size[32]; static int at = 0;
    for (uint32_t o = 0x40; o < 0x500; o += 4) {
        uint8_t* m = Ptr(actor, o); if ((uint32_t)m < 0x10000 || ((uint32_t)m & 3) || m == actor) continue;
        uint8_t *vt = Ptr(m, 0); if (vt < g_base + 0x1000 || vt > g_base + 0x2000000) continue;
        uint8_t *col = Ptr(vt - 4, 0), *type = Ptr(col, 12); char n[64] = {}; if (!type || !Peek(type + 8, n, sizeof n - 1) || strncmp(n, ".?AVU", 5) || !strstr(n, "Mesh@@")) continue;
        float b[11]; if (!Peek(m + 0x40, b, 44) || Rd<int>(m, 0x58) != 1) continue;   // box 0 to 5, flag 6, ball 7 to 10
        bool known = false; for (int i = 0; i < 32; i++) known |= done[i] == m && size[i] == b[10]; if (known) continue;
        bool good = b[10] > 0.5f && b[10] < 1000; for (int k = 0; k < 3; k++) good &= b[k] <= b[k + 3] && b[k] > -2000 && b[k + 3] < 2000 && b[7 + k] >= b[k] - b[10] && b[7 + k] <= b[k + 3] + b[10];
        if (!good) continue;
        for (int k = 0; k < 3; k++) { Wr(m, 0x40 + k * 4, b[k] - kReach); Wr(m, 0x4C + k * 4, b[3 + k] + kReach); } Wr(m, 0x68, b[10] + kReach);
        done[at] = m; size[at] = b[10] + kReach; at = (at + 1) % 32; static int told = 0; if (told++ < 40) Log("REACH %p +%X %s ball %.1f now %.1f", actor, o, n + 4, b[10], b[10] + kReach);
    }
}
static void HeldReach() {
    if (!(g_off.x || g_off.y || g_off.z) || !g_set.reach) return;
    static uint8_t* seen[17]; uint8_t* now[17] = {}; int n = 0; if (!IsClass(g_hands, "AHands")) return;
    now[n++] = g_hands; uint8_t* list = Ptr(g_hands, 0x224); int c = Rd<int>(g_hands, 0x228); for (int i = 0; i < c && i < 16; i++) now[n++] = Ptr(list, i * 4);
    static int wait = 0; if (!memcmp(seen, now, sizeof now) && ++wait < 30) return;   // looked at again a few times a second
    wait = 0; memcpy(seen, now, sizeof now); for (int i = 0; i < n; i++) if (now[i]) Widen(now[i]);
}
// Hands and weapon are modelled for a flat screen, held far out so that they fit in the picture. In a headset that is an arm
// twice as long as a person's. Their lens moves them back towards the body, along the way the weapon points.
static uint8_t** g_names = nullptr;   // the game's table of names
static bool NameOf(const void* obj, char out[48]) {   // an engine object's own name, plain letters only
    out[0] = 0; int i = Rd<int>(obj, 0x28); uint8_t* table = g_names ? *g_names : nullptr; if (!obj || !table || i <= 0 || i >= Rd<int>(g_names, 4)) return false;
    uint8_t* e = Ptr(table, i * 4); wchar_t w[47]; if (!e || !Peek(e + 16, w, sizeof w)) return false;
    int n = 0; for (; n < 47 && w[n]; n++) { if (w[n] < 32 || w[n] > 126) { out[0] = 0; return false; } out[n] = (char)w[n]; } out[n] = 0; return n > 0;
}
static V3 g_pull{0, 0, 0}, g_pullNow{0, 0, 0}, g_pullAxes[3]; static float g_labPull[4] = {}, g_shoulder[3] = {-75, 34, -48};
static void Pull() {
    // How far each weapon comes back, in game units. Measured from the arm bones: the elbow in front ends up where a real arm reaches.
    static const struct { const char* name; float back; } kBack[] = {{"Pistol", 6}, {"Wrench", 12}, {"Shotgun", 8}, {"Crossbow", 20}, {"GrenadeLauncher", 14}, {"MachineGun", 36}, {"ChemicalThrower", 10}};
    static uint32_t was = 0; static float back = 0; uint32_t sum = 0; uint8_t* list = Ptr(g_hands, 0x224); int c = IsClass(g_hands, "AHands") ? std::clamp(Rd<int>(g_hands, 0x228), 0, 16) : 0;
    for (int i = 0; i < c; i++) sum = sum * 31 + (uint32_t)Ptr(list, i * 4);
    if (sum != was) {
        was = sum; back = 0;   // nothing held: the plasmid hands are at a real arm's distance already
        for (int i = 0; i < c; i++) { char n[48]; if (NameOf(Ptr(Ptr(list, i * 4), 0x30), n)) for (auto& k : kBack) if (!strcmp(n, k.name)) back = k.back; if (g_labPull[3] || g_set.developer) Log("HELD %d of %d: %s", i + 1, c, n); }
    }
    static double last = 0; double now = NowMs(); float dt = (float)std::clamp((now - last) / 1000, 0.0, 0.1), k = 1 - expf(-dt / 0.1f); last = now;
    V3 to{-back, 0, 0}; if (g_labPull[3]) to = {g_labPull[0], g_labPull[1], g_labPull[2]};
    if (!(g_pc && g_actor && Ptr(g_actor, 0x450) == g_pc) || Rd<int>(g_pc, 0x8F0) == 2) to = {0, 0, 0};   // 2: aiming down the sights, the game holds the weapon right in front of the eyes
    g_pullNow = {g_pullNow.x + (to.x - g_pullNow.x) * k, g_pullNow.y + (to.y - g_pullNow.y) * k, g_pullNow.z + (to.z - g_pullNow.z) * k};
    if (!g_pc) { g_pull = {0, 0, 0}; return; }
    int rot[3] = {Rd<int>(g_pc, 0x1E4), Rd<int>(g_pc, 0x1E8), 0}; Axes(rot, g_pullAxes); const V3* a = g_pullAxes; V3 p = g_pullNow;
    g_pull = {a[0].x * p.x + a[1].x * p.y + a[2].x * p.z, a[0].y * p.x + a[1].y * p.y + a[2].y * p.z, a[0].z * p.x + a[1].z * p.y + a[2].z * p.z};
}
static void Crosshair(const float* cam, const V3 body[3]) {
    g_info.cross = g_pc && !g_menuUp && g_set.hud; if (!g_info.cross) return;
    int rot[3] = {Rd<int>(g_pc, 0x1E4), Rd<int>(g_pc, 0x1E8), 0}; V3 a[3]; Axes(rot, a); V3 d = a[0];
    const float reach = 10000; float hit = ShotDistance(cam, d, reach); g_shot = hit;
    float m = (hit > 0 ? hit : reach) / g_set.scale; m = m < 0.4f ? 0.4f : m > 60 ? 60 : m;
    float k = 1 / g_set.scale, off[3] = {Dot(g_off, body[0]) * k, Dot(g_off, body[1]) * k, Dot(g_off, body[2]) * k};   // seen from where the eyes really stand
    g_info.crossAt[0] = (d.x * body[1].x + d.y * body[1].y + d.z * body[1].z) * m - off[1];
    g_info.crossAt[1] = (d.x * body[2].x + d.y * body[2].y + d.z * body[2].z) * m - off[2];
    g_info.crossAt[2] = -(d.x * body[0].x + d.y * body[0].y + d.z * body[0].z) * m + off[0];
}

// ------------------------------------------------------------------------------------------------ camera and lens
// The flash on items sweeps over the picture's own width, so each eye, which has an item at another place in its picture,
// flashed at another moment. Both eyes get the place the item has for a head without parallax: one lens, one point between the eyes.
static void ShimmerView() {
    V3 h[2][3], p[2]; float half[2], mid[2];
    for (int i = 0; i < 2; i++) {
        const EyeView& v = g_views.eye[i]; p[i] = {-v.pos[2] * g_set.scale, v.pos[0] * g_set.scale, v.pos[1] * g_set.scale}; HeadAxes(v.rot, h[i], &p[i]);
        float L = tanf(v.fov[0]), R = tanf(v.fov[1]); half[i] = (R - L) / 2; mid[i] = (R + L) / 2;
    }
    if (half[0] < 0.1f || half[1] < 0.1f || !g_set.lens) return;
    V3 r{h[0][1].x + h[1][1].x, h[0][1].y + h[1][1].y, h[0][1].z + h[1][1].z}; float n = sqrtf(Dot(r, r)); if (n < 0.1f) return; r = {r.x / n, r.y / n, r.z / n};
    const int e = g_eye; float P = 2 / (half[0] + half[1]);
    V3 d{(p[e].x - p[1 - e].x) / 2, (p[e].y - p[1 - e].y) / 2, (p[e].z - p[1 - e].z) / 2};
    PictureShimmer(P * half[e] - 1, P * (mid[e] + Dot(r, h[e][0])), P * Dot(d, r));
}
static void __fastcall hkCalc(void* self, void* edx, void** actor, float* loc, int* rot) {
    void* ret = _ReturnAddress();
    o_calc(self, edx, actor, loc, rot);
    if (ret != g_calcRet || !Ours()) return;
    C.calc++;
    if (g_eye <= 0) g_actor = actor ? Rd<uint8_t*>(actor, 0, nullptr) : nullptr;
    if (g_probe) Log("PROBE eye %d CalcView loc %.3f %.3f %.3f rot %d %d %d, on %p (vtable +%X, its controller %p)", g_eye, loc[0], loc[1], loc[2], rot[0], rot[1], rot[2], g_actor, (unsigned)(Ptr(g_actor, 0) - g_base), Ptr(g_actor, 0x450));
    if (g_raw || !g_set.view || g_eye < 0) return;
    if (g_zero) { float l[3]; int r[3]; memcpy(l, loc, 12); memcpy(r, rot, 12); memcpy(loc, l, 12); memcpy(rot, r, 12); return; }
    if (g_set.headBob != 1 && OwnBody()) {   // the body's own eye point, without the walking motion the game adds on top
        float e[3] = {Rd<float>(g_actor, 0x1D8), Rd<float>(g_actor, 0x1DC), Rd<float>(g_actor, 0x1E0) + Rd<float>(g_actor, 0x558)}, d[3] = {loc[0] - e[0], loc[1] - e[1], loc[2] - e[2]};
        if (g_set.headBob == 2 && g_eye == 0) Log("BOB %.3f %.3f %.3f eye height %.3f turn %d %d %d", d[0], d[1], d[2], Rd<float>(g_actor, 0x558), Signed(rot[0] - Rd<int>(g_pc, 0x1E4)), Signed(rot[1] - Rd<int>(g_pc, 0x1E8)), Signed(rot[2]));   // lab: headbob 2
        if ((g_set.headBob == 0 || g_set.headBob == 3) && d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 20 * 20) memcpy(loc, e, 12);
        if (g_set.headBob >= 2 && g_eye == 0) Log("BOBVIEW %.3f %.3f %.3f", loc[0] - Rd<float>(g_actor, 0x1D8), loc[1] - Rd<float>(g_actor, 0x1DC), loc[2] - Rd<float>(g_actor, 0x1E0));   // lab: 2 on, 3 off
    }
    // Body frame: the game's camera without its roll, so no scene ever tilts the horizon. Decoupled pitch keeps only its
    // heading. In Head Aim the game's camera already holds the head, so the body is what HeadAim kept apart, plus the
    // game's own shake.
    int body[3] = {g_set.flatPitch ? 0 : rot[0], rot[1], 0};
    if (A.on) { body[0] = A.pitch + (g_set.flatPitch ? 0 : Signed(rot[0] - A.last[0])); body[1] = A.yaw + Signed(rot[1] - A.last[1]); }
    V3 b[3]; Axes(body, b);
    if (g_eye == 0) { ViewOffset(loc, body[1]); Pull(); HeldReach(); Crosshair(loc, b); }
    const EyeView& v = g_views.eye[g_eye];
    V3 pos{-v.pos[2] * g_set.scale, v.pos[0] * g_set.scale, v.pos[1] * g_set.scale}, h[3];
    HeadAxes(v.rot, h, &pos);
    V3 at = Mix(b, {pos.x + g_set.move[0], pos.y + g_set.move[1], pos.z + g_set.move[2]});
    V3 out[3]; for (int i = 0; i < 3; i++) out[i] = Mix(b, h[i]);
    loc[0] += at.x + g_off.x; loc[1] += at.y + g_off.y; loc[2] += at.z + g_off.z;
    FromAxes(out, rot);
    memcpy(g_axes, out, sizeof g_axes);
    memcpy(g_lastLoc, loc, 12);
    ShimmerView();
    if (g_probe) Log("PROBE eye %d asked loc %.3f %.3f %.3f rot %d %d %d, body %d %d, shot %.1f units, crosshair %.2f %.2f %.2f m", g_eye, loc[0], loc[1], loc[2], rot[0], rot[1], rot[2], body[0], body[1], g_shot, g_info.crossAt[0], g_info.crossAt[1], g_info.crossAt[2]);
}

// The projection builder inside the finisher. Row vectors: x' = x*m0 + z*m8, y' = y*m5 + z*m9, w = z.
static float* __fastcall hkProj(float* m, void* edx, float halfX, float halfY, float one, float aspect, float zn, float zf) {
    bool hands = _ReturnAddress() == g_handsRet;
    float* r = o_proj(m, edx, halfX, halfY, one, aspect, zn, zf);
    if (!g_inFinish || !Ours()) return r;
    C.proj++;
    if (g_probe) Log("PROBE eye %d lens in: half %.4f %.4f deg aspect %.4f near %.2f far %.1f -> m00 %.5f m11 %.5f m22 %.6f m32 %.4f", g_eye, halfX * 57.29578f, halfY * 57.29578f, aspect, zn, zf, m[0], m[5], m[10], m[14]);
    if (g_raw) return r;
    float L, R, U, D;
    if (g_zero || !g_set.lens || g_eye < 0) {
        if (!g_zero) return r;
        float a = m[0], b = m[5]; m[0] = a; m[5] = b; return r;
    }
    const float* f = g_views.eye[g_eye].fov;
    L = tanf(f[0]); R = tanf(f[1]); U = tanf(f[2]); D = tanf(f[3]);
    if (R - L < 0.2f || U - D < 0.2f) return r;
    m[0] = 2 / (R - L); m[8] = -(R + L) / (R - L);
    m[5] = 2 / (U - D); m[9] = -(U + D) / (U - D);
    if (hands) {   // the hands' lens also carries the view offset, so hands and weapon come along, and brings them closer
        V3 a[3], t{g_off.x + g_pull.x, g_off.y + g_pull.y, g_off.z + g_pull.z}; memcpy(a, g_axes, sizeof a); float o[3] = {Dot(t, a[1]), Dot(t, a[2]), Dot(t, a[0])};
        for (int j = 0; j < 4; j++) m[12 + j] += o[0] * m[j] + o[1] * m[4 + j] + o[2] * m[8 + j];
    }
    return r;
}

static void LogMatrix(const char* n, const float* m) {
    Log("PROBE %s [%.4f %.4f %.4f %.4f] [%.4f %.4f %.4f %.4f] [%.4f %.4f %.4f %.4f] [%.2f %.2f %.2f %.2f]", n, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7],
        m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
}
static void __fastcall hkFinish(uint8_t* node, void* edx) {
    C.finish++;
    if (!Ours()) { o_finish(node, edx); return; }
    g_inFinish++;
    o_finish(node, edx);
    g_inFinish--;
    if (g_probe) {
        Log("PROBE eye %d finisher from +%X, node vtable +%X loc %.3f %.3f %.3f fov world %.3f hands %.3f", g_eye, (unsigned)((uint8_t*)_ReturnAddress() - g_base), (unsigned)(Ptr(node, 0) - g_base),
            Rd<float>(node, 0x3E4), Rd<float>(node, 0x3E8), Rd<float>(node, 0x3EC), Rd<float>(node, 0x3F0), Rd<float>(node, 0x3F4));
        float m[16];
        if (Peek(node + 0x150, m, 64)) LogMatrix("view", m);
        if (Peek(node + 0x1D0, m, 64)) LogMatrix("world lens", m);
        if (Peek(node + 0x380, m, 64)) LogMatrix("hands lens", m);
        Log("PROBE axes asked: forward %.4f %.4f %.4f right %.4f %.4f %.4f up %.4f %.4f %.4f", g_axes[0], g_axes[1], g_axes[2], g_axes[3], g_axes[4], g_axes[5], g_axes[6], g_axes[7], g_axes[8]);
    }
}

// ------------------------------------------------------------------------------------------------ full-screen sheets
// Flashes and fades (the white after a death, for one) are a particle: one sheet, square to the view and centred on it,
// 50 units in front of the camera and just big enough for the flat game's lens. A headset sees round its edges, so a
// sheet like that is made to cover the whole lens. Everything else the sprite emitter writes is left alone.
typedef int(__fastcall* SpriteFn)(uint8_t*, void*, uint8_t*, uint8_t*);
static SpriteFn o_sprite44, o_sprite80; static std::atomic<uint32_t> g_sheets{0}, g_films{0};
static void Sheet(uint8_t* out, int stride) {
    float v[4][3], c[3] = {}; for (int i = 0; i < 4; i++) { if (!Peek(out + i * stride, v[i], 12)) return; for (int k = 0; k < 3; k++) c[k] += v[i][k] / 4; }
    auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    float to[3] = {c[0] - g_lastLoc[0], c[1] - g_lastLoc[1], c[2] - g_lastLoc[2]}, z = dot(to, g_axes), half = 1e9f; if (!(z > 5 && z < 300)) return;
    if (fabsf(dot(to, g_axes + 3)) > z * 0.03f || fabsf(dot(to, g_axes + 6)) > z * 0.03f) return;           // not in the middle of the view
    for (int i = 0; i < 4; i++) {
        float e[3] = {v[i][0] - c[0], v[i][1] - c[1], v[i][2] - c[2]}, n[3] = {v[(i + 1) & 3][0] - v[i][0], v[(i + 1) & 3][1] - v[i][1], v[(i + 1) & 3][2] - v[i][2]};
        if (fabsf(dot(e, g_axes)) > z * 0.02f) return;                                                    // not square to the view
        float m[3] = {e[0] + n[0] / 2, e[1] + n[1] / 2, e[2] + n[2] / 2}, d = sqrtf(dot(m, m)); if (d < half) half = d;
    }
    if (half < z * 0.4f) return;                                                                           // too small for the flat screen as well
    float need = 0; for (float a : g_views.eye[g_eye].fov) { float t = fabsf(tanf(a)); if (t > need) need = t; }
    float by = need * 1.5f * z / half; if (by <= 1) return;                                                // half as much again, for a turned head
    if (g_menuUp) by = 0;   // a white-out that is still up behind a menu (the card after a death) would glare all round the panel: leave it out
    g_sheets++;
    for (int i = 0; i < 4; i++) for (int k = 0; k < 3; k++) Wr(out, i * stride + k * 4, c[k] + (v[i][k] - c[k]) * by);
}
template <int Stride> static int __fastcall hkSprite(uint8_t* self, void* edx, uint8_t* out, uint8_t* node) {
    int r = (Stride == 44 ? o_sprite44 : o_sprite80)(self, edx, out, node); int n = Rd<int>(self, 0xC);
    if (g_eye >= 0 && !g_raw && !g_zero && g_set.lens && Ours() && out && n > 0 && n <= 4) for (int i = 0; i < n; i++) Sheet(out + i * 4 * Stride, Stride);
    return r;
}

// ------------------------------------------------------------------------------------------------ flush: draw here
static void __fastcall hkFlush(void* self, void* edx, uint8_t* scene, uint32_t* group) {
    C.flush++;
    uint8_t* mgr = *g_mgr;
    if (g_set.forceInline && scene && mgr && Ours()) {
        Trace("flush, drawn on the game thread");
        *(uint8_t**)(mgr + 0xC) = scene;
        memcpy(mgr + 0x10, group, 64);
        *(int*)(mgr + 0x50) = 0; *(int*)(mgr + 0x54) = 1;
        g_drain(mgr, nullptr);
        return;
    }
    o_flush(self, edx, scene, group);
    if (mgr && Rd<int>(mgr, 0x50)) C.threaded++;
}

// ------------------------------------------------------------------------------------------------ Flash HUD bracket
// Which part of the HUD a named piece of the game's HUD page belongs to (names from HUDPC.swf and HUDRadial.swf, both have them).
// The name is a small string at +0x1C: a length byte with up to 14 letters behind it, or 0xFF and a pointer at +0x28.
static uint8_t* g_flash = nullptr; typedef void(__fastcall* FlashFlushFn)(void*, void*); static FlashFlushFn g_flashFlush = nullptr;
static bool g_partsUsed = false; static int g_part = -1, g_depth = 0;
static int PartOf(const uint8_t* s) {
    static const struct { const char* name; int part; } k[] = {{"healthBar", 0}, {"bioAmmoBar", 0}, {"hypoScrollBar", 0}, {"HealthAnimator", 0}, {"BioAmmoAnimator", 0}, {"GathererHealth", 0}, {"NeedleHolder", 0}, {"dlcTimerMovie", 0},
        {"ammoScrollBar", 1}, {"CurrentAbilityName", 1}, {"chatBoxMovie", 2}, {"AdamCount", 2}, {"CreditCount", 2}, {"QuestUnreadLogsIndicator", 2}, {"UnreadLogsIndicator", 2}, {"UnreadLogsIndicator_console", 2},
        {"focusArea", 3}, {"HelpIndicator", 3}, {"hackFocus", 3}, {"ReRoll", 3}, {"GathererCollectFocus", 3}, {"GathererSaveFocus", 3}, {"GathererKillFocus", 3}, {"AreaNameMovie", 4}, {"subtitleTextHolder", 4}, {"trainingTextHolder", 4}, {"logHolder", 5}};
    char n[40] = {}; const uint8_t* at = Rd<uint8_t>(s, 0x1C) == 0xFF ? Ptr(s, 0x28) : s + 0x1D; if (!at || !Peek(at, n, 32) || !n[0]) return -1;
    for (auto& e : k) if (!strcmp(n, e.name)) return e.part;
    return -1;
}
// The black bars above and below scripted scenes are part of the HUD page. A flat screen gets a wide film picture from them; in
// the headset they were two black strips floating on the HUD's panel in front of the 3D world. They are not drawn in VR.
static bool IsBars(const uint8_t* s) {
    static const char name[] = "WidescreenBars"; char n[16]; const uint8_t* at = Rd<uint8_t>(s, 0x1C) == 0xFF ? Ptr(s, 0x28) : s + 0x1D;
    return at && Peek(at, n, 15) && !memcmp(n, name, 15);
}
// Scripted fades to and from black are Flash pages of their own (Fadeout.swf, Fadein.swf), one black sheet over the picture. On
// the panel that was a black rectangle with the world still around it. In VR the sheet goes over both eyes as well.
static bool IsFade(const uint8_t* root) {
    const uint8_t* file = Ptr(Ptr(root, 0x80), 8); char n[32] = {}; const uint8_t* at = Rd<uint8_t>(file, 0) == 0xFF ? Ptr(file, 0xC) : nullptr;
    return at && Peek(at, n, 24) && (!_strnicmp(n + 2, "\\FlashMovies\\Fadeout", 20) || !_strnicmp(n + 2, "\\FlashMovies\\Fadein", 19));
}
static void __fastcall hkBegin(void* self, void* edx, int bg, int x, int y, int w, int h, float x0, float x1, float y0, float y1) {
    C.begin++;
    if (!Ours()) C.beginOutside++;
    else {
        g_flash = (uint8_t*)self; g_depth = 0; g_part = -1; g_partsUsed = false;
        if (g_flashFlush) for (int i = 0; i < kParts; i++) g_partsUsed |= PartHidden(i) || PartOwn(i);
    }
    Trace("begin_display bg %d at %d %d %d %d page %.1f %.1f %.1f %.1f", bg & 255, x, y, w, h, x0, x1, y0, y1);
    // The game fits its 16:9 page to the picture's height and cuts the sides off. Ask for the whole page: our HUD image
    // has the page's shape, and a loading screen is stretched back by the panel.
    if (g_set.hud && XrState() == 2) {
        float high = fabsf(y1 - y0), wide = fabsf(x1 - x0), full = high * 16 / 9;
        if (wide > 1 && wide < full * 0.995f) { float mid = (x0 + x1) / 2, half = full / 2 * (x1 < x0 ? -1 : 1); x0 = mid - half; x1 = mid + half; if (!Ours()) PictureLoadingPage(); }
    }
    o_begin(self, edx, bg, x, y, w, h, x0, x1, y0, y1);
    if (Ours()) PictureHud(true);
}
// The 3D navigation arrow. The game puts it at a fixed place in front of the body, one of four stored places (widescreen or
// not, controller or not). They are turned for the length of this one call and put back, so no save ever holds our numbers.
typedef int(__thiscall* Arrow_t)(uint8_t*, uint32_t); static Arrow_t o_arrow;
static int __fastcall hkArrow(uint8_t* pawn, void*, uint32_t dt) {
    static const uint32_t at[4] = {0xA48, 0xA54, 0xA68, 0xA74};
    if (!Ptr(pawn, 0xAE8)) return o_arrow(pawn, dt);
    float was[4][3]; for (int i = 0; i < 4; i++) memcpy(was[i], pawn + at[i], 12);
    static bool said = false; if (!said) { said = true; for (int i = 0; i < 4; i++) Log("ARROW the game's place %d: forward %.2f right %.2f up %.2f", i, was[i][0], was[i][1], was[i][2]); }
    if (XrState() != 2 && !g_set.noHeadset) return o_arrow(pawn, dt);
    float up = (kArrowUp + g_set.arrowUp) / 57.29578f, side = g_set.arrowSide / 57.29578f, away = kArrowDist / 100.f * (100 + g_set.arrowDist) / 100.f;
    for (int i = 0; i < 4; i++) {
        float x = was[i][0], y = was[i][1], z = was[i][2], flat = sqrtf(x * x + y * y), len = sqrtf(flat * flat + z * z);
        if (!(len > 0.01f && len < 10000)) continue;
        float el = atan2f(z, flat) + up, az = atan2f(y, x) + side; len *= away;
        float to[3] = {cosf(el) * cosf(az) * len, cosf(el) * sinf(az) * len, sinf(el) * len};   // drawn with the hands' lens, so it comes along with View forward and View height
        to[0] -= g_pullNow.x; to[1] -= g_pullNow.y; to[2] -= g_pullNow.z;   // but not closer with the hands
        memcpy(pawn + at[i], to, 12);
    }
    // Further away and as much bigger (DrawScale3D, 1 in the game) looks the same but is easier on the eyes.
    uint8_t* arrow = Ptr(pawn, 0xAE8); float s0 = Rd<float>(arrow, 0x2B0), s1 = Rd<float>(arrow, 0x2B4), s2 = Rd<float>(arrow, 0x2B8);
    if (s0 == s1 && s1 == s2 && s0 >= 0.5f && s0 <= 3 && s0 != away) { float to[3] = {away, away, away}; memcpy(arrow + 0x2B0, to, 12); }
    int r = o_arrow(pawn, dt);
    for (int i = 0; i < 4; i++) memcpy(pawn + at[i], was[i], 12);
    return r;
}
// Films the game plays over the scene (the opening's titles) are flat pictures: they go to the panel with the HUD.
// The diving helmet worn late in the game sits a few centimetres from the camera, so each eye looks through a different part of
// its round window. Three times as far and five times as wide, both see the same round window. The helmet is an animated mesh
// hung on the player's head (its list of attached actors), centred on the camera, so its DrawScale3D does this.
static void Helmet() {
    static uint8_t* last = nullptr; uint8_t* head = IsClass(g_actor, "AShockPlayer") ? Ptr(g_actor, 0x940) : nullptr;
    int n = head && IsClass(head, "AHead") ? Rd<int>(head, 0x228) : 0; if (n < 1 || n > 32) { last = nullptr; return; }
    uint8_t* list = Ptr(head, 0x224);
    for (int i = 0; i < n; i++) {
        uint8_t* a = Ptr(list, i * 4); if (Ptr(a, 0xB0) != head || !IsClass(a, "AReactiveAnimatedMesh")) continue;
        static const float to[3][3] = {{3, 5, 5}, {1, 1, 1}, {0.001f, 0.001f, 0.001f}}; const float* t = to[std::clamp(g_set.helmet.load(), 0, 2)]; float now[3];
        if (!Peek(a + 0x2B0, now, 12) || !memcmp(now, t, 12)) continue;
        bool known = false; for (auto& k : to) known |= !memcmp(now, k, 12);
        if (!known) continue;   // not the helmet, or not ours to change
        if (a != last) { last = a; Log("HELMET %p scale %g %g %g now %g %g %g", a, now[0], now[1], now[2], t[0], t[1], t[2]); }
        for (int k = 0; k < 3; k++) Wr(a, 0x2B0 + k * 4, t[k]);
    }
}
typedef int(__thiscall* Film_t)(void*); static Film_t o_film;
static int __fastcall hkFilm(void* self, void*) {
    if (!Ours()) return o_film(self);
    // The game shapes a film by its picture's size. Say the picture is 16:9, as our panel is, while it draws one.
    uint8_t* rd = Ptr((uint8_t*)self, 4); uint32_t w = rd ? Rd<uint32_t>(rd, 0x240) : 0, h = rd ? Rd<uint32_t>(rd, 0x244) : 0;
    bool as = g_set.hud && XrState() == 2 && w > 640 && h > 480 && w < 20000 && h < 20000 && Rd<uint32_t>(rd, 0x24C) == w && Rd<uint32_t>(rd, 0x250) == h;
    if (as) *(uint32_t*)(rd + 0x240) = *(uint32_t*)(rd + 0x24C) = h * 16 / 9;
    PictureHud(true, true); int r = o_film(self); PictureHud(false); g_films++;
    if (as) *(uint32_t*)(rd + 0x240) = *(uint32_t*)(rd + 0x24C) = w;
    return r;
}
typedef void(__fastcall* PartFn)(uint8_t*, void*); static PartFn o_part;
static void __fastcall hkPart(uint8_t* self, void* edx) {
    if (g_trace) Trace("sprite depth %d %p", g_depth, self);
    if (g_depth == 1 && g_set.hud && !g_set.bars && Ours() && IsBars(self)) return;
    int part = -1; bool own = false;
    if (g_partsUsed && g_part < 0 && (g_depth == 1 || g_depth == 2) && Ours()) part = PartOf(self);
    if (part >= 0 && PartHidden(part)) return;
    if (part >= 0 && PartOwn(part)) { g_flashFlush(g_flash, nullptr); own = PicturePart(part); if (own) g_part = part; }
    bool fade = g_depth == 0 && g_set.hud && g_set.fades && Ours() && g_flashFlush && IsFade(self) && PictureSheet(true);
    g_depth++; o_part(self, edx); g_depth--;
    if (fade) {
        g_flashFlush(g_flash, nullptr); g_depth++;
        for (int i = 0; i < kParts; i++) if (PictureHasPart(i) && PicturePart(i)) { o_part(self, edx); g_flashFlush(g_flash, nullptr); PicturePart(-1); }
        PictureSheet(false);
        if (PictureOverEyes(true)) { o_part(self, edx); g_flashFlush(g_flash, nullptr); PictureOverEyes(false); }
        g_depth--;
    }
    if (own) { g_flashFlush(g_flash, nullptr); PicturePart(-1); g_part = -1; }
}
static void __fastcall hkEnd(void* self, void* edx) {
    C.end++;
    o_end(self, edx);
    if (Ours()) PictureHud(false);
    Trace("end_display");
}

// ------------------------------------------------------------------------------------------------ pacing
static double g_next = 0;
static std::atomic<float> g_capNow{0};
static struct { std::atomic<uint32_t> n, waitUs, drawUs, drawMax, gameUs, gameMax, stepUs, stepMax; } P;   // where a tick's time goes
static void Top(std::atomic<uint32_t>& a, uint32_t v) { if (v > a) a = v; }
static void Pace() {
    float cap = g_set.cap;
    double period = cap > 0 ? 1000.0 / cap : cap < 0 ? XrPeriod() * 1000 : 0;
    if (cap < 0 && period <= 0 && XrState() == 3) {   // no VR: the monitor's rate, so the game doesn't race
        static double flat = 0; if (!flat) { DEVMODEA m{}; m.dmSize = sizeof m; double hz = EnumDisplaySettingsA(nullptr, ENUM_CURRENT_SETTINGS, &m) ? m.dmDisplayFrequency : 60; flat = 1000 / std::clamp(hz, 60.0, 144.0); }
        period = flat;
    }
    g_capNow = period > 0 ? (float)(1000 / period) : 0;
    if (period <= 0) { g_next = 0; return; }
    double now = NowMs();
    if (g_next == 0 || now > g_next + period) { g_next = now + period; return; }
    while ((now = NowMs()) < g_next) { double left = g_next - now; if (left > 2.0) Sleep((DWORD)(left - 1.5)); else YieldProcessor(); }
    g_next += period;
    // Keep in step with the headset: each tick may move by up to 0.2 ms so that it starts just after the headset asks for
    // a frame. Without this the two clocks drift past each other and now and then a picture is skipped or arrives late.
    // When our pictures arrive after the headset's next frame has begun, the headset no longer sets the beat, we do, and
    // steering by it would hold the game about one tick a second too slow for good. Then start a little earlier each tick
    // until the headset waits for us again, and go on in the same direction until in step.
    static bool catching = false; static double moved = 0; double beat = XrBeat();
    if (cap < 0 && beat > 0 && XrLate()) { catching = true; if (moved < period * 2) { g_next -= 0.2; moved += 0.2; } }   // a headset that never waits is left alone: the plain rate
    else if (cap < 0 && beat > 0 && now - beat < 250) {
        double err = fmod(g_next - beat - 0.3, period); if (err < 0) err += period; if (catching && (err < 0.5 || err > period - 0.3)) catching = false; if (!catching) moved = 0; if (!catching && err > period / 2) err -= period;
        g_next -= std::clamp(err * 0.1, -0.2, 0.2); Top(P.stepMax, (uint32_t)(fabs(err) * 1000)); P.stepUs += (uint32_t)(fabs(err) * 1000);
    }
}

// ------------------------------------------------------------------------------------------------ clock
// ------------------------------------------------------------------------------------------------ start settings
// Six effects are off by default in every mod because they disagree between the eyes. This game has no ambient occlusion,
// motion blur, chromatic aberration or film grain option. Its reflection, bloom, distortion and ripple switches are set
// off once per start, in memory, in the same fields its options menu uses: a player can turn them on again there.
// Smooth edges: the game's own Antialiasing (FXAA) switched on from the mod menu. Off leaves the game's option alone.
static void Edges(uint8_t* vp) {
    static bool ours = false; int want = g_set.edges; if (!want && !ours) return;
    uint8_t* rc = Ptr(vp, 0xAC); int now = Rd<int>(rc, 0xA4, -1), to = want ? 1 : 0; if (now != 0 && now != 1) return;
    if (now != to) { Wr(rc, 0xA4, to); Log("GAMESET antialiasing switched %s", to ? "on" : "off"); }
    ours = want != 0;
}
// The two settings buttons of the mod menu. The game keeps these values in its render settings, shows them in its own graphics
// options and saves them when the player presses Apply there. The mod remembers the button and sets them again at each start,
// until the player changes one of them in the game's options: then the player's own choice counts.
static const struct { const char* n; uint32_t off; int base, fast; } kGraphics[] = {{"vertical sync", 0xA0, 0, 0}, {"antialiasing", 0xA4, 0, 0}, {"distortion", 0x78, 0, 0}, {"real time reflection", 0x70, 0, 0},
    {"water ripple", 0x90, 0, 0}, {"bloom", 0x64, 0, 0}, {"anisotropic filter", 0x9C, 4, 4}, {"shadows", 0x6C, 1, 0}, {"high detail effects", 0x7C, 1, 0}};
static std::atomic<int> g_wantGraphics{0}; static bool g_graphicsSet = false;
void GraphicsLoad(int preset) { if (preset == 1 || preset == 2) { g_set.edges = preset == 1 ? 2 : 0; g_set.graphics = preset; g_wantGraphics = preset; SettingsSave(); } }
static bool GraphicsKnown(uint8_t* rc) {   // on a changed game these would not all hold small numbers: then nothing is written
    for (auto& e : kGraphics) { int v = Rd<int>(rc, e.off, -1); if (v < 0 || v > (e.off == 0x9C ? 16 : 1)) { static bool told = false; if (!told) { told = true; Log("GAMESET %s holds %d: graphics settings left alone", e.n, v); } return false; } }
    return true;
}
static void Graphics(uint8_t* vp, int preset) {
    uint8_t* rc = Ptr(vp, 0xAC); if (!rc || !GraphicsKnown(rc)) return;
    Log("GAMESET loading %s", preset == 1 ? "VR baseline settings" : "best VR performance");
    for (auto& e : kGraphics) { int v = Rd<int>(rc, e.off, -1), to = preset == 1 ? e.base : e.fast; if (e.off == 0xA4 && g_set.edges) to = 1; if (v != to) Wr(rc, e.off, to); Log("GAMESET   %s %d, was %d", e.n, to, v); }
    g_graphicsSet = true;
}
static void GraphicsWatch(uint8_t* vp) {
    if (int p = g_wantGraphics.exchange(0)) { Graphics(vp, p); return; }
    int p = g_set.graphics; if (!p || !g_graphicsSet) return;
    uint8_t* rc = Ptr(vp, 0xAC);
    for (auto& e : kGraphics) if (e.off != 0xA4 || !g_set.edges) { int v = Rd<int>(rc, e.off, -1); if (v != (p == 1 ? e.base : e.fast)) { Log("GAMESET %s was changed to %d in the game's options: the player's own settings count from now on", e.n, v); g_set.graphics = 0; g_graphicsSet = false; SettingsSave(); return; } }
}
static void StartSettings(uint8_t* vp) {
    if (int p = g_set.graphics) Graphics(vp, p);
    uint8_t *rc = Ptr(vp, 0xAC), *rd = Ptr(vp, 0xA8), *client = Ptr(vp, 0x1C); if (!rc) return;
    struct { const char* n; uint32_t off; } f[] = {{"reflection", 0x70}, {"distortion", 0x78}, {"ripple", 0x90}, {"bloom", 0x64}};
    if (g_set.effectsOff) for (auto& e : f) { int v = Rd<int>(rc, e.off, -1); if (v == 1) { Wr(rc, e.off, 0); Log("GAMESET %s switched off", e.n); } }
    Log("GAMESET vsync %d (never used), fxaa %d, postprocess/bloom %d, high detail effects %d, distortion %d, ripple %d, reflection %d, shadows %d, spec cube %d, field of view %d, display mode %d, pad %d", Rd<int>(rc, 0xA0), Rd<int>(rc, 0xA4),
        Rd<int>(rc, 0x64), Rd<int>(rc, 0x7C), Rd<int>(rc, 0x78), Rd<int>(rc, 0x90), Rd<int>(rc, 0x70), Rd<int>(rc, 0x6C), Rd<int>(rc, 0x74), Rd<int>(rd, 0x74), Rd<int>(client, 0xE4), Rd<int>(client, 0xDC));
}

static struct { double wall = 0; float game = 0; double wallSum = 0, gameSum = 0, maxMs = 0; uint32_t n = 0; void* info = nullptr; float dilation = 1; } K;
static CRITICAL_SECTION g_clockCs;
static uint8_t* LevelInfo() {
    uint8_t* level = Ptr(g_engine ? *g_engine : nullptr, 0x118);
    return Ptr(Ptr(level, 0x44), 0);
}
static void Clock() {
    uint8_t* info = LevelInfo();
    float t = Rd<float>(info, 0x5FC); double w = NowMs();
    EnterCriticalSection(&g_clockCs);
    if (info && info == K.info && t >= K.game) {
        K.gameSum += t - K.game; K.wallSum += (w - K.wall) / 1000; K.n++;
        if (w - K.wall > K.maxMs) K.maxMs = w - K.wall;
    }
    K.info = info; K.game = t; K.wall = w; K.dilation = Rd<float>(info, 0x5F8);
    LeaveCriticalSection(&g_clockCs);
}

// Lab only: track SECONDS RADIUS FILE. Writes every tick where the actors near the player are that move, with the real and
// the game time, so a fall can be compared between frame rates.
static struct { FILE* f; double end, start; float radius, at[3]; int n; uint8_t* a[20000]; float z[20000][3]; } TK;
static void TrackStart(const char* args) {
    float secs = 5; char file[260] = ""; TK.radius = 1000; sscanf(args, "%f %f %259s", &secs, &TK.radius, file);
    if (TK.f || !g_actor || !file[0] || !(TK.f = fopen(file, "w"))) { Log("TRACK not started"); return; }
    TK.start = NowMs(); TK.end = TK.start + secs * 1000; TK.n = 0; memset(TK.a, 0, sizeof TK.a); for (int k = 0; k < 3; k++) TK.at[k] = Rd<float>(g_actor, 0x1D8 + k * 4);
    fprintf(TK.f, "real,game,cap,actor,class,x,y,z\n"); Log("TRACK %.1f s, radius %.0f, %s", secs, TK.radius, file);
}
static char g_trackArgs[400]; static std::atomic<bool> g_wantTrack{false};
static void Track() {
    if (g_wantTrack.exchange(false)) TrackStart(g_trackArgs);
    if (!TK.f) return;
    double now = NowMs(); if (now > TK.end || !g_actor) { fclose(TK.f); TK.f = nullptr; Log("TRACK done, %d moves", TK.n); return; }
    uint8_t* level = Ptr(*g_engine, 0x118); uint8_t* list = Ptr(level, 0x44); int n = Rd<int>(level, 0x48); float game = Rd<float>(LevelInfo(), 0x5FC);
    for (int i = 0; i < n && i < 20000; i++) {
        uint8_t* a = Ptr(list, i * 4); if (!a || a == g_actor) continue;
        float p[3], d2 = 0; if (!Peek(a + 0x1D8, p, 12)) continue; for (int k = 0; k < 3; k++) d2 += (p[k] - TK.at[k]) * (p[k] - TK.at[k]); if (!(d2 < TK.radius * TK.radius)) continue;
        if (TK.a[i] == a && !memcmp(TK.z[i], p, 12)) continue;
        bool first = TK.a[i] != a; TK.a[i] = a; memcpy(TK.z[i], p, 12); if (first && !IsClass(a, "ADeadBodyContainer")) continue;   // bodies are written once even when they lie still
        TK.n++;
        uint8_t* type = Ptr(Ptr(Ptr(a, 0) - 4, 0), 12); char c[64] = {}; if (type) Peek(type + 12, c, 63); if (char* e = strstr(c, "@@")) *e = 0;
        fprintf(TK.f, "%.3f,%.4f,%.1f,%p,%s,%.2f,%.2f,%.2f\n", now - TK.start, game, g_capNow.load(), a, c, p[0], p[1], p[2]);
    }
}

// ------------------------------------------------------------------------------------------------ the draw
// UViewport::Lock asks the platform object if the app is active and refuses to draw when it isn't, so the headset froze
// as soon as SteamVR's window took the focus. While our own draw runs the answer is yes; the rest of the game still sees
// the real state. Only the class we know is touched: its slot +0x48 must be "return this+0x10".
static int* ActiveFlag() {
    uint8_t* o = g_platform ? *g_platform : nullptr;
    uint8_t code[4] = {}; static const uint8_t want[4] = {0x8B, 0x41, 0x10, 0xC3};
    if (!o || !Peek(Ptr(Ptr(o, 0), 0x48), code, 4) || memcmp(code, want, 4)) return nullptr;
    return (int*)(o + 0x10);
}
static bool g_wantProbe = false, g_wantTrace = false;
static wchar_t g_open[200]; static std::atomic<bool> g_wantOpen{false};
// Lab only: what the console's OPEN does, UGameEngine::SetClientTravel(player, url, relative). It queues the map change.
static void OpenMap(uint8_t* engine, uint8_t* vp) {
    typedef void(__thiscall * TravelFn)(void*, void*, const wchar_t*, int);
    TravelFn f = (TravelFn)Ptr(Ptr(engine, 0), 0x124);
    Log("OPEN %ls through +%X", g_open, (unsigned)((uint8_t*)f - g_base));
    if (f) f(engine, vp, g_open, 1);
}
static Views MakeViews() {
    Views v;
    if (XrViews(&v)) {
        if (float c = g_set.fakeLens[2]; g_set.fakeLens[0] != 0) for (int e = 0; e < 2; e++) {   // lab: a headset with off-centre lenses and turned eyes, degrees outward, inward, turn
            float out = g_set.fakeLens[0] * kPi / 180, in = g_set.fakeLens[1] * kPi / 180, a = (e ? -0.5f : 0.5f) * c * kPi / 180;
            v.eye[e].fov[0] = e ? -in : -out; v.eye[e].fov[1] = e ? out : in; v.eye[e].rot[0] = v.eye[e].rot[2] = 0; v.eye[e].rot[1] = sinf(a); v.eye[e].rot[3] = cosf(a);
        }
        return v;
    }
    v = Views(); v.valid = false;
    for (int e = 0; e < 2; e++) {
        v.eye[e].pos[0] = (e ? 0.5f : -0.5f) * g_set.ipd;
        for (int i = 0; i < 4; i++) v.eye[e].fov[i] = g_set.fov[i] * kPi / 180;
        if (e && v.eye[0].fov[0] != 0) { v.eye[1].fov[0] = -v.eye[0].fov[1]; v.eye[1].fov[1] = -v.eye[0].fov[0]; }  // mirrored for the right eye
    }
    return v;
}
// Lab only: one console line, through the viewport's own Exec (vp+0x44, slot 0). Output goes nowhere.
static wchar_t g_exec[300]; static std::atomic<bool> g_wantExec{false};
static void __fastcall NoOut2(void*, void*, const wchar_t* t, int) { Log("EXEC says: %.300ls", t ? t : L""); }
static void __fastcall NoOut0(void*, void*) {}
static void Exec(uint8_t* vp) {
    static void* vt[4] = {(void*)NoOut2, (void*)NoOut0, (void*)NoOut0, (void*)NoOut0}; static void* out[8] = {vt};
    typedef int(__thiscall * ExecFn)(void*, const wchar_t*, void*);
    ExecFn f = (ExecFn)Ptr(Ptr(vp, 0x44), 0);
    unsigned at = (unsigned)((uint8_t*)f - g_base);
    int r = f ? f(vp + 0x44, g_exec, out) : -1;
    Log("EXEC %ls through +%X: %d", g_exec, at, r);
}
static int __fastcall hkDraw(void* engine, void* edx, uint8_t* vp, int a2, int a3, int a4) {
    if (_ReturnAddress() != g_drawRet) { C.other++; return o_draw(engine, edx, vp, a2, a3, a4); }
    C.steady++;
    if (g_wantOpen.exchange(false)) OpenMap((uint8_t*)engine, vp);
    if (g_wantExec.exchange(false)) Exec(vp);
    static double left = 0; double t0 = NowMs();
    if (left) { uint32_t us = (uint32_t)((t0 - left) * 1000); if (us < 500000) { P.gameUs += us; Top(P.gameMax, us); } }
    Pace();
    double t1 = NowMs(); P.waitUs += (uint32_t)((t1 - t0) * 1000);
    g_tick++;
    Clock(); Track();
    uint8_t* dev = Ptr(Ptr(Ptr(vp, 0xA8), 0xD4), 4);   // render device -> device holder -> device object
    if (dev) PictureAttach((IDXGISwapChain*)Ptr(dev, 0x224));
    g_probe = g_wantProbe; g_wantProbe = false;
    if (g_wantTrace) { g_wantTrace = false; PictureTraceDraws(); g_trace = true; }
    if (g_probe) {
        uint8_t *pc = Ptr(vp, 0x48), *rd = Ptr(vp, 0xA8), *rc = Ptr(vp, 0xAC), *pawn = Ptr(pc, 0x454);
        Log("PROBE tick %u viewport %p PC %p (vtable +%X) loc %.2f %.2f %.2f rot %d %d %d fov %.2f hands %.2f mode %d flags594 %08X flags608 %08X", g_tick.load(), vp, pc, (unsigned)(Ptr(pc, 0) - g_base),
            Rd<float>(pc, 0x1D8), Rd<float>(pc, 0x1DC), Rd<float>(pc, 0x1E0), Rd<int>(pc, 0x1E4), Rd<int>(pc, 0x1E8), Rd<int>(pc, 0x1EC), Rd<float>(pc, 0x45C), Rd<float>(pc, 0x460), Rd<int>(pc, 0x618),
            Rd<unsigned>(pc, 0x594), Rd<unsigned>(pc, 0x608));
        Log("PROBE RenDev+74 %d vsync rd %d rc %d fxaa %d mt %d mtr %d postproc %d distortion %d ripple %d; client pad %d display mode %d; engine level %p info %p dilation %.3f time %.3f", Rd<int>(rd, 0x74), Rd<int>(rd, 0x68),
            Rd<int>(rc, 0xA0), Rd<int>(rc, 0xA4), Rd<int>(rc, 0x4C), Rd<int>(rc, 0xA8), Rd<int>(rc, 0x64), Rd<int>(rc, 0x78), Rd<int>(rc, 0x90), Rd<int>(Ptr(*g_engine, 0x4C), 0xDC), Rd<int>(Ptr(*g_engine, 0x4C), 0xE4),
            Ptr(*g_engine, 0x118), LevelInfo(), Rd<float>(LevelInfo(), 0x5F8), Rd<float>(LevelInfo(), 0x5FC));
        (void)pawn;
    }
    g_views = MakeViews();
    uint8_t* pc = Ptr(vp, 0x48); bool player = IsClass(pc, "AShockPlayerController");   // the main menu has a plain controller and only a video behind it
    static bool was = false; if (player != was) { was = player; Log("GAME %s", player ? "in the world" : "in the main menu"); if (player) { static bool once = false; if (!once) { once = true; StartSettings(vp); } } }
    if (player) Edges(vp);
    GraphicsWatch(vp);
    if (!player || pc != g_pc) g_actor = nullptr;   // a new level: the old player object is gone
    g_pc = player ? pc : nullptr;
    bool up = player && (Rd<unsigned>(pc, 0x594) & 0x20000000); if (up != g_menuUp) { g_menuUp = up; Log("GAME menu %s", up ? "open" : "closed"); }
    g_info = FrameInfo(); g_info.menu = g_menuUp;
    StickTurn(); HeadAim(); StickTurnDone();
    g_thread = GetCurrentThreadId();
    int r;
    bool two = g_set.stereo && player && (g_views.valid || g_set.noHeadset);
    int* active = g_set.keepDrawing && XrState() == 2 ? ActiveFlag() : nullptr;
    bool woke = active && *active == 0;
    if (woke) { *active = 1; C.woken++; }
    if (two) {
        int test = g_set.test;
        for (g_eye = 0; g_eye < 2; g_eye++) {
            g_raw = test == 1 || (test == 2 && g_eye == 0);
            g_zero = test == 2 && g_eye == 1;
            Trace("draw eye %d tick %u", g_eye, g_tick.load());
            PictureBeginEye(g_eye);
            r = o_draw(engine, edx, vp, a2, a3, a4);
        }
        C.pairs++;
    } else {
        g_eye = -1; g_raw = g_zero = false;
        PictureBeginEye(-1);
        r = o_draw(engine, edx, vp, a2, a3, a4);
    }
    g_eye = -1; g_raw = g_zero = false;
    if (g_actor) Helmet();
    if (woke) *active = 0;
    g_thread = 0;
    g_info.flat = !two;
    PictureEndTick(two, g_views, g_info);
    left = NowMs(); { uint32_t us = (uint32_t)((left - t1) * 1000); P.drawUs += us; Top(P.drawMax, us); P.n++; }
    g_probe = false;
    if (g_trace) { g_trace = false; TraceFlush(); }
    return r;
}

// ------------------------------------------------------------------------------------------------ setup
static bool Hook(const char* name, void* at, void* to, void** orig) {
    if (!at) { Log("HOOK %s: not found, off", name); return false; }
    MH_STATUS s = MH_CreateHook(at, to, orig);
    if (s == MH_OK) s = MH_EnableHook(at);
    Log("HOOK %s at +%X: %s", name, (unsigned)((uint8_t*)at - g_base), s == MH_OK ? "in place" : MH_StatusToString(s));
    return s == MH_OK;
}
// ------------------------------------------------------------------------------------------------ sleeves
// The arms of the hands model end at the shoulder, in an open edge right beside the eyes. On a flat screen that is out of the
// picture; in a headset you see into the sleeve. While the hands are shaped, both upper arms are turned at the elbow and
// stretched so that they run to a place low behind the player, where a shoulder would be. The bones are put back at once, so
// the game never sees it. Model space: x forward, y right, z up, the eyes at 0. Checked: the model is the hands' own, it has
// the known bones, and upper arm and forearm meet at the elbow we expect.
static const float kElbow[3] = {-4.24f, 25.01f, -42.54f}, kArmEnd = 48.5f;   // elbow in the model (right arm), upper arm's length
static bool Arm(uint8_t* bones, int upper, float side, float keep[16]) {
    float u[16], f[16]; if (!Peek(bones + upper * 64, u, 64) || !Peek(bones + (upper + 1) * 64, f, 64)) return false;
    memcpy(keep, u, 64); const float e[3] = {kElbow[0], kElbow[1] * side, kElbow[2]};
    auto at = [&](const float* m) { return V3{e[0] * m[0] + e[1] * m[4] + e[2] * m[8] + m[12], e[0] * m[1] + e[1] * m[5] + e[2] * m[9] + m[13], e[0] * m[2] + e[1] * m[6] + e[2] * m[10] + m[14]}; };
    V3 E = at(u), F = at(f), gap{E.x - F.x, E.y - F.y, E.z - F.z}; if (!(Dot(gap, gap) < 4)) return false;
    V3 a{u[8], u[9], u[10]}, b{g_shoulder[0] - g_pullNow.x - E.x, g_shoulder[1] * side - g_pullNow.y - E.y, g_shoulder[2] - g_pullNow.z - E.z}; float la = sqrtf(Dot(a, a)), lb = sqrtf(Dot(b, b));
    if (!(la > 0.9f && la < 1.1f) || !(lb > 25 && lb < 400)) return false;
    a = {a.x / la, a.y / la, a.z / la}; b = {b.x / lb, b.y / lb, b.z / lb}; float c = Dot(a, b); if (c < -0.98f) return false;
    V3 x{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; float k = 1 / (1 + c), longer = std::max(1.f, lb / kArmEnd), m[16]; memcpy(m, u, 64);
    for (int i = 0; i < 3; i++) {   // the smallest turn that takes the arm's direction to the shoulder's
        V3 r{u[i * 4], u[i * 4 + 1], u[i * 4 + 2]}, t{x.y * r.z - x.z * r.y, x.z * r.x - x.x * r.z, x.x * r.y - x.y * r.x}; float d = Dot(x, r) * k, s = i == 2 ? longer : 1;
        m[i * 4] = (r.x * c + t.x + x.x * d) * s; m[i * 4 + 1] = (r.y * c + t.y + x.y * d) * s; m[i * 4 + 2] = (r.z * c + t.z + x.z * d) * s;
    }
    m[12] = m[13] = m[14] = 0; V3 o = at(m); m[12] = E.x - o.x; m[13] = E.y - o.y; m[14] = E.z - o.z;
    __try { memcpy(bones + upper * 64, m, 64); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return true;
}
typedef void(__fastcall* SkinFn)(uint8_t*, void*, uint8_t*, int, uint8_t*, void*); static SkinFn o_skin;
static char g_skinDir[260]; static std::atomic<int> g_skinDump{0};
static void __fastcall hkSkin(uint8_t* cache, void* edx, uint8_t* inst, int lod, uint8_t* out, void* wait) {
    if (g_skinDump > 0) {   // lab only: skindump DIR
        uint8_t *mesh = Ptr(inst, 0x44), *l = Ptr(mesh, 0xC4) + lod * 288; char f[330]; int id = --g_skinDump;
        sprintf_s(f, "%s/skin%02d.bin", g_skinDir, id); FILE* o = fopen(f, "wb");
        if (o) { auto put = [&](const void* p, uint32_t n) { std::vector<uint8_t> b(n); if (!Peek(p, b.data(), n)) n = 0; fwrite(&n, 4, 1, o); fwrite(b.data(), 1, n, o); };
            put(inst, 0x400); put(mesh, 0x400); put(l, 288); put(Ptr(inst, 0x170), Rd<int>(inst, 0x174) * 64); put(Ptr(l, 0xC), Rd<int>(l, 0x10) * 2); put(Ptr(l, 0x40), Rd<int>(l, 0x44) * 64); put(Ptr(l, 0x4C), Rd<int>(l, 0x50) * 60); put(Ptr(l, 0x2C), Rd<int>(l, 0x34) * 2); fclose(o); }
        Log("SKIN %d instance %p (%d) mesh %p lod %d bones %d palette %d vertices %d + %d, eye %d", id, inst, IsClass(Ptr(inst, 0x48), "AHands"), mesh, lod, Rd<int>(inst, 0x174), Rd<int>(l, 0x10), Rd<int>(l, 0x44), Rd<int>(l, 0x50), g_eye);
    }
    bool hands = g_set.sleeve && g_eye >= 0 && !g_raw && !g_zero && Ours() && Rd<int>(inst, 0x174) == 47 && IsClass(Ptr(inst, 0x48), "AHands");
    if (IsClass(Ptr(inst, 0x48), "AHands")) g_hands = Ptr(inst, 0x48);
    uint8_t* bones = hands ? Ptr(inst, 0x170) : nullptr; float left[16], right[16]; bool l = bones && Arm(bones, 4, -1, left), r = bones && Arm(bones, 25, 1, right);
    if (hands) { static int told = -1; int now = l + r * 2; if (now != told) { static int n = 0; if (n++ < 20) Log("SLEEVES left %s, right %s", l ? "runs back" : "as the game has it", r ? "runs back" : "as the game has it"); told = now; } }
    o_skin(cache, edx, inst, lod, out, wait);
    if (l) memcpy(bones + 4 * 64, left, 64); if (r) memcpy(bones + 25 * 64, right, 64);
}
static uint8_t* CallTarget(uint8_t* site, uint8_t op) { return site && *site == op ? site + 5 + *(int*)(site + 1) : nullptr; }

bool EngineInit() {
    InitializeCriticalSection(&g_clockCs);
    if (MH_Initialize() != MH_OK) { Log("HOOK MinHook failed to start"); WindowHooks(false); return false; }
    WindowHooks(true);
    uint8_t *site = Sig("Gameplay call site of Draw (in UWindowsClient::Tick)"), *calc = Sig("Draw: call eventPlayerCalcView");
    uint8_t *mgr = Sig("Global: render manager pointer (operand at +2)"), *eng = Sig("Global: engine pointer (operand at +1)");
    g_drain = (DrainFn)Sig("Render drain");
    if (!site || !calc || !mgr || !eng || !g_drain || CallTarget(calc, 0xE8) != Sig("APlayerController::eventPlayerCalcView")) { Log("HOOK a site the mod can't do without is missing: the game stays flat"); return false; }
    g_drawRet = site + 6; g_calcRet = calc + 5;
    g_mgr = *(uint8_t***)(mgr + 2); g_engine = *(uint8_t***)(eng + 1);
    uint8_t* act = Sig("Global: platform object, app active flag (operand at +2)");
    g_platform = act ? *(uint8_t***)(act + 2) : nullptr;
    // The aim trace's three calls sit in one signed stretch of the weapon code. Each must be a call.
    if (uint8_t* t = Sig("Weapon aim trace: start of the line trace call")) {
        g_traceFn = (TraceFn)CallTarget(t, 0xE8); g_traceNext = (TraceNextFn)CallTarget(t + 0x31, 0xE8); g_traceEnd = (TraceEndFn)CallTarget(t + 0x47, 0xE8);
        if (!g_traceFn || !g_traceNext || !g_traceEnd) g_traceFn = nullptr;
    }
    if (uint8_t* n = Sig("Global: name table (operand at +0)")) g_names = *(uint8_t***)n;
    Log("AIM line trace %s", g_traceFn ? "found" : "not found: the crosshair stands at a fixed distance");
    uint8_t* fin = Sig("FPlayerSceneNode finisher (view and projection)");
    // The projection builder has no signature of its own: both calls inside the signed finisher must agree on it.
    uint8_t *p1 = fin ? CallTarget(fin + 0xE99, 0xE8) : nullptr, *p2 = fin ? CallTarget(fin + 0xEEF, 0xE8) : nullptr;
    g_handsRet = fin ? fin + 0xEF4 : nullptr;
    static const uint8_t head[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14, 0xD9, 0x45, 0x18};
    if (!p1 || p1 != p2 || memcmp(p1, head, sizeof head)) p1 = nullptr;
    uint8_t* bend = Sig("gameswf end_display (batch handler)");
    uint8_t* end = bend ? CallTarget(bend + 0xB, 0xE9) : nullptr;
    g_flashFlush = bend ? (FlashFlushFn)CallTarget(bend + 3, 0xE8) : nullptr;
    bool ok = Hook("Flush", Sig("Render flush point"), (void*)hkFlush, (void**)&o_flush);
    ok &= Hook("CalcView", Sig("APlayerController::eventPlayerCalcView"), (void*)hkCalc, (void**)&o_calc);
    ok &= Hook("Lens builder", p1, (void*)hkProj, (void**)&o_proj);
    ok &= Hook("Scene node finisher", fin, (void*)hkFinish, (void**)&o_finish);
    Hook("Full-screen sheets", Sig("Sprite emitter vertex writer (44 byte vertices)"), (void*)hkSprite<44>, (void**)&o_sprite44);
    Hook("Full-screen sheets, soft", Sig("Sprite emitter vertex writer (80 byte vertices)"), (void*)hkSprite<80>, (void**)&o_sprite80);
    Hook("Navigation arrow", Sig("ShockPlayer: place the navigation arrow"), (void*)hkArrow, (void**)&o_arrow);
    Hook("Sleeves", Sig("Skinned mesh: bones to vertices"), (void*)hkSkin, (void**)&o_skin);
    Hook("Films", Sig("Full-screen film draw"), (void*)hkFilm, (void**)&o_film);
    ok &= Hook("Flash begin_display", Sig("gameswf begin_display"), (void*)hkBegin, (void**)&o_begin);
    Hook("Flash sprite display", Sig("gameswf sprite display"), (void*)hkPart, (void**)&o_part);
    ok &= Hook("Flash end_display", end, (void*)hkEnd, (void**)&o_end);
    ok &= Hook("Draw", Sig("UGameEngine::Draw (scene build)"), (void*)hkDraw, (void**)&o_draw);
    return ok;
}

void EngineStats(double s) {
    double gs, ws, mx; uint32_t n; float dil;
    EnterCriticalSection(&g_clockCs); gs = K.gameSum; ws = K.wallSum; n = K.n; mx = K.maxMs; dil = K.dilation; K.gameSum = K.wallSum = K.maxMs = 0; K.n = 0; LeaveCriticalSection(&g_clockCs);
    Log("CLOCK game %.3f s in real %.3f s = %.4f, dilation %.2f, ticks %.1f/s (cap %.1f), longest tick %.1f ms", gs, ws, ws > 0 ? gs / ws : 0, dil, ws > 0 ? n / ws : 0, g_capNow.load(), mx);
    uint32_t pn = P.n.exchange(0); double k = pn ? 1.0 / pn / 1000 : 0;
    Log("PERF per tick: both eyes drawn %.2f ms (longest %.2f), of that the mod's copies %.2f and Present %.2f; game logic and the rest %.2f (longest %.2f), waiting for the cap %.2f, out of step with the headset %.2f (longest %.2f)", P.drawUs.exchange(0) * k, P.drawMax.exchange(0) / 1000.0, g_copyUs.exchange(0) * k,
        g_presentUs.exchange(0) * k, P.gameUs.exchange(0) * k, P.gameMax.exchange(0) / 1000.0, P.waitUs.exchange(0) * k, P.stepUs.exchange(0) * k, P.stepMax.exchange(0) / 1000.0);
    Log("ENGINE per s: draws %.1f (other callers %.1f) pairs %.1f calcview %.1f finisher %.1f lens %.1f flush %.1f (threaded %.1f) flash %.1f/%.1f (outside the draw %.1f), drawn without focus %.1f, full-screen sheets %u, films %u", C.steady.exchange(0) / s, C.other.exchange(0) / s,
        C.pairs.exchange(0) / s, C.calc.exchange(0) / s, C.finish.exchange(0) / s, C.proj.exchange(0) / s, C.flush.exchange(0) / s, C.threaded.exchange(0) / s, C.begin.exchange(0) / s, C.end.exchange(0) / s, C.beginOutside.exchange(0) / s, C.woken.exchange(0) / s, g_sheets.exchange(0), g_films.exchange(0));
}

void EngineCommand(const char* cmd, const char* args) {
    if (!strcmp(cmd, "skindump")) { strncpy(g_skinDir, args, sizeof g_skinDir - 1); g_skinDump = 60; return; }
    if (!strcmp(cmd, "pull")) { g_labPull[3] = (float)sscanf(args, "%f %f %f", &g_labPull[0], &g_labPull[1], &g_labPull[2]) == 3; return; }   // lab: pull FORWARD RIGHT UP, units
    if (!strcmp(cmd, "shoulder")) { sscanf(args, "%f %f %f", &g_shoulder[0], &g_shoulder[1], &g_shoulder[2]); return; }
    if (!strcmp(cmd, "probe")) { g_wantProbe = true; return; }
    if (!strcmp(cmd, "trace")) { g_wantTrace = true; return; }
    if (!strcmp(cmd, "track")) { strncpy(g_trackArgs, args, sizeof g_trackArgs - 1); g_wantTrack = true; return; }
    if (!strcmp(cmd, "exec")) { swprintf(g_exec, 300, L"%hs", args); g_wantExec = true; return; }
    if (!strcmp(cmd, "open")) { swprintf(g_open, 200, L"%hs", args); g_wantOpen = true; return; }
    // Lab only: peek or poke one field. rc = render settings, rd = render device, client, pc, info
    char what[16] = "", off[16] = "", val[32] = "";
    sscanf(args, "%15s %15s %31s", what, off, val);
    if (!strcmp(cmd, "peek") || !strcmp(cmd, "poke") || !strcmp(cmd, "pokef")) {
        uint8_t* client = Ptr(*g_engine, 0x4C); uint8_t* vp = Ptr(Ptr(client, 0x44), 0);
        uint8_t* b = !strcmp(what, "rc") ? Ptr(vp, 0xAC) : !strcmp(what, "rd") ? Ptr(vp, 0xA8) : !strcmp(what, "client") ? client : !strcmp(what, "pc") ? Ptr(vp, 0x48) : !strcmp(what, "pawn") ? g_actor : !strcmp(what, "vp") ? vp : !strcmp(what, "info") ? LevelInfo() : (uint8_t*)strtoul(what, nullptr, 16);
        if (!b) { Log("PEEK no object %s", what); return; }
        uint32_t o = strtoul(off, nullptr, 16);
        int before = Rd<int>(b, o);
        if (cmd[1] == 'o') {
            int v = cmd[4] ? 0 : atoi(val); if (cmd[4]) { float f = (float)atof(val); memcpy(&v, &f, 4); }
            __try { *(int*)(b + o) = v; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        int after = Rd<int>(b, o); float f; memcpy(&f, &after, 4);
        Log("PEEK %s+%X was %d now %d (0x%08X, %g)", what, o, before, after, after, f);
        return;
    }
    // Lab only: actors R = every actor within R units of the player, and where each keeps a pointer to the player or to another of them
    if (!strcmp(cmd, "actors")) {
        float R = (float)atof(args); uint8_t* level = Ptr(*g_engine, 0x118); uint8_t* list = Ptr(level, 0x44); int n = Rd<int>(level, 0x48); uint32_t base = (uint32_t)GetModuleHandleW(nullptr);
        static uint8_t* near_[200]; int m = 0; float p[3] = {Rd<float>(g_actor, 0x1D8), Rd<float>(g_actor, 0x1DC), Rd<float>(g_actor, 0x1E0)}; near_[m++] = g_actor;
        for (int i = 0; i < n && i < 60000; i++) { uint8_t* a = Ptr(list, i * 4); if (!a || a == g_actor) continue; float d2 = 0; for (int k = 0; k < 3; k++) { float d = Rd<float>(a, 0x1D8 + k * 4) - p[k]; d2 += d * d; } if (d2 < R * R && m < 200) near_[m++] = a; }
        Log("ACTORS %d in the level, %u near", n, (unsigned)m);
        for (int i = 0; i < m; i++) {
            uint8_t* a = near_[i]; char refs[300] = ""; for (uint32_t o = 0x20; o < 0x600; o += 4) { uint8_t* q = Ptr(a, o); for (int j = 0; j < m; j++) if (q == near_[j] && j != i && strlen(refs) < 270) sprintf(refs + strlen(refs), " +%X=%u", o, (unsigned)j); }
            Log("ACTORS %u %p class %X at %.1f %.1f %.1f scale %.2f %.2f %.2f refs%s", (unsigned)i, a, Rd<uint32_t>(a, 0) - base, Rd<float>(a, 0x1D8) - p[0], Rd<float>(a, 0x1DC) - p[1], Rd<float>(a, 0x1E0) - p[2], Rd<float>(a, 0x2B0), Rd<float>(a, 0x2B4), Rd<float>(a, 0x2B8), refs);
        }
        return;
    }
    Log("CMD not known: %s", cmd);
}
