// SPDX-License-Identifier: MIT
#pragma once

#include "GakuPlugin.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAKU_SERVICE_MOTION_LIVE_EQUIPMENT "gakumotion.live-equipment/v1"
#define GAKU_MOTION_LIVE_EQUIPMENT_VERSION 1u

#define GAKU_LIVE_FIXTURE_MOVING_HEAD 0u
#define GAKU_LIVE_FIXTURE_WASH 1u
#define GAKU_LIVE_FIXTURE_PLAIN_LIGHT 2u
#define GAKU_LIVE_FIXTURE_LASER 3u

#define GAKU_LIVE_FIXTURE_INTENSITY (1u << 0)
#define GAKU_LIVE_FIXTURE_COLOR (1u << 1)
#define GAKU_LIVE_FIXTURE_PAN_TILT (1u << 2)
#define GAKU_LIVE_FIXTURE_ROLL (1u << 3)
#define GAKU_LIVE_FIXTURE_SPOT_ANGLE (1u << 4)
#define GAKU_LIVE_FIXTURE_BEAM_LENGTH (1u << 5)
#define GAKU_LIVE_FIXTURE_FRESNEL (1u << 6)
#define GAKU_LIVE_FIXTURE_BEAM_NOISE (1u << 7)
#define GAKU_LIVE_FIXTURE_REAL_LIGHT (1u << 8)
#define GAKU_LIVE_FIXTURE_SPECULAR (1u << 9)
#define GAKU_LIVE_FIXTURE_BEAM_COUNT (1u << 10)
#define GAKU_LIVE_FIXTURE_FAN_ANGLE (1u << 11)
#define GAKU_LIVE_FIXTURE_BEAM_RADIUS (1u << 12)

typedef struct GakuMotionLiveEquipmentStateV1 {
    uint32_t structSize;
    uint32_t fixtureCount;
    uint64_t generation;
    uint32_t artNetListening;
    uint32_t artNetPatchReady;
} GakuMotionLiveEquipmentStateV1;

typedef struct GakuMotionLiveFixtureV1 {
    uint32_t structSize;
    uint32_t id;
    uint32_t kind;
    uint32_t supportedFields;
    uint16_t universe; // Art-Net Port-Address
    uint16_t address;  // DMX slot, one-based. Zero when a patch is unavailable.
    char name[256];    // UTF-8
} GakuMotionLiveFixtureV1;

typedef struct GakuMotionLiveFixtureOverrideV1 {
    uint32_t structSize;
    uint32_t fields;
    float intensity;
    float color[4];     // Linear RGBA
    float panDegrees;   // Relative to the pivot at discovery
    float tiltDegrees;  // Positive tilts upward
    float rollDegrees;
    float spotAngleDegrees;
    float beamLengthMetres;
    float fresnel;
    float beamNoise;
    float realLightIntensity;
    float specular;
    uint32_t beamCount;
    float fanAngleDegrees;
    float beamRadiusMillimetres;
} GakuMotionLiveFixtureOverrideV1;

// Value-only calls are thread-safe. Use one generation across a fixture scan
// and updates. Retired generations return GAKU_E_CONFLICT. A set replaces the
// fixture's manual fields. A zero mask releases it to Art-Net or the timeline.
// Request an export to the plugin's live-equipment directory on the next tick.
typedef struct GakuMotionLiveEquipmentServiceV1 {
    uint32_t abiVersion;
    uint32_t structSize;
    void* context;
    GakuStatus (*getState)(void* context, GakuMotionLiveEquipmentStateV1* output);
    GakuStatus (*readFixture)(void* context, uint64_t generation, uint32_t index,
        GakuMotionLiveFixtureV1* output);
    GakuStatus (*setFixture)(void* context, uint64_t generation, uint32_t id,
        const GakuMotionLiveFixtureOverrideV1* value);
    GakuStatus (*requestQlcExport)(void* context, uint64_t generation);
} GakuMotionLiveEquipmentServiceV1;

#ifdef __cplusplus
}
#endif
