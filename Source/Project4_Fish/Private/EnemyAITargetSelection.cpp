
#include "EnemyAIBrainComponent.h"

#include "Components/CapsuleComponent.h"
#include "Components/SphereComponent.h"
#include "DrawDebugHelpers.h"
#include "EnemyAIAttackComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/GameStateBase.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetNodeHelperLibrary.h"
#include "NavigationPath.h"
#include "NavigationSystem.h"
#include "UObject/UnrealType.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
int32 AttackReservationLimit(float HPRatio, int32 Plankton)
{
    if (HPRatio <= 0.25f && Plankton >= 80)
    {
        return 4;
    }
    if (HPRatio <= 0.25f || Plankton >= 80)
    {
        return 3;
    }
    return HPRatio <= 0.50f || Plankton >= 40 ? 2 : 1;
}

float WoundedTargetValue(float HPRatio)
{
    return 1.0f - HPRatio;
}

float PlanktonTargetValue(int32 Plankton)
{
    return FMath::Log2(1.0f + Plankton / 20.0f);
}

struct FPlanktonStanding
{
    int32 Ahead = 0;
    int32 Tied = 0;
    float PeerMean = 0.0f;
    float RelativeValue = 0.0f;
};

// Used with either an NPC's visible candidates or the authoritative living roster.
FPlanktonStanding GetPlanktonStanding(int32 Items, const TArray<int32>& Amounts)
{
    FPlanktonStanding Standing;
    if (Amounts.Num() < 2)
    {
        Standing.Tied = Amounts.Num();
        return Standing;
    }

    double OthersTotal = -static_cast<double>(Items);
    int32 RunnerUp = 0;
    for (const int32 Amount : Amounts)
    {
        OthersTotal += Amount;
        Standing.Ahead += Amount > Items;
        Standing.Tied += Amount == Items;
        if (Amount < Items)
        {
            RunnerUp = FMath::Max(RunnerUp, Amount);
        }
    }
    Standing.PeerMean = OthersTotal / (Amounts.Num() - 1);
    const float AboveAverage = FMath::Clamp((Items - Standing.PeerMean) / FMath::Max(10.0f, Standing.PeerMean), 0.0f, 1.0f);
    const float RankValue = static_cast<float>(Amounts.Num() - Standing.Ahead - Standing.Tied) / (Amounts.Num() - 1);
    const float Lead = Standing.Ahead == 0 && Standing.Tied == 1 ?
        FMath::Clamp((Items - RunnerUp) / FMath::Max(10.0f, static_cast<float>(RunnerUp)), 0.0f, 1.0f) : 0.0f;
    Standing.RelativeValue = 0.70f * AboveAverage * RankValue + 0.30f * Lead;
    return Standing;
}

struct FSharedPlanktonState
{
    TWeakObjectPtr<AActor> GameSystem;
    double NextGameSystemSearch = 0.0;
    double NextFieldSample = 0.0;
    int32 FieldCount = INDEX_NONE;
    bool bInitialPlanktonGenerating = false;
    bool bSawActualInitialStock = false;
    bool bInitialPlanktonEstablished = false;
    TWeakObjectPtr<UActorComponent> Survivors;
    double NextRosterSample = 0.0;
    TMap<TWeakObjectPtr<AActor>, int32> WealthSlots;
};

void ReadActorArray(const AActor* Owner, FName PropertyName, TArray<AActor*>& Result);

FSharedPlanktonState& GetSharedPlanktonState(UWorld* World)
{
    static TMap<TWeakObjectPtr<UWorld>, FSharedPlanktonState> States;
    const TWeakObjectPtr<UWorld> Key(World);
    if (FSharedPlanktonState* State = States.Find(Key))
    {
        return *State;
    }
    for (auto It = States.CreateIterator(); It; ++It)
    {
        if (!It.Key().IsValid())
        {
            It.RemoveCurrent();
        }
    }
    return States.FindOrAdd(Key);
}
}

FName UEnemyAIBrainComponent::GetFishRowId(const AActor* Fish)
{
    if (!Fish)
    {
        return NAME_None;
    }
    const auto* Property = FindFProperty<FProperty>(Fish->GetClass(), TEXT("CurrentFishType"));
    if (const auto* Enum = CastField<FEnumProperty>(Property))
    {
        const int64 Value = Enum->GetUnderlyingProperty()->GetSignedIntPropertyValue(Enum->ContainerPtrToValuePtr<void>(Fish));
        return FName(*UKismetNodeHelperLibrary::GetEnumeratorUserFriendlyName(Enum->GetEnum(), static_cast<uint8>(Value)));
    }
    if (const auto* Byte = CastField<FByteProperty>(Property); Byte && Byte->Enum)
    {
        return FName(*UKismetNodeHelperLibrary::GetEnumeratorUserFriendlyName(Byte->Enum, Byte->GetPropertyValue_InContainer(Fish)));
    }
    return NAME_None;
}

void UEnemyAIBrainComponent::GatherDashObservedFish(const FVector& Origin, double Range,
    TArray<FDashObservedFish>& OutFish) const
{
    if (!OwnerPawn || !OwnerPawn->HasAuthority() || IsNPCVisionImpaired() ||
        TransitDashFishContactPenalty <= 0.0f || CurrentMode == EEnemyAIMode::Attack || bPlanningFinalDuel)
    {
        return;
    }

    TArray<AActor*> Fish;
    UGameplayStatics::GetAllActorsWithTag(GetWorld(), FishTagName, Fish);
    Fish.RemoveAll([this, &Origin, Range](AActor* Candidate)
    {
        return !IsObservableAttackCandidate(Candidate) ||
            FVector::DistSquared2D(Origin, Candidate->GetActorLocation()) > FMath::Square(Range);
    });
    Fish.Sort([&Origin](const AActor& Left, const AActor& Right)
    {
        return FVector::DistSquared2D(Origin, Left.GetActorLocation()) < FVector::DistSquared2D(Origin, Right.GetActorLocation());
    });
    for (AActor* Candidate : Fish)
    {
        const ACharacter* FishCharacter = Cast<ACharacter>(Candidate);
        if (!FishCharacter || ClassifyAttackSense(Candidate, VisionDistance, true) == EAttackSense::None ||
            !HasClearAttackSightline(Candidate))
        {
            continue;
        }
        const UCapsuleComponent* Capsule = FishCharacter->GetCapsuleComponent();
        OutFish.Add({Capsule->GetComponentLocation(), Candidate->GetVelocity(), Capsule->GetScaledCapsuleRadius(),
            Capsule->GetScaledCapsuleHalfHeight()});
        if (OutFish.Num() >= 6)
        {
            break;
        }
    }
}

bool UEnemyAIBrainComponent::IsObservableAttackCandidate(AActor* Candidate) const
{
    return IsValid(Candidate) && Candidate != OwnerPawn &&
        (!bIgnoreActorsInSafeZone || !Candidate->ActorHasTag(SafeZoneActorTagName)) &&
        !ReadStrategyFlag(Candidate, TEXT("bAnimDead")) &&
        !ReadStrategyFlag(Candidate, TEXT("bBattleEliminated")) &&
        ReadStrategyNumber(Candidate, TEXT("HP"), 1.0) > 0.0;
}

bool UEnemyAIBrainComponent::IsValidAttackCandidate(AActor* Candidate) const
{
    return IsObservableAttackCandidate(Candidate) && HasAttackReservationSlot(Candidate);
}

int32 UEnemyAIBrainComponent::GetFieldPlanktonCount() const
{
    UWorld* World = GetWorld();
    if (!World || !GetOwner() || !GetOwner()->HasAuthority())
    {
        return INDEX_NONE;
    }

    auto& State = GetSharedPlanktonState(World);
    const double Now = World->GetTimeSeconds();
    if (Now < State.NextFieldSample)
    {
        return State.FieldCount;
    }
    State.NextFieldSample = Now + 1.0;
    if (!State.GameSystem.IsValid() && Now >= State.NextGameSystemSearch)
    {
        State.NextGameSystemSearch = Now + 5.0;
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            AActor* Actor = *It;
            if (Actor->HasAuthority() &&
                FindFProperty<FIntProperty>(Actor->GetClass(), TEXT("TotalLeveCollectItemCount")) &&
                FindFProperty<FIntProperty>(Actor->GetClass(), TEXT("TotalCollectItemCount")) &&
                FindFProperty<FIntProperty>(Actor->GetClass(), TEXT("TotalPlayerCollectItemAmout")))
            {
                State.GameSystem = Actor;
                State.bInitialPlanktonGenerating = false;
                State.bSawActualInitialStock = false;
                State.bInitialPlanktonEstablished = false;
                break;
            }
        }
    }
    State.FieldCount = static_cast<int32>(ReadStrategyNumber(State.GameSystem.Get(), TEXT("TotalLeveCollectItemCount"), INDEX_NONE));
    if (!State.bInitialPlanktonEstablished && State.GameSystem.IsValid())
    {
        TArray<AActor*> Groups;
        ReadActorArray(State.GameSystem.Get(), TEXT("LevelCollectItemGroups"), Groups);
        State.bSawActualInitialStock |= State.FieldCount > 0;
        State.bInitialPlanktonGenerating = State.bSawActualInitialStock;
        for (const AActor* Group : Groups)
        {
            if (!ReadStrategyFlag(Group, TEXT("activeSelf")))
            {
                continue;
            }
            State.bInitialPlanktonGenerating = true;
            const double IntendedCount = ReadStrategyNumber(Group, TEXT("MaxSpawnItemCount"), INDEX_NONE);
            const double SpawnedCount = ReadStrategyNumber(Group, TEXT("SpawnItemCount"), INDEX_NONE);
            if (!State.bSawActualInitialStock)
            {
                TArray<AActor*> GeneratedItems;
                ReadActorArray(Group, TEXT("IncludedItems"), GeneratedItems);
                State.bSawActualInitialStock = !GeneratedItems.IsEmpty();
            }
            if (State.bSawActualInitialStock && IntendedCount > 0.0 && SpawnedCount >= IntendedCount)
            {
                // Generated count survives pickup during the first wave. Remaining stock is sampled separately.
                State.bInitialPlanktonEstablished = true;
                break;
            }
        }
    }
    return State.FieldCount;
}

UEnemyAIBrainComponent::EInitialPlanktonSupply UEnemyAIBrainComponent::GetInitialPlanktonSupply() const
{
    if (!GetWorld() || !GetOwner() || !GetOwner()->HasAuthority())
    {
        return EInitialPlanktonSupply::NotStarted;
    }
    const FSharedPlanktonState& State = GetSharedPlanktonState(GetWorld());
    return State.bInitialPlanktonEstablished ? EInitialPlanktonSupply::Established :
        State.bInitialPlanktonGenerating ? EInitialPlanktonSupply::Generating : EInitialPlanktonSupply::NotStarted;
}

const TCHAR* UEnemyAIBrainComponent::DescribeInitialPlanktonSupply(EInitialPlanktonSupply Supply)
{
    switch (Supply)
    {
    case EInitialPlanktonSupply::Established: return TEXT("established");
    case EInitialPlanktonSupply::Generating: return TEXT("generating");
    default: return TEXT("not-started");
    }
}

namespace
{
void ReadActorArray(const AActor* Owner, FName PropertyName, TArray<AActor*>& Result)
{
    const auto* Array = Owner ? FindFProperty<FArrayProperty>(Owner->GetClass(), PropertyName) : nullptr;
    const auto* Entry = Array ? CastField<FObjectPropertyBase>(Array->Inner) : nullptr;
    if (!Entry)
    {
        return;
    }
    FScriptArrayHelper Values(Array, Array->ContainerPtrToValuePtr<void>(Owner));
    for (int32 Index = 0; Index < Values.Num(); ++Index)
    {
        AActor* Actor = Cast<AActor>(Entry->GetObjectPropertyValue(Values.GetRawPtr(Index)));
        if (IsValid(Actor))
        {
            Result.Add(Actor);
        }
    }
}
}

AActor* UEnemyAIBrainComponent::FindStrategyCollectGroup(AActor* KnownThreat, float HPRatio, int32 Pay)
{
    if (!OwnerPawn || !OwnerPawn->HasAuthority() || IsNPCVisionImpaired() || bPlanningFinalDuel)
    {
        return nullptr;
    }
    const double Now = GetWorld()->GetTimeSeconds();
    if (Now < NextGroupEvaluationAt && StrategyCollectGroup.IsValid() &&
        ReadStrategyFlag(StrategyCollectGroup.Get(), TEXT("activeSelf")) && FindItemInStrategyGroup())
    {
        return StrategyCollectGroup.Get();
    }
    if (Now < NextGroupEvaluationAt)
    {
        return nullptr;
    }
    NextGroupEvaluationAt = Now + FMath::Max(0.5f, CollectGroupEvaluationSeconds) * FMath::FRandRange(0.85f, 1.15f);
    const AActor* Previous = StrategyCollectGroup.Get();
    StrategyCollectGroup.Reset();
    StrategyCollectItem.Reset();
    StrategyCollectGroupValue = 0.0f;
    StrategyCollectCompetitors = 0;
    StrategyCollectApproachYield = 0.0f;
    GetFieldPlanktonCount();
    TArray<AActor*> Groups;
    ReadActorArray(GetSharedPlanktonState(GetWorld()).GameSystem.Get(), TEXT("LevelCollectItemGroups"), Groups);
    const FVector Here = OwnerPawn->GetActorLocation();
    const auto* Fish = StrategyCatalog.FindByPredicate([this](const FNPCStrategyFish& Row)
    {
        return Row.FishId == StrategyCurrentFishId;
    });
    const auto* Goal = StrategyCatalog.FindByPredicate([this](const FNPCStrategyFish& Row)
    {
        return Row.FishId == SortiePurchaseGoal;
    });
    const double Speed = FMath::Max(100.0, OwnerPawn->GetVelocity().Size2D() > 100.0 ?
        OwnerPawn->GetVelocity().Size2D() : (Fish ? static_cast<double>(Fish->SwimSpeed) : 300.0));
    const double MissingPay = Goal ? FMath::Max(0.0, Goal->Price - Pay - GetOwnerItemAmount() * static_cast<double>(StrategyPayPerPlankton)) : 0.0;

    struct FCandidate
    {
        AActor* Group = nullptr;
        AActor* Item = nullptr;
        int32 Remaining = 0;
        int32 Clustered = 0;
        float Value = 0.0f;
    };
    TArray<FCandidate> Candidates;
    TMap<AActor*, int32> Competitors;
    for (TActorIterator<APawn> It(GetWorld()); It; ++It)
    {
        if (const auto* Brain = It->FindComponentByClass<UEnemyAIBrainComponent>();
            Brain && Brain != this && Brain->CurrentMode == EEnemyAIMode::Devour && Brain->StrategyCollectGroup.IsValid())
        {
            ++Competitors.FindOrAdd(Brain->StrategyCollectGroup.Get());
        }
    }
    for (AActor* Group : Groups)
    {
        if ((UnreachableCollectGroup.Get() == Group && Now < UnreachableCollectGroupUntil) ||
            !ReadStrategyFlag(Group, TEXT("activeSelf")) ||
            FVector::DistSquared2D(Here, Group->GetActorLocation()) > FMath::Square(static_cast<double>(CollectGroupSearchDistance)))
        {
            continue;
        }
        TArray<AActor*> Items;
        ReadActorArray(Group, TEXT("IncludedItems"), Items);
        AActor* Closest = nullptr;
        double ClosestDistance = TNumericLimits<double>::Max();
        for (AActor* Item : Items)
        {
            const double Distance = FVector::DistSquared2D(Here, Item->GetActorLocation());
            if (Distance < ClosestDistance)
            {
                Closest = Item;
                ClosestDistance = Distance;
            }
        }
        if (!Closest)
        {
            continue;
        }
        const float Richness = FMath::Min(1.0f, static_cast<float>(FMath::Log2(1.0 + Items.Num()) / 5.0));
        const float Funding = MissingPay > 0.0 ? FMath::Min(1.0, Items.Num() * static_cast<double>(StrategyPayPerPlankton) / MissingPay) : 0.0;
        const float Travel = FMath::Min(1.0, FMath::Sqrt(ClosestDistance) / Speed / 12.0);
        const float Danger = IsValid(KnownThreat) ? FMath::Max(0.0, 1.0 -
            FVector::Dist2D(Closest->GetActorLocation(), KnownThreat->GetActorLocation()) / 2500.0) : 0.0f;
        const float Crowd = FMath::Min(0.28f, 0.09f * Competitors.FindRef(Group));
        const float Value = 0.35f + 0.45f * Richness + 0.14f * Funding - 0.30f * Travel -
            Danger * (0.18f + 0.22f * (1.0f - HPRatio)) - Crowd + (Previous == Group ? 0.12f : 0.0f);
        const int32 Clustered = Items.FilterByPredicate([Closest](const AActor* Item)
        {
            return FVector::DistSquared2D(Closest->GetActorLocation(), Item->GetActorLocation()) <= FMath::Square(650.0);
        }).Num();
        Candidates.Add({Group, Closest, Items.Num(), Clustered, Value});
    }
    Candidates.Sort([](const FCandidate& L, const FCandidate& R) { return L.Value > R.Value; });
    for (int32 Index = 0; Index < FMath::Min(4, Candidates.Num()); ++Index)
    {
        const FCandidate& Candidate = Candidates[Index];
        const auto* Path = UNavigationSystemV1::FindPathToLocationSynchronously(GetWorld(), Here,
            Candidate.Item->GetActorLocation(), OwnerPawn);
        const bool bReachable = Path && Path->IsValid() && !Path->IsPartial();
        if (bReachable)
        {
            const float ExtraTravel = FMath::Clamp((Path->GetPathLength() -
                FVector::Dist2D(Here, Candidate.Item->GetActorLocation())) / Speed / 12.0, 0.0, 1.0);
            const float Value = Candidate.Value - 0.28f * ExtraTravel;
            if (!StrategyCollectGroup.IsValid() || Value > StrategyCollectGroupValue)
            {
                StrategyCollectGroup = Candidate.Group;
                StrategyCollectItem = Candidate.Item;
                StrategyCollectGroupValue = Value;
                StrategyCollectCompetitors = Competitors.FindRef(Candidate.Group);
                const double TravelSeconds = Path->GetPathLength() / Speed;
                StrategyCollectApproachYield = FMath::Clamp(0.50 * Candidate.Clustered, 1.0, 5.0) /
                    (TravelSeconds + 2.5);
            }
        }
        if (bDebugNPCStrategy)
        {
            UE_LOG(LogTemp, Display, TEXT("[NPC Collect] %s group=%s candidates=%d item=%s remaining=%d competitors=%d score=%.2f reachable=%d"),
                *GetNameSafe(OwnerPawn), *GetNameSafe(Candidate.Group), Candidates.Num(), *GetNameSafe(Candidate.Item),
                Candidate.Remaining, Competitors.FindRef(Candidate.Group), Candidate.Value, bReachable);
        }
    }
    if (bDebugNPCStrategy && Previous != StrategyCollectGroup.Get())
    {
        UE_LOG(LogTemp, Display, TEXT("[NPC Collect] %s selected=%s previous=%s score=%.2f (path, supply and competition)"),
            *GetNameSafe(OwnerPawn), *GetNameSafe(StrategyCollectGroup.Get()), *GetNameSafe(Previous), StrategyCollectGroupValue);
    }
    if (CurrentMode == EEnemyAIMode::Devour && Previous != StrategyCollectGroup.Get())
    {
        TargetPlanktonActor = nullptr;
        SetNextDecisionTime(0.0f, 0.0f);
    }
    return StrategyCollectGroup.Get();
}

AActor* UEnemyAIBrainComponent::FindItemInStrategyGroup() const
{
    const AActor* Group = StrategyCollectGroup.Get();
    if (!OwnerPawn || !Group || !ReadStrategyFlag(Group, TEXT("activeSelf")))
    {
        return nullptr;
    }
    if (AActor* Item = StrategyCollectItem.Get())
    {
        return Item;
    }
    TArray<AActor*> Items;
    ReadActorArray(Group, TEXT("IncludedItems"), Items);
    const FVector Here = OwnerPawn->GetActorLocation();
    Items.Sort([Here](const AActor& Left, const AActor& Right)
    {
        return FVector::DistSquared2D(Here, Left.GetActorLocation()) < FVector::DistSquared2D(Here, Right.GetActorLocation());
    });
    return Items.IsEmpty() ? nullptr : Items[0];
}

uint32 UEnemyAIBrainComponent::AccumulateCollectionHits(uint32 Hits, const FVector& Start, const FVector& End) const
{
    const auto* Character = Cast<ACharacter>(OwnerPawn);
    if (!Character)
    {
        return Hits;
    }
    const auto* Capsule = Character->GetCapsuleComponent();
    const double CapsuleRadius = Capsule->GetScaledCapsuleRadius();
    const double HalfCylinder = Capsule->GetScaledCapsuleHalfHeight() - CapsuleRadius;
    const FVector Offset = Capsule->GetComponentLocation() - Character->GetActorLocation();
    const FVector A = Start + Offset;
    const FVector B = End + Offset;
    for (int32 Index = 0; Index < CollectionSamples.Num(); ++Index)
    {
        const uint32 Bit = uint32(1) << Index;
        const FCollectionSample& Sample = CollectionSamples[Index];
        if ((Hits & Bit) || !Sample.Item.IsValid())
        {
            continue;
        }
        const FVector Point = FMath::ClosestPointOnSegment(
            FVector(Sample.Center.X, Sample.Center.Y, 0.0), FVector(A.X, A.Y, 0.0), FVector(B.X, B.Y, 0.0));
        const double Vertical = FMath::Max(0.0, FMath::Abs(Sample.Center.Z - A.Z) - HalfCylinder);
        if (FVector::DistSquared2D(Sample.Center, Point) + FMath::Square(Vertical) <= FMath::Square(CapsuleRadius + Sample.Radius))
        {
            Hits |= Bit;
        }
    }
    return Hits;
}

int32 UEnemyAIBrainComponent::CountCollectionHits(uint32 Hits)
{
    int32 Count = 0;
    for (; Hits; Hits &= Hits - 1)
    {
        ++Count;
    }
    return Count;
}

void UEnemyAIBrainComponent::MarkCollectionPrediction(int32 Expected)
{
    CollectionPredictedItems = CollectionActualItems + Expected;
}

void UEnemyAIBrainComponent::ClearCollectionRoute(const TCHAR* Reason)
{
    if (bHasCollectionRoute && (bDebugNPCStrategy || bDebugDashPlan))
    {
        UE_LOG(LogTemp, Display, TEXT("[NPC Collect Route] %s %s expected=%d actual=%d goal=%s"),
            *GetNameSafe(OwnerPawn), Reason, CollectionPredictedItems, CollectionActualItems,
            *CollectionRouteGoal.ToCompactString());
    }
    bHasCollectionRoute = false;
    CollectionSwimRate = 0.0;
    CollectionTunaRate = 0.0;
    CollectionPredictedItems = 0;
    CollectionActualItems = 0;
    NextCollectionRouteAt = 0.0;
}

bool UEnemyAIBrainComponent::UpdateCollectionRoute(AActor* Group)
{
    const auto* Character = Cast<ACharacter>(OwnerPawn);
    const auto* Movement = Character ? Character->GetCharacterMovement() : nullptr;
    if (!Movement || !OwnerPawn->HasAuthority() || bPlanningFinalDuel || IsNPCVisionImpaired())
    {
        ClearCollectionRoute(TEXT("sensing or lifecycle blocked"));
        CollectionSamples.Reset();
        return false;
    }
    const double Now = GetWorld()->GetTimeSeconds();
    if (Now < NextCollectionRouteAt)
    {
        return bHasCollectionRoute;
    }
    NextCollectionRouteAt = Now + FMath::FRandRange(0.60f, 0.90f);
    const FVector Here = OwnerPawn->GetActorLocation();
    const FVector Velocity = Movement->Velocity;
    const FVector Forward = OwnerPawn->GetActorForwardVector().GetSafeNormal2D();
    const FVector Heading = Velocity.SizeSquared2D() > FMath::Square(150.0) ? Velocity.GetSafeNormal2D() : Forward;
    const double Search = FMath::Max(400.0, static_cast<double>(DevourSearchRadius));
    const double Swim = FMath::Max(100.0, static_cast<double>(Movement->MaxWalkSpeed));
    const double Acceleration = FMath::Max(1.0f, Movement->GetMaxAcceleration());
    const double BodyRadius = Character->GetCapsuleComponent()->GetScaledCapsuleRadius();

    TArray<AActor*> Items;
    UGameplayStatics::GetAllActorsWithTag(GetWorld(), PlanktonTagName, Items);
    Items.RemoveAll([Here, Search](const AActor* Item)
    {
        return !IsValid(Item) || FVector::DistSquared2D(Here, Item->GetActorLocation()) > FMath::Square(Search);
    });
    Items.Sort([Here](const AActor& Left, const AActor& Right)
    {
        return FVector::DistSquared2D(Here, Left.GetActorLocation()) < FVector::DistSquared2D(Here, Right.GetActorLocation());
    });
    CollectionSamples.Reset();
    for (int32 Index = 0; Index < FMath::Min(32, Items.Num()); ++Index)
    {
        AActor* Item = Items[Index];
        const auto* Sphere = Item->FindComponentByClass<USphereComponent>();
        if (Sphere && Sphere->GetGenerateOverlapEvents() &&
            Sphere->GetCollisionEnabled() != ECollisionEnabled::NoCollision && HasClearAttackSightline(Item))
        {
            CollectionSamples.Add({Item, Sphere->GetComponentLocation(), Sphere->GetScaledSphereRadius()});
        }
    }

    struct FRoute
    {
        FVector Goal = FVector::ZeroVector;
        uint32 Hits = 0;
        double Rate = 0.0;
        double Value = 0.0;
    };
    const auto Evaluate = [&](const FVector& Goal)
    {
        FRoute Route;
        const FVector Direction = (Goal - Here).GetSafeNormal2D();
        const double Distance = FVector::Dist2D(Here, Goal);
        FHitResult Hit;
        if (Distance < 5.0 || SweepSwimDirection(Direction, Distance, Hit))
        {
            return Route;
        }
        Route.Goal = Goal;
        Route.Hits = AccumulateCollectionHits(0, Here, Goal);
        const double Ahead = FVector::DotProduct(Heading, Direction);
        const double ProjectedSpeed = FMath::Clamp(FVector::DotProduct(Velocity, Direction), 0.0, Swim);
        const double AccelTime = (Swim - ProjectedSpeed) / Acceleration;
        const double AccelDistance = (ProjectedSpeed + Swim) * 0.5 * AccelTime;
        const double Travel = Distance < AccelDistance ?
            (FMath::Sqrt(ProjectedSpeed * ProjectedSpeed + 2.0 * Acceleration * Distance) - ProjectedSpeed) / Acceleration :
            AccelTime + (Distance - AccelDistance) / Swim;
        const double TurnCost = FMath::Acos(FMath::Clamp(Ahead, -1.0, 1.0)) / FMath::Max(0.5f, TurnInterpSpeed);
        Route.Rate = CountCollectionHits(Route.Hits) / FMath::Max(0.55, Travel + TurnCost);
        Route.Value = Route.Rate * (0.85 + 0.15 * FMath::Max(0.0, Ahead));
        return Route;
    };

    FRoute Held = bHasCollectionRoute ? Evaluate(CollectionRouteGoal) : FRoute{};
    FRoute Best;
    int32 Candidates = 0;
    // Sample a bounded set of rays through nearby items, including the current travel direction.
    for (int32 Index = -1; Index < FMath::Min(8, CollectionSamples.Num()); ++Index)
    {
        const FVector Direction = Index < 0 ? Heading : (CollectionSamples[Index].Center - Here).GetSafeNormal2D();
        if (Direction.IsNearlyZero())
        {
            continue;
        }
        double EndDistance = 0.0;
        const uint32 LineHits = AccumulateCollectionHits(0, Here, Here + Direction * (Search + BodyRadius));
        for (int32 Item = 0; Item < CollectionSamples.Num(); ++Item)
        {
            if (LineHits & (uint32(1) << Item))
            {
                EndDistance = FMath::Max(EndDistance, FVector::DotProduct(CollectionSamples[Item].Center - Here, Direction));
            }
        }
        if (EndDistance <= 0.0)
        {
            continue;
        }
        ++Candidates;
        const FRoute Route = Evaluate(Here + Direction * (EndDistance + BodyRadius * 0.5));
        if (Route.Value > Best.Value)
        {
            Best = Route;
        }
    }

    const bool bKeep = Held.Hits != 0 && Held.Value >= 0.80 * Best.Value &&
        FVector::DotProduct(Heading, (CollectionRouteGoal - Here).GetSafeNormal2D()) > -0.2;
    if (bKeep)
    {
        Best = Held;
    }
    else if (bHasCollectionRoute)
    {
        const double RecheckAt = NextCollectionRouteAt;
        ClearCollectionRoute(Best.Hits ? TEXT("better or unobstructed route") : TEXT("route exhausted or blocked"));
        NextCollectionRouteAt = RecheckAt;
    }
    bHasCollectionRoute = Best.Hits != 0;
    CollectionSwimRate = Best.Rate;
    if (bHasCollectionRoute)
    {
        CollectionRouteGoal = Best.Goal;
        if (CurrentMode == EEnemyAIMode::Devour)
        {
            // Keep the existing observation reference, but do not steer to the individual actor.
            TargetPlanktonActor = nullptr;
            for (int32 Index = 0; Index < CollectionSamples.Num(); ++Index)
            {
                if (Best.Hits & (uint32(1) << Index))
                {
                    TargetPlanktonActor = CollectionSamples[Index].Item.Get();
                    break;
                }
            }
        }
        if (!bKeep)
        {
            MarkCollectionPrediction(CountCollectionHits(Best.Hits));
        }
    }

    // Tuna rolls through the same corridor using its existing ramp and dash steering.
    CollectionTunaRate = 0.0;
    if (bHasCollectionRoute && IsTunaFishForAI() && CountCollectionHits(Best.Hits) >= 2)
    {
        const double Distance = FVector::Dist2D(Here, Best.Goal);
        const double Ramp = FMath::Max(0.05f, ResolveChargeDuration(1.0f));
        const double Maximum = FMath::Max(Swim, ReadStrategyNumber(OwnerPawn, TEXT("MaxDashSpeed"), Swim));
        const double Start = FMath::Clamp(FMath::Max(Swim, Velocity.Size2D()), Swim, Maximum);
        const double RampAcceleration = (Maximum - Start) / Ramp;
        const double RampDistance = (Start + Maximum) * 0.5 * Ramp;
        const double Travel = Distance < RampDistance && RampAcceleration > 1.0 ?
            2.0 * Distance / (Start + FMath::Sqrt(Start * Start + 2.0 * RampAcceleration * Distance)) :
            FMath::Min(Ramp, Distance / Start) + FMath::Max(0.0, Distance - RampDistance) / Maximum;
        CollectionTunaRate = CountCollectionHits(Best.Hits) / FMath::Max(0.55, Travel);
    }
    if (bDebugNPCStrategy || bDebugDashPlan)
    {
        UE_LOG(LogTemp, Log, TEXT("[NPC Collect Route] %s %s group=%s candidates=%d items=%d swim=%.2f tuna=%.2f actual=%d expected=%d"),
            *GetNameSafe(OwnerPawn), bKeep ? TEXT("hold") : bHasCollectionRoute ? TEXT("select") : TEXT("none"),
            *GetNameSafe(Group), Candidates, CollectionSamples.Num(), CollectionSwimRate, CollectionTunaRate,
            CollectionActualItems, CollectionPredictedItems);
    }
    return bHasCollectionRoute;
}

int32 UEnemyAIBrainComponent::GetAttackReservationLimit(AActor* Candidate) const
{
    const double MaxHP = ReadStrategyNumber(Candidate, TEXT("MaxHP"));
    const int32 Items = FMath::Max(0.0, ReadStrategyNumber(Candidate, TEXT("ItemAmout")));
    const float Ratio = MaxHP > 0.0 ? ReadStrategyNumber(Candidate, TEXT("HP"), MaxHP) / MaxHP : 1.0f;
    const int32 AbsoluteLimit = AttackReservationLimit(Ratio, Items);
    UWorld* World = GetWorld();
    if (!World || !GetOwner() || !GetOwner()->HasAuthority())
    {
        return AbsoluteLimit;
    }

    const auto* Settings = GetDefault<UEnemyAIBrainComponent>();
    const int32 TopMin = FMath::Max(1, Settings->SharedReservationTopMinItems);
    const int32 LeaderMin = FMath::Max(TopMin, Settings->SharedReservationLeaderMinItems);
    auto& State = GetSharedPlanktonState(World);
    const double Now = World->GetTimeSeconds();
    const AGameStateBase* GameState = World->GetGameState();
    UActorComponent* RosterComponent = State.Survivors.Get();
    const bool bCurrentRoster = RosterComponent && RosterComponent->GetOwner() == GameState;
    if (!bCurrentRoster)
    {
        RosterComponent = BattleSurvivors.Get();
        if (RosterComponent && RosterComponent->GetOwner() != GameState)
        {
            RosterComponent = nullptr;
        }
    }
    if (State.Survivors.Get() != RosterComponent || Now >= State.NextRosterSample)
    {
        State.Survivors = RosterComponent;
        State.NextRosterSample = Now + 0.5;
        State.WealthSlots.Reset();

        const auto* Roster = RosterComponent ?
            FindFProperty<FArrayProperty>(RosterComponent->GetClass(), TEXT("LivingParticipants")) : nullptr;
        const auto* Entry = Roster ? CastField<FObjectPropertyBase>(Roster->Inner) : nullptr;
        if (Entry)
        {
            TArray<AActor*> Eligible;
            TArray<int32> Amounts;
            FScriptArrayHelper Participants(Roster, Roster->ContainerPtrToValuePtr<void>(RosterComponent));
            for (int32 Index = 0; Index < Participants.Num(); ++Index)
            {
                AActor* Fish = Cast<AActor>(Entry->GetObjectPropertyValue(Participants.GetRawPtr(Index)));
                if (!IsValid(Fish) || ReadStrategyFlag(Fish, TEXT("bAnimDead")) ||
                    ReadStrategyFlag(Fish, TEXT("bBattleEliminated")) || ReadStrategyFlag(Fish, TEXT("bHooked")) ||
                    ReadStrategyFlag(Fish, TEXT("bPurchasePhase")) || ReadStrategyNumber(Fish, TEXT("HP")) <= 0.0)
                {
                    continue;
                }
                Eligible.Add(Fish);
                Amounts.Add(FMath::Max(0.0, ReadStrategyNumber(Fish, TEXT("ItemAmout"))));
            }

            const int32 TopCount = FMath::CeilToInt(Eligible.Num() * FMath::Clamp(Settings->SharedReservationTopFraction, 0.01f, 0.50f));
            if (Eligible.Num() >= 2)
            {
                for (int32 Index = 0; Index < Eligible.Num(); ++Index)
                {
                    if (Amounts[Index] < TopMin)
                    {
                        continue;
                    }
                    const auto Standing = GetPlanktonStanding(Amounts[Index], Amounts);
                    if (Standing.Ahead == 0 && Standing.Tied == 1 && Amounts[Index] >= LeaderMin)
                    {
                        State.WealthSlots.Add(TWeakObjectPtr<AActor>(Eligible[Index]), 3);
                    }
                    else if (Standing.Ahead + Standing.Tied <= TopCount && Amounts[Index] > Standing.PeerMean)
                    {
                        State.WealthSlots.Add(TWeakObjectPtr<AActor>(Eligible[Index]), 2);
                    }
                }
            }
        }
    }

    const int32 WealthLimit = State.WealthSlots.FindRef(TWeakObjectPtr<AActor>(Candidate));
    if (WealthLimit == 3 && Items >= LeaderMin)
    {
        return FMath::Max(AbsoluteLimit, Ratio <= 0.25f ? 4 : 3);
    }
    return FMath::Max(AbsoluteLimit, WealthLimit >= 2 && Items >= TopMin ? 2 : 1);
}

bool UEnemyAIBrainComponent::IsActiveAttackReservation(const AActor* Candidate) const
{
    const AActor* Owner = GetOwner();
    return TargetFishActor == Candidate && IsValid(Owner) && Owner->HasAuthority() && IsComponentTickEnabled() &&
        !ReadStrategyFlag(Owner, TEXT("bAnimDead")) &&
        !ReadStrategyFlag(Owner, TEXT("bBattleEliminated")) &&
        !ReadStrategyFlag(Owner, TEXT("bHooked")) &&
        !ReadStrategyFlag(Owner, TEXT("bPurchasePhase")) &&
        ReadStrategyNumber(Owner, TEXT("HP"), 1.0) > 0.0;
}

bool UEnemyAIBrainComponent::HasAttackReservationSlot(AActor* Candidate) const
{
    if (bPlanningFinalDuel)
    {
        return Candidate == FinalDuelOpponent.Get();
    }
    if (Candidate == DeferredPursuitTarget.Get() && GetWorld()->GetTimeSeconds() < DeferredPursuitUntil)
    {
        return false;
    }
    const auto* Attackers = TargetReservations.Find(TWeakObjectPtr<AActor>(Candidate));
    if (!Attackers)
    {
        return true;
    }

    const int32 Limit = GetAttackReservationLimit(Candidate);
    int32 Count = 0;
    for (const auto& Entry : *Attackers)
    {
        const UEnemyAIBrainComponent* Brain = Entry.Get();
        if (!Brain || !Brain->IsActiveAttackReservation(Candidate))
        {
            continue;
        }
        if (Brain == this)
        {
            return Count < Limit;
        }
        ++Count;
    }
    return Count < Limit;
}

void UEnemyAIBrainComponent::CleanupInvalidTargetReservations()
{
    for (auto It = TargetReservations.CreateIterator(); It; ++It)
    {
        const AActor* Target = It.Key().Get();
        if (Target)
        {
            It.Value().RemoveAll([Target](const TWeakObjectPtr<UEnemyAIBrainComponent>& Entry)
            {
                const UEnemyAIBrainComponent* Brain = Entry.Get();
                return !Brain || !Brain->IsActiveAttackReservation(Target);
            });
        }
        if (!Target || It.Value().IsEmpty())
        {
            It.RemoveCurrent();
        }
    }
}

void UEnemyAIBrainComponent::ReserveTargetActor(AActor* NewTargetActor)
{
    if (!GetOwner() || !GetOwner()->HasAuthority() || !IsValid(NewTargetActor) ||
        (bPlanningFinalDuel ? NewTargetActor != FinalDuelOpponent.Get() : !IsValidAttackCandidate(NewTargetActor)))
    {
        return;
    }
    if (TargetFishActor != NewTargetActor)
    {
        ReleaseCurrentTargetActor();
        CleanupInvalidTargetReservations();
        NextAttackTargetReview = GetWorld()->GetTimeSeconds() + 1.25;
        LastPursuitProgressAt = 0.0;
        NextDashPlan = 0.0;
    }
    const bool bChanged = TargetFishActor != NewTargetActor;
    TargetFishActor = NewTargetActor;
    TargetLocation = NewTargetActor->GetActorLocation();
    TargetReservations.FindOrAdd(TWeakObjectPtr<AActor>(NewTargetActor)).AddUnique(this);
    if (bChanged && (bDebugDashPlan || bDebugNPCStrategy) && OwnerPawn && !bPlanningFinalDuel &&
        HasClearAttackSightline(NewTargetActor))
    {
        ScoreAttackTarget(NewTargetActor, AttackSearchRadius, 0.0f, true);
    }
}

void UEnemyAIBrainComponent::ReleaseCurrentTargetActor()
{
    if (TargetFishActor)
    {
        const TWeakObjectPtr<AActor> TargetKey(TargetFishActor);
        if (auto* Attackers = TargetReservations.Find(TargetKey))
        {
            Attackers->Remove(this);
            if (Attackers->IsEmpty())
            {
                TargetReservations.Remove(TargetKey);
            }
        }
    }
    if (!bNPCStrategyEnabled)
    {
        ResetBoredom();
    }
    TargetFishActor = nullptr;
}

bool UEnemyAIBrainComponent::HasClearAttackSightline(const AActor* Candidate, bool bDrawTrace) const
{
    const FVector Offset(0.0, 0.0, VisionTraceHeight);
    const FVector Start = OwnerPawn->GetActorLocation() + Offset;
    const FVector End = Candidate->GetActorLocation() + Offset;
    FCollisionQueryParams QueryParams;
    QueryParams.AddIgnoredActor(OwnerPawn);
    FHitResult Hit;
    const bool bBlocked = GetWorld()->LineTraceSingleByChannel(Hit, Start, End, ECC_Visibility, QueryParams) &&
        Hit.GetActor() != Candidate;
    if (bDrawTrace)
    {
        DrawDebugLine(GetWorld(), Start, bBlocked ? Hit.ImpactPoint : End, bBlocked ? FColor::Red : FColor::Green,
            false, 0.15f, 0, 3.0f);
    }
    return !bBlocked;
}

UEnemyAIBrainComponent::EAttackSense UEnemyAIBrainComponent::GetMaximumAttackSense() const
{
    // Phase 2 can lower this limit without changing target scoring or reservations.
    return EAttackSense::Special;
}

const TCHAR* UEnemyAIBrainComponent::DescribeAttackSense(EAttackSense Sense)
{
    switch (Sense)
    {
    case EAttackSense::Normal: return TEXT("normal");
    case EAttackSense::Indicator: return TEXT("indicator");
    case EAttackSense::Special: return TEXT("special");
    default: return TEXT("none");
    }
}

float UEnemyAIBrainComponent::GetPopulationSenseMultiplier(int32 LivingCount) const
{
    if (LivingCount == 3) return FMath::Max(1.0, PopulationSenseMultipliers.W);
    if (LivingCount > 3 && LivingCount <= PopulationSenseBands.Z) return FMath::Max(1.0, PopulationSenseMultipliers.Z);
    if (LivingCount > 3 && LivingCount <= PopulationSenseBands.Y) return FMath::Max(1.0, PopulationSenseMultipliers.Y);
    if (LivingCount > 3 && LivingCount <= PopulationSenseBands.X) return FMath::Max(1.0, PopulationSenseMultipliers.X);
    return 1.0f;
}

UEnemyAIBrainComponent::EAttackSense UEnemyAIBrainComponent::ClassifyAttackSense(AActor* Candidate, float Range, bool bUseVisionCone) const
{
    const EAttackSense Allowed = GetMaximumAttackSense();
    if (Allowed == EAttackSense::None)
    {
        return EAttackSense::None;
    }
    const double DistanceSq = FVector::DistSquared2D(OwnerPawn->GetActorLocation(), Candidate->GetActorLocation());
    const bool bWithinSearchRange = DistanceSq <= FMath::Square(Range);
    // A fish acquired by normal vision must remain detectable when Attack uses its separate search radius.
    const bool bCanSeeNormally = bUseVisionCone ? bWithinSearchRange && CanSeeFishActor(Candidate, false) :
        (bWithinSearchRange ? HasClearAttackSightline(Candidate) :
            CurrentMode == EEnemyAIMode::Attack && CanSeeFishActor(Candidate, false));
    if (bCanSeeNormally)
    {
        return EAttackSense::Normal;
    }

    const float BaseRange = FMath::Max(0.0f, IndicatorSensingDistance);
    const int32 LivingCount = static_cast<int32>(ReadStrategyNumber(BattleSurvivors.Get(), TEXT("LivingParticipantCount")));
    const float PopulationMultiplier = GetPopulationSenseMultiplier(LivingCount);
    if (Allowed >= EAttackSense::Indicator && DistanceSq <= FMath::Square(BaseRange * PopulationMultiplier))
    {
        return EAttackSense::Indicator;
    }
    if (Allowed != EAttackSense::Special)
    {
        return EAttackSense::None;
    }

    const double Items = ReadStrategyNumber(Candidate, TEXT("ItemAmout"));
    if (Items >= FMath::Max(1, MapWidePlanktonSenseThreshold))
    {
        return EAttackSense::Special;
    }
    const double MaxHP = ReadStrategyNumber(Candidate, TEXT("MaxHP"));
    const double HP = MaxHP > 0.0 ? ReadStrategyNumber(Candidate, TEXT("HP"), MaxHP) / MaxHP : 1.0;
    double SpecialMultiplier = 0.0;
    for (int32 Band = 0; Band < 3; ++Band)
    {
        if (Items >= FMath::Max(1.0, PlanktonSenseThresholds[Band]))
        {
            SpecialMultiplier = FMath::Max(SpecialMultiplier, PlanktonSenseMultipliers[Band]);
        }
        if (HP <= FMath::Clamp(WoundedSenseThresholds[Band], 0.0, 1.0))
        {
            SpecialMultiplier = FMath::Max(SpecialMultiplier, WoundedSenseMultipliers[Band]);
        }
    }
    return SpecialMultiplier > PopulationMultiplier && DistanceSq <= FMath::Square(BaseRange * SpecialMultiplier) ?
        EAttackSense::Special : EAttackSense::None;
}

AActor* UEnemyAIBrainComponent::FindPreferredAttackTarget(float Range, bool bUseVisionCone, float* OutRelativeValue,
    AActor** OutNearestThreat, float* OutSwitchGain, FAttackSenseReport* Report) const
{
    if (OutRelativeValue)
    {
        *OutRelativeValue = 0.0f;
    }
    if (OutNearestThreat)
    {
        *OutNearestThreat = nullptr;
    }
    if (OutSwitchGain)
    {
        *OutSwitchGain = 0.0f;
    }
    if (!OwnerPawn || !OwnerPawn->HasAuthority() || IsNPCVisionImpaired() || Range <= 0.0f)
    {
        return nullptr;
    }

    TArray<AActor*> FishActors;
    UGameplayStatics::GetAllActorsWithTag(GetWorld(), FishTagName, FishActors);
    TArray<AActor*, TInlineAllocator<16>> Visible;
    TArray<EAttackSense, TInlineAllocator<16>> Senses;
    TArray<int32> Amounts;
    float ClosestDistanceSq = TNumericLimits<float>::Max();
    Amounts.Reserve(FishActors.Num());
    for (AActor* Candidate : FishActors)
    {
        if (!IsObservableAttackCandidate(Candidate))
        {
            if (Report && Candidate != OwnerPawn)
            {
                ++Report->Unavailable;
            }
            continue;
        }
        const EAttackSense Sense = ClassifyAttackSense(Candidate, Range, bUseVisionCone);
        if (Sense == EAttackSense::None)
        {
            if (Report)
            {
                ++Report->NotDetected;
            }
            continue;
        }
        const float DistanceSq = FVector::DistSquared2D(OwnerPawn->GetActorLocation(), Candidate->GetActorLocation());
        Visible.Add(Candidate);
        Senses.Add(Sense);
        if (Report && Sense == EAttackSense::Normal)
        {
            const ESortieStrategy Role = ClassifySortieFish(GetFishRowId(Candidate));
            ++Report->KnownFishTypes;
            if (Role == ESortieStrategy::Tuna || Role == ESortieStrategy::Shark || Role == ESortieStrategy::Domination)
            {
                ++Report->KnownPowerFish;
            }
        }
        Amounts.Add(FMath::Max(0.0, ReadStrategyNumber(Candidate, TEXT("ItemAmout"))));
        if (OutNearestThreat && DistanceSq < ClosestDistanceSq)
        {
            *OutNearestThreat = Candidate;
            ClosestDistanceSq = DistanceSq;
        }
    }

    AActor* Best = nullptr;
    float BestScore = -TNumericLimits<float>::Max();
    float CurrentScore = -TNumericLimits<float>::Max();
    FPlanktonStanding BestStanding;
    for (int32 Index = 0; Index < Visible.Num(); ++Index)
    {
        AActor* Candidate = Visible[Index];
        if (!HasAttackReservationSlot(Candidate))
        {
            if (Report)
            {
                ++Report->Reserved;
            }
            continue;
        }
        if (Report)
        {
            ++Report->Eligible;
        }
        const auto Standing = GetPlanktonStanding(Amounts[Index], Amounts);
        const float ExchangeValue = Senses[Index] == EAttackSense::Normal ?
            0.65f * EstimateCombatExchange(Candidate, ReadStrategyNumber(GetOwner(), TEXT("HP"))).Utility : 0.0f;
        const float Score = ScoreAttackTarget(Candidate, Range, Standing.RelativeValue) + ExchangeValue;
        if (Candidate == TargetFishActor)
        {
            CurrentScore = Score;
        }
        if (Score > BestScore || (FMath::IsNearlyEqual(Score, BestScore) &&
            (Candidate == TargetFishActor || (Best && Best != TargetFishActor && HashCombineFast(OwnerPawn->GetUniqueID(), Candidate->GetUniqueID()) <
                HashCombineFast(OwnerPawn->GetUniqueID(), Best->GetUniqueID())))))
        {
            Best = Candidate;
            BestScore = Score;
            BestStanding = Standing;
            if (Report)
            {
                Report->SelectedSense = Senses[Index];
            }
        }
    }
    if (Best)
    {
        if (OutRelativeValue)
        {
            *OutRelativeValue = BestStanding.RelativeValue;
        }
        if (OutSwitchGain)
        {
            *OutSwitchGain = BestScore - CurrentScore;
        }
        const double Now = GetWorld()->GetTimeSeconds();
        if ((bDebugNPCStrategy || bDebugDashPlan) && Best != TargetFishActor && Now >= NextAttackWealthLogTime)
        {
            NextAttackWealthLogTime = Now + 2.0;
            UE_LOG(LogTemp, Display, TEXT("[NPC Target] %s -> %s decisionScore=%.2f visible rank=%d/%d ties=%d peer mean=%.1f relative=%.2f"),
                *GetNameSafe(GetOwner()), *GetNameSafe(Best), BestScore, BestStanding.Ahead + 1, Visible.Num(), BestStanding.Tied,
                BestStanding.PeerMean, BestStanding.RelativeValue);
        }
    }
    return Best;
}

float UEnemyAIBrainComponent::ScoreAttackTarget(AActor* Candidate, float Range, float RelativeValue, bool bLog) const
{
    const FVector ToTarget = Candidate->GetActorLocation() - OwnerPawn->GetActorLocation();
    const float Distance = ToTarget.Size2D();
    const FVector Direction = ToTarget.GetSafeNormal2D();
    const float Health = ReadStrategyNumber(Candidate, TEXT("HP"));
    const float MaxHP = ReadStrategyNumber(Candidate, TEXT("MaxHP"));
    const float HPRatio = MaxHP > 0.0f ? FMath::Clamp(Health / MaxHP, 0.0f, 1.0f) : 1.0f;
    const int32 Items = FMath::Max(0.0, ReadStrategyNumber(Candidate, TEXT("ItemAmout")));
    const FVector ObservedVelocity = Candidate->GetVelocity();
    const float MovingAway = FMath::Max(0.0, FVector::DotProduct(ObservedVelocity, Direction));
    const FName ObservedOwnId = GetFishRowId(OwnerPawn);
    const FName OwnId = ObservedOwnId.IsNone() ? StrategyCurrentFishId : ObservedOwnId;
    const FName OpponentId = GetFishRowId(Candidate);
    const auto FindFish = [this](FName Id) -> const FNPCStrategyFish*
    {
        return StrategyCatalog.FindByPredicate([Id](const FNPCStrategyFish& Fish) { return Fish.FishId == Id; });
    };
    const FNPCStrategyFish* Own = FindFish(OwnId);
    const FNPCStrategyFish* Opponent = FindFish(OpponentId);
    const auto* Character = Cast<ACharacter>(OwnerPawn);
    const float Swim = Character && Character->GetCharacterMovement() ?
        Character->GetCharacterMovement()->MaxWalkSpeed : (Own ? Own->SwimSpeed : 900.0f);
    const bool bTuna = OwnId == FName(TEXT("マグロ"));
    const float Dash = AIAttackComponent && !bTuna ? AIAttackComponent->DashPower :
        (Own ? Own->DashSpeed : Swim);
    const float Charge = ResolveChargeDuration(AIAttackComponent ? AIAttackComponent->ChargeTime :
        (Own ? Own->ChargeSeconds : 1.0f));
    const float Attack = AIAttackComponent && !bTuna ? AIAttackComponent->MaximumAttackPower :
        ReadStrategyNumber(OwnerPawn, TEXT("Maximum Attack Power"), Own ? Own->MaxAttack : 0.0f);
    const float Threat = Opponent ? Opponent->MaxAttack : 0.0f;
    const float OpponentMobility = FMath::Max(static_cast<float>(ObservedVelocity.Size2D()),
        Opponent ? Opponent->SwimSpeed * 0.6f : 0.0f);
    const float OwnHP = FMath::Max(1.0, ReadStrategyNumber(OwnerPawn, TEXT("HP"), 100.0));

    static const FName Salmon(TEXT("サケ"));
    static const FName Clownfish(TEXT("カクレクマノミ"));
    static const FName Puffer(TEXT("フグ"));
    static const FName Catfish(TEXT("ナマズ"));
    static const FName Tuna(TEXT("マグロ"));
    static const FName Shark(TEXT("サメ"));

    const float Near = 1.0f - FMath::Clamp(Distance / FMath::Max(1.0f, Range), 0.0f, 1.0f);
    const float ApproachSpeed = FMath::Max(150.0f, 0.52f * Swim + 0.30f * Dash - 0.65f * MovingAway);
    const float Approach = 1.0f / (1.0f + 0.38f * (Charge + Distance / ApproachSpeed));
    const float SlowOpponent = 1.0f / (1.0f + OpponentMobility / 600.0f);
    const float Wounded = WoundedTargetValue(HPRatio) * (OwnId == Puffer ? 0.58f : 0.40f);
    const float WealthWeight = OwnId == Puffer ? 0.38f : ((OwnId == Salmon || OwnId == Clownfish) ? 0.42f : 0.24f);
    const float Wealth = WealthWeight * PlanktonTargetValue(Items);
    const bool bStealsPlankton = OwnId == Salmon || OwnId == Clownfish || OwnId == Puffer;
    const float RelativeWealth = Approach * RelativeValue *
        (RelativePlanktonTargetWeight + (bStealsPlankton ? StealingRelativePlanktonWeight : 0.0f));
    const float EstimatedHP = Opponent ? Opponent->MaxHP * HPRatio : MaxHP * HPRatio;
    const float Finish = 0.38f * Approach * FMath::Clamp(0.75f * Attack / FMath::Max(1.0f, EstimatedHP), 0.0f, 1.0f);
    const float Retaliation = 0.32f * FMath::Clamp(Threat / OwnHP, 0.0f, 1.0f) *
        (0.55f + 0.45f * FMath::Max(0.0, FVector::DotProduct(Candidate->GetActorForwardVector(), -Direction)));

    const int32 OtherAttackers = CountOtherAttackers(Candidate);
    float SpeciesBonus = 0.0f;
    if (OwnId == Catfish)
    {
        SpeciesBonus = 0.30f * Near * SlowOpponent - 0.18f * (1.0f - Approach) * (1.0f - SlowOpponent);
    }
    else if (OwnId == Tuna)
    {
        const float CanClose = FMath::Clamp((0.35f * Dash - MovingAway) / FMath::Max(1.0f, 0.35f * Dash), 0.0f, 1.0f);
        SpeciesBonus = 0.26f * (1.0f - Near) * CanClose + 0.15f * CanClose * FMath::Clamp(MovingAway / 1600.0f, 0.0f, 1.0f);
    }
    else if (OwnId == Shark)
    {
        SpeciesBonus = 0.20f * HPRatio * Approach;
    }
    const float Score = (OwnId == Tuna ? 0.29f : 0.43f) * Near + 0.50f * Approach + Wounded +
        Wealth + RelativeWealth + Finish + SpeciesBonus - Retaliation - OtherAttackers * AttackReservationScorePenalty;
    if (bLog)
    {
        UE_LOG(LogTemp, Display, TEXT("[NPC Target] %s -> %s baseScore=%.2f hp=%.2f bonus=%.2f items=%d bonus=%.2f approach=%.2f finish=%.2f risk=%.2f other=%d limit=%d wounded=%d carrying=%d"),
            *GetNameSafe(GetOwner()), *GetNameSafe(Candidate), Score, HPRatio, Wounded, Items, Wealth, Approach, Finish,
            Retaliation, OtherAttackers, GetAttackReservationLimit(Candidate), HPRatio <= 0.50f, Items >= 40);
    }
    return Score;
}

int32 UEnemyAIBrainComponent::CountOtherAttackers(AActor* Candidate) const
{
    int32 Count = 0;
    if (const auto* Attackers = TargetReservations.Find(TWeakObjectPtr<AActor>(Candidate)))
    {
        for (const auto& Entry : *Attackers)
        {
            const auto* Brain = Entry.Get();
            Count += Brain && Brain != this && Brain->IsActiveAttackReservation(Candidate);
        }
    }
    return Count;
}

void UEnemyAIBrainComponent::ReviewAttackTarget()
{
    const double Now = GetWorld()->GetTimeSeconds();
    if (bPlanningFinalDuel || Now < NextAttackTargetReview)
    {
        return;
    }
    NextAttackTargetReview = Now + 1.25;
    float SwitchGain = 0.0f;
    AActor* Candidate = FindPreferredAttackTarget(AttackSearchRadius, false, nullptr, nullptr, &SwitchGain);
    if (!Candidate || Candidate == TargetFishActor)
    {
        return;
    }
    if (SwitchGain > 0.18f)
    {
        ReserveTargetActor(Candidate);
    }
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNPCFishAttackPolicyTest, "Fish.NPC.Strategy.AttackPolicy",
    EAutomationTestFlags::ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FNPCFishAttackPolicyTest::RunTest(const FString& Parameters)
{
    TestEqual(TEXT("Normal prey permits one attacker"), AttackReservationLimit(0.51f, 39), 1);
    TestEqual(TEXT("Half health permits two attackers"), AttackReservationLimit(0.50f, 0), 2);
    TestEqual(TEXT("40 items permit two attackers"), AttackReservationLimit(1.0f, 40), 2);
    TestEqual(TEXT("Quarter health permits three attackers"), AttackReservationLimit(0.25f, 40), 3);
    TestEqual(TEXT("80 items permit three attackers"), AttackReservationLimit(0.50f, 80), 3);
    TestEqual(TEXT("Quarter health with 80 items permits four attackers"), AttackReservationLimit(0.25f, 80), 4);
    TestTrue(TEXT("Wounded prey gains priority"), WoundedTargetValue(0.25f) > WoundedTargetValue(0.50f));
    TestTrue(TEXT("The 40-item movement threshold does not cap wealth priority"),
        PlanktonTargetValue(120) > PlanktonTargetValue(80) && PlanktonTargetValue(80) > PlanktonTargetValue(40));
    return true;
}
#endif
