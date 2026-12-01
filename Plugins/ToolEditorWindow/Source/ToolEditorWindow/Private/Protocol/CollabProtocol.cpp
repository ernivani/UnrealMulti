#include "Protocol/CollabProtocol.h"

#include "Dom/JsonObject.h"
#include "Interfaces/IPv4/IPv4Endpoint.h"
#include "Misc/Guid.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#define LOCTEXT_NAMESPACE "CollabProtocol"

namespace CollabProtocol
{
	namespace
	{
		const TCHAR* LinkScheme = TEXT("udcollab://");
		const TCHAR* BusHost = TEXT("bus");
		const TCHAR* RelayPrefix = TEXT("relay@");
		const TCHAR CodeAlphabet[] = TEXT("ABCDEFGHJKLMNPQRSTUVWXYZ23456789");

		bool IsSane(double Value)
		{
			return FMath::IsFinite(Value) && FMath::Abs(Value) <= MaxCoordinate;
		}

		bool ReadTriple(const FJsonObject& Object, const TCHAR* Field, double& A, double& B, double& C)
		{
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			if (!Object.TryGetArrayField(Field, Values) || Values->Num() != 3)
			{
				return false;
			}
			if (!(*Values)[0]->TryGetNumber(A) || !(*Values)[1]->TryGetNumber(B) || !(*Values)[2]->TryGetNumber(C))
			{
				return false;
			}
			return IsSane(A) && IsSane(B) && IsSane(C);
		}
	}

	bool ParseInviteLink(const FString& Text, FInviteLink& OutLink, FText& OutError)
	{
		FString Link = Text.TrimStartAndEnd();
		if (!Link.RemoveFromStart(LinkScheme, ESearchCase::IgnoreCase))
		{
			OutError = LOCTEXT("BadScheme", "Invalid link: it must start with udcollab://");
			return false;
		}

		FString AddressPart;
		FString CodePart;
		if (!Link.Split(TEXT("/"), &AddressPart, &CodePart) || CodePart.IsEmpty())
		{
			OutError = LOCTEXT("MissingCode", "Invalid link: the session code is missing.");
			return false;
		}

		CodePart.RemoveFromEnd(TEXT("/"));
		if (CodePart.Len() < 4 || CodePart.Len() > 32)
		{
			OutError = LOCTEXT("BadCodeLength", "Invalid link: the session code has the wrong length.");
			return false;
		}
		for (const TCHAR Char : CodePart)
		{
			if (!FChar::IsAlnum(Char))
			{
				OutError = LOCTEXT("BadCodeChars", "Invalid link: the session code may only contain letters and digits.");
				return false;
			}
		}

		OutLink = FInviteLink();
		OutLink.Code = CodePart.ToUpper();

		if (AddressPart.Equals(BusHost, ESearchCase::IgnoreCase))
		{
			OutLink.Transport = ECollabTransport::MessageBus;
			return true;
		}

		OutLink.Transport = AddressPart.RemoveFromStart(RelayPrefix, ESearchCase::IgnoreCase) ? ECollabTransport::Relay : ECollabTransport::Direct;
		if (!ParseEndpoint(AddressPart, OutLink.Address, OutLink.Port))
		{
			OutError = FText::Format(LOCTEXT("BadAddress", "Invalid address \"{0}\": expected an address and port, like 192.168.1.12:7777."), FText::FromString(AddressPart));
			return false;
		}
		return true;
	}

	bool ParseEndpoint(const FString& Text, FString& OutAddress, uint16& OutPort)
	{
		const FString Trimmed = Text.TrimStartAndEnd();
		FIPv4Endpoint Endpoint;
		if (FIPv4Endpoint::Parse(Trimmed, Endpoint))
		{
			OutAddress = Endpoint.Address.ToString();
			OutPort = Endpoint.Port;
			return OutPort != 0;
		}

		FString Host;
		FString PortText;
		int32 Port = 0;
		if (!Trimmed.Split(TEXT(":"), &Host, &PortText, ESearchCase::CaseSensitive, ESearchDir::FromEnd)
			|| !PortText.IsNumeric() || !LexTryParseString(Port, *PortText) || Port <= 0 || Port > 65535
			|| Host.IsEmpty() || Host.Len() > 253 || Host.StartsWith(TEXT(".")) || Host.StartsWith(TEXT("-")) || Host.Contains(TEXT("..")))
		{
			return false;
		}
		for (const TCHAR Char : Host)
		{
			if (!FChar::IsAlnum(Char) && Char != TEXT('-') && Char != TEXT('.'))
			{
				return false;
			}
		}
		if (Host.Replace(TEXT("."), TEXT("")).IsNumeric())
		{
			return false;
		}
		OutAddress = Host.ToLower();
		OutPort = static_cast<uint16>(Port);
		return true;
	}

	FString MakeInviteLink(const FInviteLink& Link)
	{
		switch (Link.Transport)
		{
		case ECollabTransport::MessageBus:
			return FString::Printf(TEXT("%s%s/%s"), LinkScheme, BusHost, *Link.Code);
		case ECollabTransport::Relay:
			return FString::Printf(TEXT("%s%s%s:%d/%s"), LinkScheme, RelayPrefix, *Link.Address, Link.Port, *Link.Code);
		default:
			return FString::Printf(TEXT("%s%s:%d/%s"), LinkScheme, *Link.Address, Link.Port, *Link.Code);
		}
	}

	FString GenerateSessionCode()
	{
		const FGuid Random = FGuid::NewGuid();
		uint64 Bits = (static_cast<uint64>(Random.A) << 32) ^ Random.B ^ (static_cast<uint64>(Random.C) << 16) ^ Random.D;
		constexpr int32 AlphabetSize = UE_ARRAY_COUNT(CodeAlphabet) - 1;

		FString Code;
		for (int32 Index = 0; Index < SessionCodeLength; ++Index)
		{
			Code.AppendChar(CodeAlphabet[Bits % AlphabetSize]);
			Bits /= AlphabetSize;
		}
		return Code;
	}

	bool CodesMatch(const FString& A, const FString& B)
	{
		return !A.IsEmpty() && A.Equals(B, ESearchCase::IgnoreCase);
	}

	void AppendFrame(TArray<uint8>& Buffer, const FString& Json)
	{
		const FTCHARToUTF8 Utf8(*Json);
		const uint32 Length = static_cast<uint32>(Utf8.Length());
		Buffer.Add(static_cast<uint8>(Length));
		Buffer.Add(static_cast<uint8>(Length >> 8));
		Buffer.Add(static_cast<uint8>(Length >> 16));
		Buffer.Add(static_cast<uint8>(Length >> 24));
		Buffer.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Length);
	}

	EFrameResult PopFrame(TArray<uint8>& Buffer, FString& OutJson)
	{
		if (Buffer.Num() < 4)
		{
			return EFrameResult::Incomplete;
		}

		const uint32 Length = Buffer[0] | (Buffer[1] << 8) | (Buffer[2] << 16) | (static_cast<uint32>(Buffer[3]) << 24);
		if (Length == 0 || Length > MaxMessageSize)
		{
			return EFrameResult::Invalid;
		}
		if (static_cast<uint64>(Buffer.Num()) < 4ull + Length)
		{
			return EFrameResult::Incomplete;
		}

		const FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Buffer.GetData() + 4), Length);
		OutJson = FString(Converted.Length(), Converted.Get());
		Buffer.RemoveAt(0, 4 + Length, EAllowShrinking::No);
		return EFrameResult::Complete;
	}

	TSharedRef<FJsonObject> MakeMessage(const TCHAR* Type)
	{
		const TSharedRef<FJsonObject> Message = MakeShared<FJsonObject>();
		Message->SetStringField(TEXT("type"), Type);
		return Message;
	}

	FString ToJsonString(const TSharedRef<FJsonObject>& Message)
	{
		FString Json;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json);
		FJsonSerializer::Serialize(Message, Writer);
		return Json;
	}

	TSharedPtr<FJsonObject> ParseMessage(const FString& Json, FString& OutType)
	{
		TSharedPtr<FJsonObject> Message;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
		if (!FJsonSerializer::Deserialize(Reader, Message) || !Message.IsValid() || !Message->TryGetStringField(TEXT("type"), OutType))
		{
			return nullptr;
		}
		return Message;
	}

	TArray<TSharedPtr<FJsonValue>> ToJson(const FVector& Vector)
	{
		return { MakeShared<FJsonValueNumber>(Vector.X), MakeShared<FJsonValueNumber>(Vector.Y), MakeShared<FJsonValueNumber>(Vector.Z) };
	}

	TArray<TSharedPtr<FJsonValue>> ToJson(const FRotator& Rotator)
	{
		return { MakeShared<FJsonValueNumber>(Rotator.Pitch), MakeShared<FJsonValueNumber>(Rotator.Yaw), MakeShared<FJsonValueNumber>(Rotator.Roll) };
	}

	TArray<TSharedPtr<FJsonValue>> ToJson(const TArray<FString>& Strings)
	{
		TArray<TSharedPtr<FJsonValue>> Values;
		Values.Reserve(Strings.Num());
		for (const FString& String : Strings)
		{
			Values.Add(MakeShared<FJsonValueString>(String));
		}
		return Values;
	}

	bool ReadStrings(const FJsonObject& Object, const TCHAR* Field, TArray<FString>& OutStrings)
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (!Object.TryGetArrayField(Field, Values))
		{
			return false;
		}
		OutStrings.Reset(Values->Num());
		for (const TSharedPtr<FJsonValue>& Value : *Values)
		{
			FString String;
			if (Value.IsValid() && Value->TryGetString(String))
			{
				OutStrings.Add(MoveTemp(String));
			}
		}
		return true;
	}

	bool ReadVector(const FJsonObject& Object, const TCHAR* Field, FVector& OutVector)
	{
		double X, Y, Z;
		if (!ReadTriple(Object, Field, X, Y, Z))
		{
			return false;
		}
		OutVector = FVector(X, Y, Z);
		return true;
	}

	bool ReadRotator(const FJsonObject& Object, const TCHAR* Field, FRotator& OutRotator)
	{
		double Pitch, Yaw, Roll;
		if (!ReadTriple(Object, Field, Pitch, Yaw, Roll))
		{
			return false;
		}
		OutRotator = FRotator(Pitch, Yaw, Roll);
		return true;
	}

	bool ReadTransform(const FJsonObject& Object, FTransform& OutTransform)
	{
		FVector Location;
		FRotator Rotation;
		FVector Scale;
		if (!ReadVector(Object, TEXT("loc"), Location) || !ReadRotator(Object, TEXT("rot"), Rotation) || !ReadVector(Object, TEXT("scale"), Scale))
		{
			return false;
		}
		OutTransform = FTransform(Rotation, Location, Scale);
		return true;
	}

	void WriteTransform(FJsonObject& Object, const FTransform& Transform)
	{
		Object.SetArrayField(TEXT("loc"), ToJson(Transform.GetLocation()));
		Object.SetArrayField(TEXT("rot"), ToJson(Transform.Rotator()));
		Object.SetArrayField(TEXT("scale"), ToJson(Transform.GetScale3D()));
	}
}

#undef LOCTEXT_NAMESPACE
