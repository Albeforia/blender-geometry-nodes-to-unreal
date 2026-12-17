#pragma once

#include "CoreMinimal.h"

class UGeometryNodesBridgeComponent;
struct FBridgeDecodedMesh;

class FGeometryNodesBridgeBakeService final
{
public:
    static bool BakeComponent(UGeometryNodesBridgeComponent* Component);
    static void CancelPendingMeshBakes();
    static bool SelectBakedOutput(UGeometryNodesBridgeComponent* Component);
    static bool DeleteBakedOutput(UGeometryNodesBridgeComponent* Component);

private:
    struct FPendingMeshBake;
    static TMap<TWeakObjectPtr<UGeometryNodesBridgeComponent>, TSharedPtr<FPendingMeshBake>> PendingMeshBakes;
    static bool BakeOutput(UGeometryNodesBridgeComponent* Component, const FBridgeDecodedMesh* FlattenedMesh);
};
