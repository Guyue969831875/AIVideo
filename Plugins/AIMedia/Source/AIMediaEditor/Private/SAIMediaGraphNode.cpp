#include "SAIMediaGraphNode.h"

#include "AIMediaEditorSubsystem.h"
#include "AIMediaGraphNode.h"
#include "AIMediaPreviewResolver.h"
#include "AIMediaUtilityNode.h"
#include "AIMediaWorkflowEditorToolkit.h"
#include "AIMediaWorkflowAsset.h"
#include "Editor.h"
#include "GraphEditorSettings.h"
#include "Misc/PackageName.h"
#include "SAIMediaCompareThumbnail.h"
#include "SAIMediaCompareViewport.h"
#include "SAIMediaPreviewViewport.h"
#include "Serialization/Archive.h"
#include "SGraphPin.h"
#include "UObject/SavePackage.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Notifications/SProgressBar.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/AppStyle.h"

namespace
{
    static FAIMediaResolvedPreviewData GetComparePreviewData(const UAIMediaUtilityNode* UtilityNode, bool bLeftSide);
    static FAIMediaResolvedPreviewData GetNodePreviewData(const UAIMediaGraphNode* Node);
    static float GetStoredCompareSplitRatio(const UAIMediaUtilityNode* UtilityNode);

    static void SaveWorkflowAssetIfPossible(UAIMediaWorkflowAsset* WorkflowAsset)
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

    static void UpdatePreviewFrameSelection(UAIMediaGraphNode* Node, int32 NewFrameIndex, bool bPersistToDisk)
    {
        if (!Node)
        {
            return;
        }

        const FAIMediaResolvedPreviewData PreviewData = GetNodePreviewData(Node);
        TArray<FString> SequenceFiles = PreviewData.SequenceFiles;
        if (SequenceFiles.IsEmpty())
        {
            return;
        }

        const int32 ClampedFrameIndex = FMath::Clamp(NewFrameIndex, 0, SequenceFiles.Num() - 1);
        if (bPersistToDisk)
        {
            Node->Modify();
        }

        if (UAIMediaWorkflowAsset* WorkflowAsset = Node->GetTypedOuter<UAIMediaWorkflowAsset>())
        {
            FAIMediaNodeViewState ViewState;
            ViewState.SelectedFrameIndex = ClampedFrameIndex;
            ViewState.UpdatedAt = FDateTime::UtcNow();
            WorkflowAsset->SetNodeViewState(Node->NodeGuid, ViewState);

            FAIMediaWorkflowEditorToolkit::RestoreNodeVisualStateForWorkflow(WorkflowAsset, nullptr);

            if (bPersistToDisk)
            {
                WorkflowAsset->Modify();
            }

            if (bPersistToDisk)
            {
                WorkflowAsset->MarkPackageDirty();
                if (UPackage* Package = WorkflowAsset->GetOutermost())
                {
                    Package->MarkPackageDirty();
                }

                SaveWorkflowAssetIfPossible(WorkflowAsset);
            }
        }
    }

    static void CollectDirectRealtimeDownstreamNodes(
        UAIMediaGraphNode* SourceNode,
        TArray<UAIMediaGraphNode*>& OutRealtimeNodes)
    {
        if (!SourceNode)
        {
            return;
        }

        TSet<FGuid> AddedNodeIds;
        for (UEdGraphPin* Pin : SourceNode->Pins)
        {
            if (!Pin || Pin->Direction != EGPD_Output)
            {
                continue;
            }

            for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
            {
                UAIMediaGraphNode* DownstreamNode = LinkedPin ? Cast<UAIMediaGraphNode>(LinkedPin->GetOwningNode()) : nullptr;
                if (!DownstreamNode || AddedNodeIds.Contains(DownstreamNode->NodeGuid) || !DownstreamNode->IsRealtimeNode())
                {
                    continue;
                }

                AddedNodeIds.Add(DownstreamNode->NodeGuid);
                OutRealtimeNodes.Add(DownstreamNode);
            }
        }
    }

    static FAIMediaResolvedPreviewData GetComparePreviewData(const UAIMediaUtilityNode* UtilityNode, bool bLeftSide)
    {
        if (!UtilityNode)
        {
            return FAIMediaResolvedPreviewData{};
        }

        const UAIMediaWorkflowAsset* WorkflowAsset = UtilityNode->GetTypedOuter<UAIMediaWorkflowAsset>();
        FAIMediaResolvedPreviewData PreviewData;
        AIMediaPreviewResolver::ResolveComparePreviewData(WorkflowAsset, UtilityNode, bLeftSide, PreviewData);
        return PreviewData;
    }

    static FAIMediaResolvedPreviewData GetNodePreviewData(const UAIMediaGraphNode* Node)
    {
        if (!Node)
        {
            return FAIMediaResolvedPreviewData{};
        }

        const UAIMediaWorkflowAsset* WorkflowAsset = Node->GetTypedOuter<UAIMediaWorkflowAsset>();
        FAIMediaResolvedPreviewData PreviewData;
        AIMediaPreviewResolver::ResolveDisplayPreviewData(WorkflowAsset, Node, PreviewData);
        return PreviewData;
    }

    static float GetStoredCompareSplitRatio(const UAIMediaUtilityNode* UtilityNode)
    {
        if (!UtilityNode)
        {
            return 0.5f;
        }

        if (const UAIMediaWorkflowAsset* WorkflowAsset = UtilityNode->GetTypedOuter<UAIMediaWorkflowAsset>())
        {
            if (const FAIMediaNodeViewState* ViewState = WorkflowAsset->FindNodeViewState(UtilityNode->NodeGuid))
            {
                if (ViewState->bHasCompareSplitRatio)
                {
                    return FMath::Clamp(ViewState->CompareSplitRatio, 0.f, 1.f);
                }
            }
        }

        return FMath::Clamp(UtilityNode->CompareSplit, 0.f, 1.f);
    }
}

void SAIMediaGraphNode::Construct(const FArguments& InArgs, UAIMediaGraphNode* InNode)
{
    GraphNode = InNode;
    SetCursor(EMouseCursor::CardinalCross);
    UpdateGraphNode();
}

void SAIMediaGraphNode::UpdateGraphNode()
{
    InputPins.Empty();
    OutputPins.Empty();
    LeftNodeBox.Reset();
    RightNodeBox.Reset();

    this->GetOrAddSlot(ENodeZone::Center)
    [
        SNew(SBorder)
        .BorderImage(FAppStyle::GetBrush("Graph.Node.Body"))
        .Padding(6.f)
        .BorderBackgroundColor_Lambda([this]()
        {
            if (const UAIMediaGraphNode* Node = GetAIMediaNode())
            {
                return Node->GetDisplayColor();
            }
            return FLinearColor(0.1f, 0.1f, 0.1f);
        })
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot()
            .AutoHeight()
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot()
                .AutoWidth()
                .VAlign(VAlign_Center)
                [
                    SNew(SImage)
                    .Image(this, &SAIMediaGraphNode::GetStatusBrush)
                    .ColorAndOpacity(this, &SAIMediaGraphNode::GetStatusColor)
                ]
                + SHorizontalBox::Slot()
                .FillWidth(1.f)
                .Padding(6.f, 0.f)
                .VAlign(VAlign_Center)
                [
                    SNew(STextBlock)
                    .Text_Lambda([this]()
                    {
                        if (const UAIMediaGraphNode* Node = GetAIMediaNode())
                        {
                            return Node->GetNodeTitle(ENodeTitleType::ListView);
                        }
                        return FText::GetEmpty();
                    })
                    .TextStyle(FAppStyle::Get(), "Graph.Node.NodeTitle")
                ]
                + SHorizontalBox::Slot()
                .AutoWidth()
                .VAlign(VAlign_Center)
                [
                        SNew(SHorizontalBox)
                        + SHorizontalBox::Slot()
                        .AutoWidth()
                        .VAlign(VAlign_Center)
                        [
                            SNew(STextBlock)
                            .Visibility(this, &SAIMediaGraphNode::GetRealtimeIndicatorVisibility)
                            .Text(FText::FromString(TEXT("●")))
                            .ColorAndOpacity(FLinearColor(0.16f, 0.82f, 0.28f))
                        ]
                    + SHorizontalBox::Slot()
                    .AutoWidth()
                    .Padding(4.f, 0.f, 0.f, 0.f)
                    [
                        SNew(SButton)
                        .Visibility(this, &SAIMediaGraphNode::GetRunButtonVisibility)
                        .Text(FText::FromString(TEXT("Run")))
                        .OnClicked(this, &SAIMediaGraphNode::HandleRunNodeClicked)
                    ]
                ]
            ]
            + SVerticalBox::Slot()
            .AutoHeight()
            .Padding(0.f, 6.f, 0.f, 4.f)
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot()
                .FillWidth(1.f)
                [
                    SAssignNew(LeftNodeBox, SVerticalBox)
                ]
                + SHorizontalBox::Slot()
                .FillWidth(1.f)
                .HAlign(HAlign_Right)
                [
                    SAssignNew(RightNodeBox, SVerticalBox)
                ]
            ]
            + SVerticalBox::Slot()
            .AutoHeight()
            [
                SNew(SBox)
                .Visibility(this, &SAIMediaGraphNode::GetProgressVisibility)
                [
                    SNew(SVerticalBox)
                    + SVerticalBox::Slot()
                    .AutoHeight()
                    [
                        SNew(SProgressBar)
                        .Percent(this, &SAIMediaGraphNode::GetProgressValue)
                    ]
                    + SVerticalBox::Slot()
                    .AutoHeight()
                    .Padding(0.f, 4.f, 0.f, 0.f)
                    [
                        SNew(SHorizontalBox)
                        + SHorizontalBox::Slot()
                        .FillWidth(1.f)
                        [
                            SNew(STextBlock)
                            .Text(this, &SAIMediaGraphNode::GetStatusText)
                            .AutoWrapText(true)
                        ]
                        + SHorizontalBox::Slot()
                        .AutoWidth()
                        .Padding(8.f, 0.f, 0.f, 0.f)
                        [
                            SNew(STextBlock)
                            .Text(this, &SAIMediaGraphNode::GetProgressText)
                        ]
                    ]
                ]
            ]
            + SVerticalBox::Slot()
            .AutoHeight()
            .Padding(0.f, 4.f, 0.f, 0.f)
            [
                SNew(SBox)
                .Visibility(this, &SAIMediaGraphNode::GetCompareVisibility)
                [
                    SNew(SVerticalBox)
                    + SVerticalBox::Slot()
                    .AutoHeight()
                    [
                        SNew(STextBlock)
                        .Text(FText::FromString(TEXT("Compare")))
                    ]
                    + SVerticalBox::Slot()
                    .AutoHeight()
                    .Padding(0.f, 4.f, 0.f, 0.f)
                    [
                        SNew(SAIMediaCompareThumbnail)
                        .PreviewHeight(90.f)
                        .LeftPreviewKind(TAttribute<EAIMediaPreviewMediaKind>::CreateLambda([this]()
                        {
                            if (const UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                const FAIMediaResolvedPreviewData PreviewData = GetComparePreviewData(UtilityNode, true);
                                if (PreviewData.Kind != EAIMediaPreviewMediaKind::None)
                                {
                                    return PreviewData.Kind;
                                }
                            }
                            return EAIMediaPreviewMediaKind::None;
                        }))
                        .LeftPreviewFilePath(TAttribute<FString>::CreateLambda([this]()
                        {
                            if (const UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                const FAIMediaResolvedPreviewData PreviewData = GetComparePreviewData(UtilityNode, true);
                                if (!PreviewData.FilePath.IsEmpty())
                                {
                                    return PreviewData.FilePath;
                                }
                            }
                            return FString();
                        }))
                        .LeftPreviewSequenceFiles(TAttribute<TArray<FString>>::CreateLambda([this]()
                        {
                            if (const UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                const FAIMediaResolvedPreviewData PreviewData = GetComparePreviewData(UtilityNode, true);
                                if (!PreviewData.SequenceFiles.IsEmpty())
                                {
                                    return PreviewData.SequenceFiles;
                                }
                            }
                            return TArray<FString>{};
                        }))
                        .LeftPreviewUpdatedAt(TAttribute<FDateTime>::CreateLambda([this]()
                        {
                            if (const UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                return GetComparePreviewData(UtilityNode, true).UpdatedAt;
                            }
                            return FDateTime::MinValue();
                        }))
                        .NodeId(TAttribute<FGuid>::CreateLambda([this]()
                        {
                            if (const UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                return UtilityNode->NodeGuid;
                            }
                            return FGuid();
                        }))
                        .RightPreviewUpdatedAt(TAttribute<FDateTime>::CreateLambda([this]()
                        {
                            if (const UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                return GetComparePreviewData(UtilityNode, false).UpdatedAt;
                            }
                            return FDateTime::MinValue();
                        }))
                        .RightPreviewKind(TAttribute<EAIMediaPreviewMediaKind>::CreateLambda([this]()
                        {
                            if (const UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                const FAIMediaResolvedPreviewData PreviewData = GetComparePreviewData(UtilityNode, false);
                                if (PreviewData.Kind != EAIMediaPreviewMediaKind::None)
                                {
                                    return PreviewData.Kind;
                                }
                            }
                            return EAIMediaPreviewMediaKind::None;
                        }))
                        .RightPreviewFilePath(TAttribute<FString>::CreateLambda([this]()
                        {
                            if (const UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                const FAIMediaResolvedPreviewData PreviewData = GetComparePreviewData(UtilityNode, false);
                                if (!PreviewData.FilePath.IsEmpty())
                                {
                                    return PreviewData.FilePath;
                                }
                            }
                            return FString();
                        }))
                        .RightPreviewSequenceFiles(TAttribute<TArray<FString>>::CreateLambda([this]()
                        {
                            if (const UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                const FAIMediaResolvedPreviewData PreviewData = GetComparePreviewData(UtilityNode, false);
                                if (!PreviewData.SequenceFiles.IsEmpty())
                                {
                                    return PreviewData.SequenceFiles;
                                }
                            }
                            return TArray<FString>{};
                        }))
                        .RightPreviewUpdatedAt(TAttribute<FDateTime>::CreateLambda([this]()
                        {
                            if (const UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                return GetComparePreviewData(UtilityNode, false).UpdatedAt;
                            }
                            return FDateTime::MinValue();
                        }))
                        .SplitRatio(TAttribute<float>::CreateLambda([this]()
                        {
                            if (const UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                return GetStoredCompareSplitRatio(UtilityNode);
                            }
                            return 0.5f;
                        }))
                        .OnSplitChanged(FAIMediaOnSplitRatioChanged::CreateLambda([this](float NewRatio)
                        {
                            if (UAIMediaUtilityNode* UtilityNode = GetUtilityNode())
                            {
                                UtilityNode->Modify();
                                UtilityNode->CompareSplit = FMath::Clamp(NewRatio, 0.f, 1.f);

                                if (UAIMediaWorkflowAsset* WorkflowAsset = UtilityNode->GetTypedOuter<UAIMediaWorkflowAsset>())
                                {
                                    FAIMediaNodeViewState ViewState;
                                    if (const FAIMediaNodeViewState* ExistingState = WorkflowAsset->FindNodeViewState(UtilityNode->NodeGuid))
                                    {
                                        ViewState = *ExistingState;
                                    }

                                    ViewState.bHasCompareSplitRatio = true;
                                    ViewState.CompareSplitRatio = UtilityNode->CompareSplit;
                                    ViewState.UpdatedAt = FDateTime::UtcNow();
                                    WorkflowAsset->SetNodeViewState(UtilityNode->NodeGuid, ViewState);
                                }
                            }
                        }))
                    ]
                ]
            ]
            + SVerticalBox::Slot()
            .AutoHeight()
            .Padding(0.f, 4.f, 0.f, 0.f)
            [
                SNew(SBox)
                .Visibility(this, &SAIMediaGraphNode::GetPreviewVisibility)
                [
                    SNew(SVerticalBox)
                    + SVerticalBox::Slot()
                    .AutoHeight()
                    [
                        SNew(STextBlock)
                        .Text(FText::FromString(TEXT("Preview")))
                    ]
                    + SVerticalBox::Slot()
                    .AutoHeight()
                    .Padding(0.f, 4.f, 0.f, 0.f)
                    [
                        SNew(SAIMediaPreviewViewport)
                        .PreviewHeight(90.f)
                        .ShowCaption(true)
                        .ShowExpandButton(false)
                        .PreviewKind(TAttribute<EAIMediaPreviewMediaKind>::CreateLambda([this]()
                        {
                            if (const UAIMediaGraphNode* Node = GetAIMediaNode())
                            {
                                return GetNodePreviewData(Node).Kind;
                            }
                            return EAIMediaPreviewMediaKind::None;
                        }))
                        .PreviewFilePath(TAttribute<FString>::CreateLambda([this]()
                        {
                            if (const UAIMediaGraphNode* Node = GetAIMediaNode())
                            {
                                return GetNodePreviewData(Node).FilePath;
                            }
                            return FString();
                        }))
                        .PreviewPosterFilePath(TAttribute<FString>::CreateLambda([this]()
                        {
                            if (const UAIMediaGraphNode* Node = GetAIMediaNode())
                            {
                                return GetNodePreviewData(Node).PosterFilePath;
                            }
                            return FString();
                        }))
                        .OutputPath(TAttribute<FString>::CreateLambda([this]()
                        {
                            if (const UAIMediaGraphNode* Node = GetAIMediaNode())
                            {
                                return GetNodePreviewData(Node).OutputPath;
                            }
                            return FString();
                        }))
                        .PreviewSequenceFiles(TAttribute<TArray<FString>>::CreateLambda([this]()
                        {
                            if (const UAIMediaGraphNode* Node = GetAIMediaNode())
                            {
                                return GetNodePreviewData(Node).SequenceFiles;
                            }
                            return TArray<FString>{};
                        }))
                        .PreviewUpdatedAt(TAttribute<FDateTime>::CreateLambda([this]()
                        {
                            if (const UAIMediaGraphNode* Node = GetAIMediaNode())
                            {
                                return GetNodePreviewData(Node).UpdatedAt;
                            }
                            return FDateTime::MinValue();
                        }))
                        .PreviewFrameIndex(TAttribute<int32>::CreateLambda([this]()
                        {
                            if (const UAIMediaGraphNode* Node = GetAIMediaNode())
                            {
                                return GetNodePreviewData(Node).FrameIndex;
                            }
                            return 0;
                        }))
                        .NodeId(TAttribute<FGuid>::CreateLambda([this]()
                        {
                            if (const UAIMediaGraphNode* Node = GetAIMediaNode())
                            {
                                return Node->NodeGuid;
                            }
                            return FGuid();
                        }))
                        .OnPreviewFrameIndexChanged(FAIMediaOnPreviewFrameIndexChanged::CreateLambda([this](int32 NewFrameIndex)
                        {
                            if (UAIMediaGraphNode* Node = GetAIMediaNode())
                            {
                                UpdatePreviewFrameSelection(Node, NewFrameIndex, false);
                            }
                        }))
                        .OnPreviewFrameIndexCommitted(FAIMediaOnPreviewFrameIndexCommitted::CreateLambda([this](int32 NewFrameIndex)
                        {
                            if (UAIMediaGraphNode* Node = GetAIMediaNode())
                            {
                                UpdatePreviewFrameSelection(Node, NewFrameIndex, true);
                            }
                        }))
                    ]
                ]
            ]
            + SVerticalBox::Slot()
            .AutoHeight()
            .Padding(0.f, 4.f, 0.f, 0.f)
            [
                SNew(SBox)
                .MaxDesiredWidth(240.f)
                .Visibility(this, &SAIMediaGraphNode::GetErrorVisibility)
                [
                    SNew(STextBlock)
                    .Text(this, &SAIMediaGraphNode::GetErrorText)
                    .ToolTipText(this, &SAIMediaGraphNode::GetErrorTooltipText)
                    .ColorAndOpacity(FLinearColor(0.94f, 0.34f, 0.34f))
                    .AutoWrapText(true)
                    .WrapTextAt(240.f)
                ]
            ]
        ]
    ];

    CreatePinWidgets();
}

void SAIMediaGraphNode::AddPin(const TSharedRef<SGraphPin>& PinToAdd)
{
    PinToAdd->SetOwner(SharedThis(this));

    const UEdGraphPin* PinObj = PinToAdd->GetPinObj();
    const bool bAdvancedParameter = (PinObj != nullptr) && PinObj->bAdvancedView;
    if (bAdvancedParameter)
    {
        PinToAdd->SetVisibility(TAttribute<EVisibility>(PinToAdd, &SGraphPin::IsPinVisibleAsAdvanced));
    }

    if (PinToAdd->GetDirection() == EEdGraphPinDirection::EGPD_Input)
    {
        if (LeftNodeBox.IsValid())
        {
            LeftNodeBox->AddSlot()
                .AutoHeight()
                .HAlign(HAlign_Left)
                .VAlign(VAlign_Center)
                .Padding(Settings->GetInputPinPadding())
            [
                PinToAdd
            ];
        }
        InputPins.Add(PinToAdd);
    }
    else
    {
        if (RightNodeBox.IsValid())
        {
            RightNodeBox->AddSlot()
                .AutoHeight()
                .HAlign(HAlign_Right)
                .VAlign(VAlign_Center)
                .Padding(Settings->GetOutputPinPadding())
            [
                PinToAdd
            ];
        }
        OutputPins.Add(PinToAdd);
    }
}

const FSlateBrush* SAIMediaGraphNode::GetStatusBrush() const
{
    return FAppStyle::GetBrush("WhiteBrush");
}

FSlateColor SAIMediaGraphNode::GetStatusColor() const
{
    const UAIMediaGraphNode* Node = GetAIMediaNode();
    if (!Node)
    {
        return FSlateColor(FLinearColor::Gray);
    }

    switch (Node->ProgressInfo.Status)
    {
    case EAIMediaNodeExecutionStatus::Queued:
        return FSlateColor(FLinearColor(0.34f, 0.54f, 0.9f));
    case EAIMediaNodeExecutionStatus::Running:
        return FSlateColor(FLinearColor(0.28f, 0.72f, 0.38f));
    case EAIMediaNodeExecutionStatus::Succeeded:
        return FSlateColor(FLinearColor(0.18f, 0.72f, 0.34f));
    case EAIMediaNodeExecutionStatus::Failed:
        return FSlateColor(FLinearColor(0.90f, 0.26f, 0.22f));
    case EAIMediaNodeExecutionStatus::Cancelled:
        return FSlateColor(FLinearColor(0.65f, 0.65f, 0.65f));
    case EAIMediaNodeExecutionStatus::Idle:
    default:
        return FSlateColor(FLinearColor(0.5f, 0.5f, 0.5f));
    }
}

TOptional<float> SAIMediaGraphNode::GetProgressValue() const
{
    if (const UAIMediaGraphNode* Node = GetAIMediaNode())
    {
        return Node->ProgressInfo.ProgressPercent / 100.f;
    }
    return 0.f;
}

EVisibility SAIMediaGraphNode::GetProgressVisibility() const
{
    const UAIMediaGraphNode* Node = GetAIMediaNode();
    if (!Node)
    {
        return EVisibility::Collapsed;
    }

    return Node->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Queued ||
           Node->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Running ||
           Node->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded
               ? EVisibility::Visible
               : EVisibility::Collapsed;
}

FText SAIMediaGraphNode::GetProgressText() const
{
    if (const UAIMediaGraphNode* Node = GetAIMediaNode())
    {
        return FText::FromString(FString::Printf(TEXT("%.0f%%"), Node->ProgressInfo.ProgressPercent));
    }

    return FText::GetEmpty();
}

FText SAIMediaGraphNode::GetStatusText() const
{
    if (const UAIMediaGraphNode* Node = GetAIMediaNode())
    {
        const FString Text = !Node->ProgressInfo.CurrentStage.IsEmpty() ? Node->ProgressInfo.CurrentStage : Node->ProgressInfo.StatusText;
        return FText::FromString(Text);
    }

    return FText::GetEmpty();
}

FText SAIMediaGraphNode::GetErrorText() const
{
    if (const UAIMediaGraphNode* Node = GetAIMediaNode())
    {
        FString Error = Node->ProgressInfo.ErrorMessage;
        Error.ReplaceInline(TEXT("\r"), TEXT(""));

        TArray<FString> Lines;
        Error.ParseIntoArrayLines(Lines, true);

        FString Summary;
        const int32 MaxLines = 3;
        for (int32 Index = 0; Index < Lines.Num() && Index < MaxLines; ++Index)
        {
            const FString Line = Lines[Index].TrimStartAndEnd();
            if (Line.IsEmpty())
            {
                continue;
            }

            if (!Summary.IsEmpty())
            {
                Summary += TEXT("\n");
            }

            Summary += Line.Left(140);
            if (Line.Len() > 140)
            {
                Summary += TEXT("...");
            }
        }

        if (Lines.Num() > MaxLines)
        {
            if (!Summary.IsEmpty())
            {
                Summary += TEXT("\n");
            }
            Summary += TEXT("...");
        }

        return FText::FromString(Summary.IsEmpty() ? Error.Left(180) : Summary);
    }
    return FText::GetEmpty();
}

FText SAIMediaGraphNode::GetErrorTooltipText() const
{
    if (const UAIMediaGraphNode* Node = GetAIMediaNode())
    {
        return FText::FromString(Node->ProgressInfo.ErrorMessage);
    }
    return FText::GetEmpty();
}

EVisibility SAIMediaGraphNode::GetErrorVisibility() const
{
    const UAIMediaGraphNode* Node = GetAIMediaNode();
    if (!Node)
    {
        return EVisibility::Collapsed;
    }

    const bool bHasErrorText = !Node->ProgressInfo.ErrorMessage.IsEmpty();
    const bool bShouldShowError =
        Node->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Failed ||
        Node->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Cancelled;

    return (bHasErrorText && bShouldShowError) ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAIMediaGraphNode::GetPreviewVisibility() const
{
    const UAIMediaGraphNode* Node = GetAIMediaNode();
    if (!Node)
    {
        return EVisibility::Collapsed;
    }

    if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
    {
        if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
        {
            return EVisibility::Collapsed;
        }
    }

    const FAIMediaResolvedPreviewData PreviewData = GetNodePreviewData(Node);
    return PreviewData.HasAnyData()
        ? EVisibility::Visible
        : EVisibility::Collapsed;
}

EVisibility SAIMediaGraphNode::GetCompareVisibility() const
{
    const UAIMediaUtilityNode* UtilityNode = GetUtilityNode();
    if (!UtilityNode || UtilityNode->Operation != EAIMediaUtilityOperation::Compare)
    {
        return EVisibility::Collapsed;
    }

    return EVisibility::Visible;
}

EVisibility SAIMediaGraphNode::GetRunButtonVisibility() const
{
    if (const UAIMediaGraphNode* Node = GetAIMediaNode())
    {
        return Node->IsRealtimeNode() ? EVisibility::Collapsed : EVisibility::Visible;
    }
    return EVisibility::Collapsed;
}

EVisibility SAIMediaGraphNode::GetRealtimeIndicatorVisibility() const
{
    if (const UAIMediaGraphNode* Node = GetAIMediaNode())
    {
        return Node->IsRealtimeNode() ? EVisibility::Visible : EVisibility::Collapsed;
    }
    return EVisibility::Collapsed;
}

FReply SAIMediaGraphNode::HandleRunNodeClicked() const
{
    if (!GEditor)
    {
        return FReply::Unhandled();
    }

    UAIMediaGraphNode* Node = GetAIMediaNode();
    UAIMediaWorkflowAsset* WorkflowAsset = Node ? Node->GetTypedOuter<UAIMediaWorkflowAsset>() : nullptr;
    if (!Node || !WorkflowAsset)
    {
        return FReply::Unhandled();
    }

    if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
    {
        Subsystem->ExecuteNodeOnly(WorkflowAsset, Node);
        return FReply::Handled();
    }

    return FReply::Unhandled();
}

UAIMediaGraphNode* SAIMediaGraphNode::GetAIMediaNode() const
{
    return Cast<UAIMediaGraphNode>(GraphNode);
}

UAIMediaUtilityNode* SAIMediaGraphNode::GetUtilityNode() const
{
    return Cast<UAIMediaUtilityNode>(GraphNode);
}
