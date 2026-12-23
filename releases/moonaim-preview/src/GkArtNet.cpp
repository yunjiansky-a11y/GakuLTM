#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#endif

#include "GkArtNetProtocol.hpp"

#include <atomic>
#include <charconv>
#include <cstring>
#include <fstream>
#include <locale>
#include <mutex>
#include <random>
#include <system_error>
#include <thread>
#include <unordered_set>

namespace GakuMotion::ArtNet
{
    namespace
    {
        std::optional<Detail::Ipv4> ParseIpv4(std::string_view text)
        {
            if (text.empty())
                return std::nullopt;
            Detail::Ipv4 ip{};
            const char* current = text.data();
            const char* const end = current + text.size();
            for (size_t i = 0; i < ip.size(); ++i)
            {
                unsigned octet = 0;
                const auto [next, error] = std::from_chars(current, end, octet);
                if (error != std::errc{} || next - current > 3 || octet > 255)
                    return std::nullopt;
                ip[i] = static_cast<uint8_t>(octet);
                if (i == ip.size() - 1)
                    return next == end ? std::optional{ip} : std::nullopt;
                if (next == end || *next != '.')
                    return std::nullopt;
                current = next + 1;
            }
            return std::nullopt;
        }

        struct Channel
        {
            std::string_view name;
            std::string_view group;
            std::string_view preset = {};
            std::string_view colour = {};
            int initial = -1;
            int fine = 0;
            bool takeover = false;
        };

        // Takeover channels sit in the Intensity group: QLC+ treats it as HTP and
        // drops it to 0 when the last scene using it stops, which hands the
        // fixture back to the timeline. Maintenance is LTP and kept the takeover
        // latched after the scene stopped.
        constexpr Channel kCommonChannels[] = {
            {"Control", "Intensity", {}, {}, -1, 0, true},
            {"Intensity", "Intensity", "IntensityMasterDimmer"},
            {"Red", "Colour", {}, "Red"},
            {"Green", "Colour", {}, "Green"},
            {"Blue", "Colour", {}, "Blue"},
            {"Pan", "Pan", "PositionPan", {}, 128},
            {"Pan Fine", "Pan", "PositionPanFine", {}, -1, 1},
            {"Tilt", "Tilt", "PositionTilt", {}, 128},
            {"Tilt Fine", "Tilt", "PositionTiltFine", {}, -1, 1},
        };
        constexpr Channel kHeadChannels[] = {
            {"Spot Angle", "Beam"}, {"Beam Length", "Beam"}, {"Fresnel", "Beam"},
            {"Beam Noise", "Beam"}, {"Real Light", "Intensity"}, {"Specular", "Beam"},
        };
        constexpr Channel kPlainChannels[] = {{"Specular", "Beam"}};
        constexpr Channel kLaserChannels[] = {
            {"Roll", "Beam", {}, {}, 128}, {"Beam Count", "Beam"}, {"Fan Angle", "Beam"},
            {"Beam Length", "Beam"}, {"Beam Radius", "Beam"},
        };
        constexpr Channel kControlChannels[] = {
            {"Grand Master", "Intensity", "IntensityMasterDimmer", {}, 255},
            {"Global Takeover", "Intensity", {}, {}, -1, 0, true},
        };

        struct Layout
        {
            std::string_view model;
            std::string_view type;
            std::span<const Channel> base;
            std::span<const Channel> extra;

            constexpr size_t Width() const { return base.size() + extra.size(); }
        };
        constexpr Layout kLayouts[] = {
            {"MovingHead", "Moving Head", kCommonChannels, kHeadChannels},
            {"Wash", "Color Changer", std::span(kCommonChannels).first<5>(), {}},
            {"PlainLight", "Other", kCommonChannels, kPlainChannels},
            {"Laser", "Laser", kCommonChannels, kLaserChannels},
        };
        constexpr Layout kControlLayout{"Control", "Other", kControlChannels, {}};

        const Layout* FindLayout(Kind kind)
        {
            const auto index = static_cast<size_t>(kind);
            return index < std::size(kLayouts) ? &kLayouts[index] : nullptr;
        }

        constexpr std::string_view kCreator =
            "  <Creator><Name>Q Light Controller Plus</Name><Version>4.14.4</Version>"
            "<Author>GakuMotion</Author></Creator>\n";

        void WriteEscaped(std::ostream& out, std::string_view value)
        {
            for (const char character : value)
            {
                switch (character)
                {
                case '<': out << "&lt;"; break;
                case '>': out << "&gt;"; break;
                case '&': out << "&amp;"; break;
                default:
                    if (static_cast<unsigned char>(character) >= 0x20 ||
                        character == '\t' || character == '\r' || character == '\n')
                        out.put(character);
                    break;
                }
            }
        }

        void WriteChannel(std::ostream& out, const Channel& channel)
        {
            out << "  <Channel Name=\"" << channel.name << '"';
            if (!channel.preset.empty())
                out << " Preset=\"" << channel.preset << '"';
            if (channel.initial >= 0)
                out << " Default=\"" << channel.initial << '"';
            out << "><Group Byte=\"" << channel.fine << "\">" << channel.group << "</Group>";
            if (!channel.colour.empty())
                out << "<Colour>" << channel.colour << "</Colour>";
            if (channel.takeover)
                out << "<Capability Min=\"0\" Max=\"127\">Timeline</Capability>"
                       "<Capability Min=\"128\" Max=\"255\">DMX takeover</Capability>";
            out << "</Channel>\n";
        }

        void WriteDefinition(std::ostream& out, const Layout& layout)
        {
            out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE FixtureDefinition>\n"
                   "<FixtureDefinition xmlns=\"http://www.qlcplus.org/FixtureDefinition\">\n"
                << kCreator << "  <Manufacturer>GakuMotion</Manufacturer><Model>" << layout.model
                << "</Model><Type>" << layout.type << "</Type>\n";
            for (const auto& channel : layout.base)
                WriteChannel(out, channel);
            for (const auto& channel : layout.extra)
                WriteChannel(out, channel);
            out << "  <Mode Name=\"Art-Net\">\n";
            size_t slot = 0;
            for (auto group : {layout.base, layout.extra})
                for (const auto& channel : group)
                    out << "    <Channel Number=\"" << slot++ << "\">" << channel.name << "</Channel>\n";
            out << "  </Mode>\n</FixtureDefinition>\n";
        }

        void WriteFixture(std::ostream& out, const Layout& layout, std::string_view name,
                          size_t id, unsigned universe, unsigned address)
        {
            out << "    <Fixture><Manufacturer>GakuMotion</Manufacturer><Model>" << layout.model
                << "</Model><Mode>Art-Net</Mode><ID>" << id << "</ID><Name>";
            WriteEscaped(out, name);
            out << "</Name><Universe>" << universe << "</Universe><Address>" << address
                << "</Address><Channels>" << layout.Width() << "</Channels></Fixture>\n";
        }

        bool WriteFile(const std::filesystem::path& path, const auto& write)
        {
            auto temporary = path;
            temporary += ".tmp";
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out)
                return false;
            out.imbue(std::locale::classic());
            write(out);
            out.close();
            std::error_code error;
            if (out)
            {
                std::filesystem::rename(temporary, path, error);
                if (!error)
                    return true;
            }
            std::filesystem::remove(temporary, error);
            return false;
        }
    }

    size_t Width(Kind kind)
    {
        const auto* layout = FindLayout(kind);
        return layout ? layout->Width() : 0;
    }

    bool BuildPatch(std::span<Fixture> fixtures, uint16_t first, uint16_t& control)
    {
        if (fixtures.empty() || first >= kMaxPortAddress)
            return false;
        std::vector<std::pair<uint16_t, uint16_t>> addresses;
        addresses.reserve(fixtures.size());
        std::unordered_set<uint16_t> ids;
        uint16_t port = first;
        size_t used = 0;
        for (const auto& fixture : fixtures)
        {
            const size_t width = Width(fixture.kind);
            if (width == 0 || !ids.insert(fixture.id).second)
                return false;
            if (used + width > kSlots)
            {
                ++port;
                used = 0;
            }
            if (!Detail::ValidRange(first, port + 1))
                return false;
            addresses.emplace_back(port, static_cast<uint16_t>(used + 1));
            used += width;
        }
        for (size_t i = 0; i < fixtures.size(); ++i)
        {
            fixtures[i].universe = addresses[i].first;
            fixtures[i].address = addresses[i].second;
        }
        control = port + 1;
        return true;
    }

    bool ExportQlc(const std::filesystem::path& directory, std::string_view destination,
                   std::span<const Fixture> fixtures, uint16_t first, uint16_t control)
    {
        const auto ip = ParseIpv4(destination);
        if (directory.empty() || !ip || (*ip)[0] == 0 || (*ip)[0] >= 224 ||
            !Detail::ValidRange(first, control) || fixtures.empty())
            return false;
        for (const auto& fixture : fixtures)
        {
            const auto width = Width(fixture.kind);
            if (width == 0 || fixture.universe < first || fixture.universe >= control ||
                fixture.address == 0 || size_t(fixture.address - 1) + width > kSlots)
                return false;
        }

        std::error_code error;
        std::filesystem::create_directories(directory, error);
        if (error)
            return false;
        const auto writeLayout = [&](const Layout& layout) {
            const auto path = directory / ("GakuMotion-" + std::string(layout.model) + ".qxf");
            return WriteFile(path, [&](std::ostream& out) { WriteDefinition(out, layout); });
        };
        for (const auto& layout : kLayouts)
            if (!writeLayout(layout))
                return false;
        if (!writeLayout(kControlLayout))
            return false;

        return WriteFile(directory / "GakuMotion-Live.qxw", [&](std::ostream& out) {
            out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE Workspace>\n"
                   "<Workspace xmlns=\"http://www.qlcplus.org/Workspace\" CurrentWindow=\"FixtureManager\">\n"
                << kCreator << "  <Engine>\n    <InputOutputMap>\n";
            for (unsigned port = first; port <= control; ++port)
            {
                out << "      <Universe ID=\"" << port - first << "\" Name=\"GakuMotion ";
                if (port == control)
                    out << "Control";
                else
                    out << "Art-Net " << port;
                out << "\"><Output Plugin=\"ArtNet\" Line=\"0\"";
                if ((*ip)[0] == 127)
                    out << " UID=\"127.0.0.1\"";
                out << "><PluginParameters transmitMode=\"Full\" outputUni=\"" << port
                    << "\" outputIP=\"" << unsigned((*ip)[0]) << '.' << unsigned((*ip)[1]) << '.'
                    << unsigned((*ip)[2]) << '.' << unsigned((*ip)[3]) << "\"/></Output></Universe>\n";
            }
            out << "    </InputOutputMap>\n";
            for (size_t i = 0; i < fixtures.size(); ++i)
            {
                const auto& fixture = fixtures[i];
                WriteFixture(out, *FindLayout(fixture.kind), fixture.name, i,
                             fixture.universe - first, fixture.address - 1);
            }
            WriteFixture(out, kControlLayout, "GakuMotion Art-Net Control", fixtures.size(), control - first, 0);
            out << "  </Engine>\n</Workspace>\n";
        });
    }

#ifdef _WIN32
    namespace
    {
        Detail::Ipv4 Ipv4From(const sockaddr_in& endpoint)
        {
            Detail::Ipv4 ip;
            std::memcpy(ip.data(), &endpoint.sin_addr, ip.size());
            return ip;
        }

        sockaddr_in MakeEndpoint(Detail::Ipv4 ip)
        {
            sockaddr_in endpoint{};
            endpoint.sin_family = AF_INET;
            endpoint.sin_port = htons(Detail::kPort);
            std::memcpy(&endpoint.sin_addr, ip.data(), ip.size());
            return endpoint;
        }

        std::optional<Detail::Ipv4> RouteTo(const sockaddr_in& remote)
        {
            const SOCKET route = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (route == INVALID_SOCKET)
                return std::nullopt;
            sockaddr_in local{};
            int length = sizeof(local);
            const bool resolved = connect(route, reinterpret_cast<const sockaddr*>(&remote), sizeof(remote)) == 0 &&
                                  getsockname(route, reinterpret_cast<sockaddr*>(&local), &length) == 0;
            closesocket(route);
            return resolved ? std::optional{Ipv4From(local)} : std::nullopt;
        }
    }

    struct Receiver::State
    {
        State(Detail::Ipv4 bind, uint16_t first, uint16_t last)
            : bindAddress(bind), ports{first, last}, dmx(first, last) {}

        ~State()
        {
            running.store(false);
            if (worker.joinable())
                worker.join();
            if (udp != INVALID_SOCKET)
                closesocket(udp);
            if (winsock)
                WSACleanup();
        }

        bool Open()
        {
            WSADATA startup{};
            if (WSAStartup(MAKEWORD(2, 2), &startup) != 0)
                return false;
            winsock = true;
            udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (udp == INVALID_SOCKET)
                return false;
            u_long nonblocking = 1;
            if (ioctlsocket(udp, static_cast<long>(FIONBIO), &nonblocking) != 0)
                return false;
            const auto endpoint = MakeEndpoint(bindAddress);
            if (bind(udp, reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint)) != 0)
                return false;
            running.store(true);
            try
            {
                worker = std::thread([this] { Run(); });
            }
            catch (const std::system_error&)
            {
                return false;
            }
            return true;
        }

        void Snapshot(std::span<Universe> out)
        {
            std::lock_guard lock(gate);
            if (running.load())
                dmx.Snapshot(out);
            else
                for (auto& universe : out)
                    universe.length = 0;
        }

    private:
        struct Poll
        {
            Detail::Ipv4 source;
            Detail::PortRange ports;
            Detail::Time replyAt;
        };

        void QueuePoll(Detail::Ipv4 source, Detail::PortRange target, Detail::Time now)
        {
            const auto first = std::max(target.first, ports.first);
            const auto last = std::min(target.last, ports.last);
            if (first > last || source[0] == 0 || source[0] >= 224 || polls.size() >= 32)
                return;
            if (std::any_of(polls.begin(), polls.end(), [&](const Poll& poll) {
                    return poll.source == source && poll.ports.first == first && poll.ports.last == last;
                }))
                return;
            const auto delay = std::chrono::milliseconds(pollDelay(random));
            polls.push_back({source, {first, last}, now + delay});
        }

        void SendReplies(Detail::Time now)
        {
            std::erase_if(polls, [&](const Poll& poll) {
                if (now < poll.replyAt)
                    return false;
                const auto remote = MakeEndpoint(poll.source);
                const auto nodeAddress = bindAddress == Detail::Ipv4{} ? RouteTo(remote) : std::optional{bindAddress};
                if (!nodeAddress)
                    return true;
                for (auto port = poll.ports.first; port <= poll.ports.last; ++port)
                {
                    bool active = false;
                    {
                        std::lock_guard lock(gate);
                        active = dmx.HasDmx(port);
                    }
                    const auto index = static_cast<uint8_t>(port - ports.first + 1);
                    const auto reply = Detail::PollReply(*nodeAddress, port, index, active);
                    sendto(udp, reinterpret_cast<const char*>(reply.data()), static_cast<int>(reply.size()),
                           0, reinterpret_cast<const sockaddr*>(&remote), sizeof(remote));
                }
                return true;
            });
        }

        void Run() noexcept
        {
            try
            {
                std::array<uint8_t, 1536> buffer;
                while (running.load())
                {
                    const auto now = Detail::Clock::now();
                    {
                        std::lock_guard lock(gate);
                        dmx.ExpireSync(now);
                    }
                    SendReplies(now);
                    fd_set sockets;
                    FD_ZERO(&sockets);
                    FD_SET(udp, &sockets);
                    timeval timeout{0, 25'000};
                    const int ready = select(0, &sockets, nullptr, nullptr, &timeout);
                    if (ready == SOCKET_ERROR)
                        break;
                    if (ready == 0)
                        continue;
                    sockaddr_in remote{};
                    int remoteLength = sizeof(remote);
                    const int size = recvfrom(udp, reinterpret_cast<char*>(buffer.data()), static_cast<int>(buffer.size()),
                                              0, reinterpret_cast<sockaddr*>(&remote), &remoteLength);
                    if (size == SOCKET_ERROR)
                    {
                        const auto error = WSAGetLastError();
                        if (error == WSAEWOULDBLOCK || error == WSAEMSGSIZE || error == WSAECONNRESET)
                            continue;
                        break;
                    }
                    const auto packet = Detail::Parse(std::span(buffer).first(static_cast<size_t>(size)));
                    if (!packet)
                        continue;
                    const auto received = Detail::Clock::now();
                    if (packet->op == Detail::Op::Poll)
                        QueuePoll(Ipv4From(remote), packet->ports, received);
                    else
                    {
                        std::lock_guard lock(gate);
                        dmx.Accept(*packet, Ipv4From(remote), received);
                    }
                }
            }
            catch (const std::exception&)
            {
                // Stop providing DMX if the worker cannot continue.
            }
            running.store(false);
        }

        Detail::Ipv4 bindAddress;
        Detail::PortRange ports;
        Detail::DmxState dmx;
        SOCKET udp = INVALID_SOCKET;
        bool winsock = false;
        std::atomic<bool> running{false};
        std::mutex gate;
        std::thread worker;
        std::vector<Poll> polls;
        std::minstd_rand random{static_cast<unsigned>(Detail::Clock::now().time_since_epoch().count())};
        std::uniform_int_distribution<int> pollDelay{0, 900};
    };
#else
    struct Receiver::State {};
#endif

    Receiver::Receiver() = default;
    Receiver::~Receiver() = default;

    bool Receiver::Start(std::string_view bind, uint16_t first, uint16_t last)
    {
        Stop();
#ifdef _WIN32
        const auto address = ParseIpv4(bind);
        if (!address || !Detail::ValidRange(first, last))
            return false;
        auto state = std::make_unique<State>(*address, first, last);
        if (!state->Open())
            return false;
        state_ = std::move(state);
        return true;
#else
        (void)bind;
        (void)first;
        (void)last;
        return false;
#endif
    }

    void Receiver::Stop()
    {
        state_.reset();
    }

    void Receiver::Snapshot(std::span<Universe> out) const
    {
#ifdef _WIN32
        if (state_)
        {
            state_->Snapshot(out);
            return;
        }
#endif
        for (auto& universe : out)
            universe.length = 0;
    }
}
