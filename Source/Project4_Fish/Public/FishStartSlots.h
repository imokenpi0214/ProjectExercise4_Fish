#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "FishStartSlots.generated.h"

class APawn;
class ATargetPoint;

// Only maps with FishAIStart markers participate. Human starts are handled by GameMode.
UCLASS()
class PROJECT4_FISH_API UFishStartSlots : public UWorldSubsystem
{
    GENERATED_BODY()
public:
    void AssignStart(APawn& Fish);
    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="Fish|Spawn", meta=(DefaultToSelf="Fish"))
    static bool ReturnFishToStart(APawn* Fish, AActor* Start);

private:
    bool bCollected = false;
    TArray<TWeakObjectPtr<ATargetPoint>> Available;
};

