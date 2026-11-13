// Copyright Epic Games, Inc. All Rights Reserved.

#include "SCollabPanel.h"

#include "CollabSession.h"
#include "HAL/PlatformApplicationMisc.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SCollabPanel"

namespace CollabPanel
{
	// Single spacing scale for the whole panel
	constexpr float Gap = 4.f;
	constexpr float Edge = 8.f;
	constexpr float SectionGap = 12.f;

	TSharedRef<SWidget> MakeHeader(const FText& Text)
	{
		return SNew(STextBlock)
			.Text(Text)
			.TextStyle(FAppStyle::Get(), "NormalText.Important");
	}
}

void SCollabPanel::Construct(const FArguments& InArgs, const TSharedRef<FCollabSession>& InSession)
{
	Session = InSession;

	using namespace CollabPanel;

	ChildSlot
	[
		SNew(SBox)
		.Padding(Edge)
		[
			SNew(SVerticalBox)

			// Local name
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.f, 0.f, Edge, 0.f)
				[
					SNew(STextBlock).Text(LOCTEXT("NameLabel", "Ton nom"))
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				[
					SAssignNew(NameBox, SEditableTextBox)
					.Text(FText::FromString(Session->LocalName))
					.IsEnabled(this, &SCollabPanel::IsIdle)
				]
			]

			// Host
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, SectionGap, 0.f, Gap)
			[
				MakeHeader(LOCTEXT("HostHeader", "Héberger"))
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, 0.f, 0.f, Gap)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([this]() { return Session->bUseMessageBus ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState NewState) { Session->bUseMessageBus = NewState == ECheckBoxState::Checked; })
				.IsEnabled(this, &SCollabPanel::IsIdle)
				.ToolTipText(LOCTEXT("BusTooltip", "Passe par le Message Bus interne d'Unreal (UdpMessaging) au lieu d'un port TCP. Les éditeurs du réseau local se trouvent tout seuls : le lien ne contient plus d'IP."))
				[
					SNew(STextBlock).Text(LOCTEXT("BusCheckbox", "Utiliser le Message Bus d'Unreal"))
				]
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
					SNew(STextBlock).Text(LOCTEXT("PortLabel", "Port"))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.f, 0.f, Edge, 0.f)
				[
					SNew(SBox)
					.WidthOverride(80.f)
					[
						SNew(SSpinBox<int32>)
						.MinValue(1024)
						.MaxValue(65535)
						.Delta(1)
						.Value_Lambda([this]() { return Port; })
						.OnValueChanged_Lambda([this](int32 NewPort) { Port = NewPort; })
						.IsEnabled(this, &SCollabPanel::IsPortEnabled)
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.Text(LOCTEXT("HostButton", "Créer une session"))
					.OnClicked(this, &SCollabPanel::OnHostClicked)
					.IsEnabled(this, &SCollabPanel::IsIdle)
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Gap, 0.f, 0.f)
			[
				SNew(SHorizontalBox)
				.Visibility(this, &SCollabPanel::GetInviteVisibility)
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				.Padding(0.f, 0.f, Edge, 0.f)
				[
					SNew(SEditableTextBox)
					.Text(this, &SCollabPanel::GetInviteLinkText)
					.IsReadOnly(true)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.Text(LOCTEXT("CopyButton", "Copier"))
					.OnClicked(this, &SCollabPanel::OnCopyLinkClicked)
				]
			]

			// Join
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, SectionGap, 0.f, Gap)
			[
				MakeHeader(LOCTEXT("JoinHeader", "Rejoindre"))
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				.Padding(0.f, 0.f, Edge, 0.f)
				[
					SAssignNew(LinkBox, SEditableTextBox)
					.HintText(LOCTEXT("LinkHint", "udcollab://192.168.1.12:7777/K3F9 ou udcollab://bus/K3F9"))
					.IsEnabled(this, &SCollabPanel::IsIdle)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.Text(LOCTEXT("JoinButton", "Rejoindre"))
					.OnClicked(this, &SCollabPanel::OnJoinClicked)
					.IsEnabled(this, &SCollabPanel::IsIdle)
				]
			]

			// Session
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, SectionGap, 0.f, Gap)
			[
				MakeHeader(LOCTEXT("SessionHeader", "Session"))
			]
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
				.Text(this, &SCollabPanel::GetLevelWarningText)
				.ColorAndOpacity(FStyleColors::Warning)
				.Visibility(this, &SCollabPanel::GetLevelWarningVisibility)
				.AutoWrapText(true)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Gap, 0.f, 0.f)
			[
				SNew(SHorizontalBox)
				.Visibility(this, &SCollabPanel::GetPeerVisibility)
				// Legend: same color as the peer's camera and boxes in the viewport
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
						.ColorAndOpacity_Lambda([]() { return FSlateColor(FCollabSession::GetPeerColor()); })
					]
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(this, &SCollabPanel::GetPeerText)
					.AutoWrapText(true)
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Gap, 0.f, 0.f)
			[
				SNew(STextBlock)
				.Text(this, &SCollabPanel::GetFollowedText)
				.TextStyle(FAppStyle::Get(), "NormalText.Subdued")
				.Visibility(this, &SCollabPanel::GetFollowedVisibility)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, Edge, 0.f, 0.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.f, 0.f, Edge, 0.f)
				[
					SNew(SButton)
					.Text(this, &SCollabPanel::GetFollowButtonText)
					.ToolTipText(LOCTEXT("FollowTooltip", "Ta vue suit la sienne en plein écran. Pour juste jeter un œil, sélectionne sa caméra : l'aperçu s'affiche dans le coin du viewport."))
					.OnClicked(this, &SCollabPanel::OnFollowClicked)
					.Visibility(this, &SCollabPanel::GetPeerVisibility)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.f, 0.f, Edge, 0.f)
				[
					SNew(SButton)
					.Text(LOCTEXT("GoToPeerButton", "Aller à sa caméra"))
					.OnClicked(this, &SCollabPanel::OnGoToPeerClicked)
					.Visibility(this, &SCollabPanel::GetPeerVisibility)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.Text(LOCTEXT("DisconnectButton", "Déconnecter"))
					.OnClicked(this, &SCollabPanel::OnDisconnectClicked)
					.IsEnabled(this, &SCollabPanel::IsActive)
				]
			]
		]
	];
}

void SCollabPanel::ApplyLocalName()
{
	const FString Name = NameBox->GetText().ToString().TrimStartAndEnd();
	Session->LocalName = Name.IsEmpty() ? FString(FPlatformProcess::UserName()) : Name;
}

FReply SCollabPanel::OnHostClicked()
{
	ApplyLocalName();
	Session->Host(Port);
	return FReply::Handled();
}

FReply SCollabPanel::OnCopyLinkClicked()
{
	FPlatformApplicationMisc::ClipboardCopy(*Session->GetInviteLink());
	return FReply::Handled();
}

FReply SCollabPanel::OnJoinClicked()
{
	ApplyLocalName();
	Session->Join(LinkBox->GetText().ToString());
	return FReply::Handled();
}

FReply SCollabPanel::OnFollowClicked()
{
	Session->SetFollowPeer(!Session->IsFollowingPeer());
	return FReply::Handled();
}

FText SCollabPanel::GetFollowButtonText() const
{
	return Session->IsFollowingPeer() ? LOCTEXT("StopFollowing", "Arrêter de suivre") : LOCTEXT("Follow", "Suivre sa vue");
}

EVisibility SCollabPanel::GetFollowedVisibility() const
{
	return Session->GetState() == FCollabSession::EState::Connected && Session->IsPeerFollowingMe() ? EVisibility::Visible : EVisibility::Collapsed;
}

FText SCollabPanel::GetFollowedText() const
{
	return FText::Format(LOCTEXT("PeerFollowsYou", "{0} suit ta vue."), FText::FromString(Session->GetPeerName()));
}

FReply SCollabPanel::OnGoToPeerClicked()
{
	Session->GoToPeerCamera();
	return FReply::Handled();
}

FReply SCollabPanel::OnDisconnectClicked()
{
	Session->Disconnect();
	return FReply::Handled();
}

bool SCollabPanel::IsIdle() const
{
	return Session->GetState() == FCollabSession::EState::Idle;
}

bool SCollabPanel::IsPortEnabled() const
{
	return IsIdle() && !Session->bUseMessageBus;
}

bool SCollabPanel::IsActive() const
{
	return !IsIdle();
}

EVisibility SCollabPanel::GetInviteVisibility() const
{
	return Session->GetInviteLink().IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
}

EVisibility SCollabPanel::GetPeerVisibility() const
{
	return Session->GetState() == FCollabSession::EState::Connected ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SCollabPanel::GetLevelWarningVisibility() const
{
	return Session->GetState() == FCollabSession::EState::Connected && Session->HasLevelMismatch() ? EVisibility::Visible : EVisibility::Collapsed;
}

FText SCollabPanel::GetInviteLinkText() const
{
	return FText::FromString(Session->GetInviteLink());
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

FText SCollabPanel::GetPeerText() const
{
	FText Text = FText::Format(LOCTEXT("PeerInfo", "{0} : {1} {1}|plural(one=acteur sélectionné,other=acteurs sélectionnés)"),
		FText::FromString(Session->GetPeerName()), Session->GetPeerSelectionCount());

	if (Session->GetPeerUnresolvedCount() > 0)
	{
		Text = FText::Format(LOCTEXT("PeerInfoUnresolved", "{0} (+{1} introuvable(s) chez toi)"), Text, Session->GetPeerUnresolvedCount());
	}
	return Text;
}

FText SCollabPanel::GetLevelWarningText() const
{
	return FText::Format(LOCTEXT("LevelMismatch", "Attention : l'autre est sur « {0} ». Ouvrez le même niveau pour voir sa sélection."),
		FText::FromString(Session->GetPeerLevel()));
}

#undef LOCTEXT_NAMESPACE
