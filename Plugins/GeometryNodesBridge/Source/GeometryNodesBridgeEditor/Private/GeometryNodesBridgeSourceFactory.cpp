#include "GeometryNodesBridgeSourceFactory.h"

#include "GeometryNodesBridgeRuntimeModule.h"
#include "GeometryNodesBridgeSource.h"
#include "Editor.h"
#include "EditorFramework/AssetImportData.h"
#include "Misc/Paths.h"
#include "Subsystems/ImportSubsystem.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(GeometryNodesBridgeSourceFactory)

UGeometryNodesBridgeSourceFactory::UGeometryNodesBridgeSourceFactory(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    bCreateNew = false;
    bEditorImport = true;
    SupportedClass = UGeometryNodesBridgeSource::StaticClass();
    ImportPriority = DefaultImportPriority;
    Formats.Add(TEXT("blend;Blender Scene"));
}

bool UGeometryNodesBridgeSourceFactory::FactoryCanImport(const FString& Filename)
{
    return FPaths::GetExtension(Filename).Equals(TEXT("blend"), ESearchCase::IgnoreCase);
}

UObject* UGeometryNodesBridgeSourceFactory::FactoryCreateFile(
    UClass* InClass,
    UObject* InParent,
    FName InName,
    EObjectFlags Flags,
    const FString& Filename,
    const TCHAR* Parms,
    FFeedbackContext* Warn,
    bool& bOutOperationCanceled)
{
    GEditor->GetEditorSubsystem<UImportSubsystem>()->BroadcastAssetPreImport(
        this,
        InClass,
        InParent,
        InName,
        *FPaths::GetExtension(Filename));

    UGeometryNodesBridgeSource* SourceAsset = NewObject<UGeometryNodesBridgeSource>(InParent, InClass, InName, Flags);
    if (SourceAsset == nullptr)
    {
        GEditor->GetEditorSubsystem<UImportSubsystem>()->BroadcastAssetPostImport(this, nullptr);
        return nullptr;
    }

    SourceAsset->SetBlendFilePath(Filename);

    GEditor->GetEditorSubsystem<UImportSubsystem>()->BroadcastAssetPostImport(this, SourceAsset);
    return SourceAsset;
}

bool UGeometryNodesBridgeSourceFactory::CanReimport(UObject* Obj, TArray<FString>& OutFilenames)
{
    const UGeometryNodesBridgeSource* Source = Cast<UGeometryNodesBridgeSource>(Obj);
    if (!Source || Source->BlendFile.FilePath.IsEmpty())
    {
        return false;
    }

    // Keep missing paths so Unreal can prompt for a replacement file.
    OutFilenames.Add(Source->BlendFile.FilePath);
    return true;
}

void UGeometryNodesBridgeSourceFactory::SetReimportPaths(UObject* Obj, const TArray<FString>& NewReimportPaths)
{
    UGeometryNodesBridgeSource* Source = Cast<UGeometryNodesBridgeSource>(Obj);
    if (Source && NewReimportPaths.Num() == 1 && FactoryCanImport(NewReimportPaths[0]))
    {
        Source->Modify();
        Source->SetBlendFilePath(NewReimportPaths[0]);
    }
}

EReimportResult::Type UGeometryNodesBridgeSourceFactory::Reimport(UObject* Obj)
{
    UGeometryNodesBridgeSource* Source = Cast<UGeometryNodesBridgeSource>(Obj);
    if (!Source || !Source->AssetImportData || !FactoryCanImport(Source->BlendFile.FilePath)
        || !FPaths::FileExists(Source->BlendFile.FilePath)
        || (!PreferredReimportPath.IsEmpty() && !FactoryCanImport(PreferredReimportPath)))
    {
        return EReimportResult::Failed;
    }

    if (!FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().ReimportSource(Source))
    {
        return EReimportResult::Failed;
    }

    Source->Modify();
    Source->AssetImportData->Modify();
    Source->AssetImportData->Update(Source->BlendFile.FilePath);
    return EReimportResult::Succeeded;
}
