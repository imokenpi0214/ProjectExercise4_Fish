#pragma once

#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "AITunaDashInterface.generated.h"

UINTERFACE(BlueprintType, Blueprintable)
class PROJECT4_FISH_API UAITunaDashInterface : public UInterface
{
    GENERATED_BODY()
};

class PROJECT4_FISH_API IAITunaDashInterface
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintImplementableEvent, BlueprintCallable, Category="AI|Tuna Dash")
    bool IsAITuna() const;

    UFUNCTION(BlueprintImplementableEvent, BlueprintCallable, Category="AI|Tuna Dash")
    bool CanStartAITunaDash() const;

    UFUNCTION(BlueprintImplementableEvent, BlueprintCallable, Category="AI|Tuna Dash")
    bool TryStartAITunaDash();

    UFUNCTION(BlueprintImplementableEvent, BlueprintCallable, Category="AI|Tuna Dash")
    void StopAITunaDash();
};
