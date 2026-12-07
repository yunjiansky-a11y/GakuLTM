"""Export a long Blender fixture and verify it in an idle game scene."""
import json
from pathlib import Path
import sys
import time
from tempfile import TemporaryDirectory
from uuid import uuid4

import bpy

root = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(root / 'blender_route'), str(root / 'tests')]
from sos_ltm_exchange import export_preset
from live_cue_regression import call, request

scene = bpy.context.scene
scene.frame_start = 100
scene.frame_end = 4196
scene.render.fps = 24
scene.render.fps_base = 1
scene['LTM preset'] = json.dumps(dict(gain=1, follow=True, rig=[]))
scene['LTM origin'] = [0.0, 0.0, 0.0]
scene['LTM distance scale'] = 1.0
scene['LTM energy scale'] = 8.0
name = 'LTM_Long_' + uuid4().hex[:8]
data = bpy.data.lights.new(name, 'POINT')
light = bpy.data.objects.new(name, data)
scene.collection.objects.link(light)
data.energy = 4.0

status = call('gakultm.state')
if (call('motion.status')['playback'] != 0 or status['tracks'] or status['actorMulti']
        or status['actorFill']['requested'] or status['sceneOverride']):
    raise RuntimeError('Use stopped playback and reset LTM before testing')
pool = call('gakultm.created_light_state')
if not pool['available'] or any(lamp['enabled'] is not False for lamp in pool['lights']):
    raise RuntimeError('Use a settled scene without active test or user lights')

with TemporaryDirectory() as directory:
    exported = Path(directory) / (name + '.json')
    export_preset(scene, exported, selected=[light])
    payload = exported.read_bytes()
    keys = json.loads(payload)['tracks'][0]['keys']
    assert [key['t'] for key in keys] == [0, 4096 / 24], keys
    plugins = Path(request('/status')['paths']['pluginsRoot'])
    installed = plugins / 'GakuLTM' / 'presets' / exported.name
    with installed.open('xb') as stream:
        stream.write(payload)
    try:
        call('gakultm.preset_load', name=name)
        for cue in (0, 4096 / 24, 0):
            call('gakultm.preview', time=cue)
            deadline = time.monotonic() + 5
            while True:
                state = call('gakultm.created_light_state')
                lamp = next((item for item in state['lights'] if item['name'] == name), None)
                if (state['available'] and abs(state['sampleTime'] - cue) < 0.001
                        and lamp and lamp['enabled'] is True and lamp['intensity'] is not None
                        and abs(lamp['intensity'] - 0.5) < 0.001):
                    break
                if time.monotonic() >= deadline:
                    raise AssertionError((cue, state))
                time.sleep(0.1)
            print(f'{cue:.6f}s: {lamp["intensity"]}, enabled={lamp["enabled"]}')
    finally:
        try:
            call('gakultm.reset')
            call('gakultm.gain', value=status['gain'])
        finally:
            installed.unlink()
