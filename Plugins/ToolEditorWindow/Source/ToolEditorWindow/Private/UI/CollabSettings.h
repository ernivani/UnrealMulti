#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "CollabSettings.generated.h"

UENUM()
enum class ECollabTransport : uint8
{
	Relay UMETA(DisplayName = "Internet (relay)"),
	Direct UMETA(DisplayName = "Local network (TCP)"),
	MessageBus UMETA(DisplayName = "Local network (Message Bus)"),
};

UCLASS(config = EditorPerProjectUserSettings, meta = (DisplayName = "Collab Presence"))
class UCollabSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	static constexpr int32 MaxNameLength = 32;

	UCollabSettings();

	virtual FName GetContainerName() const override { return TEXT("Editor"); }
	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }

	FString GetEffectiveName() const;

	UPROPERTY(config, EditAnywhere, Category = "Session", meta = (ToolTip = "Name shown to the others. Empty: your system user name."))
	FString DisplayName;

	UPROPERTY(config, EditAnywhere, Category = "Session", meta = (ToolTip = "How guests reach you when you host. Guests don't choose: the link says it."))
	ECollabTransport Transport = ECollabTransport::Relay;

	UPROPERTY(config, EditAnywhere, Category = "Session", meta = (ToolTip = "Relay used to host over the internet, as name:port or IPv4:port.", EditCondition = "Transport == ECollabTransport::Relay"))
	FString RelayServer = TEXT("collab.impin.fr:7780");

	UPROPERTY(config, EditAnywhere, Category = "Session", meta = (ToolTip = "TCP port guests connect to when you host on the local network.", ClampMin = 1024, ClampMax = 65535, EditCondition = "Transport == ECollabTransport::Direct"))
	int32 DefaultPort = 7777;

	UPROPERTY(config, EditAnywhere, Category = "Session", meta = (ToolTip = "Keep the level identical for everyone. Off: cameras and selections only."))
	bool bSyncLevelEdits = true;

	UPROPERTY(config, EditAnywhere, Category = "Display", meta = (ToolTip = "Show the others' names above their cameras and characters."))
	bool bShowNames = true;

	UPROPERTY(config, EditAnywhere, Category = "Display", meta = (ToolTip = "How fast your view catches up when following someone.", ClampMin = 1, ClampMax = 60))
	float FollowSmoothing = 12.f;
};
