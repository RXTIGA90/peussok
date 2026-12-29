// SPDX-License-Identifier: GPL-3.0-only
// NVIDIA VFG on RTX 30 (SM 8.6 / 8.7).
// The VFG runtime asks CUDA for the card's compute capability and turns down anything below 8.9, and its kernels come as SM 8.9
// cubins. Only the VFG module itself is answered differently, through its own import table (nothing else in the process, and the
// files on disk are never changed):
//   cuDeviceGetAttribute(compute capability minor) on an 8.6 / 8.7 card answers 9;
//   cuModuleLoadData gets a copy of the image in which the SM 8.9 cubins are marked SM 8.6 (the bytes it was given stay as they were).
// The runtime is loaded here first, the same files in the same order from the same folder as the engine (vfg_engine.cpp), so the
// engine's own LoadLibrary finds this module with its imports already in place. It stays loaded until the program ends.
// On RTX 40 / 50 and other cards nothing is done.
#include "engine.h"
#include "nr.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
typedef int(__stdcall *GetAttribute)(int *value, int attribute, int device);
typedef int(__stdcall *LoadData)(void **module, const void *image);
typedef int(__stdcall *Init)(unsigned flags);
typedef int(__stdcall *GetDevice)(int *device, int ordinal);

const int CC_MAJOR = 75, CC_MINOR = 76; // CUdevice_attribute
GetAttribute real_attribute;
LoadData real_load;
std::atomic<int> answered, relabelled, images;
int state; // 0 not tried, 1 not needed, 2 ready, -1 failed
char why[160];

bool lower_card(int device)
{
    int major = 0, minor = 0;
    return real_attribute && !real_attribute(&major, CC_MAJOR, device) && !real_attribute(&minor, CC_MINOR, device) && major == 8 && minor >= 6 && minor < 9;
}

int __stdcall our_attribute(int *value, int attribute, int device)
{
    const int r = real_attribute(value, attribute, device);
    if (!r && value && attribute == CC_MINOR && (*value == 6 || *value == 7) && lower_card(device))
    {
        *value = 9;
        answered++;
    }
    return r;
}

// A CUDA ELF: e_flags (offset 48) keeps the SM in its low byte and in bits 16-23.
bool relabel_elf(uint8_t *p, size_t size)
{
    if (size < 64 || memcmp(p, "\x7f" "ELF", 4) || p[4] != 2) return false;
    uint32_t f;
    memcpy(&f, p + 48, 4);
    if ((f & 0xff) != 89) return false;
    f = (f & ~0xffu) | 86;
    if (((f >> 16) & 0xff) == 89) f = (f & ~0xff0000u) | (86u << 16);
    memcpy(p + 48, &f, 4);
    return true;
}

// A fat binary: 16 bytes (magic, version, header size, size of what follows), then entries of
// {kind (1 PTX, 2 ELF), header size, payload size, ..., SM at 28, ..., flags at 48}, each followed by its payload.
const uint32_t FATBIN = 0xBA55ED50;
size_t fatbin_size(const uint8_t *p)
{
    uint32_t magic;
    uint16_t head;
    uint64_t rest;
    memcpy(&magic, p, 4);
    memcpy(&head, p + 6, 2);
    memcpy(&rest, p + 8, 8);
    return magic == FATBIN && head >= 16 && rest < (1ull << 31) ? head + (size_t)rest : 0;
}

int relabel_fatbin(uint8_t *p, size_t size)
{
    uint16_t head;
    memcpy(&head, p + 6, 2);
    int n = 0;
    for (size_t at = head; at + 64 <= size;)
    {
        uint16_t kind;
        uint32_t entry, sm;
        uint64_t payload, flags;
        memcpy(&kind, p + at, 2);
        memcpy(&entry, p + at + 4, 4);
        memcpy(&payload, p + at + 8, 8);
        memcpy(&sm, p + at + 28, 4);
        memcpy(&flags, p + at + 48, 8);
        if (entry < 64 || payload > size || at + entry + payload > size) break;
        if (kind == 2 && sm == 89)
        {
            sm = 86;
            memcpy(p + at + 28, &sm, 4);
            relabel_elf(p + at + entry, (size_t)payload); // a compressed payload keeps its own label: the entry's counts
            n++;
        }
        at += entry + (size_t)payload;
    }
    return n;
}

int __stdcall our_load(void **module, const void *image)
{
    const uint8_t *p = static_cast<const uint8_t *>(image);
    std::vector<uint8_t> copy;
    if (p && lower_card(0))
    {
        int n = 0;
        if (const size_t size = fatbin_size(p))
        {
            copy.assign(p, p + size);
            n = relabel_fatbin(copy.data(), size);
        }
        else if (!memcmp(p, "\x7f" "ELF", 4))
        {
            uint64_t shoff; // a lone cubin: its section headers end it
            uint16_t shentsize, shnum;
            memcpy(&shoff, p + 40, 8);
            memcpy(&shentsize, p + 58, 2);
            memcpy(&shnum, p + 60, 2);
            const size_t size = (size_t)shoff + (size_t)shentsize * shnum;
            if (shoff && size < (1u << 30))
            {
                copy.assign(p, p + size);
                n = relabel_elf(copy.data(), size) ? 1 : 0;
            }
        }
        if (n)
        {
            relabelled += n;
            images++;
            image = copy.data();
        }
    }
    return real_load(module, image); // CUDA keeps its own copy: ours may go when this returns
}

// The import table of a loaded module: the slots of the named functions of one DLL.
int replace_imports(HMODULE m, const char *dll, const char *const *names, void *const *ours, void **reals, int count)
{
    auto *base = reinterpret_cast<uint8_t *>(m);
    auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
    auto *nt = reinterpret_cast<IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return 0;
    const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return 0;
    int done = 0;
    for (auto *d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress); d->Name; d++)
    {
        if (_stricmp(reinterpret_cast<const char *>(base + d->Name), dll) || !d->OriginalFirstThunk) continue;
        auto *name = reinterpret_cast<IMAGE_THUNK_DATA64 *>(base + d->OriginalFirstThunk);
        auto *slot = reinterpret_cast<IMAGE_THUNK_DATA64 *>(base + d->FirstThunk);
        for (; name->u1.AddressOfData; name++, slot++)
        {
            if (IMAGE_SNAP_BY_ORDINAL64(name->u1.Ordinal)) continue;
            const char *fn = reinterpret_cast<IMAGE_IMPORT_BY_NAME *>(base + name->u1.AddressOfData)->Name;
            for (int i = 0; i < count; i++)
            {
                if (strcmp(fn, names[i])) continue;
                DWORD was;
                if (!VirtualProtect(&slot->u1.Function, sizeof slot->u1.Function, PAGE_READWRITE, &was)) continue;
                reals[i] = reinterpret_cast<void *>(slot->u1.Function);
                slot->u1.Function = reinterpret_cast<ULONGLONG>(ours[i]);
                VirtualProtect(&slot->u1.Function, sizeof slot->u1.Function, was, &was);
                done++;
            }
        }
    }
    return done;
}

bool exists(const std::wstring &p)
{
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// Where the engine finds the runtime (engine-src/engine/vfg_engine.cpp findRuntime): PK_VFG_DIR, LOCALAPPDATA\Peussok\nvidia-vfg,
// a pip --user install.
std::wstring runtime_folder()
{
    wchar_t v[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"PK_VFG_DIR", v, MAX_PATH);
    if (n && n < MAX_PATH && exists(std::wstring(v) + L"\\NVVideoEffects.dll")) return v;
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", v, MAX_PATH);
    if (n && n < MAX_PATH && exists(std::wstring(v) + L"\\Peussok\\nvidia-vfg\\NVVideoEffects.dll")) return std::wstring(v) + L"\\Peussok\\nvidia-vfg";
    n = GetEnvironmentVariableW(L"APPDATA", v, MAX_PATH);
    if (!n || n >= MAX_PATH) return L"";
    const std::wstring base = std::wstring(v) + L"\\Python\\";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((base + L"Python3*").c_str(), &fd);
    std::wstring found;
    if (h == INVALID_HANDLE_VALUE) return found;
    do
    {
        const std::wstring c = base + fd.cFileName + L"\\site-packages\\nvvfx\\libs";
        if (exists(c + L"\\NVVideoEffects.dll")) found = c;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

void prepare()
{
    HMODULE cuda = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto init = cuda ? reinterpret_cast<Init>(reinterpret_cast<void *>(GetProcAddress(cuda, "cuInit"))) : nullptr;
    auto get = cuda ? reinterpret_cast<GetDevice>(reinterpret_cast<void *>(GetProcAddress(cuda, "cuDeviceGet"))) : nullptr;
    real_attribute = cuda ? reinterpret_cast<GetAttribute>(reinterpret_cast<void *>(GetProcAddress(cuda, "cuDeviceGetAttribute"))) : nullptr;
    int device = 0, major = 0, minor = 0;
    if (!init || !get || !real_attribute || init(0) || get(&device, 0) || real_attribute(&major, CC_MAJOR, device) || real_attribute(&minor, CC_MINOR, device))
    {
        state = 1;
        logf("vfg-ampere: no CUDA device, not needed");
        return;
    }
    if (!lower_card(device))
    {
        state = 1;
        logf("vfg-ampere: SM %d.%d, not needed", major, minor);
        return;
    }
    const std::wstring dir = runtime_folder();
    if (dir.empty())
    {
        state = -1;
        snprintf(why, sizeof why, "no VFG runtime");
        return;
    }
    static const wchar_t *const order[] = {L"cudart64_12.dll", L"NVCVImage.dll", L"nvngxruntime.dll", L"NVVideoEffects.dll", L"nvVFXVideoFrameGeneration.dll"};
    for (const wchar_t *f : order) // 12-26: looked at before they are loaded (the engine does so too, but on these cards it comes later)
        if (!file_nvidia_signed(dir + L"\\" + f))
        {
            state = -1;
            snprintf(why, sizeof why, "a VFG file is not signed by NVIDIA");
            logf("vfg-ampere: %s is not signed by NVIDIA", utf8(f).c_str());
            return;
        }
    SetDllDirectoryW(dir.c_str());
    HMODULE vfg = nullptr;
    for (const wchar_t *f : order)
    {
        vfg = LoadLibraryExW((dir + L"\\" + f).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!vfg) break;
    }
    SetDllDirectoryW(nullptr);
    if (!vfg)
    {
        state = -1;
        snprintf(why, sizeof why, "runtime not loaded (%lu)", GetLastError());
        return;
    }
    static const char *const names[] = {"cuDeviceGetAttribute", "cuModuleLoadData"};
    void *const ours[] = {reinterpret_cast<void *>(our_attribute), reinterpret_cast<void *>(our_load)};
    void *reals[2] = {};
    real_load = reinterpret_cast<LoadData>(reinterpret_cast<void *>(GetProcAddress(cuda, "cuModuleLoadData")));
    const int n = replace_imports(vfg, "nvcuda.dll", names, ours, reals, 2);
    if (n != 2)
    {
        state = -1;
        snprintf(why, sizeof why, "%d of 2 CUDA imports found", n);
        return;
    }
    if (reals[1]) real_load = reinterpret_cast<LoadData>(reals[1]);
    if (reals[0]) real_attribute = reinterpret_cast<GetAttribute>(reals[0]);
    state = 2;
    logf("vfg-ampere: SM %d.%d, VFG runtime prepared (%s)", major, minor, utf8(dir).c_str());
}
} // namespace

void vfg_ampere_prepare()
{
    if (state) return; // once: the module stays as it is
    prepare();
    if (state < 0) logf("vfg-ampere: not used: %s", why);
}

void vfg_ampere_report()
{
    if (state == 2) logf("vfg-ampere: %d answers, %d SM 8.9 cubins in %d images marked SM 8.6", answered.load(), relabelled.load(), images.load());
}
