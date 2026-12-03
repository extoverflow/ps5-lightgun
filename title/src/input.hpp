/*
 * Reaper Range - one aim/trigger source from the Reaper (through the bridge)
 * or, when no gun is ready, from the DualSense.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cstdint>

#include "gunlink.hpp"

namespace rr
{
struct Aim
{
    bool from_gun = false;
    bool on_screen = false; /* gun: its axis range is known and the point is inside the screen */
    int x = 0, y = 0;       /* screen pixels */
    bool trigger = false;   /* held */
    bool shot = false;      /* pressed this frame */
    bool calibrate = false; /* request: Triangle, or gun front button 2 held 3 s */
    bool cancel = false;    /* Circle, or gun thumb button */
    bool diagnostics = false; /* toggle: Options, or gun stick press */
    bool recoil_toggle = false; /* Square */
    bool usbd_test = false;     /* L3: try to load libSceUsbd from the title */
    /* Menus: d-pad / gun stick up-down, Cross / gun trigger or front 1, Circle / gun thumb. */
    bool up = false, down = false, select = false, back = false;
    bool pad_back = false;      /* Circle on the DualSense only (the button test uses the gun's thumb button) */
    bool front1_long = false;   /* gun front button 1 held 2 s (leaves the button test) */
    std::uint32_t pad_buttons = 0; /* DualSense buttons held (button test) */
    bool pad_connected = false;
};

class Input final
{
  public:
    void open() noexcept;
    /* Call once per frame after GunLink::poll(). */
    Aim update(const GunLink &link) noexcept;
    int pad_handle() const noexcept
    {
        return pad_;
    }

  private:
    int pad_ = -1;
    std::uint32_t pad_prev_ = 0;
    std::uint32_t gun_prev_ = 0;
    float pad_x_ = 960.0F, pad_y_ = 540.0F;
    std::uint64_t front1_since_ = 0;
    bool front1_fired_ = false;
    int stick_dir_prev_ = 0;
    std::uint64_t last_us_ = 0;
};
} // namespace rr
