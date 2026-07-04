#include "AIMediaGraphNode.h"

#include "AIMediaMediaIONode.h"
#include "AIMediaUtilityNode.h"
#include "EdGraph/EdGraphPin.h"

namespace AIMediaNodePinCategories
{
    static const FName None(TEXT("AIMedia.None"));
    static const FName Any(TEXT("AIMedia.Any"));
    static const FName Image(TEXT("AIMedia.Image"));
    static const FName FrameSequence(TEXT("AIMedia.FrameSequence"));
    static const FName Video(TEXT("AIMedia.Video"));
    static const FName WorkflowTemplate(TEXT("AIMedia.WorkflowTemplate"));
    static const FName JobHandle(TEXT("AIMedia.JobHandle"));
    static const FName Metadata(TEXT("AIMedia.Metadata"));
}

UAIMediaGraphNode::UAIMediaGraphNode()
{
    ProgressInfo.StatusText = TEXT("Idle");
}

void UAIMediaGraphNode::AllocateDefaultPins()
{
    BuildPins();
}

bool UAIMediaGraphNode::CanUserDeleteNode() const
{
    return true;
}

bool UAIMediaGraphNode::CanDuplicateNode() const
{
    return true;
}

FText UAIMediaGraphNode::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
    if (!DisplayLabel.IsEmpty())
    {
        return FText::FromString(DisplayLabel);
    }

    return GetDisplayTitle();
}

FLinearColor UAIMediaGraphNode::GetNodeTitleColor() const
{
    return GetDisplayColor();
}

FText UAIMediaGraphNode::GetTooltipText() const
{
    if (!ProgressInfo.ErrorMessage.IsEmpty())
    {
        return FText::FromString(ProgressInfo.ErrorMessage);
    }

    return GetDisplayTitle();
}

void UAIMediaGraphNode::PrepareForCopying()
{
    Rename(nullptr, GetOuter(), REN_DontCreateRedirectors | REN_DoNotDirty);
}

void UAIMediaGraphNode::PostPlacedNewNode()
{
    Super::PostPlacedNewNode();
    if (!NodeGuid.IsValid())
    {
        CreateNewGuid();
    }
}

void UAIMediaGraphNode::PinConnectionListChanged(UEdGraphPin* Pin)
{
    Super::PinConnectionListChanged(Pin);

    if (!IsRealtimeNode() || !Pin || Pin->Direction != EGPD_Input || Pin->LinkedTo.Num() > 0)
    {
        return;
    }

    const auto ResetPrimaryPreview = [this]()
    {
        ProgressInfo.PreviewFilePath.Reset();
        ProgressInfo.PreviewKind = EAIMediaPreviewMediaKind::None;
        ProgressInfo.PreviewSequenceFiles.Reset();
        ProgressInfo.PreviewFrameIndex = 0;
        ProgressInfo.PreviewPosterFilePath.Reset();
    };

    const auto ResetSecondaryPreview = [this]()
    {
        ProgressInfo.SecondaryPreviewFilePath.Reset();
        ProgressInfo.SecondaryPreviewKind = EAIMediaPreviewMediaKind::None;
        ProgressInfo.SecondaryPreviewSequenceFiles.Reset();
        ProgressInfo.SecondaryPreviewFrameIndex = 0;
    };

    const auto HasAnyInputConnection = [this]() -> bool
    {
        for (const UEdGraphPin* ExistingPin : Pins)
        {
            if (ExistingPin && ExistingPin->Direction == EGPD_Input && ExistingPin->LinkedTo.Num() > 0)
            {
                return true;
            }
        }

        return false;
    };

    bool bStateChanged = false;

    if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(this))
    {
        if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
        {
            if (Pin->PinName == TEXT("A"))
            {
                ResetPrimaryPreview();
                bStateChanged = true;
            }
            else if (Pin->PinName == TEXT("B"))
            {
                ResetSecondaryPreview();
                bStateChanged = true;
            }

            if (bStateChanged)
            {
                if (!HasAnyInputConnection())
                {
                    ClearPreviewState();
                }
                else
                {
                    ProgressInfo.ErrorMessage.Reset();
                    ProgressInfo.ProgressPercent = 100.f;
                    ProgressInfo.Status = EAIMediaNodeExecutionStatus::Succeeded;
                    ProgressInfo.CurrentStage = TEXT("Completed");
                    ProgressInfo.StatusText = TEXT("Completed");
                    ProgressInfo.OutputPath = !ProgressInfo.PreviewFilePath.IsEmpty()
                        ? ProgressInfo.PreviewFilePath
                        : ProgressInfo.SecondaryPreviewFilePath;
                    ProgressInfo.UpdatedAt = FDateTime::UtcNow();
                }
            }
        }
        else if (UtilityNode->Operation == EAIMediaUtilityOperation::Preview
            || UtilityNode->Operation == EAIMediaUtilityOperation::PathMetadata)
        {
            ClearPreviewState();
            bStateChanged = true;
        }
    }
    else if (const UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(this))
    {
        if (MediaNode->Operation == EAIMediaMediaIOOperation::PreviewMedia)
        {
            ClearPreviewState();
            bStateChanged = true;
        }
        else if (MediaNode->Operation == EAIMediaMediaIOOperation::SnapshotFrame && Pin->PinName == TEXT("Source"))
        {
            if (UAIMediaMediaIONode* MutableMediaNode = Cast<UAIMediaMediaIONode>(this))
            {
                MutableMediaNode->SnapshotPreviewFrameIndex = INDEX_NONE;
                MutableMediaNode->bSnapshotPreviewScrubbing = false;
            }
            ClearPreviewState();
            bStateChanged = true;
        }
    }

    if (bStateChanged)
    {
        Modify();
        MarkPackageDirty();
        if (UEdGraph* Graph = GetGraph())
        {
            Graph->NotifyGraphChanged();
        }
    }
}

void UAIMediaGraphNode::BuildPins()
{
}

UEdGraphPin* UAIMediaGraphNode::CreateInputPin(const FName& PinName, EAIMediaDataType DataType)
{
    return CreatePin(EGPD_Input, DataTypeToPinCategory(DataType), NAME_None, PinName);
}

UEdGraphPin* UAIMediaGraphNode::CreateOutputPin(const FName& PinName, EAIMediaDataType DataType)
{
    return CreatePin(EGPD_Output, DataTypeToPinCategory(DataType), NAME_None, PinName);
}

void UAIMediaGraphNode::ResetExecutionState()
{
    ProgressInfo = FAIMediaNodeProgressInfo{};
    ProgressInfo.Status = EAIMediaNodeExecutionStatus::Idle;
    ProgressInfo.StatusText = TEXT("Idle");
}

void UAIMediaGraphNode::ApplyProgress(const FAIMediaNodeProgressInfo& InProgress)
{
    ProgressInfo = InProgress;
}

void UAIMediaGraphNode::ClearPreviewState()
{
    ProgressInfo.Status = EAIMediaNodeExecutionStatus::Idle;
    ProgressInfo.ProgressPercent = 0.f;
    ProgressInfo.CurrentStage.Reset();
    ProgressInfo.StatusText = TEXT("Idle");
    ProgressInfo.ErrorMessage.Reset();
    ProgressInfo.StartedAt = FDateTime{};
    ProgressInfo.UpdatedAt = FDateTime::UtcNow();
    ProgressInfo.OutputPath.Reset();
    ProgressInfo.PreviewFilePath.Reset();
    ProgressInfo.PreviewKind = EAIMediaPreviewMediaKind::None;
    ProgressInfo.PreviewSequenceFiles.Reset();
    ProgressInfo.PreviewFrameIndex = 0;
    ProgressInfo.SecondaryPreviewFilePath.Reset();
    ProgressInfo.SecondaryPreviewKind = EAIMediaPreviewMediaKind::None;
    ProgressInfo.SecondaryPreviewSequenceFiles.Reset();
    ProgressInfo.SecondaryPreviewFrameIndex = 0;
    ProgressInfo.PreviewPosterFilePath.Reset();
}

FName UAIMediaGraphNode::DataTypeToPinCategory(EAIMediaDataType DataType)
{
    switch (DataType)
    {
    case EAIMediaDataType::Any:
        return AIMediaNodePinCategories::Any;
    case EAIMediaDataType::Image:
        return AIMediaNodePinCategories::Image;
    case EAIMediaDataType::FrameSequence:
        return AIMediaNodePinCategories::FrameSequence;
    case EAIMediaDataType::Video:
        return AIMediaNodePinCategories::Video;
    case EAIMediaDataType::WorkflowTemplate:
        return AIMediaNodePinCategories::WorkflowTemplate;
    case EAIMediaDataType::JobHandle:
        return AIMediaNodePinCategories::JobHandle;
    case EAIMediaDataType::Metadata:
        return AIMediaNodePinCategories::Metadata;
    case EAIMediaDataType::None:
    default:
        return AIMediaNodePinCategories::None;
    }
}

EAIMediaDataType UAIMediaGraphNode::PinCategoryToDataType(const FName& PinCategory)
{
    if (PinCategory == AIMediaNodePinCategories::Any)
    {
        return EAIMediaDataType::Any;
    }
    if (PinCategory == AIMediaNodePinCategories::Image)
    {
        return EAIMediaDataType::Image;
    }
    if (PinCategory == AIMediaNodePinCategories::FrameSequence)
    {
        return EAIMediaDataType::FrameSequence;
    }
    if (PinCategory == AIMediaNodePinCategories::Video)
    {
        return EAIMediaDataType::Video;
    }
    if (PinCategory == AIMediaNodePinCategories::WorkflowTemplate)
    {
        return EAIMediaDataType::WorkflowTemplate;
    }
    if (PinCategory == AIMediaNodePinCategories::JobHandle)
    {
        return EAIMediaDataType::JobHandle;
    }
    if (PinCategory == AIMediaNodePinCategories::Metadata)
    {
        return EAIMediaDataType::Metadata;
    }

    return EAIMediaDataType::None;
}
