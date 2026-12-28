#include "FishMusicClock.h"
#include "FishBGMManager.h"
#include "Engine/GameInstance.h"
#include "GameFramework/PlayerState.h"
#include "GameFramework/PlayerController.h"
#include "Net/UnrealNetwork.h"
#include "Sound/SoundBase.h"

AFishMusicClock::AFishMusicClock()
{
    bReplicates = true;
    bAlwaysRelevant = true;
    NetUpdateFrequency = 2.f;

}

void AFishMusicClock::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
    Super::GetLifetimeReplicatedProps(OutLifetimeProps);
    DOREPLIFETIME(AFishMusicClock, Cue);
}

void AFishMusicClock::Publish(USoundBase* Intro, USoundBase* Loop, float Fade, double Origin)
{
    Started = Origin;
    Cue.Intro = Intro;
    Cue.Loop = Loop;
    Cue.Fade = Fade;
    ++Cue.Serial;
    Cue.Elapsed = FPlatformTime::Seconds() - Started;

    ForceNetUpdate();
}

void AFishMusicClock::PreReplication(IRepChangedPropertyTracker& Tracker)
{
    Super::PreReplication(Tracker);
    // Audio advances in real seconds even when gameplay is slowed.
    if (Cue.Intro || Cue.Loop)
    {
        const auto* Music = GetGameInstance()->GetSubsystem<UFishBGMManager>();
        const double Start = GetNetMode() == NM_DedicatedServer || Music->HasLocalResultMusic() ? Started : Music->Origin;
        Cue.Elapsed = FMath::Max(0., FPlatformTime::Seconds() - Start);
    }
}

void AFishMusicClock::ReceiveCue()
{
    if (!GetWorld()->HasBegunPlay() || !Cue.Serial) return;
    auto* Music = GetGameInstance()->GetSubsystem<UFishBGMManager>();
    if (Music->HasLocalResultMusic()) return;
    APlayerController* PC = GetWorld()->GetFirstPlayerController();
    const APlayerState* State = PC ? PC->PlayerState.Get() : nullptr;
    const double Age = Cue.Elapsed + (State ? State->GetPingInMilliseconds() * 0.0005 : 0.);
    const bool bNew = Applied != Cue.Serial;
    if (!bNew)
    {
        // Ignore isolated packet stalls and normal jitter.
        DriftSamples = FMath::Abs(FPlatformTime::Seconds() - Music->Origin - Age) > 0.18 ? DriftSamples + 1 : 0;
        if (DriftSamples < 2) return;
    }
    Applied = Cue.Serial;
    DriftSamples = 0;
    Music->SeekCue(Cue.Intro, Cue.Loop, bNew ? Cue.Fade : 0.08f, Age, bNew);
}



