#pragma once
#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "FishMusicToast.generated.h"

UCLASS()
class PROJECT4_FISH_API UFishMusicToast : public UUserWidget
{
    GENERATED_BODY()
public:
    void ShowTrack(FString Name);
protected:
    virtual void NativeTick(const FGeometry& Geometry, float DeltaSeconds) override;
private:
    double Started = 0.;
};
