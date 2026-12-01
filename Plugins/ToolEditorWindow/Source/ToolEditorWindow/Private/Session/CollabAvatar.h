#pragma once

#include "CoreMinimal.h"

class AActor;
class FJsonObject;
class UPoseableMeshComponent;
class UTextRenderComponent;
class UWorld;

namespace CollabAvatar
{
	constexpr double SendInterval = 1.0 / 15.0;
	constexpr int32 MaxPendingBytes = 256 * 1024;

	constexpr double Timeout = 2.0;

	bool CaptureLocal(FJsonObject& OutMessage);
}

class FCollabAvatar
{
public:
	~FCollabAvatar();

	bool Apply(const FJsonObject& Message, UWorld* World, const FString& PlayerName, const FLinearColor& Color, double Now);

	void Tick(float DeltaTime, const FVector* ViewLocation);

	void Destroy();
	void Forget();

	bool IsTimedOut(double Now) const { return Now - LastHeard > CollabAvatar::Timeout; }
	AActor* GetActor() const;

private:
	bool Spawn(UWorld* World, const FString& PlayerName, const FLinearColor& Color);

	TWeakObjectPtr<AActor> Actor;
	TWeakObjectPtr<UPoseableMeshComponent> Mesh;
	TWeakObjectPtr<UTextRenderComponent> Label;
	FString MeshPath;
	TArray<FString> MaterialPaths;
	FTransform Target = FTransform::Identity;
	double LastHeard = 0.0;
};
