#include "AIMediaRenderNode.h"

FLinearColor UAIMediaRenderNodeBase::GetDisplayColor() const
{
    return FLinearColor(0.12f, 0.32f, 0.65f);
}

UAIMediaRenderStillNode::UAIMediaRenderStillNode()
{
    RenderSettings.OutputMode = EAIMediaRenderOutputMode::StillImage;
}

FText UAIMediaRenderStillNode::GetDisplayTitle() const
{
    return NSLOCTEXT("AIMedia", "RenderStillNodeTitle", "Render Still");
}

void UAIMediaRenderStillNode::BuildPins()
{
    CreateOutputPin(TEXT("Image"), EAIMediaDataType::Image);
}

UAIMediaRenderSequenceNode::UAIMediaRenderSequenceNode()
{
    RenderSettings.OutputMode = EAIMediaRenderOutputMode::FrameSequence;
}

FText UAIMediaRenderSequenceNode::GetDisplayTitle() const
{
    return NSLOCTEXT("AIMedia", "RenderSequenceNodeTitle", "Render Sequence");
}

void UAIMediaRenderSequenceNode::BuildPins()
{
    CreateOutputPin(TEXT("Frames"), EAIMediaDataType::FrameSequence);
}
