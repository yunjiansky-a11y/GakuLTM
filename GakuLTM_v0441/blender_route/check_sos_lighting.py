"""Render one pose with two SOS lighting cues; leave the saved scene intact."""
from pathlib import Path

import bpy
from mathutils import Vector

scene = bpy.context.scene
arm = next(obj for obj in scene.objects if obj.type == 'ARMATURE')
lamps = [obj for obj in scene.objects if obj.type == 'LIGHT' and obj.name.startswith('SOS ')]
assert len(lamps) == 10
values = {}
for frame in (61, 1441):
    scene.frame_set(frame)
    values[frame] = [(lamp.data.energy, tuple(lamp.data.color), lamp.rotation_quaternion.copy()) for lamp in lamps]
scene.frame_set(61)
for lamp in lamps:
    lamp.animation_data_clear()
    lamp.data.animation_data_clear()
center = arm.matrix_world @ arm.pose.bones['頭'].head + Vector((0, 0, -0.23))
camera = scene.camera
camera.location = center + Vector((0, -5, 0.1))
camera.rotation_euler = (center - camera.location).to_track_quat('-Z', 'Y').to_euler()
camera.data.ortho_scale = 1.8
scene.render.resolution_x, scene.render.resolution_y = 960, 720
scene.cycles.samples = 24
for frame, channels in values.items():
    for lamp, (energy, color, rotation) in zip(lamps, channels):
        lamp.data.energy, lamp.data.color, lamp.rotation_quaternion = energy, color, rotation
    scene.render.filepath = str(Path(bpy.data.filepath).parent / f'light_cue_{frame:04d}.png')
    bpy.ops.render.render(write_still=True)
