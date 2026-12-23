#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace GakuMotion::ArtNet
{
    inline constexpr uint16_t kMaxPortAddress = 0x7fff;
    inline constexpr size_t kSlots = 512;

    enum class Kind { MovingHead, Wash, PlainLight, Laser };

    struct Fixture
    {
        uint16_t id;
        Kind kind;
        std::string name;
        uint16_t universe = 0;
        uint16_t address = 0; // DMX slot, 1–512
    };

    struct Universe
    {
        std::array<uint8_t, kSlots> slots{};
        size_t length = 0;
    };

    size_t Width(Kind kind);
    bool BuildPatch(std::span<Fixture> fixtures, uint16_t first, uint16_t& control);

    // The runtime owns one receiver, starts/stops it on its update thread, and
    // reads a coherent snapshot in ascending Port-Address order.
    class Receiver
    {
    public:
        Receiver();
        ~Receiver();
        Receiver(const Receiver&) = delete;
        Receiver& operator=(const Receiver&) = delete;

        bool Start(std::string_view bind, uint16_t first, uint16_t last);
        void Stop();
        void Snapshot(std::span<Universe> out) const;

    private:
        struct State;
        std::unique_ptr<State> state_;
    };

    bool ExportQlc(const std::filesystem::path& directory, std::string_view destination,
                   std::span<const Fixture> fixtures, uint16_t first, uint16_t control);
}
