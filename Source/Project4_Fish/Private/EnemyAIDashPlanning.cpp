#include "EnemyAIBrainComponent.h"

#include "NavigationSystem.h"
#include "NavigationPath.h"

#include "AIController.h"
#include "AITunaDashInterface.h"
#include "DrawDebugHelpers.h"
#include "EnemyAIAttackComponent.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/InputSettings.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "Components/CapsuleComponent.h"
#include "UObject/UnrealType.h"
#include "TimerManager.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
int64 ReadBattlePhase(const UWorld* World)
{
    const AGameStateBase* State = World ? World->GetGameState() : nullptr;
    if (!State)
    {
        return INDEX_NONE;
    }
    if (const auto* Phase = FindFProperty<FEnumProperty>(State->GetClass(), TEXT("BattlePhase")))
    {
        return Phase->GetUnderlyingProperty()->GetSignedIntPropertyValue(
            Phase->ContainerPtrToValuePtr<void>(State));
    }
    if (const auto* Phase = FindFProperty<FByteProperty>(State->GetClass(), TEXT("BattlePhase")))
    {
        return Phase->GetPropertyValue_InContainer(State);
    }
    return INDEX_NONE;
}

// E_BattlePhase from BP_GameMode's EnterBattleInGame and EnterBattleResults.
constexpr int64 InGamePhase = 1;
constexpr int64 ResultsPhase = 2;

double MaxVelocityTurnDegrees(double Speed, double Acceleration, double DeltaTime)
{
    // The chord between two equal-length velocity vectors is 2 * speed * sin(angle / 2).
    return 2.0 * FMath::RadiansToDegrees(FMath::Asin(
        FMath::Clamp(Acceleration * DeltaTime / (2.0 * FMath::Max(1.0, Speed)), 0.0, 1.0)));
}
}

bool UEnemyAIBrainComponent::IsNPCBattleInGame() const
{
    return ReadBattlePhase(GetWorld()) == InGamePhase;
}

bool UEnemyAIBrainComponent::IsBattleFinished() const
{
    return ReadBattlePhase(GetWorld()) == ResultsPhase;
}

bool UEnemyAIBrainComponent::IsBattleActionBlocked() const
{
    if (IsBattleFinished())
    {
        return true;
    }
    const AActor* Owner = GetOwner();
    if (!Owner)
    {
        return true;
    }
    const auto IsSet = [Owner](FName Name)
    {
        const auto* Flag = FindFProperty<FBoolProperty>(Owner->GetClass(), Name);
        return Flag && Flag->GetPropertyValue_InContainer(Owner);
    };
    return IsSet(TEXT("bHooked")) || IsSet(TEXT("bPurchasePhase")) ||
        IsSet(TEXT("bAnimDead")) || IsSet(TEXT("bBattleEliminated"));
}

void UEnemyAIBrainComponent::RefreshFinalDuel()
{
    bPlanningFinalDuel = false;
    FinalDuelOpponent.Reset();
    if (!GetOwner() || !GetOwner()->HasAuthority() || ReadBattlePhase(GetWorld()) != InGamePhase)
    {
        return;
    }

    const AGameStateBase* State = GetWorld()->GetGameState();
    if (!State)
    {
        return;
    }
    if (BattleSurvivors.Get() && BattleSurvivors->GetOwner() != State)
    {
        BattleSurvivors.Reset();
    }
    if (!BattleSurvivors.IsValid() && GetWorld()->GetTimeSeconds() >= NextDuelCheck)
    {
        NextDuelCheck = GetWorld()->GetTimeSeconds() + 0.75;
        for (UActorComponent* Component : State->GetComponents())
        {
            if (FindFProperty<FIntProperty>(Component->GetClass(), TEXT("LivingParticipantCount")) &&
                FindFProperty<FArrayProperty>(Component->GetClass(), TEXT("LivingParticipants")))
            {
                BattleSurvivors = Component;
                break;
            }
        }
    }

    const UActorComponent* Survivors = BattleSurvivors.Get();
    if (!Survivors)
    {
        return;
    }
    const auto* Count = FindFProperty<FIntProperty>(Survivors->GetClass(), TEXT("LivingParticipantCount"));
    const int32 LivingCount = Count ? Count->GetPropertyValue_InContainer(Survivors) : 0;
    StrategyStartingCount = FMath::Max(StrategyStartingCount, LivingCount);
    if (StrategyFirstInGameTime < 0.0 && LivingCount > 0)
    {
        StrategyFirstInGameTime = GetWorld()->GetTimeSeconds();
    }
    if (LivingCount != 2)
    {
        LastFinalDuelStatus.Reset();
        return;
    }
    const auto* Roster = FindFProperty<FArrayProperty>(Survivors->GetClass(), TEXT("LivingParticipants"));
    const auto* Entry = Roster ? CastField<FObjectPropertyBase>(Roster->Inner) : nullptr;
    if (!Entry)
    {
        LogFinalDuelStatus(TEXT("unavailable: official roster property not readable"));
        return;
    }
    FScriptArrayHelper Participants(Roster, Roster->ContainerPtrToValuePtr<void>(Survivors));
    if (Participants.Num() != 2)
    {
        LogFinalDuelStatus(TEXT("unavailable: official count and roster disagree"));
        return;
    }
    bool bOwnerAlive = false;
    APawn* Opponent = nullptr;
    for (int32 Index = 0; Index < Participants.Num(); ++Index)
    {
        APawn* Participant = Cast<APawn>(Entry->GetObjectPropertyValue(Participants.GetRawPtr(Index)));
        if (Participant == GetOwner())
        {
            bOwnerAlive = true;
        }
        else if (IsValid(Participant))
        {
            Opponent = Participant;
        }
    }
    if (bOwnerAlive && IsValid(Opponent))
    {
        FinalDuelOpponent = Opponent;
        bPlanningFinalDuel = true;
    }
    else
    {
        LogFinalDuelStatus(TEXT("unavailable: owner or live opponent pawn missing from roster"));
    }
}

bool UEnemyAIBrainComponent::IsFinalDuelOpponentReady() const
{
    const AActor* Opponent = FinalDuelOpponent.Get();
    return IsValid(Opponent) && ReadStrategyNumber(Opponent, TEXT("HP"), 1.0) > 0.0 &&
        !ReadStrategyFlag(Opponent, TEXT("bHooked")) && !ReadStrategyFlag(Opponent, TEXT("bPurchasePhase")) &&
        !ReadStrategyFlag(Opponent, TEXT("bAnimDead")) && !ReadStrategyFlag(Opponent, TEXT("bBattleEliminated"));
}

void UEnemyAIBrainComponent::LogFinalDuelStatus(const TCHAR* Status)
{
    if (!bDebugNPCStrategy || !GetWorld() || (!bPlanningFinalDuel &&
        ReadStrategyNumber(BattleSurvivors.Get(), TEXT("LivingParticipantCount")) != 2.0))
    {
        return;
    }
    const double Now = GetWorld()->GetTimeSeconds();
    if (LastFinalDuelStatus == Status && Now < NextFinalDuelLogAt)
    {
        return;
    }
    LastFinalDuelStatus = Status;
    NextFinalDuelLogAt = Now + 3.0;
    UE_LOG(LogTemp, Display, TEXT("[NPC Final Duel] %s active=%d target=%s mode=%d aiAttackLock=%d %s"),
        *GetNameSafe(GetOwner()), bPlanningFinalDuel, *GetNameSafe(FinalDuelOpponent.Get()),
        static_cast<int32>(CurrentMode), IsAttackLocked(), Status);
}

double UEnemyAIBrainComponent::EvaluateDashFishContact(const TArray<FDashObservedFish>& Fish, const FVector& From,
    const FVector& To, double StartTime, double Step, double Radius, double HalfHeight)
{
    double Risk = 0.0;
    // Use short observed extrapolation, with no assumed future inputs beyond that window.
    const double StartPrediction = FMath::Min(StartTime, 0.9);
    const double EndPrediction = FMath::Min(StartTime + Step, 0.9);
    for (const FDashObservedFish& Other : Fish)
    {
        const FVector A = From - (Other.Position + Other.Velocity * StartPrediction);
        const FVector B = To - (Other.Position + Other.Velocity * EndPrediction);
        const FVector Delta = B - A;
        const double LengthSquared = Delta.SizeSquared2D();
        const double Dot = A.X * Delta.X + A.Y * Delta.Y;
        const double Fraction = LengthSquared > UE_SMALL_NUMBER ? FMath::Clamp(-Dot / LengthSquared, 0.0, 1.0) : 0.0;
        const FVector Closest = A + Delta * Fraction;
        if (FMath::Abs(Closest.Z) <= HalfHeight + Other.HalfHeight)
        {
            const double Buffer = Radius + Other.Radius + 80.0;
            const double Contact = FMath::Clamp(1.0 - Closest.Size2D() / FMath::Max(1.0, Buffer), 0.0, 1.0);
            Risk = FMath::Max(Risk, Contact / (1.0 + 0.8 * StartTime));
        }
    }
    return Risk;
}

double UEnemyAIBrainComponent::GetTransitDashContactWeight() const
{
    switch (CurrentMode)
    {
    case EEnemyAIMode::GoToHook: return TransitDashFishContactPenalty * 1.25;
    case EEnemyAIMode::SpawnMove:
    case EEnemyAIMode::Devour: return TransitDashFishContactPenalty * 0.75;
    case EEnemyAIMode::Flee: return TransitDashFishContactPenalty * 0.55;
    case EEnemyAIMode::Wander: return TransitDashFishContactPenalty;
    default: return 0.0;
    }
}

bool UEnemyAIBrainComponent::TryPlannedDash(const FVector& Goal, AActor* Subject, bool bPursuit, bool bEscape)
{
    if (!OwnerPawn || !OwnerPawn->HasAuthority())
    {
        return false;
    }
    if (IsTunaFishForAI() || IsNPCVisionImpaired())
    {
        return false;
    }
    const bool bCharging = AIAttackComponent && AIAttackComponent->IsCharging();
    const bool bCollection = CurrentMode == EEnemyAIMode::Devour && bHasCollectionRoute;
    if (!bCharging && !bPursuit && !bEscape && IsRouteDashSuppressed(Goal))
    {
        PlanDirection = FVector::ZeroVector;
        LogDashDecision(TEXT("swim: route approach or oscillation recovery"));
        return false;
    }

    if (!AIAttackComponent || IsBattleActionBlocked() || IsDashBlockedForRecovery() ||
        (AIAttackComponent->IsAttacking() && !bCharging) || AIAttackComponent->IsTunaDashActive())
    {
        LogDashDecision(TEXT("swim: attack component unavailable, action lock, recovery or already attacking"));
        PlanDirection = FVector::ZeroVector;
        return false;
    }
    if (!AIAttackComponent->bUseCurrentForwardForDash || AIAttackComponent->bFaceTargetBeforeDash)
    {
        LogDashDecision(TEXT("swim: Attack Component must release along current forward"));
        PlanDirection = FVector::ZeroVector;
        return false;
    }

    const double Now = GetWorld()->GetTimeSeconds();
    if (PlanMode != CurrentMode || PlanSubject.Get() != Subject)
    {
        PlanMode = CurrentMode;
        PlanSubject = Subject;
        PlanDirection = FVector::ZeroVector;
        LastPlanObservation = 0.0;
        NextDashPlan = 0.0;
    }
    const FVector Origin = OwnerPawn->GetActorLocation();
    const FVector Forward = OwnerPawn->GetActorForwardVector().GetSafeNormal2D();
    const FVector Preferred = (Goal - Origin).GetSafeNormal2D();
    if (Preferred.IsNearlyZero())
    {
        return false;
    }

    constexpr double LaunchAngle = 18.0;
    const bool bStillAligning = !bCharging && !PlanDirection.IsNearlyZero() && Now < PlanHoldUntil &&
        FVector::DistSquared2D(Goal, PlanGoal) < FMath::Square(800.0) &&
        FVector::DotProduct(Preferred, PlanDirection) > 0.25;
    if (Now >= NextDashPlan && !bStillAligning)
    {
        NextDashPlan = Now + FMath::Max(0.08f, DashPlanInterval) * FMath::FRandRange(0.85f, 1.15f);
        const FVector PreviousDirection = bCharging ? PendingDashHeading : PlanDirection;
        PlanDirection = FVector::ZeroVector;
        PlanGoal = Goal;

        const ACharacter* Character = Cast<ACharacter>(OwnerPawn);
        const auto* Movement = Character ? Character->GetCharacterMovement() : nullptr;
        if (!Movement)
        {
            return false;
        }
        const bool bTuna = OwnerPawn->Implements<UAITunaDashInterface>() &&
            IAITunaDashInterface::Execute_IsAITuna(OwnerPawn);
        const double Charge = bCharging ? FMath::Max(0.0f, GetWorld()->GetTimerManager().GetTimerRemaining(MovingChargeTimer))
            : ResolveChargeDuration(AIAttackComponent->ChargeTime);
        const double SwimSpeed = FMath::Max(0.0f, Movement->MaxWalkSpeed);
        const double ChargeSpeed = bCharging ? SwimSpeed : GetChargeSwimSpeed(SwimSpeed);
        const auto ReadFishNumber = [this](FName Name, double Fallback)
        {
            const auto* Property = FindFProperty<FNumericProperty>(OwnerPawn->GetClass(), Name);
            return Property && Property->IsFloatingPoint()
                ? Property->GetFloatingPointPropertyValue(Property->ContainerPtrToValuePtr<void>(OwnerPawn))
                : Fallback;
        };
        const double DashSpeed = bTuna ? ReadFishNumber(TEXT("MaxDashSpeed"), AIAttackComponent->DashPower)
            : AIAttackComponent->DashPower;
        const double TunaStartSpeed = ReadFishNumber(TEXT("NormalSpeed"), SwimSpeed);
        const double TunaRampTime = FMath::Max(0.01, ReadFishNumber(TEXT("TimeRequiredToCompleteTheCharge"), Charge));
        constexpr double Step = 0.10;
        constexpr int32 MaxSteps = 50;
        const double Horizon = FMath::Clamp(FMath::Max(static_cast<double>(DashPlanHorizon), Charge + 0.6),
            0.5, Step * MaxSteps);
        const int32 Steps = FMath::CeilToInt(Horizon / Step);
        if (!FMath::IsFinite(Charge) || (!bCharging && Charge <= 0.0) || Charge >= Horizon || DashSpeed <= 0.0)
        {
            LogDashDecision(TEXT("swim: invalid speed or charge outside forecast"));
            return false;
        }

        const FVector TargetOrigin = Subject ? Subject->GetActorLocation() : Goal;
        FVector TargetVelocity = Subject ? Subject->GetVelocity() : FVector::ZeroVector;
        TargetVelocity.Z = 0.0;
        const double ObservationDelta = Now - LastPlanObservation;
        double TargetTurnRate = 0.0;
        if (ObservationDelta > 0.0 && ObservationDelta < 0.8 &&
            !TargetVelocity.IsNearlyZero() && !LastPlanVelocity.IsNearlyZero())
        {
            TargetTurnRate = FMath::Clamp(FMath::FindDeltaAngleDegrees(
                LastPlanVelocity.Rotation().Yaw, TargetVelocity.Rotation().Yaw) / ObservationDelta, -120.0, 120.0);
        }
        LastPlanVelocity = TargetVelocity;
        LastPlanObservation = Now;

        FVector TargetPath[MaxSteps + 1];
        TargetPath[0] = TargetOrigin;
        for (int32 Index = 1; Index <= Steps; ++Index)
        {
            const double Time = Step * (Index - 0.5);
            // A recent turn is useful near the present. Its influence fades over the forecast.
            const double Turn = TargetTurnRate * (1.0 - FMath::Exp(-Time));
            TargetPath[Index] = TargetPath[Index - 1] +
                TargetVelocity.RotateAngleAxis(Turn, FVector::UpVector) * Step;
        }

        const ACharacter* TargetCharacter = Cast<ACharacter>(Subject);
        const double TargetRadius = TargetCharacter ? TargetCharacter->GetCapsuleComponent()->GetScaledCapsuleRadius() : 0.0;
        const UCapsuleComponent* Body = Character->GetCapsuleComponent();
        const double ContactRadius = Body->GetScaledCapsuleRadius() + TargetRadius;
        TArray<FDashObservedFish> ObservedFish;
        if (!bPursuit)
        {
            GatherDashObservedFish(Origin, FMath::Clamp(DashSpeed * 1.4, 900.0, 9000.0), ObservedFish);
        }
        const double ContactWeight = GetTransitDashContactWeight();
        const double DashDuration = bTuna ? FMath::Min(1.5, Horizon - Charge)
            : FMath::Max(0.0f, AIAttackComponent->DashDuration);
        const double Braking = FMath::Max(0.0f, Movement->GetMaxBrakingDeceleration());
        const double Drag = FMath::Max(0.0f, FMath::Max(Movement->FallingLateralFriction,
            Movement->bUseSeparateBrakingFriction ? Movement->BrakingFriction : 0.0f) * Movement->BrakingFrictionFactor);

        struct FCandidate
        {
            FVector Direction;
            double Score;
            double SweepDistance;
            double AlignTime;
            FVector ReleasePosition;
            FVector ClosestPosition;
            FVector ReleaseDirection;
            TArray<FVector> ChargePath;
            double FishContactPenalty;
            int32 CollectHits;
            double CollectRate;
        };
        TArray<FCandidate, TInlineAllocator<27>> Candidates;
        constexpr double Angles[] = {0.0, -15.0, 15.0, -30.0, 30.0, -50.0, 50.0, -75.0, 75.0};
        int32 NoProgress = 0;
        int32 Overshoot = 0;
        int32 OutsideHorizon = 0;
        int32 Blocked = 0;
        int32 PoorCollection = 0;
        double BestCollectionRate = 0.0;
        if (bDebugDashPlan && Subject)
        {
            for (int32 Index = 1; Index <= Steps; ++Index)
            {
                DrawDebugLine(GetWorld(), TargetPath[Index - 1], TargetPath[Index], FColor::Yellow,
                    false, DashPlanInterval, 0, 1.5f);
            }
        }
        for (const double Angle : Angles)
        {
            const FVector Direction = Preferred.RotateAngleAxis(Angle, FVector::UpVector);
            const double YawError = FMath::Abs(FMath::FindDeltaAngleDegrees(Forward.Rotation().Yaw, Direction.Rotation().Yaw));
            const double AlignTime = YawError > LaunchAngle ? FMath::Loge(YawError / LaunchAngle) /
                FMath::Max(0.01f, TurnInterpSpeed) : 0.0;
            // Release follows the existing charge timer. No extra waiting slot is scheduled.
            const double Wait = bCharging ? 0.0 : AlignTime;
            const double ReleaseAt = Wait + Charge;
            if (ReleaseAt >= Horizon)
            {
                ++OutsideHorizon;
                continue;
            }
            FVector Position = Origin;
            FVector ReleasePosition = Origin;
            FVector ClosestPosition = TargetOrigin;
            FRotator SimulatedRotation = Forward.Rotation();
            FVector LaunchDirection = Forward;
            FVector Velocity = Movement->Velocity;
            Velocity.Z = 0.0;
            TArray<FVector> ChargePath;
            if (bDebugDashPlan) ChargePath.Add(Origin);
            double DashTravel = 0.0;
            double MinDistance = TNumericLimits<double>::Max();
            double HitTime = Horizon;
            double Gain = 0.0;
            double RelativeGain = 0.0;
            double InstantSpeed = DashSpeed;
            double FishContactRisk = 0.0;
            uint32 CollectionHits = 0;
            double LastCollectTime = 0.0;
            const double InitialDistance = FVector::Dist2D(Origin, TargetOrigin);
            for (int32 Index = 1; Index <= Steps; ++Index)
            {
                const double Time = (Index - 0.5) * Step;
                const double DashAge = Time - ReleaseAt;
                const bool bDash = DashAge >= 0.0 && DashAge < DashDuration;
                const bool bChargeStep = Time >= Wait && DashAge < 0.0;
                if (DashAge < 0.0)
                {
                    SimulatedRotation = FMath::RInterpTo(SimulatedRotation, Direction.Rotation(),
                        Step, bChargeStep ? 25.0f : TurnInterpSpeed);
                    LaunchDirection = SimulatedRotation.Vector();
                    const double Speed = bChargeStep ? ChargeSpeed : SwimSpeed;
                    Velocity = FMath::VInterpConstantTo(Velocity, LaunchDirection * Speed, Step,
                        FMath::Max(Movement->GetMaxAcceleration(), Movement->GetMaxBrakingDeceleration()));
                    ReleasePosition = Position + Velocity * Step;
                    if (bChargeStep && bDebugDashPlan) ChargePath.Add(ReleasePosition);
                }
                const double Speed = bDash ? (bTuna ? FMath::Lerp(TunaStartSpeed, DashSpeed,
                    FMath::Clamp(DashAge / TunaRampTime, 0.0, 1.0)) : InstantSpeed) : SwimSpeed;
                const FVector Next = DashAge < 0.0 ? ReleasePosition : Position + LaunchDirection * Speed * Step;
                if (bCollection && (bDash || DashAge < 0.0))
                {
                    const uint32 UpdatedHits = AccumulateCollectionHits(CollectionHits, Position, Next);
                    if (UpdatedHits != CollectionHits)
                    {
                        LastCollectTime = Index * Step;
                        CollectionHits = UpdatedHits;
                    }
                }
                if (bDash)
                {
                    DashTravel += Speed * Step;
                    FishContactRisk = FMath::Max(FishContactRisk, EvaluateDashFishContact(ObservedFish, Position, Next,
                        (Index - 1) * Step, Step, Body->GetScaledCapsuleRadius(), Body->GetScaledCapsuleHalfHeight()));
                    InstantSpeed = FMath::Max(0.0, InstantSpeed - (Braking + Drag * InstantSpeed) * Step);
                    FVector A = Position - TargetPath[Index - 1];
                    FVector B = Next - TargetPath[Index];
                    A.Z = B.Z = 0.0;
                    const FVector Segment = B - A;
                    const double Fraction = Segment.IsNearlyZero() ? 0.0 :
                        FMath::Clamp(-FVector::DotProduct(A, Segment) / Segment.SizeSquared(), 0.0, 1.0);
                    const double Distance = (A + Segment * Fraction).Size2D();
                    if (Distance < MinDistance)
                    {
                        MinDistance = Distance;
                        ClosestPosition = FMath::Lerp(Position, Next, Fraction);
                    }
                    if (bPursuit && Distance <= ContactRadius &&
                        FMath::Abs(Origin.Z - TargetPath[Index].Z) <= ContactRadius)
                    {
                        HitTime = FMath::Min(HitTime, (Index - 1 + Fraction) * Step);
                    }
                    const FVector Baseline = Origin + Preferred * SwimSpeed * (Index * Step);
                    const double SwimDistance = FVector::Dist2D(Baseline, TargetPath[Index]);
                    const double EndOfStepDistance = B.Size2D();
                    Gain = FMath::Max(Gain, bEscape ? EndOfStepDistance - InitialDistance : InitialDistance - Distance);
                    RelativeGain = FMath::Max(RelativeGain, bEscape
                        ? EndOfStepDistance - SwimDistance : SwimDistance - Distance);
                }
                Position = Next;
            }
            const bool bHit = HitTime < Horizon;
            const int32 CollectCount = CountCollectionHits(CollectionHits);
            const double CollectRate = CollectCount / FMath::Max(0.55, FMath::Max(LastCollectTime, ReleaseAt + DashDuration));
            const double SafeCollectRate = CollectRate / (1.0 + FMath::Max(0.0, ContactWeight * FishContactRisk) / 900.0);
            BestCollectionRate = FMath::Max(BestCollectionRate, SafeCollectRate);
            if (bCollection && (CollectCount < 2 || SafeCollectRate <= CollectionSwimRate * 1.12))
            {
                ++PoorCollection;
                continue;
            }
            if (DashTravel <= 0.0 || (!bCollection && !bHit && Gain <= DashPlanMinProgress && RelativeGain <= DashPlanMinProgress))
            {
                ++NoProgress;
                continue;
            }
            if (CurrentMode == EEnemyAIMode::GoToHook && DashTravel > FVector::Dist2D(Origin, Goal) + ContactRadius)
            {
                ++Overshoot;
                continue;
            }
            const double EndDistance = FVector::Dist2D(Position, TargetPath[Steps]);
            const double Score = Gain + 0.25 * RelativeGain - 180.0 * Wait - FMath::Abs(Angle) * 2.0 +
                (bPursuit ? -0.12 * MinDistance - 0.05 * EndDistance : 0.0) +
                (bHit ? 4000.0 - 450.0 * HitTime : 0.0);
            const double Stability = bCharging ? 160.0 * FVector::DotProduct(Direction, PreviousDirection) : 0.0;
            const double FishPenalty = ContactWeight * FishContactRisk;
            const double CollectionScore = bCollection ? 850.0 * SafeCollectRate - 0.24 * EndDistance : 0.0;
            Candidates.Add({Direction, (bCollection ? CollectionScore : Score) + Stability - FishPenalty, DashTravel, AlignTime,
                ReleasePosition, ClosestPosition, LaunchDirection, MoveTemp(ChargePath), FishPenalty, CollectCount, SafeCollectRate});
            if (bDebugDashPlan)
            {
                DrawDebugLine(GetWorld(), Origin, Origin + Direction * DashTravel,
                    FishPenalty > 0.0 ? FColor::Orange : FColor(100, 100, 100),
                    false, DashPlanInterval, 0, 1.0f);
            }
        }
        Candidates.Sort([](const FCandidate& A, const FCandidate& B) { return A.Score > B.Score; });
        for (int32 Index = 0; Index < FMath::Min(5, Candidates.Num()); ++Index)
        {
            const FCandidate& Candidate = Candidates[Index];
            FHitResult Hit;
            if (!bCharging && SweepSwimDirection(Candidate.Direction, Candidate.SweepDistance, Hit) &&
                (!bPursuit || !Subject || Hit.GetActor() != Subject))
            {
                ++Blocked;
                if (bDebugDashPlan)
                {
                    DrawDebugLine(GetWorld(), Origin, Hit.Location, FColor::Red, false, DashPlanInterval, 0, 2.0f);
                }
                continue;
            }
            PlanDirection = bCharging && !PreviousDirection.IsNearlyZero()
                ? FMath::Lerp(PreviousDirection, Candidate.Direction, 0.55).GetSafeNormal2D()
                : Candidate.Direction;
            PredictedIntercept = Candidate.ClosestPosition;
            PlanSweepDistance = Candidate.SweepDistance;
            if (bCollection)
            {
                if (bDebugDashPlan || bDebugNPCStrategy)
                {
                    UE_LOG(LogTemp, Log, TEXT("[NPC Collect Dash] %s candidate items=%d dash=%.2f swim=%.2f riskPenalty=%.1f"),
                        *GetNameSafe(OwnerPawn), Candidate.CollectHits, Candidate.CollectRate, CollectionSwimRate, Candidate.FishContactPenalty);
                }
                PlannedCollectionHits = Candidate.CollectHits;
            }
            if (bDebugDashPlan && !ObservedFish.IsEmpty())
            {
                UE_LOG(LogTemp, Log, TEXT("[NPC Transit Path] %s mode=%d steering=0 observed=%d score=%.1f contactPenalty=%.1f"),
                    *GetNameSafe(OwnerPawn), static_cast<int32>(CurrentMode), ObservedFish.Num(),
                    Candidate.Score, Candidate.FishContactPenalty);
            }
            PlanHoldUntil = Now + FMath::Clamp(Candidate.AlignTime + 0.7, 0.7, 2.5);
            if (bDebugDashPlan)
            {
                if (Subject) DrawDebugPoint(GetWorld(), TargetOrigin, 12.0f, FColor::Yellow, false, DashPlanInterval);
                for (int32 PointIndex = 1; PointIndex < Candidate.ChargePath.Num(); ++PointIndex)
                {
                    DrawDebugLine(GetWorld(), Candidate.ChargePath[PointIndex - 1], Candidate.ChargePath[PointIndex],
                        FColor::Green, false, DashPlanInterval, 0, 2.0f);
                }
                DrawDebugPoint(GetWorld(), Candidate.ReleasePosition, 12.0f, FColor::White, false, DashPlanInterval);
                DrawDebugPoint(GetWorld(), Candidate.ClosestPosition, 14.0f, FColor::Magenta, false, DashPlanInterval);
                DrawDebugDirectionalArrow(GetWorld(), Candidate.ReleasePosition,
                    Candidate.ReleasePosition + Candidate.ReleaseDirection * PlanSweepDistance,
                    80.0f, FColor::Cyan, false, DashPlanInterval, 0, 3.0f);
                if (bCharging)
                {
                    UE_LOG(LogTemp, Log, TEXT("[NPC Charge Aim] %s remaining=%.2f aim=%s release=%s intercept=%s"),
                        *GetNameSafe(OwnerPawn), Charge, *PlanDirection.ToCompactString(),
                        *Candidate.ReleasePosition.ToCompactString(), *Candidate.ClosestPosition.ToCompactString());
                }
            }
            break;
        }
        if (bCollection && PlanDirection.IsNearlyZero() && (bDebugDashPlan || bDebugNPCStrategy))
        {
            UE_LOG(LogTemp, Log, TEXT("[NPC Collect Dash] %s swim: candidate gates lowYield=%d blocked=%d bestDash=%.2f swim=%.2f"),
                *GetNameSafe(OwnerPawn), PoorCollection, Blocked, BestCollectionRate, CollectionSwimRate);
        }
        if (bDebugDashPlan)
        {
            UE_LOG(LogTemp, Log, TEXT("[NPC Dash Plan] %s mode=%d duel=%d target=%s candidates=%d noProgress=%d overshoot=%d horizon=%d blocked=%d selected=%s"),
                *GetNameSafe(OwnerPawn), static_cast<int32>(CurrentMode), bPlanningFinalDuel, *GetNameSafe(Subject),
                Candidates.Num(), NoProgress, Overshoot, OutsideHorizon, Blocked, *PlanDirection.ToCompactString());
        }
    }

    if (bCharging)
    {
        if (!PlanDirection.IsNearlyZero())
        {
            PendingDashHeading = PlanDirection;
        }
        return false;
    }

    if (PlanDirection.IsNearlyZero())
    {
        return false;
    }
    if (FVector::DotProduct(Forward, PlanDirection) >= FMath::Cos(FMath::DegreesToRadians(LaunchAngle)))
    {
        FHitResult Hit;
        if (!SweepSwimDirection(Forward, PlanSweepDistance, Hit) || (bPursuit && Subject && Hit.GetActor() == Subject))
        {
            StopSwimPathKeepingVelocity();
            PendingDashHeading = PlanDirection;
            if (AIAttackComponent->StartDashAttack(bPursuit ? Subject : nullptr))
            {
                bHasSteeringTargetLocation = false;
                PlanDirection = FVector::ZeroVector;
                if (bCollection)
                {
                    MarkCollectionPrediction(PlannedCollectionHits);
                }
                LogDashDecision(TEXT("dash selected: charge started"));
                return true;
            }
            PendingDashHeading = FVector::ZeroVector;
        }
        else
        {
            LogDashDecision(TEXT("swim: obstacle on actual launch heading"));
        }
        // Retry after the next budgeted plan instead of sweeping on each tick.
        PlanDirection = FVector::ZeroVector;
        return false;
    }
    StopSwimPathKeepingVelocity();
    LogDashDecision(TEXT("swim: aligning to retained dash heading"));
    return false;
}

void UEnemyAIBrainComponent::LogDashDecision(const TCHAR* Decision, bool bImmediate)
{
    if ((!bDebugDashPlan && !(bDebugNPCStrategy && bPlanningFinalDuel)) || !GetWorld() ||
        ((!bDebugDashPlan || !bImmediate) && GetWorld()->GetTimeSeconds() < NextDashDecisionLog))
    {
        return;
    }
    NextDashDecisionLog = GetWorld()->GetTimeSeconds() + 0.5;
    UE_LOG(LogTemp, Log, TEXT("[NPC Dash Decision] %s mode=%d duel=%d target=%s releases=%d %s"),
        *GetNameSafe(GetOwner()), static_cast<int32>(CurrentMode), bPlanningFinalDuel,
        *GetNameSafe(TargetFishActor), DashReleaseCount, Decision);
}

float UEnemyAIBrainComponent::ResolveChargeDuration(float Fallback) const
{
    const AActor* Owner = GetOwner();
    const auto* Duration = Owner ? FindFProperty<FNumericProperty>(
        Owner->GetClass(), TEXT("TimeRequiredToCompleteTheCharge")) : nullptr;
    if (Duration && Duration->IsFloatingPoint())
    {
        return static_cast<float>(Duration->GetFloatingPointPropertyValue(
            Duration->ContainerPtrToValuePtr<void>(Owner)));
    }
    return Fallback;
}

double UEnemyAIBrainComponent::GetChargeSwimSpeed(double SwimSpeed) const
{
    const AActor* Owner = GetOwner();
    const auto* Data = Owner ? FindFProperty<FStructProperty>(Owner->GetClass(), TEXT("CurrentFishData")) : nullptr;
    if (!Data)
    {
        return SwimSpeed;
    }
    const void* Row = Data->ContainerPtrToValuePtr<void>(Owner);
    bool bOverride = false;
    double Multiplier = 1.0;
    for (TFieldIterator<FProperty> Field(Data->Struct); Field; ++Field)
    {
        const FString Name = Field->GetName();
        if (Name == TEXT("bOverrideChargeSpeed") || Name.StartsWith(TEXT("bOverrideChargeSpeed_")))
        {
            if (const auto* Flag = CastField<FBoolProperty>(*Field))
            {
                bOverride = Flag->GetPropertyValue_InContainer(Row);
            }
        }
        if (Name == TEXT("ChargeSpeedMultiplier") || Name.StartsWith(TEXT("ChargeSpeedMultiplier_")))
        {
            if (const auto* Number = CastField<FNumericProperty>(*Field); Number && Number->IsFloatingPoint())
            {
                Multiplier = Number->GetFloatingPointPropertyValue(Number->ContainerPtrToValuePtr<void>(Row));
            }
        }
    }
    // SwimSpeed already includes item weight. The parent Blueprint's non-override branch uses 400.
    return bOverride ? FMath::Max(0.0, SwimSpeed * Multiplier) : 400.0;
}

void UEnemyAIBrainComponent::BeginMovingCharge(FTimerHandle Timer)
{
    MovingChargeTimer = Timer;
    NextDashPlan = 0.0;
    const ACharacter* Character = Cast<ACharacter>(GetOwner());
    if (const auto* Movement = Character ? Character->GetCharacterMovement() : nullptr)
    {
        SpeedBeforeMovingCharge = Movement->MaxWalkSpeed;
        PreparedChargeSpeed = GetChargeSwimSpeed(Movement->MaxWalkSpeed);
    }
}

void UEnemyAIBrainComponent::ApplyMovingChargeSpeed()
{
    ACharacter* Character = Cast<ACharacter>(GetOwner());
    if (auto* Movement = Character ? Character->GetCharacterMovement() : nullptr)
    {
        Movement->MaxWalkSpeed = PreparedChargeSpeed;
    }
}

void UEnemyAIBrainComponent::RestoreMovingChargeSpeed()
{
    ACharacter* Character = Cast<ACharacter>(GetOwner());
    if (auto* Movement = Character ? Character->GetCharacterMovement() : nullptr)
    {
        if (SpeedBeforeMovingCharge.IsSet() &&
            FMath::IsNearlyEqual(static_cast<double>(Movement->MaxWalkSpeed), PreparedChargeSpeed))
        {
            Movement->MaxWalkSpeed = SpeedBeforeMovingCharge.GetValue();
        }
    }
    SpeedBeforeMovingCharge.Reset();
    MovingChargeTimer.Invalidate();
}

void UEnemyAIBrainComponent::TickMovingCharge(float DeltaTime)
{
    if (!IsNPCVisionImpaired() && bPlanningFinalDuel && !IsFinalDuelOpponentReady())
    {
        AIAttackComponent->CancelDashAttack();
        LogFinalDuelStatus(TEXT("paused: opponent unavailable during charge"));
        return;
    }
    const FVector Origin = OwnerPawn->GetActorLocation();
    if (!IsNPCVisionImpaired() && CurrentMode == EEnemyAIMode::Attack && IsTargetFishValid() && HasClearAttackSightline(TargetFishActor))
    {
        TryPlannedDash(TargetFishActor->GetActorLocation(), TargetFishActor, true, false);
    }
    const FVector Aim = PendingDashHeading.IsNearlyZero()
        ? OwnerPawn->GetActorForwardVector() : PendingDashHeading;
    MoveForwardOnlyToLocation(Origin + Aim * 650.0, DeltaTime);
    // Charge is time limited, including species configured to stay still.
    UpdateStuckDetection(EStuckMovement::None);
}

bool UEnemyAIBrainComponent::IsPlannedReleaseBlocked(const FVector& Direction, const AActor* Target) const
{
    if (PendingDashHeading.IsNearlyZero() || Direction.IsNearlyZero())
    {
        return false;
    }
    FHitResult Hit;
    return SweepSwimDirection(Direction, FMath::Clamp(PlanSweepDistance, 100.0, 650.0), Hit)
        && (!Target || Hit.GetActor() != Target);
}

FVector UEnemyAIBrainComponent::ConsumePlannedDashHeading()
{
    const FVector Heading = PendingDashHeading;
    PendingDashHeading = FVector::ZeroVector;
    return Heading;
}

void UEnemyAIBrainComponent::CaptureNPCDashPurpose()
{
    if (GetOwner() && GetOwner()->HasAuthority())
    {
        NPCDashStartMode = bPlanningFinalDuel ? EEnemyAIMode::Attack : CurrentMode;
        bNPCDashPurposeCaptured = true;
        IncidentalDashContacts.Reset();
        if (!IsTunaFishForAI())
        {
            BeginBoredomAttackWindow();
        }
    }
}

void UEnemyAIBrainComponent::NoteIncidentalDashContact(AActor* Fish)
{
    if (!GetOwner() || !GetOwner()->HasAuthority() || !IsValid(Fish) || Fish == GetOwner() ||
        bPlanningFinalDuel || IsBattleFinished())
    {
        return;
    }
    const TWeakObjectPtr<AActor> Contact(Fish);
    if (!IncidentalDashContacts.Contains(Contact))
    {
        IncidentalDashContacts.Add(Contact);
        PendingIncidentalContact = Fish;
        NextStrategyEvaluation = 0.0;
        if (bDebugNPCStrategy || bDebugDashPlan)
        {
            UE_LOG(LogTemp, Display, TEXT("[NPC Transit Contact] %s target=%s startMode=%d forcedAttack=0 reevaluate=1"),
                *GetNameSafe(GetOwner()), *GetNameSafe(Fish), static_cast<int32>(NPCDashStartMode));
        }
    }
}

void UEnemyAIBrainComponent::RecordDashRelease(const FVector& Planned, const FVector& Actual)
{
    ++DashReleaseCount;
    if (bDebugNPCStrategy || bDebugDashPlan)
    {
        UE_LOG(LogTemp, Display, TEXT("[NPC Dash Purpose] %s startMode=%d purpose=%s continuousTuna=%d"),
            *GetNameSafe(GetOwner()), static_cast<int32>(NPCDashStartMode),
            NPCDashStartMode == EEnemyAIMode::Attack ? TEXT("attack") : TEXT("transit"), IsNPCManagingTunaMovement());
    }
    if (IsNPCManagingTunaMovement())
    {
        RecordNPCSortieAbility(false);
    }
    else
    {
        BeginSortieAttackAttempt();
    }
    DashSteeringTimer.Invalidate();
    DashSteeringHeading = Actual.GetSafeNormal2D();
    DashSteeringDestination = !Planned.IsNearlyZero() ? PlanGoal :
        GetOwner()->GetActorLocation() + DashSteeringHeading * 2000.0;
    DashSteeringTarget = CurrentMode == EEnemyAIMode::Attack ? TargetFishActor : nullptr;
    LastDashTracePosition = GetOwner()->GetActorLocation();
    DashSteeringStartedAt = GetWorld()->GetTimeSeconds();
    NextDashSteeringPlanAt = DashSteeringStartedAt;
    LastDashTargetSampleAt = 0.0;
    const int32 ModeCount = ++DashReleasesByMode.FindOrAdd(CurrentMode);
    if (bDebugDashPlan)
    {
        DebugReleaseTarget = CurrentMode == EEnemyAIMode::Attack && !Planned.IsNearlyZero() ? TargetFishActor : nullptr;
        if (DebugReleaseTarget.IsValid())
        {
            ReleaseIntercept = PredictedIntercept;
            ClosestActualDistance = TNumericLimits<double>::Max();
            SampleDashOutcome();
        }
        DrawDebugDirectionalArrow(GetWorld(), GetOwner()->GetActorLocation(),
            GetOwner()->GetActorLocation() + Actual * 600.0, 80.0f, FColor::Blue, false, 0.7f, 0, 3.0f);
        UE_LOG(LogTemp, Log, TEXT("[NPC Dash Release] %s mode=%d duel=%d target=%s releases=%d modeReleases=%d planned=%s actual=%s"),
            *GetNameSafe(GetOwner()), static_cast<int32>(CurrentMode), bPlanningFinalDuel,
            *GetNameSafe(TargetFishActor), DashReleaseCount, ModeCount, *Planned.ToCompactString(), *Actual.ToCompactString());
    }
}

void UEnemyAIBrainComponent::SampleDashOutcome()
{
    if (IsNPCVisionImpaired() || !ReleaseIntercept.IsSet() || !bDebugDashPlan)
    {
        return;
    }
    const AActor* Target = DebugReleaseTarget.Get();
    if (Target && AIAttackComponent && (AIAttackComponent->IsDashing() || AIAttackComponent->IsTunaDashActive()))
    {
        const FVector Position = OwnerPawn->GetActorLocation();
        const double Distance = FVector::Dist2D(Position, Target->GetActorLocation());
        if (Distance < ClosestActualDistance)
        {
            ClosestActualDistance = Distance;
            ClosestActualPosition = Position;
        }
        return;
    }
    if (ClosestActualDistance < TNumericLimits<double>::Max())
    {
        const FVector Predicted = ReleaseIntercept.GetValue();
        UE_LOG(LogTemp, Log, TEXT("[NPC Dash Outcome] %s predicted=%s sampledClosest=%s positionError=%.0fcm targetDistance=%.0fcm"),
            *GetNameSafe(OwnerPawn), *Predicted.ToCompactString(), *ClosestActualPosition.ToCompactString(),
            FVector::Dist2D(Predicted, ClosestActualPosition), ClosestActualDistance);
    }
    ReleaseIntercept.Reset();
    DebugReleaseTarget.Reset();
}

void UEnemyAIBrainComponent::SetDashSteeringTimer(FTimerHandle Timer)
{
    DashSteeringTimer = Timer;
}

void UEnemyAIBrainComponent::TickDashSteering(float DeltaTime, bool bTuna)
{
    ACharacter* Character = Cast<ACharacter>(OwnerPawn);
    UCharacterMovementComponent* Movement = Character ? Character->GetCharacterMovement() : nullptr;
    if (!Movement || DashSteeringHeading.IsNearlyZero() || DeltaTime <= 0.0f)
    {
        return;
    }

    // Tuna's Blueprint owns its acceleration and termination. Use a rolling planning window.
    const double Remaining = bTuna ? 0.9 :
        GetWorld()->GetTimerManager().GetTimerRemaining(DashSteeringTimer);
    const FVector Origin = Character->GetActorLocation();
    const FVector Forward = Character->GetActorForwardVector().GetSafeNormal2D();
    const FVector Velocity = Movement->Velocity;
    const double Speed = Velocity.Size2D();
    if (Remaining <= 0.0 || (!bTuna && Speed <= 1.0))
    {
        return;
    }

    // BP_PlayerBase.Deltatime scales normalized yaw input by 100 degrees per second.
    double YawLimit = 100.0;
    if (GetDefault<UInputSettings>()->bEnableLegacyInputScales)
    {
        const AGameModeBase* Mode = GetWorld()->GetAuthGameMode();
        const APlayerController* PlayerDefaults = Mode && Mode->PlayerControllerClass
            ? Mode->PlayerControllerClass->GetDefaultObject<APlayerController>() : GetDefault<APlayerController>();
        YawLimit *= FMath::Abs(PlayerDefaults->GetDeprecatedInputYawScale());
    }
    if (Movement->bOrientRotationToMovement || Movement->bUseControllerDesiredRotation)
    {
        const double RotationRate = Movement->RotationRate.Yaw;
        if (RotationRate >= 0.0)
        {
            YawLimit = FMath::Min(YawLimit, RotationRate);
        }
    }

    // Steer the launch velocity using at most the lateral change that movement acceleration allows.
    const double Acceleration = FMath::Max(0.0f, Movement->GetMaxAcceleration());
    const double Now = GetWorld()->GetTimeSeconds();
    if (Now >= NextDashSteeringPlanAt)
    {
        NextDashSteeringPlanAt = Now + FMath::Clamp(DashPlanInterval, 0.08f, 0.25f) *
            FMath::FRandRange(0.85f, 1.15f);

        const bool bImpaired = IsNPCVisionImpaired();
        const bool bDetour = !bImpaired && SwimPath && bHasSteeringTargetLocation;
        const bool bAttack = !bImpaired && !bDetour && CurrentMode == EEnemyAIMode::Attack;
        AActor* Target = bAttack ? (IsTargetFishValid() ? TargetFishActor : (bTuna ? nullptr : DashSteeringTarget.Get())) : nullptr;
        if (bAttack && bPlanningFinalDuel)
        {
            Target = IsFinalDuelOpponentReady() ? FinalDuelOpponent.Get() : nullptr;
        }
        if (bAttack && IsValid(Target) && !HasClearAttackSightline(Target))
        {
            Target = nullptr;
        }
        AActor* Threat = !bImpaired && CurrentMode == EEnemyAIMode::Flee ? GetFleeSourceActor() : nullptr;
        FVector Destination = bAttack && !IsValid(Target) && !bTuna ?
            Origin + Forward * 2000.0 : DashSteeringDestination;
        if (CurrentMode == EEnemyAIMode::SpawnMove && !bSeagrassPatrolActive &&
            IsValid(TargetGroupActor) && (!bNPCStrategyEnabled || HasActiveSpawnMoveGroup()))
        {
            Destination = TargetGroupActor->GetActorLocation();
        }
        else if (CurrentMode == EEnemyAIMode::Devour && !bImpaired && bHasCollectionRoute)
        {
            Destination = CollectionRouteGoal;
        }
        else if (CurrentMode == EEnemyAIMode::GoToHook && IsHookTargetValid())
        {
            Destination = PriorityReturnWaypoint.Get(TargetHookActor->GetActorLocation());
        }
        else if (IsValid(Threat))
        {
            Destination = Origin + (Origin - Threat->GetActorLocation()).GetSafeNormal2D() * 1200.0;
        }
        if (bDetour)
        {
            Destination = SteeringTargetLocation;
        }

        constexpr int32 MaxSteps = 12;
        const double Horizon = FMath::Min(Remaining, 1.2);
        const int32 Steps = FMath::Clamp(FMath::CeilToInt(Horizon / 0.1), 1, MaxSteps);
        const double Step = Horizon / Steps;
        FVector TargetPath[MaxSteps + 1];
        TargetPath[0] = IsValid(Target) ? Target->GetActorLocation() : Destination;
        FVector TargetVelocity = IsValid(Target) ? Target->GetVelocity() : FVector::ZeroVector;
        TargetVelocity.Z = 0.0;
        const double Observation = Now - LastDashTargetSampleAt;
        double TurnTrend = 0.0;
        if (Target == DashSteeringTarget.Get() && LastDashTargetSampleAt > 0.0 && Observation > 0.0 &&
            Observation < 0.75 && !LastDashTargetVelocity.IsNearlyZero() && !TargetVelocity.IsNearlyZero())
        {
            TurnTrend = FMath::Clamp(FMath::FindDeltaAngleDegrees(
                LastDashTargetVelocity.Rotation().Yaw, TargetVelocity.Rotation().Yaw) / Observation, -120.0, 120.0);
        }
        DashSteeringTarget = Target;
        LastDashTargetVelocity = TargetVelocity;
        LastDashTargetSampleAt = Now;
        for (int32 Index = 1; Index <= Steps; ++Index)
        {
            const double Yaw = TurnTrend * (1.0 - FMath::Exp(-Step * (Index - 0.5)));
            TargetPath[Index] = TargetPath[Index - 1] + TargetVelocity.RotateAngleAxis(Yaw, FVector::UpVector) * Step;
            if (bDebugDashPlan && IsValid(Target))
            {
                DrawDebugLine(GetWorld(), TargetPath[Index - 1], TargetPath[Index], FColor::Yellow,
                    false, 0.3f, 0, 1.5f);
            }
        }

        const auto ReadSpeed = [Character](FName Name, double Fallback)
        {
            const auto* Number = FindFProperty<FNumericProperty>(Character->GetClass(), Name);
            return Number && Number->IsFloatingPoint() ? Number->GetFloatingPointPropertyValue(
                Number->ContainerPtrToValuePtr<void>(Character)) : Fallback;
        };
        const double TunaNormal = bTuna ? ReadSpeed(TEXT("NormalSpeed"), Speed) : Speed;
        const double TunaMax = bTuna ? ReadSpeed(TEXT("MaxDashSpeed"), Speed) : Speed;
        const double TunaRamp = bTuna ? FMath::Max(0.01f, ResolveChargeDuration(1.0f)) : 1.0;
        const double TunaElapsed = bTuna ? FMath::Max(0.0, ReadSpeed(TEXT("TunaDashElapsed"),
            Now - DashSteeringStartedAt)) : 0.0;
        const double Drag = FMath::Max(0.0f, Movement->FallingLateralFriction * Movement->BrakingFrictionFactor);
        const double Brake = FMath::Max(0.0f, Movement->GetMaxBrakingDeceleration());
        const UCapsuleComponent* Capsule = Character->GetCapsuleComponent();
        double Contact = Capsule->GetScaledCapsuleRadius();
        TArray<FDashObservedFish> ObservedFish;
        if (!bAttack)
        {
            GatherDashObservedFish(Origin, FMath::Clamp(FMath::Max(Speed, TunaMax) * 1.4, 900.0, 9000.0), ObservedFish);
        }
        const double ContactWeight = GetTransitDashContactWeight();
        if (const ACharacter* TargetCharacter = Cast<ACharacter>(Target))
        {
            Contact += TargetCharacter->GetCapsuleComponent()->GetScaledCapsuleRadius();
        }
        struct FCandidate
        {
            FVector Heading;
            FVector Intercept;
            FVector Path[MaxSteps + 1];
            double Score;
            double FishContactPenalty;
            int32 CollectHits = 0;
        };
        TArray<FCandidate, TInlineAllocator<7>> Candidates;
        constexpr double TurnSamples[] = {0.0, -12.0, 12.0, -25.0, 25.0, -45.0, 45.0};
        for (const double Turn : TurnSamples)
        {
            auto& Candidate = Candidates.AddDefaulted_GetRef();
            Candidate.Heading = Forward.RotateAngleAxis(Turn, FVector::UpVector);
            Candidate.Path[0] = Origin;
            Candidate.Intercept = Origin;
            double SimSpeed = Speed;
            double MinDistance = TNumericLimits<double>::Max();
            double ContactTime = TNumericLimits<double>::Max();
            double FishContactRisk = 0.0;
            FVector SimTravelDirection = Speed > 1.0 ? Velocity.GetSafeNormal2D() : Forward;
            FVector SimForward = Forward;
            for (int32 Index = 1; Index <= Steps; ++Index)
            {
                const double DesiredYaw = Candidate.Heading.Rotation().Yaw;
                const double SimYaw = SimForward.Rotation().Yaw;
                SimForward = FRotator(0.0, SimYaw + FMath::Clamp(
                    FMath::FindDeltaAngleDegrees(SimYaw, DesiredYaw), -YawLimit * Step, YawLimit * Step), 0.0).Vector();
                const double TravelYaw = SimTravelDirection.Rotation().Yaw;
                const double LateralAngle = MaxVelocityTurnDegrees(SimSpeed, Acceleration, Step);
                SimTravelDirection = FRotator(0.0, TravelYaw + FMath::Clamp(
                    FMath::FindDeltaAngleDegrees(TravelYaw, SimForward.Rotation().Yaw),
                    -FMath::Min(LateralAngle, YawLimit * Step), FMath::Min(LateralAngle, YawLimit * Step)), 0.0).Vector();
                if (bTuna)
                {
                    const double Cap = FMath::Lerp(TunaNormal, TunaMax,
                        FMath::Clamp((TunaElapsed + Index * Step) / TunaRamp, 0.0, 1.0));
                    SimSpeed += FMath::Clamp(Cap - SimSpeed, -Acceleration * Step, Acceleration * Step);
                }
                Candidate.Path[Index] = Candidate.Path[Index - 1] + SimTravelDirection * SimSpeed * Step;
                FishContactRisk = FMath::Max(FishContactRisk, EvaluateDashFishContact(ObservedFish, Candidate.Path[Index - 1],
                    Candidate.Path[Index], (Index - 1) * Step, Step, Capsule->GetScaledCapsuleRadius(), Capsule->GetScaledCapsuleHalfHeight()));
                if (!bTuna)
                {
                    SimSpeed = FMath::Max(0.0, SimSpeed - (Brake + Drag * SimSpeed) * Step);
                }

                const FVector A = Candidate.Path[Index - 1] - TargetPath[Index - 1];
                const FVector B = Candidate.Path[Index] - TargetPath[Index];
                const FVector RelativeStep = B - A;
                const double Fraction = RelativeStep.IsNearlyZero() ? 0.0 :
                    FMath::Clamp(-FVector::DotProduct(A, RelativeStep) / RelativeStep.SizeSquared(), 0.0, 1.0);
                const double Distance = (A + RelativeStep * Fraction).Size();
                if (Distance < MinDistance)
                {
                    MinDistance = Distance;
                    Candidate.Intercept = FMath::Lerp(Candidate.Path[Index - 1], Candidate.Path[Index], Fraction);
                }
                if (IsValid(Target) && Distance <= Contact)
                {
                    ContactTime = FMath::Min(ContactTime, (Index - 1 + Fraction) * Step);
                }
            }
            const double EndDistance = FVector::Dist2D(Candidate.Path[Steps], TargetPath[Steps]);
            if (!bImpaired && CurrentMode == EEnemyAIMode::Devour && bHasCollectionRoute)
            {
                uint32 Hits = 0;
                for (int32 Index = 1; Index <= Steps; ++Index)
                {
                    Hits = AccumulateCollectionHits(Hits, Candidate.Path[Index - 1], Candidate.Path[Index]);
                }
                Candidate.CollectHits = CountCollectionHits(Hits);
            }
            const double HeadingChange = FMath::Abs(FMath::FindDeltaAngleDegrees(
                DashSteeringHeading.Rotation().Yaw, Candidate.Heading.Rotation().Yaw));
            Candidate.Score = IsValid(Target) ? -MinDistance - 0.25 * EndDistance : -EndDistance;
            Candidate.FishContactPenalty = ContactWeight * FishContactRisk;
            Candidate.Score += 420.0 * Candidate.CollectHits - HeadingChange * 2.0 - Candidate.FishContactPenalty;
            if (ContactTime <= Horizon)
            {
                Candidate.Score += 1200.0 - 300.0 * ContactTime;
            }
        }
        Candidates.Sort([](const FCandidate& A, const FCandidate& B) { return A.Score > B.Score; });

        FCollisionQueryParams Query(SCENE_QUERY_STAT(NPCDashSteering), false, Character);
        const FCollisionResponseParams Responses(Capsule->GetCollisionResponseToChannels());
        const FCollisionShape Shape = FCollisionShape::MakeCapsule(
            Capsule->GetScaledCapsuleRadius(), FMath::Max(
                Capsule->GetScaledCapsuleRadius(), Capsule->GetScaledCapsuleHalfHeight() - 1.0f));
        bool bSelected = false;
        for (int32 CandidateIndex = 0; CandidateIndex < FMath::Min(3, Candidates.Num()); ++CandidateIndex)
        {
            const FCandidate& Candidate = Candidates[CandidateIndex];
            bool bBlocked = false;
            int32 From = 0;
            for (int32 Segment = 1; Segment <= 2; ++Segment)
            {
                const int32 To = FMath::DivideAndRoundUp(Segment * Steps, 2);
                if (To == From)
                {
                    continue;
                }
                FHitResult Hit;
                if (GetWorld()->SweepSingleByChannel(Hit, Candidate.Path[From], Candidate.Path[To],
                    Capsule->GetComponentQuat(), Capsule->GetCollisionObjectType(), Shape, Query, Responses)
                    && (!Target || Hit.GetActor() != Target))
                {
                    bBlocked = true;
                    if (bDebugDashPlan)
                    {
                        DrawDebugLine(GetWorld(), Candidate.Path[From], Hit.Location, FColor::Red, false, 0.3f);
                    }
                    break;
                }
                From = To;
            }
            if (bBlocked)
            {
                continue;
            }
            DashSteeringHeading = Candidate.Heading;
            bSelected = true;
            if (bDebugDashPlan && !ObservedFish.IsEmpty())
            {
                UE_LOG(LogTemp, Log, TEXT("[NPC Transit Path] %s mode=%d steering=1 tuna=%d observed=%d score=%.1f contactPenalty=%.1f"),
                    *GetNameSafe(Character), static_cast<int32>(CurrentMode), bTuna, ObservedFish.Num(),
                    Candidate.Score, Candidate.FishContactPenalty);
            }
            if (ReleaseIntercept.IsSet() && IsValid(Target))
            {
                ReleaseIntercept = Candidate.Intercept;
            }
            if (bDebugDashPlan)
            {
                for (int32 Point = 1; Point <= Steps; ++Point)
                {
                    DrawDebugLine(GetWorld(), Candidate.Path[Point - 1], Candidate.Path[Point],
                        FColor::Cyan, false, 0.3f, 0, 2.0f);
                }
                DrawDebugPoint(GetWorld(), Candidate.Intercept, 14.0f, FColor::Magenta, false, 0.3f);
            }
            break;
        }
        if (bTuna)
        {
            bTunaTrajectoryBlocked = !bSelected;
        }
        if (!bSelected)
        {
            DashSteeringHeading = Forward;
            if (bTuna)
            {
                return;
            }
        }
        if (bDebugDashPlan)
        {
            UE_LOG(LogTemp, Log, TEXT("[NPC Dash Steering] %s remaining=%.2f rolling=%d target=%s selected=%d command=%s travel=%s"),
                *GetNameSafe(Character), Remaining, bTuna, *GetNameSafe(Target), bSelected,
                *DashSteeringHeading.ToCompactString(), *Velocity.GetSafeNormal2D().ToCompactString());
        }
    }

    const double ForwardYaw = Forward.Rotation().Yaw;
    const double Turn = FMath::Clamp(FMath::FindDeltaAngleDegrees(
        ForwardYaw, DashSteeringHeading.Rotation().Yaw), -YawLimit * DeltaTime, YawLimit * DeltaTime);
    const double NewYaw = ForwardYaw + Turn;
    FRotator Rotation = Character->GetActorRotation();
    Rotation.Yaw = NewYaw;
    Character->SetActorRotation(Rotation);
    if (OwnerAIController)
    {
        FRotator Control = OwnerAIController->GetControlRotation();
        Control.Yaw = NewYaw;
        OwnerAIController->SetControlRotation(Control);
    }
    if (!bTuna)
    {
        const double TravelYaw = Velocity.Rotation().Yaw;
        const double MaxLateralTurn = MaxVelocityTurnDegrees(Speed, Acceleration, DeltaTime);
        const double TravelTurn = FMath::Clamp(FMath::FindDeltaAngleDegrees(TravelYaw, NewYaw),
            -FMath::Min(MaxLateralTurn, YawLimit * DeltaTime), FMath::Min(MaxLateralTurn, YawLimit * DeltaTime));
        const FVector Horizontal = FRotator(0.0, TravelYaw + TravelTurn, 0.0).Vector() * Speed;
        Movement->Velocity = FVector(Horizontal.X, Horizontal.Y, Velocity.Z);
        Movement->UpdateComponentVelocity();
    }
    if (bDebugDashPlan)
    {
        DrawDebugLine(GetWorld(), LastDashTracePosition, Origin, FColor::Green, false, 1.0f, 0, 2.0f);
        LastDashTracePosition = Origin;
    }
}


double UEnemyAIBrainComponent::ReadStrategyNumber(const UObject* Object, FName Name, double Fallback)
{
    const auto* Property = Object ? FindFProperty<FNumericProperty>(Object->GetClass(), Name) : nullptr;
    if (!Property)
    {
        return Fallback;
    }
    const void* Value = Property->ContainerPtrToValuePtr<void>(Object);
    return Property->IsFloatingPoint()
        ? Property->GetFloatingPointPropertyValue(Value)
        : static_cast<double>(Property->GetSignedIntPropertyValue(Value));
}

bool UEnemyAIBrainComponent::ReadStrategyFlag(const AActor* Actor, FName Name)
{
    const auto* Property = Actor ? FindFProperty<FBoolProperty>(Actor->GetClass(), Name) : nullptr;
    return Property && Property->GetPropertyValue_InContainer(Actor);
}

namespace
{
const FNPCStrategyFish* FindStrategyFish(const TArray<FNPCStrategyFish>& Catalog, FName Id)
{
    return Catalog.FindByPredicate([Id](const FNPCStrategyFish& Fish) { return Fish.FishId == Id; });
}

bool IsStrategyCatalogValid(const TArray<FNPCStrategyFish>& Catalog, FName SmallFishId)
{
    const FNPCStrategyFish* SmallFish = FindStrategyFish(Catalog, SmallFishId);
    if (!SmallFish || SmallFish->Price != 0 || Catalog.Num() < 2)
    {
        return false;
    }

    TSet<FName> Seen;
    for (const FNPCStrategyFish& Fish : Catalog)
    {
        if (Fish.FishId.IsNone() || Seen.Contains(Fish.FishId) || Fish.Price < 0 ||
            (Fish.FishId != SmallFishId && Fish.Price == 0) ||
            !FMath::IsFinite(Fish.MaxHP) || Fish.MaxHP <= 0.0f ||
            !FMath::IsFinite(Fish.SwimSpeed) || Fish.SwimSpeed <= 0.0f ||
            !FMath::IsFinite(Fish.DashSpeed) || Fish.DashSpeed < 0.0f ||
            !FMath::IsFinite(Fish.MaxAttack) || Fish.MaxAttack < 0.0f ||
            !FMath::IsFinite(Fish.ChargeSeconds) || Fish.ChargeSeconds < 0.0f ||
            !FMath::IsFinite(Fish.AbilityValue) || !FMath::IsFinite(Fish.EconomyValue))
        {
            return false;
        }
        Seen.Add(Fish.FishId);
    }
    return true;
}
}

int32 UEnemyAIBrainComponent::AssignMatchAILevels(const TArray<UEnemyAIBrainComponent*>& NPCBrains,
    float StrongFraction, bool bDebugAssignments)
{
    TArray<UEnemyAIBrainComponent*> Eligible;
    for (UEnemyAIBrainComponent* Brain : NPCBrains)
    {
        if (IsValid(Brain) && IsValid(Brain->GetOwner()) && Brain->GetOwner()->HasAuthority())
        {
            Eligible.AddUnique(Brain);
        }
    }
    if (Eligible.ContainsByPredicate([](const UEnemyAIBrainComponent* Brain) { return Brain->bMatchAILevelAssigned; }))
    {
        return Eligible.FilterByPredicate([](const UEnemyAIBrainComponent* Brain)
        {
            return Brain->bMatchAILevelAssigned && Brain->AILevel == EEnemyAILevel::Strong;
        }).Num();
    }

    const int32 StrongCount = FMath::RoundToInt(Eligible.Num() * FMath::Clamp(StrongFraction, 0.0f, 1.0f));
    for (int32 Index = 0; Index < Eligible.Num(); ++Index)
    {
        if (Index < StrongCount)
        {
            Eligible.Swap(Index, FMath::RandRange(Index, Eligible.Num() - 1));
        }
        UEnemyAIBrainComponent* Brain = Eligible[Index];
        Brain->AILevel = Index < StrongCount ? EEnemyAILevel::Strong : EEnemyAILevel::Weak;
        Brain->bMatchAILevelAssigned = true;
        if (bDebugAssignments || Brain->bDebugNPCStrategy)
        {
            UE_LOG(LogTemp, Display, TEXT("[NPC Strategy] %s AILevel=%s (%d/%d Strong)"),
                *GetNameSafe(Brain->GetOwner()), Brain->AILevel == EEnemyAILevel::Strong ? TEXT("Strong") : TEXT("Weak"),
                StrongCount, Eligible.Num());
        }
    }
    return StrongCount;
}

bool UEnemyAIBrainComponent::ConfigureNPCStrategy(const TArray<FNPCStrategyFish>& FishCatalog,
    FName SmallFishId, FName CurrentFishId, float PayPerPlankton)
{
    if (!GetOwner() || !GetOwner()->HasAuthority() || !GetWorld() ||
        !IsStrategyCatalogValid(FishCatalog, SmallFishId) || !FindStrategyFish(FishCatalog, CurrentFishId) ||
        !FMath::IsFinite(PayPerPlankton) || PayPerPlankton < 0.0f)
    {
        return false;
    }

    StrategyCatalog = FishCatalog;
    StrategySmallFishId = SmallFishId;
    StrategyCurrentFishId = CurrentFishId;
    StrategyPayPerPlankton = PayPerPlankton;
    if (!bNPCStrategyEnabled)
    {
        StrategyPreferenceSeed = FMath::Rand();
        NextStrategyEvaluation = GetWorld()->GetTimeSeconds() + FMath::FRandRange(0.0f, StrategyDecisionInterval);
        bWaitingForHook = false;
        bNPCStrategyEnabled = true;
    }
    return true;
}

bool UEnemyAIBrainComponent::SetNPCStrategyCurrentFish(FName FishId)
{
    if (!GetOwner() || !GetOwner()->HasAuthority() || !FindStrategyFish(StrategyCatalog, FishId))
    {
        return false;
    }
    StrategyCurrentFishId = FishId;
    return true;
}

bool UEnemyAIBrainComponent::BeginNPCStrategyPurchase(int32 PurchaseId)
{
    const AActor* Owner = GetOwner();
    if (!Owner || !Owner->HasAuthority() || !bNPCStrategyEnabled || bStrategyPurchasePending ||
        PurchaseId <= StrategyPurchaseId || ReadBattlePhase(GetWorld()) != InGamePhase ||
        (!ReadStrategyFlag(Owner, TEXT("bHooked")) && !ReadStrategyFlag(Owner, TEXT("bPurchasePhase"))) ||
        ReadStrategyFlag(Owner, TEXT("bAnimDead")) || ReadStrategyFlag(Owner, TEXT("bBattleEliminated")))
    {
        return false;
    }

    ObserveNPCPurchaseOutcome();
    CloseStrategySortie(false, INDEX_NONE);
    ReconcilePendingSortieReward();
    StrategyPurchaseId = PurchaseId;
    StrategyPurchaseDeadline = GetWorld()->GetTimeSeconds() + 10.0;
    bStrategyPurchasePending = true;
    return true;
}

bool UEnemyAIBrainComponent::ResolveNPCStrategyPurchase(int32 PurchaseId, int32 CurrentPay,
    const TArray<FNPCStrategyFish>& CurrentCatalog, FName& FishId, int32& Price, float& FullHP)
{
    FishId = NAME_None;
    Price = 0;
    FullHP = 0.0f;
    const AActor* Owner = GetOwner();
    if (!Owner || !Owner->HasAuthority() || !bStrategyPurchasePending || PurchaseId != StrategyPurchaseId)
    {
        return false;
    }
    if (ReadBattlePhase(GetWorld()) != InGamePhase || ReadStrategyFlag(Owner, TEXT("bBattleEliminated")) ||
        ReadStrategyFlag(Owner, TEXT("bAnimDead")) ||
        (!ReadStrategyFlag(Owner, TEXT("bPurchasePhase")) && !ReadStrategyFlag(Owner, TEXT("bHooked"))))
    {
        bStrategyPurchasePending = false;
        return false;
    }
    if (CurrentPay < 0 || CurrentPay != ReadStrategyNumber(Owner, TEXT("Pay"), -1.0) ||
        !IsStrategyCatalogValid(CurrentCatalog, StrategySmallFishId) ||
        StrategyCatalog.ContainsByPredicate([&CurrentCatalog](const FNPCStrategyFish& Fish)
        {
            return !FindStrategyFish(CurrentCatalog, Fish.FishId);
        }))
    {
        return false;
    }

    RefreshFinalDuel();
    int32 LivingCount = 0;
    const float Stage = GetStrategyStage(LivingCount);
    FString Scores;
    const bool bTimedOut = GetWorld()->GetTimeSeconds() >= StrategyPurchaseDeadline;
    const bool bFinalDuel = bPlanningFinalDuel || LivingCount == 2;
    if (!bFinalDuel)
    {
        InitializeSortieGoal(CurrentPay, CurrentCatalog);
        ReviewSortieGoal(CurrentPay, Stage, LivingCount, 0.0f);
    }
    const float PurchaseHealth = LastSortie.MaxHP > 0.0f ?
        FMath::Clamp(LastSortie.RemainingHP / LastSortie.MaxHP, 0.0f, 1.0f) : -1.0f;
    const FNPCStrategyFish Selected = bTimedOut || bFinalDuel ?
        *FindStrategyFish(CurrentCatalog, StrategySmallFishId) :
        ChooseStrategyFish(CurrentCatalog, CurrentPay, Stage, bDebugNPCStrategy ? &Scores : nullptr, PurchaseHealth);
    bStrategyPurchasePending = false;
    FishId = Selected.FishId;
    Price = Selected.Price;
    FullHP = Selected.MaxHP;
    AwaitedPurchaseFish = Selected.FishId;
    AwaitedPurchaseBalance = CurrentPay - Selected.Price;
    if (bDebugNPCStrategy)
    {
        UE_LOG(LogTemp, Display,
            TEXT("[NPC Strategy] %s purchase=%s reason=%s pay=%d cost=%d fish=%s stage=%.2f living=%d strategy=%s goal=%s achieved=%d %s"),
            *GetNameSafe(Owner), Selected.Price > 0 ? TEXT("buy") : TEXT("no purchase"),
            bTimedOut ? TEXT("timeout") : (bFinalDuel ? TEXT("final duel") :
                (Selected.Price > 0 ? TEXT("best combat and reserve value") : TEXT("no purchase scored highest"))),
            CurrentPay, Price, *FishId.ToString(), Stage, LivingCount, GetSortieStrategyName(),
            *SortiePurchaseGoal.ToString(), bSortieGoalAchieved, *Scores);
    }
    return true;
}

void UEnemyAIBrainComponent::EndNPCStrategyPurchase(int32 PurchaseId)
{
    if (GetOwner() && GetOwner()->HasAuthority() && PurchaseId == StrategyPurchaseId)
    {
        bStrategyPurchasePending = false;
    }
}

void UEnemyAIBrainComponent::ObserveNPCPurchaseOutcome()
{
    const AActor* Owner = GetOwner();
    if (AwaitedPurchaseFish.IsNone() || !Owner || !Owner->HasAuthority() ||
        ReadStrategyFlag(Owner, TEXT("bPurchasePhase")))
    {
        return;
    }

    const FName ActualFish = GetFishRowId(Owner);
    if (ActualFish == AwaitedPurchaseFish &&
        ReadStrategyNumber(Owner, TEXT("Pay"), -1.0) == AwaitedPurchaseBalance &&
        ReadBattlePhase(GetWorld()) == InGamePhase)
    {
        if (ActualFish == StrategySmallFishId)
        {
            LastPurchasedStrategyFish = NAME_None;
            ConsecutiveStrategyPurchases = 0;
        }
        else
        {
            bHasCompletedPaidStrategyPurchase = true;
            LastConfirmedPaidBuyAt = GetWorld()->GetTimeSeconds();
            MarkNPCMeaningfulActivity();
            ConsecutiveStrategyPurchases = ActualFish == LastPurchasedStrategyFish ?
                FMath::Min(4, ConsecutiveStrategyPurchases + 1) : 1;
            LastPurchasedStrategyFish = ActualFish;
        }
        StrategyCurrentFishId = ActualFish;
        const auto* PremiumGoal = FindStrategyFish(StrategyCatalog, SortiePurchaseGoal);
        bSavingOnSmallFish = ActualFish == StrategySmallFishId && HasPremiumSortieGoal() && PremiumGoal &&
            AwaitedPurchaseBalance >= FMath::Min(500, FMath::Max(0, PremiumReserveStartPay)) &&
            AwaitedPurchaseBalance < PremiumGoal->Price && !bPlanningFinalDuel && GetOfficialLivingCount() > 2;
        ResetBoredom();
        if (!bSortieGoalAchieved && !SortiePurchaseGoal.IsNone() && ActualFish == SortiePurchaseGoal)
        {
            bSortieGoalAchieved = true;
            NextStrategyEvaluation = 0.0;
        }
        if (bDebugNPCStrategy)
        {
            UE_LOG(LogTemp, Display, TEXT("[NPC Strategy] %s purchase observed fish=%s repeats=%d pay=%d"),
                *GetNameSafe(Owner), *ActualFish.ToString(), ConsecutiveStrategyPurchases, AwaitedPurchaseBalance);
            if (bSavingOnSmallFish)
            {
                UE_LOG(LogTemp, Display, TEXT("[NPC Premium Reserve] %s confirms small fish; pay=%d goal=%s gap=%d"),
                    *GetNameSafe(Owner), AwaitedPurchaseBalance, *SortiePurchaseGoal.ToString(), PremiumGoal->Price - AwaitedPurchaseBalance);
            }
        }
    }
    AwaitedPurchaseFish = NAME_None;
}

void UEnemyAIBrainComponent::TickSortieLifecycle()
{
    if (bSortieActive || bSortieGoalPending || !bNPCStrategyEnabled ||
        ReadBattlePhase(GetWorld()) != InGamePhase)
    {
        return;
    }

    InitializeSortieGoal(static_cast<int32>(ReadStrategyNumber(GetOwner(), TEXT("Pay"))), StrategyCatalog);
    ResetBoredom();
    ActiveSortie = FSortieExperience{};
    const FName Fish = GetFishRowId(GetOwner());
    ActiveSortie.Fish = Fish.IsNone() ? StrategyCurrentFishId : Fish;
    ActiveSortie.StartedAt = GetWorld()->GetTimeSeconds();
    ActiveSortie.StartEarnedPay = static_cast<int32>(ReadStrategyNumber(GetOwner(), TEXT("Total Pay earned"), INDEX_NONE));
    ActiveSortie.StartKills = static_cast<int32>(ReadStrategyNumber(GetOwner(), TEXT("BattleEliminationKills"), INDEX_NONE));
    bSortieActive = !ActiveSortie.Fish.IsNone();
    bSortieAttackOpen = false;
    SortieHitTargets.Reset();
}

double UEnemyAIBrainComponent::GetBattleElapsedSeconds() const
{
    const double Now = GetWorld()->GetTimeSeconds();
    const double BattleStart = ReadStrategyNumber(GetWorld()->GetGameState(), TEXT("BattleStartsAtServerTime"), -1.0);
    const double Fallback = StrategyFirstInGameTime >= 0.0 ? StrategyFirstInGameTime : Now;
    return FMath::Max(0.0, Now - (BattleStart > 0.0 && BattleStart <= Now ? BattleStart : Fallback));
}

float UEnemyAIBrainComponent::GetStrategyStage(int32& LivingCount)
{
    const UActorComponent* Survivors = BattleSurvivors.Get();
    LivingCount = static_cast<int32>(ReadStrategyNumber(Survivors, TEXT("LivingParticipantCount")));
    const double Now = GetWorld()->GetTimeSeconds();
    if (StrategyFirstInGameTime < 0.0)
    {
        StrategyFirstInGameTime = Now;
    }
    const double Elapsed = GetBattleElapsedSeconds();
    StrategyStartingCount = FMath::Max(StrategyStartingCount, LivingCount);
    const double PopulationProgress = StrategyStartingCount > 2 && LivingCount > 0 ?
        FMath::Clamp((StrategyStartingCount - LivingCount) / static_cast<double>(StrategyStartingCount - 2), 0.0, 1.0) : 0.0;
    const double TimeProgress = FMath::Clamp(Elapsed / FMath::Max(1.0f, StrategyTimeHorizon), 0.0, 1.0);
    double Stage = FMath::Max(TimeProgress * 0.8, TimeProgress * 0.45 + PopulationProgress * 0.55);
    if (Elapsed >= StrategyStageGrace && LivingCount > 0 &&
        (LivingCount < StrategyStartingCount || TimeProgress >= 0.35))
    {
        if (LivingCount == 3)
        {
            Stage = FMath::Max(Stage, 0.95);
        }
        else if (LivingCount <= 5)
        {
            Stage = FMath::Max(Stage, 0.75);
        }
        else if (LivingCount <= 7)
        {
            Stage = FMath::Max(Stage, 0.45);
        }
    }
    return static_cast<float>(Stage);
}

float UEnemyAIBrainComponent::GetObservedLoadFactor(const AActor* Fish) const
{
    const auto* Data = Fish ? FindFProperty<FStructProperty>(Fish->GetClass(), TEXT("CurrentFishData")) : nullptr;
    const double Limit = ReadStrategyNumber(Fish, TEXT("MaxItemAmout"));
    if (!Data || Limit <= 0.0)
    {
        return 1.0f;
    }

    const void* Row = Data->ContainerPtrToValuePtr<void>(Fish);
    for (TFieldIterator<FNumericProperty> Field(Data->Struct); Field; ++Field)
    {
        const FString Name = Field->GetName();
        if ((Name == TEXT("FullLoadSlowdownRate") || Name.StartsWith(TEXT("FullLoadSlowdownRate_"))) && Field->IsFloatingPoint())
        {
            const double Rate = Field->GetFloatingPointPropertyValue(Field->ContainerPtrToValuePtr<void>(Row));
            const double Items = ReadStrategyNumber(Fish, TEXT("ItemAmout"));
            return FMath::Clamp(1.0 - FMath::Clamp(Items / Limit, 0.0, 1.0) * Rate, 0.0, 1.0);
        }
    }
    return 1.0f;
}

FNPCStrategyFish UEnemyAIBrainComponent::GetObservedCombatFish(const FNPCStrategyFish& Base, AActor* Fish) const
{
    FNPCStrategyFish Effective = Base;
    if (!IsValid(Fish))
    {
        return Effective;
    }
    const float Load = GetObservedLoadFactor(Fish);
    const bool bTuna = ClassifySortieFish(Base.FishId) == ESortieStrategy::Tuna;
    const auto* Attack = Fish->FindComponentByClass<UEnemyAIAttackComponent>();
    Effective.SwimSpeed = ReadStrategyNumber(Fish, TEXT("NormalSpeed"), Base.SwimSpeed) * Load;
    Effective.MaxAttack = GetKnownAttackPower(Fish);
    if (Effective.MaxAttack <= 0.0f)
    {
        Effective.MaxAttack = Base.MaxAttack;
    }
    if (!bTuna && Attack)
    {
        // Native dash launches at DashPower and initializes the damage numerator to MaxDashSpeed.
        Effective.DashSpeed = Attack->DashPower;
    }
    else
    {
        Effective.DashSpeed = ReadStrategyNumber(Fish, TEXT("MaxDashSpeed"), Base.DashSpeed);
        if (!bTuna)
        {
            // The normal player DashUP writes MaxDashSpeed * charge ease * load; damage divides by bare MaxDashSpeed.
            Effective.DashSpeed *= Load;
            Effective.MaxAttack *= Load;
        }
        else if (ReadStrategyFlag(Fish, TEXT("bTunaDashing")) && Effective.DashSpeed > 0.0f)
        {
            // Tuna damage uses the Blueprint ramp's DashSpeed, which does not apply the carry multiplier.
            const double RampSpeed = ReadStrategyNumber(Fish, TEXT("DashSpeed"), -1.0);
            if (RampSpeed > 0.0)
            {
                Effective.MaxAttack *= FMath::Clamp(RampSpeed / Effective.DashSpeed, 0.0, 1.0);
                Effective.DashSpeed = RampSpeed;
            }
        }
    }
    return Effective;
}

float UEnemyAIBrainComponent::GetStrategyAttackCycle(const FNPCStrategyFish& Fish) const
{
    if (ClassifySortieFish(Fish.FishId) == ESortieStrategy::Tuna)
    {
        // Rolling pass and re-arm estimate with a small allowance for the acceleration ramp.
        return 1.45f + 0.18f * FMath::Max(0.0f, Fish.ChargeSeconds);
    }
    const float DashWindow = AIAttackComponent && Fish.FishId == StrategyCurrentFishId && !IsTunaFishForAI() ?
        AIAttackComponent->DashDuration : GetDefault<UEnemyAIAttackComponent>()->DashDuration;
    return FMath::Max(0.10f, Fish.ChargeSeconds + DashWindow + 0.60f);
}

float UEnemyAIBrainComponent::ScoreStrategyFish(const FNPCStrategyFish& Fish,
    const TArray<FNPCStrategyFish>& Catalog, float Stage) const
{
    float MaxHP = 1.0f;
    float MaxAttackPerCycle = 1.0f;
    float MaxSwim = 1.0f;
    float MaxDash = 1.0f;
    for (const FNPCStrategyFish& Row : Catalog)
    {
        MaxHP = FMath::Max(MaxHP, Row.MaxHP);
        MaxAttackPerCycle = FMath::Max(MaxAttackPerCycle, Row.MaxAttack / GetStrategyAttackCycle(Row));
        MaxSwim = FMath::Max(MaxSwim, Row.SwimSpeed);
        MaxDash = FMath::Max(MaxDash, Row.DashSpeed);
    }

    static const FName Salmon(TEXT("サケ"));
    static const FName Clownfish(TEXT("カクレクマノミ"));
    static const FName Puffer(TEXT("フグ"));
    static const FName Octopus(TEXT("タコ"));
    static const FName Squid(TEXT("ホタルイカ"));
    static const FName Tuna(TEXT("マグロ"));
    const bool bStealsPlankton = Fish.FishId == Salmon || Fish.FishId == Clownfish || Fish.FishId == Puffer;
    const float DefaultAbility = Fish.FishId == Tuna ? 0.70f :
        ((Fish.FishId == Octopus || Fish.FishId == Squid) ? 0.58f : (bStealsPlankton ? 0.40f : 0.0f));
    const float Ability = Fish.AbilityValue > 0.0f ? FMath::Min(Fish.AbilityValue, 1.0f) : DefaultAbility;
    const float Economy = Fish.EconomyValue > 0.0f ? FMath::Min(Fish.EconomyValue, 1.0f) : (bStealsPlankton ? 0.75f : 0.0f);

    const float Swim = FMath::Clamp(Fish.SwimSpeed / MaxSwim, 0.0f, 1.20f);
    const float Dash = FMath::Clamp(Fish.DashSpeed / MaxDash, 0.0f, 1.20f);
    const float Readiness = 1.0f / FMath::Max(1.0f, GetStrategyAttackCycle(Fish));
    const float Contact = FMath::Sqrt(0.52f * Swim + 0.33f * Dash + 0.15f * Readiness);
    const float Durability = FMath::Sqrt(Fish.MaxHP / MaxHP) * (0.65f + 0.35f * Contact);
    const float Throughput = FMath::Clamp(Fish.MaxAttack / GetStrategyAttackCycle(Fish) / MaxAttackPerCycle, 0.0f, 1.20f);
    const float Attack = FMath::Sqrt(Throughput) * (0.43f + 0.57f * Contact);
    const float Mobility = 0.48f * FMath::Sqrt(Swim) + 0.30f * FMath::Sqrt(Dash) + 0.22f * Readiness;
    const FVector4 Weights = StrategyEarlyFishWeights * (1.0f - Stage) + StrategyLateFishWeights * Stage;
    return Weights.X * Durability + Weights.Y * Attack + Weights.Z * Mobility +
        Weights.W * Ability + 0.16f * (1.0f - Stage) * Economy;
}

FNPCStrategyFish UEnemyAIBrainComponent::ChooseStrategyFish(const TArray<FNPCStrategyFish>& Catalog,
    int32 Budget, float Stage, FString* DebugScores, float HealthRatio) const
{
    if (SortieStrategy != ESortieStrategy::Unset || (GetOfficialLivingCount() >= 3 && GetOfficialLivingCount() <= 4))
    {
        return ChooseExperiencedStrategyFish(Catalog, Budget, Stage, DebugScores, HealthRatio);
    }

    const bool bStrong = AILevel == EEnemyAILevel::Strong;
    const FNPCStrategyFish* Small = FindStrategyFish(Catalog, StrategySmallFishId);
    if (!Small)
    {
        return FNPCStrategyFish();
    }

    int32 HighestPrice = 1;
    for (const FNPCStrategyFish& Row : Catalog)
    {
        HighestPrice = FMath::Max(HighestPrice, Row.Price);
    }

    // Budget for a late-game upgrade only while the best premium option is still out of reach.
    const FNPCStrategyFish* Upgrade = nullptr;
    float UpgradeValue = -1.0f;
    for (const FNPCStrategyFish& Row : Catalog)
    {
        if (Row.Price < 0.65f * HighestPrice)
        {
            continue;
        }
        const float Value = ScoreStrategyFish(Row, Catalog, 1.0f) +
            (bStrong ? 0.02f : 0.04f) * (1.0f - static_cast<float>(Row.Price) / HighestPrice);
        if (Value > UpgradeValue)
        {
            UpgradeValue = Value;
            Upgrade = &Row;
        }
    }

    const bool bSavingForUpgrade = Upgrade && Budget < Upgrade->Price && Stage < 0.75f;
    const float SavingWeight = bSavingForUpgrade ?
        1.5f * (bStrong ? StrategyStrongSavingWeight : StrategyWeakSavingWeight) * FMath::Square(1.0f - Stage) : 0.0f;
    if (DebugScores && bSavingForUpgrade)
    {
        *DebugScores += FString::Printf(TEXT("reserve=%s:%d w=%.2f "),
            *Upgrade->FishId.ToString(), Upgrade->Price, SavingWeight);
    }

    const FNPCStrategyFish* Best = Small;
    float BestScore = -TNumericLimits<float>::Max();
    for (const FNPCStrategyFish& Row : Catalog)
    {
        if (Row.Price > Budget)
        {
            continue;
        }
        const float Remaining = static_cast<float>(Budget - Row.Price);
        float FutureValue = 0.0f;
        if (bSavingForUpgrade)
        {
            const float Progress = Remaining / Upgrade->Price;
            // Near the next tier, keeping the last part of the reserve avoids another full collection cycle.
            const float NearUpgrade = FMath::Clamp((Progress - 0.65f) / 0.35f, 0.0f, 1.0f);
            FutureValue = SavingWeight * (FMath::Sqrt(Progress) + 1.8f * NearUpgrade);
        }
        const float BaseValue = ScoreStrategyFish(Row, Catalog, Stage);
        const float CostPressure = static_cast<float>(Row.Price) / FMath::Max(1, Budget);
        const uint32 PreferenceHash = HashCombineFast(StrategyPreferenceSeed, GetTypeHash(Row.FishId));
        const float Preference = Row.Price > 0 ?
            StrategyFishPreferenceWeight * (2.0f * (PreferenceHash & 0xffff) / 65535.0f - 1.0f) : 0.0f;
        const float RepeatPenalty = Row.Price > 0 && Row.FishId == LastPurchasedStrategyFish ?
            StrategyRepeatPurchasePenalty * (0.55f + 0.45f * (1.0f - Stage)) *
                (1.0f + 0.60f * (ConsecutiveStrategyPurchases - 1)) : 0.0f;
        const float Score = (1.0f + Stage * 0.22f) * BaseValue + FutureValue + Preference - RepeatPenalty -
            (bStrong ? 0.025f : 0.075f) * (1.0f - Stage) * CostPressure;
        if (DebugScores)
        {
            *DebugScores += FString::Printf(TEXT("[%s:%d=%.2f combat=%.2f reserve=%.2f pref=%+.2f repeat=-%.2f] "),
                *Row.FishId.ToString(), Row.Price, Score, BaseValue, FutureValue, Preference, RepeatPenalty);
        }
        if (Score > BestScore || (Score == BestScore && Row.Price < Best->Price))
        {
            Best = &Row;
            BestScore = Score;
        }
    }
    return *Best;
}

void UEnemyAIBrainComponent::SetPriorityUpgradeReturn(FName Fish, const TCHAR* Reason)
{
    if (PriorityReturnFish != Fish)
    {
        if (bDebugNPCStrategy)
        {
            UE_LOG(LogTemp, Display, TEXT("[NPC Upgrade Return] %s %s -> %s reason=%s"),
                *GetNameSafe(GetOwner()), *PriorityReturnFish.ToString(), *Fish.ToString(), Reason);
        }
        PriorityReturnFish = Fish;
    }
    if (Fish.IsNone())
    {
        PriorityReturnWaypoint.Reset();
    }
}

bool UEnemyAIBrainComponent::FindPriorityHookRoute(FVector& Waypoint)
{
    const auto LogFailure = [this](AActor* HookActor, const TCHAR* Reason)
    {
        const double Now = GetWorld()->GetTimeSeconds();
        if ((bDebugNPCStrategy || bDebugDashPlan) && Now >= NextHookRouteLog)
        {
            NextHookRouteLog = Now + 2.0;
            UE_LOG(LogTemp, Log, TEXT("[NPC Hook Route] %s hook=%s reason=%s"),
                *GetNameSafe(OwnerPawn), *GetNameSafe(HookActor), Reason);
        }
    };
    auto* Nav = UNavigationSystemV1::GetCurrent(GetWorld());
    if (!Nav || !OwnerPawn || !IsValid(TargetHookActor))
    {
        LogFailure(TargetHookActor, TEXT("missing navigation, pawn or hook"));
        return false;
    }

    const FVector Here = OwnerPawn->GetActorLocation();
    const auto TryRoute = [&](AActor* Candidate)
    {
        if (!IsValid(Candidate))
        {
            return false;
        }
        bool bActive = false;
        if (Candidate == TargetHookActor)
        {
            bActive = IsHookTargetActive();
        }
        else if (!TryCallBoolFunctionNoParams(Candidate, TEXT("IsActive"), bActive))
        {
            TryCallBoolFunctionNoParams(Candidate, TEXT("Is Active"), bActive);
        }
        if (!bActive)
        {
            LogFailure(Candidate, TEXT("inactive hook"));
            return false;
        }

        const FVector Hook = Candidate->GetActorLocation();
        FNavLocation Approach;
        if (!Nav->ProjectPointToNavigation(Hook, Approach, FVector(200.0, 200.0, 600.0),
                &OwnerPawn->GetNavAgentPropertiesRef()))
        {
            LogFailure(Candidate, TEXT("projection failed"));
            return false;
        }
        const UNavigationPath* Path = UNavigationSystemV1::FindPathToLocationSynchronously(
            GetWorld(), Here, Approach.Location, OwnerPawn);
        if (!Path || !Path->IsValid() || Path->IsPartial() || Path->PathPoints.IsEmpty())
        {
            LogFailure(Candidate, Path && Path->IsPartial() ? TEXT("partial path") : TEXT("invalid path"));
            return false;
        }
        Waypoint = Hook;
        for (int32 Index = 1; Index + 1 < Path->PathPoints.Num(); ++Index)
        {
            if (FVector::DistSquared2D(Here, Path->PathPoints[Index]) > FMath::Square(FMath::Max(60.0f, AcceptanceRadius)))
            {
                Waypoint = Path->PathPoints[Index];
                break;
            }
        }
        return true;
    };

    if (TryRoute(TargetHookActor))
    {
        return true;
    }

    TArray<AActor*> Alternatives;
    UGameplayStatics::GetAllActorsOfClass(GetWorld(), TargetHookActor->GetClass(), Alternatives);
    Alternatives.RemoveAll([this](AActor* Candidate) { return !IsValid(Candidate) || Candidate == TargetHookActor; });
    Alternatives.Sort([&Here](const AActor& Left, const AActor& Right)
    {
        return FVector::DistSquared2D(Here, Left.GetActorLocation()) < FVector::DistSquared2D(Here, Right.GetActorLocation());
    });
    for (int32 Index = 0; Index < FMath::Min(4, Alternatives.Num()); ++Index)
    {
        if (TryRoute(Alternatives[Index]))
        {
            TargetHookActor = Alternatives[Index];
            return true;
        }
    }
    return false;
}

UEnemyAIBrainComponent::FCombatExchange UEnemyAIBrainComponent::EstimateCombatExchange(AActor* Enemy, float HP) const
{
    FCombatExchange Exchange;
    if (!IsValid(Enemy) || !OwnerPawn || IsNPCVisionImpaired() || bPlanningFinalDuel || HP <= 0.0f)
    {
        return Exchange;
    }
    Exchange.OwnFish = GetFishRowId(OwnerPawn);
    Exchange.EnemyFish = GetFishRowId(Enemy);
    const float EnemyHP = ReadStrategyNumber(Enemy, TEXT("HP"), -1.0);
    Exchange.OwnLoad = GetObservedLoadFactor(OwnerPawn);
    Exchange.EnemyLoad = GetObservedLoadFactor(Enemy);
    Exchange.OwnBaseAttack = GetKnownAttackPower(OwnerPawn);
    Exchange.EnemyBaseAttack = GetKnownAttackPower(Enemy);
    const auto* Own = FindStrategyFish(StrategyCatalog, Exchange.OwnFish);
    const auto* Other = FindStrategyFish(StrategyCatalog, Exchange.EnemyFish);
    const FNPCStrategyFish OwnEffective = Own ? GetObservedCombatFish(*Own, OwnerPawn) : FNPCStrategyFish{};
    const FNPCStrategyFish EnemyEffective = Other ? GetObservedCombatFish(*Other, Enemy) : FNPCStrategyFish{};
    const float OwnMax = Own ? OwnEffective.MaxAttack : Exchange.OwnBaseAttack;
    const float EnemyMax = Other ? EnemyEffective.MaxAttack : Exchange.EnemyBaseAttack;
    if (EnemyHP <= 0.0f || OwnMax <= 0.0f)
    {
        return Exchange;
    }

    const auto* History = SortieHistory.Find(Exchange.OwnFish);
    const float SampleWeight = History && History->ObservedStrikes >= 3 ?
        FMath::Min(0.70f, History->ObservedStrikes / 12.0f) : 0.0f;
    Exchange.OwnHit = FMath::Lerp(0.72f * OwnMax,
        History ? FMath::Clamp(History->ObservedStrikeDamage, 0.45f * OwnMax, OwnMax) : 0.72f * OwnMax, SampleWeight);
    Exchange.HitsToDefeat = FMath::CeilToInt(EnemyHP / FMath::Max(0.01f, Exchange.OwnHit));
    Exchange.EnemyHit = 0.72f * EnemyMax;
    if (Enemy == RecentDamageCauser.Get() && EnemyMax > 0.0f &&
        GetWorld()->GetTimeSeconds() - RecentDamageAt <= RecentDamageWindow)
    {
        Exchange.EnemyHit = FMath::Max(Exchange.EnemyHit, FMath::Min(EnemyMax, RecentDamageEstimate));
    }
    if (Exchange.EnemyHit > 0.0f)
    {
        Exchange.HitsToBeDefeated = FMath::CeilToInt(HP / Exchange.EnemyHit);
    }
    const int32 Hits = Exchange.HitsToDefeat;
    const float Raw = Hits <= 1 ? 0.16f : Hits <= 3 ? 0.09f : Hits <= 6 ? 0.0f :
        Hits <= 10 ? -0.10f : -0.21f;
    float Matchup = 0.0f;
    if (Own && Other)
    {
        const float Pace = GetStrategyAttackCycle(*Other) / GetStrategyAttackCycle(*Own);
        const float Mobility = 0.64f * OwnEffective.SwimSpeed / FMath::Max(1.0f, EnemyEffective.SwimSpeed) +
            0.36f * OwnEffective.DashSpeed / FMath::Max(1.0f, EnemyEffective.DashSpeed);
        Matchup = 0.055f * FMath::Clamp(Pace * 0.55f + Mobility * 0.45f - 1.0f, -1.0f, 1.0f);
        if (Exchange.HitsToBeDefeated > 0 && Hits >= 2)
        {
            const float ExchangeRatio = Exchange.HitsToBeDefeated * Pace / Hits;
            Matchup += 0.075f * FMath::Clamp(FMath::Log2(FMath::Max(0.25f, ExchangeRatio)), -1.0f, 1.0f);
        }
    }
    const bool bProductive = LastProductiveAttackAt >= 0.0 &&
        GetWorld()->GetTimeSeconds() - LastProductiveAttackAt < 4.0;
    Exchange.Utility = Raw * ((Raw < 0.0f && bProductive) ? 0.45f : 1.0f) + Matchup;
    return Exchange;
}

void UEnemyAIBrainComponent::ChangeBoredom(float Delta, const TCHAR* Reason)
{
    const float Previous = CurrentBoredomChance;
    CurrentBoredomChance = FMath::Clamp(Previous + Delta, 0.0f, FMath::Clamp(MaxBoredomChance, 0.0f, 1.0f));
    if (bDebugNPCStrategy && GetWorld()->GetTimeSeconds() >= NextBoredomDebugAt &&
        !FMath::IsNearlyEqual(Previous, CurrentBoredomChance))
    {
        NextBoredomDebugAt = GetWorld()->GetTimeSeconds() + 1.5;
        UE_LOG(LogTemp, Display, TEXT("[NPC Boredom] %s %.2f -> %.2f reason=%s"),
            *GetNameSafe(GetOwner()), Previous, CurrentBoredomChance, Reason);
    }
}

void UEnemyAIBrainComponent::BeginBoredomAttackWindow()
{
    bBoredomAttackWindow = bNPCStrategyEnabled && GetOwner() && GetOwner()->HasAuthority() &&
        CurrentMode == EEnemyAIMode::Attack && !bPlanningFinalDuel && !IsAttackLocked();
    bBoredomWindowHit = false;
}

void UEnemyAIBrainComponent::EndBoredomAttackWindow(bool bCompleted)
{
    if (bBoredomAttackWindow && bCompleted && !bBoredomWindowHit && !bPlanningFinalDuel &&
        !IsAttackLocked() && !IsBattleActionBlocked() && !IsNPCVisionImpaired())
    {
        ChangeBoredom(FMath::Max(0.0f, BoredomIncreasePerAttack), TEXT("completed attack without damage"));
    }
    bBoredomAttackWindow = false;
    bBoredomWindowHit = false;
}

void UEnemyAIBrainComponent::UpdateBoredomFromPursuit(const FCombatExchange& Exchange, AActor* Enemy)
{
    const double Now = GetWorld()->GetTimeSeconds();
    if (Exchange.HitsToDefeat > 0)
    {
        if (IsValid(Enemy) && Enemy != LastBoredomOpponent.Get() && LastBoredomHitsToDefeat > 0 &&
            Exchange.HitsToDefeat + 2 <= LastBoredomHitsToDefeat && Now >= NextEasierTargetReliefAt)
        {
            ChangeBoredom(-0.08f, TEXT("easier observed opponent"));
            NextEasierTargetReliefAt = Now + 6.0;
        }
        LastBoredomOpponent = Enemy;
        LastBoredomHitsToDefeat = Exchange.HitsToDefeat;
    }

    if (CurrentMode != EEnemyAIMode::Attack || !IsValid(TargetFishActor) || IsAttackLocked() || IsNPCVisionImpaired())
    {
        LastBoredomPursuitSample = -1.0;
        return;
    }
    const bool bRecentProgress = LastProductiveAttackAt >= 0.0 && Now - LastProductiveAttackAt < 4.0;
    const double Delta = LastBoredomPursuitSample >= 0.0 ? Now - LastBoredomPursuitSample : 0.0;
    LastBoredomPursuitSample = Now;
    if (!bRecentProgress && Delta > 0.0 && Delta <= FMath::Max(0.4f, StrategyDecisionInterval * 1.65f))
    {
        const bool bSlowFight = Enemy == TargetFishActor && Exchange.HitsToDefeat >= 7;
        ChangeBoredom(BoredomPerUnproductiveSecond * Delta * (bSlowFight ? 1.5f : 1.0f),
            bSlowFight ? TEXT("inefficient pursuit without damage") : TEXT("pursuit without results"));
    }
}

float UEnemyAIBrainComponent::GetCarriedAssetReturnBonus(int32 Amount) const
{
    constexpr int32 Counts[] = {16, 20, 40, 60, 80, 100};
    constexpr float Values[] = {0.0f, 0.10f, 0.25f, 0.45f, 0.70f, 1.0f};
    if (Amount <= Counts[0])
    {
        return 0.0f;
    }
    for (int32 Index = 1; Index < UE_ARRAY_COUNT(Counts); ++Index)
    {
        if (Amount <= Counts[Index])
        {
            const float Alpha = static_cast<float>(Amount - Counts[Index - 1]) / (Counts[Index] - Counts[Index - 1]);
            return CarriedAssetReturnWeight * FMath::Lerp(Values[Index - 1], Values[Index], Alpha);
        }
    }
    return CarriedAssetReturnWeight;
}

void UEnemyAIBrainComponent::TickNPCStrategy()
{
    const int32 OfficialLiving = GetOfficialLivingCount();
    const bool bSpawnSearching = CurrentMode == EEnemyAIMode::SpawnMove &&
        (!HasActiveSpawnMoveGroup() || bSavingOnSmallFish || (OfficialLiving >= 3 && OfficialLiving <= 4));
    if (bPlanningFinalDuel || !IsNPCBattleInGame() || (CurrentMode == EEnemyAIMode::SpawnMove && !bSpawnSearching))
    {
        return;
    }
    const double Now = GetWorld()->GetTimeSeconds();
    if (Now < NextStrategyEvaluation || (CurrentMode == EEnemyAIMode::Flee && Now < EmergencyFleeUntil))
    {
        return;
    }
    NextStrategyEvaluation = Now + FMath::Max(0.25f, StrategyDecisionInterval) * FMath::FRandRange(0.85f, 1.15f);

    int32 LivingCount = 0;
    const float Stage = GetStrategyStage(LivingCount);
    if (LivingCount <= 2)
    {
        return;
    }
    const FName ActualFish = GetFishRowId(GetOwner());
    if (FindStrategyFish(StrategyCatalog, ActualFish))
    {
        StrategyCurrentFishId = ActualFish;
    }
    const FNPCStrategyFish* CurrentFish = FindStrategyFish(StrategyCatalog, StrategyCurrentFishId);
    const float HP = ReadStrategyNumber(GetOwner(), TEXT("HP"), -1.0);
    const float MaxHP = ReadStrategyNumber(GetOwner(), TEXT("MaxHP"));
    const int32 Pay = static_cast<int32>(ReadStrategyNumber(GetOwner(), TEXT("Pay"), -1.0));
    if (!CurrentFish || HP <= 0.0f || MaxHP <= 0.0f || Pay < 0)
    {
        return;
    }
    const float HPRatio = FMath::Clamp(HP / MaxHP, 0.0f, 1.0f);
    const int32 Items = FMath::Max(0, GetOwnerItemAmount());
    const double ExpectedPay = Pay + Items * static_cast<double>(StrategyPayPerPlankton);
    const int32 Budget = static_cast<int32>(FMath::Clamp(ExpectedPay, 0.0, static_cast<double>(MAX_int32)));
    if (!IsHookTargetValid() && Now >= NextHookSearchTime && Now >= StrategyHookRetryAfter)
    {
        RequestActiveHookSearch();
    }

    if (LastStrategyActivityAt < 0.0 || Items > ObservedActivityItems || ObservedActivityPay != Pay)
    {
        LastStrategyActivityAt = Now;
        ObservedActivityItems = Items;
        ObservedActivityPay = Pay;
    }
    ObservedActivityItems = Items;
    ObservedActivityPay = Pay;
    if (LastObservedLivingCount < 0 || LivingCount < LastObservedLivingCount)
    {
        LastObservedEliminationAt = Now;
    }
    LastObservedLivingCount = LivingCount;
    const float StagnationPeriod = FMath::Max(1.0f, NPCStagnationSeconds);
    StrategyStagnation = FMath::Clamp(static_cast<float>((Now - LastStrategyActivityAt) / StagnationPeriod) - 1.0f, 0.0f, 1.0f);
    const float Elapsed = GetBattleElapsedSeconds();
    const float CombatProgress = FMath::Clamp(Elapsed / FMath::Max(1.0f, FullCombatTempoSeconds), 0.0f, 1.0f);
    const float CombatDrive = FMath::Lerp(FMath::Clamp(OpeningCombatDrive, 0.0f, 1.0f), 1.0f,
        FMath::Pow(CombatProgress, 1.35f));
    const float FinishStage = LivingCount <= 4 ? 1.0f : LivingCount <= 6 ? 0.45f : 0.0f;
    const float FinishDrive = LateFinishCombatWeight * FinishStage * FMath::Lerp(0.20f, 1.0f, CombatProgress);
    const double MatchQuiet = LastObservedEliminationAt >= 0.0 ? Now - LastObservedEliminationAt : 0.0;
    const float MatchStall = FinishStage * FMath::Clamp(static_cast<float>(MatchQuiet / FMath::Max(1.0f, MatchEliminationStallSeconds) - 1.0), 0.0f, 1.0f);
    const float PopulationAggression = 0.13f * (GetPopulationSenseMultiplier(LivingCount) - 1.0f) *
        FMath::Square(CombatProgress);

    float EnemyRelativeWealth = 0.0f;
    AActor* NearbyThreat = nullptr;
    FAttackSenseReport SenseReport;
    AActor* Enemy = FindPreferredAttackTarget(VisionDistance, true, &EnemyRelativeWealth, &NearbyThreat, nullptr,
        &SenseReport);
    if (Enemy || NearbyThreat)
    {
        LastEnemyRecognizedAt = Now;
    }
    const FVector Here = OwnerPawn->GetActorLocation();
    const float Risk = NearbyThreat ? (1.0f - FMath::Clamp(
        static_cast<float>(FVector::Dist2D(Here, NearbyThreat->GetActorLocation())) / FMath::Max(1.0f, AttackSearchRadius),
        0.0f, 1.0f)) * (HasClearAttackSightline(NearbyThreat) ? 1.0f : 0.50f) : 0.0f;
    const int32 FieldPlankton = GetFieldPlanktonCount();
    const EInitialPlanktonSupply InitialSupply = GetInitialPlanktonSupply();
    const bool bApplyScarcity = InitialSupply == EInitialPlanktonSupply::Established && FieldPlankton >= 0;
    if (bDebugNPCStrategy && (!bLoggedInitialSupply || InitialSupply != LastLoggedInitialSupply))
    {
        bLoggedInitialSupply = true;
        LastLoggedInitialSupply = InitialSupply;
        UE_LOG(LogTemp, Display, TEXT("[NPC Initial Supply] %s state=%s field=%d scarcityEnabled=%d"),
            *GetNameSafe(GetOwner()), DescribeInitialPlanktonSupply(InitialSupply), FieldPlankton, bApplyScarcity);
    }
    const float Scarcity = bApplyScarcity ?
        1.0f - FMath::Clamp(FieldPlankton / (FMath::Max(1.0f, PlanktonPerFishForAbundance) * LivingCount), 0.0f, 1.0f) : 0.0f;
    const float CarryValue = FMath::Clamp(Items / 30.0f, 0.0f, 1.0f);
    const float AssetBonus = GetCarriedAssetReturnBonus(Items);
    const FNPCStrategyFish LoadedFish = GetObservedCombatFish(*CurrentFish, OwnerPawn);
    const float OwnLoad = GetObservedLoadFactor(OwnerPawn);
    const float CurrentValue = ScoreStrategyFish(LoadedFish, StrategyCatalog, Stage);
    const bool bStrong = AILevel == EEnemyAILevel::Strong;
    const float KnownPowerShare = SenseReport.KnownFishTypes > 0 ?
        static_cast<float>(SenseReport.KnownPowerFish) / SenseReport.KnownFishTypes : 0.0f;
    ReviewSortieGoal(Budget, Stage, LivingCount, KnownPowerShare);
    const FNPCStrategyFish Planned = ChooseStrategyFish(StrategyCatalog, Budget, Stage, nullptr, HPRatio);
    const auto* PremiumGoal = HasPremiumSortieGoal() ? FindStrategyFish(StrategyCatalog, SortiePurchaseGoal) : nullptr;
    const bool bFundingSmall = bSavingOnSmallFish && PremiumGoal && StrategyCurrentFishId == StrategySmallFishId &&
        Budget < PremiumGoal->Price;
    const float PostValue = ScoreStrategyFish(Planned, StrategyCatalog, Stage);
    const float HPBenefit = FMath::Clamp((Planned.MaxHP - HP) / MaxHP, -1.0f, 1.0f);
    const float StagePressure = (LivingCount == 3 && Stage >= 0.95f ? 0.22f : Stage * 0.16f) * CombatProgress;

    float HookScore = -1.0f;
    float HookEconomyBonus = 0.0f;
    float HookFishLoss = 0.0f;
    if (Now >= StrategyHookRetryAfter && IsHookTargetValid())
    {
        const ACharacter* Character = Cast<ACharacter>(OwnerPawn);
        const float Speed = Character ? Character->GetCharacterMovement()->MaxWalkSpeed : CurrentFish->SwimSpeed;
        const float TripSeconds = FVector::Dist2D(Here, TargetHookActor->GetActorLocation()) / FMath::Max(100.0f, Speed);
        const float TravelCost = 0.22f * FMath::Clamp(TripSeconds / 12.0f, 0.0f, 1.0f);
        const float CashGain = FMath::Clamp(static_cast<float>(Budget - Pay) / 400.0f, 0.0f, 1.0f);
        const float Spend = static_cast<float>(Planned.Price) / FMath::Max(1, Budget);
        const float PowerChange = PostValue - CurrentValue;
        HookEconomyBonus = Scarcity * ScarcityHookWeight * CashGain * (0.60f + 0.40f * CarryValue) *
            (1.0f - 0.45f * Risk) * (1.0f - 0.35f * FMath::Clamp(-PowerChange, 0.0f, 1.0f)) *
            (1.0f - 0.45f * FMath::Clamp(AssetBonus, 0.0f, 1.0f));
        const float FirstUpgrade = !bHasCompletedPaidStrategyPurchase && StrategyCurrentFishId == StrategySmallFishId &&
            Planned.Price > 0 ? FirstPaidPurchaseHookBonus * (1.0f - CombatProgress) : 0.0f;
        int32 HighestFishPrice = 1;
        for (const FNPCStrategyFish& Fish : StrategyCatalog)
        {
            HighestFishPrice = FMath::Max(HighestFishPrice, Fish.Price);
        }
        float HookFinisher = 0.0f;
        int32 HookThreats = 0;
        const float HookDanger = EstimateSurvivalRisk(NearbyThreat, HP, MaxHP, HookFinisher, HookThreats);
        const float RetainValue = static_cast<float>(CurrentFish->Price) / HighestFishPrice;
        const float QualityLoss = FMath::Clamp(CurrentValue - PostValue, 0.0f, 1.0f);
        const bool bCanRestoreFish = Budget >= CurrentFish->Price;
        const float ReplacementPressure = Planned.FishId == CurrentFish->FishId ?
            0.25f * Spend : FMath::Clamp(QualityLoss * 1.65f + (bCanRestoreFish ? 0.0f : 0.50f), 0.0f, 1.0f);
        HookFishLoss = HookFishLossWeight * RetainValue * ReplacementPressure * FMath::Sqrt(HPRatio) *
            (1.0f - 0.80f * FMath::Clamp(HookDanger, 0.0f, 1.0f));
        HookScore = 0.14f + FirstUpgrade + (bStrong ? 0.45f : 0.55f) * HPBenefit +
            (PowerChange >= 0.0f ? 0.65f : (bStrong ? 0.75f : 0.45f)) * PowerChange +
            CashGain * FMath::Lerp(0.28f, 0.12f, Stage) -
            TravelCost - Risk * (0.10f + 0.10f * (1.0f - HPRatio)) -
            Spend * FMath::Lerp(0.10f, 0.04f, Stage) - StagePressure + HookEconomyBonus - HookFishLoss +
            AssetBonus * (bCanRestoreFish ? 1.0f : 0.45f);
        const ESortieStrategy Upgrade = ClassifySortieFish(Planned.FishId);
        const ESortieStrategy Equipped = ClassifySortieFish(CurrentFish->FishId);
        const bool bUpgradesToPremium = (Upgrade == ESortieStrategy::Tuna || Upgrade == ESortieStrategy::Shark) &&
            (Equipped != ESortieStrategy::Tuna && Equipped != ESortieStrategy::Shark);
        const float KillGain = FMath::Clamp((Planned.MaxAttack - CurrentFish->MaxAttack) / FMath::Max(1.0f, CurrentFish->MaxAttack), 0.0f, 1.0f);
        HookScore += FinishStage * (bUpgradesToPremium ? 0.32f : 0.20f * KillGain) -
            FinishStage * 0.22f * HPRatio * (1.0f - KillGain);
        if (bFundingSmall && Planned.FishId == StrategySmallFishId)
        {
            HookScore -= 0.20f * (1.0f - FMath::Clamp(HookDanger, 0.0f, 1.0f));
        }
        if (Planned.FishId == CurrentFish->FishId && CurrentFish->Price > 0)
        {
            HookScore -= HealthyRepurchasePenalty * FMath::Square(HPRatio) * OwnLoad *
                (0.65f + 0.35f * Spend);
            if ((Equipped == ESortieStrategy::Tuna || Equipped == ESortieStrategy::Shark) && HPRatio >= 0.65f)
            {
                HookScore -= 0.28f * HPRatio * (1.0f - FMath::Clamp(HookDanger, 0.0f, 1.0f));
            }
        }
        if ((Equipped == ESortieStrategy::Tuna || Equipped == ESortieStrategy::Shark) &&
            LastConfirmedPaidBuyAt >= 0.0 && Now - LastConfirmedPaidBuyAt < 15.0)
        {
            HookScore -= 0.24f * HPRatio * (1.0f - 0.70f * FMath::Clamp(HookDanger, 0.0f, 1.0f));
        }
    }

    const float EnemyItems = Enemy ? FMath::Max(0.0, ReadStrategyNumber(Enemy, TEXT("ItemAmout"))) : 0.0f;
    const float EnemyAvailability = Enemy ?
        1.0f - 0.65f * FMath::Clamp(static_cast<float>(FVector::Dist2D(Here, Enemy->GetActorLocation())) /
            FMath::Max(1.0f, VisionDistance), 0.0f, 1.0f) : 0.0f;
    const float AttackEconomyBonus = Scarcity * ScarcityAttackWeight * EnemyAvailability *
        (0.60f * FMath::Clamp(EnemyItems / 35.0f, 0.0f, 1.0f) + 0.40f * EnemyRelativeWealth);
    const float FleeEconomyBonus = Risk * CarryValue * CarryRiskFleeWeight;
    const float DevourEconomyPenalty = Scarcity * ScarcityDevourPenalty;
    const float EnemyMaxHP = ReadStrategyNumber(Enemy, TEXT("MaxHP"));
    const float EnemyHPRatio = EnemyMaxHP > 0.0f ?
        FMath::Clamp(static_cast<float>(ReadStrategyNumber(Enemy, TEXT("HP")) / EnemyMaxHP), 0.0f, 1.0f) : 1.0f;
    static const FName Salmon(TEXT("サケ"));
    static const FName Clownfish(TEXT("カクレクマノミ"));
    static const FName Puffer(TEXT("フグ"));
    const bool bStealsPlankton = StrategyCurrentFishId == Salmon || StrategyCurrentFishId == Clownfish || StrategyCurrentFishId == Puffer;
    const float BountyScale = EnemyItems <= 80.0f ? EnemyItems / 80.0f :
        1.0f + FMath::Min(0.30f, 0.25f * FMath::Log2(EnemyItems / 80.0f));
    const float Bounty = (AttackBountyWeight + (bStealsPlankton ? StealingAttackBountyWeight : 0.0f)) * BountyScale;
    const float Wounded = WoundedAttackWeight * FMath::Clamp((0.65f - EnemyHPRatio) / 0.65f, 0.0f, 1.0f);
    const int32 OtherAttackers = Enemy ? CountOtherAttackers(Enemy) : 0;
    float Finisher = 0.0f;
    int32 AttackThreats = 0;
    const FCombatExchange Exchange = SenseReport.SelectedSense == EAttackSense::Normal ?
        EstimateCombatExchange(Enemy, HP) : FCombatExchange{};
    UpdateBoredomFromPursuit(Exchange, Enemy);
    const float ExistingFightRisk = EstimateSurvivalRisk(Enemy, HP, MaxHP, Finisher, AttackThreats);
    const float CloseExchangeRisk = Exchange.HitsToBeDefeated > 0 && Exchange.HitsToBeDefeated <= 2 && Enemy ?
        FMath::Max(0.0, 1.0 - FVector::Dist2D(Here, Enemy->GetActorLocation()) / 2200.0) *
            (Exchange.HitsToBeDefeated == 1 ? 0.88f : 0.55f) : 0.0f;
    const float FightRisk = FMath::Max(ExistingFightRisk, CloseExchangeRisk);
    const bool bRecentAttacker = Enemy && Enemy == RecentDamageCauser.Get() &&
        RecentDamageAt >= 0.0 && Now - RecentDamageAt <= RecentDamageWindow;
    const float SelfDefense = bRecentAttacker ? 0.16f : 0.0f;
    const float SmallFishPenalty = Enemy && StrategyCurrentFishId == StrategySmallFishId &&
        GetFishRowId(Enemy) == StrategySmallFishId ?
        OpeningSmallFishFightPenalty * (1.0f - CombatProgress) *
            (1.0f - FMath::Clamp(EnemyItems / 40.0f, 0.0f, 1.0f)) * EnemyHPRatio : 0.0f;
    const float Opportunity = (Bounty + Wounded + 0.16f * Finisher) * (0.65f + 0.35f * EnemyAvailability);
    const bool bAttackAllowed = CanEnterAttackMode();
    const ESortieStrategy CurrentRole = ClassifySortieFish(StrategyCurrentFishId);
    const bool bPremiumFish = CurrentRole == ESortieStrategy::Tuna || CurrentRole == ESortieStrategy::Shark;
    const float PremiumOpportunity = bPremiumFish ? 0.16f * HPRatio *
        FMath::Clamp((Opportunity + Finisher) * (1.0f - 0.65f * FMath::Clamp(FightRisk, 0.0f, 1.0f)), 0.0f, 1.0f) : 0.0f;
    const float StagnationDrive = (0.18f * StrategyStagnation + 0.12f * MatchStall) * CombatProgress;
    const float Tempo = FMath::Min(StrategyCombatTempoCap, StagePressure + FinishDrive + PopulationAggression + StagnationDrive);
    const float ContactValue = (0.65f + 0.35f * EnemyAvailability) * (0.72f + 0.28f * CombatProgress);
    const float Loot = FMath::Min(StrategyCombatLootCap, Bounty * ContactValue + CombatDrive * AttackEconomyBonus);
    const float FinishOpportunity = FMath::Min(0.30f,
        (Wounded + (Exchange.HitsToDefeat > 0 ? 0.08f : 0.16f) * Finisher) * ContactValue);
    const bool bRecentResults = LastProductiveAttackAt >= 0.0 && Now - LastProductiveAttackAt < 4.0;
    const float BoredomPenalty = CurrentBoredomChance * (bRecentResults ? 0.07f : 0.19f);
    const float LoadedCharge = GetChargeSwimSpeed(LoadedFish.SwimSpeed);
    const float ChargeLoss = IsTunaFishForAI() ? 0.0f : FMath::Clamp(
        (GetChargeSwimSpeed(CurrentFish->SwimSpeed) - LoadedCharge) / FMath::Max(1.0, GetChargeSwimSpeed(CurrentFish->SwimSpeed)), 0.0, 1.0);
    const float BaseCombat = CombatDrive * (0.18f + CurrentValue * 0.25f + HPRatio * 0.18f + 0.07f * Risk -
        0.04f * ChargeLoss);
    const float AttackDeductions = SmallFishPenalty + 0.17f * FMath::Clamp(FightRisk, 0.0f, 1.5f) + 0.06f * OtherAttackers;
    const float FundingCombatPenalty = bFundingSmall && !bRecentAttacker && Exchange.HitsToDefeat != 1 ? 0.22f : 0.0f;
    const float AttackScore = Enemy && bAttackAllowed ?
        BaseCombat + Tempo + Loot + FinishOpportunity + SelfDefense + PremiumOpportunity + Exchange.Utility -
            AttackDeductions - BoredomPenalty - FundingCombatPenalty : -1.0f;
    float NearbyFinisher = 0.0f;
    int32 NearbyThreatCount = 0;
    const float NearbyFightRisk = NearbyThreat == Enemy ? FightRisk :
        EstimateSurvivalRisk(NearbyThreat, HP, MaxHP, NearbyFinisher, NearbyThreatCount);
    const float FleeScore = NearbyThreat && Risk > 0.0f ?
        0.06f + Risk * (1.0f - HPRatio) * 0.50f + 0.24f * Risk * FMath::Clamp(NearbyFightRisk, 0.0f, 1.5f) -
        StagePressure + FleeEconomyBonus - FinishDrive * 0.45f * (1.0f - FMath::Clamp(NearbyFightRisk, 0.0f, 1.0f)) : -1.0f;
    AActor* CollectGroup = FindStrategyCollectGroup(NearbyThreat, HPRatio, Pay);
    const bool bLocalCollect = UpdateCollectionRoute(CollectGroup);
    const bool bCanCollect = CollectGroup || bLocalCollect;
    const float CollectRate = bLocalCollect ? static_cast<float>(FMath::Max(CollectionSwimRate, CollectionTunaRate)) :
        CollectGroup ? StrategyCollectApproachYield : 0.0f;
    const float Competition = 1.0f / (1.0f + 0.16f * (CollectGroup ? StrategyCollectCompetitors : 0));
    const float SafeYield = CollectRate * Competition * (1.0f - 0.70f * FMath::Clamp(Risk, 0.0f, 1.0f));
    const float Cycle = GetStrategyAttackCycle(*CurrentFish);
    const float CombatLoot = bStealsPlankton ? FMath::Clamp(4.0f * Exchange.OwnHit /
        FMath::Max(1.0f, CurrentFish->MaxAttack), 1.0f, 4.0f) : 0.0f;
    const float KillLoot = Exchange.HitsToDefeat > 0 && Exchange.HitsToDefeat <= 3 ? EnemyItems / Exchange.HitsToDefeat : 0.0f;
    const float FightYield = bAttackAllowed && Enemy ? 0.30f * EnemyAvailability * (CombatLoot + KillLoot) /
        FMath::Max(0.5f, Cycle) : 0.0f;
    const float FundingNeed = PremiumGoal && PremiumGoal->Price > Budget ? FMath::Clamp(
        (PremiumGoal->Price - Budget) / static_cast<float>(FMath::Max(1, PremiumGoal->Price)), 0.0f, 1.0f) : 0.0f;
    const float CollectOpportunity = FMath::Clamp(SafeYield / 3.0f, 0.0f, 1.0f) *
        (0.42f + 0.24f * FundingNeed) * (1.0f - 0.30f * AssetBonus);
    const bool bCollectBeatsLoot = SafeYield > FightYield + 0.65f && Risk <= SafeCollectionRiskThreshold &&
        AssetBonus < 0.70f && !bRecentAttacker && Exchange.HitsToDefeat != 1;
    const float WanderScore = FMath::Max(0.03f, 0.17f + Stage * 0.04f - 0.12f * StrategyStagnation - 0.09f * MatchStall);
    float DevourScore = bCanCollect ?
        0.32f + 0.10f * (1.0f - CombatProgress) - Stage * CombatProgress * 0.18f -
        Risk * 0.16f + (1.0f - HPRatio) * 0.07f - DevourEconomyPenalty +
        (CollectGroup ? 0.22f * FMath::Clamp(StrategyCollectGroupValue, 0.0f, 1.0f) : 0.0f) +
        CollectOpportunity : -1.0f;
    if (bCanCollect && bCollectBeatsLoot)
    {
        DevourScore = FMath::Max(DevourScore, AttackScore + StrategySwitchMargin + 0.02f);
    }
    if (bDebugNPCStrategy && bCanCollect)
    {
        UE_LOG(LogTemp, Log, TEXT("[NPC Collect Utility] %s held=%d group=%s swim=%.2f race=%.2f risk=%.2f collect=%.2f fight=%.2f funding=%.2f opportunity=%.2f score=%.2f economicEdge=%d"),
            *GetNameSafe(OwnerPawn), Items, *GetNameSafe(CollectGroup), CollectionSwimRate, Competition, Risk,
            SafeYield, FightYield, FundingNeed, CollectOpportunity, DevourScore, bCollectBeatsLoot);
    }
    if (bCanCollect && Risk <= SafeCollectionRiskThreshold)
    {
        DevourScore = FMath::Max(DevourScore, WanderScore + StrategySwitchMargin + 0.03f);
    }
    const TPair<EEnemyAIMode, float> Choices[] = {
        { EEnemyAIMode::Wander, WanderScore }, { EEnemyAIMode::GoToHook, HookScore },
        { EEnemyAIMode::Attack, AttackScore }, { EEnemyAIMode::Devour, DevourScore }, { EEnemyAIMode::Flee, FleeScore }
    };
    float CurrentScore = -1.0f;
    TPair<EEnemyAIMode, float> Best = Choices[0];
    for (const auto& Candidate : Choices)
    {
        if (Candidate.Key == (bSpawnSearching ? EEnemyAIMode::Wander : CurrentMode))
        {
            CurrentScore = Candidate.Value;
        }
        if (Candidate.Value > Best.Value)
        {
            Best = Candidate;
        }
    }
    const bool bCanSwitch = CurrentScore == -1.0f ||
        (Now >= StrategyModeHoldUntil && Best.Value >= CurrentScore + StrategySwitchMargin);
    const ESortieStrategy PlannedRole = ClassifySortieFish(Planned.FishId);
    const bool bPlannedPremium = PlannedRole == ESortieStrategy::Tuna || PlannedRole == ESortieStrategy::Shark;
    const bool bFinalStretch = LivingCount >= 3 && LivingCount <= 4;
    const bool bImproves = PostValue >= CurrentValue + 0.06f ||
        (PostValue + 0.08f >= CurrentValue && Planned.MaxAttack >= CurrentFish->MaxAttack * 1.35f &&
            Planned.MaxHP >= CurrentFish->MaxHP);
    const bool bUrgentEscape = NearbyThreat && Risk >= 0.25f && NearbyFightRisk >= EmergencyFleeRiskThreshold;
    const TCHAR* UpgradeReason = !bFinalStretch ? TEXT("outside final stretch") :
        bPremiumFish ? TEXT("retain equipped premium") : !bPlannedPremium || Planned.Price > Budget ? TEXT("premium unaffordable") :
        !bImproves ? TEXT("current fish remains competitive") : TEXT("no verified hook route");
    const bool bFundedGoalReturn = PremiumGoal && Planned.FishId == PremiumGoal->FishId &&
        PremiumGoal->Price <= Budget && CurrentFish->FishId != PremiumGoal->FishId && (!bPremiumFish || bImproves);
    const bool bPremiumReturn = bFundedGoalReturn ||
        (bFinalStretch && !bPremiumFish && bPlannedPremium && Planned.Price <= Budget && bImproves);
    const bool bSlowExchange = Exchange.HitsToDefeat >= 7 && !bRecentResults;
    const bool bStalledAttack = CurrentBoredomChance >= StrategyBoredomThreshold && !bRecentResults;
    const bool bAssetNeedsProtection = IsAttackLocked() || bSlowExchange || bStalledAttack || !Enemy;
    const bool bAdequateSubstitute = Planned.Price <= Budget && Planned.MaxHP > 0.0f &&
        (Planned.FishId == CurrentFish->FishId || PostValue >= CurrentValue - 0.10f ||
            (Planned.Price > 0 && Planned.MaxAttack >= 1.45f * CurrentFish->MaxAttack &&
                Planned.MaxHP >= 0.38f * MaxHP && Budget - Planned.Price >= 0.30f * Budget));
    const bool bRetainAssetReturn = !PriorityReturnFish.IsNone() && PriorityReturnFish == Planned.FishId &&
        CurrentMode == EEnemyAIMode::GoToHook && AssetBonus >= 0.45f;
    const bool bAssetReturn = (bFinalStretch || Stage >= StrategyMidReviewStage) && !bPremiumFish &&
        (!bFundingSmall || Planned.FishId != StrategySmallFishId || (Risk > 0.45f && AssetBonus >= 0.80f)) &&
        bAdequateSubstitute && (bRetainAssetReturn ||
            (AssetBonus >= 0.60f && bAssetNeedsProtection && (Planned.Price > 0 || CurrentFish->Price == 0 ||
                (HPRatio < 0.40f && PostValue >= CurrentValue - 0.10f))));
    bool bOverride = false;
    FVector HookWaypoint;
    FName PriorityFish = NAME_None;
    if ((bPremiumReturn || bAssetReturn) && Now >= StrategyHookRetryAfter)
    {
        if (bUrgentEscape)
        {
            UpgradeReason = TEXT("immediate survival");
            Best = {EEnemyAIMode::Flee, FleeScore};
            bOverride = true;
        }
        else if (FindPriorityHookRoute(HookWaypoint))
        {
            const double Distance = Enemy ? FVector::Dist2D(Here, Enemy->GetActorLocation()) : TNumericLimits<double>::Max();
            const float EstimatedCharge = IsTunaFishForAI() ? 0.0f : ResolveChargeDuration(CurrentFish->ChargeSeconds);
            const float EnemyHP = ReadStrategyNumber(Enemy, TEXT("HP"));
            FHitResult Obstruction;
            const FVector ToEnemy = Enemy ? (Enemy->GetActorLocation() - Here).GetSafeNormal2D() : FVector::ZeroVector;
            const bool bQuickKill = Enemy && bAttackAllowed &&
                AIAttackComponent && AttackThreats <= 1 && FightRisk < 0.42f && EnemyHP > 0.0f &&
                Exchange.HitsToDefeat == 1 && EnemyHP <= LoadedFish.MaxAttack * 0.72f && Finisher >= 0.55f &&
                Distance <= FMath::Min(1400.0f, 0.65f * LoadedFish.DashSpeed) &&
                EstimatedCharge + Distance / FMath::Max(100.0f, LoadedFish.DashSpeed) <= 2.0 &&
                FVector::DotProduct(OwnerPawn->GetActorForwardVector().GetSafeNormal2D(), ToEnemy) >= 0.40 &&
                !ReadStrategyFlag(Enemy, TEXT("bHooked")) && !ReadStrategyFlag(Enemy, TEXT("bPurchasePhase")) &&
                !ReadStrategyFlag(Enemy, TEXT("bSpawnProtected")) && !ReadStrategyFlag(Enemy, TEXT("bInvincible")) &&
                !ReadStrategyFlag(Enemy, TEXT("bFishChangeAnimation")) && HasClearAttackSightline(Enemy) &&
                (!SweepSwimDirection(ToEnemy, Distance, Obstruction) || Obstruction.GetActor() == Enemy);
            if (bQuickKill)
            {
                UpgradeReason = TEXT("short low-risk lethal opportunity");
                Best = {EEnemyAIMode::Attack, AttackScore};
            }
            else
            {
                UpgradeReason = PriorityReturnFish == Planned.FishId ? TEXT("maintain verified return route") :
                    bFundedGoalReturn ? TEXT("fixed premium goal funded") :
                    bPremiumReturn ? TEXT("funded meaningful premium upgrade") : TEXT("protect carried assets or buy viable alternative");
                PriorityFish = Planned.FishId;
                PriorityReturnWaypoint = HookWaypoint;
                Best = {EEnemyAIMode::GoToHook, HookScore};
            }
            bOverride = true;
        }
        else if (Best.Key == EEnemyAIMode::GoToHook || CurrentMode == EEnemyAIMode::GoToHook)
        {
            // This return was just proven unreachable. Choose from the remaining ordinary actions.
            HookScore = -1.0f;
            Best = Choices[0];
            for (const auto& Candidate : Choices)
            {
                if (Candidate.Key != EEnemyAIMode::GoToHook && Candidate.Value > Best.Value)
                {
                    Best = Candidate;
                }
            }
            bOverride = true;
        }
    }
    const bool bLostUpgrade = !PriorityReturnFish.IsNone() && PriorityFish.IsNone();
    SetPriorityUpgradeReturn(PriorityFish, UpgradeReason);
    const bool bShouldSwitch = Best.Key != (bSpawnSearching ? EEnemyAIMode::Wander : CurrentMode) &&
        (bCanSwitch || bOverride || bLostUpgrade);
    if (!bOverride && bStalledAttack && CurrentMode == EEnemyAIMode::Attack && (!bShouldSwitch || Best.Key == EEnemyAIMode::Wander) &&
        Exchange.HitsToDefeat != 1 && !bRecentAttacker && TryCancelAttackByBoredom())
    {
        NextStrategyEvaluation = 0.0;
        return;
    }
    if (PendingIncidentalContact.IsValid())
    {
        if (bDebugNPCStrategy || bDebugDashPlan)
        {
            UE_LOG(LogTemp, Display, TEXT("[NPC Transit Reevaluation] %s contact=%s mode=%d best=%d switch=%d attack=%.2f devour=%.2f wander=%.2f hook=%.2f flee=%.2f"),
                *GetNameSafe(GetOwner()), *GetNameSafe(PendingIncidentalContact.Get()), static_cast<int32>(CurrentMode),
                static_cast<int32>(Best.Key), bShouldSwitch,
                AttackScore, DevourScore, WanderScore, HookScore, FleeScore);
        }
        PendingIncidentalContact.Reset();
    }
    if (bShouldSwitch)
    {
        if (Best.Key == EEnemyAIMode::Attack)
        {
            ReserveTargetActor(Enemy);
        }
        else if (Best.Key == EEnemyAIMode::Flee)
        {
            LastDamageCauser = NearbyThreat;
        }
        SetAIMode(Best.Key);
        StrategyModeHoldUntil = Now + StrategyModeHoldSeconds;
    }

    if (bDebugNPCStrategy)
    {
        if (Now >= NextSenseSummaryLog)
        {
            NextSenseSummaryLog = Now + 3.0;
            UE_LOG(LogTemp, Display, TEXT("[NPC Effective Fish] %s ownBase=%.1f enemyBase=%.1f load=%.2f enemyLoad=%.2f swim=%.0f dash=%.0f chargeSwim=%.0f cycle=%.2fs current=%.2f afterReturn=%.2f"),
                *GetNameSafe(GetOwner()), Exchange.OwnBaseAttack, Exchange.EnemyBaseAttack, OwnLoad, Exchange.EnemyLoad,
                LoadedFish.SwimSpeed, LoadedFish.DashSpeed, LoadedCharge, GetStrategyAttackCycle(LoadedFish), CurrentValue, PostValue);
            UE_LOG(LogTemp, Display, TEXT("[NPC Combat Exchange] %s fish=%s enemy=%s ownHit=%.2f enemyHit=%.2f hits=%d incomingHits=%d utility=%+.2f boredom=%.2f assets=%d projected=%d protect=%.2f assetReturn=%d attack=%.2f hook=%.2f reason=%s"),
                *GetNameSafe(GetOwner()), *StrategyCurrentFishId.ToString(), *Exchange.EnemyFish.ToString(), Exchange.OwnHit,
                Exchange.EnemyHit, Exchange.HitsToDefeat, Exchange.HitsToBeDefeated, Exchange.Utility,
                CurrentBoredomChance, Items, Budget, AssetBonus, bAssetReturn, AttackScore, HookScore, UpgradeReason);
            UE_LOG(LogTemp, Display, TEXT("[NPC Combat Utility] %s base=%.2f stage=%.2f finish=%.2f population=%.2f stagnation=%.2f tempo=%.2f scarcity=%.2f bounty=%.2f loot=%.2f wounded=%.2f finisher=%.2f finishValue=%.2f selfDefense=%.2f premium=%.2f deductions=%.2f attack=%.2f hook=%.2f chosen=%d planned=%s cost=%d projected=%d priority=%s"),
                *GetNameSafe(GetOwner()), BaseCombat, StagePressure, FinishDrive, PopulationAggression, StagnationDrive, Tempo,
                AttackEconomyBonus, Bounty, Loot, Wounded, Finisher, FinishOpportunity, SelfDefense, PremiumOpportunity,
                AttackDeductions, AttackScore, HookScore, static_cast<int32>(Best.Key), *Planned.FishId.ToString(), Planned.Price,
                Budget, UpgradeReason);
            UE_LOG(LogTemp, Display, TEXT("[NPC Match Tempo] %s living=%d finish=%.2f idle=%.1fs noElimination=%.1fs attack=%.2f bounty=%.2f hook=%.2f hookLoss=%.2f devour=%.2f group=%s wander=%.2f"),
                *GetNameSafe(GetOwner()), LivingCount, FinishDrive, Now - LastStrategyActivityAt, MatchQuiet, AttackScore,
                Bounty, HookScore, HookFishLoss, DevourScore, *GetNameSafe(CollectGroup), WanderScore);
            UE_LOG(LogTemp, Display, TEXT("[NPC Contact] %s recognized=%s selected=%s active=%s locked=%d steering=%d detour=%d attacking=%d"),
                *GetNameSafe(OwnerPawn), *GetNameSafe(NearbyThreat), *GetNameSafe(Enemy), *GetNameSafe(TargetFishActor),
                !bAttackAllowed, bHasSteeringTargetLocation, SwimPath != nullptr,
                AIAttackComponent && AIAttackComponent->IsAttacking());
            UE_LOG(LogTemp, Display, TEXT("[NPC Sense] %s living=%d sense=%s target=%s eligible=%d unseen=%d unavailable=%d reserved/deferred=%d hp=%.2f items=%.0f reservedOthers=%d limit=%d attack=%.2f locked=%d opportunity=%.2f population=%.2f rangeScale=%.2f stagnation=%.2f"),
                *GetNameSafe(GetOwner()), LivingCount, DescribeAttackSense(SenseReport.SelectedSense), *GetNameSafe(Enemy),
                SenseReport.Eligible, SenseReport.NotDetected, SenseReport.Unavailable, SenseReport.Reserved, EnemyHPRatio,
                EnemyItems, OtherAttackers, Enemy ? GetAttackReservationLimit(Enemy) : 0, AttackScore,
                !bAttackAllowed, Opportunity, PopulationAggression, GetPopulationSenseMultiplier(LivingCount), StrategyStagnation);
            UE_LOG(LogTemp, Display, TEXT("[NPC Tempo] %s elapsed=%.1f stage=%.2f combatDrive=%.2f smallFishPenalty=%.2f selfDefense=%.2f risk=%.2f threats=%d attack=%.2f devour=%.2f hook=%.2f hookFishLoss=%.2f flee=%.2f wander=%.2f strategy=%s goal=%s"),
                *GetNameSafe(GetOwner()), Elapsed, Stage, CombatDrive, SmallFishPenalty, SelfDefense, FightRisk,
                AttackThreats, AttackScore, DevourScore, HookScore, HookFishLoss, FleeScore, WanderScore,
                GetSortieStrategyName(), *SortiePurchaseGoal.ToString());
        }
        const FString Decision = FString::Printf(TEXT("%d/%d/%s/%d/%d"),
            static_cast<int32>(CurrentMode), static_cast<int32>(Best.Key), *Planned.FishId.ToString(),
            Stage >= 0.75f ? 2 : (Stage >= 0.45f ? 1 : 0),
            FieldPlankton < 0 ? INDEX_NONE : FMath::FloorToInt(Scarcity * 4.0f));
        if (Decision != LastStrategyDecision)
        {
            LastStrategyDecision = Decision;
            UE_LOG(LogTemp, Display, TEXT("[NPC Economy] %s field=%d carried=%d target=%s targetItems=%.0f relative=%.2f scarcity=%.2f devour=-%.2f attack=+%.2f hook=+%.2f flee=+%.2f"),
                *GetNameSafe(GetOwner()), FieldPlankton, Items, *GetNameSafe(Enemy), EnemyItems, EnemyRelativeWealth,
                Scarcity, DevourEconomyPenalty, AttackEconomyBonus, HookEconomyBonus, FleeEconomyBonus);
            FString Scores;
            ChooseStrategyFish(StrategyCatalog, Budget, Stage, &Scores, HPRatio);
            UE_LOG(LogTemp, Display,
                TEXT("[NPC Strategy] %s %s stage=%.2f living=%d fish=%s HP=%.0f/%.0f pay=%d projected=%d mode=%d best=%d hook=%.2f attack=%.2f devour=%.2f flee=%.2f wander=%.2f %s %s"),
                *GetNameSafe(GetOwner()), bStrong ? TEXT("Strong") : TEXT("Weak"), Stage, LivingCount,
                *StrategyCurrentFishId.ToString(), HP, MaxHP, Pay, Budget, static_cast<int32>(CurrentMode),
                static_cast<int32>(Best.Key), HookScore, AttackScore, DevourScore, FleeScore, WanderScore,
                HookScore < 0.0f ? TEXT("hook unavailable/low value") :
                    (CurrentMode == EEnemyAIMode::GoToHook ? TEXT("heading to hook") :
                        (Best.Key == EEnemyAIMode::GoToHook ? TEXT("holding mode") : TEXT("other action scored higher"))),
                *Scores);
        }
    }
}

bool UEnemyAIBrainComponent::IsRouteDashSuppressed(const FVector& Goal) const
{
    if (CurrentMode != EEnemyAIMode::Wander && CurrentMode != EEnemyAIMode::SpawnMove &&
        CurrentMode != EEnemyAIMode::GoToHook && CurrentMode != EEnemyAIMode::Devour)
    {
        return false;
    }
    if (GetWorld()->GetTimeSeconds() < RouteDashSuppressedUntil)
    {
        return true;
    }
    const ACharacter* Character = Cast<ACharacter>(OwnerPawn);
    const float BodyRadius = Character ? Character->GetCapsuleComponent()->GetScaledCapsuleRadius() : 0.0f;
    if (CurrentMode == EEnemyAIMode::Devour)
    {
        return false;
    }
    const FVector& Objective = CurrentMode == EEnemyAIMode::Wander ? Goal : TargetLocation;
    const float BrakingLead = AIAttackComponent ? 0.14f * AIAttackComponent->MaxDashSpeed : 0.0f;
    const float Approach = FMath::Max(RouteDashApproachDistance, BrakingLead) + BodyRadius;
    return FVector::DistSquared2D(OwnerPawn->GetActorLocation(), Objective) <= FMath::Square(Approach);
}

bool UEnemyAIBrainComponent::HasPassedRoutePoint(const FVector& Goal, float Radius) const
{
    if (!bRouteHasSegment || FVector::DistSquared2D(RoutePreviousPosition, RouteCurrentPosition) <= 1.0)
    {
        return false;
    }
    const FVector FlatGoal(Goal.X, Goal.Y, 0.0);
    const FVector FlatStart(RoutePreviousPosition.X, RoutePreviousPosition.Y, 0.0);
    const FVector FlatEnd(RouteCurrentPosition.X, RouteCurrentPosition.Y, 0.0);
    return FVector::DistSquared(FlatGoal, FMath::ClosestPointOnSegment(FlatGoal, FlatStart, FlatEnd)) <= FMath::Square(Radius);
}

void UEnemyAIBrainComponent::TickRouteProgress()
{
    const double Now = GetWorld()->GetTimeSeconds();
    const FVector Here = OwnerPawn->GetActorLocation();
    RoutePreviousPosition = RouteCurrentPosition;
    RouteCurrentPosition = Here;
    if (CurrentMode != EEnemyAIMode::Wander && CurrentMode != EEnemyAIMode::SpawnMove &&
        CurrentMode != EEnemyAIMode::GoToHook && CurrentMode != EEnemyAIMode::Devour)
    {
        bRouteSampleValid = false;
        bRouteHasSegment = false;
        return;
    }

    const bool bFollowingPath = OwnerAIController->GetMoveStatus() == EPathFollowingStatus::Moving;
    const bool bActiveDash = AIAttackComponent && (AIAttackComponent->IsDashing() || AIAttackComponent->IsTunaDashActive());
    const bool bCharging = AIAttackComponent && AIAttackComponent->IsCharging();
    if (!bHasSteeringTargetLocation && !bFollowingPath && !bActiveDash && !bCharging)
    {
        bRouteSampleValid = false;
        bRouteHasSegment = false;
        return;
    }

    const FVector Waypoint = bHasSteeringTargetLocation ? SteeringTargetLocation :
        (bFollowingPath ? OwnerAIController->GetImmediateMoveDestination() : PlanGoal);
    const FVector Objective = bSeagrassPatrolActive ? SeagrassPatrolGoal :
        SwimDestination.Get(CurrentMode == EEnemyAIMode::Wander ? Waypoint : TargetLocation);
    const float Distance = FVector::Dist2D(Here, Objective);
    if (!bRouteSampleValid || RouteProgressMode != CurrentMode ||
        FVector::DistSquared2D(RouteProgressGoal, Objective) > FMath::Square(RouteProgressDistance * 2.0f))
    {
        RouteStallCount = 0;
        bRouteHasSegment = false;
        RouteProgressMode = CurrentMode;
        RouteProgressGoal = Objective;
        RouteSamplePosition = Here;
        RouteSampleTime = Now;
        RouteProgressSince = Now;
        RouteStartDistance = Distance;
        RouteBestDistance = Distance;
        RouteTravel = 0.0f;
        RouteReversals = 0;
        RoutePreviousDirection = FVector::ZeroVector;
        bRouteSampleValid = true;
        return;
    }

    bRouteHasSegment = true;
    if (bSeagrassPatrolActive && FMath::Abs(Here.Z - SeagrassPatrolGoal.Z) <= FMath::Max(350.0f, TargetReachedDistance))
    {
        bSeagrassGoalPassed |= HasPassedRoutePoint(SeagrassPatrolGoal, FMath::Max(125.0f, TargetReachedDistance));
    }
    if (CurrentMode == EEnemyAIMode::SpawnMove && HasPassedRoutePoint(Objective, TargetReachedDistance))
    {
        bSpawnObjectivePassed = true;
    }
    if (!bActiveDash && !bCharging && bHasSteeringTargetLocation &&
        !(CurrentMode == EEnemyAIMode::GoToHook && IsNearHook()) &&
        HasPassedRoutePoint(Waypoint, AcceptanceRadius) &&
        FVector::DistSquared2D(Here, Waypoint) > FMath::Square(AcceptanceRadius))
    {
        // Consume only a navigation waypoint. Hook/pickup overlap remains the gameplay acceptance test.
        if (SwimPath && SwimPath->PathPoints.IsValidIndex(SwimCorner + 1))
        {
            ++SwimCorner;
            CornerBestDistance = TNumericLimits<double>::Max();
        }
        NextSwimRouteCheck = 0.0;
        bHasSteeringTargetLocation = false;
        PlanDirection = FVector::ZeroVector;
        SetNextDecisionTime(0.0f, 0.0f);
        if (CurrentMode == EEnemyAIMode::Devour)
        {
            NextCollectionRouteAt = 0.0;
        }
    }
    RouteBestDistance = FMath::Min(RouteBestDistance, Distance);
    if (Now - RouteSampleTime < 0.2)
    {
        return;
    }
    const FVector Offset = Here - RouteSamplePosition;
    RouteTravel += Offset.Size2D();
    if (Offset.SizeSquared2D() >= FMath::Square(35.0f))
    {
        const FVector Direction = Offset.GetSafeNormal2D();
        if (!bUsingAvoidanceDirection && FVector::DotProduct(RoutePreviousDirection, Direction) < -0.5)
        {
            ++RouteReversals;
        }
        RoutePreviousDirection = Direction;
    }
    RouteSamplePosition = Here;
    RouteSampleTime = Now;
    if (Now - RouteProgressSince < FMath::Max(0.5f, RouteProgressWindow))
    {
        return;
    }

    const bool bStalledWhileMoving = RouteStartDistance - RouteBestDistance < RouteProgressDistance &&
        RouteTravel >= 2.0f * RouteProgressDistance;
    RouteStallCount = bStalledWhileMoving ? RouteStallCount + 1 : 0;
    if (bStalledWhileMoving && !bCharging && (RouteReversals >= RouteProgressReversals || RouteStallCount >= 2))
    {
        RouteDashSuppressedUntil = Now + RouteSwimRecoverySeconds;
        if (!bActiveDash)
        {
            PlanDirection = FVector::ZeroVector;
            SetNextDecisionTime(0.0f, 0.0f);
            if (RouteStallCount >= 2)
            {
                StopSwimPathKeepingVelocity();
                ClearSwimRoute();
                bHasSteeringTargetLocation = false;
                if (CurrentMode == EEnemyAIMode::Devour)
                {
                    ClearCollectionRoute(TEXT("route stopped progressing"));
                    UnreachableCollectGroup = StrategyCollectGroup;
                    UnreachableCollectGroupUntil = Now + 5.0;
                    StrategyCollectGroup.Reset();
                    StrategyCollectItem.Reset();
                    NextGroupEvaluationAt = 0.0;
                    NextStrategyEvaluation = 0.0;
                }
                else if (bSeagrassPatrolActive)
                {
                    SeagrassRetryAt.Add(SeagrassPatrolPatch, Now + 8.0);
                    EndSeagrassPatrol(TEXT("unreachable: no route progress"));
                }
                else if (CurrentMode == EEnemyAIMode::GoToHook)
                {
                    SetPriorityUpgradeReturn(NAME_None, TEXT("hook route stopped progressing"));
                    NextStrategyEvaluation = 0.0;
                    AActor* PreviousHook = TargetHookActor;
                    TArray<AActor*> Hooks;
                    if (IsValid(PreviousHook))
                    {
                        UGameplayStatics::GetAllActorsOfClass(GetWorld(), PreviousHook->GetClass(), Hooks);
                    }
                    AActor* Alternate = nullptr;
                    double BestDistance = TNumericLimits<double>::Max();
                    for (AActor* Hook : Hooks)
                    {
                        if (!IsValid(Hook) || Hook == PreviousHook)
                        {
                            continue;
                        }
                        const double CandidateDistance = FVector::DistSquared2D(Here, Hook->GetActorLocation());
                        TargetHookActor = Hook;
                        if (CandidateDistance < BestDistance && IsHookTargetActive())
                        {
                            BestDistance = CandidateDistance;
                            Alternate = Hook;
                        }
                    }
                    TargetHookActor = PreviousHook;
                    if (Alternate)
                    {
                        SetHookTarget(Alternate);
                    }
                    else if (bNPCStrategyEnabled)
                    {
                        StrategyHookRetryAfter = Now + RouteSwimRecoverySeconds;
                        SetAIMode(EEnemyAIMode::Wander);
                    }
                }
            }
        }
        if (bDebugDashPlan)
        {
            UE_LOG(LogTemp, Display, TEXT("[NPC Strategy] %s route stalled mode=%d reversals=%d travel=%.0f gain=%.0f retry=%d"),
                *GetNameSafe(GetOwner()), static_cast<int32>(CurrentMode), RouteReversals, RouteTravel,
                RouteStartDistance - RouteBestDistance, RouteStallCount);
        }
    }
    RouteProgressSince = Now;
    RouteStartDistance = Distance;
    RouteBestDistance = Distance;
    RouteTravel = 0.0f;
    RouteReversals = 0;
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNPCFishPurchasePolicyTest, "Fish.NPC.Strategy.PurchasePolicy",
    EAutomationTestFlags::ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FNPCFishPurchasePolicyTest::RunTest(const FString& Parameters)
{
    auto* Brain = NewObject<UEnemyAIBrainComponent>();
    const FName Small(TEXT("小魚"));
    const FName Catfish(TEXT("ナマズ"));
    const FName Tuna(TEXT("マグロ"));
    const FName Shark(TEXT("サメ"));
    Brain->StrategySmallFishId = Small;
    Brain->AILevel = EEnemyAILevel::Strong;
    Brain->StrategyFishPreferenceWeight = 0.0f;

    TArray<FNPCStrategyFish> Catalog;
    const auto Add = [&Catalog](FName Id, int32 Price, float HP, float Swim, float Dash, float Attack, float Charge)
    {
        FNPCStrategyFish& Fish = Catalog.AddDefaulted_GetRef();
        Fish.FishId = Id;
        Fish.Price = Price;
        Fish.MaxHP = HP;
        Fish.SwimSpeed = Swim;
        Fish.DashSpeed = Dash;
        Fish.MaxAttack = Attack;
        Fish.ChargeSeconds = Charge;
    };
    Add(Small, 0, 100, 900, 4000, 35, 0.5f);
    Add(FName(TEXT("サケ")), 200, 100, 1620, 4400, 24.5f, 0.35f);
    Add(FName(TEXT("カクレクマノミ")), 250, 70, 900, 6400, 63, 0.9f);
    Add(FName(TEXT("フグ")), 330, 100, 360, 2800, 175, 2.5f);
    Add(FName(TEXT("タコ")), 390, 140, 720, 6000, 70, 1.0f);
    Add(FName(TEXT("ホタルイカ")), 450, 250, 900, 4000, 24.5f, 0.35f);
    Add(Catfish, 500, 700, 270, 2000, 105, 1.5f);
    Add(Tuna, 1600, 500, 1800, 10000, 175, 2.5f);
    Add(Shark, 1900, 900, 1053, 4000, 350, 3.0f);

    const auto Pick = [Brain, &Catalog](int32 Pay, float Stage)
    {
        return Brain->ChooseStrategyFish(Catalog, Pay, Stage, nullptr);
    };
    TestEqual(TEXT("No unaffordable acquisition"), Pick(199, 0.9f).FishId, Small);
    TestEqual(TEXT("Strong keeps funds in the early game near the premium upgrade"), Pick(1450, 0.05f).FishId, Small);
    TestTrue(TEXT("Strong converts funds to combat strength late"), Pick(500, 0.9f).Price > 0);
    TestTrue(TEXT("High HP alone does not make Catfish the default"), Pick(500, 0.4f).FishId != Catfish);
    Brain->AILevel = EEnemyAILevel::Weak;
    TestTrue(TEXT("Weak can prefer an immediate affordable improvement"), Pick(500, 0.05f).Price > 0);
    Brain->AILevel = EEnemyAILevel::Strong;
    TestEqual(TEXT("Tuna tier is reachable"), Pick(1600, 0.8f).FishId, Tuna);
    TestTrue(TEXT("A premium fish wins at full budget"), Pick(1900, 0.85f).Price >= 1600);

    Brain->LastPurchasedStrategyFish = Tuna;
    Brain->ConsecutiveStrategyPurchases = 4;
    TestEqual(TEXT("Repeatedly buying one premium fish makes the other competitive"), Pick(1900, 0.85f).FishId, Shark);

    // Even at the maximum streak, a strong enough upgrade can still win.
    Catalog.Last().MaxAttack = 2800.0f;
    Brain->LastPurchasedStrategyFish = Shark;
    TestEqual(TEXT("Repurchase remains legal and can be valuable"), Pick(1900, 0.95f).FishId, Shark);
    return true;
}
#endif
