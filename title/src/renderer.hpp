/*
 * Reaper Range - CPU renderer and VideoOut presentation.
 * Copyright (C) 2026 BlackBearReloaded (VideoOut setup, tiling, bitmap font:
 * ps5-native-app-boilerplate @ 470695e, src/demo_renderer.*)
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Changed for ps5-lightgun: draw into a linear, cached back buffer and copy it
 * to the tiled scan-out buffer once per frame (the boilerplate drew one still
 * image straight into the tiled buffer); per-frame presentation with double
 * buffering; more glyphs; outlines and lines.
 */
#pragma once

#include <cstdint>
#include <string_view>

namespace rr
{
inline constexpr int screen_w = 1920;
inline constexpr int screen_h = 1080;

/* Sinden border (bridge/sinden_vision.h: SV_BORDER_WHITE 0.030, SV_BORDER_GAP 0.015 of the height). With a
 * Sinden connected the game is not covered by it: present(true) draws the border and scales the whole canvas,
 * evenly, into the box inside it (inset_*). Aim and calibration targets are converted with the helpers below. */
inline constexpr int border_white = 32;
inline constexpr int border_gap = 16;
inline constexpr int inset_box = border_white + border_gap; /* 48 */
inline constexpr int inset_h = screen_h - 2 * inset_box;      /* 984 */
inline constexpr int inset_w = (screen_w * inset_h + screen_h / 2) / screen_h; /* 1749: same shape as the screen */
inline constexpr int inset_x = (screen_w - inset_w) / 2;     /* 85 */
inline constexpr int inset_y = inset_box;                     /* 48 */

/* TV pixel -> game pixel (inset on). */
constexpr int inset_to_game_x(int tv_x) noexcept
{
    return (tv_x - inset_x) * screen_w / inset_w;
}
constexpr int inset_to_game_y(int tv_y) noexcept
{
    return (tv_y - inset_y) * screen_h / inset_h;
}
/* Game pixel -> fraction 0..1 of the TV (inset on). */
constexpr float inset_tv_frac_x(float game_x) noexcept
{
    return (static_cast<float>(inset_x) + game_x * static_cast<float>(inset_w) / screen_w) / screen_w;
}
constexpr float inset_tv_frac_y(float game_y) noexcept
{
    return (static_cast<float>(inset_y) + game_y * static_cast<float>(inset_h) / screen_h) / screen_h;
}

/* Pixel value for the R8G8B8A8 scan-out format (bytes R, G, B, A). */
constexpr std::uint32_t rgb(unsigned r, unsigned g, unsigned b) noexcept
{
    return 0xff000000U | (b & 0xffU) << 16 | (g & 0xffU) << 8 | (r & 0xffU);
}

class Canvas final
{
  public:
    explicit Canvas(std::uint32_t *pixels) noexcept : px_{pixels}
    {
    }
    void clear(std::uint32_t c) noexcept;
    void rect(int x, int y, int w, int h, std::uint32_t c) noexcept;
    void frame(int x, int y, int w, int h, int thickness, std::uint32_t c) noexcept;
    void disc(int cx, int cy, int r, std::uint32_t c) noexcept;
    void ring(int cx, int cy, int r, int thickness, std::uint32_t c) noexcept;
    void hline(int x0, int x1, int y, int thickness, std::uint32_t c) noexcept;
    void vline(int x, int y0, int y1, int thickness, std::uint32_t c) noexcept;
    /* 5x7 font, upper case; lower case is drawn as upper case. Returns the width. */
    int text(int x, int y, std::string_view s, int scale, std::uint32_t c) noexcept;
    static int text_width(std::string_view s, int scale) noexcept;
    void text_centered(int cx, int y, std::string_view s, int scale, std::uint32_t c) noexcept;
    const std::uint32_t *pixels() const noexcept
    {
        return px_;
    }

  private:
    std::uint32_t *px_;
};

class Display final
{
  public:
    /* Opens VideoOut and maps the scan-out buffers; halts with a notification on failure. */
    void open() noexcept;
    Canvas &canvas() noexcept
    {
        return canvas_;
    }
    /* Copies the canvas to the hidden buffer, flips at the next vblank and waits for it. inset: draw the Sinden
     * border and the canvas scaled into the box inside it. */
    void present(bool inset = false) noexcept;
    /* Microseconds the last present() spent copying (not waiting). */
    unsigned copy_us() const noexcept
    {
        return copy_us_;
    }

  private:
    int video_ = -1;
    std::uint8_t *scan_[2] = {nullptr, nullptr};
    int back_ = 0;
    unsigned copy_us_ = 0;
    Canvas canvas_{nullptr};
};

void notify(std::string_view message) noexcept;
/* A line in /data/ps5-lightgun/title.log (start-up trace; read over FTP). */
void trace(const char *fmt, ...) noexcept;
const char *trace_path() noexcept; /* where trace() writes, or "none" */
[[noreturn]] void halt(std::string_view message) noexcept;
std::uint64_t now_us() noexcept;
} // namespace rr
