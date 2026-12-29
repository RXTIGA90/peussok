// SPDX-License-Identifier: GPL-3.0-only
// The frame generation engine (peussok_engine.dll).
// A context works on five shared BGRA8 textures (0-2 originals, 3-4 outputs) that this program owns.
#pragma once
#include "base.h"

struct ModelInfo
{
    int id, family;      // ids as in the plugin's settings
    const wchar_t *name, *dir;
    int speed, quality;  // 1-5, for the settings window
    bool nvidia, multi;  // needs NVIDIA RTX; can make 3x and 4x
};
extern const ModelInfo models[];
extern const int model_count;
const ModelInfo *model_by_id(int id);
// 1.1.2 dual GPU: the card the pictures are made on (video.cpp picks it). The Vulkan engines (RIFE, FSR 3) number the cards
// their own way, so open() tries them until the engine's card is this one.
void engine_want_gpu(const uint8_t *luid8);
enum { FAMILY_RIFE = 0, FAMILY_FSR3 = 3, FAMILY_VFG = 4, FAMILY_DLSSG = 5, FAMILY_AMDFG = 6, FAMILY_EXTRA = 100 }; // EXTRA: no engine, see extra.h

#include <utility>
class Engine
{
public:
    ~Engine() { close(); }
    // flow: RIFE motion size 1 half, 2 quarter, 3 eighth. Empty string or the reason.
    std::string open(const ModelInfo &m, int w, int h, int flow);
    void close();
    bool import(HANDLE nt, int expect);
    int generate(int a, uint64_t ida, int b, uint64_t idb, int out, float t) { return fn_generate(ctx, a, ida, b, idb, out, t, ms); }
    double stage_ms(int k) const { return ms[k]; } // copy in, model, copy out of the last generate
    bool set_flow(int level) { return fn_flow && !fn_flow(ctx, level == 1 ? 0 : level); }
    bool can_flow() const { return fn_flow != nullptr; }
    // 12-25: VFG 3x / 4x: the second picture of a pair starts when this says so, not over the finishing of the first. An older engine file: at once.
    void go() { if (fn_go) fn_go(ctx); }
    // 12-23: protection by RIFE's own motion (engine: rife_protect.h, popup_host.h). want: 1 find a panel that was replaced, 2 the
    // motion into the shared texture. protect(): 1 box (pixels) from the newer original, + 4 the motion texture is of this picture.
    // An engine file without it: nothing.
    void protect_want(int want) { if (fn_protect_want) fn_protect_want(ctx, want); }
    int protect(int *box) { return fn_protect ? fn_protect(ctx, box) : 0; }
    bool flow_size(int &w, int &h) { if (!fn_flow_size || !fn_import_flow) return false; fn_flow_size(ctx, &w, &h); return true; }
    bool import_flow(HANDLE nt) { return fn_import_flow && !fn_import_flow(ctx, nt); }
    const char *error() const { return fn_error ? fn_error() : "?"; }
    const uint8_t *luid() const { return id; }
    static bool load_dll();
    // 12-12: the VFG beside DLSS FG opened again on its own (video.cpp): a new one opened aside, then swapped in
    void swap_with(Engine &o) { std::swap(engine, o.engine); std::swap(ctx, o.ctx); std::swap(family, o.family); for (int i = 0; i < 8; i++) std::swap(id[i], o.id[i]); for (int i = 0; i < 3; i++) std::swap(ms[i], o.ms[i]); std::swap(fn_destroy, o.fn_destroy); std::swap(fn_import, o.fn_import); std::swap(fn_generate, o.fn_generate); std::swap(fn_flow, o.fn_flow); std::swap(fn_go, o.fn_go); std::swap(fn_protect_want, o.fn_protect_want); std::swap(fn_protect, o.fn_protect); std::swap(fn_flow_size, o.fn_flow_size); std::swap(fn_import_flow, o.fn_import_flow); std::swap(fn_ctx_destroy, o.fn_ctx_destroy); std::swap(fn_error, o.fn_error); }
    static std::wstring folder();

private:
    void *engine = nullptr, *ctx = nullptr;
    int family = -1; // of the open engine
    uint8_t id[8]{};
    double ms[3]{};
    void (*fn_destroy)(void *) = nullptr;
    int (*fn_import)(void *, HANDLE) = nullptr;
    int (*fn_generate)(void *, int, uint64_t, int, uint64_t, int, float, double *) = nullptr;
    int (*fn_flow)(void *, int) = nullptr;
    void (*fn_go)(void *) = nullptr;
    void (*fn_protect_want)(void *, int) = nullptr;
    int (*fn_protect)(void *, int *) = nullptr;
    void (*fn_flow_size)(void *, int *, int *) = nullptr;
    int (*fn_import_flow)(void *, HANDLE) = nullptr;
    void (*fn_ctx_destroy)(void *) = nullptr;
    const char *(*fn_error)() = nullptr;
};
bool vfg_installed(); // NVIDIA's VFG runtime is on this PC
int default_model();
void protect_recommended(int model, int &hud, int &text, int &repair); // 1.1.1: per model, from the 12-04 night tests
void latency_recommended(int model, int &pace, int &early); // 1.1.1: frame rhythm (1 even, 0 latency first) and start early, per model
void latency_recommended_more(int model, int &share, int &margin_x10); // and the generated frame time and margin: one of the home presets
int nvidia_rtx(); // 0 no, 1 unknown generation, 20, 30, 40, 50
std::wstring dlssg_folder(); // engines\dlssg
void vfg_ampere_prepare(); // NVIDIA VFG on RTX 30 (vfg_ampere.cpp)
void vfg_ampere_report();
void dlssg_ampere_prepare(const std::wstring &dir); // DLSS FG on RTX 30 (dlssg_ampere.cpp)
void dlssg_ampere_report();
bool dlssg_ampere_gpu(); // CUDA device 0 is RTX 30 (dlssg_ampere.cpp)
