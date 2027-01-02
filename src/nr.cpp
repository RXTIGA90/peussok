// SPDX-License-Identifier: GPL-3.0-only
#include "nr.h"
#include "engine.h"
#include "shaderset.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <softpub.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <wintrust.h>

// ---- the DLSS 5 file ----
static std::wstring found;
static bool looked;
static std::mutex look; // the signature of 250 MB takes half a second
static std::atomic<int> known{-1};
bool file_nvidia_signed(const std::wstring &file)
{
    WINTRUST_FILE_INFO fi{};
    fi.cbStruct = sizeof fi;
    fi.pcwszFilePath = file.c_str();
    WINTRUST_DATA d{};
    d.cbStruct = sizeof d;
    d.dwUIChoice = WTD_UI_NONE;
    d.fdwRevocationChecks = WTD_REVOKE_NONE;
    d.dwUnionChoice = WTD_CHOICE_FILE;
    d.pFile = &fi;
    d.dwStateAction = WTD_STATEACTION_VERIFY;
    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    LONG r = WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &policy, &d);
    bool ok = false;
    if (!r)
        if (CRYPT_PROVIDER_DATA *pd = WTHelperProvDataFromStateData(d.hWVTStateData))
            if (CRYPT_PROVIDER_SGNR *sg = WTHelperGetProvSignerFromChain(pd, 0, FALSE, 0))
                if (CRYPT_PROVIDER_CERT *c = WTHelperGetProvCertFromChain(sg, 0))
                {
                    wchar_t name[256] = L"";
                    CertGetNameStringW(c->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, 256);
                    ok = !_wcsnicmp(name, L"NVIDIA Corporation", 18);
                }
    d.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &policy, &d);
    return ok;
}
static bool nvidia_signed(const std::wstring &file) { return file_nvidia_signed(file); }
// 12-26: a runtime without NVIDIA's signature is opened only when it is, byte for byte, the one that comes with Peussok
static bool ours_unchanged(const std::wstring &file)
{
    static const BYTE want[32] = {0xcd, 0xfa, 0x6c, 0x1e, 0xc7, 0x84, 0x86, 0x71, 0x82, 0x16, 0x4c, 0x78, 0x36, 0xf3, 0x24, 0xf0, 0x87, 0xb5, 0xc9, 0xf3, 0x74, 0xd0, 0xc9, 0xfe, 0x46, 0xf5, 0x49, 0x99, 0xfe, 0xab, 0xf3, 0xed};
    HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE a = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    BYTE got[32] = {};
    bool ok = BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 && BCryptCreateHash(a, &h, nullptr, 0, nullptr, 0, 0) >= 0;
    std::vector<BYTE> part(1 << 20);
    for (DWORD n = 0; ok;)
    {
        ok = ReadFile(f, part.data(), (DWORD)part.size(), &n, nullptr) != 0;
        if (!ok || !n) break;
        ok = BCryptHashData(h, part.data(), n, 0) >= 0;
    }
    ok = ok && BCryptFinishHash(h, got, 32, 0) >= 0 && !memcmp(got, want, 32);
    if (h) BCryptDestroyHash(h);
    if (a) BCryptCloseAlgorithmProvider(a, 0);
    CloseHandle(f);
    return ok;
}
static bool there(const std::wstring &f) { return GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES; }
int nr_there()
{
    static std::once_flag once;
    std::call_once(once, [] { std::thread([] { nr_file(); }).detach(); });
    return known;
}
bool nr_built() { return true; }
static int series_now; // the card DLSS 5 runs on: 50 for RTX 50xx, 40, 30, 20; 0 not known yet
// "NVIDIA GeForce RTX 5080" -> 50, "RTX 4060 Laptop GPU" -> 40, "RTX PRO 6000 Blackwell" -> 50
static int series_of(const wchar_t *name)
{
    const wchar_t *r = wcsstr(name, L"RTX ");
    if (!r) return 0;
    r += 4;
    if (wcsstr(r, L"Blackwell")) return 50;
    if (r[0] >= L'2' && r[0] <= L'9' && iswdigit(r[1]) && iswdigit(r[2]) && iswdigit(r[3])) return (r[0] - L'0') * 10;
    return 0;
}
std::wstring nr_file()
{
    std::lock_guard<std::mutex> g(look);
    if (looked) return found;
    looked = true;
    // 1.0.4 (12-03): the file that comes with Peussok, on every card. Files of games or of the driver are not looked for, and a file
    // picked in an older version (nr_file in the settings) is not used any more: Peussok works the same for everyone, and NGX then
    // keeps to the engine's DLSS FG folder.
    // 12-20: on RTX 50 NVIDIA's own file (signed, in "nr-original"): its pictures look more real and it keeps less of the picture
    // before. The driver opens that file only on RTX 50, so RTX 20/30/40 keep the one that comes with Peussok.
    found.clear();
    if (series_now >= 50 && !GetEnvironmentVariableW(L"PKAPP_NR_AMPERE", nullptr, 0)) // tests: PKAPP_NR_AMPERE=1 the other file on RTX 50
    {
        found = exe_dir() + L"\\nr-original\\nvngx_dlssnr.dll";
        if (!there(found) || !nvidia_signed(found)) found.clear();
    }
    if (found.empty()) found = exe_dir() + L"\\nvngx_dlssnr.dll";
    if (!there(found)) found = data_dir() + L"\\dlss5\\nvngx_dlssnr.dll";
    if (!there(found)) found.clear();
    else logf("nr: file %s (%s)", utf8(found).c_str(), nvidia_signed(found) ? "signed by NVIDIA" : "without NVIDIA's signature: compared before it is opened");
    known = !found.empty();
    return found;
}
static volatile LONG choice;
int nr_choice() { return (int)choice; }
static std::wstring folder; // of the runtime NGX was started with
static void *params;
// ---- the driver's interface (NGX), as its loader finds it ----
struct Log { void (*call)(const char *, int, int); int level; bool only; };
struct Info { const wchar_t *const *path; unsigned paths; void *internal; Log log; };
typedef unsigned Result;
static bool failed(Result r) { return (r & 0xFFF00000u) == 0xBAD00000u; }
static struct
{
    HMODULE m;
    Result (*init)(const char *, int, const char *, const wchar_t *, ID3D12Device *, int, const Info *);
    Result (*alloc)(void **);
    Result (*caps)(void **);
    Result (*create)(ID3D12GraphicsCommandList *, int, void *, void **);
    Result (*eval)(ID3D12GraphicsCommandList *, const void *, const void *, void *);
    Result (*drop)(void *);
} ngx;
enum { SET_VOID = 0, SET_D3D12 = 1, SET_I = 3, SET_UI = 4, SET_F = 6, GET_I = 11 }; // places in the parameter object's table
template <class T> static void put(void *p, int slot, const char *n, T v) { (*(void (***)(void *, const char *, T))p)[slot](p, n, v); }
static std::wstring core()
{
    for (const wchar_t *k : {L"System\\CurrentControlSet\\Services\\nvlddmkm\\Parameters\\NGXCore", L"System\\CurrentControlSet\\Services\\nvlddmkm\\NGXCore"})
    {
        wchar_t p[MAX_PATH] = L"";
        DWORD n = sizeof p;
        if (RegGetValueW(HKEY_LOCAL_MACHINE, k, L"NGXPath", RRF_RT_REG_SZ, nullptr, p, &n)) continue;
        std::wstring f = std::wstring(p) + L"\\_nvngx.dll";
        if (there(f)) return f;
    }
    WIN32_FIND_DATAW fd;
    std::wstring base = L"C:\\Windows\\System32\\DriverStore\\FileRepository\\", best;
    HANDLE h = FindFirstFileW((base + L"nv_dispi.inf_amd64_*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return best;
    do
        if (there(base + fd.cFileName + L"\\_nvngx.dll")) best = base + fd.cFileName + L"\\_nvngx.dll";
    while (FindNextFileW(h, &fd));
    FindClose(h);
    return best;
}

// ---- shared pictures and the second device ----
static SRWLOCK lock = SRWLOCK_INIT;
struct Shared { ID3D11Texture2D *t; ID3D11ShaderResourceView *s; ID3D11RenderTargetView *r; ID3D12Resource *d; };
enum { LAYERS = 5 };
static Shared in, mv, outs[LAYERS], cmask; // cmask: 12-20 tests, DLSS 5's own per-pixel control (PKAPP_NR_CMASK="value mode")
static float cm_v = -1, cm_mode = 0;
// 12-29 (user: up to 5 layers, lighter): the first look has the full size; the ones after it look at a smaller picture (sw x sh) and only
// what they change there is added. The fine detail is the first one's. (tests: PKAPP_NR_S2=1 every look at the full size)
static Shared small_in, small_mv, still_mv; // still_mv: nothing moves (12-31)
static bool still_clear;
static int sw, sh;
static bool small_on;
static const float later_colour = [] { char e[16]; return GetEnvironmentVariableA("PKAPP_NR_LC", e, sizeof e) ? (float)atof(e) : 0.2f; }(), later_plain = [] { char e[16]; return GetEnvironmentVariableA("PKAPP_NR_LP", e, sizeof e) ? (float)atof(e) : 1.5f; }(); // LP: tests, how alike in brightness the neighbourhood of the texture rule is
static ID3D12RootSignature *down_sig;
static ID3D12PipelineState *down_pso;
static ID3D12DescriptorHeap *down_heap;
// 12-16 (user, 3070: "원본은 60인데 더 낮아진다"): DLSS 5 that cannot look at every original (look.every > 1) no longer holds the originals
// up: it looks at every second to sixth one, and each original gets the newest change that is ready, moved along
// the motion of all the pictures since (cum). own: this original's small picture and motion (in and mv belong to the network meanwhile).
struct Own { ID3D11Texture2D *t; ID3D11ShaderResourceView *s; ID3D11RenderTargetView *r; };
static Own later_o; // the first look with what the later ones add
static Own slow_o[2], stack_o; // more than one layer: the change evened out over many pictures, and the change with it laid on
static int slow_turn;
static bool stack_on, slow_ok;
static float sk[6] = {0.97f, 0.06f, 0.9f, 0.1f, 1, 0.2f}; // slow: how much of before, how far; stack: lightness and colour of a layer (tests: PKAPP_NR_STK="a b c d")
static Own own_in, own_mv, cum[3], prev_in, guard_o, bsel_o, glow_o[2], glow_m; // 12-17: the small picture before, the change with the lag taken out
static int glow_turn;
static struct { bool on, had, hud; int key; ID3D11ShaderResourceView *full; ID3D11RenderTargetView *target; NrLook look; } owed; // 12-24: an original of which only the first half is done, see settle()
static bool prev_ok;
static int cum_c, cum_l, cum_x; // motion to the picture of the change in use, to the one the network has now, spare
static bool share_on, cum_new;  // cum_new: the network was given the picture before this one
static int since;
static volatile LONG st_share, st_age, st_pace;
void vram_note(const char *what); // video.cpp
enum { KEYS = 5 };
static ID3D11Texture2D *acc_t[KEYS + 1]; // what the network changed, steadied over time
static ID3D11ShaderResourceView *acc_s[KEYS + 1];
static ID3D11RenderTargetView *acc_r[KEYS + 1]; // the last one: between two pictures
static ID3D11Texture2D *mvk_t[KEYS];
static ID3D11ShaderResourceView *mvk_s[KEYS];
static ID3D11Texture2D *net_t[2]; // the same of the network itself, the newest and the one before
static ID3D11ShaderResourceView *net_s[2];
static ID3D11RenderTargetView *net_r[2];
static int net_turn;
static bool net_ok, think_due, pending; // think_due: the network has not seen the newest picture yet; pending: it is at work on it
static UINT64 pending_value;
static bool think_rest; // DLSS 5 alone over a game (NrLook::rest)
static bool think_reset;
static float think_skin, think_steady, think_blend;
static bool acc_ok[KEYS];
static ID3D11Texture2D *low_t;
static ID3D11ShaderResourceView *low_s;
static ID3D11RenderTargetView *low_r;
static Own low_b, pair_o; // for mix(): the soft change evened out; the change with the brightness beside it
static Own ui_o, ui_k[KEYS + 1]; // where the game's HUD is, a quarter the size of the picture
static int layers_now;
static bool alone_on; // DLSS 5 alone, nothing made (12-31): one picture of each kind
static ID3D12Device *dev12;
static ID3D12CommandQueue *queue;
static ID3D12CommandAllocator *alloc[3];
static ID3D12GraphicsCommandList *list;
static ID3D12Fence *fence12;
static ID3D11Fence *fence11;
static ID3D12Resource *depth, *query_back;
static ID3D12QueryHeap *queries;
static UINT64 value, value_of[3], freq;
static int turn, W, H, nw, nh;
static void *feature[LAYERS];
static bool ready;
static Smooth took;
static ID3D11VertexShader *vs, *vs_hold;
static ID3D11Texture2D *hold_t[2];
static ID3D11ShaderResourceView *hold_s[2];
static ID3D11RenderTargetView *hold_r[2];
static int hold_turn;
static ID3D11PixelShader *ps_msel, *ps_guard, *ps_glow, *ps_glow1, *ps_glow1f, *ps_slow, *ps_stack, *ps_pace, *ps_cum, *ps_down, *ps_motion, *ps_mix, *ps_pair, *ps_lowb, *ps_hold, *ps_low, *ps_ui, *ps_uinear, *ps_uisum, *ps_acc, *ps_btw, *ps_btw2, *ps_bsel, *ps_bfill, *ps_lone, *ps_move, *ps_mvs, *ps_later;
static ID3D11SamplerState *smp;
static ID3D11Buffer *cb;
static ID3D11Device *made_on;

static const char src[] =
    "cbuffer C:register(b0){float4 size;float power;float hud;float sx;float sy;float4 look;float smooth;float3 pad;};Texture2D t0:register(t0);Texture2D t1:register(t1);Texture2D t2:register(t2);Texture2D<uint> map:register(t3);Texture2D<float2> flow:register(t4);Texture2D t5:register(t5);Texture2D t6:register(t6);Texture2D t7:register(t7);Texture2D t8:register(t8);SamplerState s:register(s0);"
    "struct V{float4 p:SV_Position;float2 uv:TEXCOORD0;};V vs(uint i:SV_VertexID){V o;o.uv=float2((i<<1)&2,i&2);o.p=float4(o.uv*float2(2,-2)+float2(-1,1),0,1);return o;}"
    // the smaller picture: every pixel of the full one counts (four bilinear taps reach 4x4)
    // LIN (12-20 night): the network gets the light as the video means it (BT.1886, 2.4), written the way its 8-bit pictures are (sRGB);
    // what it changed is put back as light (tests: PKAPP_NR_LIN=0 off)
    "float3 enc(float3 c){c=saturate(c);return c<=0.0031308?12.92*c:1.055*pow(c,1/2.4)-0.055;}"
    "float3 dec(float3 c){c=saturate(c);return c<=0.04045?c/12.92:pow((c+0.055)/1.055,2.4);}"
    "float3 tin(float3 c){return LIN?pow(dec(c),1/2.4):c;}"
    // LZ: Lanczos 2 over the light of the full picture, 8x8 of its pixels for each small one (the full one twice as large); sharper than the
    // average of 4x4, so the network sees the detail it adds to
    "float lz(float d){d=abs(d)*0.5;return d<1e-4?1:(d>=2?0:2*sin(3.14159265*d)*sin(1.5707963*d)/(9.8696044*d*d));}"
    "float4 down(V v):SV_Target{float2 k=0.25/size.zw;float3 c=0;"
    " if(LZ>0){float2 h=0.5/size.zw;float wt=0;[unroll]for(int j=0;j<8;j++)[unroll]for(int i=0;i<8;i++){float2 o=float2(i-3.5,j-3.5);float w=lz(o.x)*lz(o.y);float3 x=t0.SampleLevel(s,v.uv+o*h,0).rgb;c+=(LIN?pow(saturate(x),2.4):x)*w;wt+=w;}c=max(c/wt,0);return float4(LIN?enc(c):c,1);}"
    " [unroll]for(int i=0;i<4;i++)c+=t0.SampleLevel(s,v.uv+float2(i&1?k.x:-k.x,i&2?k.y:-k.y),0).rgb;c*=0.25;return float4(LIN?enc(pow(saturate(c),2.4)):c,1);}"
    "float3 net(float2 u){return lerp(t7.SampleLevel(s,u,0).rgb,t2.SampleLevel(s,u,0).rgb,look.w);}"
    // What the later looks add to the first one (t5), t6 what the second one was given. 12-29, on the pictures: they drift in colour (a grey
    // coat goes blue at its edge) - a part (pad.z) of it; the ground beside an arm glows - half of what gets brighter; and they wipe the
    // first one's own texture away (curls became flat patches) - over a small neighbourhood of the same surface, texture may only grow.
    "float yy(float3 c){return dot(c,float3(0.299,0.587,0.114));}"
    "float4 later(V v):SV_Target{float2 u=v.uv,q=float2(sx,sy);float3 one=t5.SampleLevel(s,u,0).rgb,e=net(u)-t6.SampleLevel(s,u,0).rgb;float y0=yy(e),y1=yy(one),b=y0,b1=y1,wt=1;"
    " [unroll]for(int i=0;i<14;i++){float a=i*2.39996;float2 p=u+float2(cos(a),sin(a))*q*(1.2+i*0.5);float n=yy(t5.SampleLevel(s,p,0).rgb),w=saturate(1-abs(n-y1)*pad.x);b+=yy(net(p)-t6.SampleLevel(s,p,0).rgb)*w;b1+=n*w;wt+=w;}"
    " b/=wt;b1/=wt;float t=y1-b1,g=t<0?-1:1,m=abs(t),y=(b>0?b*0.5:b)+g*clamp((y0-b)*g,0,m*1.2);"
    " return float4(saturate(lerp(one+y,one*clamp((y1+y)/max(y1,0.02),0.4,2),0.6)+(e-y0)*pad.z),1);}"
    // 12-29 night (user: "겹이 많을수록 일렁임이 더 심해서", one filter laid in one place instead of a new one each time): every look of the
    // network draws a little differently in every picture, and the looks after it build on that. More than one layer is now the first look's own
    // change laid again in the same place. As it is, its own unrest would grow with it: slow() evens it out over many pictures first, along the
    // motion (t0 its picture before, t2 the change now; pad.x how much of before, pad.y how far from what is around it now), and stack() lays
    // it pad.x more times over the change of now, towards black and white ever less.
    "static const float SK=0.35,SC=0.12,SG=700;float yc(float3 c){return dot(c,float3(0.299,0.587,0.114));}"
    "float4 slow(V v):SV_Target{float2 k=1/size.zw;float4 d=t2.SampleLevel(s,v.uv,0);float3 lo=d.rgb,hi=d.rgb;float yl=d.a,yh=d.a;"
    " [unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){float4 n=t2.SampleLevel(s,v.uv+float2(i,j)*k*2,0);lo=min(lo,n.rgb);hi=max(hi,n.rgb);yl=min(yl,n.a);yh=max(yh,n.a);}"
    " float2 m=flow.SampleLevel(s,v.uv,0),p=v.uv+m*k;float4 h=t0.SampleLevel(s,p,0);float ok=pad.x*(1-smoothstep(0.02,0.08,max(yl-h.a,h.a-yh)))*(all(p>0)&&all(p<1)?1:0)*(1-0.35*smoothstep(1.5,8,length(m)));" // turning fast, the pictures before drew streaks sideways
    " return float4(lerp(d.rgb,clamp(h.rgb,lo-pad.y,hi+pad.y),ok),d.a);}"
    "float4 stack(V v):SV_Target{float4 d=t2.SampleLevel(s,v.uv,0);float3 o=t1.SampleLevel(s,v.uv,0).rgb,e=t0.SampleLevel(s,v.uv,0).rgb,l=d.rgb;float w=1;float4 q=float4(d.a,yc(d.rgb),d.a*d.a,d.a*yc(d.rgb));float2 q2=float2(yc(e),d.a*yc(e));"
    // evened out within the same surface (its brightness): the fine grain is the first look's, and is not laid on five times
    " [unroll]for(int i=0;i<20;i++){float a=i*2.39996;float2 p=v.uv+float2(cos(a),sin(a))*(1.3+i*0.42)/size.zw;float4 n=t0.SampleLevel(s,p,0);float x=exp(-(n.a-d.a)*(n.a-d.a)*SG);e+=n.rgb*x;float4 u=t2.SampleLevel(s,p,0);l+=u.rgb*x;w+=x;float z=yc(u.rgb);q+=float4(u.a,z,u.a*u.a,u.a*z);z=yc(n.rgb);q2+=float2(z,u.a*z);}e/=w;l/=w;q/=21;q2/=21;"
    // 12-29 late (user: "아직 일렁임이 있어서 불편해"): the first look's own broad unrest too: its broad part is the evened out one, its grain stays
    " d.rgb+=(e-l)*smooth;float3 b=saturate(o+d.rgb);"
    " float y=max(yc(b),0.004),ye=yc(e),g=ye*pad.x*pad.y,r=1-y;g=g/(1+abs(g)/SK);float n=g<0?y*exp(g/(y+0.12)):y+r*(1-exp(-g/max(r,0.004)));"
    " float3 c=(e-ye)*pad.x*pad.z;c/=1+length(c)/SC;c*=smoothstep(0,0.35,n);"
    // 12-29 late: how many times the picture's own light and dark (folds of a shirt) are made stronger around here: what is over the limit is
    // taken back. Measured on a standing player: folds were 34-40% stronger and swayed with every breath, new detail (hair, skin) has none of it.
    // 2027-01-01 (user: "퀄리티는 살리고"; with three layers a tower far away lost its windows and a map its print): what is taken back was
    // reckoned from the first look laid on as it is, though the evening out (SG) had flattened most of it already: lines nobody had made stronger were
    // taken away. Now what the layers really add (s2), and where they would soften the lines (s2 below 0) that is put back. look.y 0: as before.
    " float va=q.z-q.x*q.x,s1=(q.w-q.x*q.y)/(va+0.00002),s2=(q2.y-q.x*q2.x)/(va+0.00002)*pad.x*pad.y,old=s1*(1+pad.x*pad.y);s2*=va/(va+0.00071)/(1+abs(g)/SK);float gain=look.y>0?s1+s2:old,under=look.y*max(-s2,0),over=max(gain-look.x,0);n=clamp(n+(under-over)*(d.a-q.x),0.5*n,1);return float4(saturate(b*(n/y)+c)-o,d.a);}"
    // the motion for the smaller looks: in their pixels
    "float4 mvs(V v):SV_Target{return float4(flow.SampleLevel(s,v.uv,0)*float2(sx,sy),0,0);}"
    // skin: 1 where the (slightly blurred) original has its colour
    "float skin(float2 u){float2 k=3/size.zw;float3 c=tin(t1.SampleLevel(s,u,0).rgb)*2;[unroll]for(int i=0;i<4;i++)c+=tin(t1.SampleLevel(s,u+float2(i<2?(i?1:-1):0,i<2?0:(i>2?1:-1))*k,0).rgb);c/=6;"
    " float y=dot(c,float3(0.299,0.587,0.114)),b=0.564*(c.b-y)/(y+0.05),r=0.713*(c.r-y)/(y+0.05);return smoothstep(0.045,0.09,r)*(1-smoothstep(0.26,0.36,r))*smoothstep(-0.36,-0.27,b)*(1-smoothstep(-0.05,0.0,b))*smoothstep(0.04,0.1,y);}"
    // What the network changed, steadied: its fine texture is a little different in every picture, which looks like noise. The pictures before
    // are followed along the motion; where the picture itself is another one there, or the change would leave what is around it now, they do not count.
    "float4 acc(V v):SV_Target{float2 k=1/size.zw;float3 o=t1.SampleLevel(s,v.uv,0).rgb,d=net(v.uv)-o,lo=d,hi=d;[unroll]for(int i=0;i<8;i++){float2 u=v.uv+float2(i<3?i-1:i<5?(i==3?-1:1):i-6,i<3?-1:i<5?0:1)*k;float3 n=net(u)-t1.SampleLevel(s,u,0).rgb;lo=min(lo,n);hi=max(hi,n);}"
    " float y=dot(o,float3(0.299,0.587,0.114));float2 m=flow.SampleLevel(s,v.uv,0),p=v.uv+m*k;float4 h=t0.SampleLevel(s,p,0);float ok=pad.x*(1-smoothstep(0.02,0.07,abs(h.a-y)))*(all(p>0)&&all(p<1)?1:0)*(1-pad.y*smoothstep(2,10,length(m)));" // pad.y 1: less where it moves fast (its unrest does not show there, what stays of before does)
    " return float4(lerp(d,clamp(h.rgb,lo-0.006,hi+0.006),ok),y);}"
    // the change of the picture before, where it is now; where the picture is another one there, less of it.
    // 12-12 (user, the camera turning around the player with DLSS 5 "fast"): at the player's edge the motion is the background's on
    // one side and the player's on the other, and dark hair over a dark road passed the brightness test: the change made for the
    // player was left on the road (a dark smear beside the player). Now also: not where the motion changes within a few pixels
    // (an edge between things moving differently), and only within the brightness of what is around it now.
    // pad.x 0 (the default; PKAPP_NR_MOVE_EDGE=1 turns the test on): as before.
    "float4 move(V v):SV_Target{float2 k=1/size.zw,f0=flow.SampleLevel(s,v.uv,0)*(pad.y==0?1:pad.y);float4 h=t0.SampleLevel(s,v.uv+f0*k,0);const float3 W3=float3(0.299,0.587,0.114);float y=dot(t1.SampleLevel(s,v.uv,0).rgb,W3);"
    // 01-01 (Forza, out of a tunnel, the network looking at every second picture): where the brightness had changed by some 0.07 nothing around
    // counted and the change stopped dead: patches with hard edges on the walls and the road. Now what is nearest in brightness around the place
    // counts (a ring further out too, so beside something that moves it is the wall's own change), and it ends slowly. (tests: PKAPP_NR_MVN="0 1" as before)
    // (every second of 5x5 places and a ring of 8: 37 places cost the game 0.7 fps, these look the same)
    " if(MVB>0&&MVN1>0){float4 q[21];float g[21],m=1e9;[unroll]for(int n=0;n<21;n++){float2 z;float a=0;if(n<13){z=float2(n*2%5-2,n*2/5-2);a=dot(z,z)*0.15;z*=MVS;}else{sincos((n-13)*0.7854,z.y,z.x);z*=(n&1)?MVN2:MVN2*0.5;a=2.2;}"
    "  q[n]=t0.SampleLevel(s,v.uv+f0*k+z*k,0);float e=q[n].a-y;g[n]=e*e/(MVB*MVB)+a;m=min(m,g[n]);}"
    "  float3 r=0;float w=0,d=0,u=0;[unroll]for(int p=0;p<21;p++){float x=exp(m-g[p]);r+=q[p].rgb*x;w+=x;d+=abs(q[p].a-y)*x;if(p>12)u+=x;}r/=w;d/=w;"
    // what comes from further out or from another brightness gives how much lighter or darker, not its colour (a blue thread of the car on the road beside it)
    "  r=lerp(r,dot(r,W3),MVNC*max(u/w,smoothstep(0.03,0.09,d)));return float4(r*(1-smoothstep(MVN0,MVN1,d)),y);}"
    " if(MVB>0){float3 r=0;float w=0;[unroll]for(int j=-2;j<=2;j++)[unroll]for(int i=-2;i<=2;i++){float4 q=t0.SampleLevel(s,v.uv+f0*k+float2(i,j)*k*MVS,0);float x=exp(-(q.a-y)*(q.a-y)/(MVB*MVB))*exp(-(i*i+j*j)*0.15);r+=q.rgb*x;w+=x;}"
    "  return float4(r/max(w,1e-4)*smoothstep(0.02,0.2,w),y);}"
    " if(pad.x<=0)return float4(h.rgb*(1-smoothstep(MV0,MV1,abs(h.a-y))),y);"
    " float lo=y,hi=y,e=0;[unroll]for(int i=0;i<4;i++){float2 o=float2(i<2?(i?1:-1):0,i<2?0:(i>2?1:-1));float n=dot(t1.SampleLevel(s,v.uv+o*k,0).rgb,W3);lo=min(lo,n);hi=max(hi,n);e=max(e,length(flow.SampleLevel(s,v.uv+o*3*k,0)-f0));}"
    " float ok=(1-smoothstep(0.03,0.1,abs(h.a-y)))*(1-smoothstep(0.015,0.05,max(lo-h.a,h.a-hi)))*(1-smoothstep(1.5,4,e));"
    " return float4(h.rgb*ok,y);}"
    // between two pictures: the change of both, each followed along the motion to where it is then.
    // 12-12 (user, 3070 level, 4K 30 fps VFG 2x + DLSS 5, the camera turning around the player: "케릭터 주변에 잔상이 남은 문제"):
    // where the player had just been, the motion carried the change made for the player (hair against the light: darker) onto the
    // wall now seen there: a dark shape of the head on every made picture, none on the originals. Each change counts only where its
    // own picture looked like the made one there (its brightness, kept in .a); where neither did, the made picture keeps its own.
    // pad.x 0 (PKAPP_NR_BTW_OLD=1): as before.
    "float4 btw(V v):SV_Target{float2 m=flow.SampleLevel(s,v.uv,0)/size.zw;float f=look.w;float4 A=t0.SampleLevel(s,v.uv+f*m,0),B=t2.SampleLevel(s,v.uv-(1-f)*m,0);"
    " if(pad.x<=0)return float4(lerp(A.rgb,B.rgb,f),0);"
    " float2 k=0.25/size.zw;float3 c=0;[unroll]for(int i=0;i<4;i++)c+=t1.SampleLevel(s,v.uv+float2(i&1?k.x:-k.x,i&2?k.y:-k.y),0).rgb;float y=dot(c*0.25,float3(0.299,0.587,0.114));"
    " float ma=1-smoothstep(0.04,0.12,abs(A.a-y)),mb=1-smoothstep(0.04,0.12,abs(B.a-y)),wa=(1-f)*ma+1e-4,wb=f*mb+1e-4;"
    " return float4((A.rgb*wa+B.rgb*wb)/(wa+wb)*max(ma,mb),0);}"
    // 12-24 (user: "팔이 빠르게 움직일 때 DLSS 5가 아직 따라가지 못해서 이중으로"): the motion is the one of the newer original's
    // pixels; in between, the edge of a fast arm is elsewhere, and the arm's change lay beside the arm. Each pixel now takes, of the motions
    // around it, the one along which both originals look like the made picture here (brightness, 9 places); its own wins a tie.
    // The brightness is compared as the network's pictures have it (LIN), or dark places seemed 0.05 off. tests: PKAPP_NR_BTW_SEL=0 as before
    "float mly(float2 u){float3 c=t1.SampleLevel(s,u,0).rgb;return dot(LIN?enc(pow(saturate(c),2.4)):c,float3(0.299,0.587,0.114));}"
    // (bsel: on every fourth pixel, 17 motions each; btw2 then has only the best few to try; bfill: where neither original matched, the
    // change of the pixels around with the same colour, so the effect does not drop out at the edge of the arm either)
    "float cost(float2 uv,float2 c,float f,float st){float2 k=st/size.zw;float e=0;[unroll]for(int j=0;j<5;j++){float2 u=uv+(j<4?float2(j&1?1:-1,j&2?1:-1):0)*k;float y=mly(u),a=abs(t0.SampleLevel(s,u+f*c,0).a-y),b=abs(t2.SampleLevel(s,u-(1-f)*c,0).a-y);e+=min(a,b)+0.25*max(a,b);}return e;}"
    // 12-25: 5 places instead of 9, and the outer ring only where the inner one found nothing: 60 -> 240 fps has no time to spare
    "float2 bsel(V v):SV_Target{float2 k=1/size.zw;float f=look.w,Y[5];static const float2 P[5]={float2(0,0),float2(-2,-2),float2(2,-2),float2(-2,2),float2(2,2)};[unroll]for(int q=0;q<5;q++)Y[q]=mly(v.uv+P[q]*k);"
    " float2 m=0;float bc=1e9;[loop]for(int n=0;n<17;n++){[branch]if((n==1||n==9)&&bc<BE)break;float2 o=0;if(n>0){float2 z;sincos((n-1)%8*0.785398,z.y,z.x);o=z*(n>8?BS2:BS1);}"
    "  float2 c=flow.SampleLevel(s,v.uv+o*k,0)*k;float e=n>0?0.045*(n>8?2:1):0;[unroll]for(int j=0;j<5;j++){float2 u=v.uv+P[j]*k;float a=abs(t0.SampleLevel(s,u+f*c,0).a-Y[j]),b=abs(t2.SampleLevel(s,u-(1-f)*c,0).a-Y[j]);e+=min(a,b)+0.25*max(a,b);}"
    "  if(e<bc){bc=e;m=c;}}return m*size.zw;}"
    "float4 btw2(V v):SV_Target{float2 k=1/size.zw,g=4*k;float f=look.w;float2 p=v.uv/g-0.5,b0=floor(p),fr=p-b0;"
    " float2 n0=(b0+(fr>0.5?1:0)+0.5)*g,m=flow.SampleLevel(s,n0,0)*k;float bc=cost(v.uv,m,f,1.5);"
    " [branch]if(bc>BE*0.5){[unroll]for(int n=0;n<5;n++){float2 c=(n<4?flow.SampleLevel(s,(b0+float2(n&1,n>>1)+0.5)*g+(float2(n&1,n>>1)*2-1)*g*0.5,0):t5.SampleLevel(s,v.uv,0).rg)*k;float e=cost(v.uv,c,f,1.5)+0.02;if(e<bc){bc=e;m=c;}}}"
    " float4 A=t0.SampleLevel(s,v.uv+f*m,0),B=t2.SampleLevel(s,v.uv-(1-f)*m,0);float y=mly(v.uv);"
    " float ma=1-smoothstep(0.04,0.12,abs(A.a-y)),mb=pad.x>1.5?0:1-smoothstep(0.04,0.12,abs(B.a-y)),wa=(1-pad.z)*ma+1e-4,wb=pad.x>1.5?0:pad.z*mb+1e-4;"
    " return float4((A.rgb*wa+B.rgb*wb)/(wa+wb),max(ma,mb));}"
    // how far this part of the picture moved (its pixels), on a few places; see quick()
    "float4 pace(V v):SV_Target{float a=0;[unroll]for(int j=0;j<3;j++)[unroll]for(int i=0;i<3;i++)a+=min(length(flow.SampleLevel(s,v.uv+float2((i-1)/48.0,(j-1)/27.0),0))*sx,100);return a/9;}"
    "float4 lone(V v):SV_Target{return float4(0,0,0,dot(t1.SampleLevel(s,v.uv,0).rgb,float3(0.299,0.587,0.114)));}" // no change known yet, only its brightness
    "float4 bfill(V v):SV_Target{float4 c=t0.SampleLevel(s,v.uv,0);[branch]if(c.a>0.95||pad.y>0)return float4(c.rgb*c.a,0);"
    " float2 k=2/size.zw;float y=mly(v.uv),w=0;float3 r=0;[unroll]for(int j=-2;j<=2;j++)[unroll]for(int i=-2;i<=2;i++){float2 u=v.uv+float2(i,j)*k;float4 n=t0.SampleLevel(s,u,0);float d=mly(u)-y,q=n.a*n.a*exp(-d*d/0.002);r+=n.rgb*q;w+=q;}"
    " return float4(lerp(r/max(w,1e-4)*smoothstep(0.2,1.5,w),c.rgb,c.a),0);}"
    // 12-17 (user, running: "DLSS 5 잔상, 손이 없어진다"): the network keeps some of the picture before where things move fast (its
    // motion is ours, coarse): its picture there looks more like the original before than like this one - a hand gone, an old
    // shadow, a foot twice. There the change is left out (t0 the change, t1 this original small, t8 the one before).
    "float lagged(float2 u){float3 a=t1.SampleLevel(s,u,0).rgb,p=t8.SampleLevel(s,u,0).rgb,n=a+t0.SampleLevel(s,u,0).rgb;float da=length(n-a),dp=length(n-p),m=length(a-p);"
    " return smoothstep(GA0,GA1,da)*smoothstep(GM0,GM1,m)*saturate((da-dp)/(da+1e-3)*GS);}"
    // where it lagged, the change of what is around that did not (the tone DLSS 5 gives the area stays; no grey patch on a bright leg)
    "float4 guard(V v):SV_Target{float4 c=t0.SampleLevel(s,v.uv,0);"
    // 12-20 (user + a player: "DLSS 5 켜면 캐릭터 주변 잔상"; the GW 2 way above made a grey block on a white top that moved: it took away
    // the change toward the picture before, which draws the old shape the other way): where the picture moved, the result is held
    // within the colours around it in this picture (with GA1 of room for DLSS 5's tone), so the old picture's colours go and no shape is made.
    // 10 (12-20, the grey block found: DLSS 5 greys a white top a little everywhere, the GW 2 way took that greying away only where
    // the arm had been the picture before, so that part stayed white in a grey top, shaped like the arm): what DLSS 5 does to this colour
    // is learned from the pixels around with about the same colour that did not change (wq), and only the change beyond that, toward
    // the picture before, is taken away. Where nothing around stood still (a whole body falling), the original itself is the guess (GA0 its weight).
    " if(GW>9){float3 a=t1.SampleLevel(s,v.uv,0).rgb,d=t8.SampleLevel(s,v.uv,0).rgb-a;float m2=dot(d,d),m=sqrt(m2);float wm=smoothstep(GM0,GM1,m);if(wm<=0)return c;"
    "  float2 k=GR/size.zw;float3 ce=0;float wq=0;[unroll]for(int j=-2;j<=2;j++)[unroll]for(int i=-2;i<=2;i++){float2 u=v.uv+float2(i,j)*k;float3 au=t1.SampleLevel(s,u,0).rgb,du=t8.SampleLevel(s,u,0).rgb-au;"
    "   float w=exp(-dot(au-a,au-a)/(GA1*GA1))*(1-smoothstep(GM0*0.5,GM0,length(du)));ce+=t0.SampleLevel(s,u,0).rgb*w;wq+=w;}"
    "  ce=GA0>0?(ce+GA0*a)/(wq+GA0):(wq>0.05?ce/wq:0);float t=saturate(dot(c.rgb-ce,d)/m2);float3 r=c.rgb-t*wm*d;"
  "  if(GW>10){float3 lo=a,hi=a;[unroll]for(int q=0;q<8;q++){float2 o=float2(q%3-1,q/3-1);if(q>3)o=float2((q+1)%3-1,(q+1)/3-1);float3 x=t1.SampleLevel(s,v.uv+o*k,0).rgb;lo=min(lo,x);hi=max(hi,x);}"
  "   float3 cl=clamp(c.rgb,lo,hi),rl=clamp(r,lo,hi);if(dot(r-rl,r-rl)>dot(c.rgb-cl,c.rgb-cl)+1e-5)r=lerp(r,c.rgb,saturate((length(r-rl)-length(c.rgb-cl))*GS*4));}"
  "  return float4(r,c.a);}"
    // 8 (12-20, compared with Veyra 2.2.6 on the same recording: its DLSS 5 keeps about as much of the picture before as ours does
    // without any fix, 1.5-2 %, and looks clean; the GW 2 way took more than was there and drew the old shape the other way, a grey
    // block on a white top): only where the picture looks MORE like the one before than a tone change can make it (t above GA0..GA1),
    // and only that part, so DLSS 5's own tone on things that moved stays.
    " if(GW>7){float3 a=t1.SampleLevel(s,v.uv,0).rgb,d=t8.SampleLevel(s,v.uv,0).rgb-a;float m2=dot(d,d),m=sqrt(m2);"
    "  float t=m>GM0?saturate(dot(c.rgb,d)/m2):0;t=GW>8?t*smoothstep(GA0,GA1,t):max(t-GA0,0)*smoothstep(GA0,GA1,t);return float4(c.rgb-t*smoothstep(GM0,GM1,m)*d,c.a);}"
    // 7: the GW 2 way (the change toward the picture before taken away), then held within the colours around it in this picture,
    // so the taking away cannot draw the old shape the other way (the grey block on the white top).
    " if(GW>6){float3 a=t1.SampleLevel(s,v.uv,0).rgb,d=t8.SampleLevel(s,v.uv,0).rgb-a,lo=a,hi=a;float2 k=GR/size.zw;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){float3 n=t1.SampleLevel(s,v.uv+float2(i,j)*k,0).rgb;lo=min(lo,n);hi=max(hi,n);}"
    "  float m2=dot(d,d),m=sqrt(m2),w=smoothstep(GM0,GM1,m),t=m>GM0?saturate(dot(c.rgb,d)/m2):0;float3 o=a+c.rgb-t*w*d,q=clamp(o,min(lo,a+c.rgb)-GA1,max(hi,a+c.rgb)+GA1);"
    "  q=lerp(o,clamp(o,lo-GA1,hi+GA1),w);return float4(q-a,c.a);}"
    " if(GW>4){float3 a=t1.SampleLevel(s,v.uv,0).rgb,lo=a,hi=a;float2 k=GR/size.zw;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){float3 n=t1.SampleLevel(s,v.uv+float2(i,j)*k,0).rgb;lo=min(lo,n);hi=max(hi,n);}"
    "  float w=smoothstep(GM0,GM1,length(t8.SampleLevel(s,v.uv,0).rgb-a));"
    "  if(GW>5){float2 f0=flow.SampleLevel(s,v.uv,0);float e=0;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++)e=max(e,length(flow.SampleLevel(s,v.uv+float2(i,j)*4/size.zw,0)-f0));w=max(w,smoothstep(1.5,4,e));}" // 6: also beside an edge between things moving differently (where a leg was two pictures ago)
    "float3 o=a+c.rgb,q=clamp(o,lo-GA1,hi+GA1);return float4(c.rgb+(q-o)*w,c.a);}"
    " if(GW>3){float3 a=t1.SampleLevel(s,v.uv,0).rgb,d=t8.SampleLevel(s,v.uv,0).rgb-a;float r=0;float2 k=GR/size.zw;" // 4: how much, evened out over the pixels around (less shimmer)
    "  [unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){float2 u=v.uv+float2(i,j)*k;float3 aa=t1.SampleLevel(s,u,0).rgb,dd=t8.SampleLevel(s,u,0).rgb-aa,cc=t0.SampleLevel(s,u,0).rgb;float m2=dot(dd,dd),m=sqrt(m2);"
    "  r+=(m>GM0?saturate(dot(cc,dd)/m2):0)*smoothstep(GM0,GM1,m)*(i==0&&j==0?2:1);}"
    "  return float4(c.rgb-r/10*d,c.a);}"
    " if(GW>1){float3 a=t1.SampleLevel(s,v.uv,0).rgb,d=t8.SampleLevel(s,v.uv+(GW>2?flow.SampleLevel(s,v.uv,0)/size.zw:0),0).rgb-a;float m2=dot(d,d),m=sqrt(m2);" // the part of the change that points to the picture before
    "  float t=m>GM0?saturate(dot(c.rgb,d)/m2):0;return float4(c.rgb-t*smoothstep(GM0,GM1,m)*d,c.a);}"
    " float2 k=1/size.zw;float g=0;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++)g=max(g,lagged(v.uv+float2(i,j)*k*1.5));"
    " if(g<0.01)return c;float3 r=0;float w=0;[unroll]for(int y=-3;y<=3;y++)[unroll]for(int x=-3;x<=3;x++){float2 u=v.uv+float2(x,y)*k*GR;float q=(GW>0?1-lagged(u):1)*exp(-(x*x+y*y)/8.0);r+=t0.SampleLevel(s,u,0).rgb*q;w+=q;}"
    " return float4(lerp(c.rgb,w>0.05?r/w:0,g),c.a);}"
    "float4 low(V v):SV_Target{float2 k=1/size.zw;float3 c=0;float m=0;[unroll]for(int y=0;y<4;y++)[unroll]for(int x=0;x<4;x++){float2 u=v.uv+(float2(x,y)-1.5)*2*k;c+=t2.SampleLevel(s,u,0).rgb;if(smooth>0&&((x|y)&1)==0)m+=skin(u);}return float4(c/16,m/4);}"
    "float2 cum(V v):SV_Target{float2 f=flow.SampleLevel(s,v.uv,0);return f+t0.SampleLevel(s,v.uv+f/size.zw,0).rg;}"
    "float2 motion(V v):SV_Target{return flow.SampleLevel(s,v.uv,0)*float2(sx,sy);}"
    // 12-20 (compared with Veyra 2.2.6, which gives DLSS 5 a fine motion per pixel: a running arm stays whole there, here it went
    // half see-through): our motion is found on a coarse grid and drawn smooth, so at the edge of an arm it is half the arm's and half
    // the road's. Each pixel now takes, of the motions of the grid cells around it, the one that brings the picture before to what is
    // there now (t0 the small original before, t1 this one; a few pixels compared; the cell's own motion wins a tie, pad.z).
    "float2 msel(V v):SV_Target{uint fw,fh;flow.GetDimensions(fw,fh);float2 g=1/float2(fw,fh),k=1/size.zw;const float3 W3=float3(0.299,0.587,0.114);float2 best=0;float bc=1e9;"
    " [loop]for(int j=-MR;j<=MR;j++)[loop]for(int i=-MR;i<=MR;i++){float2 f=flow.SampleLevel(s,v.uv+float2(i,j)*g*MG,0)*float2(sx,sy);float e=(i!=0||j!=0)?pad.z*(1+max(abs(i),abs(j))):0;"
    "  [unroll]for(int q=0;q<9;q++){float2 o=float2(q%3-1,q/3-1)*k*1.5;e+=abs(dot(t1.SampleLevel(s,v.uv+o,0).rgb-t0.SampleLevel(s,v.uv+o+f*k,0).rgb,W3));}"
    "  if(e<bc){bc=e;best=f;}}"
    " return best;}"
    // Where the HUD is, remembered: what stands still while most of the picture moves. While everything stands still nothing is learned.
    "struct VH{float4 p:SV_Position;float2 uv:TEXCOORD0;nointerpolation float cover:TEXCOORD1;};VH vs_hold(uint i:SV_VertexID){VH o;o.uv=float2((i<<1)&2,i&2);o.p=float4(o.uv*float2(2,-2)+float2(-1,1),0,1);uint w,h;map.GetDimensions(w,h);float n=0;"
    " [loop]for(uint y=0;y<18;y++)[loop]for(uint x=0;x<32;x++)n+=map[int2((x+0.5)*w/32,(y+0.5)*h/18)]?1:0;o.cover=n/576;return o;}"
    "float4 hold(VH v):SV_Target{uint w,h;map.GetDimensions(w,h);int2 p=v.uv*float2(w,h);float m=0;[unroll]for(int y=-2;y<=2;y++)[unroll]for(int x=-2;x<=2;x++)m+=map[clamp(p+int2(x,y)*7,int2(0,0),int2(w,h)-1)]?1:0;"
    " float t=smoothstep(0.08,0.3,m/25),o=t0.SampleLevel(s,v.uv,0).r;float r=v.cover>0.3?0:0.012;return o+(t-o)*r;}"
    // what the network changed, over the full picture; the HUD keeps its colours, with a soft edge
        // 12-21 (user: a veil around the player, soft and noisy when standing): what the network changed is found on the small picture and was
    // stretched to the big one as it is, so at an edge (hair against the sky) the change for one side spilled over the other. Now each of the
    // four small pixels around counts less the more its own picture differs from this big pixel (tests: PKAPP_NR_JB="on k", 0 off)
"float3 grow(float2 uv,float3 o){float2 p=uv*size.zw-0.5,f=frac(p),b=floor(p);float3 r=0;float w=0;float y=dot(o,float3(0.2126,0.7152,0.0722));uint tw,th;t1.GetDimensions(tw,th);bool big=tw>size.z*1.5;"
" [unroll]for(int i=0;i<4;i++){float2 e=float2(i&1,i>>1),q=(b+e+0.5)/size.zw;float3 c1=t1.SampleLevel(s,q,0).rgb;float g=dot(big?c1:tin(c1),float3(0.2126,0.7152,0.0722));"
"  float x=(e.x?f.x:1-f.x)*(e.y?f.y:1-f.y)*exp(-abs(g-y)*JK)+1e-5;r+=t2.SampleLevel(s,q,0).rgb*x;w+=x;}return r/w;}"
    // 12-21 (user: the map marker and its "5.30 km" ripple and break up with DLSS 5): the game's HUD is drawn over the picture after
    // everything else: inside, one flat colour; at its edge, a step from one colour to another (in brightness or in colour) within a pixel or two. The network takes it for
    // part of the world and gives it texture. ui1() is how much this pixel looks like that; uifind() keeps it a quarter the size, and ui() is
    // how much of the 20x20 pixels around looks like that: judged pixel by pixel, a letter whose inside is a little uneven (the camera
    // turning, a compressed picture) came out in stripes. DLSS 5 leaves those places as they are, moving or not. Only in the bands at the top and the bottom of the
    // screen, where HUDs live: in the middle, wires against the sky look just the same (tests: PKAPP_NR_UI=0 off, 2 shows it in red)
    "float lum(float2 uv){return dot(t0.SampleLevel(s,uv,0).rgb,float3(0.2126,0.7152,0.0722));}"
    "float ui1(float2 uv){float2 q=1/size.xy;float c=lum(uv),a=c,b=c;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){float l=lum(uv+float2(i,j)*q);a=min(a,l);b=max(b,l);}"
    " float3 m=t0.SampleLevel(s,uv,0).rgb;float h=0;[unroll]for(int r=0;r<8;r++){float2 z;sincos(r*0.785398,z.y,z.x);float3 e=max(abs(t0.SampleLevel(s,uv+z*UIR*q,0).rgb-m),abs(t0.SampleLevel(s,uv+z*UIR2*q,0).rgb-m));h=max(h,max(e.r,max(e.g,e.b)));}"
    " return (1-smoothstep(UIF0,UIF1,b-a))*smoothstep(UIH0,UIH1,h);}"
    "float band(float y){return max(1-smoothstep(UIT,UIT+0.03,y),smoothstep(UIB-0.03,UIB,y));}"
    // 12-23: the same as the greatest ui1() of its 16 pixels, with what they share read once and nothing looked at that cannot change it any more
    // (0.26 ms for every picture shown before: 4K 60 fps 4x with DLSS 5 fell from 239 to 200 on a 5080)
    "float4 uifind(V v):SV_Target{float u=0;[branch]if(band(v.uv.y)>0){int2 p=int2(round(v.uv*size.xy))-3,Q=int2(size.xy)-1;float3 C[36];float L[36];"
    " [unroll]for(int i=0;i<36;i++){C[i]=t0.Load(int3(clamp(p+int2(i%6,i/6),0,Q),0)).rgb;L[i]=dot(C[i],float3(0.2126,0.7152,0.0722));}"
    " [unroll]for(int n=0;n<16;n++){int k=(n&3)+1+((n>>2)+1)*6;float a=L[k],b=a;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){a=min(a,L[k+i+j*6]);b=max(b,L[k+i+j*6]);}float f=1-smoothstep(UIF0,UIF1,b-a);"
    "  [branch]if(f>u){float2 q=1/size.xy,uv=(p+int2(k%6,k/6)+0.5)*q;float h=0;[unroll]for(int r=0;r<8;r++){float2 z;sincos(r*0.785398,z.y,z.x);float3 e=max(abs(t0.SampleLevel(s,uv+z*UIR*q,0).rgb-C[k]),abs(t0.SampleLevel(s,uv+z*UIR2*q,0).rgb-C[k]));h=max(h,max(e.r,max(e.g,e.b)));}"
    "  u=max(u,f*smoothstep(UIH0,UIH1,h));}}}return u;}"
    // a picture in between has its HUD where the originals beside it have theirs (30 pixels around): the rest need not be looked at
    "float4 uinear(V v):SV_Target{float n=0;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){float2 o=v.uv+float2(i,j)*20/size.xy;n=max(n,max(t6.SampleLevel(s,o,0).r,t7.SampleLevel(s,o,0).r));}[branch]if(n<=0.006)return 0;return uifind(v);}"
    "float4 uisum(V v):SV_Target{float u=0;[unroll]for(int j=-2;j<=2;j++)[unroll]for(int i=-2;i<=2;i++)u+=t7.SampleLevel(s,v.uv+float2(i,j)*4/size.xy,0).r;return u/25;}"
    // the middle of a wide flat icon has no edge near it: what has HUD on both sides of it is HUD too
    "float ui(float2 uv){float2 q=12/size.xy;float u=t7.SampleLevel(s,uv,0).r;[unroll]for(int i=0;i<4;i++){float2 z=(i<2?float2(i,1-i):float2(1,i*2-5))*q;u=max(u,min(t7.SampleLevel(s,uv+z,0).r,t7.SampleLevel(s,uv-z,0).r));}return smoothstep(UID0,UID1,u);}"
    // the change put back as light. 12-22 (user, at night: "어두운 부분이 뭉개지고 흐린 느낌", and on a black screen the scene before stays as
    // stripes): the network's pictures have 256 steps of the way sRGB writes light, and what the screen shows at 8 of 255 is less than one
    // of them. Added colour by colour, one step off turned 8 into 0 or 11: dark leaves went flat grey, brown wood green with specks (Veyra
    // 2.2.6 keeps both, on the same recording). A dark colour now keeps its own colour and texture and only gets lighter or darker as the
    // whole pixel does (DK0..DK1, per colour), and what is nearly black stays as the game drew it (DY0..DY1; tests: PKAPP_NR_DARK="a b c d", 0 0 0 0 off)
    "float3 back(float3 o,float3 d){const float3 Y=float3(0.2126,0.7152,0.0722);float3 ol=pow(saturate(o),2.4),p=enc(ol),n=max(ol+dec(p+d)-dec(p),0);"
    " if(DK1>0){float yo=dot(ol,Y),r=clamp(dot(n,Y)/max(yo,1e-6),0.2,3);r=lerp(1,r,smoothstep(DY0,DY1,pow(yo,1/2.4)));n=lerp(ol*r,n,smoothstep(DK0,DK1,o));}"
    " return pow(n,1/2.4)-o;}"
    // 12-22 (user, at night: "색감이 너무 어두워졌다"): with its local light off (LocalToneStrength 0, 12-21) the network presses lights in a dark
    // scene down, the brighter the more: 208 of 255 came out as 140, a red lamp as grey. In daylight it does not. What is left of a light
    // falls along a straight line from PG0 up, so one number per picture says how much: glow() finds it from 96x54 places of the small
    // pictures and keeps it steady, mix() takes it back, and never makes a pixel brighter than the game drew it by that
    // (tests: PKAPP_NR_GLOW=0 off)
    // (glow1: one place per pixel, 128x64; its smallest mip is their average)
    "float2 glow1(V v):SV_Target{float3 o=tin(t1.SampleLevel(s,v.uv,0).rgb);float y=dot(o,float3(0.2126,0.7152,0.0722)),x=y-PG0;if(x<=0.04)return 0;float g=dot(back(o,t2.SampleLevel(s,v.uv,0).rgb),float3(0.2126,0.7152,0.0722))/y;return float2(-x*clamp(g,-0.6,0.3),x*x)*16;}"
    // the same from the first look alone (t2 its picture): the later ones press curls and shadows down too, and those are no lamps (12-29: hair went back to the game's own in patches)
    "float2 glow1f(V v):SV_Target{float3 o=tin(t1.SampleLevel(s,v.uv,0).rgb);float y=dot(o,float3(0.2126,0.7152,0.0722)),x=y-PG0;if(x<=0.04)return 0;float g=dot(back(o,t2.SampleLevel(s,v.uv,0).rgb-t1.SampleLevel(s,v.uv,0).rgb),float3(0.2126,0.7152,0.0722))/y;return float2(-x*clamp(g,-0.6,0.3),x*x)*16;}"
    "float glow(V v):SV_Target{float2 q=t1.SampleLevel(s,0.5,7).rg;return lerp(t0.Load(int3(0,0,0)).r,clamp(q.x/(q.y+0.0002),0,0.9),0.25);}"
    "float3 lift(float3 o,float3 d,float g){const float3 Y=float3(0.2126,0.7152,0.0722);float y=dot(o,Y),m=max(o.r,max(o.g,o.b)),z=max(dot(o+d,Y),1e-4),q=max(z,min(z/(1-g*max(max(y,0.85*m)-PG0,0)),y));"
    // a small lamp is pressed far more than its scene: that one goes back towards the game's own, and so does any bright mark that all but goes out
    " float c=(y-q)/(y+1e-4),w=max(0.85*smoothstep(0.4,0.65,m)*saturate((g-0.15)/0.3)*saturate(c/0.12),smoothstep(0.3,0.5,m)*(look.w>1.5?smoothstep(0.45,0.7,c):smoothstep(0.18,0.35,c)));return lerp((o+d)*q/z-o,0,w);}"
// 12-25 night (0.40 -> less at 4K): what mix() needs of the small pictures is worked out once on the small picture (pair(): the change and the
    // brightness beside it; lowb(): the soft change evened out), not for every pixel of the big one. The result is the same.
    "Texture2D pr:register(t9);"
    "float4 pair(V v):SV_Target{uint tw,th;t1.GetDimensions(tw,th);bool big=tw>size.z*1.5;float3 c1=t1.SampleLevel(s,v.uv,0).rgb;return float4(t2.SampleLevel(s,v.uv,0).rgb,dot(big?c1:tin(c1),float3(0.2126,0.7152,0.0722)));}"
    "float4 lowb(V v):SV_Target{float4 l4=0;float2 e=8/size.zw;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++)l4+=t0.SampleLevel(s,v.uv+float2(i,j)*e,0)*(2-abs(i))*(2-abs(j));return l4/16;}"
    "float3 grow2(float2 uv,float3 o){float2 p=uv*size.zw-0.5,f=frac(p),b=floor(p);float3 r=0;float w=0;float y=dot(o,float3(0.2126,0.7152,0.0722));"
    " [unroll]for(int i=0;i<4;i++){float2 e=float2(i&1,i>>1);float4 q=pr.Load(int3(clamp(b+e,0,size.zw-1),0));"
    "  float x=(e.x?f.x:1-f.x)*(e.y?f.y:1-f.y)*exp(-abs(q.a-y)*JK)+1e-5;r+=q.rgb*x;w+=x;}return r/w;}"
    // back() with what both calls share worked out before (o in light, and as sRGB writes it; dec() of the latter is o in light again)
    "float3 back2(float3 o,float3 ol,float3 p,float3 d){const float3 Y=float3(0.2126,0.7152,0.0722);float3 n=max(dec(p+d),0);"
    " if(DK1>0){float yo=dot(ol,Y),r=clamp(dot(n,Y)/max(yo,1e-6),0.2,3);r=lerp(1,r,smoothstep(DY0,DY1,pow(yo,1/2.4)));n=lerp(ol*r,n,smoothstep(DK0,DK1,o));}"
    " return pow(n,1/2.4)-o;}"
    // 12-30 (user: "우리것 보면 뭔가 누런 느낌 ... DLSS5 색감을 조절해줘"): measured beside Veyra 2.2.6 on the same moment: walls in the shade
    // were lifted by 6 L (there 1), and hair, faces and white cloth kept more of the game's yellow. Of what DLSS 5 brightens broadly in dark
    // places half stays (l: that change), the darker half of the picture is pressed a little, and yellow goes a little towards neutral at the
    // same brightness - not in strong colours (a yellow car, road lines). The same for every picture, so nothing moves by it. (tests: PKAPP_NR_REAL="up tone yellow")
    "float3 real(float3 x,float3 o,float l,float c){const float3 Y=float3(0.2126,0.7152,0.0722);float yo=dot(o,Y),y=max(dot(x,Y),0.02);"
    " x*=clamp(1-c*(1-RU)*(1-smoothstep(0.35,0.6,yo))*max(l,0)/y,0.5,1);y=dot(x,Y);x*=1-c*RT*smoothstep(0.04,0.14,y)*(1-smoothstep(0.42,0.68,y));"
    " y=dot(x,Y);float mx=max(x.r,max(x.g,x.b)),w=max(min(x.r,x.g)-x.b,0)*c*RY*(1-smoothstep(0.62,0.85,(mx-min(x.r,min(x.g,x.b)))/(mx+0.02)));"
    " x+=w*float3(-0.12,-0.32,1);return saturate(x*y/max(dot(x,Y),1e-3));}"
    // 01-01 (user: "진짜 같은 느낌으로", beside a clip that looks filmed by a phone): what makes a game look filmed is less the detail than the colour:
    // (on the whole picture, text too: left out where k is down, edges of roofs taken for text by ui() trailed a white band in the grey sky)
    // pale greens and blues, a grey sky that is not white, blacks a little up, a little warm, the corners a little darker. (pad.z 2: the "camera" look)
    // later the same day (user: "진짜 페라리 차량 하고 비슷하게"), measured beside nine photographs of real red FXX-Ks outdoors: paint is deep and clean in the
    // shade (53/7/10, 112/10/12) and bright in the sun (the middle of it 200 of 255), where this look had it grey and dull (93-140). So strong red (k)
    // and strong yellow (q) keep their colour, the grey mixed into the red goes (more in its shade, white reflections stay), and the sunlit side
    // stands out more from the shaded one. Photographs are also brighter in the middle (about 120, here 82): CM. (tests: PKAPP_NR_CAM="corners middle colour deep lift contrast shade")
    "float3 cam(float3 c,float2 u,float ev){const float3 Y=float3(0.2126,0.7152,0.0722);float y=dot(c,Y),mx=max(c.r,max(c.g,c.b))+1e-4,mn=min(c.r,min(c.g,c.b));"
    " float g=saturate((c.g-c.b)/mx*3)*saturate((c.g/(c.r+1e-4)-0.9)/0.12),b=saturate((c.b-c.r)/mx*3);"
    " float k=smoothstep(0.5,0.75,(c.r-max(c.g,c.b))/mx)*smoothstep(0.08,0.2,c.r),q=smoothstep(0.55,0.8,(min(c.r,c.g)-c.b)/mx)*(1-smoothstep(0.1,0.35,abs(c.r-c.g)/mx))*smoothstep(0.2,0.4,mx);"
    " float a=CS*(1-VD*g)*(1-0.3*b);a*=1-CG*(1-smoothstep(0.15,0.35,(mx-mn)/mx))*step(c.b,c.r);a+=(1-a)*max(k,0.7*q);float3 o=y+(c-y)*a+g*(mx-mn)*VS*float3(0.05,-0.011,-0.021);"
    " float n=0.012+0.6667*min(y,0.06)+0.9143*clamp(y-0.06,0,0.14)+clamp(y-0.2,0,0.25)+lerp(0.95,1,CW)*clamp(y-0.45,0,0.25)+lerp(0.85,1.08,CW)*clamp(y-0.7,0,0.18)+lerp(0.8,0.95,CW)*max(y-0.88,0);"
    // (how much the middle goes up is told by the brightness around, not by the pixel: the grain of a road got sharper and softer from picture to
    // picture, and with a curve that bends, all of the road got darker and lighter with it. ev: what is around less the pixel)
    " float ya=y+ev;n+=CM*smoothstep(0.17,0.42,ya)*(1-smoothstep(0.55,0.85,ya));o+=n-dot(o,Y);"
    " [branch]if(k>0){float R=o.r,t=k*(1-smoothstep(0.85,1,R));o.gb-=k*CD*(1-0.5*smoothstep(0.75,0.98,R))*min(o.g,o.b)*float2(1,0.85);o.r+=t*(CL*smoothstep(0.25,0.6,R)+CT*(R-0.66)*smoothstep(0.2,0.45,R));}"
    " u-=0.5;return saturate(o*lerp(float3(1.015,1,0.968),float3(0.99,1,1.02),CC)*(1-CV*dot(u,u)));}"
"float4 mix(V v):SV_Target{float3 o=t0.SampleLevel(s,v.uv,0).rgb,d=JB>0?grow2(v.uv,o):t2.SampleLevel(s,v.uv,0).rgb;float k=power;"
    " float4 l4=t6.SampleLevel(s,v.uv,0);float3 l=l4.rgb;" // evened out by lowb()
    " if(LIN){float3 so=saturate(o),ol=pow(so,2.4),p=ol<=0.0031308?12.92*ol:1.055*so-0.055;d=back2(o,ol,p,d);l=back2(o,ol,p,l);}else if(BLACK>0){float top=max(o.r,max(o.g,o.b));d=min(d,top);l=min(l,top);}"
    " if(GLOW>0){float g=t8.Load(int3(0,0,0)).r;d=lift(o,d,g);l=lift(o,l,g);}"
    // 12-23 (sparks on a dark screen came out hollow, their middle at half of what the game drew): a small mark much brighter than what is
    // around it (12 small pixels away) is a light, however dim, and is not pressed down. A dark place as such has nothing brighter in it and stays.
    " if(GLOW>0){const float3 Yl=float3(0.2126,0.7152,0.0722);float y=dot(o,Yl),c=1-dot(o+d,Yl)/(y+1e-4);[branch]if(c>0.12&&y>0.06){uint tw,th;t1.GetDimensions(tw,th);bool big=tw>size.z*1.5;float a=0;"
    "  [unroll]for(int i=0;i<8;i++){float2 z;sincos(i*0.785398,z.y,z.x);float3 n=t1.SampleLevel(s,v.uv+z*12/size.zw,0).rgb;a+=dot(big?n:tin(n),Yl);}"
    "  d*=1-smoothstep(0.12,0.3,c)*smoothstep(1.8,3,y/(a/8+0.02));}}"
    // 01-01 (a white cloudy sky came out grey, but white in a band around masts and wires): what is nearly white is not pressed darker
    // (SK0..SK1 of brightness; on with the camera look, otherwise off until decided, tests: PKAPP_NR_SKY="0.7 0.88")
    " if(SK1>0||pad.z>1.5){const float3 Yk=float3(0.2126,0.7152,0.0722);float h=1-smoothstep(SK1>0?SK0:0.6,SK1>0?SK1:0.85,dot(o,Yk));if(pad.z>1.5||dot(d,Yk)<0)d*=h;if(pad.z>1.5||dot(l,Yk)<0)l*=h;}" // (nor brighter with the camera look: a rim of white around roofs)
    " if(PURE>0)return float4(saturate(o+d*k),1);"
    " float m0=0;[branch]if(smooth>0)m0=max(skin(v.uv),smoothstep(0.35,0.65,l4.a))*smooth;" // what lies within skin (a bright spot, a shadow) belongs to it
    " float3 f=(d-l)*look.x*(1-0.9*m0);float fy=dot(f,float3(0.2126,0.7152,0.0722));d=l*look.y;float3 Y=float3(0.2126,0.7152,0.0722);float dl=dot(d,Y);d*=dl<0?1-0.55*m0:1;d+=f;"
    // the skin's own fine texture, taken down a little; edges (eyes, lips, outlines) stay
    " [branch]if(m0>0.02){float3 a=0;float w=0;[unroll]for(int q=0;q<8;q++){float2 z;sincos(q*0.785398,z.y,z.x);[unroll]for(int g=1;g<=2;g++){float3 n=t0.SampleLevel(s,v.uv+z*g*3/size.xy,0).rgb;float x=exp(-dot(n-o,n-o)*260);a+=n*x;w+=x;}}o=lerp(o,(a+o)/(w+1),0.7*m0);}"
    " d=lerp(d,dot(d,Y)*(o+0.02)/(dot(o,Y)+0.02),max(max(look.z,m0),0.85*smoothstep(0.4,0.7,dot(o,Y))));" // the same colour, lighter or darker
    " [branch]if(hud>0){float m=0;[unroll]for(int y=-1;y<=1;y++)[unroll]for(int x=-1;x<=1;x++)m+=t5.SampleLevel(s,v.uv+float2(x,y)*8/size.xy,0).r;float b=0;[unroll]for(int q=-2;q<=2;q++)[unroll]for(int p=-2;p<=2;p++)b+=t5.SampleLevel(s,v.uv+float2(p,q)*36/size.xy,0).r;"
    " float2 z=abs(v.uv-float2(0.5,0.54))/float2(0.22,0.42);float mid=1-smoothstep(0.85,1.1,max(z.x,z.y));" // the player in the middle is no HUD, however still it stands
    " k*=1-max(smoothstep(0.5,0.75,m/9),smoothstep(0.26,0.38,b/25))*(1-mid);}"
    " [branch]if(UI>0&&band(v.uv.y)>0){float u=ui(v.uv)*band(v.uv.y);if(UI>1)return float4(lerp(o,float3(1,0,0),u),1);"
    // 01-01 (user: "자동차 정면에서 돌 때 깜빡임"): stickers on a car were taken for the game's text in one picture and not in the next, and a patch of
    // brighter red came and went around them. With the camera look what is strong red or yellow paint is no place for text.
    " if(pad.z>1.5){float om=max(o.r,max(o.g,o.b))+0.01;u*=1-max(smoothstep(0.45,0.65,(o.r-max(o.g,o.b))/om)*smoothstep(0.06,0.15,o.r),smoothstep(0.5,0.75,(min(o.r,o.g)-o.b)/om)*smoothstep(0.15,0.3,om));}k*=1-u;}"
    " float ey=PX>0?dot(d,float3(0.2126,0.7152,0.0722)):fy;float3 ex=0;[branch]if(k>1){ex=ey*(o+0.02)/(dot(o,float3(0.2126,0.7152,0.0722))+0.02)*(1-smoothstep(PA,PB,abs(ey)));"
    " if(PX>1){float2 q=6/size.zw;float my=0;[unroll]for(int i=0;i<8;i++){float2 z;sincos(i*0.785398,z.y,z.x);my+=dot(t1.SampleLevel(s,v.uv+z*q,0).rgb,float3(0.2126,0.7152,0.0722));}my/=8;float cy=dot(o,float3(0.2126,0.7152,0.0722))-my;if(ey*cy<0)ex*=1-smoothstep(PF0,PF1,abs(cy));}"
    " else if(PF1>0){float2 q=4/size.zw;float mf=0;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++)mf=max(mf,length(flow.SampleLevel(s,v.uv+float2(i,j)*q,0)));ex*=1-smoothstep(PF0,PF1,mf);}}"
    // 12-21: above 100 only the fine detail goes further, as lighter or darker in the pixel's own colour, and not where it is large
    // (a moving shadow the network is late with); before, all of it doubled: shadows faded and turned greenish at 200
    // The network lights up shade so broadly that the shadow under a car went to the colour of the road, with only its outline left: the car floated.
    // With the camera look a large lift of what is dark is held back (small ones, its texture, pass): CH of brightness at most.
    // (CN: broad darkening held back on grey, and on tarmac painted red: that went from 102 to 76 where the grey beside it stayed, so the road in front
    // jumped with every patch driven over)
    " float hs=1;if(pad.z>1.5){float q=dot(d,Y),yo=dot(o,Y),om=max(o.r,max(o.g,o.b))+0.01,gv=smoothstep(0.08,0.3,(o.g-o.b)/om)*smoothstep(0.92,1.05,(o.g+0.005)/(o.r+0.005));"
    "  hs=lerp(1,1/(1+max(q,0)/lerp(CH,0.15,gv)),1-smoothstep(CH0,CH0+0.2,yo));if(CN>0)hs/=1+max(-q,0)/CN*max(1-smoothstep(0.15,0.3,(om-min(o.r,min(o.g,o.b)))/om),(1-smoothstep(0.5,0.65,(om-min(o.r,min(o.g,o.b)))/om))*step(max(o.g,o.b),o.r)*(1-smoothstep(0.16,0.28,(o.g-o.b)/om)))*smoothstep(0.15,0.3,yo);d*=hs;q*=hs;d=lerp(d,(o+0.01)*(1+q/(yo+0.01))-0.01-o,VK*gv);}" // (what is green: lit up more freely, and in its own green, the network has it brown)
    " float3 x=saturate(o+d*min(k,1)+ex*max(k-1,0));float yd=dot(x,Y);if(pad.z>0)x=real(x,o,dot(l,Y)*hs*look.y*min(k,1),min(pad.z,1)*saturate(k));if(pad.z>1.5){uint tw,th;t1.GetDimensions(tw,th);bool big=tw>size.z*1.5;float yo=dot(o,Y),ma=0,mw=0;"
    " [unroll]for(int j=0;j<16;j++){float2 z;sincos(j*2.39996,z.y,z.x);float3 n=t1.SampleLevel(s,v.uv+z*sqrt((j+0.5)/16)*CE/size.zw,0).rgb;float e=dot(big?n:tin(n),Y)-yo,g=exp(-e*e*CF);ma+=e*g;mw+=g;}x=cam(x,v.uv,ma/(mw+0.25));"
    // 01-01 afternoon (user: "도로까지 색감이 바꿨는데 다시 해줘"): roads, walls and stone - pale, from grey to a warm brown - keep the colour the game gave
    // them, and the brightness DLSS 5 left them with. Only paint, green and the sky take the look. (tests: PKAPP_NR_ROAD="how-much pale not-pale")
    " if(KR>0){float om=max(o.r,max(o.g,o.b))+0.01,w=KR*(1-smoothstep(KR0,KR1,(om-min(o.r,min(o.g,o.b)))/om))*smoothstep(-0.12,-0.04,(o.r-o.b)/om)*(1-smoothstep(1.02,1.1,(o.g+0.01)/(o.r+0.01)));x=lerp(x,saturate(o*(yd+0.01)/(yo+0.01)),w);}"
    // what a lens does to very bright spots (the sun on paint, white panels): a little of their light falls around them
    " [branch]if(CB>0){float3 a=0;[unroll]for(int i=0;i<16;i++){float2 z;sincos(i*2.39996,z.y,z.x);float3 n=t1.SampleLevel(s,v.uv+z*sqrt((i+0.5)/16)*CR*float2(size.w/size.z,1),0).rgb;a+=max((big?n:tin(n))-0.8,0);}a*=CB/16;x=1-(1-x)*(1-saturate(a));}}return float4(x,1);}";
static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *b = nullptr, *e = nullptr;
    static char gk[7][16] = {"0", "0.05", "9", "10", "3", "8", "10"}; // 12-20 night: off (the 8-bit pictures need it no more; it took much of the look away from them). 12-20 evening: way 10 with the motion picked per pixel (compared with Veyra 2.2.6: less of the picture before than it keeps, no grey block)
    static char mvb[16] = "0.03", mvs[16] = "1.5"; // 12-20 night tests: PKAPP_NR_MVB="b s": the change before taken from what was as bright as this pixel is now
    if (char e[40]; GetEnvironmentVariableA("PKAPP_NR_MVB", e, sizeof e)) sscanf(e, "%15s %15s", mvb, mvs);
    static char mvn[4][16] = {"0.08", "0.25", "24", "1"}; // where the nearest brightness begins and ends to be too far, how far out the ring is
    if (char e[60]; GetEnvironmentVariableA("PKAPP_NR_MVN", e, sizeof e)) sscanf(e, "%15s %15s %15s %15s", mvn[0], mvn[1], mvn[2], mvn[3]);
    static char mv0[16] = "0.06", mv1[16] = "0.2"; // "fast": how far the brightness may have moved for the change before to be kept (tests: PKAPP_NR_MV="a b")
    if (char e[40]; GetEnvironmentVariableA("PKAPP_NR_MV", e, sizeof e)) sscanf(e, "%15s %15s", mv0, mv1);
    static char lz[4] = "0"; // tests: PKAPP_NR_LZ=1 the Lanczos 2 reduction
    if (char e[8]; GetEnvironmentVariableA("PKAPP_NR_LZ", e, sizeof e)) lz[0] = e[0] == '1' ? '1' : '0';
    static char ui[4] = "1", uir[8] = "3", uir2[8] = "5", uif0[16] = "0.02", uif1[16] = "0.05", uih0[16] = "0.2", uih1[16] = "0.35", uit[16] = "0.13", uib[16] = "0.8", uid0[16] = "0.25", uid1[16] = "0.45"; // tests: PKAPP_NR_UI="mode r f0 f1 h0 h1 top bottom r2 d0 d1"
    if (char e[80]; GetEnvironmentVariableA("PKAPP_NR_UI", e, sizeof e)) sscanf(e, "%3s %7s %15s %15s %15s %15s %15s %15s %7s %15s %15s", ui, uir, uif0, uif1, uih0, uih1, uit, uib, uir2, uid0, uid1);
    static char dk0[12] = "0.03", dk1[12] = "0.14", dy0[12] = "0.015", dy1[12] = "0.06";
    if (char e[32]; GetEnvironmentVariableA("PKAPP_NR_DARK", e, sizeof e)) sscanf(e, "%11s %11s %11s %11s", dk0, dk1, dy0, dy1);
    static char glow[4] = "1", pg0[12] = "0.25";
    if (char e[24]; GetEnvironmentVariableA("PKAPP_NR_GLOW", e, sizeof e)) sscanf(e, "%3s %11s", glow, pg0);
    static char sk0[12] = "0.7", sk1[12] = "0";
    if (char e[32]; GetEnvironmentVariableA("PKAPP_NR_SKY", e, sizeof e)) sscanf(e, "%11s %11s", sk0, sk1);
    static char cv[12] = "0.2";
    static char cam[18][12] = {"0.085", "0.95", "0.65", "0.05", "0.9", "0.015", "0.7", "0.85", "0", "0.3", "1", "1", "0.85", "0.015", "1.2", "0.02", "6", "25"}; // middle, colour, deep, lift, contrast of red, shade, up to which brightness, grey of the road; of greens: paler, warmer, kept; white, cool, darker greys held back, glow and how far, how far around and how alike
    if (char e[240]; GetEnvironmentVariableA("PKAPP_NR_CAM", e, sizeof e)) sscanf(e, "%11s %11s %11s %11s %11s %11s %11s %11s %11s %11s %11s %11s %11s %11s %11s %11s %11s %11s %11s", cv, cam[0], cam[1], cam[2], cam[3], cam[4], cam[5], cam[6], cam[7], cam[8], cam[9], cam[10], cam[11], cam[12], cam[13], cam[14], cam[15], cam[16], cam[17]);
    static char kr[3][12] = {"1", "0.55", "0.7"};
    if (char e[48]; GetEnvironmentVariableA("PKAPP_NR_ROAD", e, sizeof e)) sscanf(e, "%11s %11s %11s", kr[0], kr[1], kr[2]);
    static char black[4] = "1";
    if (char e[8]; GetEnvironmentVariableA("PKAPP_NR_BLACK", e, sizeof e)) black[0] = e[0] == '0' ? '0' : '1';
    static char ru[12] = "0.45", rt[12] = "0.02", ry[12] = "0.08";
    if (char e[40]; GetEnvironmentVariableA("PKAPP_NR_REAL", e, sizeof e)) sscanf(e, "%11s %11s %11s", ru, rt, ry);
    static char pure[4] = "0"; // tests: PKAPP_NR_PURE=1 what the network changed, as it is
    if (char e[8]; GetEnvironmentVariableA("PKAPP_NR_PURE", e, sizeof e)) pure[0] = e[0] == '1' ? '1' : '0';
    static char lin[4] = "1"; // 12-20 night: on
    static char jb[4] = "1", jk[12] = "30";
    static const bool got_j = [] { char e[32]; if (GetEnvironmentVariableA("PKAPP_NR_JB", e, sizeof e)) sscanf(e, "%3s %11s", jb, jk); return true; }();
    (void)got_j;
    static char px[4] = "2", pa[12] = "0.06", pb[12] = "0.15", pf0[12] = "0.01", pf1[12] = "0.04"; // 12-21: above 100, only brightness, not large, not against the picture's own light and dark (tests: PKAPP_NR_PX="mode a b c d"; 1: c d are motion in pixels)
    static const bool got_p = [] { char e[48]; if (GetEnvironmentVariableA("PKAPP_NR_PX", e, sizeof e)) sscanf(e, "%3s %11s %11s %11s %11s", px, pa, pb, pf0, pf1); return true; }();
    (void)got_p;
    if (char e[8]; GetEnvironmentVariableA("PKAPP_NR_LIN", e, sizeof e)) lin[0] = e[0] == '1' ? '1' : '0';
    static char mr[8] = "1", mg[8] = "1"; // 12-20: how many grid cells around a pixel give their motion, and how far apart (tests: PKAPP_NR_MR="r g")
    static const bool got_m = [] { char e[32]; if (GetEnvironmentVariableA("PKAPP_NR_MR", e, sizeof e)) sscanf(e, "%7s %7s", mr, mg); return true; }();
    (void)got_m;
    static char bs1[12] = "8", bs2[12] = "20", be[12] = "0.12"; // 12-24: how far around a made picture's pixel its motion may come from (tests: PKAPP_NR_BS="a b")
    static const bool got_b = [] { char e[32]; if (GetEnvironmentVariableA("PKAPP_NR_BS", e, sizeof e)) sscanf(e, "%11s %11s %11s", bs1, bs2, be); return true; }();
    (void)got_b;
    static const bool got = [] { char e[96]; if (GetEnvironmentVariableA("PKAPP_NR_LAGK", e, sizeof e)) { int i = 0; for (char *t = strtok(e, " "); t && i < 7; t = strtok(nullptr, " ")) strncpy(gk[i++], t, 15); } return true; }();
    (void)got;
    const D3D_SHADER_MACRO defs[] = {{"GA0", gk[0]}, {"GA1", gk[1]}, {"GM0", gk[2]}, {"GM1", gk[3]}, {"GS", gk[4]}, {"GR", gk[5]}, {"GW", gk[6]}, {"BS1", bs1}, {"BS2", bs2}, {"BE", be}, {"MR", mr}, {"MG", mg}, {"LIN", lin}, {"CV", cv}, {"CM", cam[0]}, {"CS", cam[1]}, {"CD", cam[2]}, {"CL", cam[3]}, {"CT", cam[4]}, {"CH", cam[5]}, {"CH0", cam[6]}, {"CG", cam[7]}, {"VD", cam[8]}, {"VS", cam[9]}, {"VK", cam[10]}, {"CW", cam[11]}, {"CC", cam[12]}, {"CN", cam[13]}, {"CB", cam[14]}, {"CR", cam[15]}, {"CE", cam[16]}, {"CF", cam[17]}, {"KR", kr[0]}, {"KR0", kr[1]}, {"KR1", kr[2]}, {"SK0", sk0}, {"SK1", sk1}, {"MVN0", mvn[0]}, {"MVN1", mvn[1]}, {"MVN2", mvn[2]}, {"MVNC", mvn[3]}, {"MV0", mv0}, {"MV1", mv1}, {"MVB", mvb}, {"MVS", mvs}, {"PURE", pure}, {"RU", ru}, {"RT", rt}, {"RY", ry}, {"BLACK", black}, {"DK0", dk0}, {"DK1", dk1}, {"GLOW", glow}, {"PG0", pg0}, {"DY0", dy0}, {"DY1", dy1}, {"LZ", lz}, {"PX", px}, {"PA", pa}, {"PB", pb}, {"PF0", pf0}, {"PF1", pf1}, {"JB", jb}, {"JK", jk}, {"UI", ui}, {"UIR", uir}, {"UIR2", uir2}, {"UID0", uid0}, {"UID1", uid1}, {"UIF0", uif0}, {"UIF1", uif1}, {"UIH0", uih0}, {"UIH1", uih1}, {"UIT", uit}, {"UIB", uib}, {nullptr, nullptr}};
    if (FAILED(D3DCompile(src, sizeof src - 1, nullptr, defs, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &e))) logf("nr: %s", e ? (const char *)e->GetBufferPointer() : "shader");
    release(e);
    return b;
}
static const ShaderName shader_names[] = {{"vs", "vs_5_0"}, {"vs_hold", "vs_5_0"}, {"hold", "ps_5_0"}, {"cum", "ps_5_0"}, {"pace", "ps_5_0"}, {"low", "ps_5_0"}, {"lowb", "ps_5_0"}, {"pair", "ps_5_0"}, {"uifind", "ps_5_0"}, {"uinear", "ps_5_0"}, {"uisum", "ps_5_0"}, {"acc", "ps_5_0"}, {"later", "ps_5_0"}, {"slow", "ps_5_0"}, {"stack", "ps_5_0"}, {"mvs", "ps_5_0"}, {"btw", "ps_5_0"}, {"btw2", "ps_5_0"}, {"bsel", "ps_5_0"}, {"bfill", "ps_5_0"}, {"lone", "ps_5_0"}, {"move", "ps_5_0"}, {"down", "ps_5_0"}, {"motion", "ps_5_0"}, {"msel", "ps_5_0"}, {"mix", "ps_5_0"}, {"guard", "ps_5_0"}, {"glow", "ps_5_0"}, {"glow1", "ps_5_0"}, {"glow1f", "ps_5_0"}};
static ShaderSet shader_set(shader_names, compile);
void nr_prepare() { shader_set.start(); }
static bool shaders(ID3D11Device *d)
{
    if (made_on == d) return ps_mix != nullptr;
    made_on = d;
    shader_set.start();
    auto pixel = [&](const char *entry) {
        ID3D11PixelShader *p = nullptr;
        if (ID3DBlob *b = shader_set.get(entry)) { d->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &p); b->Release(); }
        return p;
    };
    if (ID3DBlob *b = shader_set.get("vs")) { d->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &vs); b->Release(); }
    if (ID3DBlob *b = shader_set.get("vs_hold")) { d->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &vs_hold); b->Release(); }
    ps_hold = pixel("hold");
    ps_cum = pixel("cum");
    ps_pace = pixel("pace");
    ps_low = pixel("low");
    ps_ui = pixel("uifind");
    ps_uinear = pixel("uinear");
    ps_uisum = pixel("uisum");
    ps_acc = pixel("acc");
    ps_mvs = pixel("mvs");
    ps_later = pixel("later");
    ps_slow = pixel("slow");
    ps_stack = pixel("stack");
    ps_btw = pixel("btw");
    ps_btw2 = pixel("btw2");
    ps_bsel = pixel("bsel");
    ps_bfill = pixel("bfill");
    ps_lone = pixel("lone");
    ps_move = pixel("move");
    ps_down = pixel("down");
    ps_motion = pixel("motion");
    ps_msel = pixel("msel");
    ps_mix = pixel("mix");
    ps_pair = pixel("pair");
    ps_lowb = pixel("lowb");
    ps_guard = pixel("guard");
    ps_glow = pixel("glow");
    ps_glow1 = pixel("glow1"), ps_glow1f = pixel("glow1f");
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    d->CreateSamplerState(&sd, &smp);
    D3D11_BUFFER_DESC b{64, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    d->CreateBuffer(&b, nullptr, &cb);
    return vs && vs_hold && ps_cum && ps_hold && ps_low && ps_ui && ps_uinear && ps_uisum && ps_acc && ps_mvs && ps_later && ps_slow && ps_stack && ps_btw && ps_btw2 && ps_bsel && ps_bfill && ps_lone && ps_move && ps_down && ps_motion && ps_mix && ps_pair && ps_lowb && smp && cb;
}
static bool shared(ID3D11Device *d, Shared &x, int w, int h, DXGI_FORMAT f)
{
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = td.ArraySize = 1;
    td.Format = f;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    IDXGIResource1 *r = nullptr;
    HANDLE n = nullptr;
    bool ok = SUCCEEDED(d->CreateTexture2D(&td, nullptr, &x.t)) && SUCCEEDED(d->CreateShaderResourceView(x.t, nullptr, &x.s)) && SUCCEEDED(d->CreateRenderTargetView(x.t, nullptr, &x.r)) &&
              SUCCEEDED(x.t->QueryInterface(IID_PPV_ARGS(&r))) && SUCCEEDED(r->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &n)) && SUCCEEDED(dev12->OpenSharedHandle(n, IID_PPV_ARGS(&x.d)));
    if (n) CloseHandle(n);
    release(r);
    return ok;
}
static void drop(Shared &x)
{
    release(x.d);
    release(x.r);
    release(x.s);
    release(x.t);
}
static ID3D12CommandQueue *work_queue; // tests (PKAPP_NR_ASYNC=1): the network's own (compute)
static ID3D12CommandAllocator *work_alloc[3];
static ID3D12GraphicsCommandList *work_list;
static void turn_over(ID3D12Resource *r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b, ID3D12GraphicsCommandList *to = nullptr)
{
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    (to ? to : list)->ResourceBarrier(1, &x);
}
static bool idle() // everything that was sent is done
{
    if (!queue || !fence12) return true;
    if (work_queue && value) work_queue->Wait(fence12, value), work_queue->Signal(fence12, ++value), queue->Wait(fence12, value);
    queue->Signal(fence12, ++value);
    for (ULONGLONG t = GetTickCount64(); fence12->GetCompletedValue() < value; Sleep(1))
        if (GetTickCount64() - t > 3000) return false;
    return true;
}
static void log_line(const char *m, int, int)
{
    if (strstr(m, "rror") || strstr(m, "dlssnr")) logf("nr: ngx %.*s", (int)std::min<size_t>(strcspn(m, "\r\n"), 220), m);
}
// ---- a runtime without NVIDIA's signature (the one that comes with Peussok) ----
// The driver's NGX only opens signed feature files, so such a file is opened here by Peussok itself: the file's own
// NVSDK_NGX_D3D12_* entries are called directly, and NGX itself only lends its parameter objects. The file asks which module
// called it (GetModuleFileNameW) and expects "nvngx.dll"; only that one import of that one file is answered differently.
typedef DWORD(WINAPI *ModuleName)(HMODULE, LPWSTR, DWORD);
static ModuleName real_name;
static HMODULE caller;
static bool direct;
static DWORD WINAPI snippet_name(HMODULE m, LPWSTR f, DWORD n)
{
    if (m && m == caller)
    {
        static const wchar_t name[] = L"nvngx.dll";
        const DWORD len = 9;
        if (!n) return 0;
        if (n <= len) { for (DWORD i = 0; i + 1 < n; i++) f[i] = name[i]; f[n - 1] = 0; SetLastError(ERROR_INSUFFICIENT_BUFFER); return n; }
        for (DWORD i = 0; i <= len; i++) f[i] = name[i];
        return len;
    }
    return real_name ? real_name(m, f, n) : 0;
}
// The place in m's import address table where the loader keeps fn (an import by name from KERNEL32 or an API set).
// PE layout: the import directory lists one descriptor per DLL; each has a lookup list (names) and, at the same index, the
// address list the loader filled in.
static void **import_slot(HMODULE m, const char *fn)
{
    BYTE *const base = reinterpret_cast<BYTE *>(m);
    auto at = [base](size_t rva) { return base + rva; };
    const auto *mz = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
    if (mz->e_magic != 0x5A4D) return nullptr; // "MZ"
    const auto *pe = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(at((size_t)mz->e_lfanew));
    if (pe->Signature != 0x00004550 || pe->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT) return nullptr; // "PE\0\0"
    const DWORD rva = pe->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    const DWORD size = pe->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size;
    if (rva == 0 || size < sizeof(IMAGE_IMPORT_DESCRIPTOR)) return nullptr;
    const auto *list = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(at(rva));
    const size_t count = size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
    for (size_t k = 0; k < count && list[k].Name != 0; k++)
    {
        const IMAGE_IMPORT_DESCRIPTOR &one = list[k];
        const char *lib = reinterpret_cast<const char *>(at(one.Name));
        const bool system = _stricmp(lib, "kernel32.dll") == 0 || _strnicmp(lib, "api-ms-", 7) == 0 || _strnicmp(lib, "ext-ms-", 7) == 0;
        if (!system || one.OriginalFirstThunk == 0 || one.FirstThunk == 0) continue;
        const ULONGLONG *lookup = reinterpret_cast<const ULONGLONG *>(at(one.OriginalFirstThunk));
        ULONGLONG *filled = reinterpret_cast<ULONGLONG *>(at(one.FirstThunk));
        for (size_t e = 0; lookup[e] != 0; e++)
        {
            if (lookup[e] >> 63) continue; // imported by number
            const char *name = reinterpret_cast<const char *>(at((size_t)(lookup[e] & 0x7fffffffu)) + sizeof(WORD)); // after the hint
            if (strcmp(name, fn) == 0) return reinterpret_cast<void **>(&filled[e]);
        }
    }
    return nullptr;
}
static std::string snippet_start(const std::wstring &file, const std::wstring &dir)
{
    const LONGLONG t0 = qpc();
    const bool same = ours_unchanged(file);
    logf("nr: the file %s (%.0f ms)", same ? "is the one that comes with Peussok" : "is changed: not opened", ms_of(qpc() - t0));
    if (!same) return "the DLSS 5 file is not the one that comes with Peussok: install Peussok again";
    static HMODULE nvapi = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); // kept: the file's own FreeLibrary must not unload it
    if (!nvapi) return "NVAPI";
    HMODULE m = LoadLibraryExW(file.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) { logf("nr: direct: LoadLibrary failed %lu", GetLastError()); return "the file could not be loaded"; }
    Result (*init)(unsigned long long, const wchar_t *, ID3D12Device *, int, const void *) = nullptr;
    auto get = [&](auto &f, const char *n) { f = reinterpret_cast<std::decay_t<decltype(f)>>(reinterpret_cast<void *>(GetProcAddress(m, n))); return f != nullptr; };
    decltype(ngx.create) create;
    decltype(ngx.eval) eval;
    decltype(ngx.drop) drop_f;
    if (!get(init, "NVSDK_NGX_D3D12_Init_Ext") || !get(create, "NVSDK_NGX_D3D12_CreateFeature") || !get(eval, "NVSDK_NGX_D3D12_EvaluateFeature") || !get(drop_f, "NVSDK_NGX_D3D12_ReleaseFeature"))
    {
        FreeLibrary(m);
        return "the file lacks NGX entries";
    }
    void **slot = import_slot(m, "GetModuleFileNameW");
    if (!slot) { FreeLibrary(m); return "the file has no GetModuleFileNameW import"; }
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&snippet_name), &caller);
    real_name = reinterpret_cast<ModuleName>(*slot);
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old)) { FreeLibrary(m); return "import table"; }
    InterlockedExchangePointer(slot, reinterpret_cast<void *>(&snippet_name));
    VirtualProtect(slot, sizeof(void *), old, &old);
    Result r = init(0x0876232Cull, dir.c_str(), dev12, 0x15, nullptr);
    logf("nr: direct: Init_Ext %08x (unsigned file, loaded by Peussok)", r);
    if (failed(r)) { char t[40]; snprintf(t, 40, "NGX Init_Ext %08x", r); return t; } // the module stays: the import slot points into Peussok
    ngx.create = create;
    ngx.eval = eval;
    ngx.drop = drop_f;
    direct = true;
    return "";
}
static bool ngx_up;
static std::string start_once(ID3D11Device *d, IDXGIAdapter1 *adapter, const std::wstring &data)
{
    CreateDirectoryW(data.c_str(), nullptr);
    if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev12)))) return "Direct3D 12";
    D3D12_COMMAND_QUEUE_DESC qd{};
    if (FAILED(dev12->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) return "queue";
    for (auto &a : alloc) if (FAILED(dev12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) return "allocator";
    if (FAILED(dev12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[0], nullptr, IID_PPV_ARGS(&list)))) return "list";
    list->Close();
    ID3D11Device5 *d5 = nullptr;
    HANDLE h = nullptr;
    bool ok = SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&d5))) && SUCCEEDED(d5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence11))) && SUCCEEDED(fence11->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &h)) && SUCCEEDED(dev12->OpenSharedHandle(h, IID_PPV_ARGS(&fence12)));
    if (h) CloseHandle(h);
    release(d5);
    if (!ok) return "shared fence";
    D3D12_QUERY_HEAP_DESC qh{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 6, 0};
    dev12->CreateQueryHeap(&qh, IID_PPV_ARGS(&queries));
    {
        wchar_t v[4] = L"";
        const bool off = !(GetEnvironmentVariableW(L"PKAPP_NR_ASYNC", v, 4) && v[0] == L'1'); // tests: 1 = a queue of its own (12-17, 5080: no difference, so the queue that is proven on RTX 30)
        D3D12_COMMAND_QUEUE_DESC wd{};
        wd.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
        bool fine = !off && SUCCEEDED(dev12->CreateCommandQueue(&wd, IID_PPV_ARGS(&work_queue)));
        for (auto &a : work_alloc) fine = fine && SUCCEEDED(dev12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&a)));
        fine = fine && SUCCEEDED(dev12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, work_alloc[0], nullptr, IID_PPV_ARGS(&work_list))) && SUCCEEDED(work_list->Close());
        if (!fine) { release(work_list); for (auto &a : work_alloc) release(a); release(work_queue); }
        logf("nr: the network works on %s", work_queue ? "a compute queue" : "the picture queue");
    }
    (work_queue ? work_queue : queue)->GetTimestampFrequency(&freq);
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = 48;
    rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    dev12->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&query_back));
    ngx.m = LoadLibraryW(core().c_str());
    auto get = [&](auto &f, const char *n) { f = ngx.m ? reinterpret_cast<std::decay_t<decltype(f)>>(reinterpret_cast<void *>(GetProcAddress(ngx.m, n))) : nullptr; return f != nullptr; };
    if (!get(ngx.init, "NVSDK_NGX_D3D12_Init_ProjectID") || !get(ngx.alloc, "NVSDK_NGX_D3D12_AllocateParameters") || !get(ngx.caps, "NVSDK_NGX_D3D12_GetCapabilityParameters") || !get(ngx.create, "NVSDK_NGX_D3D12_CreateFeature") || !get(ngx.eval, "NVSDK_NGX_D3D12_EvaluateFeature") ||
        !get(ngx.drop, "NVSDK_NGX_D3D12_ReleaseFeature"))
        return "the driver has no NGX";
    // 1.0.4: the NGX core of this process looks up its features once, when it is first started, and keeps what it found. Started here
    // with only the DLSS 5 folder it settled on the driver's own DLSS FG (refused on RTX 30), and DLSS FG could not be made afterwards.
    // So the DLSS FG folder of the engine is on the list as well, prepared for RTX 30 before (dlssg_ampere.cpp).
    static std::wstring dlssg_dir = dlssg_folder();
    dlssg_ampere_prepare(dlssg_dir);
    static const wchar_t *paths[2];
    paths[0] = folder.c_str();
    paths[1] = dlssg_dir.c_str();
    static Info info;
    info = {paths, GetFileAttributesW((dlssg_dir + L"\\nvngx_dlssg.dll").c_str()) != INVALID_FILE_ATTRIBUTES ? 2u : 1u, nullptr, {log_line, 1, false}};
    ngx_up = true; // it keeps what it was given
    Result r = ngx.init("5d0c7a3e-93f4-4b1e-a6f5-2f8f1f0e7b31", 0, "1.0", data.c_str(), dev12, 0x15, &info);
    if (failed(r)) { char t[40]; snprintf(t, 40, "NGX %08x", r); return t; }
    if (!nvidia_signed(nr_file())) // NGX would refuse it, and on RTX 20/30/40 it says DLSSNR is not available
    {
        std::string e = snippet_start(nr_file(), folder);
        if (!e.empty()) return e;
    }
    else
    {
        void *cap = nullptr;
        int can = 0;
        if (!failed(ngx.caps(&cap)) && cap) (*(Result(***)(void *, const char *, int *))cap)[GET_I](cap, "DLSSNR.Available", &can);
        if (!can) return "needs RTX 50 and a newer driver";
    }
    if (failed(ngx.alloc(&params)) || !params) return "NGX parameters";
    return "";
}
// 12-22 (1.2.0: DLSS FG first, DLSS 5 switched on later, or the benchmark, on RTX 50: "needs RTX 50 and a newer driver" until the next
// start). The NGX core looks its features up once, when it is first started, and the DLSS FG engine gives it its own folder only. So on
// a card that uses NVIDIA's signed DLSS 5 file the core is started here first, with both folders, and the device is kept for as long.
void nr_before_dlssg()
{
    AcquireSRWLockExclusive(&lock);
    static bool done;
    if (done || ngx_up) { ReleaseSRWLockExclusive(&lock); return; }
    IDXGIFactory4 *f = nullptr;
    IDXGIAdapter1 *ad = nullptr;
    CreateDXGIFactory1(IID_PPV_ARGS(&f));
    char v[32] = {};
    if (f && GetEnvironmentVariableA("PK_GPU_LUID", v, sizeof v) == 16)
    {
        char hi[9] = {};
        memcpy(hi, v, 8);
        LUID l;
        l.HighPart = (LONG)strtoul(hi, nullptr, 16);
        l.LowPart = (DWORD)strtoul(v + 8, nullptr, 16);
        f->EnumAdapterByLuid(l, IID_PPV_ARGS(&ad));
    }
    DXGI_ADAPTER_DESC1 ds{};
    if (f && !ad)
        for (UINT i = 0; f->EnumAdapters1(i, &ad) == S_OK; i++) { ad->GetDesc1(&ds); if (series_of(ds.Description) >= 50) break; release(ad); }
    if (ad) ad->GetDesc1(&ds);
    const std::wstring file = exe_dir() + L"\\nr-original\\nvngx_dlssnr.dll";
    if (ad && series_of(ds.Description) >= 50 && there(file) && nvidia_signed(file))
    {
        done = true;
        static ID3D12Device *dev; // kept: the core remembers it
        HMODULE m = LoadLibraryW(core().c_str());
        auto init = m ? reinterpret_cast<decltype(ngx.init)>(reinterpret_cast<void *>(GetProcAddress(m, "NVSDK_NGX_D3D12_Init_ProjectID"))) : nullptr;
        if (init && SUCCEEDED(D3D12CreateDevice(ad, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev))))
        {
            static std::wstring own = exe_dir() + L"\\nr-original", fg = dlssg_folder(), data = data_dir() + L"\\ngx";
            static const wchar_t *paths[2] = {own.c_str(), fg.c_str()};
            static Info info = {paths, 2u, nullptr, {log_line, 1, false}};
            CreateDirectoryW(data.c_str(), nullptr);
            const Result r = init("5d0c7a3e-93f4-4b1e-a6f5-2f8f1f0e7b31", 0, "1.0", data.c_str(), dev, 0x15, &info);
            logf("nr: NGX started before DLSS FG, with both folders (%08x)", r);
        }
    }
    release(ad);
    release(f);
    ReleaseSRWLockExclusive(&lock);
}
static std::string start(ID3D11Device *d, IDXGIAdapter1 *adapter)
{
    if (params) return "";
    static int tried = -1;
    static std::string failed_as = "could not be opened";
    if (tried == (int)choice || (ngx_up && !params)) return failed_as;
    tried = (int)choice;
    folder = nr_file().substr(0, nr_file().find_last_of(L"\\/"));
    static std::wstring data = data_dir() + L"\\ngx";
    failed_as = start_once(d, adapter, data);
    if (!failed_as.empty() && !ngx_up) // what was made is not kept: another file may be tried
    {
        params = nullptr;
        release(query_back);
        release(queries);
        release(fence12);
        release(fence11);
        release(work_list);
        for (auto &a : work_alloc) release(a);
        release(work_queue);
        release(list);
        for (auto &a : alloc) release(a);
        release(queue);
        release(dev12);
    }
    return failed_as;
}
// 12-31 (a PC game on the same card, memory nearly full): the network's own working memory (some 250 MB at 1080 lines) was moved to the
// PC's memory and read and written over PCIe at every picture: 13 GB/s each way, the network took 17 ms instead of 4 and the game went
// from 76 to 44 fps. It is made here instead, and marked as what goes last when the card is full. PKAPP_NR_MEM=0 (tests): made by the network.
static void first_in_memory(ID3D12Pageable *p)
{
    ID3D12Device1 *d1 = nullptr;
    if (!p || !dev12 || FAILED(dev12->QueryInterface(IID_PPV_ARGS(&d1)))) return;
    const D3D12_RESIDENCY_PRIORITY most = D3D12_RESIDENCY_PRIORITY_MAXIMUM;
    d1->SetResidencyPriority(1, &p, &most);
    d1->Release();
}
static void WINAPI net_alloc(D3D12_RESOURCE_DESC *desc, int state, D3D12_HEAP_PROPERTIES *heap, ID3D12Resource **out)
{
    *out = nullptr;
    const HRESULT hr = dev12->CreateCommittedResource(heap, D3D12_HEAP_FLAG_NONE, desc, (D3D12_RESOURCE_STATES)state, nullptr, IID_PPV_ARGS(out));
    if (SUCCEEDED(hr) && heap->Type == D3D12_HEAP_TYPE_DEFAULT) first_in_memory(*out);
    static const bool say = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) != 0;
    if (say || FAILED(hr)) logf("nr: memory of the network: %s %llux%u format %d heap %d: %.1f MB %08lx", desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? "buffer" : "picture", (unsigned long long)desc->Width, desc->Height, (int)desc->Format, (int)heap->Type, *out ? dev12->GetResourceAllocationInfo(0, 1, desc).SizeInBytes / 1048576.0 : 0, (unsigned long)hr);
}
static void WINAPI net_free(IUnknown *r) { if (r) r->Release(); }
static bool send()
{
    list->Close();
    ID3D12CommandList *l[1] = {list};
    queue->ExecuteCommandLists(1, l);
    return true;
}
void nr_close()
{
    AcquireSRWLockExclusive(&lock);
    ready = false;
    owed.on = false;
    if (!idle()) // still at work after 3 s: what it uses is left alone
    {
        logf("nr: the graphics card does not answer");
        for (auto &f : feature) f = nullptr;
        W = H = 0;
        ReleaseSRWLockExclusive(&lock);
        return;
    }
    for (auto &f : feature) if (f) { ngx.drop(f); f = nullptr; }
    drop(in);
    drop(mv);
    drop(still_mv);
    drop(cmask);
    for (Own *o : {&own_in, &own_mv, &cum[0], &cum[1], &cum[2], &prev_in, &guard_o, &bsel_o, &low_b, &pair_o, &glow_o[0], &glow_o[1], &glow_m, &ui_o}) { release(o->r); release(o->s); release(o->t); }
    for (Own &o : ui_k) { release(o.r); release(o.s); release(o.t); }
    share_on = false;
    for (auto &o : outs) drop(o);
    drop(small_in);
    drop(small_mv);
    release(later_o.r); release(later_o.s); release(later_o.t);
    for (Own *o : {&slow_o[0], &slow_o[1], &stack_o}) { release(o->r); release(o->s); release(o->t); }
    stack_on = slow_ok = false;
    release(down_heap);
    small_on = false;
    for (int i = 0; i <= KEYS; i++) { release(acc_r[i]); release(acc_s[i]); release(acc_t[i]); }
    for (int i = 0; i < KEYS; i++) { release(mvk_s[i]); release(mvk_t[i]); acc_ok[i] = false; }
    for (int i = 0; i < 2; i++) { release(net_r[i]); release(net_s[i]); release(net_t[i]); }
    net_ok = think_due = pending = false;
    release(low_r);
    release(low_s);
    release(low_t);
    for (int i = 0; i < 2; i++) { release(hold_r[i]); release(hold_s[i]); release(hold_t[i]); }
    release(depth);
    W = H = 0;
    took.clear();
    ReleaseSRWLockExclusive(&lock);
}
bool nr_ready(int w, int h) { return ready && w == W && h == H; }
static volatile LONG st_runs, st_inline, st_busy, st_late, st_btw_lock, st_btw_acc, st_wait_run, st_wait_btw; // 1.0.5: late: an original without DLSS 5 (card behind); btw_*: a made picture without it // pictures; the network looked at in nr_run itself (waited for); still at work when its result was taken
std::string nr_stats()
{
    char t[200];
    snprintf(t, 200, "nr: share=%ld/%ld net=%.2f runs=%ld inline=%ld busy=%ld late=%ld made-lock=%ld made-acc=%ld waited=%ld/%ld", InterlockedExchange(&st_age, 0), InterlockedExchange(&st_share, 0), nr_ms(), InterlockedExchange(&st_runs, 0), InterlockedExchange(&st_inline, 0), InterlockedExchange(&st_busy, 0), InterlockedExchange(&st_late, 0), InterlockedExchange(&st_btw_lock, 0), InterlockedExchange(&st_btw_acc, 0), InterlockedExchange(&st_wait_run, 0), InterlockedExchange(&st_wait_btw, 0));
    return t;
}
double nr_ms() { return ready ? took.get() : 0; }
// outs[0] -> small_in on the network's own command list, between the first look and the second.
static const float SMALLER = 2 / 3.f;
static bool down_ready()
{
    static bool tried;
    if (down_pso || tried) return down_pso != nullptr;
    tried = true;
    static const char cs[] = "cbuffer C:register(b0){float4 z;};Texture2D<float4> a:register(t0);RWTexture2D<unorm float4> o:register(u0);SamplerState s:register(s0);"
                             "[numthreads(8,8,1)]void cs(uint3 i:SV_DispatchThreadID){if(any(i.xy>=uint2(z.zw)))return;float2 u=(i.xy+0.5)*z.xy,k=z.xy*0.25;"
                             "o[i.xy]=(a.SampleLevel(s,u+float2(-k.x,-k.y),0)+a.SampleLevel(s,u+float2(k.x,-k.y),0)+a.SampleLevel(s,u+float2(-k.x,k.y),0)+a.SampleLevel(s,u+k,0))*0.25;}";
    ID3DBlob *code = nullptr, *sig = nullptr, *e = nullptr;
    D3D12_DESCRIPTOR_RANGE g[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 1}};
    D3D12_ROOT_PARAMETER p[2] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[0].Constants.Num32BitValues = 4;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[1].DescriptorTable.NumDescriptorRanges = 2;
    p[1].DescriptorTable.pDescriptorRanges = g;
    D3D12_STATIC_SAMPLER_DESC m = {};
    m.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    m.AddressU = m.AddressV = m.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    m.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_ROOT_SIGNATURE_DESC rs = {2, p, 1, &m, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    bool ok = SUCCEEDED(D3DCompile(cs, sizeof cs - 1, nullptr, nullptr, nullptr, "cs", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &e)) &&
              SUCCEEDED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &sig, nullptr)) &&
              SUCCEEDED(dev12->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&down_sig)));
    if (ok)
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = down_sig;
        pd.CS = {code->GetBufferPointer(), code->GetBufferSize()};
        ok = SUCCEEDED(dev12->CreateComputePipelineState(&pd, IID_PPV_ARGS(&down_pso)));
    }
    if (!ok) logf("nr: smaller looks: %s", e ? (const char *)e->GetBufferPointer() : "not set up");
    release(code); release(sig); release(e);
    return ok;
}
static bool down_views()
{
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(dev12->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&down_heap)))) return false;
    D3D12_CPU_DESCRIPTOR_HANDLE at = down_heap->GetCPUDescriptorHandleForHeapStart();
    dev12->CreateShaderResourceView(outs[0].d, nullptr, at);
    at.ptr += dev12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    dev12->CreateUnorderedAccessView(small_in.d, nullptr, nullptr, at);
    return true;
}
std::string nr_open(ID3D11Device *d, IDXGIAdapter1 *adapter, int w, int h, int lines, int style, int layers, int model, float light, bool alone)
{
    nr_close();
    if (nr_file().empty()) return "no runtime";
    DXGI_ADAPTER_DESC1 ad{};
    adapter->GetDesc1(&ad);
    if (ad.VendorId != 0x10de) return "NVIDIA only";
    if (const int sr = series_of(ad.Description); sr != series_now && !params && !ngx_up) // the file goes with the card; chosen before NGX starts
    {
        std::lock_guard<std::mutex> g(look);
        series_now = sr;
        looked = false;
    }
    AcquireSRWLockExclusive(&lock);
    std::string why = start(d, adapter);
    if (why.empty() && !shaders(d)) why = "shaders";
    nh = std::min(h, lines) & ~1;
    nw = (int)((int64_t)w * nh / h + 1) & ~1;
    // 12-20 night: the network gets and gives 8-bit pictures, as the pictures it was made for. With 16-bit ones it took whites for light
    // beyond white: white clothes turned grey and broke into patches where they moved, and what it kept of the picture before showed.
    // (tests: PKAPP_NR_FMT="in out": 0 8 bits, 1 10 bits, 2 16-bit float)
    static DXGI_FORMAT pic, pic_out;
    static const bool got_f = [] {
        int i = 0, o = 0;
        char e[16];
        if (GetEnvironmentVariableA("PKAPP_NR_FMT", e, sizeof e)) sscanf(e, "%d %d", &i, &o);
        const DXGI_FORMAT f[3] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT};
        pic = f[std::clamp(i, 0, 2)]; pic_out = f[std::clamp(o, 0, 2)];
        return true;
    }();
    (void)got_f;
    if (why.empty() && (!shared(d, in, nw, nh, pic) || !shared(d, mv, nw, nh, DXGI_FORMAT_R16G16_FLOAT) || !shared(d, still_mv, nw, nh, DXGI_FORMAT_R16G16_FLOAT))) why = "shared pictures"; still_clear = false;
    { char e[32]; if (GetEnvironmentVariableA("PKAPP_NR_CMASK", e, sizeof e)) sscanf(e, "%f %f", &cm_v, &cm_mode); }
    if (why.empty() && cm_v >= 0 && !shared(d, cmask, nw, nh, DXGI_FORMAT_R16_FLOAT)) why = "control mask";
    layers = std::min<int>(LAYERS, std::max(1, layers));
    static const float s2 = [] { char e[16]; return GetEnvironmentVariableA("PKAPP_NR_S2", e, sizeof e) ? (float)atof(e) : SMALLER; }();
    small_on = false;
    sh = (int)((float)nh * s2 + 1) & ~1;
    sw = (int)((int64_t)nw * sh / nh + 1) & ~1;
    if (why.empty() && layers > 1 && s2 < 1 && down_ready())
    {
        small_on = shared(d, small_in, sw, sh, pic_out) && shared(d, small_mv, sw, sh, DXGI_FORMAT_R16G16_FLOAT);
        if (!small_on) { drop(small_in); drop(small_mv); }
    }
    for (int i = 0; why.empty() && i < layers; i++)
        if (!shared(d, outs[i], small_on && i ? sw : nw, small_on && i ? sh : nh, pic_out)) why = "shared pictures";
    if (why.empty() && small_on && !down_views()) why = "smaller looks";
    layers_now = layers;
    for (int i = 0; why.empty() && i < 2; i++)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)w / 4;
        td.Height = (UINT)h / 4;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        std::vector<BYTE> zero((size_t)td.Width * td.Height * 2);
        D3D11_SUBRESOURCE_DATA sd{zero.data(), td.Width * 2, 0};
        if (FAILED(d->CreateTexture2D(&td, &sd, &hold_t[i])) || FAILED(d->CreateShaderResourceView(hold_t[i], nullptr, &hold_s[i])) || FAILED(d->CreateRenderTargetView(hold_t[i], nullptr, &hold_r[i]))) why = "mask";
    }
    if (why.empty())
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)w;
        td.Height = (UINT)h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8_UINT;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        D3D11_TEXTURE2D_DESC ld = td;
        ld.Width = (UINT)std::max(1, nw / 8);
        ld.Height = (UINT)std::max(1, nh / 8);
        ld.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        D3D11_TEXTURE2D_DESC ad = ld;
        ad.Width = (UINT)nw;
        ad.Height = (UINT)nh;
        // alone (12-31): no pictures are made between the originals: what is kept per original is one picture for all of them
        const int keys = alone ? 0 : KEYS;
        alone_on = alone;
        for (int i = 0; i <= keys; i++) if (FAILED(d->CreateTexture2D(&ad, nullptr, &acc_t[i])) || FAILED(d->CreateShaderResourceView(acc_t[i], nullptr, &acc_s[i])) || FAILED(d->CreateRenderTargetView(acc_t[i], nullptr, &acc_r[i]))) why = "mask";
        for (int i = 0; i < 2; i++) if (FAILED(d->CreateTexture2D(&ad, nullptr, &net_t[i])) || FAILED(d->CreateShaderResourceView(net_t[i], nullptr, &net_s[i])) || FAILED(d->CreateRenderTargetView(net_t[i], nullptr, &net_r[i]))) why = "mask";
        auto mine = [&](Own &o) { if (FAILED(d->CreateTexture2D(&ad, nullptr, &o.t)) || FAILED(d->CreateShaderResourceView(o.t, nullptr, &o.s)) || FAILED(d->CreateRenderTargetView(o.t, nullptr, &o.r))) why = "mask"; };
        // 12-22 (user: the shape of a picture long gone stays, frozen, over the ones after it; not in 1.1.8): CopyResource between two formats is
        // dropped without a word. Since the network's pictures have 8 bits (12-20), own_in -> in did nothing, so when it looks at every
        // second original it was given one old picture over and over; in -> prev_in did nothing either. Both have the network's format now.
        if (small_on) mine(later_o);
        for (Own *o : {&slow_o[0], &slow_o[1], &stack_o}) mine(*o);
        if (char e[48]; GetEnvironmentVariableA("PKAPP_NR_STK", e, sizeof e)) sscanf(e, "%f %f %f %f %f %f", &sk[0], &sk[1], &sk[2], &sk[3], &sk[4], &sk[5]);
        ad.Format = pic;
        if (!alone) mine(own_in); // alone: made when they are first needed (share)
        mine(prev_in);
        ad.Format = ld.Format;
        mine(guard_o);
        mine(pair_o);
        prev_ok = false;
        D3D11_TEXTURE2D_DESC sd = ad;
        ad.Width = (UINT)std::max(1, w / 4);
        ad.Height = (UINT)std::max(1, h / 4);
        ad.Format = DXGI_FORMAT_R8_UNORM;
        mine(ui_o);
        for (Own &o : ui_k) mine(o);
        ad = sd;
        ad.Width = ad.Height = 1;
        ad.Format = DXGI_FORMAT_R16_FLOAT;
        for (auto &o : glow_o) mine(o);
        {
            D3D11_TEXTURE2D_DESC gd = ad;
            gd.Width = 128; gd.Height = 64; gd.MipLevels = 8; gd.Format = DXGI_FORMAT_R16G16_FLOAT; gd.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
            if (FAILED(d->CreateTexture2D(&gd, nullptr, &glow_m.t)) || FAILED(d->CreateShaderResourceView(glow_m.t, nullptr, &glow_m.s)) || FAILED(d->CreateRenderTargetView(glow_m.t, nullptr, &glow_m.r))) why = "mask";
        }
        ad = sd;
        ad.Format = DXGI_FORMAT_R16G16_FLOAT;
        if (!alone) mine(own_mv);
        {
            const D3D11_TEXTURE2D_DESC whole = ad;
            ad.Width = (UINT)std::max(1, nw / 4);
            ad.Height = (UINT)std::max(1, nh / 4);
            mine(bsel_o);
            ad = whole;
        }
        {
            const D3D11_TEXTURE2D_DESC whole = ad;
            ad = ld;
            mine(low_b);
            ad = whole;
        }
        if (!alone) for (auto &o : cum) mine(o);
        for (int i = 0; i < std::max(1, keys); i++) if (FAILED(d->CreateTexture2D(&ad, nullptr, &mvk_t[i])) || FAILED(d->CreateShaderResourceView(mvk_t[i], nullptr, &mvk_s[i]))) why = "mask";
        if (alone && why.empty())
        {
            auto same = [](auto *&to, auto *from) { to = from; to->AddRef(); };
            for (int i = 1; i <= KEYS; i++) { same(acc_t[i], acc_t[0]); same(acc_s[i], acc_s[0]); same(acc_r[i], acc_r[0]); }
            for (int i = 1; i < KEYS; i++) { same(mvk_t[i], mvk_t[0]); same(mvk_s[i], mvk_s[0]); }
        }
        if (FAILED(d->CreateTexture2D(&ld, nullptr, &low_t)) || FAILED(d->CreateShaderResourceView(low_t, nullptr, &low_s)) || FAILED(d->CreateRenderTargetView(low_t, nullptr, &low_r))) why = "mask";
    }
    if (why.empty())
    {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = (UINT)nw;
        rd.Height = (UINT)nh;
        rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_R32_FLOAT;
        rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_CLEAR_VALUE cv{};
        cv.Format = DXGI_FORMAT_R32_FLOAT;
        cv.Color[0] = 0.5f; // a picture from a cable has no depth: the same everywhere
        if (char e[16]; GetEnvironmentVariableA("PKAPP_NR_DEPTH", e, sizeof e)) cv.Color[0] = (float)atof(e); // tests
        D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        ID3D12DescriptorHeap *heap = nullptr;
        if (FAILED(dev12->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv, IID_PPV_ARGS(&depth))) || FAILED(dev12->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) why = "depth";
        else
        {
            D3D12_CPU_DESCRIPTOR_HANDLE at = heap->GetCPUDescriptorHandleForHeapStart();
            dev12->CreateRenderTargetView(depth, nullptr, at);
            alloc[0]->Reset();
            list->Reset(alloc[0], nullptr);
            list->ClearRenderTargetView(at, cv.Color, 0, nullptr);
            turn_over(depth, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            auto ui = [](const char *n, unsigned v) { put(params, SET_UI, n, v); };
            auto fl = [](const char *n, float v) { put(params, SET_F, n, v); };
            for (const char *n : {"Width", "OutWidth", "DLSSNR.Width"}) ui(n, (unsigned)nw);
            for (const char *n : {"Height", "OutHeight", "DLSSNR.Height"}) ui(n, (unsigned)nh);
            ui("PerfQualityValue", 2);
            ui("CreationNodeMask", 1);
            ui("VisibilityNodeMask", 1);
            ui("DLSSNR.Enabled", 1);
            static const int preset_test = [] { char e[8]; return GetEnvironmentVariableA("PKAPP_NR_PRESET", e, sizeof e) ? atoi(e) : -1; }(); // tests
            // 12-25: the file holds two networks. 0 (its own choice) and 2: the small one, 1: the big one (4K on a 5080: 2.0 and 3.5 ms)
            const unsigned preset = preset_test >= 0 ? (unsigned)preset_test : model == 1 ? 1u : 0u;
            put(params, SET_I, "DLSSNR.Hint.Render.Preset", (int)preset); // a signed number: as an unsigned one the network does not see it
            logf("nr: preset %u", preset);
            if (GetEnvironmentVariableW(L"PKAPP_NR_SIZES", nullptr, 0)) // tests: every size said, nothing to scale
            {
                for (const char *n : {"DLSSNR.InputWidth", "DLSSNR.OutputWidth", "DLSSNR.Output.Width"}) ui(n, (unsigned)nw);
                for (const char *n : {"DLSSNR.InputHeight", "DLSSNR.OutputHeight", "DLSSNR.Output.Height"}) ui(n, (unsigned)nh);
                ui("DLSSNR.Upscaling", 0);
                fl("DLSSNR.Scale", 1);
                fl("DLSSNR.ScalingRatio", 1);
                ui("PerfQualityValue", 1);
            }
            ui("DLSSNR.Style", (unsigned)style);
            ui("DLSSNR.UseAutoMask", 1); // people are found by the network, so that their skin can be held back
            fl("DLSSNR.SkinStructureStrength", -1);
            ui("DLSSNR.UICorrection", 0);
            fl("DLSSNR.Intensity", 1);
            fl("DLSSNR.LocalStructureStrength", [] { char e[16]; return GetEnvironmentVariableA("PKAPP_NR_STRUCT", e, sizeof e) ? (float)atof(e) : 1.f; }()); // tests
            // 12-21 (user): 0. The network's own local light (1) pressed the background down but less right around a person: a pale veil
            // followed the player, worst when standing still (tests: PKAPP_NR_TONE)
            // 12-30: a setting (light). Since then the network sees the light as the video means it and its change is fitted to edges (LIN,
            // JB): next to no veil is left, and one look does as much as two and a half do without it, with less unrest.
            fl("DLSSNR.LocalToneStrength", [light] { char e[16]; return GetEnvironmentVariableA("PKAPP_NR_TONE", e, sizeof e) ? (float)atof(e) : light; }());
            vram_note("DLSS 5, before the network");
            static const bool mine_mem = [] { wchar_t e[4]; return !(GetEnvironmentVariableW(L"PKAPP_NR_MEM", e, 4) && e[0] == L'0'); }();
            if (mine_mem)
            {
                put(params, SET_VOID, "ResourceAllocCallback", (void *)net_alloc);
                put(params, SET_VOID, "ResourceReleaseCallback", (void *)net_free);
            }
            Result r = 1;
            for (int i = 0; i < layers && !failed(r); i++)
            {
                if (i == 1 && small_on)
                {
                    for (const char *n : {"Width", "OutWidth", "DLSSNR.Width"}) ui(n, (unsigned)sw);
                    for (const char *n : {"Height", "OutHeight", "DLSSNR.Height"}) ui(n, (unsigned)sh);
                }
                r = ngx.create(list, 18, params, &feature[i]);
            }
            send();
            if (!idle()) why = "the graphics card does not answer";
            else if (failed(r) || !feature[0]) { char t[40]; snprintf(t, 40, "NGX create %08x", r); why = t; }
        }
        release(heap);
    }
    logf("nr: %dx%d for %dx%d style %d layers %d (the later ones %dx%d) %s", nw, nh, w, h, style, layers, small_on ? sw : nw, small_on ? sh : nh, why.empty() ? "ready" : why.c_str());
    vram_note("DLSS 5 ready");
    if (why.empty())
    {
        W = w;
        H = h;
        for (auto &v : value_of) v = 0;
        ready = true;
    }
    ReleaseSRWLockExclusive(&lock);
    return why;
}
// 1.0.5 tests (PKAPP_NRPROF): graphics card time of each pass, every 30th picture (waited for, so only for measuring)
static struct
{
    bool on, now;
    int calls[2];
    ID3D11Query *dis, *ts[48];
    ID3D11PixelShader *ps[24];
    int n;
    double sum[25];
    int cnt[25];
} prof;
static int prof_index(ID3D11PixelShader *p)
{
    ID3D11PixelShader *all[] = {ps_down, ps_motion, ps_move, ps_hold, ps_low, ps_mix, ps_acc, ps_btw, ps_btw2, ps_bsel, ps_bfill, ps_ui, ps_uisum, ps_glow, ps_glow1, ps_msel, ps_guard, ps_lone, ps_slow, ps_stack, ps_pace, ps_cum, ps_pair, ps_lowb};
    if (p == ps_uinear) p = ps_ui;
    for (int i = 0; i < 23; i++) if (all[i] == p) return i;
    return 23;
}
static void prof_begin(ID3D11DeviceContext *c, int site) // 0 an original, 1 a made picture
{
    static int env = GetEnvironmentVariableW(L"PKAPP_NRPROF", nullptr, 0) ? 1 : 0;
    prof.now = false;
    if (!env || !made_on || ++prof.calls[site] % 30) return;
    if (!prof.dis)
    {
        D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        made_on->CreateQuery(&d, &prof.dis);
        d.Query = D3D11_QUERY_TIMESTAMP;
        for (auto &q : prof.ts) made_on->CreateQuery(&d, &q);
    }
    prof.n = 0;
    prof.now = true;
    c->Begin(prof.dis);
}
static void prof_end(ID3D11DeviceContext *c, const char *what)
{
    if (!prof.now) return;
    prof.now = false;
    c->End(prof.dis);
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    for (ULONGLONG t = GetTickCount64(); c->GetData(prof.dis, &dj, sizeof dj, 0) != S_OK;) if (GetTickCount64() - t > 500) return;
    if (dj.Disjoint || !dj.Frequency) return;
    for (int i = 0; i < prof.n; i++)
    {
        UINT64 a = 0, b = 0;
        while (c->GetData(prof.ts[2 * i], &a, sizeof a, 0) != S_OK) {}
        while (c->GetData(prof.ts[2 * i + 1], &b, sizeof b, 0) != S_OK) {}
        int k = prof_index(prof.ps[i]);
        prof.sum[k] += 1000.0 * (double)(b - a) / (double)dj.Frequency;
        prof.cnt[k]++;
    }
    static int said[2];
    if (++said[what[0] == 'm'] % 5 == 0)
    {
        static const char *names[] = {"down", "motion", "move", "hold", "low", "mix", "acc", "btw", "btw2", "bsel", "bfill", "ui", "uisum", "glow", "glow1", "msel", "guard", "lone", "slow", "stack", "pace", "cum", "pair", "lowb", "?"};
        std::string s = std::string("nrprof ") + what + ":";
        for (int k = 0; k < 24; k++) if (prof.cnt[k]) { char t[40]; snprintf(t, 40, " %s=%.3f", names[k], prof.sum[k] / prof.cnt[k]); s += t; prof.sum[k] = 0; prof.cnt[k] = 0; }
        logf("%s", s.c_str());
    }
}
// One full-screen pass.
static void draw_pass(ID3D11DeviceContext *c, ID3D11PixelShader *p, ID3D11RenderTargetView *to, int w, int h, std::initializer_list<ID3D11ShaderResourceView *> s)
{
    const bool timed = prof.now && prof.n < 24 && prof.ts[2 * prof.n + 1];
    if (timed) { prof.ps[prof.n] = p; c->End(prof.ts[2 * prof.n]); }
    ID3D11ShaderResourceView *none[10] = {};
    ID3D11RenderTargetView *nort = nullptr;
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(p == ps_hold ? vs_hold : vs, nullptr, 0);
    c->PSSetShader(p, nullptr, 0);
    c->PSSetConstantBuffers(0, 1, &cb);
    c->PSSetSamplers(0, 1, &smp);
    c->OMSetRenderTargets(1, &to, nullptr);
    c->PSSetShaderResources(0, (UINT)s.size(), s.begin());
    c->RSSetState(nullptr);
    c->RSSetViewports(1, &vp);
    c->Draw(3, 0);
    if (timed) c->End(prof.ts[2 * prof.n++ + 1]);
    c->OMSetRenderTargets(1, &nort, nullptr);
    c->PSSetShaderResources(0, 10, none);
}
// The change over the full picture (t0 full, t1 small or made, t2 the change, ... as mix() reads them).
static void mix_pass(ID3D11DeviceContext *c, ID3D11RenderTargetView *target, std::initializer_list<ID3D11ShaderResourceView *> in9)
{
    std::array<ID3D11ShaderResourceView *, 9> t;
    std::copy(in9.begin(), in9.end(), t.begin());
    draw_pass(c, ps_lowb, low_b.r, std::max(1, nw / 8), std::max(1, nh / 8), {t[6]});
    draw_pass(c, ps_pair, pair_o.r, nw, nh, {nullptr, t[1], t[2]});
    draw_pass(c, ps_mix, target, W, H, {t[0], t[1], t[2], t[3], t[4], t[5], low_b.s, t[7], t[8], pair_o.s});
}
static void find_glow(ID3D11DeviceContext *c, ID3D11ShaderResourceView *small, ID3D11ShaderResourceView *change, bool first = false)
{
    if ((small_on || stack_on) && !first) return; // collect() did it
    draw_pass(c, first && small_on ? ps_glow1f : ps_glow1, glow_m.r, 128, 64, {nullptr, small, change});
    c->GenerateMips(glow_m.s);
    draw_pass(c, ps_glow, glow_o[glow_turn ^ 1].r, 1, 1, {glow_o[glow_turn].s, glow_m.s});
    glow_turn ^= 1;
}
// 12-24 (user: "생성 지연 더 줄일 수 있는지"): with the network looking at the newer original while the first made picture was being
// made, that one was 6-7 ms later than without DLSS 5 (5080, 4K 30 fps 4x). The pictures nearest to the older original take its change
// alone; the newer one waits with everything ready (owed) until nr_settle().
bool nr_owes() { return owed.on; }
bool nr_between(ID3D11DeviceContext *c, ID3D11ShaderResourceView *made, ID3D11RenderTargetView *target, int a, int b, float f, bool hud, const NrLook &look)
{
    // 1.0.5 (12-02): the lock is also taken by an original's DLSS 5 (the capture side) for a few ms; a made picture that found it
    // taken went out without DLSS 5 (a colour jump at that picture). It waits for it now (not while DLSS 5 is set up: that is long).
    bool got = TryAcquireSRWLockExclusive(&lock);
    if (!got && ready) InterlockedIncrement(&st_wait_btw);
    for (LONGLONG until = qpc() + ticks_of(15.0); !got && ready && qpc() < until;) { Sleep(0); got = TryAcquireSRWLockExclusive(&lock); }
    if (!got) { InterlockedIncrement(&st_btw_lock); return false; }
    const bool lone = owed.on && owed.key == b;
    // the pictures before had the older change alone: the way from there to the newer one is shared by the ones left (all of it in one
    // picture was a step of 0.82 against 0.62-0.66 between the others)
    static int lone_b = -1; static float lone_f;
    if (lone) { lone_b = b; lone_f = f; }
    else if (lone_b == b && f <= lone_f) lone_b = -1; // another pair
    const float fw = !lone && lone_b == b ? std::min(1.f, std::max(0.f, (f - lone_f) / (1 - lone_f))) : f;
    bool ok = ready && acc_ok[a] && (acc_ok[b] || lone);
    if (ready && !ok) InterlockedIncrement(&st_btw_acc);
    if (ok)
    {
        static const bool no_fill = GetEnvironmentVariableW(L"PKAPP_NR_NOFILL", nullptr, 0) > 0; // tests
        static const bool old_btw = GetEnvironmentVariableW(L"PKAPP_NR_BTW_OLD", nullptr, 0) > 0; // tests: the made pictures' DLSS 5 without the check (before 12-12)
        struct { float w, h, pw, ph, power, hud, sx, sy, detail, tone, keep, f, smooth, pad[3]; } k = {(float)W, (float)H, (float)nw, (float)nh, look.power, hud ? 1.f : 0.f, 0, 0, look.detail, look.tone, look.keep, f, look.smooth, {old_btw ? 0.f : lone ? 2.f : 1.f, no_fill ? 1.f : 0.f, fw}};
        static const bool sel = [] { char e[4]; return !(GetEnvironmentVariableA("PKAPP_NR_BTW_SEL", e, sizeof e) && e[0] == '0'); }() && !old_btw;
        c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
        prof_begin(c, 1);
        if (sel && bsel_o.r && (!look.light || lone))
        {
            draw_pass(c, ps_bsel, bsel_o.r, std::max(1, nw / 4), std::max(1, nh / 4), {acc_s[a], made, acc_s[b], nullptr, mvk_s[b]});
            draw_pass(c, ps_btw2, guard_o.r, nw, nh, {acc_s[a], made, acc_s[b], nullptr, bsel_o.s, mvk_s[b]});
            draw_pass(c, ps_bfill, acc_r[KEYS], nw, nh, {guard_o.s, made});
        }
        else draw_pass(c, ps_btw, acc_r[KEYS], nw, nh, {acc_s[a], made, acc_s[b], nullptr, mvk_s[b]});
        draw_pass(c, ps_low, low_r, std::max(1, nw / 8), std::max(1, nh / 8), {nullptr, made, acc_s[KEYS]});
        draw_pass(c, ps_uinear, ui_o.r, std::max(1, W / 4), std::max(1, H / 4), {made, nullptr, nullptr, nullptr, nullptr, nullptr, ui_k[a].s, ui_k[b].s});
        draw_pass(c, ps_uisum, ui_k[KEYS].r, std::max(1, W / 4), std::max(1, H / 4), {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, ui_o.s});
        // 12-29: look.w was the place in time here, so a made picture gave dark hair back to the game where the originals did not: it flickered
        k.f = small_on || look.blend > 1.01f ? 2.f : 1.f;
        k.pad[2] = look.real; // mix alone reads it there
        c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
        mix_pass(c, target, {made, made, acc_s[KEYS], nullptr, mvk_s[b], hold_s[hold_turn], low_s, ui_k[KEYS].s, glow_o[glow_turn].s});
        prof_end(c, "made");
    }
    ReleaseSRWLockExclusive(&lock);
    return ok;
}
struct Cb { float w, h, pw, ph, power, hud, sx, sy, detail, tone, keep, blend, smooth, pad[3]; };
// The network looks at `in` (with the motion in mv). The D3D12 queue waits for the passes before it.
static Result think(ID3D11DeviceContext4 *c)
{
    think_due = false;
    ID3D12CommandQueue *const q = work_queue ? work_queue : queue; // shadows: the network's own queue where there is one
    ID3D12GraphicsCommandList *const l12 = work_queue ? work_list : list;
    ID3D12CommandAllocator *const al = work_queue ? work_alloc[turn] : alloc[turn];
    if (small_on)
    {
        Cb k = {(float)W, (float)H, (float)sw, (float)sh, 1, 0, (float)sw / (float)nw, (float)sh / (float)nh, 1, 1, 0, 1, 0, {0, 0, 0}};
        c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
        draw_pass(c, ps_mvs, small_mv.r, sw, sh, {nullptr, nullptr, nullptr, nullptr, mv.s});
    }
    if (!still_clear) { const float zero[4] = {}; c->ClearRenderTargetView(still_mv.r, zero); still_clear = true; }
    c->Signal(fence11, ++value);
    c->Flush();
    q->Wait(fence12, value);
    al->Reset();
    l12->Reset(al, nullptr);
    const D3D12_RESOURCE_STATES read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, common = D3D12_RESOURCE_STATE_COMMON, write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    turn_over(in.d, common, read, l12);
    turn_over(mv.d, common, read, l12);
    turn_over(still_mv.d, common, read, l12);
    if (cmask.d) turn_over(cmask.d, common, read, l12);
    for (int i = 0; i < layers_now; i++) turn_over(outs[i].d, common, write, l12);
    if (small_on) { turn_over(small_in.d, common, write, l12); turn_over(small_mv.d, common, read, l12); }
    put(params, SET_D3D12, "DLSSNR.Depth", (ID3D12Resource *)depth);
    put(params, SET_D3D12, "DLSSNR.MVec", (ID3D12Resource *)mv.d);
    auto ui = [](const char *n, unsigned v) { put(params, SET_UI, n, v); };
    ui("DLSSNR.Enabled", 1);
    static int rst = -1, twice; // tests: PKAPP_NR_RST=1 nothing of the pictures before; PKAPP_NR_TWICE=n the same picture n times more
    if (rst < 0) { char e[16]; rst = GetEnvironmentVariableA("PKAPP_NR_RST", e, 16) ? atoi(e) : 0; if (GetEnvironmentVariableA("PKAPP_NR_TWICE", e, 16)) twice = atoi(e); }
    ui("DLSSNR.Reset", think_reset || rst);
    static int dinv = -1, amask = 1;
    if (dinv < 0) { char e[16]; dinv = GetEnvironmentVariableA("PKAPP_NR_DINV", e, 16) ? atoi(e) : 0; if (GetEnvironmentVariableA("PKAPP_NR_AMASK", e, 16)) amask = atoi(e); }
    ui("DLSSNR.DepthInverted", (unsigned)dinv);
    // 1.0.5: the names as constants (they were built with 16 allocations per picture)
    static const char *const rects[4][4] = {{"DLSSNR.ColorSubrectBaseX", "DLSSNR.ColorSubrectBaseY", "DLSSNR.ColorSubrectWidth", "DLSSNR.ColorSubrectHeight"},
                                            {"DLSSNR.OutputSubrectBaseX", "DLSSNR.OutputSubrectBaseY", "DLSSNR.OutputSubrectWidth", "DLSSNR.OutputSubrectHeight"},
                                            {"DLSSNR.DepthSubrectBaseX", "DLSSNR.DepthSubrectBaseY", "DLSSNR.DepthSubrectWidth", "DLSSNR.DepthSubrectHeight"},
                                            {"DLSSNR.MVecSubrectBaseX", "DLSSNR.MVecSubrectBaseY", "DLSSNR.MVecSubrectWidth", "DLSSNR.MVecSubrectHeight"}};
    auto area = [&](int x, int y) {
        for (const auto &n : rects)
        {
            ui(n[0], 0);
            ui(n[1], 0);
            ui(n[2], (unsigned)x);
            ui(n[3], (unsigned)y);
        }
    };
    area(nw, nh);
    // 12-20 night: skin at 0 asks nothing of people, so the network looks for none (as the network is used elsewhere); the skin control
    // needs its own mask
    const bool skin_off = think_skin >= 0.999f;
    ui("DLSSNR.UseAutoMask", skin_off ? 0u : (unsigned)amask);
    if (cmask.d)
    {
        put(params, SET_D3D12, "DLSSNR.ControlMask", (ID3D12Resource *)cmask.d);
        ui("DLSSNR.MaskBlendMode", (unsigned)cm_mode);
        ui("DLSSNR.ControlMaskSubrectBaseX", 0); ui("DLSSNR.ControlMaskSubrectBaseY", 0); ui("DLSSNR.ControlMaskSubrectWidth", (unsigned)nw); ui("DLSSNR.ControlMaskSubrectHeight", (unsigned)nh);
    }
    put(params, SET_F, "DLSSNR.SkinStructureStrength", skin_off ? -1.f : think_skin);
    put(params, SET_F, "DLSSNR.MVecScaleX", 1.f);
    put(params, SET_F, "DLSSNR.MVecScaleY", 1.f);
    if (queries) l12->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)turn * 2);
    Result r = 1;
    int read_now = 0; // the first ones are read already
    for (int i = 0; i < layers_now && !failed(r); i++)
    {
        if (i) { turn_over(outs[i - 1].d, write, read, l12); read_now = i; }
        if (i == 1 && small_on)
        {
            const float z[4] = {1.f / (float)sw, 1.f / (float)sh, (float)sw, (float)sh};
            l12->SetDescriptorHeaps(1, &down_heap);
            l12->SetComputeRootSignature(down_sig);
            l12->SetPipelineState(down_pso);
            l12->SetComputeRoot32BitConstants(0, 4, z, 0);
            l12->SetComputeRootDescriptorTable(1, down_heap->GetGPUDescriptorHandleForHeapStart());
            l12->Dispatch((UINT)(sw + 7) / 8, (UINT)(sh + 7) / 8, 1);
            turn_over(small_in.d, write, read, l12);
            area(sw, sh);
            put(params, SET_D3D12, "DLSSNR.MVec", (ID3D12Resource *)small_mv.d);
        }
        put(params, SET_D3D12, "DLSSNR.Color", (ID3D12Resource *)(i == 1 && small_on ? small_in.d : i ? outs[i - 1].d : in.d));
        put(params, SET_D3D12, "DLSSNR.Output", (ID3D12Resource *)outs[i].d);
        r = ngx.eval(l12, feature[i], params, nullptr);
        if (!i)
            for (int n = 0; n < twice && !failed(r); n++) // nothing moved since: what it threw away in a fast turn is built up again
            {
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                b.UAV.pResource = outs[0].d;
                l12->ResourceBarrier(1, &b);
                ui("DLSSNR.Reset", 0);
                put(params, SET_D3D12, "DLSSNR.MVec", (ID3D12Resource *)still_mv.d);
                r = ngx.eval(l12, feature[0], params, nullptr);
            }
    }
    if (queries)
    {
        l12->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)turn * 2 + 1);
        l12->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)turn * 2, 2, query_back, (UINT64)turn * 16);
    }
    turn_over(in.d, read, common, l12);
    turn_over(mv.d, read, common, l12);
    turn_over(still_mv.d, read, common, l12);
    if (cmask.d) turn_over(cmask.d, read, common, l12);
    for (int i = 0; i < layers_now; i++) turn_over(outs[i].d, i < read_now ? read : write, common, l12);
    if (small_on) { turn_over(small_in.d, read_now ? read : write, common, l12); turn_over(small_mv.d, read, common, l12); }
    l12->Close();
    ID3D12CommandList *done[1] = {l12};
    q->ExecuteCommandLists(1, done);
    q->Signal(fence12, ++value);
    value_of[turn] = pending_value = value;
    turn = (turn + 1) % 3;
    if (value_of[turn] && freq && query_back) // the oldest one is done
    {
        UINT64 *t = nullptr;
        D3D12_RANGE a{(SIZE_T)turn * 16, (SIZE_T)turn * 16 + 16}, n{};
        if (fence12->GetCompletedValue() >= value_of[turn] && SUCCEEDED(query_back->Map(0, &a, (void **)&t)))
        {
            double ms = 1000.0 * (double)(t[turn * 2 + 1] - t[turn * 2]) / (double)freq;
            if (ms > 0 && ms < 200) took.add(ms);
            query_back->Unmap(0, &n);
        }
    }
    if (failed(r))
    {
        static int said;
        if (said++ < 5) logf("nr: evaluate %08x", r);
        ready = false;
    }
    else pending = true;
    return r;
}
// What it said: the change, steadied with the one before.
static void collect(ID3D11DeviceContext4 *c)
{
    pending = false;
    c->Wait(fence11, pending_value);
    ID3D11ShaderResourceView *last = outs[layers_now - 1].s, *first = small_on && layers_now == 2 ? small_in.s : outs[std::max(0, layers_now - 2)].s;
    Cb k = {(float)W, (float)H, (float)nw, (float)nh, 1, 0, 0, 0, 1, 1, 0, layers_now > 1 ? std::min(think_blend, 1.f) : 1.f, 0, {0, 0, later_colour}};
    if (small_on)
    {
        k.sx = 1.f / (float)sw, k.sy = 1.f / (float)sh, k.pad[0] = later_plain;
        c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
        draw_pass(c, ps_later, later_o.r, nw, nh, {nullptr, nullptr, last, nullptr, nullptr, outs[0].s, small_in.s, first});
        find_glow(c, in.s, outs[0].s, true);
        last = first = later_o.s;
        k.sx = k.sy = 0, k.blend = 1;
    }
    k.pad[0] = think_reset || !net_ok ? 0.f : think_steady;
    static const float swift = [] { char e[8]; return GetEnvironmentVariableA("PKAPP_NR_SWIFT", e, sizeof e) ? (float)atof(e) : 1.f; }(); // tests: 0 as before
    k.pad[1] = think_rest ? swift : 0.f;
    c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
    int to = net_turn ^ 1;
    draw_pass(c, ps_acc, net_r[to], nw, nh, {net_ok ? net_s[net_turn] : nullptr, in.s, last, nullptr, mv.s, nullptr, nullptr, first});
    net_turn = to;
    net_ok = true;
    stack_on = layers_now == 1 && (think_blend > 1.01f || sk[4] > 0);
    if (!stack_on) { slow_ok = false; return; }
    k.pad[0] = think_reset || !slow_ok ? 0.f : sk[0];
    k.pad[1] = sk[1];
    c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
    draw_pass(c, ps_slow, slow_o[slow_turn ^ 1].r, nw, nh, {slow_o[slow_turn].s, nullptr, net_s[net_turn], nullptr, mv.s});
    slow_turn ^= 1;
    slow_ok = true;
    k.pad[0] = std::max(0.f, think_blend - 1);
    k.smooth = sk[4];
    k.detail = sk[5];
    static const float lines_kept = [] { char e[8]; return GetEnvironmentVariableA("PKAPP_NR_KEEPLINE", e, sizeof e) ? (float)atof(e) : 1.f; }(); // tests: 0 as before
    k.tone = lines_kept;
    k.pad[1] = sk[2];
    k.pad[2] = sk[3];
    c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
    draw_pass(c, ps_stack, stack_o.r, nw, nh, {slow_o[slow_turn].s, in.s, net_s[net_turn]});
    find_glow(c, in.s, net_s[net_turn], true);
}
// What goes over the picture: the network's change, with the layers after the first laid on.
static ID3D11ShaderResourceView *said_s() { return stack_on ? stack_o.s : net_s[net_turn]; }
static ID3D11Texture2D *said_t() { return stack_on ? stack_o.t : net_t[net_turn]; }
void nr_think(ID3D11DeviceContext4 *c)
{
    if (!TryAcquireSRWLockExclusive(&lock)) return;
    if (ready && think_due && fence12->GetCompletedValue() >= value_of[turn]) think(c);
    ReleaseSRWLockExclusive(&lock);
}
// An original while the network is behind (look.every > 1), see cum above. Nothing is waited for, on the graphics card neither.
static bool own_make(ID3D11Device *d, Own &o, const D3D11_TEXTURE2D_DESC &td)
{
    if (o.r) return true;
    release(o.s); release(o.t);
    return SUCCEEDED(d->CreateTexture2D(&td, nullptr, &o.t)) && SUCCEEDED(d->CreateShaderResourceView(o.t, nullptr, &o.s)) && SUCCEEDED(d->CreateRenderTargetView(o.t, nullptr, &o.r));
}
static bool share(ID3D11DeviceContext4 *c, ID3D11ShaderResourceView *full, ID3D11ShaderResourceView *motion, int mw, int mh, ID3D11ShaderResourceView *hud, ID3D11RenderTargetView *target, const NrLook &look, int key)
{
    if (!cum[2].r)
    {
        ID3D11Device *d = nullptr;
        c->GetDevice(&d);
        D3D11_TEXTURE2D_DESC td{};
        prev_in.t->GetDesc(&td);
        bool ok = own_make(d, own_in, td);
        td.Format = DXGI_FORMAT_R16G16_FLOAT;
        ok = ok && own_make(d, own_mv, td);
        for (auto &o : cum) ok = ok && own_make(d, o, td);
        release(d);
        if (!ok) return false;
    }
    Cb k = {(float)W, (float)H, (float)nw, (float)nh, look.power, hud ? 1.f : 0.f, mw > 0 ? (float)nw / (float)mw : 0.f, mh > 0 ? (float)nh / (float)mh : 0.f, look.detail, look.tone, look.keep, small_on || look.blend > 1.01f ? 2.f : 1.f, look.smooth, {0, 0, look.real}};
    auto use = [&] { c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0); };
    if (!share_on) // from the ordinary way: what the network has is the picture before this one
    {
        if (think_due && fence12->GetCompletedValue() < value_of[turn]) return false;
        if (think_due && failed(think(c))) return false;
        if (pending) collect(c);
    }
    use();
    draw_pass(c, ps_down, own_in.r, nw, nh, {full});
    draw_pass(c, ps_motion, own_mv.r, nw, nh, {nullptr, nullptr, nullptr, nullptr, motion});
    c->CopyResource(mvk_t[key], own_mv.t);
    auto follow = [&](int &m) { draw_pass(c, ps_cum, cum[cum_x].r, nw, nh, {cum[m].s, nullptr, nullptr, nullptr, own_mv.s}); std::swap(m, cum_x); };
    if (!share_on)
    {
        cum_c = 0; cum_l = 1; cum_x = 2;
        c->CopyResource(cum[cum_c].t, own_mv.t);
        since = look.every;
        cum_new = false;
    }
    else
    {
        follow(cum_c);
        if (cum_new) { c->CopyResource(cum[cum_l].t, own_mv.t); cum_new = false; }
        else if (pending || think_due) follow(cum_l);
        if (pending && fence12->GetCompletedValue() >= pending_value) // its answer is there
        {
            collect(c);
            std::swap(cum_c, cum_l);
            use();
        }
    }
    share_on = true;
    InterlockedIncrement(&st_share);
    draw_pass(c, ps_move, acc_r[key], nw, nh, {said_s(), own_in.s, nullptr, nullptr, cum[cum_c].s});
    if (hud)
    {
        hold_turn ^= 1;
        ID3D11ShaderResourceView *none = nullptr;
        c->VSSetShaderResources(3, 1, &hud);
        draw_pass(c, ps_hold, hold_r[hold_turn], W / 4, H / 4, {hold_s[hold_turn ^ 1], nullptr, nullptr, hud});
        c->VSSetShaderResources(3, 1, &none);
    }
    acc_ok[key] = true;
    find_glow(c, own_in.s, acc_s[key]);
    draw_pass(c, ps_low, low_r, std::max(1, nw / 8), std::max(1, nh / 8), {nullptr, own_in.s, acc_s[key]});
    static int ui_n;
    if (!alone_on || ui_n++ % 2 == 0) // alone: the HUD's place hardly changes from one picture to the next
    {
    draw_pass(c, ps_ui, ui_o.r, std::max(1, W / 4), std::max(1, H / 4), {full});
    draw_pass(c, ps_uisum, ui_k[key].r, std::max(1, W / 4), std::max(1, H / 4), {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, ui_o.s});
    }
    mix_pass(c, target, {full, own_in.s, acc_s[key], nullptr, own_mv.s, hold_s[hold_turn], low_s, ui_k[key].s, glow_o[glow_turn].s});
    InterlockedIncrement(&st_runs);
    since++;
    if (think_due) // nobody came by to start it (nothing is made): now
    {
        if (fence12->GetCompletedValue() >= value_of[turn]) { think(c); InterlockedIncrement(&st_inline); }
    }
    else if (!pending && since >= look.every)
    {
        c->CopyResource(in.t, own_in.t);
        c->CopyResource(mv.t, cum[cum_c].t); // back to the picture it looked at last
        think_due = true;
        think_reset = false;
        think_skin = look.skin;
        think_steady = look.steady; think_rest = look.rest;
        think_blend = look.blend;
        cum_new = true;
        since = 0;
        InterlockedIncrement(&st_age);
    }
    return true;
}
// The second half of an original: the network's answer (waited for on the graphics card only) and the picture with it.
static bool settle(ID3D11DeviceContext4 *c)
{
    if (!owed.on) return false;
    owed.on = false;
    if (!ready || (think_due && failed(think(c))) || !pending) return false;
    const int key = owed.key;
    const NrLook &look = owed.look;
    prof_begin(c, 0);
    collect(c);
    c->CopyResource(acc_t[key], said_t());
    Cb k = {(float)W, (float)H, (float)nw, (float)nh, look.power, owed.hud ? 1.f : 0.f, 0, 0, look.detail, look.tone, look.keep, small_on || look.blend > 1.01f ? 2.f : 1.f, look.smooth, {0, 0, look.real}};
    c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
    if (owed.had && ps_guard && guard_o.r)
    {
        draw_pass(c, ps_guard, guard_o.r, nw, nh, {acc_s[key], in.s, nullptr, nullptr, mv.s, nullptr, nullptr, nullptr, prev_in.s});
        c->CopyResource(acc_t[key], guard_o.t);
    }
    find_glow(c, in.s, acc_s[key]);
    draw_pass(c, ps_low, low_r, std::max(1, nw / 8), std::max(1, nh / 8), {nullptr, in.s, acc_s[key]});
    mix_pass(c, owed.target, {owed.full, in.s, acc_s[key], nullptr, mv.s, hold_s[hold_turn], low_s, ui_k[key].s, glow_o[glow_turn].s});
    acc_ok[key] = true;
    prof_end(c, "original");
    return true;
}
bool nr_settle(ID3D11DeviceContext4 *c)
{
    AcquireSRWLockExclusive(&lock);
    const bool ok = settle(c);
    ReleaseSRWLockExclusive(&lock);
    return ok;
}
// 01-01 (user, Forza over the overlay: "움직임이 빠를 때 잔상"): while the network rests, the change of a picture or two ago follows the motion.
// Turning at speed that left shapes: a railing's on the pavement behind it, bright patches where the road came in at the edge. So it rests only
// while little moves (a garage, a menu): the motion of 16x9 places, read back a picture or two later without waiting for the card.
static ID3D11Texture2D *pace_t, *pace_back[6];
static ID3D11RenderTargetView *pace_r;
static bool quick(ID3D11DeviceContext4 *c, ID3D11ShaderResourceView *motion, int mw)
{
    static float from = -1, to = 1.2f; // pixels of 1280 a picture (tests: PKAPP_NR_PACE="from to", 0: rests whatever moves)
    if (from < 0) { from = 2.5f; char e[32]; if (GetEnvironmentVariableA("PKAPP_NR_PACE", e, sizeof e)) sscanf(e, "%f %f", &from, &to); }
    static bool told; if (!told) { told = true; logf("nr: pace from %.1f to %.1f shader %d", from, to, ps_pace != nullptr); }
    if (from <= 0 || !ps_pace || mw <= 0) return false;
    static ID3D11Device *own;
    ID3D11Device *d = nullptr;
    c->GetDevice(&d);
    static int at, filled;
    static bool on;
    static ULONGLONG calm;
    if (d != own)
    {
        release(pace_r); release(pace_t);
        for (auto &b : pace_back) release(b);
        D3D11_TEXTURE2D_DESC td = {16, 9, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
        bool ok = SUCCEEDED(d->CreateTexture2D(&td, nullptr, &pace_t)) && SUCCEEDED(d->CreateRenderTargetView(pace_t, nullptr, &pace_r));
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto &b : pace_back) ok = ok && SUCCEEDED(d->CreateTexture2D(&td, nullptr, &b));
        own = ok ? d : nullptr;
        filled = 0; on = false;
        if (!ok) { release(d); return false; }
    }
    release(d);
    Cb k = {16, 9, 16, 9, 1, 0, 1280.f / (float)mw, 0, 1, 1, 0, 1, 0, {0, 0, 0}};
    c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
    draw_pass(c, ps_pace, pace_r, 16, 9, {nullptr, nullptr, nullptr, nullptr, motion});
    c->CopyResource(pace_back[at], pace_t);
    at = (at + 1) % 6;
    if (filled < 5) { filled++; return on; }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(c->Map(pace_back[at], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) return on;
    float v[144];
    for (int y = 0; y < 9; y++) memcpy(v + y * 16, (char *)m.pData + y * m.RowPitch, 64);
    c->Unmap(pace_back[at], 0);
    std::nth_element(v, v + 108, v + 144); // a quarter of the picture moves at least this much
    const float p = v[108];
    static const bool say = GetEnvironmentVariableW(L"PKAPP_NR_PACELOG", nullptr, 0) > 0;
    if (say) { logf("nr: pace %.2f %d", p, (int)on); }
    const ULONGLONG t = GetTickCount64();
    if (p > to) calm = t;
    const bool was = on;
    if (p >= from) on = true;
    else if (on && t - calm > 700) on = false;
    if (on != was) InterlockedIncrement(&st_pace);
    return on;
}
bool nr_run(ID3D11DeviceContext4 *c, ID3D11ShaderResourceView *full, ID3D11ShaderResourceView *motion, int mw, int mh, ID3D11ShaderResourceView *hud, ID3D11RenderTargetView *target, bool reset, const NrLook &asked, int key, bool later)
{
    if (!TryAcquireSRWLockExclusive(&lock)) return false; // being set up
    NrLook look = asked;
    if (look.rest && look.every > 1 && ready && motion && quick(c, motion, mw)) look.every = 1;
    owed.on = false;
    acc_ok[key] = false;
    prof_begin(c, 0);
    if (ready && net_ok && !reset && motion && (look.every > 1 || (share_on && !cum_new)) && share(c, full, motion, mw, mh, hud, target, look, key))
    {
        prof_end(c, "original");
        ReleaseSRWLockExclusive(&lock);
        return true;
    }
    share_on = false;
    // 1.0.5 (12-02): three under way (the card cannot keep up): it waits a little instead of leaving this original without DLSS 5.
    // Skipped, the original and the made pictures on both sides of it went out without DLSS 5 while the rest had it: the colours
    // jumped and came back, now and then, with the same settings (whenever the game made the card busier).
    if (ready && fence12->GetCompletedValue() < value_of[turn] && InterlockedIncrement(&st_wait_run))
        for (LONGLONG until = qpc() + ticks_of(12.0); fence12->GetCompletedValue() < value_of[turn] && qpc() < until;) Sleep(0);
    bool ok = ready && fence12->GetCompletedValue() >= value_of[turn];
    if (ready && !ok) InterlockedIncrement(&st_late);
    if (ok && think_due) { think(c); InterlockedIncrement(&st_inline); } // the picture before was never looked at: now, or the motion would skip one
    if (ok && pending && fence12->GetCompletedValue() < pending_value) InterlockedIncrement(&st_busy);
    if (ok && pending) collect(c);
    if (ok) InterlockedIncrement(&st_runs);
    ok = ok && ready;
    if (ok)
    {
        static const bool old_move = GetEnvironmentVariableW(L"PKAPP_NR_MOVE_EDGE", nullptr, 0) == 0; // tests: PKAPP_NR_MOVE_EDGE=1, "fast" DLSS 5 with the edge test (12-12, not shown to help yet: off); pad.x is read only by move here
        Cb k = {(float)W, (float)H, (float)nw, (float)nh, look.power, hud ? 1.f : 0.f, mw > 0 ? (float)nw / (float)mw : 0.f, mh > 0 ? (float)nh / (float)mh : 0.f, look.detail, look.tone, look.keep, small_on || look.blend > 1.01f ? 2.f : 1.f, look.smooth, {old_move ? 0.f : 1.f, 0, look.real}};
        static const float mvk = [] { char e[16]; return GetEnvironmentVariableA("PKAPP_NR_MVK", e, sizeof e) ? (float)atof(e) : 1.f; }(); // 12-20 tests: the motion given to DLSS 5 times this (0 none, -1 turned)
        k.sx *= mvk; k.sy *= mvk;
        static const float movk = [] { char e[16]; return GetEnvironmentVariableA("PKAPP_NR_MOVK", e, sizeof e) ? (float)atof(e) : 1.f; }(); // 12-20 tests: "fast" DLSS 5 alone
        k.pad[1] = movk;
        c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
        static const bool lag_on = [] { wchar_t e[4]; return !(GetEnvironmentVariableW(L"PKAPP_NR_LAG", e, 4) && e[0] == L'0'); }(); // tests: 0 off
        const bool had = prev_ok && !reset && motion && lag_on;
        static const bool prev_on = [] { wchar_t e[4]; return !(GetEnvironmentVariableW(L"PKAPP_NR_PREV", e, 4) && e[0] == L'0'); }(); // tests: 0 as 1.2.0 was (nothing in it)
        if (prev_on) c->CopyResource(prev_in.t, in.t); // the original before, small (what the network was given last)
        draw_pass(c, ps_down, in.r, nw, nh, {full});
        prev_ok = true;
        static const float msel = [] { char e[16]; return GetEnvironmentVariableA("PKAPP_NR_MSEL", e, sizeof e) ? (float)atof(e) : 0.02f; }(); // 12-20: the tie margin (tests: PKAPP_NR_MSEL, -1 off)
        if (motion && msel >= 0 && ps_msel && had) { Cb k2 = k; k2.pad[2] = msel; c->UpdateSubresource(cb, 0, nullptr, &k2, 0, 0); draw_pass(c, ps_msel, mv.r, nw, nh, {prev_in.s, in.s, nullptr, nullptr, motion}); c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0); }
        else if (motion) draw_pass(c, ps_motion, mv.r, nw, nh, {nullptr, nullptr, nullptr, nullptr, motion});
        else { const float zero[4] = {}; c->ClearRenderTargetView(mv.r, zero); }
        if (cmask.r && cm_v <= 1) { const float v4[4] = {cm_v, cm_v, cm_v, cm_v}; c->ClearRenderTargetView(cmask.r, v4); }
        c->CopyResource(mvk_t[key], mv.t);
        think_due = true;
        think_reset = reset || !motion;
        think_skin = look.skin;
        think_steady = look.steady; think_rest = look.rest;
        think_blend = look.blend;
        if (look.fast && net_ok && !think_reset) draw_pass(c, ps_move, acc_r[key], nw, nh, {said_s(), in.s, nullptr, nullptr, mv.s});
        else if (later && !think_reset && net_ok) // the first half: nr_settle() does the rest
        {
            draw_pass(c, ps_lone, acc_r[key], nw, nh, {nullptr, in.s});
            if (hud)
            {
                hold_turn ^= 1;
                ID3D11ShaderResourceView *none = nullptr;
                c->VSSetShaderResources(3, 1, &hud);
                draw_pass(c, ps_hold, hold_r[hold_turn], W / 4, H / 4, {hold_s[hold_turn ^ 1], nullptr, nullptr, hud});
                c->VSSetShaderResources(3, 1, &none);
            }
            draw_pass(c, ps_ui, ui_o.r, std::max(1, W / 4), std::max(1, H / 4), {full});
            draw_pass(c, ps_uisum, ui_k[key].r, std::max(1, W / 4), std::max(1, H / 4), {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, ui_o.s});
            owed = {true, had, hud != nullptr, key, full, target, look};
            prof_end(c, "original");
            ReleaseSRWLockExclusive(&lock);
            return true;
        }
        else // waited for
        {
            if (!failed(think(c)) && pending)
            {
                collect(c);
                c->CopyResource(acc_t[key], said_t());
                c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
            }
            else ok = false;
        }
        if (ok)
        {
            if (hud)
            {
                hold_turn ^= 1;
                ID3D11ShaderResourceView *none = nullptr;
                c->VSSetShaderResources(3, 1, &hud);
                draw_pass(c, ps_hold, hold_r[hold_turn], W / 4, H / 4, {hold_s[hold_turn ^ 1], nullptr, nullptr, hud});
                c->VSSetShaderResources(3, 1, &none);
            }
            acc_ok[key] = true;
            if (had && ps_guard && guard_o.r)
            {
                draw_pass(c, ps_guard, guard_o.r, nw, nh, {acc_s[key], in.s, nullptr, nullptr, mv.s, nullptr, nullptr, nullptr, prev_in.s});
                c->CopyResource(acc_t[key], guard_o.t);
            }
            find_glow(c, in.s, acc_s[key]);
            draw_pass(c, ps_low, low_r, std::max(1, nw / 8), std::max(1, nh / 8), {nullptr, in.s, acc_s[key]});
            draw_pass(c, ps_ui, ui_o.r, std::max(1, W / 4), std::max(1, H / 4), {full});
            draw_pass(c, ps_uisum, ui_k[key].r, std::max(1, W / 4), std::max(1, H / 4), {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, ui_o.s});
            mix_pass(c, target, {full, in.s, acc_s[key], nullptr, mv.s, hold_s[hold_turn], low_s, ui_k[key].s, glow_o[glow_turn].s});
        }
    }
    prof_end(c, "original");
    ReleaseSRWLockExclusive(&lock);
    return ok;
}
