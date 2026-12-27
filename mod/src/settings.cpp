// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// BioShockVR.ini next to the exe. Read once at start, written whenever the menu changes something.
#include "common.h"
#include <algorithm>
#include <cstdio>
#include <string>

struct Item { const wchar_t* key; std::atomic<int>* at; int lo, hi; };
static Item g_items[] = {
    {L"HealthShow", &g_set.part[0].show, 0, 1}, {L"HealthSize", &g_set.part[0].size, 40, 250}, {L"HealthHorizontal", &g_set.part[0].x, -60, 60}, {L"HealthVertical", &g_set.part[0].y, -60, 60}, {L"HealthDistance", &g_set.part[0].dist, 40, 300},
    {L"WeaponShow", &g_set.part[1].show, 0, 1}, {L"WeaponSize", &g_set.part[1].size, 40, 250}, {L"WeaponHorizontal", &g_set.part[1].x, -60, 60}, {L"WeaponVertical", &g_set.part[1].y, -60, 60}, {L"WeaponDistance", &g_set.part[1].dist, 40, 300},
    {L"RadioShow", &g_set.part[2].show, 0, 1}, {L"RadioSize", &g_set.part[2].size, 40, 250}, {L"RadioHorizontal", &g_set.part[2].x, -60, 60}, {L"RadioVertical", &g_set.part[2].y, -60, 60}, {L"RadioDistance", &g_set.part[2].dist, 40, 300},
    {L"PromptsShow", &g_set.part[3].show, 0, 1}, {L"PromptsSize", &g_set.part[3].size, 40, 250}, {L"PromptsHorizontal", &g_set.part[3].x, -60, 60}, {L"PromptsVertical", &g_set.part[3].y, -60, 60}, {L"PromptsDistance", &g_set.part[3].dist, 40, 300},
    {L"SubtitlesShow", &g_set.part[4].show, 0, 1}, {L"SubtitlesSize", &g_set.part[4].size, 40, 250}, {L"SubtitlesHorizontal", &g_set.part[4].x, -60, 60}, {L"SubtitlesVertical", &g_set.part[4].y, -60, 60}, {L"SubtitlesDistance", &g_set.part[4].dist, 40, 300},
    {L"PictureShow", &g_set.part[5].show, 0, 1}, {L"PictureSize", &g_set.part[5].size, 40, 250}, {L"PictureHorizontal", &g_set.part[5].x, -60, 60}, {L"PictureVertical", &g_set.part[5].y, -60, 60}, {L"PictureDistance", &g_set.part[5].dist, 40, 300},
    {L"Resolution", &g_set.resolution, 50, 150}, {L"HudFollowsHead", &g_set.hudMode, 0, 1}, {L"HeadAim", &g_set.aimMode, 0, 1}, {L"DecoupledPitch", &g_set.flatPitch, 0, 1},
    {L"WorldScale", &g_set.worldScale, 30, 200},
    {L"SnapTurn", &g_set.snapTurn, 0, 90}, {L"TurnSpeed", &g_set.turnSpeed, 25, 200}, {L"HeadBob", &g_set.headBob, 0, 1}, {L"Helmet", &g_set.helmet, 0, 2},
    {L"HudSize", &g_set.hudSize, 40, 200}, {L"HudHorizontal", &g_set.hudX, -45, 45}, {L"HudVertical", &g_set.hudY, -45, 45}, {L"HudDistance", &g_set.hudDist, 50, 1000},
    {L"MenuSize", &g_set.menuSize, 50, 160}, {L"MenuHorizontal", &g_set.menuX, -45, 45}, {L"MenuVertical", &g_set.menuY, -45, 45}, {L"MenuDistance", &g_set.menuDist, 50, 500},
    {L"ViewForwardFromDefault", &g_set.viewFwd, -100, 100}, {L"ViewHeightFromDefault", &g_set.viewUp, -100, 100},
    {L"Picture", &g_set.picture, 0, 2}, {L"Controller", &g_set.controller, 0, 2}, {L"MenuSounds", &g_set.sound, 0, 3}, {L"EdgeSmoothing", &g_set.edges, 0, 2}, {L"GameGraphics", &g_set.graphics, 0, 2}, {L"GuardThreads", &g_set.guardThreads, 0, 1}, {L"GpuTimer", &g_set.gpuTimer, 0, 1}, {L"WindowWidth", &g_set.windowW, 0, 3840}, {L"Developer", &g_set.developer, 0, 1}, {L"EffectsOffAtStart", &g_set.effectsOff, 0, 1}, {L"HeadsetHz", &g_set.knownHz, 0, 250}, {L"HeadsetIs", &g_set.knownFor, 0, 0x7FFFFFFF},
};
static std::wstring Path() { return std::wstring(g_dir) + L"BioShockVR.ini"; }

void SettingsLoad() {
    std::wstring p = Path();
    for (auto& i : g_items) *i.at = std::clamp((int)GetPrivateProfileIntW(L"VR", i.key, i.at->load(), p.c_str()), i.lo, i.hi);
    SettingsScale();
}
void SettingsScale() { g_set.scale = kUnitsPerMetre * 100 / g_set.worldScale; }
void SettingsSave() {
    static SRWLOCK lk = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lk);
    std::wstring p = Path(); wchar_t v[16];
    for (auto& i : g_items) {
        swprintf(v, 16, L"%d", i.at->load());
        if (!WritePrivateProfileStringW(L"VR", i.key, v, p.c_str())) { Log("SETTINGS could not be saved, error %lu", GetLastError()); break; }
    }
    ReleaseSRWLockExclusive(&lk);
}
