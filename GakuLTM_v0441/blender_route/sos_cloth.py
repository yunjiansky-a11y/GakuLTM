"""Add a baked Cycles-compatible coat-tail simulation to the SOS project."""
import argparse
import math
from pathlib import Path
import sys

import bmesh
import bpy
from mathutils import Vector

sys.path.insert(0, str(Path(__file__).resolve().parent))


def panel_vertices(mesh, seed):
    neighbors = {}
    for face in mesh.polygons:
        if face.material_index == 0:
            vertices = set(face.vertices)
            for vertex in vertices:
                neighbors.setdefault(vertex, set()).update(vertices)
    pending, result = [seed], set()
    while pending:
        index = pending.pop()
        if index not in result:
            result.add(index)
            pending.extend(neighbors[index] - result)
    return result


def create_panel(body, armature):
    outer = panel_vertices(body.data, 9082)
    lining = panel_vertices(body.data, 11051)
    if (len(outer), len(lining)) != (724, 296):
        raise ValueError('Unexpected SOS coat topology')
    source = body.data
    indices = sorted(outer)
    index_map = {old: new for new, old in enumerate(indices)}
    faces = [face for face in source.polygons if face.material_index == 0 and outer.issuperset(face.vertices)]
    mesh = bpy.data.meshes.new('Coat panel mesh')
    mesh.from_pydata([source.vertices[i].co for i in indices], [],
                     [tuple(index_map[i] for i in face.vertices) for face in faces])
    mesh.materials.append(body.material_slots[0].material)
    uv = mesh.uv_layers.new(name='UVMap')
    original_uv = source.uv_layers[0]
    for source_face, face in zip(faces, mesh.polygons):
        face.use_smooth = True
        for src, dst in zip(source_face.loop_indices, face.loop_indices):
            uv.uv[dst].vector = original_uv.uv[src].vector
    panel = bpy.data.objects.new('Coat tails · Cloth', mesh)
    bpy.context.collection.objects.link(panel)
    for group in body.vertex_groups:
        panel.vertex_groups.new(name=group.name)
    for new, old in enumerate(indices):
        for weight in source.vertices[old].groups:
            panel.vertex_groups[weight.group].add([new], weight.weight, 'REPLACE')
    bm = bmesh.new()
    bm.from_mesh(mesh)
    bmesh.ops.remove_doubles(bm, verts=list(bm.verts), dist=0.0002)
    bm.to_mesh(mesh)
    bm.free()
    mesh.update()
    if not mesh.polygons:
        raise ValueError('Cloth panel has no faces')
    pin = panel.vertex_groups.new(name='Waist and seams')
    for vertex in mesh.vertices:
        # Fade pinned weights through the waist to leave the lower tails free.
        t = min(1.0, max(0.0, (vertex.co.z - 0.78) / 0.24))
        if t:
            pin.add([vertex.index], t * t * (3 - 2 * t), 'REPLACE')
    bone_motion = panel.modifiers.new('SOS body motion', 'ARMATURE')
    bone_motion.object = armature
    hide = body.vertex_groups.new(name='Replaced coat tail surfaces')
    hide.add(sorted(outer | lining), 1, 'REPLACE')
    mask = body.modifiers.new('Hide replaced coat panels', 'MASK')
    mask.vertex_group = hide.name
    mask.invert_vertex_group = True
    return panel, pin


def capsule(collection, armature, bone_name, tip_name, radius, tip_radius):
    a = armature.data.bones[bone_name]
    p, q = a.head_local.copy(), armature.data.bones[tip_name].head_local.copy()
    normal = (q - p).normalized()
    x = normal.cross(Vector((0, 1, 0))).normalized()
    y = normal.cross(x)
    profile = [(-0.020, radius * 0.60), (0.005, radius), ((q - p).length - 0.025, tip_radius),
               ((q - p).length + 0.014, tip_radius * 0.50)]
    points = [p + normal * z + r * (math.cos(i * math.tau / 12) * x + math.sin(i * math.tau / 12) * y)
              for z, r in profile for i in range(12)]
    faces = [(j*12+i, j*12+(i+1)%12, (j+1)*12+(i+1)%12, (j+1)*12+i)
             for j in range(3) for i in range(12)]
    faces += [tuple(reversed(range(12))), tuple(range(36, 48))]
    mesh = bpy.data.meshes.new(bone_name + ' collision mesh')
    mesh.from_pydata(points, [], faces)
    body = bpy.data.objects.new(bone_name + ' cloth collider', mesh)
    collection.objects.link(body)
    body.hide_render = True
    body.display_type = 'WIRE'
    body.hide_select = True
    group = body.vertex_groups.new(name=bone_name)
    group.add(list(range(len(points))), 1, 'REPLACE')
    skin = body.modifiers.new('Follow leg', 'ARMATURE')
    skin.object = armature
    body.modifiers.new('Cloth collision', 'COLLISION')
    body.collision.thickness_outer = 0.004
    body.collision.cloth_friction = 4


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--end', type=int)
    args = parser.parse_args(sys.argv[sys.argv.index('--') + 1:])
    scene = bpy.context.scene
    armature = next(o for o in scene.objects if o.type == 'ARMATURE')
    body = next(o for o in scene.objects if o.type == 'MESH' and o.data.shape_keys)
    from sos_hair import bake_hair

    end = min(args.end or scene.frame_end, scene.frame_end)
    bake_hair(scene, armature, end)
    scene.frame_set(1)
    bpy.ops.object.select_all(action='DESELECT')
    panel, pin = create_panel(body, armature)
    colliders = bpy.data.collections.new('Cloth collision proxies')
    scene.collection.children.link(colliders)
    for suffix in ('L', 'R'):
        capsule(colliders, armature, f'足.{suffix}', f'ひざ.{suffix}', 0.058, 0.039)
        capsule(colliders, armature, f'ひざ.{suffix}', f'足首.{suffix}', 0.039, 0.030)
    cloth = panel.modifiers.new('Wool coat simulation', 'CLOTH')
    settings = cloth.settings
    settings.vertex_group_mass = pin.name
    settings.pin_stiffness = 1.0
    settings.quality = 8
    settings.mass = 0.24
    settings.tension_stiffness = 32
    settings.compression_stiffness = 32
    settings.shear_stiffness = 16
    settings.bending_stiffness = 2.2
    settings.air_damping = 0.85
    collision = cloth.collision_settings
    collision.collection = colliders
    collision.distance_min = 0.004
    collision.collision_quality = 4
    collision.use_self_collision = True
    collision.self_distance_min = 0.003
    shell = panel.modifiers.new('Coat lining thickness', 'SOLIDIFY')
    shell.thickness = 0.0016
    shell.offset = -1
    cache = cloth.point_cache
    cache.frame_start = 1
    cache.frame_end = min(args.end or scene.frame_end, scene.frame_end)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    bpy.context.view_layer.objects.active = panel
    with bpy.context.temp_override(point_cache=cache):
        status = bpy.ops.ptcache.bake(bake=True)
    if 'FINISHED' not in status or not cache.is_baked or cache.info.startswith('0 frames'):
        raise RuntimeError('Cloth cache did not bake')
    scene.frame_set(min(cache.frame_end, 61))
    scene['Coat cloth baked frames'] = cache.frame_end
    bpy.ops.wm.save_as_mainfile(filepath=str(args.out.resolve()))
    print(f'Baked cloth frames 1–{cache.frame_end}', flush=True)


if __name__ == '__main__':
    main()
