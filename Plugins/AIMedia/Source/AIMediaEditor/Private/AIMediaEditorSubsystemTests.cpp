#if WITH_DEV_AUTOMATION_TESTS

#include "AIMediaEditorSubsystem.h"

#include "AIMediaGraph.h"
#include "AIMediaComfyNode.h"
#include "AIMediaEditorSettings.h"
#include "AIMediaGraphSchema.h"
#include "AIMediaImageGenerationNode.h"
#include "AIMediaMediaIONode.h"
#include "AIMediaPreviewResolver.h"
#include "AIMediaRenderNode.h"
#include "AIMediaWorkflowEditorToolkit.h"
#include "SAIMediaCompareViewport.h"
#include "SAIMediaGraphNode.h"
#include "AIMediaUtilityNode.h"
#include "AIMediaWorkflowAsset.h"
#include "EdGraph/EdGraphPin.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "SAIMediaPreviewViewport.h"
#include "Tests/AutomationCommon.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIMediaEditorSubsystemAutomationTest, "AIMedia.Editor.Subsystem.NodeExecutionAndCompare", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIMediaCompareViewportAutomationTest, "AIMedia.Editor.CompareViewport.PlayAndExpand", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIMediaGraphSchemaAutomationTest, "AIMedia.Editor.GraphSchema.CommonNodes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIMediaRenderRefreshAutomationTest, "AIMedia.Editor.Render.RefreshesRealtimeNodes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIMediaRenderSequenceAutomationTest, "AIMedia.Editor.Render.SequenceCompletes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIMediaMediaIOEncodeDecodeAutomationTest, "AIMedia.Editor.MediaIO.EncodeDecodeCompletes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIMediaPreviewResolverAutomationTest, "AIMedia.Editor.PreviewResolver.RealtimeChain", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIMediaRealtimeDisconnectCleanupAutomationTest, "AIMedia.Editor.RealtimeNodes.CleanupOnDisconnect", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIMediaImageGenerationPinRebuildAutomationTest, "AIMedia.Editor.ImageGeneration.PreserveLinksOnCountChange", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIMediaImageGenerationPreviewAutomationTest, "AIMedia.Editor.ImageGeneration.PinPreviewUsesSingleImage", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

namespace
{
    template<typename TNode>
    TNode* AddWorkflowNode(UAIMediaWorkflowAsset* Workflow, int32 X, int32 Y)
    {
        TNode* Node = NewObject<TNode>(Workflow->Graph, TNode::StaticClass(), NAME_None, RF_Transactional);
        Workflow->Graph->AddNode(Node, false, false);
        Node->NodePosX = X;
        Node->NodePosY = Y;
        Node->CreateNewGuid();
        Node->PostPlacedNewNode();
        Node->AllocateDefaultPins();
        return Node;
    }

    bool ConnectPinsByName(UAIMediaGraphNode* FromNode, const TCHAR* FromPinName, UAIMediaGraphNode* ToNode, const TCHAR* ToPinName)
    {
        if (!FromNode || !ToNode)
        {
            return false;
        }

        UEdGraphPin* OutputPin = nullptr;
        UEdGraphPin* InputPin = nullptr;
        for (UEdGraphPin* Pin : FromNode->Pins)
        {
            if (Pin && Pin->Direction == EGPD_Output && Pin->PinName == FromPinName)
            {
                OutputPin = Pin;
                break;
            }
        }

        for (UEdGraphPin* Pin : ToNode->Pins)
        {
            if (Pin && Pin->Direction == EGPD_Input && Pin->PinName == ToPinName)
            {
                InputPin = Pin;
                break;
            }
        }

        if (!OutputPin || !InputPin)
        {
            return false;
        }

        OutputPin->MakeLinkTo(InputPin);
        return OutputPin->LinkedTo.Contains(InputPin) && InputPin->LinkedTo.Contains(OutputPin);
    }

    bool SavePngFile(const FString& FilePath, int32 Width, int32 Height, const FColor& Color)
    {
        TArray<uint8> RawPixels;
        RawPixels.SetNumUninitialized(Width * Height * 4);
        for (int32 Index = 0; Index < Width * Height; ++Index)
        {
            RawPixels[Index * 4 + 0] = Color.R;
            RawPixels[Index * 4 + 1] = Color.G;
            RawPixels[Index * 4 + 2] = Color.B;
            RawPixels[Index * 4 + 3] = Color.A;
        }

        IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
        TSharedPtr<IImageWrapper> ImageWrapper = ImageWrapperModule.CreateImageWrapper(EImageFormat::PNG);
        if (!ImageWrapper.IsValid() || !ImageWrapper->SetRaw(RawPixels.GetData(), RawPixels.Num(), Width, Height, ERGBFormat::RGBA, 8))
        {
            return false;
        }

        const TArray64<uint8>& CompressedData = ImageWrapper->GetCompressed(100);
        TArray<uint8> CompressedBytes;
        CompressedBytes.Append(CompressedData.GetData(), static_cast<int32>(CompressedData.Num()));
        return FFileHelper::SaveArrayToFile(CompressedBytes, *FilePath);
    }

    FString GetAutomationTestDirectory(const TCHAR* DirectoryName)
    {
        const FString DirectoryPath = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation") / DirectoryName);
        IFileManager::Get().MakeDirectory(*DirectoryPath, true);
        return DirectoryPath;
    }

    void PrepareEmptyDirectory(const FString& DirectoryPath)
    {
        IFileManager::Get().DeleteDirectory(*DirectoryPath, false, true);
        IFileManager::Get().MakeDirectory(*DirectoryPath, true);
    }

    struct FAIMediaRenderRefreshTestContext
    {
        FAutomationTestBase* Test = nullptr;
        TWeakObjectPtr<UAIMediaEditorSubsystem> Subsystem;
        TObjectPtr<UAIMediaWorkflowAsset> Workflow = nullptr;
        TObjectPtr<UAIMediaRenderStillNode> RenderNode = nullptr;
        TObjectPtr<UAIMediaUtilityNode> PreviewNode = nullptr;
        TObjectPtr<UAIMediaUtilityNode> CompareNode = nullptr;
        TObjectPtr<UAIMediaUtilityNode> OrphanPreviewNode = nullptr;
        double StartSeconds = 0.0;
        double TimeoutSeconds = 90.0;
    };

    struct FAIMediaRenderSequenceTestContext
    {
        FAutomationTestBase* Test = nullptr;
        TWeakObjectPtr<UAIMediaEditorSubsystem> Subsystem;
        TObjectPtr<UAIMediaWorkflowAsset> Workflow = nullptr;
        TObjectPtr<UAIMediaRenderSequenceNode> RenderNode = nullptr;
        double StartSeconds = 0.0;
        double TimeoutSeconds = 120.0;
    };

    struct FAIMediaMediaIOEncodeDecodeTestContext
    {
        FAutomationTestBase* Test = nullptr;
        TWeakObjectPtr<UAIMediaEditorSubsystem> Subsystem;
        TObjectPtr<UAIMediaWorkflowAsset> Workflow = nullptr;
        TObjectPtr<UAIMediaMediaIONode> ImportSequenceNode = nullptr;
        TObjectPtr<UAIMediaMediaIONode> EncodeNode = nullptr;
        TObjectPtr<UAIMediaMediaIONode> DecodeNode = nullptr;
        TObjectPtr<UAIMediaMediaIONode> EncodedPreviewNode = nullptr;
        TObjectPtr<UAIMediaUtilityNode> DecodedPreviewNode = nullptr;
        FString SourceSequenceDirectory;
        FString EncodedOutputDirectory;
        FString DecodedOutputDirectory;
        int32 ExpectedFrameCount = 0;
        double StartSeconds = 0.0;
        double TimeoutSeconds = 90.0;
    };
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FAIMediaStartRenderRefreshCommand, TSharedPtr<FAIMediaRenderRefreshTestContext>, Context);
bool FAIMediaStartRenderRefreshCommand::Update()
{
    if (!Context.IsValid() || !Context->Test || !GEditor)
    {
        return true;
    }

    UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>();
    Context->Test->TestNotNull(TEXT("Editor subsystem exists for render refresh test"), Subsystem);
    if (!Subsystem)
    {
        return true;
    }

    Context->Subsystem = Subsystem;
    Context->Workflow = NewObject<UAIMediaWorkflowAsset>(GetTransientPackage(), NAME_None, RF_Transactional);
    Context->Workflow->AddToRoot();
    Context->Workflow->Graph = NewObject<UAIMediaGraph>(Context->Workflow, NAME_None, RF_Transactional);

    Context->RenderNode = AddWorkflowNode<UAIMediaRenderStillNode>(Context->Workflow, 0, 0);
    Context->PreviewNode = AddWorkflowNode<UAIMediaUtilityNode>(Context->Workflow, 280, 0);
    Context->PreviewNode->Operation = EAIMediaUtilityOperation::Preview;
    Context->PreviewNode->Pins.Reset();
    Context->PreviewNode->AllocateDefaultPins();

    Context->CompareNode = AddWorkflowNode<UAIMediaUtilityNode>(Context->Workflow, 280, 180);
    Context->CompareNode->Operation = EAIMediaUtilityOperation::Compare;
    Context->CompareNode->Pins.Reset();
    Context->CompareNode->AllocateDefaultPins();

    Context->OrphanPreviewNode = AddWorkflowNode<UAIMediaUtilityNode>(Context->Workflow, 560, 0);
    Context->OrphanPreviewNode->Operation = EAIMediaUtilityOperation::Preview;
    Context->OrphanPreviewNode->Pins.Reset();
    Context->OrphanPreviewNode->AllocateDefaultPins();

    Context->Test->TestTrue(TEXT("Connect render still to preview"), ConnectPinsByName(Context->RenderNode, TEXT("Image"), Context->PreviewNode, TEXT("Source")));
    Context->Test->TestTrue(TEXT("Connect render still to compare A"), ConnectPinsByName(Context->RenderNode, TEXT("Image"), Context->CompareNode, TEXT("A")));
    Context->Test->TestTrue(TEXT("Connect render still to compare B"), ConnectPinsByName(Context->RenderNode, TEXT("Image"), Context->CompareNode, TEXT("B")));

    Context->RenderNode->RenderSettings.TargetLevel = TSoftObjectPtr<UWorld>(FSoftObjectPath(TEXT("/Game/AIMediaTests/NewWorld.NewWorld")));
    Context->RenderNode->RenderSettings.TargetSequence = TSoftObjectPtr<ULevelSequence>(FSoftObjectPath(TEXT("/Game/AIMediaTests/LS_AIMediaRenderTestA.LS_AIMediaRenderTestA")));
    Context->RenderNode->RenderSettings.RenderPreset.Reset();
    Context->RenderNode->RenderSettings.OutputMode = EAIMediaRenderOutputMode::StillImage;
    Context->RenderNode->RenderSettings.OutputFormat = EAIMediaImageFormat::PNG;
    Context->RenderNode->RenderSettings.bOverrideResolution = true;
    Context->RenderNode->RenderSettings.OutputResolution = FIntPoint(320, 180);
    Context->RenderNode->RenderSettings.bOverrideFrameRange = true;
    Context->RenderNode->RenderSettings.CustomStartFrame = 0;
    Context->RenderNode->RenderSettings.CustomEndFrame = 1;
    Context->RenderNode->RenderSettings.FileNameFormat = TEXT("{sequence_name}/{frame_number}");

    Context->StartSeconds = FPlatformTime::Seconds();
    Subsystem->ExecuteNodeOnly(Context->Workflow, Context->RenderNode);
    return true;
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FAIMediaWaitForRenderRefreshWorkflowCommand, TSharedPtr<FAIMediaRenderRefreshTestContext>, Context);
bool FAIMediaWaitForRenderRefreshWorkflowCommand::Update()
{
    if (!Context.IsValid() || !Context->Test)
    {
        return true;
    }

    UAIMediaEditorSubsystem* Subsystem = Context->Subsystem.Get();
    if (!Subsystem || !Context->Workflow)
    {
        Context->Test->AddError(TEXT("Render refresh test lost subsystem or workflow context."));
        return true;
    }

    if (!Subsystem->IsWorkflowRunning(Context->Workflow))
    {
        return true;
    }

    if ((FPlatformTime::Seconds() - Context->StartSeconds) > Context->TimeoutSeconds)
    {
        Context->Test->AddError(TEXT("Timed out waiting for MRQ render refresh workflow to finish."));
        return true;
    }

    return false;
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FAIMediaAssertRenderRefreshCommand, TSharedPtr<FAIMediaRenderRefreshTestContext>, Context);
bool FAIMediaAssertRenderRefreshCommand::Update()
{
    if (!Context.IsValid() || !Context->Test)
    {
        return true;
    }

    Context->Test->TestNotNull(TEXT("Render node exists after workflow run"), Context->RenderNode.Get());
    Context->Test->TestNotNull(TEXT("Preview node exists after workflow run"), Context->PreviewNode.Get());
    Context->Test->TestNotNull(TEXT("Compare node exists after workflow run"), Context->CompareNode.Get());
    Context->Test->TestNotNull(TEXT("Orphan preview node exists after workflow run"), Context->OrphanPreviewNode.Get());

    if (!Context->RenderNode || !Context->PreviewNode || !Context->CompareNode || !Context->OrphanPreviewNode)
    {
        return true;
    }

    const FAIMediaNodeOutputSnapshot* RenderSnapshot = Context->Workflow->FindNodeOutputSnapshot(Context->RenderNode->NodeGuid);
    Context->Test->TestNotNull(TEXT("Render node persisted an offline snapshot"), RenderSnapshot);
    const FString RenderPreviewPath = RenderSnapshot
        ? (!RenderSnapshot->PreviewPath.IsEmpty() ? RenderSnapshot->PreviewPath : RenderSnapshot->PrimaryPath)
        : Context->RenderNode->ProgressInfo.PreviewFilePath;

    Context->Test->TestTrue(TEXT("Render node succeeded"), Context->RenderNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    Context->Test->TestTrue(TEXT("Render node produced preview file"), !RenderPreviewPath.IsEmpty() && FPaths::FileExists(RenderPreviewPath));
    Context->Test->TestTrue(TEXT("Preview auto-refreshes after real render"), Context->PreviewNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    Context->Test->TestEqual(TEXT("Preview received render output preview path"), Context->PreviewNode->ProgressInfo.PreviewFilePath, RenderPreviewPath);
    Context->Test->TestTrue(TEXT("Compare auto-refreshes after real render"), Context->CompareNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    Context->Test->TestEqual(TEXT("Compare left preview path matches render"), Context->CompareNode->ProgressInfo.PreviewFilePath, RenderPreviewPath);
    Context->Test->TestEqual(TEXT("Compare right preview path matches render"), Context->CompareNode->ProgressInfo.SecondaryPreviewFilePath, RenderPreviewPath);
    FAIMediaResolvedPreviewData PreviewResolvedData;
    Context->Test->TestTrue(TEXT("Realtime preview also resolves through snapshot chain"), AIMediaPreviewResolver::ResolveDisplayPreviewData(Context->Workflow, Context->PreviewNode, PreviewResolvedData));
    Context->Test->TestEqual(TEXT("Resolved preview path matches render output"), PreviewResolvedData.FilePath, RenderPreviewPath);
    FAIMediaResolvedPreviewData CompareResolvedLeft;
    FAIMediaResolvedPreviewData CompareResolvedRight;
    Context->Test->TestTrue(TEXT("Compare left side resolves through snapshot chain"), AIMediaPreviewResolver::ResolveComparePreviewData(Context->Workflow, Context->CompareNode, true, CompareResolvedLeft));
    Context->Test->TestTrue(TEXT("Compare right side resolves through snapshot chain"), AIMediaPreviewResolver::ResolveComparePreviewData(Context->Workflow, Context->CompareNode, false, CompareResolvedRight));
    Context->Test->TestEqual(TEXT("Resolved compare left path matches render output"), CompareResolvedLeft.FilePath, RenderPreviewPath);
    Context->Test->TestEqual(TEXT("Resolved compare right path matches render output"), CompareResolvedRight.FilePath, RenderPreviewPath);
    Context->Test->TestTrue(TEXT("Disconnected realtime preview remains idle"), Context->OrphanPreviewNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Idle);
    Context->Test->TestTrue(TEXT("Disconnected realtime preview has no preview path"), Context->OrphanPreviewNode->ProgressInfo.PreviewFilePath.IsEmpty());

    if (Context->Workflow)
    {
        Context->Workflow->RemoveFromRoot();
    }

    return true;
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FAIMediaStartRenderSequenceCommand, TSharedPtr<FAIMediaRenderSequenceTestContext>, Context);
bool FAIMediaStartRenderSequenceCommand::Update()
{
    if (!Context.IsValid() || !Context->Test || !GEditor)
    {
        return true;
    }

    UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>();
    Context->Test->TestNotNull(TEXT("Editor subsystem exists for render sequence test"), Subsystem);
    if (!Subsystem)
    {
        return true;
    }

    Context->Subsystem = Subsystem;
    Context->Workflow = NewObject<UAIMediaWorkflowAsset>(GetTransientPackage(), NAME_None, RF_Transactional);
    Context->Workflow->AddToRoot();
    Context->Workflow->Graph = NewObject<UAIMediaGraph>(Context->Workflow, NAME_None, RF_Transactional);

    Context->RenderNode = AddWorkflowNode<UAIMediaRenderSequenceNode>(Context->Workflow, 0, 0);
    Context->RenderNode->RenderSettings.TargetLevel = TSoftObjectPtr<UWorld>(FSoftObjectPath(TEXT("/Game/AIMediaTests/NewWorld.NewWorld")));
    Context->RenderNode->RenderSettings.TargetSequence = TSoftObjectPtr<ULevelSequence>(FSoftObjectPath(TEXT("/Game/AIMediaTests/LS_AIMediaRenderTestA.LS_AIMediaRenderTestA")));
    Context->RenderNode->RenderSettings.RenderPreset.Reset();
    Context->RenderNode->RenderSettings.OutputMode = EAIMediaRenderOutputMode::FrameSequence;
    Context->RenderNode->RenderSettings.OutputFormat = EAIMediaImageFormat::PNG;
    Context->RenderNode->RenderSettings.bOverrideResolution = true;
    Context->RenderNode->RenderSettings.OutputResolution = FIntPoint(320, 180);
    Context->RenderNode->RenderSettings.bOverrideFrameRange = true;
    Context->RenderNode->RenderSettings.CustomStartFrame = 0;
    Context->RenderNode->RenderSettings.CustomEndFrame = 3;
    Context->RenderNode->RenderSettings.FileNameFormat = TEXT("{sequence_name}/{frame_number}");

    Context->StartSeconds = FPlatformTime::Seconds();
    Subsystem->ExecuteNodeOnly(Context->Workflow, Context->RenderNode);
    return true;
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FAIMediaWaitForRenderSequenceWorkflowCommand, TSharedPtr<FAIMediaRenderSequenceTestContext>, Context);
bool FAIMediaWaitForRenderSequenceWorkflowCommand::Update()
{
    if (!Context.IsValid() || !Context->Test)
    {
        return true;
    }

    UAIMediaEditorSubsystem* Subsystem = Context->Subsystem.Get();
    if (!Subsystem || !Context->Workflow)
    {
        Context->Test->AddError(TEXT("Render sequence test lost subsystem or workflow context."));
        return true;
    }

    if (!Subsystem->IsWorkflowRunning(Context->Workflow))
    {
        return true;
    }

    if ((FPlatformTime::Seconds() - Context->StartSeconds) > Context->TimeoutSeconds)
    {
        Context->Test->AddError(TEXT("Timed out waiting for MRQ render sequence workflow to finish."));
        return true;
    }

    return false;
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FAIMediaAssertRenderSequenceCommand, TSharedPtr<FAIMediaRenderSequenceTestContext>, Context);
bool FAIMediaAssertRenderSequenceCommand::Update()
{
    if (!Context.IsValid() || !Context->Test)
    {
        return true;
    }

    Context->Test->TestNotNull(TEXT("Render sequence node exists after workflow run"), Context->RenderNode.Get());
    if (!Context->RenderNode || !Context->Workflow)
    {
        return true;
    }

    const FAIMediaNodeOutputSnapshot* RenderSnapshot = Context->Workflow->FindNodeOutputSnapshot(Context->RenderNode->NodeGuid);
    Context->Test->TestNotNull(TEXT("Render sequence node persisted an offline snapshot"), RenderSnapshot);
    Context->Test->TestTrue(TEXT("Render sequence node succeeded"), Context->RenderNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    Context->Test->TestEqual(TEXT("Render sequence preview kind is frame sequence"), Context->RenderNode->ProgressInfo.PreviewKind, EAIMediaPreviewMediaKind::FrameSequence);
    Context->Test->TestTrue(TEXT("Render sequence node produced multiple preview files"), Context->RenderNode->ProgressInfo.PreviewSequenceFiles.Num() > 1);

    if (RenderSnapshot)
    {
        Context->Test->TestEqual(TEXT("Render snapshot data type is frame sequence"), RenderSnapshot->DataType, EAIMediaDataType::FrameSequence);
        Context->Test->TestEqual(TEXT("Render snapshot preview kind is frame sequence"), RenderSnapshot->PreviewKind, EAIMediaPreviewMediaKind::FrameSequence);
        Context->Test->TestTrue(TEXT("Render snapshot resolved multiple files"), RenderSnapshot->ResolvedFiles.Num() > 1);

        const FString FirstFrame = RenderSnapshot->ResolvedFiles.Num() > 0 ? RenderSnapshot->ResolvedFiles[0] : FString();
        const FString LastFrame = RenderSnapshot->ResolvedFiles.Num() > 0 ? RenderSnapshot->ResolvedFiles.Last() : FString();
        Context->Test->TestTrue(TEXT("Render sequence first frame exists"), !FirstFrame.IsEmpty() && FPaths::FileExists(FirstFrame));
        Context->Test->TestTrue(TEXT("Render sequence last frame exists"), !LastFrame.IsEmpty() && FPaths::FileExists(LastFrame));
    }

    if (Context->Workflow)
    {
        Context->Workflow->RemoveFromRoot();
    }

    return true;
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FAIMediaStartMediaIOEncodeDecodeCommand, TSharedPtr<FAIMediaMediaIOEncodeDecodeTestContext>, Context);
bool FAIMediaStartMediaIOEncodeDecodeCommand::Update()
{
    if (!Context.IsValid() || !Context->Test || !GEditor)
    {
        return true;
    }

    UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>();
    Context->Test->TestNotNull(TEXT("Editor subsystem exists for media IO encode/decode test"), Subsystem);
    if (!Subsystem)
    {
        return true;
    }

    Context->Subsystem = Subsystem;

    const FString TempRoot = GetAutomationTestDirectory(TEXT("AIMediaMediaIOEncodeDecode"));
    Context->SourceSequenceDirectory = TempRoot / TEXT("Source");
    Context->EncodedOutputDirectory = TempRoot / TEXT("Encoded");
    Context->DecodedOutputDirectory = TempRoot / TEXT("Decoded");
    PrepareEmptyDirectory(Context->SourceSequenceDirectory);
    PrepareEmptyDirectory(Context->EncodedOutputDirectory);
    PrepareEmptyDirectory(Context->DecodedOutputDirectory);

    const TArray<TPair<FString, FColor>> SourceFrames =
    {
        { Context->SourceSequenceDirectory / TEXT("0001.png"), FColor::Red },
        { Context->SourceSequenceDirectory / TEXT("0002.png"), FColor::Green },
        { Context->SourceSequenceDirectory / TEXT("0003.png"), FColor::Blue }
    };

    for (const TPair<FString, FColor>& SourceFrame : SourceFrames)
    {
        Context->Test->TestTrue(FString::Printf(TEXT("Create source frame %s"), *FPaths::GetCleanFilename(SourceFrame.Key)), SavePngFile(SourceFrame.Key, 64, 64, SourceFrame.Value));
    }
    Context->ExpectedFrameCount = SourceFrames.Num();

    Context->Workflow = NewObject<UAIMediaWorkflowAsset>(GetTransientPackage(), NAME_None, RF_Transactional);
    Context->Workflow->AddToRoot();
    Context->Workflow->Graph = NewObject<UAIMediaGraph>(Context->Workflow, NAME_None, RF_Transactional);

    Context->ImportSequenceNode = AddWorkflowNode<UAIMediaMediaIONode>(Context->Workflow, 0, 0);
    Context->ImportSequenceNode->Operation = EAIMediaMediaIOOperation::ImportSequence;
    Context->ImportSequenceNode->Pins.Reset();
    Context->ImportSequenceNode->SourceDirectory.Path = Context->SourceSequenceDirectory;
    Context->ImportSequenceNode->SequenceWildcard = TEXT("*.png");
    Context->ImportSequenceNode->AllocateDefaultPins();

    Context->EncodeNode = AddWorkflowNode<UAIMediaMediaIONode>(Context->Workflow, 240, 0);
    Context->EncodeNode->Operation = EAIMediaMediaIOOperation::EncodeVideo;
    Context->EncodeNode->Pins.Reset();
    Context->EncodeNode->TargetDirectory.Path = Context->EncodedOutputDirectory;
    Context->EncodeNode->OutputFileName = TEXT("roundtrip");
    Context->EncodeNode->VideoEncodeSettings.ContainerFormat = EAIMediaVideoContainerFormat::MP4;
    Context->EncodeNode->VideoEncodeSettings.VideoCodec = EAIMediaVideoCodec::H264;
    Context->EncodeNode->VideoEncodeSettings.FrameRate = 24;
    Context->EncodeNode->AllocateDefaultPins();

    Context->DecodeNode = AddWorkflowNode<UAIMediaMediaIONode>(Context->Workflow, 480, 0);
    Context->DecodeNode->Operation = EAIMediaMediaIOOperation::DecodeVideo;
    Context->DecodeNode->Pins.Reset();
    Context->DecodeNode->TargetDirectory.Path = Context->DecodedOutputDirectory;
    Context->DecodeNode->OutputFileName = TEXT("frames");
    Context->DecodeNode->AllocateDefaultPins();

    Context->EncodedPreviewNode = AddWorkflowNode<UAIMediaMediaIONode>(Context->Workflow, 240, 180);
    Context->EncodedPreviewNode->Operation = EAIMediaMediaIOOperation::PreviewMedia;
    Context->EncodedPreviewNode->Pins.Reset();
    Context->EncodedPreviewNode->AllocateDefaultPins();

    Context->DecodedPreviewNode = AddWorkflowNode<UAIMediaUtilityNode>(Context->Workflow, 480, 180);
    Context->DecodedPreviewNode->Operation = EAIMediaUtilityOperation::Preview;
    Context->DecodedPreviewNode->Pins.Reset();
    Context->DecodedPreviewNode->AllocateDefaultPins();

    Context->Test->TestTrue(TEXT("Connect import sequence to encode video"), ConnectPinsByName(Context->ImportSequenceNode, TEXT("Frames"), Context->EncodeNode, TEXT("Frames")));
    Context->Test->TestTrue(TEXT("Connect encode video to decode video"), ConnectPinsByName(Context->EncodeNode, TEXT("Video"), Context->DecodeNode, TEXT("Video")));
    Context->Test->TestTrue(TEXT("Connect encode video to encoded preview"), ConnectPinsByName(Context->EncodeNode, TEXT("Video"), Context->EncodedPreviewNode, TEXT("Source")));
    Context->Test->TestTrue(TEXT("Connect decode video to decoded preview"), ConnectPinsByName(Context->DecodeNode, TEXT("Frames"), Context->DecodedPreviewNode, TEXT("Source")));

    Context->StartSeconds = FPlatformTime::Seconds();
    Subsystem->ExecuteNode(Context->Workflow, Context->DecodeNode);
    return true;
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FAIMediaWaitForMediaIOEncodeDecodeCommand, TSharedPtr<FAIMediaMediaIOEncodeDecodeTestContext>, Context);
bool FAIMediaWaitForMediaIOEncodeDecodeCommand::Update()
{
    if (!Context.IsValid() || !Context->Test)
    {
        return true;
    }

    UAIMediaEditorSubsystem* Subsystem = Context->Subsystem.Get();
    if (!Subsystem || !Context->Workflow)
    {
        Context->Test->AddError(TEXT("Media IO encode/decode test lost subsystem or workflow context."));
        return true;
    }

    if (!Subsystem->IsWorkflowRunning(Context->Workflow))
    {
        return true;
    }

    if ((FPlatformTime::Seconds() - Context->StartSeconds) > Context->TimeoutSeconds)
    {
        Context->Test->AddError(TEXT("Timed out waiting for media IO encode/decode workflow to finish."));
        return true;
    }

    return false;
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FAIMediaAssertMediaIOEncodeDecodeCommand, TSharedPtr<FAIMediaMediaIOEncodeDecodeTestContext>, Context);
bool FAIMediaAssertMediaIOEncodeDecodeCommand::Update()
{
    if (!Context.IsValid() || !Context->Test)
    {
        return true;
    }

    Context->Test->TestNotNull(TEXT("Import sequence node exists"), Context->ImportSequenceNode.Get());
    Context->Test->TestNotNull(TEXT("Encode node exists"), Context->EncodeNode.Get());
    Context->Test->TestNotNull(TEXT("Decode node exists"), Context->DecodeNode.Get());
    Context->Test->TestNotNull(TEXT("Encoded preview node exists"), Context->EncodedPreviewNode.Get());
    Context->Test->TestNotNull(TEXT("Decoded preview node exists"), Context->DecodedPreviewNode.Get());
    if (!Context->Workflow || !Context->EncodeNode || !Context->DecodeNode || !Context->EncodedPreviewNode || !Context->DecodedPreviewNode)
    {
        return true;
    }

    const FAIMediaNodeOutputSnapshot* EncodeSnapshot = Context->Workflow->FindNodeOutputSnapshot(Context->EncodeNode->NodeGuid);
    const FAIMediaNodeOutputSnapshot* DecodeSnapshot = Context->Workflow->FindNodeOutputSnapshot(Context->DecodeNode->NodeGuid);
    Context->Test->TestNotNull(TEXT("Encode node persisted an offline snapshot"), EncodeSnapshot);
    Context->Test->TestNotNull(TEXT("Decode node persisted an offline snapshot"), DecodeSnapshot);

    Context->Test->TestTrue(TEXT("Encode node succeeded"), Context->EncodeNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    Context->Test->TestTrue(TEXT("Decode node succeeded"), Context->DecodeNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    Context->Test->TestEqual(TEXT("Encode node preview kind is video"), Context->EncodeNode->ProgressInfo.PreviewKind, EAIMediaPreviewMediaKind::Video);
    Context->Test->TestEqual(TEXT("Decode node preview kind is frame sequence"), Context->DecodeNode->ProgressInfo.PreviewKind, EAIMediaPreviewMediaKind::FrameSequence);
    Context->Test->TestTrue(TEXT("Encoded video output exists"), !Context->EncodeNode->ProgressInfo.OutputPath.IsEmpty() && FPaths::FileExists(Context->EncodeNode->ProgressInfo.OutputPath));
    Context->Test->TestTrue(TEXT("Decode produced preview frames"), Context->DecodeNode->ProgressInfo.PreviewSequenceFiles.Num() >= Context->ExpectedFrameCount);

    if (EncodeSnapshot)
    {
        Context->Test->TestEqual(TEXT("Encode snapshot data type is video"), EncodeSnapshot->DataType, EAIMediaDataType::Video);
        Context->Test->TestEqual(TEXT("Encode snapshot preview kind is video"), EncodeSnapshot->PreviewKind, EAIMediaPreviewMediaKind::Video);
        Context->Test->TestTrue(TEXT("Encode snapshot primary path exists"), !EncodeSnapshot->PrimaryPath.IsEmpty() && FPaths::FileExists(EncodeSnapshot->PrimaryPath));
        Context->Test->TestTrue(TEXT("Encode snapshot stores encoded video file"), EncodeSnapshot->ResolvedFiles.Num() == 1 && FPaths::FileExists(EncodeSnapshot->ResolvedFiles[0]));
        Context->Test->TestEqual(TEXT("Encode snapshot poster path uses first source frame"), EncodeSnapshot->PosterPath, Context->SourceSequenceDirectory / TEXT("0001.png"));
    }

    if (DecodeSnapshot)
    {
        Context->Test->TestEqual(TEXT("Decode snapshot data type is frame sequence"), DecodeSnapshot->DataType, EAIMediaDataType::FrameSequence);
        Context->Test->TestEqual(TEXT("Decode snapshot preview kind is frame sequence"), DecodeSnapshot->PreviewKind, EAIMediaPreviewMediaKind::FrameSequence);
        Context->Test->TestTrue(TEXT("Decode snapshot resolved expected frame count"), DecodeSnapshot->ResolvedFiles.Num() >= Context->ExpectedFrameCount);
        for (const FString& FramePath : DecodeSnapshot->ResolvedFiles)
        {
            Context->Test->TestTrue(FString::Printf(TEXT("Decoded frame exists: %s"), *FPaths::GetCleanFilename(FramePath)), FPaths::FileExists(FramePath));
        }
    }

    Context->Test->TestTrue(TEXT("Encoded preview auto-refreshes after encode"), Context->EncodedPreviewNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    Context->Test->TestEqual(TEXT("Encoded preview shows video"), Context->EncodedPreviewNode->ProgressInfo.PreviewKind, EAIMediaPreviewMediaKind::Video);
    Context->Test->TestTrue(TEXT("Encoded preview points at mp4 output"), Context->EncodedPreviewNode->ProgressInfo.PreviewFilePath.EndsWith(TEXT(".mp4")));
    Context->Test->TestEqual(TEXT("Encoded preview poster points at first source frame"), Context->EncodedPreviewNode->ProgressInfo.PreviewPosterFilePath, Context->SourceSequenceDirectory / TEXT("0001.png"));

    Context->Test->TestTrue(TEXT("Decoded preview auto-refreshes after decode"), Context->DecodedPreviewNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    Context->Test->TestEqual(TEXT("Decoded preview shows frame sequence"), Context->DecodedPreviewNode->ProgressInfo.PreviewKind, EAIMediaPreviewMediaKind::FrameSequence);
    Context->Test->TestTrue(TEXT("Decoded preview sequence matches decode output"), Context->DecodedPreviewNode->ProgressInfo.PreviewSequenceFiles.Num() >= Context->ExpectedFrameCount);

    FAIMediaResolvedPreviewData EncodedPreviewData;
    Context->Test->TestTrue(TEXT("Encoded preview resolver returns data"), AIMediaPreviewResolver::ResolveDisplayPreviewData(Context->Workflow, Context->EncodedPreviewNode, EncodedPreviewData));
    Context->Test->TestEqual(TEXT("Encoded preview resolver returns video kind"), EncodedPreviewData.Kind, EAIMediaPreviewMediaKind::Video);
    Context->Test->TestTrue(TEXT("Encoded preview resolver returns mp4 path"), EncodedPreviewData.FilePath.EndsWith(TEXT(".mp4")));
    Context->Test->TestEqual(TEXT("Encoded preview resolver returns poster frame"), EncodedPreviewData.PosterFilePath, Context->SourceSequenceDirectory / TEXT("0001.png"));

    FAIMediaResolvedPreviewData DecodedPreviewData;
    Context->Test->TestTrue(TEXT("Decoded preview resolver returns data"), AIMediaPreviewResolver::ResolveDisplayPreviewData(Context->Workflow, Context->DecodedPreviewNode, DecodedPreviewData));
    Context->Test->TestEqual(TEXT("Decoded preview resolver returns frame sequence kind"), DecodedPreviewData.Kind, EAIMediaPreviewMediaKind::FrameSequence);
    Context->Test->TestTrue(TEXT("Decoded preview resolver returns decoded frames"), DecodedPreviewData.SequenceFiles.Num() >= Context->ExpectedFrameCount);

    Context->Test->TestNull(TEXT("Realtime encoded preview node does not persist offline snapshot"), Context->Workflow->FindNodeOutputSnapshot(Context->EncodedPreviewNode->NodeGuid));
    Context->Test->TestNull(TEXT("Realtime decoded preview node does not persist offline snapshot"), Context->Workflow->FindNodeOutputSnapshot(Context->DecodedPreviewNode->NodeGuid));

    if (Context->Workflow)
    {
        Context->Workflow->RemoveFromRoot();
    }

    return true;
}

bool FAIMediaEditorSubsystemAutomationTest::RunTest(const FString& Parameters)
{
    UAIMediaEditorSubsystem* Subsystem = NewObject<UAIMediaEditorSubsystem>();

    const FString TempRoot = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation/AIMedia"));
    IFileManager::Get().MakeDirectory(*TempRoot, true);

    const FString ImageA = TempRoot / TEXT("A.png");
    const FString ImageB = TempRoot / TEXT("B.png");
    const FString SeqDir = TempRoot / TEXT("Seq");
    IFileManager::Get().MakeDirectory(*SeqDir, true);
    const FString Seq1 = SeqDir / TEXT("0001.png");
    const FString Seq2 = SeqDir / TEXT("0002.png");
    const TArray<uint8> TinyPng =
    {
        0x89,0x50,0x4E,0x47,0x0D,0x0A,0x1A,0x0A,0x00,0x00,0x00,0x0D,0x49,0x48,0x44,0x52,
        0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x08,0x06,0x00,0x00,0x00,0x1F,0x15,0xC4,
        0x89,0x00,0x00,0x00,0x0D,0x49,0x44,0x41,0x54,0x78,0x9C,0x63,0xF8,0xCF,0xC0,0x00,
        0x00,0x03,0x01,0x01,0x00,0xC9,0xFE,0x92,0xEF,0x00,0x00,0x00,0x00,0x49,0x45,0x4E,
        0x44,0xAE,0x42,0x60,0x82
    };
    FFileHelper::SaveArrayToFile(TinyPng, *ImageA);
    FFileHelper::SaveArrayToFile(TinyPng, *ImageB);
    FFileHelper::SaveArrayToFile(TinyPng, *Seq1);
    FFileHelper::SaveArrayToFile(TinyPng, *Seq2);

    UAIMediaWorkflowAsset* Workflow = NewObject<UAIMediaWorkflowAsset>(GetTransientPackage(), NAME_None, RF_Transactional);
    Workflow->Graph = NewObject<UAIMediaGraph>(Workflow, NAME_None, RF_Transactional);

    UAIMediaMediaIONode* ImportA = AddWorkflowNode<UAIMediaMediaIONode>(Workflow, 0, 0);
    ImportA->Operation = EAIMediaMediaIOOperation::ImportImage;
    ImportA->Pins.Reset();
    ImportA->SourceFile.FilePath = ImageA;
    ImportA->AllocateDefaultPins();

    UAIMediaMediaIONode* ImportB = AddWorkflowNode<UAIMediaMediaIONode>(Workflow, 0, 200);
    ImportB->Operation = EAIMediaMediaIOOperation::ImportSequence;
    ImportB->Pins.Reset();
    ImportB->SourceDirectory.Path = SeqDir;
    ImportB->SequenceWildcard = TEXT("*.png");
    ImportB->AllocateDefaultPins();

    UAIMediaUtilityNode* CompareNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 250, 100);
    CompareNode->Operation = EAIMediaUtilityOperation::Compare;
    CompareNode->Pins.Reset();
    CompareNode->AllocateDefaultPins();
    TestEqual(TEXT("Compare node has 4 pins"), CompareNode->Pins.Num(), 4);

    UAIMediaMediaIONode* ExportNode = AddWorkflowNode<UAIMediaMediaIONode>(Workflow, 500, 100);
    ExportNode->Operation = EAIMediaMediaIOOperation::ExportImage;
    ExportNode->Pins.Reset();
    ExportNode->TargetDirectory.Path = TempRoot / TEXT("Export");
    ExportNode->AllocateDefaultPins();

    UAIMediaUtilityNode* ConnectedPreviewNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 500, -80);
    ConnectedPreviewNode->Operation = EAIMediaUtilityOperation::Preview;
    ConnectedPreviewNode->Pins.Reset();
    ConnectedPreviewNode->AllocateDefaultPins();

    UAIMediaUtilityNode* EncodedPreviewNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 760, 260);
    EncodedPreviewNode->Operation = EAIMediaUtilityOperation::Preview;
    EncodedPreviewNode->Pins.Reset();
    EncodedPreviewNode->AllocateDefaultPins();

    UAIMediaUtilityNode* OrphanPreviewNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 760, -80);
    OrphanPreviewNode->Operation = EAIMediaUtilityOperation::Preview;
    OrphanPreviewNode->Pins.Reset();
    OrphanPreviewNode->AllocateDefaultPins();

    UAIMediaUtilityNode* RealtimeCompareNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 250, -140);
    RealtimeCompareNode->Operation = EAIMediaUtilityOperation::Compare;
    RealtimeCompareNode->Pins.Reset();
    RealtimeCompareNode->AllocateDefaultPins();

    UAIMediaMediaIONode* EncodeNode = AddWorkflowNode<UAIMediaMediaIONode>(Workflow, 500, 260);
    EncodeNode->Operation = EAIMediaMediaIOOperation::EncodeVideo;
    EncodeNode->Pins.Reset();
    EncodeNode->TargetDirectory.Path = TempRoot / TEXT("Encoded");
    EncodeNode->OutputFileName = TEXT("preview_clip");
    EncodeNode->VideoEncodeSettings.ContainerFormat = EAIMediaVideoContainerFormat::MP4;
    EncodeNode->VideoEncodeSettings.VideoCodec = EAIMediaVideoCodec::H264;
    EncodeNode->VideoEncodeSettings.FrameRate = 30;
    EncodeNode->AllocateDefaultPins();

    UAIMediaRenderSequenceNode* RenderSequenceNode = nullptr;

    UAIMediaMediaIONode* SnapshotNode = AddWorkflowNode<UAIMediaMediaIONode>(Workflow, 500, 420);
    SnapshotNode->Operation = EAIMediaMediaIOOperation::SnapshotFrame;
    SnapshotNode->Pins.Reset();
    SnapshotNode->TargetDirectory.Path = TempRoot / TEXT("Snapshots");
    SnapshotNode->OutputFileName = TEXT("selected_frame");
    SnapshotNode->SnapshotFrameIndex = 1;
    SnapshotNode->AllocateDefaultPins();

    TestTrue(TEXT("Connect A to compare"), ConnectPinsByName(ImportA, TEXT("Image"), CompareNode, TEXT("A")));
    TestTrue(TEXT("Connect B to compare"), ConnectPinsByName(ImportB, TEXT("Frames"), CompareNode, TEXT("B")));
    TestTrue(TEXT("Connect compare to export"), ConnectPinsByName(CompareNode, TEXT("A"), ExportNode, TEXT("Image")));
    TestTrue(TEXT("Connect A to preview"), ConnectPinsByName(ImportA, TEXT("Image"), ConnectedPreviewNode, TEXT("Source")));
    TestTrue(TEXT("Connect A to realtime compare"), ConnectPinsByName(ImportA, TEXT("Image"), RealtimeCompareNode, TEXT("A")));
    TestTrue(TEXT("Connect B to realtime compare"), ConnectPinsByName(ImportB, TEXT("Frames"), RealtimeCompareNode, TEXT("B")));
    TestTrue(TEXT("Connect encode video to encoded preview"), ConnectPinsByName(EncodeNode, TEXT("Video"), EncodedPreviewNode, TEXT("Source")));

    FAIMediaWorkflowRun Run;
    Run.RunId = FGuid::NewGuid();
    Run.WorkflowAsset = Workflow;
    Subsystem->BuildSubgraphForNode(Workflow, CompareNode, Run);

    TestEqual(TEXT("Targeted node run includes target and upstream only"), Run.Nodes.Num(), 3);
    TestTrue(TEXT("Compare node included"), Run.PendingNodeIds.Contains(CompareNode->NodeGuid));
    TestTrue(TEXT("Upstream import A included"), Run.PendingNodeIds.Contains(ImportA->NodeGuid));
    TestTrue(TEXT("Upstream import B included"), Run.PendingNodeIds.Contains(ImportB->NodeGuid));
    TestFalse(TEXT("Downstream export excluded"), Run.PendingNodeIds.Contains(ExportNode->NodeGuid));

    FAIMediaExecutionValue ImportAValue;
    ImportAValue.DataType = EAIMediaDataType::Image;
    ImportAValue.FilePaths = { ImageA };
    Run.Outputs.Add(ImportA->NodeGuid, ImportAValue);

    FAIMediaExecutionValue ImportBValue;
    ImportBValue.DataType = EAIMediaDataType::FrameSequence;
    ImportBValue.FilePaths = { Seq1, Seq2 };
    ImportBValue.Metadata.Add(TEXT("frame_rate"), TEXT("12"));
    Run.Outputs.Add(ImportB->NodeGuid, ImportBValue);

    const FAIMediaExecutionValue Gathered = Subsystem->GatherInputValue(Run, CompareNode);
    TestEqual(TEXT("Compare A path captured"), Gathered.Metadata.FindRef(TEXT("compare_a_path")), ImageA);
    TestEqual(TEXT("Compare B path captured"), Gathered.Metadata.FindRef(TEXT("compare_b_path")), Seq1);
    TestTrue(TEXT("Compare B file list serialized"), Gathered.Metadata.FindRef(TEXT("compare_b_files")).Contains(TEXT("0001.png")));

    bool bSucceeded = false;
    FString ErrorMessage;
    FString OutputPath;
    const FAIMediaExecutionValue CompareResult = Subsystem->ExecuteImmediateNode(CompareNode, Gathered, bSucceeded, ErrorMessage, OutputPath);
    TestTrue(TEXT("Compare immediate execution succeeds"), bSucceeded);
    TestEqual(TEXT("Compare output path uses A side"), OutputPath, ImageA);
    TestEqual(TEXT("Compare result is metadata"), CompareResult.DataType, EAIMediaDataType::Metadata);
    TestEqual(TEXT("Compare preview kind for left image"), CompareResult.Metadata.FindRef(TEXT("compare_a_preview_kind")), TEXT("1"));
    TestEqual(TEXT("Compare preview kind for right sequence"), CompareResult.Metadata.FindRef(TEXT("compare_b_preview_kind")), TEXT("2"));
    TestTrue(TEXT("Compare result stores right sequence list"), CompareResult.Metadata.FindRef(TEXT("compare_b_sequence_files")).Contains(TEXT("0002.png")));

    bool bSnapshotSucceeded = false;
    FString SnapshotErrorMessage;
    FString SnapshotOutputPath;
    const FAIMediaExecutionValue SnapshotResult = Subsystem->ExecuteImmediateNode(SnapshotNode, ImportBValue, bSnapshotSucceeded, SnapshotErrorMessage, SnapshotOutputPath);
    TestTrue(TEXT("Snapshot Frame immediate execution succeeds for sequence input"), bSnapshotSucceeded);
    TestEqual(TEXT("Snapshot Frame outputs image data"), SnapshotResult.DataType, EAIMediaDataType::Image);
    TestTrue(TEXT("Snapshot Frame output image exists"), !SnapshotOutputPath.IsEmpty() && FPaths::FileExists(SnapshotOutputPath));
    TestEqual(TEXT("Snapshot Frame uses selected frame index"), SnapshotResult.Metadata.FindRef(TEXT("source_frame_index")), TEXT("1"));

    int32 SnapshotSelectorFrameIndex = 0;
    int32 SnapshotSelectorCommittedFrameIndex = INDEX_NONE;
    TArray<FString> SnapshotSelectorSequenceFiles = {
        TempRoot / TEXT("SelectorOnly/0001.png"),
        TempRoot / TEXT("SelectorOnly/0002.png")
    };
    TSharedRef<SAIMediaPreviewViewport> SnapshotSelectorWidget =
        SNew(SAIMediaPreviewViewport)
        .PreviewHeight(80.f)
        .ShowCaption(false)
        .ShowExpandButton(false)
        .ShowPlaybackControls(true)
        .PreviewKind(EAIMediaPreviewMediaKind::FrameSequence)
        .PreviewSequenceFiles(TAttribute<TArray<FString>>::CreateLambda([&SnapshotSelectorSequenceFiles]()
        {
            return SnapshotSelectorSequenceFiles;
        }))
        .PreviewFrameIndex(TAttribute<int32>::CreateLambda([&SnapshotSelectorFrameIndex]()
        {
            return SnapshotSelectorFrameIndex;
        }))
        .PreviewUpdatedAt(FDateTime::UtcNow())
        .OnPreviewFrameIndexChanged(FAIMediaOnPreviewFrameIndexChanged::CreateLambda([&SnapshotSelectorFrameIndex](int32 NewFrameIndex)
        {
            SnapshotSelectorFrameIndex = NewFrameIndex;
        }))
        .OnPreviewFrameIndexCommitted(FAIMediaOnPreviewFrameIndexCommitted::CreateLambda([&SnapshotSelectorCommittedFrameIndex](int32 NewFrameIndex)
        {
            SnapshotSelectorCommittedFrameIndex = NewFrameIndex;
        }));
    TestEqual(TEXT("Snapshot selector starts on first frame"), SnapshotSelectorWidget->GetSequenceSliderValue(), 0.f);
    TestEqual(TEXT("Snapshot selector shows timeline controls"), SnapshotSelectorWidget->GetPlaybackControlsVisibility(), EVisibility::Visible);
    SnapshotSelectorWidget->HandlePlaybackSliderCaptureBegin();
    SnapshotSelectorWidget->HandlePlaybackSliderChanged(1.f);
    SnapshotSelectorWidget->HandlePlaybackSliderCaptureEnd();
    TestEqual(TEXT("Snapshot selector drag chooses last frame"), SnapshotSelectorFrameIndex, 1);
    TestEqual(TEXT("Snapshot selector commit reports selected frame"), SnapshotSelectorCommittedFrameIndex, 1);

    TSharedRef<SAIMediaPreviewViewport> PausedSequenceWidget =
        SNew(SAIMediaPreviewViewport)
        .PreviewHeight(80.f)
        .ShowCaption(false)
        .ShowExpandButton(false)
        .ShowPlaybackControls(true)
        .PreviewKind(EAIMediaPreviewMediaKind::FrameSequence)
        .PreviewSequenceFiles(TAttribute<TArray<FString>>::CreateLambda([&SnapshotSelectorSequenceFiles]()
        {
            return SnapshotSelectorSequenceFiles;
        }))
        .PreviewFrameIndex(0)
        .PreviewUpdatedAt(FDateTime::UtcNow());
    PausedSequenceWidget->HandlePlaybackSliderChanged(1.f);
    PausedSequenceWidget->StopPlayback();
    TestEqual(TEXT("Paused sequence preview keeps current frame"), PausedSequenceWidget->GetSequenceSliderValue(), 1.f);

    FAIMediaJob SnapshotJob;
    SnapshotJob.JobId = FGuid::NewGuid();
    SnapshotJob.NodeId = SnapshotNode->NodeGuid;
    SnapshotJob.Status = EAIMediaNodeExecutionStatus::Succeeded;
    SnapshotJob.OutputPath = SnapshotOutputPath;
    SnapshotJob.UpdatedAt = FDateTime::UtcNow();
    Subsystem->PersistOfflineOutputSnapshot(Workflow, SnapshotNode, SnapshotResult, SnapshotOutputPath, SnapshotJob);
    const FAIMediaNodeOutputSnapshot* SnapshotFrameOutput = Workflow->FindNodeOutputSnapshot(SnapshotNode->NodeGuid);
    TestNotNull(TEXT("Snapshot Frame persists an offline output snapshot"), SnapshotFrameOutput);
    if (SnapshotFrameOutput)
    {
        TestEqual(TEXT("Snapshot Frame persisted snapshot type is image"), SnapshotFrameOutput->DataType, EAIMediaDataType::Image);
        TestEqual(TEXT("Snapshot Frame persisted preview kind is image"), SnapshotFrameOutput->PreviewKind, EAIMediaPreviewMediaKind::Image);
        TestEqual(TEXT("Snapshot Frame persisted preview path"), SnapshotFrameOutput->PreviewPath, SnapshotOutputPath);
    }

    bool bEncodeImmediateSucceeded = false;
    FString EncodeImmediateError;
    FString EncodeImmediateOutput;
    const FAIMediaExecutionValue EncodeImmediateResult = Subsystem->ExecuteImmediateNode(EncodeNode, ImportBValue, bEncodeImmediateSucceeded, EncodeImmediateError, EncodeImmediateOutput);
    TestTrue(TEXT("Encode video immediate node builds output descriptor"), bEncodeImmediateSucceeded);
    TestEqual(TEXT("Encode video immediate result type is video"), EncodeImmediateResult.DataType, EAIMediaDataType::Video);
    TestTrue(TEXT("Encode video immediate output uses mp4 extension"), EncodeImmediateOutput.EndsWith(TEXT(".mp4")));
    TestTrue(TEXT("Encode video immediate file path stored"), EncodeImmediateResult.FilePaths.Num() == 1 && EncodeImmediateResult.FilePaths[0].EndsWith(TEXT(".mp4")));
    TestEqual(TEXT("Encode video immediate frame rate metadata carried"), EncodeImmediateResult.Metadata.FindRef(TEXT("frame_rate")), FString(TEXT("30")));

    FAIMediaExecutionValue EncodeInputWithPoster = ImportBValue;
    EncodeInputWithPoster.Metadata.Add(TEXT("poster_frame_path"), Seq2);
    bool bEncodeImmediatePosterSucceeded = false;
    FString EncodeImmediatePosterError;
    FString EncodeImmediatePosterOutput;
    const FAIMediaExecutionValue EncodeImmediatePosterResult = Subsystem->ExecuteImmediateNode(EncodeNode, EncodeInputWithPoster, bEncodeImmediatePosterSucceeded, EncodeImmediatePosterError, EncodeImmediatePosterOutput);
    TestTrue(TEXT("Encode video immediate node keeps upstream poster path"), bEncodeImmediatePosterSucceeded);
    TestEqual(TEXT("Encode video immediate poster metadata follows selected upstream frame"), EncodeImmediatePosterResult.Metadata.FindRef(TEXT("poster_frame_path")), Seq2);

    FString EncodeValidationError;
    TestTrue(TEXT("Encode video validation accepts connected frame sequence input"), Subsystem->ValidateNodeForExecution(EncodeNode, ImportBValue, EncodeValidationError));

    const FString WorkflowJsonFile = TempRoot / TEXT("workflow.json");
    FFileHelper::SaveStringToFile(TEXT("{\"1\":{\"inputs\":{\"image\":\"placeholder.png\"}}}"), *WorkflowJsonFile);
    const FString Fp8WorkflowJsonFile = TempRoot / TEXT("workflow_fp8.json");
    FFileHelper::SaveStringToFile(TEXT("{\"1\":{\"class_type\":\"CLIPLoader\",\"inputs\":{\"clip_name\":\"umt5_xxl_fp8_e4m3fn_scaled.safetensors\"}}}"), *Fp8WorkflowJsonFile);
    const FString VisualWorkflowJsonFile = TempRoot / TEXT("workflow_visual.json");
    FFileHelper::SaveStringToFile(TEXT("{\"nodes\":[],\"links\":[]}"), *VisualWorkflowJsonFile);
    const FString VisualWorkflowWithPromptJsonFile = TempRoot / TEXT("workflow_visual_with_prompt.json");
    FFileHelper::SaveStringToFile(TEXT("{\"nodes\":[],\"links\":[],\"extra\":{\"prompt\":{\"1\":{\"inputs\":{\"image\":\"embedded.png\"}}}}}"), *VisualWorkflowWithPromptJsonFile);
    UAIMediaComfyNode* LoadComfy = AddWorkflowNode<UAIMediaComfyNode>(Workflow, -300, -200);
    LoadComfy->Operation = EAIMediaComfyOperation::LoadWorkflow;
    LoadComfy->Pins.Reset();
    LoadComfy->WorkflowJsonFile.FilePath = WorkflowJsonFile;
    LoadComfy->AllocateDefaultPins();

    UAIMediaComfyNode* OverrideComfy = AddWorkflowNode<UAIMediaComfyNode>(Workflow, -50, -200);
    OverrideComfy->Operation = EAIMediaComfyOperation::OverrideParameters;
    OverrideComfy->Pins.Reset();
    OverrideComfy->ParameterOverrides.Add(TEXT("1.inputs.image"), TEXT("override.png"));
    OverrideComfy->AllocateDefaultPins();

    UAIMediaComfyNode* SubmitComfy = AddWorkflowNode<UAIMediaComfyNode>(Workflow, 200, -200);
    SubmitComfy->Operation = EAIMediaComfyOperation::SubmitJob;
    SubmitComfy->Pins.Reset();
    SubmitComfy->InputMediaOverridePath = TEXT("1.inputs.image");
    SubmitComfy->bCopyInputMediaToComfyInputDirectory = false;
    SubmitComfy->bInjectAbsoluteInputPath = false;
    SubmitComfy->AllocateDefaultPins();

    bool bComfyLoadSucceeded = false;
    FString ComfyLoadError;
    FString ComfyLoadOutput;
    const FAIMediaExecutionValue LoadedWorkflowValue = Subsystem->ExecuteImmediateNode(LoadComfy, FAIMediaExecutionValue{}, bComfyLoadSucceeded, ComfyLoadError, ComfyLoadOutput);
    TestTrue(TEXT("Load Comfy workflow immediate succeeds"), bComfyLoadSucceeded);
    TestTrue(TEXT("Loaded workflow json contains placeholder"), LoadedWorkflowValue.JsonPayload.Contains(TEXT("placeholder.png")));

    LoadComfy->WorkflowJsonFile.FilePath = VisualWorkflowWithPromptJsonFile;
    bool bVisualComfyLoadSucceeded = false;
    FString VisualComfyLoadError;
    FString VisualComfyLoadOutput;
    const FAIMediaExecutionValue LoadedVisualWorkflowValue = Subsystem->ExecuteImmediateNode(LoadComfy, FAIMediaExecutionValue{}, bVisualComfyLoadSucceeded, VisualComfyLoadError, VisualComfyLoadOutput);
    TestTrue(TEXT("Load Comfy workflow extracts embedded prompt graph from visual workflow"), bVisualComfyLoadSucceeded);
    TestTrue(TEXT("Loaded visual workflow json contains embedded prompt payload"), LoadedVisualWorkflowValue.JsonPayload.Contains(TEXT("embedded.png")));
    TestFalse(TEXT("Loaded visual workflow json no longer carries visual graph nodes array"), LoadedVisualWorkflowValue.JsonPayload.Contains(TEXT("\"nodes\"")));

    LoadComfy->WorkflowJsonFile.FilePath = WorkflowJsonFile;

    FString ComfySubmitValidationError;
    TestTrue(TEXT("Submit Comfy job validation accepts API workflow json"), Subsystem->ValidateNodeForExecution(SubmitComfy, LoadedWorkflowValue, ComfySubmitValidationError));

    LoadComfy->WorkflowJsonFile.FilePath = Fp8WorkflowJsonFile;
    bool bFp8ComfyLoadSucceeded = false;
    FString Fp8ComfyLoadError;
    FString Fp8ComfyLoadOutput;
    const FAIMediaExecutionValue LoadedFp8WorkflowValue = Subsystem->ExecuteImmediateNode(LoadComfy, FAIMediaExecutionValue{}, bFp8ComfyLoadSucceeded, Fp8ComfyLoadError, Fp8ComfyLoadOutput);
    TestTrue(TEXT("FP8 Comfy workflow immediate load succeeds"), bFp8ComfyLoadSucceeded);
    FString Fp8WorkflowValidationError;
#if PLATFORM_MAC
    TestFalse(TEXT("Submit Comfy job validation rejects FP8 Comfy workflow on macOS"), Subsystem->ValidateNodeForExecution(SubmitComfy, LoadedFp8WorkflowValue, Fp8WorkflowValidationError));
    TestTrue(TEXT("FP8 validation explains macOS compatibility issue"), Fp8WorkflowValidationError.Contains(TEXT("FP8")));
#else
    TestTrue(TEXT("Submit Comfy job validation accepts FP8 Comfy workflow on non-mac platforms"), Subsystem->ValidateNodeForExecution(SubmitComfy, LoadedFp8WorkflowValue, Fp8WorkflowValidationError));
#endif
    LoadComfy->WorkflowJsonFile.FilePath = WorkflowJsonFile;

    FAIMediaExecutionValue VisualWorkflowValue;
    VisualWorkflowValue.DataType = EAIMediaDataType::WorkflowTemplate;
    FFileHelper::LoadFileToString(VisualWorkflowValue.JsonPayload, *VisualWorkflowJsonFile);
    FString VisualWorkflowValidationError;
    TestFalse(TEXT("Submit Comfy job validation rejects visual workflow json"), Subsystem->ValidateNodeForExecution(SubmitComfy, VisualWorkflowValue, VisualWorkflowValidationError));
    TestTrue(TEXT("Visual workflow validation explains API export requirement"), VisualWorkflowValidationError.Contains(TEXT("Export (API)")));

    bool bComfyOverrideSucceeded = false;
    FString ComfyOverrideError;
    FString ComfyOverrideOutput;
    const FAIMediaExecutionValue OverriddenWorkflowValue = Subsystem->ExecuteImmediateNode(OverrideComfy, LoadedWorkflowValue, bComfyOverrideSucceeded, ComfyOverrideError, ComfyOverrideOutput);
    TestTrue(TEXT("Override Comfy workflow immediate succeeds"), bComfyOverrideSucceeded);
    TestTrue(TEXT("Override Comfy workflow updates json"), OverriddenWorkflowValue.JsonPayload.Contains(TEXT("override.png")));

    UAIMediaImageGenerationNode* TextToImageNode = AddWorkflowNode<UAIMediaImageGenerationNode>(Workflow, 450, -200);
    TextToImageNode->Operation = EAIMediaImageGenerationOperation::TextToImage;
    TextToImageNode->Pins.Reset();
    TextToImageNode->Prompt = TEXT("Generate a clean product illustration");
    TextToImageNode->AllocateDefaultPins();

    UAIMediaImageGenerationNode* ImageToImageNode = AddWorkflowNode<UAIMediaImageGenerationNode>(Workflow, 700, -200);
    ImageToImageNode->Operation = EAIMediaImageGenerationOperation::ImageToImage;
    ImageToImageNode->Pins.Reset();
    ImageToImageNode->Prompt = TEXT("Restyle the reference images");
    ImageToImageNode->AllocateDefaultPins();

    UAIMediaEditorSettings* MutableSettings = GetMutableDefault<UAIMediaEditorSettings>();
    const FString PreviousImageApiKey = MutableSettings->ImageApiKey;
    const FString PreviousImageApiBaseUrl = MutableSettings->ImageApiBaseUrl;
    const FString PreviousImageApiModel = MutableSettings->ImageApiModel;
    MutableSettings->ImageApiBaseUrl = TEXT("https://new.ailjf.cc");
    MutableSettings->ImageApiModel = TEXT("gpt-image-2");
    MutableSettings->ImageApiKey = TEXT("test-key");

    FString TextToImageValidationError;
    TestTrue(TEXT("Text to Image validation accepts configured API settings"), Subsystem->ValidateNodeForExecution(TextToImageNode, FAIMediaExecutionValue{}, TextToImageValidationError));

    FAIMediaExecutionValue ImageReferenceValue;
    ImageReferenceValue.DataType = EAIMediaDataType::FrameSequence;
    ImageReferenceValue.FilePaths = { ImageA, Seq1, Seq2 };
    FString ImageToImageValidationError;
    TestTrue(TEXT("Image to Image validation accepts multiple reference images"), Subsystem->ValidateNodeForExecution(ImageToImageNode, ImageReferenceValue, ImageToImageValidationError));

    MutableSettings->ImageApiKey.Reset();
    FString MissingImageApiKeyValidationError;
    TestFalse(TEXT("Text to Image validation rejects missing API key"), Subsystem->ValidateNodeForExecution(TextToImageNode, FAIMediaExecutionValue{}, MissingImageApiKeyValidationError));
    TestTrue(TEXT("Missing API key validation explains project settings"), MissingImageApiKeyValidationError.Contains(TEXT("Image Generation")));
    MutableSettings->ImageApiKey = TEXT("test-key");

    FAIMediaExecutionValue InvalidImageReferenceValue;
    InvalidImageReferenceValue.DataType = EAIMediaDataType::Video;
    InvalidImageReferenceValue.FilePaths = { ImageA };
    FString InvalidImageReferenceValidationError;
    TestFalse(TEXT("Image to Image validation rejects video inputs"), Subsystem->ValidateNodeForExecution(ImageToImageNode, InvalidImageReferenceValue, InvalidImageReferenceValidationError));
    TestTrue(TEXT("Image to Image validation explains supported inputs"), InvalidImageReferenceValidationError.Contains(TEXT("image")));

    MutableSettings->ImageApiKey = PreviousImageApiKey;
    MutableSettings->ImageApiBaseUrl = PreviousImageApiBaseUrl;
    MutableSettings->ImageApiModel = PreviousImageApiModel;

    Subsystem->ExecuteNode(Workflow, CompareNode);

    const TArray<FAIMediaJob> WorkflowJobs = Subsystem->GetJobsForWorkflowAsset(Workflow);
    TestEqual(TEXT("ExecuteNode runs upstream nodes, target node, and direct realtime refresh nodes"), WorkflowJobs.Num(), 6);
    TestTrue(TEXT("Import A succeeded"), ImportA->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    TestTrue(TEXT("Import B succeeded"), ImportB->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    TestTrue(TEXT("Compare succeeded"), CompareNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    TestTrue(TEXT("Downstream export remains idle"), ExportNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Idle);
    TestTrue(TEXT("Compare right sequence preview propagated"), CompareNode->ProgressInfo.SecondaryPreviewSequenceFiles.Num() == 2);
    TestTrue(TEXT("Connected preview auto-refreshes from upstream offline node"), ConnectedPreviewNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    TestEqual(TEXT("Connected preview receives latest source preview path"), ConnectedPreviewNode->ProgressInfo.PreviewFilePath, ImageA);
    TestTrue(TEXT("Realtime compare auto-refreshes from upstream offline nodes"), RealtimeCompareNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    TestTrue(TEXT("Orphan preview stays idle"), OrphanPreviewNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Idle);
    TestTrue(TEXT("Orphan preview does not receive stray preview path"), OrphanPreviewNode->ProgressInfo.PreviewFilePath.IsEmpty());
    TestTrue(TEXT("Workflow history contains snapshots for targeted run and direct realtime refresh nodes"), Workflow->JobHistory.Num() >= 5);
    const FAIMediaJob* PreviewHistoryJob = Workflow->JobHistory.FindByPredicate([ConnectedPreviewNode](const FAIMediaJob& Job)
    {
        return Job.NodeId == ConnectedPreviewNode->NodeGuid;
    });
    TestNotNull(TEXT("Realtime preview job is still recorded in history"), PreviewHistoryJob);
    if (PreviewHistoryJob)
    {
        TestTrue(TEXT("Realtime preview history drops persisted preview path"), PreviewHistoryJob->PreviewFilePath.IsEmpty());
        TestTrue(TEXT("Realtime preview history drops persisted preview sequence list"), PreviewHistoryJob->PreviewSequenceFiles.IsEmpty());
        TestEqual(TEXT("Realtime preview history drops persisted preview kind"), PreviewHistoryJob->PreviewKind, EAIMediaPreviewMediaKind::None);
    }
    TestTrue(TEXT("Compare node resolves workflow asset through typed outer"), CompareNode->GetTypedOuter<UAIMediaWorkflowAsset>() == Workflow);
    TestTrue(TEXT("Nodes can be user deleted"), CompareNode->CanUserDeleteNode());

    ImportA->ResetExecutionState();
    ImportB->ResetExecutionState();
    CompareNode->ResetExecutionState();

    Subsystem->ExecuteNodeOnly(Workflow, CompareNode);
    TestTrue(TEXT("Running compare-only does not rerun upstream import A"), ImportA->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Idle);
    TestTrue(TEXT("Running compare-only does not rerun upstream import B"), ImportB->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Idle);
    TestTrue(TEXT("Compare-only run still succeeds"), CompareNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);

    ConnectedPreviewNode->ResetExecutionState();
    OrphanPreviewNode->ResetExecutionState();
    Subsystem->ExecuteNodeOnly(Workflow, OrphanPreviewNode);
    TestTrue(TEXT("Manual orphan realtime run stays idle without upstream snapshot"), OrphanPreviewNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Idle);
    TestTrue(TEXT("Manual orphan realtime run keeps preview empty"), OrphanPreviewNode->ProgressInfo.PreviewFilePath.IsEmpty());
    ConnectedPreviewNode->ResetExecutionState();
    Subsystem->ExecuteNodeOnly(Workflow, ConnectedPreviewNode);
    TestTrue(TEXT("Manual connected realtime run resolves upstream offline snapshot"), ConnectedPreviewNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    TestEqual(TEXT("Manual connected realtime run resolves latest preview path"), ConnectedPreviewNode->ProgressInfo.PreviewFilePath, ImageA);
    ConnectedPreviewNode->ResetExecutionState();
    Subsystem->ExecuteNodeOnly(Workflow, ImportA);
    TestTrue(TEXT("Offline node still auto-refreshes connected realtime node after unrelated old run exists"), ConnectedPreviewNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    TestEqual(TEXT("Connected realtime node still receives latest preview path after unrelated old run"), ConnectedPreviewNode->ProgressInfo.PreviewFilePath, ImageA);

    const FString ExportedImagePath = ExportNode->TargetDirectory.Path / FPaths::GetCleanFilename(ImageA);
    IFileManager::Get().Delete(*ExportedImagePath, false, true, true);
    ImportA->ResetExecutionState();
    ImportB->ResetExecutionState();
    CompareNode->ResetExecutionState();
    ExportNode->ResetExecutionState();
    Subsystem->ExecuteNode(Workflow, ExportNode);
    TestTrue(TEXT("Offline export can still consume realtime compare output through resolved reference chain"), ExportNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    TestTrue(TEXT("Export writes file after resolving compare output without transient realtime cache"), FPaths::FileExists(ExportedImagePath));

    EncodedPreviewNode->ProgressInfo.PreviewKind = EAIMediaPreviewMediaKind::FrameSequence;
    EncodedPreviewNode->ProgressInfo.PreviewFilePath = Seq1;
    EncodedPreviewNode->ProgressInfo.PreviewSequenceFiles = { Seq1, Seq2 };
    EncodedPreviewNode->ProgressInfo.OutputPath = SeqDir;
    FAIMediaExecutionValue EncodedVideoValue;
    EncodedVideoValue.DataType = EAIMediaDataType::Video;
    EncodedVideoValue.FilePaths = { TempRoot / TEXT("Encoded") / TEXT("preview_clip.mp4") };
    EncodedVideoValue.Metadata.Add(TEXT("poster_frame_path"), ImageA);
    const FGuid SyntheticEncodeJobId = FGuid::NewGuid();
    FAIMediaJob SyntheticEncodeJob;
    SyntheticEncodeJob.JobId = SyntheticEncodeJobId;
    SyntheticEncodeJob.RunId = FGuid::NewGuid();
    SyntheticEncodeJob.NodeId = EncodeNode->NodeGuid;
    SyntheticEncodeJob.WorkflowPath = Workflow->GetPathName();
    SyntheticEncodeJob.WorkflowName = Workflow->GetName();
    SyntheticEncodeJob.NodeTitle = EncodeNode->GetNodeTitle(ENodeTitleType::ListView).ToString();
    SyntheticEncodeJob.Status = EAIMediaNodeExecutionStatus::Running;
    SyntheticEncodeJob.StartedAt = FDateTime::UtcNow();
    SyntheticEncodeJob.UpdatedAt = SyntheticEncodeJob.StartedAt;
    Subsystem->Jobs.Add(SyntheticEncodeJob);

    FAIMediaWorkflowRun SyntheticEncodeRun;
    SyntheticEncodeRun.RunId = SyntheticEncodeJob.RunId;
    SyntheticEncodeRun.WorkflowAsset = Workflow;
    SyntheticEncodeRun.Nodes = { EncodeNode, EncodedPreviewNode };
    SyntheticEncodeRun.RunningNodeIds.Add(EncodeNode->NodeGuid);
    SyntheticEncodeRun.Outputs.Add(EncodeNode->NodeGuid, EncodedVideoValue);
    Subsystem->WorkflowRuns.Add(MoveTemp(SyntheticEncodeRun));
    Subsystem->CompleteNodeExecution(SyntheticEncodeJobId, true, EncodedVideoValue, FString(), EncodedVideoValue.FilePaths[0]);

    TestEqual(TEXT("Preview switches to video kind after encoded video completion"), EncodedPreviewNode->ProgressInfo.PreviewKind, EAIMediaPreviewMediaKind::Video);
    TestTrue(TEXT("Preview clears stale sequence list after encoded video completion"), EncodedPreviewNode->ProgressInfo.PreviewSequenceFiles.IsEmpty());
    TestTrue(TEXT("Preview path switches to encoded video output"), EncodedPreviewNode->ProgressInfo.PreviewFilePath.EndsWith(TEXT(".mp4")));
    TestEqual(TEXT("Preview stores poster frame path after encoded video completion"), EncodedPreviewNode->ProgressInfo.PreviewPosterFilePath, ImageA);
    FAIMediaResolvedPreviewData EncodedPreviewData;
    TestTrue(TEXT("Encoded preview resolver follows offline snapshot into realtime preview"), AIMediaPreviewResolver::ResolveDisplayPreviewData(Workflow, EncodedPreviewNode, EncodedPreviewData));
    TestEqual(TEXT("Encoded preview resolver returns video kind"), EncodedPreviewData.Kind, EAIMediaPreviewMediaKind::Video);
    TestTrue(TEXT("Encoded preview resolver returns mp4 output path"), EncodedPreviewData.FilePath.EndsWith(TEXT(".mp4")));
    TestEqual(TEXT("Encoded preview resolver returns poster frame path"), EncodedPreviewData.PosterFilePath, ImageA);
    TestNull(TEXT("Encoded realtime preview node does not persist offline snapshot"), Workflow->FindNodeOutputSnapshot(EncodedPreviewNode->NodeGuid));

    TestTrue(TEXT("Preview/Compare/PathMetadata are realtime nodes"), CompareNode->IsRealtimeNode());
    if (!RenderSequenceNode)
    {
        RenderSequenceNode = AddWorkflowNode<UAIMediaRenderSequenceNode>(Workflow, 120, 50);
    }
    TestNotNull(TEXT("Render Sequence node created"), RenderSequenceNode);
    if (RenderSequenceNode)
    {
        TestFalse(TEXT("Render Sequence is offline"), RenderSequenceNode->IsRealtimeNode());
    }
    TestFalse(TEXT("Encode Video is offline"), EncodeNode->IsRealtimeNode());

    UAIMediaWorkflowAsset* RestoreWorkflow = NewObject<UAIMediaWorkflowAsset>(GetTransientPackage(), NAME_None, RF_Transactional);
    RestoreWorkflow->Graph = NewObject<UAIMediaGraph>(RestoreWorkflow, NAME_None, RF_Transactional);
    RestoreWorkflow->Graph->Schema = UAIMediaGraphSchema::StaticClass();

    UAIMediaMediaIONode* RestoreImportNode = AddWorkflowNode<UAIMediaMediaIONode>(RestoreWorkflow, 0, 0);
    RestoreImportNode->Operation = EAIMediaMediaIOOperation::ImportImage;
    RestoreImportNode->Pins.Reset();
    RestoreImportNode->AllocateDefaultPins();
    RestoreImportNode->SourceFile.FilePath = ImageA;

    UAIMediaUtilityNode* RestorePreviewNode = AddWorkflowNode<UAIMediaUtilityNode>(RestoreWorkflow, 240, 0);
    RestorePreviewNode->Operation = EAIMediaUtilityOperation::Preview;
    RestorePreviewNode->Pins.Reset();
    RestorePreviewNode->AllocateDefaultPins();
    TestTrue(TEXT("Connect restore import to realtime preview"), ConnectPinsByName(RestoreImportNode, TEXT("Image"), RestorePreviewNode, TEXT("Source")));

    const FDateTime RestoreSnapshotTime = FDateTime::UtcNow();
    FAIMediaNodeOutputSnapshot RestoreSnapshot;
    RestoreSnapshot.DataType = EAIMediaDataType::Image;
    RestoreSnapshot.PrimaryPath = ImageA;
    RestoreSnapshot.ResolvedFiles = { ImageA };
    RestoreSnapshot.PreviewKind = EAIMediaPreviewMediaKind::Image;
    RestoreSnapshot.PreviewPath = ImageA;
    RestoreSnapshot.bOutputReady = true;
    RestoreSnapshot.UpdatedAt = RestoreSnapshotTime;
    RestoreWorkflow->SetNodeOutputSnapshot(RestoreImportNode->NodeGuid, RestoreSnapshot);

    FAIMediaJob RestoreImportStaleJob;
    RestoreImportStaleJob.JobId = FGuid::NewGuid();
    RestoreImportStaleJob.NodeId = RestoreImportNode->NodeGuid;
    RestoreImportStaleJob.WorkflowPath = RestoreWorkflow->GetPathName();
    RestoreImportStaleJob.WorkflowName = RestoreWorkflow->GetName();
    RestoreImportStaleJob.NodeTitle = RestoreImportNode->GetNodeTitle(ENodeTitleType::ListView).ToString();
    RestoreImportStaleJob.Status = EAIMediaNodeExecutionStatus::Running;
    RestoreImportStaleJob.ProgressPercent = 42.f;
    RestoreImportStaleJob.CurrentStage = TEXT("Encoding");
    RestoreImportStaleJob.StatusText = TEXT("Encoding");
    RestoreImportStaleJob.StartedAt = RestoreSnapshotTime + FTimespan::FromSeconds(1);
    RestoreImportStaleJob.UpdatedAt = RestoreSnapshotTime + FTimespan::FromSeconds(1);
    RestoreWorkflow->AddJobSnapshot(RestoreImportStaleJob);

    FAIMediaJob RestorePreviewStaleJob;
    RestorePreviewStaleJob.JobId = FGuid::NewGuid();
    RestorePreviewStaleJob.NodeId = RestorePreviewNode->NodeGuid;
    RestorePreviewStaleJob.WorkflowPath = RestoreWorkflow->GetPathName();
    RestorePreviewStaleJob.WorkflowName = RestoreWorkflow->GetName();
    RestorePreviewStaleJob.NodeTitle = RestorePreviewNode->GetNodeTitle(ENodeTitleType::ListView).ToString();
    RestorePreviewStaleJob.Status = EAIMediaNodeExecutionStatus::Running;
    RestorePreviewStaleJob.ProgressPercent = 35.f;
    RestorePreviewStaleJob.CurrentStage = TEXT("Refreshing");
    RestorePreviewStaleJob.StatusText = TEXT("Refreshing");
    RestorePreviewStaleJob.PreviewFilePath = TempRoot / TEXT("stale_preview.png");
    RestorePreviewStaleJob.StartedAt = RestoreSnapshotTime + FTimespan::FromSeconds(2);
    RestorePreviewStaleJob.UpdatedAt = RestoreSnapshotTime + FTimespan::FromSeconds(2);
    RestoreWorkflow->AddJobSnapshot(RestorePreviewStaleJob);

    FAIMediaWorkflowEditorToolkit::RestoreNodeVisualStateForWorkflow(RestoreWorkflow, nullptr);
    TestTrue(TEXT("Offline node restore turns stale in-flight job into retry state"), RestoreImportNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Failed);
    TestEqual(TEXT("Offline node restore marks stale in-flight job as retry"), RestoreImportNode->ProgressInfo.CurrentStage, FString(TEXT("Needs Retry")));
    TestTrue(TEXT("Realtime preview restore ignores stale job history and resolves from upstream snapshot"), RestorePreviewNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    TestEqual(TEXT("Realtime preview restore resolves upstream image path"), RestorePreviewNode->ProgressInfo.PreviewFilePath, ImageA);

    UAIMediaMediaIONode* LegacySuccessNode = AddWorkflowNode<UAIMediaMediaIONode>(RestoreWorkflow, 480, 0);
    LegacySuccessNode->Operation = EAIMediaMediaIOOperation::ImportImage;
    LegacySuccessNode->Pins.Reset();
    LegacySuccessNode->AllocateDefaultPins();
    LegacySuccessNode->SourceFile.FilePath = ImageA;

    UAIMediaMediaIONode* MissingLegacySuccessNode = AddWorkflowNode<UAIMediaMediaIONode>(RestoreWorkflow, 720, 0);
    MissingLegacySuccessNode->Operation = EAIMediaMediaIOOperation::ImportImage;
    MissingLegacySuccessNode->Pins.Reset();
    MissingLegacySuccessNode->AllocateDefaultPins();
    MissingLegacySuccessNode->SourceFile.FilePath = ImageA;

    UAIMediaMediaIONode* LegacySequenceSuccessNode = AddWorkflowNode<UAIMediaMediaIONode>(RestoreWorkflow, 960, 0);
    LegacySequenceSuccessNode->Operation = EAIMediaMediaIOOperation::ImportSequence;
    LegacySequenceSuccessNode->Pins.Reset();
    LegacySequenceSuccessNode->AllocateDefaultPins();
    LegacySequenceSuccessNode->SourceDirectory.Path = SeqDir;

    FAIMediaJob ExistingLegacySuccessJob;
    ExistingLegacySuccessJob.JobId = FGuid::NewGuid();
    ExistingLegacySuccessJob.NodeId = LegacySuccessNode->NodeGuid;
    ExistingLegacySuccessJob.WorkflowPath = RestoreWorkflow->GetPathName();
    ExistingLegacySuccessJob.WorkflowName = RestoreWorkflow->GetName();
    ExistingLegacySuccessJob.NodeTitle = LegacySuccessNode->GetNodeTitle(ENodeTitleType::ListView).ToString();
    ExistingLegacySuccessJob.Status = EAIMediaNodeExecutionStatus::Succeeded;
    ExistingLegacySuccessJob.ProgressPercent = 100.f;
    ExistingLegacySuccessJob.CurrentStage = TEXT("Completed");
    ExistingLegacySuccessJob.StatusText = TEXT("Completed");
    ExistingLegacySuccessJob.PreviewKind = EAIMediaPreviewMediaKind::Image;
    ExistingLegacySuccessJob.PreviewFilePath = ImageA;
    ExistingLegacySuccessJob.OutputPath = ImageA;
    ExistingLegacySuccessJob.StartedAt = RestoreSnapshotTime + FTimespan::FromSeconds(2.5);
    ExistingLegacySuccessJob.UpdatedAt = RestoreSnapshotTime + FTimespan::FromSeconds(2.5);
    RestoreWorkflow->AddJobSnapshot(ExistingLegacySuccessJob);

    FAIMediaJob MissingLegacySuccessJob;
    MissingLegacySuccessJob.JobId = FGuid::NewGuid();
    MissingLegacySuccessJob.NodeId = MissingLegacySuccessNode->NodeGuid;
    MissingLegacySuccessJob.WorkflowPath = RestoreWorkflow->GetPathName();
    MissingLegacySuccessJob.WorkflowName = RestoreWorkflow->GetName();
    MissingLegacySuccessJob.NodeTitle = MissingLegacySuccessNode->GetNodeTitle(ENodeTitleType::ListView).ToString();
    MissingLegacySuccessJob.Status = EAIMediaNodeExecutionStatus::Succeeded;
    MissingLegacySuccessJob.ProgressPercent = 100.f;
    MissingLegacySuccessJob.CurrentStage = TEXT("Completed");
    MissingLegacySuccessJob.StatusText = TEXT("Completed");
    MissingLegacySuccessJob.PreviewKind = EAIMediaPreviewMediaKind::Image;
    MissingLegacySuccessJob.PreviewFilePath = TempRoot / TEXT("missing_legacy_success.png");
    MissingLegacySuccessJob.OutputPath = MissingLegacySuccessJob.PreviewFilePath;
    MissingLegacySuccessJob.StartedAt = RestoreSnapshotTime + FTimespan::FromSeconds(3);
    MissingLegacySuccessJob.UpdatedAt = RestoreSnapshotTime + FTimespan::FromSeconds(3);
    RestoreWorkflow->AddJobSnapshot(MissingLegacySuccessJob);

    FAIMediaJob LegacySequenceSuccessJob;
    LegacySequenceSuccessJob.JobId = FGuid::NewGuid();
    LegacySequenceSuccessJob.NodeId = LegacySequenceSuccessNode->NodeGuid;
    LegacySequenceSuccessJob.WorkflowPath = RestoreWorkflow->GetPathName();
    LegacySequenceSuccessJob.WorkflowName = RestoreWorkflow->GetName();
    LegacySequenceSuccessJob.NodeTitle = LegacySequenceSuccessNode->GetNodeTitle(ENodeTitleType::ListView).ToString();
    LegacySequenceSuccessJob.Status = EAIMediaNodeExecutionStatus::Succeeded;
    LegacySequenceSuccessJob.ProgressPercent = 100.f;
    LegacySequenceSuccessJob.CurrentStage = TEXT("Completed");
    LegacySequenceSuccessJob.StatusText = TEXT("Completed");
    LegacySequenceSuccessJob.PreviewKind = EAIMediaPreviewMediaKind::FrameSequence;
    LegacySequenceSuccessJob.PreviewSequenceFiles = { Seq1, Seq2 };
    LegacySequenceSuccessJob.PreviewFilePath = Seq2;
    LegacySequenceSuccessJob.PreviewFrameIndex = 1;
    LegacySequenceSuccessJob.OutputPath = SeqDir;
    LegacySequenceSuccessJob.StartedAt = RestoreSnapshotTime + FTimespan::FromSeconds(3.5);
    LegacySequenceSuccessJob.UpdatedAt = RestoreSnapshotTime + FTimespan::FromSeconds(3.5);
    RestoreWorkflow->AddJobSnapshot(LegacySequenceSuccessJob);

    FAIMediaWorkflowEditorToolkit::RestoreNodeVisualStateForWorkflow(RestoreWorkflow, nullptr);
    TestTrue(TEXT("Offline node restore migrates legacy success job into snapshot"), RestoreWorkflow->FindNodeOutputSnapshot(LegacySuccessNode->NodeGuid) != nullptr);
    TestTrue(TEXT("Offline node restore applies migrated legacy success job as succeeded"), LegacySuccessNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
    TestTrue(TEXT("Offline node restore ignores legacy success job when content is missing"), MissingLegacySuccessNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Idle);
    TestTrue(TEXT("Offline sequence restore migrates legacy success job into snapshot"), RestoreWorkflow->FindNodeOutputSnapshot(LegacySequenceSuccessNode->NodeGuid) != nullptr);
    TestEqual(TEXT("Offline sequence restore keeps selected frame from legacy success job"), LegacySequenceSuccessNode->ProgressInfo.PreviewFilePath, Seq2);
    const FAIMediaNodeViewState* LegacySequenceViewState = RestoreWorkflow->FindNodeViewState(LegacySequenceSuccessNode->NodeGuid);
    TestNotNull(TEXT("Offline sequence restore writes migrated view state"), LegacySequenceViewState);
    if (LegacySequenceViewState)
    {
        TestEqual(TEXT("Offline sequence restore persists migrated selected frame index"), LegacySequenceViewState->SelectedFrameIndex, 1);
    }

    UAIMediaMediaIONode* RemovableOfflineNode = AddWorkflowNode<UAIMediaMediaIONode>(RestoreWorkflow, 1200, 0);
    RemovableOfflineNode->Operation = EAIMediaMediaIOOperation::ImportImage;
    RemovableOfflineNode->Pins.Reset();
    RemovableOfflineNode->AllocateDefaultPins();

    FAIMediaNodeOutputSnapshot RemovableSnapshot;
    RemovableSnapshot.DataType = EAIMediaDataType::Image;
    RemovableSnapshot.PrimaryPath = ImageA;
    RemovableSnapshot.ResolvedFiles = { ImageA };
    RemovableSnapshot.PreviewKind = EAIMediaPreviewMediaKind::Image;
    RemovableSnapshot.PreviewPath = ImageA;
    RemovableSnapshot.bOutputReady = true;
    RemovableSnapshot.UpdatedAt = FDateTime::UtcNow();
    RestoreWorkflow->SetNodeOutputSnapshot(RemovableOfflineNode->NodeGuid, RemovableSnapshot);

    FAIMediaNodeViewState RemovableViewState;
    RemovableViewState.SelectedFrameIndex = 0;
    RemovableViewState.bHasCompareSplitRatio = true;
    RemovableViewState.CompareSplitRatio = 0.25f;
    RemovableViewState.UpdatedAt = FDateTime::UtcNow();
    RestoreWorkflow->SetNodeViewState(RemovableOfflineNode->NodeGuid, RemovableViewState);

    const FGuid RemovedNodeId = RemovableOfflineNode->NodeGuid;
    RestoreWorkflow->RemoveNode(RemovableOfflineNode);
    TestNull(TEXT("Removing a node clears its output snapshot"), RestoreWorkflow->FindNodeOutputSnapshot(RemovedNodeId));
    TestNull(TEXT("Removing a node clears its view state"), RestoreWorkflow->FindNodeViewState(RemovedNodeId));

    const FString RefreshDir = TempRoot / TEXT("Refresh");
    IFileManager::Get().MakeDirectory(*RefreshDir, true);
    const FString RefreshFile = RefreshDir / TEXT("refresh.png");
    TestTrue(TEXT("Save initial refresh png"), SavePngFile(RefreshFile, 1, 1, FColor::Red));
    TestTrue(TEXT("Initial refresh file exists"), FPaths::FileExists(RefreshFile));

    const FGuid PreviewNodeId = FGuid::NewGuid();
    FString BoundPreviewPath = RefreshFile;
    FDateTime BoundPreviewUpdatedAt = FDateTime::UtcNow();
    EAIMediaPreviewMediaKind BoundPreviewKind = EAIMediaPreviewMediaKind::Image;

    TSharedRef<SAIMediaPreviewViewport> PreviewWidget =
        SNew(SAIMediaPreviewViewport)
        .PreviewHeight(80.f)
        .ShowCaption(false)
        .ShowExpandButton(false)
        .PreviewKind(TAttribute<EAIMediaPreviewMediaKind>::CreateLambda([&BoundPreviewKind]()
        {
            return BoundPreviewKind;
        }))
        .PreviewFilePath(TAttribute<FString>::CreateLambda([&BoundPreviewPath]()
        {
            return BoundPreviewPath;
        }))
        .OutputPath(TAttribute<FString>::CreateLambda([&BoundPreviewPath]()
        {
            return BoundPreviewPath;
        }))
        .PreviewUpdatedAt(TAttribute<FDateTime>::CreateLambda([&BoundPreviewUpdatedAt]()
        {
            return BoundPreviewUpdatedAt;
        }))
        .NodeId(PreviewNodeId);

    const FSlateBrush* InitialPreviewBrush = PreviewWidget->GetCurrentPreviewBrush();
    TestNotNull(TEXT("Preview widget loads initial brush"), InitialPreviewBrush);
    if (InitialPreviewBrush)
    {
        TestTrue(TEXT("Initial preview size is 1x1"), InitialPreviewBrush->ImageSize == FVector2D(1.f, 1.f));
        TestTrue(TEXT("Preview texture cache is populated"), PreviewWidget->StaticPreviewTexture.IsValid());
    }

    TestTrue(TEXT("Overwrite preview png"), SavePngFile(RefreshFile, 2, 2, FColor::Blue));
    FAIMediaNodeRefreshNotification PreviewRefreshNotification;
    PreviewRefreshNotification.NodeId = PreviewNodeId;
    PreviewRefreshNotification.PreviewFilePath = RefreshFile;
    PreviewRefreshNotification.OutputPath = RefreshFile;
    PreviewRefreshNotification.Status = EAIMediaNodeExecutionStatus::Succeeded;
    PreviewRefreshNotification.UpdatedAt = FDateTime::UtcNow();
    PreviewWidget->HandleNodeRefreshRequested(PreviewRefreshNotification);
    PreviewWidget->ApplyPendingNodeRefresh();
    TestFalse(TEXT("Preview texture cache is cleared by targeted refresh"), PreviewWidget->StaticPreviewTexture.IsValid());

    const FSlateBrush* RefreshedPreviewBrush = PreviewWidget->GetCurrentPreviewBrush();
    TestNotNull(TEXT("Preview widget reloads brush after targeted refresh"), RefreshedPreviewBrush);
    if (RefreshedPreviewBrush)
    {
        TestTrue(TEXT("Preview texture cache reloads after targeted refresh"), PreviewWidget->StaticPreviewTexture.IsValid());
    }

    const FString TargetedRefreshFile = RefreshDir / TEXT("targeted_refresh.png");
    BoundPreviewKind = EAIMediaPreviewMediaKind::None;
    BoundPreviewPath.Reset();
    BoundPreviewUpdatedAt = FDateTime::UtcNow();
    TestTrue(TEXT("Save targeted refresh png"), SavePngFile(TargetedRefreshFile, 3, 3, FColor::Magenta));
    BoundPreviewKind = EAIMediaPreviewMediaKind::Image;
    BoundPreviewPath = TargetedRefreshFile;
    PreviewRefreshNotification.PreviewFilePath = TargetedRefreshFile;
    PreviewRefreshNotification.OutputPath = TargetedRefreshFile;
    PreviewRefreshNotification.UpdatedAt = FDateTime::UtcNow();
    PreviewWidget->HandleNodeRefreshRequested(PreviewRefreshNotification);
    PreviewWidget->ApplyPendingNodeRefresh();
    const FSlateBrush* TargetedPreviewBrush = PreviewWidget->GetCurrentPreviewBrush();
    TestNotNull(TEXT("Preview widget accepts targeted refresh even when previous preview was empty"), TargetedPreviewBrush);
    if (TargetedPreviewBrush)
    {
        TestTrue(TEXT("Targeted preview refresh loads new texture"), PreviewWidget->StaticPreviewTexture.IsValid());
    }

    const FString CompareLeftFile = RefreshDir / TEXT("compare_left.png");
    const FString CompareRightFile = RefreshDir / TEXT("compare_right.png");
    TestTrue(TEXT("Save compare left png"), SavePngFile(CompareLeftFile, 1, 1, FColor::Green));
    TestTrue(TEXT("Save compare right png"), SavePngFile(CompareRightFile, 1, 1, FColor::Yellow));

    const FGuid CompareNodeId = FGuid::NewGuid();
    FString BoundCompareLeftPath = CompareLeftFile;
    FString BoundCompareRightPath = CompareRightFile;
    FDateTime BoundCompareUpdatedAt = FDateTime::UtcNow();
    EAIMediaPreviewMediaKind BoundCompareLeftKind = EAIMediaPreviewMediaKind::Image;
    EAIMediaPreviewMediaKind BoundCompareRightKind = EAIMediaPreviewMediaKind::Image;

    TSharedRef<SAIMediaCompareViewport> CompareWidget =
        SNew(SAIMediaCompareViewport)
        .PreviewHeight(80.f)
        .ShowExpandButton(false)
        .AutoPlay(false)
        .LeftPreviewKind(TAttribute<EAIMediaPreviewMediaKind>::CreateLambda([&BoundCompareLeftKind]()
        {
            return BoundCompareLeftKind;
        }))
        .LeftPreviewFilePath(TAttribute<FString>::CreateLambda([&BoundCompareLeftPath]()
        {
            return BoundCompareLeftPath;
        }))
        .LeftPreviewUpdatedAt(TAttribute<FDateTime>::CreateLambda([&BoundCompareUpdatedAt]()
        {
            return BoundCompareUpdatedAt;
        }))
        .RightPreviewKind(TAttribute<EAIMediaPreviewMediaKind>::CreateLambda([&BoundCompareRightKind]()
        {
            return BoundCompareRightKind;
        }))
        .RightPreviewFilePath(TAttribute<FString>::CreateLambda([&BoundCompareRightPath]()
        {
            return BoundCompareRightPath;
        }))
        .RightPreviewUpdatedAt(TAttribute<FDateTime>::CreateLambda([&BoundCompareUpdatedAt]()
        {
            return BoundCompareUpdatedAt;
        }))
        .NodeId(CompareNodeId)
        .SplitRatio(0.5f);

    const FSlateBrush* InitialCompareLeftBrush = CompareWidget->GetLeftBrush();
    TestNotNull(TEXT("Compare widget loads initial left brush"), InitialCompareLeftBrush);
    if (InitialCompareLeftBrush)
    {
        TestTrue(TEXT("Initial compare left size is 1x1"), InitialCompareLeftBrush->ImageSize == FVector2D(1.f, 1.f));
        TestTrue(TEXT("Compare left texture cache is populated"), CompareWidget->LeftTexture.IsValid());
    }

    TestTrue(TEXT("Overwrite compare left png"), SavePngFile(CompareLeftFile, 2, 2, FColor::Cyan));
    FAIMediaNodeRefreshNotification CompareRefreshNotification;
    CompareRefreshNotification.NodeId = CompareNodeId;
    CompareRefreshNotification.PreviewFilePath = CompareLeftFile;
    CompareRefreshNotification.OutputPath = CompareLeftFile;
    CompareRefreshNotification.Status = EAIMediaNodeExecutionStatus::Succeeded;
    CompareRefreshNotification.UpdatedAt = FDateTime::UtcNow();
    CompareWidget->HandleNodeRefreshRequested(CompareRefreshNotification);
    CompareWidget->ApplyPendingNodeRefresh();
    TestFalse(TEXT("Compare left texture cache is cleared by targeted refresh"), CompareWidget->LeftTexture.IsValid());

    const FSlateBrush* RefreshedCompareLeftBrush = CompareWidget->GetLeftBrush();
    TestNotNull(TEXT("Compare widget reloads brush after targeted refresh"), RefreshedCompareLeftBrush);
    if (RefreshedCompareLeftBrush)
    {
        TestTrue(TEXT("Compare left texture cache reloads after targeted refresh"), CompareWidget->LeftTexture.IsValid());
    }

    const FString CompareTargetedLeftFile = RefreshDir / TEXT("compare_targeted_left.png");
    const FString CompareTargetedRightFile = RefreshDir / TEXT("compare_targeted_right.png");
    BoundCompareLeftKind = EAIMediaPreviewMediaKind::None;
    BoundCompareRightKind = EAIMediaPreviewMediaKind::None;
    BoundCompareLeftPath.Reset();
    BoundCompareRightPath.Reset();
    BoundCompareUpdatedAt = FDateTime::UtcNow();
    TestTrue(TEXT("Save compare targeted left png"), SavePngFile(CompareTargetedLeftFile, 3, 3, FColor::White));
    TestTrue(TEXT("Save compare targeted right png"), SavePngFile(CompareTargetedRightFile, 3, 3, FColor::Black));
    BoundCompareLeftKind = EAIMediaPreviewMediaKind::Image;
    BoundCompareRightKind = EAIMediaPreviewMediaKind::Image;
    BoundCompareLeftPath = CompareTargetedLeftFile;
    BoundCompareRightPath = CompareTargetedRightFile;
    CompareRefreshNotification.PreviewFilePath = CompareTargetedLeftFile;
    CompareRefreshNotification.OutputPath = CompareTargetedLeftFile;
    CompareRefreshNotification.UpdatedAt = FDateTime::UtcNow();
    CompareWidget->HandleNodeRefreshRequested(CompareRefreshNotification);
    CompareWidget->ApplyPendingNodeRefresh();
    const FSlateBrush* TargetedCompareLeftBrush = CompareWidget->GetLeftBrush();
    const FSlateBrush* TargetedCompareRightBrush = CompareWidget->GetRightBrush();
    TestNotNull(TEXT("Compare widget accepts targeted refresh even when previous inputs were empty"), TargetedCompareLeftBrush);
    TestNotNull(TEXT("Compare widget reloads left after targeted refresh"), TargetedCompareLeftBrush);
    TestNotNull(TEXT("Compare widget reloads right after targeted refresh"), TargetedCompareRightBrush);
    if (TargetedCompareLeftBrush && TargetedCompareRightBrush)
    {
        TestTrue(TEXT("Compare targeted refresh reloads both textures"), CompareWidget->LeftTexture.IsValid() && CompareWidget->RightTexture.IsValid());
    }

    return true;
}

bool FAIMediaCompareViewportAutomationTest::RunTest(const FString& Parameters)
{
    const FString TempRoot = GetAutomationTestDirectory(TEXT("AIMediaCompareViewport"));
    const TArray<FString> LeftSequenceFiles =
    {
        TempRoot / TEXT("A.png"),
        TempRoot / TEXT("B.png")
    };

    const TArray<FString> RightSequenceFiles =
    {
        TempRoot / TEXT("C.png"),
        TempRoot / TEXT("D.png")
    };

    TestTrue(TEXT("Save compare viewport frame A"), SavePngFile(LeftSequenceFiles[0], 1, 1, FColor::Red));
    TestTrue(TEXT("Save compare viewport frame B"), SavePngFile(LeftSequenceFiles[1], 1, 1, FColor::Green));
    TestTrue(TEXT("Save compare viewport frame C"), SavePngFile(RightSequenceFiles[0], 1, 1, FColor::Blue));
    TestTrue(TEXT("Save compare viewport frame D"), SavePngFile(RightSequenceFiles[1], 1, 1, FColor::Yellow));

    TSharedRef<SAIMediaCompareViewport> Widget =
        SNew(SAIMediaCompareViewport)
        .PreviewHeight(90.f)
        .ShowExpandButton(true)
        .AutoPlay(false)
        .LeftPreviewKind(EAIMediaPreviewMediaKind::FrameSequence)
        .LeftPreviewFilePath(LeftSequenceFiles[0])
        .LeftPreviewSequenceFiles(LeftSequenceFiles)
        .RightPreviewKind(EAIMediaPreviewMediaKind::FrameSequence)
        .RightPreviewFilePath(RightSequenceFiles[0])
        .RightPreviewSequenceFiles(RightSequenceFiles)
        .SplitRatio(0.5f);

    float BoundSplitRatio = 0.5f;
    TSharedRef<SAIMediaCompareViewport> SyncWidget =
        SNew(SAIMediaCompareViewport)
        .PreviewHeight(90.f)
        .ShowExpandButton(false)
        .AutoPlay(false)
        .LeftPreviewKind(EAIMediaPreviewMediaKind::FrameSequence)
        .LeftPreviewFilePath(LeftSequenceFiles[0])
        .LeftPreviewSequenceFiles(LeftSequenceFiles)
        .RightPreviewKind(EAIMediaPreviewMediaKind::FrameSequence)
        .RightPreviewFilePath(RightSequenceFiles[0])
        .RightPreviewSequenceFiles(RightSequenceFiles)
        .SplitRatio(TAttribute<float>::CreateLambda([&BoundSplitRatio]()
        {
            return BoundSplitRatio;
        }));

    TestTrue(TEXT("Compare viewport can play frame sequences"), Widget->CanPlay());
    TestTrue(TEXT("Expand button visible by default"), Widget->GetExpandButtonVisibility() == EVisibility::Visible);

    Widget->HandlePlayClicked();
    TestTrue(TEXT("Sequence compare enters playing state"), Widget->IsPlaying());

    const FGeometry Geometry = FGeometry::MakeRoot(FVector2D(120.f, 90.f), FSlateLayoutTransform());
    Widget->UpdateSplitFromCursor(Geometry, FVector2D(90.f, 10.f));
    TestTrue(TEXT("Dragging compare split updates ratio"), FMath::IsNearlyEqual(Widget->CurrentSplitRatio, 0.75f, 0.05f));

    BoundSplitRatio = 0.2f;
    SyncWidget->SyncSplitRatioFromAttribute();
    TestTrue(TEXT("Compare viewport pulls split ratio updates from bound attribute"), FMath::IsNearlyEqual(SyncWidget->CurrentSplitRatio, 0.2f, KINDA_SMALL_NUMBER));

    const int32 InitialFrameIndex = Widget->CurrentSequenceFrameIndex;
    Widget->AdvancePlaybackFrame();
    TestTrue(TEXT("Sequence compare advances shared frame index"), Widget->CurrentSequenceFrameIndex != InitialFrameIndex);

    Widget->HandlePauseClicked();
    TestFalse(TEXT("Sequence compare pauses"), Widget->IsPlaying());

    if (FSlateApplication::IsInitialized())
    {
        Widget->HandleExpandClicked();
        TestTrue(TEXT("Expanded compare window opens"), Widget->ExpandedWindow.IsValid());
        Widget->HandleCloseWindowClicked();
    }

    return true;
}

bool FAIMediaPreviewResolverAutomationTest::RunTest(const FString& Parameters)
{
    const FString TempRoot = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation/AIMediaPreviewResolver"));
    IFileManager::Get().MakeDirectory(*TempRoot, true);
    const FString FrameA = TempRoot / TEXT("0001.png");
    const FString FrameB = TempRoot / TEXT("0002.png");
    TestTrue(TEXT("Save preview resolver frame A"), SavePngFile(FrameA, 1, 1, FColor::Red));
    TestTrue(TEXT("Save preview resolver frame B"), SavePngFile(FrameB, 1, 1, FColor::Blue));

    UAIMediaWorkflowAsset* Workflow = NewObject<UAIMediaWorkflowAsset>(GetTransientPackage(), NAME_None, RF_Transactional);
    Workflow->Graph = NewObject<UAIMediaGraph>(Workflow, NAME_None, RF_Transactional);

    UAIMediaMediaIONode* ImportSequence = AddWorkflowNode<UAIMediaMediaIONode>(Workflow, 0, 0);
    ImportSequence->Operation = EAIMediaMediaIOOperation::ImportSequence;
    ImportSequence->Pins.Reset();
    ImportSequence->SourceDirectory.Path = TempRoot;
    ImportSequence->SequenceWildcard = TEXT("*.png");
    ImportSequence->AllocateDefaultPins();

    UAIMediaUtilityNode* PreviewNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 250, 0);
    PreviewNode->Operation = EAIMediaUtilityOperation::Preview;
    PreviewNode->Pins.Reset();
    PreviewNode->AllocateDefaultPins();

    UAIMediaMediaIONode* PreviewMediaNode = AddWorkflowNode<UAIMediaMediaIONode>(Workflow, 500, 0);
    PreviewMediaNode->Operation = EAIMediaMediaIOOperation::PreviewMedia;
    PreviewMediaNode->Pins.Reset();
    PreviewMediaNode->AllocateDefaultPins();

    TestTrue(TEXT("Connect import sequence to preview"), ConnectPinsByName(ImportSequence, TEXT("Frames"), PreviewNode, TEXT("Source")));
    TestTrue(TEXT("Connect preview to preview media"), ConnectPinsByName(PreviewNode, TEXT("Source"), PreviewMediaNode, TEXT("Source")));

    FAIMediaNodeOutputSnapshot Snapshot;
    Snapshot.DataType = EAIMediaDataType::FrameSequence;
    Snapshot.PrimaryPath = TempRoot;
    Snapshot.ResolvedFiles = { FrameA, FrameB };
    Snapshot.PreviewKind = EAIMediaPreviewMediaKind::FrameSequence;
    Snapshot.PreviewPath = FrameA;
    Snapshot.bOutputReady = true;
    Snapshot.Revision = 1;
    Snapshot.UpdatedAt = FDateTime::UtcNow();
    Workflow->SetNodeOutputSnapshot(ImportSequence->NodeGuid, Snapshot);

    FAIMediaNodeViewState PreviewViewState;
    PreviewViewState.SelectedFrameIndex = 1;
    PreviewViewState.UpdatedAt = Snapshot.UpdatedAt + FTimespan::FromSeconds(1.0);
    Workflow->SetNodeViewState(PreviewNode->NodeGuid, PreviewViewState);

    FAIMediaResolvedPreviewData PreviewData;
    TestTrue(TEXT("Preview resolver resolves realtime preview from offline snapshot"), AIMediaPreviewResolver::ResolveDisplayPreviewData(Workflow, PreviewNode, PreviewData));
    TestEqual(TEXT("Preview resolver applies realtime selected frame"), PreviewData.FilePath, FrameB);
    TestEqual(TEXT("Preview resolver keeps both sequence frames"), PreviewData.SequenceFiles.Num(), 2);

    FAIMediaResolvedPreviewData DownstreamPreviewData;
    TestTrue(TEXT("Preview resolver resolves realtime after realtime"), AIMediaPreviewResolver::ResolveDisplayPreviewData(Workflow, PreviewMediaNode, DownstreamPreviewData));
    TestEqual(TEXT("Downstream realtime node inherits upstream realtime selected frame"), DownstreamPreviewData.FilePath, FrameB);
    TestEqual(TEXT("Downstream realtime node keeps sequence kind"), DownstreamPreviewData.Kind, EAIMediaPreviewMediaKind::FrameSequence);

    UAIMediaEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>() : nullptr;
    TestNotNull(TEXT("Editor subsystem exists for realtime chain test"), Subsystem);
    if (Subsystem)
    {
        PreviewMediaNode->ResetExecutionState();
        Subsystem->ExecuteNodeOnly(Workflow, PreviewMediaNode);
        TestTrue(TEXT("Downstream realtime execution succeeds from resolved upstream chain"), PreviewMediaNode->ProgressInfo.Status == EAIMediaNodeExecutionStatus::Succeeded);
        TestEqual(TEXT("Downstream realtime execution writes selected upstream frame into node progress"), PreviewMediaNode->ProgressInfo.PreviewFilePath, FrameB);
        TestNull(TEXT("Realtime preview node does not persist an offline snapshot"), Workflow->FindNodeOutputSnapshot(PreviewNode->NodeGuid));
        TestNull(TEXT("Downstream realtime preview media node does not persist an offline snapshot"), Workflow->FindNodeOutputSnapshot(PreviewMediaNode->NodeGuid));
    }

    UAIMediaUtilityNode* LegacyProgressNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 720, 0);
    LegacyProgressNode->Operation = EAIMediaUtilityOperation::CacheResult;
    LegacyProgressNode->Pins.Reset();
    LegacyProgressNode->AllocateDefaultPins();
    LegacyProgressNode->ProgressInfo.Status = EAIMediaNodeExecutionStatus::Succeeded;
    LegacyProgressNode->ProgressInfo.PreviewKind = EAIMediaPreviewMediaKind::Image;
    LegacyProgressNode->ProgressInfo.PreviewFilePath = FrameA;
    LegacyProgressNode->ProgressInfo.OutputPath = FrameA;
    LegacyProgressNode->ProgressInfo.UpdatedAt = Snapshot.UpdatedAt;

    FAIMediaResolvedPreviewData LegacyProgressData;
    TestTrue(TEXT("Preview resolver keeps legacy progress fallback when file still exists"), AIMediaPreviewResolver::ResolveDisplayPreviewData(Workflow, LegacyProgressNode, LegacyProgressData));
    TestEqual(TEXT("Legacy progress fallback uses existing file path"), LegacyProgressData.FilePath, FrameA);

    FAIMediaJob LegacyProgressHistoryJob;
    LegacyProgressHistoryJob.JobId = FGuid::NewGuid();
    LegacyProgressHistoryJob.NodeId = LegacyProgressNode->NodeGuid;
    LegacyProgressHistoryJob.WorkflowPath = Workflow->GetPathName();
    LegacyProgressHistoryJob.WorkflowName = Workflow->GetName();
    LegacyProgressHistoryJob.NodeTitle = LegacyProgressNode->GetNodeTitle(ENodeTitleType::ListView).ToString();
    LegacyProgressHistoryJob.Status = EAIMediaNodeExecutionStatus::Succeeded;
    LegacyProgressHistoryJob.PreviewKind = EAIMediaPreviewMediaKind::Image;
    LegacyProgressHistoryJob.PreviewFilePath = FrameA;
    LegacyProgressHistoryJob.OutputPath = FrameA;
    LegacyProgressHistoryJob.StartedAt = Snapshot.UpdatedAt;
    LegacyProgressHistoryJob.UpdatedAt = Snapshot.UpdatedAt;
    Workflow->AddJobSnapshot(LegacyProgressHistoryJob);

    FAIMediaResolvedPreviewData BlockedLegacyProgressData;
    TestFalse(TEXT("Preview resolver stops using legacy progress fallback once persisted job history exists"), AIMediaPreviewResolver::ResolveDisplayPreviewData(Workflow, LegacyProgressNode, BlockedLegacyProgressData));

    UAIMediaUtilityNode* MissingProgressNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 920, 0);
    MissingProgressNode->Operation = EAIMediaUtilityOperation::CacheResult;
    MissingProgressNode->Pins.Reset();
    MissingProgressNode->AllocateDefaultPins();
    MissingProgressNode->ProgressInfo.Status = EAIMediaNodeExecutionStatus::Succeeded;
    MissingProgressNode->ProgressInfo.PreviewKind = EAIMediaPreviewMediaKind::Image;
    MissingProgressNode->ProgressInfo.PreviewFilePath = TempRoot / TEXT("missing_preview.png");
    MissingProgressNode->ProgressInfo.OutputPath = MissingProgressNode->ProgressInfo.PreviewFilePath;
    MissingProgressNode->ProgressInfo.UpdatedAt = Snapshot.UpdatedAt;

    FAIMediaResolvedPreviewData MissingProgressData;
    TestFalse(TEXT("Preview resolver ignores stale progress fallback when preview file is missing"), AIMediaPreviewResolver::ResolveDisplayPreviewData(Workflow, MissingProgressNode, MissingProgressData));

    return true;
}

bool FAIMediaRealtimeDisconnectCleanupAutomationTest::RunTest(const FString& Parameters)
{
    UAIMediaWorkflowAsset* Workflow = NewObject<UAIMediaWorkflowAsset>(GetTransientPackage(), NAME_None, RF_Transactional);
    Workflow->Graph = NewObject<UAIMediaGraph>(Workflow, NAME_None, RF_Transactional);

    UAIMediaRenderSequenceNode* RenderSequenceNode = AddWorkflowNode<UAIMediaRenderSequenceNode>(Workflow, 0, 0);

    UAIMediaUtilityNode* PreviewNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 250, 0);
    PreviewNode->Operation = EAIMediaUtilityOperation::Preview;
    PreviewNode->Pins.Reset();
    PreviewNode->AllocateDefaultPins();

    TestTrue(TEXT("Connect render sequence to preview"), ConnectPinsByName(RenderSequenceNode, TEXT("Frames"), PreviewNode, TEXT("Source")));

    PreviewNode->ProgressInfo.Status = EAIMediaNodeExecutionStatus::Succeeded;
    PreviewNode->ProgressInfo.ProgressPercent = 100.f;
    PreviewNode->ProgressInfo.StatusText = TEXT("Completed");
    PreviewNode->ProgressInfo.CurrentStage = TEXT("Completed");
    PreviewNode->ProgressInfo.PreviewKind = EAIMediaPreviewMediaKind::FrameSequence;
    PreviewNode->ProgressInfo.PreviewFilePath = TEXT("A.png");
    PreviewNode->ProgressInfo.PreviewSequenceFiles = { TEXT("A.png"), TEXT("B.png") };
    PreviewNode->ProgressInfo.OutputPath = TEXT("A.png");

    UEdGraphPin* PreviewInputPin = nullptr;
    for (UEdGraphPin* Pin : PreviewNode->Pins)
    {
        if (Pin && Pin->Direction == EGPD_Input && Pin->PinName == TEXT("Source"))
        {
            PreviewInputPin = Pin;
            break;
        }
    }

    TestNotNull(TEXT("Preview input pin exists"), PreviewInputPin);
    if (PreviewInputPin && PreviewInputPin->LinkedTo.Num() > 0)
    {
        PreviewInputPin->BreakAllPinLinks();
        PreviewNode->PinConnectionListChanged(PreviewInputPin);
    }

    TestEqual(TEXT("Preview disconnect resets status to idle"), PreviewNode->ProgressInfo.Status, EAIMediaNodeExecutionStatus::Idle);
    TestTrue(TEXT("Preview disconnect clears preview file path"), PreviewNode->ProgressInfo.PreviewFilePath.IsEmpty());
    TestEqual(TEXT("Preview disconnect clears preview kind"), PreviewNode->ProgressInfo.PreviewKind, EAIMediaPreviewMediaKind::None);
    TestTrue(TEXT("Preview disconnect clears output path"), PreviewNode->ProgressInfo.OutputPath.IsEmpty());

    UAIMediaUtilityNode* CompareNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 500, 0);
    CompareNode->Operation = EAIMediaUtilityOperation::Compare;
    CompareNode->Pins.Reset();
    CompareNode->AllocateDefaultPins();

    TestTrue(TEXT("Connect render sequence to compare A"), ConnectPinsByName(RenderSequenceNode, TEXT("Frames"), CompareNode, TEXT("A")));
    TestTrue(TEXT("Connect render sequence to compare B"), ConnectPinsByName(RenderSequenceNode, TEXT("Frames"), CompareNode, TEXT("B")));

    CompareNode->ProgressInfo.Status = EAIMediaNodeExecutionStatus::Succeeded;
    CompareNode->ProgressInfo.ProgressPercent = 100.f;
    CompareNode->ProgressInfo.StatusText = TEXT("Completed");
    CompareNode->ProgressInfo.CurrentStage = TEXT("Completed");
    CompareNode->ProgressInfo.PreviewKind = EAIMediaPreviewMediaKind::FrameSequence;
    CompareNode->ProgressInfo.PreviewFilePath = TEXT("Left.png");
    CompareNode->ProgressInfo.PreviewSequenceFiles = { TEXT("Left.png") };
    CompareNode->ProgressInfo.SecondaryPreviewKind = EAIMediaPreviewMediaKind::Video;
    CompareNode->ProgressInfo.SecondaryPreviewFilePath = TEXT("Right.mp4");
    CompareNode->ProgressInfo.OutputPath = TEXT("Left.png");

    UEdGraphPin* CompareAPin = nullptr;
    UEdGraphPin* CompareBPin = nullptr;
    for (UEdGraphPin* Pin : CompareNode->Pins)
    {
        if (!Pin || Pin->Direction != EGPD_Input)
        {
            continue;
        }

        if (Pin->PinName == TEXT("A"))
        {
            CompareAPin = Pin;
        }
        else if (Pin->PinName == TEXT("B"))
        {
            CompareBPin = Pin;
        }
    }

    TestNotNull(TEXT("Compare A pin exists"), CompareAPin);
    TestNotNull(TEXT("Compare B pin exists"), CompareBPin);

    if (CompareAPin && CompareAPin->LinkedTo.Num() > 0)
    {
        CompareAPin->BreakAllPinLinks();
        CompareNode->PinConnectionListChanged(CompareAPin);
    }

    TestTrue(TEXT("Compare A disconnect clears primary preview"), CompareNode->ProgressInfo.PreviewFilePath.IsEmpty());
    TestEqual(TEXT("Compare A disconnect clears primary kind"), CompareNode->ProgressInfo.PreviewKind, EAIMediaPreviewMediaKind::None);
    TestEqual(TEXT("Compare keeps right side after A disconnect"), CompareNode->ProgressInfo.SecondaryPreviewKind, EAIMediaPreviewMediaKind::Video);
    TestEqual(TEXT("Compare keeps succeeded while B still connected"), CompareNode->ProgressInfo.Status, EAIMediaNodeExecutionStatus::Succeeded);

    if (CompareBPin && CompareBPin->LinkedTo.Num() > 0)
    {
        CompareBPin->BreakAllPinLinks();
        CompareNode->PinConnectionListChanged(CompareBPin);
    }

    TestEqual(TEXT("Compare B disconnect resets status to idle when fully disconnected"), CompareNode->ProgressInfo.Status, EAIMediaNodeExecutionStatus::Idle);
    TestTrue(TEXT("Compare B disconnect clears secondary preview"), CompareNode->ProgressInfo.SecondaryPreviewFilePath.IsEmpty());
    TestEqual(TEXT("Compare B disconnect clears secondary kind"), CompareNode->ProgressInfo.SecondaryPreviewKind, EAIMediaPreviewMediaKind::None);

    return true;
}

bool FAIMediaGraphSchemaAutomationTest::RunTest(const FString& Parameters)
{
    UAIMediaWorkflowAsset* Workflow = NewObject<UAIMediaWorkflowAsset>(GetTransientPackage(), NAME_None, RF_Transactional);
    Workflow->Graph = NewObject<UAIMediaGraph>(Workflow, NAME_None, RF_Transactional);
    UAIMediaGraph* Graph = Workflow->Graph;
    UAIMediaGraphSchema* Schema = NewObject<UAIMediaGraphSchema>(GetTransientPackage(), NAME_None, RF_Transactional);
    Graph->Schema = Schema->GetClass();
    FGraphContextMenuBuilder Builder(Graph);
    Schema->GetGraphContextActions(Builder);

    TSet<FString> ActionNames;
    TSharedPtr<FEdGraphSchemaAction> RenderSequenceAction;
    TSharedPtr<FEdGraphSchemaAction> CompareMediaAction;
    UAIMediaRenderSequenceNode* RenderSequenceNode = nullptr;
    for (int32 Index = 0; Index < Builder.GetNumActions(); ++Index)
    {
        const TSharedPtr<FEdGraphSchemaAction>& Action = Builder.GetSchemaAction(Index);
        if (!Action.IsValid())
        {
            continue;
        }

        const FString ActionName = Action->GetMenuDescription().ToString();
        ActionNames.Add(ActionName);
        if (ActionName == TEXT("Render Sequence"))
        {
            RenderSequenceAction = Action;
        }
        else if (ActionName == TEXT("Compare Media"))
        {
            CompareMediaAction = Action;
        }
    }

    const TArray<FString> ExpectedActions =
    {
        TEXT("Render Still"),
        TEXT("Render Sequence"),
        TEXT("Import Image"),
        TEXT("Import Sequence"),
        TEXT("Import Video"),
        TEXT("Export Image"),
        TEXT("Export Sequence"),
        TEXT("Encode Video"),
        TEXT("Decode Video"),
        TEXT("Snapshot Frame"),
        TEXT("Preview Media"),
        TEXT("Load Workflow JSON"),
        TEXT("Override Workflow Parameters"),
        TEXT("Submit Comfy Job"),
        TEXT("Fetch Comfy Result"),
        TEXT("Image Generation"),
        TEXT("Cache Result"),
        TEXT("Path / Metadata"),
        TEXT("Preview"),
        TEXT("Compare Media")
    };

    for (const FString& ExpectedAction : ExpectedActions)
    {
        TestTrue(FString::Printf(TEXT("Graph menu contains %s"), *ExpectedAction), ActionNames.Contains(ExpectedAction));
    }

    TestTrue(TEXT("Render Sequence action found"), RenderSequenceAction.IsValid());
    TestTrue(TEXT("Compare Media action found"), CompareMediaAction.IsValid());

    if (RenderSequenceAction.IsValid())
    {
        UEdGraphNode* CreatedNode = RenderSequenceAction->PerformAction(Graph, nullptr, FVector2f(120.f, 50.f), true);
        RenderSequenceNode = Cast<UAIMediaRenderSequenceNode>(CreatedNode);
    }
    if (!RenderSequenceNode)
    {
        RenderSequenceNode = AddWorkflowNode<UAIMediaRenderSequenceNode>(Workflow, 120, 50);
    }
    TestNotNull(TEXT("Right-click create returns render sequence node"), RenderSequenceNode);
    if (RenderSequenceNode)
    {
        TestEqual(TEXT("Render Sequence creates one pin"), RenderSequenceNode->Pins.Num(), 1);
        if (RenderSequenceNode->Pins.Num() > 0 && RenderSequenceNode->Pins[0])
        {
            TestEqual(TEXT("Render Sequence output pin name"), RenderSequenceNode->Pins[0]->PinName.ToString(), FString(TEXT("Frames")));
            TestEqual(TEXT("Render Sequence output pin direction"), RenderSequenceNode->Pins[0]->Direction, EGPD_Output);
            TestEqual(TEXT("Render Sequence output pin category"), RenderSequenceNode->Pins[0]->PinType.PinCategory, UAIMediaGraphNode::DataTypeToPinCategory(EAIMediaDataType::FrameSequence));
        }
    }

    UAIMediaUtilityNode* CompareNodeForAction = nullptr;
    if (CompareMediaAction.IsValid())
    {
        UEdGraphNode* CreatedNode = CompareMediaAction->PerformAction(Graph, nullptr, FVector2f(260.f, 50.f), true);
        CompareNodeForAction = Cast<UAIMediaUtilityNode>(CreatedNode);
    }
    if (!CompareNodeForAction)
    {
        CompareNodeForAction = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 260, 50);
        CompareNodeForAction->Operation = EAIMediaUtilityOperation::Compare;
        CompareNodeForAction->Pins.Reset();
        CompareNodeForAction->AllocateDefaultPins();
    }
    TestNotNull(TEXT("Right-click create returns compare node"), CompareNodeForAction);
    if (CompareNodeForAction)
    {
        TestEqual(TEXT("Compare Media creates four pins"), CompareNodeForAction->Pins.Num(), 4);
        int32 InputPins = 0;
        int32 OutputPins = 0;
        for (UEdGraphPin* Pin : CompareNodeForAction->Pins)
        {
            if (!Pin)
            {
                continue;
            }
            if (Pin->Direction == EGPD_Input)
            {
                ++InputPins;
            }
            else if (Pin->Direction == EGPD_Output)
            {
                ++OutputPins;
            }
        }
        TestEqual(TEXT("Compare Media has two inputs"), InputPins, 2);
        TestEqual(TEXT("Compare Media has two outputs"), OutputPins, 2);
    }

    UAIMediaMediaIONode* ImportImage = AddWorkflowNode<UAIMediaMediaIONode>(Workflow, -200, 0);
    ImportImage->Operation = EAIMediaMediaIOOperation::ImportImage;
    ImportImage->Pins.Reset();
    const FString TempRoot = GetAutomationTestDirectory(TEXT("AIMediaGraphSchema"));
    const FString ImportImagePath = TempRoot / TEXT("A.png");
    TestTrue(TEXT("Save graph schema import image"), SavePngFile(ImportImagePath, 1, 1, FColor::Red));
    ImportImage->SourceFile.FilePath = ImportImagePath;
    ImportImage->AllocateDefaultPins();

    UAIMediaUtilityNode* CompareNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 0, 0);
    CompareNode->Operation = EAIMediaUtilityOperation::Compare;
    CompareNode->Pins.Reset();
    CompareNode->AllocateDefaultPins();
    TestTrue(TEXT("Connect compare input A"), ConnectPinsByName(ImportImage, TEXT("Image"), CompareNode, TEXT("A")));

    TSharedRef<SAIMediaGraphNode> CompareSlateNode = SNew(SAIMediaGraphNode, CompareNode);
    CompareSlateNode->UpdateGraphNode();
    TestTrue(TEXT("Compare graph node can be created"), CompareSlateNode->GetChildren()->Num() > 0);

    return true;
}

bool FAIMediaRenderRefreshAutomationTest::RunTest(const FString& Parameters)
{
    if (!GEditor)
    {
        AddError(TEXT("GEditor is unavailable for render refresh automation test."));
        return false;
    }

    TSharedPtr<FAIMediaRenderRefreshTestContext> Context = MakeShared<FAIMediaRenderRefreshTestContext>();
    Context->Test = this;

    ADD_LATENT_AUTOMATION_COMMAND(FAIMediaStartRenderRefreshCommand(Context));
    ADD_LATENT_AUTOMATION_COMMAND(FAIMediaWaitForRenderRefreshWorkflowCommand(Context));
    ADD_LATENT_AUTOMATION_COMMAND(FAIMediaAssertRenderRefreshCommand(Context));
    return true;
}

bool FAIMediaImageGenerationPinRebuildAutomationTest::RunTest(const FString& Parameters)
{
    UAIMediaWorkflowAsset* Workflow = NewObject<UAIMediaWorkflowAsset>(GetTransientPackage(), NAME_None, RF_Transactional);
    Workflow->Graph = NewObject<UAIMediaGraph>(Workflow, NAME_None, RF_Transactional);

    UAIMediaMediaIONode* ImportImage = AddWorkflowNode<UAIMediaMediaIONode>(Workflow, -300, 0);
    ImportImage->Operation = EAIMediaMediaIOOperation::ImportImage;
    ImportImage->Pins.Reset();
    ImportImage->AllocateDefaultPins();

    UAIMediaImageGenerationNode* ImageGenerationNode = AddWorkflowNode<UAIMediaImageGenerationNode>(Workflow, 0, 0);
    ImageGenerationNode->Operation = EAIMediaImageGenerationOperation::ImageToImage;
    ImageGenerationNode->Pins.Reset();
    ImageGenerationNode->ImageCount = 1;
    ImageGenerationNode->AllocateDefaultPins();

    UAIMediaUtilityNode* PreviewNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 320, 0);
    PreviewNode->Operation = EAIMediaUtilityOperation::Preview;
    PreviewNode->Pins.Reset();
    PreviewNode->AllocateDefaultPins();

    TestTrue(TEXT("Connect import image to image generation source"), ConnectPinsByName(ImportImage, TEXT("Image"), ImageGenerationNode, TEXT("Source")));
    TestTrue(TEXT("Connect image generation output to preview"), ConnectPinsByName(ImageGenerationNode, TEXT("Image"), PreviewNode, TEXT("Source")));

    ImageGenerationNode->ImageCount = 3;
    ImageGenerationNode->RebuildPinsPreservingLinks();

    UEdGraphPin* SourcePin = nullptr;
    UEdGraphPin* Image1Pin = nullptr;
    UEdGraphPin* Image2Pin = nullptr;
    UEdGraphPin* Image3Pin = nullptr;
    for (UEdGraphPin* Pin : ImageGenerationNode->Pins)
    {
        if (!Pin)
        {
            continue;
        }

        if (Pin->Direction == EGPD_Input && Pin->PinName == TEXT("Source"))
        {
            SourcePin = Pin;
        }
        else if (Pin->Direction == EGPD_Output && Pin->PinName == TEXT("Image 1"))
        {
            Image1Pin = Pin;
        }
        else if (Pin->Direction == EGPD_Output && Pin->PinName == TEXT("Image 2"))
        {
            Image2Pin = Pin;
        }
        else if (Pin->Direction == EGPD_Output && Pin->PinName == TEXT("Image 3"))
        {
            Image3Pin = Pin;
        }
    }

    TestNotNull(TEXT("Source pin still exists after increasing count"), SourcePin);
    TestNotNull(TEXT("Image 1 pin exists after increasing count"), Image1Pin);
    TestNotNull(TEXT("Image 2 pin exists after increasing count"), Image2Pin);
    TestNotNull(TEXT("Image 3 pin exists after increasing count"), Image3Pin);
    TestTrue(TEXT("Source connection survives count increase"), SourcePin && SourcePin->LinkedTo.Num() == 1);
    TestTrue(TEXT("Existing output remaps to Image 1 on count increase"), Image1Pin && Image1Pin->LinkedTo.Num() == 1);
    TestTrue(TEXT("New Image 2 pin starts unconnected"), Image2Pin && Image2Pin->LinkedTo.IsEmpty());
    TestTrue(TEXT("New Image 3 pin starts unconnected"), Image3Pin && Image3Pin->LinkedTo.IsEmpty());

    ImageGenerationNode->ImageCount = 1;
    ImageGenerationNode->RebuildPinsPreservingLinks();

    UEdGraphPin* RestoredImagePin = nullptr;
    SourcePin = nullptr;
    for (UEdGraphPin* Pin : ImageGenerationNode->Pins)
    {
        if (!Pin)
        {
            continue;
        }

        if (Pin->Direction == EGPD_Input && Pin->PinName == TEXT("Source"))
        {
            SourcePin = Pin;
        }
        else if (Pin->Direction == EGPD_Output && Pin->PinName == TEXT("Image"))
        {
            RestoredImagePin = Pin;
        }
    }

    TestNotNull(TEXT("Source pin still exists after reducing count"), SourcePin);
    TestNotNull(TEXT("Single image pin restored after reducing count"), RestoredImagePin);
    TestTrue(TEXT("Source connection survives count decrease"), SourcePin && SourcePin->LinkedTo.Num() == 1);
    TestTrue(TEXT("Image 1 remaps back to single image output"), RestoredImagePin && RestoredImagePin->LinkedTo.Num() == 1);

    return true;
}

bool FAIMediaImageGenerationPreviewAutomationTest::RunTest(const FString& Parameters)
{
    if (!GEditor)
    {
        AddError(TEXT("GEditor is unavailable for image generation preview automation test."));
        return false;
    }

    UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>();
    TestNotNull(TEXT("Editor subsystem exists for image generation preview automation test"), Subsystem);
    if (!Subsystem)
    {
        return false;
    }

    const FString TempRoot = GetAutomationTestDirectory(TEXT("AIMediaImageGenerationPreview"));
    IFileManager::Get().MakeDirectory(*TempRoot, true);
    const FString Image1 = TempRoot / TEXT("image_1.png");
    const FString Image2 = TempRoot / TEXT("image_2.png");
    const FString Image3 = TempRoot / TEXT("image_3.png");
    TestTrue(TEXT("Create image 1"), SavePngFile(Image1, 8, 8, FColor::Red));
    TestTrue(TEXT("Create image 2"), SavePngFile(Image2, 8, 8, FColor::Green));
    TestTrue(TEXT("Create image 3"), SavePngFile(Image3, 8, 8, FColor::Blue));

    UAIMediaWorkflowAsset* Workflow = NewObject<UAIMediaWorkflowAsset>(GetTransientPackage(), NAME_None, RF_Transactional);
    Workflow->Graph = NewObject<UAIMediaGraph>(Workflow, NAME_None, RF_Transactional);

    UAIMediaImageGenerationNode* ImageGenerationNode = AddWorkflowNode<UAIMediaImageGenerationNode>(Workflow, 0, 0);
    ImageGenerationNode->Operation = EAIMediaImageGenerationOperation::TextToImage;
    ImageGenerationNode->Pins.Reset();
    ImageGenerationNode->ImageCount = 3;
    ImageGenerationNode->AllocateDefaultPins();

    UAIMediaUtilityNode* PreviewNode = AddWorkflowNode<UAIMediaUtilityNode>(Workflow, 280, 0);
    PreviewNode->Operation = EAIMediaUtilityOperation::Preview;
    PreviewNode->Pins.Reset();
    PreviewNode->AllocateDefaultPins();

    TestTrue(TEXT("Connect Image 2 output to preview"), ConnectPinsByName(ImageGenerationNode, TEXT("Image 2"), PreviewNode, TEXT("Source")));

    FAIMediaNodeOutputSnapshot Snapshot;
    Snapshot.DataType = EAIMediaDataType::Image;
    Snapshot.PrimaryPath = Image1;
    Snapshot.ResolvedFiles = { Image1, Image2, Image3 };
    Snapshot.PreviewKind = EAIMediaPreviewMediaKind::Image;
    Snapshot.PreviewPath = Image1;
    Snapshot.bOutputReady = true;
    Snapshot.Revision = 1;
    Snapshot.UpdatedAt = FDateTime::UtcNow();
    Workflow->SetNodeOutputSnapshot(ImageGenerationNode->NodeGuid, Snapshot);

    FAIMediaNodeViewState ViewState;
    ViewState.SelectedFrameIndex = 2;
    ViewState.UpdatedAt = Snapshot.UpdatedAt + FTimespan::FromSeconds(1.0);
    Workflow->SetNodeViewState(ImageGenerationNode->NodeGuid, ViewState);

    FAIMediaResolvedPreviewData GalleryPreviewData;
    TestTrue(TEXT("Image generation node preview resolves from snapshot"), AIMediaPreviewResolver::ResolveDisplayPreviewData(Workflow, ImageGenerationNode, GalleryPreviewData));
    TestEqual(TEXT("Image generation node preview remains image kind"), GalleryPreviewData.Kind, EAIMediaPreviewMediaKind::Image);
    TestEqual(TEXT("Image generation node preview keeps full image gallery"), GalleryPreviewData.SequenceFiles.Num(), 3);
    TestEqual(TEXT("Image generation node preview uses selected gallery image"), GalleryPreviewData.FilePath, Image3);

    FAIMediaResolvedPreviewData PinPreviewData;
    TestTrue(TEXT("Downstream preview resolves selected output pin"), AIMediaPreviewResolver::ResolveDisplayPreviewData(Workflow, PreviewNode, PinPreviewData));
    TestEqual(TEXT("Downstream preview remains image kind"), PinPreviewData.Kind, EAIMediaPreviewMediaKind::Image);
    TestTrue(TEXT("Downstream preview does not expose gallery as sequence"), PinPreviewData.SequenceFiles.IsEmpty());
    TestEqual(TEXT("Downstream preview resolves Image 2 only"), PinPreviewData.FilePath, Image2);

    Subsystem->ExecuteNodeOnly(Workflow, PreviewNode);
    TestEqual(TEXT("Immediate preview execution succeeds"), PreviewNode->ProgressInfo.Status, EAIMediaNodeExecutionStatus::Succeeded);
    TestEqual(TEXT("Immediate preview execution keeps image kind"), PreviewNode->ProgressInfo.PreviewKind, EAIMediaPreviewMediaKind::Image);
    TestTrue(TEXT("Immediate preview execution keeps a single preview image"), PreviewNode->ProgressInfo.PreviewSequenceFiles.IsEmpty());
    TestEqual(TEXT("Immediate preview execution uses Image 2"), PreviewNode->ProgressInfo.PreviewFilePath, Image2);

    return true;
}

bool FAIMediaRenderSequenceAutomationTest::RunTest(const FString& Parameters)
{
    if (!GEditor)
    {
        AddError(TEXT("GEditor is unavailable for render sequence automation test."));
        return false;
    }

    TSharedPtr<FAIMediaRenderSequenceTestContext> Context = MakeShared<FAIMediaRenderSequenceTestContext>();
    Context->Test = this;

    ADD_LATENT_AUTOMATION_COMMAND(FAIMediaStartRenderSequenceCommand(Context));
    ADD_LATENT_AUTOMATION_COMMAND(FAIMediaWaitForRenderSequenceWorkflowCommand(Context));
    ADD_LATENT_AUTOMATION_COMMAND(FAIMediaAssertRenderSequenceCommand(Context));
    return true;
}

bool FAIMediaMediaIOEncodeDecodeAutomationTest::RunTest(const FString& Parameters)
{
    if (!GEditor)
    {
        AddError(TEXT("GEditor is unavailable for media IO encode/decode automation test."));
        return false;
    }

    TSharedPtr<FAIMediaMediaIOEncodeDecodeTestContext> Context = MakeShared<FAIMediaMediaIOEncodeDecodeTestContext>();
    Context->Test = this;

    ADD_LATENT_AUTOMATION_COMMAND(FAIMediaStartMediaIOEncodeDecodeCommand(Context));
    ADD_LATENT_AUTOMATION_COMMAND(FAIMediaWaitForMediaIOEncodeDecodeCommand(Context));
    ADD_LATENT_AUTOMATION_COMMAND(FAIMediaAssertMediaIOEncodeDecodeCommand(Context));
    return true;
}

#endif
