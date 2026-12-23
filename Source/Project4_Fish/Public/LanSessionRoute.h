#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "FindSessionsCallbackProxy.h"
#include "Interfaces/OnlineSessionInterface.h"
#include "Kismet/BlueprintAsyncActionBase.h"
#include "Subsystems/WorldSubsystem.h"
#include "LanSessionRoute.generated.h"

class FSocket;

UCLASS()
class PROJECT4_FISH_API ULanSessionRouteResponder : public UTickableWorldSubsystem
{
    GENERATED_BODY()

public:
    virtual bool DoesSupportWorldType(EWorldType::Type Type) const override;
    virtual void Tick(float DeltaTime) override;
    virtual TStatId GetStatId() const override;
    virtual void Deinitialize() override;

private:
    FSocket* Socket = nullptr;
    double RetryAt = 0.0;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FLanRouteJoinResult);

UCLASS()
class PROJECT4_FISH_API UJoinLanSessionByRoute : public UBlueprintAsyncActionBase
{
    GENERATED_BODY()

public:
    UPROPERTY(BlueprintAssignable)
    FLanRouteJoinResult OnSuccess;

    UPROPERTY(BlueprintAssignable)
    FLanRouteJoinResult OnFailure;

    UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true", WorldContext="WorldContextObject"), Category="Network")
    static UJoinLanSessionByRoute* JoinSessionByRoute(UObject* WorldContextObject,
        APlayerController* PlayerController, const FBlueprintSessionResult& SearchResult);

    virtual void Activate() override;
    virtual void BeginDestroy() override;

private:
    bool Poll(float DeltaTime);
    void StartJoin();
    void OnJoined(FName Name, EOnJoinSessionCompleteResult::Type Result);
    void Finish(bool bSuccess);
    void ReleaseProbe();

    TWeakObjectPtr<APlayerController> Controller;
    TWeakObjectPtr<UWorld> ConnectionWorld;
    FOnlineSessionSearchResult Search;
    IOnlineSessionPtr Sessions;
    TSharedPtr<FInternetAddr> DirectProbe;
    FTSTicker::FDelegateHandle TickHandle;
    FDelegateHandle JoinHandle;
    FSocket* Socket = nullptr;
    FString Request;
    FString Route;
    double Deadline = 0.0;
    double SendAt = 0.0;
};

