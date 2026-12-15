bool FGeometryNodesBridgeSessionManager::RequestEnsureSourceLoaded(
    UGeometryNodesBridgeComponent* Component,
    const bool bForceReload,
    const bool bRequestCookAfterDescribe,
    const bool bRequestInstanceBakeAfterDescribe)
{
    if (!IsValid(Component) || !Session.IsValid() || !Session->IsConnected())
    {
        if (IsValid(Component))
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::NoSession, TEXT("Global Blender session is not running."));
        }
        return false;
    }

    const FString SourceHandle = Component->GetSourceHandle();
    const FString BlendFilePath = GetComponentBlendFilePath(Component);
    if (SourceHandle.IsEmpty() || BlendFilePath.IsEmpty())
    {
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::SourceNotLoaded, TEXT("Select a GeometryNodesBridgeSource with a valid Blend File."));
        return false;
    }

    FSourceCache& SourceCache = SourceCaches.FindOrAdd(SourceHandle);
    SourceCache.BlendFilePath = BlendFilePath;

    return QueueEnsureSourceLoadedRequest(
        SourceHandle,
        BlendFilePath,
        Component,
        bForceReload,
        bRequestCookAfterDescribe,
        bRequestInstanceBakeAfterDescribe);
}

bool FGeometryNodesBridgeSessionManager::QueueEnsureSourceLoadedRequest(
    const FString& SourceHandle,
    const FString& BlendFilePath,
    UGeometryNodesBridgeComponent* Component,
    const bool bForceReload,
    const bool bRequestCookAfterDescribe,
    const bool bRequestInstanceBakeAfterDescribe)
{
    if (!Session.IsValid() || !Session->IsConnected())
    {
        if (IsValid(Component))
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::NoSession, TEXT("Global Blender session is not running."));
        }
        return false;
    }

    if (SourceHandle.IsEmpty() || BlendFilePath.IsEmpty())
    {
        if (IsValid(Component))
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::SourceNotLoaded, TEXT("Select a GeometryNodesBridgeSource with a valid Blend File."));
        }
        return false;
    }

    FSourceCache& SourceCache = SourceCaches.FindOrAdd(SourceHandle);
    SourceCache.BlendFilePath = BlendFilePath;

    if (SourceCache.bLoaded && !bForceReload)
    {
        UE_LOG(
            LogGeometryNodesBridge,
            Log,
            TEXT("[GeometryNodesBridgeFlow] ensure cache_hit source='%s' component=%s cook_after_describe=%s instance_bake_after_describe=%s"),
            *SourceHandle,
            *DescribeBridgeComponentForLog(Component),
            BoolToString(bRequestCookAfterDescribe),
            BoolToString(bRequestInstanceBakeAfterDescribe));

        if (IsValid(Component))
        {
            ApplySourceCacheToComponents(SourceHandle, bRequestCookAfterDescribe, bRequestInstanceBakeAfterDescribe, Component);
        }
        return true;
    }

    for (TPair<FString, FPendingRequest>& Entry : PendingRequests)
    {
        FPendingRequest& ExistingRequest = Entry.Value;
        if (ExistingRequest.Kind != EBridgeManagerRequestKind::EnsureSourceLoaded
            || ExistingRequest.SourceHandle != SourceHandle)
        {
            continue;
        }

        if (bForceReload && !ExistingRequest.bForceReload)
        {
            continue;
        }

        const UGeometryNodesBridgeComponent* ExistingComponent = ExistingRequest.Component.Get();
        bool bReplacedPendingComponent = false;
        if (IsValid(Component))
        {
            const bool bShouldReplacePendingComponent =
                ExistingComponent == nullptr
                || (ExistingComponent != Component
                    && IsPreviewBridgeComponent(ExistingComponent)
                    && !IsPreviewBridgeComponent(Component));
            if (bShouldReplacePendingComponent)
            {
                ExistingRequest.Component = Component;
                bReplacedPendingComponent = true;
            }
        }

        ExistingRequest.bForceReload |= bForceReload;
        ExistingRequest.bRequestCookAfterDescribe |= bRequestCookAfterDescribe;
        ExistingRequest.bRequestInstanceBakeAfterDescribe |= bRequestInstanceBakeAfterDescribe;
        UE_LOG(
            LogGeometryNodesBridge,
            Log,
            TEXT("[GeometryNodesBridgeFlow] ensure coalesced_into=%s source='%s' existing_component=%s incoming_component=%s replaced_component=%s force_reload=%s cook_after_describe=%s instance_bake_after_describe=%s"),
            *Entry.Key,
            *SourceHandle,
            *DescribeBridgeComponentForLog(ExistingComponent),
            *DescribeBridgeComponentForLog(Component),
            BoolToString(bReplacedPendingComponent),
            BoolToString(ExistingRequest.bForceReload),
            BoolToString(ExistingRequest.bRequestCookAfterDescribe),
            BoolToString(ExistingRequest.bRequestInstanceBakeAfterDescribe));
        return true;
    }

    const FString RequestId = MakeRequestId();
    TSharedRef<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(RequestIdFieldName, RequestId);
    Payload->SetStringField(SourceHandleFieldName, SourceHandle);
    Payload->SetStringField(BlendFileFieldName, BlendFilePath);
    Payload->SetBoolField(ForceReloadFieldName, bForceReload);

    FPendingRequest PendingRequest;
    PendingRequest.Kind = EBridgeManagerRequestKind::EnsureSourceLoaded;
    PendingRequest.Component = Component;
    PendingRequest.SourceHandle = SourceHandle;
    PendingRequest.bForceReload = bForceReload;
    PendingRequest.bRequestCookAfterDescribe = bRequestCookAfterDescribe;
    PendingRequest.bRequestInstanceBakeAfterDescribe = bRequestInstanceBakeAfterDescribe;
    PendingRequest.SentTimeSeconds = FPlatformTime::Seconds();
    PendingRequests.Add(RequestId, MoveTemp(PendingRequest));

    if (IsValid(Component))
    {
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::SchemaPending, TEXT("Loading source into the global Blender session."));
    }

    UE_LOG(
        LogGeometryNodesBridge,
        Log,
        TEXT("[GeometryNodesBridgeFlow] ensure queued request=%s source='%s' blend_file='%s' component=%s force_reload=%s cook_after_describe=%s instance_bake_after_describe=%s"),
        *RequestId,
        *SourceHandle,
        *BlendFilePath,
        *DescribeBridgeComponentForLog(Component),
        BoolToString(bForceReload),
        BoolToString(bRequestCookAfterDescribe),
        BoolToString(bRequestInstanceBakeAfterDescribe));

    return Session->QueueMessage(EGeometryNodesBridgeMessageType::EnsureSourceLoaded, Payload);
}

bool FGeometryNodesBridgeSessionManager::RequestDescribeTarget(
    UGeometryNodesBridgeComponent* Component,
    const bool bPreserveInputValues,
    const bool bRequestCookAfterDescribe,
    const bool bRequestInstanceBakeAfterDescribe)
{
    if (!IsValid(Component) || !Session.IsValid() || !Session->IsConnected())
    {
        if (IsValid(Component))
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::NoSession, TEXT("Global Blender session is not running."));
        }
        return false;
    }

    const FString SourceHandle = Component->GetSourceHandle();
    const FSourceCache* SourceCache = SourceCaches.Find(SourceHandle);
    if (SourceCache == nullptr || !SourceCache->bLoaded)
    {
        UE_LOG(
            LogGeometryNodesBridge,
            Log,
            TEXT("[GeometryNodesBridgeFlow] describe deferred_to_ensure source='%s' component=%s preserve_input_values=%s cook_after_describe=%s instance_bake_after_describe=%s"),
            *SourceHandle,
            *DescribeBridgeComponentForLog(Component),
            BoolToString(bPreserveInputValues),
            BoolToString(bRequestCookAfterDescribe),
            BoolToString(bRequestInstanceBakeAfterDescribe));
        return RequestEnsureSourceLoaded(Component, false, bRequestCookAfterDescribe, bRequestInstanceBakeAfterDescribe);
    }

    if (Component->TargetId.IsEmpty() || Component->FindTargetDescriptor(Component->TargetId) == nullptr)
    {
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::TargetUnresolved, TEXT("Select a target for this source."));
        return false;
    }

    if (TryApplyCachedTargetDescription(
        Component,
        bPreserveInputValues,
        bRequestCookAfterDescribe,
        bRequestInstanceBakeAfterDescribe))
    {
        UE_LOG(
            LogGeometryNodesBridge,
            Log,
            TEXT("[GeometryNodesBridgeFlow] describe cache_hit source='%s' component=%s preserve_input_values=%s cook_after_describe=%s instance_bake_after_describe=%s"),
            *SourceHandle,
            *DescribeBridgeComponentForLog(Component),
            BoolToString(bPreserveInputValues),
            BoolToString(bRequestCookAfterDescribe),
            BoolToString(bRequestInstanceBakeAfterDescribe));
        return true;
    }

    for (TPair<FString, FPendingRequest>& Entry : PendingRequests)
    {
        FPendingRequest& ExistingRequest = Entry.Value;
        if (ExistingRequest.Kind != EBridgeManagerRequestKind::DescribeTarget
            || ExistingRequest.SourceHandle != SourceHandle
            || ExistingRequest.TargetId != Component->TargetId)
        {
            continue;
        }

        const UGeometryNodesBridgeComponent* ExistingComponent = ExistingRequest.Component.Get();
        const bool bShouldReplacePendingComponent =
            ExistingComponent == nullptr
            || (ExistingComponent != Component
                && IsPreviewBridgeComponent(ExistingComponent)
                && !IsPreviewBridgeComponent(Component));
        const bool bCanCoalesce =
            ExistingComponent == Component
            || bShouldReplacePendingComponent;
        if (!bCanCoalesce)
        {
            continue;
        }

        if (bShouldReplacePendingComponent)
        {
            ExistingRequest.Component = Component;
        }

        ExistingRequest.bPreserveInputValues |= bPreserveInputValues;
        ExistingRequest.bRequestCookAfterDescribe |= bRequestCookAfterDescribe;
        ExistingRequest.bRequestInstanceBakeAfterDescribe |= bRequestInstanceBakeAfterDescribe;
        UE_LOG(
            LogGeometryNodesBridge,
            Log,
            TEXT("[GeometryNodesBridgeFlow] describe coalesced_into=%s source='%s' existing_component=%s incoming_component=%s replaced_component=%s preserve_input_values=%s cook_after_describe=%s instance_bake_after_describe=%s"),
            *Entry.Key,
            *SourceHandle,
            *DescribeBridgeComponentForLog(ExistingComponent),
            *DescribeBridgeComponentForLog(Component),
            BoolToString(bShouldReplacePendingComponent),
            BoolToString(ExistingRequest.bPreserveInputValues),
            BoolToString(ExistingRequest.bRequestCookAfterDescribe),
            BoolToString(ExistingRequest.bRequestInstanceBakeAfterDescribe));
        return true;
    }

    const FString RequestId = MakeRequestId();
    TSharedRef<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(RequestIdFieldName, RequestId);
    Payload->SetStringField(SourceHandleFieldName, SourceHandle);
    Payload->SetStringField(TargetIdFieldName, Component->TargetId);

    FPendingRequest PendingRequest;
    PendingRequest.Kind = EBridgeManagerRequestKind::DescribeTarget;
    PendingRequest.Component = Component;
    PendingRequest.SourceHandle = SourceHandle;
    PendingRequest.TargetId = Component->TargetId;
    PendingRequest.bPreserveInputValues = bPreserveInputValues;
    PendingRequest.bRequestCookAfterDescribe = bRequestCookAfterDescribe;
    PendingRequest.bRequestInstanceBakeAfterDescribe = bRequestInstanceBakeAfterDescribe;
    PendingRequest.SentTimeSeconds = FPlatformTime::Seconds();
    PendingRequests.Add(RequestId, MoveTemp(PendingRequest));

    Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::SchemaPending, TEXT("Refreshing target schema from Blender."));
    UE_LOG(
        LogGeometryNodesBridge,
        Log,
        TEXT("[GeometryNodesBridgeFlow] describe queued request=%s source='%s' target='%s' component=%s preserve_input_values=%s cook_after_describe=%s instance_bake_after_describe=%s"),
        *RequestId,
        *SourceHandle,
        *Component->TargetId,
        *DescribeBridgeComponentForLog(Component),
        BoolToString(bPreserveInputValues),
        BoolToString(bRequestCookAfterDescribe),
        BoolToString(bRequestInstanceBakeAfterDescribe));
    return Session->QueueMessage(EGeometryNodesBridgeMessageType::DescribeTarget, Payload);
}

bool FGeometryNodesBridgeSessionManager::SendCookRequest(UGeometryNodesBridgeComponent* Component)
{
    if (!IsValid(Component) || !Session.IsValid() || !Session->IsConnected())
    {
        if (IsValid(Component))
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::NoSession, TEXT("Global Blender session is not running."));
        }
        return false;
    }

    const FString SourceHandle = Component->GetSourceHandle();
    const FSourceCache* SourceCache = SourceCaches.Find(SourceHandle);
    if (SourceCache == nullptr || !SourceCache->bLoaded)
    {
        UE_LOG(
            LogGeometryNodesBridge,
            Log,
            TEXT("[GeometryNodesBridgeFlow] cook deferred_to_ensure source='%s' component=%s"),
            *SourceHandle,
            *DescribeBridgeComponentForLog(Component));
        return RequestEnsureSourceLoaded(Component, false, true, false);
    }

    if (Component->TargetId.IsEmpty() || Component->FindTargetDescriptor(Component->TargetId) == nullptr)
    {
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::TargetUnresolved, TEXT("Select a target for this source."));
        return false;
    }

    // A target can legitimately expose zero editable inputs. Once we've described the
    // currently selected target, we should still allow a cook with an empty values payload.
    if (Component->SchemaTargetId != Component->TargetId)
    {
        UE_LOG(
            LogGeometryNodesBridge,
            Log,
            TEXT("[GeometryNodesBridgeFlow] cook deferred_to_describe source='%s' component=%s schema_target='%s'"),
            *SourceHandle,
            *DescribeBridgeComponentForLog(Component),
            Component->SchemaTargetId.IsEmpty() ? TEXT("<none>") : *Component->SchemaTargetId);
        return RequestDescribeTarget(Component, Component->SchemaTargetId == Component->TargetId, true, false);
    }

    FBridgeCurveOwnerData CurveOwnerData;
    FString CurveHash;
    if (Component->TargetCapabilities.bSupportsCurveOwner)
    {
        if (!Component->BuildCurveOwnerData(CurveOwnerData, CurveHash))
        {
            Component->SetBridgeStatus(
                EGeometryNodesBridgeComponentStatus::Error,
                TEXT("Curve-owner target requires a valid spline source before it can cook."));
            return false;
        }
    }

    TArray<FBridgeGeometryBindingPayload> GeometryBindingPayloads;
    FString GeometryBindingsHash;
    FString GeometryBindingsError;
    if (!Component->BuildGeometryBindingPayloads(GeometryBindingPayloads, GeometryBindingsHash, GeometryBindingsError))
    {
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, GeometryBindingsError);
        return false;
    }

    if (TryApplyCachedCook(Component))
    {
        return true;
    }

    FString CookCacheKey;
    BuildCookCacheKey(
        SourceHandle,
        Component->TargetId,
        Component->InputSchema,
        Component->InputValues,
        CurveHash,
        GeometryBindingsHash,
        CookCacheKey);

    if (!CookCacheKey.IsEmpty())
    {
        for (TPair<FString, FPendingRequest>& Entry : PendingRequests)
        {
            FPendingRequest& ExistingRequest = Entry.Value;
            if (ExistingRequest.Kind != EBridgeManagerRequestKind::CookTarget
                || ExistingRequest.CookCacheKey != CookCacheKey)
            {
                continue;
            }

            ExistingRequest.WaitingComponents.RemoveAll([](const TWeakObjectPtr<UGeometryNodesBridgeComponent>& EntryComponent)
            {
                return !EntryComponent.IsValid();
            });

            const bool bIsPrimaryComponent = ExistingRequest.Component.Get() == Component;
            const bool bIsWaitingComponent = ExistingRequest.WaitingComponents.ContainsByPredicate([Component](const TWeakObjectPtr<UGeometryNodesBridgeComponent>& EntryComponent)
            {
                return EntryComponent.IsValid() && EntryComponent.Get() == Component;
            });

            if (!bIsPrimaryComponent && !bIsWaitingComponent)
            {
                if (!IsValid(ExistingRequest.Component.Get()))
                {
                    ExistingRequest.Component = Component;
                }
                else
                {
                    ExistingRequest.WaitingComponents.Add(Component);
                }
            }

            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Cooking, TEXT("Waiting for matching bridge cook already in progress."));
            UE_LOG(
                LogGeometryNodesBridge,
                Log,
                TEXT("[GeometryNodesBridgeFlow] cook coalesced_into=%s source='%s' target='%s' component=%s primary_component=%s waiter_count=%d"),
                *Entry.Key,
                *SourceHandle,
                *Component->TargetId,
                *DescribeBridgeComponentForLog(Component),
                *DescribeBridgeComponentForLog(ExistingRequest.Component.Get()),
                ExistingRequest.WaitingComponents.Num());
            return true;
        }
    }

    Component->RefreshComponentHandle();
    const FString RequestId = MakeRequestId();
    TSharedRef<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(RequestIdFieldName, RequestId);
    Payload->SetStringField(SourceHandleFieldName, SourceHandle);
    Payload->SetStringField(TargetIdFieldName, Component->TargetId);
    Payload->SetStringField(ComponentHandleFieldName, Component->GetComponentHandle());
    GeometryNodesBridge::AddInputValuesToPayload(Component->InputSchema, Component->InputValues, Payload);
    if (Component->TargetCapabilities.bSupportsCurveOwner)
    {
        Payload->SetStringField(CurveHashFieldName, CurveHash);
        GeometryNodesBridge::AddCurveOwnerDataToPayload(CurveOwnerData, Payload);
    }
    if (!GeometryBindingPayloads.IsEmpty())
    {
        GeometryNodesBridge::AddGeometryBindingPayloadsToPayload(GeometryBindingPayloads, Payload);
    }

    FPendingRequest PendingRequest;
    PendingRequest.Kind = EBridgeManagerRequestKind::CookTarget;
    PendingRequest.Component = Component;
    PendingRequest.SourceHandle = SourceHandle;
    PendingRequest.TargetId = Component->TargetId;
    PendingRequest.RunLabel = Component->GetAutomationRunLabel();
    PendingRequest.ScenarioId = Component->GetAutomationScenarioId();
    PendingRequest.ActionKind = Component->GetAutomationActionKind();
    PendingRequest.IterationIndex = Component->GetAutomationIterationIndex();
    PendingRequest.CookCacheKey = CookCacheKey;
    PendingRequest.SentTimeSeconds = FPlatformTime::Seconds();
    PendingRequests.Add(RequestId, MoveTemp(PendingRequest));

    Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Cooking, TEXT("Cooking selected target."));
    if (Session->QueueMessage(EGeometryNodesBridgeMessageType::CookTarget, Payload))
    {
        TrackComponentState(Component);
        return true;
    }

    return false;
}

bool FGeometryNodesBridgeSessionManager::SendInstanceBakeRequest(UGeometryNodesBridgeComponent* Component)
{
    if (!IsValid(Component) || !Session.IsValid() || !Session->IsConnected())
    {
        if (IsValid(Component))
        {
            Component->bPendingInstancedBake = false;
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::NoSession, TEXT("Global Blender session is not running."));
        }
        return false;
    }

    const FString SourceHandle = Component->GetSourceHandle();
    const FSourceCache* SourceCache = SourceCaches.Find(SourceHandle);
    if (SourceCache == nullptr || !SourceCache->bLoaded)
    {
        return RequestEnsureSourceLoaded(Component, false, false, true);
    }

    if (Component->TargetId.IsEmpty() || Component->FindTargetDescriptor(Component->TargetId) == nullptr)
    {
        Component->bPendingInstancedBake = false;
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::TargetUnresolved, TEXT("Select a target for this source."));
        return false;
    }

    if (Component->SchemaTargetId != Component->TargetId)
    {
        return RequestDescribeTarget(Component, Component->SchemaTargetId == Component->TargetId, false, true);
    }

    if (TryApplyCachedInstanceBake(Component))
    {
        const double BakeExecuteStartSeconds = FPlatformTime::Seconds();
        const bool bBakeSucceeded = FGeometryNodesBridgeRuntimeModule::Get().ExecuteBakeBridgeComponent(Component);
        const double BakeExecuteMs = (FPlatformTime::Seconds() - BakeExecuteStartSeconds) * 1000.0;

        if (ShouldLogCookTimings())
        {
            UE_LOG(
                LogGeometryNodesBridge,
                Log,
                TEXT("[GeometryNodesBridgeTiming] kind=instance_bake cache_hit=true actor=%s target=%s bake_execute=%s result=%s"),
                *GetNameSafe(Component->GetOwner()),
                *Component->TargetId,
                *FormatTimingMs(BakeExecuteMs),
                bBakeSucceeded ? TEXT("success") : TEXT("failure"));

            FBridgeTimingHistoryRow HistoryRow;
            HistoryRow.TimestampUtc = FDateTime::UtcNow().ToIso8601();
            HistoryRow.Kind = TEXT("instance_bake");
            HistoryRow.bCacheHit = true;
            PopulateTimingHistoryMetadataFromComponent(Component, HistoryRow);
            HistoryRow.ActorName = GetNameSafe(Component->GetOwner());
            HistoryRow.TargetId = Component->TargetId;
            HistoryRow.Result = bBakeSucceeded ? TEXT("success") : TEXT("failure");
            HistoryRow.BakeExecuteMs = BakeExecuteMs;
            AppendTimingHistoryRow(HistoryRow);
        }

        if (bBakeSucceeded)
        {
            Component->bPendingInstancedBake = false;
            return true;
        }

        Component->bPendingInstancedBake = false;
        if (Component->ComponentStatus != EGeometryNodesBridgeComponentStatus::Error)
        {
            Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, TEXT("Failed to bake the bridge output as instanced geometry."));
        }
        return false;
    }

    FBridgeCurveOwnerData CurveOwnerData;
    FString CurveHash;
    if (Component->TargetCapabilities.bSupportsCurveOwner)
    {
        if (!Component->BuildCurveOwnerData(CurveOwnerData, CurveHash))
        {
            Component->bPendingInstancedBake = false;
            Component->SetBridgeStatus(
                EGeometryNodesBridgeComponentStatus::Error,
                TEXT("Curve-owner target requires a valid spline source before it can bake instances."));
            return false;
        }
    }

    TArray<FBridgeGeometryBindingPayload> GeometryBindingPayloads;
    FString GeometryBindingsHash;
    FString GeometryBindingsError;
    if (!Component->BuildGeometryBindingPayloads(GeometryBindingPayloads, GeometryBindingsHash, GeometryBindingsError))
    {
        Component->bPendingInstancedBake = false;
        Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Error, GeometryBindingsError);
        return false;
    }

    Component->RefreshComponentHandle();
    const FString RequestId = MakeRequestId();
    TSharedRef<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(RequestIdFieldName, RequestId);
    Payload->SetStringField(SourceHandleFieldName, SourceHandle);
    Payload->SetStringField(TargetIdFieldName, Component->TargetId);
    Payload->SetStringField(ComponentHandleFieldName, Component->GetComponentHandle());
    GeometryNodesBridge::AddInputValuesToPayload(Component->InputSchema, Component->InputValues, Payload);
    if (Component->TargetCapabilities.bSupportsCurveOwner)
    {
        Payload->SetStringField(CurveHashFieldName, CurveHash);
        GeometryNodesBridge::AddCurveOwnerDataToPayload(CurveOwnerData, Payload);
    }
    if (!GeometryBindingPayloads.IsEmpty())
    {
        GeometryNodesBridge::AddGeometryBindingPayloadsToPayload(GeometryBindingPayloads, Payload);
    }

    FPendingRequest PendingRequest;
    PendingRequest.Kind = EBridgeManagerRequestKind::RequestInstanceBake;
    PendingRequest.Component = Component;
    PendingRequest.SourceHandle = SourceHandle;
    PendingRequest.TargetId = Component->TargetId;
    PendingRequest.RunLabel = Component->GetAutomationRunLabel();
    PendingRequest.ScenarioId = Component->GetAutomationScenarioId();
    PendingRequest.ActionKind = Component->GetAutomationActionKind();
    PendingRequest.IterationIndex = Component->GetAutomationIterationIndex();
    BuildCookCacheKey(
        SourceHandle,
        Component->TargetId,
        Component->InputSchema,
        Component->InputValues,
        CurveHash,
        GeometryBindingsHash,
        PendingRequest.CookCacheKey);
    PendingRequest.SentTimeSeconds = FPlatformTime::Seconds();
    PendingRequests.Add(RequestId, MoveTemp(PendingRequest));

    Component->SetBridgeStatus(EGeometryNodesBridgeComponentStatus::Cooking, TEXT("Preparing instanced bake payload."));
    if (Session->QueueMessage(EGeometryNodesBridgeMessageType::RequestInstanceBake, Payload))
    {
        TrackComponentState(Component);
        return true;
    }

    Component->bPendingInstancedBake = false;
    return false;
}

void FGeometryNodesBridgeSessionManager::RestartSessionForResize(
    UGeometryNodesBridgeComponent* RetryComponent,
    const EBridgeManagerRequestKind RetryKind,
    const uint64 RequiredSlotBytes)
{
    UGeometryNodesBridgeSettings* Settings = GetMutableDefault<UGeometryNodesBridgeSettings>();
    const uint64 CurrentTotalBytes = Settings != nullptr
        ? static_cast<uint64>(FMath::Max<int64>(Settings->SharedMemoryBytes, static_cast<int64>(GeometryNodesBridge::DefaultSharedMemoryBytes)))
        : GeometryNodesBridge::DefaultSharedMemoryBytes;
    const uint64 ExpandedSharedMemoryBytes = ComputeExpandedSharedMemoryBytes(CurrentTotalBytes, RequiredSlotBytes);
    if (ExpandedSharedMemoryBytes <= CurrentTotalBytes)
    {
        if (IsValid(RetryComponent))
        {
            RetryComponent->SetBridgeStatus(
                EGeometryNodesBridgeComponentStatus::Error,
                FString::Printf(
                    TEXT("ResizeRequired requested %llu bytes per slot, but the current shared-memory budget of %llu bytes is already large enough."),
                    RequiredSlotBytes,
                    CurrentTotalBytes));
        }
        return;
    }

    if (Settings != nullptr)
    {
        Settings->SharedMemoryBytes = static_cast<int64>(ExpandedSharedMemoryBytes);
        Settings->SaveConfig();
    }

    if (IsValid(RetryComponent))
    {
        if (RetryKind == EBridgeManagerRequestKind::RequestInstanceBake)
        {
            PendingInstanceBakeRetryComponents.Add(RetryComponent);
        }
        else
        {
            PendingCookRetryComponents.Add(RetryComponent);
        }
        RetryComponent->SetBridgeStatus(
            EGeometryNodesBridgeComponentStatus::SchemaPending,
            FString::Printf(
                TEXT("Growing shared memory from %llu to %llu bytes. Restarting the global session and retrying the pending bridge request."),
                CurrentTotalBytes,
                ExpandedSharedMemoryBytes));
    }

    bRestoreSourcesAfterReconnect = true;
    RestartSession();
}

FString FGeometryNodesBridgeSessionManager::MakeRequestId()
{
    return FString::Printf(TEXT("Request_%llu"), NextRequestId++);
}

FString FGeometryNodesBridgeSessionManager::ResolveWorkerScriptPath(FString& OutError) const
{
    OutError.Reset();
    const TCHAR* ScriptName = TEXT("geometry_nodes_bridge_server.py");
    const FString Override = GetDefault<UGeometryNodesBridgeSettings>()->WorkerScriptPath.FilePath.TrimStartAndEnd();
    if (!Override.IsEmpty())
    {
        const FString Path = ResolveBridgeFile(Override, ScriptName);
        if (FPaths::FileExists(Path))
        {
            return Path;
        }
        OutError = FString::Printf(TEXT("Bridge Worker Script Path does not exist: %s. Clear it to use the bundled worker."), *Path);
        return FString();
    }

    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("GeometryNodesBridge"));
    if (!Plugin.IsValid())
    {
        OutError = TEXT("Cannot locate the GeometryNodesBridge plugin directory.");
        return FString();
    }

    const FString Base = FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir());
    const FString WorkerDirs[] = {
        Base / TEXT("Resources/GeometryNodesBridgeWorker"),
        Base / TEXT("GeometryNodesBridgeWorker"),
        FPaths::GetPath(Base) / TEXT("GeometryNodesBridgeWorker")
    };
    for (const FString& WorkerDir : WorkerDirs)
    {
        const FString Script = FPaths::Combine(WorkerDir, ScriptName);
        if (FPaths::FileExists(Script) && FPaths::FileExists(WorkerDir / TEXT("geometry_nodes_bridge_worker/worker.py")))
        {
            return Script;
        }
    }

    OutError = FString::Printf(
        TEXT("Worker missing or incomplete. Copy GeometryNodesBridgeWorker beside %s or set Bridge Worker Script Path in Geometry Nodes Bridge settings."),
        *Base);
    return FString();
}
