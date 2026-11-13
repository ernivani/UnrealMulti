// Copyright Epic Games, Inc. All Rights Reserved.

#include "ToolEditorWindowCommands.h"

#define LOCTEXT_NAMESPACE "FToolEditorWindowModule"

void FToolEditorWindowCommands::RegisterCommands()
{
	UI_COMMAND(OpenPluginWindow, "ToolEditorWindow", "Bring up ToolEditorWindow window", EUserInterfaceActionType::Button, FInputChord());
}

#undef LOCTEXT_NAMESPACE
