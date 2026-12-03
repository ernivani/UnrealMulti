#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "DemoButton.generated.h"

class UBoxComponent;
class UMaterialInterface;
class UStaticMeshComponent;

UCLASS(Blueprintable)
class TOOLS_API ADemoButton : public AActor
{
	GENERATED_BODY()

public:
	ADemoButton();

	virtual void OnConstruction(const FTransform& Transform) override;

	UFUNCTION(BlueprintCallable, Category = "Button")
	void Press(AActor* ByActor);

protected:
	virtual void BeginPlay() override;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	TObjectPtr<UStaticMeshComponent> Base;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	TObjectPtr<UStaticMeshComponent> Cap;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	TObjectPtr<UBoxComponent> Trigger;

	UPROPERTY(EditInstanceOnly, BlueprintReadOnly, Category = "Button", meta = (MustImplement = "/Script/Tools.DemoActivatable"))
	TObjectPtr<AActor> Target;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Button", meta = (ClampMin = "0"))
	float Cooldown = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Button")
	TObjectPtr<UMaterialInterface> BaseMaterial;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Button")
	TObjectPtr<UMaterialInterface> IdleMaterial;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Button")
	TObjectPtr<UMaterialInterface> PressedMaterial;

private:
	UFUNCTION()
	void OnTriggerBegin(UPrimitiveComponent* OverlappedComponent, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult);

	void Release();
	void SetCapMaterial(UMaterialInterface* Material);

	double LastPressTime = -1.0e9;
	FTimerHandle ReleaseTimer;
};
