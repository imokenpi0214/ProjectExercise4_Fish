#pragma once

#include "CoreMinimal.h"
#include "Camera/CameraTypes.h"
#include "Components/ActorComponent.h"
#include "Engine/NetSerialization.h"
#include "CombatImpactComponent.generated.h"

class ACameraActor;
class APawn;
class APlayerController;

UCLASS(ClassGroup=(Combat), meta=(BlueprintSpawnableComponent))
class PROJECT4_FISH_API UCombatImpactComponent : public UActorComponent
{
    GENERATED_BODY()

public:
    UCombatImpactComponent();

    UFUNCTION(BlueprintCallable, Category="Combat Impact")
    static void ReportCombatImpact(AActor* Victim, AActor* Attacker, bool bFinishingHit);

    UFUNCTION(BlueprintCallable, Category="Combat Impact")
    static void ReportDamageImpact(AActor* Victim, AActor* Attacker, double Damage, double HealthBeforeHit);

    UFUNCTION(BlueprintPure, Category="Combat Impact")
    static double GetKnockoutCameraRemaining(APlayerController* Controller);

    bool IsShowingImpactFor(const AActor* Target) const;

    virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* TickFunction) override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
    static void PresentImpact(AActor* Victim, AActor* Attacker, bool bFinishingHit, double AppliedDamage);

    UFUNCTION(Client, Reliable)
    void ClientPresentCombatImpact(APawn* Victim, APawn* Attacker, bool bFinishingHit,
                                   float Duration);

    void StartCamera(APlayerController& Controller, APawn* Attacker, APawn* Victim, float Duration, bool bSideView);
    void StopCamera(APlayerController* Controller);
    FMinimalViewInfo BuildSideView(APlayerController& Controller, APawn& Attacker, APawn& Victim) const;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact", meta=(ClampMin="0.01"))
    float HitSeconds = 0.5775f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact", meta=(ClampMin="0.05"))
    float KnockoutSeconds = 1.08f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact|Hit Stop", meta=(ClampMin="1"))
    float DamageForFullHitStop = 100.0f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact|Hit Stop", meta=(ClampMin="0.05", ClampMax="1.0"))
    float LightHitDurationMultiplier = 0.25f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact", meta=(ClampMin="0.001", ClampMax="1"))
    float HitTimeScale = 0.035f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact", meta=(ClampMin="0", ToolTip="Velocity added away from the attacker in centimeters per second."))
    float KnockbackSpeed = 450.0f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact", meta=(ClampMin="0", ToolTip="Scales the base knockback speed. A value of 1 uses the base speed."))
    float KnockbackMultiplier = 1.0f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact|Camera", meta=(ClampMin="0", Units="deg"))
    float HitShakeDegrees = 1.725f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact|Camera", meta=(ClampMin="0", Units="deg"))
    float KnockoutShakeDegrees = 3.0f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact|Camera", meta=(ClampMin="0", Units="s"))
    float SideCameraEnterSeconds = 0.10f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact|Camera", meta=(ClampMin="0", Units="s"))
    float SideCameraReturnSeconds = 0.11f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact|Camera", meta=(ClampMin="0", Units="deg"))
    float AttackFovReduction = 8.0f;

    UPROPERTY(EditDefaultsOnly, Category="Combat Impact|Camera", meta=(ClampMin="0", Units="cm"))
    float AttackCameraAdvance = 32.0f;

    UPROPERTY(Transient)
    TObjectPtr<ACameraActor> ImpactCamera;

    TWeakObjectPtr<AActor> PreviousTarget;
    FMinimalViewInfo StartView;
    FMinimalViewInfo SideView;
    double StartedAt = 0;
    float CameraDuration = 0;
    bool bUsingSideView = false;
    bool bStrongImpact = false;
    bool bAttackFocus = false;
};
