#include "UI/ToolEditorWindowStyle.h"

#include "Interfaces/IPluginManager.h"
#include "Styling/SlateStyleMacros.h"
#include "Styling/SlateStyleRegistry.h"

TSharedPtr<FSlateStyleSet> FToolEditorWindowStyle::StyleInstance;

void FToolEditorWindowStyle::Initialize()
{
	if (StyleInstance)
	{
		return;
	}

	StyleInstance = MakeShared<FSlateStyleSet>(GetStyleSetName());
	StyleInstance->SetContentRoot(IPluginManager::Get().FindPlugin(TEXT("ToolEditorWindow"))->GetBaseDir() / TEXT("Resources"));
	StyleInstance->Set("ToolEditorWindow.OpenPluginWindow", new FSlateVectorImageBrush(StyleInstance->RootToContentDir(TEXT("PlaceholderButtonIcon"), TEXT(".svg")), FVector2D(20.f, 20.f)));
	FSlateStyleRegistry::RegisterSlateStyle(*StyleInstance);
}

void FToolEditorWindowStyle::Shutdown()
{
	FSlateStyleRegistry::UnRegisterSlateStyle(*StyleInstance);
	ensure(StyleInstance.IsUnique());
	StyleInstance.Reset();
}

const ISlateStyle& FToolEditorWindowStyle::Get()
{
	return *StyleInstance;
}

FName FToolEditorWindowStyle::GetStyleSetName()
{
	static const FName StyleSetName(TEXT("ToolEditorWindowStyle"));
	return StyleSetName;
}
