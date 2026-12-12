#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "BattleRuleLibrary.generated.h"

class APlayerController;

UCLASS()
class PROJECT4_FISH_API UBattleRuleLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintPure, Category="Battle|Rules")
    static bool IsListenServerHost(const APlayerController* Controller);

    UFUNCTION(BlueprintPure, Category="Battle|Rules")
    static bool HasLivingHumanOpponent(const APlayerController* Controller, const TArray<AActor*>& LivingParticipants);

    UFUNCTION(BlueprintPure, Category="Battle|Rules")
    static bool CanUseCombatActions(const AActor* Fighter);
};
