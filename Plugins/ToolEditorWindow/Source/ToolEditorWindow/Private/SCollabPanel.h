// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class FCollabSession;
class SEditableTextBox;
class SVerticalBox;
struct FCollabParticipantInfo;

/** UI for hosting / joining a session and seeing who's in it. All the logic lives in FCollabSession. */
class SCollabPanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SCollabPanel) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<FCollabSession>& InSession);
	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

private:
	void RebuildParticipants();
	TSharedRef<SWidget> MakeParticipantRow(const FCollabParticipantInfo& Info);
	const FCollabParticipantInfo* FindParticipant(int32 Id) const;

	FReply OnHostClicked();
	FReply OnCopyLinkClicked();
	FReply OnJoinClicked();
	FReply OnLeaveClicked();
	FReply OnResyncClicked();

	bool IsIdle() const;
	FText GetStatusText() const;
	FSlateColor GetStatusColor() const;

	TSharedPtr<FCollabSession> Session;
	TSharedPtr<SEditableTextBox> LinkBox;
	TSharedPtr<SVerticalBox> ParticipantList;
	uint32 ShownRosterVersion = MAX_uint32;
	/** Refreshed every tick for the rows' text. */
	TArray<FCollabParticipantInfo> Participants;
};
