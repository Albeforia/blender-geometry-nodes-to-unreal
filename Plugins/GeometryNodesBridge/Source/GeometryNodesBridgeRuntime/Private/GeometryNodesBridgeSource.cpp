#include "GeometryNodesBridgeSource.h"

#include "GeometryNodesBridgeRuntimeModule.h"
#include "HAL/FileManager.h"
#include "IO/IoHash.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/UnrealType.h"

#if WITH_EDITORONLY_DATA
#include "EditorFramework/AssetImportData.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(GeometryNodesBridgeSource)

bool UGeometryNodesBridgeSource::ImportBlendFile(const FString& Filename)
{
    const FString Path = FPaths::ConvertRelativePathToFull(Filename);
    TArray<uint8> Bytes;
    const int64 Size = IFileManager::Get().FileSize(*Path);
    if (!FPaths::GetExtension(Path).Equals(TEXT("blend"), ESearchCase::IgnoreCase)
        || Size <= 0 || Size > MAX_int32 || !FFileHelper::LoadFileToArray(Bytes, *Path) || Bytes.Num() != Size)
    {
        UE_LOG(LogGeometryNodesBridge, Warning, TEXT("Could not embed Blender file '%s' (%lld bytes)."), *Path, Size);
        return false;
    }

    // Preserve the previous snapshot if reading a replacement failed.
    Modify();
    EmbeddedBlend = MoveTemp(Bytes);
    BlendFile.FilePath = Path;
#if WITH_EDITORONLY_DATA
    AssetImportData->Modify(false);
    AssetImportData->Update(Path);
#endif
    return true;
}

void UGeometryNodesBridgeSource::SetReimportPath(const FString& Filename)
{
    BlendFile.FilePath = Filename.IsEmpty() ? FString() : FPaths::ConvertRelativePathToFull(Filename);

#if WITH_EDITORONLY_DATA
    AssetImportData->Modify(false);
    if (BlendFile.FilePath.IsEmpty())
    {
        AssetImportData->SetSourceFiles({});
    }
    else
    {
        AssetImportData->UpdateFilenameOnly(BlendFile.FilePath);
    }
#endif
}

FString UGeometryNodesBridgeSource::ResolveWorkerBlendFile() const
{
    if (!HasEmbeddedBlend())
    {
        return {};
    }

    const FIoHash Hash = FIoHash::HashBuffer(EmbeddedBlend.GetData(), EmbeddedBlend.Num());
    const FString Directory = FPaths::ConvertRelativePathToFull(
        FPaths::ProjectSavedDir() / TEXT("GeometryNodesBridge/Blends"));
    const FString Path = Directory / (LexToString(Hash) + TEXT(".blend"));
    IFileManager& Files = IFileManager::Get();
    const auto IsCurrent = [&]()
    {
        FIoHashBuilder Builder;
        return Files.FileSize(*Path) == EmbeddedBlend.Num()
            && FFileHelper::LoadFileInBlocks(Path, [&Builder](FMemoryView Block) { Builder.Update(Block); })
            && Builder.Finalize() == Hash;
    };
    if (IsCurrent())
    {
        return Path;
    }

    // Publish only complete files, even when two editors share the same Saved directory.
    const FString Temp = FPaths::CreateTempFilename(*Directory, TEXT("Blend-"), TEXT(".tmp"));
    if (Files.MakeDirectory(*Directory, true) && FFileHelper::SaveArrayToFile(EmbeddedBlend, *Temp)
        && Files.Move(*Path, *Temp))
    {
        return Path;
    }
    Files.Delete(*Temp);
    if (IsCurrent())
    {
        return Path;
    }
    UE_LOG(LogGeometryNodesBridge, Error, TEXT("Cannot cache embedded Blender file for '%s' at '%s'."), *GetPathName(), *Path);
    return {};
}

void UGeometryNodesBridgeSource::PostInitProperties()
{
#if WITH_EDITORONLY_DATA
    if (!HasAnyFlags(RF_ClassDefaultObject) && AssetImportData == nullptr)
    {
        AssetImportData = NewObject<UAssetImportData>(this, TEXT("AssetImportData"));
    }
#endif

    Super::PostInitProperties();
}

#if WITH_EDITOR
void UGeometryNodesBridgeSource::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
    if (PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UGeometryNodesBridgeSource, BlendFile))
    {
        if (!BlendFile.FilePath.IsEmpty() && ImportBlendFile(BlendFile.FilePath))
        {
            FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().ReimportSource(this);
        }
        else
        {
            SetReimportPath(BlendFile.FilePath);
        }
    }
    Super::PostEditChangeProperty(PropertyChangedEvent);
}
#endif

void UGeometryNodesBridgeSource::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
#if WITH_EDITORONLY_DATA
    if (AssetImportData != nullptr)
    {
        Context.AddTag(FAssetRegistryTag(SourceFileTagName(), AssetImportData->GetSourceData().ToJson(), FAssetRegistryTag::TT_Hidden));
    }
#endif

    Super::GetAssetRegistryTags(Context);
}
