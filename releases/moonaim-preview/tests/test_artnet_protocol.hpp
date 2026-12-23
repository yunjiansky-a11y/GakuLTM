#pragma once

#include "GkArtNetProtocol.hpp"

static void TestArtNetProtocol()
{
    BeginTest("Art-Net revision 14 discovery, sequencing and synchronization");
    namespace Wire = GakuMotion::ArtNet::Detail;
    using GakuMotion::ArtNet::Universe;
    const auto header = [](auto& bytes, uint8_t op) {
        std::copy(Wire::kId.begin(), Wire::kId.end(), bytes.begin());
        bytes[9] = op;
        bytes[11] = 14;
    };

    std::array<uint8_t, 18> poll{};
    header(poll, 0x20);
    Check(Wire::Parse(std::span(poll).first(14)).has_value(), "legacy ArtPoll is six bytes after signature");
    poll[12] = 0x20;
    poll[14] = 0x12;
    poll[15] = 0x80;
    poll[16] = 0x12;
    poll[17] = 0x7f;
    const auto targeted = Wire::Parse(poll);
    Check(targeted && targeted->ports.first == 0x127f && targeted->ports.last == 0x1280 &&
          !Wire::Parse(std::span(poll).first(17)), "ArtPoll preserves inclusive 15-bit target bounds");
    const auto reply = Wire::PollReply({127, 0, 0, 1}, 0x127f, 2, true);
    Check(reply[9] == 0x21 && reply[10] == 127 && reply[18] == 0x12 && reply[19] == 7 &&
          reply[173] == 1 && reply[182] == 0x82 && reply[190] == 0x0f && reply[211] == 2 && reply[227] == 44,
          "ArtPollReply advertises an active output and its full address");

    std::array<uint8_t, 20> dmx{};
    header(dmx, 0x50);
    dmx[14] = 0x7f;
    dmx[15] = 0x12;
    dmx[17] = 2;
    const auto parsed = Wire::Parse(dmx);
    Check(parsed && parsed->ports.first == 0x127f && parsed->data.size() == 2 &&
          !Wire::Parse(std::span(dmx).first(19)), "ArtDmx requires a complete payload");
    std::array<uint8_t, 21> odd{};
    header(odd, 0x50);
    odd[17] = 3;
    const auto partial = Wire::Parse(odd);
    Check(partial && partial->data.size() == 3 && !Wire::Parse(std::span(odd).first(20)),
          "ArtDmx accepts odd partial-universe lengths (QLC+)");

    std::array<uint8_t, 14> sync{};
    header(sync, 0x52);
    const auto artSync = Wire::Parse(sync);
    Check(artSync.has_value(), "ArtSync accepts the standard packet");
    if (!parsed || !artSync)
        return;

    Wire::DmxState state(0x127f, 0x1280);
    constexpr Wire::Ipv4 owner{127, 0, 0, 2};
    constexpr Wire::Ipv4 foreign{127, 0, 0, 3};
    const auto now = Wire::Time{} + std::chrono::seconds(1);
    const auto send = [&](uint8_t sequence, uint8_t value, uint8_t address, Wire::Ipv4 source, Wire::Time at) {
        dmx[12] = sequence;
        dmx[14] = address;
        dmx[18] = value;
        state.Accept(*Wire::Parse(dmx), source, at);
    };

    std::array<Universe, 2> frame;
    send(255, 12, 0x7f, owner, now);
    send(1, 34, 0x7f, owner, now);
    send(255, 56, 0x7f, owner, now);
    send(1, 78, 0x7f, owner, now);
    state.Snapshot(frame);
    Check(frame[0].length == 2 && frame[0].slots[0] == 34 && frame[1].length == 0,
          "255 wraps to 1 while obsolete and duplicate sequences are discarded");

    state.Accept(*artSync, owner, now);
    send(2, 42, 0x7f, owner, now);
    send(1, 84, 0x80, owner, now);
    send(2, 60, 0x80, foreign, now);
    state.Accept(*artSync, foreign, now);
    state.Snapshot(frame);
    Check(frame[0].slots[0] == 34 && frame[1].length == 0, "foreign input cannot publish a staged sync group");
    state.Accept(*artSync, owner, now);
    state.Snapshot(frame);
    Check(frame[0].slots[0] == 42 && frame[1].length == 2 && frame[1].slots[0] == 84,
          "matching ArtSync publishes all staged universes together");

    send(3, 42, 0x80, owner, now);
    state.ExpireSync(now + Wire::kSyncTimeout);
    send(0, 21, 0x7f, foreign, now + Wire::kSyncTimeout);
    state.Snapshot(frame);
    Check(frame[0].slots[0] == 21 && frame[1].slots[0] == 42,
          "sync timeout publishes pending frames and resumes immediate input");
}
