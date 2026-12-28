#pragma once
#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "FishSideAudio.generated.h"

class USoundBase;
class USoundAttenuation;
class UAudioComponent;

UCLASS(ClassGroup=(Audio), meta=(BlueprintSpawnableComponent))
class PROJECT4_FISH_API UFishSideAudio : public UActorComponent
{
    GENERATED_BODY()
public:
    UFishSideAudio();

    UFUNCTION(BlueprintCallable, Category="2D|Audio")
    void ChangeSwimAudio(int32 State, double FullChargeTime, double SwimSpeed);
    UFUNCTION(BlueprintCallable, Category="2D|Audio")
    void ConfirmStrike();
    UFUNCTION(BlueprintCallable, Category="2D|Audio")
    void ConfirmDamage(double Remaining, double Amount, UObject* Attacker);
    UFUNCTION(BlueprintCallable, Category="2D|Audio")
    void ConfirmPickup(int32 Granted);

    UPROPERTY(EditDefaultsOnly, Category="Audio")
    TObjectPtr<USoundAttenuation> Attenuation;
    UPROPERTY(EditDefaultsOnly, Category="Audio")
    TObjectPtr<USoundBase> ChargeStart;
    UPROPERTY(EditDefaultsOnly, Category="Audio")
    TObjectPtr<USoundBase> ChargePeak;
    UPROPERTY(EditDefaultsOnly, Category="Audio")
    TObjectPtr<USoundBase> Dash;
    UPROPERTY(EditDefaultsOnly, Category="Audio")
    TObjectPtr<USoundBase> Swim;
    UPROPERTY(EditDefaultsOnly, Category="Audio")
    TObjectPtr<USoundBase> Attack;
    UPROPERTY(EditDefaultsOnly, Category="Audio")
    TObjectPtr<USoundBase> Damage;
    UPROPERTY(EditDefaultsOnly, Category="Audio")
    TObjectPtr<USoundBase> Eat;
    UPROPERTY(EditDefaultsOnly, Category="Audio")
    TObjectPtr<USoundBase> Kill;
    UPROPERTY(EditDefaultsOnly, Category="Audio")
    TObjectPtr<USoundBase> LowHealth;
protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type Reason) override;
    virtual void TickComponent(float DT, ELevelTick Type, FActorComponentTickFunction* TickFn) override;
private:
    UFUNCTION(NetMulticast, Reliable)
    void Impact(bool bStrike, FVector_NetQuantize Position, bool bFatal);
    UFUNCTION(Client, Reliable)
    void OwnerCue(bool bKill);
    UFUNCTION(Client, Reliable)
    void OwnerHealth(double Ratio);

    UFUNCTION(NetMulticast, Reliable)
    void ShareMotion(uint8 State, float FullChargeTime, float SwimSpeed);

    void ApplyMotion(int32 State, double FullChargeTime, double SwimSpeed);
    void StartPeak();
    void SetAttached(USoundBase* Sound, float Gain);
    void StopAttached();
    bool IsLocalHuman() const;

    TWeakObjectPtr<UAudioComponent> Channel;
    TWeakObjectPtr<USoundBase> ActiveSound;
    FTimerHandle PeakTimer;
    int32 CurrentMotion = INDEX_NONE;
    double NormalSpeed = 1.;
    double MaxHealth = 0.;
    bool bAlarm = false;
    bool bDead = false;
};



