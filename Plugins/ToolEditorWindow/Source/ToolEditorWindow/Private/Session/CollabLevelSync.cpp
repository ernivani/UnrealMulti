#include "Session/CollabLevelSync.h"

#include "ActorEditorUtils.h"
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
#include "Protocol/CollabProtocol.h"
#include "ScopedTransaction.h"
#include "UnrealEdGlobals.h"

DEFINE_LOG_CATEGORY_STATIC(LogCollabSync, Log, All);

#define LOCTEXT_NAMESPACE "CollabLevelSync"

namespace
{
	constexpr double MoveTolerance = 0.01;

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
			Rotation = FQuat(-Rotation.X, -Rotation.Y, -Rotation.Z, -Rotation.W);
		}

		uint32 Hash = GetTypeHash(Actor->GetClass()->GetPathName());
		for (const double Value : { Location.X, Location.Y, Location.Z })
		{
			Hash = HashCombine(Hash, GetTypeHash(Quantize(Value, 10.0)));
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

	TSharedRef<FJsonObject> MakeOp(const TCHAR* Type, const FString& Path)
	{
		const TSharedRef<FJsonObject> Op = MakeShared<FJsonObject>();
		Op->SetStringField(TEXT("op"), Type);
		Op->SetStringField(TEXT("path"), Path);
		return Op;
	}

	TSharedPtr<FJsonValue> AsValue(const TSharedRef<FJsonObject>& Op)
	{
		return MakeShared<FJsonValueObject>(Op);
	}

	bool ImportPropertyText(UObject* Object, FProperty* Property, const FString& Text)
	{
		FOutputDeviceNull IgnoredErrors;
		Object->PreEditChange(Property);
		const bool bImported = Property->ImportText_InContainer(*Text, Object, Object, PPF_None, &IgnoredErrors) != nullptr;
		FPropertyChangedEvent ChangedEvent(Property, EPropertyChangeType::ValueSet);
		Object->PostEditChangeProperty(ChangedEvent);
		return bImported;
	}

	ULevel* FindPlayLevel(const ULevel* EditorLevel)
	{
		UWorld* PlayWorld = GEditor ? GEditor->PlayWorld.Get() : nullptr;
		if (!PlayWorld || !EditorLevel)
		{
			return nullptr;
		}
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

	void SetPlayTransform(AActor* PlayActor, const FTransform& Transform)
	{
		USceneComponent* Root = PlayActor->GetRootComponent();
		if (Root && Root->Mobility != EComponentMobility::Movable)
		{
			Root->SetMobility(EComponentMobility::Movable);
		}
		PlayActor->SetActorTransform(Transform, false, nullptr, ETeleportType::TeleportPhysics);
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

void FCollabLevelSync::OnObjectTransacted(UObject* Object, const FTransactionObjectEvent& Event)
{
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
			const TSharedRef<FJsonObject> Op = MakeOp(TEXT("move"), Path);
			CollabProtocol::WriteTransform(*Op, Current);
			PendingMoves.Add(AsValue(Op));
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

	FString Text = ExportActor(Actor);
	if (Text.IsEmpty() || Text.Len() > MaxSpawnTextLength)
	{
		return MakeOp(TEXT("unsynced"), Actor->GetPathName());
	}

	const TSharedRef<FJsonObject> Op = MakeOp(TEXT("spawn"), Actor->GetPathName());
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

	TSet<FString> WholeActors;

	for (const FString& Path : PendingDeletes)
	{
		Ops.Add(AsValue(MakeOp(TEXT("delete"), Path)));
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
			Ops.Add(AsValue(Op.ToSharedRef()));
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
			const TSharedRef<FJsonObject> Op = MakeOp(TEXT("props"), Object->GetPathName());
			Op->SetObjectField(TEXT("props"), Values);
			Ops.Add(AsValue(Op));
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

FCollabLevelSync::FApplyResult FCollabLevelSync::ApplyOps(const TArray<TSharedPtr<FJsonValue>>& Ops, const FString& Author)
{
	FApplyResult Result;
	if (Ops.Num() > CollabProtocol::MaxOpsPerMessage)
	{
		UE_LOG(LogCollabSync, Warning, TEXT("Ignored an edit with %d ops (limit %d)."), Ops.Num(), CollabProtocol::MaxOpsPerMessage);
		return Result;
	}

	TGuardValue<bool> ApplyingGuard(bApplying, true);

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

		FString Path;
		AActor* Actor = nullptr;
		if (bApplied && (Type == TEXT("move") || Type == TEXT("props")) && Op.TryGetStringField(TEXT("path"), Path) && ResolveSyncedObject(Path, &Actor))
		{
			Result.EditedActors.AddUnique(Actor);
		}
	}

	Transaction.Reset();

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

AActor* FCollabLevelSync::FindPlayCounterpart(const AActor* EditorActor)
{
	const UWorld* PlayWorld = GEditor ? GEditor->PlayWorld.Get() : nullptr;
	if (!EditorActor || !PlayWorld)
	{
		return nullptr;
	}
	const auto FindIn = [EditorActor](ULevel* Level) -> AActor*
	{
		AActor* Counterpart = Level ? FindObjectFast<AActor>(Level, EditorActor->GetFName()) : nullptr;
		return IsValid(Counterpart) && Counterpart->IsA(EditorActor->GetClass()) ? Counterpart : nullptr;
	};

	ULevel* PlayLevel = FindPlayLevel(EditorActor->GetLevel());
	if (AActor* Counterpart = FindIn(PlayLevel))
	{
		return Counterpart;
	}
	for (ULevel* Level : PlayWorld->GetLevels())
	{
		if (Level != PlayLevel)
		{
			if (AActor* Counterpart = FindIn(Level))
			{
				return Counterpart;
			}
		}
	}
	return nullptr;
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
		if (ImportPropertyText(Object, Property, Text))
		{
			AppliedValues.Emplace(Property->GetFName(), Text);
		}
	}

	RememberTransform(Actor);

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
			for (const TPair<FName, FString>& Value : AppliedValues)
			{
				if (FProperty* Property = PlayObject->GetClass()->FindPropertyByName(Value.Key))
				{
					ImportPropertyText(PlayObject, Property, Value.Value);
				}
			}
		});
	}
	return !AppliedValues.IsEmpty();
}

void FCollabLevelSync::FreeActorName(ULevel* Level, FName Name)
{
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

void FCollabLevelSync::ComputeFingerprint(UWorld* World, uint64& OutHash, int32& OutCount)
{
	OutHash = 0;
	OutCount = 0;
	ForEachSyncedActor(World, [&OutHash, &OutCount](const AActor* Actor)
	{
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
				Ops.Add(AsValue(Op.ToSharedRef()));
			}
		}
	});

	for (const TPair<FString, uint32>& Guest : GuestHashes)
	{
		if (!HostPaths.Contains(Guest.Key))
		{
			Ops.Add(AsValue(MakeOp(TEXT("delete"), Guest.Key)));
		}
	}
	return Ops;
}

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
