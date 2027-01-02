// SPDX-License-Identifier: GPL-3.0-only
#include "video.h"
#include "hdrcap.h"
#include "guard.h"
#include "extra.h"
#include "vrr.h"
#include "bench.h"
#include "nr.h"
#include "hudlayer.h"
#include "hdr.h"
#include "rec.h"
#include "overlay.h"
#include <algorithm>
#include <map>
#include <dwmapi.h>
#include <atomic>
#include "beauty.h"
#include <cmath>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <avrt.h>

Tuning tune;
Numbers num;

// tex: 0-2 originals, 3-4 engine outputs, 5-6 outputs with HUD protection, 7-8 originals while the engine is too slow, 9-14 pictures
// of 3x/4x (two sets of three)
enum { INPUTS = 3, OUT0 = 3, HUD0 = 5, SPARE0 = 7, MULTI0 = 9, MSET = 5, NRO0 = MULTI0 + 2 * MSET, NRM0 = NRO0 + 5, TEXTURES = NRM0 + 10 }; // 1.0.4: MSET made pictures per set (game time: up to 5 for a 50 ms pair) // NRO0, NRM0: originals and made pictures with DLSS 5

// ---- shaders ----
static const char vs_src[] = "struct V{float4 p:SV_Position;float2 uv:TEXCOORD0;};V main(uint i:SV_VertexID){V o;o.uv=float2((i<<1)&2,i&2);o.p=float4(o.uv*float2(2,-2)+float2(-1,1),0,1);return o;}";
// Y and UV planes (or packed YUY2 / BGR) to BGRA. BT.709 for pictures of 720 lines and more, BT.601 below.
static const char ps_convert_src[] =
    "Texture2D<float> Y:register(t0);Texture2D<float2> UV:register(t1);Texture2D<float4> P:register(t2);SamplerState s:register(s0);"
    "cbuffer C:register(b0){uint W;uint H;uint kind;uint full;uint sd;uint flip;uint pq;uint pad;float noise;float edge;float2 rest;};"
    // 12-30 (user): noise removal and smoother edges, on the original as it comes in, before DLSS 5 and before pictures are made of it.
    // noise: the mean of the 5x5 pixels around that are about as bright (colour: of 3x3 of its own, half as large, pixels of about the
    // same colour), so edges stay. edge: a step of pixels along an edge is evened out along the edge (never across it), only where the
    // 5x5 pixels around agree on one direction - texture, corners and letters have several.
    "float yl(int2 q){return Y.Load(int3(clamp(q,int2(0,0),int2(W,H)-1),0));}"
    "void clean(int2 q,float2 u,inout float y,inout float2 c){float n[25];[unroll]for(int i=0;i<25;i++)n[i]=yl(q+int2(i%5-2,i/5-2));"
    " float lo=n[6],hi=lo;[unroll]for(int j=0;j<9;j++){float v=n[6+j%3+j/3*5];lo=min(lo,v);hi=max(hi,v);}"
    " if(noise>0){float l8=1,h8=0;[unroll]for(int r=0;r<9;r++)if(r!=4){float v=n[6+r%3+r/3*5];l8=min(l8,v);h8=max(h8,v);}y=lerp(y,clamp(y,l8,h8),saturate(noise*1.5));" // a lone dot first
    "  float g=noise*(0.016+0.014*(1-y)),b=-0.5/(g*g),s0=0,w0=0;[unroll]for(int k=0;k<25;k++){float v=k==12?y:n[k],d=v-y;int2 o=int2(k%5-2,k/5-2);float w=exp(d*d*b-0.16*dot(o,o));s0+=v*w;w0+=w;}y=s0/w0;"
    "  float2 e=float2(2.0/W,2.0/H),s1=c;float w1=1,gc=noise*0.03;[unroll]for(int m=0;m<9;m++)if(m!=4){float2 v=UV.SampleLevel(s,u+int2(m%3-1,m/3-1)*e,0),d=v-c;float w=exp(-0.5*dot(d,d)/(gc*gc));s1+=v*w;w1+=w;}c=s1/w1;}"
    " [branch]if(edge>0&&hi-lo>0.05){float a=0,b=0,d=0;[unroll]for(int j=0;j<9;j++){int o=6+j%3+j/3*5;float gx=n[o+1]-n[o-1],gy=n[o+5]-n[o-5];a+=gx*gx;b+=gy*gy;d+=gx*gy;}"
    "  float z=sqrt((a-b)*(a-b)+4*d*d),co=z/(a+b+1e-5);float2 t=float2(a-b-z,2*d);if(dot(t,t)<1e-9)t=a>b?float2(0,1):float2(1,0);t=normalize(t);" // t: along the edge
    "  float2 p=1/float2(W,H),v=(q+0.5)*p;float r=y*2;[unroll]for(int k=1;k<=3;k++)r+=Y.SampleLevel(s,v+t*k*p,0)+Y.SampleLevel(s,v-t*k*p,0);"
    "  y=lerp(y,clamp(r/8,lo,hi),edge*smoothstep(0.55,0.9,co)*smoothstep(0.05,0.15,hi-lo));}}"
    "float3 rgb(float y,float2 c){if(!full){y=(y*255.0-16.0)/219.0;c=(c*255.0-128.0)/224.0;}else{c=c-128.0/255.0;}"
    " float kr=pq?0.2627:sd?0.299:0.2126,kb=pq?0.0593:sd?0.114:0.0722,kg=1.0-kr-kb;"
    " return saturate(float3(y+2*(1-kr)*c.y,y-2*kb*(1-kb)/kg*c.x-2*kr*(1-kr)/kg*c.y,y+2*(1-kb)*c.x));}"
    "float4 main(float4 p:SV_Position):SV_Target{int2 q=int2(p.xy);if(flip)q.y=(int)H-1-q.y;"
    " if(kind==2){float4 v=P.Load(int3(q.x/2,q.y,0));float2 c=v.yw;"                      /* YUY2: Y0 U Y1 V, chroma sited on the left pixel */
    "  if((q.x&1)){float4 n=P.Load(int3(min(q.x/2+1,(int)W/2-1),q.y,0));c=(c+n.yw)*0.5;}"
    "  return float4(rgb((q.x&1)?v.z:v.x,c),1);}"
    " if(kind==4){float4 v=P.Load(int3(q.x/2,q.y,0));float2 c=v.xz;"                      /* UYVY / HDYC: U Y0 V Y1 */
    "  if((q.x&1)){float4 n=P.Load(int3(min(q.x/2+1,(int)W/2-1),q.y,0));c=(c+n.xz)*0.5;}"
    "  return float4(rgb((q.x&1)?v.w:v.y,c),1);}"
    " if(kind==5){return float4(P.Load(int3(q,0)).rgb,1);}"                                   /* RGB32 (BGRA bytes, read as BGRA) */
    " if(kind==3){uint b=(uint)q.x*3;float3 v=float3(Y.Load(int3(b+2,q.y,0)),Y.Load(int3(b+1,q.y,0)),Y.Load(int3(b,q.y,0)));return float4(v,1);}" /* BGR24 bytes */
    " float2 u=float2((q.x+1.0)/W,(q.y+0.5)/H);float y=Y.Load(int3(q,0));float2 c=UV.SampleLevel(s,u,0);[branch]if(noise+edge>0)clean(q,u,y,c);"
    " if(kind==1){y=y*65535.0/65280.0;c=c*65535.0/65280.0;}"                               /* P010: 10 bits in the upper part */
    " float3 o=rgb(y,c);if(pq){uint h=(uint)q.x*1973u+(uint)q.y*9277u;h=(h<<13)^h;h=h*(h*h*15731u+789221u)+1376312589u;"
    "  o=saturate(o+((float)(h&1023u)/1023.0-0.5)/255.0);}"                               /* HDR10: dither to 8 bits */
    " return float4(o,1);}";
// What goes to the screen: as it is, or (HDR) as HDR10. Ordinary brightness stays at the chosen white; the brightest parts go on towards
// the monitor's peak. Colours keep their tone.
static const char out_src[] =
    "cbuffer Out:register(b1){float hdr;float white;float peak;float pqin;float4 look;float4 gr1;float4 gr2;};"
    // 12-29 richer colours: colours that are there grow; the pale and yellowish (road, walls, clothes) stay as the game has them (user), skin less; a very
    // soft S curve; what would leave the range gives up saturation, not hue
    "float3 vivid(float3 c){float v=look.x;if(v<=0)return c;c=saturate(c);float mx=max(c.r,max(c.g,c.b)),mn=min(c.r,min(c.g,c.b)),st=mx-mn,y=dot(c,float3(0.2126,0.7152,0.0722));"
    " float u=(c.g-c.b)/(c.r-c.b+0.01),skin=saturate((c.r-c.b)*5)*saturate((c.r-c.g)*8)*saturate((u+0.02)*9)*saturate((0.78-u)*7);"
    " float a=pow(max(y,1e-5),1/(1+0.03*v)),b=a+(a*a*(3-2*a)-a)*0.18*v;"
    " float w=max(0,min(c.r,c.g)-c.b)/(st+0.01),q=saturate((st/(mx+0.02)-0.10-0.16*w)/0.36);q=q*q*(3-2*q);float k=1+v*2.4*(1-st)*(1-0.85*skin)*q*(1-0.75*w);"
    " float3 o=b+(c-y)*k*(0.5+0.5*(b+0.02)/(y+0.02));float hi=max(o.r,max(o.g,o.b)),lo=min(o.r,min(o.g,o.b)),t=1;"
    " if(hi>1)t=(1-b)/(hi-b);if(lo<0)t=min(t,b/(b-lo));return saturate(b+(o-b)*t);}"
    // 12-30 the colour tab (gr1: light, contrast, saturation, warmth; gr2: tint, shade, 1 on, split): black stays black and white white with
    // light, shade and contrast (curves on the brightness, the colour goes along); warmth and tint keep the brightness
    "float3 grade(float3 c){const float3 Y=float3(0.2126,0.7152,0.0722);c=saturate(c);float y0=dot(c,Y);c*=float3(1+0.16*gr1.w+0.06*gr2.x,1-0.08*gr2.x,1-0.16*gr1.w+0.06*gr2.x);"
    " float y=max(dot(c,Y),1e-4);c*=y0/y;y=max(y0,1e-4);float a=pow(y,exp2(-0.8*gr1.x-0.9*gr2.y*(1-y)*(1-y)));a=saturate(a+(a*a*(3-2*a)-a)*0.8*gr1.y);"
    " c*=a/y;float sa=gr1.z<0?1+gr1.z:1+gr1.z*0.9;c=a+(c-a)*sa;float hi=max(c.r,max(c.g,c.b)),lo=min(c.r,min(c.g,c.b)),t=1;"
    " if(hi>1)t=(1-a)/max(hi-a,1e-4);if(lo<0)t=min(t,a/max(a-lo,1e-4));return saturate(a+(c-a)*saturate(t));}"
    "float3 pq_nits(float3 e){float3 p=pow(saturate(e),1.0/78.84375);return 10000.0*pow(max(p-0.8359375,0)/(18.8515625-18.6875*p),1.0/0.1593017578125);}"
    "float3 sdr_of_pq(float3 e){float3 l=mul(float3x3(1.6605,-0.5876,-0.0728,-0.1246,1.1329,-0.0083,-0.0182,-0.1006,1.1187),pq_nits(e))/203.0;"
    " l=max(l,0);float m=max(l.r,max(l.g,l.b));float t=m<=0.8?m:0.8+0.2*(1-exp(-(m-0.8)/0.2));"
    " l*=m>0?t/m:0;return pow(saturate(l),1/2.2);}"
    "float3 sent(float3 c){if(hdr<0.5)return c;"
    " float3 l=pow(saturate(c),2.2);float y=max(l.r,max(l.g,l.b));float up=max(0,y-0.5)*2;float gain=1+(peak/white-1)*up*up;l*=gain*white;"
    " l=mul(float3x3(0.6274,0.3293,0.0433,0.0691,0.9195,0.0114,0.0164,0.0880,0.8956),l)/10000.0;"
    " float3 p=pow(saturate(l),0.1593017578125);return pow((0.8359375+18.8515625*p)/(1+18.6875*p),78.84375);}"
    "Texture2D Hud:register(t1);SamplerState s:register(s0);" // 12-15 game link: the game's HUD, its colour already multiplied by its alpha; nothing bound reads 0
    // blended in linear light, as the game does it (checked against its back buffer: 0.2 of 255 apart on average)
    "float3 to_l(float3 x){return x<=0.04045?x/12.92:pow((x+0.055)/1.055,2.4);}float3 to_s(float3 x){return x<=0.0031308?x*12.92:1.055*pow(max(x,1e-9),1/2.4)-0.055;}"
    "float3 picture(float3 c,float2 uv){float4 hd=Hud.SampleLevel(s,uv,0);if(hd.a>0)c=to_s(to_l(c)*(1-hd.a)+hd.a*to_l(saturate(hd.rgb/hd.a)));float3 o=sent(pqin>0.5?c:gr2.z>0&&(gr2.w<=0||uv.x>=0.5)?grade(vivid(c)):vivid(c));if(pqin>0.5)o=hdr>0.5?c:sdr_of_pq(c);return o;}";
static const char ps_show_src[] = "Texture2D t:register(t0);float4 main(float4 p:SV_Position,float2 uv:TEXCOORD0):SV_Target{return float4(picture(t.Sample(s,uv).rgb,uv),1);}";
// Bicubic scale (5 taps) and contrast adaptive sharpen; k0.x = strength.
static const char ps_sharp_src[] =
    "Texture2D t:register(t0);cbuffer C:register(b0){float4 k0;};"
    "float4 main(float4 p:SV_Position,float2 uv:TEXCOORD0):SV_Target{uint W,H;t.GetDimensions(W,H);float2 sz=float2(W,H),d=1.0/sz;"
    "float2 q=uv*sz-0.5,f=frac(q),i=floor(q);"
    "float2 w0=f*(-0.5+f*(1.0-0.5*f)),w1=1.0+f*f*(-2.5+1.5*f),w2=f*(0.5+f*(2.0-1.5*f)),w3=f*f*(-0.5+0.5*f),w12=w1+w2;"
    "float2 a=(i-0.5)*d,c=(i+2.5)*d,b=(i+0.5+w2/w12)*d;float wc=w12.x*w12.y,wl=w0.x*w12.y,wr=w3.x*w12.y,wt=w12.x*w0.y,wb=w12.x*w3.y;"
    "float3 cc=t.SampleLevel(s,b,0).rgb,l=t.SampleLevel(s,float2(a.x,b.y),0).rgb,r=t.SampleLevel(s,float2(c.x,b.y),0).rgb,u=t.SampleLevel(s,float2(b.x,a.y),0).rgb,dn=t.SampleLevel(s,float2(b.x,c.y),0).rgb;"
    "float3 col=(cc*wc+l*wl+r*wr+u*wt+dn*wb)/(wc+wl+wr+wt+wb);float3 mn=min(col,min(min(l,r),min(u,dn))),mx=max(col,max(max(l,r),max(u,dn)));"
    "float3 amp=sqrt(saturate(min(mn,1.0-mx)/max(mx,1e-4))),k=-k0.x*amp;return float4(picture(saturate((col+k*(l+r+u+dn))/(1.0+4.0*k)),uv),1);}";
static const char ps_label_src[] = "Texture2D t:register(t0);float4 main(float4 p:SV_Position,float2 uv:TEXCOORD0):SV_Target{float2 v=t.Sample(s,uv).rg;return float4(sent(v.rrr),max(v.r,v.g*0.8));}";
// HUD protection: per pixel, how many originals in a row kept their colour; pixels that stayed long enough (and their
// neighbours) come from the original. Same rule as the plugin.
static const char hud_src[] =
    "Texture2D<float4> Src:register(t0);RWTexture2D<uint> Ref:register(u0);RWTexture2D<uint> Cnt:register(u1);cbuffer P:register(b0){uint W;uint H;uint TOL;uint RUN;};\n#define ST max(TOL>>8,1u)\n" // ST: every ST-th pixel (2: a map half the size, DLSS 5 alone)
    "[numthreads(16,16,1)]void cs_count(uint3 id:SV_DispatchThreadID){if(id.x>=W||id.y>=H)return;uint3 v=(uint3)(Src[id.xy*ST].rgb*255.0+0.5);uint r=Ref[id.xy];int3 d=abs((int3)v-int3(r&255,(r>>8)&255,(r>>16)&255));"
    " uint e=0;if(RUN>>8){float lo=1,hi=0;[unroll]for(int y=-1;y<=1;y++)[unroll]for(int x=-1;x<=1;x++){float3 c=Src[clamp(int2(id.xy*ST)+int2(x,y),int2(0,0),int2(W*ST-1,H*ST-1))].rgb;float l=max(c.r,max(c.g,c.b));lo=min(lo,l);hi=max(hi,l);}e=(hi-lo)*255.0>=(float)(RUN>>8)?256u:0u;}"
    " if(max(d.x,max(d.y,d.z))>(int)(TOL&255u)){Ref[id.xy]=v.x|(v.y<<8)|(v.z<<16);Cnt[id.xy]=e;}else Cnt[id.xy]=min((Cnt[id.xy]&255u)+1,255u)|e;}\n"
    "Texture2D<uint> CntR:register(t1);RWTexture2D<uint> Map:register(u2);"
    "[numthreads(16,16,1)]void cs_map(uint3 id:SV_DispatchThreadID){if(id.x>=W||id.y>=H)return;uint m=0;"
    " [unroll]for(int dy=-2;dy<=2;dy++)[unroll]for(int dx=-2;dx<=2;dx++){int2 p=clamp(int2(id.xy)+int2(dx,dy),int2(0,0),int2(W-1,H-1));uint c=CntR[p];m|=(c&255u)>=(RUN&255u)&&((RUN>>8)==0u||(c&256u))?1u:0u;}Map[id.xy]=m;}\n"
    "Texture2D<float4> Gen:register(t2);Texture2D<float4> Org:register(t3);Texture2D<uint> MapR:register(t4);"
    "float4 vs_full(uint i:SV_VertexID):SV_Position{float2 t=float2((i<<1)&2,i&2);return float4(t*float2(2,-2)+float2(-1,1),0,1);}"
    // Text protection. Strokes of a text stay exactly where they are while the picture behind them moves. From two originals (and
    // the pair before): pixels on a strong edge that did not change (strict), enough of them close together, with movement around
    // them, make a text block, unless many strong edges around move (icons of a map, not a text); a block stays awake for 15 originals. Inside a block a made picture may not leave the colours of
    // the two originals (smeared strokes disappear), and the strokes themselves come from the originals.
    "Texture2D<float> LA:register(t0);Texture2D<float> LB:register(t1);Texture2D<float4> TA:register(t2);Texture2D<float4> TB:register(t3);Texture2D<uint> BitsOld:register(t4);Texture2D<uint> Bits:register(t5);Texture2D<uint4> CellR:register(t6);Texture2D<uint> ActR:register(t7);"
    "SamplerState lin:register(s0);RWTexture2D<float> LOut:register(u3);RWTexture2D<uint> BitsOut:register(u4);RWTexture2D<uint4> CellOut:register(u5);RWTexture2D<uint> Mem:register(u6);RWTexture2D<uint> ActOut:register(u7);"
    "cbuffer T:register(b1){uint DW;uint DH;uint CW;uint CH;uint STEP;uint3 tpad;};"
    "float3 at(Texture2D<float4> t,int2 p){return t.SampleLevel(lin,(float2(p)+0.5)/float2(DW,DH),0).rgb;}"
    "[numthreads(8,8,1)]void cs_luma(uint3 id:SV_DispatchThreadID){if(id.x>=DW||id.y>=DH)return;float3 c=at(TB,id.xy);LOut[id.xy]=max(c.r,max(c.g,c.b));}"
    "[numthreads(8,8,1)]void cs_bits(uint3 id:SV_DispatchThreadID){if(id.x>=DW||id.y>=DH)return;float3 v=abs(at(TA,id.xy)-at(TB,id.xy))*255.0;float d=max(v.r,max(v.g,v.b));uint o=d>3.0?4u:0u;"
    " {float2 a3=float2(1,0),b3=a3,a5=a3,b5=a3;[unroll]for(int y=-2;y<=2;y++)[unroll]for(int x=-2;x<=2;x++){int2 p=clamp(int2(id.xy)+int2(x,y),int2(0,0),int2(DW-1,DH-1));float a=LA[p],b=LB[p];"
    "  a5=float2(min(a5.x,a),max(a5.y,a));b5=float2(min(b5.x,b),max(b5.y,b));if(abs(x)<2&&abs(y)<2){a3=float2(min(a3.x,a),max(a3.y,a));b3=float2(min(b3.x,b),max(b3.y,b));}}"
    "  float r3=min(a3.y-a3.x,b3.y-b3.x)*255.0,r5=min(a5.y-a5.x,b5.y-b5.x)*255.0;bool strict=d<=6.0&&r3>=70.0;"
    "  if(strict){o|=8u;if(BitsOld[id.xy]&8u)o|=1u;}if(r5>=50.0&&d<=min(36.0,max(6.0,0.3*r5)))o|=2u;"
    "  if(d>max(6.0,0.3*r5)&&max(a3.y-a3.x,b3.y-b3.x)*255.0>=70.0)o|=16u;}"
    " BitsOut[id.xy]=o;}"
    "[numthreads(8,8,1)]void cs_cell(uint3 id:SV_DispatchThreadID){if(id.x>=CW||id.y>=CH)return;uint4 n=0;[unroll]for(uint y=0;y<4;y++)[unroll]for(uint x=0;x<4;x++){uint b=Bits[id.xy*4+uint2(x,y)];n.x+=b&1u;n.y+=((b&4u)&&!(b&1u))?1u:0u;n.z+=(b>>1)&1u;n.w+=(b>>4)&1u;}CellOut[id.xy]=n;}"
    "[numthreads(8,8,1)]void cs_act(uint3 id:SV_DispatchThreadID){if(id.x>=CW||id.y>=CH)return;float s=0,m=0,dens=0,rd=0,me=0;int n=0;"
    " [unroll]for(int y=-4;y<=4;y++)[unroll]for(int x=-4;x<=4;x++){int2 p=int2(id.xy)+int2(x,y);if(p.x<0||p.y<0||p.x>=(int)CW||p.y>=(int)CH)continue;uint4 c=CellR[p];s+=c.x;m+=c.y;n+=16;if(abs(x)<3&&abs(y)<3){dens+=c.x;rd+=c.z;me+=c.w;}}"
    " bool quiet=rd>=2.0*me;bool core=CellR[id.xy].x>0&&dens>=8&&m>=0.3*max(1.0,n-s)&&quiet;uint mem=Mem[id.xy];mem=core?15u:(mem?mem-1u:0u);Mem[id.xy]=mem;ActOut[id.xy]=(core||(mem>0&&rd>=24&&quiet))?1u:0u;}"
    "RWTexture2D<float> BlockOut:register(u0);"
    "[numthreads(8,8,1)]void cs_block(uint3 id:SV_DispatchThreadID){if(id.x>=CW||id.y>=CH)return;float o=0;[unroll]for(int y=-5;y<=5;y++)[unroll]for(int x=-5;x<=5;x++){int2 p=clamp(int2(id.xy)+int2(x,y),int2(0,0),int2(CW-1,CH-1));if(ActR[p])o=max(o,saturate((6.0-length(float2(x,y)))/3.0));}BlockOut[id.xy]=o;}"
    "cbuffer F:register(b2){uint useHud;uint useText;uint useFix;uint textClamp;float2 full;float2 fpad2;float4 fx;float4 popBox;float4 popOpt;};Texture2D<float4> Rf:register(t13);Texture2D<float> HudA:register(t14),HudB:register(t15);Texture2D<float> OvW:register(t12);Texture2D<float2> FixM:register(t10);Texture2D<float2> FixW:register(t11);Texture2D<float4> Prev:register(t8);Texture2D<float> BlockR:register(t9);"
    // how much the place p of an original belongs to something that stands on the screen: HUD, a stroke of a protected text, see-through HUD
    "float held(float2 p){int2 c=clamp(int2(p),int2(0,0),int2(full)-1);if(useHud&&MapR[c])return 1;float w=0;"
    " if(useText){float b=BlockR.SampleLevel(lin,p/(float2(CW,CH)*4.0*STEP),0);if(b>0.0&&(Bits[min(c/(int)STEP,int2(DW,DH)-1)]&2u)){float3 d=abs(Prev[c].rgb-Org[c].rgb);w=b*saturate((0.10-max(d.r,max(d.g,d.b)))/0.05);}}"
    " if(fpad2.x>0.5)w=max(w,OvW.SampleLevel(lin,p/full,0));return w;}"
    // 12-25: made pictures are softer than the originals (measured against left-out originals: 53-79% of their fine detail), and shown in turn with
    // them the detail pumps. cs_detail: how much fine detail each 16x16 block has; cs_gain: how much a made picture lacks against the two originals
    // around it at that place (0 where it has as much: still places, HUD); ps_compose adds that much, held near the colours around the pixel.
    // Little of it on a strong edge: the thin lines a model leaves around someone who moves would stand out more.
    "RWTexture2D<float> DetOut:register(u0);"
    "[numthreads(8,8,1)]void cs_detail(uint3 id:SV_DispatchThreadID){uint w,h;DetOut.GetDimensions(w,h);if(id.x>=w||id.y>=h)return;uint sw,sh;Src.GetDimensions(sw,sh);int2 e=int2(sw,sh)-1;const float3 lw=float3(0.299,0.587,0.114);float n=0;"
    " [unroll]for(int y=0;y<8;y++)[unroll]for(int x=0;x<8;x++){int2 q=min(int2(id.xy)*16+int2(x,y)*2+int2(y&1,0),e);float a=dot(Src[max(q-int2(1,0),0)].rgb+Src[min(q+int2(1,0),e)].rgb+Src[max(q-int2(0,1),0)].rgb+Src[min(q+int2(0,1),e)].rgb,lw)*0.25;n+=abs(dot(Src[q].rgb,lw)-a);}DetOut[id.xy]=n*(255.0/64.0);}"
    "Texture2D<float> DetA:register(t0),DetB:register(t1),DetG:register(t2);"
    "[numthreads(8,8,1)]void cs_gain(uint3 id:SV_DispatchThreadID){uint w,h;DetOut.GetDimensions(w,h);if(id.x>=w||id.y>=h)return;float a=0,g=0;"
    " [unroll]for(int y=-1;y<=1;y++)[unroll]for(int x=-1;x<=1;x++){int2 q=clamp(int2(id.xy)+int2(x,y),int2(0,0),int2(w,h)-1);a+=lerp(DetA[q],DetB[q],fx.x);g+=DetG[q];}a/=9;g/=9;DetOut[id.xy]=clamp(2.0*((a+0.15)/(g+0.15)-1.0),0.0,3.0);}"
    "Texture2D<float> GainM:register(t16);"
    "float3 even(int2 q,float2 p,float3 g){float k=GainM.SampleLevel(lin,p/full,0);if(k<0.03)return g;int2 e=int2(full)-1;float3 a=Gen[max(q-int2(1,0),0)].rgb,b=Gen[min(q+int2(1,0),e)].rgb,c=Gen[max(q-int2(0,1),0)].rgb,d=Gen[min(q+int2(0,1),e)].rgb;"
    " float3 lo=min(g,min(min(a,b),min(c,d))),hi=max(g,max(max(a,b),max(c,d))),r=(hi-lo)*0.5;k*=1-0.85*smoothstep(0.06,0.25,max(r.r,max(r.g,r.b))*2);return saturate(clamp(g+k*(g-(a+b+c+d)*0.25),lo-r,hi+r));}"
    "float4 ps_compose(float4 p:SV_Position):SV_Target{int2 q=int2(p.xy);float pt=0;"
    // a replaced panel: before and after everything else, or the averages below would mix the old letters in again
    " if(popOpt.x>0.5){float2 l=p.xy-popBox.xy,h=popBox.zw-p.xy;if(popBox.x<=0)l.x=1e9;if(popBox.y<=0)l.y=1e9;if(popBox.z>=full.x)h.x=1e9;if(popBox.w>=full.y)h.y=1e9;"
    "  pt=saturate(min(min(l.x,l.y),min(h.x,h.y))/popOpt.y);if(popOpt.w>0.5&&pt>0)return float4(lerp(Org[q].rgb,float3(1,0.8,0),0.35),1);if(pt>=1)return float4(Org[q].rgb,1);}"
    " if(useHud&&MapR[q])return float4(Org[q].rgb,1);float3 g=Gen[q].rgb;if(fx.w>0.5)g=even(q,p.xy,g);"
    // RIFE made this pixel from the older original at p+f.xy (share m) and the newer at p+f.zw. Where one of these lies on the HUD but
    // p does not, a piece of the HUD was dragged here: made again from the other one, or from the originals in place when both do.
    " if(popOpt.z>0.5){uint2 rs;Rf.GetDimensions(rs.x,rs.y);float2 u=p.xy/full;float hh=rs.y*0.5,y=clamp(u.y*hh,0.5,hh-0.5)/rs.y;float4 f=Rf.SampleLevel(lin,float2(u.x,y),0);"
    "  if(max(max(abs(f.x),abs(f.y)),max(abs(f.z),abs(f.w)))>1.0){float2 pa=p.xy+f.xy,pb=p.xy+f.zw;float wa=held(pa),wb=held(pb);if(max(wa,wb)>0.02){"
    "   float m=Rf.SampleLevel(lin,float2(u.x,y+0.5),0).x,ua=m*(1-wa),ub=(1-m)*(1-wb),k=ua+ub;float3 a=Prev.SampleLevel(lin,pa/full,0).rgb,b=Org.SampleLevel(lin,pb/full,0).rgb;"
    "   float3 r=lerp((Prev[q].rgb+Org[q].rgb)*0.5,(a*ua+b*ub)/max(k,1e-4),saturate(k*4.0));float w=saturate(max(m*wa,(1-m)*wb)*4.0);if(popOpt.w>0.5&&w>0.3)return float4(1,0,1,1);g=lerp(g,r,w);}}}"
    " if(useFix){float2 u=p.xy/full;float2 gs;FixW.GetDimensions(gs.x,gs.y);int2 n=int2(u*gs);float w=FixW.SampleLevel(lin,u,0).x;if(w>0.01&&fx.z>0.5){float h=0;[loop]for(int i=0;i<25;i++){float2 z=u+(float2(i%5,i/5)-2)*8/full;h=max(h,max(HudA.SampleLevel(lin,z,0),HudB.SampleLevel(lin,z,0)));}if(fx.z>1.5){return float4(h,w,0,1);}w*=1-smoothstep(0.1,0.4,h);}if(w>0.01){float2 f=FixM[n];float k=FixW[n].y,T=fx.x;float3 a=Prev.SampleLevel(lin,(p.xy-T*f)/full,0).rgb,b=Org.SampleLevel(lin,(p.xy+(1.0-T)*f)/full,0).rgb;g=lerp(g,k<0.25?lerp(a,b,T):k<0.75?a:b,w);}}"
    " if(useText){int2 e=q/(int)STEP;float wt=BlockR.SampleLevel(lin,p.xy/(float2(CW,CH)*4.0*STEP),0);if(wt>0.0){float3 a=Prev[q].rgb,b=Org[q].rgb,v=abs(a-b);bool near=false;"
    "  if(max(v.r,max(v.g,v.b))<=6.0/255.0){[unroll]for(int y=-2;y<=2;y++)[unroll]for(int x=-2;x<=2;x++)near=near||(Bits[clamp(e+int2(x,y),int2(0,0),int2(DW-1,DH-1))]&2u);}"
    "  float3 lo=min(a,b),hi=max(a,b);if(!near&&textClamp==2u){[unroll]for(int y=-2;y<=2;y++)[unroll]for(int x=-2;x<=2;x++){int2 r=clamp(q+int2(x,y)*2,int2(0,0),int2(full)-1);float3 c=Prev[r].rgb,d=Org[r].rgb;lo=min(lo,min(c,d));hi=max(hi,max(c,d));}}"
    "  g=lerp(g,near?(a+b)*0.5:(textClamp?clamp(g,lo-8.0/255.0,hi+8.0/255.0):g),wt);}}"
    " if(fpad2.x>0.5){float w=OvW.SampleLevel(lin,p.xy/full,0);if(w>0.0){if(fpad2.x>1.5&&w>0.3)return float4(1,0,1,1);float3 o1=Prev[q].rgb,o2=Org[q].rgb,od=abs(o1-o2);if(fpad2.y>0.5)w*=saturate((fx.y-max(od.r,max(od.g,od.b)))/(0.4*fx.y));g=lerp(g,(o1+o2)*0.5,w);}}"
    " return float4(pt>0?lerp(g,Org[q].rgb,pt):g,1);}";
// 12-10 (test, PKAPP_OVERLAY=1, 2 shows it in magenta): see-through HUD (a mini map, a panel over the game) changes colour with the
// picture behind it, so the HUD protection above (pixels that keep their colour) does not see it, and a made picture drags its
// lines and its face along with the background. The rule of the Orin NX build (user's own, handover 12-10): an edge that stays
// sharp in a slow average and in both originals while the picture around it moves gains evidence (+12), one that is gone loses
// (-8), all forget slowly; the evidence is widened to the panel around it (R = width/160) and where it is strong the made picture
// takes the mean of the two originals. The middle of the screen (the player's character in a third-person game) is left out.
// Worked at about 1080p (half of 4K). The pieces a panel drags out cannot be found without the motion of the model: not done.
static const char ov_src[] =
    "Texture2D<float4> Src:register(t0);Texture2D<float> LA:register(t1);Texture2D<float> LB:register(t2);Texture2D<float> HR:register(t3);"
    "RWTexture2D<float> LOut:register(u0);RWTexture2D<float> Ema:register(u1);RWTexture2D<uint> Ev:register(u2);RWTexture2D<float> HOut:register(u3);RWTexture2D<float> WOut:register(u4);"
    "SamplerState lin:register(s0);cbuffer O:register(b0){uint OW;uint OH;uint CNT;uint R;float FW;float FH;uint MID;uint opad;};"
    "[numthreads(8,8,1)]void cs_ov_luma(uint3 id:SV_DispatchThreadID){if(id.x>=OW||id.y>=OH)return;float3 c=Src.SampleLevel(lin,(float2(id.xy)+0.5)/float2(OW,OH),0).rgb;"
    " float l=dot(c,float3(0.299,0.587,0.114));LOut[id.xy]=l;Ema[id.xy]=CNT==0?l*255.0:(Ema[id.xy]*15.0+l*255.0)/16.0;}"
    "float gr(Texture2D<float> t,int2 p){int2 m=int2(OW-1,OH-1);return (abs(t[clamp(p+int2(1,0),0,m)]-t[clamp(p-int2(1,0),0,m)])+abs(t[clamp(p+int2(0,1),0,m)]-t[clamp(p-int2(0,1),0,m)]))*255.0;}"
    "[numthreads(8,8,1)]void cs_ov_map(uint3 id:SV_DispatchThreadID){if(id.x>=OW||id.y>=OH)return;int2 p=int2(id.xy),m=int2(OW-1,OH-1);"
    " if(id.x<4||id.y<4||id.x+4>=OW||id.y+4>=OH){Ev[id.xy]=0;return;}"
    " if(MID&&id.x>OW*3/10&&id.x<OW*7/10&&id.y>OH*3/10&&id.y<OH*88/100){Ev[id.xy]=0;return;}"
    " float e0=Ema[p],ge=(abs(Ema[clamp(p+int2(1,0),0,m)]-Ema[clamp(p-int2(1,0),0,m)])+abs(Ema[clamp(p+int2(0,1),0,m)]-Ema[clamp(p-int2(0,1),0,m)]));"
    " float ga=gr(LA,p),gb=gr(LB,p);float ln=(ge>=14.0&&ga>=14.0&&gb>=14.0)?saturate((ge/max(ga,gb)-0.45)/0.25):0.0;"
    " const int2 off[8]={int2(-3,-3),int2(0,-3),int2(3,-3),int2(-3,0),int2(3,0),int2(-3,3),int2(0,3),int2(3,3)};float mv=0;[unroll]for(int k=0;k<8;k++){int2 q=clamp(p+off[k],0,m);mv+=abs(LA[q]-LB[q]);}mv=mv*255.0/8.0;"
    " int v=(int)Ev[p];if(mv>8.0&&ln>0.5)v+=12;else if(opad&&ga<6.0&&gb<6.0)v-=48;else if(mv>8.0&&ln<0.05)v-=8;else if((CNT&3u)==0u)v-=1;Ev[p]=(uint)clamp(v,0,255);}"
    "[numthreads(8,8,1)]void cs_ov_dh(uint3 id:SV_DispatchThreadID){if(id.x>=OW||id.y>=OH)return;uint v=0;for(int x=-(int)R;x<=(int)R;x++)v=max(v,Ev[int2(clamp((int)id.x+x,0,(int)OW-1),id.y)]);HOut[id.xy]=v/255.0;}"
    "[numthreads(8,8,1)]void cs_ov_dv(uint3 id:SV_DispatchThreadID){if(id.x>=OW||id.y>=OH)return;float v=0;for(int y=-(int)R;y<=(int)R;y++)v=max(v,HR[int2(id.x,clamp((int)id.y+y,0,(int)OH-1))]);WOut[id.xy]=saturate((v*255.0-64.0)/96.0);}";

static ID3DBlob *compile(const char *src, const char *entry, const char *target)
{
    ID3DBlob *code = nullptr, *err = nullptr;
    if (FAILED(D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err)))
        logf("shader %s: %s", entry, err ? (const char *)err->GetBufferPointer() : "?");
    release(err);
    return code;
}
static ID3D11VertexShader *make_vs(ID3D11Device *d, const char *src, const char *entry = "main")
{
    ID3D11VertexShader *s = nullptr;
    ID3DBlob *b = compile(src, entry, "vs_5_0");
    if (b) d->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s);
    release(b);
    return s;
}
static ID3D11PixelShader *make_ps(ID3D11Device *d, const char *src, const char *entry = "main")
{
    ID3D11PixelShader *s = nullptr;
    ID3DBlob *b = compile(src, entry, "ps_5_0");
    if (b) d->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s);
    release(b);
    return s;
}
static ID3D11ComputeShader *make_cs(ID3D11Device *d, const char *src, const char *entry)
{
    ID3D11ComputeShader *s = nullptr;
    ID3DBlob *b = compile(src, entry, "cs_5_0");
    if (b) d->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s);
    release(b);
    return s;
}

// ---- parallel copy ----
// One picture is copied in pieces by this thread and the helpers; the caller is told when the pieces are done, in order, so the
// graphics card can fetch the first ones while the last are still being written.
struct CopyPool
{
    enum { THREADS = 3, MAX_PIECES = 32 };
    struct Piece { uint8_t *d; const uint8_t *s; size_t dp, sp, bytes; int rows; };
    HANDLE wake[THREADS]{}, thread[THREADS]{};
    Piece piece[MAX_PIECES]{};
    int pieces = 0;
    std::atomic<int> next{0}, inside{0};
    std::atomic<bool> done[MAX_PIECES]{};
    volatile LONG stop = 0;
    struct Arg { CopyPool *p; int i; } args[THREADS];
    static void run_piece(const Piece &k)
    {
        if (k.dp == k.sp && k.dp == k.bytes) { memcpy(k.d, k.s, k.bytes * (size_t)k.rows); return; }
        for (int y = 0; y < k.rows; y++) memcpy(k.d + k.dp * y, k.s + k.sp * y, k.bytes);
    }
    bool one()
    {
        int i = next.fetch_add(1);
        if (i >= pieces) return false;
        run_piece(piece[i]);
        done[i].store(true, std::memory_order_release);
        return true;
    }
    static DWORD WINAPI main(void *v)
    {
        auto *a = (Arg *)v;
        CopyPool *p = a->p;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        for (;;)
        {
            WaitForSingleObject(p->wake[a->i], INFINITE);
            if (p->stop) return 0;
            p->inside++;
            while (p->one()) {}
            p->inside--;
        }
    }
    void start()
    {
        for (int i = 0; i < THREADS; i++)
        {
            args[i] = {this, i};
            wake[i] = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            thread[i] = CreateThread(nullptr, 0, main, &args[i], 0, nullptr);
        }
    }
    void finish()
    {
        stop = 1;
        for (int i = 0; i < THREADS; i++)
            if (thread[i]) { SetEvent(wake[i]); WaitForSingleObject(thread[i], 2000); CloseHandle(thread[i]); CloseHandle(wake[i]); thread[i] = nullptr; }
    }
    // piece[0..n) must be filled; submit(i) is called in order on this thread
    template <class F> void run(int n, F submit)
    {
        while (inside) YieldProcessor(); // a helper that woke late for the previous picture
        for (int i = 0; i < n; i++) done[i].store(false, std::memory_order_relaxed);
        pieces = n;
        next.store(0, std::memory_order_release);
        for (int i = 0; i < THREADS; i++) if (thread[i]) SetEvent(wake[i]);
        int sent = 0;
        bool more = true;
        while (sent < n)
        {
            if (done[sent].load(std::memory_order_acquire)) { submit(sent++); continue; }
            if (more) more = one(); else YieldProcessor();
        }
        next.store(MAX_PIECES, std::memory_order_release);
    }
};

// ---- state ----
struct Lock { SRWLOCK l = SRWLOCK_INIT; };
static HWND window;
static ID3D11Device *dev;             // frame device
static ID3D11DeviceContext *ctx;      // used inside gl
static Lock gl;
static IDXGIAdapter1 *adapter;
static CopyPool pool;
static int W, H;
static VideoFormat fmt;
static ID3D11Texture2D *planeY, *planeUV, *packed, *tex[TEXTURES];
// One piece of a picture on its way: a band of rows of one plane. Three sets, so a band is never written while it is still read.
struct Band { ID3D11Texture2D *plane, *stage[3]; size_t offset, pitch, bytes; int y, rows; };
static Band bands[CopyPool::MAX_PIECES];
static int band_count, band_set, band_steps; // band_steps: pieces of the luma (or packed) plane; the chroma pieces follow
static ID3D11RasterizerState *scissor;
static ID3D11ShaderResourceView *srvY, *srvUV, *srvPacked, *srvTex[TEXTURES];
static ID3D11RenderTargetView *rtv[TEXTURES];
static HANDLE nt[TEXTURES];
static ID3D11Query *query[INPUTS], *hud_query, *spare_query;
static ID3D11Fence *fence;              // converted originals: can be waited for without the context
static ID3D11DeviceContext4 *ctx4;
static UINT64 fence_next, fence_of[INPUTS];
// 1.0.5: fence_of: the original is converted (what the engines read). fence_shown: its DLSS 5 picture is done as well (what is shown).
// With DLSS 5 "default" order the two differ, so VFG / DLSS FG no longer wait behind DLSS 5 (and behind its network of the picture before).
static UINT64 fence_shown[INPUTS];
static ID3D11VertexShader *vs_full, *vs_hud;
static ID3D11PixelShader *ps_convert, *ps_compose;
static ID3D11ComputeShader *cs_count, *cs_map, *cs_luma, *cs_bits, *cs_cell, *cs_act, *cs_block, *cs_detail, *cs_gain;
static ID3D11Buffer *cb_convert, *cb_hud, *cb_text, *cb_flags;
// text protection: luma of the last two originals, what each pixel is (two, alternating), counts per cell, memory, blocks
static struct Map { ID3D11Texture2D *t; ID3D11ShaderResourceView *s; ID3D11UnorderedAccessView *u; } t_luma[2], t_bits[2], t_cell, t_mem, t_act, t_block;
static int text_turn, text_pairs, text_dw, text_dh;
static Map o_luma[2], o_ema, o_ev, o_h, o_w;
static Map det[INPUTS], det_made, det_gain; // even_detail
static uint64_t det_id[INPUTS];
static int ov_turn, ov_pairs, ov_w, ov_h;
static unsigned ov_count;
static ID3D11ComputeShader *cs_ov_luma, *cs_ov_map, *cs_ov_dh, *cs_ov_dv;
static ID3D11Buffer *cb_ov;
// 12-11 (user: "가운데 위쪽 방향 알려주는 줄이 문제 · 화면에 이상하게 남은 경우"): the compass letters slide along the protected
// line, and the mean of two originals drew both places of a letter. Where the two originals differ a lot (something moves over
// the line) the made picture is kept. PKAPP_OVERLAY_AGREE=0: the mean everywhere (before).
static bool ov_agree() { static const bool r = [] { wchar_t v[4]; return !(GetEnvironmentVariableW(L"PKAPP_OVERLAY_AGREE", v, 4) && v[0] == L'0'); }(); return r; }
// 12-11: forget fast where the line is gone from both originals, and at a scene cut. PKAPP_OVERLAY_FORGET=0: before.
static bool ov_forget() { static const bool r = [] { wchar_t v[4]; return !(GetEnvironmentVariableW(L"PKAPP_OVERLAY_FORGET", v, 4) && v[0] == L'0'); }(); return r; }
static int ov_mode() { static const int m = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_OVERLAY", v, 8) ? _wtoi(v) : -1; }(); return m >= 0 ? m : tune.overlay ? 1 : 0; } // 12-11: the switch in the window; PKAPP_OVERLAY overrides (2: shown in magenta)
static ID3D11SamplerState *linear;
static ID3D11Texture2D *hud_ref, *hud_count, *hud_map;
static ID3D11UnorderedAccessView *u_ref, *u_count, *u_map;
static ID3D11ShaderResourceView *s_count, *s_map;
static unsigned long long hud_sources;
static volatile LONG tex_generation; // the presenter reopens the shared textures when this changes
static Lock tex_lock;                // nt[] while they are replaced
static bool have_multi, have_nr;

// capture side
static int cur = -1, prev = -1, next_out, next_set;
static volatile bool hl_used; // the engine reads the originals without their moving HUD
static uint64_t ids[INPUTS], next_id;
// 12-07: motion vectors for AMD FSR FG (a shared R16G16_FLOAT texture, engine slot 5) and which pair the motion search last saw
static ID3D11Texture2D *mv_tex;
static ID3D11UnorderedAccessView *mv_uav;
static HANDLE mv_nt;
// 12-23 (user: letters break with RIFE on an RX 6600; solved before on the user's Jetson build): RIFE's motion and mask for the
// protections, RIFE only (the other models do not tell their motion). Text: a panel replaced between two originals comes from the
// newer one (pop_rule, pop_box). HUD, text and see-through HUD: pieces RIFE dragged out of them are taken out (rf_s).
static ID3D11Texture2D *rf_tex;
static ID3D11ShaderResourceView *rf_s;
static int pop_rule, pop_box[4];
static bool rf_now; // rf_s belongs to the made picture
static int rife_protect_mode() { static const int m = [] { wchar_t v[4]; return GetEnvironmentVariableW(L"PKAPP_RIFE_PROTECT", v, 4) ? _wtoi(v) : 1; }(); return m; } // tests: 0 off, 2 shown in colour, 3 only the panels, 4 only the pieces
static ID3D11Texture2D *dp_tex; // 12-07 evening: the depth made from the motion (extra_depth_out), slot 6
static ID3D11UnorderedAccessView *dp_uav;
static HANDLE dp_nt;
static float dp_px() { static const float v = [] { wchar_t t[16]; return GetEnvironmentVariableW(L"PKAPP_DEPTH_PX", t, 16) ? (float)_wtof(t) : 6.f; }(); return v; }
static volatile uint64_t mv_of, mv_from;
static long long mv_used, mv_zero;
static bool cut_next;
static int behind;                    // pictures in a row that found the engine still busy
static int extra_lines = 360;           // motion search of the extrapolation
static volatile LONG slow_count;      // made pictures in a row that took longer than the game's own interval
static std::vector<uint8_t> sample_now, sample_last;
static std::vector<uint8_t> sample_of[INPUTS];
static double src_ms = 1000.0 / 60;
static LONGLONG last_source;

// worker
static struct Job { int a, b, out, set, m; uint64_t ida, idb; LONGLONG arrival; bool gen, late, fresh; double rate, past; bool early; UINT64 fence; uint64_t seen; bool hard; double diff, local; } job; // rate, past: the motion found belongs to a longer or shorter time than usual
static volatile LONG busy, stop_all, gen_fail, engine_broken, made_with_engine; // the first pictures of an engine may take seconds (shaders are built)
static volatile LONG64 busy_since;
static HANDLE shown_event; // an original was presented
static HANDLE job_wake, worker_handle, present_handle, setup_handle, setup_wake;
static double lead_ms = 4;
static LONGLONG last_due;

// engine
static Engine engine;
// 1.0.4 (12-03): DLSS FG with NVIDIA VFG beside it for fast motion. DLSS FG follows the motion with its own optical flow and the
// vectors given to it change nothing (same PSNR with none, block-matched or reversed ones), so it
// smears fast camera turns (17% of the made pictures of a GTA6 turn at 2x). On the same recording (pictures made between two
// originals against the real one between them) VFG was better on 93-100% of the pairs; where the two originals differ by more
// than 8 (mean of 255) VFG +1.3 dB (a turn) / +3.9 dB (fast all along), the worst DLSS FG pair 23.8 -> 28.5 dB. Those pairs,
// and half a second after one, are made by VFG. PKAPP_NO_ALT: DLSS FG alone (tests).
static Engine alt;
static bool alt_ok, use_alt;
static LONGLONG alt_until;
static Lock engine_lock; // exclusive: setup or worker
static std::string engine_reason;
static Lock reason_lock;
static int engine_w, engine_h, engine_model = -1;
static bool engine_multi, engine_fine; // fine: FSR 3 at 4K with the full flow
static bool engine_words;             // 12-24: VFG was opened with the moving HUD apart (the text protection of VFG)
static bool engine_two;               // 12-11: opened with two VFG models (high in the middle); part of what opens it again
// 12-29 (user: "프쏙도 VFG 해상도 선택 할 수 있게 해줘"): NVIDIA's own VFG file reads FGX_LARGE_FLOW_RESOLUTION with the C runtime's getenv
// when it is opened (medium only): the short side of the picture it looks for the motion in, 540 unless told.
static int engine_vfgres;
// 12-30: with the quality on automatic a card that cannot keep up at a chosen 720p-1080p goes to 540p first, only then to low
static volatile bool vfg_res_low;
static LONG vfg_res_seen = -1;
static int vfg_res_px(int h) { if (vfg_res_seen != tune.vfg_res) { vfg_res_seen = tune.vfg_res; vfg_res_low = false; } if (vfg_res_low && tune.vfg_q == 3) return 540; static const int px[4] = {540, 720, 864, 1080}; return bench_running ? 540 : std::max(540, std::min(h, px[std::clamp((int)tune.vfg_res, 0, 3)])); }
bool video_vfg_res_lowered() { return tune.vfg_q == 3 && tune.vfg_res > 0 && vfg_res_low; }
static void vfg_res_say(int px)
{
    static bool told;
    if (px == 540 && !told) return;
    told = true;
    char v[8]; sprintf(v, "%d", px);
    SetEnvironmentVariableA("FGX_LARGE_FLOW_RESOLUTION", px == 540 ? nullptr : v);
    typedef int(__cdecl * Put)(const char *, const char *);
    HMODULE crt = GetModuleHandleW(L"ucrtbase.dll");
    if (Put put = crt ? (Put)(void *)GetProcAddress(crt, "_putenv_s") : nullptr) put("FGX_LARGE_FLOW_RESOLUTION", px == 540 ? "" : v);
    logf("engine: VFG medium looks for the motion at %dp", px);
}
static int engine_vfgq = -1;          // VFG quality the engine (or the VFG beside DLSS FG) was opened with
// 1.1.7 (12-09, user): VFG quality automatic = high where the card keeps up, else low (medium blends two pictures where the motion
// is large: 15 fps sample, scooter in three, railings twisted; high: least error 0.103 and sharp, low: lightest and clean).
// High is tried first; made pictures over 60% of the source interval for 8 pairs within a second (after the first 2 s) -> low for this
// picture size until the program ends. The same for the VFG beside DLSS FG (fast scenes; 15 fps sample: every pair): with low there
// the scooter was one and sharp but the error grew (PSNR median 25.2 -> 23.7), so it starts high too.
static int vfg_low_h = -1;               // the picture height high did not keep up with
static ULONGLONG vfg_opened;             // when the VFG engine was last opened (its first pictures are slow)
static ULONGLONG vfg_grace;              // after high -> low: what high left late is not held against the multiplier
// Remembered (ini vfg_low_<card>_<height>_<fps>) so the next start of the same card, picture size and frame rate begins low:
// trying high again cost 4-6 s of skipped pictures at 4K 60 fps (12-09).
static std::wstring vfg_low_key()
{
    unsigned h = 2166136261u;
    if (adapter) { DXGI_ADAPTER_DESC1 d; if (SUCCEEDED(adapter->GetDesc1(&d))) for (const wchar_t *c = d.Description; *c; c++) h = (h ^ (unsigned)*c) * 16777619u; }
    const int fps = std::max(10, (int)std::lround(1000.0 / src_ms / 10.0) * 10);
    wchar_t k[64];
    swprintf(k, 64, L"vfg_low_%08x_%d_%d", h, H, fps);
    return k;
}
// 12-10 (test, PKAPP_VFG_MIX=1): automatic quality with two models. High is opened as "high in the middle, medium beside it"
// (3x / 4x: only the middle picture of a pair is high, PK_VFG_SIDE in the engine), and what does not keep up goes to medium,
// not low (15 fps sample: low tore a moving head apart, medium doubled it; 4K 4x 30 fps on a 5080: high + medium kept up).
// PKAPP_VFG_MIX=2: the side pictures are made from the middle one (1/4 = original A to the middle, PK_VFG_HALF in the engine):
// no doubled heads at 1/4 and 3/4 in the 15 fps sample, about as fast as =1.
// 12-10 (user): =2 is the default for automatic; PKAPP_VFG_MIX=0 (the 1.1.7 automatic: high, low) or =1 for tests
static int vfg_mix_kind() { static const int k = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_VFG_MIX", e, 4) && e[0] >= L'0' && e[0] <= L'2' ? e[0] - L'0' : 2; }(); return k; }
static bool vfg_mix() { return vfg_mix_kind() != 0; }
// 12-25 (user, after the delay table: high is 31 / 45 / 50 ms at 2x / 3x / 4x on a 5080, medium 23 / 31 / 33): automatic makes medium,
// low when the card falls behind; high only when chosen by hand. PKAPP_VFG_AUTO_HIGH=1: high first, as from 1.1.7 to 12-25.
static bool vfg_medium_top() { static const bool h = GetEnvironmentVariableW(L"PKAPP_VFG_AUTO_HIGH", nullptr, 0) > 0; return vfg_mix() && !h; }
static bool vfg_mix_low; // two models: medium did not keep up either (4K 60 fps 2x on a 5080), low for the rest of the run
// 12-11 (user: "가운데부터로 해줘"): a lower quality was remembered across starts (ini) and kept for the whole run: one heavy moment
// (DLSS 5 on at 4x, or a menu at 60 fps: "high -> medium (23.5 ms for 16.7)") left every later start on medium, also with DLSS 5
// off. Now it lasts only while the things it was measured with stay: multiplier, DLSS 5 and its size, model, and the source frame
// rate (another one for 5 s: high is tried again). PKAPP_VFG_REMEMBER=1: remembered across starts as before.
static bool vfg_remember() { static const bool r = GetEnvironmentVariableW(L"PKAPP_VFG_REMEMBER", nullptr, 0) > 0; return r; }
static int vfg_drop_fps;          // the source frame rate when it was lowered
static int vfg_fps_now() { return src_ms > 1 ? std::max(10, (int)std::lround(1000.0 / src_ms / 10.0) * 10) : 0; }
static void vfg_lowered() { vfg_drop_fps = vfg_fps_now(); }
static void vfg_try_high(const char *why)
{
    if ((vfg_low_h < 0 || vfg_medium_top()) && !vfg_mix_low) return;
    vfg_low_h = vfg_medium_top() ? H : -1;
    vfg_mix_low = false;
    logf("engine: VFG quality automatic: %s again (%s)", vfg_medium_top() ? "medium" : "high", why);
}
// 12-11 (user: "자동으로 높음에서 보통으로 내렸나? 그렇게 하지 말고 그냥 프쏙 홈에 보여 줘, 프레임에 보여 주지 말고"): automatic keeps
// high; when it would have lowered, nothing is written over the picture: the home screen's VFG row says so (video_vfg_heavy_note).
// PKAPP_VFG_AUTO_LOWER=1: lowered as before (tests).
static bool vfg_auto_lower() { static const bool r = GetEnvironmentVariableW(L"PKAPP_VFG_AUTO_LOWER", nullptr, 0) > 0; return r; }
// 12-12 (test, PKAPP_VFG_AUTO_FLOOR=1; the 5080 slowed to a 3070): automatic kept high also where high cannot keep up at all
// (1080p 30 fps: 40-46 ms a picture for 33.4, the screen at 15 fps, under the 30 of the game, and "too slow" undone each time).
// With this, a heavy moment still keeps high; a picture slower than the source interval (stuck) lowers it one step.
// 12-12 (user, after the 3070-level tests: "그량 자동으로 내리기 해야 겠는네"): on by default; PKAPP_VFG_AUTO_FLOOR=0 keeps high as on 12-11.
// Lowered this way nothing is written over the picture (12-11): the home screen's VFG row says so.
static bool vfg_auto_floor() { static const bool r = [] { wchar_t v[8] = {}; return !(GetEnvironmentVariableW(L"PKAPP_VFG_AUTO_FLOOR", v, 8) && v[0] == L'0'); }(); return r; }
static volatile ULONGLONG vfg_floor_at; // when the floor lowered high (home note)
static volatile LONG vfg_heavy_n, vfg_heavy_late, vfg_heavy_of; // times it would have lowered; originals late / of, last time
static volatile ULONGLONG vfg_heavy_at;
static void vfg_heavy(const char *what, long long late, long long of)
{
    InterlockedIncrement(&vfg_heavy_n); InterlockedExchange(&vfg_heavy_late, (LONG)late); InterlockedExchange(&vfg_heavy_of, (LONG)of);
    vfg_heavy_at = GetTickCount64();
    logf("engine: VFG quality automatic: kept high (%s; lowering is off, PKAPP_VFG_AUTO_LOWER=1 turns it on)", what);
}
// 12-12 (3070 19th: "홈 화면에서 VFG 화질 설명 줄이 안 보여"): the home screen has no VFG row; the step down is said there too,
// for 10 minutes (12-11 decision: told on the home screen, not over the picture)
std::wstring video_vfg_floor_home()
{
    if (tune.vfg_q != 3 || !vfg_floor_at || vfg_low_h != H || GetTickCount64() - vfg_floor_at > 600000) return {};
    if (vfg_medium_top() && !vfg_mix_low) return {}; // medium is where it starts
    const bool low = !(vfg_mix() && !vfg_mix_low);
    return low ? tr(L"VFG 자동: 그래픽카드에 맞춰 낮음으로 만들어요", L"VFG Auto: Low, to keep up")
               : tr(L"VFG 자동: 그래픽카드에 맞춰 보통으로 만들어요", L"VFG Auto: Medium, to keep up");
}
std::wstring video_vfg_heavy_note()
{
    // 12-12 (user: "안내가 너무 길고 ... 중복하는설명도 있고"): the row says "자동 · 지금 보통" in green already: only why, in one short line
    if (tune.vfg_q != 3) return {};
    if (vfg_medium_top()) return vfg_floor_at && vfg_mix_low && vfg_low_h == H ? tr(L"\n그래픽카드가 보통을 못 따라가 낮췄어요", L"\nLowered: the card could not keep up with Medium") : L"";
    if (vfg_floor_at && vfg_low_h == H) return tr(L"\n그래픽카드가 높음을 못 따라가 낮췄어요", L"\nLowered: the card could not keep up with High");
    if (!vfg_heavy_n || GetTickCount64() - vfg_heavy_at > 600000) return {};
    return tr(L"\n높음이 무거운 장면이 있어요 · 끊기면 보통을 골라 보세요", L"\nHigh is heavy in places · if it stutters, choose Medium");
}
static int vfg_quality_now()
{
    const int q = (int)tune.vfg_q;
    if (q >= 0 && q <= 2) return q;
    {
        static long long sig = -1;
        const long long now_sig = (long long)tune.mult | (long long)tune.nr << 4 | (long long)tune.nr_size << 5 | (long long)tune.model << 8;
        // 12-12 (user, 3070 level: "DLSS5 키고 끄는 사이에 이상하게 랙걸리는"): each DLSS 5 switch tried high again and fell back 3 s
        // later: two engine restarts (~0.5 s of originals only each) at every switch. Now the step reached is kept for each set of
        // settings for 10 minutes, and a heavier setting (DLSS 5 on, more pictures, a bigger DLSS 5 size) keeps the lower step.
        // PKAPP_VFG_RETRY_ALL=1: high is tried again at every change (as before).
        static const bool retry_all = GetEnvironmentVariableW(L"PKAPP_VFG_RETRY_ALL", nullptr, 0) != 0;
        struct Step { int low_h; bool mix_low; ULONGLONG at; };
        static std::map<long long, Step> step_of;
        if (sig >= 0 && now_sig != sig)
        {
            step_of[sig] = {vfg_low_h, vfg_mix_low, GetTickCount64()};
            const bool lowered = (vfg_low_h >= 0 && !vfg_medium_top()) || vfg_mix_low;
            auto it = step_of.find(now_sig);
            auto part = [](long long v, int at, int bits) { return (v >> at) & ((1 << bits) - 1); };
            const bool heavier = part(now_sig, 8, 8) == part(sig, 8, 8) && part(now_sig, 0, 4) >= part(sig, 0, 4) && part(now_sig, 4, 1) >= part(sig, 4, 1) && part(now_sig, 5, 3) >= part(sig, 5, 3);
            if (retry_all) vfg_try_high("settings changed");
            else if (it != step_of.end() && GetTickCount64() - it->second.at < 600000)
            {
                if (it->second.low_h != vfg_low_h || it->second.mix_low != vfg_mix_low) logf("engine: VFG quality automatic: as before with these settings (%s)", (it->second.low_h >= 0 && !vfg_medium_top()) || it->second.mix_low ? "lowered" : vfg_medium_top() ? "medium" : "high");
                vfg_low_h = it->second.low_h;
                vfg_mix_low = it->second.mix_low;
            }
            else if (lowered && heavier) logf("engine: VFG quality automatic: kept lowered (the new settings are heavier)");
            else vfg_try_high("settings changed");
            vfg_heavy_n = 0;
        }
        sig = now_sig;
    }
    if (vfg_medium_top() && vfg_low_h != H) { vfg_low_h = H; vfg_mix_low = false; } // the start, or another picture size: medium is tried anew
    if (vfg_low_h == H) return vfg_mix() && !vfg_mix_low ? 1 : 0;
    static std::wstring last_key;
    static bool last_low;
    const std::wstring k = vfg_low_key();
    if (k != last_key) { last_key = k; last_low = vfg_remember() && ini_int(k.c_str(), 0) != 0; if (last_low) logf("engine: VFG quality automatic: low (remembered %ls)", k.c_str()); }
    return last_low ? (vfg_mix() && !vfg_mix_low ? 1 : 0) : 2;
}
int video_engine_vfgq() { return engine_vfgq; } // 12-12: the benchmark waits for the quality it asked for
const wchar_t *video_vfg_auto_now() { return tune.vfg_q == 3 ? (vfg_low_h == H || vfg_medium_top() ? (vfg_mix() && !vfg_mix_low ? L"medium" : L"low") : L"high") : nullptr; }
static int flow_level, flow_user, flow_n;
static double flow_ms;
static ULONGLONG flow_since;
static bool flow_raised;

// RIFE 4.6 looks nearly the same with a quarter motion size at 1440p and more, and is several ms faster there.
// 11-26 GTA6 (4K, 30 fps game): 4.15 lite with the full motion size was both slower and worse on fast camera turns (15->30 test,
// same pairs: full 20.87 / half 25.26 dB turning, 38.19 / 38.33 calm; 58 / 25 ms), so it now uses half at 30 fps too.
static int flow_base(int model) { (void)model; return (int64_t)W * H >= 2560LL * 1440 ? 2 : 1; }
static int engine_family() { return engine_model >= 0 ? model_by_id(engine_model)->family : -1; }
static bool text_still() { return tune.text && engine_family() != FAMILY_VFG; } // 12-24 (user): with VFG the text switch is the moving HUD (hudlayer.cpp); the still text made VFG worse beside subtitles
// Motion check of made pictures: asked for, or where the picture matters most with a model that leaves ghosts beside moving figures.
static bool nr_wanted();
// 12-16 (user): DLSS 5 looks at every original while it can; behind, at every second to sixth one (nr.cpp share), so that the originals
// keep their rate. Judged once a second (setup thread): what one original costs the card against the time there is for it.
static volatile LONG light; // 12-31, see light_wanted()
static volatile int nr_every_now = 1;
static const double LOOKS_MS = 33.3; // DLSS 5 alone: the time between two looks of the network
int video_nr_every() { return nr_every_now; }
static bool vfg_size_first(double took, double src);
static void nr_share_judge(double nr_one, double gen, double every_ms)
{
    static const int fixed = [] { wchar_t v[4] = L""; return GetEnvironmentVariableW(L"PKAPP_NR_SHARE", v, 4) ? _wtoi(v) : -1; }(); // tests: 0 off, 1-6 fixed
    if (fixed >= 0) { nr_every_now = std::max(1, std::min(6, fixed)); return; }
    // 12-31 (user: DLSS 5 alone over a game on this card, as light as it can be): what the network costs hardly depends on its picture's size
    // (5080 over Forza: 1.8 ms at 300 lines, 2.6 at 800), so it looks less often: about 30 times a second, its change follows the motion in between
    // (the change trembles as much as with a look at every one: 0.546 against 0.537)
    if (light && tune.nr)
    {
        static double calm;
        calm = calm > 0 ? calm + 0.1 * (every_ms - calm) : every_ms;
        const double want = LOOKS_MS / std::max(3.0, calm);
        if (want > nr_every_now + 0.75 || want < nr_every_now - 0.75) nr_every_now = std::max(1, std::min(5, (int)(want + 0.5)));
        return;
    }
    static ULONGLONG at;
    static int up, down, hold = 5;
    static ULONGLONG lowered_at;
    const ULONGLONG t = GetTickCount64();
    if (!tune.nr || nr_one <= 0) { nr_every_now = 1; up = down = 0; return; }
    if (t - at < 1000) return;
    at = t;
    const int now = nr_every_now;
    auto need = [&](int k) { return nr_one / k + gen + 0.5; };
    // only while DLSS 5 is a real part of it (over an eighth of the time): where making alone is too slow, looking less often helps nobody
    // (5080 1080p VFG high: 3 ms + 24 ms, every sixth one and still behind, and the VFG quality was judged 15 s later for it)
    static LONG64 src_was, skip_was;
    const LONG64 came = num.sources - src_was, missed = num.skipped - skip_was;
    src_was = num.sources; skip_was = num.skipped;
    const bool behind = came >= 10 && came < 1000 && missed * 20 > came; // originals really skipped (over one in twenty), whatever the sum says
    // 12-17 (user, capture card, 30 fps game, 4x, DLSS 5 normal: "wobbles"): originals were skipped for another reason (7.2 + 8.8 ms of
    // 33.7, the card half idle), DLSS 5 went to every second one and never came back. Skipped originals count only while the card's
    // work is a real part of the time between them.
    const bool busy_behind = behind && need(now) > 0.6 * every_ms, busy_after = behind && need(now - 1) > 0.6 * every_ms;
    up = (busy_behind || need(now) > 0.92 * every_ms) && nr_one / now > 0.12 * every_ms ? up + 1 : 0;
    down = now > 1 && !busy_after && need(now - 1) < 0.72 * every_ms ? down + 1 : 0;
    int next = now;
    // 12-30 (the card filled to 94% by a second program, 2 layers, 4x): DLSS 5 went to every second original (it trembles more) while
    // the finer VFG motion size was kept. The size goes first; DLSS 5 only when that was not enough (5 s later at the earliest).
    if (up >= 2 && now == 1 && vfg_size_first(need(1), every_ms)) { up = -3; return; }
    if (up >= 2 && now < 6) next = now + 1;
    else if (down >= hold) next = now - 1;
    if (next == now) return;
    if (next < now) lowered_at = t;
    else
    {
        if (lowered_at && t - lowered_at < 20000) hold = std::min(60, hold * 3); // too much at once again: the next try later
    }
    up = down = 0;
    nr_every_now = next;
    logf("nr: looks at every %d. original now (%.1f ms for one, %.1f to make, %.1f between originals)", next, nr_one, gen, every_ms);
}
static ID3D11ShaderResourceView *original_view(int slot);
static bool repair_on() { return tune.repair || (!bench_running && !tune.early && tune.share >= 50 && tune.mult == 2 && (engine_family() == FAMILY_FSR3 || engine_family() == FAMILY_AMDFG)); }
static void fill_mult(int &m, const ModelInfo *info) { m = tune.mult; if (m < 2 || m > 4 || (m > 2 && !info->multi)) m = 2; }
// 12-03 (Switch): 3x / 4x of a 45-60 fps game is more pictures than the monitor shows (4 x 60 = 240 on 160 Hz): they were dropped
// unevenly. The pictures per original are lowered to what the monitor shows; up again only with room (no flipping back and forth).
// 2x only for VFG / RIFE (their 3x / 4x engine also makes single pictures), otherwise 3x at the least. PKAPP_CAP=0: tests.
static volatile int mult_now = 2; // the pictures per original of the last pair (for the recording)
int video_mult_now() { return mult_now; } // the multiplier really used (lowered to the monitor)
// 12-12 (user, after "설정에서도 3, 2배로 내리면서": "게임하다가 중간에 갑자기 내려가는데 ... 배수를 내리는게 아니고", then "배수는 안 내림"):
// the multiplier is not lowered at all, neither the setting nor the pictures made (slow_cap, 1.0.4-12-12): the home screen and the
// multiplier row say the card cannot keep up with it. What does not keep up at all ends in "too slow, originals only" as at 2x.
// PKAPP_MULT_LOWER=1: fewer pictures made as before (tests). 12-12 (user, 3070 19th): where making would stop altogether ("too slow,
// originals only") one picture fewer is made after all (see speed_check).
static bool mult_lower() { static const bool r = [] { wchar_t v[4] = {}; return GetEnvironmentVariableW(L"PKAPP_MULT_LOWER", v, 4) && v[0] == L'1'; }(); return r || bench_running; } // the benchmark as before
static volatile LONG nr_short_mem; // 12-31: over a game on this card: so slow that its memory must be full
volatile ULONGLONG nr_short_at; // 12-12: DLSS 5 could not keep up (home screen)
static bool nr_size_lower() { static const bool r = [] { wchar_t v[4] = {}; return GetEnvironmentVariableW(L"PKAPP_NR_SIZE_LOWER", v, 4) && v[0] == L'1'; }(); return r; }
std::wstring video_nr_note()
{
    if (!nr_short_at || !tune.nr) return {};
    const ULONGLONG ago = (GetTickCount64() - nr_short_at) / 1000;
    if (ago > 120) return {};
    wchar_t t[160];
    (void)ago; // 12-12 (user: "안내가 너무 길고"): one short line, no time
    if (nr_short_mem) return tr(L"그래픽 메모리가 모자라요 · 게임의 텍스처 품질을 한 단계 낮춰 보세요", L"Graphics memory is full · try a lower texture quality in the game");
    swprintf(t, 160, L"%ls", tr(L"DLSS 5가 못 따라가요 · 처리 해상도를 낮춰 보세요", L"DLSS 5 can't keep up · try a smaller size"));
    return t;
}
static volatile int slow_cap = 4; // the most pictures per original (see below)
static volatile LONG mult_short_m;
static volatile ULONGLONG mult_short_at;
static void mult_short(int m) { if (bench_running) return; if (!mult_short_at || mult_short_m != m) logf("video: %dx does not keep up (the multiplier is kept, told on the home screen)", m); mult_short_m = m; mult_short_at = GetTickCount64(); }
bool video_mult_take_save() { return false; }
std::wstring video_mult_note(bool home)
{
    if (!mult_short_at || tune.mult != mult_short_m || !tune.on) return {};
    if (slow_cap < tune.mult && mult_now > 0 && mult_now < tune.mult) // 12-12: fewer made instead of originals only: said while it lasts
    {
        wchar_t t[160];
        swprintf(t, 160, tr(L"%ld배를 못 따라가 %d배로 만들어요", L"%ldx can't keep up: %dx is made"), mult_short_m, (int)mult_now);
        return t;
    }
    const ULONGLONG ago = (GetTickCount64() - mult_short_at) / 1000;
    if (ago > (home ? 120u : 600u)) return {};
    wchar_t t[160];
    swprintf(t, 160, tr(L"%ld배를 못 따라가요 · 배수를 낮춰 보세요", L"%ldx can't keep up · try a lower multiplier"), mult_short_m);
    return t;
}
// 12-03 (3070, 144 Hz): src_ms starts at the signal's 60 fps and comes down slowly (and a 45 fps game on a 60 Hz signal swings
// between 16.7 and 33.3 ms), so right after the start 45 fps read as 47: 3 x 47 > 137 -> 2x, and up again only below 42 fps, so it
// stayed at 2x (45 fps 3x and 4x: 89 fps instead of about 130). The rate is now the new pictures counted over two seconds (a count
// of one second swings by one: 44-46), lowered above 97% of the monitor, and one more per original once it fits under 95% for two
// seconds on end. 35 fps 4x stays 3x on 144 Hz (4x without this: 92 fps shown, 493 dropped; 3x: 104 fps, 4 dropped).
// 12-03 (5080, 4K 50 fps, VFG 3x after the fix above): two made pictures per original took 24 ms of 19.4 (150 fps of 4K made and
// shown), so it went to originals only, a try on the now idle card was fast (6.6 ms), back to 3x, too slow again: every 2-3 s,
// 77 fps shown instead of 99 at 2x, 560 dropped. Too slow with more than the fewest pictures now means one picture fewer per
// original, not originals only; it is tried again when the game gets slower (15%) or another multiplier or model is chosen.
// slow_cap: declared above (video_mult_note)
static double slow_rate;
// 12-11 (user: "왜 3배로 뚝 떨어져 ... 천천히 떨어지게"; test PKAPP_SOFT_MULT=1): a card that does not keep up lowers the average
// pictures per original by a quarter at a time (4 -> 3.75 -> 3.5 ...: pairs of 4 and 3 mixed), not 4 -> 3 at once (a 26 fps game
// 104 -> 78 fps shown), and raises it a quarter again after 6 s with few originals lost.
static bool soft_mult() { static const bool r = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_SOFT_MULT", e, 4) && e[0] == L'1'; }(); return r; }
static double soft_m = 4;
static int mult_cap(int m, int family)
{
    static int asked_m, asked_family = -1;
    static bool benching;
    const bool bench_now = bench_running != 0;
    if (benching && !bench_now) asked_family = -2; // 12-11: what the benchmark found too slow is not kept for the game after it
    benching = bench_now;
    if (m != asked_m || family != asked_family) { asked_m = m; asked_family = family; slow_cap = 4; soft_m = 4; }
    if ((slow_cap < 4 || soft_m < 4) && src_ms > 0 && 1000.0 / src_ms < 0.85 * slow_rate) { slow_cap = 4; soft_m = 4; logf("video: the game is slower, more pictures per original tried again"); }
    // 1.0.4 (12-03): the multiplier chosen is made even above the monitor (60 fps 3x and 4x on 160 Hz: 180 and 240 fps), as the
    // user asked; only a card too slow (slow_cap) lowers it. PKAPP_CAP=1 (tests) still fits it under the monitor as below.
    static const bool off = [] { wchar_t e[4]; return !(GetEnvironmentVariableW(L"PKAPP_CAP", e, 4) && e[0] == L'1'); }();
    static int cap = 4;
    static ULONGLONG win_at, fits_since;
    static LONG64 win_n;
    static double counted;
    const int low = (family == FAMILY_VFG || family == FAMILY_RIFE) ? 2 : 3;
    if (m <= 2) return m;
    if (off || num.hz_mhz <= 0 || src_ms <= 0) return std::max(low, std::min(m, (int)slow_cap));
    const ULONGLONG t = GetTickCount64();
    const LONG64 n = num.sources;
    if (!win_at || t - win_at > 5000 || n < win_n) { win_at = t; win_n = n; counted = 0; } // a gap: counted anew
    else if (t - win_at >= 2000) { counted = (double)(n - win_n) * 1000.0 / (double)(t - win_at); win_at = t; win_n = n; }
    const double hz = num.hz_mhz / 1000.0, rate = counted > 5 ? counted : 1000.0 / src_ms;
    int want = cap;
    while (want > 2 && want * rate > (counted > 5 ? 0.97 : 0.95) * hz) want--;
    while (want < 4 && (want + 1) * rate <= 0.88 * hz) want++; // plenty of room: at once, as before (30 fps: 4x from the start)
    if (want == cap && want < 4 && counted > 5 && (want + 1) * rate <= 0.95 * hz)
    {
        if (!fits_since) fits_since = t;
        else if (t - fits_since >= 2000) want++;
    }
    else fits_since = 0;
    if (want != cap)
    {
        logf("video: %d pictures per original at most (%.0f fps on %.0f Hz)", want, rate, hz);
        cap = want;
        fits_since = 0;
    }
    return std::max(low, std::min(m, std::min(cap, (int)slow_cap)));
}

// streaming of a picture while it comes in (below)
static Lock pic_lock; // the capture thread's picture, or the streaming thread
struct Hold { Lock &l; Hold(Lock &x) : l(x) { AcquireSRWLockExclusive(&l.l); } ~Hold() { ReleaseSRWLockExclusive(&l.l); } };
struct Known { uint8_t *p; bool armed; uint64_t saved[CopyPool::MAX_PIECES]; };
static Known known[16];
static int known_count;
static uint64_t mark;
static bool no_stream;
static bool stream_lost; // the driver took a buffer away: not read early until the device is opened again
static struct { int buffer = -1, set, slot = -1, rows; unsigned done, seen; uint64_t hash[CopyPool::MAX_PIECES], last[CopyPool::MAX_PIECES]; bool differs; LONGLONG full_at; } stream;
static HANDLE stream_wake, stream_handle;

// Starting early: the engine starts when most of the picture is there; the lines still missing are guessed from the motion before
// (they are in the picture only while the engine reads it, the original itself is always shown complete).
enum { EARLY_NONE, EARLY_WAITING, EARLY_COMPLETE, EARLY_ORIGINAL, EARLY_NOTHING };
static struct { volatile LONG state; int slot; HANDLE full; LONGLONG arrival; uint64_t id; bool fresh; } ahead;
static ID3D11Texture2D *pred;
static ID3D11RenderTargetView *pred_rtv;
static uint64_t pred_of, fed_of; // the original the guess continues, the last one the motion search saw
static double engine_ms = 4;     // how long an engine takes
// 12-10 (test, PKAPP_GAP2=1): 2x. engine_ms was the time from before flip_gap() to the end of the engine, so it held the wait for a
// gap too; flip_gap() then waited for a gap that long (5080 4K 60 fps VFG high: engine 10.4 ms, engine_ms 20, two flips waited each
// picture, 33 of 60 made a second). With the switch: engine_ms is the engine alone, and 2x does not look for a gap the pictures
// cannot have (half the original's time shorter than the work), as 3x / 4x.
static double last_engine_wall = 0;
static int gap2_kind() { static const int v = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_GAP2", e, 4) && e[0] >= L'0' && e[0] <= L'2' ? e[0] - L'0' : 1; }(); return v; } // 12-17: on (5080, 4K 60 fps 2x: VFG high 47 -> 117 fps shown, DLSS FG 60 -> 117); 0: as before
static bool gap2() { return gap2_kind() != 0; } // 2: engine_ms only, the gap is still looked for
// 12-10 (test, PKAPP_EARLY_FIRST=1): the first made picture of a 3x / 4x pair alone. With VFG two models ("from the middle") the
// first call makes the high middle one too (4K 5080: about 13.5 ms, while engine_ms, the average of the pair, is about 5), so the
// early start of a capture card began later than it could. With the switch the 3x / 4x early start is sized by this time.
static double first_ms = 0;
static bool early_first() { static const int v = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_EARLY_FIRST", e, 4) && e[0] == L'1' ? 1 : 0; }(); return v != 0; }
static double usual_change = 8;

// ---- present queue ----
struct Item { int tex, made; LONGLONG due, arrival; uint64_t order; LONGLONG ct; }; // ct (1.0.4 tests): the game's moment it shows // order: never goes back on the screen
static Item items[12];
static int item_count;
static Lock item_lock;
static HANDLE item_wake;
static volatile LONG redraw;
static int shown_of(int slot);
static bool wait_converted(int slot, UINT64 value = 0);
// 1.0.5 (12-02): GPU work (VFG on CUDA) that runs when a picture is due delays its flip (PresentMon: 0.4-2.4 ms after the present,
// so refreshes of 6.8-9.7 ms with G-SYNC). Before such work: if a picture is due sooner than the work takes, the work waits until
// just after that flip.
static bool gap_off = GetEnvironmentVariableW(L"PKAPP_NO_GAP", nullptr, 0) != 0;
static double gap_waited; // ms, for the pair statistics (PKAPP_STATS)
// 12-28: all of them, the worker thread only. A wait for a flip is our own choice, not work: counted as work, RIFE 4.15 lite at 4K was
// 3.6 or 5.5 ms in the benchmark (score 952-1341 on the same card), its motion size 1/4 or 1/8 from run to run, and in a game the
// automatic size could go down on a card that was fast enough. PKAPP_GAP_IN=1 (tests): as before.
static double gap_sum;
static double gap_since(double from) { static const bool in = GetEnvironmentVariableW(L"PKAPP_GAP_IN", nullptr, 0) != 0; return in ? 0 : gap_sum - from; }
static void flip_gap(double need_ms)
{
    if (gap_off) return;
    // 1.0.4 (12-03, 5080, 4K 60 fps VFG 4x): a picture was due every 4.2 ms and a made one took 3.5: there was never a gap, so every
    // made picture first waited for one or two flips (5.2 ms each, 16.6 of 16.7 for three, GPU 49% busy, 148 fps and 1314 dropped).
    // When the pictures come closer than the work takes, waiting cannot find a gap: the work starts at once.
    if ((mult_now > 2 || (gap2_kind() == 1 && mult_now == 2)) && src_ms > 0 && src_ms / mult_now < need_ms + 1.0) return;
    // 1.0.4 (12-03): pictures closer than a refresh of the monitor (4K 60 fps 4x: 4.2 ms on 160 Hz): the monitor cannot follow each
    // one anyway, so there is no even refresh to keep. With VFG making the next picture ahead (2.4 ms a picture) the waits were all
    // that was left (4.9 of a 15.9 ms pair), and 4x fell back to 3x.
    if (mult_now > 2 && src_ms > 0 && num.hz_mhz > 0 && src_ms / mult_now < 1000000.0 / num.hz_mhz) return;
    for (int k = 0; k < 2; k++)
    {
        LONGLONG now = qpc(), next = 0;
        AcquireSRWLockExclusive(&item_lock.l);
        for (int i = 0; i < item_count; i++) if (items[i].due > now - ticks_of(0.3) && (!next || items[i].due < next)) next = items[i].due;
        ReleaseSRWLockExclusive(&item_lock.l);
        if (!next || next - now > ticks_of(need_ms + 0.5)) return;
        wait_until(next + ticks_of(0.7));
        gap_waited += ms_of(qpc() - now);
        gap_sum += ms_of(qpc() - now);
    }
}
// phase: where between the two originals a made picture lies (for the motion statistics: the game's moment it shows, taken as
// the arrival of the original before + phase x the time between the two arrivals)
static bool pres_log() { static int on = GetEnvironmentVariableW(L"PKAPP_PRESLOG", nullptr, 0) ? 1 : 0; return on; } // 12-07 night tests: every picture posted and shown
// PKAPP_STATS: when the first made picture of a pair passes each step, counted from the arrival of its original
static struct { double sum[6]; int n; } step_t;
static void step_at(int k, LONGLONG arrival)
{
    static const bool on = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) != 0;
    if (!on) return;
    step_t.sum[k] += ms_of(qpc() - arrival);
    if (k == 5 && ++step_t.n == 60) { const double *q = step_t.sum; logf("steps: job %.2f, gap %.2f, engine %.2f, checked %.2f, composed %.2f, finished %.2f", q[0] / 60, q[1] / 60, q[2] / 60, q[3] / 60, q[4] / 60, q[5] / 60); step_t = {}; }
}
static volatile LONG nr_owed = -1; // 12-24: the original whose DLSS 5 is only begun (nr_settle_now)
static void nr_settle_now();
static void post(int t, int made, LONGLONG due, LONGLONG arrival, uint64_t order, float phase = -1)
{
    static LONGLONG last_original;
    if (!made)
    {
        if (nr_owed == t && t >= 0) { AcquireSRWLockExclusive(&gl.l); nr_settle_now(); ReleaseSRWLockExclusive(&gl.l); }
        int s = shown_of(t);
        // 1.0.5: an original with its DLSS 5 picture goes out only once that picture is done (the engines did not wait for it)
        if (s != t && t < INPUTS && fence_shown[t] > fence_of[t] && !wait_converted(t, fence_shown[t])) s = t;
        t = s;
    }
    AcquireSRWLockExclusive(&item_lock.l);
    if (item_count == 12) { memmove(items, items + 1, sizeof(Item) * 11); item_count = 11; num.dropped = num.dropped + 1; }
    int i = item_count++;
    while (i > 0 && items[i - 1].due > due) { items[i] = items[i - 1]; --i; }
    LONGLONG ct = arrival;
    if (made && phase > 0 && last_original && arrival > last_original) ct = last_original + (LONGLONG)(phase * (double)(arrival - last_original));
    if (!made) last_original = arrival;
    items[i] = {t, made, due, arrival, order, ct};
    ReleaseSRWLockExclusive(&item_lock.l);
    if (pres_log()) logf("plog post made=%d order=%llu due=%+.1f arr=%+.1f q=%d", made, (unsigned long long)order, ms_of(due - qpc()), ms_of(arrival - qpc()), item_count);
    SetEvent(item_wake);
}

// ---- GPU waits ----
static bool wait_query(ID3D11Query *q)
{
    ULONGLONG start = GetTickCount64();
    for (int spin = 0;; spin++)
    {
        BOOL done = FALSE;
        AcquireSRWLockExclusive(&gl.l);
        HRESULT hr = ctx->GetData(q, &done, sizeof done, 0);
        ReleaseSRWLockExclusive(&gl.l);
        if (hr == S_OK && done) return true;
        if (FAILED(hr) || GetTickCount64() - start > 2000) return false;
        if (spin < 200) YieldProcessor(); else SwitchToThread();
    }
}

// 1.0.5: a point in the frame device's work (inside gl, sent at once), waited for with an event: no lock, no spinning.
// The query it replaces was looked at under gl again and again (each look holds back the converting thread), and its answer came
// 0.5-0.7 ms after the work on a 5080. Without a fence (Direct3D 11.4) the query as before.
static UINT64 gpu_mark()
{
    if (!fence || !ctx4) { ctx->End(hud_query); ctx->Flush(); return 0; }
    UINT64 v = ++fence_next;
    ctx4->Signal(fence, v);
    ctx->Flush();
    return v;
}
static bool gpu_wait(UINT64 v) // outside gl
{
    if (!v) return wait_query(hud_query);
    UINT64 now = fence->GetCompletedValue();
    if (now == UINT64_MAX) return false; // the device is gone
    if (now >= v) return true;
    static thread_local HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ev || FAILED(fence->SetEventOnCompletion(v, ev))) return wait_converted(0, v);
    if (WaitForSingleObject(ev, 2000) != WAIT_OBJECT_0) return false;
    return fence->GetCompletedValue() != UINT64_MAX;
}
// 1.0.5 tests (PKAPP_STATS): how long the worker waits for the card after the engine: 0 compose, 1 DLSS 5 on a made picture
static void debug_wait(int k, double ms)
{
    static int on = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) ? 1 : 0;
    static double sum[2];
    static int n[2];
    if (!on) return;
    sum[k] += ms;
    if (++n[k] == 120) { logf("wait: %s %.2f ms", k ? "dlss5-made" : "compose", sum[k] / 120); sum[k] = 0; n[k] = 0; }
}
static bool wait_converted(int slot, UINT64 value)
{
    if (!fence) return wait_query(query[slot]);
    if (!value) value = fence_of[slot];
    ULONGLONG start = GetTickCount64();
    for (int spin = 0;; spin++)
    {
        UINT64 v = fence->GetCompletedValue();
        if (v == UINT64_MAX) return false; // the device is gone
        if (v >= value) return true;
        if (GetTickCount64() - start > 2000) return false;
        if (spin < 2000) YieldProcessor(); else SwitchToThread();
    }
}

static volatile LONG from_card; // the last picture was one already on this card (a window, a monitor)
// ---- textures ----
static void free_textures(int from, int to)
{
    AcquireSRWLockExclusive(&tex_lock.l);
    for (int i = from; i < to; i++)
    {
        if (nt[i]) { CloseHandle(nt[i]); nt[i] = nullptr; }
        release(rtv[i]);
        release(srvTex[i]);
        release(tex[i]);
    }
    InterlockedIncrement(&tex_generation);
    ReleaseSRWLockExclusive(&tex_lock.l);
}
static bool make_textures(int from, int to)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = (UINT)W;
    d.Height = (UINT)H;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    AcquireSRWLockExclusive(&tex_lock.l);
    bool ok = true;
    for (int i = from; ok && i < to; i++)
    {
        IDXGIResource1 *r = nullptr;
        ok = SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &tex[i])) && SUCCEEDED(tex[i]->QueryInterface(IID_PPV_ARGS(&r))) &&
             SUCCEEDED(r->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &nt[i])) &&
             SUCCEEDED(dev->CreateRenderTargetView(tex[i], nullptr, &rtv[i])) && SUCCEEDED(dev->CreateShaderResourceView(tex[i], nullptr, &srvTex[i]));
        release(r);
    }
    if (from <= OUT0 && to > OUT0) // the guess of the next picture: with the pictures for generation
    {
        release(pred_rtv);
        release(pred);
        pred_of = 0;
        d.MiscFlags = 0;
        if (ok && (FAILED(dev->CreateTexture2D(&d, nullptr, &pred)) || FAILED(dev->CreateRenderTargetView(pred, nullptr, &pred_rtv)))) release(pred);
    }
    InterlockedIncrement(&tex_generation);
    ReleaseSRWLockExclusive(&tex_lock.l);
    if (!ok) logf("video: textures failed");
    return ok;
}
// 12-15 (game link, HUD apart): the pictures come without the HUD, so the engines, DLSS 5 and the sharpening never see it; the game's
// HUD of each original is kept here under its arrival time and laid over the picture by the presenter. A made picture gets the HUD
// of the newer original (its arrival), so the HUD is never older than without generation.
enum { HUDS = 6 };
static ID3D11Texture2D *link_hud[HUDS];
static HANDLE link_hud_nt[HUDS];
static volatile LONGLONG link_hud_at[HUDS];
static int link_hud_w, link_hud_h, link_hud_next;
static volatile LONG link_hud_gen, link_hud_now; // now: the picture that is coming in has its HUD apart
static void link_hud_free()
{
    AcquireSRWLockExclusive(&tex_lock.l);
    for (int i = 0; i < HUDS; i++) { if (link_hud_nt[i]) CloseHandle(link_hud_nt[i]); link_hud_nt[i] = nullptr; release(link_hud[i]); link_hud_at[i] = 0; }
    link_hud_w = link_hud_h = 0;
    InterlockedIncrement(&link_hud_gen);
    ReleaseSRWLockExclusive(&tex_lock.l);
}
void video_link_hud(ID3D11Texture2D *ui, const D3D11_BOX &box, LONGLONG arrival, bool srgb) // srgb: the values are read as sRGB. Capture thread, before video_on_texture with the same arrival; ui null: this picture has its HUD in it
{
    InterlockedExchange(&link_hud_now, ui != nullptr);
    if (!ui || !dev) return;
    const int w = (int)(box.right - box.left), h = (int)(box.bottom - box.top);
    static bool is_srgb;
    if (w != link_hud_w || h != link_hud_h || srgb != is_srgb)
    {
        link_hud_free();
        D3D11_TEXTURE2D_DESC d{};
        d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = d.ArraySize = 1; d.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
        is_srgb = srgb;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
        bool ok = true;
        AcquireSRWLockExclusive(&tex_lock.l);
        for (int i = 0; ok && i < HUDS; i++)
        {
            IDXGIResource1 *x = nullptr;
            ok = SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &link_hud[i])) && SUCCEEDED(link_hud[i]->QueryInterface(IID_PPV_ARGS(&x))) &&
                 SUCCEEDED(x->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &link_hud_nt[i]));
            release(x);
        }
        link_hud_w = w; link_hud_h = h;
        InterlockedIncrement(&link_hud_gen);
        ReleaseSRWLockExclusive(&tex_lock.l);
        logf("game link: HUD apart %dx%d%s", w, h, ok ? "" : " failed");
    }
    const int i = link_hud_next;
    link_hud_next = (i + 1) % HUDS;
    if (!link_hud[i]) return;
    link_hud_at[i] = 0;
    AcquireSRWLockExclusive(&gl.l);
    ctx->CopySubresourceRegion(link_hud[i], 0, 0, 0, 0, ui, 0, &box); // done before the picture itself is (the same context, waited for before it is posted)
    ReleaseSRWLockExclusive(&gl.l);
    link_hud_at[i] = arrival;
}
void vram_note(const char *what) // how much of the card's memory this program has, and how much it may have
{
    IDXGIAdapter3 *a = nullptr;
    DXGI_QUERY_VIDEO_MEMORY_INFO i{};
    if (adapter && SUCCEEDED(adapter->QueryInterface(IID_PPV_ARGS(&a))) && SUCCEEDED(a->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &i))) { DXGI_QUERY_VIDEO_MEMORY_INFO o{}; a->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &o); logf("vram: %s: %.0f MB (may have %.0f), in the PC's memory %.0f MB", what, i.CurrentUsage / 1048576.0, i.Budget / 1048576.0, o.CurrentUsage / 1048576.0); }
    release(a);
}
static void free_input()
{
    for (int i = 0; i < band_count; i++)
        for (auto &t : bands[i].stage) release(t);
    band_count = 0;
    release(srvY);
    release(srvUV);
    release(srvPacked);
    release(planeY);
    release(planeUV);
    release(packed);
    release(u_ref);
    release(u_count);
    release(u_map);
    release(s_count);
    release(s_map);
    release(hud_ref);
    release(hud_count);
    release(hud_map);
    stream.buffer = -1;
    known_count = 0;
    for (Map *x : {&t_luma[0], &t_luma[1], &t_bits[0], &t_bits[1], &t_cell, &t_mem, &t_act, &t_block, &o_luma[0], &o_luma[1], &o_ema, &o_ev, &o_h, &o_w, &det[0], &det[1], &det[2], &det_made, &det_gain}) { release(x->s); release(x->u); release(x->t); }
    ov_pairs = 0;
    ov_count = 0;
    hud_sources = 0;
    text_pairs = 0;
}
// A plane on the graphics card and the bands it is filled with.
static bool make_plane(int w, int h, DXGI_FORMAT f, size_t offset, size_t pitch, size_t bytes, int count, ID3D11Texture2D **t, ID3D11ShaderResourceView **v)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = (UINT)w;
    d.Height = (UINT)h;
    d.MipLevels = d.ArraySize = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (f == DXGI_FORMAT_B8G8R8A8_UNORM ? D3D11_BIND_RENDER_TARGET : 0);
    if (FAILED(dev->CreateTexture2D(&d, nullptr, t)) || FAILED(dev->CreateShaderResourceView(*t, nullptr, v))) return false;
    if (from_card && light) { ID3D11Texture2D *&x = *t; release(*v); release(x); return true; } // written straight into the original (on_picture)
    if (from_card) return true; // it comes over the card, not through memory: no upload buffers
    d.BindFlags = 0;
    d.Usage = D3D11_USAGE_STAGING;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    for (int i = 0; i < count; i++)
    {
        int y0 = h * i / count, y1 = h * (i + 1) / count;
        Band &b = bands[band_count];
        b = {*t, {}, offset + pitch * (size_t)y0, pitch, bytes, y0, y1 - y0};
        d.Height = (UINT)(y1 - y0);
        band_count++;
        for (auto &s : b.stage)
            if (FAILED(dev->CreateTexture2D(&d, nullptr, &s))) return false;
    }
    return true;
}
static bool make_map(Map &x, int w, int h, DXGI_FORMAT f)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = (UINT)w;
    d.Height = (UINT)h;
    d.MipLevels = d.ArraySize = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &x.t)) || FAILED(dev->CreateShaderResourceView(x.t, nullptr, &x.s)) || FAILED(dev->CreateUnorderedAccessView(x.t, nullptr, &x.u))) return false;
    const UINT zero[4] = {};
    const float zerof[4] = {};
    if (f == DXGI_FORMAT_R8_UNORM) ctx->ClearUnorderedAccessViewFloat(x.u, zerof);
    else ctx->ClearUnorderedAccessViewUint(x.u, zero);
    return true;
}
static LONG range_used, clean_used;
static volatile bool pq_input; // the picture is HDR10 (PQ, BT.2020) from a game console
static LONG range_of(const VideoFormat &f) { return tune.range == 1 || (tune.range == 0 && f.full); }
static void convert_constants(const VideoFormat &f) // inside gl
{
    range_used = range_of(f);
    pq_input = f.pixel == Pixel::p010 && tune.hdr_in != 0;
    struct { UINT w, h, kind, full, sd, flip, pq, pad; float noise, edge, rest[2]; } c = {(UINT)f.w, (UINT)f.h, f.pixel == Pixel::nv12 ? 0u : f.pixel == Pixel::p010 ? 1u : f.pixel == Pixel::yuy2 ? 2u : f.pixel == Pixel::uyvy ? 4u : f.pixel == Pixel::bgra ? 5u : 3u, (UINT)range_used, f.h < 720 ? 1u : 0u, f.bottom_up ? 1u : 0u, (UINT)pq_input, 0, (float)tune.noise / 100.f, (float)tune.edges / 100.f, {0, 0}};
    clean_used = tune.noise * 1000 + tune.edges;
    ctx->UpdateSubresource(cb_convert, 0, nullptr, &c, 0, 0);
}
static bool make_maps(const VideoFormat &f, bool hud);
static UINT hud_step = 1;
static bool make_input(const VideoFormat &f)
{
    free_input();
    bool ok = false;
    size_t line = (size_t)f.w * (f.pixel == Pixel::p010 ? 2 : 1), y_size = line * (size_t)f.h, row3 = (size_t)((f.w * 3 + 3) & ~3);
    int n = f.h > 1200 ? 16 : 8, m = n;
    band_steps = n;
    switch (f.pixel)
    {
    case Pixel::nv12: ok = make_plane(f.w, f.h, DXGI_FORMAT_R8_UNORM, 0, line, line, n, &planeY, &srvY) && make_plane(f.w / 2, f.h / 2, DXGI_FORMAT_R8G8_UNORM, y_size, line, line, m, &planeUV, &srvUV); break;
    case Pixel::p010: ok = make_plane(f.w, f.h, DXGI_FORMAT_R16_UNORM, 0, line, line, n, &planeY, &srvY) && make_plane(f.w / 2, f.h / 2, DXGI_FORMAT_R16G16_UNORM, y_size, line, line, m, &planeUV, &srvUV); break;
    case Pixel::yuy2: ok = make_plane(f.w / 2, f.h, DXGI_FORMAT_R8G8B8A8_UNORM, 0, (size_t)f.w * 2, (size_t)f.w * 2, n, &packed, &srvPacked); break;
    case Pixel::uyvy: ok = make_plane(f.w / 2, f.h, DXGI_FORMAT_R8G8B8A8_UNORM, 0, (size_t)f.w * 2, (size_t)f.w * 2, n, &packed, &srvPacked); break;
    case Pixel::bgra: ok = make_plane(f.w, f.h, DXGI_FORMAT_B8G8R8A8_UNORM, 0, (size_t)f.w * 4, (size_t)f.w * 4, n, &packed, &srvPacked); break;
    case Pixel::bgr24: ok = make_plane(f.w * 3, f.h, DXGI_FORMAT_R8_UNORM, 0, row3, (size_t)f.w * 3, n, &planeY, &srvY); break;
    default: break;
    }
    convert_constants(f);
    ok = ok && (light ? !nr_wanted() || make_maps(f, true) : make_maps(f, true) && make_maps(f, false));
    if (!ok) logf("video: input textures failed %s %dx%d", pixel_name(f.pixel), f.w, f.h);
    return ok;
}
// 12-31: what the protections remember, 110 MB at 4K. hud: where the HUD is (generation and DLSS 5); the rest is for made pictures only.
static bool make_maps(const VideoFormat &f, bool hud)
{
    bool ok = true;
    if (hud)
    {
    if (u_ref) return true;
    hud_step = light && f.h >= 2000 ? 2 : 1; // only DLSS 5 reads it then, and that looks at every 7th pixel: a quarter of the memory and the work
    D3D11_TEXTURE2D_DESC d{};
    d.Width = (UINT)f.w / hud_step;
    d.Height = (UINT)f.h / hud_step;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R32_UINT;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    ok = ok && SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &hud_ref)) && SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &hud_count)); // read and written: only R32 can do both everywhere
    d.Format = DXGI_FORMAT_R8_UINT;
    ok = ok && SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &hud_map));
    ok = ok && SUCCEEDED(dev->CreateUnorderedAccessView(hud_ref, nullptr, &u_ref)) && SUCCEEDED(dev->CreateUnorderedAccessView(hud_count, nullptr, &u_count)) &&
         SUCCEEDED(dev->CreateUnorderedAccessView(hud_map, nullptr, &u_map)) && SUCCEEDED(dev->CreateShaderResourceView(hud_count, nullptr, &s_count)) &&
         SUCCEEDED(dev->CreateShaderResourceView(hud_map, nullptr, &s_map));
    static const UINT edge = [] { wchar_t e[8]; if (!GetEnvironmentVariableW(L"PKAPP_HUD_EDGE", e, 8)) return 24u; const int v = _wtoi(e); return v == 0 ? 0u : (UINT)(v > 1 && v < 256 ? v : 24); }(); // see below
    UINT h[4] = {(UINT)f.w / hud_step, (UINT)f.h / hud_step, 8 | hud_step << 8, 30u | edge << 8};
    ctx->UpdateSubresource(cb_hud, 0, nullptr, h, 0, 0);
    hud_sources = 0;
    return ok;
    }
    if (t_luma[0].u) return true;
    UINT step = f.h >= 2000 ? 2 : 1, dw = (UINT)f.w / step, dh = (UINT)f.h / step, cw = dw / 4, ch = dh / 4;
    for (auto &x : t_luma) ok = ok && make_map(x, (int)dw, (int)dh, DXGI_FORMAT_R8_UNORM);
    { // 12-11: always made (about 16 MB at 4K) so the switch works at once; not needed for the rest
        ov_w = (int)dw;
        ov_h = (int)dh;
        bool fine = true;
        for (auto &x : o_luma) fine = fine && make_map(x, ov_w, ov_h, DXGI_FORMAT_R8_UNORM);
        fine = fine && make_map(o_ema, ov_w, ov_h, DXGI_FORMAT_R32_FLOAT) && make_map(o_ev, ov_w, ov_h, DXGI_FORMAT_R32_UINT) && make_map(o_h, ov_w, ov_h, DXGI_FORMAT_R8_UNORM) && make_map(o_w, ov_w, ov_h, DXGI_FORMAT_R8_UNORM);
        if (!fine) logf("overlay: maps not made");
        fine = true;
        for (auto &x : det) fine = fine && make_map(x, (W + 15) / 16, (H + 15) / 16, DXGI_FORMAT_R16_FLOAT);
        fine = fine && make_map(det_made, (W + 15) / 16, (H + 15) / 16, DXGI_FORMAT_R16_FLOAT) && make_map(det_gain, (W + 15) / 16, (H + 15) / 16, DXGI_FORMAT_R16_FLOAT);
        if (!fine) { logf("detail: maps not made"); release(det_gain.u); }
        for (auto &x : det_id) x = 0;
    }
    for (auto &x : t_bits) ok = ok && make_map(x, (int)dw, (int)dh, DXGI_FORMAT_R8_UINT);
    ok = ok && make_map(t_cell, (int)cw, (int)ch, DXGI_FORMAT_R8G8B8A8_UINT) && make_map(t_mem, (int)cw, (int)ch, DXGI_FORMAT_R32_UINT) && make_map(t_act, (int)cw, (int)ch, DXGI_FORMAT_R8_UINT) && make_map(t_block, (int)cw, (int)ch, DXGI_FORMAT_R8_UNORM);
    UINT tx[8] = {dw, dh, cw, ch, step, 0, 0, 0};
    ctx->UpdateSubresource(cb_text, 0, nullptr, tx, 0, 0);
    text_dw = (int)dw;
    text_dh = (int)dh;
    // 12-11 (user: "HUD 보호 키면 전봇대 같은 긴 막대기는 중간 부분이 깨져"; test PKAPP_HUD_EDGE=1, or =N for the contrast): a flat
    // area that keeps its colour (sky) counted as HUD, so where a pole crossed it between two originals the made picture got the
    // sky of the original over the pole. Only pixels on an edge (3x3 brightness range >= 24 of 255) start HUD. 12-11 (user, after
    // recordings: broken poles 19% -> none): the default; PKAPP_HUD_EDGE=0 gives the old rule, =N another contrast.
    return ok;
}

// ---- input: one picture from the capture card ----
static size_t frame_bytes(const VideoFormat &f)
{
    size_t n = (size_t)f.w * f.h;
    return f.pixel == Pixel::nv12 ? n * 3 / 2 : f.pixel == Pixel::p010 ? n * 3 : f.pixel == Pixel::yuy2 || f.pixel == Pixel::uyvy ? n * 2 : f.pixel == Pixel::bgra ? n * 4 : (size_t)((f.w * 3 + 3) & ~3) * f.h;
}
// Every eighth line of the picture (luma for NV12): enough to tell a repeated picture and a scene cut.
static void take_samples(const uint8_t *data, const VideoFormat &f)
{
    size_t line = f.pixel == Pixel::nv12 ? f.w : f.pixel == Pixel::bgr24 ? (size_t)((f.w * 3 + 3) & ~3) : f.pixel == Pixel::bgra ? (size_t)f.w * 4 : (size_t)f.w * 2;
    int n = f.h / 8;
    sample_now.resize(line * n);
    for (int i = 0; i < n; i++) memcpy(&sample_now[line * i], data + line * (i * 8 + 3), line);
}
// 12-05 (user, overlay over a browser: typing Korean, each syllable appeared only with the next key): a window or a monitor sends a
// picture only when something changed, but the samples are one point in each 8x8 block, and a thin change (the letter being
// composed, a caret) fell between them: the picture was left out as "the same", and shown only with the next bigger change. For
// these inputs every pixel counts: sums of 16x16 blocks (sig_now), exact, since the picture is digital. The capture card keeps the
// point samples (its noise).
static std::vector<uint32_t> sig_now, sig_last; // the bits (a float sum from the card, a hash from memory)
// 12-05: the same for a monitor taken into memory (turned, or on another card): a hash of every 16x16 block of the BGRA picture
static void cpu_signature(const uint8_t *data, const VideoFormat &f)
{
    sig_now.clear();
    if (f.pixel != Pixel::bgra || f.w < 16 || f.h < 16) return;
    const int bw = (f.w + 15) / 16, bh = (f.h + 15) / 16;
    sig_now.assign((size_t)bw * bh, 0);
    for (int y = 0; y < f.h; y++)
    {
        const uint32_t *row = (const uint32_t *)(data + (size_t)f.w * 4 * y);
        uint32_t *out = &sig_now[(size_t)(y / 16) * bw];
        for (int x = 0; x < f.w; x++) out[x >> 4] = (out[x >> 4] ^ row[x]) * 16777619u;
    }
}
// The same picture again, also when the console put a notice over the game: then it draws every picture anew, with a little noise.
static bool same_picture()
{
    if (!sig_now.empty() && sig_now.size() == sig_last.size() && sig_now != sig_last) return false;
    const std::vector<uint8_t> &a = sample_now, &b = sample_last;
    if (a.size() != b.size()) return false;
    if (a == b) return true;
    size_t n = a.size(), sum = 0;
    bool wide = fmt.pixel == Pixel::p010; // upper bytes only
    for (size_t at = 0; at < n; at += 4096)
    {
        size_t end = std::min(n, at + 4096);
        unsigned apart = 0, part = 0;
        for (size_t i = at; i < end; i++)
        {
            unsigned d = (unsigned)(a[i] > b[i] ? a[i] - b[i] : b[i] - a[i]);
            if (wide && !(i & 1)) d = 0;
            apart += d > 2;
            part += d;
        }
        if (apart) return false;
        sum += part;
    }
    return sum * 20 <= n; // on average at most 1/20 of a level
}
static double sample_difference(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
{
    if (a.size() != b.size() || a.empty()) return 255;
    unsigned long long sum = 0, n = 0;
    for (size_t i = fmt.pixel == Pixel::p010 ? 1 : 0; i < a.size(); i += 32, n++) sum += (unsigned)abs((int)a[i] - (int)b[i]);
    return (double)sum / (double)n;
}
// 12-24 (demo video: four fast turns counted as cuts, 0.78-0.96 as a whole): near and far things and the sides of a turn go at their own
// speeds. The same in 6 x 4 parts, each with its own shift: those turns 0.43-0.49, five real cuts 0.64-0.79, 120 pairs of other scenes 0.59 at least
static double parts_ratio(const std::vector<float> &a, const std::vector<float> &b, int gw, int gh)
{
    if (gw < 24 || gh < 16) return 1;
    double fit = 0, still = 0;
    for (int py = 0; py < 4; py++)
        for (int px = 0; px < 6; px++)
        {
            const int y0 = gh * py / 4, y1 = gh * (py + 1) / 4, x0 = gw * px / 6, x1 = gw * (px + 1) / 6, area = (y1 - y0) * (x1 - x0);
            float best = 1e9f, zero = 0;
            for (int dy = -5; dy <= 5; dy++)
                for (int dx = -gw / 10; dx <= gw / 10; dx++)
                {
                    const int ya = std::max(y0, -dy), yb = std::min(y1, gh - dy), xa = std::max(x0, -dx), xb = std::min(x1, gw - dx);
                    if (ya >= yb || xa >= xb || (yb - ya) * (xb - xa) * 2 < area) continue;
                    float s = 0;
                    for (int y = ya; y < yb; y++)
                    {
                        const float *p = &a[(size_t)y * gw], *q = &b[(size_t)(y + dy) * gw + dx];
                        for (int x = xa; x < xb; x++) s += fabsf(p[x] - q[x]);
                    }
                    s /= (float)((yb - ya) * (xb - xa));
                    if (!dx && !dy) zero = s;
                    best = std::min(best, s);
                }
            fit += best * area;
            still += zero * area;
        }
    return still > 0.5 * gw * gh ? fit / still : 1;
}
// 12-08 (sample video: the camera standing, then turning fast at once): the first turning pair changed more than 2.2x the usual
// and counted as a cut, so no picture was made there (the real one between: 0.23 off, where a made one is 0.13-0.17). A turn moves
// the whole picture: the samples, in blocks of 32 x 32 pixels, shifted by up to an eighth of the width and 3 blocks up or down,
// then fit much better than unshifted (0.59-0.68 in that turn); two different scenes 0.84 at best (60 pairs of the sample), so under
// 0.75 a jump is a turn. Returns best shifted / unshifted difference (1: no help).
static double pan_ratio(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b, double *parts)
{
    // two kinds of samples: every eighth line of the picture (capture card, memory), or the picture made 8x smaller on the card (BGRA)
    const bool small = W >= 256 && H >= 128 && a.size() == (size_t)(W / 8) * (H / 8) * 4;
    const int rows = small ? H / 8 : fmt.h / 8, sw = small ? W / 8 : fmt.w;
    if (a.size() != b.size() || a.empty() || rows < 16 || sw < 32) return 1;
    const size_t line = a.size() / (size_t)rows;
    const int bpp = (int)(line / (size_t)sw);
    if (bpp < 1) return 1;
    const int off = small || fmt.pixel == Pixel::bgra || fmt.pixel == Pixel::bgr24 || fmt.pixel == Pixel::uyvy || fmt.pixel == Pixel::p010 ? 1 : 0;
    const int cw = small ? 4 : 32, step = small ? 1 : 4, per = 4 * (cw / step); // a block: 32 pixels of the picture, 4 sample lines
    const int gw = sw / cw, gh = rows / 4;
    std::vector<float> ga((size_t)gw * gh), gb((size_t)gw * gh);
    for (int gy = 0; gy < gh; gy++)
        for (int gx = 0; gx < gw; gx++)
        {
            unsigned sa = 0, sb = 0;
            for (int r = 0; r < 4; r++)
            {
                size_t base = line * (size_t)(gy * 4 + r) + (size_t)gx * cw * bpp + off;
                for (int x = 0; x < cw; x += step) { sa += a[base + (size_t)x * bpp]; sb += b[base + (size_t)x * bpp]; }
            }
            ga[(size_t)gy * gw + gx] = (float)sa / per;
            gb[(size_t)gy * gw + gx] = (float)sb / per;
        }
    *parts = parts_ratio(ga, gb, gw, gh);
    const int rx = gw / 8, ry = 3;
    double zero = 0, best = 1e9;
    for (int dy = -ry; dy <= ry; dy++)
        for (int dx = -rx; dx <= rx; dx++)
        {
            double s = 0;
            int n = 0;
            for (int y = std::max(0, -dy); y < std::min(gh, gh - dy); y++)
                for (int x = std::max(0, -dx); x < std::min(gw, gw - dx); x++) { s += fabsf(ga[(size_t)y * gw + x] - gb[(size_t)(y + dy) * gw + x + dx]); n++; }
            if (n < gw * gh / 2) continue;
            s /= n;
            if (!dx && !dy) zero = s;
            best = std::min(best, s);
        }
    return zero > 0.5 ? best / zero : 1;
}
// 12-27 (user recording, a club): lights that go on or off at once change the picture as much as a cut does, so 302 times in 23 minutes no
// picture was made there and the game stood for 42-55 ms. The outlines stay where they are: both pictures 240 x 135, each point over its
// own surroundings, the edges of that, compared in 8 x 4 parts (without the top and bottom eighth or more: black bars, map, subtitles).
// The middle one of the 32: 63 real cuts 0.17 at most, 310 of 374 light changes over 0.25. 0.3 ms, only when a cut was found.
static double outline_match(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
{
    const bool small = W >= 256 && H >= 128 && a.size() == (size_t)(W / 8) * (H / 8) * 4;
    const int rows = small ? H / 8 : fmt.h / 8, sw = small ? W / 8 : fmt.w;
    const int gw = 240, gh = std::min(135, rows);
    if (a.size() != b.size() || a.empty() || rows < 80 || sw < gw) return 0;
    const size_t line = a.size() / (size_t)rows;
    const int bpp = (int)(line / (size_t)sw);
    if (bpp < 1) return 0;
    const int off = small || fmt.pixel == Pixel::bgra || fmt.pixel == Pixel::bgr24 || fmt.pixel == Pixel::uyvy || fmt.pixel == Pixel::p010 ? 1 : 0;
    const int y0 = gh / 8, y1 = gh * 4 / 5, h = y1 - y0;
    static std::vector<float> g, t, u, e[2];
    const size_t n = (size_t)gw * h;
    g.resize(n); t.resize(n); u.resize(n);
    // two box means one after the other: close to a round (Gaussian) one
    auto blur = [&](std::vector<float> &v, int r) {
        for (int pass = 0; pass < 2; pass++)
        {
            for (int y = 0; y < h; y++)
            {
                const float *p = &v[(size_t)y * gw];
                float *q = &t[(size_t)y * gw], s = 0;
                for (int x = -r; x <= r; x++) s += p[std::min(std::max(x, 0), gw - 1)];
                for (int x = 0; x < gw; x++) { q[x] = s / (2 * r + 1); s += p[std::min(x + r + 1, gw - 1)] - p[std::max(x - r, 0)]; }
            }
            for (int x = 0; x < gw; x++) u[x] = 0;
            for (int y = -r; y <= r; y++) { const float *p = &t[(size_t)std::min(std::max(y, 0), h - 1) * gw]; for (int x = 0; x < gw; x++) u[x] += p[x]; }
            for (int y = 0; y < h; y++)
            {
                const float *in = &t[(size_t)std::min(y + r + 1, h - 1) * gw], *out = &t[(size_t)std::max(y - r, 0) * gw];
                float *q = &v[(size_t)y * gw];
                for (int x = 0; x < gw; x++) { q[x] = u[x] / (2 * r + 1); u[x] += in[x] - out[x]; }
            }
        }
    };
    for (int k = 0; k < 2; k++)
    {
        const std::vector<uint8_t> &d = k ? b : a;
        for (int y = 0; y < h; y++)
        {
            const int r0 = (y + y0) * rows / gh, r1 = std::max(r0 + 1, (y + y0 + 1) * rows / gh);
            for (int x = 0; x < gw; x++)
            {
                const int x0 = x * sw / gw, x1 = std::max(x0 + 1, (x + 1) * sw / gw), step = std::max(1, (x1 - x0) / 4);
                unsigned s = 0, m = 0;
                for (int r = r0; r < r1; r++) for (int i = x0; i < x1; i += step, m++) s += d[line * (size_t)r + (size_t)i * bpp + off];
                g[(size_t)y * gw + x] = (float)s / m;
            }
        }
        e[k] = g;
        blur(e[k], 3);
        for (size_t i = 0; i < n; i++) g[i] = (g[i] + 6) / (e[k][i] + 6);
        for (int y = 0; y < h; y++)
        {
            const float *p = &g[(size_t)std::max(y - 1, 0) * gw], *q = &g[(size_t)y * gw], *r = &g[(size_t)std::min(y + 1, h - 1) * gw];
            for (int x = 0; x < gw; x++)
            {
                const int l = std::max(x - 1, 0), m = std::min(x + 1, gw - 1);
                const float dx = p[m] + 2 * q[m] + r[m] - p[l] - 2 * q[l] - r[l], dy = r[l] + 2 * r[x] + r[m] - p[l] - 2 * p[x] - p[m];
                e[k][(size_t)y * gw + x] = sqrtf(dx * dx + dy * dy);
            }
        }
        blur(e[k], 1);
    }
    float part[32];
    for (int k = 0; k < 32; k++)
    {
        const int ya = h * (k / 8) / 4, yb = h * (k / 8 + 1) / 4, xa = gw * (k % 8) / 8, xb = gw * (k % 8 + 1) / 8;
        double sa = 0, sb = 0, aa = 0, bb = 0, ab = 0, m = (yb - ya) * (xb - xa);
        for (int y = ya; y < yb; y++) for (int x = xa; x < xb; x++) { const double p = e[0][(size_t)y * gw + x], q = e[1][(size_t)y * gw + x]; sa += p; sb += q; aa += p * p; bb += q * q; ab += p * q; }
        const double va = aa / m - sa * sa / m / m, vb = bb / m - sb * sb / m / m;
        part[k] = va < 1e-6 || vb < 1e-6 ? 0.f : (float)((ab / m - sa * sb / m / m) / sqrt(va * vb)); // an even part (black, fog) tells nothing: 0
    }
    std::sort(part, part + 32);
    return (part[15] + part[16]) * 0.5;
}
// 1.0.4 (12-03): the second largest of 8 x 8 parts. A person running over a still background changes little of the whole
// picture (sample_difference stays low) but much of one part; DLSS FG lays such a person over itself twice (user report)
static double local_difference(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
{
    int rows = H / 8;
    if (a.size() != b.size() || a.empty() || rows < 8) return 255;
    size_t line = a.size() / (size_t)rows;
    if (line < 32) return 255;
    double sum[64] = {}, n[64] = {};
    for (int r = 0; r < rows; r++)
    {
        int by = r * 8 / rows;
        const uint8_t *pa = &a[line * (size_t)r], *pb = &b[line * (size_t)r];
        for (size_t x = fmt.pixel == Pixel::p010 ? 1 : 0; x < line; x += 4)
        {
            int k = by * 8 + (int)(x * 8 / line);
            sum[k] += abs((int)pa[x] - (int)pb[x]);
            n[k]++;
        }
    }
    double top = 0, second = 0;
    for (int k = 0; k < 64; k++)
    {
        double v = n[k] ? sum[k] / n[k] : 0;
        if (v > top) { second = top; top = v; }
        else if (v > second) second = v;
    }
    return second;
}
static void wait_worker(unsigned ms = 3000) { ULONGLONG t = GetTickCount64(); while (busy && GetTickCount64() - t < ms) SwitchToThread(); }

// 12-31 (user: a PC game over the overlay went from 124 to 34-90 fps with everything off): the card's memory was the reason. The game and
// the desktop fill a 16 GB card; the engine and the pictures for generation took 3.9 GB more, and parts of the game were moved over PCIe at
// every frame. While nothing is generated and the picture comes from a game on this card, they are not there (light): they are made when
// generation is switched on. PKAPP_LIGHT=0 (tests): always there, as before.
static bool light_wanted()
{
    static const bool off = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_LIGHT", e, 4) && e[0] == L'0'; }();
    static const bool force = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_LIGHT", e, 4) && e[0] == L'1'; }(); // tests: any input
    return !off && (from_card || force) && !tune.on && !bench_running;
}
static void free_maps(bool hud) // inside gl
{
    for (Map *x : {&t_luma[0], &t_luma[1], &t_bits[0], &t_bits[1], &t_cell, &t_mem, &t_act, &t_block, &o_luma[0], &o_luma[1], &o_ema, &o_ev, &o_h, &o_w, &det[0], &det[1], &det[2], &det_made, &det_gain}) { release(x->s); release(x->u); release(x->t); }
    ov_pairs = ov_count = 0;
    text_pairs = 0;
    if (!hud) return;
    release(u_ref); release(u_count); release(u_map); release(s_count); release(s_map); release(hud_ref); release(hud_count); release(hud_map);
    hud_sources = 0;
}
static bool nro_full; // every original has a DLSS 5 picture of its own; else one for all (light, DLSS 5 before generation: it is copied back at once)
static bool nro_want() { return !light || tune.nr_order != 1 || rec_on(); }
static bool make_nro()
{
    nro_full = nro_want();
    if (!nro_full && !make_maps(fmt, true)) return false;
    if (nro_full) return make_textures(NRO0, light ? NRM0 : TEXTURES);
    if (!make_textures(NRO0, NRO0 + 1)) return false;
    AcquireSRWLockExclusive(&tex_lock.l);
    for (int i = NRO0 + 1; i < NRM0; i++) { tex[i] = tex[NRO0]; rtv[i] = rtv[NRO0]; srvTex[i] = srvTex[NRO0]; tex[i]->AddRef(); rtv[i]->AddRef(); srvTex[i]->AddRef(); }
    ReleaseSRWLockExclusive(&tex_lock.l);
    return true;
}
static bool make_base() { return light ? make_textures(0, OUT0) : make_textures(0, MULTI0); }
static bool remake_input; // the input picture is not the one this way of working needs
static bool change_format(const VideoFormat &f)
{
    logf("video: picture %s %dx%d %.2f", pixel_name(f.pixel), f.w, f.h, f.fps);
    wait_worker();
    AcquireSRWLockExclusive(&engine_lock.l); // no engine call while its textures go away
    engine.close();
    alt.close(); alt_ok = false;
    engine_model = -1;
    num.engine_state = 0;
    ReleaseSRWLockExclusive(&engine_lock.l);
    AcquireSRWLockExclusive(&item_lock.l);
    item_count = 0;
    ReleaseSRWLockExclusive(&item_lock.l);
    hl_used = false;
    AcquireSRWLockExclusive(&gl.l);
    free_textures(0, TEXTURES);
    have_multi = have_nr = false;
    W = f.w;
    H = f.h;
    light = light_wanted();
    bool ok = make_input(f) && make_base();
    if (!ok) { logf("video: no memory for this picture"); free_textures(0, TEXTURES); }
    ReleaseSRWLockExclusive(&gl.l);
    fmt = f;
    cur = prev = -1;
    sample_last.clear();
    sig_last.clear();
    last_source = 0;
    src_ms = f.fps > 10 ? 1000.0 / f.fps : 1000.0 / 60;
    num.w = W;
    num.h = H;
    SetEvent(setup_wake);
    return ok;
}
// Text protection for the pair (older, newer); on the frame device, inside gl.
static void ov_pass(int older, int newer)
{
    if (!o_w.u || !cs_ov_luma || !cs_ov_map || !cs_ov_dh || !cs_ov_dv || !cb_ov) return;
    static const int keep_mid = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_OVCENTER", v, 8) && v[0] == L'1' ? 0 : 1; }();
    int now = ov_turn ^ 1;
    ov_turn = now;
    // 12-11 (user: "HUD로 인식되는 부분 주변이 프레임 생성 안 도는 느낌, 주변이랑 프레임 속도 다름"): the evidence widened to the whole
    // panel (R = width/160) made the panel the mean of two originals, so it moved at the game's rate beside the made picture. Now
    // only the lines that stay (and one pixel around them) take the originals; the panel's face stays made. PKAPP_OVERLAY_WIDE=1: the old.
    static const bool wide = [] { wchar_t v[4]; return GetEnvironmentVariableW(L"PKAPP_OVERLAY_WIDE", v, 4) && v[0] == L'1'; }();
    struct { UINT w, h, cnt, r; float fw, fh; UINT mid, pad; } c = {(UINT)ov_w, (UINT)ov_h, ov_count, wide ? (UINT)std::max(4, ov_w / 160) : 1u, (float)W, (float)H, (UINT)keep_mid, ov_forget() ? 1u : 0u};
    ctx->UpdateSubresource(cb_ov, 0, nullptr, &c, 0, 0);
    ctx->CSSetConstantBuffers(0, 1, &cb_ov);
    ctx->CSSetSamplers(0, 1, &linear);
    ID3D11ShaderResourceView *none[4] = {};
    ID3D11UnorderedAccessView *nou[5] = {};
    auto run = [&](ID3D11ComputeShader *s, std::initializer_list<ID3D11ShaderResourceView *> in, std::initializer_list<ID3D11UnorderedAccessView *> out) {
        ctx->CSSetShader(s, nullptr, 0);
        ctx->CSSetShaderResources(0, (UINT)in.size(), in.begin());
        ctx->CSSetUnorderedAccessViews(0, (UINT)out.size(), out.begin(), nullptr);
        ctx->Dispatch((UINT)(ov_w + 7) / 8, (UINT)(ov_h + 7) / 8, 1);
        ctx->CSSetUnorderedAccessViews(0, 5, nou, nullptr);
        ctx->CSSetShaderResources(0, 4, none);
    };
    run(cs_ov_luma, {original_view(newer)}, {o_luma[now].u, o_ema.u});
    ov_count++;
    if (older < 0) { ov_pairs = 0; return; }
    run(cs_ov_map, {nullptr, o_luma[now ^ 1].s, o_luma[now].s}, {nullptr, o_ema.u, o_ev.u});
    run(cs_ov_dh, {}, {nullptr, nullptr, o_ev.u, o_h.u});
    run(cs_ov_dv, {nullptr, nullptr, nullptr, o_h.s}, {nullptr, nullptr, nullptr, nullptr, o_w.u});
    ov_pairs++;
}
static void text_pass(int older, int newer)
{
    ID3D11ShaderResourceView *none[8] = {};
    ID3D11UnorderedAccessView *nou[5] = {};
    ID3D11Buffer *cb[2] = {cb_hud, cb_text};
    int now = text_turn ^ 1, cw = text_dw / 4, ch = text_dh / 4;
    text_turn = now;
    ctx->CSSetConstantBuffers(0, 2, cb);
    ctx->CSSetSamplers(0, 1, &linear);
    auto run = [&](ID3D11ComputeShader *s, int first, std::initializer_list<ID3D11ShaderResourceView *> in, int slot, std::initializer_list<ID3D11UnorderedAccessView *> out, int w, int h) {
        ctx->CSSetShader(s, nullptr, 0);
        ctx->CSSetShaderResources((UINT)first, (UINT)in.size(), in.begin());
        ctx->CSSetUnorderedAccessViews((UINT)slot, (UINT)out.size(), out.begin(), nullptr);
        ctx->Dispatch((UINT)(w + 7) / 8, (UINT)(h + 7) / 8, 1);
        ctx->CSSetUnorderedAccessViews((UINT)slot, (UINT)out.size(), nou, nullptr);
        ctx->CSSetShaderResources(0, 8, none);
    };
    run(cs_luma, 3, {original_view(newer)}, 3, {t_luma[now].u}, text_dw, text_dh);
    if (older < 0) { text_pairs = 0; return; }
    run(cs_bits, 0, {t_luma[now ^ 1].s, t_luma[now].s, original_view(older), original_view(newer), t_bits[now ^ 1].s}, 4, {t_bits[now].u}, text_dw, text_dh);
    run(cs_cell, 5, {t_bits[now].s}, 5, {t_cell.u}, cw, ch);
    run(cs_act, 6, {t_cell.s}, 6, {t_mem.u, t_act.u}, cw, ch);
    run(cs_block, 7, {t_act.s}, 0, {t_block.u}, cw, ch);
    text_pairs++;
}
// ---- streaming ----
// A capture card writes a picture into the driver's buffer line by line while it comes in over HDMI (16 ms at 60 Hz), and hands it
// over when the last line is there. The pieces that are complete go to the graphics card right away, so only the last one is left
// when the picture is handed over. A piece is complete when the mark at its end (written while the buffer was ours) is gone; what
// was read early is checked against the finished picture, and read again if it differs. Drivers that fill a buffer at once, or
// not in order, simply get the ordinary way.
static uint64_t *mark_at(uint8_t *p, int i)
{
    Band &b = bands[i];
    return (uint64_t *)(p + b.offset + b.pitch * (size_t)(b.rows - 1) + b.bytes - 8);
}
static void stream_disarm(int i)
{
    if (!known[i].armed) return;
    known[i].armed = false;
    for (int k = 0; k < band_count; k++)
    {
        uint64_t *m = mark_at(known[i].p, k);
        if (*m == mark) *m = known[i].saved[k]; // never overwritten: put back what was there
    }
}
static uint64_t piece_hash(const uint8_t *p, int i)
{
    Band &b = bands[i];
    uint64_t h = 1469598103934665603ull;
    for (int y = b.rows - 1; y >= 0; y -= 16)
    {
        const uint64_t *r = (const uint64_t *)(p + b.offset + b.pitch * (size_t)y);
        size_t n = b.bytes / 8;
        for (size_t x = (size_t)(y >> 4 & 15); x < n; x += 16) h = (h ^ r[x]) * 1099511628211ull;
        h = (h ^ r[n - 1]) * 1099511628211ull;
    }
    return h;
}
static void stream_check() // the picture is finished: is what was read early still what is there?
{
    uint8_t *p = known[stream.buffer].p;
    for (int i = 0; i < band_count; i++)
        if (stream.done & (1u << i) && piece_hash(p, i) != stream.hash[i])
        {
            stream.done &= ~(1u << i);
            stream.seen &= ~(1u << i);
            stream.rows = 0;
            static int said;
            if (said++ < 5) logf("video: a piece changed after it was read");
        }
}
// Colour conversion of the rows [from, to) into a slot; on the frame device, inside gl.
static void convert_rows(int slot, int from, int to)
{
    if (to <= from) return;
    D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
    D3D11_RECT r = {0, from, W, to};
    ID3D11ShaderResourceView *in[3] = {srvY, srvUV, srvPacked}, *none[3] = {};
    ID3D11RenderTargetView *nort = nullptr;
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_full, nullptr, 0);
    ctx->PSSetShader(ps_convert, nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cb_convert);
    ctx->PSSetSamplers(0, 1, &linear);
    ctx->PSSetShaderResources(0, 3, in);
    ctx->RSSetState(scissor);
    ctx->RSSetScissorRects(1, &r);
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetRenderTargets(1, &rtv[slot], nullptr);
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(1, &nort, nullptr);
    ctx->RSSetState(nullptr);
    ctx->PSSetShaderResources(0, 3, none); // the planes are written again right after this
}
static void stream_upload(int i)
{
    Band &b = bands[i];
    D3D11_MAPPED_SUBRESOURCE m{};
    AcquireSRWLockExclusive(&gl.l);
    HRESULT hr = ctx->Map(b.stage[stream.set], 0, D3D11_MAP_WRITE, 0, &m);
    ReleaseSRWLockExclusive(&gl.l);
    if (FAILED(hr)) return;
    CopyPool::run_piece({(uint8_t *)m.pData, known[stream.buffer].p + b.offset, m.RowPitch, b.pitch, b.bytes, b.rows});
    AcquireSRWLockExclusive(&gl.l);
    ctx->Unmap(b.stage[stream.set], 0);
    ctx->CopySubresourceRegion(b.plane, 0, 0, (UINT)b.y, 0, b.stage[stream.set], 0, nullptr);
    ReleaseSRWLockExclusive(&gl.l);
    stream.done |= 1u << i;
}
static double share_ms();
static double vrr_slot(double want, int m); // 12-05, see below
// Enough of the picture is there: the engine starts. rows: how many lines are converted.
// 1.0.5: how many pictures per original the engine makes now (2: one made picture)
static int engine_mult()
{
    const ModelInfo *info = model_by_id(engine_model);
    int m = 2;
    fill_mult(m, info);
    if (m > 2 && (!engine_multi || !have_multi)) m = 2;
    return mult_cap(m, info->family);
}
static bool early_wanted()
{
    const ModelInfo *info = model_by_id(engine_model);
    int m = engine_mult();
    // 1.0.4 (12-01): also with DLSS 5. It used to switch the early start off, which cost 10 ms on a 3070 (made 1.5 -> 10.8 ms, on screen
    // 9.4 -> 22 ms). With DLSS 5 the made picture still waits for the last lines (as "Low"): the original's DLSS 5 change is applied before
    // the picture counts as complete (nr_apply before early_end), so the made picture gets it as before.
    // Not with DLSS 5 "before generation" (nr_order 1): it writes its result into the very texture the engine would already be reading.
    return tune.early && tune.on && !repair_on() && !(nr_wanted() && tune.nr_order == 1) && m >= 2 && fence && pred && num.engine_state == 2 && info->family != FAMILY_EXTRA && engine_w == W && engine_h == H && !num.too_slow;
}
static bool hard_pair(double d);
static void early_start(int slot, int rows, const uint8_t *data)
{
    bool early_hard = false;
    double early_diff = 0, early_local = 0;
    // 1.0.5: 3x / 4x as well: the first made picture is made while the rest comes in (engine_ms is one picture's time)
    const int m = engine_mult();
    double scan = 960.0 / (fmt.fps > 10 ? fmt.fps : 60), part = m > 2 ? std::min(((early_first() && first_ms > engine_ms ? first_ms : engine_ms) + 0.3) / scan, tune.early > 1 ? 0.34 : 0.2) : tune.early > 1 && !nr_wanted() ? std::min((engine_ms + share_ms() + 0.3) / scan, 0.34) : std::min((engine_ms + 0.3) / scan, 0.2);
    if (rows < H * (1 - part) - H / 40 || rows >= H || busy || ahead.state || cur < 0 || slot == cur || slot == prev || cut_next || pred_of != ids[cur]) return;
    // the picture before once more, a cut, or the camera jumping somewhere else
    if (sample_last.empty()) return;
    {
        size_t line = fmt.pixel == Pixel::nv12 ? (size_t)fmt.w : fmt.pixel == Pixel::bgr24 ? (size_t)((fmt.w * 3 + 3) & ~3) : fmt.pixel == Pixel::bgra ? (size_t)fmt.w * 4 : (size_t)fmt.w * 2;
        unsigned long long sum = 0, n = 0, apart = 0;
        double bs[64] = {}, bn[64] = {};
        const int srows = std::max(1, H / 8);
        for (int i = 0; i * 8 + 3 < rows; i += 2)
            for (size_t x = fmt.pixel == Pixel::p010 ? 1 : 0; x < line; x += 8, n++)
            {
                unsigned a = (unsigned)abs((int)data[line * (size_t)(i * 8 + 3) + x] - (int)sample_last[line * (size_t)i + x]);
                sum += a;
                apart += a > 2;
                int k = std::min(7, i * 8 / srows) * 8 + (int)(x * 8 / line);
                bs[k] += a; bn[k]++;
            }
        double top = 0, second = 0;
        for (int k = 0; k < 64; k++) { double v = bn[k] ? bs[k] / bn[k] : 0; if (v > top) { second = top; top = v; } else if (v > second) second = v; }
        early_local = second;
        double d = n ? (double)sum / (double)n : 0;
        if (apart < 6) return; // the picture before once more, as far as it is here
        if (tune.cut && (d > tune.cut || d > 2.0 * std::max(usual_change, 8.0))) return;
        early_hard = hard_pair(d);
        early_diff = d;
        if (early_hard && m > 2) return; // 1.0.5: a fast pan: the guessed lines would be wrong, and 3x / 4x would show them
    }
    D3D11_BOX rest = {0, (UINT)rows, 0, (UINT)W, (UINT)H, 1};
    AcquireSRWLockExclusive(&gl.l);
    ctx->CopySubresourceRegion(tex[slot], 0, 0, (UINT)rows, 0, pred, 0, &rest);
    UINT64 value = ++fence_next;
    ctx4->Signal(fence, value);
    ctx->Flush();
    ReleaseSRWLockExclusive(&gl.l);
    ahead.slot = slot;
    ResetEvent(ahead.full);
    InterlockedExchange(&ahead.state, EARLY_WAITING);
    job = {cur, slot, next_out, next_set, m, ids[cur], ++next_id, qpc() + ticks_of(scan * (H - rows) / H), true, false, false, 1.0, 1.0, true, value};
    job.hard = early_hard;
    job.diff = early_diff;
    job.local = early_local;
    next_out ^= 1;
    next_set ^= 1;
    InterlockedExchange64(&busy_since, qpc());
    InterlockedExchange(&busy, 1);
    SetEvent(job_wake);
}
static bool early_end(LONG how) // the picture is complete (or is not the one that was expected)
{
    if (InterlockedCompareExchange(&ahead.state, how, EARLY_WAITING) != EARLY_WAITING) return false;
    SetEvent(ahead.full);
    return true;
}
static void stream_step() // one look
{
    if (!tex[0] || !known_count) return;
    bool planar = planeUV != nullptr;
    // 12-16: a driver may take a buffer away without a word (a camera did: crash on reading it). Looked at first; then no early reading.
    for (int i = 0; i < known_count; i++)
    {
        MEMORY_BASIC_INFORMATION mi;
        // 12-17: asked about its end, not its start: Windows counts all pages from there on (8 buffers of 4K NV12: 137 us at every look, now 2)
        if (VirtualQuery(known[i].p + frame_bytes(fmt) - 1, &mi, sizeof mi) && mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && (uint8_t *)mi.AllocationBase <= known[i].p) continue;
        logf("video: driver buffer %d is gone, pictures are no longer read early", i + 1);
        known_count = 0;
        stream.buffer = -1;
        stream_lost = true;
        return;
    }
    if (stream.buffer < 0)
    {
        for (int i = 0; i < known_count; i++)
            if (known[i].armed && *(volatile uint64_t *)mark_at(known[i].p, 0) != mark) { stream.buffer = i; break; }
        if (stream.buffer < 0) return;
        stream.set = band_set;
        band_set = (band_set + 1) % 3;
        stream.done = stream.seen = 0;
        stream.rows = 0;
        stream.differs = false;
        int slot = 0;
        while (slot == cur || slot == prev) ++slot;
        stream.slot = busy && (job.a == slot || job.b == slot) ? -1 : slot;
    }
    uint8_t *p = known[stream.buffer].p;
    bool any = false, more = true;
    for (int k = 0; k < band_steps && more; k++)
    {
        int at[2] = {k, planar ? band_steps + k : -1};
        for (int i : at)
        {
            if (i < 0 || stream.seen & (1u << i)) continue;
            if (*(volatile uint64_t *)mark_at(p, i) == mark) { more = false; break; }
            std::atomic_thread_fence(std::memory_order_acquire);
            stream.seen |= 1u << i;
            stream.hash[i] = piece_hash(p, i);
            if (stream.hash[i] != stream.last[i]) stream.differs = true;
            any = true;
        }
    }
    if (!any || !stream.differs) return; // so far the picture before once more: nothing to do
    for (int k = 0; k < band_steps; k++)
        for (int i : {k, planar ? band_steps + k : k})
            if (stream.seen & (1u << i) && !(stream.done & (1u << i))) stream_upload(i);
    int rows = 0;
    for (int k = 0; k < band_steps && stream.done & (1u << k) && (!planar || stream.done & (1u << (band_steps + k))); k++) rows = bands[k].y + bands[k].rows;
    if (planar && rows < H) rows = std::max(0, rows - 4) & ~1; // the chroma row below is needed too
    AcquireSRWLockExclusive(&gl.l);
    if (stream.slot >= 0 && !fmt.bottom_up && rows > stream.rows) { convert_rows(stream.slot, stream.rows, rows); stream.rows = rows; }
    if (rows >= H && !stream.full_at) stream.full_at = qpc(); // 12-17 test: the whole picture is in the driver's buffer
    ctx->Flush();
    ReleaseSRWLockExclusive(&gl.l);
    if (stream.slot >= 0 && stream.rows && early_wanted()) early_start(stream.slot, stream.rows, p);
}
static DWORD WINAPI stream_main(void *)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS);
    while (!stop_all)
    {
        bool waiting;
        {
            Hold hold(pic_lock);
            stream_step();
            waiting = known_count > 0;
        }
        LARGE_INTEGER due;
        double left = (fmt.fps > 10 ? 1000.0 / fmt.fps : 16.7) - ms_of(qpc() - num.last_arrival); // until the picture is complete
        due.QuadPart = left > (tune.early ? 8 : 4) ? -20000 : -4000; // asleep, not spinning: 2 ms, near the end 0.4 ms
        if (waiting && timer && ms_of(qpc() - num.last_arrival) < 200 && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 50);
        else WaitForSingleObject(stream_wake, 100);
    }
    if (timer) CloseHandle(timer);
    return 0;
}
void video_buffer(uint8_t *data, size_t size, const VideoFormat &f)
{
    if (stop_all) return;
    Hold hold(pic_lock);
    if (f.pixel != fmt.pixel || f.w != W || f.h != H || size < frame_bytes(f) || !tex[0] || no_stream || stream_lost) return;
    int i = 0;
    while (i < known_count && known[i].p != data) ++i;
    if (i == known_count)
    {
        MEMORY_BASIC_INFORMATION mi;
        if (i == 16 || !VirtualQuery(data, &mi, sizeof mi) || !(mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) || (uint8_t *)mi.BaseAddress + mi.RegionSize < data + frame_bytes(f)) return;
        known[known_count++] = {data, false, {}};
        logf("video: driver buffer %d", known_count);
    }
    if (!mark) mark = 0x5AC3A1D7914E6B2Full ^ ((uint64_t)qpc() << 17);
    if (stream.buffer == i) stream.buffer = -1;
    for (int k = 0; k < band_count; k++)
    {
        uint64_t *m = mark_at(data, k);
        known[i].saved[k] = *m;
        *m = mark;
    }
    std::atomic_thread_fence(std::memory_order_release);
    known[i].armed = true;
    SetEvent(stream_wake);
}
void video_buffers_gone()
{
    Hold hold(pic_lock);
    known_count = 0;
    stream.buffer = -1;
    stream_lost = false;
}
// ---- trial: DLSS 5 on the originals ----
static bool raw_used[INPUTS + 2];
static std::string nr_reason;
static volatile LONG nr_bad, nr_good; // it cannot be used as things are; pictures done since it was opened
static bool nr_fed; // the motion of this picture has been looked for
static bool nr_wanted() { return tune.nr != 0 && (!bench_running || bench_nr) && !nr_bad && !pq_input; } // 12-11: the benchmark measures DLSS 5 too
std::string video_nr_error()
{
    AcquireSRWLockShared(&reason_lock.l);
    std::string s = nr_reason;
    ReleaseSRWLockShared(&reason_lock.l);
    return s;
}
static int raw_of(int slot) { return slot < INPUTS ? slot : INPUTS + (slot - SPARE0); }
// The picture of an original that goes to the screen.
static int shown_of(int slot)
{
    if (slot >= INPUTS && (slot < SPARE0 || slot >= MULTI0)) return slot;
    return have_nr && raw_used[raw_of(slot)] ? NRO0 + raw_of(slot) : slot;
}
// The original behind a picture that is shown, as the game drew it (without DLSS 5); -1: it is not there any more.
static bool raw_changed[INPUTS + 2]; // DLSS 5 "before generation" wrote over it
static int plain_of(int shown)
{
    int k = shown >= NRO0 && shown < NRM0 ? shown - NRO0 : shown < INPUTS ? shown : shown >= SPARE0 && shown < MULTI0 ? raw_of(shown) : -1;
    if (k < 0 || k >= INPUTS + 2) return -1;
    return raw_changed[k] ? NRO0 + k : k < INPUTS ? k : SPARE0 + k - INPUTS;
}
static ID3D11ShaderResourceView *original_view(int slot) { return srvTex[slot]; }
// 12-29 (user): 1 to 10, half a layer each: 0.5, 1, 1.5 ... 5. At a half, the last layer is half mixed in.
struct NrStep { int layers; float power, blend; };
static NrStep nr_step_of()
{
    const int n = (int)std::min(10L, std::max(1L, (long)tune.nr_layers));
    static const bool looks = GetEnvironmentVariableW(L"PKAPP_NR_LOOKS", nullptr, 0) > 0; // tests: a look of the network for every layer, as it was
    if (!looks) return n == 1 ? NrStep{1, 0.5f, 1} : NrStep{1, 1, (float)n * 0.5f};
    return n == 1 ? NrStep{1, 0.5f, 1} : NrStep{(n + 1) / 2, 1, n & 1 ? 0.5f : 1.f};
}
// Skin, 0 to 100: how young. 0: all the structure the network gives people. More: less of it, and the skin is smoothed as well.
static float nr_skin_of() { return std::max(0.f, 1.f - (float)tune.nr_skin / 50.f * 0.7f); }
static void colour_tab(float *k) // the eight numbers of grade()
{
    const LONG v[6] = {tune.c_light, tune.c_contrast, tune.c_color, tune.c_warm, tune.c_tint, tune.c_shade};
    for (int i = 0; i < 6; i++) k[i] = (float)v[i] / 100.f;
    k[6] = v[0] || v[1] || v[2] || v[3] || v[4] || v[5] ? 1.f : 0.f;
    k[7] = tune.c_split ? 1.f : 0.f;
}
static NrLook nr_look() { return NrLook{(float)tune.nr_power / 100.f * nr_step_of().power, (float)tune.nr_detail / 100.f, (float)tune.nr_tone / 100.f, (float)tune.nr_keep / 100.f, nr_step_of().blend, nr_skin_of(), (float)tune.nr_skin / 100.f, (float)tune.nr_steady / 100.f, tune.nr_fast != 0, nr_every_now, false, (float)tune.nr_real, light != 0}; }
// 12-25: DLSS 5 against the picture without it: the left half of `to` is the plain one again, a white line between. Inside gl.
static void split_line(int to)
{
    ID3D11DeviceContext1 *c1 = nullptr;
    if (!rtv[to] || FAILED(ctx->QueryInterface(IID_PPV_ARGS(&c1)))) return;
    const LONG half = std::max(2L, (LONG)W / 1280);
    const float white[4] = {1, 1, 1, 1};
    D3D11_RECT r = {W / 2 - half, 0, W / 2 + half, H};
    c1->ClearView(rtv[to], white, &r, 1);
    c1->Release();
}
static void split_half(int to, int plain)
{
    static const bool test = GetEnvironmentVariableW(L"PKAPP_NR_SPLIT", nullptr, 0) && InterlockedExchange(&tune.nr_split, 1) == 0; // tests
    (void)test;
    if (!tune.nr_split) return;
    D3D11_BOX b = {0, 0, 0, (UINT)(W / 2), (UINT)H, 1};
    ctx->CopySubresourceRegion(tex[to], 0, 0, 0, 0, tex[plain], 0, &b);
    split_line(to);
}
// 12-27: the face filter over what DLSS 5 drew into picture i. Inside gl.
static void beauty_on(int i) { if (tune.nr_beauty > 0 && rtv[i]) beauty_draw(ctx, rtv[i], srvTex[i], W, H, (float)tune.nr_beauty / 100.f, tune.nr_men != 0); }
// A made picture between the originals a and b, with what the network changed in both: the model never sees that, so made pictures and
// originals differ no more than without it. Worker.
static bool nr_will(int a, int b) { return have_nr && raw_used[raw_of(a)] && (nr_owed == b || raw_used[raw_of(b)]); }
static void nr_settle_now() // inside gl
{
    const int s = nr_owed;
    if (s < 0) return;
    if (nr_settle(ctx4))
    {
        raw_used[raw_of(s)] = true;
        beauty_on(NRO0 + raw_of(s));
        if (s < INPUTS) split_half(NRO0 + raw_of(s), s);
        InterlockedIncrement(&nr_good);
        if (fence && s < INPUTS) ctx4->Signal(fence, fence_shown[s] = ++fence_next);
        ctx->Flush();
    }
    nr_owed = -1;
}
// 3x and 4x with time to spare between the pictures: the network looks at an original after the first made picture is on its way.
static double share_ms();
static bool nr_late_ok()
{
    static const int test = [] { wchar_t v[4]; return GetEnvironmentVariableW(L"PKAPP_NR_LATE", v, 4) ? _wtoi(v) : -1; }(); // tests: 0 never, 1 whatever the time
    static bool on;
    static ULONGLONG at;
    if (!test || !tune.on || tune.early || tune.nr_order || tune.nr_fast || nr_every_now > 1 || bench_running || repair_on() || !fence || num.engine_state != 2 || num.too_slow || (engine_family() != FAMILY_VFG && engine_family() != FAMILY_RIFE)) return false;
    if (test == 1) return true;
    const int m = tune.mult;
    static const bool two = [] { wchar_t v[4]; return !(GetEnvironmentVariableW(L"PKAPP_NR_LATE2", v, 4) && v[0] == L'0'); }(); // tests
    if (m < (two ? 2 : 3) || src_ms <= 0 || nr_ms() <= 0) return false;
    // by when the network and the pictures up to the first one that needs it have to be done, counted from the first picture
    const double need = nr_ms() + 1.5 + (m - 2) * (engine_ms + 1.0), have = m == 2 ? share_ms() : src_ms * (m - 2) / m; // 2x: the original itself comes next
    const bool fits = need < (on ? 1.05 : 0.95) * have;
    const ULONGLONG t = GetTickCount64();
    if (fits != on && t - at > (on ? 500u : 2000u)) { on = fits; at = t; logf("nr: %s the first made picture (%.1f of %.1f ms)", on ? "after" : "before", need, have); }
    else if (fits == on) at = t;
    return on;
}
// owe: a compose that was not waited for (compose(..., &owe)); waited for here in every case
static bool even_mode();
static int nr_finish(int t, int a, int b, float f, UINT64 owe = 0)
{
    if (!nr_will(a, b)) { if (owe) gpu_wait(owe); return t; }
    if (even_mode()) flip_gap(1.6); // 1.0.5: DLSS 5 of a made picture, like VFG, not right before a flip
    static int turn;
    turn = (turn + 1) % (TEXTURES - NRM0);
    AcquireSRWLockExclusive(&gl.l);
    NrLook look = nr_look();
    // 12-25: 60 -> 240 fps on the 5080: 212-229 pictures a second the simple way, 182-207 with the better one (the card was full)
    look.light = src_ms > 0 && src_ms / std::max(2, (int)mult_now) < 5.0;
    bool ok = have_nr && rtv[NRM0 + turn] && nr_between(ctx, srvTex[t], rtv[NRM0 + turn], raw_of(a), raw_of(b), f, tune.hud && hud_sources >= 31, look);
    if (ok) { beauty_on(NRM0 + turn); split_half(NRM0 + turn, t); }
    UINT64 mark = ok ? gpu_mark() : 0;
    ReleaseSRWLockExclusive(&gl.l);
    LONGLONG w0 = qpc();
    bool done = ok && gpu_wait(mark); // includes the compose before it (the same queue)
    if (!ok && owe) gpu_wait(owe);
    debug_wait(1, ms_of(qpc() - w0));
    return done ? NRM0 + turn : t;
}
// 12-22 (a 5080 held at 1100 MHz, about an RTX 5060 Ti: 4K 60 fps 2x 57 fps shown, 119 without the HUD apart): on a card that does not
// keep up the HUD goes back to the engine, before anything else is lowered; tried again only with plenty of time left.
// 12-24 (a 5080 with DLSS 5 and 4x: 25 of 33 ms, and the icons broke as in 1.1.8): one hitch at the start or while a game loads was taken for a
// card that does not keep up, and then it was off for a minute at least. To rest at once is right (being late went on for 5 s and more
// otherwise), but it is tried again after 8 s; when that goes wrong soon the next wait is four times as long.
static volatile LONG hl_rest;
static ULONGLONG hl_rested_at;
static double hl_ready_on;
static ULONGLONG hl_again, hl_back_at, hl_wait = 8000;
static bool hl_let_go() // false: it rests already, or is not in use
{
    if (!hl_used || hl_rest) return false;
    const ULONGLONG t = GetTickCount64();
    hl_ready_on = num.ready.get();
    hl_wait = hl_back_at && t - hl_back_at < 30000 ? std::min<ULONGLONG>(hl_wait * 4, 600000) : 8000;
    hl_again = t + hl_wait;
    vfg_grace = std::max(vfg_grace, t + 2000);
    InterlockedExchange(&hl_rest, 1);
    hl_rested_at = t;
    return true;
}
static void hl_watch()
{
    static LONG64 src0, skip0, drop0;
    static ULONGLONG at;
    static int bad, first; // first: windows since it began (shaders and the engine start in the first second)
    if (!hl_used || bench_running || engine_family() != FAMILY_VFG || src_ms <= 0) { at = 0; return; }
    const ULONGLONG t = GetTickCount64();
    static LONG64 h_seen; const LONG64 h = (LONG64)W << 32 | H;
    if (h != h_seen) { h_seen = h; hl_rest = 0; at = 0; bad = 0; } // another size: a new chance
    if (!at || t - at > 3000) { at = t; src0 = num.sources; skip0 = num.skipped; drop0 = num.dropped; bad = 0; first = 0; return; }
    if (t - at < 1000) return;
    const LONG64 s = num.sources - src0, k = std::max<LONG64>(num.skipped - skip0, (num.dropped - drop0) / std::max(1, (int)tune.mult - 1));
    at = t; src0 = num.sources; skip0 = num.skipped; drop0 = num.dropped;
    if (s < 15) return;
    static int test_rest = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_HL_REST", v, 8) ? _wtoi(v) : 0; }(); // tests: rests after that many seconds
    if (test_rest > 0 && !--test_rest && hl_let_go()) { logf("hud layer: rests, a test"); return; }
    if (!hl_rest)
    {
        if (++first <= 2 && num.made.get() < 0.9 * src_ms) return;
        bad = k * 20 > s ? bad + 1 : 0;
        if (bad < 2 && k * 5 <= s) return;
        bad = 0;
        hl_let_go();
        logf("hud layer: rests, the card does not keep up (%lld of %lld originals, ready %.1f made %.1f of %.1f ms)", k, s, hl_ready_on, num.made.get(), src_ms);
    }
    else if (t > hl_again && k == 0)
    {
        const double cost = std::max(0.0, hl_ready_on - num.ready.get());
        hl_again = t + 5000;
        if (num.made.get() + cost > 0.7 * src_ms) return; // 5080 + DLSS 5: 4K 30 fps 4x 0.59, 60 fps 4x 0.89 (that went from 180 to 120 fps at each try)
        // 12-30: at 3x / 4x the first made picture says little about the whole pair (12.8 ms, the pair 27 of 33: back on, 108 fps at once)
        if (tune.mult > 2 && num.generate.get() + cost > 0.8 * src_ms) return;
        hl_back_at = t;
        InterlockedExchange(&hl_rest, 0);
        first = 0;
        logf("hud layer: again (made %.1f + %.1f of %.1f ms)", num.made.get(), cost, src_ms);
    }
}
static bool hl_fed; // 12-21: hudlayer.cpp ran the motion search for this original already
static int nr_fed_slot = -1; // 1.0.4: the original whose motion DLSS 5 fed last (the prediction of the early start uses it as it is)
// 12-21: the moving HUD apart (hudlayer.cpp), before the original counts as converted: the worker's wait for it covers this too
// fed: DLSS 5 "before generation" ran first and gave this original to the motion search
static void hud_apart(int slot, uint64_t id, int older, bool reset, bool fed = false) // inside gl
{
    hl_fed = false;
    if (!hl_used) return;
    static bool rested;
    if (hl_rest || bench_running) { hudlayer_plain(ctx, slot, id, tex[slot]); rested = true; return; }
    if (rested) { rested = false; reset = true; }
    ID3D11ShaderResourceView *motion = nullptr;
    int mw = 0, mh = 0;
    const bool predicting = tune.early && tune.on && pred && !repair_on();
    const bool alone = !repair_on() && !predicting; // as nr_apply()
    if (extra_init(dev) && extra_size(dev, ctx, W, H, alone ? 180 : extra_lines))
    {
        if (reset && !fed) extra_forget();
        if (!fed) extra_feed(ctx, srvTex[slot], !alone && !predicting, alone);
        hl_fed = true;
        if (extra_ready()) motion = extra_motion(&mw, &mh);
    }
    const bool past = older >= 0 && !reset && motion;
    hudlayer_feed(ctx, slot, id, tex[slot], srvTex[slot], past ? older : -1, past ? ids[older] : 0, past ? srvTex[older] : nullptr, motion, mw, mh);
}
static void nr_apply(int slot, bool reset, bool before) // on the frame device, inside gl; before: DLSS 5 "before generation" (nr_order 1)
{
    nr_settle_now();
    int k = raw_of(slot);
    raw_used[k] = raw_changed[k] = false;
    nr_fed = hl_fed;
    nr_fed_slot = hl_fed ? slot : -1;
    const bool fed = hl_fed;
    hl_fed = false;
    if (!nr_wanted() || !have_nr || !nr_ready(W, H) || !ctx4 || !fence) return;
    int mw = 0, mh = 0;
    ID3D11ShaderResourceView *motion = nullptr;
    // 1.0.4: with the early start the guess of the next picture needs the full motion search (predict()); it is fed here once, for both
    static int small_test = GetEnvironmentVariableW(L"PKAPP_NR_SMALL", nullptr, 0) ? 1 : 0; // tests: the small motion search for DLSS 5
    const bool predicting = !small_test && tune.early && tune.on && pred && !repair_on() && engine_family() != FAMILY_EXTRA;
    static const bool full_test = GetEnvironmentVariableW(L"PKAPP_NR_FULL", nullptr, 0) != 0; // tests: the full motion search for DLSS 5 alone
    bool alone = !full_test && !repair_on() && engine_family() != FAMILY_EXTRA && !predicting; // nobody else needs the motion: a smaller search is enough (2.1 -> 0.6 ms at 4K)
    if (extra_init(dev) && extra_size(dev, ctx, W, H, alone ? 180 : extra_lines))
    {
        if (reset && !fed) extra_forget();
        nr_fed = true;
        static const int near_test = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_MV_NEAR", e, 4) ? _wtoi(e) : -1; }(); // tests: 0 never, 1 always
        extra_near = near_test >= 0 ? near_test : light && src_ms < 14;
        if (!fed) extra_feed(ctx, srvTex[slot], !alone && !predicting && engine_family() != FAMILY_EXTRA, alone);
        nr_fed_slot = slot;
        if (extra_ready()) motion = extra_motion(&mw, &mh);
    }
    if (tune.nr_beauty > 0) beauty_see(ctx, srvTex[slot], W, H, reset);
    raw_used[k] = nr_run(ctx4, srvTex[slot], motion, mw, mh, tune.hud && hud_sources >= 31 ? s_map : nullptr, rtv[NRO0 + k], reset || !motion, nr_look(), k, !before && slot < INPUTS && nr_late_ok());
    if (raw_used[k] && !nr_owes()) { beauty_on(NRO0 + k); split_half(NRO0 + k, slot); }
    if (raw_used[k] && nr_owes()) { raw_used[k] = false; nr_owed = slot; }
    if (raw_used[k]) InterlockedIncrement(&nr_good);
    if (raw_used[k] && before)
    {
        // before generation: the original itself becomes the changed picture, so the model makes its pictures from
        // those. The network keeps its own small copy of the original, so nothing reads the changed one back into it.
        // recording the originals only: the two change places, the game's own picture waits where the result was
        static ID3D11Texture2D *keep;
        bool kept = false;
        if (rec_on() && !rec_made && nro_full)
        {
            D3D11_TEXTURE2D_DESC a{}, b{};
            tex[slot]->GetDesc(&a);
            if (keep) { keep->GetDesc(&b); ID3D11Device *o = nullptr; keep->GetDevice(&o); if (o != dev || b.Width != a.Width || b.Height != a.Height || b.Format != a.Format) release(keep); if (o) o->Release(); }
            a.BindFlags = 0; a.MiscFlags = 0; a.CPUAccessFlags = 0; a.Usage = D3D11_USAGE_DEFAULT;
            kept = keep || SUCCEEDED(dev->CreateTexture2D(&a, nullptr, &keep));
            if (kept) ctx->CopyResource(keep, tex[slot]);
        }
        ctx->CopyResource(tex[slot], tex[NRO0 + k]);
        if (kept) { ctx->CopyResource(tex[NRO0 + k], keep); raw_changed[k] = true; }
        raw_used[k] = false; // shown as it is now; nothing to lay over the made pictures
    }
}
// HUD, text and motion measuring of a converted original; on the frame device, inside gl.
static void measure(int older, int slot, bool fresh)
{
    ID3D11ShaderResourceView *none[5] = {};
    if (light && !have_nr) { hud_sources = 0; text_pairs = 0; if (nr_fed) nr_fed = false; return; } // nothing uses it
    if (tune.hud && u_ref && u_map)
    {
        ID3D11UnorderedAccessView *u[3] = {u_ref, u_count, nullptr}, *nou[3] = {};
        ctx->CSSetConstantBuffers(0, 1, &cb_hud);
        ctx->CSSetShader(cs_count, nullptr, 0);
        ID3D11ShaderResourceView *seen = original_view(slot);
        ctx->CSSetShaderResources(0, 1, &seen);
        ctx->CSSetUnorderedAccessViews(0, 2, u, nullptr);
        const UINT gx = ((UINT)W / hud_step + 15) / 16, gy = ((UINT)H / hud_step + 15) / 16;
        ctx->Dispatch(gx, gy, 1);
        ctx->CSSetUnorderedAccessViews(0, 3, nou, nullptr);
        ctx->CSSetShader(cs_map, nullptr, 0);
        ctx->CSSetShaderResources(1, 1, &s_count);
        u[0] = u[1] = nullptr;
        u[2] = u_map;
        ctx->CSSetUnorderedAccessViews(0, 3, u, nullptr);
        ctx->Dispatch(gx, gy, 1);
        ctx->CSSetUnorderedAccessViews(0, 3, nou, nullptr);
        ctx->CSSetShaderResources(0, 2, none);
        ctx->Flush();
        hud_sources++;
    }
    else hud_sources = 0;
    if (light) { text_pairs = 0; ov_pairs = 0; if (nr_fed) nr_fed = false; return; }
    if (text_still()) { text_pass(older, slot); ctx->Flush(); }
    else text_pairs = 0;
    { // 12-11: switched on again: start the evidence afresh
        static bool was;
        const bool on = ov_mode() != 0;
        if (on && !was) { ov_count = 0; ov_pairs = 0; if (o_ev.u) { const UINT z[4] = {}; ctx->ClearUnorderedAccessViewUint(o_ev.u, z); } logf("overlay: see-through HUD protection on (mode %d)", ov_mode()); }
        // 12-11 (user: the map opened and closed, the protection of the old HUD stayed long over the new screen): a scene cut
        // (a menu, a map) forgets what was learnt.
        static long long cuts_seen = -1;
        const long long cuts_now = (long long)num.cuts;
        if (on && ov_forget() && cuts_seen >= 0 && cuts_now != cuts_seen && o_ev.u) { const UINT z[4] = {}; ctx->ClearUnorderedAccessViewUint(o_ev.u, z); ov_pairs = 0; }
        cuts_seen = cuts_now;
        was = on;
        if (on) { ov_pass(older, slot); ctx->Flush(); }
    }
    static int tries;
    bool repair = repair_on() && engine_family() != FAMILY_EXTRA;
    if (nr_fed) nr_fed = false;
    // 12-07 night: the motion search also runs for the engine's motion vectors (mv_make), with the repair pass off
    else if (tune.on && (engine_family() == FAMILY_EXTRA || repair || mv_uav) && (!num.too_slow || ++tries % 120 < 2) && extra_init(dev) && extra_size(dev, ctx, W, H, extra_lines))
    {
        if (older < 0 || fresh) extra_forget();
        extra_feed(ctx, srvTex[slot], repair || mv_uav != nullptr);
        mv_of = ids[slot];
        mv_from = older < 0 || fresh ? 0 : ids[older];
        ctx->Flush();
    }
    else if (!tune.early || repair) extra_forget();
}
static volatile LONG forget_last;
void video_no_signal() { InterlockedExchange(&forget_last, 1); }

bool video_even; // tests: pictures come as fast as they are read
static double gap_before;
// ---- a picture already on the graphics card (screen capture) ----
// Its samples (for repeats and cuts) come from a small copy: every 8th pixel of every 8th line, read back to the CPU.
static ID3D11Texture2D *gsrc, *small_rt, *small_read;
static ID3D11ShaderResourceView *seen_view; // the picture the samples are taken from
static const D3D11_BOX *gbox;
static ID3D11RenderTargetView *small_rtv;
static ID3D11PixelShader *ps_small;
static const char ps_small_src[] = "Texture2D t:register(t0);float4 main(float4 p:SV_Position):SV_Target{return t.Load(int3(int2(p.xy)*8+3,0));}";
// 12-05: every pixel of a 16x16 block, each with its own weight (a change that moves brightness between pixels still shows)
static const char ps_sig_src[] = "Texture2D t:register(t0);float4 main(float4 p:SV_Position):SV_Target{int2 b=int2(p.xy)*16;float s=0;"
    "[loop]for(int y=0;y<16;y++)[unroll]for(int x=0;x<16;x++){float3 c=t.Load(int3(b+int2(x,y),0)).rgb;s+=dot(c,float3(0.299,0.587,0.114))*(1.0+0.0625*x+0.03125*y);}return s;}";
static ID3D11PixelShader *ps_sig;
static ID3D11Texture2D *sig_rt, *sig_read;
static ID3D11RenderTargetView *sig_rtv;
static void gpu_signature() // inside gl, right after gpu_samples (same state). Drawn only: read_signature() takes it
{
    const int w = (W + 15) / 16, h = (H + 15) / 16;
    D3D11_TEXTURE2D_DESC d{};
    if (sig_rt) sig_rt->GetDesc(&d);
    if (!sig_rt || (int)d.Width != w || (int)d.Height != h)
    {
        release(sig_rtv); release(sig_rt); release(sig_read);
        d = {};
        d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = d.ArraySize = 1; d.Format = DXGI_FORMAT_R32_FLOAT; d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        dev->CreateTexture2D(&d, nullptr, &sig_rt);
        if (sig_rt) dev->CreateRenderTargetView(sig_rt, nullptr, &sig_rtv);
        d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        dev->CreateTexture2D(&d, nullptr, &sig_read);
        if (!ps_sig) ps_sig = make_ps(dev, ps_sig_src);
    }
    sig_now.clear();
    if (!sig_rtv || !sig_read || !ps_sig) return;
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    ID3D11ShaderResourceView *none = nullptr;
    ID3D11RenderTargetView *nort = nullptr;
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_full, nullptr, 0);
    ctx->PSSetShader(ps_sig, nullptr, 0);
    ctx->PSSetShaderResources(0, 1, &seen_view);
    ctx->RSSetState(nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetRenderTargets(1, &sig_rtv, nullptr);
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(1, &nort, nullptr);
    ctx->PSSetShaderResources(0, 1, &none);
    ctx->CopyResource(sig_read, sig_rt);
}
// 12-31: both small pictures are drawn first and waited for together: one wait for the card instead of two (Forza at 4K on the same
// card: +0.3 fps, measured in A-B-B-A order; more submissions cost it about 0.015 ms each).
static void read_signature()
{
    const int w = (W + 15) / 16, h = (H + 15) / 16;
    if (!sig_rtv || !sig_read || !ps_sig) return;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(sig_read, 0, D3D11_MAP_READ, 0, &m))) return;
    sig_now.resize((size_t)w * h);
    for (int y = 0; y < h; y++) memcpy(&sig_now[(size_t)y * w], (const uint8_t *)m.pData + (size_t)m.RowPitch * y, (size_t)w * 4);
    ctx->Unmap(sig_read, 0);
}
static void read_samples();
static void gpu_samples(bool read = true) // inside gl; read false: only drawn, read_samples() takes them when the card is done
{
    int w = W / 8, h = H / 8;
    D3D11_TEXTURE2D_DESC d{};
    if (small_rt) small_rt->GetDesc(&d);
    if (!small_rt || (int)d.Width != w || (int)d.Height != h)
    {
        release(small_rtv); release(small_rt); release(small_read);
        d = {};
        d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = d.ArraySize = 1; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        dev->CreateTexture2D(&d, nullptr, &small_rt);
        if (small_rt) dev->CreateRenderTargetView(small_rt, nullptr, &small_rtv);
        d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        dev->CreateTexture2D(&d, nullptr, &small_read);
        if (!ps_small) ps_small = make_ps(dev, ps_small_src);
    }
    if (!small_rtv || !small_read || !ps_small) { sample_now.assign(16, 0); return; }
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    ID3D11ShaderResourceView *none = nullptr;
    ID3D11RenderTargetView *nort = nullptr;
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_full, nullptr, 0);
    ctx->PSSetShader(ps_small, nullptr, 0);
    ctx->PSSetShaderResources(0, 1, &seen_view);
    ctx->RSSetState(nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetRenderTargets(1, &small_rtv, nullptr);
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(1, &nort, nullptr);
    ctx->PSSetShaderResources(0, 1, &none);
    ctx->CopyResource(small_read, small_rt);
    if (read) { gpu_signature(); read_samples(); }
    else sig_now.clear();
}
static void read_samples()
{
    const int w = W / 8, h = H / 8;
    if (!small_rtv || !small_read || !ps_small) return;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(small_read, 0, D3D11_MAP_READ, 0, &m))) { sample_now.assign(16, 0); return; }
    sample_now.resize((size_t)w * h * 4);
    for (int y = 0; y < h; y++) memcpy(&sample_now[(size_t)y * w * 4], (const uint8_t *)m.pData + (size_t)m.RowPitch * y, (size_t)w * 4);
    ctx->Unmap(small_read, 0);
    read_signature();
}
// ---- 1.0.5: are the made pictures pictures? ----
// An engine that gives black or broken pictures (a driver problem, kernels made for another card) makes every
// made picture flash between the originals. Every 20th made picture is looked at in 64x36 points beside its two originals (a tiny
// draw, read back two checks later, never waited for). Black while the originals are not, or far from both of them three times in a
// row: the engine is opened again; once more within two minutes: the next model (not saved, the setting stays).
static ID3D11PixelShader *ps_check;
static ID3D11Texture2D *check_rt, *check_read[3];
static ID3D11RenderTargetView *check_rtv;
static int check_n, check_turn, check_bad;
static bool check_full[3];
static volatile LONG made_broken;
static const char ps_check_src[] =
    "Texture2D a:register(t0);Texture2D b:register(t1);Texture2D m:register(t2);SamplerState s:register(s0);"
    "float4 main(float4 p:SV_Position):SV_Target{float2 u=p.xy/float2(64,36);float3 Y=float3(0.299,0.587,0.114);"
    "return float4(dot(a.SampleLevel(s,u,0).rgb,Y),dot(b.SampleLevel(s,u,0).rgb,Y),dot(m.SampleLevel(s,u,0).rgb,Y),1);}";
static LONGLONG blend_until; // 1.0.5: made pictures of hard pairs were found to be the two originals laid over each other, until then
static void made_check(int a, int b, int made, bool hard = false) // inside gl; hard: looked at more often (every 4th)
{
    if (++check_n % (hard ? 4 : 20) || !srvTex[a] || !srvTex[b] || !srvTex[made]) return;
    if (!check_rt)
    {
        if (!ps_check) ps_check = make_ps(dev, ps_check_src);
        D3D11_TEXTURE2D_DESC d{};
        d.Width = 64; d.Height = 36; d.MipLevels = d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&d, nullptr, &check_rt)) || FAILED(dev->CreateRenderTargetView(check_rt, nullptr, &check_rtv))) return;
        d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto &r : check_read) if (FAILED(dev->CreateTexture2D(&d, nullptr, &r))) return;
    }
    if (!ps_check || !check_rtv || !check_read[2]) return;
    // the oldest one first: two checks ago, long done
    int old = (check_turn + 1) % 3;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (check_full[old] && SUCCEEDED(ctx->Map(check_read[old], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)))
    {
        double ya = 0, yb = 0, ym = 0, diff = 0, ab = 0;
        for (int y = 0; y < 36; y++)
            for (int x = 0; x < 64; x++)
            {
                const uint8_t *p = (const uint8_t *)m.pData + (size_t)m.RowPitch * y + x * 4;
                ya += p[0]; yb += p[1]; ym += p[2];
                diff += fabs(p[2] - (p[0] + p[1]) * 0.5);
                ab += abs((int)p[0] - (int)p[1]);
            }
        ctx->Unmap(check_read[old], 0);
        check_full[old] = false;
        const double n = 64.0 * 36.0 * 255.0;
        ya /= n; yb /= n; ym /= n; diff /= n; ab /= n;
        bool black = (ya + yb) * 0.5 > 0.1 && ym < 0.012, apart = diff > std::max(0.16, 1.5 * ab + 0.06);
        // the motion not found: the made picture is just the mean of its originals (a good one differs from it: live 0.55-0.6 of the
        // originals' own difference). For 2 s the hard pairs then show moments nearer the newer original (steady_phase).
        if (ab > 0.05 && diff < 0.3 * ab) { if (qpc() > blend_until) logf("check: made pictures are blends (apart %.3f of %.3f), hard pairs nearer the newer original", diff, ab); blend_until = qpc() + ticks_of(2000); }
        check_bad = black || apart ? check_bad + 1 : 0;
        static int said;
        if (check_bad || said < 3 || (said < 200 && check_n % 600 == 0)) { said++; logf("check: made %.3f between %.3f and %.3f, apart %.3f (originals %.3f)%s", ym, ya, yb, diff, ab, black ? " BLACK" : apart ? " BROKEN" : ""); }
        if (check_bad >= 3) { check_bad = 0; InterlockedExchange(&made_broken, 1); SetEvent(setup_wake); }
    }
    D3D11_VIEWPORT vp = {0, 0, 64, 36, 0, 1};
    ID3D11ShaderResourceView *s[3] = {srvTex[a], srvTex[b], srvTex[made]}, *none[3] = {};
    ID3D11RenderTargetView *nort = nullptr;
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_full, nullptr, 0);
    ctx->PSSetShader(ps_check, nullptr, 0);
    ctx->PSSetShaderResources(0, 3, s);
    ctx->PSSetSamplers(0, 1, &linear);
    ctx->RSSetState(nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetRenderTargets(1, &check_rtv, nullptr);
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(1, &nort, nullptr);
    ctx->PSSetShaderResources(0, 3, none);
    ctx->CopyResource(check_read[check_turn], check_rt);
    check_full[check_turn] = true;
    check_turn = (check_turn + 1) % 3;
}
static void made_check_reset()
{
    check_bad = 0;
    for (auto &f : check_full) f = false;
}
static void on_picture(const uint8_t *data, size_t size, const VideoFormat &f, LONGLONG arrival);
void video_on_texture(ID3D11Texture2D *src, const D3D11_BOX &box, const VideoFormat &f, LONGLONG arrival)
{
    if (f.pixel != Pixel::bgra) return;
    static int noted; if (++noted % 3000 == 60) vram_note("now");
    static const int drop = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_DROP", e, 4) ? _wtoi(e) : 0; }(); // tests: 1 taken and thrown away, what the taking alone costs
    if (drop == 1) { num.captured = num.captured + 1; num.last_arrival = arrival; return; }
    from_card = 1;
    gsrc = src;
    gbox = &box;
    on_picture(nullptr, 0, f, arrival);
    gsrc = nullptr;
}
void video_alive(LONGLONG arrival)
{
    num.captured = num.captured + 1;
    num.last_arrival = arrival;
}
ID3D11Device *video_device() { return dev; }
// 12-31 (user, Forza over the overlay: "the game loses frames with generation and DLSS 5 both off"): the whole program ran before every
// other one on the card, also with nothing to make. A game on the same card then waits for us at each of its frames. With nothing to
// make and a window or monitor of this card as the input, the game goes first. PKAPP_REST_PRIO=0 (tests): as before.

static ID3D11Device *present_dev;
static volatile LONG card_low; // nothing to make: the game first
static bool nr_wanted();
static LONG set_card_class(int c)
{
    typedef LONG(APIENTRY * SetClass)(HANDLE, int);
    static const auto f = reinterpret_cast<SetClass>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"gdi32.dll"), "D3DKMTSetProcessSchedulingPriorityClass")));
    return f ? f(GetCurrentProcess(), c) : -1;
}
static void card_priority() // setup thread
{
    static const bool off = [] { wchar_t e[4]; return (GetEnvironmentVariableW(L"PKAPP_REST_PRIO", e, 4) && e[0] == L'0') || GetEnvironmentVariableW(L"PKAPP_PLAIN_PRIO", nullptr, 0); }();
    static const bool always = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_REST_PRIO", e, 4) && e[0] == L'2'; }(); // tests
    const bool rest = from_card && ((!tune.on && !nr_wanted()) || always) && !bench_running;
    if (off || rest == (card_low != 0)) return;
    card_low = rest;
    const LONG r = set_card_class(rest ? 2 /* NORMAL */ : 4 /* HIGH */);
    auto thread = [](ID3D11Device *d, int p) { IDXGIDevice *x = nullptr; if (d && SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&x)))) { x->SetGPUThreadPriority(p); x->Release(); } };
    thread(dev, rest ? 0 : 5);
    thread(present_dev, rest ? 0 : 7);
    logf("video: %s (%08lx)", rest ? "nothing to make: the game goes first on the card" : "graphics card priority HIGH again", (unsigned long)r);
}
static bool cpu_exact; // 12-05: the picture in memory comes from a monitor (turned, or on another card)
void video_on_picture(const uint8_t *data, size_t size, const VideoFormat &f, LONGLONG arrival, bool exact) { from_card = 0; cpu_exact = exact; on_picture(data, size, f, arrival); cpu_exact = false; }
static void on_picture(const uint8_t *data, size_t size, const VideoFormat &f, LONGLONG arrival)
{
    if (stop_all || f.pixel == Pixel::none || (!gsrc && size < frame_bytes(f))) return;
    Hold hold(pic_lock);
    for (int i = 0; i < known_count; i++) if (known[i].p == data) stream_disarm(i);
    num.captured = num.captured + 1;
    num.last_arrival = arrival;
    static bool card_was; // the input picture is made for what comes over the card, or for what comes from memory
    const bool card_now = gsrc != nullptr;
    if (gsrc && !light && !packed) remake_input = true;
    if (remake_input || f.pixel != fmt.pixel || f.w != W || f.h != H || f.bottom_up != fmt.bottom_up || (f.pixel == Pixel::bgra && card_now != card_was && fmt.pixel != Pixel::none))
    {
        early_end(EARLY_NOTHING);
        remake_input = false;
        if (!change_format(f)) return;
        card_was = card_now;
    }
    if (!tex[0]) return;
    fmt.fps = f.fps;
    fmt.full = f.full;
    if (InterlockedExchange(&forget_last, 0)) { sample_last.clear(); sig_last.clear(); }
    // 01-01 (Forza on the same card): these small pictures had the card stop for us once more at every picture, before the real work: the game drew
    // 4-6 fps less for it and the picture was shown 2 ms later. Over a game they now go with the real work and are looked at after it.
    // At a cut this one picture is taken and worked on again. While the game stands still (three times the same) they come first as before,
    // with the signature, so that nothing is worked on for nothing. PKAPP_SAMPLES_FIRST=1 (tests): always first.
    static const bool first_test = GetEnvironmentVariableW(L"PKAPP_SAMPLES_FIRST", nullptr, 0) != 0;
    static bool stands;
    static HdrToSdr hdr_light;
    auto take = [&](int into) { // the game's picture into an original's own texture (light); inside gl
        if (f.white != 0) return rtv[into] && hdr_light.convert_into(ctx, gsrc, *gbox, f.white, rtv[into]);
        ctx->CopySubresourceRegion(tex[into], 0, 0, 0, 0, gsrc, 0, gbox);
        return true;
    };
    const bool later = gsrc && light && !packed && fence && ctx4 && !stands && !first_test;
    if (gsrc)
    {
        // into the input texture first (the samples are read from it); the conversion below takes it as if it had been uploaded
        AcquireSRWLockExclusive(&gl.l);
        LONGLONG c0 = qpc();
        // 12-31 (light): straight into the original's own texture, nothing in between
        int into_slot = 0;
        while (into_slot == cur || into_slot == prev) ++into_slot;
        const bool own_place = !packed;
        if (own_place && busy && (job.a == into_slot || job.b == into_slot)) { ReleaseSRWLockExclusive(&gl.l); num.skipped = num.skipped + 1; return; }
        ID3D11Texture2D *const packed = own_place ? tex[into_slot] : ::packed;
        seen_view = own_place ? srvTex[into_slot] : srvPacked;
        if (own_place && take(into_slot)) {} // light: take() did it
        else if (f.white != 0) // 1.0.4: an HDR desktop, taken as scRGB: brought back to SDR first (hdrcap.cpp); 12-15: < 0, a 10-bit SDR picture of the game link
        {
            static HdrToSdr hdr;
            static ID3D11Texture2D *into_of; static ID3D11RenderTargetView *into_packed; // 12-31: straight into the input picture (two copies and 100 MB less at 4K)
            if (!own_place && (into_of != packed || !into_packed)) { release(into_packed); into_of = packed; dev->CreateRenderTargetView(packed, nullptr, &into_packed); }
            ID3D11RenderTargetView *into = own_place ? rtv[into_slot] : into_packed;
            const bool straight = into && hdr.convert_into(ctx, gsrc, *gbox, f.white, into);
            ID3D11Texture2D *sdr = straight ? packed : hdr.convert(ctx, gsrc, *gbox, f.white);
            if (!sdr) { ReleaseSRWLockExclusive(&gl.l); return; } // not converted: this picture is left out rather than an old one counted as new
            D3D11_BOX all = {0, 0, 0, gbox->right - gbox->left, gbox->bottom - gbox->top, 1};
            if (!straight) ctx->CopySubresourceRegion(packed, 0, 0, 0, 0, sdr, 0, &all);
        }
        else ctx->CopySubresourceRegion(packed, 0, 0, 0, 0, gsrc, 0, gbox);
        gpu_samples(!later); // and the signature (12-05)
        static int hdr_log = GetEnvironmentVariableW(L"PKAPP_HDRLOG", nullptr, 0) ? 1 : 0; // tests: the brightness that comes in
        static int hdr_n;
        if (hdr_log && (++hdr_n % 60 == 0 || hdr_n <= 3) && sample_now.size() >= 16)
        {
            double s = 0;
            size_t n = 0;
            for (size_t i = 0; i + 3 < sample_now.size(); i += 4, n++) s += (sample_now[i] + sample_now[i + 1] + sample_now[i + 2]) / 3.0;
            logf("hdr: input mean %.1f (scRGB %d, SDR white %.2f)", s / std::max<size_t>(1, n), f.white > 0, f.white);
        }
        num.copy.add(ms_of(qpc() - c0));
        ReleaseSRWLockExclusive(&gl.l);
    }
    else { take_samples(data, f); if (cpu_exact) cpu_signature(data, f); else sig_now.clear(); }
    static const bool keep_repeats = GetEnvironmentVariableW(L"PKAPP_KEEP_REPEATS", nullptr, 0) != 0; // tests: every picture the card sends counts (a 30 fps game on 60 Hz as 60)
    const bool may_repeat = !keep_repeats && !(gsrc && link_hud_now) /* the HUD alone may have changed */;
    if (!later)
    {
        const bool blind = light && gsrc && stands && sig_last.empty(); // the first look with the signature: nothing to hold it against, so it counts as new
        const bool same = may_repeat && same_picture() && !blind;
        stands = same || blind;
        if (same) { early_end(EARLY_NOTHING); stream.buffer = -1; return; } // the game has not drawn a new picture
        std::swap(sample_now, sample_last);
        std::swap(sig_now, sig_last);
    }
    num.sources = num.sources + 1;
    double gap = 0; // since the picture before
    if (last_source)
    {
        double d = gap = video_even ? src_ms : ms_of(arrival - last_source);
        // 12-11 (user: default on; PKAPP_SLOW_SRC=0 turns it off): intervals of 60 ms and more were all left out, so below about 17 fps the interval never
        // came from the source (15 fps game over the overlay: src_ms stayed 18.7 ms, the made pictures of 66.7 ms went out in 18.7
        // and the original stayed the rest: pace sd 20 ms in "even" and "latency first" alike). With it, 60-120 ms counts once
        // three such intervals came in a row (a single long one is still a missed frame or a pause).
        static const bool slow_src = [] { wchar_t e[4]; return !(GetEnvironmentVariableW(L"PKAPP_SLOW_SRC", e, 4) && e[0] == L'0'); }();
        static int long_run;
        long_run = d >= 60 && d < 120 ? long_run + 1 : 0;
        if (d > 3 && (d < 60 || (slow_src && long_run >= 3 && d < 120))) { src_ms = 0.9 * src_ms + 0.1 * d; num.interval.add(d); }
    }
    last_source = arrival;

    int slot = 0;
    while (slot == cur || slot == prev) ++slot;
    // The engine is still using this slot (too slow for this computer, or stuck): show the original from a texture of its own, so
    // the game keeps its own frame rate.
    static int spare;
    bool mine = ahead.state == EARLY_WAITING && ahead.slot == slot && stream.buffer >= 0 && known[stream.buffer].p == data; // the engine is at work on this picture
    if (!mine) early_end(EARLY_NOTHING);
    bool aside = !mine && busy && (job.a == slot || job.b == slot);
    if (aside && !rtv[SPARE0]) { num.skipped = num.skipped + 1; return; } // light: hardly ever, and the next picture is there at once
    if (aside) { spare ^= 1; slot = SPARE0 + spare; }
    LONGLONG t0 = qpc();
    bool streamed = stream.buffer >= 0 && known[stream.buffer].p == data;
    if (streamed) stream_check();
    else { stream.done = stream.seen = 0; stream.set = band_set; band_set = (band_set + 1) % 3; }
    { // 12-17 test (PKAPP_FULLAT): how long after the whole picture was in the buffer the driver handed it over
        static const bool on = GetEnvironmentVariableW(L"PKAPP_FULLAT", nullptr, 0) != 0;
        static double sum, mx; static int n, none;
        if (on)
        {
            static int hist[6], ns, part;
            if (streamed && stream.full_at) { double g = ms_of(arrival - stream.full_at); sum += g; mx = std::max(mx, g); n++; hist[g < 1 ? 0 : g < 4 ? 1 : g < 8 ? 2 : g < 12 ? 3 : g < 15 ? 4 : 5]++; }
            else { none++; if (!streamed) ns++; else part++; }
            if (n + none >= 120) { logf("fullat: <1 %d, 1-4 %d, 4-8 %d, 8-12 %d, 12-15 %d, 15+ %d ms | not watched %d, partly %d, rows %d", hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], ns, part, stream.rows); for (int &h : hist) h = 0; ns = part = 0; }
            if (n + none >= 120) { logf("fullat: %d of %d seen whole before the hand-over, %.2f ms earlier on average, at most %.2f", n, n + none, n ? sum / n : 0.0, mx); sum = mx = 0; n = none = 0; }
        }
        stream.full_at = 0;
    }
    if (stream.slot != slot || !streamed) stream.rows = 0;
    stream.buffer = -1;
    AcquireSRWLockExclusive(&gl.l);
    if (range_used != range_of(fmt) || clean_used != tune.noise * 1000 + tune.edges) { convert_constants(fmt); stream.rows = 0; } // what came in so far was converted the old way
    if (!gsrc)
    {
        bool mapped = true;
        int n = 0, which[CopyPool::MAX_PIECES];
        for (int i = 0; i < band_count; i++)
        {
            if (stream.done & (1u << i)) continue;
            D3D11_MAPPED_SUBRESOURCE m{};
            Band &b = bands[i];
            if (FAILED(ctx->Map(b.stage[stream.set], 0, D3D11_MAP_WRITE, 0, &m))) { mapped = false; m.pData = nullptr; }
            which[n] = i;
            pool.piece[n++] = {(uint8_t *)m.pData, data + b.offset, m.RowPitch, b.pitch, b.bytes, m.pData ? b.rows : 0};
        }
        pool.run(n, [&](int k) {
            Band &b = bands[which[k]];
            if (!pool.piece[k].d) return;
            ctx->Unmap(b.stage[stream.set], 0);
            ctx->CopySubresourceRegion(b.plane, 0, 0, (UINT)b.y, 0, b.stage[stream.set], 0, nullptr);
            if ((k & 7) == 7) ctx->Flush();
        });
        if (!mapped) { static int said; if (said++ < 5) logf("video: upload failed"); }
    }
    if (!gsrc) num.copy.add(ms_of(qpc() - t0));
    for (int i = 0; i < band_count; i++) stream.last[i] = gsrc ? 0 : stream.seen & (1u << i) ? stream.hash[i] : piece_hash(data, i);
    num.early.add(100.0 * stream.rows / H);
    if (!gsrc || packed) convert_rows(slot, stream.rows, H);
    static int check = GetEnvironmentVariableW(L"PKAPP_CHECK", nullptr, 0) ? 1 : 0; // tests: is the streamed picture the same as the ordinary one?
    if (check && streamed && num.sources % 7 == 0)
    {
        static ID3D11Texture2D *st2[2];
        D3D11_TEXTURE2D_DESC td;
        tex[slot]->GetDesc(&td);
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = td.MiscFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto &t : st2) if (!t) dev->CreateTexture2D(&td, nullptr, &t);
        ctx->CopyResource(st2[0], tex[slot]);
        for (int i = 0; i < band_count; i++)
        {
            Band &b = bands[i];
            D3D11_MAPPED_SUBRESOURCE m{};
            ctx->Map(b.stage[(stream.set + 1) % 3], 0, D3D11_MAP_WRITE, 0, &m);
            CopyPool::run_piece({(uint8_t *)m.pData, data + b.offset, m.RowPitch, b.pitch, b.bytes, b.rows});
            ctx->Unmap(b.stage[(stream.set + 1) % 3], 0);
            ctx->CopySubresourceRegion(b.plane, 0, 0, (UINT)b.y, 0, b.stage[(stream.set + 1) % 3], 0, nullptr);
        }
        convert_rows(SPARE0, 0, H);
        ctx->CopyResource(st2[1], tex[SPARE0]);
        D3D11_MAPPED_SUBRESOURCE x{}, y{};
        ctx->Map(st2[0], 0, D3D11_MAP_READ, 0, &x);
        ctx->Map(st2[1], 0, D3D11_MAP_READ, 0, &y);
        int bad = 0, first = -1;
        for (int k = 0; k < H; k++) if (memcmp((char *)x.pData + x.RowPitch * k, (char *)y.pData + y.RowPitch * k, (size_t)W * 4)) { if (first < 0) first = k; bad++; }
        ctx->Unmap(st2[0], 0);
        ctx->Unmap(st2[1], 0);
        logf("check rows different %d first %d (early rows %d)", bad, first, stream.rows);
    }
    static bool aside_cut; // cut_next only because a picture was shown aside: the scene is the same
    // 1.0.5: with DLSS 5 in the default order the engines read the original as converted, so it counts as converted before DLSS 5
    // works on it (its network of the picture before included); what is shown waits for fence_shown (post()).
    const bool before = tune.nr_order == 1;
    bool nr_reset = cur < 0 || (cut_next && !aside_cut) || (!later && tune.cut && sample_difference(sample_last, sample_of[cur]) > tune.cut);
    hl_fed = false;
    // 12-24: "before generation" changes the original itself: what is taken out of it for the engine comes after that (before, the engine
    // got the picture without DLSS 5 while the originals were shown with it: every made picture lost the look)
    const bool nr_first = before && !aside && nr_wanted() && have_nr;
    if (nr_first) { nr_apply(slot, nr_reset, true); if (tune.on) hud_apart(slot, next_id + 1, cur, nr_reset, nr_fed && nr_fed_slot == slot); }
    else if (!aside && tune.on) hud_apart(slot, next_id + 1, cur, nr_reset);
    const bool raw_first = fence && !aside && !before && nr_wanted() && have_nr;
    if (raw_first) { ctx4->Signal(fence, fence_of[slot] = ++fence_next); ctx->Flush(); }
    if (!nr_first) nr_apply(slot, nr_reset, before);
    ctx->End(aside ? spare_query : query[slot]);
    if (fence && !aside)
    {
        ctx4->Signal(fence, fence_shown[slot] = ++fence_next);
        if (!raw_first) fence_of[slot] = fence_shown[slot];
    }
    ctx->Flush();
    if (aside)
    {
        ReleaseSRWLockExclusive(&gl.l);
        num.skipped = num.skipped + 1;
        behind++;
        LONGLONG due = behind > 2 ? 0 : arrival + ticks_of(lead_ms + src_ms * 0.5);
        if (wait_query(spare_query)) post(slot, 0, std::max(due, qpc()), arrival, ++next_id * 2);
        cut_next = aside_cut = true; // the pair is broken: the next one starts fresh
        return;
    }
    if (later)
    {
        if (!gpu_wait(fence_shown[slot])) { ReleaseSRWLockExclusive(&gl.l); return; }
        read_samples();
        static int equal;
        equal = may_repeat && same_picture() ? equal + 1 : 0;
        stands = equal >= 3;
        if (stands) equal = 0;
        std::swap(sample_now, sample_last);
        std::swap(sig_now, sig_last);
        if (!nr_reset && nr_wanted() && have_nr && tune.cut && sample_difference(sample_last, sample_of[cur]) > tune.cut)
        {
            nr_reset = true;
            if (take(slot))
            {
                nr_apply(slot, true, before);
                ctx->End(query[slot]);
                ctx4->Signal(fence, fence_of[slot] = fence_shown[slot] = ++fence_next);
                ctx->Flush();
            }
        }
    }
    // The engine starts now; HUD counting and the like are only needed when the made picture is finished (gl is held until they are sent).
    int older = cur;
    bool fresh = cut_next;
    int cut = 0, level = tune.cut;
    sample_of[slot] = sample_last;
    if (cur >= 0 && level)
    {
        // a cut, or the camera jumping somewhere else: much more change than in the pictures before
        double &usual = usual_change, d = sample_difference(sample_of[slot], sample_of[cur]);
        // 12-04 (user recording, a cutscene): after a quiet talk (change 4-8) the camera cut to a moving shot (20-37). Every pair of
        // the new shot was more than 2.2x the old usual change, so 8-14 pairs in a row counted as cuts: originals only for 0.3-0.5 s
        // (120 -> 75-100 fps on the counter). The first pair after a cut is the new shot's own motion: only the fixed level counts
        // there while the new shot keeps moving that much. The usual change itself is not raised: it also decides the fast pairs
        // (hard_pair: kept from the early start, 3x/4x care) and the next real cut; raising it at once made fast shots smear and break.
        static bool new_shot;
        // 12-17 (user, capture card: "drops and wobbles in the middle", log: 12 "cuts" in 0.7 s, usual 0.3-2.4): a game that mixes 60 and
        // 30 fps sends near-same pictures between the new ones. Those pairs brought the usual change down to almost nothing, so every
        // real pair after them was "2.2x the usual", a cut, and nothing was made (originals only). A near-same pair now tells nothing.
        static const bool old_rule = GetEnvironmentVariableW(L"PKAPP_CUT_OLD", nullptr, 0) != 0; // tests: as before
        const bool same = !old_rule && d < 1.0;
        const bool jump = !same && d > 2.2 * std::max(usual, 8.0);
        bool turn = false; // a turn goes on like a new shot: its next pairs are not checked again (one of them, 0.78, was cut)
        static const double pan_max = [] { wchar_t e[16]; return GetEnvironmentVariableW(L"PKAPP_PAN", e, 16) ? _wtof(e) : 0.75; }();
        static const double over_max = [] { wchar_t e[16]; return GetEnvironmentVariableW(L"PKAPP_PAN_OVER", e, 16) ? _wtof(e) : 0.6; }();
        static const double parts_max = [] { wchar_t e[16]; return GetEnvironmentVariableW(L"PKAPP_PARTS", e, 16) ? _wtof(e) : 0.57; }();
        if (jump && !new_shot && d <= level)
        {
            double parts = 1;
            const double r = pan_ratio(sample_of[slot], sample_of[cur], &parts);
            turn = r < pan_max || parts < parts_max;
            logf("video: %s (d %.1f, usual %.1f, shifted %.2f, in parts %.2f)", turn ? "a fast turn, not a cut" : "a jump: cut", d, usual, r, parts);
        }
        else if (!old_rule && d > level && d <= 2 * level) // 12-17 (race, 4x): a fast flowing road went over the fixed level too; a turn fits shifted
        {
            double parts = 1;
            const double r = pan_ratio(sample_of[slot], sample_of[cur], &parts);
            turn = r < over_max || parts < parts_max;
            logf("video: %s (d %.1f over %d, shifted %.2f, in parts %.2f)", turn ? "a fast turn, not a cut" : "a jump: cut", d, level, r, parts);
        }
        // 12-17 (same log): a 60 fps game whose picture moved at 30 sent small and big pairs in turn; each small one ended the "new
        // shot", so the next big one was a cut again (12 in 0.7 s, nothing made). Real cuts under the fixed level do not come twice
        // within half a second of another big pair: there it is the motion of the shot (after a still the usual change grows slowly,
        // so the jumps go on for seconds; the time counts from the last big pair, not from the cut).
        static LONGLONG jump_at;
        const LONGLONG tq = qpc();
        const bool again = !old_rule && jump_at && tq - jump_at < qpc_freq / 2;
        const bool jump_cut = jump && !new_shot && !turn && !again;
        if (jump && !new_shot && again && d <= level) turn = true; // goes on as a new shot, like a turn
        cut = (d > level && !turn) || jump_cut;
        // 12-27: the lights changed, the scene did not: pictures are made as in a new shot
        static const double flash_min = [] { wchar_t e[16]; return GetEnvironmentVariableW(L"PKAPP_FLASH", e, 16) ? _wtof(e) : 0.25; }(); // tests: 9 = as before
        if (cut && flash_min < 2)
        {
            const LONGLONG t0 = qpc();
            const double same_place = outline_match(sample_of[slot], sample_of[cur]);
            if (same_place > flash_min) { cut = 0; turn = true; }
            logf("video: %s (d %.1f, outlines %.2f, %.1f ms)", cut ? "a cut" : "only the lights, not a cut", d, same_place, ms_of(qpc() - t0));
        }
        if (jump) jump_at = tq;
        if (cut && !nr_reset) beauty_cut();
        if (cut || turn) new_shot = true;
        else if (!jump && !same) new_shot = false;
        if (!same) usual = 0.9 * usual + 0.1 * std::min(d, 2 * usual + 1);
    }
    if (pres_log() && cur >= 0) logf("plog pair d=%.1f usual=%.1f level=%d cut=%d cut_next=%d", sample_difference(sample_of[slot], sample_of[cur]), usual_change, level, cut, (int)cut_next);
    if (cut) { num.cuts = num.cuts + 1; static int every = GetEnvironmentVariableW(L"PKAPP_GTLOG", nullptr, 0) ? 1 : 0; if (every) logf("cut"); }
    if (cut_next) { cut = 1; cut_next = aside_cut = false; }
    prev = cur;
    cur = slot;
    ids[slot] = ++next_id;
    bool gen = tune.on && prev >= 0 && !cut && num.engine_state == 2 && engine_w == W && engine_h == H;
    if (mine)
    {
        behind = 0;
        measure(older, slot, fresh);
        ahead.arrival = arrival;
        ahead.id = ids[slot];
        ahead.fresh = fresh;
        gap_before = gap;
        bool taken = early_end(cut ? EARLY_ORIGINAL : EARLY_COMPLETE);
        if (pres_log()) logf("plog mine taken=%d cut=%d", (int)taken, cut);
        uint64_t order = ids[slot] * 2;
        ReleaseSRWLockExclusive(&gl.l);
        if (!taken && wait_converted(slot)) post(slot, 0, qpc(), arrival, order); // the engine had given up waiting
        return;
    }
    if (busy)
    {
        if (pres_log()) logf("plog busy");
        num.skipped = num.skipped + 1;
        behind++;
        LONGLONG due = std::max(qpc(), behind > 2 ? 0 : arrival + ticks_of(tune.on ? lead_ms + src_ms * 0.5 : 0));
        measure(older, slot, fresh);
        uint64_t order = ids[slot] * 2;
        ReleaseSRWLockExclusive(&gl.l);
        if (wait_converted(slot)) post(slot, 0, std::max(due, qpc()), arrival, order);
        return;
    }
    behind = 0;
    const ModelInfo *info = model_by_id(engine_model);
    int m = 2;
    fill_mult(m, info);
    if (m > 2 && !engine_multi) m = 2;
    m = mult_cap(m, info->family);
    if (soft_mult() && m > 2 && soft_m < m) // 12-11 test: pairs of the two nearest multipliers mixed to the average soft_m
    {
        static double acc;
        const int lo = (int)std::floor(soft_m);
        acc += soft_m - lo;
        int mm = lo;
        if (acc >= 1.0) { acc -= 1.0; mm++; }
        m = std::max((info->family == FAMILY_VFG || info->family == FAMILY_RIFE) ? 2 : 3, std::min(m, mm));
    }
    mult_now = m;
    static int probe;
    if (num.too_slow && engine_family() != FAMILY_EXTRA) { if (++probe % 120) gen = false; }   // the originals at their own rate; a try every two seconds
    bool late = !gen || engine_family() == FAMILY_EXTRA; // the original goes straight to the screen: nothing may be in its way
    job = {prev, cur, next_out, next_set, m, prev >= 0 ? ids[prev] : 0, ids[cur], arrival, gen, late, fresh, gap > 3 * src_ms ? 0.0 /* something moved after a rest (a menu): no guess */ : gap > 0 ? std::min(1.5, src_ms / gap) : 1.0, gap > 0 && gap_before > 0 ? std::min(3.0, std::max(0.33, gap / gap_before)) : 1.0, false, 0};
    job.diff = prev >= 0 ? sample_difference(sample_of[cur], sample_of[prev]) : 0;
    job.local = prev >= 0 && alt_ok ? local_difference(sample_of[cur], sample_of[prev]) : 0;
    job.hard = prev >= 0 && hard_pair(job.diff); // 1.0.5: see steady_phase()
    gap_before = gap;
    next_out ^= 1;
    next_set ^= 1;
    InterlockedExchange64(&busy_since, qpc());
    InterlockedExchange(&busy, 1);
    SetEvent(job_wake);
    if (!late) measure(older, slot, fresh);
    ReleaseSRWLockExclusive(&gl.l);
}

void (*video_hook)(int, int, int);
int video_tune;
// ---- benchmark samples ----
enum { BENCH_MAX = 1024 };
static struct { float ready, gen, made; } bench_sample[BENCH_MAX];
static volatile LONG bench_on, bench_n;
void video_bench(bool on) { if (on) InterlockedExchange(&bench_n, 0); InterlockedExchange(&bench_on, on); }
void video_bench_read(std::vector<float> &ready, std::vector<float> &gen, std::vector<float> &made)
{
    for (LONG i = 0; i < bench_n && i < BENCH_MAX; i++)
    {
        ready.push_back(bench_sample[i].ready);
        gen.push_back(bench_sample[i].gen);
        made.push_back(bench_sample[i].made);
    }
}
IDXGIAdapter1 *video_adapter() { return adapter; }
static volatile LONG present_lost;
bool video_lost() { return present_lost || (dev && dev->GetDeviceRemovedReason() != S_OK); }
void video_test_lost() { InterlockedExchange(&present_lost, 1); }
double video_stuck_seconds() { return busy && made_with_engine > 5 ? ms_of(qpc() - busy_since) / 1000.0 : 0; }
void video_engine_restart()
{
    InterlockedExchange(&engine_broken, 1);
    SetEvent(setup_wake);
}

static float phase_now = 0.5f; // where the last made picture lies (DLSS 5 blends the originals with it)
// ---- worker ----
// later: not waited for here; the mark to wait for (DLSS 5 follows on the same queue and waits once for both, nr_finish)
static bool compose(int target, int made, int older, int original, UINT64 *later = nullptr)
{
    // 12-04: text protection broke the picture beside the letters with NVIDIA VFG (user, live GTA6; not HUD protection).
    // Inside a text block a made pixel was held between the colours of the two originals at the same place. That fits
    // models that blend (RIFE smears strokes: unreadable without it), not ones that follow the motion: where the picture
    // behind the letters moves, the right colour is a moved one. So: 1 = held per pixel (RIFE, FSR), 0 = only the strokes
    // come from the originals (VFG, DLSS FG), 2 = held within the colours around (5x5, every second pixel). PKAPP_TEXT_CLAMP: test.
    // 12-04 night (replay of the user's subtitle scene, all six models): the hold mode hardly mattered (blocks beside subtitles that
    // match neither original 12.4-13.1% in every mode, 8.4% off; elsewhere 5.4% against 0.75%). The cause was the averaging of the
    // two originals "near a stroke": text blocks also wake on still, sharp parts of a game (bushes, a standing figure: 15-50% of the
    // time), and a pixel that moved up to 36 levels was averaged there: a double picture. Averaged now only where the pixel did not
    // move (6 levels): offline on the VFG recording 8.6% / 0.82% (off 8.4% / 0.75%), strokes still from the originals.
    const int fam = engine_family();
    static const int clamp_test = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_TEXT_CLAMP", v, 8) ? _wtoi(v) : -1; }();
    // 12-04 night, with the averaging fixed: hold mode 1 still broke the picture around (RIFE 4.6 10.8% / 3.74% against 7.87 / 0.84
    // off), mode 0 was better than off in every measure (RIFE 4.6 7.72 / 0.82, strokes 1.80 against 2.08; lite and FSR 3 alike).
    // Mode 0 for every model now.
    (void)fam;
    const unsigned clamp_mode = clamp_test >= 0 ? (unsigned)clamp_test : 0u;
    bool hud = tune.hud && hud_sources >= 31, text = text_still() && text_pairs >= 1;
    bool fix = repair_on() && extra_both_ready();
    const bool ov = ov_mode() && ov_pairs >= 1 && o_w.s;
    const bool drag = rf_now && rf_s && (hud || text || ov);
    const bool tight = src_ms > 0 && src_ms / std::max(2, (int)mult_now) < 5.0; // 60 -> 240 fps: no time to spare (227 against 231 pictures a second)
    const bool even = tune.even_detail && !tune.sharpen_made && !tight && cs_detail && cs_gain && det_gain.u && older >= 0 && older < INPUTS && original >= 0 && original < INPUTS;
    if (!hud && !text && !fix && !ov && !pop_rule && !even) return false;
    AcquireSRWLockExclusive(&gl.l);
    D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
    ID3D11ShaderResourceView *fm = nullptr, *fw = nullptr;
    // 12-11 (user: "얼굴·움직임 보정 켜면 랙 걸리고 덜 부드러워져"): the repair judged and drew every made picture as if it lay half
    // way between the originals; at 3x and 4x the pictures at 1/4 and 3/4 were "wrong" in large parts and got the half-way picture:
    // they jumped back and forth. Now at the place of the made picture. PKAPP_REPAIR_HALF=1: before.
    static const bool half = [] { wchar_t v[4]; return GetEnvironmentVariableW(L"PKAPP_REPAIR_HALF", v, 4) && v[0] == L'1'; }();
    const float at = half ? 0.5f : std::min(0.95f, std::max(0.05f, phase_now));
    if (fix) { extra_repair(ctx, srvTex[older], srvTex[original], srvTex[made], fam == FAMILY_AMDFG || fam == FAMILY_FSR3, at); extra_repair_views(&fm, &fw); }
    ID3D11ShaderResourceView *s[8] = {srvTex[made], srvTex[original], s_map, t_bits[text_turn].s, nullptr, nullptr, srvTex[older], t_block.s}, *none[10] = {}, *s2[2] = {fm, fw};
    // 12-24 (user: icons of the map shimmer): where the originals differ much an icon moved, and the mean of both is a double one. The motion
    // of VFG and the HUD layer know better there. PKAPP_OV_FAR: tests
    static const float ov_far = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_OV_FAR", v, 8) ? (float)_wtof(v) : 0.14f; }();
    // 12-24: the repair of faces and movement mixed the two originals where an icon of the map went its way: a double icon (in 1.1.8 too). PKAPP_FIX_HUD=1: before
    static const bool fix_hud = [] { wchar_t v[4]; return !(GetEnvironmentVariableW(L"PKAPP_FIX_HUD", v, 4) && v[0] != L'1'); }(); // 12-24: a map that turns at once was worse without it: only a test, 0: spare
    static const bool fix_show = [] { wchar_t v[4]; return GetEnvironmentVariableW(L"PKAPP_FIX_HUD", v, 4) && v[0] == L'2'; }();
    ID3D11ShaderResourceView *hm[2] = {};
    const bool spare = fix && !fix_hud && fam == FAMILY_VFG && hudlayer_pair(ids[older], original, ids[original]) && (hm[0] = hudlayer_mask(older)) && (hm[1] = hudlayer_mask(original));
    static const bool ov_again = [] { wchar_t v[4]; return !(GetEnvironmentVariableW(L"PKAPP_OV_AGAIN", v, 4) && v[0] == L'0'); }();
    struct { UINT hud, text, fix, clamp; float w, h, pad2[2], fx[4], pop[4], opt[4]; } flags = {hud, text, fix, clamp_mode, (float)W, (float)H, {ov ? (float)ov_mode() : 0.f, ov_agree() ? 1.f : 0.f}, {at, fam == FAMILY_VFG && hudlayer_pair(ids[older], original, ids[original]) ? ov_far : 0.3f, spare ? fix_show ? 2.f : 1.f : 0.f, even ? 1.f : 0.f}, {(float)pop_box[0], (float)pop_box[1], (float)pop_box[2], (float)pop_box[3]}, {pop_rule ? 1.f : 0.f, std::max(2.f, 2.5f * W / 960), drag ? 1.f : 0.f, rife_protect_mode() == 2 ? 1.f : 0.f}};
    ID3D11Buffer *cb[2] = {cb_text, cb_flags};
    ctx->UpdateSubresource(cb_flags, 0, nullptr, &flags, 0, 0);
    if (even)
    {
        const UINT gx = ((UINT)(W + 15) / 16 + 7) / 8, gy = ((UINT)(H + 15) / 16 + 7) / 8;
        ID3D11ShaderResourceView *no3[3] = {};
        ID3D11UnorderedAccessView *nou = nullptr;
        ctx->CSSetShader(cs_detail, nullptr, 0);
        auto look = [&](int t, Map &m) {
            ctx->CSSetShaderResources(0, 1, &srvTex[t]);
            ctx->CSSetUnorderedAccessViews(0, 1, &m.u, nullptr);
            ctx->Dispatch(gx, gy, 1);
        };
        for (int t : {older, original}) if (det_id[t] != ids[t] || !ids[t]) { look(t, det[t]); det_id[t] = ids[t]; }
        look(made, det_made);
        ctx->CSSetUnorderedAccessViews(0, 1, &nou, nullptr);
        ID3D11ShaderResourceView *three[3] = {det[older].s, det[original].s, det_made.s};
        ctx->CSSetShader(cs_gain, nullptr, 0);
        ctx->CSSetConstantBuffers(2, 1, &cb_flags);
        ctx->CSSetShaderResources(0, 3, three);
        ctx->CSSetUnorderedAccessViews(0, 1, &det_gain.u, nullptr);
        ctx->Dispatch(gx, gy, 1);
        ctx->CSSetUnorderedAccessViews(0, 1, &nou, nullptr);
        ctx->CSSetShaderResources(0, 3, no3);
        ctx->PSSetShaderResources(16, 1, &det_gain.s);
    }
    ctx->PSSetConstantBuffers(1, 2, cb);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_hud, nullptr, 0);
    ctx->PSSetShader(ps_compose, nullptr, 0);
    ctx->PSSetShaderResources(2, 8, s);
    ctx->PSSetShaderResources(10, 2, s2);
    if (ov) ctx->PSSetShaderResources(12, 1, &o_w.s);
    if (drag) ctx->PSSetShaderResources(13, 1, &rf_s);
    if (spare) ctx->PSSetShaderResources(14, 2, hm);
    ctx->PSSetSamplers(0, 1, &linear);
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetRenderTargets(1, &rtv[target], nullptr);
    ctx->Draw(3, 0);
    ID3D11RenderTargetView *nort = nullptr;
    ctx->OMSetRenderTargets(1, &nort, nullptr);
    ctx->PSSetShaderResources(2, 10, none);
    if (ov) ctx->PSSetShaderResources(12, 1, none);
    if (drag) ctx->PSSetShaderResources(13, 1, none);
    if (spare) ctx->PSSetShaderResources(14, 2, none);
    if (even) ctx->PSSetShaderResources(16, 1, none);
    if (ov_again && fam == FAMILY_VFG) hudlayer_paste(ctx, rtv[target], older, ids[older], original, ids[original], srvTex[older], srvTex[original], at, true); // the icons that move, whole again
    if (tune.nr_split && tune.nr_order == 1 && nr_wanted() && have_nr) split_line(target);
    UINT64 mark = gpu_mark();
    ReleaseSRWLockExclusive(&gl.l);
    if (later && mark) { *later = mark; return true; }
    LONGLONG w0 = qpc();
    bool done = gpu_wait(mark);
    debug_wait(0, ms_of(qpc() - w0));
    return done;
}
static bool copy_texture(int target, int from)
{
    AcquireSRWLockExclusive(&gl.l);
    ctx->CopyResource(tex[target], tex[from]);
    UINT64 mark = gpu_mark();
    ReleaseSRWLockExclusive(&gl.l);
    return gpu_wait(mark);
}
static void lead(double made)
{
    lead_ms = 0.9 * lead_ms + 0.1 * (made + tune.margin_x10 / 10.0);
    lead_ms = std::min(std::max(lead_ms, tune.early > 1 ? -6.0 : tune.early ? 0.3 : 1.0), std::max(10.0, 0.8 * src_ms));
}
// 3070 test build (12-01): pictures go out without waiting for a refresh only with sync "Off", or with "VRR" while the monitor
// really follows this program (vrr_state 2; -1: not an NVIDIA card, unknown, as before). "VRR" with the monitor's VRR off or
// following the desktop (0, 1) only tore the picture and lost 5-8 of 60 pictures a second on a 60 Hz monitor: V-Sync then.
// 12-02: "auto" is always without waiting, tearing allowed (when the system can). It switched with the variable refresh state of the
// window (NVIDIA: 2 working, 1 the monitor can but follows the desktop), which changes with focus and windows over it: on the 5080
// PC 5 switches in 50 s. Each switch turned G-SYNC on or off (a step in brightness: the flicker the user still saw with even
// spacing), and the "newest at each refresh" half showed 120 pictures on a fixed 160 Hz as 6.25 / 12.5 ms (less smooth).
// 12-02: "VRR" (1) too: it switched to V-Sync whenever the state read 1 (Windows composing the picture for a while: 6.98-20.19 s in
// a live test), a second change of the picture's timing on top of G-SYNC stopping.
static bool free_run() { return num.tearing && (tune.sync == 1 || tune.sync == 2 || tune.sync == 3); }
// 1.0.5: with variable refresh the monitor follows every picture, and its brightness follows how long each refresh lasts: pictures
// spaced unevenly (a made one for 20-25% of the interval, the original for the rest) make the whole screen pulse (5080 PC, 4x,
// 20%: refreshes 6.2-14.7 ms). "auto" with even rhythm keeps every refresh the same. Without the tearing flag (an old system)
// "auto" shows the newest picture at each refresh of the monitor's own rate.
static bool newest_only() { return tune.sync == 3 && !free_run(); }
// 1.0.5 (12-02 night sweep): DLSS FG, AMD FG and FSR 3 make only the middle moment (0.5). "Latency first" showed it just before the
// original (20% of the interval) as if it were a later moment: the motion went forward and back every pair (replay of a PS5 recording,
// 2x: 1788 of 1800 steps off by over 4 ms, p95 18 ms; VFG, which makes any moment: 19). These show every picture evenly.
static bool middle_only() { const int f = engine_family(); return f == FAMILY_DLSSG || f == FAMILY_AMDFG || f == FAMILY_FSR3; }
// 1.1.2 (12-04, overlay over a 60 fps test game, click to screen): "even" made RIFE 4.6 42 ms and 86 shown fps, "latency first" 20 ms
// and 120 (VFG 31 / 26 ms). Over a PC game the latency counts most: there the rhythm is always "latency first".
// 12-11 (user, test): PKAPP_OVERLAY_EVEN=1 keeps the chosen "even" rhythm over a game too (15 fps game 4x: even 185 ms / pace sd
// 2.1 ms, latency first 127 ms / sd 17.3; 30 fps: 105 / 1.3 against 93-96 / 3.7). Off: latency first over a game, as before.
bool video_overlay_even() { static const bool r = [] { wchar_t e[4]; const bool on = GetEnvironmentVariableW(L"PKAPP_OVERLAY_EVEN", e, 4) && e[0] == L'1'; if (on) logf("present: even rhythm over a game too (PKAPP_OVERLAY_EVEN=1)"); return on; }(); return r; }
static bool pace_even() { return tune.pace == 1 && (!overlay_active() || video_overlay_even()); }
static bool even_mode() { return pace_even() || middle_only(); }
static volatile bool multi2_off; // 12-03: no memory for the 2x pictures of a long pair
static bool multi2_family(int f) { return f == FAMILY_VFG || f == FAMILY_RIFE; }
static bool multi2_wanted() { static const bool off = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_TWO", e, 4) && e[0] == L'0'; }(); return !off && !multi2_off && multi2_family(engine_family()); } // PKAPP_TWO=0: tests
// 1.0.4 (12-02 evening): game time. A game below 30 fps reaches the card 33 and 50 ms apart (2 and 3 scans of 60 Hz). Spread over
// the average interval, the pictures of a 50 ms pair showed 37 ms of the game in 50 ms and the next pairs caught up: the motion
// jumped by up to 4.5 ms (judder, measured against the game's moments) and felt laggy. Here every pair is shown over its own time:
// the made picture i of a pair at (arrival of the original before + i / m of the pair's time) + D, the same D for all, so each
// picture appears exactly as long after the game's moment as every other. D is what the latest pair needed (its first made picture
// ready), and comes down only slowly (0.25 ms a pair) so the motion never speeds up visibly. PKAPP_CT=0: as before (tests).
static LONGLONG ct_prev;  // arrival of the original before (the start of the pair), on the card's clock below
// 1.0.4: the card's clock. Live, the arrival of a picture moves by 1-2 ms around the card's own 60 Hz (driver and USB/PCIe timing);
// placed by it, those moves went straight into the refreshes (PresentMon: 7.5-9.2 ms 91% -> 77%). The card sends a picture every
// scan, so its arrivals sit on an even grid: a slow loop follows that grid (its start and its period) and a picture counts at the
// nearest grid point. Far off (more than 0.4 scan: the card restarted, the format changed): the grid starts again from it.
static LONGLONG on_card_clock(LONGLONG t)
{
    static double origin = 0, period = 0;
    const double nominal = (double)qpc_freq / (fmt.fps > 10 ? fmt.fps : 60.0);
    if (period <= 0 || std::fabs(period - nominal) > 0.01 * nominal) { period = nominal; origin = (double)t; return t; }
    const double n = std::floor(((double)t - origin) / period + 0.5), grid = origin + n * period, err = (double)t - grid;
    if (n < 0 || std::fabs(err) > 0.4 * period || n > 1e7) { origin = (double)t; return t; }
    origin += 0.05 * err;                        // the phase follows slowly
    if (n > 0) period += 0.002 * err / std::min(n, 50.0); // and the period (59.94 vs 60 Hz)
    return (LONGLONG)(grid + 0.05 * err);
}
static LONGLONG ct_cur;   // this pair's original on the card's clock
static volatile double ct_step_ms; // the pictures' step on game time (the presenter keeps it while the game is late), 0: not on game time
static volatile LONGLONG ct_expect; // when the next pair's first picture is due if the game is on time
static double ct_d = 0;   // ms from the game's moment to the screen
// 1.0.5 (12-02 night): D was set by the first made picture alone. The later ones of a pair (made one by one, each after a flip gap)
// came too late at the low D and were left out: live 120 -> 90 fps with the originals at a steady 30, and D never rose for it.
// How late the latest picture of the last pairs came is added to what a pair needs.
static double ct_extra = 0, ct_late = 0; static bool ct_lone = false; static bool ct_lost = false; // this pair left pictures out
static int ct_mode() { static int v = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_CT", e, 4) ? e[0] - L'0' : 2; }(); return v; } // tests: 0 off, 1 game time, 2 + count
static bool game_time_on(const Job &j)
{
    if (!ct_mode() || !even_mode() || !ct_prev || j.m < 2) return false;
    ct_cur = on_card_clock(j.arrival);
    if (ct_cur <= ct_prev) return false;
    const double pair = ms_of(ct_cur - ct_prev);
    // 12-03 (3070, Switch): a game between 30 and 60 (35 fps: pairs of one and two scans mixed) was taken for a 60 fps game, the
    // pairs of one scan fell out of game time and back in, D started over every few pairs (replay 35 fps, 2x: 11.6 fps shown, 3100
    // dropped, latency 100 ms). Game time is made for a steady rate (30, 25-29, 60); with one-scan pairs among longer ones it stays
    // off (the old timing, as before 1.0.4) until they are gone again.
    const double scan = 1000.0 / (fmt.fps > 10 ? fmt.fps : 60.0);
    static double short_share = 0;
    static bool mixed = false;
    const bool slow = src_ms > 1.3 * scan; // the game is not at the card's own rate
    // 12-30 (20 minute run at 30 fps, 4x with DLSS 5): three pictures that came one scan late, each followed by a pair of one scan
    // (3 + 1 scans where 2 + 2 were due), were taken for a game between 30 and 60: game time off for 1.5 s, 96 fps shown. A short
    // pair right after a long one is the same steady game catching up: not counted, and it stays on game time with the pictures
    // that fit (two for 4x), so D does not start over. PKAPP_CATCHUP=0: as before.
    static const bool catch_on = [] { wchar_t e[4]; return !(GetEnvironmentVariableW(L"PKAPP_CATCHUP", e, 4) && e[0] == L'0'); }();
    static double owed = 0; // how much longer than usual the pair before was, not yet caught up
    const double usual = scan * std::max(1.0, std::floor(src_ms / scan + 0.25));
    const bool catching = catch_on && slow && usual > 1.5 * scan && pair < 1.5 * scan && owed > 0.5 * scan;
    owed = std::min(2.0 * scan, std::max(0.0, pair > usual + 0.5 * scan ? pair - usual : catching ? owed - (usual - pair) : 0.0));
    short_share = 0.95 * short_share + 0.05 * (pair < 1.5 * scan && !catching ? 1.0 : 0.0);
    if (!mixed && slow && short_share > 0.1) { mixed = true; logf("gametime: off (pairs of %.0f fps among slower ones)", fmt.fps); }
    else if (mixed && (!slow || short_share < 0.03)) { mixed = false; logf("gametime: on again"); }
    if (mixed) return false;
    if (catching) return true;
    return pair >= 0.6 * src_ms && pair <= 2.6 * src_ms;
}
// 1.0.4: shown over its own time, a 50 ms pair of 4x had its 4 pictures 12.5 ms apart and a 33 ms pair 8.3 ms: with G-SYNC the
// refreshes changed length from pair to pair. The capture card brings the game every 16.7 ms (60 Hz), so pairs are 2, 3 or 4 scans
// long: with 4x the pictures are kept a half scan apart (8.3 ms) and a pair gets as many as fit (33 ms: 4, 50 ms: 6, made 3 and 5).
// The screen then changes every 8.3 ms whatever the game does, and every picture still shows its own moment of the game.
// Live (PS5 GTA 6 at "30"), a single pair of 3 scans now and then raised D to 43 ms for the 2 s it took to come down (latency 27 -> 34 ms
// for one missed game frame). Shown on the old timing instead, such a pair made the motion jump by up to 14 ms (replay at 29 fps:
// 8 jumps over 4 ms in 2 s): the "laggy" feel when the game drops a little. So it stays on game time, and D comes back fast
// (1 ms a pair: 0.5 s after one missed frame, the motion 3% faster meanwhile) unless the game really runs below 30 (about one pair
// in seven long: then 0.25 ms a pair, so D does not go up and down).
static bool ct_below, ct_longer; // the game runs below its usual rate; this pair is longer than the usual one
static int game_count(const Job &j)
{
    if (!game_time_on(j)) { ct_d = 0; ct_step_ms = 0; return 0; }
    const double fps = fmt.fps > 10 ? fmt.fps : 60.0, scan = 1000.0 / fps;
    const double base = scan * std::max(1.0, std::floor(src_ms / scan + 0.25)); // the usual pair (2 scans at 25-30 fps)
    const double pair = ms_of(ct_cur - ct_prev);
    static double long_share = 0; // of the last pairs, how many were longer than the usual one
    const bool longer = pair > base + 0.5 * scan;
    // 3070 13차 (1080p 60 fps, FSR 3 / AMD FSR FG): the same exe ran at 119 or at 59.5 fps. In the slow runs the engine was late
    // once at the start, originals were skipped by us, the pairs between the ones we kept were two scans long and taken for a game
    // below its rate: D came down 0.25 ms a pair instead of 1, stayed at 36 ms (3 -> 5 refreshes) and kept the pictures late, which
    // kept skipping originals. A pair that is long because we skipped an original is not the game's doing: not counted here.
    static LONG64 skip_seen = 0;
    const bool ours = num.skipped != skip_seen;
    skip_seen = num.skipped;
    static const bool skip_counts = GetEnvironmentVariableW(L"PKAPP_SKIP_BELOW", nullptr, 0) != 0; // tests: as before
    long_share = 0.95 * long_share + 0.05 * (longer && (!ours || skip_counts) ? 1.0 : 0.0);
    // 3070 14차 (117c): with our skips out of "below" they still counted as the game missing frames ("often" below): D came down
    // 0.05 ms a pair (VFG 60 fps: 77 -> 11 ms in 26 s; FSR 3 / AMD slow runs stayed at 36 with below 0). Not the game's either.
    ct_longer = longer && (!ours || skip_counts);
    ct_below = long_share > 0.12;
    if (pair > 3.5 * scan && !ct_below) return 0; // a hitch (4 scans or more) on its own: the old timing, D stays
    // night sweep: 3x too (replay at 25 fps: a 50 ms pair had its 3 pictures 16.7 ms apart, the 33 ms ones 11.1: refreshes even 19%).
    // 50 ms is 4.5 steps of 11.1: 5 pictures 10 ms apart.
    // 12-03: 2x too, where the engine makes a picture at any moment (VFG, RIFE) and the 3x/4x pictures are there (have_multi):
    // replay at 25-29 fps, a 50 ms pair had one picture in its middle (25 ms steps among 16.7 ones); now two, 16.7 ms apart.
    // 12-03: only for a game around 30 (pairs of two scans): with the usual pair taken for one scan (35 fps) a 33 ms pair of 2x got 4.
    const bool two_ok = j.m == 2 && !bench_running /* 12-28: a 2x row of the benchmark is one picture a pair; with two its time doubled now and then (RIFE lite 4.8 / 8.4 ms) */ && have_multi && engine_multi && multi2_wanted() && base > 1.5 * scan;
    { static int said; if (j.m == 2 && pair > 45 && said < 4) { said++; logf("gametime: 2x long pair %.1f: multi %d/%d wanted %d off %d family %d src %.1f", pair, (int)have_multi, (int)engine_multi, (int)multi2_wanted(), (int)multi2_off, engine_family(), src_ms); } }
    if (ct_mode() < 2 || (j.m != 4 && j.m != 3 && !two_ok) || engine_family() == FAMILY_DLSSG || scan > 20) return j.m; // DLSS FG makes only 1/m 2/m...
    // night sweep: DLSS 5 at full size with 4x (and size 2 with 5 layers) did not keep up: pictures were left out at random
    // (120 -> 30-118 fps, judder p95 34-48 ms). A guess from the measured times was too careful (60 fps where 118 worked), so this
    // follows what really happens: pairs that lost pictures (left out by the worker, dropped by the presenter, originals skipped;
    // not for a missed game frame) bring the count down by one, every pair the same (3 in 33 ms: an even 90 fps); after 10 s
    // without a loss it tries one more (after a failed try, twice as long).
    static double bad = 0; static int cap = 99, last_k = 4; static LONGLONG hold = 0, lost_seen = 0, tried_at = 0; static double wait_s = 10;
    {
        // 12-11 (user: "창 모드에서 버려지는 장면을 성능 부족으로 세지 않게"): pictures the presenter drops while Windows composes the
        // window (the home's small preview: 910 dropped, the card at 63%) are not the card's fault; only originals skipped and
        // pictures left out by the worker count then.
        static LONGLONG drop_seen;
        const LONGLONG drop_now = (LONGLONG)num.dropped;
        if (num.composed == 1) lost_seen += drop_now - drop_seen;
        drop_seen = drop_now;
        const LONGLONG t = qpc(), lost_now = drop_now + (LONGLONG)num.skipped;
        if (lost_now != lost_seen) { lost_seen = lost_now; ct_lost = true; }
        bad = 0.9 * bad + 0.1 * (ct_lost && !ct_lone ? 1.0 : 0.0);
        ct_lost = false;
        // only with DLSS 5 (the passes that overload the card): with V-Sync a few losses in a row brought 4x to 90 fps for 10 s
        // 12-11 (user): no more bringing the count down by itself (a few losses in window mode kept 4x at 60 fps for minutes);
        // it says so in words instead ("생성 성능 부족"). PKAPP_CT_CAP=1: as before.
        static const bool cap_old = GetEnvironmentVariableW(L"PKAPP_CT_CAP", nullptr, 0) != 0;
        { static bool short_on; short_on = bad > 0.3 || (short_on && bad > 0.03); if (short_on) InterlockedExchange(&num.gen_short, (LONG)(GetTickCount64() / 100) | 1); } // seen by the window for 2 s
        if (cap_old && bad > 0.3 && nr_wanted() && std::min(last_k, cap) > 2) { static LONGLONG failed_at = 0; const bool retry = tried_at && t - tried_at < ticks_of(10000.0); const bool long_ok = !failed_at || t - failed_at > ticks_of(120000.0); failed_at = t; cap = std::min(last_k, cap) - 1; bad = 0; wait_s = retry ? std::min(80.0, wait_s * 2) : long_ok ? 10 : wait_s; /* a loss soon after a try (or within 2 min of the last one): wait longer */ hold = t + ticks_of(wait_s * 1000.0); logf("gametime: %d pictures a pair (losing pictures)", cap); }
        else if (cap < 99 && t > hold && bad < 0.02) { cap++; tried_at = t; hold = t + ticks_of(4000.0); logf("gametime: trying %d pictures a pair", cap); if (cap > MSET + 1) cap = 99; }
    }
    const double half = base / j.m;
    int k = (int)std::lround(pair / half);
    if (k < 2 || k > MSET + 1 || std::fabs(pair - k * half) > (j.m == 3 ? 0.55 : 0.3) * half) k = j.m;
    if (j.m == 2 && k > 3) k = 3; // 12-03: 2x makes at most two pictures (a 50 ms pair)
    else
    {
        // no more pictures than the card makes in time: each one costs the engine and, with DLSS 5, its pass (replay 25 fps with DLSS 5:
        // five pictures for a 50 ms pair did not keep up, latency 60-75 ms). Fewer pictures: the pair's steps are a bit longer.
        const double each = engine_ms + (nr_wanted() ? nr_ms() + 1.0 : 0.0) + 0.8;
        while (k > j.m && (k - 1) * each > 0.6 * pair) --k;
    }
    if (k > cap) k = cap;
    last_k = k;
    return k;
}
// 12-07 night (user's sample at 15 fps, VFG 2x, every picture logged): 13 of 408 pairs had no made picture. The original came
// 6-16 ms later than game time expected, the made picture's moment had passed, and it was left out: the original before stood
// twice as long (75 ms), and in a fast turn the picture jumped (the biggest errors against the real frames, where the user saw
// "big mistakes"). At 2x there is only that one picture: it now goes out at once, late, if the original after it is still far
// enough off (a third of the step, at least 4 ms); the original keeps its moment. PKAPP_LATE_SHOW=0: left out as before.
static bool late_show(LONGLONG orig, LONGLONG step, LONGLONG now)
{
    static const int on = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_LATE_SHOW", e, 4) ? e[0] - L'0' : 1; }();
    return on && orig - now > std::max(ticks_of(4.0), step / 3);
}
static void game_time(const Job &j, int mk, LONGLONG now, LONGLONG last_due, LONGLONG &first, LONGLONG &step, bool &skip)
{
    const double pair = ms_of(ct_cur - ct_prev), part = pair / mk;
    // night sweep: one late picture (10 ms) raised D by all of it for 8 s (latency 27 -> 35-42 ms). Up by 1.5 ms a pair at most (a
    // lateness that stays builds up within a few pairs), down by 0.2 ms a pair.
    if (!ct_lone) ct_extra = std::min(12.0, std::max(ct_extra - 0.2, std::min(ct_late, ct_extra + 1.5)));
    ct_late = 0;
    const double need = ms_of(now - ct_prev) - part + 0.4 + ct_extra; // the first made picture is ready now (+ the later ones' margin)
    // One missed game frame on its own (replay at 29 fps): raising D for it still showed the gap once (the frame came late) and then
    // kept the latency up for a while. D stays; the pictures of that pair that can no longer be on time are left out, the rest
    // go out at their moments: the one unavoidable gap, without a catch-up after it.
    // D goes on from what the original before was really given (it may have been later, after a pair on the old timing); else
    // a later start was carried from pair to pair for good (replay at 29 fps: 35 ms where 26.5 was meant)
    const double was = last_due && last_due > ct_prev ? ms_of(last_due - ct_prev) : 0, from = std::max(ct_d, was);
    static const int lone_mode = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_LONE", e, 4) ? e[0] - L'0' : 0; }(); // tests
    // night sweep (replay at 25 fps): below 30 a single odd pair (an original skipped: 83 ms; a made picture 13 ms late) raised D
    // 43 -> 67 ms, and below 30 D comes down 0.25 ms a pair: 6 s of 60 ms latency. Such a jump on its own is treated as above
    // (the late pictures left out, D stays); a second one within 8 pairs means the game really got slower: D goes up.
    static int since_jump = 99;
    since_jump++;
    // At 30 too (replay at 29 fps, 2x with DLSS 5: one slow pass raised D 22 -> 55 ms, the motion judder p95 18 ms for 2 s).
    const bool jump = from > 0 && need > from + 6.0 && since_jump > 8;
    if (from > 0 && need > from + 6.0) since_jump = 0;
    // night sweep: a game that misses frames often (2 within 8 s) keeps D up for a whole missed frame until 8 s after the last
    // miss. Each miss had shown a 25-37 ms stop and a jump (the "laggy" feel where the game drops): PS5 recording, 13 misses in 15 s:
    // gaps over twice the step 12 -> 2, latency there 26.6 -> 44 ms (where the game does not miss: 26.5 as before).
    // PKAPP_MISS = seconds (0: off). 1.0.4 (12-03): 8 -> 4 s. Replays, VFG 2x / 4x: real PS5 timings (misses now and then) 36.2 -> 29.2 /
    // 47.2 -> 40.0 ms, a 28 fps game 33.7 -> 33.4 / 46.5 -> 44.6 ms with as few stops. 2 s and off broke 4x of the 28 fps game
    // (115-117 skipped, p95 22-28 ms).
    static const double miss_win = [] { wchar_t e[16]; return GetEnvironmentVariableW(L"PKAPP_MISS", e, 16) ? _wtof(e) : 4.0; }();
    static LONGLONG last_miss = 0, miss_before = 0;
    if (miss_win > 0 && ct_longer) { miss_before = last_miss; last_miss = now; }
    // (not below 30: there every other pair is long, D is set for it already, and with this it only went up: 25 fps with DLSS 5 47 -> 68 ms)
    const bool often = miss_win > 0 && !ct_below && miss_before && last_miss - miss_before < ticks_of(miss_win * 1000.0) && now - last_miss < ticks_of(miss_win * 1000.0);
    const bool lone = lone_mode == 0 && !(often && ct_longer) && ((ct_longer && !ct_below) || jump) && from > 0 && need > from + 2.0;
    ct_lone = lone;
    { static int on = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) ? 1 : 0; static LONGLONG said; static int every = GetEnvironmentVariableW(L"PKAPP_GTLOG", nullptr, 0) ? 1 : 0; if (on && (every || ms_of(now - said) > 2000)) { said = now; logf("gametime: pair %.1f mk %d need %.1f D %.1f extra %.1f below %d lone %d made %.1f", pair, mk, need, ct_d, ct_extra, (int)ct_below, (int)lone, ms_of(now - j.arrival)); } }
    ct_d = lone ? from : need > from ? need : std::max(need, from - (often ? 0.05 : ct_below ? 0.25 : lone_mode == 3 ? 2.0 : lone_mode == 4 ? 0.5 : 1.0));
    // 12-12 (user: "DLSS 5 끄면 더 좋아야 하는데 반대야"): 4K 30 fps VFG 4x, the first made picture (VFG high in the middle) was ready
    // 13-23 ms after the original. D came down 1 ms a pair to the quick ones, and every slow one then was a "jump" (6 ms over D):
    // D stayed, the pictures of that pair that were late were left out (12 pairs in 18 s with one made picture: a 25 ms stop). With
    // DLSS 5 its pass made D longer and that did not happen (long gaps 5 instead of 32). D now comes down no lower than the slow
    // tenth of the last 32 pairs needed. PKAPP_CT_TAIL=0: as before.
    {
        static const bool tail = [] { wchar_t e[4] = {}; return !(GetEnvironmentVariableW(L"PKAPP_CT_TAIL", e, 4) && e[0] == L'0'); }();
        static double needs[32]; static int nn, at;
        if (tail)
        {
            needs[at] = need; at = (at + 1) % 32; if (nn < 32) nn++;
            if (nn >= 8 && !lone && ct_d < need + 1e9)
            {
                double v[32]; for (int i = 0; i < nn; i++) v[i] = needs[i];
                std::sort(v, v + nn);
                const double slow = v[std::min(nn - 1, nn * 9 / 10)];
                if (ct_d < slow && slow < from + 6.0) ct_d = std::max(ct_d, std::min(slow, from + 1.5)); // up as a lateness would, 1.5 ms a pair at most
            }
        }
    }
    first = ct_prev + ticks_of(part + ct_d);
    step = ticks_of(part);
    // A change of D is spread over the pair's pictures (live: D 1 ms lower at once made the first picture of every pair 7.3 ms after
    // the original, refreshes 7.3 / 8.3 ms with G-SYNC): from the original before to this one in equal steps
    if (!lone && was > 0)
    {
        const LONGLONG end = ct_cur + ticks_of(ct_d), each = (end - last_due) / mk;
        if (each > ticks_of(0.7 * part) && each < ticks_of(1.5 * part)) { step = each; first = last_due + each; }
    }
    if (!lone) first = std::max(first, now); // lone: the late ones are left out (worker)
    ct_step_ms = ms_of(step);
    skip = false;
} // frame rhythm "even" (its own setting, with any display sync)
static LONG share_now() { return even_mode() ? 50 : tune.share; } // % of an interval a made picture stays
// 1.0.5: in even mode the pictures of one original follow the last original by exactly one step, one timeline over the originals
// (each original's own arrival + lead carried its arrival jitter into the spacing: refreshes 6.8-11.2 ms where 8.3 was meant).
// A game that misses its 30 fps arrives 2 and 3 scans apart (25 fps: 33 and 50 ms); placed by its arrival, the original then stayed
// up to 32 ms (replay 25 fps 4x: presents p95 31.8 ms). On the timeline an original that comes early waits for its place, up to one
// scan of the card (16.7 ms, the most a 2/3 cadence is off), so the steps stay even. Not ready by its place, or the source paused
// (more than half a step later than the place): the timeline starts again from this original. Far behind what is wanted: caught up
// half a step at a time.
static LONGLONG on_timeline(LONGLONG at, LONGLONG step, LONGLONG now, LONGLONG last)
{
    if (!even_mode() || !last || step <= 0) return at;
    LONGLONG next = last + step;
    if (next < now || at - next > step / 2) return at;
    if (next - at > ticks_of(17.0)) return std::max(at, next - step / 2);
    // earlier than its place: it waits, but the timeline moves 0.5 ms closer each time, so the wait shrinks back to what the late
    // ones need (a late one moves it out again at once): the latency stays near the latest arrivals, not at the 16.7 ms limit
    static double pull = [] { wchar_t v[16]; return GetEnvironmentVariableW(L"PKAPP_PULL", v, 16) ? _wtof(v) : 0.5; }(); // tests
    return std::max(at, next - std::min(next - at, ticks_of(pull)));
}
static bool no_line() { return free_run() || newest_only(); } // pictures do not wait in line: each one at least a refresh apart
// How long a made picture stays before the original follows. With variable refresh or sync off, 20% is enough in 30 fps games
// as long as that is at least one refresh.
static double share_ms()
{
    double base = src_ms * 0.01 * share_now(), hz_ms = num.hz_mhz > 0 ? 1000000.0 / num.hz_mhz : 0;
    // V-Sync: the two pictures wait in line, the original takes the refresh right after the made one
    // (not in even mode: 12-02 live sweep, 2x with V-Sync showed the made picture one refresh and the original 27 ms, in every rhythm)
    if (!even_mode() && !no_line() && hz_ms > 0 && src_ms > 2.2 * hz_ms) return tune.queue > 1 ? 0.2 : 1.1 * hz_ms; // a queue of one: each waits for its own refresh
    // the monitor follows the pictures: two pictures closer than a refresh would leave part of the first one on the screen
    if (num.vrr == 2 && hz_ms > 0 && base < hz_ms + 0.1 && src_ms > 1.9 * hz_ms) return std::min(hz_ms + 0.1, src_ms * 0.5);
    if (share_now() <= 25 && src_ms > 25 && no_line() && num.hz_mhz > 0)
    {
        double refresh = 1000000.0 / num.hz_mhz, low = std::max(src_ms * 0.19, refresh + 0.1);
        if (low < base) base = low;
    }
    // without V-Sync a picture shown for less than a refresh may never be seen (composed) or only in part (variable refresh)
    if (no_line() && hz_ms > 0 && src_ms > 1.9 * hz_ms && base < hz_ms + 0.1) base = std::min(hz_ms + 0.1, src_ms * 0.5);
    return vrr_slot(base, 2); // 12-05
}
// Where between the two originals a made picture lies. Shown at even spacing that is i / m; but the pictures are shown closer
// together than that (the generated frame time), so a made picture shown `before` ms ahead of the original shows the moment
// `before` ms ahead of it. The motion then keeps one speed (with variable refresh every picture is shown at its own time).
// FSR 3, AMD FG and DLSS FG only make the middle.
// 1.0.5: a pair whose pictures differ much more than usual (a fast pan of a map, a quick camera turn): the motion is often not found
// there, and a made picture becomes both originals laid over each other. In the middle (0.5) that double picture is at its strongest,
// and with even spacing such pictures stay on screen 75% of the time (GTA 6 map, phone video of the 4x test build). For these pairs
// the made pictures of RIFE / VFG show moments closer to the newer original (0.25 0.5 0.75 -> 0.63 0.75 0.88): the timing stays even,
// the double picture fades. Only while such blends were really found (made_check, 2 s): a plain fast pan VFG follows well (300 px:
// 39.7 dB at 0.5), and moved moments there would only make the motion uneven. Hard: a sample difference over 26 (walking with the
// camera turning: 6-32, 22 typical; a cut: over 40), or 1.5 times the usual. 3x / 4x do not start early on a hard pair.
static bool hard_pair(double d) { return d > std::max(26.0, 1.5 * std::max(usual_change, 8.0)); }
static float steady_phase(const Job &j, float p)
{
    int f = engine_family();
    static int off = GetEnvironmentVariableW(L"PKAPP_NO_STEADY", nullptr, 0) ? 1 : 0; // tests: the phases as before
    static double force = [] { wchar_t v[16]; return GetEnvironmentVariableW(L"PKAPP_FORCE_PHASE", v, 16) ? _wtof(v) : 0.0; }(); // tests
    if (force > 0) return (float)force;
    // only hard pairs while blends are found. (12-02: doing it always, "balanced", had fewer pixels outside both originals - 9.4% at
    // 0.5, 7.7% at 0.75 - but the motion it made uneven showed the double pictures more strongly on the screen: removed)
    if (off || !pace_even() || !j.hard || qpc() > blend_until || (f != FAMILY_RIFE && f != FAMILY_VFG) || video_tune) return p;
    return 1.f - (1.f - p) * 0.5f;
}
static float phase_before(double before, float even)
{
    int f = engine_family();
    if ((f != FAMILY_RIFE && f != FAMILY_VFG) || src_ms <= 0 || video_tune) return even;
    return (float)std::min(0.95, std::max(0.05, 1.0 - before / src_ms));
}
static double refresh_ms() { return num.hz_mhz > 0 ? 1000000.0 / num.hz_mhz : 0; }
// 12-05 (user: "with G-SYNC on the screen flickers badly", latency first, now the recommendation for VFG and RIFE): with G-SYNC
// following this program every refresh lasts as long as its picture, and the panel's brightness follows that length. Latency first
// put the made pictures a refresh apart right before the original and left the original up for the rest (30 fps 4x at 160 Hz:
// 6.35, 6.35, 6.35, 14.3 ms): the whole screen pulsed 30 times a second. Now the interval is cut into equal slots, as many as fit
// at least a refresh apart (30 fps at 160 Hz: 5 of 6.67 ms); the made pictures take one slot each right before the original, as
// before, and the original is shown again at the start of each slot it stays (the again list): every refresh 6.67 ms, about the
// same latency. Where only m slots fit (60 fps 2x) that is even spacing. PKAPP_VRR_UNEVEN=1 (tests): as before.
static bool vrr_slots()
{
    static const bool off = GetEnvironmentVariableW(L"PKAPP_VRR_UNEVEN", nullptr, 0) > 0;
    return !off && !even_mode() && num.vrr == 2 && num.composed != 1 && (tune.sync == 1 || tune.sync == 3) && !video_tune && refresh_ms() > 0;
}
static volatile double slot_ms; // the slot in use (0: none), for the presenter
static double vrr_slot(double want, int m)
{
    if (!vrr_slots() || src_ms <= 0 || want <= 0) { slot_ms = 0; return want; }
    const int most = (int)(src_ms / (refresh_ms() + 0.1));
    if (most < m) { slot_ms = 0; return want; }
    const int n = std::max(m, std::min(most, (int)(src_ms / want))); // never shorter than wanted (nor than the time to make one)
    slot_ms = src_ms / n;
    return slot_ms;
}
// How long before the original a made picture is really on the screen. With V-Sync every picture takes whole refreshes:
// the made one stays at least one refresh, whatever the schedule says.
static double shown_before(double scheduled)
{
    double hz = refresh_ms();
    // 1.0.5: only when the pictures wait in line (V-Sync). With "auto" at the monitor's own rate a picture is not held for whole
    // refreshes: it is shown from the next refresh on, as scheduled (rounded up it made VFG / RIFE show the moment 0.25 in the middle
    // of 2x: GTA 6 replay 16.7 dB)
    if (!no_line() && hz > 0) return std::ceil(std::max(scheduled, hz) / hz - 0.05) * hz;
    return scheduled;
}
// The least time after the last original before the next picture: a fifth of the interval, and never less than a refresh
// without V-Sync (a picture shown for less than a refresh is cut or never seen).
static double gap_after_original()
{
    double hz = refresh_ms(), g = src_ms * 0.2;
    return no_line() && hz > 0 ? std::max(g, std::min(hz + 0.1, src_ms * 0.5)) : g;
}
// A model that cannot keep up only costs frame rate: after 30 late pictures (and no smaller RIFE motion size left) the originals are
// shown alone until a try is fast enough.
// 12-12 (user: "배수를 내리는게 아니고 ... VFG 높음에서 보통 > 낮음으로"; only what is set to automatic): where the multiplier used to be
// lowered (originals skipped, or slow pairs in a row) the automatic VFG quality goes one step down first; false: nothing left
static bool vfg_size_first(double took, double src) // only the motion size (automatic quality, medium): true when it was lowered now
{
    if (!vfg_auto_floor() || tune.vfg_q != 3 || bench_running || engine_family() != FAMILY_VFG || engine_vfgq != 1 || engine_vfgres <= 540 || vfg_res_low) return false;
    vfg_res_low = true; vfg_lowered();
    logf("engine: VFG motion size automatic: %d -> 540 (before DLSS 5 looks less often, %.1f ms for %.1f)", engine_vfgres, took, src);
    vfg_grace = GetTickCount64() + 4000;
    vfg_floor_at = GetTickCount64();
    gpu_wake("VFG motion size lower");
    return true;
}
static bool vfg_step_down(const char *why, double took, double src)
{
    if (!vfg_auto_floor() || tune.vfg_q != 3 || bench_running || (engine_family() != FAMILY_VFG && engine_family() != FAMILY_DLSSG)) return false;
    if (engine_vfgq == 2 && vfg_low_h != H)
    {
        vfg_low_h = H; vfg_lowered();
        if (vfg_remember()) ini_set(vfg_low_key().c_str(), 1);
        logf("engine: VFG quality automatic: high -> %s (%s, %.1f ms for %.1f; the multiplier is kept)", vfg_mix() ? "medium" : "low", why, took, src);
    }
    else if (engine_vfgq == 1 && engine_vfgres > 540 && !vfg_res_low)
    {
        vfg_res_low = true; vfg_lowered();
        logf("engine: VFG motion size automatic: %d -> 540 (%s, %.1f ms for %.1f)", engine_vfgres, why, took, src);
    }
    else if (engine_vfgq == 1 && vfg_mix() && !vfg_mix_low)
    {
        vfg_mix_low = true; vfg_lowered();
        logf("engine: VFG quality automatic: medium -> low (%s, %.1f ms for %.1f; the multiplier is kept)", why, took, src);
    }
    else return false;
    if (num.too_slow) InterlockedExchange(&num.too_slow, 0);
    vfg_grace = GetTickCount64() + 4000;
    vfg_floor_at = GetTickCount64();
    gpu_wake("VFG quality lower");
    return true;
}
static void speed_check(double took)
{
    hl_watch();
    bool smaller = engine.can_flow() && !tune.flow && flow_level && flow_level < 3; // 12-23: 1/8 below 1440p too (user: 1440p at 2x but 1080p "too slow"): better than no made picture
    bool extra = engine_family() == FAMILY_EXTRA; // due before half the interval is over
    double limit = extra ? 0.55 * src_ms : 1.1 * src_ms;
    if (took > limit) slow_count = slow_count + 1;
    else slow_count = 0;
    // 12-03: made pictures that take most of the interval: a graphics card left at a low clock is woken (gpuwake.cpp)
    static int slowish;
    // 12-12 (user: option 2): woken before the pictures are late: half the game's interval, 4 in a row (was 0.7 and 8, by then the
    // pictures were already late). gpu_wake looks at the clock itself and does nothing when it is up (with "prefer maximum
    // performance" on it stays up), at most once in 3 s.
    // The benchmark wakes the card itself between its lines (bench.cpp): a wake while a line is timed takes half the card.
    if (!extra && !bench_running && took > 0.5 * src_ms) { if (++slowish >= 4) { slowish = 0; gpu_wake("made pictures slow"); } }
    else slowish = 0;
    if (extra && extra_lines > 200 && slow_count >= 20) // a smaller search first
    {
        extra_lines = extra_lines == 360 ? 270 : 180;
        slow_count = 0;
        logf("extra: motion at %d lines", extra_lines);
    }
    // 12-03 (3070, 60 fps, VFG + DLSS 5 at its smallest size): a try made while only originals were shown found an idle card
    // (15 ms) and every made picture then also had DLSS 5 (12 ms): fast / too slow every 2-5 s, 50-58 fps shown of 60, hundreds
    // skipped. A try now counts the DLSS 5 its made picture will also need.
    { // VFG automatic quality: high -> low before anything else is lowered (see vfg_quality_now)
        // 8 heavy pairs within a second (not in a row: beside DLSS FG only the fast pairs are VFG; in a row took 7-10 s at 4K)
        static int heavy;
        static ULONGLONG heavy_at;
        const ULONGLONG tnow = GetTickCount64();
        { // 12-11: lowered at another source frame rate (a menu at 60 fps): back to high after 5 s at this one
            static ULONGLONG other_since;
            const int f = vfg_fps_now();
            // 12-16 (3070, 4K 73 fps): lowered 2 s after the start while the rate was still read as 40; at the real 70 high was tried
            // again, heavier than before (58 ms for 13.7): 3 s of stutter and two more engine restarts. Only a lower rate leaves
            // high more time, so only that tries it again.
            if (tune.vfg_q == 3 && (vfg_low_h == H || vfg_mix_low) && vfg_drop_fps && f && f < vfg_drop_fps)
            {
                if (!other_since) other_since = tnow;
                else if (tnow - other_since > 5000) { other_since = 0; vfg_try_high("the source frame rate is another now"); vfg_drop_fps = 0; }
            }
            else other_since = 0;
        }
        if ((engine_family() == FAMILY_VFG || engine_family() == FAMILY_DLSSG) && tune.vfg_q == 3 && engine_vfgq == 2 && vfg_low_h != H)
        {
            static int vheavy; // 12-12: pairs far over the interval (beside DLSS FG, see below)
            if (tnow - heavy_at > 1000) { heavy_at = tnow; heavy = 0; vheavy = 0; }
            // two models: 4K 4x a pair took 21 ms of 33 and kept up (skips 4 in 32 s); 4K 2x (one high picture) 18-27 ms of 33 kept
            // up (1 skip) but went to medium at 0.8. Not keeping up is still caught by "stuck" (30 pairs over 1.1 x the interval).
            const bool mix_here = vfg_mix() && engine_family() == FAMILY_VFG; // beside DLSS FG: the old rule
            const double lim = mix_here ? 0.9 : 0.6;
            if (took > lim * src_ms && tnow - vfg_opened > 1500) heavy++;
            if (took > 1.2 * src_ms && tnow - vfg_opened > 1500) vheavy++;
            // 12-12 (user: "줄여줘"): beside DLSS FG only fast scenes are VFG, so 8 heavy pairs in a second took 1-2 s once a fast scene
            // began (1080p 30 fps: high 40-63 ms for 33.4, 36-40 fps shown meanwhile). 3 pairs over 1.2 x the interval in a second do.
            const bool dl_far = engine_family() == FAMILY_DLSSG && vheavy >= 3 && took > 1.2 * src_ms; // on such a pair, not the fast DLSS FG ones after
            // 3070 12차 (1080p 60 fps, high 42 ms for 16.7): 30 slow pairs in a row ("too slow, originals only") came before 8 in
            // the counted second, and with only originals shown the automatic choice never ran again: low first, then originals only
            const bool stuck = num.too_slow || slow_count >= (smaller ? 900 : 30);
            // two models: slow pictures alone are not enough, originals must also have come while the engine was busy (4K 2x 30 fps:
            // high 11-32 ms, 8 over 30 ms in a second, nothing skipped)
            // (12-10: 4K 2x, a fast camera turn at 17-19 s of the clip made high take 23-37 ms for a second with 2-6 skips, and the
            // lower quality is remembered: two models leave that to the rule below, originals skipped over 6 s)
            const bool lost = !mix_here;
            const bool cannot = vfg_auto_floor() && took > 0.95 * src_ms && (stuck || dl_far || (heavy >= 8 && engine_family() == FAMILY_DLSSG)); // beside DLSS FG only the fast pairs are VFG: slow ones are not in a row
            if (((heavy >= 8 && lost) || (stuck && took > lim * src_ms) || (dl_far && vfg_auto_floor())) && !vfg_auto_lower() && !cannot)
            {
                char w[96]; snprintf(w, sizeof w, "%.1f ms for %.1f", took, src_ms);
                heavy = 0; vheavy = 0; slow_count = 0;
                if (num.too_slow) { InterlockedExchange(&num.too_slow, 0); logf("engine: made pictures again (VFG kept high)"); }
                vfg_heavy(w, 0, 0);
            }
            else if ((heavy >= 8 && lost) || (stuck && took > lim * src_ms) || (dl_far && vfg_auto_floor()))
            {
                vheavy = 0;
                if (num.too_slow) { InterlockedExchange(&num.too_slow, 0); logf("engine: made pictures again (VFG low first)"); }
                heavy = 0;
                vfg_low_h = H;
                vfg_lowered();
                if (vfg_remember()) ini_set(vfg_low_key().c_str(), 1);
                slow_count = 0;
                vfg_grace = GetTickCount64() + 4000; // 4K 4x (12-09): the busy originals of high lowered 4x to 3x a second after low was on
                logf("engine: VFG quality automatic: high -> %s (%.1f ms for %.1f)", vfg_mix() ? "medium" : "low", took, src_ms);
                // 3070 13차: after the switch the card sat at 900 MHz until the slow-picture wake 6 s later (skips all that time)
                gpu_wake("VFG quality low");
                if (!vfg_auto_lower()) vfg_floor_at = GetTickCount64(); // the floor: told on the home screen only
                else if (vfg_mix()) guard_say(tr(L"그래픽카드가 VFG 높음 화질을 따라가지 못해 보통으로 바꿨어요", L"The graphics card could not keep up with VFG high quality: medium is used"));
                else guard_say(tr(L"그래픽카드가 VFG 높음 화질을 따라가지 못해 낮음으로 바꿨어요", L"The graphics card could not keep up with VFG high quality: low is used"));
                return;
            }
        }
        else heavy = 0;
        // two models, already medium: originals still come while the engine is busy (more than one in ten, three 2 s windows in a
        // row) -> low
        // (also from high on two models: each pair a little late, none over 90%: 4K 3x tried with 1/3 and 2/3 from a high 1/2 skipped 53)
        // 12-12: medium that cannot keep up at all (30 slow pairs, or "too slow, originals only": the multiplier is not lowered any
        // more, so that comes first) -> low at once, not after three 2 s windows of skipped originals
        if ((engine_family() == FAMILY_VFG || engine_family() == FAMILY_DLSSG) && tune.vfg_q == 3 && vfg_mix() && !vfg_mix_low && engine_vfgq == 1 && tnow > vfg_grace && vfg_auto_floor() && (num.too_slow || slow_count >= 30) && took > 0.95 * src_ms)
        {
            if (num.too_slow) { InterlockedExchange(&num.too_slow, 0); logf("engine: made pictures again (VFG low)"); }
            const bool size = engine_vfgres > 540 && !vfg_res_low;
            if (size) vfg_res_low = true; else vfg_mix_low = true;
            vfg_lowered(); slow_count = 0; vfg_grace = GetTickCount64() + 4000;
            logf("engine: VFG quality automatic: %s (%.1f ms for %.1f)", size ? "motion size -> 540" : "medium -> low", took, src_ms);
            gpu_wake("VFG quality low");
            vfg_floor_at = GetTickCount64();
            return;
        }
        const bool from_high = engine_vfgq == 2 && vfg_low_h != H && engine_family() == FAMILY_VFG;
        if ((engine_family() == FAMILY_VFG || engine_family() == FAMILY_DLSSG) && tune.vfg_q == 3 && vfg_mix() && !vfg_mix_low && (engine_vfgq == 1 || from_high) && tnow > vfg_grace)
        {
            static ULONGLONG m_at; static LONG64 m_src0, m_skip0; static int m_win;
            if (!m_at || tnow - m_at > 4000) { m_at = tnow; m_src0 = num.sources; m_skip0 = num.skipped; m_win = 0; }
            else if (tnow - m_at >= 2000)
            {
                const LONG64 s2 = num.sources - m_src0, k2 = num.skipped - m_skip0;
                m_at = tnow; m_src0 = num.sources; m_skip0 = num.skipped;
                m_win = s2 >= 20 && k2 * (nr_wanted() && nr_every_now > 1 ? 20 : 10) > s2 ? m_win + 1 : nr_wanted() && nr_every_now > 1 ? std::max(0, m_win - 1) : 0; // 12-17: DLSS 5 already looked at less often and still one in twelve skipped (Monster Hunter World 45 fps, 79 of 89 shown): one in twenty
                if (m_win >= 3)
                {
                    m_win = 0; slow_count = 0; vfg_grace = GetTickCount64() + 4000;
                    // 12-12: a quarter of the originals or more skipped for 6 s is not a heavy moment (4K 60 fps 2x, high: 40% skipped, 69 fps
                    // shown, kept high all along): one step down, the home screen says so
                    // 12-12 (user, 4K 30 fps 4x in a game: "120 유지 안되고 프레임 떨어짐"): high in the middle took 13 ms there (10 on the
                    // clip), 10-25% of the originals were skipped for minutes (94-102 fps shown, 1% low 43) and it was kept as "heavy".
                    // One in ten skipped for 6 s in a row is not keeping up: one step down. PKAPP_VFG_SKIP_QUARTER=1: a quarter, as before.
                    static const bool quarter = GetEnvironmentVariableW(L"PKAPP_VFG_SKIP_QUARTER", nullptr, 0) != 0;
                    if (from_high && !vfg_auto_lower() && vfg_auto_floor() && (!quarter || k2 * 4 > s2) && vfg_step_down(quarter ? "a quarter of the originals skipped" : "one original in ten or more skipped for 6 s", 0.0, src_ms)) return;
                    if (from_high && !vfg_auto_lower()) { vfg_heavy("originals came while the engine was busy", k2, s2); return; }
                    if (from_high)
                    {
                        vfg_low_h = H; vfg_lowered(); if (vfg_remember()) ini_set(vfg_low_key().c_str(), 1);
                        logf("engine: VFG quality automatic: high -> medium (%lld of %lld originals came while the engine was busy)", (long long)k2, (long long)s2);
                        gpu_wake("VFG quality medium");
                        guard_say(tr(L"그래픽카드가 VFG 높음 화질을 따라가지 못해 보통으로 바꿨어요", L"The graphics card could not keep up with VFG high quality: medium is used"));
                        return;
                    }
                    const bool size = engine_vfgres > 540 && !vfg_res_low; // 12-30: the finer motion goes first here too
                    if (size) vfg_res_low = true; else vfg_mix_low = true;
                    vfg_lowered();
                    logf("engine: VFG quality automatic: %s (%lld of %lld originals came while the engine was busy)", size ? "motion size -> 540" : "medium -> low", (long long)k2, (long long)s2);
                    gpu_wake("VFG quality low");
                    if (!vfg_auto_lower()) vfg_floor_at = GetTickCount64(); // 12-11/12: told on the home screen only
                    else if (!size) guard_say(tr(L"그래픽카드가 VFG 보통 화질도 따라가지 못해 낮음으로 바꿨어요", L"The graphics card could not keep up with VFG medium quality: low is used"));
                    return;
                }
            }
        }
    }
    const double again = took + (num.too_slow && !extra && nr_wanted() ? nr_ms() / nr_every_now : 0.0);
    const int fewest = (engine_family() == FAMILY_VFG || engine_family() == FAMILY_RIFE) ? 2 : 3;
    static const bool no_slow = GetEnvironmentVariableW(L"PKAPP_NO_SLOW", nullptr, 0) != 0; // tests
    if (GetTickCount64() < vfg_grace) slow_count = 0;
    if (soft_mult() && !num.too_slow && !extra && slow_count >= (smaller ? 900 : 30) && soft_m > fewest && !no_slow)
    {
        soft_m = std::max((double)fewest, std::min(std::min(soft_m, (double)tune.mult), (double)mult_now + 0.75) - 0.25);
        slow_rate = 1000.0 / src_ms;
        slow_count = 0;
        logf("video: %.2f pictures per original on average (made pictures too slow: %.1f ms for %.1f)", soft_m, took, src_ms);
        return;
    }
    if (!soft_mult() && !num.too_slow && !extra && slow_count >= (smaller ? 900 : 30) && mult_now > fewest && !no_slow && !mult_lower()) { if (vfg_step_down("slow pairs", took, src_ms)) { slow_count = 0; return; } mult_short(mult_now); } // 12-12: kept, said
    if (!soft_mult() && !num.too_slow && !extra && slow_count >= (smaller ? 900 : 30) && mult_now > fewest && !no_slow && mult_lower()) // see slow_cap
    {
        slow_cap = mult_now - 1;
        slow_rate = 1000.0 / src_ms;
        slow_count = 0;
        logf("video: %d pictures per original at most (made pictures too slow: %.1f ms for %.1f)", (int)slow_cap, took, src_ms);
        return;
    }
    // 1.0.4 (12-03, 5080, 4K 60 fps VFG 4x): three made pictures took 15.6 ms of 16.7, under the limit above, but with copying and
    // showing them a pair needed 18.1 ms: every third original came while the engine was still busy (skipped 500, dropped 1488 in
    // 35 s, 148 fps shown). Originals that come while the engine is busy are counted over two seconds:
    // a card that cannot keep up with this multiplier (more than one in five, two windows in a row: a hard moment alone lowered 3x), one picture fewer per original (3x there: 178 fps, nothing dropped).
    {
        static ULONGLONG at;
        static LONG64 src0, skip0;
        const ULONGLONG t = GetTickCount64();
        static int windows;
        if (!at || t - at > 4000 || t < vfg_grace) { at = t; src0 = num.sources; skip0 = num.skipped; if (t < vfg_grace) windows = 0; }
        else if (t - at >= 2000)
        {
            const LONG64 s = num.sources - src0, k = num.skipped - skip0;
            at = t; src0 = num.sources; skip0 = num.skipped;
            windows = k * 5 > s ? windows + 1 : 0;
            if (soft_mult() && !no_slow && !extra && s >= 20)
            {
                static int good;
                good = k * 20 <= s ? good + 1 : 0;
                if (!num.too_slow && windows >= 2 && soft_m > fewest)
                {
                    windows = 0; good = 0;
                    soft_m = std::max((double)fewest, std::min(soft_m, (double)tune.mult) - 0.25);
                    slow_rate = 1000.0 / src_ms;
                    slow_count = 0;
                    logf("video: %.2f pictures per original on average (%lld of %lld originals came while the engine was busy)", soft_m, (long long)k, (long long)s);
                    return;
                }
                if (good >= 3 && soft_m < tune.mult) { good = 0; soft_m = std::min((double)tune.mult, soft_m + 0.25); logf("video: %.2f pictures per original on average (room again: %lld of %lld)", soft_m, (long long)k, (long long)s); }
            }
            else if (!num.too_slow && !extra && mult_now > fewest && s >= 20 && windows >= 2 && !no_slow && !mult_lower()) { windows = 0; if (vfg_step_down("originals skipped", took, src_ms)) { slow_count = 0; return; }
                mult_short(mult_now);
                // 12-22 (4K 30 fps 4x + DLSS 5 on a slow card): without the HUD apart 30 slow pairs in a row came at once and it settled at
                // 3 pictures (89 fps shown); with it the start was heavier, it rested, and 4x went on with every other original lost (52)
                if (hl_rested_at && t - hl_rested_at < 8000 && !GetEnvironmentVariableW(L"PKAPP_ORIG_ONLY", nullptr, 0))
                {
                    slow_cap = mult_now - 1; slow_rate = 1000.0 / src_ms; slow_count = 0;
                    logf("video: %d pictures per original at most (the HUD rests and it is still too much; the setting is kept)", (int)slow_cap);
                    return;
                }
            }
            else if (!num.too_slow && !extra && mult_now > fewest && s >= 20 && windows >= 2 && !no_slow)
            {
                windows = 0;
                slow_cap = mult_now - 1;
                slow_rate = 1000.0 / src_ms;
                slow_count = 0;
                logf("video: %d pictures per original at most (%lld of %lld originals came while the engine was busy)", (int)slow_cap, (long long)k, (long long)s);
                return;
            }
        }
    }
    // 12-12 (3070 19th: 4K 30 fps VFG medium 4x + DLSS 5 took 65.6 ms for 33.4 and went to originals only, 30 fps to the end; 117s
    // made 3 then 2 and showed 60). User: "그때만 장수 줄여줘": only where making would stop altogether, one picture fewer per original
    // is made instead (the setting is kept, the multiplier row and the home screen say so). PKAPP_ORIG_ONLY=1: originals only as before.
    static const bool orig_only = GetEnvironmentVariableW(L"PKAPP_ORIG_ONLY", nullptr, 0) != 0;
    // 12-23 (5080, 4K 60 fps 4x + DLSS 5: 180 fps shown, 239 in 1.2.0): the HUD apart goes first here too, before a picture less is made
    if (!num.too_slow && slow_count >= (smaller ? 900 : 30) && !extra && engine_family() == FAMILY_VFG && !bench_running && hl_let_go())
    {
        slow_count = 0;
        logf("hud layer: rests, made pictures too slow (%.1f ms for %.1f)", took, src_ms);
        return;
    }
    if (!num.too_slow && slow_count >= (smaller ? 900 : 30) && !orig_only && !soft_mult() && !extra && !no_slow && mult_now > fewest)
    {
        slow_cap = mult_now - 1;
        slow_rate = 1000.0 / src_ms;
        slow_count = 0;
        mult_short(tune.mult);
        logf("video: %d pictures per original at most, not originals only (made pictures too slow: %.1f ms for %.1f; the setting is kept)", (int)slow_cap, took, src_ms);
        return;
    }
    if (num.too_slow ? again < (extra ? 0.5 : 0.95) * src_ms : slow_count >= (smaller ? 900 : 30))
    {
        InterlockedExchange(&num.too_slow, !num.too_slow);
        slow_count = 0;
        logf("engine: %s (%.1f ms for %.1f)", num.too_slow ? "too slow, originals only" : "fast enough again", num.too_slow ? took : again, src_ms);
    }
}
static void flow_check(double took)
{
    speed_check(took);
    if (!engine.can_flow() || !flow_level) return;
    int user = tune.flow;
    auto set = [&](int level) {
        if (!engine.set_flow(level)) { logf("engine: flow size failed %s", engine.error()); num.engine_state = -1; return; }
        flow_level = level;
        flow_n = 0;
        num.flow = level;
        logf("engine: RIFE motion size 1/%d", level == 1 ? 2 : level == 2 ? 4 : 8);
    };
    wchar_t key[40];
    swprintf(key, 40, L"rife_auto2_%d_%d", engine_model, H);
    if (user != flow_user) { flow_user = user; set(user ? user : std::max(flow_base(engine_model), ini_int(key, 1))); return; }
    if (user || ++flow_n <= 5) return;
    if (flow_n == 6) { flow_ms = took; flow_since = GetTickCount64(); }
    else flow_ms = 0.95 * flow_ms + 0.05 * took;
    ULONGLONG held = GetTickCount64() - flow_since;
    if (flow_ms > 0.85 * src_ms && held > (flow_ms > 1.4 * src_ms ? 5000u : 10000u) && flow_level < 3) { set(flow_level + 1); ini_set(key, flow_level); }
    else if (flow_level > flow_base(engine_model) && !flow_raised && held > 15000 && 3.2 * flow_ms < 0.6 * src_ms) { flow_raised = true; set(flow_level - 1); ini_set(key, flow_level); }
}
// 1.1.0 (12-04): VFG beside DLSS FG costs a second engine on every fast pair. RTX 3070 (1080p, 6th replay sweep): at 30 fps fine
// (latency +0.6-4 ms), but at 45 fps 3x/4x the pairs did not fit (skipped 39-233, dropped 65-424 where DLSS FG alone had 0 / 6),
// 60 fps 2x latency 8.5 -> 14 ms and 30 fps 2x with DLSS 5 24.6 -> 32.8 ms. The time of DLSS FG for one picture, per million
// pixels, tells the card: RTX 5080 at 4K 0.30-0.42 ms (2.4-3.5 ms a picture, as timed here), RTX 3070 at 1080p 1.55 ms (VFG and DLSS FG take about the same time per picture
// on both, so the time alone does not). A slow card (over 0.9 ms) with a game over 40 fps or DLSS 5 on: DLSS FG alone
// (fast scenes smear again there, about 11% of the made pictures on the 3070). Back on below 0.7 ms / 37 fps / DLSS 5 off.
// PKAPP_ALT_SLOW (tests): 0 never off, 1 the card counts as slow.
static double dlssg_ms; // DLSS FG, one picture, smoothed (0 until it has warmed up)
static int dlssg_n;
// The first pictures after DLSS FG starts take much longer (RTX 5080 at 4K: 12.7 ms, then 2-4 ms), so the first 60 are not counted.
static void dlssg_took(double ms)
{
    if (!(ms > 0 && ms < 100) || ++dlssg_n <= 60) return;
    dlssg_ms = dlssg_ms > 0 ? 0.95 * dlssg_ms + 0.05 * (std::min)(ms, 3 * dlssg_ms) : ms;
}
static bool alt_too_heavy()
{
    static const int mode = [] { wchar_t v[4] = {}; return GetEnvironmentVariableW(L"PKAPP_ALT_SLOW", v, 4) ? v[0] - L'0' : -1; }();
    static bool slow, heavy;
    const double per_mp = W > 0 && H > 0 ? dlssg_ms / ((double)W * H / 1e6) : 0;
    // 12-12 (3070 20th, 4K DLSS FG 2x + DLSS 5): with VFG off DLSS FG alone timed 0.70 ms per million pixels (0.91 with VFG
    // beside it), under the 0.7 to switch back on, so VFG went off and on again every 1-3 s (14 times in 45 s, latency 26.6 ->
    // 46.8 ms). While off, the time is DLSS FG's alone: back on only below 0.55 (RTX 5080 at 4K: 0.30-0.42) and after 20 s off.
    // PKAPP_ALT_FLIP=1: as before.
    static const bool flip = GetEnvironmentVariableW(L"PKAPP_ALT_FLIP", nullptr, 0) != 0;
    static ULONGLONG off_at;
    if (mode == 0) return false;
    if (mode == 1) slow = true;
    else if (dlssg_n < 90) slow = false;
    else if (per_mp > 0.9) slow = true;
    else if (per_mp < (heavy && !flip ? 0.55 : 0.7) && (flip || !heavy || GetTickCount64() - off_at > 20000)) slow = false;
    const double fps = src_ms > 0 ? 1000.0 / src_ms : 0;
    const bool load = nr_wanted() || fps > (heavy ? 37.0 : 40.0);
    const bool now = slow && load;
    if (now != heavy)
        logf("alt: VFG beside DLSS FG %s (DLSS FG %.2f ms a picture at %dx%d = %.2f ms per million pixels, game %.0f fps, DLSS 5 %s)",
             now ? "off: the card is too slow for both here" : "on again", dlssg_ms, W, H, per_mp, fps, nr_wanted() ? "on" : "off");
    if (now && !heavy) off_at = GetTickCount64();
    heavy = now;
    return heavy;
}
// 1.1.0 (12-04): VFG rests for a second (DLSS FG alone) at the start and when the pairs got stuck behind each other. RTX 5080, 4K
// replay at 60 fps, DLSS FG 2x (1.0.4 too, one run in two): when the engine was still busy as the next original came in, its
// early start (the made picture begun before the last lines are in) was missed, the pair then took 15 ms instead of 6.5 and the
// next early start was missed again: 0% early, 55 originals a second skipped, latency 13.6 -> 24.5 ms, until the end. With DLSS FG
// alone for the first pictures (they are slow anyway, see dlssg_took) the early start took hold every time and kept it.
static bool alt_paused()
{
    static LONGLONG at, until; static LONG64 skip0; static int said;
    const LONGLONG now = qpc();
    if (dlssg_n <= 60 || now < until) return true;
    if (!at || ms_of(now - at) > 1000)
    {
        const LONG64 k = num.skipped - skip0;
        if (at && k >= 6 && early_wanted())
        {
            until = now + ticks_of(1000);
            if (said++ < 20) logf("alt: VFG rests a second (%lld originals skipped in the last second; DLSS FG alone gets its early start back)", (long long)k);
        }
        at = now; skip0 = num.skipped;
    }
    return false;
}
static double stage_sum[3]; static int stage_calls; // engine stages (copy in, model, copy out), PKAPP_STATS
// 12-05 (user: "the latency shown looks wrong", VFG 4x: 1.3 ms beside "gen 9.9"): 3x / 4x engines make all the pictures of a pair
// in the first call and hand the others out at once, so the average of the calls was a third of one picture's time. There the
// pair's engine time over its pictures is counted instead (after the loop).
static bool per_pair_picture;
// 1.1.1 (12-05, user: "show only the real work"): the time from the call to its end also held the waits around the engine: the
// copy of the originals in (with an early start it waits for the original still coming in), the other GPU work of the moment.
// So "ultra low latency" showed more than "quality" with the same model. Now only the engine's own stages count (model and copy
// out; DLSS FG and AMD FSR FG from GPU time stamps), VFG's pictures made ahead in the background are not counted as calls (their
// time is the first call's), and the shown value is the low quarter of the last 48 pictures: the work without the GPU shared.
static double pair_work; static int pair_calls;
static void picture_add(double ms)
{
    static float ring[48]; static int count, at;
    ring[at] = (float)ms; at = (at + 1) % 48; if (count < 48) count++;
    float s[48];
    for (int k = 0; k < count; k++) s[k] = ring[k];
    std::nth_element(s, s + count / 4, s + count);
    num.picture.add(s[count / 4]);
}
static void pair_work_start() { pair_work = 0; pair_calls = 0; }
static void pair_work_end(int made) // made pictures of the pair
{
    if (pair_calls > 0) picture_add(engine_family() == FAMILY_DLSSG || use_alt ? pair_work / std::max(1, made) : pair_work / pair_calls);
}
static void mv_free()
{
    release(mv_uav);
    release(mv_tex);
    if (mv_nt) { CloseHandle(mv_nt); mv_nt = nullptr; }
    release(dp_uav);
    release(dp_tex);
    if (dp_nt) { CloseHandle(dp_nt); dp_nt = nullptr; }
    mv_of = mv_from = 0;
}
static void rf_free() { rf_now = false; pop_rule = 0; release(rf_s); release(rf_tex); }
static void rf_make() // 12-23: RIFE's motion, written by the engine with every picture
{
    int w = 0, h = 0;
    if (!rife_protect_mode()) { logf("engine: protection by RIFE's motion off (test)"); return; }
    if (!engine.flow_size(w, h)) { logf("engine: no protection by RIFE's motion in this engine file"); return; }
    D3D11_TEXTURE2D_DESC d{};
    d.Width = (UINT)w;
    d.Height = (UINT)h;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    IDXGIResource1 *r = nullptr;
    HANDLE share = nullptr;
    const bool ok = SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &rf_tex)) && SUCCEEDED(rf_tex->QueryInterface(IID_PPV_ARGS(&r))) &&
                    SUCCEEDED(r->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &share)) &&
                    SUCCEEDED(dev->CreateShaderResourceView(rf_tex, nullptr, &rf_s)) && engine.import_flow(share);
    release(r);
    if (share) CloseHandle(share);
    if (!ok) rf_free();
    logf("engine: protection by RIFE's motion: replaced panels on, dragged HUD pieces %s (%dx%d)", ok ? "on" : "off (texture or import failed)", w, h / 2);
}
static bool mv_make(int w, int h) // after the five pictures are imported: the motion texture is slot 5
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = (UINT)w;
    d.Height = (UINT)h;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R16G16_FLOAT;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    IDXGIResource1 *r = nullptr;
    bool ok = SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &mv_tex)) && SUCCEEDED(mv_tex->QueryInterface(IID_PPV_ARGS(&r))) &&
              SUCCEEDED(r->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &mv_nt)) &&
              SUCCEEDED(dev->CreateUnorderedAccessView(mv_tex, nullptr, &mv_uav));
    release(r);
    if (ok)
    {
        const FLOAT z[4] = {};
        AcquireSRWLockExclusive(&gl.l);
        ctx->ClearUnorderedAccessViewFloat(mv_uav, z);
        UINT64 m = gpu_mark();
        ReleaseSRWLockExclusive(&gl.l);
        gpu_wait(m);
        ok = engine.import(mv_nt, 5);
    }
    if (!ok) mv_free();
    logf("engine: motion vectors %s", ok ? "on" : "off (texture or import failed)");
    if (ok && dp_px() > 0)
    {
        d.Format = DXGI_FORMAT_R32_FLOAT;
        bool dok = SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &dp_tex)) && SUCCEEDED(dp_tex->QueryInterface(IID_PPV_ARGS(&r))) &&
                   SUCCEEDED(r->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &dp_nt)) &&
                   SUCCEEDED(dev->CreateUnorderedAccessView(dp_tex, nullptr, &dp_uav));
        release(r);
        if (dok)
        {
            const FLOAT one[4] = {1, 1, 1, 1};
            AcquireSRWLockExclusive(&gl.l);
            ctx->ClearUnorderedAccessViewFloat(dp_uav, one);
            UINT64 m = gpu_mark();
            ReleaseSRWLockExclusive(&gl.l);
            gpu_wait(m);
            dok = engine.import(dp_nt, 6);
        }
        if (!dok) { release(dp_uav); release(dp_tex); if (dp_nt) { CloseHandle(dp_nt); dp_nt = nullptr; } }
        logf("engine: depth from motion %s (near at %.1f px)", dok ? "on" : "off (texture or import failed)", dp_px());
    }
    if (ok) extra_mv_warm(dev); // the device is free-threaded: no need to hold the drawing lock for this
    return ok;
}
// 12-23 (RX 6600: 30 ms a picture at every size and the card 17-27% busy): the card's own time of the motion for the engine beside the
// time the program waited for it (benchmark and PKAPP_STATS). Alike: the card is slow. Far apart: the time goes into the waiting.
struct CardTime
{
    ID3D11Query *dj = nullptr, *q[2] = {};
    ID3D11Device *of = nullptr;
    bool open = false, full = false;
    double card = 0, wall = 0, before = 0;
    int n = 0;
    void begin()
    {
        if (of != dev) { release(dj); release(q[0]); release(q[1]); of = dev; full = false; D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}; dev->CreateQuery(&d, &dj); d.Query = D3D11_QUERY_TIMESTAMP; for (auto &x : q) dev->CreateQuery(&d, &x); }
        open = dj && q[0] && q[1] && !full;
        if (open) { ctx->Begin(dj); ctx->End(q[0]); }
    }
    void end() { if (open) { ctx->End(q[1]); ctx->End(dj); open = false; full = true; } }
    void read(double waited, double first) // inside gl, after the wait
    {
        if (!full) return;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT f{};
        UINT64 t[2] = {};
        if (ctx->GetData(dj, &f, sizeof f, 0) != S_OK || ctx->GetData(q[0], &t[0], 8, 0) != S_OK || ctx->GetData(q[1], &t[1], 8, 0) != S_OK) return;
        full = false;
        if (!f.Disjoint && f.Frequency) { card += (double)(t[1] - t[0]) * 1000.0 / (double)f.Frequency; wall += waited; before += first; n++; }
    }
};
static CardTime mv_time;
void video_mv_time_say(const char *when)
{
    if (mv_time.n) logf("engine: motion for it %s: on the card %.2f ms, waited %.2f ms, for the work before it %.2f ms (%d)", when, mv_time.card / mv_time.n, mv_time.wall / mv_time.n, mv_time.before / mv_time.n, mv_time.n);
    mv_time.card = mv_time.wall = mv_time.before = 0;
    mv_time.n = 0;
}
// Before AMD FSR FG makes the picture between a and b: the motion of that pair, or zero (another pair, a cut, no motion search).
static void mv_prepare(int a, uint64_t ida, int b, uint64_t idb)
{
    static uint64_t done_a, done_b; // 3x/4x: once a pair (DLSS FG takes the motion with the pair's first picture)
    if (ida == done_a && idb == done_b) return;
    done_a = ida;
    done_b = idb;
    static const float scale = [] { wchar_t v[16]; return GetEnvironmentVariableW(L"PKAPP_MV_SCALE", v, 16) ? (float)_wtof(v) : 1.f; }();
    // 12-07: time split (log only): waiting for the work already queued (the motion search of this pair), then ours
    static double w_before, w_ours;
    LONGLONG q0 = qpc();
    AcquireSRWLockExclusive(&gl.l);
    UINT64 m0 = gpu_mark();
    ReleaseSRWLockExclusive(&gl.l);
    gpu_wait(m0);
    LONGLONG q1 = qpc();
    static const bool stats = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) != 0;
    const bool look = stats || bench_on;
    AcquireSRWLockExclusive(&gl.l);
    if (look) mv_time.begin();
    static const bool none = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_MV_N", v, 8) && _wtoi(v) == 0; }();
    bool ok = !none && mv_of == idb && mv_from == ida && ida && extra_motion_out(ctx, mv_uav, W, H, scale, srvTex[b], srvTex[a]);
    static const int again = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_MV_N", v, 8) ? _wtoi(v) : 1; }(); // tests: the same work n times, 0 none
    for (int i = 1; ok && i < again; i++) extra_motion_out(ctx, mv_uav, W, H, scale, srvTex[b], srvTex[a]);
    if (!ok) { const FLOAT z[4] = {}; ctx->ClearUnorderedAccessViewFloat(mv_uav, z); }
    if (dp_uav && !(ok && extra_depth_out(ctx, dp_uav, W, H, dp_px()))) { const FLOAT one[4] = {1, 1, 1, 1}; ctx->ClearUnorderedAccessViewFloat(dp_uav, one); }
    if (look) mv_time.end();
    UINT64 m = gpu_mark();
    ReleaseSRWLockExclusive(&gl.l);
    gpu_wait(m);
    if (look) { const double w = ms_of(qpc() - q1); AcquireSRWLockExclusive(&gl.l); mv_time.read(w, ms_of(q1 - q0)); ReleaseSRWLockExclusive(&gl.l); if (mv_time.n >= 20) video_mv_time_say("(20 pairs)"); }
    w_before += ms_of(q1 - q0);
    w_ours += ms_of(qpc() - q1);
    if (ok) mv_used++; else mv_zero++;
    if ((mv_used + mv_zero) % 300 == 1)
    {
        const double n = (mv_used + mv_zero) > 1 ? 300.0 : 1.0;
        logf("engine: motion vectors %lld of %lld pairs (scale %.2f), wait for the search %.2f ms, ours %.2f ms", mv_used, mv_used + mv_zero, scale, w_before / n, w_ours / n);
        w_before = w_ours = 0;
    }
}
static int engine_call(int a, uint64_t ida, int b, uint64_t idb, int out, float t)
{
    phase_now = t;
    bool fail = false;
    guard_fault(engine_model, fail);
    if (fail) return -1;
    LONGLONG g0 = qpc();
    Engine &e = use_alt ? alt : engine;
    // 1.0.4 (12-03): DLSS FG keeps going while VFG makes the pictures: every picture of every pair (written over by VFG's).
    // Night tests (GTA6 replay, DLSS FG 3x, fast scene by VFG then a slow one): fed once a pair (only its first picture), the
    // first DLSS FG pair after it came out melted toward a picture seconds old (8 of 421 made, every run, 3x and 4x); not fed,
    // none melted but the original stood 3 times in a row there (5 stops); fed every picture: none of either, latency +1.5 ms.
    // PKAPP_ALT_FEED (tests): 0 not fed, 1 once a pair.
    static uint64_t fed;
    static const int feed_mode = [] { wchar_t v[4] = {}; return GetEnvironmentVariableW(L"PKAPP_ALT_FEED", v, 4) ? v[0] - L'0' : 2; }();
    // 12-07: AMD FSR FG only. DLSS FG took the same motion but made the same pictures (x1, x-1, zero and x50 within 0.05): it
    // follows its own optical flow on video (no depth, no camera).
    if (mv_uav && !use_alt && (engine_family() == FAMILY_AMDFG || engine_family() == FAMILY_DLSSG || engine_family() == FAMILY_FSR3)) { extra_mv_smooth_default(engine_family() != FAMILY_DLSSG); mv_prepare(a, ida, b, idb); }
    LONGLONG d0 = qpc(); bool timed = false;
    if (use_alt && feed_mode == 2) { engine.generate(a, ida, b, idb, out, t); timed = true; } // every picture of the pair
    else if (use_alt && feed_mode == 1 && fed != idb) { fed = idb; engine.generate(a, ida, b, idb, out, t); timed = true; }
    else if (!use_alt) fed = idb;
    if (timed) dlssg_took(ms_of(qpc() - d0));
    const bool hl = !use_alt && hl_used && engine_family() == FAMILY_VFG;
    if (hl && !(hudlayer_has(a, ida) && hudlayer_has(b, idb))) // started early, or generation just switched on: as they are
    {
        AcquireSRWLockExclusive(&gl.l);
        if (!hudlayer_has(a, ida)) hudlayer_plain(ctx, a, ida, tex[a]);
        if (!hudlayer_has(b, idb)) hudlayer_plain(ctx, b, idb, tex[b]);
        UINT64 m = gpu_mark();
        ReleaseSRWLockExclusive(&gl.l);
        gpu_wait(m);
    }
    const bool hl_pair = hl && hudlayer_pair(ida, b, idb); // nothing taken out (it rests): the engine knows the older picture already
    if (!use_alt) d0 = qpc();
    // the older picture lost other things as the newer one of the pair before: a number of its own, so the engine reads it again
    const bool rp = !use_alt && engine_family() == FAMILY_RIFE && rife_protect_mode();
    pop_rule = 0;
    rf_now = false;
    if (rp) e.protect_want((tune.text && rife_protect_mode() != 4 ? 1 : 0) | (rf_s && (tune.hud || tune.text || ov_mode()) && rife_protect_mode() != 3 ? 2 : 0));
    int r = e.generate(a, hl_pair ? ida | 1ull << 62 : ida, b, idb, out, t);
    if (hl_pair && !r)
    {
        AcquireSRWLockExclusive(&gl.l);
        UINT64 m = hudlayer_paste(ctx, rtv[out], a, ida, b, idb, srvTex[a], srvTex[b], t) && !per_pair_picture ? gpu_mark() : 0;
        ReleaseSRWLockExclusive(&gl.l);
        if (m) gpu_wait(m); // 2x shows this very picture; 3x and 4x copy it and wait there
    }
    if (rp && !r)
    {
        const int got = e.protect(pop_box);
        pop_rule = got & 3;
        rf_now = (got & 4) != 0;
        static uint64_t seen;
        static int found, told;
        if (pop_rule && seen != idb) { seen = idb; found++; }
        static LONGLONG said;
        if (pop_rule && found != told && ms_of(qpc() - said) > 5000) { said = qpc(); told = found; logf("text: a panel was replaced, taken from the newer picture (box %d %d %d %d, %d so far)", pop_box[0], pop_box[1], pop_box[2], pop_box[3], found); }
    }
    if (!use_alt && !r && alt_ok) dlssg_took(ms_of(qpc() - d0));
    if (!r)
    {
        const double wall = ms_of(qpc() - g0), model = e.stage_ms(1), in = e.stage_ms(0), out_ms = e.stage_ms(2);
        const bool ahead = !use_alt && engine_family() == FAMILY_VFG && in == 0 && out_ms == 0; // made in the background before
        const double work = model >= 0 ? model + std::max(0.0, out_ms) : wall;
        if (per_pair_picture) { if (!ahead) { pair_work += work; pair_calls++; } }
        else { picture_add(work); num.picture_wall.add(wall); }
        last_engine_wall = wall;
        if (!per_pair_picture) { // PKAPP_STATS: 2x, where the time of a picture goes (12-10)
            static const bool on = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) != 0;
            static LONGLONG said; static double s_wall, s_in, s_model, s_out, s_pre; static int s_n;
            s_wall += wall; s_in += in; s_model += model; s_out += out_ms; s_pre += ms_of(d0 - g0); s_n++;
            if (on && ms_of(qpc() - said) > 2000) { said = qpc(); logf("pictures: %d, a picture %.2f ms: before the engine %.2f, in %.2f, model %.2f, out %.2f", s_n, s_wall / s_n, s_pre / s_n, s_in / s_n, s_model / s_n, s_out / s_n); s_wall = s_in = s_model = s_out = s_pre = 0; s_n = 0; }
        }
    }
    for (int k = 0; k < 3; k++) stage_sum[k] += e.stage_ms(k);
    stage_calls++;
    return r;
}
static void measure_late(Job &j) // after the original was presented
{
    if (!j.late) return;
    j.late = false;
    WaitForSingleObject(shown_event, 3);
    wait_until(qpc() + ticks_of(0.8)); // and is on its way to the screen
    AcquireSRWLockExclusive(&gl.l);
    measure(j.a, j.b, j.fresh);
    ReleaseSRWLockExclusive(&gl.l);
}
// The engine was faster than the cable: waits for the last lines. What became of the picture.
static LONG early_wait(Job &j)
{
    if (!j.early) return EARLY_COMPLETE;
    if (ahead.state == EARLY_WAITING) WaitForSingleObject(ahead.full, 12);
    LONG s = InterlockedCompareExchange(&ahead.state, EARLY_NOTHING, EARLY_WAITING); // nothing came in time
    if (s == EARLY_WAITING) s = EARLY_NOTHING;
    if (s == EARLY_COMPLETE || s == EARLY_ORIGINAL)
    {
        j.arrival = ahead.arrival;
        j.seen = j.idb; // the engine knows it, with guessed lines, by this number
        j.idb = ahead.id;
        j.fresh = ahead.fresh;
        j.early = false;
        if (!wait_converted(j.b)) s = EARLY_NOTHING;
        j.early = true;
    }
    else { static int said; if (said++ < 20) logf("video: started early for nothing"); }
    InterlockedExchange(&ahead.state, EARLY_NONE);
    return s;
}
// What the next original will probably look like (only its lowest lines are ever used, see early_start).
static void predict(Job &j)
{
    if (!tune.early || repair_on() || !pred || bench_on || engine_family() == FAMILY_EXTRA || !extra_prepared() || num.generate.get() > 0.5 * src_ms) { pred_of = 0; return; }
    wait_until(qpc() + ticks_of(0.4)); // the made picture is on its way to the screen
    if (even_mode()) flip_gap(2.5); // 1.0.4: the motion search below is GPU work too
    // These models continue from the picture they saw last: they get the finished one, or they would start afresh with every picture (and
    // only mix the two originals then).
    if (j.seen && (engine_family() == FAMILY_FSR3 || engine_family() == FAMILY_AMDFG)) engine.generate(j.b, j.seen, j.b, j.idb, OUT0 + (j.out ^ 1), 0.5f);
    AcquireSRWLockExclusive(&gl.l);
    if (extra_size(dev, ctx, W, H, extra_lines))
    {
        if (nr_wanted() && nr_fed_slot >= 0 && nr_fed_slot != j.b) { pred_of = 0; ReleaseSRWLockExclusive(&gl.l); return; } // DLSS 5 fed a newer original already: feeding this one again would run the motion backwards
        if (!(nr_wanted() && nr_fed_slot == j.b)) // DLSS 5 already fed this original to the motion search (1.0.4): not twice
        {
            if (fed_of != j.ida || j.fresh) extra_forget();
            extra_feed(ctx, srvTex[j.b], false);
        }
        fed_of = j.idb;
        if (extra_ready())
        {
            ExtraProtect p = {s_map, t_bits[text_turn].s, t_block.s, tune.hud && hud_sources >= 31, tune.text && text_pairs >= 1, text_dh && H >= 2000 ? 2u : 1u, (unsigned)text_dw / 4, (unsigned)text_dh / 4, (unsigned)text_dw, (unsigned)text_dh};
            extra_draw(ctx, pred_rtv, srvTex[j.a], srvTex[j.b], 1.f, 1.f, p);
            pred_of = j.idb;
        }
        ctx->Flush();
    }
    ReleaseSRWLockExclusive(&gl.l);
}
static DWORD WINAPI worker_main(void *)
{
    DWORD k = 0;
    AvSetMmThreadCharacteristicsW(L"Games", &k);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (WaitForSingleObject(job_wake, INFINITE) == WAIT_OBJECT_0 && !stop_all)
    {
        if (!busy) continue;
        Job j = job;
        { // 1.0.5 tests (PKAPP_STATS): how many pairs count as hard (steady_phase)
            static int on = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) ? 1 : 0, n, h;
            if (on && j.gen && ++n) { h += j.hard; if (n == 300) { logf("pairs: %d of 300 hard (usual change %.1f)", h, usual_change); n = h = 0; } }
        }
        bool ready = (!j.gen || wait_converted(j.a)) && wait_converted(j.b, j.fence);
        double ready_ms = ms_of(qpc() - j.arrival);
        if (!j.early) num.ready.add(ready_ms);
        num.ahead.add(j.early ? 100 : 0);
        bool made = false, tried = false;
        if (ready && j.gen && engine_family() == FAMILY_EXTRA)
        {
            // extrapolation: the original goes out now, the guessed pictures follow it in even steps
            LONGLONG t0 = qpc();
            ResetEvent(shown_event);
            post(j.b, 0, t0, j.arrival, j.idb * 2);
            last_due = t0;
            measure_late(j);
            for (int i = 1; i < j.m && extra_ready(); i++)
            {
                int target = j.m > 2 ? MULTI0 + MSET * j.set + i - 1 : OUT0 + j.out;
                AcquireSRWLockExclusive(&gl.l);
                ExtraProtect p = {s_map, t_bits[text_turn].s, t_block.s, tune.hud && hud_sources >= 31, tune.text && text_pairs >= 1, text_dh && H >= 2000 ? 2u : 1u, (unsigned)text_dw / 4, (unsigned)text_dh / 4, (unsigned)text_dw, (unsigned)text_dh};
                extra_draw(ctx, rtv[target], srvTex[j.a], srvTex[j.b], (float)(j.rate * i / j.m), (float)j.past, p);
                UINT64 mark = gpu_mark();
                ReleaseSRWLockExclusive(&gl.l);
                if (!gpu_wait(mark)) break;
                if (video_hook) video_hook(target, j.a, j.b);
                if (i == 1) { num.picture.add(ms_of(qpc() - t0)); num.generate.add(ms_of(qpc() - t0)); num.made.add(ms_of(qpc() - j.arrival)); }
                if (i == 1 && bench_on && bench_n < BENCH_MAX) { bench_sample[bench_n] = {(float)ready_ms, (float)ms_of(qpc() - t0), (float)ms_of(qpc() - j.arrival)}; InterlockedIncrement(&bench_n); }
                post(nr_finish(target, j.b, j.b, 1), 1, t0 + ticks_of(src_ms * i / j.m), j.arrival, j.idb * 2 + 1);
                made = true;
            }
            num.share.clear();
            num.hud.clear();
            if (made) speed_check(ms_of(qpc() - j.arrival));
            num.made_count = num.made_count + (made ? 1 : 0);
            made_with_engine = made_with_engine + 1;
            InterlockedExchange(&busy, 0);
            continue;
        }
        if (ready && j.gen && TryAcquireSRWLockExclusive(&engine_lock.l))
        {
            if (alt_ok) // DLSS FG: fast motion by VFG (see alt)
            {
                static const double local_at = [] { wchar_t v[16] = {}; return GetEnvironmentVariableW(L"PKAPP_ALT_LOCAL", v, 16) ? _wtof(v) : 18.0; }(); // tests
                if (j.diff > 8.0 || (local_at > 0 && j.local > local_at)) alt_until = qpc() + ticks_of(500);
                static const bool warm = [] { wchar_t v[4] = {}; return GetEnvironmentVariableW(L"PKAPP_ALT_WARM", v, 4) && v[0] == L'1'; }(); // tests
                static uint64_t warm_pair;
                static bool was_want;
                bool want = qpc() < alt_until;
                if (warm && was_want && !want) warm_pair = j.ida; // the first pair after VFG: VFG once more (DLSS FG is fed)
                was_want = want;
                use_alt = want || (warm && warm_pair == j.ida);
                if (bench_alone) use_alt = false; // 12-28: the timing for the score is DLSS FG alone (VFG went off and on by itself: 1.7 or 3.8 ms, score 929-1885 on the same card); the table and what is recommended stay as in a game
                else if (alt_too_heavy() || alt_paused()) use_alt = false; // 1.1.0: a slow card with a fast game or DLSS 5 (see alt_too_heavy)
                static const bool stats = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) != 0;
                static int n, by; static LONGLONG said;
                n++; by += use_alt;
                if (stats && ms_of(qpc() - said) > 2000) { said = qpc(); logf("alt: %d of %d pairs by NVIDIA VFG (fast motion), DLSS FG %.2f ms a picture", by, n, dlssg_ms); n = by = 0; }
            }
            else use_alt = false;
            if (num.engine_state == 2)
            {
                tried = true;
                LONGLONG t0 = qpc(), first = 0, step = 0;
                const double gap0 = gap_sum;
                const int gc_two = j.m == 2 ? game_count(j) : 0; // 12-03: 2x, a long pair may get two pictures (the 3x/4x way below)
                if (j.m > 2 || gc_two > 2)
                {
                    int base = MULTI0 + MSET * j.set, n = 0;
                    const int gc = j.m == 2 ? gc_two : game_count(j), mk = gc ? gc : j.m; // 1.0.4: pictures of this pair (game time: by its length)
                    const bool gt = gc > 0;
                    bool skip = false;
                    double each = src_ms / j.m * share_now() / 50.0, hz_ms = num.hz_mhz > 0 ? 1000000.0 / num.hz_mhz : 0;
                    // Two pictures closer than a refresh: with variable refresh part of the first stays on the screen, and when Windows
                    // composes the window (a window, or anything over the full screen) only the newer one is shown at all.
                    // So never closer than a refresh; if the pictures do not fit that way, evenly over the interval.
                    // (with V-Sync the pictures would wait in line anyway, and a full line loses one)
                    // DLSS FG makes its pictures only at 1/m, 2/m...: shown closer together than that, the motion would speed up and
                    // slow down (11-30), so they go out evenly
                    if (engine_family() != FAMILY_RIFE && engine_family() != FAMILY_VFG) each = src_ms / j.m;
                    if (hz_ms > 0 && each < hz_ms + 0.1)
                        each = j.m * (hz_ms + 0.1) < src_ms ? hz_ms + 0.1 : src_ms / j.m;
                    // a picture is posted when it is made: spaced closer than they take to make, they bunch up again
                    double per = num.generate.get() / (j.m - 1);
                    if (per > each) each = std::min(per * 1.05, src_ms / j.m);
                    each = vrr_slot(each, j.m); // 12-05: G-SYNC, latency first: equal slots
                    { static ULONGLONG dbg; if (GetEnvironmentVariableW(L"PKAPP_EACHLOG", nullptr, 0) && GetTickCount64() - dbg > 2000) { dbg = GetTickCount64(); logf("each: %.2f src %.2f m %d share %ld even %d per %.2f hz %.2f gc %d", each, src_ms, j.m, share_now(), (int)even_mode(), per, hz_ms, gc); } }
                    // 1.0.5: started early (3x, 4x): the first made picture now, from the picture as far as it is here (the rest guessed);
                    // the others after the last lines, from the whole picture, while the first one is on the screen. All of them before
                    // the last lines made the first one later than not starting early at all (10 ms of making, 5 ms of lines left).
                    bool pre1 = false, lost = false;
                    // 1.0.5 (12-02): made one by one while the first was already on the screen, VFG (CUDA) kept the GPU busy right when
                    // the next flips were due: PresentMon on the 5080, presents 8.33 ms sd 0.07 but displayed 0.4-2.4 ms after them,
                    // refreshes 6.8-9.7 ms in a 4-picture cycle (a 30 Hz pulse of G-SYNC brightness, and judder). Fixed by flip_gap()
                    // before each picture (refreshes 7.5-9.2 ms: 31% -> 91-97%, latency the same 26 ms). All made pictures first and
                    // then shown was as even, but 8 ms later.
                    float phase1 = 0;
                    double making = 0; // ms in the engine
                    per_pair_picture = true; // 12-05
                    pair_work_start();
                    if (j.early)
                    {
                        if (even_mode()) flip_gap(engine_ms + 0.3); // 1.0.5
                        LONGLONG g0 = qpc();
                        if (!engine_call(j.a, j.ida, j.b, j.idb, OUT0 + j.out, gt ? steady_phase(j, 1.f / (float)mk) : steady_phase(j, phase_before(shown_before(each) * (j.m - 1), 1.f / (float)j.m))))
                        {
                            making += ms_of(qpc() - g0);
                            first_ms = first_ms ? 0.9 * first_ms + 0.1 * std::min(50.0, ms_of(qpc() - g0)) : std::min(50.0, ms_of(qpc() - g0));
                            phase1 = phase_now;
                            AcquireSRWLockExclusive(&gl.l);
                            made_check(j.a, j.b, OUT0 + j.out, j.hard);
                            ReleaseSRWLockExclusive(&gl.l);
                            if (even_mode()) flip_gap(1.2);
                            pre1 = compose(base, OUT0 + j.out, j.a, j.b) || copy_texture(base, OUT0 + j.out);
                        }
                        LONG how = early_wait(j); // the last lines: the real arrival, its DLSS 5, the cut check
                        if (how != EARLY_COMPLETE)
                        {
                            // another picture than the one guessed (a cut, the camera somewhere else): nothing made is shown, and that is
                            // not a failure of the engine (three in a row would open it again). As with 2x below: a cut shows the
                            // original at once (ready); nothing at all leaves it to the capture side, which shows the picture itself.
                            lost = true;
                            tried = false;
                            ready = how == EARLY_ORIGINAL;
                        }
                        j.early = false; // handled here
                    }
                    for (int i = 1; i < mk && !lost; i++)
                    {
                        if (gt && i > 1 && first && first + step * (i - 1) < qpc() + ticks_of(engine_ms - 3.0)) { ct_late = std::max(ct_late, ms_of(qpc() - first - step * (i - 1)) + engine_ms + 0.5); ct_lost = true; n = i; continue; } // 1.0.4: too late to be seen at its moment
                        UINT64 owe = 0; // 1.0.5: with DLSS 5 one wait for both
                        float ph = phase1;
                        int from = base + i - 1; // 12-24: where the picture is that DLSS 5 is laid over
                        if (!(i == 1 && pre1))
                        {
                            if (i == 1) step_at(0, j.arrival);
                            if (even_mode()) flip_gap(engine_ms + 0.3); // 1.0.5
                            if (i == 1) step_at(1, j.arrival);
                            LONGLONG g0 = qpc();
                            if (engine_call(j.a, j.ida, j.b, j.idb, OUT0 + j.out, gt ? steady_phase(j, (float)i / (float)mk) : steady_phase(j, phase_before(shown_before(each) * (j.m - i), (float)i / (float)j.m)))) break;
                            making += ms_of(qpc() - g0);
                            if (i == 1) step_at(2, j.arrival);
                            if (i == 1) first_ms = first_ms ? 0.9 * first_ms + 0.1 * std::min(50.0, ms_of(qpc() - g0)) : std::min(50.0, ms_of(qpc() - g0));
                            ph = phase_now;
                            if (i == 1) { AcquireSRWLockExclusive(&gl.l); made_check(j.a, j.b, OUT0 + j.out, j.hard); ReleaseSRWLockExclusive(&gl.l); step_at(3, j.arrival); } // 1.0.5
                            if (even_mode()) flip_gap(1.2); // 1.0.4: the copy / HUD pass after it is GPU work too (live: present to screen p95 1.15 -> 2.05 ms without)
                            const bool dl = nr_will(j.a, j.b);
                            if (!compose(base + i - 1, OUT0 + j.out, j.a, j.b, dl ? &owe : nullptr))
                            {
                                if (dl) from = OUT0 + j.out; // DLSS 5 draws a picture of its own: the copy (and the wait for it) was for nothing
                                else if (!copy_texture(base + i - 1, OUT0 + j.out)) break;
                            }
                            if (i == 1) step_at(4, j.arrival);
                        }
                        n = i;
                        if (ph > 0.55f && nr_owed == j.b) { AcquireSRWLockExclusive(&gl.l); nr_settle_now(); ReleaseSRWLockExclusive(&gl.l); }
                        int show = nr_finish(from, j.a, j.b, ph, owe);
                        if (show == from && from != base + i - 1) { if (!copy_texture(base + i - 1, from)) break; show = base + i - 1; } // not drawn after all
                        LONGLONG now = qpc();
                        if (i == 1 && !pre1) step_at(5, j.arrival);
                        if (i == 1)
                        {
                            lead(ms_of(now - j.arrival));
                            num.made.add(ms_of(now - j.arrival));
                            LONGLONG want = j.arrival + ticks_of(lead_ms);
                            first = std::max(want, now);
                            if (last_due && first < last_due + ticks_of(gap_after_original())) first = last_due + ticks_of(gap_after_original());
                            step = ticks_of(each);
                            first = on_timeline(first, step, now, last_due); // 1.0.5
                            num.share.add(each); // how long each made picture stays (shown in the overlay)
                            skip = first - want > ticks_of(src_ms * 0.5);
                            if (gt) game_time(j, mk, now, last_due, first, step, skip);
                        }
                        if (gt && i > 1) ct_late = std::max(ct_late, ms_of(now - first - step * (i - 1)) + 0.5); // 1.0.5: ready after its moment
                        if (gt && first + step * (i - 1) < now - ticks_of(3.0)) ct_lost = true;
                        if (!skip && !(gt && first + step * (i - 1) < now - ticks_of(3.0))) post(show, 1, first + step * (i - 1), j.arrival, j.idb * 2 - 1, ph);
                        if (i == 1) (use_alt ? alt : engine).go(); // 12-25: the next one, now that the first is finished (it waited 1.5 ms behind it)
                        if (i == 1 && nr_owed == j.b) { AcquireSRWLockExclusive(&gl.l); nr_think(ctx4); ctx->Flush(); ReleaseSRWLockExclusive(&gl.l); }
                    }
                    num.generate.add(ms_of(qpc() - t0));
                    // 12-12 (3070 18th): the benchmark's 3x / 4x runs logged gen=0.00 (no sample here); a made picture's share of the pair
                    if (bench_on && bench_n < BENCH_MAX) { bench_sample[bench_n] = {0.0f, (float)((ms_of(qpc() - t0) - gap_since(gap0)) / std::max(1, (int)mk - 1)), (float)(ms_of(qpc() - j.arrival) - gap_since(gap0))}; InterlockedIncrement(&bench_n); }
                    { // PKAPP_STATS: where the time of a 3x/4x pair goes
                        static const bool on = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) != 0;
                        static LONGLONG said; static double tot, mk_sum, gaps; static int pairs;
                        tot += ms_of(qpc() - t0); mk_sum += making; gaps += gap_waited; gap_waited = 0; pairs++;
                        if (on && ms_of(qpc() - said) > 2000 && pairs && stage_calls)
                        {
                            said = qpc();
                            logf("pairs: %d x%d, a pair %.1f ms: engine %.1f (in %.2f, model %.2f, out %.2f a picture), waits for flips %.1f, rest %.1f, first %.1f", pairs, mk, tot / pairs, mk_sum / pairs, stage_sum[0] / stage_calls, stage_sum[1] / stage_calls, stage_sum[2] / stage_calls, gaps / pairs, (tot - mk_sum - gaps) / pairs, first_ms);
                            tot = mk_sum = gaps = 0; pairs = 0; stage_sum[0] = stage_sum[1] = stage_sum[2] = 0; stage_calls = 0;
                        }
                    }
                    per_pair_picture = false;
                    if (making > 0 && mk > 1) num.picture_wall.add(making / (mk - 1));
                    if (making > 0 && mk > 1) pair_work_end(mk - 1); // 12-05: one picture's time, as shown
                    if (making > 0) engine_ms = 0.9 * engine_ms + 0.1 * std::min(50.0, making / (mk - 1)); // 1.0.5: one picture's time (early start)
                    if (n == mk - 1)
                    {
                        made = true;
                        LONGLONG orig = skip ? std::max(first, j.arrival + ticks_of(lead_ms) + ticks_of(src_ms * 0.5)) : first + step * (mk - 1);
                        post(j.b, 0, orig, j.arrival, j.idb * 2);
                        last_due = orig;
                        ct_prev = gt ? ct_cur : on_card_clock(j.arrival);
                        ct_expect = gt ? orig + step + ticks_of(1.0) : 0;
                        flow_check(ms_of(qpc() - j.arrival) - (engine_family() == FAMILY_RIFE ? gap_since(gap0) : 0.0));
                        predict(j); // 1.0.5: so that the next original can start early (3x, 4x)
                    }
                }
                else if ((even_mode() ? flip_gap(engine_ms + 0.3) : (void)0), !engine_call(j.a, j.ida, j.b, j.idb, OUT0 + j.out, video_tune > 100 ? video_tune / 100.f : steady_phase(j, phase_before(shown_before(share_ms()), 0.5f))))
                {
                    made = true;
                    LONGLONG t1 = qpc();
                    const double gap_made = gap_since(gap0);
                    num.generate.add(ms_of(t1 - t0));
                    engine_ms = 0.9 * engine_ms + 0.1 * std::min(50.0, gap2() && last_engine_wall > 0 ? last_engine_wall : ms_of(t1 - t0));
                    int show = OUT0 + j.out;
                    AcquireSRWLockExclusive(&gl.l);
                    made_check(j.a, j.b, show, j.hard); // 1.0.5
                    ReleaseSRWLockExclusive(&gl.l);
                    if (j.early && tune.early > 1 && !nr_wanted()) // the made picture does not even wait for the last lines (with DLSS 5 it does)
                    {
                        UINT64 owe = 0; // 1.0.5: with DLSS 5 one wait for both
                        if (compose(HUD0 + j.out, show, j.a, j.b, nr_will(j.a, j.b) ? &owe : nullptr)) show = HUD0 + j.out;
                        show = nr_finish(show, j.a, j.b, phase_now, owe);
                        LONGLONG now = qpc();
                        num.hud.add(ms_of(now - t1));
                        num.made.add(ms_of(now - j.arrival));
                        lead(ms_of(now - j.arrival));
                        LONGLONG mid = std::max(j.arrival + ticks_of(lead_ms), now);
                        if (last_due && mid < last_due + ticks_of(gap_after_original())) mid = last_due + ticks_of(gap_after_original());
                        double share = share_ms();
                        mid = on_timeline(mid, ticks_of(share), now, last_due); // 1.0.5
                        num.share.add(share);
                        const int gc2 = gc_two; // 1.0.4: 2x on game time too
                        LONGLONG st = ticks_of(share);
                        bool late2 = false;
                        if (gc2 > 0) { game_time(j, 2, now, last_due, mid, st, late2); late2 = mid < now - ticks_of(3.0); if (late2 && late_show(mid + st, st, qpc())) { mid = qpc(); late2 = false; } }
                        if (pres_log()) logf("plog made2e late2=%d mid-now=%.1f", (int)late2, ms_of(mid - now));
                        if (!late2) post(show, 1, mid, j.arrival, j.idb * 2 - 1, phase_now);
                        LONG how = early_wait(j);
                        if (how == EARLY_COMPLETE || how == EARLY_ORIGINAL)
                        {
                            LONGLONG orig = std::max(qpc(), mid + st);
                            if (gc2 > 0) ct_late = std::max(ct_late, ms_of(qpc() - (mid + st)) + 0.5); // 1.0.5: the original came after its moment
                            post(j.b, 0, orig, j.arrival, j.idb * 2);
                            last_due = orig;
                            ct_prev = gc2 > 0 ? ct_cur : on_card_clock(j.arrival);
                            ct_expect = gc2 > 0 ? orig + st + ticks_of(1.0) : 0;
                            if (how == EARLY_COMPLETE) predict(j);
                        }
                        flow_check(ms_of(t1 - t0) + 0.5 - (engine_family() == FAMILY_RIFE ? gap_made : 0.0));
                        j.early = false; // done
                    }
                    else
                    {
                    LONG how = early_wait(j);
                    if (how == EARLY_COMPLETE) {
                    UINT64 owe = 0; // 1.0.5: with DLSS 5 one wait for both (not for the test hook, which looks at the picture first)
                    if (compose(HUD0 + j.out, show, j.a, j.b, nr_will(j.a, j.b) && !video_hook ? &owe : nullptr)) show = HUD0 + j.out;
                    if (video_hook) video_hook(show, j.a, j.b);
                    show = nr_finish(show, j.a, j.b, phase_now, owe);
                    LONGLONG now = qpc();
                    num.hud.add(ms_of(now - t1));
                    num.made.add(ms_of(now - j.arrival));
                    if (bench_on && bench_n < BENCH_MAX) { bench_sample[bench_n] = {(float)ready_ms, (float)(ms_of(t1 - t0) - gap_made), (float)(ms_of(now - j.arrival) - gap_since(gap0))}; InterlockedIncrement(&bench_n); }
                    lead(ms_of(now - j.arrival));
                    LONGLONG want = j.arrival + ticks_of(lead_ms), mid = std::max(want, now), half = ticks_of(src_ms * 0.5);
                    if (last_due && mid < last_due + ticks_of(gap_after_original())) mid = last_due + ticks_of(gap_after_original());
                    double share = share_ms();
                    mid = on_timeline(mid, ticks_of(share), now, last_due); // 1.0.5
                    num.share.add(share);
                    bool skip = mid - want > half;
                    LONGLONG orig = skip ? std::max(mid, want + half) : mid + ticks_of(share);
                    const int gc2 = gc_two; // 1.0.4: 2x on game time too
                    LONGLONG st = 0;
                    if (gc2 > 0) { game_time(j, 2, now, last_due, mid, st, skip); skip = mid < now - ticks_of(3.0); orig = mid + st; if (skip && late_show(orig, st, qpc())) { mid = qpc(); skip = false; } }
                    if (pres_log()) logf("plog made2 skip=%d gc=%d mid-now=%.1f want-now=%.1f half=%.1f last_due-now=%.1f orig-now=%.1f st=%.1f", (int)skip, gc2, ms_of(mid - now), ms_of(want - now), ms_of(half), last_due ? ms_of(last_due - now) : 0.0, ms_of(orig - now), ms_of(st));
                    if (!skip) post(show, 1, mid, j.arrival, j.idb * 2 - 1, phase_now);
                    post(j.b, 0, orig, j.arrival, j.idb * 2);
                    last_due = orig;
                    ct_prev = gc2 > 0 ? ct_cur : on_card_clock(j.arrival);
                    ct_expect = gc2 > 0 ? orig + st + ticks_of(1.0) : 0;
                    flow_check((j.early ? ms_of(qpc() - t0) : ms_of(qpc() - j.arrival)) - (engine_family() == FAMILY_RIFE ? gap_since(gap0) : 0.0));
                    predict(j);
                    }
                    else if (how == EARLY_ORIGINAL) { LONGLONG now = qpc(); post(j.b, 0, now, j.arrival, j.idb * 2); last_due = now; ct_prev = on_card_clock(j.arrival); ct_expect = 0; }
                    }
                }
                else
                {
                    static int said;
                    if (said++ < 5) logf("engine: generate failed %s", engine.error());
                }
            }
            ReleaseSRWLockExclusive(&engine_lock.l);
        }
        if (j.early && !made) // the engine failed: the original as soon as it is there
        {
            LONG how = early_wait(j);
            ready = how == EARLY_COMPLETE || how == EARLY_ORIGINAL;
        }
        if (made) { num.made_count = num.made_count + 1; gen_fail = 0; made_with_engine = made_with_engine + 1; }
        else if (tried && ++gen_fail == 3) video_engine_restart(); // not a single slip: open the engine again
        else if (ready)
        {
            LONGLONG now = qpc();
            ResetEvent(shown_event);
            post(j.b, 0, now, j.arrival, j.idb * 2); // generation off, loading, a cut or a failure: the original as it is
            last_due = now;
            // night sweep: the pair after a cut counted from the original before the cut (66 ms): its pictures 16.7 ms apart and D
            // 36 ms for 2 s. The cut is the start of the next pair.
            ct_prev = on_card_clock(j.arrival);
            ct_expect = 0;
        }
        if (j.late) measure_late(j);
        if (nr_wanted() && have_nr) // the pictures are on their way: now the network may look at the newest one
        {
            AcquireSRWLockExclusive(&gl.l);
            nr_think(ctx4);
            ctx->Flush();
            ReleaseSRWLockExclusive(&gl.l);
        }
        InterlockedExchange(&busy, 0);
    }
    return 0;
}

// ---- setup thread ----
std::string video_engine_error()
{
    AcquireSRWLockShared(&reason_lock.l);
    std::string s = engine_reason;
    ReleaseSRWLockShared(&reason_lock.l);
    return s;
}
static int monitor_mhz();
static DWORD WINAPI setup_main(void *)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (tune.nr) nr_prepare();
    if (const auto *m = model_by_id(tune.model); m && m->family == FAMILY_VFG && tune.text) hudlayer_prepare(false);
    if (dev) extra_init(dev); // not while a picture waits
    int failed_model = -1, failed_h = 0;
    while (!stop_all)
    {
        WaitForSingleObject(setup_wake, 300);
        if (stop_all) break;
        static ULONGLONG vrr_checked;
        if (GetTickCount64() - vrr_checked > 3000) { vrr_checked = GetTickCount64(); { int v = vrr_state(window); if (v >= 0 || !num.vrr_known) num.vrr = v; if (v >= 0) num.vrr_known = 1; } /* 1.0.4: a passing failure (-1) keeps the last answer */ if (num.hz_mhz) num.hz_mhz = monitor_mhz(); LONG was = num.hdr; static int pretend = GetEnvironmentVariableW(L"PKAPP_HDR", nullptr, 0) ? 2 : 0; /* tests: only this window's own output */ num.hdr = pretend ? pretend : hdr_state(window); if (num.hdr == 2 && (was != 2 || !num.hdr_peak)) num.hdr_peak = (LONG)std::min(4000.f, std::max(0.f, hdr_peak(window))); }
        int want = tune.model, w = W, h = H;
        card_priority();
        if (w <= 0 || !tex[0]) continue;
        { // the trial of DLSS 5
            static int nw, nh, ns = -1, nl = -1, nk = -1, nc = -1, nm = -1, nli = -1, again;
            static bool was, trying, nlone;
            bool asked = tune.nr && (!bench_running || bench_nr);
            int lines = tune.nr_size == 0 ? 720 : tune.nr_size == 1 ? 1080 : 4320;
            static const int lines_test = [] { wchar_t e[8]; return GetEnvironmentVariableW(L"PKAPP_NR_LINES", e, 8) ? _wtoi(e) : 0; }(); // tests
            // 12-31: over a game on this card, 1080 lines of DLSS 5 were what no longer fitted in its memory (5080, Forza at 4K: 200 MB more, and
            // the game went from 76 to 44 fps with 12 GB a second over PCIe). At 720 the picture is the same to the eye (01-01: 1080, 800 and 720 side by side; about 1 fps less taken from the game than at 800).
            if (light && lines == 1080) lines = 720;
            if (lines_test) lines = lines_test;
            bool other = nw != w || nh != h || ns != tune.nr_style || nl != lines || nk != nr_step_of().layers || nc != nr_choice() || nm != tune.nr_model || nli != tune.nr_light || nlone != (light != 0);
            if (!asked || other) { InterlockedExchange(&nr_bad, 0); again = 0; }
            if (trying && (!asked || nr_good > 60)) { trying = false; ini_set(L"nr_trying", 0); } // it works
            bool on = nr_wanted();
            if (!on && was)
            {
                nr_close();
                was = false;
                nw = 0;
                AcquireSRWLockExclusive(&gl.l);
                have_nr = false;
                free_textures(NRO0, TEXTURES);
                ReleaseSRWLockExclusive(&gl.l);
            }
            if (on && have_nr && nro_full != nro_want())
            {
                AcquireSRWLockExclusive(&gl.l);
                have_nr = false;
                free_textures(NRO0, TEXTURES);
                ReleaseSRWLockExclusive(&gl.l);
            }
            if (on && !have_nr)
            {
                AcquireSRWLockExclusive(&gl.l);
                if (w == W && h == H && tex[0]) { have_nr = make_nro(); if (!have_nr) free_textures(NRO0, TEXTURES); }
                ReleaseSRWLockExclusive(&gl.l);
            }
            if (on && have_nr && (!was || other || !nr_ready(w, h)))
            {
                if (was && !other && nr_good < 300) again++; // stopped soon after it was opened
                else again = 0;
                was = true;
                nw = w;
                nh = h;
                ns = tune.nr_style;
                nl = lines;
                nk = nr_step_of().layers;
                nc = nr_choice();
                nm = tune.nr_model;
                nli = tune.nr_light;
                nlone = light != 0;
                InterlockedExchange(&nr_good, 0);
                trying = true;
                ini_set(L"nr_trying", 1); // if the program does not survive this, it is off at the next start
                std::string why = fence ? nr_open(dev, adapter, w, h, lines, ns, nk, nm, nli / 100.f, nlone) : "Direct3D 11.4";
                if (why.empty() && again > 2) { why = "it stops again and again"; nr_close(); }
                if (!why.empty())
                {
                    trying = false;
                    ini_set(L"nr_trying", 0);
                    InterlockedExchange(&nr_bad, 1);
                }
                AcquireSRWLockExclusive(&reason_lock.l);
                nr_reason = why;
                ReleaseSRWLockExclusive(&reason_lock.l);
            }
        }
        // 12-12 (user: only what is set to automatic is lowered by itself; DLSS 5's processing size has no automatic): kept, the home
        // screen says so. PKAPP_NR_SIZE_LOWER=1: lowered as before (1.0.4).
        { // 1.0.4: DLSS 5 that cannot keep up (over 60% of the source interval for 4 s) goes one processing size down, with a notice.
          // On a 3070 with 4K pictures: "Fast" 720p ~9 ms, "Normal" 1080p 38 fps shown, "Full" 13 fps.
            static ULONGLONG slow_since;
            double one = nr_ms();
            nr_share_judge(one, tune.on ? std::max(1, (int)mult_now - 1) * (engine_ms + 1.0) : 0.0, src_ms); // engine_ms: one made picture; 1.0: its DLSS 5 and HUD passes
            one /= nr_every_now;
            // 12-03 (3070 PC, Switch 60 fps): DLSS 5 20 ms + VFG 16 ms per original filled the card (96%), the capture thread came late and the
            // driver dropped pictures: 60 -> 40 came in, with no repeats. The check above looked at the interval of what still came in
            // (47 ms, so 20 ms seemed little). Now also: the card's pictures lost (under 85% of the signal) while DLSS 5 takes a third of it.
            static ULONGLONG rate_at;
            static LONG64 rate_n;
            static double card_rate;
            const ULONGLONG tnow = GetTickCount64();
            if (!rate_at || tnow - rate_at > 3000) { rate_at = tnow; rate_n = num.captured; card_rate = 0; }
            else if (tnow - rate_at >= 1000) { card_rate = (double)(num.captured - rate_n) * 1000.0 / (double)(tnow - rate_at); rate_at = tnow; rate_n = num.captured; }
            const double signal = fmt.fps > 10 ? fmt.fps : 60.0;
            const bool lost = card_rate > 5 && card_rate < 0.85 * signal && one > 0.33 * 1000.0 / signal;
            if (tune.nr && tune.nr_size > 0 && one > 0 && ((src_ms > 20 && one > 0.6 * src_ms) || lost) && !bench_running)
            {
                if (!slow_since) slow_since = GetTickCount64();
                else if (GetTickCount64() - slow_since > 4000 && !nr_size_lower()) { nr_short_mem = light && one * nr_every_now > 10; nr_short_at = GetTickCount64(); slow_since = 0; logf("nr: %.1f ms for %.1f (card %.1f of %.0f): does not keep up, processing size kept (told on the home screen)", one, src_ms, card_rate, signal); }
                else if (GetTickCount64() - slow_since > 4000)
                {
                    logf("nr: %.1f ms for %.1f (card %.1f of %.0f), processing size %ld -> %ld", one, src_ms, card_rate, signal, tune.nr_size, tune.nr_size - 1);
                    InterlockedExchange(&tune.nr_size, tune.nr_size - 1);
                    guard_say(tr(L"DLSS 5가 따라가지 못해서 처리 해상도를 한 단계 낮췄어요", L"DLSS 5 could not keep up: its processing size was lowered one step"));
                    slow_since = 0;
                }
            }
            else slow_since = 0;
        }
        { // 12-03: DLSS 5 switched off: what was too slow with it is judged anew at once (not after a try every two seconds)
            // the same for a smaller multiplier (4x too slow -> 3x waited up to seconds for the next try)
            static LONG nr_was, mult_was = 2;
            if (num.too_slow && ((nr_was && !tune.nr) || tune.mult < mult_was)) { InterlockedExchange(&num.too_slow, 0); slow_count = 0; logf("engine: %s, made pictures again", tune.mult < mult_was ? "fewer per original" : "DLSS 5 off"); }
            nr_was = tune.nr;
            mult_was = tune.mult;
        }
        {
            static ULONGLONG off_since;
            const bool idle = light_wanted();
            if (!idle) off_since = 0;
            else if (!off_since) off_since = GetTickCount64();
            if (idle && (light || num.engine_state != 2 || GetTickCount64() - off_since > 3000)) // switched off just now: it may come back at once
            {
                if (!light || num.engine_state)
                {
                    AcquireSRWLockExclusive(&engine_lock.l);
                    engine.close();
                    alt.close(); alt_ok = false;
                    engine_model = -1;
                    engine_multi = false;
                    num.engine_model = -1;
                    InterlockedExchange(&num.engine_state, 0);
                    mv_free();
                    rf_free();
                    AcquireSRWLockExclusive(&gl.l);
                    hudlayer_free();
                    hl_used = false;
                    if (w == W && h == H)
                    {
                        free_textures(OUT0, NRO0);
                        free_textures(NRO0, TEXTURES);
                        have_nr = false; // made anew, only what is needed
                        free_maps(!nr_wanted());
                        release(pred_rtv);
                        release(pred);
                        pred_of = 0;
                    }
                    have_multi = false;
                    light = 1;
                    remake_input = true;
                    ReleaseSRWLockExclusive(&gl.l);
                    ReleaseSRWLockExclusive(&engine_lock.l);
                    logf("video: light: the engine and its pictures are put away (generation off, the game is on this card)");
                }
                continue;
            }
            if (light) { remake_input = true; continue; } // the next picture makes everything generation needs (change_format)
        }
        const ModelInfo *info = model_by_id(want);
        int m = 2;
        fill_mult(m, info);
        const bool two = m == 2 && !multi2_off && multi2_family(info->family); // 12-03: 2x of VFG / RIFE, for a long pair's two pictures
        bool multi = m > 2 || two;
        static ULONGLONG restarted;
        if (InterlockedExchange(&made_broken, 0) && num.engine_state == 2 && engine_model == want) // 1.0.5: made_check()
        {
            static ULONGLONG made_restarted;
            int next = guard_next_model(want);
            if (made_restarted && GetTickCount64() - made_restarted < 120000 && next >= 0)
            {
                logf("engine: %ls makes broken pictures again, using %ls", info->name, model_by_id(next)->name);
                guard_say(std::wstring(info->name) + tr(L"의 생성 프레임이 깨져서 ", L" made broken pictures: ") + model_by_id(next)->name + tr(L"(으)로 바꿨어요", L" is used now"));
                InterlockedExchange(&tune.model, next);
                made_restarted = 0;
                continue; // opened on the next round
            }
            made_restarted = GetTickCount64();
            logf("engine: %ls makes broken pictures, opening it again", info->name);
            guard_say(std::wstring(info->name) + tr(L": 생성 프레임이 깨져서 다시 켰어요", L": made pictures were broken, restarted"));
            InterlockedExchange(&num.engine_state, 1);
            engine_model = -1;
        }
        if (InterlockedExchange(&engine_broken, 0) && num.engine_state == 2 && engine_model == want)
        {
            if (restarted && GetTickCount64() - restarted < 60000) guard_restart("the engine failed again");
            restarted = GetTickCount64();
            logf("engine: %ls stopped (%s), opening it again", info->name, engine.error());
            guard_say(std::wstring(info->name) + tr(L": 생성이 멈춰서 다시 켰어요", L": generation stopped and was restarted"));
            InterlockedExchange(&num.engine_state, 1);
            gen_fail = 0;
            engine_model = -1;
        }
        bool fine = info->family == FAMILY_FSR3 && h >= 2000 && tune.early < 2; // not where every millisecond counts
        const int vfgq = info->family == FAMILY_VFG ? vfg_quality_now() : info->family == FAMILY_DLSSG ? (tune.vfg_q == 3 ? vfg_quality_now() : std::min(1, (int)tune.vfg_q)) : -1; // a change opens VFG again;
        // the VFG beside DLSS FG at most medium: high (12 ms a picture at 4K) dropped 4x to 57 fps with 506 pictures lost in 30 s (12-07)
        // 12-11 (user: 120 fps at 4x, after the benchmark only 3x until restarted): the benchmark ended on 2x with high, and back on
        // 4x nothing opened VFG again, so high stayed alone (no medium beside) and was too slow for 4x
        const bool two_now = vfg_mix() && vfgq == 2 && tune.vfg_q == 3 && tune.mult >= 3 && info->family == FAMILY_VFG;
        const int vfgres = info->family == FAMILY_VFG || info->family == FAMILY_DLSSG ? vfg_res_px(h) : 0; // 12-29 (user): a change opens VFG again
        const bool words = info->family == FAMILY_VFG && tune.text; // 12-24 (user): off: nothing of it runs, no memory and no time of it either
        if (engine_model == want && engine_w == w && engine_h == h && (!multi || engine_multi) && engine_fine == fine && engine_vfgq == vfgq && engine_two == two_now && engine_words == words && engine_vfgres == vfgres && num.engine_state == 2) continue;
        // 12-12 (user: "줄여줘", the 5080 slowed to a 3070): beside DLSS FG a VFG quality change (automatic high -> medium) opened
        // both again: DLSS FG 0.2 s + VFG 0.55 s with nothing made, then a cold DLSS FG: 1080p 36 / 4K 30 fps shown for 2 s. Now only
        // the VFG is opened again, aside, while DLSS FG goes on making every pair alone; then it is swapped in. PKAPP_ALT_REOPEN=0: as before.
        static const bool alt_reopen = [] { wchar_t v[4] = {}; return !(GetEnvironmentVariableW(L"PKAPP_ALT_REOPEN", v, 4) && v[0] == L'0'); }();
        if (alt_reopen && info->family == FAMILY_DLSSG && engine_model == want && engine_w == w && engine_h == h && (!multi || engine_multi) && engine_fine == fine && engine_two == two_now && num.engine_state == 2 && engine_vfgres == vfgres && engine_vfgq != vfgq && vfg_installed() && !GetEnvironmentVariableW(L"PKAPP_NO_ALT", nullptr, 0))
        {
            if (!GetEnvironmentVariableW(L"PKAPP_VFG_MODE", nullptr, 0))
            {
                wchar_t q[2] = {(wchar_t)(L'0' + vfgq), 0};
                SetEnvironmentVariableW(L"PK_VFG_MODE", q); SetEnvironmentVariableW(L"PK_VFG_SIDE", nullptr); SetEnvironmentVariableW(L"PK_VFG_HALF", nullptr);
            }
            logf("engine: VFG quality %s (beside DLSS FG: only VFG opened again, DLSS FG goes on)", vfgq == 0 ? "low" : vfgq == 2 ? "high" : "medium");
            AcquireSRWLockExclusive(&engine_lock.l);
            alt.close(); alt_ok = false; // DLSS FG alone meanwhile
            ReleaseSRWLockExclusive(&engine_lock.l);
            engine_vfgq = vfgq;
            const LONGLONG a0 = qpc();
            static Engine spare; // only this thread
            const ModelInfo *v = model_by_id(9);
            std::string w2 = v ? spare.open(*v, w, h, 0) : "no VFG";
            AcquireSRWLockExclusive(&engine_lock.l);
            const bool same = engine_model == want && num.engine_state == 2 && engine_w == w && engine_h == h; // no new format meanwhile
            if (!same && w2.empty()) w2 = "the picture changed meanwhile";
            for (int i = 0; w2.empty() && i < 5; i++) // as the full open does (under engine_lock)
                if (!spare.import(nt[i], i)) w2 = std::string("import: ") + spare.error();
            if (w2.empty()) { alt.swap_with(spare); alt_ok = true; }
            vfg_opened = GetTickCount64();
            ReleaseSRWLockExclusive(&engine_lock.l);
            spare.close(); // the old one (swapped out), or the one that failed
            logf("engine: NVIDIA VFG beside DLSS FG for fast motion: %s (%.0f ms, DLSS FG went on)", w2.empty() ? "ready" : w2.c_str(), ms_of(qpc() - a0));
            continue;
        }
        if (num.engine_state == -1 && failed_model == want && failed_h == h) continue;
        InterlockedExchange(&num.engine_state, 1);
        AcquireSRWLockExclusive(&engine_lock.l);
        engine.close();
        alt.close(); alt_ok = false;
        if (multi && !have_multi)
        {
            AcquireSRWLockExclusive(&gl.l);
            have_multi = make_textures(MULTI0, NRO0);
            if (!have_multi) { free_textures(MULTI0, NRO0); if (two) multi2_off = true; else InterlockedExchange(&tune.mult, 2); logf("video: no memory for the made pictures (%dx)", m); } // no memory for them (2x: on without them)
            else logf("video: made pictures ready (%dx)", m);
            ReleaseSRWLockExclusive(&gl.l);
        }
        wchar_t key[40];
        swprintf(key, 40, L"rife_auto2_%d_%d", want, h);
        flow_user = tune.flow;
        flow_level = info->family == FAMILY_RIFE && (int64_t)w * h >= 1920LL * 1080 ? (flow_user ? flow_user : std::max(flow_base(want), ini_int(key, 1))) : 0;
        flow_n = 0;
        flow_raised = false;
        if (vfgq >= 0 && !GetEnvironmentVariableW(L"PKAPP_VFG_MODE", nullptr, 0)) // read by the engine when VFG is created
        {
            wchar_t q[2] = {(wchar_t)(L'0' + vfgq), 0};
            SetEnvironmentVariableW(L"PK_VFG_MODE", q);
            if (vfg_mix()) { // 2x: high alone (every picture is the middle one; through the second model 4K 30 fps took 27-32 ms, alone 21)
                // VFG alone (beside DLSS FG, 4K 4x: two models skipped 51 in 32 s, high -> low 15)
                const bool two = vfgq == 2 && tune.vfg_q == 3 && tune.mult >= 3 && info->family == FAMILY_VFG;
                SetEnvironmentVariableW(L"PK_VFG_SIDE", two ? L"1" : nullptr); SetEnvironmentVariableW(L"PK_VFG_HALF", two && vfg_mix_kind() == 2 ? L"1" : nullptr);
                if (two) logf("engine: VFG two models (high in the middle, medium beside)"); }
            logf("engine: VFG quality %s", vfgq == 0 ? "low" : vfgq == 2 ? "high" : "medium");
            vfg_res_say(vfgres);
        }
        std::string why = engine.open(*info, w, h, info->family == FAMILY_FSR3 ? fine : flow_level);
        engine_fine = fine;
        engine_vfgq = vfgq;
        engine_vfgres = vfgres;
        engine_two = two_now;
        if (words && !engine_words) InterlockedExchange(&hl_rest, 0); // switched on by hand: a new chance
        engine_words = words;
        vfg_opened = GetTickCount64();
        if (why.empty() && info->family != FAMILY_EXTRA)
        {
            DXGI_ADAPTER_DESC1 d;
            adapter->GetDesc1(&d);
            if (memcmp(&d.AdapterLuid, engine.luid(), 8)) why = "engine uses another graphics card";
            hl_used = false;
            bool hl = false;
            if (why.empty() && words) hudlayer_prepare(true); // before the picture has to wait
            if (!words) { AcquireSRWLockExclusive(&gl.l); hudlayer_free(); ReleaseSRWLockExclusive(&gl.l); }
            if (why.empty() && words && hudlayer_on()) { AcquireSRWLockExclusive(&gl.l); hl = hudlayer_make(dev, w, h); ReleaseSRWLockExclusive(&gl.l); }
            for (int i = 0; why.empty() && i < 5; i++)
                if (!engine.import(hl && i < INPUTS ? hudlayer_handle(i) : nt[i], i)) why = std::string("import: ") + engine.error();
            hl_used = hl && why.empty();
            if (!why.empty()) engine.close();
            mv_free();
            rf_free();
            if (why.empty() && info->family == FAMILY_RIFE) rf_make();
            // 12-07 (user's sample video, recorded off the screen beside Veyra): with our vectors the background behind a turning head
            // broke into square pieces; without them only a soft ghost was left. Picking per pixel among the nine vectors around
            // (extra.cpp, mvpick) did not take the pieces away. So they were off.
            // 12-07 evening: the pieces came from the depth (one far plane everywhere: FSR could not tell what is in front). With a
            // depth from the motion (mv_make, extra_depth_out) they are gone: 15 fps sample 0.147-0.150 against 0.163 without the
            // vectors (lower is better), and the pillar and the head clean. Costs about 2.7 ms a pair (8.5 -> 11.2 ms all told). On;
            // they come from the repair pass's motion search (repair on, as recommended for AMD). PKAPP_MV=0 turns them off.
            wchar_t mvv[4] = {};
            if (why.empty() && info->family == FAMILY_AMDFG && !(GetEnvironmentVariableW(L"PKAPP_MV", mvv, 4) && mvv[0] == L'0')) mv_make(w, h);
            // 12-07 night 2: FSR 3.1 (Vulkan) takes the same motion and depth instead of its optical flow read back block by block
            // (fsr3_engine.cpp, slots 5 and 6). PKAPP_FSR_APPMV=0 keeps the old way.
            if (why.empty() && info->family == FAMILY_FSR3 && !(GetEnvironmentVariableW(L"PKAPP_FSR_APPMV", mvv, 4) && mvv[0] == L'0')) mv_make(w, h);
            // 12-07 night: DLSS FG with our motion, scaled the way it wants it (the bridge: -1/width, -1/height). Earlier tests gave it
            // pixels (scale 1, -1, 50): far outside what it accepts, so it followed its own flow and nothing changed. Tests: PKAPP_DLSSG_MV=1.
            if (why.empty() && info->family == FAMILY_DLSSG && GetEnvironmentVariableW(L"PKAPP_DLSSG_MV", mvv, 4) && mvv[0] == L'1') mv_make(w, h);
        }
        if (!why.empty() && info->family == FAMILY_AMDFG)
        {
            HMODULE rt = LoadLibraryExW(L"vcruntime140_1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!rt) why = "needs the Microsoft Visual C++ 2015-2022 runtime (x64)";
            else FreeLibrary(rt);
        }
        bool ok = why.empty();
        // 12-24 (user, the 5080 at the speed of a 5060 Ti): automatic showed 6 s of stutter (15 of 30 originals) until high was given
        // up. Tried before anything is shown now, while the originals still go on alone: the pictures of one pair, over and over; one pair
        // in time is enough and high it is (a fast card: one pair, 10-20 ms). Too slow every time: one step down at once. A card that
        // is still at a low clock gets longer, the trial itself wakes it (a clock held low, as in the test, counts as its own).
        // PKAPP_VFG_TRIAL=0: as before.
        static const bool trial = [] { wchar_t v[4] = {}; return !(GetEnvironmentVariableW(L"PKAPP_VFG_TRIAL", v, 4) && v[0] == L'0'); }();
        if (ok && trial && info->family == FAMILY_VFG && vfgq > 0 && tune.vfg_q == 3 && vfg_auto_floor() && !bench_running && src_ms > 5)
        {
            const double room = src_ms - (vfgq == 2 && nr_wanted() ? std::min(0.4 * src_ms, nr_ms() / std::max(1, (int)nr_every_now)) : 0.0);
            const int n = std::max(2, (int)tune.mult);
            const LONGLONG q0 = qpc();
            double best = 1e9;
            int runs = 0;
            bool bad = false;
            while (!bad)
            {
                const LONGLONG q1 = qpc();
                for (int i = 1; i < n && !bad; i++) bad = engine.generate(0, 1ull << 60 | (runs * 2 + 1), 1, 1ull << 60 | (runs * 2 + 2), OUT0, (float)i / (float)n) != 0;
                runs++;
                best = std::min(best, ms_of(qpc() - q1));
                const double t = ms_of(qpc() - q0);
                if (best <= room || (runs >= 5 && t > (gpu_clock_low() ? 1300 : 400))) break;
            }
            logf("engine: VFG quality %s tried: a pair %.1f ms for %.1f (%d times, %.0f ms)", vfgq == 2 ? "high" : "medium", best, room, runs, ms_of(qpc() - q0));
            if (!bad && best > room && (vfgq == 2 || (vfg_mix() && !vfg_mix_low)))
            {
                const bool size = vfgq == 1 && vfgres > 540;
                if (vfgq == 2) vfg_low_h = H; else if (size) vfg_res_low = true; else vfg_mix_low = true;
                vfg_lowered();
                if (vfg_remember() && !size) ini_set(vfg_low_key().c_str(), 1);
                vfg_floor_at = GetTickCount64();
                logf("engine: VFG quality automatic: %s before it is shown", vfgq == 2 ? vfg_mix() ? "high -> medium" : "high -> low" : size ? "motion size -> 540" : "medium -> low");
                hl_used = false;
                engine.close();
                engine_model = -1;
                ReleaseSRWLockExclusive(&engine_lock.l);
                continue;
            }
        }
        if (ok && info->family == FAMILY_DLSSG && vfg_installed() && !GetEnvironmentVariableW(L"PKAPP_NO_ALT", nullptr, 0))
        {
            const ModelInfo *v = model_by_id(9);
            std::string w2 = v ? alt.open(*v, w, h, 0) : "no VFG";
            for (int i = 0; w2.empty() && i < 5; i++)
                if (!alt.import(nt[i], i)) w2 = std::string("import: ") + alt.error();
            alt_ok = w2.empty();
            if (!alt_ok) alt.close();
            logf("engine: NVIDIA VFG beside DLSS FG for fast motion: %s", alt_ok ? "ready" : w2.c_str());
        }
        wchar_t worked[24];
        swprintf(worked, 24, L"worked_%d_%d", want, h);
        if (ok) ini_set(worked, 1);
        static int tries;
        if (ok) tries = 0;
        else if (bench_running) {} // the benchmark notes it and goes on
        else if (ini_int(worked, 0) && ++tries <= 2) // it has worked on this computer before: try again, then start again
        {
            logf("engine: %ls failed: %s, trying again", info->name, why.c_str());
            InterlockedExchange(&num.engine_state, 1);
            engine_model = -1;
            ReleaseSRWLockExclusive(&engine_lock.l);
            Sleep(1500);
            continue;
        }
        else if (guard_recovered() && guard_next_model(want) >= 0) // the replacement does not run here: the next one
        {
            int n = guard_next_model(want);
            logf("engine: %ls failed: %s, using %ls", info->name, why.c_str(), model_by_id(n)->name);
            guard_say(std::wstring(model_by_id(n)->name) + tr(L"(으)로 바꿨어요", L" is used now"));
            tune.model = n;
            ini_set(L"model", n);
            InterlockedExchange(&num.engine_state, 1);
            engine_model = -1;
            ReleaseSRWLockExclusive(&engine_lock.l);
            continue;
        }
        else if (ini_int(worked, 0)) guard_restart("the engine cannot be opened any more");
        engine_model = ok ? want : -1;
        engine_w = w;
        engine_h = h;
        engine_multi = have_multi;
        failed_model = ok ? -1 : want;
        failed_h = h;
        num.flow = ok ? flow_level : 0;
        num.engine_model = engine_model;
        num.engine_w = w;
        num.engine_h = h;
        num.generate.clear();
        AcquireSRWLockExclusive(&gl.l);
        made_check_reset(); // 1.0.5
        ReleaseSRWLockExclusive(&gl.l);
        num.made.clear();
        lead_ms = 4;
        extra_lines = 360;
        AcquireSRWLockExclusive(&reason_lock.l);
        engine_reason = why;
        ReleaseSRWLockExclusive(&reason_lock.l);
        InterlockedExchange(&made_with_engine, 0);
        InterlockedExchange(&num.too_slow, 0);
        slow_count = 0;
        InterlockedExchange(&num.engine_state, ok ? 2 : -1);
        ReleaseSRWLockExclusive(&engine_lock.l);
        if (!ok) logf("engine: %ls failed: %s", info->name, why.c_str());
    }
    AcquireSRWLockExclusive(&engine_lock.l);
    engine.close();
    alt.close(); alt_ok = false;
    ReleaseSRWLockExclusive(&engine_lock.l);
    return 0;
}

// ---- on-screen label (built by the window thread, drawn by the presenter) ----
static Lock label_lock;
// present_dev: the presenter's device; textures may be made on any thread
static ID3D11ShaderResourceView *label_srv; // made by the window thread, so the presenter never waits for it
static int label_w, label_h;
void video_set_label(const std::wstring &text, int px)
{
    static std::wstring last;
    static int last_px, last_corner = -1;
    if (text == last && px == last_px && last_corner == tune.corner) return;
    last = text;
    last_px = px;
    last_corner = tune.corner;
    if (text.empty())
    {
        AcquireSRWLockExclusive(&label_lock.l);
        label_w = label_h = 0;
        release(label_srv);
        ReleaseSRWLockExclusive(&label_lock.l);
        return;
    }
    HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
    HFONT font = CreateFontW(-px, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Malgun Gothic");
    HGDIOBJ of = SelectObject(mem, font);
    RECT r = {0, 0, 4000, 0};
    DrawTextW(mem, text.c_str(), -1, &r, DT_CALCRECT | DT_NOPREFIX);
    int edge = std::max(1, px / 14), pad = edge + 1, w = r.right + 2 * pad, h = r.bottom + 2 * pad;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    uint32_t *bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, (void **)&bits, nullptr, 0);
    if (bmp && bits)
    {
        HGDIOBJ ob = SelectObject(mem, bmp);
        memset(bits, 0, (size_t)w * h * 4);
        SetBkMode(mem, TRANSPARENT);
        SetTextColor(mem, RGB(255, 255, 255));
        RECT t = {pad, pad, w - pad, h};
        DrawTextW(mem, text.c_str(), -1, &t, ((tune.corner & 1) ? DT_RIGHT : DT_LEFT) | DT_NOPREFIX);
        GdiFlush();
        std::vector<uint8_t> texels((size_t)w * h * 2); // R the letters, G a thin dark line around them: readable on any picture, nothing behind
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
            {
                unsigned most = 0;
                for (int b = std::max(0, y - edge); b <= std::min(h - 1, y + edge) && most < 255; b++)
                    for (int a = std::max(0, x - edge); a <= std::min(w - 1, x + edge); a++)
                        if ((a - x) * (a - x) + (b - y) * (b - y) <= edge * edge + 1) most = std::max(most, (bits[(size_t)b * w + a] >> 8) & 255);
                size_t i = (size_t)y * w + x;
                texels[i * 2] = (uint8_t)((bits[i] >> 8) & 255);
                texels[i * 2 + 1] = (uint8_t)most;
            }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)w;
        td.Height = (UINT)h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sdt = {texels.data(), (UINT)w * 2, 0};
        ID3D11Texture2D *lt = nullptr;
        ID3D11ShaderResourceView *made = nullptr, *old = nullptr;
        if (present_dev && SUCCEEDED(present_dev->CreateTexture2D(&td, &sdt, &lt))) present_dev->CreateShaderResourceView(lt, nullptr, &made);
        release(lt);
        if (made)
        {
            AcquireSRWLockExclusive(&label_lock.l);
            old = label_srv;
            label_srv = made;
            label_w = w;
            label_h = h;
            ReleaseSRWLockExclusive(&label_lock.l);
            release(old);
        }
        else last.clear();
        SelectObject(mem, ob);
    }
    if (bmp) DeleteObject(bmp);
    SelectObject(mem, of);
    DeleteObject(font);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    InterlockedExchange(&redraw, 1);
    SetEvent(item_wake);
}

// ---- presenter ----
static volatile LONG resized = 1;
void video_resized()
{
    InterlockedExchange(&resized, 1);
    SetEvent(item_wake);
}
static void note_presented(const Item &it, LONGLONG now)
{
    static LONGLONG last;
    static int last_made;
    { // 1.0.4 tests (PKAPP_STATS): motion. Each picture shows a moment of the game (ct); shown at `now`. When the time between two
      // pictures on the screen differs from the time between the moments they show, the motion jumps: that difference is judder.
        static int on = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) ? 1 : 0;
        static LONGLONG last_ct, last_now, said;
        static std::vector<double> jud, off, lateby;
        if (on && it.ct)
        {
            if (last_ct && it.ct > last_ct && now > last_now) jud.push_back(std::fabs(ms_of(now - last_now) - ms_of(it.ct - last_ct)));
            off.push_back(ms_of(now - it.ct));
            lateby.push_back(ms_of(now - it.due));
            last_ct = it.ct; last_now = now;
            if (!said) said = now;
            if (ms_of(now - said) > 2000 && jud.size() > 20)
            {
                std::sort(jud.begin(), jud.end());
                double a = 0, o = 0, o2 = 0;
                for (double x : jud) a += x;
                for (double x : off) { o += x; o2 += x * x; }
                o /= off.size();
                int big = 0;
                for (double x : jud) big += x > 4.0;
                double lb = 0; for (double x : lateby) lb += x; lb /= std::max<size_t>(1, lateby.size());
                logf("motion: judder mean %.2f p95 %.2f max %.2f ms, over 4 ms %d of %zu | shown after the game's moment %.1f ms sd %.2f | after its due %.2f ms", a / jud.size(), jud[jud.size() * 19 / 20], jud.back(), big, jud.size(), o, std::sqrt(std::max(0.0, o2 / off.size() - o * o)), lb);
                jud.clear(); off.clear(); lateby.clear(); said = now;
            }
        }
    }
    if (last)
    {
        double us = ms_of(now - last) * 1000.0;
        if (us < 1e6)
        {
            LONG at = InterlockedIncrement(&num.ring_next) - 1;
            InterlockedExchange(&num.ring[(unsigned)at % 256], (LONG)us | (last_made ? RING_MADE : 0));
            // 1.0.5 tests (PKAPP_STATS): how evenly the pictures go out (with variable refresh: how long each refresh lasts)
            static int on = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) ? 1 : 0;
            static std::vector<double> iv;
            static LONGLONG said;
            if (on)
            {
                iv.push_back(us / 1000.0);
                if (!said) said = now;
                if (ms_of(now - said) > 2000 && iv.size() > 20)
                {
                    std::vector<double> v = iv;
                    std::sort(v.begin(), v.end());
                    double a = 0, b = 0;
                    for (double x : v) { a += x; b += x * x; }
                    double mean = a / v.size(), sd = std::sqrt(std::max(0.0, b / v.size() - mean * mean));
                    int big = 0;
                    for (double x : v) big += x > 1.6 * mean;
                    logf("pace: %zu presents, %.2f ms sd %.2f p5 %.2f p95 %.2f max %.2f, long %d", v.size(), mean, sd, v[v.size() / 20], v[v.size() * 19 / 20], v.back(), big);
                    iv.clear();
                    said = now;
                }
            }
        }
    }
    last = now;
    last_made = it.made;
    num.shown = num.shown + 1;
    if (it.made) return;
    double ms = ms_of(now - it.arrival);
    if (!free_run() && num.hz_mhz > 0) ms += (num.share.get() > 0 && num.share.get() < 1 ? 1.5 : 0.5) * 1000000.0 / num.hz_mhz; // V-Sync: waits for its refresh
    num.latency.add(ms);
    if ((LONG)(ms * 1000) > num.lat_peak) num.lat_peak = (LONG)(ms * 1000);
}
static int monitor_mhz()
{
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), (MONITORINFO *)&mi) || !EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) return 0;
    num.monitor_h = (LONG)std::min(dm.dmPelsHeight, dm.dmPelsWidth);
    int hz = (int)dm.dmDisplayFrequency;
    if ((hz + 1) % 60 == 0) hz++;
    return hz * 1000;
}
// 1.0.5 (12-02): when Windows starts composing the picture (instead of showing the swap chain directly), G-SYNC can stop for
// that time and the panel's brightness changes (the user's "colours change, then come back"). The usual reason is a window
// over the picture; the visible windows above it that cover part of it are written to the log, so it can be found.
static void log_windows_over(HWND w)
{
    RECT me{};
    if (!w || !GetWindowRect(w, &me)) return;
    int n = 0;
    for (HWND h = GetWindow(w, GW_HWNDPREV); h && n < 6; h = GetWindow(h, GW_HWNDPREV))
    {
        RECT r{}, x{};
        if (!IsWindowVisible(h) || IsIconic(h) || !GetWindowRect(h, &r) || !IntersectRect(&x, &r, &me)) continue;
        BOOL cloaked = FALSE;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) continue;
        wchar_t cls[64] = L"", exe[MAX_PATH] = L"";
        GetClassNameW(h, cls, 64);
        DWORD pid = 0, len = MAX_PATH;
        GetWindowThreadProcessId(h, &pid);
        if (HANDLE pr = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) { QueryFullProcessImageNameW(pr, 0, exe, &len); CloseHandle(pr); }
        const wchar_t *name = wcsrchr(exe, L'\\') ? wcsrchr(exe, L'\\') + 1 : exe;
        logf("present: composed: window above %ls (%ls) %ldx%ld", name, cls, x.right - x.left, x.bottom - x.top);
        ++n;
    }
    if (!n) logf("present: composed: no window above (overlay, or the window is not full screen)");
}
static DWORD WINAPI present_main(void *)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD k = 0;
    AvSetMmThreadCharacteristicsW(L"Games", &k);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    ID3D11Device *d = nullptr;
    ID3D11Device1 *d1 = nullptr;
    ID3D11DeviceContext *c = nullptr;
    IDXGIFactory2 *factory = nullptr;
    IDXGISwapChain1 *chain = nullptr;
    IDXGISwapChainMedia *media = nullptr;
    ULONGLONG media_checked = 0;
    ID3D11RenderTargetView *back = nullptr;
    ID3D11ShaderResourceView *srv[TEXTURES]{};
    ID3D11BlendState *blend = nullptr;
    ID3D11SamplerState *smp = nullptr;
    ID3D11Buffer *cb = nullptr;
    LONG generation = -1;
    int bw = 0, bh = 0, last_tex = -1, last_made = 0, sharp_level = -1;
    BOOL tearing = FALSE;
    if (FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c))) { logf("present: device failed"); return 1; }
    d->QueryInterface(IID_PPV_ARGS(&d1));
    present_dev = d;
    IDXGIDevice1 *dd = nullptr;
    LONG queue_now = 0;
    if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&dd)))) dd->SetGPUThreadPriority(card_low ? 0 : 7);
    CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    IDXGIFactory5 *f5 = nullptr;
    if (factory && SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&f5)))) { if (FAILED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof tearing))) tearing = FALSE; release(f5); }
    ID3D11VertexShader *vs = make_vs(d, vs_src);
    ID3D11PixelShader *show = make_ps(d, (std::string(out_src) + ps_show_src).c_str()), *sharp = make_ps(d, (std::string(out_src) + ps_sharp_src).c_str()), *label = make_ps(d, (std::string(out_src) + ps_label_src).c_str());
    ID3D11Buffer *cb_out = nullptr;
    bool hdr_now = false;
    float out_now[16] = {-1};
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    d->CreateSamplerState(&sd, &smp);
    D3D11_BUFFER_DESC ob{64, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    d->CreateBuffer(&ob, nullptr, &cb_out);
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO; // must be a valid value: without it there is no blending at all
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(d->CreateBlendState(&bd, &blend))) logf("present: no blending");
    D3D11_BUFFER_DESC cbd{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    d->CreateBuffer(&cbd, nullptr, &cb);
    num.tearing = tearing;
    // 12-15 game link: the HUD that belongs to a picture, opened on this device
    ID3D11ShaderResourceView *hud_srv[HUDS]{};
    LONG hud_gen_now = 0;
    LONGLONG last_arr = 0;
    auto hud_of = [&](LONGLONG arrival) -> ID3D11ShaderResourceView * {
        if (hud_gen_now != link_hud_gen)
        {
            for (auto &s : hud_srv) release(s);
            AcquireSRWLockShared(&tex_lock.l);
            hud_gen_now = link_hud_gen;
            for (int i = 0; i < HUDS; i++)
            {
                ID3D11Texture2D *t = nullptr;
                if (link_hud_nt[i] && SUCCEEDED(d1->OpenSharedResource1(link_hud_nt[i], IID_PPV_ARGS(&t)))) d->CreateShaderResourceView(t, nullptr, &hud_srv[i]);
                release(t);
            }
            ReleaseSRWLockShared(&tex_lock.l);
        }
        if (arrival) for (int i = 0; i < HUDS; i++) if (link_hud_at[i] == arrival) return hud_srv[i];
        return nullptr;
    };
    auto draw = [&](int t, int made, LONGLONG arrival) {
        float black[4] = {0, 0, 0, 1};
        c->ClearRenderTargetView(back, black);
        c->OMSetRenderTargets(1, &back, nullptr);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(vs, nullptr, 0);
        c->PSSetSamplers(0, 1, &smp);
        float peak = num.hdr_peak > 0 ? (float)num.hdr_peak : 600.f, white = (float)tune.hdr_white, want_out[16] = {hdr_now ? 1.f : 0.f, white, white + std::max(0.f, peak - white) * (float)tune.hdr_boost / 100.f, pq_input ? 1.f : 0.f, (float)tune.vivid / 100.f};
        colour_tab(want_out + 8);
        if (memcmp(want_out, out_now, sizeof out_now)) { memcpy(out_now, want_out, sizeof out_now); c->UpdateSubresource(cb_out, 0, nullptr, out_now, 0, 0); }
        c->PSSetConstantBuffers(1, 1, &cb_out);
        if (t >= 0 && srv[t] && W > 0 && H > 0)
        {
            float x = 0, y = 0, w = (float)bw, h = (float)bh;
            if (!tune.fit)
            {
                if ((int64_t)bw * H > (int64_t)bh * W) { w = (float)bh * W / H; x = std::floor(((float)bw - w) / 2); }
                else { h = (float)bw * H / W; y = std::floor(((float)bh - h) / 2); }
            }
            D3D11_VIEWPORT v = {x, y, w, h, 0, 1};
            c->RSSetViewports(1, &v);
            // 12-10 test: PKAPP_SHARP_MADE=level (the made-frame sharpening strength, default 75)
            static const int made_level = [] { wchar_t v[16]; return GetEnvironmentVariableW(L"PKAPP_SHARP_MADE", v, 16) ? std::max(1, std::min(200, _wtoi(v))) : 75; }();
            int level = made && tune.sharpen_made && !tune.sharpen ? made_level : (int)tune.sharpen;
            if (level && sharp)
            {
                if (level != sharp_level) { float kk[4] = {0.2f * (float)level / 100.f, 0, 0, 0}; c->UpdateSubresource(cb, 0, nullptr, kk, 0, 0); sharp_level = level; }
                c->PSSetConstantBuffers(0, 1, &cb);
                c->PSSetShader(sharp, nullptr, 0);
            }
            else c->PSSetShader(show, nullptr, 0);
            ID3D11ShaderResourceView *two[2] = {srv[t], hud_of(arrival)}, *off[2] = {};
            c->PSSetShaderResources(0, 2, two);
            c->Draw(3, 0);
            if (two[1]) c->PSSetShaderResources(0, 2, off);
        }
        AcquireSRWLockShared(&label_lock.l);
        int lw = label_w, lh = label_h;
        if (label_srv)
        {
            float mx = (float)bh / 90, x = (tune.corner & 1) ? (float)bw - lw - mx : mx, y = (tune.corner & 2) ? (float)bh - lh - mx : mx, bf[4] = {};
            D3D11_VIEWPORT v = {x, y, (float)lw, (float)lh, 0, 1};
            c->RSSetViewports(1, &v);
            c->OMSetBlendState(blend, bf, 0xffffffff);
            c->PSSetShader(label, nullptr, 0);
            c->PSSetShaderResources(0, 1, &label_srv);
            c->Draw(3, 0);
            c->OMSetBlendState(nullptr, bf, 0xffffffff);
        }
        ReleaseSRWLockShared(&label_lock.l);
        ID3D11ShaderResourceView *none = nullptr;
        c->PSSetShaderResources(0, 1, &none);
    };
    auto present = [&] {
        const bool free = free_run();
        static int said_free = -1;
        const int how = free ? 1 : newest_only() ? 2 : 0;
        if (how != said_free) { said_free = how; logf("present: %s (sync %ld, vrr %ld)", how == 1 ? "without V-Sync" : how == 2 ? "newest at each refresh" : "V-Sync", tune.sync, num.vrr); }
        LONG queue = how ? 2 : tune.queue; // without V-Sync nothing waits
        if (queue_now != queue && dd) { queue_now = queue; dd->SetMaximumFrameLatency((UINT)std::min<LONG>(3, std::max<LONG>(1, queue_now))); }
        // 11-30: when Windows composes (a window), a picture posted just before a refresh is taken at that refresh or the next,
        // by chance: 30 fps came out 25-44 ms apart. Posted that close, it waits until just after the refresh instead.
        // 12-18 (user: "is it G-SYNC that makes 3x less smooth?"): not with G-SYNC working (vrr 2). Windows then follows each
        // picture, also a composed one, and this wait (up to 2.5 ms, only when pictures come more than 9.4 ms apart) made 3x of a
        // 30 fps game uneven: refreshes 7.3 / 14.9 ms (sd 2.5) instead of 11.1 (sd 0.2-0.5), and 2x of 35-55 fps the same; 4x
        // (8.3 ms apart) never waited. Full screen over everything is usually not composed, so it showed mostly in tests.
        static LONGLONG posted;
        if (num.composed == 1 && num.vrr != 2 && !getenv("PKAPP_NO_PHASE"))
        {
            DWM_TIMING_INFO ti = {}; ti.cbSize = sizeof ti;
            LONGLONG now = qpc();
            if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti)) && ti.qpcRefreshPeriod > 0 && now - posted > (LONGLONG)ti.qpcRefreshPeriod * 3 / 2)
            {
                LONGLONG per = (LONGLONG)ti.qpcRefreshPeriod, into = ((now - (LONGLONG)ti.qpcVBlank) % per + per) % per;
                if (into > per - ticks_of(2.0)) wait_until(now + per - into + ticks_of(0.5));
            }
        }
        posted = qpc();
        HRESULT hr;
        if (free) hr = chain->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        else if (how == 2) hr = chain->Present(0, 0); // 1.0.5 auto: shown at the next refresh, a newer picture replaces it until then
        else
        {
            // 3070 test build (12-01): with V-Sync a full queue (DXGI_ERROR_WAS_STILL_DRAWING) threw the picture away, unseen and not
            // counted: 30 -> 60 fps came out at 54. It now waits for room, at most two refreshes.
            static long waited, lost;
            static ULONGLONG said_at;
            const LONGLONG until = qpc() + ticks_of(2.0 * std::max(8.0, refresh_ms()));
            bool busy = false;
            // 1.0.5: looked at again after 1 ms on the high resolution timer instead of Sleep(1), which often takes 1.5-2 ms
            while ((hr = chain->Present(1, DXGI_PRESENT_DO_NOT_WAIT)) == DXGI_ERROR_WAS_STILL_DRAWING && qpc() < until) { busy = true; wait_until(qpc() + ticks_of(1.0)); }
            if (busy) ++waited;
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING) ++lost;
            if ((waited || lost) && GetTickCount64() - said_at > 10000) { said_at = GetTickCount64(); logf("present: queue full %ld times (waited for room), %ld pictures still not taken", waited, lost); }
        }
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG) InterlockedExchange(&present_lost, 1);
        if (FAILED(hr) && hr != DXGI_ERROR_WAS_STILL_DRAWING) { static int said; if (said++ < 5) logf("present: failed %08lx", (unsigned long)hr); }
        return SUCCEEDED(hr);
    };
    uint64_t drawn = 0; // order of the picture that is already in the back buffer
    LONGLONG last_present = 0, made_at = 0, again[8] = {}; // again: when the same picture is presented once more, see below
    int again_n = 0;
    int hold_n = 0;       // the last picture shown again while the next one is late (12-13, see below)
    auto out_note = [&]() { // tests (PKAPP_STATS): the gaps between all presents, also the pictures shown again: what G-SYNC follows
        static const bool on = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) != 0;
        if (!on) return;
        static LONGLONG last, said;
        static double most; static int over, n;
        const LONGLONG t = qpc();
        if (last) { const double g = ms_of(t - last); most = std::max(most, g); over += g > 16.0; ++n; }
        last = t;
        if (!said) said = t;
        if (ms_of(t - said) > 2000) { logf("out: %d presents, longest %.2f ms, over 16 ms %d", n, most, over); most = 0; over = n = 0; said = t; }
    };
    long held = 0;        // in all, for the log
    ULONGLONG held_said = 0;
    // 1.0.4: on game time, while a late game frame is awaited (a missed frame: the pictures that could not be on time are left out),
    // the last picture is shown again every step. With G-SYNC the panel then keeps refreshing every 8.3 ms instead of holding one
    // refresh for 33 ms (a change of brightness), and the picture looks the same.
    // not checked live yet (the console stopped sending during the test): only with PKAPP_KEEP=1 for now
    static const int keep_on = GetEnvironmentVariableW(L"PKAPP_KEEP", nullptr, 0) ? 1 : 0;
    auto keep_step = [&]() -> double { return keep_on && even_mode() && free_run() && num.composed != 1 && !video_tune ? ct_step_ms : 0; };
    LONGLONG keep_at = 0; // when the last picture is shown once more if nothing has come (only after ct_expect: the game is late)
    auto repeat = [&](LONGLONG due) { // shows the last picture again when it is time; true: look at the queue again
        while (again_n && qpc() - again[0] > ticks_of(2)) { memmove(again, again + 1, sizeof(LONGLONG) * 7); --again_n; } // missed
        if (!again_n || (due && due < again[0] + ticks_of(refresh_ms() > 0 ? refresh_ms() + 0.1 : 6.6))) return false; // a scan takes a refresh: nothing may be in the way of the next picture
        LONGLONG left = again[0] - qpc();
        if (left > ticks_of(1.2) && !due) { WaitForSingleObject(item_wake, (DWORD)std::max(1.0, ms_of(left) - 1.0)); return true; }
        wait_until(again[0]);
        memmove(again, again + 1, sizeof(LONGLONG) * 7);
        --again_n;
        if (last_tex >= 0 && srv[last_tex]) { drawn = 0; draw(last_tex, last_made, last_arr); present(); out_note(); }
        return true;
    };
    // 12-13 (user: "the G-SYNC flicker in full screen came back, more often"; 57 min on a 5080, 4x of 30 fps): 1,139 times the
    // screen kept one picture 25-40 ms instead of 8.3, nearly all at a scene cut or a fast jump (no pictures are made for that
    // pair). With G-SYNC the panel then holds one refresh that long, and its brightness follows: a short flicker every few
    // seconds. While the next picture is late (none waiting, or the next one due much later), the last one is shown again at the
    // usual step, so the refresh stays even. PKAPP_HOLD_OFF=1 (tests): as before. true: shown or waited, look at the queue again.
    auto hold = [&](LONGLONG due) -> bool {
        static const bool hold_off = GetEnvironmentVariableW(L"PKAPP_HOLD_OFF", nullptr, 0) != 0;
        static const bool hold_test = GetEnvironmentVariableW(L"PKAPP_HOLD_TEST", nullptr, 0) != 0; // tests: also without G-SYNC (recordings)
        const double step = tune.on && num.engine_state == 2 ? src_ms / std::max(1, (int)mult_now) : 0;
        if (hold_off || hold_n >= 4 || !(hold_test || (num.vrr == 2 && num.composed != 1 && !video_tune && free_run())) || step <= refresh_ms() + 0.1 || step >= 20 ||
            last_tex < 0 || !srv[last_tex] || !last_present || !num.sources || ms_of(qpc() - num.last_arrival) >= 100)
            return false;
        const LONGLONG at = last_present + ticks_of(hold_n ? step : step + std::max(2.0, step * 0.5)); // the first only when clearly late
        if (due && due < at + ticks_of(std::max(refresh_ms() + 0.1, step * 0.5))) return false; // the next picture comes soon enough
        const LONGLONG now = qpc();
        if (now >= at)
        {
            drawn = 0;
            draw(last_tex, last_made, last_arr);
            present();
            out_note();
            last_present = qpc();
            ++hold_n;
            ++held;
            return true;
        }
        const double left = ms_of(at - now);
        if (left < 1.5) wait_until(at);
        else WaitForSingleObject(item_wake, (DWORD)std::max(1.0, left - 1.0));
        return true;
    };
    LONG look[6] = {}; // what changes the look of a picture that stands still
    while (!stop_all)
    {
        bool hdr_want = (tune.hdr || pq_input) && num.hdr == 2;
        // 12-31: nothing generated over a game on this card: two pictures are enough (33 MB less)
        static const UINT swap_test = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_SWAP_N", e, 4) ? (UINT)_wtoi(e) : 0u; }();
        static UINT buffers_now;
        const UINT buffers = swap_test ? swap_test : light ? 2 : 3;
        if (InterlockedExchange(&resized, 0) || (chain && (hdr_want != hdr_now || buffers != buffers_now)))
        {
            RECT r;
            GetClientRect(window, &r);
            if (r.right > 0 && r.bottom > 0 && (!chain || r.right != bw || r.bottom != bh || hdr_want != hdr_now || buffers != buffers_now))
            {
                drawn = 0;
                release(back);
                c->ClearState();
                c->Flush();
                bw = r.right;
                bh = r.bottom;
                num.view_w = bw;
                num.view_h = bh;
                if (!chain)
                {
                    DXGI_SWAP_CHAIN_DESC1 s{};
                    s.Width = (UINT)bw;
                    s.Height = (UINT)bh;
                    s.Format = hdr_want ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
                    s.SampleDesc.Count = 1;
                    s.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                    s.BufferCount = buffers;
                    s.Scaling = DXGI_SCALING_NONE;
                    s.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                    s.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
                    s.Flags = tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
                    HRESULT hr = factory->CreateSwapChainForHwnd(d, window, &s, nullptr, nullptr, &chain);
                    if (FAILED(hr)) { logf("present: swap chain %08lx", (unsigned long)hr); InterlockedExchange(&present_lost, 1); break; }
                    chain->QueryInterface(IID_PPV_ARGS(&media));
                    factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
                }
                else chain->ResizeBuffers(buffers, (UINT)bw, (UINT)bh, hdr_want ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM, tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
                hdr_now = hdr_want;
                buffers_now = buffers;
                IDXGISwapChain3 *c3 = nullptr;
                if (SUCCEEDED(chain->QueryInterface(IID_PPV_ARGS(&c3))))
                {
                    HRESULT hr = c3->SetColorSpace1(hdr_now ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
                    if (FAILED(hr)) logf("present: colour space %08lx", (unsigned long)hr);
                    c3->Release();
                }
                num.hdr_out = hdr_now;
                ID3D11Texture2D *bt = nullptr;
                chain->GetBuffer(0, IID_PPV_ARGS(&bt));
                if (bt) d->CreateRenderTargetView(bt, nullptr, &back);
                release(bt);
                sharp_level = -1;
                num.hz_mhz = monitor_mhz();
                logf("present: %dx%d tearing=%d refresh=%d", bw, bh, (int)tearing, (int)num.hz_mhz / 1000);
                InterlockedExchange(&redraw, 1);
            }
        }
        if (!back) { WaitForSingleObject(item_wake, 50); continue; }
        if (tex_generation != generation)
        {
            drawn = 0;
            for (auto &s : srv) release(s);
            AcquireSRWLockShared(&tex_lock.l);
            generation = tex_generation;
            for (int i = 0; i < TEXTURES; i++)
            {
                ID3D11Texture2D *t = nullptr;
                if (nt[i] && SUCCEEDED(d1->OpenSharedResource1(nt[i], IID_PPV_ARGS(&t)))) d->CreateShaderResourceView(t, nullptr, &srv[i]);
                release(t);
            }
            ReleaseSRWLockShared(&tex_lock.l);
            if (last_tex >= 0 && !srv[last_tex]) last_tex = -1;
        }
        Item it{};
        AcquireSRWLockExclusive(&item_lock.l);
        bool have = item_count > 0;
        if (have) it = items[0];
        ReleaseSRWLockExclusive(&item_lock.l);
        if (!have)
        {
            // A change of the label or the window is drawn with the next picture; without pictures, now.
            const LONG now_look[6] = {tune.fit + 10 * tune.vivid, tune.sharpen + 1000 * tune.hdr_white, tune.sharpen_made + 10 * tune.hdr_boost, tune.corner,
                                      tune.c_light + 1000 * tune.c_contrast + 1000000 * tune.c_color, tune.c_warm + 1000 * tune.c_tint + 1000000 * tune.c_shade + 500000000 * tune.c_split};
            if (memcmp(look, now_look, sizeof look)) { memcpy(look, now_look, sizeof look); InterlockedExchange(&redraw, 1); }
            if (redraw && ms_of(qpc() - last_present) > 100)
            {
                InterlockedExchange(&redraw, 0);
                drawn = 0;
                draw(num.sources && ms_of(qpc() - num.last_arrival) < 3000 ? last_tex : -1, last_made, last_arr);
                if (!present()) InterlockedExchange(&redraw, 1);
            }
            if (repeat(0)) continue;
            if (hold(0)) continue;
            if (keep_at && keep_step() > 4)
            {
                LONGLONG now = qpc();
                if (now >= keep_at)
                {
                    if (ct_expect && now > ct_expect && now - keep_at < ticks_of(2.0) && last_tex >= 0 && srv[last_tex]) { drawn = 0; draw(last_tex, last_made, last_arr); present(); last_present = qpc(); }
                    keep_at += ticks_of(keep_step());
                    continue;
                }
                WaitForSingleObject(item_wake, (DWORD)std::max(1.0, std::min(50.0, ms_of(keep_at - now))));
                continue;
            }
            WaitForSingleObject(item_wake, 50);
            continue;
        }
        if (it.due > qpc())
        {
            if (repeat(it.due)) continue;
            if (hold(it.due)) continue;
            if (it.order != drawn && srv[it.tex] && ms_of(it.due - qpc()) > 0.4) // drawn now, so that only the flip is left
            {
                draw(it.tex, it.made, it.arrival);
                c->Flush();
                drawn = it.order;
            }
            wait_until(it.due); // a newer picture may have come
            continue;
        }
        AcquireSRWLockExclusive(&item_lock.l);
        LONGLONG now = qpc();
        int take = 0;
        while (take + 1 < item_count && items[take + 1].due <= now) ++take;
        if (item_count) it = items[take];
        num.dropped = num.dropped + take;
        memmove(items, items + take + 1, sizeof(Item) * (size_t)std::max(0, item_count - take - 1));
        item_count = std::max(0, item_count - take - 1);
        ReleaseSRWLockExclusive(&item_lock.l);
        if (!srv[it.tex]) continue; // its texture is gone (DLSS 5 was switched off)
        static uint64_t shown_order;
        if (it.order + 1000 < shown_order) shown_order = 0; // a new picture size starts over
        if (it.order < shown_order) { num.dropped = num.dropped + 1; if (pres_log()) logf("plog stale made=%d order=%llu", it.made, (unsigned long long)it.order); continue; } // finished too late: never step back
        shown_order = it.order;
        if (now - it.due > qpc_freq / 1000) num.late = num.late + 1;
        if (pres_log()) logf("plog show made=%d order=%llu late=%.1f dropped=%d", it.made, (unsigned long long)it.order, ms_of(now - it.due), take);
        if (it.order != drawn) draw(it.tex, it.made, it.arrival);
        drawn = 0;
        last_present = qpc();
        if (present())
        {
            out_note();
            note_presented(it, qpc());
            // 1.0.4 tests: when the original really reached the screen (its refresh), not only when it was handed over
            static struct { UINT id; LONGLONG arrival; } seen[32];
            static int seen_n;
            static IDXGISwapChain1 *seen_chain;
            if (seen_chain != chain) { seen_chain = chain; seen_n = 0; } // a new swap chain counts its presents from the start
            UINT pid = 0;
            if (!it.made && seen_n < 32 && SUCCEEDED(chain->GetLastPresentCount(&pid))) seen[seen_n++] = {pid, it.arrival};
            DXGI_FRAME_STATISTICS fs{};
            if (seen_n && SUCCEEDED(chain->GetFrameStatistics(&fs)) && fs.PresentCount)
            {
                int keep = 0;
                for (int i = 0; i < seen_n; i++)
                    if (seen[i].id == fs.PresentCount) num.on_screen.add(ms_of(fs.SyncQPCTime.QuadPart - seen[i].arrival));
                    else if (seen[i].id > fs.PresentCount) seen[keep++] = seen[i];
                seen_n = keep;
            }
            { // 1.0.5 tests (PKAPP_STATS): how the monitor really showed the pictures. Uneven refreshes = the flicker of variable refresh
                static int on = GetEnvironmentVariableW(L"PKAPP_STATS", nullptr, 0) ? 1 : 0;
                static UINT last_pc, last_rc;
                static LONGLONG last_q, last_shown, said_at;
                static std::vector<double> refresh, shown;
                DXGI_FRAME_STATISTICS s{};
                if (on && SUCCEEDED(chain->GetFrameStatistics(&s)) && s.PresentCount)
                {
                    if (last_q && s.SyncRefreshCount > last_rc && s.SyncQPCTime.QuadPart > last_q)
                        refresh.push_back(ms_of(s.SyncQPCTime.QuadPart - last_q) / (s.SyncRefreshCount - last_rc));
                    if (s.PresentCount != last_pc && last_shown && s.SyncQPCTime.QuadPart > last_shown) shown.push_back(ms_of(s.SyncQPCTime.QuadPart - last_shown));
                    if (s.PresentCount != last_pc) last_shown = s.SyncQPCTime.QuadPart;
                    if (s.SyncRefreshCount != last_rc) { last_rc = s.SyncRefreshCount; last_q = s.SyncQPCTime.QuadPart; }
                    last_pc = s.PresentCount;
                    if (!said_at) said_at = qpc();
                    if (ms_of(qpc() - said_at) > 2000 && refresh.size() > 10 && shown.size() > 10)
                    {
                        auto spread = [](std::vector<double> v, double &mean, double &sd, double &lo, double &hi) {
                            std::sort(v.begin(), v.end());
                            double a = 0, b = 0;
                            for (double x : v) { a += x; b += x * x; }
                            mean = a / v.size(); sd = std::sqrt(std::max(0.0, b / v.size() - mean * mean));
                            lo = v[v.size() / 20]; hi = v[v.size() * 19 / 20];
                        };
                        double rm, rs, rl, rh, sm, ss, sl, sh;
                        spread(refresh, rm, rs, rl, rh);
                        spread(shown, sm, ss, sl, sh);
                        logf("display: refresh %.2f ms sd %.2f (p5 %.2f p95 %.2f) | pictures %.2f ms sd %.2f (p5 %.2f p95 %.2f) n=%zu", rm, rs, rl, rh, sm, ss, sl, sh, shown.size());
                        refresh.clear();
                        shown.clear();
                        said_at = qpc();
                    }
                }
            }
            rec_pq = pq_input;
            // 12-22 (user): "originals only" is the game's own picture, without DLSS 5 (it was what is shown, less the made pictures)
            const int rec_tex = !rec_made && !it.made && plain_of(it.tex) >= 0 ? plain_of(it.tex) : it.tex;
            ID3D11ShaderResourceView *rec_pic = srv[rec_tex];
            static const bool rec_look = getenv("PKAPP_REC_LOOK") != nullptr; // tests: the file gets the sharpening and the colours of the screen
            if (rec_on() && (rec_look || hud_of(it.arrival))) // the file gets the HUD too: both into one picture first
            {
                static ID3D11Texture2D *rt; static ID3D11RenderTargetView *rr; static ID3D11ShaderResourceView *rs; static int rw, rh;
                if (rw != W || rh != H || !rs)
                {
                    release(rr); release(rs); release(rt);
                    D3D11_TEXTURE2D_DESC td{};
                    td.Width = (UINT)(rw = W); td.Height = (UINT)(rh = H); td.MipLevels = td.ArraySize = 1; td.SampleDesc.Count = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
                    if (FAILED(d->CreateTexture2D(&td, nullptr, &rt)) || FAILED(d->CreateRenderTargetView(rt, nullptr, &rr)) || FAILED(d->CreateShaderResourceView(rt, nullptr, &rs))) { release(rr); release(rs); release(rt); }
                }
                if (rs)
                {
                    float sdr[16] = {0, 200, 200, 0, rec_look ? (float)tune.vivid / 100.f : 0.f};
                    if (rec_look) colour_tab(sdr + 8);
                    c->UpdateSubresource(cb_out, 0, nullptr, sdr, 0, 0);
                    out_now[0] = -1;
                    ID3D11ShaderResourceView *two[2] = {srv[rec_tex], hud_of(it.arrival)}, *off[2] = {};
                    D3D11_VIEWPORT v = {0, 0, (float)W, (float)H, 0, 1};
                    c->OMSetRenderTargets(1, &rr, nullptr);
                    c->RSSetViewports(1, &v);
                    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    c->VSSetShader(vs, nullptr, 0);
                    if (rec_look && tune.sharpen && sharp) c->PSSetConstantBuffers(0, 1, &cb);
                    c->PSSetShader(rec_look && tune.sharpen && sharp ? sharp : show, nullptr, 0);
                    c->PSSetSamplers(0, 1, &smp);
                    c->PSSetConstantBuffers(1, 1, &cb_out);
                    c->PSSetShaderResources(0, 2, two);
                    c->Draw(3, 0);
                    c->PSSetShaderResources(0, 2, off);
                    ID3D11RenderTargetView *no = nullptr;
                    c->OMSetRenderTargets(1, &no, nullptr);
                    rec_pic = rs;
                }
            }
            if (rec_on()) rec_frame(d, c, rec_pic, W, H, 1000.0 / std::max(4.0, src_ms) * (rec_made && tune.on && engine_family() >= 0 ? (double)mult_now : 1.0), last_present, it.made != 0);
        }
        else InterlockedExchange(&redraw, 1); // if nothing follows, it is shown after all
        if (!it.made) SetEvent(shown_event);
        bool follows = last_made && it.made; // 3x, 4x
        hold_n = 0;
        if (held && GetTickCount64() - held_said > 10000) { held_said = GetTickCount64(); logf("present: the last picture shown again %ld times (the next one was late, G-SYNC kept even)", held); }
        last_tex = it.tex;
        last_arr = it.arrival;
        last_made = it.made;
        // Variable refresh: below some rate the driver shows every picture twice by itself, and the original then has to wait behind the
        // second showing of the made picture. Shown again here, in the long gap after the original, the rate stays above that.
        again_n = 0;
        if (it.made) { if (!follows) made_at = last_present; }
        else if (vrr_slots() && slot_ms > 0 && made_at && src_ms > 0) // 12-05: the original again at the start of each of its slots
        {
            const double slot = slot_ms, span = ms_of(made_at + ticks_of(src_ms) - last_present);
            int n = std::min(7, (int)std::lround(span / slot) - 1);
            while (n > 0 && span / (n + 1) < refresh_ms() + 0.1) --n;
            for (int i = 1; i <= n; i++) again[again_n++] = last_present + ticks_of(span * i / (n + 1));
        }
        else if (num.vrr == 2 && num.composed != 1 && (tune.sync == 1 || tune.sync == 3) && src_ms > 24 && src_ms < 60 && made_at && !video_tune)
        {
            LONGLONG next = made_at + ticks_of(src_ms);
            double span = ms_of(next - last_present);
            // 1.0.4 (12-03): only where the gap is long enough for the driver to show the picture twice by itself (below about 48 Hz),
            // and as few times as that needs. Before, every gap of two refreshes got one more showing: 2x of a 30 fps game on a 144 Hz
            // G-SYNC monitor (the default) refreshed 16.7, 8.3, 8.3 ms instead of 16.7 every time, uneven and with G-SYNC's step in
            // brightness: "with G-SYNC on it is less smooth" (user report). Only with G-SYNC working (vrr 2), so the tests never saw it.
            int n = span > 21.0 ? std::min(3, (int)std::ceil(span / 20.0) - 1) : 0;
            if (n > 0 && span / (n + 1) < refresh_ms() + 0.1) n = std::max(0, (int)(span / (refresh_ms() + 0.1)) - 1); // never closer than a refresh
            for (int i = 1; i <= n; i++) again[again_n++] = last_present + ticks_of(span * i / (n + 1));
        }
        keep_at = keep_step() > 4 ? last_present + ticks_of(keep_step()) : 0; // 1.0.4 (see keep_step)
        if (media && GetTickCount64() - media_checked > 1000)
        {
            media_checked = GetTickCount64();
            DXGI_FRAME_STATISTICS_MEDIA fs{};
            HRESULT hr = media->GetFrameStatisticsMedia(&fs);
            static int said = -9;
            int now_mode = FAILED(hr) ? -1 : (int)fs.CompositionMode;
            if (now_mode != said) { said = now_mode; logf("present: composition mode %d (%08lx)", now_mode, (unsigned long)hr); if (now_mode == 0) log_windows_over(window); }
            InterlockedExchange(&num.composed, FAILED(hr) ? -1 : fs.CompositionMode == DXGI_FRAME_PRESENTATION_MODE_COMPOSED);
        }
    }
    for (auto &s : srv) release(s);
    for (auto &s : hud_srv) release(s);
    AcquireSRWLockExclusive(&label_lock.l);
    present_dev = nullptr;
    release(label_srv);
    ReleaseSRWLockExclusive(&label_lock.l);
    c->ClearState();
    release(back);
    release(media);
    release(chain);
    c->Flush();
    release(vs);
    release(show);
    release(sharp);
    release(label);
    release(smp);
    release(blend);
    release(cb);
    release(cb_out);
    release(factory);
    release(d1);
    release(c);
    release(d);
    return 0;
}

// ---- the graphics card ----
// 12-09 (1.1.2 dual GPU): a game on one card and the frame generation on another, the monitor on the second. Windows itself
// copies the game's window to the card with the monitor (checked with the CPU's own graphics as the game card: 4K window, VFG
// 2x 60 -> 120). Every part of this program has to be on that second card: before this, each picked the card Windows calls
// "high performance", which with two cards may be the game's.
static const wchar_t *gpu_how = L"";
const wchar_t *video_gpu_how() { return gpu_how; }
static bool gpu_real(IDXGIAdapter1 *a)
{
    DXGI_ADAPTER_DESC1 d;
    return SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId != 0x1414; // 0x1414: Microsoft
}
std::vector<std::wstring> video_gpu_names()
{
    std::vector<std::wstring> v;
    IDXGIFactory1 *f = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return v;
    IDXGIAdapter1 *a = nullptr;
    for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++)
    {
        DXGI_ADAPTER_DESC1 d;
        if (gpu_real(a) && SUCCEEDED(a->GetDesc1(&d))) v.push_back(d.Description);
        release(a);
    }
    release(f);
    return v;
}
void video_wait_card()
{
    const std::wstring want = ini_text(L"gpu_name", L"");
    if (want.empty()) return;
    static const int gone = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_CARD_GONE", v, 8) ? _wtoi(v) : 0; }(); // tests: not there for so many ms
    const ULONGLONG t0 = GetTickCount64();
    for (int n = 0;; n++)
    {
        IDXGIFactory1 *f = nullptr; // a new one each time: a factory keeps the list it was made with
        IDXGIAdapter1 *a = nullptr;
        bool ok = false;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))))
            for (UINT i = 0; !ok && f->EnumAdapters1(i, &a) == S_OK; i++)
            {
                DXGI_ADAPTER_DESC1 d;
                ID3D11Device *t = nullptr; // listed is not enough: it has to open
                if (gpu_real(a) && SUCCEEDED(a->GetDesc1(&d)) && want == d.Description && GetTickCount64() - t0 >= (ULONGLONG)gone)
                    ok = SUCCEEDED(D3D11CreateDevice(a, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &t, nullptr, nullptr));
                release(t);
                release(a);
            }
        release(f);
        const ULONGLONG t = GetTickCount64() - t0;
        if (ok) { if (n) logf("video: the chosen graphics card came back after %llu ms", (unsigned long long)t); return; }
        if (t > 25000) { logf("video: the chosen graphics card did not come back"); return; }
        Sleep(400);
    }
}
static IDXGIAdapter1 *gpu_pick(IDXGIFactory6 *f, HWND w)
{
    IDXGIAdapter1 *a = nullptr;
    wchar_t which[8]; // tests: a card by number
    if (GetEnvironmentVariableW(L"PKAPP_GPU", which, 8))
    {
        f->EnumAdapterByGpuPreference((UINT)_wtoi(which), DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a));
        gpu_how = L"PKAPP_GPU";
        return a;
    }
    const std::wstring want = ini_text(L"gpu_name", L"");
    if (!want.empty()) // chosen in the settings
    {
        for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++)
        {
            DXGI_ADAPTER_DESC1 d;
            static const bool gone = [] { wchar_t v[8]; return GetEnvironmentVariableW(L"PKAPP_CARD_GONE", v, 8) && _wtoi(v) >= 30000; }(); // tests
            if (gpu_real(a) && SUCCEEDED(a->GetDesc1(&d)) && want == d.Description && !(gone && (guard_recovered() || guard_unclean()))) { gpu_how = L"chosen"; return a; }
            release(a);
        }
        logf("video: the chosen graphics card \"%ls\" is not there", want.c_str());
        guard_say(tr(L"고른 그래픽카드가 응답하지 않아 다른 카드로 켰어요 · 컴퓨터를 다시 시작해 주세요", L"The chosen graphics card does not answer; another one is used. Please restart the computer"));
    }
    // automatic: the card the monitor of this window is on (the pictures go out from it without a copy between cards)
    HMONITOR mon = MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY);
    for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++)
    {
        IDXGIOutput *o = nullptr;
        bool here = false;
        for (UINT j = 0; !here && gpu_real(a) && a->EnumOutputs(j, &o) == S_OK; j++)
        {
            DXGI_OUTPUT_DESC od;
            here = SUCCEEDED(o->GetDesc(&od)) && od.Monitor == mon;
            release(o);
        }
        if (here) { gpu_how = L"monitor"; return a; }
        release(a);
    }
    f->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a));
    gpu_how = L"high performance";
    return a;
}

// 12-16 (two cards, 5080 + 3070): NVIDIA VFG takes the first CUDA card whatever was chosen ("engine uses another graphics card",
// only originals shown), and the RTX 30 checks (vfg_ampere.cpp, dlssg_ampere.cpp) ask that first card too. With two NVIDIA cards
// or more, CUDA is shown only the chosen one in this process. It reads this when it is loaded, so it has to come before that;
// another card in the settings is taken at the next start anyway. One NVIDIA card: nothing is set.
static bool gpu_bus(const LUID &luid, unsigned long long *at) // PCI bus, device, function as one number
{
    struct Open { LUID luid; UINT handle; } o = {luid, 0};
    struct Query { UINT handle; int type; void *data; UINT size; } q;
    struct Address { UINT bus, device, function; } pci = {};
    typedef LONG(APIENTRY * Call)(void *);
    HMODULE g = GetModuleHandleW(L"gdi32.dll");
    auto open = reinterpret_cast<Call>(reinterpret_cast<void *>(GetProcAddress(g, "D3DKMTOpenAdapterFromLuid")));
    auto query = reinterpret_cast<Call>(reinterpret_cast<void *>(GetProcAddress(g, "D3DKMTQueryAdapterInfo")));
    auto shut = reinterpret_cast<Call>(reinterpret_cast<void *>(GetProcAddress(g, "D3DKMTCloseAdapter")));
    if (!open || !query || !shut || open(&o)) return false;
    q = {o.handle, 6 /* KMTQAITYPE_ADAPTERADDRESS */, &pci, sizeof pci};
    const bool ok = query(&q) == 0;
    shut(&o.handle);
    *at = (unsigned long long)pci.bus << 32 | pci.device << 8 | pci.function;
    return ok;
}
static void cuda_take_card(const DXGI_ADAPTER_DESC1 &chosen)
{
    if (chosen.VendorId != 0x10DE) return;
    unsigned long long mine = 0, at = 0;
    if (!gpu_bus(chosen.AdapterLuid, &mine)) { logf("video: CUDA card not set (no PCI address)"); return; }
    IDXGIFactory1 *f = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return;
    std::map<unsigned long long, int> cards; // in bus order, as CUDA counts them with CUDA_DEVICE_ORDER=PCI_BUS_ID
    IDXGIAdapter1 *a = nullptr;
    for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++)
    {
        DXGI_ADAPTER_DESC1 d;
        if (gpu_real(a) && SUCCEEDED(a->GetDesc1(&d)) && d.VendorId == 0x10DE && gpu_bus(d.AdapterLuid, &at)) cards[at] = 1;
        release(a);
    }
    release(f);
    if (cards.size() < 2 || !cards.count(mine)) return;
    const int n = (int)std::distance(cards.begin(), cards.find(mine));
    wchar_t v[8];
    swprintf(v, 8, L"%d", n);
    SetEnvironmentVariableW(L"CUDA_DEVICE_ORDER", L"PCI_BUS_ID");
    SetEnvironmentVariableW(L"CUDA_VISIBLE_DEVICES", v);
    logf("video: CUDA shown card %d of %zu only%s", n, cards.size(), GetModuleHandleW(L"nvcuda.dll") ? " (too late: CUDA is loaded already)" : "");
}

// ---- start and stop ----
bool video_start(HWND w)
{
    window = w;
    IDXGIFactory6 *f = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return false;
    adapter = gpu_pick(f, w);
    release(f);
    if (!adapter) return false;
    DXGI_ADAPTER_DESC1 ad;
    adapter->GetDesc1(&ad);
    logf("video: %ls (%ls, %zu graphics cards)", ad.Description, gpu_how, video_gpu_names().size());
    { // the engines take the same card: DLSS FG and AMD FSR FG by this (their DLLs read it), RIFE and FSR 3 by engine_want_gpu
        wchar_t l[24];
        swprintf(l, 24, L"%08lx%08lx", (unsigned long)ad.AdapterLuid.HighPart, (unsigned long)ad.AdapterLuid.LowPart);
        SetEnvironmentVariableW(L"PK_GPU_LUID", l);
        engine_want_gpu(reinterpret_cast<const uint8_t *>(&ad.AdapterLuid));
        cuda_take_card(ad); // NVIDIA VFG and the RTX 30 checks
    }
    if (FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return false;
    // screen capture (Desktop Duplication, Windows Graphics Capture) works on this device from its own thread
    ID3D11Multithread *mt = nullptr;
    if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&mt)))) { mt->SetMultithreadProtected(TRUE); release(mt); }
    IDXGIDevice *xd = nullptr;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&xd)))) { if (!GetEnvironmentVariableW(L"PKAPP_PLAIN_PRIO", nullptr, 0)) xd->SetGPUThreadPriority(card_low ? 0 : 5); release(xd); }
    { // 1.0.5: the whole process (CUDA of VFG, Direct3D 12 of DLSS FG and DLSS 5 too) before other programs on the card: scheduling class HIGH
      // (REALTIME would need administrator rights). A game on the same card (screen input) gets the card after this program.
        static bool done;
        if (!done)
        {
            done = true;
            typedef LONG(APIENTRY * SetClass)(HANDLE, int);
            auto set_class = reinterpret_cast<SetClass>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"gdi32.dll"), "D3DKMTSetProcessSchedulingPriorityClass")));
            static const bool plain = GetEnvironmentVariableW(L"PKAPP_PLAIN_PRIO", nullptr, 0) != 0; // tests
            LONG r = set_class && !plain ? set_class(GetCurrentProcess(), 4 /* D3DKMT_SCHEDULINGPRIORITYCLASS_HIGH */) : -1;
            logf("video: graphics card priority HIGH %s (%08lx)", r == 0 ? "set" : "not set", (unsigned long)r);
        }
    }
    vs_full = make_vs(dev, vs_src);
    ps_convert = make_ps(dev, ps_convert_src);
    vs_hud = make_vs(dev, hud_src, "vs_full");
    ps_compose = make_ps(dev, hud_src, "ps_compose");
    cs_count = make_cs(dev, hud_src, "cs_count");
    cs_map = make_cs(dev, hud_src, "cs_map");
    {
        cs_ov_luma = make_cs(dev, ov_src, "cs_ov_luma");
        cs_ov_map = make_cs(dev, ov_src, "cs_ov_map");
        cs_ov_dh = make_cs(dev, ov_src, "cs_ov_dh");
        cs_ov_dv = make_cs(dev, ov_src, "cs_ov_dv");
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 32;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        dev->CreateBuffer(&bd, nullptr, &cb_ov);
        
    }
    cs_luma = make_cs(dev, hud_src, "cs_luma");
    cs_bits = make_cs(dev, hud_src, "cs_bits");
    cs_cell = make_cs(dev, hud_src, "cs_cell");
    cs_act = make_cs(dev, hud_src, "cs_act");
    cs_block = make_cs(dev, hud_src, "cs_block");
    cs_detail = make_cs(dev, hud_src, "cs_detail");
    cs_gain = make_cs(dev, hud_src, "cs_gain");
    D3D11_BUFFER_DESC b{48, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    dev->CreateBuffer(&b, nullptr, &cb_convert);
    b.ByteWidth = 32;
    dev->CreateBuffer(&b, nullptr, &cb_text);
    b.ByteWidth = 16;
    dev->CreateBuffer(&b, nullptr, &cb_hud);
    b.ByteWidth = 80; // 12-11: + where the made picture lies; 12-23: + the replaced panel
    dev->CreateBuffer(&b, nullptr, &cb_flags);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sd, &linear);
    D3D11_QUERY_DESC q{D3D11_QUERY_EVENT, 0};
    for (auto &x : query) dev->CreateQuery(&q, &x);
    dev->CreateQuery(&q, &hud_query);
    ID3D11Device5 *d5 = nullptr;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&d5))) && SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx4))) && FAILED(d5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) fence = nullptr;
    release(d5);
    dev->CreateQuery(&q, &spare_query);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.ScissorEnable = rd.DepthClipEnable = TRUE;
    dev->CreateRasterizerState(&rd, &scissor);
    no_stream = GetEnvironmentVariableW(L"PKAPP_NO_STREAM", nullptr, 0) != 0; // tests
    if (!scissor || !vs_full || !ps_convert || !vs_hud || !ps_compose || !cs_count || !cs_map || !cs_luma || !cs_bits || !cs_cell || !cs_act || !cs_block || !cb_text || !cb_flags || !cb_convert || !cb_hud || !hud_query) return false;
    pool.start();
    job_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    shown_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    item_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    setup_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ahead.full = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    stream_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    stream_handle = CreateThread(nullptr, 0, stream_main, nullptr, 0, nullptr);
    worker_handle = CreateThread(nullptr, 0, worker_main, nullptr, 0, nullptr);
    present_handle = CreateThread(nullptr, 0, present_main, nullptr, 0, nullptr);
    setup_handle = CreateThread(nullptr, 1 << 20, setup_main, nullptr, 0, nullptr);
    return worker_handle && present_handle && setup_handle;
}
void video_stop() // the capture must be closed first
{
    InterlockedExchange(&stop_all, 1);
    SetEvent(job_wake);
    SetEvent(item_wake);
    SetEvent(setup_wake);
    SetEvent(stream_wake);
    HANDLE h[4] = {worker_handle, present_handle, setup_handle, stream_handle};
    bool ended = WaitForMultipleObjects(4, h, TRUE, 8000) == WAIT_OBJECT_0;
    pool.finish();
    if (!ended) { logf("video: a thread did not stop"); return; } // the process ends next; never free what a thread still uses
    AcquireSRWLockExclusive(&gl.l);
    link_hud_free();
    free_textures(0, TEXTURES);
    free_input();
    for (auto &x : query) release(x);
    release(hud_query);
    release(fence);
    release(ctx4);
    release(spare_query);
    ctx->ClearState();
    ctx->Flush();
    ReleaseSRWLockExclusive(&gl.l);
}
