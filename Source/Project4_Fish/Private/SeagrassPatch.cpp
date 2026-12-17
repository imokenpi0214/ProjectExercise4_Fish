#include "SeagrassPatch.h"

#include "Components/BoxComponent.h"
#include "Components/BillboardComponent.h"
#include "Components/DecalComponent.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "UObject/ConstructorHelpers.h"

ASeagrassPatch::ASeagrassPatch()
{
    bReplicates = false;
    PrimaryActorTick.bCanEverTick = false;

    Bounds = CreateDefaultSubobject<UBoxComponent>(TEXT("GrowthBounds"));
    SetRootComponent(Bounds);
    Bounds->SetBoxExtent(FVector(420.0, 285.0, 90.0));
    Bounds->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Bounds->SetGenerateOverlapEvents(false);
    Bounds->SetCanEverAffectNavigation(false);

    Blades = CreateDefaultSubobject<UHierarchicalInstancedStaticMeshComponent>(TEXT("Blades"));
    NearBlades = CreateDefaultSubobject<UHierarchicalInstancedStaticMeshComponent>(TEXT("NearBlades"));
    for (auto* Batch : {Blades.Get(), NearBlades.Get()})
    {
        Batch->SetupAttachment(Bounds);
        Batch->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Batch->SetGenerateOverlapEvents(false);
        Batch->SetCanEverAffectNavigation(false);
        Batch->SetCastShadow(false);
        Batch->SetReceivesDecals(false);
        Batch->bSelectable = false;
        Batch->bHasPerInstanceHitProxies = false;
    }

#if WITH_EDITORONLY_DATA
    bRunConstructionScriptOnDrag = false;
    SelectionHandle = CreateEditorOnlyDefaultSubobject<UBillboardComponent>(TEXT("SelectionHandle"));
    if (SelectionHandle)
    {
        static ConstructorHelpers::FObjectFinderOptional<UTexture2D> Icon(TEXT("/Engine/EditorResources/S_Note.S_Note"));
        SelectionHandle->SetupAttachment(Bounds);
        SelectionHandle->SetSprite(Icon.Get());
        SelectionHandle->SetRelativeLocation(FVector(0, 0, 65));
        SelectionHandle->SetRelativeScale3D(FVector(.65));
        SelectionHandle->SetHiddenInGame(true);
    }
#endif

    GroundTint = CreateDefaultSubobject<UDecalComponent>(TEXT("GroundTint"));
    GroundTint->SetupAttachment(Bounds);
    GroundTint->SetRelativeRotation(FRotator(-90.0, 0.0, 0.0));
    GroundTint->SetUsingAbsoluteScale(true);
}

void ASeagrassPatch::OnConstruction(const FTransform& Transform)
{
    Super::OnConstruction(Transform);
    if (GetWorld() && !GetWorld()->IsGameWorld())
    {
        RebuildPatch();
    }
}

void ASeagrassPatch::BeginPlay()
{
    Super::BeginPlay();
    if (GetNetMode() == NM_DedicatedServer)
    {
        return;
    }
    if (!bHasBalancedDensityLayout || Blades->GetInstanceCount() + NearBlades->GetInstanceCount() == 0)
    {
        RebuildPatch();
        return;
    }
    UpdateMaterials();
}

bool ASeagrassPatch::FindGround(const FVector& Candidate, FHitResult& Hit) const
{
    const FVector Vertical(0.0, 0.0, Bounds->GetScaledBoxExtent().Z);
    const FVector Start = Candidate + Vertical;
    const FVector End = Candidate - Vertical;
    FCollisionQueryParams Query(SCENE_QUERY_STAT(SeagrassGround), true, this);
    if (!IsValid(GroundActor))
    {
        return GetWorld()->LineTraceSingleByChannel(Hit, Start, End, ECC_Visibility, Query);
    }

    bool bFoundSurface = false;
    double Distance = TNumericLimits<double>::Max();
    TInlineComponentArray<UPrimitiveComponent*> Components(GroundActor);
    for (auto* Component : Components)
    {
        FHitResult Surface;
        if (Component->IsQueryCollisionEnabled() && Component->LineTraceComponent(Surface, Start, End, Query) &&
            Surface.Distance < Distance)
        {
            Hit = Surface;
            Distance = Surface.Distance;
            bFoundSurface = true;
        }
    }
    return bFoundSurface;
}

void ASeagrassPatch::RebuildPatch()
{
    if (!GetWorld() || GetNetMode() == NM_DedicatedServer)
    {
        return;
    }
    for (auto* Batch : {Blades.Get(), NearBlades.Get()})
    {
        Batch->ClearInstances();
        Batch->SetStaticMesh(BladeMesh);
    }
    bHasBalancedDensityLayout = true;
    UpdateMaterials();
    if (!BladeMesh)
    {
        return;
    }

    const FVector Extent = Bounds->GetScaledBoxExtent();
    constexpr double MinimumSpacing = 4.0;
    const int32 Budget = FMath::Clamp(MaxBlades, 1, 30000);
    const double Step = FMath::Max3<double>(MinimumSpacing, Spacing,
        FMath::Sqrt(4.0 * Extent.X * Extent.Y / Budget));
    const int32 Columns = FMath::Clamp(FMath::CeilToInt(2.0 * Extent.X / Step), 1, Budget);
    const int32 Rows = FMath::Clamp(FMath::CeilToInt(2.0 * Extent.Y / Step), 1, Budget);
    const double Yaw = GetActorRotation().Yaw;
    const double Blend = FMath::Clamp<double>(EdgeBlend, 0.05, 0.95);
    const double MeshHeight = BladeMesh->GetBounds().BoxExtent.Z * 2.0;
    const double ExtraHeightScale = SurfaceAllowance / FMath::Max(MeshHeight, 1.0);
    FRandomStream Random(Seed);
    TArray<FTransform> PersistentInstances;
    TArray<FTransform> NearInstances;
    PersistentInstances.Reserve(Budget / 2);
    NearInstances.Reserve(Budget / 2);
    int32 Planted = 0;
    for (int32 Row = 0; Row < Rows && Planted < Budget; ++Row)
    {
        for (int32 Column = 0; Column < Columns && Planted < Budget; ++Column)
        {
            const double X = 2.0 * (Column + Random.FRandRange(0.12f, 0.88f)) / Columns - 1.0;
            const double Y = 2.0 * (Row + Random.FRandRange(0.12f, 0.88f)) / Rows - 1.0;
            const double Interior = 1.0 - FVector2D(X, Y).Size();
            if (Interior < Blend)
            {
                continue;
            }
            const FVector Offset(X * Extent.X, Y * Extent.Y, 0.0);
            const FVector Candidate = GetActorLocation() + Offset.RotateAngleAxis(Yaw, FVector::UpVector);
            FHitResult Surface;
            if (!FindGround(Candidate, Surface) || Surface.ImpactNormal.Z < MinimumGroundNormalZ)
            {
                continue;
            }

            const FVector Root = Surface.ImpactPoint + Surface.ImpactNormal * RootOffset;
            const FQuat SurfaceRotation = FQuat::FindBetweenNormals(FVector::UpVector, Surface.ImpactNormal);
            const FQuat BladeRotation(FVector::UpVector, Random.FRandRange(0.0f, UE_TWO_PI));
            const double Width = Random.FRandRange(0.75f, 1.28f) * BladeWidthScale;
            const double Height = Random.FRandRange(0.70f, 1.30f) * BladeHeightScale + ExtraHeightScale;
            // Keep two diagonally opposite cells in each 2 x 2 block at distance.
            const uint32 Block = HashCombineFast(GetTypeHash(Row / 2), GetTypeHash(Column / 2));
            const int32 Diagonal = HashCombineFast(GetTypeHash(Seed), Block) & 1u;
            auto& Batch = ((Row + Column) & 1) == Diagonal ? PersistentInstances : NearInstances;
            Batch.Emplace(SurfaceRotation * BladeRotation, Root, FVector(Width, Width, Height));
            ++Planted;
        }
    }
    Blades->AddInstances(PersistentInstances, false, true);
    NearBlades->AddInstances(NearInstances, false, true);
}

void ASeagrassPatch::UpdateMaterials()
{
    const int32 FadeStart = FMath::Clamp(FullDensityDistance, 0, DrawDistance - 2);
    const int32 FadeEnd = FMath::Clamp(ReducedDensityDistance, FadeStart + 1, DrawDistance - 1);
    Blades->SetCullDistances(FMath::Max(DrawDistance * 3 / 4, FadeEnd), DrawDistance);
    NearBlades->SetCullDistances(FadeStart, FadeEnd);
    Blades->SetBoundsScale(1.8f);
    NearBlades->SetBoundsScale(1.8f);
    if (BladeMaterial)
    {
        auto* Wind = UMaterialInstanceDynamic::Create(BladeMaterial, this);
        const double Angle = FMath::DegreesToRadians(static_cast<double>(WindAngle));
        Wind->SetVectorParameterValue(TEXT("WindDirection"), FLinearColor(FMath::Cos(Angle), FMath::Sin(Angle), 0.0));
        Wind->SetScalarParameterValue(TEXT("WindSpeed"), WindSpeed);
        Wind->SetScalarParameterValue(TEXT("WindBend"), WindBend);
        Wind->SetScalarParameterValue(TEXT("WindWavelength"), WindWavelength);
        Wind->SetVectorParameterValue(TEXT("BladeColor"), BladeColor);
        Wind->SetVectorParameterValue(TEXT("BladeTipColor"), BladeTipColor);
        Wind->SetScalarParameterValue(TEXT("ShadowFill"), BladeBrightness);
        Wind->SetScalarParameterValue(TEXT("FullDensityDistance"), FadeStart);
        Wind->SetScalarParameterValue(TEXT("ReducedDensityDistance"), FadeEnd);
        Wind->SetScalarParameterValue(TEXT("FarBladeWidthMultiplier"), FarBladeWidthMultiplier);
        Blades->SetMaterial(0, Wind);
        NearBlades->SetMaterial(0, Wind);
    }

    // The downward projector's local Z and Y span the box's X and Y axes.
    // Use the same world-sized footprint as the blades, without inheriting scale again.
    GroundTint->SetAbsolute(false, false, true);
    GroundTint->SetWorldScale3D(FVector::OneVector);
    const FVector Extent = Bounds->GetScaledBoxExtent();
    GroundTint->DecalSize = FVector(Extent.Z, Extent.Y, Extent.X);
    GroundTint->MarkRenderStateDirty();
    if (GroundMaterial)
    {
        GroundTint->SetDecalMaterial(GroundMaterial);
        if (auto* Tint = GroundTint->CreateDynamicMaterialInstance())
        {
            Tint->SetScalarParameterValue(TEXT("EdgeBlend"), EdgeBlend);
            Tint->SetScalarParameterValue(TEXT("TintOpacity"), GroundTintOpacity);
            Tint->SetVectorParameterValue(TEXT("GroundColor"), GroundColor);
        }
    }
}
