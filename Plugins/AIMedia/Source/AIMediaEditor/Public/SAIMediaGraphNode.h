#pragma once

#include "CoreMinimal.h"
#include "SGraphNode.h"
#include "Styling/SlateBrush.h"

class UAIMediaGraphNode;
class UAIMediaUtilityNode;

class SAIMediaGraphNode final : public SGraphNode
{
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
    EVisibility GetRunButtonVisibility() const;
    EVisibility GetRealtimeIndicatorVisibility() const;
    FReply HandleRunNodeClicked() const;

    UAIMediaGraphNode* GetAIMediaNode() const;
    UAIMediaUtilityNode* GetUtilityNode() const;
};
