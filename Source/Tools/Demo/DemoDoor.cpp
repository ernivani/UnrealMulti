#include "DemoDoor.h"

#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "UObject/ConstructorHelpers.h"

ADemoDoor::ADemoDoor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = false;

	Hinge = CreateDefaultSubobject<USceneComponent>(TEXT("Hinge"));
	Hinge->SetMobility(EComponentMobility::Movable);
	SetRootComponent(Hinge);

	Panel = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Panel"));
	Panel->SetupAttachment(Hinge);
	Panel->SetRelativeLocation(FVector(60.f, 0.f, 110.f));
	Panel->SetRelativeScale3D(FVector(1.2f, 0.15f, 2.2f));

	static ConstructorHelpers::FObjectFinder<UStaticMesh> Cube(TEXT("/Engine/BasicShapes/Cube.Cube"));
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> Grid(TEXT("/Game/LevelPrototyping/Materials/MI_PrototypeGrid_Gray.MI_PrototypeGrid_Gray"));
	if (Cube.Succeeded())
	{
		Panel->SetStaticMesh(Cube.Object);
	}
	PanelMaterial = Grid.Object;
}

void ADemoDoor::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);
	Panel->SetMaterial(0, PanelMaterial);
}

void ADemoDoor::BeginPlay()
{
	Super::BeginPlay();
	ClosedRotation = GetActorRotation();
}

void ADemoDoor::Activate_Implementation(AActor* ByActor)
{
	bOpen = !bOpen;
	SetActorTickEnabled(true);
	OnDoorChanged.Broadcast(bOpen);
}

void ADemoDoor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	const float Target = bOpen ? OpenAngle : 0.f;
	Angle = FMath::FInterpTo(Angle, Target, DeltaSeconds, OpenSpeed);
	if (FMath::IsNearlyEqual(Angle, Target, 0.1f))
	{
		Angle = Target;
		SetActorTickEnabled(false);
	}
	SetActorRotation(ClosedRotation + FRotator(0.f, Angle, 0.f));
}
