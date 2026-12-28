#include "FishScreenAudio.h"
#include "FishBGMManager.h"
#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/HorizontalBox.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "Kismet/GameplayStatics.h"
#include "Sound/SoundBase.h"

void UFishScreenAudio::PlayCountdownStep(const UObject* WorldContextObject, int32 Index, int32& PreviousStep,
    USoundBase* Start, USoundBase* One, USoundBase* Two, USoundBase* Three)
{
    // Index zero is START. Reserve the default state (zero) for an unseen widget.
    USoundBase* Sounds[] = {Start, One, Two, Three};
    if (Index < 0 || Index > 3 || PreviousStep == Index + 1) return;
    PreviousStep = Index + 1;
    UGameplayStatics::PlaySound2D(WorldContextObject, Sounds[Index]);
}

void UFishScreenAudio::NotifyWaitingRoomJoins(const UObject* WorldContextObject, int32& LastJoinId, USoundBase* Arrival)
{
    UWorld* World = WorldContextObject->GetWorld();
    auto* Controller = World ? World->GetFirstPlayerController() : nullptr;
    auto* State = World ? World->GetGameState() : nullptr;
    if (!State || !Controller || !Controller->PlayerState) return;

    // UE assigns increasing IDs on login. Older players can replicate after our own state.
    const int32 LocalId = Controller->PlayerState->GetPlayerId();
    if (LocalId < 0) return;
    LastJoinId = FMath::Max(LastJoinId, LocalId);
    int32 Latest = LastJoinId;
    for (const APlayerState* Player : State->PlayerArray)
    {
        if (!IsValid(Player) || Player->IsInactive() || Player->IsABot() || Player->GetPlayerId() <= LastJoinId) continue;
        UGameplayStatics::PlaySound2D(WorldContextObject, Arrival);
        Latest = FMath::Max(Latest, Player->GetPlayerId());
    }
    LastJoinId = Latest;
}

namespace
{
    UHorizontalBox* ScoreStrip(UUserWidget* Screen)
    {
        if (!Screen || !Screen->WidgetTree) return nullptr;
        auto* Number = Cast<UUserWidget>(Screen->WidgetTree->FindWidget(TEXT("ResultScoreDigits")));
        return Number && Number->WidgetTree ? Number->WidgetTree->FindWidget<UHorizontalBox>(TEXT("DigitRow")) : nullptr;
    }
}

void UFishScreenAudio::PrepareScoreDigits(UUserWidget* Screen)
{
    if (auto* Strip = ScoreStrip(Screen))
        for (UWidget* Digit : Strip->GetAllChildren()) Digit->SetVisibility(ESlateVisibility::Hidden);
}

void UFishScreenAudio::RevealScoreDigits(UUserWidget* Screen, double Elapsed, USoundBase* CountSound, USoundBase* TitleLoop)
{
    constexpr double FirstDigit = 0.12;
    constexpr double Interval = 0.14;
    if (Elapsed < FirstDigit) return;
    auto* Strip = ScoreStrip(Screen);
    if (!Strip) return;
    const int32 Count = Strip->GetChildrenCount();
    for (int32 Index = 0; Index < Count; ++Index)
    {
        UWidget* Digit = Strip->GetChildAt(Index);
        if (Digit->GetVisibility() != ESlateVisibility::Hidden) continue;
        if (Elapsed < FirstDigit + Index * Interval) return;
        Digit->SetVisibility(ESlateVisibility::HitTestInvisible);
        UGameplayStatics::PlaySound2D(Screen, CountSound);
        if (Index == Count - 1)
            Screen->GetGameInstance()->GetSubsystem<UFishBGMManager>()->PlayLocalResultLoop(TitleLoop);
        return;
    }
}


