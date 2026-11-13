// Copyright Epic Games, Inc. All Rights Reserved.

#include "CollabSession.h"

#include "CollabBusMessage.h"
#include "MessageEndpoint.h"
#include "MessageEndpointBuilder.h"

#include "Common/TcpSocketBuilder.h"
#include "Components/LineBatchComponent.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/Selection.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Interfaces/IPv4/IPv4Endpoint.h"
#include "LevelEditorViewport.h"
#include "CanvasItem.h"
#include "Components/StaticMeshComponent.h"
#include "Debug/DebugDrawService.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include "Styling/StyleColors.h"

DEFINE_LOG_CATEGORY_STATIC(LogCollab, Log, All);

#define LOCTEXT_NAMESPACE "CollabSession"

namespace CollabSession
{
	const TCHAR* LinkScheme = TEXT("udcollab://");
	const TCHAR* BusLinkHost = TEXT("bus");
	constexpr double BusDiscoveryTimeout = 8.0;
	constexpr double BusHelloInterval = 1.0;
	constexpr double SendInterval = 0.1;
	constexpr double ConnectTimeout = 5.0;
	constexpr double PeerTimeout = 5.0;
	constexpr uint32 MaxMessageSize = 1024 * 1024;
	constexpr int32 MaxPendingOutput = 64 * 1024;
	constexpr uint32 DrawBatchId = 0xC0118AB0;
	constexpr float SelectionOverlayOpacity = 0.4f;
	constexpr double MoveTolerance = 0.01;
	constexpr float FollowSmoothing = 12.f;
	constexpr float LabelHeight = 40.f;
	const TCHAR* CameraMeshPath = TEXT("/Engine/EditorMeshes/Camera/SM_CineCam.SM_CineCam");
	const TCHAR* CameraMaterialPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
	// Same offset UCineCameraComponent uses so the lens sits on the view point
	const FTransform CameraMeshOffset(FRotator(0.f, 90.f, 0.f), FVector(-46.f, 0.f, -24.f));

	ISocketSubsystem* GetSocketSubsystem()
	{
		return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	}

	void DestroySocket(FSocket*& InSocket)
	{
		if (InSocket)
		{
			InSocket->Close();
			GetSocketSubsystem()->DestroySocket(InSocket);
			InSocket = nullptr;
		}
	}

	FString GenerateCode()
	{
		// No 0/O/1/I so the code can be read out loud
		static const TCHAR Alphabet[] = TEXT("ABCDEFGHJKLMNPQRSTUVWXYZ23456789");
		FString Code;
		for (int32 Index = 0; Index < 4; ++Index)
		{
			Code.AppendChar(Alphabet[FMath::RandRange(0, UE_ARRAY_COUNT(Alphabet) - 2)]);
		}
		return Code;
	}

	FString GetLocalIp()
	{
		ISocketSubsystem* SocketSubsystem = GetSocketSubsystem();
		TArray<TSharedPtr<FInternetAddr>> Addresses;
		if (SocketSubsystem->GetLocalAdapterAddresses(Addresses))
		{
			for (const TSharedPtr<FInternetAddr>& Address : Addresses)
			{
				if (Address.IsValid() && Address->GetProtocolType() == FNetworkProtocolTypes::IPv4)
				{
					const FString Ip = Address->ToString(false);
					if (!Ip.StartsWith(TEXT("127.")))
					{
						return Ip;
					}
				}
			}
		}

		bool bCanBindAll = false;
		return SocketSubsystem->GetLocalHostAddr(*GLog, bCanBindAll)->ToString(false);
	}

	FString ToJsonString(const TSharedRef<FJsonObject>& Message)
	{
		FString Json;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json);
		FJsonSerializer::Serialize(Message, Writer);
		return Json;
	}

	bool ParseMessage(const FString& Json, TSharedPtr<FJsonObject>& OutMessage, FString& OutType)
	{
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
		return FJsonSerializer::Deserialize(Reader, OutMessage) && OutMessage.IsValid() && OutMessage->TryGetStringField(TEXT("type"), OutType);
	}

	TSharedRef<FJsonObject> MakeTypedMessage(const TCHAR* Type)
	{
		const TSharedRef<FJsonObject> Message = MakeShared<FJsonObject>();
		Message->SetStringField(TEXT("type"), Type);
		return Message;
	}

	TArray<TSharedPtr<FJsonValue>> ToJsonArray(const FVector& Vector)
	{
		return { MakeShared<FJsonValueNumber>(Vector.X), MakeShared<FJsonValueNumber>(Vector.Y), MakeShared<FJsonValueNumber>(Vector.Z) };
	}

	bool ReadVector(const FJsonObject& Object, const TCHAR* Field, FVector& OutVector)
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (!Object.TryGetArrayField(Field, Values) || Values->Num() != 3)
		{
			return false;
		}
		OutVector = FVector((*Values)[0]->AsNumber(), (*Values)[1]->AsNumber(), (*Values)[2]->AsNumber());
		return true;
	}
}

FLinearColor FCollabSession::GetPeerColor()
{
	// Blue, not orange: orange is the editor's own selection color
	return FStyleColors::AccentBlue.GetSpecifiedColor();
}

FCollabSession::FCollabSession()
{
	LocalName = FPlatformProcess::UserName();
	WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddRaw(this, &FCollabSession::OnWorldCleanup);
	DebugDrawHandle = UDebugDrawService::Register(TEXT("Editor"), FDebugDrawDelegate::CreateRaw(this, &FCollabSession::DrawPeerLabel));
	SetStatus(LOCTEXT("StatusIdle", "Pas de session."), EStatusKind::Info);
}

FCollabSession::~FCollabSession()
{
	FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
	UDebugDrawService::Unregister(DebugDrawHandle);
	Disconnect();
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

bool FCollabSession::Host(int32 Port)
{
	Disconnect();

	if (bUseMessageBus)
	{
		if (!OpenBusEndpoint())
		{
			return false;
		}
		bBusSession = true;
		bIsHost = true;
		SessionCode = CollabSession::GenerateCode();
		State = EState::Hosting;
		SetStatus(LOCTEXT("WaitingGuestBus", "Session créée sur le Message Bus d'Unreal. En attente d'un invité sur le réseau local..."), EStatusKind::Info);
		return true;
	}

	if (Port < 1024 || Port > 65535)
	{
		SetStatus(LOCTEXT("InvalidPort", "Port invalide : choisis un port entre 1024 et 65535."), EStatusKind::Error);
		return false;
	}

	ListenSocket = FTcpSocketBuilder(TEXT("CollabListen"))
		.AsReusable()
		.AsNonBlocking()
		.BoundToEndpoint(FIPv4Endpoint(FIPv4Address::Any, static_cast<uint16>(Port)))
		.Listening(1)
		.Build();

	if (!ListenSocket)
	{
		SetStatus(FText::Format(LOCTEXT("PortBusy", "Impossible d'ouvrir le port {0} (déjà utilisé ?)."), FText::AsNumber(Port, &FNumberFormattingOptions::DefaultNoGrouping())), EStatusKind::Error);
		return false;
	}

	bIsHost = true;
	HostPort = Port;
	HostIp = CollabSession::GetLocalIp();
	SessionCode = CollabSession::GenerateCode();
	State = EState::Hosting;
	SetStatus(LOCTEXT("WaitingGuest", "Session créée. En attente d'un invité..."), EStatusKind::Info);
	return true;
}

bool FCollabSession::Join(const FString& InviteLink)
{
	Disconnect();

	FString Link = InviteLink.TrimStartAndEnd();
	if (!Link.RemoveFromStart(CollabSession::LinkScheme, ESearchCase::IgnoreCase))
	{
		SetStatus(LOCTEXT("BadScheme", "Lien invalide : il doit commencer par udcollab://"), EStatusKind::Error);
		return false;
	}

	FString AddressPart;
	FString CodePart;
	if (!Link.Split(TEXT("/"), &AddressPart, &CodePart) || CodePart.IsEmpty())
	{
		SetStatus(LOCTEXT("MissingCode", "Lien invalide : le code de session est manquant."), EStatusKind::Error);
		return false;
	}

	if (AddressPart.Equals(CollabSession::BusLinkHost, ESearchCase::IgnoreCase))
	{
		if (!OpenBusEndpoint())
		{
			return false;
		}
		// No connection step: the hello is published on the bus until the host answers
		bBusSession = true;
		bIsHost = false;
		SessionCode = CodePart.ToUpper();
		State = EState::Handshaking;
		StateStartTime = FPlatformTime::Seconds();
		LastHelloTime = 0.0;
		SetStatus(FText::Format(LOCTEXT("SearchingBus", "Recherche de la session {0} sur le réseau local..."), FText::FromString(SessionCode)), EStatusKind::Info);
		return true;
	}

	FIPv4Endpoint Endpoint;
	if (!FIPv4Endpoint::Parse(AddressPart, Endpoint) || Endpoint.Port == 0)
	{
		SetStatus(FText::Format(LOCTEXT("BadAddress", "Adresse invalide : « {0} » (attendu ip:port)."), FText::FromString(AddressPart)), EStatusKind::Error);
		return false;
	}

	Socket = CollabSession::GetSocketSubsystem()->CreateSocket(NAME_Stream, TEXT("CollabClient"), FNetworkProtocolTypes::IPv4);
	if (!Socket)
	{
		SetStatus(LOCTEXT("SocketFailed", "Impossible de créer le socket réseau."), EStatusKind::Error);
		return false;
	}
	Socket->SetNonBlocking(true);
	Socket->SetNoDelay(true);

	RemoteAddress = AddressPart;
	if (!Socket->Connect(*Endpoint.ToInternetAddr()))
	{
		Disconnect(FText::Format(LOCTEXT("ConnectFailed", "Impossible de joindre {0}."), FText::FromString(RemoteAddress)), EStatusKind::Error);
		return false;
	}

	bIsHost = false;
	SessionCode = CodePart.ToUpper();
	State = EState::Connecting;
	StateStartTime = FPlatformTime::Seconds();
	SetStatus(FText::Format(LOCTEXT("Connecting", "Connexion à {0}..."), FText::FromString(RemoteAddress)), EStatusKind::Info);
	return true;
}

void FCollabSession::Disconnect(const FText& Reason, EStatusKind ReasonKind)
{
	// Tell the peer right away instead of letting it wait for the 5 s timeout
	if (State == EState::Connected)
	{
		SendJson(CollabSession::MakeTypedMessage(TEXT("bye")));
		if (Socket)
		{
			FlushOutgoing();
		}
	}

	BusEndpoint.Reset();
	PeerAddress.Invalidate();
	bBusSession = false;

	CollabSession::DestroySocket(Socket);
	CollabSession::DestroySocket(ListenSocket);
	InBuffer.Reset();
	OutBuffer.Reset();
	ResetPeer();
	ClearDrawing();

	State = EState::Idle;
	bIsHost = false;
	SessionCode.Reset();
	SetStatus(Reason.IsEmpty() ? LOCTEXT("StatusIdle", "Pas de session.") : Reason, Reason.IsEmpty() ? EStatusKind::Info : ReasonKind);
}

FString FCollabSession::GetInviteLink() const
{
	if (!bIsHost || State == EState::Idle)
	{
		return FString();
	}
	if (bBusSession)
	{
		return FString::Printf(TEXT("%s%s/%s"), CollabSession::LinkScheme, CollabSession::BusLinkHost, *SessionCode);
	}
	return FString::Printf(TEXT("%s%s:%d/%s"), CollabSession::LinkScheme, *HostIp, HostPort, *SessionCode);
}

void FCollabSession::Tick(float DeltaTime)
{
	const double Now = FPlatformTime::Seconds();

	const bool bExchanging = bBusSession ? TickBus(Now) : TickTcp(Now);
	if (!bExchanging)
	{
		return;
	}

	if (State == EState::Handshaking)
	{
		if (Now - StateStartTime > CollabSession::ConnectTimeout)
		{
			HandlePeerLost(LOCTEXT("HandshakeTimeout", "Pas de réponse pendant la vérification du code."));
		}
		return;
	}

	if (Now - LastReceiveTime > CollabSession::PeerTimeout)
	{
		HandlePeerLost(LOCTEXT("PeerTimeout", "Plus de nouvelles depuis 5 s : connexion perdue."));
		return;
	}

	if (Now - LastSendTime >= CollabSession::SendInterval)
	{
		SendState();
		LastSendTime = Now;
	}

	if (IsFollowingPeer())
	{
		FollowPeer(DeltaTime);
	}
}

bool FCollabSession::TickTcp(double Now)
{
	if (State == EState::Hosting)
	{
		AcceptPendingConnection(Now);
	}
	else if (State == EState::Connecting)
	{
		UpdateConnecting(Now);
	}

	if (!Socket || (State != EState::Handshaking && State != EState::Connected))
	{
		return false;
	}

	if (!FlushOutgoing() || !ReceiveIncoming())
	{
		HandlePeerLost(LOCTEXT("ConnectionClosed", "La connexion a été fermée."));
		return false;
	}

	// A message may have closed the connection (reject, bad code...)
	return Socket != nullptr;
}

bool FCollabSession::TickBus(double Now)
{
	// Local copy: a handler may end the session (and drop the endpoint) while the inbox is processed
	const TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe> Endpoint = BusEndpoint;
	if (!Endpoint.IsValid())
	{
		return false;
	}
	Endpoint->ProcessInbox();
	if (!BusEndpoint.IsValid())
	{
		return false;
	}

	if (State == EState::Handshaking && !bIsHost)
	{
		if (Now - StateStartTime > CollabSession::BusDiscoveryTimeout)
		{
			Disconnect(FText::Format(LOCTEXT("BusNotFound", "Aucune session {0} trouvée sur le réseau local (code faux, session fermée ou autre réseau ?)."), FText::FromString(SessionCode)), EStatusKind::Error);
			return false;
		}
		// Editors take a moment to discover each other on the bus: repeat the hello until the host answers
		if (Now - LastHelloTime >= CollabSession::BusHelloInterval)
		{
			SendHello();
			LastHelloTime = Now;
		}
		return false;
	}

	return State == EState::Connected;
}

bool FCollabSession::OpenBusEndpoint()
{
	BusEndpoint = FMessageEndpointBuilder(TEXT("CollabPresence"))
		.Handling<FCollabBusMessage>(this, &FCollabSession::HandleBusMessage)
		.WithInbox()
		.Build();

	if (!BusEndpoint.IsValid())
	{
		SetStatus(LOCTEXT("NoBus", "Message Bus indisponible : active le plugin UdpMessaging."), EStatusKind::Error);
		return false;
	}

	BusEndpoint->Subscribe<FCollabBusMessage>();
	PeerAddress.Invalidate();
	return true;
}

void FCollabSession::HandleBusMessage(const FCollabBusMessage& Message, const TSharedRef<IMessageContext, ESPMode::ThreadSafe>& Context)
{
	const FMessageAddress& Sender = Context->GetSender();
	if (!BusEndpoint.IsValid() || Sender == BusEndpoint->GetAddress() || !Message.SessionCode.Equals(SessionCode, ESearchCase::IgnoreCase))
	{
		return;
	}

	TSharedPtr<FJsonObject> Json;
	FString Type;
	if (!CollabSession::ParseMessage(Message.Json, Json, Type))
	{
		UE_LOG(LogCollab, Warning, TEXT("Message illisible ignoré : %s"), *Message.Json.Left(200));
		return;
	}

	if (!PeerAddress.IsValid())
	{
		// Lock onto the first editor that opens the session: its hello (host side) or welcome (guest side)
		const bool bOpensSession = bIsHost ? (Type == TEXT("hello") && State == EState::Hosting) : (Type == TEXT("welcome"));
		if (!bOpensSession)
		{
			return;
		}
		PeerAddress = Sender;
		if (bIsHost)
		{
			State = EState::Handshaking;
			StateStartTime = FPlatformTime::Seconds();
		}
	}
	else if (Sender != PeerAddress)
	{
		// One guest per session
		return;
	}

	LastReceiveTime = FPlatformTime::Seconds();
	DispatchMessage(Type, *Json);
}

void FCollabSession::AcceptPendingConnection(double Now)
{
	bool bHasPendingConnection = false;
	if (!ListenSocket || Socket || !ListenSocket->HasPendingConnection(bHasPendingConnection) || !bHasPendingConnection)
	{
		return;
	}

	Socket = ListenSocket->Accept(TEXT("CollabPeer"));
	if (!Socket)
	{
		return;
	}

	Socket->SetNonBlocking(true);
	Socket->SetNoDelay(true);
	InBuffer.Reset();
	OutBuffer.Reset();
	State = EState::Handshaking;
	StateStartTime = Now;
	LastReceiveTime = Now;
	SetStatus(LOCTEXT("GuestArriving", "Un invité se connecte..."), EStatusKind::Info);
}

void FCollabSession::UpdateConnecting(double Now)
{
	if (Socket->GetConnectionState() == SCS_ConnectionError)
	{
		Disconnect(FText::Format(LOCTEXT("Refused", "Impossible de joindre {0} : connexion refusée (session fermée ou mauvais port ?)."), FText::FromString(RemoteAddress)), EStatusKind::Error);
		return;
	}

	// A non-blocking connect is complete once the socket becomes writable
	if (Socket->Wait(ESocketWaitConditions::WaitForWrite, FTimespan::Zero()))
	{
		InBuffer.Reset();
		OutBuffer.Reset();
		State = EState::Handshaking;
		StateStartTime = Now;
		LastReceiveTime = Now;
		SetStatus(LOCTEXT("CheckingCode", "Connecté, vérification du code..."), EStatusKind::Info);
		SendHello();
		return;
	}

	if (Now - StateStartTime > CollabSession::ConnectTimeout)
	{
		Disconnect(FText::Format(LOCTEXT("ConnectTimeout", "Impossible de joindre {0} : pas de réponse après 5 s."), FText::FromString(RemoteAddress)), EStatusKind::Error);
	}
}

void FCollabSession::HandlePeerLost(const FText& Reason)
{
	if (bIsHost)
	{
		// Keep the session open so the guest can come back with the same link
		const FText Who = PeerName.IsEmpty() ? LOCTEXT("TheGuest", "L'invité") : FText::FromString(PeerName);
		CollabSession::DestroySocket(Socket);
		PeerAddress.Invalidate();
		InBuffer.Reset();
		OutBuffer.Reset();
		ResetPeer();
		ClearDrawing();
		State = EState::Hosting;
		SetStatus(FText::Format(LOCTEXT("GuestLeft", "{0} s'est déconnecté ({1}). En attente d'un invité..."), Who, Reason), EStatusKind::Warning);
	}
	else
	{
		Disconnect(FText::Format(LOCTEXT("Disconnected", "Déconnecté : {0}"), Reason), EStatusKind::Error);
	}
}

void FCollabSession::SendJson(const TSharedRef<FJsonObject>& Message)
{
	if (!bBusSession)
	{
		QueueMessage(Message);
		return;
	}
	if (!BusEndpoint.IsValid())
	{
		return;
	}

	FCollabBusMessage* Envelope = FMessageEndpoint::MakeMessage<FCollabBusMessage>();
	Envelope->SessionCode = SessionCode;
	Envelope->Json = CollabSession::ToJsonString(Message);

	if (PeerAddress.IsValid())
	{
		// Reliable: a lost state could drop an object move
		BusEndpoint->Send(Envelope, FCollabBusMessage::StaticStruct(), EMessageFlags::Reliable, nullptr, TArray<FMessageAddress>{ PeerAddress }, FTimespan::Zero(), FDateTime::MaxValue());
	}
	else
	{
		// No peer yet (guest looking for the host): broadcast on the LAN
		BusEndpoint->Publish(Envelope);
	}
}

void FCollabSession::QueueMessage(const TSharedRef<FJsonObject>& Message)
{
	const FString Json = CollabSession::ToJsonString(Message);
	const FTCHARToUTF8 Utf8(*Json);
	const uint32 Length = static_cast<uint32>(Utf8.Length());
	OutBuffer.Add(static_cast<uint8>(Length));
	OutBuffer.Add(static_cast<uint8>(Length >> 8));
	OutBuffer.Add(static_cast<uint8>(Length >> 16));
	OutBuffer.Add(static_cast<uint8>(Length >> 24));
	OutBuffer.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Length);
}

bool FCollabSession::FlushOutgoing()
{
	if (!Socket)
	{
		return true;
	}
	while (OutBuffer.Num() > 0)
	{
		int32 BytesSent = 0;
		if (!Socket->Send(OutBuffer.GetData(), OutBuffer.Num(), BytesSent))
		{
			// Kernel buffer full: try again next tick
			return CollabSession::GetSocketSubsystem()->GetLastErrorCode() == SE_EWOULDBLOCK;
		}
		if (BytesSent <= 0)
		{
			return true;
		}
		OutBuffer.RemoveAt(0, BytesSent, EAllowShrinking::No);
	}
	return true;
}

bool FCollabSession::ReceiveIncoming()
{
	uint8 Chunk[16 * 1024];
	for (;;)
	{
		int32 BytesRead = 0;
		// Returns false when the peer closed the connection or on a real error
		if (!Socket->Recv(Chunk, sizeof(Chunk), BytesRead))
		{
			return false;
		}
		if (BytesRead == 0)
		{
			break;
		}
		InBuffer.Append(Chunk, BytesRead);
		LastReceiveTime = FPlatformTime::Seconds();
	}

	while (InBuffer.Num() >= 4)
	{
		const uint32 Length = InBuffer[0] | (InBuffer[1] << 8) | (InBuffer[2] << 16) | (static_cast<uint32>(InBuffer[3]) << 24);
		if (Length > CollabSession::MaxMessageSize)
		{
			UE_LOG(LogCollab, Warning, TEXT("Message de %u octets refusé : le pair ne parle pas le même protocole."), Length);
			return false;
		}
		if (InBuffer.Num() < static_cast<int32>(4 + Length))
		{
			break;
		}

		const FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(InBuffer.GetData() + 4), Length);
		const FString Json(Converted.Length(), Converted.Get());
		InBuffer.RemoveAt(0, 4 + Length, EAllowShrinking::No);

		HandleMessage(Json);
		if (!Socket)
		{
			break;
		}
	}
	return true;
}

void FCollabSession::HandleMessage(const FString& Json)
{
	TSharedPtr<FJsonObject> Message;
	FString Type;
	if (!CollabSession::ParseMessage(Json, Message, Type))
	{
		UE_LOG(LogCollab, Warning, TEXT("Message illisible ignoré : %s"), *Json.Left(200));
		return;
	}
	DispatchMessage(Type, *Message);
}

void FCollabSession::DispatchMessage(const FString& Type, const FJsonObject& Message)
{
	if (Type == TEXT("hello") && bIsHost && State == EState::Handshaking)
	{
		HandleHello(Message);
	}
	else if (Type == TEXT("hello") && bIsHost && State == EState::Connected)
	{
		// Our welcome got lost and the guest is still asking
		SendWelcome();
	}
	else if (Type == TEXT("welcome") && !bIsHost && State == EState::Handshaking)
	{
		HandleWelcome(Message);
	}
	else if (Type == TEXT("reject") && !bIsHost)
	{
		FString Reason;
		Message.TryGetStringField(TEXT("reason"), Reason);
		Disconnect(FText::Format(LOCTEXT("Rejected", "Refusé par l'hôte : {0}"), FText::FromString(Reason)), EStatusKind::Error);
	}
	else if (Type == TEXT("bye") && State == EState::Connected)
	{
		HandlePeerLost(LOCTEXT("PeerLeft", "il a fermé la session"));
	}
	else if (Type == TEXT("state") && State == EState::Connected)
	{
		HandleState(Message);
	}
}

void FCollabSession::HandleHello(const FJsonObject& Message)
{
	FString Code;
	FString Name;
	FString Level;
	Message.TryGetStringField(TEXT("code"), Code);
	Message.TryGetStringField(TEXT("name"), Name);
	Message.TryGetStringField(TEXT("level"), Level);

	if (!Code.Equals(SessionCode, ESearchCase::IgnoreCase))
	{
		const TSharedRef<FJsonObject> Reject = CollabSession::MakeTypedMessage(TEXT("reject"));
		Reject->SetStringField(TEXT("reason"), TEXT("mauvais code de session"));
		SendJson(Reject);
		FlushOutgoing();

		CollabSession::DestroySocket(Socket);
		PeerAddress.Invalidate();
		InBuffer.Reset();
		OutBuffer.Reset();
		State = EState::Hosting;
		SetStatus(LOCTEXT("BadCodeAttempt", "Connexion refusée : mauvais code. En attente d'un invité..."), EStatusKind::Warning);
		return;
	}

	SendWelcome();
	EnterConnected(Name, Level);
}

void FCollabSession::HandleWelcome(const FJsonObject& Message)
{
	FString Name;
	FString Level;
	Message.TryGetStringField(TEXT("name"), Name);
	Message.TryGetStringField(TEXT("level"), Level);
	EnterConnected(Name, Level);
}

void FCollabSession::EnterConnected(const FString& InPeerName, const FString& InPeerLevel)
{
	PeerName = InPeerName.IsEmpty() ? TEXT("Anonyme") : InPeerName;
	PeerLevel = InPeerLevel;
	bLevelMismatch = PeerLevel != GetLocalLevelName();
	State = EState::Connected;
	LastSendTime = 0.0;

	SetStatus(FText::Format(LOCTEXT("ConnectedWith", "Connecté avec {0}."), FText::FromString(PeerName)), EStatusKind::Ok);
}

void FCollabSession::HandleState(const FJsonObject& Message)
{
	const TSharedPtr<FJsonObject>* Camera = nullptr;
	if (Message.TryGetObjectField(TEXT("cam"), Camera))
	{
		FVector Rotation;
		CollabSession::ReadVector(**Camera, TEXT("loc"), PeerCamLocation);
		if (CollabSession::ReadVector(**Camera, TEXT("rot"), Rotation))
		{
			PeerCamRotation = FRotator(Rotation.X, Rotation.Y, Rotation.Z);
		}
		double Fov = PeerCamFov;
		if ((*Camera)->TryGetNumberField(TEXT("fov"), Fov))
		{
			PeerCamFov = FMath::Clamp(static_cast<float>(Fov), 5.f, 170.f);
		}
	}

	Message.TryGetBoolField(TEXT("follow"), bPeerIsFollowingMe);

	const TArray<TSharedPtr<FJsonValue>>* Moves = nullptr;
	if (Message.TryGetArrayField(TEXT("moves"), Moves))
	{
		ApplyRemoteMoves(*Moves);
	}

	const TArray<TSharedPtr<FJsonValue>>* Selection = nullptr;
	if (Message.TryGetArrayField(TEXT("sel"), Selection))
	{
		TArray<FString> Paths;
		for (const TSharedPtr<FJsonValue>& Value : *Selection)
		{
			Paths.Add(Value->AsString());
		}

		if (Paths != PeerSelectionPaths)
		{
			PeerSelectionPaths = MoveTemp(Paths);
			PeerSelectedActors.Reset();
			PeerUnresolvedCount = 0;
			for (const FString& Path : PeerSelectionPaths)
			{
				// Actors missing on our side (different level, unsaved actor...) are simply skipped
				if (AActor* Actor = Cast<AActor>(FSoftObjectPath(Path).ResolveObject()))
				{
					PeerSelectedActors.Add(Actor);
				}
				else
				{
					++PeerUnresolvedCount;
				}
			}
			ApplySelectionHighlight();
		}
	}

	DrawPeer();
	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports(false);
	}
}

void FCollabSession::ApplyRemoteMoves(const TArray<TSharedPtr<FJsonValue>>& Moves)
{
	for (const TSharedPtr<FJsonValue>& Value : Moves)
	{
		const TSharedPtr<FJsonObject>* Move = nullptr;
		FString Path;
		FVector Location;
		FVector Rotation;
		FVector Scale;
		if (!Value->TryGetObject(Move)
			|| !(*Move)->TryGetStringField(TEXT("path"), Path)
			|| !CollabSession::ReadVector(**Move, TEXT("loc"), Location)
			|| !CollabSession::ReadVector(**Move, TEXT("rot"), Rotation)
			|| !CollabSession::ReadVector(**Move, TEXT("scale"), Scale))
		{
			continue;
		}

		// Unknown on our side (other level, actor not saved yet...): skip it
		AActor* Actor = Cast<AActor>(FSoftObjectPath(Path).ResolveObject());
		if (!Actor)
		{
			continue;
		}

		const FTransform Transform(FRotator(Rotation.X, Rotation.Y, Rotation.Z), Location, Scale);
		KnownTransforms.Add(Path, Transform);

		// Modify() marks the level dirty so the change gets saved here too
		Actor->Modify();
		Actor->SetActorTransform(Transform, false, nullptr, ETeleportType::TeleportPhysics);
		Actor->PostEditMove(true);
	}
}

void FCollabSession::SendHello()
{
	const TSharedRef<FJsonObject> Hello = MakeShared<FJsonObject>();
	Hello->SetStringField(TEXT("type"), TEXT("hello"));
	Hello->SetStringField(TEXT("code"), SessionCode);
	Hello->SetStringField(TEXT("name"), LocalName);
	Hello->SetStringField(TEXT("level"), GetLocalLevelName());
	SendJson(Hello);
}

void FCollabSession::SendWelcome()
{
	const TSharedRef<FJsonObject> Welcome = MakeShared<FJsonObject>();
	Welcome->SetStringField(TEXT("type"), TEXT("welcome"));
	Welcome->SetStringField(TEXT("name"), LocalName);
	Welcome->SetStringField(TEXT("level"), GetLocalLevelName());
	SendJson(Welcome);
}

void FCollabSession::SendState()
{
	// Peer not reading: don't pile up stale states
	if (OutBuffer.Num() > CollabSession::MaxPendingOutput)
	{
		return;
	}

	const TSharedRef<FJsonObject> StateMessage = MakeShared<FJsonObject>();
	StateMessage->SetStringField(TEXT("type"), TEXT("state"));

	if (const FLevelEditorViewportClient* Client = GetActiveViewportClient())
	{
		const FRotator Rotation = Client->GetViewRotation();
		const TSharedRef<FJsonObject> Camera = MakeShared<FJsonObject>();
		Camera->SetArrayField(TEXT("loc"), CollabSession::ToJsonArray(Client->GetViewLocation()));
		Camera->SetArrayField(TEXT("rot"), CollabSession::ToJsonArray(FVector(Rotation.Pitch, Rotation.Yaw, Rotation.Roll)));
		Camera->SetNumberField(TEXT("fov"), Client->ViewFOV);
		StateMessage->SetObjectField(TEXT("cam"), Camera);
	}

	TArray<TSharedPtr<FJsonValue>> Selection;
	TArray<TSharedPtr<FJsonValue>> Moves;
	if (GEditor)
	{
		TArray<AActor*> SelectedActors;
		GEditor->GetSelectedActors()->GetSelectedObjects<AActor>(SelectedActors);
		for (const AActor* Actor : SelectedActors)
		{
			// The peer's camera only exists on our side
			if (Actor == PeerCameraActor.Get())
			{
				continue;
			}

			const FString Path = Actor->GetPathName();
			Selection.Add(MakeShared<FJsonValueString>(Path));

			// Only selected actors can be moved by the user, so only those are checked
			const FTransform Current = Actor->GetActorTransform();
			FTransform* Known = KnownTransforms.Find(Path);
			if (!Known)
			{
				KnownTransforms.Add(Path, Current);
			}
			else if (!Known->Equals(Current, CollabSession::MoveTolerance))
			{
				*Known = Current;
				const TSharedRef<FJsonObject> Move = MakeShared<FJsonObject>();
				Move->SetStringField(TEXT("path"), Path);
				Move->SetArrayField(TEXT("loc"), CollabSession::ToJsonArray(Current.GetLocation()));
				const FRotator Rotation = Current.Rotator();
				Move->SetArrayField(TEXT("rot"), CollabSession::ToJsonArray(FVector(Rotation.Pitch, Rotation.Yaw, Rotation.Roll)));
				Move->SetArrayField(TEXT("scale"), CollabSession::ToJsonArray(Current.GetScale3D()));
				Moves.Add(MakeShared<FJsonValueObject>(Move));
			}
		}
	}
	StateMessage->SetArrayField(TEXT("sel"), Selection);
	StateMessage->SetBoolField(TEXT("follow"), IsFollowingPeer());
	if (Moves.Num() > 0)
	{
		StateMessage->SetArrayField(TEXT("moves"), Moves);
	}

	SendJson(StateMessage);
}

void FCollabSession::GoToPeerCamera() const
{
	if (State != EState::Connected)
	{
		return;
	}
	if (FLevelEditorViewportClient* Client = GetActiveViewportClient())
	{
		Client->SetViewLocation(PeerCamLocation);
		Client->SetViewRotation(PeerCamRotation);
		Client->Invalidate();
	}
}

void FCollabSession::DrawPeer()
{
	UWorld* World = GetEditorWorld();
	if (DrawnWorld.Get() != World)
	{
		ClearDrawing();
	}
	if (!World)
	{
		return;
	}

	ULineBatchComponent* Batcher = World->GetLineBatcher(UWorld::ELineBatcherType::ForegroundPersistent);
	if (!Batcher)
	{
		return;
	}

	// Persistent lines tagged with our batch id: cleared and redrawn on every update, so no trails
	Batcher->ClearBatch(CollabSession::DrawBatchId);
	DrawnWorld = World;

	UpdatePeerCameraActor(World);
	if (IsFollowingPeer() || IsPeerCameraDeleted())
	{
		return;
	}

	constexpr float LifeTime = -1.f;
	constexpr float Thickness = 2.f;
	const uint8 Depth = SDPG_Foreground;
	const uint32 BatchId = CollabSession::DrawBatchId;
	const FLinearColor PeerColor = GetPeerColor();

	const FQuat Rotation = PeerCamRotation.Quaternion();
	const FVector Forward = Rotation.GetForwardVector();
	const FVector Right = Rotation.GetRightVector();
	const FVector Up = Rotation.GetUpVector();

	// View frustum (16:9)
	constexpr float FrustumLength = 150.f;
	const float HalfWidth = FrustumLength * FMath::Tan(FMath::DegreesToRadians(PeerCamFov * 0.5f));
	const float HalfHeight = HalfWidth * 9.f / 16.f;
	const FVector Center = PeerCamLocation + Forward * FrustumLength;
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
		Lines.Emplace(PeerCamLocation, Corners[Index], PeerColor, LifeTime, Thickness, Depth, BatchId);
		Lines.Emplace(Corners[Index], Corners[(Index + 1) % 4], PeerColor, LifeTime, Thickness, Depth, BatchId);
	}
	// Small triangle on top of the frame to show which way is up
	const FVector TopMiddle = Center + Up * HalfHeight;
	const FVector TopTip = TopMiddle + Up * HalfHeight * 0.5f;
	Lines.Emplace(TopMiddle - Right * HalfWidth * 0.3f, TopTip, PeerColor, LifeTime, Thickness, Depth, BatchId);
	Lines.Emplace(TopMiddle + Right * HalfWidth * 0.3f, TopTip, PeerColor, LifeTime, Thickness, Depth, BatchId);
	Batcher->DrawLines(Lines);
}

void FCollabSession::UpdatePeerCameraActor(UWorld* World)
{
	ACameraActor* Camera = PeerCameraActor.Get();
	if (!Camera && bPeerCameraSpawned)
	{
		// Deleted by the user (Suppr): it stays gone (Ctrl+Z brings it back)
		return;
	}
	if (!Camera || Camera->GetWorld() != World)
	{
		DestroyPeerCameraActor();

		UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, CollabSession::CameraMeshPath);
		UMaterialInterface* BaseMaterial = LoadObject<UMaterialInterface>(nullptr, CollabSession::CameraMaterialPath);
		if (!Mesh || !BaseMaterial)
		{
			UE_LOG(LogCollab, Warning, TEXT("Mesh ou matériau de caméra introuvable, seul le cône de vision sera affiché."));
			return;
		}

		// A real camera actor: selecting it shows Unreal's live preview inset of the peer's view.
		// Transient: never saved, never marks the level dirty.
		FActorSpawnParameters SpawnParameters;
		// Transactional: the editor refuses to delete non-transactional actors (and Ctrl+Z needs it to restore it)
		SpawnParameters.ObjectFlags = RF_Transient | RF_Transactional;
		SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Camera = World->SpawnActor<ACameraActor>(SpawnParameters);
		if (!Camera)
		{
			return;
		}

		Camera->SetActorLabel(FString::Printf(TEXT("Caméra de %s"), *PeerName), false);
		// Selectable, but the gizmo can't move it
		Camera->SetLockLocation(true);
		Camera->SetActorEnableCollision(false);

		// Hide the default camera gizmo mesh, our colored cine camera replaces it.
		// (Don't SetCameraMesh(nullptr): the engine's proxy crashes when rendering a null mesh.)
		UCameraComponent* CameraComponent = Camera->GetCameraComponent();
		TArray<UCameraProxyMeshComponent*> DefaultMeshes;
		Camera->GetComponents(DefaultMeshes);
		for (UCameraProxyMeshComponent* DefaultMesh : DefaultMeshes)
		{
			DefaultMesh->SetVisibility(false);
		}

		UStaticMeshComponent* Body = NewObject<UStaticMeshComponent>(Camera, TEXT("PeerCameraBody"), RF_Transient);
		Body->SetupAttachment(CameraComponent);
		Body->SetRelativeTransform(CollabSession::CameraMeshOffset);
		Body->SetStaticMesh(Mesh);
		Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Body->SetCastShadow(false);

		UMaterialInstanceDynamic* Material = UMaterialInstanceDynamic::Create(BaseMaterial, Body);
		Material->SetVectorParameterValue(TEXT("Color"), GetPeerColor());
		for (int32 Index = 0; Index < Body->GetNumMaterials(); ++Index)
		{
			Body->SetMaterial(Index, Material);
		}
		Body->RegisterComponent();

		PeerCameraActor = Camera;
		PeerCameraMaterial.Reset(Material);
		bPeerCameraSpawned = true;
	}

	// Always driven by the network: even an edit through the Details panel is overwritten on the next update
	Camera->SetActorTransform(FTransform(PeerCamRotation, PeerCamLocation));
	Camera->GetCameraComponent()->SetFieldOfView(PeerCamFov);
}

void FCollabSession::DestroyPeerCameraActor()
{
	if (ACameraActor* Camera = PeerCameraActor.Get())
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
	PeerCameraActor.Reset();
	PeerCameraMaterial.Reset();
	bPeerCameraSpawned = false;
}

bool FCollabSession::IsFollowingPeer() const
{
	return State == EState::Connected && bFollowingPeer;
}

void FCollabSession::SetFollowPeer(bool bFollow)
{
	bFollowingPeer = bFollow && State == EState::Connected;
	DrawPeer();
}

void FCollabSession::FollowPeer(float DeltaTime)
{
	FLevelEditorViewportClient* Client = GetActiveViewportClient();
	if (!Client)
	{
		return;
	}

	// The peer's view arrives at 10 Hz: ease toward it so the ride is smooth
	const float Alpha = FMath::Clamp(DeltaTime * CollabSession::FollowSmoothing, 0.f, 1.f);
	Client->SetViewLocation(FMath::Lerp(Client->GetViewLocation(), PeerCamLocation, Alpha));
	Client->SetViewRotation(FQuat::Slerp(Client->GetViewRotation().Quaternion(), PeerCamRotation.Quaternion(), Alpha).Rotator());
	Client->Invalidate();
}

void FCollabSession::DrawPeerLabel(UCanvas* Canvas, APlayerController* PlayerController)
{
	if (!Canvas || State != EState::Connected || IsFollowingPeer() || IsPeerCameraDeleted() || !GEngine)
	{
		return;
	}

	const FVector Screen = Canvas->Project(PeerCamLocation + FVector(0.f, 0.f, CollabSession::LabelHeight));
	if (Screen.Z <= 0.f)
	{
		return;	// behind us
	}

	FCanvasTextItem Label(FVector2D(Screen.X, Screen.Y), FText::FromString(PeerName), GEngine->GetMediumFont(), GetPeerColor());
	Label.bCentreX = true;
	Label.bCentreY = true;
	Label.EnableShadow(FLinearColor::Black);
	Canvas->DrawItem(Label);
}

void FCollabSession::ApplySelectionHighlight()
{
	ClearSelectionHighlight();

	// Editor-only overlay tint (same mechanism as the revision control overlay); not a property, never saved
	FLinearColor Overlay = GetPeerColor();
	Overlay.A = CollabSession::SelectionOverlayOpacity;
	const FColor OverlayColor = Overlay.ToFColor(true);

	for (const TWeakObjectPtr<AActor>& WeakActor : PeerSelectedActors)
	{
		if (AActor* Actor = WeakActor.Get())
		{
			Actor->ForEachComponent<UPrimitiveComponent>(true, [this, &OverlayColor](UPrimitiveComponent* Component)
			{
				Component->SetOverlayColor(OverlayColor);
				Component->MarkRenderStateDirty();
				HighlightedComponents.Add(Component);
			});
		}
	}
}

void FCollabSession::ClearSelectionHighlight()
{
	for (const TWeakObjectPtr<UPrimitiveComponent>& WeakComponent : HighlightedComponents)
	{
		if (UPrimitiveComponent* Component = WeakComponent.Get())
		{
			Component->RemoveOverlayColor();
			Component->MarkRenderStateDirty();
		}
	}
	HighlightedComponents.Reset();
}

void FCollabSession::OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources)
{
	// The level is being closed: drop everything we registered in it before it goes away
	if (World && World == DrawnWorld.Get())
	{
		// The world takes its actors with it: just forget ours
		PeerCameraActor.Reset();
		bPeerCameraSpawned = false;
		ClearDrawing();
		PeerSelectedActors.Reset();
		PeerSelectionPaths.Reset();
		KnownTransforms.Reset();
	}
}

void FCollabSession::ClearDrawing()
{
	ClearSelectionHighlight();
	DestroyPeerCameraActor();

	if (UWorld* World = DrawnWorld.Get())
	{
		if (ULineBatchComponent* Batcher = World->GetLineBatcher(UWorld::ELineBatcherType::ForegroundPersistent))
		{
			Batcher->ClearBatch(CollabSession::DrawBatchId);
		}
		if (GEditor)
		{
			GEditor->RedrawLevelEditingViewports(false);
		}
	}
	DrawnWorld.Reset();
}

void FCollabSession::ResetPeer()
{
	PeerName.Reset();
	PeerLevel.Reset();
	bLevelMismatch = false;
	bPeerIsFollowingMe = false;
	bFollowingPeer = false;
	KnownTransforms.Reset();
	PeerSelectionPaths.Reset();
	PeerSelectedActors.Reset();
	PeerUnresolvedCount = 0;
}

UWorld* FCollabSession::GetEditorWorld()
{
	return GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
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

#undef LOCTEXT_NAMESPACE
