#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "Engine/LatentActionManager.h"
#include "Subsystems/WorldSubsystem.h"
#include "CombatHitStopSubsystem.generated.h"

class APlayerController;
class UCharacterMovementComponent;
class USkeletalMeshComponent;

UCLASS()
class PROJECT4_FISH_API UCombatHitStopSubsystem : public UTickableWorldSubsystem
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintPure, Category="Combat Impact")
    static bool IsActorInHitStop(AActor* Actor);

    UFUNCTION(BlueprintCallable, Category="Combat Impact", meta=(Latent, LatentInfo="LatentInfo", DefaultToSelf="Actor"))
    static void WaitForActiveCombatTime(AActor* Actor, float Duration, FLatentActionInfo LatentInfo);

    void Apply(AActor* Actor, double Duration, float TimeScale, TOptional<FVector> Knockback = {});
    virtual void Tick(float DeltaTime) override;
    virtual TStatId GetStatId() const override;
    virtual bool IsTickable() const override;
    virtual void Deinitialize() override;

protected:
    virtual bool DoesSupportWorldType(EWorldType::Type WorldType) const override;

private:
    struct FStop
    {
        double EndsAt;
        float OriginalScale;
        float AppliedScale;
        TWeakObjectPtr<UCharacterMovementComponent> PausedMovement;
        TArray<TWeakObjectPtr<USkeletalMeshComponent>> PausedMeshes;
        FVector Knockback = FVector::ZeroVector;
        FVector SavedVelocity = FVector::ZeroVector;
        TEnumAsByte<EMovementMode> SavedMovementMode = MOVE_None;
        uint8 SavedCustomMode = 0;
        TWeakObjectPtr<APlayerController> LookController;
        bool bControllerPitch = false;
        bool bControllerYaw = false;
        bool bControllerRoll = false;
        bool bOrientToMovement = false;
        bool bControllerDesiredRotation = false;
    };

    static void PauseRotation(AActor& Actor, FStop& Stop);
    static void ReleaseRotation(AActor& Actor, const FStop& Stop);
    static void PauseMovement(AActor& Actor, FStop& Stop, bool bStandalone);
    static bool Release(AActor& Actor, const FStop& Stop);
    TMap<TWeakObjectPtr<AActor>, FStop> Stops;
};
