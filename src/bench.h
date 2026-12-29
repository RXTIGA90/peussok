// SPDX-License-Identifier: GPL-3.0-only
// Benchmark: feeds a moving test picture at 60 pictures a second through the real path (copy, convert, generate, HUD protection,
// show) for every model and size, and turns the measured times into what this computer can do.
#pragma once
#include "engine.h"

enum { BENCH_SIZES = 3, BENCH_MODELS = 8 };
struct BenchCell
{
    int state = 0;       // 0 not measured, 1 measured, 2 not possible (reason), 3 the program stopped while it was measured, 4 needs far more memory than the card has: not measured (12-23)
    float ready = 0;     // ms, arrival to converted
    float gen = 0, gen95 = 0;   // ms, one made picture
    float made = 0, made95 = 0; // ms, arrival to finished made picture
    int flow = 0;        // RIFE motion size used: 1 half, 2 quarter, 3 eighth
    int missed = 0, frames = 0;
    int skipped = 0;     // originals that came while the engine was busy
    float gen_multi = 0; // 1.0.4: ms, one made picture at the largest multiplier the card kept up with at 60 fps (0: 2x only)
    int tried = 0;       // that multiplier
    // derived
    int mult60 = 0, mult30 = 0, mult120 = 0; // largest multiplier for 60, 30 and 120 fps games; 1 = cannot
    float max_fps = 0;   // made pictures a second
    float latency = 0;   // ms, arrival to screen of the original at 60 fps 2x and 25%
};
// 12-11 (user): DLSS 5 measured too, with the model and DLSS 5 settings in use, on the real path: per size the DLSS 5 time of a
// picture (gen), and the largest multiplier that kept up for a 30 fps and a 60 fps game (mult30, mult60; 1 = not even 2x).
struct BenchNr
{
    int state = 0;       // 0 not measured, 1 measured, 2 not possible, 3 the program stopped while it was measured, 4 not enough memory
    float ms = 0;        // DLSS 5, one picture
    int mult30 = 0, mult60 = 0;
};
struct BenchResult
{
    bool valid = false, full = false, game = false; // game: with pictures of a game
    std::wstring when, gpu, driver, cpu, ram;
    int model_id[BENCH_MODELS]{}, models = 0, monitor_hz = 0, monitor_h = 0;
    std::wstring reason[BENCH_MODELS]; // why a model cannot be used at all
    BenchCell cell[BENCH_MODELS][BENCH_SIZES];
    // 12-28 (user: "왜 밴치마크 매번 달라지는지"): ms, one made picture timed for the score alone, always in the same way: a 30 fps
    // game (nothing piles up), 2x, the same RIFE motion size on every card, the time a quarter of the pictures stayed under. 0: not timed.
    float even[BENCH_MODELS][BENCH_SIZES]{};
    int model_score[BENCH_MODELS]{}, scored = 0; // 12-23: each model against an RTX 5080 (1000), 0: cannot be used here; how many can
    int score = 0, best_model = -1, best_size = -1, best_mult = 0, fast_model = -1;
    int nr_model = -1, nr_size = 1, nr_layers = 2; // DLSS 5: the model it ran with (id), processing size 0 720 1 1080 2 as the picture, strength
    BenchNr nr[BENCH_SIZES];
    // 12-11 (user: "높음 보통 낮음 사용자가 고를 수 있으니 벤치마크도 그 설정에 맞게"): NVIDIA VFG per quality the user can choose.
    // The VFG row of cell[] is medium; these are high and low (state 0 where VFG cannot run).
    BenchCell vfg_q[2][BENCH_SIZES]; // [0] high, [1] low
};
extern const int bench_w[BENCH_SIZES], bench_h[BENCH_SIZES];
extern BenchResult bench_result;         // the last one (also after a restart)
extern volatile LONG bench_nr; // DLSS 5 is being measured (video.cpp lets it run)
extern volatile LONG bench_alone; // the timing for the score runs
extern volatile LONG bench_running, bench_done, bench_steps, bench_model_now, bench_size_now; // progress
void bench_start(bool full);             // the capture must be closed
void bench_cancel();
bool bench_part_there();                 // a benchmark was running when the program ended (the guard asks)
void bench_part_drop();
bool bench_resume();                     // started again by the guard: goes on after the line that stopped the program
void bench_finish();                     // window thread, when bench_running fell back to 0: joins the thread, restores the settings
void bench_load();
void bench_fake(int w, int h);          // tests: endless test pictures instead of a capture card
std::wstring bench_text(const BenchResult &r);               // the result as text
const wchar_t *bench_size_name(int i);
int bench_out_why(const BenchResult &r, int m); // why a model has no score: 0 it has one, 1 not for this card, 2 too slow or not enough memory, 3 not measured
int bench_recommended_size(const BenchResult &r, int model, int fps); // largest size with 2x for a game of fps, -1 none
bool bench_best(const BenchResult &r, int fps, int &model, int &size); // what to use for a game of fps; false: nothing makes 2x
bool bench_nr_possible();
int bench_vfg_best_q(const BenchResult &r, int size, int fps, int m); // the highest VFG quality that keeps up
const wchar_t *bench_vfg_q_name(int q);                      // 0 low 1 medium 2 high                                    // DLSS 5 can be measured on this PC
