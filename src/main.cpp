// SPDX-License-Identifier: GPL-3.0-only
// Peussok: shows a capture card's picture with frame generation, without any other program.
#include "vrr.h"
#include "app.h"
#include "hdr.h"
#include "theme.h"
#include "bench.h"
#include "guard.h"
#include "sys.h"
#include "rec.h"
#include "nr.h"
#include "screen.h"
#include "overlay.h"
#include <algorithm>
#include <thread>
#include <shellapi.h>
#include <dwmapi.h>
#include <timeapi.h>
#include <windowsx.h>

AppState app;
static Capture capture;
static ScreenCapture screen; // a monitor or a window instead of a card
// tests: PKAPP_DUMP = file. The card's distinct pictures (NV12, as they came) go to the file and the scan each one came at to file.txt:
// a game's real rhythm (its 33 / 50 ms pairs, its drops) for PKAPP_REPLAY with PKAPP_REPLAY_TIMES. PKAPP_DUMP_MAX: how many (2400).
static struct Dump { FILE *f = nullptr, *t = nullptr; bool tried = false; SRWLOCK l = SRWLOCK_INIT; CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT; std::vector<std::vector<uint8_t>> q; std::vector<long long> qs; long long scan = 0; uint64_t last = 0; int saved = 0, maxn = 2400, lost = 0; } dump;
static DWORD WINAPI dump_writer(void *)
{
    for (;;)
    {
        AcquireSRWLockExclusive(&dump.l);
        while (dump.q.empty()) SleepConditionVariableSRW(&dump.cv, &dump.l, INFINITE, 0);
        std::vector<uint8_t> p = std::move(dump.q.front());
        long long at = dump.qs.front();
        dump.q.erase(dump.q.begin());
        dump.qs.erase(dump.qs.begin());
        ReleaseSRWLockExclusive(&dump.l);
        fwrite(p.data(), 1, p.size(), dump.f);
        fflush(dump.f);
        fprintf(dump.t, "%lld\n", at);
        fflush(dump.t);
    }
}
static void dump_picture(const uint8_t *d, size_t n, const VideoFormat &f)
{
    if (!dump.tried)
    {
        dump.tried = true;
        wchar_t p[MAX_PATH], m[16];
        if (GetEnvironmentVariableW(L"PKAPP_DUMP", p, MAX_PATH))
        {
            if (GetEnvironmentVariableW(L"PKAPP_DUMP_MAX", m, 16)) dump.maxn = _wtoi(m);
            dump.f = _wfopen(p, L"wb");
            dump.t = _wfopen((std::wstring(p) + L".txt").c_str(), L"w");
            if (dump.f && dump.t) CreateThread(nullptr, 0, dump_writer, nullptr, 0, nullptr);
            else dump.f = nullptr;
            logf("dump: %ls %s", p, dump.f ? "open" : "failed");
        }
    }
    if (!dump.f) return;
    dump.scan++;
    const size_t need = (size_t)f.w * f.h * 3 / 2;
    if (f.pixel != Pixel::nv12 || n < need || dump.saved >= dump.maxn) return;
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < 4096; i++) { h ^= d[(i * 2654435761u) % need]; h *= 1099511628211ull; }
    if (h == dump.last) return; // the same picture again (a 30 fps game on a 60 Hz card)
    dump.last = h;
    AcquireSRWLockExclusive(&dump.l);
    if (dump.q.size() < 90) { dump.q.emplace_back(d, d + need); dump.qs.push_back(dump.scan); dump.saved++; }
    else dump.lost++;
    ReleaseSRWLockExclusive(&dump.l);
    WakeConditionVariable(&dump.cv);
    if (dump.saved == dump.maxn || (dump.lost && dump.lost % 30 == 1)) logf("dump: %d saved, %d lost", dump.saved, dump.lost);
}
static struct Sink : CaptureSink
{
    // 12-12 (5080 slowed to a 3070, a game on the capture card): the benchmark's own pictures and the game's both went to the engine
    // (4K VFG medium 17-19 ms, 6.3 in a 4K replay; the 3070 had no signal, 5.07). The game waits while the benchmark runs.
    void on_video(const uint8_t *d, size_t n, const VideoFormat &f, LONGLONG arrival, double device_ms) override { if (bench_running) return; video_on_picture(d, n, f, arrival, device_ms < 0); dump_picture(d, n, f); } // -1: a monitor (screen.cpp)
    void on_buffer(uint8_t *d, size_t n, const VideoFormat &f) override { video_buffer(d, n, f); }
    void on_stop() override { video_buffers_gone(); }
    void on_texture(ID3D11Texture2D *t, const D3D11_BOX &b, const VideoFormat &f, LONGLONG arrival) override { if (bench_running) return; video_on_texture(t, b, f, arrival); }
    void on_alive(LONGLONG arrival) override { video_alive(arrival); }
    void on_audio(const uint8_t *d, size_t n, const AudioFormat &f) override { if (app.sound && !screen.running()) audio_push(d, n, f); rec_audio(d, n, f, qpc()); }
} sink;

bool replay_start(CaptureSink *s); // tests
void replay_stop();
// ---- settings ----
struct Entry { const wchar_t *key; volatile LONG *v; int min, max; };
static const Entry entries[] = {
    {L"model", &tune.model, 0, 127}, {L"multiplier", &tune.mult, 2, 4}, {L"share", &tune.share, 20, 50}, {L"margin", &tune.margin_x10, 0, 30}, {L"rife_flow", &tune.flow, 0, 3}, {L"vfg_quality", &tune.vfg_q, 0, 3}, {L"vfg_res", &tune.vfg_res, 0, 3},
    {L"sharpen", &tune.sharpen, 0, 100}, {L"sharpen_made", &tune.sharpen_made, 0, 1}, {L"vivid", &tune.vivid, 0, 100}, {L"c_light", &tune.c_light, -100, 100}, {L"c_contrast", &tune.c_contrast, -100, 100}, {L"c_color", &tune.c_color, -100, 100}, {L"c_warm", &tune.c_warm, -100, 100}, {L"c_tint", &tune.c_tint, -100, 100}, {L"c_shade", &tune.c_shade, -100, 100}, {L"even_detail", &tune.even_detail, 0, 1}, {L"cut", &tune.cut, 0, 96}, {L"hud", &tune.hud, 0, 1}, {L"text", &tune.text, 0, 1}, {L"repair", &tune.repair, 0, 1}, {L"overlay", &tune.overlay, 0, 1}, {L"early", &tune.early, 0, 2}, {L"sync", &tune.sync, 0, 3}, {L"pace", &tune.pace, 0, 3}, {L"queue", &tune.queue, 1, 3}, {L"hdr", &tune.hdr, 0, 1}, {L"hdr_in", &tune.hdr_in, 0, 1}, {L"hdr_white", &tune.hdr_white, 80, 400}, {L"hdr_boost", &tune.hdr_boost, 0, 100}, {L"nr", &tune.nr, 0, 1}, {L"nr_style", &tune.nr_style, 0, 2}, {L"nr_power", &tune.nr_power, 0, 200}, {L"nr_size", &tune.nr_size, 0, 2}, {L"nr_layers", &tune.nr_layers, 1, 10}, {L"nr_light", &tune.nr_light, 0, 100}, {L"nr_real", &tune.nr_real, 0, 2}, {L"noise", &tune.noise, 0, 100}, {L"edges", &tune.edges, 0, 100}, {L"nr_detail", &tune.nr_detail, 0, 200}, {L"nr_tone", &tune.nr_tone, 0, 200}, {L"nr_keep", &tune.nr_keep, 0, 100}, {L"nr_skin", &tune.nr_skin, 0, 100}, {L"nr_beauty", &tune.nr_beauty, 0, 100}, {L"nr_men", &tune.nr_men, 0, 1}, {L"nr_steady", &tune.nr_steady, 0, 95}, {L"nr_fast", &tune.nr_fast, 0, 1}, {L"nr_order", &tune.nr_order, 0, 1}, {L"nr_model", &tune.nr_model, 0, 1},
    {L"range", &tune.range, 0, 2}, {L"fit", &tune.fit, 0, 1}, {L"osd", &tune.osd, 0, 3}, {L"corner", &tune.corner, 0, 3}, {L"volume", &audio_volume, 0, 100}, {L"mute", &audio_mute, 0, 1}, {L"audio_delay", &audio_delay, 0, 300}, {L"rec_codec", &rec_codec_pref, 0, 2}, {L"rec_quality", &rec_quality, 0, 2}, {L"rec_sound", &rec_sound, 0, 1}, {L"rec_made", &rec_made, 0, 1}, {L"on", &tune.on, 0, 1}, {L"cards", &app.cards, 0, 0xfff},
    {L"mine_hue", &mine_hue, 0, 359}, {L"mine_sat", &mine_sat, 0, 100}, {L"mine_base", &mine_base, 0, 359}, {L"mine_dark", &mine_dark, 0, 40}, {L"mine_glow", &mine_glow, 0, 120}};
static LONG first[sizeof entries / sizeof entries[0]];
// 1.1.1 (12-04): HUD protection, text protection and the face / motion fix are kept per model. The same switch helps one model
// and hurts another (VFG: text protection made the picture beside subtitles break; RIFE 4.6 without it: subtitles unreadable).
// A model never set by the user starts from its recommendation (protect_recommended, from the 12-04 night tests). The global keys
// hud / text / repair stay what the model in use has (older versions and the test runs read and write those).
// PKAPP_GLOBAL_PROTECT=1 (tests): only the global keys, as before.
static bool global_protect() { static const bool g = GetEnvironmentVariableW(L"PKAPP_GLOBAL_PROTECT", nullptr, 0) > 0; return g; }
static LONG protect_model = -1;
// 12-24 (user): the text switch of VFG turns its own protection (hudlayer.cpp) on and off. Until 1.2.1 that was always on and the switch
// meant the still subtitles, saved as off by everybody: a key of its own, so nobody loses the protection by updating.
static const wchar_t *text_key(LONG model) { const auto *m = model_by_id((int)model); return m && m->family == FAMILY_VFG ? L"words_m%ld" : L"text_m%ld"; }
static void protect_load(LONG model)
{
    protect_model = model;
    if (global_protect()) return;
    int hud, text, repair;
    protect_recommended((int)model, hud, text, repair);
    wchar_t k[32];
    swprintf(k, 32, L"hud_m%ld", model); InterlockedExchange(&tune.hud, ini_int(k, hud) ? 1 : 0);
    swprintf(k, 32, text_key(model), model); InterlockedExchange(&tune.text, ini_int(k, text) ? 1 : 0);
    swprintf(k, 32, L"repair_m%ld", model); InterlockedExchange(&tune.repair, ini_int(k, repair) ? 1 : 0);
    swprintf(k, 32, L"overlay_m%ld", model); InterlockedExchange(&tune.overlay, ini_int(k, 0) ? 1 : 0); // 12-11: off for every model unless turned on
    int pace, early; // 1.1.1 (12-05): the frame rhythm and start early too
    latency_recommended((int)model, pace, early);
    swprintf(k, 32, L"pace_m%ld", model); InterlockedExchange(&tune.pace, ini_int(k, pace) ? 1 : 0);
    swprintf(k, 32, L"early_m%ld", model); InterlockedExchange(&tune.early, [&] { int v = ini_int(k, early); return v < 0 || v > 2 ? early : v; }());
    int share, margin; // 12-05: the generated frame time and margin as well (the home presets)
    latency_recommended_more((int)model, share, margin);
    swprintf(k, 32, L"share_m%ld", model); InterlockedExchange(&tune.share, [&] { int v = ini_int(k, share); return v < 20 || v > 50 ? share : v; }());
    swprintf(k, 32, L"margin_m%ld", model); InterlockedExchange(&tune.margin_x10, [&] { int v = ini_int(k, margin); return v < 0 || v > 30 ? margin : v; }());
}
static void protect_save()
{
    if (global_protect()) return;
    if (tune.model != protect_model) { protect_load(tune.model); return; } // the model was changed: its own values
    wchar_t k[32];
    swprintf(k, 32, L"hud_m%ld", (long)tune.model); ini_set(k, (int)tune.hud);
    swprintf(k, 32, text_key(tune.model), (long)tune.model); ini_set(k, (int)tune.text);
    swprintf(k, 32, L"repair_m%ld", (long)tune.model); ini_set(k, (int)tune.repair);
    swprintf(k, 32, L"overlay_m%ld", (long)tune.model); ini_set(k, (int)tune.overlay);
    swprintf(k, 32, L"pace_m%ld", (long)tune.model); ini_set(k, (int)tune.pace);
    swprintf(k, 32, L"early_m%ld", (long)tune.model); ini_set(k, (int)tune.early);
    swprintf(k, 32, L"share_m%ld", (long)tune.model); ini_set(k, (int)tune.share);
    swprintf(k, 32, L"margin_m%ld", (long)tune.model); ini_set(k, (int)tune.margin_x10);
}
static void protect_reset() // back to the recommendation of the model in use
{
    if (global_protect()) return;
    int hud, text, repair;
    protect_recommended((int)tune.model, hud, text, repair);
    tune.hud = hud; tune.text = text; tune.repair = repair; tune.overlay = 0;
    int pace, early;
    latency_recommended((int)tune.model, pace, early);
    tune.pace = pace; tune.early = early;
    int share, margin;
    latency_recommended_more((int)tune.model, share, margin);
    tune.share = share; tune.margin_x10 = margin;
    protect_model = tune.model;
}
#ifdef PK_DEMO
// 12-29 (user): the edition for a shop: sharper, DLSS 5 stronger, HDR, richer colours. These are its defaults, so every "reset" button
// comes back to them too. Its settings stay in its own folder (portable.txt); the first start takes the capture card from the
// installed PEUSSOK.
static void demo_defaults()
{
    tune.sharpen = 35; tune.vivid = 15; tune.mult = 4; tune.on = 1;
    tune.nr = 1; tune.nr_size = 0; tune.nr_layers = 4; tune.nr_power = 100; tune.nr_light = 100; tune.vfg_res = 0; tune.nr_detail = 100; tune.nr_tone = 100;
    tune.hdr = 1; tune.hdr_white = 220; tune.hdr_boost = 80; tune.osd = 0;
}
static void demo_first_start()
{
    // 12-30 (user: the best of 1 to 3 layers): two layers with the local light, which moves less than 2.5 layers without it
    if (!ini_int(L"demo_v3", 0)) { ini_set(L"demo_v3", 1); ini_set(L"nr_layers", 4); ini_set(L"nr_power", 100); ini_set(L"nr_light", 100); }
    // 12-30 (the shop's RTX 5060 Ti: 109 a second and 79 at worst with 720p, 115 and 107 with 540p): the lighter motion size, and automatic quality
    if (!ini_int(L"demo_v4", 0)) { ini_set(L"demo_v4", 1); ini_set(L"vfg_res", 0); ini_set(L"vfg_quality", 3); }
    // 12-30 (user, after the shop's card: 115 and 103 at worst with DLSS 5 at 1080p, 119 and 116 at 720p): the faster DLSS 5 size
    if (!ini_int(L"demo_v5", 0)) { ini_set(L"demo_v5", 1); ini_set(L"nr_size", 0); }
    if (ini_int(L"demo_v2", 0)) return;
    for (auto k : {L"demo_v2", L"nr_looks_v2", L"guide_seen", L"nr_v2", L"nr_order_v2", L"vfgq_v2", L"start_window_v101"}) ini_set(k, 1);
    ini_set(L"nr_steps", 3);
    ini_set(L"vivid", 15); // 12-29 (user): an edition that already ran saved 65 and 120
    wchar_t u[MAX_PATH] = L"", v[600];
    GetEnvironmentVariableW(L"USERPROFILE", u, MAX_PATH);
    const std::wstring p = std::wstring(u) + L"\\AppData\\Local\\Peussok\\settings.ini";
    for (auto k : {L"device", L"sound_in", L"width", L"height", L"fps_x1000", L"pixel", L"fps_chosen", L"hdr_in", L"gpu_name", L"volume", L"audio_delay"})
        if (GetPrivateProfileStringW(L"app", k, L"", v, 600, p.c_str()) > 0 && !ini_int(k, 0) && ini_text(k, L"").empty()) ini_set(k, std::wstring(v));
    logf("demo edition: first start");
}
#endif
void demo_hdr() // the shop edition: HDR on in Windows as well, where the monitor has it
{
#ifdef PK_DEMO
    if (app.testing || !tune.hdr || hdr_state(app.window) != 1) return;
    ini_set(L"hdr_ours", 1);
    hdr_set(app.window, true);
#endif
}
void tuning_load()
{
#ifdef PK_DEMO
    demo_defaults();
    demo_first_start();
#endif
    for (size_t i = 0; i < sizeof first / sizeof first[0]; i++) first[i] = *entries[i].v;
    tune.model = default_model();
    for (auto &e : entries)
    {
        int v = ini_int(e.key, *e.v);
        if (v >= e.min && v <= e.max) InterlockedExchange(e.v, v);
    }
    if (tune.pace >= 2) tune.pace = 1; // "balanced" / "auto" of 12-02 test builds: even
    tune.model = model_by_id(tune.model)->id;
    if (tune.model == 100) tune.model = default_model(); // no longer offered
    // 12-05: every model saved its switches as soon as it was used, so a changed recommendation never reached anyone. Once: the
    // per-model values of the listed models start again from today's recommendation.
    // rec_ver 3 (12-05): the generated frame time and margin joined; values saved since rec_ver 2 are kept.
    // rec_ver 4 (12-05, user): the frame rhythm starts even for every model again
    const int was = global_protect() ? 4 : ini_int(L"rec_ver", 0);
    if (was < 4)
    {
        for (int m : {9, 0, 11, 12, 5, 18})
        {
            int hud, text, repair, pace, early, share, margin;
            protect_recommended(m, hud, text, repair);
            latency_recommended(m, pace, early);
            latency_recommended_more(m, share, margin);
            wchar_t k[32];
            swprintf(k, 32, L"pace_m%d", m); ini_set(k, pace);
            if (was >= 3) continue;
            swprintf(k, 32, L"share_m%d", m); ini_set(k, share);
            swprintf(k, 32, L"margin_m%d", m); ini_set(k, margin);
            if (was >= 2) continue;
            swprintf(k, 32, L"hud_m%d", m); ini_set(k, hud);
            swprintf(k, 32, text_key(m), (long)m); ini_set(k, text);
            swprintf(k, 32, L"repair_m%d", m); ini_set(k, repair);
            swprintf(k, 32, L"pace_m%d", m); ini_set(k, pace);
            swprintf(k, 32, L"early_m%d", m); ini_set(k, early);
        }
        ini_set(L"rec_ver", 4);
    }
    // 1.1.7 (12-09, user): VFG medium (the old default) blends two pictures where the motion is large (scooter in three, railings
    // twisted); low and high do not. The old default becomes automatic once; low or high chosen by hand stay.
    if (!global_protect() && !ini_int(L"vfgq_v2", 0))
    {
        if (tune.vfg_q == 1) InterlockedExchange(&tune.vfg_q, 3);
        ini_set(L"vfgq_v2", 1);
    }
    // 12-21 (user): DLSS 5 like the comparison with others: no skin softening (the auto mask off, real skin), no fast mode (it moved
    // last frame's change with the motion, shading swam off moving shadows). Once; a choice made after this stays.
    if (!global_protect() && !ini_int(L"nr_v2", 0))
    {
        InterlockedExchange(&tune.nr_skin, 0);
        InterlockedExchange(&tune.nr_fast, 0);
        ini_set(L"nr_skin", 0);
        ini_set(L"nr_fast", 0);
        ini_set(L"nr_v2", 1);
    }
    // 12-25 (user recordings of a fast turn): DLSS 5 on the originals first, the pictures are made from those. Laid over the made
    // pictures afterwards, its change was moved by our own motion search and came apart in blocks around hair, arms and shoulders.
    // Once; a choice made after this stays.
    if (!global_protect() && !ini_int(L"nr_order_v2", 0))
    {
        InterlockedExchange(&tune.nr_order, 1);
        ini_set(L"nr_order", 1);
        ini_set(L"nr_order_v2", 1);
    }
    // 1.1.1 (12-05, user): the making time got its own card (bit 11) beside latency; it shows where latency was shown
    if (!ini_int(L"cards_v2", 0))
    {
        if (app.cards >> 1 & 1) app.cards = app.cards | 1 << 11;
        ini_set(L"cards", (int)app.cards);
        ini_set(L"cards_v2", 1);
    }
    protect_load(tune.model);
    themes_load();
    if (ini_int(L"nr_steps", 0) == 2) // 12-29: ten steps of half a layer; before: 0.75, 1, 1.25, 1.5, 2 layers
    {
        static const int now[5] = {1, 2, 3, 3, 4};
        tune.nr_layers = now[std::min(5L, std::max(1L, (long)tune.nr_layers)) - 1];
        tuning_save();
        ini_set(L"nr_steps", 3);
    }
    if (ini_int(L"nr_steps", 0) != 3) // before 0.7.4 the strength meant whole layers
    {
        ini_set(L"nr_steps", 3);
        tune.nr_layers = 2;
        tune.nr_power = tune.nr_detail = tune.nr_tone = 100;
        tune.nr_keep = 0;
    }
    if (!ini_int(L"nr_looks_v2", 0)) // 12-27: the ready-made looks are gone (user); one of them left as it was goes back to the plain look, the strength stays
    {
        ini_set(L"nr_looks_v2", 1);
        static const int gone[3][4] = {{110, 90, 20, 0}, {120, 90, 30, 0}, {120, 100, 20, 1}}; // detail, light, colour kept, style
        for (auto &g : gone)
            if (tune.nr_detail == g[0] && tune.nr_tone == g[1] && tune.nr_keep == g[2] && tune.nr_style == g[3])
            {
                tune.nr_detail = tune.nr_tone = 100;
                tune.nr_keep = tune.nr_style = 0;
                tuning_save();
                break;
            }
    }
    app.device = ini_text(L"device", L"");
    app.sound_in = ini_text(L"sound_in", L"");
    app.want.w = ini_int(L"width", 0);
    app.want.h = ini_int(L"height", 0);
    app.want.fps = ini_int(L"fps_x1000", 0) / 1000.0;
    app.want.pixel = (Pixel)std::min(std::max(ini_int(L"pixel", 0), 0), (int)Pixel::yv12);
    app.want_rate = ini_int(L"fps_chosen", 0) != 0;
    app.sound = ini_int(L"sound", 1) != 0;
    app.hot_mods = ini_int(L"hotkey_mods", MOD_CONTROL | MOD_ALT);
    app.hot_vk = ini_int(L"hotkey_vk", 'G');
    rec_set_folder(ini_text(L"rec_folder", L""));
    app.show_panel = ini_int(L"panel", 1) != 0;
    app.show_data = ini_int(L"data", 1) != 0;
    app.start_on = ini_int(L"start_on", 0);
#ifdef PK_DEMO
    app.start_full = ini_int(L"start_full", 1);
#else
    app.start_full = ini_int(L"start_full", 2); // 0 as last time, 1 full screen, 2 window (the default since 1.0.1: no full screen by itself)
    if (ini_int(L"start_window_v101", 0) == 0) { ini_set(L"start_window_v101", 1); if (app.start_full == 0) app.start_full = 2; } // once, for settings from before
#endif
    app.awake = ini_int(L"awake", 1) != 0;
    app.topmost = ini_int(L"topmost", 0) != 0;
    app.see_through = ini_int(L"see_through", 1) != 0;
    app.overlay = ini_int(L"overlay", 0) != 0;
}
void tuning_reset_keys(std::initializer_list<const wchar_t *> keys)
{
    for (auto k : keys)
        for (size_t i = 0; i < sizeof first / sizeof first[0]; i++)
            if (!wcscmp(entries[i].key, k)) InterlockedExchange(entries[i].v, first[i]);
    for (auto k : keys) if (!wcscmp(k, L"model")) tune.model = default_model();
    for (auto k : keys) if (!wcscmp(k, L"text")) { protect_reset(); break; }
    tuning_save();
}
void tuning_reset()
{
    LONG on = tune.on;
    for (size_t i = 0; i < sizeof first / sizeof first[0]; i++) InterlockedExchange(entries[i].v, first[i]);
    tune.on = on;
    tune.model = default_model();
    protect_reset();
    app.want = VideoFormat();
    app.sound = app.awake = app.see_through = app.show_panel = app.show_data = true;
    app.topmost = false;
    app.sound_in.clear();
    app.hot_mods = MOD_CONTROL | MOD_ALT;
    app.hot_vk = 'G';
    app.start_on = 0;
#ifdef PK_DEMO
    app.start_full = 1;
#else
    app.start_full = 2; // a window
#endif
    app_language = 0;
    theme_image(L"");
    theme_use(0);
    app_autostart(false);
    app_hotkey();
    app_topmost();
    tuning_save();
    demo_hdr();
    app_open();
}
static const wchar_t *run_key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
bool app_autostart()
{
    wchar_t v[MAX_PATH * 4];
    DWORD n = sizeof v;
    return !RegGetValueW(HKEY_CURRENT_USER, run_key, L"Peussok", RRF_RT_REG_SZ, nullptr, v, &n) && wcsstr(v, (exe_dir() + L"\\").c_str());
}
void app_autostart(bool on)
{
    wchar_t p[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, p, MAX_PATH * 4);
    std::wstring v = L"\"" + std::wstring(p, n) + L"\"";
    if (on) RegSetKeyValueW(HKEY_CURRENT_USER, run_key, L"Peussok", REG_SZ, v.c_str(), (DWORD)((v.size() + 1) * 2));
    else RegDeleteKeyValueW(HKEY_CURRENT_USER, run_key, L"Peussok");
}
// 11-30: full screen stays above the taskbar while another window is used on a different monitor. Below anything, Windows
// composes the full screen (G-SYNC stops, 5-12 ms later, some 4x pictures never shown); above it stays a direct flip.
// A window opened on the same monitor comes in front as usual.
static bool full_above()
{
    if (!app.fullscreen || IsIconic(app.window)) return false;
    HWND f = GetForegroundWindow();
    if (!f || f == app.window || GetAncestor(f, GA_ROOTOWNER) == app.window) return true;
    return MonitorFromWindow(f, MONITOR_DEFAULTTONULL) != MonitorFromWindow(app.window, MONITOR_DEFAULTTONEAREST);
}
static int above = -1;
void app_topmost()
{
    bool on = app.fullscreen ? full_above() : app.topmost;
    above = app.fullscreen ? on : -1;
    SetWindowPos(app.window, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    HWND f = GetForegroundWindow(); // leaving the top, NOTOPMOST alone would keep the full screen over the window just opened
    if (app.fullscreen && !on && f && f != app.window && !(GetWindowLongW(f, GWL_EXSTYLE) & WS_EX_TOPMOST))
        SetWindowPos(app.window, f, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}
static void watch_above()
{
    if (app.fullscreen && (int)full_above() != above) {
        app_topmost();
        wchar_t c[64] = L""; GetClassNameW(GetForegroundWindow(), c, 64);
        logf("app: full screen %s (front %ls)", above ? "above" : "below", c);
    }
    else if (!app.fullscreen && above >= 0) app_topmost();
}
void tuning_save()
{
    if (bench_running) return; // the benchmark borrows the settings
    protect_save();
    for (auto &e : entries) ini_set(e.key, (int)*e.v);
    ini_set(L"device", app.device);
    ini_set(L"sound_in", app.sound_in);
    ini_set(L"width", app.want.w);
    ini_set(L"height", app.want.h);
    ini_set(L"fps_x1000", (int)(app.want.fps * 1000 + 0.5));
    ini_set(L"pixel", (int)app.want.pixel);
    ini_set(L"fps_chosen", app.want_rate ? 1 : 0);
    ini_set(L"sound", app.sound);
    ini_set(L"hotkey_mods", app.hot_mods);
    ini_set(L"hotkey_vk", app.hot_vk);
    ini_set(L"panel", app.show_panel);
    ini_set(L"data", app.show_data);
    ini_set(L"start_on", app.start_on);
    ini_set(L"start_full", app.start_full);
    ini_set(L"awake", app.awake);
    ini_set(L"topmost", app.topmost);
    ini_set(L"see_through", app.see_through);
    ini_set(L"overlay", app.overlay);
    if (!GetEnvironmentVariableW(L"PKAPP_LANG", nullptr, 0)) ini_set(L"language", (int)app_language);
}

// ---- input ----
void app_refresh_devices()
{
    app.devices = capture_devices();
    app.sound_devices = sound_devices();
    for (auto &d : screen_devices()) app.devices.push_back(d);
    bool known = false;
    std::wstring name = ini_text(L"device_name", L"");
    for (auto &d : app.devices)
        if (d.path == app.device)
        {
            known = true;
            if (name != d.name) ini_set(L"device_name", d.name);
        }
    if (known || app.devices.empty() || app.device.rfind(L"window:", 0) == 0) return; // a taken window is not in the list
    if (screen_path(app.device)) { logf("app: chosen input not found: %ls", app.device.c_str()); for (auto &d : app.devices) if (screen_path(d.path) && d.path.rfind(L"window:", 0) != 0) logf("app:   have %ls", d.path.c_str()); }
    if (!app.device.empty() && !name.empty()) // the chosen card is unplugged: only the same one at another socket takes its place
    {
        for (auto &d : app.devices)
            if (d.name == name) { app.device = d.path; return; }
        return;
    }
    // first choice: a capture card, then anything that is not a virtual camera or a webcam
    auto has = [](const std::wstring &s, const wchar_t *t) { return wcsstr(s.c_str(), t) != nullptr; };
    const Device *best = nullptr;
    int score = -1;
    for (auto &d : app.devices)
    {
        if (screen_path(d.path)) continue; // a monitor or a window only when chosen
        int s = d.name.empty() || has(d.name, L"가상") ? 0 : has(d.name, L"카메라") || has(d.name, L"캠") ? 1 : has(d.name, L"Virtual") || has(d.name, L"OBS") || has(d.name, L"VTube") ? 0 : has(d.name, L"AVerMedia") || has(d.name, L"Elgato") || has(d.name, L"Capture") || has(d.name, L"Game") || has(d.name, L"Cam Link") ? 3 : has(d.name, L"cam") || has(d.name, L"CAM") || has(d.name, L"Cam") ? 1 : 2;
        if (s > score) { score = s; best = &d; }
    }
    if (best && score >= (app.device.empty() ? 2 : 3)) app.device = best->path; // a card that is unplugged stays the chosen one; a webcam is never taken unasked
}
void app_open()
{
    if (bench_running) return;
    if (app.devices.empty()) app_refresh_devices();
    capture.close();
    screen.close();
    video_no_signal();
    screen_exclude_own(false); // until the program lies over what is taken
    if (screen_path(app.device))
    {
        app.problem = screen.open(app.device, app.sound, &sink);
        app.formats.clear();
        app.current = screen.video();
        app.audio = screen.audio();
        app.sound_name.clear();
        if (!app.problem.empty()) logf("app: %ls", app.problem.c_str());
        return;
    }
    if (app.device.empty()) { app.problem = tr(L"캡처보드가 없어요 · PC 게임은 홈에서 골라 쓸 수 있어요", L"No capture card · a PC game can be chosen on the home page"); return; }
    VideoFormat want = app.want;
    app.problem = capture.open(app.device, want, app.sound, &sink, app.sound_in);
    app.sound_name = capture.sound_name;
    app.formats = capture.formats;
    app.current = capture.video();
    app.audio = capture.audio();
    if (!app.problem.empty()) logf("app: %ls", app.problem.c_str());
}

// ---- window ----
static WINDOWPLACEMENT before_full = {sizeof before_full};
static void fill_monitor()
{
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(app.window, MONITOR_DEFAULTTONEAREST), &mi);
    SetWindowPos(app.window, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
}
void app_fullscreen(bool on)
{
    if (on == app.fullscreen) return;
    if (on && app.bench_page) { if (bench_running) return; app.bench_page = false; }
    app.fullscreen = on;
    LONG style = GetWindowLongW(app.window, GWL_STYLE);
    if (on)
    {
        GetWindowPlacement(app.window, &before_full);
        SetWindowLongW(app.window, GWL_STYLE, (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        fill_monitor();
    }
    else
    {
        SetWindowLongW(app.window, GWL_STYLE, (style & ~WS_POPUP) | (WS_OVERLAPPEDWINDOW & ~WS_SYSMENU));
        SetWindowPlacement(app.window, &before_full);
        SetWindowPos(app.window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    if (!on && ui_open()) ui_toggle();
    if (app.topmost) app_topmost();
    app_screen_changed();
    ini_set(L"fullscreen", on);
}
void app_generation(bool on)
{
    if (bench_running) return; // it needs it as it is
    InterlockedExchange(&tune.on, on);
    ini_set(L"on", on);
    logf("app: generation %s", on ? "on" : "off");
    if (on) gpu_wake("generation on"); // 12-03: a card left at a low clock while only originals were shown (gpuwake.cpp)
}
void app_hotkey()
{
    UnregisterHotKey(app.window, 1);
    app.hot_ok = app.hot_vk && !app.hot_capture && RegisterHotKey(app.window, 1, (UINT)app.hot_mods | MOD_NOREPEAT, (UINT)app.hot_vk);
    UnregisterHotKey(app.window, 2);
    RegisterHotKey(app.window, 2, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'R'); // recording
    UnregisterHotKey(app.window, 3);
    RegisterHotKey(app.window, 3, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'P'); // recording: pause / go on
    UnregisterHotKey(app.window, 4);
    RegisterHotKey(app.window, 4, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'O'); // 1.1.2: overlay mode on / off
    UnregisterHotKey(app.window, 5);
    RegisterHotKey(app.window, 5, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'D'); // 12-31: DLSS 5 on / off, from inside a PC game
}
// Recording the picture on or off; why it could not start is shown on the recording card.
void app_video_record(bool on)
{
    if (on)
    {
        std::wstring e = rec_start();
        if (!e.empty()) logf("rec: %ls", e.c_str());
    }
    else rec_stop();
    if (app.window) InvalidateRect(app.window, nullptr, FALSE);
}
std::wstring app_hotkey_name()
{
    if (!app.hot_vk) return tr(L"없음", L"None");
    std::wstring s;
    if (app.hot_mods & MOD_CONTROL) s += L"Ctrl + ";
    if (app.hot_mods & MOD_ALT) s += L"Alt + ";
    if (app.hot_mods & MOD_SHIFT) s += L"Shift + ";
    wchar_t k[32];
    if ((app.hot_vk >= 'A' && app.hot_vk <= 'Z') || (app.hot_vk >= '0' && app.hot_vk <= '9')) swprintf(k, 32, L"%c", app.hot_vk);
    else if (app.hot_vk >= VK_F1 && app.hot_vk <= VK_F24) swprintf(k, 32, L"F%d", app.hot_vk - VK_F1 + 1);
    else if (!GetKeyNameTextW((LONG)(MapVirtualKeyW((UINT)app.hot_vk, MAPVK_VK_TO_VSC) << 16), k, 32)) swprintf(k, 32, L"0x%02X", app.hot_vk);
    return s + k;
}

// ---- numbers ----
static double shown_fps, source_fps;
static double made_fps, repeats;
double app_shown_fps() { return shown_fps; }
double app_source_fps() { return source_fps; }
double app_made_fps() { return made_fps; }
double app_repeat_percent() { return repeats; }
void app_screen_changed()
{
    ui_layout();
    InvalidateRect(app.window, nullptr, FALSE);
}
// the rate Windows composes at. With NVIDIA's G-SYNC for windows on, a 프쏙 window in front made Windows compose
// at 60 Hz on a 160 Hz monitor (DWM timing 10000000/166666, twice): at 4x half of the pictures never reached the screen.
// Shown with "composed" so the reason can be seen; 0 when not known. (1.0.3; 1.0.4 was made from an older copy and lost it, 1.0.5 again)
double app_compose_hz()
{
    static ULONGLONG at; static double hz;
    if (GetTickCount64() - at < 1000) return hz;
    at = GetTickCount64();
    DWM_TIMING_INFO ti = {}; ti.cbSize = sizeof ti;
    hz = SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti)) && ti.rateRefresh.uiDenominator ? (double)ti.rateRefresh.uiNumerator / ti.rateRefresh.uiDenominator : 0;
    return hz;
}
bool app_compose_slow() { double c = app_compose_hz(); return num.composed == 1 && c > 0 && num.hz_mhz > 0 && c < num.hz_mhz / 1000.0 - 5; }
std::wstring app_monitor_name()
{
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(MonitorFromWindow(app.window, MONITOR_DEFAULTTONEAREST), (MONITORINFO *)&mi);
    DISPLAY_DEVICEW d{};
    d.cb = sizeof d;
    if (!EnumDisplayDevicesW(mi.szDevice, 0, &d, 0)) return mi.szDevice;
    return d.DeviceString;
}
// ---- numbers to a file, one line a second ----
static FILE *record;
void app_record(bool on)
{
    if (record) { fclose(record); record = nullptr; }
    app.recording = false;
    if (!on) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"\\numbers-%04d%02d%02d-%02d%02d%02d.csv", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    record = _wfopen((data_dir() + name).c_str(), L"w");
    if (!record) return;
    fputs("time,model,multiplier,on,source_fps,made_fps,shown_fps,latency_ms,latency_max_ms,ready_ms,generate_ms,hud_ms,share_ms,skipped,late,dropped,cuts,cpu_pct,cpu_app_pct,cpu_mhz,cpu_w,ram_gb,ram_app_gb,gpu_pct,gpu_mhz,mem_mhz,gpu_w,gpu_c,vram_gb,vram_app_gb\n", record);
    app.recording = true;
}
static void record_line()
{
    if (!record) return;
    SysLive s = sys_live();
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(record, "%02d:%02d:%02d,%ld,%ld,%ld,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%lld,%lld,%lld,%lld,%.1f,%.1f,%.0f,%.1f,%.2f,%.2f,%.0f,%.0f,%.0f,%.1f,%.0f,%.2f,%.2f\n", t.wHour, t.wMinute, t.wSecond, tune.model, tune.mult, tune.on, source_fps, made_fps, shown_fps,
            num.latency.get(), num.lat_peak / 1000.0, num.ready.get(), num.generate.get(), num.hud.get(), num.share.get(), (long long)num.skipped, (long long)num.late, (long long)num.dropped, (long long)num.cuts, (double)s.cpu, (double)s.cpu_app,
            (double)s.cpu_mhz, (double)s.cpu_w, (double)s.ram_used, (double)s.ram_app, (double)s.gpu, (double)s.gpu_mhz, (double)s.mem_mhz, (double)s.gpu_w, (double)s.gpu_temp, (double)s.vram_used, (double)s.vram_app);
    fflush(record);
}
// ---- benchmark ----
void app_bench(bool full)
{
    if (bench_running) return;
    capture.close();
    screen.close();
    bench_start(full);
}
static void bench_check()
{
    static bool was;
    bool now = bench_running != 0;
    if (was && !now)
    {
        bench_finish();
        video_no_signal();
        app_open();
        app_screen_changed();
    }
    was = now;
}
static void count_rates()
{
    static LONGLONG t;
    static LONG64 shown, sources, made, captured;
    LONGLONG now = qpc();
    if (t && ms_of(now - t) >= 1900)
    {
        shown_fps = 1000.0 * (double)(num.shown - shown) / ms_of(now - t);
        source_fps = 1000.0 * (double)(num.sources - sources) / ms_of(now - t);
        made_fps = 1000.0 * (double)(num.made_count - made) / ms_of(now - t);
        repeats = num.captured > captured ? 100.0 * (1.0 - (double)(num.sources - sources) / (double)(num.captured - captured)) : 0;
        // 12-18 (user: "4배에서 왜 자꾸 100~90으로 떨어지는지"): a replay at a steady 30 holds 116-120, so the cause is only seen
        // in a real game. Every build writes one line when the shown rate falls under 85% of the wanted one (the game's rate times
        // the multiplier), with what was lost in those 2 seconds; and one when the game itself slows, so the two can be told apart.
        static LONG64 l_made, l_skip, l_drop, l_late, l_cuts; static ULONGLONG l_said, g_said;
        const int mult = model_by_id(tune.model)->multi ? std::max(1, std::min((int)tune.mult, video_mult_now())) : 2;
        static ULONGLONG ready_at; // the first seconds after the engine is ready warm up (48-78 of 118 in a replay): not written
        if (num.engine_state != 2 || !tune.on) ready_at = 0; else if (!ready_at) ready_at = GetTickCount64();
        if (tune.on && app.signal && num.engine_state == 2 && ready_at && GetTickCount64() - ready_at > 8000 && mult >= 2 && source_fps > 5)
        {
            const double want = source_fps * mult;
            if (shown_fps < 0.85 * want && GetTickCount64() - l_said > 5000)
            {
                l_said = GetTickCount64();
                logf("low: shown %.1f of %.0f (game %.1f x%d) | in 2 s made %lld skipped %lld dropped %lld late %lld cuts %lld | gen %.1f ms short %d gpu %.0f%% vrr %ld composed %ld",
                     shown_fps, want, source_fps, mult, (long long)(num.made_count - l_made), (long long)(num.skipped - l_skip), (long long)(num.dropped - l_drop),
                     (long long)(num.late - l_late), (long long)(num.cuts - l_cuts), num.generate.get(), (int)((LONG)(GetTickCount64() / 100) - num.gen_short < 20), (double)sys_live().gpu, (long)num.vrr, (long)num.composed);
            }
            if (source_fps < 27 && source_fps > 10 && repeats > 0 && GetTickCount64() - g_said > 10000)
            {
                g_said = GetTickCount64();
                logf("low: the game itself %.1f fps (shown %.1f, pictures repeated %.0f%%)", source_fps, shown_fps, repeats);
            }
        }
        l_made = num.made_count; l_skip = num.skipped; l_drop = num.dropped; l_late = num.late; l_cuts = num.cuts;
    }
    else if (t) return;
    t = now;
    shown = num.shown;
    sources = num.sources;
    made = num.made_count;
    captured = num.captured;
}
std::wstring app_status_line()
{
    wchar_t t[256];
    if (!app.problem.empty()) return app.problem;
    if (!app.signal) return tr(L"입력 신호 대기 중", L"Waiting for a signal");
    if (!tune.on) swprintf(t, 256, tr(L"꺼짐 · 원본 %.0f fps", L"Off · source %.0f fps"), source_fps);
    else if (num.engine_state == 1) swprintf(t, 256, tr(L"%ls 준비 중", L"Loading %ls"), model_by_id(tune.model)->name);
    else if (num.too_slow) swprintf(t, 256, tr(L"%ls은(는) 이 컴퓨터에서 느려요", L"%ls is too slow here"), model_by_id(tune.model)->name);
    else if (num.engine_state == -1) swprintf(t, 256, tr(L"%ls을(를) 쓸 수 없어요: %hs", L"%ls is not available: %hs"), model_by_id(tune.model)->name, video_engine_error().c_str());
    else swprintf(t, 256, tr(L"켜짐 · %.0f → %.0f fps", L"On · %.0f → %.0f fps"), source_fps, shown_fps);
    return t;
}
static void update_label()
{
    std::wstring text;
    wchar_t line[200];
    std::wstring notice = guard_notice();
    // 12-11 (user: "이게 뜨지 않게 해줘"): "generation too slow" is no longer written over the picture; the home screen still shows it (ui.cpp)
    if (bench_running) text = std::wstring(tr(L"벤치마크 ", L"Benchmark ")) + (bench_model_now >= 0 ? models[bench_model_now].name : bench_model_now == -2 ? L"DLSS 5" : L"") + L" · " + bench_size_name(bench_size_now);
    else if (!app.problem.empty() || !app.signal) text = app_status_line() + (app.signal ? L"" : tr(L"\nF1: 설정", L"\nF1: settings"));
    else if (tune.osd)
    {
        swprintf(line, 200, L"%.0f / %.0f fps", source_fps, shown_fps);
        text = line;
        if (tune.osd >= 2)
        {
            if (latency_is_gen()) swprintf(line, 200, tr(L"\n지연 %.1f ms · 생성 %.1f ms (%d장)", L"\nlatency %.1f ms · making %.1f ms (%d)"), num.latency.get(), latency_shown(), made_per_pair());
            else swprintf(line, 200, tr(L"\n지연 %.1f ms (입력→출력)", L"\nlatency %.1f ms (arrival→screen)"), num.latency.get());
            text += line;
            // how the picture reaches the screen: G-SYNC follows the pictures only when Windows does not compose them
            // (full screen, nothing over it); composed, every picture waits for the next fixed refresh
            if (num.composed >= 0)
            {
                text += num.composed ? tr(L" · 화면 합성", L" · composed") : num.vrr == 2 ? tr(L" · G-SYNC", L" · G-SYNC") : tr(L" · 직접 표시", L" · direct");
                if (app_compose_slow()) { swprintf(line, 200, tr(L" %.0fHz (일부 프레임 안 보임)", L" %.0f Hz (some pictures not shown)"), app_compose_hz()); text += line; }
            }
            if (tune.on && num.engine_state == 2)
            {
                swprintf(line, 200, tr(L"\n생성 %.1f · 준비 %.1f · HUD %.1f · 표시 %.1f ms", L"\ngen %.1f · ready %.1f · HUD %.1f · shown %.1f ms"), num.generate.get(), num.ready.get(), num.hud.get(), num.share.get());
                text += line;
            }
            if (tune.osd == 3)
            {
                SysLive s = sys_live();
                swprintf(line, 200, L"\nGPU %.0f%% · %.0f MHz · %.0f W · %.0f°C · %.1f GB\nCPU %.0f%% · %.0f MHz · %.0f W   RAM %.1f GB", (double)s.gpu, (double)s.gpu_mhz, (double)s.gpu_w, (double)s.gpu_temp, (double)s.vram_used, (double)s.cpu, (double)s.cpu_mhz, (double)s.cpu_w, (double)s.ram_used);
                text += line;
            }
            swprintf(line, 200, L"\n%ls", tune.on ? model_by_id(tune.model)->name : L"-");
            text += line;
        }
    }
    if (!notice.empty()) text = notice + (text.empty() ? L"" : L"\n") + text;
    RECT r;
    GetClientRect(app.view, &r);
    static ULONGLONG said;
    if (tune.osd == 3 && notice.empty() && GetTickCount64() - said < 950) return; // many lines: once a second
    said = GetTickCount64();
    bool words = bench_running || !app.problem.empty() || !app.signal || !notice.empty(); // something to read, not only numbers
    video_set_label(text, std::max(12, (int)r.bottom * (words ? 19 : 13) / 1080));
}
// Is everything still alive? Called four times a second.
static void watch()
{
    static ULONGLONG loading, dead;
    static LONG64 made;
    ULONGLONG now = GetTickCount64();
    if (video_lost()) guard_restart("the graphics device is gone");
    if (video_stuck_seconds() > (bench_running ? 12.0 : std::max(1.5, num.generate.get() * 0.008))) // 12-23: a card out of memory takes seconds for a picture; in the benchmark that is a result ("too slow"), not a fault
        guard_restart("a picture is stuck in the engine");
    if (num.engine_state != 1) loading = 0;
    else if (!loading) loading = now;
    else if (now - loading > 60000) guard_restart("the engine does not finish loading");
    // pictures come, generation is on and ready, but none is made
    bool should = tune.on && num.engine_state == 2 && !num.too_slow && app.signal && !bench_running && source_fps > 10;
    if (!should || num.made_count != made) dead = now;
    made = num.made_count;
    if (should && now - dead > 4000) { dead = now; video_engine_restart(); }
}
// 1.1.2: the overlay follows the game window (also on the 66 ms timer, so it keeps up while the window is moved)
static void overlay_step() { RECT none{}; overlay_tick(app.overlay && screen.running(), screen.running() ? screen.area() : none); }
// 12-23 (user: "켜 줘"; RX 6600, FSR 3.1 1080p: 65-74 of 180 pictures lost at the clock AMD's driver chose, none while kept busy):
// with FSR a card of another maker is kept at its clock as long as pictures are made. Not with RIFE: it got slower beside it.
static void hold_step()
{
    static LONG64 made;
    static ULONGLONG made_at;
    static bool held;
    if (bench_running) { held = false; made_at = 0; return; } // the benchmark switches it itself
    const ULONGLONG now = GetTickCount64();
    if (num.made_count != made) { made = num.made_count; made_at = now; }
    const int family = num.engine_state == 2 && num.engine_model >= 0 ? model_by_id(num.engine_model)->family : -1;
    const bool on = tune.on && app.signal && (family == FAMILY_FSR3 || family == FAMILY_AMDFG) && made_at && now - made_at < 10000 && gpu_hold_possible();
    if (on == held) return;
    held = on;
    gpu_hold(on);
    logf("gpu-hold: %s", on ? "on with FSR" : "off");
}
static void tick()
{
    count_rates();
    watch();
    hold_step();
    watch_above();
    bool signal = ms_of(qpc() - num.last_arrival) < 1500 && num.captured > 0;
    if (signal != app.signal) { app.signal = signal; logf("app: signal %d", signal); if (!signal) video_no_signal(); }
    static ULONGLONG retry;
    static ULONGLONG silent;
    bench_check();
    bool open = capture.running() || screen.running();
    overlay_step();
    if (!screen.running()) screen_exclude_own(false);
    else
    {
        VideoFormat v = screen.video();
        if (v.w) app.current = v;
        // Left out of the capture only while the program covers what is taken in full screen (it would take itself); a window
        // always stays visible to remote desktop programs, OBS and screenshots.
        RECT a = screen.area(), w, x;
        GetWindowRect(app.window, &w);
        bool over = app.fullscreen && IntersectRect(&x, &a, &w); // only full screen: a window stays reachable (it then shows itself, as an OBS preview does)
        screen_exclude_own(over);
    }
    // 3070 test build (12-01): the card sometimes stops sending pictures while it stays open (no driver error; opening it again
    // brings them back at once). The picture stays 3 s, then goes black: the first try is after 2.5 s (it used to wait 8 s, the
    // whole time black), later ones keep the 8 s between them for a console that is really off.
    // Only a card that had already been sending pictures since it was opened: a card still starting up, or a source changing its mode
    // (HDMI sync takes 2-4 s), keeps the old 8 s. Measured on the 3070 PC (12-01): entering full screen once stopped the card; opened
    // again after 2.5 s it was back at once.
    static int tries; // since the last picture
    static bool had; // pictures since the card was opened
    if (signal) { tries = 0; had = true; }
    if (!open) had = false;
    if (signal || !open) silent = GetTickCount64();
    if (!bench_running && !app.testing && GetTickCount64() - retry > 3000 && (!open || GetTickCount64() - silent > (had && !tries ? 2500u : 8000u))) // unplugged, or in use by another program
    {
        if (open) logf("capture: no picture for %.1f s, opening the card again", (GetTickCount64() - silent) / 1000.0);
        tries++;
        had = false;
        retry = silent = GetTickCount64();
        app_refresh_devices();
        app_open();
    }
    SetThreadExecutionState(signal && app.awake ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
    update_label();
    if (video_mult_take_save()) tuning_save(); // 12-12: the multiplier lowered by itself (video.cpp)
    sys_want(ui_needs_numbers() || tune.osd == 3 || app.recording || bench_running);
    static ULONGLONG second;
    if (GetTickCount64() - second >= 1000) { second = GetTickCount64(); record_line(); }
    ui_tick();
    static int reopen = GetEnvironmentVariableW(L"PKAPP_REOPEN", nullptr, 0) ? 1 : 0; // tests: the card again and again, in other sizes
    static ULONGLONG reopened;
    if (reopen && GetTickCount64() - reopened > 2500)
    {
        static const int sizes[4][3] = {{3840, 2160, 1}, {1920, 1080, 3}, {2560, 1440, 1}, {3840, 2160, 2}};
        reopened = GetTickCount64();
        const int *z = sizes[reopen++ & 3];
        app.want.w = z[0];
        app.want.h = z[1];
        app.want.pixel = (Pixel)z[2];
        app_open();
    }
    static int stats = -1;
    if (stats < 0) { wchar_t v[4]; stats = GetEnvironmentVariableW(L"PKAPP_STATS", v, 4) ? 1 : 0; }
    static ULONGLONG said;
    if (stats && GetTickCount64() - said > 2000)
    {
        said = GetTickCount64();
        logf("stats screen=%.2f %s", num.on_screen.get(), nr_stats().c_str());
        logf("stats gen_shown=%.2f picture=%.2f picture_wall=%.2f made=%d", latency_shown(), num.picture.get(), num.picture_wall.get(), made_per_pair());
        logf("stats src=%.1f shown=%.1f lat=%.2f copy=%.2f ready=%.2f gen=%.2f hud=%.2f made=%.2f share=%.2f early=%.0f%% ahead=%.0f%% every=%.1f | sources=%lld made=%lld skipped=%lld dropped=%lld late=%lld cuts=%lld flow=%ld audio=%.0fms gaps=%lld gpu=%.0f%% vrr=%ld composed=%ld dwm=%.0f slow=%d",
             source_fps, shown_fps, num.latency.get(), num.copy.get(), num.ready.get(), num.generate.get(), num.hud.get(), num.made.get(), num.share.get(), num.early.get(), num.ahead.get(), num.interval.get(), (long long)num.sources, (long long)num.made_count,
             (long long)num.skipped, (long long)num.dropped, (long long)num.late, (long long)num.cuts, num.flow, audio_buffer_ms(), (long long)audio_gaps, (double)sys_live().gpu, (long)num.vrr, (long)num.composed, app_compose_hz(), (int)app_compose_slow());
    }
}

static ULONGLONG moved;
static POINT last_mouse;
static void mouse_moved(POINT p)
{
    if (p.x != last_mouse.x || p.y != last_mouse.y) { last_mouse = p; moved = GetTickCount64(); }
}
// The picture: a child window that only shows; keys stay with the program window.
static LRESULT CALLBACK view_proc(HWND w, UINT m, WPARAM a, LPARAM b)
{
    switch (m)
    {
    case WM_SIZE: video_resized(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ValidateRect(w, nullptr); video_resized(); return 0;
    case WM_LBUTTONDOWN: SetFocus(app.window); return 0;
    case WM_LBUTTONDBLCLK: app_fullscreen(!app.fullscreen); return 0;
    case WM_RBUTTONUP: ui_toggle(); return 0;
    case WM_MOUSEMOVE:
    {
        POINT p = {GET_X_LPARAM(b), GET_Y_LPARAM(b)};
        mouse_moved(p);
        break;
    }
    case WM_SETCURSOR:
        if (app.fullscreen && !ui_open() && GetTickCount64() - moved > 2000) { SetCursor(nullptr); return TRUE; }
        break;
    }
    return DefWindowProcW(w, m, a, b);
}
static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b)
{
    LRESULT r = 0;
    if (ui_message(w, m, a, b, r)) return r;
    switch (m)
    {
    case WM_SIZE: if (a != SIZE_MINIMIZED) { ui_layout(); InvalidateRect(w, nullptr, FALSE); } return 0;
    case WM_ERASEBKGND: return 1;
    case WM_GETMINMAXINFO:
    {
        UINT dpi = GetDpiForWindow(w);
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
        ((MINMAXINFO *)b)->ptMinTrackSize = {std::min<LONG>(MulDiv(980, (int)dpi, 96), mi.rcWork.right - mi.rcWork.left), std::min<LONG>(MulDiv(660, (int)dpi, 96), mi.rcWork.bottom - mi.rcWork.top)}; // a small or strongly scaled screen
        return 0;
    }
    case WM_HOTKEY:
        if (a == 2) app_video_record(!rec_on());
        else if (a == 3) { rec_pause(!rec_paused()); InvalidateRect(app.window, nullptr, FALSE); }
        else if (a == 5) { InterlockedExchange(&tune.nr, !tune.nr); tuning_save(); InvalidateRect(app.window, nullptr, FALSE); }
        else if (a == 4) { app.overlay = !app.overlay; tuning_save(); InvalidateRect(app.window, nullptr, FALSE); }
        else app_generation(!tune.on);
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (a == VK_F1) ui_toggle();
        else if (a == VK_F11 || (a == VK_RETURN && m == WM_SYSKEYDOWN)) app_fullscreen(!app.fullscreen);
        else if (a == VK_ESCAPE) { if (ui_guide_escape()) {} else if (ui_open()) ui_toggle(); else if (app.fullscreen) app_fullscreen(false); else if (app.bench_page && !bench_running) { app.bench_page = false; app_screen_changed(); } }
        else if (a == 'G' && m == WM_KEYDOWN) app_generation(!tune.on);
        else if (a == 'M') InterlockedExchange(&audio_mute, !audio_mute);
        else if (a == VK_UP || a == VK_DOWN) InterlockedExchange(&audio_volume, std::min(100L, std::max(0L, audio_volume + (a == VK_UP ? 5L : -5L))));
        else break;
        return 0;
    case WM_SYSCHAR: if (a == VK_RETURN) return 0; break;
    case WM_TIMER:
        if (a == 2) { ui_animate(); overlay_step(); return 0; }
        tick();
        if (app.fullscreen && !ui_open() && GetTickCount64() - moved > 2000 && GetForegroundWindow() == w) SetCursor(nullptr);
        return 0;
    case WM_DISPLAYCHANGE:
        if (app.fullscreen) fill_monitor();
        else app_screen_changed();
        return 0;
    case WM_DPICHANGED:
    {
        if (app.fullscreen) { fill_monitor(); return 0; }
        RECT *r = (RECT *)b;
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_CLOSE:
        guard_clean_exit();
        if (bench_running) { bench_cancel(); bench_finish(); }
        DestroyWindow(w);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

// 12-11 (user: "이런 내부 스위치는 공개 버전 만들 때 빼야 한다"): the public build (Build-Release.ps1, -DPK_PUBLIC) drops every
// PKAPP_* / PK_* variable it was started with, so no test switch can change it; the program sets its own PK_* ones later
// (PK_VFG_MODE, PK_GPU_LUID ...), after this. The guard's child gets the cleaned set too.
#ifdef PK_PUBLIC
static void drop_test_switches()
{
    std::vector<std::wstring> names;
    if (wchar_t *e = GetEnvironmentStringsW())
    {
        for (wchar_t *p = e; *p; p += wcslen(p) + 1)
            if (!_wcsnicmp(p, L"PKAPP_", 6) || !_wcsnicmp(p, L"PK_", 3)) /* 12-26: names are not case-sensitive */ { const wchar_t *q = wcschr(p, L'='); if (q) names.emplace_back(p, (size_t)(q - p)); }
        FreeEnvironmentStringsW(e);
    }
    for (auto &n : names) { SetEnvironmentVariableW(n.c_str(), nullptr); _wputenv_s(n.c_str(), L""); }
}
#endif
bool app_first_run;
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int)
{
#ifdef PK_PUBLIC
    drop_test_switches();
#endif
    portable_setup();
    if (!wcsstr(cmd, L"--child") && !GetEnvironmentVariableW(L"PKAPP_NO_GUARD", nullptr, 0)) return guard_main(cmd);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HANDLE one = CreateMutexW(nullptr, FALSE, L"PeussokAppOne");
    if (GetLastError() == ERROR_ALREADY_EXISTS && !GetEnvironmentVariableW(L"PKAPP_FAKE", nullptr, 0) && !GetEnvironmentVariableW(L"PKAPP_SECOND", nullptr, 0)) // tests: a second one
    {
        HWND h = FindWindowW(L"PeussokApp", nullptr);
        if (h) { if (IsIconic(h)) ShowWindow(h, SW_RESTORE); SetForegroundWindow(h); }
        return 0;
    }
    log_open();
    logf("Peussok %ls", APP_VERSION);
    SetUnhandledExceptionFilter([](EXCEPTION_POINTERS *e) -> LONG {
        HMODULE m = nullptr; wchar_t name[MAX_PATH] = L"?"; // 11-30: which file, so crashes inside an engine DLL can be found
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)e->ExceptionRecord->ExceptionAddress, &m);
        if (m) GetModuleFileNameW(m, name, MAX_PATH);
        const wchar_t *base = wcsrchr(name, L'\\');
        logf("crash 0x%08lx at %ls+0x%llx thread %lu", (unsigned long)e->ExceptionRecord->ExceptionCode, base ? base + 1 : name, (unsigned long long)((char *)e->ExceptionRecord->ExceptionAddress - (char *)m), GetCurrentThreadId());
        return EXCEPTION_CONTINUE_SEARCH;
    });
    guard_child_begin(cmd);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    timeBeginPeriod(1);
    app_first_run = ini_int(L"model", -1) < 0 && !ini_int(L"guide_seen", 0); // nothing saved yet (an update keeps its settings)
    tuning_load();
    // 12-12: "prefer maximum performance" for this program in the NVIDIA driver (vrr.cpp vrr_max_perf), on by default; in the
    // background, the driver's settings take a moment to read
    CloseHandle(CreateThread(nullptr, 0, [](void *) -> DWORD { vrr_max_perf(ini_int(L"max_perf", 1) != 0); return 0; }, nullptr, 0, nullptr));
    WNDCLASSW c{};
    c.lpfnWndProc = proc;
    c.hInstance = inst;
    c.lpszClassName = L"PeussokApp";
    c.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
    c.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    c.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    RegisterClassW(&c);
    WNDCLASSW v{};
    v.style = CS_DBLCLKS;
    v.lpfnWndProc = view_proc;
    v.hInstance = inst;
    v.lpszClassName = L"PeussokAppView";
    v.hCursor = c.hCursor;
    RegisterClassW(&v);
    UINT dpi = GetDpiForSystem();
    POINT zero = {0, 0};
    MONITORINFO pm = {sizeof pm};
    GetMonitorInfoW(MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY), &pm);
    RECT r = {0, 0, MulDiv(1480, (int)dpi, 96), MulDiv(900, (int)dpi, 96)};
    r.right = std::min(r.right, (pm.rcWork.right - pm.rcWork.left) * 92 / 100);
    r.bottom = std::min(r.bottom, (pm.rcWork.bottom - pm.rcWork.top) * 90 / 100);
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
    app.window = CreateWindowExW(0, c.lpszClassName, app_name(), (WS_OVERLAPPEDWINDOW & ~WS_SYSMENU) | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    if (!app.window) return 1;
    BOOL dark = TRUE; // dark title bar
    if (HMODULE dwm = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
    {
        auto attr = reinterpret_cast<HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD)>(reinterpret_cast<void *>(GetProcAddress(dwm, "DwmSetWindowAttribute")));
        if (attr) attr(app.window, 20, &dark, sizeof dark);
    }
    app.view = CreateWindowExW(0, v.lpszClassName, L"", WS_CHILD | WS_VISIBLE, 0, 0, 640, 360, app.window, nullptr, inst, nullptr);
    ui_init();
    ui_layout();
    if (!app.view || !video_start(app.view))
    {
        MessageBoxW(nullptr, tr(L"그래픽 장치를 열 수 없어요.", L"The graphics device could not be opened."), app_name(), MB_OK | MB_ICONERROR);
        return 1;
    }
    wchar_t fake[32]; // tests: no capture card, no sound, no visible window
    bool testing = GetEnvironmentVariableW(L"PKAPP_FAKE", fake, 32) != 0;
    { wchar_t e[4]; if (GetEnvironmentVariableW(L"PKAPP_HOLD", e, 4) && e[0] == L'2') gpu_hold(true); } // tests
    if (!testing) audio_start();
    sys_start();
    bench_load();
    if (ini_int(L"nr_trying", 0)) { tune.nr = 0; ini_set(L"nr_trying", 0); guard_say(tr(L"DLSS 5를 열다가 멈춰서 껐어요", L"DLSS 5 was turned off because the program stopped while loading it")); }
    if (app.start_on && !guard_recovered()) tune.on = app.start_on == 1;
    if (wcsstr(cmd, L"--on")) tune.on = 1;
    if (wcsstr(cmd, L"--off")) tune.on = 0;
    if (const wchar_t *m = wcsstr(cmd, L"--model ")) tune.model = model_by_id(_wtoi(m + 8))->id;
    tuning_save(); // the guard reads the model from there
    int seconds = 0;
    if (const wchar_t *s = wcsstr(cmd, L"--seconds ")) seconds = _wtoi(s + 10);
    if (!testing)
    {
        ShowWindow(app.window, SW_SHOW);
        SetForegroundWindow(app.window);
    }
    if (app.topmost) app_topmost();
    if ((app.start_full && !guard_recovered() ? app.start_full == 1 : ini_int(L"fullscreen", 0) != 0) || wcsstr(cmd, L"--full")) app_fullscreen(true);
    if (testing && !replay_start(&sink))
    {
        int fw = 1280, fh = 720;
        swscanf(fake, L"%dx%d", &fw, &fh);
        bench_fake(fw, fh);
    }
    else if (!testing)
    {
        app_hotkey();
        app_refresh_devices();
        if (replay_start(&sink)) testing = true;
        else app_open();
    }
    app.testing = testing;
    demo_hdr();
    SetTimer(app.window, 1, 250, nullptr);
    SetTimer(app.window, 2, 66, nullptr);
    if ((guard_recovered() || guard_unclean()) && !testing && bench_part_there()) { capture.close(); screen.close(); if (bench_resume()) { app.bench_page = true; app_screen_changed(); } }
    else bench_part_drop(); // closed or ended by the person: not wanted any more
    if (wcsstr(cmd, L"--bench") && !bench_running) { app.bench_page = true; app_bench(wcsstr(cmd, L"--bench-full") != nullptr); app_screen_changed(); }
    { // tests: PKAPP_REC = "start seconds", records from then on for that long ("start seconds pause seconds": twice)
        wchar_t v[32];
        if (GetEnvironmentVariableW(L"PKAPP_REC", v, 32))
        {
            int a = 3, n = 5, a2 = 0, n2 = 0;
            swscanf(v, L"%d %d %d %d", &a, &n, &a2, &n2);
            std::thread([a, n, a2, n2] { Sleep((DWORD)a * 1000); app_video_record(true); Sleep((DWORD)n * 1000); app_video_record(false); if (n2) { Sleep((DWORD)a2 * 1000); app_video_record(true); Sleep((DWORD)n2 * 1000); app_video_record(false); } }).detach();
        }
    }
    ULONGLONG begin = GetTickCount64();
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0)
    {
        if (seconds && GetTickCount64() - begin > (ULONGLONG)seconds * 1000) { guard_clean_exit(); DestroyWindow(app.window); seconds = 0; continue; }
        if (ui_key(m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (bench_running) { bench_cancel(); bench_finish(); }
    app_record(false);
    replay_stop();
    capture.close();
    screen.close();
    audio_stop();
    sys_stop();
    rec_stop();
    video_stop();
    tuning_save();
    timeEndPeriod(1);
    logf("closed");
    CloseHandle(one);
    ExitProcess(0); // engine DLLs of other vendors are not unloaded one by one
}
