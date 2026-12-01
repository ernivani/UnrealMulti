#pragma once

#include "Framework/Commands/Commands.h"
#include "UI/ToolEditorWindowStyle.h"

class FToolEditorWindowCommands : public TCommands<FToolEditorWindowCommands>
{
public:
	FToolEditorWindowCommands()
		: TCommands<FToolEditorWindowCommands>(TEXT("ToolEditorWindow"), NSLOCTEXT("Contexts", "ToolEditorWindow", "Collab Presence"), NAME_None, FToolEditorWindowStyle::GetStyleSetName())
	{
	}

	virtual void RegisterCommands() override;

	TSharedPtr<FUICommandInfo> OpenPluginWindow;
};
