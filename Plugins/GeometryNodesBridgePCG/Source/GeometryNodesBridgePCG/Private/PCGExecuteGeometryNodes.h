#pragma once

#include "PCGSettings.h"

#include "PCGExecuteGeometryNodes.generated.h"

class UGeometryNodesBridgeSource;

/** Runs one Geometry Nodes target per graph execution. Editor evaluation requires Blender. */
UCLASS(BlueprintType, ClassGroup = (Procedural))
class UPCGExecuteGeometryNodesSettings : public UPCGSettings
{
    GENERATED_BODY()

public:
#if WITH_EDITOR
    virtual FName GetDefaultNodeName() const override { return FName(TEXT("ExecuteGeometryNodes")); }
    virtual FText GetDefaultNodeTitle() const override;
    virtual FText GetNodeTooltipText() const override;
    virtual EPCGSettingsType GetType() const override { return EPCGSettingsType::Spatial; }
#endif

    /** Imported Geometry Nodes Bridge source asset. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings)
    TObjectPtr<UGeometryNodesBridgeSource> Source;

    /** Leave blank for a single target. For multiple targets use ObjectName|ModifierName. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings, meta = (PCG_Overridable))
    FString TargetId;

    /** Forward the combined PCG seed to an integer modifier socket named Seed. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings)
    bool bUsePCGSeed = false;

    virtual bool UseSeed() const override { return bUsePCGSeed; }

protected:
    virtual TArray<FPCGPinProperties> InputPinProperties() const override;
    virtual TArray<FPCGPinProperties> OutputPinProperties() const override;
    virtual FPCGElementPtr CreateElement() const override;
};
