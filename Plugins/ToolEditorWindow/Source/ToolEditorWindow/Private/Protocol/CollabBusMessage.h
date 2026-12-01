#pragma once

#include "CoreMinimal.h"
#include "CollabBusMessage.generated.h"

USTRUCT()
struct FCollabBusMessage
{
	GENERATED_BODY()

	UPROPERTY()
	FString SessionCode;

	UPROPERTY()
	FString Json;
};
