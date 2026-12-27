#include "FishBGMManager.h"
#include "FishMusicToast.h"
#include "Components/AudioComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Engine/GameInstance.h"
#include "Sound/SoundBase.h"
#include "EngineUtils.h"
#include "UObject/UnrealType.h"

void UFishBGMManager::PlayBGM(const UObject* WorldContextObject, USoundBase* Intro, USoundBase* Loop, float FadeSeconds)
{
    UGameInstance* Game = UGameplayStatics::GetGameInstance(WorldContextObject);
    if (Game && Game->GetWorld() && Game->GetWorld()->GetNetMode() != NM_DedicatedServer)
    {
        Game->GetSubsystem<UFishBGMManager>()->ChangeMusic(Intro, Loop, FMath::Max(0.f, FadeSeconds));
    }
}

void UFishBGMManager::StopBGM(const UObject* WorldContextObject, float FadeSeconds)
{
    PlayBGM(WorldContextObject, nullptr, nullptr, FadeSeconds);
}

void UFishBGMManager::ChangeMusic(USoundBase* Intro, USoundBase* Loop, float FadeSeconds)
{
    if (IsValid(Current) && Current->IsPlaying() && (Intro || Loop))
    {
        if (Current->Sound == (Intro ? Intro : Loop))
        {
            UE_LOG(LogTemp, Display, TEXT("FishBGM continuing %s"), *Current->Sound->GetName());
            NextLoop = Loop;
            return;
        }
        if (Loop && Current->Sound == Loop && NextLoop == Loop) return;
    }
    ReleaseTrack(FadeSeconds);
    NextLoop = Loop;
    if (Intro) StartTrack(Intro, FadeSeconds, true);
    else if (Loop) StartTrack(Loop, FadeSeconds, true);
}

void UFishBGMManager::ReleaseTrack(float FadeSeconds)
{
    if (!IsValid(Current)) return;
    Current->OnAudioFinished.RemoveDynamic(this, &UFishBGMManager::TrackFinished);
    if (FadeSeconds > 0.f) Current->FadeOut(FadeSeconds, 0.f);
    else Current->Stop();
    Current = nullptr;
}

void UFishBGMManager::StartTrack(USoundBase* Track, float FadeSeconds, bool bAnnounce)
{
    Current = UGameplayStatics::CreateSound2D(GetWorld(), Track, 1.f, 1.f, 0.f, nullptr, true, true);
    if (!Current) return;
    Current->OnAudioFinished.AddDynamic(this, &UFishBGMManager::TrackFinished);
    if (FadeSeconds > 0.f) Current->FadeIn(FadeSeconds);
    else Current->Play();
    if (bAnnounce)
    {
        if (Toast) Toast->RemoveFromParent();
        Toast = CreateWidget<UFishMusicToast>(GetGameInstance(), UFishMusicToast::StaticClass());
        if (Toast) Toast->ShowTrack(Track->GetName());
    }
    UE_LOG(LogTemp, Display, TEXT("FishBGM playing %s fade=%.2f"), *Track->GetName(), FadeSeconds);
}

void UFishBGMManager::TrackFinished()
{
    Current = nullptr;
    if (NextLoop) StartTrack(NextLoop, 0.f, false);
}

void UFishBGMManager::Deinitialize()
{
    if (Toast) Toast->RemoveFromParent();
    Toast = nullptr;
    NextLoop = nullptr;
    ReleaseTrack(0.f);
    Super::Deinitialize();
}

void ULevelMusicStartComponent::BeginPlay()
{
    Super::BeginPlay();
    if (!RandomLoops.IsEmpty() && UGameplayStatics::GetCurrentLevelName(this, true) == TEXT("Test"))
    {
        USoundBase* Track = RandomLoops[FMath::RandHelper(RandomLoops.Num())];
        UFishBGMManager::PlayBGM(this, nullptr, Track, FadeSeconds);
        return;
    }
    if (Intro || Loop) UFishBGMManager::PlayBGM(this, Intro, Loop, FadeSeconds);
    if (Tutorial) SubscribeToMapChanges();
}



namespace
{
    FMulticastDelegateProperty* LoadedEvent(UActorComponent* Component)
    {
        return FindFProperty<FMulticastDelegateProperty>(Component->GetClass(), TEXT("OnMapLoadFinished"));
    }
}

void ULevelMusicStartComponent::SubscribeToMapChanges()
{
    // MapManager is owned by the 2D game system and can finish a load immediately.
    for (TActorIterator<AActor> It(GetWorld()); It; ++It)
    {
        for (UActorComponent* Component : It->GetComponents())
        {
            if (!Component || Component->GetClass()->GetFName() != TEXT("BP_2DMapManager_C")) continue;
            FMulticastDelegateProperty* Event = LoadedEvent(Component);
            if (!Event || Event->SignatureFunction->NumParms != 0) continue;
            MapManager = Component;
            FScriptDelegate Listener;
            Listener.BindUFunction(this, GET_FUNCTION_NAME_CHECKED(ULevelMusicStartComponent, MapReady));
            Event->AddDelegate(Listener, Component);
            MapReady();
            return;
        }
    }
    UE_LOG(LogTemp, Warning, TEXT("FishBGM: 2D map event unavailable"));
}

void ULevelMusicStartComponent::MapReady()
{
    UActorComponent* Manager = MapManager.Get();
    if (!Manager) return;
    const auto* MapProperty = FindFProperty<FObjectPropertyBase>(Manager->GetClass(), TEXT("CurrentMap"));
    UObject* Map = MapProperty ? MapProperty->GetObjectPropertyValue_InContainer(Manager) : nullptr;
    if (!IsValid(Map)) return;
    const FName MapClass = Map->GetClass()->GetFName();
    UE_LOG(LogTemp, Display, TEXT("FishBGM map ready %s"), *MapClass.ToString());
    if (MapClass == TEXT("BP_PlanktonMap_C"))
    {
        UFishBGMManager::PlayBGM(this, nullptr, Tutorial, FadeSeconds);
    }
    else if (MapClass == TEXT("BP_MatchmakingSearchMap_C"))
    {
        UFishBGMManager::PlayBGM(this, nullptr, Loop, FadeSeconds);
    }
}

void ULevelMusicStartComponent::EndPlay(const EEndPlayReason::Type Reason)
{
    if (UActorComponent* Manager = MapManager.Get())
    {
        if (auto* Event = LoadedEvent(Manager))
        {
            FScriptDelegate Listener;
            Listener.BindUFunction(this, GET_FUNCTION_NAME_CHECKED(ULevelMusicStartComponent, MapReady));
            Event->RemoveDelegate(Listener, Manager);
        }
    }
    Super::EndPlay(Reason);
}

