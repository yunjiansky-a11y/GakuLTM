// Unity +Z forward. Express target in the fixture's original pan frame.
// Keep the rig's authored rest offsets and support arbitrary truss rotations.
namespace Pivot {
Quat inv(Quat q){return {-q.x,-q.y,-q.z,q.w};}
struct Rig {
    int pan{},tilt{},panDepth{},tiltDepth{};
    Quat restPan{},restTilt{},tiltInPan{},beamInTilt{};
    float yaw{};
};
struct Aim { Quat pan,tilt; };
Aim solve(Rig& r,Quat base,Quat target){
    auto d=RotateVector(Multiply(inv(Multiply(base,r.restPan)),target),{0,0,1});
    auto zero=RotateVector(Multiply(r.tiltInPan,r.beamInTilt),{0,0,1});
    if(d.x*d.x+d.z*d.z>1e-6f){
        float origin=(zero.x*zero.x+zero.z*zero.z>1e-6f)?atan2f(zero.x,zero.z):0.f;
        r.yaw=(atan2f(d.x,d.z)-origin)*kRad2Deg;
    }
    const auto pan=EulerToQuat({0,r.yaw,0});
    const auto local=RotateVector(inv(Multiply(pan,r.tiltInPan)),d);
    const auto f=RotateVector(r.beamInTilt,{0,0,1});
    const float pitch=(atan2f(f.y,f.z)-atan2f(local.y,local.z))*kRad2Deg;
    return {Multiply(r.restPan,pan),Multiply(r.restTilt,EulerToQuat({pitch,0,0}))};
}
#ifndef LTM_MATH_TEST
void* localGet(){static auto m=Method(g_api.transformClass,"get_localRotation",0);return m;}
void* localSet(){static auto m=Method(g_api.transformClass,"set_localRotation",1);return m;}
bool bind(Rig& out,void* beam){
    if(!g_api.objectClassOf || !g_api.findField || !g_api.fieldGetValue ||
       !g_api.methods.typeGetType || !g_api.stringNew || !localGet() || !localSet())return false;
    auto klass=FindClassAnywhere("Campus.Live.Equipment.Environment","LiveLightBasic");
    if(!klass)return false;
    auto h=g_api.findField(klass,"horizontal"),v=g_api.findField(klass,"vertical");
    if(!h || !v)return false;
    auto name=g_api.stringNew("Campus.Live.Equipment.Environment.LiveLightBasic, campus-submodule.Runtime");
    if(!name)return false;
    bool fail=false;void* args[]{name,&fail};
    auto type=InvokeEx(nullptr,g_api.methods.typeGetType,args);
    if(!type.ok || !type.value)return false;
    void* chain[12]{};
    for(int i=0;i<12 && beam;++i,beam=GetParentTransform(beam)){
        chain[i]=beam;
        void* device=GetComponentDirect(GetGameObject(beam),type.value);
        if(!device || g_api.objectClassOf(device)!=klass)continue;
        void *pan=nullptr,*tilt=nullptr;
        g_api.fieldGetValue(device,h,&pan);g_api.fieldGetValue(device,v,&tilt);
        // Never dereference unknown field data. Both transforms must belong
        // to this very beam's parent chain, below the device root.
        int a=-1,b=-1;
        for(int j=0;j<=i;++j){if(chain[j]==pan)a=j;if(chain[j]==tilt)b=j;}
        if(b<0 || a<=b)return false;
        Rig r{};r.pan=GetInstanceId(pan);r.tilt=GetInstanceId(tilt);
        r.panDepth=a;r.tiltDepth=b;
        Quat p{},t{},q{};
        auto get=g_api.methods.transformGetRotation;
        if(!r.pan || !r.tilt || !GetParentTransform(pan) ||
           !ReadQuat(localGet(),pan,r.restPan)||!ReadQuat(localGet(),tilt,r.restTilt)||
           !ReadQuat(get,pan,p)||!ReadQuat(get,tilt,t)||!ReadQuat(get,chain[0],q))return false;
        r.tiltInPan=Multiply(inv(p),t);r.beamInTilt=Multiply(inv(t),q);
        out=r;return true;
    }
    return false;
}
bool write(void* axis,Quat q){
    Quat actual{};
    if(!std::isfinite(q.x+q.y+q.z+q.w)||!ReadQuat(localGet(),axis,actual))return false;
    if(SameQuat(actual,q))return true;
    void* args[]{&q};return InvokeOk(axis,localSet(),args);
}
bool drive(Rig& r,void* beam,Quat target,bool release){
    void *tilt=nullptr,*pan=beam;
    for(int j=0;j<r.panDepth && pan;++j){
        if(j==r.tiltDepth)tilt=pan;
        pan=GetParentTransform(pan);
    }
    if(!pan || !tilt || GetInstanceId(pan)!=r.pan || GetInstanceId(tilt)!=r.tilt)return false;
    Aim angles{r.restPan,r.restTilt};
    if(!release){
        Quat base{};auto parent=GetParentTransform(pan);
        if(!parent || !ReadQuat(g_api.methods.transformGetRotation,parent,base))return false;
        angles=solve(r,base,target);
    }
    bool ok=write(pan,angles.pan);
    return write(tilt,angles.tilt) && ok;
}
#endif
}
