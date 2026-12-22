#include "EnemyAIBrainComponent.h"

#include "NavigationPath.h"
#include "AIController.h"
#include "AITunaDashInterface.h"
#include "EnemyAIAttackComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Navigation/PathFollowingComponent.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

bool UEnemyAIBrainComponent::IsTunaFishForAI() const
{
    return OwnerPawn && OwnerPawn->HasAuthority() && OwnerAIController &&
        OwnerPawn->Implements<UAITunaDashInterface>() && IAITunaDashInterface::Execute_IsAITuna(OwnerPawn);
}

bool UEnemyAIBrainComponent::IsNPCManagingTunaMovement() const
{
    return IsTunaFishForAI() && AIAttackComponent && AIAttackComponent->IsTunaDashActive();
}

bool UEnemyAIBrainComponent::CallTunaMovementUpdate(float DeltaTime)
{
    UFunction* Update = OwnerPawn->FindFunction(TEXT("UpdateTunaDash"));
    const auto* Parameter = Update ? FindFProperty<FNumericProperty>(Update, TEXT("DeltaTime")) : nullptr;
    if (!Parameter || !Parameter->IsFloatingPoint() || Update->NumParms != 1)
    {
        return false;
    }
    FStructOnScope Arguments(Update);
    Parameter->SetFloatingPointPropertyValue(Parameter->ContainerPtrToValuePtr<void>(Arguments.GetStructMemory()), DeltaTime);
    OwnerPawn->ProcessEvent(Update, Arguments.GetStructMemory());
    return true;
}

void UEnemyAIBrainComponent::SyncNPCSharedTunaHitbox(bool bShouldEnable)
{
    if (bShouldEnable == bTunaSharedHitboxEnabled || !OwnerPawn)
    {
        return;
    }

    // Keep the player Blueprint's collision layout, deduplication and damage delivery.
    const FName FunctionName = bShouldEnable ? TEXT("EnableDashAttackHitbox") : TEXT("DisableBodyDashAttack");
    if (UFunction* Function = OwnerPawn->FindFunction(FunctionName); Function && Function->NumParms == 0)
    {
        bTunaSharedHitboxEnabled = bShouldEnable;
        if (bShouldEnable)
        {
            BeginSortieAttackAttempt();
            BeginBoredomAttackWindow();
            TInlineComponentArray<UPrimitiveComponent*> Components(OwnerPawn);
            for (UPrimitiveComponent* Component : Components)
            {
                if (Component->GetFName() == AIAttackComponent->AttackCollisionComponentName)
                {
                    Component->SetGenerateOverlapEvents(true);
                    break;
                }
            }
        }
        OwnerPawn->ProcessEvent(Function, nullptr);
        if (!bShouldEnable)
        {
            EndBoredomAttackWindow(false);
            TInlineComponentArray<UPrimitiveComponent*> Components(OwnerPawn);
            for (UPrimitiveComponent* Component : Components)
            {
                if (Component->GetFName() == AIAttackComponent->AttackCollisionComponentName)
                {
                    Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
                    break;
                }
            }
        }
    }
}

bool UEnemyAIBrainComponent::TickContinuousTunaMovement(float DeltaTime)
{
    const double Now = GetWorld()->GetTimeSeconds();
    auto* Character = Cast<ACharacter>(OwnerPawn);
    auto* Movement = Character ? Character->GetCharacterMovement() : nullptr;
    if (!AIAttackComponent || !Movement || !Movement->IsComponentTickEnabled())
    {
        return false;
    }
    const auto Log = [this, Now](const TCHAR* Reason, const FVector& Goal)
    {
        if ((bDebugDashPlan || bDebugNPCStrategy) && Now >= NextTunaLogAt)
        {
            NextTunaLogAt = Now + 1.5;
            UE_LOG(LogTemp, Display, TEXT("[NPC Tuna] %s active=%d mode=%d speed=%.0f goal=%s intercept=%s heading=%s %s"),
                *GetNameSafe(OwnerPawn), IsNPCManagingTunaMovement(), static_cast<int32>(CurrentMode),
                OwnerPawn->GetVelocity().Size2D(), *Goal.ToCompactString(), *PredictedIntercept.ToCompactString(),
                *DashSteeringHeading.ToCompactString(), Reason);
        }
    };

    const FVector Here = OwnerPawn->GetActorLocation();
    FVector Goal = SteeringTargetLocation;
    const bool bPathMoving = OwnerAIController->GetMoveStatus() == EPathFollowingStatus::Moving;
    bool bHasGoal = bHasSteeringTargetLocation || bPathMoving;
    if (!bHasSteeringTargetLocation && bPathMoving)
    {
        Goal = OwnerAIController->GetImmediateMoveDestination();
    }

    AActor* Prey = CurrentMode == EEnemyAIMode::Attack && IsTargetFishValid() ? TargetFishActor : nullptr;
    const bool bCanAttackPrey = !SwimPath && Prey && (!bPlanningFinalDuel || IsFinalDuelOpponentReady()) &&
        HasClearAttackSightline(Prey);
    AActor* PrecisionTarget = nullptr;
    if (CurrentMode == EEnemyAIMode::GoToHook && IsHookTargetValid())
    {
        PrecisionTarget = TargetHookActor;
    }
    const float ApproachDistance = FMath::Max(TunaPrecisionApproachDistance,
        static_cast<float>(OwnerPawn->GetVelocity().Size2D() * 0.19));
    const bool bPrecisionApproach = !SwimPath && PrecisionTarget &&
        FVector::DistSquared2D(Here, PrecisionTarget->GetActorLocation()) <= FMath::Square(ApproachDistance);
    if (bCanAttackPrey)
    {
        Goal = Prey->GetActorLocation();
        bHasGoal = true;
    }

    const auto PauseTuna = [&](const TCHAR* Reason)
    {
        SyncNPCSharedTunaHitbox(false);
        TunaAttackPassTarget.Reset();
        bTunaAttackPassContact = false;
        if (AIAttackComponent->IsTunaDashActive())
        {
            AIAttackComponent->StopDashForRecovery();
            NextTunaStartAt = Now + 0.35;
        }
        LastTunaElapsed = -1.0;
        Log(Reason, Goal);
        return false;
    };
    if (CurrentMode == EEnemyAIMode::Devour && (!bHasCollectionRoute || CollectionTunaRate <= CollectionSwimRate *
        (AIAttackComponent->IsTunaDashActive() ? 1.03 : 1.12)))
    {
        return PauseTuna(TEXT("collect: swim has better yield or route is exhausted"));
    }
    if (bPrecisionApproach)
    {
        // Let the existing forward-only swim converge on the actual overlap.
        SteeringTargetLocation = PrecisionTarget->GetActorLocation();
        bHasSteeringTargetLocation = true;
        return PauseTuna(TEXT("swim: precision approach"));
    }
    if (!SwimPath && CurrentMode == EEnemyAIMode::GoToHook && PriorityReturnWaypoint.IsSet())
    {
        Goal = PriorityReturnWaypoint.GetValue();
        bHasGoal = true;
    }
    if (!bHasGoal || (Prey && bPlanningFinalDuel && !IsFinalDuelOpponentReady()) || IsDashBlockedForRecovery())
    {
        return PauseTuna(TEXT("swim: no route, inactive opponent or recovery"));
    }

    const FVector Desired = (Goal - Here).GetSafeNormal2D();
    if (Desired.IsNearlyZero())
    {
        return PauseTuna(TEXT("swim: awaiting next waypoint"));
    }
    if (!AIAttackComponent->IsTunaDashActive())
    {
        bTunaSharedHitboxEnabled = false;
        FHitResult Hit;
        if (Now < NextTunaStartAt || FVector::DotProduct(OwnerPawn->GetActorForwardVector(), Desired) < 0.5 ||
            (SweepSwimDirection(OwnerPawn->GetActorForwardVector().GetSafeNormal2D(), 180.0f, Hit) && Hit.GetActor() != Prey))
        {
            return false;
        }
        NextTunaStartAt = Now + 0.35;
        if (!AIAttackComponent->StartContinuousTunaDash())
        {
            Log(TEXT("swim: Blueprint rejected start"), Goal);
            return false;
        }
        AddTickPrerequisiteActor(OwnerPawn);
        SteeringTargetLocation = Goal;
        bHasSteeringTargetLocation = true;
        StopSwimPathKeepingVelocity();
        LastTunaElapsed = ReadStrategyNumber(OwnerPawn, TEXT("TunaDashElapsed"));
    }
    else if (bPathMoving)
    {
        StopSwimPathKeepingVelocity();
    }

    DashSteeringDestination = Goal;
    bTunaTrajectoryBlocked = false;
    TickDashSteering(DeltaTime, true);
    if (bTunaTrajectoryBlocked)
    {
        return PauseTuna(TEXT("swim: rolling trajectory blocked"));
    }

    const double Elapsed = ReadStrategyNumber(OwnerPawn, TEXT("TunaDashElapsed"), -1.0);
    if (Elapsed <= LastTunaElapsed && !CallTunaMovementUpdate(DeltaTime))
    {
        return PauseTuna(TEXT("swim: missing UpdateTunaDash"));
    }
    LastTunaElapsed = ReadStrategyNumber(OwnerPawn, TEXT("TunaDashElapsed"), -1.0);
    if (TunaAttackPassTarget.Get() != Prey)
    {
        SyncNPCSharedTunaHitbox(false);
        TunaAttackPassTarget = Prey;
        bTunaAttackPassContact = false;
    }
    if (bEnableNPCSharedTunaHitbox && bCanAttackPrey && IsNPCManagingTunaMovement())
    {
        const ACharacter* OtherCharacter = Cast<ACharacter>(Prey);
        const UCapsuleComponent* OtherCapsule = OtherCharacter ? OtherCharacter->GetCapsuleComponent() : nullptr;
        const double ContactDistance = Character->GetCapsuleComponent()->GetScaledCapsuleRadius() +
            (OtherCapsule ? OtherCapsule->GetScaledCapsuleRadius() : 0.0) + 120.0;
        const double Distance = FVector::Dist2D(Here, Prey->GetActorLocation());
        if (bTunaAttackPassContact && Distance > 1.6 * ContactDistance)
        {
            EndBoredomAttackWindow(true);
            SyncNPCSharedTunaHitbox(false);
            bTunaAttackPassContact = false;
            TunaAttackRearmAt = Now + 0.45;
        }
        if (Now >= TunaAttackRearmAt)
        {
            SyncNPCSharedTunaHitbox(true);
            bTunaAttackPassContact |= Distance <= ContactDistance;
        }
    }
    else
    {
        SyncNPCSharedTunaHitbox(false);
    }
    Log(TEXT("rolling pursuit"), Goal);
    return IsNPCManagingTunaMovement();
}

bool UEnemyAIBrainComponent::TryFinalDuelDirectDash()
{
    if (!bPlanningFinalDuel || !IsFinalDuelOpponentReady() || !AIAttackComponent ||
        IsDashBlockedForRecovery() || IsTunaFishForAI())
    {
        return false;
    }
    AActor* Target = FinalDuelOpponent.Get();
    const FVector Displacement = Target->GetActorLocation() - OwnerPawn->GetActorLocation();
    const FVector Forward = OwnerPawn->GetActorForwardVector().GetSafeNormal2D();
    if (Displacement.SizeSquared2D() > FMath::Square(FinalDuelDirectDashDistance) ||
        FVector::DotProduct(Forward, Displacement.GetSafeNormal2D()) < FMath::Cos(FMath::DegreesToRadians(18.0)) ||
        !HasClearAttackSightline(Target))
    {
        return false;
    }

    FHitResult Hit;
    const double Probe = FMath::Clamp(Displacement.Size2D(), 100.0, 650.0);
    const FVector LaunchDirection = AIAttackComponent->bUseCurrentForwardForDash &&
        !AIAttackComponent->bFaceTargetBeforeDash ? Forward : Displacement.GetSafeNormal2D();
    if (SweepSwimDirection(LaunchDirection, Probe, Hit) && Hit.GetActor() != Target)
    {
        return false;
    }
    PendingDashHeading = LaunchDirection;
    PlanSweepDistance = Probe;
    if (AIAttackComponent->StartDashAttack(Target))
    {
        OwnerAIController->StopMovement();
        bHasSteeringTargetLocation = false;
        LogFinalDuelStatus(TEXT("attack: direct charge fallback"));
        return true;
    }
    PendingDashHeading = FVector::ZeroVector;
    return false;
}
