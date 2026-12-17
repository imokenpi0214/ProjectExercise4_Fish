#include "BattleNumberArt.h"
#include "Components/Image.h"
#include "Engine/Texture2D.h"

TArray<UTexture2D*> UBattleNumberArtLibrary::GetNumberDigitTextures(int32 Number, const TArray<UTexture2D*>& Digits, int32 Offset)
{
    if (Number < 0 || Offset < 0 || Offset + 10 > Digits.Num())
    {
        return {};
    }

    TArray<UTexture2D*> Result;
    for (const TCHAR Digit : FString::FromInt(Number))
    {
        Result.Add(Digits[Offset + Digit - TEXT('0')]);
    }
    return Result;
}

float UBattleNumberDigitStrip::FillDigitStrip(UHorizontalBox& Strip, const TArray<UTexture2D*>& Textures,
                                             float Height, float MaxWidth, bool bUseNaturalSize)
{
    Strip.ClearChildren();
    float Width = 0.f;
    for (UTexture2D* Texture : Textures)
    {
        if (Texture && Texture->GetSizeY() > 0)
        {
            Width += Height * Texture->GetSizeX() / Texture->GetSizeY();
        }
    }

    const float Scale = MaxWidth > 0.f && Width > MaxWidth ? MaxWidth / Width : 1.f;
    for (UTexture2D* Texture : Textures)
    {
        if (!Texture || Texture->GetSizeY() <= 0)
        {
            continue;
        }
        auto* Digit = NewObject<UImage>(&Strip);
        Digit->SetBrushFromTexture(Texture, true);
        if (!bUseNaturalSize)
        {
            const float DigitHeight = Height * Scale;
            FSlateBrush Brush = Digit->GetBrush();
            Brush.ImageSize = FVector2D(DigitHeight * Texture->GetSizeX() / Texture->GetSizeY(), DigitHeight);
            Digit->SetBrush(Brush);
        }
        Strip.AddChildToHorizontalBox(Digit);
    }
    return Width * Scale;
}

void UBattleNumberDigitStrip::SetNumberDigitImages(const TArray<UTexture2D*>& Textures, float Height, float MaxWidth)
{
    FillDigitStrip(*this, Textures, Height, MaxWidth, false);
}
