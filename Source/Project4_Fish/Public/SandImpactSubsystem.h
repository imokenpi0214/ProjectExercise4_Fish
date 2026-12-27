#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "SandImpactSubsystem.generated.h"

class UStaticMesh;
class UStaticMeshComponent;
class UMaterialInterface;
class UMaterialInstanceDynamic;

UCLASS()
class PROJECT4_FISH_API USandImpactSubsystem : public UTickableWorldSubsystem
{
    GENERATED_BODY()

public:
    USandImpactSubsystem();
    virtual void OnWorldBeginPlay(UWorld& World) override;
    virtual void Deinitialize() override;
    virtual void Tick(float DeltaSeconds) override;
    virtual TStatId GetStatId() const override;

private:
    UFUNCTION()
    void HandleSandHit(UPrimitiveComponent* Floor, AActor* Actor, UPrimitiveComponent* Other,
        FVector Impulse, const FHitResult& Hit);

    void CheckFloorContacts(float DeltaSeconds);
    void DepositImpact(const FVector& Point, double VerticalSpeed);
    void Deposit(const FVector& From, const FVector& To, float Radius, float Amount);
    void UpdateSediment(float DeltaSeconds);

    struct FDisturbance
    {
        FVector From;
        FVector To;
        float Radius;
        float Amount;
        double Due;
    };

    struct FTile
    {
        // Fresh sand, suspended grains, spreading sand and fine rising silt.
        TArray<FVector4f> Sediment;
        double LastDeposit = 0;
    };

    void QueueWake(const FVector& From, const FVector& To, float Radius, float Amount);
    void PartWake(const FVector& From, const FVector& To, float Radius);
    void UpdateVolume();
    FTile& FindOrCreateTile(FIntPoint Key);

    UPROPERTY()
    TObjectPtr<UStaticMesh> VolumeBox;

    UPROPERTY()
    TObjectPtr<UMaterialInterface> SandCloud;

    TWeakObjectPtr<UStaticMeshComponent> SandFloor;
    TWeakObjectPtr<UStaticMeshComponent> WaterSurface;
    TWeakObjectPtr<UStaticMeshComponent> Volume;
    TWeakObjectPtr<UTexture2D> Field;
    TMap<TWeakObjectPtr<AActor>, FVector> Contacts;
    TMap<FIntPoint, FTile> Tiles;
    TArray<FDisturbance> Pending;
    float SurfaceZ = 0.f;
};

