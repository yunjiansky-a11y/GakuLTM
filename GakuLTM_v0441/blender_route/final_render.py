"""Render the Shro PMX portrait in Cycles with its original iris geometry.

blender -b --factory-startup --python-exit-code 1 -P final_render.py
Add -- --vmd PATH --frame N to use an MMD motion in place of the portrait pose.
"""

import argparse
import logging
import math
from pathlib import Path
import sys

import addon_utils
import bpy
from mathutils import Quaternion, Vector

ROOT = Path(__file__).resolve().parent
PMX = ROOT / "pmx-export/Assets/Export/shro/cstm/0000/mdl_chr_shro-cstm-0000_body-base-0000_hair.pmx"


def args():
    parser = argparse.ArgumentParser()
    parser.add_argument("--vmd", type=Path)
    parser.add_argument("--frame", type=int, default=61)
    parser.add_argument("--out", type=Path, default=ROOT / "final_shro.png")
    parser.add_argument("--preview", action="store_true")
    return parser.parse_args(sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else [])


def repair_sleeve_weights(mesh, armature):
    """Restore the missing arm influence on this PMX's root-weighted sleeve vertices."""
    root = mesh.vertex_groups['全ての親']
    body_slots = {i for i, slot in enumerate(mesh.material_slots) if slot.material.name == 'm_bdy'}
    body_vertices = {i for face in mesh.data.polygons if face.material_index in body_slots for i in face.vertices}
    for i in body_vertices:
        vertex = mesh.data.vertices[i]
        x, y, z = vertex.co
        if abs(x) < 0.18 or not 1.16 < z < 1.36 or abs(y - 0.022) > 0.16:
            continue
        missing = next((g.weight for g in vertex.groups if g.group == root.index), 0)
        if missing <= 0:
            continue
        side = 'L' if x > 0 else 'R'
        elbow = abs(armature.data.bones[f'ひじ.{side}'].head_local.x)
        bend = min(1, max(0, (abs(x) - elbow + 0.035) / 0.07))
        root.remove([i])
        for name, factor in ((f'腕.{side}', 1 - bend), (f'ひじ.{side}', bend)):
            if factor:
                mesh.vertex_groups[name].add([i], missing * factor, 'ADD')


def pose(armature, motion, frame):
    if motion:
        if not motion.is_file():
            raise FileNotFoundError(motion)
        bpy.ops.object.select_all(action="DESELECT")
        armature.select_set(True)
        bpy.context.view_layer.objects.active = armature
        result = bpy.ops.mmd_tools.import_vmd(filepath=str(motion.resolve()), scale=0.08)
        if 'FINISHED' not in result or not armature.animation_data or not armature.animation_data.action:
            raise RuntimeError("VMD did not produce an armature action")
    else:
        for name, axis, degrees in (
            ("腕.L", (0, 1, 0), 67), ("腕.R", (0, 1, 0), -63),
            ("ひじ.L", (0, 0, 1), -12), ("ひじ.R", (0, 0, 1), 15),
            ("頭", (0, 1, 0), -5),
        ):
            bone = armature.pose.bones[name]
            rest_axis = bone.bone.matrix_local.to_quaternion().inverted() @ Vector(axis)
            bone.rotation_mode = "QUATERNION"
            bone.rotation_quaternion = Quaternion(rest_axis, math.radians(degrees))
    bpy.context.scene.frame_set(frame)
    bpy.context.view_layer.update()


def materials(mesh):
    for slot in mesh.material_slots:
        material = slot.material
        texture = next((n.image for n in material.node_tree.nodes if n.type == 'TEX_IMAGE' and n.image), None)
        if texture is None:
            continue
        part = material.name.split('.')[0]
        nodes = material.node_tree.nodes
        links = material.node_tree.links
        nodes.clear()
        output = nodes.new('ShaderNodeOutputMaterial')
        shader = nodes.new('ShaderNodeBsdfPrincipled')
        image = nodes.new('ShaderNodeTexImage')
        image.image = texture
        links.new(image.outputs['Color'], shader.inputs['Base Color'])
        links.new(shader.outputs[0], output.inputs['Surface'])
        shader.inputs['Roughness'].default_value = 0.43 if part.startswith('m_hir') else 0.65
        shader.inputs['Specular IOR Level'].default_value = 0.26 if part.startswith('m_hir') else 0.19
        if part.startswith('m_hir'):
            texture.alpha_mode = 'CHANNEL_PACKED'
            tint = nodes.new('ShaderNodeMixRGB')
            tint.blend_type = 'MULTIPLY'
            tint.inputs[0].default_value = 1
            tint.inputs[2].default_value = (0.20, 0.24, 0.29, 1)
            links.new(image.outputs['Color'], tint.inputs[1])
            links.new(tint.outputs[0], shader.inputs['Base Color'])
        if part == 'm_bdy':
            contact = nodes.new('ShaderNodeAmbientOcclusion')
            contact.inputs['Distance'].default_value = 0.045
            shade = nodes.new('ShaderNodeMixRGB')
            shade.blend_type = 'MULTIPLY'
            shade.inputs[0].default_value = 0.24
            links.new(image.outputs['Color'], shade.inputs[1])
            links.new(contact.outputs['AO'], shade.inputs[2])
            links.new(shade.outputs[0], shader.inputs['Base Color'])
        if part == 'm_eye':
            links.new(image.outputs['Alpha'], shader.inputs['Alpha'])
            links.new(image.outputs['Color'], shader.inputs['Emission Color'])
            shader.inputs['Emission Strength'].default_value = 0.22
        if part == 'm_ehl':
            # The exported overlay stores its highlight mask in RGB, with opaque alpha.
            mask = nodes.new('ShaderNodeRGBToBW')
            links.new(image.outputs['Color'], mask.inputs[0])
            links.new(mask.outputs[0], shader.inputs['Alpha'])
            shader.inputs['Base Color'].default_value = (0.9, 0.9, 0.9, 1)
            links.remove(shader.inputs['Base Color'].links[0])


def area(name, point, offset, watts, color, width):
    data = bpy.data.lights.new(name, 'AREA')
    data.energy, data.color, data.size = watts, color, width
    lamp = bpy.data.objects.new(name, data)
    bpy.context.collection.objects.link(lamp)
    lamp.location = point + Vector(offset)
    lamp.rotation_euler = (point - lamp.location).to_track_quat('-Z', 'Y').to_euler()
    return lamp


def backdrop(camera, target):
    direction = camera.rotation_euler.to_matrix() @ Vector((0, 0, -1))
    bpy.ops.mesh.primitive_plane_add(size=3.6, location=target + direction * 2.1)
    board = bpy.context.object
    board.name = 'Portrait backdrop'
    board.rotation_euler = camera.rotation_euler
    board.visible_diffuse = False
    board.visible_glossy = False
    board.visible_shadow = False
    material = bpy.data.materials.new('Midnight blue gradient')
    board.data.materials.append(material)
    nodes = material.node_tree.nodes
    links = material.node_tree.links
    nodes.clear()
    uv = nodes.new('ShaderNodeTexCoord')
    distance = nodes.new('ShaderNodeVectorMath')
    distance.operation = 'DISTANCE'
    distance.inputs[1].default_value = (0.48, 0.61, 0)
    ramp = nodes.new('ShaderNodeValToRGB')
    ramp.color_ramp.elements[0].color = (0.055, 0.13, 0.23, 1)
    ramp.color_ramp.elements[1].position = 0.45
    ramp.color_ramp.elements[1].color = (0.007, 0.012, 0.027, 1)
    emit = nodes.new('ShaderNodeEmission')
    out = nodes.new('ShaderNodeOutputMaterial')
    links.new(uv.outputs['UV'], distance.inputs[0])
    links.new(distance.outputs['Value'], ramp.inputs[0])
    links.new(ramp.outputs['Color'], emit.inputs[0])
    links.new(emit.outputs[0], out.inputs['Surface'])


def load_character(pmx=PMX, repair_sleeves=True):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    if not addon_utils.enable('bl_ext.blender_org.mmd_tools', persistent=True):
        raise RuntimeError('MMD Tools unavailable')
    logging.getLogger().setLevel(logging.WARNING)
    bpy.ops.mmd_tools.import_model(filepath=str(pmx), scale=0.08, types={'MESH', 'ARMATURE', 'MORPHS'}, log_level='WARNING')
    scene = bpy.context.scene
    mesh = next(obj for obj in scene.objects if obj.type == 'MESH')
    armature = next(obj for obj in scene.objects if obj.type == 'ARMATURE')
    materials(mesh)
    if repair_sleeves:
        repair_sleeve_weights(mesh, armature)
    return scene, mesh, armature


def main():
    options = args()
    scene, _, armature = load_character()
    pose(armature, options.vmd, options.frame)
    eyes = [armature.matrix_world @ armature.pose.bones[name].head for name in ('目.L', '目.R')]
    eye_center = (eyes[0] + eyes[1]) / 2
    eye_center.y -= 0.013
    target = eye_center + Vector((0, 0, -0.15 if options.vmd else -0.19))
    camera = bpy.data.objects.new('Portrait camera', bpy.data.cameras.new('Portrait camera'))
    bpy.context.collection.objects.link(camera)
    camera.location = target + Vector((0.16, -1.75, 0.07))
    camera.rotation_euler = (target - camera.location).to_track_quat('-Z', 'Y').to_euler()
    camera.data.lens = 49 if options.vmd else 56
    camera.data.dof.use_dof = True
    camera.data.dof.aperture_fstop = 5.6
    forward = camera.rotation_euler.to_matrix() @ Vector((0, 0, -1))
    camera.data.dof.focus_distance = (eye_center - camera.location).dot(forward)
    scene.camera = camera

    area('Warm key', eye_center, (-0.76, -0.70, 0.58), 32, (1, 0.83, 0.72), 0.68)
    area('Cool fill', eye_center, (0.68, -0.54, 0.13), 8, (0.66, 0.78, 1), 1.05)
    area('Cool rim', eye_center, (0.48, 0.45, 0.31), 56, (0.45, 0.74, 1), 0.46)
    world = bpy.data.worlds.new('Ambient')
    world.node_tree.nodes['Background'].inputs[0].default_value = (0.12, 0.16, 0.25, 1)
    world.node_tree.nodes['Background'].inputs[1].default_value = 0.18
    scene.world = world
    backdrop(camera, target)
    scene.render.engine = 'CYCLES'
    scene.cycles.device = 'CPU'
    scene.cycles.samples = 24 if options.preview else 96
    scene.cycles.use_denoising = True
    scene.render.resolution_x = 1280
    scene.render.resolution_y = 960
    scene.render.resolution_percentage = 60 if options.preview else 100
    scene.view_settings.view_transform = 'AgX'
    scene.render.filepath = str(options.out.resolve())
    bpy.ops.render.render(write_still=True)


if __name__ == '__main__':
    main()
