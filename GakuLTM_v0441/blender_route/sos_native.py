"""Apply a GakuMotion v5 clip using the original Unity skeleton's rest axes."""
import json
import struct

import numpy as np
from mathutils import Matrix, Quaternion, Vector

# Unity PMX writer flips X/Z. MMD Tools then swaps Y/Z on import.
BASIS = Matrix(((-1, 0, 0), (0, 0, -1), (0, 1, 0)))


def quaternion(value):
    return Quaternion((value['w'], value['x'], value['y'], value['z']))


def vector(value):
    return Vector((value['x'], value['y'], value['z']))


def clip_frames(path):
    blob = path.read_bytes()
    magic, version, fps, count, _, bones, _ = struct.unpack_from('<8sIfIfIf', blob)
    if magic != b'GKCLIPCL' or version != 5 or fps != 30:
        raise ValueError('Expected a 30 fps GakuMotion v5 clip')
    offset = 32
    channels = []
    for _ in range(bones):
        _, length, flags = struct.unpack_from('<HBB', blob, offset)
        offset += 4
        channels.append((blob[offset:offset + length].decode('utf-8'), flags))
        offset += length
    width = 3 + 4 * bones
    samples = np.frombuffer(blob, '<f4', count=count * width, offset=offset).reshape(count, width)
    if not np.isfinite(samples).all():
        raise ValueError('Clip contains non-finite transforms')
    return channels, samples


def unity_bone(name):
    base = {'Chest': 'Spine1', 'UpperChest': 'Spine2'}
    for side in ('Left', 'Right'):
        for src, dst in [('UpperArm', 'Arm'), ('LowerArm', 'ForeArm'), ('UpperLeg', 'UpLeg'),
                         ('LowerLeg', 'Leg'), ('Toes', 'ToeBase')]:
            base[side + src] = side + dst
        for src, dst in [('Thumb', 'Thumb'), ('Index', 'Index'), ('Middle', 'Middle'),
                         ('Ring', 'Ring'), ('Little', 'Pinky')]:
            for index, joint in enumerate(('Proximal', 'Intermediate', 'Distal'), 1):
                base[side + src + joint] = f'{side}Hand{dst}{index}'
    return base.get(name, name)


def apply(scene, armature, clip_path, rest_path, set_linear):
    channels, samples = clip_frames(clip_path)
    records = json.loads(rest_path.read_text(encoding='utf-8'))['bones']
    rest = {record['name']: record for record in records}
    by_name = {bone.mmd_bone.name_e: bone for bone in armature.pose.bones if bone.constraints.find('mmd_ik') == -1
               and 'ＩＫ' not in bone.mmd_bone.name_j}
    active = {}
    for index, (name, flags) in enumerate(channels):
        if flags == 1:
            native = unity_bone(name)
            active[native] = (index, by_name[native])
    required = set(active)
    for name in tuple(active):
        while rest[name]['parent'] in rest:
            name = rest[name]['parent']
            required.add(name)
    nodes = []
    rest_world = {}
    for record in records:
        name, parent = record['name'], record['parent']
        if name not in required or name in rest_world:
            continue
        world = quaternion(record['worldRotation']).to_matrix().to_4x4()
        world.translation = vector(record['position'])
        local = rest_world[parent].inverted() @ world if parent in rest_world else world
        nodes.append((name, parent, local))
        rest_world[name] = world
    basis = BASIS.to_4x4()
    inverse_basis = basis.inverted()
    corrections = {name: (basis @ rest_world[name] @ inverse_basis).inverted() @ pose.bone.matrix_local
                   for name, (_, pose) in active.items()}
    previous = {}
    # Drop the MMD IK constraints. The native clip already contains solved FK.
    for pose in armature.pose.bones:
        for constraint in pose.constraints:
            if constraint.type == 'IK':
                constraint.mute = True
    action = armature.animation_data.action
    animation = armature.animation_data
    bag = action.layers[0].strips[0].channelbag(animation.action_slot)
    # Keep only the imported VMD's eye curves. Native v5 eyes use a separate head-space contract.
    eye_names = {by_name[name].name for name in ('LeftEye', 'RightEye')}
    eye_paths = tuple(f'pose.bones["{name}"].' for name in eye_names)
    for curve in list(bag.fcurves):
        if not curve.data_path.startswith(eye_paths):
            bag.fcurves.remove(curve)
    for pose in armature.pose.bones:
        if pose.name not in eye_names:
            pose.matrix_basis = Matrix.Identity(4)
    scene.frame_set(1)
    rotations = {pose.name: np.empty((len(samples), 4), dtype=np.float32) for _, pose in active.values()}
    locations = {pose.name: np.empty((len(samples), 3), dtype=np.float32) for _, pose in active.values()}
    for index, row in enumerate(samples):
        worlds = {}
        targets = {}
        for name, parent, base in nodes:
            matrix = base
            if name in active:
                channel, pose = active[name]
                x, y, z, w = row[3 + channel * 4:7 + channel * 4]
                matrix = Quaternion((w, x, y, z)).normalized().to_matrix().to_4x4()
                matrix.translation = base.translation
                if name == 'Hips':
                    matrix.translation += Vector(row[:3])
            world = worlds[parent] @ matrix if parent in worlds else matrix
            worlds[name] = world
            if name in active:
                targets[pose.name] = basis @ world @ inverse_basis @ corrections[name]
        evaluated = {}
        for pose in armature.pose.bones:
            parent_matrix = evaluated.get(pose.parent.name) if pose.parent else None
            rest_matrix = pose.bone.matrix_local
            parent_rest = pose.parent.bone.matrix_local if pose.parent else None
            if pose.name not in targets:
                evaluated[pose.name] = parent_matrix @ parent_rest.inverted() @ rest_matrix if pose.parent else rest_matrix
                continue
            target = targets[pose.name]
            local = rest_matrix.inverted() @ parent_rest @ parent_matrix.inverted() @ target if pose.parent else rest_matrix.inverted() @ target
            rotation = local.to_quaternion()
            if pose.name in previous and rotation.dot(previous[pose.name]) < 0:
                rotation.negate()
            previous[pose.name] = rotation
            rotations[pose.name][index] = rotation
            locations[pose.name][index] = local.translation
            evaluated[pose.name] = target
    frame_numbers = np.arange(1, len(samples) + 1, dtype=np.float32)
    for _, pose in active.values():
        pose.rotation_mode = 'QUATERNION'
        for prop, values in (('rotation_quaternion', rotations[pose.name]), ('location', locations[pose.name])):
            for axis, column in enumerate(values.T):
                curve = bag.fcurves.new(pose.path_from_id(prop), index=axis, group_name=pose.name)
                curve.keyframe_points.add(len(samples))
                curve.keyframe_points.foreach_set('co', np.column_stack((frame_numbers, column)).ravel())
                curve.update()
    set_linear(armature)
    armature.animation_data.action.name = 'SOS GakuMotion native FK'
    return len(samples), len(active)
