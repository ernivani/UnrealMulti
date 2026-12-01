#pragma once

#include "CoreMinimal.h"
#include "IMessageContext.h"
#include "IPAddress.h"

class FJsonObject;
class FMessageEndpoint;
class FSocket;
struct FCollabBusMessage;
struct FIPv4Endpoint;

class FCollabConnection
{
public:
	virtual ~FCollabConnection() = default;

	virtual void Send(const FString& Json) = 0;
	void SendMessage(const TSharedRef<FJsonObject>& Message);

	virtual bool Update(TArray<FString>& OutMessages) = 0;

	virtual bool IsReady() const { return true; }

	virtual int32 GetPendingBytes() const { return 0; }

	virtual void BeginClose() {}

	virtual FString Describe() const = 0;
};

class FCollabTcpConnection final : public FCollabConnection
{
public:
	FCollabTcpConnection(FSocket* InSocket, bool bInConnecting, FString InDescription);
	virtual ~FCollabTcpConnection() override;

	static TUniquePtr<FCollabTcpConnection> ConnectTo(const FIPv4Endpoint& Endpoint, FText& OutError);
	static TUniquePtr<FCollabTcpConnection> ConnectTo(const FString& Host, uint16 Port, FText& OutError);

	virtual void Send(const FString& Json) override;
	virtual bool Update(TArray<FString>& OutMessages) override;
	virtual bool IsReady() const override { return !bConnecting && !Resolve.IsValid(); }
	virtual int32 GetPendingBytes() const override { return OutBuffer.Num(); }
	virtual void BeginClose() override { bClosing = true; }
	virtual FString Describe() const override { return Description; }

private:
	struct FResolveState
	{
		FCriticalSection Lock;
		bool bDone = false;
		TSharedPtr<FInternetAddr> Address;
	};

	explicit FCollabTcpConnection(FString InDescription) : Description(MoveTemp(InDescription)) {}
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

class FCollabTcpListener
{
public:
	static TUniquePtr<FCollabTcpListener> Listen(int32 Port, FText& OutError);
	~FCollabTcpListener();

	TUniquePtr<FCollabConnection> Accept();

private:
	explicit FCollabTcpListener(FSocket* InSocket) : Socket(InSocket) {}
	FSocket* Socket = nullptr;
};

class FCollabRelayHost
{
public:
	enum class EState : uint8 { Registering, Open, Failed };

	static TUniquePtr<FCollabRelayHost> Connect(const FString& Address, uint16 Port, const FString& SessionCode, FText& OutError);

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

class FCollabBusHub : public TSharedFromThis<FCollabBusHub>
{
public:
	static TSharedPtr<FCollabBusHub> Open(const FString& SessionCode, FText& OutError);
	~FCollabBusHub();

	void Pump();

	void Publish(const FString& Json);
	void SendTo(const FMessageAddress& Address, const FString& Json);

	TArray<FMessageAddress> TakeNewSenders();
	void TakeMessages(const FMessageAddress& Address, TArray<FString>& OutMessages);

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
	virtual bool Update(TArray<FString>& OutMessages) override;
	virtual FString Describe() const override;

	const FMessageAddress& GetAddress() const { return Address; }

private:
	TSharedRef<FCollabBusHub> Hub;
	FMessageAddress Address;
};
