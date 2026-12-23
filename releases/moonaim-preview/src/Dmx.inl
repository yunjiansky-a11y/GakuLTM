// All state under g_mutex. Only Tick starts the receiver or updates Motion.
namespace Dmx {
namespace A=GakuMotion::ArtNet;
namespace E=GakuMotion::live_equipment;
A::Receiver receiver;
GakuMotionLiveEquipmentServiceV1 api{};
std::vector<A::Fixture> patch;
std::vector<A::Universe> frames;
std::vector<int> ids;
std::map<int,E::Override> overrides;
uint64_t generation{};
uint16_t control{};
int scene{};
bool live=false, running=false;
std::string pending, note="已关闭";
bool requestedLive=false;
std::unordered_set<int> returning;


void stop(std::string reason) {
    receiver.Stop();
    if(live && api.setFixture) {
        E::Override zero{}; zero.structSize=sizeof(zero);
        for(const auto& [id,value]:overrides)
            api.setFixture(api.context,generation,id,&zero);
    }
    if(!live)for(auto& entry:overrides)returning.insert(entry.first);
    running=false;live=false;overrides.clear();frames.clear();ids.clear();patch.clear();
    note=std::move(reason);
}
bool state(GakuMotionLiveEquipmentStateV1& out) {
    out.structSize=sizeof(out);
    return api.getState && api.getState(api.context,&out)==GAKU_OK && out.fixtureCount && out.fixtureCount<=4096;
}
bool prepare() {
    live=requestedLive;
    if(live) {
        api={};
        GakuMotionLiveEquipmentStateV1 st{};
        if(!g_host || !g_host->queryService ||
           g_host->queryService(g_host->hostContext,GAKU_SERVICE_MOTION_LIVE_EQUIPMENT,1,sizeof(api),&api)!=GAKU_OK ||
           api.abiVersion!=1 || api.structSize<sizeof(api) || !api.readFixture || !api.setFixture || !state(st)) {
            note="未找到 Live 设备，请检查 Motion 接口和演出状态";api={};return false;
        }
        if(st.artNetListening){note="Motion 正在接收 Art-Net，请先关闭其接收器";return false;}
        generation=st.generation;
        for(uint32_t i=0;i<st.fixtureCount;++i) {
            GakuMotionLiveFixtureV1 f{};f.structSize=sizeof(f);
            if(api.readFixture(api.context,generation,i,&f)!=GAKU_OK || f.kind>3 || f.id>65535) {
                note="设备列表变化，请重试";return false;
            }
            f.name[255]=0;
            ids.push_back(int(f.id));
            patch.push_back({uint16_t(f.id),A::Kind(f.kind),f.name});
        }
    } else {
        scene=g_stagePanel.scene;
        if(!scene || std::string_view(g_stagePanel.status)!="ready"){note="请先挂载并接管原生灯";return false;}
        auto fixtures=g_stagePanel.fixtures;
        std::sort(fixtures.begin(),fixtures.end(),[](auto& a,auto& b){return a.path<b.path;});
        std::string last;
        for(auto& f:fixtures) {
            auto* l=FindLightLocked(f.id);
            if(!l || !StageTrackWritableLocked(f.id))continue;
            if(f.path.empty() || last==f.path){note="灯具路径缺失或重复";return false;}
            last=f.path;
            patch.push_back({uint16_t(ids.size()),l->type==0?A::Kind::MovingHead:A::Kind::Wash,f.path});
            ids.push_back(f.id);
        }
    }
    if(!A::BuildPatch(patch,0,control)){note="没有已接管的灯具或配接无效";return false;}
    frames.resize(control+1);
    return true;
}
void update() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if(!pending.empty()) {
        auto op=std::exchange(pending,std::string{});
        stop("已关闭");
        if(op=="stop")return;
        if(!prepare()){stop(note);return;}
        if(op=="export") {
            bool ok=false;
            try {
                if(!g_assetsDir.empty())ok=A::ExportQlc(std::filesystem::path(g_assetsDir).parent_path()/"GakuLTM-QLC","127.0.0.1",patch,0,control);
            } catch(...) {}
            stop(ok?"已导出到 plugins/GakuLTM-QLC，共 "+std::to_string(ids.size())+" 盏":"导出失败，请检查目录权限");
            return;
        }
        if(!live && !g_follow){stop("请先开启时间轴跟随");return;}
        if(!receiver.Start("127.0.0.1",0,control)){stop("UDP 6454 绑定失败，请检查端口");return;}
        running=true;
    }
    std::erase_if(returning,[](int id){return !StageTrackWritableLocked(id);});
    if(!running)return;
    if(live) {
        GakuMotionLiveEquipmentStateV1 st{};
        if(!state(st)||st.generation!=generation||st.fixtureCount!=ids.size()||st.artNetListening){
            stop("Live 设备会话已变更");return;
        }
    } else if(!g_follow || scene!=g_stagePanel.scene || ids.size()!=g_stageBeams.size() ||
        std::any_of(ids.begin(),ids.end(),[](int id){return !StageTrackWritableLocked(id);})) {
        stop("灯具或跟随状态已变化，请重新配接");return;
    }
    receiver.Snapshot(frames);
    auto& master=frames[control];
    for(size_t i=0;i<ids.size();++i){
        auto& f=patch[i];auto& u=frames[f.universe];
        const size_t start=f.address-1;
        E::Override value{};
        if(u.length>start && u.length<=512)
            value=E::Decode(f.kind,std::span(u.slots).subspan(start,u.length-start),
                master.length>=2?E::Unit(master.slots[0]):1.f,master.length>=2 && master.slots[1]>=128);
        value.structSize=sizeof(value);
        int id=ids[i];
        auto old=overrides.find(id);
        if(!value.fields && old==overrides.end())continue;
        if(old!=overrides.end() && !std::memcmp(&old->second,&value,sizeof(value)))continue;
        if(live && api.setFixture(api.context,generation,id,&value)!=GAKU_OK){stop("设备拒绝写入，已停止");return;}
        if(value.fields)overrides[id]=value;
        else {if(!live)returning.insert(id);overrides.erase(id);}
    }
    note="本机 UDP 6454 · 控制 U"+std::to_string(control)+" · DMX 接管 "+std::to_string(overrides.size())+"/"+std::to_string(ids.size());
}
bool apply(int id,Pose& p) {
    if(returning.erase(id) && g_snapshots.count(id)){
        const auto& base=g_snapshots.at(id);
        if(!p.hasRotation){p.rotation=base.rotation;p.hasRotation=true;}
        if(!p.hasColor){p.color=base.color;p.intensity=base.intensity;p.hasColor=true;}
    }
    if(!running || live)return false;
    auto it=overrides.find(id);
    if(it==overrides.end())return false;
    auto& v=it->second;
    p.enabled=true;p.hasColor=true;p.intensity=v.intensity;
    p.color={v.color[0],v.color[1],v.color[2],1};
    if(v.fields&GAKU_LIVE_FIXTURE_SPOT_ANGLE)p.angle=v.spotAngleDegrees;
    if((v.fields&GAKU_LIVE_FIXTURE_PAN_TILT) && g_snapshots.count(id)) {
        p.hasRotation=true;
        p.rotation=Multiply(g_snapshots.at(id).rotation,EulerToQuat({-v.tiltDegrees,v.panDegrees,0}));
    }
    return true;
}
}
