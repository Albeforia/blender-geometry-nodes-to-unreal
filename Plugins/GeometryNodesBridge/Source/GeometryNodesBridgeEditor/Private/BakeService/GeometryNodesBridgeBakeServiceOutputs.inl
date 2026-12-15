bool FGeometryNodesBridgeBakeService::SelectBakedOutput(UGeometryNodesBridgeComponent* Component)
{
    if (Component == nullptr)
    {
        return false;
    }

    AActor* BakedActor = Component->BakedActor.Get();
    if (BakedActor)
    {
        GEditor->SelectNone(false, true, false);
        GEditor->SelectActor(BakedActor, true, true, true, true);
    }

    TArray<UObject*> ObjectsToSync;
    if (UStaticMesh* BakedMesh = Component->BakedStaticMesh.LoadSynchronous())
    {
        ObjectsToSync.Add(BakedMesh);
    }
    for (const FGeometryNodesBridgeBakedPrototypeMeshReference& PrototypeReference : Component->BakedPrototypeMeshes)
    {
        if (UStaticMesh* Mesh = PrototypeReference.Mesh.LoadSynchronous())
        {
            ObjectsToSync.AddUnique(Mesh);
        }
    }

    for (const FGeometryNodesBridgeGeneratedMaterialReference& Generated : Component->GeneratedBakeMaterials)
    {
        if (UMaterialInterface* Material = Generated.Material.LoadSynchronous())
        {
            ObjectsToSync.AddUnique(Material);
        }
    }

    if (!ObjectsToSync.IsEmpty())
    {
        GEditor->SyncBrowserToObjects(ObjectsToSync);
        return true;
    }

    return BakedActor != nullptr;
}

bool FGeometryNodesBridgeBakeService::DeleteBakedOutput(UGeometryNodesBridgeComponent* Component)
{
    if (Component == nullptr || !Component->HasBakedOutput())
    {
        return false;
    }

    const FBakedOutputSnapshot PreviousOutput = CaptureBakedOutputSnapshot(Component);
    Component->BakedActor = nullptr;
    Component->BakedStaticMesh = nullptr;
    Component->BakedPrototypeMeshes.Reset();
    Component->GeneratedBakeMaterials.Reset();
    Component->SetShowingBakedOutput(false);
    CleanupReplacedBakedOutput(Component, PreviousOutput);
    Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Cooked, TEXT("Deleted baked bridge output."));
    return true;
}
