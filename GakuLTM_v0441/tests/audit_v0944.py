from pathlib import Path
root = Path(__file__).resolve().parents[1]
src = (root / "src" / "GakuLTM.cpp").read_text(encoding="utf-8")

def check(ok, message):
    print(("PASS" if ok else "FAIL") + ": " + message)
    if not ok:
        raise SystemExit(1)

render_start = src.index("void RenderFrame(void*, int)\n\t{")
render = src[render_start:src.index("GakuStatus Activate", render_start)]
tick_start = src.index("void Tick(")
tick = src[tick_start:src.index("void OnDesktopUi(", tick_start)]
check("MaintainActorLighting();" in render and "ApplyActorLightingWrites();" in render,
      "render callback serializes actor resolve and writes")
check("if (RenderFrameHookActive()) return;" in tick and
      tick.index("if (RenderFrameHookActive()) return;") < tick.index("MaintainActorLighting();"),
      "Tick exits before actor state access when render hook is active")
check("MaintainActorLighting();" in tick and "ApplyActorLightingWrites();" in tick,
      "Tick keeps a single-thread fallback when render hook is unavailable")
check("g_actorResolveRequest.store(true, std::memory_order_relaxed);" in src,
      "UI and preset paths request actor re-resolve through an atomic flag")
panel = src[src.index("GakuStatus WebHandleMessage"):src.index("void Tick(")]
check("g_actor.nextResolve =" not in panel,
      "panel thread no longer writes actor nextResolve directly")
# All nextResolve writes must be in actor runtime maintenance or cleanup.
forbidden = []
for lineno, line in enumerate(src.splitlines(), 1):
    if "g_actor.nextResolve" in line and not (1710 <= lineno <= 1785):
        forbidden.append((lineno, line))
check(not forbidden, "actor resolve deadline is confined to actor runtime functions")
check('"0.9.44"' in src, "plugin version bumped to 0.9.44")
