#pragma once

#include "CoreMinimal.h"
#include "Extensions/UserWidgetExtension.h"
#include "BattleHudFeedback.generated.h"

class UTextBlock;
class UWidget;

UCLASS(Within=UserWidget)
class PROJECT4_FISH_API UBattleHudFeedback : public UUserWidgetExtension
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category="Battle HUD")
    static void ObserveBattleCounter(UUserWidget* Hud, UWidget* CounterMotion, UTextBlock* GainLabel,
                                     int32 CurrentValue, float BounceDirection);

    UFUNCTION(BlueprintCallable, Category="Battle HUD")
    static void ObserveBattleRank(UUserWidget* Hud, UWidget* RankMotion, int32 CurrentRank);

    UFUNCTION(BlueprintCallable, Category="Battle HUD")
    static void RenderPortraitImpact(UWidget* Portrait, bool bDamage, float TimeRemainingRatio,
                                     float PreviousHorizontalShake);

    virtual bool RequiresTick() const override { return true; }
    virtual void Tick(const FGeometry& Geometry, float DeltaTime) override;

private:
    struct FCounter
    {
        int32 Observed = 0;
        int64 Gain = 0;
        double DisplayUntil = 0.0;
        double BounceStartedAt = 0.0;
        bool bBouncing = false;
        bool bGainFollowsCounter = false;
        TWeakObjectPtr<UTextBlock> Label;
        float Direction = 1.0f;

        void Observe(int32 Value, double Now);
        void Update(UWidget& Motion, double Now);
    };

    static UBattleHudFeedback& GetOrCreate(UUserWidget& Hud);

    void UpdateRank(double Now);

    TMap<TWeakObjectPtr<UWidget>, FCounter> Counters;
    TWeakObjectPtr<UWidget> RankMotionWidget;
    int32 PreviousRank = 0;
    double RankBounceStartedAt = 0.0;
    bool bRankBouncing = false;
};

