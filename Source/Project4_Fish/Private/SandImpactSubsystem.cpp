#include "SandImpactSubsystem.h"

#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Engine/Texture2D.h"
#include "Kismet/GameplayStatics.h"
#include "GameFramework/Character.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/CapsuleComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/Material.h"
#include "UObject/ConstructorHelpers.h"

namespace
{
constexpr int32 CellSize = 16;
constexpr int32 Side = 64;
constexpr int32 ViewSize = 256; // one continuous field for all visible cells
constexpr int32 SandTileWidth = Side * CellSize;
constexpr float SandTileHeight = 448.f;
constexpr float FadeSeconds = 4.5f;
constexpr float WakeDelay = .19f;
constexpr float FastSwimSpeed = 1000.f; // cm/s
constexpr float OuterSpread = 2.15f;
constexpr float EmissionScale = .29f;
constexpr float ClearingWidthScale = 1.12f;
constexpr float SlowDensity = .22f;
constexpr float FastDensity = 1.65f;
constexpr float MaxTravel = 600.f;

FIntPoint TileAt(FVector Point)
{
    return FIntPoint(FMath::FloorToInt(Point.X / SandTileWidth), FMath::FloorToInt(Point.Y / SandTileWidth));
}
}

USandImpactSubsystem::USandImpactSubsystem()
{
    static ConstructorHelpers::FObjectFinder<UStaticMesh> Shape(TEXT("/Engine/BasicShapes/Cube.Cube"));
    static ConstructorHelpers::FObjectFinder<UMaterialInterface> Dust(
        TEXT("/Game/Fbx/StageObj/StageEffects/M_SandWakeVolume.M_SandWakeVolume"));
    VolumeBox = Shape.Object;
    SandCloud = Dust.Object;
}

void USandImpactSubsystem::OnWorldBeginPlay(UWorld& World)
{
    Super::OnWorldBeginPlay(World);
    if (World.GetNetMode() == NM_DedicatedServer || UGameplayStatics::GetCurrentLevelName(&World, true) != TEXT("Test")
        || !VolumeBox || !SandCloud)
    {
        return;
    }

    // The visible displaced sand has no collision. The original flat mesh receives sweeps.
    for (TActorIterator<AStaticMeshActor> It(&World); It; ++It)
    {
        auto* Floor = It->GetStaticMeshComponent();
        if (const auto* Surface = Floor->GetMaterial(0);
            Surface && Surface->GetMaterial() && Surface->GetMaterial()->GetPathName() ==
                TEXT("/Game/Fbx/StageObj/StageEffects/Water/M_TestWaterSurface.M_TestWaterSurface"))
        {
            WaterSurface = Floor;
        }
        if (!SandFloor.IsValid() && Floor->GetStaticMesh() && Floor->GetStaticMesh()->GetPathName() == TEXT("/Game/Contents/Model/pirate/Object_4.Object_4")
            && Floor->IsCollisionEnabled())
        {
            SandFloor = Floor;
            SurfaceZ = Floor->Bounds.GetBox().Max.Z;
            Floor->OnComponentHit.AddDynamic(this, &USandImpactSubsystem::HandleSandHit);
            if (WaterSurface.IsValid()) break;
        }
    }
}

void USandImpactSubsystem::HandleSandHit(UPrimitiveComponent* Floor, AActor* Actor,
    UPrimitiveComponent* Other, FVector Impulse, const FHitResult& Hit)
{
    if (!IsValid(Actor) || !Actor->IsA<APawn>() || Hit.bStartPenetrating || FMath::Abs(Hit.ImpactNormal.Z) < .7)
    {
        return;
    }

    if (Contacts.Contains(Actor) || Actor->GetVelocity().Z > 0) return;
    
    Contacts.Add(Actor, Hit.ImpactPoint);
    DepositImpact(Hit.ImpactPoint, Actor->GetVelocity().Z);
}

void USandImpactSubsystem::DepositImpact(const FVector& Point, double VerticalSpeed)
{
    const float Impact = FMath::Clamp(float(-VerticalSpeed / 1050.), 0.f, 1.f);
    QueueWake(Point, Point, 106 + 108 * Impact, .24f + 1.75f * Impact);
}

void USandImpactSubsystem::CheckFloorContacts(float DeltaSeconds)
{
    auto* Floor = SandFloor.Get();
    for (auto It = Contacts.CreateIterator(); It; ++It)
    {
        if (!It.Key().IsValid()) It.RemoveCurrent();
    }
    for (TActorIterator<ACharacter> It(GetWorld()); It; ++It)
    {
        ACharacter* Fish = *It;
        auto* Capsule = Fish->GetCapsuleComponent();
        if (!Capsule || !Capsule->IsCollisionEnabled() || Fish->IsHidden() ||
            Capsule->GetCollisionResponseToChannel(Floor->GetCollisionObjectType()) != ECR_Block ||
            Floor->GetCollisionResponseToChannel(Capsule->GetCollisionObjectType()) != ECR_Block)
        {
            Contacts.Remove(Fish);
            continue;
        }

        const FVector Center = Capsule->GetComponentLocation();
        const FVector Bottom = Center - FVector::UpVector * Capsule->GetScaledCapsuleHalfHeight();
        FHitResult Hit;
        if (Bottom.Z > Floor->Bounds.GetBox().Max.Z + 12 ||
            !Floor->LineTraceComponent(Hit, Center, Bottom - FVector::UpVector * 12, FCollisionQueryParams::DefaultQueryParam)
            || Hit.ImpactNormal.Z < .7)
        {
            Contacts.Remove(Fish);
            continue;
        }

        const FVector Point = Hit.ImpactPoint;
        FVector* Previous = Contacts.Find(Fish);
        if (!Previous)
        {
            Contacts.Add(Fish, Point);
            if (Fish->GetVelocity().Z < -5) DepositImpact(Point, Fish->GetVelocity().Z);
            continue;
        }

        // Integrate the complete sweep, independent of frame rate. Never bridge teleports.
        const double Travel = FVector::Dist2D(*Previous, Point);
        if (Travel > .01 && Travel < MaxTravel && DeltaSeconds > SMALL_NUMBER)
        {
            // Speed sets the amount per metre. Distance integrates it over this frame.
            const float Speed = float(Travel / DeltaSeconds);
            const float Energy = FMath::Clamp(Speed / FastSwimSpeed, 0.f, 1.f);
            const float BodyWidth = FMath::Clamp(Capsule->GetScaledCapsuleRadius()*1.8f, 88.f, 165.f);
            const float Radius = BodyWidth * FMath::Lerp(1.05f, 1.62f, Energy);
            const float Density = FMath::Lerp(SlowDensity, FastDensity, Energy);
            QueueWake(*Previous, Point, Radius, float(Travel / Radius) * Density);
        }
        *Previous = Point;
    }
}

USandImpactSubsystem::FTile& USandImpactSubsystem::FindOrCreateTile(FIntPoint Key)
{
    if (FTile* Existing = Tiles.Find(Key)) return *Existing;
    FTile& Tile = Tiles.Add(Key);
    Tile.Sediment.SetNumZeroed(Side*Side);
    return Tile;
}

void USandImpactSubsystem::QueueWake(const FVector& From, const FVector& To, float Radius, float Amount)
{
    PartWake(From, To, Radius);
    Pending.Add({From, To, Radius, Amount * EmissionScale, GetWorld()->GetTimeSeconds() + WakeDelay});
}

void USandImpactSubsystem::PartWake(const FVector& From, const FVector& To, float Radius)
{
    if (Tiles.IsEmpty()) return;
    const FVector2D A(From), B(To);
    const FVector2D Axis = (B-A).GetSafeNormal();
    const bool Impact = Axis.IsNearlyZero();
    const float Width = Radius * ClearingWidthScale;
    const float Push = Impact ? .56f : FMath::Min(.76f, float((B-A).Size()/Radius)*2.65f);
    // Move existing sediment to both shoulders only after all source cells were read.
    TArray<TPair<FIntPoint,FVector4f>,TInlineAllocator<128>> Transfers;
    const FVector2D Min = FVector2D(FMath::Min(A.X,B.X),FMath::Min(A.Y,B.Y)) - FVector2D(Width);
    const FVector2D Max = FVector2D(FMath::Max(A.X,B.X),FMath::Max(A.Y,B.Y)) + FVector2D(Width);
    for (int32 Y = FMath::FloorToInt(Min.Y/CellSize); Y <= FMath::FloorToInt(Max.Y/CellSize); ++Y)
    for (int32 X = FMath::FloorToInt(Min.X/CellSize); X <= FMath::FloorToInt(Max.X/CellSize); ++X)
    {
        const FVector2D P((X+.5)*CellSize,(Y+.5)*CellSize);
        const FIntPoint Key = TileAt(FVector(P,0));
        FTile* Tile = Tiles.Find(Key);
        if (!Tile) continue;
        const FVector2D Offset = P-FMath::ClosestPointOnSegment2D(P,A,B);
        const float Factor = Push*(1.f-FMath::SmoothStep(0.f,Width,float(Offset.Size())));
        if (Factor <= 0) continue;
        FVector4f& Cell = Tile->Sediment[(Y-Key.Y*Side)*Side+X-Key.X*Side];
        if (Cell.X+Cell.Y+Cell.W < .002f) continue;
        const FVector4f Moved = Cell*Factor;
        Cell -= Moved;
        FVector2D Direction = Impact ? Offset.GetSafeNormal() : FVector2D(-Axis.Y,Axis.X);
        if (Direction.IsNearlyZero()) Direction = FVector2D(1,0);
        if ((Direction|Offset)<0) Direction=-Direction;
        // A soft cross-section keeps the displaced sand from forming two hard rails.
        for (int32 I=1; I<=3; ++I)
        {
            const FVector2D Target = P+Direction*(Width*(.31*I));
            Transfers.Emplace(FIntPoint(FMath::FloorToInt(Target.X/CellSize),FMath::FloorToInt(Target.Y/CellSize)),Moved/3.f);
        }
    }
    for (const auto& Transfer : Transfers)
    {
        const FIntPoint At = Transfer.Key;
        const FIntPoint Key = TileAt(FVector(At.X*CellSize,At.Y*CellSize,0));
        FTile& Target = FindOrCreateTile(Key);
        Target.LastDeposit = GetWorld()->GetTimeSeconds();
        FVector4f& Cell = Target.Sediment[(At.Y-Key.Y*Side)*Side+At.X-Key.X*Side];
        Cell += Transfer.Value;
        for (int32 Channel=0; Channel<4; ++Channel) Cell[Channel]=FMath::Min(1.f,Cell[Channel]);
    }
}

void USandImpactSubsystem::Deposit(const FVector& From, const FVector& To, float Radius, float Amount)
{
    const float Reach = Radius * OuterSpread;
    const FVector Min = From.ComponentMin(To) - FVector(Reach + CellSize);
    const FVector Max = From.ComponentMax(To) + FVector(Reach + CellSize);
    const FIntPoint First = TileAt(Min);
    const FIntPoint Last = TileAt(Max);
    const FVector2D A(From), B(To);
    for (int32 Y = First.Y; Y <= Last.Y; ++Y)
    for (int32 X = First.X; X <= Last.X; ++X)
    {
        FTile& Tile = FindOrCreateTile({X,Y});
        Tile.LastDeposit = GetWorld()->GetTimeSeconds();
        const FVector2D Base(X*SandTileWidth,Y*SandTileWidth);
        const auto Bound = [](double V){ return FMath::Clamp(FMath::FloorToInt(V/CellSize),0,Side-1); };
        const int32 EndX = Bound(Max.X-Base.X);
        const int32 EndY = Bound(Max.Y-Base.Y);
        for (int32 Row = Bound(Min.Y-Base.Y); Row <= EndY; ++Row)
        for (int32 Col = Bound(Min.X-Base.X); Col <= EndX; ++Col)
        {
            const FVector2D Sample = Base + FVector2D(Col+.5,Row+.5)*CellSize;
            const float Distance = FVector2D::Distance(Sample,FMath::ClosestPointOnSegment2D(Sample,A,B));
            const float Falloff = 1.f - FMath::SmoothStep(0.f,Radius*.39f,Distance);
            FVector4f& Cell = Tile.Sediment[Row*Side+Col];
            const float Halo = 1.f - FMath::SmoothStep(0.f, Reach, Distance);
            Cell.Z = FMath::Min(1.f, Cell.Z + Halo * Amount * .40f);
            Cell.X = FMath::Min(1.f, Cell.X + Falloff*Amount*.62f);
        }
    }
}

void USandImpactSubsystem::UpdateSediment(float DeltaSeconds)
{
    const double Now = GetWorld()->GetTimeSeconds();
    int32 Ready = 0;
    while (Ready < Pending.Num() && Pending[Ready].Due <= Now)
    {
        const auto& Wave = Pending[Ready++];
        Deposit(Wave.From, Wave.To, Wave.Radius, Wave.Amount);
    }
    if (Ready) Pending.RemoveAt(0, Ready, false);

    const float Fresh = FMath::Exp(-4.8f*DeltaSeconds);
    const float Suspension = FMath::Exp(-2.25f*DeltaSeconds);
    const float Spread = FMath::Exp(-2.65f*DeltaSeconds);
    const float Fine = FMath::Exp(-1.64f*DeltaSeconds);
    for (auto It = Tiles.CreateIterator(); It; ++It)
    {
        FTile& Tile = It.Value();
        if (Now-Tile.LastDeposit > FadeSeconds)
        {
            It.RemoveCurrent();
            continue;
        }
        for (FVector4f& Cell : Tile.Sediment)
        {
            // The finest fraction lifts last, while the heavy fraction settles near the bed.
            Cell.W = FMath::Min(1.f, Cell.W*Fine + Cell.Y*(Fine-Suspension)*1.95f);
            Cell.Y = FMath::Min(1.f, Cell.Y*Suspension + Cell.X*(Suspension-Fresh)*.64f
                + Cell.Z*(Suspension-Spread)*4.8f);
            Cell.Z *= Spread;
            Cell.X *= Fresh;
        }
    }
}

void USandImpactSubsystem::UpdateVolume()
{
    auto* PC = GetWorld()->GetFirstPlayerController();
    if (!PC || !PC->PlayerCameraManager || !SandFloor.IsValid()) return;
    const FVector Eye = PC->PlayerCameraManager->GetCameraLocation();
    const FIntPoint Anchor(FMath::RoundToInt(Eye.X/CellSize),FMath::RoundToInt(Eye.Y/CellSize));
    const FIntPoint Start = Anchor - FIntPoint(ViewSize/2,ViewSize/2);
    const FVector Center(Anchor.X*CellSize,Anchor.Y*CellSize,SurfaceZ + SandTileHeight*.5 - 144);
    if (Tiles.IsEmpty() || FMath::Abs(Eye.Z-SurfaceZ)>2300)
    {
        if (Volume.IsValid()) Volume->SetVisibility(false);
        return;
    }

    if (!Volume.IsValid() || !Field.IsValid())
    {
        if (Volume.IsValid()) Volume->DestroyComponent();
        auto* Texture = UTexture2D::CreateTransient(ViewSize,ViewSize,PF_B8G8R8A8);
        Texture->SRGB = false;
        Texture->Filter = TF_Bilinear;
        Texture->AddressX = TA_Clamp;
        Texture->AddressY = TA_Clamp;
        Texture->UpdateResource();
        auto* Mesh = NewObject<UStaticMeshComponent>(SandFloor->GetOwner(), NAME_None, RF_Transient);
        Mesh->SetMobility(EComponentMobility::Movable);
        Mesh->SetStaticMesh(VolumeBox);
        Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Mesh->SetGenerateOverlapEvents(false);
        Mesh->SetCanEverAffectNavigation(false);
        Mesh->SetCastShadow(false);
        Mesh->SetWorldLocation(Center);
        Mesh->SetWorldScale3D(FVector(ViewSize*CellSize,ViewSize*CellSize,SandTileHeight)/100.);
        auto* Material = Mesh->CreateDynamicMaterialInstance(0, SandCloud);
        Material->SetTextureParameterValue(TEXT("Sediment"),Texture);
        Mesh->RegisterComponent();
        Volume = Mesh;
        Field = Texture;
    }

    // Only storage is tiled. The ray passes through one volume, never a tile face.
    auto* Pixels = new uint8[ViewSize*ViewSize*sizeof(FColor)]();
    auto* Output = reinterpret_cast<FColor*>(Pixels);
    bool Visible = false;
    for (const auto& Pair : Tiles)
    {
        const FIntPoint Base = Pair.Key*Side - Start;
        const int32 LastX = FMath::Min(Side,ViewSize-Base.X);
        const int32 LastY = FMath::Min(Side,ViewSize-Base.Y);
        for (int32 Y=FMath::Max(0,-Base.Y); Y<LastY; ++Y)
        for (int32 X=FMath::Max(0,-Base.X); X<LastX; ++X)
        {
            const FVector4f& C = Pair.Value.Sediment[Y*Side+X];
            if (C.X+C.Y+C.W < .002f) continue;
            Visible = true;
            Output[(Base.Y+Y)*ViewSize+Base.X+X] = FColor(FMath::RoundToInt(C.X*255),
                FMath::RoundToInt(C.Y*255),FMath::RoundToInt(C.W*255),255);
        }
    }
    // The sea plane spans the whole arena. Its bounds center is a poor proxy
    // for the distance to the water directly in front of an above-water camera.
    const auto* Sea = WaterSurface.Get();
    const bool LookingThroughWater = Sea && Sea->IsVisible() && Eye.Z > Sea->GetComponentLocation().Z;
    Volume->SetTranslucentSortPriority(LookingThroughWater ? Sea->TranslucencySortPriority - 1 : 0);
    Volume->SetVisibility(Visible);
    if (!Visible) { delete[] Pixels; return; }
    Volume->SetWorldLocation(Center);
    static const FUpdateTextureRegion2D Region(0,0,0,0,ViewSize,ViewSize);
    Field->UpdateTextureRegions(0,1,&Region,ViewSize*sizeof(FColor),sizeof(FColor),Pixels,
        [](uint8* Buffer, const FUpdateTextureRegion2D*){delete[] Buffer;});
}

void USandImpactSubsystem::Tick(float DeltaSeconds)
{
    if (SandFloor.IsValid()) CheckFloorContacts(DeltaSeconds);
    UpdateSediment(DeltaSeconds);
    UpdateVolume();
}

void USandImpactSubsystem::Deinitialize()
{
    if (SandFloor.IsValid()) SandFloor->OnComponentHit.RemoveDynamic(this, &USandImpactSubsystem::HandleSandHit);
    if (Volume.IsValid()) Volume->DestroyComponent();
    Pending.Reset();
    Tiles.Reset();
    Contacts.Reset();
    Super::Deinitialize();
}

TStatId USandImpactSubsystem::GetStatId() const
{
    RETURN_QUICK_DECLARE_CYCLE_STAT(USandImpactSubsystem, STATGROUP_Tickables);
}



















