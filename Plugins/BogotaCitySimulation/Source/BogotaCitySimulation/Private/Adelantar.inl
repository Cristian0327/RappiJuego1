// Paired lanes verified in Network.csv. Use only uninterrupted straight
// sections, never the dedicated trunk, a zebra or a signal queue.
bool PassingRoom(int I,int Target)const{
    Driver Probe=Cars[I];
    const auto& R=Roads[Probe.Route];
    Probe.PassFrom=Probe.D;
    const auto& Origin=Hulls[I];
    const auto& Obstacle=Hulls[Target];
    // Require the entire approach, adjacent lane and return to be clear.
    for(int K=0;K<Hulls.Num();++K)if(K!=Target && K!=I){
        const auto& Other=Hulls[K];
        const FVector Offset=Other.P-Origin.P;
        const double Forward=Offset|Origin.F;
        if(FMath::Abs(Offset.Z)>220.)continue;
        if(Forward>=-500. && Forward<4500. && FMath::Abs(Offset|Origin.Right())<680.)return false;
        if((Other.F|Origin.F)<-.7 && Forward>=0 && Forward<11500. && FMath::Abs(Offset|Origin.Right())<900.)return false;
    }
    for(double S=0.;S<=3000.;S+=50.){
        auto Body=Probe.BodyAt(R,Probe.D+S);
        Body.W+=18.;
        if(Body.Touches(Obstacle))return false;
        if(Rider.IsValid() && FVector::Dist2D(Rider->GetActorLocation(),Body.P)<500.)return false;
    }
    return true;
}

void PlanPassing(){
    for(int I=0;I<Cars.Num();++I){
        auto& A=Cars[I];
        if(A.Passing>=0){
            if(A.D-A.PassFrom>=3000.){
                UE_LOG(LogTemp,Display,TEXT("Paso27 fin id=%d d=%.0f"),I,A.D);
                A.Passing=-1;A.PassFrom=-1.;
            }else{
                // The yielding vehicle stays put until the rear has merged.
                Cars[A.Passing].GiveWayUntil=Time+.4;
            }
            continue;
        }
        if(A.V<450. || A.Retreat>0. || A.GiveWayUntil>Time)continue;
        if(!((A.Route==7 && A.D>=2800. && A.D<=3200.) ||
             (A.Route==11 && A.D>=3000. && A.D<=4300.) ||
             (A.Route==13 && A.D>=26700. && A.D<=30000.)))continue;
        const auto& R=Roads[A.Route];
        for(int J=0;J<Cars.Num();++J){
            auto& B=Cars[J];
            if(B.Route!=A.Route || B.Still<2. || B.V>1. || B.Retreat>0. || B.Passing>=0)continue;
            const double Gap=B.D-A.D;
            if(Gap<1450. || Gap>1550.)continue;
            // Only pass a solitary stalled vehicle, never a waiting line.
            bool Clear=true;
            for(const auto& Gate:R.Gates){
                const double D=R.GapTo(Gate.Distance,A.D);
                if(D>=-900. && D<3900.)Clear=false;
            }
            if(!Clear || !PassingRoom(I,J))continue;
            A.PassFrom=A.D;A.Passing=J;
            B.GiveWayUntil=Time+.4;
            UE_LOG(LogTemp,Display,TEXT("Paso27 inicio id=%d obstaculo=%d d=%.0f"),I,J,A.D);
            break;
        }
    }
}
