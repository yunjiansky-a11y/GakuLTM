// SPDX-License-Identifier: MIT
#pragma once
#include "GakuPlugin.h"

#define GAKU_STAGE_LIGHTING_STATE_SERVICE "gakustage.lighting-state/v1"
#define GAKU_STAGE_LIGHTING_STATE_VERSION 1u

struct GakuStageLightingSnapshotV1 {
    uint32_t abiVersion;
    uint32_t structSize;
    int32_t environmentScene;
    int32_t timelineScene;
    uint32_t requestedLightingTracks; // Light, EquipmentController and Gobo bits.
    uint32_t availableLightingTracks;
    uint32_t availableLightingGroups;
    uint32_t requestedLightingGroups;
};

struct GakuStageLightingStateV1 {
    uint32_t abiVersion;
    uint32_t structSize;
    // Read outside Stage callbacks. Scene handles describe the current mount only.
    // Track/group masks are configuration, not confirmation of exclusive control.
    GakuStatus (*getSnapshot)(uint32_t size, GakuStageLightingSnapshotV1* snapshot);
};
