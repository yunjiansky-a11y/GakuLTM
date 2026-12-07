"""Verify actor rigs reuse pooled Unity lights in an idle two-idol scene."""
import time

from live_cue_regression import call


def wait_for(read, predicate):
    deadline = time.monotonic() + 5
    while True:
        state = read()
        if predicate(state):
            return state
        if time.monotonic() >= deadline:
            raise AssertionError(state)
        time.sleep(0.1)


def read_pool():
    state = call('gakultm.created_light_state')
    if not state['available']:
        raise RuntimeError('Light readback unavailable in current scene')
    return {lamp['id']: lamp for lamp in state['lights']}


def main():
    motion = call('motion.status')
    state = call('gakultm.state')
    pool = read_pool()
    if (motion['playback'] != 0 or state['actorCount'] != 2 or state['tracks']
            or state['actorMulti'] or len(pool) < 4
            or any(lamp['enabled'] is not False for lamp in pool.values())):
        raise RuntimeError('Use stopped playback with two idols and at least four pooled, disabled lights')

    previous_rigs = {}
    try:
        for cycle in range(2):
            call('gakultm.actor_multi', enabled=True)
            snapshot = wait_for(lambda: call('gakultm.actor_rig_state'), lambda result:
                result['available'] and len(result['actors']) == 2
                and all(len(actor['lights']) == 2 and all(lamp['enabled'] for lamp in actor['lights'])
                        for actor in result['actors']))
            rigs = {actor['id']: {lamp['role']: lamp['id'] for lamp in actor['lights']}
                    for actor in snapshot['actors']}
            active_ids = {lamp_id for rig in rigs.values() for lamp_id in rig.values()}
            assert all(rig.keys() == {'key', 'rim'} for rig in rigs.values()), rigs
            assert len(active_ids) == 4 and active_ids <= pool.keys(), rigs
            current = read_pool()
            assert current.keys() == pool.keys()
            assert all(lamp['enabled'] is (lamp_id in active_ids)
                       for lamp_id, lamp in current.items()), current
            if cycle:
                assert rigs == previous_rigs, (previous_rigs, rigs)
            previous_rigs = rigs
            call('gakultm.actor_multi', enabled=False)
            wait_for(read_pool, lambda current: current.keys() == pool.keys()
                     and all(lamp['enabled'] is False for lamp in current.values()))
            print(f'Cycle {cycle + 1}: {rigs}; all {len(pool)} pooled lights disabled on release')
    finally:
        call('gakultm.actor_multi', enabled=False)


if __name__ == '__main__':
    main()
