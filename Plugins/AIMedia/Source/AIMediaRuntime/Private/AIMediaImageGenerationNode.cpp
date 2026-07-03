#include "AIMediaImageGenerationNode.h"

namespace AIMediaImageGenerationTemplates
{
    static const FName ImageGeneration(TEXT("ImageGeneration"));
    static const TCHAR* DefaultExportDirectory = TEXT("Saved/AIMedia/Exports");
}

FText UAIMediaImageGenerationNode::GetDisplayTitle() const
{
    return NSLOCTEXT("AIMedia", "ImageGenerationNodeTitle", "Image Generation");
}

FLinearColor UAIMediaImageGenerationNode::GetDisplayColor() const
{
    return FLinearColor(0.18f, 0.38f, 0.66f);
}

void UAIMediaImageGenerationNode::BuildPins()
{
    CreateInputPin(TEXT("Source"), EAIMediaDataType::Any);
    CreateOutputPin(TEXT("Image"), EAIMediaDataType::Image);
}

void UAIMediaImageGenerationNode::ConfigureFromTemplate(const FName& TemplateName)
{
    if (TemplateName == AIMediaImageGenerationTemplates::ImageGeneration || TemplateName == NAME_None)
    {
        TargetDirectory.Path = AIMediaImageGenerationTemplates::DefaultExportDirectory;
        Operation = EAIMediaImageGenerationOperation::TextToImage;
        AspectRatio = EAIMediaImageGenerationAspectRatio::Square;
        Model = EAIMediaImageGenerationModel::ProjectDefault;
        OutputResolution = GetDefaultResolutionForAspectRatio(AspectRatio);
        Prompt = TEXT("");
        OutputFileName = TEXT("generated_image");
    }
}

FIntPoint UAIMediaImageGenerationNode::GetDefaultResolutionForAspectRatio(EAIMediaImageGenerationAspectRatio InAspectRatio)
{
    switch (InAspectRatio)
    {
    case EAIMediaImageGenerationAspectRatio::Landscape3x2:
        return FIntPoint(1536, 1024);
    case EAIMediaImageGenerationAspectRatio::Portrait2x3:
        return FIntPoint(1024, 1536);
    case EAIMediaImageGenerationAspectRatio::Landscape16x9:
        return FIntPoint(1536, 864);
    case EAIMediaImageGenerationAspectRatio::Portrait9x16:
        return FIntPoint(864, 1536);
    case EAIMediaImageGenerationAspectRatio::Landscape4x3:
        return FIntPoint(1365, 1024);
    case EAIMediaImageGenerationAspectRatio::Portrait3x4:
        return FIntPoint(1024, 1365);
    case EAIMediaImageGenerationAspectRatio::Ultrawide21x9:
        return FIntPoint(1792, 768);
    case EAIMediaImageGenerationAspectRatio::Custom:
    case EAIMediaImageGenerationAspectRatio::Square:
    default:
        return FIntPoint(1024, 1024);
    }
}
