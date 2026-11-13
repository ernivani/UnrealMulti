// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "IMessageContext.h"
#include "TickableEditorObject.h"
#include "UObject/StrongObjectPtr.h"

class AActor;
class ACameraActor;
class APlayerController;
class UCanvas;
class FJsonObject;
class FJsonValue;
class FLevelEditorViewportClient;
class FMessageEndpoint;
struct FCollabBusMessage;
class FSocket;
class UMaterialInstanceDynamic;
class UPrimitiveComponent;
class UStaticMeshComponent;
class UWorld;

/**
 * One-to-one editor presence session.
 * Two transports carry the same JSON messages:
 *   - TCP: direct socket, link udcollab://ip:port/CODE
 *   - Message Bus: Unreal's UdpMessaging, editors find each other on the LAN, link udcollab://bus/CODE
 * Each side shares its viewport camera and actor selection; nothing in the level is modified.
 *
 * Wire format: [uint32 little-endian length][UTF-8 JSON], messages:
 *   hello   (guest -> host) { type, code, name, level }
 *   welcome (host -> guest) { type, name, level }
 *   reject  (host -> guest) { type, reason }
 *   bye     (both)          { type }
 *   state   (both, ~10 Hz)  { type, cam: { loc, rot, fov }, sel: [actor paths], moves?: [{ path, loc, rot, scale }] }
 *
 * Moves: each side sends the new transform of its selected actors when they change, the other side applies it.
 */
class FCollabSession : public FTickableEditorObject
{
public:
	enum class EState : uint8
	{
		Idle,
		Hosting,		// listening, no guest yet
		Connecting,		// guest: TCP connect in progress
		Handshaking,	// socket open, waiting for hello/welcome
		Connected
	};

	enum class EStatusKind : uint8 { Info, Ok, Warning, Error };

	FCollabSession();
	virtual ~FCollabSession() override;

	/** Starts hosting, over TCP on Port or over the Message Bus (bUseMessageBus). On failure, the status explains why. */
	bool Host(int32 Port);

	/** Parses an invite link and starts connecting; the link tells which transport to use. On failure, the status explains why. */
	bool Join(const FString& InviteLink);

	/** Closes every socket and goes back to Idle. Reason, if any, becomes the status message. */
	void Disconnect(const FText& Reason = FText::GetEmpty(), EStatusKind ReasonKind = EStatusKind::Info);

	/** Moves the local viewport to where the peer is looking. */
	void GoToPeerCamera() const;

	/** While following, our viewport rides along with the peer's view. Selecting the peer's camera only shows Unreal's preview inset. */
	bool IsFollowingPeer() const;
	void SetFollowPeer(bool bFollow);
	bool IsPeerFollowingMe() const { return bPeerIsFollowingMe; }

	EState GetState() const { return State; }
	FText GetStatusText() const { return StatusText; }
	EStatusKind GetStatusKind() const { return StatusKind; }
	FString GetInviteLink() const;
	const FString& GetPeerName() const { return PeerName; }
	int32 GetPeerSelectionCount() const { return PeerSelectedActors.Num(); }
	int32 GetPeerUnresolvedCount() const { return PeerUnresolvedCount; }
	bool HasLevelMismatch() const { return bLevelMismatch; }
	const FString& GetPeerLevel() const { return PeerLevel; }

	/** Name shown to the peer. */
	FString LocalName;

	/** Host over Unreal's Message Bus instead of a TCP port. Guests follow whatever the link says. */
	bool bUseMessageBus = false;

	bool IsUsingMessageBus() const { return bBusSession; }

	/** Color of the peer's camera and selection, taken from the editor theme. */
	static FLinearColor GetPeerColor();

	// FTickableEditorObject
	virtual void Tick(float DeltaTime) override;
	virtual ETickableTickType GetTickableTickType() const override { return ETickableTickType::Always; }
	virtual TStatId GetStatId() const override;

private:
	void SetStatus(const FText& Text, EStatusKind Kind);

	void AcceptPendingConnection(double Now);
	void UpdateConnecting(double Now);
	void HandlePeerLost(const FText& Reason);

	bool TickTcp(double Now);
	bool TickBus(double Now);
	bool OpenBusEndpoint();
	void HandleBusMessage(const FCollabBusMessage& Message, const TSharedRef<IMessageContext, ESPMode::ThreadSafe>& Context);

	/** Sends a JSON message to the peer over the active transport. */
	void SendJson(const TSharedRef<FJsonObject>& Message);
	void QueueMessage(const TSharedRef<FJsonObject>& Message);
	bool FlushOutgoing();
	bool ReceiveIncoming();
	void HandleMessage(const FString& Json);
	void DispatchMessage(const FString& Type, const FJsonObject& Message);
	void HandleHello(const FJsonObject& Message);
	void HandleWelcome(const FJsonObject& Message);
	void HandleState(const FJsonObject& Message);
	void ApplyRemoteMoves(const TArray<TSharedPtr<FJsonValue>>& Moves);

	void SendHello();
	void SendWelcome();
	void SendState();
	void EnterConnected(const FString& InPeerName, const FString& InPeerLevel);

	void DrawPeer();
	void ClearDrawing();
	void UpdatePeerCameraActor(UWorld* World);
	void DestroyPeerCameraActor();
	bool IsPeerCameraDeleted() const { return bPeerCameraSpawned && !PeerCameraActor.IsValid(); }
	void FollowPeer(float DeltaTime);
	void DrawPeerLabel(UCanvas* Canvas, APlayerController* PlayerController);
	void ApplySelectionHighlight();
	void ClearSelectionHighlight();
	void OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources);
	void ResetPeer();

	static UWorld* GetEditorWorld();
	static FString GetLocalLevelName();
	static FLevelEditorViewportClient* GetActiveViewportClient();

	EState State = EState::Idle;
	FText StatusText;
	EStatusKind StatusKind = EStatusKind::Info;

	// TCP transport
	FSocket* ListenSocket = nullptr;	// host only
	FSocket* Socket = nullptr;			// connection to the peer

	// Message Bus transport
	bool bBusSession = false;
	TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe> BusEndpoint;
	FMessageAddress PeerAddress;
	double LastHelloTime = 0.0;

	TArray<uint8> InBuffer;
	TArray<uint8> OutBuffer;

	bool bIsHost = false;
	int32 HostPort = 0;
	FString HostIp;
	FString SessionCode;
	FString RemoteAddress;	// guest: "ip:port" we connect to

	double StateStartTime = 0.0;
	double LastReceiveTime = 0.0;
	double LastSendTime = 0.0;

	// Peer presence
	FString PeerName;
	FString PeerLevel;
	bool bLevelMismatch = false;
	FVector PeerCamLocation = FVector::ZeroVector;
	FRotator PeerCamRotation = FRotator::ZeroRotator;
	float PeerCamFov = 90.f;
	TArray<FString> PeerSelectionPaths;

	/** Last transform sent or received per actor path, so a received move is never echoed back. */
	TMap<FString, FTransform> KnownTransforms;
	TArray<TWeakObjectPtr<AActor>> PeerSelectedActors;
	int32 PeerUnresolvedCount = 0;

	// Viewport visuals (transient, never saved with the level)
	TWeakObjectPtr<UWorld> DrawnWorld;
	TWeakObjectPtr<ACameraActor> PeerCameraActor;		// transient, selectable (preview inset), movement locked
	bool bFollowingPeer = false;
	bool bPeerCameraSpawned = false;					// spawned and not destroyed by us: if it's gone, the user deleted it
	TStrongObjectPtr<UMaterialInstanceDynamic> PeerCameraMaterial;
	FDelegateHandle DebugDrawHandle;
	bool bPeerIsFollowingMe = false;
	TArray<TWeakObjectPtr<UPrimitiveComponent>> HighlightedComponents;
	FDelegateHandle WorldCleanupHandle;
};
