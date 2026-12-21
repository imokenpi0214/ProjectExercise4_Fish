#include "EnemyAIBrainComponent.h"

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
    if (ReadBattlePhase(GetWorld()) != InGamePhase)
    {
        return;
    }

    const AGameStateBase* State = GetWorld()->GetGameState();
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
        return;
    }
    const auto* Roster = FindFProperty<FArrayProperty>(Survivors->GetClass(), TEXT("LivingParticipants"));
    const auto* Entry = Roster ? CastField<FObjectPropertyBase>(Roster->Inner) : nullptr;
    if (!Entry)
    {
        return;
    }
    FScriptArrayHelper Participants(Roster, Roster->ContainerPtrToValuePtr<void>(Survivors));
    if (Participants.Num() != 2)
    {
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
}

bool UEnemyAIBrainComponent::TryPlannedDash(const FVector& Goal, AActor* Subject, bool bPursuit, bool bEscape)
{
    if (!OwnerPawn || !OwnerPawn->HasAuthority())
    {
        return false;
    }
    const bool bCharging = AIAttackComponent && AIAttackComponent->IsCharging();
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
        const double ContactRadius = Character->GetCapsuleComponent()->GetScaledCapsuleRadius() + TargetRadius;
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
        };
        TArray<FCandidate, TInlineAllocator<27>> Candidates;
        constexpr double Angles[] = {0.0, -15.0, 15.0, -30.0, 30.0, -50.0, 50.0, -75.0, 75.0};
        int32 NoProgress = 0;
        int32 Overshoot = 0;
        int32 OutsideHorizon = 0;
        int32 Blocked = 0;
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
                if (bDash)
                {
                    DashTravel += Speed * Step;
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
            if (DashTravel <= 0.0 || (!bHit && Gain <= DashPlanMinProgress && RelativeGain <= DashPlanMinProgress))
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
            Candidates.Add({Direction, Score + Stability, DashTravel, AlignTime,
                ReleasePosition, ClosestPosition, LaunchDirection, MoveTemp(ChargePath)});
            if (bDebugDashPlan)
            {
                DrawDebugLine(GetWorld(), Origin, Origin + Direction * DashTravel, FColor(100, 100, 100),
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
            OwnerAIController->StopMovement();
            PendingDashHeading = PlanDirection;
            if (AIAttackComponent->StartDashAttack(bPursuit ? Subject : nullptr))
            {
                bHasSteeringTargetLocation = false;
                PlanDirection = FVector::ZeroVector;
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
    if (OwnerAIController->GetMoveStatus() == EPathFollowingStatus::Moving)
    {
        OwnerAIController->StopMovement();
    }
    LogDashDecision(TEXT("swim: aligning to retained dash heading"));
    return false;
}

void UEnemyAIBrainComponent::LogDashDecision(const TCHAR* Decision, bool bImmediate)
{
    if (!bDebugDashPlan || !GetWorld() || (!bImmediate && GetWorld()->GetTimeSeconds() < NextDashDecisionLog))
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
    const FVector Origin = OwnerPawn->GetActorLocation();
    if (CurrentMode == EEnemyAIMode::Attack && IsTargetFishValid())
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

void UEnemyAIBrainComponent::RecordDashRelease(const FVector& Planned, const FVector& Actual)
{
    ++DashReleaseCount;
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
    if (!ReleaseIntercept.IsSet() || !bDebugDashPlan)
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

        const bool bAttack = CurrentMode == EEnemyAIMode::Attack;
        AActor* Target = bAttack ? (IsTargetFishValid() ? TargetFishActor : DashSteeringTarget.Get()) : nullptr;
        if (bAttack && bPlanningFinalDuel)
        {
            Target = FinalDuelOpponent.Get();
        }
        AActor* Threat = CurrentMode == EEnemyAIMode::Flee ? GetFleeSourceActor() : nullptr;
        FVector Destination = bAttack && !IsValid(Target)
            ? Origin + Forward * 2000.0 : DashSteeringDestination;
        if (CurrentMode == EEnemyAIMode::SpawnMove && IsValid(TargetGroupActor))
        {
            Destination = TargetGroupActor->GetActorLocation();
        }
        else if (CurrentMode == EEnemyAIMode::GoToHook && IsHookTargetValid())
        {
            Destination = TargetHookActor->GetActorLocation();
        }
        else if (IsValid(Threat))
        {
            Destination = Origin + (Origin - Threat->GetActorLocation()).GetSafeNormal2D() * 1200.0;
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
            const double HeadingChange = FMath::Abs(FMath::FindDeltaAngleDegrees(
                DashSteeringHeading.Rotation().Yaw, Candidate.Heading.Rotation().Yaw));
            Candidate.Score = IsValid(Target) ? -MinDistance - 0.25 * EndDistance : -EndDistance;
            Candidate.Score -= HeadingChange * 2.0;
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
        if (!bSelected)
        {
            DashSteeringHeading = Forward;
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


namespace
{
double ReadStrategyNumber(const UObject* Object, FName Name, double Fallback = 0.0)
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

bool ReadStrategyFlag(const AActor* Actor, FName Name)
{
    const auto* Property = Actor ? FindFProperty<FBoolProperty>(Actor->GetClass(), Name) : nullptr;
    return Property && Property->GetPropertyValue_InContainer(Actor);
}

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
    const FNPCStrategyFish Selected = bTimedOut || bFinalDuel ?
        *FindStrategyFish(CurrentCatalog, StrategySmallFishId) :
        ChooseStrategyFish(CurrentCatalog, CurrentPay, Stage, bDebugNPCStrategy ? &Scores : nullptr);
    bStrategyPurchasePending = false;
    FishId = Selected.FishId;
    Price = Selected.Price;
    FullHP = Selected.MaxHP;
    if (bDebugNPCStrategy)
    {
        UE_LOG(LogTemp, Display,
            TEXT("[NPC Strategy] %s purchase=%s reason=%s pay=%d cost=%d fish=%s stage=%.2f living=%d %s"),
            *GetNameSafe(Owner), Selected.Price > 0 ? TEXT("buy") : TEXT("no purchase"),
            bTimedOut ? TEXT("timeout") : (bFinalDuel ? TEXT("final duel") :
                (Selected.Price > 0 ? TEXT("best value") : TEXT("retain funds"))),
            CurrentPay, Price, *FishId.ToString(), Stage, LivingCount, *Scores);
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

float UEnemyAIBrainComponent::GetStrategyStage(int32& LivingCount)
{
    const UActorComponent* Survivors = BattleSurvivors.Get();
    LivingCount = static_cast<int32>(ReadStrategyNumber(Survivors, TEXT("LivingParticipantCount")));
    const double Now = GetWorld()->GetTimeSeconds();
    if (StrategyFirstInGameTime < 0.0)
    {
        StrategyFirstInGameTime = Now;
    }
    const double BattleStart = ReadStrategyNumber(GetWorld()->GetGameState(), TEXT("BattleStartsAtServerTime"), -1.0);
    const double Elapsed = FMath::Max(0.0, Now - (BattleStart > 0.0 && BattleStart <= Now ? BattleStart : StrategyFirstInGameTime));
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
        MaxAttackPerCycle = FMath::Max(MaxAttackPerCycle, Row.MaxAttack / (Row.ChargeSeconds + 1.0f));
        MaxSwim = FMath::Max(MaxSwim, Row.SwimSpeed);
        MaxDash = FMath::Max(MaxDash, Row.DashSpeed);
    }

    const FVector4 Weights = StrategyEarlyFishWeights * (1.0f - Stage) + StrategyLateFishWeights * Stage;
    const float Durability = FMath::Sqrt(Fish.MaxHP / MaxHP);
    const float Attack = (Fish.MaxAttack / (Fish.ChargeSeconds + 1.0f)) / MaxAttackPerCycle;
    const float Mobility = 0.7f * Fish.SwimSpeed / MaxSwim + 0.3f * Fish.DashSpeed / MaxDash;
    return Weights.X * Durability + Weights.Y * Attack + Weights.Z * Mobility +
        Weights.W * FMath::Clamp(Fish.AbilityValue, 0.0f, 1.0f) +
        0.14f * (1.0f - Stage) * FMath::Clamp(Fish.EconomyValue, 0.0f, 1.0f);
}

FNPCStrategyFish UEnemyAIBrainComponent::ChooseStrategyFish(const TArray<FNPCStrategyFish>& Catalog,
    int32 Budget, float Stage, FString* DebugScores) const
{
    const bool bStrong = AILevel == EEnemyAILevel::Strong;
    const FNPCStrategyFish* Small = FindStrategyFish(Catalog, StrategySmallFishId);
    if (!Small)
    {
        return FNPCStrategyFish();
    }

    const FNPCStrategyFish* Best = Small;
    float BestScore = -TNumericLimits<float>::Max();
    const float SavingWeight = FMath::Lerp(bStrong ? StrategyStrongSavingWeight : StrategyWeakSavingWeight, 0.025f, Stage);
    int32 AspirationalPrice = 0;
    float AspirationalValue = -1.0f;
    int32 HighestPrice = 1;
    for (const FNPCStrategyFish& Row : Catalog)
    {
        const float LateValue = ScoreStrategyFish(Row, Catalog, 1.0f);
        HighestPrice = FMath::Max(HighestPrice, Row.Price);
        if (Row.Price > Budget && LateValue > AspirationalValue)
        {
            AspirationalValue = LateValue;
            AspirationalPrice = Row.Price;
        }
    }

    const float ReserveTarget = static_cast<float>(bStrong && AspirationalPrice > 0 ? AspirationalPrice : HighestPrice);
    for (const FNPCStrategyFish& Row : Catalog)
    {
        if (Row.Price > Budget)
        {
            continue;
        }
        const float Remaining = static_cast<float>(Budget - Row.Price);
        const float BaseValue = ScoreStrategyFish(Row, Catalog, Stage);
        const float ReserveValue = FMath::Sqrt(Remaining / (Remaining + ReserveTarget));
        const float CostPressure = static_cast<float>(Row.Price) / FMath::Max(1, Budget);
        const float Score = (1.0f + Stage * 0.22f) * BaseValue + SavingWeight * ReserveValue -
            (bStrong ? 0.025f : 0.075f) * (1.0f - Stage) * CostPressure;
        if (DebugScores)
        {
            *DebugScores += FString::Printf(TEXT("[%s:%d=%.2f] "), *Row.FishId.ToString(), Row.Price, Score);
        }
        if (Score > BestScore || (Score == BestScore && Row.Price < Best->Price))
        {
            Best = &Row;
            BestScore = Score;
        }
    }
    return *Best;
}

void UEnemyAIBrainComponent::TickNPCStrategy()
{
    if (ReadBattlePhase(GetWorld()) != InGamePhase || CurrentMode == EEnemyAIMode::SpawnMove)
    {
        return;
    }
    const double Now = GetWorld()->GetTimeSeconds();
    if (Now < NextStrategyEvaluation)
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

    AActor* Enemy = IsTargetFishValid() && CanSeeFishActor(TargetFishActor) ? TargetFishActor : FindNearestWanderEnemy();
    const FVector Here = OwnerPawn->GetActorLocation();
    const float Risk = Enemy ? 1.0f - FMath::Clamp(
        static_cast<float>(FVector::Dist2D(Here, Enemy->GetActorLocation())) / FMath::Max(1.0f, AttackSearchRadius),
        0.0f, 1.0f) : 0.0f;
    const float CurrentValue = ScoreStrategyFish(*CurrentFish, StrategyCatalog, Stage);
    const bool bStrong = AILevel == EEnemyAILevel::Strong;
    const FNPCStrategyFish Planned = ChooseStrategyFish(StrategyCatalog, Budget, Stage, nullptr);
    const float PostValue = ScoreStrategyFish(Planned, StrategyCatalog, Stage);
    const float HPBenefit = FMath::Clamp((Planned.MaxHP - HP) / MaxHP, -1.0f, 1.0f);
    const float StagePressure = LivingCount == 3 && Stage >= 0.95f ? 0.22f : Stage * 0.16f;

    float HookScore = -1.0f;
    if (Now >= StrategyHookRetryAfter && IsHookTargetValid())
    {
        const ACharacter* Character = Cast<ACharacter>(OwnerPawn);
        const float Speed = Character ? Character->GetCharacterMovement()->MaxWalkSpeed : CurrentFish->SwimSpeed;
        const float TripSeconds = FVector::Dist2D(Here, TargetHookActor->GetActorLocation()) / FMath::Max(100.0f, Speed);
        const float TravelCost = 0.22f * FMath::Clamp(TripSeconds / 12.0f, 0.0f, 1.0f);
        const float CashGain = FMath::Clamp(static_cast<float>(Budget - Pay) / 400.0f, 0.0f, 1.0f);
        const float Spend = static_cast<float>(Planned.Price) / FMath::Max(1, Budget);
        const float PowerChange = PostValue - CurrentValue;
        HookScore = 0.14f + (bStrong ? 0.45f : 0.55f) * HPBenefit +
            (PowerChange >= 0.0f ? 0.65f : (bStrong ? 0.75f : 0.45f)) * PowerChange +
            CashGain * FMath::Lerp(0.28f, 0.12f, Stage) -
            TravelCost - Risk * (0.10f + 0.10f * (1.0f - HPRatio)) -
            Spend * FMath::Lerp(0.10f, 0.04f, Stage) - StagePressure;
    }

    const float AttackScore = Enemy && CanEnterAttackMode() ?
        0.18f + CurrentValue * 0.25f + HPRatio * 0.18f + StagePressure + 0.07f * Risk : -1.0f;
    const float FleeScore = Enemy && Risk > 0.0f ?
        0.06f + Risk * (1.0f - HPRatio) * 0.65f - StagePressure : -1.0f;
    const float DevourScore = (IsTargetPlanktonValid() || FindNearestPlankton()) ?
        0.32f - Stage * 0.18f - Risk * 0.16f + (1.0f - HPRatio) * 0.07f : -1.0f;
    const float WanderScore = 0.17f + Stage * 0.04f;
    const TPair<EEnemyAIMode, float> Choices[] = {
        { EEnemyAIMode::Wander, WanderScore }, { EEnemyAIMode::GoToHook, HookScore },
        { EEnemyAIMode::Attack, AttackScore }, { EEnemyAIMode::Devour, DevourScore }, { EEnemyAIMode::Flee, FleeScore }
    };
    float CurrentScore = -1.0f;
    TPair<EEnemyAIMode, float> Best = Choices[0];
    for (const auto& Candidate : Choices)
    {
        if (Candidate.Key == CurrentMode)
        {
            CurrentScore = Candidate.Value;
        }
        if (Candidate.Value > Best.Value)
        {
            Best = Candidate;
        }
    }
    const bool bCanSwitch = CurrentScore < 0.0f ||
        (Now >= StrategyModeHoldUntil && Best.Value >= CurrentScore + StrategySwitchMargin);
    if (Best.Key != CurrentMode && bCanSwitch)
    {
        if (Best.Key == EEnemyAIMode::Attack)
        {
            ReserveTargetActor(Enemy);
        }
        else if (Best.Key == EEnemyAIMode::Flee)
        {
            LastDamageCauser = Enemy;
        }
        SetAIMode(Best.Key);
        StrategyModeHoldUntil = Now + StrategyModeHoldSeconds;
    }

    if (bDebugNPCStrategy)
    {
        const FString Decision = FString::Printf(TEXT("%d/%d/%s/%d"),
            static_cast<int32>(CurrentMode), static_cast<int32>(Best.Key), *Planned.FishId.ToString(),
            Stage >= 0.75f ? 2 : (Stage >= 0.45f ? 1 : 0));
        if (Decision != LastStrategyDecision)
        {
            LastStrategyDecision = Decision;
            FString Scores;
            ChooseStrategyFish(StrategyCatalog, Budget, Stage, &Scores);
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
        CurrentMode != EEnemyAIMode::GoToHook)
    {
        return false;
    }
    if (GetWorld()->GetTimeSeconds() < RouteDashSuppressedUntil)
    {
        return true;
    }
    const ACharacter* Character = Cast<ACharacter>(OwnerPawn);
    const float BodyRadius = Character ? Character->GetCapsuleComponent()->GetScaledCapsuleRadius() : 0.0f;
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
        CurrentMode != EEnemyAIMode::GoToHook)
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
    const FVector Objective = CurrentMode == EEnemyAIMode::Wander ? Waypoint : TargetLocation;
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
        bHasSteeringTargetLocation = false;
        PlanDirection = FVector::ZeroVector;
        SetNextDecisionTime(0.0f, 0.0f);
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
                OwnerAIController->StopMovement();
                bHasSteeringTargetLocation = false;
                if (CurrentMode == EEnemyAIMode::GoToHook)
                {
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
