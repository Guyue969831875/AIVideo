#include "AIMediaWorkflowAsset.h"

#include "AIMediaGraph.h"
#include "AIMediaGraphNode.h"
#include "Engine/Engine.h"
#include "EdGraph/EdGraphPin.h"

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

UAIMediaGraphNode* UAIMediaWorkflowAsset::AddNode(TSubclassOf<UAIMediaGraphNode> NodeClass, int32 X, int32 Y, FName TemplateName)
{
    if (!Graph || !NodeClass)
    {
        return nullptr;
    }

    Modify();
    Graph->Modify();

    UAIMediaGraphNode* Node = NewObject<UAIMediaGraphNode>(Graph, *NodeClass, NAME_None, RF_Transactional);
    if (!Node)
    {
        return nullptr;
    }

    Graph->AddNode(Node, false, false);
    Node->NodePosX = X;
    Node->NodePosY = Y;
    Node->CreateNewGuid();
    Node->PostPlacedNewNode();
    Node->ConfigureFromTemplate(TemplateName);
    Node->AllocateDefaultPins();
    Node->MarkPackageDirty();
    Graph->NotifyGraphChanged();

    return Node;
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

bool UAIMediaWorkflowAsset::ConnectNodesByName(UAIMediaGraphNode* FromNode, FName FromPinName, UAIMediaGraphNode* ToNode, FName ToPinName)
{
    if (!Graph || !FromNode || !ToNode)
    {
        return false;
    }

    UEdGraphPin* OutputPin = nullptr;
    UEdGraphPin* InputPin = nullptr;

    for (UEdGraphPin* Pin : FromNode->Pins)
    {
        if (Pin && Pin->Direction == EGPD_Output && Pin->PinName == FromPinName)
        {
            OutputPin = Pin;
            break;
        }
    }

    for (UEdGraphPin* Pin : ToNode->Pins)
    {
        if (Pin && Pin->Direction == EGPD_Input && Pin->PinName == ToPinName)
        {
            InputPin = Pin;
            break;
        }
    }

    if (!OutputPin || !InputPin)
    {
        return false;
    }

    OutputPin->MakeLinkTo(InputPin);
    Graph->NotifyGraphChanged();
    MarkPackageDirty();
    return OutputPin->LinkedTo.Contains(InputPin) && InputPin->LinkedTo.Contains(OutputPin);
}

UAIMediaGraphNode* UAIMediaWorkflowAsset::DuplicateNode(UAIMediaGraphNode* SourceNode, int32 OffsetX, int32 OffsetY)
{
    if (!Graph || !SourceNode)
    {
        return nullptr;
    }

    Modify();
    Graph->Modify();
    SourceNode->Modify();

    UAIMediaGraphNode* DuplicatedNode = NewObject<UAIMediaGraphNode>(Graph, SourceNode->GetClass(), NAME_None, RF_Transactional);
    if (!DuplicatedNode)
    {
        return nullptr;
    }

    if (GEngine)
    {
        UEngine::FCopyPropertiesForUnrelatedObjectsParams CopyParams;
        CopyParams.bPerformDuplication = false;
        CopyParams.bNotifyObjectReplacement = false;
        UEngine::CopyPropertiesForUnrelatedObjects(SourceNode, DuplicatedNode, CopyParams);
    }

    DuplicatedNode->Pins.Reset();
    DuplicatedNode->AllocateDefaultPins();
    Graph->AddNode(DuplicatedNode, false, false);
    DuplicatedNode->NodePosX = SourceNode->NodePosX + OffsetX;
    DuplicatedNode->NodePosY = SourceNode->NodePosY + OffsetY;
    DuplicatedNode->CreateNewGuid();
    DuplicatedNode->ResetExecutionState();
    NodeOutputSnapshots.Remove(DuplicatedNode->NodeGuid);
    NodeViewStates.Remove(DuplicatedNode->NodeGuid);

    for (UEdGraphPin* SourcePin : SourceNode->Pins)
    {
        if (!SourcePin || SourcePin->Direction != EGPD_Input)
        {
            continue;
        }

        UEdGraphPin* DuplicatedPin = nullptr;
        for (UEdGraphPin* CandidatePin : DuplicatedNode->Pins)
        {
            if (CandidatePin && CandidatePin->Direction == EGPD_Input && CandidatePin->PinName == SourcePin->PinName)
            {
                DuplicatedPin = CandidatePin;
                break;
            }
        }

        if (!DuplicatedPin)
        {
            continue;
        }

        for (UEdGraphPin* LinkedPin : SourcePin->LinkedTo)
        {
            if (!LinkedPin)
            {
                continue;
            }

            LinkedPin->Modify();
            DuplicatedPin->Modify();
            if (!LinkedPin->LinkedTo.Contains(DuplicatedPin))
            {
                LinkedPin->MakeLinkTo(DuplicatedPin);
            }
        }
    }

    DuplicatedNode->SnapToGrid(16);
    DuplicatedNode->MarkPackageDirty();
    Graph->NotifyGraphChanged();
    MarkPackageDirty();
    return DuplicatedNode;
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
