#include "BattleRankDigitArt.h"
#include "BattleNumberArt.h"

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

    TArray<UTexture2D*> Digits;
    for (const auto& Texture : GrayDigits)
    {
        Digits.Add(Texture.Get());
    }
    return UBattleNumberArtLibrary::GetNumberDigitTextures(Rank, Digits);
}

void UBattleRankDigitStrip::SetRankDigitImages(const TArray<UTexture2D*>& Textures, UWidget* PendingLabel, USizeBox* Frame)
{
    constexpr float Height = 132.0f;
    const float Width = UBattleNumberDigitStrip::FillDigitStrip(*this, Textures, Height, 0.f, true);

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

