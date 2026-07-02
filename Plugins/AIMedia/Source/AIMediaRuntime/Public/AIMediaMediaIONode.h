#pragma once

#include "CoreMinimal.h"
#include "AIMediaGraphNode.h"
#include "AIMediaMediaIONode.generated.h"

UCLASS()
class AIMEDIARUNTIME_API UAIMediaMediaIONode : public UAIMediaGraphNode
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere, Category = "Media IO")
    EAIMediaMediaIOOperation Operation = EAIMediaMediaIOOperation::ImportImage;

    UPROPERTY(EditAnywhere, Category = "Media IO", meta = (EditCondition = "Operation == EAIMediaMediaIOOperation::ImportImage || Operation == EAIMediaMediaIOOperation::ImportVideo", EditConditionHides))
    FFilePath SourceFile;

    UPROPERTY(EditAnywhere, Category = "Media IO", meta = (EditCondition = "Operation == EAIMediaMediaIOOperation::ImportSequence", EditConditionHides))
    FDirectoryPath SourceDirectory;

    UPROPERTY(EditAnywhere, Category = "Media IO", meta = (EditCondition = "Operation == EAIMediaMediaIOOperation::ExportImage || Operation == EAIMediaMediaIOOperation::ExportSequence || Operation == EAIMediaMediaIOOperation::EncodeVideo || Operation == EAIMediaMediaIOOperation::DecodeVideo", EditConditionHides))
    FDirectoryPath TargetDirectory;

    UPROPERTY(EditAnywhere, Category = "Media IO", meta = (EditCondition = "Operation == EAIMediaMediaIOOperation::EncodeVideo || Operation == EAIMediaMediaIOOperation::DecodeVideo", EditConditionHides))
    FString OutputFileName = TEXT("output");

    UPROPERTY(EditAnywhere, Category = "Media IO", meta = (EditCondition = "Operation == EAIMediaMediaIOOperation::ImportSequence", EditConditionHides))
    FString SequenceWildcard = TEXT("*.png");

    UPROPERTY(EditAnywhere, Category = "Media IO|Encode", meta = (EditCondition = "Operation == EAIMediaMediaIOOperation::EncodeVideo", EditConditionHides))
    FAIMediaVideoEncodeSettings VideoEncodeSettings;

    virtual FText GetDisplayTitle() const override;
    virtual FLinearColor GetDisplayColor() const override;
    virtual bool IsRealtimeNode() const override;
    virtual void BuildPins() override;
    virtual void ConfigureFromTemplate(const FName& TemplateName) override;
};
