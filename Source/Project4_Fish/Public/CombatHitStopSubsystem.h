#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CombatHitStopSubsystem.generated.h"

class UCharacterMovementComponent;
class USkeletalMeshComponent;

UCLASS()
class PROJECT4_FISH_API UCombatHitStopSubsystem : public UTickableWorldSubsystem
{
    GENERATED_BODY()

public:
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
        FVector Knockback;
    };

    static void Release(AActor& Actor, const FStop& Stop);
    TMap<TWeakObjectPtr<AActor>, FStop> Stops;
};
