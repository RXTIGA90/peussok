// SPDX-License-Identifier: GPL-3.0-only
// 12-30: several pictures of one pair (3x, 4x) without doing the same work again. Looked at what one run of the VFG runtime gives
// the card (its cuLaunchKernel calls, 4K, all three qualities): the first 22 of 32 steps (medium), 22 of 28 (low) and 132 of 153
// (high) are the same for every moment between the two originals, only the rest depends on the moment. Their result is still in the
// card's memory when the next picture of the same pair is made, except one feature map (low / medium) that a later step writes over:
// that one is kept aside and put back. So the first picture of a pair runs whole and the others begin at the first step that differs.
// Three pictures, 4K, 5080: medium 15.4 -> 8.0 ms, high 67.7 -> 32.3 ms, low 5.3 -> 2.7 ms (idle clocks), every byte the same.
// Only the runtime's own import table is answered (as vfg_ampere.cpp does); the NVIDIA files are never changed. When an engine is
// opened the two ways are compared once (reuse_ok); any difference, or a runtime with other steps, and the old way is used.
// PK_VFG_REUSE=0: the old way (tests).
namespace {
typedef int(__stdcall* CuLaunch)(void*, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, CUstream, void**, void**);
typedef int(__stdcall* CuGetFunction)(void**, void*, const char*);
typedef int(__stdcall* CuSetD32)(unsigned long long, unsigned, size_t, CUstream);
typedef int(__stdcall* CuCopy2D)(const void*, CUstream);
typedef int(__stdcall* CuCopy)(unsigned long long, unsigned long long, size_t, CUstream);
typedef int(__stdcall* CuAlloc)(unsigned long long*, size_t);
typedef int(__stdcall* CuFree)(unsigned long long);
struct Reuse {                                             // one per effect
 enum { OFF, WHOLE, REST } way = OFF;
 bool ready = false, passed = false;                       // ready: the shared part of `a`, `b` is in the card's memory
 uint64_t a = 0, b = 0;
 unsigned long long last = 0, kept = 0; size_t bytes = 0, room = 0; // the feature map that is written over, and our copy of it
};
CuLaunch cuLaunch; CuGetFunction cuGetFunction; CuSetD32 cuSetD32; CuCopy2D cuCopy2D; CuCopy cuCopy; CuAlloc cuAlloc; CuFree cuFree;
std::vector<std::pair<void*, int>> reuseKinds;             // 1: the first step that depends on the moment, 2: writes the map to keep
std::mutex reuseLock;
thread_local Reuse* reuseNow = nullptr;                    // the run going on in this thread

int __stdcall ourGetFunction(void** f, void* module, const char* name) {
 const int r = cuGetFunction(f, module, name);
 if (!r && f && name) {
  const int k = !strcmp(name, "model_medium_depth_to_space") || !strcmp(name, "model_small_depth_to_space") || !strcmp(name, "dim32_native_block0_concat_nhwc_padded") ? 1
              : !strcmp(name, "model_medium_attn2") || !strcmp(name, "model_small_attn2") ? 2 : 0;
  std::lock_guard<std::mutex> hold(reuseLock);
  for (size_t i = 0; i < reuseKinds.size(); i++) if (reuseKinds[i].first == *f) { reuseKinds.erase(reuseKinds.begin() + i); break; } // an address used again
  if (k) reuseKinds.push_back({*f, k});
 }
 return r;
}
int reuseKind(void* f) { std::lock_guard<std::mutex> hold(reuseLock); for (auto& k : reuseKinds) if (k.first == f) return k.second; return 0; }
bool reuseDrop() { Reuse* r = reuseNow; return r && r->way == Reuse::REST && !r->passed; } // a step of the shared part, already done
int __stdcall ourLaunch(void* f, unsigned gx, unsigned gy, unsigned gz, unsigned bx, unsigned by, unsigned bz, unsigned shared, CUstream s, void** params, void** extra) {
 Reuse* r = reuseNow;
 if (r && r->way != Reuse::OFF && !r->passed) {
  const int k = reuseKind(f);
  if (k == 1) {
   r->passed = true;
   if (r->way == Reuse::WHOLE) {
    r->ready = true;
    if (r->last) {
     if (r->room < r->bytes) { if (r->kept) cuFree(r->kept); r->kept = 0; r->room = 0; if (!cuAlloc(&r->kept, r->bytes)) r->room = r->bytes; }
     r->ready = r->kept && !cuCopy(r->kept, r->last, r->bytes, s);
    }
   } else if (r->last && cuCopy(r->last, r->kept, r->bytes, s)) return 999;
  } else if (k == 2 && r->way == Reuse::WHOLE && params && params[0]) {
   int size[2]; memcpy(size, params[0], 8); memcpy(&r->last, (const char*)params[0] + 32, 8); // {width, height, table, shift, in, out}
   r->bytes = size[0] > 0 && size[1] > 0 && size[0] < 4096 && size[1] < 4096 ? (size_t)size[0] * size[1] * 2048 : 0;
   if (!r->bytes) r->last = 0;
  }
  if (r->way == Reuse::REST && !r->passed) return 0;
 }
 return cuLaunch(f, gx, gy, gz, bx, by, bz, shared, s, params, extra);
}
int __stdcall ourSetD32(unsigned long long p, unsigned v, size_t n, CUstream s) { return reuseDrop() ? 0 : cuSetD32(p, v, n, s); }
int __stdcall ourCopy2D(const void* c, CUstream s) { return reuseDrop() ? 0 : cuCopy2D(c, s); }

bool reuseHooks() { // once: the runtime's calls into nvcuda.dll that make up a run
 static const bool ok = [] {
  wchar_t e[4]; if (GetEnvironmentVariableW(L"PK_VFG_REUSE", e, 4) == 1 && e[0] == L'0') return false;
  HMODULE cuda = GetModuleHandleW(L"nvcuda.dll"), m = GetModuleHandleW(L"nvVFXVideoFrameGeneration.dll"); if (!cuda || !m) return false;
  cuCopy = reinterpret_cast<CuCopy>(reinterpret_cast<void*>(GetProcAddress(cuda, "cuMemcpyDtoDAsync_v2"))); cuAlloc = reinterpret_cast<CuAlloc>(reinterpret_cast<void*>(GetProcAddress(cuda, "cuMemAlloc_v2")));
  cuFree = reinterpret_cast<CuFree>(reinterpret_cast<void*>(GetProcAddress(cuda, "cuMemFree_v2"))); if (!cuCopy || !cuAlloc || !cuFree) return false;
  struct { const char* name; void* ours; void** real; ULONGLONG* slot; } h[4] = {{"cuLaunchKernel", reinterpret_cast<void*>(ourLaunch), reinterpret_cast<void**>(&cuLaunch), nullptr}, {"cuModuleGetFunction", reinterpret_cast<void*>(ourGetFunction), reinterpret_cast<void**>(&cuGetFunction), nullptr},
   {"cuMemsetD32Async", reinterpret_cast<void*>(ourSetD32), reinterpret_cast<void**>(&cuSetD32), nullptr}, {"cuMemcpy2DAsync_v2", reinterpret_cast<void*>(ourCopy2D), reinterpret_cast<void**>(&cuCopy2D), nullptr}};
  auto* b = reinterpret_cast<uint8_t*>(m); auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(b + reinterpret_cast<IMAGE_DOS_HEADER*>(b)->e_lfanew);
  const IMAGE_DATA_DIRECTORY& d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT]; if (!d.VirtualAddress) return false;
  for (auto* i = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(b + d.VirtualAddress); i->Name; i++) {
   if (_stricmp(reinterpret_cast<const char*>(b + i->Name), "nvcuda.dll") || !i->OriginalFirstThunk) continue;
   auto* n = reinterpret_cast<IMAGE_THUNK_DATA64*>(b + i->OriginalFirstThunk); auto* s = reinterpret_cast<IMAGE_THUNK_DATA64*>(b + i->FirstThunk);
   for (; n->u1.AddressOfData; n++, s++) if (!IMAGE_SNAP_BY_ORDINAL64(n->u1.Ordinal)) for (auto& x : h) if (!strcmp(reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(b + n->u1.AddressOfData)->Name, x.name)) x.slot = &s->u1.Function;
  }
  for (auto& x : h) if (!x.slot) return false;            // all of them or none
  for (auto& x : h) { DWORD was; if (!VirtualProtect(x.slot, 8, PAGE_READWRITE, &was)) return false; *x.real = reinterpret_cast<void*>(*x.slot); *x.slot = reinterpret_cast<ULONGLONG>(x.ours); VirtualProtect(x.slot, 8, was, &was); }
  return true;
 }();
 return ok;
}
struct ReuseRun { ReuseRun(Reuse* r, bool rest) { if (r) { r->way = rest ? Reuse::REST : Reuse::WHOLE; r->passed = false; if (!rest) { r->ready = false; r->last = 0; } reuseNow = r; } }
                  ~ReuseRun() { if (reuseNow) reuseNow->way = Reuse::OFF; reuseNow = nullptr; } };
} // namespace
