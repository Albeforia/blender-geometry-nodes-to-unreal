#include "GeometryNodesBridgeComponent.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Materials/MaterialInterface.h"
#include "ProceduralMeshComponent.h"

void UGeometryNodesBridgeComponent::SyncMaterialOverridesFromCookedSlots()
{
    TMap<FString, TObjectPtr<UMaterialInterface>> ExistingOverrides;
    for (const FGeometryNodesBridgeMaterialOverride& Entry : MaterialOverrides)
    {
        if (!Entry.SlotId.IsEmpty())
        {
            ExistingOverrides.Add(Entry.SlotId, Entry.Material);
        }
    }

    TArray<FGeometryNodesBridgeMaterialOverride> UpdatedOverrides;
    UpdatedOverrides.Reserve(LastCookedMaterialSlots.Num());
    for (const FBridgeMaterialSlotDescriptor& Slot : LastCookedMaterialSlots)
    {
        FGeometryNodesBridgeMaterialOverride OverrideEntry;
        OverrideEntry.SlotId = Slot.SlotId;
        OverrideEntry.SlotName = Slot.SlotName;
        OverrideEntry.BlenderMaterialName = Slot.BlenderMaterialName;
        if (const TObjectPtr<UMaterialInterface>* ExistingMaterial = ExistingOverrides.Find(Slot.SlotId))
        {
            OverrideEntry.Material = *ExistingMaterial;
        }

        UpdatedOverrides.Add(MoveTemp(OverrideEntry));
    }

    // Keep existing bake assignments when a mixed preview no longer lists
    // the native slots. ISMs use the static mesh's own materials.
    for (const FGeometryNodesBridgeMaterialOverride& Entry : MaterialOverrides)
    {
        FString AssetId, SlotIndex;
        if (Entry.Material && Entry.SlotId.StartsWith(TEXT("UE_"))
            && Entry.SlotId.Mid(3).Split(TEXT("_"), &AssetId, &SlotIndex)
            && NativePreviewComponents.Contains(AssetId)
            && !UpdatedOverrides.ContainsByPredicate([&Entry](const auto& Item) { return Item.SlotId == Entry.SlotId; }))
        {
            UpdatedOverrides.Add(Entry);
        }
    }

    MaterialOverrides = MoveTemp(UpdatedOverrides);
}

void UGeometryNodesBridgeComponent::SetShowingBakedOutput(const bool bInShowingBakedOutput)
{
    // Only the preview components belong to the bridge. Designers control the baked actor.
    bShowingBakedOutput = bInShowingBakedOutput;
    UpdatePreviewVisibility();
}

void UGeometryNodesBridgeComponent::UpdatePreviewVisibility()
{
    const bool bHide = bHidePreviewAfterBake && bShowingBakedOutput && BakedActor.IsValid();
    const auto UpdateVisibility = [bHide](USceneComponent* Preview)
    {
        if (IsValid(Preview))
        {
            Preview->SetVisibility(!bHide);
            Preview->SetHiddenInGame(bHide);
        }
    };
    UpdateVisibility(PreviewMeshComponent);
    for (const auto& Pair : NativePreviewComponents)
    {
        UpdateVisibility(Pair.Value);
    }
}

void UGeometryNodesBridgeComponent::ApplyPreviewMaterials()
{
    if (!IsValid(PreviewMeshComponent))
    {
        return;
    }

    for (const FBridgeMeshSectionDescriptor& Section : LastCookedMesh.Sections)
    {
        PreviewMeshComponent->SetMaterial(Section.SectionIndex, ResolveSlotMaterial(Section.SlotId));
    }
}

UMaterialInterface* UGeometryNodesBridgeComponent::ResolveSlotMaterial(const FString& SlotId) const
{
    if (UMaterialInterface* Override = FindOverrideMaterialBySlotId(SlotId))
    {
        return Override;
    }

    FString AssetId;
    FString SlotIndex;
    if (SlotId.StartsWith(TEXT("UE_")) && SlotId.Mid(3).Split(TEXT("_"), &AssetId, &SlotIndex))
    {
        int32 Index;
        UStaticMesh* Mesh = FindBoundStaticMesh(AssetId);
        if (Mesh && LexTryParseString(Index, *SlotIndex) && Mesh->GetStaticMaterials().IsValidIndex(Index))
        {
            return Mesh->GetMaterial(Index);
        }
    }
    return nullptr;
}

UMaterialInterface* UGeometryNodesBridgeComponent::FindOverrideMaterialBySlotId(const FString& SlotId) const
{
    for (const FGeometryNodesBridgeMaterialOverride& Entry : MaterialOverrides)
    {
        if (Entry.SlotId == SlotId)
        {
            return Entry.Material;
        }
    }

    return nullptr;
}

bool UGeometryNodesBridgeComponent::HasCookedMesh() const
{
    return bHasValidCookedMesh;
}

bool UGeometryNodesBridgeComponent::HasBakedOutput() const
{
    return BakedActor.IsValid() || !BakedStaticMesh.IsNull() || !BakedPrototypeMeshes.IsEmpty();
}
