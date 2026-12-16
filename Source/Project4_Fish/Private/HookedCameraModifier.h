#pragma once

#include "Camera/CameraModifier.h"
#include "HookedCameraModifier.generated.h"

class UCameraStateComponent;

UCLASS()
class UHookedCameraModifier : public UCameraModifier
{
    GENERATED_BODY()

public:
    virtual bool ModifyCamera(float DeltaTime, FMinimalViewInfo& InOutPOV) override;

    TWeakObjectPtr<UCameraStateComponent> CameraState;
};
