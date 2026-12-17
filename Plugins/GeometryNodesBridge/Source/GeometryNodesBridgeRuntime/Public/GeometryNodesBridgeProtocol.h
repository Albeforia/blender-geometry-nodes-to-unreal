#pragma once

#include "CoreMinimal.h"
#include "StructUtils/PropertyBag.h"
#include "Misc/TVariant.h"

#include "GeometryNodesBridgeProtocol.generated.h"

UENUM(BlueprintType)
enum class EGeometryNodesBridgeConnectionState : uint8
{
    Disconnected,
    Launching,
    Connected,
    Error
};

UENUM(BlueprintType)
enum class EGeometryNodesBridgeComponentStatus : uint8
{
    NoSession,
    SourceNotLoaded,
    TargetUnresolved,
    SchemaPending,
    Ready,
    CookQueued,
    Cooking,
    Cooked,
    Error
};

UENUM(BlueprintType)
enum class EGeometryNodesBridgeTargetKind : uint8
{
    Unknown,
    Standard,
    CurveOwner
};

UENUM(BlueprintType)
enum class EGeometryNodesBridgeCurveType : uint8
{
    None,
    Bezier,
    Unsupported
};

UENUM(BlueprintType)
enum class EGeometryNodesBridgeSplinePointType : uint8
{
    Linear,
    Curve,
    Constant,
    CurveClamped,
    CurveCustomTangent
};

UENUM(BlueprintType)
enum class EGeometryNodesBridgeInputType : uint8
{
    Float,
    Integer,
    Boolean,
    Vector3,
    Color,
    String,
    Enum,
    Unsupported
};

UENUM(BlueprintType)
enum class EGeometryNodesBridgeBakeOutputMode : uint8
{
    StaticMesh,
    InstancedHierarchy
};

UENUM(BlueprintType)
enum class EGeometryNodesBridgeGeometrySourceKind : uint8
{
    None,
    StaticMeshComponent,
    SplineComponent,
    EmbeddedSpline,
    StaticMeshAsset,
    StaticMeshCollection
};

USTRUCT(BlueprintType)
struct FBridgeEnumOption
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString Id;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString Label;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    int32 Value = 0;
};

USTRUCT(BlueprintType)
struct FBridgeCurveOwnerPoint
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FVector Position = FVector::ZeroVector;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FVector ArriveTangent = FVector::ZeroVector;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FVector LeaveTangent = FVector::ZeroVector;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    float RollDegrees = 0.0f;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FVector Scale = FVector::OneVector;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    EGeometryNodesBridgeSplinePointType Type = EGeometryNodesBridgeSplinePointType::Curve;
};

USTRUCT(BlueprintType)
struct FBridgeCurveOwnerData
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    EGeometryNodesBridgeCurveType CurveType = EGeometryNodesBridgeCurveType::None;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    bool bClosedLoop = false;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    TArray<FBridgeCurveOwnerPoint> Points;

    void Reset()
    {
        CurveType = EGeometryNodesBridgeCurveType::None;
        bClosedLoop = false;
        Points.Reset();
    }
};

USTRUCT(BlueprintType)
struct FBridgeTargetCapabilities
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    EGeometryNodesBridgeTargetKind TargetKind = EGeometryNodesBridgeTargetKind::Unknown;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    bool bSupportsCurveOwner = false;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString CompatibilityMessage;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FBridgeCurveOwnerData OwnerCurve;
};

USTRUCT(BlueprintType)
struct FBridgeInputSchema
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FName Id;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString Label;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString CategoryPath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString Description;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    EGeometryNodesBridgeInputType Type = EGeometryNodesBridgeInputType::Unsupported;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    double DefaultNumericValue = 0.0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    double MinNumericValue = 0.0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    double MaxNumericValue = 1.0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    bool bDefaultBoolValue = false;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FVector DefaultVectorValue = FVector::ZeroVector;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FLinearColor DefaultColorValue = FLinearColor::Black;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString DefaultStringValue;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    int32 DefaultEnumValue = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    TArray<FBridgeEnumOption> EnumOptions;
};

USTRUCT(BlueprintType)
struct FBridgeTargetDescriptor
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString TargetId;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString DisplayLabel;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString ObjectName;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString ModifierName;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString ObjectType;
};

USTRUCT(BlueprintType)
struct FBridgeGeometryInputDescriptor
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString InputId;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString Label;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    bool bUsesOwnerGeometry = false;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    TArray<EGeometryNodesBridgeGeometrySourceKind> AllowedSourceKinds;
};

USTRUCT(BlueprintType)
struct FBridgeMaterialSlotDescriptor
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString SlotId;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString SlotName;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString BlenderMaterialName;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    int32 SectionIndex = INDEX_NONE;
};

USTRUCT(BlueprintType)
struct FBridgeMeshSectionDescriptor
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    int32 SectionIndex = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    int32 FirstVertex = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    int32 VertexCount = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    int32 FirstIndex = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    int32 IndexCount = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString SlotId;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString SlotName;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Bridge")
    FString BlenderMaterialName;
};

struct FBridgeDecodedMesh
{
    TArray<FVector> Positions;
    TArray<int32> Triangles;
    TArray<FVector> Normals;
    TArray<FVector2D> UV0;
    TArray<FBridgeMaterialSlotDescriptor> MaterialSlots;
    TArray<FBridgeMeshSectionDescriptor> Sections;
    FBox Bounds = FBox(FVector::ZeroVector, FVector::ZeroVector);

    void Reset()
    {
        Positions.Reset();
        Triangles.Reset();
        Normals.Reset();
        UV0.Reset();
        MaterialSlots.Reset();
        Sections.Reset();
        Bounds = FBox(FVector::ZeroVector, FVector::ZeroVector);
    }
};

struct FBridgeMeshInputData
{
    TArray<FVector> Positions;
    TArray<int32> Triangles;
    FTransform RelativeTransform = FTransform::Identity;

    void Reset()
    {
        Positions.Reset();
        Triangles.Reset();
        RelativeTransform = FTransform::Identity;
    }
};

// One local-space LOD0 proxy per distinct asset in the request. Bindings retain
// their order (including repeated entries), independent of this table.
struct FBridgeAssetProxy
{
    TArray<FVector3f> Positions;
    TArray<FVector2f> UV0;
    TArray<uint32> Indices;
    TArray<int32> TriangleSlots;
    TArray<FString> SlotNames;
};

struct FBridgeGeometryBindingPayload
{
    FString InputId;
    EGeometryNodesBridgeGeometrySourceKind SourceKind = EGeometryNodesBridgeGeometrySourceKind::None;
    FBridgeCurveOwnerData CurveData;
    FBridgeMeshInputData MeshData;
    TArray<FString> AssetIds;

    void Reset()
    {
        InputId.Reset();
        SourceKind = EGeometryNodesBridgeGeometrySourceKind::None;
        CurveData.Reset();
        MeshData.Reset();
        AssetIds.Reset();
    }
};

// Component-independent inputs that determine the result of one evaluation.
// Request and component handles only route the request and are not part of its identity.
struct FBridgeGeometryInput
{
    FString SourceHandle;
    FString TargetId;
    TArray<FBridgeInputSchema> Schema;
    FInstancedPropertyBag Values;
    // UE centimeters in the evaluation frame. Unset keeps the .blend owner geometry,
    // while an explicitly empty array supplies an empty geometry input.
    TOptional<TArray<FVector>> PointPositions;
    TOptional<FBridgeCurveOwnerData> OwnerCurve;
    FString CurveHash;
    TArray<FBridgeGeometryBindingPayload> Bindings;
    FString BindingsHash;
    TMap<FString, FBridgeAssetProxy> AssetProxies;
};

// Numeric values are shared with the worker's prototype records.
enum class EBridgePrototypeType : uint8
{
    GeneratedMesh = 0,
    UnrealAssetReference = 1
};

struct FBridgeMeshPrototype
{
    FString PrototypeKey;
    EBridgePrototypeType Type = EBridgePrototypeType::GeneratedMesh;
    FBridgeDecodedMesh Mesh;
    // Opaque Unreal binding identifier. Never load an asset path supplied by the worker.
    FString AssetId;
};

struct FBridgeInstance
{
    int32 PrototypeIndex = INDEX_NONE;
    bool bIsDirectGeometry = false;
    FTransform Transform = FTransform::Identity;
};

struct FBridgeCurve
{
    TArray<FBridgeCurveOwnerPoint> Points;
    bool bClosedLoop = false;
};

struct FBridgePointCloud
{
    TArray<FVector> Positions;
    // Original input index for each surviving point, INDEX_NONE for new points.
    TArray<int32> SourceIndices;
};

enum class EBridgeAttributeOwner : uint8 { Mesh, Instances, Curve, PointCloud };
enum class EBridgeAttributeDomain : uint8 { Point, Edge, Face, Corner, Curve, Instance };

struct FBridgeAttribute
{
    FString Name;
    EBridgeAttributeOwner Owner = EBridgeAttributeOwner::Mesh;
    int32 OwnerIndex = INDEX_NONE; // Index in the owner's array, or INDEX_NONE for all instances.
    EBridgeAttributeDomain Domain = EBridgeAttributeDomain::Point;
    TVariant<TArray<float>, TArray<int32>, TArray<bool>, TArray<FVector>, TArray<FLinearColor>, TArray<FString>> Values;
};

struct FBridgeGeometryOutput
{
    FString Name;
    // Preview and hierarchy are delivered independently for the same input.
    TOptional<FBridgeDecodedMesh> PreviewMesh;
    // Actor previews contain only native placements here. Never use this subset as a bake hierarchy.
    TMap<FString, TArray<FTransform>> NativePreview;
    TArray<FBridgeMeshPrototype> Meshes;
    TArray<FBridgeInstance> Instances;
    TArray<FBridgeCurve> Curves;
    TArray<FBridgePointCloud> PointClouds;
    TArray<FBridgeAttribute> Attributes;
    int32 TrueInstanceCount = 0;

    bool HasPreview() const
    {
        return PreviewMesh.IsSet() || !NativePreview.IsEmpty();
    }

    bool HasInstances() const
    {
        return TrueInstanceCount > 0 && !Meshes.IsEmpty() && !Instances.IsEmpty();
    }

    void UpdatePreview(const FBridgeGeometryOutput& Reply)
    {
        if (Name != Reply.Name)
        {
            *this = FBridgeGeometryOutput();
            Name = Reply.Name;
        }
        PreviewMesh = Reply.PreviewMesh;
        NativePreview = Reply.NativePreview;
    }

    void UpdateGeometry(const FBridgeGeometryOutput& Reply)
    {
        if (Name == Reply.Name && !Reply.HasPreview())
        {
            auto PreviousMesh = MoveTemp(PreviewMesh);
            auto PreviousNative = MoveTemp(NativePreview);
            *this = Reply;
            PreviewMesh = MoveTemp(PreviousMesh);
            NativePreview = MoveTemp(PreviousNative);
        }
        else
        {
            *this = Reply;
        }
    }
};

enum class EGeometryNodesBridgeMessageType : uint8
{
    Unknown,
    Hello,
    EnsureSourceLoaded,
    SourceLoaded,
    DescribeTarget,
    TargetDescription,
    CookTarget,
    RequestInstanceBake,
    EvaluateGeometry,
    GeometryEvaluated,
    ReleaseComponentState,
    CookComplete,
    InstanceBakeComplete,
    ResizeRequired,
    Error,
    Shutdown
};

namespace GeometryNodesBridge
{
    inline constexpr uint32 SharedMemoryMagic = 0x42424745u;
    inline constexpr uint32 SharedMemoryVersion = 1u;
    inline constexpr uint32 InstanceBakeSharedMemoryMagic = 0x42424942u;
    inline constexpr uint32 InstanceBakeSharedMemoryVersion = 1u;
    inline constexpr uint32 InstanceBakePayloadMagic = 0x42424950u;
    inline constexpr uint32 InstanceBakePayloadVersion = 2u;
    inline constexpr uint32 SharedSlotCount = 2u;
    inline constexpr uint32 SlotStatusEmpty = 0u;
    inline constexpr uint32 SlotStatusReady = 1u;
    inline constexpr uint64 DefaultSharedMemoryBytesPerSlot = 250ull * 1024ull * 1024ull;
    inline constexpr uint64 DefaultSharedMemoryBytes = DefaultSharedMemoryBytesPerSlot * SharedSlotCount;
    inline constexpr uint64 MinimumSlotStride = 256ull;

    GEOMETRYNODESBRIDGERUNTIME_API const TCHAR* LexToString(EGeometryNodesBridgeMessageType Type);
    GEOMETRYNODESBRIDGERUNTIME_API bool TryParseMessageType(const FString& Text, EGeometryNodesBridgeMessageType& OutType);
}

#pragma pack(push, 1)

struct FBridgeMeshSlotHeader
{
    uint64 Sequence = 0;
    uint32 SlotIndex = 0;
    uint32 Status = GeometryNodesBridge::SlotStatusEmpty;
    uint32 VertexCount = 0;
    uint32 IndexCount = 0;
    uint32 PositionsOffset = 0;
    uint32 PositionsBytes = 0;
    uint32 NormalsOffset = 0;
    uint32 NormalsBytes = 0;
    uint32 UV0Offset = 0;
    uint32 UV0Bytes = 0;
    uint32 IndicesOffset = 0;
    uint32 IndicesBytes = 0;
    float BoundsMin[3] = {0.0f, 0.0f, 0.0f};
    float BoundsMax[3] = {0.0f, 0.0f, 0.0f};
    uint32 Reserved[8] = {};
};

struct FBridgeSharedHeader
{
    uint32 Magic = GeometryNodesBridge::SharedMemoryMagic;
    uint32 Version = GeometryNodesBridge::SharedMemoryVersion;
    uint64 HeaderBytes = sizeof(FBridgeSharedHeader);
    uint64 TotalBytes = 0;
    uint64 SlotStride = 0;
    uint32 SlotCount = GeometryNodesBridge::SharedSlotCount;
    uint32 ActiveSlot = 0;
    uint64 Reserved[4] = {};
    FBridgeMeshSlotHeader Slots[GeometryNodesBridge::SharedSlotCount];
};

#pragma pack(pop)

static_assert(sizeof(FBridgeMeshSlotHeader) == 112, "Unexpected bridge mesh slot header size");
static_assert(sizeof(FBridgeSharedHeader) == 296, "Unexpected bridge shared header size");

struct FBridgeInstanceBakeSlotHeader
{
    uint64 Sequence = 0;
    uint32 SlotIndex = 0;
    uint32 Status = GeometryNodesBridge::SlotStatusEmpty;
    uint32 PayloadBytes = 0;
    uint32 PrototypeCount = 0;
    uint32 PlacementCount = 0;
    uint32 TrueInstanceCount = 0;
    uint32 Reserved[20] = {};
};

struct FBridgeInstanceBakeSharedHeader
{
    uint32 Magic = GeometryNodesBridge::InstanceBakeSharedMemoryMagic;
    uint32 Version = GeometryNodesBridge::InstanceBakeSharedMemoryVersion;
    uint64 HeaderBytes = sizeof(FBridgeInstanceBakeSharedHeader);
    uint64 TotalBytes = 0;
    uint64 SlotStride = 0;
    uint32 SlotCount = GeometryNodesBridge::SharedSlotCount;
    uint32 ActiveSlot = 0;
    uint64 Reserved[4] = {};
    FBridgeInstanceBakeSlotHeader Slots[GeometryNodesBridge::SharedSlotCount];
};

struct FBridgeInstanceBakePayloadHeader
{
    uint32 Magic = GeometryNodesBridge::InstanceBakePayloadMagic;
    uint32 Version = GeometryNodesBridge::InstanceBakePayloadVersion;
    uint32 PrototypeCount = 0;
    uint32 MaterialSlotCount = 0;
    uint32 SectionCount = 0;
    uint32 PlacementCount = 0;
    uint32 PrototypeRecordsOffset = 0;
    uint32 MaterialSlotRecordsOffset = 0;
    uint32 SectionRecordsOffset = 0;
    uint32 PlacementRecordsOffset = 0;
    uint32 StringTableOffset = 0;
    uint32 StringTableBytes = 0;
    uint32 PayloadBytes = 0;
    uint32 Reserved[3] = {};
};

struct FBridgeInstanceBakePrototypeRecord
{
    uint32 PrototypeKeyOffset = 0;
    uint32 PrototypeKeyLength = 0;
    uint32 FirstMaterialSlotIndex = 0;
    uint32 MaterialSlotCount = 0;
    uint32 FirstSectionIndex = 0;
    uint32 SectionCount = 0;
    uint32 VertexCount = 0;
    uint32 IndexCount = 0;
    uint32 PositionsOffset = 0;
    uint32 PositionsBytes = 0;
    uint32 NormalsOffset = 0;
    uint32 NormalsBytes = 0;
    uint32 UV0Offset = 0;
    uint32 UV0Bytes = 0;
    uint32 IndicesOffset = 0;
    uint32 IndicesBytes = 0;
    float BoundsMin[3] = {0.0f, 0.0f, 0.0f};
    float BoundsMax[3] = {0.0f, 0.0f, 0.0f};
    uint32 PrototypeType = 0;
    uint32 AssetIdOffset = 0;
    uint32 AssetIdLength = 0;
    uint32 Reserved[3] = {};
};

struct FBridgeInstanceBakeMaterialSlotRecord
{
    uint32 SlotIdOffset = 0;
    uint32 SlotIdLength = 0;
    uint32 SlotNameOffset = 0;
    uint32 SlotNameLength = 0;
    uint32 MaterialNameOffset = 0;
    uint32 MaterialNameLength = 0;
    int32 SectionIndex = INDEX_NONE;
    uint32 Reserved = 0;
};

struct FBridgeInstanceBakeSectionRecord
{
    int32 SectionIndex = 0;
    int32 FirstVertex = 0;
    int32 VertexCount = 0;
    int32 FirstIndex = 0;
    int32 IndexCount = 0;
    uint32 SlotIdOffset = 0;
    uint32 SlotIdLength = 0;
    uint32 SlotNameOffset = 0;
    uint32 SlotNameLength = 0;
    uint32 MaterialNameOffset = 0;
    uint32 MaterialNameLength = 0;
    uint32 Reserved = 0;
};

struct FBridgeInstanceBakePlacementRecord
{
    uint32 PrototypeIndex = 0;
    uint32 IsDirectGeometry = 0;
    float Translation[3] = {0.0f, 0.0f, 0.0f};
    float Rotation[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float Scale3D[3] = {1.0f, 1.0f, 1.0f};
};

static_assert(sizeof(FBridgeInstanceBakeSlotHeader) == 112, "Unexpected instance-bake slot header size");
static_assert(sizeof(FBridgeInstanceBakeSharedHeader) == 296, "Unexpected instance-bake shared header size");
static_assert(sizeof(FBridgeInstanceBakePayloadHeader) == 64, "Unexpected instance-bake payload header size");
static_assert(sizeof(FBridgeInstanceBakePrototypeRecord) == 112, "Unexpected instance-bake prototype record size");
static_assert(sizeof(FBridgeInstanceBakeMaterialSlotRecord) == 32, "Unexpected instance-bake material-slot record size");
static_assert(sizeof(FBridgeInstanceBakeSectionRecord) == 48, "Unexpected instance-bake section record size");
static_assert(sizeof(FBridgeInstanceBakePlacementRecord) == 48, "Unexpected instance-bake placement record size");
