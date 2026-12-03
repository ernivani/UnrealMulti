#include "Session/CollabSession.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Components/LineBatchComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Editor.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Framework/Notifications/NotificationManager.h"
#include "LevelEditorViewport.h"
#include "Protocol/CollabProtocol.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Session/CollabAvatar.h"
#include "Session/CollabViewport.h"
#include "UI/CollabSettings.h"

#define LOCTEXT_NAMESPACE "CollabSession"

namespace CollabSessionViewport
{
	constexpr uint32 FrustumBatchBase = 0xC0110000;
	constexpr uint32 PingBatchId = 0xC0120000;
	constexpr double PingDuration = 6.0;
	constexpr float PingRadius = 60.f;
	constexpr float PingHeight = 300.f;
	constexpr double PingReach = 1.0e6;
	constexpr float FrustumLength = 150.f;
	constexpr float SelectionOverlayOpacity = 0.4f;
	constexpr float CameraLabelLift = 40.f;
	const TCHAR* CameraMeshPath = TEXT("/Engine/EditorMeshes/Camera/SM_CineCam.SM_CineCam");
	const TCHAR* CameraMaterialPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
	const FTransform CameraMeshOffset(FRotator(0.f, 90.f, 0.f), FVector(-46.f, 0.f, -24.f));

	uint32 FrustumBatchId(int32 ParticipantId)
	{
		return FrustumBatchBase + static_cast<uint32>(ParticipantId);
	}

	void SetOverlay(UPrimitiveComponent* Component, const FColor* Color)
	{
		if (!Component)
		{
			return;
		}
		if (Color)
		{
			Component->SetOverlayColor(*Color);
		}
		else
		{
			Component->RemoveOverlayColor();
		}
		Component->MarkRenderStateDirty();
	}
}

void FCollabSession::Follow(int32 ParticipantId)
{
	const FParticipant* Participant = Participants.Find(ParticipantId);
	if (Participant && Participant->bHasCamera)
	{
		FollowedId = ParticipantId;
		UpdateAllParticipantVisuals();
	}
}

void FCollabSession::StopFollowing()
{
	FollowedId = INDEX_NONE;
	UpdateAllParticipantVisuals();
}

void FCollabSession::GoTo(int32 ParticipantId) const
{
	const FParticipant* Participant = Participants.Find(ParticipantId);
	FLevelEditorViewportClient* Client = CollabViewport::GetPerspectiveClient();
	if (Participant && Participant->bHasCamera && Client)
	{
		Client->SetViewLocation(Participant->CamLocation);
		Client->SetViewRotation(Participant->CamRotation);
		Client->Invalidate();
	}
}

void FCollabSession::FollowTick(float DeltaTime)
{
	const FParticipant* Participant = Participants.Find(FollowedId);
	FLevelEditorViewportClient* Client = CollabViewport::GetPerspectiveClient();
	if (!Participant || !Participant->bHasCamera || !Client)
	{
		return;
	}

	const float Alpha = FMath::Clamp(DeltaTime * GetDefault<UCollabSettings>()->FollowSmoothing, 0.f, 1.f);
	Client->SetViewLocation(FMath::Lerp(Client->GetViewLocation(), Participant->CamLocation, Alpha));
	Client->SetViewRotation(FQuat::Slerp(Client->GetViewRotation().Quaternion(), Participant->CamRotation.Quaternion(), Alpha).Rotator());
	Client->Invalidate();
}

void FCollabSession::UpdateParticipantVisuals(FParticipant& Participant)
{
	UWorld* World = GetEditorWorld();
	if (!World)
	{
		return;
	}
	if (DrawnWorld.Get() != World)
	{
		for (TPair<int32, FParticipant>& Entry : Participants)
		{
			DestroyParticipantVisuals(Entry.Value);
		}
		DrawnWorld = World;
	}

	if (!IsOnMyLevel(Participant))
	{
		DestroyParticipantVisuals(Participant);
		PlayWorldSync.ForgetParticipant(Participant.Id);
		return;
	}
	if (ULineBatchComponent* Batcher = World->GetLineBatcher(UWorld::ELineBatcherType::ForegroundPersistent))
	{
		Batcher->ClearBatch(CollabSessionViewport::FrustumBatchId(Participant.Id));
	}
	if (!Participant.bHasCamera)
	{
		return;
	}

	UpdateCameraActor(Participant, World);
	const bool bCameraDeleted = Participant.bCameraSpawned && !Participant.Camera.IsValid();
	if (!bCameraDeleted && FollowedId != Participant.Id)
	{
		DrawViewFrustum(Participant, World);
	}
}

void FCollabSession::UpdateAllParticipantVisuals()
{
	for (TPair<int32, FParticipant>& Entry : Participants)
	{
		UpdateParticipantVisuals(Entry.Value);
	}
}

void FCollabSession::UpdateCameraActor(FParticipant& Participant, UWorld* World)
{
	using namespace CollabSessionViewport;

	ACameraActor* Camera = Participant.Camera.Get();
	if (!Camera && Participant.bCameraSpawned)
	{
		return;
	}

	if (!Camera)
	{
		UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, CameraMeshPath);
		UMaterialInterface* BaseMaterial = LoadObject<UMaterialInterface>(nullptr, CameraMaterialPath);
		if (!Mesh || !BaseMaterial)
		{
			return;
		}

		FActorSpawnParameters SpawnParameters;
		SpawnParameters.ObjectFlags = RF_Transient | RF_Transactional;
		SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Camera = World->SpawnActor<ACameraActor>(SpawnParameters);
		if (!Camera)
		{
			return;
		}

		Camera->SetActorLabel(FString::Printf(TEXT("Camera of %s"), *Participant.Name), false);
		Camera->SetLockLocation(true);
		Camera->SetActorEnableCollision(false);
		Camera->SetActorHiddenInGame(true);

		TArray<UCameraProxyMeshComponent*> DefaultMeshes;
		Camera->GetComponents(DefaultMeshes);
		for (UCameraProxyMeshComponent* DefaultMesh : DefaultMeshes)
		{
			DefaultMesh->SetVisibility(false);
		}

		const FLinearColor Color = GetParticipantColor(Participant.Id);
		UCameraComponent* CameraComponent = Camera->GetCameraComponent();
		UStaticMeshComponent* Body = NewObject<UStaticMeshComponent>(Camera, NAME_None, RF_Transient);
		Body->SetupAttachment(CameraComponent);
		Body->SetRelativeTransform(CameraMeshOffset);
		Body->SetStaticMesh(Mesh);
		Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Body->SetCastShadow(false);

		UMaterialInstanceDynamic* Material = UMaterialInstanceDynamic::Create(BaseMaterial, Body);
		Material->SetVectorParameterValue(TEXT("Color"), Color);
		for (int32 Index = 0; Index < Body->GetNumMaterials(); ++Index)
		{
			Body->SetMaterial(Index, Material);
		}
		Body->RegisterComponent();

		Participant.Camera = Camera;
		Participant.Label = CollabViewport::CreateNameLabel(Camera, CameraComponent, MakeLabelText(Participant), Color);
		Participant.Material.Reset(Material);
		Participant.bCameraSpawned = true;
	}

	Camera->SetActorTransform(FTransform(Participant.CamRotation, Participant.CamLocation));
	Camera->GetCameraComponent()->SetFieldOfView(Participant.Fov);
}

void FCollabSession::DrawViewFrustum(const FParticipant& Participant, UWorld* World) const
{
	using namespace CollabSessionViewport;

	ULineBatchComponent* Batcher = World->GetLineBatcher(UWorld::ELineBatcherType::ForegroundPersistent);
	if (!Batcher)
	{
		return;
	}

	const FQuat Rotation = Participant.CamRotation.Quaternion();
	const FVector Right = Rotation.GetRightVector();
	const FVector Up = Rotation.GetUpVector();
	const float HalfWidth = FrustumLength * FMath::Tan(FMath::DegreesToRadians(Participant.Fov * 0.5f));
	const float HalfHeight = HalfWidth * 9.f / 16.f;
	const FVector Center = Participant.CamLocation + Rotation.GetForwardVector() * FrustumLength;
	const FVector Corners[4] =
	{
		Center + Right * HalfWidth + Up * HalfHeight,
		Center - Right * HalfWidth + Up * HalfHeight,
		Center - Right * HalfWidth - Up * HalfHeight,
		Center + Right * HalfWidth - Up * HalfHeight,
	};

	const FLinearColor Color = GetParticipantColor(Participant.Id);
	const uint32 BatchId = FrustumBatchId(Participant.Id);
	TArray<FBatchedLine> Lines;
	for (int32 Index = 0; Index < 4; ++Index)
	{
		Lines.Emplace(Participant.CamLocation, Corners[Index], Color, -1.f, 2.f, SDPG_Foreground, BatchId);
		Lines.Emplace(Corners[Index], Corners[(Index + 1) % 4], Color, -1.f, 2.f, SDPG_Foreground, BatchId);
	}
	Batcher->DrawLines(Lines);
}

void FCollabSession::DestroyParticipantVisuals(FParticipant& Participant)
{
	CollabViewport::DestroyActor(Participant.Camera.Get());
	Participant.Camera.Reset();
	Participant.Label.Reset();
	Participant.Material.Reset();
	Participant.bCameraSpawned = false;
	Participant.Avatar.Reset();

	UWorld* World = DrawnWorld.Get();
	if (ULineBatchComponent* Batcher = World ? World->GetLineBatcher(UWorld::ELineBatcherType::ForegroundPersistent) : nullptr)
	{
		Batcher->ClearBatch(CollabSessionViewport::FrustumBatchId(Participant.Id));
	}
}

void FCollabSession::RefreshHighlights()
{
	TMap<TWeakObjectPtr<UPrimitiveComponent>, FColor> Wanted;
	TArray<int32> Ids;
	Participants.GetKeys(Ids);
	Ids.Sort();
	for (const int32 Id : Ids)
	{
		FLinearColor Color = GetParticipantColor(Id);
		Color.A = CollabSessionViewport::SelectionOverlayOpacity;
		const FColor Overlay = Color.ToFColor(true);
		for (const TWeakObjectPtr<AActor>& WeakActor : Participants[Id].SelectedActors)
		{
			if (AActor* Actor = WeakActor.Get())
			{
				Actor->ForEachComponent<UPrimitiveComponent>(true, [&Wanted, &Overlay](UPrimitiveComponent* Component)
				{
					if (!Wanted.Contains(Component))
					{
						Wanted.Add(Component, Overlay);
					}
				});
			}
		}
	}

	for (auto It = AppliedHighlights.CreateIterator(); It; ++It)
	{
		if (!Wanted.Contains(It->Key))
		{
			CollabSessionViewport::SetOverlay(It->Key.Get(), nullptr);
			It.RemoveCurrent();
		}
	}
	for (const TPair<TWeakObjectPtr<UPrimitiveComponent>, FColor>& Entry : Wanted)
	{
		const FColor* Applied = AppliedHighlights.Find(Entry.Key);
		if (!Applied || *Applied != Entry.Value)
		{
			CollabSessionViewport::SetOverlay(Entry.Key.Get(), &Entry.Value);
			AppliedHighlights.Add(Entry.Key, Entry.Value);
		}
	}
}

void FCollabSession::ClearHighlights()
{
	for (const TPair<TWeakObjectPtr<UPrimitiveComponent>, FColor>& Entry : AppliedHighlights)
	{
		CollabSessionViewport::SetOverlay(Entry.Key.Get(), nullptr);
	}
	AppliedHighlights.Reset();
}

void FCollabSession::UpdateLabels()
{
	const bool bShowNames = GetDefault<UCollabSettings>()->bShowNames;
	FVector ViewLocation;
	const bool bHasView = CollabViewport::GetViewLocation(ViewLocation);

	for (const TPair<int32, FParticipant>& Entry : Participants)
	{
		const FParticipant& Participant = Entry.Value;
		if (UTextRenderComponent* Label = Participant.Label.Get())
		{
			Label->SetVisibility(bShowNames && FollowedId != Participant.Id);
			if (bHasView)
			{
				CollabViewport::PlaceNameLabel(Label, Participant.CamLocation, CollabSessionViewport::CameraLabelLift, ViewLocation);
			}
		}
	}
}

void FCollabSession::TickAvatars(float DeltaTime, double Now)
{
	FVector ViewLocation;
	const bool bHasView = CollabViewport::GetViewLocation(ViewLocation);

	for (TPair<int32, FParticipant>& Entry : Participants)
	{
		TSharedPtr<FCollabAvatar>& Avatar = Entry.Value.Avatar;
		if (Avatar && Avatar->IsTimedOut(Now))
		{
			Avatar.Reset();
		}
		else if (Avatar)
		{
			Avatar->Tick(DeltaTime, bHasView ? &ViewLocation : nullptr);
		}
	}
}

void FCollabSession::OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources)
{
	for (TPair<int32, FParticipant>& Entry : Participants)
	{
		TSharedPtr<FCollabAvatar>& Avatar = Entry.Value.Avatar;
		if (Avatar && (!Avatar->GetActor() || Avatar->GetActor()->GetWorld() == World))
		{
			Avatar->Forget();
			Avatar.Reset();
		}
	}

	if (!World || World != DrawnWorld.Get())
	{
		return;
	}
	for (TPair<int32, FParticipant>& Entry : Participants)
	{
		FParticipant& Participant = Entry.Value;
		Participant.Camera.Reset();
		Participant.Label.Reset();
		Participant.Material.Reset();
		Participant.bCameraSpawned = false;
		Participant.SelectedActors.Reset();
		Participant.SelectionPaths.Reset();
	}
	AppliedHighlights.Reset();
	DrawnWorld.Reset();
}

void FCollabSession::PingAtCursor()
{
	FLevelEditorViewportClient* Client = CollabViewport::GetPerspectiveClient();
	UWorld* World = GetEditorWorld();
	if (!IsInSession() || !Client || !World)
	{
		return;
	}

	const FViewportCursorLocation Cursor = Client->GetCursorWorldLocationFromMousePos();
	const FVector Start = Cursor.GetOrigin();
	FHitResult Hit;
	const bool bHit = World->LineTraceSingleByChannel(Hit, Start, Start + Cursor.GetDirection() * CollabSessionViewport::PingReach, ECC_Visibility, FCollisionQueryParams(SCENE_QUERY_STAT(CollabPing), true));
	const FVector Location = bHit ? Hit.ImpactPoint : Start + Cursor.GetDirection() * 2000.0;

	ShowPing(LocalId, Location, false);
	const TSharedRef<FJsonObject> Ping = CollabProtocol::MakeMessage(TEXT("ping"));
	Ping->SetNumberField(TEXT("from"), LocalId);
	Ping->SetArrayField(TEXT("loc"), CollabProtocol::ToJson(Location));
	SendToEveryone(Ping);
}

void FCollabSession::ShowPing(int32 ParticipantId, const FVector& Location, bool bNotify)
{
	const FParticipant* Sender = Participants.Find(ParticipantId);
	if (Sender && !IsOnMyLevel(*Sender))
	{
		return;
	}
	Pings.Add({ ParticipantId, Location, FPlatformTime::Seconds() + CollabSessionViewport::PingDuration });
	RedrawPings();

	if (!bNotify || !Sender)
	{
		return;
	}
	FNotificationInfo Info(FText::Format(LOCTEXT("Pinged", "{0} pinged a spot"), FText::FromString(Sender->Name)));
	Info.ExpireDuration = static_cast<float>(CollabSessionViewport::PingDuration);
	Info.HyperlinkText = LOCTEXT("GoThere", "Go there");
	Info.Hyperlink = FSimpleDelegate::CreateLambda([Location]() { CollabViewport::FocusOn(Location); });
	FSlateNotificationManager::Get().AddNotification(Info);
}

void FCollabSession::TickPings(double Now)
{
	if (Pings.RemoveAll([Now](const FPing& Ping) { return Ping.Until < Now; }) > 0)
	{
		RedrawPings();
	}
}

void FCollabSession::RedrawPings()
{
	using namespace CollabSessionViewport;

	UWorld* Worlds[] = { GetEditorWorld(), GEditor ? GEditor->PlayWorld.Get() : nullptr };
	for (UWorld* World : Worlds)
	{
		ULineBatchComponent* Batcher = World ? World->GetLineBatcher(UWorld::ELineBatcherType::ForegroundPersistent) : nullptr;
		if (!Batcher)
		{
			continue;
		}
		Batcher->ClearBatch(PingBatchId);

		TArray<FBatchedLine> Lines;
		for (const FPing& Ping : Pings)
		{
			const FLinearColor Color = GetParticipantColor(Ping.ParticipantId);
			Lines.Emplace(Ping.Location, Ping.Location + FVector(0.f, 0.f, PingHeight), Color, -1.f, 4.f, SDPG_Foreground, PingBatchId);
			constexpr int32 Segments = 24;
			for (int32 Index = 0; Index < Segments; ++Index)
			{
				const float From = 2.f * PI * Index / Segments;
				const float To = 2.f * PI * (Index + 1) / Segments;
				Lines.Emplace(Ping.Location + FVector(FMath::Cos(From), FMath::Sin(From), 0.f) * PingRadius,
					Ping.Location + FVector(FMath::Cos(To), FMath::Sin(To), 0.f) * PingRadius, Color, -1.f, 4.f, SDPG_Foreground, PingBatchId);
			}
		}
		Batcher->DrawLines(Lines);
	}
}

FText FCollabSession::MakeLabelText(const FParticipant& Participant)
{
	const FText Name = FText::FromString(Participant.Name);
	switch (Participant.PlayMode)
	{
	case ECollabPlayMode::PlayInEditor:	return FText::Format(LOCTEXT("LabelPlaying", "{0} (playing)"), Name);
	case ECollabPlayMode::Simulate:		return FText::Format(LOCTEXT("LabelSimulating", "{0} (simulating)"), Name);
	default:							return Name;
	}
}

#undef LOCTEXT_NAMESPACE
