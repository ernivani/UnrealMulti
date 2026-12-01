#pragma once

#include "CoreMinimal.h"
#include "Session/CollabLevelSync.h"
#include "UI/CollabSettings.h"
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
class UMaterialInstanceDynamic;
class UPrimitiveComponent;
class UTextRenderComponent;
class UWorld;

enum class ECollabPlayMode : uint8
{
	None,
	PlayInEditor,
	Simulate,
};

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
	ECollabPlayMode PlayMode = ECollabPlayMode::None;
};

class FCollabSession : public FTickableEditorObject
{
public:
	enum class EPhase : uint8 { Idle, Hosting, Joining, Joined };
	enum class EStatusKind : uint8 { Info, Ok, Warning, Error };

	FCollabSession();
	virtual ~FCollabSession() override;

	bool Host();
	bool Join(const FString& InviteLink);
	void Leave(const FText& Reason = FText::GetEmpty(), EStatusKind ReasonKind = EStatusKind::Info);

	EPhase GetPhase() const { return Phase; }
	bool IsIdle() const { return Phase == EPhase::Idle; }
	bool IsInSession() const { return Phase == EPhase::Hosting || Phase == EPhase::Joined; }
	FText GetStatusText() const { return StatusText; }
	EStatusKind GetStatusKind() const { return StatusKind; }
	FString GetInviteLink() const;

	TArray<FCollabParticipantInfo> GetParticipants() const;
	uint32 GetRosterVersion() const { return RosterVersion; }
	static FLinearColor GetParticipantColor(int32 ParticipantId);

	bool IsSavingLocked() const { return LevelSync.IsSavingLocked(); }
	bool IsLevelDiverged() const { return bDiverged; }
	bool IsResyncPending() const { return bResyncPending; }
	bool CanResync() const { return Phase == EPhase::Joined && bSyncEdits && !bResyncPending && IsOnHostLevel(); }
	void RequestResync();
	FText GetEditWarning() const { return EditWarning; }

	void Follow(int32 ParticipantId);
	void StopFollowing();
	int32 GetFollowedId() const { return FollowedId; }
	void GoTo(int32 ParticipantId) const;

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

		TArray<FString> SelectionPaths;
		TArray<TWeakObjectPtr<AActor>> SelectedActors;
		int32 Unresolved = 0;

		int32 FollowingId = INDEX_NONE;
		bool bDiverged = false;
		ECollabPlayMode PlayMode = ECollabPlayMode::None;

		TWeakObjectPtr<ACameraActor> Camera;
		TWeakObjectPtr<UTextRenderComponent> Label;
		TStrongObjectPtr<UMaterialInstanceDynamic> Material;
		bool bCameraSpawned = false;
		TSharedPtr<FCollabAvatar> Avatar;
	};

	struct FGuestLink
	{
		TUniquePtr<FCollabConnection> Connection;
		int32 Id = INDEX_NONE;
		double OpenedAt = 0.0;
		double LastHeard = 0.0;
	};

	void SetStatus(const FText& Text, EStatusKind Kind);
	void EnterIdle();
	bool HasRecipients() const;
	bool IsOnHostLevel() const;

	void TickHost(double Now);
	void TickRelay(double Now);
	void AddGuestLink(TUniquePtr<FCollabConnection> Connection, double Now);
	void HandleGuestMessage(int32 LinkIndex, const FString& Json);
	void AcceptGuest(FGuestLink& Link, const FJsonObject& Hello);
	void RejectGuest(FGuestLink& Link, const TCHAR* Kind, const FString& Reason);
	void DropGuest(int32 LinkIndex, const FText& Reason);
	void AnswerResyncRequest(FGuestLink& Link, const FJsonObject& Request);
	void SendFingerprint(double Now);
	TSharedRef<FJsonObject> MakeRoster() const;
	TSharedRef<FJsonObject> MakeWelcome(int32 GuestId) const;

	void TickJoining(double Now);
	void LookForBusHost(double Now);
	void TickJoined(double Now);
	bool HandleHostMessages(const TArray<FString>& Messages);
	void HandleHostMessage(const FString& Json);
	void OnWelcome(const FJsonObject& Message);
	void ApplyRoster(const FJsonObject& Message);
	void OnFingerprint(const FJsonObject& Message);

	void SendToHost(const TSharedRef<FJsonObject>& Message);
	void SendToGuest(FGuestLink& Link, const TSharedRef<FJsonObject>& Message);
	void SendToGuests(const TSharedRef<FJsonObject>& Message, int32 ExceptId = INDEX_NONE, bool bSkipSlowLinks = false);
	void SendToEveryone(const TSharedRef<FJsonObject>& Message, bool bSkipSlowLinks = false);
	void SendOps(const TCHAR* Type, const TArray<TSharedPtr<FJsonValue>>& Ops, FGuestLink* OnlyTo = nullptr);
	void Retire(TUniquePtr<FCollabConnection> Connection);
	void PumpRetired(double Now);

	void ResetLocalSendState();
	void SendLocalState(double Now);
	void SendLocalAvatar(double Now);

	FParticipant& AddParticipant(int32 Id, const FString& Name, const FString& Level);
	void RemoveParticipant(int32 Id);
	void ApplyState(FParticipant& Participant, const FJsonObject& Message);
	void ApplyEdit(const FJsonObject& Message, int32 AuthorId);
	void ApplyAvatar(FParticipant& Participant, const FJsonObject& Message);
	TSharedRef<FJsonObject> MakeFullState(const FParticipant& Participant) const;

	void UpdateParticipantVisuals(FParticipant& Participant);
	void UpdateAllParticipantVisuals();
	void UpdateCameraActor(FParticipant& Participant, UWorld* World);
	void DrawViewFrustum(const FParticipant& Participant, UWorld* World) const;
	void DestroyParticipantVisuals(FParticipant& Participant);
	void RefreshHighlights();
	void ClearHighlights();
	void UpdateLabels();
	void TickAvatars(float DeltaTime, double Now);
	void FollowTick(float DeltaTime);
	void OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources);

	static UWorld* GetEditorWorld();
	static FString GetLocalLevelName();
	static ECollabPlayMode GetLocalPlayMode();
	static FText MakeLabelText(const FParticipant& Participant);
	static FString GetLocalIp();
	static FString SanitizeName(const FString& Name);

	EPhase Phase = EPhase::Idle;
	ECollabTransport Transport = ECollabTransport::Direct;
	FText StatusText;
	EStatusKind StatusKind = EStatusKind::Info;
	double PhaseStartTime = 0.0;

	int32 LocalId = 0;
	FString LocalName;
	FString SessionCode;
	bool bSyncEdits = true;
	FString HostAddress;
	int32 HostPort = 0;

	TUniquePtr<FCollabTcpListener> Listener;
	TUniquePtr<FCollabRelayHost> RelayHost;
	bool bRelayOpen = false;
	TArray<FGuestLink> Guests;
	int32 NextGuestId = 1;

	TUniquePtr<FCollabConnection> HostLink;
	TSharedPtr<FCollabBusHub> BusHub;
	double HostLastHeard = 0.0;
	double LastHelloTime = 0.0;
	bool bHelloSent = false;

	TArray<TPair<TUniquePtr<FCollabConnection>, double>> Retired;

	TMap<int32, FParticipant> Participants;
	uint32 RosterVersion = 0;
	FCollabLevelSync LevelSync;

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
	bool bPlayModeSent = false;
	ECollabPlayMode LastSentPlayMode = ECollabPlayMode::None;
	FString LastSentLevel;

	int32 MismatchStreak = 0;
	bool bDiverged = false;
	bool bResyncPending = false;
	FText EditWarning;

	int32 FollowedId = INDEX_NONE;
	TMap<TWeakObjectPtr<UPrimitiveComponent>, FColor> AppliedHighlights;
	TWeakObjectPtr<UWorld> DrawnWorld;
	FDelegateHandle WorldCleanupHandle;
};
