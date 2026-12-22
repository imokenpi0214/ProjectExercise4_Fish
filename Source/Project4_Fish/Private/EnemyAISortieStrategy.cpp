#include "EnemyAIBrainComponent.h"

#include "Engine/World.h"
#include "EnemyAIAttackComponent.h"

bool UEnemyAIBrainComponent::CanRecordStrategySortie() const
{
    return bSortieActive && GetOwner() && GetOwner()->HasAuthority() && !IsBattleFinished();
}

void UEnemyAIBrainComponent::BeginSortieAttackAttempt()
{
    if (CanRecordStrategySortie())
    {
        ++ActiveSortie.Attempts;
        bSortieCombatAttempt = CurrentMode == EEnemyAIMode::Attack;
        if (bSortieCombatAttempt)
        {
            ++ActiveSortie.CombatAttempts;
        }
        bSortieAttackOpen = true;
        SortieHitTargets.Reset();
    }
}

void UEnemyAIBrainComponent::RecordNPCSortieDamage(AActor* OtherFish, float AppliedDamage, bool bDealtDamage)
{
    if (!CanRecordStrategySortie() || !FMath::IsFinite(AppliedDamage) || AppliedDamage <= 0.0f)
    {
        return;
    }

    ActiveSortie.bDamageObserved = true;
    MarkNPCMeaningfulActivity();
    if (!bDealtDamage)
    {
        ActiveSortie.DamageTaken += AppliedDamage;
        return;
    }
    if (!IsValid(OtherFish) || OtherFish == GetOwner())
    {
        return;
    }

    ActiveSortie.DamageDealt += AppliedDamage;
    if (bBoredomAttackWindow && !bPlanningFinalDuel)
    {
        const double RemainingHP = ReadStrategyNumber(OtherFish, TEXT("HP"), TNumericLimits<double>::Max());
        const bool bLethal = RemainingHP <= 0.0;
        if (!bBoredomWindowHit)
        {
            bBoredomWindowHit = true;
            LastProductiveAttackAt = GetWorld()->GetTimeSeconds();
            ChangeBoredom(bLethal ? -0.22f : -0.10f, bLethal ? TEXT("lethal hit") : TEXT("effective hit"));
            if (!bLethal && RemainingHP < TNumericLimits<double>::Max())
            {
                auto& History = SortieHistory.FindOrAdd(ActiveSortie.Fish);
                const float Maximum = GetKnownAttackPower(GetOwner());
                if (Maximum > 0.0f)
                {
                    const float Sample = FMath::Clamp(AppliedDamage, 0.35f * Maximum, Maximum);
                    History.ObservedStrikes = FMath::Min(16, History.ObservedStrikes + 1);
                    History.ObservedStrikeDamage = FMath::Lerp(History.ObservedStrikeDamage, Sample, 1.0f / History.ObservedStrikes);
                }
            }
        }
    }
    if (bNPCDashPurposeCaptured && NPCDashStartMode != EEnemyAIMode::Attack && AIAttackComponent &&
        (AIAttackComponent->IsDashing() || AIAttackComponent->IsTunaDashActive()))
    {
        NoteIncidentalDashContact(OtherFish);
    }
    const TWeakObjectPtr<AActor> Key(OtherFish);
    if (bSortieAttackOpen && (bTunaSharedHitboxEnabled || ReadStrategyFlag(GetOwner(), TEXT("Dash_Now")) ||
        (AIAttackComponent && AIAttackComponent->IsDashing())) && !SortieHitTargets.Contains(Key))
    {
        SortieHitTargets.Add(Key);
        // A sortie hit is one launched attack that damaged at least one fish, not the number of overlapping components.
        if (SortieHitTargets.Num() == 1)
        {
            ++ActiveSortie.Hits;
            if (bSortieCombatAttempt)
            {
                ++ActiveSortie.CombatHits;
            }
            bSortieCombatAttempt = false;
        }
    }
}

void UEnemyAIBrainComponent::RecordNPCSortiePlanktonDelta(int32 PreviousAmount, int32 NewAmount)
{
    if (CanRecordStrategySortie() && !ReadStrategyFlag(GetOwner(), TEXT("bHooked")))
    {
        const int32 Delta = NewAmount - PreviousAmount;
        ActiveSortie.Gained += FMath::Max(0, Delta);
        ActiveSortie.Lost += FMath::Max(0, -Delta);
        ActiveSortie.bPlanktonObserved = true;
        if (Delta > 0)
        {
            MarkNPCMeaningfulActivity();
        }
    }
}

void UEnemyAIBrainComponent::RecordNPCSortieStealCredit(int32 AppliedGain)
{
    if (CanRecordStrategySortie() && AppliedGain > 0)
    {
        // Classify an already recorded gain instead of granting another one.
        const int32 Credit = FMath::Min(AppliedGain, FMath::Max(0, ActiveSortie.Gained - ActiveSortie.Stolen));
        ActiveSortie.Stolen += Credit;
        if (Credit > 0 && CurrentMode == EEnemyAIMode::Attack && !bPlanningFinalDuel)
        {
            LastProductiveAttackAt = GetWorld()->GetTimeSeconds();
            ChangeBoredom(-0.12f, TEXT("confirmed steal"));
        }
    }
}

void UEnemyAIBrainComponent::RecordNPCSortieAbility(bool bConfirmedEffect)
{
    if (CanRecordStrategySortie())
    {
        ActiveSortie.bAbilityObserved = true;
        if (bConfirmedEffect)
        {
            ++ActiveSortie.AbilityEffects;
            if (CurrentMode == EEnemyAIMode::Attack && !bPlanningFinalDuel)
            {
                LastProductiveAttackAt = GetWorld()->GetTimeSeconds();
                ChangeBoredom(-0.04f, TEXT("confirmed ability effect"));
            }
        }
        else
        {
            ++ActiveSortie.AbilityUses;
        }
    }
}

void UEnemyAIBrainComponent::CaptureNPCSortieGoal(int32 CarriedPlankton)
{
    if (CanRecordStrategySortie() && ReadStrategyFlag(GetOwner(), TEXT("bHooked")))
    {
        CloseStrategySortie(false, FMath::Max(0, CarriedPlankton));
        ResetBoredom();
    }
}

void UEnemyAIBrainComponent::CloseNPCSortieOnDeath()
{
    ClearNPCVisionImpairment();
    if (CanRecordStrategySortie())
    {
        CloseStrategySortie(true, INDEX_NONE);
    }
}

void UEnemyAIBrainComponent::CloseStrategySortie(bool bDeath, int32 Carried)
{
    if (!CanRecordStrategySortie())
    {
        return;
    }

    ActiveSortie.Duration = FMath::Max(0.0, GetWorld()->GetTimeSeconds() - ActiveSortie.StartedAt);
    ActiveSortie.RemainingHP = bDeath ? 0.0f : ReadStrategyNumber(GetOwner(), TEXT("HP"));
    ActiveSortie.MaxHP = ReadStrategyNumber(GetOwner(), TEXT("MaxHP"));
    const int32 Kills = static_cast<int32>(ReadStrategyNumber(GetOwner(), TEXT("BattleEliminationKills"), INDEX_NONE));
    ActiveSortie.Kills = ActiveSortie.StartKills >= 0 && Kills >= 0 ? FMath::Max(0, Kills - ActiveSortie.StartKills) : INDEX_NONE;
    ActiveSortie.Carried = Carried;
    ActiveSortie.bDied = bDeath;
    LastSortie = ActiveSortie;
    bSortieActive = false;
    bSortieAttackOpen = false;
    SortieHitTargets.Reset();
    bSortieGoalPending = !bDeath;
    if (bDeath)
    {
        ArchiveStrategySortie();
    }
}

void UEnemyAIBrainComponent::ReconcilePendingSortieReward()
{
    if (bSortieGoalPending)
    {
        bSortieGoalPending = false;
        ArchiveStrategySortie();
    }
}

void UEnemyAIBrainComponent::ArchiveStrategySortie()
{
    const int32 Earned = static_cast<int32>(ReadStrategyNumber(GetOwner(), TEXT("Total Pay earned"), INDEX_NONE));
    LastSortie.EarnedPay = Earned >= 0 && LastSortie.StartEarnedPay >= 0 ?
        FMath::Max(0, Earned - LastSortie.StartEarnedPay) : INDEX_NONE;
    if (LastSortie.EarnedPay > 0 || LastSortie.Kills > 0)
    {
        MarkNPCMeaningfulActivity();
    }
    const float Survival = LastSortie.MaxHP > 0.0f ?
        FMath::Clamp(LastSortie.RemainingHP / LastSortie.MaxHP, 0.0f, 1.0f) : 0.5f;
    const float PerMinute = 60.0f / FMath::Max(15.0f, LastSortie.Duration);
    const float IncomeRate = LastSortie.EarnedPay >= 0 ? LastSortie.EarnedPay * PerMinute : 0.0f;
    if (LastSortie.EarnedPay >= 0)
    {
        ++IncomeSortieSamples;
        SortieIncomePerMinute = FMath::Lerp(SortieIncomePerMinute, IncomeRate,
            1.0f / FMath::Min(IncomeSortieSamples, 4));
    }
    const auto* Fish = StrategyCatalog.FindByPredicate([this](const FNPCStrategyFish& Row) { return Row.FishId == LastSortie.Fish; });
    const float PurchaseCost = Fish ? Fish->Price : 0.0f;
    const float Profit = LastSortie.EarnedPay >= 0 ?
        FMath::Clamp((LastSortie.EarnedPay - PurchaseCost) * PerMinute / 650.0f, -1.0f, 1.0f) : 0.0f;
    const float Combat = LastSortie.bDamageObserved ?
        FMath::Clamp((LastSortie.DamageDealt - 0.35f * LastSortie.DamageTaken) * PerMinute / 160.0f, -0.25f, 1.0f) : 0.0f;
    const float HitRate = LastSortie.Attempts > 0 && LastSortie.bDamageObserved ?
        static_cast<float>(LastSortie.Hits) / LastSortie.Attempts : 0.0f;
    const float Kills = LastSortie.Kills > 0 ? FMath::Min(1.0f, LastSortie.Kills * 0.55f) : 0.0f;
    const float Income = FMath::Clamp(IncomeRate / 550.0f, 0.0f, 1.0f);
    const float DamagePressure = LastSortie.bDamageObserved && LastSortie.MaxHP > 0.0f ?
        FMath::Clamp(LastSortie.DamageTaken / LastSortie.MaxHP, 0.0f, 1.0f) : 0.0f;
    const float Pressure = LastSortie.bDied ? 1.0f : FMath::Clamp((1.0f - Survival) * 0.75f + 0.25f * DamagePressure, 0.0f, 1.0f);
    const float Quality = FMath::Clamp((Survival - 0.5f) * 0.45f + 0.25f * Profit + 0.20f * Income +
        0.20f * Combat + 0.12f * HitRate + 0.18f * Kills - (LastSortie.bDied ? 0.46f : 0.0f), -1.0f, 1.0f);
    auto& History = SortieHistory.FindOrAdd(LastSortie.Fish);
    History.RecentQuality = FMath::Lerp(History.RecentQuality, Quality, 0.40f);
    ++History.Samples;
    History.AttackAttempts += LastSortie.CombatAttempts;
    History.AttackHits += LastSortie.CombatHits;
    if (LastSortie.EarnedPay >= 0)
    {
        ++History.IncomeSamples;
        History.IncomePerMinute = FMath::Lerp(History.IncomePerMinute, IncomeRate,
            1.0f / FMath::Min(History.IncomeSamples, 4));
    }

    const float ExperienceStep = CompletedSorties == 0 ? 1.0f : 0.35f;
    SortieSurvivalPressure = FMath::Lerp(SortieSurvivalPressure, Pressure, ExperienceStep);
    SortieCombatEvidence = FMath::Lerp(SortieCombatEvidence, FMath::Clamp(0.55f * Combat + 0.25f * HitRate + 0.20f * Kills, 0.0f, 1.0f), ExperienceStep);
    const float Disruption = FMath::Clamp(0.60f * DamagePressure * (1.0f - Combat) +
        (LastSortie.bAbilityObserved ? 0.14f * FMath::Min(3, LastSortie.AbilityEffects) : 0.0f), 0.0f, 1.0f);
    SortieDisruptionEvidence = FMath::Lerp(SortieDisruptionEvidence, Disruption, ExperienceStep);
    ConsecutiveFailedSorties = LastSortie.bDied || (Survival <= 0.25f && Income < 0.30f) ?
        ConsecutiveFailedSorties + 1 : 0;
    ++CompletedSorties;

    if (bDebugNPCStrategy)
    {
        UE_LOG(LogTemp, Display, TEXT("[NPC Sortie] %s fish=%s start=%.1f seconds=%.1f HP=%.0f/%.0f carried=%d earned=%d damageKnown=%d dealt=%.1f taken=%.1f releases=%d hitReleases=%d kills=%d itemKnown=%d collected=%d stolen=%d lost=%d abilityKnown=%d uses=%d effects=%d died=%d quality=%.2f history=%.2f samples=%d"),
            *GetNameSafe(GetOwner()), *LastSortie.Fish.ToString(), LastSortie.StartedAt, LastSortie.Duration, LastSortie.RemainingHP,
            LastSortie.MaxHP, LastSortie.Carried, LastSortie.EarnedPay, LastSortie.bDamageObserved, LastSortie.DamageDealt,
            LastSortie.DamageTaken, LastSortie.Attempts, LastSortie.Hits, LastSortie.Kills, LastSortie.bPlanktonObserved,
            LastSortie.Gained - LastSortie.Stolen, LastSortie.Stolen, LastSortie.Lost, LastSortie.bAbilityObserved,
            LastSortie.AbilityUses, LastSortie.AbilityEffects, LastSortie.bDied, Quality, History.RecentQuality, History.Samples);
    }
}

UEnemyAIBrainComponent::ESortieStrategy UEnemyAIBrainComponent::ClassifySortieFish(FName Fish)
{
    static const FName Salmon(TEXT("サケ")), Clownfish(TEXT("カクレクマノミ"));
    static const FName Octopus(TEXT("タコ")), Squid(TEXT("ホタルイカ"));
    static const FName Puffer(TEXT("フグ")), Catfish(TEXT("ナマズ"));
    static const FName Tuna(TEXT("マグロ")), Shark(TEXT("サメ"));
    if (Fish == Salmon || Fish == Clownfish) return ESortieStrategy::Evasion;
    if (Fish == Octopus || Fish == Squid) return ESortieStrategy::Disruption;
    if (Fish == Puffer || Fish == Catfish) return ESortieStrategy::Domination;
    if (Fish == Tuna) return ESortieStrategy::Tuna;
    if (Fish == Shark) return ESortieStrategy::Shark;
    return ESortieStrategy::Unset;
}

const TCHAR* UEnemyAIBrainComponent::GetSortieStrategyName() const
{
    switch (SortieStrategy)
    {
    case ESortieStrategy::Evasion: return TEXT("evasion");
    case ESortieStrategy::Disruption: return TEXT("disruption");
    case ESortieStrategy::Domination: return TEXT("domination");
    case ESortieStrategy::Tuna: return TEXT("tuna");
    case ESortieStrategy::Shark: return TEXT("shark");
    default: return TEXT("unformed");
    }
}

float UEnemyAIBrainComponent::StrategyPurchaseTimeProgress(float Fallback) const
{
    return GetWorld() ? FMath::Clamp(static_cast<float>(GetBattleElapsedSeconds()) /
        FMath::Max(1.0f, PremiumSavingHorizonSeconds), 0.0f, 1.0f) : Fallback;
}

bool UEnemyAIBrainComponent::HasPremiumSortieGoal() const
{
    return SortieStrategy == ESortieStrategy::Tuna || SortieStrategy == ESortieStrategy::Shark;
}

void UEnemyAIBrainComponent::InitializeSortieGoal(int32 Pay, const TArray<FNPCStrategyFish>& Catalog)
{
    if (SortieStrategy != ESortieStrategy::Unset || !GetOwner() || !GetOwner()->HasAuthority() ||
        !IsNPCBattleInGame() || Catalog.IsEmpty())
    {
        return;
    }

    const bool bStrong = AILevel == EEnemyAILevel::Strong;
    const ESortieStrategy Roles[] = { ESortieStrategy::Evasion, ESortieStrategy::Disruption, ESortieStrategy::Domination,
        ESortieStrategy::Tuna, ESortieStrategy::Shark };
    const float Weights[] = {
        static_cast<float>(InitialSortieStrategyWeights.X) * (1.0f + 0.60f * SortieSurvivalPressure),
        static_cast<float>(InitialSortieStrategyWeights.Y) * (1.0f + 0.65f * SortieDisruptionEvidence),
        static_cast<float>(InitialSortieStrategyWeights.Z) * (1.0f + 0.45f * SortieCombatEvidence),
        static_cast<float>(InitialSortieStrategyWeights.W) * (bStrong ? 1.16f : 0.94f) * (1.0f + 0.18f * SortieSurvivalPressure),
        InitialSharkStrategyWeight * (bStrong ? 1.16f : 0.94f) * (1.0f + 0.18f * SortieCombatEvidence)
    };
    FRandomStream Individual(static_cast<int32>(StrategyPreferenceSeed));
    float Total = 0.0f;
    for (int32 Index = 0; Index < UE_ARRAY_COUNT(Roles); ++Index)
    {
        const bool bRoleExists = Catalog.ContainsByPredicate([Role = Roles[Index]](const FNPCStrategyFish& Fish)
        {
            return ClassifySortieFish(Fish.FishId) == Role;
        });
        if (bRoleExists)
        {
            Total += FMath::Max(0.0f, Weights[Index]);
        }
    }
    float Choice = Individual.FRand() * Total;
    SortieStrategy = ESortieStrategy::Evasion;
    for (int32 Index = 0; Index < UE_ARRAY_COUNT(Roles); ++Index)
    {
        if (Weights[Index] <= 0.0f || !Catalog.ContainsByPredicate([Role = Roles[Index]](const FNPCStrategyFish& Fish)
            { return ClassifySortieFish(Fish.FishId) == Role; }))
        {
            continue;
        }
        Choice -= Weights[Index];
        if (Choice <= 0.0f)
        {
            SortieStrategy = Roles[Index];
            break;
        }
    }
    SortiePurchaseGoal = NAME_None;
    float BestValue = -1.0f;
    for (const FNPCStrategyFish& Row : Catalog)
    {
        if (ClassifySortieFish(Row.FishId) == SortieStrategy)
        {
            const float Preference = (HashCombineFast(StrategyPreferenceSeed, GetTypeHash(Row.FishId)) & 0xffff) / 65535.0f;
            const float Value = ScoreStrategyFish(Row, Catalog, 0.5f) + 0.20f * Preference;
            if (Value > BestValue)
            {
                BestValue = Value;
                SortiePurchaseGoal = Row.FishId;
            }
        }
    }
    CurrentFishPurchasePurpose = SortieStrategy == ESortieStrategy::Evasion ? ENPCFishPurchasePurpose::Evasion :
        (SortieStrategy == ESortieStrategy::Disruption ? ENPCFishPurchasePurpose::Disruption : ENPCFishPurchasePurpose::Domination);
    SavedGoalPurchasePurpose = CurrentFishPurchasePurpose;
    if (bDebugNPCStrategy)
    {
        UE_LOG(LogTemp, Display, TEXT("[NPC Long Goal] %s role=%s goal=%s pay=%d fixed=%d midReview=0 reason=match start"),
            *GetNameSafe(GetOwner()), GetSortieStrategyName(), *SortiePurchaseGoal.ToString(), Pay, HasPremiumSortieGoal());
    }
}

void UEnemyAIBrainComponent::ReviewSortieGoal(int32 Budget, float Stage, int32 Living, float KnownPowerShare)
{
    if (!GetOwner() || !GetOwner()->HasAuthority() || !IsNPCBattleInGame() || Living < 3 ||
        SortieStrategy == ESortieStrategy::Unset || HasPremiumSortieGoal() || bReviewedMidMatch ||
        Stage < StrategyMidReviewStage)
    {
        return;
    }
    bReviewedMidMatch = true;
    const auto IsPremium = [](const FNPCStrategyFish& Row)
    {
        const auto Role = ClassifySortieFish(Row.FishId);
        return Role == ESortieStrategy::Tuna || Role == ESortieStrategy::Shark;
    };

    const auto* Old = StrategyCatalog.FindByPredicate([this](const FNPCStrategyFish& Row) { return Row.FishId == SortiePurchaseGoal; });
    const auto* Equipped = StrategyCatalog.FindByPredicate([this](const FNPCStrategyFish& Row) { return Row.FishId == StrategyCurrentFishId; });
    const FName PreviousGoal = SortiePurchaseGoal;
    const FString PreviousRole = GetSortieStrategyName();
    const float Evidence = FMath::Min(1.0f, CompletedSorties / 3.0f);
    const float ReliableIncome = IncomeSortieSamples >= 2 ? SortieIncomePerMinute : 0.0f;
    const float Horizon = Living <= 4 ? FinalFundingHorizon : TransitionFundingHorizon;
    const auto FundingTime = [Budget, ReliableIncome](const FNPCStrategyFish& Row)
    {
        return Row.Price <= Budget ? 0.0f : ReliableIncome > 0.0f ?
            60.0f * (Row.Price - Budget) / ReliableIncome : 999.0f;
    };
    const auto Score = [&](const FNPCStrategyFish& Row)
    {
        const ESortieStrategy Role = ClassifySortieFish(Row.FishId);
        const auto* History = SortieHistory.Find(Row.FishId);
        const float Performance = History ? History->RecentQuality * History->Samples / (History->Samples + 1.5f) : 0.0f;
        const float Seconds = FundingTime(Row);
        const float FundingProgress = FMath::Clamp(static_cast<float>(Budget) / FMath::Max(1, Row.Price), 0.0f, 1.0f);
        const float Feasibility = FMath::Max(1.0f - FMath::Clamp(Seconds / Horizon, 0.0f, 1.0f),
            Seconds <= Horizon ? 0.75f * FMath::Square(FundingProgress) : 0.0f);
        const float Preference = (HashCombineFast(StrategyPreferenceSeed, GetTypeHash(Row.FishId)) & 0xffff) / 65535.0f;
        const float Growth = IsPremium(Row) ? Feasibility *
            (0.20f + 0.12f * Evidence * FMath::Clamp(ReliableIncome / 650.0f, 0.0f, 1.0f)) : 0.0f;
        const float RoleEvidence = Role == ESortieStrategy::Evasion ? 0.10f * SortieSurvivalPressure :
            Role == ESortieStrategy::Disruption ? 0.20f * SortieDisruptionEvidence :
            0.13f * SortieCombatEvidence + 0.06f * KnownPowerShare;
        const float Retention = Row.FishId == StrategyCurrentFishId ? 0.35f * FMath::Max(0.0f, Performance) : 0.0f;
        const float StrengthGain = Equipped ? FMath::Clamp(ScoreStrategyFish(Row, StrategyCatalog, 1.0f) -
            ScoreStrategyFish(*Equipped, StrategyCatalog, 1.0f), 0.0f, 0.5f) : 0.0f;
        const float Reinvest = bSortieGoalAchieved && Row.FishId != PreviousGoal ? 0.24f * StrengthGain * Feasibility : 0.0f;
        const float AbilityFit = Role == ESortieStrategy::Disruption && LastSortie.bAbilityObserved && Row.FishId == LastSortie.Fish ?
            0.07f * Evidence * FMath::Clamp(static_cast<float>(LastSortie.AbilityEffects) /
                FMath::Max(1, LastSortie.AbilityUses), 0.0f, 1.0f) : 0.0f;
        return ScoreStrategyFish(Row, StrategyCatalog, Stage) + 0.06f * Preference + RoleEvidence * Evidence +
            (Role == SortieStrategy ? 0.07f : 0.0f) + 0.38f * Performance + Retention + Growth + Reinvest + AbilityFit -
            (IsPremium(Row) ? 0.42f : 0.22f) * (1.0f - Feasibility);
    };

    const FNPCStrategyFish* Best = Old;
    float BestScore = Old ? Score(*Old) : -1.0f;
    const float HeldScore = BestScore;
    for (const FNPCStrategyFish& Row : StrategyCatalog)
    {
        if (Row.Price <= 0 || (Row.Price > Budget && FundingTime(Row) > Horizon))
        {
            continue;
        }
        const float Value = Score(Row);
        if (Value > BestScore)
        {
            Best = &Row;
            BestScore = Value;
        }
    }

    const bool bEvidenceReady = CompletedSorties >= 2 || (Best && IsPremium(*Best) && Best->Price <= Budget);
    const bool bChanged = Best && Best->FishId != PreviousGoal && (bEvidenceReady || !Old) &&
        (!Old || BestScore >= HeldScore + StrategyGoalReviewMargin);
    if (bChanged)
    {
        SortiePurchaseGoal = Best->FishId;
        SortieStrategy = ClassifySortieFish(Best->FishId);
        bSortieGoalAchieved = Best->FishId == StrategyCurrentFishId;
        CurrentFishPurchasePurpose = SortieStrategy == ESortieStrategy::Evasion ? ENPCFishPurchasePurpose::Evasion :
            SortieStrategy == ESortieStrategy::Disruption ? ENPCFishPurchasePurpose::Disruption : ENPCFishPurchasePurpose::Domination;
        SavedGoalPurchasePurpose = CurrentFishPurchasePurpose;
    }

    if (bDebugNPCStrategy)
    {
        UE_LOG(LogTemp, Display, TEXT("[NPC Goal Review] %s trigger=middle once fixed=1 %s/%s -> %s/%s candidate=%s held=%.2f proposed=%.2f result=%s stage=%.2f living=%d assets=%d sorties=%d incomePerMin=%.0f eta=%.1f observedPower=%.2f"),
            *GetNameSafe(GetOwner()), *PreviousRole, *PreviousGoal.ToString(), GetSortieStrategyName(),
            *SortiePurchaseGoal.ToString(), Best ? *Best->FishId.ToString() : TEXT("none"), HeldScore, BestScore,
            bChanged ? TEXT("better feasible goal") : !bEvidenceReady ? TEXT("keep: limited evidence") : TEXT("keep: insufficient advantage"),
            Stage, Living, Budget, CompletedSorties, ReliableIncome, Best ? FundingTime(*Best) : -1.0f, KnownPowerShare);
    }
}

FNPCStrategyFish UEnemyAIBrainComponent::ChooseExperiencedStrategyFish(const TArray<FNPCStrategyFish>& Catalog,
    int32 Budget, float Stage, FString* DebugScores, float HealthRatio) const
{
    const auto Find = [&Catalog](FName Id) { return Catalog.FindByPredicate([Id](const FNPCStrategyFish& Row) { return Row.FishId == Id; }); };
    const auto* Small = Find(StrategySmallFishId);
    if (!Small)
    {
        return FNPCStrategyFish{};
    }

    const auto* Goal = Find(SortiePurchaseGoal);
    const bool bPremium = HasPremiumSortieGoal() && Goal && Goal->Price > 0;
    const bool bReservePriority = bPremium && Budget >= FMath::Max(0, PremiumReserveStartPay);
    const bool bReserveBridge = bReservePriority && Budget < Goal->Price &&
        LastSortie.Fish == StrategySmallFishId && ConsecutiveFailedSorties >= FMath::Max(2, SortieGoalReconsiderFailures) &&
        SortieSurvivalPressure >= 0.72f && IncomeSortieSamples >= 2 && SortieIncomePerMinute <= 90.0f;
    if (bPremium && Budget >= Goal->Price)
    {
        if (DebugScores)
        {
            *DebugScores += FString::Printf(TEXT("fixed premium funded: %s pay=%d price=%d reservePriority=%d "),
                *Goal->FishId.ToString(), Budget, Goal->Price, bReservePriority);
        }
        return *Goal;
    }
    if (bReservePriority && !bReserveBridge)
    {
        if (DebugScores)
        {
            const int32 Gap = Goal->Price - Budget;
            const int32 Items = StrategyPayPerPlankton > 0.0f ? FMath::CeilToInt(Gap / StrategyPayPerPlankton) : INDEX_NONE;
            *DebugScores += FString::Printf(TEXT("fixed premium reserve: keep pay=%d target=%s gap=%d items=%d "),
                Budget, *Goal->FishId.ToString(), Gap, Items);
        }
        return *Small;
    }

    const float TimeProgress = StrategyPurchaseTimeProgress(Stage);
    const int32 Living = GetOfficialLivingCount();
    const bool bFinishing = Living >= 3 && Living <= 4;
    const bool bTransition = Living >= 5 && Living <= 6;
    const auto IsPremium = [](const FNPCStrategyFish& Row)
    {
        const ESortieStrategy Role = ClassifySortieFish(Row.FishId);
        return Role == ESortieStrategy::Tuna || Role == ESortieStrategy::Shark;
    };
    const FNPCStrategyFish* CheapestPremium = nullptr;
    float MaxAttack = 1.0f;
    float MaxThroughput = 1.0f;
    float MaxHP = 1.0f;
    float MaxSwim = 1.0f;
    float MaxDash = 1.0f;
    float ReferenceHP = 0.0f;
    float ReferenceHit = 0.0f;
    for (const FNPCStrategyFish& Row : Catalog)
    {
        MaxAttack = FMath::Max(MaxAttack, Row.MaxAttack);
        MaxThroughput = FMath::Max(MaxThroughput, Row.MaxAttack / GetStrategyAttackCycle(Row));
        MaxHP = FMath::Max(MaxHP, Row.MaxHP);
        MaxSwim = FMath::Max(MaxSwim, Row.SwimSpeed);
        MaxDash = FMath::Max(MaxDash, Row.DashSpeed);
        ReferenceHP += Row.MaxHP;
        ReferenceHit += Row.MaxAttack * 0.72f;
        if (IsPremium(Row) && (!CheapestPremium || Row.Price < CheapestPremium->Price))
        {
            CheapestPremium = &Row;
        }
    }
    ReferenceHP /= FMath::Max(1, Catalog.Num());
    ReferenceHit /= FMath::Max(1, Catalog.Num());
    const float DecisivenessScale = LateDecisivenessWeight * (bFinishing ? 1.0f : bTransition ? 0.5f : 0.0f);
    const auto KillScore = [&](const FNPCStrategyFish& Row, FString* Details = nullptr)
    {
        const float Mobility = 0.58f * FMath::Sqrt(Row.SwimSpeed / MaxSwim) + 0.42f * FMath::Sqrt(Row.DashSpeed / MaxDash);
        const float Cycle = GetStrategyAttackCycle(Row);
        const auto* History = SortieHistory.Find(Row.FishId);
        const float Experience = History ? History->RecentQuality * History->Samples / (History->Samples + 1.5f) : 0.0f;
        const float Hit = History && History->AttackAttempts > 0 ?
            (History->AttackHits + 3.0f) / (History->AttackAttempts + 10.0f) : 0.30f;
        const float AttackTempo = FMath::Sqrt((Row.MaxAttack / Cycle) / MaxThroughput);
        const float Strike = FMath::Sqrt(Row.MaxAttack / MaxAttack);
        const float Pressure = (0.27f * Strike + 0.73f * AttackTempo) *
            (0.58f + 0.42f * Mobility) * (0.85f + 0.50f * Hit);
        const float HP = FMath::Sqrt(Row.MaxHP / MaxHP);
        const float Durability = HP * (0.70f + 0.30f * Mobility);
        const float Exchange = FMath::Sqrt(HP * FMath::Clamp(Pressure, 0.0f, 1.0f));
        const auto Role = ClassifySortieFish(Row.FishId);
        const float Affinity = (Role == SortieStrategy ? 0.045f : 0.0f) +
            (Row.FishId == SortiePurchaseGoal ? 0.025f : 0.0f) +
            (Role == ESortieStrategy::Shark ? 0.035f * SortieCombatEvidence :
                Role == ESortieStrategy::Tuna ? 0.035f * SortieSurvivalPressure :
                Role == ESortieStrategy::Disruption ? 0.035f * SortieDisruptionEvidence : 0.0f);
        // The catalog reference is a common benchmark, not a read of unseen opponents.
        const float LandedDamage = History && History->ObservedStrikes >= 3 ?
            FMath::Lerp(0.72f * Row.MaxAttack, FMath::Min(Row.MaxAttack, History->ObservedStrikeDamage), 0.45f) :
            0.72f * Row.MaxAttack;
        const int32 HitsNeeded = FMath::CeilToInt(ReferenceHP / FMath::Max(1.0f, LandedDamage));
        const int32 HitsSurvived = FMath::CeilToInt(Row.MaxHP / FMath::Max(1.0f, ReferenceHit));
        const float HitChance = FMath::Clamp(Hit * (0.72f + 0.28f * Mobility), 0.10f, 0.95f);
        const float KillSeconds = HitsNeeded * Cycle / HitChance;
        const float ClosingAbility = 1.0f / (1.0f + KillSeconds / 24.0f);
        const float ExchangeMargin = FMath::Clamp(static_cast<float>(HitsSurvived) / FMath::Max(1, HitsNeeded), 0.0f, 1.0f);
        const float Decisiveness = DecisivenessScale * (0.78f * ClosingAbility + 0.22f * ExchangeMargin - 0.50f);
        const float Value = 0.28f * Pressure + 0.29f * Durability + 0.26f * Mobility + 0.11f * Exchange +
            0.06f * ScoreStrategyFish(Row, Catalog, 1.0f) + 0.14f * Experience + Affinity + Decisiveness;
        if (Details)
        {
            *Details += FString::Printf(TEXT("[%s base=%.2f hp=%.2f swim=%.0f dash=%.0f mobility=%.2f pressure=%.2f cycle=%.2fs hit=%.2f exchange=%.2f affinity=%.2f history=%.2f hits=%d endurance=%d killEta=%.1fs decision=%+.2f] "),
                *Row.FishId.ToString(), Value, Durability, Row.SwimSpeed, Row.DashSpeed, Mobility, Pressure, Cycle,
                Hit, Exchange, Affinity, Experience, HitsNeeded, HitsSurvived, KillSeconds, Decisiveness);
        }
        return Value;
    };
    if (bReserveBridge)
    {
        const FNPCStrategyFish* Bridge = nullptr;
        for (const FNPCStrategyFish& Row : Catalog)
        {
            if (Row.Price > 0 && Row.Price <= Budget && Row.Price <= Goal->Price * IntermediateFishPriceFraction &&
                !IsPremium(Row) && Row.MaxHP >= 1.45f * Small->MaxHP &&
                (!Bridge || KillScore(Row) > KillScore(*Bridge)))
            {
                Bridge = &Row;
            }
        }
        if (DebugScores)
        {
            *DebugScores += FString::Printf(TEXT("fixed premium reserve: %s pay=%d gap=%d failures=%d incomePerMin=%.0f survival=%.2f "),
                Bridge ? TEXT("bridge after repeated unsafe small sorties") : TEXT("no durable bridge within budget"),
                Budget, Goal->Price - (Budget - (Bridge ? Bridge->Price : 0)), ConsecutiveFailedSorties,
                SortieIncomePerMinute, SortieSurvivalPressure);
        }
        return Bridge ? *Bridge : *Small;
    }

    if (bFinishing || bTransition)
    {
        const FNPCStrategyFish* BestPremium = nullptr;
        const FNPCStrategyFish* BestFallback = Small;
        const FNPCStrategyFish* FundingGoal = bPremium ? Goal : CheapestPremium;
        const float Caution = bPremium ? FMath::Clamp((Budget - 499.0f) /
            FMath::Max(1.0f, PremiumReserveStartPay - 499.0f), 0.0f, 1.0f) : 0.0f;
        const auto FallbackScore = [&](const FNPCStrategyFish& Row)
        {
            return KillScore(Row) - Caution * 0.30f * Row.Price / FMath::Max(1, Budget);
        };
        for (const FNPCStrategyFish& Row : Catalog)
        {
            if (Row.Price > Budget)
            {
                continue;
            }
            const float Value = KillScore(Row, DebugScores);
            if (!bPremium && IsPremium(Row) && (!BestPremium || Value > KillScore(*BestPremium)))
            {
                BestPremium = &Row;
            }
            if ((!bPremium || !IsPremium(Row)) && FallbackScore(Row) > FallbackScore(*BestFallback))
            {
                BestFallback = &Row;
            }
        }
        if (BestPremium)
        {
            return *BestPremium;
        }
        if (!FundingGoal || IncomeSortieSamples < 2 || SortieIncomePerMinute <= 0.0f)
        {
            if (DebugScores)
            {
                *DebugScores += TEXT("reserve: income insufficiently observed; choose viable combat fish ");
            }
            return *BestFallback;
        }

        const float Horizon = FMath::Max(1.0f, bFinishing ? FinalFundingHorizon : TransitionFundingHorizon);
        const int32 FieldCount = GetFieldPlanktonCount();
        const float Supply = FieldCount >= 0 ? FMath::Lerp(0.80f, 1.06f, FMath::Clamp(
            FieldCount / FMath::Max(1.0f, Living * PlanktonPerFishForAbundance), 0.0f, 1.0f)) : 1.0f;
        const auto MinutesToPremium = [&](const FNPCStrategyFish& Row)
        {
            const auto* History = SortieHistory.Find(Row.FishId);
            const float KnownRate = History && History->IncomeSamples > 0 ? History->IncomePerMinute : SortieIncomePerMinute;
            const float Capacity = 0.83f + 0.22f * FMath::Sqrt(Row.SwimSpeed / MaxSwim) +
                0.14f * FMath::Sqrt(Row.MaxHP / MaxHP) + 0.06f * FMath::Clamp(Row.EconomyValue, 0.0f, 1.0f);
            const float Confidence = History ? FMath::Min(0.60f, History->IncomeSamples / 5.0f) : 0.0f;
            const float SurvivalCost = Row.FishId == StrategySmallFishId ? 1.0f - 0.42f * SortieSurvivalPressure : 1.0f;
            const float Rate = FMath::Lerp(SortieIncomePerMinute * Capacity, KnownRate, Confidence) * Supply * SurvivalCost;
            return FMath::Max(0, FundingGoal->Price - (Budget - Row.Price)) / FMath::Max(1.0f, Rate);
        };
        const float ReserveSeconds = MinutesToPremium(*Small) * 60.0f;
        if (ReserveSeconds > Horizon || SortieSurvivalPressure > 0.72f)
        {
            if (DebugScores)
            {
                *DebugScores += FString::Printf(TEXT("reserve: alternative; next=%s gap=%d seconds=%.1f horizon=%.0f survivalPressure=%.2f field=%d "),
                    *FundingGoal->FishId.ToString(), FundingGoal->Price - Budget, ReserveSeconds, Horizon,
                    SortieSurvivalPressure, FieldCount);
            }
            return *BestFallback;
        }

        const FNPCStrategyFish* Best = Small;
        float BestValue = -TNumericLimits<float>::Max();
        for (const FNPCStrategyFish& Row : Catalog)
        {
            if (Row.Price > Budget || (bPremium && IsPremium(Row)))
            {
                continue;
            }
            const float Seconds = MinutesToPremium(Row) * 60.0f;
            const float Delta = (Seconds - ReserveSeconds) / Horizon;
            const float Delay = PremiumDelayPenalty * FMath::Clamp(Delta, -0.25f, 1.0f);
            const float SurvivalBenefit = 0.12f * SortieSurvivalPressure *
                FMath::Clamp(Row.MaxHP / FMath::Max(1.0f, Small->MaxHP) - 1.0f, 0.0f, 1.0f);
            const float Value = FallbackScore(Row) + SurvivalBenefit - Delay;
            const int32 Gap = FMath::Max(0, FundingGoal->Price - (Budget - Row.Price));
            const int32 ItemsNeeded = StrategyPayPerPlankton > 0.0f ? FMath::CeilToInt(Gap / StrategyPayPerPlankton) : INDEX_NONE;
            if (DebugScores)
            {
                *DebugScores += FString::Printf(TEXT("[funding:%s=%0.2f gap=%d items=%d eta=%.1fs delta=%+.1fs] "),
                    *Row.FishId.ToString(), Value, Gap, ItemsNeeded, Seconds, Seconds - ReserveSeconds);
            }
            if (Value > BestValue || (Value == BestValue && Row.Price < Best->Price))
            {
                Best = &Row;
                BestValue = Value;
            }
        }
        if (DebugScores)
        {
            *DebugScores += FString::Printf(TEXT("reserve: chosen=%s toward=%s reserveEta=%.1fs field=%d "),
                *Best->FishId.ToString(), *FundingGoal->FishId.ToString(), ReserveSeconds, FieldCount);
        }
        return *Best;
    }
    const bool bSaving = bPremium && Goal && Budget < Goal->Price && TimeProgress < 0.95f;
    const bool bBridgeNeeded = SortieSurvivalPressure >= 0.67f || ConsecutiveFailedSorties >= 2;
    const float SavingIntensity = bSaving ?
        (AILevel == EEnemyAILevel::Strong ? 1.12f : 0.87f) * (1.0f - TimeProgress) : 0.0f;
    if (DebugScores)
    {
        *DebugScores += FString::Printf(TEXT("goal=%s pay=%d/%d saving=%.2f bridge=%d "),
            *SortiePurchaseGoal.ToString(), Budget, Goal ? Goal->Price : 0, SavingIntensity, bBridgeNeeded);
    }

    const FNPCStrategyFish* Best = Small;
    float BestScore = -TNumericLimits<float>::Max();
    for (const FNPCStrategyFish& Row : Catalog)
    {
        if (Row.Price > Budget)
        {
            continue;
        }
        const auto Role = ClassifySortieFish(Row.FishId);
        const float Base = ScoreStrategyFish(Row, Catalog, Stage);
        if (bPremium && IsPremium(Row))
        {
            continue;
        }

        const float GoalFit = bSortieGoalAchieved && Stage >= StrategyMidReviewStage ? 0.72f : 1.0f;
        const float Fit = Role == SortieStrategy ? SortieStrategyAffinityWeight * GoalFit :
            (bPremium && Role == ESortieStrategy::Domination ? 0.30f * SortieStrategyAffinityWeight : 0.0f);
        const auto* History = SortieHistory.Find(Row.FishId);
        const float Experience = History ? 0.36f * History->RecentQuality * (History->Samples / (History->Samples + 1.5f)) : 0.0f;
        const float Affinity = Fit + (Row.FishId == SortiePurchaseGoal && !bSortieGoalAchieved ? 0.06f : 0.0f);
        const float Repurchase = HealthRatio >= 0.0f && Row.FishId == StrategyCurrentFishId && Row.Price > 0 &&
            Stage >= StrategyMidReviewStage ? HealthyRepurchasePenalty * FMath::Square(HealthRatio) *
            (1.0f - 0.55f * FMath::Clamp(History ? History->RecentQuality * 1.5f : 0.0f, 0.0f, 1.0f)) *
            FMath::Clamp(Row.Price * 2.0f / FMath::Max(1, Budget), 0.3f, 1.0f) : 0.0f;
        const float Caution = FMath::Clamp((Budget - 499.0f) / FMath::Max(1.0f, PremiumReserveStartPay - 499.0f), 0.0f, 1.0f);
        const float FutureCost = bSaving ? SavingIntensity * (0.25f + 0.75f * Caution) *
            FMath::Sqrt(static_cast<float>(Row.Price) / Goal->Price) : 0.0f;
        const float BridgeValue = bSaving && bBridgeNeeded && Row.Price > 0 ?
            SortieSurvivalPressure * (0.16f * FMath::Clamp(Row.MaxHP / FMath::Max(1.0f, Small->MaxHP) - 1.0f, 0.0f, 1.0f) +
                0.13f * FMath::Clamp(Row.SwimSpeed / FMath::Max(1.0f, Small->SwimSpeed) - 1.0f, 0.0f, 1.0f)) : 0.0f;
        const float Preference = Row.Price > 0 ? StrategyFishPreferenceWeight * ((HashCombineFast(StrategyPreferenceSeed,
            GetTypeHash(Row.FishId)) & 0xffff) / 32767.5f - 1.0f) : 0.0f;
        const float Score = Base * (1.0f + 0.20f * TimeProgress) + Affinity + Experience + BridgeValue + Preference -
            FutureCost - Repurchase - (1.0f - TimeProgress) * 0.06f * Row.Price / FMath::Max(1, Budget);
        if (DebugScores)
        {
            *DebugScores += FString::Printf(TEXT("[%s:%d=%.2f fit=%.2f history=%+.2f bridge=%.2f reserve=-%.2f repeat=-%.2f] "),
                *Row.FishId.ToString(), Row.Price, Score, Affinity, Experience, BridgeValue, FutureCost, Repurchase);
        }
        if (Score > BestScore || (Score == BestScore && Row.Price < Best->Price))
        {
            Best = &Row;
            BestScore = Score;
        }
    }
    return *Best;
}
