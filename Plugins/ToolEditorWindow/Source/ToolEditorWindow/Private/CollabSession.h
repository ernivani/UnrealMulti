// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "CollabLevelSync.h"
#include "TickableEditorObject.h"
#include "UObject/StrongObjectPtr.h"

class AActor;
class ACameraActor;
class FCollabAvatar;
class FCollabBusHub;
class FCollabConnection;
class FCollabRelayHost;
class FCollabTcpListener;
class FJsonObject;
class FJsonValue;
class FLevelEditorViewportClient;
class UMaterialInstanceDynamic;
class UPrimitiveComponent;
class UTextRenderComponent;
class UWorld;

/** Whether an editor is playing its level (sent as "play" in state messages). */
enum class ECollabPlayMode : uint8
{
	None = 0,
	PlayInEditor = 1,
	Simulate = 2,
};

/** What the panel shows about one other participant. */
struct FCollabParticipantInfo
{
	int32 Id = 0;
	FString Name;
	FLinearColor Color = FLinearColor::White;
	int32 SelectionCount = 0;
	int32 UnresolvedCount = 0;
	bool bIsHost = false;
	bool bFollowsMe = false;
	bool bOnOtherLevel = false;
	bool bDiverged = false;
	bool bHasCamera = false;
	/** In Play In Editor or Simulate right now. */
	ECollabPlayMode PlayMode = ECollabPlayMode::None;
};

/**
 * A collaboration session between up to 8 editors: one host, guests connected to it.
 * The host relays every guest's presence (camera, selection) and level edits to the other guests.
 * Transport is TCP or Unreal's Message Bus (see FCollabConnection), the level work is FCollabLevelSync.
 */
class FCollabSession : public FTickableEditorObject
{
public:
	enum class EPhase : uint8
	{
		Idle,
		Hosting,	// session open, 0..7 guests
		Joining,	// guest: connecting / waiting for welcome
		Joined		// guest: in the session
	};

	enum class EStatusKind : uint8 { Info, Ok, Warning, Error };

	FCollabSession();
	virtual ~FCollabSession() override;

	/** Opens a session with the user's settings (port, transport, edit sync). On failure the status says why. */
	bool Host();
	/** Joins from an invite link; the link tells the transport. On failure the status says why. */
	bool Join(const FString& InviteLink);
	/** Leaves (or closes, for the host) the session and tells the others. */
	void Leave(const FText& Reason = FText::GetEmpty(), EStatusKind ReasonKind = EStatusKind::Info);

	EPhase GetPhase() const { return Phase; }
	bool IsIdle() const { return Phase == EPhase::Idle; }
	bool IsInSession() const { return Phase == EPhase::Hosting || Phase == EPhase::Joined; }
	FText GetStatusText() const { return StatusText; }
	EStatusKind GetStatusKind() const { return StatusKind; }
	FString GetInviteLink() const;
	bool IsUsingMessageBus() const { return bMessageBus; }
	bool IsUsingRelay() const { return bRelay; }

	TArray<FCollabParticipantInfo> GetParticipants() const;
	/** Changes whenever someone joins or leaves, so the panel knows when to rebuild its list. */
	uint32 GetRosterVersion() const { return RosterVersion; }

	bool IsSyncingEdits() const { return IsInSession() && bSyncEdits; }
	bool IsSavingLocked() const { return LevelSync.IsSavingLocked(); }
	/** Guest: our level no longer matches the host's. */
	bool IsLevelDiverged() const { return bDiverged; }
	bool CanResync() const { return Phase == EPhase::Joined && bSyncEdits && !bResyncPending; }
	bool IsResyncPending() const { return bResyncPending; }
	void RequestResync();
	/** Last edit that couldn't be synchronized, if any. */
	FText GetEditWarning() const { return EditWarning; }

	void Follow(int32 ParticipantId);
	void StopFollowing();
	int32 GetFollowedId() const { return FollowedId; }
	void GoTo(int32 ParticipantId) const;

	static FLinearColor GetParticipantColor(int32 ParticipantId);

	// FTickableEditorObject
	virtual void Tick(float DeltaTime) override;
	virtual ETickableTickType GetTickableTickType() const override { return ETickableTickType::Always; }
	virtual TStatId GetStatId() const override;

private:
	struct FParticipant
	{
		int32 Id = 0;
		FString Name;
		FString Level;
		double LastHeard = 0.0;

		bool bHasCamera = false;
		FVector CamLocation = FVector::ZeroVector;
		FRotator CamRotation = FRotator::ZeroRotator;
		float Fov = 90.f;
		int32 FollowingId = INDEX_NONE;
		bool bDiverged = false;
		ECollabPlayMode PlayMode = ECollabPlayMode::None;
		/** Their player character while they playtest, replayed in our level. */
		TSharedPtr<FCollabAvatar> Avatar;

		TArray<FString> SelectionPaths;
		TArray<TWeakObjectPtr<AActor>> SelectedActors;
		int32 Unresolved = 0;

		// Viewport visuals: transient, never saved
		TWeakObjectPtr<ACameraActor> Camera;
		TWeakObjectPtr<UTextRenderComponent> Label;
		bool bCameraSpawned = false;	// spawned by us: if it's gone, the user deleted it
		TStrongObjectPtr<UMaterialInstanceDynamic> Material;
	};

	/** Host side: one connected (or connecting) guest. */
	struct FGuestLink
	{
		TUniquePtr<FCollabConnection> Connection;
		int32 Id = INDEX_NONE;	// assigned once its hello is accepted
		double OpenedAt = 0.0;
		double LastHeard = 0.0;
	};

	void SetStatus(const FText& Text, EStatusKind Kind);
	void EnterIdle();

	// Transport
	void TickHost(double Now);
	void TickJoining(double Now);
	void TickJoined(double Now);
	void SendToHost(const TSharedRef<FJsonObject>& Message);
	void SendToGuests(const TSharedRef<FJsonObject>& Message, int32 ExceptId = INDEX_NONE);
	/** For frequent messages the next one replaces: skipped on links that are already behind. */
	void SendToGuestsIfKeepingUp(const TSharedRef<FJsonObject>& Message, int32 ExceptId = INDEX_NONE);
	void SendToGuest(FGuestLink& Link, const TSharedRef<FJsonObject>& Message);
	void SendOps(const TCHAR* Type, const TArray<TSharedPtr<FJsonValue>>& Ops, FGuestLink* OnlyTo);
	void DropGuest(int32 LinkIndex, const FText& Reason);
	/** Lets a connection deliver its last message before it goes away. */
	void Retire(TUniquePtr<FCollabConnection> Connection);
	void PumpRetired(double Now);

	// Host message handling
	void HandleGuestMessage(int32 LinkIndex, const FString& Json);
	void AcceptGuest(FGuestLink& Link, const FJsonObject& Hello);
	void RejectGuest(FGuestLink& Link, const TCHAR* Kind, const FString& Reason);
	TSharedRef<FJsonObject> MakeRoster() const;

	// Guest message handling
	void HandleHostMessage(const FString& Json);
	void ApplyRoster(const FJsonObject& Message);

	// Shared
	void ApplyState(FParticipant& Participant, const FJsonObject& Message);
	void ApplyEdit(const FJsonObject& Message, int32 AuthorId);
	TSharedRef<FJsonObject> MakeFullState(const FParticipant& Participant) const;
	void SendLocalState(double Now);
	/** While we playtest: our character's pose for the others. */
	void SendLocalAvatar(double Now);
	void ApplyAvatar(FParticipant& Participant, const FJsonObject& Message);
	void TickAvatars(float DeltaTime, double Now);
	void ResetLocalSendState();
	void OnFingerprint(const FJsonObject& Message);
	FParticipant& AddParticipant(int32 Id, const FString& Name, const FString& Level);
	void RemoveParticipant(int32 Id);

	// Visuals
	void UpdateParticipantVisuals(FParticipant& Participant);
	void DestroyParticipantVisuals(FParticipant& Participant);
	void UpdateCameraActor(FParticipant& Participant, UWorld* World);
	void RefreshHighlights();
	void ClearHighlights();
	void FollowTick(float DeltaTime);
	/** Names face the local view and scale with distance so they stay readable. */
	void UpdateLabels();
	void OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources);

	static UWorld* GetEditorWorld();
	static FString GetLocalLevelName();
	static ECollabPlayMode GetLocalPlayMode();
	/** Name above the camera, with "playing" while they're in PIE. */
	static FText MakeLabelText(const FParticipant& Participant);
	static FLevelEditorViewportClient* GetActiveViewportClient();
	static FString GetLocalIp();
	static FString SanitizeName(const FString& Name);

	EPhase Phase = EPhase::Idle;
	FText StatusText;
	EStatusKind StatusKind = EStatusKind::Info;

	int32 LocalId = 0;
	FString LocalName;
	FString SessionCode;
	bool bMessageBus = false;
	/** Host or guest going through a relay server; HostIp/HostPort are then the relay's. */
	bool bRelay = false;
	bool bSyncEdits = true;
	FString HostIp;
	int32 HostPort = 0;
	double PhaseStartTime = 0.0;

	// Host
	TUniquePtr<FCollabTcpListener> Listener;
	TUniquePtr<FCollabRelayHost> RelayHost;
	/** The relay registered our code: the link can be shared. */
	bool bRelayOpen = false;
	TArray<FGuestLink> Guests;
	int32 NextGuestId = 1;

	// Guest
	TUniquePtr<FCollabConnection> HostLink;
	TSharedPtr<FCollabBusHub> BusHub;
	double HostLastHeard = 0.0;
	double LastHelloTime = 0.0;
	bool bHelloSent = false;

	/** Connections finishing a graceful close, with their deadline. */
	TArray<TPair<TUniquePtr<FCollabConnection>, double>> Retired;

	TMap<int32, FParticipant> Participants;
	uint32 RosterVersion = 0;

	FCollabLevelSync LevelSync;

	// What we last told the others, to only send changes
	double LastSendTime = 0.0;
	double LastHeartbeatTime = 0.0;
	double LastFingerprintTime = 0.0;
	double LastAvatarSendTime = 0.0;
	bool bCameraSent = false;
	FVector LastSentCamLocation = FVector::ZeroVector;
	FRotator LastSentCamRotation = FRotator::ZeroRotator;
	float LastSentFov = 0.f;
	bool bSelectionSent = false;
	TArray<FString> LastSentSelection;
	int32 LastSentFollow = -2;
	bool bLastSentDiverged = false;
	ECollabPlayMode LastSentPlayMode = ECollabPlayMode::None;
	bool bPlayModeSent = false;
	FString LastSentLevel;

	// Divergence (guest)
	int32 MismatchStreak = 0;
	bool bDiverged = false;
	bool bResyncPending = false;
	FText EditWarning;

	int32 FollowedId = INDEX_NONE;
	TMap<TWeakObjectPtr<UPrimitiveComponent>, FColor> AppliedHighlights;
	TWeakObjectPtr<UWorld> DrawnWorld;

	FDelegateHandle WorldCleanupHandle;
};
