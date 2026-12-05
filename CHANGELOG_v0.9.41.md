# GakuLTM v0.9.41

## Refactor
- Reuse same-name generated lights during preset switching.
- Reuse disabled generated lights when rig names differ, so the 12-light cap does not block replacement rigs.
- Avoid duplicate GCHandle roots when reusing existing Unity Light objects.
- Refresh cached LightInfo metadata after a reused light is reconfigured.
- Defer GCHandle release after Unity Object.Destroy until fake-null is observed.
- Rebind tracks when Unity wrapper pointers change even if InstanceID is unchanged.
- Fix recursive locking in RestoreAllLocked and deferred-create scan processing.
- Clear stale disable requests on preset replacement.
- Log disable invocation and enabled-state readback.

## Validation
- JavaScript syntax, preset regression, and C++20 syntax-only checks pass.
- Windows toolchain build and in-game validation remain pending.
