#include "CombatImpactComponent.h"
#include "CombatHitStopSubsystem.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformTime.h"

namespace
{
UCombatImpactComponent* FindPlayerImpact(APawn& Pawn)
{
    const auto* Controller = Cast<APlayerController>(Pawn.GetController());
    return Controller ? Controller->FindComponentByClass<UCombatImpactComponent>() : nullptr;
}

FVector GetKnockbackDirection(const APawn& Victim, const APawn& Attacker)
{
    const FVector Away = Victim.GetActorLocation() - Attacker.GetActorLocation();
    if (Away.SizeSquared2D() > 1.0)
    {
        return Away.GetSafeNormal2D();
    }

    const FVector Forward = Attacker.GetActorForwardVector().GetSafeNormal2D();
    return Forward.IsNearlyZero() ? Attacker.GetActorRightVector().GetSafeNormal2D() : Forward;
}
}

UCombatImpactComponent::UCombatImpactComponent()
{
    SetIsReplicatedByDefault(true);
    PrimaryComponentTick.bCanEverTick = true;
    PrimaryComponentTick.bStartWithTickEnabled = false;
    PrimaryComponentTick.TickGroup = TG_PostPhysics;
}

void UCombatImpactComponent::ReportCombatImpact(AActor* Victim, AActor* Attacker, bool bFinishingHit)
{
    PresentImpact(Victim, Attacker, bFinishingHit, -1.0);
}

void UCombatImpactComponent::ReportDamageImpact(AActor* Victim, AActor* Attacker, double Damage, double HealthBeforeHit)
{
    if (!FMath::IsFinite(Damage) || !FMath::IsFinite(HealthBeforeHit) || Damage <= 0.0 || HealthBeforeHit <= 0.0)
    {
        return;
    }
    const double AppliedDamage = FMath::Min(Damage, HealthBeforeHit);
    PresentImpact(Victim, Attacker, Damage >= HealthBeforeHit, AppliedDamage);
}

void UCombatImpactComponent::PresentImpact(AActor* Victim, AActor* Attacker, bool bFinishingHit, double AppliedDamage)
{
    auto* VictimPawn = Cast<APawn>(Victim);
    auto* AttackerPawn = Cast<APawn>(Attacker);
    if (!IsValid(VictimPawn) || !IsValid(AttackerPawn) || VictimPawn == AttackerPawn ||
        !VictimPawn->HasAuthority() || VictimPawn->GetWorld() != AttackerPawn->GetWorld())
    {
        return;
    }

    auto* Sender = FindPlayerImpact(*AttackerPawn);
    auto* Receiver = FindPlayerImpact(*VictimPawn);
    const UCombatImpactComponent* Settings = Sender ? Sender : Receiver;
    if (!Settings)
    {
        Settings = GetDefault<UCombatImpactComponent>();
    }
    const float FullDuration = bFinishingHit ? Settings->KnockoutSeconds : Settings->HitSeconds;
    const float DamageWeight = AppliedDamage < 0.0 ? 1.0f :
        FMath::Clamp(static_cast<float>(AppliedDamage / FMath::Max(1.0f, Settings->DamageForFullHitStop)), 0.0f, 1.0f);
    const float LightMultiplier = FMath::Clamp(Settings->LightHitDurationMultiplier, 0.05f, 1.0f);
    const float MinimumDuration = bFinishingHit
        ? FMath::Min(FullDuration, FMath::Max(FullDuration * LightMultiplier, Settings->HitSeconds))
        : FullDuration * LightMultiplier;
    const float Duration = FMath::Max(0.01f, FMath::Lerp(MinimumDuration, FullDuration, DamageWeight));
    const float TimeScale = FMath::Clamp(Settings->HitTimeScale, 0.001f, 1.0f);
    const float KnockbackSpeed = Settings->KnockbackSpeed * Settings->KnockbackMultiplier;
    const FVector Knockback = bFinishingHit ? FVector::ZeroVector :
        GetKnockbackDirection(*VictimPawn, *AttackerPawn) * KnockbackSpeed;
    if (auto* Stop = VictimPawn->GetWorld()->GetSubsystem<UCombatHitStopSubsystem>())
    {
        Stop->Apply(VictimPawn, Duration, TimeScale, Knockback);
        Stop->Apply(AttackerPawn, Duration, TimeScale);
    }

    if (Sender)
    {
        Sender->ClientPresentCombatImpact(VictimPawn, AttackerPawn, bFinishingHit, Duration);
    }
    if (Receiver)
    {
        Receiver->ClientPresentCombatImpact(VictimPawn, AttackerPawn, bFinishingHit, Duration);
    }
}

void UCombatImpactComponent::ClientPresentCombatImpact_Implementation(APawn* Victim, APawn* Attacker, bool bFinishingHit,
                                                                     float Duration)
{
    auto* Controller = Cast<APlayerController>(GetOwner());
    if (!Controller || !Controller->IsLocalController() || !Controller->PlayerCameraManager)
    {
        return;
    }

    if (GetWorld()->GetNetMode() == NM_Client)
    {
        if (auto* Stop = GetWorld()->GetSubsystem<UCombatHitStopSubsystem>())
        {
            Stop->Apply(Victim, Duration, 1.0f);
            Stop->Apply(Attacker, Duration, 1.0f);
        }
    }

    if (!Controller->GetPawn() || (Controller->GetPawn() != Attacker && Controller->GetPawn() != Victim))
    {
        return;
    }

    const bool bSideView = bFinishingHit && IsValid(Attacker) && IsValid(Victim);
    if (bUsingSideView && !bSideView)
    {
        return;
    }

    bStrongImpact = bFinishingHit;
    bAttackFocus = !bSideView && Controller->GetPawn() == Attacker;
    StartCamera(*Controller, Attacker, Victim, Duration, bSideView);
}

bool UCombatImpactComponent::IsShowingImpactFor(const AActor* Target) const
{
    const APlayerController* PC = Cast<APlayerController>(GetOwner());
    return PC && ImpactCamera && PC->GetViewTarget() == ImpactCamera && PreviousTarget.Get() == Target;
}

double UCombatImpactComponent::GetKnockoutCameraRemaining(APlayerController* Controller)
{
    const auto* Impact = Controller ? Controller->FindComponentByClass<UCombatImpactComponent>() : nullptr;
    return Impact && Impact->bUsingSideView
        ? FMath::Max(0.0, Impact->StartedAt + Impact->CameraDuration - FPlatformTime::Seconds())
        : 0.0;
}

FMinimalViewInfo UCombatImpactComponent::BuildSideView(APlayerController& Controller, APawn& Attacker, APawn& Victim) const
{
    FMinimalViewInfo View = StartView;
    View.FOV = 65.0f;
    const FVector Center = (Attacker.GetActorLocation() + Victim.GetActorLocation()) * 0.5 + FVector(0, 0, 24);
    FVector Between = Victim.GetActorLocation() - Attacker.GetActorLocation();
    if (Between.SizeSquared2D() < 1.0)
    {
        Between = Attacker.GetActorForwardVector();
    }
    FVector Side = FVector::CrossProduct(FVector::UpVector, Between).GetSafeNormal();
    if (Side.IsNearlyZero())
    {
        Side = Attacker.GetActorRightVector().GetSafeNormal2D();
    }
    if (FVector::DotProduct(Side, StartView.Location - Center) < 0)
    {
        Side *= -1;
    }

    int32 Width = 0;
    int32 Height = 0;
    Controller.GetViewportSize(Width, Height);
    const double Aspect = Height > 0 ? static_cast<double>(Width) / Height : 16.0 / 9.0;
    const double HalfFov = FMath::Tan(FMath::DegreesToRadians(View.FOV * 0.5));
    const double FramingExtent = FMath::Max(Between.Size2D() * 0.5 + 125,
                                           (FMath::Abs(Between.Z) * 0.5 + 100) * Aspect);
    const double Distance = FMath::Max(260.0, FramingExtent / HalfFov);
    const FVector Elevation(0, 0, Distance * 0.11);
    FVector Candidate = Center + Side * Distance + Elevation;
    FCollisionQueryParams Query(SCENE_QUERY_STAT(CombatImpactCamera), false, &Attacker);
    Query.AddIgnoredActor(&Victim);
    FHitResult Obstruction;
    if (GetWorld()->LineTraceSingleByChannel(Obstruction, Center, Candidate, ECC_Visibility, Query))
    {
        const FVector Opposite = Center - Side * Distance + Elevation;
        if (!GetWorld()->LineTraceTestByChannel(Center, Opposite, ECC_Visibility, Query))
        {
            Candidate = Opposite;
        }
    }
    View.Location = Candidate;
    View.Rotation = (Center - Candidate).Rotation();
    return View;
}

void UCombatImpactComponent::StartCamera(APlayerController& Controller, APawn* Attacker, APawn* Victim,
                                         float Duration, bool bSideView)
{
    if (!ImpactCamera)
    {
        PreviousTarget = Controller.GetViewTarget();
        ImpactCamera = GetWorld()->SpawnActor<ACameraActor>();
        if (!ImpactCamera)
        {
            return;
        }
        ImpactCamera->GetCameraComponent()->SetConstraintAspectRatio(false);
    }

    StartView = Controller.PlayerCameraManager->GetCameraCachePOV();
    auto* Lens = ImpactCamera->GetCameraComponent();
    Lens->PostProcessSettings = StartView.PostProcessSettings;
    Lens->PostProcessSettings.bOverride_MotionBlurAmount = true;
    Lens->PostProcessSettings.MotionBlurAmount = 0;
    Lens->SetPostProcessBlendWeight(1.0f);
    if (bSideView)
    {
        SideView = BuildSideView(Controller, *Attacker, *Victim);
    }

    bUsingSideView = bSideView;
    StartedAt = FPlatformTime::Seconds();
    CameraDuration = Duration;
    ImpactCamera->SetActorLocationAndRotation(StartView.Location, StartView.Rotation);
    Lens->SetFieldOfView(StartView.FOV);
    Controller.SetViewTarget(ImpactCamera);
    SetComponentTickEnabled(true);
}

void UCombatImpactComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* TickFunction)
{
    Super::TickComponent(DeltaTime, TickType, TickFunction);
    auto* Controller = Cast<APlayerController>(GetOwner());
    if (!Controller || !ImpactCamera || Controller->GetViewTarget() != ImpactCamera)
    {
        StopCamera(Controller);
        return;
    }

    const double Elapsed = FPlatformTime::Seconds() - StartedAt;
    if (Elapsed >= CameraDuration)
    {
        StopCamera(Controller);
        return;
    }

    FMinimalViewInfo View = StartView;
    if (bUsingSideView)
    {
        const float BlendSum = SideCameraEnterSeconds + SideCameraReturnSeconds;
        const float BlendScale = BlendSum > CameraDuration ? CameraDuration / BlendSum : 1.0f;
        const auto Progress = [BlendScale](double Seconds, float BlendSeconds)
        {
            return BlendSeconds > 0.0f
                ? FMath::Clamp(static_cast<float>(Seconds / (BlendSeconds * BlendScale)), 0.0f, 1.0f)
                : 1.0f;
        };
        const float Enter = Progress(Elapsed, SideCameraEnterSeconds);
        const float Leave = Progress(CameraDuration - Elapsed, SideCameraReturnSeconds);
        View.BlendViewInfo(SideView, FMath::InterpEaseInOut(0.0f, 1.0f, FMath::Min(Enter, Leave), 2.0f));
    }
    else if (AActor* Target = PreviousTarget.Get())
    {
        Target->CalcCamera(DeltaTime, View);
        if (bAttackFocus && View.ProjectionMode == ECameraProjectionMode::Perspective)
        {
            const float Progress = static_cast<float>(Elapsed / CameraDuration);
            const float Ramp = 1.0f - FMath::Abs(2.0f * Progress - 1.0f);
            const float Weight = FMath::SmoothStep(0.0f, 1.0f, Ramp);
            const FVector Forward = View.Rotation.Vector();
            FCollisionQueryParams Query(SCENE_QUERY_STAT(CombatImpactFocus), false, Target);
            FHitResult Obstruction;
            const FVector Endpoint = View.Location + Forward * AttackCameraAdvance;
            const bool bBlocked = GetWorld()->LineTraceSingleByChannel(
                Obstruction, View.Location, Endpoint, ECC_Visibility, Query);
            const float SafeAdvance = bBlocked ? FMath::Max(0.0f, Obstruction.Distance - 5.0f) : AttackCameraAdvance;
            View.Location += Forward * SafeAdvance * Weight;
            View.FOV = FMath::Max(5.0f, View.FOV - AttackFovReduction * Weight);
        }
    }

    const double Envelope = 1.0 - Elapsed / CameraDuration;
    const double Strength = (bStrongImpact ? KnockoutShakeDegrees : HitShakeDegrees) * Envelope;
    View.Rotation.Pitch += FMath::Sin(Elapsed * 180) * Strength;
    View.Rotation.Yaw += FMath::Sin(Elapsed * 137) * Strength;
    ImpactCamera->SetActorLocationAndRotation(View.Location, View.Rotation);
    ImpactCamera->GetCameraComponent()->SetFieldOfView(View.FOV);
}

void UCombatImpactComponent::StopCamera(APlayerController* Controller)
{
    if (ImpactCamera)
    {
        if (Controller && Controller->GetViewTarget() == ImpactCamera)
        {
            AActor* Target = PreviousTarget.Get();
            Controller->SetViewTarget(Target ? Target : static_cast<AActor*>(Controller));
        }
        ImpactCamera->Destroy();
        ImpactCamera = nullptr;
    }
    PreviousTarget.Reset();
    bUsingSideView = false;
    bAttackFocus = false;
    SetComponentTickEnabled(false);
}

void UCombatImpactComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    StopCamera(Cast<APlayerController>(GetOwner()));
    Super::EndPlay(EndPlayReason);
}
