/*
 * Reaper Range - the title's side of the localhost link to the reaperd bridge.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cstdint>

#include "../../common/reaper_link.h"

namespace rr
{
class GunLink final
{
  public:
    /* Binds 127.0.0.1:RL_PORT_STATE. False if the socket could not be made. */
    bool open() noexcept;
    /* Drains pending packets, keeps the newest; says hello once a second. */
    void poll() noexcept;
    /* True while packets keep arriving (bridge running). */
    bool bridge_alive() const noexcept;
    /* True while the bridge reports an open, recently heard gun. */
    bool gun_ready() const noexcept;
    const RlState &state() const noexcept
    {
        return state_;
    }
    std::uint64_t last_packet_us() const noexcept
    {
        return last_rx_us_;
    }
    void calibrate(std::uint8_t step) noexcept;
    /* Sinden calibration (RL_OP_SCAL): step 0 start, 1..8 shot at (x, y) in 0..65535 of the screen, 0xFE cancel,
     * 0xFF save. The bridge echoes seq in state().cal_step with the result in state().cal_result. */
    void sinden_cal(std::uint8_t step, std::uint16_t x, std::uint16_t y, std::uint8_t seq) noexcept;
    bool sinden() const noexcept
    {
        return gun_ready() && (state_.flags & RL_F_SINDEN) != 0;
    }
    void serial(const char *ascii) noexcept;
    void log(const char *text) noexcept; /* a line in the bridge log (24 chars max) */

  private:
    void send(const RlCommand &c) noexcept;
    int sock_ = -1;
    RlState state_{};
    std::uint64_t last_rx_us_ = 0;
    std::uint64_t last_hello_us_ = 0;
};
} // namespace rr
