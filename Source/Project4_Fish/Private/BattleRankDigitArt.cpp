#include "BattleRankDigitArt.h"

#include "Components/Image.h"
#include "Components/SizeBox.h"
#include "Engine/Texture2D.h"

TArray<UTexture2D*> UBattleRankDigitArt::GetRankDigitTextures(int32 Rank) const
{
    if (Rank <= 0)
    {
        return {};
    }

    if (Rank <= 3 && PodiumDigits.IsValidIndex(Rank - 1) && PodiumDigits[Rank - 1])
    {
        return {PodiumDigits[Rank - 1].Get()};
    }

    if (GrayDigits.Num() != 10)
    {
        return {};
    }

    TArray<UTexture2D*> Result;
    for (const TCHAR Digit : FString::FromInt(Rank))
    {
        Result.Add(GrayDigits[Digit - TEXT('0')]);
    }
    return Result;
}

void UBattleRankDigitStrip::SetRankDigitImages(const TArray<UTexture2D*>& Textures, UWidget* PendingLabel, USizeBox* Frame)
{
    ClearChildren();
    constexpr float Height = 132.0f;
    float Width = 0.0f;
    for (UTexture2D* Texture : Textures)
    {
        if (Texture && Texture->GetSizeY() > 0)
        {
            auto* Digit = NewObject<UImage>(this);
            Digit->SetBrushFromTexture(Texture, true);
            const float DigitWidth = Height * Texture->GetSizeX() / Texture->GetSizeY();
            Width += DigitWidth;

            AddChildToHorizontalBox(Digit);
        }
    }

    const bool HasDigits = GetChildrenCount() > 0;
    SetVisibility(HasDigits ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed);
    if (Frame)
    {
        Frame->SetWidthOverride(FMath::Min(Width, 246.0f));
        Frame->SetHeightOverride(Height);
        Frame->SetVisibility(HasDigits ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed);
    }
    if (PendingLabel)
    {
        PendingLabel->SetVisibility(HasDigits ? ESlateVisibility::Collapsed : ESlateVisibility::HitTestInvisible);
    }
}

