#include "UI/CollabPingClick.h"

#include "Editor.h"
#include "LevelEditorViewport.h"
#include "Session/CollabSession.h"
#include "Slate/SceneViewport.h"

namespace CollabPingClick
{
	constexpr float MaxClickTravel = 6.f;
	constexpr double MaxClickDuration = 0.35;
}

bool FCollabPingClick::HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetEffectingButton() == EKeys::MiddleMouseButton)
	{
		bPressed = true;
		PressPosition = MouseEvent.GetScreenSpacePosition();
		PressTime = FPlatformTime::Seconds();
	}
	return false;
}

bool FCollabPingClick::HandleMouseButtonUpEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetEffectingButton() != EKeys::MiddleMouseButton || !bPressed)
	{
		return false;
	}
	bPressed = false;

	const bool bClick = FVector2D::Distance(MouseEvent.GetScreenSpacePosition(), PressPosition) <= CollabPingClick::MaxClickTravel
		&& FPlatformTime::Seconds() - PressTime <= CollabPingClick::MaxClickDuration
		&& !MouseEvent.GetModifierKeys().AnyModifiersDown();
	const TSharedPtr<FCollabSession> Pinned = Session.Pin();
	const FLevelEditorViewportClient* Client = GCurrentLevelEditingViewportClient;
	const FSceneViewport* Viewport = Client ? static_cast<const FSceneViewport*>(Client->Viewport) : nullptr;
	const bool bInViewport = Viewport && Client->IsPerspective() && Viewport->GetCachedGeometry().IsUnderLocation(MouseEvent.GetScreenSpacePosition());
	if (bClick && bInViewport && Pinned && Pinned->IsInSession() && !(GEditor && GEditor->PlayWorld))
	{
		Pinned->PingAtCursor();
	}
	return false;
}
