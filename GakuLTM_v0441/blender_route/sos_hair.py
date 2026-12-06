"""Bake damped secondary motion into the SOS model's existing hair chains."""
import math
import re

import numpy as np

HAIR_SEGMENT = re.compile(r'Hair(?:Sub)?([1-4])_S$')


def bake_hair(scene, armature, end):
    selected = {bone.name: bone for bone in armature.pose.bones if HAIR_SEGMENT.search(bone.name)}
    if not selected:
        raise ValueError('No supported hair chains on this model')
    nodes = {}
    for bone in selected.values():
        parent = bone.parent
        while parent and parent.name not in selected:
            parent = parent.parent
        anchor = parent or bone.parent
        relative = anchor.bone.matrix_local.inverted() @ bone.bone.matrix_local
        depth = int(HAIR_SEGMENT.search(bone.name)[1])
        nodes[bone.name] = (anchor.name, relative, depth, max(bone.length, 0.025))

    values = {name: np.empty((end, 4), dtype=np.float32) for name in selected}
    state = {}
    fps = scene.render.fps / scene.render.fps_base
    quarter_frame = 1 / (4 * fps)
    for index in range(end):
        scene.frame_set(index + 1)
        posed = {}
        for name, (parent, relative, depth, length) in nodes.items():
            parent_pose = posed.get(parent)
            if parent_pose is None:
                parent_pose = armature.pose.bones[parent].matrix
            neutral = parent_pose @ relative
            direction = neutral.to_3x3().col[1].normalized()
            head = neutral.translation
            goal = head + direction * length
            if name not in state:
                state[name] = (goal.copy(), goal * 0.0)
            tip, velocity = state[name]
            strength = 96.0 - depth * 9.0
            for _ in range(4):
                velocity += ((goal - tip) * strength - velocity * 8.5) * quarter_frame
                tip += velocity * quarter_frame
            swung = (tip - head).normalized() if (tip - head).length_squared > 1e-10 else direction
            arc = direction.rotation_difference(swung)
            limit = math.radians(25 if depth == 1 else 17)
            if arc.angle > limit:
                arc.angle = limit
            bounded = head + (arc @ direction) * length
            # Remove the radial displacement so the simulated segment keeps its length.
            radial = (bounded - head).normalized()
            velocity -= radial * velocity.dot(radial) * 0.7
            state[name] = (bounded, velocity)
            rest_rotation = neutral.to_quaternion()
            local = rest_rotation.inverted() @ arc @ rest_rotation
            if local.w < 0:
                local.negate()
            values[name][index] = local
            posed[name] = neutral @ local.to_matrix().to_4x4()

    animation = armature.animation_data
    bag = animation.action.layers[0].strips[0].channelbag(animation.action_slot)
    frames = np.arange(1, end + 1, dtype=np.float32)
    peak = 0.0
    for name, bone in selected.items():
        bone.rotation_mode = 'QUATERNION'
        rotations = values[name]
        peak = max(peak, math.degrees(2 * math.acos(float(np.clip(np.min(rotations[:, 0]), 0, 1)))))
        for axis, column in enumerate(rotations.T):
            path = bone.path_from_id('rotation_quaternion')
            if bag.fcurves.find(path, index=axis):
                raise ValueError(f'Hair bone already animated: {name}')
            curve = bag.fcurves.new(path, index=axis, group_name='Baked hair · ' + name)
            curve.keyframe_points.add(end)
            curve.keyframe_points.foreach_set('co', np.column_stack((frames, column)).ravel())
            for key in curve.keyframe_points:
                key.interpolation = 'LINEAR'
            curve.update()
    scene['Hair spring bones'] = len(selected)
    scene['Hair spring baked frames'] = end
    print(f'Baked {len(selected)} hair bones through frame {end}, peak swing {peak:.1f}°', flush=True)
