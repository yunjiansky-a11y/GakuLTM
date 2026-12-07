"""Check preset loading at the default 24-light budget in a settled, reset scene."""
import json
from pathlib import Path
from uuid import uuid4

from live_cue_regression import call, request
from live_pool_regression import wait_for


def main():
    initial = call('gakultm.state')
    if (initial['tracks'] or initial['follow'] or initial['actorMulti'] or initial['sceneOverride']
            or initial['actorFill']['requested'] or initial['created']):
        raise RuntimeError('Use a fresh scene with reset LTM')
    if not call('gakultm.created_light_state')['available']:
        raise RuntimeError('Wait for the scene transition to finish')
    folder = Path(request('/status')['paths']['pluginsRoot']) / 'GakuLTM' / 'presets'
    prefix = 'LTM_Budget_' + uuid4().hex[:8]
    files = []
    attempted = False
    try:
        for count in (24, 25):
            path = folder / f'{prefix}_{count}.json'
            with path.open('x', encoding='utf-8') as stream:
                files.append(path)
                json.dump(dict(gain=2 if count == 24 else 3, tracks=[], rig=[
                    dict(name=f'{prefix}_{i}', kind='point', intensity=0)
                    for i in range(count)
                ]), stream)
        attempted = True
        call('gakultm.preset_load', name=files[0].stem)
        names = {f'{prefix}_{i}' for i in range(24)}
        before = wait_for(lambda: call('gakultm.created_light_state')['lights'],
                          lambda lights: {lamp['name'] for lamp in lights} == names
                          and all(lamp['enabled'] is True and lamp['intensity'] == 0 for lamp in lights))
        rejected = request('/call', dict(name='gakultm.preset_load', arguments=dict(name=files[1].stem)))
        assert rejected.get('ok') is False and all(n in rejected.get('error', '') for n in ('25', '24')), rejected
        after = call('gakultm.created_light_state')['lights']
        assert sorted(before, key=lambda lamp: lamp['id']) == sorted(after, key=lambda lamp: lamp['id']), after
        assert call('gakultm.state')['gain'] == 2
        print('24 lights loaded. 25-light preset rejected with all 24 Unity lights and gain preserved.')
    finally:
        try:
            if attempted:
                call('gakultm.reset')
                call('gakultm.gain', value=initial['gain'])
                wait_for(lambda: call('gakultm.created_light_state')['lights'],
                         lambda lights: all(lamp['enabled'] is False for lamp in lights))
        finally:
            for path in files:
                path.unlink()


if __name__ == '__main__':
    main()
