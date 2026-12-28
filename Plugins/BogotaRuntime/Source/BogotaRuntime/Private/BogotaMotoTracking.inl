// Service actors start on independent paths. Only after NetworkMotorcycles
// attaches them does the traffic vehicle become their physical footprint.
namespace MotoTracking {
constexpr double HalfLength=115., HalfWidth=58.; // 216 cm model, 112 cm capsule diameter + clearance
struct FRider {
 TWeakObjectPtr<AActor> Visual;
 FTransform Rest;
 FVector LastPosition=FVector::ZeroVector;
 double LastYaw=0.,Roll=0.,YawOffset=0.;
 bool Moving=false;
};
static TMap<TWeakObjectPtr<AActor>,FRider> Riders;

bool IsMotorcycle(AActor* Visual) {
 const auto Type=Visual->GetClass()->GetFName();
 if(Type==TEXT("BP_CivilMotorcycle_C") || Type==TEXT("BP_PoliceMotorcycle_C"))return true;
 if(Type!=TEXT("BP_TwoWheelerCitizen_C"))return false;
 const auto* Pedal=FindFProperty<FBoolProperty>(Visual->GetClass(),TEXT("Bicycle"));
 return Pedal && !Pedal->GetPropertyValue_InContainer(Visual);
}

void Track(AActor* Proxy,AActor* Visual,FRider& Rider,double Dt) {
 const double Yaw=Proxy->GetActorRotation().Yaw;
 const FVector Pos=Proxy->GetActorLocation();
 const double Travel=FVector::DistXY(Pos,Rider.LastPosition);
 if(!Rider.Moving || Travel>300. || Dt>.3) {
  Rider.Roll=Rider.YawOffset=0.;
 } else {
  const double Turn=FMath::FindDeltaAngleDegrees(Rider.LastYaw,Yaw);
  const double Lag=FMath::Clamp((Rider.YawOffset-Turn)*FMath::Exp(-Dt*14.),-5.,5.);
  // Bank around the tyre contact patch. Filter transient yaw at spline seams.
  const double Rate=FMath::DegreesToRadians(Turn+Lag-Rider.YawOffset)/Dt;
  const double Speed=FMath::Min(Travel/Dt,1500.);
  const double Target=FMath::Clamp(FMath::RadiansToDegrees(FMath::Atan(Speed*Rate/980.)),-11.,11.);
  Rider.YawOffset=Lag;
  Rider.Roll+=(Target-Rider.Roll)*(1.-FMath::Exp(-Dt*7.));
 }
 Rider.Moving=true;Rider.LastYaw=Yaw;Rider.LastPosition=Pos;
 const FQuat Tilt=FRotator(0.,Rider.YawOffset,Rider.Roll).Quaternion();
 const FVector Up(0.,0.,120.);
 Visual->GetRootComponent()->SetRelativeLocationAndRotation(Rider.Rest.GetLocation()+Tilt.RotateVector(Up)-Up,
  Tilt*Rider.Rest.GetRotation(),false,nullptr,ETeleportType::TeleportPhysics);
}

void Tick(UWorld* World,double Dt,bool Audit) {
 static TWeakObjectPtr<AActor> Signals;
 static TWeakObjectPtr<UWorld> Scene;
 static double NextSearch=0.,NextReport=0.;
 if(Scene.Get()!=World){Scene=World;Signals.Reset();Riders.Reset();NextSearch=NextReport=0.;}
 const double Now=World->GetTimeSeconds();
 if(!Signals.IsValid() && Now>=NextSearch) {
  NextSearch=Now+2.;
  for(TActorIterator<AActor> It(World);It;++It)if(It->GetClass()->GetFName()==TEXT("BP_BogotaServiceSignals_C")){Signals=*It;break;}
 }
 for(auto It=Riders.CreateIterator();It;++It) {
  AActor* Visual=It.Value().Visual.Get();
  if(!It.Key().IsValid() || !Visual || Visual->GetAttachParentActor()!=It.Key().Get())It.RemoveCurrent();
 }
 if(!Signals.IsValid())return;
 auto* Road=TrafficArray<TObjectPtr<AActor>>(Signals.Get(),TEXT("RoadActors"));
 if(!Road)return;
 int32 Visible=0,Resized=0,Rolling=0;
 double MaxRoll=0.;
 for(AActor* Visual:*Road) {
  if(!IsValid(Visual) || !IsMotorcycle(Visual))continue;
  AActor* Proxy=Visual->GetAttachParentActor();
  if(!IsValid(Proxy) || !Visual->GetRootComponent())continue;
  const auto& F=Fields(Proxy);
  if(!F.Valid() || F.Player->GetPropertyValue_InContainer(Proxy))continue;
  auto& Rider=Riders.FindOrAdd(Proxy);
  if(Rider.Visual.Get()!=Visual) {
   Rider=FRider();
   Rider.Visual=Visual;
   Rider.Rest=Visual->GetRootComponent()->GetRelativeTransform();
   if(Audit)UE_LOG(LogTemp,Display,TEXT("MotoTracking bind rider=%s proxy=%s before=%.1fx%.1f after=%.1fx%.1f rest=%s"),
    *Visual->GetName(),*Proxy->GetName(),2.*D(F.HalfLength,Proxy),2.*D(F.HalfWidth,Proxy),2.*HalfLength,2.*HalfWidth,*Rider.Rest.ToString());
  }
  if(D(F.HalfLength,Proxy)!=HalfLength || D(F.HalfWidth,Proxy)!=HalfWidth) {
   F.HalfLength->SetPropertyValue_InContainer(Proxy,HalfLength);
   F.HalfWidth->SetPropertyValue_InContainer(Proxy,HalfWidth);
   ++Resized;
  }
  if(D(F.Speed,Proxy)>10.)++Rolling;
  // The proxy mesh is deliberately disabled. Its actor visibility is the
  // distance cull for the attached motorcycle and rider, including on re-entry.
  if(Visual->IsHidden()!=Proxy->IsHidden())Visual->SetActorHiddenInGame(Proxy->IsHidden());
  if(Proxy->IsHidden()){Rider.Moving=false;continue;}
  Track(Proxy,Visual,Rider,Dt);
  ++Visible;MaxRoll=FMath::Max(MaxRoll,FMath::Abs(Rider.Roll));
  static const bool Photos=FParse::Param(FCommandLine::Get(),TEXT("BogotaMotoPhotos"));
  if(Audit && Photos) {
   static TWeakObjectPtr<ACameraActor> Camera;
   static double Next=10.,Shoot=0.;
   static int32 Count=0;
   if(Shoot>0. && Now>=Shoot) {
    FString Folder;
    if(FParse::Value(FCommandLine::Get(),TEXT("TrafficPhotoDir="),Folder))
     FScreenshotRequest::RequestScreenshot(Folder/FString::Printf(TEXT("Moto-%d.png"),++Count),true,false);
    Shoot=0.;
   }
   if(Count<8 && Now>=Next && (Count<2 || FMath::Abs(Rider.Roll)>3. || D(F.Speed,Proxy)<2.)) {
    if(!Camera.IsValid())Camera=World->SpawnActor<ACameraActor>();
    if(!Camera.IsValid())continue;
    const FVector Center=Visual->GetActorLocation()+Proxy->GetActorForwardVector()*95.;
    const FVector Eye=Center+Proxy->GetActorRightVector()*520.+FVector(0.,0.,340.);
    Camera->SetActorLocationAndRotation(Eye,(Center-Eye).Rotation());
    if(auto* PC=UGameplayStatics::GetPlayerController(World,0))PC->SetViewTarget(Camera.Get());
    Next=Now+4.;Shoot=Now+.08;
   }
  }
 }
 if(Audit && Now>=NextReport) {
  UE_LOG(LogTemp,Display,TEXT("MotoTracking sample t=%.2f count=%d visible=%d moving=%d resized=%d roll=%.2f"),Now,Riders.Num(),Visible,Rolling,Resized,MaxRoll);
  NextReport=Now+.5;
 }
}
}
