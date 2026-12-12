// SPDX-License-Identifier: GPL-3.0-only
#include "bench.h"
#include <memory>
#include "sys.h"
#include "video.h"
#include "nr.h"
#include <algorithm>
#include <avrt.h>
#include <cmath>
#include <wincodec.h>

const int bench_w[BENCH_SIZES] = {1920, 2560, 3840}, bench_h[BENCH_SIZES] = {1080, 1440, 2160};
BenchResult bench_result;
volatile LONG bench_nr;
volatile LONG bench_running, bench_done, bench_steps, bench_model_now = -1, bench_size_now;
static volatile LONG cancel;
static HANDLE thread;
static bool full_run;
static struct { LONG model, mult, flow, on, nr, vfg_q; } kept;

const wchar_t *bench_size_name(int i) { return i == 0 ? L"1080p" : i == 1 ? L"1440p" : L"4K"; }

// ---- the test picture ----
// A textured background that pans, discs that move against it, and a fixed HUD. 16 pictures that repeat without a seam.
enum { LOOP = 16 };
static std::vector<uint8_t> picture[LOOP];
static int loop_n = LOOP; // pictures there are
static bool from_game;
// Pictures of a game instead, when the person has put them there: bench\game.nv12 beside the program or in the data folder, one 3840x2160
// NV12 picture after the other. They are run forwards and back, so that there is no jump.
static FILE *game_file()
{
    for (const std::wstring &d : {exe_dir(), data_dir()})
        if (FILE *f = _wfopen((d + L"\\bench\\game.nv12").c_str(), L"rb")) return f;
    return nullptr;
}
// 1.0.4 (12-03): pictures of a game that come with the program, bench\game-01.jpg ... game-16.jpg (3840x2160, a fast camera turn in
// GTA 6 recorded from a PS5). The drawn picture moved slowly and evenly: VFG 4K made a picture in 2.7 ms there and 3.5 ms in the game.
static bool jpg_nv12(IWICImagingFactory *wic, const std::wstring &path, std::vector<uint8_t> &out, int gw, int gh)
{
    IWICBitmapDecoder *dec = nullptr;
    IWICBitmapFrameDecode *fr = nullptr;
    IWICBitmapScaler *sc = nullptr;
    IWICFormatConverter *cv = nullptr;
    UINT iw = 0, ih = 0;
    bool ok = false;
    std::vector<uint8_t> bgra((size_t)gw * gh * 4);
    if (SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) && SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(fr->GetSize(&iw, &ih)) && iw && ih &&
        SUCCEEDED(wic->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(fr, (UINT)gw, (UINT)gh, WICBitmapInterpolationModeFant)) && SUCCEEDED(wic->CreateFormatConverter(&cv)) &&
        SUCCEEDED(cv->Initialize(sc, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(cv->CopyPixels(nullptr, (UINT)gw * 4, (UINT)bgra.size(), bgra.data())))
    {
        // BT.709, limited range, as a capture card sends it
        out.resize((size_t)gw * gh * 3 / 2);
        uint8_t *y = out.data(), *uv = y + (size_t)gw * gh;
        for (int j = 0; j < gh; j++)
            for (int i = 0; i < gw; i++)
            {
                const uint8_t *p = &bgra[((size_t)j * gw + i) * 4];
                y[(size_t)j * gw + i] = (uint8_t)(16.5 + (0.2126 * p[2] + 0.7152 * p[1] + 0.0722 * p[0]) * 219.0 / 255.0);
            }
        for (int j = 0; j < gh / 2; j++)
            for (int i = 0; i < gw / 2; i++)
            {
                double r = 0, g = 0, b = 0;
                for (int dy = 0; dy < 2; dy++)
                    for (int dx = 0; dx < 2; dx++)
                    {
                        const uint8_t *p = &bgra[((size_t)(2 * j + dy) * gw + 2 * i + dx) * 4];
                        b += p[0]; g += p[1]; r += p[2];
                    }
                r /= 4; g /= 4; b /= 4;
                uv[(size_t)j * gw + 2 * i] = (uint8_t)std::min(240.0, std::max(16.0, 128.5 + (-0.1146 * r - 0.3854 * g + 0.5 * b) * 224.0 / 255.0));
                uv[(size_t)j * gw + 2 * i + 1] = (uint8_t)std::min(240.0, std::max(16.0, 128.5 + (0.5 * r - 0.4542 * g - 0.0458 * b) * 224.0 / 255.0));
            }
        ok = true;
    }
    if (cv) cv->Release();
    if (sc) sc->Release();
    if (fr) fr->Release();
    if (dec) dec->Release();
    return ok;
}
static bool game_pictures(int w, int h)
{
    const int gw = 3840, gh = 2160;
    static std::vector<uint8_t> jpg[LOOP]; // decoded once, for every size
    static int jpg_n = -1;
    if (jpg_n < 0)
    {
        jpg_n = 0;
        IWICImagingFactory *wic = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
        {
            for (const std::wstring &d : {exe_dir(), data_dir()})
            {
                for (int k = 0; k < LOOP; k++)
                {
                    wchar_t name[40];
                    swprintf(name, 40, L"\\bench\\game-%02d.jpg", k + 1);
                    if (!jpg_nv12(wic, d + name, jpg[jpg_n], gw, gh)) break;
                    jpg_n++;
                }
                if (jpg_n >= 4) break;
                jpg_n = 0;
            }
            wic->Release();
        }
        logf("bench: %d game pictures", jpg_n);
    }
    FILE *f = jpg_n >= 4 ? nullptr : game_file();
    if (!f && jpg_n < 4) return false;
    std::vector<uint8_t> big((size_t)gw * gh * 3 / 2);
    int n = 0;
    for (; n < LOOP && (f ? fread(big.data(), 1, big.size(), f) == big.size() : n < jpg_n && (big = jpg[n], true)); n++)
    {
        auto &p = picture[n];
        p.resize((size_t)w * h * 3 / 2);
        if (w == gw && h == gh) { p = big; continue; }
        auto shrink = [&](const uint8_t *from, int fw, int fh, uint8_t *to, int tw, int th, int step) { // mean of what each pixel covers
            for (int y = 0; y < th; y++)
            {
                int y0 = y * fh / th, y1 = std::max(y0 + 1, (y + 1) * fh / th);
                for (int x = 0; x < tw; x++)
                {
                    int x0 = x * fw / tw, x1 = std::max(x0 + 1, (x + 1) * fw / tw);
                    for (int k = 0; k < step; k++)
                    {
                        int sum = 0;
                        for (int j = y0; j < y1; j++) for (int i = x0; i < x1; i++) sum += from[((size_t)j * fw + i) * step + k];
                        to[((size_t)y * tw + x) * step + k] = (uint8_t)(sum / ((y1 - y0) * (x1 - x0)));
                    }
                }
            }
        };
        shrink(big.data(), gw, gh, p.data(), w, h, 1);
        shrink(&big[(size_t)gw * gh], gw / 2, gh / 2, &p[(size_t)w * h], w / 2, h / 2, 2);
    }
    if (f) fclose(f);
    if (n < 4) return false;
    loop_n = n;
    return true;
}
static void draw_pictures(int w, int h)
{
    from_game = game_pictures(w, h);
    if (from_game) return;
    loop_n = LOOP;
    const int pan = w / 160 * 2, period = pan * LOOP; // texture period in x
    std::vector<uint8_t> tile((size_t)period * h);
    unsigned seed = 12345;
    std::vector<float> grid;
    auto noise = [&](int cell, float gain) { // smooth noise, periodic in x
        int gw = std::max(1, period / cell), gh = h / cell + 2;
        grid.resize((size_t)gw * gh);
        for (auto &g : grid) { seed = seed * 1664525u + 1013904223u; g = (float)(seed >> 24) / 255.f - 0.5f; }
        for (int y = 0; y < h; y++)
            for (int x = 0; x < period; x++)
            {
                float fx = (float)x * (float)gw / (float)period, fy = (float)y / (float)cell;
                int ix = (int)fx, iy = (int)fy;
                float ax = fx - (float)ix, ay = fy - (float)iy;
                float a = grid[(size_t)iy * gw + ix % gw], b = grid[(size_t)iy * gw + (ix + 1) % gw], c = grid[(size_t)(iy + 1) * gw + ix % gw], d = grid[(size_t)(iy + 1) * gw + (ix + 1) % gw];
                float v = (a + (b - a) * ax) * (1 - ay) + (c + (d - c) * ax) * ay;
                uint8_t &t = tile[(size_t)y * period + x];
                t = (uint8_t)std::min(225.f, std::max(20.f, (float)t + v * gain));
            }
    };
    std::fill(tile.begin(), tile.end(), (uint8_t)105);
    noise(h / 9, 120);
    noise(h / 36, 60);
    noise(h / 180 + 1, 26);
    for (int i = 0; i < LOOP; i++)
    {
        auto &p = picture[i];
        p.resize((size_t)w * h * 3 / 2);
        int shift = pan * i;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w;)
            {
                int tx = (x + shift) % period, n = std::min(period - tx, w - x);
                memcpy(&p[(size_t)y * w + x], &tile[(size_t)y * period + tx], (size_t)n);
                x += n;
            }
        uint8_t *uv = &p[(size_t)w * h];
        for (int y = 0; y < h / 2; y++)
            for (int x = 0; x < w / 2; x++)
            {
                uv[(size_t)y * w + x * 2] = (uint8_t)(128 + 18 * y / (h / 2));
                uv[(size_t)y * w + x * 2 + 1] = (uint8_t)(128 - 14 * x / (w / 2));
            }
        // discs on a circle path, one turn per loop
        for (int k = 0; k < 5; k++)
        {
            double a = 6.2831853 * ((double)i / LOOP + k / 5.0), rr = h * 0.06;
            int cx = (int)(w * (0.15 + 0.175 * k) + cos(a) * h * 0.03), cy = (int)(h * 0.52 + sin(a) * h * 0.04);
            for (int y = std::max(0, (int)(cy - rr)); y < std::min(h, (int)(cy + rr)); y++)
            {
                double dy = y - cy, s = rr * rr - dy * dy;
                if (s <= 0) continue;
                int half = (int)sqrt(s), x0 = std::max(0, cx - half), x1 = std::min(w, cx + half);
                memset(&p[(size_t)y * w + x0], 60 + 35 * k, (size_t)(x1 - x0));
            }
        }
        // a HUD that never moves
        for (int y = h / 24; y < h / 24 + h / 40; y++) memset(&p[(size_t)y * w + w / 24], 210, (size_t)(w / 6));
        for (int y = h - h / 10; y < h - h / 14; y++) memset(&p[(size_t)y * w + w - w / 5], 40, (size_t)(w / 6));
    }
}

// ---- measuring ----
static float pick(std::vector<float> v, double q)
{
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, (size_t)((double)v.size() * q))];
}
// Feeds pictures for a while; returns false when cancelled.
static int feed_at, feed_step = 1;
static double feed_hz = 60; // 12-11: the DLSS 5 part also feeds a 30 fps game
static LONGLONG feed_next;
static void feed_one(const VideoFormat &f)
{
    LONGLONG step = ticks_of(1000.0 / feed_hz), now = qpc();
    if (feed_next < now - 3 * step || feed_next > now + 3 * step) feed_next = now;
    wait_until(feed_next);
    feed_next += step;
    if (feed_at >= loop_n) feed_at = 0;
    auto &p = picture[feed_at];
    if (from_game) // forwards and back
    {
        if (feed_at + feed_step < 0 || feed_at + feed_step >= loop_n) feed_step = -feed_step;
        feed_at += feed_step;
    }
    else feed_at = (feed_at + 1) % LOOP;
    video_on_picture(p.data(), p.size(), f, qpc());
}
static bool measure(const VideoFormat &f, int frames, BenchCell &c)
{
    for (int i = 0; i < 24 && !cancel; i++) feed_one(f); // clocks and averages settle
    video_bench(true);
    LONG64 made = num.made_count, sources = num.sources, skipped = num.skipped;
    for (int i = 0; i < frames && !cancel; i++) feed_one(f);
    Sleep(20);
    std::vector<float> ready, gen, total;
    video_bench_read(ready, gen, total);
    video_bench(false);
    c.frames = (int)(num.sources - sources);
    c.missed = std::max(0, c.frames - (int)(num.made_count - made));
    c.skipped = (int)(num.skipped - skipped);
    c.ready = pick(ready, 0.5);
    c.gen = pick(gen, 0.5);
    c.gen95 = pick(gen, 0.95);
    c.made = pick(total, 0.5);
    c.made95 = pick(total, 0.95);
    // 12-12 (user: "안 됨은? 뭐야"): an engine that ran but made only a picture or two (VFG high at a low clock: 179 of 180 lost)
    // said "not possible" as if it could not open; it is too slow, so it says so ("불가")
    c.state = gen.size() > 5 || (!gen.empty() && c.frames > 0) ? 1 : 2;
    return !cancel;
}
static void derive(const ModelInfo &m, BenchCell &c)
{
    if (c.state != 1) return;
    // 1.0.4 (12-03): a made picture measured at 2x (VFG 4K: 2.72 ms) takes longer when three are made one after the other at 60 fps
    // (5.2 ms in a game): the benchmark said 4x and 4x dropped 1314 pictures. The time at the multiplier really tried is used, and at
    // 60 fps the multiplier is the largest one that was really run without the engine falling behind.
    const double g = c.gen_multi > c.gen95 ? c.gen_multi : c.gen95;
    // 12-12 (user, 120 fps tab: "2배는 안되는데 3배는 돼고"): the first made picture of an original was also charged the time of one
    // picture of a 4x run (gen_multi, several made back to back), so a 3.4 ms engine "could not" make 2x at 120 fps while a slightly
    // faster one made 3x, and a second run flipped cells. At 2x one picture is made per original: its own time (gen95); only the
    // pictures after it cost the back-to-back time.
    auto mult = [&](double source) { // all made pictures of one original must be ready before the next original arrives
        double room = 0.85 * 1000.0 / source - (c.made95 - c.gen95);
        if (c.gen95 <= 0 || room < c.gen95) return 1;
        int n = 1 + (g > 0 ? (int)((room - c.gen95) / g) : 0);
        return std::min(1 + n, m.multi ? 4 : 2);
    };
    c.mult60 = c.tried ? c.tried : mult(60);
    c.mult30 = std::max(c.mult60, mult(30));
    c.mult120 = std::min(c.mult60, mult(120));
    // 12-11 (3070, 17th run): VFG high made one picture in 37 ms and lost 158 of 180, yet its multiplier run (which made no picture
    // it timed: gen 0) passed 4x, and "use these settings" chose VFG high 4x: no picture made at all in the game. A multiplier is
    // never more than the typical time of one picture allows, and an engine that lost most pictures makes none.
    auto cap = [&](double source) { return c.missed * 2 > c.frames || c.gen <= 0 ? 1 : std::max(1, 1 + (int)(0.85 * 1000.0 / source / c.gen)); };
    c.mult60 = std::min(c.mult60, cap(60));
    c.mult30 = std::min(c.mult30, cap(30));
    c.mult120 = std::min(c.mult120, cap(120));
    c.max_fps = c.gen > 0 ? 1000.f / c.gen : 0;
    c.latency = m.family == FAMILY_EXTRA ? c.ready + 0.3f : c.made + 0.1f + 0.25f * 16.667f;
}
int bench_recommended_size(const BenchResult &r, int model)
{
    for (int i = BENCH_SIZES - 1; i >= 0; i--)
        if (r.cell[model][i].state == 1 && r.cell[model][i].mult60 >= 2) return i;
    return -1;
}
static void conclude(BenchResult &r)
{
    // Score: how many pictures a second FSR 3 and RIFE 4.6 (they run on every maker's card) can make, over the sizes measured.
    double log_sum = 0;
    int n = 0;
    for (int m = 0; m < r.models; m++)
        if (r.model_id[m] == 5 || r.model_id[m] == 0)
            for (int s = 0; s < BENCH_SIZES; s++)
                if (r.cell[m][s].state == 1 && r.cell[m][s].max_fps > 0)
                {
                    float f = r.cell[m][s].max_fps / (r.cell[m][s].flow == 2 ? 2.f : r.cell[m][s].flow == 3 ? 3.f : 1.f); // a smaller motion size is easier
                    log_sum += log(f * (s == 2 ? 4.0 : s == 1 ? 1.78 : 1.0));
                    n++;
                }
    r.score = n ? (int)(exp(log_sum / n) * 2 + 0.5) : 0;
    // Recommended: the best picture that makes 2x at the largest size, with at most 15 ms; fastest: the shortest latency there.
    int top = r.monitor_h >= 2100 ? 2 : r.monitor_h >= 1400 ? 1 : 0;
    r.best_model = r.fast_model = -1;
    for (int s = top; s >= 0 && r.best_model < 0; s--)
        for (int m = 0; m < r.models; m++)
        {
            const BenchCell &c = r.cell[m][s];
            if (c.state != 1 || c.mult60 < 2 || c.missed * 10 > c.frames) continue;
            const ModelInfo *i = model_by_id(r.model_id[m]);
            if (c.latency <= 15 && (r.best_model < 0 || i->quality > model_by_id(r.model_id[r.best_model])->quality)) { r.best_model = m; r.best_size = s; }
            if (i->family != FAMILY_EXTRA && (r.fast_model < 0 || c.latency < r.cell[r.fast_model][s].latency)) r.fast_model = m;
        }
    if (r.best_model >= 0)
    {
        int cap = r.monitor_hz > 0 ? std::max(2, r.monitor_hz / 60) : 4;
        r.best_mult = std::min(r.cell[r.best_model][r.best_size].mult60, cap);
    }
}

// 12-11 (user: VFG and DLSS FG showed "not possible" at 18 ms everywhere; then "높음 보통 낮음 사용자가 고를 수 있으니 벤치마크도
//그 설정에 맞게"): VFG is measured at each quality the user can choose. High is a fixed-size model (about 10 ms a picture at any
// size on a 5080, 37-40 ms at 1080p on a 3070). The VFG row and the VFG beside DLSS FG: medium; extra rows: high and low.
static LONG vfg_bench_q = 1;
int video_engine_vfgq(); // video.cpp
static void vfg_for(int model, int mult) { (void)model; (void)mult; InterlockedExchange(&tune.vfg_q, vfg_bench_q); }
static int vfg_rows() { return nvidia_rtx() && vfg_installed() ? 2 : 0; }
// 12-11: the highest NVIDIA VFG quality that made multiplier m at this size for a game of fps (high, medium = the VFG row, low)
int bench_vfg_best_q(const BenchResult &r, int size, int fps, int m)
{
    auto has = [&](const BenchCell &c) { return c.state == 1 && (fps == 30 ? c.mult30 : fps == 120 ? c.mult120 : c.mult60) >= m; };
    if (has(r.vfg_q[0][size])) return 2;
    for (int i = 0; i < r.models; i++) if (r.model_id[i] == 9 && has(r.cell[i][size])) return 1;
    return has(r.vfg_q[1][size]) ? 0 : 1;
}
const wchar_t *bench_vfg_q_name(int q) { return q == 2 ? tr(L"높음", L"high") : q == 1 ? tr(L"보통", L"medium") : tr(L"낮음", L"low"); }
bool bench_nr_possible() { return nr_built() && nr_there() > 0 && nvidia_rtx(); }
// 12-11 (user): DLSS 5 on the real path with the model in use (or the best one measured here) and the DLSS 5 settings in use.
static void nr_test(BenchResult &r, int s, VideoFormat f, int frames)
{
    BenchNr &n = r.nr[s];
    int mi = -1;
    for (int m = 0; m < r.models; m++)
        if (r.model_id[m] == kept.model && r.cell[m][s].state == 1) mi = m;
    for (int m = 0; m < r.models && mi < 0; m++)
        if (r.model_id[m] == 9 && r.cell[m][s].state == 1) mi = m;
    for (int m = 0; m < r.models; m++)
        if (mi < 0 && r.cell[m][s].state == 1) mi = m;
    if (mi < 0) { n.state = 2; return; }
    r.nr_model = models[mi].id;
    r.nr_size = (int)tune.nr_size;
    r.nr_layers = (int)tune.nr_layers;
    tune.model = models[mi].id;
    tune.flow = models[mi].family == FAMILY_RIFE ? r.cell[mi][s].flow : 0;
    tune.mult = 2;
    vfg_bench_q = kept.vfg_q >= 0 && kept.vfg_q <= 2 ? kept.vfg_q : 1; // the quality in use (automatic: medium)
    vfg_for(tune.model, 2);
    tune.nr = 1;
    InterlockedExchange(&bench_nr, 1);
    ULONGLONG begin = GetTickCount64(), ready_at = 0;
    bool ok = false;
    while (!cancel && GetTickCount64() - begin < 30000)
    {
        feed_one(f);
        const bool there = num.engine_state == 2 && num.engine_model == models[mi].id && num.engine_w == f.w && num.engine_h == f.h && nr_ms() > 0;
        if (!there) { ready_at = 0; continue; }
        if (!ready_at) ready_at = GetTickCount64();
        if (GetTickCount64() - ready_at > 1500) { ok = true; break; } // its times settle
        if (!video_nr_error().empty() && GetTickCount64() - begin > 3000) break;
    }
    if (!ok) logf("bench: DLSS 5 %dx%d not possible: %s", f.w, f.h, video_nr_error().c_str());
    for (int fps : {30, 60})
    {
        if (!ok || cancel) break;
        f.fps = fps;
        feed_hz = fps;
        const int top = !models[mi].multi ? 2 : std::max(2, std::min(4, r.monitor_hz > 0 ? r.monitor_hz / fps : 4));
        int best = 1;
        for (int x = top; x >= 2 && !cancel; x--)
        {
            tune.mult = x;
            vfg_for(tune.model, x);
            for (int i = 0; i < fps * 2 && !cancel; i++) feed_one(f); // the made pictures of this multiplier settle
            BenchCell t;
            const LONG64 dropped = num.dropped;
            if (!measure(f, std::max(frames, fps * 4), t)) break;
            const int lost = (int)(num.dropped - dropped);
            const bool kept_up = t.state == 1 && t.skipped * 12 <= t.frames && lost * 12 <= t.frames * (x - 1) && video_mult_now() >= x;
            logf("bench: DLSS 5 %ls %dx%d %d fps %dx: nr %.2f ms gen=%.2f/%.2f skipped=%d dropped=%d of %d -> %s", models[mi].name, f.w, f.h, fps, x, nr_ms(), t.gen, t.gen95, t.skipped, lost, t.frames, kept_up ? "kept up" : "not");
            if (kept_up) { best = x; break; }
        }
        (fps == 30 ? n.mult30 : n.mult60) = best;
    }
    n.ms = (float)nr_ms();
    n.state = ok && !cancel ? 1 : 2;
    tune.nr = kept.nr;
    InterlockedExchange(&bench_nr, 0);
    vfg_bench_q = 1;
    tune.mult = 2;
    feed_hz = 60;
}

static std::unique_ptr<BenchResult> finished;
static DWORD WINAPI bench_main(void *)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD k = 0;
    HANDLE av = AvSetMmThreadCharacteristicsW(L"Games", &k);
    BenchResult r;
    r.full = full_run;
    const SysInfo &si = sys_info();
    r.gpu = si.gpu;
    r.driver = si.driver;
    r.cpu = si.cpu;
    r.ram = si.ram;
    r.monitor_hz = (int)num.hz_mhz / 1000;
    r.monitor_h = (int)num.monitor_h;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t w[64];
    swprintf(w, 64, L"%04d-%02d-%02d %02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    r.when = w;
    r.models = model_count;
    for (int m = 0; m < model_count; m++)
    {
        r.model_id[m] = models[m].id;
        if (models[m].nvidia && !nvidia_rtx()) r.reason[m] = tr(L"NVIDIA RTX 전용", L"NVIDIA RTX only");
        else if (models[m].id == 9 && !vfg_installed()) r.reason[m] = tr(L"NVIDIA 파일 필요", L"Needs NVIDIA files");
    }
    tune.on = 1;
    tune.mult = 2;
    int frames = full_run ? 180 : 75;
    for (int s = 0; s < BENCH_SIZES && !cancel; s++)
    {
        if (!full_run && s == 1) { InterlockedAdd(&bench_done, model_count + vfg_rows()); continue; } // quick: 1080p and 4K
        InterlockedExchange(&bench_size_now, s);
        InterlockedExchange(&bench_model_now, -1);
        draw_pictures(bench_w[s], bench_h[s]);
        r.game = from_game;
        VideoFormat f;
        f.pixel = Pixel::nv12;
        f.w = bench_w[s];
        f.h = bench_h[s];
        f.fps = 60;
        auto one = [&](int m, BenchCell &c, const wchar_t *tag) {
        bool rife = models[m].family == FAMILY_RIFE;
        int first = models[m].id == 0 && f.h > 1300 ? 2 : 1; // what the program uses by itself
        tune.mult = 2;
        tune.flow = rife ? first : 0;
        tune.model = models[m].id;
        vfg_for(tune.model, 2);
        ULONGLONG begin = GetTickCount64();
        bool ok = false;
        while (!cancel && GetTickCount64() - begin < 25000)
        {
            feed_one(f);
            if (GetTickCount64() - begin < 150) continue;
            // 12-12 (quick run: VFG low 15.9 ms after high, 1.5 in the full run): the quality is part of it; only that changes between
            // the VFG rows, and the engine was taken as ready before it opened again
            if (num.engine_state == 2 && num.engine_model == models[m].id && num.engine_w == f.w && num.engine_h == f.h && (models[m].id != 9 || video_engine_vfgq() == vfg_bench_q)) { ok = true; break; }
            if (num.engine_state == -1 && GetTickCount64() - begin > 1500) break;
        }
        // 12-12 (quick run: VFG low 11 ms right after it opened, 2.1 ms a second later): a new engine's first pictures are slow; the
        // quick run's 75 pictures were mostly those. Warm it up for 0.75 s first.
        if (ok) for (int i = 0; i < 45 && !cancel; i++) feed_one(f);
        // 12-12 (3070 20th: the clock fell to 225-1560 of 1995 MHz between the lines; VFG 1080p was timed at 16.1 ms a picture, 4.1
        // right after the clock was up; user: "벤치마크는 최대 성능 확인해야"): the card is woken before each line and the line
        // waits for it (at most 2 s), then a few pictures more so the engine runs at that clock.
        if (ok && !cancel && gpu_wake_wait("benchmark line", 2000)) for (int i = 0; i < 15 && !cancel; i++) feed_one(f);
        if (!ok)
        {
            c.state = 2;
            std::string why = video_engine_error();
            logf("bench: %ls %dx%d not possible: %s", models[m].name, f.w, f.h, why.c_str());
        }
        else
            for (int level = first;; level++)
            {
                if (rife) { tune.flow = level; c.flow = level; for (int i = 0; i < 180 && !cancel && (i < 12 || num.flow != level); i++) feed_one(f); }
                if (!measure(f, frames, c)) break;
                // 12-12: slow while the clock was down again at the end: woken and timed once more
                if (c.state == 1 && c.made95 > 0.85 * 1000.0 / 60 && !cancel && gpu_wake_wait("benchmark line again", 2000))
                {
                    logf("bench: %ls %dx%d timed again at a raised clock (made %.2f/%.2f)", models[m].name, f.w, f.h, c.made, c.made95);
                    for (int i = 0; i < 15 && !cancel; i++) feed_one(f);
                    if (!measure(f, frames, c)) break;
                }
                if (!rife || level >= (f.h > 1300 ? 3 : 2) || (c.made95 < 0.85 * 1000.0 / 60 && c.missed * 10 < c.frames)) break;
            }
        // 12-12 (user: "VFG 높음 불가로 뜨는데 정상이야?"): an engine slower than a 60 fps original (VFG high on a 5080: 18 ms) was
        // timed only while 60 pictures a second came in: they piled up (81 of 180 lost, 95% 33 ms) and the 30 fps tab said "not
        // possible", though a 30 fps game at 2x keeps up (59.7 fps). Such an engine is timed again with a 30 fps game.
        BenchCell at30;          // 12-12: the 30 fps timing, for the 30 fps tab only (60 fps keeps what it really did at 60)
        bool timed30 = false;
        if (ok && c.state == 1 && !cancel && c.gen > 0.85 * 1000.0 / 60)
        {
            BenchCell t = c;
            feed_hz = 30;
            for (int i = 0; i < 30 && !cancel; i++) feed_one(f); // what came at 60 fps is used up
            bool done = measure(f, frames / 2, t);
            feed_hz = 60;
            if (done && t.state == 1)
            {
                logf("bench: %ls%ls %dx%d at 30 fps: gen=%.2f/%.2f made=%.2f/%.2f missed=%d/%d (at 60 fps %.2f/%.2f, %d/%d)", models[m].name, tag, f.w, f.h, t.gen, t.gen95, t.made, t.made95, t.missed, t.frames, c.gen, c.gen95, c.missed, c.frames);
                at30 = t;
                timed30 = true;
            }
            for (int i = 0; i < 30 && !cancel; i++) feed_one(f);
        }
        // 1.0.4: 3x and 4x really run at 60 fps (the largest first); kept when fewer than one original in twelve came while the
        // engine was still busy with the made pictures of the one before
        if (ok && models[m].multi && c.state == 1 && !cancel)
            for (int x = 4; x >= 3 && !cancel; x--)
            {
                BenchCell t = c;
                tune.mult = x;
                vfg_for(tune.model, x);
                for (int i = 0; i < 60 && !cancel; i++) feed_one(f); // the made pictures of the larger multiplier settle
                if (!measure(f, std::max(frames, 120), t)) break;
                logf("bench: %ls%ls %dx%d %dx: gen=%.2f/%.2f skipped=%d/%d missed=%d", models[m].name, tag, f.w, f.h, x, t.gen, t.gen95, t.skipped, t.frames, t.missed); // 12-11: missed too (an engine that makes nothing skips nothing)
                if (t.skipped * 12 <= t.frames && t.missed * 12 <= t.frames && video_mult_now() >= x) { c.tried = x; c.gen_multi = t.gen95; break; }
            }
        tune.mult = 2;
        vfg_for(tune.model, 2);
        derive(models[m], c);
        if (timed30)
        {
            derive(models[m], at30);
            // made pictures a second: 3x at 30 fps is as many as 2x at 60 fps, which this engine did not keep up with
            c.mult30 = std::max(c.mult30, std::min(at30.mult30, c.mult60 >= 2 ? 4 : 2));
        }
        logf("bench: %ls%ls %dx%d state=%d ready=%.2f gen=%.2f/%.2f made=%.2f/%.2f missed=%d/%d flow=%d x60=%d x30=%d x120=%d", models[m].name, tag, f.w, f.h, c.state, c.ready, c.gen, c.gen95, c.made, c.made95, c.missed, c.frames, c.flow, c.mult60, c.mult30, c.mult120);
        };
        for (int m = 0; m < model_count && !cancel; m++)
        {
            InterlockedExchange(&bench_model_now, m);
            BenchCell &c = r.cell[m][s];
            if (!r.reason[m].empty()) { c.state = 2; InterlockedIncrement(&bench_done); continue; }
            one(m, c, L"");
            bench_result.cell[m][s] = c; // shown while it runs
            InterlockedIncrement(&bench_done);
        }
        for (int m = 0; m < model_count && !cancel; m++) // NVIDIA VFG high and low (the row above is medium)
        {
            if (models[m].id != 9) continue;
            if (r.cell[m][s].state != 1) { InterlockedAdd(&bench_done, 2); continue; } // the steps of the two rows
            for (int k = 0; k < 2 && !cancel; k++)
            {
                InterlockedExchange(&bench_model_now, -3 - k);
                vfg_bench_q = k == 0 ? 2 : 0;
                BenchCell &c = r.vfg_q[k][s];
                one(m, c, k == 0 ? L" high" : L" low");
                bench_result.vfg_q[k][s] = c;
                InterlockedIncrement(&bench_done);
            }
            vfg_bench_q = 1;
            tune.vfg_q = 1;
        }
        if (bench_nr_possible() && (full_run || s == 2) && !cancel) // quick: 4K only
        {
            InterlockedExchange(&bench_model_now, -2);
            nr_test(r, s, f, frames);
            bench_result.nr[s] = r.nr[s];
            bench_result.nr_model = r.nr_model;
            bench_result.nr_size = r.nr_size;
            bench_result.nr_layers = r.nr_layers;
            InterlockedIncrement(&bench_done);
        }
    }
    for (auto &p : picture) std::vector<uint8_t>().swap(p);
    if (!cancel)
    {
        conclude(r);
        r.valid = true;
        finished = std::make_unique<BenchResult>(r); // the window takes it over when this thread has ended
        FILE *out = _wfopen((data_dir() + L"\\benchmark.txt").c_str(), L"wb");
        if (out)
        {
            std::wstring text = bench_text(r);
            int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
            std::string u((size_t)std::max(1, n), 0);
            WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, &u[0], n, nullptr, nullptr);
            fputs("\xEF\xBB\xBF", out);
            fputs(u.c_str(), out);
            fclose(out);
        }
        out = _wfopen((data_dir() + L"\\benchmark.bin").c_str(), L"wb");
        if (out)
        {
            int head[8] = {5, r.models, (int)r.full | (int)r.game << 1, r.score, r.best_model, r.best_size, r.best_mult, r.fast_model};
            fwrite(head, sizeof head, 1, out);
            fwrite(r.model_id, sizeof r.model_id, 1, out);
            int mon[2] = {r.monitor_hz, r.monitor_h};
            fwrite(mon, sizeof mon, 1, out);
            fwrite(r.cell, sizeof r.cell, 1, out);
            auto put = [&](const std::wstring &s) { int n = (int)s.size(); fwrite(&n, sizeof n, 1, out); fwrite(s.data(), sizeof(wchar_t), s.size(), out); };
            put(r.when);
            put(r.gpu);
            put(r.driver);
            put(r.cpu);
            put(r.ram);
            for (auto &x : r.reason) put(x);
            int nh[3] = {r.nr_model, r.nr_size, r.nr_layers}; // 12-11: version 4
            fwrite(nh, sizeof nh, 1, out);
            fwrite(r.nr, sizeof r.nr, 1, out);
            fwrite(r.vfg_q, sizeof r.vfg_q, 1, out); // 12-11: version 5
            fclose(out);
        }
    }
    if (av) AvRevertMmThreadCharacteristics(av);
    tune.model = kept.model;
    tune.mult = kept.mult;
    tune.flow = kept.flow;
    tune.on = kept.on;
    tune.nr = kept.nr;
    tune.vfg_q = kept.vfg_q;
    InterlockedExchange(&bench_nr, 0);
    feed_hz = 60;
    InterlockedExchange(&bench_running, 0);
    return 0;
}
void bench_load()
{
    FILE *in = _wfopen((data_dir() + L"\\benchmark.bin").c_str(), L"rb");
    if (!in) return;
    BenchResult r;
    int head[8] = {}, mon[2] = {};
    bool ok = fread(head, sizeof head, 1, in) == 1 && (head[0] >= 3 && head[0] <= 5) && head[1] == model_count && fread(r.model_id, sizeof r.model_id, 1, in) == 1 && fread(mon, sizeof mon, 1, in) == 1 && fread(r.cell, sizeof r.cell, 1, in) == 1;
    auto take = [&](std::wstring &s) {
        int n = 0;
        ok = ok && fread(&n, sizeof n, 1, in) == 1 && n >= 0 && n < 500;
        if (!ok) return;
        s.resize((size_t)n);
        if (n) ok = fread(&s[0], sizeof(wchar_t), (size_t)n, in) == (size_t)n;
    };
    take(r.when);
    take(r.gpu);
    take(r.driver);
    take(r.cpu);
    take(r.ram);
    for (auto &x : r.reason) take(x);
    if (ok && head[0] >= 4)
    {
        int nh[3] = {};
        if (fread(nh, sizeof nh, 1, in) == 1 && fread(r.nr, sizeof r.nr, 1, in) == 1) { r.nr_model = nh[0]; r.nr_size = nh[1]; r.nr_layers = nh[2]; }
        else for (auto &x : r.nr) x = BenchNr();
    }
    if (ok && head[0] >= 5 && fread(r.vfg_q, sizeof r.vfg_q, 1, in) != 1)
        for (auto &k : r.vfg_q) for (auto &x : k) x = BenchCell();
    fclose(in);
    if (!ok) return;
    r.models = head[1];
    r.full = head[2] & 1;
    r.game = head[2] >> 1 & 1;
    r.score = head[3];
    r.best_model = head[4];
    r.best_size = head[5];
    r.best_mult = head[6];
    r.fast_model = head[7];
    r.monitor_hz = mon[0];
    r.monitor_h = mon[1];
    bool sane = r.best_model < r.models && r.fast_model < r.models && r.best_size < BENCH_SIZES;
    for (int m = 0; m < model_count; m++) sane = sane && r.model_id[m] == models[m].id;
    if (!sane) return;
    r.valid = true;
    bench_result = r;
}
static int fake_w, fake_h;
static DWORD WINAPI fake_main(void *)
{
    draw_pictures(fake_w, fake_h);
    VideoFormat f;
    f.pixel = Pixel::nv12;
    f.w = fake_w;
    f.h = fake_h;
    f.fps = 60;
    for (;;) feed_one(f);
}
void bench_fake(int w, int h)
{
    fake_w = w;
    fake_h = h;
    CreateThread(nullptr, 1 << 20, fake_main, nullptr, 0, nullptr);
}
void bench_start(bool full)
{
    if (bench_running) return;
    kept = {tune.model, tune.mult, tune.flow, tune.on, tune.nr, tune.vfg_q};
    full_run = full;
    cancel = 0;
    bench_result = BenchResult();
    bench_result.models = model_count;
    for (int m = 0; m < model_count; m++) bench_result.model_id[m] = models[m].id;
    bench_done = 0;
    bench_steps = (model_count + vfg_rows()) * BENCH_SIZES + (bench_nr_possible() ? (full ? BENCH_SIZES : 1) : 0);
    bench_model_now = -1;
    bench_size_now = 0;
    InterlockedExchange(&bench_running, 1);
    thread = CreateThread(nullptr, 1 << 20, bench_main, nullptr, 0, nullptr);
    if (!thread) bench_running = 0;
}
void bench_cancel() { InterlockedExchange(&cancel, 1); }
void bench_finish()
{
    if (!thread) return;
    WaitForSingleObject(thread, 30000);
    CloseHandle(thread);
    thread = nullptr;
    if (finished) { bench_result = *finished; finished.reset(); }
    if (!bench_result.valid) bench_load(); // cancelled: the earlier result again
}
std::wstring bench_text(const BenchResult &r)
{
    std::wstring o;
    wchar_t t[256];
    auto add = [&](const wchar_t *f, auto... a) { swprintf(t, 256, f, a...); o += t; };
    add(L"%ls %ls  %ls  %ls\r\n", app_name(), APP_VERSION, tr(L"벤치마크", L"benchmark"), r.when.c_str());
    add(L"%ls\r\n", r.game ? tr(L"테스트 영상  게임 녹화", L"Test picture  game recording") : tr(L"테스트 영상  합성 이미지", L"Test picture  drawn"));
    add(L"GPU  %ls (%ls)\r\nCPU  %ls\r\nRAM  %ls\r\n%ls  %d\r\n\r\n", r.gpu.c_str(), r.driver.c_str(), r.cpu.c_str(), r.ram.c_str(), tr(L"점수", L"Score"), r.score);
    for (int s = 0; s < BENCH_SIZES; s++)
    {
        bool any = false;
        for (int m = 0; m < r.models; m++) any = any || r.cell[m][s].state;
        if (!any) continue;
        add(L"[%ls]\r\n", bench_size_name(s));
        for (int m = 0; m < r.models; m++)
        {
            const BenchCell &c = r.cell[m][s];
            if (c.state == 1)
                add(tr(L"%-16ls 생성 시간 %.2f ms (95%% %.2f) · %.0f fps · 60fps %d배 · 30fps %d배 · 120fps %d배 · 예상 지연 %.1f ms · 실패 %d/%d%ls\r\n",
                       L"%-16ls made in %.2f ms (95%% %.2f) · %.0f a second · 60 fps %dx · 30 fps %dx · 120 fps %dx · latency %.1f ms · missed %d/%d%ls\r\n"),
                    model_by_id(r.model_id[m])->name, (double)c.gen, (double)c.gen95, (double)c.max_fps, c.mult60, c.mult30, c.mult120, (double)c.latency, c.missed, c.frames, c.flow == 2 ? L" · 1/4" : c.flow == 3 ? L" · 1/8" : L"");
            else
                add(L"%-16ls %ls\r\n", model_by_id(r.model_id[m])->name, r.reason[m].empty() ? tr(L"안 됨", L"Not possible") : r.reason[m].c_str());
        }
        for (int k = 0; k < 2; k++) // NVIDIA VFG high and low (the VFG row above is medium)
        {
            const BenchCell &c = r.vfg_q[k][s];
            const std::wstring name = std::wstring(L"VFG ") + bench_vfg_q_name(k == 0 ? 2 : 0);
            if (c.state == 1)
                add(tr(L"%-16ls 생성 시간 %.2f ms (95%% %.2f) · %.0f fps · 60fps %d배 · 30fps %d배 · 120fps %d배 · 예상 지연 %.1f ms · 실패 %d/%d\r\n",
                       L"%-16ls made in %.2f ms (95%% %.2f) · %.0f a second · 60 fps %dx · 30 fps %dx · 120 fps %dx · latency %.1f ms · missed %d/%d\r\n"),
                    name.c_str(), (double)c.gen, (double)c.gen95, (double)c.max_fps, c.mult60, c.mult30, c.mult120, (double)c.latency, c.missed, c.frames);
            else if (c.state == 2) add(L"%-16ls %ls\r\n", name.c_str(), tr(L"안 됨", L"Not possible"));
        }
        o += L"\r\n";
    }
    if (r.nr_model >= 0)
    {
        add(tr(L"[DLSS 5]  %ls · 처리 해상도 %ls · 강도 %d\r\n", L"[DLSS 5]  %ls · processing %ls · strength %d\r\n"), model_by_id(r.nr_model) ? model_by_id(r.nr_model)->name : L"?", r.nr_size == 0 ? tr(L"빠름", L"fast") : r.nr_size == 1 ? tr(L"보통", L"normal") : tr(L"원본", L"full"), r.nr_layers);
        for (int s = 0; s < BENCH_SIZES; s++)
            if (r.nr[s].state == 1) add(tr(L"%-8ls DLSS 5 %.2f ms · 30fps %d배 · 60fps %d배\r\n", L"%-8ls DLSS 5 %.2f ms · 30 fps %dx · 60 fps %dx\r\n"), bench_size_name(s), (double)r.nr[s].ms, r.nr[s].mult30, r.nr[s].mult60);
            else if (r.nr[s].state == 2) add(tr(L"%-8ls DLSS 5 안 됨\r\n", L"%-8ls DLSS 5 not possible\r\n"), bench_size_name(s));
        o += L"\r\n";
    }
    add(tr(L"NVIDIA VFG 줄은 화질 보통, DLSS FG 옆 VFG도 보통 · VFG 높음·낮음은 따로 잰 줄\r\n\r\n", L"The NVIDIA VFG row is medium quality, so is the VFG beside DLSS FG · VFG high and low: their own rows\r\n\r\n"));
    if (r.best_model >= 0) // 12-12 (3070 18th): like the screen, a line for a 30 and a 60 fps game, with the VFG quality
        for (int fps : {30, 60})
        {
            const BenchCell &b = r.cell[r.best_model][r.best_size];
            const double hz = r.monitor_hz > 0 ? (double)r.monitor_hz : 60.0;
            const int m = std::min(fps == 30 ? b.mult30 : b.mult60, std::max(1, (int)(hz / fps + 0.01)));
            if (m < 2) continue;
            const bool vfg = r.model_id[r.best_model] == 9;
            add(tr(L"추천 (%dfps 게임)  %ls%ls · %ls · %d배\r\n", L"Recommended (%d fps game)  %ls%ls · %ls · %dx\r\n"), fps, model_by_id(r.model_id[r.best_model])->name,
                vfg ? (std::wstring(L" ") + bench_vfg_q_name(bench_vfg_best_q(r, r.best_size, fps, m))).c_str() : L"", bench_size_name(r.best_size), m);
        }
    if (r.fast_model >= 0) add(tr(L"지연 최소  %ls\r\n", L"Lowest latency  %ls\r\n"), model_by_id(r.model_id[r.fast_model])->name);
    return o;
}
