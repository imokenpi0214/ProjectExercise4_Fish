#include "CombatHitStopSubsystem.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformTime.h"
#include "LatentActions.h"

namespace
{
// Fish characters leave this custom physics mode stationary.
constexpr uint8 HitStopMovementMode = 1;

class FActiveCombatDelay final : public FPendingLatentAction
{
public:
    FActiveCombatDelay(AActor& Actor, float Duration, const FLatentActionInfo& Info)
        : Subject(&Actor), Remaining(Duration), ExecutionFunction(Info.ExecutionFunction),
          Linkage(Info.Linkage), CallbackTarget(Info.CallbackTarget)
    {
    }

    void UpdateOperation(FLatentResponse& Response) override
    {
        auto* Actor = Subject.Get();
        if (!Actor)
        {
            Response.DoneIf(true);
            return;
        }

        if (!UCombatHitStopSubsystem::IsActorInHitStop(Actor))
        {
            Remaining -= Response.ElapsedTime();
        }
        Response.FinishAndTriggerIf(Remaining <= 0.0f, ExecutionFunction,
                                    Linkage, CallbackTarget);
    }

private:
    TWeakObjectPtr<AActor> Subject;
    float Remaining;
    FName ExecutionFunction;
    int32 Linkage;
    FWeakObjectPtr CallbackTarget;
};

void ApplyKnockback(AActor& Actor, const FVector& Knockback)
{
    const auto* Character = Cast<ACharacter>(&Actor);
    auto* Movement = Character ? Character->GetCharacterMovement() : nullptr;
    if (!Movement || Movement->MovementMode == MOVE_None || Knockback.IsNearlyZero())
    {
        return;
    }

    const FVector Direction = Knockback.GetSafeNormal();
    const double SpeedTowardImpact = FMath::Min(0.0, FVector::DotProduct(Movement->Velocity, Direction));
    Movement->AddImpulse(Knockback - Direction * SpeedTowardImpact, true);
}
}

bool UCombatHitStopSubsystem::IsActorInHitStop(AActor* Actor)
{
    if (!IsValid(Actor) || !Actor->GetWorld())
    {
        return false;
    }

    if (const auto* Character = Cast<ACharacter>(Actor))
    {
        const auto* Movement = Character->GetCharacterMovement();
        if (Movement && Movement->MovementMode == MOVE_Custom && Movement->CustomMovementMode == HitStopMovementMode)
        {
            return true;
        }
    }

    const auto* Stop = Actor->GetWorld()->GetSubsystem<UCombatHitStopSubsystem>();
    return Stop && Stop->Stops.Contains(Actor);
}

void UCombatHitStopSubsystem::WaitForActiveCombatTime(AActor* Actor, float Duration, FLatentActionInfo LatentInfo)
{
    if (!IsValid(Actor) || !Actor->GetWorld())
    {
        return;
    }

    auto& Actions = Actor->GetWorld()->GetLatentActionManager();
    if (!Actions.FindExistingAction<FActiveCombatDelay>(LatentInfo.CallbackTarget, LatentInfo.UUID))
    {
        Actions.AddNewAction(LatentInfo.CallbackTarget, LatentInfo.UUID,
                             new FActiveCombatDelay(*Actor, FMath::Max(0.0f, Duration), LatentInfo));
    }
}

void UCombatHitStopSubsystem::Apply(AActor* Actor, double Duration, float TimeScale, TOptional<FVector> Knockback)
{
    if (!IsValid(Actor) || Duration <= 0)
    {
        return;
    }

    const ENetMode NetMode = GetWorld()->GetNetMode();
    const bool bStandalone = NetMode == NM_Standalone;
    if (!Actor->HasAuthority())
    {
        Knockback.Reset();
    }

    const double EndsAt = FPlatformTime::Seconds() + Duration;
    if (FStop* Stop = Stops.Find(Actor))
    {
        Stop->EndsAt = FMath::Max(Stop->EndsAt, EndsAt);
        if (Knockback.IsSet())
        {
            Stop->Knockback = Knockback.GetValue();
        }
        if (bStandalone)
        {
            Stop->AppliedScale = FMath::Min(Stop->AppliedScale, Stop->OriginalScale * TimeScale);
            Actor->CustomTimeDilation = Stop->AppliedScale;
        }
        return;
    }

    FStop& Stop = Stops.Add(Actor);
    Stop.EndsAt = EndsAt;
    Stop.OriginalScale = Actor->CustomTimeDilation;
    Stop.AppliedScale = Stop.OriginalScale * TimeScale;
    Stop.Knockback = Knockback.Get(FVector::ZeroVector);
    PauseRotation(*Actor, Stop);
    if (bStandalone)
    {
        Actor->CustomTimeDilation = Stop.AppliedScale;
    }
    if (Actor->HasAuthority())
    {
        PauseMovement(*Actor, Stop, bStandalone);
    }
    if (NetMode == NM_DedicatedServer)
    {
        return;
    }

    TInlineComponentArray<USkeletalMeshComponent*> Meshes(Actor);
    for (auto* Mesh : Meshes)
    {
        if (!Mesh->bPauseAnims)
        {
            Stop.PausedMeshes.Add(Mesh);
            Mesh->bPauseAnims = true;
        }
    }
}

void UCombatHitStopSubsystem::PauseRotation(AActor& Actor, FStop& Stop)
{
    auto* Character = Cast<ACharacter>(&Actor);
    if (!Character)
    {
        return;
    }

    Stop.bControllerPitch = Character->bUseControllerRotationPitch;
    Stop.bControllerYaw = Character->bUseControllerRotationYaw;
    Stop.bControllerRoll = Character->bUseControllerRotationRoll;
    Character->bUseControllerRotationPitch = false;
    Character->bUseControllerRotationYaw = false;
    Character->bUseControllerRotationRoll = false;

    if (auto* Movement = Character->GetCharacterMovement())
    {
        Stop.bOrientToMovement = Movement->bOrientRotationToMovement;
        Stop.bControllerDesiredRotation = Movement->bUseControllerDesiredRotation;
        Movement->bOrientRotationToMovement = false;
        Movement->bUseControllerDesiredRotation = false;
    }

    if (auto* Controller = Cast<APlayerController>(Character->GetController());
        Controller && Controller->IsLocalController())
    {
        Stop.LookController = Controller;
        Controller->SetIgnoreLookInput(true);
    }
}

void UCombatHitStopSubsystem::ReleaseRotation(AActor& Actor, const FStop& Stop)
{
    if (auto* Controller = Stop.LookController.Get())
    {
        Controller->SetIgnoreLookInput(false);
    }
    if (auto* Character = Cast<ACharacter>(&Actor))
    {
        Character->bUseControllerRotationPitch = Stop.bControllerPitch;
        Character->bUseControllerRotationYaw = Stop.bControllerYaw;
        Character->bUseControllerRotationRoll = Stop.bControllerRoll;
        if (auto* Movement = Character->GetCharacterMovement())
        {
            Movement->bOrientRotationToMovement = Stop.bOrientToMovement;
            Movement->bUseControllerDesiredRotation = Stop.bControllerDesiredRotation;
        }
    }
}

void UCombatHitStopSubsystem::PauseMovement(AActor& Actor, FStop& Stop, bool bStandalone)
{
    const auto* Character = Cast<ACharacter>(&Actor);
    auto* Movement = Character ? Character->GetCharacterMovement() : nullptr;
    if (!Movement || !Movement->IsComponentTickEnabled() || Movement->MovementMode == MOVE_None)
    {
        return;
    }

    Stop.PausedMovement = Movement;
    if (bStandalone)
    {
        Movement->SetComponentTickEnabled(false);
        return;
    }

    // Keep prediction and saved-move replay ticking. The server sends the movement mode.
    Stop.SavedMovementMode = Movement->MovementMode;
    Stop.SavedCustomMode = Movement->CustomMovementMode;
    Stop.SavedVelocity = Movement->Velocity;
    Movement->StopMovementImmediately();
    Movement->SetMovementMode(MOVE_Custom, HitStopMovementMode);
    Actor.ForceNetUpdate();
}

bool UCombatHitStopSubsystem::Release(AActor& Actor, const FStop& Stop)
{
    const bool bStandalone = Actor.GetNetMode() == NM_Standalone;
    if (bStandalone && Actor.CustomTimeDilation == Stop.AppliedScale)
    {
        Actor.CustomTimeDilation = Stop.OriginalScale;
    }

    ReleaseRotation(Actor, Stop);

    bool bResumedMovement = false;
    if (auto* Movement = Stop.PausedMovement.Get())
    {
        if (bStandalone)
        {
            Movement->SetComponentTickEnabled(true);
            bResumedMovement = Movement->MovementMode != MOVE_None;
        }
        else if (Movement->MovementMode == MOVE_Custom && Movement->CustomMovementMode == HitStopMovementMode)
        {
            Movement->SetMovementMode(Stop.SavedMovementMode, Stop.SavedCustomMode);
            Movement->Velocity = Stop.SavedVelocity;
            Actor.ForceNetUpdate();
            bResumedMovement = true;
        }
    }
    for (const auto& Ref : Stop.PausedMeshes)
    {
        if (auto* Mesh = Ref.Get())
        {
            Mesh->bPauseAnims = false;
        }
    }
    return bResumedMovement;
}

void UCombatHitStopSubsystem::Tick(float DeltaTime)
{
    Super::Tick(DeltaTime);
    const double Now = FPlatformTime::Seconds();
    for (auto It = Stops.CreateIterator(); It; ++It)
    {
        AActor* Actor = It.Key().Get();
        if (Actor && It.Value().EndsAt > Now)
        {
            continue;
        }
        if (!Actor)
        {
            if (auto* Controller = It.Value().LookController.Get())
            {
                Controller->SetIgnoreLookInput(false);
            }
        }
        else if (Release(*Actor, It.Value()))
        {
            ApplyKnockback(*Actor, It.Value().Knockback);
        }
        It.RemoveCurrent();
    }
}

TStatId UCombatHitStopSubsystem::GetStatId() const
{
    RETURN_QUICK_DECLARE_CYCLE_STAT(UCombatHitStopSubsystem, STATGROUP_Tickables);
}

bool UCombatHitStopSubsystem::IsTickable() const
{
    return Super::IsTickable() && !Stops.IsEmpty();
}

void UCombatHitStopSubsystem::Deinitialize()
{
    for (const auto& Entry : Stops)
    {
        if (AActor* Actor = Entry.Key.Get())
        {
            Release(*Actor, Entry.Value);
        }
        else if (auto* Controller = Entry.Value.LookController.Get())
        {
            Controller->SetIgnoreLookInput(false);
        }
    }
    Stops.Empty();
    Super::Deinitialize();
}

bool UCombatHitStopSubsystem::DoesSupportWorldType(EWorldType::Type WorldType) const
{
    return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}
