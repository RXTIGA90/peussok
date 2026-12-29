// SPDX-License-Identifier: GPL-3.0-only
// The shaders of beauty.cpp. The steps of the network that finds the points of a face (cs), then the filter itself (ps).
// A face is worked on in a tile of 640 x 640, turned and sized after its points, so all lengths below are fixed numbers.
#pragma once
static const char beauty_net_src[] = R"(
cbuffer L:register(b0){uint at,i4,o4,wd,sk,pool,pa,pb;}
Buffer<float4> W:register(t0);StructuredBuffer<float4> A:register(t1);StructuredBuffer<float4> X:register(t2);RWStructuredBuffer<float4> O:register(u0);
groupshared float4 part[128];
float4 mul4(uint w,float4 v){return float4(dot(W[w],v),dot(W[w+1],v),dot(W[w+2],v),dot(W[w+3],v));}
float4 pre(float4 v,uint a){return v>=0?v:v*W[a];}
// 3 x 3, every second pixel, of the picture
[numthreads(8,8,1)]void first(uint3 d:SV_DispatchThreadID){if(any(d.xy>=wd))return;float3 n[9];[unroll]for(uint k=0;k<9;k++){uint2 p=d.xy*2+uint2(k%3,k/3);n[k]=all(p<256)?A[p.y*256+p.x].rgb:0;}
 [unroll]for(uint o=0;o<4;o++){float4 v=W[at+144+o];[unroll]for(uint k=0;k<9;k++){v.x+=dot(W[at+(o*4+0)*9+k].rgb,n[k]);v.y+=dot(W[at+(o*4+1)*9+k].rgb,n[k]);v.z+=dot(W[at+(o*4+2)*9+k].rgb,n[k]);v.w+=dot(W[at+(o*4+3)*9+k].rgb,n[k]);}O[(d.y*wd+d.x)*4+o]=pre(v,at+148+o);}}
[numthreads(8,8,1)]void point1(uint3 d:SV_DispatchThreadID){if(any(d.xy>=wd))return;uint b=(d.y*wd+d.x);float4 n[32];uint i,o;[loop]for(i=0;i<i4;i++)n[i]=X[b*i4+i];uint e=at+i4*o4*4;
 [loop]for(o=0;o<o4;o++){float4 v=W[e+o];[loop]for(i=0;i<i4;i++)v+=mul4(at+(o*i4+i)*4,n[i]);O[b*o4+o]=pre(v,e+o4+o);}}
[numthreads(8,8,1)]void down(uint3 d:SV_DispatchThreadID){if(any(d.xy>=wd))return;uint m=i4*o4*4,e=at+m*4,o;
 [loop]for(o=0;o<o4;o++){float4 v=W[e+o];[loop]for(uint q=0;q<4;q++){uint b=((d.y*2+q/2)*wd*2+d.x*2+q%2)*i4;[loop]for(uint i=0;i<i4;i++)v+=mul4(at+m*q+(o*i4+i)*4,X[b+i]);}O[(d.y*wd+d.x)*o4+o]=pre(v,e+o4+o);}}
// 3 x 3 each channel alone, all channels together, the short cut added
[numthreads(8,8,1)]void rest(uint3 d:SV_DispatchThreadID){if(any(d.xy>=wd))return;float4 n[16];uint i,o,b=d.y*wd+d.x,e=at+i4*9;
 [loop]for(i=0;i<i4;i++){float4 v=W[e+i];[unroll]for(int k=0;k<9;k++){int2 p=int2(d.xy)+int2(k%3-1,k/3-1);if(all(p>=0)&&all(p<int(wd)))v+=W[at+i*9+k]*A[(p.y*wd+p.x)*i4+i];}n[i]=v;}
 e+=i4;uint g=e+i4*o4*4;
 [loop]for(o=0;o<o4;o++){float4 v=W[g+o];[loop]for(i=0;i<i4;i++)v+=mul4(e+(o*i4+i)*4,n[i]);
  if(o<sk){if(pool){uint c=((d.y*2)*wd*2+d.x*2)*sk+o,r=wd*2*sk;v+=max(max(X[c],X[c+sk]),max(X[c+r],X[c+r+sk]));}else v+=X[b*sk+o];}O[b*o4+o]=pre(v,g+o4+o);}}
// The same three for the small, deep steps: one group a pixel, one thread for every four channels (one thread for all was ten times slower)
[numthreads(32,1,1)]void point1_deep(uint3 g:SV_GroupID,uint t:SV_GroupIndex){if(t>=o4)return;uint b=(g.y*wd+g.x)*i4,e=at+i4*o4*4;float4 v=W[e+t];[loop]for(uint i=0;i<i4;i+=4){[unroll]for(uint q=0;q<4;q++)v+=mul4(at+(t*i4+i+q)*4,X[b+i+q]);}O[(g.y*wd+g.x)*o4+t]=pre(v,e+o4+t);}
[numthreads(32,4,1)]void down_deep(uint3 g:SV_GroupID,uint3 d:SV_GroupThreadID){uint m=i4*o4*4,q=d.y,b=((g.y*2+q/2)*wd*2+g.x*2+q%2)*i4;float4 v=0;if(d.x<o4){[loop]for(uint i=0;i<i4;i+=4){[unroll]for(uint j=0;j<4;j++)v+=mul4(at+m*q+(d.x*i4+i+j)*4,X[b+i+j]);}}part[q*32+d.x]=v;
 GroupMemoryBarrierWithGroupSync();if(q==0&&d.x<o4){uint e=at+m*4;O[(g.y*wd+g.x)*o4+d.x]=pre(W[e+d.x]+v+part[32+d.x]+part[64+d.x]+part[96+d.x],e+o4+d.x);}}
[numthreads(32,1,1)]void rest_deep(uint3 g:SV_GroupID,uint t:SV_GroupIndex){uint b=g.y*wd+g.x,e=at+i4*9;
 if(t<i4){float4 v=W[e+t];[unroll]for(int k=0;k<9;k++){int2 p=int2(g.xy)+int2(k%3-1,k/3-1);if(all(p>=0)&&all(p<int(wd)))v+=W[at+t*9+k]*A[(p.y*wd+p.x)*i4+t];}part[t]=v;}
 GroupMemoryBarrierWithGroupSync();if(t<o4){e+=i4;uint f=e+i4*o4*4;float4 v=W[f+t];[loop]for(uint i=0;i<i4;i+=4){[unroll]for(uint q=0;q<4;q++)v+=mul4(e+(t*i4+i+q)*4,part[i+q]);}
  if(t<sk){if(pool){uint c=((g.y*2)*wd*2+g.x*2)*sk+t,r=wd*2*sk;v+=max(max(X[c],X[c+sk]),max(X[c+r],X[c+r+sk]));}else v+=X[b*sk+t];}O[b*o4+t]=pre(v,f+o4+t);}}
[numthreads(16,1,1)]void last(uint3 d:SV_DispatchThreadID){if(d.x>=o4)return;uint m=i4*o4*4;float4 v=W[at+m*4+d.x];[loop]for(uint q=0;q<4;q++)[loop]for(uint i=0;i<i4;i++)v+=mul4(at+m*q+(d.x*i4+i)*4,X[q*i4+i]);O[d.x]=v;}
)";
// The network that finds faces (a small one, of 128 x 128): run on the whole picture and three squares of it at once (d.z). pool: every second pixel.
static const char beauty_det_src[] = R"(
cbuffer L:register(b0){uint at,i4,o4,wd,sk,pool,pa,pb;}
Buffer<float4> W:register(t0);StructuredBuffer<float4> A:register(t1);StructuredBuffer<float4> X:register(t2);RWStructuredBuffer<float4> O:register(u0);
float4 mul4(uint w,float4 v){return float4(dot(W[w],v),dot(W[w+1],v),dot(W[w+2],v),dot(W[w+3],v));}
[numthreads(8,8,1)]void det_first(uint3 d:SV_DispatchThreadID){float3 n[25];uint k,o;[unroll]for(k=0;k<25;k++){int2 p=int2(d.xy)*2+int2(k%5,k/5)-1;n[k]=all(p>=0)&&all(p<128)?A[(d.z*128+p.y)*128+p.x].rgb*2-1:0;}
 [loop]for(o=0;o<6;o++){float4 v=W[at+600+o];[loop]for(k=0;k<25;k++){uint q=at+k+o*100;v+=float4(dot(W[q].rgb,n[k]),dot(W[q+25].rgb,n[k]),dot(W[q+50].rgb,n[k]),dot(W[q+75].rgb,n[k]));}O[((d.z*64+d.y)*64+d.x)*6+o]=max(v,0);}}
[numthreads(8,8,1)]void det_rest(uint3 d:SV_DispatchThreadID){if(any(d.xy>=wd))return;float4 n[24];uint i,o,b=(d.z*wd+d.y)*wd+d.x,e=at+i4*9,f=pool?wd*2:wd;int2 c=pool?int2(d.xy)*2:int2(d.xy)-1;
 [loop]for(i=0;i<i4;i++){float4 v=W[e+i];[loop]for(int k=0;k<9;k++){int2 p=c+int2(k%3,k/3);if(all(p>=0)&&all(p<int(f)))v+=W[at+i*9+k]*A[((d.z*f+p.y)*f+p.x)*i4+i];}n[i]=v;}
 e+=i4;uint g=e+i4*o4*4;[loop]for(o=0;o<o4;o++){float4 v=W[g+o];[loop]for(i=0;i<i4;i++)v+=mul4(e+(o*i4+i)*4,n[i]);
  if(o<sk){if(pool){uint q=((d.z*f+d.y*2)*f+d.x*2)*sk+o,r=f*sk;v+=max(max(A[q],A[q+sk]),max(A[q+r],A[q+r+sk]));}else v+=A[b*sk+o];}O[b*o4+o]=max(v,0);}}
// The same for the small, deep steps: one group a pixel, one thread for every four channels
groupshared float4 mid[32];
[numthreads(32,1,1)]void det_rest_deep(uint3 g:SV_GroupID,uint t:SV_GroupIndex){uint b=(g.z*wd+g.y)*wd+g.x,e=at+i4*9,f=pool?wd*2:wd;int2 c=pool?int2(g.xy)*2:int2(g.xy)-1;
 if(t<i4){float4 v=W[e+t];[unroll]for(int k=0;k<9;k++){int2 p=c+int2(k%3,k/3);if(all(p>=0)&&all(p<int(f)))v+=W[at+t*9+k]*A[((g.z*f+p.y)*f+p.x)*i4+t];}mid[t]=v;}
 GroupMemoryBarrierWithGroupSync();if(t<o4){e+=i4;float4 v=W[e+i4*o4*4+t];[loop]for(uint i=0;i<i4;i++)v+=mul4(e+(t*i4+i)*4,mid[i]);
  if(t<sk){if(pool){uint q=((g.z*f+g.y*2)*f+g.x*2)*sk+t,r=f*sk;v+=max(max(A[q],A[q+sk]),max(A[q+r],A[q+r+sk]));}else v+=A[b*sk+t];}O[b*o4+t]=max(v,0);}}
[numthreads(8,8,1)]void det_head(uint3 d:SV_DispatchThreadID){if(any(d.xy>=wd))return;uint b=(d.z*wd+d.y)*wd+d.x,e=at+i4*o4*4;[loop]for(uint o=0;o<o4;o++){float4 v=W[e+o];[loop]for(uint i=0;i<i4;i++)v+=mul4(at+(o*i4+i)*4,A[b*i4+i]);O[(wd==8?9216:0)+b*o4+o]=v;}}
)";
// What is known of one face, on the graphics card alone (S):
// 0 the piece the network looks at next (middle, size, angle; pixels of the picture), 1 score, how far faded in, turned sideways, chin room
// (6 how far the points are to be trusted, how unlike the picture before, where the middle was then; 7 the colour of the skin as long as they were; 1000.. 32 x 32 of the face in the picture before)
// 2 the tile, 3 pictures since the start, tries, pictures since it was lost, 4 the way it went, 5 where it was last held (z: as wide as the finder's box), 8.. how far the face reaches in 32 directions (y: the forehead too), 40.. points in the picture, 520.. in the tile
static const char beauty_pts_src[] = R"(
cbuffer C:register(b0){float4 box;float4 size;} // box: middle and width by the face finder, w: 1 start here, 2 only when lost; size: picture, seconds between pictures
Texture2D pic:register(t0);StructuredBuffer<float4> A:register(t1);Texture2D skin:register(t2);SamplerState s:register(s0);RWStructuredBuffer<float4> S:register(u0);RWStructuredBuffer<float4> O:register(u1);
// Lost or new: from where it was last (moved on) and the finder's box in turn, a little elsewhere each time until it holds (a face from the side or bent
// down needs to be met well). size.w: the same picture once more, only for a face not yet found in it
static const float4 TRY[9]={float4(0,0,1.75,0),float4(0,0.15,1.2,0),float4(0,0.05,1,0),float4(-0.12,0,1.4,-0.35),float4(0.15,0.15,1.4,0),float4(0.12,0.1,1,0.3),float4(-0.15,0.15,1,-0.3),float4(0,0,1.4,0.25),float4(-0.15,0.15,1.75,-0.25)};
// ---- the finder: the picture and three squares of it for its network; the three best of what it says (O: middle, width, how sure; how it is turned) ----
float3 part(uint z){float2 q=size.xy;float m=max(q.x,q.y),l=min(q.x,q.y);if(z==0)return float3((q-m)/2,m);float2 f=(q-l)*(z-1)/2;return float3(f,l);} // corner, width
[numthreads(8,8,1)]void det_crop(uint3 d:SV_DispatchThreadID){float3 r=part(d.z),a=0;[loop]for(uint k=0;k<16;k++){float2 q=(r.xy+(float2(d.xy)+(float2(k%4,k/4)+0.5)/4)*r.z/128)/size.xy;if(all(q>0)&&all(q<1))a+=pic.SampleLevel(s,q,0).rgb;}O[(d.z*128+d.y)*128+d.x]=float4(saturate(a/16),0);}
groupshared float4 top[128];groupshared float2 turn[128];
float ch(uint b,uint c){return A[b+c/4][c%4];}
[numthreads(128,1,1)]void det_pick(uint t:SV_GroupIndex){float4 m=float4(0,0,0,-9);float2 an=0;[loop]for(uint i=t;i<3584;i+=128){uint z=i/896,j=i%896,b,a,n,w,c;if(j<512){w=16;n=2;c=j/2;a=j%2;b=((z*w+c/w)*w+c%w)*9;}else{j-=512;w=8;n=6;c=j/6;a=j%6;b=9216+((z*w+c/w)*w+c%w)*26;}
  float v=ch(b,a);if(v>m.w&&v>-0.85){uint e=n+a*16;float3 r=part(z);float2 o=(float2(c%w,c/w)+0.5)/w;m=float4(r.xy+(o+float2(ch(b,e),ch(b,e+1))/128)*r.z,ch(b,e+2)/128*r.z,v);float2 y=float2(ch(b,e+6)-ch(b,e+4),ch(b,e+7)-ch(b,e+5));an=float2(length(y)>0.15*ch(b,e+2)?atan2(y.y,y.x):0,ch(b,e+8)-(ch(b,e+12)+ch(b,e+14))/2);}}top[t]=m;turn[t]=an;
 GroupMemoryBarrierWithGroupSync();if(t)return;float4 had[3]={(float4)0,(float4)0,(float4)0};[loop]for(uint q=0;q<3;q++){float4 x=float4(0,0,0,-9);float2 y=0;[loop]for(uint i=0;i<128;i++){float4 c=top[i];if(c.w<=x.w)continue;bool no=false;[unroll]for(uint p=0;p<2;p++)if(p<q&&length(c.xy-had[p].xy)<0.5*max(c.z,had[p].z))no=true;if(!no){x=c;y=turn[i];}}had[q]=x;O[q*2]=x;O[q*2+1]=float4(y,0,0);}}
// Where to look for a face not held: what the finder says (new: the box.w-3rd best; else the one near where it was), S[999], then TRY
static const float4 NEAR[6]={float4(1.2,0,0.06,0),float4(1.2,0,0.06,-0.3),float4(1,0.22,-0.12,-0.3),float4(1,0,0.06,-0.3),float4(1,-0.22,0.06,0),float4(1.2,0.22,0.06,0)};
float4 piece(uint i,uint k){float4 q=A[i*2],e=A[i*2+1],t=NEAR[k%6];float f=e.y<0?-1:1,a=abs(e.x)<1.2?e.x:0;return float4(q.xy+float2(t.y*f,t.z)*q.z,t.x*q.z,a+t.w*f);}
int near(float2 m,float z,float least){int b=-1;float d=0.6*z;[loop]for(uint i=0;i<3;i++){float4 q=A[i*2];if(q.w>least&&q.z*0.75>0.55*z&&q.z*0.75<1.7*z&&length(q.xy-m)<d){d=length(q.xy-m);b=i;}}return b;}
bool there(uint k,out float4 to){to=0;float4 t=S[2];bool own=t.z>0&&S[6].y<0.75;int i;if(!own&&box.w>2.5){i=uint(box.w)%3;if(A[i*2].w<-0.85)i=-1;}else i=own?near(t.xy+S[4].xy,t.z/1.7,-0.85):box.z>0?near(box.xy,box.z,-0.85):-1;
 if(i<0&&!own&&box.w<2.5&&box.w>1.5&&A[0].w>0)i=0;if(i<0)return false;to=piece(i,k);return true;}
[numthreads(1,1,1)]void begin(){float4 r=S[0],n=S[3];if(size.w>0&&n.x>0)return;if(box.w<1.5||box.w>5.5){if(size.w<=0){S[1]=S[2]=S[5]=S[6]=S[7]=S[518]=S[999]=0;n.y=0;}n.x=0;}bool go=n.x<1||box.z>0&&(abs(r.x-box.x)>0.9*box.z||abs(r.y-box.y)>0.9*box.z||r.z>3.2*box.z||r.z<0.6*box.z);
 if(n.x>2)go=box.z>0&&(abs(r.x-box.x)>1.6*box.z||abs(r.y-box.y)>1.3*box.z); // held: the finder is behind when all moves fast
 if(go){uint q=uint(n.y);float4 t=TRY[(q/2)%9],l=S[5];bool own=l.z>0&&S[6].y<0.75;own=own&&(q&1)==0;float4 to;
  // turned away from its points: what the finder finds there keeps the place, so that the skin stays as it was
  if(size.w<=0&&S[2].z>0&&S[7].a>0&&n.z<150){float4 t2=S[2];int i=near(t2.xy+(S[6].y<0.75?S[4].xy:0),t2.z/1.7,0.55);if(i>=0){float4 a=A[i*2];bool off=!(S[6].y<0.75);float k0=clamp(A[i*2+1].y/a.z*3,-1,1);float2 m=lerp(t2.xy,a.xy+float2(k0*0.27,0.05)*a.z,off?1:0.35);S[5].xy+=m-t2.xy;S[2]=float4(m,lerp(t2.z,clamp(a.z*1.2,t2.z*0.8,t2.z*1.25),off?0.5:0.1),t2.w);if(off){S[6].y=0.7;S[4]=0;}}}
  if((size.w!=1||S[999].z<=0)&&there(q,to)){S[0]=to;S[3]=float4(0,n.y+1,n.z,0);return;}if(S[999].z>0&&S[6].y<0.75){S[0]=S[999]+(size.w>0?0:float4(S[4].xy,0,0));S[3]=float4(0,n.y,n.z,0);return;}if(box.z<=0){S[0]=0;S[3]=float4(0,n.y+1,n.z,0);return;}float w=own?l.z:box.z;float2 m=own?l.xy:box.xy;S[0]=float4(m+t.xy*w,t.z*w,t.w+(own?l.w:0));S[3]=float4(0,n.y+1,n.z,0);}}
[numthreads(8,8,1)]void crop(uint3 d:SV_DispatchThreadID){float4 r=S[0];float2 cs;sincos(r.w,cs.y,cs.x);cs*=r.z/256;float3 a=0;[loop]for(uint k=0;k<16;k++){float2 q=float2(d.xy)-128+(float2(k%4,k/4)-1.5)*0.25;a+=pic.SampleLevel(s,(r.xy+float2(cs.x*q.x-cs.y*q.y,cs.y*q.x+cs.x*q.y)+0.5)/size.xy,0).rgb;}O[d.y*256+d.x]=float4(saturate(a/16),0);}
// ---- the points do not see a face from the side: there it goes where what was seen of it goes ----
float3 seen(float2 c,float d){float3 a=0;[loop]for(uint k=0;k<16;k++)a+=pic.SampleLevel(s,(c+(float2(k%4,k/4)-1.5)*0.25*d+0.5)/size.xy,0).rgb;return sqrt(saturate(a/16));}
[numthreads(8,8,1)]void around(uint3 d:SV_DispatchThreadID){float4 t=S[2];if(t.z<=0)return;float e=t.z*0.0175;O[d.y*64+d.x]=float4(seen(t.xy+S[4].xy+(float2(d.xy)-31.5)*e,e),0);}
groupshared float un[961];
[numthreads(31,31,1)]void moved(uint3 d:SV_GroupThreadID,uint g:SV_GroupIndex){float4 t=S[2];float3 m=0;float w=0,u=0;uint i,j;bool rest=S[6].x>=1&&S[3].x>2&&S[1].x>10;if(rest)t.z=0; // well held by its points: not needed now
 if(t.z>0){[loop]for(j=0;j<32;j+=2)[loop]for(i=0;i<32;i+=2){float2 q=(float2(i,j)-15.5)/16;float a=max(1-dot(q,q),0);m+=(A[(j+1+d.y)*64+i+1+d.x].rgb-S[1000+j*32+i].rgb)*a;w+=a;}m/=w;
  [loop]for(j=0;j<32;j+=2)[loop]for(i=0;i<32;i+=2){float2 q=(float2(i,j)-15.5)/16;float a=max(1-dot(q,q),0);u+=dot(abs(A[(j+1+d.y)*64+i+1+d.x].rgb-S[1000+j*32+i].rgb-m),1)*a;}}un[g]=u;
 GroupMemoryBarrierWithGroupSync();if(rest&&g==0)S[6]=float4(S[6].x,-1,t.xy);if(g||t.z<=0)return;uint b=480;[loop]for(i=0;i<961;i++)if(un[i]<un[b])b=i;
 float3 c=0;[loop]for(j=0;j<32;j+=2)[loop]for(i=0;i<32;i+=2){float2 q=(float2(i,j)-15.5)/16;c+=S[1000+j*32+i].rgb*max(1-dot(q,q),0);}c/=w;float v=1e-3;[loop]for(j=0;j<32;j+=2)[loop]for(i=0;i<32;i+=2){float2 q=(float2(i,j)-15.5)/16;v+=dot(abs(S[1000+j*32+i].rgb-c),1)*max(1-dot(q,q),0);}
 int2 o=int2(b%31,b/31);float2 f=0;if(all(o>0)&&all(o<30)){float x0=un[b-1],x1=un[b+1],y0=un[b-31],y1=un[b+31];f=float2((x0-x1)/(x0+x1-2*un[b]+1e-5),(y0-y1)/(y0+y1-2*un[b]+1e-5))/2;}
 float2 go=S[4].xy+(o-15+clamp(f,-0.5,0.5))*t.z*0.0175;S[6]=float4(S[6].x,un[b]/v,t.xy);if(un[b]<0.75*v){S[2].xy+=go;S[5].xy+=go;S[4]=float4(go,0,0);}}
[numthreads(8,8,1)]void keep(uint3 d:SV_DispatchThreadID){float4 t=S[2];if(t.z<=0||(S[6].y<0&&S[3].x<1))return;float e=t.z*0.0175;S[1000+d.y*32+d.x]=float4(seen(t.xy+(float2(d.xy)-15.5)*e,e),0);}
float3 raw(uint i){uint k=i*3;return float3(A[k/4][k%4],A[(k+1)/4][(k+1)%4],A[(k+2)/4][(k+2)%4]);}
static const uint TOP[11]={251,284,332,297,338,10,109,67,103,54,21};
[numthreads(32,1,1)]void hull(uint3 g:SV_DispatchThreadID){if(S[3].x<1)return;float2 d,up=(S[530].xy-S[672].xy)*0.16;sincos(g.x*0.19634954,d.y,d.x);float h=-1e9;uint i;[loop]for(i=0;i<468;i++)h=max(h,dot(S[520+i].xy,d));float f=h;[loop]for(i=0;i<11;i++)f=max(f,dot(S[520+TOP[i]].xy+up,d));S[8+g.x]=float4(h,f,d);}
[numthreads(1,1,1)]void points(){float sc=A[358][2];float4 g=S[1],r=S[0];if(size.w>0&&S[3].x>0)return;g.x=size.w>0?max(sc,g.x):sc;float4 u=S[6];bool no=!(sc>(S[3].x>2?0:S[3].x>0?3:g.y>0?(S[2].z>0&&u.y<0.75?2.5:5):6));
 if(!no&&S[3].x<1&&S[2].z>0&&g.y>0){float3 q=raw(4);q.xy=(q.xy-128)*r.z/256;float e=max(length(raw(152).xy-raw(10).xy),length(raw(454).xy-raw(234).xy))*r.z/256*1.47/S[2].z;no=length(r.xy+q.xy-S[2].xy)>0.35*S[2].z||e<0.7||e>1.45;} // not where it went: something else
 if(no){if(size.w<=0){if(!(u.y<0.75)){g.y=0;S[2]=S[5]=0;}S[3].z+=1;S[6].x=max(0,u.x-size.z/0.13);
  // the points are off, but where they lie is still the best guess where to look next, as long as it goes along with what is followed
  float2 lo=1e9,hi=-1e9,cs;sincos(r.w,cs.y,cs.x);cs*=r.z/256;[loop]for(uint i=0;i<468;i++){float2 q=raw(i).xy;lo=min(lo,q);hi=max(hi,q);}float2 q=(lo+hi)/2-128,m=r.xy+float2(cs.x*q.x-cs.y*q.y,cs.y*q.x+cs.x*q.y);float z=max(hi.x-lo.x,hi.y-lo.y)*1.5*r.z/256;
  q=raw(263).xy-raw(33).xy;S[999]=S[2].z>0&&length(m-S[2].xy)<0.33*S[2].z&&z>0.50*S[2].z&&z<1.4*S[2].z?float4(m,z,r.w+clamp(atan2(q.y,q.x),-0.15,0.15)):0;}S[1]=g;S[3].x=0;return;}S[999]=0;
 {float4 z=S[518];if(S[3].x<1&&!(g.y>0))z=0;float cw=0.05+smoothstep(3,8,sc);z.x+=clamp(A[358].w,-5,5)*cw;z.y+=cw;if(z.y>90)z.xy*=90/z.y;float av=z.x/z.y;bool one=z.y<=cw*1.001;z.z=av>(one?0:z.z>0.5?-0.35:0.35)?1:0;z.w=one?z.z:z.w+clamp(z.z-z.w,-size.z/0.15,size.z/0.15);S[518]=z;}
 if(u.x>=1&&S[3].x>2){float4 c=skin.Load(int3(0,0,0));if(c.a>0)S[7]=S[7].a>0?lerp(S[7],c,0.2):c;}S[6].x=clamp(smoothstep(u.x>0.5?0:2,u.x>0.5?4:6,sc),u.x-size.z/0.13,u.x+size.z/(g.y>0?lerp(0.30,0.08,smoothstep(3,7,sc)):0.045));
 float2 cs;sincos(r.w,cs.y,cs.x);cs*=r.z/256;float3 P[478];float2 ma=0,mb=0;uint i;float n=S[3].x;if(n<1&&sc<6&&g.y>0)S[6].x=u.x;
 [loop]for(i=0;i<478;i++){float3 q=raw(i);q.xy-=128;P[i]=float3(r.xy+float2(cs.x*q.x-cs.y*q.y,cs.y*q.x+cs.x*q.y),q.z*r.z/256);}
 if(n>0){ // the face as a whole goes where it is seen; what each point trembles beyond that is held
  [loop]for(i=0;i<468;i+=3){ma+=S[40+i].xy;mb+=P[i].xy;}ma/=156;mb/=156;float h=1e-3,a=0,b=0;
  [loop]for(i=0;i<468;i+=3){float2 x=S[40+i].xy-ma,y=P[i].xy-mb;h+=dot(x,x);a+=dot(x,y);b+=x.x*y.y-x.y*y.x;}a/=h;b/=h;float fh=length(P[152].xy-P[10].xy);
  [loop]for(i=0;i<478;i++){float2 x=S[40+i].xy-ma,q=float2(a*x.x-b*x.y,b*x.x+a*x.y)+mb,e=P[i].xy-q;P[i].xy=q+e*clamp(length(e)/fh/0.012,0.18,1);}}
 [loop]for(i=0;i<478;i++)S[40+i]=float4(P[i],0);
 float2 e=P[263].xy-P[33].xy;float an=atan2(e.y,e.x),sn,co;sincos(an,sn,co);float2 lo=1e9,hi=-1e9;[loop]for(i=0;i<478;i++){float2 q=float2(co*P[i].x+sn*P[i].y,co*P[i].y-sn*P[i].x);lo=min(lo,q);hi=max(hi,q);}
 float2 m=(lo+hi)/2;m=float2(co*m.x-sn*m.y,sn*m.x+co*m.y);float z=max(hi.x-lo.x,hi.y-lo.y)*1.5;
 float2 go=n>0?m-S[6].zw:0;bool same=dot(go,S[4].xy)>0;S[4]=float4(go,0,0);S[0]=float4(m+(same?go*min(1,0.3*z/(length(go)+1e-3)):0),z,an); // looked for next where it is going
 z*=0.98;S[2]=float4(m,z,an);
 float2 T[478];[loop]for(i=0;i<478;i++){float2 q=P[i].xy-m;T[i]=float2(co*q.x+sn*q.y,co*q.y-sn*q.x)*640/z+320;S[520+i]=float4(T[i],0,0);}
 float dz=(P[454].z-P[234].z)*640/z,yaw=abs(dz)/(length(T[454]-T[234])+1e-3+abs(dz));

 if(box.w>5.5&&sc>10)g.y=S[6].x=1;g.y=min(1,g.y+size.z/0.045);g.z=1-smoothstep(0.15,0.5,yaw);g.w=smoothstep(0.45,0.85,length(T[152]-T[1])/(length(T[1]-T[10])+1e-3));S[1]=g;S[3]=float4(n+1,0,0,0);S[5]=float4(m,z/1.7,an);}
)";
static const char beauty_ps_src[] = R"(
cbuffer C:register(b0){float4 k;float4 size;} // k: strength, shape, faded, blur radius (texels); size: picture, blur direction
SamplerState s:register(s0);StructuredBuffer<float4> S:register(t0);
Texture2D t1:register(t1);Texture2D t2:register(t2);Texture2D t3:register(t3);Texture2D t4:register(t4);Texture2D t5:register(t5);Texture2D t6:register(t6);Texture2D t7:register(t7);Texture2D t8:register(t8);Texture2D t9:register(t9);Texture2D t10:register(t10);
static const float3 Y=float3(0.299,0.587,0.114);static const float PX=1.0/640;
struct V{float4 p:SV_Position;float2 uv:TEXCOORD0;};struct M3{float4 a:SV_Target0;float4 b:SV_Target1;float4 c:SV_Target2;};
V vs(uint i:SV_VertexID){V o;o.uv=float2((i<<1)&2,i&2);o.p=float4(o.uv*float2(2,-2)+float2(-1,1),0,1);return o;}
float2 out_of(float2 uv){float4 r=S[2];float2 cs;sincos(r.w,cs.y,cs.x);float2 q=(uv-0.5)*r.z;return r.xy+float2(cs.x*q.x-cs.y*q.y,cs.y*q.x+cs.x*q.y);} // tile to pixels of the picture
V vsf(uint i:SV_VertexID){V o;o.uv=float2(i&1,i>>1);float2 q=out_of(o.uv)/size.xy;o.p=S[1].y>0?float4(q*float2(2,-2)+float2(-1,1),0,1):float4(0,0,0,-1);return o;}
float4 tile(V v):SV_Target{float3 a=0;[unroll]for(int i=0;i<4;i++)a+=t1.SampleLevel(s,out_of(v.uv+float2(i&1?0.25:-0.25,i&2?0.25:-0.25)*PX)/size.xy,0).rgb;a/=4;return float4(a,log(max(dot(a,Y),0)+0.03));}
// ---- where things are ----
float2 at(uint i){return S[520+i].xy;}
float there(uint j){float a=length(at(263)-at(362)),b=length(at(33)-at(133));return smoothstep(0.30,0.62,(j?a:b)/(max(a,b)+1e-3));}
float seg(float2 p,float2 a,float2 b){float2 e=b-a,w=p-a;w-=e*saturate(dot(w,e)/(dot(e,e)+1e-4));return dot(w,w);}
struct Poly{float d;float g;};
void edge(inout Poly o,float2 p,float2 a,float2 b){o.d=min(o.d,seg(p,a,b));bool3 c=bool3(p.y>=a.y,p.y<b.y,(b.x-a.x)*(p.y-a.y)>(b.y-a.y)*(p.x-a.x));if(all(c)||!any(c))o.g=-o.g;}
float dist(Poly o){return o.g*sqrt(o.d);}
float soft(float d,float grow,float blur){return 1-smoothstep(-1.75*blur,1.75*blur,d-grow);}
static const uint ER[16]={33,7,163,144,145,153,154,155,133,173,157,158,159,160,161,246},EL[16]={263,249,390,373,374,380,381,382,362,398,384,385,386,387,388,466};
static const uint BR[10]={70,63,105,66,107,55,65,52,53,46},BL[10]={300,293,334,296,336,285,295,282,283,276};
static const uint LO[20]={61,146,91,181,84,17,314,405,321,375,291,409,270,269,267,0,37,39,40,185},LI[20]={78,95,88,178,87,14,317,402,318,324,308,415,310,311,312,13,82,81,80,191};
static const uint FT[22]={70,63,105,66,107,9,336,296,334,293,300,251,284,332,297,338,10,109,67,103,54,21};
static const uint NR[5]={129,203,206,216,212},NL[5]={358,423,426,436,432},UR[8]={226,31,228,229,230,231,232,233},UL[8]={446,261,448,449,450,451,452,453};
#define RING(T,N,p,o) o.d=1e9;o.g=1;[loop]for(i=0;i<N;i++)edge(o,p,at(T[i]),at(T[(i+1)%N]));
M3 mask(V v){M3 o;float2 p=v.uv*640;uint i;float h=-1e9,f=-1e9;[loop]for(i=0;i<32;i++){float4 e=S[8+i];float d=dot(p,e.zw);h=max(h,d-e.x);f=max(f,d-e.y);}
 Poly a,b;float eye,eyeU,eyeD,ga=(1-there(0))*45,gb=(1-there(1))*45;RING(ER,16,p,a)RING(EL,16,p,b)eye=min(dist(a)+ga,dist(b)+gb);RING(ER,16,p+float2(0,7.6),a)RING(EL,16,p+float2(0,7.6),b)eyeU=min(dist(a)+ga,dist(b)+gb);RING(ER,16,p-float2(0,5.4),a)RING(EL,16,p-float2(0,5.4),b)eyeD=min(dist(a)+ga,dist(b)+gb);
 RING(BR,10,p,a)RING(BL,10,p,b)float brow=min(dist(a),dist(b));RING(LO,20,p,a)RING(LI,20,p,b)float lo=dist(a),li=dist(b);
 float2 up=(at(10)-at(152))*0.16;a.d=1e9;a.g=1;[loop]for(i=0;i<22;i++){uint j=(i+1)%22;edge(a,p,at(FT[i])+(i>10?up:0),at(FT[j])+(j>10?up:0));}float fh=dist(a),tr=S[6].x;
 float d=1e9,u=1e9;[loop]for(i=0;i<4;i++)d=min(d,min(seg(p,at(NR[i]),at(NR[i+1])),seg(p,at(NL[i]),at(NL[i+1]))));[loop]for(i=0;i<7;i++)u=min(u,min(seg(p,at(UR[i]),at(UR[i+1])),seg(p,at(UL[i]),at(UL[i+1]))));
 float wr=max(max(soft(sqrt(d),14,7.6),soft(sqrt(u),13,6.5)),soft(fh,0,8.7));
 float up2=max(soft(brow,0,3.3),soft(eyeU,8.7,3.3)),near=max(soft(eye,16,4.4),soft(brow,5.4,3.3))-soft(eye,0,1.7);
 float keep=max(max(soft(eye,5.4,2.7)*1.2,soft(brow,5.4,3.3)*1.1),max(soft(lo,2.2,2.7),soft(eyeD,4,3.3)));
 float bare=soft(h,0,7.6)*(1-tr*max(max(soft(eye,16,5.4),soft(brow,5.4,5.4)),soft(lo,2.2,2.7)));
 float gr=(1-tr)*22,bl=(1-tr)*20;o.a=float4(soft(h,gr,7.6+bl),soft(f,gr,6.5+bl),soft(h,14+gr,8.7+bl),soft(h,-49,20));o.b=float4(saturate(keep)*tr,soft(eye,16,4.4)*tr,wr*tr,bare);o.c=float4(soft(eye,0,1.7)*tr,lerp(soft(h,gr,7.6+bl),saturate(near)*up2,tr),soft(lo,2.2,2.7)*tr,soft(li,0,1.6));return o;}
// ---- the colour of this skin: cheeks, nose, forehead; three times, what is far from the last answer left out ----
float4 mean(V v):SV_Target{bool own=S[6].x<0.5&&S[7].a>0,on=S[6].x>=0.5;float3 m=own?S[7].rgb:0;if(on){static const uint SK[9]={195,5,4,205,50,101,425,280,330};float3 a=0;float w=1e-4;[loop]for(int i=0;i<9;i++){float q=i<3?1:there(i/6);float3 c=t1.SampleLevel(s,at(SK[i])/640,4).rgb;q*=dot(c,Y)>0.03;a+=c*q;w+=q;}m=a/w;}float w=0;[loop]for(int r=0;r<3;r++){float3 a=0;w=1e-5;float my=dot(m,Y);[loop]for(int j=0;j<18;j++)[loop]for(int i=0;i<18;i++){float2 u=(float2(i,j)+0.5)/18;float x=t3.SampleLevel(s,u,0).a;[branch]if(x>0.02){float3 c=t1.SampleLevel(s,u,4).rgb;float y=dot(c,Y);x*=y>0.03;if(r>0||own||on){float3 d=c/(y+0.03)-(own?S[7].rgb/(S[7].a+0.03):m/(my+0.03));x*=exp(-dot(d,d)/0.05);x*=smoothstep(0.80,0.92,(c.r+0.001)/(c.g+0.001)/(own?S[7].r/(S[7].g+1e-4):on?m.r/(m.g+1e-4):0.1));}a+=c*x;w+=x;}}m=a/w;}if(own){float y=dot(m,Y);float3 h0=S[7].rgb/(S[7].a+1e-4);m=w>0.3?y*lerp(h0,m/(y+1e-4),0.5):S[7].rgb;}return float4(m,dot(m,Y));}
// fine texture (hair), how far from the skin's colour, dark lashes, skin
float skinny(float3 c){float a=S[7].r/(S[7].g+1e-4);return S[6].x>=0.5?1:S[7].a>0?smoothstep(0.82,0.92,(c.r+0.001)/(c.g+0.001)/a):0;}
float4 feat(V v):SV_Target{float4 c=t1.SampleLevel(s,v.uv,0),m=t2.Load(int3(0,0,0));float y=dot(c.rgb,Y);float3 d=c.rgb/(y+0.03)-m.rgb/(m.a+0.03);float tr=S[6].x,d2=dot(d,d)*(tr<0.5?1.3:1),la=t3.SampleLevel(s,v.uv,0).g*(1-smoothstep(lerp(0.68,0.55,tr),lerp(0.92,0.80,tr),y/(dot(t1.SampleLevel(s,v.uv,4.7).rgb,Y)+0.01)));
 return float4(abs(c.a-t1.SampleLevel(s,v.uv,2.2).a),min(d2,0.3),la,exp(-d2/lerp(0.035,0.05,tr))*smoothstep(0.12*m.a,0.34*m.a,y)*skinny(c.rgb));}
float4 start(V v):SV_Target{float3 c=0;float w=0;[unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){float g=(2-abs(i))*(2-abs(j));c+=t1.SampleLevel(s,v.uv+float2(i,j)*PX,0).rgb*g;w+=g;}
 float4 A=t4.SampleLevel(s,v.uv,0),B=t3.SampleLevel(s,v.uv,0);float tx=t2.SampleLevel(s,v.uv,2.9).r,dc=t2.SampleLevel(s,v.uv,1.7).g,la=t2.SampleLevel(s,v.uv,1.4).b,sk=t2.SampleLevel(s,v.uv,0.8).a;sk*=lerp(smoothstep(0.30,0.70,t2.SampleLevel(s,v.uv,3.6).a),1,S[6].x);
 float hair=saturate(1.15*max(smoothstep(0.045,0.085,tx)*smoothstep(0.008,0.03,dc)*(1-0.5*A.a),smoothstep(0.06,0.11,tx)*(1-A.a)));
 float area=max(A.r,max(A.g*exp(-dc/0.03),A.b*exp(-dc/0.02)*0.7)),in0=A.a*S[6].x*exp(-dc/0.45)*(1-smoothstep(0.018,0.040,tx));sk=max(sk,in0);float keep=max(B.r,saturate(lerp(max(la*3,6*t2.SampleLevel(s,v.uv,3.4).b),la*3,S[6].x)));return float4(c/w,saturate(sk*area*(1-hair)*(1-keep)));}
// ---- even, but not across edges (guided by the brightness itself), of the skin alone ----
M3 stat(V v){M3 o;float4 c=t1.SampleLevel(s,v.uv,0);float w=max(k.x>1.5?t3.SampleLevel(s,v.uv,0).a:c.a,t2.SampleLevel(s,v.uv,0).b)+0.02,y=dot(c.rgb,Y);o.a=float4(y*w,y*y*w,w,0);o.b=float4(c.rgb*w,0);o.c=float4(c.rgb*y*w,0);return o;}
M3 blur(V v){M3 o;o.a=o.b=o.c=0;float w=0;int n=int(ceil(k.w*2.6));[loop]for(int i=-n;i<=n;i+=2){float a=exp(-0.5*i*i/(k.w*k.w)),b=i<n?exp(-0.5*(i+1)*(i+1)/(k.w*k.w)):0,g=a+b;float2 u=v.uv+size.zw*(i+b/g);o.a+=t1.SampleLevel(s,u,0)*g;o.b+=t2.SampleLevel(s,u,0)*g;o.c+=t3.SampleLevel(s,u,0)*g;w+=g;}o.a/=w;o.b/=w;o.c/=w;return o;}
M3 coef(V v){M3 o;float4 a=t1.SampleLevel(s,v.uv,0);float3 b=t2.SampleLevel(s,v.uv,0).rgb/a.z,c=t3.SampleLevel(s,v.uv,0).rgb/a.z;float mu=a.x/a.z,va=max(a.y/a.z-mu*mu,0),q=max(t5.Load(int3(0,0,0)).a*3,0.25);
 float3 g=(c-b*mu)/(va+k.y*q*q);float w=max(k.x>1.5?t6.SampleLevel(s,v.uv,0).a:t4.SampleLevel(s,v.uv,0).a,t7.SampleLevel(s,v.uv,0).b)+0.02;o.a=float4(g*w,w);o.b=float4((b-g*mu)*w,0);o.c=0;return o;}
float4 apply(V v):SV_Target{float4 c=t1.SampleLevel(s,v.uv,0),a=t2.SampleLevel(s,v.uv,0);return float4((a.rgb*dot(c.rgb,Y)+t3.SampleLevel(s,v.uv,0).rgb)/a.a,c.a);}
// the skin a wider way round: brighter parts count for more, so a line is measured against the skin beside it
M3 wide(V v){M3 o;o.a=o.b=o.c=0;float e=0.012*max(t5.Load(int3(0,0,0)).a*3,0.3);[unroll]for(int i=0;i<4;i++){float2 u=v.uv+float2(i&1?1:-1,i&2?1:-1)*PX;float3 c=t1.SampleLevel(s,u,0).rgb;float m=t4.SampleLevel(s,u,0).a,y=dot(c,Y);o.a+=float4(pow(max(y,0)+e,3)*m,y*m,m,0)/4;o.b+=float4(c*m,m)/4;}return o;}
static const uint AG[10]={23,230,229,228,31,253,450,449,448,261}; // under the eyes
// ---- the new face, as a factor on the tile ----
float4 gain(V v):SV_Target{float tr=S[6].x,st=k.x*lerp(0.7,1,tr);float4 t=t1.SampleLevel(s,v.uv,0),mu=t2.Load(int3(0,0,0)),g=t3.SampleLevel(s,v.uv,0);float3 b1=t4.SampleLevel(s,v.uv,0).rgb,b2=t5.SampleLevel(s,v.uv,0).rgb;float4 w1=t6.SampleLevel(s,v.uv,0),w2=t7.SampleLevel(s,v.uv,0),B=t8.SampleLevel(s,v.uv,0),D=t9.SampleLevel(s,v.uv,0);
 float my=mu.a,m=g.a,wr=B.b,e=0.012*max(my*3,0.3),ys=dot(g.rgb,Y),y1=dot(b1,Y),y2=max(dot(b2,Y),0),y=dot(t.rgb,Y);
 // four layers: pores (kept, a little less), small unevenness (mostly gone), lines (filled up to the skin beside them, most where lines are), light and shade (kept)
 float ref=pow(max(w1.x/(w1.z+1e-3),1e-9),1/3.0)-e,fill=0.30*tanh(max(log((ref+e)/(y2+e)),0)/0.30),f=y2*exp(fill*(0.06+0.56*wr)*st);
 float n=f+(y1-y2)*(1-st*(0.34+0.36*wr))+(ys-y1)*(1+0.10*st);n+=(f-n)*smoothstep(0.03,0.10,-(ys-y2)/(y2+0.02))*0.62*st;
 float3 wd=w2.rgb/(w2.a+1e-3),cb=b2/(y2+0.015),cw=wd/(dot(wd,Y)+0.015),cn=lerp(cb,cw,st*(0.20+0.35*smoothstep(1.0,1.3,y2/(dot(wd,Y)+0.01))));cn/=dot(cn,Y)+1e-4;
 n*=exp(0.09*st*clamp(log((w1.y/(w1.z+1e-3)+0.02)/(dot(wd,Y)+0.02)),-0.3,0.3)*(y2>dot(wd,Y)?0.3:1))*(1+0.035*st*(1-smoothstep(0.5,0.95,y2))*smoothstep(0.2*my,0.8*my,y2));
 float3 o=lerp(t.rgb,max(n,0)*cn,m);
 // eyes and lashes clearer, lips smoother
 float3 d=t.rgb-t1.SampleLevel(s,v.uv,2.7).rgb;o=(o+D.r*d*0.40*st)*(1+D.r*0.05*st*smoothstep(0.10,0.5,y));o+=min(t.rgb-t1.SampleLevel(s,v.uv,2.4).rgb,0)*D.g*tr*0.45*st;
 float lp=D.b*(1-D.a)*max(S[1].z,smoothstep(5,14,S[1].x));o=lerp(o,b1,lp*0.12*st);float ly=dot(o,Y);o=ly+(o-ly)*(1+0.08*st*lp);o+=max(t.rgb-t1.SampleLevel(s,v.uv,3.4).rgb,0)*lp*0.35*st;
 // ---- the make-up: brighter, a little pinker and less brown; some blush, light under the eyes, softer brows, pink lips (deeper inside) ----
 float2 p=v.uv*640,dn=at(152)-at(10);float fh=length(dn),sk=m*(1-lp),mk=st*tr;dn/=fh;float oy=max(dot(o,Y),0);
 float like=smoothstep(0.30,0.70,(b2.r-b2.b)/(y2+0.03)/max((mu.r-mu.b)/(my+0.03),0.04));sk*=like;float3 cool=o/(oy+1e-4);cool=lerp(cool,1,0.06);cool/=dot(cool,Y);o=lerp(o,oy*(1+0.035*(1-smoothstep(0.5,0.9,oy)))*cool,max(sk,like*smoothstep(0.35,0.7,w2.a)*lerp(m,1,tr)*(1-D.r)*(1-lp)*(1-smoothstep(0.0,0.3,B.r-m)*0.5))*st);
 [unroll]for(int j=0;j<2;j++){float2 e=p-at(j?362:133)*0.5-at(j?453:233)*0.5;float a=exp(-dot(e,e)/pow(fh*0.045,2))*(1-D.r)*there(j);o+=max(wd*0.93-o,0)*a*0.16*mk;}
 {float a=0;[unroll]for(int j=0;j<2;j++){float2 e=p-lerp((at(j?386:159)+at(j?374:145))/2,(at(j?282:52)+at(j?295:65))/2,0.52);float2 q=float2(dot(e,float2(dn.y,-dn.x)),dot(e,dn))/fh;a=max(a,there(j)*exp(-(q.x*q.x/0.0110+q.y*q.y/0.0011)));}o+=max(wd*0.94-o,0)*a*0.16*mk*(1-D.r)*(1-0.8*B.r);}
 float bl=0;[unroll]for(int i=0;i<2;i++){float2 e=p-at(i?425:205)*0.35-at(i?280:50)*0.65;e+=dn*fh*0.045;float v0=dot(e,dn),u0=dot(e,float2(dn.y,-dn.x));bl=max(bl,exp(-(u0*u0/pow(fh*0.150,2)+v0*v0/pow(fh*0.095,2)))*smoothstep(0.12,0.32,abs(dot(at(i?454:234)-at(4),float2(dn.y,-dn.x)))/fh)*smoothstep(0,0.07,dot(p-at(i?358:129),float2(dn.y,-dn.x))*(i?1:-1)/fh));}o*=lerp(1,float3(1.012,0.984,0.986),bl*sk*mk);
 float u=1e9,bw=1e9;[loop]for(i=0;i<4;i++){u=min(u,min(seg(p,at(AG[i]),at(AG[i+1]))+4e3*(1-there(0)),seg(p,at(AG[i+5]),at(AG[i+6]))+4e3*(1-there(1))));bw=min(bw,min(seg(p,(at(BR[i])+at(BR[9-i]))/2,(at(BR[i+1])+at(BR[min(8-i,8)]))/2),seg(p,(at(BL[i])+at(BL[9-i]))/2,(at(BL[i+1])+at(BL[min(8-i,8)]))/2)));}
 o*=1+0.020*mk*exp(-u/pow(fh*0.015,2))*(1-D.r);
 float br=exp(-bw/pow(fh*0.022,2))*(1-smoothstep(0.55,0.95,oy/(dot(wd,Y)+0.01)));o=lerp(o,lerp(o,wd,0.60)*float3(1.05,0.985,0.92),br*mk*0.36*smoothstep(0.1,0.35,1-oy/(dot(wd,Y)+0.01)));
 float3 li=lerp((wd+0.01)/(dot(wd,Y)+0.01),1,0.25)*float3(1.20,0.90,0.945);li/=dot(li,Y);{float ol=max(dot(o,Y),0);o=lerp(o,ol*1.01*li,lp*mk*(1-0.7*smoothstep(0.85,1.35,ol/(dot(wd,Y)+0.01)))*(0.20+0.12*exp(-pow(length(p-(at(13)+at(14))/2)/(fh*0.075),2))));}
 [unroll]for(int j=0;j<2;j++){float2 c=at(j?473:468);float r0=(length(at(j?474:469)-at(j?476:471))+length(at(j?475:470)-at(j?477:472)))*0.25,w0=(1-smoothstep(r0*0.88,r0*1.12,length(p-c)))*D.r*there(j);float yo=max(dot(o,Y),0);o=lerp(o,yo*0.55*float3(1.16,0.96,0.84),0.20*w0*mk*(1-smoothstep(0.45,0.75,yo)));}
 {float ln=0;[unroll]for(int j=0;j<2;j++){float2 a=at(j?263:33),b=lerp(at(j?466:246),at(j?263:33),0.55),c=at(j?362:133),h=a+(a-c)*0.13-dn*fh*0.017,e=h-b;float t0=saturate(dot(p-b,e)/(dot(e,e)+1e-3)),r0=fh*lerp(0.0085,0.0045,t0);float2 z=p-b-e*t0;ln=max(ln,there(j)*exp(-dot(z,z)/(r0*r0))*(1-0.5*t0));}o*=1-0.16*ln*mk*S[1].z;}
 float2 q=min(v.uv,1-v.uv);float ed=smoothstep(0.01,0.05,min(q.x,q.y));return float4(1+(clamp((o+0.004)/(t.rgb+0.004),0.4,2.2)-1)*ed,m);}
// ---- the shape: a slim jaw that ends in a small chin, narrower cheekbones, a finer nose, larger eyes, straighter brows, a small full mouth. A general look, no
// one person's. All of it less, the more the face is turned. How far to look aside (tile pixels); every group on its own: near its points as far as said there ----
static const uint CI[22]={454,234,323,93,361,132,288,58,397,172,365,136,379,150,378,149,400,176,377,148,152,152};
static const float CT[11]={1,0.985,0.940,0.825,0.710,0.598,0.480,0.370,0.268,0.140,0}; // how wide an egg is there, of the cheekbones
static const uint NI[10]={358,129,327,98,278,48,351,122,419,196};static const float NV[5]={0.028,0.026,0.025,0.010,0.007};
static const uint BI[12]={300,70,334,105,296,66,336,107,293,63,295,65};static const float BV[6]={0.002,0.011,0.004,-0.008,0.007,-0.002}; // brows: down (heights)
float2 bend(V v):SV_Target{float2 p=v.uv*640;float4 g=S[1];float st=k.y,fw=length(at(454)-at(234)),fh=length(at(152)-at(10));int i,j;
 float2 dn=normalize(at(152)-at(10)),ax=float2(dn.y,-dn.x),em=(at(33)+at(263)+at(133)+at(362))/4;float side=lerp(0.35,1,g.z),fine=lerp(0.25,1,g.z);
 float ma=dot(at(168)-em,ax),mb=dot(at(152)-em,ax),ya=dot(at(168)-em,dn),yc=dot(at(152)-em,dn),yn=dot(at(2)-em,dn),ym=dot((at(13)+at(14))/2-em,dn);
 float cy[2][11],cx[2][11],cf[2][11];[unroll]for(j=0;j<2;j++)[unroll]for(i=0;i<11;i++){float2 e=at(CI[i*2+j])-em;float y=dot(e,dn);cy[j][i]=y/fh;cx[j][i]=max((dot(e,ax)-lerp(ma,mb,saturate((y-ya)/(yc-ya))))*(j?-1:1),0.02*fw);}
 [unroll]for(j=0;j<2;j++)[unroll]for(i=0;i<11;i++)cf[j][i]=i>9?0.90:clamp(0.965*CT[i]*cx[j][0]/cx[j][i],0.83,i<3?0.97:0.96);
 float sh=(0.034+0.35*clamp(fh/fw-1.20,0,0.12)*g.z)*(0.35+0.65*g.w)*side;float2 o=0;
 [loop]for(int r=0;r<3;r++){float2 q=p-o,e=q-em,d=0;float y=dot(e,dn),yy=y/fh,x=dot(e,ax)-lerp(ma,mb,saturate((y-ya)/(yc-ya)));int s0=x<0;float X=abs(x),w=1e-4,f=0,h=0; // where this comes from: q goes to q+d
  [loop]for(i=0;i<11;i++){float a=exp(-pow((min(yy,cy[s0][10])-cy[s0][i])/0.075,2));f+=a*cf[s0][i];h+=a*cx[s0][i];w+=a;}w-=1e-4;if(w<1e-3){f=0.965;h=cx[s0][0];w=1;}f/=w;h=max(h/w,0.16*fw);
  float up,lo=1-smoothstep(0,0.30,yy-yc/fh);up=smoothstep(-0.45,0.02,yy);
  d+=ax*(s0?-1:1)*(f-1)*min(X,h)*(1-smoothstep(0,0.55*fw,X-h))*up*lo*side;
  float t=y<yn?0.52*smoothstep(0,1,y/yn):y<ym?lerp(0.52,0.86,(y-yn)/(ym-yn)):lerp(0.86,1,saturate((y-ym)/(yc-ym)));t*=1-smoothstep(0,0.50,(y-yc)/fh);d-=dn*fh*sh*t*(1-smoothstep(0.45,0.95,X/fw));
  float2 n=0;w=0;[loop]for(i=0;i<10;i++){float2 c=q-at(NI[i]);float a=exp(-dot(c,c)/pow(fh*0.055,2));n+=ax*(i&1?1:-1)*NV[i/2]*fw*a;w+=a;}d+=n/max(w,1)*fine;
  n=0;w=0;[loop]for(i=0;i<12;i++){float2 c=q-at(BI[i]);float a=exp(-dot(c,c)/pow(fh*0.055,2));n+=dn*BV[i/2]*fh*a;w+=a;}d+=n/max(w,1)*fine;
  [unroll]for(i=0;i<2;i++){float2 a=at(i?263:33),b=at(i?362:133),c=q-(a+b)/2;float l=length(a-b),z=1-dot(c,c)/pow(l*1.25,2);if(z>0)d+=(ax*dot(c,ax)*0.130+dn*dot(c,dn)*0.150)*z*z*(0.35+0.65*g.z)*there(i);} // larger, of the same form
  {float2 c=q-(at(13)+at(14))/2;float l=length(at(61)-at(291)),a=dot(c,ax),b=dot(c,dn),z=1-(a*a/pow(l*1.05,2)+b*b/pow(l*0.75,2));if(z>0)d+=(ax*a*-0.120+dn*b*-0.095)*z*z*fine;}
  o=d;}
 float2 q=min(v.uv,1-v.uv),pp=out_of(v.uv),pm=min(pp,size.xy-pp)/S[2].z;return -o*st*S[6].x*smoothstep(0.01,0.05,min(q.x,q.y))*smoothstep(0,0.13,min(pm.x,pm.y));}
// a pixel of the picture from between its pixels, as sharp as it was (Catmull-Rom); exactly itself where nothing moves
float3 sharp(float2 p){float2 c=floor(p-0.5)+0.5,f=p-c,w0=f*(-0.5+f*(1-0.5*f)),w1=1+f*f*(-2.5+1.5*f),w2=f*(0.5+f*(2-1.5*f)),w3=f*f*(-0.5+0.5*f),w=w1+w2;float2 a=(c-1)/size.xy,b=(c+w2/w)/size.xy,e=(c+2)/size.xy;
 float3 r=t1.SampleLevel(s,b,0).rgb*w.x*w.y+t1.SampleLevel(s,float2(b.x,a.y),0).rgb*w.x*w0.y+t1.SampleLevel(s,float2(b.x,e.y),0).rgb*w.x*w3.y+t1.SampleLevel(s,float2(a.x,b.y),0).rgb*w0.x*w.y+t1.SampleLevel(s,float2(e.x,b.y),0).rgb*w3.x*w.y;return max(r/(w.x*w.y+w.x*(w0.y+w3.y)+w.y*(w0.x+w3.x)),0);}
float4 lay(V v):SV_Target{float f=S[1].y*k.z*(1-S[518].w*(1-size.z));float2 d=t3.SampleLevel(s,v.uv,0).rg*f;float2 p=v.p.xy+(out_of(v.uv+d*PX)-out_of(v.uv));float3 c=dot(d,d)<1e-5?t1.Load(int3(v.p.xy,0)).rgb:sharp(p);float4 g=t2.SampleLevel(s,v.uv+d*PX,0);if(k.w>0)return float4(g.aaa,1);return float4(c*(1+(g.rgb-1)*f),1);}
float grey(V v):SV_Target{float2 e=k.xy;float a=0;[unroll]for(int i=0;i<4;i++)a+=dot(t1.SampleLevel(s,v.uv+float2(i&1?e.x:-e.x,i&2?e.y:-e.y),0).rgb,Y);return a/4;}
)";
