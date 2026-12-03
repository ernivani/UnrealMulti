#include "DemoButton.h"

#include "Components/BoxComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DemoActivatable.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Pawn.h"
#include "Materials/MaterialInterface.h"
#include "TimerManager.h"
#include "UObject/ConstructorHelpers.h"

namespace DemoButton
{
	constexpr float CapHeight = 12.f;
	constexpr float PressDepth = 8.f;
	constexpr float PressedTime = 0.4f;
}

ADemoButton::ADemoButton()
{
	PrimaryActorTick.bCanEverTick = false;

	static ConstructorHelpers::FObjectFinder<UStaticMesh> Cylinder(TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> Dark(TEXT("/Game/LevelPrototyping/Materials/MI_PrototypeGrid_TopDark.MI_PrototypeGrid_TopDark"));
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> Red(TEXT("/Game/Materials/Cubes/MI_Cube_Red.MI_Cube_Red"));
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> Green(TEXT("/Game/Materials/Cubes/MI_Cube_Green.MI_Cube_Green"));
	BaseMaterial = Dark.Object;
	IdleMaterial = Red.Object;
	PressedMaterial = Green.Object;

	Base = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Base"));
	SetRootComponent(Base);
	Base->SetRelativeScale3D(FVector(1.f, 1.f, 0.1f));

	Cap = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Cap"));
	Cap->SetupAttachment(Base);
	Cap->SetUsingAbsoluteScale(true);
	Cap->SetWorldScale3D(FVector(0.6f, 0.6f, 0.15f));
	Cap->SetRelativeLocation(FVector(0.f, 0.f, DemoButton::CapHeight / 0.1f));
	Cap->SetCollisionEnabled(ECollisionEnabled::NoCollision);

	if (Cylinder.Succeeded())
	{
		Base->SetStaticMesh(Cylinder.Object);
		Cap->SetStaticMesh(Cylinder.Object);
	}

	Trigger = CreateDefaultSubobject<UBoxComponent>(TEXT("Trigger"));
	Trigger->SetupAttachment(Base);
	Trigger->SetUsingAbsoluteScale(true);
	Trigger->SetBoxExtent(FVector(45.f, 45.f, 60.f));
	Trigger->SetRelativeLocation(FVector(0.f, 0.f, 600.f));
	Trigger->SetCollisionProfileName(TEXT("Trigger"));
}

void ADemoButton::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);
	Base->SetMaterial(0, BaseMaterial);
	SetCapMaterial(IdleMaterial);
}

void ADemoButton::BeginPlay()
{
	Super::BeginPlay();
	Trigger->OnComponentBeginOverlap.AddDynamic(this, &ADemoButton::OnTriggerBegin);
}

void ADemoButton::OnTriggerBegin(UPrimitiveComponent* OverlappedComponent, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult)
{
	if (Cast<APawn>(OtherActor))
	{
		Press(OtherActor);
	}
}

void ADemoButton::Press(AActor* ByActor)
{
	const double Now = GetWorld()->GetTimeSeconds();
	if (Now - LastPressTime < Cooldown)
	{
		return;
	}
	LastPressTime = Now;

	if (Target && Target->Implements<UDemoActivatable>())
	{
		IDemoActivatable::Execute_Activate(Target, ByActor);
	}

	Cap->AddRelativeLocation(FVector(0.f, 0.f, -DemoButton::PressDepth / 0.1f));
	SetCapMaterial(PressedMaterial);
	GetWorldTimerManager().SetTimer(ReleaseTimer, this, &ADemoButton::Release, DemoButton::PressedTime, false);
}

void ADemoButton::Release()
{
	Cap->SetRelativeLocation(FVector(0.f, 0.f, DemoButton::CapHeight / 0.1f));
	SetCapMaterial(IdleMaterial);
}

void ADemoButton::SetCapMaterial(UMaterialInterface* Material)
{
	if (Material)
	{
		Cap->SetMaterial(0, Material);
	}
}
