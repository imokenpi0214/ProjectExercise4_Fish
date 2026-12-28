#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Components/ActorComponent.h"
#include "FishBGMManager.generated.h"

class USoundBase;
class UFishMusicToast;
class UAudioComponent;

UCLASS()
class PROJECT4_FISH_API UFishBGMManager : public UGameInstanceSubsystem
{
    GENERATED_BODY()
public:
    UFUNCTION(BlueprintCallable, Category="Music", meta=(WorldContext="WorldContextObject"))
    static void PlayBGM(const UObject* WorldContextObject, USoundBase* Intro, USoundBase* Loop, float FadeSeconds = 1.f);

    UFUNCTION(BlueprintCallable, Category="Music", meta=(WorldContext="WorldContextObject"))
    static void StopBGM(const UObject* WorldContextObject, float FadeSeconds = 1.f);

    void PlayLocalResultLoop(USoundBase* Track);
    bool HasLocalResultMusic() const;

    virtual void Deinitialize() override;
private:
    friend class AFishMusicClock;
    TWeakObjectPtr<UWorld> ResultWorld;
    double Origin = 0.;
    void SeekCue(USoundBase* Intro, USoundBase* Loop, float FadeSeconds, double Age, bool bAnnounce);
    void ChangeMusic(USoundBase* Intro, USoundBase* Loop, float FadeSeconds);
    void StartTrack(USoundBase* Track, float FadeSeconds, bool bAnnounce, float Offset = 0.f);
    UPROPERTY(Transient)
    TObjectPtr<UFishMusicToast> Toast;
    void ReleaseTrack(float FadeSeconds);
    UFUNCTION()
    void TrackFinished();

    UPROPERTY(Transient)
    TObjectPtr<UAudioComponent> Current;
    UPROPERTY(Transient)
    TObjectPtr<USoundBase> NextLoop;
};

UCLASS(ClassGroup=(Audio), meta=(BlueprintSpawnableComponent))
class PROJECT4_FISH_API ULevelMusicStartComponent : public UActorComponent
{
    GENERATED_BODY()
public:
    UPROPERTY(EditAnywhere, Category="Music")
    TObjectPtr<USoundBase> Intro;
    UPROPERTY(EditAnywhere, Category="Music")
    TObjectPtr<USoundBase> Sea;
    UFUNCTION(BlueprintCallable, Category="Music", meta=(WorldContext="WorldContextObject"))
    static void StartTitleMusic(const UObject* WorldContextObject);
    UPROPERTY(EditAnywhere, Category="Music")
    TObjectPtr<USoundBase> Tutorial;
    UFUNCTION(BlueprintCallable, Category="Music", meta=(WorldContext="WorldContextObject"))
    static void StartBeginnerMusic(const UObject* WorldContextObject);
    UPROPERTY(EditAnywhere, Category="Music")
    TArray<TObjectPtr<USoundBase>> RandomLoops;
    UPROPERTY(EditAnywhere, Category="Music")
    TObjectPtr<USoundBase> Loop;
    UPROPERTY(EditAnywhere, Category="Music", meta=(ClampMin="0"))
    float FadeSeconds = 1.f;
protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type Reason) override;
private:
    void SubscribeToMapChanges();
    UFUNCTION()
    void MapReady();
    TWeakObjectPtr<UActorComponent> MapManager;
};




