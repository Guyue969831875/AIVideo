#include "AIMediaMediaIONode.h"

namespace AIMediaMediaIOTemplates
{
    static const FName ImportImage(TEXT("ImportImage"));
    static const FName ImportSequence(TEXT("ImportSequence"));
    static const FName ImportVideo(TEXT("ImportVideo"));
    static const FName ExportImage(TEXT("ExportImage"));
    static const FName ExportSequence(TEXT("ExportSequence"));
    static const FName EncodeVideo(TEXT("EncodeVideo"));
    static const FName DecodeVideo(TEXT("DecodeVideo"));
    static const FName PreviewMedia(TEXT("PreviewMedia"));
    static const FName SnapshotFrame(TEXT("SnapshotFrame"));
    static const TCHAR* DefaultExportDirectory = TEXT("Saved/AIMedia/Exports");
}

FText UAIMediaMediaIONode::GetDisplayTitle() const
{
    switch (Operation)
    {
    case EAIMediaMediaIOOperation::ImportImage:
        return NSLOCTEXT("AIMedia", "ImportImageNodeTitle", "Import Image");
    case EAIMediaMediaIOOperation::ImportSequence:
        return NSLOCTEXT("AIMedia", "ImportSequenceNodeTitle", "Import Sequence");
    case EAIMediaMediaIOOperation::ImportVideo:
        return NSLOCTEXT("AIMedia", "ImportVideoNodeTitle", "Import Video");
    case EAIMediaMediaIOOperation::ExportImage:
        return NSLOCTEXT("AIMedia", "ExportImageNodeTitle", "Export Image");
    case EAIMediaMediaIOOperation::ExportSequence:
        return NSLOCTEXT("AIMedia", "ExportSequenceNodeTitle", "Export Sequence");
    case EAIMediaMediaIOOperation::EncodeVideo:
        return NSLOCTEXT("AIMedia", "EncodeVideoNodeTitle", "Encode Video");
    case EAIMediaMediaIOOperation::DecodeVideo:
        return NSLOCTEXT("AIMedia", "DecodeVideoNodeTitle", "Decode Video");
    case EAIMediaMediaIOOperation::SnapshotFrame:
        return NSLOCTEXT("AIMedia", "SnapshotFrameNodeTitle", "Snapshot Frame");
    case EAIMediaMediaIOOperation::PreviewMedia:
    default:
        return NSLOCTEXT("AIMedia", "PreviewMediaNodeTitle", "Preview Media");
    }
}

FLinearColor UAIMediaMediaIONode::GetDisplayColor() const
{
    return FLinearColor(0.19f, 0.44f, 0.22f);
}

bool UAIMediaMediaIONode::IsRealtimeNode() const
{
    return Operation == EAIMediaMediaIOOperation::PreviewMedia;
}

bool UAIMediaMediaIONode::IsSourceNode() const
{
    return IsImportOperation();
}

bool UAIMediaMediaIONode::IsImportOperation() const
{
    return Operation == EAIMediaMediaIOOperation::ImportImage
        || Operation == EAIMediaMediaIOOperation::ImportSequence
        || Operation == EAIMediaMediaIOOperation::ImportVideo;
}

void UAIMediaMediaIONode::BuildPins()
{
    switch (Operation)
    {
    case EAIMediaMediaIOOperation::ImportImage:
        CreateOutputPin(TEXT("Image"), EAIMediaDataType::Image);
        break;
    case EAIMediaMediaIOOperation::ImportSequence:
        CreateOutputPin(TEXT("Frames"), EAIMediaDataType::FrameSequence);
        break;
    case EAIMediaMediaIOOperation::ImportVideo:
        CreateOutputPin(TEXT("Video"), EAIMediaDataType::Video);
        break;
    case EAIMediaMediaIOOperation::ExportImage:
        CreateInputPin(TEXT("Image"), EAIMediaDataType::Image);
        CreateOutputPin(TEXT("Image"), EAIMediaDataType::Image);
        break;
    case EAIMediaMediaIOOperation::ExportSequence:
        CreateInputPin(TEXT("Frames"), EAIMediaDataType::FrameSequence);
        CreateOutputPin(TEXT("Frames"), EAIMediaDataType::FrameSequence);
        break;
    case EAIMediaMediaIOOperation::EncodeVideo:
        CreateInputPin(TEXT("Frames"), EAIMediaDataType::FrameSequence);
        CreateOutputPin(TEXT("Video"), EAIMediaDataType::Video);
        break;
    case EAIMediaMediaIOOperation::DecodeVideo:
        CreateInputPin(TEXT("Video"), EAIMediaDataType::Video);
        CreateOutputPin(TEXT("Frames"), EAIMediaDataType::FrameSequence);
        break;
    case EAIMediaMediaIOOperation::SnapshotFrame:
        CreateInputPin(TEXT("Source"), EAIMediaDataType::Any);
        CreateOutputPin(TEXT("Image"), EAIMediaDataType::Image);
        break;
    case EAIMediaMediaIOOperation::PreviewMedia:
    default:
        CreateInputPin(TEXT("Source"), EAIMediaDataType::Any);
        CreateOutputPin(TEXT("Source"), EAIMediaDataType::Any);
        break;
    }
}

void UAIMediaMediaIONode::ConfigureFromTemplate(const FName& TemplateName)
{
    if (TemplateName == AIMediaMediaIOTemplates::ImportImage)
    {
        Operation = EAIMediaMediaIOOperation::ImportImage;
    }
    else if (TemplateName == AIMediaMediaIOTemplates::ImportSequence)
    {
        Operation = EAIMediaMediaIOOperation::ImportSequence;
    }
    else if (TemplateName == AIMediaMediaIOTemplates::ImportVideo)
    {
        Operation = EAIMediaMediaIOOperation::ImportVideo;
    }
    else if (TemplateName == AIMediaMediaIOTemplates::ExportImage)
    {
        Operation = EAIMediaMediaIOOperation::ExportImage;
        TargetDirectory.Path = AIMediaMediaIOTemplates::DefaultExportDirectory;
    }
    else if (TemplateName == AIMediaMediaIOTemplates::ExportSequence)
    {
        Operation = EAIMediaMediaIOOperation::ExportSequence;
        TargetDirectory.Path = AIMediaMediaIOTemplates::DefaultExportDirectory;
    }
    else if (TemplateName == AIMediaMediaIOTemplates::EncodeVideo)
    {
        Operation = EAIMediaMediaIOOperation::EncodeVideo;
        TargetDirectory.Path = AIMediaMediaIOTemplates::DefaultExportDirectory;
    }
    else if (TemplateName == AIMediaMediaIOTemplates::DecodeVideo)
    {
        Operation = EAIMediaMediaIOOperation::DecodeVideo;
        TargetDirectory.Path = AIMediaMediaIOTemplates::DefaultExportDirectory;
    }
    else if (TemplateName == AIMediaMediaIOTemplates::PreviewMedia)
    {
        Operation = EAIMediaMediaIOOperation::PreviewMedia;
    }
    else if (TemplateName == AIMediaMediaIOTemplates::SnapshotFrame)
    {
        Operation = EAIMediaMediaIOOperation::SnapshotFrame;
        TargetDirectory.Path = AIMediaMediaIOTemplates::DefaultExportDirectory;
        OutputFileName = TEXT("snapshot");
    }
}
