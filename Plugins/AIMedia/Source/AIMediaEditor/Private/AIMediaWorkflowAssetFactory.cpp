#include "AIMediaWorkflowAssetFactory.h"

#include "AIMediaGraph.h"
#include "AIMediaGraphSchema.h"
#include "AIMediaRenderNode.h"
#include "AIMediaWorkflowAsset.h"

UAIMediaWorkflowAssetFactory::UAIMediaWorkflowAssetFactory()
{
    SupportedClass = UAIMediaWorkflowAsset::StaticClass();
    bCreateNew = true;
    bEditAfterNew = true;
}

UObject* UAIMediaWorkflowAssetFactory::FactoryCreateNew(UClass* Class, UObject* InParent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn)
{
    UAIMediaWorkflowAsset* Asset = NewObject<UAIMediaWorkflowAsset>(InParent, Class, Name, Flags | RF_Transactional);
    Asset->Graph = NewObject<UAIMediaGraph>(Asset, TEXT("WorkflowGraph"), RF_Transactional);
    Asset->Graph->Schema = UAIMediaGraphSchema::StaticClass();

    UAIMediaRenderStillNode* StillNode = NewObject<UAIMediaRenderStillNode>(Asset->Graph, NAME_None, RF_Transactional);
    Asset->Graph->AddNode(StillNode, false, false);
    StillNode->NodePosX = -300;
    StillNode->NodePosY = -80;
    StillNode->CreateNewGuid();
    StillNode->PostPlacedNewNode();
    StillNode->AllocateDefaultPins();
    StillNode->DisplayLabel = TEXT("Render Still");

    UAIMediaRenderSequenceNode* SequenceNode = NewObject<UAIMediaRenderSequenceNode>(Asset->Graph, NAME_None, RF_Transactional);
    Asset->Graph->AddNode(SequenceNode, false, false);
    SequenceNode->NodePosX = -300;
    SequenceNode->NodePosY = 140;
    SequenceNode->CreateNewGuid();
    SequenceNode->PostPlacedNewNode();
    SequenceNode->AllocateDefaultPins();
    SequenceNode->DisplayLabel = TEXT("Render Sequence");

    return Asset;
}
