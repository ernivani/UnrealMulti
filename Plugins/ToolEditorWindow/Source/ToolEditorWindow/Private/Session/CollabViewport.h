#pragma once

#include "CoreMinimal.h"

class AActor;
class FLevelEditorViewportClient;
class USceneComponent;
class UTextRenderComponent;

namespace CollabViewport
{
	FLevelEditorViewportClient* GetPerspectiveClient();
	bool GetViewLocation(FVector& OutLocation);

	UTextRenderComponent* CreateNameLabel(AActor* Owner, USceneComponent* Parent, const FText& Text, const FLinearColor& Color);
	void PlaceNameLabel(UTextRenderComponent* Label, const FVector& Anchor, float Lift, const FVector& ViewLocation);

	void DestroyActor(AActor* Actor);
	void FocusOn(const FVector& Location);
}
