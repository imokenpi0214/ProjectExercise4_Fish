#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "SafeZoneWavesComponent.generated.h"

class ADecalActor;
class UMaterialInterface;

UCLASS(ClassGroup=(Battle), meta=(BlueprintSpawnableComponent))
class PROJECT4_FISH_API USafeZoneWavesComponent : public UActorComponent
{
    GENERATED_BODY()

protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
    UPROPERTY(EditAnywhere, Category="Safe Zone|Waves")
    TObjectPtr<UMaterialInterface> WaveMaterial;

    UPROPERTY(EditAnywhere, Category="Safe Zone|Waves", meta=(ClampMin="1", Units="cm"))
    float WaveSpacing = 380.0f;

    UPROPERTY(EditAnywhere, Category="Safe Zone|Waves", meta=(ClampMin="0.1", Units="cm"))
    float LineWidth = 7.0f;

    UPROPERTY(EditAnywhere, Category="Safe Zone|Waves", meta=(ClampMin="0", ToolTip="Distance traveled per second in centimeters."))
    float WaveSpeed = 90.0f;

    UPROPERTY(EditAnywhere, Category="Safe Zone|Waves", meta=(Units="deg", ToolTip="World-space direction. Zero points toward world +X."))
    float DirectionAngle = 0.0f;

    UPROPERTY(EditAnywhere, Category="Safe Zone|Waves", meta=(ClampMin="0", ClampMax="1"))
    float WaveOpacity = 0.60f;

    UPROPERTY(EditAnywhere, Category="Safe Zone|Waves", meta=(ClampMin="0", Units="cm", ToolTip="Extra projection distance below the zone to reach the surrounding terrain."))
    float ProjectionBelowZone = 20.0f;

    UPROPERTY(Transient)
    TObjectPtr<ADecalActor> WaveProjector;
};
