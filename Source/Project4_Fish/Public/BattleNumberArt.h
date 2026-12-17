#pragma once

#include "Kismet/BlueprintFunctionLibrary.h"
#include "Components/HorizontalBox.h"
#include "BattleNumberArt.generated.h"

class UTexture2D;

// Converts a non-negative number into ordered digit artwork.
UCLASS()
class PROJECT4_FISH_API UBattleNumberArtLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintPure, Category="Battle|Number Art")
    static TArray<UTexture2D*> GetNumberDigitTextures(int32 Number, const TArray<UTexture2D*>& Digits, int32 Offset = 0);
};

// Displays digit artwork in a horizontal row. Used by HUD counters.
UCLASS()
class PROJECT4_FISH_API UBattleNumberDigitStrip : public UHorizontalBox
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category="Battle|Number Art")
    void SetNumberDigitImages(const TArray<UTexture2D*>& Textures, float Height = 98.f, float MaxWidth = 760.f);

    static float FillDigitStrip(UHorizontalBox& Strip, const TArray<UTexture2D*>& Textures,
                                float Height, float MaxWidth, bool bUseNaturalSize);
};
