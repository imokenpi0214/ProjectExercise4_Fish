#include "CameraStateComponent.h"
#include "CombatImpactComponent.h"
#include "CombatHitStopSubsystem.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HookedCameraModifier.h"

UCameraStateComponent::UCameraStateComponent()
{
    PrimaryComponentTick.bCanEverTick = true;

    // 初期値
    NormalSettings.TargetFOV = 90.0f;
    NormalSettings.SmoothTime = 0.25f;

    ChargeSettings.TargetFOV = 75.0f;
    ChargeSettings.SmoothTime = 0.35f;

    DashSettings.TargetFOV = 105.0f;
    DashSettings.SmoothTime = 0.12f;
}

void UCameraStateComponent::BeginPlay()
{
    Super::BeginPlay();

    AActor* Owner = GetOwner();

    if (Owner)
    {
        CameraComponent = Owner->FindComponentByClass<UCameraComponent>();
    }
}


void UCameraStateComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    ResetHookedCamera();
    Super::EndPlay(EndPlayReason);
}

void UCameraStateComponent::SetHookedCamera(bool bHooked, float Duration)
{
    if (!bHooked)
    {
        ResetHookedCamera();
        return;
    }

    if (HookModifier || !GetWorld() || !FMath::IsFinite(Duration) || Duration <= 0.0f)
    {
        return;
    }

    APawn* Pawn = Cast<APawn>(GetOwner());
    APlayerController* Controller = Pawn ? Cast<APlayerController>(Pawn->GetController()) : nullptr;
    if (!Controller || !Controller->IsLocalController() || Controller->GetPawn() != Pawn
        || Controller->GetViewTarget() != Pawn || !Controller->PlayerCameraManager)
    {
        return;
    }

    HookModifier = Cast<UHookedCameraModifier>(
        Controller->PlayerCameraManager->AddNewCameraModifier(UHookedCameraModifier::StaticClass()));
    if (!HookModifier)
    {
        return;
    }

    HookController = Controller;
    HookManager = Controller->PlayerCameraManager;
    HookOrigin = Pawn->GetActorLocation();
    HookStartedAt = GetWorld()->GetTimeSeconds();
    HookDuration = Duration;
    HookStartYaw.Reset();
    HookModifier->CameraState = this;
    Controller->SetIgnoreLookInput(true);
}

void UCameraStateComponent::ResetHookedCamera()
{
    if (!HookModifier)
    {
        return;
    }

    HookModifier->CameraState.Reset();
    APlayerController* Controller = HookController.Get();
    if (Controller)
    {
        Controller->SetIgnoreLookInput(false);
    }
    if (APlayerCameraManager* Manager = HookManager.Get())
    {
        Manager->RemoveCameraModifier(HookModifier);
        if (Controller && Controller->GetViewTarget() == GetOwner())
        {
            Manager->SetGameCameraCutThisFrame();
        }
    }

    HookModifier = nullptr;
    HookController.Reset();
    HookManager.Reset();
    HookStartYaw.Reset();
}

bool UCameraStateComponent::CanShowHookedCamera() const
{
    const APlayerController* Controller = HookController.Get();
    const AActor* Owner = GetOwner();
    return Controller && Owner && Controller->IsLocalController() && Controller->GetPawn() == Owner
        && Controller->GetViewTarget() == Owner && HookManager.IsValid()
        && Controller->PlayerCameraManager == HookManager.Get();
}

void UCameraStateComponent::ApplyHookedCamera(FMinimalViewInfo& View)
{
    if (!CanShowHookedCamera())
    {
        return;
    }

    const FVector FishLocation = GetOwner()->GetActorLocation();
    if (!HookStartYaw.IsSet())
    {
        const FVector Offset = View.Location - FishLocation;
        HookStartYaw = Offset.SizeSquared2D() > UE_SMALL_NUMBER
            ? Offset.Rotation().Yaw : View.Rotation.Yaw + 180.0;
    }

    const float Elapsed = static_cast<float>(GetWorld()->GetTimeSeconds() - HookStartedAt);
    const float Progress = FMath::Clamp(Elapsed / HookDuration, 0.0f, 1.0f);
    const float Orbit = FMath::InterpEaseInOut(0.0f, HookOrbitDegrees, Progress, HookOrbitEase);
    const float Pitch = FMath::InterpEaseInOut(HookStartDepression, HookEndDepression, Progress, HookPitchEase);
    const double Yaw = HookStartYaw.GetValue() + (bHookCounterClockwise ? -Orbit : Orbit);

    const float AnchorProgress = FMath::Clamp(
        (Progress - HookAnchorStartAlpha) / (1.0f - HookAnchorStartAlpha), 0.0f, 1.0f);
    const FVector PassFocus = HookOrigin + FVector(0.0, 0.0, HookPassFocusHeight);
    const FVector Focus = FMath::InterpEaseInOut(FishLocation, PassFocus, AnchorProgress, HookPositionEase);
    const FVector Location = Focus + FRotator(Pitch, Yaw, 0.0).Vector() * HookCameraDistance + HookCameraOffset;
    const FQuat Rotation = (Focus - Location).Rotation().Quaternion();

    const float Blend = HookBlendInTime > 0.0f
        ? FMath::SmoothStep(0.0f, HookBlendInTime, Elapsed) : 1.0f;
    View.Location = FMath::Lerp(View.Location, Location, Blend);
    View.Rotation = FQuat::Slerp(View.Rotation.Quaternion(), Rotation, Blend).Rotator();
    if (HookFieldOfView > 0.0f)
    {
        View.FOV = FMath::Lerp(View.FOV, HookFieldOfView, Blend);
    }
}

void UCameraStateComponent::TickComponent(
    float DeltaTime,
    ELevelTick TickType,
    FActorComponentTickFunction* ThisTickFunction
)
{
    Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
    UpdateMotionCamera(DeltaTime);

    if (HookModifier && !CanShowHookedCamera())
    {
        ResetHookedCamera();
    }

    if (!CameraComponent)
    {
        return;
    }

    if (Charge_Now && !Dash_Now && ChargeFOVProgress.IsSet())
    {
        // The gameplay graph supplies progress. Keep its FOV until the next update.
        return;
    }
    if (!Charge_Now || Dash_Now)
    {
        ChargeStartFOV.Reset();
        ChargeFOVProgress.Reset();
    }

    const FCameraStateSettings& CurrentSettings = GetCurrentCameraSettings();

    const float CurrentFOV = CameraComponent->FieldOfView;

    const float NewFOV = SmoothDampFloat(
        CurrentFOV,
        CurrentSettings.TargetFOV,
        FOVVelocity,
        CurrentSettings.SmoothTime,
        DeltaTime
    );

    CameraComponent->SetFieldOfView(NewFOV);
}

void UCameraStateComponent::SetChargeNow(bool bNewCharge)
{
    if (!bNewCharge || !Charge_Now)
    {
        ChargeFOVProgress.Reset();
        ChargeStartFOV.Reset();
        if (bNewCharge && CameraComponent)
        {
            ChargeStartFOV = CameraComponent->FieldOfView;
        }
    }
    Charge_Now = bNewCharge;
}

void UCameraStateComponent::SetChargeFOVProgress(float Progress)
{
    if (!CameraComponent || !Charge_Now || Dash_Now || !FMath::IsFinite(Progress))
    {
        return;
    }

    if (!ChargeStartFOV.IsSet())
    {
        ChargeStartFOV = CameraComponent->FieldOfView;
    }
    const float Alpha = FMath::Clamp(Progress, 0.0f, 1.0f);
    ChargeFOVProgress = Alpha;
    FOVVelocity = 0.0f;
    CameraComponent->SetFieldOfView(Alpha >= 1.0f
        ? ChargeSettings.TargetFOV
        : FMath::Lerp(ChargeStartFOV.GetValue(), ChargeSettings.TargetFOV, Alpha));
}

void UCameraStateComponent::SetDashNow(bool bNewDash)
{
    Dash_Now = bNewDash;
    if (bNewDash)
    {
        SetChargeNow(false);
    }
}

const FCameraStateSettings& UCameraStateComponent::GetCurrentCameraSettings() const
{
    // 優先順位：Dash > Charge > Normal
    if (Dash_Now)
    {
        return DashSettings;
    }

    if (Charge_Now)
    {
        return ChargeSettings;
    }

    return NormalSettings;
}

float UCameraStateComponent::SmoothDampFloat(
    float Current,
    float Target,
    float& CurrentVelocity,
    float SmoothTime,
    float DeltaTime
)
{
    SmoothTime = FMath::Max(0.0001f, SmoothTime);

    const float Omega = 2.0f / SmoothTime;
    const float X = Omega * DeltaTime;
    const float Exp = 1.0f / (1.0f + X + 0.48f * X * X + 0.235f * X * X * X);

    const float Change = Current - Target;
    const float Temp = (CurrentVelocity + Omega * Change) * DeltaTime;

    CurrentVelocity = (CurrentVelocity - Omega * Temp) * Exp;

    float Output = Target + (Change + Temp) * Exp;

    // 目標値を通り過ぎないように補正
    if ((Target - Current > 0.0f) == (Output > Target))
    {
        Output = Target;
        CurrentVelocity = 0.0f;
    }

    return Output;
}

#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"

void UCameraStateComponent::UpdateMotionCamera(float Dt)
{
    APawn* Fish = Cast<APawn>(GetOwner());
    if (!CameraComponent || !Fish || Dt <= SMALL_NUMBER) return;
    APlayerController* PC = Cast<APlayerController>(Fish->GetController());
    const bool bLocal = PC && PC->IsLocalController() && !HookModifier;
    const bool bViewingFish = bLocal && PC->GetViewTarget() == Fish;
    if (bLocal && bTrackingMotion)
    {
        // The impact camera samples the pawn camera while it owns the view.
        // Preserve its additive pose and discard motion accumulated during the stop.
        const auto* Impact = bViewingFish ? nullptr : PC->FindComponentByClass<UCombatImpactComponent>();
        if ((Impact && Impact->IsShowingImpactFor(Fish))
            || (bViewingFish && UCombatHitStopSubsystem::IsActorInHitStop(Fish)))
        {
            PreviousYaw = Fish->GetActorRotation().Yaw;
            PreviousVelocity = Fish->GetVelocity();
            return;
        }
    }
    if (!bViewingFish)
    {
        if (bTrackingMotion) CameraComponent->ClearAdditiveOffset();
        bTrackingMotion = false;
        SustainedTurnSeconds = 0;
        SustainedTurnDirection = 0;
        BankAngle = DashWeight = ChargeWeight = 0;
        return;
    }

    const FVector Velocity = Fish->GetVelocity();
    const float Yaw = Fish->GetActorRotation().Yaw;
    const float Turn = bTrackingMotion ? FMath::FindDeltaAngleDegrees(PreviousYaw, Yaw) / Dt : 0;
    const FVector Acceleration = bTrackingMotion ? (Velocity - PreviousVelocity) / Dt : FVector::ZeroVector;
    PreviousVelocity = Velocity;
    PreviousYaw = Yaw;
    bTrackingMotion = true;

    const float Alpha = 1.f - FMath::Exp(-Response * Dt);
    const float Charge = Charge_Now && !Dash_Now ? ChargeFOVProgress.Get(1.f) : 0.f;
    ChargeWeight = FMath::Lerp(ChargeWeight, Charge, Alpha);
    DashWeight = FMath::Lerp(DashWeight, Dash_Now ? 1.f : 0.f, Alpha);
    const FRotator View = CameraComponent->GetComponentRotation();
    const double Side = FVector::DotProduct(Acceleration, FRotator(0,Yaw,0).RotateVector(FVector::RightVector));
    // Ignore yaw jitter and restart the ease when the turn reverses.
    const int32 Direction = FMath::Abs(Turn) > 8.f ? (Turn > 0.f ? 1 : -1) : 0;
    if (Direction != SustainedTurnDirection || Direction == 0)
    {
        SustainedTurnSeconds = 0.f;
        SustainedTurnDirection = Direction;
    }
    if (Direction != 0)
    {
        SustainedTurnSeconds += Dt;
    }

    const float Progress = FMath::Clamp((SustainedTurnSeconds - SustainedTurnDelay)
        / FMath::Max(0.01f, SustainedTurnRiseSeconds), 0.f, 1.f);
    const float ExtraBank = SustainedTurnExtraDegrees * Progress * (2.f - Progress);
    const float Lean = (TurnBank + ExtraBank) * FMath::Clamp(Turn / 160.f,-1.f,1.f)
        + AccelerationBank * FMath::Clamp(float(Side / 3500.),-1.f,1.f);
    BankAngle = FMath::Lerp(BankAngle, Lean * FMath::Lerp(1.f, ChargeMultiplier, ChargeWeight), Alpha);

    const FVector Offset = -Velocity.GetSafeNormal() * DashLag * DashWeight - FVector::UpVector * ChargeDrop * ChargeWeight;
    const float PitchCorrection = -View.Pitch * ChargeLevel * ChargeWeight;
    CameraComponent->ClearAdditiveOffset();
    CameraComponent->AddAdditiveOffset(FTransform(FRotator(PitchCorrection,0,BankAngle),View.UnrotateVector(Offset)),0.f);
}
