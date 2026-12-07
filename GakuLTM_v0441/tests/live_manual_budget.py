"""Verify manual light creation at the default budget in an idle, fresh scene."""
import json
from pathlib import Path
from urllib.error import HTTPError
from uuid import uuid4

from live_cue_regression import call, request
from live_pool_regression import read_pool, wait_for


def main():
    wait_for(lambda: call('gakultm.created_light_state'), lambda state: state['available'])
    initial = call('gakultm.state')
    if (initial['tracks'] or initial['follow'] or initial['actorMulti'] or initial['sceneOverride']
            or initial['actorFill']['requested'] or read_pool()):
        raise RuntimeError('Use a fresh scene with reset LTM')
    prefix = 'LTM_ManualBudget_' + uuid4().hex[:8]
    folder = Path(request('/status')['paths']['pluginsRoot']) / 'GakuLTM' / 'presets'
    path = folder / (prefix + '.json')
    with path.open('x', encoding='utf-8') as stream:
        json.dump(dict(tracks=[], rig=[dict(name=f'{prefix}_{i}', kind='point', intensity=0)
                                        for i in range(24)]), stream)
    try:
        call('gakultm.preset_load', name=prefix)
        pool = wait_for(read_pool, lambda lights: len(lights) == 24 and all(l['enabled'] for l in lights.values()))
        denied = request('/call', dict(name='gakultm.create_light', arguments=dict(kind='point', intensity=0)))
        assert denied.get('ok') is False and '24' in denied.get('error', ''), denied
        assert read_pool() == pool
        call('gakultm.reset')
        wait_for(read_pool, lambda lights: set(lights) == set(pool) and all(not l['enabled'] for l in lights.values()))
        name = call('gakultm.create_light', kind='point', intensity=0)['name']
        after = wait_for(read_pool, lambda lights: any(l['name'] == name and l['enabled'] for l in lights.values()))
        assert set(after) == set(pool) and sum(l['enabled'] for l in after.values()) == 1, after
    finally:
        try:
            call('gakultm.reset')
        finally:
            path.unlink()
    def cleaned():
        try:
            lights = read_pool()
        except HTTPError as error:
            if error.code != 404:
                raise
            return False
        return set(lights) == set(pool) and all(not lamp['enabled'] for lamp in lights.values())

    wait_for(cleaned, bool)
    print('Manual creation rejected at 24 active lights, then reused an existing Unity ID after reset. Final reset disabled all 24 lights.')


if __name__ == '__main__':
    main()
