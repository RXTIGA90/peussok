// SPDX-License-Identifier: GPL-3.0-only
// 12-23: shaders made once, ahead of time, by a few quiet threads: making them when they are first needed stopped the picture for over a second.
#pragma once
#include <windows.h>
#include <d3dcommon.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>

struct ShaderName { const char *entry, *target; };
template <int N> class ShaderSet
{
    const ShaderName (&names)[N];
    ID3DBlob *(*const make)(const char *entry, const char *target);
    std::once_flag once[N], started;
    ID3DBlob *code[N] = {};
    std::atomic<int> next{0};
    ID3DBlob *at(int i) { std::call_once(once[i], [&] { code[i] = make(names[i].entry, names[i].target); }); return code[i]; }

public:
    ShaderSet(const ShaderName (&n)[N], ID3DBlob *(*m)(const char *, const char *)) : names(n), make(m) {}
    void start() // does not wait
    {
        std::call_once(started, [this] {
            for (int t = 0; t < 3; t++)
                std::thread([this] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); for (int i; (i = next++) < N;) at(i); }).detach();
        });
    }
    void wait() { start(); for (int i = 0; i < N; i++) at(i); }
    ID3DBlob *get(const char *entry) // the caller releases it; null: it does not compile
    {
        for (int i = 0; i < N; i++)
            if (!strcmp(names[i].entry, entry)) { ID3DBlob *b = at(i); if (b) b->AddRef(); return b; }
        return nullptr;
    }
};
