// SPDX-License-Identifier: GPL-3.0-only
// 12-27 (user: "피부가 안 좋고 8자 주름이 있고 덜 이쁜데 뷰티 필터 같은 게 있으면"): a face filter laid over what DLSS 5 drew. See beauty.cpp.
#pragma once
#include <d3d11.h>
void beauty_see(ID3D11DeviceContext *c, ID3D11ShaderResourceView *picture, int w, int h, bool cut); // every original: look for faces in it (nothing is waited for)
void beauty_draw(ID3D11DeviceContext *c, ID3D11RenderTargetView *target, ID3D11ShaderResourceView *same, int w, int h, float strength, bool men = false); // 0-1.2, on the picture itself
void beauty_cut(); // the original just looked at turned out to begin a scene (known a little later)
void beauty_drop(); // the device is going away
int beauty_state(); // -1: this Windows cannot find faces, 0 not known yet, 1 ready
