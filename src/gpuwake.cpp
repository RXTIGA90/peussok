// SPDX-License-Identifier: GPL-3.0-only
// 12-03 (RTX 3070): a graphics card that stays at a low clock.
// With VFG alone the card is a third busy, the driver keeps it at 675-1005 of 1995 MHz, a made picture then takes 17-20 ms instead
// of 5, the next original comes before it is done, pictures are left out and the card stays even less busy: 2x stayed at 60 fps
// for half a minute after generation was switched on, until by chance it got fast (made 17 -> 1 ms, 120 fps).
// Nothing is changed in the driver's settings: while made pictures are slow and the clock is low, a small calculation of our own
// on a device of its own keeps the card busy for about a second, until the driver raises the clock; then the made pictures
// themselves keep it up. PKAPP_WAKE=0: tests.
#include "video.h"
#include "sys.h"
#include <d3d11.h>
#include <d3dcompiler.h>

static volatile LONG64 wake_until, asked_at;
static const char *volatile wake_why = "";
static HANDLE wake_event, wake_thread;
static volatile LONG wake_stop; // never set: the thread ends with the program
static volatile LONG wake_busy;  // 12-12: a wake is running (gpu_wake_wait waits for it)
// 12-12: a clock held below the card's top (nvidia-smi -lgc, a power limit): a wake that leaves it where it was under full load
// for the whole time takes that clock as the top for 10 minutes, so it is not woken over and over for nothing.
static volatile float held_top;
static volatile LONG64 held_at;
static bool clock_now(float &mhz, float &top)
{
    if (!sys_gpu_clock(mhz, top)) return false;
    if (held_top > 0 && (LONG64)GetTickCount64() - held_at < 600000) top = (std::min)(top, (float)held_top);
    return true;
}

static const char wake_hlsl[] =
    "RWStructuredBuffer<float> o : register(u0);\n"
    "cbuffer C : register(b0) { uint n; uint3 pad; };\n"
    "[numthreads(64, 1, 1)] void main(uint3 t : SV_DispatchThreadID)\n"
    "{\n"
    "    float a = t.x * 1e-6, b = 1.0001;\n"
    "    for (uint i = 0; i < n; i++) { a = a * b + 1e-7; b = b * 0.99999 + 1e-6; }\n"
    "    if (a == 12345.678) o[t.x & 63] = a + b;\n"
    "}\n";

static double now_ms()
{
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

static DWORD WINAPI wake_main(void *)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    ID3D11Device *d = nullptr;
    ID3D11DeviceContext *c = nullptr;
    ID3D11ComputeShader *cs = nullptr;
    ID3D11Buffer *buf = nullptr, *cb = nullptr;
    ID3D11UnorderedAccessView *uav = nullptr;
    ID3D11Query *q = nullptr;
    ID3DBlob *code = nullptr, *err = nullptr;
    bool ok = SUCCEEDED(D3D11CreateDevice(video_adapter(), video_adapter() ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c)) &&
              SUCCEEDED(D3DCompile(wake_hlsl, sizeof wake_hlsl - 1, "wake", nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err)) &&
              SUCCEEDED(d->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs));
    if (ok)
    {
        D3D11_BUFFER_DESC bd = {64 * sizeof(float), D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(float)};
        D3D11_BUFFER_DESC cd = {16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
        ok = SUCCEEDED(d->CreateBuffer(&bd, nullptr, &buf)) && SUCCEEDED(d->CreateUnorderedAccessView(buf, nullptr, &uav)) && SUCCEEDED(d->CreateBuffer(&cd, nullptr, &cb)) && SUCCEEDED(d->CreateQuery(&qd, &q));
    }
    if (code) code->Release();
    if (err) err->Release();
    if (!ok) logf("gpu-wake: not available");
    unsigned n = 4000; // loop steps, set so that one round takes about 1.5 ms
    while (!wake_stop)
    {
        WaitForSingleObject(wake_event, INFINITE);
        if (wake_stop || !ok) { InterlockedExchange(&wake_busy, 0); continue; }
        float mhz = -1, top = -1;
        if (!clock_now(mhz, top)) { logf("gpu-wake: no clock reading, not used"); ok = false; InterlockedExchange(&wake_busy, 0); continue; }
        const char *why = wake_why;
        if (mhz >= 0.8f * top) { InterlockedExchange(&wake_busy, 0); continue; } // already fast: the made pictures are slow for another reason
        InterlockedExchange(&wake_busy, 1);
        const float from = mhz;
        const double t0 = now_ms();
        double high_since = 0, next_read = t0 + 100;
        int rounds = 0;
        c->CSSetShader(cs, nullptr, 0);
        c->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        c->CSSetConstantBuffers(0, 1, &cb);
        while (!wake_stop && (LONG64)GetTickCount64() < wake_until)
        {
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(c->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { *(unsigned *)m.pData = n; c->Unmap(cb, 0); }
            const double s = now_ms();
            c->Dispatch(512, 1, 1);
            c->End(q);
            c->Flush();
            while (c->GetData(q, nullptr, 0, 0) == S_FALSE && now_ms() - s < 50) Sleep(0);
            const double took = now_ms() - s;
            if (took < 1.0 && n < 400000) n = n * 5 / 4 + 1;
            else if (took > 2.0 && n > 100) n = n * 3 / 4;
            rounds++;
            Sleep(1); // about half of the time: enough for the driver, the made pictures still come first
            if (now_ms() >= next_read)
            {
                next_read = now_ms() + 100;
                if (clock_now(mhz, top) && mhz >= 0.85f * top) { if (!high_since) high_since = now_ms(); }
                else high_since = 0;
                if (high_since && now_ms() - high_since > 300) break; // up: the made pictures keep it there
            }
        }
        ID3D11UnorderedAccessView *none = nullptr;
        c->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
        logf("gpu-wake: %s, %d rounds in %.0f ms, clock %.0f -> %.0f of %.0f MHz", why, rounds, now_ms() - t0, from, mhz, top);
        if (!high_since && now_ms() - t0 > 1200 && mhz < 1.05f * from + 30) { held_top = mhz * 1.02f; held_at = (LONG64)GetTickCount64(); logf("gpu-wake: the clock stays at %.0f MHz under load: taken as the top for 10 minutes", mhz); }
        InterlockedExchange(&wake_busy, 0);
    }
    if (q) q->Release();
    if (uav) uav->Release();
    if (buf) buf->Release();
    if (cb) cb->Release();
    if (cs) cs->Release();
    if (c) c->Release();
    if (d) d->Release();
    return 0;
}

// 12-12 (user: "벤치마크는 최대 성능 확인해야"): the benchmark wakes the card before each line and waits until it is up (at most
// max_ms), so a line is not timed at a clock the driver lowered while nothing ran between the lines.
bool gpu_clock_low()
{
    float mhz = -1, top = -1;
    return clock_now(mhz, top) && mhz < 0.8f * top;
}
bool gpu_wake_wait(const char *why, int max_ms)
{
    if (!gpu_clock_low()) return false;
    asked_at = 0;
    gpu_wake(why);
    const ULONGLONG t0 = GetTickCount64();
    Sleep(20);
    while (GetTickCount64() - t0 < (ULONGLONG)max_ms && (wake_busy || GetTickCount64() - t0 < 100)) Sleep(10);
    return true;
}
void gpu_wake(const char *why)
{
    static const bool off = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_WAKE", e, 4) && e[0] == L'0'; }();
    if (off) return;
    const LONG64 t = (LONG64)GetTickCount64();
    if (asked_at && t - asked_at < 3000) return; // once in three seconds at most
    asked_at = t;
    wake_why = why;
    wake_until = t + 1500;
    if (!wake_busy && wake_thread) InterlockedExchange(&wake_busy, 1); // set before the thread looks, so a waiter sees it at once; cleared there
    if (!wake_thread)
    {
        wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        wake_thread = CreateThread(nullptr, 0, wake_main, nullptr, 0, nullptr);
    }
    SetEvent(wake_event);
}

