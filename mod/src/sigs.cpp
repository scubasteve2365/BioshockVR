// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// Finds the game's functions by signature and says which exe this is.
#include "common.h"
#include <bcrypt.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

struct SigRow { const char* name; uint32_t rva; int delta; const char* pattern; };
#include "sigs.inc"
static const int kCount = sizeof kSigs / sizeof kSigs[0];
static uint8_t* g_found[kCount];
static int g_hits[kCount];

static int Scan(const uint8_t* b, size_t n, const char* pat, const uint8_t** first) {
    uint8_t v[128]; bool any[128]; int len = 0;
    for (const char* p = pat; *p && len < 128;) {
        if (*p == ' ') { p++; continue; }
        any[len] = *p == '*'; v[len] = any[len] ? 0 : (uint8_t)strtoul(p, nullptr, 16); len++; p += 2;
    }
    int anchor = 0;  // a byte that isn't a wildcard and isn't common
    for (int i = 0; i < len; i++) if (!any[i] && v[i] != 0 && v[i] != 0x8B && v[i] != 0xFF && v[i] != 0x50) { anchor = i; break; }
    int hits = 0;
    const uint8_t *p = b + anchor, *end = b + n - (len - anchor);
    while (p < end && (p = (const uint8_t*)memchr(p, v[anchor], end - p))) {
        const uint8_t* s = p - anchor; bool ok = true;
        for (int i = 0; i < len; i++) if (!any[i] && s[i] != v[i]) { ok = false; break; }
        if (ok) { if (!hits++) *first = s; }
        p++;
    }
    return hits;
}

static bool FileSha256(const wchar_t* path, char out[65]) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_HASH_HANDLE h = nullptr; uint8_t d[32]; bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 && BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) >= 0) {
        std::vector<uint8_t> buf(1 << 20); DWORD n;
        while (ReadFile(f, buf.data(), (DWORD)buf.size(), &n, nullptr) && n) BCryptHashData(h, buf.data(), n, 0);
        ok = BCryptFinishHash(h, d, 32, 0) >= 0;
    }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    if (ok) for (int i = 0; i < 32; i++) sprintf(out + i * 2, "%02x", d[i]);
    return ok;
}

bool SigsScan() {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    auto* dos = (IMAGE_DOS_HEADER*)g_base; auto* nt = (IMAGE_NT_HEADERS*)(g_base + dos->e_lfanew);
    auto* sec = IMAGE_FIRST_SECTION(nt);
    double t0 = NowMs(); int bad = 0;
    for (int s = 0; s < nt->FileHeader.NumberOfSections; s++) {
        if (!(sec[s].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        for (int i = 0; i < kCount; i++) {
            const uint8_t* at = nullptr;
            int n = Scan(g_base + sec[s].VirtualAddress, sec[s].Misc.VirtualSize, kSigs[i].pattern, &at);
            if (n && !g_hits[i]) g_found[i] = (uint8_t*)at + kSigs[i].delta;
            g_hits[i] += n;
        }
    }
    for (int i = 0; i < kCount; i++) if (g_hits[i] != 1) { bad++; g_found[i] = nullptr; Log("SIG %s matches %d times: not used", kSigs[i].name, g_hits[i]); }
    Log("SIG %d signatures, %d not matching exactly once, %.0f ms", kCount, bad, NowMs() - t0);
    return bad == 0;
}

bool SigsKnownExe() {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    auto* dos = (IMAGE_DOS_HEADER*)g_base; auto* nt = (IMAGE_NT_HEADERS*)(g_base + dos->e_lfanew);
    char sha[65] = "?"; FileSha256(exe, sha);
    bool known = !strcmp(sha, KNOWN_SHA256);
    Log("EXE sha256 %s: %s", sha, known ? "the known build (Steam 27327739)" : "UNKNOWN BUILD, only hooks whose signature matches exactly once are used");
    Log("EXE base %p, link date %08lx, image %lx, large address aware %d", g_base, nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage,
        !!(nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE));
    return known;
}

uint8_t* SigNow(const char* name) {
    auto* nt = (IMAGE_NT_HEADERS*)(g_base + ((IMAGE_DOS_HEADER*)g_base)->e_lfanew); auto* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < kCount; i++) if (!strcmp(kSigs[i].name, name)) {
        const uint8_t* at = nullptr; int n = 0;
        for (int s = 0; s < nt->FileHeader.NumberOfSections; s++) if (sec[s].Characteristics & IMAGE_SCN_MEM_EXECUTE) n += Scan(g_base + sec[s].VirtualAddress, sec[s].Misc.VirtualSize, kSigs[i].pattern, &at);
        return n == 1 ? (uint8_t*)at + kSigs[i].delta : nullptr;
    }
    return nullptr;
}

uint8_t* Sig(const char* name) {
    for (int i = 0; i < kCount; i++) if (!strcmp(kSigs[i].name, name)) return g_found[i];
    Log("SIG no signature called %s", name);
    return nullptr;
}
