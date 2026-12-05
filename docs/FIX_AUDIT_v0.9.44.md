# v0.9.44 Reset/Shutdown follow-up audit

## Changes in this follow-up

1. `lighting.reset` no longer calls `UnrootHandle` from the WebView/message handler thread. It moves each old `Track` into `g_retiredTracks`; the existing Tick path releases those handles under `g_mutex` on the plugin main-thread path.
2. Reset cancels queued create/delete/disable operations so an old queued delete cannot invoke `Object.Destroy` before the reset request is processed.
3. `RestoreAllLocked` no longer calls `DestroyCreatedLightLocked` or `DestroyGameObject`. It disables plugin-created lights and retains their GameObjects and GC roots for reuse or process exit. Reset/Shutdown therefore do not invoke `Object.Destroy` for self-created lights.
4. Shutdown continues to call `RestoreAllLocked`, so it follows the same non-destructive path. Since no later Tick is guaranteed after Shutdown, outstanding GCHandles are intentionally not force-freed there; this favors avoiding use-after-free over eager cleanup. They remain bounded by the plugin's object/track limits and are reclaimed when the game process exits.

## Behavior change / trade-off

Reset no longer physically destroys plugin-created GameObjects. It disables them and retains them in the plugin's created-light pool. This is deliberate: the historical crash repeatedly occurred at `GameAssembly+0x94099b`, and delayed GCHandle release does not prove that `Object.Destroy` itself is safe. Explicit per-light deletion remains a separate path and has not been changed by this follow-up.

## Static audit

`tests/audit_reset_shutdown.py` verifies:
- no `UnrootHandle` call remains in the `lighting.reset` handler;
- Track handles are transferred to `g_retiredTracks`;
- reset clears stale create/delete/disable queues;
- `RestoreAllLocked` contains no `DestroyCreatedLightLocked` or `DestroyGameObject` call;
- Shutdown uses the non-destructive restore path.

C++ compilation and in-game behavior have not been verified in this environment.
