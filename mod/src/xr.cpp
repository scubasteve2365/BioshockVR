// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// OpenXR on its own thread with its own D3D11 device. The game never waits for the headset: it copies each finished
// pair into a ring of shared textures and goes on. Every game pair is submitted once, with the pose it was drawn for.
// Ported from Ori and the Will of the Wisps VR (same author, MIT): ring, start-up retries, add-on logging.
#include "common.h"
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#define XR_NO_PROTOTYPES
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

static std::atomic<int> g_state{0};  // 0 off, 1 starting, 2 running, 3 failed, 4 stopped
static std::atomic<bool> g_quit{false}, g_done{false}, g_ready{false}, g_wantRecenter{true}, g_onVd{false};
static std::atomic<double> g_period{0};
static HANDLE g_newPair, g_sized, g_drawn;             // events: the headset's size is known, the game's size is known
static int g_w = 0, g_h = 0, g_recW = 0, g_recH = 0;
static int g_error = 0; static char g_problemText[900] = "", g_problem[160] = "", g_runtime[128] = "no OpenXR", g_headset[256] = "";
static std::mutex g_whyMx; static char g_why[24] = "start";
static std::mutex g_viewsMx; static Views g_views;
static struct { uint32_t frames, submitted, repeated, copied, busy, late; double waitMax, endMax, copyMax, waitSum, pairSum, beginSum, endSum, shown; } S;
static std::mutex g_statMx;

double XrPeriod() { return g_period; }
bool XrViews(Views* out) { std::lock_guard<std::mutex> lk(g_viewsMx); *out = g_views; return g_views.valid; }
static std::atomic<bool> g_labTurned{false}; static std::atomic<float> g_labYaw{0};
void XrLabHead(float yaw) { g_labYaw = yaw; g_labTurned = true; }
void XrRecenter(const char* why) { { std::lock_guard<std::mutex> lk(g_whyMx); strcpy_s(g_why, why); } g_wantRecenter = true; }
int XrState() { return g_state; }
const char* XrProblem() { return g_problem; }
const char* XrProblemText() { return g_problemText; }
bool XrSized() { return g_recW > 0; }
const char* XrRuntime() { return g_runtime; }
const char* XrHeadset() { return g_headset; }
bool XrOnVirtualDesktop() { return g_onVd; }

// ------------------------------------------------------------------------------------------------ OpenXR functions
static PFN_xrGetInstanceProcAddr p_gipa;
static XrInstance g_inst = XR_NULL_HANDLE; static XrSystemId g_sys = 0; static XrSession g_sess = XR_NULL_HANDLE; static XrSpace g_space = XR_NULL_HANDLE, g_viewSpace = XR_NULL_HANDLE;
static int64_t g_format = 0;
template <class T> static bool Fn(const char* n, T& f) {
    f = nullptr;
    if (XR_FAILED(p_gipa(g_inst, n, (PFN_xrVoidFunction*)&f)) || !f) { Log("XR missing function %s", n); return false; }
    return true;
}
#define CHECK(x) do { XrResult r_ = (x); if (XR_FAILED(r_)) { Log("XR %s failed: %d", #x, (int)r_); g_error = (int)r_; sprintf_s(g_problem, "OpenXR error %d", (int)r_); return false; } } while (0)
static PFN_xrPollEvent p_poll; static PFN_xrBeginSession p_beginSession; static PFN_xrEndSession p_endSession; static PFN_xrWaitFrame p_wait; static PFN_xrBeginFrame p_begin; static PFN_xrEndFrame p_end;
static PFN_xrLocateViews p_locate; static PFN_xrCreateReferenceSpace p_createSpace; static PFN_xrCreateSwapchain p_createSwap; static PFN_xrEnumerateSwapchainImages p_images;
static PFN_xrAcquireSwapchainImage p_acquire; static PFN_xrWaitSwapchainImage p_waitImage; static PFN_xrReleaseSwapchainImage p_release; static PFN_xrDestroySession p_destroySession; static PFN_xrDestroyInstance p_destroyInstance;

// ------------------------------------------------------------------------------------------------ D3D11, XR side
static ID3D11Device* g_dev; static ID3D11DeviceContext* g_ctx; static ID3D11VertexShader* g_vs; static ID3D11PixelShader *g_ps, *g_sharp; static ID3D11Buffer* g_cb;
static ID3D11SamplerState* g_linear; static ID3D11RasterizerState* g_noCull; static ID3D11BlendState *g_over, *g_colours;
struct Swap { XrSwapchain h = XR_NULL_HANDLE; std::vector<XrSwapchainImageD3D11KHR> img; std::vector<ID3D11RenderTargetView*> rtv; int w = 0, h_ = 0; const char* name = ""; bool held = false; uint32_t index = 0; double lost = 0; };
static Swap g_eyeSwap[2], g_panelSwap, g_menuSwap, g_partSwap;
static ID3D11Texture2D* g_panelTex; static ID3D11RenderTargetView* g_panelRtv; static ID3D11ShaderResourceView* g_panelSrv;   // HUD page as shown, for the projection layer

// Ring slot: left, right, HUD, HUD parts. Key 0 = free for the game, key 1 = written. All four always move together.
static const int kSlots = 4, kTex = 4;
struct Slot {
    ID3D11Texture2D *xr[kTex] = {}, *game[kTex] = {}; IDXGIKeyedMutex *xm[kTex] = {}, *gm[kTex] = {}; ID3D11ShaderResourceView* srv[kTex] = {}; HANDLE share[kTex] = {};
    std::atomic<uint64_t> seq{0}; std::atomic<bool> held{false}; Views views; FrameInfo info; bool hud = false; uint32_t tick = 0;
};
static Slot g_slots[kSlots]; static uint64_t g_seq = 0; static Slot* g_shown;
static bool TakeAll(IDXGIKeyedMutex** m, UINT64 key) {
    for (int i = 0; i < kTex; i++) if (m[i]->AcquireSync(key, 0) != S_OK) { while (--i >= 0) m[i]->ReleaseSync(key); return false; }
    return true;
}
static void GiveAll(IDXGIKeyedMutex** m, UINT64 key) { for (int i = 0; i < kTex; i++) m[i]->ReleaseSync(key); }

static const char* kShader = R"(
Texture2D src : register(t0); SamplerState smp : register(s0);
cbuffer C : register(b0) { float4 corner[4]; float4 part; float4 hole; };
void vs(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0) { uv = lerp(part.xy, part.zw, float2(id & 1, id >> 1)); pos = corner[id]; }
float4 ps(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target { float4 c = src.Sample(smp, uv); if (all(abs(uv - hole.xy) < hole.zw)) c = 0; return c; }
// A mild sharpen for the eyes: the four neighbours are subtracted, less where the picture is already near black, near white or
// strongly contrasted, so edges get no halo. The idea of limiting it that way is AMD's Contrast Adaptive Sharpening.
float4 sharp(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float2 size; src.GetDimensions(size.x, size.y); float2 d = 1 / size;
    float3 c = src.SampleLevel(smp, uv, 0).rgb, n = src.SampleLevel(smp, uv - float2(0, d.y), 0).rgb, s = src.SampleLevel(smp, uv + float2(0, d.y), 0).rgb, w = src.SampleLevel(smp, uv - float2(d.x, 0), 0).rgb, e = src.SampleLevel(smp, uv + float2(d.x, 0), 0).rgb;
    float3 lo = min(c, min(min(n, s), min(w, e))), hi = max(c, max(max(n, s), max(w, e))), k = -sqrt(saturate(min(lo, 1 - hi) / max(hi, 0.0001))) / 7;
    return float4(saturate((c + k * (n + s + w + e)) / (1 + 4 * k)), 1);
}
)";
struct PassData { float corner[16], part[4], hole[4]; };
static bool MakePass() {
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    pD3DCompile compile = dc ? (pD3DCompile)GetProcAddress(dc, "D3DCompile") : nullptr;
    if (!compile) { Log("XR no shader compiler"); return false; }
    ID3DBlob *v = nullptr, *p = nullptr, *err = nullptr;
    if (FAILED(compile(kShader, strlen(kShader), "x", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &v, &err)) || FAILED(compile(kShader, strlen(kShader), "x", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &p, &err))) { Log("XR shader error"); return false; }
    g_dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &g_vs); g_dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &g_ps);
    v->Release(); p->Release(); p = nullptr;
    if (SUCCEEDED(compile(kShader, strlen(kShader), "x", nullptr, nullptr, "sharp", "ps_5_0", 0, 0, &p, &err))) { g_dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &g_sharp); p->Release(); } else Log("XR sharpen shader error: the row Smooth edges works without it");
    D3D11_BUFFER_DESC cb{}; cb.ByteWidth = sizeof(PassData); cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER; g_dev->CreateBuffer(&cb, nullptr, &g_cb);
    D3D11_SAMPLER_DESC sd{}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX; g_dev->CreateSamplerState(&sd, &g_linear);
    D3D11_RASTERIZER_DESC rd{}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = FALSE; g_dev->CreateRasterizerState(&rd, &g_noCull);
    D3D11_BLEND_DESC bd{}; auto& t = bd.RenderTarget[0]; t.BlendEnable = TRUE; t.SrcBlend = t.SrcBlendAlpha = D3D11_BLEND_ONE; t.DestBlend = t.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA; t.BlendOp = t.BlendOpAlpha = D3D11_BLEND_OP_ADD; t.RenderTargetWriteMask = 15;
    g_dev->CreateBlendState(&bd, &g_over);
    bd = {}; t.RenderTargetWriteMask = 7; g_dev->CreateBlendState(&bd, &g_colours);   // colours only, the alpha stays
    return g_vs && g_ps && g_cb && g_linear && g_noCull && g_over;
}
static bool MakeDevice(const LUID& want) {
    IDXGIFactory1* f = nullptr; if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) return false;
    IDXGIAdapter1 *chosen = nullptr, *a = nullptr; bool zero = !want.HighPart && !want.LowPart;  // SteamVR's null driver reports zero
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d); bool match = !zero && d.AdapterLuid.HighPart == want.HighPart && d.AdapterLuid.LowPart == want.LowPart;
        if (!chosen && (match || (zero && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)))) { chosen = a; Log("XR device on %ls", d.Description); continue; }
        a->Release();
    }
    f->Release();
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(chosen, chosen ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx);
    if (chosen) chosen->Release();
    if (FAILED(hr)) Log("XR device failed %08lx", (unsigned long)hr);
    return SUCCEEDED(hr);
}
static bool MakeSlots() {
    bool srgb = g_format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    for (auto& s : g_slots) for (int e = 0; e < kTex; e++) {
        D3D11_TEXTURE2D_DESC d{}; d.Width = e == 3 ? kPartsW : e == 2 ? kHudW : g_w; d.Height = e == 3 ? kPartsH : e == 2 ? kHudH : g_h; d.MipLevels = d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS; d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &s.xr[e]))) { Log("XR ring texture failed"); return false; }
        s.xr[e]->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&s.xm[e]);
        IDXGIResource* r = nullptr; s.xr[e]->QueryInterface(__uuidof(IDXGIResource), (void**)&r); if (r) { r->GetSharedHandle(&s.share[e]); r->Release(); }
        D3D11_SHADER_RESOURCE_VIEW_DESC v{}; v.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM; v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; v.Texture2D.MipLevels = 1;
        g_dev->CreateShaderResourceView(s.xr[e], &v, &s.srv[e]);
        if (!s.xm[e] || !s.share[e] || !s.srv[e]) { Log("XR ring setup failed"); return false; }
    }
    Log("XR ring of %d shared pairs %dx%d ready", kSlots, g_w, g_h);
    D3D11_TEXTURE2D_DESC d{}; d.Width = kHudW; d.Height = kHudH; d.MipLevels = d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    D3D11_RENDER_TARGET_VIEW_DESC rv{}; rv.Format = (DXGI_FORMAT)g_format; rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = (DXGI_FORMAT)g_format; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_panelTex)) || FAILED(g_dev->CreateRenderTargetView(g_panelTex, &rv, &g_panelRtv)) || FAILED(g_dev->CreateShaderResourceView(g_panelTex, &sv, &g_panelSrv))) { Log("XR panel image failed"); return false; }
    return true;
}

// ------------------------------------------------------------------------------------------------ start
static bool MakeSwap(Swap& s, int w, int h) {
    XrSwapchainCreateInfo c{XR_TYPE_SWAPCHAIN_CREATE_INFO}; c.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT; c.format = g_format; c.sampleCount = 1; c.width = s.w = w; c.height = s.h_ = h; c.faceCount = c.arraySize = c.mipCount = 1;
    CHECK(p_createSwap(g_sess, &c, &s.h)); uint32_t ic = 0; CHECK(p_images(s.h, 0, &ic, nullptr)); s.img.assign(ic, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR}); CHECK(p_images(s.h, ic, &ic, (XrSwapchainImageBaseHeader*)s.img.data())); s.rtv.assign(ic, nullptr);
    return true;
}
static bool StartXr() {
    RuntimeCheck(); RuntimeLayers();
    HMODULE loader = LoadLibraryW((std::wstring(g_dir) + L"openxr_loader.dll").c_str());
    p_gipa = loader ? (PFN_xrGetInstanceProcAddr)GetProcAddress(loader, "xrGetInstanceProcAddr") : nullptr;
    if (!p_gipa) { Log("XR openxr_loader.dll did not load, error %lu", GetLastError()); strcpy_s(g_problem, "openxr_loader.dll is missing"); g_error = -1000; return false; }
    PFN_xrCreateInstance create; if (!Fn("xrCreateInstance", create)) return false;
    const char* ext[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
    XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO}; strcpy_s(ici.applicationInfo.applicationName, "BioShock Remastered VR " MOD_VERSION); ici.applicationInfo.applicationVersion = 1;
    strcpy_s(ici.applicationInfo.engineName, "Unreal 2.5"); ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0); ici.enabledExtensionCount = 1; ici.enabledExtensionNames = ext;
    XrResult r = create(&ici, &g_inst);
    if (XR_FAILED(r)) Log("XR first try gave %d", (int)r);
    bool steam = false, bare = false;
    for (int again = 0; again < 2; again++) {   // either cure may uncover the other fault
        if (r == XR_ERROR_RUNTIME_UNAVAILABLE && !steam) { steam = true; if (RuntimeUseSteamVr()) { r = create(&ici, &g_inst); Log("XR try with SteamVR's runtime gave %d", (int)r); } }
        if ((r == XR_ERROR_FILE_ACCESS_ERROR || r == XR_ERROR_API_LAYER_NOT_PRESENT) && !bare) { bare = true; if (RuntimeWithoutLayers()) { r = create(&ici, &g_inst); Log("XR try with the add-ons off, for this game only, gave %d", (int)r); } }
    }
    CHECK(r);
    PFN_xrGetInstanceProperties props; XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
    if (Fn("xrGetInstanceProperties", props) && XR_SUCCEEDED(props(g_inst, &ip))) { strcpy_s(g_runtime, ip.runtimeName); g_onVd = strstr(g_runtime, "VirtualDesktop") || strstr(g_runtime, "Virtual Desktop") || strstr(g_runtime, "VDXR"); } Log("XR runtime %s %u.%u.%u", ip.runtimeName, XR_VERSION_MAJOR(ip.runtimeVersion), XR_VERSION_MINOR(ip.runtimeVersion), XR_VERSION_PATCH(ip.runtimeVersion));
    PFN_xrGetSystem getSystem; if (!Fn("xrGetSystem", getSystem)) return false;
    XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO}; sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    r = getSystem(g_inst, &sgi, &g_sys);
    for (int i = 0; i < 40 && r == XR_ERROR_FORM_FACTOR_UNAVAILABLE; i++) { if (!i) Log("XR the headset is not there yet, waiting up to 20 s"); Sleep(500); r = getSystem(g_inst, &sgi, &g_sys); }
    CHECK(r);
    PFN_xrGetSystemProperties sysProps; XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
    if (Fn("xrGetSystemProperties", sysProps) && XR_SUCCEEDED(sysProps(g_inst, g_sys, &sp))) { strcpy_s(g_headset, sp.systemName); Log("XR headset %s", sp.systemName);
        uint32_t id = 2166136261u; for (const char* s : {g_runtime, g_headset}) for (; *s; s++) id = (id ^ (uint8_t)*s) * 16777619u; id &= 0x7FFFFFFF;   // another headset: its rate is not the last one's
        if (g_set.knownFor != (int)id) { if (g_set.knownFor && g_set.knownHz) { Log("XR another headset than last time: its known rate of %d Hz is forgotten", g_set.knownHz.load()); g_set.knownHz = 0; } g_set.knownFor = (int)id; SettingsSave(); }
    }
    PFN_xrEnumerateViewConfigurationViews enumViews; XrViewConfigurationView v[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}}; uint32_t vc = 0;
    if (!Fn("xrEnumerateViewConfigurationViews", enumViews)) return false;
    CHECK(enumViews(g_inst, g_sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &vc, v));
    g_recW = v[0].recommendedImageRectWidth; g_recH = v[0].recommendedImageRectHeight;
    Log("XR headset recommends %dx%d per eye", g_recW, g_recH); SetEvent(g_sized);
    WaitForSingleObject(g_drawn, INFINITE);   // the game's window and picture come next
    if (GetEnvironmentVariableA("BIOSHOCKVR_LAB_LATE", nullptr, 0)) { Log("XR lab: failing here on purpose"); return false; }
    Log("XR render size: the game draws %dx%d per eye, asked %d%% of %dx%d, that is %.1f%% of the asked pixels", g_w, g_h, g_set.resolution.load(), g_recW, g_recH, 100.0 * g_w * g_h / (g_recW * (g_set.resolution / 100.0) * g_recH * (g_set.resolution / 100.0)));
    PFN_xrGetD3D11GraphicsRequirementsKHR reqf; if (!Fn("xrGetD3D11GraphicsRequirementsKHR", reqf)) return false;
    XrGraphicsRequirementsD3D11KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR}; CHECK(reqf(g_inst, g_sys, &req));
    if (!MakeDevice(req.adapterLuid) || !MakePass()) return false;
    PFN_xrCreateSession cs; if (!Fn("xrCreateSession", cs)) return false;
    XrGraphicsBindingD3D11KHR bind{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR}; bind.device = g_dev; XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO}; sci.next = &bind; sci.systemId = g_sys; CHECK(cs(g_inst, &sci, &g_sess));
    if (!Fn("xrCreateReferenceSpace", p_createSpace)) return false;
    XrReferenceSpaceCreateInfo rsc{XR_TYPE_REFERENCE_SPACE_CREATE_INFO}; rsc.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL; rsc.poseInReferenceSpace.orientation.w = 1; CHECK(p_createSpace(g_sess, &rsc, &g_space));
    rsc.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW; CHECK(p_createSpace(g_sess, &rsc, &g_viewSpace));
    PFN_xrEnumerateSwapchainFormats ef; if (!Fn("xrEnumerateSwapchainFormats", ef)) return false;
    uint32_t n = 0; CHECK(ef(g_sess, 0, &n, nullptr)); std::vector<int64_t> fm(n); CHECK(ef(g_sess, n, &n, fm.data()));
    for (auto f : fm) if (f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) g_format = f;
    if (!g_format) for (auto f : fm) if (f == DXGI_FORMAT_R8G8B8A8_UNORM) g_format = f;
    if (!g_format) { Log("XR no RGBA8 swapchain format"); return false; }
    if (!Fn("xrCreateSwapchain", p_createSwap) || !Fn("xrEnumerateSwapchainImages", p_images) || !Fn("xrPollEvent", p_poll) || !Fn("xrBeginSession", p_beginSession) || !Fn("xrEndSession", p_endSession) || !Fn("xrWaitFrame", p_wait) ||
        !Fn("xrBeginFrame", p_begin) || !Fn("xrEndFrame", p_end) || !Fn("xrLocateViews", p_locate) || !Fn("xrAcquireSwapchainImage", p_acquire) || !Fn("xrWaitSwapchainImage", p_waitImage) || !Fn("xrReleaseSwapchainImage", p_release) ||
        !Fn("xrDestroySession", p_destroySession) || !Fn("xrDestroyInstance", p_destroyInstance)) return false;
    g_eyeSwap[0].name = "the left eye"; g_eyeSwap[1].name = "the right eye"; g_panelSwap.name = "the HUD panel"; g_menuSwap.name = "the mod menu";
    if (!MakeSwap(g_eyeSwap[0], g_w, g_h) || !MakeSwap(g_eyeSwap[1], g_w, g_h) || !MakeSwap(g_panelSwap, kHudW, kHudH) || !MakeSwap(g_menuSwap, kMenuW, kMenuH)) return false;
    if (!MakeSlots()) return false;
    g_ready = true;
    return true;
}

// ------------------------------------------------------------------------------------------------ maths and drawing
struct V3 { float x, y, z; };
static V3 Rot(const float q[4], V3 v) {
    V3 t{2 * (q[1] * v.z - q[2] * v.y), 2 * (q[2] * v.x - q[0] * v.z), 2 * (q[0] * v.y - q[1] * v.x)};
    return {v.x + q[3] * t.x + (q[1] * t.z - q[2] * t.y), v.y + q[3] * t.y + (q[2] * t.x - q[0] * t.z), v.z + q[3] * t.z + (q[0] * t.y - q[1] * t.x)};
}
static void Mul(const float a[4], const float b[4], float o[4]) {
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1]; o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3]; o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}
static V3 Add(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
struct Anchor { V3 at{0, 0, 0}; float q[4] = {0, 0, 0, 1}; };                   // a place to stand and a level heading
struct Pose { V3 at{0, 0, 0}; float q[4] = {0, 0, 0, 1}; };
static Anchor g_home, g_menuHome; static bool g_placed = false;                  // the recenter point; where the open mod menu was placed
static float YawOf(const float q[4]) { V3 f = Rot(q, {0, 0, -1}); return atan2f(-f.x, -f.z); }
static void Heading(Anchor& a, float yaw) { a.q[0] = a.q[2] = 0; a.q[1] = sinf(yaw / 2); a.q[3] = cosf(yaw / 2); }

// A panel seen from the anchor at an angle and a distance, facing the anchor.
static Pose Panel(const Anchor& a, float right, float up, float dist) {
    float y = -right / 57.29578f / 2, p = up / 57.29578f / 2; float qy[4] = {0, sinf(y), 0, cosf(y)}, qp[4] = {sinf(p), 0, 0, cosf(p)}, l[4];
    Mul(qy, qp, l); V3 d = Rot(a.q, Rot(l, {0, 0, -dist})); Pose o; o.at = Add(a.at, d); Mul(a.q, l, o.q); return o;
}
static float PanelWidth(int percent, float dist) { return 2 * dist * 0.4663077f * percent / 100; }   // 100 % = 50 degrees
static Pose HeadOf(const Views& v) {   // between the eyes
    const float *a = v.eye[0].room, *b = v.eye[1].room; Pose o; o.at = {(a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2};
    float dot = a[3] * b[3] + a[4] * b[4] + a[5] * b[5] + a[6] * b[6], n = 0; for (int i = 0; i < 4; i++) { o.q[i] = a[3 + i] + (dot < 0 ? -b[3 + i] : b[3 + i]); n += o.q[i] * o.q[i]; }
    n = sqrtf(n); if (n > 0) for (float& x : o.q) x /= n;
    return o;
}
static void Corners(const Pose& p, float w, float h, const EyeView& ev, float out[16]) {
    const float* room = ev.room; float inv[4] = {-room[3], -room[4], -room[5], room[6]};
    float l = tanf(ev.fov[0]), r = tanf(ev.fov[1]), u = tanf(ev.fov[2]), d = tanf(ev.fov[3]);
    const V3 c[4] = {{-w / 2, h / 2, 0}, {w / 2, h / 2, 0}, {-w / 2, -h / 2, 0}, {w / 2, -h / 2, 0}};
    for (int i = 0; i < 4; i++) {
        V3 k = Add(p.at, Rot(p.q, c[i])); V3 v = Rot(inv, {k.x - room[0], k.y - room[1], k.z - room[2]});
        out[i * 4] = (2 * v.x + (l + r) * v.z) / (r - l); out[i * 4 + 1] = (2 * v.y + (u + d) * v.z) / (u - d); out[i * 4 + 2] = -v.z * 0.5f; out[i * 4 + 3] = -v.z;
    }
}
static const float kFull[16] = {-1, 1, 0, 1, 1, 1, 0, 1, -1, -1, 0, 1, 1, -1, 0, 1}, kAll[4] = {0, 0, 1, 1}, kNoHole[4] = {-1, -1, 0, 0};
static void Rect(ID3D11ShaderResourceView* srv, const float c[16], const float part[4] = kAll, const float hole[4] = kNoHole) {
    PassData d; memcpy(d.corner, c, 64); memcpy(d.part, part, 16); memcpy(d.hole, hole, 16);
    g_ctx->UpdateSubresource(g_cb, 0, nullptr, &d, 0, 0); g_ctx->PSSetShaderResources(0, 1, &srv); g_ctx->Draw(4, 0);
    ID3D11ShaderResourceView* no = nullptr; g_ctx->PSSetShaderResources(0, 1, &no);
}
static void Begin(ID3D11RenderTargetView* rtv, int w, int h, float alpha) {
    float c[4] = {0, 0, 0, alpha}; g_ctx->ClearRenderTargetView(rtv, c);
    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1}; g_ctx->RSSetViewports(1, &vp); g_ctx->RSSetState(g_noCull); g_ctx->IASetInputLayout(nullptr); g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_ctx->OMSetRenderTargets(1, &rtv, nullptr); g_ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff); g_ctx->OMSetDepthStencilState(nullptr, 0);
    g_ctx->VSSetShader(g_vs, nullptr, 0); g_ctx->VSSetConstantBuffers(0, 1, &g_cb); g_ctx->PSSetConstantBuffers(0, 1, &g_cb); g_ctx->PSSetShader(g_ps, nullptr, 0); g_ctx->PSSetSamplers(0, 1, &g_linear);
}
static void Release(Swap& s) { XrResult r = p_release(s.h, nullptr); s.held = false; static int told = 0; if (XR_FAILED(r) && told++ < 10) Log("XR image for %s not released: %d", s.name, (int)r); }
static void End() { ID3D11RenderTargetView* none = nullptr; g_ctx->OMSetRenderTargets(1, &none, nullptr); }
static ID3D11RenderTargetView* Acquire(Swap& s) {
    // An image that isn't ready in time stays ours and is waited for again next frame. Letting go of it early, or asking
    // for another one, is an error, and the runtime may then give no image for the rest of the session.
    XrResult r = XR_SUCCESS; const char* what = "acquire";
    if (g_set.noPanel && &s == &g_panelSwap) { r = XR_TIMEOUT_EXPIRED; what = "lab switch"; }
    else {
        if (!s.held) { r = p_acquire(s.h, nullptr, &s.index); s.held = XR_SUCCEEDED(r); }
        if (s.held) { XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO}; wi.timeout = s.lost ? 5000000 : 100000000; r = p_waitImage(s.h, &wi); what = "wait"; }
    }
    static int told = 0;
    if (XR_FAILED(r) || r == XR_TIMEOUT_EXPIRED) { if (!s.lost) { s.lost = NowMs(); if (told++ < 40) Log("XR no image for %s: %s gave %d", s.name, what, (int)r); } return nullptr; }
    if (s.lost) { if (told < 40) Log("XR images for %s are back after %.0f ms", s.name, NowMs() - s.lost); s.lost = 0; }
    uint32_t i = s.index;
    if (!s.rtv[i]) { D3D11_RENDER_TARGET_VIEW_DESC rv{}; rv.Format = (DXGI_FORMAT)g_format; rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D; g_dev->CreateRenderTargetView(s.img[i].texture, &rv, &s.rtv[i]); }
    return s.rtv[i];
}

// The HUD page as the player sees it: a flat picture (main menu, video, loading screen) under it when there is one, the
// crosshair cut out when it stands in the world.
static const float kCut[4] = {0.5f, 0.5f, kCrossCut * kHudH / kHudW, kCrossCut};
static void DrawPanel(ID3D11RenderTargetView* rtv, const Slot& s) {
    Begin(rtv, kHudW, kHudH, s.info.flat ? 1.f : 0.f);
    if (s.info.flat) {
        float a = (float)g_w / g_h * 9 / 16, part[4] = {0, 0.5f - a / 2, 1, 0.5f + a / 2}; if (a > 1) { part[0] = 0.5f - 0.5f / a; part[2] = 0.5f + 0.5f / a; part[1] = 0; part[3] = 1; }
        // The game's films, warning pages and loading pages carry no alpha, so on the panel they were see-through, black on black (the author's
        // Pimax, build 14). Only their colours are drawn: the panel stays solid.
        if (g_set.solidFlat) g_ctx->OMSetBlendState(g_colours, nullptr, 0xffffffff);
        Rect(s.srv[0], kFull, s.info.stretch ? kAll : part);
    }
    if (s.hud) { g_ctx->OMSetBlendState(g_over, nullptr, 0xffffffff); Rect(s.srv[2], kFull, kAll, s.info.cross ? kCut : kNoHole); }
    End();
}
static bool Steady();
// Lab only: panelalpha N logs the panel's own alpha for the next N seconds.
static std::atomic<int> g_alphaLog{0}; void XrPanelAlpha(int n) { g_alphaLog = n; }
static void AlphaLog(ID3D11RenderTargetView* rtv, bool flat) {
    static double at = 0; if (g_alphaLog <= 0 || NowMs() - at < 1000) return;
    at = NowMs(); g_alphaLog--; ID3D11Resource* r = nullptr; rtv->GetResource(&r); ID3D11Texture2D *t = nullptr, *c = nullptr; r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t); D3D11_TEXTURE2D_DESC d; t->GetDesc(&d);
    d.MipLevels = d.ArraySize = 1; d.Usage = D3D11_USAGE_STAGING; d.BindFlags = d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_dev->CreateTexture2D(&d, nullptr, &c))) { g_ctx->CopyResource(c, t); if (SUCCEEDED(g_ctx->Map(c, 0, D3D11_MAP_READ, 0, &m))) {
        unsigned lit = 0, seen = 0, lo = 255, hi = 0; for (unsigned y = 0; y < d.Height; y += 8) for (unsigned x = 0; x < d.Width; x += 8) { auto* p = (const uint8_t*)m.pData + y * m.RowPitch + x * 4; unsigned a = p[3]; if (p[0] > 24 || p[1] > 24 || p[2] > 24) { lit++; if (a > 200) seen++; } if (a < lo) lo = a; if (a > hi) hi = a; }
        g_ctx->Unmap(c, 0); Log("PANEL %s alpha %u to %u, %u of %u lit points solid", flat ? "flat picture" : "HUD", lo, hi, seen, lit); } c->Release(); }
    t->Release(); r->Release();
}
// Looks once a second at the corner with the health bar and logs when it empties or fills, so a HUD that goes missing
// can be explained afterwards: "EMPTY" here means the game itself didn't draw it.
static void HudWatch(const Slot& s) {
    static ID3D11Texture2D* copy; static bool waiting = false, menuAt = false; static double at = 0; static int was = -1, menu = -1;
    if (NowMs() - at < 1000) return;
    at = NowMs();
    if (!copy) {
        D3D11_TEXTURE2D_DESC d{}; s.xr[2]->GetDesc(&d); d.Width = 440; d.Height = 200; d.MipLevels = d.ArraySize = 1; d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &copy))) { copy = nullptr; at = 1e18; return; }
    }
    if (waiting) {
        D3D11_MAPPED_SUBRESOURCE m; if (FAILED(g_ctx->Map(copy, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) return;
        int lit = 0; for (int y = 0; y < 200; y += 4) { auto* p = (const uint8_t*)m.pData + y * m.RowPitch; for (int x = 0; x < 440; x += 4) if (p[x * 4] > 24 || p[x * 4 + 1] > 24 || p[x * 4 + 2] > 24) lit++; }
        g_ctx->Unmap(copy, 0); waiting = false; int now = lit > 60; static int told = 0;
        if (now != was || (int)menuAt != menu) { was = now; menu = menuAt; if (told++ < 400) Log("HUD health corner %s (%d of 5500), game menu %s, shown %s", now ? "drawn" : "EMPTY", lit, menu ? "open" : "closed", Steady() ? "in the eyes" : g_panelSwap.lost ? "in the eyes, no panel image" : "on the panel"); }
    }
    if (!s.hud || s.info.flat || (s.info.parts & 1) || PartHidden(0)) return;
    D3D11_BOX b{240, 40, 0, 680, 240, 1}; g_ctx->CopySubresourceRegion(copy, 0, 0, 0, 0, s.xr[2], 0, &b); waiting = true; menuAt = s.info.menu;
}
struct Overlay { ID3D11ShaderResourceView* srv; Pose at; float w, h; float part[4]; };
static bool DrawEye(int e, const Views& use, const Overlay* over, int n, XrCompositionLayerProjectionView& out) {
    Swap& s = g_eyeSwap[e]; const EyeView& ev = use.eye[e]; ID3D11RenderTargetView* rtv = Acquire(s); if (!rtv) return false;
    Begin(rtv, g_w, g_h, 1); float c[16]; const FrameInfo& fi = g_shown->info;
    if (!fi.flat) { bool sharp = g_set.edges == 2 && g_sharp; if (sharp) g_ctx->PSSetShader(g_sharp, nullptr, 0); Rect(g_shown->srv[e], kFull); if (sharp) g_ctx->PSSetShader(g_ps, nullptr, 0); }
    g_ctx->OMSetBlendState(g_over, nullptr, 0xffffffff);
    if (!fi.flat && fi.cross && g_shown->hud) {   // the game's own crosshair, moved to where the shot lands, always the same size to the eye
        Pose p = HeadOf(use); V3 at = Add(g_home.at, Rot(g_home.q, {fi.crossAt[0], fi.crossAt[1], fi.crossAt[2]})), d{at.x - p.at.x, at.y - p.at.y, at.z - p.at.z};
        float size = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z) * 0.0594f; p.at = at;   // 3.4 degrees for the whole cut
        const float part[4] = {kCut[0] - kCut[2], kCut[1] - kCut[3], kCut[0] + kCut[2], kCut[1] + kCut[3]};
        Corners(p, size, size, ev, c); Rect(g_shown->srv[2], c, part);
    }
    for (int i = 0; i < n; i++) { Corners(over[i].at, over[i].w, over[i].h, ev, c); Rect(over[i].srv, c, over[i].part); }
    End(); Release(s);
    out = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}; out.pose.position = {ev.room[0], ev.room[1], ev.room[2]}; out.pose.orientation = {ev.room[3], ev.room[4], ev.room[5], ev.room[6]};
    out.fov = {ev.fov[0], ev.fov[1], ev.fov[2], ev.fov[3]}; out.subImage.swapchain = s.h; out.subImage.imageRect.extent = {g_w, g_h};
    return true;
}
// No timestamp queries on this device: with them (build 13, lab only) the graphics driver hung the game in about one level change of five.
static XrCompositionLayerQuad Quad(const Swap& s, XrSpace space, const Pose& p, float w, float h) {
    XrCompositionLayerQuad q{XR_TYPE_COMPOSITION_LAYER_QUAD}; q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT; q.space = space; q.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    q.subImage.swapchain = s.h; q.subImage.imageRect.extent = {s.w, s.h_}; q.pose.position = {p.at.x, p.at.y, p.at.z}; q.pose.orientation = {p.q[0], p.q[1], p.q[2], p.q[3]}; q.size = {w, h};
    return q;
}
// Virtual Desktop shears quads, so it gets the panels drawn into the eyes. Every other runtime gets quads.
static bool Steady() { int p = g_set.picture; return p == 1 || (p == 0 && g_onVd); }

// The mod menu's place in the room. Set when it opens, by its own placement rows and by a recenter, by nothing else.
static MenuSnapshot g_menu; static bool g_menuShown = false; static Pose g_menuAt; static int g_menuKey[4];
static void PlaceMenu(const char* why) {
    g_menuKey[0] = g_set.menuSize; g_menuKey[1] = g_set.menuX; g_menuKey[2] = g_set.menuY; g_menuKey[3] = g_set.menuDist;
    g_menuAt = Panel(g_menuHome, (float)g_menuKey[1], (float)g_menuKey[2], g_menuKey[3] / 100.f);
    Log("MENU placed: %s, at %.2f %.2f %.2f heading %.0f", why, g_menuAt.at.x, g_menuAt.at.y, g_menuAt.at.z, YawOf(g_menuHome.q) * 57.29578f);
}
static void MenuTick(const Views& now) {
    MenuGet(&g_menu);
    if (!g_menu.open) { g_menuShown = false; return; }
    if (!g_menuShown) {
        g_menuShown = true; g_menuHome = g_home; Pose h = HeadOf(now); float away = YawOf(h.q) - YawOf(g_home.q); away = atan2f(sinf(away), cosf(away));
        if (fabsf(away) > 0.7f) { g_menuHome.at = h.at; Heading(g_menuHome, YawOf(h.q)); }   // opened while facing well away: here, not behind you
        PlaceMenu("open");
    } else if (g_menuKey[0] != g_set.menuSize || g_menuKey[1] != g_set.menuX || g_menuKey[2] != g_set.menuY || g_menuKey[3] != g_set.menuDist) PlaceMenu("placement");
}

// The headset's full rate. A runtime that smooths reports half the rate, or 2/3 or 1/3; following that would halve the
// game for good, so the highest rate seen is kept unless a different one stays for 20 seconds.
static std::atomic<double> g_beat{0};   // when the headset last asked for a frame and the new head position was ready
double XrBeat() { return g_beat; }
static std::atomic<bool> g_behind{false};   // the headset's next frame had already begun when we asked for it: our pictures arrive too late
bool XrLate() { return g_behind; }
static double RealPeriod(double per) {
    static double odd = 0, since = 0; int hz = (int)lround(1 / per), known = g_set.knownHz;
    if (hz < 30 || hz > 250) return known ? 1.0 / known : 0;
    if (hz >= known - 1) { since = 0; if (hz > known + 1) { Log("XR refresh rate %d Hz (was %d)", hz, known); g_set.knownHz = hz; SettingsSave(); } return per; }
    double part = (double)hz / known; bool smooth = fabs(part - 0.5) < 0.02 || fabs(part - 2 / 3.0) < 0.02 || fabs(part - 1 / 3.0) < 0.02;
    if (fabs(per - odd) > 0.0005) { odd = per; since = NowMs(); Log("XR the runtime now reports %d Hz, known rate %d: %s", hz, known, smooth ? "smoothing, the game keeps the full rate" : "followed if it stays for 20 s"); }
    if (!smooth && since && NowMs() - since > 20000) { Log("XR refresh rate is now %d Hz", hz); g_set.knownHz = hz; SettingsSave(); since = 0; return per; }
    return 1.0 / known;
}
static bool TakeNewest() {
    Slot* best = nullptr;
    for (auto& s : g_slots) if (s.seq && !s.held && (!g_shown || s.seq > g_shown->seq) && (!best || s.seq > best->seq)) best = &s;
    for (auto& s : g_slots) if (&s != best && &s != g_shown && s.seq && !s.held && TakeAll(s.xm, 1)) { s.seq = 0; GiveAll(s.xm, 0); }
    if (!best || !TakeAll(best->xm, 1)) return false;
    best->held = true;
    if (g_shown) { GiveAll(g_shown->xm, 0); g_shown->held = false; }
    g_shown = best;
    return true;
}

// ------------------------------------------------------------------------------------------------ game side
void XrSubmit(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* const tex[4], const Views& used, const FrameInfo& info) {
    if (!g_ready || g_quit) return;
    static std::mutex one; std::lock_guard<std::mutex> only(one);   // the game's thread and its loading screen thread
    static ID3D11Device* opened = nullptr; static bool bad = false;
    if (bad) return;
    D3D11_TEXTURE2D_DESC d; tex[0]->GetDesc(&d);
    if ((int)d.Width != g_w || (int)d.Height != g_h) { static bool said = false; if (!said) Log("XR the game's picture changed size to %ux%u, the headset keeps %dx%d", d.Width, d.Height, g_w, g_h); said = true; return; }
    if (opened != dev) {
        for (auto& s : g_slots) for (int e = 0; e < kTex; e++) {
            if (FAILED(dev->OpenSharedResource(s.share[e], __uuidof(ID3D11Texture2D), (void**)&s.game[e]))) { Log("XR the game's device could not open the ring"); bad = true; return; }
            s.game[e]->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&s.gm[e]);
        }
        opened = dev; Log("XR ring opened on the game's device");
    }
    double t0 = NowMs();
    Slot* order[kSlots]; int n = 0; for (auto& s : g_slots) if (!s.held) order[n++] = &s;
    std::sort(order, order + n, [](Slot* a, Slot* b) { return a->seq < b->seq; });
    Slot* s = nullptr; for (int i = 0; i < n && !s; i++) if (TakeAll(order[i]->gm, 0)) s = order[i];
    if (!s) { std::lock_guard<std::mutex> lk(g_statMx); S.busy++; return; }
    for (int e = 0; e < 2; e++) ctx->CopyResource(s->game[e], tex[e]);
    if (tex[2]) ctx->CopyResource(s->game[2], tex[2]);
    if (tex[3]) ctx->CopyResource(s->game[3], tex[3]);
    s->views = used; s->info = info; s->hud = tex[2] != nullptr; s->tick = g_tick; s->seq = ++g_seq;
    GiveAll(s->gm, 1); ctx->Flush(); SetEvent(g_newPair);
    double ms = NowMs() - t0; std::lock_guard<std::mutex> lk(g_statMx); S.copied++; S.copyMax = std::max(S.copyMax, ms);
}

// ------------------------------------------------------------------------------------------------ XR thread
static DWORD WINAPI XrThread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    if (!StartXr()) { if (!g_problem[0]) strcpy_s(g_problem, "see the log"); RuntimeExplain(g_error, g_error == -1000, g_problemText, sizeof g_problemText); g_state = 3; g_done = true; SetEvent(g_sized); Log("XR VR DID NOT START (%s). The game runs flat.", g_problem); return 0; }
    Log("XR layer for the HUD and menus: %s (picture setting %d, runtime %s)", Steady() ? "drawn into the eyes (projection)" : "panel (quad)", g_set.picture.load(), g_runtime);
    bool running = false; XrSessionState st = XR_SESSION_STATE_UNKNOWN; double focusedAt = -1, start = NowMs();
    while (!g_quit) {
        XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
        while (p_poll(g_inst, &ev) == XR_SUCCESS) {
            if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                st = ((XrEventDataSessionStateChanged&)ev).state; Log("XR session state %d", (int)st);
                if (st == XR_SESSION_STATE_READY) { XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO}; bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO; running = XR_SUCCEEDED(p_beginSession(g_sess, &bi)); g_state = 2; }
                else if (st == XR_SESSION_STATE_STOPPING) { p_endSession(g_sess); running = false; g_period = 0; std::lock_guard<std::mutex> lk(g_viewsMx); g_views.valid = false; }
                else if (st == XR_SESSION_STATE_EXITING || st == XR_SESSION_STATE_LOSS_PENDING) { running = false; g_quit = true; }
                else if (st == XR_SESSION_STATE_FOCUSED && focusedAt < 0) focusedAt = NowMs();
            } else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) XrRecenter("headset");
            else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) g_quit = true;
            ev = {XR_TYPE_EVENT_DATA_BUFFER};
        }
        if (!running) { Sleep(10); continue; }
        if (g_labTurned.exchange(false)) {   // lab only: the room turns around the head, as if the head had turned
            XrReferenceSpaceCreateInfo rc{XR_TYPE_REFERENCE_SPACE_CREATE_INFO}; rc.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL; float a = -g_labYaw * 0.0087266f; rc.poseInReferenceSpace.orientation = {0, sinf(a), 0, cosf(a)};
            XrSpace sp; if (XR_SUCCEEDED(p_createSpace(g_sess, &rc, &sp))) g_space = sp;
        }
        double t0 = NowMs(); XrFrameState fs{XR_TYPE_FRAME_STATE};
        if (XR_FAILED(p_wait(g_sess, nullptr, &fs))) { Sleep(1); continue; }
        double t1 = NowMs();
        double per = fs.predictedDisplayPeriod / 1e9; if (per > 0) g_period = RealPeriod(per);
        XrView v[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}}; XrViewState vs{XR_TYPE_VIEW_STATE}; XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO}; uint32_t vc = 0;
        li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO; li.displayTime = fs.predictedDisplayTime; li.space = g_space;
        bool ok = XR_SUCCEEDED(p_locate(g_sess, &li, &vs, 2, &vc, v)) && (vs.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) && (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT);
        if (ok && g_wantRecenter && ((st == XR_SESSION_STATE_FOCUSED && NowMs() - focusedAt > 500) || NowMs() - start > 20000)) {
            g_wantRecenter = false; g_placed = true;
            Views at; for (int e = 0; e < 2; e++) { auto& p = v[e].pose; float room[7] = {p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w}; memcpy(at.eye[e].room, room, sizeof room); }
            Pose h = HeadOf(at); g_home.at = h.at; Heading(g_home, YawOf(h.q)); g_menuHome = g_home; if (g_menuShown) PlaceMenu("recenter");
            { std::lock_guard<std::mutex> lk(g_whyMx); Log("XR recentred (%s) at %.3f %.3f %.3f facing %.1f deg", g_why, h.at.x, h.at.y, h.at.z, YawOf(h.q) * 57.29578f); }
        }
        Views now; now.valid = ok && g_placed; now.period = per; now.displayTime = fs.predictedDisplayTime;
        float inv[4] = {-g_home.q[0], -g_home.q[1], -g_home.q[2], g_home.q[3]};
        for (int e = 0; e < 2; e++) {
            auto& p = v[e].pose; EyeView& o = now.eye[e]; float room[7] = {p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w}; memcpy(o.room, room, sizeof room);
            V3 l = Rot(inv, {room[0] - g_home.at.x, room[1] - g_home.at.y, room[2] - g_home.at.z}); o.pos[0] = l.x; o.pos[1] = l.y; o.pos[2] = l.z; Mul(inv, room + 3, o.rot);
            o.fov[0] = v[e].fov.angleLeft; o.fov[1] = v[e].fov.angleRight; o.fov[2] = v[e].fov.angleUp; o.fov[3] = v[e].fov.angleDown;
        }
        static bool said = false;
        if (now.valid && !said) { said = true; for (int e = 0; e < 2; e++) Log("XR eye %d at %.4f %.4f %.4f lens %.2f %.2f %.2f %.2f deg", e, now.eye[e].pos[0], now.eye[e].pos[1], now.eye[e].pos[2], now.eye[e].fov[0] * 57.29578f, now.eye[e].fov[1] * 57.29578f, now.eye[e].fov[2] * 57.29578f, now.eye[e].fov[3] * 57.29578f); }
        { std::lock_guard<std::mutex> lk(g_viewsMx); g_views = now; }
        g_behind = t1 - t0 < 0.1; if (!g_behind) g_beat = NowMs();   // only a wait that really waited tells when the headset's frame begins
        // Wait here, on this thread, for a new pair. Only after a quarter second without one (loading) is the last shown again.
        bool fresh = TakeNewest();
        while (!fresh && NowMs() - t1 < 250 && !g_quit) { WaitForSingleObject(g_newPair, 20); fresh = TakeNewest(); }
        double tb = NowMs(); p_begin(g_sess, nullptr); double tc = NowMs(); static double shown0 = 0;
        XrFrameEndInfo fe{XR_TYPE_FRAME_END_INFO}; fe.displayTime = fs.predictedDisplayTime; fe.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION}; XrCompositionLayerProjectionView pv[2]; XrCompositionLayerQuad quad[2 + kParts]; const XrCompositionLayerBaseHeader* layers[3 + kParts];
        if (fs.shouldRender && now.valid && g_shown) {
            const FrameInfo& fi = g_shown->info; const Views& use = (fi.flat || !g_shown->views.valid) ? now : g_shown->views;
            MenuTick(now);
            Overlay over[2 + kParts]; int n = 0, nq = 0; bool steady = Steady(), head = g_set.hudMode && !fi.flat && !fi.menu;
            static int shown = -1; if (shown != (int)steady) { if (shown >= 0) Log("XR layer changed: %s", steady ? "drawn into the eyes (projection)" : "panel (quad)"); shown = steady; }
            float hd = g_set.hudDist / 100.f, hw = PanelWidth(g_set.hudSize, hd), hh = hw * kHudH / kHudW, mw = PanelWidth(g_menuKey[0] * 45 / 50, g_menuKey[3] / 100.f), mh = mw * kMenuH / kMenuW;
            if (fi.flat || g_shown->hud) {
                Anchor me; if (head && steady) { Pose h = HeadOf(use); me.at = h.at; memcpy(me.q, h.q, sizeof me.q); } else if (!head) me = g_home;   // quad: the runtime holds it to the head
                Pose p = Panel(me, (float)g_set.hudX, (float)g_set.hudY, hd);
                if (steady) { DrawPanel(g_panelRtv, *g_shown); over[n++] = {g_panelSrv, p, hw, hh, {0, 0, 1, 1}}; }
                else if (auto* rtv = Acquire(g_panelSwap)) { DrawPanel(rtv, *g_shown); AlphaLog(rtv, fi.flat); Release(g_panelSwap); quad[nq++] = Quad(g_panelSwap, head ? g_viewSpace : g_space, p, hw, hh); }
                else {   // no panel this frame: draw it into the eyes, so the HUD is never missing
                    if (head) { Pose h = HeadOf(use); me.at = h.at; memcpy(me.q, h.q, sizeof me.q); p = Panel(me, (float)g_set.hudX, (float)g_set.hudY, hd); }
                    DrawPanel(g_panelRtv, *g_shown); over[n++] = {g_panelSrv, p, hw, hh, {0, 0, 1, 1}};
                }
                HudWatch(*g_shown);
                if (g_shown->hud && fi.parts) {   // the parts with a panel of their own: at their place on the HUD page plus what the menu says
                    if (!steady && !g_partSwap.h) { static bool tried = false; if (!tried) { tried = true; g_partSwap.name = "the HUD parts"; if (!MakeSwap(g_partSwap, kPartsW, kPartsH)) g_partSwap.h = XR_NULL_HANDLE; } }
                    ID3D11RenderTargetView* rtv = steady || !g_partSwap.h ? nullptr : Acquire(g_partSwap);
                    if (rtv) { Begin(rtv, kPartsW, kPartsH, 0); Rect(g_shown->srv[3], kFull); End(); Release(g_partSwap); }
                    Anchor from = g_home; if (head && !rtv) { Pose h = HeadOf(use); from.at = h.at; memcpy(from.q, h.q, sizeof from.q); } else if (head) from = Anchor();
                    for (int i = 0; i < kParts; i++) if (fi.parts >> i & 1) {
                        const HudCell& k = kCells[i]; auto& t = g_set.part[i]; float away = t.dist / 100.f, big = t.size / 100.f;
                        Pose q = Panel(from, (float)(g_set.hudX + t.x), (float)(g_set.hudY + t.y), hd * away);
                        q.at = Add(q.at, Rot(q.q, {((k.x + k.w / 2.f) / kHudW - 0.5f) * hw * away, (0.5f - (k.y + k.h / 2.f) / kHudH) * hh * away, 0}));
                        float w = hw * k.w / kHudW * away * big, h = hh * k.h / kHudH * away * big;
                        if (rtv) { auto& l = quad[nq++] = Quad(g_partSwap, head ? g_viewSpace : g_space, q, w, h); l.subImage.imageRect = {{k.ax, k.ay}, {k.w, k.h}}; }
                        else over[n++] = {g_shown->srv[3], q, w, h, {(float)k.ax / kPartsW, (float)k.ay / kPartsH, (float)(k.ax + k.w) / kPartsW, (float)(k.ay + k.h) / kPartsH}};
                    }
                }
            }
            if (g_menuShown) if (auto* srv = MenuDraw(g_dev, g_ctx, g_format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, g_menu)) {
                if (steady) over[n++] = {srv, g_menuAt, mw, mh, {0, 0, 1, 1}};
                else if (auto* rtv = Acquire(g_menuSwap)) { Begin(rtv, kMenuW, kMenuH, 0); Rect(srv, kFull); End(); Release(g_menuSwap); quad[nq++] = Quad(g_menuSwap, g_space, g_menuAt, mw, mh); }
                else over[n++] = {srv, g_menuAt, mw, mh, {0, 0, 1, 1}};
            }
            if (DrawEye(0, use, over, n, pv[0]) && DrawEye(1, use, over, n, pv[1])) { proj.space = g_space; proj.viewCount = 2; proj.views = pv; layers[fe.layerCount++] = (XrCompositionLayerBaseHeader*)&proj; }
            for (int i = 0; i < nq; i++) layers[fe.layerCount++] = (XrCompositionLayerBaseHeader*)&quad[i];
            fe.layers = layers;
        }
        double t2 = NowMs(); XrResult er = p_end(g_sess, &fe); double t3 = NowMs();
        static int errs = 0; if (XR_FAILED(er) && errs++ < 5) Log("XR xrEndFrame failed %d", (int)er);
        std::lock_guard<std::mutex> lk(g_statMx); S.frames++; if (fe.layerCount && fresh) S.submitted++; if (!fresh) S.repeated++;
        if (g_behind) S.late++;
        S.waitMax = std::max(S.waitMax, t1 - t0); S.waitSum += t1 - t0; S.pairSum += tb - t1; S.beginSum += tc - tb; S.endSum += t3 - t2; S.shown += shown0 ? (fs.predictedDisplayTime / 1e6 - shown0) / (g_period * 1000) : 0; shown0 = fs.predictedDisplayTime / 1e6; S.endMax = std::max(S.endMax, t3 - t2);
    }
    if (running) p_endSession(g_sess);
    p_destroySession(g_sess); p_destroyInstance(g_inst);
    g_state = 4; g_done = true; Log("XR thread ended");
    return 0;
}

void XrStart() {
    int zero = 0; if (!g_state.compare_exchange_strong(zero, 1)) return;
    g_newPair = CreateEventW(nullptr, FALSE, FALSE, nullptr); g_sized = CreateEventW(nullptr, TRUE, FALSE, nullptr); g_drawn = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CloseHandle(CreateThread(nullptr, 0, XrThread, nullptr, 0, nullptr));
}
bool XrWaitSize(int* w, int* h, int ms) {
    for (int i = 0; g_state == 0 && i < ms / 10; i++) Sleep(10);   // the mod's own thread starts VR a moment after the game's
    if (g_state == 0 || WaitForSingleObject(g_sized, ms) != WAIT_OBJECT_0 || !g_recW) return false;
    *w = g_recW; *h = g_recH; return true;
}
void XrGameSize(int w, int h) { if (g_drawn && WaitForSingleObject(g_drawn, 0) != WAIT_OBJECT_0) { g_w = w; g_h = h; SetEvent(g_drawn); } }
void XrStats(double s) {
    if (g_state != 2) return;
    std::lock_guard<std::mutex> lk(g_statMx);
    double f = S.frames ? 1.0 / S.frames : 0; Log("XR time per frame: headset wait %.2f, waiting for the game %.2f, begin %.2f, end %.2f ms; headset clock moved %.1f frames/s", S.waitSum * f, S.pairSum * f, S.beginSum * f, S.endSum * f, S.shown / s);
    Log("XR per s: headset frames %.1f (period %.3f ms) new pairs shown %.1f, shown again %.1f, late %.1f, game pairs copied %.1f, ring busy %u, longest wait %.1f end %.2f copy %.2f ms", S.frames / s, g_period * 1000, S.submitted / s, S.repeated / s, S.late / s, S.copied / s, S.busy, S.waitMax, S.endMax, S.copyMax);
    S = {};
}
