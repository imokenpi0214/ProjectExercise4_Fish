#include "FishMovementLibrary.h"

#include "AIController.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"

void UFishMovementLibrary::StopMovementCompletely(ACharacter* Character)
{
    if (!IsValid(Character) || (!Character->HasAuthority() && !Character->IsLocallyControlled()))
    {
        return;
    }

    if (Character->HasAuthority())
    {
        if (AAIController* Controller = Cast<AAIController>(Character->GetController()))
        {
            Controller->StopMovement();
        }
    }

    Character->ConsumeMovementInputVector();
    if (UCharacterMovementComponent* Movement = Character->GetCharacterMovement())
    {
        Movement->StopMovementImmediately();
        Movement->ClearAccumulatedForces();
    }
}

void UFishMovementLibrary::ApplyChargeInertiaSuppression(ACharacter* Character, float SuppressionPercent)
{
    if (!IsValid(Character) || (!Character->HasAuthority() && !Character->IsLocallyControlled())
        || !FMath::IsFinite(SuppressionPercent) || SuppressionPercent <= 0.0f)
    {
        return;
    }

    UCharacterMovementComponent* Movement = Character->GetCharacterMovement();
    if (!Movement)
    {
        return;
    }

    const FVector InitialVelocity = Movement->Velocity;
    const float Remaining = 1.0f - FMath::Clamp(SuppressionPercent, 0.0f, 100.0f) / 100.0f;
    if (Remaining == 0.0f)
    {
        StopMovementCompletely(Character);
    }

    Movement->Velocity = FVector(InitialVelocity.X * Remaining, InitialVelocity.Y * Remaining, InitialVelocity.Z);
    Movement->UpdateComponentVelocity();
}
