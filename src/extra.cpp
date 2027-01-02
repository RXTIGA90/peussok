// SPDX-License-Identifier: GPL-3.0-only
#include "extra.h"
#include "base.h"
#include <algorithm>
#include <string>
#include <cstdio>
#include <d3dcompiler.h>

enum { LEVELS = 5 };
struct Tex { ID3D11Texture2D *t; ID3D11ShaderResourceView *s; ID3D11UnorderedAccessView *u; };
static Tex still[3], before, calm, trust, state;
static bool before_ok;
static ID3D11ComputeShader *cs_still, *cs_wide;
static Tex pyr[2][LEVELS], vec[LEVELS], tmp[LEVELS], past[LEVELS], dense, vec2[LEVELS], past2[LEVELS], dense2, fix_motion, fix_raw, fix_weight;
static int rw, rh;
static int lw[LEVELS], lh[LEVELS], gw[LEVELS], gh[LEVELS], W, H, turn, have;
static bool flow_ok, flow2_ok;
static ID3D11ComputeShader *cs_down0, *cs_down, *cs_coarse, *cs_match, *cs_median, *cs_dense, *cs_solve, *cs_solve_strong, *cs_soft, *cs_calm, *cs_trust, *cs_judge, *cs_wipe, *cs_coarse_q, *cs_match_q, *cs_reach, *cs_medoid, *cs_coarse_par, *cs_reach_wide, *cs_reach_par, *cs_coarse_par_q;
static Tex glob, glob2, reach_best; // reach_best: 12-09 night, the best of the wide search of each block (x, y, cost)
static int reach_level = 2; // 12-08: the level of the wide search (-1: none)
static ID3D11VertexShader *vs;
static ID3D11PixelShader *ps;
static ID3D11Buffer *cb, *cb_draw;
static ID3D11SamplerState *smp;

static const char src[] =
    "cbuffer C:register(b0){uint LW;uint LH;uint GW;uint GH;uint PW;uint PH;float lambda;uint hasPast;};SamplerState lin:register(s0);"
    "Texture2D<float4> Color:register(t0);Texture2D<float> Up:register(t0);RWTexture2D<float> LOut:register(u0);"
    /* brightness at the base size: four taps, so every source pixel counts at 4K */
    "[numthreads(8,8,1)]void down0(uint3 id:SV_DispatchThreadID){if(id.x>=LW||id.y>=LH)return;float2 s=1.0/float2(LW,LH),c=(float2(id.xy)+0.5)*s;float v=0;"
    " [unroll]for(int k=0;k<4;k++){float3 x=Color.SampleLevel(lin,c+(float2(k&1,k>>1)-0.5)*0.5*s,0).rgb;v+=dot(x,float3(0.299,0.587,0.114));}LOut[id.xy]=v*0.25;}"
    "[numthreads(8,8,1)]void down(uint3 id:SV_DispatchThreadID){if(id.x>=LW||id.y>=LH)return;LOut[id.xy]=Up.SampleLevel(lin,(float2(id.xy)+0.5)/float2(LW,LH),0);}\n"
    "Texture2D<float> New:register(t0);Texture2D<float> Old:register(t1);Texture2D<float2> Coarse:register(t2);Texture2D<float2> Past:register(t3);RWTexture2D<float2> VOut:register(u0);Texture2D<float2> Glob:register(t4);static float2 gl;\n"
    "#ifndef MU\n#define MU 0.0\n#endif\n"
    /* average difference of a window; samples outside the older picture do not count */
    "float cost(int2 o,float2 v){float s=0,n=0;float2 k=1.0/float2(LW,LH);[loop]for(int y=-2;y<6;y+=1)[loop]for(int x=-2;x<6;x+=1){int2 p=o+int2(x,y);if(p.x<0||p.y<0||p.x>=(int)LW||p.y>=(int)LH)continue;"
    "  float2 q=float2(p)+v;if(q.x<0||q.y<0||q.x>(float)LW-1||q.y>(float)LH-1)continue;s+=abs(New[p]-Old.SampleLevel(lin,(q+0.5)*k,0));n+=1;}"
    " return n<8?0.12:s/n;}"
    "[numthreads(4,4,1)]void coarse(uint3 id:SV_DispatchThreadID){if(id.x>=GW||id.y>=GH)return;int2 o=int2(id.xy)*4;float best=1e9;float2 bv=0;"
    " [loop]for(int y=-5;y<=5;y++)[loop]for(int x=-9;x<=9;x++){float2 v=float2(x,y);float c=cost(o,v)+lambda*0.5*length(v);if(c<best){best=c;bv=v;}}VOut[id.xy]=bv;}"
    "void trial(int2 o,float2 v,float2 pred,inout float best,inout float2 bv){float c=cost(o,v)+lambda*length(v-pred)+MU*length(v-gl);if(c<best){best=c;bv=v;}}"
    "[numthreads(4,4,1)]void match(uint3 id:SV_DispatchThreadID){if(id.x>=GW||id.y>=GH)return;int2 o=int2(id.xy)*4;int2 pc=int2(id.xy)/2,side=int2((id.x&1)?1:-1,(id.y&1)?1:-1),mx=int2(PW,PH)-1;"
    " gl=Glob[int2(0,0)]*float2(LW,LH);float2 pred=Coarse[min(pc,mx)]*2,bv=pred;float best=cost(o,pred)+MU*length(pred-gl);"
    " trial(o,Coarse[clamp(pc+int2(side.x,0),int2(0,0),mx)]*2,pred,best,bv);trial(o,Coarse[clamp(pc+int2(0,side.y),int2(0,0),mx)]*2,pred,best,bv);trial(o,Coarse[clamp(pc+side,int2(0,0),mx)]*2,pred,best,bv);"
    " trial(o,float2(0,0),pred,best,bv);trial(o,gl,pred,best,bv);if(hasPast)trial(o,Past[id.xy],pred,best,bv);"
    " float st[4]={1.0,1.0,0.5,0.25};[loop]for(int k=0;k<4;k++){float2 c0=bv;float s=st[k];trial(o,c0+float2(s,0),pred,best,bv);trial(o,c0-float2(s,0),pred,best,bv);trial(o,c0+float2(0,s),pred,best,bv);trial(o,c0-float2(0,s),pred,best,bv);"
    "  if(k==0){trial(o,c0+float2(s,s),pred,best,bv);trial(o,c0-float2(s,s),pred,best,bv);trial(o,c0+float2(s,-s),pred,best,bv);trial(o,c0-float2(s,-s),pred,best,bv);}}"
    " VOut[id.xy]=bv;}\n"
    "Texture2D<float2> VIn:register(t2);"
    "[numthreads(8,8,1)]void median(uint3 id:SV_DispatchThreadID){if(id.x>=GW||id.y>=GH)return;float2 v[9];int n=0;[unroll]for(int y=-1;y<=1;y++)[unroll]for(int x=-1;x<=1;x++)v[n++]=VIn[clamp(int2(id.xy)+int2(x,y),int2(0,0),int2(GW,GH)-1)];"
    " float best=1e9;int bi=4;[loop]for(int i=0;i<9;i++){float s=0;[unroll]for(int j=0;j<9;j++)s+=abs(v[i].x-v[j].x)+abs(v[i].y-v[j].y);if(s<best||(s==best&&i==4)){best=s;bi=i;}}VOut[id.xy]=v[bi];}\n"
    /* 12-08: the motion most of the picture has (the camera): the vector of the smallest size nearest to all others, as a part of the size */
    "[numthreads(1,1,1)]void medoid(uint3 id:SV_DispatchThreadID){float best=1e9;float2 bv=0;[loop]for(uint i=0;i<GW*GH;i++){float2 a=VIn[int2(i%GW,i/GW)];float s=0;[loop]for(uint j=0;j<GW*GH;j++){float2 b=VIn[int2(j%GW,j/GW)];s+=abs(a.x-b.x)+abs(a.y-b.y);}if(s<best){best=s;bv=a;}}VOut[int2(0,0)]=bv/float2(LW,LH);}\n"
    /* every pixel of the base size: the neighbouring vector that explains its own surroundings best */
    "[numthreads(8,8,1)]void fine(uint3 id:SV_DispatchThreadID){if(id.x>=LW||id.y>=LH)return;int2 p=id.xy;float2 k=1.0/float2(LW,LH);int2 b=(p-2)/4;float best=1e9;float2 bv=0;"
    " [loop]for(int y=-1;y<=2;y++)[loop]for(int x=-1;x<=2;x++){float2 v=VIn[clamp(b+int2(x,y),int2(0,0),int2(GW,GH)-1)];float s=0,n=0;"
    "  [unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){int2 q=clamp(p+int2(i,j),int2(0,0),int2(LW,LH)-1);float2 r=float2(q)+v;if(r.x<0||r.y<0||r.x>(float)LW-1||r.y>(float)LH-1)continue;s+=abs(New[q]-Old.SampleLevel(lin,(r+0.5)*k,0));n+=1;}"
    "  float2 dc=float2(p)-(float2(b+int2(x,y))*4+2);float c=(n<1?0.05:s/n)+0.0006*length(dc);if(c<best){best=c;bv=v;}}VOut[id.xy]=bv;}\n";
static const char calm_src[] =
    "cbuffer C:register(b0){uint LW;uint LH;uint GW;uint GH;uint PW;uint PH;float lambda;uint hasPast;};Texture2D<float> New:register(t0);Texture2D<float2> VIn:register(t2);RWTexture2D<float2> VOut:register(u0);"
    /* every place takes the motion most of its surroundings of the same brightness agree on */
    "[numthreads(8,8,1)]void calm(uint3 id:SV_DispatchThreadID){if(id.x>=LW||id.y>=LH)return;int2 p=id.xy,hi=int2(LW,LH)-1;float me=New[p];float2 v[25];float w[25];int n=0;"
    " [unroll]for(int y=-2;y<=2;y++)[unroll]for(int x=-2;x<=2;x++){int2 q=clamp(p+int2(x,y)*(int)GW,int2(0,0),hi);v[n]=VIn[q];w[n]=1.0/(1.0+25.0*abs(New[q]-me));n++;}"
    " float best=1e9;int bi=12;[loop]for(int i=0;i<25;i+=(i==11?1:(i==12?1:2))){float s=0;[unroll]for(int j=0;j<25;j++)s+=w[j]*min(3.0,length(v[i]-v[j]));s-=i==12?lambda:0;if(s<best){best=s;bi=i;}}VOut[id.xy]=v[bi];}";
// How much of the picture the motion does not explain: after a jump of the camera nothing fits, and nothing may be moved. The same when
// most of the picture turned round twice in a row (a shaking camera).
static const char trust_src[] =
    "cbuffer C:register(b0){uint LW;uint LH;uint GW;uint GH;uint PW;uint PH;float lambda;uint hasPast;};SamplerState lin:register(s0);Texture2D<float> New:register(t0);Texture2D<float> Old:register(t1);Texture2D<float2> V:register(t2);Texture2D<float2> V0:register(t3);RWTexture2D<uint> Sum:register(u0);"
    "[numthreads(8,8,1)]void trust(uint3 id:SV_DispatchThreadID){int2 p=int2(id.xy)*2;if(p.x>=(int)LW||p.y>=(int)LH)return;float2 q=float2(p)+V[p];uint o;if(q.x<0||q.y<0||q.x>(float)LW-1||q.y>(float)LH-1)return;"
    " InterlockedAdd(Sum[uint2(1,0)],1,o);if(abs(New[p]-Old.SampleLevel(lin,(q+0.5)/float2(LW,LH),0))>14.0/255.0)InterlockedAdd(Sum[uint2(0,0)],1,o);if(hasPast){float2 f=V[p],f0=V0.SampleLevel(lin,(q+0.5)/float2(LW,LH),0);float g=length(f),g0=length(f0);if(min(g,g0)>1.2&&g0>0.3*g&&dot(f,f0)<-0.4*g*g0)InterlockedAdd(Sum[uint2(2,0)],1,o);}}\n"
    "[numthreads(4,1,1)]void wipe(uint3 id:SV_DispatchThreadID){if(id.x<3)Sum[id.xy]=0;}\n"
    "Texture2D<uint> SumR:register(t0);RWTexture2D<float> State:register(u0);"
    /* compared with the pictures before: a game with much detail always has some that does not fit */
    "[numthreads(1,1,1)]void judge(uint3 id:SV_DispatchThreadID){float r=SumR[uint2(0,0)]/max(1.0,(float)SumR[uint2(1,0)]),a=State[uint2(0,0)];if(a<=0)a=r;float t=r>0.012?1-smoothstep(2.6,3.8,r/max(a,0.004)):1;if(r>0.3)t=0;float b=SumR[uint2(2,0)]/max(1.0,(float)SumR[uint2(1,0)]);t*=1-smoothstep(0.45,0.7,min(b,State[uint2(2,0)]));State[uint2(2,0)]=b;State[uint2(1,0)]=t;State[uint2(0,0)]=lerp(a,min(r,2*a+0.01),0.1);}";
// Repair: for a place y halfway, the motion f (older to newer) is found from each direction by a fixed point; the older original is read
// at y-f/2, the newer at y+f/2. A side counts when the motion there is the same one (nothing in front or behind).
static const char fix_src[] =
    "cbuffer D:register(b0){float2 size;float2 base;float2 grid;float2 pad;};SamplerState lin:register(s0);"
    "Texture2D<float4> A:register(t0);Texture2D<float4> B:register(t1);Texture2D<float4> G:register(t2);Texture2D<float2> FB:register(t3);Texture2D<float2> FA:register(t4);RWTexture2D<float2> MOut:register(u0);RWTexture2D<float2> WOut:register(u1);"
    "float2 fb(float2 p){return FB.SampleLevel(lin,p/size,0)*(size/base);}float2 fa(float2 p){return FA.SampleLevel(lin,p/size,0)*(size/base);}"
    "float3 rd(Texture2D<float4> t,float2 p){return t.SampleLevel(lin,p/size,0).rgb;}float mx(float3 v){return max(abs(v.x),max(abs(v.y),abs(v.z)));}bool inside(float2 p){return p.x>=0&&p.y>=0&&p.x<size.x&&p.y<size.y;}"
    "static const float2 tap[9]={float2(0,0),float2(-1,-1),float2(1,-1),float2(-1,1),float2(1,1),float2(-2,0),float2(2,0),float2(0,-2),float2(0,2)};"
    /* kind: 2 both, 1 older only, 0.. none -> score; D how far the made picture is away */
    "float PT(){return pad.x>0.0?pad.x:0.5;}" /* 12-11: where the made picture lies between the two (3x, 4x: 1/4, 1/2, 3/4) */
    "void judge(float2 y,float2 f,inout float best,inout float2 bf,inout float bk,inout float bd){float T=PT(),k=size.y/1080.0,tau=FIX_TAU*k;float2 xa=y-T*f,xb=y+(1.0-T)*f;"
    " float2 ea=abs(fa(xa)-f),eb=abs(-fb(xb)-f);bool va=inside(xa)&&ea.x+ea.y<tau,vb=inside(xb)&&eb.x+eb.y<tau;if(!va&&!vb)return;"
    " float r=0,da=0,db=0,dm=0;[unroll]for(int i=0;i<9;i++){float2 o=tap[i]*k;float3 a=rd(A,xa+o),b=rd(B,xb+o),g=rd(G,y+o);r+=mx(a-b);da+=mx(g-a);db+=mx(g-b);dm+=mx(g-lerp(a,b,T));}r*=255.0/9;"
    " float s,kind,d;if(va&&vb&&r<FIX_R){s=3.0-r/40.0;kind=0;d=dm;}else if(va&&!vb){s=1.0;kind=0.5;d=da;}else if(vb&&!va){s=1.0;kind=1.0;d=db;}else return;"
    " if(s>best+0.05){best=s;bf=f;bk=kind;bd=d*255.0/9;}}"
    "[numthreads(8,8,1)]void solve(uint3 id:SV_DispatchThreadID){if(id.x>=(uint)grid.x||id.y>=(uint)grid.y)return;float2 y=(float2(id.xy)+0.5)*size/grid;float best=0,bk=0,bd=0,T=PT();float2 bf=0;"
    " float2 f=-fb(y);[unroll]for(int i=0;i<4;i++)f=-fb(y+(1.0-T)*f);judge(y,f,best,bf,bk,bd);"
    " f=fa(y);[unroll]for(int j=0;j<4;j++)f=fa(y-T*f);judge(y,f,best,bf,bk,bd);"
    " float w=0;if(best>1.5)w=saturate((bd-FIX_BOTH)/10.0);else if(best>0)w=saturate((bd-FIX_ONE)/20.0);MOut[id.xy]=bf;WOut[id.xy]=float2(w,bk);}\n"
    "Texture2D<float2> Raw:register(t0);"
    "[numthreads(8,8,1)]void soften(uint3 id:SV_DispatchThreadID){if(id.x>=(uint)grid.x||id.y>=(uint)grid.y)return;float s=0,n=0;float2 me=Raw[id.xy];[unroll]for(int y=-2;y<=2;y++)[unroll]for(int x=-2;x<=2;x++){float2 o=Raw[clamp(int2(id.xy)+int2(x,y),int2(0,0),int2(grid)-1)];bool near=abs(x)<2&&abs(y)<2;if(near)s+=o.x;n+=o.x*(o.y==me.y?1:0);}"
    " float w=s/9;n/=25;if(me.y>0.25)w*=saturate((n-0.55)*4.0);else w*=saturate(n*4.0);WOut[id.xy]=float2(w,me.y);}";
// Where something really stands still: edges that did not move although the motion there says they should have, and their surroundings.
// Dark or flat ground that merely keeps its colour is not held.
static const char still_src[] =
    "cbuffer D:register(b0){float2 size;float2 base;float2 grid;float2 dir;};SamplerState lin:register(s0);Texture2D<float4> A:register(t0);Texture2D<float4> B:register(t1);Texture2D<float2> F:register(t2);Texture2D<uint> In:register(t0);RWTexture2D<uint> Out:register(u0);"
    "float mx(float3 v){v=abs(v);return max(v.x,max(v.y,v.z));}float3 rd(Texture2D<float4> t,float2 p){return t.SampleLevel(lin,p/size,0).rgb;}"
    "[numthreads(8,8,1)]void still(uint3 id:SV_DispatchThreadID){if(id.x>=480||id.y>=270)return;float2 cell=size/float2(480,270);float k=size.y/1080.0;uint o=0;"
    " [loop]for(int y=0;y<4;y++)[loop]for(int x=0;x<4;x++){float2 p=(float2(id.xy)+(float2(x,y)+0.5)/4)*cell;float3 b=rd(B,p);if(mx(b-rd(A,p))>8.0/255)continue;"
    "  float e=max(max(mx(b-rd(B,p+float2(k,0))),mx(b-rd(B,p-float2(k,0)))),max(mx(b-rd(B,p+float2(0,k))),mx(b-rd(B,p-float2(0,k)))));if(e<40.0/255)continue;"
    "  float2 f=F.SampleLevel(lin,p/size,0)*(size/base);float m=0;[unroll]for(int i=0;i<5;i++){float2 q=p+(i==0?float2(0,0):float2(i&1?(i==1?k:-k):0,i&1?0:(i==2?k:-k)));m=max(m,mx(rd(B,q)-rd(A,q+f)));}"
    "  if(m>28.0/255)o=1;}Out[id.xy]=o;}"
    "[numthreads(8,8,1)]void wide(uint3 id:SV_DispatchThreadID){if(id.x>=480||id.y>=270)return;uint o=0;[loop]for(int i=-12;i<=12;i++)o|=In[clamp(int2(id.xy)+int2(dir)*i,int2(0,0),int2(479,269))];Out[id.xy]=o;}";
static const char draw_src[] =
    "cbuffer D:register(b0){float2 size;float2 base;float t;uint hudOn;uint textOn;uint STEP;uint CW;uint CH;uint DW;uint DH;float accel;float pastRate;float2 dpad;};SamplerState lin:register(s0);"
    "Texture2D<float4> A:register(t0);Texture2D<float4> B:register(t1);Texture2D<float2> F:register(t2);Texture2D<uint> Hud:register(t3);Texture2D<uint> Bits:register(t4);Texture2D<float> Block:register(t5);Texture2D<uint> Still:register(t6);Texture2D<float2> F0:register(t7);Texture2D<float> State:register(t8);static float T;"
    "float4 vsm(uint i:SV_VertexID):SV_Position{float2 q=float2((i<<1)&2,i&2);return float4(q*float2(2,-2)+float2(-1,1),0,1);}"
    "float2 flow(float2 p){float2 f=F.SampleLevel(lin,p/size,0)*(size/base);if(accel>0){float2 f0=F0.SampleLevel(lin,(p+f)/size,0)*(size/base)*pastRate,d=f-f0;float l=length(d),lim=0.5*length(f)+2;if(l>lim)d*=lim/l*saturate(3-2*l/lim);f+=d*accel*(t+1)*0.5;}return f*T;}"
    /* does this place belong to a HUD or a text? */
    "bool held(float2 p){int2 q=int2(p);if(q.x<0||q.y<0||q.x>=(int)size.x||q.y>=(int)size.y)return false;if(!Still[int2(p/size*float2(480,270))])return false;if(hudOn&&Hud[q])return true;if(!textOn)return false;if(Block.SampleLevel(lin,p/(float2(CW,CH)*4.0*STEP),0)<=0.3)return false;"
    " int2 e=q/(int)STEP;[unroll]for(int y=-2;y<=2;y++)[unroll]for(int x=-2;x<=2;x++)if(Bits[clamp(e+int2(x,y),int2(0,0),int2(DW,DH)-1)]&2u)return true;return false;}"
    /* the motion towards a border is squeezed: there is nothing beyond it to bring in */
    "float soft(float p,float n,float e){if(p>n-e)return n-e+e*(1-exp(-(p-(n-e))/e));if(p<e)return e-e*(1-exp(-(e-p)/e));return p;}"
    "float4 psm(float4 sp:SV_Position):SV_Target{float2 p=sp.xy;T=State[uint2(1,0)];if(T<=0)return float4(B[int2(p)].rgb,1);if(held(p))return float4(B[int2(p)].rgb,1);float2 f=flow(p);[unroll]for(int i=0;i<3;i++)f=flow(p+f*t);"
    " float2 m=p+f*t;float e=size.y/12.0;float2 o=m;if((o.x>size.x-e&&f.x>0)||(o.x<e&&f.x<0))m.x=lerp(o.x,soft(o.x,size.x,e),saturate(abs(f.x)*t/(size.y/18.0)));if((o.y>size.y-e&&f.y>0)||(o.y<e&&f.y<0))m.y=lerp(o.y,soft(o.y,size.y,e),saturate(abs(f.y)*t/(size.y/18.0)));"
    " if(held(m)){float2 a=m+flow(m);if(a.x>=0&&a.y>=0&&a.x<size.x&&a.y<size.y&&!held(a))return float4(A.SampleLevel(lin,a/size,0).rgb,1);}"
    " return float4(B.SampleLevel(lin,m/size,0).rgb,1);}";

template <class T> static void drop(T *&p) { if (p) { p->Release(); p = nullptr; } }
static ID3DBlob *compile(const char *s, const char *entry, const char *target)
{
    ID3DBlob *code = nullptr, *err = nullptr;
    if (FAILED(D3DCompile(s, strlen(s), nullptr, nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) logf("extra shader %s: %s", entry, err ? (const char *)err->GetBufferPointer() : "?");
    drop(err);
    return code;
}
// 12-08: the camera's motion (medoid) is tried at every level of the search, and MU pulls toward it a little where the picture
// cannot tell (the water and the railing in front of it: thin bars all alike matched the next bar). PKAPP_MV_GLOBAL="on mu".
static int glob_on = 1;
static const std::string &base_src()
{
    static std::string s;
    if (s.empty())
    {
        float mu = 0.f;
        wchar_t v[64];
        if (GetEnvironmentVariableW(L"PKAPP_MV_GLOBAL", v, 64)) swscanf(v, L"%d %f", &glob_on, &mu);
        if (!glob_on) mu = 0.f;
        char head[64];
        snprintf(head, sizeof head, "#define MU %.5f%c", mu, 10);
        s = std::string(head) + src;
        logf("motion: camera motion %s, pull %.4f", glob_on ? "tried" : "off", mu);
    }
    return s;
}
static bool make(ID3D11Device *d, const char *entry, ID3D11ComputeShader **out, const char *from = nullptr)
{
    if (!from) from = base_src().c_str();
    ID3DBlob *b = compile(from, entry, "cs_5_0");
    bool ok = b && SUCCEEDED(d->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, out));
    drop(b);
    return ok;
}
// The repair's limits: how far the made picture must be off before it is replaced where both originals agree (both) or only one
// shows the place (one: beside a moving figure), how alike the two must be (r) and how far the motions may differ (tau, 1080p).
// 12-07 night (camera turning behind a walking figure, and a drive; every other picture fed, made pictures against the skipped
// real ones): AMD FSR FG 9.6 -> 6.0 mean error, pixels off by 30+ 3.7 -> 2.1%, sharper (0.63 -> 0.75); drive 8.8 -> 6.6. FSR 3
// 5.3 -> 5.1 / 6.1 -> 5.7. VFG and RIFE alike or a little worse: they keep the old limits (strong = false).
static const char *fix_text(bool strong = false)
{
    static std::string t[2];
    std::string &out = t[strong ? 1 : 0];
    if (out.empty())
    {
        float both = strong ? 6.f : 28.f, one = strong ? 20.f : 80.f, r = strong ? 30.f : 14.f, tau = strong ? 8.f : 4.f;
        wchar_t v[64];
        if (GetEnvironmentVariableW(L"PKAPP_FIX", v, 64)) swscanf(v, L"%f %f %f %f", &both, &one, &r, &tau);
        char head[160];
        snprintf(head, sizeof head, "#define FIX_BOTH %.2f\n#define FIX_ONE %.2f\n#define FIX_R %.2f\n#define FIX_TAU %.2f\n", both, one, r, tau);
        out = std::string(head) + fix_src;
        logf("repair: limits%s both %.0f one %.0f r %.0f tau %.1f", strong ? " (strong)" : "", both, one, r, tau);
    }
    return out.c_str();
}
static SRWLOCK init_lock = SRWLOCK_INIT;
static volatile LONG prepared;
bool extra_prepared() { return prepared != 0; }
// The quick search: a quarter of the places of each window and fewer steps. Its chains of tries, not its size, are what takes time on the card.
static std::string quick_source()
{
    std::string s = base_src();
    auto put = [&](const char *a, const char *b) { size_t p = s.find(a); if (p != s.npos) s.replace(p, strlen(a), b); };
    put("[loop]for(int y=-2;y<6;y+=1)[loop]for(int x=-2;x<6;x+=1)", "[loop]for(int y=-1;y<6;y+=2)[loop]for(int x=-1;x<6;x+=2)");
    put("return n<8?0.12:s/n;", "return n<2?0.12:s/n;");
    put("[loop]for(int k=0;k<4;k++){float2 c0", "[loop]for(int k=0;k<4;k+=2){float2 c0");
    return s;
}
// 12-08 (a white car passing fast, 45 pixels of 360 a pair): at the smallest size such a thing is two or three blocks and the
// background's motion wins (and the median takes the rest); the levels after it move a vector by 2-3 pixels only, so the car kept
// almost none of its motion and FSR showed it twice. At one middle level every block now also tries all the motions around the
// predicted one (+-RX, +-RY at that level, +-4x that at base size); the usual cost and its pull to the prediction decide.
// 12-09 night: the card's time of the search on a 5080 at 4K (PKAPP_MV_PROF) was 5.8 ms, 4.2 of it in two steps with very few
// blocks: the smallest size (60 blocks, each trying 209 motions one after another: 1.3 ms) and the wide search (920 blocks, 91
// motions: 0.8 ms), each twice (both directions). Now a group of threads tries the motions of one block side by side and keeps
// the first lowest, the same choice as the loop. PKAPP_MV_PAR=0 keeps the loops.
static bool par_on() { static const bool on = [] { wchar_t e[4]; return !(GetEnvironmentVariableW(L"PKAPP_MV_PAR", e, 4) && e[0] == L'0'); }(); return on; }
static const char par_src[] =
    "groupshared float pc[128];groupshared uint pi[128];"
    "void keep(uint t,float c,uint i){pc[t]=c;pi[t]=i;GroupMemoryBarrierWithGroupSync();[unroll]for(uint s=64;s>0;s>>=1){if(t<s){float c2=pc[t+s];uint i2=pi[t+s];if(c2<pc[t]||(c2==pc[t]&&i2<pi[t])){pc[t]=c2;pi[t]=i2;}}GroupMemoryBarrierWithGroupSync();}}"
    "[numthreads(128,1,1)]void coarse_par(uint3 g:SV_GroupID,uint t:SV_GroupIndex){int2 o=int2(g.xy)*4;float best=1e9;uint bi=0xffffffff;"
    " [loop]for(uint i=t;i<209;i+=128){float2 v=float2((int)(i%19)-9,(int)(i/19)-5);float c=cost(o,v)+lambda*0.5*length(v);if(c<best){best=c;bi=i;}}"
    " keep(t,best,bi);if(t==0){uint i=pi[0];VOut[g.xy]=float2((int)(i%19)-9,(int)(i/19)-5);}}\n"
    /* 12-23: the same pick as medoid (the first lowest), each candidate on its own thread */
    "[numthreads(128,1,1)]void medoid_par(uint t:SV_GroupIndex){float best=1e9;uint bi=0xffffffff;"
    " [loop]for(uint i=t;i<GW*GH;i+=128){float2 a=VIn[int2(i%GW,i/GW)];float s=0;[loop]for(uint j=0;j<GW*GH;j++){float2 b=VIn[int2(j%GW,j/GW)];s+=abs(a.x-b.x)+abs(a.y-b.y);}if(s<best){best=s;bi=i;}}"
    " keep(t,best,bi);if(t==0){uint i=pi[0];VOut[int2(0,0)]=i==0xffffffff?float2(0,0):VIn[int2(i%GW,i/GW)]/float2(LW,LH);}}\n"
    "RWTexture2D<float4> WOut:register(u0);"
    "[numthreads(128,1,1)]void reach_wide(uint3 g:SV_GroupID,uint t:SV_GroupIndex){if(g.x>=GW||g.y>=GH)return;int2 o=int2(g.xy)*4;int2 pc0=int2(g.xy)/2,mx=int2(PW,PH)-1;"
    " gl=Glob[int2(0,0)]*float2(LW,LH);float2 pred=Coarse[min(pc0,mx)]*2;const int nx=2*RX/RS+1,ny=2*RY/RS+1;float best=1e9;uint bi=0xffffffff;"
    " [loop]for(uint i=t;i<(uint)(nx*ny);i+=128){float2 v=pred+float2(-RX+(int)(i%nx)*RS,-RY+(int)(i/nx)*RS);float c=cost(o,v)+lambda*length(v-pred)+MU*length(v-gl);if(c<best){best=c;bi=i;}}"
    " keep(t,best,bi);if(t==0){uint i=pi[0];WOut[g.xy]=i==0xffffffff?float4(0,0,1e9,0):float4(pred+float2(-RX+(int)(i%nx)*RS,-RY+(int)(i/nx)*RS),pc[0],0);}}\n";
static int reach_rx = 12, reach_ry = 6, reach_step = 2;
static std::string reach_source()
{
    int rx = 12, ry = 6, step = 2;
    wchar_t v[64];
    if (GetEnvironmentVariableW(L"PKAPP_MV_REACH", v, 64)) swscanf(v, L"%d %d %d %d", &reach_level, &rx, &ry, &step);
    step = std::max(1, step);
    reach_rx = rx; reach_ry = ry; reach_step = step;
    char loop[220];
    snprintf(loop, sizeof loop, "[loop]for(int wy=-%d;wy<=%d;wy+=%d)[loop]for(int wx=-%d;wx<=%d;wx+=%d)trial(o,pred+float2(wx,wy),pred,best,bv);", ry, ry, step, rx, rx, step);
    std::string s = base_src();
    const char *a = " float st[4]={1.0,1.0,0.5,0.25};";
    size_t p = s.find(a);
    if (p != s.npos) s.insert(p, loop);
    logf("motion: wide search at level %d (+-%d, +-%d, step %d)", reach_level, rx, ry, step);
    return s;
}
static std::string reach_source_text()
{
    std::string s = base_src();
    const char *a = " float st[4]={1.0,1.0,0.5,0.25};";
    size_t p = s.find(a);
    if (p != s.npos) s.insert(p, "{float4 w=Wide[id.xy];if(w.z<best){best=w.z;bv=w.xy;}}");
    p = s.find("[numthreads(4,4,1)]void match(");
    if (p != s.npos) s.insert(p, "Texture2D<float4> Wide:register(t5);");
    return s;
}
static bool init(ID3D11Device *d)
{
    if (ps) return true;
    static const std::string reach = reach_source();
    if (reach_level > 0 && reach_level < LEVELS - 1 && !make(d, "match", &cs_reach, reach.c_str())) reach_level = -1;
    if (par_on())
    {
        char head[96];
        snprintf(head, sizeof head, "#define RX %d%c#define RY %d%c#define RS %d%c", reach_rx, 10, reach_ry, 10, reach_step, 10);
        static const std::string ps = std::string(head) + base_src() + par_src;
        // the wide search's own loop out: the match reads the best of reach_wide (t5) instead, which is the same pick
        static std::string rp = [] {
            std::string s = reach_source_text();
            return s;
        }();
        if (!make(d, "coarse_par", &cs_coarse_par, ps.c_str())) cs_coarse_par = nullptr;
        if (reach_level > 0 && cs_reach && !(make(d, "reach_wide", &cs_reach_wide, ps.c_str()) && make(d, "match", &cs_reach_par, rp.c_str()))) { drop(cs_reach_wide); drop(cs_reach_par); }
        static const std::string qp = std::string(head) + quick_source() + par_src; // the smallest size with the quick cost
        if (!make(d, "coarse_par", &cs_coarse_par_q, qp.c_str())) cs_coarse_par_q = nullptr;
        logf("motion: parallel search %s, wide %s, quick %s", cs_coarse_par ? "on" : "failed", cs_reach_par ? "on" : "off", cs_coarse_par_q ? "on" : "off");
    }
    static const std::string quick = quick_source();
    if (!make(d, "coarse", &cs_coarse_q, quick.c_str()) || !make(d, "match", &cs_match_q, quick.c_str())) return false;
    bool ok = make(d, "down0", &cs_down0) && make(d, "down", &cs_down) && make(d, "coarse", &cs_coarse) && make(d, "match", &cs_match) && make(d, "median", &cs_median) && make(d, "medoid", &cs_medoid) && make(d, "fine", &cs_dense) && make(d, "solve", &cs_solve, fix_text()) && make(d, "solve", &cs_solve_strong, fix_text(true)) && make(d, "soften", &cs_soft, fix_text()) && make(d, "calm", &cs_calm, calm_src) && make(d, "trust", &cs_trust, trust_src) && make(d, "judge", &cs_judge, trust_src) && make(d, "wipe", &cs_wipe, trust_src) && make(d, "still", &cs_still, still_src) && make(d, "wide", &cs_wide, still_src);
    if (ok && par_on() && !GetEnvironmentVariableW(L"PKAPP_MV_ONE", nullptr, 0))
    {
        ID3D11ComputeShader *m = nullptr;
        static const std::string mp = std::string("#define RX 12\n#define RY 6\n#define RS 2\n") + base_src() + par_src;
        if (make(d, "medoid_par", &m, mp.c_str())) { drop(cs_medoid); cs_medoid = m; }
        else logf("motion: the camera's motion on one thread");
    }
    ID3DBlob *v = compile(draw_src, "vsm", "vs_5_0"), *p = compile(draw_src, "psm", "ps_5_0");
    ok = ok && v && p && SUCCEEDED(d->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs)) && SUCCEEDED(d->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps));
    drop(v);
    drop(p);
    D3D11_BUFFER_DESC b{32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ok = ok && SUCCEEDED(d->CreateBuffer(&b, nullptr, &cb));
    b.ByteWidth = 64;
    ok = ok && SUCCEEDED(d->CreateBuffer(&b, nullptr, &cb_draw));
    D3D11_SAMPLER_DESC s{};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    return ok && SUCCEEDED(d->CreateSamplerState(&s, &smp));
}
bool extra_init(ID3D11Device *d)
{
    if (prepared) return true;
    AcquireSRWLockExclusive(&init_lock);
    bool ok = init(d);
    if (ok) InterlockedExchange(&prepared, 1);
    ReleaseSRWLockExclusive(&init_lock);
    return ok;
}
static void free_tex(Tex &x) { drop(x.s); drop(x.u); drop(x.t); }
static void free_all()
{
    for (auto &a : pyr) for (auto &x : a) free_tex(x);
    for (auto &x : vec) free_tex(x);
    for (auto &x : tmp) free_tex(x);
    for (auto &x : past) free_tex(x);
    for (auto &x : vec2) free_tex(x);
    for (auto &x : past2) free_tex(x);
    for (auto &x : still) free_tex(x);
    free_tex(reach_best);
    free_tex(before);
    free_tex(calm);
    free_tex(trust);
    free_tex(state);
    free_tex(dense);
    free_tex(dense2);
    free_tex(fix_motion);
    free_tex(fix_raw);
    free_tex(fix_weight);
    free_tex(glob);
    free_tex(glob2);
}
static bool make_tex(ID3D11Device *d, Tex &x, int w, int h, DXGI_FORMAT f)
{
    D3D11_TEXTURE2D_DESC t{};
    t.Width = (UINT)w;
    t.Height = (UINT)h;
    t.MipLevels = t.ArraySize = 1;
    t.Format = f;
    t.SampleDesc.Count = 1;
    t.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    return SUCCEEDED(d->CreateTexture2D(&t, nullptr, &x.t)) && SUCCEEDED(d->CreateShaderResourceView(x.t, nullptr, &x.s)) && SUCCEEDED(d->CreateUnorderedAccessView(x.t, nullptr, &x.u));
}
bool extra_size(ID3D11Device *d, ID3D11DeviceContext *, int w, int h, int lines)
{
    static int lines_now;
    if (w == W && h == H && lines == lines_now && dense.t) return true;
    lines_now = lines;
    free_all();
    W = w;
    H = h;
    bool ok = true;
    lh[0] = std::min(h, lines);
    lw[0] = (int)((int64_t)w * lh[0] / h);
    for (int l = 0; l < LEVELS && ok; l++)
    {
        if (l) { lw[l] = (lw[l - 1] + 1) / 2; lh[l] = (lh[l - 1] + 1) / 2; }
        gw[l] = (lw[l] + 3) / 4;
        gh[l] = (lh[l] + 3) / 4;
        ok = make_tex(d, pyr[0][l], lw[l], lh[l], DXGI_FORMAT_R16_UNORM) && make_tex(d, pyr[1][l], lw[l], lh[l], DXGI_FORMAT_R16_UNORM) && make_tex(d, vec[l], gw[l], gh[l], DXGI_FORMAT_R16G16_FLOAT) &&
             make_tex(d, tmp[l], gw[l], gh[l], DXGI_FORMAT_R16G16_FLOAT) && make_tex(d, past[l], gw[l], gh[l], DXGI_FORMAT_R16G16_FLOAT) && make_tex(d, vec2[l], gw[l], gh[l], DXGI_FORMAT_R16G16_FLOAT) && make_tex(d, past2[l], gw[l], gh[l], DXGI_FORMAT_R16G16_FLOAT);
    }
    rh = std::min(h, 540);
    rw = (int)((int64_t)w * rh / h);
    ok = ok && make_tex(d, glob, 1, 1, DXGI_FORMAT_R32G32_FLOAT) && make_tex(d, glob2, 1, 1, DXGI_FORMAT_R32G32_FLOAT) &&
         (reach_level <= 0 || reach_level >= LEVELS || make_tex(d, reach_best, gw[reach_level], gh[reach_level], DXGI_FORMAT_R32G32B32A32_FLOAT)) && make_tex(d, trust, 3, 1, DXGI_FORMAT_R32_UINT) && make_tex(d, state, 3, 1, DXGI_FORMAT_R32_FLOAT) && make_tex(d, calm, lw[0], lh[0], DXGI_FORMAT_R16G16_FLOAT) && make_tex(d, before, lw[0], lh[0], DXGI_FORMAT_R16G16_FLOAT) && make_tex(d, dense, lw[0], lh[0], DXGI_FORMAT_R16G16_FLOAT) && make_tex(d, dense2, lw[0], lh[0], DXGI_FORMAT_R16G16_FLOAT) && make_tex(d, fix_motion, rw, rh, DXGI_FORMAT_R16G16_FLOAT) &&
         make_tex(d, fix_raw, rw, rh, DXGI_FORMAT_R8G8_UNORM) && make_tex(d, fix_weight, rw, rh, DXGI_FORMAT_R8G8_UNORM);
    for (auto &x : still) ok = ok && make_tex(d, x, 480, 270, DXGI_FORMAT_R8_UINT);
    extra_forget();
    if (!ok) { logf("extra: textures failed"); free_all(); W = H = 0; }
    return ok;
}
void extra_forget() { have = 0; flow_ok = flow2_ok = false; }
bool extra_both_ready() { return flow_ok && flow2_ok; }
bool extra_ready() { return flow_ok; }
// 12-09 night (tests, PKAPP_MV_PROF=1): the card's time of each step of the motion search, logged every 300 searches.
enum { PROF_N = 48 };
struct MvProf { ID3D11Query *dj[4] = {}, *t[4][PROF_N] = {}; const char *name[PROF_N] = {}; int used[4] = {}; int n = 0, got = 0; double sum[PROF_N] = {}; };
static MvProf mvp;
static bool mv_prof_on() { static const bool on = GetEnvironmentVariableW(L"PKAPP_MV_PROF", nullptr, 0) != 0; return on; }
static int mvp_k;
static void mv_stamp(ID3D11DeviceContext *c, const char *name)
{
    if (!mv_prof_on() || !mvp.dj[0] || mvp_k >= PROF_N) return;
    const int i = mvp.n & 3;
    mvp.name[mvp_k] = name;
    c->End(mvp.t[i][mvp_k++]);
}
static void mv_prof_begin(ID3D11DeviceContext *c)
{
    if (!mv_prof_on()) return;
    if (!mvp.dj[0])
    {
        ID3D11Device *d = nullptr; c->GetDevice(&d);
        D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, t{D3D11_QUERY_TIMESTAMP, 0};
        for (int k = 0; k < 4 && d; k++) { d->CreateQuery(&q, &mvp.dj[k]); for (int j = 0; j < PROF_N; j++) d->CreateQuery(&t, &mvp.t[k][j]); }
        drop(d);
        if (!mvp.dj[0]) return;
    }
    const int i = mvp.n & 3;
    if (mvp.n >= 4 && mvp.used[i] > 1) // the oldest of the ring: read only when it is ready, never wait
    {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT j; UINT64 v[PROF_N];
        bool ok = c->GetData(mvp.dj[i], &j, sizeof j, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && !j.Disjoint;
        for (int k = 0; k < mvp.used[i] && ok; k++) ok = c->GetData(mvp.t[i][k], &v[k], 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        if (ok) { for (int k = 1; k < mvp.used[i]; k++) mvp.sum[k] += (v[k] - v[k - 1]) * 1000.0 / j.Frequency; mvp.got++; }
        if (mvp.got == 300)
        {
            std::string o; char b[64]; double all = 0;
            for (int k = 1; k < PROF_N && mvp.name[k]; k++) { snprintf(b, 64, " %s %.2f", mvp.name[k], mvp.sum[k] / 300); o += b; all += mvp.sum[k] / 300; mvp.sum[k] = 0; }
            logf("motion: card time %.2f ms (%dx%d):%s", all, lw[0], lh[0], o.c_str());
            mvp.got = 0;
        }
    }
    c->Begin(mvp.dj[i]);
    mvp_k = 0;
    mv_stamp(c, "start");
}
static void mv_prof_end(ID3D11DeviceContext *c)
{
    if (!mv_prof_on() || !mvp.dj[0]) return;
    const int i = mvp.n & 3;
    c->End(mvp.dj[i]);
    mvp.used[i] = mvp_k;
    mvp.n++;
}
volatile LONG extra_near = 0; // 12-31: DLSS 5 alone over a game with many pictures a second: things move little between two, the search far around (0.3 ms) is left out
void extra_feed(ID3D11DeviceContext *c, ID3D11ShaderResourceView *newest, bool both, bool quick)
{
    const bool near_only = quick && !both && extra_near;
    if (!dense.t) return;
    int now = turn ^= 1, old = now ^ 1;
    ID3D11ShaderResourceView *none[4] = {};
    ID3D11UnorderedAccessView *nou = nullptr;
    c->CSSetSamplers(0, 1, &smp);
    c->CSSetConstantBuffers(0, 1, &cb);
    mv_prof_begin(c);
    auto run = [&](ID3D11ComputeShader *s, int l, int w, int h, int group, ID3D11ShaderResourceView *a, ID3D11ShaderResourceView *b, ID3D11ShaderResourceView *e, ID3D11ShaderResourceView *f, ID3D11UnorderedAccessView *u, float lambda) {
        struct { UINT lw, lh, gw, gh, pw, ph; float lambda; UINT past; } k = {(UINT)lw[l], (UINT)lh[l], (UINT)gw[l], (UINT)gh[l], l + 1 < LEVELS ? (UINT)gw[l + 1] : 1, l + 1 < LEVELS ? (UINT)gh[l + 1] : 1, lambda, have > 1};
        c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
        ID3D11ShaderResourceView *in[4] = {a, b, e, f};
        c->CSSetShader(s, nullptr, 0);
        c->CSSetShaderResources(0, 4, in);
        c->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
        c->Dispatch((UINT)(w + group - 1) / group, (UINT)(h + group - 1) / group, 1);
        c->CSSetUnorderedAccessViews(0, 1, &nou, nullptr);
        c->CSSetShaderResources(0, 4, none);
        if (mv_prof_on())
        {
            static const char *lv[LEVELS] = {"0", "1", "2", "3", "4"};
            static char names[PROF_N][24];
            const char *base = s == cs_down0 ? "down0" : s == cs_down ? "down" : s == cs_coarse || s == cs_coarse_q || s == cs_coarse_par || s == cs_coarse_par_q ? "coarse" : s == cs_reach_wide ? "wide" : s == cs_reach_par ? "reach" : s == cs_match || s == cs_match_q ? "match" : s == cs_reach ? "reach" : s == cs_median ? "median" :
                               s == cs_medoid ? "camera" : s == cs_dense ? "dense" : s == cs_wipe ? "wipe" : s == cs_trust ? "trust" : s == cs_judge ? "judge" : "?";
            if (mvp_k < PROF_N) { snprintf(names[mvp_k], 24, "%s%s", base, lv[l]); mv_stamp(c, names[mvp_k]); }
        }
    };
    // 12-09 night: the wide search, the motions of a block side by side (reach_wide), then the usual match with that best as one try
    auto wide = [&](int l, ID3D11ShaderResourceView *a, ID3D11ShaderResourceView *b, ID3D11ShaderResourceView *e, ID3D11ShaderResourceView *f, float lambda) {
        run(cs_reach_wide, l, gw[l], gh[l], 1, a, b, e, f, reach_best.u, lambda);
        c->CSSetShaderResources(5, 1, &reach_best.s);
        run(cs_reach_par, l, gw[l], gh[l], 4, a, b, e, f, tmp[l].u, lambda);
        ID3D11ShaderResourceView *n1 = nullptr;
        c->CSSetShaderResources(5, 1, &n1);
    };
    // the camera's motion from the smallest level's vectors, then bound (t4) for the levels after it
    auto camera = [&](Tex &from, Tex &to) {
        c->CSSetShaderResources(4, 1, none);
        if (!glob_on) return; // nothing bound: the shaders read zero (no clear: see the 3x1 texture below)
        run(cs_medoid, LEVELS - 1, 1, 1, 1, nullptr, nullptr, from.s, nullptr, to.u, 0);
        c->CSSetShaderResources(4, 1, &to.s);
    };
    run(cs_down0, 0, lw[0], lh[0], 8, newest, nullptr, nullptr, nullptr, pyr[now][0].u, 0);
    for (int l = 1; l < LEVELS; l++) run(cs_down, l, lw[l], lh[l], 8, pyr[now][l - 1].s, nullptr, nullptr, nullptr, pyr[now][l].u, 0);
    if (have)
    {
        for (int l = LEVELS - 1; l >= 0; l--)
        {
            const float lambda = 0.0012f;
            if (l == LEVELS - 1) { if (ID3D11ComputeShader *cp = quick ? cs_coarse_par_q : cs_coarse_par) run(cp, l, gw[l], gh[l], 1, pyr[now][l].s, pyr[old][l].s, nullptr, nullptr, tmp[l].u, lambda); else run(quick ? cs_coarse_q : cs_coarse, l, gw[l], gh[l], 4, pyr[now][l].s, pyr[old][l].s, nullptr, nullptr, tmp[l].u, lambda); }
            else if (l == reach_level && cs_reach_par && reach_best.u && !near_only) wide(l, pyr[now][l].s, pyr[old][l].s, vec[l + 1].s, past[l].s, lambda);
            else run(l == reach_level && cs_reach && !near_only ? cs_reach : quick ? cs_match_q : cs_match, l, gw[l], gh[l], 4, pyr[now][l].s, pyr[old][l].s, vec[l + 1].s, past[l].s, tmp[l].u, lambda);
            run(cs_median, l, gw[l], gh[l], 8, nullptr, nullptr, tmp[l].s, nullptr, vec[l].u, 0);
            if (l == LEVELS - 1) camera(vec[l], glob);
        }
        c->CSSetShaderResources(4, 1, none);
        before_ok = flow_ok;
        if (flow_ok) c->CopyResource(before.t, dense.t);
        run(cs_dense, 0, lw[0], lh[0], 8, pyr[now][0].s, pyr[old][0].s, vec[0].s, nullptr, dense.u, 0);
        const int calm_n = lh[0] >= 360 ? 2 : 0; // fast graphics cards only
        for (int k = 0; k < calm_n; k++)
        {
            struct { UINT lw, lh, gw, gh, pw, ph; float lambda; UINT past; } q = {(UINT)lw[0], (UINT)lh[0], k & 1 ? 1u : 2u, 0, 0, 0, 0.5f, 0};
            c->UpdateSubresource(cb, 0, nullptr, &q, 0, 0);
            ID3D11ShaderResourceView *in[4] = {pyr[now][0].s, nullptr, k & 1 ? calm.s : dense.s, nullptr};
            c->CSSetShader(cs_calm, nullptr, 0);
            c->CSSetShaderResources(0, 4, in);
            c->CSSetUnorderedAccessViews(0, 1, k & 1 ? &dense.u : &calm.u, nullptr);
            c->Dispatch((UINT)(lw[0] + 7) / 8, (UINT)(lh[0] + 7) / 8, 1);
            c->CSSetUnorderedAccessViews(0, 1, &nou, nullptr);
            c->CSSetShaderResources(0, 4, none);
            mv_stamp(c, "calm");
        }
        if (!quick)
        {
            // 12-07: zeroed by a shader. ClearUnorderedAccessViewUint on this 3x1 texture, once a picture, grew the driver's
            // write-combined memory by ~0.45 MB a minute for good (27 MB an hour; FSR 3 / AMD / early start, all that run the motion search).
            run(cs_wipe, 0, 1, 1, 4, nullptr, nullptr, nullptr, nullptr, trust.u, 0);
            run(cs_trust, 0, lw[0] / 2, lh[0] / 2, 8, pyr[now][0].s, pyr[old][0].s, dense.s, before_ok ? before.s : nullptr, trust.u, 0);
            run(cs_judge, 0, 1, 1, 1, trust.s, nullptr, nullptr, nullptr, state.u, 0);
        }
        for (int l = 0; l < LEVELS; l++) c->CopyResource(past[l].t, vec[l].t);
        mv_stamp(c, "copy");
        flow_ok = true;
        flow2_ok = both;
        if (both)
        {
            for (int l = LEVELS - 1; l >= 0; l--)
            {
                const float lambda = 0.0012f;
                if (l == LEVELS - 1) { if (cs_coarse_par) run(cs_coarse_par, l, gw[l], gh[l], 1, pyr[old][l].s, pyr[now][l].s, nullptr, nullptr, tmp[l].u, lambda); else run(cs_coarse, l, gw[l], gh[l], 4, pyr[old][l].s, pyr[now][l].s, nullptr, nullptr, tmp[l].u, lambda); }
                else if (l == reach_level && cs_reach_par && reach_best.u) wide(l, pyr[old][l].s, pyr[now][l].s, vec2[l + 1].s, past2[l].s, lambda);
                else run(l == reach_level && cs_reach ? cs_reach : cs_match, l, gw[l], gh[l], 4, pyr[old][l].s, pyr[now][l].s, vec2[l + 1].s, past2[l].s, tmp[l].u, lambda);
                run(cs_median, l, gw[l], gh[l], 8, nullptr, nullptr, tmp[l].s, nullptr, vec2[l].u, 0);
                if (l == LEVELS - 1) camera(vec2[l], glob2);
            }
            c->CSSetShaderResources(4, 1, none);
            run(cs_dense, 0, lw[0], lh[0], 8, pyr[old][0].s, pyr[now][0].s, vec2[0].s, nullptr, dense2.u, 0);
            for (int l = 0; l < LEVELS; l++) c->CopyResource(past2[l].t, vec2[l].t);
        }
    }
    mv_prof_end(c);
    have = std::min(have + 1, 2);
}
void extra_draw(ID3D11DeviceContext *c, ID3D11RenderTargetView *target, ID3D11ShaderResourceView *older, ID3D11ShaderResourceView *newest, float t, float past_rate, const ExtraProtect &p)
{
    ID3D11ShaderResourceView *in3[3] = {older, newest, dense.s}, *no3[3] = {};
    ID3D11UnorderedAccessView *nou = nullptr;
    c->CSSetSamplers(0, 1, &smp);
    c->CSSetConstantBuffers(0, 1, &cb);
    for (int i = 0; i < 3; i++)
    {
        float f[8] = {(float)W, (float)H, (float)lw[0], (float)lh[0], 480, 270, i == 1 ? 1.f : 0.f, i == 2 ? 1.f : 0.f};
        c->UpdateSubresource(cb, 0, nullptr, f, 0, 0);
        c->CSSetShader(i ? cs_wide : cs_still, nullptr, 0);
        c->CSSetShaderResources(0, i ? 1 : 3, i ? &still[i - 1].s : in3);
        c->CSSetUnorderedAccessViews(0, 1, &still[i].u, nullptr);
        c->Dispatch(60, 34, 1);
        c->CSSetUnorderedAccessViews(0, 1, &nou, nullptr);
        c->CSSetShaderResources(0, 3, no3);
    }
    const float accel = 0.5f; // how much of the change of the motion goes on
    struct { float w, h, bw, bh, t; UINT hud, text, step, cw, ch, dw, dh; float accel, past, pad[2]; } k = {(float)W, (float)H, (float)lw[0], (float)lh[0], t, p.hud_on, p.text_on, std::max(1u, p.step), p.cw, p.ch, p.dw, p.dh, before_ok ? accel : 0, past_rate, {0, 0}};
    c->UpdateSubresource(cb_draw, 0, nullptr, &k, 0, 0);
    D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
    ID3D11ShaderResourceView *s[9] = {older, newest, dense.s, p.hud, p.bits, p.block, still[2].s, before.s, state.s}, *none[9] = {};
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(vs, nullptr, 0);
    c->PSSetShader(ps, nullptr, 0);
    c->PSSetConstantBuffers(0, 1, &cb_draw);
    c->PSSetSamplers(0, 1, &smp);
    c->PSSetShaderResources(0, 9, s);
    c->RSSetViewports(1, &vp);
    c->OMSetRenderTargets(1, &target, nullptr);
    c->Draw(3, 0);
    ID3D11RenderTargetView *nort = nullptr;
    c->OMSetRenderTargets(1, &nort, nullptr);
    c->PSSetShaderResources(0, 9, none);
}
ID3D11ShaderResourceView *extra_motion(int *w, int *h)
{
    *w = lw[0];
    *h = lh[0];
    return dense.s;
}
void extra_repair(ID3D11DeviceContext *c, ID3D11ShaderResourceView *older, ID3D11ShaderResourceView *newest, ID3D11ShaderResourceView *made, bool strong, float t)
{
    float k[8] = {(float)W, (float)H, (float)lw[0], (float)lh[0], (float)rw, (float)rh, t, 0};
    c->UpdateSubresource(cb, 0, nullptr, k, 0, 0);
    ID3D11ShaderResourceView *in[5] = {older, newest, made, dense.s, dense2.s}, *none[5] = {};
    ID3D11UnorderedAccessView *u[2] = {fix_motion.u, fix_raw.u}, *nou[2] = {};
    c->CSSetSamplers(0, 1, &smp);
    c->CSSetConstantBuffers(0, 1, &cb);
    c->CSSetShader(strong ? cs_solve_strong : cs_solve, nullptr, 0);
    c->CSSetShaderResources(0, 5, in);
    c->CSSetUnorderedAccessViews(0, 2, u, nullptr);
    c->Dispatch((UINT)(rw + 7) / 8, (UINT)(rh + 7) / 8, 1);
    c->CSSetUnorderedAccessViews(0, 2, nou, nullptr);
    c->CSSetShaderResources(0, 5, none);
    c->CSSetShader(cs_soft, nullptr, 0);
    c->CSSetShaderResources(0, 1, &fix_raw.s);
    c->CSSetUnorderedAccessViews(1, 1, &fix_weight.u, nullptr);
    c->Dispatch((UINT)(rw + 7) / 8, (UINT)(rh + 7) / 8, 1);
    c->CSSetUnorderedAccessViews(1, 1, nou, nullptr);
    c->CSSetShaderResources(0, 1, none);
}
// 12-07: motion vectors for AMD FSR FG. Its own frame generation took zero motion (like a game standing still); the motion
// search of the repair pass is already there: made full size and in pixels of the frame, newest -> older (as FidelityFX wants).
static const char mv_src[] = "cbuffer M:register(b0){float2 size;float2 k;};Texture2D<float2> D:register(t0);SamplerState lin:register(s0);RWTexture2D<float2> Out:register(u0);"
    "[numthreads(8,8,1)]void mvup(uint3 id:SV_DispatchThreadID){if(id.x>=(uint)size.x||id.y>=(uint)size.y)return;Out[id.xy]=D.SampleLevel(lin,(float2(id.xy)+0.5)/size,0)*k;}"
    /* 12-07 (sample video, head turning in front of a window): the blended vectors at the edge of a moving figure dragged the
       background behind it into square pieces (AMD FSR FG; with no vectors: none, only a soft ghost). Each place now takes, of the
       nine vectors around it, the one under which its own small patch matches the older picture best: the figure's motion stays
       on the figure, the background's on the background. */
    "Texture2D<float> N:register(t1);Texture2D<float> O:register(t2);"
    "[numthreads(8,8,1)]void mvpick(uint3 id:SV_DispatchThreadID){if(id.x>=(uint)size.x||id.y>=(uint)size.y)return;uint dw,dh;D.GetDimensions(dw,dh);float2 ds=float2(dw,dh),r=1.0/ds;"
    "float2 q=(float2(id.xy)+0.5)/size*ds;int2 c=int2(floor(q));float best=1e9;float2 bv=D.SampleLevel(lin,q*r,0);"
    "[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){float2 v=D[clamp(c+int2(i,j),int2(0,0),int2(dw,dh)-1)];float e=0;"
    "[unroll]for(int y=-1;y<=1;y++)[unroll]for(int x=-1;x<=1;x++){float2 a=q+float2(x,y);e+=abs(N.SampleLevel(lin,a*r,0)-O.SampleLevel(lin,(a+v)*r,0));}"
    "e+=0.002*length(v-bv);if(e<best){best=e;bv=v;}}Out[id.xy]=bv*k;}"
    /* 1.1.7 (12-09): the pick above compares patches of the motion search's size (360 lines: a place 6x6 pixels wide at 4K, the
       patch 18x18), so a whole block took one motion and thin railings came out as square pieces in AMD FSR FG. Here every 2x2
       pixels of the full picture choose, among the ten motions around them, the one under which their own 5x5-pixel patch of
       the full-size originals matches best (our own: candidate motions from the coarse search, chosen on the full picture). */
    "Texture2D<float4> NF:register(t3);Texture2D<float4> OF:register(t4);Texture2D<float2> GM:register(t5);cbuffer B:register(b1){float2 GB;float2 pad2;};"
    "float LN(float2 p,float2 ir){return dot(NF.SampleLevel(lin,p*ir,0).rgb,float3(0.299,0.587,0.114));}"
    "float LO(float2 p,float2 ir){return dot(OF.SampleLevel(lin,p*ir,0).rgb,float3(0.299,0.587,0.114));}"
    "[numthreads(8,8,1)]void mvfine(uint3 id:SV_DispatchThreadID){uint2 o=id.xy*2;if(o.x>=(uint)size.x||o.y>=(uint)size.y)return;uint dw,dh;D.GetDimensions(dw,dh);"
    "float2 ds=float2(dw,dh),ir=1.0/size,pc=float2(o)+1.0,q=pc/size*ds;int2 c=int2(floor(q));float n[9];"
    "[unroll]for(int t=0;t<9;t++)n[t]=LN(pc+float2(t%3-1,t/3-1)*2.0,ir);"
    "float2 v0=D.SampleLevel(lin,q/ds,0)*k;float2 bv=v0;float best=0;"
    "[unroll]for(int t0=0;t0<9;t0++)best+=abs(n[t0]-LO(pc+float2(t0%3-1,t0/3-1)*2.0+v0,ir));"
    "[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){float2 v=D[clamp(c+int2(i,j),int2(0,0),int2(dw,dh)-1)]*k;float e=0.002*length(v-v0);"
    "[unroll]for(int t1=0;t1<9;t1++)e+=abs(n[t1]-LO(pc+float2(t1%3-1,t1/3-1)*2.0+v,ir));if(e<best){best=e;bv=v;}}"
    /* thin bars all alike (railings) also match the next bar under a wrong motion; the camera's motion (median of the picture)
       is taken wherever it matches nearly as well as the best (tests only, PKAPP_MV_CAM: off by default, see cb_gb) */
    "{float2 g=GM[uint2(0,0)]*k;float eg=0;[unroll]for(int t2=0;t2<9;t2++)eg+=abs(n[t2]-LO(pc+float2(t2%3-1,t2/3-1)*2.0+g,ir));if(eg<=best*GB.x+GB.y)bv=g;}"
    "[unroll]for(int y=0;y<2;y++)[unroll]for(int x=0;x<2;x++){uint2 w=o+uint2(x,y);if(w.x<(uint)size.x&&w.y<(uint)size.y)Out[w]=bv;}}";
static ID3D11ComputeShader *cs_mvup, *cs_mvpick, *cs_mvfine, *cs_mvglobal, *cs_mvdepth;
// 12-07 evening: a depth for AMD FSR FG from the motion (the same rule as in the engine's FSR 3, fsr3_engine.cpp): what moves like
// most of the picture (the camera) is far, what moves differently is near. With one far plane everywhere FSR could not tell what
// is in front at the edge of a moving thing (square pieces beside the head, the background twice behind a pillar).
static const char depth_src[] = "cbuffer M:register(b0){float2 size;float2 k;float nearPx;float3 pad;float4 q;};Texture2D<float2> D:register(t0);RWTexture2D<float2> G:register(u0);RWTexture2D<float> Out:register(u1);Texture2D<float2> Gs:register(t1);"
    /* one thread: the median of 16x9 samples of the motion (each direction on its own) */
    "[numthreads(1,1,1)]void mvglobal(uint3 id:SV_DispatchThreadID){uint dw,dh;D.GetDimensions(dw,dh);float x[144],y[144];int n=0;"
    "for(int j=0;j<9;j++)for(int i=0;i<16;i++){float2 v=D[uint2((i+0.5)*dw/16,(j+0.5)*dh/9)];x[n]=v.x;y[n]=v.y;n++;}"
    "float mx=0,my=0;for(int a=0;a<144;a++){int lx=0,ly=0,ex=0,ey=0;for(int b=0;b<144;b++){lx+=x[b]<x[a]?1:0;ex+=x[b]<=x[a]?1:0;ly+=y[b]<y[a]?1:0;ey+=y[b]<=y[a]?1:0;}if(lx<=72&&ex>72)mx=x[a];if(ly<=72&&ey>72)my=y[a];}G[uint2(0,0)]=float2(mx,my);}"
    /* 12-23 (RX 6600: this motion took 10 ms on the card at full clock, 2.1 on an RTX 3050 Ti laptop; two AMD cards of 2 and 28 units alike):
       the median above runs its 20736 steps one after another on one thread, twice a pair. Here each sample's rank is counted by its own
       thread, the same value comes out. PKAPP_MV_ONE=1 (tests): the single thread. */
    "groupshared float gx[144];groupshared float gy[144];groupshared float2 gm;"
    "[numthreads(144,1,1)]void mvglobal_par(uint t:SV_GroupIndex){uint dw,dh;D.GetDimensions(dw,dh);"
    "float2 v=D[uint2((t%16+0.5)*dw/16,(t/16+0.5)*dh/9)];gx[t]=v.x;gy[t]=v.y;if(t==0)gm=0;GroupMemoryBarrierWithGroupSync();"
    "int lx=0,ly=0,ex=0,ey=0;[loop]for(int b=0;b<144;b++){float x=gx[b],y=gy[b];lx+=x<v.x?1:0;ex+=x<=v.x?1:0;ly+=y<v.y?1:0;ey+=y<=v.y?1:0;}"
    "if(lx<=72&&ex>72)gm.x=v.x;if(ly<=72&&ey>72)gm.y=v.y;GroupMemoryBarrierWithGroupSync();if(t==0)G[uint2(0,0)]=gm;}"
    "[numthreads(8,8,1)]void mvdepth(uint3 id:SV_DispatchThreadID){if(id.x>=(uint)size.x||id.y>=(uint)size.y)return;uint dw,dh;D.GetDimensions(dw,dh);"
    "float2 v=D[min(uint2((float2(id.xy)+0.5)/size*float2(dw,dh)),uint2(dw,dh)-1)];float2 g=Gs[uint2(0,0)];float d=length((v-g)*k);float np=max(nearPx,pad.x*length(g*k));Out[id.xy]=pad.y>0?1-0.8*saturate(log2(1+d/pad.y)/log2(1+1000/pad.y)):1-0.8*saturate(d/np)-(pad.z>0?pad.z*saturate(log2(1+max(d-np,0)/np)/log2(1+q.x/np)):0);}";
static Tex mv_global;
static const char *median_entry() { static const bool one = GetEnvironmentVariableW(L"PKAPP_MV_ONE", nullptr, 0) != 0; return one ? "mvglobal" : "mvglobal_par"; }
static ID3D11Buffer *cb_mv;
// 12-07 night: places just uncovered (background coming out from behind a moving figure) have no true match in the older picture,
// so the motion search gives them the figure's motion or a mix, and FSR FG drags the figure's edge across them (the "jelly" and the
// pieces beside the head). Such a place is found by the two directions disagreeing (newer -> older, then back older -> newer, does
// not come home); it then takes the motion of a nearby place whose two directions agree and whose brightness is closest to its own
// (the background next to it). Our own version of the idea (an uncovered place borrows trusted background motion).
static const char fill_src[] = "cbuffer F:register(b0){float2 size;float2 pad;};Texture2D<float2> D:register(t0);Texture2D<float2> B:register(t1);Texture2D<float> N:register(t2);"
    "SamplerState lin:register(s0);RWTexture2D<float2> Out:register(u0);"
    "float fb(int2 p){float2 v=D[p];float2 w=B.SampleLevel(lin,(float2(p)+0.5+v)/size,0);return length(v+w)/(1.0+0.1*length(v));}"
    "[numthreads(8,8,1)]void mvfill(uint3 id:SV_DispatchThreadID){if(id.x>=(uint)size.x||id.y>=(uint)size.y)return;int2 p=int2(id.xy),hi=int2(size)-1;float2 v=D[p];"
    "if(fb(p)<1.0){Out[p]=v;return;}float n0=N[p];float best=0.12;float2 bv=v;"
    "const int2 dir[8]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1),int2(1,1),int2(-1,1),int2(1,-1),int2(-1,-1)};const int rad[5]={2,4,7,11,16};"
    "[unroll]for(int r=0;r<5;r++)[unroll]for(int i=0;i<8;i++){int2 c=clamp(p+dir[i]*rad[r],int2(0,0),hi);if(fb(c)<0.7){float e=abs(N[c]-n0)+0.003*rad[r];if(e<best){best=e;bv=D[c];}}}"
    "Out[p]=bv;}";
static ID3D11ComputeShader *cs_mvfill;
static ID3D11Buffer *cb_fill;
static Tex mv_fill;
static int fill_w, fill_h;
static ID3D11ShaderResourceView *mv_used_srv; // the coarse motion the last extra_motion_out used (filled or not), for extra_depth_out
static bool fill_on() { static const int on = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_MV_FILL", e, 4) ? e[0] - L'0' : 1; }(); return on != 0; }
// 12-07 night: the motion and depth shaders compiled when the engine opens, not at the first pair (that took 400 ms there: the
// picture stood still once right after the start).
static void mv_smooth(ID3D11DeviceContext *c, ID3D11UnorderedAccessView *out, int w, int h, ID3D11Device *warm = nullptr);
static bool smooth_fam; // the default smoothing is for FSR 3 / AMD only
void extra_mv_smooth_default(bool on) { smooth_fam = on; }
bool extra_mv_warm(ID3D11Device *d)
{
    if (!d) return false;
    if (!cs_mvup)
    {
        D3D11_BUFFER_DESC b{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        if (!(make(d, "mvup", &cs_mvup, mv_src) && make(d, "mvpick", &cs_mvpick, mv_src) && SUCCEEDED(d->CreateBuffer(&b, nullptr, &cb_mv))))
        { drop(cs_mvup); drop(cs_mvpick); drop(cb_mv); return false; }
    }
    if (!cs_mvfine) make(d, "mvfine", &cs_mvfine, mv_src);
    if (!cs_mvfill)
    {
        D3D11_BUFFER_DESC b{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        if (!(make(d, "mvfill", &cs_mvfill, fill_src) && SUCCEEDED(d->CreateBuffer(&b, nullptr, &cb_fill)))) { drop(cs_mvfill); drop(cb_fill); }
    }
    if (!cs_mvdepth)
    {
        if (!(make(d, median_entry(), &cs_mvglobal, depth_src) && make(d, "mvdepth", &cs_mvdepth, depth_src) && make_tex(d, mv_global, 1, 1, DXGI_FORMAT_R32G32_FLOAT)))
        { drop(cs_mvglobal); drop(cs_mvdepth); return false; }
    }
    mv_smooth(nullptr, nullptr, 0, 0, d);
    return true;
}
// 12-08 (tests only): PKAPP_MV_DUMP=folder writes, per pair, the motion used and both brightness pictures (raw, base size) to
// look at offline. At most 900 pairs.
static void dump_one(ID3D11DeviceContext *c, ID3D11ShaderResourceView *v, FILE *f)
{
    ID3D11Resource *r = nullptr;
    v->GetResource(&r);
    ID3D11Texture2D *t = nullptr;
    if (r) r->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&t);
    drop(r);
    if (!t) return;
    D3D11_TEXTURE2D_DESC d;
    t->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device *dev = nullptr;
    c->GetDevice(&dev);
    ID3D11Texture2D *s = nullptr;
    if (dev && SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &s)))
    {
        c->CopyResource(s, t);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(c->Map(s, 0, D3D11_MAP_READ, 0, &m)))
        {
            UINT row = d.Width * (d.Format == DXGI_FORMAT_R16_UNORM ? 2 : 4);
            for (UINT y = 0; y < d.Height; y++) fwrite((const char *)m.pData + (size_t)y * m.RowPitch, 1, row, f);
            c->Unmap(s, 0);
        }
    }
    drop(s);
    drop(dev);
    drop(t);
}
static int dump_last = -1; // the number of the pair dumped last
static void dump_motion(ID3D11DeviceContext *c, ID3D11ShaderResourceView *mv)
{
    static wchar_t dir[260];
    static int n = -1;
    if (n < 0) n = GetEnvironmentVariableW(L"PKAPP_MV_DUMP", dir, 260) ? 0 : 1 << 30;
    if (n >= 900) return;
    wchar_t p[300];
    dump_last = n;
    swprintf(p, 300, L"%ls\\%04d-%dx%d.raw", dir, n++, lw[0], lh[0]);
    FILE *f = _wfopen(p, L"wb");
    if (!f) return;
    dump_one(c, mv, f);
    dump_one(c, pyr[turn][0].s, f);
    dump_one(c, pyr[turn ^ 1][0].s, f);
    fclose(f);
}
// 12-10 night (tests only): PKAPP_MV_DUMP_OUT="A B" also writes the motion handed out (and the depth) of pairs A..B of the dump
static void dump_res(ID3D11DeviceContext *c, ID3D11UnorderedAccessView *u, const wchar_t *tag)
{
    static int a = -1, b = -2;
    static wchar_t dir[260];
    static const bool on = [] { wchar_t e[64]; if (!GetEnvironmentVariableW(L"PKAPP_MV_DUMP_OUT", e, 64) || !GetEnvironmentVariableW(L"PKAPP_MV_DUMP", dir, 260)) return false; swscanf(e, L"%d %d", &a, &b); return true; }();
    if (!on || dump_last < a || dump_last > b || !u) return;
    ID3D11Resource *r = nullptr;
    u->GetResource(&r);
    ID3D11Texture2D *t = nullptr;
    if (r) r->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&t);
    drop(r);
    if (!t) return;
    D3D11_TEXTURE2D_DESC d;
    t->GetDesc(&d);
    D3D11_TEXTURE2D_DESC sdsc = d;
    sdsc.Usage = D3D11_USAGE_STAGING; sdsc.BindFlags = 0; sdsc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sdsc.MiscFlags = 0;
    ID3D11Device *dev = nullptr;
    c->GetDevice(&dev);
    ID3D11Texture2D *s = nullptr;
    if (dev && SUCCEEDED(dev->CreateTexture2D(&sdsc, nullptr, &s)))
    {
        c->CopyResource(s, t);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(c->Map(s, 0, D3D11_MAP_READ, 0, &m)))
        {
            wchar_t p[300];
            swprintf(p, 300, L"%ls\\%04d-%ls-%dx%d-f%d.raw", dir, dump_last, tag, d.Width, d.Height, (int)d.Format);
            FILE *f = _wfopen(p, L"wb");
            if (f) { for (UINT y = 0; y < d.Height; y++) fwrite((const char *)m.pData + (size_t)y * m.RowPitch, 1, d.Width * 4, f); fclose(f); }
            c->Unmap(s, 0);
        }
    }
    drop(s);
    drop(dev);
    drop(t);
}
static ID3D11ShaderResourceView *sm_img, *sm_old; // the newest and the older 640x360 picture, for M=4 with F or P
bool extra_motion_out(ID3D11DeviceContext *c, ID3D11UnorderedAccessView *out, int w, int h, float scale, ID3D11ShaderResourceView *newest, ID3D11ShaderResourceView *older)
{
    if (!dense.t || !flow_ok || lw[0] <= 0 || lh[0] <= 0 || !out) return false;
    if (!cs_mvup)
    {
        ID3D11Device *d = nullptr;
        c->GetDevice(&d);
        D3D11_BUFFER_DESC b{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        bool ok = d && make(d, "mvup", &cs_mvup, mv_src) && make(d, "mvpick", &cs_mvpick, mv_src) && SUCCEEDED(d->CreateBuffer(&b, nullptr, &cb_mv));
        drop(d);
        if (!ok) { drop(cs_mvup); drop(cs_mvpick); drop(cb_mv); return false; }
    }
    struct { float w, h, kx, ky; } k = {(float)w, (float)h, scale * (float)w / (float)lw[0], scale * (float)h / (float)lh[0]};
    c->UpdateSubresource(cb_mv, 0, nullptr, &k, 0, 0);
    static const bool plain = GetEnvironmentVariableW(L"PKAPP_MV_PLAIN", nullptr, 0) != 0; // tests: the blended vectors of before
    ID3D11ShaderResourceView *coarse = dense.s;
    if (fill_on() && flow2_ok && dense2.s && cs_mvfill && cb_fill)
    {
        if (fill_w != lw[0] || fill_h != lh[0])
        {
            free_tex(mv_fill);
            ID3D11Device *d = nullptr;
            c->GetDevice(&d);
            if (d && make_tex(d, mv_fill, lw[0], lh[0], DXGI_FORMAT_R16G16_FLOAT)) { fill_w = lw[0]; fill_h = lh[0]; }
            drop(d);
        }
        if (mv_fill.u)
        {
            struct { float w, h, p0, p1; } f = {(float)lw[0], (float)lh[0], 0, 0};
            c->UpdateSubresource(cb_fill, 0, nullptr, &f, 0, 0);
            ID3D11ShaderResourceView *fi[3] = {dense.s, dense2.s, pyr[turn][0].s}, *fn[3] = {};
            ID3D11UnorderedAccessView *nu = nullptr;
            c->CSSetShader(cs_mvfill, nullptr, 0);
            c->CSSetConstantBuffers(0, 1, &cb_fill);
            c->CSSetSamplers(0, 1, &smp);
            c->CSSetShaderResources(0, 3, fi);
            c->CSSetUnorderedAccessViews(0, 1, &mv_fill.u, nullptr);
            c->Dispatch((UINT)(lw[0] + 7) / 8, (UINT)(lh[0] + 7) / 8, 1);
            c->CSSetUnorderedAccessViews(0, 1, &nu, nullptr);
            c->CSSetShaderResources(0, 3, fn);
            coarse = mv_fill.s;
        }
    }
    mv_used_srv = coarse;
    dump_motion(c, coarse);
    c->UpdateSubresource(cb_mv, 0, nullptr, &k, 0, 0);
    static const bool fine_off = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_MV_FINE", e, 4) && e[0] == L'0'; }(); // tests: the pick of 12-07
    const bool fine = !plain && !fine_off && cs_mvfine && newest && older && cs_mvglobal && mv_global.u;
    static ID3D11Buffer *cb_gb;
    if (fine)
    {
        // the camera's motion first (the same median as the depth's), for the pick below
        ID3D11ShaderResourceView *g_in[1] = {coarse}, *g_none[1] = {};
        ID3D11UnorderedAccessView *g_u[2] = {mv_global.u, nullptr}, *g_nou[2] = {};
        c->CSSetShader(cs_mvglobal, nullptr, 0);
        c->CSSetShaderResources(0, 1, g_in);
        c->CSSetUnorderedAccessViews(0, 2, g_u, nullptr);
        c->Dispatch(1, 1, 1);
        c->CSSetUnorderedAccessViews(0, 2, g_nou, nullptr);
        c->CSSetShaderResources(0, 1, g_none);
        if (!cb_gb)
        {
            ID3D11Device *d = nullptr;
            c->GetDevice(&d);
            static float gb[4] = {0.f, -1.f, 0, 0}; // off: on the railing (15 fps sample) it made more broken bars and the error grew (0.106 -> 0.115)
            wchar_t e[32]; // tests: PKAPP_MV_CAM="factor add"
            if (GetEnvironmentVariableW(L"PKAPP_MV_CAM", e, 32)) swscanf(e, L"%f %f", &gb[0], &gb[1]);
            D3D11_BUFFER_DESC b{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
            D3D11_SUBRESOURCE_DATA sd{gb, 0, 0};
            if (d) d->CreateBuffer(&b, &sd, &cb_gb);
            drop(d);
        }
    }
    ID3D11ShaderResourceView *none[6] = {}, *in[6] = {coarse, pyr[turn][0].s, pyr[turn ^ 1][0].s, newest, older, fine ? mv_global.s : nullptr};
    ID3D11UnorderedAccessView *nou = nullptr;
    c->CSSetShader(plain ? cs_mvup : fine ? cs_mvfine : cs_mvpick, nullptr, 0);
    c->CSSetConstantBuffers(0, 1, &cb_mv);
    c->CSSetSamplers(0, 1, &smp);
    c->CSSetShaderResources(0, 6, in);
    if (fine && cb_gb) c->CSSetConstantBuffers(1, 1, &cb_gb);
    c->CSSetUnorderedAccessViews(0, 1, &out, nullptr);
    if (fine) c->Dispatch((UINT)(w + 15) / 16, (UINT)(h + 15) / 16, 1);
    else c->Dispatch((UINT)(w + 7) / 8, (UINT)(h + 7) / 8, 1);
    c->CSSetUnorderedAccessViews(0, 1, &nou, nullptr);
    c->CSSetShaderResources(0, 6, none);
    sm_img = pyr[turn][0].s;
    sm_old = pyr[turn ^ 1][0].s;
    mv_smooth(c, out, w, h);
    dump_res(c, out, L"out");
    return true;
}
// 12-09 night (tests, PKAPP_MV_SMOOTH="T S R M"): FSR 3 / AMD scatter the pictures along the game motion; where neighbouring
// motions differ a lot (a railing of thin bars in front of water, matched to the next bar here and there) the scattered picture
// has holes, and FSR fills them in square pieces. Where the motions around a pixel (R samples each side, S px apart) differ by more
// than T px, the motion is pulled toward their mean (M=0) or median (M=1), fully at 2T.
static const char smooth_src[] =
    "cbuffer P:register(b0){float T;float S;float R;float M;float C;float3 pad;};Texture2D<float2> I:register(t0);RWTexture2D<float2> O:register(u0);"
    "[numthreads(8,8,1)]void mvsmooth(uint3 id:SV_DispatchThreadID){uint w,h;I.GetDimensions(w,h);if(id.x>=w||id.y>=h)return;int2 p=id.xy,hi=int2(w,h)-1;"
    "float2 v0=I[p],m=0;float d=0,n=0;float xs[25],ys[25];int r=(int)R;"
    "[loop]for(int y=-r;y<=r;y++)[loop]for(int x=-r;x<=r;x++){float2 v=I[clamp(p+int2(x,y)*(int)S,int2(0,0),hi)];m+=v;d=max(d,abs(v.x-v0.x)+abs(v.y-v0.y));xs[n]=v.x;ys[n]=v.y;n+=1;}"
    "m/=n;if(M>0.5){int c=(int)n/2;[loop]for(int i=0;i<=c;i++)[loop]for(int j=i+1;j<(int)n;j++){if(xs[j]<xs[i]){float t=xs[i];xs[i]=xs[j];xs[j]=t;}if(ys[j]<ys[i]){float t=ys[i];ys[i]=ys[j];ys[j]=t;}}m=float2(xs[c],ys[c]);}"
    "float k=saturate((d-T)/max(T,0.01));"
    /* M=2: only where the motions change back and forth (a railing), not at one edge (a person): count the changes along the rows
       and columns of the samples (40 pairs at R=2), none below C, all from 2C */
    "if(M>1.5){float t=0;[loop]for(int a=-r;a<=r;a++)[loop]for(int b=-r;b<r;b++){float2 h0=I[clamp(p+int2(b,a)*(int)S,int2(0,0),hi)],h1=I[clamp(p+int2(b+1,a)*(int)S,int2(0,0),hi)];"
    "float2 u0=I[clamp(p+int2(a,b)*(int)S,int2(0,0),hi)],u1=I[clamp(p+int2(a,b+1)*(int)S,int2(0,0),hi)];t+=(abs(h0.x-h1.x)+abs(h0.y-h1.y)>T?1:0)+(abs(u0.x-u1.x)+abs(u0.y-u1.y)>T?1:0);}"
    "k*=saturate((t-C)/max(C,1.0));}"
    "O[p]=lerp(v0,m,k);}";
// M=3: the same on a grid (one motion every S px): mean and how often the motions change back and forth, once a grid cell; each
// pixel then takes it bilinearly and moves toward the mean by how far it is from it (T) times that share. ~0.2 ms at 4K.
static const char grid_src[] =
    "cbuffer P:register(b0){float T;float S;float R;float M;float C;float F;float P;float pad;};SamplerState lin:register(s0);Texture2D<float> Im:register(t3);Texture2D<float> Io:register(t4);"
    "Texture2D<float2> I:register(t0);Texture2D<float2> G:register(t1);Texture2D<float4> St:register(t2);RWTexture2D<float2> GO:register(u0);RWTexture2D<float4> SO:register(u1);RWTexture2D<float2> O:register(u2);"
    "[numthreads(8,8,1)]void mvgrid(uint3 id:SV_DispatchThreadID){uint w,h,gw,gh;I.GetDimensions(w,h);GO.GetDimensions(gw,gh);if(id.x>=gw||id.y>=gh)return;"
    " GO[id.xy]=I[min(uint2((float2(id.xy)+0.5)*S),uint2(w,h)-1)];}"
    "[numthreads(8,8,1)]void mvstat(uint3 id:SV_DispatchThreadID){uint gw,gh;G.GetDimensions(gw,gh);if(id.x>=gw||id.y>=gh)return;int2 p=id.xy,hi=int2(gw,gh)-1;int r=(int)R;"
    " float2 m=0;float n=0,t=0;[loop]for(int y=-r;y<=r;y++)[loop]for(int x=-r;x<=r;x++){float2 v=G[clamp(p+int2(x,y),int2(0,0),hi)];m+=v;n+=1;"
    "  if(x<r){float2 v1=G[clamp(p+int2(x+1,y),int2(0,0),hi)];t+=abs(v.x-v1.x)+abs(v.y-v1.y)>T?1:0;}if(y<r){float2 v1=G[clamp(p+int2(x,y+1),int2(0,0),hi)];t+=abs(v.x-v1.x)+abs(v.y-v1.y)>T?1:0;}}"
    " m/=n;if(M>3.5){float2 md=m;float bx=1e9,by=1e9;[loop]for(int j=-r;j<=r;j++)[loop]for(int i=-r;i<=r;i++){float2 a=G[clamp(p+int2(i,j),int2(0,0),hi)];float lx=0,ly=0;"
    "  [loop]for(int y2=-r;y2<=r;y2++)[loop]for(int x2=-r;x2<=r;x2++){float2 b=G[clamp(p+int2(x2,y2),int2(0,0),hi)];lx+=b.x<a.x?1:(b.x==a.x?0.5:0);ly+=b.y<a.y?1:(b.y==a.y?0.5:0);}"
    "  float ex=abs(lx-0.5*(n-1)),ey=abs(ly-0.5*(n-1));if(ex<bx){bx=ex;md.x=a.x;}if(ey<by){by=ey;md.y=a.y;}}m=md;}"
    " float g=saturate((t-C)/max(C,1.0));"
    /* F>0: also only where the picture has many thin lines (a railing, leaves), not on the smooth side of a car: the share of
       pixels of the 640x360 picture in the cell's area that are darker or lighter than both neighbours 2 px away */
    " if(F>0){uint w,h,iw,ih;I.GetDimensions(w,h);Im.GetDimensions(iw,ih);float sc=float(iw)/float(w);float2 cc=(float2(p)+0.5)*S*sc;int hw=max(2,(int)(S*(R+0.5)*sc));"
    "  float th=12.0/255.0,nt=0,na=0;[loop]for(int yy=-hw;yy<=hw;yy+=2)[loop]for(int xx=-hw;xx<=hw;xx+=1){int2 q=clamp(int2(cc)+int2(xx,yy),int2(2,2),int2(iw,ih)-3);"
    "   float v=Im[q],l=Im[q-int2(2,0)],rr=Im[q+int2(2,0)],u=Im[q-int2(0,2)],dd=Im[q+int2(0,2)];"
    "   nt+=((v-l>th&&v-rr>th)||(l-v>th&&rr-v>th)||(v-u>th&&v-dd>th)||(u-v>th&&dd-v>th))?1:0;na+=1;}"
    "  g*=saturate((nt/na-F)/F);}"
    " SO[id.xy]=float4(m,g,0);}"
    "[numthreads(8,8,1)]void mvapply(uint3 id:SV_DispatchThreadID){uint w,h,gw,gh;I.GetDimensions(w,h);G.GetDimensions(gw,gh);if(id.x>=w||id.y>=h)return;"
    " float2 v0=I[id.xy];float4 st=St.SampleLevel(lin,(float2(id.xy)+0.5)/(float2(gw,gh)*S),0);float d=abs(v0.x-st.x)+abs(v0.y-st.y);"
    " float k=st.z*saturate((d-T)/max(T,0.01));"
    /* P>0: only where the picture agrees: the mean difference of 3x3 points of the 640x360 pictures (newest at p, older at p+v)
       for the mean motion may be at most P above the one for the pixel's own (a railing: both fit about as well; the edge of a car:
       the mean motion does not fit) */
    " if(P>0&&k>0){uint iw,ih;Im.GetDimensions(iw,ih);float2 sc=float2(iw,ih)/float2(w,h),pp=(float2(id.xy)+0.5)*sc,a0=v0*sc,a1=st.xy*sc,px=1.0/float2(iw,ih);float c0=0,c1=0;"
    "  [unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){float2 q=pp+float2(i,j)*1.5;float n=Im.SampleLevel(lin,q*px,0);c0+=abs(n-Io.SampleLevel(lin,(q+a0)*px,0));c1+=abs(n-Io.SampleLevel(lin,(q+a1)*px,0));}"
    "  k*=saturate(1-(c1-c0)/9.0/P);}"
    " O[id.xy]=lerp(v0,st.xy,k);}";
static ID3D11ComputeShader *cs_mvgrid, *cs_mvstat, *cs_mvapply;
static Tex sm_grid, sm_stat;
static ID3D11ComputeShader *cs_mvsmooth;
static ID3D11Buffer *cb_smooth;
static ID3D11Texture2D *smooth_tmp;
static ID3D11ShaderResourceView *smooth_srv;
// warm: only make the shaders and the constants (when the engine opens)
static void mv_smooth(ID3D11DeviceContext *c, ID3D11UnorderedAccessView *out, int w, int h, ID3D11Device *warm)
{
    // 12-10: on by default as "6 16 2 4 10" for FSR 3 and AMD (not DLSS FG: not measured there); PKAPP_MV_SMOOTH still sets it
    // for every model, and PKAPP_MV_SMOOTH=0 turns it off
    static float prm[8] = {6, 16, 2, 4, 10, 0, 0, 0};
    static bool given = false;
    static const bool on = [] { wchar_t e[64]; if (!GetEnvironmentVariableW(L"PKAPP_MV_SMOOTH", e, 64)) { logf("motion: smoothing default 6 16 2 4 10 (FSR 3 / AMD)"); return true; } given = true; prm[0] = 0; prm[1] = 8; prm[2] = 2; swscanf(e, L"%f %f %f %f %f %f %f", &prm[0], &prm[1], &prm[2], &prm[3], &prm[4], &prm[5], &prm[6]); prm[2] = std::min(prm[3] > 2.5f ? 4.f : 2.f, std::max(1.f, prm[2])); logf("motion: smoothing for FSR on (T %.1f, S %.0f, R %.0f, mode %.0f, C %.0f, F %.2f, P %.3f)", prm[0], prm[1], prm[2], prm[3], prm[4], prm[5], prm[6]); return prm[0] > 0; }();
    if (!on || (!warm && !given && !smooth_fam)) return;
    ID3D11Device *d = nullptr;
    if (warm) { d = warm; d->AddRef(); }
    else c->GetDevice(&d);
    if (!d) return;
    if (!cb_smooth) // 12-10: was keyed on cs_mvsmooth, which the grid modes never make: a new buffer every pair
    {
        D3D11_BUFFER_DESC b{32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        D3D11_SUBRESOURCE_DATA sd{prm, 0, 0};
        if ((prm[3] < 2.5f && !make(d, "mvsmooth", &cs_mvsmooth, smooth_src)) || FAILED(d->CreateBuffer(&b, &sd, &cb_smooth))) { drop(d); return; }
        if (prm[3] > 2.5f && !cs_mvgrid) { make(d, "mvgrid", &cs_mvgrid, grid_src); make(d, "mvstat", &cs_mvstat, grid_src); make(d, "mvapply", &cs_mvapply, grid_src); }
    }
    if (warm) { drop(d); return; }
    ID3D11Resource *r = nullptr;
    out->GetResource(&r);
    D3D11_TEXTURE2D_DESC td{};
    static_cast<ID3D11Texture2D *>(r)->GetDesc(&td);
    if (smooth_tmp) { D3D11_TEXTURE2D_DESC od{}; smooth_tmp->GetDesc(&od); if (od.Width != td.Width || od.Height != td.Height) { drop(smooth_srv); drop(smooth_tmp); } }
    if (!smooth_tmp)
    {
        D3D11_TEXTURE2D_DESC nd = td;
        nd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        nd.MiscFlags = 0;
        if (FAILED(d->CreateTexture2D(&nd, nullptr, &smooth_tmp)) || FAILED(d->CreateShaderResourceView(smooth_tmp, nullptr, &smooth_srv))) { drop(smooth_tmp); drop(r); drop(d); return; }
    }
    drop(d);
    c->CopyResource(smooth_tmp, r);
    drop(r);
    ID3D11ShaderResourceView *none = nullptr;
    ID3D11UnorderedAccessView *nou = nullptr;
    if (prm[3] > 2.5f)
    {
        const int gw = (int)((w + prm[1] - 1) / prm[1]), gh = (int)((h + prm[1] - 1) / prm[1]);
        ID3D11Device *dv = nullptr;
        c->GetDevice(&dv);
        if (!cs_mvgrid && dv) { make(dv, "mvgrid", &cs_mvgrid, grid_src); make(dv, "mvstat", &cs_mvstat, grid_src); make(dv, "mvapply", &cs_mvapply, grid_src); }
        if (dv && sm_grid.t) { D3D11_TEXTURE2D_DESC gd{}; sm_grid.t->GetDesc(&gd); if ((int)gd.Width != gw || (int)gd.Height != gh) { free_tex(sm_grid); free_tex(sm_stat); } }
        if (dv && !sm_grid.t) { make_tex(dv, sm_grid, gw, gh, DXGI_FORMAT_R16G16_FLOAT); make_tex(dv, sm_stat, gw, gh, DXGI_FORMAT_R16G16B16A16_FLOAT); }
        drop(dv);
        if (!cs_mvgrid || !cs_mvstat || !cs_mvapply || !sm_grid.u || !sm_stat.u) return;
        ID3D11ShaderResourceView *n3[3] = {}, *i3[3] = {smooth_srv, nullptr, nullptr};
        ID3D11UnorderedAccessView *u3[3] = {sm_grid.u, nullptr, nullptr}, *nu3[3] = {};
        c->CSSetConstantBuffers(0, 1, &cb_smooth);
        c->CSSetSamplers(0, 1, &smp);
        c->CSSetShader(cs_mvgrid, nullptr, 0);
        c->CSSetShaderResources(0, 3, i3);
        c->CSSetUnorderedAccessViews(0, 3, u3, nullptr);
        c->Dispatch((UINT)(gw + 7) / 8, (UINT)(gh + 7) / 8, 1);
        c->CSSetUnorderedAccessViews(0, 3, nu3, nullptr);
        c->CSSetShaderResources(0, 3, n3);
        i3[0] = smooth_srv; i3[1] = sm_grid.s; u3[0] = nullptr; u3[1] = sm_stat.u;
        ID3D11ShaderResourceView *im = sm_img;
        c->CSSetShaderResources(3, 1, &im);
        c->CSSetShader(cs_mvstat, nullptr, 0);
        c->CSSetShaderResources(0, 3, i3);
        c->CSSetUnorderedAccessViews(0, 3, u3, nullptr);
        c->Dispatch((UINT)(gw + 7) / 8, (UINT)(gh + 7) / 8, 1);
        c->CSSetUnorderedAccessViews(0, 3, nu3, nullptr);
        c->CSSetShaderResources(0, 3, n3);
        im = nullptr;
        c->CSSetShaderResources(3, 1, &im);
        i3[0] = smooth_srv; i3[1] = sm_grid.s; i3[2] = sm_stat.s; u3[1] = nullptr; u3[2] = out;
        ID3D11ShaderResourceView *im2[2] = {sm_img, sm_old}, *no2[2] = {};
        c->CSSetShaderResources(3, 2, im2);
        c->CSSetShader(cs_mvapply, nullptr, 0);
        c->CSSetShaderResources(0, 3, i3);
        c->CSSetUnorderedAccessViews(0, 3, u3, nullptr);
        c->Dispatch((UINT)(w + 7) / 8, (UINT)(h + 7) / 8, 1);
        c->CSSetUnorderedAccessViews(0, 3, nu3, nullptr);
        c->CSSetShaderResources(0, 3, n3);
        c->CSSetShaderResources(3, 2, no2);
        return;
    }
    c->CSSetShader(cs_mvsmooth, nullptr, 0);
    c->CSSetConstantBuffers(0, 1, &cb_smooth);
    c->CSSetShaderResources(0, 1, &smooth_srv);
    c->CSSetUnorderedAccessViews(0, 1, &out, nullptr);
    c->Dispatch((UINT)(w + 7) / 8, (UINT)(h + 7) / 8, 1);
    c->CSSetUnorderedAccessViews(0, 1, &nou, nullptr);
    c->CSSetShaderResources(0, 1, &none);
}
// Fills the depth (R32, w x h) for the motion just written by extra_motion_out; nearPx: how far off the camera's motion is fully near.
bool extra_depth_out(ID3D11DeviceContext *c, ID3D11UnorderedAccessView *out, int w, int h, float nearPx)
{
    if (!dense.t || !flow_ok || !out || !cb_mv) return false;
    if (!cs_mvdepth)
    {
        ID3D11Device *d = nullptr;
        c->GetDevice(&d);
        bool ok = d && make(d, median_entry(), &cs_mvglobal, depth_src) && make(d, "mvdepth", &cs_mvdepth, depth_src) && make_tex(d, mv_global, 1, 1, DXGI_FORMAT_R32G32_FLOAT);
        drop(d);
        if (!ok) { drop(cs_mvglobal); drop(cs_mvdepth); return false; }
    }
    // 12-10 night (tests only): PKAPP_DEPTH_REL=r: full near only r times the camera's own motion off it (at least nearPx); in a fast
    // turn the background's own parts differ by tens of pixels and all came out near
    // PKAPP_DEPTH_LOG=c: instead, an order by how far off the camera's motion, on a log scale (c px: the first step, 1000 px: nearest),
    // so a figure (far off) stays in front of the background's own near parts (a little off) and those in front of the rest
    static const float lg = [] { wchar_t t[16]; return GetEnvironmentVariableW(L"PKAPP_DEPTH_LOG", t, 16) ? (float)_wtof(t) : 0.f; }();
    // PKAPP_DEPTH_TAIL=t: keep the near ramp, but past full near go on a little nearer (by up to t, log scale up to 1000 px), so two
    // near things (a figure far off the camera's motion, a pillar a little off) are not tied in front of each other
    static const float tail = [] { wchar_t t[16]; return GetEnvironmentVariableW(L"PKAPP_DEPTH_TAIL", t, 16) ? (float)_wtof(t) : 0.f; }();
    static const float rel = [] { wchar_t t[16]; return GetEnvironmentVariableW(L"PKAPP_DEPTH_REL", t, 16) ? (float)_wtof(t) : 0.f; }();
    // PKAPP_DEPTH_SPAN=px: where the tail reaches its end (default 1000 px)
    static const float span = [] { wchar_t t[16]; float v = GetEnvironmentVariableW(L"PKAPP_DEPTH_SPAN", t, 16) ? (float)_wtof(t) : 0.f; return v > 1.f ? v : 1000.f; }();
    struct { float w, h, kx, ky, nearPx, p0, p1, p2, span, q1, q2, q3; } k = {(float)w, (float)h, (float)w / (float)lw[0], (float)h / (float)lh[0], nearPx, rel, lg, tail, span, 0, 0, 0};
    static ID3D11Buffer *cb_dep;
    if (!cb_dep)
    {
        ID3D11Device *d = nullptr;
        c->GetDevice(&d);
        D3D11_BUFFER_DESC b{48, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        if (!d || FAILED(d->CreateBuffer(&b, nullptr, &cb_dep))) { drop(d); return false; }
        drop(d);
    }
    c->UpdateSubresource(cb_dep, 0, nullptr, &k, 0, 0);
    ID3D11ShaderResourceView *none[2] = {}, *in1[2] = {mv_used_srv ? mv_used_srv : dense.s, nullptr}, *in2[2] = {mv_used_srv ? mv_used_srv : dense.s, mv_global.s};
    ID3D11UnorderedAccessView *nou[2] = {}, *u1[2] = {mv_global.u, nullptr}, *u2[2] = {nullptr, out};
    c->CSSetConstantBuffers(0, 1, &cb_dep);
    c->CSSetShader(cs_mvglobal, nullptr, 0);
    c->CSSetShaderResources(0, 2, in1);
    c->CSSetUnorderedAccessViews(0, 2, u1, nullptr);
    c->Dispatch(1, 1, 1);
    c->CSSetUnorderedAccessViews(0, 2, nou, nullptr);
    c->CSSetShader(cs_mvdepth, nullptr, 0);
    c->CSSetShaderResources(0, 2, in2);
    c->CSSetUnorderedAccessViews(0, 2, u2, nullptr);
    c->Dispatch((UINT)(w + 7) / 8, (UINT)(h + 7) / 8, 1);
    c->CSSetUnorderedAccessViews(0, 2, nou, nullptr);
    c->CSSetShaderResources(0, 2, none);
    dump_res(c, out, L"depth");
    return true;
}
void extra_repair_views(ID3D11ShaderResourceView **motion, ID3D11ShaderResourceView **weight)
{
    *motion = fix_motion.s;
    *weight = fix_weight.s;
}
