#include "../Junction.h"
using namespace BogotaCity;
// Backlogged approaches and a pedestrian starting on the final walk tick.
// Simulate a 24 s traversal and no downstream obstruction.
static int CheckAdaptive(int fps,int groups) {
    Junction j{groups,21.9};
    double red[3]={},occupiedUntil=0;
    int walks=0;
    const double dt=1.0/fps;
    for(int frame=0;frame<fps*600;++frame){
        double time=frame*dt;
        double oldest=0;
        for(int k=0;k<groups;++k)if(red[k]>oldest)oldest=red[k];
        const bool occupied=time<occupiedUntil;
        const Phase prev=j.phase;
        const int oldAxis=j.active;
        j.Step(dt,true,occupied,true,false,oldest);
        if(j.CanStartWalk()){
            if(prev!=Phase::Walk)++walks;
            occupiedUntil=time+24.0;
        }
        if(j.phase==Phase::Green && prev!=Phase::Green &&
           j.active!=(oldAxis+1)%groups)return 5;
        for(int k=0;k<groups;++k){
            if(j.CanEnter(k,false))return 6;
            if(j.CanEnter(k,true)){
                if(occupied || j.CanStartWalk() || j.active!=k)return 7;
                red[k]=0;
            }else{
                red[k]+=dt;
                if(red[k]>60.0)return 8;
            }
        }
    }
    return walks>=5 ? 0 : 9;
}

static int CheckSensors(){
    SignalDemand flow{};
    Junction j{3,20};
    auto step=[&](double dt,bool walk=false,bool occupied=false){
        j.Step(dt,walk,occupied,false,false,0.,&flow);
    };
    // Axis 0 is empty. The queue on axis 1 has no usable exit.
    flow.axis[1].cars=8;
    flow.axis[1].blocked=true;
    flow.axis[2].cars=4;
    step(1.6);
    if(!j.CanEnter(2,true) || j.greenUntil!=12.)return 20;
    flow.axis[1].blocked=false;
    flow.axis[1].wait=28.;
    flow.axis[2].passed=3;
    step(9.);
    if(!j.CanEnter(2,true) || j.served!=3)return 21;
    flow.axis[2].passed=0;
    step(3.1);
    if(j.phase!=Phase::Amber || j.served!=3)return 22;
    step(3.1);
    step(2.,false,true);
    if(j.phase!=Phase::Clear)return 23;
    step(.1);
    if(!j.CanEnter(1,true) || j.served!=0)return 24;

    // Hold a green briefly for a predicted platoon, then release it.
    j=Junction{2,20};
    flow=SignalDemand{};
    flow.axis[1].eta=3.;
    step(1.6);
    if(!j.CanEnter(1,true))return 25;
    flow.axis[0].bikes=1;
    step(8.);
    if(j.phase!=Phase::Green || j.greenUntil!=10.)return 26;
    flow.axis[1].eta=-1.;
    step(2.);
    if(j.phase!=Phase::Amber)return 27;
    // Even saturated lanes cannot indefinitely postpone a walker.
    j=Junction{2,20};
    flow.axis[0].cars=flow.axis[1].cars=10;
    flow.axis[0].wait=flow.axis[1].wait=30.;
    for(int i=0;i<600 && !j.CanStartWalk();++i)step(.1,true);
    if(!j.CanStartWalk())return 28;
    step(2.,false,true);
    step(70.,false,true);
    return j.phase==Phase::FinishWalk ? 0:29;
}

int main(){
 if(int error=CheckSensors())return error;
 static_assert(CorridorAxis(11,0)==CorridorAxis(11,1));
 static_assert(CorridorAxis(22,1)==0 && CorridorAxis(22,2)==1);
 static_assert(CorridorAxis(0,1)==0 && CorridorAxis(0,2)==1);
 static_assert(CorridorAxis(24,1)==0 && CorridorAxis(1,1)==1);
 static_assert(CorridorAxis(16,1)==CorridorAxis(16,2) && CorridorAxis(16,0)!=CorridorAxis(16,1));
 for (int fps=15; fps<=60; fps*=2) {
    Junction j{3,20};
    int seen=0,walk=0;
    for(int i=0;i<fps*600;i++){
        const bool occupied=i<fps*10 || i%(fps*37)<fps*3;
        Phase prev=j.phase;
        j.Step(1.0/fps,true,occupied,true);
        if (prev==Phase::Clear && occupied && j.phase!=Phase::Clear) return 1;
        int allowed=0;
        for(int g=0;g<3;g++){
            if(j.CanEnter(g,false)) return 2;
            if(j.CanEnter(g,true)){ seen|=1<<g; ++allowed; }
        }
        if (allowed>1 || (allowed && j.CanStartWalk())) return 3;
        if(j.CanStartWalk()) ++walk;
    }
    if(seen!=7 || !walk) return 4;
    for(int groups=1;groups<=3;++groups){
        if(int error=CheckAdaptive(fps,groups))return error;
    }
 }
 // Old callers retain the 38 s bus green.
 Junction legacy{2,20,0,Phase::Green};
 legacy.Step(37.,false,false,true);
 if(legacy.phase!=Phase::Green)return 10;
 legacy.Step(1.,false,false,true);
 if(legacy.phase!=Phase::Amber)return 11;
 // An unusually slow walker is protected even beyond the vehicle target.
 Junction slow{2,21.9,0,Phase::FinishWalk};
 slow.Step(75.,false,true,true,false,75.);
 if(slow.phase!=Phase::FinishWalk)return 12;
 // A permanent vehicle queue cannot suppress pedestrians indefinitely.
 Junction pressure{1,7.9};
 pressure.Step(2.,true,false,false,false,40.);
 if(!pressure.deferredWalk || pressure.phase!=Phase::Green)return 13;
 pressure.Step(12.,true,false,false,false,40.);
 pressure.Step(3.,true,false,false,false,40.);
 pressure.Step(2.,true,false,false,false,40.);
 if(pressure.deferredWalk!=2 || pressure.phase!=Phase::Green)return 14;
 pressure.Step(12.,true,false,false,false,40.);
 pressure.Step(3.,true,false,false,false,40.);
 pressure.Step(2.,true,false,false,false,40.);
 if(!pressure.CanStartWalk() || pressure.deferredWalk)return 15;
 Junction normal{1,7.9};
 normal.Step(2.,true,false,false,false,30.);
 normal.Step(12.,true,false,false,false,30.);
 normal.Step(3.,true,false,false,false,30.);
 normal.Step(2.,true,false,false,false,30.);
 if(!normal.CanStartWalk())return 16;
}
