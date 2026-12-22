namespace
{
    constexpr TCHAR RequestIdFieldName[] = TEXT("request_id");
    constexpr TCHAR SourceHandleFieldName[] = TEXT("source_handle");
    constexpr TCHAR BlendFileFieldName[] = TEXT("blend_file");
    constexpr TCHAR TargetIdFieldName[] = TEXT("target_id");
    constexpr TCHAR ComponentHandleFieldName[] = TEXT("component_handle");
    constexpr TCHAR CurveHashFieldName[] = TEXT("curve_hash");
    constexpr TCHAR ForceReloadFieldName[] = TEXT("force_reload");
    constexpr TCHAR CacheKeyDelimiter[] = TEXT("|");
    constexpr TCHAR TimingWorkerTotalFieldName[] = TEXT("timing_worker_total_ms");
    constexpr TCHAR TimingWorkerResolveFieldName[] = TEXT("timing_worker_resolve_ms");
    constexpr TCHAR TimingWorkerInputsFieldName[] = TEXT("timing_worker_inputs_ms");
    constexpr TCHAR TimingWorkerEvalFieldName[] = TEXT("timing_worker_eval_ms");
    constexpr TCHAR TimingWorkerExtractFieldName[] = TEXT("timing_worker_extract_ms");
    constexpr TCHAR TimingWorkerExtractGeometryAccessFieldName[] = TEXT("timing_worker_extract_geometry_access_ms");
    constexpr TCHAR TimingWorkerExtractBuildPartsFieldName[] = TEXT("timing_worker_extract_build_parts_ms");
    constexpr TCHAR TimingWorkerExtractMeshPrepareFieldName[] = TEXT("timing_worker_extract_mesh_prepare_ms");
    constexpr TCHAR TimingWorkerExtractMeshReadFieldName[] = TEXT("timing_worker_extract_mesh_read_ms");
    constexpr TCHAR TimingWorkerExtractMeshExpandFieldName[] = TEXT("timing_worker_extract_mesh_expand_ms");
    constexpr TCHAR TimingWorkerExtractTransformFieldName[] = TEXT("timing_worker_extract_transform_ms");
    constexpr TCHAR TimingWorkerExtractMergeFieldName[] = TEXT("timing_worker_extract_merge_ms");
    constexpr TCHAR TimingWorkerSerializeFieldName[] = TEXT("timing_worker_serialize_ms");
    constexpr TCHAR TimingWorkerSharedWriteFieldName[] = TEXT("timing_worker_shared_write_ms");
    constexpr TCHAR TimingWorkerDescribeTotalFieldName[] = TEXT("timing_worker_describe_total_ms");
    constexpr TCHAR TimingWorkerDescribeResolveFieldName[] = TEXT("timing_worker_describe_resolve_ms");
    constexpr TCHAR TimingWorkerDescribeCapabilitiesFieldName[] = TEXT("timing_worker_describe_capabilities_ms");
    constexpr TCHAR TimingWorkerDescribeGeometryInputsFieldName[] = TEXT("timing_worker_describe_geometry_inputs_ms");
    constexpr TCHAR TimingWorkerDescribeSchemaFieldName[] = TEXT("timing_worker_describe_schema_ms");
    constexpr TCHAR TimingWorkerDescribeCacheHitFieldName[] = TEXT("timing_worker_describe_cache_hit");
    constexpr TCHAR TimingHistoryFileName[] = TEXT("GeometryNodesBridgeTimingHistory.csv");

    TAutoConsoleVariable<int32> CVarGeometryNodesBridgeLogCookTimings(
        TEXT("blenderbridge.LogCookTimings"),
        0,
        TEXT("Logs per-request timing breakdowns for Geometry Nodes Bridge cook and instance-bake requests."),
        ECVF_Default);

    struct FBridgeWorkerTimingBreakdown
    {
        double TotalMs = -1.0;
        double ResolveMs = -1.0;
        double InputsMs = -1.0;
        double EvalMs = -1.0;
        double ExtractMs = -1.0;
        double ExtractGeometryAccessMs = -1.0;
        double ExtractBuildPartsMs = -1.0;
        double ExtractMeshPrepareMs = -1.0;
        double ExtractMeshReadMs = -1.0;
        double ExtractMeshExpandMs = -1.0;
        double ExtractTransformMs = -1.0;
        double ExtractMergeMs = -1.0;
        double SerializeMs = -1.0;
        double SharedWriteMs = -1.0;
    };

    struct FBridgeDescribeTimingBreakdown
    {
        double TotalMs = -1.0;
        double ResolveMs = -1.0;
        double CapabilitiesMs = -1.0;
        double GeometryInputsMs = -1.0;
        double SchemaMs = -1.0;
        bool bCacheHit = false;
        bool bHasCacheHit = false;
    };

    struct FBridgeTimingHistoryRow
    {
        FString TimestampUtc;
        FString Kind;
        bool bCacheHit = false;
        FString RunLabel;
        FString ScenarioId;
        int32 IterationIndex = INDEX_NONE;
        FString ActionKind;
        FString RequestId;
        FString ActorName;
        FString TargetId;
        FString Result;
        double TotalToVisibleMs = -1.0;
        double TotalToFinishMs = -1.0;
        double ResponseWaitMs = -1.0;
        double WorkerTotalMs = -1.0;
        double WorkerResolveMs = -1.0;
        double WorkerInputsMs = -1.0;
        double WorkerEvalMs = -1.0;
        double WorkerExtractMs = -1.0;
        double ExtractGeometryAccessMs = -1.0;
        double ExtractBuildPartsMs = -1.0;
        double ExtractMeshPrepareMs = -1.0;
        double ExtractMeshReadMs = -1.0;
        double ExtractMeshExpandMs = -1.0;
        double ExtractTransformMs = -1.0;
        double ExtractMergeMs = -1.0;
        double WorkerSerializeMs = -1.0;
        double WorkerSharedWriteMs = -1.0;
        double ReadDecodeMs = -1.0;
        double PreviewApplyMs = -1.0;
        double BakeExecuteMs = -1.0;
        double OverheadMs = -1.0;
    };

    bool ShouldLogCookTimings()
    {
        static bool bInitializedFromCommandLine = false;
        static bool bCommandLineOverrideEnabled = false;
        static bool bAutomationRunEnabled = false;

        if (!bInitializedFromCommandLine)
        {
            bInitializedFromCommandLine = true;
            const FString CommandLine = FCommandLine::Get();

            FString ExplicitValue;
            if (FParse::Value(FCommandLine::Get(), TEXT("GeometryNodesBridgeLogCookTimings="), ExplicitValue))
            {
                ExplicitValue.TrimQuotesInline();
                bCommandLineOverrideEnabled =
                    ExplicitValue == TEXT("1") ||
                    ExplicitValue.Equals(TEXT("true"), ESearchCase::IgnoreCase) ||
                    ExplicitValue.Equals(TEXT("yes"), ESearchCase::IgnoreCase) ||
                    ExplicitValue.Equals(TEXT("on"), ESearchCase::IgnoreCase);
            }
            else if (FParse::Param(FCommandLine::Get(), TEXT("GeometryNodesBridgeLogCookTimings")))
            {
                bCommandLineOverrideEnabled = true;
            }
            else if (CommandLine.Contains(TEXT("GeometryNodesBridgeLogCookTimings"), ESearchCase::IgnoreCase))
            {
                bCommandLineOverrideEnabled = !CommandLine.Contains(TEXT("GeometryNodesBridgeLogCookTimings=0"), ESearchCase::IgnoreCase);
            }

            FString AutomationRunLabel;
            if (FParse::Value(FCommandLine::Get(), TEXT("GeometryNodesBridgeAutomationRunLabel="), AutomationRunLabel))
            {
                AutomationRunLabel.TrimQuotesInline();
                bAutomationRunEnabled = !AutomationRunLabel.IsEmpty();
            }
            else
            {
                bAutomationRunEnabled = CommandLine.Contains(TEXT("GeometryNodesBridgeAutomationRunLabel="), ESearchCase::IgnoreCase);
            }
        }

        return bAutomationRunEnabled || bCommandLineOverrideEnabled || CVarGeometryNodesBridgeLogCookTimings.GetValueOnGameThread() != 0;
    }

    bool TryGetTimingFieldMs(const TSharedPtr<FJsonObject>& Payload, const TCHAR* FieldName, double& OutValueMs)
    {
        OutValueMs = -1.0;
        return Payload.IsValid() && Payload->TryGetNumberField(FieldName, OutValueMs);
    }

    void ParseWorkerTimingBreakdown(const TSharedPtr<FJsonObject>& Payload, FBridgeWorkerTimingBreakdown& OutTimings)
    {
        TryGetTimingFieldMs(Payload, TimingWorkerTotalFieldName, OutTimings.TotalMs);
        TryGetTimingFieldMs(Payload, TimingWorkerResolveFieldName, OutTimings.ResolveMs);
        TryGetTimingFieldMs(Payload, TimingWorkerInputsFieldName, OutTimings.InputsMs);
        TryGetTimingFieldMs(Payload, TimingWorkerEvalFieldName, OutTimings.EvalMs);
        TryGetTimingFieldMs(Payload, TimingWorkerExtractFieldName, OutTimings.ExtractMs);
        TryGetTimingFieldMs(Payload, TimingWorkerExtractGeometryAccessFieldName, OutTimings.ExtractGeometryAccessMs);
        TryGetTimingFieldMs(Payload, TimingWorkerExtractBuildPartsFieldName, OutTimings.ExtractBuildPartsMs);
        TryGetTimingFieldMs(Payload, TimingWorkerExtractMeshPrepareFieldName, OutTimings.ExtractMeshPrepareMs);
        TryGetTimingFieldMs(Payload, TimingWorkerExtractMeshReadFieldName, OutTimings.ExtractMeshReadMs);
        TryGetTimingFieldMs(Payload, TimingWorkerExtractMeshExpandFieldName, OutTimings.ExtractMeshExpandMs);
        TryGetTimingFieldMs(Payload, TimingWorkerExtractTransformFieldName, OutTimings.ExtractTransformMs);
        TryGetTimingFieldMs(Payload, TimingWorkerExtractMergeFieldName, OutTimings.ExtractMergeMs);
        TryGetTimingFieldMs(Payload, TimingWorkerSerializeFieldName, OutTimings.SerializeMs);
        TryGetTimingFieldMs(Payload, TimingWorkerSharedWriteFieldName, OutTimings.SharedWriteMs);
    }

    void ParseDescribeTimingBreakdown(const TSharedPtr<FJsonObject>& Payload, FBridgeDescribeTimingBreakdown& OutTimings)
    {
        TryGetTimingFieldMs(Payload, TimingWorkerDescribeTotalFieldName, OutTimings.TotalMs);
        TryGetTimingFieldMs(Payload, TimingWorkerDescribeResolveFieldName, OutTimings.ResolveMs);
        TryGetTimingFieldMs(Payload, TimingWorkerDescribeCapabilitiesFieldName, OutTimings.CapabilitiesMs);
        TryGetTimingFieldMs(Payload, TimingWorkerDescribeGeometryInputsFieldName, OutTimings.GeometryInputsMs);
        TryGetTimingFieldMs(Payload, TimingWorkerDescribeSchemaFieldName, OutTimings.SchemaMs);
        OutTimings.bHasCacheHit =
            Payload.IsValid() && Payload->TryGetBoolField(TimingWorkerDescribeCacheHitFieldName, OutTimings.bCacheHit);
    }

    void PopulateTimingHistoryMetadataFromComponent(const UGeometryNodesBridgeComponent* Component, FBridgeTimingHistoryRow& OutRow)
    {
        if (Component == nullptr)
        {
            return;
        }

        OutRow.RunLabel = Component->GetAutomationRunLabel();
        OutRow.ScenarioId = Component->GetAutomationScenarioId();
        OutRow.IterationIndex = Component->GetAutomationIterationIndex();
        OutRow.ActionKind = Component->GetAutomationActionKind();
    }

    FString FormatTimingMs(const double TimingMs)
    {
        return TimingMs >= 0.0
            ? FString::Printf(TEXT("%.2fms"), TimingMs)
            : FString(TEXT("n/a"));
    }

    FString FormatTimingCsvValue(const double TimingMs)
    {
        return TimingMs >= 0.0
            ? FString::Printf(TEXT("%.3f"), TimingMs)
            : FString();
    }

    FString EscapeCsvField(FString Value)
    {
        const bool bNeedsQuotes =
            Value.Contains(TEXT(",")) ||
            Value.Contains(TEXT("\"")) ||
            Value.Contains(TEXT("\n")) ||
            Value.Contains(TEXT("\r"));

        Value.ReplaceInline(TEXT("\""), TEXT("\"\""));
        return bNeedsQuotes ? FString::Printf(TEXT("\"%s\""), *Value) : Value;
    }

    FString GetTimingHistoryFilePath()
    {
        FString OutputDirectory;
        if (const UGeometryNodesBridgeSettings* Settings = GetDefault<UGeometryNodesBridgeSettings>())
        {
            OutputDirectory = Settings->TimingHistoryOutputDirectory.Path;
        }

        if (OutputDirectory.IsEmpty())
        {
            OutputDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
        }
        else
        {
            OutputDirectory = FPaths::ConvertRelativePathToFull(OutputDirectory);
        }

        FPaths::NormalizeDirectoryName(OutputDirectory);
        return FPaths::Combine(OutputDirectory, TimingHistoryFileName);
    }

    void AppendTimingHistoryRow(const FBridgeTimingHistoryRow& Row)
    {
        const FString FilePath = GetTimingHistoryFilePath();
        IFileManager::Get().MakeDirectory(*FPaths::GetPath(FilePath), true);
        const FString Header =
            TEXT("timestamp_utc,kind,cache_hit,run_label,scenario_id,iteration_index,action_kind,request_id,actor,target,result,total_to_visible_ms,total_to_finish_ms,response_wait_ms,")
            TEXT("worker_total_ms,worker_resolve_ms,worker_inputs_ms,worker_eval_ms,worker_extract_ms,")
            TEXT("extract_geometry_access_ms,extract_build_parts_ms,extract_mesh_prepare_ms,extract_mesh_read_ms,")
            TEXT("extract_mesh_expand_ms,extract_transform_ms,extract_merge_ms,worker_serialize_ms,worker_shared_write_ms,")
            TEXT("read_decode_ms,preview_apply_ms,bake_execute_ms,overhead_ms");

        bool bFileExists = IFileManager::Get().FileExists(*FilePath);
        if (bFileExists)
        {
            FString ExistingContents;
            if (FFileHelper::LoadFileToString(ExistingContents, *FilePath))
            {
                FString ExistingHeader;
                if (ExistingContents.Split(TEXT("\n"), &ExistingHeader, nullptr))
                {
                    ExistingHeader.TrimEndInline();
                    if (ExistingHeader != Header)
                    {
                        const FString LegacyFilePath = FPaths::Combine(
                            FPaths::GetPath(FilePath),
                            FString::Printf(
                                TEXT("GeometryNodesBridgeTimingHistory_Legacy_%s.csv"),
                                *FDateTime::UtcNow().ToString(TEXT("%Y%m%dT%H%M%SZ"))));
                        if (IFileManager::Get().Move(*LegacyFilePath, *FilePath, true, true))
                        {
                            UE_LOG(LogGeometryNodesBridge, Warning, TEXT("Moved legacy timing history to %s due to a CSV schema change."), *LegacyFilePath);
                            bFileExists = false;
                        }
                    }
                }
            }
        }

        TArray<FString> Columns;
        Columns.Reserve(32);
        Columns.Add(EscapeCsvField(Row.TimestampUtc));
        Columns.Add(EscapeCsvField(Row.Kind));
        Columns.Add(Row.bCacheHit ? TEXT("true") : TEXT("false"));
        Columns.Add(EscapeCsvField(Row.RunLabel));
        Columns.Add(EscapeCsvField(Row.ScenarioId));
        Columns.Add(Row.IterationIndex >= 0 ? LexToString(Row.IterationIndex) : FString());
        Columns.Add(EscapeCsvField(Row.ActionKind));
        Columns.Add(EscapeCsvField(Row.RequestId));
        Columns.Add(EscapeCsvField(Row.ActorName));
        Columns.Add(EscapeCsvField(Row.TargetId));
        Columns.Add(EscapeCsvField(Row.Result));
        Columns.Add(FormatTimingCsvValue(Row.TotalToVisibleMs));
        Columns.Add(FormatTimingCsvValue(Row.TotalToFinishMs));
        Columns.Add(FormatTimingCsvValue(Row.ResponseWaitMs));
        Columns.Add(FormatTimingCsvValue(Row.WorkerTotalMs));
        Columns.Add(FormatTimingCsvValue(Row.WorkerResolveMs));
        Columns.Add(FormatTimingCsvValue(Row.WorkerInputsMs));
        Columns.Add(FormatTimingCsvValue(Row.WorkerEvalMs));
        Columns.Add(FormatTimingCsvValue(Row.WorkerExtractMs));
        Columns.Add(FormatTimingCsvValue(Row.ExtractGeometryAccessMs));
        Columns.Add(FormatTimingCsvValue(Row.ExtractBuildPartsMs));
        Columns.Add(FormatTimingCsvValue(Row.ExtractMeshPrepareMs));
        Columns.Add(FormatTimingCsvValue(Row.ExtractMeshReadMs));
        Columns.Add(FormatTimingCsvValue(Row.ExtractMeshExpandMs));
        Columns.Add(FormatTimingCsvValue(Row.ExtractTransformMs));
        Columns.Add(FormatTimingCsvValue(Row.ExtractMergeMs));
        Columns.Add(FormatTimingCsvValue(Row.WorkerSerializeMs));
        Columns.Add(FormatTimingCsvValue(Row.WorkerSharedWriteMs));
        Columns.Add(FormatTimingCsvValue(Row.ReadDecodeMs));
        Columns.Add(FormatTimingCsvValue(Row.PreviewApplyMs));
        Columns.Add(FormatTimingCsvValue(Row.BakeExecuteMs));
        Columns.Add(FormatTimingCsvValue(Row.OverheadMs));
        const FString RowLine = FString::Join(Columns, TEXT(","));
        const FString FileContents = bFileExists
            ? FString::Printf(TEXT("%s%s"), *RowLine, LINE_TERMINATOR)
            : FString::Printf(TEXT("%s%s%s%s"), *Header, LINE_TERMINATOR, *RowLine, LINE_TERMINATOR);

        if (!FFileHelper::SaveStringToFile(
                FileContents,
                *FilePath,
                FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
                &IFileManager::Get(),
                FILEWRITE_Append))
        {
            UE_LOG(LogGeometryNodesBridge, Warning, TEXT("Failed to append timing history to %s"), *FilePath);
        }
    }

    uint64 ComputeExpandedSharedMemoryBytes(const uint64 CurrentTotalBytes, const uint64 RequiredSlotBytes)
    {
        const uint64 MinRequiredTotalBytes = sizeof(FBridgeSharedHeader) + (RequiredSlotBytes * GeometryNodesBridge::SharedSlotCount);
        uint64 ExpandedBytes = FMath::Max(CurrentTotalBytes, GeometryNodesBridge::DefaultSharedMemoryBytes);

        while (ExpandedBytes < MinRequiredTotalBytes)
        {
            ExpandedBytes *= 2ull;
        }

        return ExpandedBytes;
    }

    template <typename CallbackType>
    void ForEachBridgeComponent(const CallbackType& Callback)
    {
        for (TObjectIterator<UGeometryNodesBridgeComponent> It; It; ++It)
        {
            UGeometryNodesBridgeComponent* Component = *It;
            if (!IsValid(Component) || Component->HasAnyFlags(RF_ClassDefaultObject))
            {
                continue;
            }

            const AActor* Owner = Component->GetOwner();
            if (!IsValid(Owner) || Owner->HasAnyFlags(RF_ClassDefaultObject) || Owner->bIsEditorPreviewActor)
            {
                continue;
            }

            const UWorld* World = Owner->GetWorld();
            if (World == nullptr || World->WorldType == EWorldType::EditorPreview || World->WorldType == EWorldType::Inactive)
            {
                continue;
            }

            Callback(Component);
        }
    }

    FString GetComponentBlendFilePath(const UGeometryNodesBridgeComponent* Component)
    {
        if (Component == nullptr || Component->Source == nullptr)
        {
            return FString();
        }

        return FPaths::ConvertRelativePathToFull(Component->Source->BlendFile.FilePath);
    }

    bool TryResolveSourceHandleAndBlendFilePath(
        const UGeometryNodesBridgeSource* Source,
        FString& OutSourceHandle,
        FString& OutBlendFilePath)
    {
        OutSourceHandle.Reset();
        OutBlendFilePath.Reset();

        if (Source == nullptr || Source->BlendFile.FilePath.IsEmpty())
        {
            return false;
        }

        OutBlendFilePath = FPaths::ConvertRelativePathToFull(Source->BlendFile.FilePath);
        FPaths::NormalizeFilename(OutBlendFilePath);
        OutSourceHandle = OutBlendFilePath;
        return !OutSourceHandle.IsEmpty();
    }

    bool TryGetRequestId(const TSharedPtr<FJsonObject>& Payload, FString& OutRequestId)
    {
        OutRequestId.Reset();
        return Payload.IsValid() && Payload->TryGetStringField(RequestIdFieldName, OutRequestId) && !OutRequestId.IsEmpty();
    }

    bool IsRetryComponent(const TArray<TWeakObjectPtr<UGeometryNodesBridgeComponent>>& PendingRetryComponents, const UGeometryNodesBridgeComponent* Component)
    {
        return PendingRetryComponents.ContainsByPredicate([Component](const TWeakObjectPtr<UGeometryNodesBridgeComponent>& Entry)
        {
            return Entry.IsValid() && Entry.Get() == Component;
        });
    }

    bool IsPreviewBridgeComponent(const UGeometryNodesBridgeComponent* Component)
    {
        if (Component == nullptr)
        {
            return false;
        }

        const AActor* Owner = Component->GetOwner();
        if (Owner == nullptr)
        {
            return false;
        }

        if (Owner->bIsEditorPreviewActor)
        {
            return true;
        }

        const UWorld* World = Owner->GetWorld();
        return World != nullptr && (World->WorldType == EWorldType::EditorPreview || World->WorldType == EWorldType::Inactive);
    }

    const TCHAR* BoolToString(const bool bValue)
    {
        return bValue ? TEXT("true") : TEXT("false");
    }

    FString DescribeBridgeComponentForLog(const UGeometryNodesBridgeComponent* Component)
    {
        if (!IsValid(Component))
        {
            return TEXT("<none>");
        }

        const TCHAR* TargetLabel = Component->TargetId.IsEmpty()
            ? TEXT("<none>")
            : *Component->TargetId;
        return FString::Printf(
            TEXT("actor='%s' component='%s' preview=%s target='%s'"),
            *GetNameSafe(Component->GetOwner()),
            *GetNameSafe(Component),
            BoolToString(IsPreviewBridgeComponent(Component)),
            TargetLabel);
    }

    FString MakeTargetSchemaCacheKey(const FString& SourceHandle, const FString& TargetId)
    {
        return FString::Printf(TEXT("%s%s%s"), *SourceHandle, CacheKeyDelimiter, *TargetId);
    }

    bool SerializeJsonObject(const TSharedRef<FJsonObject>& JsonObject, FString& OutSerializedJson)
    {
        OutSerializedJson.Reset();

        using FBridgeCacheJsonWriter = TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>;
        TSharedRef<FBridgeCacheJsonWriter> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&OutSerializedJson);
        return FJsonSerializer::Serialize(JsonObject, Writer);
    }

    TSharedRef<FJsonObject> MakeGeometryRequest(
        const FBridgeGeometryInput& Input,
        const FString& RequestId,
        const FString& ComponentHandle)
    {
        TSharedRef<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(RequestIdFieldName, RequestId);
        Payload->SetStringField(SourceHandleFieldName, Input.SourceHandle);
        Payload->SetStringField(TargetIdFieldName, Input.TargetId);
        if (!ComponentHandle.IsEmpty())
        {
            Payload->SetStringField(ComponentHandleFieldName, ComponentHandle);
        }
        GeometryNodesBridge::AddInputValuesToPayload(Input.Schema, Input.Values, Payload);
        if (Input.PointPositions.IsSet())
        {
            const TArray<FVector>& Points = Input.PointPositions.GetValue();
            static_assert(sizeof(FVector) == 3 * sizeof(double));
            Payload->SetStringField(TEXT("input_points"), Points.IsEmpty() ? FString() :
                FBase64::Encode(reinterpret_cast<const uint8*>(Points.GetData()), static_cast<uint32>(Points.Num() * sizeof(FVector))));
        }
        if (Input.OwnerCurve.IsSet())
        {
            Payload->SetStringField(CurveHashFieldName, Input.CurveHash);
            GeometryNodesBridge::AddCurveOwnerDataToPayload(Input.OwnerCurve.GetValue(), Payload);
        }
        if (!Input.Bindings.IsEmpty())
        {
            GeometryNodesBridge::AddGeometryBindingPayloadsToPayload(Input.Bindings, Payload);
        }
        if (!Input.AssetProxies.IsEmpty())
        {
            // Windows little-endian float32 vectors and 32-bit indices, once per distinct asset.
            const auto Encode = [](const auto& Buffer)
            {
                return FBase64::Encode(reinterpret_cast<const uint8*>(Buffer.GetData()), static_cast<uint32>(Buffer.Num() * sizeof(Buffer[0])));
            };
            TSharedRef<FJsonObject> Proxies = MakeShared<FJsonObject>();
            for (const auto& Entry : Input.AssetProxies)
            {
                const FBridgeAssetProxy& Proxy = Entry.Value;
                TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
                Object->SetStringField(TEXT("positions"), Encode(Proxy.Positions));
                Object->SetStringField(TEXT("uv0"), Encode(Proxy.UV0));
                Object->SetStringField(TEXT("indices"), Encode(Proxy.Indices));
                Object->SetStringField(TEXT("triangle_slots"), Encode(Proxy.TriangleSlots));
                TArray<TSharedPtr<FJsonValue>> Names;
                for (const FString& Name : Proxy.SlotNames)
                {
                    Names.Add(MakeShared<FJsonValueString>(Name));
                }
                Object->SetArrayField(TEXT("slot_names"), Names);
                Proxies->SetObjectField(Entry.Key, Object);
            }
            Payload->SetObjectField(TEXT("asset_proxies"), Proxies);
        }
        return Payload;
    }

    FString ResolveBridgeFile(const FString& Path, const TCHAR* DefaultFilename)
    {
        const FString ProjectDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
        FString FullPath = FPaths::ConvertRelativePathToFull(ProjectDir, Path);
        if (FPaths::DirectoryExists(FullPath))
        {
            FullPath = FPaths::Combine(FullPath, DefaultFilename);
        }
        return FullPath;
    }

#if PLATFORM_WINDOWS
    // GetFileVersion packs major, minor, patch and revision into four 16-bit words.
    constexpr uint64 MinimumBlenderVersion = (5ull << 48) | (2ull << 32);

    void AddSteamLibraries(const FString& SteamRoot, TArray<FString>& Libraries)
    {
        Libraries.AddUnique(SteamRoot);

        // Steam stores secondary library roots as quoted, escaped "path" entries.
        TArray<FString> Lines;
        const FString LibraryFile = SteamRoot / TEXT("steamapps/libraryfolders.vdf");
        if (!FPaths::FileExists(LibraryFile) || !FFileHelper::LoadFileToStringArray(Lines, *LibraryFile))
        {
            return;
        }

        for (const FString& Line : Lines)
        {
            const TCHAR* Cursor = *Line;
            FString Key;
            FString Library;
            if (FParse::Token(Cursor, Key, false) && Key == TEXT("path") && FParse::Token(Cursor, Library, false))
            {
                Library.ReplaceInline(TEXT("\\\\"), TEXT("\\"));
                FPaths::NormalizeDirectoryName(Library);
                if (!Library.IsEmpty() && !FPaths::IsRelative(Library))
                {
                    Libraries.AddUnique(Library);
                }
            }
        }
    }

    FString FindDefaultBlenderExecutable()
    {
        // Prefer the project's pinned Blender even if a newer system installation exists.
        const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("GeometryNodesBridge"));
        if (Plugin.IsValid())
        {
            const FString Bundled = FPaths::ConvertRelativePathToFull(
                Plugin->GetBaseDir() / TEXT("ThirdParty/Blender/Win64/blender.exe"));
            if (FPaths::FileExists(Bundled))
            {
                if (FWindowsPlatformMisc::GetFileVersion(Bundled) >= MinimumBlenderVersion)
                {
                    return Bundled;
                }
                UE_LOG(LogGeometryNodesBridge, Warning,
                    TEXT("Cannot verify bundled Blender as 5.2 or newer at %s. Checking system installations."), *Bundled);
            }
        }

        TArray<FString> SteamRoots;
        FString SteamPath;
        if (FWindowsPlatformMisc::QueryRegKey(HKEY_CURRENT_USER, TEXT("Software\\Valve\\Steam"), TEXT("SteamPath"), SteamPath))
        {
            SteamRoots.Add(SteamPath);
        }
        if (FWindowsPlatformMisc::QueryRegKey(HKEY_LOCAL_MACHINE, TEXT("Software\\Valve\\Steam"), TEXT("InstallPath"), SteamPath))
        {
            SteamRoots.Add(SteamPath);
        }
        const FString ProgramFilesX86 = FPlatformMisc::GetEnvironmentVariable(TEXT("ProgramFiles(x86)"));
        if (!ProgramFilesX86.IsEmpty())
        {
            SteamRoots.Add(ProgramFilesX86 / TEXT("Steam"));
        }

        TArray<FString> Libraries;
        for (FString& Root : SteamRoots)
        {
            FPaths::NormalizeDirectoryName(Root);
            if (!Root.IsEmpty() && !FPaths::IsRelative(Root) && !Libraries.Contains(Root))
            {
                AddSteamLibraries(Root, Libraries);
            }
        }

        TArray<FString> Candidates;
        for (const FString& Library : Libraries)
        {
            Candidates.Add(Library / TEXT("steamapps/common/Blender/blender.exe"));
        }

        const FString ProgramFiles = FPlatformMisc::GetEnvironmentVariable(TEXT("ProgramFiles"));
        if (!ProgramFiles.IsEmpty())
        {
            const FString Base = ProgramFiles / TEXT("Blender Foundation");
            TArray<FString> Directories;
            IFileManager::Get().FindFiles(Directories, *(Base / TEXT("Blender *")), false, true);
            for (const FString& Directory : Directories)
            {
                Candidates.Add(FPaths::Combine(Base, Directory, TEXT("blender.exe")));
            }
        }

        FString BestPath;
        uint64 BestVersion = 0;
        for (const FString& Candidate : Candidates)
        {
            if (FPaths::FileExists(Candidate))
            {
                const uint64 Version = FWindowsPlatformMisc::GetFileVersion(Candidate);
                if (Version >= MinimumBlenderVersion && Version > BestVersion)
                {
                    BestVersion = Version;
                    BestPath = Candidate;
                }
            }
        }
        return BestPath;
    }
#endif

    FString ResolveBlenderExecutablePath(const UGeometryNodesBridgeSettings* Settings, FString& OutError)
    {
        OutError.Reset();
        const FString Override = Settings->BlenderExecutablePath.FilePath.TrimStartAndEnd();
        if (!Override.IsEmpty())
        {
            const FString Path = ResolveBridgeFile(Override, TEXT("blender.exe"));
            if (!FPaths::FileExists(Path))
            {
                OutError = FString::Printf(TEXT("Blender Executable Path does not exist: %s. Clear it to auto-detect Blender."), *Path);
                return FString();
            }
#if PLATFORM_WINDOWS
            const uint64 Version = FWindowsPlatformMisc::GetFileVersion(Path);
            if (Version != 0 && Version < MinimumBlenderVersion)
            {
                OutError = FString::Printf(TEXT("Blender 5.2 or newer is required. Check Blender Executable Path: %s"), *Path);
                return FString();
            }
#endif
            return Path;
        }

#if PLATFORM_WINDOWS
        const FString Detected = FindDefaultBlenderExecutable();
        if (!Detected.IsEmpty())
        {
            return Detected;
        }
#endif
        OutError = TEXT("Blender 5.2+ was not found in the plugin's ThirdParty/Blender/Win64 folder, Steam libraries or Blender Foundation installations. Set Blender Executable Path in Geometry Nodes Bridge settings.");
        return FString();
    }

    bool IsEditorBridgeSupported()
    {
        return GIsEditor;
    }

    void SetEditorOnlyUnsupported(UGeometryNodesBridgeComponent* Component)
    {
        if (IsValid(Component))
        {
            Component->ComponentStatus = EGeometryNodesBridgeComponentStatus::Error;
            Component->LastStatusMessage = TEXT("Geometry Nodes Bridge shared sessions are only supported in the Unreal Editor.");
        }
    }
}

