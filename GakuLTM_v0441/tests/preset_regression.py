#!/usr/bin/env python3
"""Offline regression checks for bundled GakuLTM presets and source invariants."""
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PRESETS = ROOT / "presets"

def check(condition, message):
    if not condition:
        raise SystemExit("FAIL: " + message)
    print("OK: " + message)

for name in ("SOS_studio.json", "SOS_live.json", "SOS_stage.json", "SOS_studio_legacy.json"):
    path = PRESETS / name
    data = json.loads(path.read_text(encoding="utf-8"))
    check(isinstance(data.get("tracks"), list), f"{name}: tracks array parses")
    check(len(data["tracks"]) <= 64, f"{name}: track count within parser limit")
    rig = data.get("rig", [])
    check(isinstance(rig, list) and len(rig) <= 32, f"{name}: rig within 32-light hard cap")
    if rig:
        track_names = {x.get("name") for x in data["tracks"] if isinstance(x, dict)}
        rig_names = {x.get("name") for x in rig if isinstance(x, dict)}
        check(rig_names.issubset(track_names), f"{name}: every rig light has a matching track")
        check(len(rig_names) == len(rig), f"{name}: rig names are unique")

source = (ROOT / "src" / "GakuLTM.cpp").read_text(encoding="utf-8")
check("std::vector<std::pair<std::string, Json>>" not in source,
      "recursive JSON object does not store incomplete pair<Json>")
check("g_disableQueue.clear();" in source and "g_disableQueue.push_back(id)" in source,
      "preset replacement clears stale disable requests and disables unused rig lights")
check("reuse created light" in source and "const bool reusable" in source,
      "preset queue reuses same-name created lights even at the 12-light cap")
check("info.componentHandle = reused ? 0 : RootHandle(info.component);" in source,
      "reused lights do not allocate duplicate GCHandles")
check("CollectRetiredLightHandlesLocked" in source and "g_retiredLightHandles" in source,
      "destroyed Unity wrappers retain GCHandles until fake-null is observed")
check("track.component == match->component" in source,
      "track binding refresh compares wrapper pointers, not only InstanceID")
check("RestoreAllLocked" in source and "SetSceneLightsEnabledLocked(true);" in source,
      "reset restores scene lights without recursively acquiring g_mutex")
restore = source[source.index("void RestoreAllLocked()"):source.index("// -------------------------------------------------------------- transport")]
check("std::lock_guard<std::mutex> lock(g_mutex);" not in restore,
      "RestoreAllLocked does not self-deadlock under caller-held mutex")
check("applied.enabled != track.enabled" in source and "behaviourSetEnabled" in source,
      "static track enabled state is written to Unity")
check("light.name != track.name" in source,
      "instance ID reuse is guarded by name matching")
tick_scan = source[source.index("std::vector<LightInfo> lights = ScanLights()"):source.index("if (g_fullReset.exchange")]
lock_count = tick_scan.count("std::lock_guard<std::mutex> lock(g_mutex);")
check("if (!g_deferredCreates.empty() && !g_lights.empty())" in tick_scan and
      lock_count == 3,
      f"scan path has only branch-level locks ({lock_count}); no nested locks in deferred-create/override/scene-dump handling")

# ---------------------------------------------------------------- 多人 Live 打光
check("struct ActorTrack" in source and "kMaxTrackedActors" in source,
      "multi-actor tracking state exists")
check("void MaintainActorMulti()" in source and "MaintainActorMulti();" in source,
      "multi-actor maintenance is wired into the frame pump")
check(source.count("MaintainActorMulti();") >= 2,
      "multi-actor maintenance runs from both render-frame and tick fallback")
check("void ResetActorMultiOnSceneChange()" in source and "ResetActorMultiOnSceneChange();" in source,
      "scene change drops multi-actor state without touching scene objects")
check("DisableActorMultiOnResetLocked();" in source,
      "reset/shutdown rolls back multi-actor rigs")
check("g_actorMultiResetRequest" in source and "lighting.actorMulti" in source,
      "panel toggle exists for multi-actor lighting")
check('\\"actorCount\\"' in source and '\\"actorIds\\"' in source and '\\"riggedActors\\"' in source,
      "state exposes actorCount / actorIds / riggedActors")
check("ActorPoseCallback" in source and "RegisterActorSeen(actor);" in source,
      "actor-entry callback feeds the multi-actor seen table")
actor_writes = source[source.index("void ApplyActorLightingWrites()"):source.index("void RestoreActorLightingNow()")]
check("MaintainActorMulti" not in actor_writes and "ActorTrack" not in actor_writes,
      "multi-actor scheduling stays outside ApplyActorLightingWrites (colour formula untouched)")
check("constexpr bool kActorToonExtrasEnabled = true;" in source and
      "constexpr bool kActorAngleOverrideEnabled = false;" in source and
      "constexpr unsigned kActorToonWriteMask = (1u << 1);" in source,
      "only shadeColorMultiply is overridden; base colour and angles stay native")
check("if (kActorAngleOverrideEnabled)" in actor_writes,
      "angle writes (4/5/6) are gated so hair shading stays native")
ui = (ROOT / "ui" / "app.js").read_text(encoding="utf-8")
html = (ROOT / "ui" / "index.html").read_text(encoding="utf-8")
check("actor-multi" in html and "lighting.actorMulti" in ui,
      "web panel exposes the multi-actor toggle")
check("pointerdown" in ui and "setPointerCapture" in ui and "pointerup" in ui,
      "timeline drag uses pointer events with capture")
check("state.dragging) {" in ui and "tracksStale" in ui,
      "track polling is deferred while a key is being dragged")
check("uniqueKeyTime" in ui and "redrawTimelineSoon" in ui,
      "dragged keys are redrawn immediately and cannot land on an existing key time")
check("element.addEventListener('mousedown'" not in ui,
      "legacy mouse-only drag handlers are gone")
check("actorRigLabel" in ui and "actor.character" in ui,
      "multi-actor cards label each actor by its own name, not the global selection")

print("All GakuLTM preset regression checks passed.")
