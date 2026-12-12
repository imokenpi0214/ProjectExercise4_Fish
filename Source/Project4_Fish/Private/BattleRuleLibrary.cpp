#include "BattleRuleLibrary.h"

#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"

bool UBattleRuleLibrary::IsListenServerHost(const APlayerController* Controller)
{
    return IsValid(Controller) && Controller->IsLocalController() && Controller->GetNetMode() == NM_ListenServer;
}

bool UBattleRuleLibrary::HasLivingHumanOpponent(const APlayerController* Controller, const TArray<AActor*>& LivingParticipants)
{
    return LivingParticipants.ContainsByPredicate([Controller](const AActor* Participant)
    {
        const auto* Pawn = Cast<APawn>(Participant);
        const auto* Player = IsValid(Pawn) ? Cast<APlayerController>(Pawn->GetController()) : nullptr;
        return IsValid(Player) && Player != Controller;
    });
}

bool UBattleRuleLibrary::CanUseCombatActions(const AActor* Fighter)
{
    static const FName SafeZoneTag(TEXT("InSafeZone"));
    return IsValid(Fighter) && !Fighter->ActorHasTag(SafeZoneTag);
}
