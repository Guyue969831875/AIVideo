#include "AIMediaImageGenerationNode.h"

namespace AIMediaImageGenerationTemplates
{
    static const FName ImageGeneration(TEXT("ImageGeneration"));
    static const TCHAR* DefaultExportDirectory = TEXT("Saved/AIMedia/Exports");
}

namespace
{
    static FName RemapImageGenerationPinName(const FName& OldPinName, int32 OutputCount)
    {
        if (OutputCount <= 1)
        {
            return OldPinName == TEXT("Image 1") ? TEXT("Image") : OldPinName;
        }

        if (OldPinName == TEXT("Image"))
        {
            return TEXT("Image 1");
        }

        return OldPinName;
    }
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

    const int32 OutputCount = FMath::Clamp(ImageCount, 1, 4);
    if (OutputCount <= 1)
    {
        CreateOutputPin(TEXT("Image"), EAIMediaDataType::Image);
        return;
    }

    for (int32 Index = 0; Index < OutputCount; ++Index)
    {
        CreateOutputPin(*FString::Printf(TEXT("Image %d"), Index + 1), EAIMediaDataType::Image);
    }
}

void UAIMediaImageGenerationNode::RebuildPinsPreservingLinks()
{
    struct FAIMediaSavedPinLink
    {
        EEdGraphPinDirection Direction = EGPD_Input;
        FName PinName;
        TArray<UEdGraphPin*> LinkedPins;
    };

    TArray<FAIMediaSavedPinLink> SavedLinks;
    SavedLinks.Reserve(Pins.Num());

    for (UEdGraphPin* Pin : Pins)
    {
        if (!Pin || Pin->LinkedTo.IsEmpty())
        {
            continue;
        }

        FAIMediaSavedPinLink& SavedLink = SavedLinks.AddDefaulted_GetRef();
        SavedLink.Direction = Pin->Direction;
        SavedLink.PinName = Pin->PinName;
        SavedLink.LinkedPins.Reserve(Pin->LinkedTo.Num());
        for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
        {
            if (LinkedPin)
            {
                SavedLink.LinkedPins.Add(LinkedPin);
            }
        }
    }

    for (UEdGraphPin* Pin : Pins)
    {
        if (Pin && Pin->LinkedTo.Num() > 0)
        {
            Pin->BreakAllPinLinks();
        }
    }

    Pins.Reset();
    AllocateDefaultPins();

    const int32 OutputCount = FMath::Clamp(ImageCount, 1, 4);
    for (const FAIMediaSavedPinLink& SavedLink : SavedLinks)
    {
        const FName TargetPinName = SavedLink.Direction == EGPD_Output
            ? RemapImageGenerationPinName(SavedLink.PinName, OutputCount)
            : SavedLink.PinName;

        UEdGraphPin* NewPin = nullptr;
        for (UEdGraphPin* CandidatePin : Pins)
        {
            if (CandidatePin
                && CandidatePin->Direction == SavedLink.Direction
                && CandidatePin->PinName == TargetPinName)
            {
                NewPin = CandidatePin;
                break;
            }
        }

        if (!NewPin)
        {
            continue;
        }

        for (UEdGraphPin* LinkedPin : SavedLink.LinkedPins)
        {
            if (LinkedPin && !NewPin->LinkedTo.Contains(LinkedPin))
            {
                NewPin->MakeLinkTo(LinkedPin);
            }
        }
    }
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
        ImageCount = 1;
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
