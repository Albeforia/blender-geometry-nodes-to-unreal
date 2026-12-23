#pragma once

#include "Engine/DataAsset.h"

#include "GeometryNodesBridgeSource.generated.h"

class UAssetImportData;
class FAssetRegistryTagsContext;

UCLASS(BlueprintType)
class GEOMETRYNODESBRIDGERUNTIME_API UGeometryNodesBridgeSource : public UDataAsset
{
    GENERATED_BODY()

public:
    /** Original file for reimport. Cooking uses the copy saved in this asset. */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Blender", meta = (FilePathFilter = "blend"))
    FFilePath BlendFile;

#if WITH_EDITORONLY_DATA
    UPROPERTY(VisibleAnywhere, Instanced, Category = "Import Settings")
    TObjectPtr<UAssetImportData> AssetImportData;
#endif

    bool ImportBlendFile(const FString& Filename);
    void SetReimportPath(const FString& Filename);
    bool HasEmbeddedBlend() const { return !EmbeddedBlend.IsEmpty(); }
    FString ResolveWorkerBlendFile() const;

    virtual void PostInitProperties() override;
#if WITH_EDITOR
    virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif
    virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;

private:
    UPROPERTY()
    TArray<uint8> EmbeddedBlend;
};
