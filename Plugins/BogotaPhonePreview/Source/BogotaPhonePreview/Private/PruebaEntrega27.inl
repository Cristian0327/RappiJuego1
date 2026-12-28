// Solo desarrollo. Se mueve al personaje entre objetivos, sin editar pedidos,
// inventario ni saldo. Las interacciones las procesan los Blueprints del juego.
static bool DeliveryTestAllowed()
{
    const TCHAR* Cmd = FCommandLine::Get();
    if (!FParse::Param(Cmd, TEXT("PruebaEntrega27"))) return false;
    FString Profile;
    if (!GIsEditor && FParse::Param(Cmd, TEXT("RecorridoLocal"))
        && FParse::Param(Cmd, TEXT("BogotaTrafficPreview"))
        && FParse::Value(Cmd, TEXT("UserDir="), Profile)
        && !FPaths::IsRelative(Profile)
        && FPaths::GetCleanFilename(Profile).StartsWith(TEXT("PruebaEntrega27"))
        && FPaths::IsSamePath(Profile / TEXT("Saved/"), FPaths::ProjectSavedDir())
        && !FPaths::DirectoryExists(FPaths::ProjectSavedDir() / TEXT("SaveGames")))
    {
        UE_LOG(LogTemp, Display, TEXT("Entrega27 perfil=%s"), *Profile);
        return true;
    }
    UE_LOG(LogTemp, Error, TEXT("Entrega27 FAIL requiere perfil nuevo PruebaEntrega27 y modo de prueba"));
    return false;
}

enum class EDeliveryTest { Offers, Accept, Enter, Aim, Hold, Check };
EDeliveryTest DeliveryStep = EDeliveryTest::Offers;
double DeliveryDeadline = 0.;
int32 DeliveryStartBalance = 0, DeliveryBasket = 0, DeliveryProducts = 0;
int32 DeliveryPreviousState = 0;

bool TickDeliveryTest(float)
{
    auto* View = GEngine ? GEngine->GameViewport.Get() : nullptr;
    auto* World = View ? View->GetWorld() : nullptr;
    if (!World || !World->IsGameWorld() || !World->HasBegunPlay()) return true;
    auto* PC = World->GetFirstPlayerController();
    auto* Core = DeliveryFor(PC);
    auto* Pawn = PC ? PC->GetPawn().Get() : nullptr;
    const double Now = World->GetTimeSeconds();
    if (DeliveryDeadline == 0.) DeliveryDeadline = Now + 35.;
    const int32 State = int32(ReadNumber(Core, TEXT("State"), -1));
    const int32 Basket = int32(ReadNumber(Core, TEXT("BasketCount"), -1));
    const int32 Money = int32(ReadNumber(Core, TEXT("Balance"), 0));
    const int32 Active = CountItems(Core, TEXT("ActiveOrders"));
    auto Fail = [&](const TCHAR* Reason)
    {
        const auto* Message = Core ? FindFProperty<FTextProperty>(Core->GetClass(), TEXT("StatusMessage")) : nullptr;
        UE_LOG(LogTemp, Error, TEXT("Entrega27 FAIL %s t=%.1f paso=%d estado=%d bolsa=%d activos=%d mensaje=%s"),
            Reason, Now, int32(DeliveryStep), State, Basket, Active,
            Message ? *Message->GetPropertyValue_InContainer(Core).ToString() : TEXT("-"));
        return false;
    };
    if (Now > DeliveryDeadline) return Fail(TEXT("tiempo agotado"));
    if (!Core || !Pawn || Now < 2.) return true;
    auto Next = [&](EDeliveryTest Step)
    {
        DeliveryStep = Step;
        DeliveryDeadline = Now + 7.;
    };
    auto Move = [&](FVector Position)
    {
        Pawn->SetActorLocation(Position, false, nullptr, ETeleportType::TeleportPhysics);
        UE_LOG(LogTemp, Display, TEXT("Entrega27 t=%.1f estado=%d bolsa=%d objetivo=%s"), Now, State, Basket, *Position.ToString());
    };
    switch (DeliveryStep)
    {
    case EDeliveryTest::Offers:
        if (Active || State != 0) return Fail(TEXT("perfil con pedidos previos"));
        if (!CountItems(Core, TEXT("Offers"))) return true;
        DeliveryStartBalance = Money;
        if (!SelectOrder(Core, TEXT("SelectOffer"), 0)) return Fail(TEXT("seleccion rechazada"));
        Invoke(Pawn, TEXT("KeyboardActionPressed"));
        Next(EDeliveryTest::Accept);
        break;
    case EDeliveryTest::Accept:
    {
        if (State != 2 || Active != 1) return true;
        Invoke(Pawn, TEXT("ActionReleased"));
        auto* Query = Core->FindFunction(TEXT("OrderStore"));
        const auto* Result = Query ? CastField<FObjectPropertyBase>(Query->GetReturnProperty()) : nullptr;
        if (!Result || Query->NumParms != 1) return Fail(TEXT("consulta de tienda"));
        FStructOnScope Args(Query);
        Core->ProcessEvent(Query, Args.GetStructMemory());
        auto* Shop = Cast<AActor>(Result->GetObjectPropertyValue_InContainer(Args.GetStructMemory()));
        if (!IsValid(Shop)) return Fail(TEXT("pedido sin tienda"));
        UE_LOG(LogTemp, Display, TEXT("Entrega27 aceptado tienda=%s saldo=%d"), *Shop->GetName(), Money);
        Move(Shop->GetActorTransform().TransformPosition(FVector(0., 125., 100.)));
        Next(EDeliveryTest::Enter);
        break;
    }
    case EDeliveryTest::Enter:
        if (!ReadObject(Core, TEXT("InsideStore"))) return true;
        DeliveryProducts = PendingProducts(Core);
        if (DeliveryProducts <= 0) return Fail(TEXT("tienda sin productos"));
        Next(EDeliveryTest::Aim);
        break;
    case EDeliveryTest::Aim:
    {
        const auto Target = OrderTarget(Core);
        if (!Target || Active != 1 || (State != 2 && State != 3)) return Fail(TEXT("objetivo perdido"));
        Move(*Target + FVector(0., 0., 90.));
        Next(EDeliveryTest::Hold);
        break;
    }
    case EDeliveryTest::Hold:
        if (State == 3 && ReadObject(Core, TEXT("InsideStore"))) return true;
        if (!QueryBool(Core, TEXT("IsAtTarget"))) return true;
        DeliveryBasket = Basket;
        DeliveryPreviousState = State;
        Invoke(Pawn, TEXT("KeyboardActionPressed"));
        Next(EDeliveryTest::Check);
        break;
    case EDeliveryTest::Check:
        if (State == DeliveryPreviousState && Basket == DeliveryBasket) return true;
        Invoke(Pawn, TEXT("ActionReleased"));
        if (DeliveryPreviousState == 3)
        {
            const auto* Message = FindFProperty<FTextProperty>(Core->GetClass(), TEXT("StatusMessage"));
            if (State != 0 || Active || Money <= DeliveryStartBalance || !Message
                || !Message->GetPropertyValue_InContainer(Core).ToString().StartsWith(TEXT("Entrega completada")))
                return Fail(TEXT("entrega o pago"));
            UE_LOG(LogTemp, Display, TEXT("Entrega27 PASS t=%.1f productos=%d saldoInicial=%d saldoFinal=%d pago=%d"),
                Now, DeliveryProducts, DeliveryStartBalance, Money, Money - DeliveryStartBalance);
            return false;
        }
        if (State == 3)
        {
            if (DeliveryBasket != DeliveryProducts || !ReadObject(Core, TEXT("Recipient")))
                return Fail(TEXT("caja o destinatario"));
            UE_LOG(LogTemp, Display, TEXT("Entrega27 caja productos=%d"), DeliveryBasket);
        }
        else if (State != 2 || Basket != DeliveryBasket + 1) return Fail(TEXT("recogida"));
        Next(EDeliveryTest::Aim);
        break;
    }
    return true;
}
