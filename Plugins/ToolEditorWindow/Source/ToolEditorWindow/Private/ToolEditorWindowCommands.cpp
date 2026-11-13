// Copyright Epic Games, Inc. All Rights Reserved.

#include "ToolEditorWindowCommands.h"

#define LOCTEXT_NAMESPACE "FToolEditorWindowModule"

void FToolEditorWindowCommands::RegisterCommands()
{
	UI_COMMAND(OpenPluginWindow, "Collab Presence", "Open the Collab Presence panel: host or join a level editing session", EUserInterfaceActionType::Button, FInputChord());
}

#undef LOCTEXT_NAMESPACE
