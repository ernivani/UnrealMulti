#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "DemoActivatable.h"
#include "DemoCrate.generated.h"

class UMaterialInterface;
class UStaticMeshComponent;

UCLASS(Blueprintable)
class TOOLS_API ADemoCrate : public AActor, public IDemoActivatable
{
	GENERATED_BODY()

public:
	ADemoCrate();

	virtual void OnConstruction(const FTransform& Transform) override;
	virtual void Activate_Implementation(AActor* ByActor) override;

protected:
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	TObjectPtr<UStaticMeshComponent> Box;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Crate")
	TObjectPtr<UMaterialInterface> BoxMaterial;
};
