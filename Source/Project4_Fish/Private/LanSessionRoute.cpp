#include "LanSessionRoute.h"

#include "Containers/Ticker.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Interfaces/IPv4/IPv4Endpoint.h"
#include "OnlineSubsystem.h"
#include "OnlineSubsystemUtils.h"
#include "SocketSubsystem.h"
#include "Sockets.h"

namespace
{
constexpr int32 ProbePort = 14002;
constexpr int32 PacketLimit = 160;
constexpr int32 PacketsPerTick = 48;
constexpr TCHAR QueryPrefix[] = TEXT("FishRoute1?");
constexpr TCHAR ReplyPrefix[] = TEXT("FishRoute1!");
DEFINE_LOG_CATEGORY_STATIC(LogFishLanRoute, Log, All);

ISocketSubsystem& Sockets()
{
    return *ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
}

void CloseSocket(FSocket*& Socket)
{
    if (Socket)
    {
        Sockets().DestroySocket(Socket);
        Socket = nullptr;
    }
}

FSocket* OpenSocket(int32 Port)
{
    FSocket* Socket = Sockets().CreateSocket(NAME_DGram, TEXT("Fish LAN route"), FNetworkProtocolTypes::IPv4);
    if (!Socket)
    {
        return nullptr;
    }

    auto BindAddress = Sockets().CreateInternetAddr(FNetworkProtocolTypes::IPv4);
    BindAddress->SetAnyAddress();
    BindAddress->SetPort(Port);
    if (!Socket->SetNonBlocking(true) || !Socket->SetBroadcast(true) || !Socket->Bind(*BindAddress))
    {
        CloseSocket(Socket);
    }
    return Socket;
}

void Send(FSocket& Socket, const FInternetAddr& Address, const FString& Text)
{
    const FTCHARToUTF8 Bytes(*Text);
    int32 Sent = 0;
    Socket.SendTo(reinterpret_cast<const uint8*>(Bytes.Get()), Bytes.Length(), Sent, Address);
}

FString ReadPacket(const uint8* Bytes, int32 Count)
{
    if (Count <= 0 || Count >= PacketLimit)
    {
        return {};
    }
    for (int32 Index = 0; Index < Count; ++Index)
    {
        if (Bytes[Index] < 33 || Bytes[Index] > 126)
        {
            return {};
        }
    }
    const FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Bytes), Count);
    return FString(Text.Length(), Text.Get());
}
}

bool ULanSessionRouteResponder::DoesSupportWorldType(EWorldType::Type Type) const
{
    return Type == EWorldType::Game || Type == EWorldType::PIE;
}

TStatId ULanSessionRouteResponder::GetStatId() const
{
    RETURN_QUICK_DECLARE_CYCLE_STAT(ULanSessionRouteResponder, STATGROUP_Tickables);
}

void ULanSessionRouteResponder::Deinitialize()
{
    CloseSocket(Socket);
    Super::Deinitialize();
}

void ULanSessionRouteResponder::Tick(float DeltaTime)
{
    Super::Tick(DeltaTime);
    UWorld* World = GetWorld();
    const UNetDriver* Driver = World ? World->GetNetDriver() : nullptr;
    if (!Driver || Driver->ServerConnection || World->GetNetMode() == NM_Standalone)
    {
        CloseSocket(Socket);
        return;
    }
    auto* Subsystem = Online::GetSubsystem(World);
    if (!Subsystem || Subsystem->GetSubsystemName() != FName(TEXT("NULL")))
    {
        return;
    }
    auto Sessions = Subsystem->GetSessionInterface();
    const auto* Session = Sessions.IsValid() ? Sessions->GetNamedSession(NAME_GameSession) : nullptr;
    if (!Session || !Session->SessionSettings.bIsLANMatch || !Session->SessionInfo.IsValid())
    {
        CloseSocket(Socket);
        return;
    }

    if (!Socket && FPlatformTime::Seconds() >= RetryAt)
    {
        Socket = OpenSocket(ProbePort);
        RetryAt = FPlatformTime::Seconds() + 2.0;
        if (!Socket)
        {
            UE_LOG(LogFishLanRoute, Warning, TEXT("Could not listen on UDP port %d for LAN route confirmation"), ProbePort);
        }
    }
    if (!Socket)
    {
        return;
    }

    const FString Expected = FString(QueryPrefix) + Session->GetSessionIdStr() + TEXT("/");
    auto Source = Sockets().CreateInternetAddr(FNetworkProtocolTypes::IPv4);
    uint8 Bytes[PacketLimit];
    int32 Count = 0;
    for (int32 Index = 0; Index < PacketsPerTick && Socket->RecvFrom(Bytes, sizeof(Bytes), Count, *Source); ++Index)
    {
        const FString Packet = ReadPacket(Bytes, Count);
        FGuid Nonce;
        if (Packet.StartsWith(Expected, ESearchCase::CaseSensitive) &&
            FGuid::ParseExact(Packet.Mid(Expected.Len()), EGuidFormats::Digits, Nonce))
        {
            Send(*Socket, *Source, FString(ReplyPrefix) + Packet.Mid(UE_ARRAY_COUNT(QueryPrefix) - 1));
        }
    }
}

UJoinLanSessionByRoute* UJoinLanSessionByRoute::JoinSessionByRoute(UObject* WorldContextObject,
    APlayerController* PlayerController, const FBlueprintSessionResult& SearchResult)
{
    auto* Action = NewObject<UJoinLanSessionByRoute>();
    Action->Controller = PlayerController;
    Action->ConnectionWorld = PlayerController ? PlayerController->GetWorld() : nullptr;
    Action->Search = SearchResult.OnlineResult;
    Action->RegisterWithGameInstance(WorldContextObject);
    return Action;
}

void UJoinLanSessionByRoute::Activate()
{
    auto* Subsystem = ConnectionWorld.IsValid() ? Online::GetSubsystem(ConnectionWorld.Get()) : nullptr;
    if (!Controller.IsValid() || !Subsystem || !Search.IsValid())
    {
        Finish(false);
        return;
    }

    Sessions = Subsystem->GetSessionInterface();
    if (!Sessions.IsValid())
    {
        Finish(false);
        return;
    }
    FString Advertised;
    if (Subsystem->GetSubsystemName() != FName(TEXT("NULL")) || !Search.Session.SessionSettings.bIsLANMatch ||
        !Sessions->GetResolvedConnectString(Search, NAME_GamePort, Advertised))
    {
        StartJoin();
        return;
    }

    FIPv4Endpoint Endpoint;
    if (FIPv4Endpoint::Parse(Advertised, Endpoint))
    {
        DirectProbe = Sockets().CreateInternetAddr(FNetworkProtocolTypes::IPv4);
        DirectProbe->SetIp(Endpoint.Address.Value);
        DirectProbe->SetPort(ProbePort);
    }
    Socket = OpenSocket(0);
    if (!Socket)
    {
        StartJoin();
        return;
    }
    Request = Search.GetSessionIdStr() + TEXT("/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
    Deadline = FPlatformTime::Seconds() + 1.25;
    TickHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateUObject(this, &UJoinLanSessionByRoute::Poll));
}

bool UJoinLanSessionByRoute::Poll(float DeltaTime)
{
    if (!Controller.IsValid() || Controller->GetWorld() != ConnectionWorld.Get())
    {
        TickHandle.Reset();
        Finish(false);
        return false;
    }

    auto Source = Sockets().CreateInternetAddr(FNetworkProtocolTypes::IPv4);
    uint8 Bytes[PacketLimit];
    int32 Count = 0;
    const FString Expected = FString(ReplyPrefix) + Request;
    for (int32 Index = 0; Index < PacketsPerTick && Socket->RecvFrom(Bytes, sizeof(Bytes), Count, *Source); ++Index)
    {
        if (Source->GetPort() == ProbePort && ReadPacket(Bytes, Count) == Expected)
        {
            Route = Source->ToString(false);
            break;
        }
    }
    const double Now = FPlatformTime::Seconds();
    if (!Route.IsEmpty() || Now >= Deadline)
    {
        TickHandle.Reset();
        ReleaseProbe();
        StartJoin();
        return false;
    }
    if (Now >= SendAt)
    {
        auto Broadcast = Sockets().CreateInternetAddr(FNetworkProtocolTypes::IPv4);
        Broadcast->SetBroadcastAddress();
        Broadcast->SetPort(ProbePort);
        const FString Packet = FString(QueryPrefix) + Request;
        Send(*Socket, *Broadcast, Packet);
        if (DirectProbe.IsValid())
        {
            Send(*Socket, *DirectProbe, Packet);
        }
        SendAt = Now + 0.28;
    }
    return true;
}

void UJoinLanSessionByRoute::StartJoin()
{
    JoinHandle = Sessions->AddOnJoinSessionCompleteDelegate_Handle(
        FOnJoinSessionCompleteDelegate::CreateUObject(this, &UJoinLanSessionByRoute::OnJoined));
    if (!Sessions->JoinSession(0, NAME_GameSession, Search) && JoinHandle.IsValid())
    {
        Finish(false);
    }
}

void UJoinLanSessionByRoute::OnJoined(FName Name, EOnJoinSessionCompleteResult::Type Result)
{
    if (Name != NAME_GameSession)
    {
        return;
    }
    FString Target;
    if (Result != EOnJoinSessionCompleteResult::Success || !Controller.IsValid() ||
        !Sessions->GetResolvedConnectString(Name, Target))
    {
        Finish(false);
        return;
    }

    if (!Route.IsEmpty())
    {
        const FURL Advertised(nullptr, *Target, TRAVEL_Absolute);
        Target = FString::Printf(TEXT("%s:%d"), *Route, Advertised.Port);
    }
    UE_LOG(LogFishLanRoute, Log, TEXT("Joining LAN session at %s (route verified: %s)"),
        *Target, Route.IsEmpty() ? TEXT("no") : TEXT("yes"));
    Controller->ClientTravel(Target, TRAVEL_Absolute);
    Finish(true);
}

void UJoinLanSessionByRoute::ReleaseProbe()
{
    if (TickHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
        TickHandle.Reset();
    }
    CloseSocket(Socket);
}

void UJoinLanSessionByRoute::Finish(bool bSuccess)
{
    ReleaseProbe();
    if (JoinHandle.IsValid() && Sessions.IsValid())
    {
        Sessions->ClearOnJoinSessionCompleteDelegate_Handle(JoinHandle);
        JoinHandle.Reset();
    }
    (bSuccess ? OnSuccess : OnFailure).Broadcast();
    SetReadyToDestroy();
}

void UJoinLanSessionByRoute::BeginDestroy()
{
    ReleaseProbe();
    if (JoinHandle.IsValid() && Sessions.IsValid())
    {
        Sessions->ClearOnJoinSessionCompleteDelegate_Handle(JoinHandle);
    }
    Super::BeginDestroy();
}
