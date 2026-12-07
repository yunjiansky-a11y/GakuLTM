"""LTM 预设 ↔ Blender 灯光 双向转换器

LTM 预设结构（presets/*.json）：
  rig[]:   name / offset[x,y,z] / rotation[pitch,yaw,roll] / color[r,g,b] /
           intensity / range / angle / kind("spot"|"point")
  tracks[]: name + keys[{t, en, color, int}]

用法（在 Blender 里）：
  # 1) 预设 → 灯光（先导入 PMX，再运行）
  blender -b -P ltm_bridge.py -- --mode preset2blender --preset preset.json --energy-scale 60

  # 2) 灯光 → 预设（把当前 Blender 里以 LTM_ 开头的灯导出成预设）
  blender -b -P ltm_bridge.py -- --mode blender2preset --out out.json
"""

import argparse
import json
import math
import os
import sys

import bpy
from mathutils import Matrix, Quaternion, Vector
from bisect import bisect_right

# Unity x/right, y/up, z/forward maps to the PMX portrait's front at Blender -Y.
UNITY_TO_PORTRAIT = Matrix(((1, 0, 0), (0, 0, 1), (0, 1, 0)))
LIGHT_LOCAL_TO_UNITY = Matrix(((1, 0, 0), (0, 1, 0), (0, 0, -1)))


def unity_rotation(angles):
    x, y, z = map(math.radians, angles)
    return Quaternion((0, 1, 0), y) @ Quaternion((1, 0, 0), x) @ Quaternion((0, 0, 1), z)


class LightTrack:
    def __init__(self, rig, keys, gain):
        self.rig = rig
        # Match the plugin: the final entry at each exact timestamp wins.
        by_time = {key['t']: key for key in keys}
        self.keys = [by_time[time] for time in sorted(by_time)]
        self.times = [key['t'] for key in self.keys]
        self.gain = gain
        self.cap = 6 if 'beam' in rig['name'].lower() else 80
        self.rotation = unity_rotation(rig.get('rotation', [0, 0, 0]))
        self.rotations = [unity_rotation(key['rot']) if 'rot' in key else None for key in self.keys]

    def sample(self, seconds, *, mask_disabled=True):
        rig = self.rig
        color, intensity, rotation, enabled = rig['color'], rig['intensity'], self.rotation, True
        if self.keys:
            # Allow the same decimal round-trip tolerance as the native sampler.
            cue_time = seconds + 1e-12 if seconds > self.times[0] else seconds
            right = bisect_right(self.times, cue_time)
            i = max(0, right - 1)
            j = min(len(self.keys) - 1, right)
            a, b = self.keys[i], self.keys[j]
            span = b['t'] - a['t']
            fraction = min(1.0, max(0.0, (seconds - a['t']) / span)) if span > 1e-9 else 0
            enabled = a.get('en', True)
            values = [key for key in (a, b) if key.get('int', -1) >= 0]
            if values:
                color = values[0].get('color', color)
                intensity = values[0]['int']
            if len(values) == 2:
                color = tuple(x + (y - x) * fraction for x, y in zip(color, b.get('color', color)))
                intensity += (b['int'] - intensity) * fraction
            qa, qb = self.rotations[i], self.rotations[j]
            rotation = qa.slerp(qb, fraction) if qa is not None and qb is not None else (qa or qb or rotation)
        watts = min(self.cap, max(0, intensity * self.gain)) if enabled or not mask_disabled else 0
        matrix = UNITY_TO_PORTRAIT @ rotation.to_matrix() @ LIGHT_LOCAL_TO_UNITY
        return color, watts, matrix.to_quaternion(), enabled


DEFAULT_ENERGY_SCALE = 60.0   # 游戏 intensity → Blender Watt 的经验系数
FPS = 30


def scene_mesh_center():
    meshes = [o for o in bpy.context.scene.objects if o.type == "MESH"]
    if not meshes:
        return Vector((0, 0, 0)), 1.0
    points = [o.matrix_world @ Vector(c) for o in meshes for c in o.bound_box]
    min_v = Vector((min(p.x for p in points), min(p.y for p in points), min(p.z for p in points)))
    max_v = Vector((max(p.x for p in points), max(p.y for p in points), max(p.z for p in points)))
    center = (min_v + max_v) / 2.0
    size = max((max_v - min_v).length, 0.1)
    return center, size


def clear_ltm_lights():
    for obj in list(bpy.data.objects):
        if obj.type == "LIGHT" and obj.name.startswith("LTM_"):
            bpy.data.objects.remove(obj, do_unlink=True)


def make_light(rig, center, energy_scale, aim=None):
    name = "LTM_" + str(rig.get("name", "Light")).replace(" ", "_")
    kind = rig.get("kind", "spot")
    light_data = bpy.data.lights.new(name=name, type="SPOT" if kind == "spot" else "POINT")
    light_data.color = tuple(rig.get("color", [1, 1, 1])[:3])
    light_data.energy = float(rig.get("intensity", 1.0)) * energy_scale
    if kind == "spot":
        light_data.spot_size = math.radians(float(rig.get("angle", 45)))
        light_data.spot_blend = 0.5
        light_data.shadow_soft_size = max(float(rig.get("range", 10)) * 0.02, 0.05)
    else:
        light_data.shadow_soft_size = 0.3

    obj = bpy.data.objects.new(name, light_data)
    # 游戏是 Y-up，Blender 是 Z-up：(x, y_up, z) -> (x, -z, y_up)
    ox, oy, oz = (rig.get("offset") or [0, 5, 0])[:3]
    obj.location = center + Vector((ox, -oz, oy))
    bpy.context.collection.objects.link(obj)

    target = aim if aim is not None else center
    obj.rotation_mode = "QUATERNION"
    obj.rotation_quaternion = (target - obj.location).to_track_quat("-Z", "Y")
    return obj


def apply_track_keys(light_obj, track, energy_scale, base_intensity):
    keys = track.get("keys") or []
    if not keys:
        return
    light_data = light_obj.data
    for key in keys:
        frame = int(round(float(key.get("t", 0.0)) * FPS)) + 1
        color = key.get("color") or [1, 1, 1]
        light_data.color = tuple(color[:3])
        light_data.keyframe_insert("color", frame=frame)
        mult = float(key.get("int", 1.0))
        light_data.energy = base_intensity * energy_scale * mult
        light_data.keyframe_insert("energy", frame=frame)
        if not key.get("en", True):
            light_data.energy = 0.0
            light_data.keyframe_insert("energy", frame=frame)


def preset_to_blender(preset_path, energy_scale):
    with open(preset_path, encoding="utf-8") as handle:
        preset = json.load(handle)

    center, size = scene_mesh_center()
    # 瞄准点抬到胸口/脸附近，否则面部全是阴影
    aim = center + Vector((0.0, 0.0, size * 0.22))
    clear_ltm_lights()

    created = 0
    for rig in preset.get("rig", []):
        light_obj = make_light(rig, center, energy_scale, aim)
        created += 1
        track = next((t for t in preset.get("tracks", []) if t.get("name") == rig.get("name")), None)
        if track:
            apply_track_keys(light_obj, track, energy_scale, float(rig.get("intensity", 1.0)))

    scene = bpy.context.scene
    scene.render.fps = FPS
    print(f"[ltm] preset->blender: {created} lights, center={center[:]}")
    return created


def blender_to_preset(out_path, energy_scale):
    center, _ = scene_mesh_center()
    rig = []
    tracks = []
    for obj in bpy.context.scene.objects:
        if obj.type != "LIGHT" or not obj.name.startswith("LTM_"):
            continue
        data = obj.data
        offset = obj.location - center
        is_spot = data.type == "SPOT"
        rig.append({
            "name": obj.name[4:].replace("_", " "),
            "offset": [round(offset.x, 3), round(offset.y, 3), round(offset.z, 3)],
            "rotation": [0.0, 0.0, 0.0],
            "color": [round(c, 4) for c in data.color],
            "intensity": round(data.energy / energy_scale, 3),
            "range": 30.0,
            "angle": round(math.degrees(data.spot_size), 2) if is_spot else 45.0,
            "kind": "spot" if is_spot else "point",
        })
        keys = []
        action = data.animation_data.action if data.animation_data else None
        if action:
            for fcurve in action.fcurves:
                for point in fcurve.keyframe_points:
                    t = round((point.co[0] - 1) / FPS, 3)
                    existing = next((k for k in keys if abs(k["t"] - t) < 1e-6), None)
                    if not existing:
                        existing = {"t": t, "en": True, "color": [1, 1, 1], "int": 1.0}
                        keys.append(existing)
            keys.sort(key=lambda k: k["t"])
        if keys:
            tracks.append({"name": obj.name[4:].replace("_", " "), "keys": keys})

    preset = {
        "follow": True,
        "scene": "studio",
        "lightMode": "clean",
        "rigDistance": 10.0,
        "actorLighting": {"enabled": True, "additive": 0.25, "strength": 1.0, "rimPower": 3.5,
                          "color": [1.0, 1.0, 1.0]},
        "gain": 14.0,
        "disableSceneLights": False,
        "rig": rig,
        "tracks": tracks,
    }
    os.makedirs(os.path.dirname(os.path.abspath(out_path)) or ".", exist_ok=True)
    with open(out_path, "w", encoding="utf-8") as handle:
        json.dump(preset, handle, ensure_ascii=False, indent=1)
    print(f"[ltm] blender->preset: {len(rig)} lights, {len(tracks)} tracks -> {out_path}")


def parse_args():
    argv = sys.argv
    argv = argv[argv.index("--") + 1:] if "--" in argv else []
    parser = argparse.ArgumentParser()
    parser.add_argument("--mode", choices=["preset2blender", "blender2preset"], required=True)
    parser.add_argument("--preset", help="LTM 预设 JSON 路径（preset2blender）")
    parser.add_argument("--out", help="输出预设 JSON 路径（blender2preset）")
    parser.add_argument("--energy-scale", type=float, default=DEFAULT_ENERGY_SCALE)
    return parser.parse_args(argv)


if __name__ == "__main__":
    args = parse_args()
    if args.mode == "preset2blender":
        if not args.preset:
            raise SystemExit("缺少 --preset")
        preset_to_blender(args.preset, args.energy_scale)
    else:
        if not args.out:
            raise SystemExit("缺少 --out")
        blender_to_preset(args.out, args.energy_scale)
