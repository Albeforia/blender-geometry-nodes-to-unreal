#include "GeometryNodesBridgeActor.h"
#include "GeometryNodesBridgeComponent.h"
#include "GeometryNodesBridgeMessages.h"
#include "Components/SplineComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/UserDefinedEnum.h"
#include "Engine/World.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/AutomationTest.h"
#include "PrimitiveSceneProxyDesc.h"
#include "ProceduralMeshComponent.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Tests/AutomationEditorCommon.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS

struct FGeometryNodesBridgeComponentTestAccess
{
    static void ApplyCurveOwnerDescription(UGeometryNodesBridgeComponent* Component, const FBridgeTargetCapabilities& Capabilities)
    {
        Component->ApplyCurveOwnerDescription(Capabilities);
    }

    static void RebuildInputValues(UGeometryNodesBridgeComponent* Component, const bool bPreserveExistingValues)
    {
        Component->RebuildInputValues(bPreserveExistingValues);
    }

    static void RebuildGeometryBindings(UGeometryNodesBridgeComponent* Component, const bool bPreserveExistingValues)
    {
        Component->RebuildGeometryBindings(bPreserveExistingValues);
    }

    static void NormalizeGeometryBindings(UGeometryNodesBridgeComponent* Component)
    {
        Component->NormalizeGeometryBindings();
    }

    static bool BuildGeometryBindingPayloads(
        const UGeometryNodesBridgeComponent* Component,
        TArray<FBridgeGeometryBindingPayload>& OutBindingPayloads,
        FString& OutBindingPayloadHash,
        FString& OutErrorMessage,
        TMap<FString, FBridgeAssetProxy>* OutProxies = nullptr)
    {
        return Component->BuildGeometryBindingPayloads(OutBindingPayloads, OutBindingPayloadHash, OutErrorMessage, OutProxies);
    }

    static UProceduralMeshComponent* EnsurePreviewMeshComponent(UGeometryNodesBridgeComponent* Component)
    {
        Component->EnsurePreviewMeshComponent();
        return Component->PreviewMeshComponent;
    }

    static void SyncMaterialOverridesFromCookedSlots(UGeometryNodesBridgeComponent* Component)
    {
        Component->SyncMaterialOverridesFromCookedSlots();
    }

    static void ApplyPreviewMaterials(UGeometryNodesBridgeComponent* Component)
    {
        Component->ApplyPreviewMaterials();
    }

    static void SetCookedMeshSections(UGeometryNodesBridgeComponent* Component, TArray<FBridgeMeshSectionDescriptor> Sections)
    {
        Component->LastCookedMesh.Sections = MoveTemp(Sections);
    }

    static EGeometryNodesBridgeGeometrySourceKind GetEffectiveGeometryBindingSourceKind(
        const UGeometryNodesBridgeComponent* Component,
        const FString& InputId)
    {
        return Component->GetEffectiveGeometryBindingSourceKind(InputId);
    }
};

namespace
{
    constexpr TCHAR EnumInputId[] = TEXT("mode");
    constexpr TCHAR MeshInputId[] = TEXT("mesh_input");
    constexpr TCHAR EmbeddedInputId[] = TEXT("embedded_curve");
    constexpr TCHAR SlotAId[] = TEXT("slot_a");
    constexpr TCHAR SlotBId[] = TEXT("slot_b");
    constexpr TCHAR LegacySlotId[] = TEXT("legacy_slot");

    void MarkWorldPackageClean(UWorld* World)
    {
        if (World == nullptr)
        {
            return;
        }

        if (UPackage* WorldPackage = World->GetOutermost())
        {
            WorldPackage->SetDirtyFlag(false);
        }
    }

    FActorSpawnParameters MakeTransientSpawnParameters(UWorld* World)
    {
        FActorSpawnParameters SpawnParameters;
        SpawnParameters.ObjectFlags |= RF_Transient;
        SpawnParameters.OverrideLevel = World != nullptr ? World->PersistentLevel : nullptr;
        SpawnParameters.bTemporaryEditorActor = true;
        SpawnParameters.bHideFromSceneOutliner = true;
        SpawnParameters.bCreateActorPackage = false;
        return SpawnParameters;
    }

    const FGeometryNodesBridgeMaterialOverride* FindOverrideBySlotId(
        const TArray<FGeometryNodesBridgeMaterialOverride>& Overrides,
        const FString& SlotId)
    {
        return Overrides.FindByPredicate([&SlotId](const FGeometryNodesBridgeMaterialOverride& Entry)
        {
            return Entry.SlotId == SlotId;
        });
    }

    FBridgeInputSchema MakeEnumSchema(
        const FString& LowLabel,
        const FString& MediumLabel,
        const FString& HighLabel)
    {
        FBridgeInputSchema Entry;
        Entry.Id = EnumInputId;
        Entry.Label = TEXT("Quality Mode");
        Entry.Type = EGeometryNodesBridgeInputType::Enum;
        Entry.DefaultEnumValue = 2;

        FBridgeEnumOption LowOption;
        LowOption.Id = TEXT("low");
        LowOption.Label = LowLabel;
        LowOption.Value = 1;
        Entry.EnumOptions.Add(LowOption);

        FBridgeEnumOption MediumOption;
        MediumOption.Id = TEXT("medium");
        MediumOption.Label = MediumLabel;
        MediumOption.Value = 2;
        Entry.EnumOptions.Add(MediumOption);

        FBridgeEnumOption HighOption;
        HighOption.Id = TEXT("high");
        HighOption.Label = HighLabel;
        HighOption.Value = 3;
        Entry.EnumOptions.Add(HighOption);

        return Entry;
    }

    FBridgeMaterialSlotDescriptor MakeMaterialSlot(const FString& SlotId, const FString& SlotName, const FString& BlenderMaterialName)
    {
        FBridgeMaterialSlotDescriptor Slot;
        Slot.SlotId = SlotId;
        Slot.SlotName = SlotName;
        Slot.BlenderMaterialName = BlenderMaterialName;
        return Slot;
    }

    FBridgeMeshSectionDescriptor MakeSection(const int32 SectionIndex, const FString& SlotId, const FString& SlotName)
    {
        FBridgeMeshSectionDescriptor Section;
        Section.SectionIndex = SectionIndex;
        Section.SlotId = SlotId;
        Section.SlotName = SlotName;
        Section.BlenderMaterialName = SlotName;
        return Section;
    }

    FBridgeGeometryInputDescriptor MakeGeometryDescriptor(
        const FString& InputId,
        const FString& Label,
        std::initializer_list<EGeometryNodesBridgeGeometrySourceKind> AllowedSourceKinds)
    {
        FBridgeGeometryInputDescriptor Descriptor;
        Descriptor.InputId = InputId;
        Descriptor.Label = Label;
        for (const EGeometryNodesBridgeGeometrySourceKind SourceKind : AllowedSourceKinds)
        {
            Descriptor.AllowedSourceKinds.Add(SourceKind);
        }

        return Descriptor;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FGeometryNodesBridgeSavedSchemaTest,
    "GeometryNodesBridge.Editor.Component.SavedSchema",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGeometryNodesBridgeSavedSchemaTest::RunTest(const FString& Parameters)
{
    UGeometryNodesBridgeComponent* Original = NewObject<UGeometryNodesBridgeComponent>();
    Original->TargetId = TEXT("Fence");
    Original->SchemaTargetId = Original->TargetId;
    Original->AvailableTargets.AddDefaulted_GetRef().TargetId = Original->TargetId;
    Original->GeometryInputDescriptors = {
        MakeGeometryDescriptor(EmbeddedInputId, TEXT("Path"), {EGeometryNodesBridgeGeometrySourceKind::EmbeddedSpline})};
    Original->TargetCapabilities.TargetKind = EGeometryNodesBridgeTargetKind::CurveOwner;
    Original->TargetCapabilities.bSupportsCurveOwner = true;

    TArray<uint8> Bytes;
    FMemoryWriter Writer(Bytes, true);
    FObjectAndNameAsStringProxyArchive Save(Writer, false);
    Original->SerializeScriptProperties(Save);

    UGeometryNodesBridgeComponent* Reloaded = NewObject<UGeometryNodesBridgeComponent>();
    FMemoryReader Reader(Bytes, true);
    FObjectAndNameAsStringProxyArchive Load(Reader, false);
    Load.SetCustomVersions(Save.GetCustomVersions());
    Reloaded->SerializeScriptProperties(Load);
    TestEqual(TEXT("Saved schema matches selected target"), Reloaded->SchemaTargetId, Original->TargetId);
    TestEqual(TEXT("Target options survive reload"), Reloaded->AvailableTargets.Num(), 1);
    TestEqual(TEXT("Geometry descriptors survive reload"), Reloaded->GeometryInputDescriptors.Num(), 1);
    TestTrue(TEXT("Spline editing is available before connecting"), Reloaded->TargetCapabilities.bSupportsCurveOwner);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FGeometryNodesBridgeEmbeddedSplineTest,
    "GeometryNodesBridge.Editor.Component.EmbeddedSplineInitializedOnce",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGeometryNodesBridgeEmbeddedSplineTest::RunTest(const FString& Parameters)
{
    UWorld* World = FAutomationEditorCommonUtils::CreateNewMap();
    if (!TestNotNull(TEXT("Created editor world"), World))
    {
        return false;
    }
    AGeometryNodesBridgeActor* Actor = World->SpawnActor<AGeometryNodesBridgeActor>(
        AGeometryNodesBridgeActor::StaticClass(), FTransform::Identity, MakeTransientSpawnParameters(World));
    if (!TestNotNull(TEXT("Spawned bridge actor"), Actor))
    {
        return false;
    }

    FBridgeTargetCapabilities Capabilities;
    Capabilities.TargetKind = EGeometryNodesBridgeTargetKind::CurveOwner;
    Capabilities.bSupportsCurveOwner = true;
    Capabilities.OwnerCurve.CurveType = EGeometryNodesBridgeCurveType::Bezier;
    Capabilities.OwnerCurve.Points.SetNum(2);
    const FVector Initial(200, 50, 0);
    Capabilities.OwnerCurve.Points[1].Position = Initial;
    using FAccess = FGeometryNodesBridgeComponentTestAccess;
    FAccess::ApplyCurveOwnerDescription(Actor->GetBridgeComponent(), Capabilities);
    if (USplineComponent* Spline = Actor->GetBridgeSplineComponent(); TestNotNull(TEXT("Created embedded spline"), Spline))
    {
        const auto Local = ESplineCoordinateSpace::Local;
        TestEqual(TEXT("New spline imports Blender points"), Spline->GetLocationAtSplinePoint(1, Local), Initial);
        Capabilities.OwnerCurve.Points[1].Position = FVector(300, 0, 0);
        FAccess::ApplyCurveOwnerDescription(Actor->GetBridgeComponent(), Capabilities);
        TestEqual(TEXT("Refresh preserves even an untouched spline"), Spline->GetLocationAtSplinePoint(1, Local), Initial);

        const FVector Edited(450, 75, 20);
        Spline->SetLocationAtSplinePoint(1, Edited, Local);
        FAccess::ApplyCurveOwnerDescription(Actor->GetBridgeComponent(), Capabilities);
        TestTrue(TEXT("Refresh reuses the same spline"), Actor->GetBridgeSplineComponent() == Spline);
        TestEqual(TEXT("Refresh preserves local points"), Spline->GetLocationAtSplinePoint(1, Local), Edited);
    }
    Actor->Destroy();
    MarkWorldPackageClean(World);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FGeometryNodesBridgeNativeAssetsTest,
    "GeometryNodesBridge.Editor.Component.NativeAssets",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGeometryNodesBridgeNativeAssetsTest::RunTest(const FString& Parameters)
{
    (void)Parameters;
    UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    UStaticMesh* Sphere = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
    if (!TestNotNull(TEXT("Cube available"), Cube) || !TestNotNull(TEXT("Sphere available"), Sphere))
    {
        return false;
    }

    using FAccess = FGeometryNodesBridgeComponentTestAccess;
    UGeometryNodesBridgeComponent* Component = NewObject<UGeometryNodesBridgeComponent>();
    Component->GeometryInputDescriptors = {
        MakeGeometryDescriptor(TEXT("Object"), TEXT("Rock"), {EGeometryNodesBridgeGeometrySourceKind::StaticMeshAsset}),
        MakeGeometryDescriptor(TEXT("Collection"), TEXT("Trees"), {EGeometryNodesBridgeGeometrySourceKind::StaticMeshCollection}),
    };
    FAccess::RebuildGeometryBindings(Component, false);
    TArray<FBridgeGeometryBindingPayload> Bindings;
    TMap<FString, FBridgeAssetProxy> Proxies;
    FString Key;
    FString Error;
    const auto Capture = [&]()
    {
        return FAccess::BuildGeometryBindingPayloads(Component, Bindings, Key, Error, &Proxies);
    };
    TestTrue(TEXT("Empty asset pickers preserve Blender defaults"), Capture() && Bindings.IsEmpty());
    Component->GeometryBindings[0].StaticMeshAsset = Cube;
    Component->GeometryBindings[1].StaticMeshCollection = { Sphere, Cube, Sphere };
    FAccess::RebuildGeometryBindings(Component, false);
    if (!Capture() || Bindings.Num() != 2 || Bindings[0].AssetIds.Num() != 1 || Bindings[1].AssetIds.Num() != 3)
    {
        AddError(FString::Printf(TEXT("Failed to capture saved asset bindings. %s"), *Error));
        return false;
    }

    const FString CubeId = Bindings[0].AssetIds[0];
    TestEqual(TEXT("Repeated assets share proxy buffers"), Proxies.Num(), 2);
    TestTrue(TEXT("Collection preserves order and duplicates"), Bindings[1].AssetIds[1] == CubeId
        && Bindings[1].AssetIds[0] == Bindings[1].AssetIds[2] && Bindings[1].AssetIds[0] != CubeId);
    TestTrue(TEXT("Native reference resolves to the original asset"), Component->FindBoundStaticMesh(CubeId) == Cube);
    TestNull(TEXT("Arbitrary asset paths cannot be resolved"), Component->FindBoundStaticMesh(Cube->GetPathName()));
    TestTrue(TEXT("Preview inherits original material"),
        Component->ResolveSlotMaterial(FString::Printf(TEXT("UE_%s_0"), *CubeId)) == Cube->GetMaterial(0));
    const FBridgeAssetProxy* Proxy = Proxies.Find(CubeId);
    TestTrue(TEXT("Proxy includes UVs and triangle slot mapping"), Proxy && !Proxy->Positions.IsEmpty()
        && Proxy->UV0.Num() == Proxy->Positions.Num() && Proxy->TriangleSlots.Num() * 3 == Proxy->Indices.Num());

    const FString PreviousKey = Key;
    Component->GeometryBindings[1].StaticMeshCollection.Swap(0, 1);
    TestTrue(TEXT("Reordering the collection changes the cache key"), Capture() && PreviousKey != Key);
    Component->GeometryBindings[0].StaticMeshAsset = nullptr;
    Component->GeometryBindings[1].StaticMeshCollection.Reset();
    TestNull(TEXT("Removed assets cannot be resolved"), Component->FindBoundStaticMesh(CubeId));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FGeometryNodesBridgeGeometryOutputTest,
    "GeometryNodesBridge.Editor.GeometryOutput.PartialReplies",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGeometryNodesBridgeGeometryOutputTest::RunTest(const FString& Parameters)
{
    (void)Parameters;
    FBridgeGeometryOutput Preview;
    Preview.Name = TEXT("Tiles");
    Preview.PreviewMesh.Emplace().Positions.Add(FVector(100, 0, 0));

    FBridgeGeometryOutput Hierarchy;
    Hierarchy.Name = Preview.Name;
    Hierarchy.Meshes.AddDefaulted_GetRef().PrototypeKey = TEXT("tile");
    Hierarchy.Instances.AddDefaulted_GetRef().PrototypeIndex = 0;
    Hierarchy.TrueInstanceCount = 1;

    FBridgeGeometryOutput Cached;
    Cached.UpdateGeometry(Hierarchy);
    TestTrue(TEXT("Bake can arrive first"), Cached.HasInstances());
    TestFalse(TEXT("A bake alone cannot satisfy a preview request"), Cached.PreviewMesh.IsSet());
    Cached.UpdatePreview(Preview);
    TestTrue(TEXT("Preview preserves existing instances"), Cached.HasInstances());

    Cached = FBridgeGeometryOutput();
    Cached.UpdatePreview(Preview);
    TestFalse(TEXT("Preview alone cannot satisfy a hierarchy request"), Cached.HasInstances());
    Cached.UpdateGeometry(Hierarchy);
    TestTrue(TEXT("Bake preserves the preview"), Cached.PreviewMesh.IsSet()
        && Cached.PreviewMesh.GetValue().Positions.Num() == 1);

    Preview.Name = TEXT("Different");
    Cached.UpdatePreview(Preview);
    TestFalse(TEXT("Different outputs cannot share instances"), Cached.HasInstances());
    Cached.UpdateGeometry(Hierarchy);
    TestFalse(TEXT("Different outputs cannot share a preview"), Cached.PreviewMesh.IsSet());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FGeometryNodesBridgeEnumPropertyBagAutomationTest,
    "GeometryNodesBridge.Editor.Component.EnumPropertyBagPreservesValues",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGeometryNodesBridgeEnumPropertyBagAutomationTest::RunTest(const FString& Parameters)
{
    (void)Parameters;

    TStrongObjectPtr<UGeometryNodesBridgeComponent> Component(NewObject<UGeometryNodesBridgeComponent>(GetTransientPackage()));
    if (!TestNotNull(TEXT("Created transient bridge component"), Component.Get()))
    {
        return false;
    }

    Component->InputSchema = {MakeEnumSchema(TEXT("Low"), TEXT("Medium"), TEXT("High"))};
    FGeometryNodesBridgeComponentTestAccess::RebuildInputValues(Component.Get(), false);

    const FName BagPropertyName = FInstancedPropertyBag::SanitizePropertyName(FName(EnumInputId));
    const FPropertyBagPropertyDesc* InitialDescriptor = Component->InputValues.FindPropertyDescByName(BagPropertyName);
    if (!TestNotNull(TEXT("Enum property descriptor was created"), InitialDescriptor))
    {
        return false;
    }

    TestEqual(TEXT("Enum schema exposes an enum property"), InitialDescriptor->ValueType, EPropertyBagPropertyType::Enum);

    const UUserDefinedEnum* InitialRuntimeEnum = Cast<UUserDefinedEnum>(InitialDescriptor->ValueTypeObject);
    if (!TestNotNull(TEXT("Runtime enum was created for enum input"), InitialRuntimeEnum))
    {
        return false;
    }

    const auto StoreResult = Component->InputValues.SetValueEnum(BagPropertyName, 3, InitialRuntimeEnum);
    if (!TestEqual(TEXT("Stored an enum selection in the property bag"), StoreResult, EPropertyBagResult::Success))
    {
        return false;
    }

    Component->InputSchema = {MakeEnumSchema(TEXT("Low Quality"), TEXT("Balanced"), TEXT("High Quality"))};
    FGeometryNodesBridgeComponentTestAccess::RebuildInputValues(Component.Get(), true);

    const FPropertyBagPropertyDesc* UpdatedDescriptor = Component->InputValues.FindPropertyDescByName(BagPropertyName);
    if (!TestNotNull(TEXT("Enum descriptor survives schema rebuild"), UpdatedDescriptor))
    {
        return false;
    }

    const UUserDefinedEnum* UpdatedRuntimeEnum = Cast<UUserDefinedEnum>(UpdatedDescriptor->ValueTypeObject);
    if (!TestNotNull(TEXT("Updated schema still resolves to a runtime enum"), UpdatedRuntimeEnum))
    {
        return false;
    }

    TestTrue(TEXT("Enum schema changes regenerate the runtime enum definition"), UpdatedRuntimeEnum != InitialRuntimeEnum);

    const auto PreservedEnumValue = Component->InputValues.GetValueEnum(BagPropertyName, UpdatedRuntimeEnum);
    if (!TestTrue(TEXT("Enum selection remains readable after schema rebuild"), PreservedEnumValue.IsValid()))
    {
        return false;
    }

    TestEqual(TEXT("Enum selection is preserved across schema rebuild"), static_cast<int32>(PreservedEnumValue.GetValue()), 3);

    TSharedRef<FJsonObject> Payload = MakeShared<FJsonObject>();
    GeometryNodesBridge::AddInputValuesToPayload(Component->InputSchema, Component->InputValues, Payload);
    if (!TestTrue(TEXT("Enum payload includes a values object"), Payload->HasTypedField<EJson::Object>(TEXT("values"))))
    {
        return false;
    }

    const TSharedPtr<FJsonObject> ValuesObject = Payload->GetObjectField(TEXT("values"));
    TestEqual(TEXT("Serialized payload uses the preserved enum numeric value"), ValuesObject->GetNumberField(EnumInputId), 3.0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FGeometryNodesBridgeMaterialOverrideAutomationTest,
    "GeometryNodesBridge.Editor.Component.MaterialOverridesStayMappedToPreview",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGeometryNodesBridgeMaterialOverrideAutomationTest::RunTest(const FString& Parameters)
{
    (void)Parameters;

    UWorld* World = FAutomationEditorCommonUtils::CreateNewMap();
    if (!TestNotNull(TEXT("Created editor world"), World))
    {
        return false;
    }

    MarkWorldPackageClean(World);

    const FActorSpawnParameters SpawnParameters = MakeTransientSpawnParameters(World);
    AGeometryNodesBridgeActor* BridgeActor =
        World->SpawnActor<AGeometryNodesBridgeActor>(AGeometryNodesBridgeActor::StaticClass(), FTransform::Identity, SpawnParameters);
    if (!TestNotNull(TEXT("Spawned bridge actor"), BridgeActor))
    {
        return false;
    }

    UGeometryNodesBridgeComponent* BridgeComponent = BridgeActor->GetBridgeComponent();
    if (!TestNotNull(TEXT("Resolved bridge component"), BridgeComponent))
    {
        BridgeActor->Destroy();
        return false;
    }

    UProceduralMeshComponent* PreviewMeshComponent = FGeometryNodesBridgeComponentTestAccess::EnsurePreviewMeshComponent(BridgeComponent);
    if (!TestNotNull(TEXT("Preview mesh component was created"), PreviewMeshComponent))
    {
        BridgeActor->Destroy();
        return false;
    }

    const FPrimitiveSceneProxyDesc PreviewDesc(PreviewMeshComponent);
    TestFalse(TEXT("Game View does not filter the live preview as editor-only"), PreviewDesc.IsOwnerEditorOnly());
    TestTrue(TEXT("The live preview is visible in game mode"), PreviewDesc.IsVisible() && !PreviewDesc.IsHidden());
    TestFalse(TEXT("Client builds exclude the preview"), PreviewMeshComponent->NeedsLoadForClient());
    TestFalse(TEXT("Server builds exclude the preview"), PreviewMeshComponent->NeedsLoadForServer());

    UMaterialInterface* BaseMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
    UMaterialInstanceDynamic* SlotAMaterial = UMaterialInstanceDynamic::Create(BaseMaterial, GetTransientPackage());
    UMaterialInstanceDynamic* SlotBMaterial = UMaterialInstanceDynamic::Create(BaseMaterial, GetTransientPackage());
    UMaterialInstanceDynamic* LegacyMaterial = UMaterialInstanceDynamic::Create(BaseMaterial, GetTransientPackage());
    if (!TestNotNull(TEXT("Created slot A material override"), SlotAMaterial)
        || !TestNotNull(TEXT("Created slot B material override"), SlotBMaterial)
        || !TestNotNull(TEXT("Created legacy material override"), LegacyMaterial))
    {
        BridgeActor->Destroy();
        return false;
    }

    FGeometryNodesBridgeMaterialOverride ExistingOverride;
    ExistingOverride.SlotId = SlotAId;
    ExistingOverride.SlotName = TEXT("Slot A");
    ExistingOverride.BlenderMaterialName = TEXT("Blender Slot A");
    ExistingOverride.Material = SlotAMaterial;

    FGeometryNodesBridgeMaterialOverride LegacyOverride;
    LegacyOverride.SlotId = LegacySlotId;
    LegacyOverride.SlotName = TEXT("Legacy");
    LegacyOverride.BlenderMaterialName = TEXT("Legacy");
    LegacyOverride.Material = LegacyMaterial;

    BridgeComponent->MaterialOverrides = {ExistingOverride, LegacyOverride};
    BridgeComponent->LastCookedMaterialSlots = {
        MakeMaterialSlot(SlotAId, TEXT("Slot A"), TEXT("Blender Slot A")),
        MakeMaterialSlot(SlotBId, TEXT("Slot B"), TEXT("Blender Slot B"))};

    FGeometryNodesBridgeComponentTestAccess::SyncMaterialOverridesFromCookedSlots(BridgeComponent);

    TestEqual(TEXT("Material overrides were rebuilt from the cooked slot list"), BridgeComponent->MaterialOverrides.Num(), 2);

    const FGeometryNodesBridgeMaterialOverride* SlotAOverride = FindOverrideBySlotId(BridgeComponent->MaterialOverrides, SlotAId);
    const FGeometryNodesBridgeMaterialOverride* SlotBOverride = FindOverrideBySlotId(BridgeComponent->MaterialOverrides, SlotBId);
    TestNotNull(TEXT("Slot A override is retained"), SlotAOverride);
    TestNotNull(TEXT("Slot B override is created"), SlotBOverride);
    TestTrue(TEXT("Slot A keeps its previous material assignment"), SlotAOverride != nullptr && SlotAOverride->Material == SlotAMaterial);
    TestTrue(TEXT("New slots start without a material assignment"), SlotBOverride != nullptr && SlotBOverride->Material == nullptr);
    TestTrue(TEXT("Legacy slots are removed during rebuild"), FindOverrideBySlotId(BridgeComponent->MaterialOverrides, LegacySlotId) == nullptr);

    for (FGeometryNodesBridgeMaterialOverride& Entry : BridgeComponent->MaterialOverrides)
    {
        if (Entry.SlotId == SlotBId)
        {
            Entry.Material = SlotBMaterial;
        }
    }

    FGeometryNodesBridgeComponentTestAccess::SetCookedMeshSections(
        BridgeComponent,
        {
            MakeSection(0, SlotAId, TEXT("Slot A")),
            MakeSection(1, SlotBId, TEXT("Slot B")),
        });
    FGeometryNodesBridgeComponentTestAccess::ApplyPreviewMaterials(BridgeComponent);

    TestTrue(TEXT("Preview section 0 maps to the slot A override"), PreviewMeshComponent->GetMaterial(0) == SlotAMaterial);
    TestTrue(TEXT("Preview section 1 maps to the slot B override"), PreviewMeshComponent->GetMaterial(1) == SlotBMaterial);

    BridgeComponent->LastCookedMaterialSlots = {
        MakeMaterialSlot(SlotBId, TEXT("Slot B"), TEXT("Blender Slot B")),
        MakeMaterialSlot(SlotAId, TEXT("Slot A"), TEXT("Blender Slot A"))};
    FGeometryNodesBridgeComponentTestAccess::SyncMaterialOverridesFromCookedSlots(BridgeComponent);

    SlotAOverride = FindOverrideBySlotId(BridgeComponent->MaterialOverrides, SlotAId);
    SlotBOverride = FindOverrideBySlotId(BridgeComponent->MaterialOverrides, SlotBId);
    TestTrue(TEXT("Slot A material survives output rebuilds"), SlotAOverride != nullptr && SlotAOverride->Material == SlotAMaterial);
    TestTrue(TEXT("Slot B material survives output rebuilds"), SlotBOverride != nullptr && SlotBOverride->Material == SlotBMaterial);

    BridgeActor->Destroy();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FGeometryNodesBridgeGeometryBindingAutomationTest,
    "GeometryNodesBridge.Editor.Component.GeometryBindingsNormalizeAndBuildPayloads",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGeometryNodesBridgeGeometryBindingAutomationTest::RunTest(const FString& Parameters)
{
    (void)Parameters;

    UWorld* World = FAutomationEditorCommonUtils::CreateNewMap();
    if (!TestNotNull(TEXT("Created editor world"), World))
    {
        return false;
    }

    MarkWorldPackageClean(World);

    const FActorSpawnParameters SpawnParameters = MakeTransientSpawnParameters(World);
    AGeometryNodesBridgeActor* BridgeActor = World->SpawnActor<AGeometryNodesBridgeActor>(
        AGeometryNodesBridgeActor::StaticClass(),
        FTransform(FRotator::ZeroRotator, FVector(10.0f, 0.0f, 0.0f)),
        SpawnParameters);
    if (!TestNotNull(TEXT("Spawned bridge actor"), BridgeActor))
    {
        return false;
    }

    UGeometryNodesBridgeComponent* BridgeComponent = BridgeActor->GetBridgeComponent();
    if (!TestNotNull(TEXT("Resolved bridge component"), BridgeComponent))
    {
        BridgeActor->Destroy();
        return false;
    }

    AStaticMeshActor* MeshActor = World->SpawnActor<AStaticMeshActor>(
        AStaticMeshActor::StaticClass(),
        FTransform(FRotator::ZeroRotator, FVector(110.0f, 25.0f, 0.0f)),
        SpawnParameters);
    if (!TestNotNull(TEXT("Spawned geometry source actor"), MeshActor))
    {
        BridgeActor->Destroy();
        return false;
    }

    UStaticMeshComponent* MeshComponent = MeshActor->GetStaticMeshComponent();
    if (!TestNotNull(TEXT("Resolved geometry source mesh component"), MeshComponent))
    {
        MeshActor->Destroy();
        BridgeActor->Destroy();
        return false;
    }

    UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    if (!TestNotNull(TEXT("Loaded engine cube mesh"), CubeMesh))
    {
        MeshActor->Destroy();
        BridgeActor->Destroy();
        return false;
    }

    MeshComponent->SetStaticMesh(CubeMesh);

    FGeometryNodesBridgeGeometryBinding MeshBinding;
    MeshBinding.InputId = MeshInputId;
    MeshBinding.SourceKind = EGeometryNodesBridgeGeometrySourceKind::StaticMeshComponent;
    MeshBinding.ComponentReference.OtherActor = MeshActor;

    FGeometryNodesBridgeGeometryBinding StaleBinding;
    StaleBinding.InputId = TEXT("stale_binding");
    StaleBinding.SourceKind = EGeometryNodesBridgeGeometrySourceKind::StaticMeshComponent;
    StaleBinding.ComponentReference.OtherActor = MeshActor;

    BridgeComponent->GeometryBindings = {MeshBinding, StaleBinding};
    BridgeComponent->GeometryInputDescriptors = {
        MakeGeometryDescriptor(MeshInputId, TEXT("Mesh Input"), {EGeometryNodesBridgeGeometrySourceKind::StaticMeshComponent}),
        MakeGeometryDescriptor(EmbeddedInputId, TEXT("Embedded Curve"), {EGeometryNodesBridgeGeometrySourceKind::EmbeddedSpline}),
    };

    FGeometryNodesBridgeComponentTestAccess::RebuildGeometryBindings(BridgeComponent, true);

    TestEqual(TEXT("Schema rebuild keeps one binding per active descriptor"), BridgeComponent->GeometryBindings.Num(), 2);

    const FGeometryNodesBridgeGeometryBinding* RebuiltMeshBinding = BridgeComponent->GeometryBindings.FindByPredicate(
        [](const FGeometryNodesBridgeGeometryBinding& Binding)
        {
            return Binding.InputId == MeshInputId;
        });
    const FGeometryNodesBridgeGeometryBinding* RebuiltEmbeddedBinding = BridgeComponent->GeometryBindings.FindByPredicate(
        [](const FGeometryNodesBridgeGeometryBinding& Binding)
        {
            return Binding.InputId == EmbeddedInputId;
        });

    if (!TestNotNull(TEXT("Mesh binding survived schema rebuild"), RebuiltMeshBinding)
        || !TestNotNull(TEXT("Embedded binding was synthesized during schema rebuild"), RebuiltEmbeddedBinding))
    {
        MeshActor->Destroy();
        BridgeActor->Destroy();
        return false;
    }

    TestTrue(TEXT("Mesh binding keeps its referenced actor across schema rebuild"), RebuiltMeshBinding->ComponentReference.OtherActor == MeshActor);
    TestEqual(
        TEXT("Embedded-only binding falls back to the embedded-spline default"),
        RebuiltEmbeddedBinding->SourceKind,
        EGeometryNodesBridgeGeometrySourceKind::EmbeddedSpline);
    TestTrue(
        TEXT("Embedded-only bindings clear component references"),
        RebuiltEmbeddedBinding->ComponentReference.OtherActor == nullptr && RebuiltEmbeddedBinding->ComponentReference.PathToComponent.IsEmpty());

    FGeometryNodesBridgeComponentTestAccess::NormalizeGeometryBindings(BridgeComponent);

    RebuiltMeshBinding = BridgeComponent->GeometryBindings.FindByPredicate(
        [](const FGeometryNodesBridgeGeometryBinding& Binding)
        {
            return Binding.InputId == MeshInputId;
        });
    if (!TestNotNull(TEXT("Mesh binding still exists after normalization"), RebuiltMeshBinding))
    {
        MeshActor->Destroy();
        BridgeActor->Destroy();
        return false;
    }

    TestTrue(
        TEXT("Normalization resolves the referenced mesh component path"),
        !RebuiltMeshBinding->ComponentReference.PathToComponent.IsEmpty());
    TestEqual(
        TEXT("Effective source kind resolves from the normalized component reference"),
        FGeometryNodesBridgeComponentTestAccess::GetEffectiveGeometryBindingSourceKind(BridgeComponent, MeshInputId),
        EGeometryNodesBridgeGeometrySourceKind::StaticMeshComponent);

    TArray<FBridgeGeometryBindingPayload> BindingPayloads;
    FString BindingPayloadHash;
    FString ErrorMessage;
    const bool bBuiltPayloads = FGeometryNodesBridgeComponentTestAccess::BuildGeometryBindingPayloads(
        BridgeComponent,
        BindingPayloads,
        BindingPayloadHash,
        ErrorMessage);

    if (!TestTrue(TEXT("Geometry bindings build a payload for referenced static meshes"), bBuiltPayloads))
    {
        AddError(ErrorMessage);
        MeshActor->Destroy();
        BridgeActor->Destroy();
        return false;
    }

    TestEqual(TEXT("Only the mesh binding emits a payload"), BindingPayloads.Num(), 1);
    TestTrue(TEXT("Binding payload hash is populated"), !BindingPayloadHash.IsEmpty());
    if (!TestEqual(TEXT("Payload uses the mesh input id"), BindingPayloads[0].InputId, FString(MeshInputId)))
    {
        MeshActor->Destroy();
        BridgeActor->Destroy();
        return false;
    }

    TestEqual(
        TEXT("Payload source kind resolves to static mesh component"),
        BindingPayloads[0].SourceKind,
        EGeometryNodesBridgeGeometrySourceKind::StaticMeshComponent);
    TestTrue(TEXT("Payload captured mesh vertices"), BindingPayloads[0].MeshData.Positions.Num() > 0);
    TestTrue(TEXT("Payload captured mesh triangles"), BindingPayloads[0].MeshData.Triangles.Num() >= 3);
    TestTrue(
        TEXT("Payload stores the mesh transform relative to the bridge component"),
        BindingPayloads[0].MeshData.RelativeTransform.GetLocation().Equals(FVector(100.0f, 25.0f, 0.0f), 0.5f));

    MeshActor->Destroy();
    BridgeActor->Destroy();
    return true;
}

#endif
