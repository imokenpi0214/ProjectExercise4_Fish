#pragma once
#include "CoreMinimal.h"
#include "GameFramework/Info.h"
#include "FishMusicClock.generated.h"

class USoundBase;

USTRUCT()
struct FFishMusicCue
{
    GENERATED_BODY()
    UPROPERTY()
    TObjectPtr<USoundBase> Intro;
    UPROPERTY()
    TObjectPtr<USoundBase> Loop;
    UPROPERTY()
    float Fade = 0.f;
    UPROPERTY()
    uint32 Serial = 0;
    UPROPERTY()
    double Elapsed = 0.;
};

// A persistent snapshot also reaches connections opened after the selection.
UCLASS(NotPlaceable, Transient)
class AFishMusicClock : public AInfo
{
    GENERATED_BODY()
public:
    AFishMusicClock();
    void Publish(USoundBase* Intro, USoundBase* Loop, float Fade, double Origin);
    virtual void PreReplication(IRepChangedPropertyTracker& Tracker) override;
    virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& Out) const override;
private:
    UPROPERTY(ReplicatedUsing=ReceiveCue)
    FFishMusicCue Cue;
    UFUNCTION()
    void ReceiveCue();
    double Started = 0.;
    uint32 Applied = 0;
    int32 DriftSamples = 0;
};

