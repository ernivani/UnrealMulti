// Copyright Epic Games, Inc. All Rights Reserved.

#include "CollabConnection.h"

#include "CollabBusMessage.h"
#include "CollabProtocol.h"
#include "Dom/JsonObject.h"
#include "Common/TcpSocketBuilder.h"
#include "Interfaces/IPv4/IPv4Endpoint.h"
#include "MessageEndpoint.h"
#include "MessageEndpointBuilder.h"
#include "Sockets.h"
#include "SocketSubsystem.h"

DEFINE_LOG_CATEGORY_STATIC(LogCollabNet, Log, All);

#define LOCTEXT_NAMESPACE "CollabConnection"

namespace
{
	ISocketSubsystem* GetSocketSubsystem()
	{
		return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	}

	void DestroySocket(FSocket*& Socket)
	{
		if (Socket)
		{
			Socket->Close();
			GetSocketSubsystem()->DestroySocket(Socket);
			Socket = nullptr;
		}
	}

	constexpr double RelayRegisterTimeout = 8.0;
	constexpr double RelayPingInterval = 10.0;
	constexpr double RelayTimeout = 35.0;

	/** Above this much unsent data the peer isn't reading anymore: drop it instead of growing forever. */
	constexpr int32 MaxPendingOutput = 32 * 1024 * 1024;
}

// ---------------------------------------------------------------------------------------------------------------------
// TCP

FCollabTcpConnection::FCollabTcpConnection(FSocket* InSocket, bool bInConnecting, FString InDescription)
	: Socket(InSocket)
	, bConnecting(bInConnecting)
	, Description(MoveTemp(InDescription))
{
	Socket->SetNonBlocking(true);
	Socket->SetNoDelay(true);
}

FCollabTcpConnection::~FCollabTcpConnection()
{
	if (Socket && !bConnecting)
	{
		// Best effort: a "bye" queued just before closing should still leave
		Flush();
	}
	DestroySocket(Socket);
}

TUniquePtr<FCollabTcpConnection> FCollabTcpConnection::ConnectTo(const FIPv4Endpoint& Endpoint, FText& OutError)
{
	FSocket* Socket = GetSocketSubsystem()->CreateSocket(NAME_Stream, TEXT("CollabClient"), FNetworkProtocolTypes::IPv4);
	if (!Socket)
	{
		OutError = LOCTEXT("SocketFailed", "Could not create a network socket.");
		return nullptr;
	}

	Socket->SetNonBlocking(true);
	if (!Socket->Connect(*Endpoint.ToInternetAddr()))
	{
		DestroySocket(Socket);
		OutError = FText::Format(LOCTEXT("ConnectFailed", "Could not reach {0}."), FText::FromString(Endpoint.ToString()));
		return nullptr;
	}
	return MakeUnique<FCollabTcpConnection>(Socket, true, Endpoint.ToString());
}

TUniquePtr<FCollabTcpConnection> FCollabTcpConnection::ConnectTo(const FString& Host, uint16 Port, FText& OutError)
{
	FIPv4Address Ip;
	if (FIPv4Address::Parse(Host, Ip))
	{
		return ConnectTo(FIPv4Endpoint(Ip, Port), OutError);
	}

	TUniquePtr<FCollabTcpConnection> Connection(new FCollabTcpConnection(FString::Printf(TEXT("%s:%d"), *Host, Port)));
	Connection->Resolve = MakeShared<FResolveState, ESPMode::ThreadSafe>();
	Connection->ResolvePort = Port;
	// The callback holds the state, not the connection: it may finish after the connection is gone
	GetSocketSubsystem()->GetAddressInfoAsync([State = Connection->Resolve](FAddressInfoResult Result)
	{
		FScopeLock Guard(&State->Lock);
		State->bDone = true;
		if (Result.ReturnCode == SE_NO_ERROR && Result.Results.Num() > 0)
		{
			State->Address = Result.Results[0].Address;
		}
	}, *Host, nullptr, EAddressInfoFlags::Default, FNetworkProtocolTypes::IPv4, ESocketType::SOCKTYPE_Streaming);
	return Connection;
}

bool FCollabTcpConnection::UpdateResolve()
{
	TSharedPtr<FInternetAddr> Address;
	{
		FScopeLock Guard(&Resolve->Lock);
		if (!Resolve->bDone)
		{
			return true;
		}
		Address = Resolve->Address;
	}
	Resolve.Reset();

	if (!Address.IsValid())
	{
		UE_LOG(LogCollabNet, Warning, TEXT("Could not resolve %s (no such name, or no DNS?)."), *Description);
		return false;
	}

	Socket = GetSocketSubsystem()->CreateSocket(NAME_Stream, TEXT("CollabClient"), FNetworkProtocolTypes::IPv4);
	if (!Socket)
	{
		return false;
	}
	Socket->SetNonBlocking(true);
	Socket->SetNoDelay(true);
	Address->SetPort(ResolvePort);
	UE_LOG(LogCollabNet, Log, TEXT("%s is %s"), *Description, *Address->ToString(true));
	if (!Socket->Connect(*Address))
	{
		return false;
	}
	bConnecting = true;
	return true;
}

void FCollabTcpConnection::Send(const FString& Json)
{
	CollabProtocol::AppendFrame(OutBuffer, Json);
}

bool FCollabTcpConnection::Update(TArray<FString>& OutMessages)
{
	if (Resolve.IsValid() && (!UpdateResolve() || Resolve.IsValid()))
	{
		// Failed, or still resolving (messages queue up meanwhile)
		return Resolve.IsValid();
	}
	if (!Socket)
	{
		return false;
	}

	if (bConnecting)
	{
		if (Socket->GetConnectionState() == SCS_ConnectionError)
		{
			return false;
		}
		// A non-blocking connect is done once the socket becomes writable
		if (!Socket->Wait(ESocketWaitConditions::WaitForWrite, FTimespan::Zero()))
		{
			return true;
		}
		bConnecting = false;
	}

	if (OutBuffer.Num() > MaxPendingOutput)
	{
		UE_LOG(LogCollabNet, Warning, TEXT("%s isn't reading anymore, dropping the connection."), *Description);
		return false;
	}

	if (!Flush())
	{
		return false;
	}

	if (bClosing)
	{
		// Once everything left, tell the peer we're done, then drain until it closes too
		if (OutBuffer.IsEmpty() && !bShutdownSent)
		{
			Socket->Shutdown(ESocketShutdownMode::Write);
			bShutdownSent = true;
		}
		TArray<FString> Ignored;
		return Receive(Ignored);
	}
	return Receive(OutMessages);
}

bool FCollabTcpConnection::Flush()
{
	while (OutBuffer.Num() > 0)
	{
		int32 BytesSent = 0;
		if (!Socket->Send(OutBuffer.GetData(), OutBuffer.Num(), BytesSent))
		{
			// Kernel buffer full: try again next tick
			return GetSocketSubsystem()->GetLastErrorCode() == SE_EWOULDBLOCK;
		}
		if (BytesSent <= 0)
		{
			return true;
		}
		OutBuffer.RemoveAt(0, BytesSent, EAllowShrinking::No);
	}
	return true;
}

bool FCollabTcpConnection::Receive(TArray<FString>& OutMessages)
{
	uint8 Chunk[64 * 1024];
	bool bPeerOpen = true;
	for (;;)
	{
		int32 BytesRead = 0;
		// False when the peer closed the connection or on a real error; true with 0 bytes when there's nothing yet
		if (!Socket->Recv(Chunk, sizeof(Chunk), BytesRead))
		{
			bPeerOpen = false;
			break;
		}
		if (BytesRead == 0)
		{
			break;
		}
		InBuffer.Append(Chunk, BytesRead);
	}

	// Decode what arrived even if the peer just closed: its last words are a "bye" or a "reject"
	for (;;)
	{
		FString Json;
		switch (CollabProtocol::PopFrame(InBuffer, Json))
		{
		case CollabProtocol::EFrameResult::Complete:
			OutMessages.Add(MoveTemp(Json));
			break;
		case CollabProtocol::EFrameResult::Incomplete:
			return bPeerOpen;
		case CollabProtocol::EFrameResult::Invalid:
			UE_LOG(LogCollabNet, Warning, TEXT("%s sent a malformed frame, dropping the connection."), *Description);
			return false;
		}
	}
}

TUniquePtr<FCollabTcpListener> FCollabTcpListener::Listen(int32 Port, FText& OutError)
{
	if (Port < 1024 || Port > 65535)
	{
		OutError = LOCTEXT("InvalidPort", "Invalid port: pick one between 1024 and 65535.");
		return nullptr;
	}

	FSocket* Socket = FTcpSocketBuilder(TEXT("CollabListen"))
		.AsReusable()
		.AsNonBlocking()
		.BoundToEndpoint(FIPv4Endpoint(FIPv4Address::Any, static_cast<uint16>(Port)))
		.Listening(CollabProtocol::MaxParticipants)
		.Build();

	if (!Socket)
	{
		OutError = FText::Format(LOCTEXT("PortBusy", "Could not open port {0} (already in use?)."), FText::AsNumber(Port, &FNumberFormattingOptions::DefaultNoGrouping()));
		return nullptr;
	}
	return TUniquePtr<FCollabTcpListener>(new FCollabTcpListener(Socket));
}

FCollabTcpListener::~FCollabTcpListener()
{
	DestroySocket(Socket);
}

TUniquePtr<FCollabConnection> FCollabTcpListener::Accept()
{
	bool bPending = false;
	if (!Socket || !Socket->HasPendingConnection(bPending) || !bPending)
	{
		return nullptr;
	}

	FSocket* Client = Socket->Accept(TEXT("CollabPeer"));
	if (!Client)
	{
		return nullptr;
	}

	TSharedRef<FInternetAddr> PeerAddress = GetSocketSubsystem()->CreateInternetAddr();
	Client->GetPeerAddress(*PeerAddress);
	return MakeUnique<FCollabTcpConnection>(Client, false, PeerAddress->ToString(true));
}

// ---------------------------------------------------------------------------------------------------------------------
// Relay

TUniquePtr<FCollabRelayHost> FCollabRelayHost::Connect(const FString& Address, uint16 Port, const FString& SessionCode, FText& OutError)
{
	TUniquePtr<FCollabTcpConnection> Control = FCollabTcpConnection::ConnectTo(Address, Port, OutError);
	if (!Control)
	{
		return nullptr;
	}

	const TSharedRef<FJsonObject> Register = CollabProtocol::MakeMessage(TEXT("relay_host"));
	Register->SetStringField(TEXT("code"), SessionCode);
	Register->SetNumberField(TEXT("version"), CollabProtocol::RelayVersion);
	Control->Send(CollabProtocol::ToJsonString(Register));

	TUniquePtr<FCollabRelayHost> Relay(new FCollabRelayHost());
	Relay->Control = MoveTemp(Control);
	Relay->Address = Address;
	Relay->Port = Port;
	Relay->Code = SessionCode;
	Relay->OpenedAt = Relay->LastHeard = Relay->LastPing = FPlatformTime::Seconds();
	return Relay;
}

void FCollabRelayHost::Fail(const FText& InError)
{
	State = EState::Failed;
	Error = InError;
	Control.Reset();
}

FCollabRelayHost::EState FCollabRelayHost::Update(double Now, TArray<TUniquePtr<FCollabConnection>>& OutNewGuests)
{
	if (State == EState::Failed)
	{
		return State;
	}

	const FString RelayName = FString::Printf(TEXT("%s:%d"), *Address, Port);
	TArray<FString> Messages;
	const bool bAlive = Control->Update(Messages);
	if (!Messages.IsEmpty())
	{
		LastHeard = Now;
	}

	for (const FString& Json : Messages)
	{
		FString Type;
		const TSharedPtr<FJsonObject> Message = CollabProtocol::ParseMessage(Json, Type);
		if (!Message)
		{
			continue;
		}
		if (Type == TEXT("relay_ok"))
		{
			State = EState::Open;
		}
		else if (Type == TEXT("reject"))
		{
			FString Reason;
			Message->TryGetStringField(TEXT("reason"), Reason);
			Fail(FText::Format(LOCTEXT("RelayRefused", "The relay refused the session: {0}."), FText::FromString(Reason)));
			return State;
		}
		else if (Type == TEXT("relay_guest") && State == EState::Open)
		{
			FString Ticket;
			Message->TryGetStringField(TEXT("ticket"), Ticket);
			FText ConnectError;
			TUniquePtr<FCollabTcpConnection> Link = FCollabTcpConnection::ConnectTo(Address, Port, ConnectError);
			if (!Link)
			{
				UE_LOG(LogCollabNet, Warning, TEXT("Could not open a link for a guest through the relay: %s"), *ConnectError.ToString());
				continue;
			}
			const TSharedRef<FJsonObject> Accept = CollabProtocol::MakeMessage(TEXT("relay_accept"));
			Accept->SetStringField(TEXT("code"), Code);
			Accept->SetStringField(TEXT("ticket"), Ticket);
			Link->Send(CollabProtocol::ToJsonString(Accept));
			UE_LOG(LogCollabNet, Log, TEXT("Guest arriving through the relay %s"), *RelayName);
			OutNewGuests.Add(MoveTemp(Link));
		}
	}

	if (!bAlive)
	{
		Fail(State == EState::Registering
			? FText::Format(LOCTEXT("RelayUnreachable", "Could not reach the relay {0} (server down, unknown name, wrong address in Editor Preferences, or no internet?)."), FText::FromString(RelayName))
			: FText::Format(LOCTEXT("RelayLost", "Lost the connection to the relay {0}."), FText::FromString(RelayName)));
	}
	else if (State == EState::Registering && Now - OpenedAt > RelayRegisterTimeout)
	{
		Fail(FText::Format(LOCTEXT("RelayTimeout", "The relay {0} didn't answer (server down, or a firewall blocks the port?)."), FText::FromString(RelayName)));
	}
	else if (State == EState::Open && Now - LastHeard > RelayTimeout)
	{
		Fail(FText::Format(LOCTEXT("RelaySilent", "Lost the connection to the relay {0} (no answer for 35 s)."), FText::FromString(RelayName)));
	}
	else if (State == EState::Open && Now - LastPing >= RelayPingInterval)
	{
		LastPing = Now;
		Control->Send(CollabProtocol::ToJsonString(CollabProtocol::MakeMessage(TEXT("relay_ping"))));
	}
	return State;
}

// ---------------------------------------------------------------------------------------------------------------------
// Message Bus

TSharedPtr<FCollabBusHub> FCollabBusHub::Open(const FString& SessionCode, FText& OutError)
{
	TSharedPtr<FCollabBusHub> Hub = MakeShareable(new FCollabBusHub());
	Hub->SessionCode = SessionCode;

	// Raw handler is fine: the hub owns the endpoint, so the endpoint never outlives it
	Hub->Endpoint = FMessageEndpointBuilder(TEXT("CollabPresence"))
		.Handling<FCollabBusMessage>(Hub.Get(), &FCollabBusHub::Handle)
		.WithInbox()
		.Build();

	if (!Hub->Endpoint.IsValid())
	{
		OutError = LOCTEXT("NoBus", "The Message Bus is unavailable: enable the UdpMessaging plugin.");
		return nullptr;
	}

	Hub->Endpoint->Subscribe<FCollabBusMessage>();
	return Hub;
}

FCollabBusHub::~FCollabBusHub()
{
	Endpoint.Reset();
}

void FCollabBusHub::Pump()
{
	if (Endpoint.IsValid())
	{
		Endpoint->ProcessInbox();
	}
}

void FCollabBusHub::Handle(const FCollabBusMessage& Message, const TSharedRef<IMessageContext, ESPMode::ThreadSafe>& Context)
{
	const FMessageAddress& Sender = Context->GetSender();
	if (!Endpoint.IsValid() || Sender == Endpoint->GetAddress() || !CollabProtocol::CodesMatch(Message.SessionCode, SessionCode))
	{
		return;
	}
	if (Message.Json.Len() > static_cast<int32>(CollabProtocol::MaxMessageSize))
	{
		return;
	}

	TArray<FString>* Inbox = Inboxes.Find(Sender);
	if (!Inbox)
	{
		Inbox = &Inboxes.Add(Sender);
		NewSenders.Add(Sender);
	}
	Inbox->Add(Message.Json);
}

void FCollabBusHub::Publish(const FString& Json)
{
	if (Endpoint.IsValid())
	{
		FCollabBusMessage* Envelope = FMessageEndpoint::MakeMessage<FCollabBusMessage>();
		Envelope->SessionCode = SessionCode;
		Envelope->Json = Json;
		Endpoint->Publish(Envelope);
	}
}

void FCollabBusHub::SendTo(const FMessageAddress& Address, const FString& Json)
{
	if (Endpoint.IsValid())
	{
		FCollabBusMessage* Envelope = FMessageEndpoint::MakeMessage<FCollabBusMessage>();
		Envelope->SessionCode = SessionCode;
		Envelope->Json = Json;
		// Reliable: a lost edit would silently make the levels diverge
		Endpoint->Send(Envelope, FCollabBusMessage::StaticStruct(), EMessageFlags::Reliable, nullptr, TArray<FMessageAddress>{ Address }, FTimespan::Zero(), FDateTime::MaxValue());
	}
}

TArray<FMessageAddress> FCollabBusHub::TakeNewSenders()
{
	return MoveTemp(NewSenders);
}

void FCollabBusHub::TakeMessages(const FMessageAddress& Address, TArray<FString>& OutMessages)
{
	if (TArray<FString>* Inbox = Inboxes.Find(Address))
	{
		OutMessages.Append(MoveTemp(*Inbox));
		Inbox->Reset();
	}
}

void FCollabBusHub::Forget(const FMessageAddress& Address)
{
	Inboxes.Remove(Address);
	NewSenders.Remove(Address);
}

FCollabBusConnection::FCollabBusConnection(TSharedRef<FCollabBusHub> InHub, const FMessageAddress& InAddress)
	: Hub(MoveTemp(InHub))
	, Address(InAddress)
{
}

FCollabBusConnection::~FCollabBusConnection()
{
	Hub->Forget(Address);
}

void FCollabBusConnection::Send(const FString& Json)
{
	Hub->SendTo(Address, Json);
}

bool FCollabBusConnection::Update(TArray<FString>& OutMessages)
{
	Hub->TakeMessages(Address, OutMessages);
	return true;
}

FString FCollabBusConnection::Describe() const
{
	return FString::Printf(TEXT("bus:%s"), *Address.ToString().Left(8));
}

#undef LOCTEXT_NAMESPACE
