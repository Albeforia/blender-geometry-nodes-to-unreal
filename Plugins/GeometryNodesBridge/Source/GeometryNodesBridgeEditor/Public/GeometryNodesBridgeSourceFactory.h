#pragma once

#include "Factories/Factory.h"
#include "EditorReimportHandler.h"

#include "GeometryNodesBridgeSourceFactory.generated.h"

class FFeedbackContext;
class UClass;
class UObject;

UCLASS(hidecategories = Object)
class UGeometryNodesBridgeSourceFactory : public UFactory, public FReimportHandler
{
    GENERATED_BODY()

public:
    UGeometryNodesBridgeSourceFactory(const FObjectInitializer& ObjectInitializer);

    virtual bool FactoryCanImport(const FString& Filename) override;
    virtual UObject* FactoryCreateFile(
        UClass* InClass,
        UObject* InParent,
        FName InName,
        EObjectFlags Flags,
        const FString& Filename,
        const TCHAR* Parms,
        FFeedbackContext* Warn,
        bool& bOutOperationCanceled) override;

    virtual bool CanReimport(UObject* Obj, TArray<FString>& OutFilenames) override;
    virtual void SetReimportPaths(UObject* Obj, const TArray<FString>& NewReimportPaths) override;
    virtual EReimportResult::Type Reimport(UObject* Obj) override;
};
