#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "TimerManager.h"
#include "MatchmakingJoinTimeout.generated.h"

UCLASS()
class PROJECT4_FISH_API UMatchmakingJoinTimeout : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "Matchmaking", meta = (WorldContext = "WorldContextObject"))
	static void ArmJoinTimeout(const UObject* WorldContextObject, const FTimerDynamicDelegate& OnTimeout);

	UFUNCTION(BlueprintCallable, Category = "Matchmaking", meta = (WorldContext = "WorldContextObject"))
	static void CancelJoinTimeout(const UObject* WorldContextObject);

	virtual void Deinitialize() override;

private:
	void Clear();

	TWeakObjectPtr<UWorld> ArmedWorld;
	FTimerHandle Timeout;
};
