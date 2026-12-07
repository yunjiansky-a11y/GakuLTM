"""Build or render the synchronized SOS Blender scene at 30 fps."""
import argparse
import json
import math
from pathlib import Path
import sys

import bpy
from mathutils import Vector

sys.path.insert(0, str(Path(__file__).resolve().parent))
from final_render import area, backdrop, load_character
from ltm_bridge import LightTrack, UNITY_TO_PORTRAIT

ROOT = Path(__file__).resolve().parent
PRESET = ROOT.parent / 'presets/SOS_stage.json'
FPS = 30
OUTPUT = Path('sos_render')
# First compatible native channel in GakuMotion's GkFacialAdapterModel.hpp.
NATIVE_MORPHS = {
    'mmd2.a': 'b_mouth.mouth_024', 'mmd2.i': 'b_mouth.mouth_025',
    'mmd2.u': 'b_mouth.mouth_021', 'mmd2.o': 'b_mouth.mouth_023',
    'mmd2.smile_eyes': 'b_eye.eye_003',
}


def curves(owner):
    animation = owner.animation_data
    return animation.action.layers[0].strips[0].channelbag(animation.action_slot).fcurves


def linear(owner):
    for curve in curves(owner):
        for point in curve.keyframe_points:
            point.interpolation = 'LINEAR'


def import_motion(scene, mesh, armature, folder):
    from bl_ext.blender_org.mmd_tools.core.vmd.importer import VMDImporter

    scene.frame_set(1)
    path = str(folder / 'source.vmd')
    importer = VMDImporter(path, scale=0.08, frame_margin=0)
    # Normalize names before assigning channels, keeping the animated toe tracks
    # in preference to the single-frame reset tracks in this source file.
    motion = importer._VMDImporter__vmdFile
    by_name = {bone.mmd_bone.name_j: bone.name for bone in armature.pose.bones}
    aliases = {'上半身2': '上半身２', '左足先EX': '左つま先', '右足先EX': '右つま先'}
    eye_track = motion.boneAnimation.pop('両目', [])
    for name in ('左目', '右目'):
        if name not in motion.boneAnimation and eye_track:
            motion.boneAnimation[name] = eye_track
    for source, target in aliases.items():
        if source in motion.boneAnimation:
            motion.boneAnimation[target] = motion.boneAnimation.pop(source)
    active_missing = []
    for name in list(motion.boneAnimation):
        if name not in by_name:
            if any(any(abs(value) > 1e-5 for value in (*key.location, *key.rotation[:3]))
                   for key in motion.boneAnimation[name]):
                active_missing.append(name)
            del motion.boneAnimation[name]
        elif by_name[name] != name:
            motion.boneAnimation[by_name[name]] = motion.boneAnimation.pop(name)
    importer.assign(armature)
    if not armature.animation_data or not armature.animation_data.action:
        raise RuntimeError('Could not import SOS body motion')
    report = json.loads((folder / 'motion.morph_report.json').read_text(encoding='utf-8'))
    names = {entry['source']: entry['targets'][0]['name'] for entry in report['mapped'] if entry['peak'] > 0}
    shape_keys = mesh.data.shape_keys
    skipped = []
    for name, track in motion.shapeKeyAnimation.items():
        if not any(key.weight > 0 for key in track):
            continue
        target = names.get(name, name)
        block = shape_keys.key_blocks.get(NATIVE_MORPHS.get(target, target))
        if block is None:
            skipped.append(name)
            continue
        for key in track:
            block.value = key.weight
            block.keyframe_insert('value', frame=key.frame_number + 1)
    if shape_keys.animation_data:
        shape_keys.animation_data.action.name = 'SOS facial tracks'
        linear(shape_keys)
    armature.animation_data.action.name = 'SOS VMD body'
    end = 1 + max(key.frame_number for tracks in (motion.boneAnimation, motion.shapeKeyAnimation)
                  for track in tracks.values() for key in track)
    return end, skipped, active_missing


def sample_camera(scene, armature):
    """A fixed full-body camera framed from the evaluated dance envelope."""
    names = [bone.name for bone in armature.pose.bones if any(part in bone.name for part in (
        '頭', '首', '腕', 'ひじ', '手首', '指', '足', 'つま先', 'ひざ', 'センター', '上半身', 'Hair', 'Skirt'))]
    lo = Vector((math.inf,) * 3)
    hi = Vector((-math.inf,) * 3)
    frames = range(scene.frame_start, scene.frame_end + 1)
    for frame in frames:
        scene.frame_set(frame)
        for name in names:
            bone = armature.pose.bones[name]
            for point in (bone.head, bone.tail):
                location = armature.matrix_world @ point
                if not all(map(math.isfinite, location)):
                    raise ValueError(f'Invalid pose at frame {frame}, bone {name}')
                for axis, value in enumerate(location):
                    lo[axis] = min(lo[axis], value)
                    hi[axis] = max(hi[axis], value)
    print('Dance bounds:', tuple(lo), tuple(hi), flush=True)
    target = (lo + hi) / 2
    camera = bpy.data.objects.new('SOS full-body camera', bpy.data.cameras.new('SOS camera'))
    scene.collection.objects.link(camera)
    camera.location = target + Vector((0, -5, 0.10))
    camera.rotation_euler = (target - camera.location).to_track_quat('-Z', 'Y').to_euler()
    camera.data.type = 'ORTHO'
    camera.data.ortho_scale = max(hi.x - lo.x, (hi.z - lo.z + 0.07 * (hi.y - lo.y)) * 16 / 9) * 1.16
    scene.camera = camera
    return camera, target


def bake_lights(scene, preset, origin, energy_scale, distance_scale=0.44, *, face_scale=0.085, separate_visibility=False):
    fps = scene.render.fps / scene.render.fps_base
    start = scene.frame_start
    tracks = {track['name']: track['keys'] for track in preset.get('tracks', [])}
    scene['LTM preset'] = json.dumps(preset, ensure_ascii=False)
    scene['LTM origin'] = list(origin)
    scene['LTM distance scale'] = distance_scale
    scene['LTM energy scale'] = energy_scale
    scene['LTM face scale'] = face_scale
    lamps = []
    for rig in preset['rig']:
        data = bpy.data.lights.new(rig['name'], 'SPOT' if rig['kind'] == 'spot' else 'POINT')
        if data.type == 'SPOT':
            data.spot_size = math.radians(rig['angle'])
            data.spot_blend = 0.32
        data.shadow_soft_size = 0.11
        lamp = bpy.data.objects.new(data.name, data)
        scene.collection.objects.link(lamp)
        lamp.location = origin + UNITY_TO_PORTRAIT @ Vector(rig['offset']) * distance_scale
        lamp.rotation_mode = 'QUATERNION'
        keys = tracks.get(rig['name'], [])
        track = LightTrack(rig, keys, preset.get('gain', 1.0))
        lamp['LTM name'] = rig['name']
        # Short-range face spots use portrait-scale power compensation.
        scale = energy_scale * (face_scale if 'Face' in rig['name'] else 1)
        lamp['LTM watt scale'] = scale
        lamp['LTM separate visibility'] = separate_visibility
        previous = None
        previous_enabled = None
        animated_rotation = any(rotation is not None for rotation in track.rotations)
        for frame in range(start, scene.frame_end + 1):
            color, energy, rotation, enabled = track.sample((frame - start) / fps, mask_disabled=not separate_visibility)
            if separate_visibility and enabled != previous_enabled:
                lamp.hide_render = not enabled
                lamp.keyframe_insert('hide_render', frame=frame)
                previous_enabled = enabled
            if previous is not None and rotation.dot(previous) < 0:
                rotation.negate()
            data.energy, data.color = energy * scale, color
            lamp.rotation_quaternion = rotation
            data.keyframe_insert('energy', frame=frame)
            data.keyframe_insert('color', frame=frame)
            if previous is None or animated_rotation:
                lamp.keyframe_insert('rotation_quaternion', frame=frame)
            previous = rotation
        linear(data)
        for key in (() if separate_visibility else keys):
            frame = math.ceil(key['t'] * fps - 1e-6) + start
            if not start < frame <= scene.frame_end:
                continue
            if track.sample((frame - start - 1) / fps)[3] != track.sample((frame - start) / fps)[3]:
                curves(data).find('energy').keyframe_points[frame - start - 1].interpolation = 'CONSTANT'
        lamps.append((lamp, track, scale))
    return lamps


def configure_cycles(scene):
    scene.render.engine = 'CYCLES'
    preferences = bpy.context.preferences.addons['cycles'].preferences
    for backend in ('CUDA',):
        try:
            preferences.compute_device_type = backend
            preferences.get_devices()
        except (RuntimeError, TypeError):
            continue
        if not any(device.type == backend for device in preferences.devices):
            continue
        for device in preferences.devices:
            device.use = device.type == backend
        scene.cycles.device = 'GPU'
        print('Cycles device:', backend, flush=True)
        break
    scene.cycles.use_denoising = True
    scene.cycles.samples = 64


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--preset', type=Path, default=PRESET)
    parser.add_argument('--out', type=Path, default=OUTPUT)
    parser.add_argument('--pmx', type=Path, required=True)
    parser.add_argument('--energy-scale', type=float, default=8.0)
    parser.add_argument('--native-rest', type=Path, help='Unity rest skeleton exported beside the PMX')
    parser.add_argument('--checks-only', action='store_true')
    params = parser.parse_args(sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else [])
    output = params.out.resolve()
    output.mkdir(parents=True, exist_ok=True)
    scene, mesh, armature = load_character(params.pmx, repair_sleeves=False)
    scene.render.fps, scene.render.fps_base = FPS, 1
    end, missing_face, missing_bones = import_motion(scene, mesh, armature, params.source)
    native_channels = 0
    if params.native_rest:
        from sos_native import apply
        native_end, native_channels = apply(scene, armature, params.source / 'motion.gkclip', params.native_rest, linear)
        if native_end != end:
            raise ValueError(f'Native clip has {native_end} frames, VMD has {end}')
    scene.frame_start, scene.frame_end = 1, end
    camera, target = sample_camera(scene, armature)
    backdrop(camera, target)
    bpy.context.object.scale *= max(1, camera.data.ortho_scale / 3.0)
    world = bpy.data.worlds.new('SOS low ambient')
    world.node_tree.nodes['Background'].inputs[0].default_value = (0.16, 0.20, 0.29, 1)
    world.node_tree.nodes['Background'].inputs[1].default_value = 0.075
    scene.world = world
    fill = area('Neutral portrait fill', target, (0, -2.6, 1.5), 7, (0.92, 0.95, 1), 2.1)
    fill.data.use_shadow = False
    preset = json.loads(params.preset.read_text(encoding='utf-8'))
    lamps = bake_lights(scene, preset, Vector((target.x, target.y, 0.75)), params.energy_scale)
    audio = params.source / 'song.wav'
    if audio.is_file():
        sequence = scene.sequence_editor_create()
        sequence.strips.new_sound('SOS', str(audio), channel=1, frame_start=1)
    scene.render.use_sequencer = False
    for seconds in (0, 16, 32, 48, 64, 80, 96, 112, 122):
        frame = seconds * FPS + 1
        if frame <= end:
            scene.timeline_markers.new(f'{seconds:03d}s', frame=frame)
    checks = sorted({1, 61, 16 * FPS + 1, 32 * FPS + 1, 48 * FPS + 1, 64 * FPS + 1,
                     80 * FPS + 1, 96 * FPS + 1, 112 * FPS + 1, 122 * FPS + 1, end})
    for frame in (f for f in checks if f <= end):
        scene.frame_set(frame)
        for lamp, track, scale in lamps:
            color, energy, rotation, _ = track.sample((frame - 1) / FPS)
            assert math.isclose(lamp.data.energy, energy * scale, abs_tol=0.0001)
            assert all(math.isclose(a, b, abs_tol=0.00001) for a, b in zip(lamp.data.color, color))
            assert abs(lamp.rotation_quaternion.dot(rotation)) > 0.9999
    scene.render.resolution_x, scene.render.resolution_y = 1280, 720
    scene.render.image_settings.file_format = 'PNG'
    scene.view_settings.view_transform = 'AgX'
    configure_cycles(scene)
    scene.frame_set(61)
    scene['SOS source VMD'] = str(params.source / 'source.vmd')
    scene['SOS LTM preset'] = str(params.preset)
    scene['Unmapped active facial tracks'] = ', '.join(missing_face)
    scene.sync_mode = 'AUDIO_SYNC' if audio.is_file() else 'FRAME_DROP'
    for screen in bpy.data.screens:
        for editor in screen.areas:
            if editor.type == 'VIEW_3D':
                editor.spaces.active.region_3d.view_perspective = 'CAMERA'
    scene.render.filepath = '//frames/SOS_'
    bpy.ops.file.pack_all()
    if not params.checks_only:
        bpy.ops.wm.save_as_mainfile(filepath=str(output / 'SOS.blend'))
    (output / 'sync_report.json').write_text(json.dumps({
        'fps': FPS, 'frames': end, 'duration_seconds': end / FPS,
        'light_tracks': len(lamps), 'last_light_key_seconds': max(k['t'] for t in preset['tracks'] for k in t['keys']),
        'verified_light_frames': [frame for frame in checks if frame <= end], 'unmapped_face': missing_face,
        'unmapped_active_bones': missing_bones,
        'native_fk_channels': native_channels,
        'energy_scale': params.energy_scale,
        'audio': audio.is_file(), 'camera': 'Fixed full-body framed over all skeletal poses',
    }, ensure_ascii=False, indent=2), encoding='utf-8')
    print('Motion frames:', end, 'Unmapped facial tracks:', repr(missing_face), flush=True)


if __name__ == '__main__':
    main()
