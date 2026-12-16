#pragma once

#include "CoreMinimal.h"

class UGeometryNodesBridgeComponent;
struct FBridgeGeometryOutput;

class FGeometryNodesBridgeBakeService final
{
public:
    static bool BakeComponent(UGeometryNodesBridgeComponent* Component);
    static void BakeAll();
    static bool CanBakeAll();
    static void CancelBakeAll();
    static bool SelectBakedOutput(UGeometryNodesBridgeComponent* Component);
    static bool DeleteBakedOutput(UGeometryNodesBridgeComponent* Component);

private:
    struct FBatch;
    static TSharedPtr<FBatch> ActiveBatch;
    static bool BakeOutput(UGeometryNodesBridgeComponent* Component, const FBridgeGeometryOutput* Evaluation);
};
