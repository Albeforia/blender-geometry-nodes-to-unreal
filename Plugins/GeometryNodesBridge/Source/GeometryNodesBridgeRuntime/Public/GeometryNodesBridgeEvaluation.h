#pragma once

#include "GeometryNodesBridgeProtocol.h"

enum class EBridgeEvaluationOutputs : uint8
{
    None = 0,
    Mesh = 1,
    Instances = 2,
    Points = 4,
    Curves = 8
};
ENUM_CLASS_FLAGS(EBridgeEvaluationOutputs);

struct FBridgeEvaluationRequest
{
    // Supply a .blend path on first use, or reuse a loaded Input.SourceHandle.
    // The normalized path is the default handle. A single target is selected automatically.
    FString BlendFilePath;
    FBridgeGeometryInput Input;
    EBridgeEvaluationOutputs RequestedOutputs = EBridgeEvaluationOutputs::Mesh;

    // Geometry is local to this frame in UE centimeters. Returned unchanged for world placement.
    FTransform EvaluationTransform = FTransform::Identity;
    // When supplied, overrides the integer GN socket named Seed.
    TOptional<int32> Seed;
    double TimeoutSeconds = 120.0;
};

struct FBridgeEvaluationHandle
{
    FString RequestId;
    bool IsValid() const { return !RequestId.IsEmpty(); }
};

enum class EBridgeEvaluationStatus : uint8
{
    Pending,
    Succeeded,
    Failed,
    Cancelled,
    TimedOut,
    ResizeRequired
};

struct FBridgeEvaluationResult
{
    FBridgeEvaluationHandle Handle;
    EBridgeEvaluationStatus Status = EBridgeEvaluationStatus::Pending;
    FString SourceHandle;
    FString TargetId;
    FTransform EvaluationTransform = FTransform::Identity;
    // Owned snapshot. Retain this pointer to use the data beyond the completion callback.
    TSharedPtr<const FBridgeGeometryOutput> Output;
    FString Error;
    uint64 RequiredSlotBytes = 0;

    bool Succeeded() const { return Status == EBridgeEvaluationStatus::Succeeded; }
};

DECLARE_DELEGATE_OneParam(FOnBridgeEvaluationComplete, const FBridgeEvaluationResult&);
