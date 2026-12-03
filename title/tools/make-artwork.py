#!/usr/bin/env python3
# ps5-lightgun - draws Reaper Range's home screen art: sce_sys/icon0.png, pic0.dds, pic1.dds.
# SPDX-License-Identifier: GPL-3.0-or-later
#
#   python3 title/tools/make-artwork.py [--out DIR] [--preview DIR]     (needs numpy, Pillow, DejaVu Sans Bold)
#
# Everything is drawn here: a scythe emblem (a crescent blade on a straight snath) glowing ember-red on a dark
# gradient, with the name and the description. The PS5 shows no description for a homebrew title (that is
# online catalog metadata), so the art carries it. pic0.dds is the selection background (the system writes the
# title name over it, so it has no text), pic1.dds the launch background. Both are 3840x2160 BC7_UNORM DX10 DDS
# files, the format tools/validate-assets.sh asks for; the BC7 encoder below writes mode 6 blocks only (one
# colour line per 4x4 block, 4-bit indices), which suits this art. --preview also writes PNGs of all three
# (and of the BC7 result as decoded by Pillow) for a look.
import argparse
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parent.parent
SCE = ROOT / "sce_sys"

NAME = ("REAPER", "RANGE")
DESCRIPTION = "LIGHTGUN TEST RANGE"
SANS_BOLD = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"  # DejaVu fonts: free licence (Bitstream Vera)

EMBER = np.array([255, 70, 40], np.float32)
GOLD_TOP = np.array([255, 214, 140], np.float32)
GOLD_BOTTOM = np.array([214, 92, 40], np.float32)
STEEL = np.array([206, 212, 226], np.float32)
WHITE = (245, 240, 232)
ORANGE = (255, 120, 80)
DIM = (170, 140, 132)


def gradient_bg(w, h, glow_xy, glow_r):
    """Near-black blue-violet, a warm ember glow around glow_xy (fractions of the size)."""
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    top, bottom = np.array([10, 9, 20], np.float32), np.array([4, 4, 8], np.float32)
    t = (yy / h)[..., None]
    img = top * (1 - t) + bottom * t
    d2 = ((xx - glow_xy[0] * w) ** 2 + (yy - glow_xy[1] * h) ** 2) / (glow_r * max(w, h)) ** 2
    img += (np.exp(-d2) * 0.42)[..., None] * EMBER
    img += (np.exp(-d2 * 6) * 0.18)[..., None] * np.array([255, 160, 90], np.float32)
    return img


def scythe_alpha(size, ss=3):
    """Coverage (0..1) of blade and snath in a size x size square, and each pixel's height (0 top .. 1 bottom)."""
    n = size * ss
    v = (np.arange(n, dtype=np.float32) + 0.5) / n * 2 - 1  # -1..1
    x, y = np.meshgrid(v, v)
    # blade: inside circle A, outside circle B (offset down-right) = a crescent; keep its upper part
    in_a = x * x + (y + 0.05) ** 2 < 0.62 ** 2
    out_b = (x - 0.16) ** 2 + (y - 0.13) ** 2 > 0.60 ** 2
    blade = in_a & out_b & (y < 0.12) & (x < 0.44)
    # snath: a bar from the blade's root (top right) down to the bottom left, with a grip
    p0, p1 = np.array([0.40, -0.52]), np.array([-0.30, 0.86])
    d = p1 - p0
    t = np.clip(((x - p0[0]) * d[0] + (y - p0[1]) * d[1]) / (d @ d), 0, 1)
    dist = np.hypot(x - (p0[0] + t * d[0]), y - (p0[1] + t * d[1]))
    snath = dist < 0.035
    grip = (np.hypot(x - (p0[0] + 0.62 * d[0]), y - (p0[1] + 0.62 * d[1])) < 0.11) & (dist < 0.058)

    def down(m):
        return m.reshape(size, ss, size, ss).mean(axis=(1, 3)).astype(np.float32)

    return down(blade), down(snath | grip), (down(y) + 1) / 2


def paste_scythe(img, cx, cy, size):
    """Draws the emblem centred on (cx, cy) into img (HxWx3 float), with its ember halo."""
    blade, snath, yfrac = scythe_alpha(size)
    x0, y0 = int(cx - size / 2), int(cy - size / 2)
    region = img[y0:y0 + size, x0:x0 + size]
    halo = np.asarray(Image.fromarray(((blade + snath * 0.5).clip(0, 1) * 255).astype(np.uint8))
                      .filter(ImageFilter.GaussianBlur(size * 0.045)), np.float32) / 255
    region += (halo * 0.55)[..., None] * EMBER
    f = (yfrac[..., None] * 1.6).clip(0, 1)
    gold = GOLD_TOP * (1 - f) + GOLD_BOTTOM * f
    region[:] = region * (1 - snath[..., None]) + STEEL * snath[..., None]
    region[:] = region * (1 - blade[..., None]) + gold * blade[..., None]


def spaced_text(d, x, y, s, size, colour, spacing, centred=True):
    try:
        font = ImageFont.truetype(SANS_BOLD, size)
    except OSError:
        sys.exit(f"make-artwork: needs {SANS_BOLD} (fonts-dejavu-core)")
    widths = [d.textlength(ch, font=font) for ch in s]
    total = sum(widths) + spacing * (len(s) - 1)
    x = x - total / 2 if centred else x
    for ch, wch in zip(s, widths):
        d.text((x, y), ch, font=font, fill=colour)
        x += wch + spacing


def to_image(arr):
    return Image.fromarray(arr.clip(0, 255).astype(np.uint8))


def icon(w, h):
    img = gradient_bg(w, h, (0.5, 0.33), 0.40)
    paste_scythe(img, w * 0.5, h * 0.34, int(w * 0.58))
    im = to_image(img)
    d = ImageDraw.Draw(im)
    spaced_text(d, w / 2, h * 0.655, NAME[0], int(h * 0.105), WHITE, w * 0.022)
    spaced_text(d, w / 2, h * 0.79, NAME[1], int(h * 0.062), ORANGE, w * 0.05)
    spaced_text(d, w / 2, h * 0.895, DESCRIPTION, int(h * 0.034), DIM, w * 0.006)
    return im


def scene(w, h, with_title):
    img = gradient_bg(w, h, (0.72, 0.47), 0.36)
    paste_scythe(img, w * 0.72, h * 0.48, int(h * 0.82))
    im = to_image(img)
    if with_title:
        d = ImageDraw.Draw(im)
        x = w * 0.075
        spaced_text(d, x, h * 0.34, NAME[0], int(h * 0.15), WHITE, w * 0.012, False)
        spaced_text(d, x + h * 0.008, h * 0.535, NAME[1], int(h * 0.075), ORANGE, w * 0.03, False)
        spaced_text(d, x + h * 0.008, h * 0.65, DESCRIPTION, int(h * 0.032), DIM, w * 0.004, False)
    return im


def supersampled(draw_fn, w, h, k):
    big = draw_fn(w * k, h * k)
    return big.resize((w, h), Image.LANCZOS) if k > 1 else big


# --- BC7 (mode 6) ----------------------------------------------------------------------------------------------

WEIGHTS4 = np.array([0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64], np.int32)


def bc7_encode(rgb):
    """rgb: HxWx3 uint8, H and W multiples of 4. Returns the BC7 blocks (16 bytes each), opaque mode 6."""
    h, w, _ = rgb.shape
    blocks = rgb.reshape(h // 4, 4, w // 4, 4, 3).transpose(0, 2, 1, 3, 4).reshape(-1, 16, 3).astype(np.float32)
    out = np.empty((blocks.shape[0], 16), np.uint8)
    for start in range(0, blocks.shape[0], 32768):
        out[start:start + 32768] = _bc7_chunk(blocks[start:start + 32768])
    return out.tobytes()


def _bc7_chunk(px):
    n = px.shape[0]
    mean = px.mean(axis=1, keepdims=True)
    cen = px - mean
    cov = np.einsum("npi,npj->nij", cen, cen)
    axis = np.ones((n, 3), np.float32)
    for _ in range(8):  # power iteration for the main colour direction
        axis = np.einsum("nij,nj->ni", cov, axis)
        axis /= np.maximum(np.linalg.norm(axis, axis=1, keepdims=True), 1e-6)
    t = np.einsum("npi,ni->np", cen, axis)
    e0 = mean[:, 0] + t.min(axis=1)[:, None] * axis
    e1 = mean[:, 0] + t.max(axis=1)[:, None] * axis
    # endpoints are 7 bits per channel plus a shared low bit; the low bit is 1 so alpha is exactly 255
    q0 = np.clip(np.round((e0 - 1) / 2), 0, 127).astype(np.int32)
    q1 = np.clip(np.round((e1 - 1) / 2), 0, 127).astype(np.int32)
    c0, c1 = q0 * 2 + 1, q1 * 2 + 1
    pal = ((64 - WEIGHTS4)[None, :, None] * c0[:, None, :] + WEIGHTS4[None, :, None] * c1[:, None, :] + 32) >> 6
    err = ((px[:, :, None, :] - pal[:, None, :, :].astype(np.float32)) ** 2).sum(axis=3)
    idx = err.argmin(axis=2).astype(np.int32)
    flip = idx[:, 0] >= 8  # the anchor (pixel 0) index must have its top bit clear: swap the endpoints
    q0[flip], q1[flip] = q1[flip].copy(), q0[flip].copy()
    idx[flip] = 15 - idx[flip]
    # pack, least significant bit first: mode 6 = bit 6, R0 R1 G0 G1 B0 B1 A0 A1 (7 bits each), P0, P1, indices
    lo = np.zeros(n, np.uint64)
    hi = np.zeros(n, np.uint64)
    fields = [(np.full(n, 1 << 6), 7)]
    for ch in range(3):
        fields += [(q0[:, ch], 7), (q1[:, ch], 7)]
    fields += [(np.full(n, 127), 7), (np.full(n, 127), 7), (np.ones(n), 1), (np.ones(n), 1)]
    fields += [(idx[:, 0], 3)] + [(idx[:, i], 4) for i in range(1, 16)]
    pos = 0
    for value, bits in fields:
        v = value.astype(np.uint64)
        if pos < 64:
            lo |= (v << np.uint64(pos)) & np.uint64(0xFFFFFFFFFFFFFFFF)
            if pos + bits > 64:
                hi |= v >> np.uint64(64 - pos)
        else:
            hi |= v << np.uint64(pos - 64)
        pos += bits
    assert pos == 128
    return np.stack([lo, hi], axis=1).view(np.uint8).reshape(n, 16)


def write_dds(path, rgb):
    h, w, _ = rgb.shape
    data = bc7_encode(rgb)
    header = struct.pack("<4s7I44x2I4s20xI16x", b"DDS ", 124, 0x000A1007, h, w, len(data), 0, 1,
                         32, 0x4, b"DX10", 0x1000)
    dx10 = struct.pack("<5I", 98, 3, 0, 1, 0)  # BC7_UNORM, 2D texture, array size 1
    assert len(header) == 128
    path.write_bytes(header + dx10 + data)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", type=Path, default=SCE, help="folder for icon0.png, pic0.dds, pic1.dds")
    ap.add_argument("--preview", type=Path, help="also write PNG previews here")
    a = ap.parse_args()

    a.out.mkdir(parents=True, exist_ok=True)
    ico = supersampled(icon, 512, 512, 4)
    ico.save(a.out / "icon0.png", optimize=True)
    pic0 = supersampled(lambda w, h: scene(w, h, False), 3840, 2160, 2)
    pic1 = supersampled(lambda w, h: scene(w, h, True), 3840, 2160, 2)
    write_dds(a.out / "pic0.dds", np.asarray(pic0.convert("RGB")))
    write_dds(a.out / "pic1.dds", np.asarray(pic1.convert("RGB")))
    if a.preview:
        a.preview.mkdir(parents=True, exist_ok=True)
        for name, img in (("icon0", ico), ("pic0", pic0), ("pic1", pic1)):
            img.save(a.preview / f"{name}.png")
        for name, src in (("pic0", pic0), ("pic1", pic1)):
            dec = np.asarray(Image.open(a.out / f"{name}.dds").convert("RGB")).astype(np.float64)
            ref = np.asarray(src.convert("RGB")).astype(np.float64)
            mse = ((dec - ref) ** 2).mean()
            print(f"{name}.dds: BC7 decoded by Pillow, PSNR {10 * np.log10(255 ** 2 / max(mse, 1e-9)):.1f} dB")
            Image.fromarray(dec.astype(np.uint8)).resize((1280, 720), Image.LANCZOS).save(
                a.preview / f"{name}-bc7-small.png")


if __name__ == "__main__":
    main()
