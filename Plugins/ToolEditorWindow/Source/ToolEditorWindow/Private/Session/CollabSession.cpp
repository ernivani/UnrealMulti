#include "Session/CollabSession.h"

#include "Components/TextRenderComponent.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/Selection.h"
#include "Engine/World.h"
#include "Framework/Notifications/NotificationManager.h"
#include "LevelEditorViewport.h"
#include "Misc/Paths.h"
#include "Protocol/CollabConnection.h"
#include "Protocol/CollabProtocol.h"
#include "Session/CollabAvatar.h"
#include "Session/CollabViewport.h"
#include "SocketSubsystem.h"
#include "Styling/StyleColors.h"
#include "Widgets/Notifications/SNotificationList.h"

DEFINE_LOG_CATEGORY_STATIC(LogCollab, Log, All);

#define LOCTEXT_NAMESPACE "CollabSession"

namespace
{
	constexpr double SendInterval = 0.1;
	constexpr double HeartbeatInterval = 1.0;
	constexpr double PeerTimeout = 6.0;
	constexpr double HandshakeTimeout = 5.0;
	constexpr double RelayHandshakeTimeout = 12.0;
	constexpr double BusDiscoveryTimeout = 8.0;
	constexpr double BusHelloInterval = 1.0;
	constexpr double FingerprintInterval = 3.0;
	constexpr double RetireGracePeriod = 2.0;
	constexpr double ReconnectWindow = 30.0;
	constexpr double ReconnectInterval = 2.0;
	constexpr double RelayRecoveryWindow = 120.0;
	constexpr double RelayRetryInterval = 5.0;
	constexpr double EditHoldDuration = 1.5;
	constexpr int32 MaxQueuedOpsPerLevel = 50000;
	constexpr double WorldSendInterval = 0.2;
	constexpr double WorldFullInterval = 3.0;

	FString GetOpPackage(const FJsonObject& Op)
	{
		FString Path;
		if (!Op.TryGetStringField(TEXT("level"), Path))
		{
			Op.TryGetStringField(TEXT("path"), Path);
		}
		return FSoftObjectPath(Path).GetLongPackageName();
	}

	TSet<FString> GetOpenLevelPackages(const UWorld* World)
	{
		TSet<FString> Packages;
		if (World)
		{
			for (const ULevel* Level : World->GetLevels())
			{
				if (Level)
				{
					Packages.Add(Level->GetOutermost()->GetName());
				}
			}
		}
		return Packages;
	}
	constexpr int32 MismatchesBeforeWarning = 2;
	constexpr int32 OpsChunkBytes = 2 * 1024 * 1024;

	FText Num(int32 Value)
	{
		return FText::AsNumber(Value, &FNumberFormattingOptions::DefaultNoGrouping());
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

	TSharedRef<FJsonObject> MakeCameraJson(const FVector& Location, const FRotator& Rotation, float Fov)
	{
		const TSharedRef<FJsonObject> Camera = MakeShared<FJsonObject>();
		Camera->SetArrayField(TEXT("loc"), CollabProtocol::ToJson(Location));
		Camera->SetArrayField(TEXT("rot"), CollabProtocol::ToJson(Rotation));
		Camera->SetNumberField(TEXT("fov"), Fov);
		return Camera;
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

bool FCollabSession::Host()
{
	Leave();

	const UCollabSettings* Settings = GetDefault<UCollabSettings>();
	LocalName = Settings->GetEffectiveName();
	Transport = Settings->Transport;
	bSyncEdits = Settings->bSyncLevelEdits;
	SessionCode = CollabProtocol::GenerateSessionCode();

	FText Error;
	FText Status;
	switch (Transport)
	{
	case ECollabTransport::MessageBus:
		BusHub = FCollabBusHub::Open(SessionCode, Error);
		Status = LOCTEXT("HostingBus", "Session open on the Message Bus. Waiting for guests on the local network...");
		break;

	case ECollabTransport::Relay:
	{
		FString RelayAddress;
		uint16 RelayPort = 0;
		if (!CollabProtocol::ParseEndpoint(Settings->RelayServer, RelayAddress, RelayPort))
		{
			Error = FText::Format(LOCTEXT("BadRelay", "Invalid relay server \"{0}\" in Editor Preferences > Plugins > Collab Presence: expected name:port or IPv4:port."), FText::FromString(Settings->RelayServer));
			break;
		}
		RelayHost = FCollabRelayHost::Connect(RelayAddress, RelayPort, SessionCode, Error);
		HostAddress = RelayAddress;
		HostPort = RelayPort;
		Status = LOCTEXT("RelayConnecting", "Connecting to the relay...");
		break;
	}

	case ECollabTransport::Direct:
		Listener = FCollabTcpListener::Listen(Settings->DefaultPort, Error);
		HostAddress = GetLocalIp();
		HostPort = Settings->DefaultPort;
		Status = LOCTEXT("HostingTcp", "Session open. Waiting for guests...");
		break;
	}

	if (!BusHub && !RelayHost && !Listener)
	{
		SetStatus(Error, EStatusKind::Error);
		return false;
	}

	LocalId = 0;
	NextGuestId = 1;
	Phase = EPhase::Hosting;
	PhaseStartTime = FPlatformTime::Seconds();
	ResetLocalSendState();
	LevelSync.SetCapturing(bSyncEdits);
	++RosterVersion;
	SetStatus(Status, EStatusKind::Info);
	return true;
}

bool FCollabSession::Join(const FString& InviteLink)
{
	Leave();
	return StartJoin(InviteLink);
}

bool FCollabSession::StartJoin(const FString& InviteLink)
{
	CollabProtocol::FInviteLink Link;
	FText Error;
	if (!CollabProtocol::ParseInviteLink(InviteLink, Link, Error))
	{
		SetStatus(Error, EStatusKind::Error);
		return false;
	}

	LocalName = GetDefault<UCollabSettings>()->GetEffectiveName();
	SessionCode = Link.Code;
	Transport = Link.Transport;
	LastInviteLink = InviteLink;

	if (Transport == ECollabTransport::MessageBus)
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
		if (Transport == ECollabTransport::Relay)
		{
			const TSharedRef<FJsonObject> RelayJoin = CollabProtocol::MakeMessage(TEXT("relay_join"));
			RelayJoin->SetStringField(TEXT("code"), SessionCode);
			HostLink->SendMessage(RelayJoin);
		}
		const FText Connecting = Transport == ECollabTransport::Relay
			? LOCTEXT("ConnectingRelay", "Connecting through the relay {0}...")
			: LOCTEXT("Connecting", "Connecting to {0}...");
		SetStatus(FText::Format(Connecting, FText::FromString(HostLink->Describe())), EStatusKind::Info);
	}

	Phase = EPhase::Joining;
	PhaseStartTime = FPlatformTime::Seconds();
	LastHelloTime = 0.0;
	bHelloSent = false;
	return true;
}

void FCollabSession::Leave(const FText& Reason, EStatusKind ReasonKind)
{
	if (Reason.IsEmpty() && bReconnecting)
	{
		bReconnecting = false;
		SetStatus(LOCTEXT("StatusIdle", "Not in a session."), EStatusKind::Info);
	}
	if (Phase == EPhase::Idle)
	{
		if (!Reason.IsEmpty())
		{
			SetStatus(Reason, ReasonKind);
		}
		return;
	}

	if (IsInSession())
	{
		const TSharedRef<FJsonObject> Bye = CollabProtocol::MakeMessage(TEXT("bye"));
		Bye->SetNumberField(TEXT("from"), LocalId);
		SendToEveryone(Bye);
	}

	EnterIdle();
	if (Reason.IsEmpty())
	{
		SetStatus(LOCTEXT("StatusIdle", "Not in a session."), EStatusKind::Info);
	}
	else
	{
		SetStatus(Reason, ReasonKind);
	}
}

FString FCollabSession::GetInviteLink() const
{
	if (Phase != EPhase::Hosting || (Transport == ECollabTransport::Relay && !bRelayOpen))
	{
		return FString();
	}
	CollabProtocol::FInviteLink Link;
	Link.Transport = Transport;
	Link.Address = HostAddress;
	Link.Port = static_cast<uint16>(HostPort);
	Link.Code = SessionCode;
	return CollabProtocol::MakeInviteLink(Link);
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

FLinearColor FCollabSession::GetParticipantColor(int32 ParticipantId)
{
	const FSlateColor* Palette[] =
	{
		&FStyleColors::AccentBlue, &FStyleColors::AccentGreen, &FStyleColors::AccentPurple, &FStyleColors::AccentPink,
		&FStyleColors::AccentYellow, &FStyleColors::AccentRed, &FStyleColors::AccentBrown, &FStyleColors::AccentWhite,
	};
	return Palette[FMath::Abs(ParticipantId) % UE_ARRAY_COUNT(Palette)]->GetSpecifiedColor();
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

void FCollabSession::Tick(float DeltaTime)
{
	const double Now = FPlatformTime::Seconds();

	if (BusHub)
	{
		BusHub->Pump();
	}
	PumpRetired(Now);

	switch (Phase)
	{
	case EPhase::Hosting:	TickHost(Now); break;
	case EPhase::Joining:	TickJoining(Now); break;
	case EPhase::Joined:	TickJoined(Now); break;
	case EPhase::Idle:
		if (bReconnecting)
		{
			TickReconnect(Now);
		}
		return;
	}

	TickPings(Now);
	if (IsInSession())
	{
		const FString Level = GetLocalLevelName();
		if (Level != ShownLevel)
		{
			ShownLevel = Level;
			OnLocalLevelChanged();
		}
		const bool bOnHostLevel = Phase == EPhase::Joined && IsOnHostLevel();
		if (bOnHostLevel && !bWasOnHostLevel && CanResync())
		{
			RequestResync();
		}
		bWasOnHostLevel = bOnHostLevel;
		SendLocalState(Now);
		SendLocalAvatar(Now);
		PlayWorldSync.SetLocalId(LocalId);
		SendLocalWorld(Now);
		PlayWorldSync.Tick(DeltaTime);
		TickAvatars(DeltaTime, Now);
		FollowTick(DeltaTime);
		UpdateLabels();
	}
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

void FCollabSession::EnterIdle()
{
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
	HeldActors.Reset();
	LocalEditTimes.Reset();
	Pings.Reset();
	RedrawPings();
	ShownLevel.Reset();
	bWasOnHostLevel = false;
	QueuedEdits.Reset();
	PlayWorldSync.Reset();
	bWasPlaying = false;
	bRelayRecovering = false;
	bJoinResync = false;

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

bool FCollabSession::HasRecipients() const
{
	return Phase == EPhase::Joined || Guests.ContainsByPredicate([](const FGuestLink& Link) { return Link.Id != INDEX_NONE; });
}

bool FCollabSession::IsOnMyLevel(const FParticipant& Participant) const
{
	return Participant.Level.IsEmpty() || Participant.Level == GetLocalLevelName();
}

bool FCollabSession::IsOnHostLevel() const
{
	const FParticipant* HostParticipant = Participants.Find(0);
	return !HostParticipant || HostParticipant->Level.IsEmpty() || HostParticipant->Level == GetLocalLevelName();
}

void FCollabSession::TickHost(double Now)
{
	if (Listener)
	{
		while (TUniquePtr<FCollabConnection> Connection = Listener->Accept())
		{
			UE_LOG(LogCollab, Log, TEXT("Incoming connection from %s"), *Connection->Describe());
			AddGuestLink(MoveTemp(Connection), Now);
		}
	}
	if (RelayHost)
	{
		TickRelay(Now);
		if (Phase != EPhase::Hosting)
		{
			return;
		}
	}
	else if (bRelayRecovering)
	{
		RetryRelay(Now);
	}
	if (BusHub)
	{
		for (const FMessageAddress& Sender : BusHub->TakeNewSenders())
		{
			AddGuestLink(MakeUnique<FCollabBusConnection>(BusHub.ToSharedRef(), Sender), Now);
		}
	}

	for (int32 Index = Guests.Num() - 1; Index >= 0; --Index)
	{
		TArray<FString> Messages;
		const bool bAlive = Guests[Index].Connection->Update(Messages);
		if (!Messages.IsEmpty())
		{
			Guests[Index].LastHeard = Now;
		}

		const FCollabConnection* Connection = Guests[Index].Connection.Get();
		const auto IsStillThere = [this, Index, Connection]() { return Guests.IsValidIndex(Index) && Guests[Index].Connection.Get() == Connection; };
		for (const FString& Json : Messages)
		{
			HandleGuestMessage(Index, Json);
			if (!IsStillThere())
			{
				break;
			}
		}
		if (!IsStillThere())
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

	SendFingerprint(Now);
}

void FCollabSession::TickRelay(double Now)
{
	TArray<TUniquePtr<FCollabConnection>> Arrivals;
	switch (RelayHost->Update(Now, Arrivals))
	{
	case FCollabRelayHost::EState::Failed:
		if (!bRelayOpen && !bRelayRecovering)
		{
			Leave(RelayHost->GetError(), EStatusKind::Error);
			return;
		}
		if (!bRelayRecovering)
		{
			bRelayRecovering = true;
			RelayRetryDeadline = Now + RelayRecoveryWindow;
			SetStatus(FText::Format(LOCTEXT("RelayLostRetrying", "{0} Reconnecting to the relay, guests already here stay connected..."), RelayHost->GetError()), EStatusKind::Warning);
		}
		RelayHost.Reset();
		bRelayOpen = false;
		RelayRetryAt = Now + RelayRetryInterval;
		break;

	case FCollabRelayHost::EState::Open:
		if (!bRelayOpen)
		{
			bRelayOpen = true;
			SetStatus(bRelayRecovering
				? LOCTEXT("RelayBack", "Back on the relay: the same link works again.")
				: LOCTEXT("HostingRelay", "Session open over the internet. Copy the link and send it."), EStatusKind::Ok);
			bRelayRecovering = false;
		}
		break;

	case FCollabRelayHost::EState::Registering:
		break;
	}

	for (TUniquePtr<FCollabConnection>& Connection : Arrivals)
	{
		AddGuestLink(MoveTemp(Connection), Now);
	}
}

void FCollabSession::RetryRelay(double Now)
{
	if (Now > RelayRetryDeadline)
	{
		bRelayRecovering = false;
		SetStatus(LOCTEXT("RelayGivenUp", "Couldn't get back to the relay. Guests already here stay connected, new ones can't join: host again for a new link."), EStatusKind::Warning);
		return;
	}
	if (Now < RelayRetryAt)
	{
		return;
	}
	RelayRetryAt = Now + RelayRetryInterval;
	FText Error;
	RelayHost = FCollabRelayHost::Connect(HostAddress, static_cast<uint16>(HostPort), SessionCode, Error);
}

void FCollabSession::AddGuestLink(TUniquePtr<FCollabConnection> Connection, double Now)
{
	FGuestLink& Link = Guests.AddDefaulted_GetRef();
	Link.Connection = MoveTemp(Connection);
	Link.OpenedAt = Now;
	Link.LastHeard = Now;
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
			SendToGuest(Link, MakeWelcome(Link.Id));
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

		Retire(MoveTemp(Link.Connection));
		Guests.RemoveAt(LinkIndex);
		return;
	}

	FParticipant* Participant = Link.Id != INDEX_NONE ? Participants.Find(Link.Id) : nullptr;
	if (!Participant)
	{
		return;
	}
	const int32 GuestId = Link.Id;
	Participant->LastHeard = FPlatformTime::Seconds();
	Message->SetNumberField(TEXT("from"), GuestId);

	if (Type == TEXT("state"))
	{
		ApplyState(*Participant, *Message);
		SendToGuests(Message.ToSharedRef(), GuestId);
	}
	else if (Type == TEXT("avatar"))
	{
		ApplyAvatar(*Participant, *Message);
		SendToGuests(Message.ToSharedRef(), GuestId, true);
	}
	else if (Type == TEXT("edit") && bSyncEdits)
	{
		ApplyEdit(*Message, GuestId);
		SendToGuests(Message.ToSharedRef(), GuestId);
	}
	else if (Type == TEXT("ping"))
	{
		FVector Location;
		if (CollabProtocol::ReadVector(*Message, TEXT("loc"), Location))
		{
			ShowPing(GuestId, Location, true);
			SendToGuests(Message.ToSharedRef(), GuestId);
		}
	}
	else if (Type == TEXT("world"))
	{
		if (IsOnMyLevel(*Participant))
		{
			PlayWorldSync.ApplyRemote(GuestId, Participant->Name, *Message);
		}
		SendToGuests(Message.ToSharedRef(), GuestId);
	}
	else if (Type == TEXT("resync_request") && bSyncEdits)
	{
		AnswerResyncRequest(Link, *Message);
	}
	else if (Type == TEXT("bye"))
	{
		DropGuest(LinkIndex, FText::GetEmpty());
	}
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
	SendToGuest(Link, MakeWelcome(Link.Id));

	ResetLocalSendState();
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

void FCollabSession::RejectGuest(FGuestLink& Link, const TCHAR* Kind, const FString& Reason)
{
	const TSharedRef<FJsonObject> Reject = CollabProtocol::MakeMessage(TEXT("reject"));
	Reject->SetStringField(TEXT("kind"), Kind);
	Reject->SetStringField(TEXT("reason"), Reason);
	SendToGuest(Link, Reject);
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

	const FText Status = Reason.IsEmpty()
		? FText::Format(LOCTEXT("GuestLeft", "{0} left the session."), Who)
		: FText::Format(LOCTEXT("GuestLost", "{0} disconnected ({1})."), Who, Reason);
	SetStatus(Status, EStatusKind::Warning);
}

void FCollabSession::AnswerResyncRequest(FGuestLink& Link, const FJsonObject& Request)
{
	const TSharedPtr<FJsonObject>* Actors = nullptr;
	if (!Request.TryGetObjectField(TEXT("actors"), Actors))
	{
		return;
	}

	TMap<FString, uint32> GuestHashes;
	for (const auto& Entry : (*Actors)->Values)
	{
		double Hash = 0.0;
		if (Entry.Value.IsValid() && Entry.Value->TryGetNumber(Hash))
		{
			GuestHashes.Add(FString(*Entry.Key), static_cast<uint32>(Hash));
		}
	}

	const TArray<TSharedPtr<FJsonValue>> Ops = LevelSync.BuildResyncOps(GetEditorWorld(), GuestHashes);
	SendOps(TEXT("resync"), Ops, &Link);

	const TSharedRef<FJsonObject> Done = CollabProtocol::MakeMessage(TEXT("resync_done"));
	Done->SetNumberField(TEXT("count"), Ops.Num());
	SendToGuest(Link, Done);
	UE_LOG(LogCollab, Log, TEXT("Resynchronized guest %d: %d changes"), Link.Id, Ops.Num());
}

void FCollabSession::SendFingerprint(double Now)
{
	if (!bSyncEdits || Participants.IsEmpty() || Now - LastFingerprintTime < FingerprintInterval)
	{
		return;
	}
	LastFingerprintTime = Now;

	uint64 Hash = 0;
	int32 Count = 0;
	FCollabLevelSync::ComputeFingerprint(GetEditorWorld(), Hash, Count);
	const TSharedRef<FJsonObject> Fingerprint = CollabProtocol::MakeMessage(TEXT("fp"));
	Fingerprint->SetStringField(TEXT("hash"), LexToString(Hash));
	Fingerprint->SetNumberField(TEXT("count"), Count);
	SendToGuests(Fingerprint);
}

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

TSharedRef<FJsonObject> FCollabSession::MakeWelcome(int32 GuestId) const
{
	const TSharedRef<FJsonObject> Welcome = MakeRoster();
	Welcome->SetStringField(TEXT("type"), TEXT("welcome"));
	Welcome->SetNumberField(TEXT("version"), CollabProtocol::Version);
	Welcome->SetNumberField(TEXT("id"), GuestId);
	Welcome->SetBoolField(TEXT("edits"), bSyncEdits);
	return Welcome;
}

void FCollabSession::TickJoining(double Now)
{
	double Timeout = HandshakeTimeout;
	FText TimeoutReason = LOCTEXT("ConnectTimeout", "The host didn't answer within 5 s (wrong address, session closed or firewall?).");
	if (Transport == ECollabTransport::MessageBus)
	{
		Timeout = BusDiscoveryTimeout;
		TimeoutReason = FText::Format(LOCTEXT("BusNotFound", "No session {0} found on the local network (wrong code, session closed, or another network?)."), FText::FromString(SessionCode));
	}
	else if (Transport == ECollabTransport::Relay)
	{
		Timeout = RelayHandshakeTimeout;
		TimeoutReason = LOCTEXT("RelayJoinTimeout", "The host didn't answer through the relay (session closed, or the host lost its connection?).");
	}

	if (Now - PhaseStartTime > Timeout)
	{
		Leave(TimeoutReason, EStatusKind::Error);
		return;
	}

	if (Transport == ECollabTransport::MessageBus && !HostLink)
	{
		LookForBusHost(Now);
		return;
	}
	if (!HostLink)
	{
		return;
	}

	TArray<FString> Messages;
	const bool bAlive = HostLink->Update(Messages);
	if (!HandleHostMessages(Messages))
	{
		return;
	}

	if (!bAlive)
	{
		const FText Unreachable = Transport == ECollabTransport::Relay
			? LOCTEXT("RelayRefusedConnect", "Could not reach the relay {0} (server down, or no internet?).")
			: LOCTEXT("Refused", "Could not reach {0}: connection refused (session closed, wrong port or firewall?).");
		Leave(FText::Format(Unreachable, FText::FromString(HostLink->Describe())), EStatusKind::Error);
		return;
	}

	if (Phase == EPhase::Joining && HostLink->IsReady() && !bHelloSent)
	{
		bHelloSent = true;
		SetStatus(LOCTEXT("CheckingCode", "Connected, checking the session code..."), EStatusKind::Info);
		HostLink->SendMessage(MakeHello(SessionCode, LocalName, GetLocalLevelName()));
	}
}

void FCollabSession::LookForBusHost(double Now)
{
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
		HandleHostMessages(Messages);
		return;
	}

	if (Now - LastHelloTime >= BusHelloInterval)
	{
		LastHelloTime = Now;
		BusHub->Publish(CollabProtocol::ToJsonString(MakeHello(SessionCode, LocalName, GetLocalLevelName())));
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
	if (!HandleHostMessages(Messages))
	{
		return;
	}

	if (!bAlive)
	{
		LoseHostConnection(LOCTEXT("HostGone", "The connection to the host was closed."));
	}
	else if (Now - HostLastHeard > PeerTimeout)
	{
		LoseHostConnection(LOCTEXT("HostTimeout", "No news from the host for 6 s."));
	}
}

void FCollabSession::LoseHostConnection(const FText& Reason)
{
	Leave(Reason, EStatusKind::Error);
	if (LastInviteLink.IsEmpty())
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	bReconnecting = true;
	ReconnectDeadline = Now + ReconnectWindow;
	NextReconnectAttempt = Now + 1.0;
	SetStatus(FText::Format(LOCTEXT("Reconnecting", "{0} Reconnecting..."), Reason), EStatusKind::Warning);
}

void FCollabSession::TickReconnect(double Now)
{
	if (Now > ReconnectDeadline)
	{
		bReconnecting = false;
		SetStatus(LOCTEXT("ReconnectFailed", "Couldn't reconnect to the session. Paste the link again to rejoin."), EStatusKind::Error);
		return;
	}
	if (Now < NextReconnectAttempt)
	{
		return;
	}
	NextReconnectAttempt = Now + ReconnectInterval;
	if (StartJoin(LastInviteLink))
	{
		const int32 SecondsLeft = FMath::CeilToInt(ReconnectDeadline - Now);
		SetStatus(FText::Format(LOCTEXT("ReconnectingLeft", "Connection lost. Reconnecting ({0} s left)..."), SecondsLeft), EStatusKind::Warning);
	}
}

FString FCollabSession::GetHostName() const
{
	const FParticipant* HostParticipant = Participants.Find(0);
	return HostParticipant ? HostParticipant->Name : FString();
}

bool FCollabSession::HandleHostMessages(const TArray<FString>& Messages)
{
	for (const FString& Json : Messages)
	{
		HandleHostMessage(Json);
		if (Phase == EPhase::Idle)
		{
			return false;
		}
	}
	return true;
}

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
		OnWelcome(*Message);
		return;
	}
	if (Type == TEXT("reject"))
	{
		FString Reason;
		FString Source;
		Message->TryGetStringField(TEXT("reason"), Reason);
		Message->TryGetStringField(TEXT("source"), Source);
		const FText Refused = Source == TEXT("relay")
			? LOCTEXT("RejectedByRelay", "The relay says: {0}.")
			: LOCTEXT("Rejected", "Refused by the host: {0}.");
		Leave(FText::Format(Refused, FText::FromString(Reason)), EStatusKind::Error);
		return;
	}
	if (Phase != EPhase::Joined)
	{
		return;
	}

	int32 From = INDEX_NONE;
	Message->TryGetNumberField(TEXT("from"), From);
	FParticipant* Sender = From != LocalId ? Participants.Find(From) : nullptr;

	if (Type == TEXT("roster"))
	{
		ApplyRoster(*Message);
	}
	else if (Type == TEXT("state") && Sender)
	{
		Sender->LastHeard = FPlatformTime::Seconds();
		ApplyState(*Sender, *Message);
	}
	else if (Type == TEXT("avatar") && Sender)
	{
		Sender->LastHeard = FPlatformTime::Seconds();
		ApplyAvatar(*Sender, *Message);
	}
	else if (Type == TEXT("edit") && Sender && bSyncEdits)
	{
		ApplyEdit(*Message, From);
	}
	else if (Type == TEXT("world") && Sender)
	{
		if (IsOnMyLevel(*Sender))
		{
			PlayWorldSync.ApplyRemote(From, Sender->Name, *Message);
		}
	}
	else if (Type == TEXT("ping") && Sender)
	{
		FVector Location;
		if (CollabProtocol::ReadVector(*Message, TEXT("loc"), Location))
		{
			ShowPing(From, Location, true);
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
		const FText HostName = FText::FromString(GetHostName());
		if (!bJoinResync)
		{
			SetStatus(FText::Format(LOCTEXT("Resynced", "Level resynchronized from the host ({0} changes)."), Num(Count)), EStatusKind::Ok);
		}
		else if (Count == 0)
		{
			SetStatus(FText::Format(LOCTEXT("Joined", "Connected to {0}'s session."), HostName), EStatusKind::Ok);
		}
		else
		{
			SetStatus(FText::Format(LOCTEXT("JoinedResynced", "Connected to {0}'s session. {1} actors updated to match the host's level."), HostName, Num(Count)), EStatusKind::Ok);
		}
		bJoinResync = false;
	}
	else if (Type == TEXT("bye") && From == 0)
	{
		Leave(LOCTEXT("HostClosed", "The host closed the session."), EStatusKind::Warning);
	}
}

void FCollabSession::OnWelcome(const FJsonObject& Message)
{
	if (Phase != EPhase::Joining)
	{
		return;
	}

	int32 Version = 0;
	int32 Id = INDEX_NONE;
	Message.TryGetNumberField(TEXT("version"), Version);
	Message.TryGetNumberField(TEXT("id"), Id);
	if (Version != CollabProtocol::Version || Id <= 0)
	{
		Leave(FText::Format(LOCTEXT("VersionMismatch", "The host runs Collab Presence protocol {0}, you run {1}. Update the plugin on both sides."), Num(Version), Num(CollabProtocol::Version)), EStatusKind::Error);
		return;
	}

	LocalId = Id;
	bSyncEdits = true;
	Message.TryGetBoolField(TEXT("edits"), bSyncEdits);
	Phase = EPhase::Joined;
	HostLastHeard = FPlatformTime::Seconds();
	ResetLocalSendState();
	ApplyRoster(Message);

	LevelSync.SetCapturing(bSyncEdits);
	if (bSyncEdits)
	{
		LevelSync.LockSaving(GetEditorWorld());
	}

	bReconnecting = false;
	SetStatus(FText::Format(LOCTEXT("Joined", "Connected to {0}'s session."), FText::FromString(GetHostName())), EStatusKind::Ok);

	bWasOnHostLevel = IsOnHostLevel();
	if (CanResync())
	{
		RequestResync();
		bJoinResync = true;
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
	if (!IsOnHostLevel())
	{
		MismatchStreak = 0;
		bDiverged = false;
		return;
	}

	FString HostHashText;
	if (!bSyncEdits || bResyncPending || !Message.TryGetStringField(TEXT("hash"), HostHashText))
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

void FCollabSession::SendToHost(const TSharedRef<FJsonObject>& Message)
{
	if (HostLink)
	{
		HostLink->SendMessage(Message);
	}
}

void FCollabSession::SendToGuest(FGuestLink& Link, const TSharedRef<FJsonObject>& Message)
{
	Link.Connection->SendMessage(Message);
}

void FCollabSession::SendToGuests(const TSharedRef<FJsonObject>& Message, int32 ExceptId, bool bSkipSlowLinks)
{
	FString Json;
	for (FGuestLink& Link : Guests)
	{
		if (Link.Id == INDEX_NONE || Link.Id == ExceptId || (bSkipSlowLinks && Link.Connection->GetPendingBytes() > CollabAvatar::MaxPendingBytes))
		{
			continue;
		}
		if (Json.IsEmpty())
		{
			Json = CollabProtocol::ToJsonString(Message);
		}
		Link.Connection->Send(Json);
	}
}

void FCollabSession::SendToEveryone(const TSharedRef<FJsonObject>& Message, bool bSkipSlowLinks)
{
	if (Phase == EPhase::Hosting)
	{
		SendToGuests(Message, INDEX_NONE, bSkipSlowLinks);
	}
	else if (HostLink && (!bSkipSlowLinks || HostLink->GetPendingBytes() <= CollabAvatar::MaxPendingBytes))
	{
		HostLink->SendMessage(Message);
	}
}

void FCollabSession::SendOps(const TCHAR* Type, const TArray<TSharedPtr<FJsonValue>>& Ops, FGuestLink* OnlyTo)
{
	int32 Start = 0;
	while (Start < Ops.Num())
	{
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
		else
		{
			SendToEveryone(Message);
		}
		Start = End;
	}
}

void FCollabSession::Retire(TUniquePtr<FCollabConnection> Connection)
{
	if (Connection)
	{
		Connection->BeginClose();
		Retired.Emplace(MoveTemp(Connection), FPlatformTime::Seconds() + RetireGracePeriod);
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

void FCollabSession::ResetLocalSendState()
{
	LastSendTime = 0.0;
	LastHeartbeatTime = 0.0;
	LastFingerprintTime = 0.0;
	bCameraSent = false;
	bSelectionSent = false;
	LastSentSelection.Reset();
	LastSentFollow = -2;
	bLastSentDiverged = false;
	bPlayModeSent = false;
	LastSentLevel.Reset();
}

void FCollabSession::SendLocalState(double Now)
{
	if (Now - LastSendTime < SendInterval)
	{
		return;
	}
	LastSendTime = Now;

	UWorld* World = GetEditorWorld();
	TArray<AActor*> SelectedActors;
	if (GEditor)
	{
		GEditor->GetSelectedActors()->GetSelectedObjects<AActor>(SelectedActors);
	}
	SelectedActors.RemoveAll([World](const AActor* Actor) { return !FCollabLevelSync::IsSyncedActor(Actor, World); });
	YieldHeldActors(SelectedActors, Now);

	LevelSync.PollSelectedActors(SelectedActors);
	const TArray<TSharedPtr<FJsonValue>> Ops = LevelSync.TakeOps();
	RememberLocalEdits(Ops, Now);
	if (!HasRecipients())
	{
		return;
	}
	if (bSyncEdits && !Ops.IsEmpty())
	{
		SendOps(TEXT("edit"), Ops);
	}

	const TSharedRef<FJsonObject> State = CollabProtocol::MakeMessage(TEXT("state"));
	State->SetNumberField(TEXT("from"), LocalId);
	bool bChanged = false;

	if (const FLevelEditorViewportClient* Client = CollabViewport::GetPerspectiveClient())
	{
		const FVector Location = Client->GetViewLocation();
		const FRotator Rotation = Client->GetViewRotation();
		const float Fov = Client->ViewFOV;
		if (!bCameraSent || !Location.Equals(LastSentCamLocation, 0.5) || !Rotation.Equals(LastSentCamRotation, 0.1f) || !FMath::IsNearlyEqual(Fov, LastSentFov, 0.1f))
		{
			State->SetObjectField(TEXT("cam"), MakeCameraJson(Location, Rotation, Fov));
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
		State->SetArrayField(TEXT("sel"), CollabProtocol::ToJson(Selection));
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
		SendToEveryone(State);
	}
}

void FCollabSession::SendLocalAvatar(double Now)
{
	if (Now - LastAvatarSendTime < CollabAvatar::SendInterval || GetLocalPlayMode() != ECollabPlayMode::PlayInEditor || !HasRecipients())
	{
		return;
	}
	LastAvatarSendTime = Now;

	const TSharedRef<FJsonObject> Avatar = CollabProtocol::MakeMessage(TEXT("avatar"));
	if (CollabAvatar::CaptureLocal(*Avatar))
	{
		Avatar->SetNumberField(TEXT("from"), LocalId);
		SendToEveryone(Avatar, true);
	}
}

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
	PlayWorldSync.ForgetParticipant(Id);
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
		if (CollabProtocol::ReadVector(**Camera, TEXT("loc"), Location) && CollabProtocol::ReadRotator(**Camera, TEXT("rot"), Rotation))
		{
			Participant.CamLocation = Location;
			Participant.CamRotation = Rotation;
			Participant.bHasCamera = true;
		}
		double Fov = Participant.Fov;
		if ((*Camera)->TryGetNumberField(TEXT("fov"), Fov) && FMath::IsFinite(Fov))
		{
			Participant.Fov = FMath::Clamp(static_cast<float>(Fov), 5.f, 170.f);
		}
	}

	TArray<FString> Selection;
	if (CollabProtocol::ReadStrings(Message, TEXT("sel"), Selection) && Selection != Participant.SelectionPaths)
	{
		Participant.SelectionPaths = MoveTemp(Selection);
		Participant.SelectedActors.Reset();
		Participant.Unresolved = 0;
		for (const FString& Path : Participant.SelectionPaths)
		{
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

	Message.TryGetNumberField(TEXT("follow"), Participant.FollowingId);
	Message.TryGetBoolField(TEXT("div"), Participant.bDiverged);
	Message.TryGetStringField(TEXT("level"), Participant.Level);

	int32 Play = 0;
	if (Message.TryGetNumberField(TEXT("play"), Play))
	{
		const ECollabPlayMode PlayMode = static_cast<ECollabPlayMode>(FMath::Clamp(Play, 0, 2));
		if (PlayMode != Participant.PlayMode)
		{
			Participant.PlayMode = PlayMode;
			if (PlayMode == ECollabPlayMode::None)
			{
				Participant.Avatar.Reset();
				PlayWorldSync.ForgetParticipant(Participant.Id);
			}
			if (UTextRenderComponent* Label = Participant.Label.Get())
			{
				Label->SetText(MakeLabelText(Participant));
			}
		}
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
	TArray<TSharedPtr<FJsonValue>> OpsHere = *Ops;
	if (Phase == EPhase::Hosting)
	{
		QueueEditsForClosedLevels(OpsHere, AuthorName);
	}
	ApplyOps(OpsHere, AuthorName, AuthorId);
}

void FCollabSession::ApplyOps(const TArray<TSharedPtr<FJsonValue>>& Ops, const FString& AuthorName, int32 AuthorId)
{
	if (Ops.IsEmpty())
	{
		return;
	}
	const FCollabLevelSync::FApplyResult Result = LevelSync.ApplyOps(Ops, AuthorName);

	if (!Result.Unsynced.IsEmpty())
	{
		EditWarning = FText::Format(LOCTEXT("Unsynced", "{0} made a change too big to synchronize ({1}). Resync or reload the level after the session."),
			FText::FromString(AuthorName), FText::FromString(FPaths::GetExtension(Result.Unsynced[0])));
	}
	if (Result.Unresolved > 0)
	{
		UE_LOG(LogCollab, Log, TEXT("%d change(s) from %s didn't match anything here."), Result.Unresolved, *AuthorName);
	}
	HoldEditedActors(Result, AuthorId);
	UpdateAllParticipantVisuals();
}

void FCollabSession::QueueEditsForClosedLevels(TArray<TSharedPtr<FJsonValue>>& Ops, const FString& AuthorName)
{
	const TSet<FString> OpenLevels = GetOpenLevelPackages(GetEditorWorld());
	TMap<FString, TArray<TSharedPtr<FJsonValue>>> ForClosedLevels;
	TArray<TSharedPtr<FJsonValue>> ForOpenLevels;
	for (const TSharedPtr<FJsonValue>& Value : Ops)
	{
		const TSharedPtr<FJsonObject>* Op = nullptr;
		const FString Package = Value.IsValid() && Value->TryGetObject(Op) ? GetOpPackage(**Op) : FString();
		if (Package.IsEmpty() || OpenLevels.Contains(Package))
		{
			ForOpenLevels.Add(Value);
		}
		else
		{
			ForClosedLevels.FindOrAdd(Package).Add(Value);
		}
	}
	Ops = MoveTemp(ForOpenLevels);

	for (TPair<FString, TArray<TSharedPtr<FJsonValue>>>& Entry : ForClosedLevels)
	{
		TArray<FQueuedEdit>& Queue = QueuedEdits.FindOrAdd(Entry.Key);
		if (Queue.IsEmpty() || Queue.Last().Author != AuthorName)
		{
			Queue.Add({ AuthorName, {} });
		}
		Queue.Last().Ops.Append(MoveTemp(Entry.Value));

		int32 Total = 0;
		for (const FQueuedEdit& Edit : Queue)
		{
			Total += Edit.Ops.Num();
		}
		while (Total > MaxQueuedOpsPerLevel && Queue.Num() > 1)
		{
			Total -= Queue[0].Ops.Num();
			Queue.RemoveAt(0);
		}
	}
}

void FCollabSession::ApplyQueuedEdits()
{
	int32 Applied = 0;
	TSet<FString> Authors;
	for (const FString& Package : GetOpenLevelPackages(GetEditorWorld()))
	{
		TArray<FQueuedEdit> Queue;
		if (!QueuedEdits.RemoveAndCopyValue(Package, Queue))
		{
			continue;
		}
		for (const FQueuedEdit& Edit : Queue)
		{
			ApplyOps(Edit.Ops, Edit.Author, INDEX_NONE);
			Applied += Edit.Ops.Num();
			Authors.Add(Edit.Author);
		}
	}
	if (Applied > 0)
	{
		SetStatus(FText::Format(LOCTEXT("QueuedApplied", "Applied {0} changes {1} made on this level while you were elsewhere."), Num(Applied), FText::FromString(FString::Join(Authors, TEXT(", ")))), EStatusKind::Ok);
	}
}

void FCollabSession::OnLocalLevelChanged()
{
	if (Phase == EPhase::Hosting)
	{
		ApplyQueuedEdits();
	}
	UpdateAllParticipantVisuals();
}

void FCollabSession::SendLocalWorld(double Now)
{
	if (GetLocalPlayMode() == ECollabPlayMode::None)
	{
		if (bWasPlaying)
		{
			bWasPlaying = false;
			PlayWorldSync.ResetCapture();
		}
		return;
	}
	if (!bWasPlaying)
	{
		bWasPlaying = true;
		LastWorldFullTime = 0.0;
	}
	if (Now - LastWorldSendTime < WorldSendInterval || !HasRecipients())
	{
		return;
	}
	LastWorldSendTime = Now;
	const bool bFull = Now - LastWorldFullTime >= WorldFullInterval;
	if (bFull)
	{
		LastWorldFullTime = Now;
	}

	const TSharedRef<FJsonObject> World = CollabProtocol::MakeMessage(TEXT("world"));
	if (PlayWorldSync.CaptureLocal(*World, bFull))
	{
		World->SetNumberField(TEXT("from"), LocalId);
		SendToEveryone(World);
	}
}

void FCollabSession::ApplyAvatar(FParticipant& Participant, const FJsonObject& Message)
{
	if (Participant.PlayMode == ECollabPlayMode::None || !IsOnMyLevel(Participant))
	{
		Participant.Avatar.Reset();
		return;
	}
	if (!Participant.Avatar)
	{
		Participant.Avatar = MakeShared<FCollabAvatar>();
	}
	UWorld* World = GEditor && GEditor->PlayWorld ? GEditor->PlayWorld.Get() : GetEditorWorld();
	if (!Participant.Avatar->Apply(Message, World, Participant.Name, GetParticipantColor(Participant.Id), FPlatformTime::Seconds()))
	{
		UE_LOG(LogCollab, Verbose, TEXT("Ignored an invalid playtest pose from %s"), *Participant.Name);
	}
}

void FCollabSession::HoldEditedActors(const FCollabLevelSync::FApplyResult& Result, int32 AuthorId)
{
	const double Until = FPlatformTime::Seconds() + EditHoldDuration;
	for (const TWeakObjectPtr<AActor>& Actor : Result.EditedActors)
	{
		HeldActors.Add(Actor, { AuthorId, Until });
	}
}

void FCollabSession::YieldHeldActors(TArray<AActor*>& SelectedActors, double Now)
{
	for (auto It = HeldActors.CreateIterator(); It; ++It)
	{
		if (!It->Key.IsValid() || It->Value.Until < Now)
		{
			It.RemoveCurrent();
		}
	}

	for (int32 Index = SelectedActors.Num() - 1; Index >= 0; --Index)
	{
		AActor* Actor = SelectedActors[Index];
		const FEditHold* Hold = HeldActors.Find(Actor);
		const FParticipant* Holder = Hold ? Participants.Find(Hold->ParticipantId) : nullptr;
		if (!Holder)
		{
			continue;
		}
		const double* LastLocalEdit = LocalEditTimes.Find(Actor);
		const bool bWeAreEditingToo = LastLocalEdit && Now - *LastLocalEdit < EditHoldDuration;
		if (bWeAreEditingToo && LocalId < Hold->ParticipantId)
		{
			continue;
		}

		GEditor->SelectActor(Actor, false, true);
		SelectedActors.RemoveAt(Index);

		FNotificationInfo Info(FText::Format(LOCTEXT("SomeoneEditing", "{0} is editing {1}. Try again when they're done."), FText::FromString(Holder->Name), FText::FromString(Actor->GetActorLabel())));
		Info.ExpireDuration = 3.f;
		FSlateNotificationManager::Get().AddNotification(Info);
	}
}

void FCollabSession::RememberLocalEdits(const TArray<TSharedPtr<FJsonValue>>& Ops, double Now)
{
	for (auto It = LocalEditTimes.CreateIterator(); It; ++It)
	{
		if (!It->Key.IsValid() || Now - It->Value > EditHoldDuration)
		{
			It.RemoveCurrent();
		}
	}

	for (const TSharedPtr<FJsonValue>& Value : Ops)
	{
		const TSharedPtr<FJsonObject>* Op = nullptr;
		FString Path;
		if (!Value->TryGetObject(Op) || !(*Op)->TryGetStringField(TEXT("path"), Path))
		{
			continue;
		}
		UObject* Object = FSoftObjectPath(Path).ResolveObject();
		AActor* Actor = Cast<AActor>(Object);
		if (!Actor && Object)
		{
			Actor = Object->GetTypedOuter<AActor>();
		}
		if (Actor)
		{
			LocalEditTimes.Add(Actor, Now);
		}
	}
}

TSharedRef<FJsonObject> FCollabSession::MakeFullState(const FParticipant& Participant) const
{
	const TSharedRef<FJsonObject> State = CollabProtocol::MakeMessage(TEXT("state"));
	State->SetNumberField(TEXT("from"), Participant.Id);
	if (Participant.bHasCamera)
	{
		State->SetObjectField(TEXT("cam"), MakeCameraJson(Participant.CamLocation, Participant.CamRotation, Participant.Fov));
	}
	State->SetArrayField(TEXT("sel"), CollabProtocol::ToJson(Participant.SelectionPaths));
	State->SetNumberField(TEXT("follow"), Participant.FollowingId);
	State->SetStringField(TEXT("level"), Participant.Level);
	State->SetNumberField(TEXT("play"), static_cast<int32>(Participant.PlayMode));
	return State;
}

UWorld* FCollabSession::GetEditorWorld()
{
	return FCollabLevelSync::GetEditorWorld();
}

FString FCollabSession::GetLocalLevelName()
{
	const UWorld* World = GetEditorWorld();
	return World ? World->GetOutermost()->GetName() : FString();
}

ECollabPlayMode FCollabSession::GetLocalPlayMode()
{
	if (!GEditor || (!GEditor->PlayWorld && !GEditor->IsPlaySessionInProgress()))
	{
		return ECollabPlayMode::None;
	}
	return GEditor->IsSimulateInEditorInProgress() ? ECollabPlayMode::Simulate : ECollabPlayMode::PlayInEditor;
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

FString FCollabSession::SanitizeName(const FString& Name)
{
	FString Clean;
	for (const TCHAR Char : Name.Left(UCollabSettings::MaxNameLength))
	{
		if (!FChar::IsControl(Char))
		{
			Clean.AppendChar(Char);
		}
	}
	Clean.TrimStartAndEndInline();
	return Clean.IsEmpty() ? TEXT("Anonymous") : Clean;
}

#undef LOCTEXT_NAMESPACE
