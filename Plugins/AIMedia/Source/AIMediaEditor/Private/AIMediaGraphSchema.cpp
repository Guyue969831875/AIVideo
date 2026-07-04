#include "AIMediaGraphSchema.h"

#include "AIMediaComfyNode.h"
#include "AIMediaGraphNode.h"
#include "AIMediaImageGenerationNode.h"
#include "AIMediaMediaIONode.h"
#include "AIMediaRenderNode.h"
#include "AIMediaUtilityNode.h"
#include "AIMediaEditorSubsystem.h"
#include "Editor.h"
#include "EdGraph/EdGraph.h"
#include "Framework/Commands/GenericCommands.h"
#include "ToolMenu.h"

#define LOCTEXT_NAMESPACE "AIMediaGraphSchema"

namespace
{
    static bool IsImageGenerationSourcePin(const UEdGraphPin* Pin)
    {
        if (!Pin || Pin->Direction != EGPD_Input)
        {
            return false;
        }

        const UAIMediaImageGenerationNode* ImageGenerationNode = Cast<UAIMediaImageGenerationNode>(Pin->GetOwningNode());
        return ImageGenerationNode
            && ImageGenerationNode->Operation == EAIMediaImageGenerationOperation::ImageToImage
            && Pin->PinName == TEXT("Source");
    }

    static bool AllowsMultipleIncomingConnections(const UEdGraphPin* Pin)
    {
        if (!Pin || Pin->Direction != EGPD_Input)
        {
            return false;
        }

        return IsImageGenerationSourcePin(Pin);
    }

    static void ClearSnapshotPreviewCacheIfSourceDisconnected(const UEdGraphPin* Pin)
    {
        const UAIMediaMediaIONode* MediaNode = Pin ? Cast<UAIMediaMediaIONode>(Pin->GetOwningNode()) : nullptr;
        if (!MediaNode
            || MediaNode->Operation != EAIMediaMediaIOOperation::SnapshotFrame
            || Pin->Direction != EGPD_Input
            || Pin->PinName != TEXT("Source")
            || Pin->LinkedTo.Num() > 0
            || !MediaNode->NodeGuid.IsValid()
            || !GEditor)
        {
            return;
        }

        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            Subsystem->ClearSnapshotFramePreviewCache(MediaNode->NodeGuid);
        }
    }

    static void ClearSnapshotPreviewCacheForNode(const UEdGraphNode* Node)
    {
        const UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node);
        if (!MediaNode
            || MediaNode->Operation != EAIMediaMediaIOOperation::SnapshotFrame
            || !MediaNode->NodeGuid.IsValid()
            || !GEditor)
        {
            return;
        }

        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            Subsystem->ClearSnapshotFramePreviewCache(MediaNode->NodeGuid);
        }
    }

    static EAIMediaDataType ResolveEffectiveOutputDataType(const UEdGraphPin* Pin, TSet<const UEdGraphPin*>& VisitedPins)
    {
        if (!Pin || Pin->Direction != EGPD_Output || VisitedPins.Contains(Pin))
        {
            return EAIMediaDataType::None;
        }

        VisitedPins.Add(Pin);

        const EAIMediaDataType PinDataType = UAIMediaGraphNode::PinCategoryToDataType(Pin->PinType.PinCategory);
        if (PinDataType != EAIMediaDataType::Any)
        {
            return PinDataType;
        }

        if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Pin->GetOwningNode()))
        {
            const FName InputPinName = Pin->PinName;
            if (UEdGraphPin* const* InputPinPtr = UtilityNode->Pins.FindByPredicate(
                [InputPinName](const UEdGraphPin* CandidatePin)
                {
                    return CandidatePin && CandidatePin->Direction == EGPD_Input && CandidatePin->PinName == InputPinName;
                }))
            {
                const UEdGraphPin* InputPin = *InputPinPtr;
                if (InputPin && InputPin->LinkedTo.Num() > 0)
                {
                    return ResolveEffectiveOutputDataType(InputPin->LinkedTo[0], VisitedPins);
                }
            }
        }

        if (const UAIMediaMediaIONode* MediaIONode = Cast<UAIMediaMediaIONode>(Pin->GetOwningNode()))
        {
            if (MediaIONode->Operation == EAIMediaMediaIOOperation::PreviewMedia && Pin->PinName == TEXT("Source"))
            {
                if (UEdGraphPin* const* InputPinPtr = MediaIONode->Pins.FindByPredicate(
                    [](const UEdGraphPin* CandidatePin)
                    {
                        return CandidatePin && CandidatePin->Direction == EGPD_Input && CandidatePin->PinName == TEXT("Source");
                    }))
                {
                    const UEdGraphPin* InputPin = *InputPinPtr;
                    if (InputPin && InputPin->LinkedTo.Num() > 0)
                    {
                        return ResolveEffectiveOutputDataType(InputPin->LinkedTo[0], VisitedPins);
                    }
                }
            }
        }

        return EAIMediaDataType::Any;
    }

    static EAIMediaDataType ResolveEffectiveOutputDataType(const UEdGraphPin* Pin)
    {
        TSet<const UEdGraphPin*> VisitedPins;
        return ResolveEffectiveOutputDataType(Pin, VisitedPins);
    }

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
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("MediaCategory", "Media IO"), LOCTEXT("SnapshotFrameAction", "Snapshot Frame"), UAIMediaMediaIONode::StaticClass(), TEXT("SnapshotFrame")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("MediaCategory", "Media IO"), LOCTEXT("PreviewMediaAction", "Preview Media"), UAIMediaMediaIONode::StaticClass(), TEXT("PreviewMedia")));

    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("ComfyCategory", "ComfyUI"), LOCTEXT("LoadWorkflowAction", "Load Workflow JSON"), UAIMediaComfyNode::StaticClass(), TEXT("LoadWorkflow")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("ComfyCategory", "ComfyUI"), LOCTEXT("OverrideWorkflowAction", "Override Workflow Parameters"), UAIMediaComfyNode::StaticClass(), TEXT("OverrideParameters")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("ComfyCategory", "ComfyUI"), LOCTEXT("SubmitJobAction", "Submit Comfy Job"), UAIMediaComfyNode::StaticClass(), TEXT("SubmitJob")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("ComfyCategory", "ComfyUI"), LOCTEXT("FetchResultAction", "Fetch Comfy Result"), UAIMediaComfyNode::StaticClass(), TEXT("FetchResult")));

    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("ImageCategory", "Image Generation"), LOCTEXT("ImageGenerationAction", "Image Generation"), UAIMediaImageGenerationNode::StaticClass(), TEXT("ImageGeneration")));

    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("UtilityCategory", "Utility"), LOCTEXT("CacheResultAction", "Cache Result"), UAIMediaUtilityNode::StaticClass(), TEXT("CacheResult")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("UtilityCategory", "Utility"), LOCTEXT("PathMetadataAction", "Path / Metadata"), UAIMediaUtilityNode::StaticClass(), TEXT("PathMetadata")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("UtilityCategory", "Utility"), LOCTEXT("PreviewAction", "Preview"), UAIMediaUtilityNode::StaticClass(), TEXT("Preview")));
    ContextMenuBuilder.AddAction(MakeShared<FAIMediaGraphSchemaAction_NewNode>(LOCTEXT("UtilityCategory", "Utility"), LOCTEXT("CompareAction", "Compare Media"), UAIMediaUtilityNode::StaticClass(), TEXT("Compare")));
}

void UAIMediaGraphSchema::GetContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const
{
    if (Context && Context->Node)
    {
        FToolMenuSection& Section = Menu->AddSection("AIMediaNodeActions", LOCTEXT("AIMediaNodeActions", "Node Actions"));
        Section.AddMenuEntry(FGenericCommands::Get().Delete);
        Section.AddMenuEntry(FGenericCommands::Get().Cut);
        Section.AddMenuEntry(FGenericCommands::Get().Copy);
        Section.AddMenuEntry(FGenericCommands::Get().Duplicate);
    }
    else
    {
        FToolMenuSection& Section = Menu->AddSection("AIMediaGraphActions", LOCTEXT("AIMediaGraphActions", "Graph Actions"));
        Section.AddMenuEntry(FGenericCommands::Get().Paste);
    }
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

    const UEdGraphPin* InputPin = A->Direction == EGPD_Input ? A : B;
    const UEdGraphPin* OutputPin = A->Direction == EGPD_Output ? A : B;

    if (IsImageGenerationSourcePin(InputPin))
    {
        const EAIMediaDataType EffectiveOutputType = ResolveEffectiveOutputDataType(OutputPin);
        if (EffectiveOutputType == EAIMediaDataType::Video || EffectiveOutputType == EAIMediaDataType::FrameSequence)
        {
            return FPinConnectionResponse(
                CONNECT_RESPONSE_DISALLOW,
                LOCTEXT("ImageGenerationSourceMismatch", "Image Generation source only accepts image inputs."));
        }
    }

    if (InputPin && InputPin->LinkedTo.Num() > 0 && !AllowsMultipleIncomingConnections(InputPin))
    {
        return FPinConnectionResponse(
            InputPin == A ? CONNECT_RESPONSE_BREAK_OTHERS_A : CONNECT_RESPONSE_BREAK_OTHERS_B,
            LOCTEXT("ReplaceExistingInput", "Replace existing input connection"));
    }

    return FPinConnectionResponse(CONNECT_RESPONSE_MAKE, LOCTEXT("ConnectPins", "Connect pins"));
}

bool UAIMediaGraphSchema::TryCreateConnection(UEdGraphPin* A, UEdGraphPin* B) const
{
    UEdGraphPin* InputPin = A && A->Direction == EGPD_Input ? A : B;
    if (InputPin && InputPin->LinkedTo.Num() > 0 && !AllowsMultipleIncomingConnections(InputPin))
    {
        InputPin->Modify();
        InputPin->BreakAllPinLinks();
    }

    return Super::TryCreateConnection(A, B);
}

void UAIMediaGraphSchema::BreakNodeLinks(UEdGraphNode& TargetNode) const
{
    Super::BreakNodeLinks(TargetNode);
    ClearSnapshotPreviewCacheForNode(&TargetNode);
}

void UAIMediaGraphSchema::BreakPinLinks(UEdGraphPin& TargetPin, bool bSendsNodeNotification) const
{
    Super::BreakPinLinks(TargetPin, bSendsNodeNotification);
    ClearSnapshotPreviewCacheIfSourceDisconnected(&TargetPin);
}

void UAIMediaGraphSchema::BreakSinglePinLink(UEdGraphPin* SourcePin, UEdGraphPin* TargetPin) const
{
    Super::BreakSinglePinLink(SourcePin, TargetPin);
    ClearSnapshotPreviewCacheIfSourceDisconnected(SourcePin);
    ClearSnapshotPreviewCacheIfSourceDisconnected(TargetPin);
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
