"""Run in background Blender with an idle, settled game scene."""
from pathlib import Path
import sys
import time
from urllib.error import HTTPError
from uuid import uuid4

import bpy

here = Path(__file__).resolve().parent
sys.path[:0] = [str(here), str(here.parent / 'tests')]
from live_cue_regression import call, request
from sos_ltm_exchange import export_preset


def wait_for_lights(predicate):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        try:
            state = call('gakultm.created_light_state')
        except HTTPError as error:
            if error.code != 404:
                raise
        else:
            if state['available'] and predicate(state['lights']):
                return state['lights']
        time.sleep(0.15)
    raise AssertionError('Expected Unity light state did not arrive')


def main():
    initial = call('gakultm.state')
    assert not any(initial[k] for k in ('tracks', 'follow', 'actorMulti', 'sceneOverride'))
    assert not initial['actorFill']['requested']
    baseline = wait_for_lights(lambda lights: all(lamp['enabled'] is False for lamp in lights))
    original_limit = call('gakultm.light_limit')['limit']
    name = 'LTM_BlenderBudget_' + uuid4().hex[:8]
    scene = bpy.context.scene
    scene.frame_end = scene.frame_start + 1
    scene['LTM preset'] = '{"gain":1,"follow":true,"rig":[],"tracks":[]}'
    scene['LTM origin'] = [0.0, 0.0, 0.0]
    scene['LTM distance scale'] = 1.0
    scene['LTM energy scale'] = 8.0
    data = bpy.data.lights.new(name, 'POINT')
    data.energy = 0
    fixtures = []
    for index in range(32):
        lamp = bpy.data.objects.new(f'{name}_{index:02}', data)
        scene.collection.objects.link(lamp)
        fixtures.append(lamp)
    root = Path(request('/status')['paths']['pluginsRoot']) / 'GakuLTM' / 'presets'
    path = root / (name + '.json')
    path.touch(exist_ok=False)
    loaded = False
    try:
        export_preset(scene, path, selected=fixtures)
        assert call('gakultm.light_limit', limit=24)['limit'] == 24
        rejection = request('/call', dict(name='gakultm.preset_load', arguments=dict(name=name)))
        assert rejection.get('ok') is False and all(n in rejection.get('error', '') for n in ('32', '24')), rejection
        assert wait_for_lights(lambda lights: lights == baseline) == baseline
        assert call('gakultm.light_limit', limit=32)['limit'] == 32
        loaded = True
        call('gakultm.preset_load', name=name)
        names = {lamp.name for lamp in fixtures}
        lamps = wait_for_lights(lambda lights: {lamp['name'] for lamp in lights} == names
                                and all(lamp['enabled'] is True and lamp['intensity'] == 0 for lamp in lights))
        assert len({lamp['id'] for lamp in lamps}) == 32
        print('Blender export rejected at budget 24 and loaded as 32 Unity lamps at budget 32.')
    finally:
        try:
            if loaded:
                call('gakultm.reset')
                call('gakultm.gain', value=initial['gain'])
                wait_for_lights(lambda lights: all(lamp['enabled'] is False for lamp in lights))
        finally:
            try:
                assert call('gakultm.light_limit', limit=original_limit)['limit'] == original_limit
            finally:
                path.unlink()


if __name__ == '__main__':
    main()
