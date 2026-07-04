#pragma once

#include "CoreMinimal.h"
#include "AIMediaTypes.h"
#include "HAL/CriticalSection.h"
#include "HAL/PlatformProcess.h"
#include "Http.h"
#include "EditorSubsystem.h"
#include "AIMediaEditorSubsystem.generated.h"

class UAIMediaGraphNode;
class UAIMediaComfyNode;
class UAIMediaImageGenerationNode;
class UAIMediaRenderNodeBase;
class UAIMediaWorkflowAsset;
class UMoviePipelinePIEExecutor;
class UMoviePipelineQueue;
class UEdGraphPin;

DECLARE_MULTICAST_DELEGATE(FAIMediaJobsChanged);
DECLARE_MULTICAST_DELEGATE_OneParam(FAIMediaPreviewFileReleaseRequested, const FString&);
DECLARE_MULTICAST_DELEGATE_OneParam(FAIMediaPreviewFileResumeRequested, const FString&);

UENUM()
enum class EAIMediaExecutionKind : uint8
{
    None,
    Render,
    ComfySubmit,
    ComfyFetch,
    ImageGeneration,
    ExternalProcess
};

USTRUCT(BlueprintType)
struct AIMEDIAEDITOR_API FAIMediaNodeRefreshNotification
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FGuid JobId;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FGuid NodeId;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FGuid SourceNodeId;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FString WorkflowPath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    EAIMediaNodeExecutionStatus Status = EAIMediaNodeExecutionStatus::Idle;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FString OutputPath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FString PreviewFilePath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FString PreviewPosterFilePath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    EAIMediaPreviewMediaKind PreviewKind = EAIMediaPreviewMediaKind::None;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    TArray<FString> PreviewSequenceFiles;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FDateTime UpdatedAt;
};

DECLARE_MULTICAST_DELEGATE_OneParam(FAIMediaNodeRefreshRequested, const FAIMediaNodeRefreshNotification&);

struct FAIMediaWorkflowRun
{
    FGuid RunId;
    TWeakObjectPtr<UAIMediaWorkflowAsset> WorkflowAsset;
    TArray<TWeakObjectPtr<UAIMediaGraphNode>> Nodes;
    TSet<FGuid> ExplicitExecutionNodeIds;
    TSet<FGuid> PendingNodeIds;
    TSet<FGuid> RunningNodeIds;
    TSet<FGuid> CompletedNodeIds;
    TSet<FGuid> FailedNodeIds;
    TMap<FGuid, FAIMediaExecutionValue> Outputs;
    bool bFinished = false;
};

struct FAIMediaActiveExecution
{
    FGuid RunId;
    FGuid JobId;
    TWeakObjectPtr<UAIMediaWorkflowAsset> WorkflowAsset;
    TWeakObjectPtr<UAIMediaGraphNode> Node;
    EAIMediaExecutionKind Kind = EAIMediaExecutionKind::None;
    double StartedSeconds = 0.0;
    double LastPollSeconds = 0.0;
    FString WorkingDirectory;
    FString OutputPath;
    FString RequestUrl;
    bool bCompleted = false;
    bool bSucceeded = false;
    FString ErrorMessage;
    FAIMediaExecutionValue InputValue;
    FAIMediaExecutionValue OutputValue;
    FProcHandle ProcessHandle;
    void* ReadPipe = nullptr;
    void* WritePipe = nullptr;
    FString ProgressFilePath;
    float ExpectedTotalWork = 0.f;
    float LastReportedProgressPercent = -1.f;
    double LastProgressUpdateSeconds = 0.0;
    double AttemptStartedSeconds = 0.0;
    float AttemptStartProgressPercent = 0.f;
    int32 CurrentAttempt = 1;
    int32 MaxAttempts = 1;
    TSharedPtr<IHttpRequest, ESPMode::ThreadSafe> HttpRequest;
    TObjectPtr<UMoviePipelinePIEExecutor> Executor;
    TObjectPtr<UMoviePipelineQueue> RenderQueue;
};

struct FAIMediaPendingPreviewRefresh
{
    TWeakObjectPtr<UAIMediaWorkflowAsset> WorkflowAsset;
    TWeakObjectPtr<UAIMediaGraphNode> PreviewNode;
    FString SourceOutputPath;
    double NextAttemptSeconds = 0.0;
    int32 RemainingAttempts = 8;
};

struct FAIMediaDeferredRealtimeExecution
{
    TWeakObjectPtr<UAIMediaWorkflowAsset> WorkflowAsset;
    TWeakObjectPtr<UAIMediaGraphNode> Node;
    FString SourceOutputPath;
};

UCLASS()
class AIMEDIAEDITOR_API UAIMediaEditorSubsystem : public UEditorSubsystem
{
    GENERATED_BODY()

public:
    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;
    TArray<FString> GetOrCreateVideoPreviewSequenceImages(const FString& VideoPath, const FGuid& RequestingNodeId = FGuid(), const FString& WorkflowPath = FString());
    FString GetOrCreateVideoFramePreviewImage(const FString& VideoPath, int32 FrameIndex, bool bLowQuality, const FGuid& RequestingNodeId = FGuid(), const FString& WorkflowPath = FString());
    void ClearSnapshotFramePreviewCache(const FGuid& NodeId);

    UFUNCTION(BlueprintCallable, Category = "AI Media Workflow")
    void ExecuteWorkflow(UAIMediaWorkflowAsset* WorkflowAsset);

    UFUNCTION(BlueprintCallable, Category = "AI Media Workflow")
    void ExecuteNode(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* TargetNode);

    UFUNCTION(BlueprintCallable, Category = "AI Media Workflow")
    void ExecuteNodeOnly(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* TargetNode);

    UFUNCTION(BlueprintCallable, Category = "AI Media Workflow")
    void CancelNodeJob(const FGuid& JobId);

    const TArray<FAIMediaJob>& GetActiveJobs() const { return Jobs; }
    TArray<FAIMediaJob> GetJobsForWorkflow(const FString& WorkflowPath) const;
    FAIMediaJobsChanged& OnJobsChanged() { return JobsChanged; }
    FAIMediaPreviewFileReleaseRequested& OnPreviewFileReleaseRequested() { return PreviewFileReleaseRequested; }
    FAIMediaPreviewFileResumeRequested& OnPreviewFileResumeRequested() { return PreviewFileResumeRequested; }
    FAIMediaNodeRefreshRequested& OnNodeRefreshRequested() { return NodeRefreshRequested; }

    UFUNCTION(BlueprintPure, Category = "AI Media Workflow")
    TArray<FAIMediaJob> GetJobsForWorkflowAsset(UAIMediaWorkflowAsset* WorkflowAsset) const;

    UFUNCTION(BlueprintPure, Category = "AI Media Workflow")
    bool IsWorkflowRunning(UAIMediaWorkflowAsset* WorkflowAsset) const;

private:
    friend class FAIMediaEditorSubsystemAutomationTest;

    bool Tick(float DeltaTime);
    void ResetWorkflowNodes(UAIMediaWorkflowAsset* WorkflowAsset, const TSet<FGuid>* NodeFilter = nullptr) const;
    void StartReadyNodes();
    void BuildSubgraphForNode(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* TargetNode, struct FAIMediaWorkflowRun& OutRun, bool bIncludeUpstreamDependencies = true) const;
    bool AreNodeDependenciesSatisfied(const struct FAIMediaWorkflowRun& Run, UAIMediaGraphNode* Node) const;
    FAIMediaExecutionValue GatherInputValue(const struct FAIMediaWorkflowRun& Run, UAIMediaGraphNode* Node) const;
    void StartNodeExecution(struct FAIMediaWorkflowRun& Run, UAIMediaGraphNode* Node, const FAIMediaExecutionValue& InputValue);
    void UpdateNodeProgress(const FGuid& JobId, EAIMediaNodeExecutionStatus Status, float Progress, const FString& Stage, const FString& StatusText, const FString& ErrorMessage = FString(), const FString& OutputPath = FString(), const FString& PreviewFilePath = FString(), EAIMediaPreviewMediaKind PreviewKind = EAIMediaPreviewMediaKind::None, const TArray<FString>& PreviewSequenceFiles = TArray<FString>(), const FString& PreviewPosterFilePath = FString(), bool bReplacePreviewData = false);
    void CompleteNodeExecution(const FGuid& JobId, bool bSuccess, const FAIMediaExecutionValue& OutputValue, const FString& ErrorMessage = FString(), const FString& OutputPath = FString());
    void FailNodeExecution(const FGuid& JobId, const FString& ErrorMessage);
    void PersistJobSnapshot(const FAIMediaJob& Job);
    void FinalizeWorkflowRun(const FGuid& RunId);
    bool ValidateNodeForExecution(UAIMediaGraphNode* Node, const FAIMediaExecutionValue& InputValue, FString& OutError) const;

    FAIMediaExecutionValue ExecuteImmediateNode(UAIMediaGraphNode* Node, const FAIMediaExecutionValue& InputValue, bool& bOutSucceeded, FString& OutError, FString& OutOutputPath);
    void BeginRenderJob(const FGuid& RunId, const FGuid& JobId, class UAIMediaRenderNodeBase* Node, const FAIMediaExecutionValue& InputValue);
    void BeginComfySubmitJob(const FGuid& RunId, const FGuid& JobId, class UAIMediaComfyNode* Node, const FAIMediaExecutionValue& InputValue);
    void BeginComfyFetchJob(const FGuid& RunId, const FGuid& JobId, class UAIMediaComfyNode* Node, const FAIMediaExecutionValue& InputValue);
    void BeginImageGenerationJob(const FGuid& RunId, const FGuid& JobId, class UAIMediaImageGenerationNode* Node, const FAIMediaExecutionValue& InputValue);
    void BeginExternalMediaProcess(const FGuid& RunId, const FGuid& JobId, class UAIMediaMediaIONode* Node, const FAIMediaExecutionValue& InputValue);
    void UpdateActiveExecutions(float DeltaTime);
    void QueuePreviewNodeRefresh(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* PreviewNode, const FString& SourceOutputPath);
    void ProcessPendingPreviewRefreshes();
    void FlushDeferredRealtimeExecutions();
    void RequestPreviewFileRelease(const FString& FilePath);
    void RequestPreviewFileResume(const FString& FilePath);
    void BroadcastNodeRefreshRequested(const FAIMediaNodeRefreshNotification& Notification);
    void PublishPartialNodeOutput(const FGuid& JobId, const FAIMediaExecutionValue& OutputValue, const FString& OutputPath, float Progress, const FString& StatusText);
    bool ResolveNodeOutputValue(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, const FName& OutputPinName, FAIMediaExecutionValue& OutValue, struct FAIMediaNodeProgressInfo& OutPreviewInfo, TSet<FGuid>& VisitedNodeIds) const;
    bool ResolveInputPinValue(const UAIMediaWorkflowAsset* WorkflowAsset, const UEdGraphPin* InputPin, FAIMediaExecutionValue& OutValue, struct FAIMediaNodeProgressInfo& OutPreviewInfo, TSet<FGuid>& VisitedNodeIds) const;
    void PersistOfflineOutputSnapshot(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* Node, const FAIMediaExecutionValue& OutputValue, const FString& OutputPath, const FAIMediaJob& Job);

    FAIMediaJobsChanged JobsChanged;
    FAIMediaPreviewFileReleaseRequested PreviewFileReleaseRequested;
    FAIMediaPreviewFileResumeRequested PreviewFileResumeRequested;
    FAIMediaNodeRefreshRequested NodeRefreshRequested;
    FTSTicker::FDelegateHandle TickHandle;

    TArray<FAIMediaJob> Jobs;
    TArray<struct FAIMediaWorkflowRun> WorkflowRuns;
    TArray<struct FAIMediaActiveExecution> ActiveExecutions;
    TArray<FAIMediaPendingPreviewRefresh> PendingPreviewRefreshes;
    TArray<FAIMediaDeferredRealtimeExecution> DeferredRealtimeExecutions;
    FCriticalSection VideoFramePreviewRequestMutex;
    TSet<FString> PendingVideoFramePreviewKeys;
    TSet<FString> PendingVideoPreviewSequenceKeys;
    TMap<FGuid, int32> SnapshotPreviewCacheGenerations;
    bool bIsStartingReadyNodes = false;
};
