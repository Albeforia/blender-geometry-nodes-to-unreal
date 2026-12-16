FBridgeEvaluationHandle FGeometryNodesBridgeSessionManager::EvaluateGeometry(
    const FBridgeEvaluationRequest& Request,
    FOnBridgeEvaluationComplete Completion)
{
    check(IsInGameThread());
    if (bShuttingDown || !Completion.IsBound())
    {
        return {};
    }

    FPendingEvaluation Pending;
    Pending.Completion = MoveTemp(Completion);
    Pending.Outputs = Request.RequestedOutputs;
    Pending.Deadline = FPlatformTime::Seconds() + Request.TimeoutSeconds;
    FBridgeEvaluationResult& Result = Pending.Result;
    Result.Handle.RequestId = TEXT("Evaluation_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
    Result.SourceHandle = Request.Input.SourceHandle;
    Result.TargetId = Request.Input.TargetId;
    Result.EvaluationTransform = Request.EvaluationTransform;

    FString BlendFile = Request.BlendFilePath;
    if (BlendFile.IsEmpty() && Result.SourceHandle.EndsWith(TEXT(".blend")))
    {
        BlendFile = Result.SourceHandle;
    }
    if (!BlendFile.IsEmpty())
    {
        BlendFile = FPaths::ConvertRelativePathToFull(BlendFile);
        FPaths::NormalizeFilename(BlendFile);
        if (Result.SourceHandle.IsEmpty())
        {
            Result.SourceHandle = BlendFile;
        }
    }

    constexpr auto Supported = EBridgeEvaluationOutputs::Mesh | EBridgeEvaluationOutputs::Instances
        | EBridgeEvaluationOutputs::Points | EBridgeEvaluationOutputs::Curves;
    if (Result.SourceHandle.IsEmpty())
    {
        Result.Error = TEXT("Provide a blend file path or a loaded source handle.");
    }
    else if (Pending.Outputs == EBridgeEvaluationOutputs::None || EnumHasAnyFlags(Pending.Outputs, ~Supported))
    {
        Result.Error = TEXT("Select at least one supported geometry output.");
    }
    else if (Request.TimeoutSeconds <= 0.0)
    {
        Result.Error = TEXT("Evaluation timeout must be positive.");
    }
    else if (!IsSessionConnected() && SessionState != EGeometryNodesBridgeConnectionState::Launching && !CreateSession())
    {
        Result.Error = LastSessionMessage;
    }

    if (!Result.Error.IsEmpty())
    {
        Result.Status = EBridgeEvaluationStatus::Failed;
    }
    else
    {
        // Snapshot the bag and geometry now. A caller can release all input objects on return.
        Pending.Payload = MakeGeometryRequest(Request.Input, Result.Handle.RequestId, FString());
        Pending.Payload->SetStringField(SourceHandleFieldName, Result.SourceHandle);
        Pending.Payload->SetStringField(BlendFileFieldName, BlendFile);
        TArray<TSharedPtr<FJsonValue>> Outputs;
        if (EnumHasAnyFlags(Pending.Outputs, EBridgeEvaluationOutputs::Mesh))
        {
            Outputs.Add(MakeShared<FJsonValueString>(TEXT("mesh")));
        }
        if (EnumHasAnyFlags(Pending.Outputs, EBridgeEvaluationOutputs::Instances))
        {
            Outputs.Add(MakeShared<FJsonValueString>(TEXT("instances")));
        }
        if (EnumHasAnyFlags(Pending.Outputs, EBridgeEvaluationOutputs::Points))
        {
            Outputs.Add(MakeShared<FJsonValueString>(TEXT("points")));
        }
        if (EnumHasAnyFlags(Pending.Outputs, EBridgeEvaluationOutputs::Curves))
        {
            Outputs.Add(MakeShared<FJsonValueString>(TEXT("curves")));
        }
        Pending.Payload->SetArrayField(TEXT("outputs"), Outputs);
        if (Request.Seed.IsSet())
        {
            Pending.Payload->SetNumberField(TEXT("seed"), Request.Seed.GetValue());
        }
    }

    const FBridgeEvaluationHandle Handle = Result.Handle;
    Evaluations.Add(MoveTemp(Pending));
    if (!EvaluationTicker.IsValid())
    {
        EvaluationTicker = FTSTicker::GetCoreTicker().AddTicker(
            FTickerDelegate::CreateRaw(this, &FGeometryNodesBridgeSessionManager::TickEvaluations));
    }
    return Handle;
}

bool FGeometryNodesBridgeSessionManager::CancelEvaluation(const FBridgeEvaluationHandle& Handle)
{
    check(IsInGameThread());
    for (FPendingEvaluation& Pending : Evaluations)
    {
        if (Pending.Result.Handle.RequestId == Handle.RequestId && Pending.Result.Status != EBridgeEvaluationStatus::Cancelled)
        {
            // Cancellation wins until the completion has actually been delivered.
            Pending.Result.Status = EBridgeEvaluationStatus::Cancelled;
            Pending.Result.Error = TEXT("Evaluation cancelled.");
            Pending.Result.Output.Reset();
            Pending.Payload.Reset();
            return true;
        }
    }
    return false;
}

void FGeometryNodesBridgeSessionManager::FailPendingEvaluations(const FString& Reason)
{
    for (FPendingEvaluation& Pending : Evaluations)
    {
        if (Pending.Result.Status == EBridgeEvaluationStatus::Pending)
        {
            Pending.Result.Status = EBridgeEvaluationStatus::Failed;
            Pending.Result.Error = Reason;
        }
    }
}

bool FGeometryNodesBridgeSessionManager::TickEvaluations(float)
{
    check(IsInGameThread());
    const double Now = FPlatformTime::Seconds();
    bool bWorkerBusy = false;
    for (FPendingEvaluation& Pending : Evaluations)
    {
        FBridgeEvaluationResult& Result = Pending.Result;
        if (Result.Status != EBridgeEvaluationStatus::Pending)
        {
            continue;
        }
        if (Now >= Pending.Deadline)
        {
            Result.Status = EBridgeEvaluationStatus::TimedOut;
            Result.Error = TEXT("Blender geometry evaluation timed out.");
            continue;
        }

        // Blender evaluates serially. Keep unsent work cancellable, including during startup.
        if (bWorkerBusy || SessionState == EGeometryNodesBridgeConnectionState::Launching)
        {
            continue;
        }
        bWorkerBusy = true;
        if (!IsSessionConnected())
        {
            Result.Status = EBridgeEvaluationStatus::Failed;
            Result.Error = TEXT("Blender session is unavailable.");
        }
        else if (Pending.Payload)
        {
            if (!Session->QueueMessage(EGeometryNodesBridgeMessageType::EvaluateGeometry, Pending.Payload.ToSharedRef()))
            {
                Result.Status = EBridgeEvaluationStatus::Failed;
                Result.Error = TEXT("Failed to queue geometry evaluation.");
            }
            Pending.Payload.Reset();
        }
    }

    // Remove before invoking user code. It may cancel another request or submit more work.
    int32 Remaining = Evaluations.Num();
    for (int32 Index = 0; Remaining > 0 && Index < Evaluations.Num(); --Remaining)
    {
        if (Evaluations[Index].Result.Status == EBridgeEvaluationStatus::Pending)
        {
            ++Index;
            continue;
        }
        FPendingEvaluation Finished = MoveTemp(Evaluations[Index]);
        Evaluations.RemoveAt(Index);
        Finished.Completion.ExecuteIfBound(Finished.Result);
    }

    if (Evaluations.IsEmpty())
    {
        EvaluationTicker.Reset();
        return false;
    }
    return true;
}

void FGeometryNodesBridgeSessionManager::HandleEvaluationReply(
    const FString& RequestId, const FGeometryNodesBridgeJsonMessage& Message)
{
    FPendingEvaluation* Pending = Evaluations.FindByPredicate([&RequestId](const FPendingEvaluation& Entry)
    {
        return Entry.Result.Handle.RequestId == RequestId;
    });
    if (!Pending || Pending->Result.Status != EBridgeEvaluationStatus::Pending || Pending->Payload
        || FPlatformTime::Seconds() >= Pending->Deadline)
    {
        return;
    }

    FBridgeEvaluationResult& Result = Pending->Result;
    Result.Status = EBridgeEvaluationStatus::Failed;
    if (Message.Type == EGeometryNodesBridgeMessageType::Error)
    {
        Result.Error = TEXT("Blender geometry evaluation failed.");
        Message.Payload->TryGetStringField(TEXT("message"), Result.Error);
        return;
    }
    if (Message.Type == EGeometryNodesBridgeMessageType::ResizeRequired)
    {
        // A standalone request must not stop other clients or modify project settings.
        Result.Status = EBridgeEvaluationStatus::ResizeRequired;
        Message.Payload->TryGetNumberField(TEXT("required_bytes"), Result.RequiredSlotBytes);
        Result.Error = FString::Printf(TEXT("Geometry evaluation needs %llu bytes per shared memory slot."), Result.RequiredSlotBytes);
        return;
    }

    FString SourceHandle;
    FString TargetId;
    if (Message.Type != EGeometryNodesBridgeMessageType::GeometryEvaluated || !Message.GeometryOutput
        || !Message.Payload->TryGetStringField(SourceHandleFieldName, SourceHandle) || SourceHandle != Result.SourceHandle
        || !Message.Payload->TryGetStringField(TargetIdFieldName, TargetId) || TargetId.IsEmpty()
        || (!Result.TargetId.IsEmpty() && TargetId != Result.TargetId)
        || Message.GeometryOutput->PreviewMesh.IsSet() != EnumHasAnyFlags(Pending->Outputs, EBridgeEvaluationOutputs::Mesh)
        || Message.Payload->HasField(TEXT("instances")) != EnumHasAnyFlags(Pending->Outputs, EBridgeEvaluationOutputs::Instances)
        || Message.Payload->HasField(TEXT("points")) != EnumHasAnyFlags(Pending->Outputs, EBridgeEvaluationOutputs::Points)
        || Message.Payload->HasField(TEXT("curves")) != EnumHasAnyFlags(Pending->Outputs, EBridgeEvaluationOutputs::Curves))
    {
        Result.Error = TEXT("Received an incomplete or mismatched geometry evaluation reply.");
        return;
    }

    Result.TargetId = MoveTemp(TargetId);
    Result.Output = Message.GeometryOutput;
    Result.Status = EBridgeEvaluationStatus::Succeeded;
}
