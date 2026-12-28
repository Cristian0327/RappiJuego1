// Included in BogotaLaneLibrary's traffic namespace, after the lane and platform helpers.
void UpdateNightService(AActor* Bus) {
 struct FNightService {
  TWeakObjectPtr<UWorld> World;
  TWeakObjectPtr<AActor> Clock;
  TWeakObjectPtr<AActor> SelectedBus;
  TWeakObjectPtr<USkinnedAsset> Original;
  TWeakObjectPtr<ACameraActor> Camera;
  double PhotoTime=0.;
  double NextCheck=0.;
  int32 CheckedDay=INDEX_NONE;
  int32 LastAppearance=-100;
  double StartHour=3.;
  bool Active=false;
  FRandomStream Random;
 };
 static FNightService Service;
 UWorld* World=Bus->GetWorld();
 if(Service.World.Get()!=World) {
  Service=FNightService{};
  Service.World=World;
  Service.Random.GenerateNewSeed();
 }
 if(Service.SelectedBus.IsValid() && Service.SelectedBus.Get()!=Bus)return;
 const double Now=World->GetTimeSeconds();
 if(Now<Service.NextCheck)return;
 Service.NextCheck=Now+.25;
 if(!Service.Clock.IsValid()) {
  for(TActorIterator<AActor> It(World);It;++It) {
   if(It->GetClass()->GetFName()==TEXT("BP_WorldState_C")) {
    Service.Clock=*It;
    break;
   }
  }
 }
 AActor* Clock=Service.Clock.Get();
 if(!Clock)return;
 const auto* HourField=FindFProperty<FNumericProperty>(Clock->GetClass(),TEXT("Hour"));
 const auto* DayField=FindFProperty<FIntProperty>(Clock->GetClass(),TEXT("GameDay"));
 if(!HourField || !HourField->IsFloatingPoint() || !DayField)return;
 double Hour=HourField->GetFloatingPointPropertyValue(HourField->ContainerPtrToValuePtr<void>(Clock));
 int32 Day=DayField->GetPropertyValue_InContainer(Clock);
 static const bool Test=FParse::Param(FCommandLine::Get(),TEXT("BogotaG66Test")) &&
                        FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficQA"));
 if(!Service.SelectedBus.IsValid()) {
  Service.SelectedBus=Bus;
  Service.Active=false;
  UE_LOG(LogTemp,Display,TEXT("G66 clock day=%d hour=%.3f bus=%s"),Day,Hour,*Bus->GetName());
 }
 // Exercise dusk, the draw, dawn and the two excluded nights without changing the save.
 if(Test) {
  Day=1+int32(Now/12.);
  Hour=1.8+FMath::Fmod(Now,12.)*.12;
 }
 if(Hour>=2. && Hour<3. && Day!=Service.CheckedDay) {
  Service.CheckedDay=Day;
  const bool Eligible=Day-Service.LastAppearance>=3;
  const bool Scheduled=Eligible && (Test || Service.Random.FRand()<.08f);
  Service.StartHour=Scheduled ? Service.Random.FRandRange(2.05f,2.65f) : 3.;
  UE_LOG(LogTemp,Display,TEXT("G66 draw day=%d eligible=%d scheduled=%d start=%.4f test=%d"),
   Day,Eligible,Scheduled,Service.StartHour,Test);
 }
 const bool Wanted=Day==Service.CheckedDay && Hour>=Service.StartHour && Hour<3.;
 if(Test && Service.Camera.IsValid() && Wanted) {
  const FVector Center=Bus->GetActorLocation()+FVector(0.,0.,160.);
  const FVector View=Center+Bus->GetActorRightVector()*1300.+Bus->GetActorForwardVector()*900.+FVector(0.,0.,700.);
  Service.Camera->SetActorLocationAndRotation(View,(Center-View).Rotation());
  if(Service.PhotoTime>0. && Now>=Service.PhotoTime) {
   FString Directory;
   if(FParse::Value(FCommandLine::Get(),TEXT("TrafficPhotoDir="),Directory))
    FScreenshotRequest::RequestScreenshot(Directory/FString::Printf(TEXT("G66-%d.png"),Day),true,false);
   Service.PhotoTime=0.;
  }
 }
 if(Wanted==Service.Active)return;
 // Select at departure time. The first bus to tick at map load can still
 // be waiting behind a queue hours later. Stay with one bus until dawn.
 if(Wanted && StreetManager.IsValid() && StreetManager->GetWorld()==World) {
  const auto* Cars=TrafficArray<TObjectPtr<AActor>>(StreetManager.Get(),TEXT("Vehicles"));
  const auto& Vehicle=Fields(Bus);
  double BestSpeed=D(Vehicle.Speed,Bus);
  if(Cars)for(AActor* Candidate:*Cars) {
   if(!IsValid(Candidate) || Candidate->GetClass()!=Bus->GetClass() ||
      Vehicle.Player->GetPropertyValue_InContainer(Candidate) ||
      Vehicle.Parked->GetPropertyValue_InContainer(Candidate))continue;
   const double Speed=D(Vehicle.Speed,Candidate);
   if(Speed>BestSpeed) {
    Bus=Candidate;
    BestSpeed=Speed;
   }
  }
  Service.SelectedBus=Bus;
  UE_LOG(LogTemp,Display,TEXT("G66 departure day=%d bus=%s speed=%.1f"),Day,*Bus->GetName(),BestSpeed);
 }
 const auto* BodyField=FindFProperty<FObjectPropertyBase>(Bus->GetClass(),TEXT("Body"));
 auto* Body=BodyField ? Cast<USkinnedMeshComponent>(BodyField->GetObjectPropertyValue_InContainer(Bus)) : nullptr;
 if(!Body || !Body->GetSkinnedAsset())return;
 if(Wanted)Service.Original=Body->GetSkinnedAsset();
 USkinnedAsset* Model=Wanted ? LoadObject<USkeletalMesh>(nullptr,
  TEXT("/Game/Traffic/Detailed/SK_TransMilenioG66.SK_TransMilenioG66")) : Service.Original.Get();
 if(!Model)return;
 Body->SetSkinnedAssetAndUpdate(Model,true);
 if(Body->GetSkinnedAsset()!=Model)return;
 if(Test && FParse::Param(FCommandLine::Get(),TEXT("BogotaG66Photo"))) {
  if(auto* PC=UGameplayStatics::GetPlayerController(World,0)) {
   if(Wanted) {
    Service.Camera=World->SpawnActor<ACameraActor>();
    if(Service.Camera.IsValid())PC->SetViewTarget(Service.Camera.Get());
    Service.PhotoTime=Now+1.25;
   } else if(Service.Camera.IsValid()) {
    PC->SetViewTarget(PC->GetPawn());
    Service.Camera->Destroy();
   }
  }
 }
 Service.Active=Wanted;
 if(Wanted)Service.LastAppearance=Day;
 UE_LOG(LogTemp,Display,TEXT("G66 change day=%d hour=%.4f active=%d bus=%s model=%s"),
  Day,Hour,Wanted,*Bus->GetName(),*Model->GetName());
}

// The authored fleet is proportional to route length. Preserve these proportions
// when streets split or rejoin instead of letting short loops absorb the avenue.
TArray<int32> FleetTargets;
void PopulateNeighborhoodTraffic(AActor* Manager) {
 FleetTargets.Reset();
 auto* Cars=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Vehicles"));
 auto* Lanes=TrafficArray<TObjectPtr<AActor>>(Manager,TEXT("Lanes"));
 auto* Groups=TrafficArray<int32>(Manager,TEXT("LaneIndices"));
 auto* Models=TrafficArray<int32>(Manager,TEXT("ModelIndices"));
 auto* Leaders=TrafficArray<int32>(Manager,TEXT("LeaderIndices"));
 auto* Paints=TrafficArray<int32>(Manager,TEXT("PaintIndices"));
 auto* Starts=TrafficArray<double>(Manager,TEXT("InitialDistances"));
 if(!Cars || !Lanes || !Groups || !Models || !Leaders || !Paints || !Starts)return;
 const int32 Original=Cars->Num();
 UE_LOG(LogTemp,Display,TEXT("Neighborhood fleet cars=%d groups=%d models=%d leaders=%d paints=%d starts=%d"),
  Original,Groups->Num(),Models->Num(),Leaders->Num(),Paints->Num(),Starts->Num());
 if(Groups->Num()!=Original)return;
 constexpr auto Space=ESplineCoordinateSpace::World;
 UWorld* World=Manager->GetWorld();
 const auto* Player=UGameplayStatics::GetPlayerPawn(Manager,0);
 for(int32 Group=0;Group<Lanes->Num();++Group) {
  AActor* Lane=(*Lanes)[Group];
  if(!IsValid(Lane) || Group==6)continue;
  static const bool LocalOnly=FParse::Param(FCommandLine::Get(),TEXT("BogotaLocalFleet"));
  if(LocalOnly && (Group<13 || Group>24))continue;
  auto* Route=Lane->FindComponentByClass<USplineComponent>();
  if(!Route || Route->GetSplineLength()<5000.)continue;
  int32 TemplateIndex=INDEX_NONE;
  for(int32 I=0;I<Original;++I) {
   if((*Groups)[I]==Group && IsValid((*Cars)[I]) && (*Cars)[I]->GetName().Contains(TEXT("Private"))) {
    TemplateIndex=I;
    break;
   }
  }
  if(TemplateIndex==INDEX_NONE)continue;
  AActor* Example=(*Cars)[TemplateIndex];
  auto* Initialize=Example->FindFunction(TEXT("InitializeRoute"));
  if(!Initialize)continue;
  const double Length=Route->GetSplineLength();
  for(int32 Attempt=0;Attempt<32;++Attempt) {
   const double At=Length*FMath::Fmod(.17*Group+.61803399*(Attempt+1),1.);
   bool Reserved=false;
   PlatformGap(Lane,At,Length,Reserved);
   if(Reserved || !MergeStretch(Lane,Route,At))continue;
   const FVector Position=Route->GetLocationAtDistanceAlongSpline(At,Space);
   if(Player && FVector::DistSquaredXY(Position,Player->GetActorLocation())<FMath::Square(3500.))continue;
   bool Clear=true;
   for(AActor* Other:*Cars)if(IsValid(Other)) {
    auto& Body=Fields(Other);
    if(!Body.Valid() || FVector::DistSquaredXY(V(Body.Next,Other),Position)<FMath::Square(1550.+D(Body.HalfLength,Other))) {
     Clear=false;
     break;
    }
   }
   if(!Clear || World->OverlapAnyTestByObjectType(Position+FVector(0.,0.,95.),FQuat::Identity,
      FCollisionObjectQueryParams(ECC_Pawn),FCollisionShape::MakeSphere(380.)))continue;
   const FRotator Facing=Route->GetDirectionAtDistanceAlongSpline(At,Space).Rotation();
   FActorSpawnParameters Params;
   Params.SpawnCollisionHandlingOverride=ESpawnActorCollisionHandlingMethod::DontSpawnIfColliding;
   AActor* Car=World->SpawnActor<AActor>(Example->GetClass(),Position,Facing,Params);
   if(!Car)continue;
   struct FRouteArgs { AActor* Route; double AtDistance; } Args{Lane,At};
   Car->ProcessEvent(Initialize,&Args);
   int32 Paint=Group+Original;
   if(auto* Apply=Car->FindFunction(TEXT("ApplyPaintIndex")))Car->ProcessEvent(Apply,&Paint);
   const int32 Index=Cars->Add(Car);
   Groups->Add(Group);
   if(Models->Num()==Index)Models->Add(int32((*Models)[TemplateIndex]));
   if(Leaders->Num()==Index)Leaders->Add(TemplateIndex);
   if(Paints->Num()==Index)Paints->Add(Paint);
   if(Starts->Num()==Index)Starts->Add(At);
   if(auto* Assign=Car->FindFunction(TEXT("AssignLeader")))Car->ProcessEvent(Assign,&Example);
   UE_LOG(LogTemp,Display,TEXT("Neighborhood car=%s lane=%d at=%.0f"),*Car->GetName(),Group,At);
   break;
  }
 }
 FleetTargets.Init(0,Lanes->Num());
 for(int32 Group:*Groups)if(FleetTargets.IsValidIndex(Group))++FleetTargets[Group];
}
