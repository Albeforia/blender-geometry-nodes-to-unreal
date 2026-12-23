#include "GeometryNodesBridgeSource.h"
#include "GeometryNodesBridgeSourceFactory.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FGeometryNodesBridgeEmbeddedSourceTest,
    "GeometryNodesBridge.Editor.Source.EmbeddedBlend",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGeometryNodesBridgeEmbeddedSourceTest::RunTest(const FString& Parameters)
{
    IFileManager& Files = IFileManager::Get();
    const FString Original = FPaths::CreateTempFilename(*FPaths::ProjectSavedDir(), TEXT("BridgeTest-"), TEXT(".blend"));
    FString FirstCache;
    FString SecondCache;
    ON_SCOPE_EXIT
    {
        Files.Delete(*Original);
        if (!FirstCache.IsEmpty()) { Files.Delete(*FirstCache); }
        if (!SecondCache.IsEmpty()) { Files.Delete(*SecondCache); }
    };

    // Unique binary data keeps the test independent of Blender and other cached files.
    TArray<uint8> Bytes;
    FMemoryWriter Fixture(Bytes);
    FGuid Id = FGuid::NewGuid();
    Fixture << Id;
    Bytes.Add(0);
    Bytes.Add(255);
    if (!TestTrue(TEXT("Write original"), FFileHelper::SaveArrayToFile(Bytes, *Original)))
    {
        return false;
    }

    UGeometryNodesBridgeSourceFactory* Factory = NewObject<UGeometryNodesBridgeSourceFactory>();
    bool bCancelled = false;
    UGeometryNodesBridgeSource* Source = Cast<UGeometryNodesBridgeSource>(Factory->FactoryCreateFile(
        UGeometryNodesBridgeSource::StaticClass(), GetTransientPackage(), NAME_None, RF_Transient,
        Original, nullptr, GWarn, bCancelled));
    if (!TestNotNull(TEXT("Import source"), Source))
    {
        return false;
    }

    TArray<uint8> Serialized;
    FMemoryWriter Writer(Serialized, true);
    FObjectAndNameAsStringProxyArchive Save(Writer, false);
    Source->SerializeScriptProperties(Save);
    TestTrue(TEXT("Remove original"), Files.Delete(*Original, true));

    UGeometryNodesBridgeSource* Reloaded = NewObject<UGeometryNodesBridgeSource>();
    FMemoryReader Reader(Serialized, true);
    FObjectAndNameAsStringProxyArchive Load(Reader, false);
    Load.SetCustomVersions(Save.GetCustomVersions());
    Reloaded->SerializeScriptProperties(Load);
    FirstCache = Reloaded->ResolveWorkerBlendFile();
    TArray<uint8> Extracted;
    if (!TestTrue(TEXT("Extract saved bytes without original"),
        !FirstCache.IsEmpty() && FFileHelper::LoadFileToArray(Extracted, *FirstCache) && Extracted == Bytes))
    {
        return false;
    }

    AddExpectedError(TEXT("Could not embed Blender file"), EAutomationExpectedErrorFlags::Contains, 1);
    TestTrue(TEXT("Missing original fails reimport"), Factory->Reimport(Reloaded) == EReimportResult::Failed);
    TestTrue(TEXT("Remove cache"), Files.Delete(*FirstCache, true));
    TestEqual(TEXT("Recreate previous snapshot after failed reimport"), Reloaded->ResolveWorkerBlendFile(), FirstCache);
    TestTrue(TEXT("Recreated bytes match"), FFileHelper::LoadFileToArray(Extracted, *FirstCache) && Extracted == Bytes);

    const TArray<uint8> FirstSnapshot = Bytes;
    Bytes.Last() ^= 1;
    TestTrue(TEXT("Write changed original"), FFileHelper::SaveArrayToFile(Bytes, *Original));
    TestEqual(TEXT("External edits wait for reimport"), Reloaded->ResolveWorkerBlendFile(), FirstCache);
    TestTrue(TEXT("Replace embedded bytes"), Reloaded->ImportBlendFile(Original));
    SecondCache = Reloaded->ResolveWorkerBlendFile();
    TestTrue(TEXT("Changed content has a new path"), !SecondCache.IsEmpty() && SecondCache != FirstCache);
    TestTrue(TEXT("Replacement bytes match"), FFileHelper::LoadFileToArray(Extracted, *SecondCache) && Extracted == Bytes);
    TestTrue(TEXT("Simulate same-size cache corruption"), FFileHelper::SaveArrayToFile(Bytes, *FirstCache));
    TestEqual(TEXT("Repair corrupted cache"), Source->ResolveWorkerBlendFile(), FirstCache);
    TestTrue(TEXT("Original snapshot remains independent"),
        FFileHelper::LoadFileToArray(Extracted, *FirstCache) && Extracted == FirstSnapshot);
    return true;
}

#endif
