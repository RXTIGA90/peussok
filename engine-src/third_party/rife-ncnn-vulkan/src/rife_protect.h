// SPDX-License-Identifier: GPL-3.0-only
// PEUSSOK extension (12-23): what the application's HUD / text / see-through protection needs from RIFE's motion.
// The method (cells, "same" and "fit", the two rules in popup_host.h) is the user's own Jetson build's; written here for any
// picture and flow size: everything is measured on a picture 960 wide, whatever size the flow network runs at.
//   small: every pixel of the picture averaged into a 960-wide one (reading fewer made passing letters flicker)
//   cells: per 8x8 of it, how much the originals differ in place (same) and after RIFE's motion (fit), 0..255
//   flow : RIFE's motion (full-size pixels) and mask at 960 wide, half floats, for a shared texture (upper half motion, lower mask)
static const char rife_small_comp[] = R"(
#version 450
layout (binding = 0) readonly buffer image_blob { uint image_data[]; };
layout (binding = 1) writeonly buffer top_blob { uint top_data[]; };
layout (push_constant) uniform parameter { int w; int h; int sw; int sh; int n; } p;
void main()
{
    int gx = int(gl_GlobalInvocationID.x), gy = int(gl_GlobalInvocationID.y);
    if (gx >= p.sw || gy >= p.sh) return;
    vec2 k = vec2(float(p.w) / float(p.sw), float(p.h) / float(p.sh));
    vec4 v = vec4(0.0);
    for (int j = 0; j < p.n; j++)
        for (int i = 0; i < p.n; i++)
        {
            ivec2 s = ivec2((vec2(gx, gy) + (vec2(i, j) + 0.5) / float(p.n)) * k);
            s = min(s, ivec2(p.w - 1, p.h - 1));
            v += unpackUnorm4x8(image_data[s.y * p.w + s.x]);
        }
    top_data[gy * p.sw + gx] = packUnorm4x8(v / float(p.n * p.n));
}
)";
#define RIFE_PROTECT_FLOW \
    "float flow_at(int c, vec2 u)\n" /* u: 0..1 of the real picture; the network's one is padded */ \
    "{\n" \
    "    float lx = clamp(u.x * float(p.w) / float(p.pw) * float(p.fw) - 0.5, 0.0, float(p.fw - 1));\n" \
    "    float ly = clamp(u.y * float(p.h) / float(p.ph) * float(p.fh) - 0.5, 0.0, float(p.fh - 1));\n" \
    "    int x0 = int(lx), y0 = int(ly), x1 = min(x0 + 1, p.fw - 1), y1 = min(y0 + 1, p.fh - 1), o = c * p.cstep;\n" \
    "    return mix(mix(float(flow_data[o + y0 * p.fw + x0]), float(flow_data[o + y0 * p.fw + x1]), lx - float(x0)),\n" \
    "               mix(float(flow_data[o + y1 * p.fw + x0]), float(flow_data[o + y1 * p.fw + x1]), lx - float(x0)), ly - float(y0));\n" \
    "}\n"
#define RIFE_PROTECT_HEAD \
    "#version 450\n#if NCNN_fp16_storage\n#extension GL_EXT_shader_16bit_storage: require\n#endif\n" \
    "layout (binding = 0) readonly buffer flow_blob { sfp flow_data[]; };\n" \
    "layout (push_constant) uniform parameter { int w; int h; int pw; int ph; int fw; int fh; int cstep; float up; int sw; int sh; int cw; int ch; } p;\n"
static const char rife_cells_comp[] = RIFE_PROTECT_HEAD
    "layout (binding = 1) readonly buffer a_blob { uint a_data[]; };\n"
    "layout (binding = 2) readonly buffer b_blob { uint b_data[]; };\n"
    "layout (binding = 3) writeonly buffer top_blob { uint top_data[]; };\n" RIFE_PROTECT_FLOW R"(
vec3 ta(int x, int y) { return unpackUnorm4x8(a_data[y * p.sw + x]).xyz; }
vec3 tb(int x, int y) { return unpackUnorm4x8(b_data[y * p.sw + x]).xyz; }
vec3 sa(vec2 s)
{
    s = clamp(s, vec2(0.0), vec2(p.sw - 1, p.sh - 1));
    ivec2 i = ivec2(s), j = min(i + 1, ivec2(p.sw - 1, p.sh - 1));
    vec2 f = s - vec2(i);
    return mix(mix(ta(i.x, i.y), ta(j.x, i.y), f.x), mix(ta(i.x, j.y), ta(j.x, j.y), f.x), f.y);
}
vec3 sb(vec2 s)
{
    s = clamp(s, vec2(0.0), vec2(p.sw - 1, p.sh - 1));
    ivec2 i = ivec2(s), j = min(i + 1, ivec2(p.sw - 1, p.sh - 1));
    vec2 f = s - vec2(i);
    return mix(mix(tb(i.x, i.y), tb(j.x, i.y), f.x), mix(tb(i.x, j.y), tb(j.x, j.y), f.x), f.y);
}
float mx(vec3 d) { d = abs(d); return max(d.x, max(d.y, d.z)); }
void main()
{
    int cx = int(gl_GlobalInvocationID.x), cy = int(gl_GlobalInvocationID.y);
    if (cx >= p.cw || cy >= p.ch) return;
    float same = 0.0, fit = 0.0;
    vec2 k = p.up * vec2(float(p.sw) / float(p.w), float(p.sh) / float(p.h)); // flow units -> pixels of the 960-wide picture
    for (int j = 0; j < 8; j++)
        for (int i = j & 1; i < 8; i += 2)
        {
            int x = 8 * cx + i, y = 8 * cy + j;
            same += mx(ta(x, y) - tb(x, y));
            vec2 u = (vec2(x, y) + 0.5) / vec2(p.sw, p.sh);
            vec2 f0 = vec2(flow_at(0, u), flow_at(1, u)) * k, f1 = vec2(flow_at(2, u), flow_at(3, u)) * k;
            fit += mx(sa(vec2(x, y) + f0) - sb(vec2(x, y) + f1));
        }
    uint s = uint(min(same * 255.0 / 32.0, 255.0)), t = uint(min(fit * 255.0 / 32.0, 255.0));
    top_data[cy * p.cw + cx] = s | (t << 8);
}
)";
static const char rife_flowout_comp[] = RIFE_PROTECT_HEAD
    "layout (binding = 1) writeonly buffer top_blob { uvec2 top_data[]; };\n" RIFE_PROTECT_FLOW R"(
void main()
{
    int gx = int(gl_GlobalInvocationID.x), gy = int(gl_GlobalInvocationID.y);
    if (gx >= p.sw || gy >= p.sh) return;
    vec2 u = (vec2(gx, gy) + 0.5) / vec2(p.sw, p.sh);
    vec4 f = vec4(flow_at(0, u), flow_at(1, u), flow_at(2, u), flow_at(3, u)) * p.up;
    float m = 1.0 / (1.0 + exp(-flow_at(4, u)));
    top_data[gy * p.sw + gx] = uvec2(packHalf2x16(f.xy), packHalf2x16(f.zw));
    top_data[(gy + p.sh) * p.sw + gx] = uvec2(packHalf2x16(vec2(m, 0.0)), 0u);
}
)";
