#include "MatchmakingJoinTimeout.h"

#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Interfaces/OnlineSessionInterface.h"
#include "OnlineSubsystemUtils.h"

namespace
{
	constexpr float JoinTimeoutSeconds = 8.0f;

	UMatchmakingJoinTimeout* FindTimeout(const UObject* Context)
	{
		const UWorld* World = Context ? Context->GetWorld() : nullptr;
		UGameInstance* Instance = World ? World->GetGameInstance() : nullptr;
		return Instance ? Instance->GetSubsystem<UMatchmakingJoinTimeout>() : nullptr;
	}
}

void UMatchmakingJoinTimeout::ArmJoinTimeout(const UObject* WorldContextObject, const FTimerDynamicDelegate& OnTimeout)
{
	UMatchmakingJoinTimeout* Watchdog = FindTimeout(WorldContextObject);
	if (!Watchdog || !OnTimeout.IsBound())
	{
		return;
	}

	Watchdog->Clear();
	UWorld* World = WorldContextObject->GetWorld();
	Watchdog->ArmedWorld = World;
	const TWeakObjectPtr<UWorld> WeakWorld(World);
	World->GetTimerManager().SetTimer(Watchdog->Timeout, FTimerDelegate::CreateWeakLambda(Watchdog, [WeakWorld, OnTimeout]
	{
		UWorld* ActiveWorld = WeakWorld.Get();
		if (!ActiveWorld || !OnTimeout.IsBound() || ActiveWorld->bIsTearingDown)
		{
			return;
		}

		GEngine->CancelPending(ActiveWorld);
		const IOnlineSessionPtr Sessions = Online::GetSessionInterface(ActiveWorld);
		if (Sessions && Sessions->GetNamedSession(NAME_GameSession))
		{
			Sessions->DestroySession(NAME_GameSession);
		}
		OnTimeout.ExecuteIfBound();
	}), JoinTimeoutSeconds, false);
}

void UMatchmakingJoinTimeout::CancelJoinTimeout(const UObject* WorldContextObject)
{
	if (UMatchmakingJoinTimeout* Watchdog = FindTimeout(WorldContextObject))
	{
		Watchdog->Clear();
	}
}

void UMatchmakingJoinTimeout::Deinitialize()
{
	Clear();
	Super::Deinitialize();
}

void UMatchmakingJoinTimeout::Clear()
{
	if (UWorld* World = ArmedWorld.Get())
	{
		World->GetTimerManager().ClearTimer(Timeout);
	}
	ArmedWorld.Reset();
}
