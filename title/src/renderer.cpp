/*
 * Reaper Range - CPU renderer and VideoOut presentation.
 * Copyright (C) 2026 BlackBearReloaded (VideoOut setup, tiling formula, glyphs
 * 0-9 A-Z: ps5-native-app-boilerplate @ 470695e, src/demo_renderer.cpp:21-110,
 * 228-246, 370-441)
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "renderer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>

extern "C" int sceKernelOpen(const char *path, int flags, int mode);
extern "C" long sceKernelWrite(int fd, const void *buffer, unsigned long length);

extern "C"
{
    std::size_t sceKernelGetDirectMemorySize();
    int sceKernelAllocateDirectMemory(std::int64_t search_start, std::int64_t search_end, std::size_t length,
                                      std::size_t alignment, int memory_type, std::int64_t *physical_address);
    int sceKernelMapDirectMemory(void **address, std::size_t length, int protection, int flags,
                                 std::int64_t physical_address, std::size_t alignment);
    int sceKernelSendNotificationRequest(std::uint32_t device, void *request, std::size_t size, int blocking);
    int sceKernelUsleep(std::uint32_t microseconds);
    std::uint64_t sceKernelGetProcessTime();
    int sceSystemServiceHideSplashScreen();
    int sceVideoOutOpen(std::int32_t user_id, std::int32_t bus_type, std::int32_t index, const void *param);
    int sceVideoOutSetFlipRate(std::int32_t handle, std::int32_t rate);
    int sceVideoOutSubmitFlip(std::int32_t handle, std::int32_t buffer_index, std::uint32_t flip_mode,
                              std::int64_t flip_argument);
    int sceVideoOutWaitVblank(std::int32_t handle);
}

namespace rr
{
namespace
{
constexpr std::size_t frame_bytes = 0x1000000;
constexpr std::size_t memory_bytes = frame_bytes * 2;
constexpr std::size_t memory_alignment = 0x200000;
constexpr int memory_type_wc_garlic = 3;
constexpr int map_protection = 0x33;
constexpr std::uint64_t pixel_format_rgba8_srgb = UINT64_C(0x8000000022000000);
constexpr unsigned blocks_per_row = (screen_w + 127U) >> 7;
constexpr std::size_t tiled_bytes = static_cast<std::size_t>(blocks_per_row) * ((screen_h + 127U) >> 7) << 16;

struct VideoBuffer
{
    void *data;
    void *metadata;
    void *reserved0;
    void *reserved1;
};

struct VideoAttribute
{
    std::uint8_t reserved[80];
};

extern "C" void sceVideoOutSetBufferAttribute2(VideoAttribute *attribute, std::uint64_t pixel_format,
                                               std::uint32_t tiling_mode, std::uint32_t width, std::uint32_t height,
                                               std::uint64_t option, std::uint32_t dcc_control,
                                               std::uint64_t dcc_clear_color);
extern "C" int sceVideoOutRegisterBuffers2(std::int32_t handle, std::int32_t set_index,
                                           std::int32_t buffer_index_start, VideoBuffer *buffers,
                                           std::int32_t buffer_count, VideoAttribute *attribute,
                                           std::int32_t category, void *option);

struct NotificationRequest
{
    std::uint8_t reserved[45];
    char message[3075];
};

struct Glyph
{
    char character;
    std::array<std::uint8_t, 7> rows;
};

constexpr std::array<Glyph, 58> glyphs{{
    {' ', {0, 0, 0, 0, 0, 0, 0}},        {'0', {14, 17, 19, 21, 25, 17, 14}},
    {'1', {4, 12, 4, 4, 4, 4, 14}},      {'2', {14, 17, 1, 2, 4, 8, 31}},
    {'3', {30, 1, 1, 14, 1, 1, 30}},     {'4', {2, 6, 10, 18, 31, 2, 2}},
    {'5', {31, 16, 16, 30, 1, 1, 30}},   {'6', {14, 16, 16, 30, 17, 17, 14}},
    {'7', {31, 1, 2, 4, 8, 8, 8}},       {'8', {14, 17, 17, 14, 17, 17, 14}},
    {'9', {14, 17, 17, 15, 1, 1, 14}},   {'A', {14, 17, 17, 31, 17, 17, 17}},
    {'B', {30, 17, 17, 30, 17, 17, 30}}, {'C', {14, 17, 16, 16, 16, 17, 14}},
    {'D', {30, 17, 17, 17, 17, 17, 30}}, {'E', {31, 16, 16, 30, 16, 16, 31}},
    {'F', {31, 16, 16, 30, 16, 16, 16}}, {'G', {14, 17, 16, 23, 17, 17, 14}},
    {'H', {17, 17, 17, 31, 17, 17, 17}}, {'I', {31, 4, 4, 4, 4, 4, 31}},
    {'J', {7, 2, 2, 2, 18, 18, 12}},     {'K', {17, 18, 20, 24, 20, 18, 17}},
    {'L', {16, 16, 16, 16, 16, 16, 31}}, {'M', {17, 27, 21, 21, 17, 17, 17}},
    {'N', {17, 25, 21, 19, 17, 17, 17}}, {'O', {14, 17, 17, 17, 17, 17, 14}},
    {'P', {30, 17, 17, 30, 16, 16, 16}}, {'Q', {14, 17, 17, 17, 21, 18, 13}},
    {'R', {30, 17, 17, 30, 20, 18, 17}}, {'S', {15, 16, 16, 14, 1, 1, 30}},
    {'T', {31, 4, 4, 4, 4, 4, 4}},       {'U', {17, 17, 17, 17, 17, 17, 14}},
    {'V', {17, 17, 17, 17, 17, 10, 4}},  {'W', {17, 17, 17, 21, 21, 21, 10}},
    {'X', {17, 17, 10, 4, 10, 17, 17}},  {'Y', {17, 17, 10, 4, 4, 4, 4}},
    {'Z', {31, 1, 2, 4, 8, 16, 31}},
    /* added for ps5-lightgun */
    {':', {0, 12, 12, 0, 12, 12, 0}},    {'.', {0, 0, 0, 0, 0, 12, 12}},
    {',', {0, 0, 0, 0, 12, 4, 8}},       {'-', {0, 0, 0, 31, 0, 0, 0}},
    {'+', {0, 4, 4, 31, 4, 4, 0}},       {'=', {0, 0, 31, 0, 31, 0, 0}},
    {'/', {1, 1, 2, 4, 8, 16, 16}},      {'%', {24, 25, 2, 4, 8, 19, 3}},
    {'(', {2, 4, 8, 8, 8, 4, 2}},        {')', {8, 4, 2, 2, 2, 4, 8}},
    {'[', {14, 8, 8, 8, 8, 8, 14}},      {']', {14, 2, 2, 2, 2, 2, 14}},
    {'<', {2, 4, 8, 16, 8, 4, 2}},       {'>', {8, 4, 2, 1, 2, 4, 8}},
    {'!', {4, 4, 4, 4, 4, 0, 4}},        {'?', {14, 17, 1, 2, 4, 0, 4}},
    {'#', {10, 10, 31, 10, 31, 10, 10}}, {'_', {0, 0, 0, 0, 0, 0, 31}},
    {'\'', {4, 4, 8, 0, 0, 0, 0}},       {'*', {0, 21, 14, 31, 14, 21, 0}},
}};

constexpr const std::array<std::uint8_t, 7> &glyph_rows(char ch) noexcept
{
    if (ch >= 'a' && ch <= 'z')
        ch = static_cast<char>(ch - 'a' + 'A');
    for (const auto &g : glyphs)
        if (g.character == ch)
            return g.rows;
    return glyphs[0].rows; /* unknown character: blank */
}

/* Tiled byte offset = block term + (row term ^ column term); split so both can be tabled. */
constexpr std::uint32_t row_term(unsigned y) noexcept
{
    return ((y << 4) & 0x70U) ^ ((y << 5) & 0xf00U) ^ ((y << 9) & 0x1000U) ^ ((y << 8) & 0x4000U);
}
constexpr std::uint32_t col_term(unsigned x) noexcept
{
    return ((x << 2) & 0xcU) ^ ((x << 5) & 0x380U) ^ ((x << 4) & 0x400U) ^ ((x << 6) & 0x800U) ^
           ((x << 9) & 0xa000U);
}

std::uint32_t g_col[screen_w / 4];   /* column term of the first of 4 adjacent pixels (16 contiguous bytes) */
std::uint32_t g_row[screen_h];
NotificationRequest g_notification{};

void flush_range(void *address, std::size_t length) noexcept
{
    auto *at = static_cast<std::uint8_t *>(address);
    const auto *end = at + length;
    for (; at < end; at += 64)
        __asm__ volatile("clflush (%0)" : : "r"(at) : "memory");
    __asm__ volatile("mfence" ::: "memory");
}

inline int clampi(int v, int lo, int hi) noexcept
{
    return v < lo ? lo : v > hi ? hi : v;
}
} // namespace

std::uint64_t now_us() noexcept
{
    return sceKernelGetProcessTime();
}

void notify(std::string_view message) noexcept
{
    const std::size_t n = message.size() < sizeof(g_notification.message) - 1 ? message.size()
                                                                              : sizeof(g_notification.message) - 1;
    std::memcpy(g_notification.message, message.data(), n);
    g_notification.message[n] = '\0';
    (void)sceKernelSendNotificationRequest(0, &g_notification, sizeof(g_notification), 0);
}

namespace
{
int g_trace_fd = -2;
const char *g_trace_path = "not opened";
} // namespace

const char *trace_path() noexcept
{
    return g_trace_path;
}

void trace(const char *fmt, ...) noexcept
{
    if (g_trace_fd == -2)
    {
        g_trace_fd = sceKernelOpen("/data/ps5-lightgun/title.log", O_WRONLY | O_CREAT | O_TRUNC, 0666);
        g_trace_path = "/data/ps5-lightgun/title.log";
        if (g_trace_fd < 0)
        {
            g_trace_fd = sceKernelOpen("/download0/title.log", O_WRONLY | O_CREAT | O_TRUNC, 0666);
            g_trace_path = g_trace_fd < 0 ? "none" : "/download0/title.log";
        }
    }
    if (g_trace_fd < 0)
        return;
    char line[256];
    const int head = std::snprintf(line, sizeof(line), "%10.3f ", static_cast<double>(now_us()) / 1e6);
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(line + head, sizeof(line) - static_cast<std::size_t>(head) - 1, fmt, ap);
    va_end(ap);
    if (n < 0)
        n = 0;
    std::size_t len = static_cast<std::size_t>(head) + static_cast<std::size_t>(n);
    if (len > sizeof(line) - 2)
        len = sizeof(line) - 2;
    line[len++] = '\n';
    (void)sceKernelWrite(g_trace_fd, line, len);
}

void halt(std::string_view message) noexcept
{
    trace("halt: %.*s", static_cast<int>(message.size()), message.data());
    notify(message);
    for (;;)
        (void)sceKernelUsleep(1000000);
}

/* ---------------------------------------------------------------- Canvas */

void Canvas::clear(std::uint32_t c) noexcept
{
    for (int i = 0; i < screen_w * screen_h; ++i)
        px_[i] = c;
}

void Canvas::rect(int x, int y, int w, int h, std::uint32_t c) noexcept
{
    const int x0 = clampi(x, 0, screen_w), x1 = clampi(x + w, 0, screen_w);
    const int y0 = clampi(y, 0, screen_h), y1 = clampi(y + h, 0, screen_h);
    for (int row = y0; row < y1; ++row)
    {
        std::uint32_t *p = px_ + row * screen_w;
        for (int col = x0; col < x1; ++col)
            p[col] = c;
    }
}

void Canvas::frame(int x, int y, int w, int h, int t, std::uint32_t c) noexcept
{
    rect(x, y, w, t, c);
    rect(x, y + h - t, w, t, c);
    rect(x, y, t, h, c);
    rect(x + w - t, y, t, h, c);
}

void Canvas::disc(int cx, int cy, int r, std::uint32_t c) noexcept
{
    for (int dy = -r; dy <= r; ++dy)
    {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r)
            ++dx;
        rect(cx - dx, cy + dy, 2 * dx + 1, 1, c);
    }
}

void Canvas::ring(int cx, int cy, int r, int t, std::uint32_t c) noexcept
{
    const int ri = r - t;
    for (int dy = -r; dy <= r; ++dy)
    {
        const int y = cy + dy;
        if (y < 0 || y >= screen_h)
            continue;
        std::uint32_t *p = px_ + y * screen_w;
        for (int dx = -r; dx <= r; ++dx)
        {
            const int d = dx * dx + dy * dy;
            const int x = cx + dx;
            if (d <= r * r && d > ri * ri && x >= 0 && x < screen_w)
                p[x] = c;
        }
    }
}

void Canvas::hline(int x0, int x1, int y, int t, std::uint32_t c) noexcept
{
    rect(x0, y - t / 2, x1 - x0, t, c);
}

void Canvas::vline(int x, int y0, int y1, int t, std::uint32_t c) noexcept
{
    rect(x - t / 2, y0, t, y1 - y0, c);
}

int Canvas::text(int x, int y, std::string_view s, int scale, std::uint32_t c) noexcept
{
    const int start = x;
    for (const char ch : s)
    {
        const auto &rows = glyph_rows(ch);
        for (int row = 0; row < 7; ++row)
            for (int col = 0; col < 5; ++col)
                if (rows[static_cast<std::size_t>(row)] & (1U << (4 - col)))
                    rect(x + col * scale, y + row * scale, scale, scale, c);
        x += 6 * scale;
    }
    return x - start;
}

int Canvas::text_width(std::string_view s, int scale) noexcept
{
    return static_cast<int>(s.size()) * 6 * scale - scale;
}

void Canvas::text_centered(int cx, int y, std::string_view s, int scale, std::uint32_t c) noexcept
{
    text(cx - text_width(s, scale) / 2, y, s, scale, c);
}

/* ---------------------------------------------------------------- Display */

void Display::open() noexcept
{
    auto *linear = new (std::nothrow) std::uint32_t[static_cast<std::size_t>(screen_w) * screen_h];
    if (linear == nullptr)
        halt("Reaper Range: out of memory");
    canvas_ = Canvas{linear};

    for (unsigned i = 0; i < screen_w / 4; ++i)
        g_col[i] = col_term(i * 4);
    for (unsigned y = 0; y < screen_h; ++y)
        g_row[y] = row_term(y);

    (void)sceSystemServiceHideSplashScreen();
    video_ = sceVideoOutOpen(0xff, 0, 0, nullptr);
    if (video_ < 0)
        halt("Reaper Range: sceVideoOutOpen failed");

    const std::size_t pool_size = sceKernelGetDirectMemorySize();
    if (pool_size < memory_bytes)
        halt("Reaper Range: insufficient direct memory");
    std::int64_t physical = 0;
    if (sceKernelAllocateDirectMemory(0, static_cast<std::int64_t>(pool_size), memory_bytes, memory_alignment,
                                      memory_type_wc_garlic, &physical) < 0)
        halt("Reaper Range: direct-memory allocation failed");
    void *mapped = nullptr;
    if (sceKernelMapDirectMemory(&mapped, memory_bytes, map_protection, 0, physical, memory_alignment) < 0)
        halt("Reaper Range: direct-memory mapping failed");
    scan_[0] = static_cast<std::uint8_t *>(mapped);
    scan_[1] = scan_[0] + frame_bytes;
    std::memset(mapped, 0, memory_bytes);
    flush_range(mapped, memory_bytes);

    std::array<VideoBuffer, 2> buffers{{
        {scan_[0], nullptr, nullptr, nullptr},
        {scan_[1], nullptr, nullptr, nullptr},
    }};
    VideoAttribute attribute{};
    (void)sceVideoOutSetFlipRate(video_, 0);
    sceVideoOutSetBufferAttribute2(&attribute, pixel_format_rgba8_srgb, 0, screen_w, screen_h, 0, 0, 0);
    if (sceVideoOutRegisterBuffers2(video_, 0, 0, buffers.data(), 2, &attribute, 0, nullptr) < 0)
        halt("Reaper Range: buffer registration failed");
    if (sceVideoOutSubmitFlip(video_, 0, 1, 0) < 0)
        halt("Reaper Range: initial flip failed");
    (void)sceVideoOutWaitVblank(video_);
    back_ = 1;
}

namespace
{
/* Composed TV picture for present(true): border + the canvas scaled into the inset box. */
alignas(64) std::uint32_t g_tv[static_cast<std::size_t>(screen_w) * screen_h];

inline std::uint32_t lerp_px(std::uint32_t p, std::uint32_t q, std::uint32_t w) noexcept
{
    /* two channels at a time: 0x00RR00BB and 0x00AA00GG, weight w of q in 0..256 */
    const std::uint32_t rb = ((p & 0x00FF00FFu) * (256 - w) + (q & 0x00FF00FFu) * w) >> 8;
    const std::uint32_t ag = (((p >> 8) & 0x00FF00FFu) * (256 - w) + ((q >> 8) & 0x00FF00FFu) * w) >> 8;
    return (rb & 0x00FF00FFu) | ((ag & 0x00FF00FFu) << 8);
}

/* Bilinear scale of the whole canvas into the inset box. Separable: each source row is scaled horizontally
 * once (neighbouring output rows share source rows), then two of those rows are blended vertically. The border
 * (white, then black up to the box) is written once: nothing else touches those pixels. First version (three
 * lerps per output pixel) took 9 ms a frame on the PS5. */
void compose_inset(const std::uint32_t *src) noexcept
{
    static int col_x[inset_w];
    static std::uint32_t col_w[inset_w];
    static std::uint32_t hrow[2][inset_w];
    static bool ready;
    if (!ready)
    {
        for (int ox = 0; ox < inset_w; ++ox)
        {
            /* centre of the output pixel in source coordinates, 24.8 fixed point */
            int sx = ((2 * ox + 1) * screen_w * 128) / inset_w - 128;
            sx = sx < 0 ? 0 : sx > (screen_w - 1) * 256 - 1 ? (screen_w - 1) * 256 - 1 : sx;
            col_x[ox] = sx >> 8;
            col_w[ox] = static_cast<std::uint32_t>(sx & 255);
        }
        const std::uint32_t white = 0xFFFFFFFFu, black = 0xFF000000u;
        for (int y = 0; y < screen_h; ++y)
        {
            std::uint32_t *row = g_tv + static_cast<std::size_t>(y) * screen_w;
            const bool w_row = y < border_white || y >= screen_h - border_white;
            for (int x = 0; x < screen_w; ++x)
                row[x] = (w_row || x < border_white || x >= screen_w - border_white) ? white : black;
        }
        ready = true;
    }
    int have[2] = {-1, -1}; /* source row held in hrow[i] */
    auto hscale = [&](int sr, int slot) noexcept {
        const std::uint32_t *r = src + static_cast<std::size_t>(sr) * screen_w;
        std::uint32_t *o = hrow[slot];
        for (int ox = 0; ox < inset_w; ++ox)
        {
            const int x0 = col_x[ox];
            o[ox] = lerp_px(r[x0], r[x0 + 1], col_w[ox]);
        }
        have[slot] = sr;
    };
    for (int oy = 0; oy < inset_h; ++oy)
    {
        int sy = ((2 * oy + 1) * screen_h * 128) / inset_h - 128;
        sy = sy < 0 ? 0 : sy > (screen_h - 1) * 256 - 1 ? (screen_h - 1) * 256 - 1 : sy;
        const int r0 = sy >> 8, r1 = r0 + 1;
        const std::uint32_t wy = static_cast<std::uint32_t>(sy & 255);
        /* slot of r0 and r1, reusing what the previous output row scaled */
        int s0 = have[0] == r0 ? 0 : have[1] == r0 ? 1 : -1;
        if (s0 < 0)
        {
            s0 = have[0] == r1 ? 1 : 0;
            hscale(r0, s0);
        }
        const int s1 = 1 - s0;
        if (have[s1] != r1)
            hscale(r1, s1);
        const std::uint32_t *a = hrow[s0], *b = hrow[s1];
        std::uint32_t *out = g_tv + static_cast<std::size_t>(inset_y + oy) * screen_w + inset_x;
        for (int ox = 0; ox < inset_w; ++ox)
            out[ox] = lerp_px(a[ox], b[ox], wy);
    }
}
} // namespace

void Display::present(bool inset) noexcept
{
    const std::uint64_t t0 = now_us();
    const std::uint32_t *src = canvas_.pixels();
    if (inset)
    {
        compose_inset(src);
        src = g_tv;
    }
    std::uint8_t *dst = scan_[back_];
    /* 4 horizontally adjacent pixels are 16 contiguous bytes in the tiled layout
     * (column bits 0-1 map to byte-offset bits 2-3), so copy in 16-byte pieces. */
    for (unsigned y = 0; y < screen_h; ++y)
    {
        const std::size_t block_row = static_cast<std::size_t>(y >> 7) * blocks_per_row;
        const std::uint32_t rt = g_row[y];
        const std::uint32_t *line = src + static_cast<std::size_t>(y) * screen_w;
        for (unsigned q = 0; q < screen_w / 4; ++q)
        {
            const unsigned x = q * 4;
            const std::size_t off = ((block_row + (x >> 7)) << 16) + (rt ^ g_col[q]);
            std::memcpy(dst + off, line + x, 16);
        }
    }
    flush_range(dst, tiled_bytes);
    copy_us_ = static_cast<unsigned>(now_us() - t0);
    (void)sceVideoOutSubmitFlip(video_, back_, 1, 0);
    (void)sceVideoOutWaitVblank(video_);
    back_ ^= 1;
}
} // namespace rr
