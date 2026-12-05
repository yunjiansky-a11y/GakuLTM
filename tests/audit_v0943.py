from pathlib import Path
root = Path(__file__).resolve().parents[1]
src = (root / 'src' / 'GakuLTM.cpp').read_text(encoding='utf-8')
checks = {
    'InvokeOk no longer calls CallInstance': 'CallInstance<' not in src[src.index('bool InvokeOk'):src.index('bool ReadBool(', src.index('bool InvokeOk'))],
    'profile and sharedProfile both resolved': 'profiles[0] = InvokeEx(volume, getProfile' in src and 'profiles[1] = InvokeEx(volume, getShared' in src,
    'components field fallback exists': 'FindFieldRef(profile, "components", componentsField)' in src,
    'GCHandle transfer exists': 'found->componentHandle = previous.componentHandle' in src and 'found->transformHandle = previous.transformHandle' in src,
    'old handles zeroed after transfer': 'previous.componentHandle = 0;' in src and 'previous.transformHandle = 0;' in src,
    'version bumped': '"GakuLTM 灯光台", "0.9.44.1"' in src,
}
for name, ok in checks.items():
    print(('PASS' if ok else 'FAIL') + ': ' + name)
if not all(checks.values()):
    raise SystemExit(1)
ui1 = (root / 'ui' / 'app.js').read_bytes()
ui2 = (root / 'GakuLTM.UI' / 'app.js').read_bytes()
assert ui1 == ui2, 'UI app.js copies differ'
print('PASS: UI app.js copies identical')
