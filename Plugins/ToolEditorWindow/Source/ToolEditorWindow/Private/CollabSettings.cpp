// Copyright Epic Games, Inc. All Rights Reserved.

#include "CollabSettings.h"

UCollabSettings::UCollabSettings()
{
	SectionName = TEXT("CollabPresence");
}

FString UCollabSettings::GetEffectiveName() const
{
	const FString Name = DisplayName.TrimStartAndEnd();
	return Name.IsEmpty() ? FString(FPlatformProcess::UserName()) : Name.Left(32);
}
