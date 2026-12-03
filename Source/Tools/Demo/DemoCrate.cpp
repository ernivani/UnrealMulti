#include "DemoCrate.h"

#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "UObject/ConstructorHelpers.h"

ADemoCrate::ADemoCrate()
{
	PrimaryActorTick.bCanEverTick = false;

	static ConstructorHelpers::FObjectFinder<UStaticMesh> Cube(TEXT("/Engine/BasicShapes/Cube.Cube"));
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> Orange(TEXT("/Game/Materials/Cubes/MI_Cube_Orange.MI_Cube_Orange"));

	Box = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Box"));
	SetRootComponent(Box);
	if (Cube.Succeeded())
	{
		Box->SetStaticMesh(Cube.Object);
	}
	BoxMaterial = Orange.Object;
}

void ADemoCrate::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);
	Box->SetMaterial(0, BoxMaterial);
}

void ADemoCrate::Activate_Implementation(AActor* ByActor)
{
	Destroy();
}
