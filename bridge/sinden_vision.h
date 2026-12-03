/*
 * ps5-lightgun - Sinden border tracking: camera frame -> where on the screen the gun points.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The title draws a white border at the very edge of the screen with a black gap inside it
 * (sv_border_* below). The camera sees that border as a bright quadrilateral ring; its outer
 * edge is the screen's edge. Four fitted edge lines give four corners, a homography maps the
 * camera image onto the screen, and the image centre (the gun's line of sight, before
 * calibration) lands at the aim point. Plain C, no allocation after sv_init, host-testable.
 *
 * The approach (ring of a drawn border, edge lines rather than corners, homography) follows the
 * notes of sindenrs (https://github.com/schlarpc/sindenrs @ 9c287a7, MIT, docs/notes.md); the code
 * here is our own and simpler: it needs all four sides in view.
 */
#ifndef SINDEN_VISION_H
#define SINDEN_VISION_H

#include <stddef.h>
#include <stdint.h>

#define SV_DEFAULT_K1 (-0.19f) /* fitted on 4 frames from a Sinden camera 16d0:1098 */
#define SV_MAX_W 640
#define SV_MAX_H 480

/* Border the title draws, as fractions of the screen height (the same on all four sides in pixels). */
#define SV_BORDER_WHITE 0.030f /* white band at the screen edge */
#define SV_BORDER_GAP 0.015f   /* black band inside it, keeps game content from touching the ring */

typedef struct {
    int flip;          /* 1: the camera is mounted upside down (rotate the image 180 degrees) */
    int min_threshold; /* luma floor for "bright" (0..255), default 40 */
    float rel_threshold; /* threshold = max(min_threshold, rel_threshold * 99.5th percentile), default 0.5 */
    float k1;          /* lens: division model p_u = c + (p_d - c) / (1 + k1 r^2), r in units of half the
                        * image width; negative = barrel. Default fitted to that camera (SV_DEFAULT_K1). */
    float aim_dx, aim_dy; /* calibration: the gun's line of sight in the (undistorted) image, relative to the
                           * image centre, in pixels. 0, 0 = the camera's own axis. */
} SvConfig;

typedef struct {
    int ok;               /* border found and the aim is valid */
    int off_screen;       /* the border is cut by the frame edge: the gun points beside or near the screen edge */
    const char *why;      /* reason when !ok */
    float corner[4][2];   /* outer border corners in image pixels: screen TL, TR, BR, BL */
    float aim_x, aim_y;   /* screen position of the image centre, 0..1 across the outer border */
    int threshold;        /* luma threshold used */
    int components;       /* bright components considered */
    int ring_pixels;      /* pixels of the chosen ring (half resolution) */
    int edge_points[4];   /* boundary points used per side: top, right, bottom, left */
    float edge_rms[4];    /* line-fit residual per side, image pixels */
    int img_w, img_h;     /* decoded frame size */
    unsigned decode_us, find_us;
} SvResult;

void sv_default_config(SvConfig *c);

/* Decodes one MJPEG frame (luma only is used) and tracks the border. Returns out->ok.
 * gray_out, if not NULL, receives the decoded w*h luma (at most SV_MAX_W*SV_MAX_H bytes). */
int sv_process_jpeg(const SvConfig *c, const uint8_t *jpg, size_t len, SvResult *out, uint8_t *gray_out);

/* Tracks the border in a luma image (w <= SV_MAX_W, h <= SV_MAX_H). Returns out->ok. */
int sv_find(const SvConfig *c, const uint8_t *gray, int w, int h, SvResult *out);

/* Where a screen point (u, v in 0..1 of the outer border) lies in the undistorted image of a frame whose corners
 * are c (SvResult.corner). Returns 1 on success. Calibration uses it: the target the player shot, seen from the
 * camera, gives the offset of the line of sight from the image centre. */
int sv_screen_to_image(const float c[4][2], float u, float v, float *x, float *y);

/* Half-resolution mask of the last sv_find (1 = bright, 2 = chosen ring), for debugging. */
const uint8_t *sv_debug_mask(int *w, int *h);

#endif
