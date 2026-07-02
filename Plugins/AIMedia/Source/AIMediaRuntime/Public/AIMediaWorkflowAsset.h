#pragma once

#include "CoreMinimal.h"
#include "AIMediaTypes.h"
#include "UObject/Object.h"
#include "AIMediaWorkflowAsset.generated.h"

class UAIMediaGraph;
class UAIMediaGraphNode;

UCLASS(BlueprintType)
class AIMEDIARUNTIME_API UAIMediaWorkflowAsset : public UObject
{
    GENERATED_BODY()

public:
    UAIMediaWorkflowAsset();

    UPROPERTY(VisibleAnywhere, Instanced, Category = "Workflow")
    TObjectPtr<UAIMediaGraph> Graph;

    UPROPERTY(VisibleAnywhere, Category = "Workflow")
    TArray<FAIMediaJob> JobHistory;

    UPROPERTY(VisibleAnywhere, Category = "Workflow")
    TMap<FGuid, FAIMediaNodeOutputSnapshot> NodeOutputSnapshots;

    UPROPERTY(VisibleAnywhere, Category = "Workflow")
    TMap<FGuid, FAIMediaNodeViewState> NodeViewStates;

    UFUNCTION(BlueprintPure, Category = "Workflow")
    TArray<UAIMediaGraphNode*> GetNodes() const;

    UFUNCTION(BlueprintCallable, Category = "Workflow")
    void RemoveNode(UAIMediaGraphNode* Node);

    void AddJobSnapshot(const FAIMediaJob& InJob);
    void SetNodeOutputSnapshot(const FGuid& NodeId, const FAIMediaNodeOutputSnapshot& InSnapshot);
    const FAIMediaNodeOutputSnapshot* FindNodeOutputSnapshot(const FGuid& NodeId) const;
    void SetNodeViewState(const FGuid& NodeId, const FAIMediaNodeViewState& InViewState);
    const FAIMediaNodeViewState* FindNodeViewState(const FGuid& NodeId) const;
};
