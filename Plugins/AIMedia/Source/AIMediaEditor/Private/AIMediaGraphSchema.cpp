#include "AIMediaGraphSchema.h"

#include "AIMediaComfyNode.h"
#include "AIMediaGraphNode.h"
#include "AIMediaMediaIONode.h"
#include "AIMediaRenderNode.h"
#include "AIMediaUtilityNode.h"
#include "EdGraph/EdGraph.h"
#include "Framework/Commands/GenericCommands.h"
#include "ToolMenu.h"

#define LOCTEXT_NAMESPACE "AIMediaGraphSchema"

namespace
{
    struct FAIMediaGraphSchemaAction_NewNode final : public FEdGraphSchemaAction
    {
        UClass* NodeClass = nullptr;
        FName TemplateName;

        FAIMediaGraphSchemaAction_NewNode(const FText& InCategory, const FText& InMenuDesc, UClass* InNodeClass, const FName& InTemplateName = NAME_None)
            : FEdGraphSchemaAction(InCategory, InMenuDesc, FText::GetEmpty(), 0)
            , NodeClass(InNodeClass)
            , TemplateName(InTemplateName)
        {
        }

        virtual UEdGraphNode* PerformAction(UEdGraph* ParentGraph, UEdGraphPin* FromPin, const FVector2D Location, bool bSelectNewNode = true) override
        {
            if (!ParentGraph || !NodeClass)
            {
                return nullptr;
            }

            ParentGraph->Modify();

            UAIMediaGraphNode* NewNode = NewObject<UAIMediaGraphNode>(ParentGraph, NodeClass, NAME_None, RF_Transactional);
            NewNode->NodePosX = Location.X;
            NewNode->NodePosY = Location.Y;
            NewNode->CreateNewGuid();
            NewNode->PostPlacedNewNode();
            NewNode->ConfigureFromTemplate(TemplateName);
            NewNode->AllocateDefaultPins();

            ParentGraph->AddNode(NewNode, true, bSelectNewNode);
            NewNode->AutowireNewNode(FromPin);
            NewNode->GetGraph()->NotifyGraphChanged();

            return NewNode;
        }
    };
}

void UAIMediaGraphSchema::GetGraphContextActions(FGraphContextMenuBuilder& ContextMenuBuilder) const
{
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("RenderCategory", "Render"), LOCTEXT("RenderStillAction", "Render Still"), UAIMediaRenderStillNode::StaticClass()));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("RenderCategory", "Render"), LOCTEXT("RenderSequenceAction", "Render Sequence"), UAIMediaRenderSequenceNode::StaticClass()));

    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("MediaCategory", "Media IO"), LOCTEXT("ImportImageAction", "Import Image"), UAIMediaMediaIONode::StaticClass(), TEXT("ImportImage")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("MediaCategory", "Media IO"), LOCTEXT("ImportSequenceAction", "Import Sequence"), UAIMediaMediaIONode::StaticClass(), TEXT("ImportSequence")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("MediaCategory", "Media IO"), LOCTEXT("ImportVideoAction", "Import Video"), UAIMediaMediaIONode::StaticClass(), TEXT("ImportVideo")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("MediaCategory", "Media IO"), LOCTEXT("ExportImageAction", "Export Image"), UAIMediaMediaIONode::StaticClass(), TEXT("ExportImage")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("MediaCategory", "Media IO"), LOCTEXT("ExportSequenceAction", "Export Sequence"), UAIMediaMediaIONode::StaticClass(), TEXT("ExportSequence")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("MediaCategory", "Media IO"), LOCTEXT("EncodeVideoAction", "Encode Video"), UAIMediaMediaIONode::StaticClass(), TEXT("EncodeVideo")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("MediaCategory", "Media IO"), LOCTEXT("DecodeVideoAction", "Decode Video"), UAIMediaMediaIONode::StaticClass(), TEXT("DecodeVideo")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("MediaCategory", "Media IO"), LOCTEXT("PreviewMediaAction", "Preview Media"), UAIMediaMediaIONode::StaticClass(), TEXT("PreviewMedia")));

    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("ComfyCategory", "ComfyUI"), LOCTEXT("LoadWorkflowAction", "Load Workflow JSON"), UAIMediaComfyNode::StaticClass(), TEXT("LoadWorkflow")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("ComfyCategory", "ComfyUI"), LOCTEXT("OverrideWorkflowAction", "Override Workflow Parameters"), UAIMediaComfyNode::StaticClass(), TEXT("OverrideParameters")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("ComfyCategory", "ComfyUI"), LOCTEXT("SubmitJobAction", "Submit Comfy Job"), UAIMediaComfyNode::StaticClass(), TEXT("SubmitJob")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("ComfyCategory", "ComfyUI"), LOCTEXT("FetchResultAction", "Fetch Comfy Result"), UAIMediaComfyNode::StaticClass(), TEXT("FetchResult")));

    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("UtilityCategory", "Utility"), LOCTEXT("CacheResultAction", "Cache Result"), UAIMediaUtilityNode::StaticClass(), TEXT("CacheResult")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("UtilityCategory", "Utility"), LOCTEXT("PathMetadataAction", "Path / Metadata"), UAIMediaUtilityNode::StaticClass(), TEXT("PathMetadata")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("UtilityCategory", "Utility"), LOCTEXT("PreviewAction", "Preview"), UAIMediaUtilityNode::StaticClass(), TEXT("Preview")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("UtilityCategory", "Utility"), LOCTEXT("CompareAction", "Compare Media"), UAIMediaUtilityNode::StaticClass(), TEXT("Compare")));
}

const FPinConnectionResponse UAIMediaGraphSchema::CanCreateConnection(const UEdGraphPin* A, const UEdGraphPin* B) const
{
    if (!A || !B)
    {
        return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW, LOCTEXT("MissingPin", "Invalid pin."));
    }

    if (A == B || A->Direction == B->Direction)
    {
        return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW, LOCTEXT("DirectionMismatch", "Pins must connect input to output."));
    }

    if (A->GetOwningNode() == B->GetOwningNode())
    {
        return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW, LOCTEXT("SameNode", "Pins on the same node cannot connect."));
    }

    const FName CategoryA = A->PinType.PinCategory;
    const FName CategoryB = B->PinType.PinCategory;
    const bool bCompatible =
        CategoryA == CategoryB ||
        CategoryA == UAIMediaGraphNode::DataTypeToPinCategory(EAIMediaDataType::Any) ||
        CategoryB == UAIMediaGraphNode::DataTypeToPinCategory(EAIMediaDataType::Any);

    if (!bCompatible)
    {
        return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW, LOCTEXT("TypeMismatch", "Pin types are not compatible."));
    }

    return FPinConnectionResponse(CONNECT_RESPONSE_MAKE, LOCTEXT("ConnectPins", "Connect pins"));
}

FLinearColor UAIMediaGraphSchema::GetPinTypeColor(const FEdGraphPinType& PinType) const
{
    const FName Category = PinType.PinCategory;

    if (Category == UAIMediaGraphNode::DataTypeToPinCategory(EAIMediaDataType::Image))
    {
        return FLinearColor(0.24f, 0.64f, 0.88f);
    }
    if (Category == UAIMediaGraphNode::DataTypeToPinCategory(EAIMediaDataType::FrameSequence))
    {
        return FLinearColor(0.33f, 0.82f, 0.56f);
    }
    if (Category == UAIMediaGraphNode::DataTypeToPinCategory(EAIMediaDataType::Video))
    {
        return FLinearColor(0.86f, 0.45f, 0.27f);
    }
    if (Category == UAIMediaGraphNode::DataTypeToPinCategory(EAIMediaDataType::WorkflowTemplate))
    {
        return FLinearColor(0.66f, 0.33f, 0.88f);
    }
    if (Category == UAIMediaGraphNode::DataTypeToPinCategory(EAIMediaDataType::JobHandle))
    {
        return FLinearColor(0.95f, 0.78f, 0.25f);
    }

    return FLinearColor(0.65f, 0.65f, 0.65f);
}

#undef LOCTEXT_NAMESPACE
