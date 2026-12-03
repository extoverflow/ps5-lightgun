/*
 * Host test of sinden_vision: synthetic camera views of the drawn border with a known pose, and real
 * frames given on the command line (JPEG files from the console).
 *   build/test_vision [frame.jpg ...]     writes build/vision-*.pgm debug images
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../sinden_vision.h"

#define W 640
#define H 480

/* homography solving src[i] -> dst[i], 4 points; hm row-major 3x3 */
static void homography(const double src[4][2], const double dst[4][2], double hm[9])
{
    double A[8][9];
    for (int i = 0; i < 4; i++) {
        double x = src[i][0], y = src[i][1], X = dst[i][0], Y = dst[i][1];
        double r0[9] = {x, y, 1, 0, 0, 0, -x * X, -y * X, X};
        double r1[9] = {0, 0, 0, x, y, 1, -x * Y, -y * Y, Y};
        memcpy(A[2 * i], r0, sizeof(r0));
        memcpy(A[2 * i + 1], r1, sizeof(r1));
    }
    for (int c = 0; c < 8; c++) {
        int p = c;
        for (int r = c + 1; r < 8; r++)
            if (fabs(A[r][c]) > fabs(A[p][c]))
                p = r;
        for (int k = 0; k < 9; k++) {
            double t = A[c][k];
            A[c][k] = A[p][k];
            A[p][k] = t;
        }
        for (int r = 0; r < 8; r++)
            if (r != c) {
                double f = A[r][c] / A[c][c];
                for (int k = c; k < 9; k++)
                    A[r][k] -= f * A[c][k];
            }
    }
    for (int i = 0; i < 8; i++)
        hm[i] = A[i][8] / A[i][i];
    hm[8] = 1;
}

static void apply(const double hm[9], double x, double y, double *u, double *v)
{
    double w = hm[6] * x + hm[7] * y + hm[8];
    *u = (hm[0] * x + hm[1] * y + hm[2]) / w;
    *v = (hm[3] * x + hm[4] * y + hm[5]) / w;
}

static unsigned rng = 12345;
static int noise(int amp)
{
    rng = rng * 1103515245u + 12345u;
    return (int)((rng >> 16) % (unsigned)(2 * amp + 1)) - amp;
}

static void write_pgm(const char *path, const uint8_t *g, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fprintf(f, "P5 %d %d 255\n", w, h);
    fwrite(g, 1, (size_t)w * (size_t)h, f);
    fclose(f);
}

/* debug image: the frame, the chosen ring brightened, corners and aim marked */
static void write_debug(const char *path, const uint8_t *g, int w, int h, const SvResult *r)
{
    static uint8_t o[W * H];
    int mw, mh;
    const uint8_t *m = sv_debug_mask(&mw, &mh);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int v = g[y * w + x] / 2;
            if (mw && m[(y / 2) * mw + x / 2] == 2)
                v = 160 + v / 2;
            o[y * w + x] = (uint8_t)v;
        }
    if (r->ok)
        for (int i = 0; i < 4; i++)
            for (int d = -4; d <= 4; d++) {
                int cx = (int)lrintf(r->corner[i][0]), cy = (int)lrintf(r->corner[i][1]);
                if (cx + d >= 0 && cx + d < w && cy >= 0 && cy < h)
                    o[cy * w + cx + d] = 255;
                if (cy + d >= 0 && cy + d < h && cx >= 0 && cx < w)
                    o[(cy + d) * w + cx] = 255;
            }
    for (int d = -6; d <= 6; d++) { /* image centre */
        o[(h / 2) * w + w / 2 + d] = 255;
        o[(h / 2 + d) * w + w / 2] = 255;
    }
    write_pgm(path, o, w, h);
}

typedef struct {
    const char *name;
    double c[4][2]; /* screen TL, TR, BR, BL in the image */
    int flip;
} Pose;

/* Renders the camera view: dark room, a lamp, the screen with the white border, black gap and bright
 * content. Optionally rotated 180 degrees (camera upside down). */
static void render(const Pose *p, uint8_t *img)
{
    static const double unit[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    double hm[9];
    homography(p->c, unit, hm);
    const double aspect = 16.0 / 9.0;
    const double bw_v = SV_BORDER_WHITE, bw_u = SV_BORDER_WHITE / aspect;
    const double gp_v = SV_BORDER_WHITE + SV_BORDER_GAP, gp_u = gp_v / aspect;
    static float acc[H][W];
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            /* 4x supersampling for anti-aliased edges */
            float s = 0;
            for (int sy = 0; sy < 2; sy++)
                for (int sx = 0; sx < 2; sx++) {
                    double u, v, px = x + 0.25 + 0.5 * sx, py = y + 0.25 + 0.5 * sy;
                    apply(hm, px, py, &u, &v);
                    float val = 18;
                    double dl = (px - 60) * (px - 60) + (py - 40) * (py - 40);
                    if (dl < 14 * 14)
                        val = 250; /* ceiling lamp */
                    if (u >= 0 && u <= 1 && v >= 0 && v <= 1) {
                        if (u < bw_u || u > 1 - bw_u || v < bw_v || v > 1 - bw_v)
                            val = 225;
                        else if (u < gp_u || u > 1 - gp_u || v < gp_v || v > 1 - gp_v)
                            val = 20;
                        else {
                            val = 45;
                            /* menu text and a white HUD bar just inside the gap */
                            if ((v > 0.30 && v < 0.36 && u > 0.35 && u < 0.65) ||
                                (v > 0.45 && v < 0.50 && u > 0.40 && u < 0.60) || (v > gp_v && v < gp_v + 0.04 && u > 0.1 && u < 0.4))
                                val = 230;
                        }
                    }
                    s += val;
                }
            acc[y][x] = s / 4;
        }
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            /* slight blur: 3x3 average */
            float s = 0;
            int n = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    int yy = y + dy, xx = x + dx;
                    if (yy >= 0 && yy < H && xx >= 0 && xx < W) {
                        s += acc[yy][xx];
                        n++;
                    }
                }
            int v = (int)(s / n) + noise(4);
            v = v < 0 ? 0 : v > 255 ? 255 : v;
            int ox = p->flip ? W - 1 - x : x, oy = p->flip ? H - 1 - y : y;
            img[oy * W + ox] = (uint8_t)v;
        }
}

static int run_pose(const Pose *p)
{
    static uint8_t img[W * H];
    render(p, img);
    static const double unit[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    double hm[9], eu, ev;
    homography(p->c, unit, hm);
    /* the image centre of the camera; with flip the rendered image is rotated, the camera's centre is the same */
    /* render coordinates: pixel i covers [i, i+1], so the image centre (index 319.5) is at 320 */
    apply(hm, W / 2.0, H / 2.0, &eu, &ev);
    SvConfig cfg;
    sv_default_config(&cfg);
    cfg.flip = p->flip;
    cfg.k1 = 0; /* the renderer has no lens distortion */
    SvResult r;
    sv_find(&cfg, img, W, H, &r);
    char path[96];
    snprintf(path, sizeof(path), "build/vision-%s.pgm", p->name);
    write_debug(path, img, W, H, &r);
    double err = r.ok ? hypot(r.aim_x - eu, (r.aim_y - ev) * 9.0 / 16.0) : 1;
    int pass = r.ok && err < 0.004; /* 0.4 % of the screen width */
    printf("%-10s %s  aim %.4f %.4f  want %.4f %.4f  err %.2f%%  t %d  rms %.2f %.2f %.2f %.2f  %u us  %s\n", p->name,
           pass ? "PASS" : "FAIL", r.aim_x, r.aim_y, eu, ev, err * 100, r.threshold, r.edge_rms[0], r.edge_rms[1],
           r.edge_rms[2], r.edge_rms[3], r.find_us, r.why);
    return pass;
}

int main(int argc, char **argv)
{
    static const Pose poses[] = {
        {"centre", {{170, 150}, {470, 150}, {470, 319}, {170, 319}}, 0},
        {"offset", {{40, 60}, {380, 70}, {378, 262}, {42, 255}}, 0},
        {"keystone", {{150, 120}, {500, 140}, {490, 340}, {160, 370}}, 0},
        {"rolled", {{190, 110}, {480, 160}, {450, 330}, {160, 280}}, 0},
        {"far", {{250, 190}, {390, 190}, {390, 269}, {250, 269}}, 0},
        {"near", {{20, 70}, {620, 60}, {625, 400}, {15, 405}}, 0},
        {"flipped", {{120, 130}, {420, 140}, {415, 310}, {125, 305}}, 1},
    };
    int fails = 0;
    for (size_t i = 0; i < sizeof(poses) / sizeof(poses[0]); i++)
        fails += !run_pose(&poses[i]);

    /* calibration math: a target seen through sv_screen_to_image, used as the aim offset, must come back as
     * the aim at that target */
    {
        static uint8_t img[W * H];
        render(&poses[2], img);
        SvConfig cfg;
        sv_default_config(&cfg);
        cfg.k1 = 0;
        SvResult r;
        sv_find(&cfg, img, W, H, &r);
        float x = 0, y = 0;
        int ok = r.ok && sv_screen_to_image(r.corner, 0.9f, 0.1f, &x, &y);
        cfg.aim_dx = x - 0.5f * (W - 1);
        cfg.aim_dy = y - 0.5f * (H - 1);
        SvResult r2;
        sv_find(&cfg, img, W, H, &r2);
        int pass = ok && r2.ok && fabsf(r2.aim_x - 0.9f) < 1e-3f && fabsf(r2.aim_y - 0.1f) < 1e-3f;
        printf("calib      %s  target 0.9 0.1 -> offset %.1f %.1f px -> aim %.4f %.4f\n", pass ? "PASS" : "FAIL",
               cfg.aim_dx, cfg.aim_dy, r2.aim_x, r2.aim_y);
        fails += !pass;
    }

    /* lens fit: the k1 that makes the real frames' border edges straightest (mean side RMS) */
    if (argc > 1) {
        static uint8_t gray[8][SV_MAX_W * SV_MAX_H];
        int gw[8], gh[8], ng = 0;
        for (int a = 1; a < argc && ng < 8; a++) {
            FILE *f = fopen(argv[a], "rb");
            if (!f)
                continue;
            static uint8_t buf[1 << 20];
            size_t n = fread(buf, 1, sizeof(buf), f);
            fclose(f);
            SvConfig cfg;
            sv_default_config(&cfg);
            SvResult r;
            if (sv_process_jpeg(&cfg, buf, n, &r, gray[ng])) {
                gw[ng] = r.img_w;
                gh[ng] = r.img_h;
                ng++;
            }
        }
        float best_k = 0, best_e = 1e9f;
        for (int ki = -60; ki <= 20 && ng; ki++) {
            SvConfig cfg;
            sv_default_config(&cfg);
            cfg.k1 = (float)ki / 100.0f;
            float e = 0;
            int cnt = 0;
            for (int i = 0; i < ng; i++) {
                SvResult r;
                if (!sv_find(&cfg, gray[i], gw[i], gh[i], &r)) {
                    e += 100;
                    continue;
                }
                for (int k = 0; k < 4; k++) {
                    e += r.edge_rms[k];
                    cnt++;
                }
            }
            e /= cnt ? (float)cnt : 1.0f;
            if (e < best_e) {
                best_e = e;
                best_k = cfg.k1;
            }
            if (ki % 10 == 0)
                printf("lens: k1 %+.2f  mean side rms %.3f px\n", cfg.k1, e);
        }
        printf("lens: best k1 %+.2f  mean side rms %.3f px over %d frames\n", best_k, best_e, ng);
    }

    /* real frames: report only (a frame without a border must say so, not invent one) */
    for (int a = 1; a < argc; a++) {
        FILE *f = fopen(argv[a], "rb");
        if (!f) {
            printf("%s: cannot open\n", argv[a]);
            continue;
        }
        static uint8_t buf[1 << 20];
        size_t n = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        static uint8_t gray[SV_MAX_W * SV_MAX_H];
        SvConfig cfg;
        sv_default_config(&cfg);
        SvResult r;
        sv_process_jpeg(&cfg, buf, n, &r, gray);
        printf("%s: %s  aim %.4f %.4f  t %d  comps %d  ring %d  decode %u us  find %u us\n", argv[a], r.why, r.aim_x,
               r.aim_y, r.threshold, r.components, r.ring_pixels, r.decode_us, r.find_us);
        char path[96];
        snprintf(path, sizeof(path), "build/vision-real-%d.pgm", a);
        if (r.img_w)
            write_debug(path, gray, r.img_w, r.img_h, &r);
    }
    printf("%s (%d synthetic failures)\n", fails ? "FAILED" : "all synthetic poses passed", fails);
    return fails != 0;
}
