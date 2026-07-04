#include "AIMediaEditorSubsystem.h"

#include "AIMediaComfyNode.h"
#include "AIMediaEditorSettings.h"
#include "AIMediaGraph.h"
#include "AIMediaGraphNode.h"
#include "AIMediaImageGenerationNode.h"
#include "AIMediaMediaIONode.h"
#include "AIMediaPreviewResolver.h"
#include "AIMediaRenderNode.h"
#include "AIMediaUtilityNode.h"
#include "AIMediaWorkflowAsset.h"
#include "Editor.h"
#include "HAL/FileManager.h"
#include "HttpModule.h"
#include "Interfaces/IHttpResponse.h"
#include "Misc/Base64.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MoviePipelineOutputSetting.h"
#include "MoviePipelineAntiAliasingSetting.h"
#include "MoviePipelinePIEExecutor.h"
#include "MoviePipelinePrimaryConfig.h"
#include "MoviePipelineQueue.h"
#include "MoviePipelineQueueSubsystem.h"
#include "MoviePipelineDeferredPasses.h"
#include "MoviePipelineImageSequenceOutput.h"
#include "MovieScene.h"
#include "Misc/PackageName.h"
#include "Misc/DefaultValueHelper.h"
#include "Async/Async.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "EdGraph/EdGraph.h"
#include "UObject/SavePackage.h"

namespace
{
    FString BuildSnapshotPreviewCacheKey(const FString& VideoPath, int32 FrameIndex, bool bLowQuality)
    {
        return FString::Printf(TEXT("%08x_%d_%s"), GetTypeHash(VideoPath), FMath::Max(0, FrameIndex), bLowQuality ? TEXT("lq") : TEXT("hq"));
    }

    FString BuildSnapshotPreviewPendingKey(const FGuid& NodeId, const FString& CacheKey)
    {
        return FString::Printf(
            TEXT("%s_%s"),
            NodeId.IsValid() ? *NodeId.ToString(EGuidFormats::Digits) : TEXT("Shared"),
            *CacheKey);
    }

    FString BuildSnapshotPreviewNodeDirectory(const FString& BaseCacheDirectory, const FGuid& NodeId)
    {
        return BaseCacheDirectory / (NodeId.IsValid() ? NodeId.ToString(EGuidFormats::Digits) : TEXT("Shared"));
    }

    FString BuildSnapshotPreviewSequenceDirectory(const FString& NodeCacheDirectory, const FString& VideoPath)
    {
        return NodeCacheDirectory / FString::Printf(TEXT("seq_%08x"), GetTypeHash(VideoPath));
    }

    FString BuildSnapshotPreviewSequencePendingKey(const FGuid& NodeId, const FString& VideoPath)
    {
        return BuildSnapshotPreviewPendingKey(
            NodeId,
            FString::Printf(TEXT("seq_%08x"), GetTypeHash(VideoPath)));
    }

    FString BuildFFmpegPreviewSequenceArguments(const FString& SourceVideoPath, const FString& ProgressFilePath, const FString& OutputPattern)
    {
        FString EscapedSourceVideoPath = SourceVideoPath;
        EscapedSourceVideoPath.ReplaceInline(TEXT("\""), TEXT("\\\""));
        FString EscapedProgressFilePath = ProgressFilePath;
        EscapedProgressFilePath.ReplaceInline(TEXT("\""), TEXT("\\\""));
        FString EscapedOutputPattern = OutputPattern;
        EscapedOutputPattern.ReplaceInline(TEXT("\""), TEXT("\\\""));

        return FString::Printf(
            TEXT("-y -i \"%s\" -vf \"scale='min(512,iw)':-2\" -q:v 4 -progress \"%s\" -nostats \"%s\""),
            *EscapedSourceVideoPath,
            *EscapedProgressFilePath,
            *EscapedOutputPattern);
    }

    TArray<FString> CollectSnapshotPreviewSequenceFiles(const FString& SequenceDirectory)
    {
        TArray<FString> FileNames;
        IFileManager::Get().FindFiles(FileNames, *(SequenceDirectory / TEXT("frame_*.jpg")), true, false);
        FileNames.Sort();

        TArray<FString> AbsolutePaths;
        AbsolutePaths.Reserve(FileNames.Num());
        for (const FString& FileName : FileNames)
        {
            AbsolutePaths.Add(SequenceDirectory / FileName);
        }

        return AbsolutePaths;
    }

    bool TryReadFFmpegPreviewSequenceProgress(const FString& ProgressFilePath, float& OutPercent)
    {
        FString ProgressContents;
        if (!FFileHelper::LoadFileToString(ProgressContents, *ProgressFilePath))
        {
            return false;
        }

        int64 FrameCount = 0;
        bool bHasFrameCount = false;
        TArray<FString> Lines;
        ProgressContents.ParseIntoArrayLines(Lines, true);
        for (const FString& Line : Lines)
        {
            FString Key;
            FString Value;
            if (!Line.Split(TEXT("="), &Key, &Value))
            {
                continue;
            }

            if (Key == TEXT("frame"))
            {
                bHasFrameCount = LexTryParseString(FrameCount, *Value);
            }
        }

        if (!bHasFrameCount)
        {
            return false;
        }

        OutPercent = FMath::Clamp(static_cast<float>(FrameCount) / 120.f, 0.f, 95.f);
        return true;
    }

    static UAIMediaGraphNode* FindWorkflowNodeById(const FString& WorkflowPath, const FGuid& NodeId)
    {
        if (WorkflowPath.IsEmpty() || !NodeId.IsValid())
        {
            return nullptr;
        }

        UAIMediaWorkflowAsset* WorkflowAsset = FindObject<UAIMediaWorkflowAsset>(nullptr, *WorkflowPath);
        if (!WorkflowAsset)
        {
            WorkflowAsset = LoadObject<UAIMediaWorkflowAsset>(nullptr, *WorkflowPath);
        }

        if (!WorkflowAsset)
        {
            return nullptr;
        }

        for (UAIMediaGraphNode* Node : WorkflowAsset->GetNodes())
        {
            if (Node && Node->NodeGuid == NodeId)
            {
                return Node;
            }
        }

        return nullptr;
    }

    static void ApplySnapshotPreviewCacheProgress(
        const FString& WorkflowPath,
        const FGuid& NodeId,
        EAIMediaNodeExecutionStatus Status,
        float ProgressPercent,
        const FString& StageText,
        const FString& StatusText)
    {
        UAIMediaGraphNode* Node = FindWorkflowNodeById(WorkflowPath, NodeId);
        if (!Node)
        {
            return;
        }

        const UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node);
        if (!MediaNode || MediaNode->Operation != EAIMediaMediaIOOperation::SnapshotFrame)
        {
            return;
        }

        FAIMediaNodeProgressInfo ProgressInfo = Node->ProgressInfo;
        ProgressInfo.Status = Status;
        ProgressInfo.ProgressPercent = FMath::Clamp(ProgressPercent, 0.f, 100.f);
        ProgressInfo.CurrentStage = StageText;
        ProgressInfo.StatusText = StatusText;
        ProgressInfo.ErrorMessage.Reset();
        if (!ProgressInfo.StartedAt.GetTicks())
        {
            ProgressInfo.StartedAt = FDateTime::UtcNow();
        }
        ProgressInfo.UpdatedAt = FDateTime::UtcNow();
        Node->ApplyProgress(ProgressInfo);

        if (UEdGraph* Graph = Node->GetGraph())
        {
            Graph->NotifyGraphChanged();
        }
    }

    TSharedPtr<FJsonObject> ParseJsonObject(const FString& JsonString);

    struct FAIMediaImageReferenceInput
    {
        int32 Index = 0;
        FGuid SourceNodeId;
        FString SourceNodeTitle;
        FString FilePath;
    };

    FString DescribeExecutionStatus(EAIMediaNodeExecutionStatus Status)
    {
        switch (Status)
        {
        case EAIMediaNodeExecutionStatus::Idle: return TEXT("Idle");
        case EAIMediaNodeExecutionStatus::Queued: return TEXT("Queued");
        case EAIMediaNodeExecutionStatus::Running: return TEXT("Running");
        case EAIMediaNodeExecutionStatus::Succeeded: return TEXT("Succeeded");
        case EAIMediaNodeExecutionStatus::Failed: return TEXT("Failed");
        case EAIMediaNodeExecutionStatus::Cancelled: return TEXT("Cancelled");
        default: return TEXT("Unknown");
        }
    }

    FString DescribeDataType(EAIMediaDataType DataType)
    {
        switch (DataType)
        {
        case EAIMediaDataType::None: return TEXT("None");
        case EAIMediaDataType::Any: return TEXT("Any");
        case EAIMediaDataType::Image: return TEXT("Image");
        case EAIMediaDataType::FrameSequence: return TEXT("FrameSequence");
        case EAIMediaDataType::Video: return TEXT("Video");
        case EAIMediaDataType::WorkflowTemplate: return TEXT("WorkflowTemplate");
        case EAIMediaDataType::JobHandle: return TEXT("JobHandle");
        case EAIMediaDataType::Metadata: return TEXT("Metadata");
        default: return TEXT("Unknown");
        }
    }

    FString DescribePreviewKind(EAIMediaPreviewMediaKind Kind)
    {
        switch (Kind)
        {
        case EAIMediaPreviewMediaKind::None: return TEXT("None");
        case EAIMediaPreviewMediaKind::Image: return TEXT("Image");
        case EAIMediaPreviewMediaKind::FrameSequence: return TEXT("FrameSequence");
        case EAIMediaPreviewMediaKind::Video: return TEXT("Video");
        default: return TEXT("Unknown");
        }
    }

    FString DescribeFirstPath(const TArray<FString>& Paths)
    {
        if (Paths.IsEmpty())
        {
            return TEXT("<none>");
        }
        return Paths[0];
    }

    FString LimitForDiagnostics(const FString& Value, int32 MaxLen = 1024)
    {
        if (Value.Len() <= MaxLen)
        {
            return Value;
        }

        return Value.Left(MaxLen) + TEXT("...(truncated)");
    }

    bool IsImageGalleryValue(const FAIMediaExecutionValue& Value)
    {
        return Value.DataType == EAIMediaDataType::Image && Value.FilePaths.Num() > 1;
    }

    int32 GetRequestedImageGenerationOutputIndex(const UAIMediaImageGenerationNode* Node, const FName& OutputPinName)
    {
        if (!Node)
        {
            return INDEX_NONE;
        }

        const int32 OutputCount = FMath::Clamp(Node->ImageCount, 1, 4);
        if (OutputCount <= 1)
        {
            return OutputPinName == TEXT("Image") || OutputPinName == TEXT("Image 1") ? 0 : INDEX_NONE;
        }

        const FString OutputPinString = OutputPinName.ToString();
        if (!OutputPinString.StartsWith(TEXT("Image ")))
        {
            return INDEX_NONE;
        }

        int32 ParsedOneBasedIndex = 0;
        if (!LexTryParseString(ParsedOneBasedIndex, *OutputPinString.RightChop(6)))
        {
            return INDEX_NONE;
        }

        const int32 RequestedIndex = ParsedOneBasedIndex - 1;
        return RequestedIndex >= 0 && RequestedIndex < OutputCount ? RequestedIndex : INDEX_NONE;
    }

    void ApplyImageGenerationOutputSelection(
        const UAIMediaImageGenerationNode* Node,
        const FName& OutputPinName,
        FAIMediaExecutionValue& InOutValue,
        FAIMediaNodeProgressInfo* InOutPreviewInfo)
    {
        const int32 RequestedImageIndex = GetRequestedImageGenerationOutputIndex(Node, OutputPinName);
        if (RequestedImageIndex == INDEX_NONE || !InOutValue.FilePaths.IsValidIndex(RequestedImageIndex))
        {
            return;
        }

        const FString SelectedImagePath = InOutValue.FilePaths[RequestedImageIndex];
        InOutValue.DataType = EAIMediaDataType::Image;
        InOutValue.FilePaths = { SelectedImagePath };
        InOutValue.Metadata.FindOrAdd(TEXT("image_index")) = LexToString(RequestedImageIndex);

        if (!InOutPreviewInfo)
        {
            return;
        }

        InOutPreviewInfo->PreviewKind = EAIMediaPreviewMediaKind::Image;
        InOutPreviewInfo->PreviewSequenceFiles = InOutValue.FilePaths;
        InOutPreviewInfo->PreviewFrameIndex = 0;
        InOutPreviewInfo->PreviewFilePath = SelectedImagePath;
        InOutPreviewInfo->OutputPath = SelectedImagePath;
    }

    void NormalizeImageGenerationGalleryOutput(
        const UAIMediaGraphNode* Node,
        FAIMediaExecutionValue& InOutValue,
        FAIMediaNodeProgressInfo* InOutPreviewInfo)
    {
        if (!Cast<UAIMediaImageGenerationNode>(Node) || InOutValue.FilePaths.Num() <= 1)
        {
            return;
        }

        InOutValue.DataType = EAIMediaDataType::Image;
        if (!InOutPreviewInfo)
        {
            return;
        }

        InOutPreviewInfo->PreviewKind = EAIMediaPreviewMediaKind::Image;
        if (InOutPreviewInfo->PreviewSequenceFiles.IsEmpty())
        {
            InOutPreviewInfo->PreviewSequenceFiles = InOutValue.FilePaths;
        }
        if (InOutPreviewInfo->PreviewFilePath.IsEmpty() && InOutPreviewInfo->PreviewSequenceFiles.IsValidIndex(0))
        {
            InOutPreviewInfo->PreviewFilePath = InOutPreviewInfo->PreviewSequenceFiles[0];
        }
    }

    FString GetNormalizedComfyBaseUrl(const UAIMediaEditorSettings* Settings)
    {
        FString BaseUrl = Settings ? Settings->ComfyUIBaseUrl : FString();
        BaseUrl.TrimStartAndEndInline();

        if (BaseUrl.IsEmpty() || BaseUrl.Equals(TEXT("http:"), ESearchCase::IgnoreCase) || BaseUrl.Equals(TEXT("https:"), ESearchCase::IgnoreCase))
        {
            return TEXT("http://127.0.0.1:8188");
        }

        if (BaseUrl.StartsWith(TEXT("http:/"), ESearchCase::IgnoreCase) && !BaseUrl.StartsWith(TEXT("http://"), ESearchCase::IgnoreCase))
        {
            BaseUrl = TEXT("http://") + BaseUrl.RightChop(6);
        }
        else if (BaseUrl.StartsWith(TEXT("https:/"), ESearchCase::IgnoreCase) && !BaseUrl.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase))
        {
            BaseUrl = TEXT("https://") + BaseUrl.RightChop(7);
        }
        else if (!BaseUrl.Contains(TEXT("://")))
        {
            BaseUrl = FString::Printf(TEXT("http://%s"), *BaseUrl);
        }

        while (BaseUrl.EndsWith(TEXT("/")))
        {
            BaseUrl.LeftChopInline(1, EAllowShrinking::No);
        }

        return BaseUrl;
    }

    FString GetNormalizedImageApiBaseUrl(const UAIMediaEditorSettings* Settings)
    {
        FString BaseUrl = Settings ? Settings->ImageApiBaseUrl : FString();
        BaseUrl.TrimStartAndEndInline();

        if (BaseUrl.IsEmpty() || BaseUrl.Equals(TEXT("http:"), ESearchCase::IgnoreCase) || BaseUrl.Equals(TEXT("https:"), ESearchCase::IgnoreCase))
        {
            return TEXT("https://new.ailjf.cc");
        }

        if (BaseUrl.StartsWith(TEXT("http:/"), ESearchCase::IgnoreCase) && !BaseUrl.StartsWith(TEXT("http://"), ESearchCase::IgnoreCase))
        {
            BaseUrl = TEXT("http://") + BaseUrl.RightChop(6);
        }
        else if (BaseUrl.StartsWith(TEXT("https:/"), ESearchCase::IgnoreCase) && !BaseUrl.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase))
        {
            BaseUrl = TEXT("https://") + BaseUrl.RightChop(7);
        }
        else if (!BaseUrl.Contains(TEXT("://")))
        {
            BaseUrl = FString::Printf(TEXT("https://%s"), *BaseUrl);
        }

        while (BaseUrl.EndsWith(TEXT("/")))
        {
            BaseUrl.LeftChopInline(1, EAllowShrinking::No);
        }

        if (BaseUrl.EndsWith(TEXT("/v1/images/generations"), ESearchCase::IgnoreCase))
        {
            BaseUrl.LeftChopInline(22, EAllowShrinking::No);
        }
        else if (BaseUrl.EndsWith(TEXT("/v1/images/edits"), ESearchCase::IgnoreCase))
        {
            BaseUrl.LeftChopInline(16, EAllowShrinking::No);
        }

        return BaseUrl;
    }

    FString GetComfyWorkflowCompatibilityError(const TSharedPtr<FJsonObject>& WorkflowJson)
    {
#if PLATFORM_MAC
        if (!WorkflowJson.IsValid())
        {
            return FString();
        }

        auto IsPotentiallyUnsupportedFp8Input = [](const FString& InputName, const FString& InputValue)
        {
            if (!InputValue.Contains(TEXT("fp8"), ESearchCase::IgnoreCase))
            {
                return false;
            }

            const FString LowerInputName = InputName.ToLower();
            return LowerInputName == TEXT("ckpt_name")
                || LowerInputName == TEXT("clip_name")
                || LowerInputName == TEXT("unet_name")
                || LowerInputName == TEXT("vae_name")
                || LowerInputName == TEXT("lora_name")
                || LowerInputName.Contains(TEXT("dtype"));
        };

        for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : WorkflowJson->Values)
        {
            const TSharedPtr<FJsonObject> NodeObject = Pair.Value.IsValid() ? Pair.Value->AsObject() : nullptr;
            if (!NodeObject.IsValid() || !NodeObject->HasTypedField<EJson::Object>(TEXT("inputs")))
            {
                continue;
            }

            const TSharedPtr<FJsonObject> InputsObject = NodeObject->GetObjectField(TEXT("inputs"));
            if (!InputsObject.IsValid())
            {
                continue;
            }

            const FString NodeType = NodeObject->HasField(TEXT("class_type"))
                ? NodeObject->GetStringField(TEXT("class_type"))
                : TEXT("UnknownNode");

            for (const TPair<FString, TSharedPtr<FJsonValue>>& InputPair : InputsObject->Values)
            {
                const FString InputValue = InputPair.Value.IsValid() ? InputPair.Value->AsString() : FString();
                if (!IsPotentiallyUnsupportedFp8Input(InputPair.Key, InputValue))
                {
                    continue;
                }

                return FString::Printf(
                    TEXT("Unsupported Comfy workflow on macOS: input '%s' in %s (%s) uses FP8 value '%s'. Apple Metal/MPS does not support this Comfy FP8 path. Use bf16/f16 assets or run this workflow on Windows/CUDA."),
                    *InputPair.Key,
                    *NodeType,
                    *Pair.Key,
                    *InputValue);
            }
        }
#endif

        return FString();
    }

    FString ExtractComfyHistoryError(const TSharedPtr<FJsonObject>& PromptResult)
    {
        if (!PromptResult.IsValid() || !PromptResult->HasTypedField<EJson::Object>(TEXT("status")))
        {
            return FString();
        }

        const TSharedPtr<FJsonObject> StatusObject = PromptResult->GetObjectField(TEXT("status"));
        if (!StatusObject.IsValid())
        {
            return FString();
        }

        const FString StatusString = StatusObject->HasField(TEXT("status_str"))
            ? StatusObject->GetStringField(TEXT("status_str"))
            : FString();
        const bool bCompleted = StatusObject->HasField(TEXT("completed")) && StatusObject->GetBoolField(TEXT("completed"));
        const bool bIsErrorStatus =
            StatusString.Equals(TEXT("error"), ESearchCase::IgnoreCase)
            || StatusString.Equals(TEXT("failed"), ESearchCase::IgnoreCase);

        if (!bIsErrorStatus && bCompleted)
        {
            return FString();
        }

        if (StatusObject->HasTypedField<EJson::Array>(TEXT("messages")))
        {
            for (const TSharedPtr<FJsonValue>& MessageValue : StatusObject->GetArrayField(TEXT("messages")))
            {
                const TArray<TSharedPtr<FJsonValue>>* MessageArray = nullptr;
                if (!MessageValue.IsValid() || !MessageValue->TryGetArray(MessageArray) || !MessageArray || MessageArray->Num() < 2)
                {
                    continue;
                }

                const FString MessageType = (*MessageArray)[0].IsValid() ? (*MessageArray)[0]->AsString() : FString();
                const TSharedPtr<FJsonObject> MessageObject = (*MessageArray)[1].IsValid() ? (*MessageArray)[1]->AsObject() : nullptr;
                if (!MessageObject.IsValid())
                {
                    continue;
                }

                if (MessageType.Equals(TEXT("execution_error"), ESearchCase::IgnoreCase))
                {
                    const FString ExceptionMessage = MessageObject->HasField(TEXT("exception_message"))
                        ? MessageObject->GetStringField(TEXT("exception_message")).TrimStartAndEnd()
                        : FString();
                    const FString NodeType = MessageObject->HasField(TEXT("node_type"))
                        ? MessageObject->GetStringField(TEXT("node_type"))
                        : FString();
                    const FString NodeId = MessageObject->HasField(TEXT("node_id"))
                        ? MessageObject->GetStringField(TEXT("node_id"))
                        : FString();

                    if (!ExceptionMessage.IsEmpty())
                    {
                        return FString::Printf(TEXT("ComfyUI execution error at %s (%s): %s"), *NodeType, *NodeId, *ExceptionMessage);
                    }
                }
            }
        }

        return bIsErrorStatus ? FString::Printf(TEXT("ComfyUI job failed with status '%s'."), *StatusString) : FString();
    }

    void CollectDirectRealtimeDownstreamNodesForExecution(
        UAIMediaGraphNode* SourceNode,
        TArray<UAIMediaGraphNode*>& OutRealtimeNodes)
    {
        if (!SourceNode)
        {
            return;
        }

        TSet<FGuid> AddedNodeIds;
        for (UEdGraphPin* OutputPin : SourceNode->Pins)
        {
            if (!OutputPin || OutputPin->Direction != EGPD_Output)
            {
                continue;
            }

            for (UEdGraphPin* LinkedPin : OutputPin->LinkedTo)
            {
                UAIMediaGraphNode* DownstreamNode = LinkedPin ? Cast<UAIMediaGraphNode>(LinkedPin->GetOwningNode()) : nullptr;
                if (!DownstreamNode || !DownstreamNode->IsRealtimeNode() || AddedNodeIds.Contains(DownstreamNode->NodeGuid))
                {
                    continue;
                }

                AddedNodeIds.Add(DownstreamNode->NodeGuid);
                OutRealtimeNodes.AddUnique(DownstreamNode);
            }
        }
    }

    FString SanitizeNodeFolder(const UObject* WorkflowAsset, const UAIMediaGraphNode* Node)
    {
        const UObject* WorkflowObject = WorkflowAsset;
        if (const UAIMediaGraph* WorkflowGraph = Cast<UAIMediaGraph>(WorkflowObject))
        {
            WorkflowObject = WorkflowGraph->GetOuter();
        }

        const FString WorkflowName = WorkflowObject ? WorkflowObject->GetName() : TEXT("Workflow");
        const FString NodeName = Node ? Node->GetName() : TEXT("Node");
        return WorkflowName / NodeName;
    }

    FString ResolveProjectRelativeDirectory(const FDirectoryPath& Directory)
    {
        FString Path = Directory.Path;
        if (Path.IsEmpty())
        {
            return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir());
        }

        const FString ProjectDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
        if (FPaths::IsRelative(Path))
        {
            Path = FPaths::Combine(ProjectDirectory, Path);
        }

        return FPaths::ConvertRelativePathToFull(Path);
    }

    FString GetFFmpegProgressDirectory(const UAIMediaEditorSettings* Settings)
    {
        const FString CacheDirectory = ResolveProjectRelativeDirectory(Settings->CacheDirectory);
        const FString ProgressDirectory = CacheDirectory / TEXT("FFmpegProgress");
        IFileManager::Get().MakeDirectory(*ProgressDirectory, true);
        return ProgressDirectory;
    }

    bool DeleteFileWithRetries(const FString& FilePath, int32 MaxAttempts = 10, float DelaySeconds = 0.05f)
    {
        if (FilePath.IsEmpty() || !FPaths::FileExists(FilePath))
        {
            return true;
        }

        for (int32 Attempt = 0; Attempt < MaxAttempts; ++Attempt)
        {
            if (IFileManager::Get().Delete(*FilePath, false, true, true))
            {
                return true;
            }

            if (!FPaths::FileExists(FilePath))
            {
                return true;
            }

            FPlatformProcess::Sleep(DelaySeconds);
        }

        return !FPaths::FileExists(FilePath);
    }

    void ClearOfflineNodePreviewStateForReexecution(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* Node)
    {
        if (!WorkflowAsset || !Node || Node->IsRealtimeNode())
        {
            return;
        }

        Node->Modify();
        Node->ClearPreviewState();

        FAIMediaNodeOutputSnapshot ClearedSnapshot;
        ClearedSnapshot.bOutputReady = false;
        ClearedSnapshot.UpdatedAt = FDateTime::UtcNow();
        WorkflowAsset->SetNodeOutputSnapshot(Node->NodeGuid, ClearedSnapshot);

        if (UEdGraph* Graph = Node->GetGraph())
        {
            Graph->NotifyGraphChanged();
        }
    }

    void MergeExecutionValues(FAIMediaExecutionValue& InOutValue, const FAIMediaExecutionValue& Other)
    {
        if (InOutValue.DataType == EAIMediaDataType::None || InOutValue.DataType == EAIMediaDataType::Any)
        {
            InOutValue.DataType = Other.DataType;
        }

        InOutValue.FilePaths.Append(Other.FilePaths);
        if (!Other.JsonPayload.IsEmpty())
        {
            InOutValue.JsonPayload = Other.JsonPayload;
        }

        for (const TPair<FString, FString>& Pair : Other.Metadata)
        {
            InOutValue.Metadata.Add(Pair.Key, Pair.Value);
        }
    }

    void AppendUniqueFiles(TArray<FString>& InOutFiles, const TArray<FString>& FilesToAppend)
    {
        for (const FString& File : FilesToAppend)
        {
            InOutFiles.AddUnique(File);
        }
    }

    FString GetNodeDisplayName(const UAIMediaGraphNode* Node)
    {
        return Node ? Node->GetNodeTitle(ENodeTitleType::ListView).ToString() : TEXT("Node");
    }

    TArray<FString> FindFilesInDirectory(const FString& Directory, const FString& Wildcard)
    {
        TArray<FString> Result;
        IFileManager::Get().FindFilesRecursive(Result, *Directory, *Wildcard, true, false);
        Result.Sort();
        return Result;
    }

    TArray<FString> CollectOutputFiles(const FString& Directory)
    {
        TArray<FString> Files;
        IFileManager::Get().FindFilesRecursive(Files, *Directory, TEXT("*.*"), true, false);
        Files.Sort();
        return Files;
    }

    bool IsPreviewableImageFile(const FString& FilePath)
    {
        if (FilePath.IsEmpty() || !FPaths::FileExists(FilePath))
        {
            return false;
        }

        const FString Extension = FPaths::GetExtension(FilePath, false).ToLower();
        return Extension == TEXT("png")
            || Extension == TEXT("jpg")
            || Extension == TEXT("jpeg")
            || Extension == TEXT("bmp")
            || Extension == TEXT("exr");
    }

    FString ResolvePreviewFilePath(const FAIMediaExecutionValue& OutputValue, const FString& OutputPath)
    {
        for (const FString& FilePath : OutputValue.FilePaths)
        {
            if (IsPreviewableImageFile(FilePath))
            {
                return FilePath;
            }
        }

        if (IsPreviewableImageFile(OutputPath))
        {
            return OutputPath;
        }

        if (!OutputPath.IsEmpty() && IFileManager::Get().DirectoryExists(*OutputPath))
        {
            for (const FString& FilePath : CollectOutputFiles(OutputPath))
            {
                if (IsPreviewableImageFile(FilePath))
                {
                    return FilePath;
                }
            }
        }

        return FString();
    }

    FString SerializePathArray(const TArray<FString>& Paths)
    {
        FString Result;
        for (const FString& Path : Paths)
        {
            if (!Result.IsEmpty())
            {
                Result += TEXT("|");
            }
            Result += Path.Replace(TEXT("|"), TEXT("%7C"));
        }
        return Result;
    }

    TArray<FString> DeserializePathArray(const FString& Serialized)
    {
        TArray<FString> Result;
        if (Serialized.IsEmpty())
        {
            return Result;
        }

        TArray<FString> Parts;
        Serialized.ParseIntoArray(Parts, TEXT("|"), true);
        for (FString& Part : Parts)
        {
            Part.ReplaceInline(TEXT("%7C"), TEXT("|"));
            if (!Part.IsEmpty())
            {
                Result.Add(Part);
            }
        }
        return Result;
    }

    bool IsVideoFile(const FString& FilePath)
    {
        if (FilePath.IsEmpty())
        {
            return false;
        }

        const FString Extension = FPaths::GetExtension(FilePath, false).ToLower();
        return Extension == TEXT("mp4")
            || Extension == TEXT("m4v")
            || Extension == TEXT("mov")
            || Extension == TEXT("avi")
            || Extension == TEXT("mkv")
            || Extension == TEXT("wmv")
            || Extension == TEXT("webm");
    }

    bool HasVideoFileExtension(const FString& FilePath)
    {
        if (FilePath.IsEmpty())
        {
            return false;
        }

        const FString Extension = FPaths::GetExtension(FilePath, false).ToLower();
        return Extension == TEXT("mp4")
            || Extension == TEXT("m4v")
            || Extension == TEXT("mov")
            || Extension == TEXT("avi")
            || Extension == TEXT("mkv")
            || Extension == TEXT("wmv")
            || Extension == TEXT("webm");
    }

    bool LooksLikeComfyVisualWorkflow(const TSharedPtr<FJsonObject>& JsonObject)
    {
        return JsonObject.IsValid()
            && JsonObject->HasTypedField<EJson::Array>(TEXT("nodes"))
            && JsonObject->HasTypedField<EJson::Array>(TEXT("links"));
    }

    TSharedPtr<FJsonObject> ResolveComfyPromptGraphObject(const TSharedPtr<FJsonObject>& JsonObject)
    {
        if (!JsonObject.IsValid())
        {
            return nullptr;
        }

        if (JsonObject->HasTypedField<EJson::Object>(TEXT("prompt")))
        {
            return JsonObject->GetObjectField(TEXT("prompt"));
        }

        if (JsonObject->HasTypedField<EJson::Object>(TEXT("extra")))
        {
            const TSharedPtr<FJsonObject> ExtraObject = JsonObject->GetObjectField(TEXT("extra"));
            if (ExtraObject.IsValid() && ExtraObject->HasTypedField<EJson::Object>(TEXT("prompt")))
            {
                return ExtraObject->GetObjectField(TEXT("prompt"));
            }
        }

        return JsonObject;
    }

    bool DoesComfyResultMatchRequestedSubfolder(const UAIMediaComfyNode* Node, const FString& Subfolder, const FString& FolderType)
    {
        if (!Node || Node->ResultSubfolder.IsEmpty())
        {
            return true;
        }

        return Node->ResultSubfolder.Equals(Subfolder, ESearchCase::CaseSensitive)
            || Node->ResultSubfolder.Equals(FolderType, ESearchCase::IgnoreCase);
    }

    FString ResolveComfyResultLocalPath(const FString& OutputRootDirectory, const FString& InputRootDirectory, const FString& FolderType, const FString& Subfolder, const FString& Filename)
    {
        if (Filename.IsEmpty())
        {
            return FString();
        }

        FString BaseDirectory;
        if (FolderType.Equals(TEXT("output"), ESearchCase::IgnoreCase))
        {
            BaseDirectory = OutputRootDirectory;
        }
        else if (FolderType.Equals(TEXT("input"), ESearchCase::IgnoreCase))
        {
            BaseDirectory = InputRootDirectory;
        }

        if (BaseDirectory.IsEmpty())
        {
            return FString();
        }

        return Subfolder.IsEmpty()
            ? BaseDirectory / Filename
            : BaseDirectory / Subfolder / Filename;
    }

    FString ResolvePreferredPosterFramePath(const FAIMediaExecutionValue& Value)
    {
        const FString MetadataPosterPath = Value.Metadata.FindRef(TEXT("poster_frame_path"));
        if (!MetadataPosterPath.IsEmpty())
        {
            return MetadataPosterPath;
        }

        if (Value.FilePaths.Num() > 0 && !IsVideoFile(Value.FilePaths[0]))
        {
            return Value.FilePaths[0];
        }

        return FString();
    }

    bool DoesRefreshSourceExist(const FString& SourceOutputPath)
    {
        if (SourceOutputPath.IsEmpty())
        {
            return false;
        }

        if (IFileManager::Get().DirectoryExists(*SourceOutputPath))
        {
            return CollectOutputFiles(SourceOutputPath).Num() > 0;
        }

        return FPaths::FileExists(SourceOutputPath);
    }

    bool HasPrimaryPreviewData(const FAIMediaNodeProgressInfo& ProgressInfo)
    {
        return !ProgressInfo.PreviewFilePath.IsEmpty()
            || !ProgressInfo.PreviewSequenceFiles.IsEmpty()
            || (ProgressInfo.PreviewKind == EAIMediaPreviewMediaKind::Video && !ProgressInfo.PreviewFilePath.IsEmpty());
    }

    bool HasSecondaryPreviewData(const FAIMediaNodeProgressInfo& ProgressInfo)
    {
        return !ProgressInfo.SecondaryPreviewFilePath.IsEmpty()
            || !ProgressInfo.SecondaryPreviewSequenceFiles.IsEmpty()
            || ProgressInfo.SecondaryPreviewKind == EAIMediaPreviewMediaKind::Video;
    }

    bool IsRealtimeNodeDisplayReady(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node)
    {
        if (!WorkflowAsset || !Node || !Node->IsRealtimeNode() || Node->ProgressInfo.Status != EAIMediaNodeExecutionStatus::Succeeded)
        {
            return false;
        }

        FAIMediaNodeProgressInfo ResolvedProgressInfo = Node->ProgressInfo;
        if (!AIMediaPreviewResolver::ApplyResolvedRealtimePreviewToProgress(WorkflowAsset, Node, ResolvedProgressInfo))
        {
            return false;
        }

        if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
        {
            if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
            {
                return HasPrimaryPreviewData(ResolvedProgressInfo) && HasSecondaryPreviewData(ResolvedProgressInfo);
            }
        }

        return HasPrimaryPreviewData(ResolvedProgressInfo);
    }

    bool HasResolvedRealtimePreviewData(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node)
    {
        if (!WorkflowAsset || !Node || !Node->IsRealtimeNode())
        {
            return false;
        }

        if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
        {
            if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
            {
                FAIMediaResolvedPreviewData LeftData;
                FAIMediaResolvedPreviewData RightData;
                return AIMediaPreviewResolver::ResolveComparePreviewData(WorkflowAsset, UtilityNode, true, LeftData)
                    || AIMediaPreviewResolver::ResolveComparePreviewData(WorkflowAsset, UtilityNode, false, RightData);
            }
        }

        FAIMediaResolvedPreviewData PreviewData;
        return AIMediaPreviewResolver::ResolveDisplayPreviewData(WorkflowAsset, Node, PreviewData);
    }

    struct FAIMediaPreviewDescriptor
    {
        EAIMediaPreviewMediaKind Kind = EAIMediaPreviewMediaKind::None;
        FString PreviewFilePath;
        TArray<FString> SequenceFiles;
        FString PreviewPosterFilePath;
    };

    FAIMediaPreviewDescriptor BuildPreviewDescriptor(const FAIMediaExecutionValue& OutputValue, const FString& OutputPath)
    {
        FAIMediaPreviewDescriptor Descriptor;
        Descriptor.PreviewFilePath = ResolvePreviewFilePath(OutputValue, OutputPath);

        switch (OutputValue.DataType)
        {
        case EAIMediaDataType::FrameSequence:
            Descriptor.Kind = EAIMediaPreviewMediaKind::FrameSequence;
            Descriptor.SequenceFiles = OutputValue.FilePaths;
            break;
        case EAIMediaDataType::Video:
            Descriptor.Kind = EAIMediaPreviewMediaKind::Video;
            if (OutputValue.FilePaths.Num() > 0 && HasVideoFileExtension(OutputValue.FilePaths[0]))
            {
                Descriptor.PreviewFilePath = OutputValue.FilePaths[0];
            }
            else if (HasVideoFileExtension(OutputPath))
            {
                Descriptor.PreviewFilePath = OutputPath;
            }
            Descriptor.PreviewPosterFilePath = OutputValue.Metadata.FindRef(TEXT("poster_frame_path"));
            break;
        case EAIMediaDataType::Image:
            if (OutputValue.FilePaths.Num() > 1)
            {
                Descriptor.Kind = EAIMediaPreviewMediaKind::Image;
                Descriptor.SequenceFiles = OutputValue.FilePaths;
                const int32 InitialImageIndex = FMath::Clamp(
                    FCString::Atoi(*OutputValue.Metadata.FindRef(TEXT("image_index"))),
                    0,
                    OutputValue.FilePaths.Num() - 1);
                Descriptor.PreviewFilePath = OutputValue.FilePaths[InitialImageIndex];
            }
            else
            {
                Descriptor.Kind = EAIMediaPreviewMediaKind::Image;
            }
            break;
        default:
            if (!Descriptor.PreviewFilePath.IsEmpty())
            {
                Descriptor.Kind = EAIMediaPreviewMediaKind::Image;
            }
            else if (OutputValue.FilePaths.Num() > 1)
            {
                Descriptor.Kind = EAIMediaPreviewMediaKind::FrameSequence;
                Descriptor.SequenceFiles = OutputValue.FilePaths;
            }
            else if (OutputValue.FilePaths.Num() == 1 && IsVideoFile(OutputValue.FilePaths[0]))
            {
                Descriptor.Kind = EAIMediaPreviewMediaKind::Video;
                Descriptor.PreviewFilePath = OutputValue.FilePaths[0];
            }
            break;
        }

        if ((Descriptor.Kind == EAIMediaPreviewMediaKind::FrameSequence
            || (Descriptor.Kind == EAIMediaPreviewMediaKind::Image && Descriptor.SequenceFiles.Num() > 1))
            && Descriptor.SequenceFiles.IsEmpty()
            && !OutputValue.FilePaths.IsEmpty())
        {
            Descriptor.SequenceFiles = OutputValue.FilePaths;
        }

        if (Descriptor.Kind == EAIMediaPreviewMediaKind::Image
            && !Descriptor.SequenceFiles.IsEmpty()
            && Descriptor.PreviewFilePath.IsEmpty())
        {
            Descriptor.PreviewFilePath = Descriptor.SequenceFiles[0];
        }

        if (Descriptor.Kind == EAIMediaPreviewMediaKind::Video && Descriptor.PreviewPosterFilePath.IsEmpty())
        {
            Descriptor.PreviewPosterFilePath = ResolvePreferredPosterFramePath(OutputValue);
        }

        return Descriptor;
    }

    bool InferSequencePattern(const TArray<FString>& FilePaths, FString& OutPattern, int32& OutFrameCount)
    {
        if (FilePaths.IsEmpty())
        {
            return false;
        }

        const FString FirstFile = FPaths::GetCleanFilename(FilePaths[0]);
        int32 ExtensionDotIndex = INDEX_NONE;
        if (!FirstFile.FindLastChar(TEXT('.'), ExtensionDotIndex))
        {
            return false;
        }

        int32 DigitEnd = ExtensionDotIndex - 1;
        while (DigitEnd >= 0 && !FChar::IsDigit(FirstFile[DigitEnd]))
        {
            --DigitEnd;
        }
        if (DigitEnd < 0)
        {
            return false;
        }

        int32 DigitStart = DigitEnd;
        while (DigitStart >= 0 && FChar::IsDigit(FirstFile[DigitStart]))
        {
            --DigitStart;
        }
        ++DigitStart;

        const FString Prefix = FirstFile.Left(DigitStart);
        const FString Digits = FirstFile.Mid(DigitStart, DigitEnd - DigitStart + 1);
        const FString Suffix = FirstFile.Mid(ExtensionDotIndex);
        if (Digits.IsEmpty())
        {
            return false;
        }

        const FString Directory = FPaths::GetPath(FilePaths[0]);
        OutPattern = Directory / FString::Printf(TEXT("%s%%0%dd%s"), *Prefix, Digits.Len(), *Suffix);
        OutFrameCount = FilePaths.Num();
        return true;
    }

    FString GetOrDefaultOutputName(const UAIMediaMediaIONode* Node, const FString& DefaultStem, const FString& Extension)
    {
        FString FileName = Node->OutputFileName;
        if (FileName.IsEmpty())
        {
            FileName = DefaultStem;
        }
        if (!FileName.EndsWith(Extension, ESearchCase::IgnoreCase))
        {
            FileName += Extension;
        }
        return FileName;
    }

    FString GetOrDefaultOutputName(const UAIMediaImageGenerationNode* Node, const FString& DefaultStem, const FString& Extension)
    {
        FString FileName = Node ? Node->OutputFileName : FString();
        if (FileName.IsEmpty())
        {
            FileName = DefaultStem;
        }
        if (!FileName.EndsWith(Extension, ESearchCase::IgnoreCase))
        {
            FileName += Extension;
        }
        return FileName;
    }

    FString GetMimeTypeForImagePath(const FString& FilePath)
    {
        const FString Extension = FPaths::GetExtension(FilePath, false).ToLower();
        if (Extension == TEXT("jpg") || Extension == TEXT("jpeg"))
        {
            return TEXT("image/jpeg");
        }
        if (Extension == TEXT("webp"))
        {
            return TEXT("image/webp");
        }
        if (Extension == TEXT("gif"))
        {
            return TEXT("image/gif");
        }
        return TEXT("image/png");
    }

    FString BuildImageGenerationSize(const UAIMediaImageGenerationNode* Node)
    {
        const FIntPoint Resolution = Node ? Node->OutputResolution : FIntPoint(1024, 1024);
        return FString::Printf(
            TEXT("%dx%d"),
            FMath::Max(64, Resolution.X),
            FMath::Max(64, Resolution.Y));
    }

    int32 GetImageGenerationCount(const UAIMediaImageGenerationNode* Node)
    {
        return FMath::Clamp(Node ? Node->ImageCount : 1, 1, 4);
    }

    FString BuildIndexedImageOutputPath(const FString& BaseOutputDirectory, const FString& OutputFileName, int32 ImageIndex, int32 ImageCount)
    {
        const FString BaseName = FPaths::GetBaseFilename(OutputFileName, false);
        const FString Extension = FPaths::GetExtension(OutputFileName, true);
        if (ImageCount <= 1)
        {
            return BaseOutputDirectory / OutputFileName;
        }

        return BaseOutputDirectory / FString::Printf(TEXT("%s_%02d%s"), *BaseName, ImageIndex + 1, *Extension);
    }

    FString ResolveImageGenerationModel(const UAIMediaImageGenerationNode* Node, const UAIMediaEditorSettings* Settings)
    {
        if (Node && Node->Model == EAIMediaImageGenerationModel::GPTimage2Pro)
        {
            return TEXT("gpt-image-2-pro");
        }

        if (Node && Node->Model == EAIMediaImageGenerationModel::BananaPro)
        {
            return TEXT("gemini-3-pro-image");
        }

        if (Node && Node->Model == EAIMediaImageGenerationModel::Banana2)
        {
            return TEXT("gemini-3.1-flash-image");
        }

        if (Settings && !Settings->ImageApiModel.TrimStartAndEnd().IsEmpty())
        {
            return Settings->ImageApiModel.TrimStartAndEnd();
        }

        return TEXT("gpt-image-2");
    }

    bool IsGeminiImageGenerationModel(const UAIMediaImageGenerationNode* Node)
    {
        return Node
            && (Node->Model == EAIMediaImageGenerationModel::BananaPro
                || Node->Model == EAIMediaImageGenerationModel::Banana2);
    }

    FString BuildFriendlyGeminiModelAccessError(const FString& Model, const FString& ProviderError)
    {
        const FString TrimmedError = ProviderError.TrimStartAndEnd();
        const bool bLooksLikeAvailabilityIssue =
            TrimmedError.Contains(TEXT("No available channel"), ESearchCase::IgnoreCase)
            || TrimmedError.Contains(TEXT("no access to model"), ESearchCase::IgnoreCase)
            || TrimmedError.Contains(TEXT("model_not_found"), ESearchCase::IgnoreCase)
            || TrimmedError.Contains(TEXT("无可用渠道"))
            || TrimmedError.Contains(TEXT("无权限"));

        if (!bLooksLikeAvailabilityIssue)
        {
            return TrimmedError;
        }

        return FString::Printf(
            TEXT("当前所选 Gemini 图像模型在你配置的渠道或 API Key 下不可用。模型 `%s` 没有可用分发或没有访问权限。请在服务端开通对应模型后再试，或先切回 GPTimage2。原始错误：%s"),
            *Model,
            *TrimmedError);
    }

    TSharedPtr<FJsonObject> BuildGeminiImageGenerationRequest(
        const FString& Prompt,
        const TArray<FString>& ReferenceImagePaths,
        int32 ImageCount)
    {
        TArray<TSharedPtr<FJsonValue>> Parts;
        Parts.Add(MakeShared<FJsonValueObject>(MakeShared<FJsonObject>()));
        Parts.Last()->AsObject()->SetStringField(TEXT("text"), Prompt);

        for (const FString& ReferencePath : ReferenceImagePaths)
        {
            TArray<uint8> ImageBytes;
            if (!FFileHelper::LoadFileToArray(ImageBytes, *ReferencePath) || ImageBytes.IsEmpty())
            {
                continue;
            }

            TSharedPtr<FJsonObject> InlineData = MakeShared<FJsonObject>();
            InlineData->SetStringField(TEXT("mimeType"), GetMimeTypeForImagePath(ReferencePath));
            InlineData->SetStringField(TEXT("data"), FBase64::Encode(ImageBytes));

            TSharedPtr<FJsonObject> ImagePart = MakeShared<FJsonObject>();
            ImagePart->SetObjectField(TEXT("inlineData"), InlineData);
            Parts.Add(MakeShared<FJsonValueObject>(ImagePart));
        }

        TSharedPtr<FJsonObject> ContentObject = MakeShared<FJsonObject>();
        ContentObject->SetArrayField(TEXT("parts"), Parts);

        TSharedPtr<FJsonObject> GenerationConfig = MakeShared<FJsonObject>();
        GenerationConfig->SetArrayField(
            TEXT("responseModalities"),
            {
                MakeShared<FJsonValueString>(TEXT("IMAGE"))
            });
        GenerationConfig->SetNumberField(TEXT("candidateCount"), FMath::Clamp(ImageCount, 1, 4));

        TSharedPtr<FJsonObject> RequestBody = MakeShared<FJsonObject>();
        RequestBody->SetArrayField(
            TEXT("contents"),
            {
                MakeShared<FJsonValueObject>(ContentObject)
            });
        RequestBody->SetObjectField(TEXT("generationConfig"), GenerationConfig);
        return RequestBody;
    }

    bool TryExtractGeminiImageBytes(const FString& ResponseBody, TArray<TArray<uint8>>& OutImageBytesArray, FString& OutErrorMessage)
    {
        const TSharedPtr<FJsonObject> ResponseJson = ParseJsonObject(ResponseBody);
        if (!ResponseJson.IsValid())
        {
            OutErrorMessage = FString::Printf(TEXT("Gemini image response was invalid: %s"), *LimitForDiagnostics(ResponseBody));
            return false;
        }

        if (ResponseJson->HasTypedField<EJson::Object>(TEXT("error")))
        {
            const TSharedPtr<FJsonObject> ErrorObject = ResponseJson->GetObjectField(TEXT("error"));
            if (ErrorObject.IsValid() && ErrorObject->HasField(TEXT("message")))
            {
                OutErrorMessage = ErrorObject->GetStringField(TEXT("message")).TrimStartAndEnd();
                return false;
            }
        }

        const TArray<TSharedPtr<FJsonValue>>* Candidates = nullptr;
        if (!ResponseJson->TryGetArrayField(TEXT("candidates"), Candidates) || !Candidates || Candidates->IsEmpty())
        {
            OutErrorMessage = TEXT("Gemini image response returned no candidates.");
            return false;
        }

        for (const TSharedPtr<FJsonValue>& CandidateValue : *Candidates)
        {
            const TSharedPtr<FJsonObject> CandidateObject = CandidateValue.IsValid() ? CandidateValue->AsObject() : nullptr;
            if (!CandidateObject.IsValid() || !CandidateObject->HasTypedField<EJson::Object>(TEXT("content")))
            {
                continue;
            }

            const TSharedPtr<FJsonObject> ContentObject = CandidateObject->GetObjectField(TEXT("content"));
            const TArray<TSharedPtr<FJsonValue>>* Parts = nullptr;
            if (!ContentObject.IsValid() || !ContentObject->TryGetArrayField(TEXT("parts"), Parts) || !Parts)
            {
                continue;
            }

            for (const TSharedPtr<FJsonValue>& PartValue : *Parts)
            {
                const TSharedPtr<FJsonObject> PartObject = PartValue.IsValid() ? PartValue->AsObject() : nullptr;
                if (!PartObject.IsValid() || !PartObject->HasTypedField<EJson::Object>(TEXT("inlineData")))
                {
                    continue;
                }

                const TSharedPtr<FJsonObject> InlineData = PartObject->GetObjectField(TEXT("inlineData"));
                if (!InlineData.IsValid())
                {
                    continue;
                }

                FString EncodedImage;
                if (!InlineData->TryGetStringField(TEXT("data"), EncodedImage) || EncodedImage.IsEmpty())
                {
                    continue;
                }

                TArray<uint8> DecodedBytes;
                if (FBase64::Decode(EncodedImage, DecodedBytes) && !DecodedBytes.IsEmpty())
                {
                    OutImageBytesArray.Add(MoveTemp(DecodedBytes));
                    continue;
                }

                OutErrorMessage = TEXT("Gemini image response returned invalid inline image data.");
                return false;
            }
        }

        if (OutImageBytesArray.IsEmpty())
        {
            OutErrorMessage = TEXT("Gemini image response did not include any inline image data.");
            return false;
        }

        return true;
    }

    TArray<FAIMediaImageReferenceInput> CollectImageGenerationReferenceInputs(
        const UAIMediaWorkflowAsset* WorkflowAsset,
        const UAIMediaImageGenerationNode* Node,
        const FAIMediaExecutionValue& InputValue)
    {
        TArray<FAIMediaImageReferenceInput> References;
        TSet<FString> AddedPaths;

        auto AddReference = [&References, &AddedPaths](const FGuid& SourceNodeId, const FString& SourceNodeTitle, const FString& FilePath)
        {
            if (FilePath.IsEmpty() || !IsPreviewableImageFile(FilePath) || !FPaths::FileExists(FilePath) || AddedPaths.Contains(FilePath))
            {
                return;
            }

            FAIMediaImageReferenceInput& Reference = References.AddDefaulted_GetRef();
            Reference.Index = References.Num();
            Reference.SourceNodeId = SourceNodeId;
            Reference.SourceNodeTitle = SourceNodeTitle;
            Reference.FilePath = FilePath;
            AddedPaths.Add(FilePath);
        };

        if (WorkflowAsset && Node)
        {
            for (const UEdGraphPin* Pin : Node->Pins)
            {
                if (!Pin || Pin->Direction != EGPD_Input || Pin->PinName != TEXT("Source"))
                {
                    continue;
                }

                for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
                {
                    const UAIMediaGraphNode* SourceNode = LinkedPin ? Cast<UAIMediaGraphNode>(LinkedPin->GetOwningNode()) : nullptr;
                    if (!SourceNode)
                    {
                        continue;
                    }

                    FAIMediaResolvedPreviewData PreviewData;
                    AIMediaPreviewResolver::ResolveDisplayPreviewData(WorkflowAsset, SourceNode, PreviewData);

                    FString PreferredPath;
                    if (IsPreviewableImageFile(PreviewData.FilePath))
                    {
                        PreferredPath = PreviewData.FilePath;
                    }
                    else if (IsPreviewableImageFile(PreviewData.PosterFilePath))
                    {
                        PreferredPath = PreviewData.PosterFilePath;
                    }
                    else
                    {
                        for (const FString& SequenceFile : PreviewData.SequenceFiles)
                        {
                            if (IsPreviewableImageFile(SequenceFile))
                            {
                                PreferredPath = SequenceFile;
                                break;
                            }
                        }
                    }

                    if (PreferredPath.IsEmpty())
                    {
                        if (const FAIMediaNodeOutputSnapshot* Snapshot = WorkflowAsset->FindNodeOutputSnapshot(SourceNode->NodeGuid))
                        {
                            for (const FString& CandidatePath : Snapshot->ResolvedFiles)
                            {
                                if (IsPreviewableImageFile(CandidatePath))
                                {
                                    PreferredPath = CandidatePath;
                                    break;
                                }
                            }
                        }
                    }

                    AddReference(SourceNode->NodeGuid, SourceNode->GetNodeTitle(ENodeTitleType::ListView).ToString(), PreferredPath);
                }
            }
        }

        if (References.IsEmpty())
        {
            for (const FString& FilePath : InputValue.FilePaths)
            {
                AddReference(FGuid(), FString(), FilePath);
            }
        }

        return References;
    }

    FString ResolveImageGenerationPrompt(const FString& Prompt, const TArray<FAIMediaImageReferenceInput>& References)
    {
        FString ResolvedPrompt = Prompt;
        TArray<FAIMediaImageReferenceInput> SortedReferences = References;
        SortedReferences.Sort([](const FAIMediaImageReferenceInput& A, const FAIMediaImageReferenceInput& B)
        {
            return A.Index > B.Index;
        });

        for (const FAIMediaImageReferenceInput& Reference : SortedReferences)
        {
            const FString Token = FString::Printf(TEXT("@%d"), Reference.Index);
            const FString Replacement = FString::Printf(TEXT("reference image %d"), Reference.Index);
            ResolvedPrompt.ReplaceInline(*Token, *Replacement, ESearchCase::CaseSensitive);
        }

        return ResolvedPrompt;
    }

    FString ExtractImageGenerationErrorMessage(const FString& ResponseBody)
    {
        const TSharedPtr<FJsonObject> ResponseJson = ParseJsonObject(ResponseBody);
        if (!ResponseJson.IsValid() || !ResponseJson->HasTypedField<EJson::Object>(TEXT("error")))
        {
            return FString();
        }

        const TSharedPtr<FJsonObject> ErrorObject = ResponseJson->GetObjectField(TEXT("error"));
        if (!ErrorObject.IsValid())
        {
            return FString();
        }

        const FString ErrorMessage = ErrorObject->HasField(TEXT("message"))
            ? ErrorObject->GetStringField(TEXT("message")).TrimStartAndEnd()
            : FString();
        const FString ErrorType = ErrorObject->HasField(TEXT("type"))
            ? ErrorObject->GetStringField(TEXT("type")).TrimStartAndEnd()
            : FString();

        if (ErrorType.Equals(TEXT("usage_limit_reached"), ESearchCase::IgnoreCase)
            || ErrorMessage.Contains(TEXT("usage limit"), ESearchCase::IgnoreCase))
        {
            return TEXT("当前模型的调用额度已用尽，请检查中转站后台额度、套餐限制或更换可用模型后再试。");
        }

        return ErrorMessage;
    }

    FString GetVideoContainerExtension(EAIMediaVideoContainerFormat ContainerFormat)
    {
        switch (ContainerFormat)
        {
        case EAIMediaVideoContainerFormat::M4V:
            return TEXT(".m4v");
        case EAIMediaVideoContainerFormat::MOV:
            return TEXT(".mov");
        case EAIMediaVideoContainerFormat::MP4:
        default:
            return TEXT(".mp4");
        }
    }

    FString GetFFmpegVideoCodecArgument(EAIMediaVideoCodec VideoCodec)
    {
        switch (VideoCodec)
        {
        case EAIMediaVideoCodec::H265:
            return TEXT("libx265");
        case EAIMediaVideoCodec::H264:
        default:
            return TEXT("libx264");
        }
    }

    FString GetFFmpegEncoderPresetArgument(EAIMediaEncoderPreset Preset)
    {
        switch (Preset)
        {
        case EAIMediaEncoderPreset::Fast:
            return TEXT("fast");
        case EAIMediaEncoderPreset::Slow:
            return TEXT("slow");
        case EAIMediaEncoderPreset::Medium:
        default:
            return TEXT("medium");
        }
    }

    FString GetFFmpegPixelFormatArgument(EAIMediaPixelFormat PixelFormat)
    {
        switch (PixelFormat)
        {
        case EAIMediaPixelFormat::YUV422P:
            return TEXT("yuv422p");
        case EAIMediaPixelFormat::YUV444P:
            return TEXT("yuv444p");
        case EAIMediaPixelFormat::YUV420P:
        default:
            return TEXT("yuv420p");
        }
    }

    FString EscapeProcessArg(const FString& Value);

    FString BuildFFmpegEncodeArguments(const FAIMediaVideoEncodeSettings& EncodeSettings, const FString& SequencePattern, const FString& ProgressFilePath, const FString& OutputPath)
    {
        const FString OverwriteFlag = EncodeSettings.bOverwriteOutput ? TEXT("-y") : TEXT("-n");
        const FString CodecArg = GetFFmpegVideoCodecArgument(EncodeSettings.VideoCodec);
        const FString PixelFormat = GetFFmpegPixelFormatArgument(EncodeSettings.PixelFormat);
        const FString Preset = GetFFmpegEncoderPresetArgument(EncodeSettings.EncoderPreset);
        const int32 FrameRate = FMath::Max(1, EncodeSettings.FrameRate);
        const int32 QualityCRF = FMath::Clamp(EncodeSettings.QualityCRF, 0, 51);

        return FString::Printf(
            TEXT("%s -framerate %d -i %s -c:v %s -preset %s -crf %d -pix_fmt %s -movflags +faststart -progress %s -nostats %s"),
            *OverwriteFlag,
            FrameRate,
            *EscapeProcessArg(SequencePattern),
            *CodecArg,
            *Preset,
            QualityCRF,
            *PixelFormat,
            *EscapeProcessArg(ProgressFilePath),
            *EscapeProcessArg(OutputPath));
    }

    FString BuildFFmpegSnapshotArguments(const FString& SourceVideoPath, int32 FrameIndex, const FString& ProgressFilePath, const FString& OutputPath)
    {
        return FString::Printf(
            TEXT("-y -i %s -vf \"select=eq(n\\,%d)\" -frames:v 1 -progress %s -nostats %s"),
            *EscapeProcessArg(SourceVideoPath),
            FMath::Max(0, FrameIndex),
            *EscapeProcessArg(ProgressFilePath),
            *EscapeProcessArg(OutputPath));
    }

    FString BuildFFmpegPreviewSnapshotArguments(const FString& SourceVideoPath, int32 FrameIndex, const FString& ProgressFilePath, const FString& OutputPath)
    {
        return FString::Printf(
            TEXT("-y -i %s -vf \"select=eq(n\\,%d),scale='min(512,iw)':-2\" -frames:v 1 -q:v 4 -progress %s -nostats %s"),
            *EscapeProcessArg(SourceVideoPath),
            FMath::Max(0, FrameIndex),
            *EscapeProcessArg(ProgressFilePath),
            *EscapeProcessArg(OutputPath));
    }

    FString EscapeProcessArg(const FString& Value)
    {
        FString Escaped = Value;
        Escaped.ReplaceInline(TEXT("\""), TEXT("\\\""));
        return FString::Printf(TEXT("\"%s\""), *Escaped);
    }

    FString CopyFileToDirectory(const FString& SourceFilePath, const FString& TargetDirectory, const FString& NamePrefix = FString())
    {
        if (SourceFilePath.IsEmpty() || !FPaths::FileExists(SourceFilePath))
        {
            return FString();
        }

        IFileManager::Get().MakeDirectory(*TargetDirectory, true);
        const FString Filename = FPaths::GetCleanFilename(SourceFilePath);
        const FString TargetFilename = NamePrefix.IsEmpty() ? Filename : FString::Printf(TEXT("%s_%s"), *NamePrefix, *Filename);
        const FString TargetPath = TargetDirectory / TargetFilename;
        if (IFileManager::Get().Copy(*TargetPath, *SourceFilePath, true, true) == COPY_OK)
        {
            return TargetPath;
        }

        return FString();
    }

    void AppendUtf8ToByteArray(TArray<uint8>& Target, const FString& Text)
    {
        FTCHARToUTF8 Converter(*Text);
        Target.Append(reinterpret_cast<const uint8*>(Converter.Get()), Converter.Length());
    }

    void AppendMultipartTextPart(TArray<uint8>& Body, const FString& Boundary, const FString& FieldName, const FString& Value)
    {
        AppendUtf8ToByteArray(Body, FString::Printf(TEXT("--%s\r\n"), *Boundary));
        AppendUtf8ToByteArray(Body, FString::Printf(TEXT("Content-Disposition: form-data; name=\"%s\"\r\n\r\n"), *FieldName));
        AppendUtf8ToByteArray(Body, Value);
        AppendUtf8ToByteArray(Body, TEXT("\r\n"));
    }

    bool AppendMultipartFilePart(TArray<uint8>& Body, const FString& Boundary, const FString& FieldName, const FString& FilePath)
    {
        TArray<uint8> FileBytes;
        if (!FFileHelper::LoadFileToArray(FileBytes, *FilePath))
        {
            return false;
        }

        AppendUtf8ToByteArray(Body, FString::Printf(TEXT("--%s\r\n"), *Boundary));
        AppendUtf8ToByteArray(Body, FString::Printf(
            TEXT("Content-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\n"),
            *FieldName,
            *FPaths::GetCleanFilename(FilePath)));
        AppendUtf8ToByteArray(Body, FString::Printf(TEXT("Content-Type: %s\r\n\r\n"), *GetMimeTypeForImagePath(FilePath)));
        Body.Append(FileBytes);
        AppendUtf8ToByteArray(Body, TEXT("\r\n"));
        return true;
    }

    void PersistWorkflowAssetToDisk(UAIMediaWorkflowAsset* WorkflowAsset)
    {
        if (!WorkflowAsset)
        {
            return;
        }

        UPackage* Package = WorkflowAsset->GetOutermost();
        if (!Package || Package == GetTransientPackage())
        {
            return;
        }

        const FString PackageName = Package->GetName();
        if (!FPackageName::IsValidLongPackageName(PackageName))
        {
            return;
        }

        const FString PackageFileName = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
        FSavePackageArgs SaveArgs;
        SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
        SaveArgs.SaveFlags = SAVE_NoError;
        SaveArgs.Error = GWarn;
        UPackage::SavePackage(Package, WorkflowAsset, *PackageFileName, SaveArgs);
    }

    FString GetFFmpegExecutableName()
    {
#if PLATFORM_WINDOWS
        return TEXT("ffmpeg.exe");
#else
        return TEXT("ffmpeg");
#endif
    }

    FString GetFFprobeExecutableName()
    {
#if PLATFORM_WINDOWS
        return TEXT("ffprobe.exe");
#else
        return TEXT("ffprobe");
#endif
    }

    FString GetExecutableLookupCommand()
    {
#if PLATFORM_WINDOWS
        return TEXT("where.exe");
#else
        return TEXT("/usr/bin/which");
#endif
    }

    FString GetFFmpegLookupToken()
    {
#if PLATFORM_WINDOWS
        return TEXT("ffmpeg");
#else
        return GetFFmpegExecutableName();
#endif
    }

    TArray<FString> GetFFmpegCandidatePaths()
    {
        TArray<FString> CandidatePaths;

#if PLATFORM_WINDOWS
        CandidatePaths =
        {
            TEXT("C:/ffmpeg/bin/ffmpeg.exe"),
            TEXT("C:/Program Files/ffmpeg/bin/ffmpeg.exe"),
            TEXT("C:/Program Files (x86)/ffmpeg/bin/ffmpeg.exe"),
            TEXT("D:/ffmpeg/bin/ffmpeg.exe"),
            TEXT("E:/ffmpeg/bin/ffmpeg.exe"),
            FPaths::Combine(FPlatformProcess::UserSettingsDir(), TEXT("Microsoft/WinGet/Links/ffmpeg.exe")),
            FPaths::Combine(FPlatformProcess::UserDir(), TEXT("AppData/Local/Microsoft/WinGet/Links/ffmpeg.exe"))
        };
#elif PLATFORM_MAC
        CandidatePaths =
        {
            TEXT("/opt/homebrew/bin/ffmpeg"),
            TEXT("/usr/local/bin/ffmpeg"),
            TEXT("/opt/local/bin/ffmpeg"),
            TEXT("/usr/bin/ffmpeg")
        };
#else
        CandidatePaths =
        {
            TEXT("/usr/local/bin/ffmpeg"),
            TEXT("/usr/bin/ffmpeg"),
            TEXT("/bin/ffmpeg"),
            TEXT("/snap/bin/ffmpeg")
        };
#endif

        return CandidatePaths;
    }

    FString FindSiblingExecutable(const FString& ExecutablePath, const FString& SiblingExecutableName)
    {
        if (ExecutablePath.IsEmpty())
        {
            return FString();
        }

        TArray<FString> CandidatePaths;
        CandidatePaths.Add(FPaths::Combine(FPaths::GetPath(ExecutablePath), SiblingExecutableName));

        const FString ExecutableFileName = FPaths::GetCleanFilename(ExecutablePath);
        const FString ExecutableFileNameLower = ExecutableFileName.ToLower();
        const int32 FFmpegTokenIndex = ExecutableFileNameLower.Find(TEXT("ffmpeg"));
        if (FFmpegTokenIndex != INDEX_NONE)
        {
            const FString Prefix = ExecutableFileName.Left(FFmpegTokenIndex);
            const FString Suffix = ExecutableFileName.Mid(FFmpegTokenIndex + 6);
            CandidatePaths.AddUnique(FPaths::Combine(FPaths::GetPath(ExecutablePath), Prefix + SiblingExecutableName + Suffix));
        }

        for (const FString& CandidatePath : CandidatePaths)
        {
            if (FPaths::FileExists(CandidatePath))
            {
                return CandidatePath;
            }
        }

        return FString();
    }

    FString NormalizeToolExecutablePath(const FString& ExecutablePath)
    {
        if (ExecutablePath.IsEmpty() || !FPaths::FileExists(ExecutablePath))
        {
            return FString();
        }

#if PLATFORM_WINDOWS
        const FString ExecutableDirectory = FPaths::GetPath(ExecutablePath);
        const FString ExecutableExtension = FPaths::GetExtension(ExecutablePath, false).ToLower();
        if (ExecutableExtension == TEXT("bat") || ExecutableExtension == TEXT("cmd"))
        {
            FString ScriptText;
            if (!FFileHelper::LoadFileToString(ScriptText, *ExecutablePath))
            {
                return ExecutablePath;
            }

            auto TryResolveBatchPath = [&ExecutableDirectory](FString CandidatePath) -> FString
            {
                CandidatePath.TrimStartAndEndInline();
                CandidatePath.RemoveFromStart(TEXT("\""));
                CandidatePath.RemoveFromEnd(TEXT("\""));
                CandidatePath.ReplaceInline(TEXT("%~dp0"), *(ExecutableDirectory / TEXT("")));

                if (CandidatePath.IsEmpty())
                {
                    return FString();
                }

                if (FPaths::IsRelative(CandidatePath))
                {
                    CandidatePath = FPaths::Combine(ExecutableDirectory, CandidatePath);
                }

                FPaths::NormalizeFilename(CandidatePath);
                FPaths::CollapseRelativeDirectories(CandidatePath);
                return FPaths::FileExists(CandidatePath) ? CandidatePath : FString();
            };

            TArray<FString> Lines;
            ScriptText.ParseIntoArrayLines(Lines, true);
            for (const FString& RawLine : Lines)
            {
                const FString TrimmedLine = RawLine.TrimStartAndEnd();
                if (!TrimmedLine.Contains(TEXT(".exe"), ESearchCase::IgnoreCase))
                {
                    continue;
                }

                int32 SearchStart = 0;
                while (SearchStart < TrimmedLine.Len())
                {
                    int32 OpenQuoteIndex = INDEX_NONE;
                    int32 CloseQuoteIndex = INDEX_NONE;
                    if (!TrimmedLine.FindChar(TEXT('"'), OpenQuoteIndex) || OpenQuoteIndex < SearchStart)
                    {
                        break;
                    }

                    CloseQuoteIndex = TrimmedLine.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, OpenQuoteIndex + 1);
                    if (CloseQuoteIndex == INDEX_NONE)
                    {
                        break;
                    }

                    SearchStart = CloseQuoteIndex + 1;
                    const FString QuotedCandidate = TrimmedLine.Mid(OpenQuoteIndex + 1, CloseQuoteIndex - OpenQuoteIndex - 1);
                    if (!QuotedCandidate.Contains(TEXT(".exe"), ESearchCase::IgnoreCase))
                    {
                        continue;
                    }

                    if (const FString ResolvedPath = TryResolveBatchPath(QuotedCandidate); !ResolvedPath.IsEmpty())
                    {
                        return ResolvedPath;
                    }
                }

                TArray<FString> Tokens;
                TrimmedLine.ParseIntoArrayWS(Tokens, nullptr, true);
                for (const FString& Token : Tokens)
                {
                    if (!Token.Contains(TEXT(".exe"), ESearchCase::IgnoreCase))
                    {
                        continue;
                    }

                    if (const FString ResolvedPath = TryResolveBatchPath(Token); !ResolvedPath.IsEmpty())
                    {
                        return ResolvedPath;
                    }
                }
            }

            return ExecutablePath;
        }
#endif

        FString ScriptText;
        if (!FFileHelper::LoadFileToString(ScriptText, *ExecutablePath))
        {
            return ExecutablePath;
        }

        TArray<FString> Lines;
        ScriptText.ParseIntoArrayLines(Lines, true);
        for (const FString& RawLine : Lines)
        {
            const FString TrimmedLine = RawLine.TrimStartAndEnd();
            if (!TrimmedLine.StartsWith(TEXT("exec ")))
            {
                continue;
            }

            TArray<FString> Tokens;
            TrimmedLine.ParseIntoArrayWS(Tokens, nullptr, true);
            for (int32 Index = Tokens.Num() - 1; Index >= 0; --Index)
            {
                FString Token = Tokens[Index].TrimStartAndEnd();
                Token.RemoveFromStart(TEXT("\""));
                Token.RemoveFromEnd(TEXT("\""));
                if (!Token.StartsWith(TEXT("/")) || !FPaths::FileExists(Token))
                {
                    continue;
                }

                return Token;
            }
        }

        return ExecutablePath;
    }

    void CloseExecutionPipes(FAIMediaActiveExecution& Execution)
    {
        if (Execution.ReadPipe || Execution.WritePipe)
        {
            FPlatformProcess::ClosePipe(Execution.ReadPipe, Execution.WritePipe);
            Execution.ReadPipe = nullptr;
            Execution.WritePipe = nullptr;
        }
    }

    FString FindFFmpegExecutablePath()
    {
        for (const FString& Candidate : GetFFmpegCandidatePaths())
        {
            FString Normalized = FPaths::ConvertRelativePathToFull(Candidate);
            FPaths::NormalizeFilename(Normalized);
            FPaths::CollapseRelativeDirectories(Normalized);
            if (FPaths::FileExists(Normalized))
            {
                return Normalized;
            }
        }

        FString StdOut;
        FString StdErr;
        int32 ReturnCode = INDEX_NONE;
        FPlatformProcess::ExecProcess(*GetExecutableLookupCommand(), *GetFFmpegLookupToken(), &ReturnCode, &StdOut, &StdErr);
        if (ReturnCode == 0)
        {
            TArray<FString> Lines;
            StdOut.ParseIntoArrayLines(Lines, true);
            for (FString& Line : Lines)
            {
                Line = Line.TrimStartAndEnd();
                if (!Line.IsEmpty() && FPaths::FileExists(Line))
                {
                    return Line;
                }
            }
        }

        return FString();
    }

    FString ResolveFFmpegExecutablePath(bool bPersistIfFound = false)
    {
        const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
        if (Settings && !Settings->FFmpegExecutable.FilePath.IsEmpty() && FPaths::FileExists(Settings->FFmpegExecutable.FilePath))
        {
            return NormalizeToolExecutablePath(Settings->FFmpegExecutable.FilePath);
        }

        const FString AutoDiscoveredPath = NormalizeToolExecutablePath(FindFFmpegExecutablePath());
        if (bPersistIfFound && !AutoDiscoveredPath.IsEmpty())
        {
            if (UAIMediaEditorSettings* MutableSettings = GetMutableDefault<UAIMediaEditorSettings>())
            {
                MutableSettings->FFmpegExecutable.FilePath = AutoDiscoveredPath;
                MutableSettings->SaveConfig();
            }
        }

        return AutoDiscoveredPath;
    }

    bool TryParseFractionalValue(const FString& TextValue, double& OutValue)
    {
        FString Left;
        FString Right;
        if (TextValue.Split(TEXT("/"), &Left, &Right))
        {
            double Numerator = 0.0;
            double Denominator = 0.0;
            if (LexTryParseString(Numerator, *Left.TrimStartAndEnd()) &&
                LexTryParseString(Denominator, *Right.TrimStartAndEnd()) &&
                !FMath::IsNearlyZero(Denominator))
            {
                OutValue = Numerator / Denominator;
                return true;
            }
        }

        return LexTryParseString(OutValue, *TextValue.TrimStartAndEnd());
    }

    bool TryGetMetadataDouble(const TMap<FString, FString>& Metadata, const FString& Key, double& OutValue)
    {
        const FString* FoundValue = Metadata.Find(Key);
        return FoundValue && TryParseFractionalValue(*FoundValue, OutValue);
    }

    FString FormatMetadataDouble(double Value)
    {
        FString Result = FString::SanitizeFloat(Value, 4);
        while (Result.Contains(TEXT(".")) && Result.EndsWith(TEXT("0")))
        {
            Result = Result.LeftChop(1);
        }
        if (Result.EndsWith(TEXT(".")))
        {
            Result = Result.LeftChop(1);
        }
        return Result;
    }

    double QueryVideoDurationSeconds(const FString& FFmpegExecutable, const FString& VideoPath)
    {
        const FString FFprobeExecutable = FindSiblingExecutable(FFmpegExecutable, GetFFprobeExecutableName());
        if (!FPaths::FileExists(FFprobeExecutable))
        {
            return 0.0;
        }

        FString StdOut;
        FString StdErr;
        const FString Args = FString::Printf(TEXT("-v error -show_entries format=duration -of default=noprint_wrappers=1:nokey=1 %s"), *EscapeProcessArg(VideoPath));
        int32 ReturnCode = INDEX_NONE;
        FPlatformProcess::ExecProcess(*FFprobeExecutable, *Args, &ReturnCode, &StdOut, &StdErr);
        if (ReturnCode != 0)
        {
            return 0.0;
        }

        double DurationSeconds = 0.0;
        LexTryParseString(DurationSeconds, *StdOut.TrimStartAndEnd());
        return DurationSeconds;
    }

    double QueryVideoFrameRate(const FString& FFmpegExecutable, const FString& VideoPath)
    {
        const FString FFprobeExecutable = FindSiblingExecutable(FFmpegExecutable, GetFFprobeExecutableName());
        if (!FPaths::FileExists(FFprobeExecutable))
        {
            return 0.0;
        }

        FString StdOut;
        FString StdErr;
        const FString Args = FString::Printf(TEXT("-v error -select_streams v:0 -show_entries stream=avg_frame_rate -of default=noprint_wrappers=1:nokey=1 %s"), *EscapeProcessArg(VideoPath));
        int32 ReturnCode = INDEX_NONE;
        FPlatformProcess::ExecProcess(*FFprobeExecutable, *Args, &ReturnCode, &StdOut, &StdErr);
        if (ReturnCode != 0)
        {
            return 0.0;
        }

        double FrameRate = 0.0;
        return TryParseFractionalValue(StdOut, FrameRate) ? FrameRate : 0.0;
    }

    FString GenerateVideoPosterFrame(const FString& FFmpegExecutable, const FString& VideoPath, const FString& CacheDirectory)
    {
        if (FFmpegExecutable.IsEmpty() || VideoPath.IsEmpty() || !FPaths::FileExists(FFmpegExecutable) || !FPaths::FileExists(VideoPath))
        {
            return FString();
        }

        const FString PosterDirectory = CacheDirectory / TEXT("ImportedVideoPosters");
        IFileManager::Get().MakeDirectory(*PosterDirectory, true);

        const FString VideoStem = FPaths::GetBaseFilename(VideoPath);
        const uint32 PathHash = GetTypeHash(VideoPath);
        const FString PosterPath = PosterDirectory / FString::Printf(TEXT("%s_%08x.png"), *VideoStem, PathHash);
        const FString ProgressPath = PosterDirectory / FString::Printf(TEXT("%s_%08x.progress"), *VideoStem, PathHash);

        DeleteFileWithRetries(PosterPath);
        IFileManager::Get().Delete(*ProgressPath, false, true, true);

        FString StdOut;
        FString StdErr;
        const FString Args = BuildFFmpegSnapshotArguments(VideoPath, 0, ProgressPath, PosterPath);
        int32 ReturnCode = INDEX_NONE;
        FPlatformProcess::ExecProcess(*FFmpegExecutable, *Args, &ReturnCode, &StdOut, &StdErr);
        IFileManager::Get().Delete(*ProgressPath, false, true, true);

        return (ReturnCode == 0 && FPaths::FileExists(PosterPath)) ? PosterPath : FString();
    }

    double ResolveExecutionFrameRate(const UAIMediaMediaIONode* Node, const FAIMediaExecutionValue& InputValue)
    {
        double FrameRate = 0.0;
        if (TryGetMetadataDouble(InputValue.Metadata, TEXT("frame_rate"), FrameRate) && FrameRate > 0.0)
        {
            return FrameRate;
        }

        return static_cast<double>(FMath::Max(1, Node->VideoEncodeSettings.FrameRate));
    }

    double QueryRenderSequenceFrameRate(const UAIMediaRenderNodeBase* Node)
    {
        if (!Node)
        {
            return 0.0;
        }

        if (ULevelSequence* Sequence = Node->RenderSettings.TargetSequence.LoadSynchronous())
        {
            if (UMovieScene* MovieScene = Sequence->GetMovieScene())
            {
                const FFrameRate DisplayRate = MovieScene->GetDisplayRate();
                if (DisplayRate.Numerator > 0 && DisplayRate.Denominator > 0)
                {
                    return DisplayRate.AsDecimal();
                }
            }
        }

        return 0.0;
    }

    float ParseFFmpegProgressPercent(const FString& ProgressFilePath, float ExpectedTotalWork)
    {
        if (ProgressFilePath.IsEmpty() || !FPaths::FileExists(ProgressFilePath))
        {
            return 0.f;
        }

        FString ProgressText;
        if (!FFileHelper::LoadFileToString(ProgressText, *ProgressFilePath))
        {
            return 0.f;
        }

        TArray<FString> Lines;
        ProgressText.ParseIntoArrayLines(Lines);

        float Progress = 0.f;
        for (const FString& Line : Lines)
        {
            FString Left;
            FString Right;
            if (!Line.Split(TEXT("="), &Left, &Right))
            {
                continue;
            }

            if (Left == TEXT("frame") && ExpectedTotalWork > 0.f)
            {
                int32 FrameValue = 0;
                if (LexTryParseString(FrameValue, *Right))
                {
                    Progress = FMath::Max(Progress, FMath::Clamp((static_cast<float>(FrameValue) / ExpectedTotalWork) * 100.f, 0.f, 99.f));
                }
            }
            else if (Left == TEXT("out_time_ms") && ExpectedTotalWork > 0.f)
            {
                int64 TimeValue = 0;
                if (LexTryParseString(TimeValue, *Right))
                {
                    Progress = FMath::Max(Progress, FMath::Clamp(static_cast<float>(((static_cast<double>(TimeValue) / 1000000.0) / ExpectedTotalWork) * 100.0), 0.f, 99.f));
                }
            }
            else if (Left == TEXT("progress") && Right == TEXT("end"))
            {
                Progress = 100.f;
            }
        }

        return Progress;
    }

    void ConfigureOutputFormat(UMoviePipelinePrimaryConfig* Config, EAIMediaImageFormat ImageFormat)
    {
        if (!Config)
        {
            return;
        }

        UClass* EXROutputClass = LoadClass<UMoviePipelineSetting>(nullptr, TEXT("/Script/MovieRenderPipelineRenderPasses.MoviePipelineImageSequenceOutput_EXR"));
        const TArray<TSubclassOf<UMoviePipelineSetting>> OutputClasses = {
            UMoviePipelineImageSequenceOutput_PNG::StaticClass(),
            UMoviePipelineImageSequenceOutput_JPG::StaticClass(),
            EXROutputClass
        };

        for (const TSubclassOf<UMoviePipelineSetting>& OutputClass : OutputClasses)
        {
            if (UMoviePipelineSetting* Setting = Config->FindSettingByClass(OutputClass, true, true))
            {
                Config->RemoveSetting(Setting);
            }
        }

        switch (ImageFormat)
        {
        case EAIMediaImageFormat::JPG:
            Config->FindOrAddSettingByClass(UMoviePipelineImageSequenceOutput_JPG::StaticClass(), true, true);
            break;
        case EAIMediaImageFormat::EXR:
            if (EXROutputClass)
            {
                Config->FindOrAddSettingByClass(EXROutputClass, true, true);
            }
            else
            {
                Config->FindOrAddSettingByClass(UMoviePipelineImageSequenceOutput_PNG::StaticClass(), true, true);
            }
            break;
        case EAIMediaImageFormat::PNG:
        default:
            Config->FindOrAddSettingByClass(UMoviePipelineImageSequenceOutput_PNG::StaticClass(), true, true);
            break;
        }
    }

    void EnsureNonTSRAntiAliasing(UMoviePipelinePrimaryConfig* Config)
    {
        if (!Config)
        {
            return;
        }

        UMoviePipelineAntiAliasingSetting* AntiAliasingSetting = Config->FindSetting<UMoviePipelineAntiAliasingSetting>();
        if (!AntiAliasingSetting)
        {
            AntiAliasingSetting = Cast<UMoviePipelineAntiAliasingSetting>(Config->FindOrAddSettingByClass(UMoviePipelineAntiAliasingSetting::StaticClass(), true, true));
        }

        if (!AntiAliasingSetting)
        {
            return;
        }

        if (UE::MovieRenderPipeline::GetEffectiveAntiAliasingMethod(AntiAliasingSetting) != EAntiAliasingMethod::AAM_TSR)
        {
            return;
        }

        AntiAliasingSetting->bOverrideAntiAliasing = true;
        AntiAliasingSetting->AntiAliasingMethod = EAntiAliasingMethod::AAM_TemporalAA;
        AntiAliasingSetting->SpatialSampleCount = FMath::Max(1, AntiAliasingSetting->SpatialSampleCount);
        AntiAliasingSetting->TemporalSampleCount = FMath::Max(1, AntiAliasingSetting->TemporalSampleCount);

        UE_LOG(LogTemp, Warning, TEXT("[AIMedia][Render] Overriding Movie Render Queue anti-aliasing from TSR to TemporalAA to avoid runtime shader precache ensure."));
    }

    UMoviePipelinePrimaryConfig* CreateDefaultRenderConfig(UObject* Outer, const FAIMediaRenderNodeSettings& RenderSettings, const FString& OutputDirectory)
    {
        UMoviePipelinePrimaryConfig* Config = NewObject<UMoviePipelinePrimaryConfig>(Outer, NAME_None, RF_Transient);
        if (!Config)
        {
            return nullptr;
        }

        UMoviePipelineOutputSetting* OutputSetting = Cast<UMoviePipelineOutputSetting>(Config->FindOrAddSettingByClass(UMoviePipelineOutputSetting::StaticClass(), true, true));
        if (OutputSetting)
        {
            OutputSetting->OutputDirectory.Path = OutputDirectory;
            OutputSetting->FileNameFormat = RenderSettings.FileNameFormat;
            OutputSetting->OutputResolution = RenderSettings.bOverrideResolution ? RenderSettings.OutputResolution : FIntPoint(1920, 1080);
            OutputSetting->bUseCustomPlaybackRange = RenderSettings.bOverrideFrameRange;
            if (RenderSettings.bOverrideFrameRange)
            {
                OutputSetting->CustomStartFrame = RenderSettings.CustomStartFrame;
                OutputSetting->CustomEndFrame = RenderSettings.CustomEndFrame;
            }
        }

        Config->FindOrAddSettingByClass(UMoviePipelineDeferredPassBase::StaticClass(), true, false);
        ConfigureOutputFormat(Config, RenderSettings.OutputFormat);
        EnsureNonTSRAntiAliasing(Config);
        return Config;
    }

    TSharedPtr<FJsonObject> ParseJsonObject(const FString& JsonString)
    {
        TSharedPtr<FJsonObject> JsonObject;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);
        FJsonSerializer::Deserialize(Reader, JsonObject);
        return JsonObject;
    }

    TSharedPtr<FJsonValue> MakeJsonValueFromString(const FString& StringValue)
    {
        if (StringValue.Equals(TEXT("true"), ESearchCase::IgnoreCase))
        {
            return MakeShared<FJsonValueBoolean>(true);
        }
        if (StringValue.Equals(TEXT("false"), ESearchCase::IgnoreCase))
        {
            return MakeShared<FJsonValueBoolean>(false);
        }

        double NumericValue = 0.0;
        if (FDefaultValueHelper::ParseDouble(StringValue, NumericValue))
        {
            return MakeShared<FJsonValueNumber>(NumericValue);
        }

        return MakeShared<FJsonValueString>(StringValue);
    }

    void ApplyJsonOverride(TSharedPtr<FJsonObject> JsonObject, const FString& Path, const FString& Value)
    {
        if (!JsonObject.IsValid())
        {
            return;
        }

        TArray<FString> Segments;
        Path.ParseIntoArray(Segments, TEXT("."), true);
        if (Segments.IsEmpty())
        {
            return;
        }

        TSharedPtr<FJsonObject> Current = JsonObject;
        for (int32 Index = 0; Index < Segments.Num() - 1; ++Index)
        {
            const FString& Segment = Segments[Index];
            if (!Current->HasTypedField<EJson::Object>(Segment))
            {
                Current->SetObjectField(Segment, MakeShared<FJsonObject>());
            }

            Current = Current->GetObjectField(Segment);
        }

        Current->SetField(Segments.Last(), MakeJsonValueFromString(Value));
    }
}

FString UAIMediaEditorSubsystem::GetOrCreateVideoFramePreviewImage(const FString& VideoPath, int32 FrameIndex, bool bLowQuality, const FGuid& RequestingNodeId, const FString& WorkflowPath)
{
    const FString FFmpegExecutable = ResolveFFmpegExecutablePath(false);
    if (FFmpegExecutable.IsEmpty() || VideoPath.IsEmpty() || !FPaths::FileExists(FFmpegExecutable) || !FPaths::FileExists(VideoPath))
    {
        return FString();
    }

    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const FString CacheDirectory = BuildSnapshotPreviewNodeDirectory(
        ResolveProjectRelativeDirectory(Settings->ExportDirectory) / TEXT("_SnapshotPreviewCache"),
        RequestingNodeId);
    IFileManager::Get().MakeDirectory(*CacheDirectory, true);

    const FString CacheKey = BuildSnapshotPreviewCacheKey(VideoPath, FrameIndex, bLowQuality);
    const FString PendingKey = BuildSnapshotPreviewPendingKey(RequestingNodeId, CacheKey);
    const FString PreviewPath = CacheDirectory / FString::Printf(TEXT("%s.%s"), *CacheKey, bLowQuality ? TEXT("jpg") : TEXT("png"));
    const FString ProgressPath = CacheDirectory / FString::Printf(TEXT("%s.progress"), *CacheKey);
    const FString LowQualityFallbackPath = CacheDirectory / FString::Printf(
        TEXT("%s.jpg"),
        *BuildSnapshotPreviewCacheKey(VideoPath, FrameIndex, true));

    if (FPaths::FileExists(PreviewPath))
    {
        return PreviewPath;
    }

    if (!bLowQuality && FPaths::FileExists(LowQualityFallbackPath))
    {
        int32 RequestGeneration = 0;
        {
            FScopeLock Lock(&VideoFramePreviewRequestMutex);
            RequestGeneration = SnapshotPreviewCacheGenerations.FindRef(RequestingNodeId);
            if (!PendingVideoFramePreviewKeys.Contains(PendingKey))
            {
                PendingVideoFramePreviewKeys.Add(PendingKey);
            }
            else
            {
                return LowQualityFallbackPath;
            }
        }

        TWeakObjectPtr<UAIMediaEditorSubsystem> WeakThis(this);
        Async(EAsyncExecution::ThreadPool, [WeakThis, FFmpegExecutable, VideoPath, FrameIndex, PreviewPath, ProgressPath, PendingKey, RequestingNodeId, WorkflowPath, RequestGeneration]()
        {
            DeleteFileWithRetries(PreviewPath);
            IFileManager::Get().Delete(*ProgressPath, false, true, true);

            FString StdOut;
            FString StdErr;
            const FString Args = BuildFFmpegSnapshotArguments(VideoPath, FrameIndex, ProgressPath, PreviewPath);
            int32 ReturnCode = INDEX_NONE;
            FPlatformProcess::ExecProcess(*FFmpegExecutable, *Args, &ReturnCode, &StdOut, &StdErr);
            IFileManager::Get().Delete(*ProgressPath, false, true, true);

            AsyncTask(ENamedThreads::GameThread, [WeakThis, PreviewPath, ProgressPath, PendingKey, RequestingNodeId, WorkflowPath, ReturnCode, RequestGeneration]()
            {
                if (!WeakThis.IsValid())
                {
                    return;
                }

                bool bIsStaleRequest = false;
                {
                    FScopeLock Lock(&WeakThis->VideoFramePreviewRequestMutex);
                    WeakThis->PendingVideoFramePreviewKeys.Remove(PendingKey);
                    bIsStaleRequest = WeakThis->SnapshotPreviewCacheGenerations.FindRef(RequestingNodeId) != RequestGeneration;
                }

                if (bIsStaleRequest)
                {
                    DeleteFileWithRetries(PreviewPath);
                    IFileManager::Get().Delete(*ProgressPath, false, true, true);
                    return;
                }

                if (ReturnCode == 0 && FPaths::FileExists(PreviewPath) && RequestingNodeId.IsValid())
                {
                    FAIMediaNodeRefreshNotification Notification;
                    Notification.NodeId = RequestingNodeId;
                    Notification.SourceNodeId = RequestingNodeId;
                    Notification.WorkflowPath = WorkflowPath;
                    Notification.Status = EAIMediaNodeExecutionStatus::Succeeded;
                    Notification.UpdatedAt = FDateTime::UtcNow();
                    WeakThis->BroadcastNodeRefreshRequested(Notification);
                }
            });
        });

        return LowQualityFallbackPath;
    }

    int32 RequestGeneration = 0;
    {
        FScopeLock Lock(&VideoFramePreviewRequestMutex);
        RequestGeneration = SnapshotPreviewCacheGenerations.FindRef(RequestingNodeId);
        if (PendingVideoFramePreviewKeys.Contains(PendingKey))
        {
            return FString();
        }
        PendingVideoFramePreviewKeys.Add(PendingKey);
    }

    TWeakObjectPtr<UAIMediaEditorSubsystem> WeakThis(this);
    Async(EAsyncExecution::ThreadPool, [WeakThis, FFmpegExecutable, VideoPath, FrameIndex, bLowQuality, PreviewPath, ProgressPath, PendingKey, RequestingNodeId, WorkflowPath, RequestGeneration]()
    {
        DeleteFileWithRetries(PreviewPath);
        IFileManager::Get().Delete(*ProgressPath, false, true, true);

        FString StdOut;
        FString StdErr;
        const FString Args = bLowQuality
            ? BuildFFmpegPreviewSnapshotArguments(VideoPath, FrameIndex, ProgressPath, PreviewPath)
            : BuildFFmpegSnapshotArguments(VideoPath, FrameIndex, ProgressPath, PreviewPath);
        int32 ReturnCode = INDEX_NONE;
        FPlatformProcess::ExecProcess(*FFmpegExecutable, *Args, &ReturnCode, &StdOut, &StdErr);
        IFileManager::Get().Delete(*ProgressPath, false, true, true);

        AsyncTask(ENamedThreads::GameThread, [WeakThis, PreviewPath, ProgressPath, PendingKey, RequestingNodeId, WorkflowPath, ReturnCode, RequestGeneration]()
        {
            if (!WeakThis.IsValid())
            {
                return;
            }

            bool bIsStaleRequest = false;
            {
                FScopeLock Lock(&WeakThis->VideoFramePreviewRequestMutex);
                WeakThis->PendingVideoFramePreviewKeys.Remove(PendingKey);
                bIsStaleRequest = WeakThis->SnapshotPreviewCacheGenerations.FindRef(RequestingNodeId) != RequestGeneration;
            }

            if (bIsStaleRequest)
            {
                DeleteFileWithRetries(PreviewPath);
                IFileManager::Get().Delete(*ProgressPath, false, true, true);
                return;
            }

            if (ReturnCode == 0 && FPaths::FileExists(PreviewPath) && RequestingNodeId.IsValid())
            {
                FAIMediaNodeRefreshNotification Notification;
                Notification.NodeId = RequestingNodeId;
                Notification.SourceNodeId = RequestingNodeId;
                Notification.WorkflowPath = WorkflowPath;
                Notification.Status = EAIMediaNodeExecutionStatus::Succeeded;
                Notification.UpdatedAt = FDateTime::UtcNow();
                WeakThis->BroadcastNodeRefreshRequested(Notification);
            }
        });
    });

    return FString();
}

TArray<FString> UAIMediaEditorSubsystem::GetOrCreateVideoPreviewSequenceImages(const FString& VideoPath, const FGuid& RequestingNodeId, const FString& WorkflowPath)
{
    const FString FFmpegExecutable = ResolveFFmpegExecutablePath(false);
    if (FFmpegExecutable.IsEmpty() || VideoPath.IsEmpty() || !FPaths::FileExists(FFmpegExecutable) || !FPaths::FileExists(VideoPath))
    {
        return {};
    }

    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const FString NodeCacheDirectory = BuildSnapshotPreviewNodeDirectory(
        ResolveProjectRelativeDirectory(Settings->ExportDirectory) / TEXT("_SnapshotPreviewCache"),
        RequestingNodeId);
    const FString SequenceDirectory = BuildSnapshotPreviewSequenceDirectory(NodeCacheDirectory, VideoPath);
    const FString CompletionMarkerPath = SequenceDirectory / TEXT(".complete");
    const TArray<FString> ExistingFiles = CollectSnapshotPreviewSequenceFiles(SequenceDirectory);

    if (!ExistingFiles.IsEmpty() && FPaths::FileExists(CompletionMarkerPath))
    {
        return ExistingFiles;
    }

    const FString PendingKey = BuildSnapshotPreviewSequencePendingKey(RequestingNodeId, VideoPath);
    int32 RequestGeneration = 0;
    {
        FScopeLock Lock(&VideoFramePreviewRequestMutex);
        RequestGeneration = SnapshotPreviewCacheGenerations.FindRef(RequestingNodeId);
        if (PendingVideoPreviewSequenceKeys.Contains(PendingKey))
        {
            return ExistingFiles;
        }
        PendingVideoPreviewSequenceKeys.Add(PendingKey);
    }

    TWeakObjectPtr<UAIMediaEditorSubsystem> WeakThis(this);
    Async(EAsyncExecution::ThreadPool, [WeakThis, FFmpegExecutable, VideoPath, SequenceDirectory, CompletionMarkerPath, PendingKey, RequestingNodeId, WorkflowPath, RequestGeneration]()
    {
        IFileManager::Get().DeleteDirectory(*SequenceDirectory, false, true);
        IFileManager::Get().MakeDirectory(*SequenceDirectory, true);

        const FString ProgressPath = SequenceDirectory / TEXT("sequence.progress");
        const FString OutputPattern = SequenceDirectory / TEXT("frame_%06d.jpg");
        if (WeakThis.IsValid() && RequestingNodeId.IsValid())
        {
            AsyncTask(ENamedThreads::GameThread, [WeakThis, RequestingNodeId, WorkflowPath]()
            {
                if (!WeakThis.IsValid())
                {
                    return;
                }

                ApplySnapshotPreviewCacheProgress(
                    WorkflowPath,
                    RequestingNodeId,
                    EAIMediaNodeExecutionStatus::Running,
                    0.f,
                    TEXT("Caching Preview"),
                    TEXT("Caching low-res frames"));

                FAIMediaNodeRefreshNotification Notification;
                Notification.NodeId = RequestingNodeId;
                Notification.SourceNodeId = RequestingNodeId;
                Notification.WorkflowPath = WorkflowPath;
                Notification.Status = EAIMediaNodeExecutionStatus::Running;
                Notification.UpdatedAt = FDateTime::UtcNow();
                WeakThis->BroadcastNodeRefreshRequested(Notification);
            });
        }

        const TSharedRef<TAtomic<bool>> bProcessFinished = MakeShared<TAtomic<bool>>(false);
        if (WeakThis.IsValid() && RequestingNodeId.IsValid())
        {
            Async(EAsyncExecution::ThreadPool, [WeakThis, RequestingNodeId, ProgressPath, WorkflowPath, bProcessFinished]()
            {
                while (!bProcessFinished->Load())
                {
                    float ProgressPercent = 0.f;
                    if (TryReadFFmpegPreviewSequenceProgress(ProgressPath, ProgressPercent))
                    {
                        AsyncTask(ENamedThreads::GameThread, [WeakThis, RequestingNodeId, WorkflowPath, ProgressPercent]()
                        {
                            if (!WeakThis.IsValid())
                            {
                                return;
                            }

                            ApplySnapshotPreviewCacheProgress(
                                WorkflowPath,
                                RequestingNodeId,
                                EAIMediaNodeExecutionStatus::Running,
                                FMath::Clamp(ProgressPercent, 1.f, 95.f),
                                TEXT("Caching Preview"),
                                TEXT("Caching low-res frames"));

                            FAIMediaNodeRefreshNotification Notification;
                            Notification.NodeId = RequestingNodeId;
                            Notification.SourceNodeId = RequestingNodeId;
                            Notification.WorkflowPath = WorkflowPath;
                            Notification.Status = EAIMediaNodeExecutionStatus::Running;
                            Notification.UpdatedAt = FDateTime::UtcNow();
                            WeakThis->BroadcastNodeRefreshRequested(Notification);
                        });
                    }

                    FPlatformProcess::Sleep(0.08f);
                }
            });
        }

        FString StdOut;
        FString StdErr;
        const FString Args = BuildFFmpegPreviewSequenceArguments(VideoPath, ProgressPath, OutputPattern);
        int32 ReturnCode = INDEX_NONE;
        FPlatformProcess::ExecProcess(*FFmpegExecutable, *Args, &ReturnCode, &StdOut, &StdErr);
        bProcessFinished->Store(true);
        IFileManager::Get().Delete(*ProgressPath, false, true, true);

        AsyncTask(ENamedThreads::GameThread, [WeakThis, SequenceDirectory, CompletionMarkerPath, PendingKey, RequestingNodeId, WorkflowPath, ReturnCode, RequestGeneration]()
        {
            if (!WeakThis.IsValid())
            {
                return;
            }

            bool bIsStaleRequest = false;
            {
                FScopeLock Lock(&WeakThis->VideoFramePreviewRequestMutex);
                WeakThis->PendingVideoPreviewSequenceKeys.Remove(PendingKey);
                bIsStaleRequest = WeakThis->SnapshotPreviewCacheGenerations.FindRef(RequestingNodeId) != RequestGeneration;
            }

            if (bIsStaleRequest)
            {
                Async(EAsyncExecution::ThreadPool, [SequenceDirectory]()
                {
                    IFileManager::Get().DeleteDirectory(*SequenceDirectory, false, true);
                });
                return;
            }

            const TArray<FString> SequenceFiles = CollectSnapshotPreviewSequenceFiles(SequenceDirectory);
            if (ReturnCode == 0 && !SequenceFiles.IsEmpty())
            {
                FFileHelper::SaveStringToFile(TEXT("ok"), *CompletionMarkerPath);

                ApplySnapshotPreviewCacheProgress(
                    WorkflowPath,
                    RequestingNodeId,
                    EAIMediaNodeExecutionStatus::Succeeded,
                    100.f,
                    TEXT("Preview Cached"),
                    TEXT("Preview Cached"));

                FAIMediaNodeRefreshNotification Notification;
                Notification.NodeId = RequestingNodeId;
                Notification.SourceNodeId = RequestingNodeId;
                Notification.WorkflowPath = WorkflowPath;
                Notification.Status = EAIMediaNodeExecutionStatus::Succeeded;
                Notification.PreviewSequenceFiles = SequenceFiles;
                Notification.UpdatedAt = FDateTime::UtcNow();
                WeakThis->BroadcastNodeRefreshRequested(Notification);
            }
            else
            {
                ApplySnapshotPreviewCacheProgress(
                    WorkflowPath,
                    RequestingNodeId,
                    EAIMediaNodeExecutionStatus::Idle,
                    0.f,
                    FString(),
                    TEXT("Idle"));

                FAIMediaNodeRefreshNotification Notification;
                Notification.NodeId = RequestingNodeId;
                Notification.SourceNodeId = RequestingNodeId;
                Notification.WorkflowPath = WorkflowPath;
                Notification.Status = EAIMediaNodeExecutionStatus::Cancelled;
                Notification.UpdatedAt = FDateTime::UtcNow();
                WeakThis->BroadcastNodeRefreshRequested(Notification);
            }
        });
    });

    return ExistingFiles;
}

void UAIMediaEditorSubsystem::ClearSnapshotFramePreviewCache(const FGuid& NodeId)
{
    if (!NodeId.IsValid())
    {
        return;
    }

    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const FString BaseCacheDirectory = ResolveProjectRelativeDirectory(Settings->ExportDirectory) / TEXT("_SnapshotPreviewCache");
    const FString NodeCacheDirectory = BuildSnapshotPreviewNodeDirectory(BaseCacheDirectory, NodeId);

    {
        FScopeLock Lock(&VideoFramePreviewRequestMutex);
        SnapshotPreviewCacheGenerations.FindOrAdd(NodeId)++;
        const FString NodeKeyPrefix = NodeId.ToString(EGuidFormats::Digits);
        for (auto It = PendingVideoFramePreviewKeys.CreateIterator(); It; ++It)
        {
            if (It->StartsWith(NodeKeyPrefix))
            {
                It.RemoveCurrent();
            }
        }
    }

    Async(EAsyncExecution::ThreadPool, [NodeCacheDirectory]()
    {
        IFileManager::Get().DeleteDirectory(*NodeCacheDirectory, false, true);
    });
}

void UAIMediaEditorSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UAIMediaEditorSubsystem::Tick));
}

void UAIMediaEditorSubsystem::Deinitialize()
{
    FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
    WorkflowRuns.Reset();
    ActiveExecutions.Reset();
    PendingPreviewRefreshes.Reset();
    Jobs.Reset();
}

void UAIMediaEditorSubsystem::ExecuteWorkflow(UAIMediaWorkflowAsset* WorkflowAsset)
{
    if (!WorkflowAsset || !WorkflowAsset->Graph)
    {
        return;
    }

    ResetWorkflowNodes(WorkflowAsset);

    FAIMediaWorkflowRun Run;
    Run.RunId = FGuid::NewGuid();
    Run.WorkflowAsset = WorkflowAsset;

    BuildSubgraphForNode(WorkflowAsset, nullptr, Run, true);
    Run.ExplicitExecutionNodeIds = Run.PendingNodeIds;

    WorkflowRuns.Add(MoveTemp(Run));
    StartReadyNodes();
}

void UAIMediaEditorSubsystem::ExecuteNode(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* TargetNode)
{
    if (!WorkflowAsset || !WorkflowAsset->Graph || !TargetNode)
    {
        return;
    }

    ResetWorkflowNodes(WorkflowAsset);

    FAIMediaWorkflowRun Run;
    Run.RunId = FGuid::NewGuid();
    Run.WorkflowAsset = WorkflowAsset;
    BuildSubgraphForNode(WorkflowAsset, TargetNode, Run, true);
    if (Run.Nodes.IsEmpty())
    {
        return;
    }

    Run.ExplicitExecutionNodeIds = Run.PendingNodeIds;

    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ExecuteNode] Target=%s Class=%s Nodes=%d"),
        *GetNodeDisplayName(TargetNode), *TargetNode->GetClass()->GetName(), Run.Nodes.Num());

    WorkflowRuns.Add(MoveTemp(Run));
    StartReadyNodes();
}

void UAIMediaEditorSubsystem::ExecuteNodeOnly(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* TargetNode)
{
    if (!WorkflowAsset || !WorkflowAsset->Graph || !TargetNode)
    {
        return;
    }

    FAIMediaWorkflowRun Run;
    Run.RunId = FGuid::NewGuid();
    Run.WorkflowAsset = WorkflowAsset;
    BuildSubgraphForNode(WorkflowAsset, TargetNode, Run, false);
    if (Run.Nodes.IsEmpty())
    {
        return;
    }

    Run.ExplicitExecutionNodeIds = Run.PendingNodeIds;
    ResetWorkflowNodes(WorkflowAsset, &Run.ExplicitExecutionNodeIds);

    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ExecuteNodeOnly] Target=%s Class=%s Nodes=%d"),
        *GetNodeDisplayName(TargetNode), *TargetNode->GetClass()->GetName(), Run.Nodes.Num());

    WorkflowRuns.Add(MoveTemp(Run));
    StartReadyNodes();
}

void UAIMediaEditorSubsystem::CancelNodeJob(const FGuid& JobId)
{
    if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Item)
    {
        return Item.JobId == JobId;
    }))
    {
        if (ActiveExecution->Executor)
        {
            ActiveExecution->Executor->CancelAllJobs();
        }
        if (ActiveExecution->HttpRequest.IsValid())
        {
            ActiveExecution->HttpRequest->CancelRequest();
        }
        if (ActiveExecution->ProcessHandle.IsValid())
        {
            FPlatformProcess::TerminateProc(ActiveExecution->ProcessHandle, true);
        }
        ActiveExecution->bCompleted = true;
        ActiveExecution->bSucceeded = false;
        ActiveExecution->ErrorMessage = TEXT("Cancelled");
        UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Cancelled, 0.f, TEXT("Cancelled"), TEXT("Cancelled"));
    }
}

TArray<FAIMediaJob> UAIMediaEditorSubsystem::GetJobsForWorkflow(const FString& WorkflowPath) const
{
    TArray<FAIMediaJob> Result;
    for (const FAIMediaJob& Job : Jobs)
    {
        if (Job.WorkflowPath == WorkflowPath)
        {
            Result.Add(Job);
        }
    }
    return Result;
}

TArray<FAIMediaJob> UAIMediaEditorSubsystem::GetJobsForWorkflowAsset(UAIMediaWorkflowAsset* WorkflowAsset) const
{
    return WorkflowAsset ? GetJobsForWorkflow(WorkflowAsset->GetPathName()) : TArray<FAIMediaJob>{};
}

void UAIMediaEditorSubsystem::RequestPreviewFileRelease(const FString& FilePath)
{
    if (!FilePath.IsEmpty())
    {
        PreviewFileReleaseRequested.Broadcast(FilePath);
    }
}

void UAIMediaEditorSubsystem::RequestPreviewFileResume(const FString& FilePath)
{
    if (!FilePath.IsEmpty())
    {
        PreviewFileResumeRequested.Broadcast(FilePath);
    }
}

bool UAIMediaEditorSubsystem::IsWorkflowRunning(UAIMediaWorkflowAsset* WorkflowAsset) const
{
    if (!WorkflowAsset)
    {
        return false;
    }

    const FString WorkflowPath = WorkflowAsset->GetPathName();
    for (const FAIMediaJob& Job : Jobs)
    {
        if (Job.WorkflowPath == WorkflowPath &&
            (Job.Status == EAIMediaNodeExecutionStatus::Queued || Job.Status == EAIMediaNodeExecutionStatus::Running))
        {
            return true;
        }
    }

    return false;
}

bool UAIMediaEditorSubsystem::Tick(float DeltaTime)
{
    StartReadyNodes();
    UpdateActiveExecutions(DeltaTime);
    ProcessPendingPreviewRefreshes();
    return true;
}

void UAIMediaEditorSubsystem::QueuePreviewNodeRefresh(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* PreviewNode, const FString& SourceOutputPath)
{
    if (!WorkflowAsset || !PreviewNode || SourceOutputPath.IsEmpty())
    {
        return;
    }

    if (FAIMediaPendingPreviewRefresh* ExistingPending = PendingPreviewRefreshes.FindByPredicate([WorkflowAsset, PreviewNode](const FAIMediaPendingPreviewRefresh& Pending)
    {
        return Pending.WorkflowAsset.Get() == WorkflowAsset && Pending.PreviewNode.Get() == PreviewNode;
    }))
    {
        ExistingPending->SourceOutputPath = SourceOutputPath;
        ExistingPending->NextAttemptSeconds = FPlatformTime::Seconds() + 0.1;
        ExistingPending->RemainingAttempts = FMath::Max(ExistingPending->RemainingAttempts, 8);
        return;
    }

    FAIMediaPendingPreviewRefresh& Pending = PendingPreviewRefreshes.AddDefaulted_GetRef();
    Pending.WorkflowAsset = WorkflowAsset;
    Pending.PreviewNode = PreviewNode;
    Pending.SourceOutputPath = SourceOutputPath;
    Pending.NextAttemptSeconds = FPlatformTime::Seconds() + 0.05;
    Pending.RemainingAttempts = 8;
    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][QueuePreviewNodeRefresh] Node=%s SourceOutput=%s"),
        *GetNodeDisplayName(PreviewNode), *SourceOutputPath);
}

void UAIMediaEditorSubsystem::ProcessPendingPreviewRefreshes()
{
    if (PendingPreviewRefreshes.IsEmpty())
    {
        return;
    }

    const double NowSeconds = FPlatformTime::Seconds();
    for (int32 Index = PendingPreviewRefreshes.Num() - 1; Index >= 0; --Index)
    {
        FAIMediaPendingPreviewRefresh& Pending = PendingPreviewRefreshes[Index];
        if (NowSeconds < Pending.NextAttemptSeconds)
        {
            continue;
        }

        UAIMediaWorkflowAsset* WorkflowAsset = Pending.WorkflowAsset.Get();
        UAIMediaGraphNode* PreviewNode = Pending.PreviewNode.Get();
        if (!WorkflowAsset || !PreviewNode)
        {
            PendingPreviewRefreshes.RemoveAtSwap(Index);
            continue;
        }

        if (!DoesRefreshSourceExist(Pending.SourceOutputPath))
        {
            UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ProcessPendingPreviewRefreshes] Waiting source=%s attempts=%d"),
                *Pending.SourceOutputPath, Pending.RemainingAttempts);
            --Pending.RemainingAttempts;
            if (Pending.RemainingAttempts <= 0)
            {
                PendingPreviewRefreshes.RemoveAtSwap(Index);
            }
            else
            {
                Pending.NextAttemptSeconds = NowSeconds + 0.25;
            }
            continue;
        }

        UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ProcessPendingPreviewRefreshes] Refreshing node=%s source=%s"),
            *GetNodeDisplayName(PreviewNode), *Pending.SourceOutputPath);
        ExecuteNodeOnly(WorkflowAsset, PreviewNode);
        if (IsRealtimeNodeDisplayReady(WorkflowAsset, PreviewNode))
        {
            UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ProcessPendingPreviewRefreshes] Ready node=%s kind=%s path=%s"),
                *GetNodeDisplayName(PreviewNode),
                *DescribePreviewKind(PreviewNode->ProgressInfo.PreviewKind),
                *PreviewNode->ProgressInfo.PreviewFilePath);
            PendingPreviewRefreshes.RemoveAtSwap(Index);
            continue;
        }

        --Pending.RemainingAttempts;
        if (Pending.RemainingAttempts <= 0)
        {
            PendingPreviewRefreshes.RemoveAtSwap(Index);
        }
        else
        {
            Pending.NextAttemptSeconds = NowSeconds + 0.25;
        }
    }
}

void UAIMediaEditorSubsystem::FlushDeferredRealtimeExecutions()
{
    if (DeferredRealtimeExecutions.IsEmpty())
    {
        return;
    }

    TArray<FAIMediaDeferredRealtimeExecution> PendingExecutions = MoveTemp(DeferredRealtimeExecutions);
    DeferredRealtimeExecutions.Reset();

    for (const FAIMediaDeferredRealtimeExecution& PendingExecution : PendingExecutions)
    {
        UAIMediaWorkflowAsset* WorkflowAsset = PendingExecution.WorkflowAsset.Get();
        UAIMediaGraphNode* Node = PendingExecution.Node.Get();
        if (!WorkflowAsset || !Node)
        {
            continue;
        }

        ExecuteNodeOnly(WorkflowAsset, Node);
        if (!IsRealtimeNodeDisplayReady(WorkflowAsset, Node) && !PendingExecution.SourceOutputPath.IsEmpty())
        {
            QueuePreviewNodeRefresh(WorkflowAsset, Node, PendingExecution.SourceOutputPath);
        }
    }
}

void UAIMediaEditorSubsystem::ResetWorkflowNodes(UAIMediaWorkflowAsset* WorkflowAsset, const TSet<FGuid>* NodeFilter) const
{
    for (UEdGraphNode* GraphNode : WorkflowAsset->Graph->Nodes)
    {
        if (UAIMediaGraphNode* Node = Cast<UAIMediaGraphNode>(GraphNode))
        {
            if (NodeFilter && !NodeFilter->Contains(Node->NodeGuid))
            {
                continue;
            }
            Node->ResetExecutionState();
        }
    }
}

void UAIMediaEditorSubsystem::BuildSubgraphForNode(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* TargetNode, FAIMediaWorkflowRun& OutRun, bool bIncludeUpstreamDependencies) const
{
    if (!WorkflowAsset || !WorkflowAsset->Graph)
    {
        return;
    }

    TSet<FGuid> IncludedNodeIds;
    TArray<UAIMediaGraphNode*> Stack;

    if (TargetNode)
    {
        Stack.Add(TargetNode);
    }
    else
    {
        for (UEdGraphNode* GraphNode : WorkflowAsset->Graph->Nodes)
        {
            if (UAIMediaGraphNode* Node = Cast<UAIMediaGraphNode>(GraphNode))
            {
                Stack.Add(Node);
            }
        }
    }

    while (!Stack.IsEmpty())
    {
        UAIMediaGraphNode* Node = Stack.Pop();
        if (!Node || IncludedNodeIds.Contains(Node->NodeGuid))
        {
            continue;
        }

        IncludedNodeIds.Add(Node->NodeGuid);

        if (!bIncludeUpstreamDependencies && TargetNode)
        {
            continue;
        }

        for (UEdGraphPin* Pin : Node->Pins)
        {
            if (!Pin || Pin->Direction != EGPD_Input)
            {
                continue;
            }

            for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
            {
                if (LinkedPin && LinkedPin->GetOwningNode())
                {
                    if (UAIMediaGraphNode* UpstreamNode = Cast<UAIMediaGraphNode>(LinkedPin->GetOwningNode()))
                    {
                        Stack.Add(UpstreamNode);
                    }
                }
            }
        }
    }

    for (UEdGraphNode* GraphNode : WorkflowAsset->Graph->Nodes)
    {
        if (UAIMediaGraphNode* Node = Cast<UAIMediaGraphNode>(GraphNode))
        {
            if (IncludedNodeIds.Contains(Node->NodeGuid))
            {
                OutRun.Nodes.Add(Node);
                OutRun.PendingNodeIds.Add(Node->NodeGuid);
            }
        }
    }
}

void UAIMediaEditorSubsystem::StartReadyNodes()
{
    TGuardValue<bool> GuardStartingReadyNodes(bIsStartingReadyNodes, true);
    for (int32 RunIndex = 0; RunIndex < WorkflowRuns.Num(); ++RunIndex)
    {
        FAIMediaWorkflowRun& Run = WorkflowRuns[RunIndex];
        if (Run.bFinished || !Run.WorkflowAsset.IsValid())
        {
            continue;
        }

        TArray<FGuid> ReadyNodes;
        for (const TWeakObjectPtr<UAIMediaGraphNode>& WeakNode : Run.Nodes)
        {
            UAIMediaGraphNode* Node = WeakNode.Get();
            if (!Node || !Run.PendingNodeIds.Contains(Node->NodeGuid))
            {
                continue;
            }

            bool bHasFailedDependency = false;
            for (UEdGraphPin* Pin : Node->Pins)
            {
                if (!Pin || Pin->Direction != EGPD_Input)
                {
                    continue;
                }

                for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
                {
                    if (LinkedPin && LinkedPin->GetOwningNode())
                    {
                        const FGuid SourceId = LinkedPin->GetOwningNode()->NodeGuid;
                        if (Run.FailedNodeIds.Contains(SourceId))
                        {
                            bHasFailedDependency = true;
                        }
                    }
                }
            }

            if (bHasFailedDependency)
            {
                Run.PendingNodeIds.Remove(Node->NodeGuid);
                Run.FailedNodeIds.Add(Node->NodeGuid);
                const FGuid JobId = FGuid::NewGuid();
                FAIMediaJob FailedJob;
                FailedJob.JobId = JobId;
                FailedJob.RunId = Run.RunId;
                FailedJob.NodeId = Node->NodeGuid;
                FailedJob.WorkflowPath = Run.WorkflowAsset->GetPathName();
                FailedJob.WorkflowName = Run.WorkflowAsset->GetName();
                FailedJob.NodeTitle = GetNodeDisplayName(Node);
                FailedJob.Status = EAIMediaNodeExecutionStatus::Failed;
                FailedJob.ErrorMessage = TEXT("Upstream dependency failed.");
                FailedJob.StartedAt = FDateTime::UtcNow();
                FailedJob.UpdatedAt = FailedJob.StartedAt;
                Jobs.Add(FailedJob);
                Node->ApplyProgress({EAIMediaNodeExecutionStatus::Failed, 0.f, TEXT("Dependency Failed"), TEXT("Dependency Failed"), FailedJob.ErrorMessage, FailedJob.StartedAt, FailedJob.UpdatedAt});
                PersistJobSnapshot(FailedJob);
                JobsChanged.Broadcast();
                continue;
            }

            if (AreNodeDependenciesSatisfied(Run, Node))
            {
                ReadyNodes.Add(Node->NodeGuid);
            }
        }

        for (const FGuid& ReadyNodeId : ReadyNodes)
        {
            if (!Run.PendingNodeIds.Contains(ReadyNodeId))
            {
                continue;
            }

            UAIMediaGraphNode* ReadyNode = nullptr;
            for (const TWeakObjectPtr<UAIMediaGraphNode>& WeakNode : Run.Nodes)
            {
                if (WeakNode.IsValid() && WeakNode->NodeGuid == ReadyNodeId)
                {
                    ReadyNode = WeakNode.Get();
                    break;
                }
            }

            if (!ReadyNode)
            {
                continue;
            }

            Run.PendingNodeIds.Remove(ReadyNodeId);
            Run.RunningNodeIds.Add(ReadyNodeId);
            const FAIMediaExecutionValue InputValue = GatherInputValue(Run, ReadyNode);
            StartNodeExecution(Run, ReadyNode, InputValue);
        }

        if (ReadyNodes.IsEmpty() && Run.RunningNodeIds.IsEmpty() && !Run.PendingNodeIds.IsEmpty())
        {
            TArray<FGuid> StalledNodes = Run.PendingNodeIds.Array();
            for (const FGuid& NodeId : StalledNodes)
            {
                UAIMediaGraphNode* StalledNode = nullptr;
                for (const TWeakObjectPtr<UAIMediaGraphNode>& WeakNode : Run.Nodes)
                {
                    if (WeakNode.IsValid() && WeakNode->NodeGuid == NodeId)
                    {
                        StalledNode = WeakNode.Get();
                        break;
                    }
                }

                if (!StalledNode)
                {
                    continue;
                }

                Run.PendingNodeIds.Remove(NodeId);
                Run.FailedNodeIds.Add(NodeId);

                const FGuid JobId = FGuid::NewGuid();
                const FDateTime Now = FDateTime::UtcNow();
                FAIMediaJob FailedJob;
                FailedJob.JobId = JobId;
                FailedJob.RunId = Run.RunId;
                FailedJob.NodeId = StalledNode->NodeGuid;
                FailedJob.WorkflowPath = Run.WorkflowAsset->GetPathName();
                FailedJob.WorkflowName = Run.WorkflowAsset->GetName();
                FailedJob.NodeTitle = GetNodeDisplayName(StalledNode);
                FailedJob.Status = EAIMediaNodeExecutionStatus::Failed;
                FailedJob.ErrorMessage = TEXT("Node could not be scheduled. Check for graph cycles or unsatisfied dependencies.");
                FailedJob.StartedAt = Now;
                FailedJob.UpdatedAt = Now;
                Jobs.Add(FailedJob);
                StalledNode->ApplyProgress({EAIMediaNodeExecutionStatus::Failed, 0.f, TEXT("Scheduling Failed"), TEXT("Scheduling Failed"), FailedJob.ErrorMessage, Now, Now});
                PersistJobSnapshot(FailedJob);
            }

            JobsChanged.Broadcast();
        }

        if (Run.PendingNodeIds.IsEmpty() && Run.RunningNodeIds.IsEmpty())
        {
            FinalizeWorkflowRun(Run.RunId);
        }
    }

    FlushDeferredRealtimeExecutions();
}

bool UAIMediaEditorSubsystem::AreNodeDependenciesSatisfied(const FAIMediaWorkflowRun& Run, UAIMediaGraphNode* Node) const
{
    for (UEdGraphPin* Pin : Node->Pins)
    {
        if (!Pin || Pin->Direction != EGPD_Input)
        {
            continue;
        }

        for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
        {
            if (LinkedPin && LinkedPin->GetOwningNode())
            {
                const FGuid SourceNodeId = LinkedPin->GetOwningNode()->NodeGuid;
                if (!Run.PendingNodeIds.Contains(SourceNodeId) &&
                    !Run.RunningNodeIds.Contains(SourceNodeId) &&
                    !Run.ExplicitExecutionNodeIds.Contains(SourceNodeId))
                {
                    continue;
                }

                if (!Run.CompletedNodeIds.Contains(SourceNodeId))
                {
                    return false;
                }
            }
        }
    }

    return true;
}

FAIMediaExecutionValue UAIMediaEditorSubsystem::GatherInputValue(const FAIMediaWorkflowRun& Run, UAIMediaGraphNode* Node) const
{
    FAIMediaExecutionValue Result;
    Result.DataType = EAIMediaDataType::None;
    TArray<FString> CompareAFiles;
    TArray<FString> CompareBFiles;
    EAIMediaDataType CompareAType = EAIMediaDataType::None;
    EAIMediaDataType CompareBType = EAIMediaDataType::None;
    FString CompareAPreviewPath;
    FString CompareBPreviewPath;
    int32 CompareAPreviewFrameIndex = 0;
    int32 CompareBPreviewFrameIndex = 0;
    EAIMediaPreviewMediaKind CompareAPreviewKind = EAIMediaPreviewMediaKind::None;
    EAIMediaPreviewMediaKind CompareBPreviewKind = EAIMediaPreviewMediaKind::None;

    UAIMediaWorkflowAsset* WorkflowAsset = Run.WorkflowAsset.Get();
    if (!WorkflowAsset || !Node)
    {
        return Result;
    }

    for (UEdGraphPin* Pin : Node->Pins)
    {
        if (!Pin || Pin->Direction != EGPD_Input)
        {
            continue;
        }

        for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
        {
            if (!LinkedPin || !LinkedPin->GetOwningNode())
            {
                continue;
            }

            const UAIMediaGraphNode* SourceNode = Cast<UAIMediaGraphNode>(LinkedPin->GetOwningNode());
            if (!SourceNode)
            {
                continue;
            }

            FAIMediaExecutionValue ResolvedValue;
            FAIMediaNodeProgressInfo ResolvedPreviewInfo;
            const FGuid SourceId = SourceNode->NodeGuid;
            const bool bCanUseTransientRunOutput = !SourceNode->IsRealtimeNode();
            if (bCanUseTransientRunOutput)
            {
                if (const FAIMediaExecutionValue* ExistingOutput = Run.Outputs.Find(SourceId))
                {
                    ResolvedValue = *ExistingOutput;
                    ResolvedPreviewInfo = SourceNode->ProgressInfo;
                    if (ResolvedPreviewInfo.PreviewKind == EAIMediaPreviewMediaKind::None)
                    {
                        if (ResolvedValue.DataType == EAIMediaDataType::FrameSequence)
                        {
                            ResolvedPreviewInfo.PreviewKind = EAIMediaPreviewMediaKind::FrameSequence;
                            ResolvedPreviewInfo.PreviewSequenceFiles = ResolvedValue.FilePaths;
                            if (!ResolvedValue.FilePaths.IsEmpty())
                            {
                                ResolvedPreviewInfo.PreviewFilePath = ResolvedValue.FilePaths[0];
                            }
                        }
                        else if (ResolvedValue.DataType == EAIMediaDataType::Video)
                        {
                            ResolvedPreviewInfo.PreviewKind = EAIMediaPreviewMediaKind::Video;
                            ResolvedPreviewInfo.PreviewFilePath = DescribeFirstPath(ResolvedValue.FilePaths);
                            ResolvedPreviewInfo.PreviewPosterFilePath = ResolvedValue.Metadata.FindRef(TEXT("poster_frame_path"));
                        }
                        else if (ResolvedValue.DataType == EAIMediaDataType::Image)
                        {
                            ResolvedPreviewInfo.PreviewKind = EAIMediaPreviewMediaKind::Image;
                            ResolvedPreviewInfo.PreviewSequenceFiles = IsImageGalleryValue(ResolvedValue)
                                ? ResolvedValue.FilePaths
                                : TArray<FString>{};
                            ResolvedPreviewInfo.PreviewFilePath = DescribeFirstPath(ResolvedValue.FilePaths);
                        }
                    }

                    if (const UAIMediaImageGenerationNode* ImageGenerationNode = Cast<UAIMediaImageGenerationNode>(SourceNode))
                    {
                        ApplyImageGenerationOutputSelection(ImageGenerationNode, LinkedPin->PinName, ResolvedValue, &ResolvedPreviewInfo);
                    }
                }
            }

            if (!ResolvedValue.HasPayload())
            {
                TSet<FGuid> VisitedNodeIds;
                if (!ResolveNodeOutputValue(WorkflowAsset, SourceNode, LinkedPin->PinName, ResolvedValue, ResolvedPreviewInfo, VisitedNodeIds))
                {
                    continue;
                }
            }

            MergeExecutionValues(Result, ResolvedValue);
            if (!ResolvedPreviewInfo.PreviewPosterFilePath.IsEmpty() && !Result.Metadata.Contains(TEXT("poster_frame_path")))
            {
                Result.Metadata.Add(TEXT("poster_frame_path"), ResolvedPreviewInfo.PreviewPosterFilePath);
            }

            if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
            {
                if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
                {
                    if (Pin->PinName == TEXT("A"))
                    {
                        AppendUniqueFiles(CompareAFiles, ResolvedValue.FilePaths);
                        CompareAPreviewPath = !ResolvedPreviewInfo.PreviewFilePath.IsEmpty()
                            ? ResolvedPreviewInfo.PreviewFilePath
                            : DescribeFirstPath(ResolvedValue.FilePaths);
                        CompareAPreviewFrameIndex = ResolvedPreviewInfo.PreviewFrameIndex;
                        CompareAPreviewKind = ResolvedPreviewInfo.PreviewKind;
                        if (CompareAType == EAIMediaDataType::None)
                        {
                            CompareAType = ResolvedValue.DataType;
                        }
                    }
                    else if (Pin->PinName == TEXT("B"))
                    {
                        AppendUniqueFiles(CompareBFiles, ResolvedValue.FilePaths);
                        CompareBPreviewPath = !ResolvedPreviewInfo.PreviewFilePath.IsEmpty()
                            ? ResolvedPreviewInfo.PreviewFilePath
                            : DescribeFirstPath(ResolvedValue.FilePaths);
                        CompareBPreviewFrameIndex = ResolvedPreviewInfo.PreviewFrameIndex;
                        CompareBPreviewKind = ResolvedPreviewInfo.PreviewKind;
                        if (CompareBType == EAIMediaDataType::None)
                        {
                            CompareBType = ResolvedValue.DataType;
                        }
                    }
                }
            }
        }
    }

    if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
    {
        if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
        {
            if (!CompareAFiles.IsEmpty())
            {
                Result.Metadata.Add(TEXT("compare_a_path"), !CompareAPreviewPath.IsEmpty() ? CompareAPreviewPath : CompareAFiles[0]);
                Result.Metadata.Add(TEXT("compare_a_type"), LexToString(static_cast<uint8>(CompareAType)));
                Result.Metadata.Add(TEXT("compare_a_files"), SerializePathArray(CompareAFiles));
                Result.Metadata.Add(TEXT("compare_a_frame_index"), LexToString(CompareAPreviewFrameIndex));
                Result.Metadata.Add(TEXT("compare_a_preview_kind"), LexToString(static_cast<uint8>(CompareAPreviewKind)));
            }
            if (!CompareBFiles.IsEmpty())
            {
                Result.Metadata.Add(TEXT("compare_b_path"), !CompareBPreviewPath.IsEmpty() ? CompareBPreviewPath : CompareBFiles[0]);
                Result.Metadata.Add(TEXT("compare_b_type"), LexToString(static_cast<uint8>(CompareBType)));
                Result.Metadata.Add(TEXT("compare_b_files"), SerializePathArray(CompareBFiles));
                Result.Metadata.Add(TEXT("compare_b_frame_index"), LexToString(CompareBPreviewFrameIndex));
                Result.Metadata.Add(TEXT("compare_b_preview_kind"), LexToString(static_cast<uint8>(CompareBPreviewKind)));
                Result.Metadata.Add(TEXT("compare_b_sequence_files"), SerializePathArray(CompareBFiles));
            }
            if (CompareAFiles.Num() > 1)
            {
                Result.Metadata.Add(TEXT("compare_a_sequence_count"), LexToString(CompareAFiles.Num()));
            }
            if (CompareBFiles.Num() > 1)
            {
                Result.Metadata.Add(TEXT("compare_b_sequence_count"), LexToString(CompareBFiles.Num()));
            }
        }
    }

    return Result;
}

bool UAIMediaEditorSubsystem::ResolveInputPinValue(const UAIMediaWorkflowAsset* WorkflowAsset, const UEdGraphPin* InputPin, FAIMediaExecutionValue& OutValue, FAIMediaNodeProgressInfo& OutPreviewInfo, TSet<FGuid>& VisitedNodeIds) const
{
    if (!WorkflowAsset || !InputPin)
    {
        return false;
    }

    for (const UEdGraphPin* LinkedPin : InputPin->LinkedTo)
    {
        const UAIMediaGraphNode* SourceNode = LinkedPin ? Cast<UAIMediaGraphNode>(LinkedPin->GetOwningNode()) : nullptr;
        if (!SourceNode)
        {
            continue;
        }

        if (ResolveNodeOutputValue(WorkflowAsset, SourceNode, LinkedPin->PinName, OutValue, OutPreviewInfo, VisitedNodeIds))
        {
            return true;
        }
    }

    return false;
}

bool UAIMediaEditorSubsystem::ResolveNodeOutputValue(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, const FName& OutputPinName, FAIMediaExecutionValue& OutValue, FAIMediaNodeProgressInfo& OutPreviewInfo, TSet<FGuid>& VisitedNodeIds) const
{
    if (!WorkflowAsset || !Node || VisitedNodeIds.Contains(Node->NodeGuid))
    {
        return false;
    }

    VisitedNodeIds.Add(Node->NodeGuid);

    if (!Node->IsRealtimeNode())
    {
        const FAIMediaNodeOutputSnapshot* Snapshot = WorkflowAsset->FindNodeOutputSnapshot(Node->NodeGuid);
        if (!Snapshot || !Snapshot->bOutputReady)
        {
            return false;
        }

        OutValue.DataType = Snapshot->DataType;
        OutValue.FilePaths = Snapshot->ResolvedFiles;
        OutValue.Metadata = Snapshot->Metadata;
        if (OutValue.FilePaths.IsEmpty() && !Snapshot->PrimaryPath.IsEmpty())
        {
            OutValue.FilePaths.Add(Snapshot->PrimaryPath);
        }

        if (const UAIMediaImageGenerationNode* ImageGenerationNode = Cast<UAIMediaImageGenerationNode>(Node))
        {
            ApplyImageGenerationOutputSelection(ImageGenerationNode, OutputPinName, OutValue, &OutPreviewInfo);
        }
        NormalizeImageGenerationGalleryOutput(Node, OutValue, &OutPreviewInfo);

        OutPreviewInfo.Status = EAIMediaNodeExecutionStatus::Succeeded;
        OutPreviewInfo.ProgressPercent = 100.f;
        OutPreviewInfo.CurrentStage = TEXT("Completed");
        OutPreviewInfo.StatusText = TEXT("Completed");
        OutPreviewInfo.UpdatedAt = Snapshot->UpdatedAt;
        OutPreviewInfo.OutputPath = Snapshot->PrimaryPath;
        if (OutPreviewInfo.PreviewKind == EAIMediaPreviewMediaKind::None)
        {
            OutPreviewInfo.PreviewKind = Snapshot->PreviewKind;
        }
        if (OutPreviewInfo.PreviewSequenceFiles.IsEmpty())
        {
            OutPreviewInfo.PreviewSequenceFiles = Snapshot->ResolvedFiles;
        }
        OutPreviewInfo.PreviewPosterFilePath = Snapshot->PosterPath;

        int32 SelectedFrameIndex = 0;
        if (const FAIMediaNodeViewState* ViewState = WorkflowAsset->FindNodeViewState(Node->NodeGuid))
        {
            SelectedFrameIndex = ViewState->SelectedFrameIndex;
        }

        const bool bHasSelectableImageGallery =
            OutPreviewInfo.PreviewKind == EAIMediaPreviewMediaKind::Image
            && OutPreviewInfo.PreviewSequenceFiles.Num() > 1;
        if ((OutPreviewInfo.PreviewKind == EAIMediaPreviewMediaKind::FrameSequence || bHasSelectableImageGallery)
            && !OutPreviewInfo.PreviewSequenceFiles.IsEmpty())
        {
            const int32 ClampedIndex = FMath::Clamp(SelectedFrameIndex, 0, OutPreviewInfo.PreviewSequenceFiles.Num() - 1);
            OutPreviewInfo.PreviewFrameIndex = ClampedIndex;
            OutPreviewInfo.PreviewFilePath = OutPreviewInfo.PreviewSequenceFiles[ClampedIndex];
            if (bHasSelectableImageGallery)
            {
                OutValue.Metadata.FindOrAdd(TEXT("image_index")) = LexToString(ClampedIndex);
            }
        }
        else if (OutPreviewInfo.PreviewFilePath.IsEmpty())
        {
            OutPreviewInfo.PreviewFrameIndex = 0;
            OutPreviewInfo.PreviewFilePath = !Snapshot->PreviewPath.IsEmpty()
                ? Snapshot->PreviewPath
                : Snapshot->PrimaryPath;
        }

        return OutValue.HasPayload();
    }

    const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node);
    const UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node);

    auto ResolveNamedInput = [&](const FName& InputPinName) -> bool
    {
        for (const UEdGraphPin* Pin : Node->Pins)
        {
            if (!Pin || Pin->Direction != EGPD_Input || Pin->PinName != InputPinName)
            {
                continue;
            }

            if (!ResolveInputPinValue(WorkflowAsset, Pin, OutValue, OutPreviewInfo, VisitedNodeIds))
            {
                return false;
            }

            if (const FAIMediaNodeViewState* ViewState = WorkflowAsset->FindNodeViewState(Node->NodeGuid))
            {
                if (OutPreviewInfo.PreviewKind == EAIMediaPreviewMediaKind::FrameSequence && !OutPreviewInfo.PreviewSequenceFiles.IsEmpty())
                {
                    const int32 ClampedIndex = FMath::Clamp(ViewState->SelectedFrameIndex, 0, OutPreviewInfo.PreviewSequenceFiles.Num() - 1);
                    OutPreviewInfo.PreviewFrameIndex = ClampedIndex;
                    OutPreviewInfo.PreviewFilePath = OutPreviewInfo.PreviewSequenceFiles[ClampedIndex];
                }
            }

            return true;
        }

        return false;
    };

    if (UtilityNode && UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
    {
        return ResolveNamedInput(OutputPinName == TEXT("B") ? TEXT("B") : TEXT("A"));
    }

    if (UtilityNode && (UtilityNode->Operation == EAIMediaUtilityOperation::Preview || UtilityNode->Operation == EAIMediaUtilityOperation::PathMetadata))
    {
        return ResolveNamedInput(TEXT("Source"));
    }

    if (MediaNode && MediaNode->Operation == EAIMediaMediaIOOperation::PreviewMedia)
    {
        return ResolveNamedInput(TEXT("Source"));
    }

    for (const UEdGraphPin* Pin : Node->Pins)
    {
        if (!Pin || Pin->Direction != EGPD_Input)
        {
            continue;
        }

        if (ResolveInputPinValue(WorkflowAsset, Pin, OutValue, OutPreviewInfo, VisitedNodeIds))
        {
            return true;
        }
    }

    return false;
}

void UAIMediaEditorSubsystem::PersistOfflineOutputSnapshot(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* Node, const FAIMediaExecutionValue& OutputValue, const FString& OutputPath, const FAIMediaJob& Job)
{
    if (!WorkflowAsset || !Node || Node->IsRealtimeNode() || !OutputValue.HasPayload())
    {
        return;
    }

    const FAIMediaPreviewDescriptor PreviewDescriptor = BuildPreviewDescriptor(OutputValue, OutputPath);
    FAIMediaNodeOutputSnapshot Snapshot;
    if (const FAIMediaNodeOutputSnapshot* ExistingSnapshot = WorkflowAsset->FindNodeOutputSnapshot(Node->NodeGuid))
    {
        Snapshot = *ExistingSnapshot;
    }

    Snapshot.DataType = OutputValue.DataType;
    Snapshot.PrimaryPath = !OutputPath.IsEmpty() ? OutputPath : Job.OutputPath;
    Snapshot.ResolvedFiles = OutputValue.FilePaths;
    if (Snapshot.ResolvedFiles.IsEmpty() && !Snapshot.PrimaryPath.IsEmpty())
    {
        Snapshot.ResolvedFiles.Add(Snapshot.PrimaryPath);
    }
    Snapshot.PreviewKind = PreviewDescriptor.Kind;
    Snapshot.PreviewPath = PreviewDescriptor.PreviewFilePath;
    Snapshot.PosterPath = PreviewDescriptor.PreviewPosterFilePath;
    Snapshot.Metadata = OutputValue.Metadata;
    Snapshot.bOutputReady = true;
    Snapshot.Revision = FMath::Max(0, Snapshot.Revision) + 1;
    Snapshot.UpdatedAt = Job.UpdatedAt;
    Snapshot.ErrorMessage = Job.ErrorMessage;

    WorkflowAsset->SetNodeOutputSnapshot(Node->NodeGuid, Snapshot);

    if (!WorkflowAsset->FindNodeViewState(Node->NodeGuid))
    {
        FAIMediaNodeViewState ViewState;
        ViewState.SelectedFrameIndex = Job.PreviewFrameIndex;
        ViewState.UpdatedAt = Job.UpdatedAt;
        WorkflowAsset->SetNodeViewState(Node->NodeGuid, ViewState);
    }
}

void UAIMediaEditorSubsystem::StartNodeExecution(FAIMediaWorkflowRun& Run, UAIMediaGraphNode* Node, const FAIMediaExecutionValue& InputValue)
{
    if (Node && Node->IsRealtimeNode() && !HasResolvedRealtimePreviewData(Run.WorkflowAsset.Get(), Node))
    {
        UE_LOG(LogTemp, Warning, TEXT("[AIMedia][StartNodeExecution] Skip realtime node without resolved upstream data. Node=%s"),
            *GetNodeDisplayName(Node));
        Run.RunningNodeIds.Remove(Node->NodeGuid);
        return;
    }

    FString ValidationError;
    if (!ValidateNodeForExecution(Node, InputValue, ValidationError))
    {
        const FGuid ValidationJobId = FGuid::NewGuid();
        const FDateTime Now = FDateTime::UtcNow();
        FAIMediaJob FailedJob;
        FailedJob.JobId = ValidationJobId;
        FailedJob.RunId = Run.RunId;
        FailedJob.NodeId = Node->NodeGuid;
        FailedJob.WorkflowPath = Run.WorkflowAsset->GetPathName();
        FailedJob.WorkflowName = Run.WorkflowAsset->GetName();
        FailedJob.NodeTitle = GetNodeDisplayName(Node);
        FailedJob.Status = EAIMediaNodeExecutionStatus::Failed;
        FailedJob.ErrorMessage = ValidationError;
        FailedJob.StartedAt = Now;
        FailedJob.UpdatedAt = Now;
        Jobs.Add(FailedJob);
        Node->ApplyProgress({EAIMediaNodeExecutionStatus::Failed, 0.f, TEXT("Validation Failed"), TEXT("Validation Failed"), ValidationError, Now, Now});
        Run.RunningNodeIds.Remove(Node->NodeGuid);
        Run.FailedNodeIds.Add(Node->NodeGuid);
        PersistJobSnapshot(FailedJob);
        JobsChanged.Broadcast();
        return;
    }

    const FGuid JobId = FGuid::NewGuid();
    const FDateTime Now = FDateTime::UtcNow();

    FAIMediaJob Job;
    Job.RunId = Run.RunId;
    Job.JobId = JobId;
    Job.NodeId = Node->NodeGuid;
    Job.WorkflowPath = Run.WorkflowAsset->GetPathName();
    Job.WorkflowName = Run.WorkflowAsset->GetName();
    Job.NodeTitle = GetNodeDisplayName(Node);
    Job.Status = EAIMediaNodeExecutionStatus::Queued;
    Job.CurrentStage = TEXT("Queued");
    Job.StatusText = TEXT("Queued");
    Job.ErrorMessage = FString();
    Job.ProgressPercent = 0.f;
    Job.StartedAt = Now;
    Job.UpdatedAt = Now;
    Jobs.Add(Job);

    FAIMediaNodeProgressInfo Progress;
    Progress.Status = EAIMediaNodeExecutionStatus::Queued;
    Progress.ProgressPercent = 0.f;
    Progress.CurrentStage = TEXT("Queued");
    Progress.StatusText = TEXT("Queued");
    Progress.ErrorMessage = FString();
    Progress.StartedAt = Now;
    Progress.UpdatedAt = Now;
    Node->ApplyProgress(Progress);
    JobsChanged.Broadcast();

    if (UAIMediaRenderNodeBase* RenderNode = Cast<UAIMediaRenderNodeBase>(Node))
    {
        BeginRenderJob(Run.RunId, JobId, RenderNode, InputValue);
        return;
    }

    if (UAIMediaComfyNode* ComfyNode = Cast<UAIMediaComfyNode>(Node))
    {
        if (ComfyNode->Operation == EAIMediaComfyOperation::SubmitJob)
        {
            BeginComfySubmitJob(Run.RunId, JobId, ComfyNode, InputValue);
            return;
        }
        if (ComfyNode->Operation == EAIMediaComfyOperation::FetchResult)
        {
            BeginComfyFetchJob(Run.RunId, JobId, ComfyNode, InputValue);
            return;
        }
    }

    if (UAIMediaImageGenerationNode* ImageGenerationNode = Cast<UAIMediaImageGenerationNode>(Node))
    {
        BeginImageGenerationJob(Run.RunId, JobId, ImageGenerationNode, InputValue);
        return;
    }

    if (UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node))
    {
        if (MediaNode->Operation == EAIMediaMediaIOOperation::EncodeVideo
            || MediaNode->Operation == EAIMediaMediaIOOperation::DecodeVideo
            || (MediaNode->Operation == EAIMediaMediaIOOperation::SnapshotFrame && InputValue.DataType == EAIMediaDataType::Video))
        {
            BeginExternalMediaProcess(Run.RunId, JobId, MediaNode, InputValue);
            return;
        }
    }

    UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Running, 20.f, TEXT("Executing"), TEXT("Processing node"));

    bool bSucceeded = false;
    FString ErrorMessage;
    FString OutputPath;
    const FAIMediaExecutionValue OutputValue = ExecuteImmediateNode(Node, InputValue, bSucceeded, ErrorMessage, OutputPath);

    if (bSucceeded)
    {
        CompleteNodeExecution(JobId, true, OutputValue, FString(), OutputPath);
    }
    else
    {
        FailNodeExecution(JobId, ErrorMessage);
    }
}

bool UAIMediaEditorSubsystem::ValidateNodeForExecution(UAIMediaGraphNode* Node, const FAIMediaExecutionValue& InputValue, FString& OutError) const
{
    if (const UAIMediaRenderNodeBase* RenderNode = Cast<UAIMediaRenderNodeBase>(Node))
    {
        if (RenderNode->RenderSettings.TargetLevel.ToSoftObjectPath().IsNull())
        {
            OutError = TEXT("Render node requires a target Level.");
            return false;
        }
        if (RenderNode->RenderSettings.TargetSequence.ToSoftObjectPath().IsNull())
        {
            OutError = TEXT("Render node requires a Level Sequence.");
            return false;
        }
    }
    else if (const UAIMediaComfyNode* ComfyNode = Cast<UAIMediaComfyNode>(Node))
    {
        if (ComfyNode->Operation == EAIMediaComfyOperation::LoadWorkflow && ComfyNode->WorkflowJsonFile.FilePath.IsEmpty())
        {
            OutError = TEXT("Load Workflow node requires a workflow JSON file.");
            return false;
        }
        if (ComfyNode->Operation == EAIMediaComfyOperation::SubmitJob && InputValue.JsonPayload.IsEmpty())
        {
            OutError = TEXT("Submit Comfy Job node requires a workflow JSON input.");
            return false;
        }
        if (ComfyNode->Operation == EAIMediaComfyOperation::SubmitJob && !InputValue.JsonPayload.IsEmpty())
        {
            const TSharedPtr<FJsonObject> LoadedWorkflowJson = ParseJsonObject(InputValue.JsonPayload);
            if (!LoadedWorkflowJson.IsValid())
            {
                OutError = TEXT("Submit Comfy Job node received invalid workflow JSON.");
                return false;
            }

            const TSharedPtr<FJsonObject> WorkflowJson = ResolveComfyPromptGraphObject(LoadedWorkflowJson);
            if (!WorkflowJson.IsValid())
            {
                OutError = TEXT("Submit Comfy Job could not resolve a prompt graph from the workflow JSON.");
                return false;
            }

            if (LooksLikeComfyVisualWorkflow(LoadedWorkflowJson) && WorkflowJson == LoadedWorkflowJson)
            {
                OutError = TEXT("Submit Comfy Job requires a ComfyUI API workflow JSON, or a visual workflow that contains extra.prompt. Export it from ComfyUI with File -> Export (API) if needed.");
                return false;
            }

            if (const FString CompatibilityError = GetComfyWorkflowCompatibilityError(WorkflowJson); !CompatibilityError.IsEmpty())
            {
                OutError = CompatibilityError;
                return false;
            }
        }
        if (ComfyNode->Operation == EAIMediaComfyOperation::FetchResult && !InputValue.Metadata.Contains(TEXT("prompt_id")))
        {
            OutError = TEXT("Fetch Comfy Result node requires prompt_id metadata from Submit Job.");
            return false;
        }
    }
    else if (const UAIMediaImageGenerationNode* ImageGenerationNode = Cast<UAIMediaImageGenerationNode>(Node))
    {
        const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
        if (!Settings || Settings->ImageApiKey.TrimStartAndEnd().IsEmpty())
        {
            OutError = TEXT("Image Generation node requires an API key in Project Settings -> Plugins -> AI Media Workflow -> Image Generation.");
            return false;
        }

        if (ImageGenerationNode->Prompt.TrimStartAndEnd().IsEmpty())
        {
            OutError = TEXT("Image Generation node requires a prompt.");
            return false;
        }

        if (ImageGenerationNode->OutputResolution.X < 64 || ImageGenerationNode->OutputResolution.Y < 64)
        {
            OutError = TEXT("Image Generation resolution must be at least 64x64.");
            return false;
        }

        if (ImageGenerationNode->Operation == EAIMediaImageGenerationOperation::ImageToImage)
        {
            if (InputValue.FilePaths.IsEmpty())
            {
                OutError = TEXT("Image to Image node requires at least one input image.");
                return false;
            }

            if (InputValue.DataType == EAIMediaDataType::Video || InputValue.DataType == EAIMediaDataType::FrameSequence)
            {
                OutError = TEXT("Image to Image node only supports image inputs. Video and frame sequence inputs are not supported.");
                return false;
            }

            int32 ValidReferenceCount = 0;
            for (const FString& FilePath : InputValue.FilePaths)
            {
                if (IsPreviewableImageFile(FilePath))
                {
                    ++ValidReferenceCount;
                }
            }

            if (ValidReferenceCount == 0)
            {
                OutError = TEXT("Image to Image node could not resolve any input image files.");
                return false;
            }
        }
    }
    else if (const UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node))
    {
        switch (MediaNode->Operation)
        {
        case EAIMediaMediaIOOperation::ImportImage:
        case EAIMediaMediaIOOperation::ImportVideo:
            if (MediaNode->SourceFile.FilePath.IsEmpty())
            {
                OutError = TEXT("Import node requires a source file.");
                return false;
            }
            break;
        case EAIMediaMediaIOOperation::ImportSequence:
            if (MediaNode->SourceDirectory.Path.IsEmpty())
            {
                OutError = TEXT("Import Sequence node requires a source directory.");
                return false;
            }
            break;
        case EAIMediaMediaIOOperation::EncodeVideo:
            if (InputValue.FilePaths.IsEmpty())
            {
                OutError = TEXT("Encode Video node requires input frame sequence files.");
                return false;
            }
            if (ResolveFFmpegExecutablePath() .IsEmpty())
            {
                OutError = TEXT("Encode Video could not find the ffmpeg executable automatically. Please install FFmpeg or set it in project settings.");
                return false;
            }
            break;
        case EAIMediaMediaIOOperation::DecodeVideo:
            if (InputValue.FilePaths.IsEmpty())
            {
                OutError = TEXT("Decode Video node requires an input video file.");
                return false;
            }
            if (ResolveFFmpegExecutablePath().IsEmpty())
            {
                OutError = TEXT("Decode Video could not find the ffmpeg executable automatically. Please install FFmpeg or set it in project settings.");
                return false;
            }
            break;
        case EAIMediaMediaIOOperation::SnapshotFrame:
            if (InputValue.FilePaths.IsEmpty())
            {
                OutError = TEXT("Snapshot Frame node requires an input video or frame sequence.");
                return false;
            }
            if (InputValue.DataType != EAIMediaDataType::Video && InputValue.DataType != EAIMediaDataType::FrameSequence)
            {
                OutError = TEXT("Snapshot Frame node only supports video or frame sequence inputs.");
                return false;
            }
            if (MediaNode->SnapshotFrameIndex < 0)
            {
                OutError = TEXT("Snapshot Frame index must be 0 or greater.");
                return false;
            }
            if (InputValue.DataType == EAIMediaDataType::FrameSequence && MediaNode->SnapshotFrameIndex >= InputValue.FilePaths.Num())
            {
                OutError = FString::Printf(TEXT("Snapshot Frame index %d is outside the input sequence range 0-%d."), MediaNode->SnapshotFrameIndex, InputValue.FilePaths.Num() - 1);
                return false;
            }
            if (InputValue.DataType == EAIMediaDataType::Video && ResolveFFmpegExecutablePath().IsEmpty())
            {
                OutError = TEXT("Snapshot Frame could not find the ffmpeg executable automatically. Please install FFmpeg or set it in project settings.");
                return false;
            }
            break;
        default:
            break;
        }
    }

    return true;
}

void UAIMediaEditorSubsystem::UpdateNodeProgress(const FGuid& JobId, EAIMediaNodeExecutionStatus Status, float Progress, const FString& Stage, const FString& StatusText, const FString& ErrorMessage, const FString& OutputPath, const FString& PreviewFilePath, EAIMediaPreviewMediaKind PreviewKind, const TArray<FString>& PreviewSequenceFiles, const FString& PreviewPosterFilePath, bool bReplacePreviewData)
{
    const FDateTime Now = FDateTime::UtcNow();
    FAIMediaJob* Job = Jobs.FindByPredicate([&JobId](const FAIMediaJob& Item)
    {
        return Item.JobId == JobId;
    });

    if (!Job)
    {
        return;
    }

    Job->Status = Status;
    Job->ProgressPercent = Progress;
    Job->CurrentStage = Stage;
    Job->StatusText = StatusText;
    Job->ErrorMessage =
        (Status == EAIMediaNodeExecutionStatus::Failed || Status == EAIMediaNodeExecutionStatus::Cancelled)
            ? ErrorMessage
            : FString();
    if (!OutputPath.IsEmpty())
    {
        Job->OutputPath = OutputPath;
    }
    if (bReplacePreviewData || !PreviewFilePath.IsEmpty())
    {
        Job->PreviewFilePath = PreviewFilePath;
    }
    if (bReplacePreviewData || PreviewKind != EAIMediaPreviewMediaKind::None)
    {
        Job->PreviewKind = PreviewKind;
    }
    if (bReplacePreviewData || !PreviewSequenceFiles.IsEmpty())
    {
        Job->PreviewSequenceFiles = PreviewSequenceFiles;
        Job->PreviewFrameIndex = PreviewSequenceFiles.IsEmpty()
            ? 0
            : FMath::Max(0, PreviewSequenceFiles.IndexOfByKey(Job->PreviewFilePath));
    }
    if (bReplacePreviewData || !PreviewPosterFilePath.IsEmpty())
    {
        Job->PreviewPosterFilePath = PreviewPosterFilePath;
    }
    Job->UpdatedAt = Now;

    for (FAIMediaWorkflowRun& Run : WorkflowRuns)
    {
        if (!Run.WorkflowAsset.IsValid() || Run.WorkflowAsset->GetPathName() != Job->WorkflowPath)
        {
            continue;
        }

        for (const TWeakObjectPtr<UAIMediaGraphNode>& WeakNode : Run.Nodes)
        {
            if (UAIMediaGraphNode* Node = WeakNode.Get())
            {
                if (Node->NodeGuid == Job->NodeId)
                {
                    const bool bUseJobPreviewCache = !(Node->IsRealtimeNode() && Status == EAIMediaNodeExecutionStatus::Succeeded);
                    FAIMediaNodeProgressInfo ProgressInfo;
                    ProgressInfo.Status = Status;
                    ProgressInfo.ProgressPercent = Progress;
                    ProgressInfo.CurrentStage = Stage;
                    ProgressInfo.StatusText = StatusText;
                    ProgressInfo.ErrorMessage =
                        (Status == EAIMediaNodeExecutionStatus::Failed || Status == EAIMediaNodeExecutionStatus::Cancelled)
                            ? ErrorMessage
                            : FString();
                    ProgressInfo.StartedAt = Job->StartedAt;
                    ProgressInfo.UpdatedAt = Job->UpdatedAt;
                    ProgressInfo.OutputPath = Job->OutputPath;
                    if (bUseJobPreviewCache)
                    {
                        ProgressInfo.PreviewFilePath = Job->PreviewFilePath;
                        ProgressInfo.PreviewKind = Job->PreviewKind;
                        ProgressInfo.PreviewSequenceFiles = Job->PreviewSequenceFiles;
                        ProgressInfo.PreviewFrameIndex = Job->PreviewFrameIndex;
                        ProgressInfo.SecondaryPreviewFilePath = Job->SecondaryPreviewFilePath;
                        ProgressInfo.SecondaryPreviewKind = Job->SecondaryPreviewKind;
                        ProgressInfo.SecondaryPreviewSequenceFiles = Job->SecondaryPreviewSequenceFiles;
                        ProgressInfo.SecondaryPreviewFrameIndex = Job->SecondaryPreviewFrameIndex;
                        ProgressInfo.PreviewPosterFilePath = Job->PreviewPosterFilePath;
                    }

                    if (Node->IsRealtimeNode() && Status == EAIMediaNodeExecutionStatus::Succeeded)
                    {
                        FAIMediaNodeProgressInfo ResolvedProgressInfo = ProgressInfo;
                        if (AIMediaPreviewResolver::ApplyResolvedRealtimePreviewToProgress(Run.WorkflowAsset.Get(), Node, ResolvedProgressInfo))
                        {
                            Job->OutputPath = ResolvedProgressInfo.OutputPath;
                            Job->PreviewFilePath = ResolvedProgressInfo.PreviewFilePath;
                            Job->PreviewKind = ResolvedProgressInfo.PreviewKind;
                            Job->PreviewSequenceFiles = ResolvedProgressInfo.PreviewSequenceFiles;
                            Job->PreviewFrameIndex = ResolvedProgressInfo.PreviewFrameIndex;
                            Job->PreviewPosterFilePath = ResolvedProgressInfo.PreviewPosterFilePath;
                            Job->SecondaryPreviewFilePath = ResolvedProgressInfo.SecondaryPreviewFilePath;
                            Job->SecondaryPreviewKind = ResolvedProgressInfo.SecondaryPreviewKind;
                            Job->SecondaryPreviewSequenceFiles = ResolvedProgressInfo.SecondaryPreviewSequenceFiles;
                            Job->SecondaryPreviewFrameIndex = ResolvedProgressInfo.SecondaryPreviewFrameIndex;
                            ProgressInfo = MoveTemp(ResolvedProgressInfo);
                        }
                    }

                    Node->ApplyProgress(ProgressInfo);
                    break;
                }
            }
        }
    }

    JobsChanged.Broadcast();
}

void UAIMediaEditorSubsystem::CompleteNodeExecution(const FGuid& JobId, bool bSuccess, const FAIMediaExecutionValue& OutputValue, const FString& ErrorMessage, const FString& OutputPath)
{
    FAIMediaJob* Job = Jobs.FindByPredicate([&JobId](const FAIMediaJob& Item)
    {
        return Item.JobId == JobId;
    });
    if (!Job)
    {
        return;
    }

    const EAIMediaNodeExecutionStatus FinalStatus = bSuccess ? EAIMediaNodeExecutionStatus::Succeeded : EAIMediaNodeExecutionStatus::Failed;
    const FAIMediaPreviewDescriptor PreviewDescriptor = bSuccess ? BuildPreviewDescriptor(OutputValue, OutputPath) : FAIMediaPreviewDescriptor{};
    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][CompleteNodeExecution] Job=%s Success=%d DataType=%s OutputPath=%s PreviewKind=%s PreviewPath=%s SeqCount=%d"),
        *JobId.ToString(EGuidFormats::Digits),
        bSuccess ? 1 : 0,
        *DescribeDataType(OutputValue.DataType),
        *OutputPath,
        *DescribePreviewKind(PreviewDescriptor.Kind),
        *PreviewDescriptor.PreviewFilePath,
        PreviewDescriptor.SequenceFiles.Num());
    if (bSuccess)
    {
        Job->PreviewFilePath = PreviewDescriptor.PreviewFilePath;
        Job->PreviewKind = PreviewDescriptor.Kind;
        Job->PreviewSequenceFiles = PreviewDescriptor.SequenceFiles;
        Job->PreviewFrameIndex = FMath::Max(0, PreviewDescriptor.SequenceFiles.IndexOfByKey(PreviewDescriptor.PreviewFilePath));
        Job->PreviewPosterFilePath = PreviewDescriptor.PreviewPosterFilePath;
        Job->SecondaryPreviewFilePath.Reset();
        Job->SecondaryPreviewKind = EAIMediaPreviewMediaKind::None;
        Job->SecondaryPreviewSequenceFiles.Reset();
        Job->SecondaryPreviewFrameIndex = 0;
        Job->SecondaryPreviewFilePath = OutputValue.Metadata.FindRef(TEXT("compare_b_path"));
        LexTryParseString(Job->SecondaryPreviewFrameIndex, *OutputValue.Metadata.FindRef(TEXT("compare_b_frame_index")));
        const FString SecondaryPreviewKindValue = OutputValue.Metadata.FindRef(TEXT("compare_b_preview_kind"));
        if (!SecondaryPreviewKindValue.IsEmpty())
        {
            uint8 PreviewKindNumeric = 0;
            if (LexTryParseString(PreviewKindNumeric, *SecondaryPreviewKindValue))
            {
                Job->SecondaryPreviewKind = static_cast<EAIMediaPreviewMediaKind>(PreviewKindNumeric);
            }
        }
        Job->SecondaryPreviewSequenceFiles = DeserializePathArray(OutputValue.Metadata.FindRef(TEXT("compare_b_sequence_files")));
    }
    UpdateNodeProgress(
        JobId,
        FinalStatus,
        bSuccess ? 100.f : Job->ProgressPercent,
        bSuccess ? TEXT("Completed") : TEXT("Failed"),
        bSuccess ? TEXT("Completed") : TEXT("Failed"),
        ErrorMessage,
        OutputPath,
        PreviewDescriptor.PreviewFilePath,
        PreviewDescriptor.Kind,
        PreviewDescriptor.SequenceFiles,
        PreviewDescriptor.PreviewPosterFilePath,
        true);

    for (FAIMediaActiveExecution& Execution : ActiveExecutions)
    {
        if (Execution.JobId == JobId)
        {
            Execution.bCompleted = true;
            Execution.bSucceeded = bSuccess;
            Execution.ErrorMessage = ErrorMessage;
            Execution.OutputValue = OutputValue;
        }
    }

    TArray<TWeakObjectPtr<UAIMediaGraphNode>> RealtimeNodesToExecute;
    TWeakObjectPtr<UAIMediaWorkflowAsset> RealtimeWorkflowAsset;
    FAIMediaWorkflowRun* JobRun = nullptr;
    UAIMediaGraphNode* CompletedNode = nullptr;
    for (FAIMediaWorkflowRun& Run : WorkflowRuns)
    {
        if (Job->RunId.IsValid())
        {
            if (Run.RunId != Job->RunId)
            {
                continue;
            }
        }
        else if (!Run.WorkflowAsset.IsValid() || Run.WorkflowAsset->GetPathName() != Job->WorkflowPath)
        {
            continue;
        }

        JobRun = &Run;
        Run.RunningNodeIds.Remove(Job->NodeId);
        for (const TWeakObjectPtr<UAIMediaGraphNode>& WeakNode : Run.Nodes)
        {
            if (WeakNode.IsValid() && WeakNode->NodeGuid == Job->NodeId)
            {
                CompletedNode = WeakNode.Get();
                break;
            }
        }
        if (bSuccess)
        {
            Run.CompletedNodeIds.Add(Job->NodeId);
            if (CompletedNode && !CompletedNode->IsRealtimeNode())
            {
                Run.Outputs.Add(Job->NodeId, OutputValue);
            }
        }
        else
        {
            Run.FailedNodeIds.Add(Job->NodeId);
        }
        break;
    }

    if (!bSuccess)
    {
        Job->ErrorMessage = ErrorMessage;
    }

    if (bSuccess)
    {
        if (JobRun)
        {
            if (JobRun->WorkflowAsset.IsValid() && JobRun->WorkflowAsset->Graph)
            {
                if (CompletedNode)
                {
                    PersistOfflineOutputSnapshot(JobRun->WorkflowAsset.Get(), CompletedNode, OutputValue, OutputPath, *Job);

                    TArray<UAIMediaGraphNode*> RealtimeNodes;
                    CollectDirectRealtimeDownstreamNodesForExecution(CompletedNode, RealtimeNodes);
                    for (UAIMediaGraphNode* RealtimeNode : RealtimeNodes)
                    {
                        if (!RealtimeNode)
                        {
                            continue;
                        }

                        const bool bAlreadyQueuedOrRunning = WorkflowRuns.ContainsByPredicate([RealtimeNode](const FAIMediaWorkflowRun& CandidateRun)
                        {
                            return CandidateRun.PendingNodeIds.Contains(RealtimeNode->NodeGuid) || CandidateRun.RunningNodeIds.Contains(RealtimeNode->NodeGuid);
                        });
                        if (bAlreadyQueuedOrRunning)
                        {
                            continue;
                        }

                        UE_LOG(LogTemp, Warning, TEXT("[AIMedia][CompleteNodeExecution] Will refresh realtime node=%s after completed node=%s"),
                            *GetNodeDisplayName(RealtimeNode), *GetNodeDisplayName(CompletedNode));
                        RealtimeNodesToExecute.AddUnique(RealtimeNode);
                    }
                }
            }

            RealtimeWorkflowAsset = JobRun->WorkflowAsset;
        }
    }

    PersistJobSnapshot(*Job);

    FAIMediaNodeRefreshNotification SourceNotification;
    SourceNotification.JobId = Job->JobId;
    SourceNotification.NodeId = Job->NodeId;
    SourceNotification.SourceNodeId = Job->NodeId;
    SourceNotification.WorkflowPath = Job->WorkflowPath;
    SourceNotification.Status = Job->Status;
    SourceNotification.OutputPath = Job->OutputPath;
    SourceNotification.PreviewFilePath = Job->PreviewFilePath;
    SourceNotification.PreviewPosterFilePath = Job->PreviewPosterFilePath;
    SourceNotification.PreviewKind = Job->PreviewKind;
    SourceNotification.PreviewSequenceFiles = Job->PreviewSequenceFiles;
    SourceNotification.UpdatedAt = Job->UpdatedAt;
    BroadcastNodeRefreshRequested(SourceNotification);

    for (const TWeakObjectPtr<UAIMediaGraphNode>& RealtimeNode : RealtimeNodesToExecute)
    {
        if (RealtimeWorkflowAsset.IsValid() && RealtimeNode.IsValid())
        {
            if (bIsStartingReadyNodes)
            {
                FAIMediaDeferredRealtimeExecution& DeferredExecution = DeferredRealtimeExecutions.AddDefaulted_GetRef();
                DeferredExecution.WorkflowAsset = RealtimeWorkflowAsset;
                DeferredExecution.Node = RealtimeNode;
                DeferredExecution.SourceOutputPath = OutputPath;
            }
            else
            {
                UE_LOG(LogTemp, Warning, TEXT("[AIMedia][CompleteNodeExecution] Refreshing realtime node immediately=%s"), *GetNodeDisplayName(RealtimeNode.Get()));
                ExecuteNodeOnly(RealtimeWorkflowAsset.Get(), RealtimeNode.Get());
                if (!IsRealtimeNodeDisplayReady(RealtimeWorkflowAsset.Get(), RealtimeNode.Get()) && !OutputPath.IsEmpty())
                {
                    QueuePreviewNodeRefresh(RealtimeWorkflowAsset.Get(), RealtimeNode.Get(), OutputPath);
                }
            }
        }
    }

    ActiveExecutions.RemoveAll([&JobId](const FAIMediaActiveExecution& Item)
    {
        if (Item.JobId == JobId)
        {
            if (Item.Executor)
            {
                Item.Executor->RemoveFromRoot();
            }
            if (Item.RenderQueue)
            {
                Item.RenderQueue->RemoveFromRoot();
            }
            if (Item.ProcessHandle.IsValid())
            {
                FProcHandle ProcessHandle = Item.ProcessHandle;
                FPlatformProcess::CloseProc(ProcessHandle);
            }
            if (Item.ReadPipe || Item.WritePipe)
            {
                FPlatformProcess::ClosePipe(Item.ReadPipe, Item.WritePipe);
            }
            if (!Item.ProgressFilePath.IsEmpty())
            {
                IFileManager::Get().Delete(*Item.ProgressFilePath, false, true, true);
            }
            return true;
        }
        return false;
    });

    JobsChanged.Broadcast();
    StartReadyNodes();
}

void UAIMediaEditorSubsystem::BroadcastNodeRefreshRequested(const FAIMediaNodeRefreshNotification& Notification)
{
    NodeRefreshRequested.Broadcast(Notification);
}

void UAIMediaEditorSubsystem::PublishPartialNodeOutput(const FGuid& JobId, const FAIMediaExecutionValue& OutputValue, const FString& OutputPath, float Progress, const FString& StatusText)
{
    FAIMediaJob* Job = Jobs.FindByPredicate([&JobId](const FAIMediaJob& Item)
    {
        return Item.JobId == JobId;
    });
    if (!Job)
    {
        return;
    }

    const FAIMediaPreviewDescriptor PreviewDescriptor = BuildPreviewDescriptor(OutputValue, OutputPath);
    UpdateNodeProgress(
        JobId,
        EAIMediaNodeExecutionStatus::Running,
        Progress,
        TEXT("Generating"),
        StatusText,
        FString(),
        OutputPath,
        PreviewDescriptor.PreviewFilePath,
        PreviewDescriptor.Kind,
        PreviewDescriptor.SequenceFiles,
        PreviewDescriptor.PreviewPosterFilePath,
        true);

    for (FAIMediaWorkflowRun& Run : WorkflowRuns)
    {
        if (!Run.WorkflowAsset.IsValid() || Run.WorkflowAsset->GetPathName() != Job->WorkflowPath)
        {
            continue;
        }

        UAIMediaGraphNode* TargetNode = nullptr;
        for (const TWeakObjectPtr<UAIMediaGraphNode>& WeakNode : Run.Nodes)
        {
            if (WeakNode.IsValid() && WeakNode->NodeGuid == Job->NodeId)
            {
                TargetNode = WeakNode.Get();
                break;
            }
        }

        Run.Outputs.Add(Job->NodeId, OutputValue);

        if (TargetNode && !TargetNode->IsRealtimeNode())
        {
            PersistOfflineOutputSnapshot(Run.WorkflowAsset.Get(), TargetNode, OutputValue, OutputPath, *Job);

            TArray<UAIMediaGraphNode*> RealtimeNodesToRefresh;
            CollectDirectRealtimeDownstreamNodesForExecution(TargetNode, RealtimeNodesToRefresh);
            for (UAIMediaGraphNode* RealtimeNode : RealtimeNodesToRefresh)
            {
                if (!RealtimeNode)
                {
                    continue;
                }

                ExecuteNodeOnly(Run.WorkflowAsset.Get(), RealtimeNode);
                if (!IsRealtimeNodeDisplayReady(Run.WorkflowAsset.Get(), RealtimeNode) && !OutputPath.IsEmpty())
                {
                    QueuePreviewNodeRefresh(Run.WorkflowAsset.Get(), RealtimeNode, OutputPath);
                }
            }
        }
        break;
    }

    PersistJobSnapshot(*Job);

    FAIMediaNodeRefreshNotification SourceNotification;
    SourceNotification.JobId = Job->JobId;
    SourceNotification.NodeId = Job->NodeId;
    SourceNotification.SourceNodeId = Job->NodeId;
    SourceNotification.WorkflowPath = Job->WorkflowPath;
    SourceNotification.Status = Job->Status;
    SourceNotification.OutputPath = Job->OutputPath;
    SourceNotification.PreviewFilePath = Job->PreviewFilePath;
    SourceNotification.PreviewPosterFilePath = Job->PreviewPosterFilePath;
    SourceNotification.PreviewKind = Job->PreviewKind;
    SourceNotification.PreviewSequenceFiles = Job->PreviewSequenceFiles;
    SourceNotification.UpdatedAt = Job->UpdatedAt;
    BroadcastNodeRefreshRequested(SourceNotification);
}

void UAIMediaEditorSubsystem::FailNodeExecution(const FGuid& JobId, const FString& ErrorMessage)
{
    CompleteNodeExecution(JobId, false, FAIMediaExecutionValue{}, ErrorMessage, FString());
}

void UAIMediaEditorSubsystem::PersistJobSnapshot(const FAIMediaJob& Job)
{
    for (FAIMediaWorkflowRun& Run : WorkflowRuns)
    {
        if (Run.WorkflowAsset.IsValid() && Run.WorkflowAsset->GetPathName() == Job.WorkflowPath)
        {
            FAIMediaJob JobSnapshot = Job;
            const TArray<UAIMediaGraphNode*> WorkflowNodes = Run.WorkflowAsset->GetNodes();
            const UAIMediaGraphNode* const* FoundNode = WorkflowNodes.FindByPredicate([&Job](const UAIMediaGraphNode* Candidate)
            {
                return Candidate && Candidate->NodeGuid == Job.NodeId;
            });
            if (FoundNode && *FoundNode && (*FoundNode)->IsRealtimeNode())
            {
                JobSnapshot.PreviewFilePath.Reset();
                JobSnapshot.PreviewKind = EAIMediaPreviewMediaKind::None;
                JobSnapshot.PreviewSequenceFiles.Reset();
                JobSnapshot.PreviewFrameIndex = 0;
                JobSnapshot.SecondaryPreviewFilePath.Reset();
                JobSnapshot.SecondaryPreviewKind = EAIMediaPreviewMediaKind::None;
                JobSnapshot.SecondaryPreviewSequenceFiles.Reset();
                JobSnapshot.SecondaryPreviewFrameIndex = 0;
                JobSnapshot.PreviewPosterFilePath.Reset();
            }

            Run.WorkflowAsset->AddJobSnapshot(JobSnapshot);
            PersistWorkflowAssetToDisk(Run.WorkflowAsset.Get());
            break;
        }
    }
}

void UAIMediaEditorSubsystem::FinalizeWorkflowRun(const FGuid& RunId)
{
    if (FAIMediaWorkflowRun* Run = WorkflowRuns.FindByPredicate([&RunId](const FAIMediaWorkflowRun& Candidate)
    {
        return Candidate.RunId == RunId;
    }))
    {
        Run->bFinished = true;
    }
}

FAIMediaExecutionValue UAIMediaEditorSubsystem::ExecuteImmediateNode(UAIMediaGraphNode* Node, const FAIMediaExecutionValue& InputValue, bool& bOutSucceeded, FString& OutError, FString& OutOutputPath)
{
    FAIMediaExecutionValue Result = InputValue;
    bOutSucceeded = true;
    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ExecuteImmediateNode] Node=%s Class=%s InputType=%s InputCount=%d FirstInput=%s Json=%d"),
        *GetNodeDisplayName(Node),
        Node ? *Node->GetClass()->GetName() : TEXT("<null>"),
        *DescribeDataType(InputValue.DataType),
        InputValue.FilePaths.Num(),
        *DescribeFirstPath(InputValue.FilePaths),
        InputValue.JsonPayload.IsEmpty() ? 0 : 1);

    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const FString CacheDirectory = ResolveProjectRelativeDirectory(Settings->CacheDirectory);
    const FString ExportDirectory = ResolveProjectRelativeDirectory(Settings->ExportDirectory);
    IFileManager::Get().MakeDirectory(*CacheDirectory, true);
    IFileManager::Get().MakeDirectory(*ExportDirectory, true);

    if (UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node))
    {
        switch (MediaNode->Operation)
        {
        case EAIMediaMediaIOOperation::ImportImage:
            Result.DataType = EAIMediaDataType::Image;
            Result.FilePaths = { MediaNode->SourceFile.FilePath };
            OutOutputPath = MediaNode->SourceFile.FilePath;
            break;
        case EAIMediaMediaIOOperation::ImportSequence:
            Result.DataType = EAIMediaDataType::FrameSequence;
            Result.FilePaths = FindFilesInDirectory(MediaNode->SourceDirectory.Path, MediaNode->SequenceWildcard);
            Result.Metadata.Add(TEXT("frame_count"), LexToString(Result.FilePaths.Num()));
            OutOutputPath = MediaNode->SourceDirectory.Path;
            break;
        case EAIMediaMediaIOOperation::ImportVideo:
            Result.DataType = EAIMediaDataType::Video;
            Result.FilePaths = { MediaNode->SourceFile.FilePath };
            Result.Metadata.Add(TEXT("video_extension"), FPaths::GetExtension(MediaNode->SourceFile.FilePath, true));
            if (const FString FFmpegExecutable = ResolveFFmpegExecutablePath(); !FFmpegExecutable.IsEmpty())
            {
                const double VideoDuration = QueryVideoDurationSeconds(FFmpegExecutable, MediaNode->SourceFile.FilePath);
                const double VideoFrameRate = QueryVideoFrameRate(FFmpegExecutable, MediaNode->SourceFile.FilePath);
                if (VideoDuration > 0.0)
                {
                    Result.Metadata.Add(TEXT("duration_seconds"), FormatMetadataDouble(VideoDuration));
                }
                if (VideoFrameRate > 0.0)
                {
                    Result.Metadata.Add(TEXT("frame_rate"), FormatMetadataDouble(VideoFrameRate));
                }

                const FString PosterFramePath = GenerateVideoPosterFrame(FFmpegExecutable, MediaNode->SourceFile.FilePath, CacheDirectory);
                if (!PosterFramePath.IsEmpty())
                {
                    Result.Metadata.Add(TEXT("poster_frame_path"), PosterFramePath);
                }
            }
            OutOutputPath = MediaNode->SourceFile.FilePath;
            break;
        case EAIMediaMediaIOOperation::ExportImage:
        case EAIMediaMediaIOOperation::ExportSequence:
        {
            const FString Destination = !MediaNode->TargetDirectory.Path.IsEmpty() ? ResolveProjectRelativeDirectory(MediaNode->TargetDirectory) : ExportDirectory;
            IFileManager::Get().MakeDirectory(*Destination, true);
            for (const FString& SourcePath : InputValue.FilePaths)
            {
                const FString TargetPath = Destination / FPaths::GetCleanFilename(SourcePath);
                IFileManager::Get().Copy(*TargetPath, *SourcePath, true, true);
            }
            Result = InputValue;
            OutOutputPath = Destination;
            break;
        }
        case EAIMediaMediaIOOperation::EncodeVideo:
        {
            Result.DataType = EAIMediaDataType::Video;
            const FString Extension = GetVideoContainerExtension(MediaNode->VideoEncodeSettings.ContainerFormat);
            const FString DestinationDirectory = !MediaNode->TargetDirectory.Path.IsEmpty()
                ? ResolveProjectRelativeDirectory(MediaNode->TargetDirectory)
                : ExportDirectory;
            IFileManager::Get().MakeDirectory(*DestinationDirectory, true);
            const FString Destination = DestinationDirectory / GetOrDefaultOutputName(MediaNode, TEXT("sequence"), Extension);
            Result.FilePaths = { Destination };
            Result.Metadata.Add(TEXT("video_extension"), Extension);
            Result.Metadata.Add(TEXT("frame_count"), LexToString(InputValue.FilePaths.Num()));
            Result.Metadata.Add(TEXT("frame_rate"), LexToString(FMath::Max(1, MediaNode->VideoEncodeSettings.FrameRate)));
            OutOutputPath = Destination;
            const FString PosterFramePath = ResolvePreferredPosterFramePath(InputValue);
            if (!PosterFramePath.IsEmpty())
            {
                Result.Metadata.Add(TEXT("poster_frame_path"), PosterFramePath);
            }
            break;
        }
        case EAIMediaMediaIOOperation::DecodeVideo:
        {
            Result.DataType = EAIMediaDataType::FrameSequence;
            if (InputValue.FilePaths.Num() > 0)
            {
                Result.FilePaths = { InputValue.FilePaths[0] };
                double FrameRate = 0.0;
                if (TryGetMetadataDouble(InputValue.Metadata, TEXT("frame_rate"), FrameRate) && FrameRate > 0.0)
                {
                    Result.Metadata.Add(TEXT("frame_rate"), FormatMetadataDouble(FrameRate));
                }
                double DurationSeconds = 0.0;
                if (TryGetMetadataDouble(InputValue.Metadata, TEXT("duration_seconds"), DurationSeconds) && DurationSeconds > 0.0)
                {
                    Result.Metadata.Add(TEXT("duration_seconds"), FormatMetadataDouble(DurationSeconds));
                }
                OutOutputPath = InputValue.FilePaths[0];
            }
            break;
        }
        case EAIMediaMediaIOOperation::SnapshotFrame:
        {
            Result.DataType = EAIMediaDataType::Image;
            Result.FilePaths.Reset();

            if (InputValue.DataType == EAIMediaDataType::FrameSequence)
            {
                const int32 FrameIndex = FMath::Clamp(MediaNode->SnapshotFrameIndex, 0, InputValue.FilePaths.Num() - 1);
                const FString SourceFramePath = InputValue.FilePaths[FrameIndex];
                const FString SourceExtension = FPaths::GetExtension(SourceFramePath, true).IsEmpty()
                    ? TEXT(".png")
                    : FPaths::GetExtension(SourceFramePath, true);
                const FString DestinationDirectory = !MediaNode->TargetDirectory.Path.IsEmpty()
                    ? ResolveProjectRelativeDirectory(MediaNode->TargetDirectory)
                    : ExportDirectory;
                IFileManager::Get().MakeDirectory(*DestinationDirectory, true);
                const FString DestinationPath = DestinationDirectory / GetOrDefaultOutputName(MediaNode, TEXT("snapshot"), SourceExtension);

                IFileManager::Get().Copy(*DestinationPath, *SourceFramePath, true, true);
                if (!FPaths::FileExists(DestinationPath))
                {
                    bOutSucceeded = false;
                    OutError = FString::Printf(TEXT("Snapshot Frame could not copy source frame: %s"), *SourceFramePath);
                    break;
                }

                Result.FilePaths = { DestinationPath };
                Result.Metadata.Add(TEXT("source_frame_index"), LexToString(FrameIndex));
                Result.Metadata.Add(TEXT("source_path"), SourceFramePath);
                OutOutputPath = DestinationPath;
            }
            else if (InputValue.DataType == EAIMediaDataType::Video)
            {
                const FString DestinationDirectory = !MediaNode->TargetDirectory.Path.IsEmpty()
                    ? ResolveProjectRelativeDirectory(MediaNode->TargetDirectory)
                    : ExportDirectory;
                const FString DestinationPath = DestinationDirectory / GetOrDefaultOutputName(MediaNode, TEXT("snapshot"), TEXT(".png"));
                Result.FilePaths = { DestinationPath };
                Result.Metadata.Add(TEXT("source_frame_index"), LexToString(FMath::Max(0, MediaNode->SnapshotFrameIndex)));
                Result.Metadata.Add(TEXT("source_path"), InputValue.FilePaths[0]);
                OutOutputPath = DestinationPath;
            }
            break;
        }
        case EAIMediaMediaIOOperation::PreviewMedia:
        default:
            Result = InputValue;
            OutOutputPath = InputValue.FilePaths.Num() > 0 ? InputValue.FilePaths[0] : FString();
            break;
        }
    }
    else if (UAIMediaComfyNode* ComfyNode = Cast<UAIMediaComfyNode>(Node))
    {
        switch (ComfyNode->Operation)
        {
        case EAIMediaComfyOperation::LoadWorkflow:
            if (!FFileHelper::LoadFileToString(Result.JsonPayload, *ComfyNode->WorkflowJsonFile.FilePath))
            {
                bOutSucceeded = false;
                OutError = TEXT("Unable to read workflow JSON file.");
            }
            else
            {
                if (const TSharedPtr<FJsonObject> LoadedWorkflowJson = ParseJsonObject(Result.JsonPayload))
                {
                    if (const TSharedPtr<FJsonObject> PromptGraphJson = ResolveComfyPromptGraphObject(LoadedWorkflowJson))
                    {
                        FString SerializedPromptGraph;
                        const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&SerializedPromptGraph);
                        FJsonSerializer::Serialize(PromptGraphJson.ToSharedRef(), Writer);
                        Result.JsonPayload = MoveTemp(SerializedPromptGraph);
                    }
                }
                Result.DataType = EAIMediaDataType::WorkflowTemplate;
                OutOutputPath = ComfyNode->WorkflowJsonFile.FilePath;
            }
            break;
        case EAIMediaComfyOperation::OverrideParameters:
        {
            TSharedPtr<FJsonObject> JsonObject = ParseJsonObject(InputValue.JsonPayload);
            if (!JsonObject.IsValid())
            {
                bOutSucceeded = false;
                OutError = TEXT("Workflow JSON is invalid.");
                break;
            }

            for (const TPair<FString, FString>& Pair : ComfyNode->ParameterOverrides)
            {
                ApplyJsonOverride(JsonObject, Pair.Key, Pair.Value);
            }

            FString Serialized;
            const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Serialized);
            FJsonSerializer::Serialize(JsonObject.ToSharedRef(), Writer);

            Result = InputValue;
            Result.DataType = EAIMediaDataType::WorkflowTemplate;
            Result.JsonPayload = Serialized;
            break;
        }
        default:
            Result = InputValue;
            break;
        }
    }
    else if (UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
    {
        Result = InputValue;
        if (UtilityNode->Operation == EAIMediaUtilityOperation::CacheResult)
        {
            const FString CachePath = CacheDirectory / SanitizeNodeFolder(Node->GetOuter(), Node);
            IFileManager::Get().MakeDirectory(*CachePath, true);
            for (const FString& SourcePath : InputValue.FilePaths)
            {
                const FString TargetPath = CachePath / FPaths::GetCleanFilename(SourcePath);
                IFileManager::Get().Copy(*TargetPath, *SourcePath, true, true);
            }
            Result.Metadata.Add(TEXT("cache_path"), CachePath);
            OutOutputPath = CachePath;
        }
        else if (UtilityNode->Operation == EAIMediaUtilityOperation::PathMetadata)
        {
            Result.Metadata.Add(UtilityNode->MetadataKey, UtilityNode->MetadataValue);
            OutOutputPath = InputValue.FilePaths.Num() > 0 ? InputValue.FilePaths[0] : FString();
        }
        else if (UtilityNode->Operation == EAIMediaUtilityOperation::Preview)
        {
            OutOutputPath = InputValue.FilePaths.Num() > 0 ? InputValue.FilePaths[0] : FString();
            UE_LOG(LogTemp, Warning, TEXT("[AIMedia][PreviewImmediate] InputType=%s First=%s OutPath=%s"),
                *DescribeDataType(InputValue.DataType),
                *DescribeFirstPath(InputValue.FilePaths),
                *OutOutputPath);
        }
        else if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
        {
            Result.DataType = EAIMediaDataType::Metadata;
            OutOutputPath = InputValue.Metadata.FindRef(TEXT("compare_a_path"));
            const FString CompareAPath = InputValue.Metadata.FindRef(TEXT("compare_a_path"));
            const FString CompareAType = InputValue.Metadata.FindRef(TEXT("compare_a_type"));
            const FString CompareBPath = InputValue.Metadata.FindRef(TEXT("compare_b_path"));
            const FString CompareBType = InputValue.Metadata.FindRef(TEXT("compare_b_type"));
            const TArray<FString> CompareAFiles = DeserializePathArray(InputValue.Metadata.FindRef(TEXT("compare_a_files")));
            const TArray<FString> CompareBFiles = DeserializePathArray(InputValue.Metadata.FindRef(TEXT("compare_b_files")));
            auto InferPreviewKindFromDataType = [](const FString& TypeValue, const TArray<FString>& Files) -> EAIMediaPreviewMediaKind
            {
                uint8 DataTypeNumeric = 0;
                if (LexTryParseString(DataTypeNumeric, *TypeValue))
                {
                    switch (static_cast<EAIMediaDataType>(DataTypeNumeric))
                    {
                    case EAIMediaDataType::Image:
                        return EAIMediaPreviewMediaKind::Image;
                    case EAIMediaDataType::FrameSequence:
                        return EAIMediaPreviewMediaKind::FrameSequence;
                    case EAIMediaDataType::Video:
                        return EAIMediaPreviewMediaKind::Video;
                    default:
                        break;
                    }
                }

                if (Files.Num() > 1)
                {
                    return EAIMediaPreviewMediaKind::FrameSequence;
                }
                if (Files.Num() == 1)
                {
                    return IsVideoFile(Files[0]) ? EAIMediaPreviewMediaKind::Video : EAIMediaPreviewMediaKind::Image;
                }
                return EAIMediaPreviewMediaKind::None;
            };

            const EAIMediaPreviewMediaKind CompareAPreviewKind = InferPreviewKindFromDataType(CompareAType, CompareAFiles);
            const EAIMediaPreviewMediaKind CompareBPreviewKind = InferPreviewKindFromDataType(CompareBType, CompareBFiles);
            Result.Metadata.Add(TEXT("compare_a_preview_kind"), LexToString(static_cast<uint8>(CompareAPreviewKind)));
            Result.Metadata.Add(TEXT("compare_b_preview_kind"), LexToString(static_cast<uint8>(CompareBPreviewKind)));
            Result.Metadata.Add(TEXT("compare_a_sequence_files"), SerializePathArray(CompareAFiles));
            Result.Metadata.Add(TEXT("compare_b_sequence_files"), SerializePathArray(CompareBFiles));
            if (FAIMediaJob* ExistingJob = Jobs.FindByPredicate([Node](const FAIMediaJob& Job)
            {
                return Job.NodeId == Node->NodeGuid;
            }))
            {
                ExistingJob->PreviewFilePath = CompareAPath;
                ExistingJob->PreviewKind = CompareAPreviewKind;
                ExistingJob->PreviewSequenceFiles = CompareAFiles;
                LexTryParseString(ExistingJob->PreviewFrameIndex, *InputValue.Metadata.FindRef(TEXT("compare_a_frame_index")));
                ExistingJob->SecondaryPreviewFilePath = CompareBPath;
                ExistingJob->SecondaryPreviewKind = CompareBPreviewKind;
                ExistingJob->SecondaryPreviewSequenceFiles = CompareBFiles;
                LexTryParseString(ExistingJob->SecondaryPreviewFrameIndex, *InputValue.Metadata.FindRef(TEXT("compare_b_frame_index")));
            }
        }
    }

    if (bOutSucceeded && Result.DataType == EAIMediaDataType::None)
    {
        Result.DataType = InputValue.DataType;
    }

    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ExecuteImmediateNode] Node=%s ResultType=%s ResultCount=%d FirstResult=%s OutPath=%s"),
        *GetNodeDisplayName(Node),
        *DescribeDataType(Result.DataType),
        Result.FilePaths.Num(),
        *DescribeFirstPath(Result.FilePaths),
        *OutOutputPath);

    return Result;
}

void UAIMediaEditorSubsystem::BeginRenderJob(const FGuid& RunId, const FGuid& JobId, UAIMediaRenderNodeBase* Node, const FAIMediaExecutionValue& InputValue)
{
    if (!Node->RenderSettings.TargetLevel.IsValid() && Node->RenderSettings.TargetLevel.ToSoftObjectPath().IsNull())
    {
        FailNodeExecution(JobId, TEXT("Render node requires a target Level."));
        return;
    }

    if (!Node->RenderSettings.TargetSequence.IsValid() && Node->RenderSettings.TargetSequence.ToSoftObjectPath().IsNull())
    {
        FailNodeExecution(JobId, TEXT("Render node requires a Level Sequence."));
        return;
    }

    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const FString CacheDirectory = ResolveProjectRelativeDirectory(Settings->CacheDirectory);
    const FString OutputDirectory = CacheDirectory / SanitizeNodeFolder(Node->GetOuter(), Node) / FDateTime::UtcNow().ToString(TEXT("%Y%m%d_%H%M%S"));
    IFileManager::Get().MakeDirectory(*OutputDirectory, true);

    UMoviePipelineQueue* Queue = NewObject<UMoviePipelineQueue>(this);
    Queue->AddToRoot();
    UMoviePipelineExecutorJob* RenderJob = Queue->AllocateNewJob(UMoviePipelineExecutorJob::StaticClass());
    RenderJob->Map = Node->RenderSettings.TargetLevel.ToSoftObjectPath();
    RenderJob->Sequence = Node->RenderSettings.TargetSequence.ToSoftObjectPath();

    UMoviePipelinePrimaryConfig* Preset = Node->RenderSettings.RenderPreset.LoadSynchronous();
    UMoviePipelinePrimaryConfig* JobConfig = Preset
        ? DuplicateObject<UMoviePipelinePrimaryConfig>(Preset, RenderJob)
        : CreateDefaultRenderConfig(RenderJob, Node->RenderSettings, OutputDirectory);
    if (!JobConfig)
    {
        FailNodeExecution(JobId, TEXT("Unable to create render configuration."));
        return;
    }
    JobConfig->FindOrAddSettingByClass(UMoviePipelineDeferredPassBase::StaticClass(), true, false);
    EnsureNonTSRAntiAliasing(JobConfig);
    RenderJob->SetConfiguration(JobConfig);

    if (UMoviePipelineOutputSetting* OutputSetting = JobConfig->FindSetting<UMoviePipelineOutputSetting>())
    {
        OutputSetting->OutputDirectory.Path = OutputDirectory;
        OutputSetting->FileNameFormat = Node->RenderSettings.FileNameFormat;
        ConfigureOutputFormat(JobConfig, Node->RenderSettings.OutputFormat);
        if (Node->RenderSettings.bOverrideResolution)
        {
            OutputSetting->OutputResolution = Node->RenderSettings.OutputResolution;
        }
        if (Node->RenderSettings.bOverrideFrameRange)
        {
            OutputSetting->bUseCustomPlaybackRange = true;
            OutputSetting->CustomStartFrame = Node->RenderSettings.CustomStartFrame;
            OutputSetting->CustomEndFrame = Node->RenderSettings.CustomEndFrame;
        }
    }
    else
    {
        FailNodeExecution(JobId, TEXT("Render configuration is missing an Output setting."));
        return;
    }

    UMoviePipelinePIEExecutor* Executor = NewObject<UMoviePipelinePIEExecutor>(this);
    Executor->AddToRoot();
    Executor->SetIsRenderingOffscreen(true);
    Executor->OnExecutorFinished().AddLambda([this, JobId](UMoviePipelineExecutorBase*, bool bSuccess)
    {
        if (FAIMediaActiveExecution* Execution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Item)
        {
            return Item.JobId == JobId;
        }))
        {
            Execution->bCompleted = true;
            Execution->bSucceeded = bSuccess;
        }
    });

    Executor->OnExecutorErrored().AddLambda([this, JobId](UMoviePipelineExecutorBase*, UMoviePipeline*, bool bIsFatal, FText ErrorText)
    {
        if (FAIMediaActiveExecution* Execution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Item)
        {
            return Item.JobId == JobId;
        }))
        {
            Execution->ErrorMessage = ErrorText.ToString();
            if (bIsFatal)
            {
                Execution->bCompleted = true;
                Execution->bSucceeded = false;
            }
        }
    });

    FAIMediaActiveExecution Execution;
    Execution.RunId = RunId;
    Execution.JobId = JobId;
    Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
    Execution.Node = Node;
    Execution.Kind = EAIMediaExecutionKind::Render;
    Execution.StartedSeconds = FPlatformTime::Seconds();
    Execution.LastPollSeconds = Execution.StartedSeconds;
    Execution.WorkingDirectory = OutputDirectory;
    Execution.OutputPath = OutputDirectory;
    Execution.Executor = Executor;
    Execution.RenderQueue = Queue;
    Execution.InputValue = InputValue;
    ActiveExecutions.Add(MoveTemp(Execution));

    if (!GEditor)
    {
        FailNodeExecution(JobId, TEXT("Editor instance is not available for Movie Render Queue execution."));
        return;
    }

    UMoviePipelineQueueSubsystem* QueueSubsystem = GEditor->GetEditorSubsystem<UMoviePipelineQueueSubsystem>();
    if (!QueueSubsystem)
    {
        FailNodeExecution(JobId, TEXT("Movie Render Queue subsystem is unavailable."));
        return;
    }

    QueueSubsystem->RenderQueueInstanceWithExecutorInstance(Queue, Executor);
    UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Running, 1.f, TEXT("Rendering"), TEXT("Submitting Movie Render Queue job"), FString(), OutputDirectory);
}

void UAIMediaEditorSubsystem::BeginComfySubmitJob(const FGuid& RunId, const FGuid& JobId, UAIMediaComfyNode* Node, const FAIMediaExecutionValue& InputValue)
{
    if (InputValue.JsonPayload.IsEmpty())
    {
        FailNodeExecution(JobId, TEXT("Comfy Submit node requires a workflow JSON input."));
        return;
    }

    const TSharedPtr<FJsonObject> LoadedWorkflowJson = ParseJsonObject(InputValue.JsonPayload);
    if (!LoadedWorkflowJson.IsValid())
    {
        FailNodeExecution(JobId, TEXT("Comfy workflow JSON is invalid."));
        return;
    }

    TSharedPtr<FJsonObject> WorkflowJson = ResolveComfyPromptGraphObject(LoadedWorkflowJson);
    if (!WorkflowJson.IsValid())
    {
        FailNodeExecution(JobId, TEXT("Comfy workflow JSON did not contain a prompt graph."));
        return;
    }
    if (LooksLikeComfyVisualWorkflow(LoadedWorkflowJson) && WorkflowJson == LoadedWorkflowJson)
    {
        FailNodeExecution(JobId, TEXT("ComfyUI visual workflow JSON is not supported here unless it contains extra.prompt. Export the workflow from ComfyUI with File -> Export (API) if needed."));
        return;
    }

    if (const FString CompatibilityError = GetComfyWorkflowCompatibilityError(WorkflowJson); !CompatibilityError.IsEmpty())
    {
        FailNodeExecution(JobId, CompatibilityError);
        return;
    }

    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const FString ComfyInputDirectory = Settings->ComfyInputDirectory.Path.IsEmpty()
        ? FString()
        : ResolveProjectRelativeDirectory(Settings->ComfyInputDirectory);

    auto PrepareInjectedInputValue = [&](const FString& SourceInputPath, const FString& NameSuffix)
    {
        if (SourceInputPath.IsEmpty())
        {
            return FString();
        }

        if (Node->bCopyInputMediaToComfyInputDirectory && !ComfyInputDirectory.IsEmpty())
        {
            const FString CopyPrefix = NameSuffix.IsEmpty()
                ? JobId.ToString(EGuidFormats::Digits)
                : FString::Printf(TEXT("%s_%s"), *JobId.ToString(EGuidFormats::Digits), *NameSuffix);
            const FString CopiedInputPath = CopyFileToDirectory(SourceInputPath, ComfyInputDirectory, CopyPrefix);
            return Node->bInjectAbsoluteInputPath
                ? CopiedInputPath
                : FPaths::GetCleanFilename(CopiedInputPath);
        }

        return Node->bInjectAbsoluteInputPath
            ? SourceInputPath
            : FPaths::GetCleanFilename(SourceInputPath);
    };

    FString PrimaryInjectedInputValue;
    if (!InputValue.FilePaths.IsEmpty())
    {
        PrimaryInjectedInputValue = PrepareInjectedInputValue(InputValue.FilePaths[0], TEXT("primary"));
        if (!PrimaryInjectedInputValue.IsEmpty())
        {
            ApplyJsonOverride(WorkflowJson, Node->InputMediaOverridePath, PrimaryInjectedInputValue);
        }
    }

    FString SecondaryInjectedInputValue;
    if (!Node->SecondaryInputMediaOverridePath.IsEmpty() && !Node->SecondaryInputMetadataKey.IsEmpty())
    {
        const FString SecondarySourceInputPath = InputValue.Metadata.FindRef(Node->SecondaryInputMetadataKey);
        SecondaryInjectedInputValue = PrepareInjectedInputValue(SecondarySourceInputPath, TEXT("secondary"));
        if (!SecondaryInjectedInputValue.IsEmpty())
        {
            ApplyJsonOverride(WorkflowJson, Node->SecondaryInputMediaOverridePath, SecondaryInjectedInputValue);
        }
    }

    TSharedPtr<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetObjectField(TEXT("prompt"), WorkflowJson);

    FString BodyString;
    const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&BodyString);
    FJsonSerializer::Serialize(Body.ToSharedRef(), Writer);

    const FString BaseUrl = GetNormalizedComfyBaseUrl(Settings);
    const FString RequestUrl = FString::Printf(TEXT("%s/prompt"), *BaseUrl);

    TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
    Request->SetURL(RequestUrl);
    Request->SetVerb(TEXT("POST"));
    Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
    Request->SetContentAsString(BodyString);

    FAIMediaActiveExecution Execution;
    Execution.RunId = RunId;
    Execution.JobId = JobId;
    Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
    Execution.Node = Node;
    Execution.Kind = EAIMediaExecutionKind::ComfySubmit;
    Execution.StartedSeconds = FPlatformTime::Seconds();
    Execution.InputValue = InputValue;
    Execution.HttpRequest = Request;
    ActiveExecutions.Add(MoveTemp(Execution));

    UpdateNodeProgress(
        JobId,
        EAIMediaNodeExecutionStatus::Running,
        10.f,
        TEXT("Submitting"),
        (PrimaryInjectedInputValue.IsEmpty() && SecondaryInjectedInputValue.IsEmpty())
            ? TEXT("Submitting Comfy workflow")
            : TEXT("Prepared input and submitting Comfy workflow"));

    const TMap<FString, FString> UpstreamMetadata = InputValue.Metadata;
    const FString UpstreamPosterFramePath = ResolvePreferredPosterFramePath(InputValue);
    Request->OnProcessRequestComplete().BindLambda([this, JobId, UpstreamMetadata, UpstreamPosterFramePath, RequestUrl, BodyString](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
    {
        FAIMediaExecutionValue OutputValue;
        OutputValue.DataType = EAIMediaDataType::JobHandle;
        OutputValue.Metadata = UpstreamMetadata;
        if (!UpstreamPosterFramePath.IsEmpty())
        {
            OutputValue.Metadata.FindOrAdd(TEXT("poster_frame_path")) = UpstreamPosterFramePath;
        }

        if (!bConnectedSuccessfully || !HttpResponse.IsValid())
        {
            const FString FailureMessage = FString::Printf(
                TEXT("Failed to submit request to ComfyUI. Url=%s"),
                *RequestUrl);
            UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ComfySubmit] %s RequestBody=%s"),
                *FailureMessage,
                *LimitForDiagnostics(BodyString));
            FailNodeExecution(JobId, FailureMessage);
            return;
        }

        const FString ResponseBody = HttpResponse->GetContentAsString();
        const int32 ResponseCode = HttpResponse->GetResponseCode();
        TSharedPtr<FJsonObject> ResponseJson = ParseJsonObject(ResponseBody);
        if (!ResponseJson.IsValid() || !ResponseJson->HasField(TEXT("prompt_id")))
        {
            const FString FailureMessage = FString::Printf(
                TEXT("ComfyUI response did not include prompt_id. Url=%s Code=%d Body=%s"),
                *RequestUrl,
                ResponseCode,
                *LimitForDiagnostics(ResponseBody));
            UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ComfySubmit] %s RequestBody=%s"),
                *FailureMessage,
                *LimitForDiagnostics(BodyString));
            FailNodeExecution(JobId, FailureMessage);
            return;
        }

        OutputValue.Metadata.Add(TEXT("prompt_id"), ResponseJson->GetStringField(TEXT("prompt_id")));
        if (ResponseJson->HasField(TEXT("number")))
        {
            OutputValue.Metadata.Add(TEXT("queue_number"), LexToString(ResponseJson->GetIntegerField(TEXT("number"))));
        }

        CompleteNodeExecution(JobId, true, OutputValue, FString(), OutputValue.Metadata.FindRef(TEXT("prompt_id")));
    });

    Request->ProcessRequest();
}

void UAIMediaEditorSubsystem::BeginComfyFetchJob(const FGuid& RunId, const FGuid& JobId, UAIMediaComfyNode* Node, const FAIMediaExecutionValue& InputValue)
{
    const FString PromptId = InputValue.Metadata.FindRef(TEXT("prompt_id"));
    if (PromptId.IsEmpty())
    {
        FailNodeExecution(JobId, TEXT("Comfy Fetch node requires prompt_id metadata from Submit Job."));
        return;
    }

    FAIMediaActiveExecution Execution;
    Execution.RunId = RunId;
    Execution.JobId = JobId;
    Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
    Execution.Node = Node;
    Execution.Kind = EAIMediaExecutionKind::ComfyFetch;
    Execution.StartedSeconds = FPlatformTime::Seconds();
    Execution.LastPollSeconds = 0.0;
    Execution.InputValue = InputValue;
    Execution.OutputPath = PromptId;
    ActiveExecutions.Add(MoveTemp(Execution));

    UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Running, 5.f, TEXT("Polling"), TEXT("Waiting for ComfyUI result"), FString(), PromptId);
}

void UAIMediaEditorSubsystem::BeginImageGenerationJob(const FGuid& RunId, const FGuid& JobId, UAIMediaImageGenerationNode* Node, const FAIMediaExecutionValue& InputValue)
{
    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    if (!Settings)
    {
        FailNodeExecution(JobId, TEXT("Image Generation settings are unavailable."));
        return;
    }

    const FString ApiKey = Settings->ImageApiKey.TrimStartAndEnd();
    if (ApiKey.IsEmpty())
    {
        FailNodeExecution(JobId, TEXT("Image Generation node requires an API key in Project Settings -> Plugins -> AI Media Workflow -> Image Generation."));
        return;
    }

    const FString Prompt = Node ? Node->Prompt.TrimStartAndEnd() : FString();
    if (Prompt.IsEmpty())
    {
        FailNodeExecution(JobId, TEXT("Image Generation node requires a prompt."));
        return;
    }

    const FString Model = ResolveImageGenerationModel(Node, Settings);
    const float RequestTimeoutSeconds = FMath::Max(Settings->ImageRequestTimeoutSeconds, 30.f);
    const FString BaseUrl = GetNormalizedImageApiBaseUrl(Settings);
    const FString ImageSize = BuildImageGenerationSize(Node);
    const FString BaseOutputDirectory = !Node->TargetDirectory.Path.IsEmpty()
        ? ResolveProjectRelativeDirectory(Node->TargetDirectory)
        : ResolveProjectRelativeDirectory(Settings->ExportDirectory);
    IFileManager::Get().MakeDirectory(*BaseOutputDirectory, true);

    const int32 ImageCount = GetImageGenerationCount(Node);
    const FString DefaultStem = Node->Operation == EAIMediaImageGenerationOperation::ImageToImage
        ? TEXT("generated_edit")
        : TEXT("generated_image");
    const FString OutputFileName = GetOrDefaultOutputName(Node, DefaultStem, TEXT(".png"));
    const FString OutputPath = BuildIndexedImageOutputPath(BaseOutputDirectory, OutputFileName, 0, ImageCount);

    const UAIMediaWorkflowAsset* WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
    const TArray<FAIMediaImageReferenceInput> ReferenceInputs = CollectImageGenerationReferenceInputs(WorkflowAsset, Node, InputValue);
    const FString ResolvedPrompt = Node->Operation == EAIMediaImageGenerationOperation::ImageToImage
        ? ResolveImageGenerationPrompt(Prompt, ReferenceInputs)
        : Prompt;

    TArray<FString> ReferenceImagePaths;
    if (Node->Operation == EAIMediaImageGenerationOperation::ImageToImage)
    {
        if (InputValue.DataType == EAIMediaDataType::Video || InputValue.DataType == EAIMediaDataType::FrameSequence)
        {
            FailNodeExecution(JobId, TEXT("Image to Image node only supports image inputs. Video and frame sequence inputs are not supported."));
            return;
        }

        for (const FAIMediaImageReferenceInput& ReferenceInput : ReferenceInputs)
        {
            if (!ReferenceInput.FilePath.IsEmpty())
            {
                ReferenceImagePaths.AddUnique(ReferenceInput.FilePath);
            }
        }

        if (ReferenceImagePaths.IsEmpty())
        {
            FailNodeExecution(JobId, TEXT("Image to Image node could not resolve any readable input image files."));
            return;
        }
    }

    const int32 SourceReferenceCount = ReferenceImagePaths.Num();
    const TSharedRef<TArray<FString>, ESPMode::ThreadSafe> SavedGeneratedImagePaths = MakeShared<TArray<FString>, ESPMode::ThreadSafe>();
    const auto BuildGeneratedOutputValue = [Prompt, ResolvedPrompt, Model, ImageSize, SourceReferenceCount](const TArray<FString>& SavedOutputPaths, const FString& RevisedPrompt)
    {
        FAIMediaExecutionValue OutputValue;
        OutputValue.DataType = EAIMediaDataType::Image;
        OutputValue.FilePaths = SavedOutputPaths;
        OutputValue.Metadata.Add(TEXT("prompt"), Prompt);
        OutputValue.Metadata.Add(TEXT("resolved_prompt"), ResolvedPrompt);
        OutputValue.Metadata.Add(TEXT("model"), Model);
        OutputValue.Metadata.Add(TEXT("size"), ImageSize);
        OutputValue.Metadata.Add(TEXT("image_count"), LexToString(SavedOutputPaths.Num()));
        OutputValue.Metadata.Add(TEXT("source_reference_count"), LexToString(SourceReferenceCount));
        if (!RevisedPrompt.IsEmpty())
        {
            OutputValue.Metadata.Add(TEXT("revised_prompt"), RevisedPrompt);
        }
        return OutputValue;
    };
    const auto SaveGeneratedImages = [this, JobId, BaseOutputDirectory, OutputFileName, ImageCount, SavedGeneratedImagePaths, BuildGeneratedOutputValue](const TArray<TArray<uint8>>& ImageBytesArray, const FString& RevisedPrompt, bool bCompleteAfterSave)
    {
        if (ImageBytesArray.IsEmpty())
        {
            FailNodeExecution(JobId, TEXT("Image Generation response did not include image bytes."));
            return false;
        }

        const int32 SaveCount = FMath::Min(ImageBytesArray.Num(), FMath::Max(0, ImageCount - SavedGeneratedImagePaths->Num()));
        for (int32 Index = 0; Index < SaveCount; ++Index)
        {
            const TArray<uint8>& ImageBytes = ImageBytesArray[Index];
            if (ImageBytes.IsEmpty())
            {
                continue;
            }

            const int32 SavedIndex = SavedGeneratedImagePaths->Num();
            const FString IndexedOutputPath = BuildIndexedImageOutputPath(BaseOutputDirectory, OutputFileName, SavedIndex, ImageCount);
            if (!FFileHelper::SaveArrayToFile(ImageBytes, *IndexedOutputPath))
            {
                FailNodeExecution(JobId, FString::Printf(TEXT("Failed to save generated image to %s."), *IndexedOutputPath));
                return false;
            }

            SavedGeneratedImagePaths->Add(IndexedOutputPath);

            const FAIMediaExecutionValue PartialOutputValue = BuildGeneratedOutputValue(*SavedGeneratedImagePaths, RevisedPrompt);
            const float Progress = 10.f + (85.f * static_cast<float>(SavedGeneratedImagePaths->Num()) / static_cast<float>(FMath::Max(ImageCount, 1)));
            PublishPartialNodeOutput(
                JobId,
                PartialOutputValue,
                (*SavedGeneratedImagePaths)[0],
                FMath::Clamp(Progress, 10.f, 95.f),
                FString::Printf(TEXT("Generated %d/%d image%s"), SavedGeneratedImagePaths->Num(), ImageCount, SavedGeneratedImagePaths->Num() == 1 ? TEXT("") : TEXT("s")));
        }

        if (SavedGeneratedImagePaths->IsEmpty())
        {
            FailNodeExecution(JobId, TEXT("Image Generation response did not produce any savable images."));
            return false;
        }

        if (bCompleteAfterSave)
        {
            const FAIMediaExecutionValue OutputValue = BuildGeneratedOutputValue(*SavedGeneratedImagePaths, RevisedPrompt);
            CompleteNodeExecution(JobId, true, OutputValue, FString(), (*SavedGeneratedImagePaths)[0]);
        }

        return true;
    };
    const auto FinalizeGeneratedImages = [SaveGeneratedImages](const TArray<TArray<uint8>>& ImageBytesArray, const FString& RevisedPrompt)
    {
        SaveGeneratedImages(ImageBytesArray, RevisedPrompt, true);
    };

    const auto HandleOpenAIImageGenerationResponse = [this, JobId, BaseOutputDirectory, OutputFileName, ImageCount, FinalizeGeneratedImages](const FString& ResponseBody)
    {
        const TSharedPtr<FJsonObject> ResponseJson = ParseJsonObject(ResponseBody);
        if (!ResponseJson.IsValid() || !ResponseJson->HasTypedField<EJson::Array>(TEXT("data")))
        {
            const FString ErrorMessage = ExtractImageGenerationErrorMessage(ResponseBody);
            FailNodeExecution(JobId, ErrorMessage.IsEmpty()
                ? FString::Printf(TEXT("Image Generation response was invalid: %s"), *LimitForDiagnostics(ResponseBody))
                : ErrorMessage);
            return;
        }

        const TArray<TSharedPtr<FJsonValue>>& DataArray = ResponseJson->GetArrayField(TEXT("data"));
        if (DataArray.IsEmpty())
        {
            FailNodeExecution(JobId, TEXT("Image Generation response returned no images."));
            return;
        }

        FString RevisedPrompt;
        TArray<TArray<uint8>> DecodedImages;
        TArray<FString> RemoteImageUrls;
        const int32 DecodeCount = FMath::Min(DataArray.Num(), ImageCount);
        for (int32 Index = 0; Index < DecodeCount; ++Index)
        {
            const TSharedPtr<FJsonObject> ImageObject = DataArray[Index].IsValid() ? DataArray[Index]->AsObject() : nullptr;
            if (!ImageObject.IsValid())
            {
                continue;
            }

            if (RevisedPrompt.IsEmpty() && ImageObject->HasField(TEXT("revised_prompt")))
            {
                RevisedPrompt = ImageObject->GetStringField(TEXT("revised_prompt"));
            }

            FString Base64Image;
            if (ImageObject->TryGetStringField(TEXT("b64_json"), Base64Image) && !Base64Image.IsEmpty())
            {
                TArray<uint8> DecodedBytes;
                if (!FBase64::Decode(Base64Image, DecodedBytes))
                {
                    FailNodeExecution(JobId, TEXT("Image Generation returned invalid base64 image data."));
                    return;
                }

                DecodedImages.Add(MoveTemp(DecodedBytes));
                continue;
            }

            FString RemoteImageUrl;
            if (ImageObject->TryGetStringField(TEXT("url"), RemoteImageUrl) && !RemoteImageUrl.IsEmpty())
            {
                RemoteImageUrls.Add(RemoteImageUrl);
            }
        }

        if (!DecodedImages.IsEmpty() && RemoteImageUrls.IsEmpty())
        {
            FinalizeGeneratedImages(DecodedImages, RevisedPrompt);
            return;
        }

        if (!RemoteImageUrls.IsEmpty())
        {
            const TSharedRef<TArray<TArray<uint8>>, ESPMode::ThreadSafe> DownloadedImages = MakeShared<TArray<TArray<uint8>>, ESPMode::ThreadSafe>(DecodedImages);
            const TSharedRef<TArray<FString>, ESPMode::ThreadSafe> PendingUrls = MakeShared<TArray<FString>, ESPMode::ThreadSafe>(RemoteImageUrls);
            const int32 TotalImageCount = FMath::Min(ImageCount, DownloadedImages->Num() + PendingUrls->Num());
            const TSharedRef<TFunction<void(int32)>, ESPMode::ThreadSafe> DownloadNextImage =
                MakeShared<TFunction<void(int32)>, ESPMode::ThreadSafe>();

            *DownloadNextImage = [this, JobId, BaseOutputDirectory, OutputFileName, RevisedPrompt, FinalizeGeneratedImages, DownloadedImages, PendingUrls, TotalImageCount, DownloadNextImage](int32 UrlIndex)
            {
                if (UrlIndex >= PendingUrls->Num())
                {
                    if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
                    {
                        return Candidate.JobId == JobId;
                    }))
                    {
                        ActiveExecution->HttpRequest.Reset();
                    }

                    FinalizeGeneratedImages(*DownloadedImages, RevisedPrompt);
                    return;
                }

                TSharedRef<IHttpRequest, ESPMode::ThreadSafe> DownloadRequest = FHttpModule::Get().CreateRequest();
                DownloadRequest->SetURL((*PendingUrls)[UrlIndex]);
                DownloadRequest->SetVerb(TEXT("GET"));

                if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
                {
                    return Candidate.JobId == JobId;
                }))
                {
                    ActiveExecution->HttpRequest = DownloadRequest;
                }

                const int32 DownloadedCount = DownloadedImages->Num();
                const int32 DisplayIndex = FMath::Clamp(DownloadedCount + 1, 1, FMath::Max(TotalImageCount, 1));
                const float Progress = TotalImageCount > 0
                    ? (80.f + (15.f * static_cast<float>(DownloadedCount) / static_cast<float>(TotalImageCount)))
                    : 80.f;
                UpdateNodeProgress(
                    JobId,
                    EAIMediaNodeExecutionStatus::Running,
                    Progress,
                    TEXT("Downloading"),
                    FString::Printf(TEXT("Downloading generated image %d/%d"), DisplayIndex, FMath::Max(TotalImageCount, 1)),
                    FString(),
                    BuildIndexedImageOutputPath(BaseOutputDirectory, OutputFileName, DownloadedCount, FMath::Max(TotalImageCount, 1)));

                DownloadRequest->OnProcessRequestComplete().BindLambda([this, JobId, RevisedPrompt, DownloadedImages, DownloadNextImage, UrlIndex](FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bConnectedSuccessfully) mutable
                {
                    if (!bConnectedSuccessfully || !ResponsePtr.IsValid())
                    {
                        if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
                        {
                            return Candidate.JobId == JobId;
                        }))
                        {
                            ActiveExecution->HttpRequest.Reset();
                        }

                        FailNodeExecution(JobId, TEXT("Failed to download generated image."));
                        return;
                    }

                    if (ResponsePtr->GetResponseCode() >= 400)
                    {
                        if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
                        {
                            return Candidate.JobId == JobId;
                        }))
                        {
                            ActiveExecution->HttpRequest.Reset();
                        }

                        FailNodeExecution(JobId, FString::Printf(TEXT("Generated image download failed with HTTP %d."), ResponsePtr->GetResponseCode()));
                        return;
                    }

                    DownloadedImages->Add(ResponsePtr->GetContent());
                    (*DownloadNextImage)(UrlIndex + 1);
                });

                DownloadRequest->ProcessRequest();
            };

            (*DownloadNextImage)(0);
            return;
        }

        FailNodeExecution(JobId, TEXT("Image Generation response did not include b64_json or url."));
    };

    const auto HandleGeminiImageGenerationResponse = [this, JobId, FinalizeGeneratedImages](const FString& ResponseBody)
    {
        TArray<TArray<uint8>> DecodedImages;
        FString ErrorMessage;
        if (!TryExtractGeminiImageBytes(ResponseBody, DecodedImages, ErrorMessage))
        {
            FailNodeExecution(JobId, ErrorMessage);
            return;
        }

        FinalizeGeneratedImages(DecodedImages, FString());
    };

    FAIMediaActiveExecution Execution;
    Execution.RunId = RunId;
    Execution.JobId = JobId;
    Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
    Execution.Node = Node;
    Execution.Kind = EAIMediaExecutionKind::ImageGeneration;
    Execution.StartedSeconds = FPlatformTime::Seconds();
    Execution.AttemptStartedSeconds = Execution.StartedSeconds;
    Execution.AttemptStartProgressPercent = 0.f;
    Execution.InputValue = InputValue;
    Execution.OutputPath = OutputPath;

    if (IsGeminiImageGenerationModel(Node))
    {
        const FString RequestUrl = FString::Printf(TEXT("%s/v1beta/models/%s:generateContent?key=%s"), *BaseUrl, *Model, *ApiKey);
        Execution.MaxAttempts = 2;
        ActiveExecutions.Add(MoveTemp(Execution));

        const int32 RequestedImageCount = FMath::Max(ImageCount, 1);
        const TSharedRef<TFunction<void(int32, int32)>, ESPMode::ThreadSafe> SubmitSingleGeminiRequest =
            MakeShared<TFunction<void(int32, int32)>, ESPMode::ThreadSafe>();

        *SubmitSingleGeminiRequest = [this, JobId, ResolvedPrompt, ReferenceImagePaths, RequestUrl, RequestTimeoutSeconds, RequestedImageCount, SourceReferenceCount, Node, SaveGeneratedImages, SubmitSingleGeminiRequest](int32 ImageIndex, int32 AttemptNumber)
        {
            const TSharedPtr<FJsonObject> Body = BuildGeminiImageGenerationRequest(ResolvedPrompt, ReferenceImagePaths, 1);

            FString BodyString;
            const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&BodyString);
            FJsonSerializer::Serialize(Body.ToSharedRef(), Writer);

            TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
            Request->SetURL(RequestUrl);
            Request->SetVerb(TEXT("POST"));
            Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
            Request->SetTimeout(RequestTimeoutSeconds);
            Request->SetActivityTimeout(RequestTimeoutSeconds);
            Request->SetContentAsString(BodyString);

            if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
            {
                return Candidate.JobId == JobId;
            }))
            {
                ActiveExecution->HttpRequest = Request;
                ActiveExecution->CurrentAttempt = AttemptNumber;
                ActiveExecution->MaxAttempts = 2;
                ActiveExecution->AttemptStartedSeconds = FPlatformTime::Seconds();
            }

            const float ProgressBase = RequestedImageCount > 0
                ? (static_cast<float>(ImageIndex) / static_cast<float>(RequestedImageCount)) * 80.f
                : 0.f;
            UpdateNodeProgress(
                JobId,
                EAIMediaNodeExecutionStatus::Running,
                FMath::Clamp((Node->Operation == EAIMediaImageGenerationOperation::ImageToImage ? 15.f : 10.f) + ProgressBase, 10.f, 89.f),
                AttemptNumber > 1 ? TEXT("Retrying") : (Node->Operation == EAIMediaImageGenerationOperation::ImageToImage ? TEXT("Uploading") : TEXT("Submitting")),
                AttemptNumber > 1
                    ? FString::Printf(TEXT("Retrying Gemini image %d/%d (attempt %d/2)"), ImageIndex + 1, RequestedImageCount, AttemptNumber)
                    : (Node->Operation == EAIMediaImageGenerationOperation::ImageToImage
                        ? FString::Printf(TEXT("Uploading Gemini image %d/%d with %d reference image%s"), ImageIndex + 1, RequestedImageCount, SourceReferenceCount, SourceReferenceCount == 1 ? TEXT("") : TEXT("s"))
                        : FString::Printf(TEXT("Submitting Gemini image %d/%d"), ImageIndex + 1, RequestedImageCount)),
                FString(),
                FString());

            Request->OnProcessRequestComplete().BindLambda([this, JobId, RequestUrl, BodyString, RequestTimeoutSeconds, RequestedImageCount, ImageIndex, AttemptNumber, SaveGeneratedImages, SubmitSingleGeminiRequest](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
            {
                if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
                {
                    return Candidate.JobId == JobId;
                }))
                {
                    ActiveExecution->HttpRequest.Reset();
                }

                const bool bCanRetry = AttemptNumber < 2 && (!bConnectedSuccessfully || !HttpResponse.IsValid());
                if (bCanRetry)
                {
                    (*SubmitSingleGeminiRequest)(ImageIndex, AttemptNumber + 1);
                    return;
                }

                if (!bConnectedSuccessfully || !HttpResponse.IsValid())
                {
                    FailNodeExecution(JobId, FString::Printf(TEXT("Failed to reach Gemini Image API. The request may have timed out after %.0f seconds. Url=%s"), RequestTimeoutSeconds, *RequestUrl));
                    return;
                }

                const FString ResponseBody = HttpResponse->GetContentAsString();
                if (HttpResponse->GetResponseCode() >= 400)
                {
                    const FString ErrorMessage = ExtractImageGenerationErrorMessage(ResponseBody);
                    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ImageGeneration] Gemini failed Url=%s Body=%s Response=%s"),
                        *RequestUrl,
                        *LimitForDiagnostics(BodyString),
                        *LimitForDiagnostics(ResponseBody));
                    FailNodeExecution(JobId, ErrorMessage.IsEmpty()
                        ? FString::Printf(TEXT("Gemini image request failed with HTTP %d."), HttpResponse->GetResponseCode())
                        : ErrorMessage);
                    return;
                }

                TArray<TArray<uint8>> DecodedImages;
                FString ErrorMessage;
                if (!TryExtractGeminiImageBytes(ResponseBody, DecodedImages, ErrorMessage))
                {
                    FailNodeExecution(JobId, ErrorMessage);
                    return;
                }

                if (!SaveGeneratedImages(DecodedImages, FString(), ImageIndex + 1 >= RequestedImageCount))
                {
                    return;
                }

                if (ImageIndex + 1 < RequestedImageCount)
                {
                    (*SubmitSingleGeminiRequest)(ImageIndex + 1, 1);
                }
            });

            Request->ProcessRequest();
        };

        (*SubmitSingleGeminiRequest)(0, 1);
        return;
    }

    if (Node->Operation == EAIMediaImageGenerationOperation::TextToImage)
    {
        const FString RequestUrl = FString::Printf(TEXT("%s/v1/images/generations"), *BaseUrl);
        Execution.MaxAttempts = 2;
        ActiveExecutions.Add(MoveTemp(Execution));

        const int32 RequestedImageCount = FMath::Max(ImageCount, 1);
        const TSharedRef<TFunction<void(int32, int32)>, ESPMode::ThreadSafe> SubmitSingleImageRequest =
            MakeShared<TFunction<void(int32, int32)>, ESPMode::ThreadSafe>();

        *SubmitSingleImageRequest = [this, JobId, Model, ResolvedPrompt, ImageSize, ApiKey, RequestUrl, RequestTimeoutSeconds, RequestedImageCount, SaveGeneratedImages, SubmitSingleImageRequest](int32 ImageIndex, int32 AttemptNumber)
        {
            TSharedPtr<FJsonObject> Body = MakeShared<FJsonObject>();
            Body->SetStringField(TEXT("model"), Model);
            Body->SetStringField(TEXT("prompt"), ResolvedPrompt);
            Body->SetStringField(TEXT("size"), ImageSize);
            Body->SetStringField(TEXT("output_format"), TEXT("png"));
            Body->SetNumberField(TEXT("n"), 1);

            FString BodyString;
            const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&BodyString);
            FJsonSerializer::Serialize(Body.ToSharedRef(), Writer);

            TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
            Request->SetURL(RequestUrl);
            Request->SetVerb(TEXT("POST"));
            Request->SetHeader(TEXT("Authorization"), FString::Printf(TEXT("Bearer %s"), *ApiKey));
            Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
            Request->SetTimeout(RequestTimeoutSeconds);
            Request->SetActivityTimeout(RequestTimeoutSeconds);
            Request->SetContentAsString(BodyString);

            if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
            {
                return Candidate.JobId == JobId;
            }))
            {
                ActiveExecution->HttpRequest = Request;
                ActiveExecution->CurrentAttempt = AttemptNumber;
                ActiveExecution->MaxAttempts = 2;
                ActiveExecution->AttemptStartedSeconds = FPlatformTime::Seconds();
            }

            const float ProgressBase = RequestedImageCount > 0
                ? (static_cast<float>(ImageIndex) / static_cast<float>(RequestedImageCount)) * 80.f
                : 0.f;
            UpdateNodeProgress(
                JobId,
                EAIMediaNodeExecutionStatus::Running,
                FMath::Clamp(10.f + ProgressBase, 10.f, 89.f),
                AttemptNumber > 1 ? TEXT("Retrying") : TEXT("Submitting"),
                AttemptNumber > 1
                    ? FString::Printf(TEXT("Retrying image %d/%d (attempt %d/2)"), ImageIndex + 1, RequestedImageCount, AttemptNumber)
                    : FString::Printf(TEXT("Submitting image %d/%d"), ImageIndex + 1, RequestedImageCount),
                FString(),
                FString());

            Request->OnProcessRequestComplete().BindLambda([this, JobId, RequestUrl, BodyString, RequestTimeoutSeconds, RequestedImageCount, ImageIndex, AttemptNumber, SaveGeneratedImages, SubmitSingleImageRequest](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
            {
                if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
                {
                    return Candidate.JobId == JobId;
                }))
                {
                    ActiveExecution->HttpRequest.Reset();
                }

                const bool bCanRetry = AttemptNumber < 2 && (!bConnectedSuccessfully || !HttpResponse.IsValid());
                if (bCanRetry)
                {
                    (*SubmitSingleImageRequest)(ImageIndex, AttemptNumber + 1);
                    return;
                }

                if (!bConnectedSuccessfully || !HttpResponse.IsValid())
                {
                    FailNodeExecution(JobId, FString::Printf(TEXT("Failed to reach Image Generation API. The request may have timed out after %.0f seconds. Url=%s"), RequestTimeoutSeconds, *RequestUrl));
                    return;
                }

                const FString ResponseBody = HttpResponse->GetContentAsString();
                if (HttpResponse->GetResponseCode() >= 400)
                {
                    const FString ErrorMessage = ExtractImageGenerationErrorMessage(ResponseBody);
                    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ImageGeneration] TextToImage failed Url=%s Body=%s Response=%s"),
                        *RequestUrl,
                        *LimitForDiagnostics(BodyString),
                        *LimitForDiagnostics(ResponseBody));
                    FailNodeExecution(JobId, ErrorMessage.IsEmpty()
                        ? FString::Printf(TEXT("Image Generation request failed with HTTP %d."), HttpResponse->GetResponseCode())
                        : ErrorMessage);
                    return;
                }

                const TSharedPtr<FJsonObject> ResponseJson = ParseJsonObject(ResponseBody);
                if (!ResponseJson.IsValid() || !ResponseJson->HasTypedField<EJson::Array>(TEXT("data")))
                {
                    const FString ErrorMessage = ExtractImageGenerationErrorMessage(ResponseBody);
                    FailNodeExecution(JobId, ErrorMessage.IsEmpty()
                        ? FString::Printf(TEXT("Image Generation response was invalid: %s"), *LimitForDiagnostics(ResponseBody))
                        : ErrorMessage);
                    return;
                }

                const TArray<TSharedPtr<FJsonValue>>& DataArray = ResponseJson->GetArrayField(TEXT("data"));
                if (DataArray.IsEmpty())
                {
                    FailNodeExecution(JobId, TEXT("Image Generation response returned no images."));
                    return;
                }

                FString RevisedPrompt;
                TArray<TArray<uint8>> DecodedImages;
                TArray<FString> RemoteImageUrls;
                const TSharedPtr<FJsonObject> ImageObject = DataArray[0].IsValid() ? DataArray[0]->AsObject() : nullptr;
                if (ImageObject.IsValid())
                {
                    if (ImageObject->HasField(TEXT("revised_prompt")))
                    {
                        RevisedPrompt = ImageObject->GetStringField(TEXT("revised_prompt"));
                    }

                    FString Base64Image;
                    if (ImageObject->TryGetStringField(TEXT("b64_json"), Base64Image) && !Base64Image.IsEmpty())
                    {
                        TArray<uint8> DecodedBytes;
                        if (!FBase64::Decode(Base64Image, DecodedBytes))
                        {
                            FailNodeExecution(JobId, TEXT("Image Generation returned invalid base64 image data."));
                            return;
                        }

                        DecodedImages.Add(MoveTemp(DecodedBytes));
                    }
                    else
                    {
                        FString RemoteImageUrl;
                        if (ImageObject->TryGetStringField(TEXT("url"), RemoteImageUrl) && !RemoteImageUrl.IsEmpty())
                        {
                            RemoteImageUrls.Add(RemoteImageUrl);
                        }
                    }
                }

                const auto ContinueAfterOneImage = [this, JobId, RequestedImageCount, ImageIndex, RevisedPrompt, SaveGeneratedImages, SubmitSingleImageRequest](const TArray<TArray<uint8>>& NewImages)
                {
                    if (!SaveGeneratedImages(NewImages, RevisedPrompt, ImageIndex + 1 >= RequestedImageCount))
                    {
                        return;
                    }

                    if (ImageIndex + 1 < RequestedImageCount)
                    {
                        (*SubmitSingleImageRequest)(ImageIndex + 1, 1);
                    }
                };

                if (!DecodedImages.IsEmpty() && RemoteImageUrls.IsEmpty())
                {
                    ContinueAfterOneImage(DecodedImages);
                    return;
                }

                if (!RemoteImageUrls.IsEmpty())
                {
                    TSharedRef<IHttpRequest, ESPMode::ThreadSafe> DownloadRequest = FHttpModule::Get().CreateRequest();
                    DownloadRequest->SetURL(RemoteImageUrls[0]);
                    DownloadRequest->SetVerb(TEXT("GET"));

                    if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
                    {
                        return Candidate.JobId == JobId;
                    }))
                    {
                        ActiveExecution->HttpRequest = DownloadRequest;
                    }

                    UpdateNodeProgress(
                        JobId,
                        EAIMediaNodeExecutionStatus::Running,
                        FMath::Clamp(80.f + (10.f * static_cast<float>(ImageIndex) / static_cast<float>(FMath::Max(RequestedImageCount, 1))), 80.f, 95.f),
                        TEXT("Downloading"),
                        FString::Printf(TEXT("Downloading generated image %d/%d"), ImageIndex + 1, RequestedImageCount),
                        FString(),
                        FString());

                    DownloadRequest->OnProcessRequestComplete().BindLambda([this, JobId, ContinueAfterOneImage](FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bConnectedSuccessfully) mutable
                    {
                        if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
                        {
                            return Candidate.JobId == JobId;
                        }))
                        {
                            ActiveExecution->HttpRequest.Reset();
                        }

                        if (!bConnectedSuccessfully || !ResponsePtr.IsValid())
                        {
                            FailNodeExecution(JobId, TEXT("Failed to download generated image."));
                            return;
                        }

                        if (ResponsePtr->GetResponseCode() >= 400)
                        {
                            FailNodeExecution(JobId, FString::Printf(TEXT("Generated image download failed with HTTP %d."), ResponsePtr->GetResponseCode()));
                            return;
                        }

                        ContinueAfterOneImage({ ResponsePtr->GetContent() });
                    });

                    DownloadRequest->ProcessRequest();
                    return;
                }

                FailNodeExecution(JobId, TEXT("Image Generation response did not include b64_json or url."));
            });

            Request->ProcessRequest();
        };

        (*SubmitSingleImageRequest)(0, 1);
        return;
    }

    FString Boundary = FString::Printf(TEXT("----AIMediaBoundary%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    TArray<uint8> BodyBytes;
    AppendMultipartTextPart(BodyBytes, Boundary, TEXT("model"), Model);
    AppendMultipartTextPart(BodyBytes, Boundary, TEXT("prompt"), ResolvedPrompt);
    AppendMultipartTextPart(BodyBytes, Boundary, TEXT("size"), ImageSize);
    AppendMultipartTextPart(BodyBytes, Boundary, TEXT("output_format"), TEXT("png"));
    AppendMultipartTextPart(BodyBytes, Boundary, TEXT("n"), LexToString(ImageCount));
    for (const FString& ReferencePath : ReferenceImagePaths)
    {
        if (!AppendMultipartFilePart(BodyBytes, Boundary, TEXT("image[]"), ReferencePath))
        {
            FailNodeExecution(JobId, FString::Printf(TEXT("Failed to read reference image: %s"), *ReferencePath));
            return;
        }
    }
    AppendUtf8ToByteArray(BodyBytes, FString::Printf(TEXT("--%s--\r\n"), *Boundary));

    const FString RequestUrl = FString::Printf(TEXT("%s/v1/images/edits"), *BaseUrl);
    TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
    Request->SetURL(RequestUrl);
    Request->SetVerb(TEXT("POST"));
    Request->SetHeader(TEXT("Authorization"), FString::Printf(TEXT("Bearer %s"), *ApiKey));
    Request->SetHeader(TEXT("Content-Type"), FString::Printf(TEXT("multipart/form-data; boundary=%s"), *Boundary));
    Request->SetTimeout(RequestTimeoutSeconds);
    Request->SetActivityTimeout(RequestTimeoutSeconds);
    Request->SetContent(BodyBytes);

    Execution.MaxAttempts = 2;
    Execution.HttpRequest = Request;
    ActiveExecutions.Add(MoveTemp(Execution));

    UpdateNodeProgress(
        JobId,
        EAIMediaNodeExecutionStatus::Running,
        15.f,
        TEXT("Uploading"),
        FString::Printf(TEXT("Uploading %d reference image%s (attempt 1/2)"), SourceReferenceCount, SourceReferenceCount == 1 ? TEXT("") : TEXT("s")),
        FString(),
        OutputPath);

    Request->OnProcessRequestComplete().BindLambda([this, JobId, RequestUrl, HandleOpenAIImageGenerationResponse, RequestTimeoutSeconds](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
    {
        FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
        {
            return Candidate.JobId == JobId;
        });

        if (ActiveExecution)
        {
            ActiveExecution->HttpRequest.Reset();
        }

        const bool bCanRetry = ActiveExecution
            && ActiveExecution->CurrentAttempt < ActiveExecution->MaxAttempts
            && (!bConnectedSuccessfully || !HttpResponse.IsValid());

        if (bCanRetry)
        {
            ActiveExecution->CurrentAttempt++;
            ActiveExecution->AttemptStartedSeconds = FPlatformTime::Seconds();
            ActiveExecution->AttemptStartProgressPercent = FMath::Max(ActiveExecution->AttemptStartProgressPercent, 45.f);

            const UAIMediaEditorSettings* RetrySettings = GetDefault<UAIMediaEditorSettings>();
            const FString RetryApiKey = RetrySettings ? RetrySettings->ImageApiKey.TrimStartAndEnd() : FString();

            TArray<uint8> RetryBodyBytes = HttpRequest->GetContent();

            TSharedRef<IHttpRequest, ESPMode::ThreadSafe> RetryRequest = FHttpModule::Get().CreateRequest();
            RetryRequest->SetURL(RequestUrl);
            RetryRequest->SetVerb(TEXT("POST"));
            RetryRequest->SetHeader(TEXT("Authorization"), FString::Printf(TEXT("Bearer %s"), *RetryApiKey));
            RetryRequest->SetHeader(TEXT("Content-Type"), HttpRequest->GetHeader(TEXT("Content-Type")));
            RetryRequest->SetTimeout(RequestTimeoutSeconds);
            RetryRequest->SetActivityTimeout(RequestTimeoutSeconds);
            RetryRequest->SetContent(RetryBodyBytes);

            ActiveExecution->HttpRequest = RetryRequest;

            UpdateNodeProgress(
                JobId,
                EAIMediaNodeExecutionStatus::Running,
                ActiveExecution->AttemptStartProgressPercent,
                TEXT("Retrying"),
                FString::Printf(TEXT("Retrying image edit request (attempt %d/%d)"), ActiveExecution->CurrentAttempt, ActiveExecution->MaxAttempts),
                FString(),
                ActiveExecution->OutputPath);

            RetryRequest->OnProcessRequestComplete().BindLambda([this, JobId, RequestUrl, HandleOpenAIImageGenerationResponse, RequestTimeoutSeconds](FHttpRequestPtr RetryHttpRequest, FHttpResponsePtr RetryHttpResponse, bool bRetryConnectedSuccessfully)
            {
                if (FAIMediaActiveExecution* RetryActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Candidate)
                {
                    return Candidate.JobId == JobId;
                }))
                {
                    RetryActiveExecution->HttpRequest.Reset();
                }

                if (!bRetryConnectedSuccessfully || !RetryHttpResponse.IsValid())
                {
                    FailNodeExecution(JobId, FString::Printf(TEXT("Failed to reach Image Generation API after %d attempts. The request may have timed out after %.0f seconds. Url=%s"), 2, RequestTimeoutSeconds, *RequestUrl));
                    return;
                }

                const FString RetryResponseBody = RetryHttpResponse->GetContentAsString();
                if (RetryHttpResponse->GetResponseCode() >= 400)
                {
                    const FString RetryErrorMessage = ExtractImageGenerationErrorMessage(RetryResponseBody);
                    FailNodeExecution(JobId, RetryErrorMessage.IsEmpty()
                        ? FString::Printf(TEXT("Image to Image request failed with HTTP %d."), RetryHttpResponse->GetResponseCode())
                        : RetryErrorMessage);
                    return;
                }

                HandleOpenAIImageGenerationResponse(RetryResponseBody);
            });

            RetryRequest->ProcessRequest();
            return;
        }

        if (!bConnectedSuccessfully || !HttpResponse.IsValid())
        {
            FailNodeExecution(JobId, FString::Printf(TEXT("Failed to reach Image Generation API. The request may have timed out after %.0f seconds. Url=%s"), RequestTimeoutSeconds, *RequestUrl));
            return;
        }

        const FString ResponseBody = HttpResponse->GetContentAsString();
        if (HttpResponse->GetResponseCode() >= 400)
        {
            const FString ErrorMessage = ExtractImageGenerationErrorMessage(ResponseBody);
            FailNodeExecution(JobId, ErrorMessage.IsEmpty()
                ? FString::Printf(TEXT("Image to Image request failed with HTTP %d."), HttpResponse->GetResponseCode())
                : ErrorMessage);
            return;
        }

        HandleOpenAIImageGenerationResponse(ResponseBody);
    });

    Request->ProcessRequest();
}

void UAIMediaEditorSubsystem::BeginExternalMediaProcess(const FGuid& RunId, const FGuid& JobId, UAIMediaMediaIONode* Node, const FAIMediaExecutionValue& InputValue)
{
    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const FString FFmpegExecutable = ResolveFFmpegExecutablePath(true);
    if (FFmpegExecutable.IsEmpty() || !FPaths::FileExists(FFmpegExecutable))
    {
        FailNodeExecution(JobId, TEXT("Could not find the ffmpeg executable automatically. Please install FFmpeg or set it in project settings."));
        return;
    }

    const FString BaseOutputDirectory = !Node->TargetDirectory.Path.IsEmpty()
        ? ResolveProjectRelativeDirectory(Node->TargetDirectory)
        : ResolveProjectRelativeDirectory(Settings->ExportDirectory);
    IFileManager::Get().MakeDirectory(*BaseOutputDirectory, true);
    const FString ProgressDirectory = GetFFmpegProgressDirectory(Settings);

    FString OutputPath;
    FString Arguments;
    float ExpectedWork = 0.f;
    FAIMediaExecutionValue OutputValue;
    OutputValue.Metadata = InputValue.Metadata;

    if (Node->Operation == EAIMediaMediaIOOperation::EncodeVideo)
    {
        FString SequencePattern;
        int32 FrameCount = 0;
        if (!InferSequencePattern(InputValue.FilePaths, SequencePattern, FrameCount))
        {
            FailNodeExecution(JobId, TEXT("Could not infer an image sequence pattern for FFmpeg encoding."));
            return;
        }

        const FString OutputFileName = GetOrDefaultOutputName(
            Node,
            TEXT("encoded_video"),
            GetVideoContainerExtension(Node->VideoEncodeSettings.ContainerFormat));
        OutputPath = BaseOutputDirectory / OutputFileName;

        TArray<FString> ReleaseCandidates;
        auto AddReleaseCandidate = [&ReleaseCandidates](const FString& CandidatePath)
        {
            if (!CandidatePath.IsEmpty())
            {
                ReleaseCandidates.AddUnique(CandidatePath);
            }
        };

        if (UAIMediaWorkflowAsset* WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter()))
        {
            if (const FAIMediaNodeOutputSnapshot* ExistingSnapshot = WorkflowAsset->FindNodeOutputSnapshot(Node->NodeGuid))
            {
                AddReleaseCandidate(ExistingSnapshot->PrimaryPath);
                AddReleaseCandidate(ExistingSnapshot->PreviewPath);
            }
        }

        AddReleaseCandidate(Node->ProgressInfo.PreviewFilePath);
        AddReleaseCandidate(OutputPath);
        for (const FString& ReleaseCandidate : ReleaseCandidates)
        {
            RequestPreviewFileRelease(ReleaseCandidate);
        }

        FPlatformProcess::Sleep(0.15f);
        if (!DeleteFileWithRetries(OutputPath))
        {
            for (const FString& ReleaseCandidate : ReleaseCandidates)
            {
                RequestPreviewFileResume(ReleaseCandidate);
            }
            FailNodeExecution(JobId, FString::Printf(TEXT("Output file is still locked and could not be replaced: %s"), *OutputPath));
            return;
        }

        if (UAIMediaWorkflowAsset* WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter()))
        {
            ClearOfflineNodePreviewStateForReexecution(WorkflowAsset, Node);
        }

        const FString ProgressFilePath = ProgressDirectory / FString::Printf(TEXT("ffmpeg_encode_%s.progress"), *JobId.ToString(EGuidFormats::Digits));
        const double EffectiveFrameRate = ResolveExecutionFrameRate(Node, InputValue);
        FAIMediaVideoEncodeSettings RuntimeEncodeSettings = Node->VideoEncodeSettings;
        RuntimeEncodeSettings.FrameRate = FMath::Max(1, FMath::RoundToInt(EffectiveFrameRate));
        Arguments = BuildFFmpegEncodeArguments(RuntimeEncodeSettings, SequencePattern, ProgressFilePath, OutputPath);

        OutputValue.DataType = EAIMediaDataType::Video;
        OutputValue.FilePaths = { OutputPath };
        OutputValue.Metadata.Add(TEXT("video_extension"), FPaths::GetExtension(OutputPath, true));
        OutputValue.Metadata.Add(TEXT("frame_count"), LexToString(FrameCount));
        OutputValue.Metadata.Add(TEXT("frame_rate"), FormatMetadataDouble(EffectiveFrameRate));
        const FString PosterFramePath = ResolvePreferredPosterFramePath(InputValue);
        if (!PosterFramePath.IsEmpty())
        {
            OutputValue.Metadata.Add(TEXT("poster_frame_path"), PosterFramePath);
        }
        if (EffectiveFrameRate > 0.0)
        {
            OutputValue.Metadata.Add(TEXT("duration_seconds"), FormatMetadataDouble(static_cast<double>(FrameCount) / EffectiveFrameRate));
        }
        ExpectedWork = static_cast<float>(FrameCount);

        FAIMediaActiveExecution Execution;
        Execution.RunId = RunId;
        Execution.JobId = JobId;
        Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
        Execution.Node = Node;
        Execution.Kind = EAIMediaExecutionKind::ExternalProcess;
        Execution.StartedSeconds = FPlatformTime::Seconds();
        Execution.InputValue = InputValue;
        Execution.OutputValue = OutputValue;
        Execution.OutputPath = OutputPath;
        Execution.ProgressFilePath = ProgressFilePath;
        Execution.ExpectedTotalWork = ExpectedWork;
        Execution.WorkingDirectory = BaseOutputDirectory;
        void* PipeStdOut = nullptr;
        void* PipeStdErr = nullptr;

        const bool bLaunchDetached =
#if PLATFORM_MAC
            true;
#else
            false;
#endif
        Execution.ProcessHandle = FPlatformProcess::CreateProc(*FFmpegExecutable, *Arguments, bLaunchDetached, true, true, nullptr, 0, *BaseOutputDirectory, PipeStdOut, nullptr, PipeStdErr);
        if (!Execution.ProcessHandle.IsValid())
        {
            CloseExecutionPipes(Execution);
            FailNodeExecution(JobId, TEXT("Failed to launch FFmpeg encode process."));
            return;
        }

        ActiveExecutions.Add(MoveTemp(Execution));
        UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Running, 1.f, TEXT("Encoding Video"), TEXT("Launching FFmpeg encode"), FString(), OutputPath);
        return;
    }

    if (Node->Operation == EAIMediaMediaIOOperation::DecodeVideo)
    {
        const FString SourceVideo = InputValue.FilePaths[0];
        const FString OutputFolder = BaseOutputDirectory / (Node->OutputFileName.IsEmpty() ? TEXT("decoded_frames") : Node->OutputFileName);
        IFileManager::Get().MakeDirectory(*OutputFolder, true);

        const FString ProgressFilePath = ProgressDirectory / FString::Printf(TEXT("ffmpeg_decode_%s.progress"), *JobId.ToString(EGuidFormats::Digits));
        OutputPath = OutputFolder;
        Arguments = FString::Printf(
            TEXT("-y -i %s -progress %s -nostats %s"),
            *EscapeProcessArg(SourceVideo),
            *EscapeProcessArg(ProgressFilePath),
            *EscapeProcessArg(OutputFolder / TEXT("frame_%06d.png")));

        OutputValue.DataType = EAIMediaDataType::FrameSequence;
        const double SourceFrameRate = QueryVideoFrameRate(FFmpegExecutable, SourceVideo);
        const double SourceDurationSeconds = QueryVideoDurationSeconds(FFmpegExecutable, SourceVideo);
        if (SourceFrameRate > 0.0)
        {
            OutputValue.Metadata.Add(TEXT("frame_rate"), FormatMetadataDouble(SourceFrameRate));
        }
        if (SourceDurationSeconds > 0.0)
        {
            OutputValue.Metadata.Add(TEXT("duration_seconds"), FormatMetadataDouble(SourceDurationSeconds));
        }
        ExpectedWork = static_cast<float>(SourceDurationSeconds);

        FAIMediaActiveExecution Execution;
        Execution.RunId = RunId;
        Execution.JobId = JobId;
        Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
        Execution.Node = Node;
        Execution.Kind = EAIMediaExecutionKind::ExternalProcess;
        Execution.StartedSeconds = FPlatformTime::Seconds();
        Execution.InputValue = InputValue;
        Execution.OutputValue = OutputValue;
        Execution.OutputPath = OutputPath;
        Execution.ProgressFilePath = ProgressFilePath;
        Execution.ExpectedTotalWork = ExpectedWork;
        Execution.WorkingDirectory = OutputFolder;
        void* PipeStdOut = nullptr;
        void* PipeStdErr = nullptr;

        const bool bLaunchDetached =
#if PLATFORM_MAC
            true;
#else
            false;
#endif
        Execution.ProcessHandle = FPlatformProcess::CreateProc(*FFmpegExecutable, *Arguments, bLaunchDetached, true, true, nullptr, 0, *OutputFolder, PipeStdOut, nullptr, PipeStdErr);
        if (!Execution.ProcessHandle.IsValid())
        {
            CloseExecutionPipes(Execution);
            FailNodeExecution(JobId, TEXT("Failed to launch FFmpeg decode process."));
            return;
        }

        ActiveExecutions.Add(MoveTemp(Execution));
        UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Running, 1.f, TEXT("Decoding Video"), TEXT("Launching FFmpeg decode"), FString(), OutputPath);
        return;
    }

    if (Node->Operation == EAIMediaMediaIOOperation::SnapshotFrame)
    {
        if (InputValue.FilePaths.IsEmpty())
        {
            FailNodeExecution(JobId, TEXT("Snapshot Frame node requires an input video file."));
            return;
        }

        const FString SourceVideo = InputValue.FilePaths[0];
        const FString OutputFileName = GetOrDefaultOutputName(Node, TEXT("snapshot"), TEXT(".png"));
        OutputPath = BaseOutputDirectory / OutputFileName;
        DeleteFileWithRetries(OutputPath);

        const FString ProgressFilePath = ProgressDirectory / FString::Printf(TEXT("ffmpeg_snapshot_%s.progress"), *JobId.ToString(EGuidFormats::Digits));
        Arguments = BuildFFmpegSnapshotArguments(SourceVideo, Node->SnapshotFrameIndex, ProgressFilePath, OutputPath);

        OutputValue.DataType = EAIMediaDataType::Image;
        OutputValue.FilePaths = { OutputPath };
        OutputValue.Metadata.Add(TEXT("source_frame_index"), LexToString(FMath::Max(0, Node->SnapshotFrameIndex)));
        OutputValue.Metadata.Add(TEXT("source_path"), SourceVideo);
        ExpectedWork = 1.f;

        FAIMediaActiveExecution Execution;
        Execution.RunId = RunId;
        Execution.JobId = JobId;
        Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
        Execution.Node = Node;
        Execution.Kind = EAIMediaExecutionKind::ExternalProcess;
        Execution.StartedSeconds = FPlatformTime::Seconds();
        Execution.InputValue = InputValue;
        Execution.OutputValue = OutputValue;
        Execution.OutputPath = OutputPath;
        Execution.ProgressFilePath = ProgressFilePath;
        Execution.ExpectedTotalWork = ExpectedWork;
        Execution.WorkingDirectory = BaseOutputDirectory;
        void* PipeStdOut = nullptr;
        void* PipeStdErr = nullptr;

        const bool bLaunchDetached =
#if PLATFORM_MAC
            true;
#else
            false;
#endif
        Execution.ProcessHandle = FPlatformProcess::CreateProc(*FFmpegExecutable, *Arguments, bLaunchDetached, true, true, nullptr, 0, *BaseOutputDirectory, PipeStdOut, nullptr, PipeStdErr);
        if (!Execution.ProcessHandle.IsValid())
        {
            CloseExecutionPipes(Execution);
            FailNodeExecution(JobId, TEXT("Failed to launch FFmpeg snapshot process."));
            return;
        }

        ActiveExecutions.Add(MoveTemp(Execution));
        UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Running, 1.f, TEXT("Snapshot Frame"), TEXT("Launching FFmpeg snapshot"), FString(), OutputPath);
        return;
    }
}

void UAIMediaEditorSubsystem::UpdateActiveExecutions(float DeltaTime)
{
    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const double NowSeconds = FPlatformTime::Seconds();
    struct FExecutionCompletion
    {
        FGuid JobId;
        bool bSucceeded = false;
        FAIMediaExecutionValue OutputValue;
        FString ErrorMessage;
        FString OutputPath;
    };
    TArray<FExecutionCompletion> Completions;

    for (FAIMediaActiveExecution& Execution : ActiveExecutions)
    {
        if (!Execution.Node.IsValid())
        {
            continue;
        }

        if (Execution.Kind == EAIMediaExecutionKind::Render)
        {
            if (Execution.Executor && Execution.Executor->IsRendering())
            {
                const float Progress = FMath::Clamp(Execution.Executor->GetStatusProgress() * 100.f, 0.f, 99.f);
                UpdateNodeProgress(Execution.JobId, EAIMediaNodeExecutionStatus::Running, Progress, TEXT("Rendering"), Execution.Executor->GetStatusMessage(), Execution.ErrorMessage, Execution.OutputPath);
            }
            else if (Execution.bCompleted)
            {
                Execution.OutputValue.FilePaths = CollectOutputFiles(Execution.OutputPath);
                Execution.OutputValue.DataType = Cast<UAIMediaRenderSequenceNode>(Execution.Node.Get()) ? EAIMediaDataType::FrameSequence : EAIMediaDataType::Image;
                if (Cast<UAIMediaRenderSequenceNode>(Execution.Node.Get()))
                {
                    if (const UAIMediaRenderNodeBase* RenderNode = Cast<UAIMediaRenderNodeBase>(Execution.Node.Get()))
                    {
                        const double SequenceFrameRate = QueryRenderSequenceFrameRate(RenderNode);
                        if (SequenceFrameRate > 0.0)
                        {
                            Execution.OutputValue.Metadata.Add(TEXT("frame_rate"), FormatMetadataDouble(SequenceFrameRate));
                        }
                    }
                    Execution.OutputValue.Metadata.Add(TEXT("frame_count"), LexToString(Execution.OutputValue.FilePaths.Num()));
                }
                if (!Execution.bSucceeded && Execution.ErrorMessage.IsEmpty())
                {
                    Execution.ErrorMessage = TEXT("Movie Render Queue execution failed.");
                }
                Completions.Add({Execution.JobId, Execution.bSucceeded, Execution.OutputValue, Execution.ErrorMessage, Execution.OutputPath});
            }
        }
        else if (Execution.Kind == EAIMediaExecutionKind::ComfyFetch)
        {
            if (Execution.HttpRequest.IsValid())
            {
                continue;
            }

            if ((NowSeconds - Execution.LastPollSeconds) < Settings->PollingIntervalSeconds)
            {
                const float Progress = FMath::Min(90.f, 5.f + static_cast<float>((NowSeconds - Execution.StartedSeconds) * 8.0));
                UpdateNodeProgress(Execution.JobId, EAIMediaNodeExecutionStatus::Running, Progress, TEXT("Polling"), TEXT("Polling ComfyUI history"), FString(), Execution.OutputPath);
                continue;
            }

            Execution.LastPollSeconds = NowSeconds;
            const FString BaseUrl = GetNormalizedComfyBaseUrl(Settings);
            const FString PromptId = Execution.InputValue.Metadata.FindRef(TEXT("prompt_id"));

            TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
            Request->SetURL(FString::Printf(TEXT("%s/history/%s"), *BaseUrl, *PromptId));
            Request->SetVerb(TEXT("GET"));

            Execution.HttpRequest = Request;
            Request->OnProcessRequestComplete().BindLambda([this, PromptId](FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bConnectedSuccessfully)
            {
                FAIMediaActiveExecution* Active = ActiveExecutions.FindByPredicate([&PromptId](const FAIMediaActiveExecution& Candidate)
                {
                    return Candidate.InputValue.Metadata.FindRef(TEXT("prompt_id")) == PromptId && Candidate.Kind == EAIMediaExecutionKind::ComfyFetch;
                });

                if (!Active)
                {
                    return;
                }

                Active->HttpRequest.Reset();

                if (!bConnectedSuccessfully || !ResponsePtr.IsValid())
                {
                    Active->ErrorMessage = TEXT("Failed to query ComfyUI history.");
                    return;
                }

                TSharedPtr<FJsonObject> HistoryJson = ParseJsonObject(ResponsePtr->GetContentAsString());
                if (!HistoryJson.IsValid() || !HistoryJson->HasField(PromptId))
                {
                    return;
                }

                const TSharedPtr<FJsonObject> PromptResult = HistoryJson->GetObjectField(PromptId);
                if (!PromptResult.IsValid())
                {
                    return;
                }

                if (const FString HistoryError = ExtractComfyHistoryError(PromptResult); !HistoryError.IsEmpty())
                {
                    Active->ErrorMessage = HistoryError;
                    Active->bSucceeded = false;
                    Active->bCompleted = true;
                    return;
                }

                if (!PromptResult->HasField(TEXT("outputs")))
                {
                    return;
                }

                Active->OutputValue.DataType = EAIMediaDataType::Any;
                const FString LocalComfyOutput = GetDefault<UAIMediaEditorSettings>()->ComfyOutputDirectory.Path.IsEmpty()
                    ? FString()
                    : ResolveProjectRelativeDirectory(GetDefault<UAIMediaEditorSettings>()->ComfyOutputDirectory);
                const FString LocalComfyInput = GetDefault<UAIMediaEditorSettings>()->ComfyInputDirectory.Path.IsEmpty()
                    ? FString()
                    : ResolveProjectRelativeDirectory(GetDefault<UAIMediaEditorSettings>()->ComfyInputDirectory);
                const UAIMediaComfyNode* ActiveComfyNode = Cast<UAIMediaComfyNode>(Active->Node.Get());
                TArray<FString> VideoResultPaths;
                TArray<FString> ImageResultPaths;

                const TSharedPtr<FJsonObject> OutputsObject = PromptResult->GetObjectField(TEXT("outputs"));
                for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : OutputsObject->Values)
                {
                    const TSharedPtr<FJsonObject> NodeOutput = Pair.Value.IsValid() ? Pair.Value->AsObject() : nullptr;
                    if (!NodeOutput.IsValid())
                    {
                        continue;
                    }

                    if (NodeOutput->HasTypedField<EJson::Array>(TEXT("images")))
                    {
                        for (const TSharedPtr<FJsonValue>& ImageValue : NodeOutput->GetArrayField(TEXT("images")))
                        {
                            if (const TSharedPtr<FJsonObject> ImageObject = ImageValue->AsObject())
                            {
                                const FString Filename = ImageObject->GetStringField(TEXT("filename"));
                                const FString Subfolder = ImageObject->GetStringField(TEXT("subfolder"));
                                const FString FolderType = ImageObject->HasField(TEXT("type"))
                                    ? ImageObject->GetStringField(TEXT("type"))
                                    : TEXT("output");
                                if (!DoesComfyResultMatchRequestedSubfolder(ActiveComfyNode, Subfolder, FolderType))
                                {
                                    continue;
                                }

                                const FString LocalPath = ResolveComfyResultLocalPath(LocalComfyOutput, LocalComfyInput, FolderType, Subfolder, Filename);
                                if (LocalPath.IsEmpty())
                                {
                                    continue;
                                }

                                if (HasVideoFileExtension(LocalPath))
                                {
                                    VideoResultPaths.Add(LocalPath);
                                }
                                else
                                {
                                    ImageResultPaths.Add(LocalPath);
                                }
                            }
                        }
                    }
                }

                if (VideoResultPaths.Num() > 0)
                {
                    Active->OutputValue.FilePaths = MoveTemp(VideoResultPaths);
                    Active->OutputValue.DataType = EAIMediaDataType::Video;
                    const FString PosterFramePath = Active->InputValue.Metadata.FindRef(TEXT("poster_frame_path"));
                    if (!PosterFramePath.IsEmpty())
                    {
                        Active->OutputValue.Metadata.FindOrAdd(TEXT("poster_frame_path")) = PosterFramePath;
                    }
                }
                else if (ImageResultPaths.Num() > 0)
                {
                    Active->OutputValue.FilePaths = MoveTemp(ImageResultPaths);
                    Active->OutputValue.DataType = Active->OutputValue.FilePaths.Num() > 1 ? EAIMediaDataType::FrameSequence : EAIMediaDataType::Image;
                }

                if (Active->OutputValue.FilePaths.IsEmpty())
                {
                    Active->ErrorMessage = TEXT("ComfyUI returned no matching local output files. Check Result Subfolder and Comfy input/output directories in project settings.");
                    Active->bSucceeded = false;
                }
                else
                {
                    Active->bSucceeded = true;
                    Active->OutputPath = FPaths::GetPath(Active->OutputValue.FilePaths[0]);
                }

                Active->bCompleted = true;
            });

            Request->ProcessRequest();
        }
        else if (Execution.Kind == EAIMediaExecutionKind::ImageGeneration)
        {
            if (Execution.HttpRequest.IsValid())
            {
                const UAIMediaImageGenerationNode* ImageGenerationNode = Cast<UAIMediaImageGenerationNode>(Execution.Node.Get());
                const bool bImageToImage = ImageGenerationNode && ImageGenerationNode->Operation == EAIMediaImageGenerationOperation::ImageToImage;
                const float StartProgress = FMath::Max(
                    Execution.AttemptStartProgressPercent,
                    bImageToImage ? 15.f : 10.f);
                const double ElapsedAttemptSeconds = FMath::Max(0.0, NowSeconds - Execution.AttemptStartedSeconds);
                const float AnimatedProgress = FMath::Clamp(
                    StartProgress + static_cast<float>(ElapsedAttemptSeconds * 6.0),
                    StartProgress,
                    92.f);
                const bool bShouldReportProgress =
                    Execution.LastReportedProgressPercent < 0.f
                    || FMath::Abs(AnimatedProgress - Execution.LastReportedProgressPercent) >= 1.0f
                    || (NowSeconds - Execution.LastProgressUpdateSeconds) >= 0.25;

                if (bShouldReportProgress)
                {
                    Execution.LastReportedProgressPercent = AnimatedProgress;
                    Execution.LastProgressUpdateSeconds = NowSeconds;

                    const FString Stage = Execution.CurrentAttempt > 1
                        ? TEXT("Retrying")
                        : (bImageToImage ? TEXT("Uploading") : TEXT("Submitting"));
                    const FString StatusText = Execution.CurrentAttempt > 1
                        ? FString::Printf(
                            TEXT("%s (attempt %d/%d)"),
                            bImageToImage ? TEXT("Retrying image edit request") : TEXT("Retrying text to image request"),
                            Execution.CurrentAttempt,
                            Execution.MaxAttempts)
                        : FString::Printf(
                            TEXT("%s (attempt %d/%d)"),
                            bImageToImage
                                ? *FString::Printf(TEXT("Uploading %d reference image%s"),
                                    Execution.InputValue.FilePaths.Num(),
                                    Execution.InputValue.FilePaths.Num() == 1 ? TEXT("") : TEXT("s"))
                                : TEXT("Submitting text to image request"),
                            Execution.CurrentAttempt,
                            Execution.MaxAttempts);

                    UpdateNodeProgress(
                        Execution.JobId,
                        EAIMediaNodeExecutionStatus::Running,
                        AnimatedProgress,
                        Stage,
                        StatusText,
                        FString(),
                        Execution.OutputPath);
                }

                continue;
            }

            if (Execution.bCompleted)
            {
                Completions.Add({Execution.JobId, Execution.bSucceeded, Execution.OutputValue, Execution.ErrorMessage, Execution.OutputPath});
            }
        }
        else if (Execution.Kind == EAIMediaExecutionKind::ExternalProcess)
        {
            if (Execution.ProcessHandle.IsValid())
            {
                if ((NowSeconds - Execution.LastPollSeconds) < 0.25)
                {
                    continue;
                }

                Execution.LastPollSeconds = NowSeconds;

                int32 ReturnCode = 0;
                if (!FPlatformProcess::GetProcReturnCode(Execution.ProcessHandle, &ReturnCode))
                {
                    const float Progress = ParseFFmpegProgressPercent(Execution.ProgressFilePath, Execution.ExpectedTotalWork);
                    const float ReportedProgress = Progress > 0.f ? Progress : FMath::Min(95.f, static_cast<float>((NowSeconds - Execution.StartedSeconds) * 5.0));
                    const bool bShouldReportProgress =
                        Execution.LastReportedProgressPercent < 0.f
                        || FMath::Abs(ReportedProgress - Execution.LastReportedProgressPercent) >= 1.0f
                        || (NowSeconds - Execution.LastProgressUpdateSeconds) >= 0.25;

                    if (bShouldReportProgress)
                    {
                        Execution.LastReportedProgressPercent = ReportedProgress;
                        Execution.LastProgressUpdateSeconds = NowSeconds;

                        UpdateNodeProgress(
                            Execution.JobId,
                            EAIMediaNodeExecutionStatus::Running,
                            ReportedProgress,
                            Cast<UAIMediaMediaIONode>(Execution.Node.Get()) && Cast<UAIMediaMediaIONode>(Execution.Node.Get())->Operation == EAIMediaMediaIOOperation::EncodeVideo
                                ? TEXT("Encoding Video")
                                : (Cast<UAIMediaMediaIONode>(Execution.Node.Get()) && Cast<UAIMediaMediaIONode>(Execution.Node.Get())->Operation == EAIMediaMediaIOOperation::SnapshotFrame ? TEXT("Snapshot Frame") : TEXT("Decoding Video")),
                            TEXT("FFmpeg processing media"),
                            FString(),
                            Execution.OutputPath);
                    }
                }
                else
                {
                    FString ProcessOutput;
                    if (Execution.ReadPipe)
                    {
                        ProcessOutput = FPlatformProcess::ReadPipe(Execution.ReadPipe);
                    }

                    if (Execution.ProcessHandle.IsValid())
                    {
                        FProcHandle ProcessHandle = Execution.ProcessHandle;
                        FPlatformProcess::CloseProc(ProcessHandle);
                        Execution.ProcessHandle.Reset();
                    }
                    CloseExecutionPipes(Execution);

                    Execution.bCompleted = true;
                    Execution.bSucceeded = (ReturnCode == 0);
                    if (Execution.bSucceeded)
                    {
                        const UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Execution.Node.Get());
                        if (MediaNode && MediaNode->Operation == EAIMediaMediaIOOperation::EncodeVideo)
                        {
                            const FString EncodedVideoPath = Execution.OutputValue.FilePaths.Num() > 0
                                ? Execution.OutputValue.FilePaths[0]
                                : Execution.OutputPath;
                            if (EncodedVideoPath.IsEmpty() || !FPaths::FileExists(EncodedVideoPath))
                            {
                                Execution.bSucceeded = false;
                                Execution.ErrorMessage = TEXT("FFmpeg encode completed without producing the expected video file.");
                            }
                        }
                        else if (MediaNode && MediaNode->Operation == EAIMediaMediaIOOperation::DecodeVideo)
                        {
                            Execution.OutputValue.FilePaths = CollectOutputFiles(Execution.OutputPath);
                            Execution.OutputValue.DataType = EAIMediaDataType::FrameSequence;
                            if (Execution.OutputValue.FilePaths.IsEmpty())
                            {
                                Execution.bSucceeded = false;
                                Execution.ErrorMessage = TEXT("FFmpeg decode completed without producing any frames.");
                            }
                            else
                            {
                                Execution.OutputValue.Metadata.Add(TEXT("frame_count"), LexToString(Execution.OutputValue.FilePaths.Num()));
                            }
                        }
                        else if (MediaNode && MediaNode->Operation == EAIMediaMediaIOOperation::SnapshotFrame)
                        {
                            const FString SnapshotPath = Execution.OutputValue.FilePaths.Num() > 0
                                ? Execution.OutputValue.FilePaths[0]
                                : Execution.OutputPath;
                            if (SnapshotPath.IsEmpty() || !FPaths::FileExists(SnapshotPath))
                            {
                                Execution.bSucceeded = false;
                                Execution.ErrorMessage = TEXT("FFmpeg snapshot completed without producing the expected image file.");
                            }
                        }
                    }

                    if (!Execution.bSucceeded && Execution.ErrorMessage.IsEmpty())
                    {
                        Execution.ErrorMessage = ProcessOutput.IsEmpty() ? TEXT("FFmpeg process failed.") : ProcessOutput;
                    }
                }
            }
        }
    }

    for (const FAIMediaActiveExecution& Execution : ActiveExecutions)
    {
        if (Execution.bCompleted)
        {
            Completions.Add({Execution.JobId, Execution.bSucceeded, Execution.OutputValue, Execution.ErrorMessage, Execution.OutputPath});
        }
    }

    Completions = Completions.FilterByPredicate([](const FExecutionCompletion& Completion)
    {
        return Completion.JobId.IsValid();
    });

    TSet<FGuid> SeenCompletions;
    for (const FExecutionCompletion& Completion : Completions)
    {
        if (SeenCompletions.Contains(Completion.JobId))
        {
            continue;
        }
        SeenCompletions.Add(Completion.JobId);

        if (Completion.bSucceeded)
        {
            UE_LOG(LogTemp, Warning, TEXT("[AIMedia][UpdateActiveExecutions] Completion job=%s path=%s dataType=%s"),
                *Completion.JobId.ToString(EGuidFormats::Digits),
                *Completion.OutputPath,
                *DescribeDataType(Completion.OutputValue.DataType));
            CompleteNodeExecution(Completion.JobId, true, Completion.OutputValue, FString(), Completion.OutputPath);
            RequestPreviewFileResume(Completion.OutputPath);
        }
        else
        {
            UE_LOG(LogTemp, Warning, TEXT("[AIMedia][UpdateActiveExecutions] Failure job=%s error=%s"),
                *Completion.JobId.ToString(EGuidFormats::Digits),
                Completion.ErrorMessage.IsEmpty() ? TEXT("Execution failed.") : *Completion.ErrorMessage);
            FailNodeExecution(Completion.JobId, Completion.ErrorMessage.IsEmpty() ? TEXT("Execution failed.") : Completion.ErrorMessage);
            RequestPreviewFileResume(Completion.OutputPath);
        }
    }
}
