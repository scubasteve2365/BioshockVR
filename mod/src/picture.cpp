// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// The D3D11 side in the game's device: holds back the first eye's Present, copies each eye from the back buffer,
// redirects the Flash HUD into its own 16:9 image, writes dumps and snapshots, times the GPU.
#include "common.h"
#include "trace.h"
#include <MinHook.h>
#include <intrin.h>
#include <d3d10.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

// ------------------------------------------------------------------------------------------------ trace
bool g_trace = false;
static std::vector<std::string> g_events; static std::mutex g_eventsMx;
void TraceAdd(const char* fmt, ...) {
    char b[300]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    char c[340]; snprintf(c, sizeof c, "%5lu %s", GetCurrentThreadId(), b);
    std::lock_guard<std::mutex> lk(g_eventsMx); if (g_events.size() < 9000) g_events.push_back(c);
}
void TraceFlush() {
    std::lock_guard<std::mutex> lk(g_eventsMx);
    Log("TRACE %zu events", g_events.size());
    for (auto& e : g_events) Log("TRACE %s", e.c_str());
    g_events.clear();
}

// ------------------------------------------------------------------------------------------------ state
typedef ID3D11DeviceContext Ctx;
typedef HRESULT(STDMETHODCALLTYPE* PresentFn)(IDXGISwapChain*, UINT, UINT);
typedef void(STDMETHODCALLTYPE* SetBlendFn)(Ctx*, ID3D11BlendState*, const float*, UINT);
typedef void(STDMETHODCALLTYPE* SetTargetsFn)(Ctx*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
typedef void(STDMETHODCALLTYPE* SetViewFn)(Ctx*, UINT, const D3D11_VIEWPORT*);
typedef void(STDMETHODCALLTYPE* SetScissorFn)(Ctx*, UINT, const D3D11_RECT*);
typedef void(STDMETHODCALLTYPE* ClearDepthFn)(Ctx*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);
static PresentFn o_present; static SetBlendFn o_setBlend; static SetTargetsFn o_setTargets; static SetViewFn o_setView; static SetScissorFn o_setScissor;

static IDXGISwapChain* g_swap; static ID3D11Device* g_dev; static Ctx* g_ctx;
static ID3D11Texture2D* g_eyeTex[2]; static ID3D11Texture2D* g_hudTex; static ID3D11RenderTargetView* g_hudRtv; static ID3D11DepthStencilView* g_hudDsv;
static ID3D11Texture2D* g_partTex; static ID3D11RenderTargetView* g_partRtv; static ID3D11DepthStencilView* g_partDsv; static int g_part = -1; static unsigned g_partMask = 0;   // HUD parts with a panel of their own
static UINT g_w = 0, g_h = 0; static DXGI_FORMAT g_fmt = DXGI_FORMAT_UNKNOWN;
static DWORD g_thread = 0; static int g_eye = -1; static bool g_hudCleared = false, g_got[2] = {}, g_hudDrawn = false;
// Where the draw is: 0 the 3D picture, 1 inside a Flash page, 2 after a Flash page (the mouse cursor).
static int g_phase = 0;
static struct { std::atomic<uint32_t> present, held, other, hudDraws, hudElsewhere, odd, loading, lost, trail, overlap; } C;
std::atomic<uint32_t> g_presentUs{0}, g_copyUs{0};
static std::mutex g_dumpMx; static std::string g_dump, g_snap;
static std::atomic<bool> g_page{false};

void PictureSize(int* w, int* h) { *w = (int)g_w; *h = (int)g_h; }
void PictureDump(const char* path) { std::lock_guard<std::mutex> lk(g_dumpMx); g_dump = path; }
void PictureSnapshot(const char* name) { std::lock_guard<std::mutex> lk(g_dumpMx); g_snap = name; }
void PictureLoadingPage() { g_page = true; }
template <class T> static void Drop(T*& p) { if (p) { p->Release(); p = nullptr; } }

static bool Targets(ID3D11Texture2D* bb) {
    D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d);
    if (g_eyeTex[0] && d.Width == g_w && d.Height == g_h && d.Format == g_fmt) return true;
    Drop(g_eyeTex[0]); Drop(g_eyeTex[1]); Drop(g_hudRtv); Drop(g_hudDsv); Drop(g_hudTex); Drop(g_partRtv); Drop(g_partDsv); Drop(g_partTex);
    g_w = d.Width; g_h = d.Height; g_fmt = d.Format;
    d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; d.CPUAccessFlags = 0; d.MiscFlags = 0; d.MipLevels = d.ArraySize = 1;
    HRESULT a = g_dev->CreateTexture2D(&d, nullptr, &g_eyeTex[0]), b = g_dev->CreateTexture2D(&d, nullptr, &g_eyeTex[1]);
    d.Width = kHudW; d.Height = kHudH;
    HRESULT c = g_dev->CreateTexture2D(&d, nullptr, &g_hudTex);
    if (SUCCEEDED(c)) c = g_dev->CreateRenderTargetView(g_hudTex, nullptr, &g_hudRtv);
    d.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; d.BindFlags = D3D11_BIND_DEPTH_STENCIL; ID3D11Texture2D* ds = nullptr;   // Flash masks use the stencil
    if (SUCCEEDED(c)) c = g_dev->CreateTexture2D(&d, nullptr, &ds);
    if (SUCCEEDED(c)) c = g_dev->CreateDepthStencilView(ds, nullptr, &g_hudDsv);
    Drop(ds);
    bool ok = SUCCEEDED(a) && SUCCEEDED(b) && SUCCEEDED(c);
    Log("PICTURE back buffer %ux%u format %d, HUD page %dx%d, images %s", g_w, g_h, g_fmt, kHudW, kHudH, ok ? "made" : "FAILED");
    if (ok) XrGameSize(g_w, g_h);
    return ok;
}
static bool Capture(int eye) {
    ID3D11Texture2D* bb = nullptr; bool ok = false; double t0 = NowMs();
    if (FAILED(g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb))) return false;
    if (Targets(bb)) { g_ctx->CopyResource(g_eyeTex[eye], bb); g_got[eye] = ok = true; }
    bb->Release(); g_copyUs += (uint32_t)((NowMs() - t0) * 1000);
    return ok;
}

// ------------------------------------------------------------------------------------------------ dumps and snapshots
struct Pixels { int w = 0, h = 0; std::vector<uint8_t> bgra; };
static Pixels Read(ID3D11Texture2D* t) {
    Pixels p; D3D11_TEXTURE2D_DESC d; t->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ID3D11Texture2D* s = nullptr; if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &s))) return p;
    g_ctx->CopyResource(s, t);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_ctx->Map(s, 0, D3D11_MAP_READ, 0, &m))) {
        p.w = d.Width; p.h = d.Height; p.bgra.resize(size_t(p.w) * p.h * 4); bool swap = d.Format != DXGI_FORMAT_B8G8R8A8_UNORM && d.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        for (int y = 0; y < p.h; y++) memcpy(&p.bgra[size_t(y) * p.w * 4], (uint8_t*)m.pData + y * m.RowPitch, size_t(p.w) * 4);
        if (swap) for (size_t i = 0; i < p.bgra.size(); i += 4) std::swap(p.bgra[i], p.bgra[i + 2]);
        g_ctx->Unmap(s, 0);
    }
    s->Release();
    return p;
}
static void SaveBmp(ID3D11Texture2D* t, const std::string& path) {
    Pixels p = Read(t); if (!p.w) return;
    if (FILE* f = fopen(path.c_str(), "wb")) {
        BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{}; ih.biSize = sizeof ih; ih.biWidth = p.w; ih.biHeight = -p.h; ih.biPlanes = 1; ih.biBitCount = 32;
        fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + (DWORD)p.bgra.size();
        fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f); fwrite(p.bgra.data(), 1, p.bgra.size(), f); fclose(f);
    }
}
static bool SaveJpg(const Pixels* p, int n, const std::wstring& path) {   // n pictures of one size side by side
    if (!p[0].w || (n > 1 && p[1].w != p[0].w)) return false;
    int w = p[0].w * n, h = p[0].h; std::vector<uint8_t> rgb(size_t(w) * h * 3);
    for (int k = 0; k < n; k++) for (int y = 0; y < h; y++) {
        const uint8_t* s = &p[k].bgra[size_t(y) * p[k].w * 4]; uint8_t* o = &rgb[(size_t(y) * w + size_t(k) * p[0].w) * 3];
        for (int x = 0; x < p[k].w; x++, s += 4, o += 3) { o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; }
    }
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* f = nullptr; IWICStream* st = nullptr; IWICBitmapEncoder* e = nullptr; IWICBitmapFrameEncode* fr = nullptr; IPropertyBag2* bag = nullptr;
    HRESULT r = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), (void**)&f);
    if (SUCCEEDED(r)) r = f->CreateStream(&st);
    if (SUCCEEDED(r)) r = st->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(r)) r = f->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &e);
    if (SUCCEEDED(r)) r = e->Initialize(st, WICBitmapEncoderNoCache);
    if (SUCCEEDED(r)) r = e->CreateNewFrame(&fr, &bag);
    if (SUCCEEDED(r)) { PROPBAG2 o{}; o.pstrName = const_cast<LPOLESTR>(L"ImageQuality"); VARIANT v; VariantInit(&v); v.vt = VT_R4; v.fltVal = 0.9f; bag->Write(1, &o, &v); r = fr->Initialize(bag); }
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(r)) r = fr->SetSize(w, h);
    if (SUCCEEDED(r)) r = fr->SetPixelFormat(&fmt);
    if (SUCCEEDED(r)) r = fr->WritePixels(h, w * 3, (UINT)rgb.size(), rgb.data());
    if (SUCCEEDED(r)) r = fr->Commit();
    if (SUCCEEDED(r)) r = e->Commit();
    Drop(bag); Drop(fr); Drop(e); Drop(st); Drop(f);
    if (SUCCEEDED(co)) CoUninitialize();
    return SUCCEEDED(r);
}
static void Snapshot(const std::string& name, bool pair) {
    std::wstring dir = std::wstring(g_dir) + L"vrlab_snaps\\"; CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring wn(name.begin(), name.end());
    Pixels p[2] = {Read(g_eyeTex[0]), Pixels()}; if (pair) p[1] = Read(g_eyeTex[1]);
    bool a = SaveJpg(p, pair ? 2 : 1, dir + wn + L".jpg"), b = false;
    if (g_hudDrawn) { Pixels u = Read(g_hudTex); b = SaveJpg(&u, 1, dir + wn + L"_ui.jpg"); }
    if (g_hudDrawn && g_partMask) { Pixels u = Read(g_partTex); SaveJpg(&u, 1, dir + wn + L"_parts.jpg"); }
    if (FILE* f = _wfopen((dir + L"index.txt").c_str(), L"a")) { if (a) fprintf(f, "%s.jpg\n", name.c_str()); if (b) fprintf(f, "%s_ui.jpg\n", name.c_str()); fclose(f); }
    Log("SNAPSHOT %s.jpg %s, HUD %s, tick %u, %s, build %s", name.c_str(), a ? "saved" : "FAILED", b ? "saved" : g_hudDrawn ? "FAILED" : "none on screen", g_tick.load(), pair ? "native stereo" : "flat picture", MOD_VERSION);
}

// ------------------------------------------------------------------------------------------------ GPU time
// Two timestamps around the game's whole frame, read back a few frames later and never waited on. Not on Virtual
// Desktop, where queries on the game's device have cost frames before.
struct GpuSlot { ID3D11Query *a = nullptr, *b = nullptr, *dj = nullptr; bool busy = false; };
static GpuSlot g_gpu[8]; static int g_gpuAt = 0; static bool g_gpuOpen = false, g_gpuOk = true; static ID3D11Device* g_gpuDev = nullptr;
static std::mutex g_gpuMx; static double g_gpuSum = 0, g_gpuMax = 0; static uint32_t g_gpuN = 0;
static void GpuBegin() {
    if (!g_set.gpuTimer || !g_ctx || !g_gpuOk || XrOnVirtualDesktop()) return;
    if (g_gpuDev != g_dev) {
        g_gpuDev = g_dev; D3D11_QUERY_DESC t{D3D11_QUERY_TIMESTAMP, 0}, j{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        for (auto& s : g_gpu) { s = GpuSlot(); if (FAILED(g_dev->CreateQuery(&t, &s.a)) || FAILED(g_dev->CreateQuery(&t, &s.b)) || FAILED(g_dev->CreateQuery(&j, &s.dj))) { g_gpuOk = false; Log("PERF GPU timing not available"); return; } }
    }
    for (auto& s : g_gpu) if (s.busy) {
        UINT64 a, b; D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d;
        if (g_ctx->GetData(s.dj, &d, sizeof d, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || g_ctx->GetData(s.a, &a, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || g_ctx->GetData(s.b, &b, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        s.busy = false;
        if (!d.Disjoint && b > a) { double ms = (b - a) * 1000.0 / d.Frequency; std::lock_guard<std::mutex> lk(g_gpuMx); g_gpuSum += ms; g_gpuN++; if (ms > g_gpuMax) g_gpuMax = ms; }
    }
    GpuSlot& s = g_gpu[g_gpuAt]; if (s.busy) return;
    g_ctx->Begin(s.dj); g_ctx->End(s.a); g_gpuOpen = true;
}
static void GpuEnd() {
    if (!g_gpuOpen) return;
    GpuSlot& s = g_gpu[g_gpuAt]; g_ctx->End(s.b); g_ctx->End(s.dj); s.busy = true; g_gpuAt = (g_gpuAt + 1) % 8; g_gpuOpen = false;
}

// ------------------------------------------------------------------------------------------------ hooks
static bool Slot(void* obj, int slot, void* to, void** orig) {
    void** vt = *(void***)obj; DWORD old;
    if (vt[slot] == to) return true;
    if (!VirtualProtect(vt + slot, 4, PAGE_EXECUTE_READWRITE, &old)) return false;
    *orig = vt[slot]; vt[slot] = to; VirtualProtect(vt + slot, 4, old, &old);
    return true;
}
static bool Ours() { return g_thread && g_thread == GetCurrentThreadId(); }
static void HudDone();

// Lab only: while a trace runs, log small draws with their vertex shader numbers.
typedef void(STDMETHODCALLTYPE* DrawIdx_t)(ID3D11DeviceContext*, UINT, UINT, INT); typedef void(STDMETHODCALLTYPE* Draw_t)(ID3D11DeviceContext*, UINT, UINT);
static ID3D11Buffer* g_peek;
static void SmallDraw(ID3D11DeviceContext* c, const char* how, UINT n) {
    ID3D11VertexShader* vs = nullptr; ID3D11PixelShader* ps = nullptr; c->VSGetShader(&vs, nullptr, nullptr); c->PSGetShader(&ps, nullptr, nullptr); if (vs) vs->Release(); if (ps) ps->Release();
    ID3D11Buffer* cb[4] = {}; c->VSGetConstantBuffers(0, 4, cb); Trace(" %s %u vs %p ps %p", how, n, vs, ps);
    { ID3D11BlendState* bs = nullptr; float bf[4]; UINT bm; c->OMGetBlendState(&bs, bf, &bm); if (bs) { D3D11_BLEND_DESC d; bs->GetDesc(&d); auto& t = d.RenderTarget[0]; if (t.BlendEnable) Trace("   blend src %d dst %d op %d factor %g %g %g %g mask %X", t.SrcBlend, t.DestBlend, t.BlendOp, bf[0], bf[1], bf[2], bf[3], t.RenderTargetWriteMask); bs->Release(); }
      ID3D11RasterizerState* rs = nullptr; c->RSGetState(&rs); if (rs) { D3D11_RASTERIZER_DESC d; rs->GetDesc(&d); Trace("   scissor test %d", d.ScissorEnable); rs->Release(); }
      ID3D11RenderTargetView* rv = nullptr; c->OMGetRenderTargets(1, &rv, nullptr); if (rv) { ID3D11Resource* r = nullptr; rv->GetResource(&r); ID3D11Texture2D* bb = nullptr; if (g_swap) g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb); if ((void*)r == (void*)bb) Trace("   into the back buffer"); Drop(bb); Drop(r); rv->Release(); } }
    { ID3D11ShaderResourceView* sv[6] = {}; c->PSGetShaderResources(0, 6, sv); for (int i = 0; i < 6; i++) if (sv[i]) { ID3D11Resource* r = nullptr; sv[i]->GetResource(&r); ID3D11Texture2D* t = nullptr; if (r && SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t))) { D3D11_TEXTURE2D_DESC d; t->GetDesc(&d); Trace("   reads %d: %p %ux%u format %d", i, t, d.Width, d.Height, d.Format); t->Release(); } if (r) r->Release(); sv[i]->Release(); } }
    { uint32_t* sp = (uint32_t*)_AddressOfReturnAddress(); uint32_t lo = (uint32_t)GetModuleHandleW(nullptr), hi = lo + 0x1000000; char t[600]; int at = 0, got = 0; auto top = (uint32_t*)((NT_TIB*)NtCurrentTeb())->StackBase;
      for (int i = 0; i < 1500 && sp + i < top && got < 28; i++) { uint32_t a = sp[i]; if (a > lo + 0x1000 && a < hi && (((uint8_t*)a)[-5] == 0xE8 || ((uint8_t*)a)[-2] == 0xFF || ((uint8_t*)a)[-3] == 0xFF || ((uint8_t*)a)[-6] == 0xFF)) { at += snprintf(t + at, sizeof t - at, " %X", a - lo); got++; } } Trace("   calls%s", got ? t : ""); }
    ID3D11Buffer* vb = nullptr; UINT st = 0, of = 0; c->IAGetVertexBuffers(0, 1, &vb, &st, &of);
    for (int k = 0; k < 5; k++) { ID3D11Buffer* b = k < 4 ? cb[k] : vb; if (!b) continue; D3D11_BUFFER_DESC d; b->GetDesc(&d); D3D11_BUFFER_DESC w{}; w.ByteWidth = 512; w.Usage = D3D11_USAGE_STAGING; w.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!g_peek) g_dev->CreateBuffer(&w, nullptr, &g_peek);
        UINT from = k == 4 ? of : 0; D3D11_BOX x{from, 0, 0, from + (d.ByteWidth - from < 512 ? d.ByteWidth - from : 512), 1, 1}; c->CopySubresourceRegion(g_peek, 0, 0, 0, 0, b, 0, &x);
        D3D11_MAPPED_SUBRESOURCE m; if (SUCCEEDED(c->Map(g_peek, 0, D3D11_MAP_READ, 0, &m))) { float f[128]; memcpy(f, m.pData, 512); c->Unmap(g_peek, 0); int rows = (int)((x.right - x.left) / 16); if (rows > 16) rows = 16;
            for (int r = 0; r < rows; r += 2) Trace("   %s%d size %u stride %u row %d: %g %g %g %g | %g %g %g %g", k < 4 ? "cb" : "vb", k, d.ByteWidth, st, r, f[r * 4], f[r * 4 + 1], f[r * 4 + 2], f[r * 4 + 3], f[r * 4 + 4], f[r * 4 + 5], f[r * 4 + 6], f[r * 4 + 7]); }
        b->Release(); }
}
// D3D11 swaps the functions behind the context's table as its state changes, so every version met during a trace gets its own hook.
static void* g_drawAt[2][6]; static void* g_drawTo[2][6];
template <int K> static void STDMETHODCALLTYPE hkDrawIdx(ID3D11DeviceContext* c, UINT n, UINT s, INT b) { if (g_trace) { if (n <= 6) SmallDraw(c, "DrawIndexed", n); else Trace(" DrawIndexed %u", n); } ((DrawIdx_t)g_drawTo[0][K])(c, n, s, b); }
template <int K> static void STDMETHODCALLTYPE hkDrawPlain(ID3D11DeviceContext* c, UINT n, UINT s) { if (g_trace) { if (n <= 6) SmallDraw(c, "Draw", n); else Trace(" Draw %u", n); } ((Draw_t)g_drawTo[1][K])(c, n, s); }
void PictureTraceDraws() {
    if (!g_ctx) return; void** vt = *(void***)g_ctx;
    static void* const to[2][6] = {{(void*)hkDrawIdx<0>, (void*)hkDrawIdx<1>, (void*)hkDrawIdx<2>, (void*)hkDrawIdx<3>, (void*)hkDrawIdx<4>, (void*)hkDrawIdx<5>}, {(void*)hkDrawPlain<0>, (void*)hkDrawPlain<1>, (void*)hkDrawPlain<2>, (void*)hkDrawPlain<3>, (void*)hkDrawPlain<4>, (void*)hkDrawPlain<5>}};
    for (int t = 0; t < 2; t++) for (int k = 0; k < 6; k++) {
        if (g_drawAt[t][k] == vt[12 + t]) break;
        if (g_drawAt[t][k]) continue;
        g_drawAt[t][k] = vt[12 + t]; int a = MH_CreateHook(vt[12 + t], to[t][k], &g_drawTo[t][k]), b = MH_EnableHook(vt[12 + t]); Log("LAB draw hook %d %d at %p: %d %d", t, k, vt[12 + t], a, b); break;
    }
}
// The flash on items one can take or use: its vertex shader gives the pixel shader the item's place across the picture, and a band
// runs over that. Our own vertex shader does the same work with that place corrected for the eye (engine.cpp, ShimmerView). The game's
// shader is known by the checksum in its file; another one is left alone. Without our constants the correction is nothing.
static const char kShimmer[] = R"(
cbuffer Game : register(b0) {
    float4 fogColor : packoffset(c1); float3 fogCurve : packoffset(c2); float4 toCamera[3] : packoffset(c3); float4 toScreen[2] : packoffset(c8);
    float4 toClip[4] : packoffset(c10); float3 eye : packoffset(c14); float4 plane : packoffset(c15); float4 toWorld[3] : packoffset(c21);
};
cbuffer Eye : register(b13) { float4 fix; };
struct In { float4 pos : POSITION; float3 t : TANGENT; float3 b : BINORMAL; float3 n : NORMAL; float4 a0 : TEXCOORD0; float4 a1 : TEXCOORD1; float4 a2 : TEXCOORD2;
    float4 a3 : TEXCOORD3; float4 a4 : TEXCOORD4; float4 a5 : TEXCOORD5; float4 c0 : COLOR0; float4 c1 : COLOR1; float4 bi : BLENDINDICES; };
struct Out { float4 place : TEXCOORD6; float4 view : TEXCOORD7; float one : TEXCOORD0; float3 t : TEXCOORD3; float3 b : TEXCOORD4; float3 n : TEXCOORD5; float4 pos : SV_Position; float clip : SV_ClipDistance0; };
float3 World(float3 v) { return v.x * toWorld[0].xyz + v.y * toWorld[1].xyz + v.z * toWorld[2].xyz; }
Out main(In i) {
    Out o; float4 p = float4(dot(i.pos, toClip[0]), dot(i.pos, toClip[1]), dot(i.pos, toClip[2]), dot(i.pos, toClip[3]));
    float4 s = float4(dot(toScreen[0], p), dot(toScreen[1], p), p.w, 1);
    float away = length(float3(dot(s, toCamera[0]), dot(s, toCamera[1]), dot(s, toCamera[2])));
    float fog = min(exp2((away * fogCurve.x + fogCurve.y) * 1.442695), 1);
    float4 same = p; same.x += dot(fix.xyz, float3(p.x, p.w, 1));
    o.place = float4(dot(toScreen[0], same), s.y, (fogColor.w - fogColor.w * fog) * fogCurve.z, p.w);
    float3 e = eye - i.pos.xyz; o.view = float4(dot(e, i.t), dot(e, i.b), dot(e, i.n), 1); o.one = 1;
    o.t = World(i.t); o.b = World(i.b); o.n = World(i.n); o.pos = p; o.clip = dot(plane, p);
    return o;
}
)";
typedef HRESULT(STDMETHODCALLTYPE* MakeVs_t)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11VertexShader**);
typedef HRESULT(WINAPI* Compile_t)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
static MakeVs_t o_makeVs; static ID3D11Buffer* g_shimmerCb = nullptr; static std::atomic<int> g_shimmers{0};
static HRESULT STDMETHODCALLTYPE hkMakeVs(ID3D11Device* dev, const void* code, SIZE_T size, ID3D11ClassLinkage* link, ID3D11VertexShader** out) {
    static const uint8_t mark[16] = {0xed, 0x6b, 0x70, 0x4f, 0x2e, 0xce, 0x2e, 0x52, 0x7d, 0x6d, 0x6f, 0x29, 0xe6, 0x93, 0x88, 0x07};
    if (g_set.shimmer != 2 && dev == g_dev && out && code && size == 3344 && !memcmp((const uint8_t*)code + 4, mark, 16)) {
        static ID3DBlob* own = nullptr; static std::once_flag once;
        std::call_once(once, [] {
            HMODULE dc = LoadLibraryA("d3dcompiler_47.dll"); Compile_t compile = dc ? (Compile_t)GetProcAddress(dc, "D3DCompile") : nullptr; ID3DBlob* err = nullptr;
            if (!compile || FAILED(compile(kShimmer, strlen(kShimmer), "shimmer", nullptr, nullptr, "main", "vs_4_0", 0, 0, &own, &err))) { own = nullptr; Log("SHIMMER our shader did not compile: %s", err ? (const char*)err->GetBufferPointer() : "no compiler"); }
            if (err) err->Release();
        });
        HRESULT hr = own ? o_makeVs(dev, own->GetBufferPointer(), own->GetBufferSize(), link, out) : E_FAIL;
        if (SUCCEEDED(hr)) { if (!g_shimmers++) Log("SHIMMER the flash on items now runs in step in both eyes"); return hr; }
        Log("SHIMMER left as the game has it");
    }
    return o_makeVs(dev, code, size, link, out);
}
// The numbers go to the graphics card only from inside one of the game's own calls on this thread (render target, blend state,
// viewport). Sent on our own at the start of an eye they crashed the graphics driver at about one level change in ten: the
// loading screen's thread can still be drawing then.
static float g_shimmerWant[4] = {}, g_shimmerHas[4] = {};
void PictureShimmer(float x, float w, float one) { const float k = g_set.shimmer ? 1.f : 0.f; g_shimmerWant[0] = x * k; g_shimmerWant[1] = w * k; g_shimmerWant[2] = one * k; }
static void ShimmerSend() {
    if (!g_shimmers || !Ours() || !memcmp(g_shimmerWant, g_shimmerHas, sizeof g_shimmerHas)) return;
    if (!g_shimmerCb) { D3D11_BUFFER_DESC d{}; d.ByteWidth = 16; d.BindFlags = D3D11_BIND_CONSTANT_BUFFER; if (FAILED(g_dev->CreateBuffer(&d, nullptr, &g_shimmerCb))) { g_shimmerCb = nullptr; return; } }
    memcpy(g_shimmerHas, g_shimmerWant, sizeof g_shimmerHas);
    g_ctx->UpdateSubresource(g_shimmerCb, 0, nullptr, g_shimmerHas, 0, 0); g_ctx->VSSetConstantBuffers(13, 1, &g_shimmerCb);
}
static std::atomic<bool> g_up{false};
bool PictureUp() { return g_up; }
static void Message(IDXGISwapChain* sc) {   // VR did not start: say so over the flat picture
    ID3D11Texture2D* bb = nullptr; if (!g_dev || !g_ctx || FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb))) return;
    static std::mutex one; std::lock_guard<std::mutex> only(one); static bool was = false; bool now = MonitorMessage(g_dev, g_ctx, bb);
    if (now != was) { was = now; Log("PICTURE the message that VR did not start is %s", now ? "on the monitor" : "gone"); }
    bb->Release();
}
static HRESULT STDMETHODCALLTYPE hkPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (flags & DXGI_PRESENT_TEST) return o_present(sc, sync, flags);
    if (sc == g_swap) g_up = true;
    if (sc != g_swap || !Ours()) {   // loading screens and videos present on their own
        C.other++; if (DWORD t = g_thread) if (t != GetCurrentThreadId()) C.overlap++;
        if (sc == g_swap && XrState() == 2) {
            bool page = g_page.exchange(false);
            if (Capture(0)) { C.loading++; FrameInfo fi; fi.flat = true; fi.stretch = page; ID3D11Texture2D* t[4] = {g_eyeTex[0], g_eyeTex[0], nullptr, nullptr}; XrSubmit(g_dev, g_ctx, t, Views(), fi);
                ID3D11Texture2D* bb = nullptr;   // a page fills the picture, a video only its 16:9 middle
                if (!page && g_set.monitor && SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb))) { MonitorDraw(g_dev, g_ctx, bb, g_eyeTex[0], nullptr, nullptr, 0); bb->Release(); }
            }
        }
        if (sc == g_swap && XrState() == 3) Message(sc);
        return o_present(sc, 0, flags);
    }
    Trace("Present (sync %u) eye %d", sync, g_eye);
    HudDone();
    Capture(g_eye < 0 ? 0 : g_eye);
    if (g_eye == 0) { C.held++; return S_OK; }
    if (g_got[0] && (XrState() != 3 || XrSized())) {   // the monitor shows the left eye
        ID3D11Texture2D* bb = nullptr;
        if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb))) {
            bool drawn = g_set.monitor && MonitorDraw(g_dev, g_ctx, bb, g_eyeTex[0], g_hudDrawn ? g_hudTex : nullptr, g_partTex, g_partMask);
            if (!drawn && g_eye == 1) g_ctx->CopyResource(bb, g_eyeTex[0]);
            bb->Release();
        }
    }
    if (XrState() == 3) Message(sc);
    C.present++;
    GpuEnd();   // before Present, which sends it to the card at once: stamped later it would wait for the next tick's work and count the idle time
    double t0 = NowMs();
    HRESULT r = o_present(sc, 0, flags);   // the monitor never paces the game
    g_presentUs += (uint32_t)((NowMs() - t0) * 1000);
    return r;
}

// HUD draws go to their own image with an alpha that adds up properly (premultiplied), whatever alpha the game wrote.
static std::map<ID3D11BlendState*, ID3D11BlendState*> g_blends, g_sheets; static bool g_sheet = false;
static ID3D11BlendState* HudBlend(ID3D11BlendState* from) {
    auto& all = g_sheet ? g_sheets : g_blends; auto it = all.find(from);
    if (it != all.end()) return it->second;
    D3D11_BLEND_DESC d{};
    if (from) from->GetDesc(&d); else { d.RenderTarget[0] = {FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, 15}; }
    auto& t = d.RenderTarget[0];
    if (t.RenderTargetWriteMask) {
        if (t.BlendEnable && (t.DestBlend == D3D11_BLEND_INV_SRC_ALPHA)) { t.SrcBlendAlpha = D3D11_BLEND_ONE; t.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA; }
        else if (t.BlendEnable) { t.SrcBlendAlpha = D3D11_BLEND_ZERO; t.DestBlendAlpha = D3D11_BLEND_ONE; }
        t.BlendOpAlpha = D3D11_BLEND_OP_ADD; t.RenderTargetWriteMask = g_sheet ? 7 : 15;   // a fade darkens the HUD, its empty places stay empty: the eyes get the sheet themselves
    }
    if (from) from->AddRef();
    ID3D11BlendState* to = nullptr; g_dev->CreateBlendState(&d, &to);
    return all[from] = to;
}
// A film is drawn without blending and carries no alpha, so it came out see-through on the panel. Its place in the HUD image is
// made solid black first and the film then writes its colours only.
static ID3D11BlendState* g_solid = nullptr; static bool g_filmClear = false;
static bool Solid(ID3D11BlendState* from) {
    D3D11_BLEND_DESC d{}; if (from) from->GetDesc(&d);
    if (d.RenderTarget[0].BlendEnable) return false;
    if (!g_solid) { d = {}; d.RenderTarget[0] = {FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, 7}; g_dev->CreateBlendState(&d, &g_solid); }
    if (g_solid && !g_filmClear) { g_filmClear = true; const float black[4] = {0, 0, 0, 1}; g_ctx->ClearRenderTargetView(g_hudRtv, black); }
    return g_solid != nullptr;
}
// D3D11 swaps its own Draw entries in the context's table while it runs, so draws are not hooked. The bracket changes
// where the Flash draws go instead: render target, depth, viewport, scissor and blend state. What the game asked for is
// kept and put back afterwards.
static ID3D11RenderTargetView* g_gameRt = nullptr; static ID3D11DepthStencilView* g_gameDs = nullptr; static bool g_redirected = false;
static ID3D11BlendState* g_gameBlend = nullptr; static float g_gameFactor[4]; static UINT g_gameMask = 0xffffffff;
static D3D11_VIEWPORT g_gameVp; static D3D11_RECT g_gameSc;
static bool Screen(ID3D11RenderTargetView* rt) {
    if (!rt) return false;
    bool yes = false; ID3D11Resource* r = nullptr; rt->GetResource(&r); ID3D11Texture2D* t = nullptr;
    if (r && SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t))) { D3D11_TEXTURE2D_DESC d; t->GetDesc(&d); yes = d.Width == g_w && d.Height == g_h && t != g_hudTex; t->Release(); }
    if (r) r->Release();
    return yes;
}
// Direct3D rewrites its own table now and then (seen after the options menu), which drops our entries without a word. The
// HUD then lands in the eyes or outside the picture. So they are checked before every page and put back.
static void Guard();
template <class T> static void Keep(T*& slot, T* v) { if (v) v->AddRef(); if (slot) slot->Release(); slot = v; }
static bool g_hooked = false;
static bool Splitting() { return g_phase && g_set.hud && g_hudRtv && Ours(); }

// The Flash page fills the game's whole picture (engine.cpp asks for the full page), so it is scaled to the whole HUD
// image. What comes after it (the mouse cursor) is placed in game pixels where the page is as high as the picture and
// centred, so it keeps its shape.
static void MapX(float& x, float& w) {
    if (g_phase == 1) { float s = (float)kHudW / g_w; x *= s; w *= s; }
    else { float s = (float)kHudH / g_h; x = kHudW * 0.5f + (x - g_w * 0.5f) * s; w *= s; }
}
static bool g_gameClips = false;   // the game's own raster state has the scissor test on
static void ApplyView() {
    if (!g_redirected) { o_setView(g_ctx, 1, &g_gameVp); o_setScissor(g_ctx, 1, &g_gameSc); return; }
    if (g_phase == 3) { D3D11_VIEWPORT v{0, 0, (float)kHudW, (float)kHudH, 0, 1}; D3D11_RECT r{0, 0, (LONG)kHudW, (LONG)kHudH}; o_setView(g_ctx, 1, &v); o_setScissor(g_ctx, 1, &r); return; }   // a film fills the panel
    float sy = (float)kHudH / g_h; D3D11_VIEWPORT v = g_gameVp; MapX(v.TopLeftX, v.Width); v.TopLeftY *= sy; v.Height *= sy;
    float x = (float)g_gameSc.left, w = (float)(g_gameSc.right - g_gameSc.left); MapX(x, w);
    D3D11_RECT r = {(LONG)floorf(x), (LONG)floorf(g_gameSc.top * sy), (LONG)ceilf(x + w), (LONG)ceilf(g_gameSc.bottom * sy)};
    if (g_part >= 0) {   // the part's piece of the page, moved to its place in the parts image
        const HudCell& k = kCells[g_part]; LONG dx = k.ax - k.x, dy = k.ay - k.y; v.TopLeftX += dx; v.TopLeftY += dy;
        if (!g_gameClips) r = {0, 0, (LONG)kHudW, (LONG)kHudH};   // test off: the game's rectangle is left over from something else
        r = {std::max<LONG>(r.left, k.x) + dx, std::max<LONG>(r.top, k.y) + dy, std::min<LONG>(r.right, k.x + k.w) + dx, std::min<LONG>(r.bottom, k.y + k.h) + dy};
        r.right = std::max(r.right, r.left); r.bottom = std::max(r.bottom, r.top);
    }
    o_setView(g_ctx, 1, &v); o_setScissor(g_ctx, 1, &r);
}
static void HudTarget(ID3D11RenderTargetView* rt, ID3D11DepthStencilView* ds) {
    Keep(g_gameRt, rt); Keep(g_gameDs, ds);
    if (Screen(rt)) {
        if (!g_hudCleared) { float c[4] = {}; g_ctx->ClearRenderTargetView(g_hudRtv, c); g_ctx->ClearDepthStencilView(g_hudDsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0); g_hudCleared = true; }
        if (g_part >= 0) o_setTargets(g_ctx, 1, &g_partRtv, ds ? g_partDsv : nullptr); else o_setTargets(g_ctx, 1, &g_hudRtv, ds ? g_hudDsv : nullptr);
        g_redirected = true; g_hudDrawn = true; C.hudDraws++;
    } else { o_setTargets(g_ctx, 1, &rt, ds); g_redirected = false; C.hudElsewhere++; }
    ApplyView();
}
// The glow's trail (underwater, blurred views): the game keeps the quarter-size glow picture of the last draw, dims it and adds
// the new glow. With two draws a tick each eye would get the other eye's trail, so each eye keeps its own. The dimming draw
// (colour x picture, blend DEST_COLOR / SRC_COLOR) starts the glow: there the picture is swapped for this eye's.
// No cost while no trail runs.
static ID3D11Texture2D* g_trailTex[2]; static ID3D11Texture2D* g_trailOf = nullptr; static uint32_t g_trailTick = 0; static int g_trailEye = -1; static bool g_trailBlend = false;
static void TrailCheck(ID3D11RenderTargetView* rt) {
    if (!rt || !g_set.trail || g_eye < 0 || !Ours()) return;
    uint32_t now = g_tick.load(); if (g_trailTick == now && g_trailEye == g_eye) return;   // once per eye and tick
    ID3D11Resource* r = nullptr; rt->GetResource(&r); ID3D11Texture2D* t = nullptr; if (r) { r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t); r->Release(); }
    if (!t) return;
    D3D11_TEXTURE2D_DESC d; t->GetDesc(&d);
    if (abs((int)d.Width - (int)g_w / 4) <= 1 && abs((int)d.Height - (int)g_h / 4) <= 1 && d.SampleDesc.Count == 1) {
        bool same = g_trailOf == t && g_trailTex[0] && g_trailTex[1];
        if (same) { D3D11_TEXTURE2D_DESC k; g_trailTex[0]->GetDesc(&k); same = k.Width == d.Width && k.Height == d.Height && k.Format == d.Format; }
        if (!same) {
            Drop(g_trailTex[0]); Drop(g_trailTex[1]); g_trailTex[0] = g_trailTex[1] = nullptr; d.MipLevels = d.ArraySize = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = d.MiscFlags = 0;
            bool ok = SUCCEEDED(g_dev->CreateTexture2D(&d, nullptr, &g_trailTex[0])) && SUCCEEDED(g_dev->CreateTexture2D(&d, nullptr, &g_trailTex[1]));
            Log("PICTURE glow trail %ux%u format %d: %s", d.Width, d.Height, d.Format, ok ? "each eye keeps its own" : "no room for a second one"); g_trailOf = t;
            if (!ok) { Drop(g_trailTex[0]); Drop(g_trailTex[1]); g_trailTex[0] = g_trailTex[1] = nullptr; g_set.trail = 0; t->Release(); return; }
            g_trailEye = -1;
        }
        bool runs = g_trailEye == 1 - g_eye && now - g_trailTick <= 1;
        if (runs) { g_ctx->CopyResource(g_trailTex[g_trailEye], t); g_ctx->CopyResource(t, g_trailTex[g_eye]); }
        else g_ctx->CopyResource(g_trailTex[1 - g_eye], t);   // it starts: both eyes from the same picture
        g_trailTick = now; g_trailEye = g_eye; C.trail++;
    }
    t->Release();
}
static void TrailBlend(ID3D11BlendState* b) {
    g_trailBlend = false; if (!b || !g_set.trail || g_eye < 0) return;
    D3D11_BLEND_DESC d; b->GetDesc(&d); auto& t = d.RenderTarget[0];
    g_trailBlend = t.BlendEnable && t.SrcBlend == D3D11_BLEND_DEST_COLOR && t.DestBlend == D3D11_BLEND_SRC_COLOR && t.BlendOp == D3D11_BLEND_OP_ADD;
    if (g_trailBlend) { ID3D11RenderTargetView* rt = nullptr; g_ctx->OMGetRenderTargets(1, &rt, nullptr); TrailCheck(rt); Drop(rt); }
}
// The game draws Flash without a scissor test, so while a part is drawn the same raster state is used with the test on:
// nothing of one part can land in another's place.
typedef void(STDMETHODCALLTYPE* SetRasterFn)(Ctx*, ID3D11RasterizerState*); static SetRasterFn o_setRaster; static ID3D11RasterizerState* g_gameRs = nullptr;
static ID3D11RasterizerState* Clipped(ID3D11RasterizerState* from) {
    struct Pair { ID3D11RasterizerState* to; bool on; };
    static std::map<ID3D11RasterizerState*, Pair> all; static ID3D11Device* of = nullptr; if (of != g_dev) { all.clear(); of = g_dev; }
    auto it = all.find(from);
    if (it == all.end()) {
        D3D11_RASTERIZER_DESC d{}; if (from) { from->GetDesc(&d); from->AddRef(); } else { d.FillMode = D3D11_FILL_SOLID; d.CullMode = D3D11_CULL_BACK; d.DepthClipEnable = TRUE; }
        bool on = d.ScissorEnable != 0; d.ScissorEnable = TRUE; ID3D11RasterizerState* to = nullptr; g_dev->CreateRasterizerState(&d, &to); it = all.emplace(from, Pair{to ? to : from, on}).first;
    }
    g_gameClips = it->second.on; return it->second.to;
}
static void STDMETHODCALLTYPE hkSetRaster(Ctx* c, ID3D11RasterizerState* r) {
    if (c == g_ctx && g_part >= 0) { bool was = g_gameClips; Keep(g_gameRs, r); o_setRaster(c, Clipped(r)); if (was != g_gameClips) ApplyView(); return; }
    o_setRaster(c, r);
}
bool PicturePart(int part) {
    if (!g_ctx || !Splitting() || g_phase != 1 || !g_redirected) { g_part = -1; return false; }
    if (part >= 0 && !g_partDsv) {
        static bool bad = false; if (bad) return false;
        D3D11_TEXTURE2D_DESC d; g_hudTex->GetDesc(&d); d.Width = kPartsW; d.Height = kPartsH; HRESULT a = g_dev->CreateTexture2D(&d, nullptr, &g_partTex); if (SUCCEEDED(a)) a = g_dev->CreateRenderTargetView(g_partTex, nullptr, &g_partRtv);
        d.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; d.BindFlags = D3D11_BIND_DEPTH_STENCIL; ID3D11Texture2D* t = nullptr; if (SUCCEEDED(a)) a = g_dev->CreateTexture2D(&d, nullptr, &t); if (SUCCEEDED(a)) a = g_dev->CreateDepthStencilView(t, nullptr, &g_partDsv); Drop(t);
        Log("PICTURE HUD parts image %dx%d %s", kPartsW, kPartsH, SUCCEEDED(a) ? "made" : "FAILED: the HUD stays in one piece"); if (FAILED(a)) { bad = true; Drop(g_partRtv); Drop(g_partTex); return false; }
    }
    if (part >= 0 && !g_partMask) { float c[4] = {}; g_ctx->ClearRenderTargetView(g_partRtv, c); g_ctx->ClearDepthStencilView(g_partDsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0); }
    if (o_setRaster && part >= 0 && g_part < 0) { ID3D11RasterizerState* now = nullptr; g_ctx->RSGetState(&now); Keep(g_gameRs, now); o_setRaster(g_ctx, Clipped(now)); Drop(now); }
    else if (o_setRaster && part < 0 && g_part >= 0) o_setRaster(g_ctx, g_gameRs);
    g_part = part; if (part >= 0) g_partMask |= 1u << part;
    ID3D11RenderTargetView* rt = g_gameRt; ID3D11DepthStencilView* ds = g_gameDs; HudTarget(rt, ds);
    return true;
}
static void STDMETHODCALLTYPE hkSetTargets(Ctx* c, UINT n, ID3D11RenderTargetView* const* v, ID3D11DepthStencilView* d) {
    if (c == g_ctx) ShimmerSend();
    if (g_trace && c == g_ctx) {
        PictureTraceDraws(); ID3D11Texture2D* t = nullptr; ID3D11Resource* r = nullptr; D3D11_TEXTURE2D_DESC td{};
        if (n && v && v[0]) { v[0]->GetResource(&r); if (r && SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t))) { t->GetDesc(&td); t->Release(); } if (r) r->Release(); }
        Trace(" targets %u: %ux%u format %d tex %p depth %p", n, td.Width, td.Height, td.Format, t, d);
    }
    if (c == g_ctx && n == 1 && v && Splitting()) { HudTarget(v[0], d); return; }
    o_setTargets(c, n, v, d);
    if (g_trailBlend && c == g_ctx && n && v) TrailCheck(v[0]);
}
static void STDMETHODCALLTYPE hkSetBlend(Ctx* c, ID3D11BlendState* b, const float* f, UINT m) {
    if (c == g_ctx) ShimmerSend();
    if (c == g_ctx && Splitting()) {
        Keep(g_gameBlend, b); if (f) memcpy(g_gameFactor, f, 16); else for (float& x : g_gameFactor) x = 1; g_gameMask = m;
        o_setBlend(c, g_phase == 3 && Solid(b) ? g_solid : HudBlend(b), f, m); return;
    }
    if (c == g_ctx) TrailBlend(b);
    o_setBlend(c, b, f, m);
}
static void STDMETHODCALLTYPE hkSetView(Ctx* c, UINT n, const D3D11_VIEWPORT* v) {
    if (c == g_ctx) ShimmerSend();
    if (g_trace && c == g_ctx && n && v) Trace(" viewport %.0f %.0f %.0f %.0f", v->TopLeftX, v->TopLeftY, v->Width, v->Height);
    if (c == g_ctx && n && v && Splitting()) { g_gameVp = *v; ApplyView(); return; }
    o_setView(c, n, v);
}
static void STDMETHODCALLTYPE hkSetScissor(Ctx* c, UINT n, const D3D11_RECT* r) {
    if (g_trace && c == g_ctx && n && r) Trace(" scissor %ld %ld %ld %ld", r->left, r->top, r->right, r->bottom);
    if (c == g_ctx && n && r && Splitting()) { g_gameSc = *r; ApplyView(); return; }
    o_setScissor(c, n, r);
}
// This entry changes several times a picture, so the functions behind it are hooked themselves, each version once. A missed
// clear leaves the HUD's own mask stale, and a stale mask hides the HUD.
static const int kClears = 8; static void* g_clearAt[kClears]; static ClearDepthFn g_clearTo[kClears]; static int g_clears = 0;
template <int N> static void STDMETHODCALLTYPE hkClearDepth(Ctx* c, ID3D11DepthStencilView* d, UINT f, FLOAT z, UINT8 s) {
    if (c == g_ctx && Splitting() && g_redirected && d == g_gameDs) d = g_part >= 0 ? g_partDsv : g_hudDsv;
    g_clearTo[N](c, d, f, z, s);
}
static void WatchClear(void* at) {
    for (int i = 0; i < g_clears; i++) if (g_clearAt[i] == at) return;
    static bool full = false; if (g_clears == kClears) { if (!full) Log("HOOK clear depth: more versions than expected"); full = true; return; }
    static void* const to[kClears] = {(void*)hkClearDepth<0>, (void*)hkClearDepth<1>, (void*)hkClearDepth<2>, (void*)hkClearDepth<3>, (void*)hkClearDepth<4>, (void*)hkClearDepth<5>, (void*)hkClearDepth<6>, (void*)hkClearDepth<7>};
    int n = g_clears++; g_clearAt[n] = at;
    MH_STATUS a = MH_CreateHook(at, to[n], (void**)&g_clearTo[n]), b = a == MH_OK ? MH_EnableHook(at) : a;
    Log("HOOK clear depth version %d at %p: %s, tick %u", n + 1, at, b == MH_OK ? "in place" : MH_StatusToString(b), g_tick.load());
}
static void Guard() {
    if (!g_ctx || !g_hooked) return;
    static const struct { int slot; void* to; void** orig; } h[] = {{33, (void*)hkSetTargets, (void**)&o_setTargets}, {35, (void*)hkSetBlend, (void**)&o_setBlend}, {44, (void*)hkSetView, (void**)&o_setView},
        {45, (void*)hkSetScissor, (void**)&o_setScissor}, {43, (void*)hkSetRaster, (void**)&o_setRaster}};
    void** vt = *(void***)g_ctx; if (g_set.guard) WatchClear(vt[53]);
    for (auto& i : h) if (vt[i.slot] != i.to) {
        void* now = vt[i.slot]; HMODULE m = nullptr; wchar_t name[MAX_PATH] = L"?";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)now, &m)) GetModuleFileNameW(m, name, MAX_PATH);
        const wchar_t* file = wcsrchr(name, 92); file = file ? file + 1 : name; bool d3d = !_wcsicmp(file, L"d3d11.dll");
        C.lost++;
        static int said = 0; if (said < 40) { said++; Log("HOOK the graphics table lost entry %d to %ls+%X, tick %u: %s", i.slot, file, (unsigned)((uint8_t*)now - (uint8_t*)m), g_tick.load(), d3d && g_set.guard ? "put back" : "left alone"); }
        if (d3d && g_set.guard) Slot(g_ctx, i.slot, i.to, i.orig);   // another program's hook calls ours, taking the entry back would go round in circles
    }
}
void PictureHud(bool inside, bool film) {
    if (!g_ctx || !Ours() || !g_set.hud || !g_hudRtv) return;
    if (XrState() == 3 && !XrSized()) return;   // no VR: the game draws its HUD itself
    Guard();
    bool fresh = g_phase == 0;
    g_phase = film && inside ? 3 : inside ? 1 : 2;
    if (!fresh) {   // a film's state differs from the page's
        ApplyView(); if (film || g_filmClear) { ID3D11BlendState* bs = nullptr; Keep(bs, g_gameBlend); float f[4]; memcpy(f, g_gameFactor, 16); hkSetBlend(g_ctx, bs, f, g_gameMask); Drop(bs); }
        return;
    }
    ID3D11RenderTargetView* rt = nullptr; ID3D11DepthStencilView* ds = nullptr; g_ctx->OMGetRenderTargets(1, &rt, &ds);
    ID3D11BlendState* bs = nullptr; float f[4]; UINT m; g_ctx->OMGetBlendState(&bs, f, &m);
    UINT n = 1; g_gameVp = {0, 0, (float)g_w, (float)g_h, 0, 1}; g_ctx->RSGetViewports(&n, &g_gameVp); if (!n) g_gameVp = {0, 0, (float)g_w, (float)g_h, 0, 1};
    n = 1; g_ctx->RSGetScissorRects(&n, &g_gameSc); if (!n) g_gameSc = {0, 0, (LONG)g_w, (LONG)g_h};
    HudTarget(rt, ds); hkSetBlend(g_ctx, bs, f, m);
    Drop(rt); Drop(ds); Drop(bs);
}
static void HudDone() {   // just before Present
    if (!g_phase) return;
    bool was = Splitting(); g_phase = 0; g_part = -1; if (!was) return;
    o_setTargets(g_ctx, 1, &g_gameRt, g_gameDs); o_setBlend(g_ctx, g_gameBlend, g_gameFactor, g_gameMask); o_setView(g_ctx, 1, &g_gameVp); o_setScissor(g_ctx, 1, &g_gameSc); g_redirected = false;
    Keep<ID3D11RenderTargetView>(g_gameRt, nullptr); Keep<ID3D11DepthStencilView>(g_gameDs, nullptr); Keep<ID3D11BlendState>(g_gameBlend, nullptr);
}

bool PictureHasPart(int part) { return g_partMask >> part & 1; }
bool PictureSheet(bool on) {
    if (on && (!Splitting() || g_phase != 1 || !g_redirected)) return false;
    if (g_sheet == on) return on;
    g_sheet = on; ID3D11BlendState* bs = nullptr; Keep(bs, g_gameBlend); float f[4]; memcpy(f, g_gameFactor, 16); hkSetBlend(g_ctx, bs, f, g_gameMask); Drop(bs); return true;
}
bool PictureOverEyes(bool on) {
    if (!on) { PictureHud(true); return true; }
    if (!Splitting() || g_phase != 1 || !g_redirected) return false;
    HudDone(); return true;
}

void PictureAttach(IDXGISwapChain* swap) {
    if (!swap || swap == g_swap) return;
    if (g_swap) Log("PICTURE the game made a new swap chain %p", swap);
    ID3D11Device* dev = nullptr;
    if (FAILED(swap->GetDevice(__uuidof(ID3D11Device), (void**)&dev))) { Log("PICTURE swap chain %p gives no device", swap); return; }
    if (dev != g_dev) { g_eyeTex[0] = g_eyeTex[1] = nullptr; g_hudTex = nullptr; g_hudRtv = nullptr; g_hudDsv = nullptr; g_partTex = nullptr; g_partRtv = nullptr; g_partDsv = nullptr; g_blends.clear(); g_sheets.clear(); g_solid = nullptr; g_trailTex[0] = g_trailTex[1] = nullptr; g_trailOf = nullptr; }
    g_swap = swap; g_dev = dev; g_dev->GetImmediateContext(&g_ctx);
    ID3D10Multithread* mt = nullptr; if (SUCCEEDED(g_ctx->QueryInterface(__uuidof(ID3D10Multithread), (void**)&mt)) || SUCCEEDED(g_dev->QueryInterface(__uuidof(ID3D10Multithread), (void**)&mt))) {
        BOOL was = mt->GetMultithreadProtected(); if (g_set.guardThreads) mt->SetMultithreadProtected(TRUE); Log("PICTURE Direct3D guards its calls against other threads: %d, now %d", was, mt->GetMultithreadProtected()); mt->Release();
    } else Log("PICTURE no thread guard in this Direct3D");
    DXGI_SWAP_CHAIN_DESC d{}; swap->GetDesc(&d);
    Log("PICTURE swap chain %p %ux%u format %d buffers %u effect %d flags %X windowed %d, device %p level %x flags %x", swap, d.BufferDesc.Width, d.BufferDesc.Height, d.BufferDesc.Format, d.BufferCount, d.SwapEffect, d.Flags,
        d.Windowed, dev, dev->GetFeatureLevel(), dev->GetCreationFlags());
    WindowKeys(d.OutputWindow);
    bool ok = Slot(swap, 8, (void*)hkPresent, (void**)&o_present);
    ok &= Slot(g_ctx, 44, (void*)hkSetView, (void**)&o_setView) && Slot(g_ctx, 45, (void*)hkSetScissor, (void**)&o_setScissor);
    ok &= Slot(g_ctx, 35, (void*)hkSetBlend, (void**)&o_setBlend) && Slot(g_ctx, 33, (void*)hkSetTargets, (void**)&o_setTargets);
    ok &= Slot(g_ctx, 43, (void*)hkSetRaster, (void**)&o_setRaster);
    if (!Slot(g_dev, 12, (void*)hkMakeVs, (void**)&o_makeVs)) Log("SHIMMER shader hook failed");
    g_hooked = ok; Log("PICTURE hooks %s", ok ? "in place" : "FAILED");
    ID3D11Texture2D* bb = nullptr;
    if (SUCCEEDED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb))) { Targets(bb); bb->Release(); }
}

void PictureBeginEye(int eye) {
    if (eye <= 0) GpuBegin();
    Guard(); g_thread = GetCurrentThreadId(); g_eye = eye; g_phase = 0; g_filmClear = g_sheet = false; g_part = -1; g_partMask = 0;
    if (eye <= 0) { g_got[0] = g_got[1] = false; g_hudDrawn = false; }
    PictureShimmer(0, 0, 0);   // until the camera is known
    g_hudCleared = false;   // both draws make the HUD image; the second one is kept
}

void PictureEndTick(bool pair, const Views& used, const FrameInfo& info) {
    HudDone();
    g_thread = 0; g_eye = -1;
    if (g_got[0] && (!pair || g_got[1])) {
        std::string dump, snap; { std::lock_guard<std::mutex> lk(g_dumpMx); dump.swap(g_dump); snap.swap(g_snap); }
        if (!dump.empty()) {
            SaveBmp(g_eyeTex[0], dump + "_L.bmp"); if (pair) SaveBmp(g_eyeTex[1], dump + "_R.bmp"); if (g_hudDrawn) SaveBmp(g_hudTex, dump + "_hud.bmp"); if (g_partMask) SaveBmp(g_partTex, dump + "_parts.bmp");
            Log("DUMP %s tick %u, both eyes %d, hud %d, crosshair %d at %.2f %.2f %.2f m, menu %d", dump.c_str(), g_tick.load(), pair, g_hudDrawn, info.cross, info.crossAt[0], info.crossAt[1], info.crossAt[2], info.menu);
        }
        if (!snap.empty()) Snapshot(snap, pair);
        FrameInfo fi = info; fi.parts = g_hudDrawn ? g_partMask : 0;
        ID3D11Texture2D* t[4] = {g_eyeTex[0], pair ? g_eyeTex[1] : g_eyeTex[0], g_hudDrawn ? g_hudTex : nullptr, fi.parts ? g_partTex : nullptr};
        double t0 = NowMs();
        XrSubmit(g_dev, g_ctx, t, used, fi);
        g_copyUs += (uint32_t)((NowMs() - t0) * 1000);
    } else if (pair) C.odd++;
}

void PictureStats(double s) {
    uint32_t p = C.present.exchange(0); double sum, mx; uint32_t n;
    { std::lock_guard<std::mutex> lk(g_gpuMx); sum = g_gpuSum; mx = g_gpuMax; n = g_gpuN; g_gpuSum = g_gpuMax = 0; g_gpuN = 0; }
    if (uint32_t o = C.overlap.exchange(0)) Log("PICTURE the loading screen drew %u times while the game was drawing", o);
    Log("PICTURE per s: presented %.1f, first eye held back %.1f, loading and video pictures %.1f (%.1f sent), HUD targets %.0f (elsewhere %.0f), pairs missing an eye %u, lost hooks %u, glow trails kept apart %.0f; GPU per tick %.2f ms, longest %.2f", p / s,
        C.held.exchange(0) / s, C.other.exchange(0) / s, C.loading.exchange(0) / s, C.hudDraws.exchange(0) / s, C.hudElsewhere.exchange(0) / s, C.odd.exchange(0), C.lost.exchange(0), C.trail.exchange(0) / s, n ? sum / n : 0.0, mx);
}
