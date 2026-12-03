/*
 * Reaper Range - the title's side of the localhost link to the reaperd bridge.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "gunlink.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "renderer.hpp"

namespace rr
{
namespace
{
constexpr std::uint64_t alive_us = 300000;
constexpr std::uint64_t hello_us = 1000000;

sockaddr_in loopback(int port) noexcept
{
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}
} // namespace

bool GunLink::open() noexcept
{
    sock_ = socket(AF_INET, SOCK_DGRAM, 0);
    trace("link: socket = %d (errno %d)", sock_, sock_ < 0 ? errno : 0);
    if (sock_ < 0)
        return false;
    int one = 1;
    setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a = loopback(RL_PORT_STATE);
    if (bind(sock_, reinterpret_cast<sockaddr *>(&a), sizeof(a)) < 0)
    {
        /* Seen on the console: EACCES (13) for a title. Not fatal: the bridge also sends the state to the
         * address our hellos come from, and the first sendto gives the socket an ephemeral port. */
        trace("link: bind 127.0.0.1:%d failed (errno %d), using the hello's port", RL_PORT_STATE, errno);
    }
    else
        trace("link: bound 127.0.0.1:%d", RL_PORT_STATE);
    /* A sandboxed title's fcntl() refuses sockets, so O_NONBLOCK never takes and recv() blocks the frame loop.
     * SO_NBIO (0x1200) is the console's own option (EglantinePS5 headless/multiplayer_nonblocking.h:14),
     * and every recv also passes MSG_DONTWAIT. */
    const int nbio = setsockopt(sock_, SOL_SOCKET, 0x1200, &one, sizeof(one));
    (void)fcntl(sock_, F_SETFL, fcntl(sock_, F_GETFL) | O_NONBLOCK);
    trace("link: SO_NBIO = %d (errno %d)", nbio, nbio < 0 ? errno : 0);
    return true;
}

void GunLink::poll() noexcept
{
    if (sock_ < 0)
        return;
    RlState s;
    for (;;)
    {
        const auto n = recv(sock_, &s, sizeof(s), MSG_DONTWAIT);
        if (n < 0)
            break;
        if (n == static_cast<long>(sizeof(s)) && s.magic == RL_STATE_MAGIC)
        {
            state_ = s;
            last_rx_us_ = now_us();
        }
    }
    const std::uint64_t t = now_us();
    if (t - last_hello_us_ >= hello_us)
    {
        last_hello_us_ = t;
        RlCommand c{};
        c.op = RL_OP_HELLO;
        send(c);
    }
}

bool GunLink::bridge_alive() const noexcept
{
    return last_rx_us_ != 0 && now_us() - last_rx_us_ < alive_us;
}

bool GunLink::gun_ready() const noexcept
{
    return bridge_alive() && (state_.flags & RL_F_GUN) != 0;
}

void GunLink::calibrate(std::uint8_t step) noexcept
{
    RlCommand c{};
    c.op = RL_OP_CAL;
    c.arg = step;
    send(c);
}

void GunLink::sinden_cal(std::uint8_t step, std::uint16_t x, std::uint16_t y, std::uint8_t seq) noexcept
{
    RlCommand c{};
    c.op = RL_OP_SCAL;
    c.arg = step;
    c.len = 5;
    c.data[0] = static_cast<std::uint8_t>(x & 0xFF);
    c.data[1] = static_cast<std::uint8_t>(x >> 8);
    c.data[2] = static_cast<std::uint8_t>(y & 0xFF);
    c.data[3] = static_cast<std::uint8_t>(y >> 8);
    c.data[4] = seq;
    send(c);
}

void GunLink::serial(const char *ascii) noexcept
{
    RlCommand c{};
    c.op = RL_OP_SERIAL;
    const std::size_t n = std::strlen(ascii);
    c.len = static_cast<std::uint8_t>(n < sizeof(c.data) ? n : sizeof(c.data));
    std::memcpy(c.data, ascii, c.len);
    send(c);
}

void GunLink::log(const char *text) noexcept
{
    RlCommand c{};
    c.op = RL_OP_LOG;
    const std::size_t n = std::strlen(text);
    c.len = static_cast<std::uint8_t>(n < sizeof(c.data) ? n : sizeof(c.data));
    std::memcpy(c.data, text, c.len);
    send(c);
}

void GunLink::send(const RlCommand &command) noexcept
{
    if (sock_ < 0)
        return;
    RlCommand c = command;
    c.magic = RL_CMD_MAGIC;
    sockaddr_in a = loopback(RL_PORT_CMD);
    const auto r = sendto(sock_, &c, sizeof(c), 0, reinterpret_cast<sockaddr *>(&a), sizeof(a));
    static int traced = 0;
    if (traced < 3)
    {
        ++traced;
        trace("link: sendto op %u = %ld (errno %d)", static_cast<unsigned>(c.op), static_cast<long>(r), r < 0 ? errno : 0);
    }
}
} // namespace rr
