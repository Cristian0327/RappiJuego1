#pragma once
namespace BogotaCity {
// Network.csv controllers for 22/23, 26/27, 37/38 and 32/33.
constexpr int CorridorAxis(int controller, int axis) {
    switch (controller) {
    case 16: // 70/71 at 48. Keep separate turn phases at 35.
        return axis==2 ? 1 : axis;
    case 11: case 0: case 22: case 24:
        return axis > 0 ? axis - 1 : 0;
    default:
        return axis;
    }
}
enum class Phase { Clear, Green, Amber, Walk, FinishWalk };
struct ApproachDemand {
    int cars=0, bikes=0, buses=0, passed=0; // passed is a delta for this step
    double wait=0., eta=-1.;
    bool blocked=false;
    int Count() const { return cars+bikes+buses; }
    bool Incoming() const { return eta>=0. && eta<=8.; }
    bool Ready() const { return !blocked && (Count()>0 || Incoming()); }
};
struct SignalDemand { ApproachDemand axis[8]{}; };
struct Junction {
    int groups;
    double crossingMeters;
    int active = -1;
    Phase phase = Phase::Clear;
    double elapsed = 0;
    bool requested = false;
    bool servedWalk = false;
    int deferredWalk = 0;
    int served=0;
    double greenUntil=0., pedWait=0.;
    bool CanEnter(int group, bool exitFree) const {
        return phase == Phase::Green && active == group && exitFree;
    }
    bool CanStartWalk() const { return phase == Phase::Walk; }
    void Change(Phase next) {
        phase = next; elapsed = 0;
        if(next==Phase::Green){served=0;greenUntil=0.;}
    }
    // Scan in rotational order so equal scores cannot always favour axis 0.
    int SelectAxis(const SignalDemand& traffic, int skip) const {
        int winner=-1;
        double best=-1.;
        for(int offset=1;offset<=groups;++offset){
            const int k=(active+offset)%groups;
            const auto& a=traffic.axis[k];
            if(k==skip || !a.Ready())continue;
            const double score=a.wait>=25. ? 100.+a.wait :
                a.wait+(a.Count()>8?8:a.Count())+(a.buses?6.:0.)+(a.Incoming()?4.:0.);
            if(score>best){best=score;winner=k;}
        }
        return winner;
    }
    void MeterGreen(const SignalDemand& traffic, bool starting=false){
        const auto& lane=traffic.axis[active];
        const int other=SelectAxis(traffic,active);
        const double age=other<0?0.:traffic.axis[other].wait;
        if(!starting)served+=lane.passed;
        // Commit once. A new bus or an ageing queue cannot shorten a
        // green already promised to drivers who have begun accelerating.
        if(greenUntil==0.){
            const bool busy=lane.Count()>=4 || lane.buses>0;
            greenUntil=!lane.Ready()?3.:busy && age<25. && pedWait<30.?12.:8.;
        }
        if(elapsed<greenUntil || (other<0 && !requested))return;
        const bool wave=lane.Incoming() && lane.eta<=4.;
        const bool discharge=lane.Count()>0 && (served<6 || lane.Count()>=3 || lane.buses);
        if(!lane.blocked && (wave || discharge) && elapsed<30. &&
           age<25. && pedWait<22. && !deferredWalk){
            greenUntil=elapsed<28.?elapsed+2.:30.;
            return;
        }
        Change(Phase::Amber);
    }
    // A non-negative queue age enables the adaptive cycle. Keep the original
    // timings for callers without approach sensors.
    void Step(double dt, bool demand, bool occupied, bool busWaiting, bool busOnOtherAxis=false,
              double oldestWait=-1.0, const SignalDemand* traffic=nullptr) {
        if (!(dt > 0) || groups <= 0 || !(crossingMeters > 0)) return;
        if(groups>8)traffic=nullptr;
        const bool adaptive = oldestWait >= 0.0 || traffic;
        requested |= demand && !CanStartWalk();
        if(traffic && requested)pedWait+=dt;
        elapsed += dt;
        switch (phase) {
        case Phase::Clear:
            if (elapsed < 1.5 || occupied) return;
            if(traffic){
                int next=SelectAxis(*traffic,active);
                if(next<0)next=SelectAxis(*traffic,-1);
                // Reserve time for the entire crossing. Delay admission only,
                // never interrupt a pedestrian who has already stepped off.
                if(requested && !servedWalk && (next<0 || pedWait>=36. ||
                   (traffic->axis[next].wait<20. && (pedWait>=12. || active<0)))){
                    requested=false;servedWalk=true;pedWait=0.;deferredWalk=0;
                    Change(Phase::Walk);
                    break;
                }
                deferredWalk=requested && pedWait>=22.?1:0;
                active=next<0?(active+1)%groups:next;
                servedWalk=false;
                Change(Phase::Green);
                MeterGreen(*traffic,true);
                break;
            }
            if (requested && !servedWalk && (active+1)%groups==0) {
                // A pedestrian phase may take 24 s to clear. A queue already
                // near its deadline gets one short round and at most
                // one more if the exit was blocked on the last green.
                if (adaptive && oldestWait >= 25.0 && deferredWalk < (oldestWait >= 40.0 ? 2 : 1)) {
                    ++deferredWalk;
                } else {
                    deferredWalk = 0;
                    requested = false;
                    servedWalk = true;
                    Change(Phase::Walk);
                    break;
                }
            }
            active = (active + 1) % groups;
            servedWalk = false;
            Change(Phase::Green);
            break;
        case Phase::Green: {
            if(traffic && active>=0 && active<groups){
                MeterGreen(*traffic);
                break;
            }
            double duration = busWaiting ? 38.0 : busOnOtherAxis ? 9.0 : 15.0;
            if (adaptive) {
                if (groups == 1 && !requested) break;
                // The busiest junction has three axes. Two intervening greens,
                // three amber / clearance intervals and a 24 s crossing fit
                // into a minute when downstream lanes are free.
                if (groups == 1) duration = busWaiting ? 16.0 : 12.0;
                else if (deferredWalk || oldestWait >= 20.0) duration = 5.0;
                else if (busOnOtherAxis) duration = 6.0;
                else if (groups == 2) duration = busWaiting ? 12.0 : 9.0;
                else duration = busWaiting ? 7.0 : 6.0;
            }
            if (elapsed >= duration) Change(Phase::Amber);
            break;
        }
        case Phase::Amber:
            if (elapsed >= 3.0) Change(Phase::Clear);
            break;
        case Phase::Walk:
            // Shorten admission only. Every walker already on the road
            // keeps the entire junction closed until the far curb.
            if (elapsed >= (adaptive ? 1.5 : 6.0)) Change(Phase::FinishWalk);
            break;
        case Phase::FinishWalk:
            if (elapsed >= 1.0 && !occupied) Change(Phase::Clear);
            break;
        }
    }
};
}
