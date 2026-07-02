#include "AIMediaUtilityNode.h"

namespace AIMediaUtilityTemplates
{
    static const FName CacheResult(TEXT("CacheResult"));
    static const FName PathMetadata(TEXT("PathMetadata"));
    static const FName Preview(TEXT("Preview"));
    static const FName Compare(TEXT("Compare"));
}

FText UAIMediaUtilityNode::GetDisplayTitle() const
{
    switch (Operation)
    {
    case EAIMediaUtilityOperation::CacheResult:
        return NSLOCTEXT("AIMedia", "CacheResultNodeTitle", "Cache Result");
    case EAIMediaUtilityOperation::PathMetadata:
        return NSLOCTEXT("AIMedia", "PathMetadataNodeTitle", "Path / Metadata");
    case EAIMediaUtilityOperation::Preview:
        return NSLOCTEXT("AIMedia", "PreviewNodeTitle", "Preview");
    case EAIMediaUtilityOperation::Compare:
        return NSLOCTEXT("AIMedia", "CompareNodeTitle", "Compare Media");
    default:
        return NSLOCTEXT("AIMedia", "PreviewNodeTitleDefault", "Preview");
    }
}

FLinearColor UAIMediaUtilityNode::GetDisplayColor() const
{
    return FLinearColor(0.73f, 0.46f, 0.14f);
}

bool UAIMediaUtilityNode::IsRealtimeNode() const
{
    return Operation == EAIMediaUtilityOperation::Preview
        || Operation == EAIMediaUtilityOperation::Compare
        || Operation == EAIMediaUtilityOperation::PathMetadata;
}

void UAIMediaUtilityNode::BuildPins()
{
    if (Operation == EAIMediaUtilityOperation::Compare)
    {
        CreateInputPin(TEXT("A"), EAIMediaDataType::Any);
        CreateInputPin(TEXT("B"), EAIMediaDataType::Any);
        CreateOutputPin(TEXT("A"), EAIMediaDataType::Any);
        CreateOutputPin(TEXT("B"), EAIMediaDataType::Any);
        return;
    }

    CreateInputPin(TEXT("Source"), EAIMediaDataType::Any);
    CreateOutputPin(TEXT("Source"), EAIMediaDataType::Any);
}

void UAIMediaUtilityNode::ConfigureFromTemplate(const FName& TemplateName)
{
    if (TemplateName == AIMediaUtilityTemplates::CacheResult)
    {
        Operation = EAIMediaUtilityOperation::CacheResult;
    }
    else if (TemplateName == AIMediaUtilityTemplates::PathMetadata)
    {
        Operation = EAIMediaUtilityOperation::PathMetadata;
    }
    else if (TemplateName == AIMediaUtilityTemplates::Preview)
    {
        Operation = EAIMediaUtilityOperation::Preview;
    }
    else if (TemplateName == AIMediaUtilityTemplates::Compare)
    {
        Operation = EAIMediaUtilityOperation::Compare;
    }
}
