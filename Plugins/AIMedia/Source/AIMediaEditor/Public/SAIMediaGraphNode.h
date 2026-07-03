#pragma once

#include "AIMediaTypes.h"
#include "CoreMinimal.h"
#include "SGraphNode.h"
#include "Styling/SlateBrush.h"

class UAIMediaGraphNode;
class UAIMediaImageGenerationNode;
class UAIMediaUtilityNode;
template<typename OptionType>
class SComboBox;

class SAIMediaGraphNode final : public SGraphNode
{
    SLATE_DECLARE_WIDGET(SAIMediaGraphNode, SGraphNode)

public:
    SLATE_BEGIN_ARGS(SAIMediaGraphNode) {}
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs, UAIMediaGraphNode* InNode);

    virtual void UpdateGraphNode() override;
    virtual void AddPin(const TSharedRef<SGraphPin>& PinToAdd) override;

private:
    const FSlateBrush* GetStatusBrush() const;
    FSlateColor GetStatusColor() const;
    TOptional<float> GetProgressValue() const;
    EVisibility GetProgressVisibility() const;
    FText GetProgressText() const;
    FText GetStatusText() const;
    FText GetErrorText() const;
    FText GetErrorTooltipText() const;
    EVisibility GetErrorVisibility() const;
    EVisibility GetPreviewVisibility() const;
    EVisibility GetCompareVisibility() const;
    EVisibility GetImageGenerationControlsVisibility() const;
    EVisibility GetImageGenerationReferencesVisibility() const;
    EVisibility GetSnapshotSelectorVisibility() const;
    EVisibility GetRunButtonVisibility() const;
    EVisibility GetRealtimeIndicatorVisibility() const;
    FOptionalSize GetNodeMinDesiredWidth() const;
    FOptionalSize GetNodeWidthOverride() const;
    EAIMediaImageGenerationOperation GetImageGenerationOperation() const;
    void HandleImageGenerationOperationChanged(EAIMediaImageGenerationOperation NewOperation);
    FText GetImageGenerationPrompt() const;
    void HandleImageGenerationPromptChanged(const FText& NewText);
    EAIMediaImageGenerationModel GetImageGenerationModel() const;
    FText GetImageGenerationModelLabel() const;
    void HandleImageGenerationModelSelectionChanged(TSharedPtr<EAIMediaImageGenerationModel> NewSelection, ESelectInfo::Type SelectInfo);
    void HandleImageGenerationModelChanged(EAIMediaImageGenerationModel NewModel);
    EAIMediaImageGenerationAspectRatio GetImageGenerationAspectRatio() const;
    FText GetImageGenerationAspectRatioLabel() const;
    FVector2D GetImageGenerationAspectRatioPreviewSize(EAIMediaImageGenerationAspectRatio AspectRatio) const;
    void HandleImageGenerationAspectRatioSelectionChanged(TSharedPtr<EAIMediaImageGenerationAspectRatio> NewSelection, ESelectInfo::Type SelectInfo);
    void HandleImageGenerationAspectRatioChanged(EAIMediaImageGenerationAspectRatio NewAspectRatio);
    TOptional<int32> GetImageGenerationImageCount() const;
    FText GetImageGenerationImageCountLabel() const;
    void HandleImageGenerationImageCountSelectionChanged(TSharedPtr<int32> NewSelection, ESelectInfo::Type SelectInfo);
    void HandleImageGenerationImageCountChanged(int32 NewCount);
    TOptional<int32> GetImageGenerationWidth() const;
    TOptional<int32> GetImageGenerationHeight() const;
    void HandleImageGenerationWidthChanged(int32 NewValue);
    void HandleImageGenerationWidthCommitted(int32 NewValue, ETextCommit::Type CommitType);
    void HandleImageGenerationHeightChanged(int32 NewValue);
    void HandleImageGenerationHeightCommitted(int32 NewValue, ETextCommit::Type CommitType);
    FText GetImageGenerationReferenceText() const;
    FReply HandleRunNodeClicked() const;

    UAIMediaGraphNode* GetAIMediaNode() const;
    UAIMediaImageGenerationNode* GetImageGenerationNode() const;
    class UAIMediaMediaIONode* GetMediaIONode() const;
    UAIMediaUtilityNode* GetUtilityNode() const;

    TArray<TSharedPtr<EAIMediaImageGenerationModel>> ImageGenerationModelOptions;
    TArray<TSharedPtr<EAIMediaImageGenerationAspectRatio>> ImageGenerationAspectRatioOptions;
    TArray<TSharedPtr<int32>> ImageGenerationImageCountOptions;
};
