/*
 * Reaper Range - a shooting range and calibration screen for the Retro Shooter
 * RS3 Reaper on PS5 OS. The gun is read by the reaperd bridge payload and
 * reaches this title over localhost UDP (common/reaper_link.h).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Calibration is the gun's own four-point routine, the order and bytes taken
 * from Batocera's batocera-retroshooter-calibrator (batocera.linux @ f0356f5,
 * package/batocera/controllers/guns/retroshooter-guns, GPL-3.0): start AA66 with
 * the target at the centre, then AAB1 after the centre shot, AAB2 after top-left
 * (10 %, 10 %), AAB3 after bottom-right (90 %, 90 %), AAB4 after top-right
 * (90 %, 10 %), AAB5 to commit; AAB6 cancels. See docs/protocol.md.
 */
#include <array>
#include <cstring>
#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "gunlink.hpp"
#include "input.hpp"
#include "renderer.hpp"

extern "C" int sceKernelLoadStartModule(const char *path, std::size_t args, const void *argp, std::uint32_t flags,
                                        void *option, int *result);

namespace
{
using rr::Aim;
using rr::Canvas;
using rr::rgb;
using rr::screen_h;
using rr::screen_w;
using rr::border_white;
using rr::border_gap;

constexpr std::uint32_t c_bg = rgb(14, 18, 28);
constexpr std::uint32_t c_band = rgb(24, 30, 46);
constexpr std::uint32_t c_white = rgb(240, 240, 240);
constexpr std::uint32_t c_grey = rgb(130, 136, 150);
constexpr std::uint32_t c_red = rgb(230, 50, 50);
constexpr std::uint32_t c_orange = rgb(255, 150, 40);
constexpr std::uint32_t c_yellow = rgb(255, 220, 60);
constexpr std::uint32_t c_green = rgb(70, 220, 110);
constexpr std::uint32_t c_cyan = rgb(60, 210, 240);

enum class Mode
{
    menu,
    range,
    calibrate,
    test,
    message
};

/* Tables of text are char arrays, not pointers: pointer tables land in .data.rel.ro, which the boilerplate's
 * link step leaves out of the RELRO segment and the loader then refuses the eboot ("segment #2 ... is not page
 * aligned", CE-107750-0, seen on the console 2026-12-02). */
/* The start menu. */
constexpr char menu_items[5][16] = {"SHOOTING RANGE", "CALIBRATE GUN", "BUTTON TEST", "RECOIL", "SINDEN BORDER"};
constexpr unsigned menu_count = 5;

/* Sinden border (docs/sinden.md): white band at the screen edge, black gap inside it, drawn over everything.
 * Same fractions of the screen height as the bridge's tracker (bridge/sinden_vision.h SV_BORDER_*). */

/* Recoil modes. The Reaper kicks on the trigger by itself when the 24 V hub powers it (seen 2026-12-03: kicks with
 * no serial command sent). Hook Of The Reaper (data/rs3Reaper.hor @ 40ee1a6) opens the gun with ZS, closes with
 * ZX, recoil Z5, ammo lights Z0-Z5 (Z0 also holds the slide back), reload Z6. Whether ZS stops the gun's own kick
 * is what GAME and OFF test on the console. */
enum class Recoil : unsigned
{
    gun,  /* ZX: the gun's own recoil on every trigger pull */
    game, /* ZS, then Z5 on each shot the game counts */
    off   /* ZS, nothing per shot */
};
constexpr char recoil_names[3][8] = {"GUN", "GAME", "OFF"};

/* The gun's controls on the button test screen, in RL_B_* bit order. */
struct TestButton
{
    std::uint32_t bit;
    char name[16];
};
constexpr std::array<TestButton, 11> test_buttons{{{RL_B_TRIGGER, "TRIGGER"},
                                                  {RL_B_THUMB, "THUMB"},
                                                  {RL_B_PALM, "PALM"},
                                                  {RL_B_FRONT1, "FRONT 1"},
                                                  {RL_B_FRONT2, "FRONT 2 (TAP)"},
                                                  {RL_B_STICK, "STICK PRESS"},
                                                  {RL_B_UP, "STICK UP"},
                                                  {RL_B_DOWN, "STICK DOWN"},
                                                  {RL_B_LEFT, "STICK LEFT"},
                                                  {RL_B_RIGHT, "STICK RIGHT"},
                                                  {RL_B_ESC, "F2 LONG (ESC)"}}};

struct Target
{
    int x = 0, y = 0, r = 0;
    std::uint64_t born = 0, life = 0;
    bool alive = false;
};

struct Mark
{
    int x = 0, y = 0;
    std::uint64_t t = 0;
    bool hit = false;
};

struct CalPoint
{
    int px, py; /* per cent of the screen */
    std::uint8_t after;
};
constexpr std::array<CalPoint, 4> cal_points{{{50, 50, 0xB1}, {10, 10, 0xB2}, {90, 90, 0xB3}, {90, 10, 0xB4}}};

struct Game
{
    Mode mode = Mode::menu;
    unsigned menu_index = 0;
    std::array<unsigned, 11> test_counts{};
    std::uint32_t test_prev = 0;
    unsigned test_shots = 0;
    std::uint64_t test_since = 0; /* the button test ignores a trigger/thumb press that opened it */
    std::array<Target, 4> targets{};
    std::array<Mark, 16> marks{};
    unsigned next_mark = 0;
    unsigned score = 0, shots = 0, hits = 0;
    unsigned cal_index = 0;
    std::uint64_t cal_armed_at = 0;
    char message[96] = {};
    std::uint32_t message_color = c_white;
    std::uint64_t message_until = 0;
    bool diagnostics = true; /* on by default while the gun is being brought up */
    Recoil recoil = Recoil::gun;
    bool border = false; /* Sinden border forced on from the menu (it is on anyway while a Sinden is connected) */
    std::uint8_t cal_seq = 0;      /* Sinden calibration: sequence of the last command */
    bool cal_waiting = false;      /* waiting for the bridge to answer a calibration shot */
    std::uint64_t cal_sent_at = 0;
    std::uint32_t rng = 0x9e3779b9U;
    int usbd_in_title = 1; /* 1 = not tried yet (L3 tries it) */
};

std::uint32_t next_random(Game &g) noexcept
{
    g.rng ^= g.rng << 13;
    g.rng ^= g.rng >> 17;
    g.rng ^= g.rng << 5;
    return g.rng;
}

void spawn(Game &g, Target &t, std::uint64_t now) noexcept
{
    t.r = 50 + static_cast<int>(next_random(g) % 50);
    t.x = t.r + 40 + static_cast<int>(next_random(g) % static_cast<unsigned>(screen_w - 2 * (t.r + 40)));
    t.y = 160 + t.r + static_cast<int>(next_random(g) % static_cast<unsigned>(screen_h - 300 - 2 * t.r));
    t.born = now;
    t.life = 2500000 + next_random(g) % 2500000;
    t.alive = true;
}

void show(Game &g, const char *text, std::uint32_t color, std::uint64_t now, std::uint64_t duration) noexcept
{
    std::snprintf(g.message, sizeof(g.message), "%s", text);
    g.message_color = color;
    g.message_until = now + duration;
}

void start_calibration(Game &g, rr::GunLink &link, std::uint64_t now) noexcept
{
    if (!link.gun_ready())
    {
        show(g, link.bridge_alive() ? "NO GUN: PLUG THE REAPER INTO THE PS5" : "NO GUN: START REAPERD.ELF FIRST",
             c_orange, now, 3000000);
        return;
    }
    if (link.sinden())
    {
        if (!(link.state().flags & RL_F_CAMERA))
        {
            show(g, "SINDEN CAMERA NOT STREAMING YET", c_orange, now, 3000000);
            return;
        }
        link.sinden_cal(0, 0, 0, ++g.cal_seq);
        g.cal_waiting = false;
    }
    else
        link.calibrate(0x66);
    g.mode = Mode::calibrate;
    g.cal_index = 0;
    g.cal_armed_at = now + 400000; /* ignore a trigger still held from the menu */
}

void start_range(Game &g, std::uint64_t now) noexcept
{
    g.mode = Mode::range;
    for (auto &t : g.targets)
        spawn(g, t, now);
}

void start_test(Game &g, const rr::GunLink &link, std::uint64_t now) noexcept
{
    g.mode = Mode::test;
    g.test_counts = {};
    g.test_shots = 0;
    g.test_prev = link.state().buttons; /* held buttons do not count as presses */
    g.test_since = now;
}

void cycle_recoil(Game &g, rr::GunLink &link) noexcept
{
    g.recoil = static_cast<Recoil>((static_cast<unsigned>(g.recoil) + 1) % 3);
    link.serial(g.recoil == Recoil::gun ? "ZX" : "ZS");
}

void update(Game &g, rr::GunLink &link, const Aim &a, std::uint64_t now) noexcept
{
    if (a.diagnostics)
        g.diagnostics = !g.diagnostics;
    if (a.recoil_toggle)
        cycle_recoil(g, link);

    switch (g.mode)
    {
    case Mode::menu:
        if (a.up)
            g.menu_index = (g.menu_index + menu_count - 1) % menu_count;
        if (a.down)
            g.menu_index = (g.menu_index + 1) % menu_count;
        if (a.calibrate)
        {
            start_calibration(g, link, now);
            return;
        }
        if (a.select)
        {
            if (g.menu_index == 0)
                start_range(g, now);
            else if (g.menu_index == 1)
                start_calibration(g, link, now);
            else if (g.menu_index == 2)
                start_test(g, link, now);
            else if (g.menu_index == 3)
                cycle_recoil(g, link);
            else
            {
                g.border = !g.border;
                link.log(g.border ? "sinden border on" : "sinden border off");
            }
        }
        break;

    case Mode::test:
    {
        /* Count presses of each gun control; leave with Circle or front button 1 held 2 s. */
        const std::uint32_t b = link.gun_ready() ? link.state().buttons : 0;
        const std::uint32_t pressed = b & ~g.test_prev;
        g.test_prev = b;
        for (std::size_t i = 0; i < test_buttons.size(); ++i)
            if (pressed & test_buttons[i].bit)
                ++g.test_counts[i];
        if (a.shot && a.on_screen)
        {
            ++g.test_shots;
            g.marks[g.next_mark++ % g.marks.size()] = Mark{a.x, a.y, now, false};
        }
        if (a.pad_back || a.front1_long)
            g.mode = Mode::menu;
        break;
    }

    case Mode::range:
        if (a.back)
        {
            g.mode = Mode::menu;
            return;
        }
        if (a.calibrate)
        {
            start_calibration(g, link, now);
            return;
        }
        for (auto &t : g.targets)
            if (!t.alive || now - t.born > t.life)
                spawn(g, t, now);
        if (a.shot && a.on_screen)
        {
            ++g.shots;
            bool hit = false;
            for (auto &t : g.targets)
            {
                const long dx = a.x - t.x, dy = a.y - t.y;
                if (t.alive && dx * dx + dy * dy <= static_cast<long>(t.r) * t.r)
                {
                    hit = true;
                    ++g.hits;
                    g.score += static_cast<unsigned>(150 - t.r); /* smaller targets score more */
                    spawn(g, t, now);
                    break;
                }
            }
            g.marks[g.next_mark++ % g.marks.size()] = Mark{a.x, a.y, now, hit};
            if (g.recoil == Recoil::game && a.from_gun)
                link.serial("Z5");
        }
        break;

    case Mode::calibrate:
        if (link.sinden())
        {
            if (a.cancel)
            {
                link.sinden_cal(0xFE, 0, 0, ++g.cal_seq);
                g.mode = Mode::message;
                show(g, "CALIBRATION CANCELLED", c_orange, now, 2000000);
                g.menu_index = 1;
                return;
            }
            const RlState &st = link.state();
            if (g.cal_waiting)
            {
                if (st.cal_step == g.cal_seq)
                {
                    g.cal_waiting = false;
                    g.cal_armed_at = now + 500000; /* one shot per target: no bounce, no quick double pull */
                    if (st.cal_result == -4)
                        show(g, "AIM AT THE CENTRE OF THE TARGET", c_orange, now, 1500000);
                    else if (st.cal_result < 0)
                        show(g, "BORDER NOT SEEN - KEEP THE WHOLE SCREEN IN VIEW", c_orange, now, 1500000);
                    else if (++g.cal_index == cal_points.size())
                    {
                        link.sinden_cal(0xFF, 0, 0, ++g.cal_seq);
                        g.mode = Mode::message;
                        show(g, "CALIBRATION SAVED", c_green, now, 2500000);
                    }
                }
                else if (now - g.cal_sent_at > 1000000)
                {
                    g.cal_waiting = false;
                    show(g, "NO ANSWER FROM THE BRIDGE - SHOOT AGAIN", c_orange, now, 1500000);
                }
            }
            else if (a.shot && now >= g.cal_armed_at)
            {
                const CalPoint &p = cal_points[g.cal_index];
                /* the target where it really is on the TV: the game is drawn inset inside the border */
                const float tx = rr::inset_tv_frac_x(static_cast<float>(p.px) * screen_w / 100.0f);
                const float ty = rr::inset_tv_frac_y(static_cast<float>(p.py) * screen_h / 100.0f);
                link.sinden_cal(static_cast<std::uint8_t>(g.cal_index + 1), static_cast<std::uint16_t>(tx * 65535.0f + 0.5f),
                                static_cast<std::uint16_t>(ty * 65535.0f + 0.5f), ++g.cal_seq);
                g.cal_waiting = true;
                g.cal_sent_at = now;
            }
            break;
        }
        if (a.cancel || !link.gun_ready())
        {
            link.calibrate(0xB6);
            g.mode = Mode::message;
            show(g, "CALIBRATION CANCELLED", c_orange, now, 2000000);
            g.menu_index = 1;
            return;
        }
        if (a.shot && now >= g.cal_armed_at)
        {
            link.calibrate(cal_points[g.cal_index].after);
            if (++g.cal_index == cal_points.size())
            {
                link.calibrate(0xB5);
                g.mode = Mode::message;
                show(g, "CALIBRATION SAVED IN THE GUN", c_green, now, 2500000);
            }
        }
        break;

    case Mode::message:
        if (now >= g.message_until)
        {
            if (g.menu_index == 1 && std::strncmp(g.message, "CALIBRATION CANCELLED", 21) == 0)
                g.mode = Mode::menu;
            else
                start_range(g, now); /* after calibrating: shoot targets to check it */
        }
        break;
    }
}

void draw_crosshair(Canvas &c, const Aim &a) noexcept
{
    if (!a.on_screen)
        return;
    const std::uint32_t col = a.trigger ? c_red : (a.from_gun ? c_white : c_cyan);
    c.ring(a.x, a.y, 30, 4, col);
    c.hline(a.x - 48, a.x - 14, a.y, 4, col);
    c.hline(a.x + 14, a.x + 48, a.y, 4, col);
    c.vline(a.x, a.y - 48, a.y - 14, 4, col);
    c.vline(a.x, a.y + 14, a.y + 48, 4, col);
    c.disc(a.x, a.y, 3, col);
}

void draw_target(Canvas &c, int x, int y, int r) noexcept
{
    c.disc(x, y, r, c_white);
    c.disc(x, y, r * 3 / 4, c_red);
    c.disc(x, y, r / 2, c_white);
    c.disc(x, y, r / 4, c_red);
}

void draw_diagnostics(Canvas &c, const Game &g, const rr::GunLink &link, const rr::Display &d,
                      const Aim &a, std::uint64_t now) noexcept
{
    const RlState &s = link.state();
    char line[128];
    int y = screen_h - 8 * 34 - 20;
    c.rect(20, y - 14, 1180, 8 * 34 + 24, rgb(0, 0, 0));
    auto put = [&](std::uint32_t col) {
        c.text(36, y, line, 4, col);
        y += 34;
    };
    if (link.bridge_alive())
        std::snprintf(line, sizeof(line), "BRIDGE: OK, LAST PACKET %u MS AGO",
                      static_cast<unsigned>((now > link.last_packet_us() ? now - link.last_packet_us() : 0) / 1000));
    else
        std::snprintf(line, sizeof(line), "BRIDGE: NOT HEARD - LAUNCH REAPERD.ELF");
    put(link.bridge_alive() ? c_green : c_orange);
    if (link.gun_ready())
        std::snprintf(line, sizeof(line), "GUN: %04X:%04X P%u %s%s%s%s", s.vid, s.pid, s.player,
                      (s.flags & RL_F_ABS) ? "ABS " : "", (s.flags & RL_F_CAL_OUT) ? "CAL " : "",
                      (s.flags & RL_F_SERIAL) ? "SERIAL " : "", (s.flags & RL_F_BOOT_ONLY) ? "BOOT-REL " : "");
    else
        std::snprintf(line, sizeof(line), "GUN: NONE (AIMING WITH THE DUALSENSE)");
    put(link.gun_ready() ? c_white : c_grey);
    std::snprintf(line, sizeof(line), "RAW X %d [%d..%d]  Y %d [%d..%d]", static_cast<int>(s.x),
                  static_cast<int>(s.x_min), static_cast<int>(s.x_max), static_cast<int>(s.y),
                  static_cast<int>(s.y_min), static_cast<int>(s.y_max));
    put(c_white);
    std::snprintf(line, sizeof(line), "SCREEN %d,%d %s  BUTTONS %04X  KEYS %02X %02X %02X", a.x, a.y,
                  a.on_screen ? "IN" : "OUT", static_cast<unsigned>(s.buttons), s.keys[0], s.keys[1], s.keys[2]);
    put(c_white);
    std::snprintf(line, sizeof(line), "REPORTS %u  ERRORS %u  AGE %u MS", static_cast<unsigned>(s.reports),
                  static_cast<unsigned>(s.errors), static_cast<unsigned>(s.age_us / 1000));
    put(c_white);
    std::snprintf(line, sizeof(line), "CALIBRATION: LAST AA %02X, RESULT %d", s.cal_step, s.cal_result);
    put(s.cal_result < 0 ? c_orange : c_white);
    if (g.usbd_in_title == 1)
        std::snprintf(line, sizeof(line), "LIBSCEUSBD FROM THE TITLE: PRESS L3 TO TRY");
    else
        std::snprintf(line, sizeof(line), "LIBSCEUSBD FROM THE TITLE: %s %08X",
                      g.usbd_in_title >= 0 ? "LOADED" : "REFUSED", static_cast<unsigned>(g.usbd_in_title));
    put(c_grey);
    std::snprintf(line, sizeof(line), "FRAME COPY %u.%u MS  RECOIL %s", d.copy_us() / 1000, d.copy_us() / 100 % 10,
                  recoil_names[static_cast<unsigned>(g.recoil)]);
    put(c_grey);
}

void draw_menu(Canvas &c, const Game &g, const rr::GunLink &link) noexcept
{
    c.text(40, 30, "REAPER RANGE", 8, c_yellow);
    c.text(44, 100, "LIGHTGUN TEST RANGE", 3, c_grey);
    for (std::size_t i = 0; i < menu_count; ++i)
    {
        const int y = 200 + static_cast<int>(i) * 100;
        const bool on = i == g.menu_index;
        if (on)
        {
            c.rect(520, y - 24, 880, 96, c_band);
            c.frame(520, y - 24, 880, 96, 4, c_yellow);
        }
        char label[32];
        if (i == 3)
            std::snprintf(label, sizeof(label), "RECOIL: %s", recoil_names[static_cast<unsigned>(g.recoil)]);
        else if (i == 4)
            std::snprintf(label, sizeof(label), "SINDEN BORDER: %s",
                          link.sinden() ? "ON (SINDEN)" : g.border ? "ON" : "OFF");
        else
            std::snprintf(label, sizeof(label), "%s", menu_items[i]);
        c.text_centered(screen_w / 2, y, label, 7, on ? c_yellow : c_white);
    }
    c.text_centered(screen_w / 2, 740,
                    "GUN: STICK UP/DOWN, TRIGGER OR FRONT 1 TO PICK, HOLD FRONT 2 TO CALIBRATE    DUALSENSE: D-PAD, CROSS", 3, c_grey);
    char line[96];
    if (link.sinden())
    {
        const std::uint32_t f = link.state().flags;
        std::snprintf(line, sizeof(line), "SINDEN P%u  CAMERA %s  %s", link.state().player,
                      (f & RL_F_CAMERA) ? "OK" : "STARTING",
                      (f & RL_F_TRACK) ? "BORDER SEEN" : (f & RL_F_OFFSCREEN) ? "AIMED OFF SCREEN" : "NO BORDER");
    }
    else if (link.gun_ready())
        std::snprintf(line, sizeof(line), "GUN CONNECTED: %04X:%04X PLAYER %u", link.state().vid, link.state().pid,
                      link.state().player);
    else
        std::snprintf(line, sizeof(line), "%s", link.bridge_alive() ? "NO GUN - PLUG A REAPER OR SINDEN INTO THE PS5"
                                                                    : "NO BRIDGE - LAUNCH REAPERD.ELF");
    c.text(screen_w - 40 - Canvas::text_width(line, 4), 44, line, 4, link.gun_ready() ? c_green : c_orange);
}

void draw_test(Canvas &c, const Game &g, const rr::GunLink &link, const Aim &a, std::uint64_t now) noexcept
{
    const RlState &s = link.state();
    const bool gun = link.gun_ready();
    const std::uint32_t held = gun ? s.buttons : 0;
    char line[128];
    c.text(40, 30, "BUTTON TEST", 8, c_yellow);
    c.text(screen_w - 40 - Canvas::text_width("CIRCLE OR HOLD FRONT 1 (2 S): BACK", 4), 44,
           "CIRCLE OR HOLD FRONT 1 (2 S): BACK", 4, c_grey);

    /* Gun buttons: lit while held, with a press count. */
    c.text(40, 150, gun ? "GUN BUTTONS (LIT = HELD, NUMBER = PRESSES)" : "GUN BUTTONS - NO GUN", 4,
           gun ? c_white : c_orange);
    for (std::size_t i = 0; i < test_buttons.size(); ++i)
    {
        const int col = static_cast<int>(i % 4), row = static_cast<int>(i / 4);
        const int x = 40 + col * 300, y = 200 + row * 110;
        const bool on = (held & test_buttons[i].bit) != 0;
        c.rect(x, y, 280, 90, on ? c_green : c_band);
        c.frame(x, y, 280, 90, 3, on ? c_white : c_grey);
        c.text(x + 16, y + 14, test_buttons[i].name, 3, on ? rgb(0, 0, 0) : c_white);
        std::snprintf(line, sizeof(line), "%u", g.test_counts[i]);
        c.text(x + 16, y + 48, line, 4, on ? rgb(0, 0, 0) : c_yellow);
    }

    /* Aim: the gun's raw range as a box with the point in it. */
    const int bx = 1260, by = 200, bw = 600, bh = 450;
    c.text(bx, 150, "AIM (RAW RANGE)", 4, c_white);
    c.rect(bx, by, bw, bh, rgb(0, 0, 0));
    c.frame(bx, by, bw, bh, 3, c_grey);
    if (gun && s.x_max > s.x_min && s.y_max > s.y_min)
    {
        const int px = bx + static_cast<int>(static_cast<long long>(s.x - s.x_min) * (bw - 1) / (s.x_max - s.x_min));
        const int py = by + static_cast<int>(static_cast<long long>(s.y - s.y_min) * (bh - 1) / (s.y_max - s.y_min));
        c.disc(px, py, 10, (held & RL_B_TRIGGER) ? c_red : c_cyan);
        std::snprintf(line, sizeof(line), "X %d [%d..%d]  Y %d [%d..%d]", static_cast<int>(s.x),
                      static_cast<int>(s.x_min), static_cast<int>(s.x_max), static_cast<int>(s.y),
                      static_cast<int>(s.y_min), static_cast<int>(s.y_max));
    }
    else
        std::snprintf(line, sizeof(line), "NO AIM DATA YET - MOVE THE GUN");
    c.text(bx, by + bh + 16, line, 3, c_white);
    std::snprintf(line, sizeof(line), "SCREEN %d,%d %s   SHOTS %u", a.x, a.y, a.on_screen ? "ON SCREEN" : "OFF SCREEN",
                  g.test_shots);
    c.text(bx, by + bh + 50, line, 3, a.on_screen ? c_green : c_orange);

    /* Raw reports, keys, counters. */
    int y = 560;
    c.text(40, y, "RAW REPORTS FROM THE GUN (BY REPORT ID)", 4, c_white);
    y += 44;
    static constexpr char kinds[4][8] = {"OTHER  ", "MOUSE  ", "KEYS   ", "PAD    "};
    for (int id = 0; id < 4; ++id)
    {
        int n = std::snprintf(line, sizeof(line), "ID %d %s", id, kinds[id]);
        const int len = s.rep_len[id] < 12 ? s.rep_len[id] : 12;
        if (len == 0)
            std::snprintf(line + n, sizeof(line) - static_cast<std::size_t>(n), "-");
        for (int k = 0; k < len && n < static_cast<int>(sizeof(line)) - 4; ++k)
            n += std::snprintf(line + n, sizeof(line) - static_cast<std::size_t>(n), "%02X ", s.rep[id][k]);
        c.text(40, y, line, 3, len ? c_white : c_grey);
        y += 34;
    }
    std::snprintf(line, sizeof(line), "KEYS %02X %02X %02X %02X %02X %02X   BUTTON BITS %04X", s.keys[0], s.keys[1],
                  s.keys[2], s.keys[3], s.keys[4], s.keys[5], static_cast<unsigned>(held));
    c.text(40, y + 6, line, 3, c_white);
    std::snprintf(line, sizeof(line), "REPORTS %u   LAST REPORT %u MS AGO   PLAYER %u", static_cast<unsigned>(s.reports),
                  static_cast<unsigned>(s.age_us / 1000), s.player);
    c.text(40, y + 40, line, 3, c_white);

    /* DualSense. */
    std::snprintf(line, sizeof(line), "DUALSENSE %s  BUTTONS %08X", a.pad_connected ? "OPEN" : "NOT OPEN",
                  static_cast<unsigned>(a.pad_buttons));
    c.text(40, screen_h - 120, line, 3, a.pad_connected ? c_white : c_orange);
    c.text(40, screen_h - 80, "FRONT 2: A SHORT TAP ON RELEASE; HELD ABOUT 4 S THE GUN SENDS ESC INSTEAD (GUN FIRMWARE)", 3, c_grey);
    for (const auto &m : g.marks)
        if (m.t != 0 && now - m.t < 1500000)
            c.disc(m.x, m.y, 10, c_orange);
}

void draw_border(Canvas &c) noexcept
{
    c.frame(0, 0, screen_w, screen_h, border_white, rgb(255, 255, 255));
    c.frame(border_white, border_white, screen_w - 2 * border_white, screen_h - 2 * border_white, border_gap,
            rgb(0, 0, 0));
}

void draw(Canvas &c, const Game &g, const rr::GunLink &link, const rr::Display &d, const Aim &a,
          std::uint64_t now) noexcept
{
    c.clear(c_bg);
    c.rect(0, 0, screen_w, 120, c_band);
    char hud[96];

    if (g.mode == Mode::menu)
    {
        draw_menu(c, g, link);
        if (g.diagnostics)
            draw_diagnostics(c, g, link, d, a, now);
        if (now < g.message_until)
        {
            c.rect(0, screen_h / 2 - 60, screen_w, 120, rgb(0, 0, 0));
            c.text_centered(screen_w / 2, screen_h / 2 - 28, g.message, 8, g.message_color);
        }
        return;
    }
    if (g.mode == Mode::test)
    {
        draw_test(c, g, link, a, now);
        draw_crosshair(c, a);
        return;
    }
    if (g.mode == Mode::calibrate)
    {
        const CalPoint &p = cal_points[g.cal_index];
        const int x = screen_w * p.px / 100, y = screen_h * p.py / 100;
        c.text_centered(screen_w / 2, 30, "CALIBRATION", 8, c_yellow);
        std::snprintf(hud, sizeof(hud), "SHOOT THE CENTRE OF THE TARGET  (%u/4)", g.cal_index + 1);
        c.text_centered(screen_w / 2, screen_h / 2 + 140, hud, 5, c_white);
        c.text_centered(screen_w / 2, screen_h / 2 + 200, "FRONT 2 OR CIRCLE: CANCEL", 4, c_grey);
        c.hline(x - 90, x + 90, y, 3, c_yellow);
        c.vline(x, y - 90, y + 90, 3, c_yellow);
        draw_target(c, x, y, 40);
        if (g.diagnostics)
            draw_diagnostics(c, g, link, d, a, now);
        return; /* no crosshair: the gun's output is meaningless until the routine ends */
    }

    for (const auto &t : g.targets)
        if (t.alive)
            draw_target(c, t.x, t.y, t.r);
    for (const auto &m : g.marks)
    {
        if (m.t == 0 || now - m.t > 1500000)
            continue;
        c.disc(m.x, m.y, 10, m.hit ? c_green : c_orange);
    }

    c.text(40, 30, "REAPER RANGE", 8, c_yellow);
    const unsigned acc = g.shots ? g.hits * 100 / g.shots : 0;
    std::snprintf(hud, sizeof(hud), "SCORE %u   HITS %u/%u   %u%%", g.score, g.hits, g.shots, acc);
    c.text(screen_w - 40 - Canvas::text_width(hud, 5), 42, hud, 5, c_white);
    c.text_centered(screen_w / 2, screen_h - 50,
                    a.from_gun ? "TRIGGER: SHOOT   FRONT 2: MENU   HOLD FRONT 2 (4 S): CALIBRATE   STICK PRESS: INFO"
                               : "NO GUN - STICK: AIM   R2: SHOOT   CIRCLE: MENU   TRIANGLE: CALIBRATE   OPTIONS: INFO",
                    3, c_grey);

    if (g.mode == Mode::message || now < g.message_until)
    {
        c.rect(0, screen_h / 2 - 60, screen_w, 120, rgb(0, 0, 0));
        c.text_centered(screen_w / 2, screen_h / 2 - 28, g.message, 8, g.message_color);
    }
    if (g.diagnostics)
        draw_diagnostics(c, g, link, d, a, now);
    draw_crosshair(c, a);
}
} // namespace

int main()
{
    static Game game;
    /* Start-up steps go to the bridge log (title: ...) so a hang can be placed from the PC. */
    rr::notify("Reaper Range: main");
    rr::trace("main: Reaper Range starting");
    rr::GunLink link;
    const bool link_ok = link.open();
    link.log("start");
    rr::trace("start");
    rr::Display display;
    display.open();
    link.log("display open");
    rr::trace("display open");
    rr::Input input;
    input.open();
    link.log("input open");
    rr::trace("input open");
    {
        char t[96];
        std::snprintf(t, sizeof(t), "Reaper Range: link %s, trace %s", link_ok ? "ok" : "FAILED",
                      rr::trace_path());
        rr::notify(t);
    }
    game.rng ^= static_cast<std::uint32_t>(rr::now_us());
    rr::notify("Reaper Range running");
    link.log("loop");
    rr::trace("loop");
    bool first_frame = true;

    // Returning from main crashes this launch context: the shell closes the title.
    for (;;)
    {
        const std::uint64_t now = rr::now_us();
        link.poll();
        const Aim aim = input.update(link);
        if (aim.usbd_test && game.usbd_in_title == 1)
        {
            /* Can a title load libSceUsbd at all? Moved out of start-up: it may block. */
            link.log("usbd load try");
            rr::trace("usbd load try");
            int r = sceKernelLoadStartModule("/system/common/lib/libSceUsbd.sprx", 0, nullptr, 0, nullptr, nullptr);
            if (r < 0)
                r = sceKernelLoadStartModule("libSceUsbd.sprx", 0, nullptr, 0, nullptr, nullptr);
            game.usbd_in_title = r < 0 ? r : 0;
            char t[24];
            std::snprintf(t, sizeof(t), "usbd load %08X", static_cast<unsigned>(r));
            link.log(t);
            rr::trace("%s", t);
        }
        update(game, link, aim, now);
        draw(display.canvas(), game, link, display, aim, now);
        /* Sinden: border around the game, the game scaled inside it. The menu's border switch alone (Reaper)
         * keeps the overlay: a Reaper's calibration lives in the gun and assumes the full screen. */
        if (game.border && !link.sinden())
            draw_border(display.canvas());
        display.present(link.sinden());
        if (first_frame)
        {
            link.log("first frame");
            rr::trace("first frame");
            first_frame = false;
        }
    }
}
