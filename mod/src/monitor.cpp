// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// The picture on the monitor: the middle 16:9 part of the left eye with the HUD over it, drawn over the game's whole back
// buffer. Windows then shrinks the back buffer into the 1920x1080 window, so the picture there has its right shape. The
// headset's pictures are copied before this and never touched.
#include "common.h"
#include <d3dcompiler.h>
#include <cstring>

static const char* kShader = R"(
Texture2D eye : register(t0); Texture2D hud : register(t1); Texture2D parts : register(t2); SamplerState smp : register(s0);
cbuffer C : register(b0) { float2 part; float2 withHud; float4 cell[6]; float4 from[6]; };
void vs(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0) { uv = float2((id << 1) & 2, id & 2); pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }
float4 ps(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float3 c = eye.Sample(smp, (uv - 0.5) * part + 0.5).rgb;
    if (withHud.x > 0) { float4 h = hud.Sample(smp, uv); c = h.rgb + c * (1 - saturate(h.a)); }
    [unroll] for (int i = 0; i < 6; i++) { float2 q = (uv - cell[i].xy) / max(cell[i].zw, 0.0001); if (from[i].z > 0 && all(q >= 0) && all(q <= 1)) { float4 k = parts.SampleLevel(smp, from[i].xy + q * from[i].zw, 0); c = k.rgb + c * (1 - saturate(k.a)); } }
    return float4(c, 1);
}
)";
static ID3D11Device* g_dev; static bool g_ok = false;
static ID3D11VertexShader* g_vs; static ID3D11PixelShader* g_ps; static ID3D11Buffer* g_cb; static ID3D11SamplerState* g_smp; static ID3D11RasterizerState* g_rs; static ID3D11BlendState* g_bs; static ID3D11DepthStencilState* g_ds;
static ID3D11Texture2D* g_srcTex[3]; static ID3D11ShaderResourceView* g_srv[3];
template <class T> static void Drop(T*& p) { if (p) { p->Release(); p = nullptr; } }

static bool Make(ID3D11Device* dev) {
    if (dev == g_dev) return g_ok;
    Drop(g_vs); Drop(g_ps); Drop(g_cb); Drop(g_smp); Drop(g_rs); Drop(g_bs); Drop(g_ds); Drop(g_srv[0]); Drop(g_srv[1]); Drop(g_srv[2]); g_srcTex[0] = g_srcTex[1] = g_srcTex[2] = nullptr;
    g_dev = dev; g_ok = false;
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll"); pD3DCompile compile = dc ? (pD3DCompile)GetProcAddress(dc, "D3DCompile") : nullptr;
    ID3DBlob *v = nullptr, *p = nullptr, *err = nullptr;
    if (!compile || FAILED(compile(kShader, strlen(kShader), "monitor", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &v, &err)) || FAILED(compile(kShader, strlen(kShader), "monitor", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &p, &err))) {
        Log("MONITOR shader error: the monitor shows the plain left eye"); return false; }
    dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &g_vs); dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &g_ps); v->Release(); p->Release();
    D3D11_BUFFER_DESC cb{}; cb.ByteWidth = (4 + kParts * 8) * 4; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER; dev->CreateBuffer(&cb, nullptr, &g_cb);
    D3D11_SAMPLER_DESC sd{}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX; dev->CreateSamplerState(&sd, &g_smp);
    D3D11_RASTERIZER_DESC rd{}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; dev->CreateRasterizerState(&rd, &g_rs);
    D3D11_BLEND_DESC bd{}; bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bd.RenderTarget[0].DestBlend = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD; bd.RenderTarget[0].RenderTargetWriteMask = 15; dev->CreateBlendState(&bd, &g_bs);
    D3D11_DEPTH_STENCIL_DESC dd{}; dd.DepthFunc = D3D11_COMPARISON_ALWAYS; dd.FrontFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS}; dd.BackFace = dd.FrontFace; dev->CreateDepthStencilState(&dd, &g_ds);
    g_ok = g_vs && g_ps && g_cb && g_smp && g_rs && g_bs && g_ds;
    Log("MONITOR picture %s", g_ok ? "ready" : "FAILED: the monitor shows the plain left eye");
    return g_ok;
}

// Everything these draws touch is put back afterwards: the game keeps its own idea of what is set.
struct Kept {
    ID3D11DeviceContext* c; ID3D11RenderTargetView* oRt[8] = {}; ID3D11DepthStencilView* oDv = nullptr; ID3D11BlendState* oBs = nullptr; float oF[4]; UINT oM; ID3D11DepthStencilState* oDs = nullptr; UINT oRef;
    ID3D11RasterizerState* oRs = nullptr; D3D11_VIEWPORT oV[16]; UINT nV = 16; D3D11_RECT oS[16]; UINT nS = 16; ID3D11InputLayout* oIl = nullptr; D3D11_PRIMITIVE_TOPOLOGY oT;
    ID3D11VertexShader* oVs = nullptr; ID3D11PixelShader* oPs = nullptr; ID3D11GeometryShader* oGs = nullptr; ID3D11HullShader* oHs = nullptr; ID3D11DomainShader* oDo = nullptr;
    ID3D11ShaderResourceView* oSr[3] = {}; ID3D11SamplerState* oSm = nullptr; ID3D11Buffer* oCb = nullptr;
    explicit Kept(ID3D11DeviceContext* x) : c(x) {
        c->OMGetRenderTargets(8, oRt, &oDv); c->OMGetBlendState(&oBs, oF, &oM); c->OMGetDepthStencilState(&oDs, &oRef); c->RSGetState(&oRs); c->RSGetViewports(&nV, oV); c->RSGetScissorRects(&nS, oS);
        c->IAGetInputLayout(&oIl); c->IAGetPrimitiveTopology(&oT); c->VSGetShader(&oVs, nullptr, nullptr); c->PSGetShader(&oPs, nullptr, nullptr); c->GSGetShader(&oGs, nullptr, nullptr); c->HSGetShader(&oHs, nullptr, nullptr); c->DSGetShader(&oDo, nullptr, nullptr);
        c->PSGetShaderResources(0, 3, oSr); c->PSGetSamplers(0, 1, &oSm); c->PSGetConstantBuffers(0, 1, &oCb);
    }
    ~Kept() {
        c->OMSetRenderTargets(8, oRt, oDv); c->OMSetBlendState(oBs, oF, oM); c->OMSetDepthStencilState(oDs, oRef); c->RSSetState(oRs); c->RSSetViewports(nV, oV); c->RSSetScissorRects(nS, oS);
        c->IASetInputLayout(oIl); c->IASetPrimitiveTopology(oT); c->VSSetShader(oVs, nullptr, 0); c->PSSetShader(oPs, nullptr, 0); c->GSSetShader(oGs, nullptr, 0); c->HSSetShader(oHs, nullptr, 0); c->DSSetShader(oDo, nullptr, 0);
        c->PSSetShaderResources(0, 3, oSr); c->PSSetSamplers(0, 1, &oSm); c->PSSetConstantBuffers(0, 1, &oCb);
        for (auto*& r : oRt) Drop(r);
        Drop(oDv); Drop(oBs); Drop(oDs); Drop(oRs); Drop(oIl); Drop(oVs); Drop(oPs); Drop(oGs); Drop(oHs); Drop(oDo); Drop(oSr[0]); Drop(oSr[1]); Drop(oSr[2]); Drop(oSm); Drop(oCb);
    }
};

bool MonitorDraw(ID3D11Device* dev, ID3D11DeviceContext* c, ID3D11Texture2D* bb, ID3D11Texture2D* eye, ID3D11Texture2D* hud, ID3D11Texture2D* parts, unsigned mask) {
    if (!Make(dev)) return false;
    ID3D11Texture2D* src[3] = {eye, hud, mask ? parts : nullptr};
    for (int i = 0; i < 3; i++) if (src[i] && src[i] != g_srcTex[i]) { Drop(g_srv[i]); g_srcTex[i] = src[i]; if (FAILED(dev->CreateShaderResourceView(src[i], nullptr, &g_srv[i]))) { g_srcTex[i] = nullptr; return false; } }
    ID3D11RenderTargetView* rtv = nullptr; if (FAILED(dev->CreateRenderTargetView(bb, nullptr, &rtv))) return false;
    Kept kept(c);

    D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d); float w = (float)d.Width, h = (float)d.Height, a = w / h, want = 16.f / 9;
    float cb[4 + kParts * 8] = {a <= want ? 1.f : want / a, a >= want ? 1.f : a / want, hud ? 1.f : 0.f, 0};
    for (int i = 0; i < kParts; i++) if (hud && parts && (mask >> i & 1)) {   // on the monitor each part stays where the game has it
        const HudCell& k = kCells[i]; float t[8] = {(float)k.x / kHudW, (float)k.y / kHudH, (float)k.w / kHudW, (float)k.h / kHudH, (float)k.ax / kPartsW, (float)k.ay / kPartsH, (float)k.w / kPartsW, (float)k.h / kPartsH};
        memcpy(cb + 4 + i * 4, t, 16); memcpy(cb + 4 + kParts * 4 + i * 4, t + 4, 16);
    }
    c->UpdateSubresource(g_cb, 0, nullptr, cb, 0, 0);
    ID3D11ShaderResourceView* none[3] = {}; c->PSSetShaderResources(0, 3, none);
    c->OMSetRenderTargets(1, &rtv, nullptr); c->OMSetBlendState(g_bs, nullptr, 0xffffffff); c->OMSetDepthStencilState(g_ds, 0); c->RSSetState(g_rs);
    D3D11_VIEWPORT v{0, 0, w, h, 0, 1}; c->RSSetViewports(1, &v); c->IASetInputLayout(nullptr); c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(g_vs, nullptr, 0); c->PSSetShader(g_ps, nullptr, 0); c->GSSetShader(nullptr, nullptr, 0); c->HSSetShader(nullptr, nullptr, 0); c->DSSetShader(nullptr, nullptr, 0);
    ID3D11ShaderResourceView* in[3] = {g_srv[0], hud ? g_srv[1] : nullptr, src[2] ? g_srv[2] : nullptr}; c->PSSetShaderResources(0, 3, in); c->PSSetSamplers(0, 1, &g_smp); c->PSSetConstantBuffers(0, 1, &g_cb);
    c->Draw(3, 0);

    c->PSSetShaderResources(0, 3, none);
    Drop(rtv);
    return true;
}

bool MonitorMessage(ID3D11Device* dev, ID3D11DeviceContext* c, ID3D11Texture2D* bb) {
    MenuSnapshot m; MenuGet(&m); if (!m.open || !m.problem || !Make(dev)) return false;
    ID3D11RenderTargetView* rtv = nullptr; if (FAILED(dev->CreateRenderTargetView(bb, nullptr, &rtv))) return false;
    Kept kept(c);
    ID3D11ShaderResourceView* page = MenuDraw(dev, c, false, m); if (!page) { Drop(rtv); return false; }
    D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d); float h = d.Height * 0.8f, w = h * kMenuW / kMenuH; if (w > d.Width * 0.9f) { w = d.Width * 0.9f; h = w * kMenuH / kMenuW; }
    if (XrSized()) { h = d.Height * 0.8f; w = h * kMenuW / kMenuH * d.Width / d.Height * 9 / 16; }   // the eye-shaped picture is squeezed into a 16:9 window
    float cb[4 + kParts * 8] = {1, 1, 0, 0}; c->UpdateSubresource(g_cb, 0, nullptr, cb, 0, 0);
    c->OMSetRenderTargets(1, &rtv, nullptr); c->OMSetBlendState(g_bs, nullptr, 0xffffffff); c->OMSetDepthStencilState(g_ds, 0); c->RSSetState(g_rs);
    D3D11_VIEWPORT v{(d.Width - w) / 2, (d.Height - h) / 2, w, h, 0, 1}; c->RSSetViewports(1, &v); c->IASetInputLayout(nullptr); c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(g_vs, nullptr, 0); c->PSSetShader(g_ps, nullptr, 0); c->GSSetShader(nullptr, nullptr, 0); c->HSSetShader(nullptr, nullptr, 0); c->DSSetShader(nullptr, nullptr, 0);
    c->PSSetShaderResources(0, 1, &page); c->PSSetSamplers(0, 1, &g_smp); c->PSSetConstantBuffers(0, 1, &g_cb); c->Draw(3, 0);
    Drop(rtv); return true;
}
