#include "AIMediaWorkflowAsset.h"

#include "AIMediaGraph.h"
#include "AIMediaGraphNode.h"

UAIMediaWorkflowAsset::UAIMediaWorkflowAsset()
{
}

TArray<UAIMediaGraphNode*> UAIMediaWorkflowAsset::GetNodes() const
{
    TArray<UAIMediaGraphNode*> Result;
    if (!Graph)
    {
        return Result;
    }

    Result.Reserve(Graph->Nodes.Num());
    for (UEdGraphNode* Node : Graph->Nodes)
    {
        if (UAIMediaGraphNode* TypedNode = Cast<UAIMediaGraphNode>(Node))
        {
            Result.Add(TypedNode);
        }
    }

    return Result;
}

void UAIMediaWorkflowAsset::RemoveNode(UAIMediaGraphNode* Node)
{
    if (!Graph || !Node)
    {
        return;
    }

    Modify();
    NodeOutputSnapshots.Remove(Node->NodeGuid);
    NodeViewStates.Remove(Node->NodeGuid);
    Node->Modify();
    Node->DestroyNode();
}

void UAIMediaWorkflowAsset::AddJobSnapshot(const FAIMediaJob& InJob)
{
    Modify();

    const int32 ExistingIndex = JobHistory.IndexOfByPredicate([&InJob](const FAIMediaJob& Job)
    {
        return Job.JobId == InJob.JobId;
    });

    if (ExistingIndex != INDEX_NONE)
    {
        JobHistory[ExistingIndex] = InJob;
    }
    else
    {
        JobHistory.Insert(InJob, 0);
    }

    constexpr int32 MaxSnapshots = 64;
    if (JobHistory.Num() > MaxSnapshots)
    {
        JobHistory.SetNum(MaxSnapshots);
    }

    MarkPackageDirty();
    if (UPackage* Package = GetOutermost())
    {
        Package->MarkPackageDirty();
    }
}

void UAIMediaWorkflowAsset::SetNodeOutputSnapshot(const FGuid& NodeId, const FAIMediaNodeOutputSnapshot& InSnapshot)
{
    if (!NodeId.IsValid())
    {
        return;
    }

    Modify();
    NodeOutputSnapshots.Add(NodeId, InSnapshot);
    MarkPackageDirty();
    if (UPackage* Package = GetOutermost())
    {
        Package->MarkPackageDirty();
    }
}

const FAIMediaNodeOutputSnapshot* UAIMediaWorkflowAsset::FindNodeOutputSnapshot(const FGuid& NodeId) const
{
    return NodeOutputSnapshots.Find(NodeId);
}

void UAIMediaWorkflowAsset::SetNodeViewState(const FGuid& NodeId, const FAIMediaNodeViewState& InViewState)
{
    if (!NodeId.IsValid())
    {
        return;
    }

    Modify();
    NodeViewStates.Add(NodeId, InViewState);
    MarkPackageDirty();
    if (UPackage* Package = GetOutermost())
    {
        Package->MarkPackageDirty();
    }
}

const FAIMediaNodeViewState* UAIMediaWorkflowAsset::FindNodeViewState(const FGuid& NodeId) const
{
    return NodeViewStates.Find(NodeId);
}
