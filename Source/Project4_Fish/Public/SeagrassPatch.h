#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "SeagrassPatch.generated.h"

class UBoxComponent;
class UBillboardComponent;
class UDecalComponent;
class UHierarchicalInstancedStaticMeshComponent;
class UMaterialInterface;
class UStaticMesh;

UCLASS()
class PROJECT4_FISH_API ASeagrassPatch : public AActor
{
    GENERATED_BODY()

public:
    ASeagrassPatch();
    virtual void OnConstruction(const FTransform& Transform) override;

    UFUNCTION(CallInEditor, Category="Seagrass")
    void RebuildPatch();

protected:
    virtual void BeginPlay() override;

private:
    bool FindGround(const FVector& Candidate, FHitResult& Hit) const;
    void UpdateMaterials();

    UPROPERTY(VisibleAnywhere, Category="Seagrass")
    TObjectPtr<UBoxComponent> Bounds;
    UPROPERTY(VisibleAnywhere, Category="Seagrass")
    TObjectPtr<UHierarchicalInstancedStaticMeshComponent> Blades;
    UPROPERTY(VisibleAnywhere, Category="Seagrass")
    TObjectPtr<UHierarchicalInstancedStaticMeshComponent> NearBlades;
    UPROPERTY()
    bool bHasBalancedDensityLayout = false;
    UPROPERTY(VisibleAnywhere, Category="Seagrass")
    TObjectPtr<UDecalComponent> GroundTint;
#if WITH_EDITORONLY_DATA
    UPROPERTY()
    TObjectPtr<UBillboardComponent> SelectionHandle;
#endif

    UPROPERTY(EditAnywhere, Category="Seagrass|Surface", meta=(ToolTip="Optional. Constrain the roots to the collision of this actor."))
    TObjectPtr<AActor> GroundActor;
    UPROPERTY(EditAnywhere, Category="Seagrass|Surface", meta=(ClampMin="0.0", ClampMax="1.0"))
    float MinimumGroundNormalZ = 0.65f;
    UPROPERTY(EditAnywhere, Category="Seagrass|Surface", meta=(Units="cm"))
    float RootOffset = -6.0f;
    UPROPERTY(EditAnywhere, Category="Seagrass|Surface", meta=(ClampMin="0", Units="cm", ToolTip="Increase blade height for terrain raised by its material. The roots stay on the collision surface."))
    float SurfaceAllowance = 0.0f;

    UPROPERTY(EditAnywhere, Category="Seagrass|Distribution", meta=(ClampMin="0.05", ClampMax="0.95", ToolTip="Fraction of the patch radius used for a ground-tint-only border."))
    float EdgeBlend = 0.38f;
    UPROPERTY(EditAnywhere, Category="Seagrass|Distribution", meta=(ClampMin="4", Units="cm", ToolTip="Distance between blades. A smaller value produces denser grass."))
    float Spacing = 11.5f;
    UPROPERTY(EditAnywhere, Category="Seagrass|Distribution", meta=(ClampMin="1", ClampMax="30000"))
    int32 MaxBlades = 6500;
    UPROPERTY(EditAnywhere, Category="Seagrass|Distribution")
    int32 Seed = 18407;
    UPROPERTY(EditAnywhere, Category="Seagrass|Distribution", meta=(ClampMin="0.1"))
    float BladeHeightScale = 0.84f;
    UPROPERTY(EditAnywhere, Category="Seagrass|Distribution", meta=(ClampMin="0.1", ToolTip="Width multiplier for each blade."))
    float BladeWidthScale = 1.0f;

    UPROPERTY(EditAnywhere, Category="Seagrass|Appearance")
    TObjectPtr<UStaticMesh> BladeMesh;
    UPROPERTY(EditAnywhere, Category="Seagrass|Appearance")
    TObjectPtr<UMaterialInterface> BladeMaterial;
    UPROPERTY(EditAnywhere, Category="Seagrass|Appearance")
    TObjectPtr<UMaterialInterface> GroundMaterial;
    UPROPERTY(EditAnywhere, Category="Seagrass|Appearance|Color")
    FLinearColor BladeColor = FLinearColor(0.105f, 0.83f, 0.23f);
    UPROPERTY(EditAnywhere, Category="Seagrass|Appearance|Color")
    FLinearColor BladeTipColor = FLinearColor(0.50f, 1.0f, 0.36f);
    UPROPERTY(EditAnywhere, Category="Seagrass|Appearance|Color", meta=(ClampMin="0", ClampMax="4"))
    float BladeBrightness = 1.19f;
    UPROPERTY(EditAnywhere, Category="Seagrass|Appearance|Color")
    FLinearColor GroundColor = FLinearColor(0.015f, 0.175f, 0.094f);
    UPROPERTY(EditAnywhere, Category="Seagrass|Appearance", meta=(ClampMin="0", ClampMax="1"))
    float GroundTintOpacity = 0.76f;
    UPROPERTY(EditAnywhere, Category="Seagrass|Appearance", meta=(ClampMin="200", Units="cm"))
    int32 DrawDistance = 6500;
    UPROPERTY(EditAnywhere, Category="Seagrass|Distance Density", meta=(ClampMin="0", Units="cm"))
    int32 FullDensityDistance = 1800;
    UPROPERTY(EditAnywhere, Category="Seagrass|Distance Density", meta=(ClampMin="1", Units="cm"))
    int32 ReducedDensityDistance = 3800;
    UPROPERTY(EditAnywhere, Category="Seagrass|Distance Density", meta=(ClampMin="1", ClampMax="3", ToolTip="Width multiplier for the blades that remain at reduced density."))
    float FarBladeWidthMultiplier = 2.0f;

    UPROPERTY(EditAnywhere, Category="Seagrass|Wind", meta=(Units="deg", ToolTip="World-space direction. Zero points toward world +X."))
    float WindAngle = 25.0f;
    UPROPERTY(EditAnywhere, Category="Seagrass|Wind", meta=(ClampMin="0", Units="cm"))
    float WindSpeed = 65.0f;
    UPROPERTY(EditAnywhere, Category="Seagrass|Wind", meta=(ClampMin="0", ClampMax="40", Units="cm"))
    float WindBend = 21.0f;
    UPROPERTY(EditAnywhere, Category="Seagrass|Wind", meta=(ClampMin="20", Units="cm"))
    float WindWavelength = 230.0f;
};
