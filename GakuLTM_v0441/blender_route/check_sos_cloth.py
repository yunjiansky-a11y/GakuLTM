"""Check the saved cloth cache via nonsequential frame reads and render detail crops."""
import hashlib
from pathlib import Path
import bpy
import numpy as np
from mathutils import Vector

scene = bpy.context.scene
panel = next(obj for obj in scene.objects if any(m.type == 'CLOTH' for m in obj.modifiers))
cloth = next(m for m in panel.modifiers if m.type == 'CLOTH')
assert cloth.point_cache.is_baked
armature = next(obj for obj in scene.objects if obj.type == 'ARMATURE')
if cloth.point_cache.frame_end == scene.frame_end:
    hair = [b for b in armature.pose.bones if 'Hair1_S' in b.name]
    assert scene['Hair spring baked frames'] == scene.frame_end and len(hair) > 5
    scene.frame_set(1)
    start = [b.rotation_quaternion.copy() for b in hair]
    scene.frame_set(1441)
    assert any(a.rotation_difference(b.rotation_quaternion).angle > 0.015 for a, b in zip(start, hair))
    print('Hair animation present on reopening', flush=True)

def coords():
    mesh = panel.evaluated_get(bpy.context.evaluated_depsgraph_get()).data
    data = np.empty(len(mesh.vertices)*3, dtype=np.float32)
    mesh.vertices.foreach_get('co', data)
    return data.reshape(-1, 3)

frames = [61, 91, 31] if cloth.point_cache.frame_end < 1000 else [61, 3955, 1441, 2881, 961]
camera = scene.camera
armature = next(obj for obj in scene.objects if obj.type == 'ARMATURE')
scene.render.resolution_x, scene.render.resolution_y = 720, 720
scene.cycles.samples = 16
for frame in frames:
    scene.frame_set(frame)
    baked = coords()
    cloth.show_viewport = False
    bpy.context.view_layer.update()
    base = coords()
    cloth.show_viewport = True
    bpy.context.view_layer.update()
    reread = coords()
    assert np.isfinite(baked).all() and np.allclose(baked, reread)
    delta = np.linalg.norm(baked-base, axis=1)
    print(frame, 'delta cm (50/95/max)', np.percentile(delta, [50,95,100])*100, 'hash', hashlib.sha256(baked.tobytes()).hexdigest()[:8], flush=True)
    center = armature.matrix_world @ armature.pose.bones['腰'].head
    camera.location = center + Vector((1.15, -4, 0.16))
    camera.rotation_euler = (center - camera.location).to_track_quat('-Z', 'Y').to_euler()
    camera.data.ortho_scale = 1.45
    scene.render.filepath = str(Path(bpy.data.filepath).parent / f'cloth_{frame:04d}.png')
    bpy.ops.render.render(write_still=True)
