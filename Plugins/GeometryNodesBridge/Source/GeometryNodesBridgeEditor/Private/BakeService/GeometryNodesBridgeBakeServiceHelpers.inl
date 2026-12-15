namespace
{
    constexpr TCHAR PlaceholderParentMaterialName[] = TEXT("M_GeometryNodesBridgePlaceholderParent");
    constexpr TCHAR PlaceholderSupportFolderName[] = TEXT("_BridgeSupport");
    constexpr TCHAR SharedPrototypeFolderName[] = TEXT("_SharedPrototypes");
    constexpr TCHAR PlaceholderParameterName[] = TEXT("BaseColor");
    constexpr TCHAR BakeBuildPathTag[] = TEXT("[GeometryNodesBridgeBakePath:EditorBuildSync_v2]");
    constexpr TCHAR BakedHismComponentNamePrefix[] = TEXT("GeometryNodesBridgeBakedHISM");

    FString NormalizeBakeRootPath(const FString& InPath)
    {
        FString Normalized = InPath.TrimStartAndEnd();
        if (Normalized.IsEmpty())
        {
            return TEXT("/Game/GeometryNodesBridge/Baked");
        }

        if (!Normalized.StartsWith(TEXT("/Game")))
        {
            Normalized = TEXT("/Game/GeometryNodesBridge/Baked");
        }

        while (Normalized.EndsWith(TEXT("/")))
        {
            Normalized.LeftChopInline(1);
        }

        return Normalized;
    }

    FString SanitizePackageSegment(const FString& InValue)
    {
        FString Sanitized;
        Sanitized.Reserve(InValue.Len());

        for (const TCHAR Character : InValue)
        {
            if (FChar::IsAlnum(Character))
            {
                Sanitized.AppendChar(Character);
            }
            else
            {
                Sanitized.AppendChar(TEXT('_'));
            }
        }

        while (Sanitized.Contains(TEXT("__")))
        {
            Sanitized.ReplaceInline(TEXT("__"), TEXT("_"));
        }

        Sanitized.TrimStartAndEndInline();
        bool bCharRemoved = false;
        Sanitized.TrimCharInline(TEXT('_'), &bCharRemoved);
        return Sanitized.IsEmpty() ? TEXT("BridgeAsset") : Sanitized;
    }

    FString GetSourceSegment(const UGeometryNodesBridgeComponent* Component)
    {
        return Component != nullptr && Component->Source != nullptr
            ? SanitizePackageSegment(Component->Source->GetName())
            : TEXT("BridgeSource");
    }

    FString GetOwnerSegment(const UGeometryNodesBridgeComponent* Component)
    {
        if (Component == nullptr || Component->GetOwner() == nullptr)
        {
            return TEXT("BridgeActor");
        }

        const AActor* Owner = Component->GetOwner();
#if WITH_EDITOR
        return SanitizePackageSegment(Owner->GetActorLabel(false));
#else
        return SanitizePackageSegment(Owner->GetName());
#endif
    }

    FString GetTargetSegment(const UGeometryNodesBridgeComponent* Component)
    {
        return Component != nullptr && !Component->TargetId.IsEmpty()
            ? SanitizePackageSegment(Component->TargetId)
            : TEXT("Target");
    }

    FString GetEffectiveBakeRootPath(const UGeometryNodesBridgeComponent* Component)
    {
        const UGeometryNodesBridgeSettings* Settings = GetDefault<UGeometryNodesBridgeSettings>();
        if (Component != nullptr
            && Component->ShouldUseAutomationScratchBakeRoot()
            && Settings != nullptr
            && !Settings->AutomationPerfScratchBakeRoot.IsEmpty())
        {
            return NormalizeBakeRootPath(Settings->AutomationPerfScratchBakeRoot);
        }

        return NormalizeBakeRootPath(Settings != nullptr ? Settings->BakeRootContentPath : FString());
    }

    FString BuildBakeFolderPath(const UGeometryNodesBridgeComponent* Component)
    {
        const FString RootPath = GetEffectiveBakeRootPath(Component);
        return FString::Printf(
            TEXT("%s/%s/%s/%s"),
            *RootPath,
            *GetSourceSegment(Component),
            *GetOwnerSegment(Component),
            *GetTargetSegment(Component));
    }

    FString BuildSharedBakeScopePath(const UGeometryNodesBridgeComponent* Component)
    {
        const FString RootPath = GetEffectiveBakeRootPath(Component);
        return FString::Printf(
            TEXT("%s/%s/%s"),
            *RootPath,
            *GetSourceSegment(Component),
            *GetTargetSegment(Component));
    }

    FString BuildSourceScopeKey(const UGeometryNodesBridgeComponent* Component)
    {
        if (Component == nullptr || Component->Source == nullptr || Component->Source->BlendFile.FilePath.IsEmpty())
        {
            return FString();
        }

        FString SourceHandle = FPaths::ConvertRelativePathToFull(Component->Source->BlendFile.FilePath);
        FPaths::NormalizeFilename(SourceHandle);
        return SourceHandle;
    }

    FString BuildSharedPrototypeFolderPath(const UGeometryNodesBridgeComponent* Component)
    {
        return FString::Printf(
            TEXT("%s/%s"),
            *BuildSharedBakeScopePath(Component),
            SharedPrototypeFolderName);
    }

    FString BuildGeneratedMaterialsRootPath(const UGeometryNodesBridgeComponent* Component)
    {
        return Component != nullptr && Component->bShareGeneratedBakeMaterials
            ? BuildSharedBakeScopePath(Component)
            : BuildBakeFolderPath(Component);
    }

    FString BuildGeneratedMaterialsFolderPath(const UGeometryNodesBridgeComponent* Component)
    {
        return FString::Printf(TEXT("%s/Materials"), *BuildGeneratedMaterialsRootPath(Component));
    }

    FString BuildAssetObjectPath(const FString& PackagePath, const FString& AssetName)
    {
        return FString::Printf(TEXT("%s/%s.%s"), *PackagePath, *AssetName, *AssetName);
    }

    FString BuildAssetPackageName(const FString& PackagePath, const FString& AssetName)
    {
        return FString::Printf(TEXT("%s/%s"), *PackagePath, *AssetName);
    }

    template <typename AssetType>
    AssetType* LoadAssetByPath(const FString& PackagePath, const FString& AssetName)
    {
        const FString ObjectPath = BuildAssetObjectPath(PackagePath, AssetName);
        if (AssetType* LoadedAsset = FindObject<AssetType>(nullptr, *ObjectPath))
        {
            return LoadedAsset;
        }

        FString PackageFilename;
        const FString PackageName = BuildAssetPackageName(PackagePath, AssetName);
        if (!FPackageName::DoesPackageExist(PackageName, &PackageFilename))
        {
            return nullptr;
        }

        return LoadObject<AssetType>(nullptr, *ObjectPath);
    }

    FLinearColor MakeDeterministicPlaceholderColor(const FString& SlotId)
    {
        const uint32 Hash = GetTypeHash(SlotId);
        const uint8 Hue = static_cast<uint8>(Hash & 0xFFu);
        const uint8 Saturation = static_cast<uint8>(160u + ((Hash >> 8u) & 0x3Fu));
        const uint8 Value = static_cast<uint8>(200u + ((Hash >> 16u) & 0x2Fu));
        return FLinearColor::MakeFromHSV8(Hue, Saturation, Value);
    }

    // Only save assets created by this bake. Existing packages and user overrides
    // remain under the editor's normal save/checkout workflow.
    struct FNewBridgeBakePackages
    {
        TArray<UPackage*> Packages;

        void Add(UObject* Asset)
        {
            UPackage* Package = Asset->GetOutermost();
            if (Package->HasAnyPackageFlags(PKG_NewlyCreated) && !FPackageName::DoesPackageExist(Package->GetName()))
            {
                Packages.AddUnique(Package);
            }
        }

        bool Save() const
        {
            if (Packages.IsEmpty())
            {
                return true;
            }

            for (UPackage* Package : Packages)
            {
                if (!Package->FindAssetInPackage())
                {
                    UE_LOG(LogGeometryNodesBridgeBake, Error, TEXT("No registered asset in bake package '%s'."), *Package->GetName());
                    return false;
                }
            }

            bool bSaved = UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty=*/false);
            for (UPackage* Package : Packages)
            {
                FString Filename;
                if (!FPackageName::DoesPackageExist(Package->GetName(), &Filename))
                {
                    UE_LOG(LogGeometryNodesBridgeBake, Error, TEXT("Bake package was not written: %s"), *Package->GetName());
                    bSaved = false;
                }
                else
                {
                    UE_LOG(LogGeometryNodesBridgeBake, Log, TEXT("Saved bake package: %s"), *Filename);
                }
            }
            return bSaved;
        }
    };

    UMaterial* EnsurePlaceholderParentMaterial(const FString& BakeFolderPath, FNewBridgeBakePackages& NewPackages)
    {
        const FString SupportFolderPath = FString::Printf(TEXT("%s/%s"), *NormalizeBakeRootPath(BakeFolderPath), PlaceholderSupportFolderName);
        if (UMaterial* ExistingMaterial = LoadAssetByPath<UMaterial>(SupportFolderPath, PlaceholderParentMaterialName))
        {
            return ExistingMaterial;
        }

        FAssetToolsModule& AssetToolsModule = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools"));
        UMaterialFactoryNew* Factory = NewObject<UMaterialFactoryNew>();
        UMaterial* Material = Cast<UMaterial>(
            AssetToolsModule.Get().CreateAsset(PlaceholderParentMaterialName, SupportFolderPath, UMaterial::StaticClass(), Factory));
        if (Material == nullptr)
        {
            return nullptr;
        }

        Material->Modify();
        UMaterialEditingLibrary::DeleteAllMaterialExpressions(Material);

        UMaterialExpressionVectorParameter* ColorParameter = Cast<UMaterialExpressionVectorParameter>(
            UMaterialEditingLibrary::CreateMaterialExpression(Material, UMaterialExpressionVectorParameter::StaticClass(), -320, 0));
        if (ColorParameter == nullptr)
        {
            return nullptr;
        }

        ColorParameter->ParameterName = PlaceholderParameterName;
        ColorParameter->DefaultValue = FLinearColor::White;
        UMaterialEditingLibrary::ConnectMaterialProperty(ColorParameter, FString(), MP_BaseColor);
        UMaterialEditingLibrary::LayoutMaterialExpressions(Material);
        Material->SetUsageByFlag(MATUSAGE_InstancedStaticMeshes, true);
        UMaterialEditingLibrary::RecompileMaterial(Material);
        Material->MarkPackageDirty();
        NewPackages.Add(Material);
        return Material;
    }

    UMaterialInstanceConstant* EnsurePlaceholderMaterialInstance(
        const FString& MaterialsFolderPath,
        const FBridgeMaterialSlotDescriptor& Slot,
        UMaterialInterface* ParentMaterial,
        FNewBridgeBakePackages& NewPackages)
    {
        const FString AssetName = FString::Printf(TEXT("MI_%s"), *SanitizePackageSegment(Slot.SlotId));
        UMaterialInstanceConstant* Instance = LoadAssetByPath<UMaterialInstanceConstant>(MaterialsFolderPath, AssetName);
        const bool bNewInstance = Instance == nullptr;
        if (bNewInstance)
        {
            FAssetToolsModule& AssetToolsModule = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools"));
            UMaterialInstanceConstantFactoryNew* Factory = NewObject<UMaterialInstanceConstantFactoryNew>();
            Factory->InitialParent = ParentMaterial;
            Instance = Cast<UMaterialInstanceConstant>(
                AssetToolsModule.Get().CreateAsset(AssetName, MaterialsFolderPath, UMaterialInstanceConstant::StaticClass(), Factory));
        }

        if (Instance == nullptr)
        {
            return nullptr;
        }

        if (ParentMaterial != nullptr)
        {
            Instance->SetParentEditorOnly(ParentMaterial);
        }

        UMaterialEditingLibrary::SetMaterialInstanceVectorParameterValue(
            Instance,
            PlaceholderParameterName,
            MakeDeterministicPlaceholderColor(Slot.SlotId));
        Instance->PostEditChange();
        Instance->MarkPackageDirty();
        if (bNewInstance)
        {
            NewPackages.Add(Instance);
        }
        return Instance;
    }

    bool IsSectionRangeValid(const FBridgeDecodedMesh& Mesh, const FBridgeMeshSectionDescriptor& Section)
    {
        return Section.FirstVertex >= 0 &&
            Section.VertexCount > 0 &&
            Section.FirstVertex + Section.VertexCount <= Mesh.Positions.Num() &&
            Section.FirstIndex >= 0 &&
            Section.IndexCount >= 3 &&
            Section.FirstIndex + Section.IndexCount <= Mesh.Triangles.Num();
    }

    struct FResolvedBakeMaterials
    {
        TMap<FString, TObjectPtr<UMaterialInterface>> MaterialsBySlotId;
        TArray<FGeometryNodesBridgeGeneratedMaterialReference> GeneratedMaterials;
    };

    struct FBakedOutputSnapshot
    {
        TWeakObjectPtr<AActor> Actor;
        TSoftObjectPtr<UStaticMesh> StaticMesh;
        TArray<FGeometryNodesBridgeGeneratedMaterialReference> GeneratedMaterials;
        TArray<FGeometryNodesBridgeBakedPrototypeMeshReference> PrototypeMeshes;
    };

    int32 GetRenderTexCoordCount(const UStaticMesh* StaticMesh, int32 LODIndex)
    {
        if (StaticMesh == nullptr || StaticMesh->GetRenderData() == nullptr || !StaticMesh->GetRenderData()->LODResources.IsValidIndex(LODIndex))
        {
            return 0;
        }

        return StaticMesh->GetRenderData()->LODResources[LODIndex].VertexBuffers.StaticMeshVertexBuffer.GetNumTexCoords();
    }

    bool ShrinkRenderTexCoordsToUV0(UStaticMesh* StaticMesh, int32 LODIndex)
    {
        if (StaticMesh == nullptr || StaticMesh->GetRenderData() == nullptr || !StaticMesh->GetRenderData()->LODResources.IsValidIndex(LODIndex))
        {
            return false;
        }

        FStaticMeshLODResources& LODResources = StaticMesh->GetRenderData()->LODResources[LODIndex];
        FStaticMeshVertexBuffer& VertexBuffer = LODResources.VertexBuffers.StaticMeshVertexBuffer;
        const uint32 SourceTexCoordCount = VertexBuffer.GetNumTexCoords();
        if (SourceTexCoordCount <= 1)
        {
            return false;
        }

        const uint32 NumVertices = VertexBuffer.GetNumVertices();
        if (NumVertices == 0)
        {
            return false;
        }

        const bool bNeedsCPUAccess = VertexBuffer.GetAllowCPUAccess();
        const bool bUseFullPrecisionUVs = VertexBuffer.GetUseFullPrecisionUVs();
        const bool bUseHighPrecisionTangentBasis = VertexBuffer.GetUseHighPrecisionTangentBasis();

        TArray<FVector3f> TangentX;
        TArray<FVector3f> TangentY;
        TArray<FVector3f> TangentZ;
        TArray<FVector2f> UV0;
        TangentX.Reserve(NumVertices);
        TangentY.Reserve(NumVertices);
        TangentZ.Reserve(NumVertices);
        UV0.Reserve(NumVertices);

        for (uint32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
        {
            const FVector4f TangentXValue = VertexBuffer.VertexTangentX(VertexIndex);
            const FVector4f TangentZValue = VertexBuffer.VertexTangentZ(VertexIndex);
            TangentX.Add(FVector3f(TangentXValue.X, TangentXValue.Y, TangentXValue.Z));
            TangentY.Add(VertexBuffer.VertexTangentY(VertexIndex));
            TangentZ.Add(FVector3f(TangentZValue.X, TangentZValue.Y, TangentZValue.Z));
            UV0.Add(VertexBuffer.GetVertexUV(VertexIndex, 0));
        }

        VertexBuffer.CleanUp();
        VertexBuffer.SetUseHighPrecisionTangentBasis(bUseHighPrecisionTangentBasis);
        VertexBuffer.SetUseFullPrecisionUVs(bUseFullPrecisionUVs);
        VertexBuffer.Init(NumVertices, 1, bNeedsCPUAccess);

        for (uint32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
        {
            VertexBuffer.SetVertexTangents(VertexIndex, TangentX[VertexIndex], TangentY[VertexIndex], TangentZ[VertexIndex]);
            VertexBuffer.SetVertexUV(VertexIndex, 0, UV0[VertexIndex]);
        }

        return true;
    }

    bool ShrinkRenderTexCoordsIfPadded(
        UStaticMesh* StaticMesh,
        int32 LODIndex,
        const FString& MeshAssetName,
        int32 SourceUVChannelCount,
        const TCHAR* PhaseTag)
    {
        if (StaticMesh == nullptr || SourceUVChannelCount != 1)
        {
            return false;
        }

        if (StaticMesh->GetRenderData() == nullptr || !StaticMesh->GetRenderData()->LODResources.IsValidIndex(LODIndex))
        {
            return false;
        }

        const int32 RenderTexCoordsBeforeFix = GetRenderTexCoordCount(StaticMesh, LODIndex);
        if (RenderTexCoordsBeforeFix <= 1)
        {
            return false;
        }

        UE_LOG(
            LogGeometryNodesBridgeBake,
            Warning,
            TEXT("%s Shrinking padded render tex coords for '%s' %s (render tex coords before=%d)."),
            BakeBuildPathTag,
            *MeshAssetName,
            PhaseTag,
            RenderTexCoordsBeforeFix);

        TOptional<FStaticMeshComponentRecreateRenderStateContext> RecreateRenderStateContext;
        if (StaticMesh->AreRenderingResourcesInitialized())
        {
            const bool bInvalidateLighting = false;
            const bool bRefreshBounds = false;
            RecreateRenderStateContext.Emplace(StaticMesh, bInvalidateLighting, bRefreshBounds);
            StaticMesh->ReleaseResources();
            FlushRenderingCommands();
        }

        const bool bShrinkApplied = ShrinkRenderTexCoordsToUV0(StaticMesh, LODIndex);
        if (bShrinkApplied)
        {
            StaticMesh->UpdateUVChannelData(true);

            if (StaticMesh->AreRenderingResourcesInitialized() == false)
            {
                StaticMesh->InitResources();
            }
        }

        UE_LOG(
            LogGeometryNodesBridgeBake,
            Log,
            TEXT("%s UV shrink for '%s' %s: applied=%d, render tex coords before=%d, after=%d"),
            BakeBuildPathTag,
            *MeshAssetName,
            PhaseTag,
            bShrinkApplied ? 1 : 0,
            RenderTexCoordsBeforeFix,
            GetRenderTexCoordCount(StaticMesh, LODIndex));

        return bShrinkApplied;
    }

    // A previously generated mesh may itself be selected as an input on a bridge actor.
    bool IsBoundInputMesh(const UStaticMesh* Mesh)
    {
        for (TObjectIterator<UGeometryNodesBridgeComponent> It; It; ++It)
        {
            if (!IsValid(*It) || It->HasAnyFlags(RF_ClassDefaultObject))
            {
                continue;
            }
            for (const FGeometryNodesBridgeGeometryBinding& Binding : It->GeometryBindings)
            {
                if (Binding.StaticMeshAsset.Get() == Mesh || Binding.StaticMeshCollection.ContainsByPredicate(
                    [Mesh](const TObjectPtr<UStaticMesh>& Entry) { return Entry.Get() == Mesh; }))
                {
                    return true;
                }
            }
        }
        return false;
    }

    UStaticMesh* BuildOrUpdateStaticMeshAsset(
        const FString& MeshesFolderPath,
        const FString& MeshAssetName,
        const FBridgeDecodedMesh& CookedMesh,
        const TArray<FBridgeMaterialSlotDescriptor>& MaterialSlots,
        const TArray<UMaterialInterface*>& ResolvedMaterials,
        FNewBridgeBakePackages& NewPackages)
    {
        UStaticMesh* StaticMesh = LoadAssetByPath<UStaticMesh>(MeshesFolderPath, MeshAssetName);
        if (StaticMesh && IsBoundInputMesh(StaticMesh))
        {
            UE_LOG(LogGeometryNodesBridgeBake, Error, TEXT("Cannot overwrite a bound input mesh '%s'."), *StaticMesh->GetPathName());
            return nullptr;
        }
        const bool bNewMesh = StaticMesh == nullptr;
        if (bNewMesh)
        {
            UPackage* Package = CreatePackage(*FString::Printf(TEXT("%s/%s"), *MeshesFolderPath, *MeshAssetName));
            if (Package == nullptr)
            {
                return nullptr;
            }

            StaticMesh = NewObject<UStaticMesh>(Package, *MeshAssetName, RF_Public | RF_Standalone | RF_Transactional);
        }

        if (StaticMesh == nullptr)
        {
            return nullptr;
        }

        StaticMesh->Modify();

        StaticMesh->bAllowCPUAccess = true;
        StaticMesh->SetImportVersion(EImportStaticMeshVersion::LastVersion);
        StaticMesh->SetNumSourceModels(1);
        StaticMesh->SetLightMapCoordinateIndex(0);

        FMeshNaniteSettings NaniteSettings = StaticMesh->GetNaniteSettings();
        NaniteSettings.bEnabled = false;
        StaticMesh->SetNaniteSettings(NaniteSettings);

        if (StaticMesh->IsNaniteForceEnabled())
        {
            UE_LOG(
                LogGeometryNodesBridgeBake,
                Warning,
                TEXT("%s Nanite is force-enabled by the engine/project for '%s'; baked meshes may still build through the Nanite fallback path."),
                BakeBuildPathTag,
                *MeshAssetName);
        }

        FStaticMeshSourceModel& SourceModel = StaticMesh->GetSourceModel(0);
        SourceModel.BuildSettings = FMeshBuildSettings();
        SourceModel.BuildSettings.bRecomputeNormals = false;
        SourceModel.BuildSettings.bRecomputeTangents = true;
        SourceModel.BuildSettings.bGenerateLightmapUVs = false;
        SourceModel.BuildSettings.SrcLightmapIndex = 0;
        SourceModel.BuildSettings.DstLightmapIndex = 0;
        SourceModel.BuildSettings.bUseHighPrecisionTangentBasis = false;
        SourceModel.BuildSettings.bUseFullPrecisionUVs = false;

        TArray<FStaticMaterial> StaticMaterials;
        StaticMaterials.Reserve(MaterialSlots.Num());
        for (int32 SlotIndex = 0; SlotIndex < MaterialSlots.Num(); ++SlotIndex)
        {
            const FBridgeMaterialSlotDescriptor& Slot = MaterialSlots[SlotIndex];
            UMaterialInterface* MaterialInterface = ResolvedMaterials.IsValidIndex(SlotIndex) ? ResolvedMaterials[SlotIndex] : nullptr;
            StaticMaterials.Add(FStaticMaterial(
                MaterialInterface,
                FName(*Slot.SlotId),
                FName(*(Slot.BlenderMaterialName.IsEmpty() ? Slot.SlotId : Slot.BlenderMaterialName))));
        }
        StaticMesh->SetStaticMaterials(StaticMaterials);

        FMeshDescription MeshDescription;
        FStaticMeshAttributes Attributes(MeshDescription);
        Attributes.Register();

        FMeshDescriptionBuilder Builder;
        Builder.SetMeshDescription(&MeshDescription);
        Builder.SetNumUVLayers(1);
        Builder.ReserveNewVertices(CookedMesh.Positions.Num());

        UE_LOG(
            LogGeometryNodesBridgeBake,
            Log,
            TEXT("Bake mesh description '%s': requested UV layers=1, mesh UV element channels=%d, vertex-instance UV channels=%d, vertices=%d, triangles=%d"),
            *MeshAssetName,
            MeshDescription.GetNumUVElementChannels(),
            Attributes.GetVertexInstanceUVs().GetNumChannels(),
            CookedMesh.Positions.Num(),
            CookedMesh.Triangles.Num() / 3);

        TArray<FPolygonGroupID> PolygonGroups;
        PolygonGroups.Reserve(MaterialSlots.Num());
        for (const FBridgeMaterialSlotDescriptor& Slot : MaterialSlots)
        {
            PolygonGroups.Add(Builder.AppendPolygonGroup(FName(*Slot.SlotId)));
        }

        TArray<FVertexID> VertexIds;
        TArray<FVertexInstanceID> VertexInstanceIds;
        VertexIds.SetNum(CookedMesh.Positions.Num());
        VertexInstanceIds.SetNum(CookedMesh.Positions.Num());

        for (int32 VertexIndex = 0; VertexIndex < CookedMesh.Positions.Num(); ++VertexIndex)
        {
            VertexIds[VertexIndex] = Builder.AppendVertex(CookedMesh.Positions[VertexIndex]);
            VertexInstanceIds[VertexIndex] = Builder.AppendInstance(VertexIds[VertexIndex]);
            if (CookedMesh.Normals.IsValidIndex(VertexIndex))
            {
                Builder.SetInstanceNormal(VertexInstanceIds[VertexIndex], CookedMesh.Normals[VertexIndex]);
            }
            if (CookedMesh.UV0.IsValidIndex(VertexIndex))
            {
                Builder.SetInstanceUV(VertexInstanceIds[VertexIndex], CookedMesh.UV0[VertexIndex], 0);
            }
        }

        for (const FBridgeMeshSectionDescriptor& Section : CookedMesh.Sections)
        {
            if (!PolygonGroups.IsValidIndex(Section.SectionIndex) || !IsSectionRangeValid(CookedMesh, Section))
            {
                continue;
            }

            for (int32 TriangleIndex = Section.FirstIndex; TriangleIndex + 2 < Section.FirstIndex + Section.IndexCount; TriangleIndex += 3)
            {
                const int32 Index0 = CookedMesh.Triangles[TriangleIndex + 0];
                const int32 Index1 = CookedMesh.Triangles[TriangleIndex + 1];
                const int32 Index2 = CookedMesh.Triangles[TriangleIndex + 2];

                if (!VertexInstanceIds.IsValidIndex(Index0) || !VertexInstanceIds.IsValidIndex(Index1) || !VertexInstanceIds.IsValidIndex(Index2))
                {
                    continue;
                }

                Builder.AppendTriangle(VertexInstanceIds[Index0], VertexInstanceIds[Index1], VertexInstanceIds[Index2], PolygonGroups[Section.SectionIndex]);
            }
        }

        FMeshDescription* StaticMeshDescription = StaticMesh->CreateMeshDescription(0);
        if (StaticMeshDescription == nullptr)
        {
            return nullptr;
        }

        *StaticMeshDescription = MeshDescription;
        StaticMesh->CommitMeshDescription(0);

        UE_LOG(
            LogGeometryNodesBridgeBake,
            Log,
            TEXT("%s Building '%s' via committed MeshDescription + UStaticMesh::Build(false, &BuildErrors)."),
            BakeBuildPathTag,
            *MeshAssetName);

        TArray<FText> BuildErrors;
        StaticMesh->Build(false, &BuildErrors);
        for (const FText& BuildError : BuildErrors)
        {
            UE_LOG(LogGeometryNodesBridgeBake, Warning, TEXT("Static mesh build warning for '%s': %s"), *MeshAssetName, *BuildError.ToString());
        }

        if (StaticMesh->GetRenderData() == nullptr || StaticMesh->GetRenderData()->LODResources.IsEmpty())
        {
            return nullptr;
        }

        ShrinkRenderTexCoordsIfPadded(StaticMesh, 0, MeshAssetName, MeshDescription.GetNumUVElementChannels(), TEXT("after editor build"));

        StaticMesh->CreateBodySetup();
        if (UBodySetup* BodySetup = StaticMesh->GetBodySetup())
        {
            BodySetup->CollisionTraceFlag = CTF_UseComplexAsSimple;
            BodySetup->MarkPackageDirty();
        }

        FMeshSectionInfoMap& SectionInfoMap = StaticMesh->GetSectionInfoMap();
        FMeshSectionInfoMap& OriginalSectionInfoMap = StaticMesh->GetOriginalSectionInfoMap();
        for (int32 SectionIndex = 0; SectionIndex < StaticMaterials.Num(); ++SectionIndex)
        {
            const FMeshSectionInfo SectionInfo(SectionIndex);
            SectionInfoMap.Set(0, SectionIndex, SectionInfo);
            OriginalSectionInfoMap.Set(0, SectionIndex, SectionInfo);
        }

        StaticMesh->PostEditChange();
        ShrinkRenderTexCoordsIfPadded(StaticMesh, 0, MeshAssetName, MeshDescription.GetNumUVElementChannels(), TEXT("after PostEditChange"));

        UE_LOG(
            LogGeometryNodesBridgeBake,
            Log,
            TEXT("Built static mesh '%s': source UV channels=%d, built UV channels=%d, built tex coords=%d"),
            *StaticMesh->GetPathName(),
            MeshDescription.GetNumUVElementChannels(),
            StaticMesh->GetNumUVChannels(0),
            StaticMesh->GetNumTexCoords(0));

        // AssetCreated broadcasts the current LOD, bounds and material tags immediately.
        // Announce the mesh only after the final build has populated the render data.
        if (bNewMesh)
        {
            FAssetRegistryModule::AssetCreated(StaticMesh);
            NewPackages.Add(StaticMesh);
        }
        StaticMesh->MarkPackageDirty();
        return StaticMesh;
    }

    void GatherInstanceBakeMaterialSlots(const FBridgeGeometryOutput& InstanceBake, TArray<FBridgeMaterialSlotDescriptor>& OutSlots)
    {
        OutSlots.Reset();

        TSet<FString> SeenSlotIds;
        for (const FBridgeMeshPrototype& Prototype : InstanceBake.Meshes)
        {
            for (const FBridgeMaterialSlotDescriptor& Slot : Prototype.Mesh.MaterialSlots)
            {
                if (Slot.SlotId.IsEmpty() || SeenSlotIds.Contains(Slot.SlotId))
                {
                    continue;
                }

                SeenSlotIds.Add(Slot.SlotId);
                OutSlots.Add(Slot);
            }
        }
    }

    bool ResolveMaterialsForSlots(
        UGeometryNodesBridgeComponent* Component,
        const TArray<FBridgeMaterialSlotDescriptor>& Slots,
        FNewBridgeBakePackages& NewPackages,
        FResolvedBakeMaterials& OutResolution,
        FString& OutError)
    {
        OutResolution.MaterialsBySlotId.Reset();
        OutResolution.GeneratedMaterials.Reset();

        UMaterial* PlaceholderParent = nullptr;
        const FString MaterialsFolderPath = BuildGeneratedMaterialsFolderPath(Component);
        for (const FBridgeMaterialSlotDescriptor& Slot : Slots)
        {
            if (Slot.SlotId.IsEmpty() || OutResolution.MaterialsBySlotId.Contains(Slot.SlotId))
            {
                continue;
            }

            if (UMaterialInterface* OverrideMaterial = Component->ResolveSlotMaterial(Slot.SlotId))
            {
                OutResolution.MaterialsBySlotId.Add(Slot.SlotId, OverrideMaterial);
                continue;
            }

            if (!PlaceholderParent)
            {
                PlaceholderParent = EnsurePlaceholderParentMaterial(BuildGeneratedMaterialsRootPath(Component), NewPackages);
                if (!PlaceholderParent)
                {
                    OutError = TEXT("Failed to create the bake parent material.");
                    return false;
                }
            }

            UMaterialInstanceConstant* PlaceholderInstance = EnsurePlaceholderMaterialInstance(
                MaterialsFolderPath, Slot, PlaceholderParent, NewPackages);
            if (!PlaceholderInstance)
            {
                OutError = FString::Printf(TEXT("Failed to create material for slot '%s'."), *Slot.SlotId);
                return false;
            }
            OutResolution.MaterialsBySlotId.Add(Slot.SlotId, PlaceholderInstance);
            FGeometryNodesBridgeGeneratedMaterialReference GeneratedReference;
            GeneratedReference.SlotId = Slot.SlotId;
            GeneratedReference.SlotName = Slot.SlotName;
            GeneratedReference.BlenderMaterialName = Slot.BlenderMaterialName;
            GeneratedReference.Material = PlaceholderInstance;
            OutResolution.GeneratedMaterials.Add(MoveTemp(GeneratedReference));
        }
        return true;
    }

    TArray<UMaterialInterface*> BuildResolvedMaterialsForSlotList(
        const TArray<FBridgeMaterialSlotDescriptor>& Slots,
        const FResolvedBakeMaterials& ResolvedMaterials)
    {
        TArray<UMaterialInterface*> Materials;
        Materials.Reserve(Slots.Num());
        for (const FBridgeMaterialSlotDescriptor& Slot : Slots)
        {
            if (const TObjectPtr<UMaterialInterface>* Material = ResolvedMaterials.MaterialsBySlotId.Find(Slot.SlotId))
            {
                Materials.Add(Material->Get());
            }
            else
            {
                Materials.Add(nullptr);
            }
        }

        return Materials;
    }

    EComponentMobility::Type GetSourceMobility(const UGeometryNodesBridgeComponent* Component)
    {
        if (Component == nullptr || Component->GetOwner() == nullptr || Component->GetOwner()->GetRootComponent() == nullptr)
        {
            return EComponentMobility::Movable;
        }

        return static_cast<EComponentMobility::Type>(Component->GetOwner()->GetRootComponent()->Mobility.GetValue());
    }

    void AttachBakedActorToSource(UGeometryNodesBridgeComponent* Component, AActor* BakedActor)
    {
        if (Component == nullptr || Component->GetOwner() == nullptr || BakedActor == nullptr)
        {
            return;
        }

        AActor* SourceActor = Component->GetOwner();
        BakedActor->SetActorTransform(SourceActor->GetActorTransform());
        BakedActor->SetActorLabel(FString::Printf(TEXT("%s Baked"), *GetOwnerSegment(Component)));

        if (USceneComponent* SourceRootComponent = SourceActor->GetRootComponent())
        {
            BakedActor->AttachToComponent(SourceRootComponent, FAttachmentTransformRules::KeepWorldTransform);
        }
        else
        {
            BakedActor->AttachToActor(SourceActor, FAttachmentTransformRules::KeepWorldTransform);
        }

#if WITH_EDITOR
        BakedActor->SetFolderPath(SourceActor->GetFolderPath());
#endif
    }

    USceneComponent* EnsureActorRootComponent(AActor* Actor, const EComponentMobility::Type Mobility)
    {
        if (Actor == nullptr)
        {
            return nullptr;
        }

        USceneComponent* RootComponent = Actor->GetRootComponent();
        if (RootComponent == nullptr)
        {
            RootComponent = NewObject<USceneComponent>(Actor, TEXT("GeometryNodesBridgeBakedRoot"), RF_Transactional);
            if (RootComponent == nullptr)
            {
                return nullptr;
            }

            Actor->AddInstanceComponent(RootComponent);
            Actor->SetRootComponent(RootComponent);
            RootComponent->RegisterComponent();
        }

        RootComponent->SetMobility(Mobility);
        return RootComponent;
    }

    AActor* SpawnAttachedActor(UGeometryNodesBridgeComponent* Component, UClass* ActorClass)
    {
        if (Component == nullptr || Component->GetOwner() == nullptr || ActorClass == nullptr)
        {
            return nullptr;
        }

        AActor* SourceActor = Component->GetOwner();
        UWorld* World = SourceActor->GetWorld();
        if (World == nullptr)
        {
            return nullptr;
        }

        FActorSpawnParameters SpawnParameters;
        SpawnParameters.Owner = SourceActor;
        SpawnParameters.OverrideLevel = SourceActor->GetLevel();
        SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
        AActor* BakedActor = World->SpawnActor<AActor>(ActorClass, SourceActor->GetActorTransform(), SpawnParameters);
        if (BakedActor == nullptr)
        {
            return nullptr;
        }

        if (EnsureActorRootComponent(BakedActor, GetSourceMobility(Component)) == nullptr)
        {
            World->EditorDestroyActor(BakedActor, true);
            return nullptr;
        }

        AttachBakedActorToSource(Component, BakedActor);
        return BakedActor;
    }

    FBakedOutputSnapshot CaptureBakedOutputSnapshot(const UGeometryNodesBridgeComponent* Component)
    {
        FBakedOutputSnapshot Snapshot;
        if (Component == nullptr)
        {
            return Snapshot;
        }

        Snapshot.Actor = Component->BakedActor.Get();
        Snapshot.StaticMesh = Component->BakedStaticMesh;
        Snapshot.GeneratedMaterials = Component->GeneratedBakeMaterials;
        Snapshot.PrototypeMeshes = Component->BakedPrototypeMeshes;
        return Snapshot;
    }

    AStaticMeshActor* SpawnOrUpdateBakedActor(UGeometryNodesBridgeComponent* Component, UStaticMesh* StaticMesh)
    {
        if (Component == nullptr || Component->GetOwner() == nullptr || StaticMesh == nullptr)
        {
            return nullptr;
        }

        AActor* SourceActor = Component->GetOwner();
        UWorld* World = SourceActor->GetWorld();
        if (World == nullptr)
        {
            return nullptr;
        }

        AStaticMeshActor* BakedActor = Cast<AStaticMeshActor>(Component->BakedActor.Get());
        if (!IsValid(BakedActor) || BakedActor->GetWorld() != World)
        {
            FActorSpawnParameters SpawnParameters;
            SpawnParameters.Owner = SourceActor;
            SpawnParameters.OverrideLevel = SourceActor->GetLevel();
            SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
            BakedActor = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), SourceActor->GetActorTransform(), SpawnParameters);
            if (BakedActor == nullptr)
            {
                return nullptr;
            }
        }

        AttachBakedActorToSource(Component, BakedActor);
        if (UStaticMeshComponent* StaticMeshComponent = BakedActor->GetStaticMeshComponent())
        {
            StaticMeshComponent->SetMobility(GetSourceMobility(Component));
            StaticMeshComponent->SetStaticMesh(StaticMesh);
        }

        return BakedActor;
    }

    void CollectReferencedPrototypePaths(
        const UGeometryNodesBridgeComponent* ExcludedComponent,
        const FString& SourceScopeKey,
        TSet<FSoftObjectPath>& OutReferencedPaths)
    {
        OutReferencedPaths.Reset();

        if (SourceScopeKey.IsEmpty())
        {
            return;
        }

        for (TObjectIterator<UGeometryNodesBridgeComponent> It; It; ++It)
        {
            const UGeometryNodesBridgeComponent* Component = *It;
            if (!IsValid(Component) || Component == ExcludedComponent || Component->HasAnyFlags(RF_ClassDefaultObject))
            {
                continue;
            }

            for (const FGeometryNodesBridgeBakedPrototypeMeshReference& PrototypeReference : Component->BakedPrototypeMeshes)
            {
                if (PrototypeReference.SourceScopeKey != SourceScopeKey)
                {
                    continue;
                }

                const FSoftObjectPath MeshPath = PrototypeReference.Mesh.ToSoftObjectPath();
                if (MeshPath.IsValid())
                {
                    OutReferencedPaths.Add(MeshPath);
                }
            }
        }
    }

    void CollectReferencedGeneratedMaterialPaths(
        const UGeometryNodesBridgeComponent* ExcludedComponent,
        TSet<FSoftObjectPath>& OutReferencedPaths)
    {
        OutReferencedPaths.Reset();

        for (TObjectIterator<UGeometryNodesBridgeComponent> It; It; ++It)
        {
            const UGeometryNodesBridgeComponent* Component = *It;
            if (!IsValid(Component) || Component->HasAnyFlags(RF_ClassDefaultObject))
            {
                continue;
            }

            if (Component != ExcludedComponent)
            {
                for (const FGeometryNodesBridgeGeneratedMaterialReference& MaterialReference : Component->GeneratedBakeMaterials)
                {
                    const FSoftObjectPath MaterialPath = MaterialReference.Material.ToSoftObjectPath();
                    if (MaterialPath.IsValid())
                    {
                        OutReferencedPaths.Add(MaterialPath);
                    }
                }
            }

            for (const FGeometryNodesBridgeMaterialOverride& OverrideEntry : Component->MaterialOverrides)
            {
                if (OverrideEntry.Material == nullptr)
                {
                    continue;
                }

                const FSoftObjectPath MaterialPath(OverrideEntry.Material);
                if (MaterialPath.IsValid())
                {
                    OutReferencedPaths.Add(MaterialPath);
                }
            }
        }
    }

    void CleanupReplacedBakedOutput(UGeometryNodesBridgeComponent* Component, const FBakedOutputSnapshot& PreviousOutput)
    {
        if (Component == nullptr)
        {
            return;
        }

        if (AActor* PreviousActor = PreviousOutput.Actor.Get())
        {
            if (PreviousActor != Component->BakedActor.Get())
            {
                if (UWorld* World = PreviousActor->GetWorld())
                {
                    World->EditorDestroyActor(PreviousActor, true);
                }
            }
        }

        TArray<UObject*> AssetsToDelete;
        if (UStaticMesh* PreviousStaticMesh = PreviousOutput.StaticMesh.LoadSynchronous())
        {
            if (PreviousStaticMesh != Component->BakedStaticMesh.LoadSynchronous() && !IsBoundInputMesh(PreviousStaticMesh))
            {
                AssetsToDelete.AddUnique(PreviousStaticMesh);
            }
        }

        TSet<FSoftObjectPath> CurrentGeneratedMaterialPaths;
        for (const FGeometryNodesBridgeGeneratedMaterialReference& MaterialReference : Component->GeneratedBakeMaterials)
        {
            const FSoftObjectPath MaterialPath = MaterialReference.Material.ToSoftObjectPath();
            if (MaterialPath.IsValid())
            {
                CurrentGeneratedMaterialPaths.Add(MaterialPath);
            }
        }

        TOptional<TSet<FSoftObjectPath>> ReferencedGeneratedMaterialPaths;
        for (const FGeometryNodesBridgeGeneratedMaterialReference& MaterialReference : PreviousOutput.GeneratedMaterials)
        {
            const FSoftObjectPath MaterialPath = MaterialReference.Material.ToSoftObjectPath();
            if (!MaterialPath.IsValid() || CurrentGeneratedMaterialPaths.Contains(MaterialPath))
            {
                continue;
            }

            if (!ReferencedGeneratedMaterialPaths.IsSet())
            {
                TSet<FSoftObjectPath> GatheredPaths;
                CollectReferencedGeneratedMaterialPaths(Component, GatheredPaths);
                ReferencedGeneratedMaterialPaths = MoveTemp(GatheredPaths);
            }

            if (ReferencedGeneratedMaterialPaths->Contains(MaterialPath))
            {
                continue;
            }

            if (UMaterialInterface* Material = MaterialReference.Material.LoadSynchronous())
            {
                AssetsToDelete.AddUnique(Material);
            }
        }

        TSet<FSoftObjectPath> CurrentPrototypeMeshPaths;
        for (const FGeometryNodesBridgeBakedPrototypeMeshReference& PrototypeReference : Component->BakedPrototypeMeshes)
        {
            const FSoftObjectPath MeshPath = PrototypeReference.Mesh.ToSoftObjectPath();
            if (MeshPath.IsValid())
            {
                CurrentPrototypeMeshPaths.Add(MeshPath);
            }
        }

        TMap<FString, TSet<FSoftObjectPath>> ReferencedPrototypePathsByScope;
        for (const FGeometryNodesBridgeBakedPrototypeMeshReference& PrototypeReference : PreviousOutput.PrototypeMeshes)
        {
            const FSoftObjectPath MeshPath = PrototypeReference.Mesh.ToSoftObjectPath();
            if (PrototypeReference.bIsInputAsset || !MeshPath.IsValid() || CurrentPrototypeMeshPaths.Contains(MeshPath))
            {
                continue;
            }

            TSet<FSoftObjectPath>* ReferencedPaths = ReferencedPrototypePathsByScope.Find(PrototypeReference.SourceScopeKey);
            if (ReferencedPaths == nullptr)
            {
                TSet<FSoftObjectPath> GatheredPaths;
                CollectReferencedPrototypePaths(Component, PrototypeReference.SourceScopeKey, GatheredPaths);
                ReferencedPaths = &ReferencedPrototypePathsByScope.Add(PrototypeReference.SourceScopeKey, MoveTemp(GatheredPaths));
            }

            if (ReferencedPaths->Contains(MeshPath))
            {
                continue;
            }

            if (UStaticMesh* Mesh = PrototypeReference.Mesh.LoadSynchronous())
            {
                if (!IsBoundInputMesh(Mesh))
                {
                    AssetsToDelete.AddUnique(Mesh);
                }
            }
        }

        if (!AssetsToDelete.IsEmpty())
        {
            ObjectTools::DeleteObjects(AssetsToDelete, false);
        }
    }
}


