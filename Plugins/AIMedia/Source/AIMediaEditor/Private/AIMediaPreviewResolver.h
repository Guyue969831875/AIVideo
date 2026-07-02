#pragma once

#include "CoreMinimal.h"
#include "AIMediaTypes.h"

class UAIMediaGraphNode;
class UAIMediaUtilityNode;
class UAIMediaWorkflowAsset;
class UEdGraphPin;

struct FAIMediaResolvedPreviewData
{
    EAIMediaPreviewMediaKind Kind = EAIMediaPreviewMediaKind::None;
    FString FilePath;
    FString PosterFilePath;
    FString OutputPath;
    TArray<FString> SequenceFiles;
    FDateTime UpdatedAt;
    int32 FrameIndex = 0;

    bool HasAnyData() const
    {
        return !FilePath.IsEmpty()
            || !OutputPath.IsEmpty()
            || !SequenceFiles.IsEmpty()
            || Kind == EAIMediaPreviewMediaKind::Video;
    }
};

namespace AIMediaPreviewResolver
{
    bool ResolveDisplayPreviewData(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, FAIMediaResolvedPreviewData& OutData);
    bool ResolveComparePreviewData(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaUtilityNode* Node, bool bLeftSide, FAIMediaResolvedPreviewData& OutData);
    void ApplyResolvedPreviewToProgress(const FAIMediaResolvedPreviewData& ResolvedData, FAIMediaNodeProgressInfo& OutProgress);
    bool ApplyResolvedRealtimePreviewToProgress(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, FAIMediaNodeProgressInfo& InOutProgress);
}
