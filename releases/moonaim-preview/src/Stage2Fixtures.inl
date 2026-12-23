// Only claim real Unity point/spot lights under one additive RealLight hierarchy.
// A scan revision represents a new set of wrappers. Never reuse old pointers.
void PopulateStockLocked(StagePanelState& panel) {
    static std::string lastMount;
    static int seenRevision=-1;
    static std::vector<StagePanelState::Fixture> cache;
    static int cachedScene=0;
    static bool ambiguous=false;
    if (lastMount!=panel.stage || !g_stagePanel.stock) {
        lastMount=panel.stage;
        cache.clear(); cachedScene=0; ambiguous=false;
        seenRevision=g_scanRevision;
        g_pendingAutoRescan=true;
        g_autoRescanAt=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    }
    if(seenRevision!=g_scanRevision) {
        seenRevision=g_scanRevision;
        cache.clear();
        Stage2::Scene pick;
        void* type=BeamTypeObject();
        for(const auto& light:g_lights) {
            if(!Stage2::candidate(light.path,light.type) || g_createdIds.count(light.id) ||
               !IsAlive(light.component)) continue;
            void* go=GetGameObject(light.component);
            const int handle=GetObjectScene(go);
            if(!handle || handle==g_lastActiveSceneHandle) continue;
            pick.observe(handle,g_lastActiveSceneHandle);
            if(pick.ambiguous) break;
            cache.push_back({light.id,light.name,light.path,type && GetComponentDirect(go,type),
                false,light.position,light.euler});
        }
        cachedScene=pick.unique(); ambiguous=pick.ambiguous;
        if(!cachedScene) cache.clear();
    }
    panel.scene=cachedScene;
    panel.fixtures=cache;
    for(auto& f:panel.fixtures) f.leased=HasStageBeamLocked(f.id);
    if(!cachedScene) panel.status=ambiguous?"ambiguous":"scan_required";
    else if(panel.flags.suppressed()) panel.status="groups_off";
    else if(panel.flags.conflicts()) panel.status="native_active";
    else panel.status="ready";
}
