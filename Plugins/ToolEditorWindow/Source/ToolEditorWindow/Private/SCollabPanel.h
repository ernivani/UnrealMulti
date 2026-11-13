// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class FCollabSession;
class SEditableTextBox;

/** UI for creating / joining a presence session. All the logic lives in FCollabSession. */
class SCollabPanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SCollabPanel) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<FCollabSession>& InSession);

private:
	FReply OnHostClicked();
	FReply OnCopyLinkClicked();
	FReply OnJoinClicked();
	FReply OnGoToPeerClicked();
	FReply OnFollowClicked();
	FReply OnDisconnectClicked();

	void ApplyLocalName();

	bool IsIdle() const;
	bool IsActive() const;
	bool IsPortEnabled() const;
	EVisibility GetInviteVisibility() const;
	EVisibility GetPeerVisibility() const;
	EVisibility GetLevelWarningVisibility() const;
	FText GetInviteLinkText() const;
	FText GetStatusText() const;
	FSlateColor GetStatusColor() const;
	FText GetPeerText() const;
	FText GetLevelWarningText() const;
	FText GetFollowButtonText() const;
	FText GetFollowedText() const;
	EVisibility GetFollowedVisibility() const;

	TSharedPtr<FCollabSession> Session;
	TSharedPtr<SEditableTextBox> NameBox;
	TSharedPtr<SEditableTextBox> LinkBox;
	int32 Port = 7777;
};
