// SPDX-License-Identifier: GPL-3.0-only
// 12-15 tests (PKAPP_GAMELINK=1, a window chosen as the input): the game's own presented pictures, handed over by the game link
// plugin (E:\프쑥\게임연동, REFramework) through shared textures on the same graphics card, instead of capturing the window.
// The plugin copies each presented picture on the game's queue and says which slot is new (shared memory + event); this side
// marks the slot as being read, hands it to the frame device (copied there at once, as a window picture is) and frees it.
#include "screen.h"
#include "video.h"
#include <d3d11_1.h>
#include <algorithm>

namespace
{
const int GLN = 6;
struct GLShared // the same layout as in the plugin (pk_game.cpp)
{
    uint32_t magic, version, w, h, format, gen;
    volatile LONG seq, slot;
    LONGLONG qpc[GLN];
    volatile LONG busy[GLN];
    LONGLONG freq;
    volatile LONG sent, skipped;
    volatile LONG hud[GLN]; // 1: the picture has no HUD, the HUD is in the second texture (colour multiplied by alpha)
    volatile LONG hud_sent, ui_srgb;
};
const uint32_t kMagic = 0x4C474B50; // "PKGL"
template <class T> void out_(T *&p) { if (p) { p->Release(); p = nullptr; } }
} // namespace

void gamelink_loop(volatile LONG *stop, CaptureSink *sink, void (*set_format)(void *, const VideoFormat &), void *self)
{
    HANDLE map = nullptr, ev = nullptr;
    GLShared *s = nullptr;
    ID3D11Texture2D *tex[GLN] = {}, *ui[GLN] = {};
    uint32_t gen = 0;
    int hud_n = 0;
    LONG seen = 0;
    double gaps[32] = {};
    int gap_n = 0;
    LONGLONG last = 0, sent_alive = 0, said_at = 0;
    int got_n = 0, said = 0;
    double age_sum = 0;
    logf("game link: waiting for the game");
    while (!*stop)
    {
        if (!s)
        {
            map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Local\\PeussokGameLink");
            if (!map) { Sleep(300); continue; }
            s = (GLShared *)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(GLShared));
            ev = OpenEventW(SYNCHRONIZE, FALSE, L"Local\\PeussokGameLinkNew");
            if (!s) { CloseHandle(map); map = nullptr; Sleep(300); continue; }
            seen = s->seq;
            logf("game link: connected%s", ev ? "" : " (no event, polled)");
        }
        if (ev) WaitForSingleObject(ev, 100);
        else Sleep(2);
        if (s->magic != kMagic || s->version != 3) { if (s->magic == kMagic && said++ < 3) logf("game link: plugin version %u, 3 needed", s->version); continue; }
        LONG q = s->seq;
        if (q == seen)
        {
            if (last && ms_of(qpc() - sent_alive) > 250) { sink->on_alive(qpc()); sent_alive = qpc(); }
            continue;
        }
        seen = q;
        ID3D11Device *dev = video_device();
        if (!dev) continue;
        if (s->gen != gen || !tex[0])
        {
            for (auto &t : tex) out_(t);
            for (auto &t : ui) out_(t);
            gen = s->gen;
            ID3D11Device1 *d1 = nullptr;
            bool ok = SUCCEEDED(dev->QueryInterface(__uuidof(ID3D11Device1), (void **)&d1));
            for (int i = 0; ok && i < GLN; i++)
            {
                wchar_t nm[64];
                swprintf(nm, 64, L"Local\\PeussokGL_%u_%d", gen, i);
                HRESULT hr = d1->OpenSharedResourceByName(nm, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, __uuidof(ID3D11Texture2D), (void **)&tex[i]);
                swprintf(nm, 64, L"Local\\PeussokGLU_%u_%d", gen, i);
                if (SUCCEEDED(hr)) hr = d1->OpenSharedResourceByName(nm, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, __uuidof(ID3D11Texture2D), (void **)&ui[i]);
                if (FAILED(hr)) { ok = false; if (said++ < 5) logf("game link: open %d failed 0x%08lx", i, (unsigned long)hr); }
            }
            out_(d1);
            if (!ok) { for (auto &t : tex) out_(t); Sleep(300); continue; }
            logf("game link: %ux%u format %u, generation %u", s->w, s->h, s->format, gen);
            gap_n = 0;
        }
        int k = std::min<LONG>(std::max<LONG>((LONG)s->slot, 0), GLN - 1);
        InterlockedExchange(&s->busy[k], 1);
        LONGLONG when = s->qpc[k]; // the game presented it then (the same clock)
        LONGLONG got = qpc();
        if (last && when > last) { double g = ms_of(when - last); if (g > 2 && g < 200) gaps[gap_n++ & 31] = g; }
        last = when;
        double fps = 60;
        if (gap_n >= 8)
        {
            int n = std::min(gap_n, 32);
            double v[32];
            std::copy(gaps, gaps + n, v);
            std::nth_element(v, v + n / 2, v + n);
            fps = 1000.0 / v[n / 2];
            for (double r : {24.0, 30.0, 50.0, 60.0, 72.0, 90.0, 120.0, 144.0, 165.0, 240.0})
                if (fabs(fps / r - 1) < 0.06) { fps = r; break; }
        }
        VideoFormat v;
        v.pixel = Pixel::bgra;
        v.w = (int)s->w & ~7;
        v.h = (int)s->h & ~1;
        v.fps = fps;
        v.full = true;
        v.white = s->format == DXGI_FORMAT_B8G8R8A8_UNORM ? 0.f : -1.f; // another format (10-bit): made BGRA8 first (hdrcap.cpp)
        set_format(self, v);
        D3D11_BOX box = {0, 0, 0, (UINT)v.w, (UINT)v.h, 1};
        const bool apart = s->hud[k] != 0;
        video_link_hud(apart ? ui[k] : nullptr, box, when, s->ui_srgb != 0);
        hud_n += apart;
        sink->on_texture(tex[k], box, v, when);
        InterlockedExchange(&s->busy[k], 0);
        sent_alive = qpc();
        got_n++;
        age_sum += ms_of(got - when);
        static const bool diag = GetEnvironmentVariableW(L"PKAPP_GLDIAG", nullptr, 0) > 0;
        if (diag) logf("gldiag link present->here %.2f t %.3f", ms_of(got - when), ms_of(when));
        if (ms_of(qpc() - said_at) > 5000)
        {
            if (said_at) logf("stats game link pictures=%d (%.1f/s) game->here %.2f ms, HUD apart %d, game sent %ld, skipped there %ld", got_n, got_n / std::max(0.001, ms_of(qpc() - said_at) / 1000), age_sum / std::max(1, got_n), hud_n, s->sent, s->skipped);
            got_n = hud_n = 0;
            age_sum = 0;
            said_at = qpc();
        }
    }
    video_link_hud(nullptr, D3D11_BOX{}, 0, false);
    for (auto &t : tex) out_(t);
    for (auto &t : ui) out_(t);
    if (s) UnmapViewOfFile(s);
    if (map) CloseHandle(map);
    if (ev) CloseHandle(ev);
}

// Tests (PKAPP_GLDIAG=1, the window captured, the plugin's link on): which presented picture of the game is this captured one?
// A strip of it is compared with the four shared pictures; the one that fits says when the game presented it.
void gamelink_identify(ID3D11Texture2D *t, int x0, int y0, int w, int h, LONGLONG composed, LONGLONG got)
{
    static GLShared *s = nullptr;
    static ID3D11Texture2D *tex[GLN] = {}, *rd_w = nullptr, *rd_g = nullptr;
    static uint32_t gen = 0;
    ID3D11Device *dev = video_device();
    if (!dev || !t) return;
    if (!s)
    {
        HANDLE m = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Local\\PeussokGameLink");
        if (!m) return;
        s = (GLShared *)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(GLShared));
        CloseHandle(m);
        if (!s) return;
    }
    const UINT W = 640, H = 64;
    if ((int)s->w != w || (int)s->h != h) { static int n; if (n++ < 3) logf("gldiag: sizes differ, game %ux%u window %dx%d", s->w, s->h, w, h); return; }
    if (s->gen != gen || !tex[0])
    {
        for (auto &x : tex) out_(x);
        out_(rd_w); out_(rd_g);
        gen = s->gen;
        ID3D11Device1 *d1 = nullptr;
        if (FAILED(dev->QueryInterface(__uuidof(ID3D11Device1), (void **)&d1))) return;
        for (int i = 0; i < GLN; i++)
        {
            wchar_t nm[64];
            swprintf(nm, 64, L"Local\\PeussokGL_%u_%d", gen, i);
            d1->OpenSharedResourceByName(nm, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, __uuidof(ID3D11Texture2D), (void **)&tex[i]);
        }
        out_(d1);
        D3D11_TEXTURE2D_DESC d{};
        t->GetDesc(&d);
        d.Width = W; d.Height = H; d.MipLevels = d.ArraySize = 1; d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
        dev->CreateTexture2D(&d, nullptr, &rd_w);
        d.Height = H * GLN; d.Format = (DXGI_FORMAT)s->format;
        dev->CreateTexture2D(&d, nullptr, &rd_g);
        logf("gldiag: window format and game format %u, %s", s->format, rd_w && rd_g && tex[GLN - 1] ? "ready" : "failed");
    }
    if (!rd_w || !rd_g || !tex[GLN - 1] || s->format != DXGI_FORMAT_R10G10B10A2_UNORM) return;
    ID3D11DeviceContext *c = nullptr;
    dev->GetImmediateContext(&c);
    const UINT px = (w - W) / 2, py = h / 3;
    LONGLONG q[GLN];
    for (int i = 0; i < GLN; i++) q[i] = s->qpc[i];
    D3D11_BOX b = {x0 + px, y0 + py, 0, x0 + px + W, y0 + py + H, 1}, g = {px, py, 0, px + W, py + H, 1};
    c->CopySubresourceRegion(rd_w, 0, 0, 0, 0, t, 0, &b);
    for (UINT i = 0; i < GLN; i++) c->CopySubresourceRegion(rd_g, 0, 0, i * H, 0, tex[i], 0, &g);
    D3D11_MAPPED_SUBRESOURCE a{}, e{};
    if (SUCCEEDED(c->Map(rd_w, 0, D3D11_MAP_READ, 0, &a)))
    {
        if (SUCCEEDED(c->Map(rd_g, 0, D3D11_MAP_READ, 0, &e)))
        {
            double err[GLN] = {}, sgn[GLN] = {};
            for (UINT i = 0; i < GLN; i++)
            {
                for (UINT y = 0; y < H; y++)
                {
                    const uint8_t *pw = (const uint8_t *)a.pData + y * a.RowPitch;
                    const uint32_t *pg = (const uint32_t *)((const uint8_t *)e.pData + (i * H + y) * e.RowPitch);
                    for (UINT x = 0; x < W; x++)
                    {
                        const double f = 255.0 / 1023.0;
                        double dr = pw[x * 4 + 2] - (pg[x] & 1023) * f, dg = pw[x * 4 + 1] - ((pg[x] >> 10) & 1023) * f, db = pw[x * 4] - ((pg[x] >> 20) & 1023) * f;
                        err[i] += fabs(dr) + fabs(dg) + fabs(db);
                        sgn[i] += dr + dg + db;
                    }
                }
                err[i] /= W * H * 3.0; sgn[i] /= W * H * 3.0;
            }
            c->Unmap(rd_g, 0);
            int k = 0;
            for (int i = 1; i < GLN; i++) if (err[i] < err[k]) k = i;
            double next = 1e9;
            for (int i = 0; i < GLN; i++) if (i != k) next = std::min(next, err[i]);
            if (s->qpc[k] == q[k]) logf("gldiag id present->composed %.2f present->here %.2f err %.3f next %.3f sign %+.3f t %.3f", ms_of(composed - q[k]), ms_of(got - q[k]), err[k], next, sgn[k], ms_of(q[k]));
        }
        c->Unmap(rd_w, 0);
    }
    c->Release();
}
