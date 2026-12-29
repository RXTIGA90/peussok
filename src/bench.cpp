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
volatile LONG bench_alone;
volatile LONG bench_running, bench_done, bench_steps, bench_model_now = -1, bench_size_now;
static volatile LONG cancel;
static HANDLE thread;
static bool full_run;
static struct Kept { LONG model, mult, flow, on, nr, vfg_q; } kept;
// 12-23 (user, RTX 3050 Ti laptop with 4 GB: the program ended at NVIDIA VFG 4K, line 18 of 27, and started again without any
// result): what is measured so far is written down before each line. When the program has to start again, that line is marked
// "stopped" and the benchmark goes on with the next one.
struct BenchPart
{
    int magic, models, full, step, stops;
    Kept kept;
    int nr_model, nr_size, nr_layers;
    BenchCell cell[BENCH_MODELS][BENCH_SIZES], vfg_q[2][BENCH_SIZES];
    BenchNr nr[BENCH_SIZES];
    float even[BENCH_MODELS][BENCH_SIZES];
    wchar_t gpu[128], driver[48]; // the card it was measured on
};
enum { PART_MAGIC = 0x504B4233, STEPS = BENCH_MODELS + 3 }; // steps of one size: the models, VFG high, VFG low, DLSS 5
static BenchPart part; // step -1: from the start
static std::wstring part_path() { return data_dir() + L"\\benchmark.part"; }
bool bench_part_there() { return GetFileAttributesW(part_path().c_str()) != INVALID_FILE_ATTRIBUTES; }
void bench_part_drop() { DeleteFileW(part_path().c_str()); }
static void part_put(const BenchResult &r, int step)
{
    part.magic = PART_MAGIC;
    part.models = model_count;
    part.full = full_run;
    part.step = step;
    part.kept = kept;
    part.nr_model = r.nr_model; part.nr_size = r.nr_size; part.nr_layers = r.nr_layers;
    memcpy(part.cell, r.cell, sizeof part.cell);
    memcpy(part.vfg_q, r.vfg_q, sizeof part.vfg_q);
    memcpy(part.nr, r.nr, sizeof part.nr);
    memcpy(part.even, r.even, sizeof part.even);
    wcsncpy(part.gpu, r.gpu.c_str(), 127);
    wcsncpy(part.driver, r.driver.c_str(), 47);
    if (FILE *f = _wfopen(part_path().c_str(), L"wb")) { fwrite(&part, sizeof part, 1, f); fclose(f); }
}
static void part_take(BenchResult &r)
{
    r.nr_model = part.nr_model; r.nr_size = part.nr_size; r.nr_layers = part.nr_layers;
    memcpy(r.cell, part.cell, sizeof part.cell);
    memcpy(r.vfg_q, part.vfg_q, sizeof part.vfg_q);
    memcpy(r.nr, part.nr, sizeof part.nr);
    memcpy(r.even, part.even, sizeof part.even);
}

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
// 12-23: the clock while a line is measured (the lowest and the mean), so that a slow result can be told from a card that slept
static volatile LONG clk_on, clk_n, clk_low;
static volatile LONG64 clk_sum;
static DWORD WINAPI clk_main(void *)
{
    while (bench_running)
    {
        float mhz = 0, top = 0;
        if (clk_on && sys_gpu_clock(mhz, top)) { InterlockedExchangeAdd64(&clk_sum, (LONG64)mhz); if (!clk_n || mhz < clk_low) clk_low = (LONG)mhz; InterlockedIncrement(&clk_n); }
        Sleep(60);
    }
    return 0;
}
// graphics memory of this program and what Windows gives it at most, MB
static void memory_now(int &used, int &most)
{
    used = most = 0;
    IDXGIAdapter3 *a = nullptr;
    DXGI_QUERY_VIDEO_MEMORY_INFO q{};
    if (video_adapter() && SUCCEEDED(video_adapter()->QueryInterface(IID_PPV_ARGS(&a))))
    {
        if (SUCCEEDED(a->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &q))) { used = (int)(q.CurrentUsage >> 20); most = (int)(q.Budget >> 20); }
        a->Release();
    }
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
static bool measure(const VideoFormat &f, int frames, BenchCell &c, float *clear = nullptr, int settle = 24)
{
    for (int i = 0; i < settle && !cancel; i++) feed_one(f); // clocks and averages settle
    // 12-23 (3050 Ti, RIFE 4K: 94 of 180 lost at 7.1 ms a picture, yet 3x lost none; RX 6600, AMD FSR 1440p: 156 of 180 at 12.3 ms):
    // "originals only" from the larger motion size or the warm-up went on into the counted pictures until the next try, two seconds
    // later. Each timing starts making pictures; an engine that really is too slow stops again within half a second.
    InterlockedExchange(&num.too_slow, 0);
    clk_n = 0; clk_sum = 0; clk_low = 0; InterlockedExchange(&clk_on, 1);
    // 12-28: in three parts, and the middle of the three counts for each figure, so that one disturbed moment does not decide a row
    float part_of[5][3] = {};
    int missed[3] = {}, skipped[3] = {}, with = 0;
    size_t samples = 0;
    std::vector<float> all;
    c.frames = 0;
    for (int p = 0; p < 3 && !cancel; p++)
    {
        video_bench(true);
        const LONG64 made0 = num.made_count, sources0 = num.sources, skipped0 = num.skipped;
        for (int i = 0; i < (frames + 2) / 3 && !cancel; i++) feed_one(f);
        if (p == 2) Sleep(20);
        std::vector<float> ready, gen, total;
        video_bench_read(ready, gen, total);
        const int n = (int)(num.sources - sources0);
        c.frames += n;
        missed[p] = std::max(0, n - (int)(num.made_count - made0));
        skipped[p] = (int)(num.skipped - skipped0);
        samples += gen.size();
        all.insert(all.end(), gen.begin(), gen.end());
        if (gen.empty()) continue;
        const float v[5] = {pick(ready, 0.5), pick(gen, 0.5), pick(gen, 0.95), pick(total, 0.5), pick(total, 0.95)};
        for (int k = 0; k < 5; k++) part_of[k][with] = v[k];
        with++;
    }
    if (clear && !all.empty())
    {
        // what the picture itself takes: the quarter of the pictures that met nothing else on the card (the middle one waited for the
        // screen's own drawing in some runs: VFG 4K 2.75-2.96 ms; this one 2.72-2.74 in six runs)
        *clear = pick(all, 0.25);
        logf("bench: shares gen 5%% %.2f 10%% %.2f 15%% %.2f 20%% %.2f 25%% %.2f 30%% %.2f 40%% %.2f 50%% %.2f", pick(all, .05), pick(all, .1), pick(all, .15), pick(all, .2), pick(all, .25), pick(all, .3), pick(all, .4), pick(all, .5));
    }
    if (with == 3) logf("bench: three parts gen %.2f %.2f %.2f (95%% %.2f %.2f %.2f)", part_of[1][0], part_of[1][1], part_of[1][2], part_of[2][0], part_of[2][1], part_of[2][2]);
    video_bench(false);
    InterlockedExchange(&clk_on, 0);
    auto middle = [&](int k) { std::sort(part_of[k], part_of[k] + with); return with ? part_of[k][with / 2] : 0.f; };
    c.ready = middle(0); c.gen = middle(1); c.gen95 = middle(2); c.made = middle(3); c.made95 = middle(4);
    auto steady = [](int *v) { std::sort(v, v + 3); return v[0] + v[1] * 2; }; // the worst part counts like the middle one
    c.missed = steady(missed);
    c.skipped = steady(skipped);
    // 12-12 (user: "안 됨은? 뭐야"): an engine that ran but made only a picture or two (VFG high at a low clock: 179 of 180 lost)
    // said "not possible" as if it could not open; it is too slow, so it says so ("불가")
    c.state = samples > 5 || (samples && c.frames > 0) ? 1 : 2;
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
static int mult_at(const BenchCell &c, int fps) { return fps == 30 ? c.mult30 : fps == 120 ? c.mult120 : c.mult60; }
int bench_recommended_size(const BenchResult &r, int model, int fps)
{
    for (int i = BENCH_SIZES - 1; i >= 0; i--)
        if (r.cell[model][i].state == 1 && mult_at(r.cell[model][i], fps) >= 2) return i;
    return -1;
}
// 12-22 (user: "30으로 벤치마크 했는데 60안된다고 하는게 뭐야"): the advice was made for 60 fps whatever was chosen, and an engine that
// makes 2x but takes more than 15 ms counted as "none can". Now for the chosen frame rate; first what stays within 15 ms (as
// before), and if nothing does, what makes 2x at all.
bool bench_best(const BenchResult &r, int fps, int &model, int &size)
{
    const int top = r.monitor_h >= 2100 ? 2 : r.monitor_h >= 1400 ? 1 : 0;
    model = size = -1;
    for (int any = 0; any < 2 && model < 0; any++)
        for (int s = top; s >= 0 && model < 0; s--)
            for (int m = 0; m < r.models; m++)
            {
                const BenchCell &c = r.cell[m][s];
                if (c.state != 1 || mult_at(c, fps) < 2 || (fps != 30 && c.missed * 10 > c.frames) || (!any && c.latency > 15)) continue;
                if (model < 0 || model_by_id(r.model_id[m])->quality > model_by_id(r.model_id[model])->quality) { model = m; size = s; }
            }
    return model >= 0;
}
// Score. 12-23 (user: "GPU 가 모델별로 확인 하고 그다음에 못 쓰는 모델 점수는 뺴고"): until now FSR 3.1 and RIFE 4.6 multiplied together, so an
// RX 6600 that was a little too slow for FSR (one of 180 pictures in time) fell from about 230 to 28 though its RIFE beat an RTX 3050 Ti
// laptop's. Now every model has its own score, 1000 = an RTX 5080 (full run of 12-23, below), and the score is the mean of the models
// this card can use. A model that cannot even make 60 fps of 30 at any size is left out.
// One size of a model: pictures a second that came in time (a smaller RIFE motion size is easier), against the 5080's; a size that
// was measured and does not work counts 0, so a card does not gain by failing at 4K.
static double cell_speed(const BenchCell &c)
{
    if (c.state != 1 || c.gen <= 0 || c.mult30 < 2) return 0;
    const double in_time = c.frames > 0 ? (double)(c.frames - c.missed) / c.frames : 1; // at 60 fps; an engine timed for 30 fps games made at least half
    return 1000.0 / c.gen / (c.flow == 2 ? 2 : c.flow == 3 ? 3 : 1) * std::max(0.5, in_time);
}
static const struct { int id; float v[BENCH_SIZES]; } score_ref[] = {{9, {440.5f, 400.0f, 355.9f}}, {12, {260.4f, 217.9f, 101.6f}}, {18, {298.5f, 239.8f, 159.2f}}, {5, {295.0f, 256.4f, 187.6f}}, {0, {280.1f, 196.1f, 111.5f}}, {11, {188.3f, 168.4f, 73.6f}}};
// 12-28 (user: the same card scored 316-528, a 5080 1013-1188): the row's own time was the score. It moved with VFG going on and off beside
// DLSS FG, with the RIFE motion size the row ended at, with pictures piling up at 60 fps and with the share that came in time, and
// a full run had 1440p in it, a quick one not. Now the score has a timing of its own (BenchResult::even), and only 1080p and 4K
// count, so that a quick and a full run can be compared. A size that is too slow counts with the little it does.
static bool score_only() { static const bool on = GetEnvironmentVariableW(L"PKAPP_BENCH_SCORE", nullptr, 0) != 0; return on; } // tests: only what the score needs
static int only_id() { static const int id = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_BENCH_ONLY", v, 8) ? _wtoi(v) : -1; }(); return id; } // tests: one model
static bool only_vfg() { static const bool on = GetEnvironmentVariableW(L"PKAPP_BENCH_VFG", nullptr, 0) != 0; return on; } // tests
static bool even_size(int s) { return s != 1; }
static int even_flow(const ModelInfo &m, int s) { return m.family != FAMILY_RIFE ? 0 : s == 2 ? 2 : 1; }
// ms on an RTX 5080 (12-28, two whole quick runs with nobody at the PC, 0-2% apart); the score is 1000 there. RIFE 4.15 lite at 4K still
// goes from 3.6 to 4.5 ms without the waits for flips (gap_since in video.cpp): not counted.
static const struct { int id; float ms[BENCH_SIZES]; } even_ref[] = {{9, {2.12f, 0, 2.72f}}, {12, {1.27f, 0, 2.05f}}, {18, {3.04f, 0, 5.31f}}, {5, {2.99f, 0, 4.45f}}, {0, {2.87f, 0, 2.96f}}, {11, {3.50f, 0, 0}}};
static void score_models(BenchResult &r)
{
    double sum = 0;
    r.scored = 0;
    bool timed = false;
    for (int m = 0; m < r.models; m++) for (float x : r.even[m]) timed = timed || x > 0;
    if (timed)
    {
        for (int m = 0; m < r.models; m++)
        {
            r.model_score[m] = 0;
            double part = 0;
            int n = 0;
            bool use = false;
            for (auto &x : even_ref)
                if (x.id == r.model_id[m])
                    for (int s = 0; s < BENCH_SIZES; s++)
                    {
                        if (!even_size(s) || x.ms[s] <= 0 || !r.cell[m][s].state) continue;
                        n++;
                        use = use || (r.cell[m][s].state == 1 && r.cell[m][s].mult30 >= 2);
                        if (r.cell[m][s].state == 1 && r.even[m][s] > 0) part += x.ms[s] / r.even[m][s];
                    }
            if (!use || part <= 0) continue;
            r.model_score[m] = std::max(1, (int)(part / n * 1000 + 0.5));
            sum += r.model_score[m];
            r.scored++;
        }
        r.score = r.scored ? (int)(sum / r.scored + 0.5) : 0;
        return;
    }
    // a result of before 12-28: by the rule of then
    for (int m = 0; m < r.models; m++)
    {
        r.model_score[m] = 0;
        const float *ref = nullptr;
        for (auto &x : score_ref) if (x.id == r.model_id[m]) ref = x.v;
        if (!ref) continue;
        double part = 0;
        int n = 0;
        for (int s = 0; s < BENCH_SIZES; s++)
            if (r.cell[m][s].state) { part += cell_speed(r.cell[m][s]) / ref[s]; n++; }
        if (!n || part <= 0) continue;
        r.model_score[m] = std::max(1, (int)(part / n * 1000 + 0.5));
        sum += r.model_score[m];
        r.scored++;
    }
    r.score = r.scored ? (int)(sum / r.scored + 0.5) : 0;
}
int bench_out_why(const BenchResult &r, int m)
{
    if (r.model_score[m] > 0) return 0;
    if (!r.reason[m].empty()) return 1;
    for (int s = 0; s < BENCH_SIZES; s++) if (r.cell[m][s].state) return 2;
    return 3;
}
static void conclude(BenchResult &r)
{
    score_models(r);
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
static int vfg_rows() { return !score_only() && nvidia_rtx() && vfg_installed() ? 2 : 0; }
// 12-11: the highest NVIDIA VFG quality that made multiplier m at this size for a game of fps (high, medium = the VFG row, low)
int bench_vfg_best_q(const BenchResult &r, int size, int fps, int m)
{
    auto has = [&](const BenchCell &c) { return c.state == 1 && (fps == 30 ? c.mult30 : fps == 120 ? c.mult120 : c.mult60) >= m; };
    if (has(r.vfg_q[0][size])) return 2;
    for (int i = 0; i < r.models; i++) if (r.model_id[i] == 9 && has(r.cell[i][size])) return 1;
    return has(r.vfg_q[1][size]) ? 0 : 1;
}
const wchar_t *bench_vfg_q_name(int q) { return q == 2 ? tr(L"높음", L"high") : q == 1 ? tr(L"보통", L"medium") : tr(L"낮음", L"low"); }
bool bench_nr_possible() { return !score_only() && nr_built() && nr_there() > 0 && nvidia_rtx(); }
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
    // 12-23: the model DLSS 5 was measured with at the smaller sizes does not fit here: another one's number under its name says nothing
    if (r.nr_model >= 0)
        for (int m = 0; m < r.models; m++)
            if (r.model_id[m] == r.nr_model && r.cell[m][s].state >= 3) { n.state = r.cell[m][s].state; return; }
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
// 12-23 (RTX 3050 Ti Laptop, 4 GB: NVIDIA VFG and DLSS FG at 4K took the graphics device away and the program with it, twice a run):
// what a line takes on the card (program's own figure on a 5080, MB; quality 0 low, 1 medium, 2 high). A line that needs more than
// 1.6 times the memory of the card is not measured. VFG low at 4K (5.0 GB) ran well on 4 GB, so a little too much is still tried.
static bool too_big(int id, int s, int q)
{
    static const int vfg[3][BENCH_SIZES] = {{1729, 2659, 5003}, {2073, 3774, 7575}, {3833, 4823, 7323}}, dlssg[BENCH_SIZES] = {2499, 4337, 8531};
    static const int have = [] { wchar_t v[12]; return GetEnvironmentVariableW(L"PKAPP_VRAM", v, 12) ? _wtoi(v) : sys_info().vram_mb; }(); // tests
    const int need = id == 9 ? vfg[q][s] : id == 12 ? dlssg[s] : 0;
    if (have < 1024 || need * 10 <= have * 16) return false;
    logf("bench: %ls quality %d at %d lines not measured: needs about %d MB, the card has %d", id == 9 ? L"NVIDIA VFG" : L"NVIDIA DLSS FG", q, bench_h[s], need, have);
    return true;
}
static DWORD WINAPI bench_main(void *)
{
    gpu_hold(false); // left on by a game with FSR (main.cpp, hold_step)
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD k = 0;
    HANDLE av = AvSetMmThreadCharacteristicsW(L"Games", &k);
    if (HANDLE h = CreateThread(nullptr, 0, clk_main, nullptr, 0, nullptr)) CloseHandle(h);
    BenchResult r;
    r.full = full_run;
    const SysInfo &si = sys_info();
    r.gpu = si.gpu;
    r.driver = si.driver;
    const bool other = part.step >= 0 && part.gpu[0] && r.gpu != part.gpu; // the card is gone: what it did is kept, nothing is measured on this one
    if (other) { r.gpu = part.gpu; r.driver = part.driver; }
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
        if (other) continue;
        if (models[m].nvidia && !nvidia_rtx()) r.reason[m] = tr(L"NVIDIA RTX 전용", L"NVIDIA RTX only");
        else if (models[m].id == 9 && !vfg_installed()) r.reason[m] = tr(L"NVIDIA 파일 필요", L"Needs NVIDIA files");
    }
    tune.on = 1;
    tune.mult = 2;
    int frames = full_run ? 180 : 90;
    const int from = part.step + 1; // the first line to measure (after a stop: the one after it)
    if (from > 0) part_take(r);
    // the lines of this size that are still to do; none: its pictures are not needed either
    auto left = [&](int s) { for (int k = 0; k < STEPS; k++) if (s * STEPS + k >= from && (k < model_count || (k >= BENCH_MODELS && k < BENCH_MODELS + 2 && vfg_rows()) || (k == STEPS - 1 && bench_nr_possible()))) return true; return false; };
    { float mhz = -1, top = -1; const bool got = sys_gpu_clock(mhz, top); logf("bench: clock %.0f of %.0f MHz%s, memory %d MB, from line %d", mhz, top, got ? "" : " (cannot be read)", si.vram_mb, from); }
    for (int s = 0; s < BENCH_SIZES && !cancel; s++)
    {
        if (!full_run && s == 1) { InterlockedAdd(&bench_done, model_count + vfg_rows()); continue; } // quick: 1080p and 4K
        InterlockedExchange(&bench_size_now, s);
        InterlockedExchange(&bench_model_now, -1);
        if (left(s)) draw_pictures(bench_w[s], bench_h[s]);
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
                // 12-23: a card of another maker is measured twice, as it is and kept busy (gpu_hold); the faster one counts
                if (gpu_hold_possible())
                {
                    BenchCell a, b;
                    a.flow = b.flow = c.flow;
                    gpu_hold(false);
                    InterlockedExchange(&num.too_slow, 0);
                    for (int i = 0; i < 15 && !cancel; i++) feed_one(f);
                    if (!measure(f, frames, a)) break;
                    video_mv_time_say("as it is");
                    const int la = clk_low, ma = clk_n ? (int)(clk_sum / clk_n) : 0;
                    InterlockedExchange(&num.too_slow, 0); // "originals only" of the first time says nothing about this one
                    gpu_hold(true);
                    for (int i = 0; i < 45 && !cancel; i++) feed_one(f);
                    if (!measure(f, frames, b)) break;
                    const auto cost = [](const BenchCell &x) { return x.state != 1 ? 1e9 : (double)x.gen95 * (x.frames > 0 ? 1.0 + (double)x.missed / x.frames : 1.0); };
                    // 12-23 (RX 6600, FSR 3.1: 12.4 ms with 179 of 180 lost was taken over 24.4 ms with 149 lost): the one or two
                    // pictures left of such a run say nothing about the time. With more than half lost, the one that made more counts.
                    const auto lost = [](const BenchCell &x) { return x.state != 1 || x.missed * 2 > x.frames; };
                    const bool busy = lost(a) || lost(b) ? (b.state == 1 && (a.state != 1 || b.missed < a.missed)) : cost(b) < cost(a);
                    video_mv_time_say("kept busy");
                    logf("bench: %ls %dx%d flow %d: as it is %.2f/%.2f missed %d (clock %d, lowest %d), kept busy %.2f/%.2f missed %d (clock %d, lowest %d) -> %s", models[m].name, f.w, f.h, c.flow, a.gen, a.gen95, a.missed, ma, la,
                         b.gen, b.gen95, b.missed, clk_n ? (int)(clk_sum / clk_n) : 0, (int)clk_low, busy ? "kept busy" : "as it is");
                    if (!busy) gpu_hold(false);
                    c = busy ? b : a;
                }
                else if (!measure(f, frames, c)) break;
                // 12-12: slow while the clock was down again at the end: woken and timed once more
                if (!gpu_hold_possible() && c.state == 1 && c.made95 > 0.85 * 1000.0 / 60 && !cancel && gpu_wake_wait("benchmark line again", 2000))
                {
                    logf("bench: %ls %dx%d timed again at a raised clock (made %.2f/%.2f)", models[m].name, f.w, f.h, c.made, c.made95);
                    for (int i = 0; i < 15 && !cancel; i++) feed_one(f);
                    if (!measure(f, frames, c)) break;
                }
                if (!rife || level >= 3 || (c.made95 < 0.85 * 1000.0 / 60 && c.missed * 10 < c.frames)) break;
            }
        // 12-12 (user: "VFG 높음 불가로 뜨는데 정상이야?"): an engine slower than a 60 fps original (VFG high on a 5080: 18 ms) was
        // timed only while 60 pictures a second came in: they piled up (81 of 180 lost, 95% 33 ms) and the 30 fps tab said "not
        // possible", though a 30 fps game at 2x keeps up (59.7 fps). Such an engine is timed again with a 30 fps game.
        BenchCell at30;          // 12-12: the 30 fps timing, for the 30 fps tab only (60 fps keeps what it really did at 60)
        bool timed30 = false;
        if (ok && c.state == 1 && !cancel && (c.gen > 0.85 * 1000.0 / 60 || c.missed * 10 > c.frames)) // 12-22: or one that lost many (RIFE lite: 7.6 ms, 99 of 180 lost, "too slow" for 30 fps too)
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
        if (ok && models[m].multi && c.state == 1 && !cancel && !score_only())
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
        if (ok && !tag[0] && c.state == 1 && even_size(s) && !cancel) // 12-28: the timing for the score (see score_models)
        {
            tune.mult = 2;
            vfg_for(tune.model, 2);
            const int own = tune.flow;
            if (rife) { tune.flow = even_flow(models[m], s); for (int i = 0; i < 180 && !cancel && (i < 12 || num.flow != tune.flow); i++) feed_one(f); }
            // 30 fps to the dot meets the monitor's refresh at the same place all the time, another one in every run (VFG 4K 2.8 or
            // 3.6 ms, RIFE lite 4.5 or 6.1). A little slower, so that each of the three parts goes over the whole refresh once.
            static const bool dot = GetEnvironmentVariableW(L"PKAPP_BENCH_DOT", nullptr, 0) != 0; // tests: as it was
            InterlockedExchange(&bench_alone, 1);
            feed_hz = dot ? 30 : 1000.0 / (1000.0 / 30 + 1000.0 / std::max(24.0, (double)r.monitor_hz) / 32);
            BenchCell t;
            gpu_wake_wait("benchmark score", 2000); // true only when it had to wake the card
            float clear = 0;
            if (!cancel && measure(f, 96, t, &clear) && t.state == 1) r.even[m][s] = clear;
            logf("bench: %ls %dx%d for the score: %.2f ms (95%% %.2f, missed %d of %d, flow %d)", models[m].name, f.w, f.h, r.even[m][s], t.gen95, t.missed, t.frames, (int)tune.flow);
            InterlockedExchange(&bench_alone, 0);
            feed_hz = 60;
            if (rife) tune.flow = own;
            for (int i = 0; i < 15 && !cancel; i++) feed_one(f);
        }
        gpu_hold(false);
        tune.mult = 2;
        vfg_for(tune.model, 2);
        derive(models[m], c);
        { int used, most; memory_now(used, most); logf("bench: memory %d of %d MB, clock %d MHz (lowest %d)", used, most, clk_n ? (int)(clk_sum / clk_n) : 0, (int)clk_low); }
        if (timed30)
        {
            derive(models[m], at30);
            // made pictures a second: 3x at 30 fps is as many as 2x at 60 fps, which this engine did not keep up with
            c.mult30 = std::max(c.mult30, std::min(at30.mult30, c.mult60 >= 2 ? 4 : 2));
        }
        logf("bench: %ls%ls %dx%d state=%d ready=%.2f gen=%.2f/%.2f made=%.2f/%.2f missed=%d/%d flow=%d x60=%d x30=%d x120=%d", models[m].name, tag, f.w, f.h, c.state, c.ready, c.gen, c.gen95, c.made, c.made95, c.missed, c.frames, c.flow, c.mult60, c.mult30, c.mult120);
        };
        for (int m = 0; m < model_count && !cancel && !(m > 0 && only_vfg()); m++) // row 0 is NVIDIA VFG
        {
            if (only_id() >= 0 && models[m].id != only_id()) { InterlockedIncrement(&bench_done); continue; }
            InterlockedExchange(&bench_model_now, m);
            BenchCell &c = r.cell[m][s];
            if (!r.reason[m].empty()) { c.state = 2; InterlockedIncrement(&bench_done); continue; }
            if (s * STEPS + m < from) { InterlockedIncrement(&bench_done); continue; }
            if (too_big(models[m].id, s, 1)) { c = BenchCell(); c.state = 4; bench_result.cell[m][s] = c; InterlockedIncrement(&bench_done); continue; }
            part_put(r, s * STEPS + m);
            one(m, c, L"");
            bench_result.cell[m][s] = c; // shown while it runs
            InterlockedIncrement(&bench_done);
        }
        for (int m = 0; m < model_count && !cancel && only_id() < 0; m++) // NVIDIA VFG high and low (the row above is medium)
        {
            if (models[m].id != 9) continue;
            if (r.cell[m][s].state != 1 && r.cell[m][s].state < 3) { InterlockedAdd(&bench_done, 2); continue; } // the steps of the two rows
            for (int k = 0; k < 2 && !cancel; k++)
            {
                InterlockedExchange(&bench_model_now, -3 - k);
                vfg_bench_q = k == 0 ? 2 : 0;
                BenchCell &c = r.vfg_q[k][s];
                if (s * STEPS + BENCH_MODELS + k < from) { InterlockedIncrement(&bench_done); continue; }
                if (k == 0 && r.cell[m][s].state == 3) { c = BenchCell(); c.state = 3; InterlockedIncrement(&bench_done); continue; } // medium stopped the program: high would too
                if (too_big(9, s, k == 0 ? 2 : 0)) { c = BenchCell(); c.state = 4; bench_result.vfg_q[k][s] = c; InterlockedIncrement(&bench_done); continue; }
                part_put(r, s * STEPS + BENCH_MODELS + k);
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
            if (s * STEPS + STEPS - 1 >= from)
            {
                part_put(r, s * STEPS + STEPS - 1);
                nr_test(r, s, f, frames);
            }
            bench_result.nr[s] = r.nr[s];
            bench_result.nr_model = r.nr_model;
            bench_result.nr_size = r.nr_size;
            bench_result.nr_layers = r.nr_layers;
            InterlockedIncrement(&bench_done);
        }
    }
    gpu_hold(false);
    bench_part_drop();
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
            int head[8] = {6, r.models, (int)r.full | (int)r.game << 1, r.score, r.best_model, r.best_size, r.best_mult, r.fast_model};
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
            fwrite(r.even, sizeof r.even, 1, out); // 12-28: version 6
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
    bool ok = fread(head, sizeof head, 1, in) == 1 && (head[0] >= 3 && head[0] <= 6) && head[1] == model_count && fread(r.model_id, sizeof r.model_id, 1, in) == 1 && fread(mon, sizeof mon, 1, in) == 1 && fread(r.cell, sizeof r.cell, 1, in) == 1;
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
    if (ok && head[0] >= 6 && fread(r.even, sizeof r.even, 1, in) != 1) memset(r.even, 0, sizeof r.even);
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
    score_models(r); // a result of an earlier version: its score by today's rule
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
static void start_now(bool full)
{
    full_run = full;
    cancel = 0;
    bench_result = BenchResult();
    bench_result.models = model_count;
    for (int m = 0; m < model_count; m++) bench_result.model_id[m] = models[m].id;
    bench_done = 0;
    bench_steps = (model_count + vfg_rows()) * BENCH_SIZES + (bench_nr_possible() ? (full ? BENCH_SIZES : 1) : 0);
    if (part.step >= 0) part_take(bench_result); // shown while it goes on
    bench_model_now = -1;
    bench_size_now = 0;
    InterlockedExchange(&bench_running, 1);
    thread = CreateThread(nullptr, 1 << 20, bench_main, nullptr, 0, nullptr);
    if (!thread) bench_running = 0;
}
void bench_start(bool full)
{
    if (bench_running) return;
    kept = {tune.model, tune.mult, tune.flow, tune.on, tune.nr, tune.vfg_q};
    part = BenchPart();
    part.step = -1;
    start_now(full);
}
bool bench_resume()
{
    if (bench_running) return false;
    FILE *f = _wfopen(part_path().c_str(), L"rb");
    const bool ok = f && fread(&part, sizeof part, 1, f) == 1 && part.magic == PART_MAGIC && part.models == model_count && part.step >= 0 && part.step < STEPS * BENCH_SIZES;
    if (f) fclose(f);
    if (!ok) { bench_part_drop(); return false; }
    part.gpu[127] = part.driver[47] = 0; // 12-26: a damaged file must not be read past its end
    kept = part.kept; // what was set before the benchmark
    const int s = part.step / STEPS, k = part.step % STEPS;
    if (k < BENCH_MODELS) { part.cell[k][s] = BenchCell(); part.cell[k][s].state = 3; }
    else if (k < BENCH_MODELS + 2) { part.vfg_q[k - BENCH_MODELS][s] = BenchCell(); part.vfg_q[k - BENCH_MODELS][s].state = 3; }
    else { part.nr[s] = BenchNr(); part.nr[s].state = 3; }
    part.stops++;
    logf("bench: the program stopped at line %d (size %d, step %d), %d stops: going on after it", part.step, s, k, part.stops);
    const bool other = part.gpu[0] && sys_info().gpu != part.gpu;
    if (other) logf("bench: measured on %ls, now %ls: not gone on with", part.gpu, sys_info().gpu.c_str());
    if (part.stops >= 5 || other) // enough: the rest is marked, what was measured is kept
    {
        for (int i = part.step + 1; i < STEPS * BENCH_SIZES; i++)
        {
            const int s2 = i / STEPS, k2 = i % STEPS;
            if (k2 < model_count) part.cell[k2][s2].state = 3;
            else if (k2 >= BENCH_MODELS && k2 < BENCH_MODELS + 2) part.vfg_q[k2 - BENCH_MODELS][s2].state = 3;
            else if (k2 == STEPS - 1) part.nr[s2].state = 3;
        }
        part.step = STEPS * BENCH_SIZES - 1;
    }
    start_now(part.full != 0);
    return true;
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
    add(L"GPU  %ls (%ls)\r\nCPU  %ls\r\nRAM  %ls\r\n%ls  %d (%ls)\r\n\r\n", r.gpu.c_str(), r.driver.c_str(), r.cpu.c_str(), r.ram.c_str(), tr(L"점수", L"Score"), r.score, r.full ? tr(L"전체", L"full") : tr(L"빠르게", L"quick"));
    add(tr(L"[모델별 점수]  RTX 5080 = 1000 · 쓸 수 있는 모델 %d개의 평균이 점수예요\r\n", L"[Score of each model]  RTX 5080 = 1000 · the score is the mean of the %d models this card can use\r\n"), r.scored);
    for (int m = 0; m < r.models; m++)
    {
        const int why = bench_out_why(r, m);
        if (why == 3) continue;
        if (!why) add(L"%-16ls %d\r\n", model_by_id(r.model_id[m])->name, r.model_score[m]);
        else add(L"%-16ls %ls\r\n", model_by_id(r.model_id[m])->name, why == 1 ? tr(L"제외 (이 그래픽카드에서 안 됨)", L"left out (not for this card)") : tr(L"제외 (느리거나 메모리 부족)", L"left out (too slow, or not enough memory)"));
    }
    o += L"\r\n";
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
                add(L"%-16ls %ls\r\n", model_by_id(r.model_id[m])->name, r.reason[m].empty() ? c.state == 4 ? tr(L"그래픽카드 메모리 부족", L"Not enough graphics memory") : c.state == 3 ? tr(L"재다가 멈춤 (그래픽카드 메모리 부족일 수 있음)", L"Stopped while measuring (perhaps out of graphics memory)") : tr(L"안 됨", L"Not possible") : r.reason[m].c_str());
        }
        for (int k = 0; k < 2; k++) // NVIDIA VFG high and low (the VFG row above is medium)
        {
            const BenchCell &c = r.vfg_q[k][s];
            const std::wstring name = std::wstring(L"VFG ") + bench_vfg_q_name(k == 0 ? 2 : 0);
            if (c.state == 1)
                add(tr(L"%-16ls 생성 시간 %.2f ms (95%% %.2f) · %.0f fps · 60fps %d배 · 30fps %d배 · 120fps %d배 · 예상 지연 %.1f ms · 실패 %d/%d\r\n",
                       L"%-16ls made in %.2f ms (95%% %.2f) · %.0f a second · 60 fps %dx · 30 fps %dx · 120 fps %dx · latency %.1f ms · missed %d/%d\r\n"),
                    name.c_str(), (double)c.gen, (double)c.gen95, (double)c.max_fps, c.mult60, c.mult30, c.mult120, (double)c.latency, c.missed, c.frames);
            else if (c.state >= 2) add(L"%-16ls %ls\r\n", name.c_str(), c.state == 4 ? tr(L"그래픽카드 메모리 부족", L"Not enough graphics memory") : c.state == 3 ? tr(L"재다가 멈춤", L"Stopped while measuring") : tr(L"안 됨", L"Not possible"));
        }
        o += L"\r\n";
    }
    if (r.nr_model >= 0)
    {
        add(tr(L"[DLSS 5]  %ls · 처리 해상도 %ls · 강도 %d\r\n", L"[DLSS 5]  %ls · processing %ls · strength %d\r\n"), model_by_id(r.nr_model) ? model_by_id(r.nr_model)->name : L"?", r.nr_size == 0 ? tr(L"빠름", L"fast") : r.nr_size == 1 ? tr(L"보통", L"normal") : tr(L"원본", L"full"), r.nr_layers);
        for (int s = 0; s < BENCH_SIZES; s++)
            if (r.nr[s].state == 1) add(tr(L"%-8ls DLSS 5 %.2f ms · 30fps %d배 · 60fps %d배\r\n", L"%-8ls DLSS 5 %.2f ms · 30 fps %dx · 60 fps %dx\r\n"), bench_size_name(s), (double)r.nr[s].ms, r.nr[s].mult30, r.nr[s].mult60);
            else if (r.nr[s].state >= 2) add(L"%-8ls DLSS 5 %ls\r\n", bench_size_name(s), r.nr[s].state == 4 ? tr(L"그래픽카드 메모리 부족", L"not enough graphics memory") : r.nr[s].state == 3 ? tr(L"재다가 멈춤", L"stopped while measuring") : tr(L"안 됨", L"not possible"));
        o += L"\r\n";
    }
    add(tr(L"NVIDIA VFG 줄은 화질 보통, DLSS FG 옆 VFG도 보통 · VFG 높음·낮음은 따로 잰 줄\r\n\r\n", L"The NVIDIA VFG row is medium quality, so is the VFG beside DLSS FG · VFG high and low: their own rows\r\n\r\n"));
    // 12-12 (3070 18th): like the screen, a line for a 30 and a 60 fps game, with the VFG quality
        for (int fps : {30, 60})
        {
            int best, size;
            if (!bench_best(r, fps, best, size)) continue;
            const BenchCell &b = r.cell[best][size];
            const double hz = r.monitor_hz > 0 ? (double)r.monitor_hz : 60.0;
            const int m = std::min(fps == 30 ? b.mult30 : b.mult60, std::max(1, (int)(hz / fps + 0.01)));
            if (m < 2) continue;
            const bool vfg = r.model_id[best] == 9;
            add(tr(L"추천 (%dfps 게임)  %ls%ls · %ls · %d배\r\n", L"Recommended (%d fps game)  %ls%ls · %ls · %dx\r\n"), fps, model_by_id(r.model_id[best])->name,
                vfg ? (std::wstring(L" ") + bench_vfg_q_name(bench_vfg_best_q(r, size, fps, m))).c_str() : L"", bench_size_name(size), m);
        }
    if (r.fast_model >= 0) add(tr(L"지연 최소  %ls\r\n", L"Lowest latency  %ls\r\n"), model_by_id(r.model_id[r.fast_model])->name);
    return o;
}
