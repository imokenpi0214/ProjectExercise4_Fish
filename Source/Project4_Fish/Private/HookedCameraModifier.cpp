#include "HookedCameraModifier.h"

#include "CameraStateComponent.h"

bool UHookedCameraModifier::ModifyCamera(float DeltaTime, FMinimalViewInfo& InOutPOV)
{
    if (UCameraStateComponent* State = CameraState.Get())
    {
        State->ApplyHookedCamera(InOutPOV);
    }

    return false;
}
