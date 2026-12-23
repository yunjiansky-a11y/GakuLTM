#include <atomic>
#include <cassert>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>
#include <chrono>
#include "GakuWebPanel.h"
#include "GakuStageApi.h"
#include "Stage2Policy.hpp"
#include "../src/Json.inl"
struct StagePanelState {
    bool stock=false;
    Stage2::Flags flags;
    std::string stage;
    const char* status="waiting";
    int scene{};
    struct Fixture { int id; std::string name,path; bool beam,leased; int pos,rot; };
    std::vector<Fixture> fixtures;
} g_stagePanel;
struct Light { int id,type; std::string path,name; void* component; int position{},euler{}; };
std::vector<Light> g_lights;
int g_scanRevision=0,g_lastActiveSceneHandle=7;
std::unordered_set<int> g_createdIds;
bool g_pendingAutoRescan=false;
std::chrono::steady_clock::time_point g_autoRescanAt;
void* BeamTypeObject(){return nullptr;}
void* GetComponentDirect(void*,void*){return nullptr;}
void* GetGameObject(void* obj){return obj;}
int GetObjectScene(void* obj){return *static_cast<int*>(obj);}
bool IsAlive(void* ptr){return ptr!=nullptr;}
bool IsStageFixtureLocked(int id){
    for(auto& f:g_stagePanel.fixtures) if(id==f.id)return true;
    return false;
}
bool HasStageBeamLocked(int){return false;}
GakuHostApi host{};
GakuHostApi* g_host=&host;
#include "../src/Stage2Bridge.inl"
#include "../src/Stage2Fixtures.inl"
unsigned enabled=0xfd; // equipment already muted
int failIndex=-1, status=1;
bool getStatus(GakuStageStatusSnapshot* out) {
    out->apiVersion=1;out->enabled=true;out->sourceKind=1;
    out->mountStatus=status;out->durationSeconds=131.8f;
    std::strcpy(out->activeStageId,"moon");return true;
}
GakuStatus panelMessage(void*,const char* req,uint32_t cap,char* buf,uint32_t* size) {
    Json m;
    assert(ParseJson(req,m));
    auto method=m.Get("method")->Str();
    if (method=="stage.console.settings") {
        auto params=m.Get("params");
        assert(params->Get("key")->Str()=="track");
        const int n=int(params->Get("track")->Num());
        assert(n==0 || n==1 || n==4);
        if(n==failIndex) return GAKU_E_UNAVAILABLE;
        if(params->Get("value")->AsBool()) enabled|=1u<<n;
        else enabled&=~(1u<<n);
    } else assert(method=="stage.status");
    auto s=R"({"ok":true,"result":{"activeStageId":"moon","playing":true,"nativeTimeline":true,"availableStageTracks":255,"availableLightingGroups":10,"enabledLightingGroups":10,"preservePhotography":false,"enabledTracks":)"+std::to_string(enabled)+"}}";
    *size=uint32_t(s.size()+1);
    if(*size>cap)return GAKU_E_SIZE;
    std::memcpy(buf,s.c_str(),*size);return GAKU_OK;
}
GakuStatus query(void*,const char* name,uint32_t ver,uint32_t size,void* out){
    assert(ver==1);
    if (!strcmp(name,"gakustage.service/v1")) {
        assert(size==sizeof(GakuStageServiceV1));
        *static_cast<GakuStageServiceV1*>(out)={1,size,nullptr,nullptr,nullptr,getStatus,nullptr};
    } else {
        assert(!strcmp(name,"gakustage.web-panel/v1") && size==sizeof(GakuWebPanelServiceV1));
        auto* web=static_cast<GakuWebPanelServiceV1*>(out);
        web->abiVersion=ver;web->structSize=size;web->handleMessage=panelMessage;
    }
    return GAKU_OK;
}
StagePanelState read(){
    Json m; assert(StageRequest(R"({"method":"stage.status"})",m));
    StagePanelState p;p.stage="moon";
    ReadStockPanel(*m.Get("result"),p);
    if(p.stock) PopulateStockLocked(p);
    return p;
}
int main(){
    host.queryService=query;
    ReadNativeStage();assert(stageLoaded());
    int scene=-5,foreign=-6,owner=7;
    g_lights={{1,0,"RealLight/spot","spot",&scene},{2,1,"RealLight/sun","sun",&scene},
              {3,0,"Other/spot","spot",&foreign},{4,2,"RealLight/pt","pt",&owner},
              {5,0,"RealLight/created","created",&foreign}};
    g_createdIds.insert(5);
    g_stagePanel=read();assert(g_pendingAutoRescan && g_stagePanel.stock && stagePlaying);
    assert(std::string(g_stagePanel.status)=="scan_required");
    ++g_scanRevision;g_stagePanel=read();
    assert(g_stagePanel.scene==scene && g_stagePanel.fixtures.size()==1);
    assert(std::string(g_stagePanel.status)=="native_active");
    const unsigned mask=g_stagePanel.flags.conflicts();
    assert(mask==17);
    failIndex=4;assert(SwitchTracks("moon",mask,false)==0 && enabled==0xfd);
    failIndex=-1;assert(SwitchTracks("moon",mask,false)==mask && enabled==0xec);
    g_stagePanel=read();assert(std::string(g_stagePanel.status)=="ready");
    localStage.scene=scene;
    uint64_t token{};
    assert(LocalAcquire(scene,4,0,&token)!=GAKU_OK);
    assert(LocalAcquire(scene,1,0,&token)==GAKU_OK);
    assert(LocalValidate(scene,token)==GAKU_OK);
    localStage.invalidate();assert(LocalValidate(scene,token)!=GAKU_OK);
    assert(SwitchTracks("moon",mask,true)==mask && enabled==0xfd);
    g_lights.push_back({6,2,"RealLight/other","other",&foreign});
    ++g_scanRevision;g_stagePanel=read();
    assert(!g_stagePanel.scene && std::string(g_stagePanel.status)=="ambiguous");
    status=2;ReadNativeStage();assert(!stageLoaded() && !read().stock);
    Stage2::Flags flags{255,255,10,2};assert(flags.suppressed());
    Stage2::Clock clock;
    clock.sample(1,2,true,1000);assert(clock.at(1100,10)==1.2);
    clock.sample(1,2,true,1200);assert(clock.at(2000,10)==1.8);
    clock.sample(0,1,true,2010);assert(clock.at(2010,10)==0);
    clock.sample(2,1,false,2030);assert(clock.at(2400,10)==2);
    clock.sample(2,1,true,2500);assert(clock.at(2800,2.1)==2.1);
    std::cout<<"PASS Stage 2 mock host, masks, rollback, discovery, lease, clock\n";
}
