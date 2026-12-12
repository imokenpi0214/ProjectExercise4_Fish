#include "SafeZoneWavesComponent.h"

#include "Components/BoxComponent.h"
#include "Components/DecalComponent.h"
#include "Engine/DecalActor.h"
#include "Engine/World.h"
#include "Materials/MaterialInstanceDynamic.h"

void USafeZoneWavesComponent::BeginPlay()
{
    Super::BeginPlay();

    AActor* Zone = GetOwner();
    auto* Bounds = Zone ? Zone->FindComponentByClass<UBoxComponent>() : nullptr;
    if (!Bounds || !WaveMaterial || Zone->GetNetMode() == NM_DedicatedServer)
    {
        return;
    }

    const FVector Extent = Bounds->GetScaledBoxExtent();
    const float ExtraHalfDepth = ProjectionBelowZone * 0.5f;
    const double VisibleHalfDepth = Extent.Z + ExtraHalfDepth;
    // Keep the engine's decal edge fade beyond the material's visible height.
    const double RasterHalfDepth = VisibleHalfDepth * (4.0 / 3.0) + 1.0;
    const FVector ZoneUp = Bounds->GetUpVector();
    const FVector ZoneCenter = Bounds->GetComponentLocation();
    const FQuat ProjectionRotation = Bounds->GetComponentQuat() * FRotator(-90.0, 0.0, 0.0).Quaternion();
    const FVector ProjectionCenter = ZoneCenter - ZoneUp * ExtraHalfDepth;
    FActorSpawnParameters Spawn;
    Spawn.Owner = Zone;
    WaveProjector = Zone->GetWorld()->SpawnActor<ADecalActor>(
        ProjectionCenter, FRotator::ZeroRotator, Spawn);
    if (!WaveProjector)
    {
        return;
    }

    auto* Decal = WaveProjector->GetDecal();
    // Decal X is the projection depth. Decal Y and Z follow the box's Y and X edges.
    Decal->DecalSize = FVector(RasterHalfDepth, Extent.Y, Extent.X);
    WaveProjector->AttachToComponent(Bounds, FAttachmentTransformRules::KeepWorldTransform);
    // Set the world pose explicitly because ADecalActor's native root has a default rotation.
    Decal->SetWorldLocationAndRotation(ProjectionCenter, ProjectionRotation);
    Decal->SetFadeScreenSize(0.0f);
    Decal->SetDecalMaterial(WaveMaterial);

    auto* Material = Decal->CreateDynamicMaterialInstance();
    const double Angle = FMath::DegreesToRadians(DirectionAngle);
    Material->SetVectorParameterValue(TEXT("Direction"), FLinearColor(FMath::Cos(Angle), FMath::Sin(Angle), 0.0f));
    Material->SetScalarParameterValue(TEXT("WaveSpacing"), WaveSpacing);
    Material->SetScalarParameterValue(TEXT("LineWidth"), LineWidth);
    Material->SetScalarParameterValue(TEXT("WaveSpeed"), WaveSpeed);
    Material->SetScalarParameterValue(TEXT("WaveOpacity"), WaveOpacity);
    Material->SetVectorParameterValue(TEXT("ZoneCenter"), FLinearColor(ZoneCenter.X, ZoneCenter.Y, ZoneCenter.Z));
    Material->SetVectorParameterValue(TEXT("ZoneUp"), FLinearColor(ZoneUp.X, ZoneUp.Y, ZoneUp.Z));
    Material->SetScalarParameterValue(TEXT("ZoneHalfHeight"), Extent.Z);
    Material->SetScalarParameterValue(TEXT("FloorAllowance"), ProjectionBelowZone);
}

void USafeZoneWavesComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (IsValid(WaveProjector))
    {
        WaveProjector->Destroy();
    }
    Super::EndPlay(EndPlayReason);
}
