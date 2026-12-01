// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/UObjectGlobals.h"

class AActor;
class FJsonObject;
class FJsonValue;
class FTransactionObjectEvent;
class ULevel;
class UPackage;
class UWorld;

/**
 * Keeps the level identical on every editor of the session.
 *
 * Capture: every editor transaction (gizmo, Details panel, spawn, delete, undo, redo) is observed through
 * FCoreUObjectDelegates::OnObjectTransacted and turned into ops. Selected actors are also polled each tick so a drag is
 * seen live, before its transaction ends.
 *
 * Ops (JSON objects in an "edit" or "resync" message):
 *   move     { path, loc, rot, scale }          live drag, no undo entry
 *   props    { path, props: { name: text } }    property values as exported text
 *   spawn    { path, level, name, t3d }          create or replace an actor (editor copy/paste format)
 *   delete   { path }
 *   unsynced { path }                           a change we can't send (too big), the peer is warned
 *
 * Remote ops are applied inside one undo transaction and never echoed back. Only actors of the editor world's levels
 * can be touched: a peer can't reach assets, other worlds or editor objects.
 *
 * While a Play In Editor session runs here, each applied op is replayed on the matching actor of the play world too
 * (same level, same name), so a playtester sees the others' edits live. That replay is outside the undo history.
 */
class FCollabLevelSync
{
public:
	FCollabLevelSync();
	~FCollabLevelSync();

	/** Start/stop observing local edits. */
	void SetCapturing(bool bInCapturing);
	bool IsCapturing() const { return bCapturing; }

	/** Polls selected actors for live moves. Call every send interval. */
	void PollSelectedActors(const TArray<AActor*>& SelectedActors);

	/** Ops gathered since the last call. */
	TArray<TSharedPtr<FJsonValue>> TakeOps();

	struct FApplyResult
	{
		int32 Applied = 0;
		int32 Unresolved = 0;
		TArray<FString> Unsynced;
	};
	/** Applies a peer's ops. Author goes into the undo entry name. */
	FApplyResult ApplyOps(const TArray<TSharedPtr<FJsonValue>>& Ops, const FString& Author);

	/** Order-independent hash of the level (class + transform of every synced actor). */
	static void ComputeFingerprint(UWorld* World, uint64& OutHash, int32& OutCount);
	/** Same, per actor, to find what differs. */
	static TMap<FString, uint32> ComputeActorHashes(UWorld* World);
	/** Host side: ops that turn a guest's level (given by its hashes) into ours. */
	TArray<TSharedPtr<FJsonValue>> BuildResyncOps(UWorld* World, const TMap<FString, uint32>& GuestHashes);

	/** Guest side: only the host may save the session's level while connected. */
	void LockSaving(UWorld* World);
	void UnlockSaving();
	bool IsSavingLocked() const { return LockedPackagePrefixes.Num() > 0; }

	/** Is this actor part of what we sync (editor world, not transient, not a builder brush)? */
	static bool IsSyncedActor(const AActor* Actor, const UWorld* World, bool bAllowGarbage = false);

	static UWorld* GetEditorWorld();

	/** The play world (PIE/Simulate) actor matching an editor actor (same level, same name), or null. */
	static AActor* FindPlayCounterpart(const AActor* EditorActor);

	/** Exposed for tests. */
	static FString ExportActor(AActor* Actor);
	static TSharedPtr<FJsonObject> MakeSpawnOp(AActor* Actor);

private:
	void OnObjectTransacted(UObject* Object, const FTransactionObjectEvent& Event);
	bool CanSavePackage(UPackage* Package, const FString& Filename, FOutputDevice* Error);

	bool ApplyMove(const FJsonObject& Op);
	bool ApplyProps(const FJsonObject& Op);
	bool ApplySpawn(const FJsonObject& Op);
	bool ApplyDelete(const FJsonObject& Op);

	/** Resolves a path to an object owned by a synced actor of the editor world, or null. */
	static UObject* ResolveSyncedObject(const FString& Path, AActor** OutActor = nullptr);
	/** Frees an actor name in a level (renames the current holder away and destroys it if alive). */
	static void FreeActorName(ULevel* Level, FName Name);

	void RememberTransform(const AActor* Actor);

	/** Replays on the play world what was just applied to the editor world; run after the undo transaction closes. */
	TArray<TFunction<void()>> PlayWorldMirrors;

	bool bCapturing = false;
	bool bApplying = false;
	FDelegateHandle TransactedHandle;

	// Pending local changes, flushed by TakeOps()
	TArray<TSharedPtr<FJsonValue>> PendingMoves;
	TMap<FString, TWeakObjectPtr<AActor>> PendingSpawns;
	TSet<FString> PendingDeletes;
	TMap<FString, TPair<TWeakObjectPtr<UObject>, TSet<FName>>> PendingProps;

	/** Last transform sent or received per actor, so a received move is never echoed back. */
	TMap<FString, FTransform> KnownTransforms;

	// Save lock (guest)
	TArray<FString> LockedPackagePrefixes;
	FCoreUObjectDelegates::FIsPackageOKToSaveDelegate PreviousSaveCheck;
};
