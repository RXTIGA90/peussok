// SPDX-License-Identifier: GPL-3.0-only
// NVIDIA's neural rendering (DLSS 5) on the originals; by default before the pictures are made from them (nr_order).
// The runtime (nvngx_dlssnr.dll) is the file that comes with Peussok, in the folder of Peussok.exe, on every card (RTX 30 and newer).
// It is not signed by NVIDIA, so the driver's NGX does not open it: Peussok opens it itself (nr.cpp) and NGX lends its parameter objects.
// The network looks at a smaller picture, and only what it changes is laid over the full one: sharpness stays, the cost does not grow
// with 4K. What stands still (HUD) keeps its own colours.
#pragma once
#include "base.h"
#include <d3d11_4.h>
struct IDXGIAdapter1;
bool nr_built();                                 // false: left out of this build
bool file_nvidia_signed(const std::wstring &file); // Authenticode, NVIDIA Corporation
std::wstring nr_file();                          // the runtime that comes with Peussok, empty: missing
int nr_there();                                  // the same without waiting: 1 found, 0 none, -1 being looked for
int nr_choice();                                 // changes when the file is looked at again
// Setup thread; takes a second the first time. Empty: ready.
std::string nr_open(ID3D11Device *dev, IDXGIAdapter1 *adapter, int w, int h, int lines, int style, int layers, int model, float light, bool alone = false); // layers 1-5: the network looks at its own picture again
void nr_prepare();                               // its shaders, ahead of time (does not wait)
void nr_close();
void nr_before_dlssg();                          // before the DLSS FG engine starts NGX: the driver learns where the DLSS 5 file is
bool nr_ready(int w, int h);
// Capture thread, on the frame device: `full` (a copy of the original) becomes the picture in `target`. motion: back to the picture before, in
// its own pixels (may be null). False: nothing was drawn.
// How much of the change is used: everything, its fine part, its broad part (light), and how much of the original colour stays. 1: as it comes.
// blend: how much of the last layer over the one before (1: all of it). skin: how much structure the network gives people (0-1, below 0 its own
// choice). smooth: skin keeps its own texture and loses a little of it, so that faces do not look older.
struct NrLook { float power, detail, tone, keep, blend, skin, smooth, steady; bool fast; int every = 1; bool light = false; float real = 0; bool rest = false; }; // rest: `every` is for a calm picture only, where much moves the network looks at every one (nr.cpp quick)
// // light: no time to spare between the pictures (the change is carried the simple way)
// steady: how much of the pictures before (0-1)
// key: 0-4, where this picture's change is kept for nr_between.
bool nr_run(ID3D11DeviceContext4 *c, ID3D11ShaderResourceView *full, ID3D11ShaderResourceView *motion, int mw, int mh, ID3D11ShaderResourceView *hud, ID3D11RenderTargetView *target, bool reset, const NrLook &look, int key, bool later = false);
// later: only the first half is done (nr_owes() then says so); nr_between makes do with the older original's change until nr_settle().
bool nr_owes();
bool nr_settle(ID3D11DeviceContext4 *c);
// fast: what the network said about the picture before is used, moved along the motion, and nothing waits for it; it works on this one in
// nr_think(), called when the pictures are on their way (a picture that begins a scene is waited for).
void nr_think(ID3D11DeviceContext4 *c);
// The same for a picture made between the originals a and b (f: 0 a, 1 b).
bool nr_between(ID3D11DeviceContext *c, ID3D11ShaderResourceView *made, ID3D11RenderTargetView *target, int a, int b, float f, bool hud, const NrLook &look);
std::string nr_stats();                          // 1.0.5 tests (PKAPP_STATS): where DLSS 5 waits
double nr_ms();                                  // graphics card time of one picture, 0: none yet
