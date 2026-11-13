// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class FJsonValue;

/**
 * Wire protocol shared by both transports: one JSON object per message, length-prefixed on TCP.
 *
 *   hello    guest -> host   { version, code, name, level }
 *   welcome  host  -> guest  { version, id, edits, peers: [{ id, name, level }] }
 *   reject   host  -> guest  { reason, kind: "version" | "code" | "full" }
 *   roster   host  -> all    { peers: [...] }
 *   state    both            { from, cam?: { loc, rot, fov }, sel?: [paths], follow?, div? }
 *   edit     both            { from, ops: [...] }   see FCollabLevelSync
 *   fp       host  -> all    { hash, count }        level fingerprint
 *   resync_request guest -> host { actors: { path: hash } }
 *   resync   host  -> guest  { ops: [...] }
 *   bye      both            { from }
 *
 * The host relays guests' state and edits to the other guests and stamps "from" itself.
 */
namespace CollabProtocol
{
	/** Bumped on any incompatible change; peers running another version are refused with a clear message. */
	constexpr int32 Version = 2;

	/** Spawns carry actors as T3D text and a resync request lists every actor: both can be large. */
	constexpr uint32 MaxMessageSize = 32 * 1024 * 1024;

	/** Host + guests. */
	constexpr int32 MaxParticipants = 8;

	constexpr int32 SessionCodeLength = 8;

	/** Coordinates beyond this are treated as corrupt input. */
	constexpr double MaxCoordinate = 1.0e8;

	/** Ops in a single edit message; anything above is rejected as abusive. */
	constexpr int32 MaxOpsPerMessage = 4096;

	struct FInviteLink
	{
		bool bMessageBus = false;
		FString Address;	// TCP only
		uint16 Port = 0;	// TCP only
		FString Code;
	};

	/** udcollab://192.168.1.12:7777/CODE or udcollab://bus/CODE */
	bool ParseInviteLink(const FString& Text, FInviteLink& OutLink, FText& OutError);
	FString MakeInviteLink(const FInviteLink& Link);

	/** Random code from the OS random source; no 0/O/1/I so it can be read out loud. */
	FString GenerateSessionCode();
	bool CodesMatch(const FString& A, const FString& B);

	/** TCP framing: [uint32 little-endian length][UTF-8 JSON]. */
	void AppendFrame(TArray<uint8>& Buffer, const FString& Json);

	enum class EFrameResult : uint8 { Incomplete, Complete, Invalid };
	/** Pops one complete frame from the front of Buffer. Invalid means the stream can't be trusted anymore. */
	EFrameResult PopFrame(TArray<uint8>& Buffer, FString& OutJson);

	TSharedRef<FJsonObject> MakeMessage(const TCHAR* Type);
	FString ToJsonString(const TSharedRef<FJsonObject>& Message);
	/** Parses a message and its "type" field; null if malformed. */
	TSharedPtr<FJsonObject> ParseMessage(const FString& Json, FString& OutType);

	TArray<TSharedPtr<FJsonValue>> ToJson(const FVector& Vector);
	TArray<TSharedPtr<FJsonValue>> ToJson(const FRotator& Rotator);

	/** Read helpers reject missing fields, NaN/Inf and absurd magnitudes. */
	bool ReadVector(const FJsonObject& Object, const TCHAR* Field, FVector& OutVector);
	bool ReadRotator(const FJsonObject& Object, const TCHAR* Field, FRotator& OutRotator);
	bool ReadTransform(const FJsonObject& Object, FTransform& OutTransform);
	void WriteTransform(FJsonObject& Object, const FTransform& Transform);
}
