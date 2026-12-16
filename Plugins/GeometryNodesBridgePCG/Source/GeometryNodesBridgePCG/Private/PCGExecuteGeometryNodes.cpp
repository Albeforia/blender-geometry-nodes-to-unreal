#include "PCGExecuteGeometryNodes.h"

#include "GeometryNodesBridgeRuntimeModule.h"
#include "GeometryNodesBridgeSource.h"
#include "PCGContext.h"
#include "PCGElement.h"
#include "PCGModule.h"
#include "PCGPin.h"
#include "Async/Async.h"
#include "Components/SplineComponent.h"
#include "Data/PCGBasePointData.h"
#include "Data/PCGSplineData.h"
#include "Helpers/PCGBlueprintHelpers.h"
#include "Modules/ModuleManager.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(PCGExecuteGeometryNodes)

#define LOCTEXT_NAMESPACE "GeometryNodesBridgePCG"

namespace GeometryNodesPCG
{
    const FName PointsPin(TEXT("Points"));
    const FName SplinesPin(TEXT("Splines"));

    struct FContext final : public FPCGContext
    {
        FBridgeEvaluationHandle EvaluationHandle;
        TOptional<FBridgeEvaluationResult> Reply;
        // Maps the flattened Blender input back to the PCG data set and point.
        TArray<FIntPoint> Origins;
    };

    void GatherInput(FContext* Context, FBridgeEvaluationRequest& Request)
    {
        if (Context->ExecutionSource.IsValid())
        {
            Request.EvaluationTransform = Context->ExecutionSource->GetExecutionState().GetOriginalTransform();
            // A PCG volume's scale describes its bounds. Keep Blender dimensions in meters.
            Request.EvaluationTransform.SetScale3D(FVector::OneVector);
        }
        const TArray<FPCGTaggedData> Inputs = Context->InputData.GetInputsByPin(PointsPin);
        if (Inputs.IsEmpty() && (!Context->Node || !Context->Node->IsInputPinConnected(PointsPin)))
        {
            return;
        }

        TArray<FVector>& Positions = Request.Input.PointPositions.Emplace();
        for (int32 DataIndex = 0; DataIndex < Inputs.Num(); ++DataIndex)
        {
            const UPCGBasePointData* Data = Cast<UPCGBasePointData>(Inputs[DataIndex].Data);
            if (!Data)
            {
                continue;
            }
            const auto Transforms = Data->GetConstTransformValueRange();
            for (int32 Index = 0; Index < Data->GetNumPoints(); ++Index)
            {
                Positions.Add(Request.EvaluationTransform.InverseTransformPosition(Transforms[Index].GetLocation()));
                Context->Origins.Emplace(DataIndex, Index);
            }
        }
    }

    bool IsUnchanged(const UPCGBasePointData* Source, const FBridgePointCloud& Cloud, int32 Start,
        const TArray<FIntPoint>& Origins, const FTransform& Frame)
    {
        const auto Transforms = Source->GetConstTransformValueRange();
        for (int32 Index = 0; Index < Source->GetNumPoints(); ++Index)
        {
            const int32 SourceIndex = Cloud.SourceIndices[Start + Index];
            if (Origins[SourceIndex].Y != Index
                || Frame.InverseTransformPosition(Transforms[Index].GetLocation()) != Cloud.Positions[Start + Index])
            {
                return false;
            }
        }
        return true;
    }

    void EmitPoints(FContext* Context, const FBridgeGeometryOutput& Output, const FTransform& Frame)
    {
        const TArray<FPCGTaggedData> Inputs = Context->InputData.GetInputsByPin(PointsPin);
        for (const FBridgePointCloud& Cloud : Output.PointClouds)
        {
            const auto OriginAt = [&](int32 Index)
            {
                const int32 SourceIndex = Cloud.SourceIndices[Index];
                return Context->Origins.IsValidIndex(SourceIndex) ? Context->Origins[SourceIndex] : FIntPoint(INDEX_NONE, INDEX_NONE);
            };

            // A PCG data object has one metadata parent. Split at changes of parent,
            // retaining GN order even when points from different inputs interleave.
            for (int32 Start = 0; Start < Cloud.Positions.Num();)
            {
                const int32 ParentIndex = OriginAt(Start).X;
                int32 End = Start + 1;
                while (End < Cloud.Positions.Num() && OriginAt(End).X == ParentIndex)
                {
                    ++End;
                }

                FPCGTaggedData& Tagged = Context->OutputData.TaggedData.Emplace_GetRef();
                Tagged.Pin = PointsPin;
                const UPCGBasePointData* Source = nullptr;
                if (ParentIndex != INDEX_NONE)
                {
                    const FPCGTaggedData& Parent = Inputs[ParentIndex];
                    Source = CastChecked<UPCGBasePointData>(Parent.Data);
                    Tagged.Tags = Parent.Tags;
                    if (End - Start == Source->GetNumPoints() && IsUnchanged(Source, Cloud, Start, Context->Origins, Frame))
                    {
                        // Keep every native property and the original metadata object intact.
                        Tagged.Data = Parent.Data;
                        Start = End;
                        continue;
                    }
                }

                UPCGBasePointData* Data = FPCGContext::NewPointData_AnyThread(Context);
                Tagged.Data = Data;
                if (Source)
                {
                    FPCGInitializeFromDataParams Params(Source);
                    Params.bInheritSpatialData = false;
                    Data->InitializeFromDataWithParams(Params);
                    TArray<int32> ReadIndices;
                    ReadIndices.Reserve(End - Start);
                    for (int32 Index = Start; Index < End; ++Index)
                    {
                        ReadIndices.Add(OriginAt(Index).Y);
                    }
                    Data->SetPointsFrom(Source, ReadIndices);
                    auto Transforms = Data->GetTransformValueRange();
                    for (int32 Index = Start; Index < End; ++Index)
                    {
                        FTransform& Transform = Transforms[Index - Start];
                        const FVector& Position = Cloud.Positions[Index];
                        if (Frame.InverseTransformPosition(Transform.GetLocation()) != Position)
                        {
                            Transform.SetLocation(Frame.TransformPosition(Position));
                        }
                    }
                }
                else
                {
                    Data->SetNumPoints(End - Start);
                    Data->AllocateProperties(EPCGPointNativeProperties::Transform | EPCGPointNativeProperties::Seed);
                    auto Transforms = Data->GetTransformValueRange();
                    auto Seeds = Data->GetSeedValueRange();
                    for (int32 Index = Start; Index < End; ++Index)
                    {
                        const FVector Position = Frame.TransformPosition(Cloud.Positions[Index]);
                        Transforms[Index - Start] = FTransform(Frame.GetRotation(), Position);
                        Seeds[Index - Start] = UPCGBlueprintHelpers::ComputeSeedFromPosition(Position);
                    }
                }
                Start = End;
            }
        }
    }

    void EmitSplines(FContext* Context, const FBridgeGeometryOutput& Output, const FTransform& Frame)
    {
        for (const FBridgeCurve& Curve : Output.Curves)
        {
            TArray<FSplinePoint> Points;
            Points.Reserve(Curve.Points.Num());
            for (const FBridgeCurveOwnerPoint& Point : Curve.Points)
            {
                ESplinePointType::Type Type = ESplinePointType::Curve;
                if (Point.Type == EGeometryNodesBridgeSplinePointType::Linear)
                {
                    Type = ESplinePointType::Linear;
                }
                else if (Point.Type == EGeometryNodesBridgeSplinePointType::CurveCustomTangent)
                {
                    Type = ESplinePointType::CurveCustomTangent;
                }
                Points.Emplace(static_cast<float>(Points.Num()), Point.Position, Point.ArriveTangent,
                    Point.LeaveTangent, FRotator::ZeroRotator, Point.Scale, Type);
            }

            UPCGSplineData* Spline = FPCGContext::NewObject_AnyThread<UPCGSplineData>(Context);
            Spline->Initialize(Points, Curve.bClosedLoop, Frame);
            FPCGTaggedData& Tagged = Context->OutputData.TaggedData.Emplace_GetRef();
            Tagged.Pin = SplinesPin;
            Tagged.Data = Spline;
        }
    }

    class FElement final : public IPCGElementWithCustomContext<FContext>
    {
    public:
        virtual bool CanExecuteOnlyOnMainThread(FPCGContext*) const override { return true; }
        virtual bool SupportsBasePointDataInputs(FPCGContext*) const override { return true; }
        virtual bool IsCacheable(const UPCGSettings*) const override { return false; }
        virtual bool ShouldComputeFullOutputDataCrc(FPCGContext*) const override { return true; }

    protected:
        virtual bool ExecuteInternal(FPCGContext* InContext) const override
        {
            FContext* Context = static_cast<FContext*>(InContext);
            if (Context->Reply.IsSet())
            {
                const FBridgeEvaluationResult& Result = Context->Reply.GetValue();
                if (!Result.Succeeded())
                {
                    PCGE_LOG(Error, GraphAndLog, FText::FromString(Result.Error));
                    return true;
                }
                EmitPoints(Context, *Result.Output, Result.EvaluationTransform);
                EmitSplines(Context, *Result.Output, Result.EvaluationTransform);
                return true;
            }
            if (Context->EvaluationHandle.IsValid())
            {
                return false;
            }
            if (!GIsEditor)
            {
                PCGE_LOG(Error, GraphAndLog, LOCTEXT("EditorOnly", "Geometry Nodes evaluation requires Unreal Editor."));
                return true;
            }

            const auto* Settings = Context->GetInputSettings<UPCGExecuteGeometryNodesSettings>();
            if (!Settings || !Settings->Source || Settings->Source->BlendFile.FilePath.IsEmpty())
            {
                PCGE_LOG(Error, GraphAndLog, LOCTEXT("MissingSource", "Select a Geometry Nodes Bridge source asset."));
                return true;
            }

            FBridgeEvaluationRequest Request;
            Request.BlendFilePath = Settings->Source->BlendFile.FilePath;
            Request.Input.TargetId = Settings->TargetId;
            Request.RequestedOutputs = EBridgeEvaluationOutputs::Points | EBridgeEvaluationOutputs::Curves;
            if (Settings->bUsePCGSeed)
            {
                Request.Seed = Context->GetSeed();
            }
            GatherInput(Context, Request);

            const auto Completion = FOnBridgeEvaluationComplete::CreateLambda(
                [WeakContext = Context->GetOrCreateHandle()](const FBridgeEvaluationResult& Result)
                {
                    FPCGContext::FSharedContext<FContext> Shared(WeakContext);
                    if (FContext* Active = Shared.Get(); Active && Active->EvaluationHandle.RequestId == Result.Handle.RequestId)
                    {
                        Active->Reply = Result;
                        Active->bIsPaused = false;
                    }
                });
            Context->EvaluationHandle = FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().EvaluateGeometry(Request, Completion);
            if (!Context->EvaluationHandle.IsValid())
            {
                PCGE_LOG(Error, GraphAndLog, LOCTEXT("SubmissionFailed", "Could not submit the Geometry Nodes evaluation."));
                return true;
            }

            Context->bIsPaused = true;
            return false;
        }

        virtual void AbortInternal(FPCGContext* InContext) const override
        {
            FContext* Context = static_cast<FContext*>(InContext);
            if (!Context || !Context->EvaluationHandle.IsValid())
            {
                return;
            }
            auto Cancel = [Handle = Context->EvaluationHandle]()
            {
                if (auto* Module = FModuleManager::GetModulePtr<FGeometryNodesBridgeRuntimeModule>(TEXT("GeometryNodesBridgeRuntime")))
                {
                    Module->GetSessionManager().CancelEvaluation(Handle);
                }
            };
            if (IsInGameThread())
            {
                Cancel();
            }
            else
            {
                AsyncTask(ENamedThreads::GameThread, MoveTemp(Cancel));
            }
        }
    };
}

#if WITH_EDITOR
FText UPCGExecuteGeometryNodesSettings::GetDefaultNodeTitle() const
{
    return LOCTEXT("Title", "Execute Geometry Nodes");
}

FText UPCGExecuteGeometryNodesSettings::GetNodeTooltipText() const
{
    return LOCTEXT("Tooltip", "Run a Blender modifier on optional PCG points. Returns points and one spline per curve.");
}
#endif

TArray<FPCGPinProperties> UPCGExecuteGeometryNodesSettings::InputPinProperties() const
{
    TArray<FPCGPinProperties> Pins;
    Pins.Emplace(GeometryNodesPCG::PointsPin, EPCGDataType::Point);
    return Pins;
}

TArray<FPCGPinProperties> UPCGExecuteGeometryNodesSettings::OutputPinProperties() const
{
    TArray<FPCGPinProperties> Pins;
    Pins.Emplace(GeometryNodesPCG::PointsPin, EPCGDataType::Point);
    Pins.Emplace(GeometryNodesPCG::SplinesPin, EPCGDataType::Spline);
    return Pins;
}

FPCGElementPtr UPCGExecuteGeometryNodesSettings::CreateElement() const
{
    return MakeShared<GeometryNodesPCG::FElement>();
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FDefaultModuleImpl, GeometryNodesBridgePCG)
