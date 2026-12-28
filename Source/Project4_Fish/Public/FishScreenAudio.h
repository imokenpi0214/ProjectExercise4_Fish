#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "FishScreenAudio.generated.h"

class USoundBase;
class UUserWidget;

UCLASS()
class PROJECT4_FISH_API UFishScreenAudio : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()
public:
    UFUNCTION(BlueprintCallable, Category="Countdown", meta=(WorldContext="WorldContextObject"))
    static void PlayCountdownStep(const UObject* WorldContextObject, int32 Index, UPARAM(ref) int32& PreviousStep,
        USoundBase* Start, USoundBase* One, USoundBase* Two, USoundBase* Three);

    UFUNCTION(BlueprintCallable, Category="Matching", meta=(WorldContext="WorldContextObject"))
    static void NotifyWaitingRoomJoins(const UObject* WorldContextObject, UPARAM(ref) int32& LastJoinId, USoundBase* Arrival);

    UFUNCTION(BlueprintCallable, Category="Result")
    static void PrepareScoreDigits(UUserWidget* Screen);

    UFUNCTION(BlueprintCallable, Category="Result")
    static void RevealScoreDigits(UUserWidget* Screen, double Elapsed, USoundBase* CountSound, USoundBase* TitleLoop);
};
