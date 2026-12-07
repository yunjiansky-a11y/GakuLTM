"""Run with Blender --background --factory-startup --python-exit-code 1."""
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

import bpy
from mathutils import Vector

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_sos import bake_lights
from sos_ltm_exchange import export_preset, main, read_preset

scene = bpy.context.scene
scene.frame_start = 100
scene.frame_end = 148
scene.render.fps = 24
scene.render.fps_base = 1
preset = {
    'gain': 2,
    'rig': [dict(name='Window Face Fill', kind='point', offset=[2, 1, -3], color=[1, 1, 1], intensity=2)],
    'tracks': [dict(name='Window Face Fill', keys=[
        dict(t=0, en=True, color=[1, 0.8, 0.5], int=2),
        dict(t=1, en=False, color=[0.5, 0.8, 1], int=4),
        dict(t=2, en=True, color=[0.5, 1, 0.8], int=3),
    ])],
}
lamps = bake_lights(scene, preset, Vector((4, 3, 2)), 5, 1.5, face_scale=1)
light = lamps[0][0]
for frame, expected in ((100, 20), (123, 20 + 20 * 23 / 24), (124, 0), (147, 0), (148, 30)):
    scene.frame_set(frame)
    assert abs(light.data.energy - expected) < 0.001, (frame, light.data.energy)
with TemporaryDirectory() as directory:
    path = Path(directory) / 'exchange.json'
    export_preset(scene, path)
    output = read_preset(path)
    assert output['rig'][0]['offset'] == [2.0, 1.0, -3.0]
    keys = output['tracks'][0]['keys']
    switch = next(key for key in keys if key['t'] == 1)
    assert (keys[0]['t'], switch['t'], keys[-1]['t']) == (0, 1, 2)
    assert keys[0]['int'] == 2 and not switch['en'] and keys[-1]['int'] == 3
    assert next(key for key in keys if key['t'] == 23 / 24)['en']
    assert not next(key for key in keys if key['t'] == 47 / 24)['en']
    print('Generic 24 fps exchange verified at frames 100–148')

    # Native Blender lights do not carry any LTM metadata.
    scene.frame_end = scene.frame_start + 2
    point_data = bpy.data.lights.new('Room fixture', 'POINT')
    point = bpy.data.objects.new('Room fixture', point_data)
    scene.collection.objects.link(point)
    point.location = (7, 0, 5)
    point_data.energy = 40
    spot_data = bpy.data.lights.new('Window spot', 'SPOT')
    spot = bpy.data.objects.new('Window spot', spot_data)
    scene.collection.objects.link(spot)
    spot_data.energy = 15
    export_preset(scene, path, selected=[point, spot])
    selected = read_preset(path)
    rig = {item['name']: item for item in selected['rig']}
    assert set(rig) == {'Room fixture', 'Window spot'}
    assert all(abs(a - b) < 1e-6 for a, b in zip(rig['Room fixture']['offset'], (2, 2, -2)))
    assert rig['Room fixture']['intensity'] == 4
    assert rig['Window spot']['kind'] == 'spot' and rig['Window spot']['intensity'] == 1.5
    assert all(len(track['keys']) == 2 for track in selected['tracks'])
    assert all(track['keys'][-1]['t'] == 2 / 24 for track in selected['tracks'])
    print('Selected point and spot export retains only endpoints for static fixtures')

    fixtures = [point, spot]
    for index in range(31):
        lamp = bpy.data.objects.new(f'Budget fixture {index}', point_data)
        scene.collection.objects.link(lamp)
        fixtures.append(lamp)
    export_preset(scene, path, selected=fixtures[:32])
    assert len(read_preset(path)['rig']) == 32
    previous_output = path.read_bytes()
    try:
        export_preset(scene, path, selected=fixtures)
    except ValueError as error:
        assert '33 lights' in str(error) and 'hard limit of 32' in str(error), error
    else:
        raise AssertionError('33-light export should exceed the game hard limit')
    assert path.read_bytes() == previous_output
    print('32 lights export successfully; 33 lights leave the previous export intact')

    scene.frame_end = scene.frame_start + 4096
    export_preset(scene, path, selected=[point])
    keys = read_preset(path)['tracks'][0]['keys']
    assert [key['t'] for key in keys] == [0, 4096 / 24]
    print('4097-frame static track exports with its full duration')

    for frame in (scene.frame_start, scene.frame_end):
        point_data.energy = 10 if frame == scene.frame_start else 50
        point_data.keyframe_insert('energy', frame=frame)
    saved_frame = scene.frame_current
    saved_output = path.read_bytes()
    try:
        export_preset(scene, path, selected=[point])
    except ValueError as error:
        assert 'more than 4096 keyframes' in str(error), error
    else:
        raise AssertionError('Dense track should exceed the native keyframe limit')
    assert scene.frame_current == saved_frame
    assert path.read_bytes() == saved_output
    print('4097-key dense track is rejected without replacing the prior export')

    scene.frame_end = scene.frame_start + 2
    fixture = dict(name='Visibility fixture', kind='point', offset=[0, 0, 0], color=[1, 1, 1], intensity=0)
    visibility = dict(rig=[fixture], tracks=[dict(name=fixture['name'], keys=[
        dict(t=0, en=True, int=0), dict(t=1 / 24, en=False, int=2), dict(t=2 / 24, en=True, int=3),
    ])])
    lamp = bake_lights(scene, visibility, Vector((0, 0, 0)), 5, separate_visibility=True)[0][0]
    for offset, hidden, energy in ((0, False, 0), (1, True, 10), (2, False, 15)):
        scene.frame_set(scene.frame_start + offset)
        assert lamp.hide_render is hidden and lamp.data.energy == energy
    export_preset(scene, path, selected=[lamp])
    keys = read_preset(path)['tracks'][0]['keys']
    assert [(key['en'], key['int']) for key in keys] == [(True, 0), (False, 2), (True, 3)], keys
    print('Visibility roundtrip retains enabled zero and disabled nonzero intensity')

    # Import via the CLI entry point and reopen the saved project.
    visibility['tracks'][0]['keys'][-1]['t'] = 0.26
    visibility['tracks'][0]['keys'][:0] = [dict(t=0.26, en=False, int=9), dict(t=0, en=False, int=8)]
    path.write_text(json.dumps(visibility), encoding='utf-8')
    project = Path(directory) / 'extended.blend'
    sys.argv = [sys.argv[0], '--', 'import', '--preset', str(path), '--out', str(project)]
    main()
    bpy.ops.wm.open_mainfile(filepath=str(project))
    scene = bpy.context.scene
    assert (scene.frame_start, scene.frame_end) == (100, 107)
    lamp = next(obj for obj in scene.objects if obj.get('LTM name') == fixture['name'])
    scene.frame_set(100)
    assert not lamp.hide_render and lamp.data.energy == 0
    scene.frame_set(106)
    assert lamp.hide_render
    scene.frame_set(107)
    assert not lamp.hide_render
    export_preset(scene, path, selected=[lamp])
    last = read_preset(path)['tracks'][0]['keys'][-1]
    assert last['t'] == 7 / 24 and last['en'] and last['int'] == 3, last
    print('CLI import extends the frame range and preserves the final sampled cue after reopening')
