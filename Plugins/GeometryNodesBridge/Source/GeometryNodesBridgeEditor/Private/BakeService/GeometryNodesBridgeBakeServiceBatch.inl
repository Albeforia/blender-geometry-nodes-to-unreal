struct FGeometryNodesBridgeBakeService::FBatch : TSharedFromThis<FBatch>
{
    TWeakObjectPtr<UWorld> World;
    TArray<TWeakObjectPtr<AGeometryNodesBridgeActor>> Actors;
    TWeakPtr<SNotificationItem> Progress;
    FBridgeEvaluationHandle Pending;
    FString InputKey;
    FString ActorPath;
    EGeometryNodesBridgeBakeOutputMode Mode = EGeometryNodesBridgeBakeOutputMode::StaticMesh;
    int32 Index = 0;
    int32 Failed = 0;

    void Start(UWorld* EditorWorld)
    {
        World = EditorWorld;
        TArray<ULevel*> Levels = EditorWorld->GetLevels();
        for (ULevelStreaming* Streaming : EditorWorld->GetStreamingLevels())
        {
            if (Streaming && Streaming->GetLoadedLevel())
            {
                Levels.AddUnique(Streaming->GetLoadedLevel());
            }
        }

        TSet<FSoftObjectPath> Outputs;
        TSet<FString> MeshFolders;
        for (ULevel* Level : Levels)
        {
            if (!IsValid(Level))
            {
                continue;
            }
            for (AActor* Actor : Level->Actors)
            {
                auto* Bridge = Cast<AGeometryNodesBridgeActor>(Actor);
                if (!IsValid(Bridge) || Bridge->HasAnyFlags(RF_Transient) || Bridge->bIsEditorPreviewActor)
                {
                    continue;
                }

                // Duplicated actors can retain the same output reference or sanitized asset path.
                UGeometryNodesBridgeComponent* Component = Bridge->GetBridgeComponent();
                if (!IsValid(Component))
                {
                    UE_LOG(LogGeometryNodesBridgeBake, Error, TEXT("Missing Bridge component on '%s'."), *Bridge->GetPathName());
                    Finish(TEXT("Bake All stopped. Missing component. See Output Log."), false);
                    return;
                }
                const FSoftObjectPath Output = Component->BakedActor.ToSoftObjectPath();
                const FString Folder = BuildBakeFolderPath(Component).ToLower();
                const bool bStatic = Component->BakeOutputMode == EGeometryNodesBridgeBakeOutputMode::StaticMesh;
                if ((Output.IsValid() && Outputs.Contains(Output)) || (bStatic && MeshFolders.Contains(Folder)))
                {
                    UE_LOG(LogGeometryNodesBridgeBake, Error,
                        TEXT("Bake All stopped. '%s' shares a baked actor or mesh path with another Bridge actor. Resolve the duplicate before baking."),
                        *Bridge->GetPathName());
                    Finish(TEXT("Bake All stopped. Duplicate output. See Output Log."), false);
                    return;
                }
                if (Output.IsValid())
                {
                    Outputs.Add(Output);
                }
                if (bStatic)
                {
                    MeshFolders.Add(Folder);
                }
                Actors.Add(Bridge);
            }
        }

        if (Actors.IsEmpty())
        {
            Finish(TEXT("No Bridge actors in the loaded levels."), true);
            return;
        }

        FNotificationInfo Info(FText::FromString(TEXT("Baking Bridge actors")));
        Info.bFireAndForget = false;
        Info.bUseSuccessFailIcons = true;
        Progress = FSlateNotificationManager::Get().AddNotification(Info);
        Next();
    }

    bool IsCurrentWorld() const
    {
        return World.IsValid() && GEditor && !GEditor->PlayWorld && GEditor->GetEditorWorldContext().World() == World.Get();
    }

    void Next()
    {
        while (Index < Actors.Num())
        {
            if (!IsCurrentWorld())
            {
                Finish(TEXT("Bake All stopped because the editor world changed."), false);
                return;
            }

            AGeometryNodesBridgeActor* Actor = Actors[Index++].Get();
            ActorPath = GetPathNameSafe(Actor);
            if (!Actor || Actor->GetWorld() != World.Get() || FLevelUtils::IsLevelLocked(Actor))
            {
                Fail(TEXT("Actor unavailable or level locked."));
                continue;
            }
            if (TSharedPtr<SNotificationItem> Item = Progress.Pin())
            {
                Item->SetText(FText::FromString(FString::Printf(TEXT("Baking %d of %d   %s"), Index, Actors.Num(), *Actor->GetActorLabel())));
                Item->SetCompletionState(SNotificationItem::CS_Pending);
            }

            UGeometryNodesBridgeComponent* Component = Actor->GetBridgeComponent();
            if (!IsValid(Component) || Component->TargetId.IsEmpty() || Component->SchemaTargetId != Component->TargetId)
            {
                Fail(TEXT("Choose a target and refresh its input schema before baking."));
                continue;
            }

            // Always evaluate a fresh snapshot. A previous preview may be stale or absent.
            FBridgeEvaluationRequest Request;
            FString Error;
            if (!FGeometryNodesBridgeSessionManager::BuildGeometryInput(*Component, Request.Input, InputKey, Error))
            {
                Fail(Error);
                continue;
            }
            Request.BlendFilePath = Request.Input.SourceHandle;
            Mode = Component->BakeOutputMode;
            Request.RequestedOutputs = Mode == EGeometryNodesBridgeBakeOutputMode::StaticMesh
                ? EBridgeEvaluationOutputs::Mesh : EBridgeEvaluationOutputs::Instances;
            Pending = FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().EvaluateGeometry(
                Request, FOnBridgeEvaluationComplete::CreateSP(AsShared(), &FBatch::OnEvaluated));
            if (Pending.IsValid())
            {
                return;
            }
            Fail(TEXT("Could not queue Blender evaluation."));
        }

        const FString Summary = FString::Printf(TEXT("Bake All finished. %d baked, %d failed. %s"),
            Actors.Num() - Failed, Failed, Failed ? TEXT("See Output Log.") : TEXT("Save All before packaging."));
        Finish(Summary, Failed == 0);
    }

    void OnEvaluated(const FBridgeEvaluationResult& Result)
    {
        Pending = {};
        AGeometryNodesBridgeActor* Actor = Actors[Index - 1].Get();
        UGeometryNodesBridgeComponent* Component = Actor ? Actor->GetBridgeComponent() : nullptr;
        FBridgeGeometryInput Current;
        FString CurrentKey;
        FString Error;
        if (!Result.Succeeded() || !Result.Output)
        {
            Fail(Result.Error);
        }
        else if (!IsCurrentWorld() || !IsValid(Component) || Actor->GetWorld() != World.Get()
            || FLevelUtils::IsLevelLocked(Actor) || Component->BakeOutputMode != Mode
            || !FGeometryNodesBridgeSessionManager::BuildGeometryInput(*Component, Current, CurrentKey, Error, false)
            || CurrentKey != InputKey)
        {
            Fail(TEXT("Actor or inputs changed during evaluation. Bake again."));
        }
        else if (!BakeOutput(Component, Result.Output.Get()))
        {
            Fail(Component->LastStatusMessage);
        }
        Next();
    }

    void Fail(const FString& Reason)
    {
        ++Failed;
        UE_LOG(LogGeometryNodesBridgeBake, Error, TEXT("Bake All failed for '%s'. %s"), *ActorPath, *Reason);
    }

    void Finish(const FString& Message, bool bSuccess)
    {
        UE_LOG(LogGeometryNodesBridgeBake, Display, TEXT("%s"), *Message);
        TSharedPtr<SNotificationItem> Item = Progress.Pin();
        if (!Item)
        {
            Item = FSlateNotificationManager::Get().AddNotification(FNotificationInfo(FText::FromString(Message)));
        }
        if (Item)
        {
            Item->SetText(FText::FromString(Message));
            Item->SetCompletionState(bSuccess ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
            Item->ExpireAndFadeout();
        }
        ActiveBatch.Reset();
    }
};

TSharedPtr<FGeometryNodesBridgeBakeService::FBatch> FGeometryNodesBridgeBakeService::ActiveBatch;

bool FGeometryNodesBridgeBakeService::CanBakeAll()
{
    return !ActiveBatch && GEditor && !GEditor->PlayWorld && GEditor->GetEditorWorldContext().World();
}

void FGeometryNodesBridgeBakeService::BakeAll()
{
    if (CanBakeAll())
    {
        const TSharedRef<FBatch> Batch = MakeShared<FBatch>();
        ActiveBatch = Batch;
        Batch->Start(GEditor->GetEditorWorldContext().World());
    }
}

void FGeometryNodesBridgeBakeService::CancelBakeAll()
{
    if (!ActiveBatch)
    {
        return;
    }
    if (ActiveBatch->Pending.IsValid() && FModuleManager::Get().IsModuleLoaded(TEXT("GeometryNodesBridgeRuntime")))
    {
        FGeometryNodesBridgeRuntimeModule::Get().GetSessionManager().CancelEvaluation(ActiveBatch->Pending);
    }
    if (TSharedPtr<SNotificationItem> Item = ActiveBatch->Progress.Pin())
    {
        Item->ExpireAndFadeout();
    }
    ActiveBatch.Reset();
}
