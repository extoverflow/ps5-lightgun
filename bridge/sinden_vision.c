/*
 * ps5-lightgun - Sinden border tracking (see sinden_vision.h).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "sinden_vision.h"

#include <math.h>
#include <string.h>
#include <time.h>

/* stb_image v2.34 (https://github.com/nothings/stb @ 6b5799bae8a1, stb_image.h; public domain or MIT,
 * notice at the end of third_party/stb_image.h). JPEG only, from memory. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wunused-value"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_FAILURE_STRINGS
#include "third_party/stb_image.h"
#pragma GCC diagnostic pop

#define HW (SV_MAX_W / 2)
#define HH (SV_MAX_H / 2)
#define MAX_LABELS (HW * HH / 2 + 2)
#define MAX_PTS (2 * (HW + HH))

static uint8_t g_half[HW * HH];
static uint8_t g_mask[HW * HH];
static int32_t g_label[HW * HH];
static int32_t g_parent[MAX_LABELS];
static struct {
    int minx, maxx, miny, maxy, count;
} g_comp[MAX_LABELS];
static int g_hw, g_hh;

typedef struct {
    float x, y;
} Pt;

static unsigned now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned)(ts.tv_sec * 1000000u + (unsigned)(ts.tv_nsec / 1000));
}

void sv_default_config(SvConfig *c)
{
    c->flip = 0;
    c->min_threshold = 40;
    c->rel_threshold = 0.5f;
    c->k1 = SV_DEFAULT_K1;
    c->aim_dx = c->aim_dy = 0;
}

const uint8_t *sv_debug_mask(int *w, int *h)
{
    *w = g_hw;
    *h = g_hh;
    return g_mask;
}

static int32_t find_root(int32_t a)
{
    while (g_parent[a] != a) {
        g_parent[a] = g_parent[g_parent[a]];
        a = g_parent[a];
    }
    return a;
}

static void unite(int32_t a, int32_t b)
{
    a = find_root(a);
    b = find_root(b);
    if (a < b)
        g_parent[b] = a;
    else if (b < a)
        g_parent[a] = b;
}

/* Two-pass 8-connected labelling of g_mask (value 1). Returns the number of labels (1..n), 0 = background. */
static int label_components(int w, int h)
{
    int next = 1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int i = y * w + x;
            if (!g_mask[i]) {
                g_label[i] = 0;
                continue;
            }
            int32_t n[4] = {0, 0, 0, 0};
            if (x > 0)
                n[0] = g_label[i - 1];
            if (y > 0) {
                n[1] = g_label[i - w];
                if (x > 0)
                    n[2] = g_label[i - w - 1];
                if (x + 1 < w)
                    n[3] = g_label[i - w + 1];
            }
            int32_t l = 0;
            for (int k = 0; k < 4; k++)
                if (n[k] && (!l || n[k] < l))
                    l = n[k];
            if (!l) {
                if (next >= MAX_LABELS - 1) {
                    g_label[i] = 0;
                    continue;
                }
                l = next;
                g_parent[next] = next;
                next++;
            } else
                for (int k = 0; k < 4; k++)
                    if (n[k] && n[k] != l)
                        unite(l, n[k]);
            g_label[i] = l;
        }
    for (int l = 1; l < next; l++) {
        g_comp[l].minx = g_comp[l].miny = 1 << 30;
        g_comp[l].maxx = g_comp[l].maxy = -1;
        g_comp[l].count = 0;
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int i = y * w + x;
            if (!g_label[i])
                continue;
            int32_t r = find_root(g_label[i]);
            g_label[i] = r;
            if (x < g_comp[r].minx)
                g_comp[r].minx = x;
            if (x > g_comp[r].maxx)
                g_comp[r].maxx = x;
            if (y < g_comp[r].miny)
                g_comp[r].miny = y;
            if (y > g_comp[r].maxy)
                g_comp[r].maxy = y;
            g_comp[r].count++;
        }
    return next - 1;
}

/* Sub-pixel position where the full-resolution luma crosses t, searching from 'out' (outside the ring,
 * dark) towards 'in' (inside the band, bright) along a row (horizontal) or column (vertical). */
static float crossing(const uint8_t *g, int w, int h, int fixed, int out, int in, int horizontal, int t)
{
    int step = in > out ? 1 : -1;
    int prev = -1;
    float prev_v = 0;
    for (int p = out; p != in + step; p += step) {
        if (p < 0 || (horizontal && p >= w) || (!horizontal && p >= h))
            continue;
        int v = horizontal ? g[fixed * w + p] : g[p * w + fixed];
        if (v >= t) {
            if (prev < 0)
                return (float)p;
            float f = (t - prev_v) / (float)(v - prev_v); /* 0..1 from prev towards p */
            return (float)prev + f * (float)step;
        }
        prev = p;
        prev_v = (float)v;
    }
    return (float)in;
}

/* Total-least-squares line through pts: point (cx, cy), unit direction (dx, dy). Returns the RMS distance. */
static float fit_line(const Pt *p, int n, float *cx, float *cy, float *dx, float *dy)
{
    double sx = 0, sy = 0;
    for (int i = 0; i < n; i++) {
        sx += p[i].x;
        sy += p[i].y;
    }
    double mx = sx / n, my = sy / n, sxx = 0, syy = 0, sxy = 0;
    for (int i = 0; i < n; i++) {
        double ax = p[i].x - mx, ay = p[i].y - my;
        sxx += ax * ax;
        syy += ay * ay;
        sxy += ax * ay;
    }
    double ang = 0.5 * atan2(2 * sxy, sxx - syy);
    *cx = (float)mx;
    *cy = (float)my;
    *dx = (float)cos(ang);
    *dy = (float)sin(ang);
    double e = 0;
    for (int i = 0; i < n; i++) {
        double d = (p[i].x - mx) * (-*dy) + (p[i].y - my) * (*dx);
        e += d * d;
    }
    return (float)sqrt(e / n);
}

/* RANSAC: the line through two sample points with the most points within 1.5 px, then a least-squares fit
 * on those inliers and one more inlier pass. Something bright touching the ring (a lamp, a window) adds a
 * block of stray points to one side; the plain fit was dragged by it (2026-12-03 console run). Returns the
 * RMS, or -1 if fewer than 8 points or inliers. */
static float robust_line(Pt *p, int n, float *cx, float *cy, float *dx, float *dy, int *used)
{
    if (n < 8)
        return -1;
    unsigned seed = 0x2545F491u ^ (unsigned)n;
    int best_in = -1;
    float bx = 0, by = 0, bdx = 1, bdy = 0;
    for (int it = 0; it < 48; it++) {
        seed = seed * 1664525u + 1013904223u;
        int a = (int)((seed >> 8) % (unsigned)n);
        seed = seed * 1664525u + 1013904223u;
        int b = (int)((seed >> 8) % (unsigned)n);
        float ldx = p[b].x - p[a].x, ldy = p[b].y - p[a].y, len = sqrtf(ldx * ldx + ldy * ldy);
        if (len < 8.0f)
            continue;
        ldx /= len;
        ldy /= len;
        int in = 0;
        for (int i = 0; i < n; i++)
            if (fabsf((p[i].x - p[a].x) * (-ldy) + (p[i].y - p[a].y) * ldx) <= 1.5f)
                in++;
        if (in > best_in) {
            best_in = in;
            bx = p[a].x;
            by = p[a].y;
            bdx = ldx;
            bdy = ldy;
        }
    }
    if (best_in < 8)
        return -1;
    *cx = bx;
    *cy = by;
    *dx = bdx;
    *dy = bdy;
    int m = 0;
    for (int pass = 0; pass < 2; pass++) {
        m = 0;
        for (int i = 0; i < n; i++) {
            float d = fabsf((p[i].x - *cx) * (-*dy) + (p[i].y - *cy) * (*dx));
            if (d <= (pass ? 1.0f : 1.5f))
                p[m++] = p[i];
        }
        if (m < 8)
            return -1;
        fit_line(p, m, cx, cy, dx, dy);
        n = m;
    }
    *used = m;
    return fit_line(p, m, cx, cy, dx, dy);
}

static int intersect(const float a[4], const float b[4], float *x, float *y)
{
    /* a, b = {cx, cy, dx, dy} */
    float den = a[2] * b[3] - a[3] * b[2];
    if (fabsf(den) < 1e-6f)
        return 0;
    float t = ((b[0] - a[0]) * b[3] - (b[1] - a[1]) * b[2]) / den;
    *x = a[0] + t * a[2];
    *y = a[1] + t * a[3];
    return 1;
}

/* Homography taking src[i] to dst[i] (4 points), row-major 3x3 with hm[8] = 1. Returns 0 if degenerate. */
static int homography(const float src[4][2], const float dst[4][2], double hm[9])
{
    double A[8][9];
    for (int i = 0; i < 4; i++) {
        double x = src[i][0], y = src[i][1], X = dst[i][0], Y = dst[i][1];
        double r0[9] = {x, y, 1, 0, 0, 0, -x * X, -y * X, X};
        double r1[9] = {0, 0, 0, x, y, 1, -x * Y, -y * Y, Y};
        memcpy(A[2 * i], r0, sizeof(r0));
        memcpy(A[2 * i + 1], r1, sizeof(r1));
    }
    for (int col = 0; col < 8; col++) {
        int piv = col;
        for (int r = col + 1; r < 8; r++)
            if (fabs(A[r][col]) > fabs(A[piv][col]))
                piv = r;
        if (fabs(A[piv][col]) < 1e-12)
            return 0;
        if (piv != col)
            for (int k = 0; k < 9; k++) {
                double t = A[col][k];
                A[col][k] = A[piv][k];
                A[piv][k] = t;
            }
        for (int r = 0; r < 8; r++) {
            if (r == col)
                continue;
            double f = A[r][col] / A[col][col];
            for (int k = col; k < 9; k++)
                A[r][k] -= f * A[col][k];
        }
    }
    for (int i = 0; i < 8; i++)
        hm[i] = A[i][8] / A[i][i];
    hm[8] = 1;
    return 1;
}

static int apply_h(const double hm[9], float px, float py, float *u, float *v)
{
    double w = hm[6] * px + hm[7] * py + hm[8];
    if (fabs(w) < 1e-12)
        return 0;
    *u = (float)((hm[0] * px + hm[1] * py + hm[2]) / w);
    *v = (float)((hm[3] * px + hm[4] * py + hm[5]) / w);
    return 1;
}

static const float k_unit[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};

/* Image point -> screen (unit square across the outer border corners TL, TR, BR, BL). */
static int map_point(const float c[4][2], float px, float py, float *u, float *v)
{
    double hm[9];
    return homography(c, k_unit, hm) && apply_h(hm, px, py, u, v);
}

int sv_screen_to_image(const float c[4][2], float u, float v, float *x, float *y)
{
    double hm[9];
    return homography(k_unit, c, hm) && apply_h(hm, u, v, x, y);
}

static int fail(SvResult *r, const char *why)
{
    r->ok = 0;
    r->why = why;
    return 0;
}

int sv_find(const SvConfig *c, const uint8_t *g, int w, int h, SvResult *r)
{
    unsigned t0 = now_us();
    memset(r, 0, sizeof(*r));
    r->img_w = w;
    r->img_h = h;
    if (w < 64 || h < 48 || w > SV_MAX_W || h > SV_MAX_H)
        return fail(r, "bad frame size");
    int hw = w / 2, hh = h / 2;
    g_hw = hw;
    g_hh = hh;

    /* half resolution and its histogram */
    unsigned hist[256] = {0};
    for (int y = 0; y < hh; y++)
        for (int x = 0; x < hw; x++) {
            const uint8_t *p = g + (2 * y) * w + 2 * x;
            int v = (p[0] + p[1] + p[w] + p[w + 1] + 2) >> 2;
            g_half[y * hw + x] = (uint8_t)v;
            hist[v]++;
        }
    unsigned want = (unsigned)(hw * hh) / 200, acc = 0; /* 99.5th percentile */
    int p995 = 255;
    for (; p995 > 0; p995--) {
        acc += hist[p995];
        if (acc >= want)
            break;
    }
    int t = (int)(c->rel_threshold * (float)p995);
    if (t < c->min_threshold)
        t = c->min_threshold;
    r->threshold = t;
    for (int i = 0; i < hw * hh; i++)
        g_mask[i] = g_half[i] >= t;

    /* the ring: a large bright component that covers little of its own bounding box */
    int n = label_components(hw, hh);
    int best = 0;
    long best_area = 0;
    for (int l = 1; l <= n; l++) {
        if (g_parent[l] != l || g_comp[l].count == 0)
            continue;
        int bw = g_comp[l].maxx - g_comp[l].minx + 1, bh = g_comp[l].maxy - g_comp[l].miny + 1;
        if (bw < hw / 6 || bh < hh / 6)
            continue;
        r->components++;
        long area = (long)bw * bh;
        if ((float)g_comp[l].count > 0.5f * (float)area)
            continue; /* solid: a lamp, a window, a bright picture */
        /* a ring has a dark hole: the bounding box centre must not be bright */
        int cxh = (g_comp[l].minx + g_comp[l].maxx) / 2, cyh = (g_comp[l].miny + g_comp[l].maxy) / 2;
        if (g_label[cyh * hw + cxh] == l)
            continue;
        if (area > best_area) {
            best_area = area;
            best = l;
        }
    }
    if (!best) {
        r->find_us = now_us() - t0;
        return fail(r, "no ring");
    }
    r->ring_pixels = g_comp[best].count;
    /* The whole ring must be in view: cut by the frame edge, the frame edge itself passes for a side and gives
     * a plausible but wrong aim (seen on the console: gun aimed past the TV's left side, right edge cut off). */
    if (g_comp[best].minx <= 0 || g_comp[best].miny <= 0 || g_comp[best].maxx >= hw - 1 || g_comp[best].maxy >= hh - 1) {
        r->find_us = now_us() - t0;
        r->off_screen = 1;
        return fail(r, "border not fully in view");
    }
    for (int i = 0; i < hw * hh; i++)
        if (g_label[i] == best)
            g_mask[i] = 2;

    /* outer boundary points, refined to sub-pixel on the full-resolution luma */
    static Pt rowL[HH], rowR[HH], colT[HW], colB[HW];
    int nL = 0, nR = 0, nT = 0, nB = 0;
    const int bx0 = g_comp[best].minx, bx1 = g_comp[best].maxx, by0 = g_comp[best].miny, by1 = g_comp[best].maxy;
    for (int y = by0; y <= by1; y++) {
        int xl = -1, xr = -1;
        for (int x = bx0; x <= bx1; x++)
            if (g_label[y * hw + x] == best) {
                xl = x;
                break;
            }
        for (int x = bx1; x >= bx0; x--)
            if (g_label[y * hw + x] == best) {
                xr = x;
                break;
            }
        if (xl < 0)
            continue;
        int fy = 2 * y;
        rowL[nL++] = (Pt){crossing(g, w, h, fy, 2 * xl - 4, 2 * xl + 3, 1, t), (float)fy};
        rowR[nR++] = (Pt){crossing(g, w, h, fy, 2 * xr + 5, 2 * xr - 2, 1, t), (float)fy};
    }
    for (int x = bx0; x <= bx1; x++) {
        int yt = -1, yb = -1;
        for (int y = by0; y <= by1; y++)
            if (g_label[y * hw + x] == best) {
                yt = y;
                break;
            }
        for (int y = by1; y >= by0; y--)
            if (g_label[y * hw + x] == best) {
                yb = y;
                break;
            }
        if (yt < 0)
            continue;
        int fx = 2 * x;
        colT[nT++] = (Pt){(float)fx, crossing(g, w, h, fx, 2 * yt - 4, 2 * yt + 3, 0, t)};
        colB[nB++] = (Pt){(float)fx, crossing(g, w, h, fx, 2 * yb + 5, 2 * yb - 2, 0, t)};
    }

    /* lens: undistort every boundary point (the image centre maps to itself) */
    if (c->k1 != 0.0f) {
        const float ccx = 0.5f * (float)(w - 1), ccy = 0.5f * (float)(h - 1), s2 = 1.0f / (ccx * ccx);
        Pt *all[4] = {rowL, rowR, colT, colB};
        const int cnt[4] = {nL, nR, nT, nB};
        for (int k = 0; k < 4; k++)
            for (int i = 0; i < cnt[k]; i++) {
                float dx = all[k][i].x - ccx, dy = all[k][i].y - ccy;
                float f = 1.0f + c->k1 * (dx * dx + dy * dy) * s2;
                if (f < 0.2f)
                    f = 0.2f;
                all[k][i].x = ccx + dx / f;
                all[k][i].y = ccy + dy / f;
            }
    }

    /* rough corners: extremes along the diagonals over all outer points */
    Pt cTL = rowL[0], cTR = rowR[0], cBR = rowR[0], cBL = rowL[0];
    const Pt *sets[4] = {rowL, rowR, colT, colB};
    const int counts[4] = {nL, nR, nT, nB};
    for (int s = 0; s < 4; s++)
        for (int i = 0; i < counts[s]; i++) {
            Pt p = sets[s][i];
            if (p.x + p.y < cTL.x + cTL.y)
                cTL = p;
            if (p.x - p.y > cTR.x - cTR.y)
                cTR = p;
            if (p.x + p.y > cBR.x + cBR.y)
                cBR = p;
            if (p.x - p.y < cBL.x - cBL.y)
                cBL = p;
        }

    /* points of each side, away from the corners (12% of the side at each end) */
    static Pt side[4][MAX_PTS];
    int ns[4] = {0, 0, 0, 0};
    for (int i = 0; i < nT; i++) {
        float lo = cTL.x + 0.12f * (cTR.x - cTL.x), hi = cTR.x - 0.12f * (cTR.x - cTL.x);
        if (colT[i].x > lo && colT[i].x < hi)
            side[0][ns[0]++] = colT[i];
    }
    for (int i = 0; i < nR; i++) {
        float lo = cTR.y + 0.12f * (cBR.y - cTR.y), hi = cBR.y - 0.12f * (cBR.y - cTR.y);
        if (rowR[i].y > lo && rowR[i].y < hi)
            side[1][ns[1]++] = rowR[i];
    }
    for (int i = 0; i < nB; i++) {
        float lo = cBL.x + 0.12f * (cBR.x - cBL.x), hi = cBR.x - 0.12f * (cBR.x - cBL.x);
        if (colB[i].x > lo && colB[i].x < hi)
            side[2][ns[2]++] = colB[i];
    }
    for (int i = 0; i < nL; i++) {
        float lo = cTL.y + 0.12f * (cBL.y - cTL.y), hi = cBL.y - 0.12f * (cBL.y - cTL.y);
        if (rowL[i].y > lo && rowL[i].y < hi)
            side[3][ns[3]++] = rowL[i];
    }
    float line[4][4];
    for (int s = 0; s < 4; s++) {
        int used = 0;
        float e = robust_line(side[s], ns[s], &line[s][0], &line[s][1], &line[s][2], &line[s][3], &used);
        r->edge_points[s] = used;
        r->edge_rms[s] = e;
        if (e < 0) {
            r->find_us = now_us() - t0;
            return fail(r, "too few edge points");
        }
    }
    /* corners: TL = left x top, TR = top x right, BR = right x bottom, BL = bottom x left */
    float img[4][2];
    if (!intersect(line[3], line[0], &img[0][0], &img[0][1]) || !intersect(line[0], line[1], &img[1][0], &img[1][1]) ||
        !intersect(line[1], line[2], &img[2][0], &img[2][1]) || !intersect(line[2], line[3], &img[3][0], &img[3][1])) {
        r->find_us = now_us() - t0;
        return fail(r, "parallel edges");
    }
    /* convexity */
    for (int i = 0; i < 4; i++) {
        const float *a = img[i], *b = img[(i + 1) % 4], *d = img[(i + 2) % 4];
        float cr = (b[0] - a[0]) * (d[1] - b[1]) - (b[1] - a[1]) * (d[0] - b[0]);
        if (cr <= 0) {
            r->find_us = now_us() - t0;
            return fail(r, "not convex");
        }
    }
    /* screen corners: with the camera upside down the image is rotated 180 degrees */
    for (int i = 0; i < 4; i++) {
        int k = c->flip ? (i + 2) % 4 : i;
        r->corner[i][0] = img[k][0];
        r->corner[i][1] = img[k][1];
    }
    float u, v;
    if (!map_point(r->corner, 0.5f * (float)(w - 1) + c->aim_dx, 0.5f * (float)(h - 1) + c->aim_dy, &u, &v)) {
        r->find_us = now_us() - t0;
        return fail(r, "degenerate homography");
    }
    r->aim_x = u;
    r->aim_y = v;
    r->find_us = now_us() - t0;
    if (u < -0.5f || u > 1.5f || v < -0.5f || v > 1.5f)
        return fail(r, "aim far off screen");
    r->ok = 1;
    r->why = "ok";
    return 1;
}

int sv_process_jpeg(const SvConfig *c, const uint8_t *jpg, size_t len, SvResult *out, uint8_t *gray_out)
{
    unsigned t0 = now_us();
    int w = 0, h = 0, n = 0;
    uint8_t *img = stbi_load_from_memory(jpg, (int)len, &w, &h, &n, 1);
    unsigned dec = now_us() - t0;
    if (!img) {
        memset(out, 0, sizeof(*out));
        out->decode_us = dec;
        return fail(out, "JPEG decode failed");
    }
    int ok = 0;
    if (w <= SV_MAX_W && h <= SV_MAX_H) {
        if (gray_out)
            memcpy(gray_out, img, (size_t)w * (size_t)h);
        ok = sv_find(c, img, w, h, out);
    } else {
        memset(out, 0, sizeof(*out));
        fail(out, "frame too large");
    }
    out->decode_us = dec;
    stbi_image_free(img);
    return ok;
}
