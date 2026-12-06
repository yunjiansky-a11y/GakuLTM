"""Render the saved SOS scene to H.264/AAC with Blender's built-in encoder."""
import argparse
from pathlib import Path
import sys

import bpy

parser = argparse.ArgumentParser()
parser.add_argument('--out', type=Path, required=True)
parser.add_argument('--end', type=int)
parser.add_argument('--start', type=int)
parser.add_argument('--samples', type=int, default=12)
parser.add_argument('--percent', type=int, default=50)
parser.add_argument('--engine', choices=('CYCLES', 'BLENDER_EEVEE'), default='CYCLES')
params = parser.parse_args(sys.argv[sys.argv.index('--') + 1:])
scene = bpy.context.scene
if params.start:
    scene.frame_start = max(scene.frame_start, params.start)
if params.end:
    scene.frame_end = min(scene.frame_end, params.end)
if scene.frame_start > scene.frame_end:
    parser.error('Start frame must precede end frame')
scene.render.engine = params.engine
if params.engine == 'CYCLES':
    preferences = bpy.context.preferences.addons['cycles'].preferences
    preferences.compute_device_type = 'CUDA'
    preferences.get_devices()
    for device in preferences.devices:
        device.use = device.type == 'CUDA'
    scene.cycles.device = 'GPU' if any(d.use for d in preferences.devices) else 'CPU'
    scene.cycles.samples = params.samples
else:
    scene.eevee.taa_render_samples = params.samples
scene.render.resolution_percentage = params.percent
scene.render.use_persistent_data = True
scene.render.image_settings.media_type = 'VIDEO'
scene.render.ffmpeg.format = 'MPEG4'
scene.render.ffmpeg.codec = 'H264'
scene.render.ffmpeg.audio_codec = 'AAC'
scene.render.filepath = str(params.out.resolve())
bpy.ops.render.render(animation=True)
