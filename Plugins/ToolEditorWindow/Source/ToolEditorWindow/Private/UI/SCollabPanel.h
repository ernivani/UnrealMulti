#pragma once

#include "CoreMinimal.h"
#include "Session/CollabSession.h"
#include "Widgets/SCompoundWidget.h"

class SEditableTextBox;
class SVerticalBox;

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
	bool HasCamera(int32 Id) const;

	bool IsIdle() const;
	FText GetLeaveText() const;
	FSlateColor GetStatusColor() const;

	FReply OnHostClicked();
	FReply OnCopyLinkClicked();
	FReply OnJoinClicked();
	FReply OnLeaveClicked();
	FReply OnResyncClicked();
	FReply OnFollowClicked(int32 Id);
	FReply OnGoToClicked(int32 Id);

	TSharedPtr<FCollabSession> Session;
	TSharedPtr<SEditableTextBox> LinkBox;
	TSharedPtr<SVerticalBox> ParticipantList;
	TArray<FCollabParticipantInfo> Participants;
	uint32 ShownRosterVersion = MAX_uint32;
};
