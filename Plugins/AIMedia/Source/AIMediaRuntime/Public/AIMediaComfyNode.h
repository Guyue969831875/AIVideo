#pragma once

#include "CoreMinimal.h"
#include "AIMediaGraphNode.h"
#include "AIMediaComfyNode.generated.h"

UCLASS()
class AIMEDIARUNTIME_API UAIMediaComfyNode : public UAIMediaGraphNode
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere, Category = "ComfyUI")
    EAIMediaComfyOperation Operation = EAIMediaComfyOperation::LoadWorkflow;

    UPROPERTY(EditAnywhere, Category = "ComfyUI")
    FFilePath WorkflowJsonFile;

    UPROPERTY(EditAnywhere, Category = "ComfyUI")
    TMap<FString, FString> ParameterOverrides;

    UPROPERTY(EditAnywhere, Category = "ComfyUI|Input")
    FString InputMediaOverridePath = TEXT("ai_media_input");

    UPROPERTY(EditAnywhere, Category = "ComfyUI|Input")
    bool bCopyInputMediaToComfyInputDirectory = true;

    UPROPERTY(EditAnywhere, Category = "ComfyUI|Input")
    bool bInjectAbsoluteInputPath = false;

    UPROPERTY(EditAnywhere, Category = "ComfyUI|Input")
    FString SecondaryInputMediaOverridePath;

    UPROPERTY(EditAnywhere, Category = "ComfyUI|Input")
    FString SecondaryInputMetadataKey = TEXT("poster_frame_path");

    UPROPERTY(EditAnywhere, Category = "ComfyUI")
    FString ResultSubfolder;

    virtual FText GetDisplayTitle() const override;
    virtual FLinearColor GetDisplayColor() const override;
    virtual void BuildPins() override;
    virtual void ConfigureFromTemplate(const FName& TemplateName) override;
};
