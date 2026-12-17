// A native preview omits the ISM triangles. Only a static mesh bake of such a
// preview needs a fresh flattened evaluation. The session serializes requests.
struct FGeometryNodesBridgeBakeService::FPendingMeshBake
{
    TWeakObjectPtr<UGeometryNodesBridgeComponent> Component;
    TWeakObjectPtr<UWorld> World;
    FString InputKey;
    FBridgeEvaluationHandle Handle;

    bool CanBake() const
    {
        AActor* Owner = Component.IsValid() ? Component->GetOwner() : nullptr;
        return IsValid(Owner) && World.IsValid() && Owner->GetWorld() == World.Get()
            && GEditor && !GEditor->PlayWorld && GEditor->GetEditorWorldContext().World() == World.Get()
            && !FLevelUtils::IsLevelLocked(Owner)
            && Component->BakeOutputMode == EGeometryNodesBridgeBakeOutputMode::StaticMesh
            && !Component->TargetId.IsEmpty() && Component->SchemaTargetId == Component->TargetId;
    }

    void OnEvaluated(const FBridgeEvaluationResult& Result)
    {
        PendingMeshBakes.Remove(Component);
        if (!Component.IsValid())
        {
            return;
        }

        FBridgeGeometryInput Current;
        FString CurrentKey;
        FString Error;
        if (!Result.Succeeded() || !Result.Output || !Result.Output->PreviewMesh.IsSet())
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error,
                Result.Error.IsEmpty() ? TEXT("No mesh was returned for baking.") : Result.Error);
        }
        else if (!CanBake()
            || !FGeometryNodesBridgeSessionManager::BuildGeometryInput(*Component.Get(), Current, CurrentKey, Error, false)
            || CurrentKey != InputKey)
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error,
                TEXT("Actor or inputs changed during evaluation. Bake again."));
        }
        else
        {
            BakeOutput(Component.Get(), &Result.Output->PreviewMesh.GetValue());
        }
    }
};

TMap<TWeakObjectPtr<UGeometryNodesBridgeComponent>, TSharedPtr<FGeometryNodesBridgeBakeService::FPendingMeshBake>>
    FGeometryNodesBridgeBakeService::PendingMeshBakes;

bool FGeometryNodesBridgeBakeService::BakeComponent(UGeometryNodesBridgeComponent* Component)
{
    if (!IsValid(Component) || Component->BakeOutputMode != EGeometryNodesBridgeBakeOutputMode::StaticMesh
        || Component->NativePreviewComponents.IsEmpty())
    {
        return BakeOutput(Component, nullptr);
    }
    if (PendingMeshBakes.Contains(Component))
    {
        return true;
    }

    const TSharedRef<FPendingMeshBake> Bake = MakeShared<FPendingMeshBake>();
    Bake->Component = Component;
    Bake->World = Component->GetWorld();
    if (!Bake->CanBake())
    {
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error,
            TEXT("Choose a target with a current schema in an unlocked editor level before baking."));
        return false;
    }

    FBridgeEvaluationRequest Request;
    FString Error;
    if (!FGeometryNodesBridgeSessionManager::BuildGeometryInput(*Component, Request.Input, Bake->InputKey, Error))
    {
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, Error);
        return false;
    }
    Request.BlendFilePath = Request.Input.SourceHandle;
    Request.RequestedOutputs = EBridgeEvaluationOutputs::Mesh;
    Bake->Handle = FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().EvaluateGeometry(
        Request, FOnBridgeEvaluationComplete::CreateSP(Bake, &FPendingMeshBake::OnEvaluated));
    if (!Bake->Handle.IsValid())
    {
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Could not queue Blender evaluation."));
        return false;
    }

    PendingMeshBakes.Add(Component, Bake);
    Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::CookQueued, TEXT("Evaluating full geometry for static mesh bake."));
    return true;
}

void FGeometryNodesBridgeBakeService::CancelPendingMeshBakes()
{
    if (FModuleManager::Get().IsModuleLoaded(TEXT("GeometryNodesBridgeRuntime")))
    {
        for (const auto& Entry : PendingMeshBakes)
        {
            FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().CancelEvaluation(Entry.Value->Handle);
        }
    }
    PendingMeshBakes.Reset();
}

bool FGeometryNodesBridgeBakeService::BakeOutput(
    UGeometryNodesBridgeComponent* Component, const FBridgeDecodedMesh* FlattenedMesh)
{
    check(IsInGameThread());
    if (!IsValid(Component) || !IsValid(Component->GetOwner()))
    {
        return false;
    }

    const FBakedOutputSnapshot PreviousOutput = CaptureBakedOutputSnapshot(Component);
    if (AActor* Previous = PreviousOutput.Actor.Get())
    {
        if (Previous->GetLevel() != Component->GetOwner()->GetLevel() || Previous->IsEditorOnly())
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error,
                TEXT("The baked actor must be a runtime actor in the same level as its source."));
            return false;
        }
    }

    Component->Modify();
    FNewBridgeBakePackages NewPackages;
    FString MaterialError;

    if (Component->BakeOutputMode == EGeometryNodesBridgeBakeOutputMode::StaticMesh)
    {
        if (!FlattenedMesh && (!Component->HasCookedMesh() || !Component->NativePreviewComponents.IsEmpty()))
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("No mesh is available to bake."));
            return false;
        }
        const FBridgeDecodedMesh& Mesh = FlattenedMesh ? *FlattenedMesh : Component->GetLastCookedMesh();
        if (Mesh.Triangles.IsEmpty() || Mesh.Sections.IsEmpty())
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("The mesh has no triangles or sections to bake."));
            return false;
        }
        const FString BakeFolderPath = BuildBakeFolderPath(Component);

        FResolvedBakeMaterials ResolvedMaterialState;
        if (!ResolveMaterialsForSlots(Component, Mesh.MaterialSlots, NewPackages, ResolvedMaterialState, MaterialError))
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, MaterialError);
            return false;
        }

        const TArray<UMaterialInterface*> ResolvedMaterials =
            BuildResolvedMaterialsForSlotList(Mesh.MaterialSlots, ResolvedMaterialState);
        UStaticMesh* StaticMesh = BuildOrUpdateStaticMeshAsset(
            FString::Printf(TEXT("%s/Meshes"), *BakeFolderPath),
            FString::Printf(TEXT("SM_%s"), *GetOwnerSegment(Component)),
            Mesh,
            Mesh.MaterialSlots,
            ResolvedMaterials,
            NewPackages);
        if (StaticMesh == nullptr)
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to build a baked static mesh asset."));
            return false;
        }

        AStaticMeshActor* BakedActor = Cast<AStaticMeshActor>(FindOrSpawnBakedActor(Component, AStaticMeshActor::StaticClass()));
        if (BakedActor == nullptr)
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to spawn or update the baked static mesh actor."));
            return false;
        }

        BakedActor->GetStaticMeshComponent()->Modify();
        BakedActor->GetStaticMeshComponent()->SetStaticMesh(StaticMesh);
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
            if (!InstanceBake->Meshes.IsValidIndex(Placement.PrototypeIndex))
            {
                Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Invalid instance prototype."));
                return false;
            }
            PlacementsByPrototypeIndex.FindOrAdd(Placement.PrototypeIndex).Add(Placement.Transform);
        }
        const FString SourceScopeKey = BuildSourceScopeKey(Component);
        TArray<FGeometryNodesBridgeBakedPrototypeMeshReference> PrototypeReferences;
        PrototypeReferences.Reserve(InstanceBake->Meshes.Num());

        for (int32 PrototypeIndex = 0; PrototypeIndex < InstanceBake->Meshes.Num(); ++PrototypeIndex)
        {
            const FBridgeMeshPrototype& Prototype = InstanceBake->Meshes[PrototypeIndex];
            if (Prototype.PrototypeKey.IsEmpty())
            {
                Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Missing prototype key."));
                return false;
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
                Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to build a shared prototype mesh asset."));
                return false;
            }

            FGeometryNodesBridgeBakedPrototypeMeshReference PrototypeReference;
            PrototypeReference.SourceScopeKey = SourceScopeKey;
            PrototypeReference.PrototypeKey = Prototype.PrototypeKey;
            PrototypeReference.Mesh = SharedMesh;
            PrototypeReference.bIsInputAsset = bIsInputAsset;
            PrototypeReferences.Add(MoveTemp(PrototypeReference));
        }

        // Resolve all assets before changing the existing actor or any of its components.
        AActor* BakedActor = FindOrSpawnBakedActor(Component, AActor::StaticClass());
        if (!BakedActor)
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to create the instanced output."));
            return false;
        }

        TInlineComponentArray<UHierarchicalInstancedStaticMeshComponent*> ExistingComponents(BakedActor);
        TMap<FName, UHierarchicalInstancedStaticMeshComponent*> Unused;
        for (UHierarchicalInstancedStaticMeshComponent* Existing : ExistingComponents)
        {
            if (Existing->GetName().StartsWith(BakedHismComponentNamePrefix))
            {
                Unused.Add(Existing->GetFName(), Existing);
            }
        }

        for (const auto& Entry : PlacementsByPrototypeIndex)
        {
            const int32 PrototypeIndex = Entry.Key;
            const FBridgeMeshPrototype& Prototype = InstanceBake->Meshes[PrototypeIndex];
            UStaticMesh* SharedMesh = PrototypeReferences[PrototypeIndex].Mesh.Get();
            const bool bIsInputAsset = Prototype.Type == EBridgePrototypeType::UnrealAssetReference;
            const FName Name(*FString::Printf(TEXT("%s_%d"), BakedHismComponentNamePrefix, PrototypeIndex));
            UHierarchicalInstancedStaticMeshComponent* HismComponent = nullptr;
            if (Unused.RemoveAndCopyValue(Name, HismComponent))
            {
                HismComponent->Modify();
                HismComponent->ClearInstances();
                HismComponent->EmptyOverrideMaterials();
            }
            else
            {
                HismComponent = NewObject<UHierarchicalInstancedStaticMeshComponent>(BakedActor, Name, RF_Transactional);
                BakedActor->AddInstanceComponent(HismComponent);
                HismComponent->SetupAttachment(BakedActor->GetRootComponent());
            }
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

            if (!HismComponent->IsRegistered())
            {
                HismComponent->RegisterComponent();
            }
            HismComponent->AddInstances(Entry.Value, false);
        }
        for (const auto& Entry : Unused)
        {
            BakedActor->RemoveInstanceComponent(Entry.Value);
            Entry.Value->DestroyComponent();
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

    Component->SetShowingBakedOutput(true);
    CleanupReplacedBakedOutput(Component, PreviousOutput, /*bDeleteUnusedAssets=*/FlattenedMesh == nullptr);
    if (!Component->ShouldUseAutomationScratchBakeRoot() && !NewPackages.Save())
    {
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error,
            TEXT("Baked actor created, but saving generated assets failed. Check the Output Log and save the affected packages before closing."));
        return false;
    }
    return true;
}

