#include "FishItemRelevance.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Components/SphereComponent.h"
#include "Engine/CollisionProfile.h"

void UFishItemRelevance::RefreshViewers()
{
    if (LastFrame == GFrameCounter) return;
    LastFrame = GFrameCounter;
    Viewers.Reset();
    UWorld* World = GetWorld();

    // The server must keep pickups moving near AI and remote fish, too.
    if (World->GetNetMode() != NM_Client)
    {
        for (TActorIterator<APawn> It(World); It; ++It)
        {
            Viewers.Add(It->GetActorLocation());
        }
    }
    for (auto It = World->GetPlayerControllerIterator(); It; ++It)
    {
        APlayerController* PC = It->Get();
        if (!PC || !PC->IsLocalController()) continue;
        if (APawn* Pawn = PC->GetPawn()) Viewers.Add(Pawn->GetActorLocation());
        FVector Eye;
        FRotator Rotation;
        PC->GetPlayerViewPoint(Eye, Rotation);
        Viewers.Add(Eye);
    }
}

bool UFishItemRelevance::ShouldAnimateCollectItem(const AActor* Item, float RangeCm)
{
    if (!Item || !Item->GetWorld() || RangeCm <= 0.f) return true;
    auto* Cache = Item->GetWorld()->GetSubsystem<UFishItemRelevance>();
    if (!Cache) return true;
    Cache->RefreshViewers();
    const double RadiusSquared = FMath::Square(double(RangeCm));
    const FVector Location = Item->GetActorLocation();
    for (const FVector& Viewer : Cache->Viewers)
    {
        if (FVector::DistSquared(Viewer, Location) < RadiusSquared) return true;
    }
    return Cache->Viewers.IsEmpty();
}


void UFishItemRelevance::ConfigureFishPickup(AActor* Item)
{
    if (!Item) return;
    auto* Sphere = Item->FindComponentByClass<USphereComponent>();
    if (!Sphere) return;

    // Only fish body capsules use Pawn. Ignore item spheres and attack volumes.
    FCollisionResponseContainer Responses(ECR_Ignore);
    Responses.SetResponse(ECC_Pawn, ECR_Overlap);
    Sphere->SetCollisionProfileName(UCollisionProfile::CustomCollisionProfileName, false);
    Sphere->SetCollisionResponseToChannels(Responses);
}


