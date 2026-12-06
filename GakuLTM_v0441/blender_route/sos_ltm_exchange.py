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
from render_sos import FPS, PRESET, bake_lights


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


def register_existing(scene):
    if 'LTM preset' in scene:
        return
    preset = read_preset(PRESET)
    reference = preset['rig'][0]
    lamp = scene.objects[reference['name']]
    scene['LTM origin'] = list(lamp.location - UNITY_TO_PORTRAIT @ Vector(reference['offset']) * 0.44)
    scene['LTM distance scale'] = 0.44
    scene['LTM energy scale'] = 8.0
    scene['LTM preset'] = json.dumps(preset, ensure_ascii=False)
    for item in preset['rig']:
        light = scene.objects[item['name']]
        light['LTM name'] = item['name']
        light['LTM watt scale'] = 8.0 * (0.085 if 'Face' in light.name else 1)


def export_preset(scene, path):
    preset = json.loads(scene['LTM preset'])
    origin = Vector(scene['LTM origin'])
    distance_scale = scene['LTM distance scale']
    gain = preset.get('gain', 1)
    lights = {obj['LTM name']: obj for obj in scene.objects if obj.type == 'LIGHT' and 'LTM name' in obj}
    original = {rig['name']: rig for rig in preset['rig']}
    count = scene.frame_end - scene.frame_start + 1
    if count > 4096:
        raise ValueError('LTM supports at most 4096 samples per light; narrow the frame range')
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
                power = data.energy / light['LTM watt scale']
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
                tracks[name].append({'t': (frame - scene.frame_start) / FPS,
                                     'en': power > 1e-5 and not light.hide_render,
                                     'int': intensity, 'color': color, 'rot': angles})
    finally:
        scene.frame_set(current)
    if not rig:
        raise ValueError('No lights are tagged for exchange')
    preset.update(rig=rig, tracks=[{'name': name, 'keys': keys} for name, keys in tracks.items()])
    output = json.dumps(preset, ensure_ascii=False, separators=(',', ':')).encode('utf-8')
    if len(output) >= 4 * 1024 * 1024:
        # Drop only runs of identical states, retaining both ends for interpolation.
        for track in preset['tracks']:
            keys = track['keys']
            states = [(k['en'], k['int'], k['color'], k['rot']) for k in keys]
            track['keys'] = [k for i,k in enumerate(keys) if i == 0 or i == len(keys)-1
                             or not states[i-1] == states[i] == states[i+1]]
        output = json.dumps(preset, ensure_ascii=False, separators=(',', ':')).encode('utf-8')
    if len(output) >= 4 * 1024 * 1024:
        raise ValueError('Generated JSON exceeds the 4 MiB LTM loader limit')
    path.write_bytes(output)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('mode', choices=('import', 'export', 'register'))
    parser.add_argument('--preset', type=Path)
    parser.add_argument('--out', type=Path, required=True)
    options = parser.parse_args(sys.argv[sys.argv.index('--') + 1:])
    scene = bpy.context.scene
    if scene.render.fps / scene.render.fps_base != FPS or scene.frame_start != 1:
        raise ValueError('The shared SOS timeline must start at frame 1 and run at 30 fps')
    register_existing(scene)
    if options.mode == 'export':
        export_preset(scene, options.out)
        return
    if options.mode == 'import':
        if not options.preset:
            parser.error('--preset is required for import')
        preset = read_preset(options.preset)
        current = scene.frame_current
        for obj in list(scene.objects):
            if obj.type == 'LIGHT' and 'LTM name' in obj:
                bpy.data.objects.remove(obj, do_unlink=True)
        bake_lights(scene, preset, Vector(scene['LTM origin']), scene['LTM energy scale'], scene['LTM distance scale'])
        scene.frame_set(current)
    bpy.ops.wm.save_as_mainfile(filepath=str(options.out.resolve()))


if __name__ == '__main__':
    main()
