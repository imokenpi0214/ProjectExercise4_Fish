#include "EnemyAIAttackComponent.h"

#include "AIController.h"
#include "AITunaDashInterface.h"
#include "DashWallBounceComponent.h"
#include "EnemyAIBrainComponent.h"
#include "Components/PrimitiveComponent.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "TimerManager.h"
#include "UObject/UnrealType.h"

namespace
{
bool IsDashMovementEnabled(const ACharacter* Character)
{
    const auto* Movement = Character ? Character->GetCharacterMovement() : nullptr;
    return Movement && Movement->MovementMode != MOVE_None;
}
}

UEnemyAIAttackComponent::UEnemyAIAttackComponent()
{
    PrimaryComponentTick.bCanEverTick = false;
}


void UEnemyAIAttackComponent::BeginPlay()
{
    Super::BeginPlay();

    OwnerCharacter = Cast<ACharacter>(GetOwner());

    FindAttackCollisionComponent();

    if (bDisableAttackCollisionOnBeginPlay)
    {
        SetAttackCollisionEnabled(false);
    }

    CurrentDashSpeed = 0.0f;
    CurrentDamageAmount = 0.0f;
}


// =========================================================
// 公開関数
// =========================================================

bool UEnemyAIAttackComponent::StartContinuousTunaDash()
{
    AActor* Owner = GetOwner();
    auto* Brain = Owner ? Owner->FindComponentByClass<UEnemyAIBrainComponent>() : nullptr;
    if (!Owner || !Owner->HasAuthority() || !Brain || !GetWorld() || !Owner->Implements<UAITunaDashInterface>() ||
        !IAITunaDashInterface::Execute_IsAITuna(Owner) || Brain->IsBattleActionBlocked() || IsWallStunned() ||
        Brain->IsDashBlockedForRecovery() || bIsAttacking || bIsTunaDashActive)
    {
        return false;
    }

    OwnerCharacter = Cast<ACharacter>(Owner);
    if (!IsDashMovementEnabled(OwnerCharacter))
    {
        return false;
    }
    const auto ReadFlag = [Owner](FName Name)
    {
        const FBoolProperty* Flag = FindFProperty<FBoolProperty>(Owner->GetClass(), Name);
        return Flag && Flag->GetPropertyValue_InContainer(Owner);
    };
    const bool bAlreadyRunning = ReadFlag(TEXT("bTunaDashing")) && ReadFlag(TEXT("Dash_Now"));
    if (!bAlreadyRunning && !IAITunaDashInterface::Execute_CanStartAITunaDash(Owner))
    {
        return false;
    }

    Brain->CaptureNPCDashPurpose();
    bIsTunaDashActive = true;
    if (!bAlreadyRunning && (!IAITunaDashInterface::Execute_TryStartAITunaDash(Owner) || !bIsTunaDashActive))
    {
        NotifyTunaDashEnded();
        return false;
    }
    const FVector Forward = Owner->GetActorForwardVector().GetSafeNormal2D();
    Brain->RecordDashRelease(Forward, Forward);
    return true;
}

bool UEnemyAIAttackComponent::StartDashAttack(
    AActor* TargetActor
)
{
    AActor* OwnerActor = GetOwner();

    if (!OwnerActor || !OwnerActor->HasAuthority())
    {
        return false;
    }


    auto* Brain = OwnerActor->FindComponentByClass<UEnemyAIBrainComponent>();
    if (Brain && OwnerActor->Implements<UAITunaDashInterface>() && IAITunaDashInterface::Execute_IsAITuna(OwnerActor))
    {
        return StartContinuousTunaDash();
    }
    const auto Reject = [Brain](const TCHAR* Reason)
    {
        if (Brain)
        {
            Brain->LogDashDecision(Reason, true);
        }
        return false;
    };

    if (!OwnerCharacter)
    {
        OwnerCharacter =
            Cast<ACharacter>(OwnerActor);
    }


    if (!IsDashMovementEnabled(OwnerCharacter))
    {
        return Reject(TEXT("charge rejected: movement disabled"));
    }

    if (
        !bUseCurrentForwardForDash
        && !IsValid(TargetActor)
    )
    {
        return Reject(TEXT("charge rejected: no target"));
    }

    /*
     * =========================================================
     * ここが今回の変更点
     * =========================================================
     *
     * TargetActor == nullptr でも許可する。
     *
     * bUseCurrentForwardForDash == true なら、
     * ターゲットがなくても現在のForward方向へダッシュできる。
     *
     * 通常攻撃：
     * StartDashAttack(TargetFishActor)
     *
     * 移動・逃走など：
     * StartDashAttack(nullptr)
     */


    const float EffectiveChargeTime = Brain ? Brain->ResolveChargeDuration(ChargeTime) : ChargeTime;
    if (bIsAttacking || bIsTunaDashActive || IsWallStunned() || !GetWorld() ||
        !FMath::IsFinite(EffectiveChargeTime) || EffectiveChargeTime <= 0.0f)
    {
        return Reject(TEXT("charge rejected: already active, wall stun, world or charge duration"));
    }

    if (Brain && (Brain->IsBattleActionBlocked() || Brain->IsDashBlockedForRecovery()))
    {
        return Reject(TEXT("charge rejected: battle lifecycle or recovery"));
    }

    const bool bTuna = OwnerActor->Implements<UAITunaDashInterface>()
        && IAITunaDashInterface::Execute_IsAITuna(OwnerActor);
    if (bTuna && ((TargetActor && !IsValid(TargetActor))
        || !IAITunaDashInterface::Execute_CanStartAITunaDash(OwnerActor)))
    {
        return Reject(TEXT("charge rejected: Tuna ability conditions"));
    }

    bChargingTunaDash = bTuna;
    bTunaChargeHasTarget = bTuna && TargetActor != nullptr;
    CurrentTargetActor = TargetActor;


    bIsAttacking = true;
    bIsDashing = false;


    CurrentDashSpeed = 0.0f;
    CurrentDamageAmount = 0.0f;


    // チャージ中は攻撃判定OFF
    SetAttackCollisionEnabled(false);


    if (GetWorld())
    {
        GetWorld()
            ->GetTimerManager()
            .ClearTimer(
                ChargeTimerHandle
            );


        GetWorld()
            ->GetTimerManager()
            .ClearTimer(
                DashTimerHandle
            );


        GetWorld()
            ->GetTimerManager()
            .SetTimer(
                ChargeTimerHandle,
                this,
                &UEnemyAIAttackComponent::ReleaseDashAttack,
                EffectiveChargeTime,
                false
            );
    }


    if (Brain)
    {
        Brain->BeginMovingCharge(ChargeTimerHandle);
    }
    SetChargingState(true);
    if (Brain && bIsCharging)
    {
        Brain->ApplyMovingChargeSpeed();
    }
    return true;
}


void UEnemyAIAttackComponent::CancelDashAttack()
{
    if (bIsTunaDashActive)
    {
        AActor* Owner = GetOwner();
        if (Owner && Owner->HasAuthority())
        {
            NotifyTunaDashEnded();
            IAITunaDashInterface::Execute_StopAITunaDash(Owner);
        }
        return;
    }

    const bool bWasNormalDashOrCharge = bIsDashing || (bIsCharging && !bChargingTunaDash);
    ClearDashAttackState();
    if (IsWallStunned())
    {
        return;
    }

    SetOwnerMaxWalkSpeed(NormalMoveSpeed);

    if (OwnerCharacter)
    {
        UCharacterMovementComponent* MoveComp =
            OwnerCharacter->GetCharacterMovement();

        if (MoveComp && bStopVelocityOnFinish)
        {
            MoveComp->Velocity = FVector::ZeroVector;
        }

        if (bStopAIMovementOnFinish)
        {
            AAIController* AIController =
                Cast<AAIController>(OwnerCharacter->GetController());

            if (AIController)
            {
                AIController->StopMovement();
            }
        }
    }

    if (bWasNormalDashOrCharge && GetOwner() && GetOwner()->HasAuthority())
    {
        OnNormalDashEnded.Broadcast();
    }
}

void UEnemyAIAttackComponent::StopDashForRecovery()
{
    const AActor* Owner = GetOwner();
    if (!Owner || !Owner->HasAuthority())
    {
        return;
    }

    if (bIsAttacking || bIsTunaDashActive)
    {
        CancelDashAttack();
    }
    else
    {
        SetAttackCollisionEnabled(false);
    }
}

void UEnemyAIAttackComponent::ClearDashAttackState()
{
    if (GetWorld())
    {
        GetWorld()->GetTimerManager().ClearTimer(ChargeTimerHandle);
        GetWorld()->GetTimerManager().ClearTimer(DashTimerHandle);
    }

    SetAttackCollisionEnabled(false);

    bIsAttacking = false;
    bIsDashing = false;

    CurrentTargetActor = nullptr;

    CurrentDashSpeed = 0.0f;
    CurrentDamageAmount = 0.0f;
    bChargingTunaDash = false;
    bTunaChargeHasTarget = false;
    if (AActor* Owner = GetOwner())
    {
        if (auto* Brain = Owner->FindComponentByClass<UEnemyAIBrainComponent>())
        {
            Brain->EndBoredomAttackWindow(false);
            Brain->ConsumePlannedDashHeading();
        }
    }
    SetChargingState(false);
}

void UEnemyAIAttackComponent::SetChargingState(bool bNewCharging)
{
    if (bIsCharging == bNewCharging)
    {
        return;
    }

    bIsCharging = bNewCharging;
    AActor* Owner = GetOwner();
    if (!bNewCharging && Owner)
    {
        if (auto* Brain = Owner->FindComponentByClass<UEnemyAIBrainComponent>())
        {
            Brain->RestoreMovingChargeSpeed();
        }
    }
    if (Owner && Owner->HasAuthority())
    {
        OnChargeStateChanged.Broadcast(bIsCharging);
    }
}


bool UEnemyAIAttackComponent::IsAttacking() const
{
    return bIsAttacking;
}


bool UEnemyAIAttackComponent::IsCharging() const
{
    return bIsCharging;
}


bool UEnemyAIAttackComponent::IsDashing() const
{
    return bIsDashing;
}


bool UEnemyAIAttackComponent::IsTunaDashActive() const
{
    return bIsTunaDashActive;
}

void UEnemyAIAttackComponent::NotifyTunaDashEnded()
{
    AActor* Owner = GetOwner();
    if (Owner && Owner->HasAuthority() && bIsTunaDashActive)
    {
        bIsTunaDashActive = false;
        ClearDashAttackState();
    }
}

bool UEnemyAIAttackComponent::IsWallStunned() const
{
    const AActor* Owner = GetOwner();
    const auto* WallBounce =
        Owner ? Owner->FindComponentByClass<UDashWallBounceComponent>() : nullptr;
    return WallBounce && WallBounce->IsWallStunned();
}

float UEnemyAIAttackComponent::GetCurrentDamageAmount() const
{
    return CurrentDamageAmount;
}


// =========================================================
// 内部処理
// =========================================================

void UEnemyAIAttackComponent::ReleaseTunaDash()
{
    AActor* Owner = GetOwner();

    // The charge is tracked in C++ only. The Blueprint check can reuse CanStartTunaDash.
    if ((bTunaChargeHasTarget && !IsValid(CurrentTargetActor))
        || !IAITunaDashInterface::Execute_CanStartAITunaDash(Owner))
    {
        ClearDashAttackState();
        return;
    }

    auto* Brain = Owner->FindComponentByClass<UEnemyAIBrainComponent>();
    const FVector Planned = Brain ? Brain->ConsumePlannedDashHeading() : FVector::ZeroVector;
    ClearDashAttackState();
    if (Brain)
    {
        Brain->CaptureNPCDashPurpose();
    }
    bIsTunaDashActive = true;
    const bool bStarted = IAITunaDashInterface::Execute_TryStartAITunaDash(Owner);
    if (bIsTunaDashActive && (!bStarted || IsWallStunned()))
    {
        CancelDashAttack();
        return;
    }

    if (bStarted && bIsTunaDashActive && Brain)
    {
        Brain->RecordDashRelease(Planned, Owner->GetActorForwardVector().GetSafeNormal2D());
    }

    // Movement-only until the Tuna hit handling is connected.
    SetAttackCollisionEnabled(false);
}

void UEnemyAIAttackComponent::ReleaseDashAttack()
{
    if (!bIsCharging)
    {
        return;
    }

    AActor* OwnerActor = GetOwner();

    if (!OwnerActor || !OwnerActor->HasAuthority())
    {
        CancelDashAttack();
        return;
    }


    if (!OwnerCharacter)
    {
        OwnerCharacter =
            Cast<ACharacter>(OwnerActor);
    }


    if (!IsDashMovementEnabled(OwnerCharacter))
    {
        CancelDashAttack();
        return;
    }


    /*
     * =========================================================
     * 以前はここに
     *
     * if (!CurrentTargetActor)
     * {
     *     CancelDashAttack();
     *     return;
     * }
     *
     * があった。
     *
     * 今回は削除する。
     *
     * bUseCurrentForwardForDash == true なら、
     * CurrentTargetActorがnullptrでも
     * 現在のForward方向へダッシュできるため。
     * =========================================================
     */


    auto* Brain = OwnerActor->FindComponentByClass<UEnemyAIBrainComponent>();
    if (IsWallStunned() || (Brain && (Brain->IsBattleActionBlocked() || Brain->IsDashBlockedForRecovery())))
    {
        ClearDashAttackState();
        return;
    }

    if (Brain && Brain->IsPlannedReleaseBlocked(GetDashDirection(), CurrentTargetActor))
    {
        Brain->LogDashDecision(TEXT("release rejected: obstacle in launch corridor"), true);
        CancelDashAttack();
        return;
    }

    const bool bTuna = OwnerActor->Implements<UAITunaDashInterface>()
        && IAITunaDashInterface::Execute_IsAITuna(OwnerActor);
    if (bTuna != bChargingTunaDash)
    {
        ClearDashAttackState();
        return;
    }
    if (bTuna)
    {
        ReleaseTunaDash();
        return;
    }

    const FVector Planned = Brain ? Brain->ConsumePlannedDashHeading() : FVector::ZeroVector;
    bIsDashing = true;
    SetChargingState(false);


    // =========================================================
    // AIの通常移動を止める
    // =========================================================

    if (bStopAIMovementBeforeDash)
    {
        AAIController* AIController =
            Cast<AAIController>(
                OwnerCharacter->GetController()
            );


        if (AIController)
        {
            AIController->StopMovement();
        }
    }


    // =========================================================
    // ダッシュ方向取得
    // =========================================================

    const FVector DashDirection =
        GetDashDirection();


    if (DashDirection.IsNearlyZero())
    {
        CancelDashAttack();
        return;
    }


    // =========================================================
    // 必要ならターゲット方向へ向く
    //
    // 現在の設定：
    // bFaceTargetBeforeDash = false
    //
    // なので通常はここでは向きを変更しない。
    // =========================================================

    if (bFaceTargetBeforeDash)
    {
        FRotator NewRotation =
            DashDirection.Rotation();


        NewRotation.Pitch = 0.0f;
        NewRotation.Roll = 0.0f;


        OwnerCharacter->SetActorRotation(
            NewRotation
        );


        if (bSetControllerRotationBeforeDash)
        {
            AController* Controller =
                OwnerCharacter->GetController();


            if (Controller)
            {
                Controller->SetControlRotation(
                    NewRotation
                );
            }
        }
    }


    // =========================================================
    // ダッシュ速度設定
    // =========================================================

    SetOwnerMaxWalkSpeed(
        DashMoveSpeed
    );


    CurrentDashSpeed =
        MaxDashSpeed;

    if (Brain)
    {
        Brain->CaptureNPCDashPurpose();
    }

    CalculateCurrentDamageAmount();


    // =========================================================
    // ダッシュ中は必ずAttackSphere ON
    // =========================================================

    SetAttackCollisionEnabled(
        true
    );


    // =========================================================
    // 既存ダッシュ
    // =========================================================

    OwnerCharacter->LaunchCharacter(
        DashDirection * DashPower,
        true,
        false
    );
    if (Brain)
    {
        Brain->RecordDashRelease(Planned, DashDirection);
    }


    // =========================================================
    // ダッシュ終了タイマー
    // =========================================================

    if (GetWorld())
    {
        GetWorld()
            ->GetTimerManager()
            .ClearTimer(
                DashTimerHandle
            );


        GetWorld()
            ->GetTimerManager()
            .SetTimer(
                DashTimerHandle,
                this,
                &UEnemyAIAttackComponent::FinishDashAttack,
                DashDuration,
                false
            );
    }
    if (bIsDashing)
    {
        if (Brain)
        {
            Brain->SetDashSteeringTimer(DashTimerHandle);
        }
        OnNormalDashReleased.Broadcast();
    }
}


void UEnemyAIAttackComponent::FinishDashAttack()
{
    const bool bWasNormalDash = bIsDashing && !bIsTunaDashActive;
    if (bWasNormalDash && OwnerCharacter)
    {
        if (auto* Brain = OwnerCharacter->FindComponentByClass<UEnemyAIBrainComponent>())
        {
            Brain->EndBoredomAttackWindow(!IsWallStunned());
        }
    }
    SetAttackCollisionEnabled(false);

    bIsAttacking = false;
    bIsDashing = false;

    CurrentTargetActor = nullptr;

    CurrentDashSpeed = 0.0f;
    CurrentDamageAmount = 0.0f;

    SetOwnerMaxWalkSpeed(NormalMoveSpeed);

    if (OwnerCharacter)
    {
        UCharacterMovementComponent* MoveComp =
            OwnerCharacter->GetCharacterMovement();

        auto* Brain = OwnerCharacter->FindComponentByClass<UEnemyAIBrainComponent>();
        const bool bKeepSwimVelocity = Brain && bWasNormalDash && !IsWallStunned() && !Brain->IsBattleActionBlocked();
        if (MoveComp && bStopVelocityOnFinish && !bKeepSwimVelocity)
        {
            MoveComp->Velocity = FVector::ZeroVector;
        }

        if (bStopAIMovementOnFinish)
        {
            if (bKeepSwimVelocity)
            {
                Brain->StopSwimPathKeepingVelocity();
            }
            else if (auto* AIController = Cast<AAIController>(OwnerCharacter->GetController()))
            {
                AIController->StopMovement();
            }
        }
    }

    if (bReturnToWanderOnFinish)
    {
        AActor* OwnerActor = GetOwner();

        if (OwnerActor && OwnerActor->HasAuthority())
        {
            UEnemyAIBrainComponent* BrainComponent =
                OwnerActor->FindComponentByClass<UEnemyAIBrainComponent>();

            if (BrainComponent)
            {
                BrainComponent->SetAIMode(EEnemyAIMode::Wander);
            }
        }
    }

    SetChargingState(false);

    if (bWasNormalDash && GetOwner() && GetOwner()->HasAuthority())
    {
        OnNormalDashEnded.Broadcast();
    }
}


void UEnemyAIAttackComponent::FindAttackCollisionComponent()
{
    AttackCollisionComponent = nullptr;

    AActor* OwnerActor = GetOwner();

    if (!OwnerActor)
    {
        return;
    }

    TArray<UPrimitiveComponent*> PrimitiveComponents;

    OwnerActor->GetComponents<UPrimitiveComponent>(
        PrimitiveComponents
    );

    for (UPrimitiveComponent* PrimitiveComponent : PrimitiveComponents)
    {
        if (!PrimitiveComponent)
        {
            continue;
        }

        if (PrimitiveComponent->GetFName() == AttackCollisionComponentName)
        {
            AttackCollisionComponent = PrimitiveComponent;
            return;
        }
    }
}


void UEnemyAIAttackComponent::SetAttackCollisionEnabled(
    bool bEnabled
)
{
    if (!AttackCollisionComponent)
    {
        FindAttackCollisionComponent();
    }

    if (!AttackCollisionComponent)
    {
        return;
    }

    if (bEnabled)
    {
        AttackCollisionComponent->SetCollisionEnabled(
            ECollisionEnabled::QueryOnly
        );

        AttackCollisionComponent->SetGenerateOverlapEvents(true);
    }
    else
    {
        AttackCollisionComponent->SetGenerateOverlapEvents(false);

        AttackCollisionComponent->SetCollisionEnabled(
            ECollisionEnabled::NoCollision
        );
    }
}


void UEnemyAIAttackComponent::SetOwnerMaxWalkSpeed(
    float NewSpeed
)
{
    if (!OwnerCharacter)
    {
        return;
    }

    UCharacterMovementComponent* MoveComp =
        OwnerCharacter->GetCharacterMovement();

    if (!MoveComp)
    {
        return;
    }

    MoveComp->MaxWalkSpeed = NewSpeed;
}


FVector UEnemyAIAttackComponent::GetDashDirection() const
{
    if (!OwnerCharacter)
    {
        return FVector::ZeroVector;
    }

    /*
     * 今回の推奨設定。
     *
     * true：
     * 現在向いているForward方向へ突進する。
     *
     * false：
     * ターゲット方向へ突進する。
     */
    const auto* Brain = OwnerCharacter->FindComponentByClass<UEnemyAIBrainComponent>();
    if (bUseCurrentForwardForDash || (Brain && Brain->IsNPCVisionImpaired()))
    {
        FVector ForwardDirection =
            OwnerCharacter->GetActorForwardVector();

        ForwardDirection.Z = 0.0f;

        return ForwardDirection.GetSafeNormal();
    }

    if (!CurrentTargetActor)
    {
        return FVector::ZeroVector;
    }

    FVector Direction =
        CurrentTargetActor->GetActorLocation()
        - OwnerCharacter->GetActorLocation();

    Direction.Z = 0.0f;

    return Direction.GetSafeNormal();
}


void UEnemyAIAttackComponent::CalculateCurrentDamageAmount()
{
    if (MaxDashSpeed <= KINDA_SMALL_NUMBER)
    {
        CurrentDamageAmount = 0.0f;
        return;
    }

    const float AttackRate =
        FMath::Clamp(
            CurrentDashSpeed / MaxDashSpeed,
            0.0f,
            1.0f
        );

    CurrentDamageAmount =
        MaximumAttackPower * AttackRate;
}
