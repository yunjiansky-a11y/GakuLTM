#include <cassert>
#include <iostream>
#include <cstring>
#include "GkLiveEquipment.hpp"
void BeginTest(const char* name){std::cout<<name<<"\n";}
void Check(bool condition,const char* why){if(!condition){std::cerr<<why;std::abort();}}
#include "test_artnet_protocol.hpp"
int main(int argc,char** argv){
    TestArtNetProtocol();
    using namespace GakuMotion::ArtNet;
    using namespace GakuMotion::live_equipment;
    std::vector<Fixture> patch;
    for(uint16_t i=0;i<36;i++)patch.push_back({i,Kind::MovingHead,"灯 & <test>"});
    patch.push_back({36,Kind::Laser,"laser"});
    uint16_t control=0;
    assert(BuildPatch(patch,0,control)&&control==2&&patch[34].address==1&&patch[34].universe==1);
    assert(argc==2&&ExportQlc(argv[1],"127.0.0.1",patch,0,control));
    std::array<uint8_t,15> frame{127,255,255,0,0,128,0,128,0};
    assert(!Decode(Kind::MovingHead,frame,1,false).fields);
    assert(Decode(Kind::MovingHead,frame,1,true).fields);
    frame[0]=128;
    auto x=Decode(Kind::MovingHead,frame,.5,false);
    assert(x.fields&&x.panDegrees==0&&x.tiltDegrees==0&&x.intensity==1.5f);
    assert(!Decode(Kind::MovingHead,std::span(frame).first(14),1,false).fields);
    for(auto kind:{Kind::Wash,Kind::MovingHead,Kind::PlainLight,Kind::Laser})
        assert(Validate(Decode(kind,frame,1,false),kind));
    std::cout<<"PASS DMX and QLC+\n";
}
