#include "InputKeyEventArgs.h"
#include "CoreMinimal.h"
#include "Components/PoseableMeshComponent.h"
#include "Components/BoxComponent.h"
#include "InputCoreTypes.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Camera/CameraActor.h"
#include "Camera/PlayerCameraManager.h"
#include "Camera/CameraComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Engine/DirectionalLight.h"
#include "Components/DirectionalLightComponent.h"
#include "Engine/SkyLight.h"
#include "Engine/ExponentialHeightFog.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/SkyLightComponent.h"
#include "GameFramework/PlayerController.h"
#include "UnrealClient.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/WorldSettings.h"
#include "Modules/ModuleManager.h"
#include "Engine/World.h"
#include "Engine/StaticMesh.h"
#include "EngineUtils.h"
#include "Engine/SkeletalMesh.h"
#include "Animation/AnimSequence.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Junction.h"

namespace BogotaCity {
struct Lamp {
 TWeakObjectPtr<AActor> Owner;
 int Site;
 int State=-1;
 void Display(const Junction& J) {
    if(!Owner.IsValid())return;
    const bool Clearing=J.phase==Phase::FinishWalk;
    const bool ShowWalk=J.CanStartWalk() || (Clearing && FMath::Fmod(J.elapsed,1.)<.75);
    int S=int(J.phase)*2+int(ShowWalk);
    if(S==State)return;
    State=S;
    TInlineComponentArray<UStaticMeshComponent*> Components(Owner.Get());
    for(auto* M:Components){
        const FName N=M->GetFName();
        if(N==TEXT("CiudadVerde"))M->SetVisibility(J.phase==Phase::Green);
        if(N==TEXT("CiudadAmarillo"))M->SetVisibility(J.phase==Phase::Amber);
        if(N==TEXT("CiudadRojo"))M->SetVisibility(J.phase!=Phase::Green && J.phase!=Phase::Amber);
        if(N==TEXT("CiudadPeaton"))M->SetVisibility(ShowWalk);
        if(N==TEXT("CiudadPeatonRojo"))M->SetVisibility(!Clearing && !J.CanStartWalk());
    }
 }
};
struct Control {
 Junction Clock{0,0};
 int PeakQueue=0;
 TArray<int> Members;
};
struct FFootLink {
 int From,FromSign,To,ToSign,Count;
 double XY[16][2];
};
static constexpr FFootLink Links[]={
 #include "FootLinks.inl"
};
struct Traveller {
 TWeakObjectPtr<AActor> Person;
 double Speed=0;
 int Last=-1;
};
struct Crossing {
 bool WaitingRamp=false;
 ApproachDemand Sensor{};
 double Front=0.;
 int Arriving=0;
 int Axis=0;
 Junction Logic{1,10};
 FVector Center,Across;
 double Half=0,Progress=0,NextWalk=0,OldestWait=0;
 double Speed=120,SideTrip=0,Depth=0,Leg=0;
 float Rate=1;
 int Side=1;
 int Sign=1;
 TWeakObjectPtr<AActor> Person;
 bool Walking=false,Occupied=false,Bus=false;
 bool Outbound=false,SecondLeg=false;
 Traveller Incoming;
 const FFootLink* Path=nullptr;
 int Point=0,Stride=1;
 TArray<FVector> Posts;
};
struct Gate {
 int Site;double Distance;bool Station;
 double Before=470.,After=175.;
 bool ExitOnly=false;
};
struct Road {
 TArray<FVector> P;
 TArray<Gate> Gates;
 TArray<double> Heading,SpeedLimit;
 void PrepareTurns(){
    const int N=P.Num();
    if(N<5)return;
    TArray<double> Raw;
    for(int I=0;I<N;++I)Raw.Add((P[(I+2)%N]-P[(I+N-2)%N]).Rotation().Yaw);
    for(int I=0;I<N;++I){
        const double Left=FMath::FindDeltaAngleDegrees(Raw[I],Raw[(I+N-1)%N]);
        const double Right=FMath::FindDeltaAngleDegrees(Raw[I],Raw[(I+1)%N]);
        Heading.Add(Raw[I]+.25*(Left+Right));
    }
    // Samples are one metre apart. Anticipate the next bend and brake at 2.5 m/s^2.
    for(int I=0;I<N;++I){
        const double Angle=FMath::Abs(FMath::FindDeltaAngleDegrees(Heading[I],Heading[(I+1)%N]));
        SpeedLimit.Add(FMath::Clamp(9000./FMath::Max(.01,Angle),150.,1200.));
    }
    const double First=SpeedLimit[0];
    for(int I=0;I<N;++I)SpeedLimit[I]=FMath::Min(SpeedLimit[I],I+1<N?SpeedLimit[I+1]:First);
    for(int I=2*N-1;I>=0;--I)
        SpeedLimit[I%N]=FMath::Min(SpeedLimit[I%N],FMath::Sqrt(FMath::Square(SpeedLimit[(I+1)%N])+50000.));
 }
 FVector Forward(double D)const{
    if(Heading.IsEmpty())return (At(D+90)-At(D-90)).GetSafeNormal2D();
    const double U=FMath::Fmod(D+Length(),Length())/100.;
    const int I=FMath::FloorToInt(U)%Heading.Num();
    const double Delta=FMath::FindDeltaAngleDegrees(Heading[I],Heading[(I+1)%Heading.Num()]);
    return FRotator(0,Heading[I]+Delta*(U-FMath::FloorToDouble(U)),0).Vector();
 }
 double Length()const{return P.Num()*100.;}
 double GapTo(double GateD,double CarD)const{
    double Gap=GateD-CarD;
    if(Gap>Length()*.5)Gap-=Length();
    if(Gap<-Length()*.5)Gap+=Length();
    return Gap;
 }
 FVector At(double D)const{
    const double N=FMath::Fmod(D+Length(),Length())/100.;
    int I=FMath::FloorToInt(N)%P.Num();
    return FMath::Lerp(P[I],P[(I+1)%P.Num()],N-FMath::FloorToDouble(N));
 }
};
struct BusPose {
    TWeakObjectPtr<UPoseableMeshComponent> Body;
    FName Names[9]={TEXT("articulation"),TEXT("bus_door_a"),TEXT("bus_door_b"),
        TEXT("wheel_0_L"),TEXT("wheel_0_R"),TEXT("wheel_1_L"),TEXT("wheel_1_R"),TEXT("wheel_2_L"),TEXT("wheel_2_R")};
    FTransform Rest[9];
    double Bend=0,Roll=0,Open=0;
    TWeakObjectPtr<AActor> Rider,Boarder;
    FVector WaitingPoint,Door,Exit;
    bool Unloaded=false,Loaded=false;
    bool Boarding=false;
    int QueueId=0;
    TWeakObjectPtr<AActor> Platform;
    TWeakObjectPtr<UStaticMeshComponent> Step;
    void PlatformDoors(AActor* Bus){
        if(!Platform.IsValid())return;
        auto* Station=Platform.Get();
        bool Reverse=Station->GetActorForwardVector().Dot(Bus->GetActorForwardVector())<0;
        TInlineComponentArray<UStaticMeshComponent*> Parts(Station);
        for(auto* Part:Parts){
            const FName Name=Part->GetFName();
            if(Reverse && Name!=TEXT("ReverseLeft") && Name!=TEXT("ReverseRight"))continue;
            if(!Reverse && Name!=TEXT("DoorLeft") && Name!=TEXT("DoorRight"))continue;
            const double Along=(Name==TEXT("DoorLeft") || Name==TEXT("ReverseLeft"))?320.-112.*Open:440.+112.*Open;
            Part->SetRelativeLocation(Reverse?FVector(-Along,-140.,0):FVector(Along,140.,0));

        }
        if(Step.IsValid())Step->SetVisibility(Open>.05);
    }
    bool Bind(UPoseableMeshComponent* Component,USkeletalMesh* Mesh){
        const auto& Skeleton=Mesh->GetRefSkeleton();
        const auto& Ref=Skeleton.GetRefBonePose();
        for(int i=0;i<9;++i){
            int Bone=Skeleton.FindBoneIndex(Names[i]);
            if(!Ref.IsValidIndex(Bone))return false;
            Rest[i]=Ref[Bone];
            while((Bone=Skeleton.GetParentIndex(Bone))!=INDEX_NONE)Rest[i]*=Ref[Bone];
        }
        Body=Component;
        UE_LOG(LogTemp,Display,TEXT("Ciudad20 articulated hinge=%s doorA=%s doorB=%s"),*Rest[0].GetLocation().ToString(),*Rest[1].GetLocation().ToString(),*Rest[2].GetLocation().ToString());
        return true;
    }
    void Animate(const Road& Lane,double D,double Advance,double Remaining,FRotator& Facing){
        if(!Body.IsValid())return;
        const FVector Hitch=Rest[0].GetLocation();
        const double Front=(Rest[3].GetLocation().X+Rest[4].GetLocation().X)*.5;
        const double Drive=(Rest[5].GetLocation().X+Rest[6].GetLocation().X)*.5;
        const double Rear=(Rest[7].GetLocation().X+Rest[8].GetLocation().X)*.5;
        Facing.Yaw=(Lane.At(D+Front)-Lane.At(D+Drive)).Rotation().Yaw;
        const double Trailer=(Lane.At(D+Hitch.X)-Lane.At(D+Rear)).Rotation().Yaw;
        double Target=FMath::Clamp(FMath::FindDeltaAngleDegrees(Facing.Yaw,Trailer),-33.,33.);
        Bend=FMath::Lerp(Bend,Target,1.-FMath::Exp(-Advance/195.));
        Roll=FMath::UnwindRadians(Roll+Advance/48.7);
        const double T=Remaining>0 && Advance<.001 ? FMath::Clamp(FMath::Min(8.-Remaining,Remaining)/1.1,0.,1.) : 0.;
        Open=T*T*(3.-2.*T);
        FQuat Pivot(FVector::UpVector,FMath::DegreesToRadians(Bend));
        for(int i=0;i<9;++i){
            auto Pose=Rest[i];
            FVector P=Pose.GetLocation();
            if(i==1 || i==2){
                const double Sign=Rest[i].GetLocation().X>=Rest[3-i].GetLocation().X?1.:-1.;
                P.X+=Sign*Open*68.;
                P.Y+=FMath::Sign(P.Y)*Open*5.;
            }
            if(i>=3)Pose.SetRotation(FQuat(FVector::RightVector,Roll)*Pose.GetRotation());
            if(i==0 || i>=7 || (i<=2 && P.X<Hitch.X)){
                P=Hitch+Pivot.RotateVector(P-Hitch);
                Pose.SetRotation(Pivot*Pose.GetRotation());
            }
            Pose.SetLocation(P);
            Body->SetBoneTransformByName(Names[i],Pose,EBoneSpaces::ComponentSpace);
        }
    }
};
// Horizontal rectangles in road coordinates, in centimetres.
struct Footprint {
 FVector P,F;
 double L,W;
 FVector Right()const{return FVector(-F.Y,F.X,0.);}
 double Radius(FVector Axis)const{return L*FMath::Abs(F|Axis)+W*FMath::Abs(Right()|Axis);}
 bool Touches(const Footprint& B)const{
    FVector Delta=B.P-P;
    if(Delta.SizeSquared2D()>FMath::Square(L+B.L+W+B.W) || FMath::Abs(Delta.Z)>220.)return false;
    for(FVector Axis:{F,Right(),B.F,B.Right()})
        if(FMath::Abs(Delta|Axis)>Radius(Axis)+B.Radius(Axis)+2.)return false;
    return true;
 }
};
static Footprint BoundsAt(const Road& R,double D,double L,bool Bike){
 return {R.At(D),R.Forward(D),L,Bike?38.:L>500?125.:90.};
}
static void PlatformCollision(AActor* Station,bool Compact){
    const double Half=Compact?1002.:1400., End=Compact?1207.:2400.;
    Station->SetActorEnableCollision(true);
    auto Box=[&](USceneComponent* Parent,FVector P,FVector Ext,double Pitch=0.,bool Floor=false){
        auto* B=NewObject<UBoxComponent>(Station);
        B->SetupAttachment(Parent);
        B->SetBoxExtent(Ext);
        B->SetRelativeLocationAndRotation(P,FRotator(Pitch,0.,0.));
        B->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
        B->SetCollisionResponseToAllChannels(ECR_Ignore);
        B->SetCollisionResponseToChannel(ECC_Pawn,ECR_Block);
        if(Floor || Ext.Z>100.)B->SetCollisionResponseToChannel(ECC_Camera,ECR_Block);
        B->SetCollisionResponseToChannel(ECC_Visibility,ECR_Block);
        if(Floor)B->ComponentTags.Add(TEXT("TransmiFloor"));
        B->RegisterComponent();
    };
    auto* Root=Station->GetRootComponent();
    Box(Root,{0,0,45},{Half,140,45},0.,true);
    for(double Side:{-1.,1.}){
        const double Pitch=-Side*FMath::Atan2(90.,End-Half);
        FVector Normal(-FMath::Sin(Pitch),0,FMath::Cos(Pitch));
        Box(Root,FVector(Side*(Half+End)*.5,0,45)-Normal*10.,
            {FMath::Sqrt(FMath::Square(End-Half)+8100.)*.5,140,10},FMath::RadiansToDegrees(Pitch),true);
        Box(Root,{Side*(260.-Half)*.5,Side*140.,200},{(260.+Half)*.5,7,114});
        Box(Root,{Side*(500.+Half)*.5,Side*140.,200},{(Half-500.)*.5,7,114});
        for(double Edge:{-1.,1.})Box(Root,{Side*(Half+End)*.5,Edge*140.,90},{(End-Half)*.5,5,90});
    }
    TInlineComponentArray<UStaticMeshComponent*> Parts(Station);
    for(auto* M:Parts){
        const auto N=M->GetFName();
        if(N==TEXT("StationShell"))M->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        if(N==TEXT("DoorLeft") || N==TEXT("DoorRight") || N==TEXT("ReverseLeft") || N==TEXT("ReverseRight")){
            M->SetCollisionEnabled(ECollisionEnabled::NoCollision);
            Box(M,{0,0,201},{60,8,114});
        }
    }
}
static void PedestrianPose(AActor* Person,bool Walking,float Rate){
    auto* Body=CastChecked<USkeletalMeshComponent>(Person->GetRootComponent());
    auto* Clip=LoadObject<UAnimSequence>(nullptr,!Walking?TEXT("/Game/Crowd/AN_CrowdIdle.AN_CrowdIdle"):
        Rate<1?TEXT("/Game/Crowd/AN_CrowdCane.AN_CrowdCane"):TEXT("/Game/Crowd/AN_CrowdWalk_Mixamo.AN_CrowdWalk_Mixamo"));
    if(Clip && Clip->GetSkeleton()==Body->GetSkeletalMeshAsset()->GetSkeleton()){
        Body->PlayAnimation(Clip,true);Body->SetPlayRate(Walking?Rate:.8f);
    }else Body->SetPlayRate(Walking?Rate:0.f);
}
struct LookAhead {
    double From=-1,Horizon=0;
    TArray<Footprint> Samples;
    double DistanceTo(const Footprint& Target)const{
        for(int I=0;I<Samples.Num();++I)
            if(Samples[I].Touches(Target))return FMath::Min(70.*(I+1),Horizon);
        return 1.e6;
    }
};
struct Driver {
 TWeakObjectPtr<AActor> Car;
 int Route=0;
 double D=0,V=0,Desired=0,Headway=0,Half=0,Wait=0;
 int LastStation=-1;
 bool Bike=false;
 TSharedPtr<BusPose> Rig;
 double Still=0,FreeRun=0,Headroom=0;
 int BlockedBy=-1;
 int Passing=-1;
 double PassFrom=-1.;
 FVector Position(const Road& R,double D0)const{
    const auto P=R.At(D0);
    if(PassFrom<0.)return P;
    const double S=D0-PassFrom;
    const double Lateral=FMath::SmoothStep(0.,900.,FMath::Min(S,3000.-S));
    const auto T=(R.At(D0+80.)-R.At(D0-80.)).GetSafeNormal2D();
    return P+FVector(T.Y,-T.X,0.)*(260.*Lateral);
 }
 Footprint BodyAt(const Road& R,double D0)const{
    if(PassFrom<0.)return BoundsAt(R,D0,Half,Bike);
    return {Position(R,D0),(Position(R,D0+90)-Position(R,D0-90)).GetSafeNormal2D(),Half,Bike?38.:90.};
 }
 double Retreat=0,RetryAt=0,GiveWayUntil=0,NextVisual=0,VisualTravel=0;
 int YieldTo=-1;
 double PassStart=0,Bank=0;
 double Stopped=0,LastAdvance=0,WaveUntil=0,LaunchSpeed=0;
 bool Approach=false;
 bool Distant=false,Scalar=false;
 int NextBus=-1;
 TArray<Gate> LocalGates{};
 const TArray<Gate>& Events(const Road& R)const{return Scalar?LocalGates:R.Gates;}
 TArray<int> Neighbours{};
};
class FCity final: public IModuleInterface {
 bool Delivery=false;
 TWeakObjectPtr<APawn> Rider;
 FDelegateHandle Hook,WorldHook;
 static void PrepareWorld(UWorld* W,const UWorld::InitializationValues){
    if(W && W->IsGameWorld() && W->GetMapName().EndsWith(TEXT("Bogota_Cruces_Revision19")) && W->GetWorldSettings()){
        W->GetWorldSettings()->DefaultGameMode=AGameModeBase::StaticClass();
        UE_LOG(LogTemp,Display,TEXT("Ciudad19 preview world initialized"));
    }
 }
 TWeakObjectPtr<UWorld> Current;
 TArray<Road> Roads;
 TArray<Crossing> Sites;
 TArray<Traveller> Resting;
 TArray<Control> Controls;
 TArray<Lamp> Lamps;
 TArray<Driver> Cars;
 TArray<LookAhead> PathsAhead;
 TArray<Footprint> Hulls;
 double Time=0,Report=0,Distance=0;
 int Walks=0,Stops=0,Shot=0;
 TWeakObjectPtr<ACameraActor> View;
 TArray<FVector> Stations;
 TArray<TWeakObjectPtr<AActor>> StationActors;
 int PersonIndex=0;
 int SiteIndex=0,Mode=0,BusIndex=0;
 double Side=1;
 int OccupancyFaults=0,Conflicts=0;
 int Boarded=0,Alighted=0;
 struct TripState {
    TWeakObjectPtr<ACharacter> Passenger;
    TWeakObjectPtr<ACameraActor> Camera;
    int Index=-1,Origin=-1;
    bool Collision=true;
    FVector Safe=FVector::ZeroVector;
    FName Anchor,Info;
    int Visits=0;
    bool Armed=false,Offered=false,Requested=false;
    double ExitStart=-1.,Yaw=0.;
    TWeakObjectPtr<USkeletalMeshComponent> WalkingMesh;
    float OldRate=1.f;
 } Trip;
 TWeakObjectPtr<APlayerCameraManager> LockedCamera;
 TWeakObjectPtr<APlayerController> PlatformController;
 TArray<TWeakObjectPtr<AActor>> CameraOccluders;
 void ClearOccluders(){
    if(auto* PC=PlatformController.Get()){
        for(auto Weak:CameraOccluders)if(auto* Actor=Weak.Get())PC->HiddenActors.Remove(Actor);
    }
    CameraOccluders.Reset();
 }
 int InteriorSite=-1;
 float PreviousMin=0,PreviousMax=0,PreviousPitchScale=0;
 // DefaultInput.ini enables legacy axis scaling. Suppress pitch before
 // UpdateRotation, otherwise a mouse delta can reach the camera for a frame.
 PRAGMA_DISABLE_DEPRECATION_WARNINGS
 void ReleasePitch(){
    ClearOccluders();
    if(auto* PC=PlatformController.Get())PC->SetDeprecatedInputPitchScale(PreviousPitchScale);
    PlatformController.Reset();
    if(auto* Camera=LockedCamera.Get()){
        Camera->ViewPitchMin=PreviousMin;
        Camera->ViewPitchMax=PreviousMax;
        UE_LOG(LogTemp,Display,TEXT("Anden27 libre min=%.1f max=%.1f"),PreviousMin,PreviousMax);
    }
    LockedCamera.Reset();
    InteriorSite=-1;
 }
 void PlatformView(APlayerController* PC,int Site){
    auto* Camera=PC->PlayerCameraManager.Get();
    if(Site<0 || !Camera){ReleasePitch();return;}
    if(LockedCamera.Get()!=Camera){
        ReleasePitch();
        PreviousMin=Camera->ViewPitchMin;
        PreviousMax=Camera->ViewPitchMax;
        LockedCamera=Camera;
        PlatformController=PC;
        PreviousPitchScale=PC->GetDeprecatedInputPitchScale();
        PC->SetDeprecatedInputPitchScale(0.f);
        // Keep the player's camera, spring arm, zoom and unrestricted yaw.
        Camera->ViewPitchMin=-.0001f;Camera->ViewPitchMax=.0001f;
        FRotator Aim=PC->GetControlRotation();
        Aim.Pitch=0.;
        PC->SetControlRotation(Aim);
        UE_LOG(LogTemp,Display,TEXT("Anden27 sitio=%d jugador=%d yaw=%.2f"),Site,PC->GetViewTarget()==PC->GetPawn(),Aim.Yaw);
    }
    FRotator Control=PC->GetControlRotation();
    Control.Pitch=0.;
    PC->SetControlRotation(Control);
    // When the normal spring arm contracts against glass, avoid rendering
    // the inside of a backpack or a waiting passenger over the entire frame.
    ClearOccluders();
    const FVector Eye=Camera->GetCameraLocation();
    auto HideNear=[&](AActor* Actor,double Radius){
        if(!Actor || FVector::DistSquared2D(Actor->GetActorLocation(),Eye)>Radius*Radius ||
           FMath::Abs(Actor->GetActorLocation().Z-Eye.Z)>255. || PC->HiddenActors.Contains(Actor))return;
        PC->HiddenActors.Add(Actor);
        CameraOccluders.Add(Actor);
    };
    HideNear(PC->GetPawn(),85.);
    for(const auto& Pair:Queues)HideNear(Pair.Value.Person.Get(),80.);
    InteriorSite=Site;
 }
 PRAGMA_ENABLE_DEPRECATION_WARNINGS
 static void Status(ACharacter* P,FName State){
    for(FName N:{FName(TEXT("TMDelay")),FName(TEXT("TMReady")),FName(TEXT("TMRide")),FName(TEXT("TMPlatform"))})
        if(N!=State)P->Tags.Remove(N);
    if(!State.IsNone())P->Tags.AddUnique(State);
 }
 void Leave(APlayerController* PC,int Stop){
    auto* P=Trip.Passenger.Get();
    if(auto* Mesh=Trip.WalkingMesh.Get()){
        Mesh->SetAnimationMode(EAnimationMode::AnimationBlueprint);
        Mesh->SetPlayRate(Trip.OldRate);
    }
    if(P){
        P->DetachFromActor(FDetachmentTransformRules::KeepWorldTransform);
        if(Stop<0)P->SetActorLocation(Trip.Safe,false,nullptr,ETeleportType::ResetPhysics);
        P->GetCharacterMovement()->StopMovementImmediately();
        for(FName Tag:{Trip.Info,FName(TEXT("TMExitReady")),FName(TEXT("TMExitRequest")),FName(TEXT("TMExiting"))})P->Tags.Remove(Tag);
        P->SetActorEnableCollision(Trip.Collision);
        P->GetCharacterMovement()->SetMovementMode(MOVE_Walking);
        P->Tags.Remove(Trip.Anchor);Status(P,NAME_None);
        if(PC->GetPawn()==P){
            if(Stop>=0){
                PlatformView(PC,Stop);
                PC->SetViewTargetWithBlend(P,.36f,VTBlend_EaseInOut,2.f,true);
            }else PC->SetViewTarget(P);
        }
        UE_LOG(LogTemp,Display,TEXT("Ciudad23 exit t=%.1f origin=%d stop=%d pos=%s"),Time,Trip.Origin,Stop,*Trip.Safe.ToString());
    }
    if(Trip.Camera.IsValid())Trip.Camera->SetLifeSpan(.6f);
    Trip={};
 }
 void PassengerTick(APlayerController* PC){
    auto* P=Cast<ACharacter>(Rider.Get());
    if(Trip.Index>=0){
        if(!P || Trip.Passenger.Get()!=P || !Cars.IsValidIndex(Trip.Index) || !Cars[Trip.Index].Rig){Leave(PC,-1);return;}
        auto& A=Cars[Trip.Index];
        auto* Bus=A.Car.Get();
        if(!Bus || P->GetAttachParentActor()!=Bus){Leave(PC,-1);return;}
        if(A.Still>45. && !P->ActorHasTag(TEXT("TMInputBlocked")) && PC->WasInputKeyJustPressed(EKeys::H)){Leave(PC,-1);return;}
        // Arm only after departure. Identical station IDs on a later
        // circuit are valid destinations, including the original platform.
        if(A.Wait<=0.){Trip.Armed=true;Trip.Offered=false;}
        const bool Open=Trip.Armed && A.Wait>1.25 && A.Rig->Open>.99 && A.V<1.;
        if(Open && !Trip.Offered){
            Trip.Offered=true;
            Trip.Safe=Bus->GetActorTransform().TransformPosition(FVector(380,-315,177.15));
            P->Tags.Remove(Trip.Anchor);
            Trip.Anchor=FName(*(FString(TEXT("BogotaTransitPlatform "))+Trip.Safe.ToString()));
            P->Tags.AddUnique(Trip.Anchor);
            ++Trip.Visits;
            UE_LOG(LogTemp,Display,TEXT("Ciudad32 offer visit=%d station=%d"),Trip.Visits,A.LastStation);
        }
        const bool Click=P->Tags.Remove(TEXT("TMExitRequest"))>0;
        if(Open && !Trip.Requested && !P->ActorHasTag(TEXT("TMInputBlocked")) && !PC->IsPaused() &&
            (Click || PC->WasInputKeyJustPressed(EKeys::E) ||
             PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Bottom)))Trip.Requested=true;
        Status(P,TEXT("TMRide"));
        if(A.Still>45.)P->Tags.AddUnique(TEXT("TMDelay"));
        if(Open && !Trip.Requested)P->Tags.AddUnique(TEXT("TMExitReady"));
        else P->Tags.Remove(TEXT("TMExitReady"));
        const auto& Line=Roads[A.Route];
        int NextStop=-1;
        double Nearest=Line.Length();
        for(const auto& G:Line.Gates)if(G.Station){
            double Ahead=Line.GapTo(G.Distance,A.D);
            if(Ahead<=3. || (G.Site==A.LastStation && Ahead<100.))Ahead+=Line.Length();
            if(Ahead<Nearest){Nearest=Ahead;NextStop=G.Site;}
        }
        const FString NextText=FString::Printf(TEXT("Próxima estación %02d"),NextStop+1);
        const FString Message=Open ? FString::Printf(TEXT("TMInfo Estación %02d  ·  %s  ·  %d s"),
            A.LastStation+1,*NextText,FMath::CeilToInt(A.Wait-1.25)) : FString(TEXT("TMInfo "))+NextText;
        const FName Info(*Message);
        if(Trip.Info!=Info){P->Tags.Remove(Trip.Info);Trip.Info=Info;P->Tags.AddUnique(Info);}
        if(Trip.Requested){
            P->Tags.AddUnique(TEXT("TMExiting"));
            // Finish an NPC already in the doorway before taking the turn.
            const auto& B=*A.Rig;
            if(Trip.ExitStart<0. && Open && (B.Unloaded || !B.Rider.IsValid() || B.Loaded) &&
               (!B.Boarding || B.Loaded || !B.Boarder.IsValid())){
                Trip.ExitStart=Time;
                TInlineComponentArray<USkeletalMeshComponent*> Parts(P);
                auto* Clip=LoadObject<UAnimSequence>(nullptr,TEXT("/Game/VoxelExplorer/AN_Walk_InPlace.AN_Walk_InPlace"));
                for(auto* Mesh:Parts)if(Clip && Mesh->GetSkeletalMeshAsset() &&
                   Mesh->GetSkeletalMeshAsset()->GetSkeleton()==Clip->GetSkeleton() &&
                   Mesh->GetAnimationMode()==EAnimationMode::AnimationBlueprint && Mesh->IsVisible()){
                    Trip.WalkingMesh=Mesh;Trip.OldRate=Mesh->GetPlayRate();
                    Mesh->PlayAnimation(Clip,true);Mesh->SetPlayRate(1.f);break;
                }
                UE_LOG(LogTemp,Display,TEXT("Ciudad32 leaving t=%.2f"),Time);
            }
            if(Trip.ExitStart>=0.){
                const double T=FMath::Clamp((Time-Trip.ExitStart)/2.6,0.,1.);
                const FVector Start(175.,-35.,175.),Door(380.,-85.,175.),End(380.,-315.,177.15);
                const FVector Pos=T<.46?FMath::Lerp(Start,Door,T/.46):FMath::Lerp(Door,End,(T-.46)/.54);
                P->SetActorRelativeLocation(Pos);
                P->SetActorRelativeRotation(FRotator(0.,FMath::Lerp(-14.,-90.,FMath::SmoothStep(.35,.54,T)),0.));
                if(T>=1.){
                    UE_LOG(LogTemp,Display,TEXT("Ciudad32 landed duration=%.2f"),Time-Trip.ExitStart);
                    Leave(PC,A.LastStation);return;
                }
            }
        }
        if(auto* Camera=Trip.Camera.Get()){
            const auto Aim=PC->GetControlRotation();
            const double Orbit=FMath::FindDeltaAngleDegrees(Trip.Yaw,Aim.Yaw);
            const FVector Offset=FVector(-1450,550,660.-FMath::Clamp(FRotator::NormalizeAxis(Aim.Pitch),-40.,40.)*10.)
                .RotateAngleAxis(Orbit,FVector::UpVector);
            const double Blend=Trip.ExitStart<0.?0.:FMath::SmoothStep(0.,1.,Time-Trip.ExitStart);
            const FVector Eye=Bus->GetActorTransform().TransformPosition(FMath::Lerp(Offset,FVector(80,-550,295),Blend));
            const FVector Focus=FMath::Lerp(Bus->GetActorLocation()+FVector(0,0,145),P->GetActorLocation(),Blend);
            Camera->SetActorLocationAndRotation(Eye,(Focus-Eye).Rotation());
            if(PC->GetViewTarget()!=Camera)PC->SetViewTarget(Camera);
        }
        return;
    }
    if(!P){ReleasePitch();return;}
    int Site=-1;
    const auto* Riding=FindFProperty<FBoolProperty>(P->GetClass(),TEXT("Riding"));
    if(!P->GetAttachParentActor() && (!Riding || !Riding->GetPropertyValue_InContainer(P)) && P->GetCharacterMovement()->IsMovingOnGround()){
        for(int I=0;I<StationActors.Num();++I){
            auto* Station=StationActors[I].Get();
            if(!Station || FVector::DistSquared2D(P->GetActorLocation(),Stations[I])>2250000.)continue;
            const FVector Local=Station->GetActorTransform().InverseTransformPosition(P->GetActorLocation());
            if(FMath::Abs(Local.X)<(Station->GetClass()->GetName().Contains(TEXT("Compact"))?1002.:1400.)
               && FMath::Abs(Local.Y)<165. && FMath::Abs(Local.Z-182.)<15.){Site=I;break;}
        }
    }
    PlatformView(PC,Site);
    if(Site<0){Status(P,NAME_None);return;}
    Status(P,TEXT("TMPlatform"));
    for(int I=0;I<Cars.Num();++I){
        auto& A=Cars[I];
        if(!A.Rig || A.LastStation!=Site || A.Wait<1.25 || A.Rig->Open<.99 || !A.Car.IsValid())continue;
        auto* Bus=A.Car.Get();
        const FVector Door=Bus->GetActorTransform().TransformPosition(FVector(380,-315,177.15));
        Status(P,TEXT("TMReady"));
        // Both directions share a platform. Only board while walking out through this bus's doorway.
        const FVector Local=Bus->GetActorTransform().InverseTransformPosition(P->GetActorLocation());
        if(FMath::Abs(Local.X-380.)>105. || Local.Y< -208. || Local.Y> -135. ||
           (P->GetLastMovementInputVector()|Bus->GetActorRightVector())<.1)continue;
        UE_LOG(LogTemp,Display,TEXT("Ciudad28 threshold x=%.1f y=%.1f open=%.2f"),Local.X,Local.Y,A.Rig->Open);
        if(!P->AttachToActor(Bus,FAttachmentTransformRules::KeepWorldTransform))return;
        Trip.Yaw=PC->GetControlRotation().Yaw;Trip.Index=I;Trip.Origin=Site;Trip.Passenger=P;Trip.Safe=Door;
        Trip.Collision=P->GetActorEnableCollision();
        Trip.Anchor=FName(*(FString(TEXT("BogotaTransitPlatform "))+Door.ToString()));
        P->Tags.AddUnique(Trip.Anchor);
        P->GetCharacterMovement()->StopMovementImmediately();
        P->GetCharacterMovement()->DisableMovement();
        P->SetActorEnableCollision(false);
        P->SetActorRelativeLocation(FVector(175.,-35.,175.));
        ReleasePitch();
        Trip.Camera=P->GetWorld()->SpawnActor<ACameraActor>();
        Status(P,TEXT("TMRide"));
        UE_LOG(LogTemp,Display,TEXT("Ciudad23 board t=%.1f station=%d index=%d"),Time,Site,I);
        return;
    }
 }

 struct PlatformWalker {
    TWeakObjectPtr<AActor> Person;
    FVector Base,Along;
    double Until=0,Travel=0,Speed=95;
    int Direction=1,WalksLeft=0;
    bool Moving=false;
    double Arrived=-1.;
 };
 TMap<int,PlatformWalker> Queues;
 int Connections=0,FromStreet=0,ToStreet=0;
 // Match completed sidewalk journeys to alighting riders, preserving both
 // actors. Only abstract the unmodelled access leg outside the player's view.
 void ConnectTrips(){
    if(!Rider.IsValid() || Resting.IsEmpty())return;
    const FVector ViewPoint=Rider->GetActorLocation();
    auto Remote=[&](AActor* P){
        return P && !P->WasRecentlyRendered(1.f) &&
            FVector::DistSquared2D(P->GetActorLocation(),ViewPoint)>15000.*15000.;
    };
    for(auto& Pair:Queues){
        auto& Q=Pair.Value;
        auto* Out=Q.Person.Get();
        if(Q.Arrived<0. || Q.WalksLeft || Time-Q.Arrived<8. || !Remote(Out))continue;
        Traveller* Best=nullptr;
        double Range=14000.*14000.;
        for(auto& T:Resting){
            auto* In=T.Person.Get();
            if((T.Speed<50.)!=(Q.Speed<50.) || !Remote(In) || In->ActorHasTag(TEXT("LeavingTM")))continue;
            const double D=FVector::DistSquared2D(Q.Base,In->GetActorLocation());
            if(D<Range){Best=&T;Range=D;}
        }
        if(!Best)continue;
        auto* In=Best->Person.Get();
        const FTransform Street=In->GetActorTransform();
        In->SetActorLocationAndRotation(Out->GetActorLocation(),Out->GetActorRotation());
        Out->SetActorLocationAndRotation(Street.GetLocation(),Street.Rotator());
        In->Tags.AddUnique(TEXT("TakingTM"));Out->Tags.AddUnique(TEXT("LeavingTM"));
        Swap(Q.Person,Best->Person);
        Q.Arrived=-1.;Q.WalksLeft=1;Q.Direction=Q.Travel>160.?-1:1;Q.Until=Time+1.;
        ++Connections;
    }
 }
 void EnterQueue(int Key,AActor* Person,const FVector& Base,const FVector& Along,double Speed){
    if(!Person)return;
    auto& Q=Queues.Add(Key);
    Q.Person=Person;Q.Base=Base;Q.Along=Along;Q.Speed=Speed;
    Q.Travel=FMath::Clamp((Person->GetActorLocation()-Base)|Along,0.,320.);
    Q.Until=Time+1.+Key%4;Q.Direction=Q.Travel>160?-1:1;
    // Some passengers wait in place. Others approach the boarding point once.
    Q.WalksLeft=Q.Travel<10.?1:(Key%3);
    PedestrianPose(Person,false,Speed<50?.95f:1.f);
 }
 void PlatformTick(double Dt){
    for(auto& Pair:Queues){
        auto& Q=Pair.Value;
        auto* P=Q.Person.Get();
        if(!P || Time<Q.Until || Q.WalksLeft==0)continue;
        const double Next=FMath::Clamp(Q.Travel+Q.Direction*Q.Speed*Dt,0.,320.);
        const FVector Target=Q.Base+Q.Along*Next;
        if(Trip.Index<0 && Rider.IsValid() && FVector::Dist2D(Rider->GetActorLocation(),Target)<72. &&
           FVector::Dist2D(Rider->GetActorLocation(),Target)<FVector::Dist2D(Rider->GetActorLocation(),P->GetActorLocation())){
            Q.Direction*=-1;Q.Until=Time+1.5;Q.Moving=false;
            PedestrianPose(P,false,Q.Speed<50?.95f:1.f);continue;
        }
        if(!Q.Moving){PedestrianPose(P,true,Q.Speed<50?.95f:1.f);Q.Moving=true;}
        Q.Travel=Next;
        P->SetActorLocationAndRotation(Target,(Q.Along*Q.Direction).Rotation()+FRotator(0,-90,0));
        if(Next==0. || Next==320.){
            --Q.WalksLeft;Q.Direction*=-1;Q.Moving=false;Q.Until=Time+3.+Pair.Key%6;
            PedestrianPose(P,false,Q.Speed<50?.95f:1.f);
            if(FParse::Param(FCommandLine::Get(),TEXT("RecorridoLocal")) && (Pair.Key==471154 || Pair.Key==514182))
                UE_LOG(LogTemp,Display,TEXT("Ciudad24 platform t=%.1f key=%d travel=%.0f"),Time,Pair.Key,Next);
        }
    }
 }
 static void WalkTo(AActor* Person,FVector From,FVector To,double Alpha){
    if(!IsValid(Person))return;
    const double Step=FMath::Clamp(Alpha,0.,1.);
    Person->SetActorHiddenInGame(false);
    Person->SetActorLocationAndRotation(FMath::Lerp(From,To,Step),(To-From).Rotation()+FRotator(0.,-90.,0.));
    if(auto* C=Cast<USkeletalMeshComponent>(Person->GetRootComponent()))C->SetPlayRate(Step>0 && Step<1 ? 1.f:0.f);
 }
 void PrepareStop(Driver& A,const Gate& G){
    if(!A.Rig || !A.Rig->Body.IsValid() || !Stations.IsValidIndex(G.Site)){A.Wait=0.;return;}
    auto& B=*A.Rig;
    const FTransform Pose=A.Car->GetActorTransform();
    const FVector Platform=Pose.InverseTransformPosition(Stations[G.Site]);
    if(Platform.Y>-180 || Platform.Y<-620 || FMath::Abs(Platform.X)>160){UE_LOG(LogTemp,Warning,TEXT("Ciudad20 misaligned stop=%d"),G.Site); A.Wait=0.;return;}
    const int Key=FMath::RoundToInt(G.Distance);
    B.Unloaded=false;B.Loaded=false;B.Boarding=false;B.QueueId=Key;B.Platform=StationActors[G.Site];
    if(!B.Step.IsValid()){
        auto* Foot=NewObject<UStaticMeshComponent>(A.Car.Get(),TEXT("BoardingStep"));
        Foot->SetupAttachment(A.Car->GetRootComponent());
        Foot->SetMobility(EComponentMobility::Movable);
        Foot->SetStaticMesh(LoadObject<UStaticMesh>(nullptr,TEXT("/Engine/BasicShapes/Cube.Cube")));
        Foot->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Foot->SetRelativeLocation(FVector(380.,-156.,79.));
        Foot->SetRelativeScale3D(FVector(1.28,.68,.04));
        Foot->SetVisibility(false); Foot->RegisterComponent();B.Step=Foot;
    }
    B.Boarder=Queues.FindRef(Key).Person;
    B.WaitingPoint=Pose.TransformPosition(FVector(465,-255,82));
    B.Door=Pose.TransformPosition(FVector(380,-85,82));
    B.Exit=Pose.TransformPosition(FVector(285,-255,82));
    if(!B.Boarder.IsValid()){
        B.Boarder=Spawn(A.Car->GetWorld(),TEXT("/Game/Crowd/SK_Citizen00.SK_Citizen00"),B.WaitingPoint,true);
    }else B.WaitingPoint=B.Boarder->GetActorLocation();
    if(B.Boarder.IsValid()){
        const auto* Q=Queues.Find(Key);
        PedestrianPose(B.Boarder.Get(),false,Q && Q->Speed<50?.95f:1.f);
    }
    Queues.Remove(Key);
    UE_LOG(LogTemp,Display,TEXT("Ciudad23 stop t=%.1f site=%d d=%.0f index=%d"),Time,G.Site,A.D,int(&A-Cars.GetData()));
    UE_LOG(LogTemp,Display,TEXT("Ciudad20 dock station=%d along=%.1f side=%.1f"),G.Site,Platform.X,Platform.Y);
 }
 void Exchange(Driver& A){
    auto& B=*A.Rig;
    if(B.Open<.99)return;
    if(!B.Loaded && !B.Unloaded && B.Rider.IsValid()){
        const double T=(6.8-A.Wait)/2.1;
        WalkTo(B.Rider.Get(),B.Door,B.Exit,T);
        if(T>=1){
            auto* Body=Cast<USkeletalMeshComponent>(B.Rider->GetRootComponent());
            const auto Name=Body->GetSkeletalMeshAsset()->GetName();
            const double Slow=CaneSpeed(FCString::Atoi(*Name.Right(2)));
            EnterQueue(B.QueueId,B.Rider.Get(),B.Exit,A.Car->GetActorForwardVector(),Slow>0?Slow:92.);
            Queues.FindChecked(B.QueueId).Arrived=Time;
            B.Rider.Reset();B.Unloaded=true;++Alighted;
        }
    }
    if(Trip.Requested && Trip.Index==int(&A-Cars.GetData()) && !B.Boarding)return;
    if(B.Boarder.IsValid() && !B.Loaded && A.Wait<=4.4 && !B.Rider.IsValid()){
        if(!B.Boarding){
            B.Boarding=true;
            auto* Body=CastChecked<USkeletalMeshComponent>(B.Boarder->GetRootComponent());
            const auto Name=Body->GetSkeletalMeshAsset()->GetName();
            PedestrianPose(B.Boarder.Get(),true,CaneSpeed(FCString::Atoi(*Name.Right(2)))>0?.95f:1.f);
        }
        const double T=(4.4-A.Wait)/2.6;
        WalkTo(B.Boarder.Get(),B.WaitingPoint,B.Door,T);
        if(T>=1){
            B.Rider=B.Boarder;B.Rider->SetActorHiddenInGame(true);
            if(B.Rider->Tags.Remove(TEXT("TakingTM")))++FromStreet;
            B.Boarder.Reset();B.Loaded=true;++Boarded;
        }
    }
 }
 void Preview(UWorld* W){
    auto* PC=W->GetFirstPlayerController();
    if(!PC || !PC->IsLocalController())return;
    if(APawn* Pawn=PC->GetPawn(); Pawn && !Pawn->IsHidden())Pawn->SetActorHiddenInGame(true);
    bool Refresh=!View.IsValid();
    if(FParse::Param(FCommandLine::Get(),TEXT("Ciudad20Review")) && Shot<6){
        const double At[]={4.,7.5,9.,12.1,28.,42.};
        const int Cameras[]={1,3,4,4,2,0};
        if(Time>At[Shot]-.5 && Mode!=Cameras[Shot]){
            Mode=Cameras[Shot];SiteIndex=Mode==2?81:0;Refresh=true;
        }
        if(Time>At[Shot]){
            FScreenshotRequest::RequestScreenshot(FPaths::ProjectDir()/TEXT("../work")/FString::Printf(TEXT("Paso20_%d.png"),Shot),false,false);
            ++Shot;
        }
    }
    if(PC->WasInputKeyJustPressed(EKeys::C)){Mode=(Mode+1)%5;Refresh=true;}
    if(PC->WasInputKeyJustPressed(EKeys::V)){Side=-Side;Refresh=true;}
    const int Direction=int(PC->WasInputKeyJustPressed(EKeys::Right))-int(PC->WasInputKeyJustPressed(EKeys::Left));
    if(Direction){
        if(Mode>=3)BusIndex=(BusIndex+Direction+6)%6;
        else SiteIndex=(SiteIndex+Direction+Sites.Num())%Sites.Num();
        Refresh=true;
    }
    if(Refresh || Mode>=3){
        const auto& C=Sites[SiteIndex];
        const FVector Forward=Side*FVector(C.Across.Y,-C.Across.X,0.);
        FVector P=C.Center-Forward*2600+C.Across*Side*650+FVector(0,0,1250),Target=C.Center;
        if(Mode==1){
            P=C.Center-Forward*1900+C.Across*Side*185+FVector(0,0,165);
            Target=C.Center+FVector(0,0,190);
        }else if(Mode==2){
            P=C.Center+FVector(0,0,5400)-Forward*50;
        }else if(Mode>=3){
            int N=0;
            for(auto& A:Cars)if(A.Route==6 && N++==BusIndex){
                const auto& Lane=Roads[6];
                Target=Lane.At(A.D)+FVector(0,0,150);
                const FVector F=(Lane.At(A.D+450)-Lane.At(A.D-450)).GetSafeNormal2D();
                P=Target-F*1650+FVector(-F.Y,F.X,0.)*Side*1050+FVector(0,0,840);
                if(Mode==4 && A.Car.IsValid()){
                    const FTransform B=A.Car->GetActorTransform();
                    P=B.TransformPosition(FVector(380.-Side*45.,-385.,185.));
                    Target=B.TransformPosition(FVector(380.,-140.,176.));
                }
                break;
            }
        }
        if(!View.IsValid())View=W->SpawnActor<ACameraActor>(P,(Target-P).Rotation());
        if(View.IsValid()){
            View->SetActorLocationAndRotation(P,(Target-P).Rotation());
            if(Refresh)PC->SetViewTarget(View.Get());
        }
    }
    if(FParse::Param(FCommandLine::Get(),TEXT("Ciudad19Fotos")) && Shot<3 && Time>(Shot==0?3.:Shot==1?21.:29.)){
        FScreenshotRequest::RequestScreenshot(FPaths::ProjectDir()/TEXT("../work")/FString::Printf(TEXT("VistaCiudad19_%d.png"),Shot),false,false);
        ++Shot;
    }
 }
 static double CaneSpeed(int N){
    switch(N){
        case 6:return 38.174; case 7:return 35.111; case 8:return 36.629;
        case 10:return 39.642; case 11:return 37.287; case 29:return 37.945;
        case 32:return 33.997; case 39:return 36.785; default:return 0.;
    }
 }
 bool SeatRider(AActor* Bike,int Index){
    const int Models[]={0,1,12,13,16,20,38,55};
    const int N=Models[Index%8];
    auto* Mesh=LoadObject<USkeletalMesh>(nullptr,*FString::Printf(TEXT("/Game/Crowd/People/SK_Citizen%02d.SK_Citizen%02d"),N,N));
    auto* Clip=LoadObject<UAnimSequence>(nullptr,TEXT("/Game/Traffic/Services/AN_MotorcycleRider.AN_MotorcycleRider"));
    if(!Mesh || !Clip || Mesh->GetSkeleton()!=Clip->GetSkeleton())return false;
    auto* Pilot=NewObject<USkeletalMeshComponent>(Bike,TEXT("Piloto"));
    Pilot->SetupAttachment(Bike->GetRootComponent());
    Pilot->SetRelativeRotation(FRotator(0,-90,0));
    Pilot->SetSkeletalMeshAsset(Mesh);
    Pilot->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Pilot->RegisterComponent();
    Pilot->PlayAnimation(Clip,true);
    return true;
 }
 AActor* Spawn(UWorld* W,const TCHAR* Path,FVector Position,bool Person=false,BusPose* Rig=nullptr){
    const int Number=PersonIndex%60;
    FString Citizen;
    if(Person){
        Citizen=FString::Printf(TEXT("/Game/Crowd/People/SK_Citizen%02d.SK_Citizen%02d"),Number,Number);
        ++PersonIndex;
        Path=*Citizen;
    }
    auto* Mesh=LoadObject<USkeletalMesh>(nullptr,Path);
    if(!Mesh)return nullptr;
    FActorSpawnParameters Params;
    Params.ObjectFlags|=RF_Transient;
    auto* Actor=W->SpawnActor<AActor>(AActor::StaticClass(),Position,FRotator::ZeroRotator,Params);
    if(!Actor)return nullptr;
    if(Rig){
        auto* Body=NewObject<UPoseableMeshComponent>(Actor);
        Body->SetSkinnedAssetAndUpdate(Mesh);Body->SetForcedLOD(1);
        Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Actor->SetRootComponent(Body);Body->RegisterComponent();Actor->SetActorLocation(Position);
        if(!Rig->Bind(Body,Mesh))UE_LOG(LogTemp,Error,TEXT("Ciudad20 missing bus bones"));
        return Actor;
    }
    auto* C=NewObject<USkeletalMeshComponent>(Actor);
    C->SetSkeletalMeshAsset(Mesh);C->SetForcedLOD(1);
    C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Actor->SetRootComponent(C); C->RegisterComponent(); Actor->SetActorLocation(Position);
    if(Person){
        auto* Walk=LoadObject<UAnimSequence>(nullptr,CaneSpeed(Number)>0 ?
            TEXT("/Game/Crowd/AN_CrowdCane.AN_CrowdCane") : TEXT("/Game/Crowd/AN_CrowdWalk_Mixamo.AN_CrowdWalk_Mixamo"));
        if(Walk && Walk->GetSkeleton()==Mesh->GetSkeleton()){ C->PlayAnimation(Walk,true); C->SetPlayRate(0); }
    }
    return Actor;
 }
 int Pilots=0,Patrols=0,BaseFleet=0,LinkedWalks=0,Arrivals=0;
 double MaxYaw=0,Hour=9.,NextDemand=0.;
 double MaxStill=0,BusMax=0,NextScan=0;
 int OverMinute=0,Scans=0;
 int Entered=0,Woke=0;
 int64 ScalarSteps=0;
 TWeakObjectPtr<AActor> ClockActor;
 bool AddVehicle(UWorld* W,int I,int K,bool Bike,double D,double Half,const Footprint& SpawnHull){
    const auto& R=Roads[I];
    const TCHAR* Path=I==6?TEXT("/Game/Traffic/Detailed/SK_TransMilenio.SK_TransMilenio"):
        Bike?TEXT("/Game/Traffic/Services/SK_MotoCivilBlue.SK_MotoCivilBlue"):
        K%3?TEXT("/Game/Traffic/Detailed/SK_PrivatePicanto.SK_PrivatePicanto"):TEXT("/Game/Traffic/Detailed/SK_TaxiSedan.SK_TaxiSedan");
    const bool Police=Delivery && K==1 && I%6==0 && I!=6;
    if(Police)Path=TEXT("/Game/Traffic/Services/SK_PolicePatrol.SK_PolicePatrol");
    TSharedPtr<BusPose> Rig;if(I==6)Rig=MakeShared<BusPose>();
    auto* A=Spawn(W,Path,R.At(D),false,Rig.Get());
    if(!A)return false;
    if(Bike){
        if(!SeatRider(A,Pilots)){UE_LOG(LogTemp,Error,TEXT("Ciudad21 missing pilot"));A->Destroy();return false;}
        ++Pilots;
    }
    if(I==6)A->Tags.AddUnique(TEXT("CiudadBus"));
    if(Police)++Patrols;
    int Style=(I*7+K)%3;
    if(Delivery){
        auto* Box=NewObject<UBoxComponent>(A);
        Box->SetupAttachment(A->GetRootComponent());
        Box->SetBoxExtent(FVector(Half,Bike?38.:I==6?125.:90.,70.));
        Box->SetRelativeLocation(FVector(0,0,75));
        Box->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
        Box->SetCollisionResponseToAllChannels(ECR_Ignore);
        Box->SetCollisionResponseToChannel(ECC_Pawn,ECR_Block);
        Box->RegisterComponent();
    }
    Hulls.Add(SpawnHull);
    Cars.Add({A,I,D,0,850.+Style*175.,1.9-.3*Style,Half,0,-1,Bike,Rig});
    A->SetActorRotation(SpawnHull.F.Rotation());
    return true;
 }
 double CityHour(UWorld* W){
#if !UE_BUILD_SHIPPING
    if(FParse::Param(FCommandLine::Get(),TEXT("RecorridoLocal"))){
        double TestHour=0;
        if(FParse::Param(FCommandLine::Get(),TEXT("Ciclo28")))return Time<65.?22.:9.;
        if(FParse::Value(FCommandLine::Get(),TEXT("Hora28="),TestHour))return TestHour;
    }
#endif
    if(!ClockActor.IsValid()){
        for(TActorIterator<AActor> It(W);It;++It)if(It->GetClass()->GetFName()==TEXT("BP_WorldState_C")){
            ClockActor=*It;break;
        }
    }
    if(auto* Clock=ClockActor.Get()){
        if(const auto* Property=FindFProperty<FNumericProperty>(Clock->GetClass(),TEXT("Hour"))){
            const void* V=Property->ContainerPtrToValuePtr<void>(Clock);
            return Property->IsFloatingPoint()?Property->GetFloatingPointPropertyValue(V):double(Property->GetSignedIntPropertyValue(V));
        }
    }
    return 9.;
 }
 bool AddTraffic(UWorld* W,int Slot){
    // Distribute additions over independent stretches. Avoid junctions, queues and the player's vicinity.
    static constexpr int Routes[]={3,24,9,4,17,25,5,15,13,16,14,26,11,12,18,21,24,3};
    constexpr int NumRoutes=UE_ARRAY_COUNT(Routes);
    const bool Bike=Slot%2==0;
    const double Half=Bike?115.:215.;
    for(int Try=0;Try<NumRoutes*2;++Try){
        const int I=Routes[(Slot+Try)%NumRoutes];
        const auto& R=Roads[I];
        if((I==13 || I==14) && FParse::Param(FCommandLine::Get(),TEXT("PruebaPaso27")))continue;
        const int Count=FMath::Clamp(int(R.Length()/15000),2,12);
        const double Start=(Slot*7+I*3)%Count+.83;
        for(int K=0;K<Count*2;++K){
            const double D=FMath::Fmod((Start+K*.5+Try*.077)*R.Length()/Count,R.Length());
            if((I==18 && D>19000. && D<23500.) || (I==21 && D>18000. && D<22500.))continue;
            if(R.Gates.ContainsByPredicate([&](const Gate& G){return FMath::Abs(R.GapTo(G.Distance,D))<1750.;}))continue;
            const auto Shape=BoundsAt(R,D,Half,Bike);
            if(Time>0. && Rider.IsValid() && FVector::DistSquared2D(Shape.P,Rider->GetActorLocation())<18000.*18000.)continue;
            if(Hulls.ContainsByPredicate([&](const Footprint& H){return FVector::DistSquared2D(Shape.P,H.P)<FMath::Square(H.L+Half+1450.);}))continue;
            return AddVehicle(W,I,Slot+12,Bike,D,Half,Shape);
        }
    }
    return false;
 }
 void Demand(UWorld* W,bool Initial){
    Hour=CityHour(W);
    // Peak lasts through midnight. The fleet thins out gradually between midnight and 5 am.
    const double Peak=Hour<5.?1.-Hour/5.:FMath::Clamp((Hour-15.)/7.,0.,1.);
    const int Target=BaseFleet+28+FMath::RoundToInt(16.*Peak);
    NextDemand=Time+2.;
    for(int Budget=Initial?44:2;Budget>0 && Cars.Num()!=Target;--Budget){
        if(Cars.Num()<Target){
            if(!AddTraffic(W,Cars.Num()-BaseFleet))break;
        }else{
            // Prefer an unseen extra of the same class. Never let a nearby
            // tail actor pin all other extras after the evening peak.
            const int Last=Cars.Num()-1;
            int Pick=-1;
            for(int I=Last;I>=BaseFleet;--I){
                const auto& A=Cars[I];
                if(A.Bike!=Cars[Last].Bike || A.Passing>=0 || A.YieldTo>=0 ||
                   A.Retreat>0. || (A.Car.IsValid() && A.Car->WasRecentlyRendered(.8f)) ||
                   (Rider.IsValid() && FVector::DistSquared2D(Rider->GetActorLocation(),Hulls[I].P)<18000.*18000.) ||
                   Cars.ContainsByPredicate([I](const Driver& B){return B.Passing==I || B.YieldTo==I;}))continue;
                Pick=I;break;
            }
            if(Pick<0)break;
            if(Cars[Pick].Car.IsValid())Cars[Pick].Car->Destroy();
            if(Cars[Pick].Bike)--Pilots;
            Cars.RemoveAtSwap(Pick,1,EAllowShrinking::No);
            Hulls.RemoveAtSwap(Pick,1,EAllowShrinking::No);
            if(PathsAhead.IsValidIndex(Pick))PathsAhead[Pick].From=-1.;
            for(auto& B:Cars){
                if(B.BlockedBy==Pick)B.BlockedBy=-1;
                else if(B.BlockedBy==Last)B.BlockedBy=Pick;
                if(B.Passing==Last)B.Passing=Pick;
                if(B.YieldTo==Last)B.YieldTo=Pick;
            }
        }
    }
 }
 // A last resort for remote civilian traffic. Reuse an off-screen vehicle only
 // after a sustained standstill with another stalled road user behind it.
 // Never move a service, a visible car or an actor involved in a manoeuvre.
 void RecoverGridlock(){
    auto Remote=[this](const FVector& P){
        if(!Rider.IsValid())return false;
        const FVector Delta=P-Rider->GetActorLocation();
        const double Dist=Delta.Size2D();
        if(Dist<12000.)return false;
        auto* PC=Current->GetFirstPlayerController();
        if(!PC || !PC->PlayerCameraManager)return false;
        const FVector Facing=PC->PlayerCameraManager->GetCameraRotation().Vector();
        return Dist>40000. || (Delta.GetSafeNormal2D()|Facing)<-.2;
    };
    for(int I=0;I<Cars.Num();++I){
        auto& A=Cars[I];
        if(A.Rig || A.Still<40. || A.Headroom<160. || A.Passing>=0 || A.YieldTo>=0 ||
           A.Retreat>0. || !A.Car.IsValid() || A.Car->WasRecentlyRendered(.8f) || !Remote(Hulls[I].P))continue;
        // Give a signal-controlled queue time to clear naturally.
        const bool PeakLoad=Cars.Num()>=BaseFleet+36;
        if(!PeakLoad && A.BlockedBy<0 && A.Still<54.)continue;
        bool Jam=false,Busy=false;
        for(const auto& B:Cars){
            Busy|=B.Passing==I || B.YieldTo==I;
            Jam|=B.BlockedBy==I && B.Still>22.;
        }
        if(!Jam || Busy)continue;
        const Road& R=Roads[A.Route];
        for(double Offset=R.Length()*.5;Offset>3500.;Offset-=725.){
            const double D=FMath::Fmod(A.D+Offset,R.Length());
            if((A.Route==23 && D>38000. && D<51000.) || (A.Route==29 && D>56500. && D<83000.))continue;
            if(R.Gates.ContainsByPredicate([&](const Gate& G){return FMath::Abs(R.GapTo(G.Distance,D))<FMath::Max(2400.,FMath::Max(G.Before,G.After)+A.Half);}))continue;
            const auto H=BoundsAt(R,D,A.Half,A.Bike);
            if(!Remote(H.P) || Hulls.ContainsByPredicate([&](const Footprint& B){return FVector::DistSquared2D(H.P,B.P)<FMath::Square(B.L+A.Half+2200.);}))continue;
            UE_LOG(LogTemp,Display,TEXT("Ciudad29 recycle t=%.1f id=%d route=%d still=%.1f from=%.0f to=%.0f"),Time,I,A.Route,A.Still,A.D,D);
            A.D=D;A.WaveUntil=A.LastAdvance=0.;A.V=A.Bank=A.Still=A.Stopped=A.VisualTravel=A.NextVisual=0.;A.BlockedBy=-1;
            Hulls[I]=H;
            for(auto& B:Cars)if(B.BlockedBy==I)B.BlockedBy=-1;
            return;
        }
    }
 }
 void Init(UWorld* W){
    UE_LOG(LogTemp,Display,TEXT("Ciudad23 loading network"));Roads.Reset();Sites.Reset();Resting.Reset();Lamps.Reset();Cars.Reset();PathsAhead.Reset();Hulls.Reset();Controls.Reset();Stations.Reset();StationActors.Reset();PersonIndex=0;SiteIndex=Mode=BusIndex=OccupancyFaults=Conflicts=0; Side=1;
    Trip={};ReleasePitch();Queues.Reset();Connections=FromStreet=ToStreet=0; Boarded=Alighted=0;Time=Report=Distance=0;Walks=Stops=Shot=0;View.Reset();
    TArray<FString> Lines;
    if(!FFileHelper::LoadFileToStringArray(Lines,*(FPaths::ProjectDir()/TEXT("CitySimulation/Network.csv"))))return;
    Roads.SetNum(30);
    for(auto& Line:Lines){
        TArray<FString> V;Line.ParseIntoArray(V,TEXT(","));
        if(V.Num()<4)continue;
        int I=FCString::Atoi(*V[1]);
        double X=FCString::Atod(*V[2]),Y=FCString::Atod(*V[3]);
        if(V[0]==TEXT("C") && V.Num()==6 && I==Sites.Num()){
            Crossing& C=Sites.AddDefaulted_GetRef();
            C.Center=FVector(X,Y,3);
            C.Across=FRotator(0,FCString::Atod(*V[4])+90.,0).Vector();
            C.Half=FCString::Atod(*V[5]);
            C.Logic.crossingMeters=C.Half*.02;
            C.NextWalk=5+(I*17)%28;
        }else if(V[0]==TEXT("T") && V.Num()==7 && I==Stations.Num()){
            FVector Pos(X,Y,FCString::Atod(*V[4]));
            Stations.Add(Pos);StationActors.AddDefaulted();
            if(V[6].StartsWith(TEXT("/Game/"))){
                if(auto* Cls=LoadClass<AActor>(nullptr,*V[6])){
                    auto* Station=W->SpawnActor<AActor>(Cls,Pos,FRotator(0,FCString::Atod(*V[5]),0.));
                    StationActors[I]=Station;
                    if(Station){
                        Station->SetActorTickEnabled(false);
                        TInlineComponentArray<UStaticMeshComponent*> Parts(Station);
                        for(auto* P:Parts){
                            const auto N=P->GetFName();
                            if(N==TEXT("StationShell") && P->GetStaticMesh()){
                                const bool Compact=P->GetStaticMesh()->GetName().Contains(TEXT("Compacta"));
                                if(auto* Mesh=LoadObject<UStaticMesh>(nullptr,Compact ?
                                    TEXT("/Game/CitySimulation/SM_DobleCompacta.SM_DobleCompacta") :
                                    TEXT("/Game/CitySimulation/SM_DobleNormal.SM_DobleNormal"))){
                                    P->SetMobility(EComponentMobility::Movable);
                                    P->SetStaticMesh(Mesh);
                                }
                                continue;
                            }
                            if(N!=TEXT("DoorLeft") && N!=TEXT("DoorRight"))continue;
                            P->SetMobility(EComponentMobility::Movable);
                            auto* Back=NewObject<UStaticMeshComponent>(Station,N==TEXT("DoorLeft")?TEXT("ReverseLeft"):TEXT("ReverseRight"));
                            Back->SetupAttachment(Station->GetRootComponent());
                            Back->SetMobility(EComponentMobility::Movable);
                            Back->SetCollisionEnabled(ECollisionEnabled::NoCollision);
                            Back->SetStaticMesh(P->GetStaticMesh());
                            Back->SetRelativeLocationAndRotation(FVector(N==TEXT("DoorLeft")?-320.:-440.,-140.,0.),FRotator(0.,180.,0.));
                            Back->RegisterComponent();
                        }
                    }
                    if(Station)PlatformCollision(Station,Station->GetClass()->GetName().Contains(TEXT("Compact")));
                    if(Station)UE_LOG(LogTemp,Display,TEXT("Ciudad19 station=%d actor=%s"),I,*Station->GetName());
                }
            }
        }else if(V[0]==TEXT("J") && Sites.IsValidIndex(I) && X>=0 && X<115 && Y>=0 && Y<8){
            if(Controls.Num()<=int(X))Controls.SetNum(int(X)+1);
            // The trunk spans 26/27/28. A second red there can trap
            // both directions of the articulated fleet inside the box.
            Control& Ctrl=Controls[int(X)==2?0:int(X)];
            Ctrl.Members.Add(I);
            // Paired crossings along the same bend share one movement.
            // Keep the transverse street on a separate, consecutive phase.
            Y=CorridorAxis(int(X),int(Y));
            Sites[I].Axis=int(Y);
            Ctrl.Clock.groups=FMath::Max(Ctrl.Clock.groups,int(Y)+1);
            Ctrl.Clock.crossingMeters=FMath::Max(Ctrl.Clock.crossingMeters,Sites[I].Logic.crossingMeters);
        }else if(Roads.IsValidIndex(I)){
            if(V[0]==TEXT("P") && V.Num()==5)Roads[I].P.Add(FVector(X,Y,FCString::Atod(*V[4])));
            if(V[0]==TEXT("G") && Sites.IsValidIndex(int(X)))Roads[I].Gates.Add({int(X),Y,false});
            if(V[0]==TEXT("S"))Roads[I].Gates.Add({int(X),Y,true});
        }
    }
    if(Sites.Num()!=115 || Roads.ContainsByPredicate([](const Road& R){return R.P.Num()<2;})){Sites.Reset();return;}
    // Hold the entire intersection until the rear clears the second zebra.
    for(int I=0;I<Roads.Num();++I){
        auto& R=Roads[I];
        for(auto& G:R.Gates){
            if(G.Station)continue;
            // Zebra 89 sits beyond both trunk lanes for the outbound direction.
            // Protect the whole crossing until the last axle has cleared it.
            if(G.Site==89){
                if(I==7 || (I==26 && G.Distance<10000.))G.Before=3400.;
                else G.After=3200.;
            }
            if(G.Site==53 && I==6){
                if(G.Distance<500000.)G.Before=3400.;
                else G.After=3200.;
            }
            if(G.Site==28){
                if(I==4 || (I==6 && G.Distance>300000.))G.After=3150.;
                else G.Before=3450.;
            }
            if(G.Site==65){
                if(I==14)G.Before=2950.;
                else G.After=2700.;
            }
            if(G.Site==48){
                if(I==2 || (I==6 && G.Distance<R.Length()*.5))G.Before=3500.;
                else G.After=3100.;
            }
            if(G.Site==35){
                if(I==10 || (I==6 && G.Distance<300000.))G.Before=3500.;
                if(I==9 || (I==6 && G.Distance>300000.))G.After=3100.;
            }
            int ExitSite=-1;
            if(I==22 && (G.Site==70 || G.Site==71))ExitSite=G.Site==70?71:70;
            // Controller 11: a queue between 22 and 23 cuts across the turn from 62.
            if((I==5 || I==6 || I==9 || I==10) && (G.Site==22 || G.Site==23))ExitSite=G.Site==22?23:22;
            if(I==25 && G.Site==114)ExitSite=114;
            if((I==4 || I==6) && (G.Site==24 || G.Site==25))ExitSite=G.Site==24?25:24;
            // 13 turns from 25 to 64. 14 takes the reverse turn. A second
            // red within the box would prevent the controller from clearing.
            if((I==13 || I==14) && (G.Site==25 || G.Site==64))ExitSite=G.Site==25?64:25;
            if(I==18 && G.Site==62)ExitSite=62;
            if((I==2 || I==3 || I==6) && (G.Site==18 || G.Site==45))ExitSite=G.Site==18?45:18;
            if((I==4 || I==6 || I==13 || I==14) && (G.Site==26 || G.Site==27))ExitSite=G.Site==26?27:26;
            if(I==20 && (G.Site==66 || G.Site==67))ExitSite=G.Site;
            if(I==17 && (G.Site==109 || G.Site==110))ExitSite=G.Site;
            if((I==2 || I==3 || I==6) && (G.Site==49 || G.Site==50))ExitSite=G.Site==49?50:49;
            if((I==2 || I==3 || I==6) && (G.Site==10 || G.Site==44))ExitSite=G.Site==10?44:10;
            // Four sightings of 91 straddle the seam. Keep two independent pairs.
            if(I==27 && G.Site==91 && (G.Distance<2000. || (G.Distance>67000. && G.Distance<68000.)))ExitSite=91;
            if(I==22 && G.Site==111)ExitSite=111;
            if(I==23 && (G.Site==76 || G.Site==77))ExitSite=G.Site==76?77:76;
            if(I==6 || I==9 || I==10){
                for(int First:{32,37,39,41})if(G.Site==First || G.Site==First+1)
                    ExitSite=G.Site==First?First+1:First;
            }
            // The cross street must clear in one movement as well. At 113
            // a driver stopping at the second sighting blocks both trunk lanes.
            if(I==24 && G.Site==113)ExitSite=113;
            if(I==28 && (G.Site==98 || G.Site==99))ExitSite=G.Site==98?99:98;
            if((I==7 || I==8) && (G.Site==99 || G.Site==102))ExitSite=G.Site==99?102:99;
            // 102 appears twice around the circular seam, 113.63 m
            // apart. Do not stop a turning driver on the shared exit.
            if(I==29 && G.Site==102)ExitSite=102;
            if(I==29 && G.Site==108)ExitSite=108;
            if(I==23 && G.Site==79 && G.Distance>46000. && G.Distance<48000.)ExitSite=79;
            if(I==23 && (G.Site==74 || G.Site==75))ExitSite=G.Site==74?75:74;
            if((I==11 || I==12) && (G.Site==35 || G.Site==74))ExitSite=G.Site==35?74:35;
            if(ExitSite>=0){
                for(auto& Other:R.Gates){
                    if(Other.Station || Other.Site!=ExitSite)continue;
                    const double Span=R.GapTo(Other.Distance,G.Distance);
                    if(Span>0 && Span<(I==29 && G.Site==102 ? 11500. : 6000.)){G.After=Span+175.;Other.ExitOnly=true;}
                }
            }
        }
    }
    // Reserve the whole trunk crossing from the first stop line, including
    // the two turns across the route seam. Keep every zebra in the occupancy audit.
    for(int I:{4,6,13,14}){
        auto& R=Roads[I];
        auto Trunk=[](const Gate& G){
            return !G.Station && (G.Site==26 || G.Site==27 || G.Site==28 || G.Site==65);
        };
        for(auto& G:R.Gates)if(Trunk(G))for(auto& Other:R.Gates)if(Trunk(Other)){
            const double Span=R.GapTo(Other.Distance,G.Distance);
            if(Span>0 && Span<11000.){
                G.After=FMath::Max(G.After,Span+Other.After);
                Other.ExitOnly=true;
            }
        }
    }
    TSet<int> Linked;
    int Multi=0;
    for(auto& Ctrl:Controls){
        for(int I:Ctrl.Members)Linked.Add(I);
        if(Ctrl.Clock.groups>1)++Multi;
        if(!Ctrl.Members.Contains(0) && Ctrl.Members.Num()){
            const int First=Ctrl.Members[0];
            Ctrl.Clock.active=First%Ctrl.Clock.groups;
            Ctrl.Clock.phase=Phase::Green;
            Ctrl.Clock.elapsed=0.;
        }
    }
    UE_LOG(LogTemp,Display,TEXT("Ciudad19 controllers=%d multiAxis=%d sites=%d"),Controls.Num(),Multi,Linked.Num());
    if(Linked.Num()!=Sites.Num()){Sites.Reset();return;}
    auto* CityClass=LoadClass<AActor>(nullptr,TEXT("/Game/Recovery20261030/BP_RecoveryCity.BP_RecoveryCity_C"));
    if(CityClass){
        TActorIterator<AActor> Existing(W,CityClass);
        if(!Existing)W->SpawnActor<AActor>(CityClass,FVector::ZeroVector,FRotator::ZeroRotator);
    }
    if(!Delivery){
    for(TActorIterator<ADirectionalLight> Sun(W); Sun; ++Sun){
        if(auto* Light=Sun->FindComponentByClass<UDirectionalLightComponent>()){
            Light->SetAtmosphereSunLight(true);
            Light->SetIntensity(5.f);
        }
    }
    if(auto* Fog=W->SpawnActor<AExponentialHeightFog>()){
        auto* F=Fog->GetComponent();
        F->SetMobility(EComponentMobility::Movable);
        F->SetFogInscatteringColor(FLinearColor(.38f,.62f,.92f));
        F->SetFogDensity(.012f);
        F->SetFogHeightFalloff(.04f);
    }
    if(auto* Fill=W->SpawnActor<ADirectionalLight>(FVector(0,0,2500),FRotator(-62,135,0))){
        auto* L=Fill->FindComponentByClass<UDirectionalLightComponent>();
        L->SetMobility(EComponentMobility::Movable);
        L->SetCastShadows(false);
        L->SetLightColor(FLinearColor(.75f,.86f,1.f));
        L->SetIntensity(2.f);
    }
    if(auto* Sky=W->SpawnActor<ASkyLight>()){
        Sky->GetLightComponent()->SetMobility(EComponentMobility::Movable);
        Sky->GetLightComponent()->SetIntensity(.75f);
        Sky->GetLightComponent()->RecaptureSky();
    }
    }
    // Legacy stop bars are embedded in the ramps, centred 450 cm from each zebra.
    for(TActorIterator<AActor> It(W);It;++It) {
        auto* Mesh=It->FindComponentByClass<UStaticMeshComponent>();
        if(!Mesh || !Mesh->GetStaticMesh() || Mesh->GetStaticMesh()->GetName()!=TEXT("Cube"))continue;
        FVector Size=It->GetActorScale3D();
        if(!FMath::IsNearlyEqual(Size.X,.36,.001) || !FMath::IsNearlyEqual(Size.Z,.006,.001))continue;
        Mesh->SetMobility(EComponentMobility::Movable);
        for(auto& C:Sites){
            FVector Forward(C.Across.Y,-C.Across.X,0.);
            FVector Delta=It->GetActorLocation()-C.Center;
            double F=FVector::DotProduct(Delta,Forward);
            if(FMath::Abs(FMath::Abs(F)-300.)<.2 && Delta.Size2D()<1200){
                It->AddActorWorldOffset(Forward*(FMath::Sign(F)*450.-F));break;
            }
        }
    }
    for(TActorIterator<AActor> It(W);It;++It)if(It->ActorHasTag(TEXT("Ciudad19"))){
        for(auto Tag:It->Tags){
            FString Key=Tag.ToString();
            if(!Key.RemoveFromStart(TEXT("Cruce=")))continue;
            int Index=FCString::Atoi(*Key);
            if(!Sites.IsValidIndex(Index))continue;
            It->SetActorTickEnabled(false);
            TInlineComponentArray<UStaticMeshComponent*> Parts(*It);
            for(auto* Part:Parts){
                const FName Name=Part->GetFName();
                bool Ped=Name==TEXT("Peaton") || Name==TEXT("PeatonRojo");
                if(!Ped && Name!=TEXT("Verde") && Name!=TEXT("Rojo") && Name!=TEXT("Amarillo"))continue;
                auto* Face=NewObject<UStaticMeshComponent>(*It,FName(*(TEXT("Ciudad")+Name.ToString())));
                Face->SetupAttachment(It->GetRootComponent());
                Face->SetMobility(EComponentMobility::Movable);
                Face->SetCollisionEnabled(ECollisionEnabled::NoCollision);
                Face->SetCastShadow(false);
                Face->SetStaticMesh(Part->GetStaticMesh());
                Face->SetRelativeLocation(FVector(-5.,0.,0.));
                if(auto* Base=LoadObject<UMaterialInterface>(nullptr,TEXT("/Engine/EngineDebugMaterials/DebugMeshMaterial.DebugMeshMaterial"))){
                    auto* Material=UMaterialInstanceDynamic::Create(Base,Face);
                    const FLinearColor Hue=Name==TEXT("Verde") || Name==TEXT("Peaton") ? FLinearColor(.01f,5.f,.15f):
                        Name==TEXT("Amarillo")?FLinearColor(5.f,2.5f,.01f):FLinearColor(5.f,.01f,.01f);
                    Material->SetVectorParameterValue(TEXT("Color"),Hue);
                    Face->SetMaterial(0,Material);
                }
                Face->RegisterComponent();
                Part->SetHiddenInGame(true);
                Part->SetVisibility(false);
            }
            Lamps.Add({*It,Index});
        }
    }
    if(Lamps.Num()!=230){UE_LOG(LogTemp,Error,TEXT("Ciudad19: unexpected signals %d"),Lamps.Num());Sites.Reset();Lamps.Reset();return;}
    // Index street furniture once, including poles with disabled collisions.
    int PostCount=0;
    auto RegisterPost=[&](FVector Base){
        for(auto& C:Sites)if(FVector::Dist2D(C.Center,Base)<C.Half+1350.)C.Posts.Add(Base);
        ++PostCount;
    };
    for(auto& Light:Lamps)if(Light.Owner.IsValid())RegisterPost(Light.Owner->GetActorLocation());
    for(TActorIterator<AActor> It(W);It;++It){
        if(It->GetClass()->GetFName()==TEXT("BP_BogotaStreetLight_C"))RegisterPost(It->GetActorLocation());
        TInlineComponentArray<UInstancedStaticMeshComponent*> Parts(*It);
        for(auto* Part:Parts){
            if(!Part->GetStaticMesh() || Part->GetStaticMesh()->GetFName()!=TEXT("SM_Bogota_Farola"))continue;
            for(int I=0;I<Part->GetInstanceCount();++I){
                FTransform Pose;
                if(Part->GetInstanceTransform(I,Pose,true))RegisterPost(Pose.GetLocation());
            }
        }
    }
    UE_LOG(LogTemp,Display,TEXT("Ciudad24 street posts=%d"),PostCount);
    int Elders=0;
    Pilots=Patrols=LinkedWalks=Arrivals=0;MaxYaw=MaxStill=BusMax=NextScan=0;OverMinute=Scans=Entered=Woke=0;ScalarSteps=0;ClockActor.Reset();
    for(int I=2;I<Roads.Num();++I)if(I!=6)Roads[I].PrepareTurns();
    for(auto& C:Sites){
        int N=PersonIndex%60;
        if(double Slow=CaneSpeed(N)){ C.Speed=Slow; C.Rate=.95f; ++Elders; }
        else C.Speed=112.+8*(N%3);
        C.Side=N%2?1:-1;
        C.Person=Spawn(W,TEXT("/Game/Crowd/SK_Citizen00.SK_Citizen00"),C.Center-C.Across*C.Half,true);
        if(C.Person.IsValid())PedestrianPose(C.Person.Get(),false,C.Rate);
        if(C.Person.IsValid())C.Person->SetActorRotation(C.Across.Rotation()+FRotator(0,-90,0));
    }
    // Keep the same population and walking pace. Assign slow walkers
    // short, accessible crossings where they can finish within 24 s.
    for(auto& C:Sites)if(C.Speed*24.<2*C.Half){
        auto* Short=Sites.FindByPredicate([&](const Crossing& Other){
            return Other.Speed>=100. && 2*Other.Half<=C.Speed*24.;
        });
        if(!Short)continue;
        Swap(C.Person,Short->Person);Swap(C.Speed,Short->Speed);Swap(C.Rate,Short->Rate);
        for(Crossing* X:{&C,Short})if(X->Person.IsValid())
            X->Person->SetActorLocationAndRotation(X->Center-X->Across*X->Half,X->Across.Rotation()+FRotator(0,-90,0));
    }
    // Waiting passengers belong to a specific direction and keep their own mesh.
    for(const Gate& G:Roads[6].Gates)if(G.Station){
        const auto& R=Roads[6];
        FVector Along=(R.At(G.Distance+90)-R.At(G.Distance-90)).GetSafeNormal2D();
        FVector Base=R.At(G.Distance)+Along*285.+FVector(Along.Y,-Along.X,0.)*255.+FVector(0,0,82.);
        const double Slow=CaneSpeed(PersonIndex%60);
        auto* Person=Spawn(W,TEXT(""),Base+Along*180.,true);
        EnterQueue(FMath::RoundToInt(G.Distance),Person,Base,Along,Slow>0?Slow:94.);
    }
    // The original patrol Characters can step onto other vehicles. Use lane drivers instead.
    if(Delivery){
        for(TActorIterator<AActor> It(W);It;++It){
            if(It->GetClass()->GetFName()==TEXT("BP_PoliceRoadPatrol_C")){
                // Legacy service arrays retain references for their lifetime.
                It->SetActorTickEnabled(false);
                if(auto* Movement=It->FindComponentByClass<UCharacterMovementComponent>()){
                    Movement->StopMovementImmediately();
                    Movement->DisableMovement();
                    Movement->GravityScale=0.f;
                    Movement->SetComponentTickEnabled(false);
                }
                It->SetActorEnableCollision(false);
                It->SetActorHiddenInGame(true);
                if(auto* Root=It->GetRootComponent())Root->SetVisibility(false,true);
            }
        }
    }
    for(int I=0;I<Roads.Num();I++){
        const auto& R=Roads[I];
        if(I==0 || I==1)continue; // Duplicates of trunk route 6 in Network.csv
        // Start one service per directed stop, spread along the incoming segment.
        TArray<double> StopsAlong;
        if(I==6){
            for(const Gate& G:R.Gates)if(G.Station)StopsAlong.Add(G.Distance);
            StopsAlong.Sort();
        }
        int Count=I==6?StopsAlong.Num():FMath::Clamp(int(R.Length()/15000),2,12);
        for(int K=0;K<Count;K++){
            bool Bike=I!=6 && K%4==2;
            double D=(K+.33)*R.Length()/Count;
            if(I==6){
                const double Previous=K?StopsAlong[K-1]:StopsAlong.Last()-R.Length();
                const double Span=StopsAlong[K]-Previous;
                D=StopsAlong[K]-FMath::Min(19000.,Span*(.36+.07*(K%5)));
                for(int Pass=0;Pass<8;++Pass){
                    bool Clear=true;
                    for(const Gate& G:R.Gates)if(!G.Station && FMath::Abs(R.GapTo(G.Distance,D))<1550.){
                        D-=R.GapTo(D,G.Distance)+1650.;Clear=false;break;
                    }
                    if(Clear)break;
                }
            }
            D=FMath::Fmod(D+R.Length(),R.Length());
            
            double Half=I==6?900.:Bike?115.:215.;
            auto SpawnHull=BoundsAt(R,D,Half,Bike);
            for(int Attempt=0;Attempt<64 && Hulls.ContainsByPredicate([&](const Footprint& B){return SpawnHull.Touches(B);});++Attempt){
                D=FMath::Fmod(D+550.,R.Length()); SpawnHull=BoundsAt(R,D,Half,Bike);
            }
            if(Hulls.ContainsByPredicate([&](const Footprint& B){return SpawnHull.Touches(B);}))continue;
            AddVehicle(W,I,K,Bike,D,Half,SpawnHull);
        }
    }
#if !UE_BUILD_SHIPPING
    if(FParse::Param(FCommandLine::Get(),TEXT("PruebaPaso27")) && FParse::Param(FCommandLine::Get(),TEXT("RecorridoLocal"))){
        int N=0;
        for(int I=0;I<Cars.Num();++I){
            auto& Car=Cars[I];
            // Empty oncoming approach for the positive case. The negative
            // control leaves the approaching driver in the passing lane.
            if(Car.Route==14 && Car.D<19000. && !FParse::Param(FCommandLine::Get(),TEXT("ConTrafico"))){
                Car.D=22000.;
                Hulls[I]=BoundsAt(Roads[14],Car.D,Car.Half,Car.Bike);
            }
            if(Car.Route!=13)continue;
            Car.D=N?28500.:27000.;
            Car.V=N?0.:600.;
            Car.Still=N?3.:0.;
            Car.Wait=N?18.:0.;
            Hulls[I]=BoundsAt(Roads[13],Car.D,Car.Half,Car.Bike);
            ++N;
        }
    }
#endif
    BaseFleet=Cars.Num();
    Demand(W,true);
    UE_LOG(LogTemp,Display,TEXT("Ciudad21 pilots=%d elders=%d patrols=%d"),Pilots,Elders,Patrols);
    UE_LOG(LogTemp,Display,TEXT("Ciudad19 started: heads=%d sites=%d drivers=%d walkers=%d"),Lamps.Num(),Sites.Num(),Cars.Num(),Sites.FilterByPredicate([](const Crossing& C){return C.Person.IsValid();}).Num());
 }
 #include "Adelantar.inl"
 static void Sidewalk(Crossing& C,int Site){
    static constexpr int Paths[115][2][2]=
    #include "Sidewalks.inl"
    ;
    const auto& Exit=Paths[Site][C.Sign<0?0:1];
    C.Depth=Exit[0];C.Side=Exit[1]>0?1:-1;
    C.Leg=120.+FMath::Abs(Exit[1]);C.SideTrip=C.Leg;
 }
 bool ContinueWalk(Crossing& C,int Site){
    if(C.SecondLeg)return false;
    for(const auto& Link:Links){
        const bool Forward=Link.From==Site && Link.FromSign==C.Sign;
        if(!Forward && !(Link.To==Site && Link.ToSign==C.Sign))continue;
        auto& Next=Sites[Forward?Link.To:Link.From];
        if(Next.Incoming.Person.IsValid() || C.Path==&Link || C.Speed*24.<2*Next.Half)continue;
        Next.Incoming={C.Person,C.Speed,Site};
        Next.Path=&Link;Next.Stride=Forward?1:-1;
        Next.Point=Forward?1:Link.Count-2;
        C.Person.Reset();C.NextWalk=Time+5.;
        return true;
    }
    return false;
 }
 void FootpathTick(Crossing& C,int Site,double Dt){
    if(auto* Person=C.Incoming.Person.Get()){
        const auto& Link=*C.Path;
        const bool Forward=C.Stride>0;
        const int End=Forward?Link.Count-1:0;
        if(C.Point!=End+C.Stride){
            // Hold one ramp back while a pedestrian is using the crossing.
            if(C.Point==End && C.Person.IsValid()){
                if(!C.WaitingRamp)PedestrianPose(Person,false,C.Incoming.Speed<50?.95f:1.f);
                C.WaitingRamp=true;
                return;
            }
            if(C.WaitingRamp){PedestrianPose(Person,true,C.Incoming.Speed<50?.95f:1.f);C.WaitingRamp=false;}
            const FVector Goal(Link.XY[C.Point][0],Link.XY[C.Point][1],3.);
            const FVector From=Person->GetActorLocation();
            const FVector Dir=(Goal-From).GetSafeNormal2D();
            const double Step=C.Incoming.Speed*Dt;
            const double Left=FVector::Dist2D(From,Goal);
            FVector P=From+Dir*FMath::Min(Step,Left);
            const double Edge=FMath::Min(FVector::Dist2D(P,FVector(Link.XY[0][0],Link.XY[0][1],3.)),
                FVector::Dist2D(P,FVector(Link.XY[Link.Count-1][0],Link.XY[Link.Count-1][1],3.)));
            P.Z=3.+16.*FMath::Min(1.,Edge/120.);
            Person->SetActorLocationAndRotation(P,Dir.Rotation()+FRotator(0,-90,0));
            if(Left<=Step)C.Point+=C.Stride;
            if(C.Point!=End+C.Stride)return;
            PedestrianPose(Person,false,C.Incoming.Speed<50?.95f:1.f);
            ++LinkedWalks;
        }
        if(C.Person.IsValid())return;
        C.Person=Person;C.Speed=C.Incoming.Speed;C.Rate=C.Speed<50?.95f:1.f;
        C.Sign=Forward?-Link.ToSign:-Link.FromSign;
        C.SecondLeg=true;C.NextWalk=Time+.5;
        C.Path=nullptr;C.Incoming={};
    }else if(!C.Person.IsValid() && Time>=C.NextWalk){
        // A completed journey may supply another block, never an immediate U-turn.
        C.NextWalk=Time+1.;
        auto Nearby=[this](FVector P){
            if(!Rider.IsValid())return false;
            const FVector Relative=P-Rider->GetActorLocation();
            if(Relative.SizeSquared2D()<2200.*2200.)return true;
            if(Relative.SizeSquared2D()>8500.*8500.)return false;
            return (Relative.GetSafeNormal2D()|Rider->GetControlRotation().Vector())>-.15;
        };
        if(Nearby(C.Center))return;
        for(int I=0;I<Resting.Num();++I){
            const auto& T=Resting[I];
            if(T.Speed*24.<2*C.Half || T.Last==Site || !T.Person.IsValid() || Nearby(T.Person->GetActorLocation()))continue;
            if(T.Person->Tags.Remove(TEXT("LeavingTM")))++ToStreet;
            C.Person=T.Person;C.Speed=T.Speed;C.Rate=C.Speed<50?.95f:1.f;
            Resting.RemoveAtSwap(I);
            C.SecondLeg=false;C.Outbound=false;
            Sidewalk(C,Site);
            PedestrianPose(C.Person.Get(),true,C.Rate);
            break;
        }
    }
 }
 void Step(double Dt){
    Time+=Dt;
    if(Time>=NextDemand){
        Demand(Current.Get(),false);
        RecoverGridlock();ConnectTrips();NextScan=Time;
    }
    // Cache broad-phase candidates farther away. A 30 m buffer covers
    // both vehicles approaching at 12 m/s for 0.5 s plus lateral travel.
    // Player proximity, gate logic and final contact tests remain full rate.
    // A teleport into the corridor must restore the pawn collision before
    // the next regular scan, even while the player is changing vehicles.
    if(Time<NextScan && Entered>Woke){
        for(int I=0;I<Cars.Num();++I)if(Cars[I].Scalar && (!Rider.IsValid() ||
            FVector::DistSquared2D(Rider->GetActorLocation(),Hulls[I].P)<=39000.*39000.)){
            NextScan=Time;break;
        }
    }
    if(Time>=NextScan){
        NextScan=Time+.5;
        ++Scans;
        for(int I=0;I<Cars.Num();++I){
            auto& A=Cars[I];
            const double Radius=A.Distant?32000.:38000.;
            A.Distant=I!=Trip.Index && Rider.IsValid() && FVector::DistSquared2D(Rider->GetActorLocation(),Hulls[I].P)>Radius*Radius;
            // A remote service keeps its route coordinate and a logical footprint.
            // Refresh the event window before it can travel 7 m. The longest
            // protected exit is under 120 m. Restore the actor before docking.
            if(A.Rig && A.Car.IsValid()){
                const Road& Line=Roads[A.Route];
                const double Cut=A.Scalar?39000.:46000.;
                bool Sleep=A.Distant && A.Wait<=0. && A.Rig->Open==0. &&
                    FVector::DistSquared2D(Rider->GetActorLocation(),Hulls[I].P)>Cut*Cut;
                if(Sleep){
                    A.LocalGates.Reset();
                    // Services cannot overtake each other. Keep the index,
                    // not a stale distance, until the next candidate scan.
                    A.NextBus=-1;
                    double Closest=Line.Length();
                    for(int J=0;J<Cars.Num();++J)if(I!=J && Cars[J].Route==A.Route){
                        double Gap=Cars[J].D-A.D;
                        if(Gap<0.)Gap+=Line.Length();
                        if(Gap<Closest){Closest=Gap;A.NextBus=J;}
                    }
                    for(const Gate& G:Line.Gates){
                        const double Gap=Line.GapTo(G.Distance,A.D);
                        if(G.Station && Gap>=-1800. && Gap<9500.){Sleep=false;break;}
                        if(Gap>=-15000. && Gap<12000.)A.LocalGates.Add(G);
                    }
                }
                if(Sleep!=A.Scalar){
                    A.Scalar=Sleep;
                    if(Sleep)++Entered;
                    else{
                        ++Woke;
                        A.Car->SetActorLocationAndRotation(Hulls[I].P,Hulls[I].F.Rotation());
                        A.NextVisual=0.;
                    }
                    A.Car->SetActorEnableCollision(!Sleep);
                    A.Car->SetActorHiddenInGame(Sleep);
                }
            }
            A.Neighbours.Reset();
            for(int J=0;J<Hulls.Num();++J)if(I!=J &&
               (!A.Distant || FVector::DistSquared2D(Hulls[I].P,Hulls[J].P)<9000.*9000.))A.Neighbours.Add(J);
        }
    }
    PlatformTick(Dt);
    for(auto& C:Sites){C.Occupied=C.Walking;C.Bus=false;C.OldestWait=0;C.Sensor={};C.Front=1.e9;C.Arriving=0;}
    for(auto& A:Cars){
        for(const auto& G:A.Events(Roads[A.Route]))if(!G.Station){
            auto& C=Sites[G.Site];
            double Gap=Roads[A.Route].GapTo(G.Distance,A.D);
            // Once the front has passed the stop line, keep the walk closed
            // until the rear clears the stripes, even during all-red.
            if(Gap<A.Half+G.Before-.01 && Gap>-A.Half-G.After)C.Occupied=true;
            if(FMath::Abs(Gap)<A.Half+150 && C.Walking){
                if(OccupancyFaults<5) UE_LOG(LogTemp,Warning,TEXT("Crossing overlap t=%.2f site=%d route=%d gap=%.1f"),Time,G.Site,A.Route,Gap);
                ++OccupancyFaults;
            }
            if(!G.ExitOnly){
                auto& S=C.Sensor;
                const double Line=Gap-A.Half-G.Before;
                // Count a crossing only on actual forward motion. A stop
                // exactly on the paint does not consume a turn.
                if(Line<-.01 && Line+A.LastAdvance>=-.01 && A.LastAdvance>0.){
                    ++S.passed;
                    A.WaveUntil=Time+18.;
                }
                if(Line>=-.01 && Line<5500.){
                    if(A.Rig)++S.buses;else if(A.Bike)++S.bikes;else ++S.cars;
                    S.wait=C.OldestWait=FMath::Max(C.OldestWait,A.Stopped);
                    if(Line<C.Front){
                        C.Front=Line;
                        S.blocked=Line<1200. && A.Headroom>0. && A.Headroom<=Gap+G.After+225.+A.Half;
                    }
                }
                // Advance notice from vehicles discharged upstream, using
                // route distance rather than a timer tied to one street.
                if(A.WaveUntil>Time && A.V>200. && Line>0. && Line<=8.*A.V){
                    ++C.Arriving;
                    const double Eta=Line/A.V;
                    if(S.eta<0. || Eta<S.eta)S.eta=Eta;
                }
            }
            // A bus waiting at red still needs priority on its next green.
            if(A.Route==6 && Gap>0 && Gap<6800)C.Bus=true;
        }
    }
    for(auto& Ctrl:Controls){
        SignalDemand Traffic{};
        double OldestWait=0.;
        bool Request=false,Occupied=false,Priority=false,Waiting=false;
        for(int I:Ctrl.Members){
            const auto& C=Sites[I];
            auto& Lane=Traffic.axis[C.Axis];
            const auto& S=C.Sensor;
            if(S.Count())Lane.blocked=Lane.Count()?Lane.blocked && S.blocked:S.blocked;
            Lane.cars+=S.cars;Lane.bikes+=S.bikes;Lane.buses+=S.buses;
            Lane.wait=FMath::Max(Lane.wait,S.wait);Lane.passed+=S.passed;
            if(C.Arriving>=2 && (Lane.eta<0. || S.eta<Lane.eta))Lane.eta=S.eta;
            Request|=C.Person.IsValid() && C.SideTrip<=0 && Time>=C.NextWalk && !C.Walking;
            OldestWait=FMath::Max(OldestWait,C.OldestWait);
            Occupied|=C.Occupied;
            Waiting|=C.Bus;
            Priority|=C.Bus && C.Axis==Ctrl.Clock.active;
        }
        // Only reopen an occupied axis if it needs to clear a stopped
        // vehicle. A long bus making steady progress needs no extra green.
        if(Ctrl.Clock.phase==Phase::Clear && Occupied && Ctrl.Clock.elapsed>6.){
            int Drain=-1;
            bool Mixed=false,NeedsDrain=false;
            for(int I:Ctrl.Members)if(Sites[I].Occupied){
                if(Sites[I].Walking || (Drain!=-1 && Sites[I].Axis!=Drain))Mixed=true;
                Drain=Sites[I].Axis;
            }
            for(int I:Ctrl.Members)NeedsDrain|=Sites[I].Axis==Drain && Sites[I].OldestWait>2.;
            if(!Mixed && Drain>=0 && NeedsDrain && !Traffic.axis[Drain].blocked && OldestWait<20.){
                Ctrl.Clock.active=Drain;
                Ctrl.Clock.Change(Phase::Green);
            }
        }
        const bool WasGreen=Ctrl.Clock.phase==Phase::Green;
        const double Elapsed=Ctrl.Clock.elapsed;
        if(WasGreen && Ctrl.Clock.active>=0)
            Ctrl.PeakQueue=FMath::Max(Ctrl.PeakQueue,Traffic.axis[Ctrl.Clock.active].Count());
        Ctrl.Clock.Step(Dt,Request,Occupied,Priority,Waiting && !Priority,OldestWait,&Traffic);
        if(WasGreen && Ctrl.Clock.phase==Phase::Amber){
            if(FParse::Param(FCommandLine::Get(),TEXT("RecorridoLocal"))){
                UE_LOG(LogTemp,Display,TEXT("Ciudad32 green control=%d axis=%d duration=%.2f peak=%d passed=%d"),
                    int(&Ctrl-Controls.GetData()),Ctrl.Clock.active,Elapsed+Dt,Ctrl.PeakQueue,Ctrl.Clock.served);
            }
            Ctrl.PeakQueue=0;
        }
        int MovingAxis=-1;
        for(int I:Ctrl.Members){
            auto& C=Sites[I];
            C.Logic=Ctrl.Clock;
            if((C.Logic.phase==Phase::Green || C.Logic.phase==Phase::Amber) && C.Axis!=C.Logic.active)C.Logic.phase=Phase::Clear;
            if(C.Logic.phase==Phase::Green || C.Logic.phase==Phase::Amber){
                if(MovingAxis!=-1 && MovingAxis!=C.Axis)++Conflicts;
                MovingAxis=C.Axis;
            }
        }
    }
    for(auto& C:Sites){
        const int Site=int(&C-Sites.GetData());
        FootpathTick(C,Site,Dt);
        if(!C.Person.IsValid())continue;
        if(C.SideTrip>0){
            C.SideTrip=FMath::Max(0.,C.SideTrip-C.Speed*Dt);
            double S=C.Outbound?C.Leg-C.SideTrip:C.SideTrip;
            FVector F=-C.Sign*C.Across;
            FVector T=C.Side*FVector(F.Y,-F.X,0.);
            double Along=FMath::Max(0.,S-120.);
            double Depth=FMath::Lerp(FMath::Min(S,120.),C.Depth,FMath::Clamp((Along-290.)/160.,0.,1.));
            // Bend toward the inside of the sidewalk, then rejoin the path.
            const FVector Curb=C.Center+F*C.Half;
            for(const FVector& Post:C.Posts){
                const FVector Relative=Post-Curb;
                const double Ahead=Relative|T,Inward=Relative|F;
                if(Ahead<0 || Inward< -36. || Inward>Depth+64.)continue;
                const double Separation=FMath::Abs(Ahead-Along);
                if(Separation>=170.)continue;
                const double Weight=1.-FMath::SmoothStep(58.,170.,Separation);
                Depth=FMath::Max(Depth,(Inward+75.)*Weight*FMath::Clamp(S/120.,0.,1.));
            }
            FVector P=Curb+F*Depth+T*Along;
            if(Time>=Report && FParse::Param(FCommandLine::Get(),TEXT("RecorridoLocal"))){
                for(const FVector& Pole:C.Posts)if(FVector::Dist2D(Pole,P)<58.)
                    UE_LOG(LogTemp,Warning,TEXT("Ciudad24 sidewalk clearance site=%d"),int(&C-Sites.GetData()));
            }
            P.Z+=16.*FMath::Min(1.,S/120.);
            FVector Dir=(S<120.?F:T)*(C.Outbound?1.:-1.);
            C.Person->SetActorLocationAndRotation(P,Dir.Rotation()+FRotator(0,-90,0));
            if(C.SideTrip==0){
                PedestrianPose(C.Person.Get(),false,C.Rate);
                if(C.Outbound){
                    Resting.Add({C.Person,C.Speed,Site});
                    C.Person.Reset();C.Outbound=false;C.NextWalk=Time+2.;
                    ++Arrivals;
                }
            }
            continue;
        }
        if(!C.Walking && C.Logic.CanStartWalk() && Time>=C.NextWalk){
            C.Walking=true; C.Progress=0;
            if(C.Person.IsValid())PedestrianPose(C.Person.Get(),true,C.Rate);
        }
        if(C.Walking){
            C.Progress=FMath::Min(2*C.Half,C.Progress+Dt*C.Speed);
            if(C.Person.IsValid()){
                const FVector Dir=C.Sign*C.Across;
                C.Person->SetActorLocationAndRotation(C.Center+Dir*(C.Progress-C.Half),Dir.Rotation()+FRotator(0.,-90.,0.));
            }
            if(C.Progress>=2*C.Half){
                ++Walks;C.Walking=false;
                const bool Continues=ContinueWalk(C,Site);
                C.Sign*=-1;
                if(!Continues){
                    C.Outbound=true;
                    Sidewalk(C,Site);
                }
                if(C.Rate<1)UE_LOG(LogTemp,Display,TEXT("Ciudad21 cane reached sidewalk speed=%.1f"),C.Speed);
            }
        }
    }
    for(auto& L:Lamps)L.Display(Sites[L.Site].Logic);
    PlanPassing();
    for(auto& A:Cars){
        if(!A.Car.IsValid())continue;
        auto& R=Roads[A.Route];
        double Limit=R.Length(),Leader=R.Length();
        A.LaunchSpeed=0.;
        if(A.Scalar && Cars.IsValidIndex(A.NextBus)){
            const auto& Bus=Cars[A.NextBus];
            double Gap=Bus.D-A.D;if(Gap<0.)Gap+=R.Length();
            Leader=Gap-Bus.Half-A.Half;
        }else for(const auto& B:Cars)if(&A!=&B && A.Route==B.Route && A.Passing!=int(&B-Cars.GetData())){
            double Gap=B.D-A.D;if(Gap<0)Gap+=R.Length();
            const double Clearance=Gap-B.Half-A.Half;
            if(Clearance<Leader){Leader=Clearance;A.LaunchSpeed=B.V;}
        }
        const int Index=int(&A-Cars.GetData());
        const auto& Self=Hulls[Index];
        for(int J:A.Neighbours){
            if(Cars[J].Route==A.Route)continue;
            const auto& Other=Hulls[J];
            const FVector Delta=Other.P-Self.P;
            if(Delta.SizeSquared2D()>36000000. || FMath::Abs(Delta.Z)>220.)continue;
            const double Along=Delta|Self.F;
            if(Along>Self.L+Other.L-10. && (Other.F|Self.F)>.85 && FMath::Abs(Delta|Self.Right())<Self.W+Other.W+8.)
            {
                // A tangent across a bend can point at an unrelated lane.
                const double Gap=Along-Self.L-Other.L;
                for(double S=FMath::Max(0.,Gap);S<=Along+Self.L+Other.L;S+=50.){
                    if(A.BodyAt(R,A.D+S).Touches(Other)){
                        if(Gap<Leader){Leader=Gap;A.LaunchSpeed=Cars[J].V;}break;
                    }
                }
            }
        }
        Limit=FMath::Min(Limit,Leader-125.);
        if(Rider.IsValid() && Trip.Index<0){
            const FVector Offset=Rider->GetActorLocation()-R.At(A.D);
            if(Offset.SizeSquared2D()<36000000. && FMath::Abs(Offset.Z)<300.){
                const FVector Forward=(R.At(A.D+100)-R.At(A.D-100)).GetSafeNormal2D();
                const double Along=Offset|Forward;
                const double Across=FMath::Abs(Offset.X*Forward.Y-Offset.Y*Forward.X);
                if(Along>0 && Across<(A.Bike?120.:A.Route==6?225.:185.))
                    Limit=FMath::Min(Limit,Along-A.Half-165.);
            }
        }
        A.Approach=false;
        for(const auto& G:A.Events(R)){
            double Gap=Roads[A.Route].GapTo(G.Distance,A.D);if(Gap<-A.Half-500)Gap+=R.Length();
            if(G.ExitOnly || Gap>6500.+G.Before-470.)continue;
            if(G.Station){
                if(G.Site==A.LastStation || Gap<0)continue;
                if(Gap<3 && A.V<25){A.Wait=8.;A.LastStation=G.Site;++Stops;PrepareStop(A,G);}
                Limit=FMath::Min(Limit,Gap);continue;
            }
            double ToLine=Gap-G.Before-A.Half;
            if(ToLine<-.01)continue;
            auto& J=Sites[G.Site].Logic;
            if(J.phase==Phase::Amber && ToLine<A.V*A.V/800.)continue;
            if(!J.CanEnter(Sites[G.Site].Axis,Leader>Gap+G.After+225.+A.Half)){
                // Keep extra space during the pedestrian phase. Roll up to the
                // painted bar only after the last walker has reached the curb.
                const bool Walk=J.phase==Phase::Walk || J.phase==Phase::FinishWalk;
                Limit=FMath::Min(Limit,FMath::Max(0.,ToLine-(Walk?320.:0.)));
                if(ToLine<1600.)A.Approach=true;
            }
        }
        A.Headroom=Leader;
        A.FreeRun=A.Wait>0?0.:Limit;
        if(A.Wait>0){
            const bool Holding=Trip.Requested && Trip.Index==Index && A.Rig && A.Rig->Open>.99 &&
                (Trip.ExitStart>=0. || (A.Wait<=4.55 && !A.Rig->Boarding) || A.Wait<=1.55);
            if(!Holding)A.Wait-=Dt;
        }
    }
    // Protect the turn between crossings 32 and 33. The crossing streets
    // (7/8/26) share lanes, with a separate controller at their far end.
    // Reserve the box up to the rear bumper, including the return trip.
    const FVector BoxCenter=(Sites[32].Center+Sites[33].Center)*.5;
    auto Axis=[](int Route){return Route==6 || Route==9 || Route==10 ? 1 :
        Route==7 || Route==8 || Route==26 ? 2 : 0;};
    int InBox=0;
    for(int I=0;I<Cars.Num();++I){
        const auto& H=Hulls[I];
        if(FVector::Dist2D(H.P,BoxCenter)<H.L+1300.)InBox|=Axis(Cars[I].Route);
    }
    for(int I=0;I<Cars.Num();++I){
        auto& Car=Cars[I];
        const int Direction=Axis(Car.Route);
        if(!Direction || Car.FreeRun<=0)continue;
        const auto& H=Hulls[I];
        const FVector Delta=BoxCenter-H.P;
        const double Entry=Delta.Size2D()-H.L-1300.;
        if(Entry<0. || Entry>2400. || (Delta|H.F)<0.)continue;
        if(InBox & (3-Direction)){
            Car.FreeRun=FMath::Min(Car.FreeRun,FMath::Max(0.,Entry-80.));
        }else if(Entry<=Car.V*Dt+10.)InBox|=Direction;
    }
    // On the two tight folds of trunk 6 the rear swings into the opposing
    // lane. These limits include the swept ends of both 18 m buses (cm
    // along Network.csv). Hold the return approach before zebra 6.
    struct Bend { double Entry[2],Exit[2]; };
    static constexpr Bend Bends[]={
        {{466100.,850440.},{469300.,854000.}},
        {{213200.,850440.},{218200.,854550.}},
        {{791000.,35200.},{794600.,38600.}}
    };
    for(const Bend& Turn:Bends){
        int Taken=0;
        for(const auto& A:Cars)if(A.Route==6){
            for(int K=0;K<2;++K)if(A.D>Turn.Entry[K] && A.D<Turn.Exit[K])Taken|=1<<K;
        }
        for(auto& A:Cars)if(A.Route==6 && A.FreeRun>0.){
            for(int K=0;K<2;++K){
                const double ToEntry=Turn.Entry[K]-A.D;
                if(ToEntry<0. || ToEntry>3000.)continue;
                const bool ExitFree=A.Headroom>Turn.Exit[K]-A.D+125.;
                if((Taken & (1<<(1-K))) || !ExitFree){
                    A.FreeRun=FMath::Min(A.FreeRun,ToEntry);
                }else if(ToEntry<=A.V*Dt+1.)Taken|=1<<K;
            }
        }
    }
    // Route 10 intersects the exit of the first bend. Queue before the
    // stripes, even if the bus is already clear of the opposing bus lane.
    bool BusInside=false,CarInside=false;
    for(const auto& A:Cars){
        BusInside|=A.Route==6 && A.D>850440. && A.D<854550.;
        CarInside|=A.Route==10 && A.D>52000. && A.D<53650.;
    }
    for(auto& A:Cars){
        if((A.Route!=6 && A.Route!=10) || A.FreeRun<=0.)continue;
        const bool Bus=A.Route==6;
        const double Entry=(Bus?850440.:52000.)-A.D;
        if(Entry<0 || Entry>3000.)continue;
        if((Bus?CarInside:BusInside) || A.Headroom<(Bus?854550.:53650.)-A.D+125.)
            A.FreeRun=FMath::Min(A.FreeRun,Entry);
        else if(Entry<=A.V*Dt+1.){
            if(Bus)BusInside=true;
            else CarInside=true;
        }
    }
    // The opposing turns occupy the same pavement even with a green light.
    // Reserve both swept envelopes before either driver reaches the bend.
    // At 16 both directions of trunk 6 overlap each other AND route 2.
    // Stop the returning bus before its zebra. The road wraps at 924800 cm.
    // A vehicle waiting outside the box cannot reserve the inside by prediction.
    struct Approach { int Route; double Entry,Exit; };
    static constexpr Approach Corner16[]={
        {6,918200.,929100.}, {6,393100.,400800.}, {2,125300.,131400.}
    };
    bool Crossing16=false;
    for(const auto& A:Cars)for(const auto& Arm:Corner16)if(A.Route==Arm.Route){
        const double Offset=Roads[A.Route].GapTo(A.D,Arm.Entry);
        if(Offset>0. && Offset<Arm.Exit-Arm.Entry)Crossing16=true;
    }
    for(auto& A:Cars)for(const auto& Arm:Corner16)if(A.Route==Arm.Route && A.FreeRun>0.){
        const double Gap=Arm.Entry-A.D;
        if(Gap<0. || Gap>3200.)continue;
        if(Crossing16 || A.Headroom<Arm.Exit-A.D+125.)A.FreeRun=FMath::Min(A.FreeRun,Gap);
        else if(Gap<=A.V*Dt+1.)Crossing16=true;
    }
    struct Merge {int Route[2];double Entry[2],Exit[2];};
    static constexpr Merge Merges[]={
        {{6,2},{339400.,69500.},{345200.,77200.}},
        {{6,2},{361800.,93100.},{364800.,97000.}},
        {{6,10},{220700.,60200.},{224300.,63800.}},
        {{6,10},{225800.,64700.},{228300.,68300.}},
        {{18,19},{21100.,25200.},{22600.,26750.}},
        {{21,22},{18200.,27500.},{21600.,30500.}}
    };
    for(const auto& M:Merges){
        int Taken=0;
        for(const auto& A:Cars)for(int K=0;K<2;++K)if(A.Route==M.Route[K]){
            const double D=A.D<M.Entry[K]-4000.?A.D+Roads[A.Route].Length():A.D;
            if(D>M.Entry[K] && D<M.Exit[K])Taken|=1<<K;
        }
        for(auto& A:Cars)for(int K=0;K<2;++K)if(A.Route==M.Route[K] && A.FreeRun>0.){
            const double Remaining=M.Entry[K]-A.D;
            if(Remaining<0. || Remaining>3000.)continue;
            if((Taken & (1<<(1-K))) || A.Headroom<M.Exit[K]-A.D+125.)
                A.FreeRun=FMath::Min(A.FreeRun,Remaining);
            else if(Remaining<=A.V*Dt+1.)Taken|=1<<K;
        }
    }
    // Single-track U turns: the outbound leg retraces the inbound lane.
    for(int Lane:{23,29}){
        const double Entry=Lane==23?38600.:57100.,Exit=Lane==23?50400.:82300.;
        bool Taken=false;
        for(const auto& A:Cars)if(A.Route==Lane && A.D>Entry && A.D<Exit)Taken=true;
        for(auto& A:Cars)if(A.Route==Lane && A.D<=Entry && A.FreeRun>0.){
            if(Taken)A.FreeRun=FMath::Min(A.FreeRun,Entry-A.D);
            else if(Entry-A.D<=A.V*Dt+1.)Taken=true;
        }
    }
    // The loop around 102 straddles the end of the file. Only one
    // turning vehicle may be between the two approaches to this zebra.
    bool AroundCorner=false;
    for(const auto& A:Cars)if(A.Route==29 && (A.D>112450. || A.D<6100.))AroundCorner=true;
    for(auto& A:Cars)if(A.Route==29 && A.D>109000. && A.D<=112450. && A.FreeRun>0.){
        const double Gap=112450.-A.D;
        if(AroundCorner)A.FreeRun=FMath::Min(A.FreeRun,Gap);
        else if(Gap<=A.V*Dt+1.)AroundCorner=true;
    }
    PathsAhead.SetNum(Cars.Num());
    auto PreparePath=[this](int I)->const LookAhead&{
        const auto& Car=Cars[I];
        auto& Path=PathsAhead[I];
        if(Path.From!=Car.D){
            Path.From=Car.D;
            Path.Samples.Reset();
            const double Horizon=Path.Horizon=Car.Rig?3200.:1650.;
            for(double S=0;S<Horizon;){
                S=FMath::Min(Horizon,S+70.);
                Path.Samples.Add(Car.BodyAt(Roads[Car.Route],Car.D+S));
            }
        }
        return Path;
    };
    // Test the whole reverse manoeuvre, then recheck each step against moving actors.
    auto CanReverse=[&](int I,double D){
        const auto& A=Cars[I];
        const auto& R=Roads[A.Route];
        const auto Candidate=BoundsAt(R,D,A.Half,A.Bike);
        if(Rider.IsValid() && FVector::Dist2D(Rider->GetActorLocation(),Candidate.P)<=A.Half+200.)return false;
        for(const auto& G:R.Gates)if(!G.Station && FMath::Abs(R.GapTo(G.Distance,D))<A.Half+235.)return false;
        for(int J=0;J<Hulls.Num();++J)if(J!=I && Candidate.Touches(Hulls[J]))return false;
        return true;
    };
    auto Escape=[&](int I,int J){
        const auto& A=Cars[I];
        const auto& R=Roads[A.Route];
        const auto& Path=PreparePath(J);
        const double MaxBack=A.Rig?780.:420.;
        for(double Back=10.;Back<=MaxBack;Back+=10.){
            const double D=FMath::Fmod(A.D-Back+R.Length(),R.Length());
            if(!CanReverse(I,D))break;
            // Leave an extra metre beyond the swept corridor.
            if(Back>=120. && Path.DistanceTo(BoundsAt(R,D+100.,A.Half,A.Bike))>=1.e6 &&
               Path.DistanceTo(BoundsAt(R,D,A.Half,A.Bike))>=1.e6)return Back;
        }
        return 0.;
    };
    // A -> B -> C -> A is possible where a turn crosses two queues.
    // Give the vehicle behind the reversing driver the first chance to clear.
    for(int I=0;I<Cars.Num();++I){
        auto& A=Cars[I];
        const int J=A.BlockedBy;
        if(!Cars.IsValidIndex(J) || J==I)continue;
        const int K=Cars[J].BlockedBy;
        if(!Cars.IsValidIndex(K) || K==I || K==J || Cars[K].BlockedBy!=I)continue;
        auto Ready=[&](const Driver& B){
            return B.Still>=3. && B.Wait<=0. && B.Passing<0 && B.YieldTo<0 &&
                   B.Retreat<=0. && Time>=B.RetryAt;
        };
        if(!Ready(A) || !Ready(Cars[J]) || !Ready(Cars[K]))continue;
        const double Back=Escape(I,K);
        if(Back<=0.)continue;
        A.Retreat=Back;A.YieldTo=K;A.PassStart=Cars[K].D;
        A.GiveWayUntil=Time+12.;
        A.RetryAt=Cars[J].RetryAt=Cars[K].RetryAt=A.GiveWayUntil;
        UE_LOG(LogTemp,Display,TEXT("Ciudad29 cycle t=%.1f yield=%d pass=%d reverseCm=%.0f"),Time,I,K,Back);
    }
    for(int I=0;I<Cars.Num();++I){
        auto& A=Cars[I];
        const int J=A.BlockedBy;
        if(J<=I || !Cars.IsValidIndex(J))continue;
        auto& B=Cars[J];
        if(A.Passing>=0 || B.Passing>=0 || B.BlockedBy!=I || FMath::Min(A.Still,B.Still)<3. || A.Wait>0 || B.Wait>0 ||
           A.Retreat>0 || B.Retreat>0 || Time<FMath::Max(A.RetryAt,B.RetryAt))continue;
        const double Left=Escape(I,J),Right=Escape(J,I);
        A.RetryAt=B.RetryAt=Time+4.;
        if(!Left && !Right)continue;
        const bool First=Left && (!Right || Left<Right);
        auto& Yielding=First?A:B;
        Yielding.Retreat=First?Left:Right;
        Yielding.YieldTo=First?J:I;
        Yielding.PassStart=Cars[Yielding.YieldTo].D;
        Yielding.GiveWayUntil=Time+20.;
        A.RetryAt=B.RetryAt=Yielding.GiveWayUntil;
        UE_LOG(LogTemp,Display,TEXT("Ciudad26 t=%.1f yield=%d pass=%d reverseCm=%.0f"),Time,First?I:J,Yielding.YieldTo,Yielding.Retreat);
    }
    // Reserve the swept path through crossings, including folds of the same route.
    for(auto& A:Cars){
        if(!A.Car.IsValid())continue;
        const int Index=int(&A-Cars.GetData());
        auto& R=Roads[A.Route];
        double Limit=A.FreeRun,Leader=A.Headroom;
        const auto& Self=Hulls[Index];
        int Yield=-1;
        for(int J:A.Neighbours){
            if(Limit<=0.)break;
            const auto& B=Cars[J];
            if(!B.Car.IsValid())continue;
            if(A.Route==B.Route && FMath::Abs(R.GapTo(B.D,A.D))<4000.)continue;
            const auto& Other=Hulls[J];
            // Cross traffic beyond the box must not reserve the current lane.
            if(Axis(A.Route)+Axis(B.Route)==3 && InBox==Axis(A.Route) &&
               FVector::Dist2D(Self.P,BoxCenter)<Self.L+1400. &&
               FVector::Dist2D(Other.P,BoxCenter)>=Other.L+1300.)continue;
            if(FVector::DistSquared2D(Self.P,Other.P)>FMath::Square(Self.L+Other.L+3800.))continue;
            // Never block a vehicle already clearing our lane.
            if(PreparePath(J).DistanceTo(Self)<1.e6)continue;
            const double Clear=PreparePath(Index).DistanceTo(Other);
            if(Clear<1.e6){Limit=FMath::Min(Limit,FMath::Max(0.,Clear-150.));Yield=J;continue;}
            // A stopped vehicle cannot claim the space beyond its stopped leader.
            // Actual body clearance is always checked above and before advancing.
            if((B.Headroom<=130. && B.Still>1.) || (B.FreeRun<100. && B.Still>2.) || B.GiveWayUntil>Time)continue;
            if((Other.F|Self.F)>.85 && ((Other.P-Self.P)|Self.F)<0. &&
               FMath::Abs((Other.P-Self.P)|Self.Right())<Self.W+Other.W+8.)continue;
            // A stalled bus may be waiting for this very queue to clear its nose.
            // Release the future claim only. Current and swept body checks still apply.
            if(B.Rig && !A.Rig && B.Still>3. && Cars.IsValidIndex(B.BlockedBy) &&
               Cars[B.BlockedBy].Route==A.Route && ((Self.P-Other.P)|Other.F)>0.)continue;
            // Keep a clear corridor for the longer vehicle even when it is waiting at a light.
            if(A.Rig.IsValid()!=B.Rig.IsValid()){
                if(A.Rig.IsValid())continue;
            }else if(B.FreeRun<1. || (A.FreeRun>=1. && Index<J))continue;
            for(double S=0;S<FMath::Min(Limit,850.);){
                S=FMath::Min(S+70.,Limit);
                if(PreparePath(J).DistanceTo(A.BodyAt(R,A.D+S))<1.e6){
                    Limit=FMath::Max(0.,S-150.);Yield=J;break;
                }
            }
        }
        double Goal=FMath::Min(A.Desired,FMath::Sqrt(500.*FMath::Max(0.,Limit)));
        if(Leader<7500){
            // At low speed react to a moving leader. The 125 cm clearance,
            // stop line, braking curve and swept-body checks still apply.
            const double Launch=(!A.Rig && !A.Approach && Leader<1400.) ?
                FMath::Min(A.LaunchSpeed,300.)*.45*FMath::Clamp(1.-A.V/400.,0.,1.):0.;
            Goal=FMath::Min(Goal,FMath::Max(0.,(Leader-125.)/A.Headway+Launch));
        }

        if(!R.SpeedLimit.IsEmpty())Goal=FMath::Min(Goal,R.SpeedLimit[FMath::FloorToInt(A.D/100.)%R.SpeedLimit.Num()]);
        if(A.Passing>=0)Goal=FMath::Min(Goal,700.);
        if(A.Approach)Goal=FMath::Min(Goal,150.+.2*FMath::Max(Limit,0.));
        A.V+=FMath::Clamp(Goal-A.V,-400.*Dt,185.*Dt);
        double Advance=FMath::Clamp(A.V*Dt,0.,FMath::Max(0.,Limit));
        if(Limit<=0.)A.V=0;
        const FVector PrevForward=Hulls[Index].F;
        int Blocker=Yield;
        if(A.Retreat<=0 && Cars.IsValidIndex(A.YieldTo)){
            const auto& B=Cars[A.YieldTo];
            if(Time>=A.GiveWayUntil || Roads[B.Route].GapTo(B.D,A.PassStart)>B.Half*2.+A.Half+250.){
                A.YieldTo=-1;A.GiveWayUntil=0;
            }
        }
        if(A.GiveWayUntil>Time){A.V=0;Advance=0;}
        if(A.Retreat>0){
            A.V=0;Advance=0;
            const double Back=FMath::Min(95.*Dt,A.Retreat);
            const double Next=FMath::Fmod(A.D-Back+R.Length(),R.Length());
            if(CanReverse(Index,Next)){
                Advance=-Back;A.D=Next;Hulls[Index]=BoundsAt(R,Next,A.Half,A.Bike);A.Retreat-=Back;A.Still=0;
            }else A.Retreat=0;
        }
        if(Advance>0){
            const double Next=FMath::Fmod(A.D+Advance,R.Length());
            const auto Candidate=A.BodyAt(R,Next);
            if(A.Passing>=0 && Rider.IsValid() && Trip.Index<0 &&
               FVector::Dist2D(Rider->GetActorLocation(),Candidate.P)<A.Half+170.){Advance=0.;A.V=0.;}
            // Check every step. The 90 m candidate window includes a
            // 30 m motion buffer and is rebuilt on any fleet relocation.
            const int Count=A.Scalar?A.Neighbours.Num():Hulls.Num();
            for(int K=0;K<Count;++K){
                const int J=A.Scalar?A.Neighbours[K]:K;
                if(J==Index || !Candidate.Touches(Hulls[J]))continue;
                Blocker=J;Advance=0;A.V=0;break;
            }
            if(Advance>0){A.D=Next;Hulls[Index]=Candidate;Distance+=Advance;}
        }
        A.LastAdvance=Advance;
        A.BlockedBy=Advance>.01?-1:Blocker;
        A.Still=Advance>.01 || A.Wait>0.?0.:A.Still+Dt;
        // Independent of yield/retry state. Include time spent at open doors.
        const double PreviousStop=A.Stopped;
        A.Stopped=FMath::Abs(Advance)>.01 ? 0. : A.Stopped+Dt;
        MaxStill=FMath::Max(MaxStill,A.Stopped);
        if(A.Rig)BusMax=FMath::Max(BusMax,A.Stopped);
        if(PreviousStop<=60. && A.Stopped>60.){
            ++OverMinute;
            UE_LOG(LogTemp,Display,TEXT("Ciudad29 timeout t=%.2f id=%d route=%d d=%.0f blocker=%d leader=%.1f limit=%.1f"),Time,Index,A.Route,A.D,A.BlockedBy,Leader,Limit);
        }
        if(Time>=Report && A.Still>15. && FParse::Param(FCommandLine::Get(),TEXT("RecorridoLocal"))){
            int Signal=-1;double Near=1.e8;
            for(auto& G:R.Gates)if(!G.Station && FMath::Abs(R.GapTo(G.Distance,A.D))<Near){
                Near=FMath::Abs(R.GapTo(G.Distance,A.D));Signal=G.Site;
            }
            UE_LOG(LogTemp,Display,TEXT("Cola t=%.0f id=%d route=%d d=%.0f still=%.0f blocker=%d leader=%.0f limit=%.0f light=%d phase=%d"),Time,Index,A.Route,A.D,A.Still,Blocker,Leader,Limit,Signal,Signal<0?-1:int(Sites[Signal].Logic.phase));
        }
        // Keep right-of-way and collision checks at full frequency.
        if(!A.Rig && Advance!=0.){
            const FVector F=Hulls[Index].F;
            const double Turn=FMath::RadiansToDegrees(FMath::Atan2(PrevForward.X*F.Y-PrevForward.Y*F.X,PrevForward|F));
            MaxYaw=FMath::Max(MaxYaw,FMath::Abs(Turn));
            if(A.Bike)A.Bank=FMath::FInterpTo(A.Bank,FMath::Clamp(Turn/Dt*A.V/1900.,-14.,14.),Dt,6.);
        }else if(A.Bike)A.Bank=FMath::FInterpTo(A.Bank,0.,Dt,6.);
        A.VisualTravel+=FMath::Abs(Advance);
        if(A.Scalar){++ScalarSteps;continue;}
        const double Range=Rider.IsValid()?FVector::DistSquared2D(Rider->GetActorLocation(),Hulls[Index].P):0.;
        const double Interval=Range>65000.*65000. ? .2 : Range>35000.*35000. ? .1 : 0.;
        if(Interval>0. && Time<A.NextVisual && A.Wait<=0. && (!A.Rig || A.Rig->Open==0.))continue;
        A.NextVisual=Time+Interval;
        FVector P=Hulls[Index].P;
        FRotator Rot=Hulls[Index].F.Rotation();
        if(A.Bike)Rot.Roll=A.Bank;
        if(A.Rig){
            A.Rig->Animate(R,A.D,A.VisualTravel,A.Wait,Rot);
            if(A.Wait>0.){A.Rig->PlatformDoors(A.Car.Get());Exchange(A);}
            if(A.Rig->Open>0.001 && Advance>0.001)UE_LOG(LogTemp,Error,TEXT("Ciudad20 moving with open doors"));
        }
        A.VisualTravel=0;
        A.Car->SetActorLocationAndRotation(P,Rot);
        if(A.Rig)A.Car->GetRootComponent()->ComponentVelocity=Rot.Vector()*(Advance/Dt);
    }
    if(Time>=Report){
        UE_LOG(LogTemp,Display,TEXT("Ciudad19 seconds=%.1f green=%d walking=%d completed=%d stops=%d metres=%.1f"),Time,
          Sites.FilterByPredicate([](const Crossing& C){return C.Logic.phase==Phase::Green;}).Num(),
          Sites.FilterByPredicate([](const Crossing& C){return C.Walking;}).Num(),Walks,Stops,Distance/100.);
        UE_LOG(LogTemp,Display,TEXT("Ciudad19 audit conflictSamples=%d walkingVehicleSamples=%d"),Conflicts,OccupancyFaults);
        UE_LOG(LogTemp,Display,TEXT("Ciudad20 boarded=%d alighted=%d"),Boarded,Alighted);
        UE_LOG(LogTemp,Display,TEXT("Ciudad28 hour=%.2f drivers=%d bikes=%d yawMax=%.3f linked=%d arrivals=%d"),Hour,Cars.Num(),Pilots,MaxYaw,LinkedWalks,Arrivals);
        UE_LOG(LogTemp,Display,TEXT("Ciudad29 maxStill=%.3f busMax=%.3f over60=%d"),MaxStill,BusMax,OverMinute);
        UE_LOG(LogTemp,Display,TEXT("Ciudad31 connections=%d streetBoarded=%d continued=%d"),Connections,FromStreet,ToStreet);
        UE_LOG(LogTemp,Display,TEXT("Ciudad30 sleeping=%d entered=%d woke=%d steps=%lld"),Cars.FilterByPredicate([](const Driver& A){return A.Scalar;}).Num(),Entered,Woke,ScalarSteps);
        UE_LOG(LogTemp,Display,TEXT("Ciudad29 hybrid=%d scans=%d"),Cars.FilterByPredicate([](const Driver& A){return A.Distant;}).Num(),Scans);
        Report+=5;
    }
 }
 void Tick(UWorld* W,ELevelTick TickType,float Delta){
    if(!W || !W->IsGameWorld() || !W->HasBegunPlay() || W->IsPaused())return;
    const bool Playing=W->GetMapName().EndsWith(TEXT("Bogota_Repartos20"));
    if(!Playing && !W->GetMapName().EndsWith(TEXT("Bogota_Cruces_Revision19")))return;
    Delivery=Playing;
    auto* PC=W->GetFirstPlayerController();
    Rider=Playing && PC ? PC->GetPawn() : nullptr;
    if(Current.Get()!=W){Current=W;Init(W);}
    if(Sites.IsEmpty())return;
    if(!Playing)Preview(W);
    else if(Time>=Report)UE_LOG(LogTemp,Display,TEXT("Repartos20 jugador=%s camara=%s"),*GetNameSafe(Rider.Get()),*GetNameSafe(PC?PC->GetViewTarget():nullptr));
    if(Playing && FParse::Param(FCommandLine::Get(),TEXT("Ciudad21QA")) && Shot<7){
        const double At[]={4.,59.,89.,104.,110.,115.,120.};
        AActor* Subject=Sites[6].Person.Get();
        if(Shot==0)for(const auto& A:Cars)if(A.Bike){Subject=A.Car.Get();break;}
        if(Shot>=4)for(const auto& A:Cars)if(A.Route==0 && !A.Bike && A.Car.IsValid()){
                auto* M=Cast<USkeletalMeshComponent>(A.Car->GetRootComponent());
                if(M && M->GetSkeletalMeshAsset()->GetName().Contains(TEXT("Police"))){Subject=A.Car.Get();break;}
            }
            if(Subject && PC){
            FVector Target=Subject->GetActorLocation()+FVector(0,0,88);
            FVector P=Target+(Shot==0 || Shot==4?Subject->GetActorRightVector():Sites[6].Across.RotateAngleAxis(90,FVector::UpVector))*320.+FVector(0,0,50);
            if(Shot>=4)P=Target+Subject->GetActorRightVector()*(Shot==5?480.:-440.)+Subject->GetActorForwardVector()*(Shot==6?300.:-210.)+FVector(0,0,Shot==4?295.:175.);
            if(!View.IsValid())View=W->SpawnActor<ACameraActor>(P,(Target-P).Rotation());
            if(View.IsValid()){View->SetActorLocationAndRotation(P,(Target-P).Rotation());PC->SetViewTarget(View.Get());}
            if(Time>At[Shot]){
                FScreenshotRequest::RequestScreenshot(FPaths::ProjectSavedDir()/FString::Printf(TEXT("Ciudad21_%d.png"),Shot++),false,false);
            }
        }
    }
#if !UE_BUILD_SHIPPING
    if(Playing && PC && Rider.IsValid() && FParse::Param(FCommandLine::Get(),TEXT("RecorridoLocal"))){
        #include "PruebaAnden27.inl"
        static int Last=-1;
        static FString Held;
        static double End=0,Poll=0,Sample=0,Previous=0;
        if(Time<Previous){Poll=Sample=End=0;Held.Empty();}
        Previous=Time;
        auto Send=[PC](const FString& Keys,bool Down){
            for(const FKey& Key:{EKeys::W,EKeys::S,EKeys::A,EKeys::D,EKeys::F,EKeys::T,EKeys::SpaceBar}){
                if(Keys.Contains(Key==EKeys::SpaceBar?TEXT("X"):Key.ToString())){
                    FInputKeyEventArgs Event(nullptr,FInputDeviceId::CreateFromInternalId(0),Key,Down?IE_Pressed:IE_Released,Down?1.f:0.f,false,FPlatformTime::Cycles64());
                    PC->InputKey(Event);
                }
            }
        };
        if(Time>=End && Held.Len()){Send(Held,false);Held.Empty();}
        if(Time>=Poll){
            Poll=Time+.1;
            FString Data;
            TArray<FString> V;
            if(FFileHelper::LoadFileToString(Data,*(FPaths::ProjectSavedDir()/TEXT("Recorrido.txt"))) && Data.ParseIntoArrayWS(V)>=3 && FCString::Atoi(*V[0])>Last){
                Last=FCString::Atoi(*V[0]);Send(Held,false);Held=V[1];
                if(Held==TEXT("PAN") && V.Num()==4 && InteriorSite>=0){
                    PC->AddYawInput(FMath::Clamp(FCString::Atof(*V[2]),-90.f,90.f));
                    PC->AddPitchInput(FMath::Clamp(FCString::Atof(*V[3]),-60.f,60.f));
                    Held.Empty();
                }
                End=Time+FMath::Clamp(FCString::Atod(*V[2]),.05,12.);Send(Held,true);
                UE_LOG(LogTemp,Display,TEXT("Recorrido %d %s"),Last,*Held);
            }
        }
        if(Time>=Sample){
            Sample=Time+.5;
            auto* Player=Rider.Get();
            double Near=1e9;int Site=-1;
            for(int I=0;I<Sites.Num();++I){double D=FVector::Dist2D(Player->GetActorLocation(),Sites[I].Center);if(D<Near){Near=D;Site=I;}}
            int Pairs=0;
            for(int I=0;I<Cars.Num();++I)for(int J=0;J<I;++J){
                auto& A=Cars[I];auto& B=Cars[J];
                if(A.Route==B.Route || !A.Car.IsValid() || !B.Car.IsValid())continue;
                if(FVector::Dist(A.Car->GetActorLocation(),B.Car->GetActorLocation())<(A.Bike?35.:80.)+(B.Bike?35.:80.))++Pairs;
            }
            UE_LOG(LogTemp,Display,TEXT("Prueba t=%.1f pos=%s yaw=%.0f cam=%.0f vel=%.0f cruce=%d dist=%.0f pares=%d"),Time,*Player->GetActorLocation().ToCompactString(),Player->GetActorRotation().Yaw,PC->GetControlRotation().Yaw,Player->GetVelocity().Size2D(),Site,Near,Pairs);
        }
    }
#endif

    double Remaining=FMath::Min(Delta,.25f);
    while(Remaining>1.e-7){double Dt=FMath::Min(Remaining,1./30);Step(Dt);Remaining-=Dt;}
    if(Playing && PC)PassengerTick(PC);else ReleasePitch();
 }
public:
 void StartupModule()override{WorldHook=FWorldDelegates::OnPreWorldInitialization.AddStatic(&FCity::PrepareWorld);Hook=FWorldDelegates::OnWorldPostActorTick.AddRaw(this,&FCity::Tick);}
 void ShutdownModule()override{ReleasePitch();FWorldDelegates::OnPreWorldInitialization.Remove(WorldHook);FWorldDelegates::OnWorldPostActorTick.Remove(Hook);}
};
}
IMPLEMENT_MODULE(BogotaCity::FCity,BogotaCitySimulation)

