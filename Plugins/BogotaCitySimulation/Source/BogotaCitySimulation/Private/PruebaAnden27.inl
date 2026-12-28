// Included only for development builds inside RecorridoLocal.
if(FParse::Param(FCommandLine::Get(),TEXT("PruebaAnden27")) &&
   FParse::Param(FCommandLine::Get(),TEXT("BogotaTrafficPreview"))){
    static int Stage=0;
    static double Start=0.,Landed=0.;
    static int Frames=0;
    static int PitchErrors=0;
    static const int ExitVisit=FParse::Param(FCommandLine::Get(),TEXT("ViajeLargo32"))?6:1;
    static int ReadyVisits=0;
    static bool WasReady=false;
    if(Frames==0){
        Start=FPlatformTime::Seconds();
        UE_LOG(LogTemp,Display,TEXT("Ciudad32 test target=%d"),ExitVisit);
    }
    ++Frames;
    if(InteriorSite>=0 && PC->GetViewTarget()==Rider.Get() &&
       FMath::Abs(PC->PlayerCameraManager->GetCameraRotation().GetNormalized().Pitch)>.05)
        ++PitchErrors;
    auto Snap=[&](int N){
        const FRotator Control=PC->GetControlRotation();
        const FRotator Actual=PC->PlayerCameraManager->GetCameraRotation();
        UE_LOG(LogTemp,Display,TEXT("Cam27 distancia=%.1f ocultos=%d inclinaciones=%d"),FVector::Dist2D(Rider->GetActorLocation(),PC->PlayerCameraManager->GetCameraLocation()),CameraOccluders.Num(),PitchErrors);
        UE_LOG(LogTemp,Display,TEXT("Cam27 n=%d site=%d player=%d yaw=%.2f pitch=%.2f view=%.2f frames=%d elapsed=%.3f"),
            N,InteriorSite,PC->GetViewTarget()==PC->GetPawn(),Control.Yaw,Control.Pitch,Actual.Pitch,Frames,FPlatformTime::Seconds()-Start);
        if(!FParse::Param(FCommandLine::Get(),TEXT("nullrhi")))
            FScreenshotRequest::RequestScreenshot(FPaths::ProjectSavedDir()/FString::Printf(TEXT("Cam27_%d.png"),N),false,false);
    };
    switch(Stage){
    case 0: if(Time>3.){Snap(0);++Stage;}break;
    case 1: if(Time>4.){
        Rider->SetActorLocation(FVector(24760.56,-48774.39,182.15),false,nullptr,ETeleportType::ResetPhysics);
        PC->SetControlRotation(FRotator(0,94.17,0));++Stage;
    }break;
    case 2: if(Time>7.){Snap(1);PC->AddPitchInput(30);PC->AddYawInput(28);++Stage;}break;
    case 3: if(Time>9.){Snap(2);PC->AddPitchInput(-50);PC->AddYawInput(-56);++Stage;}break;
    case 4: if(Time>11.){Snap(3);PC->AddYawInput(28);++Stage;}break;
    case 5: if(Time>20.){Snap(4);++Stage;}break;
    case 6:
        if(Trip.Index>=0){UE_LOG(LogTemp,Error,TEXT("Ciudad28 unintended boarding"));break;}
        if(Rider->ActorHasTag(TEXT("TMReady")) && Time>23.)++Stage;
        break;
    case 7:
        if(Trip.Index>=0){++Stage;break;}
        Rider->AddMovementInput(StationActors[3]->GetActorRightVector());
        break;
    case 8: if(Time>25.){Snap(5);++Stage;}break;
    case 9: {
        // Count actual availability edges, independently of the trip's visit counter.
        const bool Ready=Trip.Index>=0 && Rider->ActorHasTag(TEXT("TMExitReady"));
        if(Ready && !WasReady && ++ReadyVisits==ExitVisit){
            Rider->Tags.AddUnique(TEXT("TMExitRequest"));
            UE_LOG(LogTemp,Display,TEXT("Ciudad32 request visit=%d"),ReadyVisits);
        }
        WasReady=Ready;
        if(Trip.Index<0 && InteriorSite>=0 && ReadyVisits==ExitVisit){
            Landed=Time;PC->AddPitchInput(40);++Stage;
        }
        break;
    }
    case 10: if(Time>Landed+2.){Snap(6);++Stage;}break;
    case 11: if(Time>Landed+3.){Rider->SetActorLocation(FVector(24634.7,10741.79,112.15),false,nullptr,ETeleportType::ResetPhysics);++Stage;}break;
    case 12: if(Time>Landed+5.){PC->AddPitchInput(12);++Stage;}break;
    case 13: if(Time>Landed+7.){Snap(7);++Stage;}break;
    }
}
