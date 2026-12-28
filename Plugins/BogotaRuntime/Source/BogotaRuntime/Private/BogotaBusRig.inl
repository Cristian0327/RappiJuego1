// Final visual pose, after the Blueprint has interpolated the actor for this frame.
// The traffic manager still owns the route, speed, stops and vehicle envelope.
namespace BusRig {
const FName BoneNames[]={TEXT("root"),TEXT("articulation"),TEXT("wheel_0_L"),TEXT("wheel_0_R"),
                         TEXT("wheel_1_L"),TEXT("wheel_1_R"),TEXT("wheel_2_L"),TEXT("wheel_2_R")};
constexpr double JointLimit=33.; // 75 cm gap between the two 248 cm wide boxes
struct FPose {
 TWeakObjectPtr<USkinnedAsset> Asset;
 TWeakObjectPtr<UInstancedStaticMeshComponent> Ribs;
 double LastBend=1000.,LastNose=1000.;
 FTransform Bind[8];
 FVector Forward,Side,Hitch,Origin,LastWheel[6];
 double Spin[6]={};
 double Front=0.,Rear=0.,Curvature=0.;
 bool Initialized=false;

 FVector Axle(int32 I) const {return (Bind[2+2*I].GetLocation()+Bind[3+2*I].GetLocation())*.5;}
 bool ReadBind(UPoseableMeshComponent* Body) {
  auto* Mesh=Body->GetSkinnedAsset();
  if(!Mesh)return false;
  if(Asset.Get()==Mesh)return true;
  const auto& Skeleton=Mesh->GetRefSkeleton();
  const auto& Ref=Skeleton.GetRefBonePose();
  for(int32 I=0;I<8;++I) {
   int32 At=Skeleton.FindBoneIndex(BoneNames[I]);
   if(!Ref.IsValidIndex(At))return false;
   Bind[I]=Ref[At];
   while((At=Skeleton.GetParentIndex(At))!=INDEX_NONE)Bind[I]*=Ref[At];
  }
  Forward=(Axle(0)-Axle(1)).GetSafeNormal2D();
  Side=FVector::CrossProduct(FVector::UpVector,Forward);
  if(Forward.IsNearlyZero() || (Bind[1].GetLocation()-Axle(2)).Dot(Forward)<1.)return false;
  // A color change uses the same skeleton. Keep the rolling and hinge history.
  Asset=Mesh;
  return true;
 }
};

// The skinned rubber web closes the gap. The ribs span its two end frames,
// so the outer edges fan out and the inner edges stack on tight corners.
void Bellows(AActor* Bus,UPoseableMeshComponent* Body,FPose& Pose,double NoseAngle,double Bend,bool Audit) {
 if(IsRunningDedicatedServer())return;
 auto* Ribs=Pose.Ribs.Get();
 if(!Ribs) {
  static const FName Name(TEXT("TransMilenioBellows"));
  Ribs=FindObject<UInstancedStaticMeshComponent>(Bus,TEXT("TransMilenioBellows"));
  if(!Ribs) {
   static TWeakObjectPtr<UStaticMesh> Cube;
   static bool Missing=false;
   if(Missing)return;
   if(!Cube.IsValid())Cube=LoadObject<UStaticMesh>(nullptr,TEXT("/Engine/BasicShapes/Cube.Cube"));
   if(!Cube.IsValid()){Missing=true;return;}
   Ribs=NewObject<UInstancedStaticMeshComponent>(Bus,Name,RF_Transient);
   Ribs->SetupAttachment(Body);
   Ribs->SetMobility(EComponentMobility::Movable);
   Ribs->SetStaticMesh(Cube.Get());
   Ribs->SetCollisionEnabled(ECollisionEnabled::NoCollision);
   Ribs->SetCanEverAffectNavigation(false);
   Ribs->SetGenerateOverlapEvents(false);
   Ribs->SetCastShadow(false);
   if(auto* Rubber=LoadObject<UMaterialInterface>(nullptr,TEXT("/Game/World/M_ColorMasterRuntime.M_ColorMasterRuntime")))Ribs->SetMaterial(0,Rubber);
   if(auto* Material=Ribs->CreateDynamicMaterialInstance(0))
    Material->SetVectorParameterValue(TEXT("Color"),FLinearColor(.08f,.095f,.105f));
   Ribs->RegisterComponent();
   if(Audit)UE_LOG(LogTemp,Display,TEXT("BusRig bellows actor=%s material=%s"),*Bus->GetName(),*GetNameSafe(Ribs->GetMaterial(0)));
  }
  Pose.Ribs=Ribs;
 }
 if(FMath::Abs(Pose.LastBend-Bend)<.04 && FMath::Abs(Pose.LastNose-NoseAngle)<.04)return;
 Pose.LastBend=Bend;Pose.LastNose=NoseAngle;
 const FQuat Front(FVector::UpVector,FMath::DegreesToRadians(NoseAngle));
 const FQuat Rear(FVector::UpVector,FMath::DegreesToRadians(NoseAngle+Bend));
 const FVector Pivot=Front.RotateVector(Pose.Bind[1].GetLocation());
 const FVector A=Pivot+Front.RotateVector(Pose.Forward)*36.;
 const FVector B=Pivot-Rear.RotateVector(Pose.Forward)*36.;
 const FVector LeftA=A-Front.RotateVector(Pose.Side)*128.,LeftB=B-Rear.RotateVector(Pose.Side)*128.;
 const FVector RightA=A+Front.RotateVector(Pose.Side)*128.,RightB=B+Rear.RotateVector(Pose.Side)*128.;
 const FVector Up=FVector::UpVector;
 TArray<FTransform> Pieces;
 Pieces.Reserve(33);
 for(int32 I=1;I<12;++I) {
  const double T=I/12.;
  FVector L=FMath::Lerp(LeftA,LeftB,T),R=FMath::Lerp(RightA,RightB,T);
  L.Z=R.Z=174.;
  const FQuat Frame=FQuat::FindBetweenNormals(FVector::RightVector,(R-L).GetSafeNormal2D());
  Pieces.Emplace(Frame,L,FVector(.036,.048,2.59));
  Pieces.Emplace(Frame,R,FVector(.036,.048,2.59));
  Pieces.Emplace(Frame,(L+R)*.5+Up*129.,FVector(.036,(FVector::DistXY(R,L)+4.)*.01,.039));
 }
 if(Ribs->GetInstanceCount()!=Pieces.Num()) {
  Ribs->ClearInstances();
  Ribs->AddInstances(Pieces,false,false,false);
 } else Ribs->BatchUpdateInstancesTransforms(0,Pieces,false,true,true);
}

FQuat Yaw(double Degrees) {return FQuat(FVector::UpVector,FMath::DegreesToRadians(Degrees));}
double Delta(double From,double To) {return FMath::FindDeltaAngleDegrees(From,To);}
FTransform Rotate(const FTransform& Rest,const FQuat& Q,const FVector& Pivot) {
 return FTransform(Q*Rest.GetRotation(),Pivot+Q.RotateVector(Rest.GetLocation()-Pivot),Rest.GetScale3D());
}

// Measure the direction across the wheelbase, including both sides of a spline seam.
// Never use a nearest-point lookup here: the bus spline visits some streets twice.
double TargetYaw(AActor* Bus,double Raw,double Base,double RearReach,double* InitialRear=nullptr) {
 const auto& Car=Fields(Bus);
 if(!Car.Valid() || Car.Player->GetPropertyValue_InContainer(Bus) || Car.Parked->GetPropertyValue_InContainer(Bus))return Raw;
 const auto* LaneField=FindFProperty<FObjectPropertyBase>(Bus->GetClass(),TEXT("Lane"));
 const auto* Distance=FindFProperty<FDoubleProperty>(Bus->GetClass(),TEXT("Distance"));
 auto* Lane=LaneField?Cast<AActor>(LaneField->GetObjectPropertyValue_InContainer(Bus)):nullptr;
 auto* Path=IsValid(Lane)?Lane->FindComponentByClass<USplineComponent>():nullptr;
 if(!Path || !Distance || Path->GetSplineLength()<Base*2.)return Raw;
 const FVector ToNext=V(Car.Next,Bus)-Bus->GetActorLocation();
 if(ToNext.SizeSquared2D()>FMath::Square(350.))return Raw;
 const double Arc=Distance->GetPropertyValue_InContainer(Bus)-ToNext.Dot(Bus->GetActorForwardVector());
 const double Length=Path->GetSplineLength();
 auto Sample=[&](double Offset) {
  return Path->GetLocationAtDistanceAlongSpline(FMath::Fmod(Arc+Length+Offset,Length),ESplineCoordinateSpace::World);
 };
 const FVector Chord=Sample(.52*Base)-Sample(-.48*Base);
 if(Chord.SizeSquared2D()<FMath::Square(.5*Base))return Raw;
 // When a distant bus first becomes visible halfway through a turn, seed
 // its trailer from the stretch immediately behind it, not from a stale pose.
 if(InitialRear) {
  const FVector Behind=Sample(0.)-Sample(-2.*RearReach);
  if(Behind.SizeSquared2D()>FMath::Square(RearReach)) *InitialRear=Behind.Rotation().Yaw;
 }
 return Raw+FMath::Clamp(Delta(Raw,Chord.Rotation().Yaw),-22.,22.);
}

void Drive(AActor* Bus,UPoseableMeshComponent* Body,FPose& Pose,double Dt,bool Audit,bool Original) {
 if(!Pose.ReadBind(Body))return;
 const FTransform World=Body->GetComponentTransform();
 const double Scale=World.TransformVector(Pose.Forward).Size();
 const double Length=(Pose.Bind[1].GetLocation()-Pose.Axle(2)).Dot(Pose.Forward)*Scale;
 const double Base=FVector::DistXY(Pose.Axle(0),Pose.Axle(1))*Scale;
 if(Length<1. || Base<1.)return;
 const double Raw=World.TransformVector(Pose.Forward).Rotation().Yaw;
 const FVector Origin=World.GetLocation();
 const FVector Travel=Pose.Initialized?Origin-Pose.Origin:FVector::ZeroVector;
 const double Moved=Travel.Size2D();
 const double Reach=Length-Pose.Bind[1].GetLocation().Dot(Pose.Forward)*Scale;
 const bool Reset=!Pose.Initialized || Moved>FMath::Max(350.,Dt*3000.) || Dt>.5;
 if(Reset) {
  Pose.Rear=Raw;Pose.Front=TargetYaw(Bus,Raw,Base,Reach,&Pose.Rear);Pose.Curvature=0.;
  if(Audit)UE_LOG(LogTemp,Display,TEXT("BusRig init actor=%s mesh=%s base=%.1f length=%.1f actorYaw=%.2f raw=%.2f scale=%.3f hitch=%s front=%s drive=%s rear=%s"),
   *Bus->GetName(),*Body->GetSkinnedAsset()->GetName(),Base,Length,Bus->GetActorRotation().Yaw,Raw,Scale,
   *Pose.Bind[1].GetLocation().ToString(),*Pose.Axle(0).ToString(),*Pose.Axle(1).ToString(),*Pose.Axle(2).ToString());
 }
 const double PreviousFront=Pose.Front;
 if(!Reset && Moved>.001) {
  const double Target=TargetYaw(Bus,Raw,Base,Reach);
  const double Limit=FMath::Min(55.*Dt, FMath::RadiansToDegrees(Moved/(Base*.83)));
  Pose.Front=FMath::UnwindDegrees(Pose.Front+FMath::Clamp(Delta(Pose.Front,Target),-Limit,Limit));
  const double Signed=Travel.Dot(Bus->GetActorForwardVector())<0.?-Moved:Moved;
  const double Curve=FMath::DegreesToRadians(Delta(PreviousFront,Pose.Front))/Signed;
  Pose.Curvature+=(Curve-Pose.Curvature)*(1.-FMath::Exp(-Moved/100.));
 }
 const FQuat Nose=Yaw(Delta(Raw,Pose.Front));
 const FVector Joint=Pose.Bind[1].GetLocation();
 const FVector Hitch=World.TransformPosition(Nose.RotateVector(Joint));
 if(!Reset) {
  // Midpoint no-slip integration. The unsteered rear axle can roll along its
  // heading, but cannot move sideways. Subdivide large low-FPS movements.
  const FVector Motion=Hitch-Pose.Hitch;
  const int32 N=FMath::Clamp(FMath::CeilToInt(Motion.Size2D()/25.),1,48);
  const FVector Step=Motion/double(N);
  for(int32 I=0;I<N;++I) {
   const FVector Local=Yaw(Pose.Rear).UnrotateVector(Step);
   Pose.Rear+=FMath::RadiansToDegrees(2.*FMath::Atan2(Local.Y,2.*Length+Local.X));
  }
 }
 double Bend=FMath::Clamp(Delta(Pose.Front,Pose.Rear),-JointLimit,JointLimit);
 Pose.Rear=FMath::UnwindDegrees(Pose.Front+Bend);
 const FQuat JointRotation=Yaw(Bend);
 if(!Original) {
  Body->SetBoneTransformByName(BoneNames[0],Rotate(Pose.Bind[0],Nose,FVector::ZeroVector),EBoneSpaces::ComponentSpace);
  Body->SetBoneTransformByName(BoneNames[1],Rotate(Rotate(Pose.Bind[1],JointRotation,Joint),Nose,FVector::ZeroVector),EBoneSpaces::ComponentSpace);
  const auto* RadiusField=FindFProperty<FDoubleProperty>(Bus->GetClass(),TEXT("WheelRadius"));
  const double Radius=FMath::Max(1.,RadiusField?RadiusField->GetPropertyValue_InContainer(Bus):49.);
  for(int32 I=0;I<6;++I) {
   const auto& Rest=Pose.Bind[2+I];
   const double Offset=Rest.GetLocation().Dot(Pose.Side)*Scale;
   const double Steer=I<2?FMath::Clamp(FMath::RadiansToDegrees(FMath::Atan2(Base*Pose.Curvature,1.-Offset*Pose.Curvature)),-41.,41.):0.;
   FTransform Wheel=I>=4?Rotate(Rest,JointRotation,Joint):Rest;
   Wheel=Rotate(Wheel,Nose,FVector::ZeroVector);
   const FVector Point=World.TransformPosition(Wheel.GetLocation());
   const FVector Rolling=Yaw((I>=4?Pose.Rear:Pose.Front)+Steer).GetForwardVector();
   if(!Reset)Pose.Spin[I]=FMath::UnwindRadians(Pose.Spin[I]+(Point-Pose.LastWheel[I]).Dot(Rolling)/Radius);
   Pose.LastWheel[I]=Point;
   Wheel.SetRotation(Yaw(Steer)*Wheel.GetRotation()*FQuat(Rest.GetRotation().UnrotateVector(Pose.Side),Pose.Spin[I]));
   Body->SetBoneTransformByName(BoneNames[2+I],Wheel,EBoneSpaces::ComponentSpace);
  }
  Body->RefreshBoneTransforms();
  Bellows(Bus,Body,Pose,Delta(Raw,Pose.Front),Bend,Audit);
  if(FMath::Abs(Bend)>2.) {
   const auto& Car=Fields(Bus);
   if(Car.Valid()) {
    const FVector Direction=Yaw(Pose.Rear).GetForwardVector();
    const double RearLength=D(Car.HalfLength,Bus)+Joint.Dot(Pose.Forward)*Scale;
    FVector Center=Hitch-Direction*(.5*RearLength);
    Center.Z=Origin.Z;
    Tails.Add(Bus,{Origin,Center,Direction,.5*RearLength+28.,D(Car.HalfWidth,Bus)+8.});
   }
  }
 }
 if(Audit) {
  auto Read=[&](int32 I){return Body->GetBoneLocationByName(BoneNames[I],EBoneSpaces::WorldSpace);};
  const FVector ActualRear=(Read(6)+Read(7))*.5;
  const FVector ActualJoint=Read(1);
  const double MeasuredYaw=(ActualJoint-ActualRear).Rotation().Yaw;
  const double ActualFront=(Read(2)-Read(4)).Rotation().Yaw;
  UE_LOG(LogTemp,Display,TEXT("BusRig sample t=%.3f bus=%s mesh=%s moved=%.2f front=%.3f rear=%.3f bend=%.3f error=%.3f reset=%d"),
   Bus->GetWorld()->GetTimeSeconds(),*Bus->GetName(),*Body->GetSkinnedAsset()->GetName(),Moved,ActualFront,MeasuredYaw,
   Delta(ActualFront,MeasuredYaw),FMath::Abs(FVector::DistXY(ActualJoint,ActualRear)-Length),Reset);
  static const bool Photos=FParse::Param(FCommandLine::Get(),TEXT("BogotaBusRigPhotos"));
  if(Photos && !Original) {
   static TWeakObjectPtr<ACameraActor> Camera;
   static double Next=0.;
   static int32 Count=0;
   UWorld* Scene=Bus->GetWorld();
   const double Now=Scene->GetTimeSeconds();
   if(!Camera.IsValid() || Camera->GetWorld()!=Scene) {
    Camera=Scene->SpawnActor<ACameraActor>();
    Count=0; Next=3.;
   }
   static double ShootAt=0.;
   if(ShootAt>0. && Now>=ShootAt && Count<8) {
    FString Folder;
    if(FParse::Value(FCommandLine::Get(),TEXT("TrafficPhotoDir="),Folder))
     FScreenshotRequest::RequestScreenshot(Folder/FString::Printf(TEXT("Turn-%d.png"),++Count),true,false);
    ShootAt=0.;
   }
   if(Camera.IsValid() && Count<8 && Now>Next && FMath::Abs(Bend)>16.) {
    const FVector Center=ActualJoint+Yaw(Pose.Front).GetForwardVector()*220.+FVector(0.,0.,50.);
    const FVector Eye=Center+Yaw(Pose.Front+Bend*.5).GetRightVector()*(-FMath::Sign(Bend)*1110.)+FVector(0.,0.,1490.);
    Camera->SetActorLocationAndRotation(Eye,(Center-Eye).Rotation());
    if(auto* PC=UGameplayStatics::GetPlayerController(Scene,0))PC->SetViewTarget(Camera.Get());
    ShootAt=Now+.08;
    Next=Now+1.6;
   }
  }
 }
 Pose.Initialized=true;Pose.Hitch=Hitch;Pose.Origin=Origin;
}

void Tick(UWorld* World,ELevelTick TickType,float Dt) {
 if(!World || !World->IsGameWorld() || !World->HasBegunPlay() || Dt<=0.f || TickType==LEVELTICK_PauseTick)return;
 static const bool Audit=FParse::Param(FCommandLine::Get(),TEXT("BogotaBusRigAudit")) && FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA"));
 static const bool Original=Audit && FParse::Param(FCommandLine::Get(),TEXT("BogotaOriginalBusRig"));
 MotoTracking::Tick(World,Dt,Audit);
 static TWeakObjectPtr<UClass> BusClass;
 if(!BusClass.IsValid())BusClass=FindObject<UClass>(nullptr,TEXT("/Game/World/BlueprintWorld/Traffic/BP_Traffic_TransMilenio.BP_Traffic_TransMilenio_C"));
 if(!BusClass.IsValid())return;
 static TMap<TWeakObjectPtr<AActor>,FPose> Poses;
 for(auto It=Poses.CreateIterator();It;++It)if(!It.Key().IsValid())It.RemoveCurrent();
 for(auto It=Tails.CreateIterator();It;++It)if(!It.Key().IsValid() || It.Key()->GetWorld()==World)It.RemoveCurrent();
 for(TActorIterator<AActor> It(World,BusClass.Get());It;++It) {
  AActor* Bus=*It;
  if(Bus->IsHidden()) {Poses.Remove(Bus);continue;}
  auto* Body=Bus->FindComponentByClass<UPoseableMeshComponent>();
  if(IsValid(Body) && Body->RequiredBones.IsValid())Drive(Bus,Body,Poses.FindOrAdd(Bus),Dt,Audit,Original);
 }
}
}
