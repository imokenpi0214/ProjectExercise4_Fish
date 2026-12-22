#include "EnemyAIBrainComponent.h"

#include "Engine/World.h"
#include "NavigationSystem.h"

int32 UEnemyAIBrainComponent::GetOfficialLivingCount() const
{
    return static_cast<int32>(ReadStrategyNumber(BattleSurvivors.Get(), TEXT("LivingParticipantCount"), INDEX_NONE));
}

void UEnemyAIBrainComponent::MarkNPCMeaningfulActivity()
{
    if (GetOwner() && GetOwner()->HasAuthority() && GetWorld())
    {
        LastStrategyActivityAt = GetWorld()->GetTimeSeconds();
    }
}

bool UEnemyAIBrainComponent::TryActiveEnemySearch()
{
    if (!bNPCStrategyEnabled || !OwnerPawn || !OwnerPawn->HasAuthority() || IsNPCVisionImpaired() || bPlanningFinalDuel)
    {
        return false;
    }
    const int32 Living = GetOfficialLivingCount();
    const double Now = GetWorld()->GetTimeSeconds();
    // Recognition can continue through walls and while every target is reserved.
    const double LastSeen = LastEnemyRecognizedAt >= 0.0 ? LastEnemyRecognizedAt : StrategyFirstInGameTime;
    const double LastProgress = LastActionableContact >= 0.0 ? LastActionableContact : StrategyFirstInGameTime;
    if (Living < 3 || LastProgress < 0.0 || Now - LastProgress < FMath::Max(2.0f, NPCStagnationSeconds * 0.65f) ||
        (Living > 6 && StrategyStagnation <= 0.0f))
    {
        return false;
    }
    auto* Nav = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld());
    if (!Nav)
    {
        return false;
    }
    const FVector Here = OwnerPawn->GetActorLocation();
    if (bSearchInProgress && SwimDestination.IsSet() && bHasSteeringTargetLocation)
    {
        const double Distance = FVector::Dist2D(Here, LastActiveSearchGoal);
        if (Distance + 100.0 < SearchBestDistance)
        {
            SearchBestDistance = Distance;
            SearchProgressAt = Now;
        }
        if (Distance > 600.0 && Now - SearchProgressAt < 5.0)
        {
            return true;
        }
        ClearSwimRoute();
    }
    const float Radius = FMath::Min(12000.0f, VisionDistance * (Living <= 4 ? 1.65f : 1.25f));
    TArray<TPair<float, FVector>, TInlineAllocator<4>> Candidates;
    for (int32 Index = 0; Index < 4; ++Index)
    {
        FNavLocation Candidate;
        if (Nav->GetRandomReachablePointInRadius(Here, Radius, Candidate))
        {
            const double Distance = FVector::Dist2D(Here, Candidate.Location);
            const double Novelty = FMath::Min3(2000.0, FVector::Dist2D(LastActiveSearchGoal, Candidate.Location),
                FVector::Dist2D(PreviousActiveSearchGoal, Candidate.Location));
            const float Value = 0.55f * FMath::Clamp(Distance / Radius, 0.0, 1.0) + 0.45f * Novelty / 2000.0;
            if (Distance >= 900.0)
            {
                Candidates.Emplace(Value, Candidate.Location);
            }
        }
    }
    Candidates.Sort([](const TPair<float, FVector>& A, const TPair<float, FVector>& B)
    {
        return A.Key > B.Key;
    });
    FVector Goal = FVector::ZeroVector;
    bool bFound = false;
    for (const auto& Candidate : Candidates)
    {
        if (MoveByARuleToLocation(Candidate.Value))
        {
            Goal = Candidate.Value;
            bFound = true;
            break;
        }
    }
    if (!bFound)
    {
        ClearSwimRoute();
        return false;
    }
    bSearchInProgress = true;
    SearchProgressAt = Now;
    SearchBestDistance = FVector::Dist2D(Here, Goal);
    PreviousActiveSearchGoal = LastActiveSearchGoal;
    LastActiveSearchGoal = Goal;
    if (bDebugNPCStrategy)
    {
        UE_LOG(LogTemp, Display, TEXT("[NPC Active Search] %s living=%d noContact=%.1fs noPursuitGain=%.1fs goal=%s"),
            *GetNameSafe(OwnerPawn), Living, Now - LastSeen, Now - LastProgress, *Goal.ToCompactString());
    }
    return true;
}
