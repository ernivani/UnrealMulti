// Copyright Epic Games, Inc. All Rights Reserved.

#include "CollabAvatar.h"

#include "CollabProtocol.h"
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

#define LOCTEXT_NAMESPACE "CollabAvatar"

namespace
{
	/** Mannequins have ~90 bones; anything far above is not a character worth streaming (or is abusive). */
	constexpr int32 MaxBones = 1024;
	constexpr int32 MaxMaterials = 32;
	/** Parent-relative bone offsets beyond this are corrupt input. */
	constexpr float MaxBoneOffset = 1.0e5f;
	/** Farther than this between two messages (respawn, teleport): jump instead of gliding. */
	constexpr double SnapDistance = 1000.0;
	constexpr float Smoothing = 20.f;
	constexpr float AvatarLabelHeight = 30.f;

	USkeletalMeshComponent* FindPlayerMesh(APawn* Pawn)
	{
		if (!Pawn)
		{
			return nullptr;
		}
		if (const ACharacter* Character = Cast<ACharacter>(Pawn))
		{
			if (Character->GetMesh() && Character->GetMesh()->GetSkeletalMeshAsset())
			{
				return Character->GetMesh();
			}
		}
		TInlineComponentArray<USkeletalMeshComponent*> Meshes(Pawn);
		for (USkeletalMeshComponent* Mesh : Meshes)
		{
			if (Mesh->GetSkeletalMeshAsset() && Mesh->IsVisible())
			{
				return Mesh;
			}
		}
		return nullptr;
	}

	/** Assets only: a dynamic material instance only exists in the sender's PIE world. */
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

	// Scale is almost always 1: only sent when a bone actually scales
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

// ---------------------------------------------------------------------------------------------------------------------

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
	// Transient: never saved, never dirties the level, and the level sync ignores it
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

	UTextRenderComponent* NewLabel = NewObject<UTextRenderComponent>(NewActor, TEXT("PlaytestName"), RF_Transient);
	NewLabel->SetupAttachment(NewMesh);
	NewLabel->SetUsingAbsoluteLocation(true);
	NewLabel->SetUsingAbsoluteRotation(true);
	NewLabel->SetUsingAbsoluteScale(true);
	NewLabel->SetText(FText::Format(LOCTEXT("PlaytestLabel", "{0} (playing)"), FText::FromString(PlayerName)));
	NewLabel->SetTextRenderColor(Color.ToFColor(true));
	NewLabel->SetHorizontalAlignment(EHTA_Center);
	NewLabel->SetVerticalAlignment(EVRTA_TextBottom);
	NewLabel->SetWorldSize(24.f);
	NewLabel->SetCastShadow(false);
	NewLabel->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	NewLabel->RegisterComponent();

	NewActor->SetActorLabel(FString::Printf(TEXT("Playtest of %s"), *PlayerName), false);
	NewActor->SetLockLocation(true);
	NewActor->SetActorEnableCollision(false);
	// In the editor level it never shows in a game; in a game world (we play too) it's what we came to see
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
	// Different skeleton than ours (other content version): nothing sensible to show
	if (Mesh->BoneSpaceTransforms.Num() != NumBones)
	{
		return false;
	}

	const TArray<TSharedPtr<FJsonValue>>* Materials = nullptr;
	if (Message.TryGetArrayField(TEXT("mats"), Materials) && Materials->Num() <= MaxMaterials)
	{
		TArray<FString> Paths;
		for (const TSharedPtr<FJsonValue>& Value : *Materials)
		{
			Paths.Add(Value.IsValid() ? Value->AsString() : FString());
		}
		if (Paths != MaterialPaths)
		{
			for (int32 Index = 0; Index < Paths.Num(); ++Index)
			{
				UMaterialInterface* Material = FPackageName::IsValidObjectPath(Paths[Index]) ? LoadObject<UMaterialInterface>(nullptr, *Paths[Index]) : nullptr;
				// Null puts the mesh's own material back
				Mesh->SetMaterial(Index, Material);
			}
			MaterialPaths = MoveTemp(Paths);
		}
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

	// Messages come 15 times a second: glide between them so the movement looks continuous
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
		// Above the head, facing our view, roughly constant size on screen
		const double Distance = FVector::Dist(*ViewLocation, Body->Bounds.Origin);
		const float Scale = FMath::Clamp(static_cast<float>(Distance / 800.0), 0.25f, 40.f);
		const FVector Location = Body->Bounds.Origin + FVector(0.f, 0.f, Body->Bounds.BoxExtent.Z + AvatarLabelHeight * Scale);
		Name->SetWorldLocationAndRotation(Location, (*ViewLocation - Location).Rotation());
		Name->SetWorldScale3D(FVector(Scale));
	}
}

void FCollabAvatar::Destroy()
{
	if (AActor* Ghost = Actor.Get())
	{
		if (GEditor && Ghost->IsSelected())
		{
			GEditor->SelectActor(Ghost, false, true);
		}
		if (UWorld* World = Ghost->GetWorld())
		{
			World->DestroyActor(Ghost);
		}
	}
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
