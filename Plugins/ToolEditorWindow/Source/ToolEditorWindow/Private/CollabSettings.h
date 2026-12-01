// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "CollabSettings.generated.h"

/** How the host is reached. */
UENUM()
enum class ECollabTransport : uint8
{
	/** Both editors connect out to a relay server: works across the internet, nothing to open or configure. */
	Relay UMETA(DisplayName = "Internet (relay)"),
	/** Guests connect straight to the host's TCP port: local network or VPN. */
	Direct UMETA(DisplayName = "Local network (TCP)"),
	/** Unreal's Message Bus (UdpMessaging): local network, no IP in the link. */
	MessageBus UMETA(DisplayName = "Local network (Message Bus)"),
};

/** Per-user settings, in Editor Preferences > Plugins > Collab Presence. */
UCLASS(config = EditorPerProjectUserSettings, meta = (DisplayName = "Collab Presence"))
class UCollabSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UCollabSettings();

	virtual FName GetContainerName() const override { return TEXT("Editor"); }
	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }

	/** Name shown to the others. Empty = your OS user name. */
	UPROPERTY(config, EditAnywhere, Category = "Session")
	FString DisplayName;

	/** How guests reach the host when you host. Guests don't choose: the link says it. */
	UPROPERTY(config, EditAnywhere, Category = "Session")
	ECollabTransport Transport = ECollabTransport::Relay;

	/** Relay server used to host over the internet, as name:port or IPv4:port. See Plugins/ToolEditorWindow/Relay. */
	UPROPERTY(config, EditAnywhere, Category = "Session", meta = (EditCondition = "Transport == ECollabTransport::Relay"))
	FString RelayServer = TEXT("collab.impin.fr:7780");

	/** TCP port used when hosting on the local network. */
	UPROPERTY(config, EditAnywhere, Category = "Session", meta = (ClampMin = 1024, ClampMax = 65535, EditCondition = "Transport == ECollabTransport::Direct"))
	int32 DefaultPort = 7777;

	/**
	 * When hosting: keep the level identical for everyone (moves, edits, spawn, delete, undo).
	 * Off = presence only (cameras and selections), nobody's level is touched.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Session")
	bool bSyncLevelEdits = true;

	/** Draw the others' names above their cameras. */
	UPROPERTY(config, EditAnywhere, Category = "Display")
	bool bShowNames = true;

	/** How fast your view catches up when following someone (higher = snappier). */
	UPROPERTY(config, EditAnywhere, Category = "Display", meta = (ClampMin = 1, ClampMax = 60))
	float FollowSmoothing = 12.f;

	FString GetEffectiveName() const;
};
