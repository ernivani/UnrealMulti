#include "ToolEditorWindow.h"

#include "Session/CollabSession.h"
#include "Framework/Application/SlateApplication.h"
#include "ToolMenus.h"
#include "UI/CollabPingClick.h"
#include "UI/SCollabPanel.h"
#include "UI/ToolEditorWindowCommands.h"
#include "UI/ToolEditorWindowStyle.h"
#include "Widgets/Docking/SDockTab.h"

#define LOCTEXT_NAMESPACE "FToolEditorWindowModule"

static const FName CollabPanelTabName(TEXT("ToolEditorWindow"));

void FToolEditorWindowModule::StartupModule()
{
	FToolEditorWindowStyle::Initialize();
	FToolEditorWindowCommands::Register();

	Session = MakeShared<FCollabSession>();

	Commands = MakeShared<FUICommandList>();
	Commands->MapAction(FToolEditorWindowCommands::Get().OpenPluginWindow, FExecuteAction::CreateRaw(this, &FToolEditorWindowModule::OpenPanel));

	if (FSlateApplication::IsInitialized())
	{
		PingClick = MakeShared<FCollabPingClick>(Session);
		FSlateApplication::Get().RegisterInputPreProcessor(PingClick);
	}

	UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FToolEditorWindowModule::RegisterMenus));

	FGlobalTabmanager::Get()->RegisterNomadTabSpawner(CollabPanelTabName, FOnSpawnTab::CreateRaw(this, &FToolEditorWindowModule::SpawnPanelTab))
		.SetDisplayName(LOCTEXT("TabTitle", "Collab Presence"))
		.SetMenuType(ETabSpawnerMenuType::Hidden);
}

void FToolEditorWindowModule::ShutdownModule()
{
	Session.Reset();
	if (PingClick && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().UnregisterInputPreProcessor(PingClick);
	}
	PingClick.Reset();
	UToolMenus::UnRegisterStartupCallback(this);
	UToolMenus::UnregisterOwner(this);
	FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(CollabPanelTabName);
	FToolEditorWindowCommands::Unregister();
	FToolEditorWindowStyle::Shutdown();
}

void FToolEditorWindowModule::RegisterMenus()
{
	FToolMenuOwnerScoped OwnerScoped(this);
	const TSharedPtr<FUICommandInfo>& OpenCommand = FToolEditorWindowCommands::Get().OpenPluginWindow;

	UToolMenu* WindowMenu = UToolMenus::Get()->ExtendMenu("LevelEditor.MainMenu.Window");
	WindowMenu->FindOrAddSection("WindowLayout").AddMenuEntryWithCommandList(OpenCommand, Commands);

	UToolMenu* Toolbar = UToolMenus::Get()->ExtendMenu("LevelEditor.LevelEditorToolBar.PlayToolBar");
	FToolMenuEntry& Button = Toolbar->FindOrAddSection("PluginTools").AddEntry(FToolMenuEntry::InitToolBarButton(OpenCommand));
	Button.SetCommandList(Commands);
}

void FToolEditorWindowModule::OpenPanel()
{
	FGlobalTabmanager::Get()->TryInvokeTab(CollabPanelTabName);
}

TSharedRef<SDockTab> FToolEditorWindowModule::SpawnPanelTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab)
		.TabRole(ETabRole::NomadTab)
		[
			SNew(SCollabPanel, Session.ToSharedRef())
		];
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FToolEditorWindowModule, ToolEditorWindow)
