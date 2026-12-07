#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "MatchmakingAdmission.generated.h"

class AGameModeBase;
class APlayerController;
struct FUniqueNetIdRepl;

UCLASS()
class PROJECT4_FISH_API UMatchmakingAdmission : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	UFUNCTION(BlueprintCallable, Category = "Matchmaking", meta = (WorldContext = "WorldContextObject"))
	static void CloseWaitingRoom(const UObject* WorldContextObject);

private:
	void Close(UWorld& World);
	void ResetForWaitingRoom(AGameModeBase* Mode);
	void CheckAdmission(AGameModeBase* Mode, const FUniqueNetIdRepl& PlayerId, FString& Error);
	void FinishPlayerTransfer(AGameModeBase* Mode, APlayerController* Player);
	bool Owns(const AGameModeBase* Mode) const;

	bool bClosed = false;
	TSet<FString> AwaitingTestArrival;
};
