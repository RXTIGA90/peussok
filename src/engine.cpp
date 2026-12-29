// SPDX-License-Identifier: GPL-3.0-only
#include "engine.h"
#include "nr.h"
#include <dxgi.h>

const ModelInfo models[] = {
    {9, FAMILY_VFG, L"NVIDIA VFG", L"", 4, 5, true, true},
    {12, FAMILY_DLSSG, L"NVIDIA DLSS FG", L"engines\\dlssg", 5, 4, true, true},
    {18, FAMILY_AMDFG, L"AMD FSR 3.1 FG", L"engines\\amdfg", 5, 1, false, false},
    {5, FAMILY_FSR3, L"FSR 3.1", L"engines\\fsr3", 5, 3, false, false},
    {0, FAMILY_RIFE, L"RIFE 4.6", L"model", 4, 4, false, true},
    {11, FAMILY_RIFE, L"RIFE 4.15 lite", L"rife415lite", 2, 4, false, true},
    {100, FAMILY_EXTRA, tr(L"저지연 외삽 (시험)", L"Extrapolation (trial)"), L"", 5, 2, false, true},
};
const int model_count = sizeof models / sizeof models[0] - 1; // the last one is for tests only (its motion search fills the lines that are not there yet)
const ModelInfo *model_by_id(int id)
{
    for (auto &m : models)
        if (m.id == id) return &m;
    return &models[4];
}

static HMODULE dll;
std::wstring Engine::folder()
{
    wchar_t v[1024];
    DWORD n = GetEnvironmentVariableW(L"PKAPP_ENGINE", v, 1024);
    return n && n < 1024 ? std::wstring(v) : exe_dir() + L"\\engine";
}
bool Engine::load_dll()
{
    if (dll) return true;
    std::wstring f = folder();
    // RIFE and FSR 3 import vulkan-1.dll: the graphics driver's copy first, then the copy in the engine folder.
    if (!LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
        LoadLibraryExW((f + L"\\vulkan\\vulkan-1.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    dll = LoadLibraryExW((f + L"\\peussok_engine.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    logf("engine: dll %s (%lu)", dll ? "loaded" : "failed", dll ? 0 : GetLastError());
    return dll != nullptr;
}
template <class F> static bool get(F &f, const std::string &name)
{
    f = reinterpret_cast<F>(reinterpret_cast<void *>(GetProcAddress(dll, name.c_str())));
    return f != nullptr;
}

static uint8_t want_luid[8];
static bool want_set;
void engine_want_gpu(const uint8_t *luid8)
{
    want_set = luid8 != nullptr;
    if (luid8) memcpy(want_luid, luid8, 8);
}

std::string Engine::open(const ModelInfo &m, int w, int h, int flow)
{
    close();
    if (m.family == FAMILY_EXTRA) return "";
    if (!load_dll()) return "peussok_engine.dll";
    const std::string prefix = m.family == FAMILY_VFG ? "pk_vfg_gpu" : m.family == FAMILY_FSR3 ? "pk_fsr3_gpu" : m.family == FAMILY_RIFE ? "pk_gpu" : "pk_seq_gpu";
    void *(*create)(const wchar_t *, int) = nullptr;
    void (*floor)(void *, int) = nullptr;
    const char *(*last)() = nullptr;
    bool ok = get(create, "pk_create") && get(fn_destroy, "pk_destroy") && get(floor, "pk_set_flow_floor") && get(last, "pk_last_error") &&
              get(fn_import, prefix + "_ctx_import") && get(fn_generate, prefix + "_ctx_generate") && get(fn_ctx_destroy, prefix + "_ctx_destroy") &&
              get(fn_error, m.family == FAMILY_RIFE ? "pk_gpu_bench_error" : prefix + "_error");
    fn_flow = nullptr;
    fn_go = nullptr;
    fn_protect_want = nullptr; fn_protect = nullptr; fn_flow_size = nullptr; fn_import_flow = nullptr;
    if (m.family == FAMILY_RIFE)
    {
        get(fn_flow, prefix + "_ctx_set_flow");
        get(fn_protect_want, prefix + "_ctx_protect_want"); get(fn_protect, prefix + "_ctx_protect");
        get(fn_flow_size, prefix + "_ctx_flow_size"); get(fn_import_flow, prefix + "_ctx_import_flow");
    }
    if (!ok) return "engine exports missing";
    std::wstring dir = folder() + L"\\" + m.dir;
    if (m.family == FAMILY_FSR3)
    {
        // 4K: a half-size flow saves 1.2 ms; the full one (flow: 1) leaves less of a ghost beside heads and arms.
        if (!GetEnvironmentVariableW(L"PKAPP_FSR_OF", nullptr, 0)) SetEnvironmentVariableW(L"PK_TEST_FSR_OF_HALF", h >= 2000 && !flow ? L"1" : nullptr);
        // 12-07 (user's sample video, recorded off the screen): the optical flow fed as game motion vectors broke the background
        // behind a turning head into square pieces. Fed zero they were gone, but FSR then hardly moved anything (fair score on
        // the sample at 15 fps, the dropped real pictures as truth: vectors 0.166, zero 0.224, a plain blend 0.242). Now the engine
        // keeps the vectors and fades them where neighbouring blocks disagree (fsr3_engine.cpp, PK_TEST_FSR_MV_EDGE).
        // PKAPP_FSR_ZERO=1 feeds zero (tests).
        SetEnvironmentVariableW(L"PK_TEST_FSR_ZERO_MV", GetEnvironmentVariableW(L"PKAPP_FSR_ZERO", nullptr, 0) ? L"1" : nullptr);
    }
    LONGLONG t0 = qpc();
    std::string reason;
    if (m.family == FAMILY_RIFE || m.family == FAMILY_FSR3)
    {
        wchar_t gpu[8]; // tests: another graphics card
        const bool fixed = GetEnvironmentVariableW(L"PKAPP_GPU", gpu, 8);
        void *(*c)(void *, int, int, uint8_t *) = nullptr;
        get(c, prefix + "_ctx_create");
        // the engine's own choice first; with two cards and another one picked, Vulkan cards 0-7 in turn
        for (int g = fixed ? _wtoi(gpu) : -1; g < 8; g++)
        {
            engine = create(dir.c_str(), g);
            if (!engine) { if (g < 0 || fixed) return std::string("pk_create: ") + last(); break; }
            if (m.family == FAMILY_RIFE) floor(engine, flow <= 1 ? 0 : flow);
            if (c) ctx = c(engine, w, h, id);
            if (fixed || !want_set || !ctx || !memcmp(id, want_luid, 8)) break;
            logf("engine: Vulkan card %d is another graphics card, trying the next", g);
            if (fn_ctx_destroy) fn_ctx_destroy(ctx);
            ctx = nullptr;
            fn_destroy(engine);
            engine = nullptr;
        }
        if (!engine) // none of them: as before (video.cpp then says the engine uses another card)
        {
            engine = create(dir.c_str(), -1);
            if (!engine) return std::string("pk_create: ") + last();
            if (m.family == FAMILY_RIFE) floor(engine, flow <= 1 ? 0 : flow);
            if (c) ctx = c(engine, w, h, id);
        }
    }
    else if (m.family == FAMILY_VFG)
    {
        vfg_ampere_prepare(); // RTX 30 (vfg_ampere.cpp); nothing on other cards
        void *(*c)(int, int, uint8_t *) = nullptr;
        if (get(c, prefix + "_ctx_create")) ctx = c(w, h, id);
        void (*defer)(void *, int) = nullptr;
        static const bool at_once = GetEnvironmentVariableW(L"PKAPP_VFG_ATONCE", nullptr, 0) != 0; // tests: as before
        if (ctx && !at_once && get(defer, prefix + "_ctx_defer") && get(fn_go, prefix + "_ctx_go")) defer(ctx, 1);
        vfg_ampere_report();
    }
    else
    {
        if (m.family == FAMILY_DLSSG) { dir = dlssg_folder(); dlssg_ampere_prepare(dir); if (nr_built()) nr_before_dlssg(); } // RTX 30 (dlssg_ampere.cpp)
        void *(*c)(int, const wchar_t *, int, int, uint8_t *) = nullptr;
        if (get(c, prefix + "_ctx_create")) ctx = c(m.family, dir.c_str(), w, h, id);
        if (m.family == FAMILY_DLSSG) dlssg_ampere_report(); // the kernels are loaded with the context; again on close
    }
    if (!ctx)
    {
        reason = error();
        close();
        return reason.empty() ? "context" : reason;
    }
    family = m.family;
    logf("engine: %ls %dx%d ready in %.0f ms", m.name, w, h, ms_of(qpc() - t0));
    return "";
}
void Engine::close()
{
    if (ctx && family == FAMILY_DLSSG) dlssg_ampere_report(); // nothing unless RTX 30 DLSS FG is prepared
    family = -1;
    if (ctx && fn_ctx_destroy) fn_ctx_destroy(ctx);
    ctx = nullptr;
    if (engine && fn_destroy) fn_destroy(engine);
    engine = nullptr;
}
bool Engine::import(HANDLE nt, int expect) { return fn_import(ctx, nt) == expect; }

bool vfg_installed()
{
    wchar_t v[600];
    auto has = [&](const std::wstring &f) { // the last one the download puts there too
        return GetFileAttributesW((f + L"\\NVVideoEffects.dll").c_str()) != INVALID_FILE_ATTRIBUTES && GetFileAttributesW((f + L"\\nvVFXVideoFrameGeneration.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
    };
    DWORD n = GetEnvironmentVariableW(L"PK_VFG_DIR", v, 600);
    if (n && n < 600 && has(v)) return true;
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", v, 600);
    if (n && n < 600 && has(std::wstring(v) + L"\\Peussok\\nvidia-vfg")) return true;
    n = GetEnvironmentVariableW(L"APPDATA", v, 600);
    if (!n || n >= 600) return false;
    std::wstring base = std::wstring(v) + L"\\Python\\";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((base + L"Python3*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = false;
    do ok = ok || has(base + fd.cFileName + L"\\site-packages\\nvvfx\\libs"); while (FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}
// The best picture that runs without more being installed: VFG on RTX 30, 40 and 50 when it is there, RIFE on other RTX cards, the light FSR 3 everywhere else.
// RTX 30 too (vfg_ampere.cpp); on a 3070 VFG took 9.0 ms on screen against RIFE 4.6's 13.5 ms.
int default_model() { return nvidia_rtx() >= 30 && vfg_installed() ? 9 : nvidia_rtx() ? 0 : 5; }
// 1.1.1 (12-04 night, 4K replay of a GTA 6 subtitle scene, fast pans): each protection is recommended for a model only where it
// measured better than off (text: 16x16 blocks around subtitles and elsewhere that match neither original; repair: smeared made
// pictures). Filled in from the results; see 모델별-설정-시험결과-12-04.
// Text (fixed protection, Peussok-text2): around subtitles / elsewhere / stroke error, off -> on:
//   VFG 8.27/0.75/1.31 -> 8.43/0.79/1.28, DLSS FG 8.26/0.73/1.30 -> 8.41/0.77/1.28 (a little worse around: off),
//   RIFE 4.6 7.87/0.84/2.08 -> 7.72/0.82/1.80, RIFE lite 6.79/0.87/1.36 -> 6.70/0.82/1.31, FSR 3 11.15/2.62/1.54 -> 11.07/2.63/1.36 (on),
//   AMD FSR FG 30.9/26.7/1.06 -> 31.3/26.5/1.03 (no gain: off).
// Face / motion fix: AMD FSR FG smeared made pictures 84% -> 41% (on, +4 ms); the others 0-0.4% either way, +4-5 ms (off).
// HUD protection: no difference in the picture measured on any model; on costs 0.1-0.9 ms (VFG 30.6 -> 31.2, DLSS FG 35.0 -> 35.6).
// 12-05 (user): VFG and DLSS FG, recommended with no protection at all, have it off too; the others keep it on with text protection.
void protect_recommended(int model, int &hud, int &text, int &repair)
{
    hud = 1; text = 0; repair = 0;
    switch (model)
    {
    case 0: case 11: case 5: text = 1; break; // RIFE 4.6, RIFE 4.15 lite, FSR 3
    case 18: repair = 1; break;               // AMD FSR FG
    case 9: hud = 0; text = 1; break;         // VFG: 12-24 (user): text protection is the moving HUD kept apart (hudlayer.cpp), on as in 1.2.1
    case 12: hud = 0; break;                  // DLSS FG: no protection
    default: break;                           // others
    }
}
// 1.1.1 (12-05): latency settings recommended per model, picked when the model is chosen (12-04 night, 4K 30 fps, 160 Hz, ms
// from source to screen, balanced -> latency first / start early low / high):
//   VFG 4x 30.4 -> 22.7 / 27.6 / 27.6, RIFE 4.6 4x 29.2 -> 22.5 / 26.6 / 26.6, RIFE lite 4x 30.1 -> 23.4 / 29.8 / 29.9: latency first;
//   DLSS FG 4x 33.1 -> 33.1 / 32.9 / 32.9: nothing helps, even; FSR 3 2x 21.0 -> 20.8 / 18.4 / 15.3, AMD 2x 20.9 -> 21.1 / 19.0 / 15.7:
//   start early high (they only make the middle frame, so they stay even). Broken pictures: 0% with every setting.
void latency_recommended(int model, int &pace, int &early)
{
    pace = 1; early = 0;
    switch (model)
    {
    // 12-05 (user): even for every model by default (latency first flickered with G-SYNC); latency first stays a choice
    case 5: case 18: early = 2; break;        // FSR 3, AMD FSR FG
    default: break;                           // DLSS FG, others
    }
}
// 12-05: the home page presets follow the model too. Start early high is the "Instant" preset (time 20, margin 0.1 ms; time 20 and
// 25 measured the same, 20.9 against 21.0 ms on FSR 3), the others "Balanced" (25, 0.1 ms). Time 50: +4 ms, never recommended.
void latency_recommended_more(int model, int &share, int &margin_x10)
{
    int pace, early;
    latency_recommended(model, pace, early);
    share = early == 2 ? 20 : 25;
    margin_x10 = 1;
}
// DLSS FG: NVIDIA's signed runtime in engines\dlssg on every card (on RTX 30 with dlssg_ampere.cpp).
std::wstring dlssg_folder()
{
    static const std::wstring dir = Engine::folder() + L"\\engines\\dlssg";
    return dir;
}
int nvidia_rtx()
{
    static int cached = [] {
        DISPLAY_DEVICEW d;
        d.cb = sizeof d;
        int best = 0;
        for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); i++, d.cb = sizeof d)
        {
            const wchar_t *p = wcsstr(d.DeviceString, L"RTX ");
            if (p && wcsstr(d.DeviceString, L"NVIDIA"))
            {
                int n = _wtoi(p + 4);
                best = wcsstr(d.DeviceString, L"Quadro") ? 20 : n >= 2000 && n < 10000 ? n / 1000 * 10 : 1;
            }
        }
        // 12-22 (user, an RTX 3050 Ti laptop: VFG and DLSS FG "NVIDIA RTX only"): in a laptop the screen hangs on the graphics of the
        // CPU and Windows does not list the RTX card as a display device. The list of graphics cards has it.
        IDXGIFactory1 *f = nullptr;
        if (!best && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))))
        {
            IDXGIAdapter1 *a = nullptr;
            for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++)
            {
                DXGI_ADAPTER_DESC1 x{};
                a->GetDesc1(&x);
                a->Release();
                const wchar_t *p = x.VendorId == 0x10DE ? wcsstr(x.Description, L"RTX ") : nullptr;
                if (!p) continue;
                const int n = _wtoi(p + 4), g = wcsstr(x.Description, L"Quadro") ? 20 : n >= 2000 && n < 10000 ? n / 1000 * 10 : 1;
                if (g > best) best = g;
            }
            f->Release();
        }
        return best;
    }();
    return cached;
}
