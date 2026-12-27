#include "FishMusicToast.h"
#include "Blueprint/WidgetTree.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/Border.h"
#include "Components/VerticalBox.h"
#include "Components/TextBlock.h"
#include "Engine/World.h"

void UFishMusicToast::ShowTrack(FString Name)
{
    Name.RemoveFromStart(TEXT("Gyorui_BGM_"));
    if (Name == TEXT("GyoruiBGMtitle")) Name = TEXT("TITLE");

    UBorder* Card = WidgetTree->ConstructWidget<UBorder>();
    UCanvasPanel* Root = WidgetTree->ConstructWidget<UCanvasPanel>();
    WidgetTree->RootWidget = Root;
    UCanvasPanelSlot* Corner = Root->AddChildToCanvas(Card);
    Corner->SetAnchors(FAnchors(1.f,0.f));
    Corner->SetAlignment(FVector2D(1,0));
    Corner->SetAutoSize(true);
    Corner->SetPosition(FVector2D(-24,22));
    Card->SetBrushColor(FLinearColor(.005f,.025f,.045f,.83f));
    Card->SetPadding(FMargin(22,10,24,13));
    UVerticalBox* Lines = WidgetTree->ConstructWidget<UVerticalBox>();
    Card->SetContent(Lines);
    auto AddLine = [&](const FString& Text, int32 Size, FLinearColor Color)
    {
        UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>();
        Label->SetFont(FCoreStyle::GetDefaultFontStyle(TEXT("Bold"),Size));
        Label->SetText(FText::FromString(Text));
        Label->SetColorAndOpacity(FSlateColor(Color));
        Label->SetJustification(ETextJustify::Right);
        Lines->AddChildToVerticalBox(Label);
    };
    AddLine(TEXT("\u266A   NOW PLAYING"),12,FLinearColor(.15f,1.f,.88f));
    AddLine(Name,23,FLinearColor::White);
    SetVisibility(ESlateVisibility::HitTestInvisible);
    SetRenderOpacity(0.f);
    AddToViewport(500);



    Started = FPlatformTime::Seconds();
}

void UFishMusicToast::NativeTick(const FGeometry& Geometry, float DeltaSeconds)
{
    Super::NativeTick(Geometry,DeltaSeconds);
    const float Age = float(FPlatformTime::Seconds()-Started);
    constexpr float Duration = 5.f;
    constexpr float FadeIn = .5f;
    constexpr float FadeOut = 1.f;
    SetRenderOpacity(FMath::Clamp(FMath::Min(Age/FadeIn,(Duration-Age)/FadeOut),0.f,1.f));
    if (Age >= Duration) RemoveFromParent();
}

