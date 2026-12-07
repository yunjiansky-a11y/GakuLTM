"""Check exported samples against the original SOS light rig."""
import math
from pathlib import Path
import sys

import bpy

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ltm_bridge import LightTrack
from sos_ltm_exchange import read_preset, register_existing

scene = bpy.context.scene
register_existing(scene)
lamps = {o['LTM name']: o for o in scene.objects if o.type == 'LIGHT' and 'LTM name' in o}
path = Path(sys.argv[sys.argv.index('--') + 1])
preset = read_preset(path)
tracks = {item['name']: item['keys'] for item in preset['tracks']}
for frame in (1, 55, 61, 481, 961, 1441, 2881, 3660, 3661, 3955):
    scene.frame_set(frame)
    for rig in preset['rig']:
        lamp = lamps[rig['name']]
        color, power, rotation, enabled = LightTrack(rig, tracks[rig['name']], preset['gain']).sample((frame-1)/30)
        assert math.isclose(power * lamp['LTM watt scale'], lamp.data.energy, abs_tol=0.005), (frame, rig['name'], power, lamp.data.energy)
        assert max(abs(a-b) for a,b in zip(color, lamp.data.color)) < 0.0001
        assert abs(rotation.dot(lamp.rotation_quaternion)) > 0.9999
print('Validated 100 sampled lamp states')
