// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "CollabBusMessage.generated.h"

/**
 * Envelope sent over Unreal's Message Bus (UdpMessaging).
 * Carries the same JSON messages as the TCP transport; the session code lets each editor ignore other sessions.
 */
USTRUCT()
struct FCollabBusMessage
{
	GENERATED_BODY()

	UPROPERTY()
	FString SessionCode;

	UPROPERTY()
	FString Json;
};
