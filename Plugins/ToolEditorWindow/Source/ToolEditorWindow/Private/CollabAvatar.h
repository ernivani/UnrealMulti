// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class AActor;
class FJsonObject;
class UPoseableMeshComponent;
class UTextRenderComponent;
class UWorld;

/**
 * Live view of someone's playtest: while an editor is in PIE, its player character (mesh, materials, skeleton pose,
 * position) is sent ~15 times a second as an "avatar" message, and the other editors replay it on a ghost of the
 * same mesh in their level. Only the pose travels, so it costs a few KB per message, never a video.
 * If the viewer is playing too, the ghost lives in its game world instead: both players see each other in game.
 *
 *   avatar  both  { from, mesh, mats: [paths], xf: { loc, rot, scale }, n, scaled, pose: base64 float32 }
 *           pose = per bone, parent-relative: translation xyz, rotation quaternion xyzw (+ scale xyz if "scaled")
 */
namespace CollabAvatar
{
	/** How often a playing editor sends its pose. */
	constexpr double SendInterval = 1.0 / 15.0;

	/** A ghost that hears nothing for this long goes away (PIE stopped, connection lost). */
	constexpr double Timeout = 2.0;

	/** Fills an avatar message from the local PIE player's character. False when not playing or no skeletal mesh. */
	bool CaptureLocal(FJsonObject& OutMessage);
}

/** One remote player's ghost in the local editor level. Transient: never saved, never synchronized. */
class FCollabAvatar
{
public:
	~FCollabAvatar();

	/** Spawns or updates the ghost from an avatar message. False (and nothing changes) if the message is invalid. */
	bool Apply(const FJsonObject& Message, UWorld* World, const FString& PlayerName, const FLinearColor& Color, double Now);

	/** Smooths the movement between messages and keeps the name readable from ViewLocation. */
	void Tick(float DeltaTime, const FVector* ViewLocation);

	void Destroy();
	/** The level it lived in is closing: the actor goes with it. */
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
