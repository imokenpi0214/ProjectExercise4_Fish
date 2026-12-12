#include "CombatHitStopSubsystem.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "HAL/PlatformTime.h"

void UCombatHitStopSubsystem::Apply(AActor* Actor, double Duration, float TimeScale)
{
    if (!IsValid(Actor) || Duration <= 0)
    {
        return;
    }

    const double EndsAt = FPlatformTime::Seconds() + Duration;
    if (FStop* Stop = Stops.Find(Actor))
    {
        Stop->EndsAt = FMath::Max(Stop->EndsAt, EndsAt);
        Stop->AppliedScale = FMath::Min(Stop->AppliedScale, Stop->OriginalScale * TimeScale);
        Actor->CustomTimeDilation = Stop->AppliedScale;
        return;
    }

    const float Original = Actor->CustomTimeDilation;
    const float Applied = Original * TimeScale;
    FStop& Stop = Stops.Add(Actor, {EndsAt, Original, Applied, {}, {}});
    Actor->CustomTimeDilation = Applied;
    if (const auto* Character = Cast<ACharacter>(Actor))
    {
        if (auto* Movement = Character->GetCharacterMovement(); Movement && Movement->IsComponentTickEnabled())
        {
            Stop.PausedMovement = Movement;
            Movement->SetComponentTickEnabled(false);
        }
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

void UCombatHitStopSubsystem::Release(AActor& Actor, const FStop& Stop)
{
    if (Actor.CustomTimeDilation == Stop.AppliedScale)
    {
        Actor.CustomTimeDilation = Stop.OriginalScale;
    }
    if (auto* Movement = Stop.PausedMovement.Get())
    {
        Movement->SetComponentTickEnabled(true);
    }
    for (const auto& Ref : Stop.PausedMeshes)
    {
        if (auto* Mesh = Ref.Get())
        {
            Mesh->bPauseAnims = false;
        }
    }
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
        if (Actor)
        {
            Release(*Actor, It.Value());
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
    }
    Stops.Empty();
    Super::Deinitialize();
}

bool UCombatHitStopSubsystem::DoesSupportWorldType(EWorldType::Type WorldType) const
{
    return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}
