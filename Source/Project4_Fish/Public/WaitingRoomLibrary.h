#pragma once

#include "CoreMinimal.h"
#include "FindSessionsCallbackProxy.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "WaitingRoomLibrary.generated.h"

class APawn;

USTRUCT(BlueprintType)
struct FWaitingRoomPlayer
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly)
	FString MarkerSuffix;

	UPROPERTY(BlueprintReadOnly)
	FString ColorLabel;

	UPROPERTY(BlueprintReadOnly)
	FLinearColor Color = FLinearColor::White;

	UPROPERTY(BlueprintReadOnly)
	TObjectPtr<APawn> Pawn = nullptr;
};

UCLASS()
class PROJECT4_FISH_API UWaitingRoomLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintPure, Category="Matchmaking")
	static FString GetSearchRoomId(const FBlueprintSessionResult& Result);

	UFUNCTION(BlueprintPure, Category="Matchmaking", meta=(WorldContext="WorldContextObject"))
	static FString GetWaitingRoomNumber(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category="Matchmaking", meta=(WorldContext="WorldContextObject"))
	static TArray<FWaitingRoomPlayer> GetWaitingRoomPlayers(const UObject* WorldContextObject);
};

