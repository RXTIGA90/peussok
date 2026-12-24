// SPDX-License-Identifier: GPL-3.0-only
// 12-21 (user: the compass letters ghost with 4x). The HUD of a game moves in its own way over a world that turns fast behind it.
// A model that makes a picture between two originals follows the world and drags the letters along: the compass showed them two and
// three times, icons bent. Here:
//   1. HUD is found as DLSS 5 does (nr.cpp ui1: flat inside, a hard step at the edge, in the bands at the top and the bottom).
//   2. Every 8x8 cell of it is looked for in the original before. What moves with the world around it is world (wires, roofs) and stays.
//   3. The engine gets the original with the rest filled in from around it, so there is nothing to drag.
//   4. The HUD goes back over every made picture, at its own place for that moment.
// 12-22 (user, a race's clock: "숫자도 깨지는데"): digits that change in place go nowhere: between two of them there is nothing to draw.
//   5. What has been HUD at the same place for a while, is HUD in both originals, and fits no motion is shown as one original has it,
//      the nearer one (Cell.w 2), never a mix of two digits.
// The originals themselves are shown as they came.
#include "base.h"
#include "sys.h"
#include "hudlayer.h"
#include "shaderset.h"
#include <d3dcompiler.h>
#include <cstring>
#include <algorithm>
#include <string>

static const char src[] = R"(
#ifndef SHOW
#define SHOW 0
#define RIM 0
#define HOLD 1
#endif
#ifndef FAST
#define FAST 44
#endif
#ifndef OWN
#define OWN 8
#endif
#ifndef ALL
#define ALL 0.7
#endif
#ifndef APART
#define APART 20
#endif
#ifndef WARP
#define WARP 0.6
#endif
#ifndef FIT
#define FIT 0.65
#endif
#ifndef SUD
#define SUD 0.3
#endif
#ifndef FINE
#define FINE 1
#endif
#ifndef STILL
#define STILL 2
#endif
cbuffer C:register(b0){float2 size;uint2 cells;float2 msize;float t;uint past;uint rows0;uint skip;uint grp;uint young;};
SamplerState s:register(s0);
Texture2D B:register(t0);Texture2D A:register(t1);Texture2D<float2> Motion:register(t2);
Texture2D<float> Seed:register(t3);Texture2D<float> Mask:register(t4);Texture2D<float2> LB:register(t5);Texture2D<float2> LA:register(t6);
Texture2D<float4> Cell:register(t7);Texture2D Fill:register(t8);Texture2D Clean:register(t9);Texture2D<float2> Camera:register(t10);
Texture2D<float4> Hue:register(t11);Texture2D Other:register(t12);Texture2D<float> Chg:register(t13);Texture2D<float> Trust:register(t14);Texture2D<float4> Brim:register(t15);Texture2D<float> Fits:register(t16);RWTexture2D<float> O1:register(u0);RWTexture2D<float2> O2:register(u1);RWTexture2D<float4> O4:register(u2);
// 12-24: a cell's long search held everything up, though the card had next to nothing to do: a few cells went through thousands of places one
// after the other. The cells that need it are listed, and 64 threads share the places of each; which place wins is as before, to the bit.
struct Job{uint2 c;float2 g;float rw;};AppendStructuredBuffer<Job> More:register(u3);StructuredBuffer<Job> Jobs:register(t17);
groupshared float2 gb[64];groupshared float gw[49];groupshared float gq[49];groupshared float gs[196];groupshared float gz[196];groupshared float3 gv;groupshared float2 gl[64];groupshared int gdone;groupshared float3 gt;
static const float3 Y=float3(0.2126,0.7152,0.0722);
float band(float y){return max(1-smoothstep(0.13,0.16,y),smoothstep(0.73,0.76,y));}
// and the very middle, where a crosshair is
float zone(float2 u){return max(band(u.y),all(abs(u-0.5)<float2(1/32.0,1/16.0))?1:0);}
bool mid(int2 c){return all(abs((c+0.5)*8/size-0.5)<float2(1/32.0,1/16.0));}
float3 px(float2 p){return B.SampleLevel(s,(p+0.5)/size,0).rgb;}
float most(float3 v){return max(v.r,max(v.g,v.b));}
// 12-24: outside the picture there is no black: the lowest lines were taken for HUD and came out as broken dots
float3 at(float2 p){return B.Load(int3(clamp(p,0,size-1),0)).rgb;}
float ui1(float2 p){float3 m=at(p);float a=9,b=-9;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){float l=dot(at(p+float2(i,j)),Y);a=min(a,l);b=max(b,l);}
 if(b-a>=0.05)return 0;float h=0;[unroll]for(int r=0;r<8;r++){float2 z;sincos(r*0.785398,z.y,z.x);h=max(h,max(most(abs(at(p+round(z*3))-m)),most(abs(at(p+round(z*5))-m))));}
 return (1-smoothstep(0.02,0.05,b-a))*smoothstep(0.2,0.35,h);}
// the middle, pixel by pixel: how long it has stood the same, apart from what is around it, while the world turned
int2 org(){return int2(size/2)-int2(size/float2(32,16));}
// 12-23 (user: a guard rail wobbles as it goes by): a rail that slides along itself looks the same in the same place, too, and was taken for a
// crosshair. A line that goes on to both sides (a crosshair ends soon), and was there as well where the world around comes from, tells nothing
bool slides(int2 q,float3 m){bool on=false;[loop]for(int e=0;e<24&&!on;e++){float2 z;sincos(e*0.1309,z.y,z.x);int n=0;[unroll]for(int i=0;i<4;i++)if(most(abs(px(q+z*(i<2?i*2-1:i*2-5)*(i<2?48:90))-m))<0.12)n++;on=n>=3;}
 if(!on)return false;float2 d[6];[unroll]for(int i=0;i<5;i++)d[i]=Motion.SampleLevel(s,(q+0.5+(i<4?(i<2?float2(i*2-1,0):float2(0,i*2-5))*56:float2(0,0)))/size,0)*size/msize;d[5]=Camera[uint2(0,0)];
 [loop]for(int k=0;k<6;k++){if(length(d[k])<=3)continue;int n=0,f=0;[loop]for(int j=0;j<25;j++){float2 p=q+(int2(j%5,j/5)-2)*2;if(most(abs(px(p)-m))>0.08)continue;n++;if(most(abs(A.SampleLevel(s,(p+d[k]+0.5)/size,0).rgb-m))<0.1)f++;}if(f*4>=n*3)return true;}
 return false;}
// and the world goes by on two opposite sides of a crosshair; the bright rim of a rider's helmet, who stands on the screen, has the helmet on one
bool alone(int2 q){[loop]for(int r=0;r<4;r++){float2 z;sincos(r*0.785398,z.y,z.x);int2 a=q+int2(round(z*14)),b=q-int2(round(z*14));if(most(abs(B.Load(int3(a,0)).rgb-A.Load(int3(a,0)).rgb))>0.04&&most(abs(B.Load(int3(b,0)).rgb-A.Load(int3(b,0)).rgb))>0.04)return true;}return false;}
[numthreads(8,8,1)]void stay(uint3 id:SV_DispatchThreadID){int2 q=org()+id.xy;float3 m=B.Load(int3(q,0)).rgb;float o=Seed[id.xy];float d=most(abs(m-A.Load(int3(q,0)).rgb));bool same=d<0.08;
 int h=0;[unroll]for(int r=0;r<8;r++){float2 z;sincos(r*0.785398,z.y,z.x);if(max(most(abs(B.Load(int3(q+round(z*3),0)).rgb-m)),most(abs(B.Load(int3(q+round(z*6),0)).rgb-m)))>0.12)h++;} // beside a line only two or three sides see it
 O1[id.xy]=!same?(h>=4&&d<0.2?o-0.04:o*0.7):length(Camera[uint2(0,0)])<=3?o:h>=4?(slides(q,m)?max(o-0.03,0):!alone(q)?o:min(o+0.06,1)):max(o-(h?0.01:0.06),0);} // over something as bright as itself it is not seen for a moment
// a quarter the size: does any of the 4x4 pixels look like HUD?; the brightness and its blurred version for the search
[numthreads(8,8,1)]void seed(uint3 id:SV_DispatchThreadID){float2 p=id.xy*4;float u=0;
 if(band((p.y+2)/size.y)<=0){if(zone((p+2)/size)>0)[loop]for(int n=0;n<16;n++)u=max(u,Seed[int2(p)+int2(n&3,n>>2)-org()]>0.6?1:0);O1[id.xy]=u;return;}
 [branch]if(zone((p+2)/size)>0){
 float3 lo=9,hi=-9;[unroll]for(int j=-2;j<=2;j++)[unroll]for(int i=-2;i<=2;i++){float3 c=at(p+1.5+float2(i,j)*3);lo=min(lo,c);hi=max(hi,c);}
 [branch]if(most(hi-lo)>0.15){[loop]for(int n=0;n<16;n++)u=max(u,ui1(p+float2(n&3,n>>2)));}}
 O1[id.xy]=u;}
[numthreads(8,8,1)]void small(uint3 id:SV_DispatchThreadID){float2 p=id.xy*4;if(zone((p+2)/size)<=0){O2[id.xy]=0;return;}
 float l=0;[unroll]for(int j=0;j<2;j++)[unroll]for(int i=0;i<2;i++)l+=dot(px(p+0.5+float2(i,j)*2),Y);l/=4;
 float g=0,w=0;[unroll]for(int y=-3;y<=3;y++)[unroll]for(int x=-3;x<=3;x++){float k=exp(-(x*x+y*y)/4.5);g+=k*dot(px(p+1.5+float2(x,y)*7),Y);w+=k;}
 O2[id.xy]=float2(l-g/w,g/w);}
[numthreads(8,8,1)]void sum(uint3 id:SV_DispatchThreadID){float u=0;[unroll]for(int j=-2;j<=2;j++)[unroll]for(int i=-2;i<=2;i++)u+=Seed[clamp(int2(id.xy)+int2(i,j),0,int2(size/4)-1)];O1[id.xy]=u/25;}
[numthreads(8,8,1)]void mask(uint3 id:SV_DispatchThreadID){int2 p=id.xy,m=int2(size/4)-1;float u=Seed[p];[unroll]for(int i=0;i<4;i++){int2 z=(i<2?int2(i,1-i):int2(1,i*2-5))*3;u=max(u,min(Seed[clamp(p+z,0,m)],Seed[clamp(p-z,0,m)]));}float b=band((id.y*4+2)/size.y);O1[p]=b>0?smoothstep(0.25,0.45,u)*b:smoothstep(0.05,0.15,u)*zone((id.xy*4+2)/size);}
// how long a cell has been HUD (0..1): slowly up, at once down, so what the world only carries by never gets there
[numthreads(8,4,1)]void keep(uint3 id:SV_DispatchThreadID){int2 c=id.xy,Q=int2(size/4)-1;if(any(id.xy>=cells))return;float m=0;[unroll]for(int k=0;k<4;k++)m=max(m,Mask[min(c*2+int2(k&1,k>>1),Q)]);
 float o=Seed[c];O1[c]=m>0.5?min(o+0.07,1):o*0.7;}
float was(int2 c){int2 Q=int2(size/4)-1;float m=0;[unroll]for(int k=0;k<4;k++)m=max(m,Fill[min(c*2+int2(k&1,k>>1),Q)].r);return m;} // HUD in the original before
float now(int2 c){int2 Q=int2(size/4)-1;float m=0;[unroll]for(int k=0;k<4;k++)m=max(m,Mask[clamp(c*2+int2(k&1,k>>1),0,Q)]);return m;}
// the camera's motion: of 35 places all over the picture the one the others agree with most
[numthreads(1,1,1)]void camera(uint3 id:SV_DispatchThreadID){float2 v[35];[loop]for(int i=0;i<35;i++)v[i]=Motion.SampleLevel(s,float2((i%7+0.5)/7,0.12+0.76*(i/7+0.5)/5),0)*size/msize;
 float b=1e9;float2 o=0;[loop]for(int j=0;j<35;j++){float d=0;[loop]for(int k=0;k<35;k++)d+=min(length(v[k]-v[j]),40);if(d<b){b=d;o=v[j];}}O2[uint2(0,0)]=o;}
// the detail of a picture (without the soft light behind it), so a letter is found over another sky
float hb(float2 p){return clamp(dot(px(p),Y)-LB.SampleLevel(s,(p+0.5)/size,0).y,-0.25,0.25);}
float ha(float2 p){return clamp(dot(A.SampleLevel(s,(p+0.5)/size,0).rgb,Y)-LA.SampleLevel(s,(p+0.5)/size,0).y,-0.25,0.25);}
float hbq(int2 q){return clamp(LB[q].x,-0.25,0.25);}float haq(int2 q){return clamp(LA[clamp(q,0,int2(size/4)-1)].x,-0.25,0.25);}
// not the very edge of the picture (the world comes in there), and at the bottom only the corners, where maps are: the player is in the middle
bool off(int2 c){return any(c<2)||any(c+2>=int2(cells))||(c.y*2>(int)cells.y&&abs((c.x+0.5)/cells.x-0.5)<0.28);}
// another thing is behind than in the original before (something right in front of the camera): then nothing here tells what changed;
// what has been changing until now (Chg) is what changes, the rest of the HUD at the bottom stands
bool sudden(int2 c){int2 Q=int2(size/4)-1;float m=0;[unroll]for(int i=0;i<15;i++){int2 q=clamp(c*2+int2(i%5-2,i/5-1)*13,0,Q);m+=abs(LB[q].y-LA[q].y);}return m>15*0.07;}
[numthreads(8,4,1)]void learn(uint3 id:SV_DispatchThreadID){int2 c=id.xy;if(any(id.xy>=cells))return;float o=Chg[c];O1[c]=c.y*2<=(int)cells.y?0:sudden(c)?o:Cell[c].w>1.5?min(o+0.2,1):max(o-0.015,0);}
// how badly the letters here (Mask) fit at d in the original before, whatever is behind; w: how much of a letter there is
float lone(float2 o,float2 d,out float w){float r=0;w=0;[loop]for(int i=0;i<64;i++){float2 p=o+(float2(i%8,i/8)-3.5)*3;float k=Mask.SampleLevel(s,(p+0.5)/size,0);if(k<0.5)continue;w++;r+=min(abs(dot(px(p)-A.SampleLevel(s,(p+d+0.5)/size,0).rgb,Y)),0.25);}return w>0?r/w:1;}
// in the lower middle, where the player is, only signs in a strong flat colour are HUD
bool vivid(int2 c){int k=0;[loop]for(int i=0;i<25;i++){float3 q=px(c*8+3.5+(float2(i%5,i/5)-2)*8);if(most(q)>0.3&&most(q)-min(q.r,min(q.g,q.b))>0.2)k++;}return k>=4;}
bool out_(int2 c){return off(c)&&(any(c<2)||any(c+2>=int2(cells))||!vivid(c));}
// the colour of the letters that change: what is found again and again in every picture (what is behind is not), taken over from the
// neighbour that knows it best; kept while something else is suddenly behind. a: how sure
[numthreads(8,4,1)]void tint(uint3 id:SV_DispatchThreadID){int2 c=id.xy;if(any(id.xy>=cells))return;float4 h=Hue[c];O4[c]=h;if(c.y*2<=(int)cells.y||Chg[c]<=0.05||sudden(c))return;
 [loop]for(int n=0;n<9;n++){float4 k=Hue[clamp(c+int2(n%3-1,n/3-1)*2,0,int2(cells)-1)];if(k.a>h.a+0.1)h=float4(k.rgb,k.a*0.95);}
 int f=0;float3 top=0;[loop]for(int i=0;i<64;i++){float3 q=px(c*8+3.5+(float2(i%8,i/8)-3.5)*4);if(most(abs(q-h.rgb))<0.05)f++;if(dot(q,Y)>dot(top,Y))top=q;}
 O4[c]=h.a<0.05?float4(top,0.1):float4(h.rgb,f>=2?min(h.a+0.05,1):h.a-0.02);}
// 12-23: poles and a gate before a plain sky moved unlike the sky around them and were taken for marks of the compass, cut into blocks. A mark
// hangs there by itself, always at the same height; what goes on below, with an edge in it and the same motion, is the world
bool goes_on(int2 c,float2 d){if(abs(d.x)<4||abs(d.y)>max(1.5,0.05*abs(d.x)))return true;
 {int n=0;[loop]for(int i=0;i<93;i++){int2 q=c+int2((i%31-15)*2,(i/31-1)*2);if(all(q>=0)&&all(q<int2(cells))&&now(q)>0.5)n++;}if(n>37)return true;} // a long row of letters: a name on the big map, which grows as the map does
 int k=0;float2 last=1e5;float2 o=c*8+3.5;float w[25];float av=0,sq=0;[loop]for(int a=0;a<25;a++){w[a]=hb(o+(int2(a%5,a/5)-2)*6);av+=w[a];sq+=w[a]*w[a];}float dev=max(sqrt(max(sq/25-av*av/625,0)),0.02);
 [loop]for(int i=0;i<28;i++){float2 p=o+float2((i%7-3)*30,110+(i/7)*30);if(abs(dot(px(p),Y)-LB.SampleLevel(s,(p+0.5)/size,0).y)<=0.03)continue;float2 m=Motion.SampleLevel(s,(p+0.5)/size,0)*size/msize;
  if(abs(m.x-d.x)<max(5,0.25*abs(d.x)))k++;if(k>=3)return true;
  if(length(m)<3||length(m-last)<2)continue;last=m; // what is here goes along with what is below, too
  float b=1e9;[loop]for(int n=0;n<25;n++){float2 e=m+(int2(n%5,n/5)-2)*2;float r=0;[loop]for(int q=0;q<25;q++){float z=ha(o+(int2(q%5,q/5)-2)*6+e)-w[q];r+=z*z;}b=min(b,r);}
  if(sqrt(b/25)/dev<0.5)return true;}
 return false;}
// per 2x2 cells at the bottom: x: of the edges that are not as in the original before, how many are found there at one other place (-1: nothing
// changes); an edge is let off half its height, as icons go by parts of a pixel
[numthreads(8,4,1)]void fits(uint3 id:SV_DispatchThreadID){int2 c=id.xy*2;O1[id.xy]=-1;if(any(c+1>=int2(cells))||c.y*2<=(int)cells.y||!past||max(max(now(c),now(c+1)),max(now(c+int2(1,0)),now(c+int2(0,1))))<0.5)return;
 Job more;more.c=id.xy;more.g=0;more.rw=0;More.Append(more);}
groupshared float4 fv[196];groupshared int2 fa[48];groupshared float4 fw[48];groupshared int fn;groupshared int fr[325];groupshared int2 fd[3];
[numthreads(64,1,1)]void fits2(uint3 G:SV_GroupID,uint gi:SV_GroupIndex){uint2 id=Jobs[G.x].c;int2 c=id*2,o=c*8+8;int I=gi;
 {[loop]for(int i=I;i<196;i+=64){fv[i]=0;int j=(i*57)%196;int2 p=o+int2(j%14,j/14)*3-20;if(any(p<1)||any(p+2>=int2(size)))continue;float3 b=B.Load(int3(p,0)).rgb;if(most(abs(b-A.Load(int3(p,0)).rgb))<0.08)continue;
  float3 lo=b,hi=b;[unroll]for(int e=0;e<9;e++){float3 q=B.Load(int3(p+int2(e%3,e/3)-1,0)).rgb;lo=min(lo,q);hi=max(hi,q);}float g=most(hi-lo);if(g<0.1)continue;fv[i]=float4(b,0.03+0.5*g);}}GroupMemoryBarrierWithGroupSync();
 if(!gi){int n=0;[loop]for(int i=0;i<196&&n<48;i++)if(fv[i].a>0){int j=(i*57)%196;fa[n]=o+int2(j%14,j/14)*3-20;fw[n]=fv[i];n++;}fn=n;}GroupMemoryBarrierWithGroupSync();
 // the wide search with sixteen of them, the best three places with all: only 0.75 matters (trust)
 int few=min(fn,16);if(fn>=6){[loop]for(int k=I;k<325;k+=64){int2 d=int2(k%25,k/25)*2-int2(24,12);int r=0;[loop]for(int a=0;a<few;a++)r+=most(abs(A.Load(int3(clamp(fa[a]+d,0,int2(size)-1),0)).rgb-fw[a].rgb))<fw[a].a;fr[k]=r;}}GroupMemoryBarrierWithGroupSync();
 if(!gi){int3 top=-1;int2 td[3];td[0]=td[1]=td[2]=0;if(fn>=6)[loop]for(int k=0;k<325;k++){if(k==162)continue;int r=fr[k];int2 d=int2(k%25,k/25)*2-int2(24,12);
  if(r>top.x){top=int3(r,top.x,top.y);td[2]=td[1];td[1]=td[0];td[0]=d;}else if(r>top.y){top=int3(top.x,r,top.y);td[2]=td[1];td[1]=d;}else if(r>top.z){top.z=r;td[2]=d;}}fd[0]=td[0];fd[1]=td[1];fd[2]=td[2];}GroupMemoryBarrierWithGroupSync();
 if(I<36){int r=-1;int2 d=(I<27?fd[min(I/9,2)]:0)+int2(I%3,(I%9)/3)-1;if(fn>=6&&any(d!=0)){r=0;[loop]for(int a=0;a<fn;a++)r+=most(abs(A.Load(int3(clamp(fa[a]+d,0,int2(size)-1),0)).rgb-fw[a].rgb))<fw[a].a;}fr[I]=r;}GroupMemoryBarrierWithGroupSync();
 if(gi||fn<6)return;int be=-1;[loop]for(int z=0;z<36;z++)be=max(be,fr[z]);O1[id]=(float)be/fn;}
[numthreads(8,4,1)]void find(uint3 id:SV_DispatchThreadID){int2 c=id.xy,Q=int2(size/4)-1;if(any(id.xy>=cells))return;float m=0;[unroll]for(int k=0;k<4;k++)m=max(m,Mask[min(c*2+int2(k&1,k>>1),Q)]);
 if(past&&mid(c)){O4[c]=now(c)>0.5&&was(c)>0.02?float4(0,0,1,2):0;return;} // a crosshair (stay)
 if(m<0.02||!past||out_(c)){O4[c]=0;return;}
 bool sign=off(c);float2 o=c*8+3.5;bool low=c.y*2>(int)cells.y,held=Seed[c]>0.6&&m>0.5&&was(c)>0.5;
 // the world's motion around here: the middle one of nine places, far apart: before a plain wall the places near a letter take its motion
 float vx[9],vy[9];[unroll]for(int n=0;n<9;n++){float2 v=Motion.SampleLevel(s,(o+(float2(n%3,n/3)-1)*float2(300,90))/size,0)*size/msize;vx[n]=v.x;vy[n]=v.y;}
 [unroll]for(int e=0;e<5;e++)[unroll]for(int f=e+1;f<9;f++){float a=min(vx[e],vx[f]),b=max(vx[e],vx[f]);vx[e]=a;vx[f]=b;a=min(vy[e],vy[f]);b=max(vy[e],vy[f]);vy[e]=a;vy[f]=b;}
 float2 g=float2(vx[4],vy[4]),cam=Camera[uint2(0,0)];
 // where the picture behind is plain the motion around is that of the letters themselves: then the whole camera's motion counts
 bool turning=length(cam)>12;if(turning&&length(g-cam)>0.5*length(cam))g=cam;
 bool creeps=false;
 // the same pixels as before, and not just a plain place: it stands still, whatever goes by beside it
 {int k=0;float lo=9,hi=-9;[loop]for(int n=0;n<36;n++){float2 p=o+(float2(n%6,n/6)-2.5)*2;float3 q=px(p);if(most(abs(q-A.SampleLevel(s,(p+0.5)/size,0).rgb))<0.03){float l=dot(q,Y);lo=min(lo,l);hi=max(hi,l);k++;}}
  // 12-23: a letter that creeps along (two pixels a picture) is much the same in the same place, too, and was drawn there again, double: a small step fits it far better
  if(low&&k<34){float q[36],r0=0,r1=1e9;[loop]for(int n=0;n<36;n++){float2 p=o+(float2(n%6,n/6)-2.5)*2;q[n]=dot(px(p),Y);r0+=min(abs(dot(A.SampleLevel(s,(p+0.5)/size,0).rgb,Y)-q[n]),0.25);}
   if(r0>0.7)[loop]for(int e=0;e<16;e++){float2 z;sincos(e*0.785398,z.y,z.x);z*=e<8?2:4;float r=0;[loop]for(int n=0;n<36;n++)r+=min(abs(dot(A.SampleLevel(s,(o+(float2(n%6,n/6)-2.5)*2+z+0.5)/size,0).rgb,Y)-q[n]),0.25);r1=min(r1,r);}
   creeps=r1<0.5*r0;}
  if(k>=16&&hi-lo>0.1&&!creeps){O4[c]=float4(0,0,1,-2);return;}}
 if(low&&held&&sudden(c)){O4[c]=float4(0,0,SHOW?4:Chg[c]>0.3&&HOLD?-5:1,Chg[c]>0.3?2:-2);return;}
 // how badly these pixels fit when they go with the world (z, for vote)
 float rw=1e9;{float k[36];[loop]for(int n=0;n<36;n++)k[n]=hb(o+(float2(n%6,n/6)-2.5)*2);[loop]for(int y=-1;y<=1;y++)[loop]for(int x=-1;x<=1;x++){float r=0;[loop]for(int n=0;n<36;n++){float z=ha(o+(float2(n%6,n/6)-2.5)*2+g+float2(x,y)*2)-k[n];r+=z*z;}rw=min(rw,sqrt(r/36));}}
 if(m<0.5){O4[c]=float4(0,0,rw,0);return;}
 float w[49],sq=0,av=0;[loop]for(int i=0;i<49;i++){w[i]=hb(o+(int2(i%7,i/7)-3)*4);av+=w[i];sq+=w[i]*w[i];}
 float dev=max(sqrt(max(sq/49-av*av/2401,0)),0.02);
 // 12-22 night (user: a map that turns breaks into steps): what the motion field explains pixel by pixel (a map that turns too) is the engine's (-3)
 if(low&&Trust[c]<=0.3){float r=0;[loop]for(int i=0;i<49;i++){float2 p=o+(int2(i%7,i/7)-3)*4;float z=ha(p+Motion.SampleLevel(s,(p+0.5)/size,0)*size/msize)-w[i];r+=z*z;}if(sqrt(r/49)/dev<WARP){O4[c]=float4(0,0,rw,-3);return;}}
 float be=1e9;float2 bd=g;
 [loop]for(int y=-1;y<=1;y++)[loop]for(int x=-1;x<=1;x++){float2 d=g+float2(x,y)*3;float r=0;[loop]for(int i=0;i<49;i++){float z=ha(o+(int2(i%7,i/7)-3)*4+d)-w[i];r+=z*z;}if(r<be){be=r;bd=d;}}
 // what stands still (-2) is the engine's: it does that well. And a bar looks the same all along, it would be found anywhere on itself
 float e0=0;[loop]for(int i=0;i<49;i++){float z=ha(o+(int2(i%7,i/7)-3)*4)-w[i];e0+=z*z;}
 if(sqrt(e0/49)/dev<0.45&&!creeps){O4[c]=float4(0,0,rw,-2);return;}
 if(sqrt(be/49)/dev<0.45){O4[c]=float4(bd,rw,sign&&length(Motion.SampleLevel(s,(o+0.5)/size,0)*size/msize-bd)>3?1:-1);return;} // goes with the world, and the engine knows it (the names on the big map)
 // 12-24 (demo video: "1.10 km" under the compass broke): before a palm that goes by a letter that stands did not look as before with what is
 // around it, and a "1" was found on the next "1". The letters' own pixels, whatever is behind: at the same place, and not 8 beside it?
 if(!low&&!sign){float k0,k1,k2,l0=lone(o,0,k0);[branch]if(k0>=8&&l0<0.05){if(min(lone(o,float2(-8,0),k1),lone(o,float2(8,0),k2))>l0+0.04){O4[c]=float4(0,0,rw,-2);return;}}} // nested: && works out both sides
 O4[c]=float4(0,0,rw,0);Job more;more.c=c;more.g=g;more.rw=rw;More.Append(more);}
[numthreads(64,1,1)]void find2(uint3 G:SV_GroupID,uint gi:SV_GroupIndex){Job job=Jobs[G.x];int2 c=job.c,Q=int2(size/4)-1;float2 g=job.g,cam=Camera[uint2(0,0)];float rw=job.rw;
 float m=0;[unroll]for(int k0=0;k0<4;k0++)m=max(m,Mask[min(c*2+int2(k0&1,k0>>1),Q)]);
 bool sign=off(c);float2 o=c*8+3.5;bool low=c.y*2>(int)cells.y,held=Seed[c]>0.6&&m>0.5&&was(c)>0.5,turning=length(cam)>12;int2 q=c*2;int I=gi;
 if(I<49){gw[I]=hb(o+(int2(I%7,I/7)-3)*4);gq[I]=hbq(clamp(q+int2(I%7,I/7)-3,0,Q));}{[loop]for(int i=I;i<196;i+=64)gs[i]=hb(o+(float2(i%14,i/14)-6.5)*2);}if(!gi)gdone=0;GroupMemoryBarrierWithGroupSync();
 int far=sign?56:24; // a sign over the place to go to crosses the picture as fast as the camera turns
 int st=low&&!sign?FINE:2,nx=2*far/st+1,all_=nx*(16/st+1);float2 b=float2(1e9,0);
 [loop]for(int n=I;n<all_;n+=64){int x=-far+(n%nx)*st,y=-8+(n/nx)*st;float r=0;[loop]for(int i=0;i<49;i+=2){float z=haq(q+int2(i%7,i/7)-3+int2(x,y))-gq[i];r+=z*z;}r*=1+(sign?0.0001:0.0004)*(x*x+y*y);if(r<b.x)b=float2(r,n);}gb[I]=b;GroupMemoryBarrierWithGroupSync();
 if(!gi){float2 b=float2(1e9,0);[loop]for(int k=0;k<64;k++)if(gb[k].x<b.x||(gb[k].x==b.x&&gb[k].y<b.y))b=gb[k];gv=float3(-far+((int)b.y%nx)*st,-8+((int)b.y/nx)*st,0);}GroupMemoryBarrierWithGroupSync();
 if(I<9){int2 b1=gv.xy;float r=0;[loop]for(int i=0;i<49;i++){float z=haq(q+int2(i%7,i/7)-3+b1+int2(I%3-1,I/3-1))-gq[i];r+=z*z;}gb[I]=float2(r,I);}GroupMemoryBarrierWithGroupSync();
 if(!gi){float2 b=float2(1e9,0);[loop]for(int k=0;k<9;k++)if(gb[k].x<b.x||(gb[k].x==b.x&&gb[k].y<b.y))b=gb[k];gv.xy=(gv.xy+float2((int)b.y%3-1,(int)b.y/3-1))*4;}GroupMemoryBarrierWithGroupSync();
 if(I<25){float2 d=gv.xy+float2(I%5-2,I/5-2)*2;float r=0;[loop]for(int i=0;i<49;i++){float z=ha(o+(int2(i%7,i/7)-3)*4+d)-gw[i];r+=z*z;}gb[I]=float2(r,I);}GroupMemoryBarrierWithGroupSync();
 if(!gi){float2 b=float2(1e9,0);[loop]for(int k=0;k<25;k++)if(gb[k].x<b.x||(gb[k].x==b.x&&gb[k].y<b.y))b=gb[k];gv.xy+=float2((int)b.y%5-2,(int)b.y/5-2)*2;}GroupMemoryBarrierWithGroupSync();
 if(I<9){float2 d=gv.xy+float2(I%3-1,I/3-1);float r=0;[loop]for(int i=0;i<196;i++){float z=ha(o+(float2(i%14,i/14)-6.5)*2+d)-gs[i];r+=z*z;}gb[I]=float2(r,I);}GroupMemoryBarrierWithGroupSync();
 if(!gi){float2 b=float2(1e9,0);[loop]for(int k=0;k<9;k++)if(gb[k].x<b.x||(gb[k].x==b.x&&gb[k].y<b.y))b=gb[k];gv=float3(gv.xy+float2((int)b.y%3-1,(int)b.y/3-1),b.x);}GroupMemoryBarrierWithGroupSync();
 // "10" to "09": the "0" was found on the "0" beside it: what has letters beside it in its line that stand, stands, too
 if(I<18&&!low&&!sign&&abs(gv.x)>10&&abs(gv.y)<4){int i=I/3;float k,l=lone(o+float2((i<3?i-3:i-2)*24,0),float2(I%3==1?-8:I%3==2?8:0,0),k);gl[I]=float2(l,k);}GroupMemoryBarrierWithGroupSync();
 if(!gi&&!low&&!sign&&abs(gv.x)>10&&abs(gv.y)<4){[loop]for(int i=0;i<6;i++)if(gl[i*3].y>=8&&gl[i*3].x<0.05&&min(gl[i*3+1].x,gl[i*3+2].x)>gl[i*3].x+0.04)gdone=1;}GroupMemoryBarrierWithGroupSync();
 if(I<46&&!gdone&&!low&&!sign&&length(gv.xy)>10){float k,l=lone(o,I<45?float2(int2(I%9-4,I/9-2)*2):gv.xy,k);gl[I]=float2(l,k);}GroupMemoryBarrierWithGroupSync();
 if(!gi){gt=float3(0,0,9);if(!gdone&&!low&&!sign&&length(gv.xy)>10){float lb=9,k=gl[44].y;float2 bs=0;[loop]for(int i=0;i<45;i++)if(gl[i].x<lb){lb=gl[i].x;bs=int2(i%9-4,i/9-2)*2;}if(k>=8&&lb<0.07&&lb<gl[45].x+0.01)gt=float3(bs,lb);}}GroupMemoryBarrierWithGroupSync();
 if(I<9&&gt.z<9){float k,l=lone(o,gt.xy+int2(I%3-1,I/3-1),k);gl[I]=float2(l,k);}GroupMemoryBarrierWithGroupSync();
 if(!gi&&gt.z<9){float lb=gt.z;float2 b2=gt.xy;[loop]for(int j=0;j<9;j++)if(gl[j].x<lb){lb=gl[j].x;gt.xy=b2+int2(j%3-1,j/3-1);}gt.z=lb<0.06?lb:9;}GroupMemoryBarrierWithGroupSync();
 if(I<2&&gt.z<9){float k,l=lone(o,gt.xy+float2(I?8:-8,0),k);gl[I]=float2(l,k);}if(gt.z<9){[loop]for(int i=I;i<196;i+=64){float z=ha(o+(float2(i%14,i/14)-6.5)*2+gt.xy)-gs[i];gz[i]=z*z;}}GroupMemoryBarrierWithGroupSync();
 if(!gi&&gt.z<9&&min(gl[0].x,gl[1].x)>gt.z+0.04){float be=0;[loop]for(int i=0;i<196;i++)be+=gz[i];gv=float3(gt.xy,be);}GroupMemoryBarrierWithGroupSync();
 if(I<4){float2 d=gv.xy+(I<2?float2(I*24-12,0):float2(0,I*24-60));float r=0;[loop]for(int i=0;i<196;i+=3){float z=ha(o+(float2(i%14,i/14)-6.5)*2+d)-gs[i];r+=z*z;}gb[I].x=r;}GroupMemoryBarrierWithGroupSync();
 if(gi)return;if(gdone){O4[c]=float4(0,0,rw,-2);return;}
 float2 bd=gv.xy;float be=gv.z,sq=0,av=0;{[loop]for(int i=0;i<196;i++){av+=gs[i];sq+=gs[i]*gs[i];}}float dev=max(sqrt(max(sq/196-av*av/38416,0)),0.02);
 // a straight edge fits anywhere along itself: it tells nothing by itself, the cells beside it may take it along (vote)
 float ne=min(min(gb[0].x,gb[1].x),min(gb[2].x,gb[3].x));
 float er=sqrt(be/196)/dev;bool sure=sqrt(ne/66)/dev>er+0.3;
 // 12-23: a wire or the edge of a roof before the sky, aslant, too: all its slopes point one way
 bool wire=false;if(!low){float X=0,Z=0,W=0;[loop]for(int i=0;i<169;i++){int a=i%13+(i/13)*14;float x=gs[a+1]-gs[a],y=gs[a+14]-gs[a];X+=x*x;Z+=y*y;W+=x*y;}float t=sqrt((X-Z)*(X-Z)+4*W*W);wire=X+Z-t<0.12*(X+Z+t);if(wire)sure=false;}
bool own=length(bd-g)>max(3,0.15*length(g));
 // at the bottom the player's legs move in their own way too: what is large there is no marker, the engine sees where it goes
 if(sign)own=er<0.5;else if(own&&low&&!held){int k=0;[unroll]for(int i=0;i<8;i++){float2 a;sincos(i*0.785398,a.y,a.x);if(length(Motion.SampleLevel(s,(o+a*56)/size,0)*size/msize-bd)<max(4,0.2*length(bd)))k++;}if(k>=3)own=false;}
 if(any(o+g<8)||any(o+g>size-8))own=own&&er<0.35; // where the world was is out of the picture

 [branch]if(own&&!low){if(goes_on(c,bd))own=false;}
 // a digit finds itself in another digit of the line: what moved leaves its place empty, a digit does not
 bool digit=held&&dev>0.1&&(er>=0.7||(low&&any(abs(bd)>20)&&now(int2((o+bd)/8))>0.5));
 if(digit&&(!low||Trust[c]>0.3)){O4[c]=float4(0,0,SHOW?5:HOLD?-5:rw,2);return;}
 if(digit)rw+=100; // looks like a digit that changed, not trusted (trust)
 float ok=er<0.7&&(sure||!own)?(own?1:-1):0;
 if(low&&!sign&&ok>0&&(young>0||Trust[c]>0.3))ok=0; // young: just after a cut a clock is not known yet, pieces of its digits were moved about
 // 12-23: a clock does not go anywhere: in a flash its digits were moved about, worse than the engine alone
 if(!low&&!wire&&turning&&ok<1){float col[49],lw[81],lb[81];int n=0;[loop]for(int i=0;i<81;i++){int2 z=clamp(q+int2(i%9,i/9)-4,0,Q);lw[i]=Mask[z]>0.5?1:0;lb[i]=LB[z].x+LB[z].y;n+=lw[i];}
  if(n>=12){float b1=9,b2=9;int2 at=0;[loop]for(int x=0;x<49;x++){float r=0;[loop]for(int i=0;i<81;i++)if(lw[i]>0){float2 z=LA[clamp(q+int2(i%9,i/9)-4+int2(x-24,0),0,Q)];r+=min(abs(z.x+z.y-lb[i]),0.25);}col[x]=r/n;if(col[x]<b1){b1=col[x];at=int2(x-24,0);}}
   [loop]for(int k=0;k<49;k++)if(abs(k-24-at.x)>2)b2=min(b2,col[k]);
   if(b1<0.07&&b2>1.4*b1){float2 d0=at*4,d1=d0;float e=9,k;[loop]for(int y=-2;y<=2;y++)[loop]for(int x=-3;x<=3;x++){float r=lone(o,d0+float2(x,y),k);if(r<e){e=r;d1=d0+float2(x,y);}}
    [branch]if(e<0.09&&length(d1-g)>max(3,0.15*length(g))){if(!goes_on(c,d1)){O4[c]=float4(d1,rw,1);return;}}}}}
 O4[c]=float4(bd,rw,ok);}
// 12-22 night (user: the map at the bottom breaks when it turns): a map that turns fast fits nothing either and was taken for digits. Beside
// a clock most of what changes is digits and the rest stands; in a map most of it moves. Learned over several originals
[numthreads(8,4,1)]void trust(uint3 id:SV_DispatchThreadID){int2 c=id.xy;if(any(id.xy>=cells))return;float o=Trust[c];O1[c]=o;if(c.y*2<=(int)cells.y)return;if(max(now(c),was(c))<0.02){O1[c]=max(o-0.01,0);return;}
 // 12-24 (user: icons of the map shimmer more than in 1.1.8): two icons over each other fitted nothing for a moment, at once that corner was
// trusted as a clock, and icons and the route stood at the nearer original in blocks. Now by "fits": of what changes, does it lie somewhere
// else in the original before (a map, 0.5-0.9) or nowhere (digits, 0.2-0.4)? The line itself, or it with what is above and below
 float e=0,f=0,E=0,F=0;[loop]for(int y=-5;y<=5;y++)[loop]for(int x=-36;x<=36;x+=2){int2 q=c/2+int2(x,y);if(any(q<0)||any(q>=int2(cells/2)))continue;float v=Fits[q];if(v<0)continue;float a=v<0.75?1:0,b=1-a;E+=a;F+=b;if(abs(y)<=2){e+=a;f+=b;}}
 // and what find says of the line, too (in a dark room a map that turned fast passed by "fits" alone)
 float d=0,b=0,D=0,G=0;[loop]for(int j=-10;j<=10;j++){bool ln=abs(j)<=5,wd=!(j&1);if(!ln&&!wd)continue;[loop]for(int i=-72;i<=72;i+=6){int2 q=c+int2(i+(j&1?3:0),j);if(any(q<0)||any(q>=int2(cells))||now(q)<0.5)continue;float4 v=Cell[q];float g=v.w>1.5||v.z>50?1:0,h=g<1&&(v.w>-1.5||v.w<-2.5)?1:0;if(ln){d+=g;b+=h;}if(wd){D+=g;G+=h;}}}
 bool one=(e>=16&&e>0.33*f)||(E>=18&&E>0.33*F),two=(d>=2&&d>0.35*b)||(D>=2&&D>0.35*G);
 if(max(e+f,E+F)>=3&&!sudden(c))O1[c]=saturate(o+(one&&two?0.2:one?-0.04:-0.12));}
// an icon at the bottom is a small thing by itself that moves as one piece: its edges lie exactly on those of the original before.
// Pieces of a map that turns do not. 1: how sure, for a cell in the middle of one; 2: what belongs to none is the engine's
bool same(float4 v,float2 d){return v.w>0.4&&v.w<1.5&&all(abs(v.xy-d)<=1.01);}
[numthreads(8,4,1)]void icon1(uint3 id:SV_DispatchThreadID){int2 c=id.xy;if(any(id.xy>=cells))return;O1[c]=0;float4 v=Cell[c];if(c.y*2<=(int)cells.y||Trust[c]>0.3||((c.x+c.y)&1)||mid(c)||v.w<0.4||v.w>1.5)return;
 Job more;more.c=c;more.g=v.xy;more.rw=0;More.Append(more);}
groupshared uint ic[6];
[numthreads(64,1,1)]void icon1b(uint3 G:SV_GroupID,uint gi:SV_GroupIndex){Job job=Jobs[G.x];int2 c=job.c;float2 d=job.g;if(gi<6)ic[gi]=0;GroupMemoryBarrierWithGroupSync();
 {[loop]for(int i=gi;i<361;i+=64){int x=i%19-9,y=i/19-9,a=max(abs(x),abs(y));if(a==5||(a>5&&((x+y)&1)))continue;int2 q=c+int2(x,y);if(any(q<0)||any(q>=int2(cells))||!same(Cell[q],d))continue;if(a<5)InterlockedAdd(ic[0],1);else InterlockedAdd(ic[1],2);}}GroupMemoryBarrierWithGroupSync();
 int n=ic[0],far=ic[1];if(n>=8){uint e=0,k=0,e2=0,k2=0;
  [loop]for(int m=gi;m<1296;m+=64){int h=m/16,z=m%16;int2 q=c+int2(h%9,h/9)-4;if(any(q<0)||any(q>=int2(cells))||!same(Cell[q],d))continue;int2 t=q*8+int2(z&3,z>>2)*2+(z>>2&1);float l=dot(B.Load(int3(t,0)).rgb,Y);if(abs(l-dot(B.Load(int3(t+int2(1,0),0)).rgb,Y))+abs(l-dot(B.Load(int3(t+int2(0,1),0)).rgb,Y))<0.12||abs(l-dot(A.Load(int3(t,0)).rgb,Y))<0.05)continue;
   e++;if(abs(l-dot(A.SampleLevel(s,(t+d+0.5)/size,0).rgb,Y))<0.08)k++;}
  // 12-23: all of what is right around has to go along, also the cells that did not agree: a frame of one icon was found on the frame of the next
  {[loop]for(int m=gi;m<400;m+=64){int h=m/16,z=m%16;int2 q=c+int2(h%5,h/5)-2;if(any(q<0)||any(q>=int2(cells))||now(q)<0.5)continue;int2 t=q*8+int2(z&3,z>>2)*2+(z>>2&1);float l=dot(B.Load(int3(t,0)).rgb,Y);if(abs(l-dot(B.Load(int3(t+int2(1,0),0)).rgb,Y))+abs(l-dot(B.Load(int3(t+int2(0,1),0)).rgb,Y))<0.12||abs(l-dot(A.Load(int3(t,0)).rgb,Y))<0.05)continue;
   e2++;if(abs(l-dot(A.SampleLevel(s,(t+d+0.5)/size,0).rgb,Y))<0.08)k2++;}}
  InterlockedAdd(ic[2],e);InterlockedAdd(ic[3],k);InterlockedAdd(ic[4],e2);InterlockedAdd(ic[5],k2);}GroupMemoryBarrierWithGroupSync();
 if(gi||n<8)return;int e_=ic[2],k_=ic[3];if((int)ic[5]<ALL*(int)ic[4])return;O1[c]=e_>=12?(float)k_/e_*(n<14||far>6?0.85:1):0;}
// 12-23 (user: the map breaks when it moves): without its icons the engine lost its hold on the whole map. An icon that goes about as the
// motion field says stays in the engine's pictures and is only drawn over; one that goes its own way (a letter on the frame) is taken out
float apart(int2 c,float2 d){int k=0;bool top=c.y*2<=(int)cells.y;[loop]for(int i=0;i<9;i++)if(length(Motion.SampleLevel(s,(c*8+3.5+(float2(i%3,i/3)-1)*24)/size,0)*size/msize-d)>(top?max(3,0.12*length(d)):max(APART,0.8*length(d))))k++;return k>=(top?4:7)?1:0;}
[numthreads(8,4,1)]void icon2(uint3 id:SV_DispatchThreadID){int2 c=id.xy;if(any(id.xy>=cells))return;float4 v=Cell[c];if(v.w>0&&v.w<1.5)v.z=apart(c,v.xy);
 // 12-24 (a race: the shadow of the bike beside the clock went along with the ground, in 1.1.8 it stood): only the digits that change are taken out
 // of the engine's pictures (-5: they said so themselves, find) and what is right beside them; "01:05." stays in, it tells what stands there
 if(HOLD&&!SHOW&&v.w>1.5&&!mid(c)){int own=0;[loop]for(int y=-4;y<=4;y++)[loop]for(int x=-3;x<=3;x++){int2 q=clamp(c+int2(x,y),0,int2(cells)-1);if(Cell[q].w>1.5&&Cell[q].z<-4)own++;}if(own<OWN){int k=0;[loop]for(int i=0;i<35;i++)if(length(Motion.SampleLevel(s,float2((i%7+0.5)/7,0.12+0.76*(i/7+0.5)/5),0)*size/msize)>FAST)k++;if(k>=18)own=OWN;} // most goes by very fast: the engine drew pieces of a "0" elsewhere
  v.z=own>=OWN?1:-1;}
 O4[c]=v;if(c.y*2<=(int)cells.y||Trust[c]>0.3||mid(c)||v.w>1.5||(v.w<-1.5&&v.w>-2.5))return;bool mover=v.w>0,eng=v.w<-2.5; // eng: 12-24: with a finer motion field half of an icon was the engine's and half pasted: a double icon
 if(!mover&&now(c)<0.02)return;
 float b=0;float2 d=0;[loop]for(int y=-4;y<=4;y++)[loop]for(int x=-4;x<=4;x++){int2 q=c+int2(x,y);if(any(q<0)||any(q>=int2(cells))||max(abs(x),abs(y))>(mover||eng?4:2))continue;float f=Seed[q];if(f<FIT||f<=b||(mover&&!same(v,Cell[q].xy)))continue;b=f;d=Cell[q].xy;}
 if(mover){if(b<=0)O4[c]=float4(v.xyz,-1);return;}
 if(b<=0)return; // a cell of the icon that had found nothing: with it, if it fits
 float r=0;[loop]for(int i=0;i<36;i++){float2 p=c*8+3.5+(float2(i%6,i/6)-2.5)*1.5;r+=min(abs(dot(px(p)-A.SampleLevel(s,(p+d+0.5)/size,0).rgb,Y)),0.25);}if(r<36*0.05)O4[c]=float4(d,apart(c,d),0.5);}
// the cells of an icon go together: a cell tries the motions of the HUD cells around it on its own pixels and goes with the one that fits
// (a plain inside fits every motion: it comes along, 0.5, but brings no others; the world beside does not fit); one with too few of them around it is no HUD (run several times over)
[numthreads(8,4,1)]void vote(uint3 id:SV_DispatchThreadID){int2 c=id.xy,Q=int2(size/4)-1;if(any(id.xy>=cells))return;O4[c]=0;
 if(mid(c)){int k=0;[loop]for(int i=0;i<9;i++)if(Cell[c+int2(i%3,i/3)-1].w>1.5)k++;O4[c]=Cell[c].w>1.5||(k>1&&max(now(c),was(c))>0.02)?float4(0,0,1,2):0;return;}
 float m=max(now(c),was(c));if(m<0.02||out_(c))return;if(Cell[c].w<-2.5){O4[c]=Cell[c];return;}
 float4 v[25];int yes=0,still=0,swap=0;[loop]for(int i=0;i<25;i++){v[i]=Cell[clamp(c+int2(i%5,i/5)-2,0,int2(cells)-1)];if(v[i].z>50)v[i].z-=100;if(v[i].w>1.5)swap++;else if(v[i].w>0.7)yes++;else if(v[i].w<-1.5&&v[i].w>-2.5)still++;}
 if(c.y*2>(int)cells.y&&Trust[c]>SUD&&sudden(c)){O4[c]=Cell[c].w>0&&Cell[c].w<1.5?float4(0,0,1,-2):Cell[c];return;} // beside a clock only
 // digits that change: together with the HUD beside them that is not the same in both; at the top (a compass) not beside what moves
 if(swap){bool low=c.y*2>(int)cells.y;float p=0;[unroll]for(int i=0;i<9;i++)p=max(p,Seed[clamp(c+(int2(i%3,i/3)-1)*2,0,int2(cells)-1)]);
  int n=0;[loop]for(int k=0;k<36;k++){float2 q=c*8+3.5+(float2(k%6,k/6)-2.5)*2;if(abs(dot(px(q)-A.SampleLevel(s,(q+0.5)/size,0).rgb,Y))>0.12)n++;}
  if(low?swap>=(v[12].w>1.5?6:v[12].w<-1.5?(n>=3?6:n>=1?8:15):3)&&p>0.6&&(n>=1||swap>=7):v[12].w>1.5&&swap>=8&&!yes){O4[c]=v[12].w>1.5?v[12]:float4(0,0,v[12].z,2);return;}
  if(v[12].w>1.5)v[12].w=0;}
 if((v[12].w<-1.5&&(yes<8||still*3>yes))||(still>2&&still*STILL>yes)){O4[c]=v[12].w<0?v[12]:float4(0,0,v[12].z,0);return;}
 if(!yes||now(c)<0.02){O4[c]=v[12];return;}
 float2 o=c*8+3.5;float w[36],raw[36],own[36];int have=0;bool alone=c.y*2<=(int)cells.y||off(c);
 [loop]for(int n=0;n<36;n++){float2 p=o+(float2(n%6,n/6)-2.5)*2;raw[n]=dot(px(p),Y);w[n]=clamp(raw[n]-LB.SampleLevel(s,(p+0.5)/size,0).y,-0.25,0.25);own[n]=alone&&Mask.SampleLevel(s,(p+0.5)/size,0)>=0.5?1:0;have+=own[n];}
 float2 best=0,last=1e5;int bn=0;float bs=1e9,rw=v[12].z;
 [loop]for(int a=0;a<25;a++){if(v[a].w<0.7||v[a].w>1.5||all(abs(v[a].xy-last)<0.5))continue;last=v[a].xy;int near=0,same=0;[loop]for(int b=0;b<25;b++)if(v[b].w>0.7&&v[b].w<1.5&&all(abs(v[b].xy-last)<=1.01)){near++;if(all(abs(v[b].xy-last)<0.5))same++;}
  if(near<(c.y*2>(int)cells.y?6:4))continue;
  float r=0,e=0;[loop]for(int n=0;n<36;n++){float2 p=(o+(float2(n%6,n/6)-2.5)*2+last+0.5)/size;float l=dot(A.SampleLevel(s,p,0).rgb,Y),z=clamp(l-LA.SampleLevel(s,p,0).y,-0.25,0.25)-w[n];r+=z*z;e+=own[n]*min(abs(l-raw[n]),0.25);}
  r=sqrt(r/36);if(have>=10)r=min(r,e/have); // over another world only the letter's own pixels tell
  if(r>0.05&&(r>0.16||r>0.7*rw)&&(near<14||r>0.2))continue;
  float q=r-0.004*min(near,15)-0.006*min(same,15);if(q<bs){bs=q;bn=r<0.05&&rw<0.05?1:2;best=last;}}
 O4[c]=bn?float4(best,rw,bn>1?1:0.5):float4(0,0,rw,-1);}
// a line of digits is one thing: "00:22." stands while ".338" changes, and what is beside changed digits at the same height is pasted
// with them from the same original (12-22, user: holes in the "22": each cell had chosen for itself). Run several times over.
[numthreads(8,4,1)]void row(uint3 id:SV_DispatchThreadID){int2 c=id.xy;if(any(id.xy>=cells))return;float4 v=Cell[c];O4[c]=v;if(v.w<-2.5)return;
 // a thin line (the frame of a map) does not tie together what stands on it: only something as tall as letters
 int tall=0;[loop]for(int t=-6;t<=6;t++){int2 z=clamp(c+int2(0,t),0,int2(cells)-1);if(max(now(z),was(z))>=0.02)tall++;}if(tall<7)return;
 if(v.w>1.5||mid(c)||off(c)||c.y*2<=(int)cells.y||(sudden(c)&&Chg[c]<=0.3))return;
 float m=0;[unroll]for(int e=0;e<9;e++)m=max(m,max(now(c+int2(e%3,e/3)-1),was(clamp(c+int2(e%3,e/3)-1,0,int2(cells)-1))));if(m<0.02)return;
 int l=0,r=0,k=0;[loop]for(int x=1;x<=16;x++){int2 a=c+int2(-x,0),b=c+int2(x,0);if(a.x>=0&&Cell[a].w>1.5)l++;if(b.x<(int)cells.x&&Cell[b].w>1.5)r++;}
 [unroll]for(int n=0;n<9;n++)if(Cell[clamp(c+int2(n%3,n/3)-1,0,int2(cells)-1)].w>1.5)k++;
 if(max(l,r)>=6||(l>=3&&r>=3)||k>=6)O4[c]=float4(0,0,SHOW?6:v.z,2);}
// what is HUD within 8 pixels: the outline of a letter lies at the edge of what was found
float wide(Texture2D<float> t,float2 u){float m=0;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++)m=max(m,t.SampleLevel(s,u+float2(i,j)*8/size,0));return m;}
float wide(Texture2D t,float2 u){float m=0;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++)m=max(m,t.SampleLevel(s,u+float2(i,j)*8/size,0).r);return m;}
// young: while it is still being learned, cell by cell, what is at the bottom is left to the engine as it is (half a clock taken out had holes)
[numthreads(8,8,1)]void hole(uint3 id:SV_DispatchThreadID){O1[id.xy]=0;if(young>0&&id.y>(uint)(size.y/8))return;float4 l=Cell[min(id.xy/2,cells-1)];float w=l.w>1.5&&l.z<0?0:l.w;float2 u=(id.xy+0.5)*4/size;O1[id.xy]=w>0&&(w>1.5||l.z>0.5)&&(w>1.5?max(wide(Mask,u),wide(Fill,u)):Mask[id.xy])>0.02?1:0;}
[numthreads(8,8,1)]void fill(uint3 id:SV_DispatchThreadID){int2 p=id.xy,Q=int2(size/4)-1;if(Seed[p]<0.5){O4[p]=float4(B.SampleLevel(s,(p*4+2.0)/size,0).rgb,0);return;}
 float4 g[16];[loop]for(int k=0;k<16;k++){g[k]=0;float2 z;sincos(k*0.392699,z.y,z.x);[loop]for(int r=1;r<44;r++){int2 q=p+int2(round(z*r));if(any(q<0)||any(q>Q))break;if(Seed[q]<0.5){q=clamp(p+int2(round(z*(r+1))),0,Q);if(Mask[q]>=0.1)break;g[k]=float4(B.SampleLevel(s,(q*4+2.0)/size,0).rgb,1.0/(r*r));break;}}}
 // 12-23 (white smears under "44 m"): the letters of a line just above the band are no background: the colour most ways agree on counts
 float3 m=0;float be=1e9;[loop]for(int e=0;e<16;e++){if(g[e].a<=0)continue;float d=0;[loop]for(int f=0;f<16;f++)d+=sqrt(g[f].a)*min(most(abs(g[f].rgb-g[e].rgb)),0.3);if(d<be){be=d;m=g[e].rgb;}}
 float3 a=0;float w=0;[loop]for(int n=0;n<16;n++){float v=g[n].a*(1.02-smoothstep(0.1,0.3,most(abs(g[n].rgb-m))));a+=g[n].rgb*v;w+=v;}
 O4[p]=float4(w>0?a/w:B.SampleLevel(s,(p*4+2.0)/size,0).rgb,1);}
[numthreads(8,8,1)]void grow(uint3 id:SV_DispatchThreadID){float u=0;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++)u=max(u,Seed[clamp(int2(id.xy)+int2(i,j),0,int2(size/4)-1)]);O1[id.xy]=u;}
struct V{float4 p:SV_Position;nointerpolation float2 d:TEXCOORD0;nointerpolation float k:TEXCOORD1;};
V vs_full(uint i:SV_VertexID){V o;float2 q=float2((i<<1)&2,i&2);o.p=float4(q*float2(2,-2)+float2(-1,1),0,1);o.d=0;o.k=0;return o;}
float4 clean(V v):SV_Target{float2 u=v.p.xy/size;float3 c=B.Load(int3(clamp(int2(v.p.xy),RIM,int2(size)-1-RIM),0)).rgb;float4 f=Fill.SampleLevel(s,u,0);return float4(lerp(c,f.rgb,saturate(f.a*2)),1);}
V vs_cell(uint i:SV_VertexID,uint n:SV_InstanceID){V o;uint2 c=uint2(n%cells.x,n/cells.x);if(c.y>=rows0)c.y+=skip;float4 v=Cell[c];if(young>0&&c.y*2>cells.y)v.w=0;o.k=v.z;o.d=v.w>1.5||grp==2?0:v.xy*(1-t);
 uint k=i<3?i:i==3?2:i==4?1:3;float2 p=(c+float2(k&1,k>>1))*8+o.d;o.p=(grp==2?v.w<0.1&&!(v.w<-0.7&&v.w>-1.5)&&v.w>-2.5&&Seed[c]>0.6&&!(young>0&&c.y*2>cells.y):v.w>0&&((grp==3&&(v.w>1.5?v.z>=0:v.z>0.5))||(grp==4&&v.w>1.5)||grp==(v.w>1.5?1:0)))?float4(p/size*float2(2,-2)+float2(-1,1),0,1):float4(2,2,2,1);return o;}
float4 spot(V v):SV_Target{float2 u=(v.p.xy*4-v.d)/size;return (all(v.d==0)?max(wide(Mask,u),wide(Fill,u)):Mask.SampleLevel(s,u,0))>0.02?1:0;}
float near(float2 p){float m=0;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++)m=max(m,Seed[int2(p)+int2(i,j)*2-org()]);return smoothstep(0.3,0.6,m);} // a crosshair's own pixels and its outline
// 2: HUD that stands: what is the same in both originals is that in between too (the engine drags its edges along with the world behind)
float same5(float2 u){int k=0;[unroll]for(int i=0;i<25;i++){float2 z=u+(float2(i%5,i/5)-2)*7/size;if(most(abs(B.SampleLevel(s,z,0).rgb-A.SampleLevel(s,z,0).rgb))<0.05)k++;}return smoothstep(17,23,k);}
// what is behind is another thing in the other original (something right before the camera): there only the letters themselves are pasted
float flash(float2 u){if(u.y<0.6)return 0;float m=0;[unroll]for(int i=0;i<9;i++){float2 z=u+(float2(i%3,i/3)-1)*28/size;m+=most(abs(Clean.SampleLevel(s,z,0).rgb-Other.SampleLevel(s,z,0).rgb));}return smoothstep(0.12,0.24,m/9);}
// 12-24 (demo video: at the bottom of the picture the ground is drawn out into stripes when the game runs forward): what leaves the picture
// between two originals is in only one of them; the model takes the border of the other. How everything goes there (brimv: the motion field,
// put right on the pixels, per 16x16 block near the border; b: how badly it fits), and then (brim) those pixels come from the original that has them
[numthreads(8,8,1)]void brimv(uint3 id:SV_DispatchThreadID){uint2 n=uint2(size/16);if(any(id.xy>=n))return;float2 o=id.xy*16+7.5;float2 m=Motion.SampleLevel(s,(o+0.5)/size,0)*size/msize;O4[id.xy]=float4(m,1,0);
}
// 12-24: the outermost two lines of a picture may be darker (GTA: a tenth and a fifth). When the camera turned the engine stretched them into a
// dark band or stripes along the edge. The engine gets them as light as the third line (clean), the made picture is darkened there again (rim)
float line_(int2 p,int2 q,int2 to){float a=0,b=0;[loop]for(int k=0;k<160;k++){int2 o=to*int2((k+0.5)/160*size);a+=dot(B.Load(int3(p+o,0)).rgb+A.Load(int3(p+o,0)).rgb,Y);b+=dot(B.Load(int3(q+o,0)).rgb+A.Load(int3(q+o,0)).rgb,Y);}float g=b>0.05?a/b:1;return g>0.985?1:max(g,0.4);}
float4 rim(V v):SV_Target{int2 p=v.p.xy,q=clamp(p,2,int2(size)-3);float g=1;if(q.x!=p.x)g*=line_(int2(p.x,0),int2(q.x,0),int2(0,1));if(q.y!=p.y)g*=line_(int2(0,p.y),int2(0,q.y),int2(1,0));return float4(g,g,g,1);}
// 12-24 (demo video: light blocks around the life bar while a dark pole goes by behind): beside a sign that stands both originals show the
// sky, but in between something passes there: then that place is the engine's
bool passes(float2 u,float3 c){[loop]for(int i=0;i<5;i++){float2 m=Brim.SampleLevel(s,u+float2(0,(i-2)*36)/size,0).xy;if(length(m)<8)continue;float3 a=A.SampleLevel(s,u+t*m/size,0).rgb,b=B.SampleLevel(s,u-(1-t)*m/size,0).rgb;if(most(abs(a-b))<0.08&&most(abs((a+b)/2-c))>0.08)return true;}return false;}
// the letters by their colour, and their outline
float letter(float2 u){float4 h=0;[loop]for(int n=0;n<25;n++){float4 k=Hue[clamp(int2(u*size/8)+int2(n%5-2,n/5-2)*3,0,int2(cells)-1)];if(k.a>h.a+(n==12?-0.2:0))h=k;}if(h.a<0.3)return 1;float m=0;[unroll]for(int r=0;r<17;r++){float2 z=0;if(r){sincos(r*0.785398,z.y,z.x);z*=r>8?6:3;}m=max(m,1-smoothstep(0.05,0.12,most(abs(B.SampleLevel(s,u+z/size,0).rgb-h.rgb))));}return m;}
float4 paste(V v):SV_Target{float2 u=(v.p.xy-v.d)/size;float3 c=B.SampleLevel(s,u,0).rgb;if(grp==2)return float4(SHOW?float3(0,1,0):c,(Mask.SampleLevel(s,u,0)<0.3&&passes(u,c)?0:1)*(1-smoothstep(0.02,0.06,most(abs(c-A.SampleLevel(s,u,0).rgb))))*smoothstep(0.02,0.1,wide(Mask,u))*lerp(1,same5(u),flash(u)));float a=smoothstep(0.03,0.1,most(abs(c-Clean.SampleLevel(s,u,0).rgb)));float f=0;if((grp==0&&v.k<0.5)||(grp==1&&v.k<0))a=1; [branch]if(grp==1){f=flash(u);a=lerp(a,1,f);}a*=(grp==4?near(v.p.xy):grp==1?smoothstep(0.01,0.03,wide(Mask,u))*(f>0?lerp(1,letter(u),f):1):smoothstep(0.1,0.6,Mask.SampleLevel(s,u,0)));
#if SHOW
 if(grp==1)return float4(v.k>5.5?float3(0,1,1):v.k>4.5?float3(0,0,1):v.k>3.5?float3(1,1,0):v.k>2.5?float3(1,0,1):float3(1,1,1),1); // tests: which rule
 return float4(1-grp,0,grp,1);
#endif
 return float4(c,a);}
)";
struct Tex { ID3D11Texture2D *t; ID3D11ShaderResourceView *s; ID3D11UnorderedAccessView *u; ID3D11RenderTargetView *r; };
template <class T> static void drop(T *&p) { if (p) p->Release(); p = nullptr; }
static void drop(Tex &x) { drop(x.u); drop(x.r); drop(x.s); drop(x.t); }
static ID3D11Device *on;
static int W, H;
static Tex clean_t[3], cell_t[3], lum_t[3], mask_t[3], hue_t[2], seed_t, sum_t, hole_t, fill_t, found_t, cam_t, spot_t, fits_t, keep_t[2], brim_t[3], stay_t[2], chg_t[2], trust_t[2], icon_t;
static int trust_turn, keep_turn, stay_turn, chg_turn, hue_turn;
static HANDLE clean_nt[3];
static uint64_t clean_id[3], clean_from[3];
static bool found[3];
static ID3D11ComputeShader *cs[23];
static ID3D11Buffer *list_b, *args_b; // the cells of a long search, and how many
static ID3D11UnorderedAccessView *list_u;
static ID3D11ShaderResourceView *list_s;
static ID3D11VertexShader *vs_full, *vs_cell;
static ID3D11PixelShader *ps_clean, *ps_paste, *ps_spot, *ps_rim;
static ID3D11BlendState *times;
static ID3D11Buffer *cb;
static ID3D11SamplerState *smp;
static ID3D11BlendState *blend;
static ID3D11RasterizerState *raster;
enum { SEED, SMALL, SUM, MASK, FIND, VOTE, HOLE, FILL, CAMERA, GROW, KEEP, STAY, ROW, TINT, LEARN, TRUST, ICON1, ICON2, BRIMV, FITS, FIND2, FITS2, ICON1B };
static bool hold_on() { static const bool r = [] { wchar_t e[4]; return !(GetEnvironmentVariableW(L"PKAPP_HOLD", e, 4) && e[0] == L'0'); }(); return r; } // tests: 0 off
static bool rim_on() { static const bool r = [] { wchar_t e[4]; return !(GetEnvironmentVariableW(L"PKAPP_RIM", e, 4) && e[0] == L'0'); }(); return r; } // tests: 0 off
// tests, PKAPP_HUDGEN_PROF=1: the card's time of each step (holds the work up)
static ID3D11Query *pq[48]; static int pn; static const char *pname[48];
static bool prof() { static const bool p = GetEnvironmentVariableW(L"PKAPP_HUDGEN_PROF", nullptr, 0) != 0; return p; }
static void stamp(ID3D11DeviceContext *c, const char *n)
{
    if (!prof() || pn > 46) return;
    if (!pq[0]) for (int i = 0; i < 48; i++) { D3D11_QUERY_DESC q = {i ? D3D11_QUERY_TIMESTAMP : D3D11_QUERY_TIMESTAMP_DISJOINT, 0}; on->CreateQuery(&q, &pq[i]); }
    if (!pn) c->Begin(pq[0]);
    pname[++pn] = n;
    c->End(pq[pn]);
}
static void stamps(ID3D11DeviceContext *c)
{
    if (!prof() || !pn) return;
    static double sum[48]; static int k;
    c->End(pq[0]);
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    while (c->GetData(pq[0], &dj, sizeof dj, 0) == S_FALSE) {}
    UINT64 t[48]{};
    for (int i = 1; i <= pn; i++) while (c->GetData(pq[i], &t[i], 8, 0) == S_FALSE) {}
    if (!dj.Disjoint) for (int i = 2; i <= pn; i++) sum[i] += 1000.0 * (t[i] - t[i - 1]) / dj.Frequency;
    if (++k == 60) { std::string o; for (int i = 2; i <= pn; i++) { char b[48]; snprintf(b, 48, " %s %.2f", pname[i], sum[i] / k); o += b; sum[i] = 0; } logf("hud layer: ms%s", o.c_str()); k = 0; }
    pn = 0;
}
static int mode() { static const int m = [] { wchar_t e[4]; return GetEnvironmentVariableW(L"PKAPP_HUDGEN", e, 4) ? e[0] - L'0' : 1; }(); return m; }
bool hudlayer_on() { return mode() > 0; }
static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *code = nullptr, *err = nullptr;
    const D3D_SHADER_MACRO m[] = {{"SHOW", mode() == 2 ? "1" : "0"}, {"RIM", rim_on() ? "2" : "0"}, {"HOLD", hold_on() ? "1" : "0"}, {nullptr, nullptr}};
    if (FAILED(D3DCompile(src, strlen(src), nullptr, m, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err)))
        logf("hud layer: shader %s: %s", entry, err ? (const char *)err->GetBufferPointer() : "?");
    drop(err);
    return code;
}
static const ShaderName shader_names[] = {{"seed", "cs_5_0"}, {"small", "cs_5_0"}, {"sum", "cs_5_0"}, {"mask", "cs_5_0"}, {"find", "cs_5_0"}, {"vote", "cs_5_0"}, {"hole", "cs_5_0"}, {"fill", "cs_5_0"}, {"camera", "cs_5_0"}, {"grow", "cs_5_0"}, {"keep", "cs_5_0"}, {"stay", "cs_5_0"}, {"row", "cs_5_0"}, {"tint", "cs_5_0"}, {"learn", "cs_5_0"}, {"trust", "cs_5_0"}, {"icon1", "cs_5_0"}, {"icon2", "cs_5_0"}, {"brimv", "cs_5_0"}, {"fits", "cs_5_0"}, {"find2", "cs_5_0"}, {"fits2", "cs_5_0"}, {"icon1b", "cs_5_0"}, {"rim", "ps_5_0"}, {"vs_full", "vs_5_0"}, {"vs_cell", "vs_5_0"}, {"clean", "ps_5_0"}, {"paste", "ps_5_0"}, {"spot", "ps_5_0"}};
static ShaderSet shaders(shader_names, compile);
void hudlayer_prepare(bool wait) { if (!hudlayer_on()) return; if (wait) shaders.wait(); else shaders.start(); }
static bool make(ID3D11Device *d, Tex &x, int w, int h, DXGI_FORMAT f, UINT bind, HANDLE *share = nullptr)
{
    D3D11_TEXTURE2D_DESC t{};
    t.Width = (UINT)w; t.Height = (UINT)h; t.MipLevels = t.ArraySize = 1; t.Format = f; t.SampleDesc.Count = 1; t.BindFlags = bind | D3D11_BIND_SHADER_RESOURCE;
    if (share) t.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    IDXGIResource1 *r = nullptr;
    bool ok = SUCCEEDED(d->CreateTexture2D(&t, nullptr, &x.t)) && SUCCEEDED(d->CreateShaderResourceView(x.t, nullptr, &x.s));
    if (ok && (bind & D3D11_BIND_UNORDERED_ACCESS)) ok = SUCCEEDED(d->CreateUnorderedAccessView(x.t, nullptr, &x.u));
    if (ok && (bind & D3D11_BIND_RENDER_TARGET)) ok = SUCCEEDED(d->CreateRenderTargetView(x.t, nullptr, &x.r));
    if (ok && share) ok = SUCCEEDED(x.t->QueryInterface(IID_PPV_ARGS(&r))) && SUCCEEDED(r->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, share));
    drop(r);
    return ok;
}
void hudlayer_free()
{
    for (int i = 0; i < 3; i++) { if (clean_nt[i]) CloseHandle(clean_nt[i]); clean_nt[i] = nullptr; drop(clean_t[i]); drop(cell_t[i]); drop(brim_t[i]); drop(lum_t[i]); drop(mask_t[i]); clean_id[i] = clean_from[i] = 0; found[i] = false; }
    for (Tex *x : {&seed_t, &sum_t, &hole_t, &fill_t, &found_t, &cam_t, &spot_t, &fits_t, &keep_t[0], &keep_t[1], &stay_t[0], &stay_t[1], &chg_t[0], &chg_t[1], &trust_t[0], &trust_t[1], &icon_t, &hue_t[0], &hue_t[1]}) drop(*x);
    for (auto &c : cs) drop(c);
    drop(list_u); drop(list_s); drop(list_b); drop(args_b);
    drop(vs_full); drop(vs_cell); drop(ps_clean); drop(ps_paste); drop(ps_spot); drop(ps_rim); drop(times); drop(cb); drop(smp); drop(blend); drop(raster);
    on = nullptr;
    W = H = 0;
}
bool hudlayer_make(ID3D11Device *d, int w, int h)
{
    if (on == d && w == W && h == H) return true;
    hudlayer_free();
    const UINT ua = D3D11_BIND_UNORDERED_ACCESS;
    const int qw = w / 4, qh = h / 4, cw = w / 8, ch = h / 8;
    bool ok = true;
    for (int i = 0; ok && i < 3; i++)
        ok = make(d, clean_t[i], w, h, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET, &clean_nt[i]) && make(d, cell_t[i], cw, ch, DXGI_FORMAT_R16G16B16A16_FLOAT, ua) && make(d, brim_t[i], w / 16, h / 16, DXGI_FORMAT_R16G16B16A16_FLOAT, ua) && make(d, lum_t[i], qw, qh, DXGI_FORMAT_R16G16_FLOAT, ua) && make(d, mask_t[i], qw, qh, DXGI_FORMAT_R8_UNORM, ua);
    ok = ok && make(d, fits_t, cw / 2, ch / 2, DXGI_FORMAT_R16_FLOAT, ua);
    for (Tex &x : hue_t) ok = ok && make(d, x, cw, ch, DXGI_FORMAT_R16G16B16A16_FLOAT, ua);
    ok = ok && make(d, trust_t[0], cw, ch, DXGI_FORMAT_R16_FLOAT, ua) && make(d, trust_t[1], cw, ch, DXGI_FORMAT_R16_FLOAT, ua) && make(d, icon_t, cw, ch, DXGI_FORMAT_R16_FLOAT, ua);
    ok = ok && make(d, chg_t[0], cw, ch, DXGI_FORMAT_R16_FLOAT, ua) && make(d, chg_t[1], cw, ch, DXGI_FORMAT_R16_FLOAT, ua) && make(d, stay_t[0], w / 16, h / 8, DXGI_FORMAT_R16_FLOAT, ua) && make(d, stay_t[1], w / 16, h / 8, DXGI_FORMAT_R16_FLOAT, ua) && make(d, seed_t, qw, qh, DXGI_FORMAT_R8_UNORM, ua) && make(d, sum_t, qw, qh, DXGI_FORMAT_R8_UNORM, ua) && make(d, hole_t, qw, qh, DXGI_FORMAT_R8_UNORM, ua) &&
         make(d, fill_t, qw, qh, DXGI_FORMAT_R16G16B16A16_FLOAT, ua) && make(d, found_t, cw, ch, DXGI_FORMAT_R16G16B16A16_FLOAT, ua) && make(d, keep_t[0], cw, ch, DXGI_FORMAT_R16_FLOAT, ua) && make(d, keep_t[1], cw, ch, DXGI_FORMAT_R16_FLOAT, ua) && make(d, cam_t, 1, 1, DXGI_FORMAT_R16G16_FLOAT, ua) && make(d, spot_t, qw, qh, DXGI_FORMAT_R8_UNORM, D3D11_BIND_RENDER_TARGET);
    static const char *names[23] = {"seed", "small", "sum", "mask", "find", "vote", "hole", "fill", "camera", "grow", "keep", "stay", "row", "tint", "learn", "trust", "icon1", "icon2", "brimv", "fits", "find2", "fits2", "icon1b"};
    for (int i = 0; ok && i < 23; i++) { ID3DBlob *b = shaders.get(names[i]); ok = b && SUCCEEDED(d->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &cs[i])); drop(b); }
    auto vs = [&](const char *n, ID3D11VertexShader **o) { ID3DBlob *b = shaders.get(n); ok = ok && b && SUCCEEDED(d->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, o)); drop(b); };
    auto ps = [&](const char *n, ID3D11PixelShader **o) { ID3DBlob *b = shaders.get(n); ok = ok && b && SUCCEEDED(d->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, o)); drop(b); };
    vs("vs_full", &vs_full); vs("vs_cell", &vs_cell); ps("clean", &ps_clean); ps("paste", &ps_paste); ps("spot", &ps_spot); ps("rim", &ps_rim);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 48; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
    D3D11_BLEND_DESC ld{};
    ld.RenderTarget[0] = {TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 7};
    D3D11_BLEND_DESC td{};
    td.RenderTarget[0] = {TRUE, D3D11_BLEND_ZERO, D3D11_BLEND_SRC_COLOR, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 7};
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    ok = ok && SUCCEEDED(d->CreateBuffer(&bd, nullptr, &cb)) && SUCCEEDED(d->CreateSamplerState(&sd, &smp)) && SUCCEEDED(d->CreateBlendState(&ld, &blend)) && SUCCEEDED(d->CreateBlendState(&td, &times)) && SUCCEEDED(d->CreateRasterizerState(&rd, &raster));
    D3D11_BUFFER_DESC jd{};
    jd.ByteWidth = 20u * (UINT)(cw * ch); jd.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE; jd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; jd.StructureByteStride = 20;
    D3D11_BUFFER_DESC ad{};
    ad.ByteWidth = 12; ad.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    const UINT one[3] = {0, 1, 1};
    const D3D11_SUBRESOURCE_DATA first = {one, 0, 0};
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
    ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud.Buffer.NumElements = (UINT)(cw * ch); ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_APPEND;
    ok = ok && SUCCEEDED(d->CreateBuffer(&jd, nullptr, &list_b)) && SUCCEEDED(d->CreateBuffer(&ad, &first, &args_b)) && SUCCEEDED(d->CreateUnorderedAccessView(list_b, &ud, &list_u)) && SUCCEEDED(d->CreateShaderResourceView(list_b, nullptr, &list_s));
    if (!ok) { logf("hud layer: failed"); hudlayer_free(); return false; }
    on = d; W = w; H = h;
    logf("hud layer: ready %dx%d", w, h);
    return true;
}
HANDLE hudlayer_handle(int slot) { return clean_nt[slot]; }
bool hudlayer_has(int slot, uint64_t id) { return on && id && clean_id[slot] == id; }
bool hudlayer_pair(uint64_t ida, int b, uint64_t idb) { return on && found[b] && clean_id[b] == idb && clean_from[b] == ida; }
void hudlayer_plain(ID3D11DeviceContext *c, int slot, uint64_t id, ID3D11Texture2D *pic)
{
    if (!on) return;
    c->CopyResource(clean_t[slot].t, pic);
    clean_id[slot] = id;
    clean_from[slot] = 0;
    found[slot] = false;
}
static int fed; // originals since the last cut
static void constants(ID3D11DeviceContext *c, float t, bool past, int mw, int mh, UINT rows0, UINT skip, UINT grp = 0)
{
    struct { float w, h; UINT cw, ch; float mw, mh, t; UINT past, rows0, skip, grp, pad; } k = {(float)W, (float)H, (UINT)(W / 8), (UINT)(H / 8), (float)std::max(1, mw), (float)std::max(1, mh), t, past, rows0, skip, grp, fed < 22 ? 1u : 0u};
    c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
}
// the cells of the two bands as instances, moved to the moment t (0: where they were in the older picture)
static UINT rows(ID3D11DeviceContext *c, float t, UINT grp)
{
    const UINT cw = (UINT)(W / 8), ch = (UINT)(H / 8), top = std::min(ch, (UINT)(H * 0.17f / 8) + 1), from = std::max(top, (UINT)(H * 0.72f / 8));
    constants(c, t, true, 1, 1, top, from - top, grp);
    return cw * (top + ch - from);
}
static UINT middle(ID3D11DeviceContext *c, UINT grp) // the rows of the middle
{
    const UINT ch = (UINT)(H / 8), from = (UINT)(ch * 0.43f);
    constants(c, 0, true, 1, 1, 0, from, grp);
    return (UINT)(W / 8) * ((UINT)(ch * 0.57f) + 1 - from);
}
void hudlayer_feed(ID3D11DeviceContext *c, int slot, uint64_t id, ID3D11Texture2D *pic, ID3D11ShaderResourceView *newest, int older_slot, uint64_t older_id, ID3D11ShaderResourceView *older, ID3D11ShaderResourceView *motion, int mw, int mh)
{
    if (!on) return;
    const bool past = older && motion && older_slot >= 0 && clean_id[older_slot] == older_id;
    if (past) { clean_id[slot] = id; clean_from[slot] = 0; found[slot] = false; } // drawn whole below
    else hudlayer_plain(c, slot, id, pic);
    fed = past ? std::min(fed + 1, 1000) : 0;
    constants(c, 0, past, mw, mh, 0, 0);
    ID3D11ShaderResourceView *none[10] = {};
    ID3D11UnorderedAccessView *nou[3] = {};
    const UINT qx = (UINT)(W / 4 + 7) / 8, qy = (UINT)(H / 4 + 7) / 8, cx = (UINT)(W / 8), cy = (UINT)(H / 8);
    c->CSSetConstantBuffers(0, 1, &cb);
    c->CSSetSamplers(0, 1, &smp);
    static const char *step[23] = {"seed", "small", "sum", "mask", "find", "vote", "hole", "fill", "camera", "grow", "keep", "stay", "row", "tint", "learn", "trust", "icon1", "icon2", "brimv", "fits", "find2", "fits2", "icon1b"};
    auto run = [&](int k, UINT x, UINT y, int u, ID3D11UnorderedAccessView *o, ID3D11ShaderResourceView *seed, ID3D11ShaderResourceView *mask, ID3D11ShaderResourceView *cell) {
        ID3D11ShaderResourceView *in[8] = {newest, older, motion, seed, mask, k == SMALL ? nullptr : lum_t[slot].s, k == SMALL || !past ? nullptr : lum_t[older_slot].s, cell};
        ID3D11UnorderedAccessView *out[3] = {};
        out[u] = o;
        c->CSSetUnorderedAccessViews(0, 3, out, nullptr);
        c->CSSetShaderResources(0, 8, in);
        if (past && k != FILL) c->CSSetShaderResources(8, 1, &mask_t[older_slot].s);
        c->CSSetShader(cs[k], nullptr, 0);
        const UINT none_yet = 0;
        if (k == FIND || k == FITS || k == ICON1) c->CSSetUnorderedAccessViews(3, 1, &list_u, &none_yet);
        if (x) c->Dispatch(x, y, 1);
        else { c->CopyStructureCount(args_b, 0, list_u); c->CSSetShaderResources(17, 1, &list_s); c->DispatchIndirect(args_b, 0); c->CSSetShaderResources(17, 1, none); } // the cells listed just before
        if (k == FIND || k == FITS || k == ICON1) c->CSSetUnorderedAccessViews(3, 1, nou, nullptr);
        c->CSSetShaderResources(0, 10, none);
        c->CSSetUnorderedAccessViews(0, 3, nou, nullptr);
        if (past) stamp(c, step[k]);
    };
    if (past) stamp(c, "");
    run(SMALL, qx, qy, 1, lum_t[slot].u, nullptr, nullptr, nullptr);
    if (!past) { const FLOAT nil[4] = {}; c->ClearUnorderedAccessViewFloat(mask_t[slot].u, nil); return; }
    run(BRIMV, (UINT)(W / 16 + 7) / 8, (UINT)(H / 16 + 7) / 8, 2, brim_t[slot].u, nullptr, nullptr, nullptr);
    run(CAMERA, 1, 1, 1, cam_t.u, nullptr, nullptr, nullptr);
    c->CSSetShaderResources(10, 1, &cam_t.s);
    run(STAY, (UINT)(W / 16 + 7) / 8, (UINT)(H / 8 + 7) / 8, 0, stay_t[stay_turn ^ 1].u, stay_t[stay_turn].s, nullptr, nullptr);
    c->CSSetShaderResources(10, 1, none);
    stay_turn ^= 1;
    run(SEED, qx, qy, 0, seed_t.u, stay_t[stay_turn].s, nullptr, nullptr);
    run(SUM, qx, qy, 0, sum_t.u, seed_t.s, nullptr, nullptr);
    run(MASK, qx, qy, 0, mask_t[slot].u, sum_t.s, nullptr, nullptr);
    run(KEEP, (cx + 7) / 8, (cy + 3) / 4, 0, keep_t[keep_turn ^ 1].u, keep_t[keep_turn].s, mask_t[slot].s, nullptr);
    keep_turn ^= 1;
    ID3D11ShaderResourceView *const kept = keep_t[keep_turn].s;
    c->CSSetShaderResources(13, 1, &chg_t[chg_turn].s);
    c->CSSetShaderResources(10, 1, &cam_t.s);
    c->CSSetShaderResources(14, 1, &trust_t[trust_turn].s);
    run(FITS, (cx / 2 + 7) / 8, (cy / 2 + 3) / 4, 0, fits_t.u, nullptr, mask_t[slot].s, nullptr);
    run(FITS2, 0, 0, 0, fits_t.u, nullptr, mask_t[slot].s, nullptr);
    c->CSSetShaderResources(16, 1, &fits_t.s);
    run(FIND, (cx + 7) / 8, (cy + 3) / 4, 2, found_t.u, kept, mask_t[slot].s, nullptr);
    run(FIND2, 0, 0, 2, found_t.u, kept, mask_t[slot].s, nullptr);
    run(TRUST, (cx + 7) / 8, (cy + 3) / 4, 0, trust_t[trust_turn ^ 1].u, nullptr, mask_t[slot].s, found_t.s);
    c->CSSetShaderResources(16, 1, none);
    c->CSSetShaderResources(14, 1, none);
    trust_turn ^= 1;
    c->CSSetShaderResources(10, 1, none);
    c->CSSetShaderResources(14, 1, &trust_t[trust_turn].s);
    run(VOTE, (cx + 7) / 8, (cy + 3) / 4, 2, cell_t[slot].u, kept, mask_t[slot].s, found_t.s);
    for (int i = 0; i < 3; i++)
    {
        run(VOTE, (cx + 7) / 8, (cy + 3) / 4, 2, found_t.u, kept, mask_t[slot].s, cell_t[slot].s);
        run(VOTE, (cx + 7) / 8, (cy + 3) / 4, 2, cell_t[slot].u, kept, mask_t[slot].s, found_t.s);
    }
    for (int i = 0; i < 3; i++)
    {
        run(ROW, (cx + 7) / 8, (cy + 3) / 4, 2, found_t.u, kept, mask_t[slot].s, cell_t[slot].s);
        run(ROW, (cx + 7) / 8, (cy + 3) / 4, 2, cell_t[slot].u, kept, mask_t[slot].s, found_t.s);
    }
    run(ICON1, (cx + 7) / 8, (cy + 3) / 4, 0, icon_t.u, nullptr, mask_t[slot].s, cell_t[slot].s);
    run(ICON1B, 0, 0, 0, icon_t.u, nullptr, mask_t[slot].s, cell_t[slot].s);
    run(ICON2, (cx + 7) / 8, (cy + 3) / 4, 2, found_t.u, icon_t.s, mask_t[slot].s, cell_t[slot].s);
    c->CSSetShaderResources(14, 1, none);
    c->CopyResource(cell_t[slot].t, found_t.t);
    c->CSSetShaderResources(11, 1, &hue_t[hue_turn].s);
    run(TINT, (cx + 7) / 8, (cy + 3) / 4, 2, hue_t[hue_turn ^ 1].u, nullptr, nullptr, nullptr);
    c->CSSetShaderResources(11, 1, none);
    hue_turn ^= 1;
    run(LEARN, (cx + 7) / 8, (cy + 3) / 4, 0, chg_t[chg_turn ^ 1].u, nullptr, nullptr, cell_t[slot].s);
    c->CSSetShaderResources(13, 1, none);
    chg_turn ^= 1;
    D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1}, quarter = {0, 0, (float)(W / 4), (float)(H / 4), 0, 1};
    ID3D11RenderTargetView *nort = nullptr;
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetConstantBuffers(0, 1, &cb);
    c->PSSetConstantBuffers(0, 1, &cb);
    c->PSSetSamplers(0, 1, &smp);
    c->RSSetState(raster);
    // both pictures lose the same things: one that only the newer lost would fade between them
    auto without = [&](ID3D11ShaderResourceView *from, ID3D11ShaderResourceView *hole, ID3D11ShaderResourceView *mask, Tex &to) {
        ID3D11ShaderResourceView *was = newest;
        newest = from;
        run(FILL, qx, qy, 2, fill_t.u, hole, mask, nullptr);
        newest = was;
        c->VSSetShader(vs_full, nullptr, 0);
        c->PSSetShader(ps_clean, nullptr, 0);
        c->RSSetViewports(1, &vp);
        c->OMSetRenderTargets(1, &to.r, nullptr);
        c->PSSetShaderResources(0, 1, &from);
        c->PSSetShaderResources(8, 1, &fill_t.s);
        c->Draw(3, 0);
        c->OMSetRenderTargets(1, &nort, nullptr);
        c->PSSetShaderResources(0, 10, none);
    };
    run(HOLE, qx, qy, 0, hole_t.u, nullptr, mask_t[slot].s, cell_t[slot].s);
    without(newest, hole_t.s, mask_t[slot].s, clean_t[slot]);
    const FLOAT zero[4] = {};
    c->ClearRenderTargetView(spot_t.r, zero);
    UINT n = rows(c, 0, 3);
    c->VSSetShader(vs_cell, nullptr, 0);
    c->PSSetShader(ps_spot, nullptr, 0);
    c->RSSetViewports(1, &quarter);
    c->OMSetRenderTargets(1, &spot_t.r, nullptr);
    c->PSSetShaderResources(4, 1, &mask_t[slot].s);
    c->PSSetShaderResources(8, 1, &mask_t[older_slot].s);
    c->VSSetShaderResources(7, 1, &cell_t[slot].s);
    c->DrawInstanced(6, n, 0, 0);
    n = middle(c, 1);
    c->DrawInstanced(6, n, 0, 0);
    c->VSSetShaderResources(7, 1, none);
    c->OMSetRenderTargets(1, &nort, nullptr);
    c->PSSetShaderResources(0, 10, none);
    run(GROW, qx, qy, 0, hole_t.u, spot_t.s, nullptr, nullptr);
    without(older, hole_t.s, mask_t[older_slot].s, clean_t[older_slot]);
    c->RSSetState(nullptr);
    stamp(c, "clean");
    stamps(c);
    clean_from[slot] = older_id;
    found[slot] = true;
}
ID3D11ShaderResourceView *hudlayer_mask(int slot) { return on ? mask_t[slot].s : nullptr; }
bool hudlayer_paste(ID3D11DeviceContext *c, ID3D11RenderTargetView *made, int a, uint64_t ida, int b, uint64_t idb, ID3D11ShaderResourceView *pica, ID3D11ShaderResourceView *picb, float t, bool again)
{
    if (!on || !found[b] || clean_id[b] != idb || clean_from[b] != ida) return false;
    ID3D11ShaderResourceView *none[10] = {};
    D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetConstantBuffers(0, 1, &cb);
    c->PSSetConstantBuffers(0, 1, &cb);
    c->PSSetSamplers(0, 1, &smp);
    c->RSSetState(raster);
    c->RSSetViewports(1, &vp);
    c->OMSetRenderTargets(1, &made, nullptr);
    c->OMSetBlendState(blend, nullptr, 0xffffffff);
    c->PSSetShaderResources(15, 1, &brim_t[b].s);
    if (rim_on() && !again)
    {
        constants(c, t, true, 1, 1, 0, 0);
        ID3D11ShaderResourceView *two[2] = {picb, pica};
        c->OMSetBlendState(times, nullptr, 0xffffffff);
        c->VSSetShader(vs_full, nullptr, 0);
        c->PSSetShader(ps_rim, nullptr, 0);
        c->PSSetShaderResources(0, 2, two);
        const float w = (float)W, h = (float)H;
        const D3D11_VIEWPORT side[4] = {{0, 0, w, 2, 0, 1}, {0, h - 2, w, 2, 0, 1}, {0, 2, 2, h - 4, 0, 1}, {w - 2, 2, 2, h - 4, 0, 1}};
        for (const auto &e : side) { c->RSSetViewports(1, &e); c->Draw(3, 0); }
        c->RSSetViewports(1, &vp);
        c->OMSetBlendState(blend, nullptr, 0xffffffff);
    }
    c->VSSetShader(vs_cell, nullptr, 0);
    c->PSSetShader(ps_paste, nullptr, 0);
    c->VSSetShaderResources(7, 1, &cell_t[b].s);
    c->VSSetShaderResources(3, 1, &keep_t[keep_turn].s);
    c->PSSetShaderResources(1, 1, &pica);
    for (UINT g = 0; g < (again ? 2u : 3u); g++) // what moves, from the newer original; what changes in place, from the nearer one; what stands
    {
        const bool old = g == 1 && t < 0.5f;
        const UINT n = rows(c, t, g);
        c->PSSetShaderResources(0, 1, old ? &pica : &picb);
        c->PSSetShaderResources(9, 1, &clean_t[old ? a : b].s);
        c->PSSetShaderResources(4, 1, &mask_t[old ? a : b].s);
        c->PSSetShaderResources(11, 1, &hue_t[hue_turn].s);
        c->PSSetShaderResources(12, 1, &clean_t[old ? b : a].s);
        c->DrawInstanced(6, n, 0, 0);
        if (g == 1) { const UINT m = middle(c, 4); c->PSSetShaderResources(3, 1, &stay_t[stay_turn].s); c->DrawInstanced(6, m, 0, 0); }
    }
    c->VSSetShaderResources(0, 10, none);
    c->PSSetShaderResources(0, 10, none);
    c->PSSetShaderResources(11, 5, none);
    c->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    ID3D11RenderTargetView *nort = nullptr;
    c->OMSetRenderTargets(1, &nort, nullptr);
    c->RSSetState(nullptr);
    return true;
}
