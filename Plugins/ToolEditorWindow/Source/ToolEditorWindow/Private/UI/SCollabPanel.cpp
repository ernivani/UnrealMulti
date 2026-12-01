#include "UI/SCollabPanel.h"

#include "HAL/PlatformApplicationMisc.h"
#include "Session/CollabSession.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "UI/CollabSettings.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SCollabPanel"

namespace CollabPanel
{
	constexpr float Gap = 4.f;
	constexpr float Edge = 8.f;
	constexpr float SectionGap = 12.f;

	UCollabSettings* Settings()
	{
		return GetMutableDefault<UCollabSettings>();
	}

	void SaveSettings()
	{
		Settings()->SaveConfig();
	}

	EVisibility VisibleIf(bool bVisible)
	{
		return bVisible ? EVisibility::Visible : EVisibility::Collapsed;
	}

	TSharedRef<SWidget> MakeHeader(const FText& Text)
	{
		return SNew(STextBlock)
			.Text(Text)
			.TextStyle(FAppStyle::Get(), "NormalText.Important");
	}

	TSharedRef<SWidget> MakeLabeledRow(const FText& Label, const TSharedRef<SWidget>& Field)
	{
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, Edge, 0.f)
			[
				SNew(STextBlock).Text(Label)
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.f)
			[
				Field
			];
	}

	TSharedRef<SWidget> MakeFieldWithButton(const TSharedRef<SWidget>& Field, const TSharedRef<SWidget>& Button)
	{
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.f)
			.Padding(0.f, 0.f, Edge, 0.f)
			[
				Field
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			[
				Button
			];
	}

	FText DescribeParticipant(const FCollabParticipantInfo& Info)
	{
		TArray<FText> Parts;
		Parts.Add(Info.bIsHost
			? FText::Format(LOCTEXT("HostName", "{0} (host)"), FText::FromString(Info.Name))
			: FText::FromString(Info.Name));

		if (Info.PlayMode == ECollabPlayMode::PlayInEditor)
		{
			Parts.Add(LOCTEXT("Playing", "playing"));
		}
		else if (Info.PlayMode == ECollabPlayMode::Simulate)
		{
			Parts.Add(LOCTEXT("Simulating", "simulating"));
		}

		Parts.Add(Info.UnresolvedCount > 0
			? FText::Format(LOCTEXT("SelectedSomeMissing", "{0} selected ({1} not found here)"), Info.SelectionCount, Info.UnresolvedCount)
			: FText::Format(LOCTEXT("Selected", "{0} selected"), Info.SelectionCount));

		if (Info.bFollowsMe)
		{
			Parts.Add(LOCTEXT("FollowsYou", "follows your view"));
		}
		if (Info.bOnOtherLevel)
		{
			Parts.Add(LOCTEXT("OtherLevel", "on another level"));
		}
		if (Info.bDiverged)
		{
			Parts.Add(LOCTEXT("TheirLevelDiffers", "their level differs"));
		}
		return FText::Join(LOCTEXT("PartSeparator", " · "), Parts);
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

			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				MakeLabeledRow(LOCTEXT("NameLabel", "Your name"),
					SNew(SEditableTextBox)
					.Text_Lambda([]() { return FText::FromString(Settings()->DisplayName); })
					.HintText_Lambda([]() { return FText::FromString(FPlatformProcess::UserName()); })
					.OnTextCommitted_Lambda([](const FText& Text, ETextCommit::Type) { Settings()->DisplayName = Text.ToString().Left(UCollabSettings::MaxNameLength); SaveSettings(); })
					.IsEnabled(IdleOnly))
			]

			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, SectionGap, 0.f, Gap) [ MakeHeader(LOCTEXT("HostHeader", "Host")) ]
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
				.ToolTip(LOCTEXT("TransportRelayTooltip", "Works from anywhere: both editors connect out to the relay, nothing to open or configure."))
				+ SSegmentedControl<ECollabTransport>::Slot(ECollabTransport::Direct)
				.Text(LOCTEXT("TransportDirect", "LAN"))
				.ToolTip(LOCTEXT("TransportDirectTooltip", "Guests connect straight to your TCP port: same local network, or a VPN."))
				+ SSegmentedControl<ECollabTransport>::Slot(ECollabTransport::MessageBus)
				.Text(LOCTEXT("TransportBus", "Message Bus"))
				.ToolTip(LOCTEXT("TransportBusTooltip", "Unreal's Message Bus: editors on the local network find each other, no address in the link."))
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, 0.f, 0.f, Gap)
			[
				SNew(SBox)
				.Visibility_Lambda([]() { return VisibleIf(Settings()->Transport == ECollabTransport::Direct); })
				[
					MakeLabeledRow(LOCTEXT("PortLabel", "Port"),
						SNew(SSpinBox<int32>)
						.MinValue(1024)
						.MaxValue(65535)
						.Delta(1)
						.Value_Lambda([]() { return Settings()->DefaultPort; })
						.OnValueCommitted_Lambda([](int32 Port, ETextCommit::Type) { Settings()->DefaultPort = Port; SaveSettings(); })
						.IsEnabled(IdleOnly))
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, 0.f, 0.f, Gap)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([]() { return Settings()->bSyncLevelEdits ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([](ECheckBoxState State) { Settings()->bSyncLevelEdits = State == ECheckBoxState::Checked; SaveSettings(); })
				.IsEnabled(IdleOnly)
				.ToolTipText(LOCTEXT("SyncEditsTooltip", "Everyone's edits apply for everyone, and only the host saves the level.\nOff: cameras and selections only, nobody's level is touched."))
				[
					SNew(STextBlock).Text(LOCTEXT("SyncEdits", "Synchronize level edits"))
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Left)
			[
				SNew(SButton)
				.Text(LOCTEXT("HostButton", "Host a session"))
				.OnClicked(this, &SCollabPanel::OnHostClicked)
				.IsEnabled(IdleOnly)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Gap, 0.f, 0.f)
			[
				SNew(SBox)
				.Visibility_Lambda([this]() { return VisibleIf(!Session->GetInviteLink().IsEmpty()); })
				[
					MakeFieldWithButton(
						SNew(SEditableTextBox)
						.Text_Lambda([this]() { return FText::FromString(Session->GetInviteLink()); })
						.IsReadOnly(true),
						SNew(SButton)
						.Text(LOCTEXT("CopyButton", "Copy"))
						.OnClicked(this, &SCollabPanel::OnCopyLinkClicked))
				]
			]

			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, SectionGap, 0.f, Gap) [ MakeHeader(LOCTEXT("JoinHeader", "Join")) ]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				MakeFieldWithButton(
					SAssignNew(LinkBox, SEditableTextBox)
					.HintText(LOCTEXT("LinkHint", "Paste the invite link"))
					.IsEnabled(IdleOnly),
					SNew(SButton)
					.Text(LOCTEXT("JoinButton", "Join"))
					.OnClicked(this, &SCollabPanel::OnJoinClicked)
					.IsEnabled(IdleOnly))
			]

			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, SectionGap, 0.f, Gap) [ MakeHeader(LOCTEXT("SessionHeader", "Session")) ]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(STextBlock)
				.Text_Lambda([this]() { return Session->GetStatusText(); })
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
				.Visibility_Lambda([this]() { return VisibleIf(Session->IsSavingLocked()); })
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Gap, 0.f, 0.f)
			[
				SNew(SBox)
				.Visibility_Lambda([this]() { return VisibleIf(Session->IsLevelDiverged()); })
				[
					MakeFieldWithButton(
						SNew(STextBlock)
						.Text(LOCTEXT("Diverged", "Your level no longer matches the host's."))
						.ColorAndOpacity(FStyleColors::Warning)
						.AutoWrapText(true),
						SNew(SButton)
						.Text(LOCTEXT("Resync", "Resync from host"))
						.ToolTipText(LOCTEXT("ResyncTooltip", "Replaces every actor that differs from the host's level with the host's version (one undo step)."))
						.OnClicked(this, &SCollabPanel::OnResyncClicked)
						.IsEnabled_Lambda([this]() { return Session->CanResync(); }))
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
				.Visibility_Lambda([this]() { return VisibleIf(!Session->GetEditWarning().IsEmpty()); })
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Edge, 0.f, 0.f)
			[
				SAssignNew(ParticipantList, SVerticalBox)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(STextBlock)
				.Text(LOCTEXT("PingHint", "Middle-click in the viewport to show the others a spot."))
				.TextStyle(FAppStyle::Get(), "NormalText.Subdued")
				.AutoWrapText(true)
				.Visibility_Lambda([this]() { return VisibleIf(Session->IsInSession()); })
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Edge, 0.f, 0.f)
			.HAlign(HAlign_Left)
			[
				SNew(SButton)
				.Text(this, &SCollabPanel::GetLeaveText)
				.OnClicked(this, &SCollabPanel::OnLeaveClicked)
				.IsEnabled_Lambda([this]() { return !IsIdle() || Session->IsReconnecting(); })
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
				return Current ? DescribeParticipant(*Current) : FText::GetEmpty();
			})
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.Padding(Edge, 0.f, 0.f, 0.f)
		[
			SNew(SButton)
			.Text_Lambda([this, Id]() { return Session->GetFollowedId() == Id ? LOCTEXT("StopFollowing", "Stop") : LOCTEXT("Follow", "Follow"); })
			.ToolTipText(LOCTEXT("FollowTooltip", "Your view follows theirs. To just peek, select their camera in the viewport."))
			.OnClicked(this, &SCollabPanel::OnFollowClicked, Id)
			.IsEnabled(this, &SCollabPanel::HasCamera, Id)
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.Padding(Gap, 0.f, 0.f, 0.f)
		[
			SNew(SButton)
			.Text(LOCTEXT("GoTo", "Go to"))
			.OnClicked(this, &SCollabPanel::OnGoToClicked, Id)
			.IsEnabled(this, &SCollabPanel::HasCamera, Id)
		];
}

const FCollabParticipantInfo* SCollabPanel::FindParticipant(int32 Id) const
{
	return Participants.FindByPredicate([Id](const FCollabParticipantInfo& Info) { return Info.Id == Id; });
}

bool SCollabPanel::HasCamera(int32 Id) const
{
	const FCollabParticipantInfo* Info = FindParticipant(Id);
	return Info && Info->bHasCamera;
}

bool SCollabPanel::IsIdle() const
{
	return Session->IsIdle();
}

FText SCollabPanel::GetLeaveText() const
{
	if (Session->IsReconnecting() && IsIdle())
	{
		return LOCTEXT("StopReconnecting", "Stop reconnecting");
	}
	return Session->GetPhase() == FCollabSession::EPhase::Hosting ? LOCTEXT("CloseSession", "Close session") : LOCTEXT("LeaveSession", "Leave session");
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

FReply SCollabPanel::OnFollowClicked(int32 Id)
{
	if (Session->GetFollowedId() == Id)
	{
		Session->StopFollowing();
	}
	else
	{
		Session->Follow(Id);
	}
	return FReply::Handled();
}

FReply SCollabPanel::OnGoToClicked(int32 Id)
{
	Session->GoTo(Id);
	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE
