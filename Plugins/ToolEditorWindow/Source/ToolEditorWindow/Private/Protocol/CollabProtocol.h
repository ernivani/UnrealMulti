#pragma once

#include "CoreMinimal.h"
#include "UI/CollabSettings.h"

class FJsonObject;
class FJsonValue;

namespace CollabProtocol
{
	constexpr int32 Version = 2;
	constexpr int32 RelayVersion = 1;

	constexpr int32 MaxParticipants = 8;
	constexpr int32 SessionCodeLength = 8;
	constexpr uint32 MaxMessageSize = 32 * 1024 * 1024;
	constexpr int32 MaxOpsPerMessage = 4096;
	constexpr double MaxCoordinate = 1.0e8;

	struct FInviteLink
	{
		ECollabTransport Transport = ECollabTransport::Direct;
		FString Address;
		uint16 Port = 0;
		FString Code;
	};

	bool ParseInviteLink(const FString& Text, FInviteLink& OutLink, FText& OutError);
	FString MakeInviteLink(const FInviteLink& Link);
	bool ParseEndpoint(const FString& Text, FString& OutAddress, uint16& OutPort);

	FString GenerateSessionCode();
	bool CodesMatch(const FString& A, const FString& B);

	enum class EFrameResult : uint8 { Incomplete, Complete, Invalid };
	void AppendFrame(TArray<uint8>& Buffer, const FString& Json);
	EFrameResult PopFrame(TArray<uint8>& Buffer, FString& OutJson);

	TSharedRef<FJsonObject> MakeMessage(const TCHAR* Type);
	FString ToJsonString(const TSharedRef<FJsonObject>& Message);
	TSharedPtr<FJsonObject> ParseMessage(const FString& Json, FString& OutType);

	TArray<TSharedPtr<FJsonValue>> ToJson(const FVector& Vector);
	TArray<TSharedPtr<FJsonValue>> ToJson(const FRotator& Rotator);
	TArray<TSharedPtr<FJsonValue>> ToJson(const TArray<FString>& Strings);

	bool ReadVector(const FJsonObject& Object, const TCHAR* Field, FVector& OutVector);
	bool ReadRotator(const FJsonObject& Object, const TCHAR* Field, FRotator& OutRotator);
	bool ReadStrings(const FJsonObject& Object, const TCHAR* Field, TArray<FString>& OutStrings);
	bool ReadTransform(const FJsonObject& Object, FTransform& OutTransform);
	void WriteTransform(FJsonObject& Object, const FTransform& Transform);
}
