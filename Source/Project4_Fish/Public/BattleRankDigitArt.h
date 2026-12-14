#pragma once

#include "Components/HorizontalBox.h"
#include "Engine/DataAsset.h"
#include "BattleRankDigitArt.generated.h"

class UTexture2D;
class USizeBox;

UCLASS(BlueprintType)
class PROJECT4_FISH_API UBattleRankDigitArt : public UDataAsset
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere, Category = "Rank")
    TArray<TObjectPtr<UTexture2D>> GrayDigits;

    UPROPERTY(EditAnywhere, Category = "Rank")
    TArray<TObjectPtr<UTexture2D>> PodiumDigits;

    UFUNCTION(BlueprintPure, Category = "Rank")
    TArray<UTexture2D*> GetRankDigitTextures(int32 Rank) const;
};

UCLASS()
class PROJECT4_FISH_API UBattleRankDigitStrip : public UHorizontalBox
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category = "Rank")
    void SetRankDigitImages(const TArray<UTexture2D*>& Textures, UWidget* PendingLabel, USizeBox* Frame);
};

