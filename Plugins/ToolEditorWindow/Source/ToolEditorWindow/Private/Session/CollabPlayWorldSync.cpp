#include "Session/CollabPlayWorldSync.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/Brush.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Controller.h"
#include "GameFramework/HUD.h"
#include "GameFramework/Info.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Protocol/CollabProtocol.h"
#include "Session/CollabLevelSync.h"
#include "Session/CollabViewport.h"

namespace CollabPlayWorld
{
	const FName ProxyTag(TEXT("CollabRemote"));
	constexpr int32 MaxSpawned = 200;
	constexpr int32 MaxParts = 16;
	constexpr float Smoothing = 15.f;
	constexpr double SnapDistance = 500.0;
	constexpr float Tolerance = 0.5f;
	constexpr float TouchMargin = 10.f;
	constexpr float DirtyLabelLift = 30.f;
	const FColor DirtyTint(255, 40, 40, 140);
	const FLinearColor DirtyTextColor(1.f, 0.15f, 0.15f);

	FString MovedKey(const FString& Path) { return TEXT("m:") + Path; }
	FString GoneKey(const FString& Path) { return TEXT("g:") + Path; }
	FString SpawnedKey(int32 ParticipantId, const FString& Id) { return FString::Printf(TEXT("s:%d:%s"), ParticipantId, *Id); }

	TSharedRef<FJsonObject> TransformJson(const FTransform& Transform)
	{
		const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		CollabProtocol::WriteTransform(*Object, Transform);
		return Object;
	}

	FString AssetPath(const UObject* Object)
	{
		while (const UMaterialInstanceDynamic* Dynamic = Cast<UMaterialInstanceDynamic>(Object))
		{
			Object = Dynamic->Parent;
		}
		return Object && Object->IsAsset() ? Object->GetPathName() : FString();
	}

	void SetDrivenTransform(AActor* Actor, const FTransform& Transform)
	{
		USceneComponent* Root = Actor->GetRootComponent();
		if (Root && Root->Mobility != EComponentMobility::Movable)
		{
			Root->SetMobility(EComponentMobility::Movable);
		}
		Actor->SetActorTransform(Transform, false, nullptr, ETeleportType::TeleportPhysics);
	}

	bool StopSimulating(AActor* Actor)
	{
		UPrimitiveComponent* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent());
		if (!Root || !Root->IsSimulatingPhysics())
		{
			return false;
		}
		Root->SetSimulatePhysics(false);
		return true;
	}

	FBox MeshBounds(const AActor* Actor)
	{
		FBox Bounds(ForceInit);
		TInlineComponentArray<UPrimitiveComponent*> Primitives(Actor);
		for (const UPrimitiveComponent* Primitive : Primitives)
		{
			if (Primitive->IsRegistered() && !Primitive->IsA<UTextRenderComponent>())
			{
				Bounds += Primitive->Bounds.GetBox();
			}
		}
		return Bounds;
	}

	void SetTint(AActor* Actor, bool bTinted)
	{
		TInlineComponentArray<UPrimitiveComponent*> Primitives(Actor);
		for (UPrimitiveComponent* Primitive : Primitives)
		{
			if (bTinted)
			{
				Primitive->SetOverlayColor(DirtyTint);
			}
			else
			{
				Primitive->RemoveOverlayColor();
			}
			Primitive->MarkRenderStateDirty();
		}
	}
}

FCollabPlayWorldSync::~FCollabPlayWorldSync()
{
	ResetCapture();
	ClearApplied();
}

bool FCollabPlayWorldSync::ShouldSend(const AActor* Actor) const
{
	if (!IsValid(Actor) || Actor->HasAnyFlags(RF_Transient) || Actor->ActorHasTag(CollabPlayWorld::ProxyTag) || Actor->IsHidden())
	{
		return false;
	}
	if (Actor->IsA<AInfo>() || Actor->IsA<AController>() || Actor->IsA<APlayerCameraManager>() || Actor->IsA<AHUD>() || Actor->IsA<ABrush>())
	{
		return false;
	}
	if (const APawn* Pawn = Cast<APawn>(Actor); Pawn && Pawn->IsPlayerControlled())
	{
		return false;
	}
	const USceneComponent* Root = Actor->GetRootComponent();
	if (!Root || Root->Mobility == EComponentMobility::Static)
	{
		return false;
	}
	for (const TPair<FString, FDriven>& Entry : Driven)
	{
		if (Entry.Value.Actor.Get() == Actor)
		{
			return false;
		}
	}
	return true;
}

AActor* FCollabPlayWorldSync::FindEditorCounterpart(const AActor* PlayActor)
{
	UWorld* EditorWorld = FCollabLevelSync::GetEditorWorld();
	const ULevel* PlayLevel = PlayActor ? PlayActor->GetLevel() : nullptr;
	if (!EditorWorld || !PlayLevel)
	{
		return nullptr;
	}
	const FString Package = UWorld::RemovePIEPrefix(PlayLevel->GetOutermost()->GetName());
	ULevel* EditorLevel = EditorWorld->PersistentLevel;
	for (ULevel* Level : EditorWorld->GetLevels())
	{
		if (Level && Level->GetOutermost()->GetName() == Package)
		{
			EditorLevel = Level;
			break;
		}
	}
	AActor* Counterpart = EditorLevel ? FindObjectFast<AActor>(EditorLevel, PlayActor->GetFName()) : nullptr;
	return IsValid(Counterpart) && Counterpart->GetClass() == PlayActor->GetClass() && FCollabLevelSync::IsSyncedActor(Counterpart, EditorWorld) ? Counterpart : nullptr;
}

AActor* FCollabPlayWorldSync::FindEditorActor(const FString& Path)
{
	AActor* Actor = Cast<AActor>(FSoftObjectPath(Path).ResolveObject());
	return FCollabLevelSync::IsSyncedActor(Actor, FCollabLevelSync::GetEditorWorld()) ? Actor : nullptr;
}

TArray<FCollabPlayWorldSync::FPart> FCollabPlayWorldSync::DescribeParts(const AActor* Actor)
{
	TArray<FPart> Parts;
	TInlineComponentArray<UStaticMeshComponent*> Meshes(Actor);
	for (const UStaticMeshComponent* Mesh : Meshes)
	{
		if (Parts.Num() >= CollabPlayWorld::MaxParts)
		{
			break;
		}
		if (Mesh->IsA<UInstancedStaticMeshComponent>() || !Mesh->IsVisible() || Mesh->bHiddenInGame || CollabPlayWorld::AssetPath(Mesh->GetStaticMesh()).IsEmpty())
		{
			continue;
		}
		FPart& Part = Parts.AddDefaulted_GetRef();
		Part.Mesh = CollabPlayWorld::AssetPath(Mesh->GetStaticMesh());
		for (int32 Index = 0; Index < Mesh->GetNumMaterials(); ++Index)
		{
			Part.Materials.Add(CollabPlayWorld::AssetPath(Mesh->GetMaterial(Index)));
		}
		Part.Relative = Mesh->GetComponentTransform().GetRelativeTransform(Actor->GetActorTransform());
	}
	return Parts;
}

void FCollabPlayWorldSync::WatchDestroyed(UWorld* PlayWorld)
{
	if (WatchedWorld.Get() == PlayWorld)
	{
		return;
	}
	if (UWorld* Previous = WatchedWorld.Get())
	{
		Previous->RemoveOnActorDestroyedHandler(DestroyedHandle);
	}
	DestroyedPaths.Reset();
	WatchedWorld = PlayWorld;
	DestroyedHandle = PlayWorld->AddOnActorDestroyedHandler(FOnActorDestroyed::FDelegate::CreateRaw(this, &FCollabPlayWorldSync::OnPlayActorDestroyed));
}

void FCollabPlayWorldSync::OnPlayActorDestroyed(AActor* Actor)
{
	const UWorld* World = Actor ? Actor->GetWorld() : nullptr;
	const ULevel* Level = Actor ? Actor->GetLevel() : nullptr;
	if (!World || World->bIsTearingDown || !Level || Level->bIsBeingRemoved)
	{
		return;
	}
	if (const AActor* EditorActor = FindEditorCounterpart(Actor))
	{
		DestroyedPaths.Add(EditorActor->GetPathName());
	}
}

void FCollabPlayWorldSync::ResetCapture()
{
	if (UWorld* World = WatchedWorld.Get())
	{
		World->RemoveOnActorDestroyedHandler(DestroyedHandle);
	}
	WatchedWorld.Reset();
	DestroyedPaths.Reset();
	SentMoved.Reset();
	SentGone.Reset();
	SentSpawned.Reset();
}

bool FCollabPlayWorldSync::CaptureLocal(FJsonObject& OutMessage, bool bFull)
{
	UWorld* PlayWorld = GEditor ? GEditor->PlayWorld.Get() : nullptr;
	if (!PlayWorld || !FCollabLevelSync::GetEditorWorld())
	{
		return false;
	}
	WatchDestroyed(PlayWorld);

	TArray<TSharedPtr<FJsonValue>> MovedOut;
	TArray<TSharedPtr<FJsonValue>> UnmovedOut;
	TArray<TSharedPtr<FJsonValue>> SpawnedOut;
	TSet<FString> PresentPaths;
	TSet<FString> PresentSpawned;

	for (TActorIterator<AActor> It(PlayWorld); It; ++It)
	{
		AActor* Actor = *It;
		if (!ShouldSend(Actor))
		{
			continue;
		}
		const FTransform Transform = Actor->GetActorTransform();

		if (const AActor* EditorActor = FindEditorCounterpart(Actor))
		{
			const FString Path = EditorActor->GetPathName();
			PresentPaths.Add(Path);
			const bool bMoved = !Transform.Equals(EditorActor->GetActorTransform(), CollabPlayWorld::Tolerance);
			const FTransform* Sent = SentMoved.Find(Path);
			if (bMoved && (bFull || !Sent || !Sent->Equals(Transform, CollabPlayWorld::Tolerance)))
			{
				const TSharedRef<FJsonObject> Entry = CollabPlayWorld::TransformJson(Transform);
				Entry->SetStringField(TEXT("p"), Path);
				Entry->SetNumberField(TEXT("c"), Claims.FindRef(Path));
				MovedOut.Add(MakeShared<FJsonValueObject>(Entry));
				SentMoved.Add(Path, Transform);
			}
			else if (!bMoved && Sent)
			{
				UnmovedOut.Add(MakeShared<FJsonValueString>(Path));
				SentMoved.Remove(Path);
			}
			continue;
		}

		if (PresentSpawned.Num() >= CollabPlayWorld::MaxSpawned)
		{
			continue;
		}
		const FString Id = Actor->GetName();
		const FTransform* Sent = SentSpawned.Find(Id);
		const TArray<FPart> Parts = bFull || !Sent ? DescribeParts(Actor) : TArray<FPart>();
		if (!Sent && Parts.IsEmpty())
		{
			continue;
		}
		PresentSpawned.Add(Id);
		if (!bFull && Sent && Sent->Equals(Transform, CollabPlayWorld::Tolerance))
		{
			continue;
		}

		const TSharedRef<FJsonObject> Entry = CollabPlayWorld::TransformJson(Transform);
		Entry->SetStringField(TEXT("id"), Id);
		if (!Parts.IsEmpty())
		{
			TArray<TSharedPtr<FJsonValue>> PartsJson;
			for (const FPart& Part : Parts)
			{
				const TSharedRef<FJsonObject> PartJson = CollabPlayWorld::TransformJson(Part.Relative);
				PartJson->SetStringField(TEXT("mesh"), Part.Mesh);
				PartJson->SetArrayField(TEXT("mats"), CollabProtocol::ToJson(Part.Materials));
				PartsJson.Add(MakeShared<FJsonValueObject>(PartJson));
			}
			Entry->SetArrayField(TEXT("parts"), PartsJson);
		}
		SpawnedOut.Add(MakeShared<FJsonValueObject>(Entry));
		SentSpawned.Add(Id, Transform);
	}

	TArray<FString> Despawned;
	for (auto It = SentSpawned.CreateIterator(); It; ++It)
	{
		if (!PresentSpawned.Contains(It->Key))
		{
			Despawned.Add(It->Key);
			It.RemoveCurrent();
		}
	}

	TArray<FString> NewlyGone;
	for (const FString& Path : DestroyedPaths)
	{
		if (bFull || !SentGone.Contains(Path))
		{
			NewlyGone.Add(Path);
		}
		SentGone.Add(Path);
		SentMoved.Remove(Path);
	}

	if (bFull)
	{
		for (const TPair<FString, FTransform>& Entry : SentMoved)
		{
			if (!PresentPaths.Contains(Entry.Key))
			{
				const TSharedRef<FJsonObject> Json = CollabPlayWorld::TransformJson(Entry.Value);
				Json->SetStringField(TEXT("p"), Entry.Key);
				Json->SetNumberField(TEXT("c"), Claims.FindRef(Entry.Key));
				MovedOut.Add(MakeShared<FJsonValueObject>(Json));
			}
		}
	}

	if (!bFull && MovedOut.IsEmpty() && UnmovedOut.IsEmpty() && SpawnedOut.IsEmpty() && Despawned.IsEmpty() && NewlyGone.IsEmpty())
	{
		return false;
	}
	OutMessage.SetBoolField(TEXT("full"), bFull);
	OutMessage.SetArrayField(TEXT("moved"), MovedOut);
	OutMessage.SetArrayField(TEXT("unmoved"), UnmovedOut);
	OutMessage.SetArrayField(TEXT("spawned"), SpawnedOut);
	OutMessage.SetArrayField(TEXT("despawned"), CollabProtocol::ToJson(Despawned));
	OutMessage.SetArrayField(TEXT("gone"), CollabProtocol::ToJson(NewlyGone));
	return true;
}

void FCollabPlayWorldSync::ApplyRemote(int32 ParticipantId, const FString& ParticipantName, const FJsonObject& Message)
{
	FRemoteState& State = Remote.FindOrAdd(ParticipantId);
	State.Name = ParticipantName;
	bool bFull = false;
	Message.TryGetBoolField(TEXT("full"), bFull);

	TArray<FString> Released;

	const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
	FRemoteState Incoming;
	if (Message.TryGetArrayField(TEXT("moved"), Values))
	{
		for (const TSharedPtr<FJsonValue>& Value : *Values)
		{
			const TSharedPtr<FJsonObject>* Entry = nullptr;
			FString Path;
			FTransform Transform;
			if (Value->TryGetObject(Entry) && (*Entry)->TryGetStringField(TEXT("p"), Path) && CollabProtocol::ReadTransform(**Entry, Transform))
			{
				int32 Claim = 0;
				(*Entry)->TryGetNumberField(TEXT("c"), Claim);
				Incoming.Moved.Add(Path, Transform);
				Incoming.Claims.Add(Path, Claim);
			}
		}
	}
	if (Message.TryGetArrayField(TEXT("spawned"), Values))
	{
		for (const TSharedPtr<FJsonValue>& Value : *Values)
		{
			const TSharedPtr<FJsonObject>* Entry = nullptr;
			FString Id;
			FSpawned Spawned;
			if (!Value->TryGetObject(Entry) || !(*Entry)->TryGetStringField(TEXT("id"), Id) || !CollabProtocol::ReadTransform(**Entry, Spawned.Transform))
			{
				continue;
			}
			const TArray<TSharedPtr<FJsonValue>>* PartsJson = nullptr;
			if ((*Entry)->TryGetArrayField(TEXT("parts"), PartsJson))
			{
				for (const TSharedPtr<FJsonValue>& PartValue : *PartsJson)
				{
					const TSharedPtr<FJsonObject>* PartJson = nullptr;
					FPart Part;
					if (PartValue->TryGetObject(PartJson) && (*PartJson)->TryGetStringField(TEXT("mesh"), Part.Mesh) && CollabProtocol::ReadTransform(**PartJson, Part.Relative)
						&& FPackageName::IsValidObjectPath(Part.Mesh) && Spawned.Parts.Num() < CollabPlayWorld::MaxParts)
					{
						CollabProtocol::ReadStrings(**PartJson, TEXT("mats"), Part.Materials);
						Spawned.Parts.Add(MoveTemp(Part));
					}
				}
			}
			else if (const FSpawned* Known = State.Spawned.Find(Id))
			{
				Spawned.Parts = Known->Parts;
			}
			Incoming.Spawned.Add(Id, MoveTemp(Spawned));
		}
	}
	TArray<FString> Strings;
	if (CollabProtocol::ReadStrings(Message, TEXT("gone"), Strings))
	{
		Incoming.Gone.Append(Strings);
	}

	if (bFull)
	{
		for (const TPair<FString, FTransform>& Entry : State.Moved)
		{
			if (!Incoming.Moved.Contains(Entry.Key))
			{
				Released.Add(CollabPlayWorld::MovedKey(Entry.Key));
			}
		}
		for (const TPair<FString, FSpawned>& Entry : State.Spawned)
		{
			if (!Incoming.Spawned.Contains(Entry.Key))
			{
				Released.Add(CollabPlayWorld::SpawnedKey(ParticipantId, Entry.Key));
			}
		}
		for (const FString& Path : State.Gone)
		{
			if (!Incoming.Gone.Contains(Path))
			{
				Released.Add(CollabPlayWorld::GoneKey(Path));
			}
		}
		State.Moved.Reset();
		State.Spawned.Reset();
		State.Gone.Reset();
	}
	if (CollabProtocol::ReadStrings(Message, TEXT("unmoved"), Strings))
	{
		for (const FString& Path : Strings)
		{
			State.Moved.Remove(Path);
			Released.Add(CollabPlayWorld::MovedKey(Path));
		}
	}
	if (CollabProtocol::ReadStrings(Message, TEXT("despawned"), Strings))
	{
		for (const FString& Id : Strings)
		{
			State.Spawned.Remove(Id);
			Released.Add(CollabPlayWorld::SpawnedKey(ParticipantId, Id));
		}
	}

	for (const FString& Key : Released)
	{
		Unapply(Key);
	}
	for (TPair<FString, FTransform>& Entry : Incoming.Moved)
	{
		const int32 Claim = Incoming.Claims.FindRef(Entry.Key);
		State.Claims.Add(Entry.Key, Claim);
		State.Moved.Add(Entry.Key, Entry.Value);
		if (AcceptClaim(Entry.Key, Claim, ParticipantId))
		{
			ApplyMoved(State, Entry.Key);
		}
	}
	for (TPair<FString, FSpawned>& Entry : Incoming.Spawned)
	{
		const FSpawned& Stored = State.Spawned.Add(Entry.Key, MoveTemp(Entry.Value));
		ApplySpawned(CollabPlayWorld::SpawnedKey(ParticipantId, Entry.Key), State.Name, Stored);
	}
	for (const FString& Path : Incoming.Gone)
	{
		State.Gone.Add(Path);
		State.Moved.Remove(Path);
		Unapply(CollabPlayWorld::MovedKey(Path));
		ApplyGone(Path);
	}
}

bool FCollabPlayWorldSync::AcceptClaim(const FString& Path, int32 Claim, int32 SenderId)
{
	const int32 LocalClaim = Claims.FindRef(Path);
	const bool bOwnedHere = SentMoved.Contains(Path) && !Driven.Contains(CollabPlayWorld::MovedKey(Path));
	if (bOwnedHere && (Claim < LocalClaim || (Claim == LocalClaim && LocalId < SenderId)))
	{
		return false;
	}
	Claims.Add(Path, FMath::Max(LocalClaim, Claim));
	SentMoved.Remove(Path);
	return true;
}

void FCollabPlayWorldSync::ClaimTouchedObjects(UWorld* PlayWorld)
{
	const APlayerController* Player = PlayWorld->GetFirstPlayerController();
	const APawn* Pawn = Player ? Player->GetPawn() : nullptr;
	if (!Pawn)
	{
		return;
	}
	const FBox PawnBox = Pawn->GetComponentsBoundingBox();
	for (auto It = Driven.CreateIterator(); It; ++It)
	{
		AActor* Actor = It->Value.Actor.Get();
		if (!Actor || !It->Key.StartsWith(TEXT("m:")) || !Actor->GetComponentsBoundingBox().ExpandBy(CollabPlayWorld::TouchMargin).Intersect(PawnBox))
		{
			continue;
		}
		const FString Path = It->Key.RightChop(2);
		Claims.Add(Path, Claims.FindRef(Path) + 1);
		if (UPrimitiveComponent* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent()); Root && It->Value.bRestoreSimulation)
		{
			Root->SetSimulatePhysics(true);
		}
		It.RemoveCurrent();
	}
}

void FCollabPlayWorldSync::MarkDirty(AActor* Actor, const FString& Key, const FString& Text, bool bOwnedByProxy)
{
	if (!Actor)
	{
		return;
	}
	CollabPlayWorld::SetTint(Actor, true);
	TintedActors.Add(Key, Actor);

	AActor* LabelOwner = Actor;
	if (!bOwnedByProxy)
	{
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.ObjectFlags = RF_Transient;
		LabelOwner = Actor->GetWorld()->SpawnActor<AActor>(SpawnParameters);
		USceneComponent* Root = NewObject<USceneComponent>(LabelOwner, NAME_None, RF_Transient);
		LabelOwner->SetRootComponent(Root);
		Root->RegisterComponent();
		LabelOwner->Tags.Add(CollabPlayWorld::ProxyTag);
		DirtyMarkers.Add(Key, LabelOwner);
	}
	DirtyLabels.Add(Key, CollabViewport::CreateNameLabel(LabelOwner, LabelOwner->GetRootComponent(), FText::FromString(Text), CollabPlayWorld::DirtyTextColor));
}

void FCollabPlayWorldSync::ClearDirty(const FString& Key)
{
	if (TWeakObjectPtr<AActor> Tinted; TintedActors.RemoveAndCopyValue(Key, Tinted) && Tinted.IsValid() && !Tinted->ActorHasTag(CollabPlayWorld::ProxyTag))
	{
		CollabPlayWorld::SetTint(Tinted.Get(), false);
	}
	if (TWeakObjectPtr<AActor> Marker; DirtyMarkers.RemoveAndCopyValue(Key, Marker) && Marker.IsValid())
	{
		Marker->Destroy();
	}
	DirtyLabels.Remove(Key);
}

void FCollabPlayWorldSync::PlaceDirtyLabels()
{
	FVector ViewLocation;
	if (DirtyLabels.IsEmpty() || !CollabViewport::GetViewLocation(ViewLocation))
	{
		return;
	}
	for (const TPair<FString, TWeakObjectPtr<UTextRenderComponent>>& Entry : DirtyLabels)
	{
		UTextRenderComponent* Label = Entry.Value.Get();
		const AActor* Tinted = TintedActors.FindRef(Entry.Key).Get();
		if (Label && Tinted)
		{
			const FBox Bounds = CollabPlayWorld::MeshBounds(Tinted);
			if (!Bounds.IsValid)
			{
				continue;
			}
			const FVector Top(Bounds.GetCenter().X, Bounds.GetCenter().Y, Bounds.Max.Z);
			CollabViewport::PlaceNameLabel(Label, Top, CollabPlayWorld::DirtyLabelLift, ViewLocation);
		}
	}
}

UWorld* FCollabPlayWorldSync::GetTargetWorld() const
{
	UWorld* PlayWorld = GEditor ? GEditor->PlayWorld.Get() : nullptr;
	return PlayWorld ? PlayWorld : FCollabLevelSync::GetEditorWorld();
}

void FCollabPlayWorldSync::ApplyMoved(FRemoteState& State, const FString& Path)
{
	UWorld* World = GetTargetWorld();
	AActor* EditorActor = FindEditorActor(Path);
	const FTransform* Transform = State.Moved.Find(Path);
	if (!World || !EditorActor || !Transform)
	{
		return;
	}
	const FString Key = CollabPlayWorld::MovedKey(Path);
	if (Claims.FindRef(Path) > State.Claims.FindRef(Path))
	{
		return;
	}

	if (World->IsGameWorld())
	{
		if (AActor* PlayActor = FCollabLevelSync::FindPlayCounterpart(EditorActor))
		{
			const bool bWasSimulating = CollabPlayWorld::StopSimulating(PlayActor);
			FDriven& Entry = Driven.FindOrAdd(Key);
			Entry.Actor = PlayActor;
			Entry.Target = *Transform;
			Entry.bRestoreSimulation |= bWasSimulating;
		}
		return;
	}

	TWeakObjectPtr<AActor>& Proxy = Proxies.FindOrAdd(Key);
	if (!Proxy.IsValid())
	{
		Proxy = SpawnProxy(World, DescribeParts(EditorActor), *Transform, State.Name);
		EditorActor->SetIsTemporarilyHiddenInEditor(true);
		HiddenOriginals.Add(Key, EditorActor);
		MarkDirty(Proxy.Get(), Key, FString::Printf(TEXT("DIRTY · moved by %s"), *State.Name), true);
	}
	FDriven& Entry = Driven.FindOrAdd(Key);
	Entry.Actor = Proxy;
	Entry.Target = *Transform;
}

void FCollabPlayWorldSync::ApplyGone(const FString& Path)
{
	UWorld* World = GetTargetWorld();
	AActor* EditorActor = FindEditorActor(Path);
	if (!World || !EditorActor)
	{
		return;
	}
	if (World->IsGameWorld())
	{
		if (AActor* PlayActor = FCollabLevelSync::FindPlayCounterpart(EditorActor))
		{
			PlayActor->Destroy();
		}
		return;
	}
	const FString Key = CollabPlayWorld::GoneKey(Path);
	if (!TintedActors.Contains(Key))
	{
		MarkDirty(EditorActor, Key, TEXT("DIRTY · destroyed in play"), false);
	}
}

void FCollabPlayWorldSync::ApplySpawned(const FString& Key, const FString& Name, const FSpawned& Spawned)
{
	UWorld* World = GetTargetWorld();
	if (!World)
	{
		return;
	}
	TWeakObjectPtr<AActor>& Proxy = Proxies.FindOrAdd(Key);
	if (!Proxy.IsValid())
	{
		if (Spawned.Parts.IsEmpty())
		{
			Proxies.Remove(Key);
			return;
		}
		Proxy = SpawnProxy(World, Spawned.Parts, Spawned.Transform, Name);
		if (!World->IsGameWorld())
		{
			MarkDirty(Proxy.Get(), Key, FString::Printf(TEXT("DIRTY · spawned by %s"), *Name), true);
		}
	}
	FDriven& Entry = Driven.FindOrAdd(Key);
	Entry.Actor = Proxy;
	Entry.Target = Spawned.Transform;
}

void FCollabPlayWorldSync::Unapply(const FString& Key)
{
	ClearDirty(Key);
	if (TWeakObjectPtr<AActor> Proxy; Proxies.RemoveAndCopyValue(Key, Proxy) && Proxy.IsValid())
	{
		Proxy->Destroy();
	}
	if (TWeakObjectPtr<AActor> Original; HiddenOriginals.RemoveAndCopyValue(Key, Original) && Original.IsValid())
	{
		const bool bStillHidden = HiddenOriginals.FindKey(Original) != nullptr;
		if (!bStillHidden)
		{
			Original->SetIsTemporarilyHiddenInEditor(false);
		}
	}
	Driven.Remove(Key);
}

void FCollabPlayWorldSync::ClearApplied()
{
	TArray<FString> DirtyKeys;
	TintedActors.GetKeys(DirtyKeys);
	for (const FString& Key : DirtyKeys)
	{
		ClearDirty(Key);
	}
	for (const TPair<FString, TWeakObjectPtr<AActor>>& Entry : Proxies)
	{
		if (AActor* Proxy = Entry.Value.Get())
		{
			Proxy->Destroy();
		}
	}
	for (const TPair<FString, TWeakObjectPtr<AActor>>& Entry : HiddenOriginals)
	{
		if (AActor* Original = Entry.Value.Get())
		{
			Original->SetIsTemporarilyHiddenInEditor(false);
		}
	}
	Proxies.Reset();
	HiddenOriginals.Reset();
	Driven.Reset();
	AppliedWorld.Reset();
}

void FCollabPlayWorldSync::ApplyAll()
{
	for (TPair<int32, FRemoteState>& Entry : Remote)
	{
		FRemoteState& State = Entry.Value;
		TArray<FString> Paths;
		State.Moved.GetKeys(Paths);
		for (const FString& Path : Paths)
		{
			ApplyMoved(State, Path);
		}
		for (const FString& Path : State.Gone)
		{
			ApplyGone(Path);
		}
		for (const TPair<FString, FSpawned>& Spawned : State.Spawned)
		{
			ApplySpawned(CollabPlayWorld::SpawnedKey(Entry.Key, Spawned.Key), State.Name, Spawned.Value);
		}
	}
}

void FCollabPlayWorldSync::ForgetParticipant(int32 ParticipantId)
{
	if (Remote.Remove(ParticipantId) > 0)
	{
		ClearApplied();
		AppliedWorld = GetTargetWorld();
		ApplyAll();
	}
}

void FCollabPlayWorldSync::Reset()
{
	Remote.Reset();
	ClearApplied();
	ResetCapture();
	Claims.Reset();
}

void FCollabPlayWorldSync::Tick(float DeltaTime)
{
	UWorld* World = GetTargetWorld();
	if (World != AppliedWorld.Get())
	{
		ClearApplied();
		AppliedWorld = World;
		ApplyAll();
	}
	if (World && World->IsGameWorld())
	{
		ClaimTouchedObjects(World);
	}
	else
	{
		PlaceDirtyLabels();
	}

	const float Alpha = 1.f - FMath::Exp(-CollabPlayWorld::Smoothing * DeltaTime);
	for (auto It = Driven.CreateIterator(); It; ++It)
	{
		AActor* Actor = It->Value.Actor.Get();
		if (!Actor)
		{
			It.RemoveCurrent();
			continue;
		}
		const FTransform Current = Actor->GetActorTransform();
		const FTransform& Target = It->Value.Target;
		if (Current.Equals(Target, 0.01f))
		{
			continue;
		}
		FTransform Next = Target;
		if (FVector::Dist(Current.GetLocation(), Target.GetLocation()) < CollabPlayWorld::SnapDistance)
		{
			Next.SetLocation(FMath::Lerp(Current.GetLocation(), Target.GetLocation(), Alpha));
			Next.SetRotation(FQuat::Slerp(Current.GetRotation(), Target.GetRotation(), Alpha));
		}
		CollabPlayWorld::SetDrivenTransform(Actor, Next);
	}
}

AActor* FCollabPlayWorldSync::SpawnProxy(UWorld* World, const TArray<FPart>& Parts, const FTransform& Transform, const FString& Label) const
{
	FActorSpawnParameters SpawnParameters;
	SpawnParameters.ObjectFlags = RF_Transient;
	SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AActor* Proxy = World->SpawnActor<AActor>(SpawnParameters);
	if (!Proxy)
	{
		return nullptr;
	}

	USceneComponent* Root = NewObject<USceneComponent>(Proxy, NAME_None, RF_Transient);
	Root->SetMobility(EComponentMobility::Movable);
	Proxy->SetRootComponent(Root);
	Root->RegisterComponent();

	for (const FPart& Part : Parts)
	{
		UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, *Part.Mesh);
		if (!Mesh)
		{
			continue;
		}
		UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(Proxy, NAME_None, RF_Transient);
		Component->SetMobility(EComponentMobility::Movable);
		Component->SetupAttachment(Root);
		Component->SetRelativeTransform(Part.Relative);
		Component->SetStaticMesh(Mesh);
		for (int32 Index = 0; Index < Part.Materials.Num(); ++Index)
		{
			if (!Part.Materials[Index].IsEmpty())
			{
				Component->SetMaterial(Index, LoadObject<UMaterialInterface>(nullptr, *Part.Materials[Index]));
			}
		}
		Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Component->bSelectable = false;
		Component->RegisterComponent();
	}

	Proxy->Tags.Add(CollabPlayWorld::ProxyTag);
	Proxy->SetActorTransform(Transform);
	if (!World->IsGameWorld())
	{
		Proxy->SetActorLabel(FString::Printf(TEXT("Playtest object of %s"), *Label), false);
		Proxy->SetLockLocation(true);
	}
	return Proxy;
}
