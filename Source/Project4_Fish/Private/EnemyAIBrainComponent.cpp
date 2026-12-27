#include "FishStartSlots.h"
#include "EnemyAIBrainComponent.h"

#include "AIController.h"
#include "HAL/PlatformTime.h"
#include "AITunaDashInterface.h"
#include "CollisionShape.h"
#include "Components/CapsuleComponent.h"
#include "DashWallBounceComponent.h"
#include "Engine/World.h"
#include "Engine/TargetPoint.h"
#include "Engine/CollisionProfile.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Navigation/PathFollowingComponent.h"
#include "EnemyAIAttackComponent.h"
#include "NavigationSystem.h"
#include "NavigationData.h"
#include "NavigationPath.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PhysicsVolume.h"
#include "Kismet/GameplayStatics.h"
#include "UObject/UnrealType.h"

#include "DrawDebugHelpers.h"


// =========================================================
// static変数定義
// =========================================================

namespace
{
constexpr ECollisionChannel FishObstacleChannel = ECC_GameTraceChannel1;
}

TMap<TWeakObjectPtr<AActor>, TArray<TWeakObjectPtr<UEnemyAIBrainComponent>>>
    UEnemyAIBrainComponent::TargetReservations;


// =========================================================
// Constructor
// =========================================================

UEnemyAIBrainComponent::UEnemyAIBrainComponent()
{
    PrimaryComponentTick.bCanEverTick = true;
}


// =========================================================
// BeginPlay
// =========================================================

void UEnemyAIBrainComponent::BeginPlay()
{
    Super::BeginPlay();

    OwnerPawn = Cast<APawn>(GetOwner());
    if (OwnerPawn && OwnerPawn->HasAuthority())
    {
        GetWorld()->GetSubsystem<UFishStartSlots>()->AssignStart(*OwnerPawn);
    }

    if (OwnerPawn)
    {
        OwnerAIController =
            Cast<AAIController>(OwnerPawn->GetController());
    }

    AIAttackComponent = GetOwner()
        ? GetOwner()->FindComponentByClass<UEnemyAIAttackComponent>()
        : nullptr;

    SetNextDecisionTime(0.1f, 0.5f);

    NextHookSearchTime = 0.0f;

    ResetStuckDetection();
    if (GetWorld())
    {
        NextObstacleProbeTime = GetWorld()->GetTimeSeconds() +
            FMath::FRandRange(0.0f, FMath::Max(0.03f, ObstacleProbeInterval));
    }

    LockAttackForSeconds(InitialAttackLockDuration);
}


// =========================================================
// TickComponent
// =========================================================

void UEnemyAIBrainComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    ReleaseCurrentTargetActor();
    RestoreForcedRecoveryCollision();
    Super::EndPlay(EndPlayReason);
}

void UEnemyAIBrainComponent::TickComponent(
    float DeltaTime,
    ELevelTick TickType,
    FActorComponentTickFunction* ThisTickFunction
)
{
    Super::TickComponent(
        DeltaTime,
        TickType,
        ThisTickFunction
    );

    AActor* OwnerActor = GetOwner();

    if (!OwnerActor || !OwnerActor->HasAuthority())
    {
        return;
    }

    if (!OwnerPawn)
    {
        OwnerPawn = Cast<APawn>(GetOwner());
    }

    OwnerAIController = OwnerPawn ? Cast<AAIController>(OwnerPawn->GetController()) : nullptr;

    if (!AIAttackComponent)
    {
        AIAttackComponent = GetOwner()
            ? GetOwner()->FindComponentByClass<UEnemyAIAttackComponent>()
            : nullptr;
    }

    RefreshFinalDuel();
    if (bPlanningFinalDuel)
    {
        SetPriorityUpgradeReturn(NAME_None, TEXT("final duel"));
    }
    TrackHealthForDamageEstimate();
    if (bNPCStrategyEnabled && !AwaitedPurchaseFish.IsNone())
    {
        ObserveNPCPurchaseOutcome();
    }
    if (IsBattleActionBlocked())
    {
        if (bRecoveringFromStuck)
        {
            FinishStuckRecovery(false);
        }
        ClearSwimRoute();
        ResetSwimVerification();
        ResetStuckWatchdog();
        ClearCollectionRoute(TEXT("battle lifecycle"));
        CollectionSamples.Reset();
        EndSeagrassPatrol(TEXT("battle lifecycle"));
        SetPriorityUpgradeReturn(NAME_None, TEXT("battle lifecycle"));
        ClearNPCVisionImpairment();
        if (bSortieActive && (ReadStrategyFlag(OwnerActor, TEXT("bAnimDead")) ||
            ReadStrategyFlag(OwnerActor, TEXT("bBattleEliminated"))))
        {
            CloseStrategySortie(true, INDEX_NONE);
        }
        LogFinalDuelStatus(TEXT("paused: battle lifecycle"));
        bEmergencyFleePending = false;
        if (TargetFishActor)
        {
            ReleaseCurrentTargetActor();
        }
        bRouteSampleValid = false;
        bRouteHasSegment = false;
        if (AIAttackComponent && (AIAttackComponent->IsAttacking() || AIAttackComponent->IsTunaDashActive()))
        {
            AIAttackComponent->StopDashForRecovery();
        }
        return;
    }

    if (ReadStrategyFlag(OwnerActor, TEXT("bFishChangeAnimation")))
    {
        ClearNPCVisionImpairment();
    }
    TickSortieLifecycle();
    if (!CanRunMovementRecovery())
    {
        LastBoredomPursuitSample = -1.0;
        LogFinalDuelStatus(TEXT("paused: movement disabled, suspended or no AI controller"));
        bRouteSampleValid = false;
        bRouteHasSegment = false;
        if (bRecoveringFromStuck)
        {
            FinishStuckRecovery(false);
        }
        ClearSwimRoute();
        ResetSwimVerification();
        ResetStuckDetection();
        ResetStuckWatchdog();
        bSteeringMovementRequested = false;
        return;
    }

    const auto* WallBounce = OwnerPawn->FindComponentByClass<UDashWallBounceComponent>();
    if (WallBounce && WallBounce->IsWallStunned())
    {
        LastBoredomPursuitSample = -1.0;
        LogFinalDuelStatus(TEXT("paused: wall stun"));
        if (bRecoveringFromStuck)
        {
            FinishStuckRecovery(false);
        }
        ResetSwimVerification();
        ResetStuckDetection();
        ResetStuckWatchdog();
        bSteeringMovementRequested = false;
        return;
    }

    CheckSwimProgress(DeltaTime);
    if (TickStuckWatchdog(DeltaTime))
    {
        LastBoredomPursuitSample = -1.0;
        return;
    }

    if (bForcedRecoveryActive)
    {
        LastBoredomPursuitSample = -1.0;
        LogFinalDuelStatus(TEXT("paused: forced recovery"));
        TickForcedRecovery();
        return;
    }

    if (bRecoveringFromStuck)
    {
        LastBoredomPursuitSample = -1.0;
        LogFinalDuelStatus(TEXT("paused: stuck recovery"));
        TickStuckRecovery(DeltaTime);
        return;
    }

    if (IsNPCVisionImpaired())
    {
        bRebasePursuit = true;
        LastBoredomPursuitSample = -1.0;
        ClearCollectionRoute(TEXT("vision impaired"));
        CollectionSamples.Reset();
        EndSeagrassPatrol(TEXT("vision impaired"));
        TickImpairedNPCMovement(DeltaTime);
        return;
    }
    UpdateNPCObservation();

    const bool bContinuousTuna = IsTunaFishForAI();
    if (bContinuousTuna && bSpecialMovementActive &&
        (!AIAttackComponent || !AIAttackComponent->IsTunaDashActive()) &&
        !ReadStrategyFlag(OwnerPawn, TEXT("bTunaDashing")))
    {
        SetSpecialMovementActive(false);
    }

    if (bPlanningFinalDuel)
    {
        bEmergencyFleePending = false;
        EmergencyFleeUntil = 0.0;
        const bool bNeedsDuelTarget = CurrentMode != EEnemyAIMode::Attack || TargetFishActor != FinalDuelOpponent.Get();
        if (bNeedsDuelTarget && AIAttackComponent &&
            (AIAttackComponent->IsCharging() || AIAttackComponent->IsTunaDashActive()))
        {
            // A stale charge or indefinitely sustained Tuna dash must not keep the old mode alive.
            AIAttackComponent->StopDashForRecovery();
        }
        if ((!bContinuousTuna && bSpecialMovementActive) ||
            (AIAttackComponent && AIAttackComponent->IsAttacking() && bNeedsDuelTarget))
        {
            LogFinalDuelStatus(TEXT("paused: finishing an active movement ability"));
        }
        else if (bNeedsDuelTarget)
        {
            ReserveTargetActor(FinalDuelOpponent.Get());
            SetAIMode(EEnemyAIMode::Attack);
            PlanDirection = FVector::ZeroVector;
            bHasSteeringTargetLocation = false;
            StopSwimPathKeepingVelocity();
            NextDashPlan = 0.0;
            SetNextDecisionTime(0.0f, 0.0f);
        }
    }

    TickRouteProgress();
    SampleDashOutcome();
    if (AIAttackComponent && AIAttackComponent->IsCharging())
    {
        LastBoredomPursuitSample = -1.0;
        TickMovingCharge(DeltaTime);
        return;
    }

    if (!bContinuousTuna && (bSpecialMovementActive || (AIAttackComponent &&
        (AIAttackComponent->IsAttacking() || AIAttackComponent->IsTunaDashActive()))))
    {
        LastBoredomPursuitSample = -1.0;
        bSteeringMovementRequested = false;
        EStuckMovement Movement = EStuckMovement::None;
        if (AIAttackComponent && !AIAttackComponent->IsCharging())
        {
            if (AIAttackComponent->IsTunaDashActive())
            {
                Movement = EStuckMovement::TunaDash;
            }
            else if (AIAttackComponent->IsDashing())
            {
                Movement = EStuckMovement::Dash;
            }
        }
        if (Movement == EStuckMovement::Dash || Movement == EStuckMovement::TunaDash)
        {
            TickDashSteering(DeltaTime, Movement == EStuckMovement::TunaDash);
        }
        UpdateStuckDetection(Movement);
        DrawVisionConeDebug();
        return;
    }

    if (!bPlanningFinalDuel && !TryEmergencyFlee() && bNPCStrategyEnabled)
    {
        TickNPCStrategy();
    }

    if (!TickSeagrassPatrol())
    {
        switch (CurrentMode)
        {
        case EEnemyAIMode::SpawnMove:
            TickSpawnMove(DeltaTime);
            break;
        case EEnemyAIMode::Devour:
            TickDevour(DeltaTime);
            break;
        case EEnemyAIMode::Attack:
            TickAttack(DeltaTime);
            break;
        case EEnemyAIMode::Wander:
            TickWander(DeltaTime);
            break;
        case EEnemyAIMode::Flee:
            TickFlee(DeltaTime);
            break;
        case EEnemyAIMode::GoToHook:
            TickGoToHook(DeltaTime);
            break;
        default:
            break;
        }
    }

    if (SwimDestination.IsSet() && !bSeagrassPatrolActive &&
        GetWorld()->GetTimeSeconds() >= NextSwimRouteCheck)
    {
        const FVector Final = SwimDestination.GetValue();
        ResolveSwimRoute(Final, CurrentMode == EEnemyAIMode::Devour || CurrentMode == EEnemyAIMode::Attack ||
            (CurrentMode == EEnemyAIMode::GoToHook && IsNearHook()));
    }
    if (CurrentMode == EEnemyAIMode::Devour && !bContinuousTuna && !SwimPath)
    {
        TryStartDevourDash();
    }

    if (bContinuousTuna && TickContinuousTunaMovement(DeltaTime))
    {
        UpdateStuckDetection(EStuckMovement::TunaDash);
        DrawVisionConeDebug();
        return;
    }

    if (!bContinuousTuna && (CurrentMode == EEnemyAIMode::Wander || CurrentMode == EEnemyAIMode::Flee ||
        CurrentMode == EEnemyAIMode::GoToHook || CurrentMode == EEnemyAIMode::SpawnMove))
    {
        const bool bFollowingPath = OwnerAIController->GetMoveStatus() == EPathFollowingStatus::Moving;
        if ((bHasSteeringTargetLocation || bFollowingPath || !PlanDirection.IsNearlyZero()) &&
            (CurrentMode != EEnemyAIMode::GoToHook || !IsNearHook()))
        {
            FVector Goal = bHasSteeringTargetLocation ? SteeringTargetLocation :
                (bFollowingPath ? OwnerAIController->GetImmediateMoveDestination() : PlanGoal);
            if (CurrentMode == EEnemyAIMode::SpawnMove && !bSeagrassPatrolActive && !bFollowingPath &&
                IsValid(TargetGroupActor) && (!bNPCStrategyEnabled || HasActiveSpawnMoveGroup()))
            {
                Goal = TargetGroupActor->GetActorLocation();
            }
            if (CurrentMode == EEnemyAIMode::GoToHook && IsHookTargetValid())
            {
                Goal = PriorityReturnWaypoint.Get(TargetHookActor->GetActorLocation());
            }
            AActor* Threat = CurrentMode == EEnemyAIMode::Flee ? GetFleeSourceActor() : nullptr;
            if (SwimPath && bHasSteeringTargetLocation)
            {
                Goal = SteeringTargetLocation;
            }
            TryPlannedDash(Goal, Threat, false, Threat != nullptr);
        }
    }

    const bool bDashNow = bSpecialMovementActive || (AIAttackComponent &&
        (AIAttackComponent->IsAttacking() || AIAttackComponent->IsTunaDashActive()));
    const bool bPathMoving = OwnerAIController->GetMoveStatus() == EPathFollowingStatus::Moving;
    const bool bHasSwimIntent = !bDashNow &&
        (((bHasSteeringTargetLocation || !PlanDirection.IsNearlyZero()) && bSteeringMovementRequested) || bPathMoving);
    UpdateStuckDetection(bHasSwimIntent ? EStuckMovement::Swim : EStuckMovement::None);
    if (bHasSwimIntent && !bRecoveringFromStuck && !bVerifySwim && bUseForcedRecovery &&
        OwnerPawn->GetVelocity().SizeSquared2D() >= FMath::Square(100.0f))
    {
        const float Now = GetWorld()->GetTimeSeconds();
        if (Now >= NextSwimLocationCheckTime)
        {
            NextSwimLocationCheckTime = Now + FMath::FRandRange(2.0f, 3.0f);
            const FVector Location = OwnerPawn->GetActorLocation();
            if (IsRecoverySwimLocation(Location, ECR_Block))
            {
                LastVerifiedSwimLocation = Location;
            }
        }
    }

    bSteeringMovementRequested = false;
    if (!bRecoveringFromStuck && !bDashNow &&
        (bHasSteeringTargetLocation || !PlanDirection.IsNearlyZero()))
    {
        const FVector SteeringGoal = PlanDirection.IsNearlyZero() ? SteeringTargetLocation :
            OwnerPawn->GetActorLocation() + PlanDirection * 650.0;
        MoveForwardOnlyToLocation(SteeringGoal, DeltaTime);
    }
    else if (!bRecoveringFromStuck && !bDashNow && bVerifySwim && !EscapeDirection.IsNearlyZero() &&
        GetWorld()->GetTimeSeconds() < EscapeUntil &&
        !(CurrentMode == EEnemyAIMode::GoToHook && IsNearHook()) &&
        (!bPlanningFinalDuel || IsFinalDuelOpponentReady()))
    {
        // Do not publish this temporary exit as a valid nav route or dash destination.
        MoveForwardOnlyToLocation(OwnerPawn->GetActorLocation() + EscapeDirection * 180.0, DeltaTime);
    }
    else if (!bRecoveringFromStuck && !bDashNow && bPathMoving && bUseObstacleAvoidance)
    {
        const FVector Goal = OwnerAIController->GetImmediateMoveDestination();
        const FVector Offset = Goal - OwnerPawn->GetActorLocation();
        const FVector Direction = Offset.GetSafeNormal2D();
        if (!Direction.IsNearlyZero())
        {
            UpdateObstacleAvoidance(Direction, Offset.Size2D());
            if (bUsingAvoidanceDirection && !CachedSwimDirection.IsNearlyZero())
            {
                StopSwimPathKeepingVelocity();
                SteeringTargetLocation = Goal;
                bHasSteeringTargetLocation = true;
                MoveForwardOnlyToLocation(Goal, DeltaTime);
            }
        }
    }
    DrawVisionConeDebug();
}


// =========================================================
// BPから呼ぶ公開関数
// =========================================================

void UEnemyAIBrainComponent::SetAIMode(
    EEnemyAIMode NewMode
)
{
    if (bPlanningFinalDuel && NewMode != EEnemyAIMode::Attack)
    {
        return;
    }

    if (
        NewMode == EEnemyAIMode::GoToHook
        && !bNPCStrategyEnabled && GetOwnerItemAmount() <= 0
    )
    {
        NewMode = EEnemyAIMode::Wander;
    }

    if (
        NewMode == EEnemyAIMode::Attack
        && !CanEnterAttackMode() && !bPlanningFinalDuel
    )
    {
        if (CurrentMode == EEnemyAIMode::GoToHook)
        {
            NewMode = EEnemyAIMode::GoToHook;
        }
        else
        {
            NewMode = EEnemyAIMode::Wander;
        }
    }

    if (CurrentMode == NewMode)
    {
        return;
    }

    if (
        CurrentMode == EEnemyAIMode::GoToHook
        && NewMode == EEnemyAIMode::Attack
    )
    {
        bReturnToGoToHookAfterAttack = true;
    }

    const bool bKeepCollectionTransit = NewMode == EEnemyAIMode::Devour &&
        (CurrentMode == EEnemyAIMode::Wander || CurrentMode == EEnemyAIMode::SpawnMove);
    if (!bKeepCollectionTransit && AIAttackComponent && AIAttackComponent->IsAttacking())
    {
        AIAttackComponent->CancelDashAttack();
    }
    if (CurrentMode == EEnemyAIMode::Devour)
    {
        ClearCollectionRoute(TEXT("mode changed"));
    }

    if (bSeagrassPatrolActive)
    {
        const TCHAR* Reason = NewMode == EEnemyAIMode::Devour ? TEXT("resource selected") :
            NewMode == EEnemyAIMode::Attack ? TEXT("attack selected") :
            NewMode == EEnemyAIMode::Flee ? TEXT("flee selected") :
            NewMode == EEnemyAIMode::GoToHook ? TEXT("return selected") : TEXT("mode changed");
        EndSeagrassPatrol(Reason);
    }
    if (NewMode != EEnemyAIMode::GoToHook)
    {
        SetPriorityUpgradeReturn(NAME_None, NewMode == EEnemyAIMode::Flee ? TEXT("survival or evasion") : TEXT("mode changed"));
    }
    ClearSwimRoute();
    bHasSteeringTargetLocation = false;
    CurrentMode = NewMode;
    bSpawnObjectivePassed = false;
    PlanDirection = FVector::ZeroVector;
    NextDashPlan = 0.0;
    LastPursuitProgressAt = 0.0;

    SetNextDecisionTime(0.05f, 0.15f);

    switch (CurrentMode)
    {
    case EEnemyAIMode::Wander:
    {
        TargetPlanktonActor = nullptr;

        ReleaseCurrentTargetActor();

        bReturnToGoToHookAfterAttack = false;

        break;
    }

    case EEnemyAIMode::SpawnMove:
    {
        TargetPlanktonActor = nullptr;

        ReleaseCurrentTargetActor();

        break;
    }

    case EEnemyAIMode::Devour:
    {
        ReleaseCurrentTargetActor();
        StopSwimPathKeepingVelocity();
        break;
    }

    case EEnemyAIMode::Attack:
    {
        TargetPlanktonActor = nullptr;

        if (!bPlanningFinalDuel)
        {
            TryChangeFishOnAttackMode();
        }

        if (!IsTargetFishValid())
        {
            SelectNearestAttackTarget();
        }

        break;
    }

    case EEnemyAIMode::Flee:
    {
        TargetPlanktonActor = nullptr;

        ReleaseCurrentTargetActor();

        if (
            AIAttackComponent
            && AIAttackComponent->IsAttacking()
        )
        {
            AIAttackComponent->CancelDashAttack();
        }

        if (OwnerAIController)
        {
            StopSwimPathKeepingVelocity();
        }

        bHasSteeringTargetLocation = false;

        SetNextDecisionTime(0.05f, 0.15f);

        break;
    }

    case EEnemyAIMode::GoToHook:
    {
        TargetPlanktonActor = nullptr;

        ReleaseCurrentTargetActor();

        bReturnToGoToHookAfterAttack = false;
        bWaitingForHook = false;

        if (IsHookTargetValid())
        {
            TargetLocation =
                TargetHookActor->GetActorLocation();
        }
        else
        {
            TargetHookActor = nullptr;
            bHasSteeringTargetLocation = false;

            RequestActiveHookSearch();
        }

        break;
    }

    default:
        break;
    }

    // =========================================================
    // モードへ入った瞬間のダッシュ判定
    // =========================================================

    TryStartModeEntryDash(CurrentMode);
}


void UEnemyAIBrainComponent::SetCollectItemGroupTarget(
    AActor* NewGroupActor
)
{
    if (!NewGroupActor)
    {
        return;
    }

    AActor* OwnerActor = GetOwner();

    if (!OwnerActor || !OwnerActor->HasAuthority())
    {
        return;
    }

    if (
        bNPCStrategyEnabled || CurrentMode != EEnemyAIMode::Wander
        || bWaitingForHook
    )
    {
        return;
    }

    TargetGroupActor = NewGroupActor;

    TargetLocation =
        NewGroupActor->GetActorLocation();

    SetAIMode(EEnemyAIMode::SpawnMove);
}


void UEnemyAIBrainComponent::SetHookTarget(
    AActor* NewHookActor
)
{
    AActor* OwnerActor = GetOwner();

    if (!OwnerActor || !OwnerActor->HasAuthority())
    {
        return;
    }

    if (!IsValid(NewHookActor))
    {
        return;
    }

    if (!bNPCStrategyEnabled && GetOwnerItemAmount() <= 0)
    {
        TargetHookActor = nullptr;
        bWaitingForHook = false;
        bHasSteeringTargetLocation = false;

        SetAIMode(EEnemyAIMode::Wander);

        return;
    }

    TargetHookActor = NewHookActor;

    if (!IsHookTargetValid())
    {
        TargetHookActor = nullptr;
        if (!bNPCStrategyEnabled || CurrentMode == EEnemyAIMode::GoToHook)
        {
            bWaitingForHook = true;
            bHasSteeringTargetLocation = false;
            SetAIMode(EEnemyAIMode::Wander);
        }

        return;
    }

    if (bNPCStrategyEnabled && CurrentMode != EEnemyAIMode::GoToHook)
    {
        return;
    }

    TargetLocation =
        TargetHookActor->GetActorLocation();

    bWaitingForHook = false;

    ResetStuckDetection();

    if (CurrentMode != EEnemyAIMode::GoToHook)
    {
        SetAIMode(EEnemyAIMode::GoToHook);
    }
}


void UEnemyAIBrainComponent::NotifyPlanktonCollected()
{
    AActor* OwnerActor = GetOwner();

    if (!OwnerActor || !OwnerActor->HasAuthority())
    {
        return;
    }

    const int32 OwnerItemAmount =
        GetOwnerItemAmount();

    if (OwnerItemAmount != EatenPlanktonCount || OwnerItemAmount > 0)
    {
        EatenPlanktonCount = OwnerItemAmount;
    }
    else
    {
        EatenPlanktonCount++;
    }

    RefreshFinalDuel();
    if (bPlanningFinalDuel || IsBattleFinished())
    {
        return;
    }

    if (bHasCollectionRoute && CurrentMode == EEnemyAIMode::Devour)
    {
        ++CollectionActualItems;
    }
    if (bNPCStrategyEnabled)
    {
        if (CurrentMode == EEnemyAIMode::SpawnMove)
        {
            SetAIMode(EEnemyAIMode::Devour);
        }
        return;
    }

    if (ShouldForceGoToHook())
    {
        SetAIMode(EEnemyAIMode::GoToHook);
        return;
    }

    if (TryChance(DevourAttackChance))
    {
        SetAIMode(EEnemyAIMode::Attack);
        return;
    }

    if (TryGoToHookByPlanktonCount())
    {
        SetAIMode(EEnemyAIMode::GoToHook);
        return;
    }

    if (CurrentMode == EEnemyAIMode::SpawnMove)
    {
        SetAIMode(EEnemyAIMode::Devour);
    }
}


void UEnemyAIBrainComponent::ResetAICarryState()
{
    AActor* OwnerActor = GetOwner();

    if (!OwnerActor || !OwnerActor->HasAuthority())
    {
        return;
    }

    ClearSwimRoute();
    ResetSwimVerification();
    ResetStuckWatchdog();
    LastActionableContact = -1.0;
    NextHookRouteRetry = 0.0;
    if (bRecoveringFromStuck || bForcedRecoveryActive)
    {
        FinishStuckRecovery(false);
    }
    StuckRecoveryFailures = 0;
    LastNormalEscapeTime = -BIG_NUMBER;

    EatenPlanktonCount = 0;
    ResetBoredom();
    if (bSortieActive)
    {
        // A lifecycle reset without a completed goal is a failed sortie, even when no death event is wired.
        CloseStrategySortie(true, INDEX_NONE);
    }
    bRouteSampleValid = false;
    bRouteHasSegment = false;
    bSpawnObjectivePassed = false;
    RouteDashSuppressedUntil = 0.0;
    StrategyHookRetryAfter = 0.0;
    PursuitTarget.Reset();
    DeferredPursuitTarget.Reset();
    LastStrategyActivityAt = -1.0;
    StrategyStagnation = 0.0f;
    NextHealthSampleAt = 0.0;
    LastHealthSample = -1.0f;
    LastHealthSampleMax = 0.0f;
    RecentDamageEstimate = 0.0f;
    RecentDamageAt = -1.0;
    PreviousDamageAt = -1.0;
    RecentDamageCauser.Reset();
    PreviousDamageCauser.Reset();
    LastDamageCauser = nullptr;
    bEmergencyFleePending = false;
    EmergencyFleeUntil = 0.0;
    bHasPreviousExplorationGoal = false;

    bWaitingForHook = false;

    TargetHookActor = nullptr;
    TargetGroupActor = nullptr;
    TargetPlanktonActor = nullptr;

    ReleaseCurrentTargetActor();

    bHasSteeringTargetLocation = false;

    if (
        AIAttackComponent
        && AIAttackComponent->IsAttacking()
    )
    {
        AIAttackComponent->CancelDashAttack();
    }

    if (OwnerAIController)
    {
        OwnerAIController->StopMovement();
    }

    ResetStuckDetection();

    SetAIMode(EEnemyAIMode::Wander);
}


void UEnemyAIBrainComponent::NotifyDamaged(
    float CurrentHP,
    float MaxHP,
    AActor* DamageCauser
)
{
    AActor* OwnerActor = GetOwner();

    if (!OwnerActor || !OwnerActor->HasAuthority())
    {
        return;
    }

    RefreshFinalDuel();
    if (bPlanningFinalDuel || IsNPCVisionImpaired() || IsBattleActionBlocked() || !GetWorld() || CurrentHP <= 0.0f || MaxHP <= 0.0f)
    {
        return;
    }

    if (IsValid(DamageCauser) && DamageCauser != OwnerActor &&
        ReadStrategyNumber(DamageCauser, TEXT("HP"), -1.0) > 0.0)
    {
        const double Now = GetWorld()->GetTimeSeconds();
        const float HPLoss = LastHealthSample >= 0.0f && FMath::IsNearlyEqual(LastHealthSampleMax, MaxHP) ?
            FMath::Max(0.0f, LastHealthSample - CurrentHP) : 0.0f;
        RecentDamageEstimate = HPLoss > 0.0f ? HPLoss : 0.70f * GetKnownAttackPower(DamageCauser);
        if (RecentDamageCauser.Get() != DamageCauser)
        {
            PreviousDamageCauser = RecentDamageCauser;
            PreviousDamageAt = RecentDamageAt;
        }
        LastHealthSample = CurrentHP;
        LastHealthSampleMax = MaxHP;
        RecentDamageCauser = DamageCauser;
        RecentDamageAt = Now;
        LastDamageCauser = DamageCauser;
        bEmergencyFleePending = true;
        if (TryEmergencyFlee())
        {
            return;
        }
    }

    if (bNPCStrategyEnabled || bEmergencyFleePending)
    {
        NextStrategyEvaluation = 0.0;
        return;
    }

    LastDamageCauser = DamageCauser;

    if (
        IsAttackLocked()
        && bDisableAttackReactionDuringAttackLock
    )
    {
        if (
            AIAttackComponent
            && AIAttackComponent->IsAttacking()
        )
        {
            AIAttackComponent->CancelDashAttack();
        }

        bHasSteeringTargetLocation = false;

        if (bReturnToGoToHookAfterAttack)
        {
            ReturnFromAttack();
        }
        else
        {
            SetAIMode(EEnemyAIMode::Wander);
        }

        return;
    }

    if (MaxHP <= KINDA_SMALL_NUMBER)
    {
        return;
    }

    const float HpRate =
        CurrentHP / MaxHP;

    if (HpRate < LowHpFleeThreshold)
    {
        if (TryChance(LowHpFleeChance))
        {
            SetAIMode(EEnemyAIMode::Flee);
            return;
        }

        if (IsValidAttackCandidate(DamageCauser))
        {
            ReserveTargetActor(DamageCauser);
            SetAIMode(EEnemyAIMode::Attack);
            return;
        }

        ReleaseCurrentTargetActor();
        SetAIMode(EEnemyAIMode::Wander);
        return;
    }

    if (HpRate < MidHpFleeThreshold)
    {
        if (TryChance(MidHpFleeChance))
        {
            SetAIMode(EEnemyAIMode::Flee);
            return;
        }

        if (IsValidAttackCandidate(DamageCauser))
        {
            ReserveTargetActor(DamageCauser);
            SetAIMode(EEnemyAIMode::Attack);
            return;
        }

        ReleaseCurrentTargetActor();
        SetAIMode(EEnemyAIMode::Wander);
        return;
    }

    if (IsValidAttackCandidate(DamageCauser))
    {
        ReserveTargetActor(DamageCauser);
        SetAIMode(EEnemyAIMode::Attack);
        return;
    }

    ReleaseCurrentTargetActor();
    SetAIMode(EEnemyAIMode::Wander);
}


void UEnemyAIBrainComponent::TrackHealthForDamageEstimate()
{
    const double Now = GetWorld()->GetTimeSeconds();
    if (Now < NextHealthSampleAt)
    {
        return;
    }
    NextHealthSampleAt = Now + 0.20;
    LastHealthSample = ReadStrategyNumber(GetOwner(), TEXT("HP"), -1.0);
    LastHealthSampleMax = ReadStrategyNumber(GetOwner(), TEXT("MaxHP"));
}

float UEnemyAIBrainComponent::GetKnownAttackPower(AActor* Fish) const
{
    if (!IsValid(Fish))
    {
        return 0.0f;
    }

    const float BlueprintPower = ReadStrategyNumber(Fish, TEXT("Maximum Attack Power"));
    if (Fish->Implements<UAITunaDashInterface>() && IAITunaDashInterface::Execute_IsAITuna(Fish))
    {
        return FMath::Max(0.0f, BlueprintPower);
    }
    if (const auto* Attack = Fish->FindComponentByClass<UEnemyAIAttackComponent>())
    {
        return FMath::Max(0.0f, Attack->MaximumAttackPower);
    }
    return FMath::Max(0.0f, BlueprintPower);
}

float UEnemyAIBrainComponent::EstimateSurvivalRisk(AActor* Threat, float CurrentHP, float MaxHP, float& OutFinisher,
    int32& OutThreatCount) const
{
    OutFinisher = 0.0f;
    OutThreatCount = 0;
    if (!IsValid(Threat) || !OwnerPawn || CurrentHP <= 0.0f || MaxHP <= 0.0f)
    {
        return 0.0f;
    }

    const double Now = GetWorld()->GetTimeSeconds();
    const bool bRecent = RecentDamageAt >= 0.0 && Now - RecentDamageAt <= RecentDamageWindow;
    const double RadiusSquared = FMath::Square(FMath::Max(100.0f, SurvivalThreatRadius));
    const FVector Here = OwnerPawn->GetActorLocation();
    const auto IsClose = [&Here, RadiusSquared](const AActor* Fish)
    {
        return FVector::DistSquared2D(Here, Fish->GetActorLocation()) <= RadiusSquared;
    };

    const float PrimaryPower = GetKnownAttackPower(Threat);
    const bool bRecentPrimary = bRecent && Threat == RecentDamageCauser.Get();
    const bool bClear = HasClearAttackSightline(Threat);
    const float PrimaryHit = (bRecentPrimary || (IsClose(Threat) && bClear)) ? 0.90f * PrimaryPower : 0.35f * PrimaryPower;
    float ExpectedIncoming = FMath::Max(PrimaryHit, bRecentPrimary ? RecentDamageEstimate : 0.0f);
    if (ExpectedIncoming > 0.0f)
    {
        ++OutThreatCount;
    }

    // A secondary attacker is known from recent contact or a nearby visible reservation holder.
    TArray<AActor*, TInlineAllocator<4>> Secondary;
    const auto AddSecondary = [&Secondary, Threat, &IsClose, this](AActor* Fish, bool bRecentHit)
    {
        if (IsValid(Fish) && Fish != Threat && Fish != OwnerPawn && IsClose(Fish) &&
            ReadStrategyNumber(Fish, TEXT("HP")) > 0.0 && (bRecentHit || HasClearAttackSightline(Fish)))
        {
            Secondary.AddUnique(Fish);
        }
    };
    if (bRecent)
    {
        AddSecondary(RecentDamageCauser.Get(), true);
    }
    if (PreviousDamageAt >= 0.0 && Now - PreviousDamageAt <= RecentDamageWindow)
    {
        AddSecondary(PreviousDamageCauser.Get(), true);
    }
    if (const auto* Attackers = TargetReservations.Find(TWeakObjectPtr<AActor>(GetOwner())))
    {
        for (const auto& Entry : *Attackers)
        {
            const auto* AttackerBrain = Entry.Get();
            if (AttackerBrain && AttackerBrain->IsActiveAttackReservation(GetOwner()))
            {
                AddSecondary(AttackerBrain->GetOwner(), false);
            }
        }
    }

    float Largest = 0.0f;
    float NextLargest = 0.0f;
    for (AActor* Fish : Secondary)
    {
        const float Power = GetKnownAttackPower(Fish);
        if (Power > 0.0f)
        {
            ++OutThreatCount;
            NextLargest = FMath::Max(NextLargest, FMath::Min(Largest, Power));
            Largest = FMath::Max(Largest, Power);
        }
    }
    ExpectedIncoming += 0.55f * Largest + 0.30f * NextLargest;

    const float ThreatHP = ReadStrategyNumber(Threat, TEXT("HP"));
    if (bClear && IsClose(Threat) && ThreatHP > 0.0f)
    {
        const float EffectiveStrike = GetKnownAttackPower(OwnerPawn) * 0.80f;
        const float DistanceFactor = 1.0f - 0.55f *
            FMath::Clamp(static_cast<float>(FVector::Dist2D(Here, Threat->GetActorLocation()) / FMath::Sqrt(RadiusSquared)), 0.0f, 1.0f);
        OutFinisher = FMath::Clamp(EffectiveStrike / ThreatHP, 0.0f, 1.0f) * DistanceFactor;
    }
    const float CarryRisk = 0.16f * FMath::Clamp(GetOwnerItemAmount() / 40.0f, 0.0f, 1.0f);
    return FMath::Max(0.0f, ExpectedIncoming / CurrentHP + CarryRisk - 0.22f * OutFinisher);
}

bool UEnemyAIBrainComponent::TryEmergencyFlee()
{
    if (!bEmergencyFleePending || !GetOwner() || !GetOwner()->HasAuthority() || bPlanningFinalDuel || !GetWorld())
    {
        return false;
    }
    const double Now = GetWorld()->GetTimeSeconds();
    AActor* Threat = RecentDamageCauser.Get();
    if (!IsValid(Threat) || RecentDamageAt < 0.0 || Now - RecentDamageAt > RecentDamageWindow ||
        ReadStrategyNumber(Threat, TEXT("HP")) <= 0.0)
    {
        bEmergencyFleePending = false;
        return false;
    }

    const float HP = ReadStrategyNumber(GetOwner(), TEXT("HP"));
    const float MaxHP = ReadStrategyNumber(GetOwner(), TEXT("MaxHP"));
    if (HP <= 0.0f || MaxHP <= 0.0f || IsBattleActionBlocked())
    {
        bEmergencyFleePending = false;
        return false;
    }

    if (!OwnerPawn)
    {
        return false;
    }

    float Finisher = 0.0f;
    int32 ThreatCount = 0;
    const float Danger = EstimateSurvivalRisk(Threat, HP, MaxHP, Finisher, ThreatCount);
    const bool bShouldFlee = Danger >= EmergencyFleeRiskThreshold;
    const auto* WallBounce = GetOwner()->FindComponentByClass<UDashWallBounceComponent>();
    const auto* Character = Cast<ACharacter>(OwnerPawn);
    const auto* Movement = Character ? Character->GetCharacterMovement() : nullptr;
    const bool bMovementBusy = !CanRunMovementRecovery() || !Movement || !Movement->IsComponentTickEnabled() ||
        bRecoveringFromStuck || IsForcedRecoveryActive() ||
        bSpecialMovementActive || (WallBounce && WallBounce->IsWallStunned()) ||
        (AIAttackComponent && (AIAttackComponent->IsAttacking() || AIAttackComponent->IsTunaDashActive()));
    if (bDebugNPCStrategy && (Now >= NextEmergencyLogAt || (bShouldFlee && !bMovementBusy)))
    {
        NextEmergencyLogAt = Now + 0.75;
        UE_LOG(LogTemp, Display, TEXT("[NPC Survival] %s threat=%s hp=%.0f/%.0f recentEstimate=%.1f threats=%d carried=%d finisher=%.2f deathRisk=%.2f decision=%s"),
            *GetNameSafe(GetOwner()), *GetNameSafe(Threat), HP, MaxHP, RecentDamageEstimate, ThreatCount,
            GetOwnerItemAmount(), Finisher, Danger, bShouldFlee ?
                    (bMovementBusy ? TEXT("flee deferred: movement or lifecycle busy") : TEXT("emergency flee")) :
                    TEXT("keep evaluating"));
    }
    bEmergencyFleePending = bShouldFlee && bMovementBusy;
    if (!bShouldFlee || bMovementBusy)
    {
        return false;
    }

    LastDamageCauser = Threat;
    EmergencyFleeUntil = Now + EmergencyFleeHoldSeconds;
    SetAIMode(EEnemyAIMode::Flee);
    if (CurrentMode == EEnemyAIMode::Flee)
    {
        SetNextDecisionTime(0.0f, 0.0f);
        return true;
    }
    return false;
}


void UEnemyAIBrainComponent::NotifyAttackHit(
    AActor* HitActor,
    float CurrentHP,
    float MaxHP,
    bool bHitActorBecameFlee
)
{
    AActor* OwnerActor = GetOwner();

    if (!OwnerActor || !OwnerActor->HasAuthority())
    {
        return;
    }

    RefreshFinalDuel();
    if (!bPlanningFinalDuel && bNPCDashPurposeCaptured && NPCDashStartMode != EEnemyAIMode::Attack)
    {
        NoteIncidentalDashContact(HitActor);
        return;
    }

    if (bPlanningFinalDuel || IsNPCVisionImpaired() || IsNPCManagingTunaMovement() || IsBattleFinished() ||
        (CurrentMode == EEnemyAIMode::Flee && GetWorld()->GetTimeSeconds() < EmergencyFleeUntil))
    {
        return;
    }

    if (MaxHP <= KINDA_SMALL_NUMBER)
    {
        ReleaseCurrentTargetActor();

        ReturnFromAttack();

        return;
    }

    const float HpRate =
        CurrentHP / MaxHP;


    // =========================================================
    // HPが十分ある場合は攻撃継続
    // =========================================================

    if (HpRate >= AttackContinueHpRate)
    {
        if (IsValidAttackCandidate(HitActor))
        {
            ReserveTargetActor(HitActor);
        }
        else
        {
            ReleaseCurrentTargetActor();
        }


        // =========================================================
        // 同じ魚への攻撃継続時、退避ダッシュ予約
        // =========================================================
        //
        // この時点ではまだ攻撃ダッシュ中の可能性が高い。
        // そのため、ここでは退避ダッシュそのものは開始しない。
        //
        // 50%抽選だけ行い、
        // 元のダッシュ終了後にTickAttackから実行する。
        // =========================================================

        if (
            IsTargetFishValid()
            && CanSeeFishActor(TargetFishActor)
            && TryChance(AttackRetreatDashChance)
        )
        {
            bPendingAttackRetreatDash = true;
        }


        SetNextDecisionTime(
            AttackContinueDelayMin,
            AttackContinueDelayMax
        );


        SetAIMode(EEnemyAIMode::Attack);

        return;
    }


    // =========================================================
    // 相手が逃走した場合
    // 一定確率で追撃
    // =========================================================

    if (HitActor && bHitActorBecameFlee)
    {
        if (TryChance(ChaseFleeTargetChance))
        {
            if (IsValidAttackCandidate(HitActor))
            {
                ReserveTargetActor(HitActor);

                ChaseEndTime =
                    GetWorld()
                    ? GetWorld()->GetTimeSeconds()
                        + FMath::FRandRange(
                            ChaseFleeTimeMin,
                            ChaseFleeTimeMax
                        )
                    : 0.0f;

                SetNextDecisionTime(
                    AttackContinueDelayMin,
                    AttackContinueDelayMax
                );

                SetAIMode(EEnemyAIMode::Attack);

                return;
            }
        }
    }


    // =========================================================
    // 攻撃終了
    // =========================================================

    ReleaseCurrentTargetActor();

    ReturnFromAttack();
}


bool UEnemyAIBrainComponent::TryCancelAttackByBoredom()
{
    // =========================================================
    // 最大飽き確率を0～1へ制限
    // =========================================================

    const float ClampedMaxBoredomChance =
        FMath::Clamp(
            MaxBoredomChance,
            0.0f,
            1.0f
        );


    // =========================================================
    // 今回の攻撃分、飽きを加算
    // =========================================================

    if (!bNPCStrategyEnabled)
    {
        CurrentBoredomChance = FMath::Clamp(CurrentBoredomChance + FMath::Max(0.0f, BoredomIncreasePerAttack),
            0.0f, ClampedMaxBoredomChance);
    }


    // =========================================================
    // 飽き0なら何もしない
    // =========================================================

    if (CurrentBoredomChance <= 0.0f || (bNPCStrategyEnabled && CurrentBoredomChance < StrategyBoredomThreshold))
    {
        return false;
    }


    // =========================================================
    // CurrentBoredomChanceそのものを
    // 攻撃キャンセル確率として使用
    // =========================================================

    if (!TryChance(CurrentBoredomChance))
    {
        return false;
    }


    // =========================================================
    // 飽き判定成功
    // =========================================================

    if (!bNPCStrategyEnabled)
    {
        ResetBoredom();
    }

    if (OwnerAIController)
    {
        StopSwimPathKeepingVelocity();
    }


    bHasSteeringTargetLocation = false;


    // =========================================================
    // 2～6秒など、設定範囲からランダム
    // =========================================================

    const float MinCooldown =
        FMath::Max(
            0.0f,
            FMath::Min(
                BoredomCooldownMin,
                BoredomCooldownMax
            )
        );


    const float MaxCooldown =
        FMath::Max(
            MinCooldown,
            FMath::Max(
                BoredomCooldownMin,
                BoredomCooldownMax
            )
        );


    const float CooldownDuration =
        FMath::FRandRange(
            MinCooldown,
            MaxCooldown
        );


    /*
     * CurrentModeはこの時点でAttack。
     *
     * LockAttackForSeconds()内部で、
     *
     * - 攻撃キャンセル
     * - ターゲット解除
     * - ReturnFromAttack()
     *
     * が行われる。
     *
     * GoToHookからAttackへ来ていた場合は
     * GoToHookへ戻る。
     *
     * 通常AttackならWanderへ戻る。
     */
    if (bNPCStrategyEnabled && bDebugNPCStrategy)
    {
        UE_LOG(LogTemp, Display, TEXT("[NPC Boredom] %s break ineffective attack cooldown=%.2fs value=%.2f"),
            *GetNameSafe(GetOwner()), CooldownDuration, CurrentBoredomChance);
    }
    LockAttackForSeconds(CooldownDuration);

    return true;
}


void UEnemyAIBrainComponent::ResetBoredom()
{
    CurrentBoredomChance = 0.0f;
    bBoredomAttackWindow = false;
    bBoredomWindowHit = false;
    LastProductiveAttackAt = -1.0;
    LastBoredomPursuitSample = -1.0;
    LastBoredomOpponent.Reset();
    LastBoredomHitsToDefeat = 0;
    NextEasierTargetReliefAt = 0.0;
}


void UEnemyAIBrainComponent::LockAttackForSeconds(
    float Duration
)
{
    if (!GetWorld())
    {
        return;
    }

    if (Duration <= 0.0f)
    {
        return;
    }

    RefreshFinalDuel();
    if (bPlanningFinalDuel)
    {
        return;
    }

    const float NewEndTime =
        GetWorld()->GetTimeSeconds() + Duration;

    AttackLockEndTime =
        FMath::Max(
            AttackLockEndTime,
            NewEndTime
        );

    if (CurrentMode == EEnemyAIMode::Attack)
    {
        if (
            AIAttackComponent
            && AIAttackComponent->IsAttacking()
        )
        {
            AIAttackComponent->CancelDashAttack();
        }

        ReleaseCurrentTargetActor();

        bHasSteeringTargetLocation = false;

        ReturnFromAttack();
    }
}


bool UEnemyAIBrainComponent::IsAttackLocked() const
{
    if (!GetWorld())
    {
        return false;
    }

    return
        GetWorld()->GetTimeSeconds()
        < AttackLockEndTime;
}


bool UEnemyAIBrainComponent::IsWaitingForHook() const
{
    return bWaitingForHook;
}


// =========================================================
// モード別Tick
// =========================================================

void UEnemyAIBrainComponent::TickWander(
    float DeltaTime
)
{
    if (bWaitingForHook && GetWorld())
    {
        const float CurrentTime =
            GetWorld()->GetTimeSeconds();

        if (CurrentTime >= NextHookSearchTime)
        {
            RequestActiveHookSearch();

            if (CurrentMode != EEnemyAIMode::Wander)
            {
                return;
            }
        }
    }

    if (!ShouldMakeDecision())
    {
        return;
    }

    if (
        !bWaitingForHook
        && ShouldForceGoToHook()
    )
    {
        SetAIMode(EEnemyAIMode::GoToHook);
        return;
    }

    if (!bNPCStrategyEnabled && !bWaitingForHook)
    {
        if (
            !IsAttackLocked()
            || !bDisableWanderDetectDuringAttackLock
        )
        {
            if (TryDetectEnemyInWander())
            {
                return;
            }
        }
    }

    if (!bSearchInProgress && SwimPath && bHasSteeringTargetLocation &&
        SwimDestination.IsSet() && FVector::Dist2D(OwnerPawn->GetActorLocation(),
            SwimDestination.GetValue()) > FMath::Max(100.0f, AcceptanceRadius))
    {
        SetNextDecisionTime(0.3f, 0.5f);
        return;
    }
    const float RandomValue =
        FMath::FRand();

    WatchdogWanderWaitUntil = 0.0f;
    if (!bSearchInProgress && !bVerifySwim && RandomValue < 0.1f &&
        PlanDirection.IsNearlyZero() && StrategyStagnation <= 0.0f)
    {
        ClearSwimRoute();
        StopSwimPathKeepingVelocity();
        LogSwimInput(TEXT("wander pause; braking by movement component"), FVector::ZeroVector, 0.0f);
        bHasSteeringTargetLocation = false;

        SetNextDecisionTime(
            WanderWaitMin,
            WanderWaitMax
        );
        WatchdogWanderWaitUntil = NextDecisionTime;

        return;
    }

    const bool bMoved = TryActiveEnemySearch() || MoveToRandomLocation();

    if (bMoved)
    {
        SetNextDecisionTime(
            WanderWaitMin,
            WanderWaitMax
        );
    }
    else
    {
        ClearSwimRoute();
        bHasSteeringTargetLocation = false;

        SetNextDecisionTime(0.5f, 1.0f);
    }
}


void UEnemyAIBrainComponent::TickSpawnMove(
    float DeltaTime
)
{
    if (bNPCStrategyEnabled && !HasActiveSpawnMoveGroup())
    {
        TickWander(DeltaTime);
        return;
    }
    if (!ShouldMakeDecision())
    {
        return;
    }

    if (IsValid(TargetGroupActor))
    {
        TargetLocation =
            TargetGroupActor->GetActorLocation();
    }

    if (!bNPCStrategyEnabled && TryChance(SpawnMoveAttackChance))
    {
        SetAIMode(EEnemyAIMode::Attack);
        return;
    }

    if (IsNearTargetLocation())
    {
        bHasSteeringTargetLocation = false;

        SetAIMode(EEnemyAIMode::Devour);
        return;
    }

    const bool bMoved =
        MoveByARuleToLocation(TargetLocation);

    if (bMoved)
    {
        SetNextDecisionTime(0.3f, 0.6f);
    }
    else
    {
        bHasSteeringTargetLocation = false;

        SetNextDecisionTime(0.5f, 1.0f);
    }
}


void UEnemyAIBrainComponent::TickDevour(float DeltaTime)
{
    if (!ShouldMakeDecision())
    {
        return;
    }
    if (ShouldForceGoToHook())
    {
        SetAIMode(EEnemyAIMode::GoToHook);
        return;
    }

    if (UpdateCollectionRoute(StrategyCollectGroup.Get()))
    {
        TargetLocation = CollectionRouteGoal;
        if (!ResolveSwimRoute(TargetLocation, true))
        {
            ClearCollectionRoute(TEXT("no complete route"));
            ClearSwimRoute();
        }
    }
    else if (AActor* Item = StrategyCollectGroup.IsValid() ? FindItemInStrategyGroup() : FindNearestPlankton())
    {
        if (ResolveSwimRoute(Item->GetActorLocation(), true))
        {
            TargetLocation = Item->GetActorLocation();
            TargetPlanktonActor = Item;
        }
        else
        {
            ClearSwimRoute();
            UnreachableCollectGroup = StrategyCollectGroup;
            UnreachableCollectGroupUntil = GetWorld()->GetTimeSeconds() + 5.0;
            StrategyCollectGroup.Reset();
            StrategyCollectItem.Reset();
            NextGroupEvaluationAt = 0.0;
            bHasSteeringTargetLocation = false;
        }
    }
    else
    {
        ClearSwimRoute();
        bHasSteeringTargetLocation = false;
        SetAIMode(bNPCStrategyEnabled ? EEnemyAIMode::Wander : EEnemyAIMode::Attack);
        return;
    }
    SetNextDecisionTime(0.25f, 0.40f);
}

void UEnemyAIBrainComponent::TickAttack(
    float DeltaTime
)
{
    // =========================================================
    // AttackLock中
    // =========================================================

    if (!CanEnterAttackMode())
    {
        PlanDirection = FVector::ZeroVector;

        if (
            AIAttackComponent
            && AIAttackComponent->IsAttacking()
        )
        {
            AIAttackComponent->CancelDashAttack();
        }

        ReleaseCurrentTargetActor();

        bHasSteeringTargetLocation = false;

        ReturnFromAttack();

        return;
    }


    // =========================================================
    // すでに攻撃動作中
    // =========================================================

    if (
        AIAttackComponent
        && AIAttackComponent->IsAttacking()
    )
    {
        bHasSteeringTargetLocation = false;

        return;
    }

    // =========================================================
    // 判断タイミング待ち
    // =========================================================

    if (!ShouldMakeDecision())
    {
        return;
    }


    // =========================================================
    // 現在ターゲットが無効、または索敵範囲から離れた場合
    // =========================================================

    if (!IsTargetFishValid() || (!bPlanningFinalDuel &&
        ClassifyAttackSense(TargetFishActor, AttackSearchRadius, false) == EAttackSense::None))
    {
        ReleaseCurrentTargetActor();

        const bool bFound =
            SelectNearestAttackTarget();

        if (!bFound)
        {
            ReleaseCurrentTargetActor();

            bHasSteeringTargetLocation = false;

            SetAIMode(EEnemyAIMode::Wander);

            return;
        }
    }


    // =========================================================
    // 再確認
    // =========================================================

    if (!IsTargetFishValid())
    {
        ReleaseCurrentTargetActor();

        bHasSteeringTargetLocation = false;

        SetAIMode(EEnemyAIMode::Wander);

        return;
    }


    ReviewAttackTarget();
    if (bPlanningFinalDuel && !IsFinalDuelOpponentReady())
    {
        PlanDirection = FVector::ZeroVector;
        bHasSteeringTargetLocation = false;
        ClearSwimRoute();
        StopSwimPathKeepingVelocity();
        SetNextDecisionTime(0.20f, 0.30f);
        LogFinalDuelStatus(TEXT("paused: opponent returning, purchasing or inactive"));
        return;
    }
    const bool bClearSight = HasClearAttackSightline(TargetFishActor);
    TargetLocation = TargetFishActor->GetActorLocation();
    const double Now = GetWorld()->GetTimeSeconds();
    const FVector Here = OwnerPawn->GetActorLocation();
    if (PursuitTarget.Get() != TargetFishActor || LastPursuitProgressAt == 0.0)
    {
        ClearSwimRoute();
        PursuitTarget = TargetFishActor;
        OccludedPursuitSince = 0.0;
        LastPursuitProgressAt = Now;
        bRebasePursuit = true;
    }
    if (bClearSight)
    {
        OccludedPursuitSince = 0.0;
    }
    else if (OccludedPursuitSince <= 0.0)
    {
        OccludedPursuitSince = Now;
    }
    // Measure gain toward the previous fixed corner, never movement of the opponent.
    const bool bGainedGround = bHasSteeringTargetLocation &&
        BestPursuitDistance - FVector::Dist2D(Here, PursuitWaypoint) >= 100.0;
    if (!bRebasePursuit && (bGainedGround || LastProductiveAttackAt > LastPursuitProgressAt))
    {
        LastPursuitProgressAt = Now;
        LastActionableContact = Now;
        bRebasePursuit = true;
    }
    if (Now - LastPursuitProgressAt > 6.0 || (!bClearSight && Now - OccludedPursuitSince > 24.0))
    {
        ClearSwimRoute();
        PlanDirection = FVector::ZeroVector;
        NextDashPlan = 0.0;
        if (!bPlanningFinalDuel)
        {
            DeferredPursuitTarget = TargetFishActor;
            DeferredPursuitUntil = Now + 6.0;
            FinishAttackTemporarily();
            NextStrategyEvaluation = 0.0;
            return;
        }
        LastPursuitProgressAt = Now;
        OccludedPursuitSince = Now;
        bRebasePursuit = true;
    }
    const bool bRouteReady = ResolveSwimRoute(TargetLocation, true);
    if (bRouteReady && (bRebasePursuit || !PursuitWaypoint.Equals(SteeringTargetLocation, 100.0)))
    {
        PursuitWaypoint = SteeringTargetLocation;
        BestPursuitDistance = FVector::Dist2D(Here, PursuitWaypoint);
        bRebasePursuit = false;
    }
    if ((bDebugNPCStrategy || bDebugDashPlan) && Now >= NextPursuitLog)
    {
        NextPursuitLog = Now + 1.5;
        UE_LOG(LogTemp, Log, TEXT("[NPC Pursuit] %s selected=%s sight=%d route=%d detour=%d noGain=%.2f duel=%d dashReady=%d"),
            *GetNameSafe(OwnerPawn), *GetNameSafe(TargetFishActor), bClearSight, bRouteReady,
            SwimPath != nullptr, Now - LastPursuitProgressAt, bPlanningFinalDuel, !IsDashBlockedForRecovery());
    }
    if (!bClearSight || SwimPath || IsTunaFishForAI())
    {
        PlanDirection = FVector::ZeroVector;
        SetNextDecisionTime(0.18f, 0.26f);
        return;
    }

    LogFinalDuelStatus(TEXT("attack: evaluating intercept"));
    if (TryPlannedDash(TargetLocation, TargetFishActor, true, false) ||
        (bPlanningFinalDuel && PlanDirection.IsNearlyZero() && TryFinalDuelDirectDash()))
    {
        if (!bPlanningFinalDuel && !bNPCStrategyEnabled && TryCancelAttackByBoredom())
        {
            return;
        }
    }
    SetNextDecisionTime(DashPlanInterval * 0.85f, DashPlanInterval * 1.15f);
}




void UEnemyAIBrainComponent::TickFlee(
    float DeltaTime
)
{
    if (!ShouldMakeDecision())
    {
        return;
    }

    AActor* FleeSourceActor =
        GetFleeSourceActor();

    if (!FleeSourceActor)
    {
        bHasSteeringTargetLocation = false;

        if (ShouldForceGoToHook())
        {
            SetAIMode(EEnemyAIMode::GoToHook);
        }
        else
        {
            SetAIMode(EEnemyAIMode::Wander);
        }

        return;
    }

    if (IsFarEnoughFromFleeSource())
    {
        LastDamageCauser = nullptr;

        bHasSteeringTargetLocation = false;

        if (ShouldForceGoToHook())
        {
            SetAIMode(EEnemyAIMode::GoToHook);
        }
        else
        {
            SetAIMode(EEnemyAIMode::Wander);
        }

        return;
    }

    const bool bMoved =
        MoveByARuleAwayFromActor(FleeSourceActor);

    if (bMoved)
    {
        SetNextDecisionTime(
            FleeThinkIntervalMin,
            FleeThinkIntervalMax
        );
    }
    else
    {
        bHasSteeringTargetLocation = false;

        SetNextDecisionTime(0.3f, 0.6f);
    }
}


void UEnemyAIBrainComponent::TickGoToHook(
    float DeltaTime
)
{
    if (!ShouldMakeDecision())
    {
        return;
    }

    if (!bNPCStrategyEnabled && GetOwnerItemAmount() <= 0)
    {
        TargetHookActor = nullptr;
        bWaitingForHook = false;
        bHasSteeringTargetLocation = false;

        SetAIMode(EEnemyAIMode::Wander);

        return;
    }

    if (!IsHookTargetValid())
    {
        ClearSwimRoute();
        if (!PriorityReturnFish.IsNone())
        {
            SetPriorityUpgradeReturn(NAME_None, TEXT("hook deactivated"));
            NextStrategyEvaluation = 0.0;
        }
        TargetHookActor = nullptr;
        bHasSteeringTargetLocation = false;

        RequestActiveHookSearch();

        if (!IsHookTargetValid())
        {
            const double Now = GetWorld()->GetTimeSeconds();
            if ((bDebugNPCStrategy || bDebugDashPlan) && Now >= NextHookRouteLog)
            {
                NextHookRouteLog = Now + 2.0;
                UE_LOG(LogTemp, Log, TEXT("[NPC Hook Route] %s reason=no active hook after search"), *GetNameSafe(OwnerPawn));
            }
            bWaitingForHook = true;

            SetAIMode(EEnemyAIMode::Wander);
            return;
        }
    }

    bWaitingForHook = false;

    TargetLocation =
        TargetHookActor->GetActorLocation();

    // Proximity only gates dash/speed. Overlap and bHooked own actual return acceptance.
    if (!IsNearHook() && !bNPCStrategyEnabled && CanEnterAttackMode())
    {
        if (TryAttackDuringGoToHook())
        {
            return;
        }
    }

    const bool bMoved =
        ResolveSwimRoute(TargetLocation, IsNearHook());

    if (bMoved)
    {
        SetNextDecisionTime(
            GoToHookThinkIntervalMin,
            GoToHookThinkIntervalMax
        );
    }
    else
    {
        bHasSteeringTargetLocation = false;
        const double Now = GetWorld()->GetTimeSeconds();
        if (Now >= NextHookRouteRetry)
        {
            NextHookRouteRetry = Now + 1.5;
            FVector Corner;
            if (FindPriorityHookRoute(Corner))
            {
                TargetLocation = TargetHookActor->GetActorLocation();
                ClearSwimRoute();
                ResolveSwimRoute(TargetLocation);
            }
        }

        SetNextDecisionTime(0.3f, 0.6f);
    }
}


// =========================================================
// Wander
// =========================================================

bool UEnemyAIBrainComponent::MoveToRandomLocation()
{
    if (!OwnerPawn || !OwnerAIController)
    {
        return false;
    }

    UNavigationSystemV1* NavSys =
        UNavigationSystemV1::GetCurrent(GetWorld());

    if (!NavSys)
    {
        return false;
    }

    const FVector Origin = OwnerPawn->GetActorLocation();
    const int32 LivingCount = static_cast<int32>(ReadStrategyNumber(BattleSurvivors.Get(), TEXT("LivingParticipantCount")));
    const float ExplorePressure = bNPCStrategyEnabled ?
        FMath::Max(StrategyStagnation, 0.35f * (GetPopulationSenseMultiplier(LivingCount) - 1.0f)) : 0.0f;
    const float SearchRadius = WanderRadius * FMath::Lerp(1.0f, 2.5f, ExplorePressure);
    FNavLocation BestLocation;
    float BestScore = -1.0f;
    for (int32 Sample = 0; Sample < (ExplorePressure > 0.0f ? 4 : 1); ++Sample)
    {
        FNavLocation Candidate;
        if (!NavSys->GetRandomReachablePointInRadius(Origin, SearchRadius, Candidate))
        {
            continue;
        }
        const float Travel = FVector::Dist2D(Origin, Candidate.Location);
        const float Novelty = bHasPreviousExplorationGoal ?
            FMath::Min(FVector::Dist2D(PreviousExplorationGoal, Candidate.Location), static_cast<double>(SearchRadius)) : 0.0f;
        const float Score = Travel + ExplorePressure * Novelty;
        if (Score > BestScore)
        {
            BestScore = Score;
            BestLocation = Candidate;
        }
    }
    if (BestScore < 0.0f || !MoveByARuleToLocation(BestLocation.Location))
    {
        return false;
    }

    PreviousExplorationGoal = BestLocation.Location;
    bHasPreviousExplorationGoal = true;
    return true;
}


bool UEnemyAIBrainComponent::TryDetectEnemyInWander()
{
    AActor* EnemyActor =
        FindNearestWanderEnemy();

    if (!EnemyActor)
    {
        return false;
    }

    ReserveTargetActor(EnemyActor);

    SetAIMode(EEnemyAIMode::Attack);

    return CurrentMode == EEnemyAIMode::Attack;
}


AActor* UEnemyAIBrainComponent::FindNearestWanderEnemy() const
{
    return FindPreferredAttackTarget(VisionDistance, true);
}


float UEnemyAIBrainComponent::GetVisionAngleToActor(
    AActor* CandidateActor
) const
{
    if (
        !OwnerPawn
        || !IsValid(CandidateActor)
    )
    {
        return 180.0f;
    }


    // =========================================================
    // 自分の正面方向
    // =========================================================

    FVector ForwardDirection =
        OwnerPawn->GetActorForwardVector();


    ForwardDirection.Z = 0.0f;


    if (ForwardDirection.IsNearlyZero())
    {
        return 180.0f;
    }


    ForwardDirection.Normalize();


    // =========================================================
    // 自分 → 対象 の方向
    // =========================================================

    FVector ToTargetDirection =
        CandidateActor->GetActorLocation()
        - OwnerPawn->GetActorLocation();


    ToTargetDirection.Z = 0.0f;


    if (ToTargetDirection.IsNearlyZero())
    {
        return 0.0f;
    }


    ToTargetDirection.Normalize();


    // =========================================================
    // atan2
    //
    // Dot:
    // 正面に近いほど +1
    //
    // Cross.Z:
    // 左右どちらにいるか
    //
    // atan2(Cross, Dot)によって
    // -180 ～ +180度を取得できる
    // =========================================================

    const float Dot =
        FVector::DotProduct(
            ForwardDirection,
            ToTargetDirection
        );


    const float CrossZ =
        FVector::CrossProduct(
            ForwardDirection,
            ToTargetDirection
        ).Z;


    const float AngleRadians =
        FMath::Atan2(
            CrossZ,
            Dot
        );


    return FMath::RadiansToDegrees(
        AngleRadians
    );
}

bool UEnemyAIBrainComponent::CanSeeFishActor(
    AActor* CandidateActor, bool bRequireReservationSlot
) const
{
    // =========================================================
    // 基本チェック
    // =========================================================

    if (
        !OwnerPawn
        || !IsValid(CandidateActor)
        || !GetWorld()
    )
    {
        return false;
    }


    if (CandidateActor == OwnerPawn)
    {
        return false;
    }


    // =========================================================
    // 攻撃対象として有効か
    //
    // SafeZone
    // ターゲット予約
    // 自分自身
    //
    // などの既存判定もここで行われる
    // =========================================================

    if (!IsObservableAttackCandidate(CandidateActor) ||
        (bRequireReservationSlot && !HasAttackReservationSlot(CandidateActor)))
    {
        return false;
    }


    const FVector MyLocation =
        OwnerPawn->GetActorLocation();


    const FVector CandidateLocation =
        CandidateActor->GetActorLocation();


    // =========================================================
    // 距離判定
    // =========================================================

    const float DistanceSq =
        FVector::DistSquared2D(
            MyLocation,
            CandidateLocation
        );


    const float VisionDistanceSq =
        VisionDistance
        * VisionDistance;


    if (DistanceSq > VisionDistanceSq)
    {
        return false;
    }


    // =========================================================
    // 視野角判定
    //
    // VisionHalfAngle = 30なら
    //
    // -30 ～ +30
    //
    // 合計60度の扇形
    // =========================================================

    const float Angle =
        GetVisionAngleToActor(
            CandidateActor
        );


    if (
        FMath::Abs(Angle)
        > VisionHalfAngle
    )
    {
        return false;
    }


    return HasClearAttackSightline(CandidateActor, bDrawVisionConeDebug);
}


// =========================================================
// SpawnMove / Target
// =========================================================

bool UEnemyAIBrainComponent::IsNearTargetLocation() const
{
    if (!OwnerPawn)
    {
        return false;
    }

    const float Distance =
        FVector::Dist2D(
            OwnerPawn->GetActorLocation(),
            TargetLocation
        );

    return Distance <= TargetReachedDistance || bSpawnObjectivePassed || HasPassedRoutePoint(TargetLocation, TargetReachedDistance);
}


// =========================================================
// Devour
// =========================================================

AActor* UEnemyAIBrainComponent::FindNearestPlankton() const
{
    if (!OwnerPawn || !OwnerPawn->HasAuthority())
    {
        return nullptr;
    }

    const double Now = GetWorld()->GetTimeSeconds();
    if (Now < NextPlanktonSearch)
    {
        AActor* Remembered = LastVisiblePlankton.Get();
        return Remembered && FVector::DistSquared2D(OwnerPawn->GetActorLocation(), Remembered->GetActorLocation()) <=
            FMath::Square(DevourSearchRadius) && HasClearAttackSightline(Remembered) ? Remembered : nullptr;
    }
    NextPlanktonSearch = Now + 0.6;

    TArray<AActor*> PlanktonActors;

    UGameplayStatics::GetAllActorsWithTag(
        GetWorld(),
        PlanktonTagName,
        PlanktonActors
    );

    const FVector MyLocation =
        OwnerPawn->GetActorLocation();

    AActor* NearestPlankton = nullptr;

    float NearestDistanceSq =
        TNumericLimits<float>::Max();

    const float SearchRadiusSq =
        DevourSearchRadius * DevourSearchRadius;

    for (AActor* PlanktonActor : PlanktonActors)
    {
        if (!IsValid(PlanktonActor))
        {
            continue;
        }

        const float DistanceSq =
            FVector::DistSquared2D(
                MyLocation,
                PlanktonActor->GetActorLocation()
            );

        if (DistanceSq > SearchRadiusSq)
        {
            continue;
        }

        if (DistanceSq < NearestDistanceSq && HasClearAttackSightline(PlanktonActor))
        {
            NearestDistanceSq = DistanceSq;

            NearestPlankton = PlanktonActor;
        }
    }

    LastVisiblePlankton = NearestPlankton;
    return NearestPlankton;
}


bool UEnemyAIBrainComponent::IsTargetPlanktonValid() const
{
    return IsValid(TargetPlanktonActor);
}


bool UEnemyAIBrainComponent::IsNearTargetPlankton() const
{
    if (
        !OwnerPawn
        || !IsTargetPlanktonValid()
    )
    {
        return false;
    }

    const float Distance =
        FVector::Dist2D(
            OwnerPawn->GetActorLocation(),
            TargetPlanktonActor->GetActorLocation()
        );

    return Distance <= PlanktonReachedDistance;
}


bool UEnemyAIBrainComponent::SelectNearestPlankton()
{
    TargetPlanktonActor = bNPCStrategyEnabled ? FindItemInStrategyGroup() : nullptr;
    if (!TargetPlanktonActor)
    {
        TargetPlanktonActor = FindNearestPlankton();
    }

    if (!TargetPlanktonActor)
    {
        return false;
    }

    TargetLocation =
        TargetPlanktonActor->GetActorLocation();

    return true;
}


bool UEnemyAIBrainComponent::TryGoToHookByPlanktonCount()
{
    const float Chance =
        GetGoToHookChanceByPlanktonCount();

    if (Chance <= 0.0f)
    {
        return false;
    }

    return TryChance(Chance);
}


float UEnemyAIBrainComponent::GetGoToHookChanceByPlanktonCount() const
{
    const int32 CurrentItemAmount =
        GetOwnerItemAmount();

    if (CurrentItemAmount >= 40)
    {
        return 1.0f;
    }

    if (CurrentItemAmount >= 30)
    {
        return 0.5f;
    }

    if (CurrentItemAmount >= 20)
    {
        return 0.25f;
    }

    if (CurrentItemAmount >= 10)
    {
        return 0.125f;
    }

    return 0.0f;
}


// =========================================================
// ItemAmount参照
// =========================================================

int32 UEnemyAIBrainComponent::GetOwnerItemAmount() const
{
    AActor* OwnerActor = GetOwner();

    if (!OwnerActor)
    {
        return EatenPlanktonCount;
    }

    FIntProperty* ItemAmountProperty =
        FindFProperty<FIntProperty>(
            OwnerActor->GetClass(),
            TEXT("ItemAmount")
        );

    if (!ItemAmountProperty)
    {
        ItemAmountProperty =
            FindFProperty<FIntProperty>(
                OwnerActor->GetClass(),
                TEXT("ItemAmout")
            );
    }

    if (!ItemAmountProperty)
    {
        return EatenPlanktonCount;
    }

    return ItemAmountProperty->GetPropertyValue_InContainer(
        OwnerActor
    );
}


// =========================================================
// Attack
// =========================================================

AActor* UEnemyAIBrainComponent::FindNearestAttackTarget() const
{
    return FindPreferredAttackTarget(AttackSearchRadius, false);
}


bool UEnemyAIBrainComponent::IsTargetFishValid() const
{
    if (bPlanningFinalDuel)
    {
        return FinalDuelOpponent.IsValid() && TargetFishActor == FinalDuelOpponent.Get();
    }

    return IsValidAttackCandidate(TargetFishActor);
}


bool UEnemyAIBrainComponent::SelectNearestAttackTarget()
{
    AActor* NewTargetActor =
        FindNearestAttackTarget();

    if (!NewTargetActor)
    {
        ReleaseCurrentTargetActor();
        return false;
    }

    ReserveTargetActor(NewTargetActor);

    return true;
}


bool UEnemyAIBrainComponent::IsNearAttackTarget() const
{
    if (
        !OwnerPawn
        || !IsTargetFishValid()
    )
    {
        return false;
    }

    const float Distance =
        FVector::Dist2D(
            OwnerPawn->GetActorLocation(),
            TargetFishActor->GetActorLocation()
        );

    return Distance <= AttackRange;
}


bool UEnemyAIBrainComponent::IsTargetInAttackAngle() const
{
    if (
        !OwnerPawn
        || !IsTargetFishValid()
    )
    {
        return false;
    }

    FVector ToTarget =
        TargetFishActor->GetActorLocation()
        - OwnerPawn->GetActorLocation();

    ToTarget.Z = 0.0f;

    if (ToTarget.IsNearlyZero())
    {
        return true;
    }

    const FVector TargetDirection =
        ToTarget.GetSafeNormal();

    FVector ForwardDirection =
        OwnerPawn->GetActorForwardVector();

    ForwardDirection.Z = 0.0f;
    ForwardDirection.Normalize();

    const float Dot =
        FVector::DotProduct(
            ForwardDirection,
            TargetDirection
        );

    const float Angle =
        FMath::RadiansToDegrees(
            FMath::Acos(
                FMath::Clamp(
                    Dot,
                    -1.0f,
                    1.0f
                )
            )
        );

    return Angle <= AttackStartAngle;
}


void UEnemyAIBrainComponent::FinishAttackTemporarily()
{
    if (OwnerAIController)
    {
        StopSwimPathKeepingVelocity();
    }

    bHasSteeringTargetLocation = false;

    ReleaseCurrentTargetActor();

    ReturnFromAttack();
}


void UEnemyAIBrainComponent::ReturnFromAttack()
{
    ReleaseCurrentTargetActor();

    bHasSteeringTargetLocation = false;

    if (!bNPCStrategyEnabled && bReturnToGoToHookAfterAttack)
    {
        SetAIMode(EEnemyAIMode::GoToHook);
        return;
    }

    SetAIMode(EEnemyAIMode::Wander);
}


ENPCFishPurchasePurpose UEnemyAIBrainComponent::UpdateFishPurchasePurpose(float CurrentHP, float MaxHP)
{
    if (!GetOwner() || !GetOwner()->HasAuthority())
    {
        return ENPCFishPurchasePurpose::None;
    }
    if (bNPCStrategyEnabled && SortieStrategy != ESortieStrategy::Unset)
    {
        return CurrentFishPurchasePurpose;
    }
    if (!FMath::IsFinite(CurrentHP) || !FMath::IsFinite(MaxHP) || CurrentHP <= 0.0f || MaxHP <= 0.0f)
    {
        FishPurchaseHPBand = INDEX_NONE;
        CurrentFishPurchasePurpose = ENPCFishPurchasePurpose::None;
        return CurrentFishPurchasePurpose;
    }

    const float HPRatio = FMath::Clamp(CurrentHP / MaxHP, 0.0f, 1.0f);
    const float LowThreshold = FMath::Clamp(FishPurchaseLowHPThreshold, 0.0f, 1.0f);
    const float HighThreshold = FMath::Clamp(FishPurchaseHighHPThreshold, LowThreshold, 1.0f);
    const int32 Band = HPRatio < LowThreshold ? 0 : (HPRatio < HighThreshold ? 1 : 2);
    if (Band != FishPurchaseHPBand)
    {
        FishPurchaseHPBand = Band;
        const FVector& Weights = Band == 0 ? LowHPPurchaseWeights : (Band == 1 ? MidHPPurchaseWeights : HighHPPurchaseWeights);
        const double Evasion = FMath::Max(0.0, Weights.X);
        const double Disruption = FMath::Max(0.0, Weights.Y);
        const double Domination = FMath::Max(0.0, Weights.Z);
        const double Total = Evasion + Disruption + Domination;
        const double Roll = FMath::FRand() * Total;
        CurrentFishPurchasePurpose = ENPCFishPurchasePurpose::Disruption;
        if (Roll < Evasion)
        {
            CurrentFishPurchasePurpose = ENPCFishPurchasePurpose::Evasion;
        }
        else if (Domination > 0.0 && Roll >= Evasion + Disruption)
        {
            CurrentFishPurchasePurpose = ENPCFishPurchasePurpose::Domination;
        }
    }
    return CurrentFishPurchasePurpose;
}

ENPCFishPurchasePurpose UEnemyAIBrainComponent::SaveGoalPurchasePurpose(float CurrentHP, float MaxHP)
{
    if (!GetOwner() || !GetOwner()->HasAuthority())
    {
        return ENPCFishPurchasePurpose::None;
    }

    SavedGoalPurchasePurpose = UpdateFishPurchasePurpose(CurrentHP, MaxHP);
    return SavedGoalPurchasePurpose;
}

ENPCFishPurchasePurpose UEnemyAIBrainComponent::GetSavedGoalPurchasePurpose() const
{
    return SavedGoalPurchasePurpose;
}

void UEnemyAIBrainComponent::ClearSavedGoalPurchasePurpose()
{
    if (GetOwner() && GetOwner()->HasAuthority())
    {
        SavedGoalPurchasePurpose = ENPCFishPurchasePurpose::None;
    }
}

ENPCFishPurchaseCategory UEnemyAIBrainComponent::SelectFishPurchaseCategory(ENPCFishPurchasePurpose Purpose) const
{
    if (!GetOwner() || !GetOwner()->HasAuthority())
    {
        return ENPCFishPurchaseCategory::None;
    }

    switch (Purpose)
    {
    case ENPCFishPurchasePurpose::Evasion:
        if (FMath::FRand() < FMath::Clamp(EvasionSpeedChance, 0.0f, 1.0f))
        {
            return ENPCFishPurchaseCategory::Speed;
        }
        return FMath::FRand() < FMath::Clamp(EvasionOtherPowerChance, 0.0f, 1.0f)
            ? ENPCFishPurchaseCategory::Power : ENPCFishPurchaseCategory::Disruption;
    case ENPCFishPurchasePurpose::Disruption:
        return ENPCFishPurchaseCategory::Disruption;
    case ENPCFishPurchasePurpose::Domination:
        return ENPCFishPurchaseCategory::Power;
    default:
        return ENPCFishPurchaseCategory::None;
    }
}

bool UEnemyAIBrainComponent::CanChooseNPCFish(bool bAfterGoal) const
{
    const AActor* Owner = GetOwner();
    const auto* Character = Cast<ACharacter>(Owner);
    if (!Character || !Owner->HasAuthority() || !Cast<AAIController>(Character->GetController()) ||
        Character->GetAttachParentActor() || Character->GetCharacterMovement()->MovementMode == MOVE_None ||
        (!bAfterGoal && bMovementRecoverySuspended) || bRecoveringFromStuck ||
        IsForcedRecoveryActive() || bSpecialMovementActive ||
        (AIAttackComponent && (AIAttackComponent->IsAttacking() || AIAttackComponent->IsTunaDashActive())))
    {
        return false;
    }

    const auto* WallBounce = Owner->FindComponentByClass<UDashWallBounceComponent>();
    return !WallBounce || !WallBounce->IsWallStunned();
}

ENPCFishPurchaseDecision UEnemyAIBrainComponent::ChooseNPCFish(
    const TArray<FNPCFishPurchaseCandidate>& Candidates, FName CurrentFish, FName SharkFish,
    int32 Pay, float CurrentHP, float MaxHP, bool bAfterGoal, FName& SelectedFish)
{
    SelectedFish = NAME_None;
    const ENPCFishPurchasePurpose GoalPurpose = SavedGoalPurchasePurpose;
    if (bAfterGoal)
    {
        ClearSavedGoalPurchasePurpose();
    }
    if (!CanChooseNPCFish(bAfterGoal) || CurrentFish.IsNone() ||
        !FMath::IsFinite(CurrentHP) || !FMath::IsFinite(MaxHP) || CurrentHP <= 0.0f || MaxHP <= 0.0f)
    {
        return ENPCFishPurchaseDecision::Skip;
    }

    const ENPCFishPurchasePurpose Purpose = bAfterGoal
        ? GoalPurpose : UpdateFishPurchasePurpose(CurrentHP, MaxHP);
    const ENPCFishPurchaseCategory Category = SelectFishPurchaseCategory(Purpose);
    if (Category == ENPCFishPurchaseCategory::None)
    {
        return ENPCFishPurchaseDecision::Skip;
    }

    TArray<FName> Owned;
    TArray<FName> Affordable;
    const FNPCFishPurchaseCandidate* Shark = nullptr;
    for (const FNPCFishPurchaseCandidate& Candidate : Candidates)
    {
        if (Candidate.Category != Category || Candidate.FishId.IsNone() || Candidate.Price < 0)
        {
            continue;
        }
        if (Candidate.FishId == SharkFish)
        {
            Shark = &Candidate;
        }
        if (Candidate.FishId == CurrentFish)
        {
            continue;
        }
        if (Candidate.bOwned)
        {
            Owned.AddUnique(Candidate.FishId);
        }
        else if (bAfterGoal && Candidate.Price <= Pay)
        {
            Affordable.AddUnique(Candidate.FishId);
        }
    }

    if (bAfterGoal && Purpose == ENPCFishPurchasePurpose::Domination)
    {
        if (Shark && !Shark->bOwned && SharkFish != CurrentFish && Shark->Price <= Pay)
        {
            SelectedFish = SharkFish;
            return ENPCFishPurchaseDecision::Purchase;
        }
        if (!Shark)
        {
            Affordable.Reset();
        }
        else if (!Shark->bOwned && SharkFish != CurrentFish && !Affordable.IsEmpty() &&
            FMath::FRand() < FMath::Clamp(DominationSavePayChance, 0.0f, 1.0f))
        {
            Affordable.Reset();
            if (Owned.IsEmpty())
            {
                return ENPCFishPurchaseDecision::SavePay;
            }
        }
    }

    if (!Affordable.IsEmpty() && (Owned.IsEmpty() ||
        FMath::FRand() < FMath::Clamp(NewPurchaseChance, 0.0f, 1.0f)))
    {
        SelectedFish = Affordable[FMath::RandHelper(Affordable.Num())];
        return ENPCFishPurchaseDecision::Purchase;
    }
    if (!Owned.IsEmpty())
    {
        SelectedFish = Owned[FMath::RandHelper(Owned.Num())];
        return ENPCFishPurchaseDecision::EquipOwned;
    }
    return ENPCFishPurchaseDecision::Skip;
}

void UEnemyAIBrainComponent::TryChangeFishOnAttackMode()
{
    if (bNPCStrategyEnabled)
    {
        return;
    }

    const float Chance = AILevel == EEnemyAILevel::Strong ? StrongFishChangeChance : WeakFishChangeChance;
    if (CanChooseNPCFish(false) && TryChance(Chance))
    {
        OnOwnedFishSwitchRequested.Broadcast();
    }
}


// =========================================================
// Stuck Detection
// =========================================================

bool UEnemyAIBrainComponent::CanRunMovementRecovery() const
{
    if (!IsValid(OwnerPawn) || !OwnerAIController ||
        OwnerPawn->GetController() != OwnerAIController || bMovementRecoverySuspended ||
        OwnerPawn->GetAttachParentActor())
    {
        return false;
    }

    const ACharacter* Character = Cast<ACharacter>(OwnerPawn);
    const UCharacterMovementComponent* Movement =
        Character ? Character->GetCharacterMovement() : nullptr;
    return Movement && Movement->MovementMode != MOVE_None;
}

bool UEnemyAIBrainComponent::IsDashBlockedForRecovery() const
{
    return bMovementRecoverySuspended || bRecoveringFromStuck || IsForcedRecoveryActive() ||
        (GetWorld() && GetWorld()->GetTimeSeconds() < StuckDashBlockedUntil);
}

bool UEnemyAIBrainComponent::IsForcedRecoveryActive() const
{
    return bForcedRecoveryActive || bWatchdogRelocating;
}

bool UEnemyAIBrainComponent::IsMovementRecoverySuspended() const
{
    return bMovementRecoverySuspended;
}

bool UEnemyAIBrainComponent::ShouldDeferItemSpeedRefresh() const
{
    if (bSpecialMovementActive || bMovementRecoverySuspended || bRecoveringFromStuck || IsForcedRecoveryActive())
    {
        return true;
    }

    const AActor* Owner = GetOwner();
    const auto* Attack = Owner ? Owner->FindComponentByClass<UEnemyAIAttackComponent>() : nullptr;
    return Attack && (Attack->IsCharging() || Attack->IsDashing() || Attack->IsTunaDashActive());
}

void UEnemyAIBrainComponent::SetMovementRecoverySuspended(bool bSuspended)
{
    if (!GetOwner() || !GetOwner()->HasAuthority())
    {
        return;
    }

    if (bMovementRecoverySuspended == bSuspended)
    {
        return;
    }

    bMovementRecoverySuspended = bSuspended;
    ResetStuckWatchdog();
    LogStuckRecovery(bSuspended ? TEXT("Suspended") : TEXT("Resumed"));
    bSteeringMovementRequested = false;
    ResetStuckDetection();
    if (bSuspended)
    {
        ClearSwimRoute();
        ResetSwimVerification();
        LastStuckBlock.Reset();
        LastSwimBlock.Reset();
        SameBlockCount = 0;
        StuckRecoveryFailures = 0;
        LastNormalEscapeTime = -BIG_NUMBER;
        if (bRecoveringFromStuck)
        {
            FinishStuckRecovery(false);
        }
        if (OwnerAIController)
        {
            OwnerAIController->StopMovement();
        }
        if (AIAttackComponent && (AIAttackComponent->IsAttacking() || AIAttackComponent->IsTunaDashActive()))
        {
            AIAttackComponent->StopDashForRecovery();
        }
    }
}

void UEnemyAIBrainComponent::UpdateStuckDetection(EStuckMovement Movement)
{
    if (!bUseStuckDetection || Movement == EStuckMovement::None ||
        Movement != LastStuckMovement)
    {
        ResetStuckDetection();
        LastStuckMovement = Movement;
        return;
    }

    const float Now = GetWorld()->GetTimeSeconds();
    const FVector Location = OwnerPawn->GetActorLocation();
    if (!bInitializedStuckCheck ||
        FVector::Dist2D(Location, LastStuckCheckLocation) >= FMath::Max(1.0f, StuckMoveThreshold))
    {
        LastStuckCheckLocation = Location;
        LastMovedEnoughTime = Now;
        bInitializedStuckCheck = true;
        return;
    }

    if (Now >= NextStuckRecoveryTime &&
        Now - LastMovedEnoughTime >= FMath::Max(0.1f, StuckTimeThreshold))
    {
        HandleStuck();
    }
}

void UEnemyAIBrainComponent::ResetStuckDetection()
{
    LastStuckMovement = EStuckMovement::None;
    bInitializedStuckCheck = OwnerPawn && GetWorld();
    if (bInitializedStuckCheck)
    {
        LastStuckCheckLocation = OwnerPawn->GetActorLocation();
        LastMovedEnoughTime = GetWorld()->GetTimeSeconds();
    }
}

void UEnemyAIBrainComponent::HandleStuck()
{
    LogStuckRecovery(TEXT("Stuck detected"));
    const float SinceEscape = GetWorld()->GetTimeSeconds() - LastNormalEscapeTime;
    const bool bRepeated = SinceEscape <= FMath::Max(0.0f, StuckRepeatWindow) &&
        FVector::Dist2D(OwnerPawn->GetActorLocation(), LastNormalEscapeOrigin) <= StuckEscapeDistance;
    if (bVerifySwim || bRepeated)
    {
        ++StuckRecoveryFailures;
        LastFailedRecoveryGoal = OwnerPawn->GetActorLocation();
    }
    if (bVerifySwim)
    {
        LogStuckRecovery(TEXT("Normal swim verification failed: stuck again"));
    }
    ResetSwimVerification();
    const bool bKnown = LastSwimBlock.IsValid() && GetWorld()->GetTimeSeconds() - LastBlockAt <= 3.0;
    SameBlockCount = bKnown && LastSwimBlock == LastStuckBlock ? SameBlockCount + 1 : 0;
    LastStuckBlock = bKnown ? LastSwimBlock.Get() : nullptr;
    UE_CLOG(bDebugStuckRecovery || bDebugNPCStrategy, LogTemp, Log,
        TEXT("[NPC Recovery] %s component=%s sameComponentRepeats=%d failures=%d"),
        *GetNameSafe(OwnerPawn), *GetNameSafe(LastStuckBlock.Get()), SameBlockCount, StuckRecoveryFailures);
    ClearSwimRoute();
    bHasSteeringTargetLocation = false;
    PlanDirection = FVector::ZeroVector;
    bRouteSampleValid = false;
    bRouteHasSegment = false;
    LastNormalEscapeTime = -BIG_NUMBER;
    const float Now = GetWorld()->GetTimeSeconds();
    bRecoveringFromStuck = true;
    StopSwimPathKeepingVelocity();
    if (AIAttackComponent)
    {
        AIAttackComponent->StopDashForRecovery();
    }
    OwnerPawn->ConsumeMovementInputVector();

    if (TryStartForcedRecovery())
    {
        return;
    }

    StuckRecoveryGoal = FVector::ZeroVector;
    const bool bFoundGoal = FindStuckRecoveryGoal(StuckRecoveryGoal);
    bTryLeftRecoveryFirst = !bTryLeftRecoveryFirst;
    if (!bFoundGoal)
    {
        LogStuckRecovery(TEXT("No navigable escape goal"));
        RecordNormalRecoveryResult(false);
        return;
    }

    StuckRecoveryStart = OwnerPawn->GetActorLocation();
    StuckRecoveryEndTime = Now + FMath::Max(0.1f, StuckRecoveryDuration);
    NextRecoverySiteCheckTime = Now;
    LogStuckRecovery(TEXT("Recovery started"));
    if (bDebugStuckRecovery)
    {
        DrawDebugLine(GetWorld(), StuckRecoveryStart, StuckRecoveryGoal, FColor::Cyan,
            false, StuckRecoveryDuration, 0, 3.0f);
        DrawDebugSphere(GetWorld(), StuckRecoveryGoal, 35.0f, 12, FColor::Cyan,
            false, StuckRecoveryDuration);
    }

    CachedSwimDirection = FVector::ZeroVector;
    HoldObstacleDirectionUntil = 0.0f;
    NextObstacleProbeTime = Now;
    ResetStuckDetection();
}

void UEnemyAIBrainComponent::TickStuckRecovery(float DeltaTime)
{
    const float Now = GetWorld()->GetTimeSeconds();
    const float Distance = FVector::Dist2D(StuckRecoveryStart, OwnerPawn->GetActorLocation());
    if (Distance >= FMath::Max(1.0f, StuckRecoveryMoveDistance) && Now >= NextRecoverySiteCheckTime)
    {
        NextRecoverySiteCheckTime = Now + 0.1f;
        if (IsRecoverySwimLocation(OwnerPawn->GetActorLocation(), ECR_Block))
        {
            RecordNormalRecoveryResult(true);
            return;
        }
    }
    if (Now >= StuckRecoveryEndTime)
    {
        RecordNormalRecoveryResult(false);
        return;
    }

    const FVector Direction = (StuckRecoveryGoal - OwnerPawn->GetActorLocation()).GetSafeNormal2D();
    if (!Direction.IsNearlyZero())
    {
        const FRotator Current = OwnerPawn->GetActorRotation();
        OwnerPawn->SetActorRotation(FMath::RInterpTo(
            FRotator(0.0f, Current.Yaw, 0.0f), Direction.Rotation(), DeltaTime, TurnInterpSpeed));
        // Apply escape input in world space while the fish turns.
        OwnerPawn->AddMovementInput(Direction, FMath::Clamp(StuckRecoveryInputScale, 0.1f, 1.0f));
    }
}

bool UEnemyAIBrainComponent::FindStuckRecoveryGoal(FVector& OutGoal) const
{
    auto* Nav = UNavigationSystemV1::GetCurrent(GetWorld());
    const auto* Character = Cast<ACharacter>(OwnerPawn);
    const auto* Capsule = Character ? Character->GetCapsuleComponent() : nullptr;
    if (!Nav || !Capsule)
    {
        return false;
    }

    const FVector Origin = OwnerPawn->GetActorLocation();
    const FVector Forward = OwnerPawn->GetActorForwardVector().GetSafeNormal2D();
    const float Angle = FMath::Clamp(StuckEscapeAngle, 100.0f, 180.0f);
    const float FirstAngle = bTryLeftRecoveryFirst ? -Angle : Angle;
    const float Distance = FMath::Max(1.0f, StuckEscapeDistance);
    const FVector Extent(150.0, 150.0, Capsule->GetScaledCapsuleHalfHeight() + 100.0);
    const float Angles[] = {FirstAngle, -FirstAngle, 180.0f};
    for (const float Yaw : Angles)
    {
        const FVector Heading = Forward.RotateAngleAxis(Yaw, FVector::UpVector);
        for (const float Scale : {1.0f, 0.5f})
        {
            FNavLocation Projected;
            if (!Nav->ProjectPointToNavigation(Origin + Heading * Distance * Scale, Projected, Extent))
            {
                continue;
            }

            const FVector Candidate(Projected.Location.X, Projected.Location.Y, Origin.Z);
            if ((LastFailedRecoveryGoal.IsSet() &&
                 FVector::Dist2D(Candidate, LastFailedRecoveryGoal.GetValue()) < Capsule->GetScaledCapsuleRadius() * 2.0f) ||
                !IsRecoverySwimLocation(Candidate, ECR_Block))
            {
                continue;
            }

            const FVector Offset = Candidate - Origin;
            const FVector Direction = Offset.GetSafeNormal2D();
            const float HorizontalDistance = Offset.Size2D();
            if (HorizontalDistance < FMath::Max(1.0f, StuckRecoveryMoveDistance) ||
                FVector::DotProduct(Direction, Heading) < 0.7f)
            {
                continue;
            }

            FHitResult Hit;
            if (!SweepSwimDirection(Direction, HorizontalDistance, Hit))
            {
                OutGoal = Candidate;
                return true;
            }

            // A floor or wall already touching the capsule can block an outward sweep.
            // Verify the rest of this route from the far side before trying it.
        }
    }
    return false;
}

bool UEnemyAIBrainComponent::ShouldLogWatchdogWarning(FName Reason) const
{
    constexpr double WarningIntervalSeconds = 15.0;
    const double Now = FPlatformTime::Seconds();
    if (const double* LastTime = LastWatchdogWarningTimes.Find(Reason);
        LastTime && Now - *LastTime < WarningIntervalSeconds)
    {
        return false;
    }

    LastWatchdogWarningTimes.Add(Reason, Now);
    return true;
}

void UEnemyAIBrainComponent::LogStuckRecovery(const TCHAR* Event) const
{
    if (bDebugStuckRecovery || bDebugNPCStrategy)
    {
        UE_LOG(LogTemp, Log, TEXT("[NPC Stuck] %s %s Mode=%d Suspended=%d Goal=%s"),
            *GetNameSafe(GetOwner()), Event, static_cast<int32>(CurrentMode), bMovementRecoverySuspended,
            *StuckRecoveryGoal.ToCompactString());
    }
}

void UEnemyAIBrainComponent::FinishStuckRecovery(bool bEscaped)
{
    if (bForcedRecoveryActive)
    {
        LogStuckRecovery(bEscaped ? TEXT("Forced recovery ended safely") : TEXT("Forced recovery interrupted"));
        RestoreForcedRecoveryCollision();
    }
    ResetSwimVerification();
    if (bEscaped && OwnerPawn)
    {
        const FVector Here = OwnerPawn->GetActorLocation();
        LastNormalEscapeTime = GetWorld()->GetTimeSeconds();
        LastNormalEscapeOrigin = Here;
        bVerifySwim = true;
        const FVector Outward = bWatchdogRelocating ? OwnerPawn->GetActorForwardVector().GetSafeNormal2D() :
            (Here - StuckRecoveryStart).GetSafeNormal2D();
        for (float Yaw : {0.0f, 45.0f, -45.0f, 90.0f, -90.0f})
        {
            const FVector Exit = Outward.RotateAngleAxis(Yaw, FVector::UpVector);
            FHitResult Hit;
            if (!Exit.IsNearlyZero() && !SweepSwimDirection(Exit, 180.0f, Hit))
            {
                EscapeDirection = Exit;
                EscapeUntil = LastNormalEscapeTime + 0.55;
                break;
            }
        }
        LogStuckRecovery(TEXT("Safe site reached; verifying normal swim"));
    }
    else
    {
        LogStuckRecovery(TEXT("Recovery failed or interrupted"));
    }
    ClearSwimRoute();
    bRouteSampleValid = false;
    bRouteHasSegment = false;
    bRebasePursuit = true;
    bHasSteeringTargetLocation = false;
    PlanDirection = FVector::ZeroVector;
    if (OwnerPawn)
    {
        WatchdogLocation = OwnerPawn->GetActorLocation();
    }
    const float Now = GetWorld()->GetTimeSeconds();
    bRecoveringFromStuck = false;
    StuckDashBlockedUntil = Now + FMath::Max(0.0f, StuckAttackLockDuration);
    NextStuckRecoveryTime = bEscaped ? Now : Now + FMath::FRandRange(0.5f, 1.0f);
    if (OwnerPawn)
    {
        OwnerPawn->ConsumeMovementInputVector();
    }
    CachedSwimDirection = FVector::ZeroVector;
    bUsingAvoidanceDirection = false;
    HoldObstacleDirectionUntil = 0.0f;
    NextObstacleProbeTime = Now;
    SetNextDecisionTime(0.0f, 0.0f);
    ResetStuckDetection();
}

void UEnemyAIBrainComponent::ResetSwimVerification()
{
    bVerifySwim = false;
    bAppliedSwim = false;
    VerifiedSwimSeconds = 0.0;
    VerifiedDisplacement = FVector::ZeroVector;
    EscapeUntil = 0.0;
    EscapeDirection = FVector::ZeroVector;
}

void UEnemyAIBrainComponent::CheckSwimProgress(float DeltaTime)
{
    const double Now = GetWorld()->GetTimeSeconds();
    if (bVerifySwim && bAppliedSwim && !bRecoveringFromStuck && !bSpecialMovementActive &&
        !IsNPCVisionImpaired() && (!AIAttackComponent || !AIAttackComponent->IsAttacking()))
    {
        VerifiedDisplacement += OwnerPawn->GetActorLocation() - SwimInputOrigin;
        VerifiedSwimSeconds += DeltaTime;
        if (VerifiedSwimSeconds >= 0.35 && VerifiedDisplacement.Size2D() >= FMath::Max(1.0f, StuckMoveThreshold))
        {
            LastVerifiedSwimLocation = OwnerPawn->GetActorLocation();
            LogStuckRecovery(TEXT("Recovery succeeded: normal swim verified"));
            bVerifySwim = false;
            WatchdogStationarySeconds = 0.0f;
        }
    }
    bAppliedSwim = false;
    if (!bVerifySwim && !bRecoveringFromStuck && LastNormalEscapeTime > -BIG_NUMBER &&
        Now - LastNormalEscapeTime > StuckRepeatWindow)
    {
        StuckRecoveryFailures = 0;
        LastFailedRecoveryGoal.Reset();
        LastNormalEscapeTime = -BIG_NUMBER;
    }
}
void UEnemyAIBrainComponent::RecordNormalRecoveryResult(bool bEscaped)
{
    if (!bEscaped)
    {
        ++StuckRecoveryFailures;
        if (!StuckRecoveryGoal.IsNearlyZero())
        {
            LastFailedRecoveryGoal = StuckRecoveryGoal;
        }
        if (TryStartForcedRecovery())
        {
            return;
        }
    }
    FinishStuckRecovery(bEscaped);
}

bool UEnemyAIBrainComponent::TryStartForcedRecovery()
{
    if (!bUseForcedRecovery || StuckRecoveryFailures < FMath::Max(1, ForcedRecoveryFailureThreshold) ||
        !CanRunMovementRecovery())
    {
        return false;
    }

    auto* Character = Cast<ACharacter>(OwnerPawn);
    auto* Capsule = Character ? Character->GetCapsuleComponent() : nullptr;
    if (UCollisionProfile::Get()->ReturnChannelNameFromContainerIndex(FishObstacleChannel) != TEXT("FishObstacle"))
    {
        LogStuckRecovery(TEXT("Forced recovery unavailable: FishObstacle channel mismatch"));
        return false;
    }
    if (!Capsule || Capsule->GetCollisionResponseToChannel(FishObstacleChannel) != ECR_Block)
    {
        LogStuckRecovery(TEXT("Forced recovery unavailable: Capsule must block FishObstacle"));
        return false;
    }
    if (!FindForcedRecoverySafeLocation(ForcedRecoverySafeLocation))
    {
        LogStuckRecovery(TEXT("Forced recovery unavailable: no safe swim location"));
        return false;
    }

    ForcedRecoveryCapsule = Capsule;
    SavedFishObstacleResponse = Capsule->GetCollisionResponseToChannel(FishObstacleChannel);
    StuckRecoveryGoal = ForcedRecoverySafeLocation;
    StuckRecoveryStart = OwnerPawn->GetActorLocation();
    const float Now = GetWorld()->GetTimeSeconds();
    ForcedRecoveryEndTime = Now + FMath::Clamp(ForcedRecoveryDuration, 0.1f, 3.0f);
    NextRecoverySiteCheckTime = Now;
    bForcedRecoveryTimedOut = false;
    bForcedRecoveryActive = true;
    Capsule->SetCollisionResponseToChannel(FishObstacleChannel, ECR_Ignore);
    LogStuckRecovery(TEXT("Forced recovery started"));
    return true;
}

bool UEnemyAIBrainComponent::FindRecoveryFloor(const FVector& Location, float& OutFloorZ) const
{
    const auto* Character = Cast<ACharacter>(OwnerPawn);
    const auto* Capsule = Character ? Character->GetCapsuleComponent() : nullptr;
    if (!Capsule)
    {
        return false;
    }

    const FVector Center = Location + Capsule->GetComponentLocation() - OwnerPawn->GetActorLocation();
    const float HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
    FCollisionResponseParams Responses(Capsule->GetCollisionResponseToChannels());
    Responses.CollisionResponse.SetResponse(FishObstacleChannel, ECR_Block);
    const FCollisionQueryParams Query(SCENE_QUERY_STAT(NPCRecoveryFloor), false, OwnerPawn);
    FHitResult Floor;
    if (!GetWorld()->LineTraceSingleByChannel(Floor, Center, Center - FVector::UpVector * (HalfHeight + 600.0f),
        Capsule->GetCollisionObjectType(), Query, Responses) ||
        !Floor.GetComponent() || Floor.GetComponent()->GetCollisionObjectType() == FishObstacleChannel ||
        Floor.ImpactNormal.Z < 0.7 || (Floor.GetActor() && Floor.GetActor()->IsA<APawn>()))
    {
        return false;
    }

    OutFloorZ = Floor.ImpactPoint.Z;
    return true;
}

bool UEnemyAIBrainComponent::IsRecoverySwimLocation(
    const FVector& Location, ECollisionResponse FishObstacleResponse,
    const TCHAR** OutFailure, bool bRequireSwimExits) const
{
    const auto Reject = [OutFailure](const TCHAR* Reason)
    {
        if (OutFailure)
        {
            *OutFailure = Reason;
        }
        return false;
    };
    const auto* Character = Cast<ACharacter>(OwnerPawn);
    const auto* Capsule = Character ? Character->GetCapsuleComponent() : nullptr;
    float FloorZ;
    if (!Capsule || !FindRecoveryFloor(Location, FloorZ))
    {
        return Reject(TEXT("floor missing or unsuitable"));
    }

    const FVector Center = Location + Capsule->GetComponentLocation() - OwnerPawn->GetActorLocation();
    const float Radius = Capsule->GetScaledCapsuleRadius();
    const float HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
    const double FloorGap = Center.Z - HalfHeight - FloorZ;
    if (FloorGap < -1.0 || FloorGap > FMath::Max(20.0f, HalfHeight * 0.25f))
    {
        return Reject(TEXT("capsule height above floor"));
    }

    const float ClearanceRadius = Radius + FMath::Max(5.0f, Radius * 0.15f);
    const float ClearanceHalfHeight = FMath::Max(ClearanceRadius, HalfHeight);
    // Keep the bottom of the expanded query above the floor.
    const FVector ProbeCenter = Center + FVector::UpVector * (ClearanceHalfHeight - HalfHeight + 1.0f);
    const auto Shape = FCollisionShape::MakeCapsule(ClearanceRadius, ClearanceHalfHeight);
    const FCollisionQueryParams Query(SCENE_QUERY_STAT(NPCRecoverySwimSpace), false, OwnerPawn);
    FCollisionResponseParams Responses(Capsule->GetCollisionResponseToChannels());
    Responses.CollisionResponse.SetResponse(FishObstacleChannel, FishObstacleResponse);
    if (GetWorld()->OverlapBlockingTestByChannel(Center, Capsule->GetComponentQuat(),
        Capsule->GetCollisionObjectType(), Capsule->GetCollisionShape(), Query, Responses) ||
        GetWorld()->OverlapBlockingTestByChannel(ProbeCenter, Capsule->GetComponentQuat(),
        Capsule->GetCollisionObjectType(), Shape, Query, Responses))
    {
        return Reject(TEXT("capsule blocking overlap or clearance"));
    }

    if (!bRequireSwimExits)
    {
        return true;
    }

    const float SwimDistance = FMath::Max(100.0f, Radius * 2.0f);
    const FVector Forward = OwnerPawn->GetActorForwardVector().GetSafeNormal2D();
    int32 OpenDirections = 0;
    for (const float Angle : {0.0f, 90.0f, -90.0f, 180.0f})
    {
        const FVector Direction = Forward.RotateAngleAxis(Angle, FVector::UpVector);
        FHitResult Hit;
        if (!SweepSwimFrom(Center, Direction, SwimDistance, Hit, Responses) &&
            ++OpenDirections >= 2)
        {
            return true;
        }
    }
    return Reject(TEXT("fewer than two open swim directions"));
}

bool UEnemyAIBrainComponent::IsForcedRecoveryRouteClear(const FVector& Location) const
{
    const auto* Character = Cast<ACharacter>(OwnerPawn);
    const auto* Capsule = Character ? Character->GetCapsuleComponent() : nullptr;
    if (!Capsule)
    {
        return false;
    }

    const FVector Center = Capsule->GetComponentLocation();
    const float Radius = Capsule->GetScaledCapsuleRadius();
    const auto Shape = FCollisionShape::MakeCapsule(
        Radius, FMath::Max(Radius, Capsule->GetScaledCapsuleHalfHeight() - 1.0f));
    const FCollisionQueryParams Query(SCENE_QUERY_STAT(NPCForcedRecoveryRoute), false, OwnerPawn);
    FCollisionResponseParams Responses(Capsule->GetCollisionResponseToChannels());
    Responses.CollisionResponse.SetResponse(FishObstacleChannel, ECR_Ignore);
    FHitResult Hit;
    return !GetWorld()->SweepSingleByChannel(Hit, Center, Center + Location - OwnerPawn->GetActorLocation(),
        Capsule->GetComponentQuat(), Capsule->GetCollisionObjectType(), Shape, Query, Responses);
}

bool UEnemyAIBrainComponent::FindForcedRecoverySafeLocation(FVector& OutLocation, FString* OutDiagnostics) const
{
    const auto* Character = Cast<ACharacter>(OwnerPawn);
    const auto* Capsule = Character ? Character->GetCapsuleComponent() : nullptr;
    auto* Nav = UNavigationSystemV1::GetCurrent(GetWorld());
    if (!Capsule || !Nav)
    {
        if (OutDiagnostics)
        {
            *OutDiagnostics = Capsule ? TEXT("no navigation system") : TEXT("no movement capsule");
        }
        return false;
    }

    const FVector Origin = OwnerPawn->GetActorLocation();
    const FVector Forward = OwnerPawn->GetActorForwardVector().GetSafeNormal2D();
    const float Radius = Capsule->GetScaledCapsuleRadius();
    const float HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
    const double CenterOffsetZ = Capsule->GetComponentLocation().Z - Origin.Z;
    const FVector Extent(150.0, 150.0, HalfHeight + 100.0);
    const float Angles[] = {135.0f, -135.0f, 180.0f, 90.0f, -90.0f, 45.0f, -45.0f, 0.0f,
        22.5f, -22.5f, 67.5f, -67.5f, 112.5f, -112.5f, 157.5f, -157.5f};
    TMap<FString, int32> Rejections;
    const auto Reject = [&Rejections, OutDiagnostics](const TCHAR* Reason)
    {
        if (OutDiagnostics)
        {
            ++Rejections.FindOrAdd(Reason);
        }
        return false;
    };
    const auto IsUsable = [this, &Origin, Radius, &Reject](const FVector& Candidate)
    {
        const float Separation = FMath::Max(Radius * 2.0f, StuckRecoveryMoveDistance);
        if (FVector::DistSquared2D(Candidate, Origin) < FMath::Square(Separation) ||
            (LastFailedRecoveryGoal.IsSet() &&
             FVector::DistSquared2D(Candidate, LastFailedRecoveryGoal.GetValue()) < FMath::Square(Separation)))
        {
            return Reject(TEXT("near stuck or failed location"));
        }

        const TCHAR* Failure = TEXT("swim site rejected");
        if (!IsRecoverySwimLocation(Candidate, ECR_Block, &Failure))
        {
            return Reject(Failure);
        }
        return IsForcedRecoveryRouteClear(Candidate) || Reject(TEXT("route blocked"));
    };

    for (const float Scale : {0.5f, 1.0f, 1.5f, 2.0f})
    {
        const float Distance = FMath::Max(2.0f * Radius, StuckEscapeDistance * Scale);
        const int32 AngleCount = Scale < 1.5f ? 8 : UE_ARRAY_COUNT(Angles);
        for (int32 Index = 0; Index < AngleCount; ++Index)
        {
            const int32 OffsetIndex = (Index + FMath::Max(0, StuckRecoveryFailures - 2)) % AngleCount;
            const FVector Direction = Forward.RotateAngleAxis(Angles[OffsetIndex], FVector::UpVector);
            FNavLocation Projected;
            if (!Nav->ProjectPointToNavigation(Origin + Direction * Distance, Projected, Extent))
            {
                Reject(TEXT("NavMesh projection failed"));
                continue;
            }

            FVector Candidate(Projected.Location.X, Projected.Location.Y,
                FMath::Max(Origin.Z, Projected.Location.Z + HalfHeight + 2.0 - CenterOffsetZ));
            float FloorZ;
            if (!FindRecoveryFloor(Candidate, FloorZ))
            {
                Reject(TEXT("floor missing or unsuitable"));
                continue;
            }

            Candidate.Z = FloorZ + HalfHeight + 2.0 - CenterOffsetZ;
            if (IsUsable(Candidate))
            {
                OutLocation = Candidate;
                return true;
            }
        }
    }

    if (LastVerifiedSwimLocation.IsSet() && IsUsable(LastVerifiedSwimLocation.GetValue()))
    {
        OutLocation = LastVerifiedSwimLocation.GetValue();
        return true;
    }
    if (OutDiagnostics)
    {
        TArray<FString> Parts;
        for (const auto& Entry : Rejections)
        {
            Parts.Add(FString::Printf(TEXT("%s=%d"), *Entry.Key, Entry.Value));
        }
        Parts.Sort();
        *OutDiagnostics = FString::Join(Parts, TEXT(", "));
    }
    return false;
}

void UEnemyAIBrainComponent::TickForcedRecovery()
{
    const float Now = GetWorld()->GetTimeSeconds();
    const FVector Location = OwnerPawn->GetActorLocation();
    const bool bTimedOut = Now >= ForcedRecoveryEndTime;
    if (bTimedOut && !bForcedRecoveryTimedOut)
    {
        bForcedRecoveryTimedOut = true;
        OwnerPawn->ConsumeMovementInputVector();
        if (auto* Character = Cast<ACharacter>(OwnerPawn))
        {
            Character->GetCharacterMovement()->StopMovementImmediately();
        }
        LogStuckRecovery(TEXT("Forced recovery swim failed: checking safe relocation"));
    }

    if (Now >= NextRecoverySiteCheckTime)
    {
        NextRecoverySiteCheckTime = Now + (bTimedOut ? 0.5f : 0.1f);
        if (FVector::Dist2D(Location, StuckRecoveryStart) >= FMath::Max(1.0f, StuckRecoveryMoveDistance) &&
            IsRecoverySwimLocation(Location, SavedFishObstacleResponse))
        {
            FinishStuckRecovery(true);
            return;
        }

        if (bTimedOut)
        {
            if ((!IsRecoverySwimLocation(ForcedRecoverySafeLocation, SavedFishObstacleResponse) ||
                 !IsForcedRecoveryRouteClear(ForcedRecoverySafeLocation)) &&
                !FindForcedRecoverySafeLocation(ForcedRecoverySafeLocation))
            {
                return;
            }

            if (OwnerPawn->SetActorLocation(ForcedRecoverySafeLocation, false, nullptr, ETeleportType::TeleportPhysics) &&
                IsRecoverySwimLocation(OwnerPawn->GetActorLocation(), SavedFishObstacleResponse))
            {
                if (auto* Character = Cast<ACharacter>(OwnerPawn))
                {
                    Character->GetCharacterMovement()->StopMovementImmediately();
                }
                LogStuckRecovery(TEXT("Forced recovery ended by safe relocation"));
                FinishStuckRecovery(true);
                return;
            }
        }
    }

    if (bTimedOut)
    {
        return;
    }

    const FVector Direction = (ForcedRecoverySafeLocation - Location).GetSafeNormal2D();
    OwnerPawn->AddMovementInput(Direction, FMath::Clamp(StuckRecoveryInputScale, 0.1f, 1.0f));
}

void UEnemyAIBrainComponent::ResetStuckWatchdog()
{
    WatchdogLocation.Reset();
    WatchdogStationarySeconds = 0.0f;
    WatchdogChargeStartedTime = -1.0f;
}

bool UEnemyAIBrainComponent::IsWatchdogRecoveryPointClear(
    const FVector& Location, ECollisionResponse FishResponse, const TCHAR** OutFailure) const
{
    if (!IsRecoverySwimLocation(Location, FishResponse, OutFailure, false))
    {
        return false;
    }

    const auto* Capsule = CastChecked<ACharacter>(OwnerPawn)->GetCapsuleComponent();
    const FVector Center = Location + Capsule->GetComponentLocation() - OwnerPawn->GetActorLocation();
    const FCollisionQueryParams Query(SCENE_QUERY_STAT(NPCRecoveryPointOccupancy), false, OwnerPawn);
    if (GetWorld()->OverlapAnyTestByObjectType(Center, Capsule->GetComponentQuat(),
        FCollisionObjectQueryParams(ECC_Pawn), Capsule->GetCollisionShape(), Query))
    {
        *OutFailure = TEXT("occupied by another pawn");
        return false;
    }
    return true;
}

bool UEnemyAIBrainComponent::FindWatchdogRecoveryPoint(FVector& OutLocation, FString& OutPointName) const
{
    TArray<AActor*> Points;
    UGameplayStatics::GetAllActorsOfClassWithTag(this, ATargetPoint::StaticClass(), TEXT("NPCRecoveryPoint"), Points);
    if (Points.IsEmpty())
    {
        UE_CLOG(ShouldLogWatchdogWarning(TEXT("NoTaggedPoint")), LogTemp, Warning, TEXT("[NPC Stuck] Watchdog %s: no Target Point tagged NPCRecoveryPoint"),
            *GetNameSafe(OwnerPawn));
        return false;
    }

    const auto* Capsule = CastChecked<ACharacter>(OwnerPawn)->GetCapsuleComponent();
    if (!Capsule)
    {
        UE_CLOG(ShouldLogWatchdogWarning(TEXT("NoCapsule")), LogTemp, Warning, TEXT("[NPC Stuck] Watchdog %s: no movement capsule for recovery point"),
            *GetNameSafe(OwnerPawn));
        return false;
    }

    const FVector Origin = OwnerPawn->GetActorLocation();
    const double CenterOffsetZ = Capsule->GetComponentLocation().Z - Origin.Z;
    const double HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
    const ECollisionResponse FishResponse = bForcedRecoveryActive ? SavedFishObstacleResponse : ECR_Block;
    double BestDistance = TNumericLimits<double>::Max();
    bool bFound = false;
    for (const AActor* Point : Points)
    {
        FVector Candidate = Point->GetActorLocation();
        // Start above the marker so Target Points placed directly on the floor also work.
        Candidate.Z += HalfHeight + 10.0 - CenterOffsetZ;
        float FloorZ;
        const TCHAR* Failure = TEXT("floor missing or unsuitable");
        if (FindRecoveryFloor(Candidate, FloorZ))
        {
            Candidate.Z = FloorZ + HalfHeight + 2.0 - CenterOffsetZ;
            if (IsWatchdogRecoveryPointClear(Candidate, FishResponse, &Failure))
            {
                const double Distance = FVector::DistSquared2D(Candidate, Origin);
                if (Distance < BestDistance)
                {
                    BestDistance = Distance;
                    OutLocation = Candidate;
                    OutPointName = Point->GetName();
                    bFound = true;
                }
                continue;
            }
        }
        UE_CLOG(bDebugStuckRecovery, LogTemp, Log, TEXT("[NPC Stuck] Watchdog %s: recovery point %s rejected: %s"),
            *GetNameSafe(OwnerPawn), *GetNameSafe(Point), Failure);
    }
    return bFound;
}

bool UEnemyAIBrainComponent::TickStuckWatchdog(float DeltaTime)
{
    if (StuckWatchdogSeconds <= 0.0f)
    {
        return false;
    }

    const float Now = GetWorld()->GetTimeSeconds();
    const bool bCharging = AIAttackComponent && AIAttackComponent->IsCharging();
    if (!bCharging)
    {
        WatchdogChargeStartedTime = -1.0f;
    }
    else if (WatchdogChargeStartedTime < 0.0f)
    {
        WatchdogChargeStartedTime = Now;
    }

    const FVector Location = OwnerPawn->GetActorLocation();
    const bool bInRecovery = bRecoveringFromStuck || bForcedRecoveryActive;
    const bool bInDash = bSpecialMovementActive || (AIAttackComponent && AIAttackComponent->IsAttacking());
    if (bInRecovery || (bVerifySwim && !bInDash))
    {
        WatchdogLocation = Location; // rebase without forgiving rescue-only displacement
    }
    else if (!WatchdogLocation.IsSet() || FVector::DistSquared2D(Location, WatchdogLocation.GetValue()) >= FMath::Square(40.0f))
    {
        WatchdogLocation = Location;
        WatchdogStationarySeconds = 0.0f;
        return false;
    }

    if (!bInRecovery && !bInDash && CurrentMode == EEnemyAIMode::Wander &&
        (Now < WatchdogWanderWaitUntil || (bWaitingForHook && !bHasSteeringTargetLocation &&
            OwnerAIController->GetMoveStatus() != EPathFollowingStatus::Moving)))
    {
        // A new wander decision must still get a chance to walk after the wait.
        return false;
    }

    if (bCharging && Now - WatchdogChargeStartedTime <= FMath::Max(0.0f, ResolveChargeDuration(AIAttackComponent->ChargeTime)) + 0.25f)
    {
        return false;
    }

    WatchdogStationarySeconds += DeltaTime;
    const float RecoveryDeadline = bForcedRecoveryActive ? ForcedRecoveryEndTime : StuckRecoveryEndTime;
    if (WatchdogStationarySeconds < StuckWatchdogSeconds || Now < NextWatchdogAttemptTime ||
        (bInRecovery && Now < RecoveryDeadline))
    {
        return false;
    }

    NextWatchdogAttemptTime = Now + 2.0f;
    auto* Character = CastChecked<ACharacter>(OwnerPawn);
    auto* Movement = Character->GetCharacterMovement();
    const FVector Velocity = OwnerPawn->GetVelocity();
    UE_CLOG(bDebugStuckRecovery, LogTemp, Log, TEXT("[NPC Stuck] Watchdog %s Location=%s Velocity=%s Mode=%d MovementMode=%d CustomMode=%d Suspended=%d Recovering=%d Forced=%d Special=%d Charging=%d Attacking=%d WaitingForHook=%d Steering=%d Intent=%d PathStatus=%d Seconds=%.1f"),
        *GetNameSafe(OwnerPawn), *Location.ToCompactString(), *Velocity.ToCompactString(),
        static_cast<int32>(CurrentMode), static_cast<int32>(Movement->MovementMode),
        Movement->CustomMovementMode, bMovementRecoverySuspended, bRecoveringFromStuck, bForcedRecoveryActive,
        bSpecialMovementActive, bCharging, AIAttackComponent && AIAttackComponent->IsAttacking(),
        bWaitingForHook, bHasSteeringTargetLocation, bSteeringMovementRequested,
        static_cast<int32>(OwnerAIController->GetMoveStatus()), WatchdogStationarySeconds);

    FVector Destination;
    FString Diagnostics;
    FString PointName;
    const bool bUseRecoveryPoint = !FindForcedRecoverySafeLocation(Destination, bDebugStuckRecovery ? &Diagnostics : nullptr);
    if (bUseRecoveryPoint)
    {
        UE_CLOG(bDebugStuckRecovery, LogTemp, Log, TEXT("[NPC Stuck] Watchdog %s: no verified swim location (%s)"),
            *GetNameSafe(OwnerPawn), *Diagnostics);
        if (!FindWatchdogRecoveryPoint(Destination, PointName))
        {
            UE_CLOG(ShouldLogWatchdogWarning(TEXT("NoSafeDestination")), LogTemp, Warning,
                TEXT("[NPC Stuck] Watchdog %s: no safe swim location or usable NPCRecoveryPoint"),
                *GetNameSafe(OwnerPawn));
            return false;
        }
    }

    // Keep the existing Blueprint pickup and goal guards active through relocation and collision restore.
    TGuardValue<bool> Relocating(bWatchdogRelocating, true);
    OwnerAIController->StopMovement();
    if (AIAttackComponent)
    {
        AIAttackComponent->StopDashForRecovery();
    }
    if (bSpecialMovementActive && Character->Implements<UAITunaDashInterface>())
    {
        IAITunaDashInterface::Execute_StopAITunaDash(Character);
    }
    SetSpecialMovementActive(false);
    OwnerPawn->ConsumeMovementInputVector();
    Movement->StopMovementImmediately();

    const ECollisionResponse FishResponse = bForcedRecoveryActive ? SavedFishObstacleResponse : ECR_Block;
    const TCHAR* Failure = TEXT("destination no longer safe");
    const bool bDestinationClear = CanRunMovementRecovery() && (bUseRecoveryPoint
        ? IsWatchdogRecoveryPointClear(Destination, FishResponse, &Failure)
        : IsRecoverySwimLocation(Destination, FishResponse, &Failure) && IsForcedRecoveryRouteClear(Destination));
    if (!bDestinationClear ||
        !OwnerPawn->SetActorLocation(Destination, false, nullptr, ETeleportType::TeleportPhysics))
    {
        UE_CLOG(ShouldLogWatchdogWarning(TEXT("RelocationFailed")), LogTemp, Warning, TEXT("[NPC Stuck] Watchdog %s: safe relocation failed (%s): %s"),
            *GetNameSafe(OwnerPawn), *PointName, bDestinationClear ? TEXT("SetActorLocation failed") : Failure);
        return false;
    }

    bHasSteeringTargetLocation = false;
    bSteeringMovementRequested = false;
    FinishStuckRecovery(true);
    ResetStuckWatchdog();
    UE_CLOG(bDebugStuckRecovery, LogTemp, Log, TEXT("[NPC Stuck] Watchdog %s relocated to %s via %s"),
        *GetNameSafe(OwnerPawn), *Destination.ToCompactString(),
        bUseRecoveryPoint ? *PointName : TEXT("local swim location"));
    return true;
}

void UEnemyAIBrainComponent::RestoreForcedRecoveryCollision()
{
    if (bForcedRecoveryActive)
    {
        // Keep the Blueprint guard active while overlap state is refreshed.
        if (auto* Capsule = ForcedRecoveryCapsule.Get())
        {
            Capsule->SetCollisionResponseToChannel(FishObstacleChannel, SavedFishObstacleResponse);
        }
        ForcedRecoveryCapsule.Reset();
        bForcedRecoveryActive = false;
    }
}

bool UEnemyAIBrainComponent::SweepSwimDirection(
    const FVector& Direction, float Distance, FHitResult& Hit) const
{
    const ACharacter* Character = Cast<ACharacter>(OwnerPawn);
    const UCapsuleComponent* Capsule = Character ? Character->GetCapsuleComponent() : nullptr;
    if (!Capsule || Direction.IsNearlyZero())
    {
        return false;
    }

    return SweepSwimFrom(Capsule->GetComponentLocation(), Direction, Distance, Hit,
        FCollisionResponseParams(Capsule->GetCollisionResponseToChannels()));
}

bool UEnemyAIBrainComponent::SweepSwimFrom(const FVector& Start, const FVector& Direction,
    float Distance, FHitResult& Hit, const FCollisionResponseParams& Responses) const
{
    const ACharacter* Character = CastChecked<ACharacter>(OwnerPawn);
    const auto* Capsule = Character->GetCapsuleComponent();
    const auto* Movement = Character->GetCharacterMovement();
    // The fish capsules can be spheres. Expanding radius would also expand both vertical ends.
    const FVector End = Start + Direction.GetSafeNormal2D() *
        (FMath::Max(1.0f, Distance) + FMath::Max(0.0f, ObstacleClearance));
    FCollisionQueryParams Query(SCENE_QUERY_STAT(NPCObstacleAvoidance), false, OwnerPawn);
    Query.bFindInitialOverlaps = true;
    Query.bIgnoreTouches = true;
    TArray<FHitResult> Hits;
    GetWorld()->SweepMultiByChannel(Hits, Start, End, Capsule->GetComponentQuat(),
        Capsule->GetCollisionObjectType(), Capsule->GetCollisionShape(), Query, Responses);
    for (const FHitResult& Contact : Hits)
    {
        if (!Contact.bBlockingHit)
        {
            continue;
        }
        // Never ignore an entire actor: the same mesh may contain a floor and a wall.
        const bool bSeparating = Contact.bStartPenetrating &&
            FVector::DotProduct(Direction, Contact.Normal) > 0.05;
        FHitResult Surface = Contact;
        Surface.bStartPenetrating = false; // IsWalkable rejects initial overlaps unconditionally.
        const bool bFloor = Movement && Movement->IsMovingOnGround() &&
            Surface.ImpactPoint.Z < Start.Z && Surface.Normal.Z > 0.0 && Movement->IsWalkable(Surface);
        if ((bFloor || bSeparating) && (bDebugStuckRecovery || bDebugNPCStrategy) &&
            GetWorld()->GetTimeSeconds() >= NextSurfaceLog)
        {
            NextSurfaceLog = GetWorld()->GetTimeSeconds() + 2.0;
            UE_LOG(LogTemp, Log, TEXT("[NPC Surface] %s actor=%s component=%s channel=%d normal=%s initial=%d depth=%.2f response=%s"),
                *GetNameSafe(OwnerPawn), *GetNameSafe(Contact.GetActor()), *GetNameSafe(Contact.GetComponent()),
                int32(Capsule->GetCollisionObjectType()), *Contact.Normal.ToCompactString(), Contact.bStartPenetrating,
                Contact.PenetrationDepth, bFloor ? TEXT("walkable floor") : TEXT("separating"));
        }
        if (!bSeparating && !bFloor)
        {
            Hit = Contact;
            return true;
        }
    }
    Hit = FHitResult();
    return false;
}

void UEnemyAIBrainComponent::ReportSwimBlock(const FHitResult& Hit, const FVector& Chosen,
    float Probe, const TCHAR* Reason)
{
    const double Now = GetWorld()->GetTimeSeconds();
    LastSwimBlock = Hit.GetComponent();
    LastBlockAt = Now;
    if (!(bDebugNPCStrategy || bDebugDashPlan || bDebugStuckRecovery) || Now < NextObstacleLog)
    {
        return;
    }
    NextObstacleLog = Now + 1.5;
    const auto* Character = CastChecked<ACharacter>(OwnerPawn);
    const auto* Cap = Character->GetCapsuleComponent();
    const auto* Move = Character->GetCharacterMovement();
    UE_LOG(LogTemp, Log, TEXT("[NPC Obstacle] %s mode=%d actor=%s component=%s normal=%s channel=%d object=%d initial=%d depth=%.2f capsule=probe(R=%.2f H=%.2f) distance=%.1f movement=%d floor=%.2f chosen=%s reason=%s"),
        *GetNameSafe(OwnerPawn), int32(CurrentMode), *GetNameSafe(Hit.GetActor()), *GetNameSafe(Hit.GetComponent()),
        *Hit.Normal.ToCompactString(), int32(Cap->GetCollisionObjectType()),
        Hit.GetComponent() ? int32(Hit.GetComponent()->GetCollisionObjectType()) : -1,
        Hit.bStartPenetrating, Hit.PenetrationDepth, Cap->GetScaledCapsuleRadius(), Cap->GetScaledCapsuleHalfHeight(),
        Probe + FMath::Max(0.0f, ObstacleClearance), int32(Move->MovementMode.GetValue()),
        Move->CurrentFloor.IsWalkableFloor() ? Move->CurrentFloor.GetDistanceToFloor() : -1.0f,
        *Chosen.ToCompactString(), Reason);
}

FVector UEnemyAIBrainComponent::ChooseSwimDirection(
    const FVector& Preferred, float Distance)
{
    const float Now = GetWorld()->GetTimeSeconds();
    FHitResult Hit;
    if (Now < EscapeUntil && !EscapeDirection.IsNearlyZero() &&
        !SweepSwimDirection(EscapeDirection, FMath::Min(Distance, 180.0f), Hit))
    {
        return EscapeDirection;
    }
    if (Now < HoldObstacleDirectionUntil && !CachedSwimDirection.IsNearlyZero() &&
        !SweepSwimDirection(CachedSwimDirection, Distance, Hit))
    {
        return CachedSwimDirection;
    }
    const bool bBlocked = SweepSwimDirection(Preferred, Distance, Hit);
    if (!bBlocked)
    {
        HoldObstacleDirectionUntil = 0.0f;
        return Preferred;
    }
    const float Angle = FMath::Clamp(ObstacleAvoidanceAngle, 5.0f, 85.0f);
    const float Side = bTryLeftRecoveryFirst ? -1.0f : 1.0f;
    const float Angles[] = {Angle, -Angle, 2 * Angle, -2 * Angle, 90, -90, 135, -135, 180};
    for (int32 Pass = 0; Pass < 2; ++Pass)
    {
        const float Range = Pass == 0 ? Distance : FMath::Min(100.0f, Distance);
        if (Pass && Range >= Distance)
        {
            break;
        }
        for (float Yaw : Angles)
        {
            const FVector Candidate = Preferred.RotateAngleAxis(Yaw * Side, FVector::UpVector);
            FHitResult Other;
            if (!SweepSwimDirection(Candidate, Range, Other))
            {
                HoldObstacleDirectionUntil = Now + FMath::Max(0.0f, ObstacleDirectionHoldTime);
                ReportSwimBlock(Hit, Candidate, Distance, Pass ? TEXT("short exit") : TEXT("steer"));
                return Candidate;
            }
        }
    }
    ReportSwimBlock(Hit, FVector::ZeroVector, Distance, TEXT("all long and short exits blocked"));
    return FVector::ZeroVector;
}

void UEnemyAIBrainComponent::UpdateObstacleAvoidance(
    const FVector& Preferred, float Distance)
{
    const auto* Character = Cast<ACharacter>(OwnerPawn);
    const auto* Capsule = Character ? Character->GetCapsuleComponent() : nullptr;
    if (!Capsule)
    {
        CachedSwimDirection = Preferred;
        bUsingAvoidanceDirection = false;
        return;
    }
    const FVector2D CapsuleSize(Capsule->GetScaledCapsuleRadius(), Capsule->GetScaledCapsuleHalfHeight());
    const float Now = GetWorld()->GetTimeSeconds();
    if (Now < NextObstacleProbeTime &&
        (LastProbeCapsuleSize.IsNearlyZero() || CapsuleSize.Equals(LastProbeCapsuleSize)))
    {
        return;
    }

    LastProbeCapsuleSize = CapsuleSize;
    const float Interval = FMath::Max(0.03f, ObstacleProbeInterval);
    NextObstacleProbeTime = Now + Interval * FMath::FRandRange(0.9f, 1.1f);
    // Cover at least one probe interval at the current swim speed.
    const float SwimSpeed = OwnerPawn->GetVelocity().Size2D();
    const float Probe = FMath::Min(FMath::Max(1.0f, Distance),
        FMath::Max(ObstacleProbeDistance, SwimSpeed * Interval * 1.1f));
    CachedSwimDirection = ChooseSwimDirection(Preferred, Probe);
    bUsingAvoidanceDirection = !CachedSwimDirection.Equals(Preferred, 0.01f);
}

// =========================================================
// Flee
// =========================================================

AActor* UEnemyAIBrainComponent::GetFleeSourceActor() const
{
    if (
        IsValid(LastDamageCauser)
        && LastDamageCauser != OwnerPawn
    )
    {
        return LastDamageCauser;
    }

    if (
        IsValid(TargetFishActor)
        && TargetFishActor != OwnerPawn
    )
    {
        return TargetFishActor;
    }

    return nullptr;
}


bool UEnemyAIBrainComponent::IsFarEnoughFromFleeSource() const
{
    if (!OwnerPawn)
    {
        return true;
    }

    AActor* FleeSourceActor =
        GetFleeSourceActor();

    if (!FleeSourceActor)
    {
        return true;
    }

    const float EndDistance =
        FleeEndDistanceCells * CellSize;

    const float Distance =
        FVector::Dist2D(
            OwnerPawn->GetActorLocation(),
            FleeSourceActor->GetActorLocation()
        );

    return Distance >= EndDistance;
}


bool UEnemyAIBrainComponent::MoveByARuleAwayFromActor(
    AActor* SourceActor
)
{
    if (!OwnerPawn || !SourceActor)
    {
        return false;
    }

    FVector AwayDirection =
        OwnerPawn->GetActorLocation()
        - SourceActor->GetActorLocation();

    AwayDirection.Z = 0.0f;

    if (AwayDirection.IsNearlyZero())
    {
        AwayDirection = FVector(
            FMath::FRandRange(-1.0f, 1.0f),
            FMath::FRandRange(-1.0f, 1.0f),
            0.0f
        );
    }

    AwayDirection =
        AwayDirection.GetSafeNormal();

    const FVector FleeGoalLocation =
        OwnerPawn->GetActorLocation()
        + AwayDirection
        * ARuleStepDistance
        * FleeAwayWeight;

    TargetLocation = FleeGoalLocation;
    if (MoveByARuleToLocation(FleeGoalLocation))
    {
        return true;
    }
    // A flee vector may point outside the nav bounds. Try shorter oblique exits.
    for (float Angle : {55.0f, -55.0f})
    {
        TargetLocation = OwnerPawn->GetActorLocation() +
            AwayDirection.RotateAngleAxis(Angle, FVector::UpVector) * ARuleStepDistance;
        if (MoveByARuleToLocation(TargetLocation))
        {
            return true;
        }
    }
    return false;
}


// =========================================================
// GoToHook
// =========================================================

bool UEnemyAIBrainComponent::ShouldForceGoToHook() const
{
    return !bNPCStrategyEnabled && GetOwnerItemAmount() >= ForceGoToHookPlanktonCount;
}


bool UEnemyAIBrainComponent::IsHookTargetValid() const
{
    return
        IsValid(TargetHookActor)
        && IsHookTargetActive();
}


bool UEnemyAIBrainComponent::IsHookTargetActive() const
{
    if (!IsValid(TargetHookActor))
    {
        return false;
    }

    bool bGoalActive = true;

    if (TryCallBoolFunctionNoParams(
        TargetHookActor,
        TEXT("IsActive"),
        bGoalActive
    ))
    {
        return bGoalActive;
    }

    if (TryCallBoolFunctionNoParams(
        TargetHookActor,
        TEXT("Is Active"),
        bGoalActive
    ))
    {
        return bGoalActive;
    }

    /*
     * 関数が見つからなかった場合だけtrue扱い。
     *
     * 理想はBP_GoalPoint側の関数名を
     * IsActive に統一すること。
     */
    return true;
}


bool UEnemyAIBrainComponent::TryCallBoolFunctionNoParams(
    AActor* TargetActor,
    const FName& FunctionName,
    bool& OutReturnValue
) const
{
    OutReturnValue = false;

    if (!IsValid(TargetActor))
    {
        return false;
    }

    UFunction* Function =
        TargetActor->FindFunction(FunctionName);

    if (!Function)
    {
        return false;
    }

    struct FBoolReturnParams
    {
        bool ReturnValue = false;
    };

    FBoolReturnParams Params;

    TargetActor->ProcessEvent(
        Function,
        &Params
    );

    OutReturnValue = Params.ReturnValue;

    return true;
}


void UEnemyAIBrainComponent::RequestActiveHookSearch()
{
    AActor* OwnerActor = GetOwner();

    if (!OwnerActor || !OwnerActor->HasAuthority())
    {
        return;
    }

    if (!bNPCStrategyEnabled && GetOwnerItemAmount() <= 0)
    {
        TargetHookActor = nullptr;
        bWaitingForHook = false;
        return;
    }

    OnHookSearchRequested.Broadcast();

    if (GetWorld())
    {
        const float WaitTime =
            FMath::FRandRange(
                HookSearchIntervalMin,
                HookSearchIntervalMax
            );

        NextHookSearchTime =
            GetWorld()->GetTimeSeconds()
            + WaitTime;
    }
}


bool UEnemyAIBrainComponent::IsNearHook() const
{
    if (
        !OwnerPawn
        || !IsHookTargetValid()
    )
    {
        return false;
    }

    const float Distance =
        FVector::Dist2D(
            OwnerPawn->GetActorLocation(),
            TargetHookActor->GetActorLocation()
        );

    return Distance <= HookReachedDistance;
}


AActor* UEnemyAIBrainComponent::FindNearestGoToHookEnemy() const
{
    return FindPreferredAttackTarget(GoToHookEnemyDetectCells * CellSize, false);
}


bool UEnemyAIBrainComponent::TryAttackDuringGoToHook()
{
    if (!CanEnterAttackMode())
    {
        return false;
    }

    AActor* NearbyEnemy =
        FindNearestGoToHookEnemy();

    if (!NearbyEnemy)
    {
        return false;
    }

    const float AttackChance =
        CalculateGoToHookAttackChance();

    if (AttackChance <= 0.0f)
    {
        return false;
    }

    if (!TryChance(AttackChance))
    {
        return false;
    }

    ReserveTargetActor(NearbyEnemy);

    SetAIMode(EEnemyAIMode::Attack);

    return CurrentMode == EEnemyAIMode::Attack;
}


float UEnemyAIBrainComponent::CalculateGoToHookAttackChance() const
{
    if (
        !OwnerPawn
        || !IsHookTargetValid()
    )
    {
        return 0.0f;
    }

    const float DistanceToHook =
        FVector::Dist2D(
            OwnerPawn->GetActorLocation(),
            TargetHookActor->GetActorLocation()
        );

    const float NoAttackDistance =
        GoToHookNoAttackDistanceCells
        * CellSize;

    const float MaxAttackDistance =
        GoToHookMaxAttackDistanceCells
        * CellSize;

    if (DistanceToHook <= NoAttackDistance)
    {
        return 0.0f;
    }

    if (DistanceToHook >= MaxAttackDistance)
    {
        return GoToHookMaxAttackChance;
    }

    const float DistanceRate =
        FMath::Clamp(
            (DistanceToHook - NoAttackDistance)
            /
            FMath::Max(
                MaxAttackDistance - NoAttackDistance,
                KINDA_SMALL_NUMBER
            ),
            0.0f,
            1.0f
        );

    return
        GoToHookMaxAttackChance
        * DistanceRate;
}


// =========================================================
// AttackLock
// =========================================================

bool UEnemyAIBrainComponent::CanEnterAttackMode() const
{
    return bPlanningFinalDuel || !IsAttackLocked();
}


// =========================================================
// Aルール / Steering
// =========================================================

FVector UEnemyAIBrainComponent::CalculateAvoidDirection() const
{
    if (!OwnerPawn)
    {
        return FVector::ZeroVector;
    }

    TArray<AActor*> FishActors;

    UGameplayStatics::GetAllActorsWithTag(
        GetWorld(),
        FishTagName,
        FishActors
    );

    const FVector MyLocation =
        OwnerPawn->GetActorLocation();

    FVector AvoidDirection =
        FVector::ZeroVector;

    const float MinSeparationDistance =
        MinSeparationCells * CellSize;

    for (AActor* OtherActor : FishActors)
    {
        if (
            !OtherActor
            || OtherActor == OwnerPawn
        )
        {
            continue;
        }

        const FVector OtherLocation =
            OtherActor->GetActorLocation();

        const float Distance =
            FVector::Dist2D(
                MyLocation,
                OtherLocation
            );

        if (Distance <= KINDA_SMALL_NUMBER)
        {
            continue;
        }

        if (Distance < MinSeparationDistance)
        {
            FVector FromOtherToMe =
                MyLocation - OtherLocation;

            FromOtherToMe.Z = 0.0f;

            FromOtherToMe.Normalize();

            const float Strength =
                1.0f
                - FMath::Clamp(
                    Distance / MinSeparationDistance,
                    0.0f,
                    1.0f
                );

            AvoidDirection +=
                FromOtherToMe * Strength;
        }
    }

    AvoidDirection.Z = 0.0f;

    return AvoidDirection.GetSafeNormal();
}


FVector UEnemyAIBrainComponent::CalculateARuleMoveLocation(
    const FVector& GoalLocation
)
{
    if (!OwnerPawn)
    {
        return GoalLocation;
    }

    const FVector MyLocation =
        OwnerPawn->GetActorLocation();

    FVector GoalDirection =
        GoalLocation - MyLocation;

    GoalDirection.Z = 0.0f;

    GoalDirection =
        GoalDirection.GetSafeNormal();

    const FVector AvoidDirection =
        CalculateAvoidDirection();

    FVector RandomDirection =
        FVector(
            FMath::FRandRange(-1.0f, 1.0f),
            FMath::FRandRange(-1.0f, 1.0f),
            0.0f
        ).GetSafeNormal();

    FVector FinalDirection =
        GoalDirection * GoalWeight
        + AvoidDirection * AvoidWeight
        + RandomDirection * RandomWeight;

    FinalDirection.Z = 0.0f;

    if (FinalDirection.IsNearlyZero())
    {
        FinalDirection = GoalDirection;
    }

    FinalDirection =
        FinalDirection.GetSafeNormal();

    FVector CandidateLocation =
        MyLocation
        + FinalDirection
        * ARuleStepDistance;

    const float DistanceToGoal =
        FVector::Dist2D(
            MyLocation,
            GoalLocation
        );

    if (DistanceToGoal < ARuleStepDistance)
    {
        CandidateLocation = GoalLocation;
    }

    return CandidateLocation;
}


bool UEnemyAIBrainComponent::MoveByARuleToLocation(
    const FVector& GoalLocation
)
{
    return ResolveSwimRoute(GoalLocation);
}

void UEnemyAIBrainComponent::ClearSwimRoute()
{
    SwimPath = nullptr;
    SwimDestination.Reset();
    NextSwimRouteCheck = 0.0;
    bSearchInProgress = false;
    NoExitSince = -1.0;
    NextObstacleProbeTime = 0.0;
    HoldObstacleDirectionUntil = 0.0;
}

bool UEnemyAIBrainComponent::ResolveSwimRoute(const FVector& Goal, bool bExact)
{
    const auto* Character = Cast<ACharacter>(OwnerPawn);
    if (!Character || !Character->HasAuthority() || !OwnerAIController ||
        bRecoveringFromStuck || bMovementRecoverySuspended)
    {
        return false;
    }
    const auto* Cap = Character->GetCapsuleComponent();
    const FVector2D Size(Cap->GetScaledCapsuleRadius(), Cap->GetScaledCapsuleHalfHeight());
    const FVector Here = OwnerPawn->GetActorLocation();
    const double Now = GetWorld()->GetTimeSeconds();
    const double Reach = FMath::Clamp(Size.X * 0.65, 35.0, 100.0);
    const bool bChanged = !SwimDestination.IsSet() || !Size.Equals(SwimPathSize) ||
        FVector::DistSquared2D(Goal, SwimPathGoal) > FMath::Square(FMath::Max(180.0, Size.X * 2.0));
    SwimDestination = Goal;
    if (bChanged)
    {
        SwimPath = nullptr;
        NextSwimRouteCheck = 0.0;
        NextObstacleProbeTime = Now;
    }
    const bool bInvalid = SwimPath && (!SwimPath->IsValid() || SwimPath->IsPartial() ||
        !SwimPath->PathPoints.IsValidIndex(SwimCorner));
    if (!bInvalid && Now < NextSwimRouteCheck &&
        (!SwimPath || !bHasSteeringTargetLocation || SwimCorner + 1 >= SwimPath->PathPoints.Num() ||
            FVector::Dist2D(Here, SteeringTargetLocation) > Reach))
    {
        return bHasSteeringTargetLocation;
    }
    if (!SwimPath)
    {
        SwimPathGoal = Goal;
    }
    SwimPathSize = Size;
    NextSwimRouteCheck = Now + 0.30;
    auto Report = [&](const TCHAR* State, bool bSuccess)
    {
        bHasSteeringTargetLocation = bSuccess;
        if (bSuccess)
        {
            StopSwimPathKeepingVelocity();
        }
        else
        {
            SwimPath = nullptr;
            PlanDirection = FVector::ZeroVector;
            NextSwimRouteCheck = Now + 0.65;
        }
        if ((bDebugNPCStrategy || bDebugDashPlan || bDebugStuckRecovery) && Now >= NextRouteLog)
        {
            NextRouteLog = Now + 1.5;
            UE_LOG(LogTemp, Log, TEXT("[NPC Route] %s mode=%d hook=%s final=%s waypoint=%s index=%d state=%s"),
                *GetNameSafe(OwnerPawn), int32(CurrentMode), *GetNameSafe(TargetHookActor),
                *Goal.ToCompactString(), bSuccess ? *SteeringTargetLocation.ToCompactString() : TEXT("none"),
                SwimPath ? SwimCorner : -1, State);
        }
        return bSuccess;
    };
    if (bInvalid)
    {
        SwimPath = nullptr;
    }
    auto* Nav = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld());
    if (!Nav)
    {
        return Report(TEXT("no navigation system"), false);
    }
    const auto ClearTo = [&](const FVector& Point)
    {
        const FVector Delta = Point - Here;
        FHitResult Hit;
        if (!SweepSwimDirection(Delta.GetSafeNormal2D(), Delta.Size2D(), Hit))
        {
            return true;
        }
        return (!IsNPCVisionImpaired() && CurrentMode == EEnemyAIMode::Attack &&
            TargetFishActor && Hit.GetActor() == TargetFishActor) ||
            (CurrentMode == EEnemyAIMode::GoToHook && TargetHookActor && Hit.GetActor() == TargetHookActor);
    };
    const bool bCanDirect = (bUseForwardOnlyMovement || IsTunaFishForAI() || CurrentMode == EEnemyAIMode::Attack) &&
        (CurrentMode != EEnemyAIMode::Attack || IsNPCVisionImpaired() ||
            (IsValid(TargetFishActor) && HasClearAttackSightline(TargetFishActor))) && ClearTo(Goal);
    if (SwimPath && bCanDirect)
    {
        // Release the detour so the attack planner can resume on the last leg.
        SwimPath = nullptr;
        SwimPathGoal = Goal;
    }
    if (!SwimPath)
    {
        const FVector Extent(FMath::Max(150.0, Size.X), FMath::Max(150.0, Size.X), Size.Y + 500.0);
        FNavAgentProperties Agent = OwnerPawn->GetNavAgentPropertiesRef();
        Agent.AgentRadius = static_cast<float>(Size.X);
        Agent.AgentHeight = static_cast<float>(2.0 * Size.Y);
        ANavigationData* NavData = Nav->GetNavDataForProps(Agent, Here);
        if (!NavData)
        {
            return Report(TEXT("no nav data for capsule"), false);
        }
        FNavLocation End;
        if (!Nav->ProjectPointToNavigation(Goal, End, Extent, NavData))
        {
            return Report(TEXT("destination projection failed"), false);
        }
        if (bCanDirect)
        {
            FNavLocation Step;
            SteeringTargetLocation = Goal;
            if (!bExact && Nav->ProjectPointToNavigation(CalculateARuleMoveLocation(Goal), Step, Extent, NavData)
                && ClearTo(Step.Location))
            {
                SteeringTargetLocation = Step.Location;
            }
            return Report(TEXT("direct"), true);
        }
        SwimPath = UNavigationSystemV1::FindPathToLocationSynchronously(GetWorld(),
            OwnerPawn->GetNavAgentLocation(), End.Location, NavData);
        if (!SwimPath || !SwimPath->IsValid() || SwimPath->PathPoints.Num() < 2)
        {
            return Report(TEXT("invalid or empty path"), false);
        }
        if (SwimPath->IsPartial())
        {
            return Report(TEXT("partial rejected"), false);
        }
        SwimCorner = 1;
        CornerProgressAt = Now;
        CornerBestDistance = TNumericLimits<double>::Max();
        PlanDirection = FVector::ZeroVector;
    }
    const auto& Points = SwimPath->PathPoints;
    while (SwimCorner + 1 < Points.Num() && FVector::Dist2D(Here, Points[SwimCorner]) <= Reach)
    {
        ++SwimCorner;
        CornerBestDistance = TNumericLimits<double>::Max();
    }
    SteeringTargetLocation = Points[SwimCorner];
    const double CornerDistance = FVector::Dist2D(Here, SteeringTargetLocation);
    if (CornerDistance + 60.0 < CornerBestDistance)
    {
        CornerBestDistance = CornerDistance;
        CornerProgressAt = Now;
    }
    else if (Now - CornerProgressAt > FMath::Max(2.5f, StuckTimeThreshold + 0.5f))
    {
        return Report(TEXT("corner stalled: replan"), false);
    }
    return Report(TEXT("complete"), true);
}


void UEnemyAIBrainComponent::StopSwimPathKeepingVelocity()
{
    auto* Path = OwnerAIController ? OwnerAIController->GetPathFollowingComponent() : nullptr;
    if (Path && Path->GetStatus() != EPathFollowingStatus::Idle)
    {
        Path->AbortMove(*this, FPathFollowingResultFlags::ForcedScript,
            FAIRequestID::CurrentRequest, EPathFollowingVelocityMode::Keep);
    }
}

void UEnemyAIBrainComponent::LogSwimInput(const TCHAR* Reason, const FVector& Direction, float Scale)
{
    if ((bDebugNPCStrategy || bDebugDashPlan) && GetWorld()->GetTimeSeconds() >= NextSwimInputLog)
    {
        NextSwimInputLog = GetWorld()->GetTimeSeconds() + 1.5;
        UE_LOG(LogTemp, Log, TEXT("[NPC Swim] %s mode=%d speed=%.0f input=%s scale=%.2f %s"),
            *GetNameSafe(OwnerPawn), static_cast<int32>(CurrentMode), OwnerPawn->GetVelocity().Size2D(),
            *Direction.ToCompactString(), Scale, Reason);
    }
}

bool UEnemyAIBrainComponent::MoveForwardOnlyToLocation(
    const FVector& GoalLocation,
    float DeltaTime
)
{
    if (!OwnerPawn || bRecoveringFromStuck || bMovementRecoverySuspended)
    {
        return false;
    }

    const FVector MyLocation =
        OwnerPawn->GetActorLocation();

    FVector ToGoal =
        GoalLocation - MyLocation;

    ToGoal.Z = 0.0f;

    if (ToGoal.IsNearlyZero())
    {
        LogSwimInput(TEXT("at steering point: advance route"), FVector::ZeroVector, 0.0f);
        if (CurrentMode != EEnemyAIMode::GoToHook)
        {
            NextSwimRouteCheck = 0.0;
            SetNextDecisionTime(0.0f, 0.0f);
        }
        return false;
    }

    const bool bCharging = AIAttackComponent && AIAttackComponent->IsCharging();
    const bool bOnlyAiming = !bCharging && !SwimPath && !bVerifySwim && !IsNPCVisionImpaired() &&
        PlanDirection.IsNearlyZero() && CurrentMode == EEnemyAIMode::Attack && bAimBeforeAttack &&
        IsTargetFishValid() && IsNearAttackTarget() && !IsTargetInAttackAngle();
    bSteeringMovementRequested = !bOnlyAiming;

    FVector DesiredDirection = ToGoal.GetSafeNormal();
    if (bUseObstacleAvoidance)
    {
        UpdateObstacleAvoidance(DesiredDirection, ToGoal.Size2D());
        if (CachedSwimDirection.IsNearlyZero() && bUsingAvoidanceDirection)
        {
            bSteeringMovementRequested = true;
            LogSwimInput(TEXT("no safe exit: replan or recover"), FVector::ZeroVector, 0.0f);
            const double Now = GetWorld()->GetTimeSeconds();
            if (NoExitSince < 0.0)
            {
                NoExitSince = Now;
            }
            else if (Now - NoExitSince >= 0.45)
            {
                NoExitSince = Now;
                SwimPath = nullptr;
                NextSwimRouteCheck = 0.0;
                SetNextDecisionTime(0.0f, 0.0f);
            }
            return false;
        }
        if (bUsingAvoidanceDirection && !CachedSwimDirection.IsNearlyZero())
        {
            DesiredDirection = CachedSwimDirection;
        }
    }

    NoExitSince = -1.0;
    const FRotator DesiredRotation =
        DesiredDirection.Rotation();

    const FRotator CurrentRotation =
        OwnerPawn->GetActorRotation();

    const FRotator CurrentYawRotation(
        0.0f,
        CurrentRotation.Yaw,
        0.0f
    );

    const FRotator TargetYawRotation(
        0.0f,
        DesiredRotation.Yaw,
        0.0f
    );

    const FRotator NewRotation =
        FMath::RInterpTo(
            CurrentYawRotation,
            TargetYawRotation,
            DeltaTime,
            bCharging ? 25.0f : TurnInterpSpeed
        );

    OwnerPawn->SetActorRotation(NewRotation);

    const float DeltaYaw =
        FMath::Abs(
            FMath::FindDeltaAngleDegrees(
                CurrentRotation.Yaw,
                DesiredRotation.Yaw
            )
        );

    float MoveScale = ForwardMoveInputScale;
    if (!bCharging && CurrentMode == EEnemyAIMode::GoToHook && IsNearHook())
    {
        MoveScale *= FMath::Clamp(ToGoal.Size2D() / FMath::Max(1.0f, HookReachedDistance), 0.2, 1.0);
    }

    if (bSlowDownWhenTurning && DeltaYaw >= SlowDownTurnAngle)
    {
        MoveScale = MinTurnMoveScale;
    }

    if (bOnlyAiming && !bUsingAvoidanceDirection)
    {
        MoveScale = AttackAimMoveScale;
    }

    const double TurnRemaining = FMath::Abs(FMath::FindDeltaAngleDegrees(NewRotation.Yaw, DesiredRotation.Yaw));
    FHitResult Ahead;
    if (bUseObstacleAvoidance && ((bUsingAvoidanceDirection && TurnRemaining > 15.0) ||
        (TurnRemaining > 15.0 && SweepSwimDirection(OwnerPawn->GetActorForwardVector().GetSafeNormal2D(),
            FMath::Min(180.0, ToGoal.Size2D()), Ahead))))
    {
        bSteeringMovementRequested = true;
        LogSwimInput(TEXT("coast: turning clear of obstacle"), FVector::ZeroVector, 0.0f);
        return true;
    }

    const ACharacter* Character = Cast<ACharacter>(OwnerPawn);
    const auto* Movement = Character ? Character->GetCharacterMovement() : nullptr;
    const FVector Forward = OwnerPawn->GetActorForwardVector();
    if (!bCharging && Movement)
    {
        const FVector Velocity = Movement->Velocity;
        const double Speed = Velocity.Size2D();
        const auto* Volume = Movement->GetPhysicsVolume();
        const double ModeFriction = Movement->IsFalling() ? Movement->FallingLateralFriction :
            (Movement->IsFlying() || Movement->IsSwimming()) && Volume ? 0.5 * Volume->FluidFriction :
            Movement->GroundFriction;
        const double Friction = Movement->bUseSeparateBrakingFriction ? Movement->BrakingFriction : ModeFriction;
        const double InitialDeceleration = Movement->GetMaxBrakingDeceleration() +
            FMath::Max(0.0, Friction * Movement->BrakingFrictionFactor) * Speed;
        const double BrakingDistance = InitialDeceleration > 1.0 ?
            FMath::Min(900.0, Speed * Speed / (2.0 * InitialDeceleration)) : 0.0;
        FHitResult BrakeHit;
        const bool bCoastToObstacle = BrakingDistance > 120.0 && bUseObstacleAvoidance &&
            SweepSwimDirection(Velocity.GetSafeNormal2D(), BrakingDistance, BrakeHit);
        const bool bCollectingThrough = CurrentMode == EEnemyAIMode::Devour && bHasCollectionRoute;
        const bool bCoastToPoint = !bCollectingThrough && !bUsingAvoidanceDirection && Speed > 120.0 && ToGoal.Size2D() < BrakingDistance &&
            FVector::DotProduct(Velocity.GetSafeNormal2D(), ToGoal.GetSafeNormal2D()) > 0.9;
        if (bCoastToObstacle)
        {
            FHitResult TurnHit;
            const bool bCanTurn = FVector::DotProduct(Forward, Velocity.GetSafeNormal2D()) < 0.85 &&
                !SweepSwimDirection(Forward, FMath::Min(BrakingDistance, 350.0), TurnHit);
            ReportSwimBlock(BrakeHit, bCanTurn ? Forward : FVector::ZeroVector, BrakingDistance,
                bCanTurn ? TEXT("brake and steer") : TEXT("brake"));
            if (bCanTurn)
            {
                MoveScale = FMath::Min(MoveScale, 0.5f);
            }
            else
            {
                LogSwimInput(TEXT("coast: obstacle in braking distance"), FVector::ZeroVector, 0.0f);
                return true;
            }
        }
        if (bCoastToPoint && !bCoastToObstacle)
        {
            LogSwimInput(TEXT("coast: approaching waypoint"), FVector::ZeroVector, 0.0f);
            return true;
        }
    }
    if (!bCharging || (Movement && Movement->MaxWalkSpeed > 0.0f))
    {
        OwnerPawn->AddMovementInput(Forward, MoveScale);
        if (!bCharging)
        {
            bAppliedSwim = MoveScale > 0.0f && !OwnerPawn->IsMoveInputIgnored();
            SwimInputOrigin = MyLocation;
            LogSwimInput(bAppliedSwim ? TEXT("steer using movement input") :
                (MoveScale <= 0.0f ? TEXT("aim or zero input scale") : TEXT("controller ignores input")),
                bAppliedSwim ? Forward : FVector::ZeroVector, bAppliedSwim ? MoveScale : 0.0f);
        }
    }

    return true;
}


// =========================================================
// 汎用
// =========================================================

bool UEnemyAIBrainComponent::TryChance(
    float Chance
) const
{
    return FMath::FRand() <= Chance;
}


bool UEnemyAIBrainComponent::ShouldMakeDecision() const
{
    if (!GetWorld())
    {
        return false;
    }

    return
        GetWorld()->GetTimeSeconds()
        >= NextDecisionTime;
}


void UEnemyAIBrainComponent::SetNextDecisionTime(
    float MinTime,
    float MaxTime
)
{
    if (!GetWorld())
    {
        return;
    }

    const float WaitTime =
        FMath::FRandRange(
            MinTime,
            MaxTime
        );

    NextDecisionTime =
        GetWorld()->GetTimeSeconds()
        + WaitTime;
}

// =========================================================
// Mode Entry Dash
// =========================================================

void UEnemyAIBrainComponent::TryStartModeEntryDash(
    EEnemyAIMode EnteredMode
)
{
    if (
        !OwnerPawn
        || !AIAttackComponent
    )
    {
        return;
    }

    // =========================================================
    // Attack以外へ移ったら、
    // 古い退避ダッシュ予約・連続状態を破棄
    // =========================================================
    if (EnteredMode != EEnemyAIMode::Attack)
    {
        ResetAttackRetreatDash();
    }

}


// =========================================================
// SpawnMove
// =========================================================

bool UEnemyAIBrainComponent::TryStartSpawnMoveDash()
{
    if (
        !OwnerPawn
        || !AIAttackComponent
    )
    {
        return false;
    }


    // 85%抽選
    if (!TryChance(SpawnMoveDashChance))
    {
        return false;
    }


    /*
     * SpawnMoveではTargetGroupActorがある場合、
     * 最新の群れ位置を使用する。
     */
    if (!IsValid(TargetGroupActor))
    {
        return false;
    }

    TargetLocation =
        TargetGroupActor->GetActorLocation();

    return StartExistingDashTowardLocation(
        TargetLocation
    );
}


// =========================================================
// Flee
// =========================================================

bool UEnemyAIBrainComponent::TryStartFleeDash()
{
    if (
        !OwnerPawn
        || !AIAttackComponent
    )
    {
        return false;
    }


    // 基本100%
    if (!TryChance(FleeDashChance))
    {
        return false;
    }


    AActor* FleeSourceActor =
        GetFleeSourceActor();


    if (!IsValid(FleeSourceActor))
    {
        return false;
    }


    return StartExistingDashAwayFromActor(
        FleeSourceActor
    );
}


// =========================================================
// Devour
// =========================================================

bool UEnemyAIBrainComponent::TryStartDevourDash()
{
    if (!bHasCollectionRoute || CollectionSamples.Num() < 2 || IsNPCVisionImpaired())
    {
        PlanDirection = FVector::ZeroVector;
        LogDashDecision(TEXT("collect: swim along route or approach the group"));
        return false;
    }
    return TryPlannedDash(CollectionRouteGoal, nullptr, false, false);
}


// =========================================================
// Attack Retreat
// =========================================================

bool UEnemyAIBrainComponent::TryStartAttackRetreatDash()
{
    ResetAttackRetreatDash();

    if (
        !OwnerPawn
        || !AIAttackComponent
        || !IsTargetFishValid()
    )
    {
        return false;
    }


    // 今も同じ攻撃対象が視界内にいるか
    if (!CanSeeFishActor(TargetFishActor))
    {
        return false;
    }

    const int32 MinDashCount =
        FMath::Max(
            1,
            FMath::Min(
                AttackRetreatDashCountMin,
                AttackRetreatDashCountMax
            )
        );


    const int32 MaxDashCount =
        FMath::Max(
            MinDashCount,
            FMath::Max(
                AttackRetreatDashCountMin,
                AttackRetreatDashCountMax
            )
        );


    RemainingAttackRetreatDashCount =
        FMath::RandRange(
            MinDashCount,
            MaxDashCount
        );


    bAttackRetreatDashSequenceActive =
        true;


    AttackRetreatDashDirection =
        CalculateAttackRetreatDashDirection();


    if (AttackRetreatDashDirection.IsNearlyZero())
    {
        ResetAttackRetreatDash();
        return false;
    }


    const bool bStarted =
        StartExistingDashInDirection(
            AttackRetreatDashDirection
        );


    if (!bStarted)
    {
        ResetAttackRetreatDash();
        return false;
    }


    /*
     * 今開始した1回分を消費。
     */
    RemainingAttackRetreatDashCount--;


    return true;
}


// =========================================================
// Attack Retreat 継続
// =========================================================

bool UEnemyAIBrainComponent::TryContinueAttackRetreatDash()
{
    if (!bAttackRetreatDashSequenceActive)
    {
        return false;
    }


    /*
     * まだ前のダッシュが実行中なら何もしない。
     *
     * 通常はTickComponent側で先にreturnされるので
     * ここまで来ないが、保険として残す。
     */
    if (
        AIAttackComponent
        && AIAttackComponent->IsAttacking()
    )
    {
        return true;
    }


    /*
     * 全回数終了。
     *
     * ここから通常Attack処理へ戻す。
     */
    if (RemainingAttackRetreatDashCount <= 0)
    {
        ResetAttackRetreatDash();

        return false;
    }


    /*
     * ターゲットが消えていたら終了。
     */
    if (!IsTargetFishValid())
    {
        ResetAttackRetreatDash();

        return false;
    }


    /*
     * 2回目は現在の相手位置を基準に
     * もう一度退避方向を作り直す。
     */
    AttackRetreatDashDirection =
        CalculateAttackRetreatDashDirection();


    if (AttackRetreatDashDirection.IsNearlyZero())
    {
        ResetAttackRetreatDash();

        return false;
    }


    const bool bStarted =
        StartExistingDashInDirection(
            AttackRetreatDashDirection
        );


    if (!bStarted)
    {
        ResetAttackRetreatDash();

        return false;
    }


    RemainingAttackRetreatDashCount--;


    return true;
}


// =========================================================
// GoToHook
// =========================================================

bool UEnemyAIBrainComponent::TryStartGoToHookDash()
{
    if (
        !OwnerPawn
        || !AIAttackComponent
    )
    {
        return false;
    }


    if (!IsHookTargetValid())
    {
        return false;
    }


    // 90%
    if (!TryChance(GoToHookDashChance))
    {
        return false;
    }


    TargetLocation =
        TargetHookActor->GetActorLocation();


    return StartExistingDashTowardLocation(
        TargetLocation
    );
}


// =========================================================
// 指定地点へ既存ダッシュ
// =========================================================

bool UEnemyAIBrainComponent::StartExistingDashTowardLocation(
    const FVector& Destination
)
{
    if (!OwnerPawn)
    {
        return false;
    }


    FVector DashDirection =
        Destination
        - OwnerPawn->GetActorLocation();


    DashDirection.Z = 0.0f;


    return StartExistingDashInDirection(
        DashDirection
    );
}


// =========================================================
// 指定Actorから離れる既存ダッシュ
// =========================================================

bool UEnemyAIBrainComponent::StartExistingDashAwayFromActor(
    AActor* SourceActor
)
{
    if (
        !OwnerPawn
        || !IsValid(SourceActor)
    )
    {
        return false;
    }


    FVector DashDirection =
        OwnerPawn->GetActorLocation()
        - SourceActor->GetActorLocation();


    DashDirection.Z = 0.0f;


    return StartExistingDashInDirection(
        DashDirection
    );
}


// =========================================================
// 指定方向へ既存ダッシュ
// =========================================================

bool UEnemyAIBrainComponent::StartExistingDashInDirection(
    const FVector& DashDirection
)
{
    if (
        !OwnerPawn
        || !AIAttackComponent
    )
    {
        return false;
    }


    if (IsDashBlockedForRecovery() || AIAttackComponent->IsAttacking())
    {
        return false;
    }


    FVector FlatDirection =
        DashDirection;


    FlatDirection.Z = 0.0f;


    if (FlatDirection.IsNearlyZero())
    {
        return false;
    }


    FlatDirection.Normalize();


    /*
     * 古いMoveToを止める。
     *
     * これをしないとChargeTime中に、
     * AIControllerの以前の移動命令によって
     * 向きが変化する可能性がある。
     */
    if (OwnerAIController)
    {
        OwnerAIController->StopMovement();
    }


    /*
     * 既存ダッシュは
     * bUseCurrentForwardForDash = true
     *
     * なので、先にActorを目的方向へ向ける。
     */
    FRotator DashRotation =
        FlatDirection.Rotation();


    DashRotation.Pitch = 0.0f;
    DashRotation.Roll = 0.0f;


    OwnerPawn->SetActorRotation(
        DashRotation
    );


    /*
     * 新しいダッシュではない。
     *
     * 通常攻撃でも使用している
     * StartDashAttackそのものを使う。
     *
     * TargetActorは不要なのでnullptr。
     *
     * AttackSphereも通常どおり有効になる。
     */
    return AIAttackComponent->StartDashAttack(
        nullptr
    );
}


// =========================================================
// 同じプランクトン群へダッシュしている魚
// =========================================================

bool UEnemyAIBrainComponent::
HasVisibleFishDashingToSamePlankton() const
{
    if (
        !OwnerPawn
        || !GetWorld()
        || !IsValid(TargetGroupActor)
    )
    {
        return false;
    }


    TArray<AActor*> FishActors;


    UGameplayStatics::GetAllActorsWithTag(
        GetWorld(),
        FishTagName,
        FishActors
    );


    const FVector MyLocation =
        OwnerPawn->GetActorLocation();


    const float VisionDistanceSq =
        VisionDistance
        * VisionDistance;


    for (AActor* FishActor : FishActors)
    {
        if (
            !IsValid(FishActor)
            || FishActor == OwnerPawn
        )
        {
            continue;
        }


        UEnemyAIBrainComponent* OtherBrain =
            FishActor
            ->FindComponentByClass<
                UEnemyAIBrainComponent
            >();


        if (!OtherBrain)
        {
            continue;
        }


        /*
         * 同じプランクトン群を目指しているか。
         *
         * 個々のPlanktonActorではなく、
         * TargetGroupActor単位で判定する。
         */
        if (
            !IsValid(OtherBrain->TargetGroupActor)
            || OtherBrain->TargetGroupActor
                != TargetGroupActor
        )
        {
            continue;
        }


        /*
         * Devour中か。
         */
        if (
            OtherBrain->CurrentMode
            != EEnemyAIMode::Devour
        )
        {
            continue;
        }


        /*
         * 本当に「ダッシュ中」か。
         *
         * IsAttackingではなくIsDashingなので、
         * チャージ中は競争判定に入れない。
         */
        if (
            !OtherBrain->AIAttackComponent
            || !OtherBrain
                ->AIAttackComponent
                ->IsDashing()
        )
        {
            continue;
        }


        // =====================================================
        // 視界距離
        // =====================================================

        const float DistanceSq =
            FVector::DistSquared2D(
                MyLocation,
                FishActor->GetActorLocation()
            );


        if (DistanceSq > VisionDistanceSq)
        {
            continue;
        }


        // =====================================================
        // 視野角
        // =====================================================

        const float Angle =
            GetVisionAngleToActor(
                FishActor
            );


        if (
            FMath::Abs(Angle)
            > VisionHalfAngle
        )
        {
            continue;
        }


        // =====================================================
        // 壁チェック
        // =====================================================

        FVector TraceStart =
            MyLocation;


        FVector TraceEnd =
            FishActor->GetActorLocation();


        TraceStart.Z +=
            VisionTraceHeight;


        TraceEnd.Z +=
            VisionTraceHeight;


        FCollisionQueryParams QueryParams;

        QueryParams.AddIgnoredActor(
            OwnerPawn
        );


        FHitResult HitResult;


        const bool bHit =
            GetWorld()
            ->LineTraceSingleByChannel(
                HitResult,
                TraceStart,
                TraceEnd,
                ECC_Visibility,
                QueryParams
            );


        /*
         * 何かに遮られていて、
         * そのHitActorが対象魚ではないなら見えない。
         */
        if (
            bHit
            && HitResult.GetActor()
                != FishActor
        )
        {
            continue;
        }


        return true;
    }


    return false;
}


// =========================================================
// Attack退避方向
// =========================================================

FVector UEnemyAIBrainComponent::
CalculateAttackRetreatDashDirection() const
{
    if (
        !OwnerPawn
        || !IsTargetFishValid()
    )
    {
        return FVector::ZeroVector;
    }


    /*
     * 相手 → 自分
     *
     * つまり相手から離れる方向。
     */
    FVector AwayDirection =
        OwnerPawn->GetActorLocation()
        - TargetFishActor->GetActorLocation();


    AwayDirection.Z = 0.0f;


    if (AwayDirection.IsNearlyZero())
    {
        AwayDirection =
            -OwnerPawn
            ->GetActorForwardVector();


        AwayDirection.Z = 0.0f;
    }


    if (AwayDirection.IsNearlyZero())
    {
        return FVector::ZeroVector;
    }


    AwayDirection.Normalize();


    /*
     * 毎回完全な真後ろだと単調なので、
     * 左右へ少しランダム化する。
     */
    const float RandomAngle =
        FMath::FRandRange(
            -FMath::Abs(
                AttackRetreatRandomAngle
            ),
            FMath::Abs(
                AttackRetreatRandomAngle
            )
        );


    FVector ResultDirection =
        AwayDirection.RotateAngleAxis(
            RandomAngle,
            FVector::UpVector
        );


    ResultDirection.Z = 0.0f;


    return ResultDirection.GetSafeNormal();
}


// =========================================================
// Attack退避状態リセット
// =========================================================

void UEnemyAIBrainComponent::
ResetAttackRetreatDash()
{
    bPendingAttackRetreatDash = 
        false;

    bAttackRetreatDashSequenceActive =
        false;


    RemainingAttackRetreatDashCount =
        0;


    AttackRetreatDashDirection =
        FVector::ZeroVector;
}

void UEnemyAIBrainComponent::DrawVisionConeDebug() const
{
    if (
        !bDrawVisionConeDebug
        || !OwnerPawn
        || !GetWorld()
    )
    {
        return;
    }

    const FVector Origin =
        OwnerPawn->GetActorLocation()
        + FVector(0.0f, 0.0f, VisionTraceHeight);


    FVector Forward =
        OwnerPawn->GetActorForwardVector();

    Forward.Z = 0.0f;

    if (Forward.IsNearlyZero())
    {
        return;
    }

    Forward.Normalize();


    const FRotator ForwardRotation =
        Forward.Rotation();


    const FRotator LeftRotation(
        0.0f,
        ForwardRotation.Yaw - VisionHalfAngle,
        0.0f
    );


    const FRotator RightRotation(
        0.0f,
        ForwardRotation.Yaw + VisionHalfAngle,
        0.0f
    );


    const FVector LeftDirection =
        LeftRotation.Vector();


    const FVector RightDirection =
        RightRotation.Vector();


    const FVector LeftEnd =
        Origin
        + LeftDirection * VisionDistance;


    const FVector RightEnd =
        Origin
        + RightDirection * VisionDistance;


    // =====================================================
    // 左右の境界線
    // =====================================================

    DrawDebugLine(
        GetWorld(),
        Origin,
        LeftEnd,
        FColor::Cyan,
        false,
        VisionConeDebugDuration,
        0,
        VisionConeDebugThickness
    );


    DrawDebugLine(
        GetWorld(),
        Origin,
        RightEnd,
        FColor::Cyan,
        false,
        VisionConeDebugDuration,
        0,
        VisionConeDebugThickness
    );


    // =====================================================
    // 正面ライン
    // =====================================================

    DrawDebugLine(
        GetWorld(),
        Origin,
        Origin + Forward * VisionDistance,
        FColor::Blue,
        false,
        VisionConeDebugDuration,
        0,
        VisionConeDebugThickness
    );


    // =====================================================
    // 扇形の円弧
    // =====================================================

    constexpr int32 ArcSegments = 16;

    FVector PreviousPoint = LeftEnd;


    for (int32 Index = 1; Index <= ArcSegments; ++Index)
    {
        const float Alpha =
            static_cast<float>(Index)
            / static_cast<float>(ArcSegments);


        const float CurrentAngle =
            FMath::Lerp(
                -VisionHalfAngle,
                VisionHalfAngle,
                Alpha
            );


        const FRotator CurrentRotation(
            0.0f,
            ForwardRotation.Yaw + CurrentAngle,
            0.0f
        );


        const FVector CurrentPoint =
            Origin
            + CurrentRotation.Vector()
            * VisionDistance;


        DrawDebugLine(
            GetWorld(),
            PreviousPoint,
            CurrentPoint,
            FColor::Cyan,
            false,
            VisionConeDebugDuration,
            0,
            VisionConeDebugThickness
        );


        PreviousPoint =
            CurrentPoint;
    }
}

void UEnemyAIBrainComponent::SetSpecialMovementActive(bool bActive)
{
    if (!GetOwner() || !GetOwner()->HasAuthority())
    {
        return;
    }

    bSpecialMovementActive = bActive;

    if (bActive)
    {
        bHasSteeringTargetLocation = false;

        if (OwnerAIController)
        {
            OwnerAIController->StopMovement();
        }

        ResetStuckDetection();
    }
}

bool UEnemyAIBrainComponent::IsSpecialMovementActive() const
{
    return bSpecialMovementActive;
}
