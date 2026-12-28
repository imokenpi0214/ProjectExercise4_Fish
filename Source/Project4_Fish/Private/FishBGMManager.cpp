#include "FishMusicClock.h"
#include "Sound/SoundWave.h"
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
    UWorld* World = Game ? Game->GetWorld() : nullptr;
    if (!World) return;
    FadeSeconds = FMath::Max(0.f, FadeSeconds);
    auto* Music = Game->GetSubsystem<UFishBGMManager>();
    Music->ResultWorld.Reset();
    if (World->GetNetMode() == NM_Standalone)
    {
        Music->ChangeMusic(Intro, Loop, FadeSeconds);
        return;
    }
    if (World->GetNetMode() == NM_Client) return;

    TActorIterator<AFishMusicClock> It(World);
    AFishMusicClock* Clock = It ? *It : World->SpawnActor<AFishMusicClock>();
    if (World->GetNetMode() != NM_DedicatedServer)
        Music->ChangeMusic(Intro, Loop, FadeSeconds);
    else
        Music->Origin = FPlatformTime::Seconds();
    if (Clock) Clock->Publish(Intro, Loop, FadeSeconds, Music->Origin);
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
    SeekCue(Intro, Loop, FadeSeconds, 0., true);
}

void UFishBGMManager::SeekCue(USoundBase* Intro, USoundBase* Loop, float FadeSeconds, double Age, bool bAnnounce)
{
    Origin = FPlatformTime::Seconds() - Age;
    ReleaseTrack(FadeSeconds);
    NextLoop = Loop;
    if (!Intro && !Loop)
    {
        if (Toast) Toast->RemoveFromParent();
        return;
    }

    double Offset = Age;
    USoundBase* Track = Intro;
    if (Intro && Offset >= Intro->GetDuration())
    {
        Offset -= Intro->GetDuration();
        Track = nullptr;
    }
    if (!Track)
    {
        if (!Loop || Loop->GetDuration() <= 0.f) return;
        Track = Loop;
        Offset = FMath::Fmod(Offset, double(Loop->GetDuration()));
    }
    UE_LOG(LogTemp, Display, TEXT("MusicSync %s offset=%.3f"), *Track->GetName(), Offset);
    StartTrack(Track, FadeSeconds, bAnnounce, float(Offset));
}
void UFishBGMManager::ReleaseTrack(float FadeSeconds)
{
    if (!IsValid(Current)) return;
    Current->OnAudioPlaybackPercentNative.RemoveAll(this);
    Current->OnAudioFinished.RemoveDynamic(this, &UFishBGMManager::TrackFinished);
    if (FadeSeconds > 0.f) Current->FadeOut(FadeSeconds, 0.f);
    else Current->Stop();
    Current = nullptr;
}

void UFishBGMManager::StartTrack(USoundBase* Track, float FadeSeconds, bool bAnnounce, float Offset)
{
    Current = UGameplayStatics::CreateSound2D(GetWorld(), Track, 1.f, 1.f, 0.f, nullptr, true, true);
    if (!Current) return;
    Current->OnAudioFinished.AddDynamic(this, &UFishBGMManager::TrackFinished);
    // Level loading can delay the first audible frame. Anchor once to the mixer.
    Current->OnAudioPlaybackPercentNative.AddWeakLambda(this,
        [this, Offset, PreviousSeconds = FPlatformTime::Seconds() - Origin - Offset, bAnchored = false](const UAudioComponent* Source, const USoundWave* Wave, float Percent) mutable
        {
            if (bAnchored || Source != Current || !Wave || Percent <= 0.f || Percent >= 1.f) return;
            const double Position = Wave->Duration * Percent;
            if (Position + 0.05 < Offset) return;
            Origin = FPlatformTime::Seconds() - Position - PreviousSeconds;
            bAnchored = true;
        });
    if (FadeSeconds > 0.f) Current->FadeIn(FadeSeconds, 1.f, Offset);
    else Current->Play(Offset);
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
    if (GetWorld()->GetNetMode() == NM_Client) return;
    if (!RandomLoops.IsEmpty() && UGameplayStatics::GetCurrentLevelName(this, true) == TEXT("Test"))
    {
        USoundBase* Track = RandomLoops[FMath::RandHelper(RandomLoops.Num())];
        UFishBGMManager::PlayBGM(this, nullptr, Track, FadeSeconds);
        return;
    }
    if (Sea) UFishBGMManager::PlayBGM(this, nullptr, Sea, 0.5f);
    else if (Intro || Loop) UFishBGMManager::PlayBGM(this, Intro, Loop, FadeSeconds);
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
    if (MapClass == TEXT("BP_MatchmakingSearchMap_C"))
    {
        UFishBGMManager::PlayBGM(this, nullptr, Loop, FadeSeconds);
    }
}

void ULevelMusicStartComponent::StartBeginnerMusic(const UObject* WorldContextObject)
{
    UWorld* World = GEngine->GetWorldFromContextObjectChecked(WorldContextObject);
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        auto* Music = It->FindComponentByClass<ULevelMusicStartComponent>();
        if (Music && Music->Tutorial)
        {
            UFishBGMManager::PlayBGM(Music, nullptr, Music->Tutorial, 0.5f);
            return;
        }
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


void ULevelMusicStartComponent::StartTitleMusic(const UObject* WorldContextObject)
{
    UWorld* World = GEngine->GetWorldFromContextObjectChecked(WorldContextObject);
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        auto* Music = It->FindComponentByClass<ULevelMusicStartComponent>();
        if (Music && Music->Sea && Music->Intro)
        {
            UFishBGMManager::PlayBGM(Music, Music->Intro, Music->Loop, 0.5f);
            return;
        }
    }
}

void UFishBGMManager::PlayLocalResultLoop(USoundBase* Track)
{
    if (!Track || HasLocalResultMusic()) return;
    ResultWorld = GetWorld();
    ChangeMusic(nullptr, Track, 0.5f);
}

bool UFishBGMManager::HasLocalResultMusic() const
{
    return ResultWorld.IsValid() && ResultWorld.Get() == GetWorld();
}
