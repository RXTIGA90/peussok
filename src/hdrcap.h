// SPDX-License-Identifier: GPL-3.0-only
// 1.0.4 (12-01): a monitor or window on an HDR desktop as the input.
// Taken as 8-bit, Windows maps the HDR desktop to SDR with white at 80 nits; with its "SDR content brightness" higher (240 nits on
// the 3070 test PC) the ordinary desktop and games came out up to 3x too bright and clipped. On an HDR monitor the picture is taken
// as 16-bit float (scRGB) instead and brought back here: Windows' own SDR white becomes white, brighter parts roll off softly.
#pragma once
#include "base.h"
#include <d3d11.h>

bool monitor_hdr(HMONITOR m);        // the monitor shows the desktop in HDR (Windows HDR on)
float monitor_sdr_white(HMONITOR m); // its SDR white in scRGB units (1 = 80 nits); 1 when not known

struct HdrToSdr
{
    // The part `box` of an R16G16B16A16_FLOAT (scRGB) texture as a BGRA8 texture of the box's size, SDR white = `white`.
    // white < 0 (12-15): the texture is SDR already in another format (R10G10B10A2 of the game link): only made BGRA8.
    // On the context's own thread (the caller holds whatever lock guards it).
    ID3D11Texture2D *convert(ID3D11DeviceContext *c, ID3D11Texture2D *src, const D3D11_BOX &box, float white);
    // 12-31: the same, drawn straight into `into` (a BGRA8 picture of the box's size): no copy of the 16-bit picture. false: not possible
    // (the texture cannot be read by a shader), nothing drawn.
    bool convert_into(ID3D11DeviceContext *c, ID3D11Texture2D *src, const D3D11_BOX &box, float white, ID3D11RenderTargetView *into);
    void release();
    ~HdrToSdr() { release(); }

private:
    bool make(ID3D11Device *d, int w, int h, DXGI_FORMAT f);
    bool shaders(ID3D11Device *d);
    void draw(ID3D11DeviceContext *c, ID3D11ShaderResourceView *from, ID3D11RenderTargetView *to, int w, int h);
    ID3D11Device *dev = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11Buffer *cb = nullptr;
    ID3D11Texture2D *in = nullptr, *out = nullptr;
    ID3D11ShaderResourceView *srv = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    int w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
};
