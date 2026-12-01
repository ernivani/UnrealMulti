// Copyright Epic Games, Inc. All Rights Reserved.

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Components/PoseableMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "GameFramework/GameModeBase.h"
#include "Misc/Base64.h"
#include "CollabConnection.h"
#include "Engine/StaticMesh.h"
#include "LevelEditorViewport.h"
#include "UnrealClient.h"
#include "Framework/Application/SlateApplication.h"
#include "ImageUtils.h"
#include "CollabLevelSync.h"
#include "CollabProtocol.h"
#include "CollabSession.h"
#include "CollabSettings.h"
#include "Components/StaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Interfaces/IPv4/IPv4Endpoint.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ScopedTransaction.h"
#include "Tests/AutomationCommon.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace CollabTests
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;
	constexpr int32 TestPort = 47913;

	/** Settings the session reads; restored after each session test. */
	struct FScopedSettings
	{
		FScopedSettings(bool bBus, bool bEdits)
			: FScopedSettings(bBus ? ECollabTransport::MessageBus : ECollabTransport::Direct, bEdits)
		{
		}
		FScopedSettings(ECollabTransport Transport, bool bEdits, const FString& RelayServer = FString())
		{
			UCollabSettings* Settings = GetMutableDefault<UCollabSettings>();
			Saved = { Settings->Transport, Settings->bSyncLevelEdits, Settings->DefaultPort, Settings->RelayServer };
			Settings->Transport = Transport;
			Settings->bSyncLevelEdits = bEdits;
			Settings->DefaultPort = TestPort;
			if (!RelayServer.IsEmpty())
			{
				Settings->RelayServer = RelayServer;
			}
		}
		~FScopedSettings()
		{
			UCollabSettings* Settings = GetMutableDefault<UCollabSettings>();
			Settings->Transport = Saved.Get<0>();
			Settings->bSyncLevelEdits = Saved.Get<1>();
			Settings->DefaultPort = Saved.Get<2>();
			Settings->RelayServer = Saved.Get<3>();
		}
		TTuple<ECollabTransport, bool, int32, FString> Saved;
	};

	/** Waits (frame by frame, so the sessions tick) until Condition holds or Timeout seconds pass, then runs Then. */
	void WaitFor(FAutomationTestBase* Test, double Timeout, TFunction<bool()> Condition, TFunction<void(bool)> Then)
	{
		const double Deadline = FPlatformTime::Seconds() + Timeout;
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([Deadline, Condition, Then]()
		{
			const bool bMet = Condition();
			if (bMet || FPlatformTime::Seconds() > Deadline)
			{
				Then(bMet);
				return true;
			}
			return false;
		}));
	}

	/** Relay to test against, from -CollabRelay=IP:port (the scripts start a local one). Empty: relay tests are skipped. */
	FString RelayServer()
	{
		FString Server;
		FParse::Value(FCommandLine::Get(), TEXT("CollabRelay="), Server);
		return Server;
	}

	TArray<TSharedPtr<FJsonValue>> OneOp(const TSharedRef<FJsonObject>& Op)
	{
		return { MakeShared<FJsonValueObject>(Op) };
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Protocol

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabInviteLinkTest, "Collab.Protocol.InviteLink", CollabTests::Flags)
bool FCollabInviteLinkTest::RunTest(const FString& Parameters)
{
	using namespace CollabProtocol;
	FInviteLink Link;
	FText Error;

	TestTrue(TEXT("TCP link parses"), ParseInviteLink(TEXT(" udcollab://192.168.1.12:7777/abcd2345 "), Link, Error));
	TestFalse(TEXT("TCP link is not bus"), Link.bMessageBus);
	TestEqual(TEXT("Address"), Link.Address, FString(TEXT("192.168.1.12")));
	TestEqual(TEXT("Port"), static_cast<int32>(Link.Port), 7777);
	TestEqual(TEXT("Code is upper-cased"), Link.Code, FString(TEXT("ABCD2345")));
	TestEqual(TEXT("Round trip"), MakeInviteLink(Link), FString(TEXT("udcollab://192.168.1.12:7777/ABCD2345")));

	TestTrue(TEXT("Bus link parses"), ParseInviteLink(TEXT("UDCOLLAB://bus/K3F9ZZZZ"), Link, Error));
	TestTrue(TEXT("Bus link is bus"), Link.bMessageBus);

	TestTrue(TEXT("Relay link parses"), ParseInviteLink(TEXT("udcollab://RELAY@51.83.79.157:7780/k3f9zzzz"), Link, Error));
	TestTrue(TEXT("Relay link is relay"), Link.bRelay && !Link.bMessageBus);
	TestEqual(TEXT("Relay address"), Link.Address, FString(TEXT("51.83.79.157")));
	TestEqual(TEXT("Relay port"), static_cast<int32>(Link.Port), 7780);
	TestEqual(TEXT("Relay round trip"), MakeInviteLink(Link), FString(TEXT("udcollab://relay@51.83.79.157:7780/K3F9ZZZZ")));
	TestFalse(TEXT("Relay link without port"), ParseInviteLink(TEXT("udcollab://relay@51.83.79.157/ABCD"), Link, Error));
	TestTrue(TEXT("TCP link is not relay"), ParseInviteLink(TEXT("udcollab://10.0.0.2:7777/ABCD"), Link, Error) && !Link.bRelay);

	TestFalse(TEXT("Wrong scheme"), ParseInviteLink(TEXT("http://192.168.1.12:7777/ABCD"), Link, Error));
	TestFalse(TEXT("No code"), ParseInviteLink(TEXT("udcollab://192.168.1.12:7777/"), Link, Error));
	TestFalse(TEXT("No port"), ParseInviteLink(TEXT("udcollab://192.168.1.12/ABCD"), Link, Error));
	TestFalse(TEXT("Port 0"), ParseInviteLink(TEXT("udcollab://192.168.1.12:0/ABCD"), Link, Error));
	TestTrue(TEXT("Host name"), ParseInviteLink(TEXT("udcollab://MyHost:7777/ABCD"), Link, Error) && Link.Address == TEXT("myhost"));
	TestTrue(TEXT("Relay by name"), ParseInviteLink(TEXT("udcollab://relay@collab.impin.fr:7780/ABCD"), Link, Error) && Link.bRelay && Link.Address == TEXT("collab.impin.fr") && Link.Port == 7780);
	TestEqual(TEXT("Relay by name round trip"), MakeInviteLink(Link), FString(TEXT("udcollab://relay@collab.impin.fr:7780/ABCD")));
	TestFalse(TEXT("Host name with bad characters"), ParseInviteLink(TEXT("udcollab://my_host:7777/ABCD"), Link, Error));
	TestFalse(TEXT("Host name without port"), ParseInviteLink(TEXT("udcollab://relay@collab.impin.fr/ABCD"), Link, Error));
	TestFalse(TEXT("Port out of range"), ParseInviteLink(TEXT("udcollab://collab.impin.fr:70000/ABCD"), Link, Error));
	TestFalse(TEXT("Invalid IPv4"), ParseInviteLink(TEXT("udcollab://999.1.1.1:7777/ABCD"), Link, Error));
	TestFalse(TEXT("Code too short"), ParseInviteLink(TEXT("udcollab://bus/AB"), Link, Error));
	TestFalse(TEXT("Code with symbols"), ParseInviteLink(TEXT("udcollab://bus/AB<script>"), Link, Error));
	TestFalse(TEXT("Empty"), ParseInviteLink(TEXT(""), Link, Error));
	TestFalse(TEXT("Error text is set"), Error.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabFramingTest, "Collab.Protocol.Framing", CollabTests::Flags)
bool FCollabFramingTest::RunTest(const FString& Parameters)
{
	using namespace CollabProtocol;
	TArray<uint8> Buffer;
	FString Json;

	AppendFrame(Buffer, TEXT("{\"type\":\"a\",\"name\":\"Élodie\"}"));
	AppendFrame(Buffer, TEXT("{\"type\":\"b\"}"));

	// Feed byte by byte: a frame only comes out once it's complete
	TArray<uint8> Partial;
	int32 Complete = 0;
	for (const uint8 Byte : Buffer)
	{
		Partial.Add(Byte);
		while (PopFrame(Partial, Json) == EFrameResult::Complete)
		{
			++Complete;
			if (Complete == 1)
			{
				TestEqual(TEXT("UTF-8 survives"), Json, FString(TEXT("{\"type\":\"a\",\"name\":\"Élodie\"}")));
			}
		}
	}
	TestEqual(TEXT("Both frames decoded"), Complete, 2);
	TestEqual(TEXT("Nothing left"), Partial.Num(), 0);

	TArray<uint8> Huge = { 0xFF, 0xFF, 0xFF, 0x7F, 0x00 };
	TestTrue(TEXT("Oversized length is invalid"), PopFrame(Huge, Json) == EFrameResult::Invalid);
	TArray<uint8> Zero = { 0, 0, 0, 0 };
	TestTrue(TEXT("Zero length is invalid"), PopFrame(Zero, Json) == EFrameResult::Invalid);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabValidationTest, "Collab.Protocol.Validation", CollabTests::Flags)
bool FCollabValidationTest::RunTest(const FString& Parameters)
{
	using namespace CollabProtocol;
	FString Type;

	TestTrue(TEXT("Malformed JSON"), !ParseMessage(TEXT("{not json"), Type).IsValid());
	TestTrue(TEXT("Missing type"), !ParseMessage(TEXT("{\"a\":1}"), Type).IsValid());
	TestTrue(TEXT("Valid message"), ParseMessage(TEXT("{\"type\":\"state\"}"), Type).IsValid() && Type == TEXT("state"));

	FVector Vector;
	TSharedPtr<FJsonObject> Object = ParseMessage(TEXT("{\"type\":\"t\",\"ok\":[1,2,3],\"big\":[1e300,0,0],\"short\":[1,2],\"text\":[\"a\",1,2]}"), Type);
	TestTrue(TEXT("Normal vector"), ReadVector(*Object, TEXT("ok"), Vector) && Vector == FVector(1, 2, 3));
	TestFalse(TEXT("Absurd magnitude"), ReadVector(*Object, TEXT("big"), Vector));
	TestFalse(TEXT("Two components"), ReadVector(*Object, TEXT("short"), Vector));
	TestFalse(TEXT("Not numbers"), ReadVector(*Object, TEXT("text"), Vector));
	TestFalse(TEXT("Missing field"), ReadVector(*Object, TEXT("nope"), Vector));

	const FTransform Transform(FRotator(10, 20, 30), FVector(1, 2, 3), FVector(2, 2, 2));
	const TSharedRef<FJsonObject> Written = MakeShared<FJsonObject>();
	WriteTransform(*Written, Transform);
	FTransform Read;
	TestTrue(TEXT("Transform round trip"), ReadTransform(*Written, Read) && Read.Equals(Transform, 1e-4));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabSessionCodeTest, "Collab.Protocol.SessionCode", CollabTests::Flags)
bool FCollabSessionCodeTest::RunTest(const FString& Parameters)
{
	using namespace CollabProtocol;
	TSet<FString> Codes;
	for (int32 Index = 0; Index < 200; ++Index)
	{
		const FString Code = GenerateSessionCode();
		TestEqual(TEXT("Length"), Code.Len(), SessionCodeLength);
		for (const TCHAR Char : Code)
		{
			TestTrue(TEXT("No ambiguous characters"), FChar::IsAlnum(Char) && Char != TEXT('0') && Char != TEXT('O') && Char != TEXT('1') && Char != TEXT('I'));
		}
		Codes.Add(Code);
	}
	TestTrue(TEXT("Codes are random"), Codes.Num() > 195);
	TestTrue(TEXT("Case-insensitive"), CodesMatch(TEXT("abcd2345"), TEXT("ABCD2345")));
	TestFalse(TEXT("Empty never matches"), CodesMatch(TEXT(""), TEXT("")));
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Session over TCP loopback (both ends in this editor)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabLoopbackTest, "Collab.Session.Loopback", CollabTests::Flags)
bool FCollabLoopbackTest::RunTest(const FString& Parameters)
{
	TSharedPtr<CollabTests::FScopedSettings> Settings = MakeShared<CollabTests::FScopedSettings>(false, false);
	TSharedPtr<FCollabSession> Host = MakeShared<FCollabSession>();
	TSharedPtr<FCollabSession> Guest = MakeShared<FCollabSession>();

	if (!TestTrue(TEXT("Host opens"), Host->Host()))
	{
		return false;
	}
	// Same session, reached through loopback whatever the LAN address in the link is
	const FString HostLink = Host->GetInviteLink();
	const FString Code = HostLink.RightChop(HostLink.Find(TEXT("/"), ESearchCase::IgnoreCase, ESearchDir::FromEnd) + 1);
	const FString Link = FString::Printf(TEXT("udcollab://127.0.0.1:%d/%s"), CollabTests::TestPort, *Code);
	TestTrue(TEXT("Guest starts joining"), Guest->Join(Link));

	CollabTests::WaitFor(this, 5.0,
		[Host, Guest]() { return Guest->GetPhase() == FCollabSession::EPhase::Joined && Host->GetParticipants().Num() == 1; },
		[this, Host, Guest](bool bMet)
		{
			TestTrue(TEXT("Guest joined"), bMet);
			const TArray<FCollabParticipantInfo> GuestSees = Guest->GetParticipants();
			TestTrue(TEXT("Guest sees the host"), GuestSees.Num() == 1 && GuestSees[0].bIsHost);
			TestFalse(TEXT("Presence-only session doesn't lock saving"), Guest->IsSavingLocked());
			Guest->Leave();
		});

	CollabTests::WaitFor(this, 3.0,
		[Host]() { return Host->GetParticipants().Num() == 0; },
		[this, Host, Guest, Settings](bool bMet) mutable
		{
			TestTrue(TEXT("Host sees the guest leave right away (bye)"), bMet);
			TestTrue(TEXT("Host keeps the session open"), Host->GetPhase() == FCollabSession::EPhase::Hosting);
			Host->Leave();
			Settings.Reset();
		});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabThreeParticipantsTest, "Collab.Session.ThreeParticipants", CollabTests::Flags)
bool FCollabThreeParticipantsTest::RunTest(const FString& Parameters)
{
	// Edit sync on: guests must not be able to save the level
	TSharedPtr<CollabTests::FScopedSettings> Settings = MakeShared<CollabTests::FScopedSettings>(false, true);
	TSharedPtr<FCollabSession> Host = MakeShared<FCollabSession>();
	TSharedPtr<FCollabSession> First = MakeShared<FCollabSession>();
	TSharedPtr<FCollabSession> Second = MakeShared<FCollabSession>();

	if (!TestTrue(TEXT("Host opens"), Host->Host()))
	{
		return false;
	}
	const FString HostLink = Host->GetInviteLink();
	const FString Code = HostLink.RightChop(HostLink.Find(TEXT("/"), ESearchCase::IgnoreCase, ESearchDir::FromEnd) + 1);
	const FString Link = FString::Printf(TEXT("udcollab://127.0.0.1:%d/%s"), CollabTests::TestPort, *Code);
	TestTrue(TEXT("First joins"), First->Join(Link));
	TestTrue(TEXT("Second joins"), Second->Join(Link));

	CollabTests::WaitFor(this, 5.0,
		[Host, First, Second]() { return Host->GetParticipants().Num() == 2 && First->GetParticipants().Num() == 2 && Second->GetParticipants().Num() == 2; },
		[this, First, Second](bool bMet)
		{
			TestTrue(TEXT("Everyone sees the two others (the host relays)"), bMet);
			const TArray<FCollabParticipantInfo> Seen = First->GetParticipants();
			TestTrue(TEXT("Different colors"), Seen.Num() == 2 && !Seen[0].Color.Equals(Seen[1].Color));
			TestTrue(TEXT("Guests can't save the session's level"), First->IsSavingLocked() && Second->IsSavingLocked());
			Second->Leave();
		});

	CollabTests::WaitFor(this, 3.0,
		[Host, First]() { return Host->GetParticipants().Num() == 1 && First->GetParticipants().Num() == 1; },
		[this, Host, First, Second, Settings](bool bMet) mutable
		{
			TestTrue(TEXT("The departure reaches the other guest"), bMet);
			TestFalse(TEXT("Saving unlocked after leaving"), Second->IsSavingLocked());
			Host->Leave();
		});

	CollabTests::WaitFor(this, 3.0,
		[First]() { return First->IsIdle(); },
		[this, First, Settings](bool bMet) mutable
		{
			TestTrue(TEXT("Guest notices the host closed the session"), bMet);
			TestTrue(TEXT("With a clear message"), First->GetStatusText().ToString().Contains(TEXT("closed")));
			TestFalse(TEXT("Saving unlocked"), First->IsSavingLocked());
			Settings.Reset();
		});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabWrongCodeTest, "Collab.Session.WrongCode", CollabTests::Flags)
bool FCollabWrongCodeTest::RunTest(const FString& Parameters)
{
	TSharedPtr<CollabTests::FScopedSettings> Settings = MakeShared<CollabTests::FScopedSettings>(false, false);
	TSharedPtr<FCollabSession> Host = MakeShared<FCollabSession>();
	TSharedPtr<FCollabSession> Guest = MakeShared<FCollabSession>();

	if (!TestTrue(TEXT("Host opens"), Host->Host()))
	{
		return false;
	}
	TestTrue(TEXT("Guest starts joining"), Guest->Join(FString::Printf(TEXT("udcollab://127.0.0.1:%d/WRONGCODE"), CollabTests::TestPort)));

	CollabTests::WaitFor(this, 5.0,
		[Guest]() { return Guest->IsIdle(); },
		[this, Host, Guest, Settings](bool bMet) mutable
		{
			TestTrue(TEXT("Guest refused"), bMet);
			TestTrue(TEXT("Clear error"), Guest->GetStatusKind() == FCollabSession::EStatusKind::Error && Guest->GetStatusText().ToString().Contains(TEXT("code")));
			TestEqual(TEXT("Host has nobody"), Host->GetParticipants().Num(), 0);
			Host->Leave();
			Settings.Reset();
		});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabRelayTest, "Collab.Session.Relay", CollabTests::Flags)
bool FCollabRelayTest::RunTest(const FString& Parameters)
{
	// By name, so the background DNS path is covered too
	const FString Relay = CollabTests::RelayServer().Replace(TEXT("127.0.0.1"), TEXT("localhost"));
	if (Relay.IsEmpty())
	{
		AddInfo(TEXT("Skipped: needs a relay, -CollabRelay=IP:port (Scripts/run-tests.sh starts one when node is installed)."));
		return true;
	}

	TSharedPtr<CollabTests::FScopedSettings> Settings = MakeShared<CollabTests::FScopedSettings>(ECollabTransport::Relay, true, Relay);
	TSharedPtr<FCollabSession> Host = MakeShared<FCollabSession>();
	TSharedPtr<FCollabSession> First = MakeShared<FCollabSession>();
	TSharedPtr<FCollabSession> Second = MakeShared<FCollabSession>();
	TSharedPtr<FCollabSession> Stranger = MakeShared<FCollabSession>();

	if (!TestTrue(TEXT("Host starts"), Host->Host()))
	{
		return false;
	}
	TestTrue(TEXT("No link before the relay confirms"), Host->GetInviteLink().IsEmpty());

	CollabTests::WaitFor(this, 8.0,
		[Host]() { return !Host->GetInviteLink().IsEmpty(); },
		[this, Host, First, Second, Stranger, Relay](bool bMet)
		{
			TestTrue(TEXT("Relay registers the session"), bMet);
			const FString Link = Host->GetInviteLink();
			TestEqual(TEXT("Link points at the relay"), Link, FString::Printf(TEXT("udcollab://relay@%s/%s"), *Relay, *Link.RightChop(Link.Find(TEXT("/"), ESearchCase::IgnoreCase, ESearchDir::FromEnd) + 1)));
			TestTrue(TEXT("First guest starts joining with the link as is"), First->Join(Link));
			TestTrue(TEXT("Second guest starts joining"), Second->Join(Link));
			TestTrue(TEXT("Stranger starts joining"), Stranger->Join(FString::Printf(TEXT("udcollab://relay@%s/NOSUCHCODE"), *Relay)));
		});

	CollabTests::WaitFor(this, 12.0,
		[Host, First, Second, Stranger]()
		{
			return First->GetPhase() == FCollabSession::EPhase::Joined && Second->GetPhase() == FCollabSession::EPhase::Joined
				&& Host->GetParticipants().Num() == 2 && Second->GetParticipants().Num() == 2 && Stranger->IsIdle();
		},
		[this, Host, First, Second, Stranger](bool bMet)
		{
			TestTrue(TEXT("Both guests joined through the relay and see each other"), bMet);
			TestTrue(TEXT("Guest's level saving is locked"), First->IsSavingLocked());
			TestTrue(TEXT("Wrong code: the relay says so"), Stranger->GetStatusKind() == FCollabSession::EStatusKind::Error
				&& Stranger->GetStatusText().ToString().Contains(TEXT("relay")));
			First->Leave();
		});

	CollabTests::WaitFor(this, 4.0,
		[Host, Second]() { return Host->GetParticipants().Num() == 1 && Second->GetParticipants().Num() == 1; },
		[this, Host](bool bMet)
		{
			TestTrue(TEXT("A guest leaving is seen right away (its bye crossed the relay)"), bMet);
			Host->Leave();
		});

	CollabTests::WaitFor(this, 4.0,
		[Second]() { return Second->IsIdle(); },
		[this, Second, Settings](bool bMet) mutable
		{
			TestTrue(TEXT("Remaining guest notices the host closed the session"), bMet);
			TestTrue(TEXT("With a clear message"), Second->GetStatusText().ToString().Contains(TEXT("closed")));
			Settings.Reset();
		});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabVersionTest, "Collab.Session.VersionMismatch", CollabTests::Flags)
bool FCollabVersionTest::RunTest(const FString& Parameters)
{
	TSharedPtr<CollabTests::FScopedSettings> Settings = MakeShared<CollabTests::FScopedSettings>(false, false);
	TSharedPtr<FCollabSession> Host = MakeShared<FCollabSession>();
	if (!TestTrue(TEXT("Host opens"), Host->Host()))
	{
		return false;
	}

	// A raw client speaking an older protocol
	FText Error;
	TSharedPtr<FCollabTcpConnection> Client = MakeShareable(FCollabTcpConnection::ConnectTo(FIPv4Endpoint(FIPv4Address(127, 0, 0, 1), CollabTests::TestPort), Error).Release());
	if (!TestTrue(TEXT("Raw client connects"), Client.IsValid()))
	{
		return false;
	}
	const FString SessionCode = Host->GetInviteLink().RightChop(Host->GetInviteLink().Find(TEXT("/"), ESearchCase::IgnoreCase, ESearchDir::FromEnd) + 1);
	TSharedPtr<TArray<FString>> Received = MakeShared<TArray<FString>>();
	TSharedPtr<bool> bSent = MakeShared<bool>(false);

	CollabTests::WaitFor(this, 5.0,
		[Client, Received, bSent, SessionCode]()
		{
			Client->Update(*Received);
			if (Client->IsReady() && !*bSent)
			{
				*bSent = true;
				Client->Send(FString::Printf(TEXT("{\"type\":\"hello\",\"version\":1,\"code\":\"%s\",\"name\":\"Old\"}"), *SessionCode));
			}
			return Received->Num() > 0;
		},
		[this, Host, Received, Settings](bool bMet) mutable
		{
			TestTrue(TEXT("Host answered"), bMet);
			FString Type;
			const TSharedPtr<FJsonObject> Reply = bMet ? CollabProtocol::ParseMessage((*Received)[0], Type) : nullptr;
			FString Kind;
			TestTrue(TEXT("Rejected for version"), Reply.IsValid() && Type == TEXT("reject") && Reply->TryGetStringField(TEXT("kind"), Kind) && Kind == TEXT("version"));
			TestEqual(TEXT("Host has nobody"), Host->GetParticipants().Num(), 0);
			Host->Leave();
			Settings.Reset();
		});
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Level sync

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabLevelSyncTest, "Collab.LevelSync.SpawnDeleteProps", CollabTests::Flags)
bool FCollabLevelSyncTest::RunTest(const FString& Parameters)
{
	UWorld* World = FCollabLevelSync::GetEditorWorld();
	if (!TestNotNull(TEXT("Editor world"), World))
	{
		return false;
	}

	FCollabLevelSync Sync;

	FActorSpawnParameters SpawnParameters;
	SpawnParameters.Name = MakeUniqueObjectName(World->PersistentLevel, AStaticMeshActor::StaticClass(), TEXT("CollabTestActor"));
	AStaticMeshActor* Original = World->SpawnActor<AStaticMeshActor>(FVector(100, 200, 300), FRotator(0, 45, 0), SpawnParameters);
	if (!TestNotNull(TEXT("Spawned"), Original))
	{
		return false;
	}
	const FName Name = Original->GetFName();
	const FString Path = Original->GetPathName();
	const FTransform OriginalTransform = Original->GetActorTransform();

	const TSharedPtr<FJsonObject> SpawnOp = FCollabLevelSync::MakeSpawnOp(Original);
	FString OpType;
	TestTrue(TEXT("Spawn op made"), SpawnOp.IsValid() && SpawnOp->TryGetStringField(TEXT("op"), OpType) && OpType == TEXT("spawn"));

	// Delete, as a peer would
	const TSharedRef<FJsonObject> DeleteOp = MakeShared<FJsonObject>();
	DeleteOp->SetStringField(TEXT("op"), TEXT("delete"));
	DeleteOp->SetStringField(TEXT("path"), Path);
	TestEqual(TEXT("Delete applied"), Sync.ApplyOps(CollabTests::OneOp(DeleteOp), TEXT("Test")).Applied, 1);
	TestFalse(TEXT("Actor gone"), IsValid(Original));

	// Spawn it back: same name, so later ops find it by path
	TestEqual(TEXT("Spawn applied"), Sync.ApplyOps(CollabTests::OneOp(SpawnOp.ToSharedRef()), TEXT("Test")).Applied, 1);
	AStaticMeshActor* Respawned = Cast<AStaticMeshActor>(FSoftObjectPath(Path).ResolveObject());
	if (!TestNotNull(TEXT("Respawned under the same path"), Respawned))
	{
		return false;
	}
	TestTrue(TEXT("Same transform"), Respawned->GetActorTransform().Equals(OriginalTransform, 0.01));
	TestEqual(TEXT("Same name"), Respawned->GetFName(), Name);

	// A property change on a component, as exported text
	const TSharedRef<FJsonObject> Values = MakeShared<FJsonObject>();
	Values->SetStringField(TEXT("RelativeScale3D"), TEXT("(X=2.000000,Y=3.000000,Z=4.000000)"));
	const TSharedRef<FJsonObject> PropsOp = MakeShared<FJsonObject>();
	PropsOp->SetStringField(TEXT("op"), TEXT("props"));
	PropsOp->SetStringField(TEXT("path"), Respawned->GetStaticMeshComponent()->GetPathName());
	PropsOp->SetObjectField(TEXT("props"), Values);
	TestEqual(TEXT("Props applied"), Sync.ApplyOps(CollabTests::OneOp(PropsOp), TEXT("Test")).Applied, 1);
	TestTrue(TEXT("Scale changed"), Respawned->GetActorScale3D().Equals(FVector(2, 3, 4), 1e-3));

	// Out of scope: an asset is never touched
	const TSharedRef<FJsonObject> AssetOp = MakeShared<FJsonObject>();
	AssetOp->SetStringField(TEXT("op"), TEXT("props"));
	AssetOp->SetStringField(TEXT("path"), TEXT("/Engine/BasicShapes/Cube.Cube"));
	AssetOp->SetObjectField(TEXT("props"), Values);
	const FCollabLevelSync::FApplyResult AssetResult = Sync.ApplyOps(CollabTests::OneOp(AssetOp), TEXT("Test"));
	TestEqual(TEXT("Asset edit refused"), AssetResult.Applied, 0);
	TestEqual(TEXT("Counted as unresolved"), AssetResult.Unresolved, 1);

	// NaN transform refused
	const TSharedRef<FJsonObject> BadMove = MakeShared<FJsonObject>();
	BadMove->SetStringField(TEXT("op"), TEXT("move"));
	BadMove->SetStringField(TEXT("path"), Path);
	BadMove->SetArrayField(TEXT("loc"), { MakeShared<FJsonValueNumber>(1e300), MakeShared<FJsonValueNumber>(0), MakeShared<FJsonValueNumber>(0) });
	BadMove->SetArrayField(TEXT("rot"), CollabProtocol::ToJson(FRotator::ZeroRotator));
	BadMove->SetArrayField(TEXT("scale"), CollabProtocol::ToJson(FVector::OneVector));
	TestEqual(TEXT("Absurd move refused"), Sync.ApplyOps(CollabTests::OneOp(BadMove), TEXT("Test")).Applied, 0);

	// Fingerprints see the difference and the resync ops fix it
	uint64 HashBefore = 0;
	int32 Count = 0;
	FCollabLevelSync::ComputeFingerprint(World, HashBefore, Count);
	TMap<FString, uint32> Hashes = FCollabLevelSync::ComputeActorHashes(World);
	Hashes.Remove(Path);
	const TArray<TSharedPtr<FJsonValue>> ResyncOps = Sync.BuildResyncOps(World, Hashes);
	TestEqual(TEXT("Resync recreates exactly the missing actor"), ResyncOps.Num(), 1);

	World->EditorDestroyActor(Respawned, true);
	uint64 HashAfter = 0;
	FCollabLevelSync::ComputeFingerprint(World, HashAfter, Count);
	TestNotEqual(TEXT("Fingerprint changes when an actor goes"), HashBefore, HashAfter);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabPlayWorldTest, "Collab.LevelSync.PlayWorld", CollabTests::Flags)
bool FCollabPlayWorldTest::RunTest(const FString& Parameters)
{
	UWorld* World = FCollabLevelSync::GetEditorWorld();
	if (!TestNotNull(TEXT("Editor world"), World) || GEditor->PlayWorld)
	{
		return false;
	}

	// Exists before PIE starts, so the game has its copy
	FActorSpawnParameters SpawnParameters;
	SpawnParameters.Name = MakeUniqueObjectName(World->PersistentLevel, AStaticMeshActor::StaticClass(), TEXT("CollabPlayTarget"));
	TWeakObjectPtr<AStaticMeshActor> Target = World->SpawnActor<AStaticMeshActor>(FVector(0, 0, 100), FRotator::ZeroRotator, SpawnParameters);
	if (!TestTrue(TEXT("Target spawned"), Target.IsValid()))
	{
		return false;
	}
	TSharedPtr<FCollabLevelSync> Sync = MakeShared<FCollabLevelSync>();

	FRequestPlaySessionParams Params;
	Params.WorldType = EPlaySessionWorldType::PlayInEditor;
	GEditor->RequestPlaySession(Params);

	CollabTests::WaitFor(this, 30.0,
		[]() { return GEditor->PlayWorld != nullptr; },
		[this, Target, Sync, World](bool bMet)
		{
			if (!TestTrue(TEXT("PIE started"), bMet) || !TestNotNull(TEXT("Game has the target"), FCollabLevelSync::FindPlayCounterpart(Target.Get())))
			{
				return;
			}
			const FString Path = Target->GetPathName();

			// A peer moves it: the game's copy moves too
			const TSharedRef<FJsonObject> Move = MakeShared<FJsonObject>();
			Move->SetStringField(TEXT("op"), TEXT("move"));
			Move->SetStringField(TEXT("path"), Path);
			CollabProtocol::WriteTransform(*Move, FTransform(FRotator(0, 90, 0), FVector(500, 600, 700)));
			Sync->ApplyOps(CollabTests::OneOp(Move), TEXT("Peer"));
			const AActor* InGame = FCollabLevelSync::FindPlayCounterpart(Target.Get());
			TestTrue(TEXT("Moved in the game"), InGame && InGame->GetActorLocation().Equals(FVector(500, 600, 700), 0.01));
			TestTrue(TEXT("Rotated in the game"), InGame && InGame->GetActorRotation().Equals(FRotator(0, 90, 0), 0.01f));

			// A property of a component
			const TSharedRef<FJsonObject> Values = MakeShared<FJsonObject>();
			Values->SetStringField(TEXT("RelativeScale3D"), TEXT("(X=2.000000,Y=3.000000,Z=4.000000)"));
			const TSharedRef<FJsonObject> Props = MakeShared<FJsonObject>();
			Props->SetStringField(TEXT("op"), TEXT("props"));
			Props->SetStringField(TEXT("path"), Target->GetStaticMeshComponent()->GetPathName());
			Props->SetObjectField(TEXT("props"), Values);
			Sync->ApplyOps(CollabTests::OneOp(Props), TEXT("Peer"));
			TestTrue(TEXT("Property changed in the game"), InGame && InGame->GetActorScale3D().Equals(FVector(2, 3, 4), 1e-3));

			// A new actor: appears in the game under the same name
			FActorSpawnParameters NewParameters;
			NewParameters.Name = MakeUniqueObjectName(World->PersistentLevel, AStaticMeshActor::StaticClass(), TEXT("CollabPlayNew"));
			AStaticMeshActor* Sender = World->SpawnActor<AStaticMeshActor>(FVector(-300, 0, 50), FRotator::ZeroRotator, NewParameters);
			const TSharedPtr<FJsonObject> Spawn = FCollabLevelSync::MakeSpawnOp(Sender);
			const FName NewName = Sender->GetFName();
			World->EditorDestroyActor(Sender, true);
			Sender->Rename(nullptr, nullptr, REN_DontCreateRedirectors);
			TestEqual(TEXT("Spawn applied"), Sync->ApplyOps(CollabTests::OneOp(Spawn.ToSharedRef()), TEXT("Peer")).Applied, 1);
			AActor* NewInEditor = FindObjectFast<AActor>(World->PersistentLevel, NewName);
			const AActor* NewInGame = FCollabLevelSync::FindPlayCounterpart(NewInEditor);
			TestTrue(TEXT("New actor in the game, same name, same place"), NewInGame && NewInGame->GetActorLocation().Equals(FVector(-300, 0, 50), 0.01));
			TestTrue(TEXT("It plays (BeginPlay ran)"), NewInGame && NewInGame->HasActorBegunPlay());

			// Deleted: gone from the game too
			const TSharedRef<FJsonObject> Delete = MakeShared<FJsonObject>();
			Delete->SetStringField(TEXT("op"), TEXT("delete"));
			Delete->SetStringField(TEXT("path"), Path);
			TWeakObjectPtr<AActor> TargetInGame = FCollabLevelSync::FindPlayCounterpart(Target.Get());
			Sync->ApplyOps(CollabTests::OneOp(Delete), TEXT("Peer"));
			TestTrue(TEXT("Deleted in the game"), !TargetInGame.IsValid() || !IsValid(TargetInGame.Get()) || TargetInGame->IsActorBeingDestroyed());

			if (NewInEditor)
			{
				World->EditorDestroyActor(NewInEditor, true);
			}
			GEditor->RequestEndPlayMap();
		});

	CollabTests::WaitFor(this, 30.0,
		[]() { return GEditor->PlayWorld == nullptr; },
		[this, Sync](bool bMet) mutable
		{
			TestTrue(TEXT("PIE stopped"), bMet);
			Sync.Reset();
		});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabCaptureTest, "Collab.LevelSync.Capture", CollabTests::Flags)
bool FCollabCaptureTest::RunTest(const FString& Parameters)
{
	UWorld* World = FCollabLevelSync::GetEditorWorld();
	if (!TestNotNull(TEXT("Editor world"), World) || !TestNotNull(TEXT("Editor"), GEditor))
	{
		return false;
	}

	FCollabLevelSync Sync;
	Sync.SetCapturing(true);

	const auto OpTypes = [](const TArray<TSharedPtr<FJsonValue>>& Ops)
	{
		TArray<FString> Types;
		for (const TSharedPtr<FJsonValue>& Value : Ops)
		{
			const TSharedPtr<FJsonObject>* Op = nullptr;
			FString Type;
			if (Value->TryGetObject(Op) && (*Op)->TryGetStringField(TEXT("op"), Type))
			{
				Types.Add(Type);
			}
		}
		return Types;
	};

	// Spawn inside a transaction, as the editor does when you drop or duplicate an actor
	AStaticMeshActor* Actor = nullptr;
	{
		const FScopedTransaction Transaction(NSLOCTEXT("CollabTests", "Spawn", "Spawn"));
		World->PersistentLevel->Modify();
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.Name = MakeUniqueObjectName(World->PersistentLevel, AStaticMeshActor::StaticClass(), TEXT("CollabCaptureActor"));
		Actor = World->SpawnActor<AStaticMeshActor>(FVector::ZeroVector, FRotator::ZeroRotator, SpawnParameters);
	}
	if (!TestNotNull(TEXT("Spawned"), Actor))
	{
		return false;
	}
	TestTrue(TEXT("Spawn captured"), OpTypes(Sync.TakeOps()).Contains(TEXT("spawn")));

	// Move through the Details-panel path: Modify + property change in a transaction
	{
		const FScopedTransaction Transaction(NSLOCTEXT("CollabTests", "Move", "Move"));
		Actor->Modify();
		Actor->GetRootComponent()->Modify();
		Actor->SetActorLocation(FVector(500, 0, 0));
		Actor->PostEditMove(true);
	}
	TestTrue(TEXT("Move captured as a property change"), OpTypes(Sync.TakeOps()).Contains(TEXT("props")));

	// Our own remote edits are never captured back
	const TSharedRef<FJsonObject> Values = MakeShared<FJsonObject>();
	Values->SetStringField(TEXT("RelativeLocation"), TEXT("(X=700.000000,Y=0.000000,Z=0.000000)"));
	const TSharedRef<FJsonObject> PropsOp = MakeShared<FJsonObject>();
	PropsOp->SetStringField(TEXT("op"), TEXT("props"));
	PropsOp->SetStringField(TEXT("path"), Actor->GetRootComponent()->GetPathName());
	PropsOp->SetObjectField(TEXT("props"), Values);
	TestEqual(TEXT("Remote edit applied"), Sync.ApplyOps(CollabTests::OneOp(PropsOp), TEXT("Test")).Applied, 1);
	TestEqual(TEXT("Remote edit not echoed"), Sync.TakeOps().Num(), 0);

	// Delete, then undo: both reach the others
	const FString Path = Actor->GetPathName();
	{
		const FScopedTransaction Transaction(NSLOCTEXT("CollabTests", "Delete", "Delete"));
		World->EditorDestroyActor(Actor, true);
	}
	TestTrue(TEXT("Delete captured"), OpTypes(Sync.TakeOps()).Contains(TEXT("delete")));

	GEditor->UndoTransaction();
	TestTrue(TEXT("Undoing the delete re-creates the actor for the others"), OpTypes(Sync.TakeOps()).Contains(TEXT("spawn")));

	// Clean up
	if (AActor* Restored = Cast<AActor>(FSoftObjectPath(Path).ResolveObject()))
	{
		World->EditorDestroyActor(Restored, true);
	}
	Sync.SetCapturing(false);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// End to end between two editor processes (Scripts/run-e2e.sh). Skipped unless -CollabE2E is on the command line.
// The guest creates and moves an actor, the host sees it and moves it, the guest sees that and deletes it,
// the host sees the deletion. Add -CollabBus to go through the Message Bus instead of TCP.

namespace CollabE2E
{
	const TCHAR* ActorName = TEXT("CollabE2E_Cube");
	/** Exists only on the guest before it joins: its level differs from the host's. */
	const TCHAR* ExtraName = TEXT("CollabE2E_Extra");
	constexpr double GuestX = 1234.0;
	constexpr double HostX = 5678.0;

	FString LinkFile() { return FPaths::ProjectSavedDir() / TEXT("CollabE2E") / TEXT("link.txt"); }
	bool IsEnabled() { return FParse::Param(FCommandLine::Get(), TEXT("CollabE2E")); }
	bool UseBus() { return FParse::Param(FCommandLine::Get(), TEXT("CollabBus")); }
	/** -CollabRelay=IP:port: the host goes through that relay and the guest uses the link unchanged. */
	bool UseRelay() { return !CollabTests::RelayServer().IsEmpty(); }

	TSharedPtr<CollabTests::FScopedSettings> MakeSettings()
	{
		const ECollabTransport Transport = UseRelay() ? ECollabTransport::Relay : UseBus() ? ECollabTransport::MessageBus : ECollabTransport::Direct;
		return MakeShared<CollabTests::FScopedSettings>(Transport, true, CollabTests::RelayServer());
	}

	AActor* FindActor(const TCHAR* Name = ActorName)
	{
		UWorld* World = FCollabLevelSync::GetEditorWorld();
		AActor* Actor = World ? FindObject<AActor>(World->PersistentLevel, Name) : nullptr;
		return IsValid(Actor) ? Actor : nullptr;
	}

	void MoveInTransaction(AActor* Actor, double X)
	{
		const FScopedTransaction Transaction(NSLOCTEXT("CollabTests", "E2EMove", "E2E move"));
		Actor->Modify();
		Actor->GetRootComponent()->Modify();
		Actor->SetActorLocation(FVector(X, 0, 0));
		Actor->PostEditMove(true);
	}

	/** Runs Steps one after the other, each waiting for its condition; stops at the first failure. */
	struct FStep
	{
		FString Name;
		double Timeout;
		TFunction<bool()> Condition;
		TFunction<void()> Then;
	};

	void RunSteps(FAutomationTestBase* Test, TArray<FStep> Steps, TFunction<void()> Cleanup)
	{
		struct FState { int32 Index = 0; double Deadline = 0.0; bool bFailed = false; };
		TSharedRef<FState> State = MakeShared<FState>();
		TSharedRef<TArray<FStep>> Shared = MakeShared<TArray<FStep>>(MoveTemp(Steps));

		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([Test, State, Shared, Cleanup]()
		{
			if (State->Index >= Shared->Num() || State->bFailed)
			{
				Cleanup();
				return true;
			}
			FStep& Step = (*Shared)[State->Index];
			const double Now = FPlatformTime::Seconds();
			if (State->Deadline == 0.0)
			{
				State->Deadline = Now + Step.Timeout;
				UE_LOG(LogTemp, Display, TEXT("[CollabE2E] waiting: %s"), *Step.Name);
			}
			if (Step.Condition())
			{
				UE_LOG(LogTemp, Display, TEXT("[CollabE2E] ok: %s"), *Step.Name);
				if (Step.Then)
				{
					Step.Then();
				}
				++State->Index;
				State->Deadline = 0.0;
			}
			else if (Now > State->Deadline)
			{
				Test->AddError(FString::Printf(TEXT("Timed out: %s"), *Step.Name));
				State->bFailed = true;
			}
			return false;
		}));
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabE2EHostTest, "Collab.E2E.Host", CollabTests::Flags)
bool FCollabE2EHostTest::RunTest(const FString& Parameters)
{
	if (!CollabE2E::IsEnabled())
	{
		AddInfo(TEXT("Skipped: needs -CollabE2E and a guest process (Scripts/run-e2e.sh)."));
		return true;
	}

	TSharedPtr<CollabTests::FScopedSettings> Settings = CollabE2E::MakeSettings();
	TSharedPtr<FCollabSession> Host = MakeShared<FCollabSession>();
	if (!TestTrue(TEXT("Host opens"), Host->Host()))
	{
		return false;
	}

	// Publish the link for the guest process: as is for the bus and the relay (once it confirmed), loopback for TCP
	TArray<CollabE2E::FStep> Steps;
	Steps.Add({ TEXT("link ready"), 15.0,
		[Host]()
		{
			FString Link = Host->GetInviteLink();
			if (Link.IsEmpty())
			{
				return false;
			}
			if (!CollabE2E::UseBus() && !CollabE2E::UseRelay())
			{
				const FString Code = Link.RightChop(Link.Find(TEXT("/"), ESearchCase::IgnoreCase, ESearchDir::FromEnd) + 1);
				Link = FString::Printf(TEXT("udcollab://127.0.0.1:%d/%s"), CollabTests::TestPort, *Code);
			}
			return FFileHelper::SaveStringToFile(Link, *CollabE2E::LinkFile());
		}, nullptr });
	Steps.Add({ TEXT("guest joins"), 90.0, [Host]() { return Host->GetParticipants().Num() == 1; }, nullptr });
	Steps.Add({ TEXT("guest's new actor arrives at its position"), 90.0,
		[]() { const AActor* Actor = CollabE2E::FindActor(); return Actor && FMath::IsNearlyEqual(Actor->GetActorLocation().X, CollabE2E::GuestX, 0.1); },
		[]() { CollabE2E::MoveInTransaction(CollabE2E::FindActor(), CollabE2E::HostX); } });
	Steps.Add({ TEXT("guest deletes the actor after seeing our move"), 30.0, []() { return CollabE2E::FindActor() == nullptr; }, nullptr });
	Steps.Add({ TEXT("guest leaves"), 30.0, [Host]() { return Host->GetParticipants().Num() == 0; }, nullptr });

	CollabE2E::RunSteps(this, MoveTemp(Steps), [Host, Settings]() mutable
	{
		Host->Leave();
		IFileManager::Get().Delete(*CollabE2E::LinkFile());
		Settings.Reset();
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabE2EGuestTest, "Collab.E2E.Guest", CollabTests::Flags)
bool FCollabE2EGuestTest::RunTest(const FString& Parameters)
{
	if (!CollabE2E::IsEnabled())
	{
		AddInfo(TEXT("Skipped: needs -CollabE2E and a host process (Scripts/run-e2e.sh)."));
		return true;
	}

	TSharedPtr<CollabTests::FScopedSettings> Settings = CollabE2E::MakeSettings();
	TSharedPtr<FCollabSession> Guest = MakeShared<FCollabSession>();

	TArray<CollabE2E::FStep> Steps;
	// Diverge on purpose: an actor the host doesn't have, created before joining so it's never sent
	{
		UWorld* World = FCollabLevelSync::GetEditorWorld();
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.Name = CollabE2E::ExtraName;
		World->SpawnActor<AStaticMeshActor>(FVector(0, 300, 0), FRotator::ZeroRotator, SpawnParameters);
	}

	Steps.Add({ TEXT("host publishes its link"), 90.0,
		[Guest]()
		{
			FString Link;
			return FFileHelper::LoadFileToString(Link, *CollabE2E::LinkFile()) && !Link.IsEmpty() && Guest->Join(Link);
		}, nullptr });
	Steps.Add({ TEXT("joined"), 20.0, [Guest]() { return Guest->GetPhase() == FCollabSession::EPhase::Joined; },
		[this, Guest]() { TestTrue(TEXT("Saving the session's level is refused on the guest"), Guest->IsSavingLocked()); } });
	Steps.Add({ TEXT("divergence detected"), 20.0, [Guest]() { return Guest->IsLevelDiverged(); },
		[Guest]() { Guest->RequestResync(); } });
	Steps.Add({ TEXT("resync removes what the host doesn't have"), 20.0,
		[Guest]() { return !Guest->IsResyncPending() && !Guest->IsLevelDiverged() && CollabE2E::FindActor(CollabE2E::ExtraName) == nullptr; },
		[]()
		{
			// Create the actor as the editor does, then move it, both in transactions
			UWorld* World = FCollabLevelSync::GetEditorWorld();
			{
				const FScopedTransaction Transaction(NSLOCTEXT("CollabTests", "E2ESpawn", "E2E spawn"));
				World->PersistentLevel->Modify();
				FActorSpawnParameters SpawnParameters;
				SpawnParameters.Name = CollabE2E::ActorName;
				World->SpawnActor<AStaticMeshActor>(FVector::ZeroVector, FRotator::ZeroRotator, SpawnParameters);
			}
		} });
	Steps.Add({ TEXT("spawn sent"), 5.0, []() { return CollabE2E::FindActor() != nullptr; },
		[]() { CollabE2E::MoveInTransaction(CollabE2E::FindActor(), CollabE2E::GuestX); } });
	Steps.Add({ TEXT("host's move arrives"), 30.0,
		[]() { const AActor* Actor = CollabE2E::FindActor(); return Actor && FMath::IsNearlyEqual(Actor->GetActorLocation().X, CollabE2E::HostX, 0.1); },
		[]()
		{
			const FScopedTransaction Transaction(NSLOCTEXT("CollabTests", "E2EDelete", "E2E delete"));
			FCollabLevelSync::GetEditorWorld()->EditorDestroyActor(CollabE2E::FindActor(), true);
		} });
	// Give the delete a few ticks to leave before saying goodbye
	TSharedRef<double> LeaveAt = MakeShared<double>(0.0);
	Steps.Add({ TEXT("delete sent"), 5.0, [LeaveAt]()
		{
			if (*LeaveAt == 0.0)
			{
				*LeaveAt = FPlatformTime::Seconds() + 1.0;
			}
			return FPlatformTime::Seconds() > *LeaveAt;
		}, nullptr });

	CollabE2E::RunSteps(this, MoveTemp(Steps), [Guest, Settings]() mutable
	{
		Guest->Leave();
		Settings.Reset();
	});
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// What the others see of a participant (headless editors have no viewport, so a raw client plays the guest
// and sends real camera / selection states). Checks the objects behind the visuals; pixels stay a manual check.

namespace CollabPresence
{
	ACameraActor* FindParticipantCamera(const FString& Name)
	{
		UWorld* World = FCollabLevelSync::GetEditorWorld();
		for (ULevel* Level : World->GetLevels())
		{
			for (AActor* Actor : Level->Actors)
			{
				ACameraActor* Camera = Cast<ACameraActor>(Actor);
				if (IsValid(Camera) && Camera->GetActorLabel() == FString::Printf(TEXT("Camera of %s"), *Name))
				{
					return Camera;
				}
			}
		}
		return nullptr;
	}

	FString StateJson(const FString& SelectedPath)
	{
		return FString::Printf(TEXT("{\"type\":\"state\",\"cam\":{\"loc\":[100,200,300],\"rot\":[0,90,0],\"fov\":70},\"sel\":[\"%s\"]}"), *SelectedPath);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabPresenceTest, "Collab.Session.Presence", CollabTests::Flags)
bool FCollabPresenceTest::RunTest(const FString& Parameters)
{
	TSharedPtr<CollabTests::FScopedSettings> Settings = MakeShared<CollabTests::FScopedSettings>(false, false);
	TSharedPtr<FCollabSession> Host = MakeShared<FCollabSession>();
	if (!TestTrue(TEXT("Host opens"), Host->Host()))
	{
		return false;
	}

	// The actor the guest will select
	UWorld* World = FCollabLevelSync::GetEditorWorld();
	FActorSpawnParameters SpawnParameters;
	SpawnParameters.Name = MakeUniqueObjectName(World->PersistentLevel, AStaticMeshActor::StaticClass(), TEXT("CollabPresenceTarget"));
	TWeakObjectPtr<AStaticMeshActor> Target = World->SpawnActor<AStaticMeshActor>(FVector::ZeroVector, FRotator::ZeroRotator, SpawnParameters);
	if (!TestTrue(TEXT("Target spawned"), Target.IsValid()))
	{
		return false;
	}
	const FString TargetPath = Target->GetPathName();

	FText Error;
	TSharedPtr<FCollabTcpConnection> Client = MakeShareable(FCollabTcpConnection::ConnectTo(FIPv4Endpoint(FIPv4Address(127, 0, 0, 1), CollabTests::TestPort), Error).Release());
	if (!TestTrue(TEXT("Raw client connects"), Client.IsValid()))
	{
		return false;
	}
	const FString HostLink = Host->GetInviteLink();
	const FString Code = HostLink.RightChop(HostLink.Find(TEXT("/"), ESearchCase::IgnoreCase, ESearchDir::FromEnd) + 1);
	TSharedRef<bool> bHelloSent = MakeShared<bool>(false);
	TSharedRef<TArray<FString>> Received = MakeShared<TArray<FString>>();
	TSharedRef<TWeakObjectPtr<ACameraActor>> Camera = MakeShared<TWeakObjectPtr<ACameraActor>>();

	TArray<CollabE2E::FStep> Steps;
	Steps.Add({ TEXT("raw guest welcomed"), 5.0,
		[Client, Received, bHelloSent, Code]()
		{
			Client->Update(*Received);
			if (Client->IsReady() && !*bHelloSent)
			{
				*bHelloSent = true;
				Client->Send(FString::Printf(TEXT("{\"type\":\"hello\",\"version\":%d,\"code\":\"%s\",\"name\":\"Raw\"}"), CollabProtocol::Version, *Code));
			}
			return Received->ContainsByPredicate([](const FString& Json) { return Json.Contains(TEXT("\"welcome\"")); });
		},
		[Client, TargetPath]() { Client->Send(CollabPresence::StateJson(TargetPath)); } });

	Steps.Add({ TEXT("camera and selection shown"), 5.0,
		[Client, Received, Camera]()
		{
			Client->Update(*Received);
			*Camera = CollabPresence::FindParticipantCamera(TEXT("Raw"));
			return Camera->IsValid();
		},
		[this, Host, Camera, Target]()
		{
			ACameraActor* Actor = Camera->Get();
			TestTrue(TEXT("Camera where the guest looks"), Actor->GetActorLocation().Equals(FVector(100, 200, 300), 0.01));
			TestTrue(TEXT("Camera looks the same way"), Actor->GetActorRotation().Equals(FRotator(0, 90, 0), 0.01f));
			TestTrue(TEXT("Camera has the guest's field of view"), FMath::IsNearlyEqual(Actor->GetCameraComponent()->FieldOfView, 70.f));
			TestTrue(TEXT("Camera never saved"), Actor->HasAnyFlags(RF_Transient));
			TestTrue(TEXT("Camera can't be moved"), Actor->IsLockLocation());
			TestTrue(TEXT("Camera invisible in game"), Actor->IsHidden());
			TestTrue(TEXT("Camera deletable with Suppr"), Actor->HasAnyFlags(RF_Transactional));

			const FColor Expected = [&]() { FLinearColor Color = FCollabSession::GetParticipantColor(1); Color.A = 0.4f; return Color.ToFColor(true); }();
			TestTrue(TEXT("Selected actor tinted in the guest's color"), Target->GetStaticMeshComponent()->OverlayColor == Expected);

			const TArray<FCollabParticipantInfo> Seen = Host->GetParticipants();
			TestTrue(TEXT("Panel counts the selection"), Seen.Num() == 1 && Seen[0].SelectionCount == 1 && Seen[0].bHasCamera);
		} });

	// PIE during the session: the game world never shows a participant camera, and each side sees the other playing
	TSharedPtr<bool> bGuestSawHostPlay = MakeShared<bool>(false);
	TSharedPtr<bool> bGuestSawHostStop = MakeShared<bool>(false);
	TSharedPtr<FString> HostAvatarMesh = MakeShared<FString>();
	auto ReadHostPlay = [bGuestSawHostPlay, bGuestSawHostStop, HostAvatarMesh](const TArray<FString>& Messages)
	{
		for (const FString& Json : Messages)
		{
			FString Type;
			const TSharedPtr<FJsonObject> Message = CollabProtocol::ParseMessage(Json, Type);
			int32 Bones = 0;
			if (Message && Type == TEXT("avatar") && Message->TryGetNumberField(TEXT("n"), Bones) && Bones > 0)
			{
				Message->TryGetStringField(TEXT("mesh"), *HostAvatarMesh);
			}
			int32 Play = -1;
			if (Message && Type == TEXT("state") && Message->TryGetNumberField(TEXT("play"), Play))
			{
				if (Play == 1)
				{
					*bGuestSawHostPlay = true;
				}
				else if (Play == 0 && *bGuestSawHostPlay)
				{
					*bGuestSawHostStop = true;
				}
			}
		}
	};
	Steps.Add({ TEXT("play in editor starts"), 30.0,
		[Client, TargetPath, ReadHostPlay]()
		{
			// Keep the guest alive while PIE boots; it says it's in PIE too
			Client->Send(TEXT("{\"type\":\"state\",\"play\":1}"));
			TArray<FString> Messages;
			Client->Update(Messages);
			ReadHostPlay(Messages);
			if (!GEditor->PlayWorld && !GEditor->IsPlaySessionRequestQueued())
			{
				// The third person template's game mode: the player is Manny, whose pose streams to the others
				FRequestPlaySessionParams Params;
				Params.WorldType = EPlaySessionWorldType::PlayInEditor;
				Params.GameModeOverride = LoadClass<AGameModeBase>(nullptr, TEXT("/Game/ThirdPerson/Blueprints/BP_ThirdPersonGameMode.BP_ThirdPersonGameMode_C"));
				GEditor->RequestPlaySession(Params);
			}
			return GEditor->PlayWorld != nullptr;
		},
		[this]()
		{
			int32 VisibleCameras = 0;
			for (TActorIterator<ACameraActor> It(GEditor->PlayWorld); It; ++It)
			{
				if (It->GetActorLabel().StartsWith(TEXT("Camera of")) && !It->IsHidden())
				{
					++VisibleCameras;
				}
			}
			TestEqual(TEXT("No participant camera visible in the game"), VisibleCameras, 0);
		} });
	// The guest "plays" too: it sends Manny in its rest pose at a known spot, the host shows a ghost there
	const FString MannyPath = TEXT("/Game/Characters/Mannequins/Meshes/SKM_Manny_Simple.SKM_Manny_Simple");
	const FVector GhostLocation(400, -300, 120);
	const FString GuestAvatar = [&MannyPath, &GhostLocation]()
	{
		const USkeletalMesh* Manny = LoadObject<USkeletalMesh>(nullptr, *MannyPath);
		if (!Manny)
		{
			return FString();
		}
		TArray<float> Floats;
		for (const FTransform& Bone : Manny->GetRefSkeleton().GetRefBonePose())
		{
			const FVector T = Bone.GetTranslation();
			const FQuat Q = Bone.GetRotation();
			Floats.Append({ float(T.X), float(T.Y), float(T.Z), float(Q.X), float(Q.Y), float(Q.Z), float(Q.W) });
		}
		const TSharedRef<FJsonObject> Avatar = CollabProtocol::MakeMessage(TEXT("avatar"));
		Avatar->SetStringField(TEXT("mesh"), MannyPath);
		const TSharedRef<FJsonObject> Transform = MakeShared<FJsonObject>();
		CollabProtocol::WriteTransform(*Transform, FTransform(FRotator(0, 45, 0), GhostLocation));
		Avatar->SetObjectField(TEXT("xf"), Transform);
		Avatar->SetNumberField(TEXT("n"), Manny->GetRefSkeleton().GetNum());
		Avatar->SetStringField(TEXT("pose"), FBase64::Encode(reinterpret_cast<const uint8*>(Floats.GetData()), Floats.Num() * sizeof(float)));
		return CollabProtocol::ToJsonString(Avatar);
	}();
	TestFalse(TEXT("Manny is in the project"), GuestAvatar.IsEmpty());
	// While we play, the others' ghosts live in our game world; otherwise in the editor level
	const auto FindGhost = [](bool bInEditorWorld = false) -> AActor*
	{
		UWorld* World = !bInEditorWorld && GEditor->PlayWorld ? GEditor->PlayWorld.Get() : FCollabLevelSync::GetEditorWorld();
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (It->GetActorLabel().StartsWith(TEXT("Playtest of")))
			{
				return *It;
			}
		}
		return nullptr;
	};

	Steps.Add({ TEXT("each side sees the other in PIE"), 10.0,
		[Client, Host, ReadHostPlay, bGuestSawHostPlay, HostAvatarMesh, GuestAvatar, FindGhost, GhostLocation]()
		{
			Client->Send(TEXT("{\"type\":\"state\",\"play\":1}"));
			Client->Send(GuestAvatar);
			TArray<FString> Messages;
			Client->Update(Messages);
			ReadHostPlay(Messages);
			const TArray<FCollabParticipantInfo> Seen = Host->GetParticipants();
			const AActor* Ghost = FindGhost();
			return *bGuestSawHostPlay && Seen.Num() == 1 && Seen[0].PlayMode == ECollabPlayMode::PlayInEditor
				&& !HostAvatarMesh->IsEmpty() && Ghost && Ghost->GetActorLocation().Equals(GhostLocation, 1.0);
		},
		[this, HostAvatarMesh, FindGhost, MannyPath]()
		{
			TestTrue(TEXT("The host's playing character streams out (Manny's mesh)"), HostAvatarMesh->Contains(TEXT("SKM_")));
			const AActor* Ghost = FindGhost();
			const UPoseableMeshComponent* Pose = Ghost ? Ghost->FindComponentByClass<UPoseableMeshComponent>() : nullptr;
			TestTrue(TEXT("The guest's character appears in the editor level, with its mesh"), Pose && Pose->GetSkinnedAsset() && Pose->GetSkinnedAsset()->GetPathName() == MannyPath);
			TestTrue(TEXT("Ghost never saved"), Ghost && Ghost->HasAnyFlags(RF_Transient));
			TestTrue(TEXT("Both playing: the guest's character is in our game, visible"), Ghost && Ghost->GetWorld() == GEditor->PlayWorld && !Ghost->IsHidden());
			TestNull(TEXT("Not left behind in the editor level"), FindGhost(true));
			TestFalse(TEXT("Ghost never synchronized"), Ghost && FCollabLevelSync::IsSyncedActor(Ghost, FCollabLevelSync::GetEditorWorld()));
			GEditor->RequestEndPlayMap();
		} });
	Steps.Add({ TEXT("play in editor stops"), 30.0,
		[Client, Host, ReadHostPlay, bGuestSawHostStop, FindGhost]()
		{
			Client->Send(TEXT("{\"type\":\"state\",\"play\":0}"));
			TArray<FString> Messages;
			Client->Update(Messages);
			ReadHostPlay(Messages);
			const TArray<FCollabParticipantInfo> Seen = Host->GetParticipants();
			// The ghost leaves with the end of the guest's playtest
			return GEditor->PlayWorld == nullptr && *bGuestSawHostStop && Seen.Num() == 1 && Seen[0].PlayMode == ECollabPlayMode::None && !FindGhost();
		},
		[this, Host]() { TestEqual(TEXT("Session survives PIE"), Host->GetParticipants().Num(), 1); } });

	// The guest goes silent (crash, cable pulled): after the timeout everything about it disappears
	Steps.Add({ TEXT("silent guest dropped after the timeout"), 10.0,
		[Host]() { return Host->GetParticipants().Num() == 0; },
		[this, Camera, Target]()
		{
			TestFalse(TEXT("Its camera is gone"), Camera->IsValid() && IsValid(Camera->Get()));
			TestTrue(TEXT("The tint is removed"), Target->GetStaticMeshComponent()->OverlayColor == FColor(ForceInitToZero));
		} });

	CollabE2E::RunSteps(this, MoveTemp(Steps), [Host, Settings, Target]() mutable
	{
		Host->Leave();
		if (Target.IsValid())
		{
			FCollabLevelSync::GetEditorWorld()->EditorDestroyActor(Target.Get(), true);
		}
		Settings.Reset();
	});
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Screenshots of what a participant looks like, for a human (or reviewer) to check the rendering.
// Needs a rendering editor: Scripts/run-visual.sh. Skipped unless -CollabVisual is on the command line.

namespace CollabVisual
{
	/** The whole editor window, editor UI included: names and the preview inset are drawn by Slate, over the scene. */
	bool CaptureEditorWindow(const FString& Path)
	{
		TArray<TSharedRef<SWindow>> Windows;
		FSlateApplication::Get().GetAllVisibleWindowsOrdered(Windows);
		if (Windows.IsEmpty())
		{
			return false;
		}
		TArray<FColor> Pixels;
		FIntVector Size;
		if (!FSlateApplication::Get().TakeScreenshot(Windows[0], Pixels, Size) || Pixels.IsEmpty())
		{
			return false;
		}
		for (FColor& Pixel : Pixels)
		{
			Pixel.A = 255;
		}
		TArray64<uint8> Png;
		FImageUtils::PNGCompressImageArray(Size.X, Size.Y, Pixels, Png);
		return FFileHelper::SaveArrayToFile(Png, *Path);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCollabVisualTest, "Collab.Visual", CollabTests::Flags)
bool FCollabVisualTest::RunTest(const FString& Parameters)
{
	if (!FParse::Param(FCommandLine::Get(), TEXT("CollabVisual")))
	{
		AddInfo(TEXT("Skipped: needs -CollabVisual and a rendering editor (Scripts/run-visual.sh)."));
		return true;
	}
	if (!TestTrue(TEXT("A level viewport exists"), GEditor && GEditor->GetLevelViewportClients().Num() > 0))
	{
		return false;
	}

	TSharedPtr<CollabTests::FScopedSettings> Settings = MakeShared<CollabTests::FScopedSettings>(false, false);
	TSharedPtr<FCollabSession> Host = MakeShared<FCollabSession>();
	if (!TestTrue(TEXT("Host opens"), Host->Host()))
	{
		return false;
	}

	// A cube the guest selects, in front of the guest's camera
	UWorld* World = FCollabLevelSync::GetEditorWorld();
	FActorSpawnParameters SpawnParameters;
	SpawnParameters.Name = MakeUniqueObjectName(World->PersistentLevel, AStaticMeshActor::StaticClass(), TEXT("CollabVisualTarget"));
	TWeakObjectPtr<AStaticMeshActor> Target = World->SpawnActor<AStaticMeshActor>(FVector(600, 0, 100), FRotator::ZeroRotator, SpawnParameters);
	Target->GetStaticMeshComponent()->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
	const FString TargetPath = Target->GetPathName();

	FText Error;
	TSharedPtr<FCollabTcpConnection> Client = MakeShareable(FCollabTcpConnection::ConnectTo(FIPv4Endpoint(FIPv4Address(127, 0, 0, 1), CollabTests::TestPort), Error).Release());
	const FString HostLink = Host->GetInviteLink();
	const FString Code = HostLink.RightChop(HostLink.Find(TEXT("/"), ESearchCase::IgnoreCase, ESearchDir::FromEnd) + 1);
	const FString Folder = FPaths::ProjectSavedDir() / TEXT("CollabVisual");
	IFileManager::Get().DeleteDirectory(*Folder, false, true);

	TSharedRef<bool> bHelloSent = MakeShared<bool>(false);
	TSharedRef<double> ShotAt = MakeShared<double>(0.0);
	const FString State = FString::Printf(TEXT("{\"type\":\"state\",\"cam\":{\"loc\":[0,0,200],\"rot\":[-10,0,0],\"fov\":90},\"sel\":[\"%s\"]}"), *TargetPath);

	// Keeps the raw guest alive and the viewport redrawing between steps
	const auto Pump = [Client]()
	{
		TArray<FString> Ignored;
		Client->Update(Ignored);
		Client->Send(TEXT("{\"type\":\"state\"}"));
		GEditor->RedrawLevelEditingViewports(true);
	};

	// Waits a moment for the frame to settle, takes a screenshot (with the editor UI), then waits for the file
	const auto Shot = [Folder, ShotAt, Pump](const FString& Name)
	{
		return [Folder, ShotAt, Pump, Name]()
		{
			Pump();
			const double Now = FPlatformTime::Seconds();
			if (*ShotAt == 0.0)
			{
				*ShotAt = Now + 2.0;
			}
			if (*ShotAt > 0.0 && Now > *ShotAt)
			{
				FScreenshotRequest::RequestScreenshot(Folder / Name, true, false);
				CollabVisual::CaptureEditorWindow(Folder / Name.Replace(TEXT(".png"), TEXT("_window.png")));
				*ShotAt = -1.0;
			}
			if (IFileManager::Get().FileExists(*(Folder / Name)))
			{
				*ShotAt = 0.0;
				return true;
			}
			return false;
		};
	};

	FLevelEditorViewportClient* Viewport = GEditor->GetLevelViewportClients()[0];
	Viewport->SetRealtime(true);

	TArray<CollabE2E::FStep> Steps;
	Steps.Add({ TEXT("raw guest welcomed"), 10.0,
		[Client, bHelloSent, Code]()
		{
			TArray<FString> Received;
			Client->Update(Received);
			if (Client->IsReady() && !*bHelloSent)
			{
				*bHelloSent = true;
				Client->Send(FString::Printf(TEXT("{\"type\":\"hello\",\"version\":%d,\"code\":\"%s\",\"name\":\"Alice\"}"), CollabProtocol::Version, *Code));
			}
			return Received.ContainsByPredicate([](const FString& Json) { return Json.Contains(TEXT("\"welcome\"")); });
		},
		[Client, State, Viewport]()
		{
			Client->Send(State);
			// Look at the guest's camera and the cube it selected, from the side
			Viewport->SetViewLocation(FVector(250, 900, 450));
			Viewport->SetViewRotation((FVector(300, 0, 150) - FVector(250, 900, 450)).Rotation());
		} });
	Steps.Add({ TEXT("presence screenshot"), 30.0, Shot(TEXT("1_presence.png")),
		[]() { if (ACameraActor* Camera = CollabPresence::FindParticipantCamera(TEXT("Alice"))) { GEditor->SelectActor(Camera, true, true); } } });
	Steps.Add({ TEXT("preview screenshot (camera selected)"), 30.0, Shot(TEXT("2_preview.png")),
		[Host]() { GEditor->SelectNone(true, true); Host->Follow(1); } });
	Steps.Add({ TEXT("follow screenshot"), 30.0, Shot(TEXT("3_follow.png")), nullptr });

	CollabE2E::RunSteps(this, MoveTemp(Steps), [Host, Settings, Target]() mutable
	{
		Host->Leave();
		if (Target.IsValid())
		{
			FCollabLevelSync::GetEditorWorld()->EditorDestroyActor(Target.Get(), true);
		}
		Settings.Reset();
	});
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
