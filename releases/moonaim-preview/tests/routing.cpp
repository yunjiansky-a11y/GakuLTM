#include <cassert>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <unordered_set>
#include <utility>
#include <vector>
#include "GkLiveEquipment.hpp"
std::mutex g_mutex;
std::wstring g_assetsDir;
bool g_follow=true;
GakuHostApi host{}, *g_host=&host;
struct Fixture{int id;std::string path;};
struct {int scene=7;std::string status="ready";std::vector<Fixture> fixtures{{42,"RealLight/B"},{15,"RealLight/A"}};} g_stagePanel;
struct Light{int type=0;} light;
auto FindLightLocked(int){return &light;}
std::unordered_set<int> g_stageBeams{42,15};
bool StageTrackWritableLocked(int id){return g_stageBeams.count(id);}
struct Vec3{float x,y,z;};
Vec3 EulerToQuat(Vec3 v){return v;}
Vec3 Multiply(Vec3,Vec3 b){return b;}
struct Pose{bool enabled{},hasColor{},hasRotation{};float intensity{},angle{};std::array<float,4> color{};Vec3 rotation{};};
std::map<int,Pose> g_snapshots{{15,{}}};
#include "../src/Dmx.inl"
uint64_t gen=9;
int releases=0;
int main(){
    using namespace Dmx;
    assert(prepare() && ids[0]==15 && patch[1].address==16);
    running=true;
    std::array<uint8_t,15> slots{255,255,255,0,0,128,0,128};
    overrides[15]=E::Decode(A::Kind::MovingHead,slots,1,false);
    Pose p{};
    assert(apply(15,p) && p.hasRotation && p.intensity==3);
    g_stagePanel.scene=8;update();assert(!running && overrides.empty());
    Pose restored{};
    assert(!apply(15,restored) && restored.hasColor && restored.intensity==0);
    host.queryService=[](void*,const char*,uint32_t,uint32_t,void* output)->GakuStatus{
        auto& service=*static_cast<GakuMotionLiveEquipmentServiceV1*>(output);
        service.abiVersion=1;service.structSize=sizeof(service);
        service.getState=[](void*,GakuMotionLiveEquipmentStateV1* st){
            st->generation=gen;st->fixtureCount=1;return GAKU_OK;};
        service.readFixture=[](void*,uint64_t,uint32_t,GakuMotionLiveFixtureV1* f){
            f->id=21;f->kind=3;return GAKU_OK;};
        service.setFixture=[](void*,uint64_t token,uint32_t id,const E::Override* value){
            assert(id==21 && !value->fields && token==9);
            if(token!=gen)return GAKU_E_CONFLICT;
            ++releases;return GAKU_OK;};
        return GAKU_OK;};
    requestedLive=true;
    assert(prepare() && patch[0].kind==A::Kind::Laser);
    running=true;overrides[21]={};stop("test");assert(releases==1);
    assert(prepare());running=true;overrides[21]={};gen++;update();
    assert(!running && releases==1 && overrides.empty());
    std::cout<<"PASS fixture routing, scene change, native release and generation conflict\n";
}
