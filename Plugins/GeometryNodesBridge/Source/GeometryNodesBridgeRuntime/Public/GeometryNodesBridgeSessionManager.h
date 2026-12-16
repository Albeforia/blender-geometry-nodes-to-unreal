#pragma once

#include "GeometryNodesBridgeEvaluation.h"
#include "Containers/Ticker.h"

class FJsonObject;

struct FGeometryNodesBridgeJsonMessage;
class FGeometryNodesBridgeWorkerSession;
class UGeometryNodesBridgeComponent;
class UGeometryNodesBridgeSource;

class GEOMETRYNODESBRIDGERUNTIME_API FGeometryNodesBridgeSessionManager final
{
public:
    FGeometryNodesBridgeSessionManager();
    ~FGeometryNodesBridgeSessionManager();

    bool CreateSession();
    void StopSession();
    bool RestartSession();
    void Shutdown();

    // Game thread only. Each valid handle receives one deferred completion, including errors.
    // Starts the shared editor session on demand. No actor, preview component or asset is created.
    FBridgeEvaluationHandle EvaluateGeometry(const FBridgeEvaluationRequest& Request, FOnBridgeEvaluationComplete Completion);
    // Cancels delivery. A cook already executing in Blender may still finish.
    bool CancelEvaluation(const FBridgeEvaluationHandle& Handle);

    void NotifySourceChanged(UGeometryNodesBridgeComponent* Component, bool bRequestCookAfterLoad = false);
    bool ReimportSource(const UGeometryNodesBridgeSource* Source);
    void NotifyTargetChanged(UGeometryNodesBridgeComponent* Component);
    void RefreshComponentSchema(UGeometryNodesBridgeComponent* Component, bool bForceReload);
    void RequestCook(UGeometryNodesBridgeComponent* Component);
    void RequestInstanceBake(UGeometryNodesBridgeComponent* Component);
    void ReleaseComponentState(UGeometryNodesBridgeComponent* Component);
    void WarmSourceOnPreviewDrag(UGeometryNodesBridgeSource* Source, UGeometryNodesBridgeComponent* PreviewComponent);

    bool IsSessionConnected() const;
    EGeometryNodesBridgeConnectionState GetConnectionState() const { return SessionState; }
    const FString& GetLastSessionMessage() const { return LastSessionMessage; }
    // Borrowed until the next cache mutation. A result may contain preview, hierarchy or both.
    const FBridgeGeometryOutput* FindCachedGeometryOutput(const UGeometryNodesBridgeComponent* Component) const;

private:
    friend class FGeometryNodesBridgeBakeService;

    enum class EBridgeManagerRequestKind : uint8
    {
        EnsureSourceLoaded,
        DescribeTarget,
        CookTarget,
        RequestInstanceBake
    };

    struct FSourceCache
    {
        FString BlendFilePath;
        TArray<FBridgeTargetDescriptor> Targets;
        bool bLoaded = false;
    };

    struct FTargetSchemaCache
    {
        TArray<FBridgeInputSchema> Schema;
        TArray<FBridgeGeometryInputDescriptor> GeometryInputs;
        FBridgeTargetCapabilities Capabilities;
    };

    struct FPendingRequest
    {
        EBridgeManagerRequestKind Kind = EBridgeManagerRequestKind::EnsureSourceLoaded;
        TWeakObjectPtr<UGeometryNodesBridgeComponent> Component;
        TArray<TWeakObjectPtr<UGeometryNodesBridgeComponent>> WaitingComponents;
        FString SourceHandle;
        FString TargetId;
        FString CookCacheKey;
        double SentTimeSeconds = 0.0;
        FString RunLabel;
        FString ScenarioId;
        FString ActionKind;
        int32 IterationIndex = INDEX_NONE;
        bool bForceReload = false;
        bool bReimport = false;
        bool bRequestCookAfterDescribe = false;
        bool bRequestInstanceBakeAfterDescribe = false;
        bool bPreserveInputValues = false;
    };

    struct FPendingEvaluation
    {
        FBridgeEvaluationResult Result;
        FOnBridgeEvaluationComplete Completion;
        TSharedPtr<FJsonObject> Payload;
        EBridgeEvaluationOutputs Outputs = EBridgeEvaluationOutputs::None;
        double Deadline = 0.0;
    };

    bool TickEvaluations(float DeltaTime);
    void HandleEvaluationReply(const FString& RequestId, const FGeometryNodesBridgeJsonMessage& Message);
    void FailPendingEvaluations(const FString& Reason);

    void StartSessionInternal();
    void HandleSessionStateChanged(EGeometryNodesBridgeConnectionState NewState);
    void HandleSessionMessageReceived(const FGeometryNodesBridgeJsonMessage& Message);
    void HandleSessionLogMessage(const FString& Message);

    void RefreshAllComponentConnectionStates() const;
    TMap<FString, FString> GatherSourcesToRestore() const;
    void ApplySourceCacheToComponents(
        const FString& SourceHandle,
        bool bRequestCookForPendingComponent,
        bool bRequestInstanceBakeForPendingComponent,
        UGeometryNodesBridgeComponent* PendingComponent,
        bool bRecookPreviews = false);
    void ClearCachedTargetData(const FString& SourceHandle);
    bool QueueEnsureSourceLoadedRequest(
        const FString& SourceHandle,
        const FString& BlendFilePath,
        UGeometryNodesBridgeComponent* Component,
        bool bForceReload,
        bool bRequestCookAfterDescribe,
        bool bRequestInstanceBakeAfterDescribe,
        bool bReimport = false);

    bool RequestEnsureSourceLoaded(
        UGeometryNodesBridgeComponent* Component,
        bool bForceReload,
        bool bRequestCookAfterDescribe,
        bool bRequestInstanceBakeAfterDescribe);
    bool RequestDescribeTarget(
        UGeometryNodesBridgeComponent* Component,
        bool bPreserveInputValues,
        bool bRequestCookAfterDescribe,
        bool bRequestInstanceBakeAfterDescribe);
    bool SendCookRequest(UGeometryNodesBridgeComponent* Component);
    bool SendInstanceBakeRequest(UGeometryNodesBridgeComponent* Component);
    bool TryApplyCachedTargetDescription(
        UGeometryNodesBridgeComponent* Component,
        bool bPreserveInputValues,
        bool bRequestCookAfterDescribe,
        bool bRequestInstanceBakeAfterDescribe);
    static bool BuildGeometryInput(
        const UGeometryNodesBridgeComponent& Component,
        FBridgeGeometryInput& OutInput,
        FString& OutCookCacheKey,
        FString& OutError,
        bool bCaptureAssetProxies = true);
    bool TryApplyCachedCook(UGeometryNodesBridgeComponent* Component, const FString& CookCacheKey);
    void RestartSessionForResize(UGeometryNodesBridgeComponent* RetryComponent, EBridgeManagerRequestKind RetryKind, uint64 RequiredSlotBytes);
    FString MakeTrackedComponentStateKey(const UGeometryNodesBridgeComponent* Component) const;
    void TrackComponentState(UGeometryNodesBridgeComponent* Component);

    FString MakeRequestId();
    FString ResolveWorkerScriptPath(FString& OutError) const;

private:
    TSharedPtr<FGeometryNodesBridgeWorkerSession> Session;
    TMap<FString, FSourceCache> SourceCaches;
    TMap<FString, FTargetSchemaCache> TargetSchemaCaches;
    TMap<FString, FBridgeGeometryOutput> CookedTargetCaches;
    TMap<FString, FPendingRequest> PendingRequests;
    TArray<FPendingEvaluation> Evaluations;
    FTSTicker::FDelegateHandle EvaluationTicker;
    bool bShuttingDown = false;
    TSet<FString> TrackedComponentStateKeys;
    TArray<TWeakObjectPtr<UGeometryNodesBridgeComponent>> PendingCookRetryComponents;
    TArray<TWeakObjectPtr<UGeometryNodesBridgeComponent>> PendingInstanceBakeRetryComponents;
    TMap<FString, TWeakObjectPtr<UGeometryNodesBridgeComponent>> PendingWarmupPreviewComponents;
    EGeometryNodesBridgeConnectionState SessionState = EGeometryNodesBridgeConnectionState::Disconnected;
    FString LastSessionMessage;
    uint64 NextRequestId = 1;
    bool bRestoreSourcesAfterReconnect = false;
};
