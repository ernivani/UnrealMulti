// Copyright Epic Games, Inc. All Rights Reserved.

#include "ToolEditorWindow.h"
#include "ToolEditorWindowStyle.h"
#include "ToolEditorWindowCommands.h"
#include "CollabSession.h"
#include "SCollabPanel.h"
#include "Widgets/Docking/SDockTab.h"
#include "ToolMenus.h"

static const FName ToolEditorWindowTabName("ToolEditorWindow");

#define LOCTEXT_NAMESPACE "FToolEditorWindowModule"

void FToolEditorWindowModule::StartupModule()
{
	// This code will execute after your module is loaded into memory; the exact timing is specified in the .uplugin file per-module
	
	FToolEditorWindowStyle::Initialize();
	FToolEditorWindowStyle::ReloadTextures();

	FToolEditorWindowCommands::Register();

	Session = MakeShared<FCollabSession>();
	
	PluginCommands = MakeShareable(new FUICommandList);

	PluginCommands->MapAction(
		FToolEditorWindowCommands::Get().OpenPluginWindow,
		FExecuteAction::CreateRaw(this, &FToolEditorWindowModule::PluginButtonClicked),
		FCanExecuteAction());

	UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FToolEditorWindowModule::RegisterMenus));
	
	FGlobalTabmanager::Get()->RegisterNomadTabSpawner(ToolEditorWindowTabName, FOnSpawnTab::CreateRaw(this, &FToolEditorWindowModule::OnSpawnPluginTab))
		.SetDisplayName(LOCTEXT("FToolEditorWindowTabTitle", "Collab Presence"))
		.SetMenuType(ETabSpawnerMenuType::Hidden);
}

void FToolEditorWindowModule::ShutdownModule()
{
	// This function may be called during shutdown to clean up your module.  For modules that support dynamic reloading,
	// we call this function before unloading the module.

	Session.Reset();

	UToolMenus::UnRegisterStartupCallback(this);

	UToolMenus::UnregisterOwner(this);

	FToolEditorWindowStyle::Shutdown();

	FToolEditorWindowCommands::Unregister();

	FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(ToolEditorWindowTabName);
}

TSharedRef<SDockTab> FToolEditorWindowModule::OnSpawnPluginTab(const FSpawnTabArgs& SpawnTabArgs)
{
	return SNew(SDockTab)
		.TabRole(ETabRole::NomadTab)
		[
			SNew(SCollabPanel, Session.ToSharedRef())
		];
}

void FToolEditorWindowModule::PluginButtonClicked()
{
	FGlobalTabmanager::Get()->TryInvokeTab(ToolEditorWindowTabName);
}

void FToolEditorWindowModule::RegisterMenus()
{
	// Owner will be used for cleanup in call to UToolMenus::UnregisterOwner
	FToolMenuOwnerScoped OwnerScoped(this);

	{
		UToolMenu* Menu = UToolMenus::Get()->ExtendMenu("LevelEditor.MainMenu.Window");
		{
			FToolMenuSection& Section = Menu->FindOrAddSection("WindowLayout");
			Section.AddMenuEntryWithCommandList(FToolEditorWindowCommands::Get().OpenPluginWindow, PluginCommands);
		}
	}

	{
		UToolMenu* ToolbarMenu = UToolMenus::Get()->ExtendMenu("LevelEditor.LevelEditorToolBar.PlayToolBar");
		{
			FToolMenuSection& Section = ToolbarMenu->FindOrAddSection("PluginTools");
			{
				FToolMenuEntry& Entry = Section.AddEntry(FToolMenuEntry::InitToolBarButton(FToolEditorWindowCommands::Get().OpenPluginWindow));
				Entry.SetCommandList(PluginCommands);
			}
		}
	}
}

#undef LOCTEXT_NAMESPACE
	
IMPLEMENT_MODULE(FToolEditorWindowModule, ToolEditorWindow)