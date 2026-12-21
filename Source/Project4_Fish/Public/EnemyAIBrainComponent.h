#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "FishAITypes.h"
#include "EnemyAIBrainComponent.generated.h"


UENUM(BlueprintType, meta=(ToolTip="NPCのHPに応じた魚種購入・切替の目的です。"))
enum class ENPCFishPurchasePurpose : uint8
{
    None UMETA(DisplayName="未確定", ToolTip="有効な購入目的がありません。"),
    Evasion UMETA(DisplayName="回避", ToolTip="スピード系を優先します。"),
    Disruption UMETA(DisplayName="妨害", ToolTip="妨害系を優先します。"),
    Domination UMETA(DisplayName="蹂躙", ToolTip="パワー系を優先します。")
};

UENUM(BlueprintType, meta=(ToolTip="NPCが購入や切替の候補を探す魚種カテゴリです。"))
enum class ENPCFishPurchaseCategory : uint8
{
    None UMETA(DisplayName="候補なし", ToolTip="今回のカテゴリ選択を行いません。"),
    Speed UMETA(DisplayName="スピード", ToolTip="スピード系を候補にします。"),
    Disruption UMETA(DisplayName="妨害", ToolTip="妨害系を候補にします。"),
    Power UMETA(DisplayName="パワー", ToolTip="パワー系を候補にします。")
};

UENUM(BlueprintType, meta=(ToolTip="NPCの魚種選択の結果です。"))
enum class ENPCFishPurchaseDecision : uint8
{
    Skip UMETA(DisplayName="見送り", ToolTip="対象となる魚種を変更しません。"),
    EquipOwned UMETA(DisplayName="無料切替", ToolTip="購入済み魚種へ無料で切り替えます。"),
    Purchase UMETA(DisplayName="新規購入", ToolTip="選んだ魚種の購入と切替を試します。"),
    SavePay UMETA(DisplayName="貯金", ToolTip="新規購入を見送りPayを温存します。")
};

USTRUCT(BlueprintType, meta=(ToolTip="BlueprintがDataTableと所有一覧から組み立てるNPCの魚種候補です。"))
struct FNPCFishPurchaseCandidate
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ToolTip="魚種を一意に識別するDataTableの行名です。現在魚種やサメの指定も同じ形式にします。"))
    FName FishId = NAME_None;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ToolTip="Blueprintで設定する魚種カテゴリです。初期魚種は未分類にします。"))
    ENPCFishPurchaseCategory Category = ENPCFishPurchaseCategory::None;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ToolTip="魚種データテーブルの購入価格（Pay）です。"))
    int32 Price = 0;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ToolTip="魚種が購入済みならTrueです。"))
    bool bOwned = false;
};

USTRUCT(BlueprintType, meta=(ToolTip="NPCの帰還・購入評価に使う魚種データです。価格と性能は現在のDataTableから渡します。"))
struct FNPCStrategyFish
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ToolTip="魚種を特定するDT_FishDataの行名です。"))
    FName FishId = NAME_None;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ToolTip="再購入にも適用する正規価格（UoPay）です。"))
    int32 Price = 0;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ToolTip="この魚種の最大HP。帰還後はこのHPで評価します。"))
    float MaxHP = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ToolTip="プランクトンを持たないときの通常速度（cm/秒）です。"))
    float SwimSpeed = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ToolTip="魚種のダッシュ最高速度（cm/秒）です。"))
    float DashSpeed = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ToolTip="攻撃力補正などを適用した魚種の最大攻撃力です。"))
    float MaxAttack = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ToolTip="魚種のチャージ完了時間（秒）です。"))
    float ChargeSeconds = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ClampMin="0", ClampMax="1", ToolTip="固有能力の戦闘価値（0～1）。大きいほど戦闘向けとして評価します。"))
    float AbilityValue = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ClampMin="0", ClampMax="1", ToolTip="強奪などの資金形成能力の価値（0～1）。大きいほど序盤の購入候補になりやすくなります。"))
    float EconomyValue = 0.0f;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnOwnedFishSwitchRequested);

class AAIController;
class UEnemyAIAttackComponent;


DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnHookSearchRequested);


/**
 * 敵AIの判断を担当するコンポーネント。
 *
 * 主な役割：
 * - AIモード管理
 * - Wander / SpawnMove / Devour / Attack / Flee / GoToHook
 * - Aルール移動
 * - 前進＋ゆっくり旋回移動
 * - アクティブGoal Point検索要求
 * - 攻撃前の角度チェック
 * - ターゲット予約管理
 * - 親BP_PlayerBase側のItemAmount参照
 * - ぐるぐる回り続ける状態の検知とリカバリー
 * - BP_GoalPoint側のIs Active確認
 * - 同じ魚への攻撃継続による飽き処理
 * - Wander中の魚の視界判定
 *
 *
 * =========================================================
 * Goal Active確認について
 * =========================================================
 *
 * TargetHookActorがActorとして存在していても、
 * GoalPoint側でActiveSelfがfalseになっている場合がある。
 *
 * その状態で IsValid(TargetHookActor) だけを見ると、
 * AIは非アクティブGoalへ向かい続けてしまう。
 *
 * そのため、IsHookTargetValid() では、
 *
 * - Actorとして有効か
 * - BP_GoalPoint側の Is Active / IsActive がtrueか
 *
 * の両方を見る。
 *
 *
 * =========================================================
 * Boredom / 飽きについて
 * =========================================================
 *
 * 同じ魚への攻撃が継続するたびに、
 * CurrentBoredomChanceを増加させる。
 *
 * CurrentBoredomChanceそのものが
 * 「攻撃をキャンセルする確率」になる。
 *
 * 飽きによって攻撃をキャンセルした場合：
 *
 * - CurrentBoredomChance = 0
 * - ターゲット予約解除
 * - Wanderへ戻る
 * - 2～6秒のAttackLock
 *
 *
 * =========================================================
 * Vision / 視界について
 * =========================================================
 *
 * Wander中に敵を発見する際、
 * 単純な距離だけではなく魚の正面方向を視界として扱う。
 *
 * 判定：
 *
 * 1. 対象までの距離
 * 2. 自分のForwardと対象方向との角度差
 * 3. LineTraceによる壁・遮蔽物
 *
 * をすべて満たした魚だけを発見する。
 *
 * VisionHalfAngle = 30 の場合、
 * 正面から左右30度、
 * 合計60度の扇形が視界になる。
 */
UCLASS(ClassGroup=(Custom), meta=(BlueprintSpawnableComponent))
class PROJECT4_FISH_API UEnemyAIBrainComponent : public UActorComponent
{
    GENERATED_BODY()


public:

    UEnemyAIBrainComponent();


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

    // =========================================================
    // イベントディスパッチャ
    // =========================================================

    UPROPERTY(BlueprintAssignable, Category="AI|GoToHook")
    FOnHookSearchRequested OnHookSearchRequested;


public:

    // =========================================================
    // BPから呼ぶ公開関数
    // =========================================================

    UFUNCTION(BlueprintCallable, Category="AI|Mode")
    void SetAIMode(EEnemyAIMode NewMode);


    UFUNCTION(BlueprintCallable, Category="AI|Target")
    void SetCollectItemGroupTarget(AActor* NewGroupActor);


    UFUNCTION(BlueprintCallable, Category="AI|GoToHook")
    void SetHookTarget(AActor* NewHookActor);


    UFUNCTION(BlueprintCallable, Category="AI|Collect")
    void NotifyPlanktonCollected();


    UFUNCTION(BlueprintCallable, Category="AI|Collect")
    void ResetAICarryState();


    UFUNCTION(BlueprintCallable, Category="AI|Combat")
    void NotifyDamaged(
        float CurrentHP,
        float MaxHP,
        AActor* DamageCauser
    );


    UFUNCTION(BlueprintCallable, Category="AI|Combat")
    void NotifyAttackHit(
        AActor* HitActor,
        float CurrentHP,
        float MaxHP,
        bool bHitActorBecameFlee
    );


    UFUNCTION(BlueprintCallable, Category="AI|Protection")
    void LockAttackForSeconds(float Duration);


    UFUNCTION(BlueprintCallable, BlueprintPure, Category="AI|Protection")
    bool IsAttackLocked() const;


    UFUNCTION(BlueprintCallable, BlueprintPure, Category="AI|GoToHook")
    bool IsWaitingForHook() const;

    UFUNCTION(BlueprintCallable, Category="AI|Ability")
    void SetSpecialMovementActive(bool bActive);

    UFUNCTION(BlueprintCallable, BlueprintPure, Category="AI|Ability")
    bool IsSpecialMovementActive() const;

    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="AI|Fish Purchase", meta=(ToolTip="現在HPと最大HPから購入目的を更新します。HP帯に入ったときだけ目的を抽選し、同じ帯の間は結果を保持します。"))
    ENPCFishPurchasePurpose UpdateFishPurchasePurpose(float CurrentHP, float MaxHP);

    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="AI|Fish Purchase", meta=(ToolTip="ゴール直前のHPから目的を更新し、その結果を購入用に保存します。無効なHPでは未確定を保存します。"))
    ENPCFishPurchasePurpose SaveGoalPurchasePurpose(float CurrentHP, float MaxHP);

    UFUNCTION(BlueprintPure, Category="AI|Fish Purchase", meta=(ToolTip="保存したゴール時点の購入目的を返します。未保存または消去後は未確定です。"))
    ENPCFishPurchasePurpose GetSavedGoalPurchasePurpose() const;

    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="AI|Fish Purchase", meta=(ToolTip="ゴール時に保存した目的を消去します。購入の判断完了時、死亡確定時、リスポーン失敗時に呼びます。"))
    void ClearSavedGoalPurchasePurpose();

    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="AI|Fish Purchase", meta=(ToolTip="指定の目的から今回の魚種カテゴリを選びます。回避目的のカテゴリ抽選は購入・切替の試行ごとに一度呼びます。"))
    ENPCFishPurchaseCategory SelectFishPurchaseCategory(ENPCFishPurchasePurpose Purpose) const;

    UPROPERTY(BlueprintAssignable, Category="AI|Fish Purchase", meta=(ToolTip="攻撃モードから購入済み魚種への無料切替を試すとき、サーバーで通知します。"))
    FOnOwnedFishSwitchRequested OnOwnedFishSwitchRequested;

    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="AI|Fish Purchase", meta=(ToolTip="魚種候補、HP、所持Payから見送り・無料切替・新規購入・貯金を判断します。ゴール後は保存目的を一度だけ使用します。"))
    ENPCFishPurchaseDecision ChooseNPCFish(const TArray<FNPCFishPurchaseCandidate>& Candidates,
        FName CurrentFish, FName SharkFish, int32 Pay, float CurrentHP, float MaxHP,
        bool bAfterGoal, FName& SelectedFish);

    UFUNCTION(BlueprintPure, Category="AI|Stuck")
    bool IsDashBlockedForRecovery() const;

    UFUNCTION(BlueprintPure, Category="AI|Stuck")
    bool IsForcedRecoveryActive() const;

    UFUNCTION(BlueprintPure, Category="AI|Stuck", meta=(ToolTip="移動復帰の停止フラグを返します。魚種変更などで一時停止する前の値を保存し、処理完了後に復元できます。"))
    bool IsMovementRecoverySuspended() const;

    UFUNCTION(BlueprintPure, Category="AI|Movement", meta=(ToolTip="NPCのチャージ、ダッシュ、特殊移動、スタック復帰中など、所持量に応じた通常速度の更新を保留すべき状態ならTrueを返します。"))
    bool ShouldDeferItemSpeedRefresh() const;

    // Set while dying, caught, or otherwise unable to perform AI movement.
    UFUNCTION(BlueprintCallable, Category="AI|Stuck")
    void SetMovementRecoverySuspended(bool bSuspended);

public:

    // =========================================================
    // 基本AI設定
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI", meta=(ToolTip="現在のAIモードです。実行中の遷移にはSetAIModeを使用します。"))
    EEnemyAIMode CurrentMode = EEnemyAIMode::Wander;

    bool IsBattleFinished() const;
    bool IsBattleActionBlocked() const;
    void LogDashDecision(const TCHAR* Decision, bool bImmediate = false);
    float ResolveChargeDuration(float Fallback) const;
    void BeginMovingCharge(FTimerHandle Timer);
    void ApplyMovingChargeSpeed();
    void RestoreMovingChargeSpeed();
    bool IsPlannedReleaseBlocked(const FVector& Direction, const AActor* Target) const;
    FVector ConsumePlannedDashHeading();
    void RecordDashRelease(const FVector& Planned, const FVector& Actual);
    void SetDashSteeringTimer(FTimerHandle Timer);


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI", meta=(ToolTip="AIの強さ区分です。新フローでは戦略の評価重み、旧フローでは攻撃時の魚種変更確率に使用します。"))
    EEnemyAILevel AILevel = EEnemyAILevel::Weak;

    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="AI|Strategy", meta=(ToolTip="初期登録済みのNPCから指定の割合に最も近い人数をランダム選出してStrongにします。試合開始時に全員をまとめて渡します。"))
    static int32 AssignMatchAILevels(const TArray<UEnemyAIBrainComponent*>& NPCBrains, float StrongFraction = 0.30f, bool bDebugAssignments = false);

    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="AI|Strategy", meta=(ToolTip="新しい購入フローが接続されたNPCへ魚種一覧と換金率を設定します。有効な一覧が揃った時点で戦略判断を開始します。"))
    bool ConfigureNPCStrategy(const TArray<FNPCStrategyFish>& FishCatalog, FName SmallFishId, FName CurrentFishId, float PayPerPlankton);

    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="AI|Strategy", meta=(ToolTip="魚種変更に成功した後、現在魚種のDataTable行名を更新します。"))
    bool SetNPCStrategyCurrentFish(FName FishId);

    UFUNCTION(BlueprintPure, Category="AI|Strategy", meta=(ToolTip="このNPCで新ゲームフロー用の戦略判断が有効かを返します。"))
    bool IsNPCStrategyEnabled() const { return bNPCStrategyEnabled; }

    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="AI|Strategy", meta=(ToolTip="報酬確定後の購入受付を開きます。受付IDは釣り上げごとに1から増やし、2回目の受付を防ぎます。"))
    bool BeginNPCStrategyPurchase(int32 PurchaseId);

    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="AI|Strategy", meta=(ToolTip="実残高と最新の価格で購入候補を再評価し、同じ受付IDでは一度だけ結果を返します。期限後は小魚・0 Payを返します。"))
    bool ResolveNPCStrategyPurchase(int32 PurchaseId, int32 CurrentPay, const TArray<FNPCStrategyFish>& CurrentCatalog, FName& FishId, int32& Price, float& FullHP);

    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="AI|Strategy", meta=(ToolTip="現在の受付を終了します。結果遷移や購入処理の中断時にも使用できます。"))
    void EndNPCStrategyPurchase(int32 PurchaseId);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ToolTip="戦略評価をログに記録します。BPのbDebugFishPurchaseから設定できます。既定は無効です。"))
    bool bDebugNPCStrategy = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ClampMin="0.25", ToolTip="戦略を再評価する間隔（秒）。短いと反応が早まります。NPCごとに発火時刻をずらします。"))
    float StrategyDecisionInterval = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ClampMin="1", ToolTip="経過時間による戦略進行度が最大になるまでの秒数。ゲームの終了時刻には影響しません。"))
    float StrategyTimeHorizon = 180.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ClampMin="0", ToolTip="残り人数による進行度の下限が有効になる開始後の猶予（秒）。少人数の開始直後を終盤として扱わないために使います。"))
    float StrategyStageGrace = 25.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ClampMin="0", ToolTip="モードを切り替えるために必要な評価値の差。大きいほど今の行動を維持します。"))
    float StrategySwitchMargin = 0.12f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ClampMin="0", ToolTip="戦略で切り替えたモードを維持する最短時間（秒）。行動不能・強制戦闘などの既存制約が優先されます。"))
    float StrategyModeHoldSeconds = 2.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ToolTip="序盤の魚種評価重みです。X=耐久、Y=実効攻撃、Z=機動、W=固有能力。別途、序盤は資金形成能力も評価します。"))
    FVector4 StrategyEarlyFishWeights = FVector4(0.18, 0.23, 0.35, 0.10);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ToolTip="終盤の魚種評価重みです。X=耐久、Y=実効攻撃、Z=機動、W=固有能力。"))
    FVector4 StrategyLateFishWeights = FVector4(0.34, 0.37, 0.18, 0.10);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ClampMin="0", ToolTip="Strongが序盤に残高と将来の上位魚種の購入可能性を評価する強さ。大きいほど資金を残しやすくなります。"))
    float StrategyStrongSavingWeight = 0.32f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy", meta=(ClampMin="0", ToolTip="Weakが序盤に残高を評価する強さ。大きいほど当面の戦力向上より残高を優先します。"))
    float StrategyWeakSavingWeight = 0.09f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy|Progress", meta=(ClampMin="0", ToolTip="経路の目的地付近で新規ダッシュを抑制する基本距離（cm）。魚体とダッシュ速度でも補正します。"))
    float RouteDashApproachDistance = 550.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy|Progress", meta=(ClampMin="0.5", ToolTip="前進量と往復を評価する観測時間（秒）。短いほど早く反応します。"))
    float RouteProgressWindow = 4.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy|Progress", meta=(ClampMin="1", ToolTip="観測時間内に必要な目的地への接近距離（cm）。往復判定に使います。"))
    float RouteProgressDistance = 100.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy|Progress", meta=(ClampMin="1", ToolTip="往復とみなす最低の移動方向反転回数です。"))
    int32 RouteProgressReversals = 2;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Strategy|Progress", meta=(ClampMin="0", ToolTip="往復を検知した後、新規ダッシュを抑制する時間（秒）。通常遊泳で接近します。"))
    float RouteSwimRecoverySeconds = 1.75f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Cell", meta=(ToolTip="AIの距離換算に使う1セルの長さ（cm）。大きいほど同じセル数でも実距離が広がります。"))
    float CellSize = 300.0f;


    // =========================================================
    // AttackLock
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Protection", meta=(ToolTip="BeginPlay時の攻撃ロック時間（秒）。大きいほど開始直後の保護が長くなります。"))
    float InitialAttackLockDuration = 5.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Protection", meta=(ToolTip="Blueprintなどから渡す攻撃ロックの基準時間（秒）。大きいほど解除まで長くなります。"))
    float DefaultAttackLockDuration = 5.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Protection", meta=(ToolTip="攻撃ロック中のWanderからの敵検知を抑制します。"))
    bool bDisableWanderDetectDuringAttackLock = true;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Protection", meta=(ToolTip="攻撃ロック中の被弾による攻撃反応を抑制します。"))
    bool bDisableAttackReactionDuringAttackLock = true;


    // =========================================================
    // SafeZone
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|SafeZone", meta=(ToolTip="安全地帯内の対象を識別するActorタグ名です。"))
    FName SafeZoneActorTagName = "InSafeZone";


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|SafeZone", meta=(ToolTip="指定の安全地帯タグを持つ魚を攻撃候補から除外します。"))
    bool bIgnoreActorsInSafeZone = true;


    // =========================================================
    // Wander
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Wander", meta=(ToolTip="徘徊位置を探す半径（cm）。大きいほど遠い候補を探します。"))
    float WanderRadius = 1500.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Wander", meta=(ToolTip="徘徊中に待機を選んだ際の待ち時間の下限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float WanderWaitMin = 1.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Wander", meta=(ToolTip="徘徊中に待機を選んだ際の待ち時間の上限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float WanderWaitMax = 3.0f;


    /**
     * 旧来のWander検知距離設定。
     *
     * VisionDistanceを使用する場合でも残しておく。
     * 他の処理から参照している可能性があるため削除しない。
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Wander", meta=(ToolTip="徘徊中の検知距離用の設定（セル）。現行C++にはこの変数の参照がありません。"))
    float WanderEnemyDetectCells = 3.0f;


    // =========================================================
    // Vision / 魚の視界
    // =========================================================

    /**
     * 正面から左右何度まで見えるか。
     *
     * 30.0の場合：
     *
     * 左30度 + 右30度
     * = 合計60度の視界。
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Vision", meta=(ToolTip="視野の正面から片側への角度（度）。大きいほど側方を検知します。"))
    float VisionHalfAngle = 30.0f;


    /**
     * Wander中に魚を視認できる最大距離。
     *
     * Unreal Unit。
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Vision", meta=(ToolTip="視野の最大距離（cm）。大きいほど遠方が対象になります。"))
    float VisionDistance = 1500.0f;


    /**
     * LineTraceを飛ばす高さ。
     *
     * ActorLocationそのままだと地面や足元へ
     * Traceが引っかかる可能性があるため、
     * 少し上から視線を飛ばす。
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Vision", meta=(ToolTip="視線トレースの高さ補正（cm）。大きいほど高い位置を通ります。"))
    float VisionTraceHeight = 50.0f;


    // =========================================================
    // Move
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Move", meta=(ToolTip="MoveToの到着許容半径（cm）。大きいほど手前で到着扱いになります。"))
    float AcceptanceRadius = 100.0f;


    // =========================================================
    // Steering
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Steering", meta=(ToolTip="有効時は向きを補間して前進入力で移動し、無効時はMoveToを優先します。"))
    bool bUseForwardOnlyMovement = true;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Steering", meta=(ToolTip="Yaw補間の速さ。正の範囲では大きいほど素早く向き直り、0では補間なしで目標方向になります。"))
    float TurnInterpSpeed = 5.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Steering", meta=(ToolTip="通常の前進入力倍率。大きいほど強く入力し、実速度は移動コンポーネントの制限を受けます。"))
    float ForwardMoveInputScale = 1.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Steering", meta=(ToolTip="旋回角が閾値に達したとき前進入力を減らします。"))
    bool bSlowDownWhenTurning = true;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Steering", meta=(ToolTip="旋回減速を適用する角度差（度）。大きいほど減速する場面が減ります。"))
    float SlowDownTurnAngle = 120.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Steering", meta=(ToolTip="大きく旋回するときの前進入力倍率。小さいほど旋回中の前進を抑えます。"))
    float MinTurnMoveScale = 0.5f;


    // =========================================================
    // Stuck Detection
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ToolTip="移動意図と位置変化に基づくスタック検知を有効にします。"))
    bool bUseStuckDetection = true;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ToolTip="スタック計測を更新する水平移動距離（cm）。大きいほど小さな移動では計測を更新しません。"))
    float StuckMoveThreshold = 80.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ToolTip="進捗不足を許容する時間（秒）。大きいほど復帰開始が遅くなります。"))
    float StuckTimeThreshold = 2.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ToolTip="NavMesh上で試す脱出候補の基準距離（cm）。遠い候補が塞がっていれば半分の距離も試します。"))
    float StuckEscapeDistance = 1200.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ClampMin="100", ClampMax="180", ToolTip="進行方向に対する左右の脱出候補角度（度）。大きいほど真後ろ寄りになります。"))
    float StuckEscapeAngle = 135.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck|Debug", meta=(ToolTip="検知、脱出開始、終了、停止状態の変更をログ出力し、選んだ脱出目標を描画します。"))
    bool bDebugStuckRecovery = false;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ToolTip="復帰終了後に新規ダッシュを禁止する時間（秒）。大きいほど再発動が遅れます。"))
    float StuckAttackLockDuration = 1.5f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ClampMin="0.1", ToolTip="一つの脱出目標への試行上限（秒）。大きいほど長く試します。"))
    float StuckRecoveryDuration = 2.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ToolTip="FishObstacleだけを一時的に無視するNPCの救済を有効にします。安全な復帰先が見つかった場合に開始します。"))
    bool bUseForcedRecovery = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ClampMin="1", ToolTip="強制脱出に進むまでの通常脱出の失敗回数。大きいほど通常脱出を多く試します。短時間での再スタックも失敗に数えます。"))
    int32 ForcedRecoveryFailureThreshold = 2;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ClampMin="0.1", ClampMax="3.0", ToolTip="強制脱出で移動入力を与える上限（秒、最大3秒）。大きいほど通常速度で長く脱出を試します。"))
    float ForcedRecoveryDuration = 3.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ClampMin="0", ToolTip="通常脱出後に同じ場所で再スタックした場合に失敗として数える時間（秒）。大きいほど再スタックを長く監視します。"))
    float StuckRepeatWindow = 6.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ClampMin="0", ToolTip="移動すべきNPCが水平にほとんど進まない場合に緊急復帰を試すまでの時間（秒）。長いほど通常復帰に時間を与えます。0で無効です。"))
    float StuckWatchdogSeconds = 10.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ClampMin="1", ToolTip="脱出成功に必要な開始地点からの水平移動距離（cm）。大きいほど成功条件が厳しくなります。"))
    float StuckRecoveryMoveDistance = 160.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Stuck", meta=(ClampMin="0.1", ClampMax="1.0", ToolTip="脱出方向への移動入力倍率（0.1～1）。大きいほど強く入力します。"))
    float StuckRecoveryInputScale = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Obstacle Avoidance", meta=(ToolTip="通常遊泳中のカプセルSweepによる方向選択を有効にします。"))
    bool bUseObstacleAvoidance = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Obstacle Avoidance", meta=(ClampMin="0.03", ToolTip="通常回避の探索間隔（秒）。短いほど反応が速く、Sweep回数が増えます。"))
    float ObstacleProbeInterval = 0.15f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Obstacle Avoidance", meta=(ClampMin="1", ToolTip="通常回避の基本探索距離（cm）。大きいほど早く障害物を検知し、速度と目標距離で補正されます。"))
    float ObstacleProbeDistance = 350.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Obstacle Avoidance", meta=(ClampMin="0", ToolTip="Sweep用カプセルの半径に加える余裕（cm）。大きいほど狭い隙間を避けます。"))
    float ObstacleClearance = 2.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Obstacle Avoidance", meta=(ClampMin="5", ClampMax="85", ToolTip="通常回避の候補を振る基本角度（度）。大きいほど横寄りの方向を試します。"))
    float ObstacleAvoidanceAngle = 40.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Obstacle Avoidance", meta=(ClampMin="0", ToolTip="通行可能な通常回避方向を優先する時間（秒）。大きいほど方向の切り替えが減ります。"))
    float ObstacleDirectionHoldTime = 0.35f;


    // =========================================================
    // Aルール
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ARule", meta=(ToolTip="Aルールの周辺探索半径用の設定（cm）。現行C++にはこの変数の参照がありません。"))
    float ARuleSearchRadius = 1000.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ARule", meta=(ToolTip="魚との間隔を評価する下限（セル）。CellSizeでcmに換算します。"))
    float MinSeparationCells = 2.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ARule", meta=(ToolTip="魚との間隔の上限用の設定（セル）。現行C++にはこの変数の参照がありません。"))
    float MaxSeparationCells = 7.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ARule", meta=(ToolTip="Aルールで目的地方向に掛ける重み。大きいほど目的地へ向かいやすくなります。"))
    float GoalWeight = 1.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ARule", meta=(ToolTip="Aルールで魚との距離を取る方向に掛ける重み。大きいほど分離を優先します。"))
    float AvoidWeight = 1.5f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ARule", meta=(ToolTip="Aルールでランダム方向に掛ける重み。大きいほど進路のばらつきが増えます。"))
    float RandomWeight = 0.4f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ARule", meta=(ToolTip="Aルールで作る中間目標までの距離（cm）。大きいほど一度に遠くを目指します。"))
    float ARuleStepDistance = 800.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ARule", meta=(ToolTip="魚の検索・判定で使用するActorタグ名です。"))
    FName FishTagName = "Fish";


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Target", meta=(ToolTip="AIが参照する目標のワールド座標（cm）。モードに応じて実行中に更新されます。"))
    FVector TargetLocation = FVector::ZeroVector;


    // =========================================================
    // SpawnMove
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|SpawnMove", meta=(ToolTip="初期移動中に攻撃対象の検知を試す確率（0～1）。大きいほど選択されやすくなります。"))
    float SpawnMoveAttackChance = 0.03f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|SpawnMove", meta=(ToolTip="SpawnMoveでの到着判定距離（cm）。大きいほど手前で到着扱いになります。"))
    float TargetReachedDistance = 150.0f;


    // =========================================================
    // Devour
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Devour", meta=(ToolTip="捕食対象の検索で使用するActorタグ名です。"))
    FName PlanktonTagName = "Plankton";


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Devour", meta=(ToolTip="捕食対象の探索半径（cm）。大きいほど遠い候補を探します。"))
    float DevourSearchRadius = 1200.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Devour", meta=(ToolTip="プランクトンへの接近完了距離（cm）。大きいほど手前で条件を満たします。"))
    float PlanktonReachedDistance = 100.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Devour", meta=(ToolTip="捕食中に攻撃対象の検知を試す確率（0～1）。大きいほど選択されやすくなります。"))
    float DevourAttackChance = 0.20f;


    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="AI|Devour")
    int32 EatenPlanktonCount = 0;


    // =========================================================
    // Attack
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="攻撃対象の探索半径（cm）。大きいほど遠い候補も対象になります。"))
    float AttackSearchRadius = 3000.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="チャージ開始を検討する水平距離（cm）。大きいほど遠方から開始できます。"))
    float AttackRange = 400.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="攻撃開始を許容する正面からの角度差（度）。大きいほど横向きでも開始できます。"))
    float AttackStartAngle = 35.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="攻撃範囲内でも角度条件を満たすまで照準を合わせます。"))
    bool bAimBeforeAttack = true;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="攻撃前に照準を合わせる間の前進入力倍率。小さいほど移動を抑えます。"))
    float AttackAimMoveScale = 0.25f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="攻撃中の次回判断までの待ち時間の下限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float AttackThinkIntervalMin = 0.1f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="攻撃中の次回判断までの待ち時間の上限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float AttackThinkIntervalMax = 0.25f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="命中通知で攻撃継続を判定するHP比率（0～1）。大きいほど継続条件が厳しくなります。"))
    float AttackContinueHpRate = 0.80f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="命中後に逃走した対象を追う確率（0～1）。大きいほど選択されやすくなります。"))
    float ChaseFleeTargetChance = 0.50f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="逃走した対象を追う時間の下限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float ChaseFleeTimeMin = 3.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="逃走した対象を追う時間の上限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float ChaseFleeTimeMax = 6.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="追加攻撃用の確率設定（0～1）。現行C++にはこの変数の参照がありません。"))
    float AdditionalAttackChance = 0.70f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="攻撃継続時の次回判断までの時間の下限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float AttackContinueDelayMin = 0.3f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Attack", meta=(ToolTip="攻撃継続時の次回判断までの時間の上限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float AttackContinueDelayMax = 0.8f;


    // =========================================================
    // Boredom
    // =========================================================

    /**
     * 同じ魚への攻撃を行うたびに増える
     * 攻撃キャンセル確率。
     *
     * 0.15 = 15%
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Boredom", meta=(ToolTip="同じ対象への攻撃開始時の飽き確率の加算量（0～1）。大きいほど離脱しやすくなります。"))
    float BoredomIncreasePerAttack = 0.15f;


    /**
     * 飽き確率の最大値。
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Boredom", meta=(ToolTip="飽きによる攻撃キャンセル確率の上限（0～1）。大きいほど連続攻撃を中断しやすくなります。"))
    float MaxBoredomChance = 0.90f;


    /**
     * 飽きによるAttackLock最短時間。
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Boredom", meta=(ToolTip="飽きで攻撃をやめた後のクールダウンの下限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float BoredomCooldownMin = 2.0f;


    /**
     * 飽きによるAttackLock最長時間。
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Boredom", meta=(ToolTip="飽きで攻撃をやめた後のクールダウンの上限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float BoredomCooldownMax = 6.0f;

    // =========================================================
    // Mode Entry Dash / 行動ダッシュ
    // =========================================================

    /**
     * SpawnMoveへ入った瞬間、
     * 主戦場（プランクトンエリア）へダッシュする確率。
     *
     * 0.85 = 85%
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ModeDash", meta=(ToolTip="初期移動でダッシュを選ぶ確率（0～1）。大きいほど選択されやすくなります。"))
    float SpawnMoveDashChance = 0.85f;


    /**
     * Fleeへ入った瞬間、
     * 攻撃してきた魚から離れる方向へダッシュする確率。
     *
     * 基本100%。
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ModeDash", meta=(ToolTip="逃走でダッシュを選ぶ確率（0～1）。大きいほど選択されやすくなります。"))
    float FleeDashChance = 1.0f;


    /**
     * Devourへ入り、
     * プランクトンへ向かう時の通常ダッシュ確率。
     *
     * 0.50 = 50%
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ModeDash", meta=(ToolTip="捕食で通常時にダッシュを選ぶ確率（0～1）。大きいほど選択されやすくなります。"))
    float DevourDashChance = 0.50f;


    /**
     * 視界内に、
     * 「同じプランクトン先へダッシュ中」の魚がいた場合の
     * ダッシュ確率。
     *
     * 0.90 = 90%
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ModeDash", meta=(ToolTip="捕食対象を競合している場合にダッシュを選ぶ確率（0～1）。大きいほど選択されやすくなります。"))
    float DevourCompetitiveDashChance = 0.90f;


    /**
     * Attackへ入った際、
     * 同じ魚を継続して視界に捉えていた場合に
     * 退避ダッシュを行う確率。
     *
     * 0.50 = 50%
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ModeDash", meta=(ToolTip="命中後の継続攻撃で退避ダッシュを予約する確率（0～1）。大きいほど選択されやすくなります。"))
    float AttackRetreatDashChance = 0.50f;


    /**
     * Attack退避ダッシュの最小回数。
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ModeDash", meta=(ToolTip="連続退避ダッシュ回数の下限（回）。大きいほど長く退避する候補になります。"))
    int32 AttackRetreatDashCountMin = 1;


    /**
     * Attack退避ダッシュの最大回数。
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ModeDash", meta=(ToolTip="連続退避ダッシュ回数の上限（回）。大きいほど長く退避する候補になります。"))
    int32 AttackRetreatDashCountMax = 2;


    /**
     * Attack退避時、
     * ターゲットから真後ろへ離れる方向に対して
     * 左右へどれくらいランダムにずらすか。
     *
     * 45なら、退避方向から左右45度以内。
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ModeDash", meta=(ToolTip="退避方位に加えるランダム角度の幅（度）。大きいほど退避方向がばらつきます。"))
    float AttackRetreatRandomAngle = 45.0f;


    /**
     * GoToHookへ入った瞬間、
     * Goal方向へダッシュする確率。
     *
     * 0.90 = 90%
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|ModeDash", meta=(ToolTip="フックへ向かうときにダッシュを選ぶ確率（0～1）。大きいほど選択されやすくなります。"))
    float GoToHookDashChance = 0.90f;

    // =========================================================
    // Flee
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Flee", meta=(ToolTip="低HP扱いにするHP比率の閾値（0～1）。大きいほど低HP側の逃走抽選に入りやすくなります。"))
    float LowHpFleeThreshold = 0.20f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Flee", meta=(ToolTip="中HP扱いにするHP比率の上限（0～1）。低HP側の閾値より上に設定します。"))
    float MidHpFleeThreshold = 0.80f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Flee", meta=(ToolTip="低HP時に逃走を選ぶ確率（0～1）。大きいほど選択されやすくなります。"))
    float LowHpFleeChance = 0.70f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Flee", meta=(ToolTip="中HP時に逃走を選ぶ確率（0～1）。大きいほど選択されやすくなります。"))
    float MidHpFleeChance = 0.20f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Flee", meta=(ToolTip="逃走を終える距離の基準（セル）。大きいほど遠くまで逃げます。"))
    float FleeEndDistanceCells = 12.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Flee", meta=(ToolTip="逃走中の次回判断までの待ち時間の下限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float FleeThinkIntervalMin = 0.15f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Flee", meta=(ToolTip="逃走中の次回判断までの待ち時間の上限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float FleeThinkIntervalMax = 0.35f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Flee", meta=(ToolTip="逃走方向の計算で相手から離れる方向に掛ける重み。大きいほど離脱を優先します。"))
    float FleeAwayWeight = 2.0f;


    // =========================================================
    // GoToHook
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|GoToHook", meta=(ToolTip="フックへ向かう判断に使うプランクトン数（個）。大きいほど多く取得してから向かいます。"))
    int32 ForceGoToHookPlanktonCount = 40;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|GoToHook", meta=(ToolTip="フックへ向かう途中の敵検知範囲（セル）。CellSizeでcmに換算します。"))
    float GoToHookEnemyDetectCells = 3.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|GoToHook", meta=(ToolTip="フックへの移動中に距離補正前の攻撃抽選に使う上限確率（0～1）。大きいほど選択されやすくなります。"))
    float GoToHookMaxAttackChance = 0.30f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|GoToHook", meta=(ToolTip="フック付近で攻撃を控える距離（セル）。大きいほど攻撃しない範囲が広がります。"))
    float GoToHookNoAttackDistanceCells = 4.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|GoToHook", meta=(ToolTip="フックから離れたときの攻撃確率補正に使う距離（セル）。NoAttack側の距離と組み合わせます。"))
    float GoToHookMaxAttackDistanceCells = 12.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|GoToHook", meta=(ToolTip="フック付近に到着したとみなす水平距離（cm）。大きいほど手前で停止します。"))
    float HookReachedDistance = 150.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|GoToHook", meta=(ToolTip="フックへ移動中の次回判断までの待ち時間の下限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float GoToHookThinkIntervalMin = 0.15f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|GoToHook", meta=(ToolTip="フックへ移動中の次回判断までの待ち時間の上限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float GoToHookThinkIntervalMax = 0.35f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|GoToHook", meta=(ToolTip="次回のフック検索までの間隔の下限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float HookSearchIntervalMin = 1.0f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|GoToHook", meta=(ToolTip="次回のフック検索までの間隔の上限（秒）。値を大きくするとその端の待ち時間が長くなります。上下限を組み合わせて抽選します。"))
    float HookSearchIntervalMax = 2.0f;


    // =========================================================
    // 強いAI / 弱いAI
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|FishChange", meta=(ToolTip="強いAIが攻撃モードで魚種変更を試す確率（0～1）。大きいほど選択されやすくなります。"))
    float StrongFishChangeChance = 0.80f;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|FishChange", meta=(ToolTip="弱いAIが攻撃モードで魚種変更を試す確率（0～1）。大きいほど選択されやすくなります。"))
    float WeakFishChangeChance = 0.20f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ClampMin="0", ClampMax="1", ToolTip="回避目的となるHP割合の上限（0～1、境界は妨害側）。大きいほど回避になる範囲が広がります。高HP境界以下に設定します。"))
    float FishPurchaseLowHPThreshold = 0.30f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ClampMin="0", ClampMax="1", ToolTip="妨害または蹂躙を抽選する高HP帯の下限（0～1、境界を含む）。大きいほど高HP帯に入りにくくなります。"))
    float FishPurchaseHighHPThreshold = 0.70f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ToolTip="低HP帯での回避・妨害・蹂躙の重みです。Xが回避、Yが妨害、Zが蹂躙で、合計に対する比率で抽選します。"))
    FVector LowHPPurchaseWeights = FVector(90.0, 10.0, 0.0);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ToolTip="中HP帯での回避・妨害・蹂躙の重みです。Xが回避、Yが妨害、Zが蹂躙で、値が大きい目的ほど選ばれます。"))
    FVector MidHPPurchaseWeights = FVector(10.0, 80.0, 10.0);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ToolTip="高HP帯での回避・妨害・蹂躙の重みです。Xが回避、Yが妨害、Zが蹂躙で、0の目的は抽選されません。"))
    FVector HighHPPurchaseWeights = FVector(0.0, 50.0, 50.0);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ClampMin="0", ClampMax="1", ToolTip="蹂躙目的で未購入のサメにPayが届かないとき、新規購入を見送る確率（0～1）。購入済み魚種には無料で切替できます。"))
    float DominationSavePayChance = 0.50f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ClampMin="0", ClampMax="1", ToolTip="購入済み候補と購入可能な未購入候補が両方あるとき、新規購入を選ぶ確率（0～1）。"))
    float NewPurchaseChance = 0.50f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ClampMin="0", ClampMax="1", ToolTip="回避目的でスピード系を引く確率（0～1）。大きいほど妨害系・パワー系を合わせた確率が下がります。"))
    float EvasionSpeedChance = 0.80f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Fish Purchase", meta=(ClampMin="0", ClampMax="1", ToolTip="回避目的でスピード系以外を引いた場合にパワー系を選ぶ条件付き確率（0～1）。残りは妨害系です。"))
    float EvasionOtherPowerChance = 0.50f;

    // =========================================================
    // Vision Debug
    // =========================================================

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Vision|Debug", meta=(ToolTip="視野範囲のデバッグ描画を表示します。"))
    bool bDrawVisionConeDebug = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Vision|Debug", meta=(ToolTip="視野デバッグ線の保持時間（秒）。大きいほど描画が長く残ります。"))
    float VisionConeDebugDuration = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="AI|Vision|Debug", meta=(ToolTip="視野デバッグ線の太さ。大きいほど太く描画します。"))
    float VisionConeDebugThickness = 2.0f;


private:

    // =========================================================
    // ターゲット予約管理
    // =========================================================

    static TMap<
        TWeakObjectPtr<AActor>,
        TWeakObjectPtr<UEnemyAIBrainComponent>
    > TargetReservations;


    // =========================================================
    // 内部参照
    // =========================================================

    UPROPERTY()
    APawn* OwnerPawn = nullptr;


    UPROPERTY()
    AAIController* OwnerAIController = nullptr;


    UPROPERTY()
    UEnemyAIAttackComponent* AIAttackComponent = nullptr;


    UPROPERTY()
    AActor* TargetGroupActor = nullptr;


    UPROPERTY()
    AActor* TargetPlanktonActor = nullptr;


    UPROPERTY()
    AActor* TargetFishActor = nullptr;


    UPROPERTY()
    AActor* TargetHookActor = nullptr;


    UPROPERTY()
    AActor* LastDamageCauser = nullptr;

    void DrawVisionConeDebug() const;

    bool bReturnToGoToHookAfterAttack = false;


    bool bWaitingForHook = false;


    FVector SteeringTargetLocation = FVector::ZeroVector;


    bool bHasSteeringTargetLocation = false;

    bool bSpecialMovementActive = false;

    // =========================================================
    // Stuck Detection内部状態
    // =========================================================

    FVector LastStuckCheckLocation = FVector::ZeroVector;


    float LastMovedEnoughTime = 0.0f;


    bool bInitializedStuckCheck = false;

    enum class EStuckMovement : uint8 { None, Swim, Dash, TunaDash };
    EStuckMovement LastStuckMovement = EStuckMovement::None;
    int32 FishPurchaseHPBand = INDEX_NONE;
    ENPCFishPurchasePurpose CurrentFishPurchasePurpose = ENPCFishPurchasePurpose::None;
    ENPCFishPurchasePurpose SavedGoalPurchasePurpose = ENPCFishPurchasePurpose::None;
    bool bMovementRecoverySuspended = false;
    bool bRecoveringFromStuck = false;
    bool bSteeringMovementRequested = false;
    float StuckRecoveryEndTime = 0.0f;
    float StuckDashBlockedUntil = 0.0f;
    float NextStuckRecoveryTime = 0.0f;
    FVector StuckRecoveryStart = FVector::ZeroVector;
    FVector StuckRecoveryGoal = FVector::ZeroVector;
    int32 StuckRecoveryFailures = 0;
    float LastNormalEscapeTime = -BIG_NUMBER;
    FVector LastNormalEscapeOrigin = FVector::ZeroVector;
    bool bForcedRecoveryActive = false;
    bool bForcedRecoveryTimedOut = false;
    float NextRecoverySiteCheckTime = 0.0f;
    float ForcedRecoveryEndTime = 0.0f;
    FVector ForcedRecoverySafeLocation = FVector::ZeroVector;
    TOptional<FVector> LastVerifiedSwimLocation;
    TOptional<FVector> LastFailedRecoveryGoal;
    float NextSwimLocationCheckTime = 0.0f;
    TOptional<FVector> WatchdogLocation;
    float WatchdogStationarySeconds = 0.0f;
    float NextWatchdogAttemptTime = 0.0f;
    float WatchdogWanderWaitUntil = 0.0f;
    float WatchdogChargeStartedTime = -1.0f;
    bool bWatchdogRelocating = false;
    ECollisionResponse SavedFishObstacleResponse = ECR_Block;
    TWeakObjectPtr<class UCapsuleComponent> ForcedRecoveryCapsule;
    bool bTryLeftRecoveryFirst = true;

    float NextObstacleProbeTime = 0.0f;
    float HoldObstacleDirectionUntil = 0.0f;
    FVector CachedSwimDirection = FVector::ZeroVector;
    bool bUsingAvoidanceDirection = false;
    bool bForwardProbeBlocked = false;
    FVector2D LastProbeCapsuleSize = FVector2D::ZeroVector;


    // =========================================================
    // Boredom内部状態
    // =========================================================

    /**
     * 現在の飽き確率。
     *
     * 0.0 = 0%
     * 0.5 = 50%
     * 1.0 = 100%
     */
    float CurrentBoredomChance = 0.0f;


    float ChaseEndTime = 0.0f;


    float NextDecisionTime = 0.0f;


    float AttackLockEndTime = 0.0f;


    float NextHookSearchTime = 0.0f;

    // =========================================================
    // Mode Entry Dash内部状態
    // =========================================================

    /**
     * 前回Attackモードで狙っていた魚。
     *
     * Attackへ再び入った際に、
     * 同じ魚を継続して狙っているか確認するために使う。
     */
    UPROPERTY()
    AActor* LastAttackModeTargetActor = nullptr;


    /**
     * Attack退避ダッシュが連続実行中か。
     */
    bool bAttackRetreatDashSequenceActive = false;


    /**
     * あと何回退避ダッシュするか。
     *
     * 1～2回の連続退避を管理する。
     */
    int32 RemainingAttackRetreatDashCount = 0;


    /**
     * 現在の退避方向。
     *
     * ターゲットから離れる方向を基準にして、
     * 少し左右へランダム化した方向。
     */
    FVector AttackRetreatDashDirection = FVector::ZeroVector;

private:

    // =========================================================
    // モード別Tick
    // =========================================================

    void TickWander(float DeltaTime);

    void TickSpawnMove(float DeltaTime);

    void TickDevour(float DeltaTime);

    void TickAttack(float DeltaTime);

    void TickFlee(float DeltaTime);

    void TickGoToHook(float DeltaTime);

    // =========================================================
    // Mode Entry Dash
    // =========================================================

    /**
     * モードが実際に切り替わった瞬間に1回だけ呼ぶ。
     *
     * 各モードに応じて、
     * 既存のStartDashAttack(nullptr)を使うか判断する。
     */
    void TryStartModeEntryDash(
        EEnemyAIMode EnteredMode
    );


    /**
     * SpawnMove開始時。
     *
     * 85%で主戦場方向へ既存ダッシュ。
     */
    bool TryStartSpawnMoveDash();


    /**
     * Flee開始時。
     *
     * 攻撃してきた魚の反対方向へ
     * 100%で既存ダッシュ。
     */
    bool TryStartFleeDash();


    /**
     * Devour開始時。
     *
     * 通常50%。
     *
     * 視界内に同じプランクトン先へ
     * ダッシュしている魚がいれば90%。
     */
    bool TryStartDevourDash();


    /**
     * Attack開始時。
     *
     * 同じ魚を視界に捉え続けている場合、
     * 50%で1～2回の退避ダッシュを開始する。
     */
    bool TryStartAttackRetreatDash();


    /**
     * Attack中の退避ダッシュ連続処理。
     *
     * 1回目終了後、
     * RemainingAttackRetreatDashCountが残っていれば
     * 同じ退避処理をもう一度行う。
     */
    bool TryContinueAttackRetreatDash();


    /**
     * GoToHook開始時。
     *
     * 90%でGoal方向へ既存ダッシュ。
     */
    bool TryStartGoToHookDash();


    /**
     * 指定したWorld位置へ向きを合わせ、
     * 既存のStartDashAttack(nullptr)を開始する。
     *
     * 新しいダッシュではなく、
     * AttackComponentの既存ダッシュそのものを使用する。
     */
    bool StartExistingDashTowardLocation(
        const FVector& Destination
    );


    /**
     * 指定Actorから離れる方向へ向きを合わせ、
     * 既存ダッシュを開始する。
     */
    bool StartExistingDashAwayFromActor(
        AActor* SourceActor
    );


    /**
     * 指定方向へActorを向け、
     * 既存ダッシュを開始する。
     */
    bool StartExistingDashInDirection(
        const FVector& DashDirection
    );


    /**
     * 視界内に、
     * 自分と同じプランクトン目的地へ向かって
     * 現在ダッシュ中の魚がいるか確認する。
     */
    bool HasVisibleFishDashingToSamePlankton() const;


    /**
     * Attack退避用の方向を計算する。
     *
     * TargetFishActorと反対方向を基準に、
     * 左右へAttackRetreatRandomAngleだけランダム化する。
     */
    FVector CalculateAttackRetreatDashDirection() const;


    /**
     * Attack退避ダッシュ状態を終了する。
     */
    void ResetAttackRetreatDash();

    /**
     * 攻撃命中後、
     * 元のダッシュが終わったら退避ダッシュを開始する予約。
     */
    bool bPendingAttackRetreatDash = false;


    // =========================================================
    // Wander
    // =========================================================

    bool MoveToRandomLocation();

    bool TryDetectEnemyInWander();

    AActor* FindNearestWanderEnemy() const;


    // =========================================================
    // Vision
    // =========================================================

    /**
     * CandidateActorが現在の魚の視界内にいるか確認する。
     *
     * 以下をすべて確認する：
     *
     * - 攻撃可能Actor
     * - VisionDistance以内
     * - VisionHalfAngle以内
     * - 壁などで遮られていない
     */
    bool CanSeeFishActor(AActor* CandidateActor) const;


    /**
     * 自分のForward方向と、
     * 自分→CandidateActor方向との
     * 符号付き角度差を度数で返す。
     *
     * atan2を使用する。
     *
     * 正面 = 0度
     * 左右 = +/-角度
     * 後ろ = +/-180度付近
     */
    float GetVisionAngleToActor(AActor* CandidateActor) const;


    // =========================================================
    // SpawnMove / Target
    // =========================================================

    bool IsNearTargetLocation() const;


    // =========================================================
    // Devour
    // =========================================================

    AActor* FindNearestPlankton() const;

    bool IsTargetPlanktonValid() const;

    bool IsNearTargetPlankton() const;

    bool SelectNearestPlankton();

    bool TryGoToHookByPlanktonCount();

    float GetGoToHookChanceByPlanktonCount() const;


    // =========================================================
    // ItemAmount参照
    // =========================================================

    int32 GetOwnerItemAmount() const;


    // =========================================================
    // Attack
    // =========================================================

    AActor* FindNearestAttackTarget() const;

    bool IsTargetFishValid() const;

    bool SelectNearestAttackTarget();

    bool IsNearAttackTarget() const;

    bool IsTargetInAttackAngle() const;

    void FinishAttackTemporarily();

    void ReturnFromAttack();

    void TryChangeFishOnAttackMode();
    bool CanChooseNPCFish(bool bAfterGoal) const;

    bool IsValidAttackCandidate(AActor* CandidateActor) const;


    // =========================================================
    // Boredom
    // =========================================================

    /**
     * 攻撃を開始した時に飽き確率を増加させ、
     * 攻撃キャンセル抽選を行う。
     *
     * true：
     * 飽きによって攻撃をキャンセルした。
     *
     * false：
     * 攻撃を続行する。
     */
    bool TryCancelAttackByBoredom();


    /**
     * 飽き確率を0へ戻す。
     */
    void ResetBoredom();


    // =========================================================
    // ターゲット予約管理
    // =========================================================

    static void CleanupInvalidTargetReservations();


    bool IsActorTargetedByOtherAI(AActor* CandidateActor) const;


    void ReserveTargetActor(AActor* NewTargetActor);


    void ReleaseCurrentTargetActor();


    // =========================================================
    // Stuck Detection
    // =========================================================

    void UpdateStuckDetection(EStuckMovement Movement);
    void ResetStuckDetection();
    void HandleStuck();
    void TickStuckRecovery(float DeltaTime);
    bool FindStuckRecoveryGoal(FVector& OutGoal) const;
    void LogStuckRecovery(const TCHAR* Event) const;
    bool ShouldLogWatchdogWarning(FName Reason) const;
    mutable TMap<FName, double> LastWatchdogWarningTimes;
    void FinishStuckRecovery(bool bEscaped);
    void RecordNormalRecoveryResult(bool bEscaped);
    bool TryStartForcedRecovery();
    void TickForcedRecovery();
    bool TickStuckWatchdog(float DeltaTime);
    void ResetStuckWatchdog();
    void RestoreForcedRecoveryCollision();
    bool FindForcedRecoverySafeLocation(FVector& OutLocation, FString* OutDiagnostics = nullptr) const;
    bool FindWatchdogRecoveryPoint(FVector& OutLocation, FString& OutPointName) const;
    bool IsWatchdogRecoveryPointClear(const FVector& Location, ECollisionResponse FishResponse,
        const TCHAR** OutFailure) const;
    bool FindRecoveryFloor(const FVector& Location, float& OutFloorZ) const;
    bool IsRecoverySwimLocation(const FVector& Location, ECollisionResponse FishObstacleResponse,
        const TCHAR** OutFailure = nullptr, bool bRequireSwimExits = true) const;
    bool IsForcedRecoveryRouteClear(const FVector& Location) const;
    bool CanRunMovementRecovery() const;
    UPROPERTY(EditAnywhere, Category="AI|Dash Planning", meta=(ClampMin="0.08", ToolTip="ダッシュ経路の再評価間隔（秒）。小さいほど反応が速くなります。"))
    float DashPlanInterval = 0.25f;

    UPROPERTY(EditAnywhere, Category="AI|Dash Planning", meta=(ClampMin="0.5", ClampMax="5", ToolTip="将来の軌道を予測する時間（秒）。長いほど遠距離を評価します。"))
    float DashPlanHorizon = 3.0f;

    UPROPERTY(EditAnywhere, Category="AI|Dash Planning", meta=(ClampMin="0", ToolTip="ダッシュが目的に沿うと判定する最小進展量（cm）。"))
    float DashPlanMinProgress = 30.0f;

    UPROPERTY(EditAnywhere, Category="AI|Dash Planning", meta=(ToolTip="サーバー側で選んだダッシュ方向を表示します。"))
    bool bDebugDashPlan = false;

    EEnemyAIMode PlanMode = EEnemyAIMode::Wander;
    TWeakObjectPtr<AActor> PlanSubject;
    FVector PlanDirection = FVector::ZeroVector;
    FVector LastPlanVelocity = FVector::ZeroVector;
    double LastPlanObservation = 0.0;
    double NextDashPlan = 0.0;
    double PlanSweepDistance = 0.0;
    FVector PlanGoal = FVector::ZeroVector;
    FVector PendingDashHeading = FVector::ZeroVector;
    double PlanHoldUntil = 0.0;
    double NextDashDecisionLog = 0.0;
    int32 DashReleaseCount = 0;
    TMap<EEnemyAIMode, int32> DashReleasesByMode;
    FTimerHandle MovingChargeTimer;
    double PreparedChargeSpeed = 0.0;
    TOptional<float> SpeedBeforeMovingCharge;
    FVector PredictedIntercept = FVector::ZeroVector;
    TOptional<FVector> ReleaseIntercept;
    TWeakObjectPtr<AActor> DebugReleaseTarget;
    FVector ClosestActualPosition = FVector::ZeroVector;
    double ClosestActualDistance = TNumericLimits<double>::Max();

    double GetChargeSwimSpeed(double SwimSpeed) const;
    void TickMovingCharge(float DeltaTime);
    void SampleDashOutcome();
    void TickDashSteering(float DeltaTime, bool bTuna);
    FTimerHandle DashSteeringTimer;
    FVector DashSteeringHeading = FVector::ZeroVector;
    FVector DashSteeringDestination = FVector::ZeroVector;
    FVector LastDashTracePosition = FVector::ZeroVector;
    FVector LastDashTargetVelocity = FVector::ZeroVector;
    TWeakObjectPtr<AActor> DashSteeringTarget;
    double NextDashSteeringPlanAt = 0.0;
    double DashSteeringStartedAt = 0.0;
    double LastDashTargetSampleAt = 0.0;
    TWeakObjectPtr<UActorComponent> BattleSurvivors;
    TWeakObjectPtr<APawn> FinalDuelOpponent;
    bool bPlanningFinalDuel = false;
    double NextDuelCheck = 0.0;
    double LastPursuitProgressAt = 0.0;
    double BestPursuitDistance = 0.0;

    void RefreshFinalDuel();
    bool TryPlannedDash(const FVector& Goal, AActor* Subject, bool bPursuit, bool bEscape);

    bool SweepSwimDirection(const FVector& Direction, float Distance, FHitResult& Hit) const;
    FVector ChooseSwimDirection(const FVector& Preferred, float Distance);
    void UpdateObstacleAvoidance(const FVector& Preferred, float Distance);

    // =========================================================
    // Flee
    // =========================================================

    AActor* GetFleeSourceActor() const;


    bool IsFarEnoughFromFleeSource() const;


    bool MoveByARuleAwayFromActor(AActor* SourceActor);


    // =========================================================
    // GoToHook
    // =========================================================

    bool ShouldForceGoToHook() const;
    void TickNPCStrategy();
    float GetStrategyStage(int32& LivingCount);
    float ScoreStrategyFish(const FNPCStrategyFish& Fish, const TArray<FNPCStrategyFish>& Catalog, float Stage) const;
    FNPCStrategyFish ChooseStrategyFish(const TArray<FNPCStrategyFish>& Catalog, int32 Budget, float Stage, FString* DebugScores) const;
    void TickRouteProgress();
    bool IsRouteDashSuppressed(const FVector& Goal) const;
    bool HasPassedRoutePoint(const FVector& Goal, float Radius) const;

    TArray<FNPCStrategyFish> StrategyCatalog;
    FName StrategySmallFishId;
    FName StrategyCurrentFishId;
    float StrategyPayPerPlankton = 0.0f;
    bool bNPCStrategyEnabled = false;
    bool bMatchAILevelAssigned = false;
    double NextStrategyEvaluation = 0.0;
    double StrategyModeHoldUntil = 0.0;
    double StrategyFirstInGameTime = -1.0;
    int32 StrategyStartingCount = 0;
    int32 StrategyPurchaseId = 0;
    double StrategyPurchaseDeadline = 0.0;
    bool bStrategyPurchasePending = false;
    FString LastStrategyDecision;
    FVector RoutePreviousPosition = FVector::ZeroVector;
    FVector RouteCurrentPosition = FVector::ZeroVector;
    FVector RouteSamplePosition = FVector::ZeroVector;
    FVector RoutePreviousDirection = FVector::ZeroVector;
    FVector RouteProgressGoal = FVector::ZeroVector;
    EEnemyAIMode RouteProgressMode = EEnemyAIMode::Wander;
    bool bRouteHasSegment = false;
    bool bSpawnObjectivePassed = false;
    bool bRouteSampleValid = false;
    double RouteSampleTime = 0.0;
    double RouteProgressSince = 0.0;
    double RouteDashSuppressedUntil = 0.0;
    double StrategyHookRetryAfter = 0.0;
    float RouteStartDistance = 0.0f;
    float RouteBestDistance = 0.0f;
    float RouteTravel = 0.0f;
    int32 RouteReversals = 0;
    int32 RouteStallCount = 0;


    bool IsHookTargetValid() const;


    bool IsHookTargetActive() const;


    bool TryCallBoolFunctionNoParams(
        AActor* TargetActor,
        const FName& FunctionName,
        bool& OutReturnValue
    ) const;


    void RequestActiveHookSearch();


    bool IsNearHook() const;


    AActor* FindNearestGoToHookEnemy() const;


    bool TryAttackDuringGoToHook();


    float CalculateGoToHookAttackChance() const;


    // =========================================================
    // AttackLock
    // =========================================================

    bool CanEnterAttackMode() const;


    // =========================================================
    // Aルール / Steering
    // =========================================================

    FVector CalculateARuleMoveLocation(
        const FVector& GoalLocation
    );


    FVector CalculateAvoidDirection() const;


    bool MoveByARuleToLocation(
        const FVector& GoalLocation
    );


    bool MoveForwardOnlyToLocation(
        const FVector& GoalLocation,
        float DeltaTime
    );


    // =========================================================
    // 汎用
    // =========================================================

    bool ShouldMakeDecision() const;


    void SetNextDecisionTime(
        float MinTime,
        float MaxTime
    );


    bool TryChance(float Chance) const;
};