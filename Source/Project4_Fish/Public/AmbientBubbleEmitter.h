#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "AmbientBubbleEmitter.generated.h"

class UInstancedStaticMeshComponent;

UCLASS()
class PROJECT4_FISH_API AAmbientBubbleEmitter : public AActor
{
    GENERATED_BODY()

public:
    AAmbientBubbleEmitter();
    virtual void Tick(float DeltaSeconds) override;

private:
    void SampleVolume(const FVector& Center, double Time);
    void UpdateInstances();

    UPROPERTY(VisibleAnywhere, Category="Bubbles")
    TObjectPtr<UInstancedStaticMeshComponent> Mesh;

    UPROPERTY(EditAnywhere, Category="Bubbles")
    FVector SpawnBoxHalfExtent = FVector(1800, 1800, 500);

    UPROPERTY(EditAnywhere, Category="Bubbles", meta=(ClampMin="0", ClampMax="60"))
    float BubblesPerSecond = 14.0f;

    TArray<FTransform> InstanceTransforms;
};

