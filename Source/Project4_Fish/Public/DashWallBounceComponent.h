
#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "GameFramework/RootMotionSource.h"
#include "DashWallBounceComponent.generated.h"

class UPrimitiveComponent;
class ACharacter;
class FLifetimeProperty;

USTRUCT()
struct FRootMotionSource_FishWallBounce : public FRootMotionSource
{
    GENERATED_BODY()

    FVector Direction = FVector::ZeroVector;
    float InitialSpeed = 0.0f;
    float Deceleration = 0.0f;

    virtual FRootMotionSource* Clone() const override;
    virtual UScriptStruct* GetScriptStruct() const override;
    virtual bool Matches(const FRootMotionSource* Other) const override;
    virtual bool NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess) override;
    virtual void PrepareRootMotion(float SimulationTime, float MovementTickTime,
        const ACharacter& Character, const UCharacterMovementComponent& Movement) override;
};

template<>
struct TStructOpsTypeTraits<FRootMotionSource_FishWallBounce>
    : public TStructOpsTypeTraitsBase2<FRootMotionSource_FishWallBounce>
{
    enum { WithNetSerializer = true, WithCopy = true };
};

// 壁衝突開始イベント
DECLARE_DYNAMIC_MULTICAST_DELEGATE(
    FOnWallBounceStarted
);

// スタン終了イベント
DECLARE_DYNAMIC_MULTICAST_DELEGATE(
    FOnWallBounceEnded
);

// 壁衝突ダメージ用イベント
// 衝突直前の水平速度をBlueprintへ通知する
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(
    FOnWallBounceDamage,
    float,
    ImpactSpeed
);

UCLASS(
    ClassGroup=(Custom),
    meta=(BlueprintSpawnableComponent)
)
class PROJECT4_FISH_API UDashWallBounceComponent
    : public UActorComponent
{
    GENERATED_BODY()

public:

    UDashWallBounceComponent();

    virtual void GetLifetimeReplicatedProps(
        TArray<FLifetimeProperty>& OutLifetimeProps
    ) const override;

    // ダッシュ状態を設定
    UFUNCTION(BlueprintCallable, Category="Wall Bounce")
    void SetDashActive(bool bActive);

    // スタン状態を取得
    UFUNCTION(BlueprintPure, Category="Wall Bounce")
    bool IsWallStunned() const;

    // 壁衝突開始時にBPへ通知
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Wall Bounce|Debug", meta=(ToolTip="壁反射の衝突・RPC・判定結果をログに表示します。調査時に有効にします。"))
    bool bDebugWallBounce = false;

    UPROPERTY(BlueprintAssignable, Category="Wall Bounce")
    FOnWallBounceStarted OnWallBounceStarted;

    // スタン終了時にBPへ通知
    UPROPERTY(BlueprintAssignable, Category="Wall Bounce")
    FOnWallBounceEnded OnWallBounceEnded;

    // 壁衝突がサーバーで確定したときに通知
    // ImpactSpeedには衝突前の水平速度を渡す
    UPROPERTY(BlueprintAssignable, Category="Wall Bounce")
    FOnWallBounceDamage OnWallBounceDamage;

protected:

    virtual void BeginPlay() override;

    virtual void TickComponent(
        float DeltaTime,
        ELevelTick TickType,
        FActorComponentTickFunction* ThisTickFunction
    ) override;

    // ダッシュ中かどうか
    UPROPERTY(BlueprintReadOnly, Category="Wall Bounce")
    bool bDashActive = false;

    // サーバーが確定したスタン状態
    UPROPERTY(
        ReplicatedUsing=OnRep_IsStunned,
        BlueprintReadOnly,
        Category="Wall Bounce"
    )
    bool bIsStunned = false;

    // 壁に対する衝突角度
    UPROPERTY(
        EditAnywhere,
        BlueprintReadWrite,
        Category="Wall Bounce|Settings"
    )
    float BounceAngle = 45.0f;

    // スタン時間
    UPROPERTY(
        EditAnywhere,
        BlueprintReadWrite,
        Category="Wall Bounce|Settings"
    )
    float StunDuration = 0.8f;

    // ノックバック初速
    UPROPERTY(
        EditAnywhere,
        BlueprintReadWrite,
        Category="Wall Bounce|Settings"
    )
    float BounceSpeed = 600.0f;

    // ノックバック減速度
    UPROPERTY(
        EditAnywhere,
        BlueprintReadWrite,
        Category="Wall Bounce|Settings"
    )
    float BounceDeceleration = 900.0f;

    // スタン状態の同期通知
    UFUNCTION()
    void OnRep_IsStunned();

    // クライアントからサーバーへ衝突を報告
    UFUNCTION(Server, Reliable)
    void ServerRequestWallBounce(FVector_NetQuantize HitLocation,
        FVector_NetQuantizeNormal WallNormal, float ClientImpactTime, int32 Prediction);

    UFUNCTION(Client, Reliable)
    void ClientRejectWallBounce(int32 Prediction);

    UFUNCTION()
    void OnCapsuleHit(
        UPrimitiveComponent* HitComponent,
        AActor* OtherActor,
        UPrimitiveComponent* OtherComp,
        FVector NormalImpulse,
        const FHitResult& Hit
    );

private:
    bool bLocalBounceActive = false;
    FVector BounceDirection = FVector::ZeroVector;
    double BounceStartedAt = 0.0;
    uint16 BounceSourceId = 0;
    int32 LocalPrediction = 0;

    double GetServerTime() const;
    bool CanBounce(const FVector& Velocity, const FVector& WallNormal) const;
    void StartWallBounce(const FVector& WallNormal, double ImpactTime);
    void InstallBounceMotion(float Elapsed);
    void EndStun();
};
