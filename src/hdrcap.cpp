// SPDX-License-Identifier: GPL-3.0-only
#include "hdrcap.h"
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <mutex>

template <class T> static void out_(T *&p) { if (p) { p->Release(); p = nullptr; } }

// ---- what Windows says about the monitor (asked at most once a second: capture calls this per picture) ----
namespace
{
struct Known { HMONITOR m = nullptr; ULONGLONG at = 0; bool hdr = false; float white = 1; };
std::mutex known_lock;
Known known[4];
Known look(HMONITOR m)
{
    Known k;
    k.m = m;
    k.at = GetTickCount64();
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(m, (MONITORINFO *)&mi)) return k;
    IDXGIFactory1 *f = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))))
    {
        IDXGIAdapter1 *a = nullptr;
        for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++)
        {
            IDXGIOutput *o = nullptr;
            for (UINT j = 0; a->EnumOutputs(j, &o) == S_OK; j++)
            {
                IDXGIOutput6 *o6 = nullptr;
                DXGI_OUTPUT_DESC1 d{};
                if (SUCCEEDED(o->QueryInterface(IID_PPV_ARGS(&o6))) && SUCCEEDED(o6->GetDesc1(&d)) && d.Monitor == m)
                    k.hdr = d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                out_(o6);
                out_(o);
            }
            out_(a);
        }
        out_(f);
    }
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) == 0 && np && np <= 64 && nm <= 128)
    {
        DISPLAYCONFIG_PATH_INFO p[64];
        DISPLAYCONFIG_MODE_INFO md[128];
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, p, &nm, md, nullptr) == 0)
            for (UINT i = 0; i < np; i++)
            {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME sn{};
                sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                sn.header.size = sizeof sn;
                sn.header.adapterId = p[i].sourceInfo.adapterId;
                sn.header.id = p[i].sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&sn.header) || wcscmp(sn.viewGdiDeviceName, mi.szDevice)) continue;
                DISPLAYCONFIG_SDR_WHITE_LEVEL wl{};
                wl.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
                wl.header.size = sizeof wl;
                wl.header.adapterId = p[i].targetInfo.adapterId;
                wl.header.id = p[i].targetInfo.id;
                if (!DisplayConfigGetDeviceInfo(&wl.header) && wl.SDRWhiteLevel >= 1000 && wl.SDRWhiteLevel <= 6000) k.white = wl.SDRWhiteLevel / 1000.f;
                break;
            }
    }
    return k;
}
Known known_of(HMONITOR m)
{
    std::lock_guard<std::mutex> g(known_lock);
    ULONGLONG now = GetTickCount64();
    Known *slot = nullptr;
    for (auto &k : known)
        if (k.m == m) { if (now - k.at < 1000) return k; slot = &k; } // this monitor's own entry, asked again
    if (!slot) { slot = &known[0]; for (auto &k : known) if (k.at < slot->at) slot = &k; } // a new monitor: the oldest entry
    Known k = look(m);
    if (slot->m != m || slot->hdr != k.hdr || slot->white != k.white) logf("screen: monitor %s, SDR white %.0f nits", k.hdr ? "HDR" : "SDR", k.white * 80); // new, or changed
    *slot = k;
    return k;
}
} // namespace
bool monitor_hdr(HMONITOR m)
{
    static int off = GetEnvironmentVariableW(L"PKAPP_NO_HDR", nullptr, 0) ? 1 : 0; // tests: taken as 8-bit, as before 1.0.4
    return m && !off && known_of(m).hdr;
}
float monitor_sdr_white(HMONITOR m) { return m ? known_of(m).white : 1.f; }

// ---- the conversion ----
static const char src_hlsl[] =
    "Texture2D<float4> t:register(t0);cbuffer C:register(b0){float white;float keep;int2 at;};"
    "float4 vs(uint i:SV_VertexID):SV_Position{float2 u=float2((i<<1)&2,i&2);return float4(u*float2(2,-2)+float2(-1,1),0,1);}"
    // scRGB is linear sRGB/BT.709 with 1 = 80 nits. Windows' SDR white -> 1; above 0.9 a soft shoulder up to 1 instead of a clip (SDR
    // white itself lands at 0.96 linear, 251 of 255), the colour kept (scaled as a whole); outside the sRGB gamut (negative parts) clipped;
    // then the sRGB curve.
    "float3 enc(float3 c){return c<=0.0031308?12.92*c:1.055*pow(c,1.0/2.4)-0.055;}"
    "float4 ps(float4 p:SV_Position):SV_Target{if(keep>0.5)return float4(saturate(t.Load(int3(int2(p.xy)+at,0)).rgb),1);float3 c=max(t.Load(int3(int2(p.xy)+at,0)).rgb/white,0);"
    " float m=max(c.r,max(c.g,c.b));if(m>0.9){float s=0.9+0.1*(1-exp(-(m-0.9)/0.1));c*=s/m;}"
    " return float4(enc(saturate(c)),1);}";
bool HdrToSdr::shaders(ID3D11Device *d)
{
    if (d != dev)
    {
        release();
        dev = d;
        dev->AddRef();
        auto blob = [&](const char *entry, const char *target) {
            ID3DBlob *b = nullptr, *e = nullptr;
            if (FAILED(D3DCompile(src_hlsl, sizeof src_hlsl - 1, nullptr, nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &e)))
                logf("screen: HDR shader %s", e ? (const char *)e->GetBufferPointer() : "?");
            out_(e);
            return b;
        };
        if (ID3DBlob *b = blob("vs", "vs_5_0")) { dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &vs); b->Release(); }
        if (ID3DBlob *b = blob("ps", "ps_5_0")) { dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &ps); b->Release(); }
        D3D11_BUFFER_DESC bd{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        dev->CreateBuffer(&bd, nullptr, &cb);
    }
    return vs && ps && cb;
}
bool HdrToSdr::make(ID3D11Device *d, int nw, int nh, DXGI_FORMAT nf)
{
    if (!shaders(d)) return false;
    if (nw == w && nh == h && nf == fmt && out) return true;
    out_(rtv);
    out_(srv);
    out_(out);
    out_(in);
    w = nw;
    h = nh;
    fmt = nf;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = td.ArraySize = 1;
    td.SampleDesc.Count = 1;
    td.Format = fmt;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bool ok = SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &in)) && SUCCEEDED(dev->CreateShaderResourceView(in, nullptr, &srv));
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ok = ok && SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &out)) && SUCCEEDED(dev->CreateRenderTargetView(out, nullptr, &rtv));
    if (!ok) { w = h = 0; logf("screen: HDR textures %dx%d failed", nw, nh); }
    return ok;
}
ID3D11Texture2D *HdrToSdr::convert(ID3D11DeviceContext *c, ID3D11Texture2D *src, const D3D11_BOX &box, float white)
{
    ID3D11Device *d = nullptr;
    c->GetDevice(&d);
    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    bool ok = d && make(d, (int)(box.right - box.left), (int)(box.bottom - box.top), sd.Format);
    out_(d);
    if (!ok) return nullptr;
    c->CopySubresourceRegion(in, 0, 0, 0, 0, src, 0, &box);
    float k[4] = {white > 0.1f ? white : 1.f, white < 0 ? 1.f : 0.f, 0, 0}; // white < 0: an SDR picture in another format (12-15 game link: 10-bit), only made BGRA8
    c->UpdateSubresource(cb, 0, nullptr, k, 0, 0);
    draw(c, srv, rtv, w, h);
    return out;
}
bool HdrToSdr::convert_into(ID3D11DeviceContext *c, ID3D11Texture2D *src, const D3D11_BOX &box, float white, ID3D11RenderTargetView *into)
{
    static const bool off = GetEnvironmentVariableW(L"PKAPP_HDR_COPY", nullptr, 0) > 0; // tests: over a copy, as before
    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    if (off || !(sd.BindFlags & D3D11_BIND_SHADER_RESOURCE)) return false;
    ID3D11Device *d = nullptr;
    c->GetDevice(&d);
    ID3D11ShaderResourceView *v = nullptr;
    const bool ok = d && shaders(d) && SUCCEEDED(d->CreateShaderResourceView(src, nullptr, &v));
    out_(d);
    if (!ok) return false;
    const int at[2] = {(int)box.left, (int)box.top};
    float k[4] = {white > 0.1f ? white : 1.f, white < 0 ? 1.f : 0.f, 0, 0};
    memcpy(k + 2, at, sizeof at);
    c->UpdateSubresource(cb, 0, nullptr, k, 0, 0);
    draw(c, v, into, (int)(box.right - box.left), (int)(box.bottom - box.top));
    out_(v);
    return true;
}
void HdrToSdr::draw(ID3D11DeviceContext *c, ID3D11ShaderResourceView *from, ID3D11RenderTargetView *to, int w, int h)
{
    // what the frame device's other passes may have left bound and expect to find again
    ID3D11InputLayout *il = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topo{};
    ID3D11VertexShader *ovs = nullptr;
    ID3D11PixelShader *ops = nullptr;
    ID3D11ShaderResourceView *osrv = nullptr;
    ID3D11Buffer *ocb = nullptr;
    UINT nvp = 1;
    D3D11_VIEWPORT ovp{};
    ID3D11RenderTargetView *ortv = nullptr;
    ID3D11DepthStencilView *odsv = nullptr;
    c->IAGetInputLayout(&il);
    c->IAGetPrimitiveTopology(&topo);
    c->VSGetShader(&ovs, nullptr, nullptr);
    c->PSGetShader(&ops, nullptr, nullptr);
    c->PSGetShaderResources(0, 1, &osrv);
    c->PSGetConstantBuffers(0, 1, &ocb);
    c->RSGetViewports(&nvp, &ovp);
    c->OMGetRenderTargets(1, &ortv, &odsv);
    ID3D11RasterizerState *ors = nullptr;
    ID3D11BlendState *obs = nullptr;
    float obf[4] = {};
    UINT omask = 0, oref = 0;
    ID3D11DepthStencilState *ods = nullptr;
    c->RSGetState(&ors);
    c->OMGetBlendState(&obs, obf, &omask);
    c->OMGetDepthStencilState(&ods, &oref);
    c->RSSetState(nullptr); // no scissor, no culling left over from another pass
    c->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    c->OMSetDepthStencilState(nullptr, 0);
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    c->IASetInputLayout(nullptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(vs, nullptr, 0);
    c->PSSetShader(ps, nullptr, 0);
    c->PSSetShaderResources(0, 1, &from);
    c->PSSetConstantBuffers(0, 1, &cb);
    c->RSSetViewports(1, &vp);
    c->OMSetRenderTargets(1, &to, nullptr);
    c->Draw(3, 0);
    c->OMSetRenderTargets(1, &ortv, odsv);
    c->PSSetShaderResources(0, 1, &osrv);
    c->PSSetConstantBuffers(0, 1, &ocb);
    c->PSSetShader(ops, nullptr, 0);
    c->VSSetShader(ovs, nullptr, 0);
    if (nvp) c->RSSetViewports(1, &ovp);
    c->IASetPrimitiveTopology(topo);
    c->IASetInputLayout(il);
    c->RSSetState(ors);
    c->OMSetBlendState(obs, obf, omask);
    c->OMSetDepthStencilState(ods, oref);
    out_(ors);
    out_(obs);
    out_(ods);
    out_(il);
    out_(ovs);
    out_(ops);
    out_(osrv);
    out_(ocb);
    out_(ortv);
    out_(odsv);
}
void HdrToSdr::release()
{
    out_(rtv);
    out_(srv);
    out_(out);
    out_(in);
    out_(cb);
    out_(ps);
    out_(vs);
    out_(dev);
    w = h = 0;
}
