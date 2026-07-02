#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "AIMediaTypes.h"
#include "AIMediaEditorBlueprintLibrary.generated.h"

class UAIMediaWorkflowAsset;

UCLASS()
class AIMEDIAEDITOR_API UAIMediaEditorBlueprintLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category = "AI Media Workflow")
    static void ExecuteWorkflowAsset(UAIMediaWorkflowAsset* WorkflowAsset);

    UFUNCTION(BlueprintPure, Category = "AI Media Workflow")
    static bool IsWorkflowAssetRunning(UAIMediaWorkflowAsset* WorkflowAsset);

    UFUNCTION(BlueprintPure, Category = "AI Media Workflow")
    static TArray<FAIMediaJob> GetWorkflowAssetJobs(UAIMediaWorkflowAsset* WorkflowAsset);
};
