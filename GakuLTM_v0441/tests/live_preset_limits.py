"""Verify preset limits against an idle game in a settled scene."""
import json
from pathlib import Path
import time
from uuid import uuid4

from live_cue_regression import call, request


def main():
    initial = call('gakultm.state')
    pool = call('gakultm.created_light_state')
    if (initial['tracks'] or initial['follow'] or initial['sceneOverride'] or initial['actorMulti']
            or initial['actorFill']['requested'] or call('motion.status')['playback'] != 0
            or not pool['available'] or any(lamp['enabled'] is not False for lamp in pool['lights'])):
        raise RuntimeError('Reset LTM and stop motion in a settled scene before running this test')

    prefix = 'LTM_Limits_' + uuid4().hex[:8]
    root = Path(request('/status')['paths']['pluginsRoot']) / 'GakuLTM' / 'presets'
    fixture = dict(name=prefix, keys=[dict(t=i / 24, int=0.125) for i in range(4096)])
    base = dict(gain=2, follow=True, rig=[dict(name=prefix, kind='point', intensity=0.25)], tracks=[fixture])
    cases = {
        'valid': base,
        'keys': dict(base, tracks=[dict(fixture, keys=fixture['keys'] + [dict(t=4096 / 24)])]),
        'tracks': dict(base, tracks=[dict(name=f'{prefix}_{i}', keys=[]) for i in range(65)]),
    }
    files = []
    load_attempted = False
    try:
        for name, payload in cases.items():
            path = root / f'{prefix}_{name}.json'
            with path.open('x', encoding='utf-8') as stream:
                files.append(path)
                json.dump(payload, stream)
        load_attempted = True
        call('gakultm.preset_load', name=prefix + '_valid')
        deadline = time.monotonic() + 5
        while True:
            lights = call('gakultm.created_light_state')['lights']
            lamp = next((item for item in lights if item['name'] == prefix), None)
            if lamp and lamp['enabled'] is True and abs(lamp['intensity'] - 0.25) < 0.001:
                break
            if time.monotonic() >= deadline:
                raise AssertionError(lights)
            time.sleep(0.1)
        for suffix, limit in [('keys', '4096'), ('tracks', '64')]:
            result = request('/call', dict(name='gakultm.preset_load', arguments=dict(name=f'{prefix}_{suffix}')))
            assert result.get('ok') is False and limit in result.get('error', ''), result
            if suffix == 'keys':
                assert prefix in result['error'], result
            live = call('gakultm.state')
            assert live['tracks'] == 1 and live['follow'] and live['gain'] == 2, live
            assert lamp in call('gakultm.created_light_state')['lights']
            print(f'{suffix}: {limit} limit reported, active light preserved')
    finally:
        try:
            if load_attempted:
                call('gakultm.reset')
                call('gakultm.gain', value=initial['gain'])
        finally:
            for path in files:
                path.unlink()


if __name__ == '__main__':
    main()
