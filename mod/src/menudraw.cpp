// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// Draws the mod menu into a texture on the XR thread with Dear ImGui (ocornut/imgui, MIT). Colours follow the game's own
// menus: a near-black panel in a riveted brass frame, cream text, the chosen row in gold. The game's lettering lives in
// its Flash files and is not copied: the text is Jost (SIL OFL 1.1), carried inside the DLL.
#include "common.h"
#include "imgui.h"
#include "backends/imgui_impl_dx11.h"
#include <cfloat>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

static bool g_init = false, g_failed = false;
static ID3D11Texture2D* g_tex; static ID3D11RenderTargetView* g_rtv; static ID3D11ShaderResourceView* g_srv;
static ImFont *g_fTitle, *g_fText, *g_fSmall;

static bool Init(ID3D11Device* dev, ID3D11DeviceContext* ctx, bool srgb) {
    D3D11_TEXTURE2D_DESC d{}; d.Width = kMenuW; d.Height = kMenuH; d.MipLevels = d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &g_tex))) return false;
    D3D11_RENDER_TARGET_VIEW_DESC rv{}; rv.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D; dev->CreateRenderTargetView(g_tex, &rv, &g_rtv);
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1; dev->CreateShaderResourceView(g_tex, &sv, &g_srv);
    ImGui::CreateContext(); ImGuiIO& io = ImGui::GetIO(); io.IniFilename = io.LogFilename = nullptr; io.DisplaySize = ImVec2((float)kMenuW, (float)kMenuH);
    HMODULE self = nullptr; GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)&Init, &self);
    HRSRC res = FindResourceA(self, "JOST", (LPCSTR)RT_RCDATA); void* data = res ? LockResource(LoadResource(self, res)) : nullptr; int size = res ? (int)SizeofResource(self, res) : 0;
    auto font = [&](float px) -> ImFont* { ImFontConfig c; c.FontDataOwnedByAtlas = false; return data ? io.Fonts->AddFontFromMemoryTTF(data, size, px, &c) : nullptr; };
    g_fTitle = font(64); g_fText = font(42); g_fSmall = font(30);
    Log("MENU font %s", g_fTitle ? "Jost, from the DLL" : "missing, using the built-in one");
    if (!g_fTitle) g_fTitle = g_fText = g_fSmall = io.Fonts->AddFontDefault();
    return ImGui_ImplDX11_Init(dev, ctx) && g_rtv && g_srv;
}
static ImU32 Col(int r, int g, int b, float a = 1) { return IM_COL32(r, g, b, (int)(a * 255)); }
static float Wide(ImFont* f, const char* t) { return f->CalcTextSizeA(f->LegacySize, FLT_MAX, 0, t).x; }

// Lab only: menushot PATH saves the menu's own picture, for the README.
static std::mutex g_shotMx; static std::string g_shot;
void MenuShot(const char* path) { std::lock_guard<std::mutex> lk(g_shotMx); g_shot = path; }
static void Shot(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    std::string path; { std::lock_guard<std::mutex> lk(g_shotMx); path.swap(g_shot); } if (path.empty()) return;
    D3D11_TEXTURE2D_DESC d; g_tex->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* c = nullptr; D3D11_MAPPED_SUBRESOURCE m; if (FAILED(dev->CreateTexture2D(&d, nullptr, &c))) return;
    ctx->CopyResource(c, g_tex); bool ok = false;
    if (SUCCEEDED(ctx->Map(c, 0, D3D11_MAP_READ, 0, &m))) {
        std::vector<uint8_t> p(size_t(d.Width) * d.Height * 4);
        for (UINT y = 0; y < d.Height; y++) for (UINT x = 0; x < d.Width; x++) { auto* s = (const uint8_t*)m.pData + y * m.RowPitch + x * 4; uint8_t* o = &p[(size_t(y) * d.Width + x) * 4]; o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = s[3]; }
        ctx->Unmap(c, 0); BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{}; ih.biSize = sizeof ih; ih.biWidth = d.Width; ih.biHeight = -(LONG)d.Height; ih.biPlanes = 1; ih.biBitCount = 32;
        fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + (DWORD)p.size();
        if (FILE* f = fopen(path.c_str(), "wb")) { fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f); ok = fwrite(p.data(), 1, p.size(), f) == p.size(); fclose(f); }
    }
    c->Release(); Log("MENU picture %s", ok ? "saved" : "FAILED");
}

ID3D11ShaderResourceView* MenuDraw(ID3D11Device* dev, ID3D11DeviceContext* ctx, bool srgb, const MenuSnapshot& m) {
    if (g_failed) return nullptr;
    if (!g_init) { g_init = true; if (!Init(dev, ctx, srgb)) { g_failed = true; Log("MENU could not be made"); return nullptr; } }
    ImGui_ImplDX11_NewFrame(); ImGui::NewFrame();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float W = kMenuW, H = kMenuH;
    const ImU32 cream = Col(236, 228, 190), gold = Col(232, 186, 62), dim = Col(168, 160, 128), brass = Col(122, 106, 62), brassLit = Col(178, 156, 96);
    auto text = [&](ImFont* f, float x, float y, ImU32 c, const char* t) { dl->AddText(f, f->LegacySize, ImVec2(x + 2, y + 2), Col(0, 0, 0, 0.7f), t); dl->AddText(f, f->LegacySize, ImVec2(x, y), c, t); };
    // Panel and frame
    dl->AddRectFilled(ImVec2(4, 4), ImVec2(W - 4, H - 4), Col(52, 45, 28), 26);
    dl->AddRect(ImVec2(5, 5), ImVec2(W - 5, H - 5), brassLit, 26.0f, 3.0f);
    dl->AddRectFilledMultiColor(ImVec2(28, 28), ImVec2(W - 28, H - 28), Col(16, 17, 14), Col(16, 17, 14), Col(6, 7, 6), Col(6, 7, 6));
    dl->AddRect(ImVec2(28, 28), ImVec2(W - 28, H - 28), brass, 0.0f, 3.0f);
    dl->AddRect(ImVec2(38, 38), ImVec2(W - 38, H - 38), Col(122, 106, 62, 0.45f), 0.0f, 1.5f);
    for (int i = 0; i < 4; i++) { ImVec2 c(i & 1 ? W - 17 : 17, i & 2 ? H - 17 : 17); dl->AddCircleFilled(c, 7, brass); dl->AddCircleFilled(ImVec2(c.x - 2, c.y - 2), 3, brassLit); }
    // Title
    const char* title = m.problem ? "VR DID NOT START" : "VR SETTINGS"; text(g_fTitle, (W - Wide(g_fTitle, title)) / 2, 50, cream, title);
    for (int s = -1; s <= 1; s += 2) for (int k = 0; k < 3; k++) { float a = W / 2 + s * (m.problem ? 330.f : 245.f), y = 76 + k * 10.f; dl->AddLine(ImVec2(a, y), ImVec2(a + s * ((m.problem ? 245.f : 330.f) - k * 70), y), k == 1 ? brassLit : brass, 3); }
    if (m.problem) dl->AddText(g_fText, g_fText->LegacySize, ImVec2(130, 200), cream, m.explain, nullptr, W - 260);
    else {
    // Tabs
    float gap = m.tabs > 4 ? 265.f : 330.f, ty = 142;
    for (int i = 0; i < m.tabs; i++) {
        float cx = W / 2 + (i - (m.tabs - 1) / 2.f) * gap, w = Wide(g_fText, m.tabName[i]); bool on = i == m.tab;
        text(g_fText, cx - w / 2, ty, on ? gold : dim, m.tabName[i]);
        if (on) dl->AddRectFilled(ImVec2(cx - w / 2 - 14, ty + 52), ImVec2(cx + w / 2 + 14, ty + 56), gold);
    }
    dl->AddLine(ImVec2(80, ty + 62), ImVec2(W - 80, ty + 62), brass, 2);
    // Rows
    float x0 = 130, x1 = W - 130, y = 226, step = 56;
    for (int i = 0; i < m.rows; i++, y += step) {
        bool on = i == m.row; const MenuRow& r = m.r[i]; ImU32 c = on ? gold : cream;
        if (on) { ImU32 a = Col(140, 108, 28, 0.55f), z = Col(140, 108, 28, 0.05f); dl->AddRectFilledMultiColor(ImVec2(x0 - 40, y - 3), ImVec2(x1 + 40, y + 51), a, z, z, a); dl->AddRectFilled(ImVec2(x0 - 40, y - 3), ImVec2(x0 - 33, y + 51), gold); }
        text(g_fText, x0, y, c, r.label);
        if (r.button) { if (r.value[0]) text(g_fText, x1 - Wide(g_fText, r.value), y, c, r.value); continue; }
        float vx = x1 - Wide(g_fText, r.value), yc = y + 25; if (on) vx -= 32;
        if (on) { dl->AddTriangleFilled(ImVec2(vx - 32, yc), ImVec2(vx - 14, yc - 11), ImVec2(vx - 14, yc + 11), gold); dl->AddTriangleFilled(ImVec2(x1 + 4, yc), ImVec2(x1 - 14, yc + 11), ImVec2(x1 - 14, yc - 11), gold); }
        text(g_fText, vx, y, c, r.value);
    }
    // Explanation, hints, readout
    float ey = H - 262; dl->AddLine(ImVec2(80, ey - 12), ImVec2(W - 80, ey - 12), brass, 2);
    dl->AddText(g_fSmall, g_fSmall->LegacySize, ImVec2(100, ey), cream, m.explain, nullptr, W - 200);
    }
    dl->AddLine(ImVec2(80, H - 136), ImVec2(W - 80, H - 136), brass, 2);
    text(g_fSmall, (W - Wide(g_fSmall, m.hint)) / 2, H - 126, gold, m.hint);
    dl->AddText(g_fSmall, 25, ImVec2((W - Wide(g_fSmall, m.readout) * 25 / g_fSmall->LegacySize) / 2, H - 82), dim, m.readout);
    ImGui::Render();
    float clear[4] = {}; ctx->ClearRenderTargetView(g_rtv, clear); ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    D3D11_VIEWPORT vp{0, 0, W, H, 0, 1}; ctx->RSSetViewports(1, &vp);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ID3D11RenderTargetView* none = nullptr; ctx->OMSetRenderTargets(1, &none, nullptr);
    Shot(dev, ctx);
    return g_srv;
}
