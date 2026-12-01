#pragma once

#include "Modules/ModuleManager.h"

class FCollabPingClick;
class FCollabSession;
class FSpawnTabArgs;
class FUICommandList;
class SDockTab;

class FToolEditorWindowModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

private:
	void RegisterMenus();
	void OpenPanel();
	TSharedRef<SDockTab> SpawnPanelTab(const FSpawnTabArgs& Args);

	TSharedPtr<FUICommandList> Commands;
	TSharedPtr<FCollabSession> Session;
	TSharedPtr<FCollabPingClick> PingClick;
};
