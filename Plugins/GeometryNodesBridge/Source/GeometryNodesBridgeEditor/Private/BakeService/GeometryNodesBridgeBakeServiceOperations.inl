bool FGeometryNodesBridgeBakeService::BakeComponent(UGeometryNodesBridgeComponent* Component)
{
    check(IsInGameThread());
    if (Component == nullptr || Component->GetOwner() == nullptr)
    {
        return false;
    }

    const FBakedOutputSnapshot PreviousOutput = CaptureBakedOutputSnapshot(Component);
    const bool bWasShowingBakedOutput = Component->bShowingBakedOutput;
    FNewBridgeBakePackages NewPackages;
    FString MaterialError;

    if (Component->BakeOutputMode == EGeometryNodesBridgeBakeOutputMode::StaticMesh)
    {
        if (!Component->HasCookedMesh())
        {
            return false;
        }

        const FString BakeFolderPath = BuildBakeFolderPath(Component);

        FResolvedBakeMaterials ResolvedMaterialState;
        if (!ResolveMaterialsForSlots(Component, Component->LastCookedMaterialSlots, NewPackages, ResolvedMaterialState, MaterialError))
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, MaterialError);
            return false;
        }

        const TArray<UMaterialInterface*> ResolvedMaterials =
            BuildResolvedMaterialsForSlotList(Component->LastCookedMaterialSlots, ResolvedMaterialState);
        UStaticMesh* StaticMesh = BuildOrUpdateStaticMeshAsset(
            FString::Printf(TEXT("%s/Meshes"), *BakeFolderPath),
            FString::Printf(TEXT("SM_%s"), *GetOwnerSegment(Component)),
            Component->GetLastCookedMesh(),
            Component->LastCookedMaterialSlots,
            ResolvedMaterials,
            NewPackages);
        if (StaticMesh == nullptr)
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to build a baked static mesh asset."));
            return false;
        }

        AStaticMeshActor* BakedActor = SpawnOrUpdateBakedActor(Component, StaticMesh);
        if (BakedActor == nullptr)
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to spawn or update the baked static mesh actor."));
            return false;
        }

        Component->BakedStaticMesh = StaticMesh;
        Component->BakedActor = BakedActor;
        Component->BakedPrototypeMeshes.Reset();
        Component->GeneratedBakeMaterials = MoveTemp(ResolvedMaterialState.GeneratedMaterials);
        Component->SetBridgeStatus(
            EGeometryNodesBridgeComponentStatus::Cooked,
            FString::Printf(TEXT("Baked static mesh output to %s."), *StaticMesh->GetPathName()));
    }
    else
    {
        const FBridgeGeometryOutput* InstanceBake =
            FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().FindCachedGeometryOutput(Component);
        if (InstanceBake == nullptr || !InstanceBake->HasInstances())
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("No instanced bake payload is available yet."));
            return false;
        }

        // Resolve IDs exclusively against this component before creating any packages or actors.
        TMap<FString, UStaticMesh*> BoundMeshes;
        for (const FBridgeMeshPrototype& Prototype : InstanceBake->Meshes)
        {
            if (Prototype.Type != EBridgePrototypeType::UnrealAssetReference)
            {
                continue;
            }
            UStaticMesh* Mesh = Component->FindBoundStaticMesh(Prototype.AssetId);
            if (!IsValid(Mesh))
            {
                Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error,
                    TEXT("An instanced asset no longer matches the current bindings. Request a new cook."));
                return false;
            }
            BoundMeshes.Add(Prototype.AssetId, Mesh);
        }

        const FString SharedPrototypeMeshesFolderPath = FString::Printf(TEXT("%s/Meshes"), *BuildSharedPrototypeFolderPath(Component));

        TArray<FBridgeMaterialSlotDescriptor> MaterialSlots;
        GatherInstanceBakeMaterialSlots(*InstanceBake, MaterialSlots);

        FResolvedBakeMaterials ResolvedMaterialState;
        if (!ResolveMaterialsForSlots(Component, MaterialSlots, NewPackages, ResolvedMaterialState, MaterialError))
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, MaterialError);
            return false;
        }

        TMap<int32, TArray<FTransform>> PlacementsByPrototypeIndex;
        for (const FBridgeInstance& Placement : InstanceBake->Instances)
        {
            if (Placement.PrototypeIndex >= 0 && Placement.PrototypeIndex < InstanceBake->Meshes.Num())
            {
                PlacementsByPrototypeIndex.FindOrAdd(Placement.PrototypeIndex).Add(Placement.Transform);
            }
        }

        AActor* BakedActor = SpawnAttachedActor(Component, AActor::StaticClass());
        if (BakedActor == nullptr)
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to spawn the baked instanced actor."));
            return false;
        }

        USceneComponent* RootComponent = EnsureActorRootComponent(BakedActor, GetSourceMobility(Component));
        if (RootComponent == nullptr)
        {
            if (UWorld* World = BakedActor->GetWorld())
            {
                World->EditorDestroyActor(BakedActor, true);
            }
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to initialize the baked instanced actor root."));
            return false;
        }

        const FString SourceScopeKey = BuildSourceScopeKey(Component);
        TArray<FGeometryNodesBridgeBakedPrototypeMeshReference> PrototypeReferences;
        PrototypeReferences.Reserve(InstanceBake->Meshes.Num());

        for (int32 PrototypeIndex = 0; PrototypeIndex < InstanceBake->Meshes.Num(); ++PrototypeIndex)
        {
            const FBridgeMeshPrototype& Prototype = InstanceBake->Meshes[PrototypeIndex];
            if (Prototype.PrototypeKey.IsEmpty())
            {
                continue;
            }

            const bool bIsInputAsset = Prototype.Type == EBridgePrototypeType::UnrealAssetReference;
            UStaticMesh* SharedMesh = nullptr;
            if (bIsInputAsset)
            {
                SharedMesh = BoundMeshes.FindChecked(Prototype.AssetId);
            }
            else
            {
                TArray<UMaterialInterface*> DefaultMaterials;
                DefaultMaterials.Init(UMaterial::GetDefaultMaterial(MD_Surface), Prototype.Mesh.MaterialSlots.Num());
                SharedMesh = BuildOrUpdateStaticMeshAsset(
                    SharedPrototypeMeshesFolderPath,
                    FString::Printf(TEXT("SMI_%s"), *SanitizePackageSegment(Prototype.PrototypeKey)),
                    Prototype.Mesh,
                    Prototype.Mesh.MaterialSlots,
                    DefaultMaterials,
                    NewPackages);
            }
            if (SharedMesh == nullptr)
            {
                if (UWorld* World = BakedActor->GetWorld())
                {
                    World->EditorDestroyActor(BakedActor, true);
                }
                Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to build a shared prototype mesh asset."));
                return false;
            }

            FGeometryNodesBridgeBakedPrototypeMeshReference PrototypeReference;
            PrototypeReference.SourceScopeKey = SourceScopeKey;
            PrototypeReference.PrototypeKey = Prototype.PrototypeKey;
            PrototypeReference.Mesh = SharedMesh;
            PrototypeReference.bIsInputAsset = bIsInputAsset;
            PrototypeReferences.Add(MoveTemp(PrototypeReference));

            const TArray<FTransform>* InstanceTransforms = PlacementsByPrototypeIndex.Find(PrototypeIndex);
            if (InstanceTransforms == nullptr || InstanceTransforms->IsEmpty())
            {
                continue;
            }

            UHierarchicalInstancedStaticMeshComponent* HismComponent = NewObject<UHierarchicalInstancedStaticMeshComponent>(
                BakedActor,
                *FString::Printf(TEXT("%s_%d"), BakedHismComponentNamePrefix, PrototypeIndex),
                RF_Transactional);
            if (HismComponent == nullptr)
            {
                if (UWorld* World = BakedActor->GetWorld())
                {
                    World->EditorDestroyActor(BakedActor, true);
                }
                Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to allocate a baked HISM component."));
                return false;
            }

            BakedActor->AddInstanceComponent(HismComponent);
            HismComponent->SetupAttachment(RootComponent);
            HismComponent->SetMobility(GetSourceMobility(Component));
            HismComponent->SetCanEverAffectNavigation(false);
            HismComponent->SetStaticMesh(SharedMesh);
            if (bIsInputAsset)
            {
                // Leave native material slots inherited unless the artist supplied an override.
                for (int32 Index = 0; Index < SharedMesh->GetStaticMaterials().Num(); ++Index)
                {
                    const FString SlotId = FString::Printf(TEXT("UE_%s_%d"), *Prototype.AssetId, Index);
                    if (UMaterialInterface* Override = Component->FindOverrideMaterialBySlotId(SlotId))
                    {
                        HismComponent->SetMaterial(Index, Override);
                    }
                }
            }
            for (int32 SlotIndex = 0; SlotIndex < Prototype.Mesh.MaterialSlots.Num(); ++SlotIndex)
            {
                const FBridgeMaterialSlotDescriptor& Slot = Prototype.Mesh.MaterialSlots[SlotIndex];
                if (const TObjectPtr<UMaterialInterface>* Material = ResolvedMaterialState.MaterialsBySlotId.Find(Slot.SlotId))
                {
                    HismComponent->SetMaterial(SlotIndex, Material->Get());
                }
            }

            HismComponent->RegisterComponent();
            for (const FTransform& Transform : *InstanceTransforms)
            {
                HismComponent->AddInstance(Transform);
            }
        }

        Component->BakedActor = BakedActor;
        Component->BakedStaticMesh = nullptr;
        Component->BakedPrototypeMeshes = MoveTemp(PrototypeReferences);
        Component->GeneratedBakeMaterials = MoveTemp(ResolvedMaterialState.GeneratedMaterials);
        Component->SetBridgeStatus(
            EGeometryNodesBridgeComponentStatus::Cooked,
            FString::Printf(
                TEXT("Baked %d prototype meshes across %d placements (%d native assets)."),
                Component->BakedPrototypeMeshes.Num(),
                InstanceBake->Instances.Num(), BoundMeshes.Num()));
    }

    if (bWasShowingBakedOutput)
    {
        Component->SetShowingBakedOutput(true);
    }
    else
    {
        Component->SetShowingBakedOutput(false);
        Component->QueueShowBakedOutputOnNextTick();
    }

    CleanupReplacedBakedOutput(Component, PreviousOutput);
    if (!Component->ShouldUseAutomationScratchBakeRoot() && !NewPackages.Save())
    {
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error,
            TEXT("Baked actor created, but saving generated assets failed. Check the Output Log and save the affected packages before closing."));
        return false;
    }
    return true;
}

