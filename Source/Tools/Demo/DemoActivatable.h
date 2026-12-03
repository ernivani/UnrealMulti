#pragma once

#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "DemoActivatable.generated.h"

UINTERFACE(MinimalAPI, Blueprintable)
class UDemoActivatable : public UInterface
{
	GENERATED_BODY()
};

class TOOLS_API IDemoActivatable
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "Demo")
	void Activate(AActor* ByActor);
};
