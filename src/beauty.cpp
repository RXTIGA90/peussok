// SPDX-License-Identifier: GPL-3.0-only
// The face filter ("얼굴 보정"). Windows' own face finder (Windows.Media.FaceAnalysis, part of Windows 10 and 11) says roughly where faces are,
// on a thread of its own and a small grey picture. Then, on the graphics card and in every picture that is drawn, a small network finds 478 points
// of each face: eyes, brows, lips, jaw. Its numbers are Google's MediaPipe Face Mesh V2 (Apache License 2.0, res/face.bin, see licenses), as are
// those of a still smaller one that finds faces in the very same picture (BlazeFace), so that nothing is a beat late; the code
// that runs it and all that is done with the points is our own. The face is laid into a tile of 640 x 640 by its points, so a face near the camera
// and one far away are treated alike, and the filter knows where the eyes, the lines beside the mouth and the forehead really are.
// The skin is taken apart into pores (kept), blotches (gone), lines (filled from the brighter skin beside them) and light and shade (kept).
#include "base.h"
#include "beauty.h"
#include "beauty_hlsl.h"
#include "shaderset.h"
#include "video.h"
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <d3dcompiler.h>
#include <inspectable.h>
#include <string>
#include <vector>


// ---- Windows' face finder, by hand (the toolchain has no headers for it) ----
namespace
{
struct Box { UINT32 x, y, w, h; };
struct Plane { INT32 start, w, h, stride; };
const IID IID_Statics = {0xbc042d67, 0x9047, 0x33f6, {0x88, 0x1b, 0x67, 0x46, 0xc1, 0xb2, 0x18, 0xb8}};
const IID IID_MapFactory = {0xc99feb69, 0x2d62, 0x4d47, {0xa6, 0xb3, 0x4f, 0xdb, 0x6a, 0x07, 0xfd, 0xf8}};
const IID IID_Info = {0x00000036, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
const IID IID_Memory = {0xfbc4dd2a, 0x245b, 0x11e4, {0xaf, 0x98, 0x68, 0x94, 0x23, 0x26, 0x0c, 0xf8}};
const IID IID_Bytes = {0x5b0d3235, 0x4dba, 0x4d44, {0x86, 0x5e, 0x8f, 0x1d, 0x0e, 0x4f, 0xd0, 0x4d}};
const IID IID_Close = {0x30d5a829, 0x7fa4, 0x4026, {0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e}};
// member n (counted from 0, IUnknown and IInspectable included) of a WinRT object
template <class... A> HRESULT call(IUnknown *o, int n, A... a) { return (*reinterpret_cast<HRESULT(STDMETHODCALLTYPE ***)(IUnknown *, A...)>(o))[n](o, a...); }
void close(IUnknown *o)
{
    IUnknown *c = nullptr;
    if (o && SUCCEEDED(o->QueryInterface(IID_Close, (void **)&c))) { call(c, 6); c->Release(); }
}
bool done(IUnknown *op) // an IAsyncOperation: waited for on this thread
{
    IUnknown *i = nullptr;
    if (!op || FAILED(op->QueryInterface(IID_Info, (void **)&i))) return false;
    INT32 s = 0;
    for (int k = 0; k < 3000 && SUCCEEDED(call(i, 7, &s)) && s == 0; k++) Sleep(1);
    i->Release();
    return s == 1;
}
struct Finder
{
    IUnknown *find = nullptr, *map = nullptr;
    int w = 0, h = 0;
    IUnknown *(*factory)(PCWSTR, const IID &) = nullptr;
    static IUnknown *get(PCWSTR name, const IID &id)
    {
        static HMODULE c = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!c) return nullptr;
        auto make = reinterpret_cast<HRESULT(WINAPI *)(PCWSTR, UINT32, HSTRING *)>(reinterpret_cast<void *>(GetProcAddress(c, "WindowsCreateString")));
        auto drop = reinterpret_cast<HRESULT(WINAPI *)(HSTRING)>(reinterpret_cast<void *>(GetProcAddress(c, "WindowsDeleteString")));
        auto init = reinterpret_cast<HRESULT(WINAPI *)(int)>(reinterpret_cast<void *>(GetProcAddress(c, "RoInitialize")));
        auto fac = reinterpret_cast<HRESULT(WINAPI *)(HSTRING, REFIID, void **)>(reinterpret_cast<void *>(GetProcAddress(c, "RoGetActivationFactory")));
        if (!make || !drop || !init || !fac) return nullptr;
        static thread_local HRESULT once = init(1);
        (void)once;
        HSTRING s = nullptr;
        IUnknown *f = nullptr;
        if (SUCCEEDED(make(name, (UINT32)wcslen(name), &s))) { if (FAILED(fac(s, id, (void **)&f))) f = nullptr; drop(s); }
        return f;
    }
    bool open()
    {
        IUnknown *s = get(L"Windows.Media.FaceAnalysis.FaceDetector", IID_Statics), *op = nullptr;
        boolean can = 0;
        if (s && SUCCEEDED(call(s, 9, &can)) && can && SUCCEEDED(call(s, 6, &op)) && done(op)) call(op, 8, &find);
        release(op);
        release(s);
        return find != nullptr;
    }
    bool run(const BYTE *grey, int gw, int gh, std::vector<Box> &out)
    {
        out.clear();
        if (!map || w != gw || h != gh)
        {
            close(map);
            release(map);
            IUnknown *f = get(L"Windows.Graphics.Imaging.SoftwareBitmap", IID_MapFactory);
            if (f) { call(f, 6, (INT32)62 /* Gray8 */, (INT32)gw, (INT32)gh, &map); f->Release(); }
            w = gw;
            h = gh;
            if (!map) return false;
        }
        IUnknown *b = nullptr, *m = nullptr, *r = nullptr, *y = nullptr;
        BYTE *to = nullptr;
        UINT32 n = 0;
        Plane p{};
        bool ok = SUCCEEDED(call(map, 15, (INT32)2, &b)) && SUCCEEDED(call(b, 7, (INT32)0, &p)) && SUCCEEDED(b->QueryInterface(IID_Memory, (void **)&m)) && SUCCEEDED(call(m, 6, &r)) &&
                  SUCCEEDED(r->QueryInterface(IID_Bytes, (void **)&y)) && SUCCEEDED(call(y, 3, &to, &n)) && p.stride >= gw && p.start >= 0 && (UINT64)p.start + (UINT64)p.stride * (gh - 1) + gw <= n;
        for (int i = 0; ok && i < gh; i++) memcpy(to + p.start + (size_t)i * p.stride, grey + (size_t)i * gw, gw);
        release(y);
        close(r);
        release(r);
        release(m);
        close(b);
        release(b);
        IUnknown *op = nullptr, *all = nullptr;
        ok = ok && SUCCEEDED(call(find, 6, map, &op)) && done(op) && SUCCEEDED(call(op, 8, &all)) && all;
        UINT32 count = 0;
        if (ok) call(all, 7, &count);
        for (UINT32 i = 0; i < count && i < 32; i++)
        {
            IUnknown *f = nullptr;
            Box q{};
            if (SUCCEEDED(call(all, 6, i, &f)) && f && SUCCEEDED(call(f, 6, &q)) && q.w && q.w < 4096) out.push_back(q);
            release(f);
        }
        release(all);
        release(op);
        return ok;
    }
};

// ---- where the faces are now ----
struct Face { bool on; float x, y, w, vx, vy, weight; int hits, missed; bool known; float score; int held, lost; bool sure, seen; int guess; }; // guess: 1..3: only the graphics card knows where, the first, second or third its finder found there; middle and width, in the small picture; originals the points have held it for / not found it for; sure: held for a while, a face indeed; seen: not held, but followed by what it looks like
enum { FACES = 3, TRACKS = 6 };
Face face[TRACKS];
int scene, seen_new;
std::atomic<bool> late_cut{false};
void follow(const std::vector<Box> *now, bool all) // all: what is not among them was not found (the finder of the graphics card alone misses some)
{
    bool used[32] = {};
    for (Face &f : face)
    {
        if (!f.on || f.guess) continue;
        f.x += f.vx;
        f.y += f.vy;
        if (now)
        {
            int best = -1;
            float bd = 0.6f;
            for (size_t i = 0; i < now->size() && i < 32; i++)
            {
                const Box &b = (*now)[i];
                const float d = hypotf(b.x + b.w * 0.5f - f.x, b.y + b.h * 0.5f - f.y) / std::max(f.w, (float)b.w), r = b.w / f.w;
                if (!used[i] && d < bd && (f.seen || (r > 0.55f && r < 1.8f))) { bd = d; best = (int)i; }
            }
            if (best >= 0)
            {
                const Box &b = (*now)[best];
                used[best] = true;
                // what was found is about two originals old: moved on by the way it goes
                const float mx = b.x + b.w * 0.5f, my = b.y + b.h * 0.5f, dx = mx + f.vx * 1.5f - f.x, dy = my + f.vy * 1.5f - f.y;
                f.x += dx * 0.6f;
                f.y += dy * 0.6f;
                f.vx = std::clamp(f.vx + dx * 0.25f, -0.25f * f.w, 0.25f * f.w);
                f.vy = std::clamp(f.vy + dy * 0.25f, -0.25f * f.w, 0.25f * f.w);
                f.w += (b.w - f.w) * (f.seen ? 0.6f : 0.25f);
                f.hits++;
                f.missed = 0;
            }
            else if (all && f.held < 3) { f.missed++; f.vx *= 0.7f; f.vy *= 0.7f; } // held by its points: a face turned aside or bent down is one the finder does not see
        }
        // a big one counts at once (what is no face at all came out small, and not twice)
        const bool sure = f.hits >= 2 || (f.hits == 1 && f.w >= 60);
        const int stay = f.sure && f.seen ? 120 : 4; // a face indeed that turned away: looked for longer
        if (sure && f.missed < stay) f.weight = std::min(1.f, f.weight + 0.34f);
        else f.weight = std::max(0.f, f.weight - 0.2f);
        if (f.missed >= stay && f.weight <= 0) f.on = false;
        if (f.hits < 2 && f.missed >= 2 && f.weight <= 0) f.on = false;
        else if (f.hits < 2 && f.missed >= 2) f.missed = std::max(f.missed, 4);
    }
    if (now)
        for (size_t i = 0; i < now->size() && i < 32; i++)
            if (bool here = std::any_of(face, face + TRACKS, [](const Face &f) { return f.on && f.guess; }); !used[i])
                for (Face &f : face)
                {
                    for (const Face &o : face) here = here || (o.on && (o.held || o.seen) && hypotf((*now)[i].x + (*now)[i].w * 0.5f - o.x, (*now)[i].y + (*now)[i].h * 0.5f - o.y) < 0.8f * std::max(o.w, (float)(*now)[i].w)); // the same one, met elsewhere
                    if (here) break;
                    if (!f.on) { const Box &b = (*now)[i]; f = {true, b.x + b.w * 0.5f, b.y + b.h * 0.5f, (float)b.w, 0, 0, 1, 2, 0}; break; } // the points say whether it is one: no need to wait
                }
}
ID3DBlob *compile(const char *entry, const char *target)
{
    static const char *const nets[] = {"first", "point1", "down", "rest", "last", "point1_deep", "down_deep", "rest_deep"};
    const char *from = target[0] == 'c' ? beauty_pts_src : beauty_ps_src;
    for (const char *n : {"det_first", "det_rest", "det_head", "det_rest_deep"}) if (!strcmp(n, entry)) from = beauty_det_src;
    for (const char *n : nets) if (!strcmp(n, entry)) from = beauty_net_src;
    ID3DBlob *b = nullptr, *e = nullptr;
    if (FAILED(D3DCompile(from, strlen(from), nullptr, nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &e))) logf("beauty: %s %s", entry, e ? (const char *)e->GetBufferPointer() : "shader");
    release(e);
    return b;
}
enum { FIRST, POINT1, DOWN, REST, LAST, POINT1_DEEP, DOWN_DEEP, REST_DEEP, BEGIN, CROP, POINTS, HULL, AROUND, MOVED, KEEP, DET_CROP, DET_FIRST, DET_REST, DET_HEAD, DET_REST_DEEP, DET_PICK, STEPS };
enum { TILE, MASK, MEAN, FEAT, START, STAT, BLUR, COEF, APPLY, WIDE, GAIN, BEND, LAY, GREY, DRAWS };
const ShaderName names[] = {{"first", "cs_5_0"}, {"point1", "cs_5_0"}, {"down", "cs_5_0"}, {"rest", "cs_5_0"}, {"last", "cs_5_0"}, {"point1_deep", "cs_5_0"}, {"down_deep", "cs_5_0"}, {"rest_deep", "cs_5_0"}, {"begin", "cs_5_0"}, {"crop", "cs_5_0"}, {"points", "cs_5_0"}, {"hull", "cs_5_0"}, {"around", "cs_5_0"}, {"moved", "cs_5_0"}, {"keep", "cs_5_0"}, {"det_crop", "cs_5_0"}, {"det_first", "cs_5_0"}, {"det_rest", "cs_5_0"}, {"det_head", "cs_5_0"}, {"det_rest_deep", "cs_5_0"}, {"det_pick", "cs_5_0"},
                            {"tile", "ps_5_0"}, {"mask", "ps_5_0"}, {"mean", "ps_5_0"}, {"feat", "ps_5_0"}, {"start", "ps_5_0"}, {"stat", "ps_5_0"}, {"blur", "ps_5_0"}, {"coef", "ps_5_0"}, {"apply", "ps_5_0"},
                            {"wide", "ps_5_0"}, {"gain", "ps_5_0"}, {"bend", "ps_5_0"}, {"lay", "ps_5_0"}, {"grey", "ps_5_0"}, {"vs", "vs_5_0"}, {"vsf", "vs_5_0"}};
ShaderSet set(names, compile);
struct Layer { UINT kind, at, i4, o4, wd, sk, pool; };
const Layer layers[] = {
#include "face_net.inc"
};
enum { LAYERS = sizeof layers / sizeof *layers };
const Layer finds[] = {
#include "det_net.inc"
};
enum { FINDS = sizeof finds / sizeof *finds };
// ---- the thread ----
enum { GW = 960 };
std::mutex door;
std::condition_variable bell;
std::vector<BYTE> grey; // the next one to look at
int grey_h, grey_scene;
bool grey_new;
std::vector<Box> found;
int found_scene, found_new;
std::atomic<int> state{0};
std::atomic<double> took{0};
// The graphics driver makes its own program of each of these the first time it is used, and the picture stood still for that (1.4 s, once after an
// installation or a new driver). So each is used once here first, on a device of its own: the driver keeps what it made, and the picture's device finds it.
LUID card;
void warm()
{
    LARGE_INTEGER t0, t1, q;
    QueryPerformanceCounter(&t0);
    IDXGIFactory1 *f = nullptr;
    IDXGIAdapter1 *a = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&f))) return;
    for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++)
    {
        DXGI_ADAPTER_DESC1 e;
        if (SUCCEEDED(a->GetDesc1(&e)) && e.AdapterLuid.LowPart == card.LowPart && e.AdapterLuid.HighPart == card.HighPart) break;
        release(a);
    }
    ID3D11Device *d = nullptr;
    ID3D11DeviceContext *c = nullptr;
    const D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0;
    if (a && SUCCEEDED(D3D11CreateDevice(a, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &want, 1, D3D11_SDK_VERSION, &d, nullptr, &c)))
    {
        ID3D11Texture2D *t = nullptr;
        ID3D11RenderTargetView *r = nullptr;
        ID3D11VertexShader *v = nullptr;
        ID3D11Query *e = nullptr;
        const D3D11_TEXTURE2D_DESC td{4, 4, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
        const D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
        if (SUCCEEDED(d->CreateTexture2D(&td, nullptr, &t)) && SUCCEEDED(d->CreateRenderTargetView(t, nullptr, &r)) && SUCCEEDED(d->CreateQuery(&qd, &e)))
        {
            const D3D11_VIEWPORT vp = {0, 0, 4, 4, 0, 1};
            c->RSSetViewports(1, &vp);
            c->OMSetRenderTargets(1, &r, nullptr);
            c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            if (ID3DBlob *o = set.get("vs")) { d->CreateVertexShader(o->GetBufferPointer(), o->GetBufferSize(), nullptr, &v); c->VSSetShader(v, nullptr, 0); o->Release(); }
            for (int i = 0; i < STEPS + DRAWS; i++)
            {
                ID3DBlob *o = set.get(names[i].entry);
                if (!o) break;
                ID3D11ComputeShader *x = nullptr;
                ID3D11PixelShader *y = nullptr;
                if (i < STEPS) { d->CreateComputeShader(o->GetBufferPointer(), o->GetBufferSize(), nullptr, &x); c->CSSetShader(x, nullptr, 0); c->Dispatch(1, 1, 1); }
                else { d->CreatePixelShader(o->GetBufferPointer(), o->GetBufferSize(), nullptr, &y); c->PSSetShader(y, nullptr, 0); c->Draw(3, 0); }
                o->Release();
                release(x);
                release(y);
            }
            c->End(e);
            c->Flush();
            for (int i = 0; i < 1000 && c->GetData(e, nullptr, 0, 0) == S_FALSE; i++) Sleep(5);
        }
        release(v);
        release(e);
        release(r);
        release(t);
    }
    release(c);
    release(d);
    release(a);
    release(f);
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&q);
    logf("beauty: made ready beforehand in %.0f ms", 1000.0 * (double)(t1.QuadPart - t0.QuadPart) / (double)q.QuadPart);
}
void worker()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    Finder f;
    if (!f.open()) { state = -1; logf("beauty: this Windows cannot find faces"); return; }
    set.wait(); // made here, not when the first face needs them: that held the pictures up for two seconds
    warm();
    state = 1;
    logf("beauty: face finder ready");
    std::vector<BYTE> mine;
    std::vector<Box> now;
    for (int bad = 0; bad < 20;)
    {
        int h, scene;
        {
            std::unique_lock<std::mutex> l(door);
            bell.wait(l, [] { return grey_new; });
            grey_new = false;
            mine.swap(grey);
            h = grey_h;
            scene = grey_scene;
        }
        LARGE_INTEGER a, b, q;
        QueryPerformanceCounter(&a);
        if (!f.run(mine.data(), GW, h, now)) { bad++; continue; }
        bad = 0;
        QueryPerformanceCounter(&b);
        QueryPerformanceFrequency(&q);
        took = 1000.0 * (double)(b.QuadPart - a.QuadPart) / (double)q.QuadPart;
        std::lock_guard<std::mutex> l(door);
        found = now;
        found_scene = scene;
        found_new++;
    }
    state = -1;
    logf("beauty: the face finder keeps failing: off");
}

struct Pic { ID3D11Texture2D *t; ID3D11ShaderResourceView *s; ID3D11RenderTargetView *r; };
struct Buf { ID3D11Buffer *b; ID3D11ShaderResourceView *s; ID3D11UnorderedAccessView *u; };
enum { N = 640 };
Pic small, tile, mask[3], mean, feat, start, sum[2][3], b1, b2, w1[3], w2[3], w3[3], gain, bend, copy;
Buf spot[TRACKS], room[3], piece, weights, wide[2], said, best;
ID3D11Buffer *ask[3];
bool asked[3];
int ask_scene[3], ask_at;
ID3D11Buffer *lay_cb[LAYERS + FINDS], *cb, *tell[TRACKS];
bool told[TRACKS]; // a copy of what is known of this face is on its way back
ID3D11Texture2D *back[3];
int back_scene[3], back_at;
bool back_full[3], ready;
int small_h;
ID3D11VertexShader *vs, *vsf;
ID3D11PixelShader *ps[DRAWS];
ID3D11ComputeShader *cs[STEPS];
ID3D11SamplerState *smp;
ID3D11Device *on;
void drop(Pic &p) { release(p.r); release(p.s); release(p.t); }
void drop(Buf &p) { release(p.u); release(p.s); release(p.b); }
bool pic(ID3D11Device *d, Pic &p, int w, int h, DXGI_FORMAT f, bool mips = false)
{
    D3D11_TEXTURE2D_DESC t{};
    t.Width = (UINT)w;
    t.Height = (UINT)h;
    t.MipLevels = mips ? 7 : 1;
    t.ArraySize = 1;
    t.Format = f;
    t.SampleDesc.Count = 1;
    t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    t.MiscFlags = mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
    D3D11_RENDER_TARGET_VIEW_DESC r{};
    r.Format = f;
    r.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    return SUCCEEDED(d->CreateTexture2D(&t, nullptr, &p.t)) && SUCCEEDED(d->CreateShaderResourceView(p.t, nullptr, &p.s)) && SUCCEEDED(d->CreateRenderTargetView(p.t, &r, &p.r));
}
bool buf(ID3D11Device *d, Buf &p, UINT n) // n times four numbers
{
    D3D11_BUFFER_DESC b{n * 16, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16};
    const std::vector<BYTE> zero(n * 16);
    D3D11_SUBRESOURCE_DATA z{zero.data(), 0, 0};
    return SUCCEEDED(d->CreateBuffer(&b, &z, &p.b)) && SUCCEEDED(d->CreateShaderResourceView(p.b, nullptr, &p.s)) && SUCCEEDED(d->CreateUnorderedAccessView(p.b, nullptr, &p.u));
}
bool numbers(ID3D11Device *d) // the network's, from the program file itself
{
    HRSRC r = FindResourceW(nullptr, L"FACE", MAKEINTRESOURCEW(10));
    HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
    const void *p = g ? LockResource(g) : nullptr;
    const UINT n = r ? SizeofResource(nullptr, r) : 0;
    if (!p || n % 8 || n / 8 < finds[FINDS - 1].at) return false;
    D3D11_BUFFER_DESC b{n, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA z{p, 0, 0};
    D3D11_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    v.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    v.Buffer.NumElements = n / 8;
    bool ok = SUCCEEDED(d->CreateBuffer(&b, &z, &weights.b)) && SUCCEEDED(d->CreateShaderResourceView(weights.b, &v, &weights.s));
    for (int i = 0; ok && i < LAYERS + FINDS; i++)
    {
        const Layer &l = i < LAYERS ? layers[i] : finds[i - LAYERS];
        const UINT q[8] = {l.at, l.i4, l.o4, l.wd, l.sk, l.pool, 0, 0};
        D3D11_BUFFER_DESC c{32, D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        D3D11_SUBRESOURCE_DATA y{q, 0, 0};
        ok = SUCCEEDED(d->CreateBuffer(&c, &y, &lay_cb[i]));
    }
    return ok;
}
bool made(ID3D11DeviceContext *c, int gh)
{
    ID3D11Device *d = nullptr;
    c->GetDevice(&d);
    if (d) d->Release(); // the context holds it
    if (on == d && small_h == gh) return ready;
    beauty_drop();
    on = d;
    small_h = gh;
    const DXGI_FORMAT F = DXGI_FORMAT_R16G16B16A16_FLOAT, B = DXGI_FORMAT_R8G8B8A8_UNORM;
    bool ok = pic(d, small, GW, gh, DXGI_FORMAT_R8_UNORM) && pic(d, tile, N, N, F, true) && pic(d, mean, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT) && pic(d, feat, N, N, F, true) && pic(d, start, N, N, F) &&
              pic(d, b1, N, N, F) && pic(d, b2, N, N, F) && pic(d, gain, N, N, F) && pic(d, bend, N / 4, N / 4, DXGI_FORMAT_R16G16_FLOAT);
    for (Pic &m : mask) ok = ok && pic(d, m, N / 2, N / 2, B);
    for (auto &q : sum) for (Pic &m : q) ok = ok && pic(d, m, N / 2, N / 2, F);
    for (Pic &m : w1) ok = ok && pic(d, m, N / 4, N / 4, F);
    for (Pic &m : w2) ok = ok && pic(d, m, N / 4, N / 4, F);
    for (Pic &m : w3) ok = ok && pic(d, m, N / 4, N / 4, F);
    for (Buf &b : spot) ok = ok && buf(d, b, 1000 + 32 * 32);
    for (Buf &b : room) ok = ok && buf(d, b, 65536);
    ok = ok && buf(d, piece, 65536) && buf(d, wide[0], 131072) && buf(d, wide[1], 131072) && buf(d, said, 16384) && buf(d, best, 8) && numbers(d);
    D3D11_BUFFER_DESC sb{128, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
    for (auto &b : ask) ok = ok && SUCCEEDED(d->CreateBuffer(&sb, nullptr, &b));
    for (auto &b : tell) ok = ok && SUCCEEDED(d->CreateBuffer(&sb, nullptr, &b));
    D3D11_TEXTURE2D_DESC t{};
    if (ok) small.t->GetDesc(&t);
    t.BindFlags = 0;
    t.Usage = D3D11_USAGE_STAGING;
    t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (int i = 0; ok && i < 3; i++) { ok = SUCCEEDED(d->CreateTexture2D(&t, nullptr, &back[i])); back_full[i] = false; }
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    D3D11_BUFFER_DESC b{32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ok = ok && SUCCEEDED(d->CreateSamplerState(&sd, &smp)) && SUCCEEDED(d->CreateBuffer(&b, nullptr, &cb));
    for (int i = 0; ok && i < STEPS + DRAWS + 2; i++)
    {
        ID3DBlob *o = set.get(names[i].entry);
        if (!o) { ok = false; break; }
        const void *p = o->GetBufferPointer();
        const SIZE_T n = o->GetBufferSize();
        ok = SUCCEEDED(i < STEPS ? d->CreateComputeShader(p, n, nullptr, &cs[i]) : i < STEPS + DRAWS ? d->CreatePixelShader(p, n, nullptr, &ps[i - STEPS]) : d->CreateVertexShader(p, n, nullptr, i == STEPS + DRAWS ? &vs : &vsf));
        o->Release();
    }
    ready = ok;
    if (!ok) logf("beauty: could not be set up");
    return ok;
}
struct Cb { float k[4], size[4]; };
void put(ID3D11DeviceContext *c, const Cb &k) { c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0); }
void pass(ID3D11DeviceContext *c, int p, std::initializer_list<Pic *> to, int w, int h, std::initializer_list<ID3D11ShaderResourceView *> t, ID3D11RenderTargetView *direct = nullptr)
{
    ID3D11ShaderResourceView *none[11] = {};
    ID3D11RenderTargetView *rt[3] = {direct}, *no[3] = {};
    UINT n = 0;
    for (Pic *q : to) rt[n++] = q->r;
    ID3D11VertexShader *v = direct ? vsf : vs;
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    c->IASetInputLayout(nullptr);
    c->IASetPrimitiveTopology(direct ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(v, nullptr, 0);
    c->VSSetConstantBuffers(0, 1, &cb);
    c->PSSetShader(ps[p], nullptr, 0);
    c->PSSetConstantBuffers(0, 1, &cb);
    c->PSSetSamplers(0, 1, &smp);
    c->OMSetRenderTargets(direct ? 1 : n, rt, nullptr);
    c->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    c->VSSetShaderResources(0, 1, t.begin());
    c->PSSetShaderResources(0, (UINT)t.size(), t.begin());
    c->RSSetState(nullptr);
    c->RSSetViewports(1, &vp);
    c->Draw(direct ? 4 : 3, 0);
    c->OMSetRenderTargets(3, no, nullptr);
    c->VSSetShaderResources(0, 1, none);
    c->PSSetShaderResources(0, 11, none);
}
void run(ID3D11DeviceContext *c, int p, ID3D11Buffer *k, std::initializer_list<ID3D11ShaderResourceView *> t, std::initializer_list<ID3D11UnorderedAccessView *> u, UINT gx, UINT gy, UINT gz = 1)
{
    ID3D11ShaderResourceView *none[3] = {};
    ID3D11UnorderedAccessView *no[2] = {};
    c->CSSetShader(cs[p], nullptr, 0);
    c->CSSetConstantBuffers(0, 1, &k);
    c->CSSetSamplers(0, 1, &smp);
    c->CSSetShaderResources(0, (UINT)t.size(), t.begin());
    c->CSSetUnorderedAccessViews(0, (UINT)u.size(), u.begin(), nullptr);
    c->Dispatch(gx, gy, gz);
    c->CSSetUnorderedAccessViews(0, 2, no, nullptr);
    c->CSSetShaderResources(0, 3, none);
}
// where faces are in this picture, found on the graphics card itself: known at once, and from the side too
void find(ID3D11DeviceContext *c, ID3D11ShaderResourceView *picture, int w, int h)
{
    enum { DEEP = 32 }; // up to this width
    put(c, {{}, {(float)w, (float)h, 0, 0}});
    run(c, DET_CROP, cb, {picture}, {nullptr, piece.u}, 16, 16, 4);
    int now = 0;
    for (int i = 0; i < FINDS; i++)
    {
        const Layer &l = finds[i];
        const UINT g = l.wd / 8;
        ID3D11Buffer *k = lay_cb[LAYERS + i];
        if (l.kind == 0) run(c, DET_FIRST, k, {weights.s, piece.s}, {wide[now].u}, g, g, 4);
        else if (l.kind == 1) { run(c, l.wd <= DEEP ? DET_REST_DEEP : DET_REST, k, {weights.s, wide[now].s}, {wide[1 - now].u}, l.wd <= DEEP ? l.wd : g, l.wd <= DEEP ? l.wd : g, 4); now = 1 - now; }
        else run(c, DET_HEAD, k, {weights.s, wide[now].s}, {said.u}, g, g, 4);
    }
    put(c, {{}, {(float)w, (float)h, 0, 0}});
    run(c, DET_PICK, cb, {nullptr, said.s}, {nullptr, best.u}, 1, 1);
}
// the points of the face the finder saw at box, in this picture
void look(ID3D11DeviceContext *c, Buf &s, ID3D11ShaderResourceView *picture, const Cb &k)
{
    put(c, k);
    run(c, BEGIN, cb, {nullptr, best.s}, {s.u}, 1, 1);
    run(c, CROP, cb, {picture}, {s.u, piece.u}, 32, 32);
    int now = 0; // the room the last result is in
    for (int i = 0; i < LAYERS; i++)
    {
        const Layer &l = layers[i];
        const int kind = (int)l.kind;
        const bool deep = l.wd <= 32 && kind != LAST;
        const int step = deep ? kind + POINT1_DEEP - POINT1 : kind;
        const UINT g = kind == LAST ? (l.o4 + 15) / 16 : deep ? l.wd : (l.wd + 7) / 8;
        if (kind == FIRST) run(c, kind, lay_cb[i], {weights.s, piece.s}, {room[0].u}, g, g);
        else if (kind == REST) { const int to = 3 - now - (now + 1) % 3; run(c, step, lay_cb[i], {weights.s, room[(now + 1) % 3].s, room[now].s}, {room[to].u}, g, g); now = to; }
        else run(c, step, lay_cb[i], {weights.s, nullptr, room[now].s}, {room[(now + 1) % 3].u}, g, kind == LAST ? 1 : g);
    }
    run(c, POINTS, cb, {picture, room[(now + 1) % 3].s, mean.s}, {s.u}, 1, 1);
    run(c, HULL, cb, {}, {s.u}, 1, 1);
}
// evened, edges kept: from in to out, what is evened up to radius r (in the tile)
void even(ID3D11DeviceContext *c, Cb k, float which, float r, float e, Pic &in, Pic &out)
{
    k.k[0] = which;
    k.k[1] = e;
    k.k[3] = r / 2;
    auto blur = [&](Pic *a, Pic *b) {
        for (int way = 0; way < 2; way++)
        {
            k.size[2] = way ? 0 : 2.f / N;
            k.size[3] = way ? 2.f / N : 0;
            put(c, k);
            Pic *f = way ? b : a, *t = way ? a : b;
            pass(c, BLUR, {&t[0], &t[1], &t[2]}, N / 2, N / 2, {nullptr, f[0].s, f[1].s, f[2].s});
        }
    };
    put(c, k);
    pass(c, STAT, {&sum[0][0], &sum[0][1], &sum[0][2]}, N / 2, N / 2, {nullptr, in.s, mask[2].s, start.s});
    blur(sum[0], sum[1]);
    pass(c, COEF, {&sum[1][0], &sum[1][1], &sum[1][2]}, N / 2, N / 2, {nullptr, sum[0][0].s, sum[0][1].s, sum[0][2].s, in.s, mean.s, start.s, mask[2].s});
    blur(sum[1], sum[0]);
    pass(c, APPLY, {&out}, N, N, {nullptr, in.s, sum[1][0].s, sum[1][1].s});
}
} // namespace

int beauty_state() { return state; }
void beauty_cut() { late_cut = true; }
void beauty_drop()
{
    for (Pic *p : {&small, &tile, &mean, &feat, &start, &b1, &b2, &gain, &bend, &copy}) drop(*p);
    for (Pic &m : mask) drop(m);
    for (auto &q : sum) for (Pic &m : q) drop(m);
    for (Pic &m : w1) drop(m);
    for (Pic &m : w2) drop(m);
    for (Pic &m : w3) drop(m);
    for (Buf &b : spot) drop(b);
    for (Buf &b : room) drop(b);
    drop(piece); drop(weights); drop(wide[0]); drop(wide[1]); drop(said); drop(best);
    for (auto &b : ask) release(b);
    for (auto &b : asked) b = false;
    for (auto &b : lay_cb) release(b);
    for (auto &b : tell) release(b);
    for (auto &b : told) b = false;
    for (auto &b : back) release(b);
    release(vs); release(vsf);
    for (auto &p : ps) release(p);
    for (auto &p : cs) release(p);
    release(smp); release(cb);
    on = nullptr;
    ready = false;
    small_h = 0;
    for (Face &f : face) f.on = false;
}
void beauty_see(ID3D11DeviceContext *c, ID3D11ShaderResourceView *picture, int w, int h, bool cut)
{
    static std::once_flag once;
    std::call_once(once, [c] {
        ID3D11Device *d = nullptr;
        IDXGIDevice *g = nullptr;
        IDXGIAdapter *a = nullptr;
        DXGI_ADAPTER_DESC e{};
        c->GetDevice(&d);
        if (d && SUCCEEDED(d->QueryInterface(__uuidof(IDXGIDevice), (void **)&g)) && SUCCEEDED(g->GetAdapter(&a)) && SUCCEEDED(a->GetDesc(&e))) card = e.AdapterLuid;
        release(a);
        release(g);
        release(d);
        set.start(); std::thread(worker).detach(); });
    if (state != 1 || w < 320 || h < 180) return;
    const int gh = std::clamp((int)((int64_t)GW * h / w), 64, 2048);
    if (!made(c, gh)) return;
    static bool sent; // the picture before went to the thread
    const bool late = late_cut.exchange(false);
    if (cut || late)
    {
        scene++;
        for (Face &f : face) f.on = false;
        for (int i = 0; i < 2; i++) { Face &f = face[i]; f = {}; f.on = true; f.guess = i + 1; f.weight = 1; f.hits = 2; } // looked for in this very picture
        if (!cut && sent) back_scene[(back_at + 2) % 3] = scene; // that one already belongs to the new scene
    }
    sent = false;
    // a picture that has come back: to the thread (when it is still busy, the newer one replaces the one waiting)
    for (int i = 0; i < 3; i++)
    {
        const int j = (back_at + i) % 3; // the oldest first
        if (!back_full[j]) continue;
        D3D11_MAPPED_SUBRESOURCE m;
        if (c->Map(back[j], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m) != S_OK) continue;
        back_full[j] = false;
        if (back_scene[j] == scene)
        {
            std::lock_guard<std::mutex> l(door);
            grey.resize((size_t)GW * gh);
            for (int y = 0; y < gh; y++) memcpy(grey.data() + (size_t)y * GW, (const BYTE *)m.pData + (size_t)y * m.RowPitch, GW);
            grey_h = gh;
            grey_scene = scene;
            grey_new = true;
        }
        c->Unmap(back[j], 0);
        bell.notify_one();
    }
    static int since_face = 1000; // pictures since one was held
    std::vector<Box> now;
    bool fresh = false;
    {
        std::lock_guard<std::mutex> l(door);
        if (found_new != seen_new) { seen_new = found_new; if (found_scene == scene) { now = found; fresh = true; } }
    }
    // what the finder of the graphics card found a picture or two ago: a face that comes into view without a new scene
    const bool full = fresh;
    for (int i = 0; i < 3; i++)
    {
        const int j = (ask_at + i) % 3;
        D3D11_MAPPED_SUBRESOURCE m;
        if (!asked[j] || c->Map(ask[j], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m) != S_OK) continue;
        const float *q = (const float *)m.pData, to = (float)GW / w;
        const bool met = std::any_of(face, face + TRACKS, [](const Face &f) { return f.on && (f.held || f.sure); });
        if (ask_scene[j] == scene)
            for (int k = 0; k < 3; k++, q += 8)
            {
                const float z = q[2] * to * 0.75f, x = q[0] * to - z / 2, y = q[1] * to - z / 2; // as wide as Windows' finder says
                if (!(q[3] > (k || met || since_face > 300 ? 1.1f : -0.4f)) || !(z > 20) || !(x > -z) || !(y > -z)) continue; // 0.75 sure; 0.4 for the one that was there a moment ago and comes back from the side: the points have the last word
                const Box b = {(UINT32)std::max(x, 0.f), (UINT32)std::max(y, 0.f), (UINT32)z, (UINT32)z};
                if (std::none_of(now.begin(), now.end(), [&](const Box &o) { return hypotf(o.x + o.w * 0.5f - x - z / 2, o.y + o.h * 0.5f - y - z / 2) < 0.6f * std::max((float)o.w, z); })) now.push_back(b);
                fresh = true;
            }
        c->Unmap(ask[j], 0);
        asked[j] = false;
    }
    since_face = std::any_of(face, face + TRACKS, [](const Face &f) { return f.on && f.held; }) ? 0 : std::min(since_face + 1, 1000);
    // each picture while a face is new or lost, else every fourth: for one that comes into view
    static int since;
    bool search = cut || late || ++since > 3 || (since_face < 300 && std::none_of(face, face + TRACKS, [](const Face &f) { return f.on; }));
    for (const Face &f : face) search = search || (f.on && f.weight > 0 && (f.guess || !f.held || f.score < 9));
    if (search) { since = 0; find(c, picture, w, h); }
    if (search && !asked[ask_at])
    {
        const D3D11_BOX b = {0, 0, 0, 96, 1, 1};
        c->CopySubresourceRegion(ask[ask_at], 0, 0, 0, 0, best.b, 0, &b);
        asked[ask_at] = true;
        ask_scene[ask_at] = scene;
        ask_at = (ask_at + 1) % 3;
    }
    // what the points said: how sure, and where the face is
    for (int i = 0; i < TRACKS; i++)
    {
        D3D11_MAPPED_SUBRESOURCE m;
        if (!told[i] || c->Map(tell[i], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m) != S_OK) continue;
        const float *s = (const float *)m.pData;
        if (Face &f = face[i]; f.on && f.known && f.weight > 0)
        {
            f.score = s[4];
            if (s[12] < 1 && f.guess) { if (++f.lost > 3) f.on = false; }
            else if (s[12] < 1)
            {
                f.held = 0;
                f.lost++;
                if (!f.sure && f.lost > 10) { f.on = false; c->Unmap(tell[i], 0); told[i] = false; continue; } // never one
                f.seen = f.sure && s[22] > 0 && s[25] < 0.5f;
                if (f.seen) { f.x = s[20] * (float)GW / w; f.y = s[21] * (float)GW / w - 0.065f * f.w; f.vx = f.vy = 0; }
            }
            else if (w > 0)
            {
                // the points know better than the finder where it is: that is where it is looked for once they lose it
                const float to = (float)GW / w, z = s[10] * to / 1.73f, nx = s[8] * to, ny = s[9] * to - 0.065f * z;
                if (f.guess) { f.guess = 0; f.x = nx; f.y = ny; }
                f.held++;
                f.seen = false;
                f.sure = f.sure || f.held > 5;
                f.lost = f.missed = 0;
                f.vx = f.held > 1 ? std::clamp(f.vx + (nx - f.x) * 0.3f, -0.25f * z, 0.25f * z) : 0;
                f.vy = f.held > 1 ? std::clamp(f.vy + (ny - f.y) * 0.3f, -0.25f * z, 0.25f * z) : 0;
                f.x = nx;
                f.y = ny;
                f.w = z;
            }
        }
        c->Unmap(tell[i], 0);
        told[i] = false;
    }
    for (Face &a : face) // the same face twice: the one held longer stays
        for (Face &b : face)
            if (&a != &b && a.on && b.on && !a.guess && !b.guess && a.held && a.held >= b.held && (a.held > b.held || &a < &b) && hypotf(a.x - b.x, a.y - b.y) < (b.held ? 0.5f : 0.9f) * std::max(a.w, b.w)) b.on = false;
    follow(fresh ? &now : nullptr, full);
    static const bool trace = GetEnvironmentVariableA("PKAPP_BEAUTY_LOG", nullptr, 0) != 0; // tests
    if (trace)
    {
        std::string s = cut ? "cut " : late ? "late cut " : "";
        for (const Box &b : now) { char e[64]; snprintf(e, sizeof e, "[%u,%u,%u,%u] ", b.x, b.y, b.w, b.h); s += e; }
        for (int i = 0; i < TRACKS; i++) if (const Face &f = face[i]; f.on) { char e[96]; snprintf(e, sizeof e, "%d:%.0f,%.0f,%.0f v%.0f,%.0f h%d m%d *%.1f(%.0f) ", i, f.x, f.y, f.w, f.vx, f.vy, f.hits, f.missed, f.weight, f.score); s += e; }
        logf("beauty: %s", s.c_str());
    }
    // about 30 times a second is enough (10 ms of one processor core each time)
    static LARGE_INTEGER last, fr;
    LARGE_INTEGER t0;
    if (!fr.QuadPart) QueryPerformanceFrequency(&fr);
    QueryPerformanceCounter(&t0);
    if (!back_full[back_at] && (cut || (double)(t0.QuadPart - last.QuadPart) / (double)fr.QuadPart > 0.024))
    {
        put(c, {{1.f / w * std::max(1.f, w / (float)GW) / 4, 1.f / h * std::max(1.f, w / (float)GW) / 4, 0, 0}, {}});
        pass(c, GREY, {&small}, GW, gh, {nullptr, picture});
        c->CopyResource(back[back_at], small.t);
        last = t0;
        sent = true;
        back_full[back_at] = true;
        back_scene[back_at] = scene;
        back_at = (back_at + 1) % 3;
    }
    static ULONGLONG said;
    if (const ULONGLONG t = GetTickCount64(); t - said > 5000)
    {
        said = t;
        std::string s;
        for (const Face &f : face) if (f.on) { char e[64]; snprintf(e, sizeof e, " %.0f,%.0f,%.0f*%.1f(%.0f)", f.x, f.y, f.w, f.weight, f.score); s += e; }
        if (!s.empty()) logf("beauty: finder %.1f ms, faces%s", (double)took, s.c_str());
    }
}
void beauty_draw(ID3D11DeviceContext *c, ID3D11RenderTargetView *target, ID3D11ShaderResourceView *same, int w, int h, float strength, bool men)
{
    if (!on || !ready || strength <= 0 || !target || !same) return;
    static const int test = [] { char e[8]; return GetEnvironmentVariableA("PKAPP_BEAUTY", e, sizeof e) ? atoi(e) : 0; }(); // tests: 1 shows the skin it found
    // the widest ones, those that are faces for certain first
    auto rank = [](const Face &f) { return (f.held || f.sure ? 10000 : 0) + (f.guess ? 200 : f.w); };
    Face *big[FACES] = {};
    for (Face &f : face)
    {
        Face *x = f.on && f.weight > 0 && (f.guess || f.w > 22) ? &f : nullptr;
        for (auto &b : big) if (x && (!b || rank(*x) > rank(*b))) std::swap(b, x);
    }
    ID3D11Texture2D *t = nullptr;
    if (big[0]) // what the shape is read from: a picture cannot be read while it is drawn on
    {
        ID3D11Resource *r = nullptr;
        same->GetResource(&r);
        if (r) { r->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&t); r->Release(); }
        D3D11_TEXTURE2D_DESC a{}, b{};
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        if (!t) return;
        t->GetDesc(&a);
        same->GetDesc(&v);
        if (copy.t) copy.t->GetDesc(&b);
        if (a.Width != b.Width || a.Height != b.Height || a.Format != b.Format)
        {
            drop(copy);
            b = {a.Width, a.Height, 1, 1, a.Format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
            v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            v.Texture2D = {0, 1};
            if (FAILED(on->CreateTexture2D(&b, nullptr, &copy.t)) || FAILED(on->CreateShaderResourceView(copy.t, &v, &copy.s))) { drop(copy); t->Release(); return; }
        }
    }
    // how long there is between two pictures, on average (made ones are drawn several at a time)
    static float every = 1 / 60.f;
    static LARGE_INTEGER was, fr;
    LARGE_INTEGER is;
    if (!fr.QuadPart) QueryPerformanceFrequency(&fr);
    QueryPerformanceCounter(&is);
    if (was.QuadPart) every += (std::min((float)((double)(is.QuadPart - was.QuadPart) / (double)fr.QuadPart), 0.1f) - every) * 0.08f;
    was = is;
    const float px = (float)w / GW, U = 1.085f; // U: a length in units of a face 400 high
    int left = 4; // places looked at in one picture for those not found in the one before, together
    for (Face *f : big)
    {
        if (!f) continue;
        const int i = (int)(f - face);
        Buf &s = spot[i];
        // not found in the picture before: more than one place is looked at in this one, for as long as that is likely to help
        const int looks = f->known && f->held ? 1 : std::clamp(left, 1, f->guess || f->lost < 6 ? 3 : f->lost < 60 ? 2 : 1);
        if (!f->held) left -= looks;
        const float g = f->guess ? 2.f + (float)f->guess : 0; // 3..5, 6..8 the first time
        put(c, {{f->x * px, f->y * px, f->w * px, 0}, {(float)w, (float)h, 0, 0}});
        if (f->known) // first: where what was seen of it has gone
        {
            run(c, AROUND, cb, {same}, {s.u, piece.u}, 8, 8);
            run(c, MOVED, cb, {nullptr, piece.s}, {s.u}, 1, 1);
        }
        for (int k = 0; k < looks; k++) look(c, s, same, {{f->x * px, f->y * px, f->w * px, g > 0 ? (f->known || k ? g : g + 3) : f->known || k ? 2.f : 1.f}, {(float)w, (float)h, every, (float)k}});
        run(c, KEEP, cb, {same}, {s.u}, 4, 4);
        f->known = true;
        // a second one is not drawn before its points have said it is another face: for a picture it may have been the same one, done twice
        const bool wait = !f->held && !f->sure && std::any_of(face, face + TRACKS, [f](const Face &o) { return &o != f && o.on && o.held; });
        const float small_one = wait ? 0.f : f->guess ? 1.f : std::clamp((f->w - 22) / 14, 0.f, 1.f); // fades out on small ones
        Cb k = {{strength, strength, f->weight * small_one, 0}, {(float)w, (float)h, 0, 0}};
        put(c, k);
        pass(c, TILE, {&tile}, N, N, {s.s, same});
        c->GenerateMips(tile.s);
        pass(c, MASK, {&mask[0], &mask[1], &mask[2]}, N / 2, N / 2, {s.s});
        pass(c, MEAN, {&mean}, 1, 1, {s.s, tile.s, nullptr, mask[1].s});
        pass(c, FEAT, {&feat}, N, N, {s.s, tile.s, mean.s, mask[2].s});
        c->GenerateMips(feat.s);
        pass(c, START, {&start}, N, N, {nullptr, tile.s, feat.s, mask[1].s, mask[0].s});
        even(c, k, 1, 3.2f * U, 0.0010f, start, b1);
        even(c, k, 2, 9 * U, 0.0035f, b1, b2);
        pass(c, WIDE, {&w1[0], &w1[1]}, N / 4, N / 4, {nullptr, b2.s, nullptr, nullptr, start.s, mean.s});
        auto blur = [&](Pic *a, Pic *b, float r, bool across) {
            k.k[3] = r / 4;
            k.size[2] = across ? 4.f / N : 0;
            k.size[3] = across ? 0 : 4.f / N;
            put(c, k);
            pass(c, BLUR, {&b[0], &b[1], &b[2]}, N / 4, N / 4, {nullptr, a[0].s, a[1].s, a[2].s});
        };
        blur(w1, w2, 15 * U, true);
        blur(w2, w1, 15 * U, false);
        blur(w1, w3, 21 * U, true);
        blur(w3, w2, 21 * U, false);
        k.k[3] = 0;
        put(c, k);
        pass(c, GAIN, {&gain}, N, N, {s.s, tile.s, mean.s, start.s, b1.s, b2.s, w1[0].s, w2[1].s, mask[1].s, mask[2].s});
        pass(c, BEND, {&bend}, N / 4, N / 4, {s.s});
        c->CopySubresourceRegion(copy.t, 0, 0, 0, 0, t, 0, nullptr);
        k.k[3] = (float)test;
        k.size[2] = men ? 1.f : 0.f; // else a man's face stays as it is
        k.size[3] = 0;
        put(c, k);
        pass(c, LAY, {}, w, h, {s.s, copy.s, gain.s, bend.s}, target);
        if (!told[i]) { const D3D11_BOX b = {0, 0, 0, 128, 1, 1}; c->CopySubresourceRegion(tell[i], 0, 0, 0, 0, s.b, 0, &b); told[i] = true; }
    }
    release(t);
}
