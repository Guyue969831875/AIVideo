#pragma once

#include "CoreMinimal.h"
#include "AIMediaTypes.h"
#include "EdGraph/EdGraphNode.h"
#include "AIMediaGraphNode.generated.h"

UCLASS(Abstract)
class AIMEDIARUNTIME_API UAIMediaGraphNode : public UEdGraphNode
{
    GENERATED_BODY()

public:
    UAIMediaGraphNode();

    virtual void AllocateDefaultPins() override;
    virtual bool CanUserDeleteNode() const override;
    virtual bool CanDuplicateNode() const override;
    virtual FText GetNodeTitle(ENodeTitleType::Type TitleType) const override;
    virtual FLinearColor GetNodeTitleColor() const override;
    virtual FText GetTooltipText() const override;
    virtual void PrepareForCopying() override;
    virtual void PostPlacedNewNode() override;
    virtual void PinConnectionListChanged(UEdGraphPin* Pin) override;

    UPROPERTY(EditAnywhere, Category = "Node")
    FString DisplayLabel;

    UPROPERTY(VisibleAnywhere, Category = "Execution")
    FAIMediaNodeProgressInfo ProgressInfo;

    virtual FText GetDisplayTitle() const PURE_VIRTUAL(UAIMediaGraphNode::GetDisplayTitle, return FText::GetEmpty(););
    virtual FLinearColor GetDisplayColor() const { return FLinearColor(0.12f, 0.12f, 0.12f); }
    virtual bool IsLongRunningNode() const { return true; }
    virtual bool IsRealtimeNode() const { return false; }
    virtual bool IsSourceNode() const { return false; }
    virtual void ConfigureFromTemplate(const FName& TemplateName) {}

    virtual void BuildPins();
    UEdGraphPin* CreateInputPin(const FName& PinName, EAIMediaDataType DataType);
    UEdGraphPin* CreateOutputPin(const FName& PinName, EAIMediaDataType DataType);

    void ResetExecutionState();
    void ApplyProgress(const FAIMediaNodeProgressInfo& InProgress);
    void ClearPreviewState();

    static FName DataTypeToPinCategory(EAIMediaDataType DataType);
    static EAIMediaDataType PinCategoryToDataType(const FName& PinCategory);
};
