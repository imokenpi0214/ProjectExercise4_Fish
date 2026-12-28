#include "FishSideAudio.h"
#include "Components/AudioComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PawnMovementComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundBase.h"
#include "TimerManager.h"
#include "UObject/UnrealType.h"

namespace
{
    // E_2DCharaState values in OnChangeState.
    constexpr int32 ChargeState = 2;
    constexpr int32 DashState = 3;
    constexpr float DashSpeed = 1100.f;
    bool IsTitleCurtainVisible(UWorld* World)
    {
        // The level manager keeps the title curtain alive until its transition ends.
        static const TCHAR* CurtainPath = TEXT("/Game/Blueprint/2DScene/2DOtherActor/BP_CurtainParent.BP_CurtainParent_C");
        UClass* CurtainClass = FindObject<UClass>(nullptr, CurtainPath);
        if (!CurtainClass) return false;
        for (TActorIterator<AActor> It(World, CurtainClass); It; ++It)
            if (!It->IsHidden()) return true;
        return false;
    }

}

UFishSideAudio::UFishSideAudio()
{
    SetIsReplicatedByDefault(true);
    PrimaryComponentTick.bCanEverTick = true;
    PrimaryComponentTick.bStartWithTickEnabled = false;
    PrimaryComponentTick.TickGroup = TG_PostPhysics;
}

void UFishSideAudio::BeginPlay()
{
    Super::BeginPlay();
    // The two Blueprints define their starting health in HP and have no MaxHP.
    const auto* Defaults = GetOwner()->GetClass()->GetDefaultObject();
    if (auto* HP = FindFProperty<FFloatProperty>(GetOwner()->GetClass(), TEXT("HP")))
        MaxHealth = HP->GetPropertyValue_InContainer(Defaults);
    else if (auto* DoubleHP = FindFProperty<FDoubleProperty>(GetOwner()->GetClass(), TEXT("HP")))
        MaxHealth = DoubleHP->GetPropertyValue_InContainer(Defaults);
    if (GetNetMode() == NM_DedicatedServer || !Swim) return;
    auto* Pawn = Cast<APawn>(GetOwner());
    if (Pawn && Pawn->GetMovementComponent())
        NormalSpeed = FMath::Max(1., double(Pawn->GetMovementComponent()->GetMaxSpeed()));
    SetComponentTickEnabled(true);
}

void UFishSideAudio::StopAttached()
{
    if (Channel.IsValid()) Channel->Stop();
    Channel.Reset();
    ActiveSound.Reset();
}

void UFishSideAudio::SetAttached(USoundBase* Sound, float Gain)
{
    if (!Sound || bDead || GetNetMode() == NM_DedicatedServer) return;
    if (ActiveSound.Get() != Sound || !Channel.IsValid() || !Channel->IsPlaying())
    {
        StopAttached();
        Channel = UGameplayStatics::SpawnSoundAttached(Sound, GetOwner()->GetRootComponent(), NAME_None,
            FVector::ZeroVector, EAttachLocation::KeepRelativeOffset, true, FMath::Max(0.001f, Gain), 1.f, 0.f, Attenuation);
        ActiveSound = Sound;
    }
    if (Channel.IsValid()) Channel->SetVolumeMultiplier(Gain);
}

void UFishSideAudio::ChangeSwimAudio(int32 State, double FullChargeTime, double SwimSpeed)
{
    if (bDead) return;
    if (GetOwner()->HasAuthority())
    {
        // A short dash can begin and end between two replicated property updates.
        const bool bWasAction = CurrentMotion == ChargeState || CurrentMotion == DashState;
        const bool bIsAction = State == ChargeState || State == DashState;
        if (State != CurrentMotion && (bWasAction || bIsAction))
            ShareMotion(uint8(State), float(FullChargeTime), float(SwimSpeed));
    }
    else if (!IsLocalHuman())
    {
        // Remote actions arrive through ShareMotion, not both it and OnRep.
        if (State == ChargeState || State == DashState || CurrentMotion == ChargeState || CurrentMotion == DashState) return;
    }
    ApplyMotion(State, FullChargeTime, SwimSpeed);
}

void UFishSideAudio::ShareMotion_Implementation(uint8 State, float FullChargeTime, float SwimSpeed)
{
    if (!GetOwner()->HasAuthority() && !IsLocalHuman()) ApplyMotion(State, FullChargeTime, SwimSpeed);
}

void UFishSideAudio::ApplyMotion(int32 State, double FullChargeTime, double SwimSpeed)
{
    if (CurrentMotion == State || bDead) return;
    CurrentMotion = State;
    if (GetNetMode() == NM_DedicatedServer) return;

    NormalSpeed = FMath::Max(1., SwimSpeed);
    GetWorld()->GetTimerManager().ClearTimer(PeakTimer);
    StopAttached();
    if (State == ChargeState)
    {
        if (IsTitleCurtainVisible(GetWorld())) return;
        SetAttached(ChargeStart, 1.f);
        if (FullChargeTime <= 0.) StartPeak();
        else GetWorld()->GetTimerManager().SetTimer(PeakTimer, this, &UFishSideAudio::StartPeak, float(FullChargeTime), false);
    }
    else if (State == DashState)
    {
        SetAttached(Dash, 1.f);
    }
}

void UFishSideAudio::StartPeak()
{
    if (CurrentMotion == ChargeState && !bDead && !GetOwner()->IsHidden() && !IsTitleCurtainVisible(GetWorld()))
        SetAttached(ChargePeak, 1.f);
}

void UFishSideAudio::TickComponent(float DT, ELevelTick Type, FActorComponentTickFunction* TickFn)
{
    Super::TickComponent(DT, Type, TickFn);
    if (bDead || GetOwner()->IsHidden())
    {
        if (Channel.IsValid()) StopAttached();
        return;
    }
    if (CurrentMotion == ChargeState) return;
    const float Speed = GetOwner()->GetVelocity().Size2D();
    if (CurrentMotion == DashState)
    {
        if (Channel.IsValid()) Channel->SetVolumeMultiplier(FMath::Clamp(Speed / DashSpeed, 0.f, 1.f));
        return;
    }
    if (Speed > 10.f) SetAttached(Swim, FMath::Min(1.f, float(Speed / NormalSpeed)));
    else if (Channel.IsValid()) StopAttached();
}

bool UFishSideAudio::IsLocalHuman() const
{
    const auto* Pawn = Cast<APawn>(GetOwner());
    return Pawn && Pawn->IsPlayerControlled() && Pawn->IsLocallyControlled();
}

void UFishSideAudio::ConfirmPickup(int32 Granted)
{
    if (Granted > 0 && GetOwner()->HasAuthority()) OwnerCue(false);
}

void UFishSideAudio::OwnerCue_Implementation(bool bKill)
{
    if (IsLocalHuman()) UGameplayStatics::PlaySound2D(this, bKill ? Kill : Eat);
}

void UFishSideAudio::ConfirmStrike()
{
    if (GetOwner()->HasAuthority()) Impact(true, GetOwner()->GetActorLocation(), false);
}

void UFishSideAudio::ConfirmDamage(double Remaining, double Amount, UObject* Attacker)
{
    if (!GetOwner()->HasAuthority() || Amount <= 0. || bDead) return;
    Impact(false, GetOwner()->GetActorLocation(), Remaining <= 0.);
    const auto* Victim = Cast<APawn>(GetOwner());
    if (MaxHealth > 0. && Victim && Victim->IsPlayerControlled()) OwnerHealth(Remaining / MaxHealth);
    if (Remaining > 0.) return;
    auto* Source = Cast<AActor>(Attacker);
    if (IsValid(Source) && Source != GetOwner())
    {
        if (auto* Audio = Source->FindComponentByClass<UFishSideAudio>()) Audio->OwnerCue(true);
    }
}

void UFishSideAudio::Impact_Implementation(bool bStrike, FVector_NetQuantize Position, bool bFatal)
{
    if (bFatal)
    {
        bDead = true;
        StopAttached();
        GetWorld()->GetTimerManager().ClearTimer(PeakTimer);
        SetComponentTickEnabled(false);
    }
    if (GetNetMode() != NM_DedicatedServer)
        UGameplayStatics::PlaySoundAtLocation(this, bStrike ? Attack : Damage, Position, 1.f, 1.f, 0.f, Attenuation);
}

void UFishSideAudio::OwnerHealth_Implementation(double Ratio)
{
    const bool bCritical = Ratio > 0. && Ratio < 0.3;
    if (bCritical && !bAlarm && IsLocalHuman()) UGameplayStatics::PlaySound2D(this, LowHealth);
    bAlarm = bCritical;
}

void UFishSideAudio::EndPlay(const EEndPlayReason::Type Reason)
{
    GetWorld()->GetTimerManager().ClearTimer(PeakTimer);
    StopAttached();
    Super::EndPlay(Reason);
}



