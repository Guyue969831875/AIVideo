#include "AIMediaPreviewResolver.h"

#include "AIMediaGraphNode.h"
#include "AIMediaImageGenerationNode.h"
#include "AIMediaMediaIONode.h"
#include "AIMediaUtilityNode.h"
#include "AIMediaWorkflowAsset.h"
#include "EdGraph/EdGraphPin.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"

namespace
{
    int32 GetRequestedImageGenerationOutputIndex(const UAIMediaGraphNode* Node, const FName& OutputPinName)
    {
        const UAIMediaImageGenerationNode* ImageGenerationNode = Cast<UAIMediaImageGenerationNode>(Node);
        if (!ImageGenerationNode)
        {
            return INDEX_NONE;
        }

        const int32 OutputCount = FMath::Clamp(ImageGenerationNode->ImageCount, 1, 4);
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

    void ApplyImageGenerationPreviewSelection(const UAIMediaGraphNode* Node, const FName& OutputPinName, FAIMediaResolvedPreviewData& InOutData)
    {
        const int32 RequestedImageIndex = GetRequestedImageGenerationOutputIndex(Node, OutputPinName);
        if (RequestedImageIndex == INDEX_NONE || !InOutData.SequenceFiles.IsValidIndex(RequestedImageIndex))
        {
            return;
        }

        const FString SelectedImagePath = InOutData.SequenceFiles[RequestedImageIndex];
        InOutData.Kind = EAIMediaPreviewMediaKind::Image;
        InOutData.SequenceFiles = { SelectedImagePath };
        InOutData.FrameIndex = 0;
        InOutData.FilePath = SelectedImagePath;
        InOutData.OutputPath = SelectedImagePath;
    }

    void NormalizeImageGenerationGalleryPreview(const UAIMediaGraphNode* Node, FAIMediaResolvedPreviewData& InOutData)
    {
        if (!Cast<UAIMediaImageGenerationNode>(Node) || InOutData.SequenceFiles.Num() <= 1)
        {
            return;
        }

        InOutData.Kind = EAIMediaPreviewMediaKind::Image;
        if (InOutData.FilePath.IsEmpty())
        {
            InOutData.FilePath = InOutData.SequenceFiles[0];
        }
        if (InOutData.OutputPath.IsEmpty())
        {
            InOutData.OutputPath = InOutData.FilePath;
        }
    }

    void ResetPrimaryPreview(FAIMediaNodeProgressInfo& InOutProgress)
    {
        InOutProgress.PreviewFilePath.Reset();
        InOutProgress.PreviewKind = EAIMediaPreviewMediaKind::None;
        InOutProgress.PreviewSequenceFiles.Reset();
        InOutProgress.PreviewFrameIndex = 0;
        InOutProgress.PreviewPosterFilePath.Reset();
    }

    void ResetSecondaryPreview(FAIMediaNodeProgressInfo& InOutProgress)
    {
        InOutProgress.SecondaryPreviewFilePath.Reset();
        InOutProgress.SecondaryPreviewKind = EAIMediaPreviewMediaKind::None;
        InOutProgress.SecondaryPreviewSequenceFiles.Reset();
        InOutProgress.SecondaryPreviewFrameIndex = 0;
    }

    bool IsImagePath(const FString& FilePath)
    {
        const FString Extension = FPaths::GetExtension(FilePath, false).ToLower();
        return Extension == TEXT("png")
            || Extension == TEXT("jpg")
            || Extension == TEXT("jpeg")
            || Extension == TEXT("bmp")
            || Extension == TEXT("exr");
    }

    bool IsVideoPath(const FString& FilePath)
    {
        const FString Extension = FPaths::GetExtension(FilePath, false).ToLower();
        return Extension == TEXT("mp4")
            || Extension == TEXT("mov")
            || Extension == TEXT("avi")
            || Extension == TEXT("mkv")
            || Extension == TEXT("wmv");
    }

    bool HasExistingMediaFile(const FString& FilePath)
    {
        return !FilePath.IsEmpty() && IFileManager::Get().FileExists(*FilePath);
    }

    bool HasExistingSequenceFile(const TArray<FString>& SequenceFiles)
    {
        for (const FString& FilePath : SequenceFiles)
        {
            if (HasExistingMediaFile(FilePath))
            {
                return true;
            }
        }

        return false;
    }

    void FinalizeResolvedData(FAIMediaResolvedPreviewData& InOutData)
    {
        if (InOutData.Kind == EAIMediaPreviewMediaKind::FrameSequence)
        {
            if (!InOutData.SequenceFiles.IsEmpty())
            {
                const int32 ClampedFrameIndex = FMath::Clamp(InOutData.FrameIndex, 0, InOutData.SequenceFiles.Num() - 1);
                InOutData.FrameIndex = ClampedFrameIndex;
                InOutData.FilePath = InOutData.SequenceFiles[ClampedFrameIndex];
            }
        }
        else if (InOutData.Kind == EAIMediaPreviewMediaKind::Image)
        {
            if (InOutData.SequenceFiles.Num() > 1)
            {
                const int32 ClampedFrameIndex = FMath::Clamp(InOutData.FrameIndex, 0, InOutData.SequenceFiles.Num() - 1);
                InOutData.FrameIndex = ClampedFrameIndex;
                InOutData.FilePath = InOutData.SequenceFiles[ClampedFrameIndex];
            }
        }
        else if (InOutData.Kind == EAIMediaPreviewMediaKind::None)
        {
            if (InOutData.SequenceFiles.Num() > 1)
            {
                InOutData.Kind = EAIMediaPreviewMediaKind::FrameSequence;
                const int32 ClampedFrameIndex = FMath::Clamp(InOutData.FrameIndex, 0, InOutData.SequenceFiles.Num() - 1);
                InOutData.FrameIndex = ClampedFrameIndex;
                InOutData.FilePath = InOutData.SequenceFiles[ClampedFrameIndex];
            }
            else if (!InOutData.FilePath.IsEmpty())
            {
                InOutData.Kind = IsVideoPath(InOutData.FilePath)
                    ? EAIMediaPreviewMediaKind::Video
                    : (IsImagePath(InOutData.FilePath) ? EAIMediaPreviewMediaKind::Image : EAIMediaPreviewMediaKind::None);
            }
        }

        if (InOutData.Kind != EAIMediaPreviewMediaKind::FrameSequence
            && !(InOutData.Kind == EAIMediaPreviewMediaKind::Image && InOutData.SequenceFiles.Num() > 1))
        {
            InOutData.SequenceFiles.Reset();
            InOutData.FrameIndex = 0;
        }

        if (InOutData.OutputPath.IsEmpty())
        {
            InOutData.OutputPath = InOutData.FilePath;
        }
        if (InOutData.Kind == EAIMediaPreviewMediaKind::Video && InOutData.PosterFilePath.IsEmpty())
        {
            InOutData.PosterFilePath = InOutData.FilePath;
        }
    }

    bool ApplyViewStateSelection(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, FAIMediaResolvedPreviewData& InOutData)
    {
        if (!WorkflowAsset || !Node)
        {
            return false;
        }

        const bool bHasSelectableImageGallery =
            InOutData.Kind == EAIMediaPreviewMediaKind::Image
            && InOutData.SequenceFiles.Num() > 1;
        if ((InOutData.Kind == EAIMediaPreviewMediaKind::FrameSequence || bHasSelectableImageGallery)
            && !InOutData.SequenceFiles.IsEmpty())
        {
            if (const FAIMediaNodeViewState* ViewState = WorkflowAsset->FindNodeViewState(Node->NodeGuid))
            {
                InOutData.FrameIndex = ViewState->SelectedFrameIndex;
                InOutData.UpdatedAt = FMath::Max(InOutData.UpdatedAt, ViewState->UpdatedAt);
            }
        }

        FinalizeResolvedData(InOutData);
        return InOutData.HasAnyData();
    }

    bool DoesResolvedPreviewDataExist(const FAIMediaResolvedPreviewData& Data)
    {
        if (Data.Kind == EAIMediaPreviewMediaKind::FrameSequence)
        {
            return HasExistingSequenceFile(Data.SequenceFiles);
        }

        if (HasExistingMediaFile(Data.FilePath))
        {
            return true;
        }

        if (!Data.SequenceFiles.IsEmpty())
        {
            return HasExistingSequenceFile(Data.SequenceFiles);
        }

        return false;
    }

    bool HasPersistedJobHistoryForNode(const UAIMediaWorkflowAsset* WorkflowAsset, const FGuid& NodeId)
    {
        if (!WorkflowAsset || !NodeId.IsValid())
        {
            return false;
        }

        return WorkflowAsset->JobHistory.ContainsByPredicate([&NodeId](const FAIMediaJob& Job)
        {
            return Job.NodeId == NodeId;
        });
    }

    bool BuildResolvedDataFromSnapshot(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, const FName& OutputPinName, FAIMediaResolvedPreviewData& OutData)
    {
        if (!WorkflowAsset || !Node)
        {
            return false;
        }

        if (const FAIMediaNodeOutputSnapshot* Snapshot = WorkflowAsset->FindNodeOutputSnapshot(Node->NodeGuid))
        {
            if (!Snapshot->bOutputReady)
            {
                return false;
            }

            OutData.Kind = Snapshot->PreviewKind;
            OutData.FilePath = Snapshot->PreviewPath;
            OutData.PosterFilePath = Snapshot->PosterPath;
            OutData.OutputPath = Snapshot->PrimaryPath;
            OutData.SequenceFiles = Snapshot->ResolvedFiles;
            OutData.UpdatedAt = Snapshot->UpdatedAt;
            OutData.FrameIndex = 0;
            ApplyImageGenerationPreviewSelection(Node, OutputPinName, OutData);
            NormalizeImageGenerationGalleryPreview(Node, OutData);
            return ApplyViewStateSelection(WorkflowAsset, Node, OutData);
        }

        return false;
    }

    bool BuildResolvedDataFromLegacyProgress(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, const FName& OutputPinName, FAIMediaResolvedPreviewData& OutData)
    {
        if (!WorkflowAsset || !Node)
        {
            return false;
        }

        if (HasPersistedJobHistoryForNode(WorkflowAsset, Node->NodeGuid))
        {
            return false;
        }

        if (Node->ProgressInfo.Status != EAIMediaNodeExecutionStatus::Succeeded)
        {
            return false;
        }

        OutData.Kind = Node->ProgressInfo.PreviewKind;
        OutData.FilePath = Node->ProgressInfo.PreviewFilePath;
        OutData.PosterFilePath = Node->ProgressInfo.PreviewPosterFilePath;
        OutData.OutputPath = Node->ProgressInfo.OutputPath;
        OutData.SequenceFiles = Node->ProgressInfo.PreviewSequenceFiles;
        OutData.UpdatedAt = Node->ProgressInfo.UpdatedAt;
        OutData.FrameIndex = Node->ProgressInfo.PreviewFrameIndex;
        ApplyImageGenerationPreviewSelection(Node, OutputPinName, OutData);
        NormalizeImageGenerationGalleryPreview(Node, OutData);
        return ApplyViewStateSelection(WorkflowAsset, Node, OutData)
            && DoesResolvedPreviewDataExist(OutData);
    }

    bool ResolveNodePreviewDataInternal(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, const FName& OutputPinName, FAIMediaResolvedPreviewData& OutData, TSet<FGuid>& VisitedNodeIds);

    bool ResolveInputPreviewDataInternal(const UAIMediaWorkflowAsset* WorkflowAsset, const UEdGraphPin* InputPin, FAIMediaResolvedPreviewData& OutData, TSet<FGuid>& VisitedNodeIds)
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

            if (ResolveNodePreviewDataInternal(WorkflowAsset, SourceNode, LinkedPin->PinName, OutData, VisitedNodeIds))
            {
                return true;
            }
        }

        return false;
    }

    bool ResolveNamedInputPreviewData(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, const FName& InputPinName, FAIMediaResolvedPreviewData& OutData, TSet<FGuid>& VisitedNodeIds)
    {
        if (!WorkflowAsset || !Node)
        {
            return false;
        }

        for (const UEdGraphPin* Pin : Node->Pins)
        {
            if (!Pin || Pin->Direction != EGPD_Input || Pin->PinName != InputPinName)
            {
                continue;
            }

            if (!ResolveInputPreviewDataInternal(WorkflowAsset, Pin, OutData, VisitedNodeIds))
            {
                return false;
            }

            return ApplyViewStateSelection(WorkflowAsset, Node, OutData);
        }

        return false;
    }

    bool ResolveFallbackImportPreviewData(const UAIMediaGraphNode* Node, FAIMediaResolvedPreviewData& OutData)
    {
        const UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node);
        if (!MediaNode)
        {
            return false;
        }

        switch (MediaNode->Operation)
        {
        case EAIMediaMediaIOOperation::ImportImage:
        case EAIMediaMediaIOOperation::ImportVideo:
            if (!MediaNode->SourceFile.FilePath.IsEmpty())
            {
                OutData.FilePath = MediaNode->SourceFile.FilePath;
                OutData.OutputPath = MediaNode->SourceFile.FilePath;
                OutData.Kind = IsVideoPath(MediaNode->SourceFile.FilePath) ? EAIMediaPreviewMediaKind::Video : EAIMediaPreviewMediaKind::Image;
                FinalizeResolvedData(OutData);
                return true;
            }
            break;
        case EAIMediaMediaIOOperation::ImportSequence:
        {
            TArray<FString> SequenceFiles;
            IFileManager::Get().FindFilesRecursive(SequenceFiles, *MediaNode->SourceDirectory.Path, *MediaNode->SequenceWildcard, true, false);
            SequenceFiles.Sort();
            if (!SequenceFiles.IsEmpty())
            {
                OutData.Kind = EAIMediaPreviewMediaKind::FrameSequence;
                OutData.SequenceFiles = SequenceFiles;
                OutData.OutputPath = MediaNode->SourceDirectory.Path;
                FinalizeResolvedData(OutData);
                return true;
            }
            break;
        }
        default:
            break;
        }

        return false;
    }

    bool ResolveNodePreviewDataInternal(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, const FName& OutputPinName, FAIMediaResolvedPreviewData& OutData, TSet<FGuid>& VisitedNodeIds)
    {
        if (!WorkflowAsset || !Node || VisitedNodeIds.Contains(Node->NodeGuid))
        {
            return false;
        }

        VisitedNodeIds.Add(Node->NodeGuid);

        if (!Node->IsRealtimeNode())
        {
            if (BuildResolvedDataFromSnapshot(WorkflowAsset, Node, OutputPinName, OutData))
            {
                return true;
            }
            if (BuildResolvedDataFromLegacyProgress(WorkflowAsset, Node, OutputPinName, OutData))
            {
                return true;
            }
            return ResolveFallbackImportPreviewData(Node, OutData);
        }

        if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
        {
            if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
            {
                return ResolveNamedInputPreviewData(WorkflowAsset, Node, OutputPinName == TEXT("B") ? TEXT("B") : TEXT("A"), OutData, VisitedNodeIds);
            }

            if (UtilityNode->Operation == EAIMediaUtilityOperation::Preview
                || UtilityNode->Operation == EAIMediaUtilityOperation::PathMetadata)
            {
                return ResolveNamedInputPreviewData(WorkflowAsset, Node, TEXT("Source"), OutData, VisitedNodeIds);
            }
        }

        if (const UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node))
        {
            if (MediaNode->Operation == EAIMediaMediaIOOperation::PreviewMedia)
            {
                return ResolveNamedInputPreviewData(WorkflowAsset, Node, TEXT("Source"), OutData, VisitedNodeIds);
            }
        }

        for (const UEdGraphPin* Pin : Node->Pins)
        {
            if (!Pin || Pin->Direction != EGPD_Input)
            {
                continue;
            }

            if (ResolveInputPreviewDataInternal(WorkflowAsset, Pin, OutData, VisitedNodeIds))
            {
                return ApplyViewStateSelection(WorkflowAsset, Node, OutData);
            }
        }

        return false;
    }
}

bool AIMediaPreviewResolver::ResolveDisplayPreviewData(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, FAIMediaResolvedPreviewData& OutData)
{
    TSet<FGuid> VisitedNodeIds;
    return ResolveNodePreviewDataInternal(WorkflowAsset, Node, NAME_None, OutData, VisitedNodeIds);
}

bool AIMediaPreviewResolver::ResolveComparePreviewData(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaUtilityNode* Node, bool bLeftSide, FAIMediaResolvedPreviewData& OutData)
{
    TSet<FGuid> VisitedNodeIds;
    return ResolveNodePreviewDataInternal(WorkflowAsset, Node, bLeftSide ? TEXT("A") : TEXT("B"), OutData, VisitedNodeIds);
}

void AIMediaPreviewResolver::ApplyResolvedPreviewToProgress(const FAIMediaResolvedPreviewData& ResolvedData, FAIMediaNodeProgressInfo& OutProgress)
{
    if (!ResolvedData.HasAnyData())
    {
        return;
    }

    OutProgress.Status = EAIMediaNodeExecutionStatus::Succeeded;
    OutProgress.ProgressPercent = 100.f;
    OutProgress.CurrentStage = TEXT("Completed");
    OutProgress.StatusText = TEXT("Completed");
    OutProgress.OutputPath = ResolvedData.OutputPath;
    OutProgress.PreviewKind = ResolvedData.Kind;
    OutProgress.PreviewFilePath = ResolvedData.FilePath;
    OutProgress.PreviewPosterFilePath = ResolvedData.PosterFilePath;
    OutProgress.PreviewSequenceFiles = ResolvedData.SequenceFiles;
    OutProgress.PreviewFrameIndex = ResolvedData.FrameIndex;
    OutProgress.UpdatedAt = ResolvedData.UpdatedAt;
}

bool AIMediaPreviewResolver::ApplyResolvedRealtimePreviewToProgress(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, FAIMediaNodeProgressInfo& InOutProgress)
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
            const bool bHasLeftData = ResolveComparePreviewData(WorkflowAsset, UtilityNode, true, LeftData);
            const bool bHasRightData = ResolveComparePreviewData(WorkflowAsset, UtilityNode, false, RightData);
            if (!bHasLeftData && !bHasRightData)
            {
                return false;
            }

            ResetPrimaryPreview(InOutProgress);
            ResetSecondaryPreview(InOutProgress);

            if (bHasLeftData)
            {
                ApplyResolvedPreviewToProgress(LeftData, InOutProgress);
            }

            if (bHasRightData)
            {
                InOutProgress.Status = EAIMediaNodeExecutionStatus::Succeeded;
                InOutProgress.ProgressPercent = 100.f;
                InOutProgress.CurrentStage = TEXT("Completed");
                InOutProgress.StatusText = TEXT("Completed");
                InOutProgress.SecondaryPreviewKind = RightData.Kind;
                InOutProgress.SecondaryPreviewFilePath = RightData.FilePath;
                InOutProgress.SecondaryPreviewSequenceFiles = RightData.SequenceFiles;
                InOutProgress.SecondaryPreviewFrameIndex = RightData.FrameIndex;
                if (InOutProgress.OutputPath.IsEmpty())
                {
                    InOutProgress.OutputPath = RightData.OutputPath;
                }
                InOutProgress.UpdatedAt = FMath::Max(InOutProgress.UpdatedAt, RightData.UpdatedAt);
            }

            return true;
        }
    }

    FAIMediaResolvedPreviewData PreviewData;
    if (!ResolveDisplayPreviewData(WorkflowAsset, Node, PreviewData))
    {
        return false;
    }

    ResetPrimaryPreview(InOutProgress);
    ResetSecondaryPreview(InOutProgress);
    ApplyResolvedPreviewToProgress(PreviewData, InOutProgress);
    return true;
}
