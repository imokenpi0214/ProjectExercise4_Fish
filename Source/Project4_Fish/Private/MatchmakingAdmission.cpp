#include "MatchmakingAdmission.h"

#include "Engine/World.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/GameSession.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "Interfaces/OnlineSessionInterface.h"
#include "Kismet/GameplayStatics.h"
#include "OnlineSessionSettings.h"
#include "OnlineSubsystemUtils.h"

namespace
{
	constexpr auto WaitingLevel = TEXT("MatchmakingWaiting");
	constexpr auto MatchLevel = TEXT("Test");
	constexpr auto ClosedMessage = TEXT("This match has already started.");

	FString RemotePlayerId(const APlayerController* Controller)
	{
		const APlayerState* State = Controller ? Controller->PlayerState : nullptr;
		return State && !Controller->IsLocalController() && State->GetUniqueId().IsValid()
			? State->GetUniqueId().ToString() : FString();
	}
}

void UMatchmakingAdmission::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	FGameModeEvents::OnGameModeInitializedEvent().AddUObject(this, &UMatchmakingAdmission::ResetForWaitingRoom);
	FGameModeEvents::OnGameModePreLoginEvent().AddUObject(this, &UMatchmakingAdmission::CheckAdmission);
	FGameModeEvents::OnGameModePostLoginEvent().AddUObject(this, &UMatchmakingAdmission::FinishPlayerTransfer);
}

void UMatchmakingAdmission::Deinitialize()
{
	FGameModeEvents::OnGameModeInitializedEvent().RemoveAll(this);
	FGameModeEvents::OnGameModePreLoginEvent().RemoveAll(this);
	FGameModeEvents::OnGameModePostLoginEvent().RemoveAll(this);
	Super::Deinitialize();
}

void UMatchmakingAdmission::CloseWaitingRoom(const UObject* WorldContextObject)
{
	UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	UGameInstance* Instance = World ? World->GetGameInstance() : nullptr;
	if (Instance && World->GetAuthGameMode() && UGameplayStatics::GetCurrentLevelName(World) == WaitingLevel)
	{
		Instance->GetSubsystem<UMatchmakingAdmission>()->Close(*World);
	}
}

void UMatchmakingAdmission::Close(UWorld& World)
{
	if (bClosed)
	{
		return;
	}
	bClosed = true;
	for (auto It = World.GetPlayerControllerIterator(); It; ++It)
	{
		FString Id = RemotePlayerId(It->Get());
		if (!Id.IsEmpty())
		{
			AwaitingTestArrival.Add(MoveTemp(Id));
		}
	}

	const IOnlineSessionPtr Sessions = Online::GetSessionInterface(&World);
	if (FNamedOnlineSession* Session = Sessions ? Sessions->GetNamedSession(NAME_GameSession) : nullptr)
	{
		FOnlineSessionSettings Settings = Session->SessionSettings;
		Settings.bShouldAdvertise = false;
		Settings.bAllowJoinInProgress = false;
		Sessions->UpdateSession(NAME_GameSession, Settings, true);
	}
}

bool UMatchmakingAdmission::Owns(const AGameModeBase* Mode) const
{
	return Mode && Mode->GetGameInstance() == GetGameInstance();
}

void UMatchmakingAdmission::ResetForWaitingRoom(AGameModeBase* Mode)
{
	if (Owns(Mode) && UGameplayStatics::GetCurrentLevelName(Mode) == WaitingLevel)
	{
		bClosed = false;
		AwaitingTestArrival.Reset();
	}
}

void UMatchmakingAdmission::CheckAdmission(AGameModeBase* Mode, const FUniqueNetIdRepl& PlayerId, FString& Error)
{
	if (!bClosed || !Owns(Mode) || !Error.IsEmpty())
	{
		return;
	}

	const bool bExpectedInTest = UGameplayStatics::GetCurrentLevelName(Mode) == MatchLevel
		&& PlayerId.IsValid() && AwaitingTestArrival.Contains(PlayerId.ToString());
	if (!bExpectedInTest)
	{
		Error = ClosedMessage;
	}
}

void UMatchmakingAdmission::FinishPlayerTransfer(AGameModeBase* Mode, APlayerController* Player)
{
	if (!bClosed || !Owns(Mode) || !Player || Player->IsLocalController())
	{
		return;
	}

	const bool bExpectedInTest = UGameplayStatics::GetCurrentLevelName(Mode) == MatchLevel
		&& AwaitingTestArrival.Remove(RemotePlayerId(Player)) > 0;
	if (!bExpectedInTest && Mode->GameSession)
	{
		Mode->GameSession->KickPlayer(Player, FText::FromString(ClosedMessage));
	}
}
