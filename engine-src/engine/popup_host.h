// SPDX-License-Identifier: GPL-3.0-only
// Finding a panel (a map's info box, a menu, a line of help) that was replaced between two originals: RIFE finds no motion from the
// old letters to the new ones and mixes them. pop_biggest is the user's own Jetson code (popup_cuda.h) as it was; the judging below
// starts from its two rules and was changed for the PC on 12-23 (see pop_judge).
// same, fit: cw x ch cells of 8x8 pixels of a 960-wide picture, 0..255 (rife_protect.h).
#pragma once
#include <algorithm>
#include <vector>

// largest connected place (4 neighbours) of cells above thr, after closing gaps of one cell. box: x0 y0 x1 y1 (end not included)
static int pop_biggest(const unsigned char *v, int cw, int ch, int thr, unsigned char *w, int *st, int *box)
{
    int W = cw + 4, H = ch + 4, N = W * H;
    unsigned char *m = w;
    unsigned char *d = w + N;
    for (int i = 0; i < N; i++) { m[i] = 0; d[i] = 0; }
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++)
            if (v[y * cw + x] > thr)
                for (int j = 1; j <= 3; j++)
                    for (int i = 1; i <= 3; i++) d[(y + j) * W + x + i] = 1;
    for (int y = 2; y < ch + 2; y++)
        for (int x = 2; x < cw + 2; x++)
        {
            int s = 0;
            for (int j = -1; j <= 1; j++)
                for (int i = -1; i <= 1; i++) s += d[(y + j) * W + x + i];
            if (s == 9) m[y * W + x] = 1;
        }
    int best = 0;
    for (int o = 0; o < N; o++)
    {
        if (m[o] == 0) continue;
        int n = 0, top = 0, x0 = W, y0 = H, x1 = 0, y1 = 0;
        st[top++] = o; m[o] = 0;
        while (top > 0)
        {
            int p = st[--top], x = p % W, y = p / W;
            n++;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
            if (m[p - 1] != 0) { m[p - 1] = 0; st[top++] = p - 1; }
            if (m[p + 1] != 0) { m[p + 1] = 0; st[top++] = p + 1; }
            if (m[p - W] != 0) { m[p - W] = 0; st[top++] = p - W; }
            if (m[p + W] != 0) { m[p + W] = 0; st[top++] = p + W; }
        }
        if (n > best) { best = n; box[0] = x0 - 2; box[1] = y0 - 2; box[2] = x1 - 1; box[3] = y1 - 1; }
    }
    return best;
}
// What the pair needs: 0 nothing, 1 the box (cells, end not included) from the newer original.
// Rule A, a panel over a moving picture. The Jetson's rule asked the cluster's rectangle to be 60 % full; with RIFE's motion at an
// eighth (4K on an RX 6600) thin fringes hang on the cluster, the rectangle grew and 8 of 28 changes were left (24 at a quarter). Now
// lines at its sides less than half full are cut off first, and then the rectangle must be a real one: 75 % full, holding 65 % of the
// cluster, more than half of it off by 50 or more, and the rest of the picture quiet (5 % over 32, 15 % over 12, more than half 4 or less).
// Measured (12-23): the user's 28 changes at 1/2, 1/4, 1/8: 25; road shadows, door frames and dirt tracks that the cutting alone let
// in break at least one of these (keep 0.41-0.69, outside over 12: 0.18-0.23, or the middle value 40-46). coarse: the motion is only
// 320 wide (1440p at an eighth), everything fits a little worse: 6 % over 32, 19.5 % over 12 (17 -> 25 of 28; ordinary game 0.21-0.25).
// Rule B, a still picture (80 % of the cells unchanged) with letters changing: the box around all that changed (the Jetson took the
// whole picture; a car driving through a still picture would then stop for a moment).
// Rule C, a place where A found a panel in the last 3 seconds and much in it does not fit (mean 9.5 or more; the panel or the moving
// map in the same place otherwise: 8 or less) while the rest fits: only some lines of the panel changed, or it fades. That box again.
struct PopState { int box[4] = {0, 0, 0, 0}, left = 0; };
static int pop_judge(const unsigned char *same, const unsigned char *fit, int cw, int ch, PopState &st, int *box, bool coarse)
{
    const int N = cw * ch;
    std::vector<unsigned char> work((size_t)2 * (cw + 4) * (ch + 4));
    std::vector<int> stack((size_t)(cw + 4) * (ch + 4));
    int b[4] = {0, 0, 0, 0};
    const int n = pop_biggest(fit, cw, ch, 32, work.data(), stack.data(), b);
    if (n >= 200)
    {
        for (; b[2] - b[0] > 4 && b[3] - b[1] > 4;)
        {
            int c[4] = {0, 0, 0, 0};
            for (int y = b[1]; y < b[3]; y++) { c[0] += fit[y * cw + b[0]] > 32; c[2] += fit[y * cw + b[2] - 1] > 32; }
            for (int x = b[0]; x < b[2]; x++) { c[1] += fit[b[1] * cw + x] > 32; c[3] += fit[(b[3] - 1) * cw + x] > 32; }
            const double w = b[2] - b[0], h = b[3] - b[1], q[4] = {c[0] / h, c[1] / w, c[2] / h, c[3] / w};
            int k = 0;
            for (int i = 1; i < 4; i++) if (q[i] < q[k]) k = i;
            if (q[k] >= 0.5) break;
            b[k] += k < 2 ? 1 : -1;
        }
        if (b[0] > 0 && b[2] < cw)
        {
            const int area = (b[2] - b[0]) * (b[3] - b[1]), rest = N - area;
            int in32 = 0, in50 = 0, o32 = 0, o12 = 0, o4 = 0;
            for (int y = 0; y < ch; y++)
                for (int x = 0; x < cw; x++)
                {
                    const int f = fit[y * cw + x];
                    if (x >= b[0] && x < b[2] && y >= b[1] && y < b[3]) { in32 += f > 32; in50 += f >= 50; }
                    else { o32 += f > 32; o12 += f > 12; o4 += f <= 4; }
                }
            if (in32 >= 180 && in32 * 100 >= area * 75 && in32 * 100 >= n * 65 && in50 * 2 > area && rest > 0 &&
                o32 * 100 <= rest * (coarse ? 6 : 5) && o12 * 1000 <= rest * (coarse ? 195 : 150) && o4 * 2 > rest)
            {
                // out again over lines where a quarter still does not fit (a panel over a dark place differs less there: old letters stayed
                // beside the box), one better line in between allowed; at most 12 cells a side
                for (int k = 0; k < 4; k++)
                    for (int out = 1, from = b[k]; out <= 2; out++)
                    {
                        const int at = k < 2 ? b[k] - out : b[k] + out - 1, end = k & 1 ? ch : cw;
                        if (at < 0 || at >= end || (k < 2 ? from - at : at + 1 - from) > 12) break;
                        int c = 0, len = 0;
                        if (k & 1) for (int x = b[0]; x < b[2]; x++, len++) c += fit[at * cw + x] > 16;
                        else for (int y = b[1]; y < b[3]; y++, len++) c += fit[y * cw + at] > 16;
                        if (c * 4 >= len) { b[k] = k < 2 ? at : at + 1; out = 0; }
                    }
                // the panel that stood there a moment ago, if it is about the same place: both (its old letters go too)
                if (st.left > 0)
                {
                    int u[4], m[4];
                    for (int i = 0; i < 4; i++) { u[i] = i < 2 ? (std::min)(b[i], st.box[i]) : (std::max)(b[i], st.box[i]); m[i] = i < 2 ? (std::max)(b[i], st.box[i]) : (std::min)(b[i], st.box[i]); }
                    const int both = (std::max)(0, m[2] - m[0]) * (std::max)(0, m[3] - m[1]), all = (u[2] - u[0]) * (u[3] - u[1]);
                    if (both * 10 >= all * 6) for (int i = 0; i < 4; i++) b[i] = u[i];
                }
                for (int i = 0; i < 4; i++) box[i] = st.box[i] = b[i];
                st.left = 90;
                return 1;
            }
        }
    }
    int still = 0;
    for (int i = 0; i < N; i++) still += same[i] < 4;
    if (still * 10 >= N * 8 && pop_biggest(fit, cw, ch, 24, work.data(), stack.data(), b) >= 60)
    {
        box[0] = cw; box[1] = ch; box[2] = box[3] = 0;
        for (int y = 0; y < ch; y++)
            for (int x = 0; x < cw; x++)
                if (fit[y * cw + x] > 24)
                {
                    if (x < box[0]) box[0] = x;
                    if (y < box[1]) box[1] = y;
                    if (x >= box[2]) box[2] = x + 1;
                    if (y >= box[3]) box[3] = y + 1;
                }
        return 1;
    }
    if (st.left > 0)
    {
        st.left--;
        const int *q = st.box, w = q[2] - q[0], h = q[3] - q[1];
        std::vector<unsigned char> in((size_t)w * h);
        int sum = 0, all = 0;
        for (int i = 0; i < N; i++) all += fit[i];
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) { const int at = (q[1] + y) * cw + q[0] + x; in[(size_t)y * w + x] = fit[at]; sum += fit[at]; }
        if (sum * 2 >= w * h * 19 && all - sum <= (N - w * h) * 8 && pop_biggest(in.data(), w, h, 20, work.data(), stack.data(), b) >= 16)
        {
            for (int i = 0; i < 4; i++) box[i] = q[i];
            return 1;
        }
    }
    return 0;
}
