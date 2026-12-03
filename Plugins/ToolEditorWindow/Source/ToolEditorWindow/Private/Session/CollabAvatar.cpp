#include "Session/CollabAvatar.h"

#include "Components/PoseableMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "GameFramework/PlayerController.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/Base64.h"
#include "Misc/PackageName.h"
#include "Protocol/CollabProtocol.h"
#include "Session/CollabViewport.h"

#define LOCTEXT_NAMESPACE "CollabAvatar"

namespace
{
	constexpr int32 MaxBones = 1024;
	constexpr int32 MaxMaterials = 32;
	constexpr float MaxBoneOffset = 1.0e5f;
	constexpr double SnapDistance = 1000.0;
	constexpr float Smoothing = 20.f;
	constexpr float AvatarLabelLift = 30.f;

	bool IsWorldBody(const USkeletalMeshComponent* Mesh)
	{
		return Mesh && Mesh->GetSkeletalMeshAsset() && Mesh->IsVisible() && !Mesh->bHiddenInGame
			&& Mesh->FirstPersonPrimitiveType != EFirstPersonPrimitiveType::FirstPerson;
	}

	USkeletalMeshComponent* FindPlayerMesh(APawn* Pawn)
	{
		if (!Pawn)
		{
			return nullptr;
		}
		if (const ACharacter* Character = Cast<ACharacter>(Pawn))
		{
			if (IsWorldBody(Character->GetMesh()))
			{
				return Character->GetMesh();
			}
		}
		TInlineComponentArray<USkeletalMeshComponent*> Meshes(Pawn);
		for (USkeletalMeshComponent* Mesh : Meshes)
		{
			if (IsWorldBody(Mesh))
			{
				return Mesh;
			}
		}
		return nullptr;
	}

	FString GetMaterialAssetPath(const UMaterialInterface* Material)
	{
		while (const UMaterialInstanceDynamic* Dynamic = Cast<UMaterialInstanceDynamic>(Material))
		{
			Material = Dynamic->Parent;
		}
		return Material ? Material->GetPathName() : FString();
	}
}

bool CollabAvatar::CaptureLocal(FJsonObject& OutMessage)
{
	UWorld* PlayWorld = GEditor ? GEditor->PlayWorld.Get() : nullptr;
	const APlayerController* Controller = PlayWorld ? PlayWorld->GetFirstPlayerController() : nullptr;
	USkeletalMeshComponent* Mesh = FindPlayerMesh(Controller ? Controller->GetPawn() : nullptr);
	if (!Mesh)
	{
		return false;
	}

	const TArray<FTransform> Bones = Mesh->GetBoneSpaceTransforms();
	const int32 NumBones = Bones.Num();
	if (NumBones == 0 || NumBones > MaxBones || NumBones != Mesh->GetSkeletalMeshAsset()->GetRefSkeleton().GetNum())
	{
		return false;
	}

	const bool bScaled = Bones.ContainsByPredicate([](const FTransform& Bone) { return !Bone.GetScale3D().Equals(FVector::OneVector, 1.e-3); });
	TArray<float> Floats;
	Floats.Reserve(NumBones * (bScaled ? 10 : 7));
	for (const FTransform& Bone : Bones)
	{
		const FVector Translation = Bone.GetTranslation();
		const FQuat Rotation = Bone.GetRotation();
		Floats.Append({ float(Translation.X), float(Translation.Y), float(Translation.Z), float(Rotation.X), float(Rotation.Y), float(Rotation.Z), float(Rotation.W) });
		if (bScaled)
		{
			const FVector Scale = Bone.GetScale3D();
			Floats.Append({ float(Scale.X), float(Scale.Y), float(Scale.Z) });
		}
	}

	TArray<TSharedPtr<FJsonValue>> Materials;
	for (int32 Index = 0; Index < FMath::Min(Mesh->GetNumMaterials(), MaxMaterials); ++Index)
	{
		Materials.Add(MakeShared<FJsonValueString>(GetMaterialAssetPath(Mesh->GetMaterial(Index))));
	}

	const TSharedRef<FJsonObject> Transform = MakeShared<FJsonObject>();
	CollabProtocol::WriteTransform(*Transform, Mesh->GetComponentTransform());

	OutMessage.SetStringField(TEXT("mesh"), Mesh->GetSkeletalMeshAsset()->GetPathName());
	OutMessage.SetArrayField(TEXT("mats"), Materials);
	OutMessage.SetObjectField(TEXT("xf"), Transform);
	OutMessage.SetNumberField(TEXT("n"), NumBones);
	OutMessage.SetBoolField(TEXT("scaled"), bScaled);
	OutMessage.SetStringField(TEXT("pose"), FBase64::Encode(reinterpret_cast<const uint8*>(Floats.GetData()), Floats.Num() * sizeof(float)));
	return true;
}

FCollabAvatar::~FCollabAvatar()
{
	Destroy();
}

AActor* FCollabAvatar::GetActor() const
{
	return Actor.Get();
}

bool FCollabAvatar::Spawn(UWorld* World, const FString& PlayerName, const FLinearColor& Color)
{
	FActorSpawnParameters SpawnParameters;
	SpawnParameters.ObjectFlags = RF_Transient;
	SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AActor* NewActor = World->SpawnActor<AActor>(SpawnParameters);
	if (!NewActor)
	{
		return false;
	}

	UPoseableMeshComponent* NewMesh = NewObject<UPoseableMeshComponent>(NewActor, TEXT("PlaytestPose"), RF_Transient);
	NewMesh->SetMobility(EComponentMobility::Movable);
	NewMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	NewActor->SetRootComponent(NewMesh);
	NewMesh->RegisterComponent();

	const FText LabelText = FText::Format(LOCTEXT("PlaytestLabel", "{0} (playing)"), FText::FromString(PlayerName));
	UTextRenderComponent* NewLabel = CollabViewport::CreateNameLabel(NewActor, NewMesh, LabelText, Color);

	NewActor->SetActorLabel(FString::Printf(TEXT("Playtest of %s"), *PlayerName), false);
	NewActor->SetLockLocation(true);
	NewActor->SetActorEnableCollision(false);
	NewActor->SetActorHiddenInGame(!World->IsGameWorld());

	Actor = NewActor;
	Mesh = NewMesh;
	Label = NewLabel;
	MeshPath.Reset();
	MaterialPaths.Reset();
	return true;
}

bool FCollabAvatar::Apply(const FJsonObject& Message, UWorld* World, const FString& PlayerName, const FLinearColor& Color, double Now)
{
	FString Path;
	FString Pose;
	int32 NumBones = 0;
	bool bScaled = false;
	const TSharedPtr<FJsonObject>* TransformObject = nullptr;
	FTransform Transform;
	if (!World || !Message.TryGetStringField(TEXT("mesh"), Path) || !FPackageName::IsValidObjectPath(Path)
		|| !Message.TryGetStringField(TEXT("pose"), Pose) || !Message.TryGetNumberField(TEXT("n"), NumBones) || NumBones <= 0 || NumBones > MaxBones
		|| !Message.TryGetObjectField(TEXT("xf"), TransformObject) || !CollabProtocol::ReadTransform(**TransformObject, Transform))
	{
		return false;
	}
	Message.TryGetBoolField(TEXT("scaled"), bScaled);

	const int32 Stride = bScaled ? 10 : 7;
	TArray<uint8> Bytes;
	if (!FBase64::Decode(Pose, Bytes) || Bytes.Num() != NumBones * Stride * int32(sizeof(float)))
	{
		return false;
	}
	TArray<float> Floats;
	Floats.SetNumUninitialized(NumBones * Stride);
	FMemory::Memcpy(Floats.GetData(), Bytes.GetData(), Bytes.Num());
	for (const float Value : Floats)
	{
		if (!FMath::IsFinite(Value) || FMath::Abs(Value) > MaxBoneOffset)
		{
			return false;
		}
	}

	if (!Actor.IsValid() || !Mesh.IsValid() || Actor->GetWorld() != World)
	{
		Destroy();
		if (!Spawn(World, PlayerName, Color))
		{
			return false;
		}
		Actor->SetActorTransform(Transform);
	}

	if (Path != MeshPath)
	{
		USkeletalMesh* SkeletalMesh = LoadObject<USkeletalMesh>(nullptr, *Path);
		if (!SkeletalMesh)
		{
			return false;
		}
		Mesh->SetSkinnedAssetAndUpdate(SkeletalMesh);
		MeshPath = Path;
		MaterialPaths.Reset();
	}
	if (Mesh->BoneSpaceTransforms.Num() != NumBones)
	{
		return false;
	}

	TArray<FString> Paths;
	if (CollabProtocol::ReadStrings(Message, TEXT("mats"), Paths) && Paths.Num() <= MaxMaterials && Paths != MaterialPaths)
	{
		for (int32 Index = 0; Index < Paths.Num(); ++Index)
		{
			UMaterialInterface* Material = FPackageName::IsValidObjectPath(Paths[Index]) ? LoadObject<UMaterialInterface>(nullptr, *Paths[Index]) : nullptr;
			Mesh->SetMaterial(Index, Material);
		}
		MaterialPaths = MoveTemp(Paths);
	}

	for (int32 Bone = 0; Bone < NumBones; ++Bone)
	{
		const float* Data = &Floats[Bone * Stride];
		const FVector Translation(Data[0], Data[1], Data[2]);
		const FQuat Rotation = FQuat(Data[3], Data[4], Data[5], Data[6]).GetNormalized();
		const FVector Scale = bScaled ? FVector(Data[7], Data[8], Data[9]) : FVector::OneVector;
		Mesh->BoneSpaceTransforms[Bone] = FTransform(Rotation, Translation, Scale);
	}
	Mesh->MarkRefreshTransformDirty();
	Mesh->RefreshBoneTransforms();

	Target = Transform;
	LastHeard = Now;
	return true;
}

void FCollabAvatar::Tick(float DeltaTime, const FVector* ViewLocation)
{
	AActor* Ghost = Actor.Get();
	if (!Ghost)
	{
		return;
	}

	const FTransform Current = Ghost->GetActorTransform();
	if (FVector::Dist(Current.GetLocation(), Target.GetLocation()) > SnapDistance)
	{
		Ghost->SetActorTransform(Target);
	}
	else
	{
		const float Alpha = 1.f - FMath::Exp(-Smoothing * DeltaTime);
		FTransform Smoothed;
		Smoothed.SetLocation(FMath::Lerp(Current.GetLocation(), Target.GetLocation(), Alpha));
		Smoothed.SetRotation(FQuat::Slerp(Current.GetRotation(), Target.GetRotation(), Alpha));
		Smoothed.SetScale3D(Target.GetScale3D());
		Ghost->SetActorTransform(Smoothed);
	}

	UTextRenderComponent* Name = Label.Get();
	const UPoseableMeshComponent* Body = Mesh.Get();
	if (Name && Body && ViewLocation)
	{
		const FVector Head = Body->Bounds.Origin + FVector(0.f, 0.f, Body->Bounds.BoxExtent.Z);
		CollabViewport::PlaceNameLabel(Name, Head, AvatarLabelLift, *ViewLocation);
	}
}

void FCollabAvatar::Destroy()
{
	CollabViewport::DestroyActor(Actor.Get());
	Forget();
}

void FCollabAvatar::Forget()
{
	Actor.Reset();
	Mesh.Reset();
	Label.Reset();
	MeshPath.Reset();
	MaterialPaths.Reset();
}

#undef LOCTEXT_NAMESPACE
