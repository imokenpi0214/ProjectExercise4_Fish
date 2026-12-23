#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "UObject/ObjectKey.h"
#include "BattleResultBehaviorComponent.generated.h"

class APawn;
class APlayerController;
class UStringTable;

UCLASS(Blueprintable)
class PROJECT4_FISH_API UBattleResultBehaviorComponent : public UActorComponent
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category="Result")
    FText DrawBehaviorComment(const UStringTable* Comments);

protected:
    void BeginPlay() override;
    void EndPlay(const EEndPlayReason::Type Reason) override;

    // A declared counter at its default zero does not yet establish a tracked match.
    UPROPERTY(EditDefaultsOnly, Category="Result", meta=(DisplayName="Controller Counters Track Zero Occurrences"))
    bool bControllerCountersTrackZeroOccurrences = false;

private:
    UFUNCTION()
    void FollowPawn(APawn* Previous, APawn* Current);

    UFUNCTION()
    void RecordMark(APawn* MarkingEnemy);

    UFUNCTION()
    void RecordPlankton(int32 ItemAmout);

    void ObserveOpponent(AActor* Actor);
    void UnbindPawn();
    bool IsPlaying() const;

    TWeakObjectPtr<APlayerController> Controller;
    TWeakObjectPtr<APawn> Subject;
    FDelegateHandle SpawnObserver;
    TSet<FObjectKey> Opponents;
    TSet<FObjectKey> MarkingOpponents;
    int64 PlanktonGained = 0;
    int32 PreviousPlankton = 0;
    FText DrawnComment;
};


