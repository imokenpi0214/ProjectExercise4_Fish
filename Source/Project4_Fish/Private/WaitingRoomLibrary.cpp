#include "WaitingRoomLibrary.h"

#include "Engine/World.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/PlayerState.h"
#include "Interfaces/OnlineSessionInterface.h"
#include "OnlineSessionSettings.h"
#include "OnlineSubsystemUtils.h"

FString UWaitingRoomLibrary::GetSearchRoomId(const FBlueprintSessionResult& Result)
{
	return Result.OnlineResult.Session.SessionInfo.IsValid()
		? Result.OnlineResult.GetSessionIdStr()
		: Result.OnlineResult.Session.OwningUserName;
}

FString UWaitingRoomLibrary::GetWaitingRoomNumber(const UObject* WorldContextObject)
{
	const UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	const IOnlineSessionPtr Sessions = World ? Online::GetSessionInterface(World) : nullptr;
	const FNamedOnlineSession* Session = Sessions ? Sessions->GetNamedSession(NAME_GameSession) : nullptr;
	if (!Session || !Session->SessionInfo.IsValid())
	{
		return TEXT("------");
	}

	return Session->SessionInfo->GetSessionId().ToString().Right(6).ToUpper();
}

TArray<FWaitingRoomPlayer> UWaitingRoomLibrary::GetWaitingRoomPlayers(const UObject* WorldContextObject)
{
	const UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	const AGameStateBase* State = World ? World->GetGameState() : nullptr;
	TArray<FWaitingRoomPlayer> Players;
	if (!State)
	{
		return Players;
	}

	TArray<const APlayerState*> Sorted;
	for (const APlayerState* Player : State->PlayerArray)
	{
		if (IsValid(Player) && !Player->IsInactive())
		{
			Sorted.Add(Player);
		}
	}
	Sorted.Sort([](const APlayerState& Left, const APlayerState& Right)
	{
		return Left.GetPlayerId() < Right.GetPlayerId();
	});

	const TCHAR* Labels[] = {TEXT("RED"), TEXT("BLUE"), TEXT("YELLOW"), TEXT("GREEN")};
	const FLinearColor Colors[] = {
		FLinearColor(1.0f, 0.28f, 0.25f),
		FLinearColor(0.33f, 0.66f, 1.0f),
		FLinearColor(1.0f, 0.79f, 0.30f),
		FLinearColor(0.40f, 0.86f, 0.46f)
	};
	for (const APlayerState* Player : Sorted)
	{
		const int32 PaletteSize = UE_ARRAY_COUNT(Labels);
		const int32 Slot = Players.Num() % PaletteSize;
		const int32 ColorOccurrence = Players.Num() / PaletteSize + 1;
		FWaitingRoomPlayer& Row = Players.AddDefaulted_GetRef();
		Row.MarkerSuffix = ColorOccurrence > 1 ? FString::FromInt(ColorOccurrence) : FString();
		Row.ColorLabel = FString(Labels[Slot]) + Row.MarkerSuffix;
		Row.Color = Colors[Slot];
		Row.Pawn = Player->GetPawn();
	}
	return Players;
}


