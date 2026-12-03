#pragma once

#include "CoreMinimal.h"

class AActor;
class FJsonObject;
class UTextRenderComponent;
class UWorld;

class FCollabPlayWorldSync
{
public:
	~FCollabPlayWorldSync();

	bool CaptureLocal(FJsonObject& OutMessage, bool bFull);
	void ResetCapture();

	void ApplyRemote(int32 ParticipantId, const FString& ParticipantName, const FJsonObject& Message);
	void ForgetParticipant(int32 ParticipantId);
	void Reset();

	void Tick(float DeltaTime);
	void SetLocalId(int32 InLocalId) { LocalId = InLocalId; }

private:
	struct FPart
	{
		FString Mesh;
		TArray<FString> Materials;
		FTransform Relative;
	};

	struct FSpawned
	{
		FTransform Transform;
		TArray<FPart> Parts;
	};

	struct FRemoteState
	{
		FString Name;
		TMap<FString, FTransform> Moved;
		TMap<FString, int32> Claims;
		TSet<FString> Gone;
		TMap<FString, FSpawned> Spawned;
	};

	struct FDriven
	{
		TWeakObjectPtr<AActor> Actor;
		FTransform Target;
		bool bRestoreSimulation = false;
	};

	UWorld* GetTargetWorld() const;
	void ApplyAll();
	void ApplyMoved(FRemoteState& State, const FString& Path);
	void ApplyGone(const FString& Path);
	void ApplySpawned(const FString& Key, const FString& Name, const FSpawned& Spawned);
	void Unapply(const FString& Key);
	void ClearApplied();
	AActor* SpawnProxy(UWorld* World, const TArray<FPart>& Parts, const FTransform& Transform, const FString& Label) const;

	static TArray<FPart> DescribeParts(const AActor* Actor);
	static AActor* FindEditorActor(const FString& Path);
	static AActor* FindEditorCounterpart(const AActor* PlayActor);
	bool ShouldSend(const AActor* Actor) const;
	bool AcceptClaim(const FString& Path, int32 Claim, int32 SenderId);
	void ClaimTouchedObjects(UWorld* PlayWorld);
	void MarkDirty(AActor* Actor, const FString& Key, const FString& Text, bool bOwnedByProxy);
	void ClearDirty(const FString& Key);
	void PlaceDirtyLabels();
	void WatchDestroyed(UWorld* PlayWorld);
	void OnPlayActorDestroyed(AActor* Actor);

	TMap<FString, FTransform> SentMoved;
	TSet<FString> SentGone;
	TMap<FString, FTransform> SentSpawned;
	TSet<FString> DestroyedPaths;
	TWeakObjectPtr<UWorld> WatchedWorld;
	FDelegateHandle DestroyedHandle;

	TMap<int32, FRemoteState> Remote;

	TWeakObjectPtr<UWorld> AppliedWorld;
	TMap<FString, FDriven> Driven;
	TMap<FString, TWeakObjectPtr<AActor>> Proxies;
	TMap<FString, TWeakObjectPtr<AActor>> HiddenOriginals;

	int32 LocalId = 0;
	TMap<FString, int32> Claims;
	TMap<FString, TWeakObjectPtr<AActor>> TintedActors;
	TMap<FString, TWeakObjectPtr<AActor>> DirtyMarkers;
	TMap<FString, TWeakObjectPtr<UTextRenderComponent>> DirtyLabels;
};
