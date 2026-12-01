// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "IMessageContext.h"
#include "IPAddress.h"

class FMessageEndpoint;
class FSocket;
struct FCollabBusMessage;
struct FIPv4Endpoint;

/** One link to one remote editor. Carries whole JSON messages; the session doesn't care about the transport. */
class FCollabConnection
{
public:
	virtual ~FCollabConnection() = default;

	/** Queues a message for the peer. */
	virtual void Send(const FString& Json) = 0;

	/** Pumps I/O and appends the complete messages received. Returns false once the link is dead. */
	virtual bool Update(TArray<FString>& OutMessages) = 0;

	/** False while a TCP connect is still in progress. */
	virtual bool IsReady() const { return true; }

	/** Bytes queued but not sent yet: lets frequent, replaceable messages be skipped on a slow link. */
	virtual int32 GetPendingBytes() const { return 0; }

	/**
	 * Graceful close: what's queued still goes out, then the link says it's done.
	 * Keep calling Update() until it returns false: closing a TCP socket with unread data sends a reset,
	 * which makes the peer drop our last message (the "bye" or the "reject").
	 */
	virtual void BeginClose() {}

	virtual FString Describe() const = 0;
};

/** Non-blocking TCP link, length-prefixed frames. Polled from the editor tick, no thread. */
class FCollabTcpConnection final : public FCollabConnection
{
public:
	/** Takes ownership of the socket. */
	FCollabTcpConnection(FSocket* InSocket, bool bInConnecting, FString InDescription);
	virtual ~FCollabTcpConnection() override;

	/** Starts a non-blocking connect. Null (and OutError) if the socket can't even be created. */
	static TUniquePtr<FCollabTcpConnection> ConnectTo(const FIPv4Endpoint& Endpoint, FText& OutError);
	/** Same, from an IPv4 address or a host name; a name is resolved in the background, the editor never waits on DNS. */
	static TUniquePtr<FCollabTcpConnection> ConnectTo(const FString& Host, uint16 Port, FText& OutError);

	virtual void Send(const FString& Json) override;
	virtual bool Update(TArray<FString>& OutMessages) override;
	virtual bool IsReady() const override { return !bConnecting && !Resolve.IsValid(); }
	virtual int32 GetPendingBytes() const override { return OutBuffer.Num(); }
	virtual void BeginClose() override { bClosing = true; }
	virtual FString Describe() const override { return Description; }

private:
	/** Filled by the DNS callback (any thread), read on the game thread. */
	struct FResolveState
	{
		FCriticalSection Lock;
		bool bDone = false;
		TSharedPtr<FInternetAddr> Address;
	};

	explicit FCollabTcpConnection(FString InDescription) : Description(MoveTemp(InDescription)) {}
	/** While resolving: once the name is known, starts the connect. False if the name doesn't resolve. */
	bool UpdateResolve();
	bool Flush();
	bool Receive(TArray<FString>& OutMessages);

	TSharedPtr<FResolveState, ESPMode::ThreadSafe> Resolve;
	uint16 ResolvePort = 0;
	FSocket* Socket = nullptr;
	bool bConnecting = false;
	bool bClosing = false;
	bool bShutdownSent = false;
	TArray<uint8> InBuffer;
	TArray<uint8> OutBuffer;
	FString Description;
};

/** Host side: accepts incoming TCP links. */
class FCollabTcpListener
{
public:
	static TUniquePtr<FCollabTcpListener> Listen(int32 Port, FText& OutError);
	~FCollabTcpListener();

	/** Next pending link, or null. */
	TUniquePtr<FCollabConnection> Accept();

private:
	explicit FCollabTcpListener(FSocket* InSocket) : Socket(InSocket) {}
	FSocket* Socket = nullptr;
};

/**
 * Host side over a relay (Relay/collab-relay.js): a control link to the relay, which announces each guest;
 * for each one we open a new outbound link that the relay pipes to that guest. Nothing listens locally,
 * so NAT and firewalls don't matter. Guest links come out as ordinary connections.
 */
class FCollabRelayHost
{
public:
	enum class EState : uint8 { Registering, Open, Failed };

	/** Starts connecting; null (and OutError) if the socket can't even be created. */
	static TUniquePtr<FCollabRelayHost> Connect(const FString& Address, uint16 Port, const FString& SessionCode, FText& OutError);

	/** Pumps the control link and appends new guest links. Once Failed, GetError() says why. */
	EState Update(double Now, TArray<TUniquePtr<FCollabConnection>>& OutNewGuests);

	FText GetError() const { return Error; }

private:
	FCollabRelayHost() = default;
	void Fail(const FText& InError);

	TUniquePtr<FCollabTcpConnection> Control;
	FString Address;
	uint16 Port = 0;
	FString Code;
	EState State = EState::Registering;
	FText Error;
	double OpenedAt = 0.0;
	double LastHeard = 0.0;
	double LastPing = 0.0;
};

/**
 * Message Bus (UdpMessaging) endpoint for one session.
 * Messages from other sessions (different code) and from ourselves are dropped here.
 */
class FCollabBusHub : public TSharedFromThis<FCollabBusHub>
{
public:
	static TSharedPtr<FCollabBusHub> Open(const FString& SessionCode, FText& OutError);
	~FCollabBusHub();

	/** Delivers what arrived since the last call into the per-sender inboxes. Call once per tick. */
	void Pump();

	/** Broadcast on the LAN (guest looking for its host). */
	void Publish(const FString& Json);
	void SendTo(const FMessageAddress& Address, const FString& Json);

	/** Senders that have no connection yet, each returned once. */
	TArray<FMessageAddress> TakeNewSenders();
	void TakeMessages(const FMessageAddress& Address, TArray<FString>& OutMessages);

	/** Drops a sender; if it talks again it shows up as new. */
	void Forget(const FMessageAddress& Address);

private:
	void Handle(const FCollabBusMessage& Message, const TSharedRef<IMessageContext, ESPMode::ThreadSafe>& Context);

	TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe> Endpoint;
	FString SessionCode;
	TMap<FMessageAddress, TArray<FString>> Inboxes;
	TArray<FMessageAddress> NewSenders;
};

class FCollabBusConnection final : public FCollabConnection
{
public:
	FCollabBusConnection(TSharedRef<FCollabBusHub> InHub, const FMessageAddress& InAddress);
	virtual ~FCollabBusConnection() override;

	virtual void Send(const FString& Json) override;
	/** The bus has no "closed" signal: dead peers are detected by the session's heartbeat timeout. */
	virtual bool Update(TArray<FString>& OutMessages) override;
	virtual FString Describe() const override;

	const FMessageAddress& GetAddress() const { return Address; }

private:
	TSharedRef<FCollabBusHub> Hub;
	FMessageAddress Address;
};
