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
 *   state    both            { from, cam?: { loc, rot, fov }, sel?: [paths], follow?, div?, play?: 0 none / 1 PIE / 2 simulate }
 *   edit     both            { from, ops: [...] }   see FCollabLevelSync
 *   avatar   both            { from, mesh, mats, xf, n, scaled, pose }   while playing, see CollabAvatar.h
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
		bool bRelay = false;	// Address:Port is a relay server, not the host
		FString Address;	// TCP and relay: IPv4 or host name
		uint16 Port = 0;	// TCP and relay
		FString Code;
	};

	/** udcollab://192.168.1.12:7777/CODE, udcollab://bus/CODE or udcollab://relay@51.83.79.157:7780/CODE */
	bool ParseInviteLink(const FString& Text, FInviteLink& OutLink, FText& OutError);
	FString MakeInviteLink(const FInviteLink& Link);

	/**
	 * Relay handshake (Relay/collab-relay.js). Every editor connects out to the relay and sends one of these
	 * first; after it, the normal protocol runs unchanged through the relay.
	 *   relay_host   host -> relay   { code, version }   control link; answered by relay_ok or reject
	 *   relay_guest  relay -> host   { ticket }          a guest is waiting: open a link and accept it
	 *   relay_accept host -> relay   { code, ticket }    on a new link, which the relay pipes to that guest
	 *   relay_join   guest -> relay  { code }            unknown code: reject from the relay
	 *   relay_ping   both            {}                  keeps the control link (and NATs) alive
	 */
	constexpr int32 RelayVersion = 1;

	/** Parses "1.2.3.4:5678" or "host.example.com:5678". */
	bool ParseEndpoint(const FString& Text, FString& OutAddress, uint16& OutPort);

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
