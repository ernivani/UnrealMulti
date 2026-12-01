// Copyright Epic Games, Inc. All Rights Reserved.

#include "SCollabPanel.h"

#include "CollabSession.h"
#include "CollabSettings.h"
#include "HAL/PlatformApplicationMisc.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SCollabPanel"

namespace CollabPanel
{
	// One spacing scale for the whole panel
	constexpr float Gap = 4.f;
	constexpr float Edge = 8.f;
	constexpr float SectionGap = 12.f;

	TSharedRef<SWidget> MakeHeader(const FText& Text)
	{
		return SNew(STextBlock)
			.Text(Text)
			.TextStyle(FAppStyle::Get(), "NormalText.Important");
	}

	UCollabSettings* Settings()
	{
		return GetMutableDefault<UCollabSettings>();
	}

	void SaveSettings()
	{
		Settings()->SaveConfig();
	}

	TSharedRef<SWidget> MakeCheckBox(const FText& Label, const FText& Tooltip, TFunction<bool()> Get, TFunction<void(bool)> Set, TAttribute<bool> Enabled)
	{
		return SNew(SCheckBox)
			.IsChecked_Lambda([Get]() { return Get() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([Set](ECheckBoxState State) { Set(State == ECheckBoxState::Checked); SaveSettings(); })
			.IsEnabled(Enabled)
			.ToolTipText(Tooltip)
			[
				SNew(STextBlock).Text(Label)
			];
	}
}

void SCollabPanel::Construct(const FArguments& InArgs, const TSharedRef<FCollabSession>& InSession)
{
	using namespace CollabPanel;
	Session = InSession;
	const TAttribute<bool> IdleOnly = TAttribute<bool>::CreateSP(this, &SCollabPanel::IsIdle);

	ChildSlot
	[
		SNew(SScrollBox)
		+ SScrollBox::Slot()
		.Padding(Edge)
		[
			SNew(SVerticalBox)

			// Name
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.f, 0.f, Edge, 0.f)
				[
					SNew(STextBlock).Text(LOCTEXT("NameLabel", "Your name"))
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				[
					SNew(SEditableTextBox)
					.Text_Lambda([]() { return FText::FromString(Settings()->DisplayName); })
					.HintText_Lambda([]() { return FText::FromString(FPlatformProcess::UserName()); })
					.OnTextCommitted_Lambda([](const FText& Text, ETextCommit::Type) { Settings()->DisplayName = Text.ToString().Left(32); SaveSettings(); })
					.IsEnabled(IdleOnly)
				]
			]

			// Host
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, SectionGap, 0.f, Gap) [ MakeHeader(LOCTEXT("HostHeader", "Host")) ]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, 0.f, 0.f, Gap)
			[
				MakeCheckBox(
					LOCTEXT("SyncEdits", "Synchronize level edits"),
					LOCTEXT("SyncEditsTooltip", "Everyone's moves, edits, spawns, deletes and undos are applied for everyone, and only the host can save the level.\nOff: presence only (cameras and selections), nobody's level is touched."),
					[]() { return Settings()->bSyncLevelEdits; }, [](bool b) { Settings()->bSyncLevelEdits = b; }, IdleOnly)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, 0.f, 0.f, Gap)
			[
				SNew(SSegmentedControl<ECollabTransport>)
				.Value_Lambda([]() { return Settings()->Transport; })
				.OnValueChanged_Lambda([](ECollabTransport Transport) { Settings()->Transport = Transport; SaveSettings(); })
				.IsEnabled(IdleOnly)
				+ SSegmentedControl<ECollabTransport>::Slot(ECollabTransport::Relay)
				.Text(LOCTEXT("TransportRelay", "Internet"))
				.ToolTip(LOCTEXT("TransportRelayTooltip", "Works from anywhere: both editors connect out to the relay server, nothing to open or configure.\nThe relay only passes the traffic along. Server: Editor Preferences > Plugins > Collab Presence."))
				+ SSegmentedControl<ECollabTransport>::Slot(ECollabTransport::Direct)
				.Text(LOCTEXT("TransportDirect", "LAN"))
				.ToolTip(LOCTEXT("TransportDirectTooltip", "Guests connect straight to your TCP port: same local network, or a VPN."))
				+ SSegmentedControl<ECollabTransport>::Slot(ECollabTransport::MessageBus)
				.Text(LOCTEXT("TransportBus", "Message Bus"))
				.ToolTip(LOCTEXT("TransportBusTooltip", "Unreal's internal Message Bus (UdpMessaging): editors on the local network find each other, the link has no IP address."))
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.f, 0.f, Edge, 0.f)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("PortLabel", "Port"))
					.Visibility_Lambda([]() { return Settings()->Transport == ECollabTransport::Direct ? EVisibility::Visible : EVisibility::Collapsed; })
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.f, 0.f, Edge, 0.f)
				[
					SNew(SBox)
					.WidthOverride(80.f)
					.Visibility_Lambda([]() { return Settings()->Transport == ECollabTransport::Direct ? EVisibility::Visible : EVisibility::Collapsed; })
					[
						SNew(SSpinBox<int32>)
						.MinValue(1024)
						.MaxValue(65535)
						.Delta(1)
						.Value_Lambda([]() { return Settings()->DefaultPort; })
						.OnValueCommitted_Lambda([](int32 Port, ETextCommit::Type) { Settings()->DefaultPort = Port; SaveSettings(); })
						.IsEnabled(IdleOnly)
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.Text(LOCTEXT("HostButton", "Host a session"))
					.OnClicked(this, &SCollabPanel::OnHostClicked)
					.IsEnabled(IdleOnly)
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Gap, 0.f, 0.f)
			[
				SNew(SHorizontalBox)
				.Visibility_Lambda([this]() { return Session->GetInviteLink().IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				.Padding(0.f, 0.f, Edge, 0.f)
				[
					SNew(SEditableTextBox)
					.Text_Lambda([this]() { return FText::FromString(Session->GetInviteLink()); })
					.IsReadOnly(true)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.Text(LOCTEXT("CopyButton", "Copy"))
					.OnClicked(this, &SCollabPanel::OnCopyLinkClicked)
				]
			]

			// Join
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, SectionGap, 0.f, Gap) [ MakeHeader(LOCTEXT("JoinHeader", "Join")) ]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				.Padding(0.f, 0.f, Edge, 0.f)
				[
					SAssignNew(LinkBox, SEditableTextBox)
					.HintText(LOCTEXT("LinkHint", "Paste the invite link (udcollab://...)"))
					.IsEnabled(IdleOnly)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.Text(LOCTEXT("JoinButton", "Join"))
					.OnClicked(this, &SCollabPanel::OnJoinClicked)
					.IsEnabled(IdleOnly)
				]
			]

			// Session
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, SectionGap, 0.f, Gap) [ MakeHeader(LOCTEXT("SessionHeader", "Session")) ]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(STextBlock)
				.Text(this, &SCollabPanel::GetStatusText)
				.ColorAndOpacity(this, &SCollabPanel::GetStatusColor)
				.AutoWrapText(true)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Gap, 0.f, 0.f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("SaveLocked", "Only the host saves the level during the session. Your edits reach the host, who saves them."))
				.TextStyle(FAppStyle::Get(), "NormalText.Subdued")
				.AutoWrapText(true)
				.Visibility_Lambda([this]() { return Session->IsSavingLocked() ? EVisibility::Visible : EVisibility::Collapsed; })
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Gap, 0.f, 0.f)
			[
				SNew(SHorizontalBox)
				.Visibility_Lambda([this]() { return Session->IsLevelDiverged() ? EVisibility::Visible : EVisibility::Collapsed; })
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("Diverged", "Your level no longer matches the host's."))
					.ColorAndOpacity(FStyleColors::Warning)
					.AutoWrapText(true)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(Edge, 0.f, 0.f, 0.f)
				[
					SNew(SButton)
					.Text(LOCTEXT("Resync", "Resync from host"))
					.ToolTipText(LOCTEXT("ResyncTooltip", "Replaces every actor that differs from the host's level with the host's version (one undo step)."))
					.OnClicked(this, &SCollabPanel::OnResyncClicked)
					.IsEnabled_Lambda([this]() { return Session->CanResync(); })
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Gap, 0.f, 0.f)
			[
				SNew(STextBlock)
				.Text_Lambda([this]() { return Session->GetEditWarning(); })
				.ColorAndOpacity(FStyleColors::Warning)
				.AutoWrapText(true)
				.Visibility_Lambda([this]() { return Session->GetEditWarning().IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Edge, 0.f, 0.f)
			[
				SAssignNew(ParticipantList, SVerticalBox)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Edge, 0.f, 0.f)
			.HAlign(HAlign_Left)
			[
				SNew(SButton)
				.Text_Lambda([this]() { return Session->GetPhase() == FCollabSession::EPhase::Hosting ? LOCTEXT("CloseSession", "Close session") : LOCTEXT("LeaveSession", "Leave session"); })
				.OnClicked(this, &SCollabPanel::OnLeaveClicked)
				.IsEnabled_Lambda([this]() { return !IsIdle(); })
			]
		]
	];
}

void SCollabPanel::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

	Participants = Session->GetParticipants();
	if (ShownRosterVersion != Session->GetRosterVersion())
	{
		ShownRosterVersion = Session->GetRosterVersion();
		RebuildParticipants();
	}
}

const FCollabParticipantInfo* SCollabPanel::FindParticipant(int32 Id) const
{
	return Participants.FindByPredicate([Id](const FCollabParticipantInfo& Info) { return Info.Id == Id; });
}

void SCollabPanel::RebuildParticipants()
{
	ParticipantList->ClearChildren();
	for (const FCollabParticipantInfo& Info : Participants)
	{
		ParticipantList->AddSlot()
		.AutoHeight()
		.Padding(0.f, 0.f, 0.f, CollabPanel::Gap)
		[
			MakeParticipantRow(Info)
		];
	}
}

TSharedRef<SWidget> SCollabPanel::MakeParticipantRow(const FCollabParticipantInfo& Info)
{
	using namespace CollabPanel;
	const int32 Id = Info.Id;

	return SNew(SHorizontalBox)
		// Legend: same color as their camera and the tint on what they select
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0.f, 0.f, Edge, 0.f)
		[
			SNew(SBox)
			.WidthOverride(10.f)
			.HeightOverride(10.f)
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush("WhiteBrush"))
				.ColorAndOpacity(Info.Color)
			]
		]
		+ SHorizontalBox::Slot()
		.FillWidth(1.f)
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.AutoWrapText(true)
			.Text_Lambda([this, Id]()
			{
				const FCollabParticipantInfo* Current = FindParticipant(Id);
				if (!Current)
				{
					return FText::GetEmpty();
				}
				FText Text = FText::Format(LOCTEXT("ParticipantLine", "{0}{1} · {2} selected"),
					FText::FromString(Current->Name),
					Current->bIsHost ? LOCTEXT("HostSuffix", " (host)") : FText::GetEmpty(),
					FText::AsNumber(Current->SelectionCount));
				if (Current->UnresolvedCount > 0)
				{
					Text = FText::Format(LOCTEXT("Unresolved", "{0} (+{1} not found here)"), Text, FText::AsNumber(Current->UnresolvedCount));
				}
				if (Current->bFollowsMe)
				{
					Text = FText::Format(LOCTEXT("FollowsYou", "{0} · follows your view"), Text);
				}
				if (Current->bOnOtherLevel)
				{
					Text = FText::Format(LOCTEXT("OtherLevel", "{0} · on another level"), Text);
				}
				if (Current->bDiverged)
				{
					Text = FText::Format(LOCTEXT("TheirLevelDiffers", "{0} · their level differs"), Text);
				}
				if (Current->PlayMode == ECollabPlayMode::PlayInEditor)
				{
					Text = FText::Format(LOCTEXT("InPie", "{0} · ▶ in Play (PIE)"), Text);
				}
				else if (Current->PlayMode == ECollabPlayMode::Simulate)
				{
					Text = FText::Format(LOCTEXT("InSimulate", "{0} · ▶ simulating"), Text);
				}
				return Text;
			})
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.Padding(Edge, 0.f, 0.f, 0.f)
		[
			SNew(SButton)
			.Text_Lambda([this, Id]() { return Session->GetFollowedId() == Id ? LOCTEXT("StopFollowing", "Stop") : LOCTEXT("Follow", "Follow"); })
			.ToolTipText(LOCTEXT("FollowTooltip", "Your view follows theirs. To just peek, select their camera in the viewport: Unreal shows its preview in a corner."))
			.OnClicked_Lambda([this, Id]()
			{
				Session->GetFollowedId() == Id ? Session->StopFollowing() : Session->Follow(Id);
				return FReply::Handled();
			})
			.IsEnabled_Lambda([this, Id]() { const FCollabParticipantInfo* Current = FindParticipant(Id); return Current && Current->bHasCamera; })
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.Padding(Gap, 0.f, 0.f, 0.f)
		[
			SNew(SButton)
			.Text(LOCTEXT("GoTo", "Go to"))
			.OnClicked_Lambda([this, Id]() { Session->GoTo(Id); return FReply::Handled(); })
			.IsEnabled_Lambda([this, Id]() { const FCollabParticipantInfo* Current = FindParticipant(Id); return Current && Current->bHasCamera; })
		];
}

FReply SCollabPanel::OnHostClicked()
{
	Session->Host();
	return FReply::Handled();
}

FReply SCollabPanel::OnCopyLinkClicked()
{
	FPlatformApplicationMisc::ClipboardCopy(*Session->GetInviteLink());
	return FReply::Handled();
}

FReply SCollabPanel::OnJoinClicked()
{
	Session->Join(LinkBox->GetText().ToString());
	return FReply::Handled();
}

FReply SCollabPanel::OnLeaveClicked()
{
	Session->Leave();
	return FReply::Handled();
}

FReply SCollabPanel::OnResyncClicked()
{
	Session->RequestResync();
	return FReply::Handled();
}

bool SCollabPanel::IsIdle() const
{
	return Session->IsIdle();
}

FText SCollabPanel::GetStatusText() const
{
	return Session->GetStatusText();
}

FSlateColor SCollabPanel::GetStatusColor() const
{
	switch (Session->GetStatusKind())
	{
	case FCollabSession::EStatusKind::Ok:		return FStyleColors::Success;
	case FCollabSession::EStatusKind::Warning:	return FStyleColors::Warning;
	case FCollabSession::EStatusKind::Error:	return FStyleColors::Error;
	default:									return FSlateColor::UseForeground();
	}
}

#undef LOCTEXT_NAMESPACE
