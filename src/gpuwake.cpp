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
#include "bench.h"
#include <d3d11.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <functional>

static volatile LONG64 wake_until, asked_at;
static const char *volatile wake_why = "";
static HANDLE wake_event, wake_thread;
static volatile LONG wake_stop; // never set: the thread ends with the program
static volatile LONG wake_busy;  // 12-12: a wake is running (gpu_wake_wait waits for it)
// 12-12: a clock held below the card's top (nvidia-smi -lgc, a power limit): a wake that leaves it where it was under full load
// for the whole time takes that clock as the top for 10 minutes, so it is not woken over and over for nothing.
static bool learned;         // the wake thread only
static ULONGLONG blind_at;
static volatile LONG looked; // the first wake of a card of another maker
static volatile LONG hold;   // 12-23: gpu_hold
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

// not an NVIDIA card (the one in use: a PC may have both)
static bool other_card()
{
    static const bool o = [] { DXGI_ADAPTER_DESC d{}; return video_adapter() && SUCCEEDED(video_adapter()->GetDesc(&d)) && d.VendorId != 0x10DE; }();
    return o;
}
static double now_ms()
{
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

// 12-23 (user, RX 6600: FSR 3.1 27-36 ms at every size and the card 17-27% busy; woken before each line it was as slow): AMD's driver
// lowers the clock in the gaps between the small steps of a made picture. As long as the hold is on, one group of 64 threads works
// beside them on a compute queue of its own (one of the 28 compute units of an RX 6600), so the card is never idle. A load over the
// whole card on a second Direct3D 11 device kept the clock too, but took two thirds of the card even at the lowest priority (Radeon
// of a Ryzen: RIFE 4.6 126 -> 374 ms).
static const char hold_hlsl[] =
    "RWStructuredBuffer<float> o : register(u0);\n"
    "cbuffer C : register(b0) { uint n; };\n"
    "[numthreads(64, 1, 1)] void main(uint3 t : SV_DispatchThreadID)\n"
    "{\n"
    "    float a = t.x * 1e-6, b = 1.0001;\n"
    "    for (uint i = 0; i < n; i++) { a = a * b + 1e-7; b = b * 0.99999 + 1e-6; }\n"
    "    if (a == 12345.678) o[t.x & 63] = a + b;\n"
    "}\n";
template <class T> static void drop(T *&p) { if (p) p->Release(); p = nullptr; }
static void hold_run(const std::function<bool()> &on)
{
    static const double want = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_HOLD_US", v, 8) ? _wtoi(v) / 1000.0 : 1.0; }(); // tests
    static const int groups = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_HOLD_N", v, 8) ? _wtoi(v) : 1; }(); // tests
    static bool bad;
    if (bad) { while (!wake_stop && hold) Sleep(20); return; }
    ID3D12Device *d = nullptr;
    ID3D12CommandQueue *q = nullptr;
    ID3D12RootSignature *rs = nullptr;
    ID3D12PipelineState *ps = nullptr;
    ID3D12Resource *buf = nullptr;
    ID3D12Fence *f = nullptr;
    enum { DEEP = 3 };
    ID3D12CommandAllocator *al[DEEP] = {};
    ID3D12GraphicsCommandList *cl[DEEP] = {};
    ID3DBlob *code = nullptr, *sig = nullptr, *err = nullptr;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    D3D12_ROOT_PARAMETER rp[2] = {};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rp[0].Constants.Num32BitValues = 1;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    D3D12_ROOT_SIGNATURE_DESC rd = {2, rp, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_COMPUTE, D3D12_COMMAND_QUEUE_PRIORITY_NORMAL, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC bd = {};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = 256;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    bool ok = ev && video_adapter() && SUCCEEDED(D3D12CreateDevice(video_adapter(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d))) &&
              SUCCEEDED(D3DCompile(hold_hlsl, sizeof hold_hlsl - 1, "hold", nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err)) &&
              SUCCEEDED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) &&
              SUCCEEDED(d->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&rs))) && SUCCEEDED(d->CreateCommandQueue(&qd, IID_PPV_ARGS(&q))) &&
              SUCCEEDED(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&buf))) && SUCCEEDED(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&f)));
    if (ok)
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = rs;
        pd.CS = {code->GetBufferPointer(), code->GetBufferSize()};
        ok = SUCCEEDED(d->CreateComputePipelineState(&pd, IID_PPV_ARGS(&ps)));
    }
    for (int i = 0; ok && i < DEEP; i++)
        ok = SUCCEEDED(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&al[i]))) && SUCCEEDED(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, al[i], ps, IID_PPV_ARGS(&cl[i]))) && SUCCEEDED(cl[i]->Close());
    if (ok)
    {
        static unsigned n = 20000;
        const double t0 = now_ms();
        double last = t0, sum = 0, low = 1e9, next = t0 + 200;
        int reads = 0;
        UINT64 sent = 0;
        while (!wake_stop && on())
        {
            if (sent >= DEEP) // two rounds are always waiting, so there is no gap between them
            {
                const UINT64 need = sent - DEEP + 1;
                if (f->GetCompletedValue() < need) { f->SetEventOnCompletion(need, ev); if (WaitForSingleObject(ev, 1000) != WAIT_OBJECT_0) break; }
                const double t = now_ms(), took = t - last;
                last = t;
                if (took < want * 0.7 && n < 4000000) n = n * 9 / 8 + 1;
                else if (took > want * 1.4 && n > 500) n = n * 15 / 16;
            }
            const int k = (int)(sent % DEEP);
            if (FAILED(al[k]->Reset()) || FAILED(cl[k]->Reset(al[k], ps))) break;
            cl[k]->SetComputeRootSignature(rs);
            cl[k]->SetComputeRoot32BitConstant(0, n, 0);
            cl[k]->SetComputeRootUnorderedAccessView(1, buf->GetGPUVirtualAddress());
            cl[k]->Dispatch((UINT)groups, 1, 1);
            if (FAILED(cl[k]->Close())) break;
            ID3D12CommandList *one[] = {cl[k]};
            q->ExecuteCommandLists(1, one);
            if (FAILED(q->Signal(f, ++sent))) break;
            if (now_ms() >= next)
            {
                next = now_ms() + 200;
                float mhz = 0, top = 0;
                if (sys_gpu_clock(mhz, top)) { sum += mhz; low = (std::min)(low, (double)mhz); reads++; }
            }
        }
        if (f->GetCompletedValue() < sent) { f->SetEventOnCompletion(sent, ev); WaitForSingleObject(ev, 1000); }
        logf("gpu-hold: %.1f s, %llu rounds of %u steps, clock %.0f MHz (lowest %.0f)", (now_ms() - t0) / 1000, (unsigned long long)sent, n, reads ? sum / reads : 0.0, reads ? low : 0.0);
    }
    else { bad = true; logf("gpu-hold: not available"); }
    for (int i = 0; i < DEEP; i++) { drop(cl[i]); drop(al[i]); }
    drop(f); drop(buf); drop(ps); drop(rs); drop(q); drop(d); drop(code); drop(sig); drop(err);
    if (ev) CloseHandle(ev);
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
        if (hold) { InterlockedExchange(&wake_busy, 0); hold_run([] { return hold != 0; }); continue; }
        float mhz = -1, top = -1;
        const bool read = clock_now(mhz, top);
        if (!read && !other_card()) { logf("gpu-wake: no clock reading, not used"); ok = false; InterlockedExchange(&wake_busy, 0); continue; }
        // 12-23 (RX 6600): a card of another maker says no highest clock: it is loaded once for 0.8 s and the highest one seen is
        // taken; without any reading it is woken for that long in the benchmark only (a load nobody can check is not put on a game).
        const bool blind = !read, learn = !learned && other_card();
        if (blind && (!bench_running || (blind_at && GetTickCount64() - blind_at < 10000))) { InterlockedExchange(&wake_busy, 0); continue; }
        if (blind) blind_at = GetTickCount64();
        learned = true;
        const LONG64 full_until = blind || learn ? (LONG64)GetTickCount64() + 800 : 0;
        const char *why = wake_why;
        static const bool force = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_HOLD", e, 4) && e[0] == L'3'; }(); // tests: tried at once
        static const double gain = [] { wchar_t e[8]; return GetEnvironmentVariableW(L"PKAPP_HOLD_GAIN", e, 8) ? _wtoi(e) / 100.0 : 0.8; }(); // tests
        if (!full_until && !force && mhz >= 0.8f * top) { InterlockedExchange(&wake_busy, 0); continue; } // already fast: the made pictures are slow for another reason
        // in a game: a card that falls back each time gains nothing from being loaded over and over (three times in half a minute: left
        // alone for ten minutes)
        if (other_card() && !bench_running)
        {
            static ULONGLONG first, rest;
            static int times;
            const ULONGLONG t = GetTickCount64();
            if (t < rest) { InterlockedExchange(&wake_busy, 0); continue; }
            if (!first || t - first > 30000) { first = t; times = 0; }
            if (++times > (force ? 0 : 3))
            {
                // 12-23: a wake does not last here: kept busy instead, if that makes the pictures at least a fifth faster
                first = 0;
                InterlockedExchange(&wake_busy, 0);
                const double before = num.generate.get(), t1 = now_ms();
                LONG64 made = num.made_count;
                double seen = t1, after = 0;
                hold_run([&] {
                    const double now = now_ms();
                    if (num.made_count != made) { made = num.made_count; seen = now; }
                    if (now - seen > 3000 || hold || bench_running) return false; // nothing is made any more
                    if (!after && now - t1 > 4000) { after = num.generate.get(); if (!(after < gain * before)) return false; }
                    return true;
                });
                logf("gpu-hold: a made picture took %.1f ms, %.1f ms while the card was kept busy", before, after);
                if (!after || !(after < gain * before)) rest = GetTickCount64() + 600000; // no gain: left alone for ten minutes
                continue;
            }
        }
        InterlockedExchange(&wake_busy, 1);
        const float from = mhz;
        const double t0 = now_ms();
        double high_since = 0, next_read = t0 + 100;
        int rounds = 0;
        c->CSSetShader(cs, nullptr, 0);
        c->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        c->CSSetConstantBuffers(0, 1, &cb);
        while (!wake_stop && (LONG64)GetTickCount64() < (full_until ? full_until : (LONG64)wake_until))
        {
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(c->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { *(unsigned *)m.pData = n; c->Unmap(cb, 0); }
            const double s = now_ms();
            c->Dispatch(512, 1, 1);
            c->End(q);
            c->Flush();
            while (c->GetData(q, nullptr, 0, 0) == S_FALSE && now_ms() - s < 50) Sleep(0);
            const double took = now_ms() - s;
            // 12-23: half of the time is not enough for AMD's driver (a Radeon stayed at 600 of 2200 MHz): no pause there
            const double want = other_card() ? 4.0 : 1.5;
            if (took < want - 0.5 && n < 400000) n = n * 5 / 4 + 1;
            else if (took > want + 0.5 && n > 100) n = n * 3 / 4;
            rounds++;
            if (!other_card()) Sleep(1); // about half of the time: enough for the driver, the made pictures still come first
            if (now_ms() >= next_read)
            {
                next_read = now_ms() + 100;
                if (clock_now(mhz, top) && mhz >= 0.85f * top) { if (!high_since) high_since = now_ms(); }
                else high_since = 0;
                if (!full_until && high_since && now_ms() - high_since > 300) break; // up: the made pictures keep it there
            }
        }
        ID3D11UnorderedAccessView *none = nullptr;
        c->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
        logf("gpu-wake: %s, %d rounds in %.0f ms, clock %.0f -> %.0f of %.0f MHz", why, rounds, now_ms() - t0, from, mhz, top);
        if (!full_until && !high_since && now_ms() - t0 > 1200 && mhz < 1.05f * from + 30) { held_top = mhz * 1.02f; held_at = (LONG64)GetTickCount64(); logf("gpu-wake: the clock stays at %.0f MHz under load: taken as the top for 10 minutes", mhz); }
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
    if (other_card() && !InterlockedExchange(&looked, 1)) return true; // its highest clock is not known yet
    if (!clock_now(mhz, top)) return other_card();
    return mhz < 0.8f * top;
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
static void wake_begin()
{
    if (wake_thread) return;
    wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    wake_thread = CreateThread(nullptr, 0, wake_main, nullptr, 0, nullptr);
}
bool gpu_hold_possible()
{
    static const bool off = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_HOLD", e, 4) && e[0] == L'0'; }(); // tests
    return !off && other_card();
}
void gpu_hold(bool on)
{
    if (!gpu_hold_possible() || (hold != 0) == on) return;
    InterlockedExchange(&hold, on ? 1 : 0);
    if (!on) return;
    wake_begin();
    SetEvent(wake_event);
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
    wake_begin();
    SetEvent(wake_event);
}

