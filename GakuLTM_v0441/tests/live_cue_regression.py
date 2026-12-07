"""Run in an idle GakuMotion-compatible scene with no active LTM tracks."""
import argparse
import json
from pathlib import Path
import time
import urllib.request
from uuid import uuid4


BASE = 'http://127.0.0.1:17170'


def request(path, payload=None):
    if payload is not None:
        payload = urllib.request.Request(
            BASE + path, json.dumps(payload).encode('utf-8'),
            {'Content-Type': 'application/json'},
        )
    with urllib.request.urlopen(payload or BASE + path, timeout=8) as response:
        return json.load(response)


def call(tool_name, **arguments):
    result = request('/call', {'name': tool_name, 'arguments': arguments})
    if not result.get('ok'):
        raise RuntimeError((tool_name, result))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('motion_key', help='Non-SOS GakuMotion library key, at least five seconds long')
    parser.add_argument('--duplicate-cues', action='store_true', help='Verify the last key wins at duplicate times')
    args = parser.parse_args()
    before = call('motion.status')
    lighting = call('gakultm.state')
    if not before['ready'] or before['playback'] != 0 or lighting['tracks'] or lighting['actorMulti'] or lighting['sceneOverride'] or lighting['actorFill']['requested']:
        parser.error('Use a bound actor with stopped playback and reset LTM')

    name = 'LTM_Cue_' + uuid4().hex[:8]
    point, spot = name + ' Point', name + ' Spot'
    root = Path(request('/status')['paths']['pluginsRoot'])
    path = root / 'GakuLTM' / 'presets' / (name + '.json')
    rig = [dict(name=point, kind='point', offset=[0, 1, 0], intensity=0),
           dict(name=spot, kind='spot', offset=[1, 1, 0], intensity=1)]
    tracks = [dict(name=point, keys=[dict(t=t, en=on, int=power, color=[1, 1, 1])
                                   for t, on, power in ((0, False, 0), (1, True, 1), (3, True, 3), (4, False, 3))]),
              dict(name=spot, keys=[dict(t=t, en=on, int=power, color=[1, 1, 1])
                                  for t, on, power in ((0, True, 1), (2, False, 1), (3, True, 1))])]
    if args.duplicate_cues:
        # Conflicting earlier keys at the start, interior and final cue.
        tracks[0]['keys'][:0] = [dict(t=t, en=enabled, int=9, color=[1, 1, 1])
                                  for t, enabled in ((4, True), (0, True), (1, False))]
        tracks[1]['keys'].insert(0, dict(t=2, en=True, int=9, color=[1, 1, 1]))
    with path.open('x', encoding='utf-8') as stream:
        json.dump(dict(gain=2, follow=True, rig=rig, tracks=tracks), stream)
    try:
        loaded = call('motion.load', motion_key=args.motion_key, autoplay=False)
        assert loaded['loadedMotionKey'] == args.motion_key and loaded['duration'] >= 5, loaded
        call('gakultm.preset_load', name=name)
        cases = [(0, 0, False, True), (0.9, 1.8, False, True), (1, 2, True, True),
                 (2, 4, True, False), (2.5, 5, True, False), (3, 6, True, True),
                 (4, 6, False, True), (4.5, 6, False, True), (0, 0, False, True)]
        for cue, power, point_on, spot_on in cases:
            call('motion.transport', action='seek', value=cue)
            time.sleep(0.25)
            snapshot = call('gakultm.created_light_state')
            assert snapshot['available'] and abs(snapshot['sampleTime'] - cue) < 0.005, snapshot
            by_name = {lamp['name']: lamp for lamp in snapshot['lights']}
            for light_name, expected_power, expected_enabled in ((point, power, point_on), (spot, 2, spot_on)):
                lamp = by_name[light_name]
                assert lamp['enabled'] is expected_enabled and abs(lamp['intensity'] - expected_power) < 0.01, lamp
            print(f'{cue:g}s point={power:g}/{point_on} spot=2/{spot_on}')
    finally:
        try:
            call('gakultm.reset')
            call('gakultm.gain', value=lighting['gain'])
            if before['loadedMotionKey']:
                call('motion.load', motion_key=before['loadedMotionKey'], autoplay=False)
            call('motion.transport', action='stop')
        finally:
            path.unlink()


if __name__ == '__main__':
    main()
