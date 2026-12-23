#include "BattleResultBehaviorComponent.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Internationalization/StringTable.h"
#include "Internationalization/StringTableCore.h"
#include "Kismet/KismetTextLibrary.h"
#include "UObject/UnrealType.h"

namespace
{
const FName MarkEvent(TEXT("OnMarkedByEnemy"));
const FName PlanktonEvent(TEXT("OnItemAmoutChanged"));

TOptional<int64> ReadCount(const UObject* Object, FName Name)
{
    if (Object)
    {
        if (const auto* Property = FindFProperty<FNumericProperty>(Object->GetClass(), Name))
        {
            const void* Value = Property->ContainerPtrToValuePtr<void>(Object);
            return Property->IsInteger() ? Property->GetSignedIntPropertyValue(Value)
                                         : FMath::FloorToInt64(Property->GetFloatingPointPropertyValue(Value));
        }
    }
    return {};
}

void BindEvent(UObject* Source, FName Event, UObject* Listener, FName Handler, bool bBind)
{
    if (!Source)
    {
        return;
    }
    if (const auto* Property = FindFProperty<FMulticastDelegateProperty>(Source->GetClass(), Event))
    {
        void* Storage = Property->ContainerPtrToValuePtr<void>(Source);
        FScriptDelegate Delegate;
        Delegate.BindUFunction(Listener, Handler);
        if (bBind)
        {
            Property->AddDelegate(Delegate, Source, Storage);
        }
        else
        {
            Property->RemoveDelegate(Delegate, Source, Storage);
        }
    }
}

void AddCondition(TArray<int32>& Matches, int32 Category, bool bMatches)
{
    if (bMatches)
    {
        Matches.Add(Category);
    }
}
}

void UBattleResultBehaviorComponent::BeginPlay()
{
    Super::BeginPlay();
    Controller = Cast<APlayerController>(GetOwner());
    if (APlayerController* Player = Controller.Get())
    {
        BindEvent(Player, MarkEvent, this, GET_FUNCTION_NAME_CHECKED(UBattleResultBehaviorComponent, RecordMark), true);
        Player->OnPossessedPawnChanged.AddDynamic(this, &UBattleResultBehaviorComponent::FollowPawn);
        FollowPawn(nullptr, Player->GetPawn());
        SpawnObserver = GetWorld()->AddOnActorSpawnedHandler(
            FOnActorSpawned::FDelegate::CreateUObject(this, &UBattleResultBehaviorComponent::ObserveOpponent));
        for (TActorIterator<APawn> It(GetWorld()); It; ++It)
        {
            ObserveOpponent(*It);
        }
    }
}

void UBattleResultBehaviorComponent::EndPlay(const EEndPlayReason::Type Reason)
{
    if (APlayerController* Player = Controller.Get())
    {
        BindEvent(Player, MarkEvent, this, GET_FUNCTION_NAME_CHECKED(UBattleResultBehaviorComponent, RecordMark), false);
        Player->OnPossessedPawnChanged.RemoveDynamic(this, &UBattleResultBehaviorComponent::FollowPawn);
    }
    if (SpawnObserver.IsValid() && GetWorld())
    {
        GetWorld()->RemoveOnActorSpawnedHandler(SpawnObserver);
    }
    UnbindPawn();
    Super::EndPlay(Reason);
}

void UBattleResultBehaviorComponent::FollowPawn(APawn* Previous, APawn* Current)
{
    UnbindPawn();
    Subject = Current;
    PreviousPlankton = ReadCount(Current, TEXT("ItemAmout")).Get(0);
    if (Current)
    {
        Opponents.Remove(FObjectKey(Current));
        BindEvent(Current, PlanktonEvent, this, GET_FUNCTION_NAME_CHECKED(UBattleResultBehaviorComponent, RecordPlankton), true);
    }
}

void UBattleResultBehaviorComponent::UnbindPawn()
{
    BindEvent(Subject.Get(), PlanktonEvent, this, GET_FUNCTION_NAME_CHECKED(UBattleResultBehaviorComponent, RecordPlankton), false);
}

bool UBattleResultBehaviorComponent::IsPlaying() const
{
    const auto* State = GetWorld() ? GetWorld()->GetGameState() : nullptr;
    const auto* Phase = State ? FindFProperty<FByteProperty>(State->GetClass(), TEXT("BattlePhase")) : nullptr;
    return Phase && Phase->GetPropertyValue_InContainer(State) == 1;
}

void UBattleResultBehaviorComponent::ObserveOpponent(AActor* Actor)
{
    const auto* Pawn = Cast<APawn>(Actor);
    if (Pawn && Pawn != Subject.Get() && FindFProperty<FIntProperty>(Pawn->GetClass(), TEXT("BattleEliminationKills")))
    {
        Opponents.Add(FObjectKey(Pawn));
    }
}

void UBattleResultBehaviorComponent::RecordMark(APawn* MarkingEnemy)
{
    if (MarkingEnemy && MarkingEnemy != Subject.Get() && IsPlaying())
    {
        ObserveOpponent(MarkingEnemy);
        MarkingOpponents.Add(FObjectKey(MarkingEnemy));
    }
}

void UBattleResultBehaviorComponent::RecordPlankton(int32 ItemAmout)
{
    if (IsPlaying())
    {
        PlanktonGained += FMath::Max(0, ItemAmout - PreviousPlankton);
    }
    PreviousPlankton = ItemAmout;
}

FText UBattleResultBehaviorComponent::DrawBehaviorComment(const UStringTable* Comments)
{
    if (!DrawnComment.IsEmpty() || !Comments)
    {
        return DrawnComment;
    }

    const APlayerController* Player = Controller.Get();
    const APawn* Pawn = Subject.Get();
    const auto Attacks = ReadCount(Player, TEXT("AttackCount"));
    const auto Fishing = ReadCount(Player, TEXT("FishingCount"));
    const auto Purchased = ReadCount(Player, TEXT("PurchasedFishTypeCount"));
    const int64 Kills = FMath::Max(ReadCount(Player, TEXT("KillCount")).Get(0),
                                  ReadCount(Pawn, TEXT("BattleEliminationKills")).Get(0));

    int32 OwnedSpecies = Purchased.Get(0);
    if (Pawn)
    {
        if (const auto* FishTypes = FindFProperty<FArrayProperty>(Pawn->GetClass(), TEXT("PurchasedFishTypes")))
        {
            OwnedSpecies = FMath::Max(OwnedSpecies, FScriptArrayHelper(FishTypes, FishTypes->ContainerPtrToValuePtr<void>(Pawn)).Num());
        }
    }

    TArray<int32> Matches;
    AddCondition(Matches, 1, !Opponents.IsEmpty() && Opponents.Includes(MarkingOpponents) && MarkingOpponents.Num() == Opponents.Num());
    AddCondition(Matches, 2, ReadCount(Player, TEXT("EmptyFishingStreak")).Get(-1) >= 5);
    AddCondition(Matches, 3, ReadCount(Player, TEXT("FullFishingCount")).Get(-1) >= 5);
    AddCondition(Matches, 4, Attacks.Get(-1) >= 30);
    AddCondition(Matches, 5, ReadCount(Player, TEXT("DamageReceivedCount")).Get(-1) >= 30);
    AddCondition(Matches, 6, bControllerCountersTrackZeroOccurrences && Attacks.Get(-1) == 0);
    AddCondition(Matches, 7, Kills >= 11);
    AddCondition(Matches, 8, PlanktonGained >= 100 && bControllerCountersTrackZeroOccurrences && Fishing.Get(-1) == 0);
    AddCondition(Matches, 9, OwnedSpecies >= 7);
    AddCondition(Matches, 10, ReadCount(Pawn, TEXT("Pay")).Get(-1) >= 1000 && bControllerCountersTrackZeroOccurrences && Purchased.Get(-1) == 0);

    const int32 Category = Matches.IsEmpty() ? 11 : Matches[FMath::RandHelper(Matches.Num())];
    const FString Prefix = FString::Printf(TEXT("%02d."), Category);
    TArray<FString> Keys;
    Comments->GetStringTable()->EnumerateSourceStrings([&](const FString& Key, const FString&)
    {
        if (Key.StartsWith(Prefix))
        {
            Keys.Add(Key);
        }
        return true;
    });
    if (!Keys.IsEmpty())
    {
        DrawnComment = UKismetTextLibrary::TextFromStringTable(Comments->GetStringTableId(), Keys[FMath::RandHelper(Keys.Num())]);
    }
    return DrawnComment;
}


