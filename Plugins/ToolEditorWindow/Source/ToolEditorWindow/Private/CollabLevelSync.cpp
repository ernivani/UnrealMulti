// Copyright Epic Games, Inc. All Rights Reserved.

#include "CollabLevelSync.h"

#include "ActorEditorUtils.h"
#include "CollabProtocol.h"
#include "Components/ActorComponent.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Editor/UnrealEdEngine.h"
#include "Engine/Brush.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "ExternalPackageHelper.h"
#include "GameFramework/WorldSettings.h"
#include "Misc/OutputDeviceNull.h"
#include "Misc/TransactionObjectEvent.h"
#include "ScopedTransaction.h"
#include "UnrealEdGlobals.h"

DEFINE_LOG_CATEGORY_STATIC(LogCollabSync, Log, All);

#define LOCTEXT_NAMESPACE "CollabLevelSync"

namespace
{
	constexpr double MoveTolerance = 0.01;

	/** Spawns bigger than this (landscapes, huge BSP...) aren't sent; the peer is told instead. */
	constexpr int32 MaxSpawnTextLength = CollabProtocol::MaxMessageSize / 4;

	AActor* GetOwningActor(UObject* Object)
	{
		if (AActor* Actor = Cast<AActor>(Object))
		{
			return Actor;
		}
		if (const UActorComponent* Component = Cast<UActorComponent>(Object))
		{
			return Component->GetOwner();
		}
		return nullptr;
	}

	uint32 HashActorState(const AActor* Actor)
	{
		const auto Quantize = [](double Value, double Scale) { return static_cast<int64>(FMath::RoundToDouble(Value * Scale)); };

		const FTransform Transform = Actor->GetActorTransform();
		const FVector Location = Transform.GetLocation();
		const FVector Scale = Transform.GetScale3D();
		FQuat Rotation = Transform.GetRotation();
		if (Rotation.W < 0.0)
		{
			// q and -q are the same rotation
			Rotation = FQuat(-Rotation.X, -Rotation.Y, -Rotation.Z, -Rotation.W);
		}

		uint32 Hash = GetTypeHash(Actor->GetClass()->GetPathName());
		for (const double Value : { Location.X, Location.Y, Location.Z })
		{
			Hash = HashCombine(Hash, GetTypeHash(Quantize(Value, 10.0)));	// 1 mm
		}
		for (const double Value : { Rotation.X, Rotation.Y, Rotation.Z, Rotation.W })
		{
			Hash = HashCombine(Hash, GetTypeHash(Quantize(Value, 1.0e4)));
		}
		for (const double Value : { Scale.X, Scale.Y, Scale.Z })
		{
			Hash = HashCombine(Hash, GetTypeHash(Quantize(Value, 1.0e3)));
		}
		return Hash;
	}

	template <typename FunctionType>
	void ForEachSyncedActor(UWorld* World, FunctionType&& Function)
	{
		if (!World)
		{
			return;
		}
		for (ULevel* Level : World->GetLevels())
		{
			if (!Level)
			{
				continue;
			}
			for (AActor* Actor : Level->Actors)
			{
				if (FCollabLevelSync::IsSyncedActor(Actor, World))
				{
					Function(Actor);
				}
			}
		}
	}
}

FCollabLevelSync::FCollabLevelSync()
{
	TransactedHandle = FCoreUObjectDelegates::OnObjectTransacted.AddRaw(this, &FCollabLevelSync::OnObjectTransacted);
}

FCollabLevelSync::~FCollabLevelSync()
{
	FCoreUObjectDelegates::OnObjectTransacted.Remove(TransactedHandle);
	UnlockSaving();
}

void FCollabLevelSync::SetCapturing(bool bInCapturing)
{
	bCapturing = bInCapturing;
	PendingMoves.Reset();
	PendingSpawns.Reset();
	PendingDeletes.Reset();
	PendingProps.Reset();
	KnownTransforms.Reset();
}

UWorld* FCollabLevelSync::GetEditorWorld()
{
	return GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
}

bool FCollabLevelSync::IsSyncedActor(const AActor* Actor, const UWorld* World, bool bAllowGarbage)
{
	if (!Actor || !World || (!bAllowGarbage && !IsValid(Actor)))
	{
		return false;
	}
	// Transient covers our own peer cameras and editor previews; they exist on one side only
	if (Actor->HasAnyFlags(RF_Transient | RF_ClassDefaultObject | RF_ArchetypeObject) || Actor->bIsEditorPreviewActor)
	{
		return false;
	}
	const ULevel* Level = Actor->GetLevel();
	if (!Level || Level->OwningWorld != World || Level->HasAnyFlags(RF_Transient))
	{
		return false;
	}
	if (const ABrush* Brush = Cast<ABrush>(Actor); Brush && FActorEditorUtils::IsABuilderBrush(Brush))
	{
		return false;
	}
	return true;
}

UObject* FCollabLevelSync::ResolveSyncedObject(const FString& Path, AActor** OutActor)
{
	UObject* Object = FSoftObjectPath(Path).ResolveObject();
	if (!IsValid(Object))
	{
		return nullptr;
	}
	AActor* Actor = GetOwningActor(Object);
	if (!IsSyncedActor(Actor, GetEditorWorld()))
	{
		return nullptr;
	}
	if (OutActor)
	{
		*OutActor = Actor;
	}
	return Object;
}

// ---------------------------------------------------------------------------------------------------------------------
// Capture

void FCollabLevelSync::OnObjectTransacted(UObject* Object, const FTransactionObjectEvent& Event)
{
	// Snapshots are the intermediate steps of an interactive change: the final event follows
	if (!bCapturing || bApplying || Event.GetEventType() == ETransactionObjectEventType::Snapshot)
	{
		return;
	}

	AActor* Actor = GetOwningActor(Object);
	if (!IsSyncedActor(Actor, GetEditorWorld(), true))
	{
		return;
	}
	const FString ActorPath = Actor->GetPathName();

	if (Object == Actor && Event.HasPendingKillChange())
	{
		// Created, deleted, or brought back by undo/redo
		if (IsValid(Actor))
		{
			PendingDeletes.Remove(ActorPath);
			PendingSpawns.Add(ActorPath, Actor);
		}
		else
		{
			PendingSpawns.Remove(ActorPath);
			PendingDeletes.Add(ActorPath);
		}
		return;
	}

	if (Object != Actor && (Event.HasPendingKillChange() || Event.HasOuterChange()))
	{
		// A component was added or removed: resend the whole actor
		PendingSpawns.Add(ActorPath, Actor);
		return;
	}

	if (Event.GetChangedProperties().Num() > 0)
	{
		TPair<TWeakObjectPtr<UObject>, TSet<FName>>& Entry = PendingProps.FindOrAdd(Object->GetPathName());
		Entry.Key = Object;
		Entry.Value.Append(Event.GetChangedProperties());
	}
	else if (Event.HasNonPropertyChanges())
	{
		// Geometry, custom serialized data...: only a full copy carries it
		PendingSpawns.Add(ActorPath, Actor);
	}
}

void FCollabLevelSync::PollSelectedActors(const TArray<AActor*>& SelectedActors)
{
	if (!bCapturing)
	{
		return;
	}

	UWorld* World = GetEditorWorld();
	for (const AActor* Actor : SelectedActors)
	{
		if (!IsSyncedActor(Actor, World))
		{
			continue;
		}

		const FString Path = Actor->GetPathName();
		const FTransform Current = Actor->GetActorTransform();
		FTransform* Known = KnownTransforms.Find(Path);
		if (!Known)
		{
			KnownTransforms.Add(Path, Current);
		}
		else if (!Known->Equals(Current, MoveTolerance))
		{
			*Known = Current;
			const TSharedRef<FJsonObject> Op = MakeShared<FJsonObject>();
			Op->SetStringField(TEXT("op"), TEXT("move"));
			Op->SetStringField(TEXT("path"), Path);
			CollabProtocol::WriteTransform(*Op, Current);
			PendingMoves.Add(MakeShared<FJsonValueObject>(Op));
		}
	}
}

FString FCollabLevelSync::ExportActor(AActor* Actor)
{
	UWorld* World = Actor ? Actor->GetWorld() : nullptr;
	if (!World || !GUnrealEd)
	{
		return FString();
	}

	// CopyActors only copies actors of the current level (and pops a dialog otherwise)
	ULevel* PreviousLevel = World->GetCurrentLevel();
	const bool bSwitchLevel = PreviousLevel != Actor->GetLevel();
	if (bSwitchLevel)
	{
		World->SetCurrentLevel(Actor->GetLevel());
	}

	FString Text;
	GUnrealEd->CopyActors({ Actor }, World, &Text);

	if (bSwitchLevel)
	{
		World->SetCurrentLevel(PreviousLevel);
	}
	return Text;
}

TSharedPtr<FJsonObject> FCollabLevelSync::MakeSpawnOp(AActor* Actor)
{
	if (!Actor || Actor->IsA<AWorldSettings>())
	{
		return nullptr;
	}

	const TSharedRef<FJsonObject> Op = MakeShared<FJsonObject>();
	Op->SetStringField(TEXT("path"), Actor->GetPathName());

	FString Text = ExportActor(Actor);
	if (Text.IsEmpty() || Text.Len() > MaxSpawnTextLength)
	{
		Op->SetStringField(TEXT("op"), TEXT("unsynced"));
		return Op;
	}

	Op->SetStringField(TEXT("op"), TEXT("spawn"));
	Op->SetStringField(TEXT("level"), Actor->GetLevel()->GetPathName());
	Op->SetStringField(TEXT("name"), Actor->GetFName().ToString());
	Op->SetStringField(TEXT("t3d"), MoveTemp(Text));
	return Op;
}

TArray<TSharedPtr<FJsonValue>> FCollabLevelSync::TakeOps()
{
	TArray<TSharedPtr<FJsonValue>> Ops = MoveTemp(PendingMoves);
	PendingMoves.Reset();
	UWorld* World = GetEditorWorld();

	// Actors sent whole (or removed) don't need their property changes on top
	TSet<FString> WholeActors;

	for (const FString& Path : PendingDeletes)
	{
		const TSharedRef<FJsonObject> Op = MakeShared<FJsonObject>();
		Op->SetStringField(TEXT("op"), TEXT("delete"));
		Op->SetStringField(TEXT("path"), Path);
		Ops.Add(MakeShared<FJsonValueObject>(Op));
		KnownTransforms.Remove(Path);
		WholeActors.Add(Path);
	}

	for (const TPair<FString, TWeakObjectPtr<AActor>>& Pending : PendingSpawns)
	{
		WholeActors.Add(Pending.Key);
		AActor* Actor = Pending.Value.Get();
		if (!IsSyncedActor(Actor, World))
		{
			continue;
		}
		if (const TSharedPtr<FJsonObject> Op = MakeSpawnOp(Actor))
		{
			Ops.Add(MakeShared<FJsonValueObject>(Op));
		}
		RememberTransform(Actor);
	}

	for (const TPair<FString, TPair<TWeakObjectPtr<UObject>, TSet<FName>>>& Pending : PendingProps)
	{
		UObject* Object = Pending.Value.Key.Get();
		AActor* Actor = GetOwningActor(Object);
		if (!IsValid(Object) || !IsSyncedActor(Actor, World) || WholeActors.Contains(Actor->GetPathName()))
		{
			continue;
		}

		const TSharedRef<FJsonObject> Values = MakeShared<FJsonObject>();
		for (const FName& PropertyName : Pending.Value.Value)
		{
			const FProperty* Property = Object->GetClass()->FindPropertyByName(PropertyName);
			if (!Property || Property->HasAnyPropertyFlags(CPF_Transient))
			{
				continue;
			}
			FString Value;
			Property->ExportTextItem_InContainer(Value, Object, nullptr, Object, PPF_None);
			Values->SetStringField(PropertyName.ToString(), Value);
		}

		if (Values->Values.Num() > 0)
		{
			const TSharedRef<FJsonObject> Op = MakeShared<FJsonObject>();
			Op->SetStringField(TEXT("op"), TEXT("props"));
			Op->SetStringField(TEXT("path"), Object->GetPathName());
			Op->SetObjectField(TEXT("props"), Values);
			Ops.Add(MakeShared<FJsonValueObject>(Op));
		}
		RememberTransform(Actor);
	}

	PendingSpawns.Reset();
	PendingDeletes.Reset();
	PendingProps.Reset();
	return Ops;
}

void FCollabLevelSync::RememberTransform(const AActor* Actor)
{
	if (IsValid(Actor))
	{
		KnownTransforms.Add(Actor->GetPathName(), Actor->GetActorTransform());
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Apply

FCollabLevelSync::FApplyResult FCollabLevelSync::ApplyOps(const TArray<TSharedPtr<FJsonValue>>& Ops, const FString& Author)
{
	FApplyResult Result;
	if (Ops.Num() > CollabProtocol::MaxOpsPerMessage)
	{
		UE_LOG(LogCollabSync, Warning, TEXT("Ignored an edit with %d ops (limit %d)."), Ops.Num(), CollabProtocol::MaxOpsPerMessage);
		return Result;
	}

	// Declared before the transaction so it's still set when the transaction ends and fires its events
	TGuardValue<bool> ApplyingGuard(bApplying, true);

	// Live moves don't deserve an undo entry; anything else does, so a remote change can be undone like a local one
	const bool bOnlyMoves = Ops.ContainsByPredicate([](const TSharedPtr<FJsonValue>& Value)
	{
		const TSharedPtr<FJsonObject>* Op = nullptr;
		FString Type;
		return !Value->TryGetObject(Op) || !(*Op)->TryGetStringField(TEXT("op"), Type) || Type != TEXT("move");
	}) == false;

	PlayWorldMirrors.Reset();
	TUniquePtr<FScopedTransaction> Transaction;
	if (!bOnlyMoves)
	{
		Transaction = MakeUnique<FScopedTransaction>(FText::Format(LOCTEXT("RemoteEdit", "Collab: change by {0}"), FText::FromString(Author)));
	}

	for (const TSharedPtr<FJsonValue>& Value : Ops)
	{
		const TSharedPtr<FJsonObject>* OpPtr = nullptr;
		FString Type;
		if (!Value.IsValid() || !Value->TryGetObject(OpPtr) || !(*OpPtr)->TryGetStringField(TEXT("op"), Type))
		{
			++Result.Unresolved;
			continue;
		}
		const FJsonObject& Op = **OpPtr;

		bool bApplied = false;
		if (Type == TEXT("move"))
		{
			bApplied = ApplyMove(Op);
		}
		else if (Type == TEXT("props"))
		{
			bApplied = ApplyProps(Op);
		}
		else if (Type == TEXT("spawn"))
		{
			bApplied = ApplySpawn(Op);
		}
		else if (Type == TEXT("delete"))
		{
			bApplied = ApplyDelete(Op);
		}
		else if (Type == TEXT("unsynced"))
		{
			FString Path;
			Op.TryGetStringField(TEXT("path"), Path);
			Result.Unsynced.Add(Path);
			continue;
		}

		bApplied ? ++Result.Applied : ++Result.Unresolved;
	}

	Transaction.Reset();

	// Outside the transaction: the play world is never part of the undo history
	for (const TFunction<void()>& Mirror : PlayWorldMirrors)
	{
		Mirror();
	}
	PlayWorldMirrors.Reset();

	if (GEditor && Result.Applied > 0)
	{
		GEditor->RedrawLevelEditingViewports(false);
	}
	return Result;
}

namespace
{
	ULevel* FindPlayLevel(const ULevel* EditorLevel)
	{
		UWorld* PlayWorld = GEditor ? GEditor->PlayWorld.Get() : nullptr;
		if (!PlayWorld || !EditorLevel)
		{
			return nullptr;
		}
		// PIE levels are copies of the editor's, in packages renamed with a UEDPIE_N_ prefix
		const FString EditorPackage = EditorLevel->GetOutermost()->GetName();
		for (ULevel* Level : PlayWorld->GetLevels())
		{
			if (Level && UWorld::RemovePIEPrefix(Level->GetOutermost()->GetName()) == EditorPackage)
			{
				return Level;
			}
		}
		return nullptr;
	}
}

namespace
{
	/** Game worlds refuse to move Static objects, and level objects are Static by default: the game's copy becomes Movable. */
	void SetPlayTransform(AActor* PlayActor, const FTransform& Transform)
	{
		USceneComponent* Root = PlayActor->GetRootComponent();
		if (Root && Root->Mobility != EComponentMobility::Movable)
		{
			Root->SetMobility(EComponentMobility::Movable);
		}
		PlayActor->SetActorTransform(Transform, false, nullptr, ETeleportType::TeleportPhysics);
	}
}

AActor* FCollabLevelSync::FindPlayCounterpart(const AActor* EditorActor)
{
	ULevel* PlayLevel = EditorActor ? FindPlayLevel(EditorActor->GetLevel()) : nullptr;
	AActor* Counterpart = PlayLevel ? FindObjectFast<AActor>(PlayLevel, EditorActor->GetFName()) : nullptr;
	return IsValid(Counterpart) && Counterpart->IsA(EditorActor->GetClass()) ? Counterpart : nullptr;
}

bool FCollabLevelSync::ApplyMove(const FJsonObject& Op)
{
	FString Path;
	FTransform Transform;
	AActor* Actor = nullptr;
	if (!Op.TryGetStringField(TEXT("path"), Path) || !CollabProtocol::ReadTransform(Op, Transform)
		|| ResolveSyncedObject(Path, &Actor) != Actor || !Actor)
	{
		return false;
	}

	// Modify() marks the level dirty so the change is saved
	Actor->Modify();
	Actor->SetActorTransform(Transform, false, nullptr, ETeleportType::TeleportPhysics);
	Actor->PostEditMove(true);
	RememberTransform(Actor);

	PlayWorldMirrors.Add([EditorActor = TWeakObjectPtr<AActor>(Actor), Transform]()
	{
		if (AActor* PlayActor = FindPlayCounterpart(EditorActor.Get()))
		{
			SetPlayTransform(PlayActor, Transform);
		}
	});
	return true;
}

bool FCollabLevelSync::ApplyProps(const FJsonObject& Op)
{
	FString Path;
	const TSharedPtr<FJsonObject>* Values = nullptr;
	AActor* Actor = nullptr;
	if (!Op.TryGetStringField(TEXT("path"), Path) || !Op.TryGetObjectField(TEXT("props"), Values))
	{
		return false;
	}
	UObject* Object = ResolveSyncedObject(Path, &Actor);
	if (!Object)
	{
		return false;
	}

	FOutputDeviceNull IgnoredErrors;
	bool bAnyApplied = false;
	TArray<TPair<FName, FString>> AppliedValues;
	for (const auto& Entry : (*Values)->Values)
	{
		FProperty* Property = Object->GetClass()->FindPropertyByName(FName(*Entry.Key));
		FString Text;
		if (!Property || Property->HasAnyPropertyFlags(CPF_Transient) || !Entry.Value.IsValid() || !Entry.Value->TryGetString(Text))
		{
			continue;
		}

		Object->Modify();
		Object->PreEditChange(Property);
		const bool bImported = Property->ImportText_InContainer(*Text, Object, Object, PPF_None, &IgnoredErrors) != nullptr;
		FPropertyChangedEvent ChangedEvent(Property, EPropertyChangeType::ValueSet);
		Object->PostEditChangeProperty(ChangedEvent);
		bAnyApplied |= bImported;
		if (bImported)
		{
			AppliedValues.Emplace(Property->GetFName(), Text);
		}
	}

	RememberTransform(Actor);

	// Same values on the play world's copy of that object (the actor itself, or one of its components)
	if (!AppliedValues.IsEmpty() && Actor)
	{
		const FString SubPath = Object == Actor ? FString() : Object->GetPathName(Actor);
		PlayWorldMirrors.Add([EditorActor = TWeakObjectPtr<AActor>(Actor), SubPath, Class = TWeakObjectPtr<UClass>(Object->GetClass()), AppliedValues]()
		{
			AActor* PlayActor = FindPlayCounterpart(EditorActor.Get());
			UObject* PlayObject = !PlayActor ? nullptr : SubPath.IsEmpty() ? PlayActor : StaticFindObject(UObject::StaticClass(), PlayActor, *SubPath);
			if (!PlayObject || PlayObject->GetClass() != Class.Get())
			{
				return;
			}
			FOutputDeviceNull Errors;
			for (const TPair<FName, FString>& Value : AppliedValues)
			{
				if (FProperty* Property = PlayObject->GetClass()->FindPropertyByName(Value.Key))
				{
					// Same path as editing a PIE actor in the Details panel
					PlayObject->PreEditChange(Property);
					Property->ImportText_InContainer(*Value.Value, PlayObject, PlayObject, PPF_None, &Errors);
					FPropertyChangedEvent ChangedEvent(Property, EPropertyChangeType::ValueSet);
					PlayObject->PostEditChangeProperty(ChangedEvent);
				}
			}
		});
	}
	return bAnyApplied;
}

void FCollabLevelSync::FreeActorName(ULevel* Level, FName Name)
{
	// May be a live actor, or a deleted one still waiting in the undo history
	UObject* Existing = StaticFindObjectFast(UObject::StaticClass(), Level, Name);
	if (!Existing)
	{
		return;
	}

	const FName Trash = MakeUniqueObjectName(Level, Existing->GetClass(), FName(TEXT("CollabRemoved")));
	Existing->Modify();
	Existing->Rename(*Trash.ToString(), nullptr, REN_DontCreateRedirectors);

	if (AActor* Actor = Cast<AActor>(Existing); IsValid(Actor))
	{
		if (GEditor)
		{
			GEditor->SelectActor(Actor, false, false);
		}
		Level->OwningWorld->EditorDestroyActor(Actor, true);
	}
}

bool FCollabLevelSync::ApplySpawn(const FJsonObject& Op)
{
	FString LevelPath;
	FString NameText;
	FString Text;
	if (!Op.TryGetStringField(TEXT("level"), LevelPath) || !Op.TryGetStringField(TEXT("name"), NameText) || !Op.TryGetStringField(TEXT("t3d"), Text))
	{
		return false;
	}

	UWorld* World = GetEditorWorld();
	ULevel* Level = Cast<ULevel>(FSoftObjectPath(LevelPath).ResolveObject());
	if (!GUnrealEd || !World || !Level || Level->OwningWorld != World || !FName::IsValidXName(NameText, INVALID_OBJECTNAME_CHARACTERS))
	{
		return false;
	}

	// Same name as on the sender, so every later op finds this actor by path
	const FName Name(*NameText);
	FreeActorName(Level, Name);

	ULevel* PreviousLevel = World->GetCurrentLevel();
	World->SetCurrentLevel(Level);
	TArray<AActor*> Pasted;
	GUnrealEd->PasteActors(Pasted, World, FVector::ZeroVector, false, false, &Text);
	World->SetCurrentLevel(PreviousLevel);

	Pasted.RemoveAll([](const AActor* Actor) { return !IsValid(Actor); });
	if (Pasted.IsEmpty())
	{
		return false;
	}

	// One actor per spawn op: anything more in the text isn't ours to create
	for (int32 Index = 1; Index < Pasted.Num(); ++Index)
	{
		World->EditorDestroyActor(Pasted[Index], true);
	}

	AActor* Actor = Pasted[0];
	if (Actor->GetFName() != Name && !StaticFindObjectFast(UObject::StaticClass(), Level, Name))
	{
		Actor->Rename(*NameText, nullptr, REN_DontCreateRedirectors);
	}
	RememberTransform(Actor);

	// A copy in the game too, under the same name so later moves and deletes find it
	PlayWorldMirrors.Add([EditorActor = TWeakObjectPtr<AActor>(Actor)]()
	{
		AActor* Source = EditorActor.Get();
		ULevel* PlayLevel = Source ? FindPlayLevel(Source->GetLevel()) : nullptr;
		if (!PlayLevel)
		{
			return;
		}
		if (AActor* Previous = FindObjectFast<AActor>(PlayLevel, Source->GetFName()))
		{
			// Replaced: the old one makes room for the new one's name
			Previous->Rename(nullptr, nullptr, REN_DontCreateRedirectors);
			Previous->Destroy();
		}
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.Template = Source;
		SpawnParameters.OverrideLevel = PlayLevel;
		SpawnParameters.Name = Source->GetFName();
		SpawnParameters.NameMode = FActorSpawnParameters::ESpawnActorNameMode::Requested;
		SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		const FTransform Transform = Source->GetActorTransform();
		if (AActor* Spawned = PlayLevel->OwningWorld->SpawnActor(Source->GetClass(), &Transform, SpawnParameters))
		{
			// A Static template doesn't take the spawn transform in a running game
			SetPlayTransform(Spawned, Transform);
		}
	});
	return Actor->GetFName() == Name;
}

bool FCollabLevelSync::ApplyDelete(const FJsonObject& Op)
{
	FString Path;
	AActor* Actor = nullptr;
	if (!Op.TryGetStringField(TEXT("path"), Path) || ResolveSyncedObject(Path, &Actor) != Actor || !Actor)
	{
		return false;
	}
	KnownTransforms.Remove(Path);
	// Found before the editor actor is renamed away
	PlayWorldMirrors.Add([PlayActor = TWeakObjectPtr<AActor>(FindPlayCounterpart(Actor))]()
	{
		if (AActor* Gone = PlayActor.Get())
		{
			Gone->Destroy();
		}
	});
	FreeActorName(Actor->GetLevel(), Actor->GetFName());
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Fingerprint / resync

void FCollabLevelSync::ComputeFingerprint(UWorld* World, uint64& OutHash, int32& OutCount)
{
	OutHash = 0;
	OutCount = 0;
	ForEachSyncedActor(World, [&OutHash, &OutCount](const AActor* Actor)
	{
		// Sum: independent of iteration order
		OutHash += HashCombine(GetTypeHash(Actor->GetPathName()), HashActorState(Actor));
		++OutCount;
	});
}

TMap<FString, uint32> FCollabLevelSync::ComputeActorHashes(UWorld* World)
{
	TMap<FString, uint32> Hashes;
	ForEachSyncedActor(World, [&Hashes](const AActor* Actor)
	{
		Hashes.Add(Actor->GetPathName(), HashActorState(Actor));
	});
	return Hashes;
}

TArray<TSharedPtr<FJsonValue>> FCollabLevelSync::BuildResyncOps(UWorld* World, const TMap<FString, uint32>& GuestHashes)
{
	TArray<TSharedPtr<FJsonValue>> Ops;
	TSet<FString> HostPaths;

	ForEachSyncedActor(World, [&](AActor* Actor)
	{
		const FString Path = Actor->GetPathName();
		HostPaths.Add(Path);
		const uint32* GuestHash = GuestHashes.Find(Path);
		if (!GuestHash || *GuestHash != HashActorState(Actor))
		{
			if (const TSharedPtr<FJsonObject> Op = MakeSpawnOp(Actor))
			{
				Ops.Add(MakeShared<FJsonValueObject>(Op));
			}
		}
	});

	for (const TPair<FString, uint32>& Guest : GuestHashes)
	{
		if (!HostPaths.Contains(Guest.Key))
		{
			const TSharedRef<FJsonObject> Op = MakeShared<FJsonObject>();
			Op->SetStringField(TEXT("op"), TEXT("delete"));
			Op->SetStringField(TEXT("path"), Guest.Key);
			Ops.Add(MakeShared<FJsonValueObject>(Op));
		}
	}
	return Ops;
}

// ---------------------------------------------------------------------------------------------------------------------
// Save lock

void FCollabLevelSync::LockSaving(UWorld* World)
{
	UnlockSaving();
	if (!World)
	{
		return;
	}

	for (const ULevel* Level : World->GetLevels())
	{
		if (!Level)
		{
			continue;
		}
		const FString PackageName = Level->GetOutermost()->GetName();
		LockedPackagePrefixes.Add(PackageName);
		LockedPackagePrefixes.Add(ULevel::GetExternalActorsPath(PackageName));
		LockedPackagePrefixes.Add(FExternalPackageHelper::GetExternalObjectsPath(PackageName));
	}

	// Chain with the editor's own check, like Multi-User does
	PreviousSaveCheck = FCoreUObjectDelegates::IsPackageOKToSaveDelegate;
	FCoreUObjectDelegates::IsPackageOKToSaveDelegate.BindRaw(this, &FCollabLevelSync::CanSavePackage);
}

void FCollabLevelSync::UnlockSaving()
{
	if (LockedPackagePrefixes.IsEmpty())
	{
		return;
	}
	FCoreUObjectDelegates::IsPackageOKToSaveDelegate = PreviousSaveCheck;
	PreviousSaveCheck.Unbind();
	LockedPackagePrefixes.Reset();
}

bool FCollabLevelSync::CanSavePackage(UPackage* Package, const FString& Filename, FOutputDevice* Error)
{
	const FString PackageName = Package ? Package->GetName() : FString();
	for (const FString& Prefix : LockedPackagePrefixes)
	{
		if (PackageName == Prefix || PackageName.StartsWith(Prefix + TEXT("/")))
		{
			if (Error)
			{
				Error->Logf(ELogVerbosity::Error, TEXT("Collab Presence: only the session host saves %s while you are connected."), *PackageName);
			}
			return false;
		}
	}
	return PreviousSaveCheck.IsBound() ? PreviousSaveCheck.Execute(Package, Filename, Error) : true;
}

#undef LOCTEXT_NAMESPACE
