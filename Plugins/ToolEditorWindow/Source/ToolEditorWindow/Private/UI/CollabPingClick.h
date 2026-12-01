#pragma once

#include "CoreMinimal.h"
#include "Framework/Application/IInputProcessor.h"

class FCollabSession;

class FCollabPingClick : public IInputProcessor
{
public:
	explicit FCollabPingClick(TWeakPtr<FCollabSession> InSession) : Session(MoveTemp(InSession)) {}

	virtual void Tick(const float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor) override {}
	virtual bool HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override;
	virtual bool HandleMouseButtonUpEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override;
	virtual const TCHAR* GetDebugName() const override { return TEXT("CollabPingClick"); }

private:
	TWeakPtr<FCollabSession> Session;
	bool bPressed = false;
	FVector2D PressPosition = FVector2D::ZeroVector;
	double PressTime = 0.0;
};
