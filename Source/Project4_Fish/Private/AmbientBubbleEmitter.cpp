#include "AmbientBubbleEmitter.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"

AAmbientBubbleEmitter::AAmbientBubbleEmitter()
{
    PrimaryActorTick.bCanEverTick = true;
    PrimaryActorTick.bAllowTickOnDedicatedServer = false;
    Mesh = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("BubbleInstances"));
    SetRootComponent(Mesh);
    Mesh->SetMobility(EComponentMobility::Movable);
    Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Mesh->SetGenerateOverlapEvents(false);
    Mesh->SetCanEverAffectNavigation(false);
    Mesh->SetCastShadow(false);
}

void AAmbientBubbleEmitter::Tick(float DeltaSeconds)
{
    Super::Tick(DeltaSeconds);

    InstanceTransforms.Reset();
    const APlayerController* Controller = UGameplayStatics::GetPlayerController(this, 0);
    const APawn* Pawn = Controller && Controller->IsLocalController() ? Controller->GetPawn() : nullptr;
    if (IsValid(Pawn) && BubblesPerSecond > 0.0f)
    {
        SampleVolume(Pawn->GetActorLocation(), GetWorld()->GetTimeSeconds());
    }

    UpdateInstances();
}

void AAmbientBubbleEmitter::SampleVolume(const FVector& Center, double Time)
{
    const FVector Extent = SpawnBoxHalfExtent.GetAbs();
    if (Extent.GetMin() < 1.0)
    {
        return;
    }

    constexpr double MeanLifetime = 5.5;
    const double TargetCount = FMath::Clamp(BubblesPerSecond, 0.0f, 60.0f) * MeanLifetime;
    const FVector Size = 2.0 * Extent;
    const double CellHeight = FMath::Clamp(400.0, Size.Z / 24.0, Size.Z);
    const double ColumnDensity = TargetCount * CellHeight / Size.Z;
    const double TargetColumns = FMath::Max(1.0, ColumnDensity);
    const double ColumnsX = FMath::Clamp(FMath::Sqrt(TargetColumns * Size.X / Size.Y), 1.0, TargetColumns);
    const double ColumnsY = TargetColumns / ColumnsX;
    const FVector CellSize(Size.X / ColumnsX, Size.Y / ColumnsY, CellHeight);
    const FVector Min = Center - Extent;
    const FVector Max = Center + Extent;
    const FIntVector First(
        FMath::FloorToInt(Min.X / CellSize.X), FMath::FloorToInt(Min.Y / CellSize.Y),
        FMath::FloorToInt(Min.Z / CellSize.Z));
    const FIntVector Last(
        FMath::FloorToInt(Max.X / CellSize.X), FMath::FloorToInt(Max.Y / CellSize.Y),
        FMath::FloorToInt(Max.Z / CellSize.Z));

    // World cells have a stable random offset and phase, independent of the player.
    for (int32 Z = First.Z; Z <= Last.Z; ++Z)
    {
        for (int32 Y = First.Y; Y <= Last.Y; ++Y)
        {
            for (int32 X = First.X; X <= Last.X; ++X)
            {
                FRandomStream Random(GetTypeHash(FIntVector(X, Y, Z)));
                if (Random.GetFraction() >= FMath::Min(1.0, ColumnDensity))
                {
                    continue;
                }
                const double OffsetX = Random.GetFraction();
                const double OffsetY = Random.GetFraction();
                const double Lifetime = Random.FRandRange(4.0f, 7.0f);
                const double Phase = FMath::Frac(Time / Lifetime + Random.GetFraction());
                const FVector Position((X + OffsetX) * CellSize.X, (Y + OffsetY) * CellSize.Y,
                    (Z + Phase) * CellSize.Z);
                const double Boundary = (Extent - (Position - Center).GetAbs()).GetMin();
                if (Boundary <= 0.0)
                {
                    continue;
                }

                const double AgeFade = FMath::Clamp(FMath::Min(Phase, 1.0 - Phase) * Lifetime / 0.4, 0.0, 1.0);
                const double EdgeFade = FMath::Clamp(Boundary / 120.0, 0.0, 1.0);
                const double Scale = Random.FRandRange(0.075f, 0.17f) * AgeFade * EdgeFade;
                InstanceTransforms.Emplace(FQuat::Identity, Position, FVector(Scale));
            }
        }
    }
}

void AAmbientBubbleEmitter::UpdateInstances()
{
    const int32 Count = InstanceTransforms.Num();
    while (Mesh->GetInstanceCount() > Count)
    {
        Mesh->RemoveInstance(Mesh->GetInstanceCount() - 1);
    }
    for (int32 Index = Mesh->GetInstanceCount(); Index < Count; ++Index)
    {
        Mesh->AddInstance(InstanceTransforms[Index], true);
    }
    if (Count > 0)
    {
        Mesh->BatchUpdateInstancesTransforms(0, InstanceTransforms, true, true, true);
    }
}




