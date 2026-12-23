void FGeometryNodesBridgeSessionManager::StartSessionInternal()
{
    const UGeometryNodesBridgeSettings* Settings = GetDefault<UGeometryNodesBridgeSettings>();
    FGeometryNodesBridgeWorkerConfig Config;
    FString Error;
    Config.WorkerScriptPath = ResolveWorkerScriptPath(Error);
    if (!Config.WorkerScriptPath.IsEmpty())
    {
        Config.BlenderExecutablePath = ResolveBlenderExecutablePath(Settings, Error);
    }
    if (Config.WorkerScriptPath.IsEmpty() || Config.BlenderExecutablePath.IsEmpty())
    {
        LastSessionMessage = Error;
        UE_LOG(LogGeometryNodesBridge, Error, TEXT("%s"), *Error);
        SessionState = EGeometryNodesBridgeConnectionState::Error;
        RefreshAllComponentConnectionStates();
        return;
    }

    UE_LOG(LogGeometryNodesBridge, Log, TEXT("Blender executable: %s"), *Config.BlenderExecutablePath);
    UE_LOG(LogGeometryNodesBridge, Log, TEXT("Bridge worker: %s"), *Config.WorkerScriptPath);
    Config.SharedMemoryBytes = static_cast<uint64>(
        FMath::Max<int64>(Settings->SharedMemoryBytes, static_cast<int64>(GeometryNodesBridge::DefaultSharedMemoryBytes)));

    Session = MakeShared<FGeometryNodesBridgeWorkerSession>();
    Session->OnStateChanged.AddRaw(this, &FGeometryNodesBridgeSessionManager::HandleSessionStateChanged);
    Session->OnMessageReceived.AddRaw(this, &FGeometryNodesBridgeSessionManager::HandleSessionMessageReceived);
    Session->OnLogMessage.AddRaw(this, &FGeometryNodesBridgeSessionManager::HandleSessionLogMessage);
    if (!Session->Start(Config))
    {
        Session->OnStateChanged.RemoveAll(this);
        Session->OnMessageReceived.RemoveAll(this);
        Session->OnLogMessage.RemoveAll(this);
        Session.Reset();
        SessionState = EGeometryNodesBridgeConnectionState::Error;
        LastSessionMessage = TEXT("Failed to start the global Blender session.");
        RefreshAllComponentConnectionStates();
        return;
    }

    SessionState = EGeometryNodesBridgeConnectionState::Launching;
    LastSessionMessage = TEXT("Launching global Blender session.");
    RefreshAllComponentConnectionStates();
}

void FGeometryNodesBridgeSessionManager::HandleSessionStateChanged(const EGeometryNodesBridgeConnectionState NewState)
{
    SessionState = NewState;

    switch (NewState)
    {
    case EGeometryNodesBridgeConnectionState::Connected:
        LastSessionMessage = TEXT("Global Blender session connected.");
        break;
    case EGeometryNodesBridgeConnectionState::Launching:
        LastSessionMessage = TEXT("Launching global Blender session.");
        break;
    case EGeometryNodesBridgeConnectionState::Disconnected:
        LastSessionMessage = TEXT("Global Blender session disconnected.");
        break;
    case EGeometryNodesBridgeConnectionState::Error:
        LastSessionMessage = TEXT("Global Blender session encountered an error.");
        break;
    default:
        break;
    }

    RefreshAllComponentConnectionStates();

    if (NewState == EGeometryNodesBridgeConnectionState::Error || NewState == EGeometryNodesBridgeConnectionState::Disconnected)
    {
        FailPendingEvaluations(LastSessionMessage);
    }

    if (NewState == EGeometryNodesBridgeConnectionState::Connected && bRestoreSourcesAfterReconnect)
    {
        bRestoreSourcesAfterReconnect = false;

        TSet<const UGeometryNodesBridgeSource*> SourcesToRestore;
        ForEachBridgeComponent([&SourcesToRestore](UGeometryNodesBridgeComponent* Component)
        {
            if (Component->Source && Component->Source->HasEmbeddedBlend())
            {
                SourcesToRestore.Add(Component->Source);
            }
        });
        for (const UGeometryNodesBridgeSource* Source : SourcesToRestore)
        {
            QueueEnsureSourceLoadedRequest(Source, nullptr, false, false, false);
        }
    }

    if (NewState == EGeometryNodesBridgeConnectionState::Connected && !PendingWarmupPreviewComponents.IsEmpty())
    {
        TMap<FString, TWeakObjectPtr<UGeometryNodesBridgeComponent>> WarmupPreviewComponents = MoveTemp(PendingWarmupPreviewComponents);
        PendingWarmupPreviewComponents.Reset();

        for (const TPair<FString, TWeakObjectPtr<UGeometryNodesBridgeComponent>>& Entry : WarmupPreviewComponents)
        {
            if (!Entry.Value.IsValid())
            {
                continue;
            }

            RequestEnsureSourceLoaded(Entry.Value.Get(), false, true, false);
        }
    }
}
