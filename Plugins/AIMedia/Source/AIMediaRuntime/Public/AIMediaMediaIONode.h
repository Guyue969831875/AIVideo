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

    UPROPERTY(EditAnywhere, Category = "Media IO", meta = (EditCondition = "Operation == EAIMediaMediaIOOperation::ExportImage || Operation == EAIMediaMediaIOOperation::ExportSequence || Operation == EAIMediaMediaIOOperation::EncodeVideo || Operation == EAIMediaMediaIOOperation::DecodeVideo || Operation == EAIMediaMediaIOOperation::SnapshotFrame", EditConditionHides))
    FDirectoryPath TargetDirectory;

    UPROPERTY(EditAnywhere, Category = "Media IO", meta = (EditCondition = "Operation == EAIMediaMediaIOOperation::EncodeVideo || Operation == EAIMediaMediaIOOperation::DecodeVideo || Operation == EAIMediaMediaIOOperation::SnapshotFrame", EditConditionHides))
    FString OutputFileName = TEXT("output");

    UPROPERTY(EditAnywhere, Category = "Media IO", meta = (EditCondition = "Operation == EAIMediaMediaIOOperation::ImportSequence", EditConditionHides))
    FString SequenceWildcard = TEXT("*.png");

    UPROPERTY(EditAnywhere, Category = "Media IO|Encode", meta = (EditCondition = "Operation == EAIMediaMediaIOOperation::EncodeVideo", EditConditionHides))
    FAIMediaVideoEncodeSettings VideoEncodeSettings;

    UPROPERTY(EditAnywhere, Category = "Media IO|Snapshot", meta = (EditCondition = "Operation == EAIMediaMediaIOOperation::SnapshotFrame", EditConditionHides, ClampMin = "0", UIMin = "0"))
    int32 SnapshotFrameIndex = 0;

    UPROPERTY(Transient)
    bool bSnapshotPreviewScrubbing = false;

    UPROPERTY(Transient)
    int32 SnapshotPreviewFrameIndex = INDEX_NONE;

    virtual FText GetDisplayTitle() const override;
    virtual FLinearColor GetDisplayColor() const override;
    virtual bool IsRealtimeNode() const override;
    virtual bool IsSourceNode() const override;
    bool IsImportOperation() const;
    virtual void BuildPins() override;
    virtual void ConfigureFromTemplate(const FName& TemplateName) override;
};
