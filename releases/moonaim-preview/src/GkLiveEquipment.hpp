#pragma once

#include "GakuMotionLiveEquipment.h"
#include "GkArtNet.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>

namespace GakuMotion::live_equipment
{
    using Override = GakuMotionLiveFixtureOverrideV1;
    using ArtNet::Kind;

    // DMM 2026-11-08 dump: LiveEquipmentController.InitializeArray, LiveEquipmentAnimationData.
    constexpr std::size_t SlotCount = 448;
    struct AnimationSlot
    {
        int32_t flags, jobType, instance;
        float intensity;
        std::array<float, 4> color;
        float bpmTime, yaw, pitch, roll, lookBlend;
        std::array<float, 3> position;
        std::array<float, 4> lookAt, light;
        std::array<int32_t, 4> valueInt;
        std::array<float, 4> valueFloat;
    };
    static_assert(sizeof(AnimationSlot) == 0x80 && alignof(AnimationSlot) == alignof(float));

    // DMM 2026-11-08 dump: LiveEquipmentStreamJobType, EquipmentValueType.
    constexpr int LightJob = 10, LaserJob = 11;
    constexpr int Intensity = 16, Color = 32, Yaw = 128, Pitch = 256, Roll = 512;
    constexpr int Position = 1, Blend = 1024, Rotate = 2048, RotateWithoutRoll = 4096;
    constexpr int LookAt = Position | Blend | Rotate | RotateWithoutRoll;

    struct Angles { float pan{}, tilt{}, roll{}; };

    constexpr uint32_t SupportedFields(Kind kind)
    {
        constexpr uint32_t light = GAKU_LIVE_FIXTURE_INTENSITY | GAKU_LIVE_FIXTURE_COLOR;
        constexpr uint32_t aimed = light | GAKU_LIVE_FIXTURE_PAN_TILT;
        switch (kind)
        {
        case Kind::MovingHead:
            return aimed | GAKU_LIVE_FIXTURE_SPOT_ANGLE | GAKU_LIVE_FIXTURE_BEAM_LENGTH |
                GAKU_LIVE_FIXTURE_FRESNEL | GAKU_LIVE_FIXTURE_BEAM_NOISE | GAKU_LIVE_FIXTURE_REAL_LIGHT |
                GAKU_LIVE_FIXTURE_SPECULAR;
        case Kind::Wash: return light;
        case Kind::PlainLight: return aimed | GAKU_LIVE_FIXTURE_SPECULAR;
        case Kind::Laser:
            return aimed | GAKU_LIVE_FIXTURE_ROLL | GAKU_LIVE_FIXTURE_BEAM_COUNT |
                GAKU_LIVE_FIXTURE_FAN_ANGLE | GAKU_LIVE_FIXTURE_BEAM_LENGTH | GAKU_LIVE_FIXTURE_BEAM_RADIUS;
        }
        return 0;
    }

    constexpr float IntensityLimit(Kind kind)
    {
        if (kind == Kind::PlainLight) return 400.f;
        return kind == Kind::Laser ? 2.f : 3.f;
    }

    inline bool Validate(const Override& value, Kind kind)
    {
        const auto has = [&](uint32_t field) { return (value.fields & field) != 0; };
        const auto within = [](float x, float min, float max) { return x >= min && x <= max; };
        return (value.fields & ~SupportedFields(kind)) == 0 &&
            (!has(GAKU_LIVE_FIXTURE_INTENSITY) || within(value.intensity, 0, IntensityLimit(kind))) &&
            (!has(GAKU_LIVE_FIXTURE_COLOR) || std::all_of(std::begin(value.color), std::end(value.color),
                [&](float x) { return within(x, 0, 1); })) &&
            (!has(GAKU_LIVE_FIXTURE_PAN_TILT) || (within(value.panDegrees, -180, 180) && within(value.tiltDegrees, -180, 180))) &&
            (!has(GAKU_LIVE_FIXTURE_ROLL) || within(value.rollDegrees, -360, 360)) &&
            (!has(GAKU_LIVE_FIXTURE_SPOT_ANGLE) || within(value.spotAngleDegrees, 1, 90)) &&
            (!has(GAKU_LIVE_FIXTURE_BEAM_LENGTH) || (kind == Kind::Laser ? within(value.beamLengthMetres, 1, 75) : within(value.beamLengthMetres, 0.1f, 100))) &&
            (!has(GAKU_LIVE_FIXTURE_FRESNEL) || within(value.fresnel, 0.011f, 1)) &&
            (!has(GAKU_LIVE_FIXTURE_BEAM_NOISE) || within(value.beamNoise, 0, 1)) &&
            (!has(GAKU_LIVE_FIXTURE_REAL_LIGHT) || within(value.realLightIntensity, 0, 50)) &&
            (!has(GAKU_LIVE_FIXTURE_SPECULAR) || within(value.specular, 0, 1)) &&
            (!has(GAKU_LIVE_FIXTURE_BEAM_COUNT) || value.beamCount <= 16) &&
            (!has(GAKU_LIVE_FIXTURE_FAN_ANGLE) || within(value.fanAngleDegrees, 0, 120)) &&
            (!has(GAKU_LIVE_FIXTURE_BEAM_RADIUS) || within(value.beamRadiusMillimetres, 1, 20));
    }

    // DMM 2026-11-08 dump: EquipmentValueType, LiveEquipmentStreamJob.Execute,
    // LiveEquipmentStreamJobUtility.ConvertLight/ConvertLaser and each device OnApply.
    inline bool Apply(AnimationSlot& slot, Kind kind, Angles reference, const Override& value)
    {
        if (!value.fields) return false;
        const int expectedJob = kind == Kind::Laser ? LaserJob : LightJob;
        if (slot.jobType != expectedJob && slot.jobType != 0) return false;
        if (slot.jobType == 0)
        {
            slot.jobType = expectedJob;
            // An otherwise idle slot starts dark. Its base aim comes from the
            // fixture's pivots so an intensity-only command can light it.
            slot.flags = Intensity | Color | Yaw | Pitch | Roll;
            slot.intensity = 0;
            slot.color = {1, 1, 1, 1};
            slot.yaw = reference.pan / 90.f;
            slot.pitch = reference.tilt / 90.f;
            slot.roll = reference.roll / 360.f;
        }
        const auto has = [&](uint32_t field) { return (value.fields & field) != 0; };
        if (has(GAKU_LIVE_FIXTURE_INTENSITY))
        {
            slot.flags |= Intensity;
            slot.intensity = value.intensity;
        }
        if (has(GAKU_LIVE_FIXTURE_COLOR))
        {
            slot.flags |= Color;
            std::copy(std::begin(value.color), std::end(value.color), slot.color.begin());
        }
        if (has(GAKU_LIVE_FIXTURE_PAN_TILT))
        {
            slot.flags = (slot.flags & ~LookAt) | Yaw | Pitch;
            slot.lookBlend = 0;
            slot.yaw = (reference.pan + value.panDegrees) / 90.f;
            slot.pitch = (reference.tilt + value.tiltDegrees) / 90.f;
        }
        if (has(GAKU_LIVE_FIXTURE_ROLL))
        {
            slot.flags |= Roll;
            slot.roll = (reference.roll + value.rollDegrees) / 360.f;
        }
        if (has(GAKU_LIVE_FIXTURE_SPOT_ANGLE)) slot.valueInt[3] = std::lround(value.spotAngleDegrees);
        if (has(GAKU_LIVE_FIXTURE_BEAM_LENGTH))
        {
            if (kind == Kind::Laser) slot.valueInt[2] = std::lround(1000.f * value.beamLengthMetres);
            else slot.valueFloat[2] = value.beamLengthMetres;
        }
        if (has(GAKU_LIVE_FIXTURE_FRESNEL)) slot.valueFloat[0] = value.fresnel;
        if (has(GAKU_LIVE_FIXTURE_BEAM_NOISE)) slot.valueFloat[3] = value.beamNoise;
        if (has(GAKU_LIVE_FIXTURE_REAL_LIGHT)) slot.light[0] = value.realLightIntensity;
        if (has(GAKU_LIVE_FIXTURE_SPECULAR)) slot.light[1] = value.specular;
        if (has(GAKU_LIVE_FIXTURE_BEAM_COUNT))
            slot.valueInt[0] = (slot.valueInt[0] & ~0x00ff0000) | static_cast<int32_t>(value.beamCount << 16);
        if (has(GAKU_LIVE_FIXTURE_FAN_ANGLE)) slot.valueInt[3] = std::lround(value.fanAngleDegrees);
        if (has(GAKU_LIVE_FIXTURE_BEAM_RADIUS)) slot.valueInt[1] = std::lround(value.beamRadiusMillimetres);
        return true;
    }

    inline float Unit(uint8_t value) { return value / 255.f; }
    inline float Aim(uint8_t coarse, uint8_t fine)
    {
        const int centered = int(coarse) * 256 + fine - 32768;
        return 180.f * centered / (centered < 0 ? 32768.f : 32767.f);
    }

    inline Override Decode(Kind kind, std::span<const uint8_t> slots, float master, bool takeAll)
    {
        Override result{};
        const size_t width = ArtNet::Width(kind);
        if (!width || slots.size() < width || (!takeAll && slots[0] < 128)) return result;
        result.fields = SupportedFields(kind);
        const float dimmer = Unit(slots[1]);
        result.intensity = IntensityLimit(kind) * dimmer * master;
        if (kind == Kind::PlainLight) result.intensity *= dimmer;
        result.color[0] = Unit(slots[2]);
        result.color[1] = Unit(slots[3]);
        result.color[2] = Unit(slots[4]);
        result.color[3] = 1;
        if (kind == Kind::Wash) return result;
        result.panDegrees = Aim(slots[5], slots[6]);
        result.tiltDegrees = Aim(slots[7], slots[8]);
        switch (kind)
        {
        case Kind::MovingHead:
            result.spotAngleDegrees = 1 + 89 * Unit(slots[9]);
            result.beamLengthMetres = 0.1f + 99.9f * Unit(slots[10]);
            result.fresnel = 0.011f + 0.989f * Unit(slots[11]);
            result.beamNoise = Unit(slots[12]);
            result.realLightIntensity = 50 * Unit(slots[13]) * master;
            result.specular = Unit(slots[14]);
            break;
        case Kind::PlainLight:
            result.specular = Unit(slots[9]);
            break;
        case Kind::Laser:
        {
            const int roll = int(slots[9]) - 128;
            result.rollDegrees = 360.f * roll / (roll < 0 ? 128.f : 127.f);
            result.beamCount = static_cast<uint32_t>(std::lround(16 * Unit(slots[10])));
            result.fanAngleDegrees = 120 * Unit(slots[11]);
            result.beamLengthMetres = 1 + 74 * Unit(slots[12]);
            result.beamRadiusMillimetres = 1 + 19 * Unit(slots[13]);
            break;
        }
        case Kind::Wash: break;
        }
        return result;
    }
}
