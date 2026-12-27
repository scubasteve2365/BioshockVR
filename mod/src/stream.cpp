// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// Lets the game stream textures up to 4096 pixels. It reads every streamed texture through one buffer of 5.6 MB and
// skips a larger one, so HD texture packs had to put theirs inside the maps, where they fill the game's 4 GB.
// The idea and the five places come from BioshockStreamLimit by Ivan Motiienko (MIT), see THIRD-PARTY-NOTICES.txt.
#include "common.h"
#include <cstring>
#include <string>

static const uint32_t kOld = 0x59C198, kNew = 0x1600000;   // 5.6 MB, and 22 MB: a 4096 DXT5 texture with all its smaller sizes

static bool Write(uint8_t* at, uint32_t v) {
    DWORD old;
    if (!VirtualProtect(at, 4, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(at, &v, 4); VirtualProtect(at, 4, old, &old); FlushInstructionCache(GetCurrentProcess(), at, 4);
    return true;
}

// Runs while the DLL is attached: before the game's own code, so before it makes the buffer.
void StreamRaise() {
    // The allocations come first: a check may never allow more than the buffer holds.
    static const char* const kNames[] = {"Stream buffer: size at the first allocation (operand)", "Stream buffer: size at the second allocation (operand)",
        "Stream buffer: size check, streaming thread (operand)", "Stream buffer: size check, reader (operand)", "Stream buffer: size check, joined reads (operand)"};
    if (!GetPrivateProfileIntW(L"VR", L"LargeTextures", 1, (std::wstring(g_dir) + L"BioShockVR.ini").c_str())) { Log("STREAM large textures are off in BioShockVR.ini: the game's own limit stays"); return; }
    double t0 = NowMs();
    uint8_t* at[5]; int raised = 0;
    for (int i = 0; i < 5; i++) {
        at[i] = SigNow(kNames[i]);
        uint32_t v = 0; if (at[i]) memcpy(&v, at[i], 4);
        if (v == kNew) raised++;
        else if (v != kOld) { Log("STREAM %s: %s, the game's own limit stays", kNames[i], at[i] ? "unexpected size" : "not found"); return; }
    }
    if (raised == 5) { Log("STREAM another mod has raised the texture limit already: fine"); return; }
    uint8_t* p = SigNow("Global: stream buffer pointer (operand at +0)");
    if (raised || !p || **(uint32_t**)p) { Log("STREAM %s, the game's own limit stays", raised ? "the limit is only partly raised" : p ? "the game has its buffer already" : "buffer pointer not found"); return; }
    for (int i = 0; i < 5; i++)
        if (!Write(at[i], kNew)) {
            DWORD e = GetLastError(); while (i--) Write(at[i], kOld);
            Log("STREAM the limit could not be written, error %lu: the game's own limit stays", e); return;
        }
    Log("STREAM streamed textures may be 22 MB (the game allows 5.6), %.0f ms", NowMs() - t0);
}
