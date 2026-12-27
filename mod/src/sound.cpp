// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// The mod menu's sounds, made here from sine tones and noise in the spirit of an old brass machine: a relay's tick, a small
// bell, a dull knock when a row can't go further. None of it comes from the game.
#include "common.h"
#include <mmsystem.h>
#include <cmath>
#include <cstring>
#include <vector>

static const int kRate = 44100;
struct Tone { float at, freq, len, vol; };   // seconds, hertz (0 = a tick of noise), seconds until it has died away, loudness
static std::vector<uint8_t> Make(const Tone* t, int n, float seconds, float volume) {
    int count = (int)(seconds * kRate); std::vector<float> mix(count, 0.f); unsigned seed = 12345; float low = 0;
    for (int k = 0; k < n; k++) for (int i = (int)(t[k].at * kRate), j = 0; i < count && j < t[k].len * kRate; i++, j++) {
        float x = j / (float)kRate, fade = expf(-6 * x / t[k].len) * (j < 60 ? j / 60.f : 1), s;
        if (t[k].freq > 0) { float w = 6.2831853f * t[k].freq * x; s = sinf(w) + 0.35f * sinf(w * 2.76f) * expf(-9 * x / t[k].len) + 0.15f * sinf(w * 5.4f) * expf(-14 * x / t[k].len); }   // a bar's overtones
        else { seed = seed * 1103515245 + 12345; float r = ((seed >> 16) & 0x7FFF) / 16384.f - 1; low += (r - low) * 0.35f; s = low * 1.6f; }
        mix[i] += s * fade * t[k].vol;
    }
    uint32_t bytes = count * 2; std::vector<uint8_t> w(44 + bytes); uint8_t* h = w.data();
    auto u32 = [&](int at, uint32_t v) { memcpy(h + at, &v, 4); }; auto u16 = [&](int at, uint16_t v) { memcpy(h + at, &v, 2); };
    memcpy(h, "RIFF", 4); u32(4, 36 + bytes); memcpy(h + 8, "WAVEfmt ", 8); u32(16, 16); u16(20, 1); u16(22, 1); u32(24, kRate); u32(28, kRate * 2); u16(32, 2); u16(34, 16); memcpy(h + 36, "data", 4); u32(40, bytes);
    for (int i = 0; i < count; i++) { float v = mix[i] * volume * (i > count - 200 ? (count - i) / 200.f : 1); int16_t s = (int16_t)(32767 * (v > 1 ? 1 : v < -1 ? -1 : v)); memcpy(h + 44 + i * 2, &s, 2); }
    return w;
}
void MenuSound(Sound which) {   // from the menu's own thread only
    int level = g_set.sound; if (level < 1 || level > 3) return;
    static const float loud[4] = {0, 0.10f, 0.22f, 0.45f};
    static std::vector<uint8_t> made[4][6]; auto& w = made[level][(int)which];
    if (w.empty()) {
        static const Tone move[] = {{0, 0, 0.03f, 0.9f}, {0, 1900, 0.04f, 0.25f}}, change[] = {{0, 0, 0.03f, 0.7f}, {0, 1250, 0.10f, 0.5f}}, tab[] = {{0, 0, 0.03f, 0.9f}, {0.06f, 0, 0.04f, 0.9f}, {0.06f, 880, 0.12f, 0.4f}},
            open[] = {{0, 0, 0.04f, 0.8f}, {0.02f, 587, 0.35f, 0.45f}, {0.11f, 880, 0.45f, 0.45f}}, close[] = {{0, 880, 0.25f, 0.4f}, {0.09f, 587, 0.35f, 0.4f}, {0.09f, 0, 0.04f, 0.7f}}, refuse[] = {{0, 0, 0.04f, 0.5f}, {0, 150, 0.14f, 0.9f}};
        switch (which) {
            case Sound::Move: w = Make(move, 2, 0.06f, loud[level]); break;
            case Sound::Change: w = Make(change, 2, 0.12f, loud[level]); break;
            case Sound::Tab: w = Make(tab, 3, 0.20f, loud[level]); break;
            case Sound::Open: w = Make(open, 3, 0.60f, loud[level]); break;
            case Sound::Close: w = Make(close, 3, 0.48f, loud[level]); break;
            case Sound::Refuse: w = Make(refuse, 2, 0.16f, loud[level]); break;
        }
    }
    bool ok = PlaySoundW((LPCWSTR)w.data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT) != FALSE;
    static int said = 0; static const char* const names[6] = {"move", "change", "tab", "open", "close", "can't go further"};
    if (!ok ? said++ < 5 : g_set.developer.load()) Log("SOUND %s, level %d: %s", names[(int)which], level, ok ? "handed to Windows" : "could not be played");
}
