#include "AIMediaComfyNode.h"

namespace AIMediaComfyTemplates
{
    static const FName LoadWorkflow(TEXT("LoadWorkflow"));
    static const FName OverrideParameters(TEXT("OverrideParameters"));
    static const FName SubmitJob(TEXT("SubmitJob"));
    static const FName FetchResult(TEXT("FetchResult"));
}

FText UAIMediaComfyNode::GetDisplayTitle() const
{
    switch (Operation)
    {
    case EAIMediaComfyOperation::LoadWorkflow:
        return NSLOCTEXT("AIMedia", "ComfyLoadWorkflowNodeTitle", "Load Comfy Workflow");
    case EAIMediaComfyOperation::OverrideParameters:
        return NSLOCTEXT("AIMedia", "ComfyOverrideNodeTitle", "Override Workflow Parameters");
    case EAIMediaComfyOperation::SubmitJob:
        return NSLOCTEXT("AIMedia", "ComfySubmitNodeTitle", "Submit Comfy Job");
    case EAIMediaComfyOperation::FetchResult:
    default:
        return NSLOCTEXT("AIMedia", "ComfyFetchNodeTitle", "Fetch Comfy Result");
    }
}

FLinearColor UAIMediaComfyNode::GetDisplayColor() const
{
    return FLinearColor(0.54f, 0.25f, 0.66f);
}

void UAIMediaComfyNode::BuildPins()
{
    switch (Operation)
    {
    case EAIMediaComfyOperation::LoadWorkflow:
        CreateOutputPin(TEXT("Workflow"), EAIMediaDataType::WorkflowTemplate);
        break;
    case EAIMediaComfyOperation::OverrideParameters:
        CreateInputPin(TEXT("Workflow"), EAIMediaDataType::WorkflowTemplate);
        CreateOutputPin(TEXT("Workflow"), EAIMediaDataType::WorkflowTemplate);
        break;
    case EAIMediaComfyOperation::SubmitJob:
        CreateInputPin(TEXT("Workflow"), EAIMediaDataType::WorkflowTemplate);
        CreateInputPin(TEXT("Source"), EAIMediaDataType::Any);
        CreateOutputPin(TEXT("Job"), EAIMediaDataType::JobHandle);
        break;
    case EAIMediaComfyOperation::FetchResult:
    default:
        CreateInputPin(TEXT("Job"), EAIMediaDataType::JobHandle);
        CreateOutputPin(TEXT("Result"), EAIMediaDataType::Any);
        break;
    }
}

void UAIMediaComfyNode::ConfigureFromTemplate(const FName& TemplateName)
{
    if (TemplateName == AIMediaComfyTemplates::LoadWorkflow)
    {
        Operation = EAIMediaComfyOperation::LoadWorkflow;
    }
    else if (TemplateName == AIMediaComfyTemplates::OverrideParameters)
    {
        Operation = EAIMediaComfyOperation::OverrideParameters;
    }
    else if (TemplateName == AIMediaComfyTemplates::SubmitJob)
    {
        Operation = EAIMediaComfyOperation::SubmitJob;
    }
    else if (TemplateName == AIMediaComfyTemplates::FetchResult)
    {
        Operation = EAIMediaComfyOperation::FetchResult;
    }
}
