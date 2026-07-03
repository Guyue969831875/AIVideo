#pragma once

#include "CoreMinimal.h"
#include "AIMediaGraphNode.h"
#include "AIMediaImageGenerationNode.generated.h"

UCLASS()
class AIMEDIARUNTIME_API UAIMediaImageGenerationNode : public UAIMediaGraphNode
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere, Category = "Image Generation")
    EAIMediaImageGenerationOperation Operation = EAIMediaImageGenerationOperation::TextToImage;

    UPROPERTY(EditAnywhere, Category = "Image Generation", meta = (MultiLine = "true"))
    FString Prompt;

    UPROPERTY(EditAnywhere, Category = "Image Generation")
    EAIMediaImageGenerationAspectRatio AspectRatio = EAIMediaImageGenerationAspectRatio::Square;

    UPROPERTY(EditAnywhere, Category = "Image Generation")
    EAIMediaImageGenerationModel Model = EAIMediaImageGenerationModel::ProjectDefault;

    UPROPERTY(EditAnywhere, Category = "Image Generation", meta = (ClampMin = "64", UIMin = "64"))
    FIntPoint OutputResolution = FIntPoint(1024, 1024);

    UPROPERTY(EditAnywhere, Category = "Image Generation", meta = (ClampMin = "1", ClampMax = "4", UIMin = "1", UIMax = "4"))
    int32 ImageCount = 1;

    UPROPERTY(EditAnywhere, Category = "Image Generation")
    FDirectoryPath TargetDirectory;

    UPROPERTY(EditAnywhere, Category = "Image Generation")
    FString OutputFileName = TEXT("generated");

    virtual FText GetDisplayTitle() const override;
    virtual FLinearColor GetDisplayColor() const override;
    virtual void BuildPins() override;
    virtual void ConfigureFromTemplate(const FName& TemplateName) override;
    void RebuildPinsPreservingLinks();

    static FIntPoint GetDefaultResolutionForAspectRatio(EAIMediaImageGenerationAspectRatio InAspectRatio);
};
