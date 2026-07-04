#include "SAIMediaGraphNode.h"

#include "AIMediaEditorSubsystem.h"
#include "AIMediaGraphNode.h"
#include "AIMediaImageGenerationNode.h"
#include "AIMediaMediaIONode.h"
#include "AIMediaPreviewResolver.h"
#include "AIMediaUtilityNode.h"
#include "AIMediaWorkflowEditorToolkit.h"
#include "AIMediaWorkflowAsset.h"
#include "Brushes/SlateRoundedBoxBrush.h"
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
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Notifications/SProgressBar.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/AppStyle.h"
#include "Framework/Text/TextLayout.h"

SLATE_IMPLEMENT_WIDGET(SAIMediaGraphNode)

void SAIMediaGraphNode::PrivateRegisterAttributes(FSlateAttributeInitializer&)
{
}

namespace
{
    struct FAIMediaSnapshotSourcePreview
    {
        FAIMediaResolvedPreviewData PreviewData;
        TMap<FString, FString> Metadata;
    };

    static FAIMediaResolvedPreviewData GetComparePreviewData(const UAIMediaUtilityNode* UtilityNode, bool bLeftSide);
    static FAIMediaResolvedPreviewData GetNodePreviewData(const UAIMediaGraphNode* Node);
    static FAIMediaSnapshotSourcePreview GetSnapshotSourcePreviewData(const UAIMediaMediaIONode* MediaNode);
    static float GetStoredCompareSplitRatio(const UAIMediaUtilityNode* UtilityNode);
    static void MarkNodeConfigurationDirty(UAIMediaGraphNode* Node);
    static void NotifyNodeConfigurationChanged(UAIMediaGraphNode* Node);

    struct FSnapshotSourcePreviewAccessor
    {
        TWeakObjectPtr<UAIMediaMediaIONode> MediaNode;
        mutable bool bHasCachedValue = false;
        mutable int32 CachedFrameIndex = INDEX_NONE;
        mutable bool bCachedScrubbing = false;
        mutable double LastResolveTimeSeconds = -1.0;
        mutable FAIMediaSnapshotSourcePreview CachedValue;

        const FAIMediaSnapshotSourcePreview& Get() const
        {
            const UAIMediaMediaIONode* CurrentMediaNode = MediaNode.Get();
            if (!CurrentMediaNode || CurrentMediaNode->Operation != EAIMediaMediaIOOperation::SnapshotFrame)
            {
                CachedValue = FAIMediaSnapshotSourcePreview{};
                bHasCachedValue = true;
                CachedFrameIndex = INDEX_NONE;
                bCachedScrubbing = false;
                LastResolveTimeSeconds = FPlatformTime::Seconds();
                return CachedValue;
            }

            const int32 RequestedFrameIndex = CurrentMediaNode->SnapshotPreviewFrameIndex;
            const bool bRequestedScrubbing = CurrentMediaNode->bSnapshotPreviewScrubbing;
            const double CurrentTimeSeconds = FPlatformTime::Seconds();
            const bool bShouldRefresh =
                !bHasCachedValue
                || CachedFrameIndex != RequestedFrameIndex
                || bCachedScrubbing != bRequestedScrubbing
                || (CurrentTimeSeconds - LastResolveTimeSeconds) > 0.05;

            if (bShouldRefresh)
            {
                CachedValue = GetSnapshotSourcePreviewData(CurrentMediaNode);
                bHasCachedValue = true;
                CachedFrameIndex = RequestedFrameIndex;
                bCachedScrubbing = bRequestedScrubbing;
                LastResolveTimeSeconds = CurrentTimeSeconds;
            }

            return CachedValue;
        }
    };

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

    static const FSlateBrush* GetAspectRatioOutlineBrush()
    {
        static const FSlateRoundedBoxBrush Brush(
            FLinearColor::Transparent,
            3.0f,
            FLinearColor(0.95f, 0.95f, 0.95f, 0.95f),
            1.2f);
        return &Brush;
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

    static bool TryParseMetadataDouble(const TMap<FString, FString>& Metadata, const FString& Key, double& OutValue)
    {
        const FString* FoundValue = Metadata.Find(Key);
        if (!FoundValue)
        {
            return false;
        }

        FString Left;
        FString Right;
        if (FoundValue->Split(TEXT("/"), &Left, &Right))
        {
            double Numerator = 0.0;
            double Denominator = 0.0;
            if (LexTryParseString(Numerator, *Left.TrimStartAndEnd())
                && LexTryParseString(Denominator, *Right.TrimStartAndEnd())
                && !FMath::IsNearlyZero(Denominator))
            {
                OutValue = Numerator / Denominator;
                return true;
            }
        }

        return LexTryParseString(OutValue, *FoundValue->TrimStartAndEnd());
    }

    static double GetSnapshotSourceMetadataDouble(const UAIMediaMediaIONode* MediaNode, const FString& Key)
    {
        const FAIMediaSnapshotSourcePreview SourcePreview = GetSnapshotSourcePreviewData(MediaNode);
        double Value = 0.0;
        return TryParseMetadataDouble(SourcePreview.Metadata, Key, Value) ? Value : 0.0;
    }

    static void UpdateSnapshotFrameSelection(UAIMediaMediaIONode* MediaNode, int32 NewFrameIndex, bool bPersistToDisk)
    {
        if (!MediaNode || MediaNode->Operation != EAIMediaMediaIOOperation::SnapshotFrame)
        {
            return;
        }

        int32 ClampedFrameIndex = FMath::Max(0, NewFrameIndex);

        if (!bPersistToDisk
            && MediaNode->SnapshotFrameIndex == ClampedFrameIndex
            && MediaNode->SnapshotPreviewFrameIndex == ClampedFrameIndex
            && MediaNode->bSnapshotPreviewScrubbing)
        {
            return;
        }

        if (bPersistToDisk)
        {
            MediaNode->Modify();
        }
        MediaNode->SnapshotFrameIndex = ClampedFrameIndex;
        MediaNode->SnapshotPreviewFrameIndex = ClampedFrameIndex;
        MediaNode->bSnapshotPreviewScrubbing = !bPersistToDisk;

        if (!bPersistToDisk)
        {
            return;
        }

        if (UAIMediaWorkflowAsset* WorkflowAsset = MediaNode->GetTypedOuter<UAIMediaWorkflowAsset>())
        {
            FAIMediaNodeViewState ViewState;
            if (const FAIMediaNodeViewState* ExistingState = WorkflowAsset->FindNodeViewState(MediaNode->NodeGuid))
            {
                ViewState = *ExistingState;
            }
            ViewState.SelectedFrameIndex = ClampedFrameIndex;
            ViewState.UpdatedAt = FDateTime::UtcNow();
            WorkflowAsset->SetNodeViewState(MediaNode->NodeGuid, ViewState);

            if (bPersistToDisk)
            {
                WorkflowAsset->Modify();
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

    static FAIMediaSnapshotSourcePreview GetSnapshotSourcePreviewData(const UAIMediaMediaIONode* MediaNode)
    {
        FAIMediaSnapshotSourcePreview Result;
        if (!MediaNode || MediaNode->Operation != EAIMediaMediaIOOperation::SnapshotFrame)
        {
            return Result;
        }

        const UAIMediaWorkflowAsset* WorkflowAsset = MediaNode->GetTypedOuter<UAIMediaWorkflowAsset>();
        if (!WorkflowAsset)
        {
            return Result;
        }

        for (const UEdGraphPin* Pin : MediaNode->Pins)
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

                if (AIMediaPreviewResolver::ResolveDisplayPreviewData(WorkflowAsset, SourceNode, Result.PreviewData))
                {
                    const FString SourceVideoPath = Result.PreviewData.FilePath;
                    if (const FAIMediaNodeOutputSnapshot* Snapshot = WorkflowAsset->FindNodeOutputSnapshot(SourceNode->NodeGuid))
                    {
                        Result.Metadata = Snapshot->Metadata;
                    }

                    if (Result.PreviewData.Kind == EAIMediaPreviewMediaKind::Video
                        && GEditor
                        && !Result.PreviewData.FilePath.IsEmpty())
                    {
                        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
                        {
                            const TArray<FString> PreviewSequenceFiles = Subsystem->GetOrCreateVideoPreviewSequenceImages(
                                Result.PreviewData.FilePath,
                                MediaNode->NodeGuid,
                                WorkflowAsset->GetPathName());
                            if (!PreviewSequenceFiles.IsEmpty())
                            {
                                Result.PreviewData.Kind = EAIMediaPreviewMediaKind::FrameSequence;
                                Result.PreviewData.SequenceFiles = PreviewSequenceFiles;
                                const int32 SelectedFrameIndex = FMath::Clamp(
                                    MediaNode->SnapshotPreviewFrameIndex >= 0 ? MediaNode->SnapshotPreviewFrameIndex : MediaNode->SnapshotFrameIndex,
                                    0,
                                    PreviewSequenceFiles.Num() - 1);
                                Result.PreviewData.FrameIndex = SelectedFrameIndex;
                                Result.PreviewData.FilePath = PreviewSequenceFiles[SelectedFrameIndex];
                            }

                            const bool bHasInteractivePreviewRequest = MediaNode->SnapshotPreviewFrameIndex >= 0;
                            if (bHasInteractivePreviewRequest && !MediaNode->bSnapshotPreviewScrubbing)
                            {
                                const int32 PreviewFrameIndex = MediaNode->SnapshotPreviewFrameIndex;
                                const FString FramePreviewPath = Subsystem->GetOrCreateVideoFramePreviewImage(
                                    SourceVideoPath,
                                    PreviewFrameIndex,
                                    false,
                                    MediaNode->NodeGuid,
                                    WorkflowAsset->GetPathName());
                                if (!FramePreviewPath.IsEmpty())
                                {
                                    Result.PreviewData.PosterFilePath = FramePreviewPath;
                                }
                                else
                                {
                                    Result.PreviewData.PosterFilePath.Reset();
                                }
                            }
                        }
                    }

                    return Result;
                }
            }
        }

        return Result;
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

    static void MarkNodeConfigurationDirty(UAIMediaGraphNode* Node)
    {
        if (!Node)
        {
            return;
        }

        Node->MarkPackageDirty();
        if (UAIMediaWorkflowAsset* WorkflowAsset = Node->GetTypedOuter<UAIMediaWorkflowAsset>())
        {
            WorkflowAsset->MarkPackageDirty();
            if (UPackage* Package = WorkflowAsset->GetOutermost())
            {
                Package->MarkPackageDirty();
            }
        }
    }

    static void NotifyNodeConfigurationChanged(UAIMediaGraphNode* Node)
    {
        if (!Node)
        {
            return;
        }

        if (UEdGraph* Graph = Node->GetGraph())
        {
            Graph->NotifyGraphChanged();
        }
    }
}

void SAIMediaGraphNode::Construct(const FArguments& InArgs, UAIMediaGraphNode* InNode)
{
    GraphNode = InNode;
    ImageGenerationModelOptions =
    {
        MakeShared<EAIMediaImageGenerationModel>(EAIMediaImageGenerationModel::ProjectDefault),
        MakeShared<EAIMediaImageGenerationModel>(EAIMediaImageGenerationModel::GPTimage2Pro),
        MakeShared<EAIMediaImageGenerationModel>(EAIMediaImageGenerationModel::BananaPro),
        MakeShared<EAIMediaImageGenerationModel>(EAIMediaImageGenerationModel::Banana2)
    };
    ImageGenerationAspectRatioOptions =
    {
        MakeShared<EAIMediaImageGenerationAspectRatio>(EAIMediaImageGenerationAspectRatio::Square),
        MakeShared<EAIMediaImageGenerationAspectRatio>(EAIMediaImageGenerationAspectRatio::Landscape3x2),
        MakeShared<EAIMediaImageGenerationAspectRatio>(EAIMediaImageGenerationAspectRatio::Portrait2x3),
        MakeShared<EAIMediaImageGenerationAspectRatio>(EAIMediaImageGenerationAspectRatio::Landscape16x9),
        MakeShared<EAIMediaImageGenerationAspectRatio>(EAIMediaImageGenerationAspectRatio::Portrait9x16),
        MakeShared<EAIMediaImageGenerationAspectRatio>(EAIMediaImageGenerationAspectRatio::Landscape4x3),
        MakeShared<EAIMediaImageGenerationAspectRatio>(EAIMediaImageGenerationAspectRatio::Portrait3x4),
        MakeShared<EAIMediaImageGenerationAspectRatio>(EAIMediaImageGenerationAspectRatio::Ultrawide21x9),
        MakeShared<EAIMediaImageGenerationAspectRatio>(EAIMediaImageGenerationAspectRatio::Custom)
    };
    ImageGenerationImageCountOptions =
    {
        MakeShared<int32>(1),
        MakeShared<int32>(2),
        MakeShared<int32>(3),
        MakeShared<int32>(4)
    };
    SetCursor(EMouseCursor::CardinalCross);
    UpdateGraphNode();
}

void SAIMediaGraphNode::UpdateGraphNode()
{
    TWeakObjectPtr<UAIMediaMediaIONode> SnapshotMediaNode = GetMediaIONode();
    const TSharedRef<FSnapshotSourcePreviewAccessor> SnapshotPreviewAccessor = MakeShared<FSnapshotSourcePreviewAccessor>();
    SnapshotPreviewAccessor->MediaNode = SnapshotMediaNode;

    InputPins.Empty();
    OutputPins.Empty();
    LeftNodeBox.Reset();
    RightNodeBox.Reset();

    this->GetOrAddSlot(ENodeZone::Center)
    [
        SNew(SBox)
        .WidthOverride(this, &SAIMediaGraphNode::GetNodeWidthOverride)
        .MinDesiredWidth(this, &SAIMediaGraphNode::GetNodeMinDesiredWidth)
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
                .Padding(0.f, 4.f, 0.f, 0.f)
                [
                    SNew(SBox)
                    .Visibility(this, &SAIMediaGraphNode::GetImageGenerationControlsVisibility)
                    [
                        SNew(SBorder)
                        .Padding(8.f)
                        .BorderImage(FAppStyle::GetBrush("WhiteBrush"))
                        .BorderBackgroundColor(FLinearColor(0.04f, 0.05f, 0.08f, 0.6f))
                        [
                            SNew(SVerticalBox)
                            + SVerticalBox::Slot()
                            .AutoHeight()
                            [
                                SNew(SSegmentedControl<EAIMediaImageGenerationOperation>)
                                .Value(this, &SAIMediaGraphNode::GetImageGenerationOperation)
                                .OnValueChanged(this, &SAIMediaGraphNode::HandleImageGenerationOperationChanged)
                                + SSegmentedControl<EAIMediaImageGenerationOperation>::Slot(EAIMediaImageGenerationOperation::TextToImage)
                                .Text(FText::FromString(TEXT("Text")))
                                + SSegmentedControl<EAIMediaImageGenerationOperation>::Slot(EAIMediaImageGenerationOperation::ImageToImage)
                                .Text(FText::FromString(TEXT("Image")))
                            ]
                            + SVerticalBox::Slot()
                            .AutoHeight()
                            .Padding(0.f, 8.f, 0.f, 0.f)
                            [
                                SNew(SComboBox<TSharedPtr<EAIMediaImageGenerationModel>>)
                                .OptionsSource(&ImageGenerationModelOptions)
                                .OnSelectionChanged(this, &SAIMediaGraphNode::HandleImageGenerationModelSelectionChanged)
                                .OnGenerateWidget_Lambda([this](TSharedPtr<EAIMediaImageGenerationModel> Item)
                                {
                                    FText ItemText = FText::FromString(TEXT("GPTimage2"));
                                    if (Item.IsValid())
                                    {
                                        switch (*Item)
                                        {
                                        case EAIMediaImageGenerationModel::GPTimage2Pro:
                                            ItemText = FText::FromString(TEXT("GPTimage2Pro"));
                                            break;
                                        case EAIMediaImageGenerationModel::BananaPro:
                                            ItemText = FText::FromString(TEXT("bananaPro"));
                                            break;
                                        case EAIMediaImageGenerationModel::Banana2:
                                            ItemText = FText::FromString(TEXT("banana2"));
                                            break;
                                        case EAIMediaImageGenerationModel::ProjectDefault:
                                        default:
                                            ItemText = FText::FromString(TEXT("GPTimage2"));
                                            break;
                                        }
                                    }

                                    return SNew(STextBlock).Text(ItemText);
                                })
                                [
                                    SNew(STextBlock)
                                    .Text(this, &SAIMediaGraphNode::GetImageGenerationModelLabel)
                                ]
                            ]
                            + SVerticalBox::Slot()
                            .AutoHeight()
                            .Padding(0.f, 8.f, 0.f, 0.f)
                            [
                                SNew(SBox)
                                .WidthOverride(340.f)
                                .HeightOverride(140.f)
                                [
                                    SNew(SMultiLineEditableTextBox)
                                    .Text(this, &SAIMediaGraphNode::GetImageGenerationPrompt)
                                    .HintText(FText::FromString(TEXT("Prompt")))
                                    .AutoWrapText(true)
                                    .WrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping)
                                    .AlwaysShowScrollbars(false)
                                    .ClearKeyboardFocusOnCommit(false)
                                    .OnTextChanged(this, &SAIMediaGraphNode::HandleImageGenerationPromptChanged)
                                ]
                            ]
                            + SVerticalBox::Slot()
                            .AutoHeight()
                            .Padding(0.f, 8.f, 0.f, 0.f)
                            [
                                SNew(SBox)
                                .Visibility(this, &SAIMediaGraphNode::GetImageGenerationReferencesVisibility)
                                [
                                    SNew(STextBlock)
                                    .Text(this, &SAIMediaGraphNode::GetImageGenerationReferenceText)
                                    .AutoWrapText(true)
                                ]
                            ]
                            + SVerticalBox::Slot()
                            .AutoHeight()
                            .Padding(0.f, 8.f, 0.f, 0.f)
                            [
                                SNew(SBox)
                                .HeightOverride(40.f)
                                [
                                    SNew(SHorizontalBox)
                                        + SHorizontalBox::Slot()
                                        .FillWidth(1.f)
                                        .VAlign(VAlign_Center)
                                        [
                                            SNew(SComboBox<TSharedPtr<EAIMediaImageGenerationAspectRatio>>)
                                            .OptionsSource(&ImageGenerationAspectRatioOptions)
                                            .OnSelectionChanged(this, &SAIMediaGraphNode::HandleImageGenerationAspectRatioSelectionChanged)
                                            .OnGenerateWidget_Lambda([this](TSharedPtr<EAIMediaImageGenerationAspectRatio> Item)
                                            {
                                                EAIMediaImageGenerationAspectRatio AspectRatio = EAIMediaImageGenerationAspectRatio::Square;
                                                FText ItemText = FText::FromString(TEXT("1:1"));
                                                if (Item.IsValid())
                                                {
                                                    AspectRatio = *Item;
                                                    switch (*Item)
                                                    {
                                                    case EAIMediaImageGenerationAspectRatio::Landscape3x2:
                                                        ItemText = FText::FromString(TEXT("3:2"));
                                                        break;
                                                    case EAIMediaImageGenerationAspectRatio::Portrait2x3:
                                                        ItemText = FText::FromString(TEXT("2:3"));
                                                        break;
                                                    case EAIMediaImageGenerationAspectRatio::Landscape16x9:
                                                        ItemText = FText::FromString(TEXT("16:9"));
                                                        break;
                                                    case EAIMediaImageGenerationAspectRatio::Portrait9x16:
                                                        ItemText = FText::FromString(TEXT("9:16"));
                                                        break;
                                                    case EAIMediaImageGenerationAspectRatio::Landscape4x3:
                                                        ItemText = FText::FromString(TEXT("4:3"));
                                                        break;
                                                    case EAIMediaImageGenerationAspectRatio::Portrait3x4:
                                                        ItemText = FText::FromString(TEXT("3:4"));
                                                        break;
                                                    case EAIMediaImageGenerationAspectRatio::Ultrawide21x9:
                                                        ItemText = FText::FromString(TEXT("21:9"));
                                                        break;
                                                    case EAIMediaImageGenerationAspectRatio::Custom:
                                                        ItemText = FText::FromString(TEXT("Custom"));
                                                        break;
                                                    case EAIMediaImageGenerationAspectRatio::Square:
                                                    default:
                                                        ItemText = FText::FromString(TEXT("1:1"));
                                                        break;
                                                    }
                                                }

                                                return SNew(SHorizontalBox)
                                                    + SHorizontalBox::Slot()
                                                    .AutoWidth()
                                                    .VAlign(VAlign_Center)
                                                    [
                                                        SNew(STextBlock)
                                                        .Text(ItemText)
                                                    ]
                                                    + SHorizontalBox::Slot()
                                                    .FillWidth(1.f)
                                                    [
                                                        SNew(SSpacer)
                                                    ]
                                                    + SHorizontalBox::Slot()
                                                    .AutoWidth()
                                                    .VAlign(VAlign_Center)
                                                    .Padding(10.f, 0.f, 6.f, 0.f)
                                                    [
                                                        SNew(SBox)
                                                        .WidthOverride(40.f)
                                                        .HeightOverride(32.f)
                                                        .HAlign(HAlign_Center)
                                                        .VAlign(VAlign_Center)
                                                        [
                                                            SNew(SBox)
                                                            .WidthOverride_Lambda([this, AspectRatio]()
                                                            {
                                                                return GetImageGenerationAspectRatioPreviewSize(AspectRatio).X;
                                                            })
                                                            .HeightOverride_Lambda([this, AspectRatio]()
                                                            {
                                                                return GetImageGenerationAspectRatioPreviewSize(AspectRatio).Y;
                                                            })
                                                            [
                                                                SNew(SBorder)
                                                                .BorderImage(GetAspectRatioOutlineBrush())
                                                                .Padding(0.f)
                                                            ]
                                                        ]
                                                    ];
                                            })
                                            [
                                                SNew(SHorizontalBox)
                                                + SHorizontalBox::Slot()
                                                .AutoWidth()
                                                .VAlign(VAlign_Center)
                                                [
                                                    SNew(STextBlock)
                                                    .Text(this, &SAIMediaGraphNode::GetImageGenerationAspectRatioLabel)
                                                ]
                                                + SHorizontalBox::Slot()
                                                .FillWidth(1.f)
                                                [
                                                    SNew(SSpacer)
                                                ]
                                                + SHorizontalBox::Slot()
                                                .AutoWidth()
                                                .VAlign(VAlign_Center)
                                                .Padding(10.f, 0.f, 6.f, 0.f)
                                                [
                                                    SNew(SBox)
                                                    .WidthOverride(40.f)
                                                    .HeightOverride(32.f)
                                                    .HAlign(HAlign_Center)
                                                    .VAlign(VAlign_Center)
                                                    [
                                                        SNew(SBox)
                                                        .WidthOverride_Lambda([this]()
                                                        {
                                                            return GetImageGenerationAspectRatioPreviewSize(GetImageGenerationAspectRatio()).X;
                                                        })
                                                        .HeightOverride_Lambda([this]()
                                                        {
                                                            return GetImageGenerationAspectRatioPreviewSize(GetImageGenerationAspectRatio()).Y;
                                                        })
                                                        [
                                                            SNew(SBorder)
                                                            .BorderImage(GetAspectRatioOutlineBrush())
                                                            .Padding(0.f)
                                                        ]
                                                    ]
                                                ]
                                            ]
                                        ]
                                        + SHorizontalBox::Slot()
                                        .AutoWidth()
                                        .Padding(8.f, 0.f, 0.f, 0.f)
                                        .VAlign(VAlign_Center)
                                        [
                                            SNew(SBox)
                                            .WidthOverride(108.f)
                                            .HeightOverride(32.f)
                                            .VAlign(VAlign_Center)
                                            [
                                                SNew(SNumericEntryBox<int32>)
                                                .AllowSpin(false)
                                                .MinValue(64)
                                                .MinDesiredValueWidth(58.f)
                                                .LabelVAlign(VAlign_Center)
                                                .LabelPadding(FMargin(0.f, 0.f, 4.f, 0.f))
                                                .Label()
                                                [
                                                    SNew(STextBlock)
                                                    .Text(FText::FromString(TEXT("W")))
                                                ]
                                                .Value(this, &SAIMediaGraphNode::GetImageGenerationWidth)
                                                .OnValueChanged(this, &SAIMediaGraphNode::HandleImageGenerationWidthChanged)
                                                .OnValueCommitted(this, &SAIMediaGraphNode::HandleImageGenerationWidthCommitted)
                                            ]
                                        ]
                                        + SHorizontalBox::Slot()
                                        .AutoWidth()
                                        .Padding(6.f, 0.f, 0.f, 0.f)
                                        .VAlign(VAlign_Center)
                                        [
                                            SNew(SBox)
                                            .WidthOverride(108.f)
                                            .HeightOverride(32.f)
                                            .VAlign(VAlign_Center)
                                            [
                                                SNew(SNumericEntryBox<int32>)
                                                .AllowSpin(false)
                                                .MinValue(64)
                                                .MinDesiredValueWidth(58.f)
                                                .LabelVAlign(VAlign_Center)
                                                .LabelPadding(FMargin(0.f, 0.f, 4.f, 0.f))
                                                .Label()
                                                [
                                                    SNew(STextBlock)
                                                    .Text(FText::FromString(TEXT("H")))
                                                ]
                                                .Value(this, &SAIMediaGraphNode::GetImageGenerationHeight)
                                                .OnValueChanged(this, &SAIMediaGraphNode::HandleImageGenerationHeightChanged)
                                                .OnValueCommitted(this, &SAIMediaGraphNode::HandleImageGenerationHeightCommitted)
                                            ]
                                        ]
                                ]
                            ]
                            + SVerticalBox::Slot()
                            .AutoHeight()
                            .Padding(0.f, 8.f, 0.f, 0.f)
                            [
                                SNew(SHorizontalBox)
                                + SHorizontalBox::Slot()
                                .AutoWidth()
                                .VAlign(VAlign_Center)
                                [
                                    SNew(STextBlock)
                                    .Text(FText::FromString(TEXT("Count")))
                                ]
                                + SHorizontalBox::Slot()
                                .FillWidth(1.f)
                                .Padding(8.f, 0.f, 0.f, 0.f)
                                [
                                    SNew(SComboBox<TSharedPtr<int32>>)
                                    .OptionsSource(&ImageGenerationImageCountOptions)
                                    .OnSelectionChanged(this, &SAIMediaGraphNode::HandleImageGenerationImageCountSelectionChanged)
                                    .OnGenerateWidget_Lambda([](TSharedPtr<int32> Item)
                                    {
                                        const int32 Count = Item.IsValid() ? *Item : 1;
                                        return SNew(STextBlock).Text(FText::AsNumber(Count));
                                    })
                                    [
                                        SNew(STextBlock)
                                        .Text(this, &SAIMediaGraphNode::GetImageGenerationImageCountLabel)
                                    ]
                                ]
                            ]
                        ]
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
                .Visibility(this, &SAIMediaGraphNode::GetSnapshotSelectorVisibility)
                [
                    SNew(SVerticalBox)
                    + SVerticalBox::Slot()
                    .AutoHeight()
                    [
                        SNew(STextBlock)
                        .Text(FText::FromString(TEXT("Snapshot Source")))
                    ]
                    + SVerticalBox::Slot()
                    .AutoHeight()
                    .Padding(0.f, 4.f, 0.f, 0.f)
                    [
                        SNew(SAIMediaPreviewViewport)
                        .PreviewHeight(90.f)
                        .ShowCaption(true)
                        .ShowExpandButton(false)
                        .ShowPlaybackControls(true)
                        .FrameSelectionOnly(true)
                        .PreviewKind(TAttribute<EAIMediaPreviewMediaKind>::CreateLambda([SnapshotMediaNode, SnapshotPreviewAccessor]()
                        {
                            if (const UAIMediaMediaIONode* MediaNode = SnapshotMediaNode.Get())
                            {
                                return SnapshotPreviewAccessor->Get().PreviewData.Kind;
                            }
                            return EAIMediaPreviewMediaKind::None;
                        }))
                        .PreviewFilePath(TAttribute<FString>::CreateLambda([SnapshotMediaNode, SnapshotPreviewAccessor]()
                        {
                            if (const UAIMediaMediaIONode* MediaNode = SnapshotMediaNode.Get())
                            {
                                return SnapshotPreviewAccessor->Get().PreviewData.FilePath;
                            }
                            return FString();
                        }))
                        .PreviewPosterFilePath(TAttribute<FString>::CreateLambda([SnapshotMediaNode, SnapshotPreviewAccessor]()
                        {
                            if (const UAIMediaMediaIONode* MediaNode = SnapshotMediaNode.Get())
                            {
                                return SnapshotPreviewAccessor->Get().PreviewData.PosterFilePath;
                            }
                            return FString();
                        }))
                        .OutputPath(TAttribute<FString>::CreateLambda([SnapshotMediaNode, SnapshotPreviewAccessor]()
                        {
                            if (const UAIMediaMediaIONode* MediaNode = SnapshotMediaNode.Get())
                            {
                                return SnapshotPreviewAccessor->Get().PreviewData.OutputPath;
                            }
                            return FString();
                        }))
                        .PreviewSequenceFiles(TAttribute<TArray<FString>>::CreateLambda([SnapshotMediaNode, SnapshotPreviewAccessor]()
                        {
                            if (const UAIMediaMediaIONode* MediaNode = SnapshotMediaNode.Get())
                            {
                                return SnapshotPreviewAccessor->Get().PreviewData.SequenceFiles;
                            }
                            return TArray<FString>{};
                        }))
                        .PreviewFrameIndex(TAttribute<int32>::CreateLambda([SnapshotMediaNode]()
                        {
                            if (const UAIMediaMediaIONode* MediaNode = SnapshotMediaNode.Get())
                            {
                                return FMath::Max(0, MediaNode->SnapshotFrameIndex);
                            }
                            return 0;
                        }))
                        .VideoFrameRate(TAttribute<double>::CreateLambda([SnapshotMediaNode, SnapshotPreviewAccessor]()
                        {
                            double Value = 0.0;
                            return TryParseMetadataDouble(SnapshotPreviewAccessor->Get().Metadata, TEXT("frame_rate"), Value) ? Value : 0.0;
                        }))
                        .VideoDurationSeconds(TAttribute<double>::CreateLambda([SnapshotMediaNode, SnapshotPreviewAccessor]()
                        {
                            double Value = 0.0;
                            return TryParseMetadataDouble(SnapshotPreviewAccessor->Get().Metadata, TEXT("duration_seconds"), Value) ? Value : 0.0;
                        }))
                        .PreviewUpdatedAt(TAttribute<FDateTime>::CreateLambda([SnapshotMediaNode, SnapshotPreviewAccessor]()
                        {
                            if (const UAIMediaMediaIONode* MediaNode = SnapshotMediaNode.Get())
                            {
                                return SnapshotPreviewAccessor->Get().PreviewData.UpdatedAt;
                            }
                            return FDateTime::MinValue();
                        }))
                        .NodeId(TAttribute<FGuid>::CreateLambda([SnapshotMediaNode]()
                        {
                            if (const UAIMediaMediaIONode* MediaNode = SnapshotMediaNode.Get())
                            {
                                return MediaNode->NodeGuid;
                            }
                            return FGuid();
                        }))
                        .OnPreviewFrameIndexChanged(FAIMediaOnPreviewFrameIndexChanged::CreateLambda([SnapshotMediaNode](int32 NewFrameIndex)
                        {
                            if (UAIMediaMediaIONode* MediaNode = SnapshotMediaNode.Get())
                            {
                                UpdateSnapshotFrameSelection(MediaNode, NewFrameIndex, false);
                            }
                        }))
                        .OnPreviewFrameIndexCommitted(FAIMediaOnPreviewFrameIndexCommitted::CreateLambda([SnapshotMediaNode](int32 NewFrameIndex)
                        {
                            if (UAIMediaMediaIONode* MediaNode = SnapshotMediaNode.Get())
                            {
                                UpdateSnapshotFrameSelection(MediaNode, NewFrameIndex, true);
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
           Node->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Running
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

EVisibility SAIMediaGraphNode::GetImageGenerationControlsVisibility() const
{
    return GetImageGenerationNode() ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAIMediaGraphNode::GetImageGenerationReferencesVisibility() const
{
    const UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode();
    if (!ImageGenerationNode || ImageGenerationNode->Operation != EAIMediaImageGenerationOperation::ImageToImage)
    {
        return EVisibility::Collapsed;
    }

    return GetImageGenerationReferenceText().IsEmpty()
        ? EVisibility::Collapsed
        : EVisibility::Visible;
}

EVisibility SAIMediaGraphNode::GetSnapshotSelectorVisibility() const
{
    const UAIMediaMediaIONode* MediaNode = GetMediaIONode();
    if (!MediaNode || MediaNode->Operation != EAIMediaMediaIOOperation::SnapshotFrame)
    {
        return EVisibility::Collapsed;
    }

    return EVisibility::Visible;
}

EVisibility SAIMediaGraphNode::GetRunButtonVisibility() const
{
    if (const UAIMediaGraphNode* Node = GetAIMediaNode())
    {
        return (Node->IsRealtimeNode() || Node->IsSourceNode()) ? EVisibility::Collapsed : EVisibility::Visible;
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

FOptionalSize SAIMediaGraphNode::GetNodeMinDesiredWidth() const
{
    return GetImageGenerationNode()
        ? FOptionalSize(380.f)
        : FOptionalSize();
}

FOptionalSize SAIMediaGraphNode::GetNodeWidthOverride() const
{
    return GetImageGenerationNode()
        ? FOptionalSize(392.f)
        : FOptionalSize();
}

EAIMediaImageGenerationOperation SAIMediaGraphNode::GetImageGenerationOperation() const
{
    if (const UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode())
    {
        return ImageGenerationNode->Operation;
    }

    return EAIMediaImageGenerationOperation::TextToImage;
}

void SAIMediaGraphNode::HandleImageGenerationOperationChanged(EAIMediaImageGenerationOperation NewOperation)
{
    UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode();
    if (!ImageGenerationNode || ImageGenerationNode->Operation == NewOperation)
    {
        return;
    }

    ImageGenerationNode->Modify();
    if (UAIMediaWorkflowAsset* WorkflowAsset = ImageGenerationNode->GetTypedOuter<UAIMediaWorkflowAsset>())
    {
        WorkflowAsset->Modify();
    }

    ImageGenerationNode->Operation = NewOperation;
    MarkNodeConfigurationDirty(ImageGenerationNode);
    NotifyNodeConfigurationChanged(ImageGenerationNode);
}

FText SAIMediaGraphNode::GetImageGenerationPrompt() const
{
    if (const UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode())
    {
        return FText::FromString(ImageGenerationNode->Prompt);
    }

    return FText::GetEmpty();
}

EAIMediaImageGenerationModel SAIMediaGraphNode::GetImageGenerationModel() const
{
    if (const UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode())
    {
        return ImageGenerationNode->Model;
    }

    return EAIMediaImageGenerationModel::ProjectDefault;
}

FText SAIMediaGraphNode::GetImageGenerationModelLabel() const
{
    switch (GetImageGenerationModel())
    {
    case EAIMediaImageGenerationModel::GPTimage2Pro:
        return FText::FromString(TEXT("GPTimage2Pro"));
    case EAIMediaImageGenerationModel::BananaPro:
        return FText::FromString(TEXT("bananaPro"));
    case EAIMediaImageGenerationModel::Banana2:
        return FText::FromString(TEXT("banana2"));
    case EAIMediaImageGenerationModel::ProjectDefault:
    default:
        return FText::FromString(TEXT("GPTimage2"));
    }
}

void SAIMediaGraphNode::HandleImageGenerationModelSelectionChanged(TSharedPtr<EAIMediaImageGenerationModel> NewSelection, ESelectInfo::Type)
{
    if (NewSelection.IsValid())
    {
        HandleImageGenerationModelChanged(*NewSelection);
    }
}

void SAIMediaGraphNode::HandleImageGenerationModelChanged(EAIMediaImageGenerationModel NewModel)
{
    UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode();
    if (!ImageGenerationNode || ImageGenerationNode->Model == NewModel)
    {
        return;
    }

    ImageGenerationNode->Modify();
    if (UAIMediaWorkflowAsset* WorkflowAsset = ImageGenerationNode->GetTypedOuter<UAIMediaWorkflowAsset>())
    {
        WorkflowAsset->Modify();
    }

    ImageGenerationNode->Model = NewModel;
    MarkNodeConfigurationDirty(ImageGenerationNode);
    NotifyNodeConfigurationChanged(ImageGenerationNode);
}

void SAIMediaGraphNode::HandleImageGenerationPromptChanged(const FText& NewText)
{
    UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode();
    if (!ImageGenerationNode)
    {
        return;
    }

    const FString NewPrompt = NewText.ToString();
    if (ImageGenerationNode->Prompt == NewPrompt)
    {
        return;
    }

    ImageGenerationNode->Prompt = NewPrompt;
    MarkNodeConfigurationDirty(ImageGenerationNode);
}

EAIMediaImageGenerationAspectRatio SAIMediaGraphNode::GetImageGenerationAspectRatio() const
{
    if (const UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode())
    {
        return ImageGenerationNode->AspectRatio;
    }

    return EAIMediaImageGenerationAspectRatio::Square;
}

FText SAIMediaGraphNode::GetImageGenerationAspectRatioLabel() const
{
    switch (GetImageGenerationAspectRatio())
    {
    case EAIMediaImageGenerationAspectRatio::Landscape3x2:
        return FText::FromString(TEXT("3:2"));
    case EAIMediaImageGenerationAspectRatio::Portrait2x3:
        return FText::FromString(TEXT("2:3"));
    case EAIMediaImageGenerationAspectRatio::Landscape16x9:
        return FText::FromString(TEXT("16:9"));
    case EAIMediaImageGenerationAspectRatio::Portrait9x16:
        return FText::FromString(TEXT("9:16"));
    case EAIMediaImageGenerationAspectRatio::Landscape4x3:
        return FText::FromString(TEXT("4:3"));
    case EAIMediaImageGenerationAspectRatio::Portrait3x4:
        return FText::FromString(TEXT("3:4"));
    case EAIMediaImageGenerationAspectRatio::Ultrawide21x9:
        return FText::FromString(TEXT("21:9"));
    case EAIMediaImageGenerationAspectRatio::Custom:
        return FText::FromString(TEXT("Custom"));
    case EAIMediaImageGenerationAspectRatio::Square:
    default:
        return FText::FromString(TEXT("1:1"));
    }
}

FVector2D SAIMediaGraphNode::GetImageGenerationAspectRatioPreviewSize(EAIMediaImageGenerationAspectRatio AspectRatio) const
{
    switch (AspectRatio)
    {
    case EAIMediaImageGenerationAspectRatio::Landscape3x2:
        return FVector2D(30.f, 20.f);
    case EAIMediaImageGenerationAspectRatio::Portrait2x3:
        return FVector2D(18.f, 27.f);
    case EAIMediaImageGenerationAspectRatio::Landscape16x9:
        return FVector2D(32.f, 18.f);
    case EAIMediaImageGenerationAspectRatio::Portrait9x16:
        return FVector2D(18.f, 32.f);
    case EAIMediaImageGenerationAspectRatio::Landscape4x3:
        return FVector2D(28.f, 21.f);
    case EAIMediaImageGenerationAspectRatio::Portrait3x4:
        return FVector2D(21.f, 28.f);
    case EAIMediaImageGenerationAspectRatio::Ultrawide21x9:
        return FVector2D(34.f, 15.f);
    case EAIMediaImageGenerationAspectRatio::Custom:
        return FVector2D(22.f, 22.f);
    case EAIMediaImageGenerationAspectRatio::Square:
    default:
        return FVector2D(22.f, 22.f);
    }
}

void SAIMediaGraphNode::HandleImageGenerationAspectRatioSelectionChanged(TSharedPtr<EAIMediaImageGenerationAspectRatio> NewSelection, ESelectInfo::Type)
{
    if (NewSelection.IsValid())
    {
        HandleImageGenerationAspectRatioChanged(*NewSelection);
    }
}

void SAIMediaGraphNode::HandleImageGenerationAspectRatioChanged(EAIMediaImageGenerationAspectRatio NewAspectRatio)
{
    UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode();
    if (!ImageGenerationNode || ImageGenerationNode->AspectRatio == NewAspectRatio)
    {
        return;
    }

    ImageGenerationNode->Modify();
    if (UAIMediaWorkflowAsset* WorkflowAsset = ImageGenerationNode->GetTypedOuter<UAIMediaWorkflowAsset>())
    {
        WorkflowAsset->Modify();
    }

    ImageGenerationNode->AspectRatio = NewAspectRatio;
    if (NewAspectRatio != EAIMediaImageGenerationAspectRatio::Custom)
    {
        ImageGenerationNode->OutputResolution = UAIMediaImageGenerationNode::GetDefaultResolutionForAspectRatio(NewAspectRatio);
    }

    MarkNodeConfigurationDirty(ImageGenerationNode);
    NotifyNodeConfigurationChanged(ImageGenerationNode);
}

TOptional<int32> SAIMediaGraphNode::GetImageGenerationImageCount() const
{
    if (const UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode())
    {
        return FMath::Clamp(ImageGenerationNode->ImageCount, 1, 4);
    }

    return TOptional<int32>();
}

FText SAIMediaGraphNode::GetImageGenerationImageCountLabel() const
{
    return FText::AsNumber(GetImageGenerationImageCount().Get(1));
}

void SAIMediaGraphNode::HandleImageGenerationImageCountSelectionChanged(TSharedPtr<int32> NewSelection, ESelectInfo::Type)
{
    if (NewSelection.IsValid())
    {
        HandleImageGenerationImageCountChanged(*NewSelection);
    }
}

void SAIMediaGraphNode::HandleImageGenerationImageCountChanged(int32 NewCount)
{
    UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode();
    if (!ImageGenerationNode)
    {
        return;
    }

    const int32 ClampedCount = FMath::Clamp(NewCount, 1, 4);
    if (ImageGenerationNode->ImageCount == ClampedCount)
    {
        return;
    }

    ImageGenerationNode->Modify();
    if (UAIMediaWorkflowAsset* WorkflowAsset = ImageGenerationNode->GetTypedOuter<UAIMediaWorkflowAsset>())
    {
        WorkflowAsset->Modify();
    }

    ImageGenerationNode->ImageCount = ClampedCount;
    ImageGenerationNode->RebuildPinsPreservingLinks();
    MarkNodeConfigurationDirty(ImageGenerationNode);
    NotifyNodeConfigurationChanged(ImageGenerationNode);
}

TOptional<int32> SAIMediaGraphNode::GetImageGenerationWidth() const
{
    if (const UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode())
    {
        return ImageGenerationNode->OutputResolution.X;
    }

    return TOptional<int32>();
}

TOptional<int32> SAIMediaGraphNode::GetImageGenerationHeight() const
{
    if (const UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode())
    {
        return ImageGenerationNode->OutputResolution.Y;
    }

    return TOptional<int32>();
}

void SAIMediaGraphNode::HandleImageGenerationWidthChanged(int32 NewValue)
{
    UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode();
    if (!ImageGenerationNode)
    {
        return;
    }

    const int32 ClampedValue = FMath::Max(64, NewValue);
    if (ImageGenerationNode->OutputResolution.X == ClampedValue
        && ImageGenerationNode->AspectRatio == EAIMediaImageGenerationAspectRatio::Custom)
    {
        return;
    }

    ImageGenerationNode->OutputResolution.X = ClampedValue;
    ImageGenerationNode->AspectRatio = EAIMediaImageGenerationAspectRatio::Custom;
    MarkNodeConfigurationDirty(ImageGenerationNode);
}

void SAIMediaGraphNode::HandleImageGenerationWidthCommitted(int32 NewValue, ETextCommit::Type)
{
    HandleImageGenerationWidthChanged(NewValue);
    if (UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode())
    {
        ImageGenerationNode->Modify();
        if (UAIMediaWorkflowAsset* WorkflowAsset = ImageGenerationNode->GetTypedOuter<UAIMediaWorkflowAsset>())
        {
            WorkflowAsset->Modify();
        }

        NotifyNodeConfigurationChanged(ImageGenerationNode);
    }
}

void SAIMediaGraphNode::HandleImageGenerationHeightChanged(int32 NewValue)
{
    UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode();
    if (!ImageGenerationNode)
    {
        return;
    }

    const int32 ClampedValue = FMath::Max(64, NewValue);
    if (ImageGenerationNode->OutputResolution.Y == ClampedValue
        && ImageGenerationNode->AspectRatio == EAIMediaImageGenerationAspectRatio::Custom)
    {
        return;
    }

    ImageGenerationNode->OutputResolution.Y = ClampedValue;
    ImageGenerationNode->AspectRatio = EAIMediaImageGenerationAspectRatio::Custom;
    MarkNodeConfigurationDirty(ImageGenerationNode);
}

void SAIMediaGraphNode::HandleImageGenerationHeightCommitted(int32 NewValue, ETextCommit::Type)
{
    HandleImageGenerationHeightChanged(NewValue);
    if (UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode())
    {
        ImageGenerationNode->Modify();
        if (UAIMediaWorkflowAsset* WorkflowAsset = ImageGenerationNode->GetTypedOuter<UAIMediaWorkflowAsset>())
        {
            WorkflowAsset->Modify();
        }

        NotifyNodeConfigurationChanged(ImageGenerationNode);
    }
}

FText SAIMediaGraphNode::GetImageGenerationReferenceText() const
{
    const UAIMediaImageGenerationNode* ImageGenerationNode = GetImageGenerationNode();
    if (!ImageGenerationNode)
    {
        return FText::GetEmpty();
    }

    TArray<FString> ReferenceLines;
    TSet<FGuid> AddedNodeIds;
    int32 ReferenceIndex = 0;

    for (const UEdGraphPin* Pin : ImageGenerationNode->Pins)
    {
        if (!Pin || Pin->Direction != EGPD_Input || Pin->PinName != TEXT("Source"))
        {
            continue;
        }

        for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
        {
            const UAIMediaGraphNode* SourceNode = LinkedPin ? Cast<UAIMediaGraphNode>(LinkedPin->GetOwningNode()) : nullptr;
            if (!SourceNode || AddedNodeIds.Contains(SourceNode->NodeGuid))
            {
                continue;
            }

            AddedNodeIds.Add(SourceNode->NodeGuid);
            ++ReferenceIndex;

            const FAIMediaResolvedPreviewData PreviewData = GetNodePreviewData(SourceNode);
            FString DisplayLabel;
            if (!PreviewData.FilePath.IsEmpty())
            {
                DisplayLabel = FPaths::GetCleanFilename(PreviewData.FilePath);
            }
            else if (PreviewData.SequenceFiles.Num() > 0)
            {
                DisplayLabel = FPaths::GetCleanFilename(PreviewData.SequenceFiles[0]);
            }

            if (DisplayLabel.IsEmpty())
            {
                DisplayLabel = SourceNode->GetNodeTitle(ENodeTitleType::ListView).ToString();
            }

            ReferenceLines.Add(FString::Printf(TEXT("@%d %s"), ReferenceIndex, DisplayLabel.IsEmpty() ? TEXT("Input") : *DisplayLabel));
        }
    }

    return ReferenceLines.IsEmpty()
        ? FText::GetEmpty()
        : FText::FromString(FString::Join(ReferenceLines, TEXT("\n")));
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

UAIMediaImageGenerationNode* SAIMediaGraphNode::GetImageGenerationNode() const
{
    return Cast<UAIMediaImageGenerationNode>(GraphNode);
}

UAIMediaMediaIONode* SAIMediaGraphNode::GetMediaIONode() const
{
    return Cast<UAIMediaMediaIONode>(GraphNode);
}

UAIMediaUtilityNode* SAIMediaGraphNode::GetUtilityNode() const
{
    return Cast<UAIMediaUtilityNode>(GraphNode);
}
