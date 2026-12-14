#include "DashWallBounceComponent.h"

#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/PlayerState.h"
#include "Net/UnrealNetwork.h"

FRootMotionSource* FRootMotionSource_FishWallBounce::Clone() const
{
    return new FRootMotionSource_FishWallBounce(*this);
}

UScriptStruct* FRootMotionSource_FishWallBounce::GetScriptStruct() const
{
    return StaticStruct();
}

bool FRootMotionSource_FishWallBounce::Matches(const FRootMotionSource* Other) const
{
    if (!FRootMotionSource::Matches(Other))
    {
        return false;
    }

    const auto& Bounce = static_cast<const FRootMotionSource_FishWallBounce&>(*Other);
    return Direction.Equals(Bounce.Direction, 0.001) &&
        FMath::IsNearlyEqual(InitialSpeed, Bounce.InitialSpeed) &&
        FMath::IsNearlyEqual(Deceleration, Bounce.Deceleration);
}

bool FRootMotionSource_FishWallBounce::NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess)
{
    if (!FRootMotionSource::NetSerialize(Ar, Map, bOutSuccess))
    {
        return false;
    }

    Ar << Direction << InitialSpeed << Deceleration;
    bOutSuccess = !Ar.IsError();
    return bOutSuccess;
}

void FRootMotionSource_FishWallBounce::PrepareRootMotion(float SimulationTime, float MovementTickTime,
    const ACharacter& Character, const UCharacterMovementComponent& Movement)
{
    RootMotionParams.Clear();
    if (MovementTickTime <= UE_SMALL_NUMBER || SimulationTime <= 0.0f)
    {
        return;
    }

    // Integrate the same deceleration curve during the initial move and saved-move replay.
    const float SpeedAtStart = FMath::Max(0.0f, InitialSpeed - Deceleration * GetTime());
    const float MovingTime = Deceleration > UE_SMALL_NUMBER
        ? FMath::Min(SimulationTime, SpeedAtStart / Deceleration)
        : SimulationTime;
    const float Distance = MovingTime * (SpeedAtStart - 0.5f * Deceleration * MovingTime);
    RootMotionParams.Set(FTransform(Direction * (Distance / MovementTickTime)));
    SetTime(GetTime() + SimulationTime);
}

UDashWallBounceComponent::UDashWallBounceComponent()
{
    PrimaryComponentTick.bCanEverTick = true;
    SetIsReplicatedByDefault(true);
}

void UDashWallBounceComponent::BeginPlay()
{
    Super::BeginPlay();
    if (auto* Character = Cast<ACharacter>(GetOwner()))
    {
        Character->GetCapsuleComponent()->OnComponentHit.AddDynamic(this, &UDashWallBounceComponent::OnCapsuleHit);
    }
}

void UDashWallBounceComponent::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
    Super::GetLifetimeReplicatedProps(OutLifetimeProps);
    DOREPLIFETIME(UDashWallBounceComponent, bIsStunned);
}

void UDashWallBounceComponent::SetDashActive(bool bActive)
{
    const auto* Character = Cast<ACharacter>(GetOwner());
    if (Character && (Character->HasAuthority() || Character->IsLocallyControlled()) &&
        (!bActive || !IsWallStunned()))
    {
        bDashActive = bActive;
    }
}

bool UDashWallBounceComponent::IsWallStunned() const
{
    const auto* Character = Cast<ACharacter>(GetOwner());
    return Character && Character->IsLocallyControlled() ? bLocalBounceActive : bIsStunned;
}

double UDashWallBounceComponent::GetServerTime() const
{
    const UWorld* World = GetWorld();
    if (const auto* State = World->GetGameState())
    {
        return State->GetServerWorldTimeSeconds();
    }

    return World->GetTimeSeconds();
}

bool UDashWallBounceComponent::CanBounce(const FVector& Velocity, const FVector& WallNormal) const
{
    if (FMath::Abs(WallNormal.Z) > 0.5)
    {
        return false;
    }

    const FVector Incoming = Velocity.GetSafeNormal2D();
    const FVector Normal = WallNormal.GetSafeNormal2D();
    const float Limit = FMath::Cos(FMath::DegreesToRadians(FMath::Clamp(BounceAngle, 0.0f, 90.0f)));
    return !Incoming.IsNearlyZero() && !Normal.IsNearlyZero() && FVector::DotProduct(Incoming, -Normal) >= Limit;
}

void UDashWallBounceComponent::OnCapsuleHit(UPrimitiveComponent* HitComponent, AActor* OtherActor,
    UPrimitiveComponent* OtherComp, FVector NormalImpulse, const FHitResult& Hit)
{
    auto* Character = Cast<ACharacter>(GetOwner());
    if (!Character || !Character->IsLocallyControlled() || !bDashActive || IsWallStunned() ||
        !Hit.bBlockingHit || Hit.bStartPenetrating || (OtherActor && OtherActor->IsA<APawn>()))
    {
        return;
    }

    const FVector Velocity = Character->GetCharacterMovement()->Velocity;
    if (!CanBounce(Velocity, Hit.ImpactNormal))
    {
        return;
    }

    const FVector_NetQuantizeNormal Normal = Hit.ImpactNormal;
    const float ImpactTime = static_cast<float>(GetServerTime());
    StartWallBounce(Normal, ImpactTime);
    if (Character->HasAuthority())
    {
        OnWallBounceDamage.Broadcast(Velocity.Size2D());
    }
    else
    {
        ServerRequestWallBounce(Hit.ImpactPoint, Normal, ImpactTime, ++LocalPrediction);
    }
}

void UDashWallBounceComponent::ServerRequestWallBounce_Implementation(FVector_NetQuantize HitLocation,
    FVector_NetQuantizeNormal WallNormal, float ClientImpactTime, int32 Prediction)
{
    auto* Character = Cast<ACharacter>(GetOwner());
    if (!Character || !bDashActive || bIsStunned || HitLocation.ContainsNaN() ||
        WallNormal.ContainsNaN() || !FMath::IsFinite(ClientImpactTime))
    {
        ClientRejectWallBounce(Prediction);
        return;
    }

    const FVector Normal = WallNormal.GetSafeNormal();
    const double Now = GetServerTime();
    const auto* PlayerState = Character->GetPlayerState();
    const float Ping = PlayerState ? PlayerState->GetPingInMilliseconds() * 0.001f : 0.0f;
    const double TravelWindow = FMath::Clamp(0.12 + Ping, 0.12, 0.40);
    const float Speed = Character->GetCharacterMovement()->Velocity.Size2D();
    const double Reach = Character->GetCapsuleComponent()->GetScaledCapsuleRadius() +
        FMath::Clamp(FMath::Max(Speed, 4800.0f) * TravelWindow, 240.0, 2400.0);

    FHitResult Wall;
    FCollisionQueryParams Query;
    Query.AddIgnoredActor(Character);
    // Verify the contacted surface. The client already tested its own approach angle at impact.
    const bool bFoundWall = GetWorld()->LineTraceSingleByChannel(Wall, HitLocation + Normal * 36.0,
        HitLocation - Normal * 36.0, ECC_Pawn, Query);
    if (FMath::Abs(Normal.Z) > 0.5 || Normal.IsNearlyZero() ||
        FVector::DistSquared(Character->GetActorLocation(), HitLocation) > FMath::Square(Reach) ||
        !bFoundWall || !Wall.GetActor() || Wall.GetActor()->IsA<APawn>() ||
        FVector::DotProduct(Wall.ImpactNormal, Normal) < 0.8)
    {
        ClientRejectWallBounce(Prediction);
        return;
    }

    const double ImpactTime = FMath::Clamp(double(ClientImpactTime), Now - TravelWindow, Now);
    StartWallBounce(Normal, ImpactTime);
    OnWallBounceDamage.Broadcast(Speed);
}

void UDashWallBounceComponent::StartWallBounce(const FVector& WallNormal, double ImpactTime)
{
    auto* Character = CastChecked<ACharacter>(GetOwner());
    const bool bAuthority = Character->HasAuthority();
    bDashActive = false;
    bLocalBounceActive = true;
    bIsStunned = bAuthority || bIsStunned;
    BounceDirection = WallNormal.GetSafeNormal2D();
    BounceStartedAt = ImpactTime;

    OnWallBounceStarted.Broadcast();
    InstallBounceMotion(static_cast<float>(FMath::Max(0.0, GetServerTime() - BounceStartedAt)));
    if (bAuthority)
    {
        Character->ForceNetUpdate();
    }

    UE_CLOG(bDebugWallBounce, LogTemp, Log, TEXT("Wall bounce started: %s authority=%d impact=%.3f direction=%s"),
        *Character->GetName(), bAuthority, BounceStartedAt, *BounceDirection.ToCompactString());
}

void UDashWallBounceComponent::InstallBounceMotion(float Elapsed)
{
    if (Elapsed >= StunDuration)
    {
        return;
    }

    auto* Movement = CastChecked<ACharacter>(GetOwner())->GetCharacterMovement();
    auto Bounce = MakeShared<FRootMotionSource_FishWallBounce>();
    Bounce->InstanceName = TEXT("FishWallBounce");
    Bounce->Priority = 120;
    Bounce->Duration = StunDuration;
    Bounce->Direction = BounceDirection;
    Bounce->InitialSpeed = FMath::Max(0.0f, BounceSpeed);
    Bounce->Deceleration = FMath::Max(0.0f, BounceDeceleration);
    Bounce->Settings.SetFlag(ERootMotionSourceSettingsFlags::IgnoreZAccumulate);
    Bounce->FinishVelocityParams.Mode = ERootMotionFinishVelocityMode::SetVelocity;
    Bounce->FinishVelocityParams.SetVelocity = FVector::ZeroVector;
    BounceSourceId = Movement->ApplyRootMotionSource(Bounce);
    // ApplyRootMotionSource initializes the start timestamp and local ID.
    Bounce->SetTime(Elapsed);
}

void UDashWallBounceComponent::TickComponent(float DeltaTime, ELevelTick TickType,
    FActorComponentTickFunction* ThisTickFunction)
{
    Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
    if (bLocalBounceActive && GetServerTime() - BounceStartedAt >= StunDuration)
    {
        EndStun();
    }
}

void UDashWallBounceComponent::EndStun()
{
    auto* Character = CastChecked<ACharacter>(GetOwner());
    Character->GetCharacterMovement()->RemoveRootMotionSourceByID(BounceSourceId);
    bLocalBounceActive = false;
    if (Character->HasAuthority())
    {
        bIsStunned = false;
        Character->ForceNetUpdate();
    }
    OnWallBounceEnded.Broadcast();
}

void UDashWallBounceComponent::ClientRejectWallBounce_Implementation(int32 Prediction)
{
    if (Prediction == LocalPrediction && bLocalBounceActive)
    {
        EndStun();
        UE_CLOG(bDebugWallBounce, LogTemp, Log, TEXT("Wall bounce rejected: %s prediction=%d"), *GetNameSafe(GetOwner()), Prediction);
    }
}

void UDashWallBounceComponent::OnRep_IsStunned()
{
    // The local player already started this bounce. Don't restart it with a second impulse.
    // If a correction arrived before confirmation, resume its existing timeline.
    auto* Character = Cast<ACharacter>(GetOwner());
    if (bIsStunned && bLocalBounceActive && Character && Character->IsLocallyControlled() &&
        !Character->GetCharacterMovement()->GetRootMotionSourceByID(BounceSourceId).IsValid())
    {
        InstallBounceMotion(static_cast<float>(FMath::Max(0.0, GetServerTime() - BounceStartedAt)));
    }
}

