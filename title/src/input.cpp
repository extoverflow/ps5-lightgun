/*
 * Reaper Range - one aim/trigger source from the Reaper or the DualSense.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pad lifecycle as in ps5-native-gamepad-input-research @ 16e9b95
 * (examples/01-lifecycle.cpp, GPL-3.0): user service, scePadInit, scePadOpen,
 * batched scePadRead.
 */
#include "input.hpp"

#include "ps5_pad.hpp"
#include "renderer.hpp"

namespace rr
{
namespace
{
constexpr std::uint64_t leave_test_hold_us = 2000000;
constexpr float stick_speed = 1400.0F;                /* pixels per second at full tilt */
constexpr int stick_dead = 18;

float stick_axis(std::uint8_t v) noexcept
{
    const int d = static_cast<int>(v) - 128;
    if (d > -stick_dead && d < stick_dead)
        return 0.0F;
    return static_cast<float>(d) / 127.0F;
}
} // namespace

void Input::open() noexcept
{
    (void)sceUserServiceInitialize(nullptr);
    std::int32_t user = -1;
    if (sceUserServiceGetInitialUser(&user) < 0)
        return;
    if (scePadInit() < 0)
        return;
    pad_ = scePadOpen(user, ps5::pad::kPortTypeStandard, 0, nullptr);
}

Aim Input::update(const GunLink &link) noexcept
{
    Aim a;
    const std::uint64_t t = now_us();
    const float dt = last_us_ ? static_cast<float>(t - last_us_) / 1e6F : 0.0F;
    last_us_ = t;

    /* DualSense: drain the batch so no press between frames is lost. */
    std::uint32_t pad_pressed = 0, pad_held = 0;
    float sx = 0.0F, sy = 0.0F;
    if (pad_ >= 0)
    {
        static ps5::pad::Data samples[ps5::pad::kMaxSamples];
        const int n = scePadRead(pad_, samples, static_cast<std::int32_t>(ps5::pad::kMaxSamples));
        for (int i = 0; i < n; ++i)
        {
            if (!ps5::pad::is_usable(samples[i]))
                continue;
            const std::uint32_t b = samples[i].buttons;
            pad_pressed |= b & ~pad_prev_;
            pad_prev_ = b;
            sx = stick_axis(samples[i].left_stick.x);
            sy = stick_axis(samples[i].left_stick.y);
        }
        pad_held = pad_prev_;
    }

    a.calibrate = (pad_pressed & ps5::pad::kButtonTriangle) != 0;
    a.cancel = (pad_pressed & ps5::pad::kButtonCircle) != 0;
    a.diagnostics = (pad_pressed & ps5::pad::kButtonOptions) != 0;
    a.recoil_toggle = (pad_pressed & ps5::pad::kButtonSquare) != 0;
    a.usbd_test = (pad_pressed & ps5::pad::kButtonL3) != 0;
    a.pad_buttons = pad_held;
    a.pad_connected = pad_ >= 0;
    {
        /* Menu steps from the d-pad, or the left stick crossing half-way. */
        const int dir = sy < -0.5F ? -1 : sy > 0.5F ? 1 : 0;
        const bool stick_step = dir != 0 && dir != stick_dir_prev_;
        stick_dir_prev_ = dir;
        a.up = (pad_pressed & ps5::pad::kButtonUp) != 0 || (stick_step && dir < 0);
        a.down = (pad_pressed & ps5::pad::kButtonDown) != 0 || (stick_step && dir > 0);
    }
    a.select = (pad_pressed & ps5::pad::kButtonCross) != 0;
    a.back = a.pad_back = (pad_pressed & ps5::pad::kButtonCircle) != 0;

    if (link.gun_ready())
    {
        const RlState &s = link.state();
        const std::uint32_t b = s.buttons;
        const std::uint32_t pressed = b & ~gun_prev_;
        gun_prev_ = b;
        a.from_gun = true;
        a.trigger = (b & RL_B_TRIGGER) != 0;
        a.shot = (pressed & RL_B_TRIGGER) != 0;
        a.cancel = a.cancel || (pressed & RL_B_FRONT2) != 0;
        a.diagnostics = a.diagnostics || (pressed & RL_B_STICK) != 0;
        a.up = a.up || (pressed & RL_B_UP) != 0;
        a.down = a.down || (pressed & RL_B_DOWN) != 0;
        a.select = a.select || (pressed & (RL_B_TRIGGER | RL_B_FRONT1)) != 0;
        /* Front 2 arrives as a 60 ms tap when it is released, however long it is held (seen on the console
         * 2026-12-02: key 0x23 always 59-60 ms, no Esc on a long hold), so it is the menu/back button, not a hold. */
        a.back = a.back || (pressed & RL_B_FRONT2) != 0;
        /* A long hold of front 2 makes the gun send Esc (held until release, then no front 2 tap); seen on the
         * console 2026-12-03 about 3-4 s into the hold. Batocera starts calibration from the same long hold
         * (batocera-retroshooter-calibrator: btn:1 = KEY_5/KEY_ESC held 3 s); here Esc itself starts it. */
        a.calibrate = a.calibrate || (pressed & RL_B_ESC) != 0;
        if (b & RL_B_FRONT1)
        {
            if (front1_since_ == 0)
                front1_since_ = t;
            if (!front1_fired_ && t - front1_since_ >= leave_test_hold_us)
            {
                a.front1_long = true;
                front1_fired_ = true;
            }
        }
        else
        {
            front1_since_ = 0;
            front1_fired_ = false;
        }
        if ((s.flags & RL_F_ABS) && s.x_max > s.x_min && s.y_max > s.y_min)
        {
            /* x_max is a valid value: the range holds x_max - x_min + 1 steps, so x_max lands on the last pixel. */
            const long long nx = static_cast<long long>(s.x - s.x_min) * screen_w / (s.x_max - s.x_min + 1);
            const long long ny = static_cast<long long>(s.y - s.y_min) * screen_h / (s.y_max - s.y_min + 1);
            a.x = static_cast<int>(nx);
            a.y = static_cast<int>(ny);
            /* Sinden: x/y span the whole TV, the game is drawn inset inside the border */
            if (s.flags & RL_F_SINDEN)
            {
                a.x = inset_to_game_x(a.x);
                a.y = inset_to_game_y(a.y);
            }
            a.on_screen = a.x >= 0 && a.x < screen_w && a.y >= 0 && a.y < screen_h;
            /* Sinden: the aim is only current while the camera sees the border */
            if ((s.flags & RL_F_SINDEN) && (!(s.flags & RL_F_TRACK) || (s.flags & RL_F_OFFSCREEN)))
                a.on_screen = false;
        }
        /* Keep the pad crosshair where the gun was, for a smooth hand-over. */
        if (a.on_screen)
        {
            pad_x_ = static_cast<float>(a.x);
            pad_y_ = static_cast<float>(a.y);
        }
        return a;
    }

    gun_prev_ = 0;
    front1_since_ = 0;
    pad_x_ += sx * stick_speed * dt;
    pad_y_ += sy * stick_speed * dt;
    pad_x_ = pad_x_ < 0 ? 0 : pad_x_ > screen_w - 1 ? screen_w - 1 : pad_x_;
    pad_y_ = pad_y_ < 0 ? 0 : pad_y_ > screen_h - 1 ? screen_h - 1 : pad_y_;
    a.x = static_cast<int>(pad_x_);
    a.y = static_cast<int>(pad_y_);
    a.on_screen = pad_ >= 0;
    a.trigger = (pad_held & (ps5::pad::kButtonR2 | ps5::pad::kButtonCross)) != 0;
    a.shot = (pad_pressed & (ps5::pad::kButtonR2 | ps5::pad::kButtonCross)) != 0;
    return a;
}
} // namespace rr
