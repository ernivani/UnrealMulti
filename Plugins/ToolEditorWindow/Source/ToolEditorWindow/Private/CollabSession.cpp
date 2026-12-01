// Copyright Epic Games, Inc. All Rights Reserved.

#include "CollabSession.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "CollabAvatar.h"
#include "CollabConnection.h"
#include "CollabProtocol.h"
#include "CollabSettings.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/LineBatchComponent.h"
#include "GameFramework/PlayerController.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/Selection.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Interfaces/IPv4/IPv4Endpoint.h"
#include "LevelEditorViewport.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "SocketSubsystem.h"
#include "Styling/StyleColors.h"

DEFINE_LOG_CATEGORY_STATIC(LogCollab, Log, All);

#define LOCTEXT_NAMESPACE "CollabSession"

namespace
{
	constexpr double SendInterval = 0.1;
	constexpr double HeartbeatInterval = 1.0;
	constexpr double PeerTimeout = 6.0;
	constexpr double HandshakeTimeout = 5.0;
	/** Through a relay the hello makes a longer trip: guest -> relay -> host's control link -> new link -> host. */
	constexpr double RelayHandshakeTimeout = 12.0;
	constexpr double BusDiscoveryTimeout = 8.0;
	constexpr double BusHelloInterval = 1.0;
	constexpr double FingerprintInterval = 3.0;
	/** Fingerprints must differ this many times in a row: edits in flight make them differ briefly. */
	constexpr int32 MismatchesBeforeWarning = 2;
	/** A link with more than this waiting doesn't get the next avatar pose: it would only arrive late. */
	constexpr int32 MaxPendingForAvatar = 256 * 1024;
	/** Edit messages are split so none gets near the size limit. */
	constexpr int32 OpsChunkBytes = 2 * 1024 * 1024;

	constexpr uint32 DrawBatchBase = 0xC0110000;
	constexpr float SelectionOverlayOpacity = 0.4f;
	constexpr float LabelHeight = 40.f;
	const TCHAR* CameraMeshPath = TEXT("/Engine/EditorMeshes/Camera/SM_CineCam.SM_CineCam");
	const TCHAR* CameraMaterialPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
	// Same offset UCineCameraComponent uses so the lens sits on the view point
	const FTransform CameraMeshOffset(FRotator(0.f, 90.f, 0.f), FVector(-46.f, 0.f, -24.f));

	FText Num(int32 Value)
	{
		return FText::AsNumber(Value, &FNumberFormattingOptions::DefaultNoGrouping());
	}

	TArray<FString> ReadStringArray(const FJsonObject& Object, const TCHAR* Field, bool& bOutFound)
	{
		TArray<FString> Strings;
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		bOutFound = Object.TryGetArrayField(Field, Values);
		if (bOutFound)
		{
			for (const TSharedPtr<FJsonValue>& Value : *Values)
			{
				FString String;
				if (Value.IsValid() && Value->TryGetString(String))
				{
					Strings.Add(MoveTemp(String));
				}
			}
		}
		return Strings;
	}

	TSharedRef<FJsonObject> MakeHello(const FString& Code, const FString& Name, const FString& Level)
	{
		const TSharedRef<FJsonObject> Hello = CollabProtocol::MakeMessage(TEXT("hello"));
		Hello->SetNumberField(TEXT("version"), CollabProtocol::Version);
		Hello->SetStringField(TEXT("code"), Code);
		Hello->SetStringField(TEXT("name"), Name);
		Hello->SetStringField(TEXT("level"), Level);
		return Hello;
	}
}

FCollabSession::FCollabSession()
{
	WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddRaw(this, &FCollabSession::OnWorldCleanup);
	SetStatus(LOCTEXT("StatusIdle", "Not in a session."), EStatusKind::Info);
}

FCollabSession::~FCollabSession()
{
	Leave();
	FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
}

TStatId FCollabSession::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(FCollabSession, STATGROUP_Tickables);
}

void FCollabSession::SetStatus(const FText& Text, EStatusKind Kind)
{
	StatusText = Text;
	StatusKind = Kind;
	if (Kind == EStatusKind::Error)
	{
		UE_LOG(LogCollab, Warning, TEXT("%s"), *Text.ToString());
	}
	else
	{
		UE_LOG(LogCollab, Log, TEXT("%s"), *Text.ToString());
	}
}

FLinearColor FCollabSession::GetParticipantColor(int32 ParticipantId)
{
	// Never orange: that's the editor's own selection color
	const FSlateColor* Palette[] =
	{
		&FStyleColors::AccentBlue, &FStyleColors::AccentGreen, &FStyleColors::AccentPurple, &FStyleColors::AccentPink,
		&FStyleColors::AccentYellow, &FStyleColors::AccentRed, &FStyleColors::AccentBrown, &FStyleColors::AccentWhite,
	};
	return Palette[FMath::Abs(ParticipantId) % UE_ARRAY_COUNT(Palette)]->GetSpecifiedColor();
}

FString FCollabSession::SanitizeName(const FString& Name)
{
	FString Clean;
	for (const TCHAR Char : Name.Left(32))
	{
		if (!FChar::IsControl(Char))
		{
			Clean.AppendChar(Char);
		}
	}
	Clean.TrimStartAndEndInline();
	return Clean.IsEmpty() ? TEXT("Anonymous") : Clean;
}

// ---------------------------------------------------------------------------------------------------------------------
// Session lifecycle

bool FCollabSession::Host()
{
	Leave();

	const UCollabSettings* Settings = GetDefault<UCollabSettings>();
	LocalName = Settings->GetEffectiveName();
	bMessageBus = Settings->Transport == ECollabTransport::MessageBus;
	bRelay = Settings->Transport == ECollabTransport::Relay;
	bSyncEdits = Settings->bSyncLevelEdits;
	SessionCode = CollabProtocol::GenerateSessionCode();

	FText Error;
	if (bMessageBus)
	{
		BusHub = FCollabBusHub::Open(SessionCode, Error);
		if (!BusHub)
		{
			SetStatus(Error, EStatusKind::Error);
			return false;
		}
	}
	else if (bRelay)
	{
		FString RelayAddress;
		uint16 RelayPort = 0;
		if (!CollabProtocol::ParseEndpoint(Settings->RelayServer, RelayAddress, RelayPort))
		{
			SetStatus(FText::Format(LOCTEXT("BadRelay", "Invalid relay server \"{0}\" in Editor Preferences > Plugins > Collab Presence: expected name:port or IPv4:port."), FText::FromString(Settings->RelayServer)), EStatusKind::Error);
			return false;
		}
		RelayHost = FCollabRelayHost::Connect(RelayAddress, RelayPort, SessionCode, Error);
		if (!RelayHost)
		{
			SetStatus(Error, EStatusKind::Error);
			return false;
		}
		HostIp = RelayAddress;
		HostPort = RelayPort;
		bRelayOpen = false;
	}
	else
	{
		Listener = FCollabTcpListener::Listen(Settings->DefaultPort, Error);
		if (!Listener)
		{
			SetStatus(Error, EStatusKind::Error);
			return false;
		}
		HostIp = GetLocalIp();
		HostPort = Settings->DefaultPort;
	}

	LocalId = 0;
	NextGuestId = 1;
	Phase = EPhase::Hosting;
	PhaseStartTime = FPlatformTime::Seconds();
	ResetLocalSendState();
	LevelSync.SetCapturing(bSyncEdits);
	++RosterVersion;
	SetStatus(bMessageBus ? LOCTEXT("HostingBus", "Session open on the Message Bus. Waiting for guests on the local network...")
		: bRelay ? LOCTEXT("RelayConnecting", "Connecting to the relay...")
		: LOCTEXT("HostingTcp", "Session open. Waiting for guests..."), EStatusKind::Info);
	return true;
}

bool FCollabSession::Join(const FString& InviteLink)
{
	Leave();

	CollabProtocol::FInviteLink Link;
	FText Error;
	if (!CollabProtocol::ParseInviteLink(InviteLink, Link, Error))
	{
		SetStatus(Error, EStatusKind::Error);
		return false;
	}

	LocalName = GetDefault<UCollabSettings>()->GetEffectiveName();
	SessionCode = Link.Code;
	bMessageBus = Link.bMessageBus;
	bRelay = Link.bRelay;

	if (bMessageBus)
	{
		BusHub = FCollabBusHub::Open(SessionCode, Error);
		if (!BusHub)
		{
			SetStatus(Error, EStatusKind::Error);
			return false;
		}
		SetStatus(FText::Format(LOCTEXT("SearchingBus", "Looking for session {0} on the local network..."), FText::FromString(SessionCode)), EStatusKind::Info);
	}
	else
	{
		HostLink = FCollabTcpConnection::ConnectTo(Link.Address, Link.Port, Error);
		if (!HostLink)
		{
			SetStatus(Error, EStatusKind::Error);
			return false;
		}
		if (bRelay)
		{
			// Goes out before the hello, on the same link: the relay reads it, then pipes the rest to the host
			const TSharedRef<FJsonObject> RelayJoin = CollabProtocol::MakeMessage(TEXT("relay_join"));
			RelayJoin->SetStringField(TEXT("code"), SessionCode);
			HostLink->Send(CollabProtocol::ToJsonString(RelayJoin));
		}
		SetStatus(FText::Format(bRelay ? LOCTEXT("ConnectingRelay", "Connecting through the relay {0}...") : LOCTEXT("Connecting", "Connecting to {0}..."),
			FText::FromString(HostLink->Describe())), EStatusKind::Info);
	}

	Phase = EPhase::Joining;
	PhaseStartTime = FPlatformTime::Seconds();
	LastHelloTime = 0.0;
	bHelloSent = false;
	return true;
}

void FCollabSession::Leave(const FText& Reason, EStatusKind ReasonKind)
{
	if (Phase == EPhase::Idle)
	{
		if (!Reason.IsEmpty())
		{
			SetStatus(Reason, ReasonKind);
		}
		return;
	}

	// Tell the others right away instead of letting them wait for the timeout
	if (IsInSession())
	{
		const TSharedRef<FJsonObject> Bye = CollabProtocol::MakeMessage(TEXT("bye"));
		Bye->SetNumberField(TEXT("from"), LocalId);
		Phase == EPhase::Hosting ? SendToGuests(Bye) : SendToHost(Bye);
	}

	EnterIdle();
	SetStatus(Reason.IsEmpty() ? LOCTEXT("StatusIdle", "Not in a session.") : Reason, Reason.IsEmpty() ? EStatusKind::Info : ReasonKind);
}

void FCollabSession::EnterIdle()
{
	// Closed gracefully so a bye queued just before still arrives
	for (FGuestLink& Link : Guests)
	{
		Retire(MoveTemp(Link.Connection));
	}
	Guests.Reset();
	Retire(MoveTemp(HostLink));
	Listener.Reset();
	RelayHost.Reset();
	bRelayOpen = false;
	BusHub.Reset();

	for (TPair<int32, FParticipant>& Entry : Participants)
	{
		DestroyParticipantVisuals(Entry.Value);
	}
	Participants.Reset();
	ClearHighlights();

	LevelSync.SetCapturing(false);
	LevelSync.UnlockSaving();

	Phase = EPhase::Idle;
	FollowedId = INDEX_NONE;
	bDiverged = false;
	bResyncPending = false;
	MismatchStreak = 0;
	EditWarning = FText::GetEmpty();
	SessionCode.Reset();
	++RosterVersion;
}

FString FCollabSession::GetInviteLink() const
{
	if (Phase != EPhase::Hosting || (bRelay && !bRelayOpen))
	{
		return FString();
	}
	CollabProtocol::FInviteLink Link;
	Link.bMessageBus = bMessageBus;
	Link.bRelay = bRelay;
	Link.Address = HostIp;
	Link.Port = static_cast<uint16>(HostPort);
	Link.Code = SessionCode;
	return CollabProtocol::MakeInviteLink(Link);
}

// ---------------------------------------------------------------------------------------------------------------------
// Tick

void FCollabSession::Tick(float DeltaTime)
{
	const double Now = FPlatformTime::Seconds();

	if (BusHub.IsValid())
	{
		BusHub->Pump();
	}
	PumpRetired(Now);

	switch (Phase)
	{
	case EPhase::Hosting:	TickHost(Now); break;
	case EPhase::Joining:	TickJoining(Now); break;
	case EPhase::Joined:	TickJoined(Now); break;
	default: return;
	}

	if (IsInSession())
	{
		SendLocalState(Now);
		SendLocalAvatar(Now);
		TickAvatars(DeltaTime, Now);
		FollowTick(DeltaTime);
		UpdateLabels();
	}
}

void FCollabSession::TickHost(double Now)
{
	// New links
	if (Listener)
	{
		while (TUniquePtr<FCollabConnection> Connection = Listener->Accept())
		{
			UE_LOG(LogCollab, Log, TEXT("Incoming connection from %s"), *Connection->Describe());
			FGuestLink& Link = Guests.AddDefaulted_GetRef();
			Link.Connection = MoveTemp(Connection);
			Link.OpenedAt = Link.LastHeard = Now;
		}
	}
	if (RelayHost)
	{
		TArray<TUniquePtr<FCollabConnection>> Arrivals;
		const FCollabRelayHost::EState RelayState = RelayHost->Update(Now, Arrivals);
		if (RelayState == FCollabRelayHost::EState::Failed)
		{
			if (!bRelayOpen || Guests.IsEmpty())
			{
				Leave(RelayHost->GetError(), EStatusKind::Error);
				return;
			}
			// Guests already in have their own links through the relay and keep working; only new ones can't join
			SetStatus(FText::Format(LOCTEXT("RelayLostKeep", "{0} Guests already here stay connected, new ones can't join: host again to get a new link."), RelayHost->GetError()), EStatusKind::Warning);
			RelayHost.Reset();
			bRelayOpen = false;
		}
		if (RelayState == FCollabRelayHost::EState::Open && !bRelayOpen)
		{
			bRelayOpen = true;
			SetStatus(LOCTEXT("HostingRelay", "Session open over the internet. Copy the link and send it."), EStatusKind::Ok);
		}
		for (TUniquePtr<FCollabConnection>& Connection : Arrivals)
		{
			FGuestLink& Link = Guests.AddDefaulted_GetRef();
			Link.Connection = MoveTemp(Connection);
			Link.OpenedAt = Link.LastHeard = Now;
		}
	}
	if (BusHub)
	{
		for (const FMessageAddress& Sender : BusHub->TakeNewSenders())
		{
			FGuestLink& Link = Guests.AddDefaulted_GetRef();
			Link.Connection = MakeUnique<FCollabBusConnection>(BusHub.ToSharedRef(), Sender);
			Link.OpenedAt = Link.LastHeard = Now;
		}
	}

	// Pump every link; backward because links can be dropped while handling their messages
	for (int32 Index = Guests.Num() - 1; Index >= 0; --Index)
	{
		TArray<FString> Messages;
		const bool bAlive = Guests[Index].Connection->Update(Messages);
		if (!Messages.IsEmpty())
		{
			Guests[Index].LastHeard = Now;
		}

		FCollabConnection* Connection = Guests[Index].Connection.Get();
		for (const FString& Json : Messages)
		{
			HandleGuestMessage(Index, Json);
			if (!Guests.IsValidIndex(Index) || Guests[Index].Connection.Get() != Connection)
			{
				break;
			}
		}
		if (!Guests.IsValidIndex(Index) || Guests[Index].Connection.Get() != Connection)
		{
			continue;
		}

		const FGuestLink& Link = Guests[Index];
		if (!bAlive)
		{
			DropGuest(Index, LOCTEXT("ConnectionClosed", "connection closed"));
		}
		else if (Link.Id == INDEX_NONE && Now - Link.OpenedAt > HandshakeTimeout)
		{
			DropGuest(Index, LOCTEXT("NoHello", "no hello"));
		}
		else if (Link.Id != INDEX_NONE && Now - Link.LastHeard > PeerTimeout)
		{
			DropGuest(Index, LOCTEXT("TimedOut", "no news for 6 s"));
		}
	}

	// Fingerprint so guests notice a divergence
	if (bSyncEdits && Participants.Num() > 0 && Now - LastFingerprintTime >= FingerprintInterval)
	{
		LastFingerprintTime = Now;
		uint64 Hash = 0;
		int32 Count = 0;
		FCollabLevelSync::ComputeFingerprint(GetEditorWorld(), Hash, Count);
		const TSharedRef<FJsonObject> Fingerprint = CollabProtocol::MakeMessage(TEXT("fp"));
		// As a string: JSON numbers lose 64-bit precision
		Fingerprint->SetStringField(TEXT("hash"), LexToString(Hash));
		Fingerprint->SetNumberField(TEXT("count"), Count);
		SendToGuests(Fingerprint);
	}
}

void FCollabSession::TickJoining(double Now)
{
	const double Timeout = bMessageBus ? BusDiscoveryTimeout : bRelay ? RelayHandshakeTimeout : HandshakeTimeout;
	if (Now - PhaseStartTime > Timeout)
	{
		Leave(bMessageBus
			? FText::Format(LOCTEXT("BusNotFound", "No session {0} found on the local network (wrong code, session closed, or another network?)."), FText::FromString(SessionCode))
			: bRelay ? LOCTEXT("RelayJoinTimeout", "The host didn't answer through the relay (session closed, or the host lost its connection?).")
			: LOCTEXT("ConnectTimeout", "The host didn't answer within 5 s (wrong address, session closed or firewall?)."),
			EStatusKind::Error);
		return;
	}

	if (bMessageBus && !HostLink)
	{
		// Lock onto the editor that answers our hello; any other sender of this code is ignored
		for (const FMessageAddress& Sender : BusHub->TakeNewSenders())
		{
			TArray<FString> Messages;
			BusHub->TakeMessages(Sender, Messages);
			const bool bFromHost = Messages.ContainsByPredicate([](const FString& Json)
			{
				FString Type;
				return CollabProtocol::ParseMessage(Json, Type) && (Type == TEXT("welcome") || Type == TEXT("reject"));
			});
			if (!bFromHost)
			{
				BusHub->Forget(Sender);
				continue;
			}

			HostLink = MakeUnique<FCollabBusConnection>(BusHub.ToSharedRef(), Sender);
			for (const FString& Json : Messages)
			{
				HandleHostMessage(Json);
				if (Phase == EPhase::Idle)
				{
					return;
				}
			}
			break;
		}

		// Editors take a moment to discover each other: repeat the hello until someone answers
		if (!HostLink && Now - LastHelloTime >= BusHelloInterval)
		{
			LastHelloTime = Now;
			BusHub->Publish(CollabProtocol::ToJsonString(MakeHello(SessionCode, LocalName, GetLocalLevelName())));
		}
		return;
	}

	if (!HostLink)
	{
		return;
	}

	TArray<FString> Messages;
	const bool bAlive = HostLink->Update(Messages);

	// Its last words first: a refusal explains itself better than "connection closed"
	for (const FString& Json : Messages)
	{
		HandleHostMessage(Json);
		if (Phase == EPhase::Idle)
		{
			return;
		}
	}

	if (!bAlive)
	{
		Leave(FText::Format(bRelay
			? LOCTEXT("RelayRefusedConnect", "Could not reach the relay {0} (server down, or no internet?).")
			: LOCTEXT("Refused", "Could not reach {0}: connection refused (session closed, wrong port or firewall?)."), FText::FromString(HostLink->Describe())), EStatusKind::Error);
		return;
	}

	if (Phase == EPhase::Joining && HostLink->IsReady() && !bHelloSent)
	{
		bHelloSent = true;
		SetStatus(LOCTEXT("CheckingCode", "Connected, checking the session code..."), EStatusKind::Info);
		HostLink->Send(CollabProtocol::ToJsonString(MakeHello(SessionCode, LocalName, GetLocalLevelName())));
	}
}

void FCollabSession::TickJoined(double Now)
{
	TArray<FString> Messages;
	const bool bAlive = HostLink && HostLink->Update(Messages);

	if (!Messages.IsEmpty())
	{
		HostLastHeard = Now;
	}
	// Its last words first: "the host closed the session" beats "connection closed"
	for (const FString& Json : Messages)
	{
		HandleHostMessage(Json);
		if (Phase != EPhase::Joined)
		{
			return;
		}
	}

	if (!bAlive)
	{
		Leave(LOCTEXT("HostGone", "Disconnected: the connection to the host was closed."), EStatusKind::Error);
		return;
	}

	if (Now - HostLastHeard > PeerTimeout)
	{
		Leave(LOCTEXT("HostTimeout", "Disconnected: no news from the host for 6 s."), EStatusKind::Error);
	}
}

void FCollabSession::SendToHost(const TSharedRef<FJsonObject>& Message)
{
	if (HostLink)
	{
		HostLink->Send(CollabProtocol::ToJsonString(Message));
	}
}

void FCollabSession::SendToGuest(FGuestLink& Link, const TSharedRef<FJsonObject>& Message)
{
	Link.Connection->Send(CollabProtocol::ToJsonString(Message));
}

void FCollabSession::SendToGuests(const TSharedRef<FJsonObject>& Message, int32 ExceptId)
{
	FString Json;
	for (FGuestLink& Link : Guests)
	{
		if (Link.Id != INDEX_NONE && Link.Id != ExceptId)
		{
			if (Json.IsEmpty())
			{
				Json = CollabProtocol::ToJsonString(Message);
			}
			Link.Connection->Send(Json);
		}
	}
}

void FCollabSession::SendToGuestsIfKeepingUp(const TSharedRef<FJsonObject>& Message, int32 ExceptId)
{
	FString Json;
	for (FGuestLink& Link : Guests)
	{
		if (Link.Id != INDEX_NONE && Link.Id != ExceptId && Link.Connection->GetPendingBytes() <= MaxPendingForAvatar)
		{
			if (Json.IsEmpty())
			{
				Json = CollabProtocol::ToJsonString(Message);
			}
			Link.Connection->Send(Json);
		}
	}
}

void FCollabSession::SendOps(const TCHAR* Type, const TArray<TSharedPtr<FJsonValue>>& Ops, FGuestLink* OnlyTo)
{
	int32 Start = 0;
	while (Start < Ops.Num())
	{
		// Split by size (spawn ops carry whole actors) and by count
		int32 End = Start;
		int32 Bytes = 0;
		while (End < Ops.Num() && End - Start < CollabProtocol::MaxOpsPerMessage && (End == Start || Bytes < OpsChunkBytes))
		{
			const TSharedPtr<FJsonObject>* Op = nullptr;
			FString Text;
			if (Ops[End]->TryGetObject(Op) && (*Op)->TryGetStringField(TEXT("t3d"), Text))
			{
				Bytes += Text.Len();
			}
			Bytes += 256;
			++End;
		}

		const TSharedRef<FJsonObject> Message = CollabProtocol::MakeMessage(Type);
		Message->SetNumberField(TEXT("from"), LocalId);
		Message->SetArrayField(TEXT("ops"), TArray<TSharedPtr<FJsonValue>>(Ops.GetData() + Start, End - Start));

		if (OnlyTo)
		{
			SendToGuest(*OnlyTo, Message);
		}
		else if (Phase == EPhase::Hosting)
		{
			SendToGuests(Message);
		}
		else
		{
			SendToHost(Message);
		}
		Start = End;
	}
}

void FCollabSession::Retire(TUniquePtr<FCollabConnection> Connection)
{
	if (Connection)
	{
		Connection->BeginClose();
		Retired.Emplace(MoveTemp(Connection), FPlatformTime::Seconds() + 2.0);
	}
}

void FCollabSession::PumpRetired(double Now)
{
	for (int32 Index = Retired.Num() - 1; Index >= 0; --Index)
	{
		TArray<FString> Ignored;
		if (!Retired[Index].Key->Update(Ignored) || Now > Retired[Index].Value)
		{
			Retired.RemoveAt(Index);
		}
	}
}

void FCollabSession::DropGuest(int32 LinkIndex, const FText& Reason)
{
	const int32 Id = Guests[LinkIndex].Id;
	Guests.RemoveAt(LinkIndex);
	if (Id == INDEX_NONE)
	{
		return;
	}

	const FParticipant* Participant = Participants.Find(Id);
	const FText Who = Participant ? FText::FromString(Participant->Name) : LOCTEXT("AGuest", "A guest");
	RemoveParticipant(Id);
	SendToGuests(MakeRoster());
	SetStatus(Reason.IsEmpty()
		? FText::Format(LOCTEXT("GuestLeft", "{0} left the session."), Who)
		: FText::Format(LOCTEXT("GuestLost", "{0} disconnected ({1})."), Who, Reason), EStatusKind::Warning);
}

// ---------------------------------------------------------------------------------------------------------------------
// Host side

TSharedRef<FJsonObject> FCollabSession::MakeRoster() const
{
	TArray<TSharedPtr<FJsonValue>> Peers;
	const auto AddPeer = [&Peers](int32 Id, const FString& Name, const FString& Level)
	{
		const TSharedRef<FJsonObject> Peer = MakeShared<FJsonObject>();
		Peer->SetNumberField(TEXT("id"), Id);
		Peer->SetStringField(TEXT("name"), Name);
		Peer->SetStringField(TEXT("level"), Level);
		Peers.Add(MakeShared<FJsonValueObject>(Peer));
	};

	AddPeer(LocalId, LocalName, GetLocalLevelName());
	for (const TPair<int32, FParticipant>& Entry : Participants)
	{
		AddPeer(Entry.Key, Entry.Value.Name, Entry.Value.Level);
	}

	const TSharedRef<FJsonObject> Roster = CollabProtocol::MakeMessage(TEXT("roster"));
	Roster->SetArrayField(TEXT("peers"), Peers);
	return Roster;
}

void FCollabSession::RejectGuest(FGuestLink& Link, const TCHAR* Kind, const FString& Reason)
{
	const TSharedRef<FJsonObject> Reject = CollabProtocol::MakeMessage(TEXT("reject"));
	Reject->SetStringField(TEXT("kind"), Kind);
	Reject->SetStringField(TEXT("reason"), Reason);
	SendToGuest(Link, Reject);
}

void FCollabSession::AcceptGuest(FGuestLink& Link, const FJsonObject& Hello)
{
	FString Name;
	FString Level;
	Hello.TryGetStringField(TEXT("name"), Name);
	Hello.TryGetStringField(TEXT("level"), Level);

	Link.Id = NextGuestId++;
	const FString CleanName = SanitizeName(Name);
	AddParticipant(Link.Id, CleanName, Level);

	const TSharedRef<FJsonObject> Welcome = MakeRoster();
	Welcome->SetStringField(TEXT("type"), TEXT("welcome"));
	Welcome->SetNumberField(TEXT("version"), CollabProtocol::Version);
	Welcome->SetNumberField(TEXT("id"), Link.Id);
	Welcome->SetBoolField(TEXT("edits"), bSyncEdits);
	SendToGuest(Link, Welcome);

	// The newcomer needs everyone's current presence (ours is resent in full next tick), the others the new roster
	bCameraSent = bSelectionSent = false;
	LastSentFollow = -2;
	LastSentLevel.Reset();
	for (const TPair<int32, FParticipant>& Entry : Participants)
	{
		if (Entry.Key != Link.Id)
		{
			SendToGuest(Link, MakeFullState(Entry.Value));
		}
	}
	SendToGuests(MakeRoster(), Link.Id);

	SetStatus(FText::Format(LOCTEXT("GuestJoined", "{0} joined the session."), FText::FromString(CleanName)), EStatusKind::Ok);
}

void FCollabSession::HandleGuestMessage(int32 LinkIndex, const FString& Json)
{
	FString Type;
	const TSharedPtr<FJsonObject> Message = CollabProtocol::ParseMessage(Json, Type);
	if (!Message)
	{
		UE_LOG(LogCollab, Warning, TEXT("Ignored a malformed message from %s"), *Guests[LinkIndex].Connection->Describe());
		return;
	}

	FGuestLink& Link = Guests[LinkIndex];

	if (Type == TEXT("hello"))
	{
		if (Link.Id != INDEX_NONE)
		{
			// Our welcome got lost on the bus and the guest is still asking
			const TSharedRef<FJsonObject> Welcome = MakeRoster();
			Welcome->SetStringField(TEXT("type"), TEXT("welcome"));
			Welcome->SetNumberField(TEXT("version"), CollabProtocol::Version);
			Welcome->SetNumberField(TEXT("id"), Link.Id);
			Welcome->SetBoolField(TEXT("edits"), bSyncEdits);
			SendToGuest(Link, Welcome);
			return;
		}

		int32 Version = 0;
		FString Code;
		Message->TryGetNumberField(TEXT("version"), Version);
		Message->TryGetStringField(TEXT("code"), Code);

		if (Version != CollabProtocol::Version)
		{
			RejectGuest(Link, TEXT("version"), FString::Printf(TEXT("the host runs Collab Presence protocol %d, you run %d. Update the plugin on both sides"), CollabProtocol::Version, Version));
		}
		else if (!CollabProtocol::CodesMatch(Code, SessionCode))
		{
			RejectGuest(Link, TEXT("code"), TEXT("wrong session code"));
		}
		else if (Participants.Num() + 1 >= CollabProtocol::MaxParticipants)
		{
			RejectGuest(Link, TEXT("full"), FString::Printf(TEXT("the session is full (%d people)"), CollabProtocol::MaxParticipants));
		}
		else
		{
			AcceptGuest(Link, *Message);
			return;
		}

		// Rejected: the link closes gracefully so the reject reaches the guest
		Retire(MoveTemp(Link.Connection));
		Guests.RemoveAt(LinkIndex);
		return;
	}

	// Anything else needs an accepted guest
	if (Link.Id == INDEX_NONE)
	{
		return;
	}
	const int32 GuestId = Link.Id;
	FParticipant* Participant = Participants.Find(GuestId);
	if (!Participant)
	{
		return;
	}
	Participant->LastHeard = FPlatformTime::Seconds();

	// The host decides who a message is from: a guest can't speak for someone else
	Message->SetNumberField(TEXT("from"), GuestId);

	if (Type == TEXT("state"))
	{
		ApplyState(*Participant, *Message);
		SendToGuests(Message.ToSharedRef(), GuestId);
	}
	else if (Type == TEXT("avatar"))
	{
		ApplyAvatar(*Participant, *Message);
		SendToGuestsIfKeepingUp(Message.ToSharedRef(), GuestId);
	}
	else if (Type == TEXT("edit"))
	{
		if (bSyncEdits)
		{
			ApplyEdit(*Message, GuestId);
			SendToGuests(Message.ToSharedRef(), GuestId);
		}
	}
	else if (Type == TEXT("resync_request"))
	{
		const TSharedPtr<FJsonObject>* Actors = nullptr;
		if (bSyncEdits && Message->TryGetObjectField(TEXT("actors"), Actors))
		{
			TMap<FString, uint32> GuestHashes;
			for (const auto& Entry : (*Actors)->Values)
			{
				double Hash = 0.0;
				if (Entry.Value.IsValid() && Entry.Value->TryGetNumber(Hash))
				{
					GuestHashes.Add(FString(*Entry.Key), static_cast<uint32>(Hash));
				}
			}
			const FString Name = Participant->Name;
			const TArray<TSharedPtr<FJsonValue>> Ops = LevelSync.BuildResyncOps(GetEditorWorld(), GuestHashes);
			SendOps(TEXT("resync"), Ops, &Link);
			const TSharedRef<FJsonObject> Done = CollabProtocol::MakeMessage(TEXT("resync_done"));
			Done->SetNumberField(TEXT("count"), Ops.Num());
			SendToGuest(Link, Done);
			UE_LOG(LogCollab, Log, TEXT("Resynchronized %s: %d changes"), *Name, Ops.Num());
		}
	}
	else if (Type == TEXT("bye"))
	{
		DropGuest(LinkIndex, FText::GetEmpty());
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Guest side

void FCollabSession::HandleHostMessage(const FString& Json)
{
	FString Type;
	const TSharedPtr<FJsonObject> Message = CollabProtocol::ParseMessage(Json, Type);
	if (!Message)
	{
		UE_LOG(LogCollab, Warning, TEXT("Ignored a malformed message from the host."));
		return;
	}

	if (Type == TEXT("welcome"))
	{
		if (Phase != EPhase::Joining)
		{
			return;
		}
		int32 Version = 0;
		int32 Id = INDEX_NONE;
		Message->TryGetNumberField(TEXT("version"), Version);
		Message->TryGetNumberField(TEXT("id"), Id);
		if (Version != CollabProtocol::Version || Id <= 0)
		{
			Leave(FText::Format(LOCTEXT("VersionMismatch", "The host runs Collab Presence protocol {0}, you run {1}. Update the plugin on both sides."), Num(Version), Num(CollabProtocol::Version)), EStatusKind::Error);
			return;
		}

		LocalId = Id;
		bSyncEdits = true;
		Message->TryGetBoolField(TEXT("edits"), bSyncEdits);
		Phase = EPhase::Joined;
		HostLastHeard = FPlatformTime::Seconds();
		ResetLocalSendState();
		ApplyRoster(*Message);

		LevelSync.SetCapturing(bSyncEdits);
		if (bSyncEdits)
		{
			// Two people saving their own copy of the same .umap is a conflict nobody can merge
			LevelSync.LockSaving(GetEditorWorld());
		}

		const FParticipant* HostParticipant = Participants.Find(0);
		SetStatus(FText::Format(LOCTEXT("Joined", "Connected to {0}'s session."), FText::FromString(HostParticipant ? HostParticipant->Name : FString())), EStatusKind::Ok);
		return;
	}

	if (Type == TEXT("reject"))
	{
		FString Reason;
		Message->TryGetStringField(TEXT("reason"), Reason);
		FString Source;
		Message->TryGetStringField(TEXT("source"), Source);
		Leave(FText::Format(Source == TEXT("relay") ? LOCTEXT("RejectedByRelay", "The relay says: {0}.") : LOCTEXT("Rejected", "Refused by the host: {0}."),
			FText::FromString(Reason)), EStatusKind::Error);
		return;
	}

	if (Phase != EPhase::Joined)
	{
		return;
	}

	int32 From = INDEX_NONE;
	Message->TryGetNumberField(TEXT("from"), From);

	if (Type == TEXT("roster"))
	{
		ApplyRoster(*Message);
	}
	else if (Type == TEXT("state"))
	{
		if (FParticipant* Participant = Participants.Find(From))
		{
			Participant->LastHeard = FPlatformTime::Seconds();
			ApplyState(*Participant, *Message);
		}
	}
	else if (Type == TEXT("avatar"))
	{
		// From == LocalId can't happen (the host never echoes), but never draw ourselves
		FParticipant* Participant = From != LocalId ? Participants.Find(From) : nullptr;
		if (Participant)
		{
			Participant->LastHeard = FPlatformTime::Seconds();
			ApplyAvatar(*Participant, *Message);
		}
	}
	else if (Type == TEXT("edit"))
	{
		if (bSyncEdits && Participants.Contains(From))
		{
			ApplyEdit(*Message, From);
		}
	}
	else if (Type == TEXT("fp"))
	{
		OnFingerprint(*Message);
	}
	else if (Type == TEXT("resync"))
	{
		ApplyEdit(*Message, 0);
	}
	else if (Type == TEXT("resync_done"))
	{
		bResyncPending = false;
		bDiverged = false;
		MismatchStreak = 0;
		int32 Count = 0;
		Message->TryGetNumberField(TEXT("count"), Count);
		SetStatus(FText::Format(LOCTEXT("Resynced", "Level resynchronized from the host ({0} changes)."), Num(Count)), EStatusKind::Ok);
	}
	else if (Type == TEXT("bye") && From == 0)
	{
		Leave(LOCTEXT("HostClosed", "The host closed the session."), EStatusKind::Warning);
	}
}

void FCollabSession::ApplyRoster(const FJsonObject& Message)
{
	const TArray<TSharedPtr<FJsonValue>>* Peers = nullptr;
	if (!Message.TryGetArrayField(TEXT("peers"), Peers))
	{
		return;
	}

	TSet<int32> Present;
	for (const TSharedPtr<FJsonValue>& Value : *Peers)
	{
		const TSharedPtr<FJsonObject>* Peer = nullptr;
		int32 Id = INDEX_NONE;
		if (!Value.IsValid() || !Value->TryGetObject(Peer) || !(*Peer)->TryGetNumberField(TEXT("id"), Id) || Id < 0 || Id == LocalId)
		{
			continue;
		}
		FString Name;
		FString Level;
		(*Peer)->TryGetStringField(TEXT("name"), Name);
		(*Peer)->TryGetStringField(TEXT("level"), Level);
		Present.Add(Id);

		if (FParticipant* Existing = Participants.Find(Id))
		{
			Existing->Level = Level;
		}
		else
		{
			AddParticipant(Id, SanitizeName(Name), Level);
		}
	}

	TArray<int32> Gone;
	for (const TPair<int32, FParticipant>& Entry : Participants)
	{
		if (!Present.Contains(Entry.Key))
		{
			Gone.Add(Entry.Key);
		}
	}
	for (const int32 Id : Gone)
	{
		RemoveParticipant(Id);
	}
	++RosterVersion;
}

void FCollabSession::OnFingerprint(const FJsonObject& Message)
{
	if (!bSyncEdits || bResyncPending)
	{
		return;
	}

	FString HostHashText;
	if (!Message.TryGetStringField(TEXT("hash"), HostHashText))
	{
		return;
	}
	uint64 HostHash = 0;
	LexFromString(HostHash, *HostHashText);

	uint64 Hash = 0;
	int32 Count = 0;
	FCollabLevelSync::ComputeFingerprint(GetEditorWorld(), Hash, Count);

	if (Hash == HostHash)
	{
		MismatchStreak = 0;
		bDiverged = false;
	}
	else if (++MismatchStreak >= MismatchesBeforeWarning)
	{
		bDiverged = true;
	}
}

void FCollabSession::RequestResync()
{
	if (!CanResync())
	{
		return;
	}

	const TSharedRef<FJsonObject> Actors = MakeShared<FJsonObject>();
	for (const TPair<FString, uint32>& Entry : FCollabLevelSync::ComputeActorHashes(GetEditorWorld()))
	{
		Actors->SetNumberField(Entry.Key, Entry.Value);
	}

	const TSharedRef<FJsonObject> Request = CollabProtocol::MakeMessage(TEXT("resync_request"));
	Request->SetObjectField(TEXT("actors"), Actors);
	SendToHost(Request);
	bResyncPending = true;
	SetStatus(LOCTEXT("Resyncing", "Resynchronizing the level from the host..."), EStatusKind::Info);
}

// ---------------------------------------------------------------------------------------------------------------------
// Presence and edits

FCollabSession::FParticipant& FCollabSession::AddParticipant(int32 Id, const FString& Name, const FString& Level)
{
	FParticipant& Participant = Participants.Add(Id);
	Participant.Id = Id;
	Participant.Name = Name;
	Participant.Level = Level;
	Participant.LastHeard = FPlatformTime::Seconds();
	++RosterVersion;
	return Participant;
}

void FCollabSession::RemoveParticipant(int32 Id)
{
	if (FParticipant* Participant = Participants.Find(Id))
	{
		DestroyParticipantVisuals(*Participant);
		Participants.Remove(Id);
		RefreshHighlights();
	}
	if (FollowedId == Id)
	{
		FollowedId = INDEX_NONE;
	}
	++RosterVersion;
}

void FCollabSession::ApplyState(FParticipant& Participant, const FJsonObject& Message)
{
	const TSharedPtr<FJsonObject>* Camera = nullptr;
	if (Message.TryGetObjectField(TEXT("cam"), Camera))
	{
		FVector Location;
		FRotator Rotation;
		double Fov = Participant.Fov;
		if (CollabProtocol::ReadVector(**Camera, TEXT("loc"), Location) && CollabProtocol::ReadRotator(**Camera, TEXT("rot"), Rotation))
		{
			Participant.CamLocation = Location;
			Participant.CamRotation = Rotation;
			Participant.bHasCamera = true;
		}
		if ((*Camera)->TryGetNumberField(TEXT("fov"), Fov) && FMath::IsFinite(Fov))
		{
			Participant.Fov = FMath::Clamp(static_cast<float>(Fov), 5.f, 170.f);
		}
	}

	bool bHasSelection = false;
	TArray<FString> Selection = ReadStringArray(Message, TEXT("sel"), bHasSelection);
	if (bHasSelection && Selection != Participant.SelectionPaths)
	{
		Participant.SelectionPaths = MoveTemp(Selection);
		Participant.SelectedActors.Reset();
		Participant.Unresolved = 0;
		for (const FString& Path : Participant.SelectionPaths)
		{
			// Actors missing here (other level, unloaded World Partition cell...) are just counted
			AActor* Actor = Cast<AActor>(FSoftObjectPath(Path).ResolveObject());
			if (FCollabLevelSync::IsSyncedActor(Actor, GetEditorWorld()))
			{
				Participant.SelectedActors.Add(Actor);
			}
			else
			{
				++Participant.Unresolved;
			}
		}
		RefreshHighlights();
	}

	int32 Following = INDEX_NONE;
	if (Message.TryGetNumberField(TEXT("follow"), Following))
	{
		Participant.FollowingId = Following;
	}
	Message.TryGetBoolField(TEXT("div"), Participant.bDiverged);
	int32 Play = 0;
	if (Message.TryGetNumberField(TEXT("play"), Play))
	{
		const ECollabPlayMode PlayMode = static_cast<ECollabPlayMode>(FMath::Clamp(Play, 0, 2));
		if (PlayMode != Participant.PlayMode)
		{
			Participant.PlayMode = PlayMode;
			if (PlayMode == ECollabPlayMode::None)
			{
				// Their playtest is over: the ghost goes right away
				Participant.Avatar.Reset();
			}
			if (UTextRenderComponent* Label = Participant.Label.Get())
			{
				Label->SetText(MakeLabelText(Participant));
			}
		}
	}
	FString Level;
	if (Message.TryGetStringField(TEXT("level"), Level))
	{
		Participant.Level = Level;
	}

	UpdateParticipantVisuals(Participant);
}

void FCollabSession::ApplyEdit(const FJsonObject& Message, int32 AuthorId)
{
	const TArray<TSharedPtr<FJsonValue>>* Ops = nullptr;
	if (!Message.TryGetArrayField(TEXT("ops"), Ops))
	{
		return;
	}

	const FParticipant* Author = Participants.Find(AuthorId);
	const FString AuthorName = Author ? Author->Name : TEXT("the host");
	const FCollabLevelSync::FApplyResult Result = LevelSync.ApplyOps(*Ops, AuthorName);

	if (Result.Unsynced.Num() > 0)
	{
		EditWarning = FText::Format(LOCTEXT("Unsynced", "{0} made a change too big to synchronize ({1}). Resync or reload the level after the session."),
			FText::FromString(AuthorName), FText::FromString(FPaths::GetExtension(Result.Unsynced[0])));
	}
	if (Result.Unresolved > 0)
	{
		UE_LOG(LogCollab, Log, TEXT("%d change(s) from %s didn't match anything here."), Result.Unresolved, *AuthorName);
	}

	// Their edit may have moved what someone has selected
	for (TPair<int32, FParticipant>& Entry : Participants)
	{
		UpdateParticipantVisuals(Entry.Value);
	}
}

TSharedRef<FJsonObject> FCollabSession::MakeFullState(const FParticipant& Participant) const
{
	const TSharedRef<FJsonObject> State = CollabProtocol::MakeMessage(TEXT("state"));
	State->SetNumberField(TEXT("from"), Participant.Id);
	if (Participant.bHasCamera)
	{
		const TSharedRef<FJsonObject> Camera = MakeShared<FJsonObject>();
		Camera->SetArrayField(TEXT("loc"), CollabProtocol::ToJson(Participant.CamLocation));
		Camera->SetArrayField(TEXT("rot"), CollabProtocol::ToJson(Participant.CamRotation));
		Camera->SetNumberField(TEXT("fov"), Participant.Fov);
		State->SetObjectField(TEXT("cam"), Camera);
	}
	TArray<TSharedPtr<FJsonValue>> Selection;
	for (const FString& Path : Participant.SelectionPaths)
	{
		Selection.Add(MakeShared<FJsonValueString>(Path));
	}
	State->SetArrayField(TEXT("sel"), Selection);
	State->SetNumberField(TEXT("follow"), Participant.FollowingId);
	State->SetStringField(TEXT("level"), Participant.Level);
	State->SetNumberField(TEXT("play"), static_cast<int32>(Participant.PlayMode));
	return State;
}

void FCollabSession::ResetLocalSendState()
{
	bCameraSent = false;
	bSelectionSent = false;
	LastSentSelection.Reset();
	LastSentFollow = -2;
	bLastSentDiverged = false;
	bPlayModeSent = false;
	LastSentLevel.Reset();
	LastSendTime = 0.0;
	LastHeartbeatTime = 0.0;
	LastFingerprintTime = 0.0;
}

void FCollabSession::SendLocalState(double Now)
{
	if (Now - LastSendTime < SendInterval)
	{
		return;
	}
	LastSendTime = Now;

	const bool bHasRecipients = Phase == EPhase::Joined || Guests.ContainsByPredicate([](const FGuestLink& Link) { return Link.Id != INDEX_NONE; });

	UWorld* World = GetEditorWorld();
	TArray<AActor*> SelectedActors;
	if (GEditor)
	{
		GEditor->GetSelectedActors()->GetSelectedObjects<AActor>(SelectedActors);
	}
	// PIE actors, other people's cameras and other non-level actors never leave this editor
	SelectedActors.RemoveAll([World](const AActor* Actor) { return !FCollabLevelSync::IsSyncedActor(Actor, World); });

	// Level edits: always drained, sent only when someone listens
	LevelSync.PollSelectedActors(SelectedActors);
	const TArray<TSharedPtr<FJsonValue>> Ops = LevelSync.TakeOps();
	if (bHasRecipients && bSyncEdits && Ops.Num() > 0)
	{
		SendOps(TEXT("edit"), Ops, nullptr);
	}

	if (!bHasRecipients)
	{
		return;
	}

	// Presence: only what changed, plus a heartbeat every second
	const TSharedRef<FJsonObject> State = CollabProtocol::MakeMessage(TEXT("state"));
	State->SetNumberField(TEXT("from"), LocalId);
	bool bChanged = false;

	if (const FLevelEditorViewportClient* Client = GetActiveViewportClient())
	{
		const FVector Location = Client->GetViewLocation();
		const FRotator Rotation = Client->GetViewRotation();
		const float Fov = Client->ViewFOV;
		if (!bCameraSent || !Location.Equals(LastSentCamLocation, 0.5) || !Rotation.Equals(LastSentCamRotation, 0.1f) || !FMath::IsNearlyEqual(Fov, LastSentFov, 0.1f))
		{
			const TSharedRef<FJsonObject> Camera = MakeShared<FJsonObject>();
			Camera->SetArrayField(TEXT("loc"), CollabProtocol::ToJson(Location));
			Camera->SetArrayField(TEXT("rot"), CollabProtocol::ToJson(Rotation));
			Camera->SetNumberField(TEXT("fov"), Fov);
			State->SetObjectField(TEXT("cam"), Camera);
			LastSentCamLocation = Location;
			LastSentCamRotation = Rotation;
			LastSentFov = Fov;
			bCameraSent = bChanged = true;
		}
	}

	TArray<FString> Selection;
	for (const AActor* Actor : SelectedActors)
	{
		Selection.Add(Actor->GetPathName());
	}
	if (!bSelectionSent || Selection != LastSentSelection)
	{
		TArray<TSharedPtr<FJsonValue>> Values;
		for (const FString& Path : Selection)
		{
			Values.Add(MakeShared<FJsonValueString>(Path));
		}
		State->SetArrayField(TEXT("sel"), Values);
		LastSentSelection = MoveTemp(Selection);
		bSelectionSent = bChanged = true;
	}

	if (FollowedId != LastSentFollow)
	{
		State->SetNumberField(TEXT("follow"), FollowedId);
		LastSentFollow = FollowedId;
		bChanged = true;
	}
	if (bDiverged != bLastSentDiverged)
	{
		State->SetBoolField(TEXT("div"), bDiverged);
		bLastSentDiverged = bDiverged;
		bChanged = true;
	}
	const ECollabPlayMode PlayMode = GetLocalPlayMode();
	if (!bPlayModeSent || PlayMode != LastSentPlayMode)
	{
		State->SetNumberField(TEXT("play"), static_cast<int32>(PlayMode));
		LastSentPlayMode = PlayMode;
		bPlayModeSent = bChanged = true;
	}
	const FString Level = GetLocalLevelName();
	if (Level != LastSentLevel)
	{
		State->SetStringField(TEXT("level"), Level);
		LastSentLevel = Level;
		bChanged = true;
	}

	if (bChanged || Now - LastHeartbeatTime >= HeartbeatInterval)
	{
		LastHeartbeatTime = Now;
		Phase == EPhase::Hosting ? SendToGuests(State) : SendToHost(State);
	}
}

TArray<FCollabParticipantInfo> FCollabSession::GetParticipants() const
{
	TArray<FCollabParticipantInfo> Infos;
	const FString LocalLevel = GetLocalLevelName();
	for (const TPair<int32, FParticipant>& Entry : Participants)
	{
		const FParticipant& Participant = Entry.Value;
		FCollabParticipantInfo& Info = Infos.AddDefaulted_GetRef();
		Info.Id = Participant.Id;
		Info.Name = Participant.Name;
		Info.Color = GetParticipantColor(Participant.Id);
		Info.SelectionCount = Participant.SelectedActors.Num();
		Info.UnresolvedCount = Participant.Unresolved;
		Info.bIsHost = Participant.Id == 0;
		Info.bFollowsMe = Participant.FollowingId == LocalId;
		Info.bOnOtherLevel = !Participant.Level.IsEmpty() && Participant.Level != LocalLevel;
		Info.bDiverged = Participant.bDiverged;
		Info.bHasCamera = Participant.bHasCamera;
		Info.PlayMode = Participant.PlayMode;
	}
	Infos.Sort([](const FCollabParticipantInfo& A, const FCollabParticipantInfo& B) { return A.Id < B.Id; });
	return Infos;
}

void FCollabSession::Follow(int32 ParticipantId)
{
	if (const FParticipant* Participant = Participants.Find(ParticipantId); Participant && Participant->bHasCamera)
	{
		FollowedId = ParticipantId;
		for (TPair<int32, FParticipant>& Entry : Participants)
		{
			UpdateParticipantVisuals(Entry.Value);
		}
	}
}

void FCollabSession::StopFollowing()
{
	FollowedId = INDEX_NONE;
	for (TPair<int32, FParticipant>& Entry : Participants)
	{
		UpdateParticipantVisuals(Entry.Value);
	}
}

void FCollabSession::GoTo(int32 ParticipantId) const
{
	const FParticipant* Participant = Participants.Find(ParticipantId);
	FLevelEditorViewportClient* Client = GetActiveViewportClient();
	if (Participant && Participant->bHasCamera && Client)
	{
		Client->SetViewLocation(Participant->CamLocation);
		Client->SetViewRotation(Participant->CamRotation);
		Client->Invalidate();
	}
}

void FCollabSession::FollowTick(float DeltaTime)
{
	const FParticipant* Participant = Participants.Find(FollowedId);
	FLevelEditorViewportClient* Client = GetActiveViewportClient();
	if (!Participant || !Participant->bHasCamera || !Client)
	{
		return;
	}

	// Their view arrives at 10 Hz at most: ease toward it so the ride is smooth
	const float Alpha = FMath::Clamp(DeltaTime * GetDefault<UCollabSettings>()->FollowSmoothing, 0.f, 1.f);
	Client->SetViewLocation(FMath::Lerp(Client->GetViewLocation(), Participant->CamLocation, Alpha));
	Client->SetViewRotation(FQuat::Slerp(Client->GetViewRotation().Quaternion(), Participant->CamRotation.Quaternion(), Alpha).Rotator());
	Client->Invalidate();
}

// ---------------------------------------------------------------------------------------------------------------------
// Visuals

void FCollabSession::UpdateParticipantVisuals(FParticipant& Participant)
{
	UWorld* World = GetEditorWorld();
	if (!World)
	{
		return;
	}
	if (DrawnWorld.Get() != World)
	{
		for (TPair<int32, FParticipant>& Entry : Participants)
		{
			DestroyParticipantVisuals(Entry.Value);
		}
		DrawnWorld = World;
	}

	ULineBatchComponent* Batcher = World->GetLineBatcher(UWorld::ELineBatcherType::ForegroundPersistent);
	const uint32 BatchId = DrawBatchBase + static_cast<uint32>(Participant.Id);
	if (Batcher)
	{
		// Persistent lines tagged with this participant's batch id: cleared and redrawn on each update, no trails
		Batcher->ClearBatch(BatchId);
	}

	if (!Participant.bHasCamera)
	{
		return;
	}
	UpdateCameraActor(Participant, World);

	const bool bCameraDeleted = Participant.bCameraSpawned && !Participant.Camera.IsValid();
	if (!Batcher || bCameraDeleted || FollowedId == Participant.Id)
	{
		return;
	}

	// View frustum (16:9)
	const FLinearColor Color = GetParticipantColor(Participant.Id);
	const FQuat Rotation = Participant.CamRotation.Quaternion();
	const FVector Forward = Rotation.GetForwardVector();
	const FVector Right = Rotation.GetRightVector();
	const FVector Up = Rotation.GetUpVector();
	constexpr float Length = 150.f;
	const float HalfWidth = Length * FMath::Tan(FMath::DegreesToRadians(Participant.Fov * 0.5f));
	const float HalfHeight = HalfWidth * 9.f / 16.f;
	const FVector Center = Participant.CamLocation + Forward * Length;
	const FVector Corners[4] =
	{
		Center + Right * HalfWidth + Up * HalfHeight,
		Center - Right * HalfWidth + Up * HalfHeight,
		Center - Right * HalfWidth - Up * HalfHeight,
		Center + Right * HalfWidth - Up * HalfHeight,
	};

	TArray<FBatchedLine> Lines;
	for (int32 Index = 0; Index < 4; ++Index)
	{
		Lines.Emplace(Participant.CamLocation, Corners[Index], Color, -1.f, 2.f, SDPG_Foreground, BatchId);
		Lines.Emplace(Corners[Index], Corners[(Index + 1) % 4], Color, -1.f, 2.f, SDPG_Foreground, BatchId);
	}
	Batcher->DrawLines(Lines);
}

void FCollabSession::UpdateCameraActor(FParticipant& Participant, UWorld* World)
{
	ACameraActor* Camera = Participant.Camera.Get();
	if (!Camera && Participant.bCameraSpawned)
	{
		// Deleted by the user (Suppr): stays gone until Ctrl+Z or the next session
		return;
	}

	if (!Camera)
	{
		UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, CameraMeshPath);
		UMaterialInterface* BaseMaterial = LoadObject<UMaterialInterface>(nullptr, CameraMaterialPath);
		if (!Mesh || !BaseMaterial)
		{
			return;
		}

		// A real camera actor: selecting it shows Unreal's live preview inset.
		// Transient: never saved, never dirties the level. Transactional: the editor only deletes transactional actors.
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.ObjectFlags = RF_Transient | RF_Transactional;
		SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Camera = World->SpawnActor<ACameraActor>(SpawnParameters);
		if (!Camera)
		{
			return;
		}

		Camera->SetActorLabel(FString::Printf(TEXT("Camera of %s"), *Participant.Name), false);
		Camera->SetLockLocation(true);
		Camera->SetActorEnableCollision(false);
		// In case PIE ever duplicates it
		Camera->SetActorHiddenInGame(true);

		// Hide the default gizmo mesh; don't SetCameraMesh(nullptr): the engine crashes rendering a null mesh
		UCameraComponent* CameraComponent = Camera->GetCameraComponent();
		TArray<UCameraProxyMeshComponent*> DefaultMeshes;
		Camera->GetComponents(DefaultMeshes);
		for (UCameraProxyMeshComponent* DefaultMesh : DefaultMeshes)
		{
			DefaultMesh->SetVisibility(false);
		}

		UStaticMeshComponent* Body = NewObject<UStaticMeshComponent>(Camera, TEXT("ParticipantCameraBody"), RF_Transient);
		Body->SetupAttachment(CameraComponent);
		Body->SetRelativeTransform(CameraMeshOffset);
		Body->SetStaticMesh(Mesh);
		Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Body->SetCastShadow(false);

		UMaterialInstanceDynamic* Material = UMaterialInstanceDynamic::Create(BaseMaterial, Body);
		Material->SetVectorParameterValue(TEXT("Color"), GetParticipantColor(Participant.Id));
		for (int32 Index = 0; Index < Body->GetNumMaterials(); ++Index)
		{
			Body->SetMaterial(Index, Material);
		}
		Body->RegisterComponent();

		// The name is part of the scene (not a 2D overlay): visible in every viewport, hidden in game with its actor
		UTextRenderComponent* Label = NewObject<UTextRenderComponent>(Camera, TEXT("ParticipantName"), RF_Transient);
		Label->SetupAttachment(CameraComponent);
		Label->SetUsingAbsoluteLocation(true);
		Label->SetUsingAbsoluteRotation(true);
		Label->SetUsingAbsoluteScale(true);
		Label->SetText(MakeLabelText(Participant));
		Label->SetTextRenderColor(GetParticipantColor(Participant.Id).ToFColor(true));
		Label->SetHorizontalAlignment(EHTA_Center);
		Label->SetVerticalAlignment(EVRTA_TextBottom);
		Label->SetWorldSize(24.f);
		Label->SetCastShadow(false);
		Label->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Label->RegisterComponent();

		Participant.Camera = Camera;
		Participant.Label = Label;
		Participant.Material.Reset(Material);
		Participant.bCameraSpawned = true;
	}

	// Always driven by the network: an edit through the Details panel is overwritten on the next update
	Camera->SetActorTransform(FTransform(Participant.CamRotation, Participant.CamLocation));
	Camera->GetCameraComponent()->SetFieldOfView(Participant.Fov);
}

void FCollabSession::DestroyParticipantVisuals(FParticipant& Participant)
{
	if (ACameraActor* Camera = Participant.Camera.Get())
	{
		if (GEditor && Camera->IsSelected())
		{
			GEditor->SelectActor(Camera, false, true);
		}
		if (UWorld* World = Camera->GetWorld())
		{
			World->DestroyActor(Camera);
		}
	}
	Participant.Camera.Reset();
	Participant.Label.Reset();
	Participant.Material.Reset();
	Participant.bCameraSpawned = false;
	Participant.Avatar.Reset();

	if (UWorld* World = DrawnWorld.Get())
	{
		if (ULineBatchComponent* Batcher = World->GetLineBatcher(UWorld::ELineBatcherType::ForegroundPersistent))
		{
			Batcher->ClearBatch(DrawBatchBase + static_cast<uint32>(Participant.Id));
		}
	}
}

void FCollabSession::RefreshHighlights()
{
	// Editor-only overlay tint (same mechanism as the revision control overlay); not a property, never saved.
	// Several people on the same actor: the lowest id wins, the same for everyone.
	TMap<TWeakObjectPtr<UPrimitiveComponent>, FColor> Wanted;
	TArray<int32> Ids;
	Participants.GetKeys(Ids);
	Ids.Sort();
	for (const int32 Id : Ids)
	{
		FLinearColor Color = GetParticipantColor(Id);
		Color.A = SelectionOverlayOpacity;
		const FColor Overlay = Color.ToFColor(true);
		for (const TWeakObjectPtr<AActor>& WeakActor : Participants[Id].SelectedActors)
		{
			if (AActor* Actor = WeakActor.Get())
			{
				Actor->ForEachComponent<UPrimitiveComponent>(true, [&Wanted, &Overlay](UPrimitiveComponent* Component)
				{
					if (!Wanted.Contains(Component))
					{
						Wanted.Add(Component, Overlay);
					}
				});
			}
		}
	}

	// Only touch what changed: a big selection must not re-tint everything on every update
	for (auto It = AppliedHighlights.CreateIterator(); It; ++It)
	{
		if (!Wanted.Contains(It->Key))
		{
			if (UPrimitiveComponent* Component = It->Key.Get())
			{
				Component->RemoveOverlayColor();
				Component->MarkRenderStateDirty();
			}
			It.RemoveCurrent();
		}
	}
	for (const TPair<TWeakObjectPtr<UPrimitiveComponent>, FColor>& Entry : Wanted)
	{
		const FColor* Applied = AppliedHighlights.Find(Entry.Key);
		if (!Applied || *Applied != Entry.Value)
		{
			if (UPrimitiveComponent* Component = Entry.Key.Get())
			{
				Component->SetOverlayColor(Entry.Value);
				Component->MarkRenderStateDirty();
			}
			AppliedHighlights.Add(Entry.Key, Entry.Value);
		}
	}
}

void FCollabSession::ClearHighlights()
{
	for (const TPair<TWeakObjectPtr<UPrimitiveComponent>, FColor>& Entry : AppliedHighlights)
	{
		if (UPrimitiveComponent* Component = Entry.Key.Get())
		{
			Component->RemoveOverlayColor();
			Component->MarkRenderStateDirty();
		}
	}
	AppliedHighlights.Reset();
}

void FCollabSession::SendLocalAvatar(double Now)
{
	if (Now - LastAvatarSendTime < CollabAvatar::SendInterval || GetLocalPlayMode() != ECollabPlayMode::PlayInEditor)
	{
		return;
	}
	const bool bHasRecipients = Phase == EPhase::Joined || Guests.ContainsByPredicate([](const FGuestLink& Link) { return Link.Id != INDEX_NONE; });
	if (!bHasRecipients)
	{
		return;
	}
	LastAvatarSendTime = Now;

	const TSharedRef<FJsonObject> Avatar = CollabProtocol::MakeMessage(TEXT("avatar"));
	if (!CollabAvatar::CaptureLocal(*Avatar))
	{
		return;
	}
	Avatar->SetNumberField(TEXT("from"), LocalId);
	if (Phase == EPhase::Hosting)
	{
		SendToGuestsIfKeepingUp(Avatar);
	}
	else if (HostLink && HostLink->GetPendingBytes() <= MaxPendingForAvatar)
	{
		SendToHost(Avatar);
	}
}

void FCollabSession::ApplyAvatar(FParticipant& Participant, const FJsonObject& Message)
{
	if (Participant.PlayMode == ECollabPlayMode::None)
	{
		// A pose that crossed the "stopped playing" state: don't bring the ghost back
		return;
	}
	if (!Participant.Avatar)
	{
		Participant.Avatar = MakeShared<FCollabAvatar>();
	}
	// We play too: the ghost goes into our game, so both players see each other there (it moves worlds when PIE starts or stops)
	UWorld* World = GEditor && GEditor->PlayWorld ? GEditor->PlayWorld.Get() : GetEditorWorld();
	if (!Participant.Avatar->Apply(Message, World, Participant.Name, GetParticipantColor(Participant.Id), FPlatformTime::Seconds()))
	{
		UE_LOG(LogCollab, Verbose, TEXT("Ignored an invalid playtest pose from %s"), *Participant.Name);
	}
}

void FCollabSession::TickAvatars(float DeltaTime, double Now)
{
	// Names face whatever we're looking through: our game camera while playing, else the editor viewport
	bool bHasView = false;
	FVector ViewLocation = FVector::ZeroVector;
	const APlayerController* Player = GEditor && GEditor->PlayWorld ? GEditor->PlayWorld->GetFirstPlayerController() : nullptr;
	if (Player && Player->PlayerCameraManager)
	{
		ViewLocation = Player->PlayerCameraManager->GetCameraLocation();
		bHasView = true;
	}
	else if (const FLevelEditorViewportClient* Client = GetActiveViewportClient())
	{
		ViewLocation = Client->GetViewLocation();
		bHasView = true;
	}
	for (TPair<int32, FParticipant>& Entry : Participants)
	{
		TSharedPtr<FCollabAvatar>& Avatar = Entry.Value.Avatar;
		if (!Avatar)
		{
			continue;
		}
		if (Avatar->IsTimedOut(Now))
		{
			Avatar.Reset();
			continue;
		}
		Avatar->Tick(DeltaTime, bHasView ? &ViewLocation : nullptr);
	}
}

ECollabPlayMode FCollabSession::GetLocalPlayMode()
{
	if (!GEditor || (!GEditor->PlayWorld && !GEditor->IsPlaySessionInProgress()))
	{
		return ECollabPlayMode::None;
	}
	return GEditor->IsSimulateInEditorInProgress() ? ECollabPlayMode::Simulate : ECollabPlayMode::PlayInEditor;
}

FText FCollabSession::MakeLabelText(const FParticipant& Participant)
{
	switch (Participant.PlayMode)
	{
	case ECollabPlayMode::PlayInEditor:
		return FText::Format(LOCTEXT("LabelPlaying", "{0} (playing)"), FText::FromString(Participant.Name));
	case ECollabPlayMode::Simulate:
		return FText::Format(LOCTEXT("LabelSimulating", "{0} (simulating)"), FText::FromString(Participant.Name));
	default:
		return FText::FromString(Participant.Name);
	}
}

void FCollabSession::UpdateLabels()
{
	const FLevelEditorViewportClient* Client = GetActiveViewportClient();
	const bool bShowNames = GetDefault<UCollabSettings>()->bShowNames;

	for (const TPair<int32, FParticipant>& Entry : Participants)
	{
		const FParticipant& Participant = Entry.Value;
		UTextRenderComponent* Label = Participant.Label.Get();
		if (!Label)
		{
			continue;
		}

		Label->SetVisibility(bShowNames && FollowedId != Participant.Id);
		if (!Client)
		{
			continue;
		}

		// Roughly constant size on screen: grows with the distance to our view
		const FVector ViewLocation = Client->GetViewLocation();
		const double Distance = FVector::Dist(ViewLocation, Participant.CamLocation);
		const float Scale = FMath::Clamp(static_cast<float>(Distance / 800.0), 0.25f, 40.f);
		const FVector Location = Participant.CamLocation + FVector(0.f, 0.f, LabelHeight * Scale);
		Label->SetWorldLocationAndRotation(Location, (ViewLocation - Location).Rotation());
		Label->SetWorldScale3D(FVector(Scale));
	}
}

void FCollabSession::OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources)
{
	// Ghosts living in that world go with it
	for (TPair<int32, FParticipant>& Entry : Participants)
	{
		const TSharedPtr<FCollabAvatar>& Avatar = Entry.Value.Avatar;
		if (Avatar && (!Avatar->GetActor() || Avatar->GetActor()->GetWorld() == World))
		{
			Avatar->Forget();
			Entry.Value.Avatar.Reset();
		}
	}

	// The level is closing and takes its actors with it: forget ours, they're recreated in the next level
	if (World && World == DrawnWorld.Get())
	{
		for (TPair<int32, FParticipant>& Entry : Participants)
		{
			Entry.Value.Camera.Reset();
			Entry.Value.Label.Reset();
			Entry.Value.Material.Reset();
			Entry.Value.bCameraSpawned = false;
			Entry.Value.SelectedActors.Reset();
			Entry.Value.SelectionPaths.Reset();
		}
		AppliedHighlights.Reset();
		DrawnWorld.Reset();
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Helpers

UWorld* FCollabSession::GetEditorWorld()
{
	return FCollabLevelSync::GetEditorWorld();
}

FString FCollabSession::GetLocalLevelName()
{
	const UWorld* World = GetEditorWorld();
	return World ? World->GetOutermost()->GetName() : FString();
}

FLevelEditorViewportClient* FCollabSession::GetActiveViewportClient()
{
	if (GCurrentLevelEditingViewportClient && GCurrentLevelEditingViewportClient->IsPerspective())
	{
		return GCurrentLevelEditingViewportClient;
	}
	if (GEditor)
	{
		for (FLevelEditorViewportClient* Client : GEditor->GetLevelViewportClients())
		{
			if (Client && Client->IsPerspective())
			{
				return Client;
			}
		}
	}
	return nullptr;
}

FString FCollabSession::GetLocalIp()
{
	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	TArray<TSharedPtr<FInternetAddr>> Addresses;
	FString Fallback;
	if (SocketSubsystem->GetLocalAdapterAddresses(Addresses))
	{
		for (const TSharedPtr<FInternetAddr>& Address : Addresses)
		{
			if (!Address.IsValid() || Address->GetProtocolType() != FNetworkProtocolTypes::IPv4)
			{
				continue;
			}
			const FString Ip = Address->ToString(false);
			if (Ip.StartsWith(TEXT("127.")) || Ip.StartsWith(TEXT("169.254.")))
			{
				continue;
			}
			// Prefer the usual LAN ranges over Docker bridges and the like
			if (Ip.StartsWith(TEXT("192.168.")) || Ip.StartsWith(TEXT("10.")))
			{
				return Ip;
			}
			if (Fallback.IsEmpty())
			{
				Fallback = Ip;
			}
		}
	}
	if (!Fallback.IsEmpty())
	{
		return Fallback;
	}
	bool bCanBindAll = false;
	return SocketSubsystem->GetLocalHostAddr(*GLog, bCanBindAll)->ToString(false);
}

#undef LOCTEXT_NAMESPACE
