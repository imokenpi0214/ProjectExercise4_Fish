#include "FishStartSlots.h"
#include "Engine/TargetPoint.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/Controller.h"

void UFishStartSlots::AssignStart(APawn& Fish)
{
    if (!bCollected)
    {
        for (TActorIterator<ATargetPoint> It(GetWorld()); It; ++It)
        {
            if (It->ActorHasTag(TEXT("FishAIStart"))) Available.Add(*It);
        }
        bCollected = true;
    }

    while (!Available.IsEmpty())
    {
        const int32 Index = FMath::RandHelper(Available.Num());
        ATargetPoint* Slot = Available[Index].Get();
        Available.RemoveAtSwap(Index, 1, false);
        if (!Slot) continue;
        Fish.SetActorLocationAndRotation(Slot->GetActorLocation(), Slot->GetActorRotation(), false, nullptr, ETeleportType::TeleportPhysics);
        if (AController* Controller = Fish.GetController()) Controller->SetControlRotation(Slot->GetActorRotation());
        return;
    }
}

bool UFishStartSlots::ReturnFishToStart(APawn* Fish, AActor* Start)
{
    if (!IsValid(Fish) || !Fish->HasAuthority() || !IsValid(Start))
    {
        return false;
    }

    const FRotator Facing = Start->GetActorRotation();
    if (!Fish->SetActorLocationAndRotation(Start->GetActorLocation(), Facing, false, nullptr, ETeleportType::TeleportPhysics))
    {
        return false;
    }

    if (AController* Controller = Fish->GetController())
    {
        Controller->SetControlRotation(Facing);
        if (Controller->IsPlayerController() && !Controller->IsLocalController())
        {
            Controller->ClientSetRotation(Facing);
        }
    }
    Fish->ForceNetUpdate();
    return true;
}
