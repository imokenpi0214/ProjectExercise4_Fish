#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "CameraStateComponent.generated.h"

class UCameraComponent;
class APlayerController;
class UHookedCameraModifier;
struct FMinimalViewInfo;
class APlayerCameraManager;

USTRUCT(BlueprintType)
struct FCameraStateSettings
{
    GENERATED_BODY()

    // この状態で最終的に目指すFOV
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
    float TargetFOV = 90.0f;

    // この状態へ移行する滑らかさ。小さいほど速い
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera", meta = (ClampMin = "0.01"))
    float SmoothTime = 0.25f;
};

UCLASS(ClassGroup=(Custom), meta=(BlueprintSpawnableComponent))
class PROJECT4_FISH_API UCameraStateComponent : public UActorComponent
{
    GENERATED_BODY()

public:
    UCameraStateComponent();
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|Motion", meta=(ClampMin="0"))
    float TurnBank = 5.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|Motion", meta=(ClampMin="0"))
    float SustainedTurnExtraDegrees = 9.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|Motion", meta=(ClampMin="0"))
    float SustainedTurnDelay = 0.35f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|Motion", meta=(ClampMin="0"))
    float SustainedTurnRiseSeconds = 1.5f;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|Motion", meta=(ClampMin="0"))
    float AccelerationBank = 3.0f;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|Motion", meta=(ClampMin="0"))
    float ChargeMultiplier = 1.65f;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|Motion", meta=(ClampMin="0"))
    float DashLag = 55.0f;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|Motion", meta=(ClampMin="0"))
    float ChargeDrop = 22.0f;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|Motion", meta=(ClampMin="0"))
    float ChargeLevel = 0.65f;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|Motion", meta=(ClampMin="0"))
    float Response = 7.0f;
private:
    FVector PreviousVelocity = FVector::ZeroVector;
    float PreviousYaw = 0;
    float SustainedTurnSeconds = 0;
    int32 SustainedTurnDirection = 0;
    float BankAngle = 0;
    float DashWeight = 0;
    float ChargeWeight = 0;
    bool bTrackingMotion = false;
    void UpdateMotionCamera(float Dt);
public:

protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

public:
    virtual void TickComponent(
        float DeltaTime,
        ELevelTick TickType,
        FActorComponentTickFunction* ThisTickFunction
    ) override;

public:
    // Blueprint側から状態を切り替える関数
    UFUNCTION(BlueprintCallable, Category = "Camera State")
    void SetChargeNow(bool bNewCharge);

    UFUNCTION(BlueprintCallable, Category = "Camera State", meta = (ToolTip = "実際のチャージ進捗（0～1）をFOVに反映します。1でチャージ目標FOVに到達します。チャージ中に呼び出します。"))
    void SetChargeFOVProgress(float Progress);

    UFUNCTION(BlueprintCallable, Category = "Camera State")
    void SetDashNow(bool bNewDash);

    UFUNCTION(BlueprintCallable, Category="Camera State|Hooked", meta=(ToolTip="釣り上げカメラを開始・終了します。Durationは上昇時間（秒）です。"))
    void SetHookedCamera(bool bHooked, float Duration);

    UFUNCTION(BlueprintCallable, Category="Camera State|Hooked", meta=(ToolTip="釣り上げカメラを中断し、視点とカメラ入力を戻します。"))
    void ResetHookedCamera();

    // 現在の状態確認用
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera State")
    bool Charge_Now = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera State")
    bool Dash_Now = false;

    // プランナーがDetailsで調整する項目
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Settings")
    FCameraStateSettings NormalSettings;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Settings")
    FCameraStateSettings ChargeSettings;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Settings")
    FCameraStateSettings DashSettings;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="総旋回角度（度）です。", ClampMin="0"))
    float HookOrbitDegrees = 360.0f;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="オンで反時計回りに旋回します。"))
    bool bHookCounterClockwise = false;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="開始時の俯角（度）です。", ClampMin="0", ClampMax="89"))
    float HookStartDepression = 12.0f;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="終了時の俯角（度）です。", ClampMin="0", ClampMax="89"))
    float HookEndDepression = 85.0f;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="旋回中心からの距離（cm）です。", ClampMin="1"))
    float HookCameraDistance = 450.0f;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="カメラのワールド座標オフセット（cm）です。"))
    FVector HookCameraOffset = FVector::ZeroVector;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="終盤の旋回中心の開始位置からの高さ（cm）です。", ClampMin="0"))
    float HookPassFocusHeight = 420.0f;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="固定位置への移行を始める進捗です。", ClampMin="0", ClampMax="0.99"))
    float HookAnchorStartAlpha = 0.55f;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="旋回のイージング指数です。1は線形です。", ClampMin="1"))
    float HookOrbitEase = 1.6f;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="俯角のイージング指数です。1は線形です。", ClampMin="1"))
    float HookPitchEase = 2.0f;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="位置のイージング指数です。1は線形です。", ClampMin="1"))
    float HookPositionEase = 2.0f;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="通常視点からの補間時間（秒）です。", ClampMin="0"))
    float HookBlendInTime = 0.25f;

    UPROPERTY(EditAnywhere, Category="Camera Settings|Hooked", meta=(ToolTip="演出のFOV（度）です。0は通常のFOVを使います。", ClampMin="0", ClampMax="170"))
    float HookFieldOfView = 0.0f;

private:
    UPROPERTY()
    UCameraComponent* CameraComponent = nullptr;

    friend class UHookedCameraModifier;

    UPROPERTY(Transient)
    TObjectPtr<UHookedCameraModifier> HookModifier;

    TWeakObjectPtr<APlayerController> HookController;
    TWeakObjectPtr<APlayerCameraManager> HookManager;
    FVector HookOrigin = FVector::ZeroVector;
    double HookStartedAt = 0.0;
    float HookDuration = 0.0f;
    TOptional<double> HookStartYaw;

    bool CanShowHookedCamera() const;
    void ApplyHookedCamera(FMinimalViewInfo& View);

    float FOVVelocity = 0.0f;
    TOptional<float> ChargeStartFOV;
    TOptional<float> ChargeFOVProgress;

private:
    const FCameraStateSettings& GetCurrentCameraSettings() const;

    static float SmoothDampFloat(
        float Current,
        float Target,
        float& CurrentVelocity,
        float SmoothTime,
        float DeltaTime
    );
};
