// SPDX-License-Identifier: GPL-3.0-only
// NVIDIA DLSS Frame Generation on RTX 30 (SM 8.6 / 8.7), with NVIDIA's own signed DLSS-G runtime (engines\dlssg, unchanged on disk).
// Every kernel of the runtime comes as SM 8.9 PTX (some also as SM 12.0 PTX and an SM 8.9 cubin). Retargeted to SM 8.6 alone, all of
// them build for SM 8.6 (checked with the driver's own compiler for 310.9.16: 71 of 71). So nothing of ours replaces NVIDIA's kernels:
// the runtime hands each kernel container to NvAPI_D3D12_CreateCuModule, and that gets a container with just the SM 8.9 PTX, set to
// ".target sm_86", which the driver builds for the card (and keeps in its cache).
// The runtime finds nvapi_QueryInterface with its own GetProcAddress import: that import is answered here, and for CreateCuModule it
// gets ours. In its code, the card generation the runtime reports as the least it needs (Ada, 0x190, in four exports) and the one it
// needs for several pictures per original (Blackwell, 0x1B0) are lowered to RTX 30's (0x170), and the check that leaves out cards
// older than RTX 40 is passed. The runtime is loaded here first, from the folder NGX loads it from, so NGX gets this module as it is.
// PKAPP_AMPERE=1 (tests on other cards): the kernels are given as SM 8.6 PTX there too (the code is left as it is).
#include "engine.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <psapi.h>

namespace
{
typedef int(__stdcall *GetAttribute)(int *value, int attribute, int device);
typedef int(__stdcall *LoadData)(void **module, const void *image);
typedef int(__stdcall *LoadDataEx)(void **module, const void *image, unsigned n, void *options, void **values);
typedef int(__stdcall *LoadFatBinary)(void **module, const void *fat);
typedef int(__stdcall *LibraryLoadData)(void **library, const void *code, void *jit_options, void **jit_values, unsigned jit_n, void *lib_options, void **lib_values, unsigned lib_n);
typedef int(__stdcall *GetProc)(const char *symbol, void **fn, int version, unsigned long long flags, void *status);
typedef FARPROC(WINAPI *GetProcAddressFn)(HMODULE, LPCSTR);
typedef void *(__stdcall *QueryInterface)(unsigned id);
typedef int(__stdcall *CreateCuModule)(void *device, const void *blob, unsigned size, void *module);
const unsigned CREATE_CU_MODULE = 0xAD1A677D; // NvAPI_D3D12_CreateCuModule

const int CC_MAJOR = 75, CC_MINOR = 76;
GetAttribute real_attribute;
LoadData real_load;
LoadDataEx real_load_ex;
LoadFatBinary real_load_fat;
LibraryLoadData real_library;
GetProc real_getproc, real_getproc2;
GetProcAddressFn real_gpa;
QueryInterface real_query;
CreateCuModule real_create;
HMODULE cuda;
bool ampere, forced;
int state; // 0 not tried, 1 not needed, 2 ready, -1 failed
std::atomic<int> retargeted, kept, answered;
std::mutex names_lock;
std::string names; // the CUDA functions the runtime asked for (the log)

// ---- kernel containers ----
const uint32_t FATBIN = 0xBA55ED50, WRAPPER = 0x466243B1;

template <class T> T read(const uint8_t *p)
{
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}

// LZ4 block format (literal / match sequences), as fat binaries compress their payloads.
bool lz4(const uint8_t *s, size_t n, std::string &out, size_t size)
{
    out.clear();
    out.reserve(size);
    size_t i = 0;
    while (i < n)
    {
        const uint8_t token = s[i++];
        size_t lit = token >> 4;
        if (lit == 15)
            for (uint8_t e = 255; e == 255 && i < n; lit += e) e = s[i++];
        if (lit > n - i) return false;
        out.append(reinterpret_cast<const char *>(s + i), lit);
        i += lit;
        if (i >= n) break;
        if (i + 2 > n) return false;
        const size_t back = s[i] | (s[i + 1] << 8);
        i += 2;
        size_t len = token & 15;
        if (len == 15)
            for (uint8_t e = 255; e == 255 && i < n; len += e) e = s[i++];
        len += 4;
        if (!back || back > out.size() || out.size() + len > size) return false;
        const size_t from = out.size() - back;
        for (size_t k = 0; k < len; k++) out.push_back(out[from + k]);
    }
    return out.size() == size;
}

// The SM 8.9 PTX of a fat binary, as text with its target set to SM 8.6. Empty when there is none.
std::string sm86_ptx(const uint8_t *fat, const uint8_t **entry = nullptr)
{
    if (read<uint32_t>(fat) != FATBIN || read<uint16_t>(fat + 6) != 16) return {};
    const uint64_t total = read<uint64_t>(fat + 8);
    if (!total || total > (64u << 20)) return {};
    for (uint64_t at = 16; at + 64 <= 16 + total;)
    {
        const uint8_t *e = fat + at;
        const uint16_t kind = read<uint16_t>(e);
        const uint32_t head = read<uint32_t>(e + 4);
        const uint64_t size = read<uint64_t>(e + 8);
        if (head < 64 || !size || at + head + size > 16 + total) break;
        if (kind == 1 && read<uint32_t>(e + 28) == 89)
        {
            const uint32_t packed = read<uint32_t>(e + 16);
            const uint64_t plain = read<uint64_t>(e + 56);
            std::string ptx;
            if (packed && plain && plain < (32u << 20))
            {
                if (!lz4(e + head, packed, ptx, (size_t)plain)) return {};
            }
            else ptx.assign(reinterpret_cast<const char *>(e + head), (size_t)size);
            ptx.resize(strnlen(ptx.c_str(), ptx.size()));
            const size_t t = ptx.find(".target sm_89");
            if (t == std::string::npos) return {};
            ptx.replace(t, 13, ".target sm_86");
            if (entry) *entry = e;
            return ptx;
        }
        at += head + size;
    }
    return {};
}

// What CUDA gets instead of a container: kept for the run (the runtime may load the same container again).
const void *instead(const void *image)
{
    if (!image || (!ampere && !forced)) return image;
    const uint8_t *p = static_cast<const uint8_t *>(image);
    if (read<uint32_t>(p) == WRAPPER) p = read<const uint8_t *>(p + 8);
    if (!p || read<uint32_t>(p) != FATBIN) return image;
    static std::mutex lock;
    static std::unordered_map<const void *, std::string> done;
    std::lock_guard<std::mutex> g(lock);
    auto it = done.find(p);
    if (it == done.end()) it = done.emplace(p, sm86_ptx(p)).first;
    if (it->second.empty())
    {
        kept++;
        return image;
    }
    retargeted++;
    return it->second.c_str();
}

void note(const char *name)
{
    std::lock_guard<std::mutex> g(names_lock);
    if (names.empty()) names = " ";
    if (names.size() < 1500 && names.find(std::string(" ") + name + " ") == std::string::npos) names += std::string(name) + " ";
}

template <class T> void put(uint8_t *p, T v) { memcpy(p, &v, sizeof v); }

// The container for NvAPI: the same header, one entry with that PTX, uncompressed and marked SM 8.6. Empty when there is none.
std::string sm86_container(const uint8_t *fat)
{
    const uint8_t *e = nullptr;
    std::string ptx = sm86_ptx(fat, &e);
    if (ptx.empty() || !e) return {};
    const uint32_t head = read<uint32_t>(e + 4);
    ptx.push_back('\0');
    ptx.resize((ptx.size() + 15) & ~size_t(15), '\0');
    std::string out(16 + head, '\0');
    memcpy(&out[0], fat, 16);
    memcpy(&out[16], e, head);
    auto *h = reinterpret_cast<uint8_t *>(&out[16]);
    put<uint64_t>(h + 8, ptx.size());
    put<uint32_t>(h + 16, 0); // no compressed size
    put<uint32_t>(h + 28, 86);
    put<uint64_t>(h + 40, read<uint64_t>(h + 40) & ~uint64_t(0x2000)); // not compressed
    put<uint64_t>(h + 56, 0);
    out += ptx;
    put<uint64_t>(reinterpret_cast<uint8_t *>(&out[8]), out.size() - 16);
    return out;
}

int __stdcall our_create(void *device, const void *blob, unsigned size, void *module)
{
    const uint8_t *p = static_cast<const uint8_t *>(blob);
    if (p && size >= 16 && read<uint32_t>(p) == WRAPPER) p = read<const uint8_t *>(p + 8);
    if (!p || read<uint32_t>(p) != FATBIN) return real_create(device, blob, size, module);
    static std::mutex lock;
    static std::unordered_map<const void *, std::string> done; // kept for the run: the driver may still read them
    const std::string *use;
    {
        std::lock_guard<std::mutex> g(lock);
        auto it = done.find(p);
        if (it == done.end()) it = done.emplace(p, sm86_container(p)).first;
        use = &it->second;
    }
    if (use->empty())
    {
        kept++;
        return real_create(device, blob, size, module);
    }
    const int count = ++retargeted;
    if (count == 1 || count % 10 == 0) logf("dlssg-ampere: %d kernel containers given as SM 8.6 PTX so far", count);
    const int r = real_create(device, use->data(), (unsigned)use->size(), module);
    if (r) logf("dlssg-ampere: CreateCuModule %d for a retargeted container (%u bytes)", r, (unsigned)use->size());
    return r;
}
void *__stdcall our_query(unsigned id)
{
    void *f = real_query(id);
    if (!f || id != CREATE_CU_MODULE) return f;
    note("NvAPI_D3D12_CreateCuModule");
    real_create = reinterpret_cast<CreateCuModule>(f);
    return reinterpret_cast<void *>(our_create);
}

int __stdcall our_attribute(int *value, int attribute, int device)
{
    const int r = real_attribute(value, attribute, device);
    if (!r && ampere && value && attribute == CC_MINOR && (*value == 6 || *value == 7))
    {
        *value = 9;
        answered++;
    }
    return r;
}
int __stdcall our_load(void **m, const void *image) { return real_load(m, instead(image)); }
int __stdcall our_load_ex(void **m, const void *image, unsigned n, void *o, void **v) { return real_load_ex(m, instead(image), n, o, v); }
int __stdcall our_load_fat(void **m, const void *fat)
{
    const void *p = instead(fat);
    return p == fat ? real_load_fat(m, fat) : real_load(m, p); // PTX text is not a fat binary
}
int __stdcall our_library(void **l, const void *code, void *jo, void **jv, unsigned jn, void *lo, void **lv, unsigned ln) { return real_library(l, instead(code), jo, jv, jn, lo, lv, ln); }


// The function the runtime asked for, or ours in its place (real_* set from what CUDA gave).
void *ours_for(const char *name, void *real)
{
    if (!real || !name) return real;
    note(name);
    if (!strcmp(name, "cuDeviceGetAttribute")) { real_attribute = reinterpret_cast<GetAttribute>(real); return reinterpret_cast<void *>(our_attribute); }
    if (!strcmp(name, "cuModuleLoadData")) { real_load = reinterpret_cast<LoadData>(real); return reinterpret_cast<void *>(our_load); }
    if (!strcmp(name, "cuModuleLoadDataEx")) { real_load_ex = reinterpret_cast<LoadDataEx>(real); return reinterpret_cast<void *>(our_load_ex); }
    if (!strcmp(name, "cuModuleLoadFatBinary")) { real_load_fat = reinterpret_cast<LoadFatBinary>(real); if (!real_load) real_load = reinterpret_cast<LoadData>(reinterpret_cast<void *>(GetProcAddress(cuda, "cuModuleLoadData"))); return reinterpret_cast<void *>(our_load_fat); }
    if (!strcmp(name, "cuLibraryLoadData")) { real_library = reinterpret_cast<LibraryLoadData>(real); return reinterpret_cast<void *>(our_library); }
    return real;
}

int __stdcall our_getproc(const char *symbol, void **fn, int version, unsigned long long flags, void *status)
{
    const int r = real_getproc(symbol, fn, version, flags, status);
    if (!r && fn) *fn = ours_for(symbol, *fn);
    return r;
}
int __stdcall our_getproc2(const char *symbol, void **fn, int version, unsigned long long flags, void *status)
{
    const int r = real_getproc2(symbol, fn, version, flags, status);
    if (!r && fn) *fn = ours_for(symbol, *fn);
    return r;
}

std::atomic<int> gpa_calls;
std::string gpa_names; // what else the runtime asked for (test log)
FARPROC WINAPI our_gpa(HMODULE m, LPCSTR name)
{
    FARPROC f = real_gpa(m, name);
    gpa_calls++;
    if (f && !IS_INTRESOURCE(name) && !strcmp(name, "nvapi_QueryInterface"))
    {
        real_query = reinterpret_cast<QueryInterface>(reinterpret_cast<void *>(f));
        return reinterpret_cast<FARPROC>(reinterpret_cast<void *>(our_query));
    }
    if (!IS_INTRESOURCE(name) && m != cuda)
    {
        std::lock_guard<std::mutex> g(names_lock);
        if (gpa_names.size() < 600) gpa_names += std::string(" ") + name;
    }
    if (!f || !cuda || m != cuda || IS_INTRESOURCE(name)) return f;
    if (!strcmp(name, "cuGetProcAddress")) { note(name); real_getproc = reinterpret_cast<GetProc>(reinterpret_cast<void *>(f)); return reinterpret_cast<FARPROC>(reinterpret_cast<void *>(our_getproc)); }
    if (!strcmp(name, "cuGetProcAddress_v2")) { note(name); real_getproc2 = reinterpret_cast<GetProc>(reinterpret_cast<void *>(f)); return reinterpret_cast<FARPROC>(reinterpret_cast<void *>(our_getproc2)); }
    return reinterpret_cast<FARPROC>(ours_for(name, reinterpret_cast<void *>(f)));
}

// ---- the runtime's code ----
struct Section
{
    uint8_t *start;
    size_t size;
};
Section code_of(HMODULE m)
{
    auto *base = reinterpret_cast<uint8_t *>(m);
    auto *nt = reinterpret_cast<IMAGE_NT_HEADERS64 *>(base + reinterpret_cast<IMAGE_DOS_HEADER *>(base)->e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++, s++)
        if (s->Characteristics & IMAGE_SCN_MEM_EXECUTE) return {base + s->VirtualAddress, s->Misc.VirtualSize};
    return {nullptr, 0};
}

bool write(uint8_t *at, const void *bytes, size_t n)
{
    DWORD was;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &was)) return false;
    memcpy(at, bytes, n);
    VirtualProtect(at, n, was, &was);
    FlushInstructionCache(GetCurrentProcess(), at, n);
    return true;
}

// "cmp eax, 0x1B0" (3D imm32) and "cmp r32, 0x1B0" (81 F8+r imm32): the generation (0x1B0 = RTX 50) several pictures need.
int lower_generation(Section c)
{
    int n = 0;
    for (size_t o = 0; c.start && o + 7 <= c.size; o++)
    {
        uint8_t *p = c.start + o;
        uint8_t *imm = p[0] == 0x3D ? p + 1 : p[0] == 0x81 && p[1] >= 0xF8 ? p + 2 : nullptr;
        if (imm && read<uint32_t>(imm) == 0x1B0)
        {
            const uint32_t ampere_gen = 0x170;
            n += write(imm, &ampere_gen, 4);
        }
    }
    return n;
}

// "test dl, dl / jz +0x103 / mov esi, 5": the branch taken for cards older than RTX 40. Found once, or not changed.
int pass_device_check(Section c)
{
    static const uint8_t look[] = {0x84, 0xD2, 0x0F, 0x84, 0x03, 0x01, 0x00, 0x00, 0xBE, 0x05, 0x00, 0x00, 0x00};
    uint8_t *found = nullptr;
    int count = 0;
    for (size_t o = 0; c.start && o + sizeof look <= c.size; o++)
        if (!memcmp(c.start + o, look, sizeof look)) found = c.start + o, count++;
    if (count != 1) return 0;
    static const uint8_t none[6] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
    return write(found + 2, none, sizeof none) ? 1 : 0;
}

// The four exports that report the least card generation the runtime works on (Ada, 0x190): one immediate each, lowered to 0x170.
int lower_architecture(HMODULE m)
{
    static const char *const names[] = {"NVSDK_NGX_GetGPUArchitecture", "NVSDK_NGX_D3D11_GetFeatureRequirements", "NVSDK_NGX_D3D12_GetFeatureRequirements", "NVSDK_NGX_VULKAN_GetFeatureRequirements"};
    int n = 0;
    for (const char *name : names)
    {
        auto *f = reinterpret_cast<uint8_t *>(reinterpret_cast<void *>(GetProcAddress(m, name)));
        uint8_t *at = nullptr;
        int count = 0;
        for (int o = 0; f && o + 4 <= 320; o++)
            if (read<uint32_t>(f + o) == 0x190) at = f + o, count++;
        const uint32_t ampere_arch = 0x170;
        if (count == 1) n += write(at, &ampere_arch, 4);
    }
    return n;
}

int replace_import(HMODULE m, const char *dll, const char *name, void *ours, void **real)
{
    auto *base = reinterpret_cast<uint8_t *>(m);
    auto *nt = reinterpret_cast<IMAGE_NT_HEADERS64 *>(base + reinterpret_cast<IMAGE_DOS_HEADER *>(base)->e_lfanew);
    const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    int n = 0;
    for (auto *d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress); dir.VirtualAddress && d->Name; d++)
    {
        if (_stricmp(reinterpret_cast<const char *>(base + d->Name), dll) || !d->OriginalFirstThunk) continue;
        auto *by = reinterpret_cast<IMAGE_THUNK_DATA64 *>(base + d->OriginalFirstThunk);
        auto *slot = reinterpret_cast<IMAGE_THUNK_DATA64 *>(base + d->FirstThunk);
        for (; by->u1.AddressOfData; by++, slot++)
        {
            if (IMAGE_SNAP_BY_ORDINAL64(by->u1.Ordinal) || strcmp(reinterpret_cast<IMAGE_IMPORT_BY_NAME *>(base + by->u1.AddressOfData)->Name, name)) continue;
            DWORD was;
            if (!VirtualProtect(&slot->u1.Function, 8, PAGE_READWRITE, &was)) continue;
            *real = reinterpret_cast<void *>(slot->u1.Function);
            slot->u1.Function = reinterpret_cast<ULONGLONG>(ours);
            VirtualProtect(&slot->u1.Function, 8, was, &was);
            n++;
        }
    }
    return n;
}

bool sm86_card()
{
    static const bool yes = [] {
        HMODULE c = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        typedef int(__stdcall * Init)(unsigned);
        typedef int(__stdcall * Get)(int *, int);
        auto init = c ? reinterpret_cast<Init>(reinterpret_cast<void *>(GetProcAddress(c, "cuInit"))) : nullptr;
        auto get = c ? reinterpret_cast<Get>(reinterpret_cast<void *>(GetProcAddress(c, "cuDeviceGet"))) : nullptr;
        auto attr = c ? reinterpret_cast<GetAttribute>(reinterpret_cast<void *>(GetProcAddress(c, "cuDeviceGetAttribute"))) : nullptr;
        int d = 0, major = 0, minor = 0;
        return init && get && attr && !init(0) && !get(&d, 0) && !attr(&major, CC_MAJOR, d) && !attr(&minor, CC_MINOR, d) && major == 8 && minor >= 6 && minor < 9;
    }();
    return yes;
}
} // namespace

bool dlssg_ampere_gpu() { return sm86_card(); }

void dlssg_ampere_prepare(const std::wstring &dir)
{
    if (state) return;
    wchar_t e[4];
    forced = GetEnvironmentVariableW(L"PKAPP_AMPERE", e, 4) && e[0] == L'1';
    ampere = sm86_card();
    if (!ampere && !forced)
    {
        state = 1;
        return;
    }
    cuda = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE m = LoadLibraryExW((dir + L"\\nvngx_dlssg.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m || !cuda)
    {
        state = -1;
        logf("dlssg-ampere: not used: %s", m ? "no CUDA" : "no DLSS-G runtime");
        return;
    }
    void *was = nullptr;
    const int hooked = replace_import(m, "KERNEL32.dll", "GetProcAddress", reinterpret_cast<void *>(our_gpa), &was);
    real_gpa = reinterpret_cast<GetProcAddressFn>(was);
    const Section c = code_of(m);
    const int archs = ampere ? lower_architecture(m) : 0, gens = ampere ? lower_generation(c) : 0, checks = ampere ? pass_device_check(c) : 0;
    state = hooked ? 2 : -1;
    logf("dlssg-ampere: %s, GetProcAddress %s, architecture %d of 4, generation %d of 2, device check %d of 1", ampere ? "RTX 30" : "test on this card (PKAPP_AMPERE=1)", hooked ? "answered" : "NOT FOUND", archs, gens, checks);
}

void dlssg_ampere_report()
{
    if (state != 2) return;
    std::string n;
    {
        std::lock_guard<std::mutex> g(names_lock);
        n = names;
    }
    logf("dlssg-ampere: %d kernel containers as SM 8.6 PTX, %d left as they were, %d capability answers; asked for:%s", retargeted.load(), kept.load(), answered.load(), n.c_str());
    // which DLSS-G NGX took (with DLSS 5 on, NGX may load another copy: then the lines above stay at 0)
    {
        std::lock_guard<std::mutex> g(names_lock);
        logf("dlssg-ampere: %d GetProcAddress calls, others:%s", gpa_calls.load(), gpa_names.c_str());
    }
    HMODULE mods[1024];
    DWORD bytes = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &bytes)) return;
    for (DWORD i = 0; i < bytes / sizeof(HMODULE); i++)
    {
        wchar_t path[MAX_PATH];
        if (!GetModuleFileNameW(mods[i], path, MAX_PATH)) continue;
        std::wstring low(path);
        for (auto &ch : low) ch = towlower(ch);
        if (low.find(L"ngx") != std::wstring::npos || low.find(L"cuda") != std::wstring::npos || low.find(L"dlss") != std::wstring::npos || low.find(L"nvptx") != std::wstring::npos)
            logf("dlssg-ampere: module %p %s", static_cast<void *>(mods[i]), utf8(path).c_str());
    }
}
