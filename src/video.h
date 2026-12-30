// SPDX-License-Identifier: GPL-3.0-only
// Pictures: upload and colour conversion, frame generation, timing, and the window's presenter.
//
//   capture thread   on_picture(): skip repeats, copy into the GPU, convert into a shared input texture, hand a job to the worker
//   worker thread    wait for the conversion, generate, HUD protection, post "made picture" and "original" with their due times
//   present thread   own D3D11 device and swap chain; shows each picture when it is due
//   setup thread     makes and frees engines (loading a model takes 0.1-2 s)
#pragma once
#include "base.h"
#include "capture.h"
#include "engine.h"
#include <dxgi1_6.h>
#include <d3d11.h>

// Everything a user can change while the picture runs.
int video_nr_every(); // 12-17: DLSS 5 looks at every n. original (1: all)
struct Tuning
{
    volatile LONG on = 0;          // generation on
    volatile LONG model = 9;       // ModelInfo::id
    volatile LONG mult = 2;        // 2-4
    volatile LONG share = 25;      // % of an original interval a made picture stays on screen (20-50)
    volatile LONG margin_x10 = 1;  // ms x10 before a made picture is shown
    volatile LONG flow = 0;        // RIFE motion size: 0 automatic, 1 half, 2 quarter, 3 eighth
    volatile LONG vfg_res = 0;     // 12-29 (user): how finely medium VFG looks for the motion: 0 540p (NVIDIA's own), 1 720p, 2 864p, 3 1080p
    volatile LONG vfg_q = 3;       // NVIDIA VFG quality (PK_VFG_MODE): 0 low, 1 medium, 2 high (4K: 1.3 / 2.9 / 11.2 ms a picture), 3 automatic
                                   // (12-25, user: medium, low where the card falls behind; video.cpp vfg_medium_top)
    volatile LONG sharpen = 0;     // 0 off, 1-100
    volatile LONG sharpen_made = 0;
    volatile LONG vivid = 0;       // 12-29: richer colours on the screen (0 off, 1-100): weak colours more than strong ones, a little contrast
    volatile LONG c_light = 0, c_contrast = 0, c_color = 0, c_warm = 0, c_tint = 0, c_shade = 0; // 12-30 (user: "색감 설정을 직접"): the colour tab, -100 to 100, 0: as it is
    volatile LONG c_split = 0;     // the left half without them, to compare; not kept
    volatile LONG nr_split = 0;    // 12-25: the left half without DLSS 5, to compare; not kept in the settings
    volatile LONG even_detail = 1; // 12-25: a made picture is a little softer than the originals around it (the detail pumps 30 times a second): brought to theirs, place by place
    volatile LONG cut = 40;        // scene cut threshold on the luma difference, 0 off
    volatile LONG hud = 1;         // HUD protection
    volatile LONG overlay = 0;     // 12-11: see-through HUD protection (the Orin NX rule), off unless asked
    volatile LONG repair = 0;      // trial: motion check of made pictures (faces)
    volatile LONG early = 0;       // start before the last lines are there: 0 no, 1 up to 20%, 2 up to 32% of the picture is guessed
    volatile LONG nr = 0, nr_style = 0, nr_power = 100, nr_size = 1, nr_layers = 2, nr_detail = 100, nr_tone = 100, nr_keep = 0, nr_skin = 0, nr_steady = 90, nr_fast = 0, nr_order = 1, nr_model = 0, noise = 0, edges = 0, nr_light = 0, nr_real = 1, nr_beauty = 0, nr_men = 0; // trial: DLSS 5; model 0 the fast one, 1 the big one (12-25); style 0 its own, 1 natural, 2 cinematic; strength %; size 0 720, 1 1080 lines, 2 as the picture
    volatile LONG hdr_in = 0;        // P010 read as HDR10 (PQ, BT.2020) (1). 0: as an ordinary picture: the GC573 already turns a console's HDR into SDR
    volatile LONG hdr = 0, hdr_white = 200, hdr_boost = 50; // HDR output; brightness of ordinary white in nits, how far highlights go (% of the way to the monitor's peak)
    volatile LONG text = 1;        // text protection: works from the third picture a text is on screen
    volatile LONG queue = 2;       // pictures that may wait for the monitor (V-Sync), 1-3
    volatile LONG pace = 1;        // 1.0.5: frame rhythm (12-02 live sweep: only even kept every picture the same time - 4x 8.43 ms sd 0.1 - latency first 4x
                                   // alternated 6.3 / 14.4 ms, the flicker of G-SYNC; "auto" (3) flipped between them and was removed). 1 even (one timeline: smooth, no flicker of variable refresh, a game below 30 fps
                                   // without stops; more latency), (2 "balanced", made nearer the newer original, was tried on
                                   // 12-02 and removed: the uneven motion made the double pictures worse), 0 latency first (a made picture stays `share` % of the interval)
    volatile LONG sync = 3;        // 0 V-Sync, 1 variable refresh, 2 off, 3 auto (1.0.5: the newest picture at each refresh of the monitor's own rate)
    volatile LONG range = 0;       // 0 automatic (full for MJPEG, else limited), 1 full, 2 limited
    volatile LONG fit = 0;         // 0 keep the aspect ratio, 1 stretch
    volatile LONG osd = 1;         // 0 off, 1 simple, 2 detailed
    volatile LONG corner = 0;      // 0 top left, 1 top right, 2 bottom left, 3 bottom right
};
extern Tuning tune;

struct Numbers // for the window; all read without locks
{
    Smooth ahead, early, copy, ready, generate, hud, made, share, latency, interval; // ms
    Smooth picture_wall; // 12-05: the old way (the call from start to end), PKAPP_STATS only
    Smooth picture; // ms, 1.0.4: the time to make one picture (the engine), shown as the latency of generation as other programs show it
    Smooth on_screen; // ms, 1.0.4 tests: arrival of an original until the refresh that really showed it (DXGI frame statistics)
    volatile LONG flow = 0, w = 0, h = 0, engine_model = -1, engine_state = 0, engine_w = 0, engine_h = 0, too_slow = 0, monitor_h = 0, view_w = 0, view_h = 0, lat_peak = 0; // lat_peak: us, largest since the reader set it to 0
    // state 0 none, 1 loading, 2 ready, -1 failed
    volatile LONG64 captured = 0, sources = 0, made_count = 0, skipped = 0, dropped = 0, late = 0, shown = 0, cuts = 0, last_arrival = 0;
    volatile LONG gen_short = 0; // 12-11: GetTickCount64()/100 when pictures were last being lost often (the card does not keep up), shown as words
    volatile LONG vrr_known = 0; // 1.0.4: the driver has answered at least once
    volatile LONG hz_mhz = 0, tearing = 0, composed = -1, vrr = -1, hdr = 0, hdr_peak = 0, hdr_out = 0; // composed: 1 Windows composes the window (about 10 ms more), 0 straight to the screen
    volatile LONG ring[256]{}, ring_next = 0; // how long each picture stayed on screen in us, bit 30 = made picture
};
extern Numbers num;
// 1.0.4 (12-03) showed the time to make one picture as the big number. 1.1.1 (12-05, user): the big number is the time to make
// all the pictures of a pair (4x: 3, 3x: 2, 2x: 1); arrival of an original until the screen (num.latency) is shown small below it.
inline bool latency_is_gen() { return tune.on && num.engine_state == 2 && num.picture.get() > 0; }
double latency_shown(); // after video_mult_now below
enum { RING_MADE = 1 << 30 };

bool video_start(HWND window);
void video_stop();
void video_on_picture(const uint8_t *data, size_t size, const VideoFormat &f, LONGLONG arrival, bool exact = false); // capture thread; exact: a monitor (digital, every pixel counts)
void video_on_texture(ID3D11Texture2D *src, const D3D11_BOX &box, const VideoFormat &f, LONGLONG arrival); // the same, the picture already on the card
void video_link_hud(ID3D11Texture2D *ui, const D3D11_BOX &box, LONGLONG arrival, bool srgb); // 12-15 game link: the HUD of the picture that comes next, apart (null: it is in the picture)
void video_alive(LONGLONG arrival); // nothing new came, but the input is there
ID3D11Device *video_device();      // the frame device (protected for use from several threads)
void video_buffer(uint8_t *data, size_t size, const VideoFormat &f); // capture thread: the driver fills this buffer again
void video_buffers_gone();
void video_resized();          // window thread
void video_no_signal();        // forget the last pictures (input changed)
std::string video_engine_error();
std::string video_nr_error(); // empty: ready or off
IDXGIAdapter1 *video_adapter();
void video_mv_time_say(const char *when); // 12-23: log: the card's own time of the motion for FSR 3 / AMD FG beside the waiting
void video_wait_card(); // 12-23: after a restart: until the chosen graphics card is there again (at most 25 s)
// 1.1.2 dual GPU: the graphics cards (not the software one) and how the one in use was picked. ini gpu_name: empty = automatic
// (the card the monitor of this window is on), else part of a card's name. Read once at start.
std::vector<std::wstring> video_gpu_names();
const wchar_t *video_gpu_how();
bool video_overlay_even(); // 12-11 test PKAPP_OVERLAY_EVEN=1: "even" also over a game
std::wstring video_vfg_heavy_note(); // 12-11: automatic kept high where it would have lowered (home screen text), empty: none
bool video_vfg_res_lowered(); // automatic went back to 540p, the card could not keep up
const wchar_t *video_vfg_auto_now(); // VFG quality automatic: "medium" or "low" now; nullptr when chosen by hand
int video_mult_now(); // 12-03: the multiplier really used, after lowering it to the monitor
std::wstring video_mult_note(bool home); // 12-12: the card cannot keep up with the multiplier (kept), empty: it can
std::wstring video_nr_note(); // 12-12: DLSS 5 cannot keep up (its processing size kept), empty: it can
bool video_mult_take_save(); // 12-12: no longer used (always false)
inline int made_per_pair() // pictures made between two originals (12-05)
{
    const ModelInfo *m = model_by_id((int)tune.model);
    int n = (m && m->multi ? (tune.mult < video_mult_now() ? (int)tune.mult : video_mult_now()) : 2) - 1;
    return n < 1 ? 1 : n;
}
inline double latency_shown() { return latency_is_gen() ? num.picture.get() * made_per_pair() : num.latency.get(); }
void gpu_wake(const char *why); // gpuwake.cpp: a graphics card at a low clock while made pictures are slow
bool gpu_hold_possible();
void gpu_hold(bool on);                       // 12-23: a card of another maker is kept busy (low priority) as long as this is on
bool gpu_clock_low();                          // 12-12: below 80% of its top (or of a clock held lower)
bool gpu_wake_wait(const char *why, int max_ms); // 12-12: wakes it and waits until it is up; false: it was up already
extern void (*video_hook)(int made, int older, int newer); // tests: called after every made picture
extern bool video_even;                                    // tests: even times
extern int video_tune;                                     // tests: trial switches
bool video_lost();             // the graphics device is gone
void video_test_lost();        // tests: make it so
double video_stuck_seconds();  // how long the worker has been inside one picture
void video_engine_restart();
void video_bench(bool on);     // collect the times of each made picture
void video_bench_read(std::vector<float> &ready, std::vector<float> &gen, std::vector<float> &made);
