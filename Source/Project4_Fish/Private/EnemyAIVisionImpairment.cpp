#include "EnemyAIBrainComponent.h"

#include "AIController.h"
#include "EnemyAIAttackComponent.h"
#include "Engine/World.h"
#include "Navigation/PathFollowingComponent.h"

bool UEnemyAIBrainComponent::IsNPCVisionImpaired() const
{
    const UWorld* World = GetWorld();
    return World && GetOwner() && GetOwner()->HasAuthority() &&
        World->GetTimeSeconds() < FMath::Max(NPCInkUntil, NPCFlashUntil);
}

bool UEnemyAIBrainComponent::ApplyNPCInk(AActor* SourceFish, AActor* InkArea, float HoldSeconds, float FadeSeconds)
{
    if (!IsValid(InkArea) || !InkArea->HasAuthority() || InkArea->GetWorld() != GetWorld())
    {
        return false;
    }
    for (auto It = ProcessedInkAreas.CreateIterator(); It; ++It)
    {
        if (!It->IsValid())
        {
            It.RemoveCurrent();
        }
    }
    const TWeakObjectPtr<AActor> Key(InkArea);
    if (ProcessedInkAreas.Contains(Key) ||
        !ApplyNPCVisionEffect(SourceFish, HoldSeconds + FadeSeconds, false))
    {
        return false;
    }
    ProcessedInkAreas.Add(Key);
    return true;
}

bool UEnemyAIBrainComponent::ApplyNPCFlash(AActor* SourceFish, int32 ActivationId, float Range, float Duration)
{
    if (!IsValid(SourceFish) || !OwnerPawn || ActivationId <= 0 || !FMath::IsFinite(Range) || Range <= 0.0f)
    {
        return false;
    }
    const TWeakObjectPtr<AActor> Key(SourceFish);
    const int32* Previous = LastFlashActivation.Find(Key);
    const FVector Offset = SourceFish->GetActorLocation() - OwnerPawn->GetActorLocation();
    if ((Previous && ActivationId <= *Previous) || Offset.SizeSquared() > FMath::Square(static_cast<double>(Range)) ||
        FVector::DotProduct(OwnerPawn->GetActorForwardVector().GetSafeNormal2D(), Offset.GetSafeNormal2D()) <
            FMath::Cos(FMath::DegreesToRadians(VisionHalfAngle)) || !HasClearAttackSightline(SourceFish))
    {
        return false;
    }
    if (!ApplyNPCVisionEffect(SourceFish, Duration, true))
    {
        return false;
    }
    LastFlashActivation.Add(Key, ActivationId);
    return true;
}

bool UEnemyAIBrainComponent::ApplyNPCVisionEffect(AActor* SourceFish, float Duration, bool bFlash)
{
    if (!GetWorld() || !OwnerPawn || !OwnerPawn->HasAuthority() || !IsValid(SourceFish) || SourceFish == OwnerPawn ||
        !SourceFish->HasAuthority() || SourceFish->GetWorld() != GetWorld() || !FMath::IsFinite(Duration) ||
        Duration <= 0.0f || IsBattleActionBlocked() || ReadStrategyFlag(OwnerPawn, TEXT("bFishChangeAnimation")))
    {
        return false;
    }

    const double Now = GetWorld()->GetTimeSeconds();
    // Match BP_PlayerBase: an active flash rejects new ink, and active ink rejects a new flash.
    if (Now < (bFlash ? NPCInkUntil : NPCFlashUntil))
    {
        return false;
    }
    double& Expiry = bFlash ? NPCFlashUntil : NPCInkUntil;
    if (Now + Duration <= Expiry)
    {
        return false;
    }
    const bool bFirst = !IsNPCVisionImpaired();
    Expiry = Now + Duration;
    NPCImpairmentSource = SourceFish;
    bNPCVisionWasImpaired = true;
    if (bFirst)
    {
        // Keep the last snapshot taken before the effect, dropping paths that were aimed at a live actor.
        ClearSwimRoute();
        bRebasePursuit = true;
        bEmergencyFleePending = false;
        RecentDamageCauser.Reset();
        PreviousDamageCauser.Reset();
        DashSteeringTarget.Reset();
        NextDashSteeringPlanAt = 0.0;
        bHasSteeringTargetLocation = false;
        if (OwnerAIController)
        {
            OwnerAIController->StopMovement();
        }
    }
    if (auto* SourceBrain = SourceFish->FindComponentByClass<UEnemyAIBrainComponent>())
    {
        SourceBrain->RecordNPCSortieAbility(true);
        SourceBrain->MarkNPCMeaningfulActivity();
    }
    if (bDebugNPCStrategy)
    {
        UE_LOG(LogTemp, Display, TEXT("[NPC Vision] %s %s applied by %s for %.2fs; last seen=%s"),
            *GetNameSafe(OwnerPawn), bFlash ? TEXT("flash") : TEXT("ink"), *GetNameSafe(SourceFish), Duration,
            *GetNameSafe(NPCObservedFish.Get()));
    }
    return true;
}

void UEnemyAIBrainComponent::ClearNPCVisionImpairment()
{
    if (GetOwner() && GetOwner()->HasAuthority())
    {
        NPCInkUntil = NPCFlashUntil = 0.0;
        NPCObservedFish.Reset();
        NPCImpairmentSource.Reset();
        NPCObservationAt = -1.0;
        bNPCVisionWasImpaired = false;
        // Keep cast identifiers across the lifecycle boundary so delayed duplicate overlaps cannot reapply them.
    }
}

void UEnemyAIBrainComponent::UpdateNPCObservation()
{
    if (bNPCVisionWasImpaired)
    {
        ClearSwimRoute();
        bHasSteeringTargetLocation = false;
        bNPCVisionWasImpaired = false;
        NPCImpairmentSource.Reset();
        NextDashPlan = 0.0;
        NextDashSteeringPlanAt = 0.0;
        NextStrategyEvaluation = 0.0;
        SetNextDecisionTime(0.0f, 0.0f);
        if (bDebugNPCStrategy)
        {
            UE_LOG(LogTemp, Display, TEXT("[NPC Vision] %s effect ended; normal sensing restored"), *GetNameSafe(OwnerPawn));
        }
    }

    AActor* Fish = CurrentMode == EEnemyAIMode::Flee ? GetFleeSourceActor() : TargetFishActor;
    if (IsValid(Fish) && HasClearAttackSightline(Fish))
    {
        NPCObservedFish = Fish;
        NPCObservedPosition = Fish->GetActorLocation();
        NPCObservedVelocity = Fish->GetVelocity();
        NPCObservationAt = GetWorld()->GetTimeSeconds();
        LastEnemyRecognizedAt = NPCObservationAt;
    }
}

void UEnemyAIBrainComponent::TickImpairedNPCMovement(float DeltaTime)
{
    const double Now = GetWorld()->GetTimeSeconds();
    const FVector Here = OwnerPawn->GetActorLocation();
    const FVector Forward = OwnerPawn->GetActorForwardVector().GetSafeNormal2D();
    const double Age = NPCObservationAt >= 0.0 ? Now - NPCObservationAt : ImpairedMemorySeconds;
    const double Confidence = FMath::Clamp(1.0 - Age / FMath::Max(0.1f, ImpairedMemorySeconds), 0.0, 1.0);
    const bool bCombatMode = bPlanningFinalDuel || CurrentMode == EEnemyAIMode::Attack || CurrentMode == EEnemyAIMode::Flee;
    FVector Goal = Here + Forward * 650.0;
    if (bCombatMode && Confidence > 0.0)
    {
        const FVector Estimate = NPCObservedPosition + NPCObservedVelocity * FMath::Min(Age, 0.75) * Confidence;
        const FVector Offset = (Estimate - Here).GetSafeNormal2D();
        Goal = CurrentMode == EEnemyAIMode::Flee && !bPlanningFinalDuel ? Here - Offset * 900.0 : Estimate;
    }
    else if (!bCombatMode && CurrentMode == EEnemyAIMode::GoToHook && IsHookTargetValid())
    {
        Goal = TargetHookActor->GetActorLocation();
    }
    else if (!bCombatMode && CurrentMode == EEnemyAIMode::Devour && IsTargetPlanktonValid())
    {
        Goal = TargetPlanktonActor->GetActorLocation();
    }

    if (AIAttackComponent && AIAttackComponent->IsCharging())
    {
        PendingDashHeading = (Goal - Here).GetSafeNormal2D();
        TickMovingCharge(DeltaTime);
    }
    else if (AIAttackComponent && (AIAttackComponent->IsDashing() || AIAttackComponent->IsTunaDashActive()))
    {
        const bool bTuna = AIAttackComponent->IsTunaDashActive();
        DashSteeringDestination = Goal;
        TickDashSteering(DeltaTime, bTuna);
        if (bTuna)
        {
            const double Elapsed = ReadStrategyNumber(OwnerPawn, TEXT("TunaDashElapsed"), -1.0);
            if (Elapsed <= LastTunaElapsed)
            {
                CallTunaMovementUpdate(DeltaTime);
            }
            LastTunaElapsed = ReadStrategyNumber(OwnerPawn, TEXT("TunaDashElapsed"), -1.0);
            if (bTunaTrajectoryBlocked)
            {
                SyncNPCSharedTunaHitbox(false);
                AIAttackComponent->StopDashForRecovery();
            }
        }
        UpdateStuckDetection(bTuna ? EStuckMovement::TunaDash : EStuckMovement::Dash);
    }
    else
    {
        if (ShouldMakeDecision())
        {
            if (Confidence <= 0.0 && bCombatMode)
            {
                MoveToRandomLocation();
            }
            else
            {
                MoveByARuleToLocation(Goal);
            }
            SetNextDecisionTime(0.35f, 0.55f);
            const FVector Aim = (Goal - Here).GetSafeNormal2D();
            FHitResult Hit;
            if (bCombatMode && Confidence > 0.35 && AIAttackComponent && Now >= NextImpairedDashAt &&
                (bPlanningFinalDuel || !IsAttackLocked()) && FVector::DotProduct(Forward, Aim) > 0.88 &&
                !SweepSwimDirection(Forward, 350.0f, Hit))
            {
                NextImpairedDashAt = Now + 1.2;
                PendingDashHeading = Forward;
                PlanSweepDistance = 350.0f;
                if (AIAttackComponent->StartDashAttack(nullptr))
                {
                    OwnerAIController->StopMovement();
                    bHasSteeringTargetLocation = false;
                }
            }
        }
        if (bHasSteeringTargetLocation)
        {
            MoveForwardOnlyToLocation(SteeringTargetLocation, DeltaTime);
        }
        const bool bMoving = bHasSteeringTargetLocation ||
            OwnerAIController->GetMoveStatus() == EPathFollowingStatus::Moving;
        UpdateStuckDetection(bMoving ? EStuckMovement::Swim : EStuckMovement::None);
    }

    if ((bDebugNPCStrategy || bDebugDashPlan) && Now >= NextNPCImpairmentLogAt)
    {
        NextNPCImpairmentLogAt = Now + 2.0;
        UE_LOG(LogTemp, Display, TEXT("[NPC Vision] %s ink=%.1fs flash=%.1fs source=%s memory=%s pos=%s velocity=%s confidence=%.2f duel=%d"),
            *GetNameSafe(OwnerPawn), FMath::Max(0.0, NPCInkUntil - Now), FMath::Max(0.0, NPCFlashUntil - Now),
            *GetNameSafe(NPCImpairmentSource.Get()), *GetNameSafe(NPCObservedFish.Get()),
            *NPCObservedPosition.ToCompactString(), *NPCObservedVelocity.ToCompactString(), Confidence, bPlanningFinalDuel);
    }
}

bool UEnemyAIBrainComponent::ShouldNPCUseDisruptionAbility(float AbilityRange) const
{
    if (!OwnerPawn || !OwnerPawn->HasAuthority() || IsNPCVisionImpaired() || IsBattleActionBlocked() || AbilityRange <= 0.0f)
    {
        return false;
    }
    AActor* Threat = nullptr;
    AActor* Enemy = FindPreferredAttackTarget(AbilityRange, true, nullptr, &Threat);
    if (IsValid(TargetFishActor) && HasClearAttackSightline(TargetFishActor))
    {
        Enemy = TargetFishActor;
    }
    const auto CanAffect = [this, AbilityRange](AActor* Fish)
    {
        return IsValid(Fish) && FVector::DistSquared(OwnerPawn->GetActorLocation(), Fish->GetActorLocation()) <=
            FMath::Square(static_cast<double>(AbilityRange)) && HasClearAttackSightline(Fish);
    };
    const double HPFraction = ReadStrategyNumber(OwnerPawn, TEXT("HP")) /
        FMath::Max(1.0, ReadStrategyNumber(OwnerPawn, TEXT("MaxHP")));
    if (CanAffect(Threat) && (CurrentMode == EEnemyAIMode::Flee || HPFraction < 0.55 || GetOwnerItemAmount() >= 20 ||
        ReadStrategyFlag(Threat, TEXT("Dash_Now")) || (Enemy != Threat && CanAffect(Enemy))))
    {
        return true;
    }
    return (CurrentMode == EEnemyAIMode::Attack || bPlanningFinalDuel) && CanAffect(Enemy);
}
