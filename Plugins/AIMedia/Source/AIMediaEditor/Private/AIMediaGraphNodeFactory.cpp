#include "AIMediaGraphNodeFactory.h"

#include "AIMediaGraphNode.h"
#include "SAIMediaGraphNode.h"

TSharedPtr<SGraphNode> FAIMediaGraphNodeFactory::CreateNode(UEdGraphNode* Node) const
{
    if (UAIMediaGraphNode* AIMediaNode = Cast<UAIMediaGraphNode>(Node))
    {
        return SNew(SAIMediaGraphNode, AIMediaNode);
    }

    return nullptr;
}
