#pragma once

#include "GkArtNet.hpp"

#include <algorithm>
#include <chrono>
#include <optional>
#include <vector>

namespace GakuMotion::ArtNet::Detail
{
    inline constexpr uint16_t kPort = 6454;
    inline constexpr size_t kMaxBindings = 255; // BindIndex is one byte; zero is reserved.
    inline constexpr size_t kMaxDmxPacket = 18 + kSlots;
    inline constexpr std::array<uint8_t, 8> kId = {'A', 'r', 't', '-', 'N', 'e', 't', 0};
    inline constexpr auto kSyncTimeout = std::chrono::seconds(4);
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Ipv4 = std::array<uint8_t, 4>;

    enum class Op : uint16_t { Poll = 0x2000, PollReply = 0x2100, Dmx = 0x5000, Sync = 0x5200 };

    struct PortRange
    {
        uint16_t first;
        uint16_t last;
    };

    constexpr bool ValidRange(uint16_t first, uint16_t last)
    {
        return first <= last && last <= kMaxPortAddress && size_t(last - first) < kMaxBindings;
    }

    struct Packet
    {
        Op op;
        // For ArtDmx, ports.first is the packet's Port-Address. For ArtPoll it is
        // the lower end of the inclusive target range.
        PortRange ports{};
        uint8_t sequence = 0;
        uint8_t physical = 0;
        std::span<const uint8_t> data;
    };

    inline std::optional<Packet> Parse(std::span<const uint8_t> bytes)
    {
        if (bytes.size() < 12 || !std::equal(kId.begin(), kId.end(), bytes.begin()))
            return std::nullopt;
        const auto be16 = [&](size_t offset) {
            return static_cast<uint16_t>((uint16_t(bytes[offset]) << 8) | bytes[offset + 1]);
        };
        if (be16(10) < 14)
            return std::nullopt;
        const auto op = static_cast<Op>(bytes[8] | (uint16_t(bytes[9]) << 8));
        switch (op)
        {
        case Op::Poll:
        {
            if (bytes.size() < 14)
                return std::nullopt;
            PortRange range{0, kMaxPortAddress};
            if ((bytes[12] & 0x20) != 0)
            {
                // Targeted ArtPoll has inclusive big-endian top and bottom fields.
                if (bytes.size() < 18)
                    return std::nullopt;
                range = {be16(16), be16(14)};
                if (range.first > range.last || range.last > kMaxPortAddress)
                    return std::nullopt;
            }
            return Packet{op, range, 0, 0, {}};
        }
        case Op::Dmx:
        {
            if (bytes.size() < 18 || (bytes[15] & 0x80) != 0)
                return std::nullopt;
            const auto length = be16(16);
            // The spec asks for an even length, but QLC+ and other consoles send only the
            // patched channels of a partial universe, which can be odd. Accept any 1..512.
            if (length < 1 || length > kSlots || bytes.size() != 18u + length)
                return std::nullopt;
            const auto port = static_cast<uint16_t>(bytes[14] | (uint16_t(bytes[15]) << 8));
            return Packet{op, {port, port}, bytes[12], bytes[13], bytes.subspan(18)};
        }
        case Op::Sync:
            if (bytes.size() >= 14)
                return Packet{op, {}, 0, 0, {}};
            return std::nullopt;
        default:
            return std::nullopt;
        }
    }

    class DmxState
    {
    public:
        DmxState(uint16_t first, uint16_t last)
            : first_(first), universes_(size_t(last - first) + 1) {}

        void ExpireSync(Time now)
        {
            if (syncSource_ && now >= syncDeadline_)
            {
                Publish();
                syncSource_.reset();
            }
        }

        void Accept(const Packet& packet, Ipv4 source, Time now)
        {
            ExpireSync(now);
            if (packet.op == Op::Sync)
            {
                if ((syncSource_ && *syncSource_ != source) || (lastDmx_ && *lastDmx_ != source))
                    return;
                Publish();
                syncSource_ = source;
                syncDeadline_ = now + kSyncTimeout;
                return;
            }
            if (packet.op != Op::Dmx || packet.ports.first < first_ ||
                size_t(packet.ports.first - first_) >= universes_.size() ||
                (syncSource_ && *syncSource_ != source))
                return;
            auto& universe = universes_[packet.ports.first - first_];
            const auto from = [&](const Source& entry) {
                return entry.address == source && entry.physical == packet.physical;
            };
            auto entry = std::find_if(universe.sources.begin(), universe.sources.end(), from);
            if (entry == universe.sources.end())
            {
                entry = std::min_element(universe.sources.begin(), universe.sources.end(),
                                         [](const Source& a, const Source& b) { return a.last < b.last; });
            }
            else if (entry->last && packet.sequence != 0 && entry->sequence != 0 &&
                     now - *entry->last < kSyncTimeout)
            {
                // ArtDmx uses 0 to disable sequencing, then cycles positions 1..255.
                const int advance = (int(packet.sequence) - entry->sequence + 255) % 255;
                if (advance == 0 || advance > 127)
                    return;
            }
            *entry = {source, packet.physical, packet.sequence, now};
            lastDmx_ = source;
            auto& frame = syncSource_ ? universe.pending : universe.published;
            std::copy(packet.data.begin(), packet.data.end(), frame.slots.begin());
            frame.length = packet.data.size();
        }

        bool HasDmx(uint16_t port) const
        {
            return port >= first_ && size_t(port - first_) < universes_.size() &&
                   universes_[port - first_].published.length != 0;
        }

        void Snapshot(std::span<Universe> out) const
        {
            for (size_t i = 0; i < out.size(); ++i)
            {
                if (i < universes_.size())
                    out[i] = universes_[i].published;
                else
                    out[i].length = 0;
            }
        }

    private:
        struct Source
        {
            Ipv4 address{};
            uint8_t physical = 0;
            uint8_t sequence = 0;
            std::optional<Time> last;
        };

        struct State
        {
            Universe published;
            Universe pending;
            std::array<Source, 2> sources{};
        };

        void Publish()
        {
            for (auto& universe : universes_)
            {
                if (universe.pending.length == 0)
                    continue;
                universe.published = universe.pending;
                universe.pending.length = 0;
            }
        }

        uint16_t first_;
        std::vector<State> universes_;
        std::optional<Ipv4> lastDmx_;
        std::optional<Ipv4> syncSource_;
        Time syncDeadline_{};
    };

    inline std::array<uint8_t, 239> PollReply(Ipv4 ip, uint16_t port, uint8_t bindIndex, bool active)
    {
        std::array<uint8_t, 239> reply{};
        std::copy(kId.begin(), kId.end(), reply.begin());
        constexpr auto op = static_cast<uint16_t>(Op::PollReply);
        reply[8] = op & 0xff;
        reply[9] = op >> 8;
        std::copy(ip.begin(), ip.end(), reply.begin() + 10);
        reply[14] = kPort & 0xff;
        reply[15] = kPort >> 8;
        reply[17] = 1; // Product version
        reply[18] = static_cast<uint8_t>(port >> 8); // NetSwitch
        reply[19] = (port >> 4) & 0x0f; // SubSwitch
        reply[20] = reply[21] = 0xff; // Unassigned OEM
        reply[23] = 0x10; // Front panel authority
        const auto name = "GakuMotion U" + std::to_string(port);
        std::copy(name.begin(), name.end(), reply.begin() + 26);
        constexpr std::string_view longName = "GakuMotion Live Stage Equipment";
        std::copy(longName.begin(), longName.end(), reply.begin() + 44);
        reply[173] = 1; // NumPortsLo
        reply[174] = 0x80; // DMX output from the network
        reply[182] = active ? 0x82 : 0x02; // GoodOutputA, LTP merge mode
        reply[190] = port & 0x0f; // SwOut
        reply[200] = 0x02; // Media server
        std::copy(ip.begin(), ip.end(), reply.begin() + 207); // BindIp
        reply[211] = bindIndex;
        reply[212] = 0x08; // 15-bit Port-Address support
        reply[213] = 0xf0; // RDM/discovery off, continuous output
        reply[227] = 44; // RefreshRateLo (Hz)
        return reply;
    }
}
