// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "Framework/Commands/Commands.h"
#include "ToolEditorWindowStyle.h"

class FToolEditorWindowCommands : public TCommands<FToolEditorWindowCommands>
{
public:

	FToolEditorWindowCommands()
		: TCommands<FToolEditorWindowCommands>(TEXT("ToolEditorWindow"), NSLOCTEXT("Contexts", "ToolEditorWindow", "ToolEditorWindow Plugin"), NAME_None, FToolEditorWindowStyle::GetStyleSetName())
	{
	}

	// TCommands<> interface
	virtual void RegisterCommands() override;

public:
	TSharedPtr< FUICommandInfo > OpenPluginWindow;
};