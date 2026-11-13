// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "CollabSettings.generated.h"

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

	/** TCP port used when hosting without the Message Bus. */
	UPROPERTY(config, EditAnywhere, Category = "Session", meta = (ClampMin = 1024, ClampMax = 65535))
	int32 DefaultPort = 7777;

	/** Host over Unreal's Message Bus (LAN discovery, no IP in the link) instead of a TCP port. */
	UPROPERTY(config, EditAnywhere, Category = "Session")
	bool bUseMessageBus = false;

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
