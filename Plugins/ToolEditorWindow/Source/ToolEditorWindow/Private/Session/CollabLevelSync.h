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

class FCollabLevelSync
{
public:
	struct FApplyResult
	{
		int32 Applied = 0;
		int32 Unresolved = 0;
		TArray<FString> Unsynced;
		TArray<TWeakObjectPtr<AActor>> EditedActors;
	};

	FCollabLevelSync();
	~FCollabLevelSync();

	void SetCapturing(bool bInCapturing);
	bool IsCapturing() const { return bCapturing; }
	void PollSelectedActors(const TArray<AActor*>& SelectedActors);
	TArray<TSharedPtr<FJsonValue>> TakeOps();

	FApplyResult ApplyOps(const TArray<TSharedPtr<FJsonValue>>& Ops, const FString& Author);

	static void ComputeFingerprint(UWorld* World, uint64& OutHash, int32& OutCount);
	static TMap<FString, uint32> ComputeActorHashes(UWorld* World);
	TArray<TSharedPtr<FJsonValue>> BuildResyncOps(UWorld* World, const TMap<FString, uint32>& GuestHashes);

	void LockSaving(UWorld* World);
	void UnlockSaving();
	bool IsSavingLocked() const { return LockedPackagePrefixes.Num() > 0; }

	static UWorld* GetEditorWorld();
	static bool IsSyncedActor(const AActor* Actor, const UWorld* World, bool bAllowGarbage = false);
	static AActor* FindPlayCounterpart(const AActor* EditorActor);
	static FString ExportActor(AActor* Actor);
	static TSharedPtr<FJsonObject> MakeSpawnOp(AActor* Actor);

private:
	void OnObjectTransacted(UObject* Object, const FTransactionObjectEvent& Event);
	void RememberTransform(const AActor* Actor);

	bool ApplyMove(const FJsonObject& Op);
	bool ApplyProps(const FJsonObject& Op);
	bool ApplySpawn(const FJsonObject& Op);
	bool ApplyDelete(const FJsonObject& Op);

	bool CanSavePackage(UPackage* Package, const FString& Filename, FOutputDevice* Error);

	static UObject* ResolveSyncedObject(const FString& Path, AActor** OutActor = nullptr);
	static void FreeActorName(ULevel* Level, FName Name);

	bool bCapturing = false;
	bool bApplying = false;
	FDelegateHandle TransactedHandle;

	TArray<TSharedPtr<FJsonValue>> PendingMoves;
	TMap<FString, TWeakObjectPtr<AActor>> PendingSpawns;
	TSet<FString> PendingDeletes;
	TMap<FString, TPair<TWeakObjectPtr<UObject>, TSet<FName>>> PendingProps;
	TMap<FString, FTransform> KnownTransforms;

	TArray<TFunction<void()>> PlayWorldMirrors;

	TArray<FString> LockedPackagePrefixes;
	FCoreUObjectDelegates::FIsPackageOKToSaveDelegate PreviousSaveCheck;
};
