#include "BattleHudFeedback.h"
#include "Blueprint/UserWidget.h"
#include "Components/TextBlock.h"
#include "Components/PanelWidget.h"
#include "Engine/World.h"

namespace
{
constexpr double GainWindowSeconds = 5.0;
constexpr double CounterBounceSeconds = 0.28;
constexpr double RankJumpSeconds = 0.15;
constexpr double RankHoverSeconds = 0.5;
constexpr double RankFallSeconds = 0.20;
constexpr double TwoPi = 2.0 * PI;
}

UBattleHudFeedback& UBattleHudFeedback::GetOrCreate(UUserWidget& Hud)
{
    auto* Feedback = Hud.GetExtension<UBattleHudFeedback>();
    return Feedback ? *Feedback : *Hud.AddExtension<UBattleHudFeedback>();
}

void UBattleHudFeedback::ObserveBattleCounter(UUserWidget* Hud, UWidget* CounterMotion, UTextBlock* GainLabel,
                                              int32 CurrentValue, float BounceDirection)
{
    if (!IsValid(Hud) || !Hud->GetWorld() || !IsValid(CounterMotion) || !IsValid(GainLabel))
    {
        return;
    }

    auto& Counters = GetOrCreate(*Hud).Counters;
    if (auto* Counter = Counters.Find(CounterMotion))
    {
        Counter->Observe(CurrentValue, Hud->GetWorld()->GetTimeSeconds());
        return;
    }

    auto& Counter = Counters.Add(CounterMotion);
    Counter.Observed = CurrentValue;
    Counter.Label = GainLabel;
    Counter.Direction = BounceDirection;
    for (auto* Parent = GainLabel->GetParent(); Parent; Parent = Parent->GetParent())
    {
        if (Parent == CounterMotion)
        {
            Counter.bGainFollowsCounter = true;
            break;
        }
    }
}

void UBattleHudFeedback::FCounter::Observe(int32 Value, double Now)
{
    const int64 Delta = static_cast<int64>(Value) - Observed;
    Observed = Value;
    auto* GainLabel = Label.Get();
    if (Delta <= 0 || !GainLabel)
    {
        return;
    }

    if (DisplayUntil <= Now)
    {
        DisplayUntil = Now + GainWindowSeconds;
        Gain = 0;
    }

    Gain += Delta;
    GainLabel->SetText(FText::FromString(FString::Printf(TEXT("+%lld"), Gain)));
    GainLabel->SetVisibility(ESlateVisibility::HitTestInvisible);
    BounceStartedAt = Now;
    bBouncing = true;
}

void UBattleHudFeedback::FCounter::Update(UWidget& Motion, double Now)
{
    auto* GainLabel = Label.Get();
    if (!GainLabel)
    {
        return;
    }
    if (Gain > 0 && Now >= DisplayUntil)
    {
        Gain = 0;
        GainLabel->SetVisibility(ESlateVisibility::Collapsed);
    }

    if (bBouncing)
    {
        const double Progress = FMath::Clamp((Now - BounceStartedAt) / CounterBounceSeconds, 0.0, 1.0);
        bBouncing = Progress < 1.0;
        const double Offset = Direction * 19.0 * (1.0 - Progress) * FMath::Sin(TwoPi * Progress);
        Motion.SetRenderTranslation(FVector2D(0, Offset));
        if (!bGainFollowsCounter)
        {
            GainLabel->SetRenderTranslation(FVector2D(0, Offset));
        }
    }
}

void UBattleHudFeedback::ObserveBattleRank(UUserWidget* Hud, UWidget* RankMotion, int32 CurrentRank)
{
    if (!IsValid(Hud) || !Hud->GetWorld() || !IsValid(RankMotion))
    {
        return;
    }

    auto& Feedback = GetOrCreate(*Hud);
    if (CurrentRank > 0 && Feedback.PreviousRank > CurrentRank)
    {
        Feedback.RankMotionWidget = RankMotion;
        Feedback.RankBounceStartedAt = Hud->GetWorld()->GetRealTimeSeconds();
        Feedback.bRankBouncing = true;
    }
    Feedback.PreviousRank = CurrentRank;
}

void UBattleHudFeedback::UpdateRank(double Now)
{
    auto* Widget = RankMotionWidget.Get();
    if (!Widget || !bRankBouncing)
    {
        return;
    }

    const double Elapsed = FMath::Max(0.0, Now - RankBounceStartedAt);
    const double HoverEnd = RankJumpSeconds + RankHoverSeconds;
    const double End = HoverEnd + RankFallSeconds;
    bRankBouncing = Elapsed < End;
    double Lift = 1.0;
    double HoverShake = 0.0;
    if (Elapsed < RankJumpSeconds)
    {
        Lift = FMath::InterpEaseOut(0.0, 1.0, Elapsed / RankJumpSeconds, 2.5);
    }
    else if (Elapsed < HoverEnd)
    {
        const double Hover = (Elapsed - RankJumpSeconds) / RankHoverSeconds;
        HoverShake = FMath::Sin(TwoPi * 3.0 * Hover) * FMath::Sin(PI * Hover);
    }
    else
    {
        Lift = 1.0 - FMath::InterpEaseIn(0.0, 1.0, FMath::Clamp((Elapsed - HoverEnd) / RankFallSeconds, 0.0, 1.0), 2.0);
    }
    Widget->SetRenderTranslation(FVector2D(7.0 * HoverShake, -56.0 * Lift + 4.0 * HoverShake));
    Widget->SetRenderScale(FVector2D(1.0 + .08 * Lift));
    Widget->SetRenderTransformAngle(static_cast<float>(-5.0 * Lift + 4.0 * HoverShake));
}

void UBattleHudFeedback::RenderPortraitImpact(UWidget* Portrait, bool bDamage, float TimeRemainingRatio,
                                              float PreviousHorizontalShake)
{
    if (!IsValid(Portrait))
    {
        return;
    }

    const float Remaining = bDamage ? FMath::Clamp(TimeRemainingRatio, 0.0f, 1.0f) : 0.0f;
    const float Scale = 1.0f + 0.15f * Remaining * Remaining;
    const double X = bDamage ? PreviousHorizontalShake * 2.1 : 0.0;
    const double Y = Remaining * Remaining * 7.0 * FMath::Sin((1.0 - Remaining) * TwoPi * 4.0);
    Portrait->SetRenderScale(FVector2D(Scale, Scale));
    Portrait->SetRenderTranslation(FVector2D(X, Y));
}

void UBattleHudFeedback::Tick(const FGeometry&, float)
{
    const auto* World = GetUserWidget()->GetWorld();
    if (!World)
    {
        return;
    }

    for (auto It = Counters.CreateIterator(); It; ++It)
    {
        if (auto* Widget = It.Key().Get())
        {
            It.Value().Update(*Widget, World->GetTimeSeconds());
        }
        else
        {
            It.RemoveCurrent();
        }
    }
    UpdateRank(World->GetRealTimeSeconds());
}

