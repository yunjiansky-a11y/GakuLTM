"""Exchange the SOS point and spot light rig with GakuLTM, using Blender 5.3."""
import argparse
import json
import math
from pathlib import Path
import sys

import bpy
from mathutils import Vector

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ltm_bridge import LIGHT_LOCAL_TO_UNITY, UNITY_TO_PORTRAIT, unity_rotation
from render_sos import PRESET, bake_lights

# Matches kHardMaxCreatedLights in GakuLTM.cpp.
MAX_EXPORTED_RIG_LIGHTS = 32


def rotation_for_game(blender_rotation):
    matrix = UNITY_TO_PORTRAIT.transposed() @ blender_rotation.to_matrix() @ LIGHT_LOCAL_TO_UNITY
    euler = matrix.to_euler('ZXY')
    return [round(math.degrees(value), 5) for value in euler]


def read_preset(path):
    preset = json.loads(path.read_text(encoding='utf-8-sig'))
    rig = preset.get('rig', [])
    if not 1 <= len(rig) <= 64 or len({r['name'] for r in rig}) != len(rig):
        raise ValueError('The preset must have 1–64 uniquely named lights')
    if any(r['kind'] not in ('point', 'spot') for r in rig):
        raise ValueError('Only LTM point and spot lights are supported')
    if any('pos' in k for t in preset.get('tracks', []) for k in t['keys']):
        raise ValueError('Absolute game-world position keyframes require a scene-specific origin')
    return preset


def extend_import_range(scene, preset):
    fps = scene.render.fps / scene.render.fps_base
    last_time = 0.0
    for track in preset.get('tracks', []):
        for key in track['keys']:
            time = key['t']
            if isinstance(time, bool) or not isinstance(time, (int, float)) or not 0 <= time <= 36000:
                raise ValueError(f"{track['name']}: keyframe time must be between 0 and 36000 seconds")
            last_time = max(last_time, time)
    # Use the same seconds calculation as the baker at the final frame.
    frame_offset = math.floor(last_time * fps)
    if frame_offset / fps < last_time:
        frame_offset += 1
    last_frame = scene.frame_start + frame_offset
    if last_frame > scene.bl_rna.properties['frame_end'].hard_max:
        raise ValueError('The preset extends beyond Blender’s maximum end frame at this frame rate')
    scene.frame_end = max(scene.frame_end, last_frame)


def register_existing(scene):
    if 'LTM preset' in scene:
        return
    preset = read_preset(PRESET)
    reference = preset['rig'][0]
    lamp = scene.objects[reference['name']]
    scene['LTM origin'] = list(lamp.location - UNITY_TO_PORTRAIT @ Vector(reference['offset']) * 0.44)
    scene['LTM distance scale'] = 0.44
    scene['LTM energy scale'] = 8.0
    scene['LTM face scale'] = 0.085
    scene['LTM preset'] = json.dumps(preset, ensure_ascii=False)
    for item in preset['rig']:
        light = scene.objects[item['name']]
        light['LTM name'] = item['name']
        light['LTM watt scale'] = 8.0 * (0.085 if 'Face' in light.name else 1)


def append_light_sample(keys, sample):
    # Extend a constant run while retaining its first and last sample.
    fields = ('en', 'int', 'color', 'rot')
    if len(keys) >= 2 and all(keys[-2][field] == keys[-1][field] == sample[field] for field in fields):
        keys[-1] = sample
    else:
        keys.append(sample)


def export_preset(scene, path, *, selected=None):
    preset = json.loads(scene['LTM preset'])
    origin = Vector(scene['LTM origin'])
    distance_scale = scene['LTM distance scale']
    gain = preset.get('gain', 1)
    fps = scene.render.fps / scene.render.fps_base
    if not all(math.isfinite(v) for v in origin) or not all(
        math.isfinite(v) and v > 0 for v in (distance_scale, gain, fps, scene['LTM energy scale'])
    ):
        raise ValueError('Export requires a finite origin and positive scales, gain and frame rate')
    objects = selected if selected is not None else [
        obj for obj in scene.objects if obj.type == 'LIGHT' and 'LTM name' in obj
    ]
    lights = {obj.get('LTM name', obj.name): obj for obj in objects}
    if not objects or len(lights) != len(objects):
        raise ValueError('Export requires uniquely named lights and at least one light')
    if len(lights) > MAX_EXPORTED_RIG_LIGHTS:
        raise ValueError(f'Export has {len(lights)} lights, exceeding the game hard limit of {MAX_EXPORTED_RIG_LIGHTS}')
    original = {rig['name']: rig for rig in preset['rig']}
    rig = []
    tracks = {name: [] for name in lights}
    base = {}
    current = scene.frame_current
    try:
        for frame in range(scene.frame_start, scene.frame_end + 1):
            scene.frame_set(frame)
            depsgraph = bpy.context.evaluated_depsgraph_get()
            for name, light in lights.items():
                evaluated = light.evaluated_get(depsgraph)
                pos, rot, _ = evaluated.matrix_world.decompose()
                data = evaluated.data
                if data.type not in ('POINT', 'SPOT'):
                    raise ValueError(f'{name}: unsupported light type {data.type}')
                angle = math.degrees(data.spot_size) if data.type == 'SPOT' else 45.0
                scale = light.get('LTM watt scale', scene['LTM energy scale'])
                if not math.isfinite(scale) or scale <= 0:
                    raise ValueError(f'{name}: light power scale must be positive and finite')
                power = data.energy / scale
                if not math.isfinite(power) or power < 0:
                    raise ValueError(f'{name}: light power must be finite and nonnegative at frame {frame}')
                limit = 6 if 'beam' in name.lower() else 80
                if power > limit + 0.0001 or power / gain > 100.0001:
                    raise ValueError(f'{name}: intensity exceeds LTM range at frame {frame}')
                intensity = round(min(limit, power) / gain, 6)
                color = [round(c, 6) for c in data.color]
                angles = rotation_for_game(rot)
                assert abs(unity_rotation(angles).dot((UNITY_TO_PORTRAIT @ rot.to_matrix() @ LIGHT_LOCAL_TO_UNITY).to_quaternion())) > 0.9999
                if name not in base:
                    base[name] = (pos.copy(), angle)
                    settings = original.get(name, {}).copy()
                    settings.pop('aim', None)
                    settings.update(name=name, offset=list(UNITY_TO_PORTRAIT @ (pos-origin) / distance_scale),
                                    rotation=angles, angle=angle, color=color, intensity=intensity,
                                    range=settings.get('range', 30), kind=data.type.lower())
                    rig.append(settings)
                initial_pos, initial_angle = base[name]
                if (pos - initial_pos).length > 0.0001 or abs(angle - initial_angle) > 0.001:
                    raise ValueError(f'{name}: animated position or cone angle cannot be exported')
                keys = tracks[name]
                # Earlier imported rigs encoded switches in energy alone.
                legacy_visibility = 'LTM name' in light and not light.get('LTM separate visibility', False)
                enabled = not evaluated.hide_render and (not legacy_visibility or power > 1e-5)
                append_light_sample(keys, {'t': (frame - scene.frame_start) / fps,
                                           'en': enabled,
                                           'int': intensity, 'color': color, 'rot': angles})
                if len(keys) > 4096:
                    raise ValueError(f'{name}: more than 4096 keyframes after compression at frame {frame}')
    finally:
        scene.frame_set(current)
    if not rig:
        raise ValueError('No lights are tagged for exchange')
    preset.update(rig=rig, tracks=[{'name': name, 'keys': keys} for name, keys in tracks.items()])
    output = json.dumps(preset, ensure_ascii=False, separators=(',', ':')).encode('utf-8')
    if len(output) > 4 * 1024 * 1024:
        raise ValueError('Generated JSON exceeds the 4 MiB LTM loader limit')
    path.write_bytes(output)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('mode', choices=('import', 'export', 'register'))
    parser.add_argument('--preset', type=Path)
    parser.add_argument('--origin', type=float, nargs=3, metavar=('X', 'Y', 'Z'))
    parser.add_argument('--distance-scale', type=float)
    parser.add_argument('--energy-scale', type=float)
    parser.add_argument('--selected', action='store_true', help='Export selected point and spot lights')
    parser.add_argument('--out', type=Path, required=True)
    options = parser.parse_args(sys.argv[sys.argv.index('--') + 1:])
    scene = bpy.context.scene
    if options.selected and options.mode != 'export':
        parser.error('--selected requires export mode')
    if options.mode == 'export' and options.selected:
        selected = [obj for obj in bpy.context.selected_objects if obj.type == 'LIGHT']
        if 'LTM preset' not in scene:
            scene['LTM preset'] = json.dumps({'gain': 1, 'follow': True, 'rig': [], 'tracks': []})
            scene['LTM origin'] = [0.0, 0.0, 0.0]
            scene['LTM distance scale'] = 1.0
            scene['LTM energy scale'] = 8.0
        if options.origin is not None:
            scene['LTM origin'] = options.origin
        if options.distance_scale is not None:
            scene['LTM distance scale'] = options.distance_scale
        if options.energy_scale is not None:
            scene['LTM energy scale'] = options.energy_scale
        export_preset(scene, options.out, selected=selected)
        return
    if options.mode != 'import':
        register_existing(scene)
    if options.mode == 'export':
        export_preset(scene, options.out)
        return
    if options.mode == 'import':
        if not options.preset:
            parser.error('--preset is required for import')
        preset = read_preset(options.preset)
        legacy_sos = 'LTM preset' in scene or all(scene.objects.get(r['name']) for r in read_preset(PRESET)['rig'])
        if legacy_sos:
            register_existing(scene)
        origin = Vector(options.origin if options.origin is not None else scene.get('LTM origin', (0, 0, 0)))
        energy = options.energy_scale if options.energy_scale is not None else scene.get('LTM energy scale', 8.0)
        distance = options.distance_scale if options.distance_scale is not None else scene.get('LTM distance scale', 1.0)
        if not all(math.isfinite(v) for v in origin) or not all(math.isfinite(v) and v > 0 for v in (energy, distance)):
            parser.error('Origin must be finite and both scales must be positive and finite')
        extend_import_range(scene, preset)
        current = scene.frame_current
        for obj in list(scene.objects):
            if obj.type == 'LIGHT' and 'LTM name' in obj:
                bpy.data.objects.remove(obj, do_unlink=True)
        face_scale = scene.get('LTM face scale', 0.085 if legacy_sos else 1.0)
        bake_lights(scene, preset, origin, energy, distance, face_scale=face_scale, separate_visibility=True)
        scene.frame_set(current)
    bpy.ops.wm.save_as_mainfile(filepath=str(options.out.resolve()))


if __name__ == '__main__':
    main()
