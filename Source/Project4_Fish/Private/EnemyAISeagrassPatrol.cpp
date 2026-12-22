#include "EnemyAIBrainComponent.h"

#include "AIController.h"
#include "Components/BoxComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Navigation/PathFollowingComponent.h"
#include "NavigationPath.h"
#include "NavigationSystem.h"
#include "SeagrassPatch.h"

bool UEnemyAIBrainComponent::HasActiveSpawnMoveGroup() const
{
    return IsValid(TargetGroupActor) && ReadStrategyFlag(TargetGroupActor, TEXT("activeSelf"));
}

bool UEnemyAIBrainComponent::BuildSeagrassPatrolRoute(const FVector& Goal, TArray<FVector>& OutPath) const
{
    const UNavigationPath* Path = UNavigationSystemV1::FindPathToLocationSynchronously(
        GetWorld(), OwnerPawn->GetActorLocation(), Goal, OwnerPawn);
    if (!Path || !Path->IsValid() || Path->IsPartial() || Path->PathPoints.Num() < 2)
    {
        return false;
    }
    OutPath = Path->PathPoints;
    return true;
}

bool UEnemyAIBrainComponent::SelectSeagrassPatrolGoal()
{
    auto* Nav = UNavigationSystemV1::GetCurrent(GetWorld());
    if (!Nav)
    {
        return false;
    }

    const double Now = GetWorld()->GetTimeSeconds();
    const auto* Previous = LastSeagrassPatrolPatch.Get();
    TArray<ASeagrassPatch*> Patches;
    for (TActorIterator<ASeagrassPatch> It(GetWorld()); It; ++It)
    {
        const double* Retry = SeagrassRetryAt.Find(TWeakObjectPtr<AActor>(*It));
        if (!Retry || Now >= *Retry)
        {
            Patches.Add(*It);
        }
    }
    for (auto It = SeagrassRetryAt.CreateIterator(); It; ++It)
    {
        if (!It.Key().IsValid() || Now >= It.Value())
        {
            It.RemoveCurrent();
        }
    }
    for (int32 Index = Patches.Num() - 1; Index > 0; --Index)
    {
        Patches.Swap(Index, FMath::RandRange(0, Index));
    }
    const int32 PreviousIndex = Patches.IndexOfByPredicate([Previous](const ASeagrassPatch* Patch)
    {
        return Patch == Previous;
    });
    if (PreviousIndex != INDEX_NONE && PreviousIndex < Patches.Num() - 1)
    {
        Patches.Swap(PreviousIndex, Patches.Num() - 1);
    }

    const FVector Here = OwnerPawn->GetActorLocation();
    const double ArrivalDistance = FMath::Max(125.0f, TargetReachedDistance);
    for (ASeagrassPatch* Patch : Patches)
    {
        const auto* Bounds = Cast<UBoxComponent>(Patch->GetRootComponent());
        const FVector Center = Bounds ? Bounds->GetComponentLocation() : Patch->GetActorLocation();
        const FVector Extent = Bounds ? Bounds->GetScaledBoxExtent() : FVector(420.0, 285.0, 90.0);
        const FQuat Rotation = Bounds ? Bounds->GetComponentQuat() : Patch->GetActorQuat();
        const double SamplePhase = FMath::FRand() * 2.0 * UE_DOUBLE_PI;
        const int32 FirstSample = Patch == Previous ? 1 : 0;
        bool bHadDistantPoint = false;
        for (int32 Sample = FirstSample; Sample < 7; ++Sample)
        {
            const double Angle = SamplePhase + (Sample - 1) * (UE_DOUBLE_PI / 3.0);
            const FVector Offset = Sample == 0 ? FVector::ZeroVector : Rotation.RotateVector(
                FVector(FMath::Cos(Angle) * Extent.X, FMath::Sin(Angle) * Extent.Y, 0.0));
            FNavLocation Projected;
            if (!Nav->ProjectPointToNavigation(Center + Offset, Projected, FVector(220.0, 220.0, 650.0),
                    &OwnerPawn->GetNavAgentPropertiesRef()) ||
                FVector::DistSquared2D(Here, Projected.Location) <= FMath::Square(ArrivalDistance * 1.5))
            {
                continue;
            }

            bHadDistantPoint = true;
            TArray<FVector> Route;
            if (!BuildSeagrassPatrolRoute(Projected.Location, Route))
            {
                continue;
            }

            SeagrassPatrolPatch = Patch;
            SeagrassPatrolGoal = Projected.Location;
            SeagrassPatrolPath = MoveTemp(Route);
            SeagrassWaypointIndex = 1;
            NextSeagrassMoveAt = 0.0;
            bSeagrassPatrolActive = true;
            bSeagrassFallbackLogged = false;
            bRouteSampleValid = bRouteHasSegment = false;
            PlanDirection = FVector::ZeroVector;
            NextDashPlan = 0.0;
            WatchdogWanderWaitUntil = 0.0f;
            if (bDebugNPCStrategy)
            {
                UE_LOG(LogTemp, Display, TEXT("[NPC Seagrass] %s %s patch=%s goal=%s mode=%d"),
                    *GetNameSafe(GetOwner()), bHasStartedSeagrassPatrol ? TEXT("next patch") : TEXT("first departure"),
                    *GetNameSafe(Patch), *SeagrassPatrolGoal.ToCompactString(), static_cast<int32>(CurrentMode));
            }
            bHasStartedSeagrassPatrol = true;
            return true;
        }

        SeagrassRetryAt.Add(Patch, Now + 8.0);
        if (bDebugNPCStrategy)
        {
            UE_LOG(LogTemp, Display, TEXT("[NPC Seagrass] %s reselect patch=%s reason=%s"),
                *GetNameSafe(GetOwner()), *GetNameSafe(Patch),
                bHadDistantPoint ? TEXT("no complete route") : TEXT("no projected point outside arrival radius"));
        }
    }
    return false;
}

void UEnemyAIBrainComponent::EndSeagrassPatrol(const TCHAR* Reason)
{
    if (!bSeagrassPatrolActive)
    {
        return;
    }
    if (bDebugNPCStrategy)
    {
        UE_LOG(LogTemp, Display, TEXT("[NPC Seagrass] %s end patch=%s goal=%s reason=%s"),
            *GetNameSafe(GetOwner()), *GetNameSafe(SeagrassPatrolPatch.Get()), *SeagrassPatrolGoal.ToCompactString(), Reason);
    }
    bSeagrassPatrolActive = false;
    bSeagrassGoalPassed = false;
    SeagrassPatrolPatch.Reset();
    SeagrassPatrolPath.Reset();
    bHasSteeringTargetLocation = false;
    bSpawnObjectivePassed = false;
    bRouteSampleValid = bRouteHasSegment = false;
    PlanDirection = FVector::ZeroVector;
    NextDashPlan = 0.0;
    NextDecisionTime = 0.0f;
    if (OwnerAIController && IsBattleActionBlocked())
    {
        OwnerAIController->StopMovement();
    }
    else
    {
        StopSwimPathKeepingVelocity();
    }
}

bool UEnemyAIBrainComponent::TickSeagrassPatrol()
{
    if (!bNPCStrategyEnabled || !OwnerPawn || !OwnerPawn->HasAuthority() || !OwnerAIController ||
        !IsNPCBattleInGame() || bPlanningFinalDuel || IsNPCVisionImpaired() || bWaitingForHook ||
        (CurrentMode != EEnemyAIMode::Wander && CurrentMode != EEnemyAIMode::SpawnMove))
    {
        EndSeagrassPatrol(TEXT("higher priority state"));
        return false;
    }
    if (CurrentMode == EEnemyAIMode::SpawnMove && HasActiveSpawnMoveGroup())
    {
        EndSeagrassPatrol(TEXT("active spawn resource"));
        return false;
    }

    const int32 Living = GetOfficialLivingCount();
    if (Living > 2 && (Living <= 6 || StrategyStagnation >= 0.55f) &&
        GetInitialPlanktonSupply() == EInitialPlanktonSupply::Established)
    {
        const int32 FieldCount = GetFieldPlanktonCount();
        const bool bLowSupply = FieldCount >= 0 && FieldCount < PlanktonPerFishForAbundance * Living;
        if (bLowSupply || StrategyStagnation >= 0.55f)
        {
            EndSeagrassPatrol(TEXT("enemy search takes priority: scarcity or stagnation"));
            return false;
        }
    }

    const double Now = GetWorld()->GetTimeSeconds();
    const FVector Here = OwnerPawn->GetActorLocation();
    const float ArrivalDistance = FMath::Max(125.0f, TargetReachedDistance);
    if (bSeagrassPatrolActive && !SeagrassPatrolPatch.IsValid())
    {
        EndSeagrassPatrol(TEXT("patch no longer available"));
    }
    const bool bNearGoal = FMath::Abs(Here.Z - SeagrassPatrolGoal.Z) <= FMath::Max(350.0f, ArrivalDistance) &&
        FVector::DistSquared2D(Here, SeagrassPatrolGoal) <= FMath::Square(ArrivalDistance);
    if (bSeagrassPatrolActive && (bNearGoal || bSeagrassGoalPassed))
    {
        LastSeagrassPatrolPatch = SeagrassPatrolPatch;
        EndSeagrassPatrol(TEXT("arrived; search next patch if no resource"));
        NextStrategyEvaluation = 0.0;
        NextSeagrassSearchAt = 0.0;
    }
    if (!bSeagrassPatrolActive)
    {
        if (Now < NextSeagrassSearchAt)
        {
            return false;
        }
        if (!SelectSeagrassPatrolGoal())
        {
            NextSeagrassSearchAt = Now + FMath::FRandRange(1.6f, 2.4f);
            if (bDebugNPCStrategy && !bSeagrassFallbackLogged)
            {
                bSeagrassFallbackLogged = true;
                UE_LOG(LogTemp, Display, TEXT("[NPC Seagrass] %s fallback: no reachable patch"), *GetNameSafe(GetOwner()));
            }
            return false;
        }
    }

    const int32 PreviousWaypoint = SeagrassWaypointIndex;
    while (SeagrassWaypointIndex < SeagrassPatrolPath.Num() - 1)
    {
        const FVector& Point = SeagrassPatrolPath[SeagrassWaypointIndex];
        if (FVector::DistSquared2D(Here, Point) > FMath::Square(ArrivalDistance) &&
            !HasPassedRoutePoint(Point, ArrivalDistance))
        {
            break;
        }
        ++SeagrassWaypointIndex;
    }
    if (PreviousWaypoint != SeagrassWaypointIndex)
    {
        NextSeagrassMoveAt = 0.0;
        PlanDirection = FVector::ZeroVector;
        NextDashPlan = 0.0;
    }
    if (CurrentMode == EEnemyAIMode::SpawnMove)
    {
        TargetLocation = SeagrassPatrolGoal;
    }

    const bool bFollowingPath = OwnerAIController->GetMoveStatus() == EPathFollowingStatus::Moving;
    if (Now >= NextSeagrassMoveAt || (!bHasSteeringTargetLocation && !bFollowingPath))
    {
        NextSeagrassMoveAt = Now + 0.65;
        const FVector Waypoint = SeagrassPatrolPath[SeagrassWaypointIndex];
        if (bUseForwardOnlyMovement || IsTunaFishForAI())
        {
            StopSwimPathKeepingVelocity();
            SteeringTargetLocation = Waypoint;
            bHasSteeringTargetLocation = true;
        }
        else if (!MoveByARuleToLocation(Waypoint))
        {
            SeagrassRetryAt.Add(SeagrassPatrolPatch, Now + 8.0);
            EndSeagrassPatrol(TEXT("unreachable: waypoint projection failed"));
            return false;
        }
    }
    return true;
}
