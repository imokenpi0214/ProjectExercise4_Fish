#pragma once

#include "Kismet/BlueprintFunctionLibrary.h"
#include "FishMovementLibrary.generated.h"

class ACharacter;

UCLASS()
class PROJECT4_FISH_API UFishMovementLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category="Fish|Movement", meta=(ToolTip="現在の移動と保留中の入力・力・Launchを停止します。継続的な移動禁止は呼び出し側で管理します。"))
    static void StopMovementCompletely(ACharacter* Character);

    UFUNCTION(BlueprintCallable, Category="Fish|Movement", meta=(ToolTip="チャージ開始時に一度呼び、現在の水平速度を0〜100%抑制します。100%では保留入力と移動要求も停止します。"))
    static void ApplyChargeInertiaSuppression(ACharacter* Character, float SuppressionPercent);
};
