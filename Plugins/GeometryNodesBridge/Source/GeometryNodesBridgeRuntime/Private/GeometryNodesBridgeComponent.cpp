#include "GeometryNodesBridgeComponent.h"

#include "GeometryNodesBridgeActor.h"
#include "GeometryNodesBridgeRuntimeModule.h"
#include "GeometryNodesBridgeSessionManager.h"
#include "GeometryNodesBridgeSource.h"
#include "GeometryNodesBridgeMessages.h"
#include "GeometryNodesBridgeMoveProbeComponent.h"
#include "Components/SplineComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/UserDefinedEnum.h"
#include "Engine/Engine.h"
#include "Engine/EngineTypes.h"
#include "GameFramework/Actor.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "Containers/StringConv.h"
#include "Modules/ModuleManager.h"
#include "ProceduralMeshComponent.h"
#include "StaticMeshResources.h"
#include "UObject/Class.h"
#include "UObject/UObjectGlobals.h"

#ifndef GEOMETRY_NODES_BRIDGE_BUILD_VERSION
#define GEOMETRY_NODES_BRIDGE_BUILD_VERSION TEXT("Unknown build")
#endif

namespace
{
    ESplinePointType::Type ToSplinePointType(const EGeometryNodesBridgeSplinePointType Type)
    {
        switch (Type)
        {
        case EGeometryNodesBridgeSplinePointType::Linear:
            return ESplinePointType::Linear;
        case EGeometryNodesBridgeSplinePointType::Constant:
            return ESplinePointType::Constant;
        case EGeometryNodesBridgeSplinePointType::CurveClamped:
            return ESplinePointType::CurveClamped;
        case EGeometryNodesBridgeSplinePointType::CurveCustomTangent:
            return ESplinePointType::CurveCustomTangent;
        case EGeometryNodesBridgeSplinePointType::Curve:
        default:
            return ESplinePointType::Curve;
        }
    }

    EGeometryNodesBridgeSplinePointType ToBridgeSplinePointType(const ESplinePointType::Type Type)
    {
        switch (Type)
        {
        case ESplinePointType::Linear:
            return EGeometryNodesBridgeSplinePointType::Linear;
        case ESplinePointType::Constant:
            return EGeometryNodesBridgeSplinePointType::Constant;
        case ESplinePointType::CurveClamped:
            return EGeometryNodesBridgeSplinePointType::CurveClamped;
        case ESplinePointType::CurveCustomTangent:
            return EGeometryNodesBridgeSplinePointType::CurveCustomTangent;
        case ESplinePointType::Curve:
        default:
            return EGeometryNodesBridgeSplinePointType::Curve;
        }
    }

    FString MakeCurveOwnerHash(const FBridgeCurveOwnerData& CurveOwnerData)
    {
        FString SerializedCurve;
        if (!GeometryNodesBridge::SerializeCurveOwnerData(CurveOwnerData, SerializedCurve))
        {
            return FString();
        }

        return FMD5::HashAnsiString(*SerializedCurve);
    }

    FString GetBridgeAssetId(const UStaticMesh& Mesh)
    {
        FString Identity = Mesh.GetPathName();
#if WITH_EDITORONLY_DATA
        if (const FStaticMeshRenderData* Data = Mesh.GetRenderData())
        {
            Identity += TEXT("|") + Data->DerivedDataKey;
        }
#endif
        // Hash the full Unicode identity, including the render revision for cache invalidation.
        const FTCHARToUTF8 Bytes(*Identity);
        return FMD5::HashBytes(reinterpret_cast<const uint8*>(Bytes.Get()), Bytes.Length());
    }

    bool CaptureAssetProxy(const UStaticMesh& Mesh, FBridgeAssetProxy& Proxy)
    {
        const FStaticMeshRenderData* Data = Mesh.GetRenderData();
        if (!Data || Data->LODResources.IsEmpty())
        {
            return false;
        }
        const FStaticMeshLODResources& LOD = Data->LODResources[0];
        const auto& Positions = LOD.VertexBuffers.PositionVertexBuffer;
        const auto& Vertices = LOD.VertexBuffers.StaticMeshVertexBuffer;
        const uint32 Count = Positions.GetNumVertices();
        const FIndexArrayView Indices = LOD.IndexBuffer.GetArrayView();
        if (!Count || !Positions.GetVertexData() || Indices.Num() < 3 || Indices.Num() % 3 != 0
            || (Vertices.GetNumTexCoords() && (!Vertices.GetTexCoordData() || Vertices.GetNumVertices() != Count)))
        {
            return false;
        }

        Proxy.Positions.Reserve(Count);
        Proxy.UV0.Reserve(Count);
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            Proxy.Positions.Add(Positions.VertexPosition(Index));
            Proxy.UV0.Add(Vertices.GetNumTexCoords() ? Vertices.GetVertexUV(Index, 0) : FVector2f::ZeroVector);
        }
        Proxy.Indices.Reserve(Indices.Num());
        for (int32 Index = 0; Index < Indices.Num(); ++Index)
        {
            Proxy.Indices.Add(Indices[Index]);
        }
        for (const FStaticMaterial& Material : Mesh.GetStaticMaterials())
        {
            Proxy.SlotNames.Add(Material.MaterialSlotName.ToString());
        }
        if (Proxy.SlotNames.IsEmpty())
        {
            Proxy.SlotNames.Add(TEXT("Default"));
        }
        Proxy.TriangleSlots.Init(0, Indices.Num() / 3);
        for (const FStaticMeshSection& Section : LOD.Sections)
        {
            if (!Proxy.SlotNames.IsValidIndex(Section.MaterialIndex)
                || Section.FirstIndex / 3 + Section.NumTriangles > static_cast<uint32>(Proxy.TriangleSlots.Num()))
            {
                return false;
            }
            for (uint32 Face = 0; Face < Section.NumTriangles; ++Face)
            {
                Proxy.TriangleSlots[Section.FirstIndex / 3 + Face] = Section.MaterialIndex;
            }
        }
        return true;
    }

    bool IsGeometrySourceKindAllowed(
        const FBridgeGeometryInputDescriptor& Descriptor,
        const EGeometryNodesBridgeGeometrySourceKind SourceKind)
    {
        return Descriptor.AllowedSourceKinds.Contains(SourceKind);
    }

    bool SupportsComponentReferenceBinding(const FBridgeGeometryInputDescriptor& Descriptor)
    {
        return Descriptor.AllowedSourceKinds.Contains(EGeometryNodesBridgeGeometrySourceKind::StaticMeshComponent)
            || Descriptor.AllowedSourceKinds.Contains(EGeometryNodesBridgeGeometrySourceKind::SplineComponent);
    }

    template <typename ComponentType>
    ComponentType* FindFirstComponentOnActor(AActor* Actor)
    {
        if (Actor == nullptr)
        {
            return nullptr;
        }

        if (ComponentType* RootComponent = Cast<ComponentType>(Actor->GetRootComponent()))
        {
            return RootComponent;
        }

        TInlineComponentArray<ComponentType*> MatchingComponents(Actor);
        for (ComponentType* MatchingComponent : MatchingComponents)
        {
            if (MatchingComponent != nullptr)
            {
                return MatchingComponent;
            }
        }

        return nullptr;
    }

    template <typename ComponentType>
    ComponentType* ResolveReferencedComponent(AActor* OwningActor, const FComponentReference& Reference)
    {
        AActor* SearchActor = Reference.OtherActor.Get();
        if (SearchActor == nullptr)
        {
            return nullptr;
        }

        if (ComponentType* DirectComponent = Cast<ComponentType>(Reference.GetComponent(OwningActor)))
        {
            return DirectComponent;
        }

        return FindFirstComponentOnActor<ComponentType>(SearchActor);
    }

    USceneComponent* ResolveReferencedSceneComponentForDescriptor(
        AActor* OwningActor,
        const FComponentReference& Reference,
        const FBridgeGeometryInputDescriptor& Descriptor)
    {
        if (Descriptor.AllowedSourceKinds.Contains(EGeometryNodesBridgeGeometrySourceKind::SplineComponent))
        {
            if (USplineComponent* SplineComponent = ResolveReferencedComponent<USplineComponent>(OwningActor, Reference))
            {
                return SplineComponent;
            }
        }

        if (Descriptor.AllowedSourceKinds.Contains(EGeometryNodesBridgeGeometrySourceKind::StaticMeshComponent))
        {
            if (UStaticMeshComponent* StaticMeshComponent = ResolveReferencedComponent<UStaticMeshComponent>(OwningActor, Reference))
            {
                return StaticMeshComponent;
            }
        }

        return nullptr;
    }

    void NormalizeComponentReferenceForDescriptor(
        FComponentReference& Reference,
        AActor* OwningActor,
        const FBridgeGeometryInputDescriptor& Descriptor)
    {
        Reference.ComponentProperty = NAME_None;

        if (!Reference.OtherActor.IsValid())
        {
            Reference.PathToComponent.Reset();
            return;
        }

        if (USceneComponent* SceneComponent = ResolveReferencedSceneComponentForDescriptor(OwningActor, Reference, Descriptor))
        {
            Reference.PathToComponent = SceneComponent->GetPathName(Reference.OtherActor.Get());
            return;
        }

        Reference.PathToComponent.Reset();
    }

    FString DescribeSceneComponentForLog(const USceneComponent* SceneComponent)
    {
        if (SceneComponent == nullptr)
        {
            return TEXT("None");
        }

        const FTransform Transform = SceneComponent->GetComponentTransform();
        return FString::Printf(
            TEXT("%s owner=%s loc=%s rot=%s scale=%s mobility=%d"),
            *GetPathNameSafe(SceneComponent),
            *GetPathNameSafe(SceneComponent->GetOwner()),
            *Transform.GetLocation().ToCompactString(),
            *Transform.Rotator().ToCompactString(),
            *Transform.GetScale3D().ToCompactString(),
            static_cast<int32>(SceneComponent->Mobility));
    }
}

UGeometryNodesBridgeComponent::UGeometryNodesBridgeComponent()
{
    PrimaryComponentTick.bCanEverTick = false;
    bTickInEditor = false;
    BridgeBuildVersion = GEOMETRY_NODES_BRIDGE_BUILD_VERSION;
}

void UGeometryNodesBridgeComponent::AssignSourceFromActorFactory(UGeometryNodesBridgeSource* InSource)
{
    const bool bPreviousSuppressPostEditNotifications = bSuppressPostEditNotifications;
    bSuppressPostEditNotifications = true;
    Source = InSource;
    bSuppressPostEditNotifications = bPreviousSuppressPostEditNotifications;
}

void UGeometryNodesBridgeComponent::SetAutomationRequestContext(
    const FString& InRunLabel,
    const FString& InScenarioId,
    const int32 InIterationIndex,
    const FString& InActionKind,
    const bool bInBypassCookCache,
    const bool bInUseAutomationScratchBakeRoot)
{
    AutomationRunLabel = InRunLabel;
    AutomationScenarioId = InScenarioId;
    AutomationIterationIndex = InIterationIndex;
    AutomationActionKind = InActionKind;
    bAutomationBypassCookCache = bInBypassCookCache;
    bUseAutomationScratchBakeRoot = bInUseAutomationScratchBakeRoot;
}

void UGeometryNodesBridgeComponent::ClearAutomationRequestContext()
{
    AutomationRunLabel.Reset();
    AutomationScenarioId.Reset();
    AutomationActionKind.Reset();
    AutomationIterationIndex = INDEX_NONE;
    bAutomationBypassCookCache = false;
    bUseAutomationScratchBakeRoot = false;
}

bool UGeometryNodesBridgeComponent::HasAutomationTimingContext() const
{
    return !AutomationRunLabel.IsEmpty()
        && !AutomationScenarioId.IsEmpty()
        && !AutomationActionKind.IsEmpty()
        && AutomationIterationIndex >= 0;
}

bool UGeometryNodesBridgeComponent::ShouldBypassCookCacheForAutomation() const
{
    return bAutomationBypassCookCache;
}

bool UGeometryNodesBridgeComponent::ShouldUseAutomationScratchBakeRoot() const
{
    return bUseAutomationScratchBakeRoot;
}

void UGeometryNodesBridgeComponent::OnRegister()
{
    Super::OnRegister();

    // An actor can already own the saved procedural preview after reload. Recover
    // its transient pointer so a native-only cook also clears old mesh sections.
    if (!IsValid(PreviewMeshComponent) && GetOwner())
    {
        PreviewMeshComponent = FindObject<UProceduralMeshComponent>(GetOwner(), TEXT("GeometryNodesBridgePreviewMesh"));
    }

    RefreshComponentHandle();
    BindSplineComponentDelegates();

    if (FModuleManager::Get().IsModuleLoaded(TEXT("GeometryNodesBridgeRuntime")))
    {
        ConnectionState = FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().GetConnectionState();
    }

    UpdatePreviewVisibility();
}

void UGeometryNodesBridgeComponent::RefreshInputSchema()
{
    FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().RefreshComponentSchema(this, true);
}

void UGeometryNodesBridgeComponent::RequestCook()
{
    SetShowingBakedOutput(false);
    FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().RequestCook(this);
}

void UGeometryNodesBridgeComponent::BakeToStaticMesh()
{
    if (!GIsEditor)
    {
        SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Baking is only supported in the Unreal Editor."));
        return;
    }

    if (BakeOutputMode == EGeometryNodesBridgeBakeOutputMode::InstancedHierarchy)
    {
        bPendingInstancedBake = true;
        SetShowingBakedOutput(false);
        FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().RequestInstanceBake(this);
        return;
    }

    if (!HasCookedMesh())
    {
        bPendingBakeAfterCook = true;
        SetBridgeStatus(EGeometryNodesBridgeComponentStatus::CookQueued, TEXT("No cooked mesh is available yet. Requesting a cook before baking."));
        RequestCook();
        return;
    }

    if (FGeometryNodesBridgeRuntimeModule::Get().ExecuteBakeBridgeComponent(this))
    {
        bPendingBakeAfterCook = false;
        return;
    }

    if (ComponentStatus != EGeometryNodesBridgeComponentStatus::Error)
    {
        SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to bake the bridge output to a static mesh."));
    }
}

void UGeometryNodesBridgeComponent::SelectBakedOutput()
{
    if (!GIsEditor)
    {
        SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Selecting baked outputs is only supported in the Unreal Editor."));
        return;
    }

    if (!FGeometryNodesBridgeRuntimeModule::Get().ExecuteSelectBakedOutput(this))
    {
        SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("There is no baked bridge output to select."));
    }
}

void UGeometryNodesBridgeComponent::DeleteBakedOutput()
{
    if (!GIsEditor)
    {
        SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Deleting baked outputs is only supported in the Unreal Editor."));
        return;
    }

    if (!FGeometryNodesBridgeRuntimeModule::Get().ExecuteDeleteBakedOutput(this))
    {
        SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("There is no baked bridge output to delete."));
    }
}

TArray<FString> UGeometryNodesBridgeComponent::GetAvailableTargetOptions() const
{
    TArray<FString> Options;
    Options.Reserve(AvailableTargets.Num() + (TargetId.IsEmpty() ? 0 : 1));

    for (const FBridgeTargetDescriptor& Target : AvailableTargets)
    {
        Options.Add(Target.TargetId);
    }

    if (!TargetId.IsEmpty() && !Options.Contains(TargetId))
    {
        Options.Add(TargetId);
    }

    return Options;
}

const FBridgeGeometryInputDescriptor* UGeometryNodesBridgeComponent::FindGeometryInputDescriptor(const FString& InInputId) const
{
    return GeometryInputDescriptors.FindByPredicate([&InInputId](const FBridgeGeometryInputDescriptor& Descriptor)
    {
        return Descriptor.InputId == InInputId;
    });
}

EGeometryNodesBridgeGeometrySourceKind UGeometryNodesBridgeComponent::GetDefaultGeometryBindingSourceKind(
    const FBridgeGeometryInputDescriptor& Descriptor) const
{
    for (const auto Kind : { EGeometryNodesBridgeGeometrySourceKind::StaticMeshAsset,
        EGeometryNodesBridgeGeometrySourceKind::StaticMeshCollection })
    {
        if (Descriptor.AllowedSourceKinds.Contains(Kind))
        {
            return Kind;
        }
    }
    if (Descriptor.AllowedSourceKinds.Contains(EGeometryNodesBridgeGeometrySourceKind::EmbeddedSpline))
    {
        return EGeometryNodesBridgeGeometrySourceKind::EmbeddedSpline;
    }

    return EGeometryNodesBridgeGeometrySourceKind::None;
}

EGeometryNodesBridgeGeometrySourceKind UGeometryNodesBridgeComponent::GetEffectiveGeometryBindingSourceKind(const FString& InputId) const
{
    const FBridgeGeometryInputDescriptor* Descriptor = FindGeometryInputDescriptor(InputId);
    if (Descriptor == nullptr)
    {
        return EGeometryNodesBridgeGeometrySourceKind::None;
    }

    if (Descriptor->AllowedSourceKinds.Contains(EGeometryNodesBridgeGeometrySourceKind::StaticMeshComponent)
        && ResolveBoundStaticMeshComponent(InputId) != nullptr)
    {
        return EGeometryNodesBridgeGeometrySourceKind::StaticMeshComponent;
    }

    if (Descriptor->AllowedSourceKinds.Contains(EGeometryNodesBridgeGeometrySourceKind::SplineComponent)
        && ResolveBoundSplineComponent(InputId) != nullptr)
    {
        return EGeometryNodesBridgeGeometrySourceKind::SplineComponent;
    }

    const FGeometryNodesBridgeGeometryBinding* ExistingBinding = GeometryBindings.FindByPredicate([&InputId](const FGeometryNodesBridgeGeometryBinding& Binding)
    {
        return Binding.InputId == InputId;
    });

    if (ExistingBinding != nullptr && IsGeometrySourceKindAllowed(*Descriptor, ExistingBinding->SourceKind))
    {
        return ExistingBinding->SourceKind;
    }

    return GetDefaultGeometryBindingSourceKind(*Descriptor);
}

void UGeometryNodesBridgeComponent::RebuildGeometryBindings(const bool bPreserveExistingValues)
{
    TMap<FString, FGeometryNodesBridgeGeometryBinding> ExistingBindings;
    for (const FGeometryNodesBridgeGeometryBinding& ExistingBinding : GeometryBindings)
    {
        // Keep matching asset selections even when rebuilding the schema from scratch.
        if (!ExistingBinding.InputId.IsEmpty() && (bPreserveExistingValues
            || ExistingBinding.StaticMeshAsset || !ExistingBinding.StaticMeshCollection.IsEmpty()))
        {
            ExistingBindings.Add(ExistingBinding.InputId, ExistingBinding);
        }
    }

    TArray<FGeometryNodesBridgeGeometryBinding> NewBindings;
    NewBindings.Reserve(GeometryInputDescriptors.Num());
    for (const FBridgeGeometryInputDescriptor& Descriptor : GeometryInputDescriptors)
    {
        FGeometryNodesBridgeGeometryBinding Binding;
        Binding.InputId = Descriptor.InputId;
        Binding.SourceKind = GetDefaultGeometryBindingSourceKind(Descriptor);

        if (const FGeometryNodesBridgeGeometryBinding* ExistingBinding = ExistingBindings.Find(Descriptor.InputId))
        {
            Binding = *ExistingBinding;
            Binding.InputId = Descriptor.InputId;
            if (!IsGeometrySourceKindAllowed(Descriptor, Binding.SourceKind))
            {
                Binding.SourceKind = GetDefaultGeometryBindingSourceKind(Descriptor);
            }
        }

        if (!SupportsComponentReferenceBinding(Descriptor))
        {
            Binding.ComponentReference = FComponentReference();
        }

        if (!IsGeometrySourceKindAllowed(Descriptor, EGeometryNodesBridgeGeometrySourceKind::StaticMeshAsset))
        {
            Binding.StaticMeshAsset = nullptr;
        }
        if (!IsGeometrySourceKindAllowed(Descriptor, EGeometryNodesBridgeGeometrySourceKind::StaticMeshCollection))
        {
            Binding.StaticMeshCollection.Reset();
        }
        NewBindings.Add(MoveTemp(Binding));
    }

    const bool bPreviousSuppressPostEditNotifications = bSuppressPostEditNotifications;
    bSuppressPostEditNotifications = true;
    GeometryBindings = MoveTemp(NewBindings);
    bSuppressPostEditNotifications = bPreviousSuppressPostEditNotifications;
}

void UGeometryNodesBridgeComponent::NormalizeGeometryBindings()
{
    AActor* OwnerActor = GetOwner();
    for (FGeometryNodesBridgeGeometryBinding& Binding : GeometryBindings)
    {
        const FBridgeGeometryInputDescriptor* Descriptor = FindGeometryInputDescriptor(Binding.InputId);
        if (Descriptor == nullptr)
        {
            Binding.SourceKind = EGeometryNodesBridgeGeometrySourceKind::None;
            Binding.ComponentReference = FComponentReference();
            continue;
        }

        if (!IsGeometrySourceKindAllowed(*Descriptor, Binding.SourceKind))
        {
            Binding.SourceKind = GetDefaultGeometryBindingSourceKind(*Descriptor);
        }

        if (!SupportsComponentReferenceBinding(*Descriptor))
        {
            Binding.ComponentReference = FComponentReference();
            continue;
        }

        NormalizeComponentReferenceForDescriptor(Binding.ComponentReference, OwnerActor, *Descriptor);
    }
}

void UGeometryNodesBridgeComponent::OnComponentDestroyed(const bool bDestroyingHierarchy)
{
    CancelPendingSplineCook();
    UnbindSplineComponentDelegates();
    if (FModuleManager::Get().IsModuleLoaded(TEXT("GeometryNodesBridgeRuntime")))
    {
        FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().ReleaseComponentState(this);
    }
    ResetBridgeData(false);
    Super::OnComponentDestroyed(bDestroyingHierarchy);
}

#if WITH_EDITOR
void UGeometryNodesBridgeComponent::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
    Super::PostEditChangeProperty(PropertyChangedEvent);

    if (bSuppressPostEditNotifications)
    {
        return;
    }

    const FName ChangedPropertyName = PropertyChangedEvent.GetMemberPropertyName();
    FGeometryNodesBridgeSessionManager& SessionManager = FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager();

    if (ChangedPropertyName == GET_MEMBER_NAME_CHECKED(UGeometryNodesBridgeComponent, Source))
    {
        SessionManager.NotifySourceChanged(this);
        return;
    }

    if (ChangedPropertyName == GET_MEMBER_NAME_CHECKED(UGeometryNodesBridgeComponent, TargetId))
    {
        SessionManager.NotifyTargetChanged(this);
        return;
    }

    if (ChangedPropertyName == GET_MEMBER_NAME_CHECKED(UGeometryNodesBridgeComponent, MaterialOverrides))
    {
        ApplyPreviewMaterials();
        return;
    }

    if (ChangedPropertyName == GET_MEMBER_NAME_CHECKED(UGeometryNodesBridgeComponent, GeometryBindings))
    {
        NormalizeGeometryBindings();
        // A failed or pending recook must not bake the previous asset selection.
        ClearCookedPreview();
        SetShowingBakedOutput(false);
        FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().ReleaseComponentState(this);
        ApplyCurveOwnerDescription(TargetCapabilities);
        if (ConnectionState == EGeometryNodesBridgeConnectionState::Connected)
        {
            SessionManager.RequestCook(this);
        }
        return;
    }

    if (ChangedPropertyName == GET_MEMBER_NAME_CHECKED(UGeometryNodesBridgeComponent, bHidePreviewAfterBake))
    {
        UpdatePreviewVisibility();
        return;
    }

    if (ChangedPropertyName == GET_MEMBER_NAME_CHECKED(UGeometryNodesBridgeComponent, InputValues)
        && ConnectionState == EGeometryNodesBridgeConnectionState::Connected)
    {
        SessionManager.RequestCook(this);
    }
}
#endif

void UGeometryNodesBridgeComponent::EnsurePreviewMeshComponent()
{
    if (IsValid(PreviewMeshComponent))
    {
        return;
    }

    AActor* Owner = GetOwner();
    if (Owner == nullptr)
    {
        return;
    }

    PreviewMeshComponent = NewObject<UProceduralMeshComponent>(Owner, TEXT("GeometryNodesBridgePreviewMesh"));
    Owner->AddInstanceComponent(PreviewMeshComponent);
    PreviewMeshComponent->SetupAttachment(this);
    PreviewMeshComponent->SetMobility(EComponentMobility::Movable);
    PreviewMeshComponent->SetCanEverAffectNavigation(false);
    PreviewMeshComponent->RegisterComponent();
    UpdatePreviewVisibility();
}

void UGeometryNodesBridgeComponent::RefreshComponentHandle()
{
    ComponentHandle = GetPathNameSafe(this);
}

void UGeometryNodesBridgeComponent::BindSplineComponentDelegates()
{
    RefreshObservedSplineComponents();
}

void UGeometryNodesBridgeComponent::UnbindSplineComponentDelegates()
{
    for (const TWeakObjectPtr<USplineComponent>& ObservedSplineComponent : ObservedSplineComponents)
    {
        if (USplineComponent* SplineComponent = ObservedSplineComponent.Get())
        {
            SplineComponent->GetOnSplineChanged().RemoveAll(this);
            SplineComponent->GetOnSplineUpdated().RemoveAll(this);
        }
    }

    ObservedSplineComponents.Reset();
}

void UGeometryNodesBridgeComponent::ResetObservedGeometryTracking()
{
    ReleaseObservedMoveProbes();
    ObservedGeometryComponents.Reset();
    ObservedGeometryDebugSummary = TEXT("No observed reference actors.");
    LastObservedGeometryEvent.Reset();
}

USplineComponent* UGeometryNodesBridgeComponent::GetBridgeSplineComponent() const
{
    if (const AGeometryNodesBridgeActor* BridgeActor = Cast<AGeometryNodesBridgeActor>(GetOwner()))
    {
        if (USplineComponent* BridgeSplineComponent = BridgeActor->GetBridgeSplineComponent())
        {
            return BridgeSplineComponent;
        }
    }

    if (AActor* Owner = GetOwner())
    {
        TInlineComponentArray<USplineComponent*> SplineComponents(Owner);
        for (USplineComponent* SplineComponent : SplineComponents)
        {
            if (SplineComponent != nullptr && SplineComponent->GetFName() == TEXT("BridgeSplineComponent"))
            {
                return SplineComponent;
            }
        }

        return Owner->FindComponentByClass<USplineComponent>();
    }

    return nullptr;
}

USplineComponent* UGeometryNodesBridgeComponent::EnsureBridgeSplineComponent()
{
    if (AGeometryNodesBridgeActor* BridgeActor = Cast<AGeometryNodesBridgeActor>(GetOwner()))
    {
        return BridgeActor->EnsureBridgeSplineComponent();
    }

    if (USplineComponent* ExistingSplineComponent = GetBridgeSplineComponent())
    {
        return ExistingSplineComponent;
    }

    AActor* Owner = GetOwner();
    if (Owner == nullptr)
    {
        return nullptr;
    }

    USplineComponent* SplineComponent = NewObject<USplineComponent>(Owner, TEXT("BridgeSplineComponent"), RF_Transactional);
    if (SplineComponent == nullptr)
    {
        return nullptr;
    }

    Owner->AddInstanceComponent(SplineComponent);
    SplineComponent->SetupAttachment(this);
    SplineComponent->SetMobility(EComponentMobility::Movable);
    SplineComponent->SetUsingAbsoluteLocation(false);
    SplineComponent->SetUsingAbsoluteRotation(false);
    SplineComponent->SetUsingAbsoluteScale(false);
    SplineComponent->ComponentTags.AddUnique(TEXT("GeometryNodesBridgeOwnedSpline"));
    SplineComponent->RegisterComponent();
    return SplineComponent;
}

void UGeometryNodesBridgeComponent::RemoveOwnedBridgeSplineComponent()
{
    UnbindSplineComponentDelegates();

    if (AGeometryNodesBridgeActor* BridgeActor = Cast<AGeometryNodesBridgeActor>(GetOwner()))
    {
        BridgeActor->RemoveBridgeSplineComponent();
        return;
    }

    AActor* Owner = GetOwner();
    if (Owner == nullptr)
    {
        return;
    }

    TInlineComponentArray<USplineComponent*> SplineComponents(Owner);
    for (USplineComponent* SplineComponent : SplineComponents)
    {
        if (SplineComponent == nullptr || !SplineComponent->ComponentTags.Contains(TEXT("GeometryNodesBridgeOwnedSpline")))
        {
            continue;
        }

        Owner->RemoveInstanceComponent(SplineComponent);
        SplineComponent->DestroyComponent();
        break;
    }
}

void UGeometryNodesBridgeComponent::HandleBridgeSplineChanged()
{
    if (bSuppressSplineNotifications || !TargetCapabilities.bSupportsCurveOwner)
    {
        return;
    }

    QueueCookFromSplineEdit();
}

USplineComponent* UGeometryNodesBridgeComponent::ResolveBoundSplineComponent(const FString& InputId) const
{
    const FGeometryNodesBridgeGeometryBinding* Binding = GeometryBindings.FindByPredicate([&InputId](const FGeometryNodesBridgeGeometryBinding& Entry)
    {
        return Entry.InputId == InputId;
    });

    if (Binding == nullptr)
    {
        return nullptr;
    }

    return ResolveReferencedComponent<USplineComponent>(GetOwner(), Binding->ComponentReference);
}

UStaticMeshComponent* UGeometryNodesBridgeComponent::ResolveBoundStaticMeshComponent(const FString& InputId) const
{
    const FGeometryNodesBridgeGeometryBinding* Binding = GeometryBindings.FindByPredicate([&InputId](const FGeometryNodesBridgeGeometryBinding& Entry)
    {
        return Entry.InputId == InputId;
    });

    if (Binding == nullptr)
    {
        return nullptr;
    }

    return ResolveReferencedComponent<UStaticMeshComponent>(GetOwner(), Binding->ComponentReference);
}

USplineComponent* UGeometryNodesBridgeComponent::GetActiveCurveSourceSplineComponent() const
{
    if (!TargetCapabilities.bSupportsCurveOwner)
    {
        return nullptr;
    }

    for (const FBridgeGeometryInputDescriptor& Descriptor : GeometryInputDescriptors)
    {
        if (!Descriptor.AllowedSourceKinds.Contains(EGeometryNodesBridgeGeometrySourceKind::EmbeddedSpline)
            && !Descriptor.AllowedSourceKinds.Contains(EGeometryNodesBridgeGeometrySourceKind::SplineComponent))
        {
            continue;
        }

        const EGeometryNodesBridgeGeometrySourceKind SourceKind = GetEffectiveGeometryBindingSourceKind(Descriptor.InputId);
        if (SourceKind == EGeometryNodesBridgeGeometrySourceKind::SplineComponent)
        {
            return ResolveBoundSplineComponent(Descriptor.InputId);
        }

        return GetBridgeSplineComponent();
    }

    return GetBridgeSplineComponent();
}

void UGeometryNodesBridgeComponent::RefreshObservedSplineComponents()
{
    const FString PreviousObservedGeometryDebugSummary = ObservedGeometryDebugSummary;

    UnbindSplineComponentDelegates();
    ResetObservedGeometryTracking();

    if (!TargetCapabilities.bSupportsCurveOwner)
    {
        // Static-mesh-backed owner geometry still needs transform tracking.
    }
    else if (USplineComponent* ActiveSplineComponent = GetActiveCurveSourceSplineComponent())
    {
        ActiveSplineComponent->GetOnSplineChanged().AddUObject(this, &UGeometryNodesBridgeComponent::HandleBridgeSplineChanged);
        ActiveSplineComponent->GetOnSplineUpdated().AddUObject(this, &UGeometryNodesBridgeComponent::HandleBridgeSplineChanged);
        ObservedSplineComponents.Add(ActiveSplineComponent);
    }

    auto AddObservedGeometryComponent = [this](USceneComponent* SceneComponent)
    {
        if (SceneComponent == nullptr)
        {
            return;
        }

        const bool bAlreadyObserved = ObservedGeometryComponents.ContainsByPredicate([SceneComponent](const TWeakObjectPtr<USceneComponent>& ObservedComponent)
        {
            return ObservedComponent.Get() == SceneComponent;
        });

        if (bAlreadyObserved)
        {
            return;
        }

        ObservedGeometryComponents.Add(SceneComponent);
        UE_LOG(
            LogGeometryNodesBridge,
            Verbose,
            TEXT("Observed reference component registered for bridge '%s': %s"),
            *GetPathNameSafe(this),
            *DescribeSceneComponentForLog(SceneComponent));

        if (UGeometryNodesBridgeMoveProbeComponent* MoveProbe = FindOrCreateObservedMoveProbe(SceneComponent))
        {
            MoveProbe->AddWatchingBridge(this);
            ObservedMoveProbes.Add(MoveProbe);
        }
        else
        {
            UE_LOG(
                LogGeometryNodesBridge,
                Warning,
                TEXT("Observed reference move probe could not be created for bridge '%s' component '%s'."),
                *GetPathNameSafe(this),
                *GetPathNameSafe(SceneComponent));
        }
    };

    for (const FGeometryNodesBridgeGeometryBinding& Binding : GeometryBindings)
    {
        const EGeometryNodesBridgeGeometrySourceKind SourceKind = GetEffectiveGeometryBindingSourceKind(Binding.InputId);
        if (SourceKind == EGeometryNodesBridgeGeometrySourceKind::StaticMeshComponent)
        {
            AddObservedGeometryComponent(ResolveBoundStaticMeshComponent(Binding.InputId));
        }
        else if (SourceKind == EGeometryNodesBridgeGeometrySourceKind::SplineComponent)
        {
            AddObservedGeometryComponent(ResolveBoundSplineComponent(Binding.InputId));
        }
    }

    ObservedGeometryDebugSummary = BuildObservedGeometryDebugSummary();
    if (!ObservedGeometryDebugSummary.Equals(PreviousObservedGeometryDebugSummary, ESearchCase::CaseSensitive))
    {
        if (ObservedGeometryComponents.IsEmpty())
        {
            UE_LOG(
                LogGeometryNodesBridge,
                Verbose,
                TEXT("Observed reference watch updated for '%s': %s"),
                *GetPathNameSafe(this),
                *ObservedGeometryDebugSummary);
        }
        else
        {
            UE_LOG(
                LogGeometryNodesBridge,
                Log,
                TEXT("Observed reference watch updated for '%s': %s"),
                *GetPathNameSafe(this),
                *ObservedGeometryDebugSummary);
        }
    }
}

UGeometryNodesBridgeMoveProbeComponent* UGeometryNodesBridgeComponent::FindOrCreateObservedMoveProbe(USceneComponent* SceneComponent)
{
    if (SceneComponent == nullptr)
    {
        return nullptr;
    }

    AActor* OwnerActor = SceneComponent->GetOwner();
    if (OwnerActor == nullptr)
    {
        return nullptr;
    }

    TInlineComponentArray<UGeometryNodesBridgeMoveProbeComponent*> ExistingProbes(OwnerActor);
    for (UGeometryNodesBridgeMoveProbeComponent* ExistingProbe : ExistingProbes)
    {
        if (ExistingProbe != nullptr && ExistingProbe->MatchesObservedComponent(SceneComponent))
        {
            ExistingProbe->InitializeForObservedComponent(SceneComponent);
            return ExistingProbe;
        }
    }

    UGeometryNodesBridgeMoveProbeComponent* MoveProbe = NewObject<UGeometryNodesBridgeMoveProbeComponent>(
        OwnerActor,
        MakeUniqueObjectName(OwnerActor, UGeometryNodesBridgeMoveProbeComponent::StaticClass(), TEXT("GeometryNodesBridgeMoveProbe")),
        RF_Transient);
    if (MoveProbe == nullptr)
    {
        return nullptr;
    }

    OwnerActor->AddOwnedComponent(MoveProbe);
    MoveProbe->SetupAttachment(SceneComponent);
    MoveProbe->SetRelativeTransform(FTransform::Identity);
    MoveProbe->RegisterComponent();
    MoveProbe->InitializeForObservedComponent(SceneComponent);

    UE_LOG(
        LogGeometryNodesBridge,
        Verbose,
        TEXT("Observed reference move probe attached for bridge '%s': probe=%s observed=%s"),
        *GetPathNameSafe(this),
        *GetPathNameSafe(MoveProbe),
        *GetPathNameSafe(SceneComponent));

    return MoveProbe;
}

void UGeometryNodesBridgeComponent::ReleaseObservedMoveProbes()
{
    for (const TWeakObjectPtr<UGeometryNodesBridgeMoveProbeComponent>& ObservedMoveProbe : ObservedMoveProbes)
    {
        UGeometryNodesBridgeMoveProbeComponent* MoveProbe = ObservedMoveProbe.Get();
        if (MoveProbe == nullptr)
        {
            continue;
        }

        MoveProbe->RemoveWatchingBridge(this);
        if (!MoveProbe->HasWatchingBridges())
        {
            UE_LOG(
                LogGeometryNodesBridge,
                Verbose,
                TEXT("Observed reference move probe destroyed after bridge '%s' released it: probe=%s"),
                *GetPathNameSafe(this),
                *GetPathNameSafe(MoveProbe));
            MoveProbe->DestroyComponent();
        }
    }

    ObservedMoveProbes.Reset();
}

void UGeometryNodesBridgeComponent::HandleObservedMoveProbeTransformUpdated(
    UGeometryNodesBridgeMoveProbeComponent* MoveProbeComponent,
    const FTransform& PreviousTransform,
    const FTransform& CurrentTransform,
    const ETeleportType Teleport)
{
    (void)PreviousTransform;
    (void)CurrentTransform;
    (void)Teleport;

    if (MoveProbeComponent == nullptr)
    {
        return;
    }

    USceneComponent* ObservedComponent = MoveProbeComponent->GetObservedComponent();
    if (ObservedComponent == nullptr)
    {
        return;
    }

    const bool bStillWatched = ObservedGeometryComponents.ContainsByPredicate([ObservedComponent](const TWeakObjectPtr<USceneComponent>& ObservedGeometryComponent)
    {
        return ObservedGeometryComponent.Get() == ObservedComponent;
    });
    if (!bStillWatched)
    {
        return;
    }

    LastObservedGeometryEvent = FString::Printf(
        TEXT("Move probe transform event: %s"),
        *GetPathNameSafe(ObservedComponent));
    UE_LOG(
        LogGeometryNodesBridge,
        Verbose,
        TEXT("Reference follow-cook move probe detected for '%s' on bridge '%s'."),
        *GetPathNameSafe(ObservedComponent),
        *GetPathNameSafe(this));
    QueueCookFromObservedGeometryChange(TEXT("Reference actor changed. Waiting to cook."));
}

void UGeometryNodesBridgeComponent::QueueCookFromObservedGeometryChange(const TCHAR* StatusMessage)
{
    const bool bWasAlreadyPending = PendingSplineCookTickerHandle.IsValid();
    CancelPendingSplineCook();

    if (Source == nullptr || TargetId.IsEmpty() || ConnectionState != EGeometryNodesBridgeConnectionState::Connected)
    {
        LastObservedGeometryEvent = FString::Printf(
            TEXT("%s Cook skipped because source/target/session is not ready."),
            StatusMessage);
        UE_LOG(
            LogGeometryNodesBridge,
            Log,
            TEXT("Reference follow-cook skipped for bridge '%s': source=%d targetEmpty=%d connection=%d."),
            *GetPathNameSafe(this),
            Source != nullptr ? 1 : 0,
            TargetId.IsEmpty() ? 1 : 0,
            static_cast<int32>(ConnectionState));
        return;
    }

    SetBridgeStatus(EGeometryNodesBridgeComponentStatus::CookQueued, StatusMessage);
    if (bWasAlreadyPending)
    {
        LastObservedGeometryEvent = FString::Printf(
            TEXT("%s Debounced recook refreshed for '%s'."),
            StatusMessage,
            *TargetId);
    }
    else
    {
        LastObservedGeometryEvent = FString::Printf(
            TEXT("%s Debounced recook queued for '%s'."),
            StatusMessage,
            *TargetId);
        UE_LOG(
            LogGeometryNodesBridge,
            Log,
            TEXT("Reference follow-cook queued for bridge '%s' target '%s'."),
            *GetPathNameSafe(this),
            *TargetId);
    }
    PendingSplineCookTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateWeakLambda(
            this,
            [this](const float)
            {
                PendingSplineCookTickerHandle.Reset();
                if (Source != nullptr && !TargetId.IsEmpty() && ConnectionState == EGeometryNodesBridgeConnectionState::Connected)
                {
                    UE_LOG(
                        LogGeometryNodesBridge,
                        Log,
                        TEXT("Reference follow-cook executing RequestCook for bridge '%s' target '%s'."),
                        *GetPathNameSafe(this),
                        *TargetId);
                    RequestCook();
                }
                return false;
            }),
        0.25f);
}

void UGeometryNodesBridgeComponent::QueueCookFromSplineEdit()
{
    QueueCookFromObservedGeometryChange(TEXT("Spline changed. Waiting to cook."));
}

void UGeometryNodesBridgeComponent::CancelPendingSplineCook()
{
    if (PendingSplineCookTickerHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(PendingSplineCookTickerHandle);
        PendingSplineCookTickerHandle.Reset();
    }
}

FString UGeometryNodesBridgeComponent::BuildObservedGeometryDebugSummary() const
{
    if (ObservedGeometryComponents.IsEmpty())
    {
        return TEXT("No observed reference actors.");
    }

    TArray<FString> WatchedEntries;
    WatchedEntries.Reserve(ObservedGeometryComponents.Num());
    for (const TWeakObjectPtr<USceneComponent>& ObservedGeometryComponent : ObservedGeometryComponents)
    {
        const USceneComponent* SceneComponent = ObservedGeometryComponent.Get();
        if (SceneComponent == nullptr)
        {
            continue;
        }

        const AActor* OwnerActor = SceneComponent->GetOwner();
        WatchedEntries.Add(FString::Printf(
            TEXT("%s -> %s"),
            *GetNameSafe(OwnerActor),
            *SceneComponent->GetName()));
    }

    if (WatchedEntries.IsEmpty())
    {
        return TEXT("Reference watch list contains only stale entries.");
    }

    return FString::Printf(
        TEXT("Watching %d reference component(s): %s"),
        WatchedEntries.Num(),
        *FString::Join(WatchedEntries, TEXT("; ")));
}

void UGeometryNodesBridgeComponent::ClearCookedPreview()
{
    if (IsValid(PreviewMeshComponent))
    {
        PreviewMeshComponent->ClearAllMeshSections();
    }
    UpdateNativePreview({});
    LastCookedMaterialSlots.Reset();
    LastCookedMesh.Reset();
    bHasValidCookedMesh = false;
}

bool UGeometryNodesBridgeComponent::UpdateNativePreview(const TMap<FString, TArray<FTransform>>& Placements)
{
    TMap<FString, UStaticMesh*> Assets;
    for (const auto& Group : Placements)
    {
        UStaticMesh* Mesh = FindBoundStaticMesh(Group.Key);
        if (!IsValid(Mesh))
        {
            return false;
        }
        Assets.Add(Group.Key, Mesh);
    }

    for (auto It = NativePreviewComponents.CreateIterator(); It; ++It)
    {
        if (!Placements.Contains(It.Key()))
        {
            if (IsValid(It.Value()))
            {
                It.Value()->DestroyComponent();
            }
            It.RemoveCurrent();
        }
    }

    for (const auto& Group : Placements)
    {
        TObjectPtr<UInstancedStaticMeshComponent>& ISM = NativePreviewComponents.FindOrAdd(Group.Key);
        if (!IsValid(ISM))
        {
            // Like the procedural preview, save this with its Bridge actor. The actor
            // itself is excluded from client and server packages.
            ISM = NewObject<UInstancedStaticMeshComponent>(GetOwner(), NAME_None, RF_Transactional);
            GetOwner()->AddInstanceComponent(ISM);
            ISM->SetupAttachment(this);
            ISM->SetMobility(EComponentMobility::Movable);
            ISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
            ISM->SetGenerateOverlapEvents(false);
            ISM->SetCanEverAffectNavigation(false);
        }
        ISM->ClearInstances();
        ISM->SetStaticMesh(Assets.FindChecked(Group.Key));
        ISM->AddInstances(Group.Value, /*bShouldReturnIndices=*/false, /*bWorldSpace=*/false, /*bUpdateNavigation=*/false);
        if (!ISM->IsRegistered())
        {
            ISM->RegisterComponent();
        }
    }
    return true;
}

void UGeometryNodesBridgeComponent::ApplyCookedPreview(const FBridgeGeometryOutput& Output)
{
    const bool bHasTriangles = Output.PreviewMesh.IsSet() && !Output.PreviewMesh->Triangles.IsEmpty();
    if (bHasTriangles)
    {
        EnsurePreviewMeshComponent();
    }
    if (!IsValid(GetOwner()) || (bHasTriangles && !IsValid(PreviewMeshComponent)))
    {
        bPendingBakeAfterCook = false;
        SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to create the preview components."));
        return;
    }

    const bool bUpdateNativeInstances = !NativePreviewComponents.IsEmpty() || !Output.NativePreview.IsEmpty();
    if (!UpdateNativePreview(Output.NativePreview))
    {
        ClearCookedPreview();
        bPendingBakeAfterCook = false;
        SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Preview mesh binding changed. Cook again."));
        return;
    }
    int32 NativeCount = 0;
    for (const auto& Group : Output.NativePreview)
    {
        NativeCount += Group.Value.Num();
    }
    if (IsValid(PreviewMeshComponent))
    {
        PreviewMeshComponent->ClearAllMeshSections();
    }
    if (bHasTriangles)
    {
        LastCookedMesh = Output.PreviewMesh.GetValue();
    }
    else
    {
        LastCookedMesh.Reset();
    }
    bHasValidCookedMesh = bHasTriangles || NativeCount > 0;
    LastCookedMaterialSlots = LastCookedMesh.MaterialSlots;

    if (LastCookedMesh.Sections.IsEmpty() && bHasTriangles)
    {
        FBridgeMaterialSlotDescriptor DefaultSlot;
        DefaultSlot.SlotId = TEXT("Default");
        DefaultSlot.SlotName = TEXT("Default");
        DefaultSlot.BlenderMaterialName = TEXT("Default");
        DefaultSlot.SectionIndex = 0;
        LastCookedMesh.MaterialSlots = { DefaultSlot };
        LastCookedMaterialSlots = LastCookedMesh.MaterialSlots;

        FBridgeMeshSectionDescriptor DefaultSection;
        DefaultSection.SectionIndex = 0;
        DefaultSection.FirstVertex = 0;
        DefaultSection.VertexCount = LastCookedMesh.Positions.Num();
        DefaultSection.FirstIndex = 0;
        DefaultSection.IndexCount = LastCookedMesh.Triangles.Num();
        DefaultSection.SlotId = DefaultSlot.SlotId;
        DefaultSection.SlotName = DefaultSlot.SlotName;
        DefaultSection.BlenderMaterialName = DefaultSlot.BlenderMaterialName;
        LastCookedMesh.Sections = { DefaultSection };
    }

    if (bHasTriangles)
    {
        SyncMaterialOverridesFromCookedSlots();
    }

    TArray<FColor> VertexColors;
    TArray<FProcMeshTangent> Tangents;
    for (const FBridgeMeshSectionDescriptor& Section : LastCookedMesh.Sections)
    {
        const bool bHasValidVertexRange =
            Section.FirstVertex >= 0 &&
            Section.VertexCount > 0 &&
            Section.FirstVertex + Section.VertexCount <= LastCookedMesh.Positions.Num() &&
            Section.FirstVertex + Section.VertexCount <= LastCookedMesh.Normals.Num() &&
            Section.FirstVertex + Section.VertexCount <= LastCookedMesh.UV0.Num();

        const bool bHasValidIndexRange =
            Section.FirstIndex >= 0 &&
            Section.IndexCount >= 3 &&
            Section.FirstIndex + Section.IndexCount <= LastCookedMesh.Triangles.Num();

        if (!bHasValidVertexRange || !bHasValidIndexRange)
        {
            continue;
        }

        TArray<FVector> SectionPositions;
        TArray<FVector> SectionNormals;
        TArray<FVector2D> SectionUv0;
        TArray<int32> SectionTriangles;
        SectionPositions.Reserve(Section.VertexCount);
        SectionNormals.Reserve(Section.VertexCount);
        SectionUv0.Reserve(Section.VertexCount);
        SectionTriangles.Reserve(Section.IndexCount);

        for (int32 VertexIndex = 0; VertexIndex < Section.VertexCount; ++VertexIndex)
        {
            const int32 SourceVertexIndex = Section.FirstVertex + VertexIndex;
            SectionPositions.Add(LastCookedMesh.Positions[SourceVertexIndex]);
            SectionNormals.Add(LastCookedMesh.Normals[SourceVertexIndex]);
            SectionUv0.Add(LastCookedMesh.UV0[SourceVertexIndex]);
        }

        for (int32 IndexOffset = 0; IndexOffset < Section.IndexCount; ++IndexOffset)
        {
            const int32 SourceTriangleIndex = LastCookedMesh.Triangles[Section.FirstIndex + IndexOffset];
            SectionTriangles.Add(SourceTriangleIndex - Section.FirstVertex);
        }

        PreviewMeshComponent->CreateMeshSection(
            Section.SectionIndex,
            SectionPositions,
            SectionTriangles,
            SectionNormals,
            SectionUv0,
            VertexColors,
            Tangents,
            false);
    }

    ApplyPreviewMaterials();
    SetShowingBakedOutput(false);

    if (bUpdateNativeInstances && !GetOwner()->bIsEditorPreviewActor && !GetOwner()->HasAnyFlags(RF_Transient))
    {
        GetOwner()->MarkPackageDirty();
    }
    SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Cooked,
        FString::Printf(TEXT("Preview updated. %d procedural triangles, %d native instances."),
            LastCookedMesh.Triangles.Num() / 3, NativeCount));
    if (bPendingBakeAfterCook)
    {
        bPendingBakeAfterCook = false;
        if (bHasValidCookedMesh)
        {
            BakeToStaticMesh();
        }
        else
        {
            SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("The output is empty. Nothing to bake."));
        }
    }
}

UStaticMesh* UGeometryNodesBridgeComponent::FindBoundStaticMesh(const FString& AssetId) const
{
    for (const FGeometryNodesBridgeGeometryBinding& Binding : GeometryBindings)
    {
        const auto Kind = GetEffectiveGeometryBindingSourceKind(Binding.InputId);
        if (Kind == EGeometryNodesBridgeGeometrySourceKind::StaticMeshAsset && Binding.StaticMeshAsset
            && GetBridgeAssetId(*Binding.StaticMeshAsset) == AssetId)
        {
            return Binding.StaticMeshAsset.Get();
        }
        if (Kind == EGeometryNodesBridgeGeometrySourceKind::StaticMeshCollection)
        {
            for (UStaticMesh* Mesh : Binding.StaticMeshCollection)
            {
                if (Mesh && GetBridgeAssetId(*Mesh) == AssetId)
                {
                    return Mesh;
                }
            }
        }
    }
    return nullptr;
}

bool UGeometryNodesBridgeComponent::BuildGeometryBindingPayloads(
    TArray<FBridgeGeometryBindingPayload>& OutBindingPayloads,
    FString& OutBindingPayloadHash,
    FString& OutErrorMessage,
    TMap<FString, FBridgeAssetProxy>* OutAssetProxies) const
{
    if (OutAssetProxies)
    {
        OutAssetProxies->Reset();
    }
    OutBindingPayloads.Reset();
    OutBindingPayloadHash.Reset();
    OutErrorMessage.Reset();

    for (const FGeometryNodesBridgeGeometryBinding& Binding : GeometryBindings)
    {
        const FBridgeGeometryInputDescriptor* Descriptor = FindGeometryInputDescriptor(Binding.InputId);
        if (Descriptor == nullptr)
        {
            continue;
        }

        const EGeometryNodesBridgeGeometrySourceKind SourceKind = GetEffectiveGeometryBindingSourceKind(Binding.InputId);
        if (SourceKind == EGeometryNodesBridgeGeometrySourceKind::None
            || SourceKind == EGeometryNodesBridgeGeometrySourceKind::EmbeddedSpline
            || SourceKind == EGeometryNodesBridgeGeometrySourceKind::SplineComponent)
        {
            continue;
        }

        if (SourceKind == EGeometryNodesBridgeGeometrySourceKind::StaticMeshAsset
            || SourceKind == EGeometryNodesBridgeGeometrySourceKind::StaticMeshCollection)
        {
            FBridgeGeometryBindingPayload Payload;
            Payload.InputId = Binding.InputId;
            Payload.SourceKind = SourceKind;
            const auto AddAsset = [&](UStaticMesh* Mesh)
            {
                if (!Mesh)
                {
                    return true; // Empty pickers keep the Blender default.
                }
                const FString AssetId = GetBridgeAssetId(*Mesh);
                if (OutAssetProxies && !OutAssetProxies->Contains(AssetId)
                    && !CaptureAssetProxy(*Mesh, OutAssetProxies->Add(AssetId)))
                {
                    OutErrorMessage = FString::Printf(TEXT("Cannot read LOD0 for '%s' on input '%s'."),
                        *Mesh->GetName(), *Descriptor->Label);
                    return false;
                }
                Payload.AssetIds.Add(AssetId);
                return true;
            };
            if (SourceKind == EGeometryNodesBridgeGeometrySourceKind::StaticMeshAsset)
            {
                if (!AddAsset(Binding.StaticMeshAsset.Get()))
                {
                    return false;
                }
            }
            else
            {
                for (UStaticMesh* Mesh : Binding.StaticMeshCollection)
                {
                    if (!AddAsset(Mesh))
                    {
                        return false;
                    }
                }
            }
            if (!Payload.AssetIds.IsEmpty())
            {
                OutBindingPayloads.Add(MoveTemp(Payload));
            }
            continue;
        }

        if (SourceKind != EGeometryNodesBridgeGeometrySourceKind::StaticMeshComponent)
        {
            continue;
        }

        UStaticMeshComponent* MeshComponent = ResolveBoundStaticMeshComponent(Binding.InputId);
        if (MeshComponent == nullptr)
        {
            OutErrorMessage = FString::Printf(
                TEXT("Geometry binding '%s' requires a valid StaticMeshComponent reference."),
                *Descriptor->Label);
            return false;
        }

        UStaticMesh* StaticMesh = MeshComponent->GetStaticMesh();
        if (StaticMesh == nullptr)
        {
            OutErrorMessage = FString::Printf(
                TEXT("Geometry binding '%s' references a StaticMeshComponent with no static mesh assigned."),
                *Descriptor->Label);
            return false;
        }

        const FStaticMeshRenderData* RenderData = StaticMesh->GetRenderData();
        if (RenderData == nullptr || RenderData->LODResources.IsEmpty())
        {
            OutErrorMessage = FString::Printf(
                TEXT("Geometry binding '%s' could not read render data from static mesh '%s'."),
                *Descriptor->Label,
                *StaticMesh->GetName());
            return false;
        }

        const FStaticMeshLODResources& LODResources = RenderData->LODResources[0];
        const uint32 VertexCount = LODResources.VertexBuffers.PositionVertexBuffer.GetNumVertices();
        const int32 IndexCount = LODResources.IndexBuffer.GetNumIndices();
        if (VertexCount <= 0 || IndexCount < 3)
        {
            OutErrorMessage = FString::Printf(
                TEXT("Geometry binding '%s' did not produce any triangles from static mesh '%s'."),
                *Descriptor->Label,
                *StaticMesh->GetName());
            return false;
        }

        FBridgeGeometryBindingPayload BindingPayload;
        BindingPayload.InputId = Binding.InputId;
        BindingPayload.SourceKind = SourceKind;
        BindingPayload.MeshData.Positions.Reserve(static_cast<int32>(VertexCount));
        for (uint32 VertexIndex = 0; VertexIndex < VertexCount; ++VertexIndex)
        {
            const FVector3f Position = LODResources.VertexBuffers.PositionVertexBuffer.VertexPosition(VertexIndex);
            BindingPayload.MeshData.Positions.Add(FVector(Position));
        }

        const FIndexArrayView IndexArray = LODResources.IndexBuffer.GetArrayView();
        BindingPayload.MeshData.Triangles.Reserve(IndexArray.Num());
        for (int32 TriangleIndexIndex = 0; TriangleIndexIndex < IndexArray.Num(); ++TriangleIndexIndex)
        {
            BindingPayload.MeshData.Triangles.Add(static_cast<int32>(IndexArray[TriangleIndexIndex]));
        }

        BindingPayload.MeshData.RelativeTransform = MeshComponent->GetComponentTransform().GetRelativeTransform(GetComponentTransform());
        OutBindingPayloads.Add(MoveTemp(BindingPayload));
    }

    if (OutBindingPayloads.IsEmpty())
    {
        return true;
    }

    FString SerializedBindingPayloads;
    if (!GeometryNodesBridge::SerializeGeometryBindingPayloads(OutBindingPayloads, SerializedBindingPayloads))
    {
        OutErrorMessage = TEXT("Failed to serialize geometry bindings for caching.");
        return false;
    }

    OutBindingPayloadHash = FMD5::HashAnsiString(*SerializedBindingPayloads);
    return true;
}

bool UGeometryNodesBridgeComponent::BuildCurveOwnerData(FBridgeCurveOwnerData& OutCurveData, FString& OutCurveHash) const
{
    OutCurveData = FBridgeCurveOwnerData();
    OutCurveHash.Reset();

    if (!TargetCapabilities.bSupportsCurveOwner)
    {
        return false;
    }

    const USplineComponent* SplineComponent = GetActiveCurveSourceSplineComponent();
    return BuildCurveOwnerDataFromSplineComponent(SplineComponent, OutCurveData, OutCurveHash);
}

bool UGeometryNodesBridgeComponent::BuildCurveOwnerDataFromSplineComponent(
    const USplineComponent* SplineComponent,
    FBridgeCurveOwnerData& OutCurveData,
    FString& OutCurveHash) const
{
    OutCurveData = FBridgeCurveOwnerData();
    OutCurveHash.Reset();

    if (SplineComponent == nullptr || SplineComponent->GetNumberOfSplinePoints() <= 0)
    {
        return false;
    }

    const FTransform BridgeTransform = GetComponentTransform();

    OutCurveData.CurveType = EGeometryNodesBridgeCurveType::Bezier;
    OutCurveData.bClosedLoop = SplineComponent->IsClosedLoop();
    OutCurveData.Points.Reserve(SplineComponent->GetNumberOfSplinePoints());

    for (int32 PointIndex = 0; PointIndex < SplineComponent->GetNumberOfSplinePoints(); ++PointIndex)
    {
        FBridgeCurveOwnerPoint Point;
        const FVector WorldPosition = SplineComponent->GetLocationAtSplinePoint(PointIndex, ESplineCoordinateSpace::World);
        const FVector WorldArriveTangent = SplineComponent->GetArriveTangentAtSplinePoint(PointIndex, ESplineCoordinateSpace::World);
        const FVector WorldLeaveTangent = SplineComponent->GetLeaveTangentAtSplinePoint(PointIndex, ESplineCoordinateSpace::World);

        Point.Position = BridgeTransform.InverseTransformPosition(WorldPosition);
        Point.ArriveTangent = BridgeTransform.InverseTransformVectorNoScale(WorldArriveTangent);
        Point.LeaveTangent = BridgeTransform.InverseTransformVectorNoScale(WorldLeaveTangent);
        Point.RollDegrees = SplineComponent->GetRollAtSplinePoint(PointIndex, ESplineCoordinateSpace::Local);
        Point.Scale = SplineComponent->GetScaleAtSplinePoint(PointIndex);
        Point.Type = ToBridgeSplinePointType(SplineComponent->GetSplinePointType(PointIndex));
        OutCurveData.Points.Add(MoveTemp(Point));
    }

    OutCurveHash = MakeCurveOwnerHash(OutCurveData);
    return true;
}

FString UGeometryNodesBridgeComponent::ApplyCurveOwnerDescription(const FBridgeTargetCapabilities& InCapabilities)
{
    TargetCapabilities = InCapabilities;
    ON_SCOPE_EXIT
    {
        RefreshObservedSplineComponents();
    };

    if (TargetCapabilities.TargetKind != EGeometryNodesBridgeTargetKind::CurveOwner)
    {
        RemoveOwnedBridgeSplineComponent();
        return FString();
    }

    if (!TargetCapabilities.bSupportsCurveOwner)
    {
        RemoveOwnedBridgeSplineComponent();
        return TargetCapabilities.CompatibilityMessage.IsEmpty()
            ? TEXT(" Curve-owner spline editing is unavailable for this target.")
            : FString::Printf(TEXT(" Curve-owner spline editing unavailable: %s"), *TargetCapabilities.CompatibilityMessage);
    }

    bool bUseExternalSplineBinding = false;
    for (const FBridgeGeometryInputDescriptor& Descriptor : GeometryInputDescriptors)
    {
        if (Descriptor.AllowedSourceKinds.Contains(EGeometryNodesBridgeGeometrySourceKind::SplineComponent)
            || Descriptor.AllowedSourceKinds.Contains(EGeometryNodesBridgeGeometrySourceKind::EmbeddedSpline))
        {
            bUseExternalSplineBinding = GetEffectiveGeometryBindingSourceKind(Descriptor.InputId) == EGeometryNodesBridgeGeometrySourceKind::SplineComponent;
            break;
        }
    }

    if (bUseExternalSplineBinding)
    {
        RemoveOwnedBridgeSplineComponent();
        return TEXT(" External spline binding is active.");
    }

    const USplineComponent* ExistingSpline = GetBridgeSplineComponent();
    USplineComponent* SplineComponent = EnsureBridgeSplineComponent();
    if (!SplineComponent)
    {
        return TEXT(" Curve-owner target is compatible, but the embedded Unreal spline could not be created.");
    }

    // The Blender curve only seeds a new instance. Existing points belong to the level.
    if (SplineComponent == ExistingSpline)
    {
        return TEXT(" Preserved embedded spline.");
    }

    if (!ImportCurveOwnerData(SplineComponent, TargetCapabilities.OwnerCurve))
    {
        RemoveOwnedBridgeSplineComponent();
        return TEXT(" Curve-owner target is compatible, but the embedded Unreal spline could not be initialized.");
    }

    return TEXT(" Imported owner curve from Blender.");
}

bool UGeometryNodesBridgeComponent::ImportCurveOwnerData(USplineComponent* SplineComponent, const FBridgeCurveOwnerData& InCurveData)
{
    if (InCurveData.CurveType != EGeometryNodesBridgeCurveType::Bezier || InCurveData.Points.IsEmpty())
    {
        return false;
    }

    const bool bPreviousSuppressSplineNotifications = bSuppressSplineNotifications;
    bSuppressSplineNotifications = true;

    SplineComponent->ClearSplinePoints(false);
    for (const FBridgeCurveOwnerPoint& Point : InCurveData.Points)
    {
        SplineComponent->AddSplinePoint(Point.Position, ESplineCoordinateSpace::Local, false);
    }

    for (int32 PointIndex = 0; PointIndex < InCurveData.Points.Num(); ++PointIndex)
    {
        const FBridgeCurveOwnerPoint& Point = InCurveData.Points[PointIndex];
        SplineComponent->SetSplinePointType(PointIndex, ToSplinePointType(Point.Type), false);
        SplineComponent->SetTangentsAtSplinePoint(
            PointIndex,
            Point.ArriveTangent,
            Point.LeaveTangent,
            ESplineCoordinateSpace::Local,
            false);
        if (!FMath::IsNearlyZero(Point.RollDegrees))
        {
            const FQuat CurrentQuaternion = SplineComponent->GetQuaternionAtSplinePoint(PointIndex, ESplineCoordinateSpace::Local);
            const FQuat RollQuaternion(FVector::ForwardVector, FMath::DegreesToRadians(Point.RollDegrees));
            SplineComponent->SetQuaternionAtSplinePoint(
                PointIndex,
                CurrentQuaternion * RollQuaternion,
                ESplineCoordinateSpace::Local,
                false);
        }
        SplineComponent->SetScaleAtSplinePoint(PointIndex, Point.Scale, false);
    }

    SplineComponent->SetClosedLoop(InCurveData.bClosedLoop, false);
    SplineComponent->UpdateSpline();

    bSuppressSplineNotifications = bPreviousSuppressSplineNotifications;
    return true;
}

void UGeometryNodesBridgeComponent::ResetBridgeData(const bool bClearTargetSelection)
{
    CancelPendingSplineCook();
    UnbindSplineComponentDelegates();
    ResetObservedGeometryTracking();
    RemoveOwnedBridgeSplineComponent();

    ClearCookedPreview();

    AvailableTargets.Reset();
    SchemaTargetId.Reset();
    InputSchema.Reset();
    GeometryInputDescriptors.Reset();
    GeometryBindings.Reset();
    TargetCapabilities = FBridgeTargetCapabilities();
    TargetDisplayLabel.Reset();
    bPendingBakeAfterCook = false;
    bPendingInstancedBake = false;
    bShowingBakedOutput = false;
    RuntimeInputEnums.Reset();
    RuntimeInputEnumHashes.Reset();
    ObservedGeometryDebugSummary = TEXT("No observed reference actors.");
    LastObservedGeometryEvent.Reset();
    InputValues = FInstancedPropertyBag();

    if (bClearTargetSelection)
    {
        TargetId.Reset();
        MaterialOverrides.Reset();
    }

    UpdatePreviewVisibility();
}

FString UGeometryNodesBridgeComponent::GetSourceHandle() const
{
    if (Source == nullptr || Source->BlendFile.FilePath.IsEmpty())
    {
        return FString();
    }

    FString SourceHandle = FPaths::ConvertRelativePathToFull(Source->BlendFile.FilePath);
    FPaths::NormalizeFilename(SourceHandle);
    return SourceHandle;
}

const FBridgeTargetDescriptor* UGeometryNodesBridgeComponent::FindTargetDescriptor(const FString& InTargetId) const
{
    return AvailableTargets.FindByPredicate([&InTargetId](const FBridgeTargetDescriptor& Target)
    {
        return Target.TargetId == InTargetId;
    });
}

void UGeometryNodesBridgeComponent::UpdateTargetDisplayLabel()
{
    if (const FBridgeTargetDescriptor* TargetDescriptor = FindTargetDescriptor(TargetId))
    {
        TargetDisplayLabel = TargetDescriptor->DisplayLabel;
        return;
    }

    TargetDisplayLabel = TargetId;
}

void UGeometryNodesBridgeComponent::SetBridgeStatus(const EGeometryNodesBridgeComponentStatus NewStatus, const FString& Message)
{
    ComponentStatus = NewStatus;
    LastStatusMessage = Message;
}

