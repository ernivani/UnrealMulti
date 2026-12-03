#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "DemoActivatable.h"
#include "DemoDoor.generated.h"

class UMaterialInterface;
class UStaticMeshComponent;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnDemoDoorChanged, bool, bOpen);

UCLASS(Blueprintable)
class TOOLS_API ADemoDoor : public AActor, public IDemoActivatable
{
	GENERATED_BODY()

public:
	ADemoDoor();

	virtual void OnConstruction(const FTransform& Transform) override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void Activate_Implementation(AActor* ByActor) override;

	UFUNCTION(BlueprintPure, Category = "Door")
	bool IsOpen() const { return bOpen; }

	UPROPERTY(BlueprintAssignable, Category = "Door")
	FOnDemoDoorChanged OnDoorChanged;

protected:
	virtual void BeginPlay() override;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	TObjectPtr<USceneComponent> Hinge;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	TObjectPtr<UStaticMeshComponent> Panel;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Door")
	float OpenAngle = 95.f;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Door", meta = (ClampMin = "0.1"))
	float OpenSpeed = 3.f;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Door")
	TObjectPtr<UMaterialInterface> PanelMaterial;

private:
	bool bOpen = false;
	float Angle = 0.f;
	FRotator ClosedRotation = FRotator::ZeroRotator;
};
