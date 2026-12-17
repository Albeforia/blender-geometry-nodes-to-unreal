#include "GeometryNodesBridgeWorkerSession.h"

#include "Async/Async.h"
#include "GeometryNodesBridgeRuntimeModule.h"
#include "Dom/JsonObject.h"
#include "Misc/Guid.h"

namespace
{
    constexpr double BlenderPipeConnectAttemptSeconds = 1.0;
    constexpr double BlenderPipeConnectTimeoutSeconds = 45.0;
    constexpr double BlenderPipeConnectProgressLogIntervalSeconds = 5.0;
}

FGeometryNodesBridgeWorkerSession::~FGeometryNodesBridgeWorkerSession()
{
    StopInternal(false);
}

bool FGeometryNodesBridgeWorkerSession::Start(const FGeometryNodesBridgeWorkerConfig& InConfig)
{
    check(IsInGameThread());
    Stop();

    Config = InConfig;
    PipeName = MakeUniqueName(TEXT("GeometryNodesBridgePipe"));
    SharedMemoryName = MakeSharedMemoryName();
    InstanceBakeSharedMemoryName = MakeSharedMemoryName();

    if (Config.BlenderExecutablePath.IsEmpty())
    {
        Config.BlenderExecutablePath = TEXT("blender.exe");
    }

    bStopRequested = false;
    bIsShuttingDown = false;
    bHasStopped = false;
    SetState(EGeometryNodesBridgeConnectionState::Launching);

    const TWeakPtr<FGeometryNodesBridgeWorkerSession> WeakSession = AsShared();
    // A TaskGraph callback posted by the pipe thread inherits its empty FAppTime.
    // Dispatch editor work from the normal frame instead, including any render commands it enqueues.
    CallbackTicker = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateSP(AsShared(), &FGeometryNodesBridgeWorkerSession::TickCallbacks));
    StartupTask = Async(EAsyncExecution::Thread, [WeakSession]()
    {
        if (const TSharedPtr<FGeometryNodesBridgeWorkerSession> Pinned = WeakSession.Pin())
        {
            Pinned->StartOnBackgroundThread();
        }
    });
    return true;
}

void FGeometryNodesBridgeWorkerSession::Stop()
{
    StopInternal(true);
}

void FGeometryNodesBridgeWorkerSession::StopInternal(const bool bAllowCallbacks)
{
    if (bHasStopped.Exchange(true))
    {
        if (!bAllowCallbacks)
        {
            bIsShuttingDown = true;
        }
        return;
    }

    if (!bAllowCallbacks)
    {
        bIsShuttingDown = true;
    }

    bStopRequested = true;
    FTSTicker::RemoveTicker(CallbackTicker);
    CallbackTicker.Reset();

    if (bAllowCallbacks && PipeClient.IsConnected())
    {
        SendMessage(EGeometryNodesBridgeMessageType::Shutdown, MakeShared<FJsonObject>());
    }

    PipeClient.Disconnect();

    if (StartupTask.IsValid())
    {
        StartupTask.Wait();
        StartupTask = TFuture<void>();
    }

    if (ListenerTask.IsValid())
    {
        ListenerTask.Wait();
        ListenerTask = TFuture<void>();
    }

    {
        FScopeLock Lock(&SendTaskMutex);
        if (SendTask.IsValid())
        {
            SendTask.Wait();
            SendTask = TFuture<void>();
        }
    }

    if (ProcessHandle.IsValid())
    {
        const double Deadline = FPlatformTime::Seconds() + 2.0;
        while (FPlatformProcess::IsProcRunning(ProcessHandle) && FPlatformTime::Seconds() < Deadline)
        {
            FPlatformProcess::Sleep(0.05f);
        }

        if (FPlatformProcess::IsProcRunning(ProcessHandle))
        {
            FPlatformProcess::TerminateProc(ProcessHandle, true);
        }

        FPlatformProcess::CloseProc(ProcessHandle);
        ProcessHandle.Reset();
    }

    // All producers have stopped. Do not replay a previous session's replies on restart.
    while (PendingCallbacks.Dequeue().IsSet())
    {
    }
    SharedMemory.Reset();
    InstanceBakeSharedMemory.Reset();

    if (bAllowCallbacks)
    {
        SetState(EGeometryNodesBridgeConnectionState::Disconnected);
    }
    else
    {
        State = EGeometryNodesBridgeConnectionState::Disconnected;
    }
}

void FGeometryNodesBridgeWorkerSession::StartOnBackgroundThread()
{
    if (!SharedMemory.Create(SharedMemoryName, Config.SharedMemoryBytes))
    {
        SetState(EGeometryNodesBridgeConnectionState::Error);
        EmitLog(TEXT("Failed to create shared memory region."));
        return;
    }

    if (!InstanceBakeSharedMemory.Create(InstanceBakeSharedMemoryName, Config.SharedMemoryBytes))
    {
        SetState(EGeometryNodesBridgeConnectionState::Error);
        EmitLog(TEXT("Failed to create instance-bake shared memory region."));
        SharedMemory.Reset();
        return;
    }

    const FString Arguments = BuildBlenderArguments();
    uint32 ProcessId = 0;
    ProcessHandle = FPlatformProcess::CreateProc(
        *Config.BlenderExecutablePath,
        *Arguments,
        true,
        false,
        false,
        &ProcessId,
        0,
        nullptr,
        nullptr);

    if (!ProcessHandle.IsValid())
    {
        SetState(EGeometryNodesBridgeConnectionState::Error);
        EmitLog(FString::Printf(TEXT("Failed to launch Blender worker: %s"), *Config.BlenderExecutablePath));
        SharedMemory.Reset();
        InstanceBakeSharedMemory.Reset();
        return;
    }

    if (!WaitForPipeConnection())
    {
        if (!bStopRequested)
        {
            CleanupFailedStartup();
            SetState(EGeometryNodesBridgeConnectionState::Error);
        }
        return;
    }

    if (bStopRequested)
    {
        return;
    }

    const TWeakPtr<FGeometryNodesBridgeWorkerSession> WeakSession = AsShared();
    ListenerTask = Async(EAsyncExecution::Thread, [WeakSession]()
    {
        if (const TSharedPtr<FGeometryNodesBridgeWorkerSession> Pinned = WeakSession.Pin())
        {
            Pinned->ListenLoop();
        }
    });
    EmitLog(TEXT("Pipe connected. Waiting for Blender worker hello."));
}

bool FGeometryNodesBridgeWorkerSession::WaitForPipeConnection()
{
    const double StartTime = FPlatformTime::Seconds();
    const double Deadline = StartTime + BlenderPipeConnectTimeoutSeconds;
    double NextProgressLogTime = StartTime + BlenderPipeConnectProgressLogIntervalSeconds;

    EmitLog(FString::Printf(TEXT("Waiting for Blender worker to create named pipe %s."), *PipeName));

    while (FPlatformTime::Seconds() < Deadline)
    {
        if (bStopRequested)
        {
            return false;
        }

        const double RemainingSeconds = Deadline - FPlatformTime::Seconds();
        const double AttemptTimeoutSeconds = FMath::Min(BlenderPipeConnectAttemptSeconds, RemainingSeconds);
        if (AttemptTimeoutSeconds > 0.0 && PipeClient.Connect(PipeName, AttemptTimeoutSeconds, &bStopRequested, false))
        {
            const double ElapsedSeconds = FPlatformTime::Seconds() - StartTime;
            EmitLog(FString::Printf(TEXT("Connected to Blender named pipe after %.1f seconds."), ElapsedSeconds));
            return true;
        }

        if (bStopRequested)
        {
            return false;
        }

        if (!ProcessHandle.IsValid() || !FPlatformProcess::IsProcRunning(ProcessHandle))
        {
            int32 ExitCode = 0;
            if (ProcessHandle.IsValid() && FPlatformProcess::GetProcReturnCode(ProcessHandle, &ExitCode))
            {
                EmitLog(FString::Printf(
                    TEXT("Blender worker exited before creating its named pipe (exit code %d)."),
                    ExitCode));
            }
            else
            {
                EmitLog(TEXT("Blender worker exited before creating its named pipe."));
            }
            return false;
        }

        const double Now = FPlatformTime::Seconds();
        if (Now >= NextProgressLogTime)
        {
            EmitLog(FString::Printf(
                TEXT("Still waiting for Blender worker named pipe after %.1f seconds. Blender is still running."),
                Now - StartTime));
            NextProgressLogTime = Now + BlenderPipeConnectProgressLogIntervalSeconds;
        }
    }

    EmitLog(FString::Printf(
        TEXT("Timed out after %.1f seconds waiting for Blender worker to create named pipe %s."),
        BlenderPipeConnectTimeoutSeconds,
        *PipeName));
    return false;
}

void FGeometryNodesBridgeWorkerSession::CleanupFailedStartup()
{
    PipeClient.Disconnect();

    if (ProcessHandle.IsValid())
    {
        if (FPlatformProcess::IsProcRunning(ProcessHandle))
        {
            FPlatformProcess::TerminateProc(ProcessHandle, true);
        }

        FPlatformProcess::CloseProc(ProcessHandle);
        ProcessHandle.Reset();
    }

    SharedMemory.Reset();
    InstanceBakeSharedMemory.Reset();
}

void FGeometryNodesBridgeWorkerSession::SendSerializedMessagesAsync(TArray<FGeometryNodesBridgePendingMessage> Messages)
{
    TFuture<void> PreviousSendTask;
    {
        FScopeLock Lock(&SendTaskMutex);
        if (SendTask.IsValid())
        {
            PreviousSendTask = MoveTemp(SendTask);
        }
    }

    const TWeakPtr<FGeometryNodesBridgeWorkerSession> WeakSession = AsShared();
    TFuture<void> NewSendTask = Async(EAsyncExecution::Thread, [WeakSession, PreviousSendTask = MoveTemp(PreviousSendTask), Messages = MoveTemp(Messages)]() mutable
    {
        if (PreviousSendTask.IsValid())
        {
            PreviousSendTask.Wait();
        }

        const TSharedPtr<FGeometryNodesBridgeWorkerSession> Pinned = WeakSession.Pin();
        if (!Pinned.IsValid())
        {
            return;
        }

        for (const FGeometryNodesBridgePendingMessage& Message : Messages)
        {
            if (!Pinned->PipeClient.IsConnected())
            {
                Pinned->EmitLog(FString::Printf(TEXT("Cannot send %s because the pipe is disconnected."), GeometryNodesBridge::LexToString(Message.Type)));
                return;
            }

            UE_LOG(LogGeometryNodesBridge, Verbose, TEXT("Attempting async send of %s to Blender worker."), GeometryNodesBridge::LexToString(Message.Type));
            const bool bSuccess = Pinned->PipeClient.WriteLine(Message.SerializedLine);
            if (bSuccess)
            {
                if (Message.Type == EGeometryNodesBridgeMessageType::ReleaseComponentState)
                {
                    UE_LOG(LogGeometryNodesBridge, Verbose, TEXT("Sent %s to Blender worker."), GeometryNodesBridge::LexToString(Message.Type));
                }
                else
                {
                    Pinned->EmitLog(FString::Printf(TEXT("Sent %s to Blender worker."), GeometryNodesBridge::LexToString(Message.Type)));
                }
            }
            else
            {
                Pinned->EmitLog(FString::Printf(TEXT("Failed sending %s to Blender worker."), GeometryNodesBridge::LexToString(Message.Type)));
                return;
            }
        }
    });

    {
        FScopeLock Lock(&SendTaskMutex);
        SendTask = MoveTemp(NewSendTask);
    }
}

void FGeometryNodesBridgeWorkerSession::ListenLoop()
{
    while (!bStopRequested)
    {
        FString Line;
        if (!PipeClient.ReadLine(Line, &bStopRequested))
        {
            break;
        }

        FGeometryNodesBridgeJsonMessage Message;
        if (!GeometryNodesBridge::DeserializeBridgeMessage(Line, Message))
        {
            continue;
        }

        SnapshotReply(Message);
        PendingCallbacks.Enqueue([this, Message = MoveTemp(Message)]()
        {
            HandleMessageOnGameThread(Message);
        });
    }

    if (!bStopRequested)
    {
        PendingCallbacks.Enqueue([this]()
        {
            EmitLog(TEXT("Blender worker pipe disconnected."));
            SetState(EGeometryNodesBridgeConnectionState::Error);
        });
    }
}

void FGeometryNodesBridgeWorkerSession::SnapshotReply(FGeometryNodesBridgeJsonMessage& Message) const
{
    // Snapshot both channels while the reply still owns its slots. A combined result
    // must never mix buffers from two evaluations, even when the editor is busy.
    if (!Message.Payload)
    {
        return;
    }
    const TSharedPtr<FJsonObject>* Mesh = nullptr;
    const TSharedPtr<FJsonObject>* Instances = nullptr;
    if (Message.Type == EGeometryNodesBridgeMessageType::GeometryEvaluated)
    {
        if ((Message.Payload->HasField(TEXT("mesh")) && !Message.Payload->TryGetObjectField(TEXT("mesh"), Mesh))
            || (Message.Payload->HasField(TEXT("instances")) && !Message.Payload->TryGetObjectField(TEXT("instances"), Instances))
            || (!Mesh && !Instances && !Message.Payload->HasField(TEXT("points")) && !Message.Payload->HasField(TEXT("curves"))))
        {
            return;
        }
    }
    else if (Message.Type == EGeometryNodesBridgeMessageType::CookComplete)
    {
        if (Message.Payload->HasField(TEXT("native_preview"))
            && !Message.Payload->TryGetObjectField(TEXT("native_preview"), Instances))
        {
            return;
        }
        if (Message.Payload->HasField(TEXT("slot")))
        {
            Mesh = &Message.Payload;
        }
    }
    else if (Message.Type == EGeometryNodesBridgeMessageType::InstanceBakeComplete)
    {
        Instances = &Message.Payload;
    }
    else
    {
        return;
    }

    const double StartSeconds = FPlatformTime::Seconds();
    const auto ReadSlot = [](const auto& Region, const TSharedPtr<FJsonObject>& Metadata, auto Read)
    {
        uint32 Slot = 0;
        uint64 Sequence = 0;
        const auto* Header = Region.GetHeader();
        if (!Header || !Metadata || !Metadata->TryGetNumberField(TEXT("slot"), Slot)
            || Slot >= GeometryNodesBridge::SharedSlotCount || !Metadata->TryGetNumberField(TEXT("sequence"), Sequence))
        {
            return false;
        }
        const volatile auto& Record = Header->Slots[Slot];
        return Record.Sequence == Sequence && Read(Slot)
            && Record.Status == GeometryNodesBridge::SlotStatusReady && Record.Sequence == Sequence;
    };

    TSharedRef<FBridgeGeometryOutput> Output = MakeShared<FBridgeGeometryOutput>();
    // ReadInstanceBake initializes the entire output, so it must run before the mesh read.
    if (Instances)
    {
        uint32 Count = 0;
        if (!*Instances || !(*Instances)->TryGetNumberField(TEXT("instance_count"), Count))
        {
            return;
        }
        if (Count && (!ReadSlot(InstanceBakeSharedMemory, *Instances, [&](uint32 Slot)
            { return InstanceBakeSharedMemory.ReadInstanceBake(Slot, *Output); })
            || Count != static_cast<uint32>(Output->Instances.Num())))
        {
            return;
        }
        if (Message.Type == EGeometryNodesBridgeMessageType::CookComplete)
        {
            // ReadInstanceBake validates the prototype indices and asset IDs. Keep the
            // preview subset separate so a later instanced bake still requests all geometry.
            for (const FBridgeInstance& Placement : Output->Instances)
            {
                const FBridgeMeshPrototype& Prototype = Output->Meshes[Placement.PrototypeIndex];
                if (Placement.bIsDirectGeometry || Prototype.Type != EBridgePrototypeType::UnrealAssetReference)
                {
                    return;
                }
                Output->NativePreview.FindOrAdd(Prototype.AssetId).Add(Placement.Transform);
            }
            Output->Meshes.Empty();
            Output->Instances.Empty();
            Output->TrueInstanceCount = 0;
            if (!Count && !Mesh)
            {
                Output->PreviewMesh.Emplace(); // Explicit empty result replaces the last preview.
            }
        }
    }
    if (Mesh)
    {
        FBridgeDecodedMesh& Decoded = Output->PreviewMesh.Emplace();
        if (!ReadSlot(SharedMemory, *Mesh, [&](uint32 Slot) { return SharedMemory.ReadMesh(Slot, Decoded); }))
        {
            return;
        }
        GeometryNodesBridge::ParseCookedMeshMetadata(*Mesh, Decoded.MaterialSlots, Decoded.Sections);
    }
    if (Message.Type == EGeometryNodesBridgeMessageType::GeometryEvaluated
        && !GeometryNodesBridge::ParseSpatialOutput(*Message.Payload, *Output))
    {
        return;
    }
    if (Message.Payload->TryGetStringField(TEXT("output_name"), Output->Name) && !Output->Name.IsEmpty())
    {
        Message.GeometryOutput = Output;
    }
    Message.ReadDecodeMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
}

bool FGeometryNodesBridgeWorkerSession::TickCallbacks(float)
{
    check(IsInGameThread());
    while (!bStopRequested)
    {
        TOptional<TUniqueFunction<void()>> Callback = PendingCallbacks.Dequeue();
        if (!Callback.IsSet())
        {
            break;
        }
        Callback.GetValue()();
    }
    return !bStopRequested;
}

void FGeometryNodesBridgeWorkerSession::HandleMessageOnGameThread(const FGeometryNodesBridgeJsonMessage& Message)
{
    if (Message.Type != EGeometryNodesBridgeMessageType::Unknown)
    {
        EmitLog(FString::Printf(TEXT("Received %s from Blender worker."), GeometryNodesBridge::LexToString(Message.Type)));
    }

    switch (Message.Type)
    {
    case EGeometryNodesBridgeMessageType::Hello:
    {
        FString WorkerMode;
        if (Message.Payload.IsValid())
        {
            Message.Payload->TryGetStringField(TEXT("mode"), WorkerMode);
        }

        if (!WorkerMode.IsEmpty())
        {
            EmitLog(FString::Printf(TEXT("Worker reported mode: %s"), *WorkerMode));
        }

        SetState(EGeometryNodesBridgeConnectionState::Connected);
        break;
    }

    case EGeometryNodesBridgeMessageType::Error:
    {
        FString ErrorText;
        if (Message.Payload.IsValid())
        {
            Message.Payload->TryGetStringField(TEXT("message"), ErrorText);
        }
        EmitLog(FString::Printf(TEXT("Worker error: %s"), *ErrorText));
        OnMessageReceived.Broadcast(Message);
        break;
    }

    default:
        if (Message.Type != EGeometryNodesBridgeMessageType::Unknown)
        {
            OnMessageReceived.Broadcast(Message);
        }
        break;
    }
}

bool FGeometryNodesBridgeWorkerSession::SendMessage(const EGeometryNodesBridgeMessageType Type, const TSharedRef<FJsonObject>& Payload)
{
    if (!PipeClient.IsConnected())
    {
        EmitLog(FString::Printf(TEXT("Cannot send %s because the pipe is disconnected."), GeometryNodesBridge::LexToString(Type)));
        return false;
    }

    FString Line;
    if (!GeometryNodesBridge::SerializeBridgeMessage(Type, Payload, Line))
    {
        EmitLog(FString::Printf(TEXT("Failed to serialize %s for Blender worker."), GeometryNodesBridge::LexToString(Type)));
        return false;
    }

    UE_LOG(LogGeometryNodesBridge, Verbose, TEXT("Attempting send of %s to Blender worker."), GeometryNodesBridge::LexToString(Type));
    const bool bSuccess = PipeClient.WriteLine(Line);
    if (bSuccess)
    {
        if (Type == EGeometryNodesBridgeMessageType::ReleaseComponentState)
        {
            UE_LOG(LogGeometryNodesBridge, Verbose, TEXT("Sent %s to Blender worker."), GeometryNodesBridge::LexToString(Type));
        }
        else
        {
            EmitLog(FString::Printf(TEXT("Sent %s to Blender worker."), GeometryNodesBridge::LexToString(Type)));
        }
    }
    else
    {
        EmitLog(FString::Printf(TEXT("Failed sending %s to Blender worker."), GeometryNodesBridge::LexToString(Type)));
    }

    return bSuccess;
}

bool FGeometryNodesBridgeWorkerSession::QueueMessage(const EGeometryNodesBridgeMessageType Type, const TSharedRef<FJsonObject>& Payload)
{
    FString Line;
    if (!GeometryNodesBridge::SerializeBridgeMessage(Type, Payload, Line))
    {
        EmitLog(FString::Printf(TEXT("Failed to serialize %s for Blender worker."), GeometryNodesBridge::LexToString(Type)));
        return false;
    }

    FGeometryNodesBridgePendingMessage PendingMessage;
    PendingMessage.Type = Type;
    PendingMessage.SerializedLine = MoveTemp(Line);

    TArray<FGeometryNodesBridgePendingMessage> PendingMessages;
    PendingMessages.Add(MoveTemp(PendingMessage));
    SendSerializedMessagesAsync(MoveTemp(PendingMessages));
    return true;
}

void FGeometryNodesBridgeWorkerSession::BroadcastLogOnGameThread(const FString& Message)
{
    check(IsInGameThread());
    OnLogMessage.Broadcast(Message);
}

void FGeometryNodesBridgeWorkerSession::SetState(const EGeometryNodesBridgeConnectionState NewState)
{
    if (!IsInGameThread())
    {
        if (bIsShuttingDown.Load())
        {
            State = NewState;
            return;
        }

        PendingCallbacks.Enqueue([this, NewState]() { SetState(NewState); });
        return;
    }

    if (State != NewState)
    {
        State = NewState;
        OnStateChanged.Broadcast(State);
    }
}

void FGeometryNodesBridgeWorkerSession::EmitLog(const FString& Message)
{
    UE_LOG(LogGeometryNodesBridge, Log, TEXT("%s"), *Message);

    if (!IsInGameThread())
    {
        if (bIsShuttingDown.Load())
        {
            return;
        }

        PendingCallbacks.Enqueue([this, Message]() { BroadcastLogOnGameThread(Message); });
        return;
    }

    BroadcastLogOnGameThread(Message);
}

FString FGeometryNodesBridgeWorkerSession::MakeUniqueName(const TCHAR* Prefix) const
{
    return FString::Printf(TEXT("%s_%s"), Prefix, *FGuid::NewGuid().ToString(EGuidFormats::Digits));
}

FString FGeometryNodesBridgeWorkerSession::MakeSharedMemoryName() const
{
    // Unreal's Windows shared-memory helper avoids the privileged Global\ namespace
    // when the name is a GUID in braces, which keeps the mapping usable for a normal
    // editor-launched desktop process pair.
    return FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensInBraces);
}

FString FGeometryNodesBridgeWorkerSession::BuildBlenderArguments() const
{
    TArray<FString> Tokens;
    Tokens.Reserve(14);

    Tokens.Add(TEXT("--background"));
    Tokens.Add(TEXT("--python"));
    Tokens.Add(FString::Printf(TEXT("\"%s\""), *Config.WorkerScriptPath));
    Tokens.Add(TEXT("--"));
    Tokens.Add(TEXT("--pipe-name"));
    Tokens.Add(FString::Printf(TEXT("\"%s\""), *PipeName));
    Tokens.Add(TEXT("--shared-memory-name"));
    Tokens.Add(FString::Printf(TEXT("\"%s\""), *SharedMemoryName));
    Tokens.Add(TEXT("--shared-memory-bytes"));
    Tokens.Add(LexToString(Config.SharedMemoryBytes));
    Tokens.Add(TEXT("--instance-memory-name"));
    Tokens.Add(FString::Printf(TEXT("\"%s\""), *InstanceBakeSharedMemoryName));
    Tokens.Add(TEXT("--instance-memory-bytes"));
    Tokens.Add(LexToString(Config.SharedMemoryBytes));

    return FString::Join(Tokens, TEXT(" "));
}
