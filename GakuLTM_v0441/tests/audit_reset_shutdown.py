from pathlib import Path
import re
src = Path(__file__).resolve().parents[1] / 'src' / 'GakuLTM.cpp'
s = src.read_text(encoding='utf-8')

def body_after(marker, next_marker):
    a = s.index(marker)
    b = s.index(next_marker, a)
    return s[a:b]

reset = body_after('else if (method == "lighting.reset")', 'else if (method == "lighting.presets")')
restore = body_after('void RestoreAllLocked()', '// -------------------------------------------------------------- transport')
shutdown = body_after('void Shutdown(void*)', '\n}\n\nnamespace')
assert 'UnrootHandle(' not in reset, 'reset handler must not free GCHandles on panel thread'
assert 'g_retiredTracks.push_back(std::move(old))' in reset, 'reset must transfer tracks to retirement queue'
assert 'g_deleteQueue.clear()' in reset, 'reset must cancel stale destroy requests'
assert 'DestroyCreatedLightLocked(' not in restore, 'RestoreAllLocked must not destroy created lights'
assert 'DestroyGameObject(' not in restore, 'RestoreAllLocked must not call Object.Destroy'
assert 'Object.Destroy skipped' in restore, 'non-destructive reset/shutdown diagnostic missing'
assert 'if (g_api.ready) RestoreAllLocked();' in shutdown, 'shutdown must use non-destructive restore'
print('PASS: reset handler has no direct UnrootHandle')
print('PASS: reset transfers Track handles to main-thread retirement queue')
print('PASS: reset cancels pending create/delete/disable work')
print('PASS: RestoreAllLocked contains no Object.Destroy path')
print('PASS: Shutdown uses non-destructive RestoreAllLocked')
