#include "Session/CollabViewport.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/TextRenderComponent.h"
#include "Editor.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "LevelEditorViewport.h"

namespace CollabViewport
{
	FLevelEditorViewportClient* GetPerspectiveClient()
	{
		if (GCurrentLevelEditingViewportClient && GCurrentLevelEditingViewportClient->IsPerspective())
		{
			return GCurrentLevelEditingViewportClient;
		}
		if (GEditor)
		{
			for (FLevelEditorViewportClient* Client : GEditor->GetLevelViewportClients())
			{
				if (Client && Client->IsPerspective())
				{
					return Client;
				}
			}
		}
		return nullptr;
	}

	bool GetViewLocation(FVector& OutLocation)
	{
		const APlayerController* Player = GEditor && GEditor->PlayWorld ? GEditor->PlayWorld->GetFirstPlayerController() : nullptr;
		if (Player && Player->PlayerCameraManager)
		{
			OutLocation = Player->PlayerCameraManager->GetCameraLocation();
			return true;
		}
		if (const FLevelEditorViewportClient* Client = GetPerspectiveClient())
		{
			OutLocation = Client->GetViewLocation();
			return true;
		}
		return false;
	}

	UTextRenderComponent* CreateNameLabel(AActor* Owner, USceneComponent* Parent, const FText& Text, const FLinearColor& Color)
	{
		UTextRenderComponent* Label = NewObject<UTextRenderComponent>(Owner, NAME_None, RF_Transient);
		Label->SetupAttachment(Parent);
		Label->SetUsingAbsoluteLocation(true);
		Label->SetUsingAbsoluteRotation(true);
		Label->SetUsingAbsoluteScale(true);
		Label->SetText(Text);
		Label->SetTextRenderColor(Color.ToFColor(true));
		Label->SetHorizontalAlignment(EHTA_Center);
		Label->SetVerticalAlignment(EVRTA_TextBottom);
		Label->SetWorldSize(24.f);
		Label->SetCastShadow(false);
		Label->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Label->RegisterComponent();
		return Label;
	}

	void PlaceNameLabel(UTextRenderComponent* Label, const FVector& Anchor, float Lift, const FVector& ViewLocation)
	{
		const float Scale = FMath::Clamp(static_cast<float>(FVector::Dist(ViewLocation, Anchor) / 800.0), 0.25f, 40.f);
		const FVector Location = Anchor + FVector(0.f, 0.f, Lift * Scale);
		Label->SetWorldLocationAndRotation(Location, (ViewLocation - Location).Rotation());
		Label->SetWorldScale3D(FVector(Scale));
	}

	void FocusOn(const FVector& Location)
	{
		if (FLevelEditorViewportClient* Client = GetPerspectiveClient())
		{
			Client->SetViewLocation(Location - Client->GetViewRotation().Vector() * 600.0);
			Client->Invalidate();
		}
	}

	void DestroyActor(AActor* Actor)
	{
		if (!Actor)
		{
			return;
		}
		if (GEditor && Actor->IsSelected())
		{
			GEditor->SelectActor(Actor, false, true);
		}
		if (UWorld* World = Actor->GetWorld())
		{
			World->DestroyActor(Actor);
		}
	}
}
