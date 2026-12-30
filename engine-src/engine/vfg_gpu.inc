// SPDX-License-Identifier: GPL-3.0-only
// 11-16 night, TEST ONLY (included at the end of vfg_engine.cpp): VFG on the zero-copy GPU path. The application's shared
// D3D11 textures (NT handles) are imported into CUDA (driver API from nvcuda.dll, loaded at run time), copied into
// pitched BGRA buffers, converted to the SDK's RGBA slots, interpolated, and written back into the output texture.
// Same slot numbering as pk_gpu_ctx_* (0-2 inputs, 3-4 outputs).
namespace {
typedef int CUresult; typedef int CUdevice; struct CUctx_st; typedef CUctx_st* CUcontext; typedef unsigned long long CUdeviceptr;
struct CUextMemory_st; typedef CUextMemory_st* CUexternalMemory; struct CUmipmappedArray_st; typedef CUmipmappedArray_st* CUmipmappedArray;
struct CUarray_st; typedef CUarray_st* CUarray;
struct CuExtMemDesc { int type; union { int fd; struct { void* handle; const void* name; } win32; const void* sci; } handle; unsigned long long size; unsigned int flags; unsigned int reserved[16]; };
struct CuArray3DDesc { size_t Width, Height, Depth; int Format; unsigned int NumChannels; unsigned int Flags; };
struct CuExtMipDesc { unsigned long long offset; CuArray3DDesc arrayDesc; unsigned int numLevels; unsigned int reserved[16]; };
struct CuMemcpy2D { size_t srcXInBytes, srcY; int srcMemoryType; const void* srcHost; CUdeviceptr srcDevice; CUarray srcArray; size_t srcPitch;
                    size_t dstXInBytes, dstY; int dstMemoryType; void* dstHost; CUdeviceptr dstDevice; CUarray dstArray; size_t dstPitch; size_t WidthInBytes, Height; };
struct Cu {
 HMODULE m = nullptr;
 CUresult (*init)(unsigned) = nullptr; CUresult (*deviceGet)(CUdevice*, int) = nullptr;
 CUresult (*getLuid)(char*, unsigned*, CUdevice) = nullptr; CUresult (*primaryRetain)(CUcontext*, CUdevice) = nullptr;
 CUresult (*push)(CUcontext) = nullptr; CUresult (*pop)(CUcontext*) = nullptr;
 CUresult (*importMem)(CUexternalMemory*, const CuExtMemDesc*) = nullptr; CUresult (*mapMip)(CUmipmappedArray*, CUexternalMemory, const CuExtMipDesc*) = nullptr;
 CUresult (*mipLevel)(CUarray*, CUmipmappedArray, unsigned) = nullptr; CUresult (*destroyMem)(CUexternalMemory) = nullptr; CUresult (*mipDestroy)(CUmipmappedArray) = nullptr;
 CUresult (*copy2D)(const CuMemcpy2D*, CUstream) = nullptr; CUresult (*sync)(CUstream) = nullptr;
 template <class F> bool get(F& f, const char* n) { f = reinterpret_cast<F>(GetProcAddress(m, n)); return f != nullptr; }
 bool load() {
  m = LoadLibraryW(L"nvcuda.dll"); if (!m) return false;
  return get(init, "cuInit") && get(deviceGet, "cuDeviceGet") && get(getLuid, "cuDeviceGetLuid") && get(primaryRetain, "cuDevicePrimaryCtxRetain") &&
         get(push, "cuCtxPushCurrent_v2") && get(pop, "cuCtxPopCurrent_v2") && get(importMem, "cuImportExternalMemory") && get(mapMip, "cuExternalMemoryGetMappedMipmappedArray") &&
         get(mipLevel, "cuMipmappedArrayGetLevel") && get(destroyMem, "cuDestroyExternalMemory") && get(mipDestroy, "cuMipmappedArrayDestroy") && get(copy2D, "cuMemcpy2DAsync_v2") && get(sync, "cuStreamSynchronize");
 }
};
std::string g_vfgGpuError;
struct VfgGpu {
 Vfg* v = nullptr; Cu cu; CUcontext ctx = nullptr; int w = 0, h = 0, n = 0;
 CUexternalMemory mem[5]{}; CUmipmappedArray mip[5]{}; CUarray arr[5]{};
 NvCVImage lin[5]{};                         // pitched BGRA staging per slot
 int slotOf[2]{-1, -1}; uint64_t idOf[2]{};  // which input slot + id sits in v->src[k]
 // 1.0.4 (12-03): 3x / 4x. One picture alone used the GPU about half the time (4K: 3.5 ms a picture, one after another, while
 // the application waited for the screen). After a picture of a pair, the next one of the same pair is started at once on a
 // second effect and stream; the next call only waits for what is left of it. PK_VFG_PAR=0 turns it off (tests).
 NvVFX_Handle fx2 = nullptr; CUstream s2 = nullptr; NvCVImage dst2{}, tmp2{}, lin2{};
 bool ahead = false; uint64_t aheadA = 0, aheadB = 0; float aheadT = 0; int aheadKa = -1, aheadKb = -1;
 uint64_t lastA = 0, lastB = 0; float lastT = 0;
 // 12-30: the pictures after the first of a pair on the same effect, from the part all of them share (vfg_reuse.inc). The second
 // effect is not needed then (medium: 1.6 GB of the card's memory), except for two models.
 Reuse re; bool reuse = false; CUstream aheadS = nullptr;
 int runOne(float t, uint64_t aid, uint64_t bid) { // on v->fx, whose two inputs are set; whole, or only the rest when this pair was the last one
  Api& a = v->api; const bool rest = reuse && aid && bid && re.ready && re.a == aid && re.b == bid;
  if (a.setU32(v->fx, "ShotChange", 0) || a.setF32(v->fx, "Timestep", t)) return -1;
  int rc; { ReuseRun now(reuse ? &re : nullptr, rest); rc = a.run(v->fx, 0); }
  if (reuse && !re.passed) { re.ready = false; if (rest) rc = -1; } // never came to the first step that differs
  if (rc) re.ready = false; else if (!rest) { re.a = aid; re.b = bid; }
  return rc;
 }
 // Is a picture made from the shared part the same, byte for byte, as a whole run? Two pictures of blocks that moved.
 bool reuse_ok() {
  if (!reuseHooks()) return false;
  Api& a = v->api; reuse = true; bool same = false; const size_t n = (size_t)w * h * 4;
  std::vector<uint8_t> p(n), q(n);
  auto up = [&](int k, int dx, int dy) {
   for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { const unsigned c = ((unsigned)((x + dx) >> 5) * 2654435761u) ^ ((unsigned)((y + dy) >> 5) * 40503u * 65537u); uint8_t* o = &p[((size_t)y * w + x) * 4]; o[0] = (uint8_t)(c >> 8); o[1] = (uint8_t)(c >> 16); o[2] = (uint8_t)((c >> 24) + (x & 31)); o[3] = 255; }
   NvCVImage view{}; return !a.imgInit(&view, w, h, w * 4, p.data(), NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_CPU) && !a.imgTransfer(&view, &v->src[k], 1.f, v->stream, &v->tmp) && !cu.sync(v->stream);
  };
  auto down = [&](std::vector<uint8_t>& o) { NvCVImage view{}; return !a.imgInit(&view, w, h, w * 4, o.data(), NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_CPU) && !a.imgTransfer(&v->dst, &view, 1.f, v->stream, &v->tmp) && !cu.sync(v->stream); };
  if (up(0, 0, 0) && up(1, 13, 5) && !a.setImage(v->fx, "SrcImage0", &v->src[0]) && !a.setImage(v->fx, "SrcImage1", &v->src[1]) &&
      !runOne(0.75f, 1, 2) && down(p) && !runOne(0.25f, 3, 4) && re.ready && !runOne(0.5f, 3, 4) && !runOne(0.75f, 3, 4) && down(q)) same = p == q;
  size_t flat = 0; for (size_t i = 4; i < n; i += 4096) flat += q[i + 2] == q[i - 2]; // blue has a slope along x; a blank picture proves nothing
  if (flat > n / 4096 * 9 / 10 && same) same = false;
  re.ready = false; re.a = re.b = 0; reuse = same;
  vfgLog(std::string("vfg reuse: ") + (same ? "on" : p == q ? "off (blank)" : "off (not the same)"));
  return same;
 }
 // 12-25: started the moment the first picture was out, the second one kept the card busy while the application still had to finish
 // that first one (0.35 ms of drawing waited 1.5 ms behind it: 4K 4x, 5080). With defer the application says when (pk_vfg_gpu_ctx_go).
 bool defer = false, wait2 = false; uint64_t w2A = 0, w2B = 0; float w2T = 0; int w2Ka = -1, w2Kb = -1;
 // 12-10 (test, PK_VFG_SIDE=0/1): 3x / 4x with two models. The middle picture of a pair (t near 1/2: the farthest from both
 // originals, where the high model's gain is largest) is made by the chosen model on the second effect; the pictures beside
 // it (1/4, 3/4: nearer an original) by the faster SIDE model on the first. 4K 4x: high every picture did not keep up (auto
 // went low), high + 2 medium is about 15 ms a pair.
 bool mix = false; unsigned hiMode = 2;
 // PK_VFG_HALF=1 (with SIDE): the middle picture first, then each side one halfway between an original and that middle one
 // (1/4 = half of original A -> middle, 3/4 = half of middle -> B): half the motion for the faster model, one input already clean.
 // 12-11 (test, PK_VFG_FIRST=1, user: VFG 4x latency 46-55 ms): with HALF the 1/4 waited for the high middle one (first made
 // picture 16-17 ms after B arrived). FIRST: 1/4 straight from A and B on the side model while the middle one runs beside it
 // (the =1 way for 1/4 only), 3/4 still from the middle one.
 bool first = false;
 bool half = false; uint64_t midA = 0, midB = 0; float midT = 0.5f; // the high picture kept in dst2 (4x: 1/2, 3x: 1/3)
 // half: 3/4 is started on the first effect's stream as soon as 1/4 is out, while the application shows 1/4 and 2/4
 NvCVImage lin3{}; bool pend3 = false; uint64_t p3A = 0, p3B = 0; float p3T = 0;
 // 1/2 (2x, 4x) and 1/3 (3x; 2/3 goes to the side model: two high pictures per pair did not keep up, 4K 3x 30 fps on a 5080)
 static bool middle(float t) { return std::fabs(t - 0.5f) < 0.05f || std::fabs(t - 1.f / 3.f) < 0.03f; }
 bool setup2() {
  wchar_t e[4]; if (!mix && GetEnvironmentVariableW(L"PK_VFG_PAR", e, 4) == 1 && e[0] == L'0') return false;
  Api& a = v->api;
  if (a.streamCreate(&s2)) { s2 = nullptr; return false; }
  if (a.imgAlloc(&dst2, w, h, NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 32) || a.imgAlloc(&lin2, w, h, NVCV_BGRA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 256)) return false;
  if (a.create("VideoFrameGeneration", &fx2)) { fx2 = nullptr; return false; }
  if (a.setStream(fx2, "CudaStream", s2) || a.setU32(fx2, "InputWidth", w) || a.setU32(fx2, "InputHeight", h) || a.setU32(fx2, "Mode", mix ? hiMode : v->mode) ||
      a.setU32(fx2, "AutomaticShotChangeDetectionEnabled", Vfg::shot_detection()) || a.load(fx2) || a.setImage(fx2, "DstImage0", &dst2) || a.setU32(fx2, "FrameMultiplier", 0)) {
   a.destroy(fx2); fx2 = nullptr; return false;
  }
  return true;
 }
 void settle() { if (ahead) { cu.sync(aheadS ? aheadS : s2); ahead = false; } } // before the inputs change
 void startAhead(int ka, int kb, uint64_t aid, uint64_t bid, float t) {
  Api& a = v->api;
  if (t > 0.97f || t <= 0.f) return;
  if (reuse && !mix) { // the same effect and stream, only the rest of the steps
   if (ahead || !(re.ready && re.a == aid && re.b == bid)) return;
   if (runOne(t, aid, bid) || a.imgTransfer(&v->dst, &lin2, 1.f, v->stream, &v->tmp)) { cu.sync(v->stream); re.ready = false; return; }
   ahead = true; aheadS = v->stream; aheadA = aid; aheadB = bid; aheadT = t; aheadKa = ka; aheadKb = kb; return;
  }
  if (!fx2) return;
  if (mix && !middle(t)) return; // the side pictures: on the first effect when asked
  if (ahead) return;               // already one on the way (mix: the middle one, started before the side one)
  if (a.setImage(fx2, "SrcImage0", &v->src[ka]) || a.setImage(fx2, "SrcImage1", &v->src[kb]) || a.setU32(fx2, "ShotChange", 0) ||
      a.setF32(fx2, "Timestep", t) || a.run(fx2, 0) || a.imgTransfer(&dst2, &lin2, 1.f, s2, &tmp2)) { cu.sync(s2); return; }
  ahead = true; aheadS = s2; aheadA = aid; aheadB = bid; aheadT = t; aheadKa = ka; aheadKb = kb;
 }
 ~VfgGpu() {
  if (ctx) cu.push(ctx);
  if (v && v->stream) cu.sync(v->stream);
  if (re.kept) cuFree(re.kept);
  if (s2) cu.sync(s2);
  if (fx2) v->api.destroy(fx2);
  if (v && lin3.pixels) v->api.imgDealloc(&lin3);
  if (v) { if (dst2.pixels) v->api.imgDealloc(&dst2); if (tmp2.pixels) v->api.imgDealloc(&tmp2); if (lin2.pixels) v->api.imgDealloc(&lin2); }
  if (s2 && v && v->api.streamDestroy) v->api.streamDestroy(s2);
  for (int i = 0; i < 5; i++) { if (lin[i].pixels && v) v->api.imgDealloc(&lin[i]); if (mip[i]) cu.mipDestroy(mip[i]); if (mem[i]) cu.destroyMem(mem[i]); }
  delete v;
  if (ctx) { CUcontext c; cu.pop(&c); }
 }
 bool copyArr(CUarray a, NvCVImage& l, bool toArray, CUstream s = nullptr) {
  CuMemcpy2D c{}; c.WidthInBytes = (size_t)w * 4; c.Height = h;
  if (toArray) { c.srcMemoryType = 2; c.srcDevice = (CUdeviceptr)l.pixels; c.srcPitch = l.pitch; c.dstMemoryType = 3; c.dstArray = a; }
  else { c.srcMemoryType = 3; c.srcArray = a; c.dstMemoryType = 2; c.dstDevice = (CUdeviceptr)l.pixels; c.dstPitch = l.pitch; }
  return cu.copy2D(&c, s ? s : v->stream) == 0;
 }
};
} // namespace

extern "C" __declspec(dllexport) const char* pk_vfg_gpu_error() { return g_vfgGpuError.c_str(); }
extern "C" __declspec(dllexport) void* pk_vfg_gpu_ctx_create(int w, int h, uint8_t* luidOut) {
 std::string err; SeqEngine* e = pk_create_vfg_impl(err); if (!e) { g_vfgGpuError = err; return nullptr; }
 std::unique_ptr<VfgGpu> g(new VfgGpu); g->v = static_cast<Vfg*>(e); g->w = w; g->h = h;
 if (!g->cu.load() || g->cu.init(0)) { g_vfgGpuError = "nvcuda.dll / cuInit failed"; return nullptr; }
 CUdevice dev = 0; unsigned mask = 0; char luid[8]{};
 if (g->cu.deviceGet(&dev, 0) || g->cu.getLuid(luid, &mask, dev) || g->cu.primaryRetain(&g->ctx, dev)) { g_vfgGpuError = "CUDA device 0 unavailable"; return nullptr; }
 if (luidOut) memcpy(luidOut, luid, 8);
 g->cu.push(g->ctx);
 { wchar_t e[4]; if (GetEnvironmentVariableW(L"PK_VFG_SIDE", e, 4) == 1 && e[0] >= L'0' && e[0] <= L'2' && (unsigned)(e[0] - L'0') != g->v->mode) { g->mix = true; g->hiMode = g->v->mode; g->v->mode = e[0] - L'0'; }
   g->half = GetEnvironmentVariableW(L"PK_VFG_HALF", e, 4) == 1 && e[0] == L'1';
   g->first = g->half && GetEnvironmentVariableW(L"PK_VFG_FIRST", e, 4) == 1 && e[0] == L'1'; }
 bool ok = g->v->setup(w, h);
 for (int i = 0; ok && i < 5; i++) ok = g->v->api.imgAlloc(&g->lin[i], w, h, NVCV_BGRA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 256) == 0;
 if (ok && !g->mix && g->reuse_ok()) { ok = g->v->api.imgAlloc(&g->lin2, w, h, NVCV_BGRA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 256) == 0; }
 else if (ok && !g->setup2()) { vfgLog("pk_vfg_gpu_ctx_create: no second effect (one picture at a time)"); if (g->mix) { g->mix = false; g->v->mode = g->hiMode; ok = g->v->setup(w, h); } }
 if (ok && g->mix && g->half && g->v->api.imgAlloc(&g->lin3, w, h, NVCV_BGRA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 256)) g->lin3.pixels = nullptr;
 if (g->mix) vfgLog("pk_vfg_gpu_ctx_create: two models, middle " + std::to_string(g->hiMode) + " / side " + std::to_string(g->v->mode));
 CUcontext c; g->cu.pop(&c);
 if (!ok) { g_vfgGpuError = "VFG setup / staging alloc failed"; return nullptr; }
 vfgLog("pk_vfg_gpu_ctx_create " + std::to_string(w) + "x" + std::to_string(h) + " mode=" + std::to_string(g->v->mode));
 return g.release();
}
extern "C" __declspec(dllexport) int pk_vfg_gpu_ctx_import(void* p, HANDLE nt) {
 VfgGpu* g = static_cast<VfgGpu*>(p); if (!g || g->n >= 5) return -1; int i = g->n;
 g->cu.push(g->ctx); int rc = -1;
 unsigned long long base = ((unsigned long long)g->w * g->h * 4 + 0xFFFF) & ~0xFFFFull;
 for (int k = 0; k < 4 && rc; k++) {  // the driver wants the allocation size; tiled textures can be larger than w*h*4
  CuExtMemDesc d{}; d.type = 6 /* D3D11_RESOURCE (NT handle) */; d.handle.win32.handle = nt; d.size = base + base * k / 2; d.flags = 1 /* DEDICATED */;
  if (g->mip[i]) { g->cu.mipDestroy(g->mip[i]); g->mip[i] = nullptr; }
  if (g->mem[i]) { g->cu.destroyMem(g->mem[i]); g->mem[i] = nullptr; }
  CUresult r1 = g->cu.importMem(&g->mem[i], &d); if (r1) { g_vfgGpuError = "cuImportExternalMemory " + std::to_string(r1); continue; }
  CuExtMipDesc md{}; md.arrayDesc.Width = g->w; md.arrayDesc.Height = g->h; md.arrayDesc.Depth = 0; md.arrayDesc.Format = 0x01; md.arrayDesc.NumChannels = 4; md.arrayDesc.Flags = 0x20 /* COLOR_ATTACHMENT */; md.numLevels = 1;
  CUresult r2 = g->cu.mapMip(&g->mip[i], g->mem[i], &md); if (r2) { g_vfgGpuError = "cuExternalMemoryGetMappedMipmappedArray " + std::to_string(r2); continue; }
  if (g->cu.mipLevel(&g->arr[i], g->mip[i], 0)) { g_vfgGpuError = "cuMipmappedArrayGetLevel"; continue; }
  rc = 0; vfgLog("pk_vfg_gpu_ctx_import slot " + std::to_string(i) + " size=" + std::to_string(d.size));
 }
 CUcontext c; g->cu.pop(&c);
 if (rc) { vfgLog("pk_vfg_gpu_ctx_import failed: " + g_vfgGpuError); return -1; }
 return g->n++;
}
// a/b input slots (0-2) with ids, out slot (3-4), t in (0,1). ms[0] copy-in, ms[1] VFG, ms[2] copy-out.
extern "C" __declspec(dllexport) int pk_vfg_gpu_ctx_generate(void* p, int a, uint64_t aid, int b, uint64_t bid, int out, float t, double* ms) {
 VfgGpu* g = static_cast<VfgGpu*>(p); if (!g || a < 0 || b < 0 || out < 3 || a >= g->n || b >= g->n || out >= g->n) return -1;
 Vfg* v = g->v; auto now = [] { return std::chrono::steady_clock::now(); };
 auto d = [](std::chrono::steady_clock::time_point x, std::chrono::steady_clock::time_point y) { return std::chrono::duration<double, std::milli>(y - x).count(); };
 g->cu.push(g->ctx); int rc = 0; auto t0 = now();
 g->wait2 = false; // never said: this call makes its picture itself
 // the picture made ahead (1.0.4): the same pair and (nearly) the same moment
 if (g->ahead && aid && aid == g->aheadA && bid == g->aheadB && std::fabs(t - g->aheadT) < 0.015f) {
  g->ahead = false;
  CUstream as = g->aheadS ? g->aheadS : g->s2;
  if (!g->copyArr(g->arr[out], g->lin2, true, as) || g->cu.sync(as)) rc = -6;
  auto t1 = now();
  float step = t - g->lastT;
  g->lastA = aid; g->lastB = bid; g->lastT = t;
  if (!rc && g->half && VfgGpu::middle(t)) { g->midA = aid; g->midB = bid; g->midT = t; } // FIRST: the middle one came ahead, dst2 keeps it for 3/4
  if (!rc) g->startAhead(g->aheadKa, g->aheadKb, aid, bid, t + step);
  CUcontext c; g->cu.pop(&c);
  if (ms) { ms[0] = 0; ms[1] = d(t0, t1); ms[2] = 0; }
  if (rc) g_vfgGpuError = "vfg gpu generate rc=" + std::to_string(rc);
  return rc;
 }
 if (g->pend3 && aid && aid == g->p3A && bid == g->p3B && std::fabs(t - g->p3T) < 0.015f) { // 3/4 made ahead (half)
  g->pend3 = false;
  if (!g->copyArr(g->arr[out], g->lin3, true) || g->cu.sync(v->stream)) rc = -6;
  auto t1 = now();
  CUcontext c; g->cu.pop(&c);
  if (ms) { ms[0] = 0; ms[1] = d(t0, t1); ms[2] = 0; }
  if (rc) g_vfgGpuError = "vfg gpu generate rc=" + std::to_string(rc);
  return rc;
 }
 g->settle();
 bool launch3 = false;
 auto slotFor = [&](int s, uint64_t id, int avoid) -> int {
  for (int k = 0; k < 2; k++) if (g->idOf[k] == id && g->slotOf[k] == s) return k;
  int k = avoid >= 0 ? 1 - avoid : (g->idOf[0] == bid ? 1 : 0);
  if (!g->copyArr(g->arr[s], g->lin[s], false)) return -1;
  if (v->api.imgTransfer(&g->lin[s], &v->src[k], 1.f, v->stream, &v->tmp)) return -1;
  g->idOf[k] = id; g->slotOf[k] = s; return k;
 };
 int ka = slotFor(a, aid, -1), kb = ka < 0 ? -1 : slotFor(b, bid, ka);
 auto t1 = now();
 if (ka < 0 || kb < 0 || ka == kb) rc = -2;
 else if (g->mix && g->fx2 && VfgGpu::middle(t)) { // (tried 12-10: half, 3x, 1/3 and 2/3 both from a high 1/2 -- no doubled head,
  // but 4K 30 fps 80-88 of 90 shown, 33-64 skipped: 1/3 is due before high + medium are done) // the middle picture on the chosen model (second effect, its own stream)
  auto& a = v->api;
  if (g->cu.sync(v->stream) || a.setImage(g->fx2, "SrcImage0", &v->src[ka]) || a.setImage(g->fx2, "SrcImage1", &v->src[kb]) || a.setU32(g->fx2, "ShotChange", 0) ||
      a.setF32(g->fx2, "Timestep", t) || a.run(g->fx2, 0)) rc = -3;
  auto tm = now();
  if (!rc && (a.imgTransfer(&g->dst2, &g->lin[out], 1.f, g->s2, &g->tmp2) || !g->copyArr(g->arr[out], g->lin[out], true, g->s2))) rc = -4;
  if (g->cu.sync(g->s2) && !rc) rc = -5;
  auto te = now();
  if (!rc && aid && bid) { g->lastA = aid; g->lastB = bid; g->lastT = t; if (g->half) { g->midA = aid; g->midB = bid; g->midT = t; } }
  CUcontext c; g->cu.pop(&c);
  if (ms) { ms[0] = d(t0, t1); ms[1] = d(t1, tm); ms[2] = d(tm, te); }
  if (rc) g_vfgGpuError = "vfg gpu generate rc=" + std::to_string(rc);
  return rc;
 }
 else if (g->mix && g->half && g->fx2 && aid && bid && !(g->first && t < 0.5f && !(g->midA == aid && g->midB == bid))) { // side picture from the middle one (see half)
  auto& a = v->api; bool haveM = g->midA == aid && g->midB == bid;
  if (!haveM && t < 0.5f) {
   if (g->cu.sync(v->stream) || a.setImage(g->fx2, "SrcImage0", &v->src[ka]) || a.setImage(g->fx2, "SrcImage1", &v->src[kb]) || a.setU32(g->fx2, "ShotChange", 0) ||
       a.setF32(g->fx2, "Timestep", 0.5f) || a.run(g->fx2, 0) || a.imgTransfer(&g->dst2, &g->lin2, 1.f, g->s2, &g->tmp2) || g->cu.sync(g->s2)) rc = -3;
   else { g->midA = aid; g->midB = bid; g->midT = 0.5f; haveM = true; g->ahead = true; g->aheadS = g->s2; g->aheadA = aid; g->aheadB = bid; g->aheadT = 0.5f; g->aheadKa = ka; g->aheadKb = kb; }
  }
  if (!rc) {
   const float m = g->midT; const bool left = t < m; const float tt = haveM ? (left ? t / m : (t - m) / (1.f - m)) : t;
   NvCVImage* s0 = haveM && !left ? &g->dst2 : &v->src[ka]; NvCVImage* s1 = haveM && left ? &g->dst2 : &v->src[kb];
   if (a.setImage(v->fx, "SrcImage0", s0) || a.setImage(v->fx, "SrcImage1", s1) || a.setU32(v->fx, "ShotChange", 0) || a.setF32(v->fx, "Timestep", tt) || a.run(v->fx, 0)) rc = -3;
   else launch3 = haveM && left && g->midT == 0.5f && g->lin3.pixels;
  }
 }
 else if (g->mix && g->fx2 && t < 0.5f && aid && bid && (g->cu.sync(v->stream), g->startAhead(ka, kb, aid, bid, 2.f * t), false)) rc = -3; // mix, 4x 1/4: the middle one starts first, beside this one
 else if (v->api.setImage(v->fx, "SrcImage0", &v->src[ka]) || v->api.setImage(v->fx, "SrcImage1", &v->src[kb]) || g->runOne(t, aid, bid)) rc = -3;
 auto t2 = now();
 if (!rc && (v->api.imgTransfer(&v->dst, &g->lin[out], 1.f, v->stream, &v->tmp) || !g->copyArr(g->arr[out], g->lin[out], true))) rc = -4;
 if (g->cu.sync(v->stream) && !rc) rc = -5;
 auto t3 = now();
 if (!rc && aid && bid) { // start the next picture of this pair: the same step again (the first of a pair: t, as 1/3 -> 2/3, 1/4 -> 2/4;
  // about 1/2 is 2x, nothing after it)
  bool same = aid == g->lastA && bid == g->lastB && t > g->lastT;
  float step = same ? t - g->lastT : t <= 0.42f ? t : 1.f;
  g->lastA = aid; g->lastB = bid; g->lastT = t;
  if (g->defer && !g->mix && !same) { g->wait2 = true; g->w2A = aid; g->w2B = bid; g->w2T = t + step; g->w2Ka = ka; g->w2Kb = kb; }
  else g->startAhead(ka, kb, aid, bid, t + step);
 }
 if (!rc && launch3) { // half: the mirror picture (1 - t) from the middle one and B, left running on this stream
  auto& a = v->api; const float tm = 1.f - t;
  if (!(a.setImage(v->fx, "SrcImage0", &g->dst2) || a.setImage(v->fx, "SrcImage1", &v->src[kb]) || a.setU32(v->fx, "ShotChange", 0) ||
        a.setF32(v->fx, "Timestep", (tm - 0.5f) / 0.5f) || a.run(v->fx, 0) || a.imgTransfer(&v->dst, &g->lin3, 1.f, v->stream, &v->tmp))) { g->pend3 = true; g->p3A = aid; g->p3B = bid; g->p3T = tm; }
 }
 CUcontext c; g->cu.pop(&c);
 if (ms) { ms[0] = d(t0, t1); ms[1] = d(t1, t2); ms[2] = d(t2, t3); }
 if (rc) g_vfgGpuError = "vfg gpu generate rc=" + std::to_string(rc);
 return rc;
}
// The first picture of a pair is finished: now the next one (nothing when there is none to make). The thread that calls generate.
extern "C" __declspec(dllexport) void pk_vfg_gpu_ctx_defer(void* p, int on) { if (p) static_cast<VfgGpu*>(p)->defer = on != 0; }
extern "C" __declspec(dllexport) void pk_vfg_gpu_ctx_go(void* p) {
 VfgGpu* g = static_cast<VfgGpu*>(p); if (!g || !g->wait2) return;
 g->wait2 = false;
 g->cu.push(g->ctx); g->startAhead(g->w2Ka, g->w2Kb, g->w2A, g->w2B, g->w2T);
 CUcontext c; g->cu.pop(&c);
}
extern "C" __declspec(dllexport) void pk_vfg_gpu_ctx_destroy(void* p) { delete static_cast<VfgGpu*>(p); }
