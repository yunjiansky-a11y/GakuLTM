// SPDX-License-Identifier: MIT
#pragma once
#include "GakuPlugin.h"

#define GAKU_STAGE_LIGHTING_LEASE_SERVICE "gakustage.lighting-lease/v1"
#define GAKU_STAGE_LIGHTING_LEASE_VERSION 1u

struct GakuStageLightingLeaseV1 {
    uint32_t abiVersion;
    uint32_t structSize;
    // Unity main thread only. A token is valid for this timeline scene until release or unmount.
    GakuStatus (*acquire)(int32_t scene, int32_t light, int32_t beam, uint64_t* token);
    GakuStatus (*validate)(int32_t scene, uint64_t token);
    GakuStatus (*release)(uint64_t token);
};

#define GAKU_STAGE_LIGHTING_FIXTURES_SERVICE "gakustage.lighting-fixtures/v1"

struct GakuStageLightingFixtureV1 {
    int32_t light;
    int32_t beam;
};

struct GakuStageLightingFixturesV1 {
    uint32_t abiVersion;
    uint32_t structSize;
    GakuStatus (*enumerate)(int32_t scene, uint32_t capacity, GakuStageLightingFixtureV1* fixtures, uint32_t* count);
};
