"""Compile the same Unity quaternion helpers and fixture solver on the host."""
import subprocess, tempfile
from pathlib import Path
root=Path(__file__).resolve().parents[1]
src=(root/'src/GakuLTM.cpp').read_text()
def block(a,b):
    start=src.index(a)
    return src[start:src.index(b,start)]
code="""#include <cmath>
#include <cassert>
#include <iostream>
constexpr double kPi=3.141592653589793;
""" +block('struct Vec3 {','Quat Slerp(')+block('Vec3 RotateVector(','bool InitializeApi()')+"""
#define LTM_MATH_TEST
#include "Pivot.inl"
int main(){
 int count=0;
 for(float mount:{0.f,90.f,180.f})for(float offset:{0.f,12.f,-25.f}){
   Pivot::Rig rig{};
   rig.restPan=EulerToQuat({0,32,0});
   rig.restTilt=rig.tiltInPan=EulerToQuat({offset,0,0});
   rig.beamInTilt=EulerToQuat({5,0,0});
   auto base=EulerToQuat({mount,44,15});
   for(int yaw=-180;yaw<=180;yaw+=5)for(int pitch=-90;pitch<=90;pitch+=5){
     auto target=Multiply(Multiply(base,rig.restPan),EulerToQuat({float(pitch),float(yaw),0}));
     auto result=Pivot::solve(rig,base,target);
     auto output=Multiply(Multiply(base,result.pan),Multiply(result.tilt,rig.beamInTilt));
     auto a=RotateVector(target,{0,0,1}),b=RotateVector(output,{0,0,1});
     assert(std::hypot(a.x-b.x,a.y-b.y,a.z-b.z)<0.0001);
     ++count;
   }
 }
 std::cout<<count<<" pivot cases passed"<<std::endl;
}
"""
with tempfile.TemporaryDirectory() as d:
    exe=Path(d)/'check'
    subprocess.run(['g++','-std=c++20','-I'+str(root/'src'),'-x','c++','-','-o',exe],input=code,text=True,check=True)
    subprocess.run([exe],check=True)
