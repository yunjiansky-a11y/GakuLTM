// Stock GakuStage 2.0 publishes status and track switches, not per-light leases.
// Never advertise our local guard as a cross-plugin service. Unity thread only.
GakuStageStatusSnapshot stageNow{};
bool stagePresent = false;
std::atomic<bool> useStageClock{false};
bool stagePlaying = false;
bool stageLoaded() {
    return stagePresent && stageNow.mountStatus == GAKU_STAGE_STATUS_LOADED &&
        stageNow.enabled && stageNow.sourceKind == GAKU_STAGE_SOURCE_NATIVE_LIVE &&
        stageNow.activeStageId[0] && std::isfinite(stageNow.durationSeconds) && stageNow.durationSeconds>0;
}
void ReadNativeStage() {
    GakuStageServiceV1 api{};
    stageNow={};
    stagePresent=g_host && g_host->queryService &&
        g_host->queryService(g_host->hostContext,"gakustage.service/v1",1,sizeof(api),&api)==GAKU_OK &&
        api.apiVersion==1 && api.structSize>=sizeof(api) && api.GetStatus &&
        api.GetStatus(&stageNow) && stageNow.apiVersion==1;
    stageNow.activeStageId[sizeof(stageNow.activeStageId)-1]=0;
}
struct StageGuard {
    int scene=0;
    uint64_t serial=0;
    std::unordered_map<uint64_t,int> claims;
    void invalidate() { scene=0; claims.clear(); }
} localStage;
GakuStatus LocalAcquire(int32_t scene,int32_t light,int32_t,uint64_t* token) {
    if(!token || !scene || scene!=localStage.scene || scene!=g_stagePanel.scene ||
       !g_stagePanel.stock || !IsStageFixtureLocked(light) || HasStageBeamLocked(light)) return GAKU_E_CONFLICT;
    *token=++localStage.serial;
    localStage.claims.emplace(*token,light);
    return GAKU_OK;
}
GakuStatus LocalValidate(int32_t scene,uint64_t token) {
    return scene && scene==localStage.scene && localStage.claims.count(token)?GAKU_OK:GAKU_E_UNAVAILABLE;
}
GakuStatus LocalRelease(uint64_t token) {
    return localStage.claims.erase(token)?GAKU_OK:GAKU_E_UNAVAILABLE;
}

struct StageTrackRequest {std::string stage; bool restore;};
std::optional<StageTrackRequest> trackRequest;
unsigned changedTracks=0; // Only the bits we switched off, never the user's disabled bits.
std::string changedMount;
std::string stageNotice;

bool StageRequest(const std::string& request,Json& response) {
    GakuWebPanelServiceV1 api{};
    if(!g_host || !g_host->queryService ||
       g_host->queryService(g_host->hostContext,"gakustage.web-panel/v1",GAKU_WEB_PANEL_VERSION,
          sizeof(api),&api)!=GAKU_OK || api.abiVersion!=GAKU_WEB_PANEL_VERSION || api.structSize<sizeof(api) || !api.handleMessage) return false;
    // Stage returns the full snapshot even on set. Never repeat a mutating request on E_SIZE.
    static thread_local std::vector<char> buffer(1024*1024);
    uint32_t size=0;
    if(api.handleMessage(api.context,request.c_str(),static_cast<uint32_t>(buffer.size()),
        buffer.data(),&size)!=GAKU_OK || size==0 || size>buffer.size()) return false;
    if(buffer[size-1]!=0) return false;
    return ParseJson(buffer.data(),response) && response.Get("ok") && response.Get("ok")->AsBool(false);
}
bool ChangeNativeTrack(int index,bool enable,const std::string& expected) {
    Json result;
    const std::string request=R"({"v":1,"id":1,"type":"request","method":"stage.console.settings","params":{"key":"track","track":)" +
        std::to_string(index)+R"(,"value":)"+(enable?"true":"false")+"}}";
    if(!StageRequest(request,result)) return false;
    const auto* s=result.Get("result");
    return s && s->Get("activeStageId") && s->Get("activeStageId")->Str()==expected &&
        s->Get("enabledTracks") && s->Get("enabledTracks")->kind==Json::Number &&
        bool(int(s->Get("enabledTracks")->Num()) & (1<<index))==enable;
}

// Do not touch the user's pre-muted tracks, or unmute unrelated directors.
// If a pause fails, reverse confirmed changes. Retain failed rollback bits.
unsigned SwitchTracks(const std::string& stage,unsigned mask,bool restore) {
    unsigned applied=0;
    for(int index:{0,1,4}) {
        const unsigned bit=1u<<index;
        if(!(mask&bit)) continue;
        if(ChangeNativeTrack(index,restore,stage)) applied|=bit;
        else if(!restore) {
            for(int undo:{0,1,4}) {
                if((applied&(1u<<undo)) && ChangeNativeTrack(undo,true,stage)) applied&=~(1u<<undo);
            }
            break;
        }
    }
    return applied;
}
void ReadStockPanel(const Json& mount,StagePanelState& panel) {
    if(!stageLoaded() || panel.stage!=stageNow.activeStageId || !mount.Get("nativeTimeline") ||
       !mount.Get("nativeTimeline")->AsBool()) {panel.status="timeline_unavailable";return;}
    stagePlaying=mount.Get("playing") && mount.Get("playing")->AsBool();
    const auto mask=[&](const char* key,unsigned& value) {
        auto* field=mount.Get(key);
        if(!field || field->kind!=Json::Number || !(field->Num()>=0 && field->Num()<=65535) ||
           std::floor(field->Num())!=field->Num()) return false;
        value=unsigned(field->Num());return true;
    };
    if(!mask("availableStageTracks",panel.flags.available) || !mask("enabledTracks",panel.flags.enabled) ||
       !mask("availableLightingGroups",panel.flags.groups) || !mask("enabledLightingGroups",panel.flags.activeGroups) ||
       !(panel.flags.groups & 2) || (mount.Get("preservePhotography") && mount.Get("preservePhotography")->AsBool())) {
        panel.status="groups_off";return;
    }
    panel.stock=true;
}
