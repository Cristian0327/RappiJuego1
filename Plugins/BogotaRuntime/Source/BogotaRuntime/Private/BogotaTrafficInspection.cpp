#include "Components/StaticMeshComponent.h"
#include "Components/CapsuleComponent.h"
#include "Camera/CameraActor.h"
#include "Camera/PlayerCameraManager.h"
#include "Engine/StaticMesh.h"
#include "BogotaLaneLibrary.h"
#include "Components/SplineComponent.h"
#include "DrawDebugHelpers.h"
#include "Engine/World.h"
#include "UnrealClient.h"
#include "Misc/Paths.h"
#include "EngineUtils.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "InputCoreTypes.h"
#include "InputKeyEventArgs.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/CommandLine.h"
#include "Misc/DelayedAutoRegister.h"
#include "UObject/UnrealType.h"

#if !UE_BUILD_SHIPPING
namespace
{
TAutoConsoleVariable<int32> DrawLanes(TEXT("bogota.Trafico.Dibujar"), 0,
    TEXT("Draw nearby traffic routes, direction arrows and stop lines."));

template <typename Value>
const TArray<Value>* ReadArray(AActor* Owner, FName Name)
{
    auto* Property = FindFProperty<FArrayProperty>(Owner->GetClass(), Name);
    return Property ? Property->ContainerPtrToValuePtr<TArray<Value>>(Owner) : nullptr;
}

double Number(AActor* Owner, FName Name)
{
    auto* P = FindFProperty<FDoubleProperty>(Owner->GetClass(), Name);
    return P ? P->GetPropertyValue_InContainer(Owner) : 0.;
}

int32 Integer(AActor* Owner, FName Name)
{
    auto* P = FindFProperty<FIntProperty>(Owner->GetClass(), Name);
    return P ? P->GetPropertyValue_InContainer(Owner) : 0;
}

AActor* Object(AActor* Owner, FName Name)
{
    auto* P = FindFProperty<FObjectPropertyBase>(Owner->GetClass(),Name);
    return P ? Cast<AActor>(P->GetObjectPropertyValue_InContainer(Owner)) : nullptr;
}

// Temporarily park a real traffic actor at a known location, while keeping its
// interpolation state and its collision-query pose consistent.
struct FTestParkedCar
{
    TWeakObjectPtr<AActor> Actor;
    FTransform Original;
    FVector Previous, Next;
    double PreviousYaw=0., NextYaw=0., Speed=0.;
    FStructProperty* PreviousField=nullptr;
    FStructProperty* NextField=nullptr;
    FDoubleProperty* PreviousYawField=nullptr;
    FDoubleProperty* NextYawField=nullptr;
    FDoubleProperty* SpeedField=nullptr;
    FBoolProperty* ParkedField=nullptr;

    bool Place(AActor* Car,FVector Position,FRotator Facing)
    {
        UClass* Class=Car->GetClass();
        PreviousField=FindFProperty<FStructProperty>(Class,TEXT("PreviousPosition"));
        NextField=FindFProperty<FStructProperty>(Class,TEXT("NextPosition"));
        PreviousYawField=FindFProperty<FDoubleProperty>(Class,TEXT("PreviousYaw"));
        NextYawField=FindFProperty<FDoubleProperty>(Class,TEXT("NextYaw"));
        SpeedField=FindFProperty<FDoubleProperty>(Class,TEXT("Speed"));
        ParkedField=FindFProperty<FBoolProperty>(Class,TEXT("Parked"));
        if(!PreviousField||!NextField||!PreviousYawField||!NextYawField||!SpeedField||!ParkedField||
           ParkedField->GetPropertyValue_InContainer(Car))return false;
        Original=Car->GetActorTransform();
        Previous=*PreviousField->ContainerPtrToValuePtr<FVector>(Car);
        Next=*NextField->ContainerPtrToValuePtr<FVector>(Car);
        PreviousYaw=PreviousYawField->GetPropertyValue_InContainer(Car);
        NextYaw=NextYawField->GetPropertyValue_InContainer(Car);
        Speed=SpeedField->GetPropertyValue_InContainer(Car);
        if(!Car->SetActorLocationAndRotation(Position,Facing,false,nullptr,ETeleportType::TeleportPhysics))return false;
        Actor=Car;
        ParkedField->SetPropertyValue_InContainer(Car,true);
        *PreviousField->ContainerPtrToValuePtr<FVector>(Car)=Position;
        *NextField->ContainerPtrToValuePtr<FVector>(Car)=Position;
        PreviousYawField->SetPropertyValue_InContainer(Car,Facing.Yaw);
        NextYawField->SetPropertyValue_InContainer(Car,Facing.Yaw);
        SpeedField->SetPropertyValue_InContainer(Car,0.);
        return true;
    }

    void Restore()
    {
        auto* Car=Actor.Get();
        if(!Car)return;
        Car->SetActorTransform(Original,false,nullptr,ETeleportType::TeleportPhysics);
        ParkedField->SetPropertyValue_InContainer(Car,false);
        *PreviousField->ContainerPtrToValuePtr<FVector>(Car)=Previous;
        *NextField->ContainerPtrToValuePtr<FVector>(Car)=Next;
        PreviousYawField->SetPropertyValue_InContainer(Car,PreviousYaw);
        NextYawField->SetPropertyValue_InContainer(Car,NextYaw);
        SpeedField->SetPropertyValue_InContainer(Car,Speed);
        Actor.Reset();
    }
};

// Opt-in rehearsal on a disposable game profile. Normal play never moves the pawn.
void TestBlockedLane(UWorld* World, APawn* Pawn, const TArray<TObjectPtr<AActor>>& Cars,
                     const TArray<TObjectPtr<AActor>>& Lanes, const TArray<int32>& Groups,
                     const TArray<double>& Gates,const TArray<int32>& Counts)
{
    static const bool Enabled=FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficBlockTest"));
    static const bool UseParkedCar=FParse::Param(FCommandLine::Get(),TEXT("BogotaCarUsability"));
    if (!Enabled || !IsValid(Pawn) || World->GetTimeSeconds()<10.) return;
    static int32 Stage=0;
    static TWeakObjectPtr<AActor> Subject;
    static TWeakObjectPtr<AActor> SubjectLane;
    static double RouteLength=0.;
    static const FName KeepRoute(TEXT("BogotaQAKeepRoute"));
    static FTransform Original;
    static EMovementMode SavedMovementMode=MOVE_Walking;
    static uint8 SavedCustomMode=0;
    static FTestParkedCar Parked;
    static FVector Placement;
    static double Started=0., AtRelease=0., StopDistance=0., ObstacleDistance=0.;
    const double Now=World->GetTimeSeconds();
    const auto RestoreObstacle=[&] {
        if(UseParkedCar) {
            Parked.Restore();
            return;
        }
        Pawn->SetActorTransform(Original,false,nullptr,ETeleportType::TeleportPhysics);
        if(auto* Character=Cast<ACharacter>(Pawn))
            Character->GetCharacterMovement()->SetMovementMode(SavedMovementMode,SavedCustomMode);
    };
    if (Stage==0 || Stage==3)
    {
        for (AActor* Car:Cars)
        {
            if (!IsValid(Car) || Number(Car,TEXT("Speed"))<250.) continue;
            AActor* Lane=Object(Car,TEXT("Lane"));
            const int32 Group=Lanes.IndexOfByKey(Lane);
            if (!Lane || Group<0 || Group>3) continue;
            auto* Spline=Lane->FindComponentByClass<USplineComponent>();
            if (!Spline) continue;
            const double D=Number(Car,TEXT("Distance")), Length=Spline->GetSplineLength();
            if (D+6500.>Length) continue;
            bool NearGate=false;
            double ExitGate=-1.;
            for (int32 I=0;I<Gates.Num();++I)
                if (Groups[I]==Group && Counts[I]>=0) {
                    const double Ahead=Gates[I]-D;
                    if (FMath::Abs(Ahead)<5500.) NearGate=true;
                    if (Counts[I]>0 && Ahead>1900. && Ahead<3100.) ExitGate=Gates[I];
                }
            if ((Stage==0 && NearGate) || (Stage==3 && ExitGate<0.)) continue;
            const double Target=(Stage==0 ? D+1600. : ExitGate+200.);
            const FVector P=Spline->GetLocationAtDistanceAlongSpline(Target,ESplineCoordinateSpace::World);
            const double PlacementClearance=UseParkedCar?750.:520.;
            if(Cars.ContainsByPredicate([&](AActor* Other){
                if(!IsValid(Other)||Other==Car)return false;
                const FVector Delta=P-Other->GetActorLocation();
                if(FMath::Abs(Delta.Z)>220.)return false;
                const FVector Forward=Other->GetActorForwardVector().GetSafeNormal2D();
                const FVector Right(-Forward.Y,Forward.X,0.);
                return FMath::Abs(Delta.Dot(Forward))<Number(Other,TEXT("HalfLength"))+PlacementClearance &&
                    FMath::Abs(Delta.Dot(Right))<Number(Other,TEXT("HalfWidth"))+PlacementClearance;
            }))continue;
            if(UseParkedCar) {
                const FRotator Facing=Spline->GetRotationAtDistanceAlongSpline(Target,ESplineCoordinateSpace::World);
                for(AActor* Other:Cars) {
                    if(IsValid(Other) && Other!=Car && Other->GetClass()->GetFName()!=TEXT("BP_Traffic_TransMilenio_C") &&
                       FVector::DistSquaredXY(Other->GetActorLocation(),P)>FMath::Square(6500.) &&
                       Parked.Place(Other,P,Facing))break;
                }
                if(!Parked.Actor.IsValid())continue;
                Placement=P;
            } else {
                Original=Pawn->GetActorTransform();
                if(!Pawn->SetActorLocation(P+FVector(0,0,100.),false,nullptr,ETeleportType::TeleportPhysics))continue;
                if(auto* Character=Cast<ACharacter>(Pawn)) {
                    auto* Movement=Character->GetCharacterMovement();
                    SavedMovementMode=Movement->MovementMode;
                    SavedCustomMode=Movement->CustomMovementMode;
                    Movement->StopMovementImmediately();
                    Movement->DisableMovement();
                }
                Placement=Pawn->GetActorLocation();
            }
            Subject=Car; SubjectLane=Lane; RouteLength=Length;
            Car->Tags.AddUnique(KeepRoute);
            Started=Now; StopDistance=(Stage==0 ? Target : ExitGate-450.); ObstacleDistance=Target; Stage=(Stage==0 ? 1 : 4);
            UE_LOG(LogTemp,Display,TEXT("TrafficBlock placed actor=%s car=%s group=%d distance=%.0f"),
                UseParkedCar?*GetNameSafe(Parked.Actor.Get()):TEXT("player"),*Car->GetName(),Group,D);
            break;
        }
    }
    else if ((Stage==1 || Stage==4) && Subject.IsValid() && Now-Started>=12.)
    {
        if(Object(Subject.Get(),TEXT("Lane"))!=SubjectLane.Get()) {
            RestoreObstacle();
            Subject->Tags.Remove(KeepRoute);
            UE_LOG(LogTemp,Warning,TEXT("TrafficTest discarded because the subject changed lanes"));
            Stage=(Stage==1 ? 0 : 3);
            return;
        }
        AtRelease=Number(Subject.Get(),TEXT("Distance"));
        const AActor* Obstacle=UseParkedCar?Parked.Actor.Get():Pawn;
        const double Drift=Obstacle?FVector::DistXY(Placement,Obstacle->GetActorLocation()):0.;
        const double Front=AtRelease+Number(Subject.Get(),TEXT("HalfLength"));
        const double ObstacleRear=ObstacleDistance-(UseParkedCar && Obstacle?Number(Parked.Actor.Get(),TEXT("HalfLength")):0.);
        UE_LOG(LogTemp,Display,TEXT("TrafficBlock at release speed=%.1f cm/s gapToObstacle=%.1f cm drift=%.1f cm"),
            Number(Subject.Get(),TEXT("Speed")),ObstacleRear-Front,Drift);
        RestoreObstacle();
        UE_LOG(LogTemp,Display,TEXT("TrafficTest type=%s frontBeforeLine=%.0f cm"),Stage==1 ? TEXT("lane") : TEXT("exit"),StopDistance-Front);
        Started=Now; Stage=(Stage==1 ? 2 : 5);
    }
    else if ((Stage==2 || Stage==5) && Subject.IsValid() && Now-Started>=10.)
    {
        UE_LOG(LogTemp,Display,TEXT("TrafficBlock released car advanced=%.0f cm speed=%.1f cm/s"),
            FMath::Fmod(Number(Subject.Get(),TEXT("Distance"))-AtRelease+RouteLength,RouteLength),Number(Subject.Get(),TEXT("Speed")));
        if(Stage==2)Subject->Tags.Remove(KeepRoute);
        Stage=(Stage==2 ? 3 : 6);
    }
    else if(Stage==6 && Subject.IsValid()) {
        const double Progress=FMath::Fmod(Number(Subject.Get(),TEXT("Distance"))-AtRelease+RouteLength,RouteLength);
        if(Progress>650.) {
            UE_LOG(LogTemp,Display,TEXT("TrafficTest exit cleared after %.1f s, car advanced %.0f cm"),Now-Started,Progress);
            Subject->Tags.Remove(KeepRoute);
            Stage=7;
        }
    }
}

void TestCourierCrossing(UWorld* World, APawn* Pawn, const TArray<TObjectPtr<AActor>>& Cars,
                         const TArray<TObjectPtr<AActor>>& Lanes)
{
    static const bool Enabled=FParse::Param(FCommandLine::Get(),TEXT("BogotaCourierCrossing"));
    auto* Courier=Cast<ACharacter>(Pawn);
    const double Now=World->GetTimeSeconds();
    if(!Enabled || !Courier || Now<10.)return;

    static const FName KeepRoute(TEXT("BogotaQAKeepRoute"));
    static TWeakObjectPtr<AActor> Subject;
    static FTransform Original;
    static FRotator OriginalControl;
    static EMovementMode SavedMovementMode=MOVE_Walking;
    static uint8 SavedCustomMode=0;
    static FVector Center,Across;
    static double Started=0., MinSeparation=10000., MinimumSpeed=10000., ResumeSpeed=0., NextMovementSample=0.;
    static bool Entered=false, Finished=false, Held=false;
    if(Finished)return;

    auto* Movement=Courier->GetCharacterMovement();
    auto* Controller=Cast<APlayerController>(Courier->GetController());
    if(!Controller)return;
    const auto* Capsule=Courier->GetCapsuleComponent();
    const double HalfHeight=Capsule->GetScaledCapsuleHalfHeight();
    const double Radius=Capsule->GetScaledCapsuleRadius();
    if(!Subject.IsValid()) {
        constexpr auto Space=ESplineCoordinateSpace::World;
        for(AActor* Car:Cars) {
            if(!IsValid(Car) || Number(Car,TEXT("Speed"))<450.)continue;
            const int32 Index=Lanes.IndexOfByKey(Object(Car,TEXT("Lane")));
            if(Index<0 || Index>3)continue;
            const auto* Route=Lanes[Index]->FindComponentByClass<USplineComponent>();
            if(!Route)continue;
            const double Arc=Number(Car,TEXT("Distance"))+FMath::Clamp(Number(Car,TEXT("Speed"))*2.65,1700.,3100.);
            if(Arc+700.>=Route->GetSplineLength())continue;
            const FVector Forward=Route->GetDirectionAtDistanceAlongSpline(Arc,Space).GetSafeNormal2D();
            if(Forward.Dot(Route->GetDirectionAtDistanceAlongSpline(Arc-700.,Space).GetSafeNormal2D())<.99 ||
               Forward.Dot(Route->GetDirectionAtDistanceAlongSpline(Arc+700.,Space).GetSafeNormal2D())<.99)continue;
            const FVector Point=Route->GetLocationAtDistanceAlongSpline(Arc,Space);
            const FVector Side(-Forward.Y,Forward.X,0.);
            if(Cars.ContainsByPredicate([&](AActor* Other) {
                return IsValid(Other) && Other!=Car &&
                    FVector::DistSquaredXY(Other->GetActorLocation(),Point)<FMath::Square(1450.);
            }))continue;
            FCollisionQueryParams Params(SCENE_QUERY_STAT(BogotaCourierQA),true,Courier);
            const auto Ground=[&](const FVector& Position,FHitResult& Hit) {
                return World->LineTraceSingleByChannel(Hit,Position+FVector(0,0,200.),Position-FVector(0,0,170.),ECC_Visibility,Params) &&
                    Hit.ImpactNormal.Z>.8;
            };
            for(double Sign:{-1.,1.}) {
                FHitResult StartHit,EndHit;
                const FVector Direction=Sign*Side;
                const FVector Start=Point-Direction*350.;
                if(!Ground(Start,StartHit) || !Ground(Point+Direction*270.,EndHit) ||
                   FMath::Abs(StartHit.ImpactPoint.Z-EndHit.ImpactPoint.Z)>35.)continue;
                const FVector Spawn=StartHit.ImpactPoint+FVector(0,0,HalfHeight+18.);
                const FVector Finish=EndHit.ImpactPoint+FVector(0,0,HalfHeight+18.);
                const auto Shape=FCollisionShape::MakeCapsule(Radius,HalfHeight);
                const FName Profile=Capsule->GetCollisionProfileName();
                FHitResult Blocking;
                if(World->SweepSingleByProfile(Blocking,Spawn,Finish,FQuat::Identity,Profile,Shape,Params))continue;
                Original=Courier->GetActorTransform();
                if(!Courier->SetActorLocation(Spawn,false,nullptr,ETeleportType::TeleportPhysics))continue;
                SavedMovementMode=Movement->MovementMode;
                SavedCustomMode=Movement->CustomMovementMode;
                Movement->StopMovementImmediately();
                Movement->SetMovementMode(MOVE_Walking);
                OriginalControl=Controller->GetControlRotation();
                Controller->SetControlRotation(Direction.Rotation());
                Center=Point; Across=Direction; Started=Now; Subject=Car;
                Car->Tags.AddUnique(KeepRoute);
                Controller->InputKey(FInputKeyEventArgs::CreateSimulated(EKeys::W,IE_Pressed,1.f));
                Held=true;
                UE_LOG(LogTemp,Display,TEXT("CourierCrossing start t=%.1f car=%s speed=%.0f x=%.0f y=%.0f inputMode=%d walkSpeed=%.0f"),
                    Now,*Car->GetName(),Number(Car,TEXT("Speed")),Point.X,Point.Y,int32(SavedMovementMode),Movement->MaxWalkSpeed);
                break;
            }
            if(Subject.IsValid())break;
        }
        return;
    }

    const FVector Position=Courier->GetActorLocation();
    const double Progress=(Position-Center).Dot(Across);
    const double Speed=Number(Subject.Get(),TEXT("Speed"));
    if(FMath::Abs(Progress)<125.) {
        Entered=true;
        MinimumSpeed=FMath::Min(MinimumSpeed,Speed);
    }
    if(Progress>=260.) {
        if(Held) {
            Controller->InputKey(FInputKeyEventArgs::CreateSimulated(EKeys::W,IE_Released,0.f));
            Held=false;
        }
        ResumeSpeed=FMath::Max(ResumeSpeed,Speed);
    }
    if(Now>=NextMovementSample) {
        NextMovementSample=Now+1.;
        UE_LOG(LogTemp,Display,TEXT("CourierCrossing input t=%.1f progress=%.0f key=%d input=%d movementTick=%d playerSpeed=%.0f"),
            Now,Progress,Controller->IsInputKeyDown(EKeys::W),!Controller->IsMoveInputIgnored(),
            Movement->IsComponentTickEnabled(),Movement->Velocity.Size2D());
    }
    for(AActor* Car:Cars) {
        if(!IsValid(Car))continue;
        const FVector Offset=Position-Car->GetActorLocation();
        if(FMath::Abs(Offset.Z)>210. || Offset.SizeSquared2D()>FMath::Square(1900.))continue;
        const FVector Forward=Car->GetActorForwardVector().GetSafeNormal2D();
        const FVector Right(-Forward.Y,Forward.X,0.);
        const double Front=FMath::Max(0.,FMath::Abs(Offset.Dot(Forward))-Number(Car,TEXT("HalfLength")));
        const double Side=FMath::Max(0.,FMath::Abs(Offset.Dot(Right))-Number(Car,TEXT("HalfWidth")));
        MinSeparation=FMath::Min(MinSeparation,FMath::Sqrt(Front*Front+Side*Side)-Radius);
    }
    if(Now-Started>=10.) {
        UE_LOG(LogTemp,Display,TEXT("CourierCrossing result crossed=%d progress=%.0f minMargin=%.1f minSpeed=%.0f resumeSpeed=%.0f movementMode=%d"),
            Entered && Progress>=245.,Progress,MinSeparation,MinimumSpeed,ResumeSpeed,int32(Movement->MovementMode));
        Subject->Tags.Remove(KeepRoute);
        if(Held)Controller->InputKey(FInputKeyEventArgs::CreateSimulated(EKeys::W,IE_Released,0.f));
        Movement->StopMovementImmediately();
        Courier->SetActorTransform(Original,false,nullptr,ETeleportType::TeleportPhysics);
        Movement->SetMovementMode(SavedMovementMode,SavedCustomMode);
        Controller->SetControlRotation(OriginalControl);
        Finished=true;
    }
}

// A disposable acceptance run skips only the travel between stations. The
// ordinary vehicle code must perform each stop and operate the doors itself.
void TestStationService(UWorld* World,const TArray<TObjectPtr<AActor>>& Cars,double Now)
{
    static const bool Enabled=FParse::Param(FCommandLine::Get(),TEXT("BogotaStationTest"));
    if (!Enabled || Now<15.) return;
    static TWeakObjectPtr<UWorld> Owner;
    static TWeakObjectPtr<AActor> Selected;
    static int32 Stop=0;
    static bool Placed=false;
    static double Since=0.;
    if(Owner.Get()!=World) {Owner=World; Selected.Reset(); Stop=0; Placed=false;}
    if(!Selected.IsValid()) for(AActor* Car:Cars)
        if(IsValid(Car) && Car->GetClass()->GetFName()==TEXT("BP_Traffic_TransMilenio_C")) { Selected=Car; break; }
    AActor* Bus=Selected.Get();
    if(!Bus) return;
    const auto* Points=ReadArray<FVector>(Bus,TEXT("TransitStopPositions"));
    AActor* Lane=Object(Bus,TEXT("Lane"));
    auto* Spline=Lane?Lane->FindComponentByClass<USplineComponent>():nullptr;
    if(!Points || !Points->IsValidIndex(Stop) || !Spline) return;
    if(Placed) {
        if(Now-Since<35.) return;
        const bool Served=Integer(Bus,TEXT("TransitLastStation"))==Stop;
        if(!Served && Now-Since<150.) return;
        if(Number(Bus,TEXT("TransitDwell"))>0. || Number(Bus,TEXT("DoorAlphaLeft"))>.01) return;
        UE_LOG(LogTemp,Display,TEXT("StationTest stop=%d served=%d elapsed=%.0f"),Stop,Served,Now-Since);
        ++Stop; Placed=false;
        if(!Points->IsValidIndex(Stop)) return;
    }
    if(Number(Bus,TEXT("TransitDwell"))>0.) return;
    const double Length=Spline->GetSplineLength();
    const double At=FMath::Fmod(UBogotaLaneLibrary::ClosestDistance(Spline,(*Points)[Stop])-130.+Length,Length);
    const FVector P=Spline->GetLocationAtDistanceAlongSpline(At,ESplineCoordinateSpace::World);
    const auto Facing=Spline->GetDirectionAtDistanceAlongSpline(At,ESplineCoordinateSpace::World).Rotation();
    // Staging directly on another car creates an artificial deadlock. Check
    // the same simulation poses the traffic manager uses, before moving the bus.
    const FVector Forward=Facing.Vector().GetSafeNormal2D();
    const FVector Right(-Forward.Y,Forward.X,0.);
    for (AActor* Other : Cars) {
        if (!IsValid(Other) || Other==Bus) continue;
        const auto* Next=FindFProperty<FStructProperty>(Other->GetClass(),TEXT("NextPosition"));
        const FVector Center=Next ? *Next->ContainerPtrToValuePtr<FVector>(Other) : Other->GetActorLocation();
        const FVector Offset=Center-P;
        if (FMath::Abs(Offset.Z)>250. || Offset.SizeSquared2D()>FMath::Square(3000.)) continue;
        const FVector Direction=FRotator(0.,Number(Other,TEXT("NextYaw")),0.).Vector();
        const double Cosine=FMath::Abs(Forward.Dot(Direction));
        const double Sine=FMath::Abs(Right.Dot(Direction));
        const double LengthOther=Number(Other,TEXT("HalfLength"));
        const double WidthOther=Number(Other,TEXT("HalfWidth"));
        if (FMath::Abs(Forward.Dot(Offset))<Number(Bus,TEXT("HalfLength"))+LengthOther*Cosine+WidthOther*Sine+160. &&
            FMath::Abs(Right.Dot(Offset))<Number(Bus,TEXT("HalfWidth"))+WidthOther*Cosine+LengthOther*Sine+25.) {
            UE_LOG(LogTemp,Display,TEXT("StationTest waiting for space stop=%d car=%s"),Stop,*Other->GetName());
            return;
        }
    }
    auto Set=[Bus](FName Name,double Value){if(auto* F=FindFProperty<FDoubleProperty>(Bus->GetClass(),Name)) F->SetPropertyValue_InContainer(Bus,Value);};
    Set(TEXT("Distance"),At); Set(TEXT("PreviousDistance"),At); Set(TEXT("Speed"),0.);
    Set(TEXT("NextYaw"),Facing.Yaw); Set(TEXT("PreviousYaw"),Facing.Yaw);
    for(FName Name:{FName(TEXT("NextPosition")),FName(TEXT("PreviousPosition"))})
        if(auto* F=FindFProperty<FStructProperty>(Bus->GetClass(),Name)) *F->ContainerPtrToValuePtr<FVector>(Bus)=P;
    Bus->SetActorLocationAndRotation(P,Facing,false,nullptr,ETeleportType::TeleportPhysics);
    Since=Now; Placed=true;
    UE_LOG(LogTemp,Display,TEXT("StationTest approach=%d bus=%s position=%s target=%s"),Stop,*Bus->GetName(),*P.ToString(),*(*Points)[Stop].ToString());
}

void TestInterruptedBoarding(UWorld* World,double Now)
{
    static const bool Enabled=FParse::Param(FCommandLine::Get(),TEXT("BogotaInterruptedBoardingTest"));
    if(!Enabled || Now<10.)return;
    static TWeakObjectPtr<UWorld> Observed;
    static TWeakObjectPtr<AActor> Target;
    static TWeakObjectPtr<AActor> Bus;
    static double Started=0.;
    static double NextCheck=0.;
    static bool Finished=false;
    if(Observed.Get()!=World) {Observed=World;Target.Reset();Bus.Reset();Started=0.;NextCheck=0.;Finished=false;}
    if(Finished || Now<NextCheck)return;
    NextCheck=Now+.2;
    if(!Target.IsValid()) {
        for(TActorIterator<AActor> It(World);It;++It) {
            if(It->GetClass()->GetFName()!=TEXT("BP_StationPassenger_C") || Integer(*It,TEXT("State"))!=1)continue;
            auto* Vehicle=Object(*It,TEXT("BusActor"));
            const auto* Wait=FindFProperty<FStructProperty>(It->GetClass(),TEXT("WaitPoint"));
            if(!Vehicle || !Wait || Object(Vehicle,TEXT("TransitDoorUser"))!=*It)continue;
            if(FVector::DistSquared(It->GetActorLocation(),*Wait->ContainerPtrToValuePtr<FVector>(*It))<FMath::Square(120.))continue;
            Target=*It;Bus=Vehicle;Started=Now;
            It->SetActorTickEnabled(false);
            UE_LOG(LogTemp,Display,TEXT("InterruptedBoarding started t=%.1f passenger=%s bus=%s"),Now,*It->GetName(),*Vehicle->GetName());
            break;
        }
        return;
    }
    auto* Person=Target.Get();
    const auto* Wait=FindFProperty<FStructProperty>(Person->GetClass(),TEXT("WaitPoint"));
    if(!Wait)return;
    const double Remaining=FVector::Dist(Person->GetActorLocation(),*Wait->ContainerPtrToValuePtr<FVector>(Person));
    const bool Returned=Remaining<=20. && Integer(Person,TEXT("State"))==0 && !Object(Person,TEXT("BusActor"));
    if(Returned || Now-Started>30.) {
        const bool DoorReleased=!Bus.IsValid() || Object(Bus.Get(),TEXT("TransitDoorUser"))!=Person;
        Person->SetActorTickEnabled(true);
        UE_LOG(LogTemp,Display,TEXT("InterruptedBoarding result returned=%d doorReleased=%d elapsed=%.1f remaining=%.1f"),
            Returned,DoorReleased,Now-Started,Remaining);
        Finished=true;
    }
}

void Inspect(UWorld* World, ELevelTick, float)
{
    static const bool Audit = FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA"));
    static const bool Avenue=FParse::Param(FCommandLine::Get(),TEXT("BogotaAvenida"));
    static const bool Photos=FParse::Param(FCommandLine::Get(),TEXT("BogotaFotosCruces"));
    static const bool CourierTest=FParse::Param(FCommandLine::Get(),TEXT("BogotaCourierCrossing"));
    static const bool EasternCrosswalk=FParse::Param(FCommandLine::Get(),TEXT("BogotaFotoCebraVuelta"));
    static const bool AuditNpcMovement=FParse::Param(FCommandLine::Get(),TEXT("BogotaNpcMovementAudit"));
    static const bool VisitShop=FParse::Param(FCommandLine::Get(),TEXT("BogotaShopNpcAudit"));
    if ((!Audit && !Avenue && !Photos && !DrawLanes.GetValueOnGameThread()) || !World || !World->IsGameWorld() ||
        !World->GetMapName().EndsWith(TEXT("Bogota_Juego_Final"))) return;
    static TWeakObjectPtr<UWorld> Observed;
    static TWeakObjectPtr<AActor> Manager;
    static double NextSample = 0., WindowStart = 0.;
    static uint64 Frames = 0;
    struct FRouteSample { int32 Lane; double Distance; };
    static TMap<TWeakObjectPtr<AActor>,FRouteSample> LastRouteSample;
    static TMap<TWeakObjectPtr<AActor>,int32> LastBusStation;
    static TMap<TWeakObjectPtr<AActor>,FVector> LastWalkPosition;
    static TMap<TWeakObjectPtr<AActor>,double> WalkersOnRoad;
    static TMap<TWeakObjectPtr<UObject>,FVector> LastNpcPosition;
    static TMap<TWeakObjectPtr<AActor>,int32> PreviousTaxiState;
    if (Observed.Get()!=World)
    {
        Observed=World; Manager.Reset(); LastRouteSample.Reset(); LastBusStation.Reset(); NextSample=0.;
        LastWalkPosition.Reset(); WalkersOnRoad.Reset();
        LastNpcPosition.Reset();
        PreviousTaxiState.Reset();
        WindowStart=FPlatformTime::Seconds(); Frames=0;
    }
    ++Frames;
    const double Now=World->GetTimeSeconds();
    if(Audit)TestInterruptedBoarding(World,Now);
    if(Audit && CourierTest && Manager.IsValid()) {
        const auto* TestCars=ReadArray<TObjectPtr<AActor>>(Manager.Get(),TEXT("Vehicles"));
        const auto* TestLanes=ReadArray<TObjectPtr<AActor>>(Manager.Get(),TEXT("Lanes"));
        if(TestCars && TestLanes)TestCourierCrossing(World,UGameplayStatics::GetPlayerPawn(World,0),*TestCars,*TestLanes);
    }
    if (Now<NextSample) return;
    NextSample=Now+5.;
    if (!Manager.IsValid())
    {
        for (TActorIterator<AActor> It(World); It; ++It)
            if (It->GetClass()->GetFName()==TEXT("BP_TrafficManager_C")) { Manager=*It; break; }
    }
    if (!Manager.IsValid()) { if (Audit) UE_LOG(LogTemp,Display,TEXT("TrafficQA waiting for manager t=%.1f"),Now); return; }
    auto* Lanes=ReadArray<TObjectPtr<AActor>>(Manager.Get(),TEXT("Lanes"));
    auto* Cars=ReadArray<TObjectPtr<AActor>>(Manager.Get(),TEXT("Vehicles"));
    auto* Groups=ReadArray<int32>(Manager.Get(),TEXT("R5GateLanes"));
    auto* Gates=ReadArray<double>(Manager.Get(),TEXT("R5GateDistances"));
    if (!Lanes || !Cars || !Groups || !Gates || Groups->Num()!=Gates->Num()) return;
    auto* Player=UGameplayStatics::GetPlayerPawn(World,0);
    static TWeakObjectPtr<UWorld> ShopAuditWorld;
    if(AuditNpcMovement && VisitShop && IsValid(Player) && Now>=5. && ShopAuditWorld.Get()!=World) {
        ShopAuditWorld=World;
        AActor* Shop=nullptr;
        double Nearest=TNumericLimits<double>::Max();
        for(TActorIterator<AActor> It(World);It;++It) {
            if(It->GetClass()->GetFName()!=TEXT("BP_DeliveryStore_C"))continue;
            const double Distance=FVector::DistSquaredXY(Player->GetActorLocation(),It->GetActorLocation());
            if(Distance<Nearest) {Nearest=Distance; Shop=*It;}
        }
        if(Shop) {
            FCollisionQueryParams Query(SCENE_QUERY_STAT(BogotaShopNpcAudit),true,Player);
            const FVector Center=Shop->GetActorLocation();
            bool PlacedNearStore=false;
            for(double Radius=500.;Radius<=2900. && !PlacedNearStore;Radius+=200.) {
                for(double Angle=0.;Angle<360.;Angle+=30.) {
                    const FVector Around=Center+FVector::ForwardVector.RotateAngleAxis(Angle,FVector::UpVector)*Radius;
                    FHitResult Hit;
                    if(!World->LineTraceSingleByChannel(Hit,Around+FVector(0,0,600),Around-FVector(0,0,500),ECC_Visibility,Query))continue;
                    auto* Mesh=Cast<UStaticMeshComponent>(Hit.GetComponent());
                    if(!Mesh || !Mesh->GetStaticMesh() || !Mesh->GetStaticMesh()->GetName().Contains(TEXT("Sidewalk")))continue;
                    const auto* Capsule=Player->FindComponentByClass<UCapsuleComponent>();
                    const FVector Location=Hit.ImpactPoint+FVector(0,0,Capsule?Capsule->GetScaledCapsuleHalfHeight()+4.:110.);
                    if(!Player->TeleportTo(Location,(Center-Location).GetSafeNormal2D().Rotation()))continue;
                    PlacedNearStore=true;
                    UE_LOG(LogTemp,Display,TEXT("ShopNpcAudit placed t=%.1f store=%s distance=%.0f"),
                        Now,*Shop->GetName(),FVector::DistXY(Center,Location));
                    break;
                }
            }
            UE_CLOG(!PlacedNearStore,LogTemp,Warning,TEXT("ShopNpcAudit no walkable placement near %s"),*Shop->GetName());
        }
    }
    static TWeakObjectPtr<UWorld> Placed;
    static int32 PlacedApproach=INDEX_NONE;
    static TWeakObjectPtr<ACameraActor> Camera;
    static int32 Shot=0;
    static double LastShot=0.;
    if(EasternCrosswalk && Now>=5. && !Camera.IsValid()) {
        const FVector Target(19278.,17789.,0.);
        const FVector View=Target+FVector(0.,-480.,2550.);
        if(auto* PC=UGameplayStatics::GetPlayerController(World,0)) {
            Camera=World->SpawnActor<ACameraActor>(View,(Target-View).Rotation());
            if(Camera.IsValid())PC->SetViewTarget(Camera.Get());
        }
    }
    if((Avenue || Photos) && Now>=4. && IsValid(Player) && Lanes->IsValidIndex(0) && IsValid((*Lanes)[0])) {
        AActor* Lane=(*Lanes)[0];
        auto* Route=Lane->FindComponentByClass<USplineComponent>();
        auto* PC=UGameplayStatics::GetPlayerController(World,0);
        if(Route && PC) {
            constexpr auto Space=ESplineCoordinateSpace::World;
            const FVector Ref=Lane->GetActorTransform().TransformPosition(FVector(3000.,9818.,0.));
            const double Along=UBogotaLaneLibrary::ClosestDistance(Route,Ref);
            const auto* Counts=ReadArray<int32>(Manager.Get(),TEXT("R5GateCounts"));
            TArray<double> Approaches;
            for(int32 I=0;I<Gates->Num();++I) if((*Groups)[I]==0 && Counts && (*Counts)[I]>0) Approaches.Add((*Gates)[I]);
            Approaches.Sort();
            if(Approaches.Num()>1) {
                int32 First=0;
                for(int32 I=1;I+1<Approaches.Num();++I)
                    if(FMath::Abs(Approaches[I]-Along)<FMath::Abs(Approaches[First]-Along)) First=I;
                const int32 Approach=First+(Shot>=2 && Photos?1:0);
                const double D=Approaches[Approach];
                const FVector Road=Route->GetLocationAtDistanceAlongSpline(D,Space);
                const FVector Forward=Route->GetDirectionAtDistanceAlongSpline(D,Space).GetSafeNormal2D();
                const FVector Side(-Forward.Y,Forward.X,0.);
                if(Placed.Get()!=World || (Photos && Shot<4 && PlacedApproach!=Approach)) {
                    FCollisionQueryParams Query(SCENE_QUERY_STAT(BogotaAvenueStart),true,Player);
                    bool Found=false;
                    for(double R=240.;R<=3400. && !Found;R+=90.) for(double Sign:{-1.,1.}) {
                        const FVector Q=Road+Sign*R*Side-Forward*300.;
                        FHitResult Hit;
                        if(!World->LineTraceSingleByChannel(Hit,Q+FVector(0,0,180.),Q-FVector(0,0,300.),ECC_Visibility,Query)) continue;
                        auto* Mesh=Cast<UStaticMeshComponent>(Hit.GetComponent());
                        if(!Mesh || !Mesh->GetStaticMesh() || !Mesh->GetStaticMesh()->GetName().Contains(TEXT("Sidewalk"))) continue;
                        auto* Capsule=Player->FindComponentByClass<UCapsuleComponent>();
                        const FVector P=Hit.ImpactPoint+FVector(0,0,Capsule?Capsule->GetScaledCapsuleHalfHeight()+6.:100.);
                        const FRotator Facing=(Road+Forward*500.-P).GetSafeNormal2D().Rotation();
                        if(Player->TeleportTo(P,Facing)) {
                            PC->SetControlRotation(Facing); Placed=World; PlacedApproach=Approach; Found=true;
                            UE_LOG(LogTemp,Display,TEXT("Avenida preview on sidewalk at %s approaches=%.0f,%.0f"),*P.ToString(),Approaches[First],Approaches[First+1]);break;
                        }
                    }
                }
                if(Photos && Shot<4 && Camera.IsValid() && PC->GetViewTarget()!=Camera.Get())
                    PC->SetViewTarget(Camera.Get());
                if(Photos && Shot<4 && Now>=LastShot+5.) {
                    if(Shot%2==0) {
                        if(Camera.IsValid()) Camera->Destroy();
                        const FVector P=Road-Forward*2100.+Side*950.+FVector(0,0,1350.);
                        Camera=World->SpawnActor<ACameraActor>(P,(Road-P).Rotation());
                        if(Camera.IsValid()) {
                            PC->SetViewTarget(Camera.Get());
                            UE_LOG(LogTemp,Display,TEXT("AvenuePhoto shot=%d distance=%.0f aim=%s camera=%s"),
                                Shot/2+1,D,*Road.ToString(),*Camera->GetActorLocation().ToString());
                        }
                    } else {
                        FString Dir;
                        if(FParse::Value(FCommandLine::Get(),TEXT("TrafficPhotoDir="),Dir)) {
                            const FVector View=PC->PlayerCameraManager?PC->PlayerCameraManager->GetCameraLocation():FVector::ZeroVector;
                            UE_LOG(LogTemp,Display,TEXT("AvenueCapture shot=%d target=%s view=%s"),
                                (Shot+1)/2,*GetNameSafe(PC->GetViewTarget()),*View.ToString());
                            FScreenshotRequest::RequestScreenshot(Dir/(Shot==1?TEXT("CruceAvenida1.png"):TEXT("CruceAvenida2.png")),true,false);
                        }
                    }
                    LastShot=Now;++Shot;
                } else if(Photos && Shot==4 && Now>=LastShot+5.) {
                    PC->SetViewTarget(Player);
                    if(Camera.IsValid()) Camera->Destroy();
                    ++Shot;
                }
            }
        }
    }
    if (Audit) {
        const auto* Counts=ReadArray<int32>(Manager.Get(),TEXT("R5GateCounts"));
        if(Counts && Counts->Num()==Gates->Num())TestBlockedLane(World,Player,*Cars,*Lanes,*Groups,*Gates,*Counts);
        TestStationService(World,*Cars,Now);
    }
    const FVector Eye=Player ? Player->GetActorLocation() : FVector::ZeroVector;
    const double Wall=FPlatformTime::Seconds();
    if (Audit)
    {
        const auto* GateCrossings=ReadArray<int32>(Manager.Get(),TEXT("R5GateCrossings"));
        TArray<TArray<int32>,TInlineAllocator<4>> AvenueGates;
        AvenueGates.SetNum(4);
        if (GateCrossings && GateCrossings->Num()==Gates->Num())
            for (int32 I=0;I<Gates->Num();++I)
                if (AvenueGates.IsValidIndex((*Groups)[I]) && ((*GateCrossings)[I]==30 || (*GateCrossings)[I]==31))
                    AvenueGates[(*Groups)[I]].Add(I);
        TArray<int32> Assigned,Moved,AtAvenue;
        Assigned.Init(0,Lanes->Num()); Moved.Init(0,Lanes->Num()); AtAvenue.Init(0,Lanes->Num());
        for (AActor* Car:*Cars)
        {
            if (!IsValid(Car)) continue;
            const int32 Lane=Lanes->IndexOfByKey(Object(Car,TEXT("Lane")));
            if (!Assigned.IsValidIndex(Lane)) continue;
            ++Assigned[Lane];
            const double D=Number(Car,TEXT("Distance"));
            const auto* Last=LastRouteSample.Find(Car);
            const auto* Route=(*Lanes)[Lane]->FindComponentByClass<USplineComponent>();
            const double Length=Route?Route->GetSplineLength():0.;
            const double Travel=Last && Last->Lane==Lane && Length>0. ? FMath::Fmod(D-Last->Distance+Length,Length) : 0.;
            if (Travel>50. && Travel<9500.)
            {
                ++Moved[Lane];
                const FVector Local=(*Lanes)[Lane]->GetActorTransform().InverseTransformPosition(Car->GetActorLocation());
                if (FMath::Abs(Local.X-3000.)<7500. && Local.Y>8800. && Local.Y<11900.) ++AtAvenue[Lane];
            }
            if (Travel>0. && Travel<9500. && AvenueGates.IsValidIndex(Lane))
                for (const int32 Gate:AvenueGates[Lane])
                {
                    const double Along=FMath::Fmod((*Gates)[Gate]-Last->Distance+Length,Length);
                    if (Along>0. && Along<=Travel)
                        UE_LOG(LogTemp,Display,TEXT("AvenuePass t=%.1f site=%d lane=%d car=%s"),
                            Now,(*GateCrossings)[Gate],Lane,*Car->GetName());
                }
            LastRouteSample.Add(Car,{Lane,D});
        }
        FString Counts;
        for (int32 I=0;I<Assigned.Num();++I)
            Counts+=FString::Printf(TEXT(" %d=%d/%d/%d"),I,Assigned[I],Moved[I],AtAvenue[I]);
        static TMap<TWeakObjectPtr<AActor>,int32> PreviousPassengerState;
        TSet<int32> Stations;
        int32 Passengers=0,Buses=0,Dwelling=0,Walking=0,OnWalkMesh=0;
        int32 Riders=0,RidersMoving=0;
        static TMap<TWeakObjectPtr<AActor>,FVector> LastRider;
        static const bool AuditSidewalks=FParse::Param(FCommandLine::Get(),TEXT("BogotaSidewalkAudit"));
        int32 OutsideCrossing=0, RoadWalkers=0, RoadBegins=0, UnclassifiedSurface=0;
        auto LeaveRoad=[&](AActor* Person) {
            if(double Since; WalkersOnRoad.RemoveAndCopyValue(Person,Since))
                UE_LOG(LogTemp,Display,TEXT("SidewalkRoadEnd t=%.1f person=%s duration=%.1f"),
                    Now,*Person->GetName(),Now-Since);
        };
        int32 Walked=0,People=0,Heads=0;
        TMap<FName,FIntPoint> NpcMovement;
        auto SampleNpc=[&](FName Role,UObject* ActorOrMesh,const FVector& Position) {
            auto& Count=NpcMovement.FindOrAdd(Role,FIntPoint::ZeroValue);
            ++Count.X;
            if(const auto* Previous=LastNpcPosition.Find(ActorOrMesh);
               Previous && FVector::DistSquaredXY(*Previous,Position)>FMath::Square(50.)) ++Count.Y;
            LastNpcPosition.Add(ActorOrMesh,Position);
        };
        for (TActorIterator<AActor> It(World);It;++It)
        {
            const FName Type=It->GetClass()->GetFName();
            if(AuditNpcMovement) {
                const FString Name=Type.ToString();
                FName Role=NAME_None;
                if(Name.StartsWith(TEXT("BP_TaxiPassenger"))) {
                    Role=TEXT("taxi_passenger");
                    const int32 State=Integer(*It,TEXT("State"));
                    const int32* Old=PreviousTaxiState.Find(*It);
                    if(!Old || *Old!=State) {
                        const auto* Taxi=Object(*It,TEXT("TaxiActor"));
                        UE_LOG(LogTemp,Display,TEXT("TaxiNpc t=%.1f person=%s state=%d previous=%d taxi=%s travel=%.0f"),
                            Now,*It->GetName(),State,Old?*Old:INDEX_NONE,*GetNameSafe(Taxi),Number(*It,TEXT("TripTravel")));
                        PreviousTaxiState.Add(*It,State);
                    }
                }
                else if(Type==TEXT("BP_PoliceOfficer_C")) Role=TEXT("police_officer");
                else if(Type==TEXT("BP_PoliceRoadPatrol_C")) Role=TEXT("police_car");
                else if(Type==TEXT("BP_PoliceMotorcycle_C")) Role=TEXT("police_motorcycle");
                else if(Type==TEXT("BP_CivilMotorcycle_C")) Role=TEXT("motorcycle");
                else if(Type==TEXT("BP_TwoWheelerCitizen_C")) Role=TEXT("cyclist");
                else if(Type==TEXT("BP_StationPassenger_C")) Role=TEXT("station_passenger");
                else if(Type==TEXT("BP_CrosswalkCitizen_C")) Role=TEXT("pedestrian");
                if(!Role.IsNone())SampleNpc(Role,*It,It->GetActorLocation());
                if(Type==TEXT("BP_DeliveryStore_C")) {
                    const auto* Customers=FindFProperty<FArrayProperty>(It->GetClass(),TEXT("WalkingCustomers"));
                    const auto* CustomerField=Customers?CastField<FObjectPropertyBase>(Customers->Inner):nullptr;
                    if(CustomerField) {
                        FScriptArrayHelper Meshes(Customers,Customers->ContainerPtrToValuePtr<void>(*It));
                        for(int32 Index=0;Index<Meshes.Num();++Index) {
                            auto* Mesh=Cast<USceneComponent>(CustomerField->GetObjectPropertyValue(Meshes.GetRawPtr(Index)));
                            if(IsValid(Mesh))SampleNpc(TEXT("shop_customer"),Mesh,Mesh->GetComponentLocation());
                        }
                    }
                }
            }
            if(Type==TEXT("BP_TwoWheelerCitizen_C")) {
                ++Riders;
                const FVector P=It->GetActorLocation();
                if(const auto* Prev=LastRider.Find(*It); Prev && FVector::DistSquaredXY(*Prev,P)>2500.) ++RidersMoving;
                LastRider.Add(*It,P);
            }
            if (Type==TEXT("BP_StationPassenger_C")) {
                ++Passengers;
                const int32 State=Integer(*It,TEXT("State"));
                int32* Old=PreviousPassengerState.Find(*It);
                if(Old && *Old!=State) UE_LOG(LogTemp,Display,TEXT("TransitQA passenger=%s station=%d state=%d->%d bus=%s"),*It->GetName(),Integer(*It,TEXT("Station")),*Old,State,*GetNameSafe(Object(*It,TEXT("BusActor"))));
                PreviousPassengerState.Add(*It,State);
            }
            if(Type.ToString().Contains(TEXT("TransmiStation"))) Stations.Add(Integer(*It,TEXT("StationId")));
            if (Type==TEXT("BP_Traffic_TransMilenio_C")) {
                ++Buses;
                if (Number(*It,TEXT("TransitDwell"))>0.) {
                    ++Dwelling;
                    const int32 Station=Integer(*It,TEXT("TransitLastStation"));
                    const int32* PreviousStation=LastBusStation.Find(*It);
                    if (!PreviousStation || *PreviousStation!=Station) {
                        UE_LOG(LogTemp,Display,TEXT("TransitVisit t=%.1f station=%d bus=%s"),Now,Station,*It->GetName());
                        LastBusStation.Add(*It,Station);
                    }
                }
            }
            if(Type==TEXT("BP_CrosswalkCitizen_C")) {
                auto* Crossing=FindFProperty<FBoolProperty>(It->GetClass(),TEXT("Crossing"));
                const FVector Current=It->GetActorLocation();
                if(Crossing && !Crossing->GetPropertyValue_InContainer(*It)) {
                    const auto* Prev=LastWalkPosition.Find(*It);
                    const bool Moving=Prev && FVector::DistSquaredXY(*Prev,Current)>2500.;
                    Walking+=Moving;
                    if(AuditSidewalks || Moving) {
                        ++OutsideCrossing;
                        FHitResult Hit;
                        FCollisionQueryParams Params(SCENE_QUERY_STAT(BogotaSidewalkAudit),true,*It);
                        bool Road=false, Pavement=false;
                        FString Name;
                        if(World->LineTraceSingleByChannel(Hit,Current+FVector(0,0,20),Current-FVector(0,0,350),ECC_Visibility,Params)) {
                            const auto* Mesh=Cast<UStaticMeshComponent>(Hit.GetComponent());
                            if(Mesh && Mesh->GetStaticMesh()) Name=Mesh->GetStaticMesh()->GetName();
                        }
                        Road=Name.Contains(TEXT("Asphalt")) || Name.Contains(TEXT("RoadSurface"));
                        Pavement=Name.Contains(TEXT("Sidewalk")) || Name.Contains(TEXT("Anden")) ||
                            Name.Contains(TEXT("PedestrianConnection")) || Name.Contains(TEXT("EstacionTransmi"));
                        OnWalkMesh+=Moving && Pavement;
                        UnclassifiedSurface+=!Road&&!Pavement;
                        if(Moving && Now<31. && !Name.IsEmpty())
                            UE_LOG(LogTemp,Display,TEXT("SidewalkQA surface=%s person=%s waypoint=%d pos=%s"),*Name,*It->GetName(),Integer(*It,TEXT("RouteIndex")),*Current.ToString());
                        if(AuditSidewalks && Road) {
                            ++RoadWalkers;
                            if(!WalkersOnRoad.Contains(*It)) {
                                ++RoadBegins;
                                WalkersOnRoad.Add(*It,Now);
                                UE_LOG(LogTemp,Display,TEXT("SidewalkRoad t=%.1f person=%s waypoint=%d moving=%d pos=%s"),
                                    Now,*It->GetName(),Integer(*It,TEXT("RouteIndex")),Moving,*Current.ToString());
                            }
                        } else if(AuditSidewalks) {
                            LeaveRoad(*It);
                        }
                    }
                    LastWalkPosition.Add(*It,Current);
                } else {
                    LastWalkPosition.Remove(*It);
                    if(AuditSidewalks) LeaveRoad(*It);
                }
            }
            if (Type==TEXT("BP_CrosswalkCitizen_C")) { ++People; Walked+=Integer(*It,TEXT("CrossingsCompleted")); }
            else if (Type==TEXT("BP_BogotaSignal_C")) ++Heads;
        }
        for(const auto& Pair:NpcMovement)
            UE_LOG(LogTemp,Display,TEXT("NpcMovement t=%.1f role=%s present=%d moved=%d"),
                Now,*Pair.Key.ToString(),Pair.Value.X,Pair.Value.Y);
        UE_LOG(LogTemp,Display,TEXT("TransitQA t=%.1f stations=%d buses=%d dwelling=%d passengers=%d walkingOutsideCrossing=%d onSidewalkMesh=%d"),Now,Stations.Num(),Buses,Dwelling,Passengers,Walking,OnWalkMesh);
        UE_CLOG(AuditSidewalks,LogTemp,Display,TEXT("SidewalkSample t=%.1f outside=%d onRoad=%d episodes=%d unknown=%d"),
            Now,OutsideCrossing,RoadWalkers,RoadBegins,UnclassifiedSurface);
        UE_LOG(LogTemp,Display,TEXT("TwoWheelQA t=%.1f riders=%d moved=%d"),Now,Riders,RidersMoving);
        UE_LOG(LogTemp,Display,TEXT("TrafficQA t=%.1f frames=%llu ms/frame=%.2f heads=%d people=%d crossings=%d cars=%d gates=%d assigned/moved/avenue%s"),
            Now,Frames,1000.*(Wall-WindowStart)/FMath::Max<uint64>(Frames,1),Heads,People,Walked,Cars->Num(),Gates->Num(),*Counts);
        Frames=0; WindowStart=Wall;
    }
    static bool Captured=false;
    if (!Captured && Now>18. && FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficPhoto"))) {
        FString Output;
        if (FParse::Value(FCommandLine::Get(),TEXT("TrafficPhotoFile="),Output)) {
            FScreenshotRequest::RequestScreenshot(Output,true,false);
            Captured=true;
        }
    }
    if (!DrawLanes.GetValueOnGameThread()) return;
    const auto* GateTypes=ReadArray<int32>(Manager.Get(),TEXT("R5GateCounts"));
    for (int32 I=0;I<Lanes->Num();++I)
    {
        if (!IsValid((*Lanes)[I])) continue;
        auto* Route=(*Lanes)[I]->FindComponentByClass<USplineComponent>();
        if (!Route) continue;
        constexpr auto Space=ESplineCoordinateSpace::World;
        const double Length=Route->GetSplineLength();
        const FVector Lift(0,0,65);
        const FColor Color=FColor::MakeRedToGreenColorFromScalar((I%7)/6.f);
        for (double D=0.;D<Length;D+=600.)
        {
            const FVector P=Route->GetLocationAtDistanceAlongSpline(D,Space)+Lift;
            if (FVector::DistSquaredXY(P,Eye)>FMath::Square(16000.)) continue;
            DrawDebugDirectionalArrow(World,P,Route->GetLocationAtDistanceAlongSpline(FMath::Min(D+600.,Length),Space)+Lift,110.,Color,false,5.1f,0,6.);
        }
        for (int32 G=0;G<Gates->Num();++G)
        {
            if ((*Groups)[G]!=I || Length<1.) continue;
            const double D=FMath::Fmod((*Gates)[G]-450.+Length,Length);
            const FVector P=Route->GetLocationAtDistanceAlongSpline(D,Space)+Lift;
            if (FVector::DistSquaredXY(P,Eye)>FMath::Square(16000.)) continue;
            const FVector Side=Route->GetRightVectorAtDistanceAlongSpline(D,Space)*135.;
            const bool Yield=GateTypes && GateTypes->IsValidIndex(G) && (*GateTypes)[G]==-2;
            DrawDebugLine(World,P-Side,P+Side,Yield?FColor::Yellow:FColor::White,false,5.1f,0,10.);
        }
    }
}
FDelayedAutoRegisterHelper RegisterInspection(EDelayedRegisterRunPhase::EndOfEngineInit,[]
{
    FWorldDelegates::OnWorldPostActorTick.AddStatic(&Inspect);
});
}
#endif
