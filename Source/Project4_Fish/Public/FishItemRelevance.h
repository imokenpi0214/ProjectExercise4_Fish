#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "FishItemRelevance.generated.h"

// Cache the positions once per frame, shared by all waiting collectibles.
UCLASS()
class PROJECT4_FISH_API UFishItemRelevance : public UWorldSubsystem
{
    GENERATED_BODY()
public:
    UFUNCTION(BlueprintPure, Category="Fish|Collect", meta=(DefaultToSelf="Item", HidePin="Item"))
    static bool ShouldAnimateCollectItem(const AActor* Item, float RangeCm = 2200.f);

    UFUNCTION(BlueprintCallable, Category="Fish|Collect", meta=(DefaultToSelf="Item", HidePin="Item"))
    static void ConfigureFishPickup(AActor* Item);

private:
    void RefreshViewers();
    TArray<FVector> Viewers;
    uint64 LastFrame = MAX_uint64;
};

