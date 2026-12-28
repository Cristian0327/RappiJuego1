#include "Engine/StaticMesh.h"
#include "Engine/SkeletalMesh.h"
#include "EngineUtils.h"
#include "TimerManager.h"
#include "UnrealClient.h"
#include "Components/StaticMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/PoseableMeshComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "GameFramework/Character.h"
#include "GameFramework/PlayerController.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "BogotaLaneLibrary.h"
#include "Components/SplineComponent.h"
#include "Components/CapsuleComponent.h"
#include "Camera/CameraActor.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "InputCoreTypes.h"
#include "Modules/ModuleManager.h"
#include "Algo/Find.h"
#include "Algo/Sort.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Kismet/GameplayStatics.h"
namespace {
struct FActorQueryCache {
 uint64 Frame=MAX_uint64;
 FDelegateHandle Spawned,Destroyed;
 TMap<TWeakObjectPtr<UClass>,TArray<TWeakObjectPtr<AActor>>> Entries;
};
TMap<TWeakObjectPtr<UWorld>,FActorQueryCache> ActorQueries;
void ClearActorQueries() {
 for(auto& Pair:ActorQueries) if(auto* World=Pair.Key.Get()) {
  World->RemoveOnActorSpawnedHandler(Pair.Value.Spawned);
  World->RemoveOnActorDestroyedHandler(Pair.Value.Destroyed);
 }
 ActorQueries.Empty();
}
}
namespace {
struct FNode { FBox Bounds{ForceInit}; int32 Left=-1,Right=-1,Begin=0,End=0; };
struct FIndex {
 TArray<FNode> Nodes;
 TArray<FBox> Boxes;
 TArray<int32> Order;
 TMap<FVector,float> ExactKeys;
 FDelegateHandle Changed,Updated;
 bool Dirty=true;
 int32 Build(int32 Begin,int32 End) {
  const int32 Id=Nodes.AddDefaulted();
  FBox Bounds(ForceInit); for(int32 I=Begin;I<End;++I) Bounds+=Boxes[Order[I]];
  Nodes[Id].Bounds=Bounds; Nodes[Id].Begin=Begin; Nodes[Id].End=End;
  if(End-Begin>8) {
   const FVector Extent=Bounds.GetSize(); const int32 Axis=Extent.X>Extent.Y?(Extent.X>Extent.Z?0:2):(Extent.Y>Extent.Z?1:2);
   MakeArrayView(Order.GetData()+Begin,End-Begin).Sort([&](int32 A,int32 B){return Boxes[A].GetCenter()[Axis]<Boxes[B].GetCenter()[Axis];});
   const int32 Mid=(Begin+End)/2;
   const int32 L=Build(Begin,Mid),R=Build(Mid,End); Nodes[Id].Left=L; Nodes[Id].Right=R;
  }
  return Id;
 }
 void Rebuild(const FInterpCurveVector& Curve) {
  Nodes.Reset(); Boxes.Reset(); Order.Reset(); ExactKeys.Reset();
  const int32 N=Curve.Points.Num(), Count=Curve.bIsLooped?N:N-1;
  for(int32 I=0;I<Count;++I) {
   const int32 J=(I+1)%N; const auto& A=Curve.Points[I]; const auto& B=Curve.Points[J];
   const float Dt=J==0?Curve.LoopKeyOffset:B.InVal-A.InVal;
   FBox Box(ForceInit); Box+=A.OutVal; Box+=B.OutVal;
   if(A.InterpMode!=CIM_Linear && A.InterpMode!=CIM_Constant) {
    Box+=A.OutVal+A.LeaveTangent*(Dt/3.0f); Box+=B.OutVal-B.ArriveTangent*(Dt/3.0f);
   }
   Boxes.Add(Box.ExpandBy(0.1)); Order.Add(I);
  }
  if(Count>0) Build(0,Count); Dirty=false;
 }
};
TMap<TWeakObjectPtr<USplineComponent>,TSharedPtr<FIndex>> LaneIndices;
void ClearIndices() {
 for(auto& Pair:LaneIndices) if(auto* S=Pair.Key.Get()) {
  S->GetOnSplineChanged().Remove(Pair.Value->Changed);
  S->GetOnSplineUpdated().Remove(Pair.Value->Updated);
 }
 LaneIndices.Empty();
}
float Query(USplineComponent* Route,const FVector& Position) {
 if(!IsValid(Route)) return 0.f;
 if(!IsInGameThread()) return Route->FindInputKeyClosestToWorldLocation(Position);
 auto& Ptr=LaneIndices.FindOrAdd(Route);
 if(!Ptr) {
  Ptr=MakeShared<FIndex>(); TWeakPtr<FIndex> Weak=Ptr;
  auto Invalidate=[Weak](){if(auto P=Weak.Pin()) P->Dirty=true;};
  Ptr->Changed=Route->GetOnSplineChanged().AddLambda(Invalidate);
  Ptr->Updated=Route->GetOnSplineUpdated().AddLambda(Invalidate);
  for(auto It=LaneIndices.CreateIterator();It;++It) if(!It.Key().IsValid()) It.RemoveCurrent();
 }
 FIndex& Index=*Ptr;
 const auto& Curve=static_cast<const USplineComponent*>(Route)->GetSplinePointsPosition();
 if(Index.Dirty) Index.Rebuild(Curve);
 if(Index.Nodes.IsEmpty()) return Route->FindInputKeyClosestToWorldLocation(Position);
 const FVector Local=Route->GetComponentTransform().InverseTransformPosition(Position);
 if(const float* Cached=Index.ExactKeys.Find(Local)) return *Cached;
 float BestDistance=0.f; float BestKey=Curve.FindNearestOnSegment(Local,0,BestDistance); int32 BestSegment=0;
 TArray<int32,TInlineAllocator<64>> Stack; Stack.Add(0);
 while(!Stack.IsEmpty()) {
  const FNode& Node=Index.Nodes[Stack.Pop(EAllowShrinking::No)];
  // Float conversion mirrors the engine's distance comparison, retaining equal-distance candidates.
  if(static_cast<float>(Node.Bounds.ComputeSquaredDistanceToPoint(Local))>BestDistance) continue;
  if(Node.Left<0) {
   for(int32 I=Node.Begin;I<Node.End;++I) {
    const int32 Segment=Index.Order[I]; if(Segment==0) continue;
    float Distance; const float Key=Curve.FindNearestOnSegment(Local,Segment,Distance);
    if(Distance<BestDistance || (Distance==BestDistance && Segment<BestSegment)) {BestDistance=Distance; BestKey=Key; BestSegment=Segment;}
   }
  } else {
   const double L=Index.Nodes[Node.Left].Bounds.ComputeSquaredDistanceToPoint(Local),R=Index.Nodes[Node.Right].Bounds.ComputeSquaredDistanceToPoint(Local);
   Stack.Add(L<R?Node.Right:Node.Left); Stack.Add(L<R?Node.Left:Node.Right);
  }
 }
 if(Index.ExactKeys.Num()>=1024) Index.ExactKeys.Reset();
 Index.ExactKeys.Add(Local,BestKey); return BestKey;
}
}
float UBogotaLaneLibrary::ClosestInputKey(USplineComponent* Route,FVector Position) { return Query(Route,Position); }
float UBogotaLaneLibrary::ClosestDistance(USplineComponent* Route,FVector Position) { return IsValid(Route)?Route->GetDistanceAlongSplineAtSplineInputKey(Query(Route,Position)):0.f; }
namespace BusRig { void Tick(UWorld*,ELevelTick,float); }
class FBogotaRuntimeModule : public IModuleInterface {
 FDelegateHandle BusPose;
public:
 virtual void StartupModule() override {
  BusPose=FWorldDelegates::OnWorldPostActorTick.AddStatic(&BusRig::Tick);
 }
 virtual void ShutdownModule() override {
  FWorldDelegates::OnWorldPostActorTick.Remove(BusPose);
  ClearActorQueries(); ClearIndices();
 }
};
IMPLEMENT_MODULE(FBogotaRuntimeModule,BogotaRuntime)

int32 UBogotaLaneLibrary::NearestPoint(const TArray<FVector>& Points,FVector Position) {
 double Best=100000000000.0; int32 BestIndex=0;
 for(int32 I=0;I<Points.Num();++I) {
  const FVector D=Points[I]-Position; const double Distance=FMath::Sqrt(D.X*D.X+D.Y*D.Y);
  if(Distance<Best) { Best=Distance; BestIndex=I; }
 }
 return BestIndex;
}
FVector2D UBogotaLaneLibrary::ProjectMapPoint(FVector Position,FVector Center,bool FullMap,double FullSpanX,double FullSpanY,double MiniSpanX,double MiniSpanY) {
 const double SpanX=FullMap?FullSpanX:MiniSpanX,SpanY=FullMap?FullSpanY:MiniSpanY;
 return FVector2D(0.5+(Position.Y-Center.Y)/SpanY,0.5-(Position.X-Center.X)/SpanX);
}

void UBogotaLaneLibrary::GetActorsOfClassCached(const UObject* WorldContextObject,TSubclassOf<AActor> ActorClass,TArray<AActor*>& OutActors) {
 OutActors.Reset();
 UWorld* World=GEngine?GEngine->GetWorldFromContextObject(WorldContextObject,EGetWorldErrorMode::ReturnNull):nullptr;
 if(!World || !ActorClass) return;
 if(!IsInGameThread()) {UGameplayStatics::GetAllActorsOfClass(WorldContextObject,ActorClass,OutActors);return;}
 const TWeakObjectPtr<UWorld> Key=World;
 if(!ActorQueries.Contains(Key)) {
  for(auto It=ActorQueries.CreateIterator();It;++It) if(!It.Key().IsValid()) It.RemoveCurrent();
  FActorQueryCache& NewCache=ActorQueries.Add(Key);
  auto Invalidate=[Key](AActor*){if(auto* Cache=ActorQueries.Find(Key)) Cache->Entries.Reset();};
  NewCache.Spawned=World->AddOnActorSpawnedHandler(FOnActorSpawned::FDelegate::CreateLambda(Invalidate));
  NewCache.Destroyed=World->AddOnActorDestroyedHandler(FOnActorDestroyed::FDelegate::CreateLambda(Invalidate));
 }
 FActorQueryCache& Cache=ActorQueries.FindChecked(Key);
 if(Cache.Frame!=GFrameCounter) {Cache.Entries.Reset();Cache.Frame=GFrameCounter;}
 TArray<TWeakObjectPtr<AActor>>* Found=Cache.Entries.Find(ActorClass.Get());
 if(!Found) {
  UGameplayStatics::GetAllActorsOfClass(WorldContextObject,ActorClass,OutActors);
  TArray<TWeakObjectPtr<AActor>>& Entry=Cache.Entries.Add(ActorClass.Get());Entry.Reserve(OutActors.Num());
  for(AActor* Actor:OutActors) Entry.Add(Actor);
 } else {
  OutActors.Reserve(Found->Num());for(const auto& Weak:*Found) if(AActor* Actor=Weak.Get()) OutActors.Add(Actor);
 }
}
void UBogotaLaneLibrary::StaggerActorTick(AActor* Actor,float Interval,int32 Index,int32 Count) {
 if(!IsValid(Actor) || !IsInGameThread()) return;
 if(Interval<=0.f || Count<=1) {Actor->SetActorTickInterval(Interval);return;}
 // Change only the next due time; subsequent ticks retain their original interval.
 FActorTickFunction& Tick=Actor->PrimaryActorTick;
 const float Phase=FMath::Clamp((static_cast<float>(Index)+0.5f)/static_cast<float>(Count),0.001f,1.f);
 Tick.UpdateTickIntervalAndCoolDown(Interval*Phase);
 Tick.TickInterval=Interval;
}
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "GameFramework/Pawn.h"
#include <limits>
#include "Engine/World.h"
int32 UBogotaLaneLibrary::UpdatePrecipitationDrops(UInstancedStaticMeshComponent* Mesh,TArray<FVector>& Points,TArray<double>& Floors,double Dt,FVector Eye,bool Relocate,int32 VisibleCount,bool Hail) {
 if(!IsValid(Mesh)||!Mesh->GetWorld()||!IsInGameThread())return 0;
 const int32 Total=Mesh->GetInstanceCount(),Active=FMath::Clamp(VisibleCount,0,Total);
 Points.SetNum(Total);Floors.SetNum(Total);
 TArray<FTransform> Transforms;Transforms.SetNum(Total);
 FCollisionQueryParams Query(SCENE_QUERY_STAT(BogotaRainRoof),false,Mesh->GetOwner());
 if(APawn* Pawn=UGameplayStatics::GetPlayerPawn(Mesh,0))Query.AddIgnoredActor(Pawn);
 const double Top=Eye.Z+(Hail?2500.0:2300.0),Bottom=Eye.Z-3500.0,Margin=Hail?10.0:25.0;
 const FVector Velocity=Hail?FVector(-190,70,-2700):FVector(-110,45,-1600);
 const FVector Size=Hail?FVector(.055,.055,.055):FVector(.025,.025,.45);
 const FQuat Rotation=Hail?FQuat::Identity:FRotator(0,0,-4).Quaternion();
 const double Step=FMath::Clamp(Dt,0.0,.1);int32 Traces=0;const int32 Budget=Hail?16:64;
 for(int32 I=0;I<Total;++I){
  if(I>=Active){Transforms[I]=FTransform(FQuat::Identity,Points[I],FVector::ZeroVector);continue;}
  FVector& Point=Points[I];double& Floor=Floors[I];
  const bool Respawn=Relocate||!FMath::IsFinite(Floor)||Point.Z<Floor+Margin||FMath::Abs(Point.X-Eye.X)>2200.0||FMath::Abs(Point.Y-Eye.Y)>2200.0;
  if(Respawn){
   // Pending drops stay hidden until their roof query fits the frame's budget.
   if(Traces>=Budget){Floor=std::numeric_limits<double>::infinity();Transforms[I]=FTransform(FQuat::Identity,Point,FVector::ZeroVector);continue;}
   Point=Eye+FVector(FMath::FRandRange(-2100.f,2100.f),FMath::FRandRange(-2100.f,2100.f),FMath::FRandRange(300.f,Hail?2300.f:2100.f));
   FHitResult Hit;++Traces;
   Floor=Mesh->GetWorld()->LineTraceSingleByChannel(Hit,FVector(Point.X,Point.Y,Top),FVector(Point.X,Point.Y,Bottom),ECC_Visibility,Query)?Hit.ImpactPoint.Z:0.0;
   if(Relocate||!FMath::IsFinite(Floor))Point.Z=FMath::FRandRange(FMath::Min(Floor+50.0,Top),Top);
  }
  Point+=Velocity*Step;
  Transforms[I]=FTransform(Rotation,Point,Point.Z>Floor+Margin?Size:FVector::ZeroVector);
 }
 if(Total>0)Mesh->BatchUpdateInstancesTransforms(0,Transforms,false,true,true);
 return Traces;
}
void UBogotaLaneLibrary::DrawProjectedRoads(FPaintContext& Context,const TArray<FVector>& Starts,const TArray<FVector>& Ends,FVector Center,bool FullMap,FVector2D Origin,FVector2D Size,double FullSpanX,double FullSpanY,double MiniSpanX,double MiniSpanY) {
 auto Inside=[](FVector2D P){return P.X>=0.0 && P.X<=1.0 && P.Y>=0.0 && P.Y<=1.0;};
 auto Pixel=[&](FVector2D P){return Origin+FVector2D(FMath::Clamp(P.X,0.015,0.985)*Size.X,FMath::Clamp(P.Y,0.015,0.985)*Size.Y);};
 const FLinearColor Color(0.38f,0.49f,0.53f,1.f);
 for(int32 I=0;I<FMath::Min(Starts.Num(),Ends.Num());++I) {
  FVector2D A=ProjectMapPoint(Starts[I],Center,FullMap,FullSpanX,FullSpanY,MiniSpanX,MiniSpanY);
  FVector2D B=ProjectMapPoint(Ends[I],Center,FullMap,FullSpanX,FullSpanY,MiniSpanX,MiniSpanY);
  if(Inside(A)||Inside(B)) UWidgetBlueprintLibrary::DrawLine(Context,Pixel(A),Pixel(B),Color,false,5.f);
 }
}


#include "Engine/LevelStreaming.h"
#include "HAL/PlatformMemory.h"
int32 UBogotaLaneLibrary::MaintainSectorCache(const UObject* WorldContextObject,const TArray<FName>& SectorNames,int32 MaximumCached){
 if(!IsInGameThread()||!GEngine)return 0;UWorld* World=GEngine->GetWorldFromContextObject(WorldContextObject,EGetWorldErrorMode::ReturnNull);if(!World||!World->IsGameWorld())return 0;
 static TMap<TWeakObjectPtr<UWorld>,TMap<FName,double>> Histories;for(auto It=Histories.CreateIterator();It;++It)if(!It.Key().IsValid())It.RemoveCurrent();auto& History=Histories.FindOrAdd(World);const double Now=FPlatformTime::Seconds();
 const uint64 Available=FPlatformMemory::GetStats().AvailablePhysical;int32 Budget=FMath::Clamp(MaximumCached,0,6);if(Available<2ull*1024*1024*1024)Budget=0;else if(Available<4ull*1024*1024*1024)Budget=FMath::Min(Budget,2);
 struct FCandidate{ULevelStreaming* Level;double Last;};TArray<FCandidate> Candidates;
 for(FName Name:SectorNames)if(ULevelStreaming* Level=UGameplayStatics::GetStreamingLevel(World,Name)){
  if(Level->GetShouldBeVisibleFlag()){History.Add(Name,Now);continue;}
  if(Level->GetLoadedLevel()){if(const double* Last=History.Find(Name))Candidates.Add({Level,*Last});}
 }
 Candidates.Sort([](const FCandidate& A,const FCandidate& B){return A.Last>B.Last;});int32 Kept=0;
 for(const FCandidate& C:Candidates){const bool Keep=Kept<Budget;C.Level->SetShouldBeLoaded(Keep);if(Keep)++Kept;}
 return Kept;
}

void UBogotaLaneLibrary::CopyVectorRange(const TArray<FVector>& Source,int32 Start,int32 Count,TArray<FVector>& Destination){
 Destination.Reset(); if(Start<0 || Count<0 || Start>Source.Num() || Count>Source.Num()-Start)return; Destination.Append(Source.GetData()+Start,Count);
}
double UBogotaLaneLibrary::RouteSignalLimit(const TArray<int32>& GateLanes,const TArray<double>& GateDistances,const TArray<int32>& GateCounts,const TArray<bool>& Green,int32 Group,double Distance,double Length,double HalfLength,double AvailableRoom,bool CheckExit){
 if(Length<=0 || GateLanes.Num()!=GateDistances.Num() || GateCounts.Num()!=GateLanes.Num() || Green.Num()!=GateLanes.Num())return 0.;
 double Limit=1.e8;
 for(int32 I=0;I<GateLanes.Num();++I){if(GateLanes[I]!=Group || GateCounts[I]==-2)continue;const double Ahead=FMath::Fmod(GateDistances[I]-Distance+Length,Length);const double Gap=Ahead-HalfLength-450.;if(Gap>=-30. && !Green[I])Limit=FMath::Min(Limit,Gap);}
 if(CheckExit){AvailableRoom=FMath::Min(AvailableRoom,Limit);for(int32 I=0;I<GateLanes.Num();++I){if(GateLanes[I]!=Group || GateCounts[I]<=0)continue;const double Gap=FMath::Fmod(GateDistances[I]-Distance+Length,Length)-HalfLength-450.;if(Gap>=-30. && Gap<Limit && AvailableRoom<Gap+2.*HalfLength+700.)Limit=Gap;}}
 return FMath::Max(0.,Limit);
}
#include "UObject/UnrealType.h"
#include "UObject/StructOnScope.h"
namespace {
TMap<TWeakObjectPtr<AActor>,TArray<double>> StopLines;
const FVector NorthAvenueCrosswalk(-4400.,43045.,0.);
const FVector NorthwestCrosswalk(-16238.,29694.,22.);
const FVector UpperAvenueCrosswalk(9001.77,28588.90,22.);
const FVector CentralAvenueCrosswalk(6670.,-7155.,22.);
const FVector NorthStationCrosswalk(-4050.,39400.,22.);
const FVector EastJunctionCrosswalk(28000.,-13720.,22.);
const FVector WestTransitCrosswalk(-22170.,17708.,22.);
struct FJunctionSpan {
 double Gate, Width;
 int32 ConflictArea=INDEX_NONE;
 bool CrosswalkOnly=false;
};
TMap<TWeakObjectPtr<AActor>,TArray<FJunctionSpan>> JunctionSpans;
struct FMerge { FVector Offset; double Travel=0.; };
TMap<TWeakObjectPtr<AActor>,FMerge> Merges;
struct FPlatformMerge {
 double Start,Stop;
 FVector Position;
 bool Reserved=true;
};
TMap<TWeakObjectPtr<AActor>,TArray<FPlatformMerge>> PlatformMerges;
// These opposing spline visits share a stretch of road. Keep cars from
// joining midway, after the entrance sensor, while another vehicle owns it.
const FVector EasternBusBend(21000.,8350.,0.);
constexpr double EasternBusRadius=5300.;
bool InsideEasternBusBend(const FVector& Point) {
 static const bool Districts=FParse::Param(FCommandLine::Get(),TEXT("BogotaDistrictTraffic"));
 return Districts && FVector::DistSquaredXY(Point,EasternBusBend)<FMath::Square(EasternBusRadius+400.);
}
bool MergeStretch(AActor* Lane,USplineComponent* Route,double At) {
 if(At<1400. || At+3200.>Route->GetSplineLength())return false;
 if(InsideEasternBusBend(Route->GetLocationAtDistanceAlongSpline(At,ESplineCoordinateSpace::World)))return false;
 if(const auto* Lines=StopLines.Find(Lane)) for(double Gate:*Lines)
  if(Gate>At-1400. && Gate<At+3200.)return false;
 return true;
}
bool ParallelStretch(USplineComponent* A,double At,USplineComponent* B,double Bt) {
 constexpr auto Space=ESplineCoordinateSpace::World;
 const FVector Delta=A->GetLocationAtDistanceAlongSpline(At,Space)-B->GetLocationAtDistanceAlongSpline(Bt,Space);
 const FVector F=A->GetDirectionAtDistanceAlongSpline(At,Space).GetSafeNormal2D(),R(-F.Y,F.X,0.);
 return FMath::Abs(Delta.Z)<60. && FMath::Abs(Delta.Dot(F))<30. &&
  FMath::Abs(Delta.Dot(R))>=240. && FMath::Abs(Delta.Dot(R))<=590. &&
  FVector::DistSquared(A->GetLocationAtDistanceAlongSpline(At+2200.,Space)-B->GetLocationAtDistanceAlongSpline(Bt+2200.,Space),Delta)<=2500.;
}
// Returning vehicles already past the merge point may clear the platform.
// New discretionary entries into its approach are suppressed.
double PlatformGap(AActor* Lane,double At,double Length,bool& Restricted,bool OnlyReserved=false) {
 double Limit=1.e8;Restricted=false;
 if(const auto* Marks=PlatformMerges.Find(Lane)) for(const auto& Mark:*Marks) {
  if(OnlyReserved && !Mark.Reserved)continue;
  const double Gap=FMath::Fmod(Mark.Start-At+Length,Length);
  if(Gap<9000. || Length-Gap<1.) {Restricted=true;Limit=FMath::Min(Limit,Length-Gap<1.?0.:Gap);}
  const double Passed=FMath::Fmod(At-Mark.Start+Length,Length);
  if(Passed<=FMath::Fmod(Mark.Stop-Mark.Start+Length,Length)+1800.)Restricted=true;
 }
 return Limit;
}
struct FVehicleFields {
 FStructProperty *Previous,*Next;
 FDoubleProperty *Yaw,*NextYaw,*HalfLength,*HalfWidth,*Speed;
 FBoolProperty *Player,*Parked;
 FVehicleFields(UClass* C){Previous=FindFProperty<FStructProperty>(C,TEXT("PreviousPosition"));Next=FindFProperty<FStructProperty>(C,TEXT("NextPosition"));Yaw=FindFProperty<FDoubleProperty>(C,TEXT("PreviousYaw"));NextYaw=FindFProperty<FDoubleProperty>(C,TEXT("NextYaw"));HalfLength=FindFProperty<FDoubleProperty>(C,TEXT("HalfLength"));HalfWidth=FindFProperty<FDoubleProperty>(C,TEXT("HalfWidth"));Speed=FindFProperty<FDoubleProperty>(C,TEXT("Speed"));Player=FindFProperty<FBoolProperty>(C,TEXT("PlayerControlled"));Parked=FindFProperty<FBoolProperty>(C,TEXT("Parked"));}
 bool Valid()const{return Previous&&Next&&Yaw&&NextYaw&&HalfLength&&HalfWidth&&Speed&&Player&&Parked;}
};
template<typename FieldSet>
FieldSet& CachedFields(UClass* Class)
{
    // A new world can load a Blueprint class at the same address as a collected class.
    static TMap<TWeakObjectPtr<UClass>, TUniquePtr<FieldSet>> Cache;
    const TWeakObjectPtr<UClass> Key(Class);
    if (const auto* Existing = Cache.Find(Key)) return **Existing;
    for (auto It = Cache.CreateIterator(); It; ++It)
        if (!It.Key().IsValid()) It.RemoveCurrent();
    return *Cache.Add(Key, MakeUnique<FieldSet>(Class));
}

FVehicleFields& Fields(AActor* Actor)
{
    return CachedFields<FVehicleFields>(Actor->GetClass());
}
double D(FDoubleProperty* P,AActor* A){return P->GetPropertyValue_InContainer(A);}
FVector V(FStructProperty* P,AActor* A){return *P->ContainerPtrToValuePtr<FVector>(A);}
FVector Axis(double Yaw){double R=FMath::DegreesToRadians(Yaw);return FVector(FMath::Cos(R),FMath::Sin(R),0);}
}
namespace {
template<typename T>
TArray<T>* TrafficArray(AActor* Actor,const TCHAR* Name);
}
#include "BogotaMotoTracking.inl"
namespace BusRig {
struct FTail {
 FVector Origin,Center,Direction;
 double HalfLength,HalfWidth;
};
static TMap<TWeakObjectPtr<AActor>,FTail> Tails;
}
double UBogotaLaneLibrary::ClampRouteStep(AActor* Visitor,double RequestedStep){
 CSV_SCOPED_TIMING_STAT_EXCLUSIVE(BogotaRouteCollision);
 if(!IsValid(Visitor)||RequestedStep<=0.)return 0.;auto& A=Fields(Visitor);if(!A.Valid())return 0.;
 auto Object=[](UObject* X,const TCHAR* N)->UObject*{auto P=FindFProperty<FObjectPropertyBase>(X->GetClass(),N);return P?P->GetObjectPropertyValue_InContainer(X):nullptr;};
 UObject* Lane=Object(Visitor,TEXT("Lane"));if(!IsValid(Lane))return 0.;USplineComponent* Route=Cast<USplineComponent>(Object(Lane,TEXT("Route")));if(!Route)return 0.;
 auto DistanceProperty=FindFProperty<FDoubleProperty>(Visitor->GetClass(),TEXT("Distance"));if(!DistanceProperty)return 0.;double Distance=DistanceProperty->GetPropertyValue_InContainer(Visitor),Length=Route->GetSplineLength();if(Length<=0.)return 0.;
 struct FBody {FVector P,F,R;double L,W,EX,EY;FBody(FVector InP,FVector InF,double InL,double InW):P(InP),F(InF),R(-InF.Y,InF.X,0),L(InL),W(InW),EX(FMath::Abs(InF.X)*InL+FMath::Abs(InF.Y)*InW),EY(FMath::Abs(InF.Y)*InL+FMath::Abs(InF.X)*InW){}};
 struct FReservation {double Time=0.,Start=0.,Horizon=0.,Gate=-1.;TWeakObjectPtr<UObject> Lane;uint32 Generation=0;TArray<FBody> Bodies;};
 struct FGridBody {TWeakObjectPtr<AActor> Owner;uint32 Generation;FBody Shape;};
 struct FHeadway {TWeakObjectPtr<UObject> Lane;double Distance=0.,Value=0.,Time=-100.;};
 static TWeakObjectPtr<UWorld> World;static uint64 Frame=MAX_uint64;static TMap<TWeakObjectPtr<AActor>,FReservation> Reservations;static TArray<FGridBody> Bodies;static TMap<FIntPoint,TArray<int32>> Grid;static TMap<TWeakObjectPtr<AActor>,FHeadway> Headways;
 if(World.Get()!=Visitor->GetWorld()){World=Visitor->GetWorld();Reservations.Reset();Headways.Reset();Frame=MAX_uint64;}
 double Now=Visitor->GetWorld()->GetTimeSeconds();
 const bool IsHeadway=RequestedStep==5000.;
 const bool TwoWheels=MotoTracking::Riders.Contains(Visitor);
 if(IsHeadway){auto* Cached=Headways.Find(Visitor);if(Cached&&Cached->Lane.Get()==Lane&&Now>=Cached->Time&&Now-Cached->Time<(TwoWheels && Cached->Value<900.?.16:.4)){double Advance=FMath::Fmod(Distance-Cached->Distance+Length,Length);if(Advance<600.)return FMath::Max(0.,Cached->Value-Advance);}}
 auto AddGrid=[&](AActor* Owner,const FReservation& Reservation){
  UObject* OwnerLane=Object(Owner,TEXT("Lane"));
  if(OwnerLane!=Reservation.Lane.Get()) return;
  auto* OwnerRoute=Cast<USplineComponent>(Object(OwnerLane,TEXT("Route")));
  auto* OwnerDistance=FindFProperty<FDoubleProperty>(Owner->GetClass(),TEXT("Distance"));
  if(!OwnerRoute || !OwnerDistance || OwnerRoute->GetSplineLength()<=0.) return;
  const double Advance=FMath::Fmod(OwnerDistance->GetPropertyValue_InContainer(Owner)-Reservation.Start+OwnerRoute->GetSplineLength(),OwnerRoute->GetSplineLength());
  for(int32 SampleIndex=0;SampleIndex<Reservation.Bodies.Num();++SampleIndex){
   const double SampleDistance=Reservation.Horizon*SampleIndex/FMath::Max(1,Reservation.Bodies.Num()-1);
   // Physical bodies protect the rear. Reserve only the remaining movement.
   if(SampleDistance+250.<Advance) continue;
   const FBody& B=Reservation.Bodies[SampleIndex];int32 Index=Bodies.Add({Owner,Reservation.Generation,B});double X=FMath::Abs(B.F.X)*B.L+FMath::Abs(B.F.Y)*B.W,Y=FMath::Abs(B.F.Y)*B.L+FMath::Abs(B.F.X)*B.W;for(int32 I=FMath::FloorToInt((B.P.X-X)/1000.);I<=FMath::FloorToInt((B.P.X+X)/1000.);++I)for(int32 J=FMath::FloorToInt((B.P.Y-Y)/1000.);J<=FMath::FloorToInt((B.P.Y+Y)/1000.);++J)Grid.FindOrAdd(FIntPoint(I,J)).Add(Index);}};
 if(Frame!=GFrameCounter){Frame=GFrameCounter;Bodies.Reset();Grid.Reset();for(auto It=Reservations.CreateIterator();It;++It){AActor* Owner=It.Key().Get();if(!IsValid(Owner)||Now-It.Value().Time>1.5){It.RemoveCurrent();continue;}AddGrid(Owner,It.Value());}}
 static TWeakObjectPtr<UClass> Base;
 if (!Base.IsValid())
  Base = LoadClass<AActor>(nullptr, TEXT("/Game/World/BlueprintWorld/Traffic/BP_TrafficVehicle.BP_TrafficVehicle_C"));
 TArray<AActor*> All;
 GetActorsOfClassCached(Visitor, Base.Get(), All);
 FVector Start=V(A.Next,Visitor),Forward=Axis(D(A.NextYaw,Visitor));
 const double HalfLength=D(A.HalfLength,Visitor);
 double Horizon=2.*HalfLength+800.;
 double EntranceHorizon=0.;
 double ExitClearance=0.;
 double EntranceGate=-1.;
 int32 ConflictArea=INDEX_NONE;
 bool AtEntrance=false;
 if(RequestedStep<=600.) if(const auto* Spans=JunctionSpans.Find(Cast<AActor>(Lane))) {
  for(const FJunctionSpan& Span:*Spans) {
   const double Gap=FMath::Fmod(Span.Gate-Distance+Length,Length)-450.-HalfLength;
   if(Gap>=-30. && Gap<=RequestedStep+30.) {
    AtEntrance=true;
    if(Span.ConflictArea!=INDEX_NONE)ConflictArea=Span.ConflictArea;
    const double FarEdge=Gap+450.+Span.Width;
    const double RearClearance=FarEdge+HalfLength+150.;
    if(EntranceGate<0. || RearClearance>ExitClearance)EntranceGate=Span.Gate;
    ExitClearance=FMath::Max(ExitClearance,RearClearance);
    // At this crosswalk, reserve through the space the rear needs to clear
    // the stripes. A junction still needs its longer conflict reservation.
    const double SpanHorizon=Span.CrosswalkOnly?RearClearance:FMath::Max(Horizon,RearClearance+HalfLength);
    EntranceHorizon=FMath::Max(EntranceHorizon,SpanHorizon);
   }
  }
 }
 if(AtEntrance)Horizon=EntranceHorizon;
 const double Radius=D(A.HalfLength,Visitor)+D(A.HalfWidth,Visitor)+FMath::Max(RequestedStep,Horizon)+100.;
 TArray<AActor*,TInlineAllocator<24>> Near;
 for(AActor* Other:All){if(!IsValid(Other)||Other==Visitor)continue;auto& B=Fields(Other);if(B.Valid()&&FVector::DistSquaredXY(Start,V(B.Next,Other))<FMath::Square(Radius+D(B.HalfLength,Other)+D(B.HalfWidth,Other)))Near.Add(Other);}
 auto Compatible = [&](AActor* Other) {
  UObject* OtherLane = Object(Other, TEXT("Lane"));
  if (!IsValid(OtherLane)) return false;

  auto& OtherFields = Fields(Other);
  if(OtherLane==Lane) {
   static const bool SeparateRouteVisits=FParse::Param(FCommandLine::Get(),TEXT("BogotaUncontrolledConflicts"));
   if(!SeparateRouteVisits)return true;
   const auto* OtherDistance=FindFProperty<FDoubleProperty>(Other->GetClass(),TEXT("Distance"));
   if(!OtherDistance)return false;
   const double Ahead=FMath::Fmod(OtherDistance->GetPropertyValue_InContainer(Other)-Distance+Length,Length);
   return FMath::Min(Ahead,Length-Ahead)<Horizon+D(OtherFields.HalfLength,Other)+600.;
  }
  const FVector Position = V(OtherFields.Next, Other);
  const FVector Heading = Axis(D(OtherFields.NextYaw, Other));
  const FVector Delta = Position - Start;
  const bool FollowingBehind = FVector::DotProduct(Delta, Forward) < -50.
   && FVector::DotProduct(Forward, Heading) > .95
   && FMath::Abs(Delta.X * Forward.Y - Delta.Y * Forward.X) < 100.;
  if (FollowingBehind) return true;
  if (OtherFields.Player->GetPropertyValue_InContainer(Other) || OtherFields.Parked->GetPropertyValue_InContainer(Other)) return false;
  if (Delta.SizeSquared2D() > FMath::Square(Horizon + D(OtherFields.HalfLength, Other) + 100.)) return false;

  // A different route can join the same physical lane. Treat its downstream
  // traffic as a lead vehicle. The physical body still limits every movement.
  const double Mapped = ClosestDistance(Route, Position);
  const double Ahead = FMath::Fmod(Mapped - Distance + Length, Length);
  if (Ahead <= 0. || Ahead > Horizon + D(OtherFields.HalfLength, Other)) return false;
  const FVector RoutePosition = Route->GetLocationAtDistanceAlongSpline(Mapped, ESplineCoordinateSpace::World);
  const FVector RouteHeading = Route->GetDirectionAtDistanceAlongSpline(Mapped, ESplineCoordinateSpace::World);
  return FVector::DistSquaredXY(Position, RoutePosition) < FMath::Square(100.)
   && FVector::DotProduct(RouteHeading, Heading) > .98;
 };
 struct FObstacle {FBody Next,Previous;bool Compatible;AActor* Owner;};TArray<FObstacle,TInlineAllocator<24>> Obstacles;
 for(AActor* Other:Near){auto& B=Fields(Other);Obstacles.Add({{V(B.Next,Other),Axis(D(B.NextYaw,Other)),D(B.HalfLength,Other)+8.,D(B.HalfWidth,Other)+5.},{V(B.Previous,Other),Axis(D(B.Yaw,Other)),D(B.HalfLength,Other)+8.,D(B.HalfWidth,Other)+5.},Compatible(Other),Other});}
 // The original rectangular envelope can leave the articulated rear exposed
 // on the inside of a bend. Keep following cars behind both interpolated poses.
 if(!BusRig::Tails.IsEmpty())for(AActor* Other:Near) {
  const auto* Tail=BusRig::Tails.Find(Other);
  if(!Tail || Forward.Dot(Tail->Direction)<.45 || (Tail->Center-Start).Dot(Tail->Direction)<0.)continue;
  const FVector Advance=V(Fields(Other).Next,Other)-Tail->Origin;
  if(Advance.SizeSquared2D()>FMath::Square(350.))continue;
  Obstacles.Add({{Tail->Center+Advance,Tail->Direction,Tail->HalfLength,Tail->HalfWidth},
                 {Tail->Center,Tail->Direction,Tail->HalfLength,Tail->HalfWidth},true,Other});
 }
 TMap<TWeakObjectPtr<AActor>,bool> OwnerAllowed;
 auto Overlap=[](const FBody& A,const FBody& B){FVector Delta=B.P-A.P;if(FMath::Abs(Delta.X)>=A.EX+B.EX||FMath::Abs(Delta.Y)>=A.EY+B.EY)return false;auto Dot=[](FVector A,FVector B){return A.X*B.X+A.Y*B.Y;};for(FVector Axis:{A.F,A.R,B.F,B.R}){double E=A.L*FMath::Abs(Dot(A.F,Axis))+A.W*FMath::Abs(Dot(A.R,Axis))+B.L*FMath::Abs(Dot(B.F,Axis))+B.W*FMath::Abs(Dot(B.R,Axis));if(FMath::Abs(Dot(Delta,Axis))>=E)return false;}return true;};
 static const bool SweepMerge=FParse::Param(FCommandLine::Get(),TEXT("BogotaMergeTrajectory"));
 const auto* Merge=SweepMerge?Merges.Find(Visitor):nullptr;
 auto At=[&](double Step,double ExtraLength,double ExtraWidth){
  const double Dst=FMath::Fmod(Distance+Step,Length);
  FVector Position=Route->GetLocationAtDistanceAlongSpline(Dst,ESplineCoordinateSpace::World);
  FVector Heading=Route->GetDirectionAtDistanceAlongSpline(Dst,ESplineCoordinateSpace::World).GetSafeNormal2D();
  if(Merge) {
   const double U=FMath::Clamp((Merge->Travel+Step)/1600.,0.,1.);
   Position+=Merge->Offset*(1.-U*U*(3.-2.*U));
   Heading=(Heading-Merge->Offset*(6.*U*(1.-U)/1600.)).GetSafeNormal2D();
  }
  return FBody{Position,Heading,D(A.HalfLength,Visitor)+ExtraLength,D(A.HalfWidth,Visitor)+ExtraWidth};
 };
 AActor* BlockingActor=nullptr;
 const TCHAR* BlockingReason=TEXT("none");
 auto TraceHold=[&]() {
  if(RequestedStep>600. || !FParse::Param(FCommandLine::Get(),TEXT("BogotaStopAudit"))) return;
  static TMap<TWeakObjectPtr<AActor>,double> NextReport;
  if(Now<NextReport.FindRef(Visitor)) return;
  NextReport.Add(Visitor,Now+10.);
  UE_LOG(LogTemp,Display,TEXT("RouteBlock car=%s blocker=%s reason=%s entrance=%d horizon=%.0f x=%.0f y=%.0f"),
   *Visitor->GetName(),*GetNameSafe(BlockingActor),BlockingReason,AtEntrance?1:0,Horizon,Start.X,Start.Y);
 };
 auto Solve=[&](double Request,bool ConflictOnly){int32 Steps=FMath::Max(1,FMath::CeilToInt(Request/(TwoWheels && IsHeadway?35.:(Request>600.?100.:35.))));double Safe=0.;for(int32 I=1;I<=Steps;++I){double Step=Request*I/Steps;FBody Candidate=At(Step,8.,5.);bool Blocked=false;
  for(const FObstacle& B:Obstacles){
   if((ConflictOnly&&B.Compatible)||FMath::Abs(Candidate.P.Z-B.Next.P.Z)>260.)continue;
   if(Overlap(Candidate,B.Next)||Overlap(Candidate,B.Previous)){
    // A trailing body can already be inside the clearance margin. Permit
    // increasing separation on a straight lane so neither car waits forever.
    const FVector Delta=Candidate.P-Start;
    if(B.Compatible && Forward.Dot(B.Next.F)>.97 && Forward.Dot(Candidate.F)>.99 &&
       Forward.Dot(Start-B.Next.P)>0. && Forward.Dot(Start-B.Previous.P)>0. &&
       Delta.Dot(Start-B.Next.P)>0. && Delta.Dot(Start-B.Previous.P)>0.) continue;
    BlockingActor=B.Owner;BlockingReason=TEXT("body");Blocked=true;break;
   }
  }
  double X=FMath::Abs(Candidate.F.X)*Candidate.L+FMath::Abs(Candidate.F.Y)*Candidate.W,Y=FMath::Abs(Candidate.F.Y)*Candidate.L+FMath::Abs(Candidate.F.X)*Candidate.W;
  for(int32 U=FMath::FloorToInt((Candidate.P.X-X)/1000.);!Blocked&&U<=FMath::FloorToInt((Candidate.P.X+X)/1000.);++U)for(int32 W=FMath::FloorToInt((Candidate.P.Y-Y)/1000.);!Blocked&&W<=FMath::FloorToInt((Candidate.P.Y+Y)/1000.);++W){auto* Bucket=Grid.Find(FIntPoint(U,W));if(!Bucket)continue;for(int32 Index:*Bucket){const auto& Body=Bodies[Index];AActor* Owner=Body.Owner.Get();if(!IsValid(Owner)||Owner==Visitor||!Overlap(Candidate,Body.Shape))continue;auto* Held=Reservations.Find(Body.Owner);if(!Held||Held->Generation!=Body.Generation||Now-Held->Time>1.5)continue;bool* Allowed=OwnerAllowed.Find(Body.Owner);if(!Allowed)Allowed=&OwnerAllowed.Add(Body.Owner,!Compatible(Owner));if(*Allowed){BlockingActor=Owner;BlockingReason=TEXT("reservation");Blocked=true;break;}}}
  if(Blocked)break;Safe=Step;
 }return Safe;};
 double Safe=Solve(RequestedStep,false);
 if(Safe<=0.) TraceHold();
 if(RequestedStep<=600.&&Safe>0.){
  static const bool CheckEachEntrance=FParse::Param(FCommandLine::Get(),TEXT("BogotaCheckEachEntrance"));
  if(auto* Held=Reservations.Find(Visitor)){
   const double Advance=FMath::Fmod(Distance-Held->Start+Length,Length);
   const bool SameEntrance=!AtEntrance || !CheckEachEntrance || FMath::IsNearlyEqual(Held->Gate,EntranceGate);
   if(SameEntrance && Held->Lane.Get()==Lane && Now-Held->Time<=1.5 && Advance+Safe<Held->Horizon-250.){
    Held->Time=Now;
    return Safe;
   }
  }
  // Reserve space through a junction at its entrance. After the bumper has
  // passed the line, keep checking physical bodies and existing reservations
  // at every step but allow the rear of the vehicle to clear the crossing.
  if(!AtEntrance) return Safe;
  static const bool SplitExit=FParse::Param(FCommandLine::Get(),TEXT("BogotaSplitExit"));
  static const bool SplitNorthAvenueExit=FParse::Param(FCommandLine::Get(),TEXT("BogotaSplitNorthAvenueExit"));
  static const bool LimitByDownstreamGate=FParse::Param(FCommandLine::Get(),TEXT("BogotaDownstreamStorage"));
  bool SplitPhysicalCheck=SplitExit;
  if(SplitNorthAvenueExit && ConflictArea==INDEX_NONE) {
   // These two eastbound approaches have closely spaced stop lines.
   const FVector Gate=Route->GetLocationAtDistanceAlongSpline(EntranceGate,ESplineCoordinateSpace::World);
   const FVector Heading=Route->GetDirectionAtDistanceAlongSpline(EntranceGate,ESplineCoordinateSpace::World);
   if(Heading.X>.3 && Heading.Y>.3 &&
      (FVector::DistSquaredXY(Gate,FVector(-11280.,39720.,0.))<FMath::Square(420.) ||
       FVector::DistSquaredXY(Gate,FVector(-8970.,43610.,0.))<FMath::Square(420.)))SplitPhysicalCheck=true;
  }
  // Check every physical vehicle until our rear fits past the far edge.
  // Beyond that point same-lane queues are not cross-traffic conflicts.
  double FullCheck=SplitPhysicalCheck?ExitClearance:Horizon;
  bool CheckFullConflict=SplitPhysicalCheck;
  if(LimitByDownstreamGate && ConflictArea==INDEX_NONE) {
   if(const auto* Spans=JunctionSpans.Find(Cast<AActor>(Lane))) {
    const double Half=D(A.HalfLength,Visitor);
    for(const auto& Span:*Spans) {
     const double Separation=FMath::Fmod(Span.Gate-EntranceGate+Length,Length);
     if(Span.ConflictArea!=INDEX_NONE || Separation<2200.)continue;
     const double NextLine=FMath::Fmod(Span.Gate-Distance+Length,Length)-450.-Half;
     const double StorageEnd=NextLine-Half-220.;
     if(StorageEnd>=ExitClearance*.70 && StorageEnd<FullCheck) {
      FullCheck=StorageEnd;
      CheckFullConflict=true;
     }
    }
   }
  }
  if(Solve(FullCheck,false)<FullCheck-.01 ||
     (CheckFullConflict && Solve(Horizon,true)<Horizon-.01)){TraceHold();return 0.;}
  static const bool MeterConflicts=FParse::Param(FCommandLine::Get(),TEXT("BogotaMeterConflicts"));
  if(MeterConflicts && ConflictArea!=INDEX_NONE) {
   struct FConflictOccupant { TWeakObjectPtr<AActor> Car; TWeakObjectPtr<UObject> Lane; double Entry,ClearAfter; };
   static TWeakObjectPtr<UWorld> OwnerWorld;
   static TMap<int32,FConflictOccupant> Occupants;
   if(OwnerWorld.Get()!=Visitor->GetWorld()) {
    OwnerWorld=Visitor->GetWorld();
    Occupants.Reset();
   }
   if(const auto* Existing=Occupants.Find(ConflictArea)) {
    if(AActor* Occupant=Existing->Car.Get(); Occupant && Object(Occupant,TEXT("Lane"))==Existing->Lane.Get()) {
     const auto* Progress=FindFProperty<FDoubleProperty>(Occupant->GetClass(),TEXT("Distance"));
     const auto* Path=Cast<USplineComponent>(Object(Existing->Lane.Get(),TEXT("Route")));
     if(Progress && Path && Path->GetSplineLength()>0.) {
      const double Circuit=Path->GetSplineLength();
      const double Advanced=FMath::Fmod(Progress->GetPropertyValue_InContainer(Occupant)-Existing->Entry+Circuit,Circuit);
      if(Advanced<Existing->ClearAfter) {
       if(Occupant==Visitor)return Safe;
       BlockingActor=Occupant;
       BlockingReason=TEXT("occupied area");
       TraceHold();
       return 0.;
      }
     }
    }
   }
   Occupants.Add(ConflictArea,{Visitor,Lane,Distance,ExitClearance});
  }
  auto& R=Reservations.FindOrAdd(Visitor);R.Time=Now;R.Start=Distance;R.Horizon=Horizon;R.Gate=EntranceGate;R.Lane=Lane;++R.Generation;R.Bodies.Reset();int32 Count=FMath::CeilToInt(Horizon/250.);for(int32 I=0;I<=Count;++I)R.Bodies.Add(At(Horizon*I/Count,45.,15.));AddGrid(Visitor,R);
 }
 if(IsHeadway) {
  Headways.Add(Visitor,{Lane,Distance,Safe,Now});
  static const bool QueueGraph=FParse::Param(FCommandLine::Get(),TEXT("BogotaQueueGraph"));
  if(QueueGraph && Now>300. && Safe<1200. && IsValid(BlockingActor)) {
   static TMap<TWeakObjectPtr<AActor>,int32> LastGraphTick;
   const int32 Sample=FMath::FloorToInt(Now/2.);
   if(const int32* Last=LastGraphTick.Find(Visitor); !Last || *Last<Sample) {
    LastGraphTick.Add(Visitor,Sample);
    UE_LOG(LogTemp,Display,TEXT("QueueGraph tick=%d car=%s blocker=%s reason=%s lane=%s room=%.0f x=%.0f y=%.0f"),
     Sample,*Visitor->GetName(),*BlockingActor->GetName(),BlockingReason,*Lane->GetName(),Safe,Start.X,Start.Y);
   }
  }
 }
 return Safe;
}

double UBogotaLaneLibrary::VehicleClearance(AActor* Visitor,AActor* Other){
 if(!IsValid(Visitor)||!IsValid(Other)||Visitor==Other)return 1.e8;
 auto& A=Fields(Visitor);auto& B=Fields(Other);if(!A.Valid()||!B.Valid())return 0.;
 auto Object=[](UObject* X,const TCHAR* N)->UObject*{auto P=FindFProperty<FObjectPropertyBase>(X->GetClass(),N);return P?P->GetObjectPropertyValue_InContainer(X):nullptr;};
 auto Number=[](UObject* X,const TCHAR* N)->double{auto P=FindFProperty<FDoubleProperty>(X->GetClass(),N);return P?P->GetPropertyValue_InContainer(X):0.;};
 auto Integer=[](UObject* X,const TCHAR* N)->int32{auto P=FindFProperty<FIntProperty>(X->GetClass(),N);return P?P->GetPropertyValue_InContainer(X):0;};
 if(B.Player->GetPropertyValue_InContainer(Other)||B.Parked->GetPropertyValue_InContainer(Other))return EnvelopeClearance(Visitor,Other);
 UObject* Lane=Object(Visitor,TEXT("Lane"));UObject* OtherLane=Object(Other,TEXT("Lane"));if(!IsValid(Lane)||!IsValid(OtherLane))return EnvelopeClearance(Visitor,Other);
 USplineComponent* Route=Cast<USplineComponent>(Object(Lane,TEXT("Route")));if(!Route)return EnvelopeClearance(Visitor,Other);
 const double Length=Route->GetSplineLength();if(Length<=0)return 0.;
 FVector OtherPosition=V(B.Previous,Other);const float Mapped=ClosestDistance(Route,OtherPosition);FVector Point=Route->GetLocationAtDistanceAlongSpline(Mapped,ESplineCoordinateSpace::World),Heading=Route->GetDirectionAtDistanceAlongSpline(Mapped,ESplineCoordinateSpace::World),OtherForward=Axis(D(B.Yaw,Other));
 const bool Shared=FVector::DistSquaredXY(OtherPosition,Point)<14400.&&FVector::DotProduct(Heading,OtherForward)>.98;
 if(Shared){
  const bool Same = Lane == OtherLane;double Position=Same?Number(Other,TEXT("PreviousDistance")):Mapped;
  double Ahead=FMath::Fmod(Position-Number(Visitor,TEXT("Distance"))+Length,Length);if(Same&&Ahead<.01)return 1.e8;
  double TotalLength=D(A.HalfLength,Visitor)+D(B.HalfLength,Other);double Gap=FMath::Max(0.,Ahead-TotalLength-190.);
  if(FVector::DistXY(OtherPosition,V(A.Previous,Visitor))<TotalLength+1000.&&FVector::DotProduct(Axis(D(A.Yaw,Visitor)),OtherForward)>.85)Gap=FMath::Min(Gap,EnvelopeClearance(Visitor,Other));return Gap;
 }
 UObject* Junction=Object(Visitor,TEXT("ArcJunctionRef"));if(IsValid(Junction)&&Junction==Object(Other,TEXT("ArcJunctionRef"))){
  UFunction* Fn=Junction->FindFunction(TEXT("ArcCompatibleMovements"));if(Fn){FStructOnScope Params(Fn);auto First=FindFProperty<FIntProperty>(Fn,TEXT("First"));auto Second=FindFProperty<FIntProperty>(Fn,TEXT("Second"));auto Result=FindFProperty<FBoolProperty>(Fn,TEXT("ReturnValue"));if(First&&Second&&Result){First->SetPropertyValue_InContainer(Params.GetStructMemory(),Integer(Visitor,TEXT("ArcMovement")));Second->SetPropertyValue_InContainer(Params.GetStructMemory(),Integer(Other,TEXT("ArcMovement")));Junction->ProcessEvent(Fn,Params.GetStructMemory());if(Result->GetPropertyValue_InContainer(Params.GetStructMemory()))return 1.e8;}}
 }
 return EnvelopeClearance(Visitor,Other);
}
namespace {
bool WalkCorridorClear(const TArray<AActor*>& Vehicles,FVector Start,FVector Finish,bool AlreadyCrossing,bool CheckElevation,AActor** Blocker=nullptr) {
 FVector Half=(Finish-Start)*.5,Mid=(Finish+Start)*.5,Normal=FVector::CrossProduct(Half,FVector::UpVector).GetSafeNormal2D();
 for(AActor* Car:Vehicles){if(!IsValid(Car))continue;auto& P=Fields(Car);if(!P.Valid())return false;FVector F=Axis(D(P.NextYaw,Car)),R=FVector::CrossProduct(F,FVector::UpVector),Offset=Mid-V(P.Next,Car);
 if(CheckElevation && (Offset.Z>330. || Offset.Z<-180.))continue;
 const double Speed=D(P.Speed,Car);
 const double L=D(P.HalfLength,Car),W=D(P.HalfWidth,Car),Margin=(AlreadyCrossing && Speed<5.?42.:59.)+Speed*.15;
 if(FMath::Abs(FVector::DotProduct(Offset,F))>=L+FMath::Abs(FVector::DotProduct(Half,F))+Margin)continue;
 if(FMath::Abs(FVector::DotProduct(Offset,R))>=W+FMath::Abs(FVector::DotProduct(Half,R))+Margin)continue;
 if(FMath::Abs(FVector::DotProduct(Offset,Normal))>=FMath::Abs(FVector::DotProduct(F,Normal))*L+FMath::Abs(FVector::DotProduct(R,Normal))*W+Margin)continue;
 if(Blocker)*Blocker=Car;
 return false;}
 return true;
}
}
bool UBogotaLaneLibrary::PedestrianCorridorClear(const TArray<AActor*>& Vehicles,FVector Start,FVector Finish){
 return WalkCorridorClear(Vehicles,Start,Finish,false,false);
}
double UBogotaLaneLibrary::EnvelopeClearance(AActor* Visitor,AActor* Other){
 if(!IsValid(Visitor)||!IsValid(Other))return 1.e8;auto& A=Fields(Visitor);auto& B=Fields(Other);if(!A.Valid()||!B.Valid())return 0.;
 FVector F=Axis(D(A.Yaw,Visitor)),R(-F.Y,F.X,0),G=Axis(D(B.Yaw,Other)),S(-G.Y,G.X,0),Delta=V(B.Previous,Other)-V(A.Previous,Visitor);
 double Entry=-1.e8,Exit=1.e8;bool Possible=true;
 for(FVector Direction:{F,R,G,S}){
  double Offset=FVector::DotProduct(Delta,Direction),Rate=FVector::DotProduct(F,Direction);
  double Extent=(D(A.HalfLength,Visitor)+60)*FMath::Abs(FVector::DotProduct(F,Direction))+(D(A.HalfWidth,Visitor)+10)*FMath::Abs(FVector::DotProduct(R,Direction))+(D(B.HalfLength,Other)+60)*FMath::Abs(FVector::DotProduct(G,Direction))+(D(B.HalfWidth,Other)+10)*FMath::Abs(FVector::DotProduct(S,Direction));
  if(FMath::Abs(Rate)<.00001){if(FMath::Abs(Offset)>Extent)Possible=false;continue;}
  double Lo=(Offset-Extent)/Rate,Hi=(Offset+Extent)/Rate;Entry=FMath::Max(Entry,FMath::Min(Lo,Hi));Exit=FMath::Min(Exit,FMath::Max(Lo,Hi));
 }
 double Future=FMath::Max(Entry,0.);return Possible&&Exit>=Future&&Future<5000?FMath::Max(Future-25.,0.):1.e8;
}




namespace {
template<typename T>
TArray<T>* TrafficArray(AActor* Actor, const TCHAR* Name) {
 const FArrayProperty* Array = FindFProperty<FArrayProperty>(Actor->GetClass(), Name);
 return Array ? Array->ContainerPtrToValuePtr<TArray<T>>(Actor) : nullptr;
}
TWeakObjectPtr<AActor> StreetManager;
struct FSignalFace {
 TWeakObjectPtr<AActor> Head;
 int32 Gate=INDEX_NONE, Last=-1;
 TWeakObjectPtr<UStaticMeshComponent> Green,Amber,Red,Walk,Wait;
};
TArray<FSignalFace> SignalFaces;
TArray<bool> StreetGreen;
TArray<int32> StreetLegs,StreetCounts;
struct FStreetSite {
 int32 Leg=0,Next=INDEX_NONE;
 double Started=0., Change=0.,Offset=0.;
 TArray<double> Waiting;
 TArray<bool> Demand,Bus;
 TArray<int32> Queue;
 TArray<bool> Blocked;
 TArray<bool> ApproachingPlatoon;
 TArray<int32> Counterflow;
};
TArray<FStreetSite> StreetSites;
TArray<int32> GateSites;
TArray<double> GateOffsets;
TSet<int32> WestCrosswalkGates;
TArray<FVector> CrossingPositions;
TArray<TArray<int32>> CrossingControls;
TMap<TWeakObjectPtr<AActor>,TArray<int32>> LaneEntrances;
TArray<TPair<int32,int32>> CoordinatedAvenueGates;
TMap<TWeakObjectPtr<AActor>,TWeakObjectPtr<AActor>> AvenueBalanceTargets;
double NextDetector=0.;
struct FStreetTiming {
 double Vehicle,WalkStart,WalkFinish,Cycle;
};
const FStreetTiming& StreetTiming() {
 // Keep the complete 16 second walk interval and the three-second vehicle
 // clearance before it. A shorter cycle reduces the wait for the next green.
 static const FStreetTiming Timing=FParse::Param(FCommandLine::Get(),TEXT("BogotaCompactSignalCycles"))
  ? FStreetTiming{47.,50.,66.,72.} : FStreetTiming{54.,57.,73.,84.};
 return Timing;
}
double StreetPhase(double Time){return FMath::Fmod(Time,StreetTiming().Cycle);}
bool ServedLeg(const FStreetSite& Site,int32 Leg) {
 return Site.Leg==Leg || (Site.Counterflow.IsValidIndex(Site.Leg) && Site.Counterflow[Site.Leg]==Leg);
}

void ReadStreetDemand(AActor* Manager,double Now) {
 static const bool WaitForOpenExit=FParse::Param(FCommandLine::Get(),TEXT("BogotaOpenExitSignal"));
 if(Now<NextDetector) return;
 NextDetector=Now+.4;
 auto* Cars=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Vehicles"));
 auto* Distances=TrafficArray<double>(Manager,TEXT("R5GateDistances"));
 if(!Cars || !Distances) return;
 const double VehicleTime=StreetTiming().Vehicle;
 static const bool BalanceAvenueLanes=FParse::Param(FCommandLine::Get(),TEXT("BogotaBalanceAvenueLanes"));
 if(BalanceAvenueLanes) {
  AvenueBalanceTargets.Reset();
  const auto* Lanes=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Lanes"));
  const auto* Assignments=TrafficArray<int32>(Manager,TEXT("LaneIndices"));
  if(Lanes && Lanes->Num()>=4 && Assignments && Cars->Num()==Assignments->Num()) {
   int32 Population[4]={};
   for(int32 Index=0;Index<Cars->Num();++Index) {
    const int32 LaneIndex=(*Assignments)[Index];
    if(LaneIndex>=0 && LaneIndex<4 && IsValid((*Cars)[Index]))++Population[LaneIndex];
   }
   for(int32 LaneIndex=0;LaneIndex<4;++LaneIndex) {
    const int32 ParallelLane=LaneIndex^2;
    // Change lanes only when the difference is large enough to leave a gap
    // in service. This keeps ordinary lane choice stable at similar volumes.
    if(Population[LaneIndex]<=2*Population[ParallelLane]+6)continue;
    AvenueBalanceTargets.Add((*Lanes)[LaneIndex].Get(),(*Lanes)[ParallelLane].Get());
   }
  }
 }
 static const bool ReserveOnBusApproach=FParse::Param(FCommandLine::Get(),TEXT("BogotaReserveOnBusApproach"));
 if(ReserveOnBusApproach && !PlatformMerges.IsEmpty()) {
  TArray<FVector,TInlineAllocator<8>> BusPositions;
  for(AActor* Car:*Cars) {
   if(!IsValid(Car))continue;
   const auto* Bus=FindFProperty<FBoolProperty>(Car->GetClass(),TEXT("Bus"));
   if(Bus && Bus->GetPropertyValue_InContainer(Car))BusPositions.Add(Car->GetActorLocation());
  }
  for(auto& Pair:PlatformMerges)for(auto& Platform:Pair.Value) {
   // Reserve the shared lane well before the bus needs the platform.
   // Cars already beyond the merge can keep moving out of its approach.
   const double Radius=Platform.Reserved?16000.:14500.;
   Platform.Reserved=BusPositions.ContainsByPredicate([&](const FVector& Position){
    return FMath::Abs(Position.Z-Platform.Position.Z)<400. &&
     FVector::DistSquaredXY(Position,Platform.Position)<=FMath::Square(Radius);
   });
  }
 }
 for(auto& Site:StreetSites) {
  const int32 N=Site.Waiting.Num();
  Site.Demand.Init(false,N);Site.Bus.Init(false,N);Site.Queue.Init(0,N);
  if(!CoordinatedAvenueGates.IsEmpty())Site.ApproachingPlatoon.Init(false,N);
 }
 struct FQueuedLane { AActor* Lead=nullptr; double Gap=5000.; };
 TArray<FQueuedLane,TInlineAllocator<512>> LaneQueues;
 LaneQueues.SetNum(Distances->Num());
 for(AActor* Car:*Cars) {
  if(!IsValid(Car))continue;
  const auto* LP=FindFProperty<FObjectPropertyBase>(Car->GetClass(),TEXT("Lane"));
  const auto* DP=FindFProperty<FDoubleProperty>(Car->GetClass(),TEXT("Distance"));
  AActor* Lane=LP?Cast<AActor>(LP->GetObjectPropertyValue_InContainer(Car)):nullptr;
  auto* Gates=LaneEntrances.Find(Lane);
  auto* Route=Gates?Lane->FindComponentByClass<USplineComponent>():nullptr;
  if(!Route || !DP)continue;
  const auto& F=Fields(Car);
  if(!F.Valid() || F.Parked->GetPropertyValue_InContainer(Car))continue;
  const double At=DP->GetPropertyValue_InContainer(Car),Length=Route->GetSplineLength();
  int32 Nearest=INDEX_NONE;double Best=5000.;
  for(int32 G:*Gates) {
   const double Ahead=FMath::Fmod((*Distances)[G]-At+Length,Length)-450.-D(F.HalfLength,Car);
   if(Ahead>=-30. && Ahead<Best){Nearest=G;Best=Ahead;}
  }
  if(Nearest==INDEX_NONE)continue;
  auto& Site=StreetSites[GateSites[Nearest]];
  const int32 Leg=StreetLegs[Nearest];
  Site.Demand[Leg]=true;
  ++Site.Queue[Leg];
  FQueuedLane& Queue=LaneQueues[Nearest];
  if(Best<Queue.Gap)Queue={Car,Best};
  if(const auto* BP=FindFProperty<FBoolProperty>(Car->GetClass(),TEXT("Bus"));BP && BP->GetPropertyValue_InContainer(Car)) Site.Bus[Leg]=true;
 }
 // Test the head of each lane. A blocked lane cannot suppress the green
 // for another lane that has an open exit and shares the same movement.
 for(auto& Site:StreetSites)Site.Blocked=Site.Demand;
 for(int32 Gate=0;Gate<LaneQueues.Num();++Gate) {
  const auto& Queue=LaneQueues[Gate];
  if(!Queue.Lead)continue;
  auto& Site=StreetSites[GateSites[Gate]];
  const int32 Leg=StreetLegs[Gate];
  if(!Site.Blocked[Leg])continue;
  const double Need=Queue.Gap+2.*D(Fields(Queue.Lead).HalfLength,Queue.Lead)+700.;
  if(Queue.Gap>900. || UBogotaLaneLibrary::ClampRouteStep(Queue.Lead,5000.)>=Need)
   Site.Blocked[Leg]=false;
 }
 // Detect a line of vehicles about to leave the previous junction. The
 // downstream controller still serves its own movements and pedestrians.
 for(const auto& Link:CoordinatedAvenueGates) {
  const int32 Entry=Link.Key, Exit=Link.Value;
  const auto& Upstream=StreetSites[GateSites[Entry]];
  const int32 From=StreetLegs[Entry], To=StreetLegs[Exit];
  if(!LaneQueues[Entry].Lead || Upstream.Queue[From]<2 ||
     StreetPhase(Now+Upstream.Offset)>=VehicleTime-8.)continue;
  if(Upstream.Next!=From && (!ServedLeg(Upstream,From) || Upstream.Next!=INDEX_NONE))continue;
  auto& Downstream=StreetSites[GateSites[Exit]];
  Downstream.ApproachingPlatoon[To]=true;
 }
 for(auto& Site:StreetSites) {
  if(Site.Next!=INDEX_NONE && Now>=Site.Change+3.) {
   Site.Leg=Site.Next;Site.Next=INDEX_NONE;Site.Started=Now;
  }
  int32 Best=INDEX_NONE;double Score=-1.;
  for(int32 I=0;I<Site.Waiting.Num();++I) {
   const bool Incoming=!CoordinatedAvenueGates.IsEmpty() && Site.ApproachingPlatoon[I];
   if((!Site.Demand[I] && !Incoming) || ServedLeg(Site,I)){Site.Waiting[I]=-1.;continue;}
   if(Site.Waiting[I]<0.)Site.Waiting[I]=Now;
   if(WaitForOpenExit && Site.Blocked[I])continue;
   const double Priority=Now-Site.Waiting[I]+FMath::Min(5,Site.Queue[I])+(Site.Bus[I]?4.:0.)
    -(Site.Blocked[I]?8.:0.)+(Incoming?12.:0.);
   if(Priority>Score){Best=I;Score=Priority;}
  }
  if(StreetPhase(Now+Site.Offset)>=VehicleTime){Site.Started=Now;continue;}
  if(Best==INDEX_NONE)continue;
  const bool Incoming=!CoordinatedAvenueGates.IsEmpty() && Site.ApproachingPlatoon[Site.Leg];
  const int32 Opposite=Site.Counterflow.IsValidIndex(Site.Leg)?Site.Counterflow[Site.Leg]:INDEX_NONE;
  int32 ReadyCars=Site.Blocked[Site.Leg]?0:Site.Queue[Site.Leg];
  if(Opposite!=INDEX_NONE && !Site.Blocked[Opposite])ReadyCars=FMath::Max(ReadyCars,Site.Queue[Opposite]);
  double Green=ReadyCars>0?
   (WaitForOpenExit?FMath::Clamp(8.+ReadyCars,9.,16.):FMath::Clamp(6.+ReadyCars,7.,13.)):3.;
  if(Incoming && !Site.Blocked[Site.Leg])Green=FMath::Max(Green,12.);
  if(Best!=INDEX_NONE && Site.Next==INDEX_NONE && Now-Site.Started>=Green) {
   Site.Next=Best;Site.Change=Now;
  }
 }
}
int32 LampAt(int32 Gate,double Phase,double Now) {
 // Give long vehicles time to clear the western zebra before the walk phase.
 const double VehicleTime=StreetTiming().Vehicle-(WestCrosswalkGates.Contains(Gate)?8.:0.);
 const int32 Count=StreetCounts[Gate];
 if(Count==-2) return 0;
 if(Phase>=VehicleTime) return 2;
 // Crossing-only gates protect pedestrians. The downstream crosswalk of a
 // junction does not run a second, independent motor-vehicle red light.
 if(Count<=0) return Phase<VehicleTime-3. ? 0 : 1;
 const auto& Site=StreetSites[GateSites[Gate]];
 if(!ServedLeg(Site,StreetLegs[Gate])) return 2;
 if(Site.Next!=INDEX_NONE) return Now<Site.Change+2. ? 1 : 2;
 return Phase<VehicleTime-3. ? 0 : 1;
}
void UpdateStreetPhases(UWorld* World) {
 static TWeakObjectPtr<UWorld> Previous;
 static uint64 Frame=MAX_uint64;
 if(Previous.Get()==World && Frame==GFrameCounter) return;
 Previous=World; Frame=GFrameCounter;
 const double Now=World->GetTimeSeconds();
 const auto& Timing=StreetTiming();
 ReadStreetDemand(StreetManager.Get(),Now);
 for(int32 I=0;I<StreetGreen.Num();++I) StreetGreen[I]=LampAt(I,StreetPhase(Now+GateOffsets[I]),Now)==0;
 for(auto& Face:SignalFaces) {
  if(!Face.Head.IsValid()) continue;
  const double Phase=StreetPhase(Now+GateOffsets[Face.Gate]);
  const bool Walking=Phase>=Timing.WalkStart && Phase<Timing.WalkFinish;
  const int32 Lamp=LampAt(Face.Gate,Phase,Now), State=Lamp+(Walking?3:0);
  if(State==Face.Last) continue;
  Face.Last=State;
  Face.Green->SetVisibility(Lamp==0); Face.Amber->SetVisibility(Lamp==1);
  Face.Red->SetVisibility(Lamp==2); Face.Walk->SetVisibility(Walking); Face.Wait->SetVisibility(!Walking);
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaLampAudit")))
   UE_LOG(LogTemp,Display,TEXT("LampQA t=%.1f gate=%d head=%s green=%d amber=%d red=%d walk=%d permit=%d"),
    World->GetTimeSeconds(),Face.Gate,*Face.Head->GetName(),Face.Green->IsVisible(),Face.Amber->IsVisible(),Face.Red->IsVisible(),Face.Walk->IsVisible(),StreetGreen[Face.Gate]?1:0);
 }
}

// The four avenue circuits contain two pairs running in opposite directions.
// Distribute the initial fleet by usable circuit length, in free spaces near
// its original spawn on the other carriageway. This runs once, before play.
void BalanceAvenueSpawns(AActor* Manager,const TArray<TObjectPtr<AActor>>& Lanes) {
 auto* Cars=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Vehicles"));
 auto* Groups=TrafficArray<int32>(Manager,TEXT("LaneIndices"));
 if(!Cars || !Groups || Cars->Num()!=Groups->Num() || Lanes.Num()<4 || Manager->GetWorld()->GetTimeSeconds()>2.)return;
 constexpr auto Space=ESplineCoordinateSpace::World;
 USplineComponent* Routes[4];int32 Population[4]={};
 for(int32 I=0;I<4;++I){Routes[I]=Lanes[I]->FindComponentByClass<USplineComponent>();if(!Routes[I])return;}
 for(int32 G:*Groups)if(G>=0 && G<4)++Population[G];
 const auto* Pawn=UGameplayStatics::GetPlayerPawn(Manager,0);
 if(!Pawn)return;
 int32 Transfers=0;
 for(int32 Pair:{0,2}) {
  const int32 Rich=Population[Pair]>=Population[Pair+1]?Pair:Pair+1;
  const int32 Sparse=Rich==Pair?Pair+1:Pair;
  const double L=Routes[Sparse]->GetSplineLength();
  const int32 Goal=FMath::RoundToInt((Population[Rich]+Population[Sparse])*L/(L+Routes[Rich]->GetSplineLength()));
  for(int32 I=0;I<Cars->Num() && Population[Sparse]<Goal;++I) {
   if((*Groups)[I]!=Rich)continue;
   AActor* Car=(*Cars)[I];if(!IsValid(Car))continue;
   auto& F=Fields(Car);
   if(!F.Valid() || F.Player->GetPropertyValue_InContainer(Car) || F.Parked->GetPropertyValue_InContainer(Car))continue;
   const FVector P=V(F.Next,Car);
   if(FVector::DistSquaredXY(P,Pawn->GetActorLocation())<FMath::Square(18000.))continue;
   const double Base=UBogotaLaneLibrary::ClosestDistance(Routes[Sparse],P);
   if(FVector::DistSquaredXY(Routes[Sparse]->GetLocationAtDistanceAlongSpline(Base,Space),P)>FMath::Square(2800.) ||
      Routes[Sparse]->GetDirectionAtDistanceAlongSpline(Base,Space).Dot(Axis(D(F.NextYaw,Car)))>-.9)continue;
   for(double Offset:{0.,2200.,-2200.,4400.,-4400.,6600.,-6600.,9000.,-9000.}) {
   const double At=FMath::Fmod(Base+Offset+L,L);
   const FVector Q=Routes[Sparse]->GetLocationAtDistanceAlongSpline(At,Space);
   const FVector Dir=Routes[Sparse]->GetDirectionAtDistanceAlongSpline(At,Space);
   if(FVector::DistSquaredXY(Q,Pawn->GetActorLocation())<FMath::Square(18000.))continue;
   bool Restricted=false;PlatformGap(Lanes[Sparse],At,L,Restricted);
   if(Restricted || !MergeStretch(Lanes[Sparse],Routes[Sparse],At))continue;
   bool Clear=true;
   for(AActor* Other:*Cars) if(IsValid(Other) && Other!=Car) {
    auto& B=Fields(Other);if(!B.Valid())continue;
    const FVector Delta=V(B.Next,Other)-Q;
    if(FMath::Abs(Dir.X*Delta.Y-Dir.Y*Delta.X)<350. &&
       FMath::Abs(Delta.Dot(Dir))<1800.+D(B.HalfLength,Other)+D(F.HalfLength,Car)){Clear=false;break;}
   }
   if(!Clear)continue;
   auto* Lane=FindFProperty<FObjectPropertyBase>(Car->GetClass(),TEXT("Lane"));
   auto* Dst=FindFProperty<FDoubleProperty>(Car->GetClass(),TEXT("Distance"));
   auto* Prev=FindFProperty<FDoubleProperty>(Car->GetClass(),TEXT("PreviousDistance"));
   if(!Lane || !Dst || !Prev || Lane->GetObjectPropertyValue_InContainer(Car)!=Lanes[Rich])continue;
   Lane->SetObjectPropertyValue_InContainer(Car,Lanes[Sparse]);
   Dst->SetPropertyValue_InContainer(Car,At);Prev->SetPropertyValue_InContainer(Car,At);
   *F.Previous->ContainerPtrToValuePtr<FVector>(Car)=Q;*F.Next->ContainerPtrToValuePtr<FVector>(Car)=Q;
   const FRotator Rotation=Dir.Rotation();
   F.Yaw->SetPropertyValue_InContainer(Car,Rotation.Yaw);F.NextYaw->SetPropertyValue_InContainer(Car,Rotation.Yaw);
   Car->SetActorLocationAndRotation(Q,Rotation,false,nullptr,ETeleportType::TeleportPhysics);
   (*Groups)[I]=Sparse;--Population[Rich];++Population[Sparse];++Transfers;
   break;
   }
  }
 }
 UE_LOG(LogTemp,Display,TEXT("Avenue spawn distribution groups=%d,%d,%d,%d transfers=%d"),Population[0],Population[1],Population[2],Population[3],Transfers);
}
#include "BogotaCityLife.inl"
void ConfigureStreetSignals(AActor* Vehicle) {
 UWorld* World = Vehicle->GetWorld();
 static TWeakObjectPtr<UWorld> LastWorld;
 static TWeakObjectPtr<AActor> LastManager;
 static TSet<TWeakObjectPtr<AActor>> SeenHeads;
 static double NextAttempt = 0.;
 if (LastWorld.Get() != World) {
  LastWorld = World;
  LastManager.Reset();
  SeenHeads.Reset();
  NextAttempt = 0.;
 }
 if (World->GetTimeSeconds() < NextAttempt) return;
 NextAttempt = World->GetTimeSeconds() + 2.;
 if (!World->IsGameWorld() || !World->GetMapName().EndsWith(TEXT("Bogota_Juego_Final"))) return;
 static TWeakObjectPtr<UClass> SignalClass;
 if(!SignalClass.IsValid()) SignalClass=LoadClass<AActor>(nullptr,TEXT("/Game/World/BogotaUrban/BP_BogotaSignal.BP_BogotaSignal_C"));
 if(!SignalClass.IsValid())return;
 TArray<AActor*> Heads;
 UGameplayStatics::GetAllActorsOfClass(World,SignalClass.Get(),Heads);
 const bool Refresh=LastManager.IsValid();
 if(Refresh && Heads.Num()==SeenHeads.Num() && !Heads.ContainsByPredicate([](AActor* H){return !SeenHeads.Contains(H);}))return;
 const auto ManagerClass = LoadClass<AActor>(nullptr,TEXT("/Game/World/BlueprintWorld/Traffic/BP_TrafficManager.BP_TrafficManager_C"));
 AActor* Manager = UGameplayStatics::GetActorOfClass(World,ManagerClass);
 if (!IsValid(Manager)) return;
 auto* Centers = TrafficArray<FVector>(Manager,TEXT("UrbanCrossingCenters"));
 auto* Junctions = TrafficArray<FVector>(Manager,TEXT("R5Centers"));
 auto* Counts = TrafficArray<int32>(Manager,TEXT("R5GateCounts"));
 auto* Sites = TrafficArray<int32>(Manager,TEXT("R5GateCrossings"));
 auto* Groups = TrafficArray<int32>(Manager,TEXT("R5GateLanes"));
 auto* Distances = TrafficArray<double>(Manager,TEXT("R5GateDistances"));
 auto* Lanes = TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Lanes"));
 auto* Legs = TrafficArray<int32>(Manager,TEXT("R5GateLegs"));
 if (!Centers || !Junctions || !Counts || !Sites || !Groups || !Distances || !Lanes ||
     !Legs || Legs->Num()!=Counts->Num() || Distances->Num()!=Counts->Num() ||
     Counts->IsEmpty() || Sites->Num()!=Counts->Num() || Groups->Num()!=Sites->Num()) return;
 TArray<USplineComponent*> Routes;
 for (int32 Group : *Groups) {
  if (!Lanes->IsValidIndex(Group) || !IsValid((*Lanes)[Group])) return;
  auto* Route = (*Lanes)[Group]->FindComponentByClass<USplineComponent>();
  if (!Route || Route->GetSplineLength()<1.) return;
  Routes.AddUnique(Route);
 }
 if (Junctions->IsEmpty() || Centers->IsEmpty()) return;
 // A road can extend many blocks beyond the movement a head controls.
 // Match street furniture to actual approaches evaluated by the manager.
 TArray<FVector> Approaches;
 for (int32 I=0; I<Groups->Num(); ++I) {
  const auto* Spline=(*Lanes)[(*Groups)[I]]->FindComponentByClass<USplineComponent>();
  Approaches.Add(Spline->GetLocationAtDistanceAlongSpline((*Distances)[I], ESplineCoordinateSpace::World));
 }
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaNetworkAudit"))) {
  for(int32 I=0;I<Approaches.Num();++I) {
   UE_LOG(LogTemp,Display,TEXT("NetworkGate id=%d lane=%d count=%d leg=%d crossing=%d distance=%.0f x=%.0f y=%.0f"),
    I,(*Groups)[I],(*Counts)[I],(*Legs)[I],(*Sites)[I],(*Distances)[I],Approaches[I].X,Approaches[I].Y);
  }
  for(int32 I=0;I<Junctions->Num();++I) UE_LOG(LogTemp,Display,TEXT("NetworkJunction id=%d x=%.0f y=%.0f"),I,(*Junctions)[I].X,(*Junctions)[I].Y);
 }
 const auto Near = [](FVector P, const TArray<FVector>& Points, double Radius) {
  return Points.ContainsByPredicate([&](const FVector& Q){return FVector::DistSquaredXY(P,Q)<=Radius*Radius;});
 };
 TArray<FVector> JunctionApproaches;
 for (int32 I=0; I<Counts->Num(); ++I)
  if ((*Counts)[I]>0) JunctionApproaches.Add(Approaches[I]);
 int32 Removed=0, YieldGates=0;
 for (int32 I=0; I<Counts->Num(); ++I) {
  if ((*Counts)[I]==0 && !Near(Approaches[I],JunctionApproaches,1700.) &&
      !Near(Approaches[I],*Junctions,1700.)) {
   (*Counts)[I]=-2;
   ++YieldGates;
  }
 }
 const bool AuditPlacement=FParse::Param(FCommandLine::Get(),TEXT("BogotaNetworkAudit"));
 TMap<AActor*,int32> PreviousGates;
 if(Refresh) for(const FSignalFace& Face:SignalFaces)
  if(AActor* Head=Face.Head.Get()) PreviousGates.Add(Head,Face.Gate);
 SignalFaces.Reset();
 auto FindGate=[&](AActor* Head,FVector Position,int32 Preferred=INDEX_NONE) {
  const auto* Leg=FindFProperty<FIntProperty>(Head->GetClass(),TEXT("SignalLeg"));
  const auto* Count=FindFProperty<FIntProperty>(Head->GetClass(),TEXT("SignalLegCount"));
  const int32 AuthoredCount=Count?Count->GetPropertyValue_InContainer(Head):0;
  const int32 AuthoredLeg=Leg?Leg->GetPropertyValue_InContainer(Head):0;
  int32 Gate=INDEX_NONE;
  double Best=FMath::Square(1700.);
  for(int32 I=0;I<Approaches.Num();++I) {
   if((*Counts)[I]==-2 || (AuthoredCount>0 && Leg &&
      (AuthoredCount!=(*Counts)[I] || AuthoredLeg!=(*Legs)[I]))) continue;
   const double Distance=FVector::DistSquaredXY(Position,Approaches[I]);
   if(I==Preferred && Distance<=FMath::Square(1700.)) return I;
   if(Distance<=Best && (Gate==INDEX_NONE || Distance<Best)) { Best=Distance; Gate=I; }
  }
  return Gate;
 };
 TArray<AActor*> KeptHeads;
 const auto AuthoredGate=[&](const AActor* Head) -> int32 {
  for(FName Tag:Head->Tags) {
   FString Text=Tag.ToString();
   if(!Text.RemoveFromStart(TEXT("BogotaGate="))) continue;
   TArray<FString> Fields;
   Text.ParseIntoArray(Fields,TEXT(":"),false);
   if(Fields.Num()!=3 || !Fields[0].IsNumeric() || !Fields[1].IsNumeric() || !Fields[2].IsNumeric()) continue;
   const int32 Gate=FCString::Atoi(*Fields[0]);
   if(Groups->IsValidIndex(Gate) && (*Groups)[Gate]==FCString::Atoi(*Fields[1]) &&
      (*Sites)[Gate]==FCString::Atoi(*Fields[2])) return Gate;
  }
  return INDEX_NONE;
 };
 const auto SamePhase = [](AActor* Left, AActor* Right) {
  for (const TCHAR* Name : {TEXT("SignalGroup"),TEXT("SignalLeg"),TEXT("SignalLegCount")}) {
   const auto* Property=Left->GetClass()->FindPropertyByName(Name);
   if (Property && !Property->Identical_InContainer(Left,Right)) return false;
  }
  return true;
 };
 int32 Relocated=0, Unresolved=0;
 auto Ground=[&](AActor* Head,FVector P,FHitResult& Hit,FString& Surface) {
  FCollisionQueryParams Params(SCENE_QUERY_STAT(BogotaSignalGround),true,Head);
  if(!World->LineTraceSingleByChannel(Hit,P+FVector(0,0,180),P-FVector(0,0,350),ECC_Visibility,Params)) return false;
  const auto* Mesh=Cast<UStaticMeshComponent>(Hit.GetComponent());
  if(!Mesh || !Mesh->GetStaticMesh()) return false;
  Surface=Mesh->GetStaticMesh()->GetName();
  return true;
 };
 auto OffLanes=[&](FVector P) {
  for(auto* S:Routes) {
   const double D=UBogotaLaneLibrary::ClosestDistance(S,P);
   if(FVector::DistSquaredXY(P,S->GetLocationAtDistanceAlongSpline(D,ESplineCoordinateSpace::World))<FMath::Square(210.)) return false;
  }
  return true;
 };
 for (AActor* Head : Heads) {
  const FVector P = Head->GetActorLocation();
  const bool Duplicate = KeptHeads.ContainsByPredicate([&](AActor* Other) {
   return FVector::DistSquared(P,Other->GetActorLocation())<100. &&
    FMath::Abs(FMath::FindDeltaAngleDegrees(Head->GetActorRotation().Yaw,Other->GetActorRotation().Yaw))<10. &&
    SamePhase(Head,Other);
  });
  if (!Duplicate) {
   const int32* PreviousGate=PreviousGates.Find(Head);
   const int32 Gate=PreviousGate && Approaches.IsValidIndex(*PreviousGate) && (*Counts)[*PreviousGate]!=-2
    ? *PreviousGate : FindGate(Head,P,AuthoredGate(Head));
   FHitResult Base; FString GroundName;
   // Keep the stop line and phase fixed. Look ahead along the incoming lane
   // on the original side, using only confirmed pavement at the same level.
   static const bool AlignSignals=FParse::Param(FCommandLine::Get(),TEXT("BogotaAlignSignals"));
   bool Aligned=false;
   if(AlignSignals && !Refresh && Gate!=INDEX_NONE && Ground(Head,P,Base,GroundName)) {
    const auto* Path=(*Lanes)[(*Groups)[Gate]]->FindComponentByClass<USplineComponent>();
    const FVector Forward=Path->GetDirectionAtDistanceAlongSpline((*Distances)[Gate],ESplineCoordinateSpace::World).GetSafeNormal2D();
    const FVector Right(-Forward.Y,Forward.X,0.);
    const FVector Origin=Approaches[Gate];
    const double Ahead=FVector::DotProduct(P-Origin,Forward);
    const double Side=FVector::DotProduct(P-Origin,Right);
    if(!Forward.IsNearlyZero() && (Ahead<150. || Ahead>850. || !OffLanes(P))) {
     double BestCost=1.e9;
     FVector Target=P;
     for(double Along : {400.,300.,500.,200.,600.,700.}) {
      for(double Width=250.;Width<=1250.;Width+=100.) {
       FVector Q=Origin+Forward*Along+Right*(Side<0.?-Width:Width);
       Q.Z=P.Z;
       const double Shift=FVector::DistXY(P,Q);
       const double Cost=FMath::Abs(Along-400.)+Width*0.35+Shift*0.45;
       if(Cost>=BestCost || Shift>1000. || FindGate(Head,Q)!=Gate) continue;
       FHitResult Hit; FString Surface;
       if(!Ground(Head,Q,Hit,Surface) || !(Surface.Contains(TEXT("Sidewalk")) || Surface.Contains(TEXT("Anden"))) ||
          FMath::Abs(Hit.ImpactPoint.Z-Base.ImpactPoint.Z)>65. || !OffLanes(Q)) continue;
       if(Heads.ContainsByPredicate([&](AActor* Other){return Other!=Head && IsValid(Other) && FVector::DistSquaredXY(Q,Other->GetActorLocation())<FMath::Square(180.);})) continue;
       BestCost=Cost;
       Target=Q+FVector(0.,0.,Hit.ImpactPoint.Z-Base.ImpactPoint.Z);
      }
     }
     if(BestCost<1.e9) {
      Head->GetRootComponent()->SetMobility(EComponentMobility::Movable);
      Aligned=Head->SetActorLocation(Target);
      if(Aligned) ++Relocated;
     }
     UE_CLOG(AuditPlacement,LogTemp,Display,TEXT("SignalAlignment gate=%d before=%.0f after=%.0f moved=%d"),Gate,Ahead,FVector::DotProduct(Head->GetActorLocation()-Origin,Forward),Aligned?1:0);
    }
   }
   if(!Aligned && Gate!=INDEX_NONE && Ground(Head,P,Base,GroundName) &&
      (GroundName.Contains(TEXT("Asphalt")) || GroundName.Contains(TEXT("RoadSurface")) || !OffLanes(P))) {
    bool Moved=false;
    for(double R=150.;R<=1500. && !Moved;R+=150.) {
     for(int32 K=0;K<24 && !Moved;++K) {
      const double Angle=K*UE_TWO_PI/24.;
      const FVector Q=P+FVector(R*FMath::Cos(Angle),R*FMath::Sin(Angle),0.);
      FHitResult Hit; FString Surface;
      const int32 NearbyGate=FindGate(Head,Q);
      if(NearbyGate==INDEX_NONE || (*Sites)[NearbyGate]!=(*Sites)[Gate] ||
         FVector::DistSquaredXY(Q,Approaches[Gate])>FMath::Square(1700.) || !Ground(Head,Q,Hit,Surface) ||
         !(Surface.Contains(TEXT("Sidewalk")) || Surface.Contains(TEXT("Anden"))) ||
         FMath::Abs(Hit.ImpactPoint.Z-Base.ImpactPoint.Z)>65. || !OffLanes(Q)) continue;
      if(KeptHeads.ContainsByPredicate([&](AActor* Other){return FVector::DistSquaredXY(Q,Other->GetActorLocation())<FMath::Square(140.);})) continue;
      Head->GetRootComponent()->SetMobility(EComponentMobility::Movable);
      Moved=Head->SetActorLocation(FVector(Q.X,Q.Y,Hit.ImpactPoint.Z+P.Z-Base.ImpactPoint.Z));
     }
    }
    if(Moved) ++Relocated;
    else {
     ++Unresolved;
     UE_CLOG(AuditPlacement,LogTemp,Warning,TEXT("SignalPlacementUnresolved head=%s gate=%d x=%.0f y=%.0f"),
      *Head->GetName(),Gate,P.X,P.Y);
    }
   }
   FSignalFace Face;
   Face.Head=Head;
   Face.Gate=Gate;
   TInlineComponentArray<UStaticMeshComponent*> Parts(Head);
   for(auto* Part:Parts) {
    const FName N=Part->GetFName();
    if(N==TEXT("Verde")) Face.Green=Part;
    if(N==TEXT("Amarillo")) Face.Amber=Part;
    if(N==TEXT("Rojo")) Face.Red=Part;
    if(N==TEXT("Peaton")) Face.Walk=Part;
    if(N==TEXT("PeatonRojo")) Face.Wait=Part;
   }
   if(AuditPlacement && Gate!=INDEX_NONE) {
    const FVector Final=Head->GetActorLocation();
    UE_LOG(LogTemp,Display,TEXT("SignalPlacement head=%s gate=%d lane=%d crossing=%d moved=%.0f x=%.0f y=%.0f yaw=%.0f"),
     *Head->GetName(),Gate,(*Groups)[Gate],(*Sites)[Gate],FVector::DistXY(P,Final),Final.X,Final.Y,Head->GetActorRotation().Yaw);
   }
   if(Face.Gate!=INDEX_NONE && Face.Green.IsValid() && Face.Amber.IsValid() && Face.Red.IsValid() && Face.Walk.IsValid() && Face.Wait.IsValid()) {
    Head->SetActorTickEnabled(false);
    SignalFaces.Add(Face);
   }
   if(Face.Gate==INDEX_NONE) {
    UE_LOG(LogTemp,Warning,TEXT("SignalUnassigned head=%s x=%.0f y=%.0f"),
     *Head->GetName(),Head->GetActorLocation().X,Head->GetActorLocation().Y);
    if(Head->Destroy()) ++Removed;
   } else {
    KeptHeads.Add(Head);
   }
  } else if (Head->Destroy()) {
   ++Removed;
  }
 }
 UE_LOG(LogTemp,Display,TEXT("Bogota poles: relocated from asphalt to verified sidewalk=%d awaiting suitable ground=%d"),Relocated,Unresolved);
 SeenHeads.Reset(); for(AActor* Head:KeptHeads)SeenHeads.Add(Head);
 if(Refresh) {
  UE_LOG(LogTemp,Display,TEXT("Bogota streamed signals: %d active, %d removed"),KeptHeads.Num(),Removed);
  return;
 }
 StopLines.Reset();
 for (int32 I=0; I<Counts->Num(); ++I)
  if ((*Counts)[I]!=-2) StopLines.FindOrAdd((*Lanes)[(*Groups)[I]]).Add((*Distances)[I]);
 PlatformMerges.Reset();
 if(auto* Cars=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Vehicles"))) for(AActor* Bus:*Cars) {
  if(!IsValid(Bus) || Bus->GetClass()->GetFName()!=TEXT("BP_Traffic_TransMilenio_C"))continue;
  auto* Points=TrafficArray<FVector>(Bus,TEXT("TransitStopPositions"));
  if(!Points || Points->IsEmpty())continue;
  int32 Shared=0,Prepared=0;
  for(FVector Platform:*Points) for(int32 I=0;I<2 && Lanes->IsValidIndex(I+2);++I) {
   AActor* Lane=(*Lanes)[I]; AActor* Outer=(*Lanes)[I+2];
   auto* A=Lane->FindComponentByClass<USplineComponent>(); auto* B=Outer->FindComponentByClass<USplineComponent>();
   if(!A || !B)continue;
   constexpr auto Space=ESplineCoordinateSpace::World;
   const double Stop=UBogotaLaneLibrary::ClosestDistance(A,Platform),Len=A->GetSplineLength();
   if(FVector::DistSquaredXY(A->GetLocationAtDistanceAlongSpline(Stop,Space),Platform)>FMath::Square(105.)) continue;
   ++Shared;
   for(double Up=3500.;Up<=19000.;Up+=150.) {
    const double At=FMath::Fmod(Stop-Up+Len,Len);
    if(!MergeStretch(Lane,A,At))continue;
    const double Bt=UBogotaLaneLibrary::ClosestDistance(B,A->GetLocationAtDistanceAlongSpline(At,Space));
    if(!MergeStretch(Outer,B,Bt)||!ParallelStretch(A,At,B,Bt))continue;
    PlatformMerges.FindOrAdd(Lane).Add({At,Stop,Platform});
    UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
     TEXT("PlatformApproach lane=%d merge=%.0f stop=%.0f position=%s"),I,At,Stop,*Platform.ToString());
    ++Prepared;break;
   }
  }
  UE_LOG(LogTemp,Display,TEXT("Bogota platforms: shared approaches=%d with upstream merge=%d"),Shared,Prepared);
  break;
 }
 LastManager=Manager;
 if(!Refresh)FleetTargets.Reset();
 BalanceAvenueSpawns(Manager,*Lanes);
 StreetManager=Manager;
 if(!Refresh && FParse::Param(FCommandLine::Get(),TEXT("BogotaDistrictTraffic")) && World->GetTimeSeconds()<2.) {
  // Never resize the fleet while the manager is iterating over it.
  World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(Manager,[Manager](){
   if(StreetManager.Get()==Manager)PopulateNeighborhoodTraffic(Manager);
  }));
 }
 StreetCounts=*Counts; StreetLegs=*Legs; StreetGreen.Init(false,Counts->Num());
 StreetSites.Reset();GateSites.Init(INDEX_NONE,Counts->Num());LaneEntrances.Reset();JunctionSpans.Reset();NextDetector=0.;
 GateOffsets.Init(0.,Counts->Num());CrossingPositions=*Centers;
 CrossingControls.Reset();CrossingControls.SetNum(Centers->Num());
 WestCrosswalkGates.Reset();
 const bool ClearWestBeforeWalk=FParse::Param(FCommandLine::Get(),TEXT("BogotaClearWestBeforeWalk"));
 const bool ProtectWestApproach=FParse::Param(FCommandLine::Get(),TEXT("BogotaKeepWestTransitCrosswalkClear"));
 TMap<FVector,int32> SiteIndices;
 struct FMovementPath {
  int32 Leg=INDEX_NONE;
  FVector Direction=FVector::ZeroVector;
  TArray<FVector> Points;
  bool StraightAvenue=false;
 };
 TMap<int32,TArray<FMovementPath>> JunctionPaths;
 const bool PairOppositeApproaches=FParse::Param(FCommandLine::Get(),TEXT("BogotaPairOppositeApproaches"));
 for(int32 I=0;I<Counts->Num();++I) {
  if((*Counts)[I]==-2)continue;
  double Best=TNumericLimits<double>::Max();FVector Center=FVector::ZeroVector;
  for(FVector J:*Junctions) {
   const double Gap=FVector::DistSquaredXY(Approaches[I],J);
   if(Gap<Best){Best=Gap;Center=J;}
  }
  const int32 TileX=FMath::RoundToInt(Center.X/100.),TileY=FMath::RoundToInt(Center.Y/100.);
  const double ClockOffset=FMath::Abs(TileX*7+TileY*13)%102;
  GateOffsets[I]=ClockOffset;
  if(CrossingControls.IsValidIndex((*Sites)[I])) {
   CrossingControls[(*Sites)[I]].Add(I);
    if((ClearWestBeforeWalk || ProtectWestApproach) &&
       FVector::DistSquaredXY((*Centers)[(*Sites)[I]],WestTransitCrosswalk)<FMath::Square(400.))
    WestCrosswalkGates.Add(I);
  }
  int32* Site=SiteIndices.Find(Center);
  if(!Site)Site=&SiteIndices.Add(Center,StreetSites.AddDefaulted());
  GateSites[I]=*Site;
  auto& State=StreetSites[*Site];
  State.Offset=ClockOffset;
  if((*Counts)[I]<=0)continue;
  State.Waiting.Init(-1.,FMath::Max(State.Waiting.Num(),(*Counts)[I]));
  StreetLegs[I]=FMath::Clamp(StreetLegs[I],0,(*Counts)[I]-1);
  AActor* Lane=(*Lanes)[(*Groups)[I]];
  LaneEntrances.FindOrAdd(Lane).Add(I);
  auto* Route=Lane->FindComponentByClass<USplineComponent>();
  // Find the closest point to the junction on this visit to the route.
  // Circular routes may revisit the same junction on a different approach.
  double Mid=0.,Error=Best;
  const double Length=Route->GetSplineLength();
  for(double Offset=100.;Offset<5500.;Offset+=100.) {
   const FVector Sample=Route->GetLocationAtDistanceAlongSpline(FMath::Fmod((*Distances)[I]+Offset,Length),ESplineCoordinateSpace::World);
   const double Squared=FVector::DistSquaredXY(Sample,Center);
   if(Squared<Error){Mid=Offset;Error=Squared;}
  }
  const double Span=FMath::Clamp(Mid*2.,700.,6500.);
  JunctionSpans.FindOrAdd(Lane).Add({(*Distances)[I],Span});
  if(PairOppositeApproaches) {
   constexpr auto Space=ESplineCoordinateSpace::World;
   auto& Path=JunctionPaths.FindOrAdd(*Site).AddDefaulted_GetRef();
   Path.Leg=StreetLegs[I];
   const int32 Group=(*Groups)[I];
   Path.StraightAvenue=Group<=3 || Group==6;
   Path.Direction=Route->GetDirectionAtDistanceAlongSpline((*Distances)[I],Space).GetSafeNormal2D();
   for(double Step=-450.;Path.StraightAvenue && Step<=Span+300.;Step+=100.) {
    const double Arc=FMath::Fmod((*Distances)[I]+Step+Length,Length);
    if(Route->GetDirectionAtDistanceAlongSpline(Arc,Space).Dot(Path.Direction)<.94)Path.StraightAvenue=false;
    Path.Points.Add(Route->GetLocationAtDistanceAlongSpline(Arc,Space));
   }
  }
 }
 // Run at most two opposing through movements in the same phase. Every
 // visit assigned to either movement must be straight and have lateral
 // clearance through the junction. Turning paths keep separate phases.
 for(const auto& Pair:JunctionPaths) {
  auto& Site=StreetSites[Pair.Key];
  Site.Counterflow.Init(INDEX_NONE,Site.Waiting.Num());
  for(int32 A=0;A<Site.Counterflow.Num();++A)for(int32 B=A+1;B<Site.Counterflow.Num();++B) {
   if(Site.Counterflow[A]!=INDEX_NONE || Site.Counterflow[B]!=INDEX_NONE)continue;
   bool Disjoint=true, Compared=false;
   for(const auto& First:Pair.Value)if(First.Leg==A) {
    for(const auto& Second:Pair.Value)if(Second.Leg==B) {
     Compared=true;
     if(!First.StraightAvenue || !Second.StraightAvenue || First.Direction.Dot(Second.Direction)>-.90) {
      Disjoint=false;
      break;
     }
     for(const FVector& Point:First.Points) {
      if(Second.Points.ContainsByPredicate([&](const FVector& Other){
       return FVector::DistSquaredXY(Other,Point)<FMath::Square(330.);
      })) {Disjoint=false;break;}
     }
     if(!Disjoint)break;
    }
    if(!Disjoint)break;
   }
   if(!Compared || !Disjoint)continue;
   Site.Counterflow[A]=B;Site.Counterflow[B]=A;
   UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
    TEXT("SignalOpposingApproaches site=%d first=%d second=%d"),Pair.Key,A,B);
  }
 }
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaUncontrolledConflicts"))) {
  // These intersections have transverse spline visits outside the authored
  // motor-vehicle gates. Keep the existing crosswalk phases and hold a
  // physical reservation across each measured conflict area.
  struct FConflictArea {
   FVector Center;
   double Radius;
   uint32 LaneMask=0;
   bool IncludeAuthoredSpan=false;
  };
  const FConflictArea Areas[]={
   {{12040.,-1900.,0.},1450.},
   {{-18820.,17350.,0.},1450.},
   {{-5300.,45400.,0.},1050.},
   {{5700.,-47470.,0.},1180.},
   {{9635.,-2720.,0.},1250.},
   {{-28910.,6810.,0.},1100.},
   {{29500.,-13200.,0.},1050.},
   {{-2360.,-41080.,0.},1000.}
  };
  int32 AreaCount=3;
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaFirstConflictOnly")))AreaCount=1;
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaFourConflicts")))AreaCount=4;
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaExtendedConflicts")))AreaCount=UE_ARRAY_COUNT(Areas);
  TArray<FConflictArea,TInlineAllocator<12>> ActiveAreas;
  ActiveAreas.Append(Areas,AreaCount);
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaNorthReturnConflict")))
   ActiveAreas[0]={FVector(12040.,-1180.,0.),1950.};
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaWestBusConflict")))
   ActiveAreas.Add({FVector(-29490.,6040.,0.),1500.});
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaSouthBusConflict")))
   ActiveAreas.Add(Areas[4]);
  // A turning car can meet the articulated bus nose to nose here.
  // Meter the approaches together, including pre-existing stop lines.
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaDistrictTraffic")))
   ActiveAreas.Add({EasternBusBend,EasternBusRadius,(1u<<0)|(1u<<2)|(1u<<6),true});
  constexpr uint32 ReturnLanes=(1u<<1)|(1u<<3);
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaReturnBusConflict")))
   ActiveAreas.Add({FVector(11960.,925.,0.),1510.,ReturnLanes|(1u<<6)});
  else if(FParse::Param(FCommandLine::Get(),TEXT("BogotaReturnMerge")))
   ActiveAreas.Add({FVector(12120.,265.,0.),850.,ReturnLanes});
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaSouthTransitConflict")))
   ActiveAreas.Add({FVector(25250.,-52150.,0.),1620.,1u<<6,true});
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaNorthTransitBend")))
   ActiveAreas.Add({FVector(-7820.,45010.,0.),1550.,(1u<<0)|(1u<<2)|(1u<<6),true});
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaEastTransitConflict")))
   ActiveAreas.Add({FVector(26220.,-15060.,0.),1550.,(1u<<6)|(1u<<7)|(1u<<26),true});
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaLocalTurnConflicts"))) {
   ActiveAreas.Add({FVector(19370.,-17780.,0.),1000.});
   ActiveAreas.Add({FVector(37620.,-38065.,0.),950.});
  }
  const bool ShareExistingGates=FParse::Param(FCommandLine::Get(),TEXT("BogotaLinkAuthoredGates"));
  constexpr auto Space=ESplineCoordinateSpace::World;
  for(int32 LaneIndex=0;LaneIndex<Lanes->Num();++LaneIndex) {
   AActor* Lane=(*Lanes)[LaneIndex];
   auto* Spline=Lane->FindComponentByClass<USplineComponent>();
   if(!Spline || Spline->GetSplineLength()<=0.)continue;
   const double Length=Spline->GetSplineLength();
   auto& Spans=JunctionSpans.FindOrAdd(Lane);
   for(int32 AreaIndex=0;AreaIndex<ActiveAreas.Num();++AreaIndex) {
    const auto& Area=ActiveAreas[AreaIndex];
    if(Area.LaneMask && (LaneIndex>=32 || (Area.LaneMask&(1u<<LaneIndex))==0))continue;
    auto Contains=[&](double Arc) {
     const FVector P=Spline->GetLocationAtDistanceAlongSpline(FMath::Fmod(Arc,Length),Space);
     return FVector::DistSquaredXY(P,Area.Center)<FMath::Square(Area.Radius);
    };
    bool Inside=Contains(0.);
    double Enter=-1.;
    int32 Added=0;
    // Scan beyond the route seam so the circular layout keeps one complete
    // entry and exit even when a default spline origin falls inside the area.
    for(double Arc=100.;Arc<Length+2.*Area.Radius+200.;Arc+=100.) {
     const bool Here=Contains(Arc);
     if(Inside==Here)continue;
     Inside=Here;
     if(Here) {
      if(Arc-50.>=Length)break;
      Enter=Arc-50.;
      continue;
     }
     const double Exit=Arc-50.;
     if(Enter<0. || Exit-Enter<230.)continue;
     auto* CoveringSpan=Spans.FindByPredicate([&](const FJunctionSpan& Span) {
      double Relative=FMath::Fmod(Span.Gate-Enter+Length,Length);
      if(Relative>Length*.5)Relative-=Length;
      return Relative>=-1800. && Relative<=250. && Relative+Span.Width>=Exit-Enter-100.;
     });
     if(CoveringSpan) {
      if((ShareExistingGates || Area.IncludeAuthoredSpan) && CoveringSpan->ConflictArea==INDEX_NONE) {
       CoveringSpan->ConflictArea=AreaIndex;
       ++Added;
      }
      continue;
     }
     const double Gate=FMath::Fmod(Enter+200.,Length);
     Spans.Add({Gate,Exit-Enter-200.,AreaIndex});
     StopLines.FindOrAdd(Lane).Add(Gate);
     ++Added;
    }
    UE_CLOG(Added>0 && FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
     TEXT("ConflictReservation area=%d lane=%s approaches=%d"),AreaIndex,*Lane->GetName(),Added);
   }
  }
 }
 if(Lanes->IsValidIndex(6)) {
  AActor* BusLane=(*Lanes)[6];
  const auto* BusRoute=BusLane?BusLane->FindComponentByClass<USplineComponent>():nullptr;
  auto AddBusYield=[&](double Gate,double Width,const FVector& ExpectedPosition) {
   if(!BusRoute || BusRoute->GetSplineLength()<=Gate+Width)return;
   const FVector GatePosition=BusRoute->GetLocationAtDistanceAlongSpline(Gate,ESplineCoordinateSpace::World);
   if(FVector::DistSquaredXY(GatePosition,ExpectedPosition)>=FMath::Square(350.))return;
   JunctionSpans.FindOrAdd(BusLane).Add({Gate,Width});
   StopLines.FindOrAdd(BusLane).Add(Gate);
   UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
    TEXT("TransitReturnYield gate=%.0f width=%.0f location=%s"),Gate,Width,*GatePosition.ToString());
  };
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaReturnBusYield")))
   AddBusYield(158000.,2900.,FVector(11200.,1940.,0.));
  if(FParse::Param(FCommandLine::Get(),TEXT("BogotaNorthBusYield")))
   AddBusYield(724050.,2850.,FVector(-4480.,39515.,0.));
 }
 auto KeepCrosswalkClear=[&](const FVector& Center,const FVector& Axis,const TCHAR* Label,bool OnlyCrosswalk=false) {
  constexpr auto Space=ESplineCoordinateSpace::World;
  const FVector Side(-Axis.Y,Axis.X,0.);
  for(int32 Group=0;Group<Lanes->Num();++Group) {
   AActor* Lane=(*Lanes)[Group];
   const auto* Route=Lane?Lane->FindComponentByClass<USplineComponent>():nullptr;
   if(!Route || Route->GetSplineLength()<2500.)continue;
   const double Length=Route->GetSplineLength();
   const auto InCrosswalk=[&](double Arc) {
    const FVector Delta=Route->GetLocationAtDistanceAlongSpline(FMath::Fmod(Arc,Length),Space)-Center;
    return FMath::Abs(Delta.Dot(Axis))<1420. && FMath::Abs(Delta.Dot(Side))<220. && FMath::Abs(Delta.Z)<170.;
   };
   bool Inside=InCrosswalk(0.);
   double Entry=-1.;
   for(double Arc=80.;Arc<Length+1900.;Arc+=80.) {
    const bool Next=InCrosswalk(Arc);
    if(Inside==Next)continue;
    Inside=Next;
    if(Inside) {
     if(Arc>=Length)break;
     Entry=Arc-40.;
     continue;
    }
    if(Entry<0. || Arc-Entry<180.)continue;
     double Width=Arc-Entry;
     if(OnlyCrosswalk && FVector::DistSquaredXY(Center,WestTransitCrosswalk)<FMath::Square(80.) &&
        Group==6 && FMath::Abs(Entry-117880.)<200.)
      Width+=950.;
    JunctionSpans.FindOrAdd(Lane).Add({Entry,Width,INDEX_NONE,OnlyCrosswalk});
    StopLines.FindOrAdd(Lane).Add(Entry);
    UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
     TEXT("CrosswalkKeepClear site=%s lane=%d gate=%.0f width=%.0f"),Label,Group,Entry,Width);
   }
  }
 };
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaKeepNorthCrosswalkClear")))
  KeepCrosswalkClear(NorthAvenueCrosswalk,FVector::ForwardVector,TEXT("north"));
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaKeepSoutheastCrosswalkClear")))
  KeepCrosswalkClear(FVector(23386.,-34310.,22.),FVector(2269.,308.,0.).GetSafeNormal2D(),TEXT("southeast"));
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaKeepNortheastCrosswalkClear")))
  KeepCrosswalkClear(FVector(7650.,31750.,22.),FVector(1500.,-724.,0.).GetSafeNormal2D(),TEXT("northeast"));
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaKeepCentralCrosswalkClear")))
  KeepCrosswalkClear(CentralAvenueCrosswalk,FVector(2015.,-1086.,0.).GetSafeNormal2D(),TEXT("central"));
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaKeepNorthwestCrosswalkClear")))
  KeepCrosswalkClear(NorthwestCrosswalk,FVector(2203.,-663.,0.).GetSafeNormal2D(),TEXT("northwest"));
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaNorthwestCrosswalkStorage")))
  KeepCrosswalkClear(NorthwestCrosswalk,FVector(2203.,-663.,0.).GetSafeNormal2D(),TEXT("northwest-storage"),true);
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaUpperAvenueCrosswalk")))
  KeepCrosswalkClear(UpperAvenueCrosswalk,FVector(1687.86,1562.41,0.).GetSafeNormal2D(),TEXT("upper-avenue"),true);
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaKeepBusJunctionCrosswalksClear"))) {
  KeepCrosswalkClear(NorthStationCrosswalk,FVector(542.,1014.,0.).GetSafeNormal2D(),TEXT("north-station"),true);
  KeepCrosswalkClear(EastJunctionCrosswalk,FVector(-433.,902.,0.).GetSafeNormal2D(),TEXT("east-junction"),true);
 }
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaKeepWestTransitCrosswalkClear")))
  KeepCrosswalkClear(WestTransitCrosswalk,FVector(18.,2300.,0.).GetSafeNormal2D(),TEXT("west-transit"),true);
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaConflictGeometry"))) {
  const FVector CentersToCheck[]={{12040.,-1900.,0.},{-18980.,17110.,0.},{-5300.,45400.,0.},{5710.,-47350.,0.}};
  constexpr auto Space=ESplineCoordinateSpace::World;
  for(int32 Group=0;Group<Lanes->Num();++Group) {
   auto* Lane=(*Lanes)[Group].Get();
   auto* Spline=Lane->FindComponentByClass<USplineComponent>();
   if(!Spline)continue;
   for(double Arc=0.;Arc<Spline->GetSplineLength();Arc+=200.) {
    const FVector Position=Spline->GetLocationAtDistanceAlongSpline(Arc,Space);
    for(int32 Site=0;Site<UE_ARRAY_COUNT(CentersToCheck);++Site) {
     if(FVector::DistSquaredXY(Position,CentersToCheck[Site])>FMath::Square(2800.))continue;
     const FVector Forward=Spline->GetDirectionAtDistanceAlongSpline(Arc,Space);
     UE_LOG(LogTemp,Display,TEXT("ConflictSample site=%d group=%d arc=%.0f x=%.0f y=%.0f z=%.0f yaw=%.0f"),
      Site,Group,Arc,Position.X,Position.Y,Position.Z,Forward.Rotation().Yaw);
    }
   }
   for(int32 Gate=0;Gate<Groups->Num();++Gate) {
    if((*Groups)[Gate]!=Group)continue;
    for(int32 Site=0;Site<UE_ARRAY_COUNT(CentersToCheck);++Site) {
     if(FVector::DistSquaredXY(Approaches[Gate],CentersToCheck[Site])>FMath::Square(4000.))continue;
     const auto* Spans=JunctionSpans.Find(Lane);
     const auto* Span=Spans?Spans->FindByPredicate([&](const FJunctionSpan& Item){return Item.Gate==(*Distances)[Gate];}):nullptr;
     UE_LOG(LogTemp,Display,TEXT("ConflictGate site=%d group=%d gate=%d arc=%.0f count=%d width=%.0f x=%.0f y=%.0f"),
      Site,Group,Gate,(*Distances)[Gate],(*Counts)[Gate],Span?Span->Width:0.,Approaches[Gate].X,Approaches[Gate].Y);
    }
   }
  }
 }
 // A zebra shared by two junctions needs the same walk interval on both.
 // Keep vehicle detectors local while synchronising the associated clocks.
 TArray<int32> Parent;
 for(int32 I=0;I<StreetSites.Num();++I) Parent.Add(I);
 auto Root=[&](int32 I){while(Parent[I]!=I) I=Parent[I];return I;};
 for(int32 I=0;I<CrossingControls.Num();++I) {
  if(CrossingControls[I].IsEmpty())continue;
  const int32 Site=GateSites[CrossingControls[I][0]];
  for(int32 J=I;J<CrossingControls.Num();++J) {
   if(FVector::DistSquaredXY(CrossingPositions[I],CrossingPositions[J])>FMath::Square(2400.))continue;
   for(int32 Gate:CrossingControls[J]) Parent[Root(GateSites[Gate])]=Root(Site);
  }
 }
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaCoordinateNorthSignals"))) {
  auto FindApproach=[&](int32 Group,double Distance)->int32 {
   for(int32 Gate=0;Gate<Groups->Num();++Gate)
    if((*Groups)[Gate]==Group && (*Counts)[Gate]>0 && FMath::Abs((*Distances)[Gate]-Distance)<120.)
     return Gate;
   return INDEX_NONE;
  };
  const auto Coordinate=[&](int32 Group,double Crossing,double Exit) {
   const int32 CrosswalkGate=FindApproach(Group,Crossing);
   const int32 DownstreamGate=FindApproach(Group,Exit);
   if(CrosswalkGate==INDEX_NONE || DownstreamGate==INDEX_NONE)return;
   const int32 CrossingSite=Root(GateSites[CrosswalkGate]), DownstreamSite=Root(GateSites[DownstreamGate]);
   if(CrossingSite!=DownstreamSite) {
    // Publish the same vehicle and pedestrian windows at both junctions.
    // Each junction still selects its own compatible vehicle approaches.
    Parent[DownstreamSite]=CrossingSite;
    UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
     TEXT("NorthSignalCoordination crossing=%d exit=%d"),CrosswalkGate,DownstreamGate);
   }
  };
  Coordinate(3,102353.,106137.);
 }
 for(int32 I=0;I<GateSites.Num();++I) if(GateSites[I]!=INDEX_NONE)
  GateOffsets[I]=StreetSites[Root(GateSites[I])].Offset;
 for(int32 I=0;I<StreetSites.Num();++I) StreetSites[I].Offset=StreetSites[Root(I)].Offset;
 CoordinatedAvenueGates.Reset();
 if(FParse::Param(FCommandLine::Get(),TEXT("BogotaCoordinatedAvenue"))) {
  // The two directions have separate approaches and detectors at each
  // junction. Use consecutive gates on the same spline, including the buses
  // that share the main avenue. Do not use the crosswalk-only gates as inputs.
  for(int32 LaneIndex:{0,1,2,3,6}) {
   if(!Lanes->IsValidIndex(LaneIndex))continue;
   AActor* Lane=(*Lanes)[LaneIndex];
   const auto* Entrances=LaneEntrances.Find(Lane);
   if(!Entrances)continue;
   for(int32 Index=1;Index<Entrances->Num();++Index) {
    const int32 Entry=(*Entrances)[Index-1], Exit=(*Entrances)[Index];
    if(GateSites[Entry]==GateSites[Exit])continue;
    if(((*Sites)[Entry]==18 || (*Sites)[Entry]==46) && (*Sites)[Exit]==45)
     CoordinatedAvenueGates.Emplace(Entry,Exit);
   }
  }
 }
 UpdateStreetPhases(World);
 UE_LOG(LogTemp,Display,TEXT("Bogota movement-linked signal heads=%d of %d"),SignalFaces.Num(),KeptHeads.Num());
 UE_LOG(LogTemp,Display,TEXT("Bogota traffic: %d routes, %d heads removed, %d pedestrian yield gates"),Routes.Num(),Removed,YieldGates);
}
}

namespace {
// Change itinerary only on coincident authored approaches before they diverge.
void ChooseConnectedTurn(AActor* Car, AActor* Lane, USplineComponent* Route, double Distance, bool Replan=false) {
 AActor* Manager=StreetManager.Get();
 if (!IsValid(Manager) || Manager->GetWorld()!=Car->GetWorld()) return;
 const int32 Slot=Car->GetUniqueID()%53;
 static const bool BlendReplan=FParse::Param(FCommandLine::Get(),TEXT("BogotaBlendReplan"));
 if ((!BlendReplan || !Replan) && GFrameCounter%53!=Slot) return;
 static TMap<TWeakObjectPtr<AActor>,double> NextChoice;
 const double Now=Car->GetWorld()->GetTimeSeconds();
 if (Now<NextChoice.FindRef(Car)) return;
 for (auto It=NextChoice.CreateIterator();It;++It) if (!It.Key().IsValid()) It.RemoveCurrent();
 NextChoice.Add(Car,Now+(Replan&&BlendReplan?2.+Slot*.045:5.+Slot*.1));
 auto* Routes=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Lanes"));
 auto* Vehicles=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Vehicles"));
 auto* Assignments=TrafficArray<int32>(Manager,TEXT("LaneIndices"));
 auto* Groups=TrafficArray<int32>(Manager,TEXT("R5GateLanes"));
 auto* Gates=TrafficArray<double>(Manager,TEXT("R5GateDistances"));
 if (!Routes || !Vehicles || !Assignments || !Groups || !Gates || Groups->Num()!=Gates->Num()) return;
 const int32 Index=Vehicles->IndexOfByKey(Car), Old=Routes->IndexOfByKey(Lane);
 if (!Assignments->IsValidIndex(Index) || Old<0 || Old==6 || (*Assignments)[Index]!=Old) return;
 TArray<int32,TInlineAllocator<32>> Loads;
 if(FleetTargets.Num()==Routes->Num()) {
  Loads.Init(0,Routes->Num());
  for(int32 Group:*Assignments)if(Loads.IsValidIndex(Group))++Loads[Group];
  if(!Replan && Loads[Old]<=FMath::Max(1,FleetTargets[Old]*2/3))return;
 }
 constexpr auto Space=ESplineCoordinateSpace::World;
 auto Sample=[&](USplineComponent* S,double D) {
  return S->GetLocationAtDistanceAlongSpline(FMath::Fmod(D+S->GetSplineLength(),S->GetSplineLength()),Space);
 };
 const FVector Position=Sample(Route,Distance);
 if(InsideEasternBusBend(Position))return;
 auto NearGate=[&](int32 Group,double D,double Length) {
  for(int32 I=0;I<Groups->Num();++I) if ((*Groups)[I]==Group) {
   const double Delta=FMath::Abs((*Gates)[I]-D);
   if (FMath::Min(Delta,Length-Delta)<1500.) return true;
  }
  return false;
 };
 auto IncomingGate=[&](int32 Group,double Along,double Length) {
  double Best=2200.;
  int32 Gate=INDEX_NONE;
  for(int32 I=0;I<Groups->Num();++I)if((*Groups)[I]==Group && StreetCounts.IsValidIndex(I) && StreetCounts[I]>0) {
   const double Ahead=FMath::Fmod((*Gates)[I]-Along+Length,Length);
   if(Ahead<Best) {Best=Ahead;Gate=I;}
  }
  // Within the controlled approach, stay behind the same stop line.
  return Best<(BlendReplan ? 410.+D(Fields(Car).HalfLength,Car) : 700.) ? INDEX_NONE : Gate;
 };
 const bool NearOriginalGate=NearGate(Old,Distance,Route->GetSplineLength());
 const int32 OriginalGate=Replan && NearOriginalGate?IncomingGate(Old,Distance,Route->GetSplineLength()):INDEX_NONE;
 if(NearOriginalGate && OriginalGate==INDEX_NONE)return;
 const int32 Offset=(Index+int32(Now))%Routes->Num();
 for(int32 N=0;N<Routes->Num();++N) {
  const int32 Candidate=(N+Offset)%Routes->Num();
  AActor* Target=(*Routes)[Candidate];
  if(!IsValid(Target)||Candidate==Old||Candidate==6) continue;
  if(!Loads.IsEmpty() && Loads[Candidate]>=FleetTargets[Candidate]+(Replan?2:1))continue;
  auto* BusOnly=FindFProperty<FBoolProperty>(Target->GetClass(),TEXT("BusOnly"));
  if(!BusOnly || BusOnly->GetPropertyValue_InContainer(Target)) continue;
  auto* S=Target->FindComponentByClass<USplineComponent>();
  if(!S || S->GetSplineLength()<5000.) continue;
  const double At=UBogotaLaneLibrary::ClosestDistance(S,Position);
  bool Restricted=false;PlatformGap(Target,At,S->GetSplineLength(),Restricted);
  if(Restricted)continue;
  // For a stopped driver use an aligned merge for a small separation
  // between two authored copies of the same road.
  const bool Blend=Replan && BlendReplan;
  const FVector OffsetFromTarget=Position-Sample(S,At);
  const double HandoverTolerance=Blend?60.:5.;
  const double NeighbourTolerance=Blend?95.:15.;
  const FVector Heading=Route->GetDirectionAtDistanceAlongSpline(Distance,Space);
  const FVector TargetHeading=S->GetDirectionAtDistanceAlongSpline(At,Space);
  if(OffsetFromTarget.SizeSquared()>FMath::Square(HandoverTolerance) ||
     FVector::DistSquared(Sample(S,At-350.),Sample(Route,Distance-350.))>FMath::Square(NeighbourTolerance) ||
     FVector::DistSquared(Sample(S,At+700.),Sample(Route,Distance+700.))>FMath::Square(NeighbourTolerance) ||
     (Blend && Heading.Dot(TargetHeading)<.985) ||
     FVector::DistSquared(Sample(S,At+4200.),Sample(Route,Distance+4200.))<FMath::Square(360.)) continue;
  const bool NearDestinationGate=NearGate(Candidate,At,S->GetSplineLength());
  if(NearOriginalGate || NearDestinationGate) {
   const int32 CandidateGate=Replan?IncomingGate(Candidate,At,S->GetSplineLength()):INDEX_NONE;
   if(OriginalGate==INDEX_NONE || CandidateGate==INDEX_NONE ||
      GateSites[OriginalGate]!=GateSites[CandidateGate] || StreetLegs[OriginalGate]!=StreetLegs[CandidateGate] ||
      FVector::DistSquaredXY(Sample(S,(*Gates)[CandidateGate]),Sample(Route,(*Gates)[OriginalGate]))>FMath::Square(90.))continue;
  }
  if(Replan) {
   bool ExitClear=true;
   for(double Step:{1200.,2200.,3200.,4200.}) {
    const FVector Point=Sample(S,At+Step);
    for(AActor* Other:*Vehicles)if(IsValid(Other)&&Other!=Car) {
     const auto& Body=Fields(Other);
     if(Body.Valid() && FVector::DistSquared(Point,V(Body.Next,Other))<FMath::Square(D(Body.HalfLength,Other)+220.)) {
      ExitClear=false;
      break;
     }
    }
    if(!ExitClear)break;
   }
   if(!ExitClear)continue;
  }
  auto* LP=FindFProperty<FObjectPropertyBase>(Car->GetClass(),TEXT("Lane"));
  auto* Dp=FindFProperty<FDoubleProperty>(Car->GetClass(),TEXT("Distance"));
  auto* Prev=FindFProperty<FDoubleProperty>(Car->GetClass(),TEXT("PreviousDistance"));
  if(!LP || !Dp || !Prev) return;
  LP->SetObjectPropertyValue_InContainer(Car,Target);
  Dp->SetPropertyValue_InContainer(Car,At);
  Prev->SetPropertyValue_InContainer(Car,At);
  (*Assignments)[Index]=Candidate;
  if(Blend && OffsetFromTarget.SizeSquared()>25.)Merges.Add(Car,{OffsetFromTarget,0.});
  NextChoice[Car]=Now+60.;
  UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,TEXT("TrafficTurn car=%s from=%d to=%d replan=%d"),*Car->GetName(),Old,Candidate,Replan);
  return;
 }
}
TMap<TWeakObjectPtr<AActor>,TWeakObjectPtr<AActor>> ResumeAfterPlatform;
void TryParallelLane(AActor* Car,AActor* Lane,USplineComponent* Source,double Along,bool ForPlatform,AActor* BalanceTarget) {
 AActor* Manager=StreetManager.Get();
 if (!Manager || Manager->GetWorld()!=Car->GetWorld() || Merges.Contains(Car)) return;
 static TMap<TWeakObjectPtr<AActor>,double> Retry;
 const double Now=Car->GetWorld()->GetTimeSeconds();
 if (!ForPlatform && Now<Retry.FindRef(Car)) return;
 for(auto It=Retry.CreateIterator();It;++It) if(!It.Key().IsValid()) It.RemoveCurrent();
 for(auto It=Merges.CreateIterator();It;++It) if(!It.Key().IsValid()) It.RemoveCurrent();
 Retry.Add(Car,Now+3.+(Car->GetUniqueID()%9)*.1);
 auto* Cars=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Vehicles"));
 auto* Lanes=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Lanes"));
 auto* Assign=TrafficArray<int32>(Manager,TEXT("LaneIndices"));
 if(!Cars || !Lanes || !Assign) return;
 const int32 Index=Cars->IndexOfByKey(Car),Old=Lanes->IndexOfByKey(Lane);
 if(!Assign->IsValidIndex(Index)||Old<0||Old>3||(*Assign)[Index]!=Old) return;
 AActor* Resume=ResumeAfterPlatform.FindRef(Car).Get();
 if(ForPlatform || (Resume && BalanceTarget!=Resume))BalanceTarget=nullptr;
 constexpr auto World=ESplineCoordinateSpace::World;
 auto Sample=[&](USplineComponent* S,double At){return S->GetLocationAtDistanceAlongSpline(At,World);};
 if(!MergeStretch(Lane,Source,Along)) return;
 const FVector P=Sample(Source,Along), Heading=Source->GetDirectionAtDistanceAlongSpline(Along,World).GetSafeNormal2D();
 const FVector Side(-Heading.Y,Heading.X,0.);
 // Require an actual downstream obstacle. A red light alone never prompts a merge.
 bool Blocked=false;
 for(AActor* Other:*Cars) if(IsValid(Other)&&Other!=Car) {
  const auto& B=Fields(Other); if(!B.Valid()) continue;
  const FVector Delta=V(B.Next,Other)-P;
  const double Ahead=Delta.Dot(Heading);
  if(Ahead>0. && Ahead<3100. && FMath::Abs(Delta.Dot(Side))<120. && FMath::Abs(Delta.Z)<150.) {
   if(Ahead<D(Fields(Car).HalfLength,Car)+D(B.HalfLength,Other)+900.) return;
   Blocked=true;
  }
 }
 if(!Blocked && !ForPlatform && !Resume && !BalanceTarget) return;
 for(int32 I=0;I<FMath::Min(4,Lanes->Num());++I) {
  AActor* Target=(*Lanes)[I]; if(!IsValid(Target)||I==Old) continue;
  if(Resume && !ForPlatform && Target!=Resume)continue;
  if(BalanceTarget && !Blocked && Target!=BalanceTarget)continue;
  auto* S=Target->FindComponentByClass<USplineComponent>();if(!S)continue;
  const double At=UBogotaLaneLibrary::ClosestDistance(S,P);
  const FVector Q=Sample(S,At),Offset=P-Q;
  bool Restricted=false;PlatformGap(Target,At,S->GetSplineLength(),Restricted);
  if(Restricted || !MergeStretch(Target,S,At) || !ParallelStretch(Source,Along,S,At))continue;
  bool Clear=true;
  for(AActor* Other:*Cars) if(IsValid(Other)&&Other!=Car){
   const auto& B=Fields(Other);if(!B.Valid()){Clear=false;break;}
   const FVector Delta=V(B.Next,Other)-Q;
   if(FMath::Abs(Delta.Z)>180.||FMath::Abs(Delta.Dot(Side))>(D(B.HalfWidth,Other)+(MotoTracking::Riders.Contains(Car)?MotoTracking::HalfWidth+35.:165.))) continue;
   const double Long=Delta.Dot(Heading);
   if(Long<2600.+D(B.HalfLength,Other) && Long>-(900.+D(B.Speed,Other)*2.+D(B.HalfLength,Other))){Clear=false;break;}
  }
  if(!Clear) continue;
  auto* LP=FindFProperty<FObjectPropertyBase>(Car->GetClass(),TEXT("Lane"));
  auto* DP=FindFProperty<FDoubleProperty>(Car->GetClass(),TEXT("Distance"));
  auto* PP=FindFProperty<FDoubleProperty>(Car->GetClass(),TEXT("PreviousDistance"));
  if(!LP||!DP||!PP)return;
  LP->SetObjectPropertyValue_InContainer(Car,Target);DP->SetPropertyValue_InContainer(Car,At);PP->SetPropertyValue_InContainer(Car,At);
  (*Assign)[Index]=I;Merges.Add(Car,{Offset,0.});Retry[Car]=Now+30.;
  if(ForPlatform){
   ResumeAfterPlatform.Add(Car,Lane);
   Retry[Car]=Now+5.;
  } else if(Resume==Target) {
   ResumeAfterPlatform.Remove(Car);
   UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,TEXT("PlatformReturn car=%s from=%d to=%d"),*Car->GetName(),Old,I);
  }
  UE_CLOG(ForPlatform && FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,TEXT("PlatformMerge car=%s from=%d to=%d"),*Car->GetName(),Old,I);
  UE_CLOG(Target==BalanceTarget && FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
   TEXT("AvenueLaneBalance t=%.1f car=%s from=%d to=%d"),Now,*Car->GetName(),Old,I);
  UE_LOG(LogTemp,Verbose,TEXT("Bogota lane change %d -> %d"),Old,I);return;
 }
}
struct FWalkRequest {
 FVector Start, End;
 double UpdatedAt;
 FVector CrossingStart, CrossingEnd;
};
TMap<TWeakObjectPtr<AActor>, FWalkRequest> WalkRequests;

// Resume the authored exit animation at an open door. The original passenger
// stays invisible at the destination until its travelling visual walks there.
bool BeginPassengerExit(AActor* Bus,AActor* Rider,int32 Station,const TArray<AActor*>& People) {
 UClass* Class=Rider->GetClass();
 auto* Ref=FindFProperty<FObjectPropertyBase>(Class,TEXT("VisualActor"));
 auto* Visual=Ref?Cast<AActor>(Ref->GetObjectPropertyValue_InContainer(Rider)):nullptr;
 auto* Door=FindFProperty<FObjectPropertyBase>(Bus->GetClass(),TEXT("TransitDoorUser"));
 auto* Origin=FindFProperty<FIntProperty>(Class,TEXT("Station"));
 auto* State=FindFProperty<FIntProperty>(Class,TEXT("State"));
 auto* Wait=FindFProperty<FStructProperty>(Class,TEXT("WaitPoint"));
 auto* MeshRef=FindFProperty<FObjectPropertyBase>(Class,TEXT("PassengerMesh"));
 auto* Mesh=MeshRef?Cast<USceneComponent>(MeshRef->GetObjectPropertyValue_InContainer(Rider)):nullptr;
 if(!IsValid(Visual)||!Door||!Origin||!State||!Wait||!Mesh)return false;
 if(auto* Occupant=Cast<AActor>(Door->GetObjectPropertyValue_InContainer(Bus)); IsValid(Occupant) && Occupant!=Rider) {
  if(Occupant->GetClass()!=Class || (State->GetPropertyValue_InContainer(Occupant)!=0 && State->GetPropertyValue_InContainer(Occupant)!=3))return false;
 }
 const FVector Here=Bus->GetActorLocation();
 const auto* Stops=TrafficArray<FVector>(Bus,TEXT("TransitStopPositions"));
 if(!Stops || !Stops->IsValidIndex(Station) || FVector::DistSquaredXY((*Stops)[Station],Here)>FMath::Square(360.))return false;
 FVector Platform=FVector::ZeroVector;double Best=FMath::Square(1900.);
 for(AActor* Other:People) {
  if(!IsValid(Other)||Other->GetClass()!=Class||Other==Rider || Origin->GetPropertyValue_InContainer(Other)!=Station)continue;
  const FVector P=*Wait->ContainerPtrToValuePtr<FVector>(Other);
  const double Gap=FVector::DistSquaredXY(P,Here);
  if(Gap<Best){Best=Gap;Platform=P;}
 }
 if(Platform.IsZero())return false;
 Door->SetObjectPropertyValue_InContainer(Bus,Rider);
 Mesh->SetVisibility(false,true);
 Rider->SetActorLocation(Platform,false,nullptr,ETeleportType::TeleportPhysics);
 *Wait->ContainerPtrToValuePtr<FVector>(Rider)=Platform;
 Origin->SetPropertyValue_InContainer(Rider,Station);
 State->SetPropertyValue_InContainer(Rider,4);
 Rider->SetActorHiddenInGame(false);
 Visual->SetActorTickEnabled(true);
 Rider->SetActorTickEnabled(true);
 UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,TEXT("Transit doorway exit passenger=%s station=%d bus=%s"),*Rider->GetName(),Station,*Bus->GetName());
 return true;
}

// The Blueprint also runs the door and station state machines. Read their
// result once, after that tick, when composing the physical movement limit.
bool RouteRiderFlag(ACharacter* Rider,const TCHAR* Name) {
 const auto* Flag=FindFProperty<FBoolProperty>(Rider->GetClass(),Name);
 return Flag && Flag->GetPropertyValue_InContainer(Rider);
}

struct FPlayerTransitTrip {
 TWeakObjectPtr<UWorld> World;
 TWeakObjectPtr<ACharacter> Rider;
 TWeakObjectPtr<AActor> Bus;
 TWeakObjectPtr<ACameraActor> Camera;
 FVector StartPlatform=FVector::ZeroVector;
 FVector StartBusLocation=FVector::ZeroVector;
 int32 Origin=INDEX_NONE;
 bool CollisionEnabled=true;
 bool RequestedExit=false;
 FName SaveAnchor;
};
FPlayerTransitTrip PlayerTransitTrip;

int32 OpenTransitStation(AActor* Bus) {
 const auto* Class=Bus->GetClass();
 const auto* Dwell=FindFProperty<FDoubleProperty>(Class,TEXT("TransitDwell"));
 const auto* Door=FindFProperty<FDoubleProperty>(Class,TEXT("DoorAlphaLeft"));
 const auto* Station=FindFProperty<FIntProperty>(Class,TEXT("TransitLastStation"));
 const auto* Stops=TrafficArray<FVector>(Bus,TEXT("TransitStopPositions"));
 const auto& F=Fields(Bus);
 if(!Dwell || !Door || !Station || !Stops || !F.Valid() ||
    Dwell->GetPropertyValue_InContainer(Bus)<=0. || Door->GetPropertyValue_InContainer(Bus)<.85 ||
    D(F.Speed,Bus)>5.) return INDEX_NONE;
 const int32 Index=Station->GetPropertyValue_InContainer(Bus);
 return Stops->IsValidIndex(Index) && FVector::DistSquaredXY((*Stops)[Index],Bus->GetActorLocation())<FMath::Square(380.)
  ? Index : INDEX_NONE;
}

bool FindTransitPlatform(AActor* Rider,AActor* Bus,FVector& Point,const UCapsuleComponent* Capsule=nullptr) {
 auto* World=Rider->GetWorld();
 FCollisionQueryParams Query(SCENE_QUERY_STAT(BogotaPlayerTransitPlatform),true,Rider);
 Query.AddIgnoredActor(Bus);
 const double Height=Capsule?Capsule->GetScaledCapsuleHalfHeight():88.;
 const FTransform Transform=Bus->GetActorTransform();
 for(double Out:{260.,340.,420.}) for(double Along:{380.,290.,470.,200.,560.}) {
  const FVector Probe=Transform.TransformPosition(FVector(Along,-Out,110.));
  FHitResult Hit;
  if(!World->LineTraceSingleByObjectType(Hit,Probe+FVector(0,0,100),Probe-FVector(0,0,200),
       FCollisionObjectQueryParams(ECC_WorldStatic),Query) || Hit.ImpactNormal.Z<.7)continue;
  const auto* Mesh=Cast<UStaticMeshComponent>(Hit.GetComponent());
  if(!Mesh || !Mesh->GetStaticMesh())continue;
  const FString Name=Mesh->GetStaticMesh()->GetName();
  if(!Name.Contains(TEXT("EstacionTransmi")) && !Name.Contains(TEXT("Anden")) && !Name.Contains(TEXT("Sidewalk")))continue;
  const FVector Exit=Hit.ImpactPoint+FVector(0,0,Height+3.);
  if(Capsule && World->OverlapBlockingTestByProfile(Exit,FQuat::Identity,Capsule->GetCollisionProfileName(),
     FCollisionShape::MakeCapsule(Capsule->GetScaledCapsuleRadius(),Height),Query))continue;
  Point=Exit;
  return true;
 }
 return false;
}

bool PlayerTransitPlatform(ACharacter* Rider,AActor* Bus,FVector& Point) {
 return FindTransitPlatform(Rider,Bus,Point,Rider->GetCapsuleComponent());
}

void UpdateTransitCamera(ACharacter* Rider,AActor* Bus,APlayerController* PC) {
 const auto Pose=Bus->GetActorTransform();
 const FVector Aim=Pose.TransformPosition(FVector(0.,0.,210.));
 const FVector Target=Pose.TransformPosition(FVector(-1300.,0.,620.));
 FCollisionQueryParams Query(SCENE_QUERY_STAT(BogotaPlayerTransitCamera),false,Rider);
 Query.AddIgnoredActor(Bus);
 FHitResult Hit;
 if(auto* Camera=PlayerTransitTrip.Camera.Get())Query.AddIgnoredActor(Camera);
 const auto Shape=FCollisionShape::MakeSphere(32.);
 const bool Blocked=Rider->GetWorld()->SweepSingleByChannel(Hit,Aim,Target,FQuat::Identity,ECC_WorldStatic,Shape,Query);
 const FVector View=Blocked && !Hit.bStartPenetrating ? Hit.Location : Target;
 const FRotator Rotation=(Aim-View).Rotation();
 if(!PlayerTransitTrip.Camera.IsValid()) {
  PlayerTransitTrip.Camera=Rider->GetWorld()->SpawnActor<ACameraActor>(View,Rotation);
 }
 if(auto* Camera=PlayerTransitTrip.Camera.Get()) {
  Camera->SetActorLocationAndRotation(View,Rotation);
  if(PC->GetViewTarget()==Rider)PC->SetViewTarget(Camera);
 }
}

void EndPlayerTransit(ACharacter* Rider,APlayerController* PC,FVector Platform,int32 Station) {
 const AActor* Bus=PlayerTransitTrip.Bus.Get();
 const double Travel=Bus?FVector::DistXY(Bus->GetActorLocation(),PlayerTransitTrip.StartBusLocation):0.;
 if(auto* Camera=PlayerTransitTrip.Camera.Get()) {
  if(PC->GetViewTarget()==Camera)PC->SetViewTarget(Rider);
  Camera->Destroy();
 }
 Rider->Tags.Remove(PlayerTransitTrip.SaveAnchor);
 Rider->DetachFromActor(FDetachmentTransformRules::KeepWorldTransform);
 Rider->SetActorLocation(Platform,false,nullptr,ETeleportType::TeleportPhysics);
 Rider->SetActorEnableCollision(PlayerTransitTrip.CollisionEnabled);
 Rider->GetCharacterMovement()->SetMovementMode(MOVE_Walking);
 UE_LOG(LogTemp,Display,TEXT("PlayerTransit exit station=%d origin=%d displacement=%.0f"),
  Station,PlayerTransitTrip.Origin,Travel);
 PlayerTransitTrip={};
}

void TickPlayerTransit(UWorld* World,AActor* Manager) {
 static TWeakObjectPtr<UWorld> PreviousWorld;
 static uint64 Frame=MAX_uint64;
 if(PreviousWorld.Get()==World && Frame==GFrameCounter)return;
 PreviousWorld=World; Frame=GFrameCounter;
 auto* PC=UGameplayStatics::GetPlayerController(World,0);
 auto* Rider=PC?Cast<ACharacter>(PC->GetPawn()):nullptr;
 if(!IsValid(Rider) || PC->IsPaused())return;
 // On the Repartos map the city simulation owns the rider and doorway.
 if(Rider->ActorHasTag(TEXT("TMRide")) || Rider->ActorHasTag(TEXT("TMReady")) ||
    Rider->ActorHasTag(TEXT("TMPlatform")) || Rider->ActorHasTag(TEXT("TMExiting")))return;
 const bool Use=PC->WasInputKeyJustPressed(EKeys::E) || PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Bottom);
#if !UE_BUILD_SHIPPING
 const bool Test=FParse::Param(FCommandLine::Get(),TEXT("BogotaPlayerTransitQA"));
 static TWeakObjectPtr<UWorld> CompletedTest;
#else
 constexpr bool Test=false;
#endif
 if(PlayerTransitTrip.World.Get()!=World || PlayerTransitTrip.Rider.Get()!=Rider)PlayerTransitTrip={};
 if(PlayerTransitTrip.Rider.IsValid()) {
  AActor* Bus=PlayerTransitTrip.Bus.Get();
  if(!Bus) {
   EndPlayerTransit(Rider,PC,PlayerTransitTrip.StartPlatform,INDEX_NONE);
   return;
  }
  if(Rider->GetAttachParentActor()!=Bus) {
   EndPlayerTransit(Rider,PC,Rider->GetActorLocation(),INDEX_NONE);
   return;
  }
  const int32 Station=OpenTransitStation(Bus);
  if(Use)PlayerTransitTrip.RequestedExit=!PlayerTransitTrip.RequestedExit;
  FVector Platform;
  if((PlayerTransitTrip.RequestedExit || (Test && Station!=PlayerTransitTrip.Origin)) &&
     Station!=INDEX_NONE && PlayerTransitPlatform(Rider,Bus,Platform)) {
   EndPlayerTransit(Rider,PC,Platform,Station);
#if !UE_BUILD_SHIPPING
   if(Test)CompletedTest=World;
#endif
   return;
  }
  UpdateTransitCamera(Rider,Bus,PC);
  if(GEngine)GEngine->AddOnScreenDebugMessage(991210,.15f,FColor::White,
    PlayerTransitTrip.RequestedExit?TEXT("Bajar en la siguiente parada"):TEXT("E / A para pedir parada"));
  return;
 }
#if !UE_BUILD_SHIPPING
 if(Test && CompletedTest.Get()==World)return;
#endif
 if(RouteRiderFlag(Rider,TEXT("Riding")) || RouteRiderFlag(Rider,TEXT("RoadActive")) ||
    !Rider->GetCharacterMovement()->IsMovingOnGround())return;
 const auto* Cars=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Vehicles"));
 if(!Cars)return;
 for(AActor* Bus:*Cars) {
  if(!IsValid(Bus) || Bus->GetClass()->GetFName()!=TEXT("BP_Traffic_TransMilenio_C"))continue;
  if(!Test && FVector::DistSquaredXY(Bus->GetActorLocation(),Rider->GetActorLocation())>FMath::Square(1200.))continue;
  const int32 Station=OpenTransitStation(Bus);
  if(Station==INDEX_NONE)continue;
  FVector Platform;
  if(!PlayerTransitPlatform(Rider,Bus,Platform))continue;
  if(Test && !Rider->TeleportTo(Platform,Rider->GetActorRotation()))continue;
  if(FVector::DistSquared(Rider->GetActorLocation(),Platform)>FMath::Square(170.))continue;
  if(GEngine)GEngine->AddOnScreenDebugMessage(991210,.15f,FColor::White,TEXT("E / A para subir al TransMilenio"));
  if(!Use && !Test)return;
  if(!Rider->AttachToActor(Bus,FAttachmentTransformRules::KeepWorldTransform))return;
  const FName SaveAnchor(*(FString(TEXT("BogotaTransitPlatform "))+Platform.ToString()));
  PlayerTransitTrip={World,Rider,Bus,nullptr,Platform,Bus->GetActorLocation(),Station,Rider->GetActorEnableCollision(),false,SaveAnchor};
  Rider->Tags.AddUnique(SaveAnchor);
  Rider->GetCharacterMovement()->StopMovementImmediately();
  Rider->GetCharacterMovement()->DisableMovement();
  Rider->SetActorEnableCollision(false);
  Rider->SetActorRelativeLocation(FVector(175.,-35.,155.));
  UpdateTransitCamera(Rider,Bus,PC);
  UE_LOG(LogTemp,Display,TEXT("PlayerTransit board station=%d bus=%s"),Station,*Bus->GetName());
  return;
 }
}

void UpdateStationPassengers(UWorld* World,AActor* Manager) {
 static const bool Enabled=FParse::Param(FCommandLine::Get(),TEXT("BogotaStationBoardingRecovery"));
 if(!Enabled)return;
 static TWeakObjectPtr<UWorld> LastWorld;
 static double LastUpdate=-1.;
 struct FApproach {
  TWeakObjectPtr<AActor> Bus;
  FVector Position=FVector::ZeroVector;
  double StartedAt=0.,ProgressAt=0.;
  bool Returning=false;
 };
 static TMap<TWeakObjectPtr<AActor>,FApproach> Approaches;
 if(LastWorld.Get()!=World) {
  LastWorld=World;
  LastUpdate=-1.;
  Approaches.Reset();
 }
 const double Now=World->GetTimeSeconds();
 if(Now<LastUpdate+.10)return;
 const double Delta=FMath::Clamp(Now-LastUpdate,0.,.25);
 LastUpdate=Now;
 static TWeakObjectPtr<UClass> PassengerClass;
 if(!PassengerClass.IsValid())
  PassengerClass=LoadClass<AActor>(nullptr,TEXT("/Game/Traffic/Transit/BP_StationPassenger.BP_StationPassenger_C"));
 const auto* Class=PassengerClass.Get();
 if(!Class)return;
 const auto* State=FindFProperty<FIntProperty>(Class,TEXT("State"));
 const auto* Station=FindFProperty<FIntProperty>(Class,TEXT("Station"));
 const auto* Ticket=FindFProperty<FObjectPropertyBase>(Class,TEXT("BusActor"));
 const auto* Age=FindFProperty<FDoubleProperty>(Class,TEXT("Age"));
 const auto* Wait=FindFProperty<FStructProperty>(Class,TEXT("WaitPoint"));
 const auto* Goal=FindFProperty<FStructProperty>(Class,TEXT("Goal"));
 const auto* MeshField=FindFProperty<FObjectPropertyBase>(Class,TEXT("PassengerMesh"));
 if(!State || !Station || !Ticket || !Age || !Wait || !Goal || !MeshField)return;
 TArray<AActor*> People;
 UBogotaLaneLibrary::GetActorsOfClassCached(Manager,PassengerClass.Get(),People);
 for(AActor* Person:People) {
  if(!IsValid(Person))continue;
  const int32 Step=State->GetPropertyValue_InContainer(Person);
  auto* Bus=Cast<AActor>(Ticket->GetObjectPropertyValue_InContainer(Person));
  FVector& Home=*Wait->ContainerPtrToValuePtr<FVector>(Person);
  const FVector Here=Person->GetActorLocation();
  // The Blueprint can change the passenger's station without updating
  // the wait point from the platform where the passenger boarded.
  if(Step==4 && IsValid(Bus) && FVector::DistSquaredXY(Home,Bus->GetActorLocation())>FMath::Square(2200.)) {
   FVector Platform;
   if(FindTransitPlatform(Person,Bus,Platform)) {
    Home=Platform;
    UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
     TEXT("PassengerRecovery updated platform t=%.1f passenger=%s station=%d pos=%s"),
     Now,*Person->GetName(),Station->GetPropertyValue_InContainer(Person),*Platform.ToString());
   }
  }
  auto* Previous=Approaches.Find(Person);
  if(Previous && Previous->Returning) {
   const FVector ToHome=Home-Here;
   Age->SetPropertyValue_InContainer(Person,0.);
   if(ToHome.SizeSquared()>FMath::Square(20.)) {
    Person->SetActorLocationAndRotation(FMath::VInterpConstantTo(Here,Home,Delta,160.),
     ToHome.GetSafeNormal2D().Rotation());
    continue;
   }
   if(auto* Mesh=Cast<USkeletalMeshComponent>(MeshField->GetObjectPropertyValue_InContainer(Person))) {
    static TWeakObjectPtr<UAnimationAsset> Idle;
    if(!Idle.IsValid())Idle=LoadObject<UAnimationAsset>(nullptr,TEXT("/Game/Crowd/AN_CrowdIdle.AN_CrowdIdle"));
    if(Idle.IsValid())Mesh->PlayAnimation(Idle.Get(),true);
   }
   Person->SetActorTickInterval(.25f);
   Approaches.Remove(Person);
   UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
    TEXT("PassengerRecovery returned t=%.1f passenger=%s"),Now,*Person->GetName());
   continue;
  }
  if(Step!=1 && Step!=2) {
   Approaches.Remove(Person);
   continue;
  }
  if(!IsValid(Bus))continue;
  const auto* BusClass=Bus->GetClass();
  const auto* Last=FindFProperty<FIntProperty>(BusClass,TEXT("TransitLastStation"));
  const auto* Dwell=FindFProperty<FDoubleProperty>(BusClass,TEXT("TransitDwell"));
  const auto* Speed=FindFProperty<FDoubleProperty>(BusClass,TEXT("Speed"));
  const auto* Door=FindFProperty<FObjectPropertyBase>(BusClass,TEXT("TransitDoorUser"));
  if(!Last || !Dwell || !Speed || !Door)continue;
  auto& Approach=Approaches.FindOrAdd(Person);
  if(Approach.Bus.Get()!=Bus)Approach={Bus,Here,Now,Now,false};
  else if(FVector::DistSquared(Here,Approach.Position)>FMath::Square(14.)) {
   Approach.Position=Here;
   Approach.ProgressAt=Now;
  }
  const bool BusAvailable=Last->GetPropertyValue_InContainer(Bus)==Station->GetPropertyValue_InContainer(Person) &&
   Dwell->GetPropertyValue_InContainer(Bus)>0. && Speed->GetPropertyValue_InContainer(Bus)<20.;
  FVector& Destination=*Goal->ContainerPtrToValuePtr<FVector>(Person);
  bool ValidDestination=FVector::DistSquaredXY(Destination,Home)<FMath::Square(2200.) &&
   FVector::DistSquaredXY(Destination,Bus->GetActorLocation())<FMath::Square(1350.);
  if(BusAvailable && Step==1 && !ValidDestination) {
   FVector Platform;
   if(FindTransitPlatform(Person,Bus,Platform) && FVector::DistSquaredXY(Home,Platform)<FMath::Square(2200.)) {
    Destination=Platform;
    ValidDestination=true;
    UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
     TEXT("PassengerRecovery corrected goal t=%.1f passenger=%s station=%d platform=%s"),
     Now,*Person->GetName(),Station->GetPropertyValue_InContainer(Person),*Platform.ToString());
   }
  }
  // Existing station approaches may use a target that lies beyond the
  // pavement probe. Keep them only while they progress near their platform.
  const bool LocalApproach=Now-Approach.StartedAt<14. &&
   FVector::DistSquaredXY(Here,Home)<FMath::Square(1800.);
  if(BusAvailable && (ValidDestination || LocalApproach) && Now-Approach.ProgressAt<10.)continue;
  if(Door->GetObjectPropertyValue_InContainer(Bus)==Person)Door->SetObjectPropertyValue_InContainer(Bus,nullptr);
  Ticket->SetObjectPropertyValue_InContainer(Person,nullptr);
  State->SetPropertyValue_InContainer(Person,0);
  Age->SetPropertyValue_InContainer(Person,0.);
  Approach.Returning=true;
  UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
   TEXT("PassengerRecovery cancel t=%.1f passenger=%s station=%d step=%d busAvailable=%d"),
   Now,*Person->GetName(),Station->GetPropertyValue_InContainer(Person),Step,BusAvailable);
 }
 for(auto It=Approaches.CreateIterator();It;++It)if(!It.Key().IsValid())It.RemoveCurrent();
}

struct FStreetLimitAudit { double Free=0., Signal=0.; int32 Gate=INDEX_NONE; bool Green=false; };

double SouthernTransitYield(AActor* Car,AActor* Lane,double Distance) {
 static const bool Enabled=FParse::Param(FCommandLine::Get(),TEXT("BogotaSouthernTransitYield"));
 if(!Enabled || !StreetManager.IsValid())return 1.e8;
 struct FApproach { double Stop,Clear; };
 // These are separate visits of the same transit spline to the southern bend.
 // Once a bus has passed the hold point, let its rear clear before releasing
 // the opposing visit. Other roads keep the ordinary junction rules.
 constexpr FApproach Approaches[]={{464650.,471200.},{848950.,855400.}};
 const int32 Approach=Distance>=Approaches[0].Stop-5000. && Distance<=Approaches[0].Stop+20.?0:
  Distance>=Approaches[1].Stop-5000. && Distance<=Approaches[1].Stop+20.?1:INDEX_NONE;
 if(Approach==INDEX_NONE)return 1.e8;
 const auto* Cars=TrafficArray<TObjectPtr<AActor>>(StreetManager.Get(),TEXT("Vehicles"));
 if(!Cars)return 1.e8;
 const auto& Here=Approaches[Approach];
 const auto& OtherSide=Approaches[1-Approach];
 for(AActor* Other:*Cars) {
  if(!IsValid(Other) || Other==Car)continue;
  const auto* Bus=FindFProperty<FBoolProperty>(Other->GetClass(),TEXT("Bus"));
  const auto* OtherLane=FindFProperty<FObjectPropertyBase>(Other->GetClass(),TEXT("Lane"));
  const auto* Progress=FindFProperty<FDoubleProperty>(Other->GetClass(),TEXT("Distance"));
  if(!Bus || !Bus->GetPropertyValue_InContainer(Other) || !Progress ||
     !OtherLane || OtherLane->GetObjectPropertyValue_InContainer(Other)!=Lane)continue;
  const double Along=Progress->GetPropertyValue_InContainer(Other);
  if(Along>OtherSide.Stop+20. && Along<OtherSide.Clear)
   return FMath::Max(0.,Here.Stop-Distance);
 }
 return 1.e8;
}

bool StreetClearance(AActor* Car,AActor* Lane,double Distance,double Length,double Half,bool Bus,double& Room,FStreetLimitAudit* Audit) {
 AActor* Manager=StreetManager.Get();
 if(!Manager || Manager->GetWorld()!=Car->GetWorld()) return false;
 auto* Lanes=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Lanes"));
 auto* Groups=TrafficArray<int32>(Manager,TEXT("R5GateLanes"));
 auto* Stops=TrafficArray<double>(Manager,TEXT("R5GateDistances"));
 auto* Counts=TrafficArray<int32>(Manager,TEXT("R5GateCounts"));
 if(!Lanes || !Groups || !Stops || !Counts || StreetGreen.Num()!=Groups->Num()) return false;
 UpdateStreetPhases(Car->GetWorld());
 TickPlayerTransit(Car->GetWorld(),Manager);
 if(Bus)UpdateStationPassengers(Car->GetWorld(),Manager);
 const int32 Group=Lanes->IndexOfByKey(Lane);
 if(Group==INDEX_NONE) return false;
 const double Free=UBogotaLaneLibrary::ClampRouteStep(Car,5000.);
 const double Signal=UBogotaLaneLibrary::RouteSignalLimit(*Groups,*Stops,*Counts,StreetGreen,Group,Distance,Length,Half,Free,true);
 Room=FMath::Min(Free,Signal);
 if(Audit) {
  Audit->Free=Free;
  Audit->Signal=Signal;
  double Nearest=5400.;
  for(int32 Gate=0;Gate<Groups->Num();++Gate) {
   if((*Groups)[Gate]!=Group || (*Counts)[Gate]==-2)continue;
   const double Ahead=FMath::Fmod((*Stops)[Gate]-Distance+Length,Length)-450.-Half;
   if(Ahead>=-30. && Ahead<Nearest) {
    Audit->Gate=Gate;
    Audit->Green=StreetGreen[Gate];
    Nearest=Ahead;
   }
  }
 }
 if(Bus) {
  if(Group==6)Room=FMath::Min(Room,SouthernTransitYield(Car,Lane,Distance));
  const auto* C=Car->GetClass();
  const auto* Dwell=FindFProperty<FDoubleProperty>(C,TEXT("TransitDwell"));
  const auto* Closing=FindFProperty<FBoolProperty>(C,TEXT("TransitClosing"));
  const auto* Next=FindFProperty<FIntProperty>(C,TEXT("TransitCandidate"));
  const auto* Last=FindFProperty<FIntProperty>(C,TEXT("TransitLastStation"));
  const auto* Gap=FindFProperty<FDoubleProperty>(C,TEXT("TransitGap"));
  if(!Dwell || !Closing || !Next || !Last || !Gap) return false;
  struct FVisit {
   int32 Station=INDEX_NONE; double Deadline=0.,Start=0.,NextCheck=0.,NextExit=0.;
   TMap<TWeakObjectPtr<AActor>,double> WaitingAges;
  };
  static TMap<TWeakObjectPtr<AActor>,FVisit> Visits;
  const double Remaining=Dwell->GetPropertyValue_InContainer(Car);
  if(Remaining>0.) {
   const int32 Station=Last->GetPropertyValue_InContainer(Car);
   const double Now=Car->GetWorld()->GetTimeSeconds();
   auto* Visit=Visits.Find(Car);
   if(!Visit || Visit->Station!=Station) {
    for(auto It=Visits.CreateIterator();It;++It)if(!It.Key().IsValid()) It.RemoveCurrent();
    Visit=&Visits.Add(Car);
    Visit->Station=Station;Visit->Start=Now;Visit->Deadline=Now+FMath::Max(24.,Remaining+4.);
   }
   const auto* User=FindFProperty<FObjectPropertyBase>(C,TEXT("TransitDoorUser"));
   const auto* Person=User?Cast<AActor>(User->GetObjectPropertyValue_InContainer(Car)):nullptr;
   const auto* State=IsValid(Person)?FindFProperty<FIntProperty>(Person->GetClass(),TEXT("State")):nullptr;
   const int32 Step=State?State->GetPropertyValue_InContainer(Person):0;
   if(Now>=Visit->NextCheck) {
    Visit->NextCheck=Now+.25;
    static TWeakObjectPtr<UClass> Passengers;
    if(!Passengers.IsValid())Passengers=LoadClass<AActor>(nullptr,TEXT("/Game/Traffic/Transit/BP_StationPassenger.BP_StationPassenger_C"));
    if(Passengers.IsValid()) {
     const auto* Stage=FindFProperty<FIntProperty>(Passengers.Get(),TEXT("State"));
     const auto* Origin=FindFProperty<FIntProperty>(Passengers.Get(),TEXT("Station"));
     const auto* Ticket=FindFProperty<FObjectPropertyBase>(Passengers.Get(),TEXT("BusActor"));
     const auto* Age=FindFProperty<FDoubleProperty>(Passengers.Get(),TEXT("Age"));
     if(Stage && Origin && Ticket && Age) {
      TArray<AActor*> People; UBogotaLaneLibrary::GetActorsOfClassCached(Car,Passengers.Get(),People);
      bool Alighting=false;
      AActor* FirstRider=nullptr;
      for(AActor* Rider:People) if(IsValid(Rider) && Ticket->GetObjectPropertyValue_InContainer(Rider)==Car &&
          Stage->GetPropertyValue_InContainer(Rider)==3 && Origin->GetPropertyValue_InContainer(Rider)!=Station) {
       Alighting=true;
       if(!FirstRider)FirstRider=Rider;
       if(!Rider->IsActorTickEnabled())Rider->SetActorTickEnabled(true);
      }
      if(Alighting && Now<Visit->Start+26.) {
       const auto* Open=FindFProperty<FDoubleProperty>(C,TEXT("DoorAlphaLeft"));
       if(Now>=Visit->NextExit && Now>Visit->Start+3. && Open && Open->GetPropertyValue_InContainer(Car)>.8 &&
          D(Fields(Car).Speed,Car)<5. && BeginPassengerExit(Car,FirstRider,Station,People)) Visit->NextExit=Now+5.5;
       // Give people already on the bus first use of the doorway. The
       // passenger Blueprint owns the walk, seat and exit transitions.
       for(AActor* Rider:People) if(IsValid(Rider) && Stage->GetPropertyValue_InContainer(Rider)==0 && Origin->GetPropertyValue_InContainer(Rider)==Station) {
        if(!Visit->WaitingAges.Contains(Rider))Visit->WaitingAges.Add(Rider,Age->GetPropertyValue_InContainer(Rider));
        Age->SetPropertyValue_InContainer(Rider,0.);
       }
       Visit->Deadline=FMath::Max(Visit->Deadline,Now+16.);
       Dwell->SetPropertyValue_InContainer(Car,FMath::Max(Remaining,14.));
      } else if(!Visit->WaitingAges.IsEmpty()) {
       for(const auto& Pair:Visit->WaitingAges) if(auto* Rider=Pair.Key.Get())
        if(Stage->GetPropertyValue_InContainer(Rider)==0) Age->SetPropertyValue_InContainer(Rider,FMath::Max(Pair.Value,Age->GetPropertyValue_InContainer(Rider)));
       Visit->WaitingAges.Reset();
      }
     }
    }
   }
   // Leave the Blueprint in charge of the actual door animation, interlock
   // and passenger queue. Its fixed decrement used to vary with tick budget.
   if((Step==1 || Step==2 || Step==4) && Now<Visit->Start+60.) {
    Dwell->SetPropertyValue_InContainer(Car,FMath::Max(Dwell->GetPropertyValue_InContainer(Car),10.));
    Visit->Deadline=FMath::Max(Visit->Deadline,Now+3.);
   } else {
    const double Left=FMath::Max(0.01,Visit->Deadline-Now);
    Dwell->SetPropertyValue_InContainer(Car,FMath::Min(Dwell->GetPropertyValue_InContainer(Car),Left));
   }
  } else Visits.Remove(Car);
  if(Dwell->GetPropertyValue_InContainer(Car)>0. || Closing->GetPropertyValue_InContainer(Car)) Room=0.;
  else if(Next->GetPropertyValue_InContainer(Car)>=0 && Next->GetPropertyValue_InContainer(Car)!=Last->GetPropertyValue_InContainer(Car))
   Room=FMath::Min(Room,FMath::Max(0.,Gap->GetPropertyValue_InContainer(Car)));
 }
 return true;
}

// Clip the crosswalk to the vehicle's width. A parallel sidewalk cannot
// reserve the lane. The approach distance is measured from the front bumper.
TSet<TWeakObjectPtr<AActor>> ObservedYieldWalkers;

double PedestrianStopDistance(AActor* Car, FVector Position, FVector Forward,
                              double HalfLength, double HalfWidth, double Room) {
 const FVector Right(-Forward.Y, Forward.X, 0.);
 for (auto It = WalkRequests.CreateIterator(); It; ++It) {
  AActor* Person = It.Key().Get();
  if (!IsValid(Person)) { It.RemoveCurrent(); continue; }
  if (Person->GetWorld() != Car->GetWorld()) continue;
  if (Car->GetWorld()->GetTimeSeconds()-It.Value().UpdatedAt > 2.) { It.RemoveCurrent(); continue; }
  const FVector A = It.Value().Start - Position, B = It.Value().End - Position;
  if (FMath::Abs(A.Z) > 400. || FMath::Abs(B.Z) > 400.) continue;
  const double Width = HalfWidth + 55.;
  const double Y0 = A.Dot(Right), Y1 = B.Dot(Right);
  if (FMath::Min(Y0,Y1) > Width || FMath::Max(Y0,Y1) < -Width) continue;
  double First = 0., Last = 1.;
  if (!FMath::IsNearlyZero(Y1-Y0)) {
   const double U = (-Width-Y0)/(Y1-Y0), V = (Width-Y0)/(Y1-Y0);
   First = FMath::Clamp(FMath::Min(U,V),0.,1.);
   Last = FMath::Clamp(FMath::Max(U,V),0.,1.);
  }
  const double X0 = A.Dot(Forward), X1 = B.Dot(Forward);
  const double Entry = FMath::Min(FMath::Lerp(X0,X1,First), FMath::Lerp(X0,X1,Last));
  if (Entry < HalfLength - 10. || Entry > HalfLength + 3500.) continue;
  const double YieldRoom=FMath::Max(0.,Entry-HalfLength-170.);
  if(YieldRoom>=Room)continue;
  static const bool Audit=FParse::Param(FCommandLine::Get(),TEXT("BogotaPedestrianUsability"));
  if(Audit && !ObservedYieldWalkers.Contains(Person)) {
   ObservedYieldWalkers.Add(Person);
   UE_LOG(LogTemp,Display,TEXT("PedestrianUsability yield t=%.1f person=%s car=%s before=%.0f after=%.0f speed=%.0f"),
    Car->GetWorld()->GetTimeSeconds(),*Person->GetName(),*Car->GetName(),Room,YieldRoom,D(Fields(Car).Speed,Car));
  }
  Room=YieldRoom;
 }
 return Room;
}

double CrossingApproachDistance(AActor* Car,USplineComponent* Route,double Arc,double Room) {
 static const bool Enabled=FParse::Param(FCommandLine::Get(),TEXT("BogotaCrosswalkApproach"));
 if(!Enabled || Room<=0.)return Room;
 constexpr auto Space=ESplineCoordinateSpace::World;
 const double Length=Route->GetSplineLength();
 const auto& Body=Fields(Car);
 const double HalfLength=D(Body.HalfLength,Car), HalfWidth=D(Body.HalfWidth,Car);
 const FVector Current=Route->GetLocationAtDistanceAlongSpline(Arc,Space);
 const FVector RecoveryCrosswalk(19278.,17789.,0.);
 if(FVector::DistSquaredXY(RecoveryCrosswalk,Current)>FMath::Square(5200.))return Room;
 const auto NearCrossing=[](const FWalkRequest& Request,const FVector& Point) {
  const FVector Direction=Request.CrossingEnd-Request.CrossingStart;
  const double Size=Direction.SizeSquared2D();
  if(Size<FMath::Square(150.))return false;
  const double T=FMath::Clamp((Point-Request.CrossingStart).Dot(Direction)/Size,0.,1.);
  const FVector P=Request.CrossingStart+Direction*T;
  return FMath::Abs(Point.Z-P.Z)<230. && FVector::DistSquaredXY(Point,P)<FMath::Square(380.);
 };
 const double Now=Car->GetWorld()->GetTimeSeconds();
 for(const auto& Pair:WalkRequests) {
  const auto& Request=Pair.Value;
  if(!Pair.Key.IsValid() || Pair.Key->GetWorld()!=Car->GetWorld() ||
     Now-Request.UpdatedAt>1.5 ||
     !NearCrossing(Request,RecoveryCrosswalk) ||
     NearCrossing(Request,Current))continue;
  for(double Step=100.;Step<=FMath::Min(4300.,Room+HalfLength+320.);Step+=100.) {
   const FVector P=Route->GetLocationAtDistanceAlongSpline(FMath::Fmod(Arc+Step,Length),Space);
   if(!NearCrossing(Request,P))continue;
   const FVector Along=Route->GetDirectionAtDistanceAlongSpline(FMath::Fmod(Arc+Step,Length),Space);
   if(FMath::Abs(Along.Dot((Request.CrossingEnd-Request.CrossingStart).GetSafeNormal2D()))<.85)
    Room=FMath::Min(Room,FMath::Max(0.,Step-HalfLength-FMath::Max(130.,HalfWidth)));
   break;
  }
 }
 return Room;
}

bool IsControlledCrosswalk(AActor* Manager, FVector Middle) {
 if (!IsValid(Manager)) return true;
 auto* Centers = FindFProperty<FArrayProperty>(Manager->GetClass(),TEXT("UrbanCrossingCenters"));
 auto* Counts = FindFProperty<FArrayProperty>(Manager->GetClass(),TEXT("R5GateCounts"));
 auto* Crossings = FindFProperty<FArrayProperty>(Manager->GetClass(),TEXT("R5GateCrossings"));
 if (!Centers || !Counts || !Crossings) return true;
 const auto& Locations = *Centers->ContainerPtrToValuePtr<TArray<FVector>>(Manager);
 const auto& Legs = *Counts->ContainerPtrToValuePtr<TArray<int32>>(Manager);
 const auto& Sites = *Crossings->ContainerPtrToValuePtr<TArray<int32>>(Manager);
 if (Legs.Num() != Sites.Num() || Sites.IsEmpty()) return true;
 for (int32 I=0; I<Sites.Num(); ++I) {
  if (Legs[I] == -2 || !Locations.IsValidIndex(Sites[I])) continue;
  if (FVector::DistSquaredXY(Locations[Sites[I]], Middle) <= FMath::Square(1200.)) return true;
 }
 return false;
}
}

namespace {
bool TaxiExitReleaseEnabled() {
 static const bool Enabled=FParse::Param(FCommandLine::Get(),TEXT("BogotaTaxiExitRelease"));
 return Enabled;
}

ACharacter* TaxiPassenger(AActor* Car) {
 const auto* Reservation=FindFProperty<FObjectPropertyBase>(Car->GetClass(),TEXT("TaxiPassenger"));
 return Reservation?Cast<ACharacter>(Reservation->GetObjectPropertyValue_InContainer(Car)):nullptr;
}

void ReleaseTaxiAfterExit(AActor* Car) {
 ACharacter* Passenger=TaxiPassenger(Car);
 if(!IsValid(Passenger) || Passenger->GetAttachParentActor())return;
 auto* State=FindFProperty<FIntProperty>(Passenger->GetClass(),TEXT("State"));
 const auto* Age=FindFProperty<FDoubleProperty>(Passenger->GetClass(),TEXT("Age"));
 const auto* Taxi=FindFProperty<FObjectPropertyBase>(Passenger->GetClass(),TEXT("TaxiActor"));
 const auto* RearDoor=FindFProperty<FDoubleProperty>(Car->GetClass(),TEXT("DoorAlphaRearRight"));
 UFunction* Release=Passenger->FindFunction(TEXT("ReleaseTaxi"));
 if(!State || State->GetPropertyValue_InContainer(Passenger)!=8 ||
    !Age || Age->GetPropertyValue_InContainer(Passenger)<3. ||
    !Taxi || Taxi->GetObjectPropertyValue_InContainer(Passenger)!=Car ||
    !RearDoor || RearDoor->GetPropertyValue_InContainer(Car)>.05 || !Release)return;

 const auto& Body=Fields(Car);
 const FVector Forward=Axis(D(Body.NextYaw,Car)),Right(-Forward.Y,Forward.X,0.);
 const FVector Delta=Passenger->GetActorLocation()-V(Body.Next,Car);
 const double RequiredSide=D(Body.HalfWidth,Car)+Passenger->GetCapsuleComponent()->GetScaledCapsuleRadius()+25.;
 if(Delta.Dot(Right)<RequiredSide || FMath::Abs(Delta.Z)>250.)return;

 // The passenger has closed the door and cleared the taxi. Continue toward
 // the existing sidewalk goal in the walk-only state, independent of the car.
 State->SetPropertyValue_InContainer(Passenger,9);
 Passenger->ProcessEvent(Release,nullptr);
 UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
  TEXT("TaxiExit released t=%.1f car=%s passenger=%s side=%.0f"),
  Car->GetWorld()->GetTimeSeconds(),*Car->GetName(),*Passenger->GetName(),Delta.Dot(Right));
}

// Reuse distant ambient cars after a prolonged standstill. Both ends of a
// transfer must be outside the player's view and outside the simulation bubble.
bool RecycleDistantQueue(AActor* Car,AActor*& Lane,USplineComponent*& Route,double Along,double Move,double& Destination) {
 struct FWatch {double Since=0.,Travel=0.,Retry=0.;};
 static TWeakObjectPtr<UWorld> World;
 static TMap<TWeakObjectPtr<AActor>,FWatch> Watches;
 static double NextTransfer=0.;
 UWorld* W=Car->GetWorld();const double Now=W->GetTimeSeconds();
 if(World.Get()!=W){World=W;Watches.Reset();NextTransfer=0.;}
 auto* Watch=Watches.Find(Car);
 if(!Watch){Watches.Add(Car,{Now,0.,0.});return false;}
 Watch->Travel+=Move;
 if(Watch->Travel>300.){Watch->Since=Now;Watch->Travel=0.;}
 const bool ManageFleet=!FleetTargets.IsEmpty();
 if(Move>1. || Now-Watch->Since<(ManageFleet?50.:85.) || Now<Watch->Retry || Now<NextTransfer)return false;
 Watch->Retry=Now+5.+(Car->GetUniqueID()%7);
 bool CarryingPassenger=false;
 if(TaxiExitReleaseEnabled()) {
  ACharacter* Rider=TaxiPassenger(Car);
  if(IsValid(Rider)) {
   // During pickup and dropoff the passenger is a separate pedestrian.
   // Only move the occupied taxi when the NPC is riding with it.
   const auto* State=FindFProperty<FIntProperty>(Rider->GetClass(),TEXT("State"));
   if(!ManageFleet || !State || State->GetPropertyValue_InContainer(Rider)!=5 ||
      Rider->GetAttachParentActor()!=Car || Rider->IsPlayerControlled())return false;
   CarryingPassenger=true;
  }
 }
 auto* Manager=StreetManager.Get();
 auto* PC=UGameplayStatics::GetPlayerController(W,0);
 if(!Manager || !PC || !PC->GetPawn() || Car->GetOwner()==PC || Car->WasRecentlyRendered(3.f))return false;
 FVector Eye;FRotator Facing;PC->GetPlayerViewPoint(Eye,Facing);
 const FVector Pawn=PC->GetPawn()->GetActorLocation(),Forward=Facing.Vector();
 const bool Redistribute=ManageFleet || FParse::Param(FCommandLine::Get(),TEXT("BogotaRedistributeQueues"));
 auto Hidden=[&](FVector Point,bool Existing=false) {
  const FVector Delta=Point-Eye;
  // A queue behind a building can extend right into the district around
  // the player. Relax only the source radius after a prolonged standstill.
  // Retain all visibility checks and keep the destination outside 110 m.
  const bool Stalled=Existing && ManageFleet && Now-Watch->Since>=80.;
  const double MinDistance=Stalled?4800.:(ManageFleet?11000.:(Redistribute?14000.:19000.));
  if(FVector::DistSquaredXY(Pawn,Point)<FMath::Square(MinDistance) ||
     Delta.SizeSquared2D()<FMath::Square(MinDistance))return false;
  if(Delta.GetSafeNormal().Dot(Forward)<(Stalled?0.:(Redistribute?-.25:-.1)))return true;
  if(!Redistribute)return false;
  FCollisionQueryParams Query(SCENE_QUERY_STAT(BogotaQueueRedistribution),true,Car);
  Query.AddIgnoredActor(PC->GetPawn());
  const FVector Side=FVector::CrossProduct(Delta.GetSafeNormal2D(),FVector::UpVector)*330.;
  for(FVector Offset:{FVector(0,0,270.),Side+FVector(0,0,140.),-Side+FVector(0,0,140.)}) {
   const FVector End=Point+Offset;
   FHitResult Hit;
   if(!W->LineTraceSingleByObjectType(Hit,Eye,End,FCollisionObjectQueryParams(ECC_WorldStatic),Query) ||
      FVector::DistSquared(Hit.ImpactPoint,End)<FMath::Square(800.))return false;
  }
  return true;
 };
 auto& Body=Fields(Car);
 const FVector From=V(Body.Next,Car);
 if(!Hidden(From,true))return false;
 auto* Cars=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Vehicles"));
 if(!Cars)return false;
 static TWeakObjectPtr<UClass> RiderType;
 if(!RiderType.IsValid())RiderType=LoadClass<AActor>(nullptr,TEXT("/Game/Traffic/Services/BP_TwoWheelerCitizen.BP_TwoWheelerCitizen_C"));
 TArray<AActor*> Riders;
 if(RiderType.IsValid()) UBogotaLaneLibrary::GetActorsOfClassCached(Car,RiderType.Get(),Riders);
 constexpr auto Space=ESplineCoordinateSpace::World;
 auto* Lanes=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Lanes"));
 auto* Assignments=TrafficArray<int32>(Manager,TEXT("LaneIndices"));
 const int32 OriginalLane=Lanes?Lanes->IndexOfByKey(Lane):INDEX_NONE;
 const int32 Index=Cars->IndexOfByKey(Car);
 TArray<int32,TInlineAllocator<32>> Population;
 if(Redistribute && Lanes && Assignments && Assignments->IsValidIndex(Index)) {
  Population.Init(0,Lanes->Num());
  for(int32 Assignment:*Assignments)if(Population.IsValidIndex(Assignment))++Population[Assignment];
 }
 const bool Overloaded=Population.IsValidIndex(OriginalLane) && OriginalLane<6 && Population[OriginalLane]>13;
 TArray<int32,TInlineAllocator<32>> Destinations;
 if(CarryingPassenger)Destinations.Add(OriginalLane);
 else if(ManageFleet && Population.Num()==FleetTargets.Num() && Population.IsValidIndex(OriginalLane)) {
  // Refill the most depleted routes first. Never divert ambient cars onto the busway.
  for(int32 Group=0;Group<Lanes->Num();++Group) {
   if(Group==6 || Group==OriginalLane || !IsValid((*Lanes)[Group]) ||
      Population[Group]>=FleetTargets[Group])continue;
   const auto* BusOnly=FindFProperty<FBoolProperty>((*Lanes)[Group]->GetClass(),TEXT("BusOnly"));
   if(BusOnly && !BusOnly->GetPropertyValue_InContainer((*Lanes)[Group]))Destinations.Add(Group);
  }
  Destinations.Sort([&](int32 A,int32 B) {
   return Population[A]*FleetTargets[B]<Population[B]*FleetTargets[A];
  });
  if(Population[OriginalLane]<=FleetTargets[OriginalLane])Destinations.Insert(OriginalLane,0);
  else Destinations.Add(OriginalLane);
 } else if(Overloaded) {
  const int32 Start=int32(Car->GetUniqueID()%Lanes->Num());
  for(int32 I=0;I<Lanes->Num();++I) {
   const int32 Group=(Start+I)%Lanes->Num();
   if(Group>6 && Population[Group]<5 && IsValid((*Lanes)[Group]))Destinations.Add(Group);
  }
 }
 if(Destinations.IsEmpty())Destinations.Add(OriginalLane);
 for(const int32 Group:Destinations) {
  AActor* TargetLane=Group==OriginalLane?Lane:(*Lanes)[Group].Get();
  auto* TargetRoute=Group==OriginalLane?Route:TargetLane->FindComponentByClass<USplineComponent>();
  if(!TargetRoute || TargetRoute->GetSplineLength()<1.)continue;
  const double Length=TargetRoute->GetSplineLength();
  for(int32 I=0;I<(Group==OriginalLane?17:8);++I) {
  const double Fraction=FMath::Fmod(.31+.61803398875*(I+Car->GetUniqueID()%23+int32(Now/7.)),1.);
  const double At=CarryingPassenger?FMath::Fmod(Along+10500.+I*1100.,Length):Length*Fraction;
  bool Reserved=false;PlatformGap(TargetLane,At,Length,Reserved);
  if(Reserved || !MergeStretch(TargetLane,TargetRoute,At))continue;
  const FVector P=TargetRoute->GetLocationAtDistanceAlongSpline(At,Space);
  if(!Hidden(P) || FVector::DistSquaredXY(From,P)<FMath::Square(10000.))continue;
  bool Clear=true;
  for(AActor* Other:*Cars) if(IsValid(Other) && Other!=Car) {
   auto& B=Fields(Other);
   if(!B.Valid() || FVector::DistSquaredXY(V(B.Next,Other),P)<FMath::Square(2200.+D(B.HalfLength,Other))) {Clear=false;break;}
  }
  if(!Clear)continue;
  if(Riders.ContainsByPredicate([&](AActor* R){return IsValid(R)&&FVector::DistSquaredXY(P,R->GetActorLocation())<FMath::Square(1800.);}))continue;
  FCollisionQueryParams Query(SCENE_QUERY_STAT(BogotaAmbientSpawn),false,Car);
  if(W->OverlapAnyTestByObjectType(P+FVector(0,0,95.),FQuat::Identity,FCollisionObjectQueryParams(ECC_Pawn),
      FCollisionShape::MakeSphere(380.),Query))continue;
  if(Group!=OriginalLane) {
   auto* LaneField=FindFProperty<FObjectPropertyBase>(Car->GetClass(),TEXT("Lane"));
   if(!LaneField)continue;
   LaneField->SetObjectPropertyValue_InContainer(Car,TargetLane);
   (*Assignments)[Index]=Group;
   Lane=TargetLane;Route=TargetRoute;
  }
  // A transfer can also land on a different stretch of the same route.
  // Neither the old lane-change offset nor a platform return applies there.
  const bool InterruptedMerge=Merges.Remove(Car)>0;
  ResumeAfterPlatform.Remove(Car);
  Destination=At;Watch->Since=Now;Watch->Travel=0.;NextTransfer=Now+(ManageFleet?1.:1.8);
  UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,
   TEXT("AmbientQueueReuse car=%s old=%.0f new=%.0f from=%d to=%d interruptedMerge=%d occupied=%d"),*Car->GetName(),Along,At,OriginalLane,Group,InterruptedMerge,CarryingPassenger);
  return true;
  }
 }
 return false;
}
}
void UBogotaLaneLibrary::SimulateVehicleStep(AActor* Visitor,double DeltaTime,double Clearance,double DesiredSpeed){
 CSV_SCOPED_TIMING_STAT_EXCLUSIVE(BogotaVehicleStep);
 if(!IsValid(Visitor)||DeltaTime<=0.)return;auto& F=Fields(Visitor);if(!F.Valid()||F.Player->GetPropertyValue_InContainer(Visitor)||F.Parked->GetPropertyValue_InContainer(Visitor))return;
 struct FStepFields{FDoubleProperty *Distance,*PreviousDistance,*Cruise,*Left,*Right,*Wheel,*PreviousWheel,*Radius,*Steer,*Step;FObjectPropertyBase* Lane;FStepFields(UClass* C){
 Distance=FindFProperty<FDoubleProperty>(C,TEXT("Distance"));PreviousDistance=FindFProperty<FDoubleProperty>(C,TEXT("PreviousDistance"));Cruise=FindFProperty<FDoubleProperty>(C,TEXT("CruiseSpeed"));Left=FindFProperty<FDoubleProperty>(C,TEXT("DoorAlphaLeft"));Right=FindFProperty<FDoubleProperty>(C,TEXT("DoorAlphaRight"));Wheel=FindFProperty<FDoubleProperty>(C,TEXT("WheelAngle"));PreviousWheel=FindFProperty<FDoubleProperty>(C,TEXT("PreviousWheelAngle"));Radius=FindFProperty<FDoubleProperty>(C,TEXT("WheelRadius"));Steer=FindFProperty<FDoubleProperty>(C,TEXT("SteerAngle"));Step=FindFProperty<FDoubleProperty>(C,TEXT("SimulationStepDistance"));Lane=FindFProperty<FObjectPropertyBase>(C,TEXT("Lane"));}
 bool Valid()const{return Distance&&PreviousDistance&&Cruise&&Left&&Right&&Wheel&&PreviousWheel&&Radius&&Steer&&Step&&Lane;}};
 ConfigureStreetSignals(Visitor);
 auto& S = CachedFields<FStepFields>(Visitor->GetClass());
 if (!S.Valid()) return;
 UObject* Lane=S.Lane->GetObjectPropertyValue_InContainer(Visitor);if(!IsValid(Lane))return;auto* RouteProperty=FindFProperty<FObjectPropertyBase>(Lane->GetClass(),TEXT("Route"));USplineComponent* Route=RouteProperty?Cast<USplineComponent>(RouteProperty->GetObjectPropertyValue_InContainer(Lane)):nullptr;if(!Route||Route->GetSplineLength()<=0.)return;
 double Distance=D(S.Distance,Visitor),OldYaw=D(F.NextYaw,Visitor),Dt=FMath::Clamp(DeltaTime,0.,.25);S.PreviousDistance->SetPropertyValue_InContainer(Visitor,Distance);*F.Previous->ContainerPtrToValuePtr<FVector>(Visitor)=V(F.Next,Visitor);F.Yaw->SetPropertyValue_InContainer(Visitor,OldYaw);S.PreviousWheel->SetPropertyValue_InContainer(Visitor,D(S.Wheel,Visitor));
 const auto* BusProperty = FindFProperty<FBoolProperty>(Visitor->GetClass(), TEXT("Bus"));
 const bool Bus = BusProperty && BusProperty->GetPropertyValue_InContainer(Visitor);
 if(Bus && Visitor->GetClass()->GetFName()==TEXT("BP_Traffic_TransMilenio_C"))UpdateNightService(Visitor);
 if(TaxiExitReleaseEnabled() && !Bus && D(S.Cruise,Visitor)<=1.)ReleaseTaxiAfterExit(Visitor);
 const double DriverPace = .94 + (Visitor->GetUniqueID() % 13) * .01;
 const double SpeedScale = Bus ? 1. : 1.24 * DriverPace;
 double PhysicalRoom=Clearance;
 static const bool LimitAudit=FParse::Param(FCommandLine::Get(),TEXT("BogotaAvenueLimits"));
 const FVector VehiclePosition=V(F.Next,Visitor);
 const bool AtEasternReturn=LimitAudit && FVector::DistSquaredXY(VehiclePosition,FVector(19278.,17789.,0.))<FMath::Square(1300.);
 const bool AuditThisVehicle=AtEasternReturn ||
  (LimitAudit && Visitor->GetWorld()->GetTimeSeconds()>500. && (Visitor->GetUniqueID()%2==0));
 FStreetLimitAudit Limits;
 const bool Physical=StreetClearance(Visitor,Cast<AActor>(Lane),Distance,Route->GetSplineLength(),D(F.HalfLength,Visitor),Bus,PhysicalRoom,AuditThisVehicle?&Limits:nullptr);
 double Room = PedestrianStopDistance(Visitor, V(F.Next,Visitor), Axis(OldYaw), D(F.HalfLength,Visitor), D(F.HalfWidth,Visitor), FMath::Max(Physical ? PhysicalRoom : Clearance,0.));
 Room=CrossingApproachDistance(Visitor,Route,Distance,Room);
 const double RoomAfterPedestrians=Room;
 bool StationApproach=false;
 static const bool ReserveOnBusApproach=FParse::Param(FCommandLine::Get(),TEXT("BogotaReserveOnBusApproach"));
 if(!Bus)Room=FMath::Min(Room,PlatformGap(Cast<AActor>(Lane),Distance,Route->GetSplineLength(),StationApproach,ReserveOnBusApproach));
 const double RoomAfterPlatform=Room;
 // The playable courier can be on foot or riding. Use the live pawn even when
 // the traffic manager has cached a distant obstacle list for this frame.
 if (const APawn* Pawn=UGameplayStatics::GetPlayerPawn(Visitor,0); Pawn && Pawn!=PlayerTransitTrip.Rider.Get()) {
  const FVector PlayerPosition=Pawn->GetActorLocation();
  const FVector Delta=PlayerPosition-V(F.Next,Visitor);
  if (Delta.SizeSquared2D()<FMath::Square(4000.) && FMath::Abs(Delta.Z)<350.) {
   const double Length=Route->GetSplineLength();
   const double Half=D(F.HalfLength,Visitor),HalfWidth=D(F.HalfWidth,Visitor);
   constexpr auto Space=ESplineCoordinateSpace::World;
   double PawnRoom=5000.;
   static const bool LocalSweep=FParse::Param(FCommandLine::Get(),TEXT("BogotaLocalPlayerSweep"));
   if(LocalSweep) {
    // The globally nearest spline point can belong to a different visit
    // to the same street. Only test the actual path this vehicle can reach.
    const auto* Merge=Merges.Find(Visitor);
    auto HitsPawn=[&](double Step) {
     const double At=FMath::Fmod(Distance+Step,Length);
     FVector Point=Route->GetLocationAtDistanceAlongSpline(At,Space);
     FVector Forward=Route->GetDirectionAtDistanceAlongSpline(At,Space).GetSafeNormal2D();
     if(Merge) {
      const double U=FMath::Clamp((Merge->Travel+Step)/1600.,0.,1.);
      Point+=Merge->Offset*(1.-U*U*(3.-2.*U));
      Forward=(Forward-Merge->Offset*(6.*U*(1.-U)/1600.)).GetSafeNormal2D();
     }
     const FVector Offset=PlayerPosition-Point;
     const FVector Right(-Forward.Y,Forward.X,0.);
     return FMath::Abs(Offset.Z)<350. && FMath::Abs(Offset.Dot(Forward))<Half+135. &&
      FMath::Abs(Offset.Dot(Right))<HalfWidth+65.;
    };
    for(double Step=0.;Step<=4000.;Step+=100.) {
     if(!HitsPawn(Step))continue;
     double Low=FMath::Max(0.,Step-100.),High=Step;
     while(High-Low>5.) {
      const double Mid=(High+Low)*.5;
      if(HitsPawn(Mid))High=Mid;
      else Low=Mid;
     }
     PawnRoom=Low;
     break;
    }
   } else {
    const double At=ClosestDistance(Route,PlayerPosition);
    const FVector Point=Route->GetLocationAtDistanceAlongSpline(At,Space);
    const double Ahead=FMath::Fmod(At-Distance+Length,Length);
    if(FVector::DistSquaredXY(PlayerPosition,Point)<FMath::Square(HalfWidth+65.) && Ahead<4000.)
     PawnRoom=FMath::Max(0.,Ahead-Half-135.);
   }
   if(PawnRoom<5000.) {
    Room=FMath::Min(Room,PawnRoom);
    if (const auto* Lines=StopLines.Find(Cast<AActor>(Lane))) {
     for (double Gate:*Lines) {
      const double Gap=FMath::Fmod(Gate-Distance+Route->GetSplineLength(),Route->GetSplineLength())-450.-Half;
      if (Gap>=-30. && Gap<PawnRoom && PawnRoom<Gap+2.*Half+700.)
       Room=FMath::Min(Room,FMath::Max(0.,Gap));
     }
    }
   }
  }
 }
 const double Cruise = Physical ? D(S.Cruise,Visitor) : FMath::Min(FMath::Max(DesiredSpeed, 0.), D(S.Cruise, Visitor));
 double Desired = FMath::Min(Cruise * SpeedScale, FMath::Sqrt(Room * 1300.));
 if (D(S.Left, Visitor) > .001 || D(S.Right, Visitor) > .001) Desired = 0.;
 const double Current = D(F.Speed, Visitor);
 static const bool Personalities=FParse::Param(FCommandLine::Get(),TEXT("BogotaDistrictTraffic"));
 double Acceleration=Bus ? 240. : (MotoTracking::Riders.Contains(Visitor)?410.:355.);
 if(Personalities && !Bus) {
  // Vary throttle in open space, retaining the standard queue and emergency response.
  const double OpenRoad=FMath::SmoothStep(1500.,3500.,Room);
  Acceleration+=OpenRoad*(DriverPace-1.)*900.;
 }
 const double Approach = FMath::FInterpConstantTo(Current, Desired, Dt, Desired > Current ? Acceleration : 650.);
 double RequestedMove = FMath::Min(Approach * Dt, Room);
 static const bool ProtectPawnStep=FParse::Param(FCommandLine::Get(),TEXT("BogotaProtectPawnStep"));
 if(ProtectPawnStep && RequestedMove>0.) {
  const auto* Character=Cast<ACharacter>(UGameplayStatics::GetPlayerPawn(Visitor,0));
  if(Character && Character!=PlayerTransitTrip.Rider.Get() &&
     FVector::DistSquaredXY(Character->GetActorLocation(),V(F.Next,Visitor))<FMath::Square(2800.)) {
   const FVector Player=Character->GetActorLocation();
   const double Radius=Character->GetCapsuleComponent()->GetScaledCapsuleRadius();
   const auto* ActiveMerge=Merges.Find(Visitor);
   const double Length=Route->GetSplineLength();
   const auto Hits=[&](double Step) {
    const double Arc=FMath::Fmod(Distance+Step,Length);
    constexpr auto Space=ESplineCoordinateSpace::World;
    FVector Center=Route->GetLocationAtDistanceAlongSpline(Arc,Space);
    FVector Forward=Route->GetDirectionAtDistanceAlongSpline(Arc,Space).GetSafeNormal2D();
    if(ActiveMerge) {
     const double U=FMath::Clamp((ActiveMerge->Travel+Step)/1600.,0.,1.);
     Center+=ActiveMerge->Offset*(1.-U*U*(3.-2.*U));
     Forward=(Forward-ActiveMerge->Offset*(6.*U*(1.-U)/1600.)).GetSafeNormal2D();
    }
    const FVector Delta=Player-Center;
    const FVector Right(-Forward.Y,Forward.X,0.);
    return FMath::Abs(Delta.Z)<250. &&
     FMath::Abs(Delta.Dot(Forward))<D(F.HalfLength,Visitor)+Radius+75. &&
     FMath::Abs(Delta.Dot(Right))<D(F.HalfWidth,Visitor)+Radius+45.;
   };
   if(Hits(RequestedMove*.5) || Hits(RequestedMove))RequestedMove=0.;
  }
 }
 double Move = ClampRouteStep(Visitor, RequestedMove);
 const double ReservedMove = Move;
 if (auto* Merge=Merges.Find(Visitor)) {
  const double U=FMath::Clamp((Merge->Travel+Move)/1600.,0.,1.);
  const FVector Future=Route->GetLocationAtDistanceAlongSpline(FMath::Fmod(Distance+Move,Route->GetSplineLength()),ESplineCoordinateSpace::World)+Merge->Offset*(1.-U*U*(3.-2.*U));
  const FVector Pos=V(F.Next,Visitor),Mid=(Pos+Future)*.5;
  const FVector Forward=Axis(OldYaw),Side(-Forward.Y,Forward.X,0.);
  const FVector Travel=Future-Pos;
  auto Overlaps=[&](FVector Q,double L,double W,FVector Facing){
   const FVector Delta=Q-Mid,Right(-Facing.Y,Facing.X,0.);
   if(FMath::Abs(Delta.Z)>180.) return false;
   for(FVector Ax:{Forward,Side,Facing,Right})
    if(FMath::Abs(Delta.Dot(Ax))>D(F.HalfLength,Visitor)*FMath::Abs(Forward.Dot(Ax))+D(F.HalfWidth,Visitor)*FMath::Abs(Side.Dot(Ax))+L*FMath::Abs(Facing.Dot(Ax))+W*FMath::Abs(Right.Dot(Ax))+.5*FMath::Abs(Travel.Dot(Ax))+15.) return false;
   return true;
  };
  if(auto* Manager=StreetManager.Get()) if(auto* Cars=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Vehicles")))
   for(AActor* Other:*Cars) if(IsValid(Other)&&Other!=Visitor) {
    auto& B=Fields(Other);
    if(B.Valid() && Overlaps(V(B.Next,Other),D(B.HalfLength,Other),D(B.HalfWidth,Other),Axis(D(B.NextYaw,Other)))) {Move=0.;break;}
   }
  if(auto* Pawn=UGameplayStatics::GetPlayerPawn(Visitor,0); Pawn && Pawn!=PlayerTransitTrip.Rider.Get()) if(Overlaps(Pawn->GetActorLocation(),65.,65.,Forward)) Move=0.;
 }
 if(AuditThisVehicle && Physical && Move<1. && !Bus) {
  const FVector Point=V(F.Next,Visitor);
  if(AtEasternReturn || FVector::DistSquaredXY(Point,FVector(8704.,4150.,0.))<FMath::Square(2500.) ||
     FVector::DistSquaredXY(Point,FVector(-8893.,17718.,0.))<FMath::Square(2500.) ||
     FVector::DistSquaredXY(Point,FVector(4756.,9348.,0.))<FMath::Square(2500.) ||
     FVector::DistSquaredXY(Point,FVector(-13272.,18668.,0.))<FMath::Square(2500.)) {
   static TMap<TWeakObjectPtr<AActor>,double> NextLimit;
   const double Now=Visitor->GetWorld()->GetTimeSeconds();
   if(Now>=NextLimit.FindRef(Visitor)) {
    NextLimit.Add(Visitor,Now+3.);
    UE_LOG(LogTemp,Display,TEXT("AvenueLimits t=%.1f actor=%s gate=%d green=%d free=%.0f signal=%.0f pedestrian=%.0f platform=%.0f room=%.0f request=%.2f step=%.2f merge=%d x=%.0f y=%.0f"),
     Now,*Visitor->GetName(),Limits.Gate,Limits.Green,Limits.Free,Limits.Signal,RoomAfterPedestrians,RoomAfterPlatform,Room,RequestedMove,Move,
     Merges.Contains(Visitor),Point.X,Point.Y);
   }
  }
 }
 if (FParse::Param(FCommandLine::Get(),TEXT("BogotaStopAudit"))) {
  static TMap<TWeakObjectPtr<AActor>,double> Next;
  const double Now=Visitor->GetWorld()->GetTimeSeconds();
  if(Now>=Next.FindRef(Visitor)) {
   Next.Add(Visitor,Now+10.);
   if(Now>120. && Move<1. && Physical) {
    const double Free=ClampRouteStep(Visitor,5000.);
    const FVector P=V(F.Next,Visitor),Forward=Axis(OldYaw),Right(-Forward.Y,Forward.X,0.);
    AActor* Nearest=nullptr;double Closest=1.e8;
    if(auto* Cars=TrafficArray<TObjectPtr<AActor>>(StreetManager.Get(),TEXT("Vehicles"))) for(AActor* Other:*Cars) {
     if(!IsValid(Other)||Other==Visitor) continue;
     const auto& B=Fields(Other);if(!B.Valid())continue;
     const FVector Delta=V(B.Next,Other)-P;
     if(Delta.Dot(Forward)<0. || FMath::Abs(Delta.Dot(Right))>450. || Delta.SizeSquared2D()>Closest)continue;
     Nearest=Other;Closest=Delta.SizeSquared2D();
    }
    UE_LOG(LogTemp,Display,TEXT("HoldQA id=%s t=%.0f physical=%.0f headway=%.0f final=%.0f leader=%s space=%.0f"),
     *Visitor->GetName(),Now,PhysicalRoom,Free,Room,*GetNameSafe(Nearest),FMath::Sqrt(Closest));
   }
   if(Move<.01 && RequestedMove>.01) {
    UE_LOG(LogTemp,Display,TEXT("MovementHold id=%s t=%.0f lane=%s requested=%.2f reserved=%.2f merge=%d x=%.0f y=%.0f"),
     *Visitor->GetName(),Now,*Lane->GetName(),RequestedMove,ReservedMove,Merges.Contains(Visitor)?1:0,V(F.Next,Visitor).X,V(F.Next,Visitor).Y);
   }
   UE_LOG(LogTemp,Display,TEXT("StopAudit id=%s t=%.0f d=%.0f x=%.0f y=%.0f input=%.0f room=%.0f demand=%.0f move=%.0f doors=%.2f"),
    *Visitor->GetName(),Now,Distance,V(F.Next,Visitor).X,V(F.Next,Visitor).Y,Clearance,Room,DesiredSpeed,Move,D(S.Left,Visitor));
  }
 }
 const bool KeepQARoute=Visitor->ActorHasTag(TEXT("BogotaQAKeepRoute"));
 double NewOrigin=Distance;
 AActor* ActiveLane=Cast<AActor>(Lane);
 if(Move>=0. && !Bus && !KeepQARoute && Physical && (!FleetTargets.IsEmpty() || !Merges.Contains(Visitor)) &&
    RecycleDistantQueue(Visitor,ActiveLane,Route,Distance,Move,NewOrigin)) {
  Lane=ActiveLane;
  Distance=NewOrigin; Move=0.;
  const FVector Point=Route->GetLocationAtDistanceAlongSpline(Distance,ESplineCoordinateSpace::World);
  OldYaw=Route->GetDirectionAtDistanceAlongSpline(Distance,ESplineCoordinateSpace::World).Rotation().Yaw;
  S.PreviousDistance->SetPropertyValue_InContainer(Visitor,Distance);
  *F.Previous->ContainerPtrToValuePtr<FVector>(Visitor)=Point;
  F.Yaw->SetPropertyValue_InContainer(Visitor,OldYaw);
  Visitor->SetActorLocationAndRotation(Point,FRotator(0.,OldYaw,0.),false,nullptr,ETeleportType::TeleportPhysics);
 }
 S.Step->SetPropertyValue_InContainer(Visitor, Move);
 F.Speed->SetPropertyValue_InContainer(Visitor,FMath::Abs(Move)/FMath::Max(Dt,.000001));
 double NewDistance=FMath::Fmod(Distance+Move+(Move<0.?Route->GetSplineLength():0.),Route->GetSplineLength());S.Distance->SetPropertyValue_InContainer(Visitor,NewDistance);*F.Next->ContainerPtrToValuePtr<FVector>(Visitor)=Route->GetLocationAtDistanceAlongSpline(NewDistance,ESplineCoordinateSpace::World);double Yaw=Route->GetDirectionAtDistanceAlongSpline(NewDistance,ESplineCoordinateSpace::World).Rotation().Yaw;F.NextYaw->SetPropertyValue_InContainer(Visitor,Yaw);S.Wheel->SetPropertyValue_InContainer(Visitor,FMath::Fmod(D(S.Wheel,Visitor)+Move/FMath::Max(D(S.Radius,Visitor),1.)*57.2957795,360.));S.Steer->SetPropertyValue_InContainer(Visitor,FMath::Clamp(FMath::FindDeltaAngleDegrees(OldYaw,Yaw)/FMath::Max(Dt,.000001)*.25,-25.,25.));
 if(auto* Merge=Merges.Find(Visitor)){
  Merge->Travel+=Move;
  const double U=FMath::Clamp(Merge->Travel/1600.,0.,1.);
  const double Blend=U*U*(3.-2.*U);
  const FVector Actual=V(F.Next,Visitor)+Merge->Offset*(1.-Blend);
  *F.Next->ContainerPtrToValuePtr<FVector>(Visitor)=Actual;
  if(Move>1.) F.NextYaw->SetPropertyValue_InContainer(Visitor,(Actual-V(F.Previous,Visitor)).Rotation().Yaw);
  if(U>=1.) {
   UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA")),LogTemp,Display,TEXT("TrafficMerge completed car=%s"),*Visitor->GetName());
   Merges.Remove(Visitor);
  }
  return;
 }
 if(Move>=0. && !Bus && !KeepQARoute) {
  AActor* BalanceTarget=Current>350. && !AvenueBalanceTargets.IsEmpty()
   ? AvenueBalanceTargets.FindRef(Cast<AActor>(Lane)).Get() : nullptr;
  if(StationApproach || Room<2300. || ResumeAfterPlatform.Contains(Visitor) || BalanceTarget)
   TryParallelLane(Visitor,Cast<AActor>(Lane),Route,NewDistance,StationApproach,BalanceTarget);
 }
 if(!Bus && !KeepQARoute && Move>0. && Current>120.) ChooseConnectedTurn(Visitor,Cast<AActor>(Lane),Route,NewDistance);
 static const bool ReplanQueues=FParse::Param(FCommandLine::Get(),TEXT("BogotaReplanQueues"));
 if(ReplanQueues && !Bus && !KeepQARoute && !Merges.Contains(Visitor)) {
  struct FWait { TWeakObjectPtr<UObject> Lane; double Since; };
  static TMap<TWeakObjectPtr<AActor>,FWait> Waits;
  if(Move>2. || Current>60. || Room>1800.)Waits.Remove(Visitor);
  else {
   const double Now=Visitor->GetWorld()->GetTimeSeconds();
   auto* Wait=Waits.Find(Visitor);
   if(!Wait || Wait->Lane.Get()!=Lane)Waits.Add(Visitor,{Lane,Now});
   else if(Now-Wait->Since>=14.)ChooseConnectedTurn(Visitor,Cast<AActor>(Lane),Route,NewDistance,true);
  }
 }
}

#include "BogotaBusRig.inl"

FVector UBogotaLaneLibrary::AdvanceFarRoute(const TArray<FVector>& Route,int32& RouteIndex,FVector Position,double Speed,double Dt,double HalfHeight) {
 if(Route.Num()<2 || Position.ContainsNaN() || !FMath::IsFinite(Dt)) return Position;
 double Budget=FMath::Max(0.,Speed*Dt);
 RouteIndex=FMath::Clamp(RouteIndex,0,Route.Num()-1);
 for(int32 Step=0;Step<32 && Budget>.01;++Step) {
  const FVector Goal=Route[RouteIndex]+FVector(0,0,HalfHeight+2.);
  const FVector Delta=Goal-Position;
  const double Distance=Delta.Size(),Travel=FMath::Min(Budget,Distance);
  Position+=Delta.GetSafeNormal()*Travel;Budget-=Travel;
  if(Distance<=Travel) RouteIndex=(RouteIndex+1)%Route.Num();
 }
 return Position;
}

namespace {
struct FCrossFields {
 FArrayProperty* Route=nullptr;
 FIntProperty* Index=nullptr;FIntProperty* Completed=nullptr;
 FBoolProperty* Crossing=nullptr;FBoolProperty* Permission=nullptr;
 FObjectPropertyBase* Manager=nullptr;
};
TMap<TWeakObjectPtr<UClass>,FCrossFields> CrossFields;

enum class EFootSurface { Unknown, Road, Pavement };
EFootSurface FootSurfaceOf(const FHitResult& Hit) {
 const auto* Mesh=Cast<UStaticMeshComponent>(Hit.GetComponent());
 if(!Mesh || !Mesh->GetStaticMesh())return EFootSurface::Unknown;
 const FName Asset=Mesh->GetStaticMesh()->GetFName();
 static TMap<FName,EFootSurface> Surfaces;
 if(const auto* Cached=Surfaces.Find(Asset))return *Cached;
 const FString Name=Asset.ToString();
 EFootSurface Surface=EFootSurface::Unknown;
 if(Name.Contains(TEXT("Asphalt")) || Name.Contains(TEXT("RoadSurface")))Surface=EFootSurface::Road;
 else if(Name.Contains(TEXT("Sidewalk")) || Name.Contains(TEXT("Anden")) || Name.Contains(TEXT("PedestrianConnection")) ||
    Name.Contains(TEXT("EstacionTransmi")))Surface=EFootSurface::Pavement;
 return Surfaces.Add(Asset,Surface);
}

EFootSurface FootSurface(ACharacter* Person,FVector P) {
 FHitResult Hit;
 FCollisionQueryParams Params(SCENE_QUERY_STAT(BogotaFootSurface),true,Person);
 if(!Person->GetWorld()->LineTraceSingleByObjectType(Hit,P+FVector(0,0,65.),P-FVector(0,0,120.), FCollisionObjectQueryParams(ECC_WorldStatic),Params)) return EFootSurface::Unknown;
 return Hit.ImpactNormal.Z>=.65?FootSurfaceOf(Hit):EFootSurface::Unknown;
}

EFootSurface VisibleFootSurface(ACharacter* Person,FVector Point) {
 FHitResult Hit;
 FCollisionQueryParams Params(SCENE_QUERY_STAT(BogotaWalkRoad),true,Person);
 if(!Person->GetWorld()->LineTraceSingleByChannel(Hit,Point+FVector(0.,0.,20.),Point-FVector(0.,0.,350.),ECC_Visibility,Params))return EFootSurface::Unknown;
 return FootSurfaceOf(Hit);
}

bool UsesSidewalkClearance() {
 static const bool Enabled=FParse::Param(FCommandLine::Get(),TEXT("BogotaSidewalkClearance"));
 return Enabled;
}

FVector WalkDirection(ACharacter* Person,FVector Start,FVector Goal,int32 Index) {
 struct FProbe {
  int32 Index=INDEX_NONE;
  double Time=-1.;
  FVector Direction=FVector::ZeroVector;
  FVector Position=FVector::ZeroVector;
  FVector Heading=FVector::ZeroVector;
 };
 static TWeakObjectPtr<UWorld> World;
 static TMap<TWeakObjectPtr<ACharacter>,FProbe> Probes;
 if(World.Get()!=Person->GetWorld()){World=Person->GetWorld();Probes.Reset();}
 const double Now=Person->GetWorld()->GetTimeSeconds();
 FProbe& Probe=Probes.FindOrAdd(Person);
 if(Probe.Index==Index && Now<Probe.Time && FVector::DistSquaredXY(Start,Probe.Position)<FMath::Square(44.))
  return Probe.Direction;
 static const bool CheckPavement=FParse::Param(FCommandLine::Get(),TEXT("BogotaPavementBuffer"));
 const bool SidewalkClearance=UsesSidewalkClearance();
 Probe.Index=Index;Probe.Time=Now+(CheckPavement || SidewalkClearance ? .20 : .32);
 const FVector Direct=(Goal-Start).GetSafeNormal2D();
 const double Range=FMath::Min(165.,FVector::DistXY(Goal,Start));
 auto Floor=[&](FVector Direction,double R){return FootSurface(Person,Start+Direction*R);};
 const auto* Pawn=UGameplayStatics::GetPlayerPawn(Person,0);
 const FVector ToPlayer=Pawn?Pawn->GetActorLocation()-Start:FVector::ZeroVector;
 const bool PlayerNearby=Pawn && Pawn!=PlayerTransitTrip.Rider.Get() && FMath::Abs(ToPlayer.Z)<115. &&
  ToPlayer.SizeSquared2D()<FMath::Square(Range+95.);
 auto CrossesPlayer=[&](FVector Direction) {
  if(!PlayerNearby)return false;
  const double Along=ToPlayer.Dot(Direction);
  if(Along<0. || Along>Range+75.)return false;
  return FMath::Abs(FVector::CrossProduct(Direction,ToPlayer).Z)<75.;
 };
 const bool PlayerBlocks=CrossesPlayer(Direct);
 auto RoadUnderfoot=[&](const FVector& Point) {
  const auto Visible=VisibleFootSurface(Person,Point);
  return Visible==EFootSurface::Road || (Visible==EFootSurface::Unknown && FootSurface(Person,Point)==EFootSurface::Road);
 };
 const bool Recovering=SidewalkClearance && RoadUnderfoot(Start);
 auto RoadAhead=[&](FVector Direction) {
  if(SidewalkClearance) {
    const double LookAhead=FMath::Min(Range,110.);
   const FVector Side(-Direction.Y,Direction.X,0.);
   for(double Distance:{LookAhead*.35,LookAhead*.68,LookAhead}) {
    const FVector Sample=Start+Direction*Distance;
    if(RoadUnderfoot(Sample))return true;
    if(Distance==LookAhead && Distance>=45. &&
       (RoadUnderfoot(Sample+Side*24.) || RoadUnderfoot(Sample-Side*24.)))return true;
   }
   return false;
  }
  if(CheckPavement) {
   for(double Fraction:{.20,.40,.60,.80,1.}) {
    if(RoadUnderfoot(Start+Direction*(Range*Fraction)))return true;
   }
   return false;
  }
  return Floor(Direction,Range)==EFootSurface::Road || Floor(Direction,Range*.45)==EFootSurface::Road;
 };
 static const bool Passing=FParse::Param(FCommandLine::Get(),TEXT("BogotaSidewalkPassing"));
 Probe.Position=Start;
 Probe.Heading=Direct;
 if(!Recovering && !PlayerBlocks && !RoadAhead(Direct)) {
  // On a head-on approach both walkers keep right. Leave curb approaches straight.
  if(Passing && Range>=160.) {
   const FVector Right(-Direct.Y,Direct.X,0.);
   double Nearest=240.;
   for(const auto& Entry:Probes) {
    const FProbe& Other=Entry.Value;
    if(Other.Time<Now-.1 || Other.Heading.Dot(Direct)>-.65 || !Entry.Key.IsValid())continue;
    const FVector Offset=Other.Position-Start;
    const double Ahead=Offset.Dot(Direct);
    const double Lateral=Offset.Dot(Right);
    if(Ahead>0. && Ahead<Nearest && FMath::Abs(Offset.Z)<95. && Lateral>-80. && Lateral<32.)
     Nearest=Ahead;
   }
   if(Nearest<240.) {
    const double Bend=FMath::Clamp((240.-Nearest)/210.,.15,.45);
    const FVector PassingDirection=(Direct+Right*Bend).GetSafeNormal2D();
    if(!CrossesPlayer(PassingDirection) && !RoadAhead(PassingDirection) &&
       Floor(PassingDirection,Range)==EFootSurface::Pavement)
     return Probe.Direction=PassingDirection;
   }
  }
  return Probe.Direction=Direct;
 }
 const FVector Old=Probe.Direction;
 double Best=-2.; FVector Chosen=FVector::ZeroVector;
 for(double Angle:{25.,-25.,50.,-50.,75.,-75.,95.,-95.}) {
  const FVector Dir=Direct.RotateAngleAxis(Angle,FVector::UpVector);
  if(CrossesPlayer(Dir) || RoadAhead(Dir) || Floor(Dir,Range)!=EFootSurface::Pavement)continue;
  const double Score=Direct.Dot(Dir)+.3*Old.Dot(Dir);
  if(Score>Best){Chosen=Dir;Best=Score;}
 }
 if(Best < -1. && (Recovering || (CheckPavement?RoadUnderfoot(Start):FootSurface(Person,Start)==EFootSurface::Road))) {
  // Recover from authored spawns or corners already on the carriageway.
  for(double R:{45.,90.,150.,240.,400.,650.,900.,1300.}) {
   if(R>400. && !SidewalkClearance)break;
   for(int32 I=0;I<12;++I) {
    const FVector Dir=Direct.RotateAngleAxis(I*30.,FVector::UpVector);
    if(CrossesPlayer(Dir) || Floor(Dir,R)!=EFootSurface::Pavement ||
       (SidewalkClearance && RoadUnderfoot(Start+Dir*R)))continue;
    const double Score=Direct.Dot(Dir)+.3*Old.Dot(Dir)+
     (Floor(Dir,R+55.)==EFootSurface::Pavement ? 1.5 : 0.);
    if(Score>Best){Chosen=Dir;Best=Score;}
   }
   if(Best>=-1.)break;
  }
 }
 if(PlayerBlocks && FParse::Param(FCommandLine::Get(),TEXT("BogotaPedestrianQA"))) {
  UE_LOG(LogTemp,Display,TEXT("SidewalkDetour person=%s choose=%s"),*Person->GetName(),
   Chosen.IsNearlyZero()?TEXT("wait"):TEXT("detour"));
 }
 return Probe.Direction=Chosen;
}

void AlignWalkRoute(ACharacter* Person,FScriptArrayHelper& Route,int32 Index,bool Crossing) {
 static TWeakObjectPtr<UWorld> World;
 static TMap<TWeakObjectPtr<ACharacter>,double> Retry;
 if(World.Get()!=Person->GetWorld()) {World=Person->GetWorld();Retry.Reset();}
 const double Now=Person->GetWorld()->GetTimeSeconds();
 if(const double* T=Retry.Find(Person); T && Now<*T) return;
 if(!StreetManager.IsValid() || StreetManager->GetWorld()!=Person->GetWorld()) return;
 const bool FirstAlignment=!Retry.Contains(Person);
 int32 Unresolved=0;
 for(int32 I=0;I<Route.Num();++I) {
  FVector& P=*reinterpret_cast<FVector*>(Route.GetRawPtr(I));
  const EFootSurface Surface=FootSurface(Person,P);
  const int32 Partner=I==0?1:I==1?0:I==4?5:I==5?4:INDEX_NONE;
  const bool End=Partner!=INDEX_NONE && Partner<Route.Num();
  const bool NeedsClearance=UsesSidewalkClearance() && End &&
   VisibleFootSurface(Person,P)==EFootSurface::Road;
  if(Surface==EFootSurface::Pavement && !NeedsClearance)continue;
  if(Surface==EFootSurface::Unknown && !End){++Unresolved;continue;}
  // Keep both ends of a zebra on its axis, including ends for which the
  // authored point has no verified floor. Keep other unknown points intact.
  const FVector Out=End?(P-*reinterpret_cast<FVector*>(Route.GetRawPtr(Partner))).GetSafeNormal2D():FVector::ForwardVector;
  bool Found=false;
  const bool ExtendRoadEnd=UsesSidewalkClearance() && End && (Surface==EFootSurface::Road || NeedsClearance);
  const double SearchLimit=ExtendRoadEnd?1840.:1120.;
  for(double R=80.; R<=SearchLimit && !Found;R+=80.) {
   const int32 Directions=End?(ExtendRoadEnd?5:3):12;
   constexpr double Angles[]={0.,18.,-18.,35.,-35.};
   for(int32 J=0;J<Directions;++J) {
    const double Angle=End?Angles[J]:J*30.;
    const FVector Q=P+R*Out.RotateAngleAxis(Angle,FVector::UpVector);
    if(FootSurface(Person,Q)!=EFootSurface::Pavement ||
       (UsesSidewalkClearance() && End && VisibleFootSurface(Person,Q)==EFootSurface::Road))continue;
    P=Q; Found=true; break;
   }
  }
  if(ExtendRoadEnd && FParse::Param(FCommandLine::Get(),TEXT("BogotaSidewalkAudit")))
   UE_LOG(LogTemp,Display,TEXT("SidewalkEndpoint person=%s waypoint=%d adjusted=%d pos=%s"),
    *Person->GetName(),I,Found,*P.ToString());
  if(!Found)++Unresolved;
 }
 static const bool KeepStationWalkOnPavement=FParse::Param(FCommandLine::Get(),TEXT("BogotaKeepStationWalkOnPavement"));
 if(FirstAlignment && KeepStationWalkOnPavement && Route.Num()==8) {
  const auto Waypoint=[&](int32 I)->FVector&{return *reinterpret_cast<FVector*>(Route.GetRawPtr(I));};
  const FVector FirstTurn(25640.,-46120.,22.),WalkEnd(25640.,-45960.,22.);
  if(FVector::DistSquaredXY(Waypoint(0),FVector(23342.,-46293.,22.))<FMath::Square(180.) &&
     FVector::DistSquaredXY(Waypoint(1),FVector(25447.,-46142.,22.))<FMath::Square(120.) &&
     FVector::DistSquaredXY(Waypoint(3),FVector(24667.,-47963.,92.))<FMath::Square(170.) &&
     FootSurface(Person,FirstTurn)==EFootSurface::Pavement && FootSurface(Person,WalkEnd)==EFootSurface::Pavement &&
     VisibleFootSurface(Person,FirstTurn)!=EFootSurface::Road && VisibleFootSurface(Person,WalkEnd)!=EFootSurface::Road) {
   // The original footpath cuts back across a vehicle lane from the far curb
   // to the island. Keep this ambient route on the continuous east sidewalk.
   Waypoint(2)=FirstTurn;
   Waypoint(3)=WalkEnd;
   UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaSidewalkAudit")),LogTemp,Display,
    TEXT("StationSidewalkRoute person=%s end=%s"),*Person->GetName(),*WalkEnd.ToString());
  }
 }
 if(FirstAlignment && !Crossing && Now<2. && UsesSidewalkClearance() &&
    VisibleFootSurface(Person,Person->GetActorLocation())==EFootSurface::Road) {
  // Some authored spawns sit in a bus lane. Use the corrected departure curb at startup.
  const int32 Departure=(Index==1 || Index==5) ? Index-1 : Index;
  const FVector Curb=*reinterpret_cast<FVector*>(Route.GetRawPtr(Departure));
  const FVector Height(0.,0.,Person->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()+4.);
  for(double Offset:{0.,95.,-95.,190.,-190.}) {
   const FVector Candidate=Curb+Height+Person->GetActorRightVector()*Offset;
   if(VisibleFootSurface(Person,Candidate)!=EFootSurface::Pavement)continue;
   if(Person->TeleportTo(Candidate,Person->GetActorRotation()))break;
  }
 }
 Retry.Add(Person,Unresolved ? Now+30.+Person->GetUniqueID()%11 : TNumericLimits<double>::Max());
 if(FirstAlignment && FParse::Param(FCommandLine::Get(),TEXT("BogotaNetworkAudit"))) {
  const FVector Start=Person->GetActorLocation();
  const FVector Goal=*reinterpret_cast<const FVector*>(Route.GetRawPtr(Index));
  UE_LOG(LogTemp,Display,TEXT("SidewalkRouteStart person=%s index=%d crossing=%d startSurface=%d goalSurface=%d x=%.0f y=%.0f goalX=%.0f goalY=%.0f"),
   *Person->GetName(),Index,Crossing,int32(FootSurface(Person,Start)),int32(FootSurface(Person,Goal)),Start.X,Start.Y,Goal.X,Goal.Y);
 }
}

bool ReplaceObstructedCrosswalkRoute(ACharacter* Person,FScriptArrayHelper& Route,int32& Index) {
 static const bool Enabled=FParse::Param(FCommandLine::Get(),TEXT("BogotaRepairAuthoredCrosswalks"));
 if(!Enabled || Route.Num()!=8 || Person->GetWorld()->GetTimeSeconds()>2. ||
    !StreetManager.IsValid() ||
    StreetManager->GetWorld()!=Person->GetWorld())return false;
 const FVector& First=*reinterpret_cast<const FVector*>(Route.GetRawPtr(0));
 struct FRouteRepair {
  FVector ObstructedStart;
  FVector ReferenceStart;
  FVector ReferenceEnd;
 };
 static const FRouteRepair Repairs[] = {
  {{27137.,-2590.,20.},{32483.,-813.,20.},{30032.,-1808.,4.}},
  {{-30503.,2865.,20.},{-27335.,3319.,22.},{-25890.,5109.,22.}},
  {{-37123.,9692.,20.},{-29990.,15744.,22.},{-31744.,17233.,22.}},
  {{-19299.,30258.,20.},{-17365.,29940.,22.},{-15163.,29277.,22.}},
  {{38755.,-33291.,20.},{42457.,-32037.,20.},{40276.,-32695.,4.}},
 };
 const auto* Match=Algo::FindByPredicate(Repairs,[&](const FRouteRepair& Repair) {
  return FVector::DistSquared(First,Repair.ObstructedStart)<FMath::Square(35.);
 });
 if(!Match)return false;
 static TWeakObjectPtr<UClass> CrosswalkClass;
 if(!CrosswalkClass.IsValid())CrosswalkClass=LoadClass<AActor>(nullptr,
  TEXT("/Game/World/BlueprintWorld/Crowd/BP_CrosswalkCitizen.BP_CrosswalkCitizen_C"));
 TArray<AActor*> Citizens;
 UBogotaLaneLibrary::GetActorsOfClassCached(Person,CrosswalkClass.Get(),Citizens);
 for(AActor* Citizen:Citizens) {
  if(!IsValid(Citizen) || Citizen==Person)continue;
  const auto* Property=FindFProperty<FArrayProperty>(Citizen->GetClass(),TEXT("Route"));
  if(!Property)continue;
  FScriptArrayHelper Reference(Property,Property->ContainerPtrToValuePtr<void>(Citizen));
  if(Reference.Num()!=Route.Num())continue;
  auto Point=[&](int32 I) {return *reinterpret_cast<const FVector*>(Reference.GetRawPtr(I));};
  if(FVector::DistSquaredXY(Point(0),Match->ReferenceStart)>FMath::Square(300.) ||
     FVector::DistSquaredXY(Point(1),Match->ReferenceEnd)>FMath::Square(300.))continue;
  const int32 PreferredEnd=Index==5?4:0;
  const auto* Capsule=Person->GetCapsuleComponent();
  FCollisionQueryParams Query(SCENE_QUERY_STAT(BogotaCrosswalkRouteRepair),true,Person);
  for(int32 StartIndex:{PreferredEnd,4-PreferredEnd}) {
   const FVector Start=Point(StartIndex);
   const FVector Along=(Point(StartIndex+1)-Start).GetSafeNormal2D();
   const FVector Side(-Along.Y,Along.X,0.);
   for(double Offset:{-65.,0.,-170.,140.,-290.,250.,-420.,350.,-580.,500.}) {
    for(double Lateral:{115.,-115.,190.,-190.,240.,-240.,0.}) {
     const FVector At=Start+Offset*Along+Lateral*Side;
    FHitResult Hit;
     if(!Person->GetWorld()->LineTraceSingleByObjectType(Hit,At+FVector(0.,0.,80.),At-FVector(0.,0.,125.),
       FCollisionObjectQueryParams(ECC_WorldStatic),Query) || Hit.ImpactNormal.Z<.65 ||
       FMath::Abs(Hit.ImpactPoint.Z-Start.Z)>35.)continue;
     const EFootSurface Floor=FootSurfaceOf(Hit);
     const bool ByStation=Point(1).Z<10.;
     if(Floor!=EFootSurface::Pavement && (!ByStation || Floor==EFootSurface::Road ||
        VisibleFootSurface(Person,Hit.ImpactPoint+FVector(0.,0.,95.))==EFootSurface::Road))continue;
     const FVector Spawn=Hit.ImpactPoint+FVector(0.,0.,Capsule->GetScaledCapsuleHalfHeight()+4.);
     if(!Person->TeleportTo(Spawn,Along.Rotation()))continue;
     for(int32 I=0;I<Route.Num();++I)*reinterpret_cast<FVector*>(Route.GetRawPtr(I))=Point(I);
     Index=StartIndex;
     UE_CLOG(FParse::Param(FCommandLine::Get(),TEXT("BogotaCrossingStallAudit")),LogTemp,Display,
      TEXT("CrosswalkRoute repaired person=%s reference=%s pos=%s"),
      *Person->GetName(),*Citizen->GetName(),*Spawn.ToString());
     return true;
    }
   }
  }
 }
 return false;
}
}
bool UBogotaLaneLibrary::IsPedestrianCrossingWindow(double TimeSeconds) {
 const double Phase=FMath::Fmod(TimeSeconds,264.);
 return Phase>=224. && Phase<244.;
}

namespace {
const FName LocalWalkerTag(TEXT("BogotaLocalWalker"));

// Spread the floor traces over several frames while the city starts up.
void PopulateAvenue(ACharacter* Source, const FCrossFields& Fields) {
 static TWeakObjectPtr<UWorld> ActiveWorld;
 static uint64 LastFrame=MAX_uint64;
 static int32 Segment=0;
 UWorld* World=Source->GetWorld();
 if(ActiveWorld.Get()!=World) {
  ActiveWorld=World;
  Segment=0;
 }
 if(LastFrame==GFrameCounter || World->GetTimeSeconds()<1. ||
    !StreetManager.IsValid() || StreetManager->GetWorld()!=World)return;
 LastFrame=GFrameCounter;
 const auto* Lanes=TrafficArray<TObjectPtr<AActor>>(StreetManager.Get(),TEXT("Lanes"));
 if(!Lanes || !Lanes->Num() || !IsValid((*Lanes)[0]))return;
 static const bool Districts=FParse::Param(FCommandLine::Get(),TEXT("BogotaDistrictTraffic"));
 if(Segment>=40+(Districts ? Lanes->Num()*12 : 0))return;
 const int32 Slot=Segment++;
 const int32 Group=Slot<40 ? 0 : (Slot-40)/12;
 if(Group==6 || !IsValid((*Lanes)[Group]))return;
 auto* Avenue=(*Lanes)[Group]->FindComponentByClass<USplineComponent>();
 if(!Avenue || Avenue->GetSplineLength()<4000.)return;
 const double Along=Slot<40 ? 1800.+(Slot/2)*3000. :
  1200.+(Avenue->GetSplineLength()-2400.)*((((Slot-40)%12)/2+.5)/6.);
 if(Along+1100.>=Avenue->GetSplineLength())return;
 constexpr auto Space=ESplineCoordinateSpace::World;
 const FVector Road=Avenue->GetLocationAtDistanceAlongSpline(Along,Space);
 const FVector Forward=Avenue->GetDirectionAtDistanceAlongSpline(Along,Space).GetSafeNormal2D();
 const FVector Side=FVector(-Forward.Y,Forward.X,0.)*(Slot%2 ? 1. : -1.);
 FCollisionQueryParams Query(SCENE_QUERY_STAT(BogotaAvenueWalk),true,Source);
 for(double Offset=380.;Offset<=3100.;Offset+=80.) {
  const FVector Center=Road+Side*Offset;
  bool Clear=true;
  FVector Ends[2];
  const int32 HalfSteps=Slot<40 ? 20 : 10+(Slot%4)*2;
  for(int32 Step=-HalfSteps;Step<=HalfSteps;++Step) {
   const FVector Point=Center+Forward*(Step*55.);
   FHitResult Hit;
   if(!World->LineTraceSingleByChannel(Hit,Point+FVector(0.,0.,160.),Point-FVector(0.,0.,100.),ECC_Visibility,Query) ||
      FootSurfaceOf(Hit)!=EFootSurface::Pavement || FMath::Abs(Hit.ImpactPoint.Z-Road.Z)>40. ||
      Hit.ImpactNormal.Z<.9) {
    Clear=false;
    break;
   }
   if(VisibleFootSurface(Source,Point+FVector(0.,0.,110.)+Side*38.)!=EFootSurface::Pavement ||
      VisibleFootSurface(Source,Point+FVector(0.,0.,110.)-Side*38.)!=EFootSurface::Pavement) {
    Clear=false;
    break;
   }
   if(Step==-HalfSteps || Step==HalfSteps)Ends[Step==HalfSteps ? 1 : 0]=Hit.ImpactPoint;
  }
  if(!Clear)continue;
  const auto* Capsule=Source->GetCapsuleComponent();
  const FVector Height(0.,0.,Capsule->GetScaledCapsuleHalfHeight()+5.);
  if(World->SweepTestByChannel(Ends[0]+Height,Ends[1]+Height,FQuat::Identity,ECC_Pawn,
     FCollisionShape::MakeCapsule(Capsule->GetScaledCapsuleRadius(),Capsule->GetScaledCapsuleHalfHeight()-6.f),Query))continue;
  const int32 Target=(Slot/2+Slot)%2;
  FActorSpawnParameters Params;
  Params.SpawnCollisionHandlingOverride=ESpawnActorCollisionHandlingMethod::DontSpawnIfColliding;
  // Companions need separate tracks. Sharing a centreline makes capsule
  // depenetration push the slower character across the curb at the turn.
  const int32 Count=Slot%5==2 && Capsule->GetScaledCapsuleRadius()<=37.f ? 2 : 1;
  for(int32 Member=0;Member<Count;++Member) {
   const double Fraction=Count==2 ? .43+.14*Member : .15+.1*((Slot*5)%8);
   const FVector Shift=Count==1 ? FVector::ZeroVector : Side*(Member==0 ? -38. : 38.);
   const FVector Spawn=FMath::Lerp(Ends[0],Ends[1],Fraction)+Height+Shift;
   auto* Walker=World->SpawnActor<ACharacter>(Source->GetClass(),Spawn,(Ends[Target]-Spawn).GetSafeNormal2D().Rotation(),Params);
   if(!Walker)continue;
   Walker->Tags.Add(LocalWalkerTag);
   FScriptArrayHelper Path(Fields.Route,Fields.Route->ContainerPtrToValuePtr<void>(Walker));
   Path.Resize(2);
   for(int32 I=0;I<2;++I)*reinterpret_cast<FVector*>(Path.GetRawPtr(I))=Ends[I]+Shift;
   Fields.Index->SetPropertyValue_InContainer(Walker,Target);
   auto* Movement=Walker->GetCharacterMovement();
   Movement->MaxWalkSpeed=125.f+float((Slot*13)%46);
   Movement->SetPlaneConstraintNormal(Side);
   Movement->SetPlaneConstraintOrigin(Spawn);
   Movement->SetPlaneConstraintEnabled(true);
   UE_LOG(LogTemp,Display,TEXT("AvenueWalker slot=%d name=%s pos=%s lane=%d"),Slot,*Walker->GetName(),*Spawn.ToString(),Group);
  }
  return;
 }
}
}

void UBogotaLaneLibrary::SimulateCrosswalk(AActor* Citizen,double TimeSeconds) {
 CSV_SCOPED_TIMING_STAT_EXCLUSIVE(BogotaCrosswalkStep);
 auto* Character=Cast<ACharacter>(Citizen);if(!IsValid(Character))return;
 FCrossFields* F=CrossFields.Find(Character->GetClass());
 if(!F) {
  FCrossFields New;auto* Class=Character->GetClass();
  New.Route=FindFProperty<FArrayProperty>(Class,TEXT("Route"));
  New.Index=FindFProperty<FIntProperty>(Class,TEXT("RouteIndex"));
  New.Completed=FindFProperty<FIntProperty>(Class,TEXT("CrossingsCompleted"));
  New.Crossing=FindFProperty<FBoolProperty>(Class,TEXT("Crossing"));
  New.Permission=FindFProperty<FBoolProperty>(Class,TEXT("R5MayCross"));
  New.Manager=FindFProperty<FObjectPropertyBase>(Class,TEXT("R5TrafficManager"));
  F=&CrossFields.Add(Class,New);
 }
 if(!F->Route||!F->Index||!F->Completed||!F->Crossing)return;
 static const bool Populate=FParse::Param(FCommandLine::Get(),TEXT("BogotaAvenueWalkers"));
 if(Populate && !Character->ActorHasTag(LocalWalkerTag))PopulateAvenue(Character,*F);
 FScriptArrayHelper Route(F->Route,F->Route->ContainerPtrToValuePtr<void>(Character));
 if(Route.Num()<2)return;
 if(Character->ActorHasTag(LocalWalkerTag)) {
  struct FRoutine {
   double Resume=0.,Progress=0.;
   FVector Previous=FVector::ZeroVector,LookAt=FVector::ZeroVector;
   int32 Visits=0;
  };
  static TWeakObjectPtr<UWorld> RoutineWorld;
  static TMap<TWeakObjectPtr<ACharacter>,FRoutine> Routines;
  static TArray<TWeakObjectPtr<AActor>> Shops;
  UWorld* World=Character->GetWorld();
  if(RoutineWorld.Get()!=World) {
   RoutineWorld=World;
   Routines.Reset();
   Shops.Reset();
   for(TActorIterator<AActor> It(World);It;++It)
    if(It->GetClass()->GetFName()==TEXT("BP_DeliveryStore_C"))Shops.Add(*It);
  }
  auto& Routine=Routines.FindOrAdd(Character);
  const double Now=World->GetTimeSeconds();
  const int32 Target=FMath::Clamp(F->Index->GetPropertyValue_InContainer(Character),0,1);
  const FVector End=*reinterpret_cast<FVector*>(Route.GetRawPtr(Target));
  const FVector Position=Character->GetActorLocation();
  if(Character->ActorHasTag(TEXT("BogotaTalking"))) {
   Routine.Progress=Now;
   return;
  }
  if(Now<Routine.Resume) {
   const FRotator Facing=(Routine.LookAt-Position).GetSafeNormal2D().Rotation();
   Character->SetActorRotation(FMath::RInterpConstantTo(Character->GetActorRotation(),Facing,World->GetDeltaSeconds(),120.));
   return;
  }
  if(FVector::DistSquaredXY(Position,Routine.Previous)>FMath::Square(70.)) {
   Routine.Previous=Position;
   Routine.Progress=Now;
  }
  if(FVector::DistSquaredXY(Position,End)<FMath::Square(60.) || Now-Routine.Progress>4.) {
   F->Index->SetPropertyValue_InContainer(Character,1-Target);
   ++Routine.Visits;
   const uint32 Choice=(Character->GetUniqueID()+Routine.Visits*7u)%11;
   Character->GetCharacterMovement()->MaxWalkSpeed=120.f+Choice*5.f;
   Routine.LookAt=Position+Character->GetActorRightVector()*300.;
   double Closest=FMath::Square(1750.);
   for(const auto& Shop:Shops)if(Shop.IsValid()) {
    const double Dist=FVector::DistSquaredXY(Shop->GetActorLocation(),Position);
    if(Dist<Closest) {
     Routine.LookAt=Shop->GetActorLocation();
     Closest=Dist;
    }
   }
   const bool Browsing=Closest<FMath::Square(1750.) && Choice<7;
   Routine.Resume=Now+(Browsing ? 4.+Choice : (Choice<4 ? 1.5+Choice : .3));
   Routine.Progress=Routine.Resume;
   static const bool Audit=FParse::Param(FCommandLine::Get(),TEXT("BogotaNpcMovementAudit"));
   UE_CLOG(Audit && Routine.Visits==1,LogTemp,Display,TEXT("Neighborhood stop person=%s shop=%d seconds=%.1f"),
    *Character->GetName(),Browsing,Routine.Resume-Now);
   return;
  }
  if(F->Permission)F->Permission->SetPropertyValue_InContainer(Character,true);
  const FVector Heading=(End-Position).GetSafeNormal2D();
  if(const APawn* Player=UGameplayStatics::GetPlayerPawn(Character,0)) {
   const FVector Delta=Player->GetActorLocation()-Position;
   if(Delta.SizeSquared2D()<FMath::Square(115.) && FMath::Abs(Delta.Z)<120. &&
      Delta.Dot(Heading)>0. && FMath::Abs(FVector::CrossProduct(Delta,Heading).Z)<80.)return;
  }
  Character->AddMovementInput(Heading,1.,true);
  return;
 }
 int32 Index=FMath::Clamp(F->Index->GetPropertyValue_InContainer(Character),0,Route.Num()-1);
 if(ReplaceObstructedCrosswalkRoute(Character,Route,Index)) {
  F->Index->SetPropertyValue_InContainer(Character,Index);
  F->Crossing->SetPropertyValue_InContainer(Character,false);
 }
 const bool Crossing=F->Crossing->GetPropertyValue_InContainer(Character);
 AlignWalkRoute(Character,Route,Index,Crossing);
 const FVector Goal=*reinterpret_cast<FVector*>(Route.GetRawPtr(Index));
 const FVector Start=Character->GetActorLocation(),Delta=Goal-Start;
 const bool CrossingLeg=Index==1||Index==5;
 static const bool AuditCrossings=FParse::Param(FCommandLine::Get(),TEXT("BogotaCrossingWaitAudit"));
 static const bool AuditCrossingStalls=FParse::Param(FCommandLine::Get(),TEXT("BogotaCrossingStallAudit"));
 if(AuditCrossingStalls) {
  struct FStallSample { FVector Position; double Since; double NextReport; };
  static TWeakObjectPtr<UWorld> PreviousWorld;
  static TMap<TWeakObjectPtr<AActor>,FStallSample> StallSamples;
  if(PreviousWorld.Get()!=Character->GetWorld()) {
   PreviousWorld=Character->GetWorld();
   StallSamples.Reset();
  }
  const double Now=Character->GetWorld()->GetTimeSeconds();
  auto FinishStall=[&](const FStallSample& Sample) {
   if(Now-Sample.Since<5.)return;
   UE_LOG(LogTemp,Display,TEXT("CrosswalkStall finished t=%.2f person=%s seconds=%.2f pos=%s"),
    Now,*Character->GetName(),Now-Sample.Since,*Sample.Position.ToString());
  };
  if(CrossingLeg && Crossing) {
   auto& Sample=StallSamples.FindOrAdd(Character,{Start,Now,Now+5.});
   if(FVector::DistSquaredXY(Sample.Position,Start)>=FMath::Square(35.)) {
    FinishStall(Sample);
    Sample={Start,Now,Now+5.};
   } else if(Now>=Sample.NextReport) {
    const auto* Capsule=Character->GetCapsuleComponent();
    const FVector ProbeStart=Start+FVector(0.,0.,18.);
    const FVector ProbeEnd=ProbeStart+Delta.GetSafeNormal2D()*FMath::Min(100.,Delta.Size2D());
    FHitResult StaticHit;
    FCollisionQueryParams Query(SCENE_QUERY_STAT(BogotaCrosswalkStallAudit),true,Character);
    Character->GetWorld()->SweepSingleByObjectType(StaticHit,ProbeStart,ProbeEnd,FQuat::Identity,
     FCollisionObjectQueryParams(ECC_WorldStatic), FCollisionShape::MakeCapsule(
      FMath::Max(1.f,Capsule->GetScaledCapsuleRadius()-3.f),
      FMath::Max(1.f,Capsule->GetScaledCapsuleHalfHeight()-3.f)),Query);
    const auto* StaticMesh=Cast<UStaticMeshComponent>(StaticHit.GetComponent());
    UE_LOG(LogTemp,Display,TEXT("CrosswalkStall ongoing t=%.2f person=%s seconds=%.2f floor=%d remaining=%.0f obstacle=%s mesh=%s pos=%s goal=%s"),
     Now,*Character->GetName(),Now-Sample.Since,int32(VisibleFootSurface(Character,Start)),Delta.Size2D(),
     *GetNameSafe(StaticHit.GetActor()),*GetNameSafe(StaticMesh?StaticMesh->GetStaticMesh():nullptr),
     *Start.ToString(),*Goal.ToString());
    Sample.NextReport=Now+5.;
   }
  } else if(FStallSample Sample; StallSamples.RemoveAndCopyValue(Character,Sample))FinishStall(Sample);
 }
 static const bool CrossingTrace=FParse::Param(FCommandLine::Get(),TEXT("BogotaCrosswalkTrace"));
 static const TArray<FString> TracedPeople=[] {
  FString People;
  FParse::Value(FCommandLine::Get(),TEXT("BogotaCrosswalkPeople="),People,false);
  TArray<FString> Names;
  People.ParseIntoArray(Names,TEXT(","),true);
  return Names;
 }();
 const bool TracePerson=CrossingLeg && !TracedPeople.IsEmpty() && TracedPeople.Contains(Character->GetName());
 const bool TraceThisCrossing=TracePerson || (CrossingTrace && Crossing &&
  FVector::DistSquaredXY(Start,FVector(19278.,17789.,0.))<FMath::Square(2100.));
 const double Remaining=Delta.SizeSquared2D();
 bool Arrived=Remaining<45.*45. && (!CrossingLeg || Remaining<18.*18. ||
  FootSurface(Character,Goal)!=EFootSurface::Pavement || FootSurface(Character,Start)!=EFootSurface::Road);
 if(Arrived && CrossingLeg && UsesSidewalkClearance() && Remaining>=7.*7. &&
    (VisibleFootSurface(Character,Start)==EFootSurface::Road || FootSurface(Character,Start)==EFootSurface::Road) &&
    (VisibleFootSurface(Character,Goal)==EFootSurface::Pavement ||
     VisibleFootSurface(Character,Goal+FVector(0.,0.,85.))==EFootSurface::Pavement))
  Arrived=false;
 const FVector Curb = *reinterpret_cast<FVector*>(Route.GetRawPtr((Index+Route.Num()-1)%Route.Num()));
 static const bool CompleteOnFarPavement=FParse::Param(FCommandLine::Get(),TEXT("BogotaCompleteOnFarPavement"));
 static const bool VerifyEastSidewalk=FParse::Param(FCommandLine::Get(),TEXT("BogotaVerifyEastSidewalk"));
 const bool EastSidewalk=VerifyEastSidewalk && Index==1 &&
  FVector::DistSquaredXY(Curb,FVector(28186.,-12033.,22.))<FMath::Square(65.) &&
  FVector::DistSquaredXY(Goal,FVector(28934.,-11370.,22.))<FMath::Square(65.);
 if(CompleteOnFarPavement && !Arrived && CrossingLeg && Crossing && Remaining<FMath::Square(110.)) {
   // This curb's collision stops a grounded capsule up to a meter before its marker.
   const bool AtWestCurb=Remaining>=FMath::Square(85.) &&
    FVector::DistSquaredXY(Curb,FVector(-25890.,5109.,22.))<FMath::Square(100.) &&
    FVector::DistSquaredXY(Goal,FVector(-27334.,3319.,22.))<FMath::Square(100.) &&
    Character->GetCharacterMovement()->IsMovingOnGround();
  // Reaching the far sidewalk finishes the crossing even if a curb detail
  // stops the capsule just short of the authored endpoint.
   if((Remaining<FMath::Square(85.) || AtWestCurb) && Character->GetVelocity().SizeSquared2D()<FMath::Square(12.))
   Arrived=VisibleFootSurface(Character,Start)==EFootSurface::Pavement &&
    VisibleFootSurface(Character,Goal)==EFootSurface::Pavement &&
    VisibleFootSurface(Character,FMath::Lerp(Start,Goal,.5))==EFootSurface::Pavement;
  // At this raised crossing, movement can step past the end marker in one
  // frame. The curb catches the capsule when it tries to walk back to it.
  // Finish only once the walker has landed beyond the end on the far side.
   if(!Arrived && EastSidewalk && Remaining<FMath::Square(85.) && Character->GetCharacterMovement()->IsMovingOnGround() &&
     !(Start-Goal).IsNearlyZero() && (Start-Goal).Dot((Goal-Curb).GetSafeNormal2D())>=25. &&
     VisibleFootSurface(Character,Start)!=EFootSurface::Road && FootSurface(Character,Start)!=EFootSurface::Road)
   Arrived=true;
  UE_CLOG(Arrived && AuditCrossings,LogTemp,Display,TEXT("CrosswalkPavementArrival t=%.1f person=%s distance=%.0f"),
   Character->GetWorld()->GetTimeSeconds(),*Character->GetName(),FMath::Sqrt(Remaining));
 }
 if(Arrived) {
  WalkRequests.Remove(Character);
  if(Crossing) {
   F->Completed->SetPropertyValue_InContainer(Character,F->Completed->GetPropertyValue_InContainer(Character)+1);
   UE_CLOG(TraceThisCrossing,LogTemp,Display,TEXT("CrossingTrace completed t=%.1f person=%s x=%.0f y=%.0f"),
    Character->GetWorld()->GetTimeSeconds(),*Character->GetName(),Start.X,Start.Y);
   if(ObservedYieldWalkers.Remove(Character)>0)
    UE_LOG(LogTemp,Display,TEXT("PedestrianUsability crossed t=%.1f person=%s"),
     Character->GetWorld()->GetTimeSeconds(),*Character->GetName());
   if(AuditCrossings && FVector::DistSquaredXY(Start,NorthAvenueCrosswalk)<FMath::Square(1450.))
    UE_LOG(LogTemp,Display,TEXT("NorthCrosswalk completed t=%.1f person=%s pos=%s"),
     Character->GetWorld()->GetTimeSeconds(),*Character->GetName(),*Start.ToString());
  }
  F->Crossing->SetPropertyValue_InContainer(Character,false);
  F->Index->SetPropertyValue_InContainer(Character,(Index+1)%Route.Num());return;
 }
 auto* Controller = F->Manager ? Cast<AActor>(F->Manager->GetObjectPropertyValue_InContainer(Character)) : nullptr;
 if(!Controller && StreetManager.IsValid() && StreetManager->GetWorld()==Character->GetWorld()) Controller=StreetManager.Get();
 const FVector Middle=(Curb+Goal)*.5;
 bool Window=true;
 int32 ClosingGate=INDEX_NONE;
 double ClosingPhase=0.;
 if(CrossingLeg && !Crossing) {
  if(Controller && Controller==StreetManager.Get()) {
   const double Now=Character->GetWorld()->GetTimeSeconds();
   const auto& Timing=StreetTiming();
   for(int32 I=0;I<CrossingPositions.Num() && Window;++I) {
    if(FVector::DistSquaredXY(CrossingPositions[I],Middle)>FMath::Square(1200.))continue;
    for(int32 Gate:CrossingControls[I]) {
     const double Phase=StreetPhase(Now+GateOffsets[Gate]);
     if(Phase<Timing.WalkStart || Phase>=Timing.WalkFinish) {
      Window=false;
      ClosingGate=Gate;
      ClosingPhase=Phase;
      break;
     }
    }
   }
  } else Window=IsPedestrianCrossingWindow(TimeSeconds) || !IsControlledCrosswalk(Controller,Middle);
 }
 // Request the part the walker will actually reach in the next few seconds.
 // A stopped vehicle at the far curb cannot reserve every intervening lane.
 const FVector WalkFrom=Crossing?Start:Curb;
 const FVector CrossingDelta=Goal-WalkFrom;
 const FVector Look=WalkFrom+CrossingDelta.GetSafeNormal2D()*FMath::Min(470.,CrossingDelta.Size2D());
 static const bool ContinueCrossing=FParse::Param(FCommandLine::Get(),TEXT("BogotaCrossingContinuity"));
 static const bool ReserveNorthernCrosswalk=FParse::Param(FCommandLine::Get(),TEXT("BogotaNorthCrosswalkClearance"));
 static const bool InspectNorthwestBeforeEntering=FParse::Param(FCommandLine::Get(),TEXT("BogotaNorthwestCrosswalkStorage")) ||
  FParse::Param(FCommandLine::Get(),TEXT("BogotaNorthwestPedestrianCorridor"));
 static const bool InspectUpperAvenueBeforeEntering=FParse::Param(FCommandLine::Get(),TEXT("BogotaUpperAvenueCrosswalk"));
 static const bool InspectCentralBeforeEntering=FParse::Param(FCommandLine::Get(),TEXT("BogotaCentralCrosswalkCorridor"));
 static const bool InspectBusJunctionCrosswalks=FParse::Param(FCommandLine::Get(),TEXT("BogotaKeepBusJunctionCrosswalksClear"));
 static const bool InspectWestTransitCrosswalk=FParse::Param(FCommandLine::Get(),TEXT("BogotaKeepWestTransitCrosswalkClear"));
 // Check the entire crossing before leaving the curb at the shared bus and
 // feeder approaches where the first lane can be clear while the exit is blocked.
 static const FVector SharedCrossings[]={
  {7903.,31650.,0.},{8680.,-44447.,0.},{15646.,-47026.,0.},
  {20403.,-26296.,0.},{3050.,-36943.,0.},{24395.,-46217.,0.},
  {10252.,-49360.,0.},{32535.,-40100.,0.}
 };
 const bool SharedApproach=Algo::FindByPredicate(SharedCrossings,[&](const FVector& Center){
  return FVector::DistSquaredXY(Middle,Center)<FMath::Square(270.);
 })!=nullptr;
 // At the northeast bus bend and the southern feeder, a long vehicle
 // can cover the exit even with a clear first lane. Check the whole path.
 const bool CheckExit=FVector::DistSquaredXY(Middle,FVector(8700.,28300.,0.))<FMath::Square(750.) ||
  FVector::DistSquaredXY(Middle,FVector(17310.,-51740.,0.))<FMath::Square(650.);
 const bool ProtectFullCrosswalk=SharedApproach || CheckExit || (ReserveNorthernCrosswalk &&
  FVector::DistSquaredXY(Middle,FVector(-4500.,43045.,0.))<FMath::Square(800.)) ||
  (InspectNorthwestBeforeEntering && FVector::DistSquaredXY(Middle,NorthwestCrosswalk)<FMath::Square(800.)) ||
  (InspectUpperAvenueBeforeEntering && FVector::DistSquaredXY(Middle,UpperAvenueCrosswalk)<FMath::Square(800.)) ||
  (InspectCentralBeforeEntering && FVector::DistSquaredXY(Middle,CentralAvenueCrosswalk)<FMath::Square(800.)) ||
  (InspectBusJunctionCrosswalks &&
   (FVector::DistSquaredXY(Middle,NorthStationCrosswalk)<FMath::Square(750.) ||
    FVector::DistSquaredXY(Middle,EastJunctionCrosswalk)<FMath::Square(650.))) ||
  (InspectWestTransitCrosswalk && FVector::DistSquaredXY(Middle,WestTransitCrosswalk)<FMath::Square(600.));
 bool Clear=true;
 AActor* Blocker=nullptr;
 FVector Direction=Delta.GetSafeNormal2D();
 if(CrossingLeg&&Window&&Controller) {
  auto* Manager=Controller;
  if(IsValid(Manager)) {
   if(auto* VehiclesProperty=FindFProperty<FArrayProperty>(Manager->GetClass(),TEXT("Vehicles"))) {
    static TWeakObjectPtr<AActor> CachedManager;static uint64 CachedFrame=MAX_uint64;static TArray<AActor*> Vehicles;
    if(CachedFrame!=GFrameCounter || CachedManager.Get()!=Manager) {
     CachedFrame=GFrameCounter;CachedManager=Manager;Vehicles.Reset();
     FScriptArrayHelper Array(VehiclesProperty,VehiclesProperty->ContainerPtrToValuePtr<void>(Manager));
     auto* Inner=CastField<FObjectPropertyBase>(VehiclesProperty->Inner);
     if(Inner)for(int32 I=0;I<Array.Num();++I)if(auto* Vehicle=Cast<AActor>(Inner->GetObjectPropertyValue(Array.GetRawPtr(I)))){if(IsValid(Vehicle))Vehicles.Add(Vehicle);}
    }
    const double ProbeLength=FMath::Min(155.,Delta.Size2D());
    const FVector Step=ProtectFullCrosswalk && !Crossing?Goal:Start+Direction*ProbeLength;
    Clear=WalkCorridorClear(Vehicles,Start,Step,ContinueCrossing && Crossing,ContinueCrossing,&Blocker);
    if(SharedApproach && Crossing && Clear && FVector::DistSquaredXY(Start,Curb)<FMath::Square(100.) &&
       Character->GetVelocity().SizeSquared2D()<FMath::Square(10.)) {
     // Adjacent walkers can pin each other against the raised curb. Pick a
     // free side within the crossing, retaining vehicle priority checks.
     const FVector Side(-Direction.Y,Direction.X,0.);
     FCollisionQueryParams Query(SCENE_QUERY_STAT(BogotaCurbExit),false,Character);
     const auto* Capsule=Character->GetCapsuleComponent();
     const auto Shape=FCollisionShape::MakeCapsule(Capsule->GetScaledCapsuleRadius(),
       Capsule->GetScaledCapsuleHalfHeight()-5.f);
     const auto Blocked=[&](const FVector& To) {
      return Character->GetWorld()->SweepTestByChannel(Start,To,FQuat::Identity,ECC_Pawn,Shape,Query);
     };
     if(Blocked(Start+Direction*85.)) {
      for(double Sign:{1.,-1.}) {
       const FVector Candidate=Start+Side*(Sign*75.)+Direction*35.;
       if(FMath::Abs((Candidate-Curb).Dot(Side))>120. || Blocked(Candidate) ||
          !WalkCorridorClear(Vehicles,Start,Candidate,true,true))continue;
       Direction=(Candidate-Start).GetSafeNormal2D();
       break;
      }
     }
    }
    if(!Clear && ContinueCrossing && Crossing && IsValid(Blocker) && D(Fields(Blocker).Speed,Blocker)<5.) {
     const FVector Axis=(Goal-Curb).GetSafeNormal2D();
     const FVector Side(-Axis.Y,Axis.X,0.);
     for(double Angle:{22.,-22.,43.,-43.,65.,-65.}) {
      const FVector Detour=Direction.RotateAngleAxis(Angle,FVector::UpVector);
      const FVector Candidate=Start+Detour*ProbeLength;
      if(FMath::Abs((Candidate-Curb).Dot(Side))>135.)continue;
      if(!WalkCorridorClear(Vehicles,Start,Candidate,true,true))continue;
      Direction=Detour;
      Clear=true;
      break;
     }
    }
   }
  }
 }
 const bool MayAdvance = !CrossingLeg || (Window && Clear);
 if(AuditCrossings) {
  struct FWait {double Since, Next;};
  static TWeakObjectPtr<UWorld> WaitWorld;
  static TMap<TWeakObjectPtr<AActor>,FWait> Waits;
  if(WaitWorld.Get()!=Character->GetWorld()) {WaitWorld=Character->GetWorld();Waits.Reset();}
  const double Now=Character->GetWorld()->GetTimeSeconds();
  if(CrossingLeg && !MayAdvance) {
   auto& Wait=Waits.FindOrAdd(Character,{Now,Now+(Crossing?10.:85.)});
   if(Now>=Wait.Next) {
    UE_LOG(LogTemp,Display,TEXT("CrosswalkWait t=%.1f person=%s seconds=%.1f entered=%d signal=%d blocker=%s pos=%s goal=%s"),
     Now,*Character->GetName(),Now-Wait.Since,Crossing,Window,*GetNameSafe(Blocker),*Start.ToString(),*Goal.ToString());
    Wait.Next=Now+20.;
   }
  } else Waits.Remove(Character);
 }
 if(TraceThisCrossing) {
  static TMap<TWeakObjectPtr<AActor>,double> NextTrace;
  const double Now=Character->GetWorld()->GetTimeSeconds();
  if(Now>=NextTrace.FindRef(Character)) {
   NextTrace.Add(Character,Now+3.);
   UE_LOG(LogTemp,Display,TEXT("CrossingTrace t=%.1f person=%s open=%d clear=%d speed=%.1f x=%.0f y=%.0f target=%.0f,%.0f look=%.0f,%.0f"),
    Now,*Character->GetName(),Window,Clear,Character->GetVelocity().Size2D(),Start.X,Start.Y,Goal.X,Goal.Y,Look.X,Look.Y);
   if(TracePerson)
    UE_LOG(LogTemp,Display,TEXT("CrossingDecision t=%.1f person=%s entered=%d gate=%d phase=%.1f blocker=%s"),
     Now,*Character->GetName(),Crossing,ClosingGate,ClosingPhase,*GetNameSafe(Blocker));
  }
 }
 // A person who is still on the curb cannot hold the vehicle that is
 // preventing the crossing. A person already in the road keeps priority.
 if(CrossingLeg && (Crossing || MayAdvance)) {
  FVector RequestedEnd=Look;
  if(ProtectFullCrosswalk)RequestedEnd=Goal;
  else if(ContinueCrossing && Crossing && Clear)RequestedEnd=Start+Direction*FMath::Min(470.,Delta.Size2D());
  WalkRequests.Add(Character,{WalkFrom,RequestedEnd,Character->GetWorld()->GetTimeSeconds(),Curb,Goal});
 }
 else WalkRequests.Remove(Character);
 if(F->Permission)F->Permission->SetPropertyValue_InContainer(Character,MayAdvance);
 if(MayAdvance) {
  F->Crossing->SetPropertyValue_InContainer(Character,Crossing||CrossingLeg);
  if(!CrossingLeg) {
   Direction=WalkDirection(Character,Start,Goal,Index);
   // Cancel residual momentum at sharp sidewalk turns before it carries a capsule off the curb.
   auto* Movement=Character->GetCharacterMovement();
   if(Movement && Movement->IsMovingOnGround() && Movement->Velocity.SizeSquared2D()>FMath::Square(50.) &&
      Movement->Velocity.GetSafeNormal2D().Dot(Direction)<.65 &&
      VisibleFootSurface(Character,Start+Movement->Velocity*.18)==EFootSurface::Road)
    Movement->StopMovementImmediately();
  }
  Character->AddMovementInput(Direction,1.,true);
 }
}
