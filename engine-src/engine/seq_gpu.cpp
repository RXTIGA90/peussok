// SPDX-License-Identifier: GPL-3.0-only
// GPU-path slot API for the D3D12 offscreen frame generators
// (family 5 = NVIDIA DLSS Frame Generation through pk_dlssg.dll, family 6 = AMD FidelityFX FG through pk_amdfg.dll).
// Same calls as pk_gpu_ctx_* (RIFE) and pk_vfg_gpu_ctx_* (VFG): the application shares D3D11 textures by NT handle,
// the DLL opens them in D3D12 and copies on the GPU (no CPU upload/readback). 2x; DLSS FG 3x/4x (t = i/n) since 11-30.
#include <windows.h>
#include <string>
#include <cstring>
#include <cstdint>
#include <mutex>
#include <cmath>
namespace {
typedef void* (*Create)(const wchar_t*, const wchar_t*, int, int, int, int, int);
typedef void (*Destroy)(void*);
typedef int (*Luid)(void*, uint8_t*);
typedef int (*Import)(void*, HANDLE);
typedef int (*Gen)(void*, int, uint64_t, int, uint64_t, int, double*);
typedef int (*GenMf)(void*, int, uint64_t, int, uint64_t, int, unsigned, unsigned, double*);
struct SeqGpu { void* e = nullptr; Destroy destroy = nullptr; Import import = nullptr; Gen gen = nullptr; GenMf genMf = nullptr; int n = 2; uint64_t lastA = ~0ull, lastB = ~0ull; };
thread_local std::string err;
bool exists(const std::wstring& p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
std::wstring dlssgRuntime(const std::wstring& bundled) {
 wchar_t v[MAX_PATH]; DWORD n = GetEnvironmentVariableW(L"PK_DLSSG_DIR", v, MAX_PATH);
 if (n && n < MAX_PATH && exists(std::wstring(v) + L"\\nvngx_dlssg.dll")) return v;
 if (!bundled.empty() && exists(bundled + L"\\nvngx_dlssg.dll")) return bundled; // 2.3.4: bundled runtime
 n = GetEnvironmentVariableW(L"LOCALAPPDATA", v, MAX_PATH);
 if (n && n < MAX_PATH) { std::wstring c = std::wstring(v) + L"\\Peussok\\nvidia-dlssg"; if (exists(c + L"\\nvngx_dlssg.dll")) return c; }
 return L"";
}
}
extern "C" __declspec(dllexport) const char* pk_seq_gpu_error() { return err.c_str(); }
extern "C" __declspec(dllexport) void* pk_seq_gpu_ctx_create(int family, const wchar_t* modelDir, int w, int h, uint8_t* luid8) {
 static std::mutex createMu; std::lock_guard<std::mutex> lk(createMu); // 11-18: two pipelines created DLSS-G at once -> 0xBAD0000B
 err.clear(); if (family != 5 && family != 6) { err = "family"; return nullptr; }
 const wchar_t* dll = family == 5 ? L"\\pk_dlssg.dll" : L"\\pk_amdfg.dll"; const char* px = family == 5 ? "dg_" : "fg_";
 HMODULE m = LoadLibraryExW((std::wstring(modelDir) + dll).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
 if (!m) { err = "dll load failed"; return nullptr; }
 auto f = [&](const char* n) { return GetProcAddress(m, (std::string(px) + n).c_str()); };
 auto create = reinterpret_cast<Create>(f("create")); auto luid = reinterpret_cast<Luid>(f("gpu_luid"));
 auto* s = new SeqGpu; s->destroy = reinterpret_cast<Destroy>(f("destroy")); s->import = reinterpret_cast<Import>(f("gpu_import")); s->gen = reinterpret_cast<Gen>(f("gpu_generate")); s->genMf = reinterpret_cast<GenMf>(f("gpu_generate_mf"));
 if (!create || !luid || !s->destroy || !s->import || !s->gen) { err = "GPU-path exports missing (old DLL)"; delete s; return nullptr; }
 std::wstring rt = family == 5 ? dlssgRuntime(modelDir) : std::wstring(modelDir);
 if (rt.empty()) { err = "NVIDIA DLSS Frame Generation runtime not found"; delete s; return nullptr; }
 wchar_t lp[MAX_PATH]; DWORD ln = GetEnvironmentVariableW(family == 5 ? L"PK_DLSSG_LOG" : L"PK_AMDFG_LOG", lp, MAX_PATH);
 s->e = create(rt.c_str(), ln && ln < MAX_PATH ? lp : nullptr, w, h, w, h, 1); // 1 = B8G8R8A8 (host frames are BGRA)
 if (!s->e) { err = "create failed"; delete s; return nullptr; }
 if (luid(s->e, luid8)) { err = "luid"; s->destroy(s->e); delete s; return nullptr; }
 return s;
}
extern "C" __declspec(dllexport) int pk_seq_gpu_ctx_import(void* p, HANDLE h) { auto* s = static_cast<SeqGpu*>(p); if (!s) return -1; int r = s->import(s->e, h); if (r < 0) err = "import"; return r; }
extern "C" __declspec(dllexport) int pk_seq_gpu_ctx_generate(void* p, int a, uint64_t aid, int b, uint64_t bid, int out, float t, double* ms3) {
 auto* s = static_cast<SeqGpu*>(p); if (!s) return -1;
 double ms = 0; int r;
 // 12-04: a pair's first call is index 1 (3x/4x ask 1/n first), so a new pair that starts at the midpoint is 2x. Before, n stayed 4
 // after 4x -> 2x and every pair was asked for index 2 of 4 alone: DLSS-G's multi-frame then showed overlapping pictures for a while.
 const bool newPair = aid != s->lastA || bid != s->lastB;
 s->lastA = aid; s->lastB = bid;
 if (newPair && t > 0.499f && t < 0.501f) s->n = 2;
 if (t > 0.499f && t < 0.501f && s->n == 2) r = s->gen(s->e, a, aid, b, bid, out, &ms);
 else {
  // n stays from the previous call while t fits it (4x asks 1/4, 2/4, 3/4 and 2/4 is also the midpoint)
  auto fits = [&](int k) { float x = t * k; return std::fabs(x - std::round(x)) < 1e-3f && std::round(x) >= 1 && std::round(x) < k; };
  if (!fits(s->n)) { int k = 2; while (k <= 6 && !fits(k)) k++; if (k > 6) { err = "t not i/n"; return -4; } s->n = k; }
  if (s->n == 2) r = s->gen(s->e, a, aid, b, bid, out, &ms);
  else if (!s->genMf) { err = "multi-frame needs a newer pk_dlssg.dll"; return -4; }
  else r = s->genMf(s->e, a, aid, b, bid, out, (unsigned)(s->n - 1), (unsigned)std::lround(t * s->n), &ms);
 }
 if (r) { err = "generate " + std::to_string(r); return r; }
 if (ms3) { ms3[0] = 0; ms3[1] = ms; ms3[2] = 0; } return 0;
}
extern "C" __declspec(dllexport) void pk_seq_gpu_ctx_destroy(void* p) { auto* s = static_cast<SeqGpu*>(p); if (!s) return; if (s->e) s->destroy(s->e); delete s; }
