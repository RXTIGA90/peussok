// SPDX-License-Identifier: GPL-3.0-only
// 12-21: the game's moving HUD (compass letters, map markers) apart from the picture while pictures are made between two originals.
#pragma once
#include <d3d11_4.h>
#include <cstdint>

bool hudlayer_on();                                       // PKAPP_HUDGEN=0 off, 2 shows what is taken for HUD in red
void hudlayer_prepare(bool wait);                         // its shaders: begun ahead of time, and waited for before anything is held up
bool hudlayer_make(ID3D11Device *d, int w, int h);        // the pictures without HUD (shared with the engine) and the work textures
void hudlayer_free();
ID3D11ShaderResourceView *hudlayer_mask(int slot);       // where the original of that slot has HUD (a quarter of its size)
HANDLE hudlayer_handle(int slot);                         // slot 0-2: the original of that slot without its moving HUD
// newest: the original of `slot`; older: the one before it (null: none). motion: from the newest back to the older, in its own pixels
void hudlayer_feed(ID3D11DeviceContext *c, int slot, uint64_t id, ID3D11Texture2D *pic, ID3D11ShaderResourceView *newest, int older_slot, uint64_t older_id, ID3D11ShaderResourceView *older, ID3D11ShaderResourceView *motion, int mw, int mh);
bool hudlayer_has(int slot, uint64_t id);
bool hudlayer_pair(uint64_t ida, int b, uint64_t idb);    // the HUD of this pair was taken out
void hudlayer_plain(ID3D11DeviceContext *c, int slot, uint64_t id, ID3D11Texture2D *pic); // nothing known: the original as it is
// lays the HUD of original b, moved back to the moment t between a and b, over the made picture; false: not known for this pair
bool hudlayer_paste(ID3D11DeviceContext *c, ID3D11RenderTargetView *made, int a, uint64_t ida, int b, uint64_t idb, ID3D11ShaderResourceView *pica, ID3D11ShaderResourceView *picb, float t, bool again = false); // again: over the protections, only what moves or changes
