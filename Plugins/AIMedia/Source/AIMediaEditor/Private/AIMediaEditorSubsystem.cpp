#include "AIMediaEditorSubsystem.h"

#include "AIMediaComfyNode.h"
#include "AIMediaEditorSettings.h"
#include "AIMediaGraph.h"
#include "AIMediaGraphNode.h"
#include "AIMediaMediaIONode.h"
#include "AIMediaPreviewResolver.h"
#include "AIMediaRenderNode.h"
#include "AIMediaUtilityNode.h"
#include "AIMediaWorkflowAsset.h"
#include "Editor.h"
#include "HAL/FileManager.h"
#include "HttpModule.h"
#include "Interfaces/IHttpResponse.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MoviePipelineOutputSetting.h"
#include "MoviePipelinePIEExecutor.h"
#include "MoviePipelinePrimaryConfig.h"
#include "MoviePipelineQueue.h"
#include "MoviePipelineQueueSubsystem.h"
#include "MoviePipelineDeferredPasses.h"
#include "MoviePipelineImageSequenceOutput.h"
#include "MovieScene.h"
#include "Misc/PackageName.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "EdGraph/EdGraph.h"
#include "UObject/SavePackage.h"

namespace
{
    FString DescribeExecutionStatus(EAIMediaNodeExecutionStatus Status)
    {
        switch (Status)
        {
        case EAIMediaNodeExecutionStatus::Idle: return TEXT("Idle");
        case EAIMediaNodeExecutionStatus::Queued: return TEXT("Queued");
        case EAIMediaNodeExecutionStatus::Running: return TEXT("Running");
        case EAIMediaNodeExecutionStatus::Succeeded: return TEXT("Succeeded");
        case EAIMediaNodeExecutionStatus::Failed: return TEXT("Failed");
        case EAIMediaNodeExecutionStatus::Cancelled: return TEXT("Cancelled");
        default: return TEXT("Unknown");
        }
    }

    FString DescribeDataType(EAIMediaDataType DataType)
    {
        switch (DataType)
        {
        case EAIMediaDataType::None: return TEXT("None");
        case EAIMediaDataType::Any: return TEXT("Any");
        case EAIMediaDataType::Image: return TEXT("Image");
        case EAIMediaDataType::FrameSequence: return TEXT("FrameSequence");
        case EAIMediaDataType::Video: return TEXT("Video");
        case EAIMediaDataType::WorkflowTemplate: return TEXT("WorkflowTemplate");
        case EAIMediaDataType::JobHandle: return TEXT("JobHandle");
        case EAIMediaDataType::Metadata: return TEXT("Metadata");
        default: return TEXT("Unknown");
        }
    }

    FString DescribePreviewKind(EAIMediaPreviewMediaKind Kind)
    {
        switch (Kind)
        {
        case EAIMediaPreviewMediaKind::None: return TEXT("None");
        case EAIMediaPreviewMediaKind::Image: return TEXT("Image");
        case EAIMediaPreviewMediaKind::FrameSequence: return TEXT("FrameSequence");
        case EAIMediaPreviewMediaKind::Video: return TEXT("Video");
        default: return TEXT("Unknown");
        }
    }

    FString DescribeFirstPath(const TArray<FString>& Paths)
    {
        if (Paths.IsEmpty())
        {
            return TEXT("<none>");
        }
        return Paths[0];
    }

    void CollectDirectRealtimeDownstreamNodesForExecution(
        UAIMediaGraphNode* SourceNode,
        TArray<UAIMediaGraphNode*>& OutRealtimeNodes)
    {
        if (!SourceNode)
        {
            return;
        }

        TSet<FGuid> AddedNodeIds;
        for (UEdGraphPin* OutputPin : SourceNode->Pins)
        {
            if (!OutputPin || OutputPin->Direction != EGPD_Output)
            {
                continue;
            }

            for (UEdGraphPin* LinkedPin : OutputPin->LinkedTo)
            {
                UAIMediaGraphNode* DownstreamNode = LinkedPin ? Cast<UAIMediaGraphNode>(LinkedPin->GetOwningNode()) : nullptr;
                if (!DownstreamNode || !DownstreamNode->IsRealtimeNode() || AddedNodeIds.Contains(DownstreamNode->NodeGuid))
                {
                    continue;
                }

                AddedNodeIds.Add(DownstreamNode->NodeGuid);
                OutRealtimeNodes.AddUnique(DownstreamNode);
            }
        }
    }

    FString SanitizeNodeFolder(const UObject* WorkflowAsset, const UAIMediaGraphNode* Node)
    {
        const UObject* WorkflowObject = WorkflowAsset;
        if (const UAIMediaGraph* WorkflowGraph = Cast<UAIMediaGraph>(WorkflowObject))
        {
            WorkflowObject = WorkflowGraph->GetOuter();
        }

        const FString WorkflowName = WorkflowObject ? WorkflowObject->GetName() : TEXT("Workflow");
        const FString NodeName = Node ? Node->GetName() : TEXT("Node");
        return WorkflowName / NodeName;
    }

    FString ResolveProjectRelativeDirectory(const FDirectoryPath& Directory)
    {
        FString Path = Directory.Path;
        if (Path.IsEmpty())
        {
            return FPaths::ProjectSavedDir();
        }

        if (FPaths::IsRelative(Path))
        {
            Path = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir(), Path);
        }

        return Path;
    }

    FString GetFFmpegProgressDirectory(const UAIMediaEditorSettings* Settings)
    {
        const FString CacheDirectory = ResolveProjectRelativeDirectory(Settings->CacheDirectory);
        const FString ProgressDirectory = CacheDirectory / TEXT("FFmpegProgress");
        IFileManager::Get().MakeDirectory(*ProgressDirectory, true);
        return ProgressDirectory;
    }

    bool DeleteFileWithRetries(const FString& FilePath, int32 MaxAttempts = 10, float DelaySeconds = 0.05f)
    {
        if (FilePath.IsEmpty() || !FPaths::FileExists(FilePath))
        {
            return true;
        }

        for (int32 Attempt = 0; Attempt < MaxAttempts; ++Attempt)
        {
            if (IFileManager::Get().Delete(*FilePath, false, true, true))
            {
                return true;
            }

            if (!FPaths::FileExists(FilePath))
            {
                return true;
            }

            FPlatformProcess::Sleep(DelaySeconds);
        }

        return !FPaths::FileExists(FilePath);
    }

    void ClearOfflineNodePreviewStateForReexecution(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* Node)
    {
        if (!WorkflowAsset || !Node || Node->IsRealtimeNode())
        {
            return;
        }

        Node->Modify();
        Node->ClearPreviewState();

        FAIMediaNodeOutputSnapshot ClearedSnapshot;
        ClearedSnapshot.bOutputReady = false;
        ClearedSnapshot.UpdatedAt = FDateTime::UtcNow();
        WorkflowAsset->SetNodeOutputSnapshot(Node->NodeGuid, ClearedSnapshot);

        if (UEdGraph* Graph = Node->GetGraph())
        {
            Graph->NotifyGraphChanged();
        }
    }

    void MergeExecutionValues(FAIMediaExecutionValue& InOutValue, const FAIMediaExecutionValue& Other)
    {
        if (InOutValue.DataType == EAIMediaDataType::None || InOutValue.DataType == EAIMediaDataType::Any)
        {
            InOutValue.DataType = Other.DataType;
        }

        InOutValue.FilePaths.Append(Other.FilePaths);
        if (!Other.JsonPayload.IsEmpty())
        {
            InOutValue.JsonPayload = Other.JsonPayload;
        }

        for (const TPair<FString, FString>& Pair : Other.Metadata)
        {
            InOutValue.Metadata.Add(Pair.Key, Pair.Value);
        }
    }

    void AppendUniqueFiles(TArray<FString>& InOutFiles, const TArray<FString>& FilesToAppend)
    {
        for (const FString& File : FilesToAppend)
        {
            InOutFiles.AddUnique(File);
        }
    }

    FString GetNodeDisplayName(const UAIMediaGraphNode* Node)
    {
        return Node ? Node->GetNodeTitle(ENodeTitleType::ListView).ToString() : TEXT("Node");
    }

    TArray<FString> FindFilesInDirectory(const FString& Directory, const FString& Wildcard)
    {
        TArray<FString> Result;
        IFileManager::Get().FindFilesRecursive(Result, *Directory, *Wildcard, true, false);
        Result.Sort();
        return Result;
    }

    TArray<FString> CollectOutputFiles(const FString& Directory)
    {
        TArray<FString> Files;
        IFileManager::Get().FindFilesRecursive(Files, *Directory, TEXT("*.*"), true, false);
        Files.Sort();
        return Files;
    }

    bool IsPreviewableImageFile(const FString& FilePath)
    {
        if (FilePath.IsEmpty() || !FPaths::FileExists(FilePath))
        {
            return false;
        }

        const FString Extension = FPaths::GetExtension(FilePath, false).ToLower();
        return Extension == TEXT("png")
            || Extension == TEXT("jpg")
            || Extension == TEXT("jpeg")
            || Extension == TEXT("bmp")
            || Extension == TEXT("exr");
    }

    FString ResolvePreviewFilePath(const FAIMediaExecutionValue& OutputValue, const FString& OutputPath)
    {
        for (const FString& FilePath : OutputValue.FilePaths)
        {
            if (IsPreviewableImageFile(FilePath))
            {
                return FilePath;
            }
        }

        if (IsPreviewableImageFile(OutputPath))
        {
            return OutputPath;
        }

        if (!OutputPath.IsEmpty() && IFileManager::Get().DirectoryExists(*OutputPath))
        {
            for (const FString& FilePath : CollectOutputFiles(OutputPath))
            {
                if (IsPreviewableImageFile(FilePath))
                {
                    return FilePath;
                }
            }
        }

        return FString();
    }

    FString SerializePathArray(const TArray<FString>& Paths)
    {
        FString Result;
        for (const FString& Path : Paths)
        {
            if (!Result.IsEmpty())
            {
                Result += TEXT("|");
            }
            Result += Path.Replace(TEXT("|"), TEXT("%7C"));
        }
        return Result;
    }

    TArray<FString> DeserializePathArray(const FString& Serialized)
    {
        TArray<FString> Result;
        if (Serialized.IsEmpty())
        {
            return Result;
        }

        TArray<FString> Parts;
        Serialized.ParseIntoArray(Parts, TEXT("|"), true);
        for (FString& Part : Parts)
        {
            Part.ReplaceInline(TEXT("%7C"), TEXT("|"));
            if (!Part.IsEmpty())
            {
                Result.Add(Part);
            }
        }
        return Result;
    }

    bool IsVideoFile(const FString& FilePath)
    {
        if (FilePath.IsEmpty())
        {
            return false;
        }

        const FString Extension = FPaths::GetExtension(FilePath, false).ToLower();
        return Extension == TEXT("mp4")
            || Extension == TEXT("mov")
            || Extension == TEXT("avi")
            || Extension == TEXT("mkv")
            || Extension == TEXT("wmv");
    }

    bool HasVideoFileExtension(const FString& FilePath)
    {
        if (FilePath.IsEmpty())
        {
            return false;
        }

        const FString Extension = FPaths::GetExtension(FilePath, false).ToLower();
        return Extension == TEXT("mp4")
            || Extension == TEXT("mov")
            || Extension == TEXT("avi")
            || Extension == TEXT("mkv")
            || Extension == TEXT("wmv");
    }

    FString ResolvePreferredPosterFramePath(const FAIMediaExecutionValue& Value)
    {
        const FString MetadataPosterPath = Value.Metadata.FindRef(TEXT("poster_frame_path"));
        if (!MetadataPosterPath.IsEmpty())
        {
            return MetadataPosterPath;
        }

        if (Value.FilePaths.Num() > 0 && !IsVideoFile(Value.FilePaths[0]))
        {
            return Value.FilePaths[0];
        }

        return FString();
    }

    bool DoesRefreshSourceExist(const FString& SourceOutputPath)
    {
        if (SourceOutputPath.IsEmpty())
        {
            return false;
        }

        if (IFileManager::Get().DirectoryExists(*SourceOutputPath))
        {
            return CollectOutputFiles(SourceOutputPath).Num() > 0;
        }

        return FPaths::FileExists(SourceOutputPath);
    }

    bool HasPrimaryPreviewData(const FAIMediaNodeProgressInfo& ProgressInfo)
    {
        return !ProgressInfo.PreviewFilePath.IsEmpty()
            || !ProgressInfo.PreviewSequenceFiles.IsEmpty()
            || (ProgressInfo.PreviewKind == EAIMediaPreviewMediaKind::Video && !ProgressInfo.PreviewFilePath.IsEmpty());
    }

    bool HasSecondaryPreviewData(const FAIMediaNodeProgressInfo& ProgressInfo)
    {
        return !ProgressInfo.SecondaryPreviewFilePath.IsEmpty()
            || !ProgressInfo.SecondaryPreviewSequenceFiles.IsEmpty()
            || ProgressInfo.SecondaryPreviewKind == EAIMediaPreviewMediaKind::Video;
    }

    bool IsRealtimeNodeDisplayReady(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node)
    {
        if (!WorkflowAsset || !Node || !Node->IsRealtimeNode() || Node->ProgressInfo.Status != EAIMediaNodeExecutionStatus::Succeeded)
        {
            return false;
        }

        FAIMediaNodeProgressInfo ResolvedProgressInfo = Node->ProgressInfo;
        if (!AIMediaPreviewResolver::ApplyResolvedRealtimePreviewToProgress(WorkflowAsset, Node, ResolvedProgressInfo))
        {
            return false;
        }

        if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
        {
            if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
            {
                return HasPrimaryPreviewData(ResolvedProgressInfo) && HasSecondaryPreviewData(ResolvedProgressInfo);
            }
        }

        return HasPrimaryPreviewData(ResolvedProgressInfo);
    }

    bool HasResolvedRealtimePreviewData(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node)
    {
        if (!WorkflowAsset || !Node || !Node->IsRealtimeNode())
        {
            return false;
        }

        if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
        {
            if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
            {
                FAIMediaResolvedPreviewData LeftData;
                FAIMediaResolvedPreviewData RightData;
                return AIMediaPreviewResolver::ResolveComparePreviewData(WorkflowAsset, UtilityNode, true, LeftData)
                    || AIMediaPreviewResolver::ResolveComparePreviewData(WorkflowAsset, UtilityNode, false, RightData);
            }
        }

        FAIMediaResolvedPreviewData PreviewData;
        return AIMediaPreviewResolver::ResolveDisplayPreviewData(WorkflowAsset, Node, PreviewData);
    }

    struct FAIMediaPreviewDescriptor
    {
        EAIMediaPreviewMediaKind Kind = EAIMediaPreviewMediaKind::None;
        FString PreviewFilePath;
        TArray<FString> SequenceFiles;
        FString PreviewPosterFilePath;
    };

    FAIMediaPreviewDescriptor BuildPreviewDescriptor(const FAIMediaExecutionValue& OutputValue, const FString& OutputPath)
    {
        FAIMediaPreviewDescriptor Descriptor;
        Descriptor.PreviewFilePath = ResolvePreviewFilePath(OutputValue, OutputPath);

        switch (OutputValue.DataType)
        {
        case EAIMediaDataType::FrameSequence:
            Descriptor.Kind = EAIMediaPreviewMediaKind::FrameSequence;
            Descriptor.SequenceFiles = OutputValue.FilePaths;
            break;
        case EAIMediaDataType::Video:
            Descriptor.Kind = EAIMediaPreviewMediaKind::Video;
            if (OutputValue.FilePaths.Num() > 0 && HasVideoFileExtension(OutputValue.FilePaths[0]))
            {
                Descriptor.PreviewFilePath = OutputValue.FilePaths[0];
            }
            else if (HasVideoFileExtension(OutputPath))
            {
                Descriptor.PreviewFilePath = OutputPath;
            }
            Descriptor.PreviewPosterFilePath = OutputValue.Metadata.FindRef(TEXT("poster_frame_path"));
            break;
        case EAIMediaDataType::Image:
            Descriptor.Kind = EAIMediaPreviewMediaKind::Image;
            break;
        default:
            if (!Descriptor.PreviewFilePath.IsEmpty())
            {
                Descriptor.Kind = EAIMediaPreviewMediaKind::Image;
            }
            else if (OutputValue.FilePaths.Num() > 1)
            {
                Descriptor.Kind = EAIMediaPreviewMediaKind::FrameSequence;
                Descriptor.SequenceFiles = OutputValue.FilePaths;
            }
            else if (OutputValue.FilePaths.Num() == 1 && IsVideoFile(OutputValue.FilePaths[0]))
            {
                Descriptor.Kind = EAIMediaPreviewMediaKind::Video;
                Descriptor.PreviewFilePath = OutputValue.FilePaths[0];
            }
            break;
        }

        if (Descriptor.Kind == EAIMediaPreviewMediaKind::FrameSequence && Descriptor.SequenceFiles.IsEmpty() && !OutputValue.FilePaths.IsEmpty())
        {
            Descriptor.SequenceFiles = OutputValue.FilePaths;
        }

        if (Descriptor.Kind == EAIMediaPreviewMediaKind::Video && Descriptor.PreviewPosterFilePath.IsEmpty())
        {
            Descriptor.PreviewPosterFilePath = ResolvePreferredPosterFramePath(OutputValue);
        }

        return Descriptor;
    }

    bool InferSequencePattern(const TArray<FString>& FilePaths, FString& OutPattern, int32& OutFrameCount)
    {
        if (FilePaths.IsEmpty())
        {
            return false;
        }

        const FString FirstFile = FPaths::GetCleanFilename(FilePaths[0]);
        int32 ExtensionDotIndex = INDEX_NONE;
        if (!FirstFile.FindLastChar(TEXT('.'), ExtensionDotIndex))
        {
            return false;
        }

        int32 DigitEnd = ExtensionDotIndex - 1;
        while (DigitEnd >= 0 && !FChar::IsDigit(FirstFile[DigitEnd]))
        {
            --DigitEnd;
        }
        if (DigitEnd < 0)
        {
            return false;
        }

        int32 DigitStart = DigitEnd;
        while (DigitStart >= 0 && FChar::IsDigit(FirstFile[DigitStart]))
        {
            --DigitStart;
        }
        ++DigitStart;

        const FString Prefix = FirstFile.Left(DigitStart);
        const FString Digits = FirstFile.Mid(DigitStart, DigitEnd - DigitStart + 1);
        const FString Suffix = FirstFile.Mid(ExtensionDotIndex);
        if (Digits.IsEmpty())
        {
            return false;
        }

        const FString Directory = FPaths::GetPath(FilePaths[0]);
        OutPattern = Directory / FString::Printf(TEXT("%s%%0%dd%s"), *Prefix, Digits.Len(), *Suffix);
        OutFrameCount = FilePaths.Num();
        return true;
    }

    FString GetOrDefaultOutputName(const UAIMediaMediaIONode* Node, const FString& DefaultStem, const FString& Extension)
    {
        FString FileName = Node->OutputFileName;
        if (FileName.IsEmpty())
        {
            FileName = DefaultStem;
        }
        if (!FileName.EndsWith(Extension, ESearchCase::IgnoreCase))
        {
            FileName += Extension;
        }
        return FileName;
    }

    FString GetVideoContainerExtension(EAIMediaVideoContainerFormat ContainerFormat)
    {
        switch (ContainerFormat)
        {
        case EAIMediaVideoContainerFormat::M4V:
            return TEXT(".m4v");
        case EAIMediaVideoContainerFormat::MOV:
            return TEXT(".mov");
        case EAIMediaVideoContainerFormat::MP4:
        default:
            return TEXT(".mp4");
        }
    }

    FString GetFFmpegVideoCodecArgument(EAIMediaVideoCodec VideoCodec)
    {
        switch (VideoCodec)
        {
        case EAIMediaVideoCodec::H265:
            return TEXT("libx265");
        case EAIMediaVideoCodec::H264:
        default:
            return TEXT("libx264");
        }
    }

    FString GetFFmpegEncoderPresetArgument(EAIMediaEncoderPreset Preset)
    {
        switch (Preset)
        {
        case EAIMediaEncoderPreset::Fast:
            return TEXT("fast");
        case EAIMediaEncoderPreset::Slow:
            return TEXT("slow");
        case EAIMediaEncoderPreset::Medium:
        default:
            return TEXT("medium");
        }
    }

    FString GetFFmpegPixelFormatArgument(EAIMediaPixelFormat PixelFormat)
    {
        switch (PixelFormat)
        {
        case EAIMediaPixelFormat::YUV422P:
            return TEXT("yuv422p");
        case EAIMediaPixelFormat::YUV444P:
            return TEXT("yuv444p");
        case EAIMediaPixelFormat::YUV420P:
        default:
            return TEXT("yuv420p");
        }
    }

    FString EscapeProcessArg(const FString& Value);

    FString BuildFFmpegEncodeArguments(const FAIMediaVideoEncodeSettings& EncodeSettings, const FString& SequencePattern, const FString& ProgressFilePath, const FString& OutputPath)
    {
        const FString OverwriteFlag = EncodeSettings.bOverwriteOutput ? TEXT("-y") : TEXT("-n");
        const FString CodecArg = GetFFmpegVideoCodecArgument(EncodeSettings.VideoCodec);
        const FString PixelFormat = GetFFmpegPixelFormatArgument(EncodeSettings.PixelFormat);
        const FString Preset = GetFFmpegEncoderPresetArgument(EncodeSettings.EncoderPreset);
        const int32 FrameRate = FMath::Max(1, EncodeSettings.FrameRate);
        const int32 QualityCRF = FMath::Clamp(EncodeSettings.QualityCRF, 0, 51);

        return FString::Printf(
            TEXT("%s -framerate %d -i %s -c:v %s -preset %s -crf %d -pix_fmt %s -movflags +faststart -progress %s -nostats %s"),
            *OverwriteFlag,
            FrameRate,
            *EscapeProcessArg(SequencePattern),
            *CodecArg,
            *Preset,
            QualityCRF,
            *PixelFormat,
            *EscapeProcessArg(ProgressFilePath),
            *EscapeProcessArg(OutputPath));
    }

    FString EscapeProcessArg(const FString& Value)
    {
        FString Escaped = Value;
        Escaped.ReplaceInline(TEXT("\""), TEXT("\\\""));
        return FString::Printf(TEXT("\"%s\""), *Escaped);
    }

    FString CopyFileToDirectory(const FString& SourceFilePath, const FString& TargetDirectory, const FString& NamePrefix = FString())
    {
        if (SourceFilePath.IsEmpty() || !FPaths::FileExists(SourceFilePath))
        {
            return FString();
        }

        IFileManager::Get().MakeDirectory(*TargetDirectory, true);
        const FString Filename = FPaths::GetCleanFilename(SourceFilePath);
        const FString TargetFilename = NamePrefix.IsEmpty() ? Filename : FString::Printf(TEXT("%s_%s"), *NamePrefix, *Filename);
        const FString TargetPath = TargetDirectory / TargetFilename;
        if (IFileManager::Get().Copy(*TargetPath, *SourceFilePath, true, true) == COPY_OK)
        {
            return TargetPath;
        }

        return FString();
    }

    void PersistWorkflowAssetToDisk(UAIMediaWorkflowAsset* WorkflowAsset)
    {
        if (!WorkflowAsset)
        {
            return;
        }

        UPackage* Package = WorkflowAsset->GetOutermost();
        if (!Package || Package == GetTransientPackage())
        {
            return;
        }

        const FString PackageName = Package->GetName();
        if (!FPackageName::IsValidLongPackageName(PackageName))
        {
            return;
        }

        const FString PackageFileName = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
        FSavePackageArgs SaveArgs;
        SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
        SaveArgs.SaveFlags = SAVE_NoError;
        SaveArgs.Error = GWarn;
        UPackage::SavePackage(Package, WorkflowAsset, *PackageFileName, SaveArgs);
    }

    FString FindFFmpegExecutablePath()
    {
        const TArray<FString> CandidatePaths =
        {
            TEXT("C:/ffmpeg/bin/ffmpeg.exe"),
            TEXT("C:/Program Files/ffmpeg/bin/ffmpeg.exe"),
            TEXT("C:/Program Files (x86)/ffmpeg/bin/ffmpeg.exe"),
            TEXT("D:/ffmpeg/bin/ffmpeg.exe"),
            TEXT("E:/ffmpeg/bin/ffmpeg.exe"),
            FPaths::Combine(FPlatformProcess::UserSettingsDir(), TEXT("../Local/Microsoft/WinGet/Links/ffmpeg.exe")),
            FPaths::Combine(FPlatformProcess::UserDir(), TEXT("AppData/Local/Microsoft/WinGet/Links/ffmpeg.exe"))
        };

        for (const FString& Candidate : CandidatePaths)
        {
            const FString Normalized = FPaths::ConvertRelativePathToFull(Candidate);
            if (FPaths::FileExists(Normalized))
            {
                return Normalized;
            }
        }

        FString StdOut;
        FString StdErr;
        int32 ReturnCode = INDEX_NONE;
        FPlatformProcess::ExecProcess(TEXT("where.exe"), TEXT("ffmpeg"), &ReturnCode, &StdOut, &StdErr);
        if (ReturnCode == 0)
        {
            TArray<FString> Lines;
            StdOut.ParseIntoArrayLines(Lines, true);
            for (FString& Line : Lines)
            {
                Line = Line.TrimStartAndEnd();
                if (!Line.IsEmpty() && FPaths::FileExists(Line))
                {
                    return Line;
                }
            }
        }

        return FString();
    }

    FString ResolveFFmpegExecutablePath(bool bPersistIfFound = false)
    {
        const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
        if (Settings && !Settings->FFmpegExecutable.FilePath.IsEmpty() && FPaths::FileExists(Settings->FFmpegExecutable.FilePath))
        {
            return Settings->FFmpegExecutable.FilePath;
        }

        const FString AutoDiscoveredPath = FindFFmpegExecutablePath();
        if (bPersistIfFound && !AutoDiscoveredPath.IsEmpty())
        {
            if (UAIMediaEditorSettings* MutableSettings = GetMutableDefault<UAIMediaEditorSettings>())
            {
                MutableSettings->FFmpegExecutable.FilePath = AutoDiscoveredPath;
                MutableSettings->SaveConfig();
            }
        }

        return AutoDiscoveredPath;
    }

    bool TryParseFractionalValue(const FString& TextValue, double& OutValue)
    {
        FString Left;
        FString Right;
        if (TextValue.Split(TEXT("/"), &Left, &Right))
        {
            double Numerator = 0.0;
            double Denominator = 0.0;
            if (LexTryParseString(Numerator, *Left.TrimStartAndEnd()) &&
                LexTryParseString(Denominator, *Right.TrimStartAndEnd()) &&
                !FMath::IsNearlyZero(Denominator))
            {
                OutValue = Numerator / Denominator;
                return true;
            }
        }

        return LexTryParseString(OutValue, *TextValue.TrimStartAndEnd());
    }

    bool TryGetMetadataDouble(const TMap<FString, FString>& Metadata, const FString& Key, double& OutValue)
    {
        const FString* FoundValue = Metadata.Find(Key);
        return FoundValue && TryParseFractionalValue(*FoundValue, OutValue);
    }

    FString FormatMetadataDouble(double Value)
    {
        FString Result = FString::SanitizeFloat(Value, 4);
        while (Result.Contains(TEXT(".")) && Result.EndsWith(TEXT("0")))
        {
            Result = Result.LeftChop(1);
        }
        if (Result.EndsWith(TEXT(".")))
        {
            Result = Result.LeftChop(1);
        }
        return Result;
    }

    double QueryVideoDurationSeconds(const FString& FFmpegExecutable, const FString& VideoPath)
    {
        const FString FFprobeExecutable = FPaths::GetPath(FFmpegExecutable) / TEXT("ffprobe.exe");
        if (!FPaths::FileExists(FFprobeExecutable))
        {
            return 0.0;
        }

        FString StdOut;
        FString StdErr;
        const FString Args = FString::Printf(TEXT("-v error -show_entries format=duration -of default=noprint_wrappers=1:nokey=1 %s"), *EscapeProcessArg(VideoPath));
        int32 ReturnCode = INDEX_NONE;
        FPlatformProcess::ExecProcess(*FFprobeExecutable, *Args, &ReturnCode, &StdOut, &StdErr);
        if (ReturnCode != 0)
        {
            return 0.0;
        }

        double DurationSeconds = 0.0;
        LexTryParseString(DurationSeconds, *StdOut.TrimStartAndEnd());
        return DurationSeconds;
    }

    double QueryVideoFrameRate(const FString& FFmpegExecutable, const FString& VideoPath)
    {
        const FString FFprobeExecutable = FPaths::GetPath(FFmpegExecutable) / TEXT("ffprobe.exe");
        if (!FPaths::FileExists(FFprobeExecutable))
        {
            return 0.0;
        }

        FString StdOut;
        FString StdErr;
        const FString Args = FString::Printf(TEXT("-v error -select_streams v:0 -show_entries stream=avg_frame_rate -of default=noprint_wrappers=1:nokey=1 %s"), *EscapeProcessArg(VideoPath));
        int32 ReturnCode = INDEX_NONE;
        FPlatformProcess::ExecProcess(*FFprobeExecutable, *Args, &ReturnCode, &StdOut, &StdErr);
        if (ReturnCode != 0)
        {
            return 0.0;
        }

        double FrameRate = 0.0;
        return TryParseFractionalValue(StdOut, FrameRate) ? FrameRate : 0.0;
    }

    double ResolveExecutionFrameRate(const UAIMediaMediaIONode* Node, const FAIMediaExecutionValue& InputValue)
    {
        double FrameRate = 0.0;
        if (TryGetMetadataDouble(InputValue.Metadata, TEXT("frame_rate"), FrameRate) && FrameRate > 0.0)
        {
            return FrameRate;
        }

        return static_cast<double>(FMath::Max(1, Node->VideoEncodeSettings.FrameRate));
    }

    double QueryRenderSequenceFrameRate(const UAIMediaRenderNodeBase* Node)
    {
        if (!Node)
        {
            return 0.0;
        }

        if (ULevelSequence* Sequence = Node->RenderSettings.TargetSequence.LoadSynchronous())
        {
            if (UMovieScene* MovieScene = Sequence->GetMovieScene())
            {
                const FFrameRate DisplayRate = MovieScene->GetDisplayRate();
                if (DisplayRate.Numerator > 0 && DisplayRate.Denominator > 0)
                {
                    return DisplayRate.AsDecimal();
                }
            }
        }

        return 0.0;
    }

    float ParseFFmpegProgressPercent(const FString& ProgressFilePath, float ExpectedTotalWork)
    {
        if (ProgressFilePath.IsEmpty() || !FPaths::FileExists(ProgressFilePath))
        {
            return 0.f;
        }

        FString ProgressText;
        if (!FFileHelper::LoadFileToString(ProgressText, *ProgressFilePath))
        {
            return 0.f;
        }

        TArray<FString> Lines;
        ProgressText.ParseIntoArrayLines(Lines);

        float Progress = 0.f;
        for (const FString& Line : Lines)
        {
            FString Left;
            FString Right;
            if (!Line.Split(TEXT("="), &Left, &Right))
            {
                continue;
            }

            if (Left == TEXT("frame") && ExpectedTotalWork > 0.f)
            {
                int32 FrameValue = 0;
                if (LexTryParseString(FrameValue, *Right))
                {
                    Progress = FMath::Max(Progress, FMath::Clamp((static_cast<float>(FrameValue) / ExpectedTotalWork) * 100.f, 0.f, 99.f));
                }
            }
            else if (Left == TEXT("out_time_ms") && ExpectedTotalWork > 0.f)
            {
                int64 TimeValue = 0;
                if (LexTryParseString(TimeValue, *Right))
                {
                    Progress = FMath::Max(Progress, FMath::Clamp(static_cast<float>(((static_cast<double>(TimeValue) / 1000000.0) / ExpectedTotalWork) * 100.0), 0.f, 99.f));
                }
            }
            else if (Left == TEXT("progress") && Right == TEXT("end"))
            {
                Progress = 100.f;
            }
        }

        return Progress;
    }

    void ConfigureOutputFormat(UMoviePipelinePrimaryConfig* Config, EAIMediaImageFormat ImageFormat)
    {
        if (!Config)
        {
            return;
        }

        UClass* EXROutputClass = LoadClass<UMoviePipelineSetting>(nullptr, TEXT("/Script/MovieRenderPipelineRenderPasses.MoviePipelineImageSequenceOutput_EXR"));
        const TArray<TSubclassOf<UMoviePipelineSetting>> OutputClasses = {
            UMoviePipelineImageSequenceOutput_PNG::StaticClass(),
            UMoviePipelineImageSequenceOutput_JPG::StaticClass(),
            EXROutputClass
        };

        for (const TSubclassOf<UMoviePipelineSetting>& OutputClass : OutputClasses)
        {
            if (UMoviePipelineSetting* Setting = Config->FindSettingByClass(OutputClass, true, true))
            {
                Config->RemoveSetting(Setting);
            }
        }

        switch (ImageFormat)
        {
        case EAIMediaImageFormat::JPG:
            Config->FindOrAddSettingByClass(UMoviePipelineImageSequenceOutput_JPG::StaticClass(), true, true);
            break;
        case EAIMediaImageFormat::EXR:
            if (EXROutputClass)
            {
                Config->FindOrAddSettingByClass(EXROutputClass, true, true);
            }
            else
            {
                Config->FindOrAddSettingByClass(UMoviePipelineImageSequenceOutput_PNG::StaticClass(), true, true);
            }
            break;
        case EAIMediaImageFormat::PNG:
        default:
            Config->FindOrAddSettingByClass(UMoviePipelineImageSequenceOutput_PNG::StaticClass(), true, true);
            break;
        }
    }

    UMoviePipelinePrimaryConfig* CreateDefaultRenderConfig(UObject* Outer, const FAIMediaRenderNodeSettings& RenderSettings, const FString& OutputDirectory)
    {
        UMoviePipelinePrimaryConfig* Config = NewObject<UMoviePipelinePrimaryConfig>(Outer, NAME_None, RF_Transient);
        if (!Config)
        {
            return nullptr;
        }

        UMoviePipelineOutputSetting* OutputSetting = Cast<UMoviePipelineOutputSetting>(Config->FindOrAddSettingByClass(UMoviePipelineOutputSetting::StaticClass(), true, true));
        if (OutputSetting)
        {
            OutputSetting->OutputDirectory.Path = OutputDirectory;
            OutputSetting->FileNameFormat = RenderSettings.FileNameFormat;
            OutputSetting->OutputResolution = RenderSettings.bOverrideResolution ? RenderSettings.OutputResolution : FIntPoint(1920, 1080);
            OutputSetting->bUseCustomPlaybackRange = RenderSettings.bOverrideFrameRange;
            if (RenderSettings.bOverrideFrameRange)
            {
                OutputSetting->CustomStartFrame = RenderSettings.CustomStartFrame;
                OutputSetting->CustomEndFrame = RenderSettings.CustomEndFrame;
            }
        }

        Config->FindOrAddSettingByClass(UMoviePipelineDeferredPassBase::StaticClass(), true, false);
        ConfigureOutputFormat(Config, RenderSettings.OutputFormat);
        return Config;
    }

    TSharedPtr<FJsonObject> ParseJsonObject(const FString& JsonString)
    {
        TSharedPtr<FJsonObject> JsonObject;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);
        FJsonSerializer::Deserialize(Reader, JsonObject);
        return JsonObject;
    }

    TSharedPtr<FJsonValue> MakeJsonValueFromString(const FString& StringValue)
    {
        if (StringValue.Equals(TEXT("true"), ESearchCase::IgnoreCase))
        {
            return MakeShared<FJsonValueBoolean>(true);
        }
        if (StringValue.Equals(TEXT("false"), ESearchCase::IgnoreCase))
        {
            return MakeShared<FJsonValueBoolean>(false);
        }

        double NumericValue = 0.0;
        if (LexTryParseString(NumericValue, *StringValue))
        {
            return MakeShared<FJsonValueNumber>(NumericValue);
        }

        return MakeShared<FJsonValueString>(StringValue);
    }

    void ApplyJsonOverride(TSharedPtr<FJsonObject> JsonObject, const FString& Path, const FString& Value)
    {
        if (!JsonObject.IsValid())
        {
            return;
        }

        TArray<FString> Segments;
        Path.ParseIntoArray(Segments, TEXT("."), true);
        if (Segments.IsEmpty())
        {
            return;
        }

        TSharedPtr<FJsonObject> Current = JsonObject;
        for (int32 Index = 0; Index < Segments.Num() - 1; ++Index)
        {
            const FString& Segment = Segments[Index];
            if (!Current->HasTypedField<EJson::Object>(Segment))
            {
                Current->SetObjectField(Segment, MakeShared<FJsonObject>());
            }

            Current = Current->GetObjectField(Segment);
        }

        Current->SetField(Segments.Last(), MakeJsonValueFromString(Value));
    }
}

void UAIMediaEditorSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UAIMediaEditorSubsystem::Tick));
}

void UAIMediaEditorSubsystem::Deinitialize()
{
    FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
    WorkflowRuns.Reset();
    ActiveExecutions.Reset();
    PendingPreviewRefreshes.Reset();
    Jobs.Reset();
}

void UAIMediaEditorSubsystem::ExecuteWorkflow(UAIMediaWorkflowAsset* WorkflowAsset)
{
    if (!WorkflowAsset || !WorkflowAsset->Graph)
    {
        return;
    }

    ResetWorkflowNodes(WorkflowAsset);

    FAIMediaWorkflowRun Run;
    Run.RunId = FGuid::NewGuid();
    Run.WorkflowAsset = WorkflowAsset;

    BuildSubgraphForNode(WorkflowAsset, nullptr, Run, true);
    Run.ExplicitExecutionNodeIds = Run.PendingNodeIds;

    WorkflowRuns.Add(MoveTemp(Run));
    StartReadyNodes();
}

void UAIMediaEditorSubsystem::ExecuteNode(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* TargetNode)
{
    if (!WorkflowAsset || !WorkflowAsset->Graph || !TargetNode)
    {
        return;
    }

    ResetWorkflowNodes(WorkflowAsset);

    FAIMediaWorkflowRun Run;
    Run.RunId = FGuid::NewGuid();
    Run.WorkflowAsset = WorkflowAsset;
    BuildSubgraphForNode(WorkflowAsset, TargetNode, Run, true);
    if (Run.Nodes.IsEmpty())
    {
        return;
    }

    Run.ExplicitExecutionNodeIds = Run.PendingNodeIds;

    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ExecuteNode] Target=%s Class=%s Nodes=%d"),
        *GetNodeDisplayName(TargetNode), *TargetNode->GetClass()->GetName(), Run.Nodes.Num());

    WorkflowRuns.Add(MoveTemp(Run));
    StartReadyNodes();
}

void UAIMediaEditorSubsystem::ExecuteNodeOnly(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* TargetNode)
{
    if (!WorkflowAsset || !WorkflowAsset->Graph || !TargetNode)
    {
        return;
    }

    FAIMediaWorkflowRun Run;
    Run.RunId = FGuid::NewGuid();
    Run.WorkflowAsset = WorkflowAsset;
    BuildSubgraphForNode(WorkflowAsset, TargetNode, Run, false);
    if (Run.Nodes.IsEmpty())
    {
        return;
    }

    Run.ExplicitExecutionNodeIds = Run.PendingNodeIds;
    ResetWorkflowNodes(WorkflowAsset, &Run.ExplicitExecutionNodeIds);

    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ExecuteNodeOnly] Target=%s Class=%s Nodes=%d"),
        *GetNodeDisplayName(TargetNode), *TargetNode->GetClass()->GetName(), Run.Nodes.Num());

    WorkflowRuns.Add(MoveTemp(Run));
    StartReadyNodes();
}

void UAIMediaEditorSubsystem::CancelNodeJob(const FGuid& JobId)
{
    if (FAIMediaActiveExecution* ActiveExecution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Item)
    {
        return Item.JobId == JobId;
    }))
    {
        if (ActiveExecution->Executor)
        {
            ActiveExecution->Executor->CancelAllJobs();
        }
        if (ActiveExecution->HttpRequest.IsValid())
        {
            ActiveExecution->HttpRequest->CancelRequest();
        }
        if (ActiveExecution->ProcessHandle.IsValid())
        {
            FPlatformProcess::TerminateProc(ActiveExecution->ProcessHandle, true);
        }
        ActiveExecution->bCompleted = true;
        ActiveExecution->bSucceeded = false;
        ActiveExecution->ErrorMessage = TEXT("Cancelled");
        UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Cancelled, 0.f, TEXT("Cancelled"), TEXT("Cancelled"));
    }
}

TArray<FAIMediaJob> UAIMediaEditorSubsystem::GetJobsForWorkflow(const FString& WorkflowPath) const
{
    TArray<FAIMediaJob> Result;
    for (const FAIMediaJob& Job : Jobs)
    {
        if (Job.WorkflowPath == WorkflowPath)
        {
            Result.Add(Job);
        }
    }
    return Result;
}

TArray<FAIMediaJob> UAIMediaEditorSubsystem::GetJobsForWorkflowAsset(UAIMediaWorkflowAsset* WorkflowAsset) const
{
    return WorkflowAsset ? GetJobsForWorkflow(WorkflowAsset->GetPathName()) : TArray<FAIMediaJob>{};
}

void UAIMediaEditorSubsystem::RequestPreviewFileRelease(const FString& FilePath)
{
    if (!FilePath.IsEmpty())
    {
        PreviewFileReleaseRequested.Broadcast(FilePath);
    }
}

void UAIMediaEditorSubsystem::RequestPreviewFileResume(const FString& FilePath)
{
    if (!FilePath.IsEmpty())
    {
        PreviewFileResumeRequested.Broadcast(FilePath);
    }
}

bool UAIMediaEditorSubsystem::IsWorkflowRunning(UAIMediaWorkflowAsset* WorkflowAsset) const
{
    if (!WorkflowAsset)
    {
        return false;
    }

    const FString WorkflowPath = WorkflowAsset->GetPathName();
    for (const FAIMediaJob& Job : Jobs)
    {
        if (Job.WorkflowPath == WorkflowPath &&
            (Job.Status == EAIMediaNodeExecutionStatus::Queued || Job.Status == EAIMediaNodeExecutionStatus::Running))
        {
            return true;
        }
    }

    return false;
}

bool UAIMediaEditorSubsystem::Tick(float DeltaTime)
{
    StartReadyNodes();
    UpdateActiveExecutions(DeltaTime);
    ProcessPendingPreviewRefreshes();
    return true;
}

void UAIMediaEditorSubsystem::QueuePreviewNodeRefresh(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* PreviewNode, const FString& SourceOutputPath)
{
    if (!WorkflowAsset || !PreviewNode || SourceOutputPath.IsEmpty())
    {
        return;
    }

    if (FAIMediaPendingPreviewRefresh* ExistingPending = PendingPreviewRefreshes.FindByPredicate([WorkflowAsset, PreviewNode](const FAIMediaPendingPreviewRefresh& Pending)
    {
        return Pending.WorkflowAsset.Get() == WorkflowAsset && Pending.PreviewNode.Get() == PreviewNode;
    }))
    {
        ExistingPending->SourceOutputPath = SourceOutputPath;
        ExistingPending->NextAttemptSeconds = FPlatformTime::Seconds() + 0.1;
        ExistingPending->RemainingAttempts = FMath::Max(ExistingPending->RemainingAttempts, 8);
        return;
    }

    FAIMediaPendingPreviewRefresh& Pending = PendingPreviewRefreshes.AddDefaulted_GetRef();
    Pending.WorkflowAsset = WorkflowAsset;
    Pending.PreviewNode = PreviewNode;
    Pending.SourceOutputPath = SourceOutputPath;
    Pending.NextAttemptSeconds = FPlatformTime::Seconds() + 0.05;
    Pending.RemainingAttempts = 8;
    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][QueuePreviewNodeRefresh] Node=%s SourceOutput=%s"),
        *GetNodeDisplayName(PreviewNode), *SourceOutputPath);
}

void UAIMediaEditorSubsystem::ProcessPendingPreviewRefreshes()
{
    if (PendingPreviewRefreshes.IsEmpty())
    {
        return;
    }

    const double NowSeconds = FPlatformTime::Seconds();
    for (int32 Index = PendingPreviewRefreshes.Num() - 1; Index >= 0; --Index)
    {
        FAIMediaPendingPreviewRefresh& Pending = PendingPreviewRefreshes[Index];
        if (NowSeconds < Pending.NextAttemptSeconds)
        {
            continue;
        }

        UAIMediaWorkflowAsset* WorkflowAsset = Pending.WorkflowAsset.Get();
        UAIMediaGraphNode* PreviewNode = Pending.PreviewNode.Get();
        if (!WorkflowAsset || !PreviewNode)
        {
            PendingPreviewRefreshes.RemoveAtSwap(Index);
            continue;
        }

        if (!DoesRefreshSourceExist(Pending.SourceOutputPath))
        {
            UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ProcessPendingPreviewRefreshes] Waiting source=%s attempts=%d"),
                *Pending.SourceOutputPath, Pending.RemainingAttempts);
            --Pending.RemainingAttempts;
            if (Pending.RemainingAttempts <= 0)
            {
                PendingPreviewRefreshes.RemoveAtSwap(Index);
            }
            else
            {
                Pending.NextAttemptSeconds = NowSeconds + 0.25;
            }
            continue;
        }

        UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ProcessPendingPreviewRefreshes] Refreshing node=%s source=%s"),
            *GetNodeDisplayName(PreviewNode), *Pending.SourceOutputPath);
        ExecuteNodeOnly(WorkflowAsset, PreviewNode);
        if (IsRealtimeNodeDisplayReady(WorkflowAsset, PreviewNode))
        {
            UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ProcessPendingPreviewRefreshes] Ready node=%s kind=%s path=%s"),
                *GetNodeDisplayName(PreviewNode),
                *DescribePreviewKind(PreviewNode->ProgressInfo.PreviewKind),
                *PreviewNode->ProgressInfo.PreviewFilePath);
            PendingPreviewRefreshes.RemoveAtSwap(Index);
            continue;
        }

        --Pending.RemainingAttempts;
        if (Pending.RemainingAttempts <= 0)
        {
            PendingPreviewRefreshes.RemoveAtSwap(Index);
        }
        else
        {
            Pending.NextAttemptSeconds = NowSeconds + 0.25;
        }
    }
}

void UAIMediaEditorSubsystem::FlushDeferredRealtimeExecutions()
{
    if (DeferredRealtimeExecutions.IsEmpty())
    {
        return;
    }

    TArray<FAIMediaDeferredRealtimeExecution> PendingExecutions = MoveTemp(DeferredRealtimeExecutions);
    DeferredRealtimeExecutions.Reset();

    for (const FAIMediaDeferredRealtimeExecution& PendingExecution : PendingExecutions)
    {
        UAIMediaWorkflowAsset* WorkflowAsset = PendingExecution.WorkflowAsset.Get();
        UAIMediaGraphNode* Node = PendingExecution.Node.Get();
        if (!WorkflowAsset || !Node)
        {
            continue;
        }

        ExecuteNodeOnly(WorkflowAsset, Node);
        if (!IsRealtimeNodeDisplayReady(WorkflowAsset, Node) && !PendingExecution.SourceOutputPath.IsEmpty())
        {
            QueuePreviewNodeRefresh(WorkflowAsset, Node, PendingExecution.SourceOutputPath);
        }
    }
}

void UAIMediaEditorSubsystem::ResetWorkflowNodes(UAIMediaWorkflowAsset* WorkflowAsset, const TSet<FGuid>* NodeFilter) const
{
    for (UEdGraphNode* GraphNode : WorkflowAsset->Graph->Nodes)
    {
        if (UAIMediaGraphNode* Node = Cast<UAIMediaGraphNode>(GraphNode))
        {
            if (NodeFilter && !NodeFilter->Contains(Node->NodeGuid))
            {
                continue;
            }
            Node->ResetExecutionState();
        }
    }
}

void UAIMediaEditorSubsystem::BuildSubgraphForNode(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* TargetNode, FAIMediaWorkflowRun& OutRun, bool bIncludeUpstreamDependencies) const
{
    if (!WorkflowAsset || !WorkflowAsset->Graph)
    {
        return;
    }

    TSet<FGuid> IncludedNodeIds;
    TArray<UAIMediaGraphNode*> Stack;

    if (TargetNode)
    {
        Stack.Add(TargetNode);
    }
    else
    {
        for (UEdGraphNode* GraphNode : WorkflowAsset->Graph->Nodes)
        {
            if (UAIMediaGraphNode* Node = Cast<UAIMediaGraphNode>(GraphNode))
            {
                Stack.Add(Node);
            }
        }
    }

    while (!Stack.IsEmpty())
    {
        UAIMediaGraphNode* Node = Stack.Pop();
        if (!Node || IncludedNodeIds.Contains(Node->NodeGuid))
        {
            continue;
        }

        IncludedNodeIds.Add(Node->NodeGuid);

        if (!bIncludeUpstreamDependencies && TargetNode)
        {
            continue;
        }

        for (UEdGraphPin* Pin : Node->Pins)
        {
            if (!Pin || Pin->Direction != EGPD_Input)
            {
                continue;
            }

            for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
            {
                if (LinkedPin && LinkedPin->GetOwningNode())
                {
                    if (UAIMediaGraphNode* UpstreamNode = Cast<UAIMediaGraphNode>(LinkedPin->GetOwningNode()))
                    {
                        Stack.Add(UpstreamNode);
                    }
                }
            }
        }
    }

    for (UEdGraphNode* GraphNode : WorkflowAsset->Graph->Nodes)
    {
        if (UAIMediaGraphNode* Node = Cast<UAIMediaGraphNode>(GraphNode))
        {
            if (IncludedNodeIds.Contains(Node->NodeGuid))
            {
                OutRun.Nodes.Add(Node);
                OutRun.PendingNodeIds.Add(Node->NodeGuid);
            }
        }
    }
}

void UAIMediaEditorSubsystem::StartReadyNodes()
{
    TGuardValue<bool> GuardStartingReadyNodes(bIsStartingReadyNodes, true);
    for (int32 RunIndex = 0; RunIndex < WorkflowRuns.Num(); ++RunIndex)
    {
        FAIMediaWorkflowRun& Run = WorkflowRuns[RunIndex];
        if (Run.bFinished || !Run.WorkflowAsset.IsValid())
        {
            continue;
        }

        TArray<FGuid> ReadyNodes;
        for (const TWeakObjectPtr<UAIMediaGraphNode>& WeakNode : Run.Nodes)
        {
            UAIMediaGraphNode* Node = WeakNode.Get();
            if (!Node || !Run.PendingNodeIds.Contains(Node->NodeGuid))
            {
                continue;
            }

            bool bHasFailedDependency = false;
            for (UEdGraphPin* Pin : Node->Pins)
            {
                if (!Pin || Pin->Direction != EGPD_Input)
                {
                    continue;
                }

                for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
                {
                    if (LinkedPin && LinkedPin->GetOwningNode())
                    {
                        const FGuid SourceId = LinkedPin->GetOwningNode()->NodeGuid;
                        if (Run.FailedNodeIds.Contains(SourceId))
                        {
                            bHasFailedDependency = true;
                        }
                    }
                }
            }

            if (bHasFailedDependency)
            {
                Run.PendingNodeIds.Remove(Node->NodeGuid);
                Run.FailedNodeIds.Add(Node->NodeGuid);
                const FGuid JobId = FGuid::NewGuid();
                FAIMediaJob FailedJob;
                FailedJob.JobId = JobId;
                FailedJob.RunId = Run.RunId;
                FailedJob.NodeId = Node->NodeGuid;
                FailedJob.WorkflowPath = Run.WorkflowAsset->GetPathName();
                FailedJob.WorkflowName = Run.WorkflowAsset->GetName();
                FailedJob.NodeTitle = GetNodeDisplayName(Node);
                FailedJob.Status = EAIMediaNodeExecutionStatus::Failed;
                FailedJob.ErrorMessage = TEXT("Upstream dependency failed.");
                FailedJob.StartedAt = FDateTime::UtcNow();
                FailedJob.UpdatedAt = FailedJob.StartedAt;
                Jobs.Add(FailedJob);
                Node->ApplyProgress({EAIMediaNodeExecutionStatus::Failed, 0.f, TEXT("Dependency Failed"), TEXT("Dependency Failed"), FailedJob.ErrorMessage, FailedJob.StartedAt, FailedJob.UpdatedAt});
                PersistJobSnapshot(FailedJob);
                JobsChanged.Broadcast();
                continue;
            }

            if (AreNodeDependenciesSatisfied(Run, Node))
            {
                ReadyNodes.Add(Node->NodeGuid);
            }
        }

        for (const FGuid& ReadyNodeId : ReadyNodes)
        {
            if (!Run.PendingNodeIds.Contains(ReadyNodeId))
            {
                continue;
            }

            UAIMediaGraphNode* ReadyNode = nullptr;
            for (const TWeakObjectPtr<UAIMediaGraphNode>& WeakNode : Run.Nodes)
            {
                if (WeakNode.IsValid() && WeakNode->NodeGuid == ReadyNodeId)
                {
                    ReadyNode = WeakNode.Get();
                    break;
                }
            }

            if (!ReadyNode)
            {
                continue;
            }

            Run.PendingNodeIds.Remove(ReadyNodeId);
            Run.RunningNodeIds.Add(ReadyNodeId);
            const FAIMediaExecutionValue InputValue = GatherInputValue(Run, ReadyNode);
            StartNodeExecution(Run, ReadyNode, InputValue);
        }

        if (ReadyNodes.IsEmpty() && Run.RunningNodeIds.IsEmpty() && !Run.PendingNodeIds.IsEmpty())
        {
            TArray<FGuid> StalledNodes = Run.PendingNodeIds.Array();
            for (const FGuid& NodeId : StalledNodes)
            {
                UAIMediaGraphNode* StalledNode = nullptr;
                for (const TWeakObjectPtr<UAIMediaGraphNode>& WeakNode : Run.Nodes)
                {
                    if (WeakNode.IsValid() && WeakNode->NodeGuid == NodeId)
                    {
                        StalledNode = WeakNode.Get();
                        break;
                    }
                }

                if (!StalledNode)
                {
                    continue;
                }

                Run.PendingNodeIds.Remove(NodeId);
                Run.FailedNodeIds.Add(NodeId);

                const FGuid JobId = FGuid::NewGuid();
                const FDateTime Now = FDateTime::UtcNow();
                FAIMediaJob FailedJob;
                FailedJob.JobId = JobId;
                FailedJob.RunId = Run.RunId;
                FailedJob.NodeId = StalledNode->NodeGuid;
                FailedJob.WorkflowPath = Run.WorkflowAsset->GetPathName();
                FailedJob.WorkflowName = Run.WorkflowAsset->GetName();
                FailedJob.NodeTitle = GetNodeDisplayName(StalledNode);
                FailedJob.Status = EAIMediaNodeExecutionStatus::Failed;
                FailedJob.ErrorMessage = TEXT("Node could not be scheduled. Check for graph cycles or unsatisfied dependencies.");
                FailedJob.StartedAt = Now;
                FailedJob.UpdatedAt = Now;
                Jobs.Add(FailedJob);
                StalledNode->ApplyProgress({EAIMediaNodeExecutionStatus::Failed, 0.f, TEXT("Scheduling Failed"), TEXT("Scheduling Failed"), FailedJob.ErrorMessage, Now, Now});
                PersistJobSnapshot(FailedJob);
            }

            JobsChanged.Broadcast();
        }

        if (Run.PendingNodeIds.IsEmpty() && Run.RunningNodeIds.IsEmpty())
        {
            FinalizeWorkflowRun(Run.RunId);
        }
    }

    FlushDeferredRealtimeExecutions();
}

bool UAIMediaEditorSubsystem::AreNodeDependenciesSatisfied(const FAIMediaWorkflowRun& Run, UAIMediaGraphNode* Node) const
{
    for (UEdGraphPin* Pin : Node->Pins)
    {
        if (!Pin || Pin->Direction != EGPD_Input)
        {
            continue;
        }

        for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
        {
            if (LinkedPin && LinkedPin->GetOwningNode())
            {
                const FGuid SourceNodeId = LinkedPin->GetOwningNode()->NodeGuid;
                if (!Run.PendingNodeIds.Contains(SourceNodeId) &&
                    !Run.RunningNodeIds.Contains(SourceNodeId) &&
                    !Run.ExplicitExecutionNodeIds.Contains(SourceNodeId))
                {
                    continue;
                }

                if (!Run.CompletedNodeIds.Contains(SourceNodeId))
                {
                    return false;
                }
            }
        }
    }

    return true;
}

FAIMediaExecutionValue UAIMediaEditorSubsystem::GatherInputValue(const FAIMediaWorkflowRun& Run, UAIMediaGraphNode* Node) const
{
    FAIMediaExecutionValue Result;
    Result.DataType = EAIMediaDataType::None;
    TArray<FString> CompareAFiles;
    TArray<FString> CompareBFiles;
    EAIMediaDataType CompareAType = EAIMediaDataType::None;
    EAIMediaDataType CompareBType = EAIMediaDataType::None;
    FString CompareAPreviewPath;
    FString CompareBPreviewPath;
    int32 CompareAPreviewFrameIndex = 0;
    int32 CompareBPreviewFrameIndex = 0;
    EAIMediaPreviewMediaKind CompareAPreviewKind = EAIMediaPreviewMediaKind::None;
    EAIMediaPreviewMediaKind CompareBPreviewKind = EAIMediaPreviewMediaKind::None;

    UAIMediaWorkflowAsset* WorkflowAsset = Run.WorkflowAsset.Get();
    if (!WorkflowAsset || !Node)
    {
        return Result;
    }

    for (UEdGraphPin* Pin : Node->Pins)
    {
        if (!Pin || Pin->Direction != EGPD_Input)
        {
            continue;
        }

        for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
        {
            if (!LinkedPin || !LinkedPin->GetOwningNode())
            {
                continue;
            }

            const UAIMediaGraphNode* SourceNode = Cast<UAIMediaGraphNode>(LinkedPin->GetOwningNode());
            if (!SourceNode)
            {
                continue;
            }

            FAIMediaExecutionValue ResolvedValue;
            FAIMediaNodeProgressInfo ResolvedPreviewInfo;
            const FGuid SourceId = SourceNode->NodeGuid;
            const bool bCanUseTransientRunOutput = !SourceNode->IsRealtimeNode();
            if (bCanUseTransientRunOutput)
            {
                if (const FAIMediaExecutionValue* ExistingOutput = Run.Outputs.Find(SourceId))
                {
                    ResolvedValue = *ExistingOutput;
                    ResolvedPreviewInfo = SourceNode->ProgressInfo;
                    if (ResolvedPreviewInfo.PreviewKind == EAIMediaPreviewMediaKind::None)
                    {
                        if (ResolvedValue.DataType == EAIMediaDataType::FrameSequence)
                        {
                            ResolvedPreviewInfo.PreviewKind = EAIMediaPreviewMediaKind::FrameSequence;
                            ResolvedPreviewInfo.PreviewSequenceFiles = ResolvedValue.FilePaths;
                            if (!ResolvedValue.FilePaths.IsEmpty())
                            {
                                ResolvedPreviewInfo.PreviewFilePath = ResolvedValue.FilePaths[0];
                            }
                        }
                        else if (ResolvedValue.DataType == EAIMediaDataType::Video)
                        {
                            ResolvedPreviewInfo.PreviewKind = EAIMediaPreviewMediaKind::Video;
                            ResolvedPreviewInfo.PreviewFilePath = DescribeFirstPath(ResolvedValue.FilePaths);
                            ResolvedPreviewInfo.PreviewPosterFilePath = ResolvedValue.Metadata.FindRef(TEXT("poster_frame_path"));
                        }
                        else if (ResolvedValue.DataType == EAIMediaDataType::Image)
                        {
                            ResolvedPreviewInfo.PreviewKind = EAIMediaPreviewMediaKind::Image;
                            ResolvedPreviewInfo.PreviewFilePath = DescribeFirstPath(ResolvedValue.FilePaths);
                        }
                    }
                }
            }

            if (!ResolvedValue.HasPayload())
            {
                TSet<FGuid> VisitedNodeIds;
                if (!ResolveNodeOutputValue(WorkflowAsset, SourceNode, LinkedPin->PinName, ResolvedValue, ResolvedPreviewInfo, VisitedNodeIds))
                {
                    continue;
                }
            }

            MergeExecutionValues(Result, ResolvedValue);
            if (!ResolvedPreviewInfo.PreviewPosterFilePath.IsEmpty() && !Result.Metadata.Contains(TEXT("poster_frame_path")))
            {
                Result.Metadata.Add(TEXT("poster_frame_path"), ResolvedPreviewInfo.PreviewPosterFilePath);
            }

            if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
            {
                if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
                {
                    if (Pin->PinName == TEXT("A"))
                    {
                        AppendUniqueFiles(CompareAFiles, ResolvedValue.FilePaths);
                        CompareAPreviewPath = !ResolvedPreviewInfo.PreviewFilePath.IsEmpty()
                            ? ResolvedPreviewInfo.PreviewFilePath
                            : DescribeFirstPath(ResolvedValue.FilePaths);
                        CompareAPreviewFrameIndex = ResolvedPreviewInfo.PreviewFrameIndex;
                        CompareAPreviewKind = ResolvedPreviewInfo.PreviewKind;
                        if (CompareAType == EAIMediaDataType::None)
                        {
                            CompareAType = ResolvedValue.DataType;
                        }
                    }
                    else if (Pin->PinName == TEXT("B"))
                    {
                        AppendUniqueFiles(CompareBFiles, ResolvedValue.FilePaths);
                        CompareBPreviewPath = !ResolvedPreviewInfo.PreviewFilePath.IsEmpty()
                            ? ResolvedPreviewInfo.PreviewFilePath
                            : DescribeFirstPath(ResolvedValue.FilePaths);
                        CompareBPreviewFrameIndex = ResolvedPreviewInfo.PreviewFrameIndex;
                        CompareBPreviewKind = ResolvedPreviewInfo.PreviewKind;
                        if (CompareBType == EAIMediaDataType::None)
                        {
                            CompareBType = ResolvedValue.DataType;
                        }
                    }
                }
            }
        }
    }

    if (const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
    {
        if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
        {
            if (!CompareAFiles.IsEmpty())
            {
                Result.Metadata.Add(TEXT("compare_a_path"), !CompareAPreviewPath.IsEmpty() ? CompareAPreviewPath : CompareAFiles[0]);
                Result.Metadata.Add(TEXT("compare_a_type"), LexToString(static_cast<uint8>(CompareAType)));
                Result.Metadata.Add(TEXT("compare_a_files"), SerializePathArray(CompareAFiles));
                Result.Metadata.Add(TEXT("compare_a_frame_index"), LexToString(CompareAPreviewFrameIndex));
                Result.Metadata.Add(TEXT("compare_a_preview_kind"), LexToString(static_cast<uint8>(CompareAPreviewKind)));
            }
            if (!CompareBFiles.IsEmpty())
            {
                Result.Metadata.Add(TEXT("compare_b_path"), !CompareBPreviewPath.IsEmpty() ? CompareBPreviewPath : CompareBFiles[0]);
                Result.Metadata.Add(TEXT("compare_b_type"), LexToString(static_cast<uint8>(CompareBType)));
                Result.Metadata.Add(TEXT("compare_b_files"), SerializePathArray(CompareBFiles));
                Result.Metadata.Add(TEXT("compare_b_frame_index"), LexToString(CompareBPreviewFrameIndex));
                Result.Metadata.Add(TEXT("compare_b_preview_kind"), LexToString(static_cast<uint8>(CompareBPreviewKind)));
                Result.Metadata.Add(TEXT("compare_b_sequence_files"), SerializePathArray(CompareBFiles));
            }
            if (CompareAFiles.Num() > 1)
            {
                Result.Metadata.Add(TEXT("compare_a_sequence_count"), LexToString(CompareAFiles.Num()));
            }
            if (CompareBFiles.Num() > 1)
            {
                Result.Metadata.Add(TEXT("compare_b_sequence_count"), LexToString(CompareBFiles.Num()));
            }
        }
    }

    return Result;
}

bool UAIMediaEditorSubsystem::ResolveInputPinValue(const UAIMediaWorkflowAsset* WorkflowAsset, const UEdGraphPin* InputPin, FAIMediaExecutionValue& OutValue, FAIMediaNodeProgressInfo& OutPreviewInfo, TSet<FGuid>& VisitedNodeIds) const
{
    if (!WorkflowAsset || !InputPin)
    {
        return false;
    }

    for (const UEdGraphPin* LinkedPin : InputPin->LinkedTo)
    {
        const UAIMediaGraphNode* SourceNode = LinkedPin ? Cast<UAIMediaGraphNode>(LinkedPin->GetOwningNode()) : nullptr;
        if (!SourceNode)
        {
            continue;
        }

        if (ResolveNodeOutputValue(WorkflowAsset, SourceNode, LinkedPin->PinName, OutValue, OutPreviewInfo, VisitedNodeIds))
        {
            return true;
        }
    }

    return false;
}

bool UAIMediaEditorSubsystem::ResolveNodeOutputValue(const UAIMediaWorkflowAsset* WorkflowAsset, const UAIMediaGraphNode* Node, const FName& OutputPinName, FAIMediaExecutionValue& OutValue, FAIMediaNodeProgressInfo& OutPreviewInfo, TSet<FGuid>& VisitedNodeIds) const
{
    if (!WorkflowAsset || !Node || VisitedNodeIds.Contains(Node->NodeGuid))
    {
        return false;
    }

    VisitedNodeIds.Add(Node->NodeGuid);

    if (!Node->IsRealtimeNode())
    {
        const FAIMediaNodeOutputSnapshot* Snapshot = WorkflowAsset->FindNodeOutputSnapshot(Node->NodeGuid);
        if (!Snapshot || !Snapshot->bOutputReady)
        {
            return false;
        }

        OutValue.DataType = Snapshot->DataType;
        OutValue.FilePaths = Snapshot->ResolvedFiles;
        OutValue.Metadata = Snapshot->Metadata;
        if (OutValue.FilePaths.IsEmpty() && !Snapshot->PrimaryPath.IsEmpty())
        {
            OutValue.FilePaths.Add(Snapshot->PrimaryPath);
        }

        OutPreviewInfo.Status = EAIMediaNodeExecutionStatus::Succeeded;
        OutPreviewInfo.ProgressPercent = 100.f;
        OutPreviewInfo.CurrentStage = TEXT("Completed");
        OutPreviewInfo.StatusText = TEXT("Completed");
        OutPreviewInfo.UpdatedAt = Snapshot->UpdatedAt;
        OutPreviewInfo.OutputPath = Snapshot->PrimaryPath;
        OutPreviewInfo.PreviewKind = Snapshot->PreviewKind;
        OutPreviewInfo.PreviewSequenceFiles = Snapshot->ResolvedFiles;
        OutPreviewInfo.PreviewPosterFilePath = Snapshot->PosterPath;

        int32 SelectedFrameIndex = 0;
        if (const FAIMediaNodeViewState* ViewState = WorkflowAsset->FindNodeViewState(Node->NodeGuid))
        {
            SelectedFrameIndex = ViewState->SelectedFrameIndex;
        }

        if (Snapshot->PreviewKind == EAIMediaPreviewMediaKind::FrameSequence && !Snapshot->ResolvedFiles.IsEmpty())
        {
            const int32 ClampedIndex = FMath::Clamp(SelectedFrameIndex, 0, Snapshot->ResolvedFiles.Num() - 1);
            OutPreviewInfo.PreviewFrameIndex = ClampedIndex;
            OutPreviewInfo.PreviewFilePath = Snapshot->ResolvedFiles[ClampedIndex];
        }
        else
        {
            OutPreviewInfo.PreviewFrameIndex = 0;
            OutPreviewInfo.PreviewFilePath = !Snapshot->PreviewPath.IsEmpty()
                ? Snapshot->PreviewPath
                : Snapshot->PrimaryPath;
        }

        return OutValue.HasPayload();
    }

    const UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node);
    const UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node);

    auto ResolveNamedInput = [&](const FName& InputPinName) -> bool
    {
        for (const UEdGraphPin* Pin : Node->Pins)
        {
            if (!Pin || Pin->Direction != EGPD_Input || Pin->PinName != InputPinName)
            {
                continue;
            }

            if (!ResolveInputPinValue(WorkflowAsset, Pin, OutValue, OutPreviewInfo, VisitedNodeIds))
            {
                return false;
            }

            if (const FAIMediaNodeViewState* ViewState = WorkflowAsset->FindNodeViewState(Node->NodeGuid))
            {
                if (OutPreviewInfo.PreviewKind == EAIMediaPreviewMediaKind::FrameSequence && !OutPreviewInfo.PreviewSequenceFiles.IsEmpty())
                {
                    const int32 ClampedIndex = FMath::Clamp(ViewState->SelectedFrameIndex, 0, OutPreviewInfo.PreviewSequenceFiles.Num() - 1);
                    OutPreviewInfo.PreviewFrameIndex = ClampedIndex;
                    OutPreviewInfo.PreviewFilePath = OutPreviewInfo.PreviewSequenceFiles[ClampedIndex];
                }
            }

            return true;
        }

        return false;
    };

    if (UtilityNode && UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
    {
        return ResolveNamedInput(OutputPinName == TEXT("B") ? TEXT("B") : TEXT("A"));
    }

    if (UtilityNode && (UtilityNode->Operation == EAIMediaUtilityOperation::Preview || UtilityNode->Operation == EAIMediaUtilityOperation::PathMetadata))
    {
        return ResolveNamedInput(TEXT("Source"));
    }

    if (MediaNode && MediaNode->Operation == EAIMediaMediaIOOperation::PreviewMedia)
    {
        return ResolveNamedInput(TEXT("Source"));
    }

    for (const UEdGraphPin* Pin : Node->Pins)
    {
        if (!Pin || Pin->Direction != EGPD_Input)
        {
            continue;
        }

        if (ResolveInputPinValue(WorkflowAsset, Pin, OutValue, OutPreviewInfo, VisitedNodeIds))
        {
            return true;
        }
    }

    return false;
}

void UAIMediaEditorSubsystem::PersistOfflineOutputSnapshot(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* Node, const FAIMediaExecutionValue& OutputValue, const FString& OutputPath, const FAIMediaJob& Job)
{
    if (!WorkflowAsset || !Node || Node->IsRealtimeNode() || Job.Status != EAIMediaNodeExecutionStatus::Succeeded)
    {
        return;
    }

    const FAIMediaPreviewDescriptor PreviewDescriptor = BuildPreviewDescriptor(OutputValue, OutputPath);
    FAIMediaNodeOutputSnapshot Snapshot;
    if (const FAIMediaNodeOutputSnapshot* ExistingSnapshot = WorkflowAsset->FindNodeOutputSnapshot(Node->NodeGuid))
    {
        Snapshot = *ExistingSnapshot;
    }

    Snapshot.DataType = OutputValue.DataType;
    Snapshot.PrimaryPath = !OutputPath.IsEmpty() ? OutputPath : Job.OutputPath;
    Snapshot.ResolvedFiles = OutputValue.FilePaths;
    if (Snapshot.ResolvedFiles.IsEmpty() && !Snapshot.PrimaryPath.IsEmpty())
    {
        Snapshot.ResolvedFiles.Add(Snapshot.PrimaryPath);
    }
    Snapshot.PreviewKind = PreviewDescriptor.Kind;
    Snapshot.PreviewPath = PreviewDescriptor.PreviewFilePath;
    Snapshot.PosterPath = PreviewDescriptor.PreviewPosterFilePath;
    Snapshot.Metadata = OutputValue.Metadata;
    Snapshot.bOutputReady = true;
    Snapshot.Revision = FMath::Max(0, Snapshot.Revision) + 1;
    Snapshot.UpdatedAt = Job.UpdatedAt;
    Snapshot.ErrorMessage = Job.ErrorMessage;

    WorkflowAsset->SetNodeOutputSnapshot(Node->NodeGuid, Snapshot);

    if (!WorkflowAsset->FindNodeViewState(Node->NodeGuid))
    {
        FAIMediaNodeViewState ViewState;
        ViewState.SelectedFrameIndex = Job.PreviewFrameIndex;
        ViewState.UpdatedAt = Job.UpdatedAt;
        WorkflowAsset->SetNodeViewState(Node->NodeGuid, ViewState);
    }
}

void UAIMediaEditorSubsystem::StartNodeExecution(FAIMediaWorkflowRun& Run, UAIMediaGraphNode* Node, const FAIMediaExecutionValue& InputValue)
{
    if (Node && Node->IsRealtimeNode() && !HasResolvedRealtimePreviewData(Run.WorkflowAsset.Get(), Node))
    {
        UE_LOG(LogTemp, Warning, TEXT("[AIMedia][StartNodeExecution] Skip realtime node without resolved upstream data. Node=%s"),
            *GetNodeDisplayName(Node));
        Run.RunningNodeIds.Remove(Node->NodeGuid);
        return;
    }

    FString ValidationError;
    if (!ValidateNodeForExecution(Node, InputValue, ValidationError))
    {
        const FGuid ValidationJobId = FGuid::NewGuid();
        const FDateTime Now = FDateTime::UtcNow();
        FAIMediaJob FailedJob;
        FailedJob.JobId = ValidationJobId;
        FailedJob.RunId = Run.RunId;
        FailedJob.NodeId = Node->NodeGuid;
        FailedJob.WorkflowPath = Run.WorkflowAsset->GetPathName();
        FailedJob.WorkflowName = Run.WorkflowAsset->GetName();
        FailedJob.NodeTitle = GetNodeDisplayName(Node);
        FailedJob.Status = EAIMediaNodeExecutionStatus::Failed;
        FailedJob.ErrorMessage = ValidationError;
        FailedJob.StartedAt = Now;
        FailedJob.UpdatedAt = Now;
        Jobs.Add(FailedJob);
        Node->ApplyProgress({EAIMediaNodeExecutionStatus::Failed, 0.f, TEXT("Validation Failed"), TEXT("Validation Failed"), ValidationError, Now, Now});
        Run.RunningNodeIds.Remove(Node->NodeGuid);
        Run.FailedNodeIds.Add(Node->NodeGuid);
        PersistJobSnapshot(FailedJob);
        JobsChanged.Broadcast();
        return;
    }

    const FGuid JobId = FGuid::NewGuid();
    const FDateTime Now = FDateTime::UtcNow();

    FAIMediaJob Job;
    Job.RunId = Run.RunId;
    Job.JobId = JobId;
    Job.NodeId = Node->NodeGuid;
    Job.WorkflowPath = Run.WorkflowAsset->GetPathName();
    Job.WorkflowName = Run.WorkflowAsset->GetName();
    Job.NodeTitle = GetNodeDisplayName(Node);
    Job.Status = EAIMediaNodeExecutionStatus::Queued;
    Job.CurrentStage = TEXT("Queued");
    Job.StatusText = TEXT("Queued");
    Job.ErrorMessage = FString();
    Job.ProgressPercent = 0.f;
    Job.StartedAt = Now;
    Job.UpdatedAt = Now;
    Jobs.Add(Job);

    FAIMediaNodeProgressInfo Progress;
    Progress.Status = EAIMediaNodeExecutionStatus::Queued;
    Progress.ProgressPercent = 0.f;
    Progress.CurrentStage = TEXT("Queued");
    Progress.StatusText = TEXT("Queued");
    Progress.ErrorMessage = FString();
    Progress.StartedAt = Now;
    Progress.UpdatedAt = Now;
    Node->ApplyProgress(Progress);
    JobsChanged.Broadcast();

    if (UAIMediaRenderNodeBase* RenderNode = Cast<UAIMediaRenderNodeBase>(Node))
    {
        BeginRenderJob(Run.RunId, JobId, RenderNode, InputValue);
        return;
    }

    if (UAIMediaComfyNode* ComfyNode = Cast<UAIMediaComfyNode>(Node))
    {
        if (ComfyNode->Operation == EAIMediaComfyOperation::SubmitJob)
        {
            BeginComfySubmitJob(Run.RunId, JobId, ComfyNode, InputValue);
            return;
        }
        if (ComfyNode->Operation == EAIMediaComfyOperation::FetchResult)
        {
            BeginComfyFetchJob(Run.RunId, JobId, ComfyNode, InputValue);
            return;
        }
    }

    if (UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node))
    {
        if (MediaNode->Operation == EAIMediaMediaIOOperation::EncodeVideo || MediaNode->Operation == EAIMediaMediaIOOperation::DecodeVideo)
        {
            BeginExternalMediaProcess(Run.RunId, JobId, MediaNode, InputValue);
            return;
        }
    }

    UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Running, 20.f, TEXT("Executing"), TEXT("Processing node"));

    bool bSucceeded = false;
    FString ErrorMessage;
    FString OutputPath;
    const FAIMediaExecutionValue OutputValue = ExecuteImmediateNode(Node, InputValue, bSucceeded, ErrorMessage, OutputPath);

    if (bSucceeded)
    {
        CompleteNodeExecution(JobId, true, OutputValue, FString(), OutputPath);
    }
    else
    {
        FailNodeExecution(JobId, ErrorMessage);
    }
}

bool UAIMediaEditorSubsystem::ValidateNodeForExecution(UAIMediaGraphNode* Node, const FAIMediaExecutionValue& InputValue, FString& OutError) const
{
    if (const UAIMediaRenderNodeBase* RenderNode = Cast<UAIMediaRenderNodeBase>(Node))
    {
        if (RenderNode->RenderSettings.TargetLevel.ToSoftObjectPath().IsNull())
        {
            OutError = TEXT("Render node requires a target Level.");
            return false;
        }
        if (RenderNode->RenderSettings.TargetSequence.ToSoftObjectPath().IsNull())
        {
            OutError = TEXT("Render node requires a Level Sequence.");
            return false;
        }
    }
    else if (const UAIMediaComfyNode* ComfyNode = Cast<UAIMediaComfyNode>(Node))
    {
        if (ComfyNode->Operation == EAIMediaComfyOperation::LoadWorkflow && ComfyNode->WorkflowJsonFile.FilePath.IsEmpty())
        {
            OutError = TEXT("Load Workflow node requires a workflow JSON file.");
            return false;
        }
        if (ComfyNode->Operation == EAIMediaComfyOperation::SubmitJob && InputValue.JsonPayload.IsEmpty())
        {
            OutError = TEXT("Submit Comfy Job node requires a workflow JSON input.");
            return false;
        }
        if (ComfyNode->Operation == EAIMediaComfyOperation::FetchResult && !InputValue.Metadata.Contains(TEXT("prompt_id")))
        {
            OutError = TEXT("Fetch Comfy Result node requires prompt_id metadata from Submit Job.");
            return false;
        }
    }
    else if (const UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node))
    {
        switch (MediaNode->Operation)
        {
        case EAIMediaMediaIOOperation::ImportImage:
        case EAIMediaMediaIOOperation::ImportVideo:
            if (MediaNode->SourceFile.FilePath.IsEmpty())
            {
                OutError = TEXT("Import node requires a source file.");
                return false;
            }
            break;
        case EAIMediaMediaIOOperation::ImportSequence:
            if (MediaNode->SourceDirectory.Path.IsEmpty())
            {
                OutError = TEXT("Import Sequence node requires a source directory.");
                return false;
            }
            break;
        case EAIMediaMediaIOOperation::EncodeVideo:
            if (InputValue.FilePaths.IsEmpty())
            {
                OutError = TEXT("Encode Video node requires input frame sequence files.");
                return false;
            }
            if (ResolveFFmpegExecutablePath() .IsEmpty())
            {
                OutError = TEXT("Encode Video could not find ffmpeg.exe automatically. Please install FFmpeg or set it in project settings.");
                return false;
            }
            break;
        case EAIMediaMediaIOOperation::DecodeVideo:
            if (InputValue.FilePaths.IsEmpty())
            {
                OutError = TEXT("Decode Video node requires an input video file.");
                return false;
            }
            if (ResolveFFmpegExecutablePath().IsEmpty())
            {
                OutError = TEXT("Decode Video could not find ffmpeg.exe automatically. Please install FFmpeg or set it in project settings.");
                return false;
            }
            break;
        default:
            break;
        }
    }

    return true;
}

void UAIMediaEditorSubsystem::UpdateNodeProgress(const FGuid& JobId, EAIMediaNodeExecutionStatus Status, float Progress, const FString& Stage, const FString& StatusText, const FString& ErrorMessage, const FString& OutputPath, const FString& PreviewFilePath, EAIMediaPreviewMediaKind PreviewKind, const TArray<FString>& PreviewSequenceFiles, const FString& PreviewPosterFilePath, bool bReplacePreviewData)
{
    const FDateTime Now = FDateTime::UtcNow();
    FAIMediaJob* Job = Jobs.FindByPredicate([&JobId](const FAIMediaJob& Item)
    {
        return Item.JobId == JobId;
    });

    if (!Job)
    {
        return;
    }

    Job->Status = Status;
    Job->ProgressPercent = Progress;
    Job->CurrentStage = Stage;
    Job->StatusText = StatusText;
    Job->ErrorMessage =
        (Status == EAIMediaNodeExecutionStatus::Failed || Status == EAIMediaNodeExecutionStatus::Cancelled)
            ? ErrorMessage
            : FString();
    if (!OutputPath.IsEmpty())
    {
        Job->OutputPath = OutputPath;
    }
    if (bReplacePreviewData || !PreviewFilePath.IsEmpty())
    {
        Job->PreviewFilePath = PreviewFilePath;
    }
    if (bReplacePreviewData || PreviewKind != EAIMediaPreviewMediaKind::None)
    {
        Job->PreviewKind = PreviewKind;
    }
    if (bReplacePreviewData || !PreviewSequenceFiles.IsEmpty())
    {
        Job->PreviewSequenceFiles = PreviewSequenceFiles;
        Job->PreviewFrameIndex = PreviewSequenceFiles.IsEmpty()
            ? 0
            : FMath::Max(0, PreviewSequenceFiles.IndexOfByKey(Job->PreviewFilePath));
    }
    if (bReplacePreviewData || !PreviewPosterFilePath.IsEmpty())
    {
        Job->PreviewPosterFilePath = PreviewPosterFilePath;
    }
    Job->UpdatedAt = Now;

    for (FAIMediaWorkflowRun& Run : WorkflowRuns)
    {
        if (!Run.WorkflowAsset.IsValid() || Run.WorkflowAsset->GetPathName() != Job->WorkflowPath)
        {
            continue;
        }

        for (const TWeakObjectPtr<UAIMediaGraphNode>& WeakNode : Run.Nodes)
        {
            if (UAIMediaGraphNode* Node = WeakNode.Get())
            {
                if (Node->NodeGuid == Job->NodeId)
                {
                    const bool bUseJobPreviewCache = !(Node->IsRealtimeNode() && Status == EAIMediaNodeExecutionStatus::Succeeded);
                    FAIMediaNodeProgressInfo ProgressInfo;
                    ProgressInfo.Status = Status;
                    ProgressInfo.ProgressPercent = Progress;
                    ProgressInfo.CurrentStage = Stage;
                    ProgressInfo.StatusText = StatusText;
                    ProgressInfo.ErrorMessage =
                        (Status == EAIMediaNodeExecutionStatus::Failed || Status == EAIMediaNodeExecutionStatus::Cancelled)
                            ? ErrorMessage
                            : FString();
                    ProgressInfo.StartedAt = Job->StartedAt;
                    ProgressInfo.UpdatedAt = Job->UpdatedAt;
                    ProgressInfo.OutputPath = Job->OutputPath;
                    if (bUseJobPreviewCache)
                    {
                        ProgressInfo.PreviewFilePath = Job->PreviewFilePath;
                        ProgressInfo.PreviewKind = Job->PreviewKind;
                        ProgressInfo.PreviewSequenceFiles = Job->PreviewSequenceFiles;
                        ProgressInfo.PreviewFrameIndex = Job->PreviewFrameIndex;
                        ProgressInfo.SecondaryPreviewFilePath = Job->SecondaryPreviewFilePath;
                        ProgressInfo.SecondaryPreviewKind = Job->SecondaryPreviewKind;
                        ProgressInfo.SecondaryPreviewSequenceFiles = Job->SecondaryPreviewSequenceFiles;
                        ProgressInfo.SecondaryPreviewFrameIndex = Job->SecondaryPreviewFrameIndex;
                        ProgressInfo.PreviewPosterFilePath = Job->PreviewPosterFilePath;
                    }

                    if (Node->IsRealtimeNode() && Status == EAIMediaNodeExecutionStatus::Succeeded)
                    {
                        FAIMediaNodeProgressInfo ResolvedProgressInfo = ProgressInfo;
                        if (AIMediaPreviewResolver::ApplyResolvedRealtimePreviewToProgress(Run.WorkflowAsset.Get(), Node, ResolvedProgressInfo))
                        {
                            Job->OutputPath = ResolvedProgressInfo.OutputPath;
                            Job->PreviewFilePath = ResolvedProgressInfo.PreviewFilePath;
                            Job->PreviewKind = ResolvedProgressInfo.PreviewKind;
                            Job->PreviewSequenceFiles = ResolvedProgressInfo.PreviewSequenceFiles;
                            Job->PreviewFrameIndex = ResolvedProgressInfo.PreviewFrameIndex;
                            Job->PreviewPosterFilePath = ResolvedProgressInfo.PreviewPosterFilePath;
                            Job->SecondaryPreviewFilePath = ResolvedProgressInfo.SecondaryPreviewFilePath;
                            Job->SecondaryPreviewKind = ResolvedProgressInfo.SecondaryPreviewKind;
                            Job->SecondaryPreviewSequenceFiles = ResolvedProgressInfo.SecondaryPreviewSequenceFiles;
                            Job->SecondaryPreviewFrameIndex = ResolvedProgressInfo.SecondaryPreviewFrameIndex;
                            ProgressInfo = MoveTemp(ResolvedProgressInfo);
                        }
                    }

                    Node->ApplyProgress(ProgressInfo);
                    break;
                }
            }
        }
    }

    JobsChanged.Broadcast();
}

void UAIMediaEditorSubsystem::CompleteNodeExecution(const FGuid& JobId, bool bSuccess, const FAIMediaExecutionValue& OutputValue, const FString& ErrorMessage, const FString& OutputPath)
{
    FAIMediaJob* Job = Jobs.FindByPredicate([&JobId](const FAIMediaJob& Item)
    {
        return Item.JobId == JobId;
    });
    if (!Job)
    {
        return;
    }

    const EAIMediaNodeExecutionStatus FinalStatus = bSuccess ? EAIMediaNodeExecutionStatus::Succeeded : EAIMediaNodeExecutionStatus::Failed;
    const FAIMediaPreviewDescriptor PreviewDescriptor = bSuccess ? BuildPreviewDescriptor(OutputValue, OutputPath) : FAIMediaPreviewDescriptor{};
    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][CompleteNodeExecution] Job=%s Success=%d DataType=%s OutputPath=%s PreviewKind=%s PreviewPath=%s SeqCount=%d"),
        *JobId.ToString(EGuidFormats::Digits),
        bSuccess ? 1 : 0,
        *DescribeDataType(OutputValue.DataType),
        *OutputPath,
        *DescribePreviewKind(PreviewDescriptor.Kind),
        *PreviewDescriptor.PreviewFilePath,
        PreviewDescriptor.SequenceFiles.Num());
    if (bSuccess)
    {
        Job->PreviewFilePath = PreviewDescriptor.PreviewFilePath;
        Job->PreviewKind = PreviewDescriptor.Kind;
        Job->PreviewSequenceFiles = PreviewDescriptor.SequenceFiles;
        Job->PreviewFrameIndex = FMath::Max(0, PreviewDescriptor.SequenceFiles.IndexOfByKey(PreviewDescriptor.PreviewFilePath));
        Job->PreviewPosterFilePath = PreviewDescriptor.PreviewPosterFilePath;
        Job->SecondaryPreviewFilePath.Reset();
        Job->SecondaryPreviewKind = EAIMediaPreviewMediaKind::None;
        Job->SecondaryPreviewSequenceFiles.Reset();
        Job->SecondaryPreviewFrameIndex = 0;
        Job->SecondaryPreviewFilePath = OutputValue.Metadata.FindRef(TEXT("compare_b_path"));
        LexTryParseString(Job->SecondaryPreviewFrameIndex, *OutputValue.Metadata.FindRef(TEXT("compare_b_frame_index")));
        const FString SecondaryPreviewKindValue = OutputValue.Metadata.FindRef(TEXT("compare_b_preview_kind"));
        if (!SecondaryPreviewKindValue.IsEmpty())
        {
            uint8 PreviewKindNumeric = 0;
            if (LexTryParseString(PreviewKindNumeric, *SecondaryPreviewKindValue))
            {
                Job->SecondaryPreviewKind = static_cast<EAIMediaPreviewMediaKind>(PreviewKindNumeric);
            }
        }
        Job->SecondaryPreviewSequenceFiles = DeserializePathArray(OutputValue.Metadata.FindRef(TEXT("compare_b_sequence_files")));
    }
    UpdateNodeProgress(
        JobId,
        FinalStatus,
        bSuccess ? 100.f : Job->ProgressPercent,
        bSuccess ? TEXT("Completed") : TEXT("Failed"),
        bSuccess ? TEXT("Completed") : TEXT("Failed"),
        ErrorMessage,
        OutputPath,
        PreviewDescriptor.PreviewFilePath,
        PreviewDescriptor.Kind,
        PreviewDescriptor.SequenceFiles,
        PreviewDescriptor.PreviewPosterFilePath,
        true);

    for (FAIMediaActiveExecution& Execution : ActiveExecutions)
    {
        if (Execution.JobId == JobId)
        {
            Execution.bCompleted = true;
            Execution.bSucceeded = bSuccess;
            Execution.ErrorMessage = ErrorMessage;
            Execution.OutputValue = OutputValue;
        }
    }

    TArray<TWeakObjectPtr<UAIMediaGraphNode>> RealtimeNodesToExecute;
    TWeakObjectPtr<UAIMediaWorkflowAsset> RealtimeWorkflowAsset;
    FAIMediaWorkflowRun* JobRun = nullptr;
    UAIMediaGraphNode* CompletedNode = nullptr;
    for (FAIMediaWorkflowRun& Run : WorkflowRuns)
    {
        if (Job->RunId.IsValid())
        {
            if (Run.RunId != Job->RunId)
            {
                continue;
            }
        }
        else if (!Run.WorkflowAsset.IsValid() || Run.WorkflowAsset->GetPathName() != Job->WorkflowPath)
        {
            continue;
        }

        JobRun = &Run;
        Run.RunningNodeIds.Remove(Job->NodeId);
        for (const TWeakObjectPtr<UAIMediaGraphNode>& WeakNode : Run.Nodes)
        {
            if (WeakNode.IsValid() && WeakNode->NodeGuid == Job->NodeId)
            {
                CompletedNode = WeakNode.Get();
                break;
            }
        }
        if (bSuccess)
        {
            Run.CompletedNodeIds.Add(Job->NodeId);
            if (CompletedNode && !CompletedNode->IsRealtimeNode())
            {
                Run.Outputs.Add(Job->NodeId, OutputValue);
            }
        }
        else
        {
            Run.FailedNodeIds.Add(Job->NodeId);
        }
        break;
    }

    if (!bSuccess)
    {
        Job->ErrorMessage = ErrorMessage;
    }

    if (bSuccess)
    {
        if (JobRun)
        {
            if (JobRun->WorkflowAsset.IsValid() && JobRun->WorkflowAsset->Graph)
            {
                if (CompletedNode)
                {
                    PersistOfflineOutputSnapshot(JobRun->WorkflowAsset.Get(), CompletedNode, OutputValue, OutputPath, *Job);

                    TArray<UAIMediaGraphNode*> RealtimeNodes;
                    CollectDirectRealtimeDownstreamNodesForExecution(CompletedNode, RealtimeNodes);
                    for (UAIMediaGraphNode* RealtimeNode : RealtimeNodes)
                    {
                        if (!RealtimeNode)
                        {
                            continue;
                        }

                        const bool bAlreadyQueuedOrRunning = WorkflowRuns.ContainsByPredicate([RealtimeNode](const FAIMediaWorkflowRun& CandidateRun)
                        {
                            return CandidateRun.PendingNodeIds.Contains(RealtimeNode->NodeGuid) || CandidateRun.RunningNodeIds.Contains(RealtimeNode->NodeGuid);
                        });
                        if (bAlreadyQueuedOrRunning)
                        {
                            continue;
                        }

                        UE_LOG(LogTemp, Warning, TEXT("[AIMedia][CompleteNodeExecution] Will refresh realtime node=%s after completed node=%s"),
                            *GetNodeDisplayName(RealtimeNode), *GetNodeDisplayName(CompletedNode));
                        RealtimeNodesToExecute.AddUnique(RealtimeNode);
                    }
                }
            }

            RealtimeWorkflowAsset = JobRun->WorkflowAsset;
        }
    }

    PersistJobSnapshot(*Job);

    FAIMediaNodeRefreshNotification SourceNotification;
    SourceNotification.JobId = Job->JobId;
    SourceNotification.NodeId = Job->NodeId;
    SourceNotification.SourceNodeId = Job->NodeId;
    SourceNotification.WorkflowPath = Job->WorkflowPath;
    SourceNotification.Status = Job->Status;
    SourceNotification.OutputPath = Job->OutputPath;
    SourceNotification.PreviewFilePath = Job->PreviewFilePath;
    SourceNotification.PreviewPosterFilePath = Job->PreviewPosterFilePath;
    SourceNotification.PreviewKind = Job->PreviewKind;
    SourceNotification.PreviewSequenceFiles = Job->PreviewSequenceFiles;
    SourceNotification.UpdatedAt = Job->UpdatedAt;
    BroadcastNodeRefreshRequested(SourceNotification);

    for (const TWeakObjectPtr<UAIMediaGraphNode>& RealtimeNode : RealtimeNodesToExecute)
    {
        if (RealtimeWorkflowAsset.IsValid() && RealtimeNode.IsValid())
        {
            if (bIsStartingReadyNodes)
            {
                FAIMediaDeferredRealtimeExecution& DeferredExecution = DeferredRealtimeExecutions.AddDefaulted_GetRef();
                DeferredExecution.WorkflowAsset = RealtimeWorkflowAsset;
                DeferredExecution.Node = RealtimeNode;
                DeferredExecution.SourceOutputPath = OutputPath;
            }
            else
            {
                UE_LOG(LogTemp, Warning, TEXT("[AIMedia][CompleteNodeExecution] Refreshing realtime node immediately=%s"), *GetNodeDisplayName(RealtimeNode.Get()));
                ExecuteNodeOnly(RealtimeWorkflowAsset.Get(), RealtimeNode.Get());
                if (!IsRealtimeNodeDisplayReady(RealtimeWorkflowAsset.Get(), RealtimeNode.Get()) && !OutputPath.IsEmpty())
                {
                    QueuePreviewNodeRefresh(RealtimeWorkflowAsset.Get(), RealtimeNode.Get(), OutputPath);
                }
            }
        }
    }

    ActiveExecutions.RemoveAll([&JobId](const FAIMediaActiveExecution& Item)
    {
        if (Item.JobId == JobId)
        {
            if (Item.Executor)
            {
                Item.Executor->RemoveFromRoot();
            }
            if (Item.RenderQueue)
            {
                Item.RenderQueue->RemoveFromRoot();
            }
            if (Item.ProcessHandle.IsValid())
            {
                FProcHandle ProcessHandle = Item.ProcessHandle;
                FPlatformProcess::CloseProc(ProcessHandle);
            }
            if (Item.ReadPipe || Item.WritePipe)
            {
                FPlatformProcess::ClosePipe(Item.ReadPipe, Item.WritePipe);
            }
            if (!Item.ProgressFilePath.IsEmpty())
            {
                IFileManager::Get().Delete(*Item.ProgressFilePath, false, true, true);
            }
            return true;
        }
        return false;
    });

    JobsChanged.Broadcast();
    StartReadyNodes();
}

void UAIMediaEditorSubsystem::BroadcastNodeRefreshRequested(const FAIMediaNodeRefreshNotification& Notification)
{
    NodeRefreshRequested.Broadcast(Notification);
}

void UAIMediaEditorSubsystem::FailNodeExecution(const FGuid& JobId, const FString& ErrorMessage)
{
    CompleteNodeExecution(JobId, false, FAIMediaExecutionValue{}, ErrorMessage, FString());
}

void UAIMediaEditorSubsystem::PersistJobSnapshot(const FAIMediaJob& Job)
{
    for (FAIMediaWorkflowRun& Run : WorkflowRuns)
    {
        if (Run.WorkflowAsset.IsValid() && Run.WorkflowAsset->GetPathName() == Job.WorkflowPath)
        {
            FAIMediaJob JobSnapshot = Job;
            const TArray<UAIMediaGraphNode*> WorkflowNodes = Run.WorkflowAsset->GetNodes();
            const UAIMediaGraphNode* const* FoundNode = WorkflowNodes.FindByPredicate([&Job](const UAIMediaGraphNode* Candidate)
            {
                return Candidate && Candidate->NodeGuid == Job.NodeId;
            });
            if (FoundNode && *FoundNode && (*FoundNode)->IsRealtimeNode())
            {
                JobSnapshot.PreviewFilePath.Reset();
                JobSnapshot.PreviewKind = EAIMediaPreviewMediaKind::None;
                JobSnapshot.PreviewSequenceFiles.Reset();
                JobSnapshot.PreviewFrameIndex = 0;
                JobSnapshot.SecondaryPreviewFilePath.Reset();
                JobSnapshot.SecondaryPreviewKind = EAIMediaPreviewMediaKind::None;
                JobSnapshot.SecondaryPreviewSequenceFiles.Reset();
                JobSnapshot.SecondaryPreviewFrameIndex = 0;
                JobSnapshot.PreviewPosterFilePath.Reset();
            }

            Run.WorkflowAsset->AddJobSnapshot(JobSnapshot);
            PersistWorkflowAssetToDisk(Run.WorkflowAsset.Get());
            break;
        }
    }
}

void UAIMediaEditorSubsystem::FinalizeWorkflowRun(const FGuid& RunId)
{
    if (FAIMediaWorkflowRun* Run = WorkflowRuns.FindByPredicate([&RunId](const FAIMediaWorkflowRun& Candidate)
    {
        return Candidate.RunId == RunId;
    }))
    {
        Run->bFinished = true;
    }
}

FAIMediaExecutionValue UAIMediaEditorSubsystem::ExecuteImmediateNode(UAIMediaGraphNode* Node, const FAIMediaExecutionValue& InputValue, bool& bOutSucceeded, FString& OutError, FString& OutOutputPath)
{
    FAIMediaExecutionValue Result = InputValue;
    bOutSucceeded = true;
    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ExecuteImmediateNode] Node=%s Class=%s InputType=%s InputCount=%d FirstInput=%s Json=%d"),
        *GetNodeDisplayName(Node),
        Node ? *Node->GetClass()->GetName() : TEXT("<null>"),
        *DescribeDataType(InputValue.DataType),
        InputValue.FilePaths.Num(),
        *DescribeFirstPath(InputValue.FilePaths),
        InputValue.JsonPayload.IsEmpty() ? 0 : 1);

    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const FString CacheDirectory = ResolveProjectRelativeDirectory(Settings->CacheDirectory);
    const FString ExportDirectory = ResolveProjectRelativeDirectory(Settings->ExportDirectory);
    IFileManager::Get().MakeDirectory(*CacheDirectory, true);
    IFileManager::Get().MakeDirectory(*ExportDirectory, true);

    if (UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(Node))
    {
        switch (MediaNode->Operation)
        {
        case EAIMediaMediaIOOperation::ImportImage:
            Result.DataType = EAIMediaDataType::Image;
            Result.FilePaths = { MediaNode->SourceFile.FilePath };
            OutOutputPath = MediaNode->SourceFile.FilePath;
            break;
        case EAIMediaMediaIOOperation::ImportSequence:
            Result.DataType = EAIMediaDataType::FrameSequence;
            Result.FilePaths = FindFilesInDirectory(MediaNode->SourceDirectory.Path, MediaNode->SequenceWildcard);
            Result.Metadata.Add(TEXT("frame_count"), LexToString(Result.FilePaths.Num()));
            OutOutputPath = MediaNode->SourceDirectory.Path;
            break;
        case EAIMediaMediaIOOperation::ImportVideo:
            Result.DataType = EAIMediaDataType::Video;
            Result.FilePaths = { MediaNode->SourceFile.FilePath };
            Result.Metadata.Add(TEXT("video_extension"), FPaths::GetExtension(MediaNode->SourceFile.FilePath, true));
            if (!Settings->FFmpegExecutable.FilePath.IsEmpty() && FPaths::FileExists(Settings->FFmpegExecutable.FilePath))
            {
                const double VideoDuration = QueryVideoDurationSeconds(Settings->FFmpegExecutable.FilePath, MediaNode->SourceFile.FilePath);
                const double VideoFrameRate = QueryVideoFrameRate(Settings->FFmpegExecutable.FilePath, MediaNode->SourceFile.FilePath);
                if (VideoDuration > 0.0)
                {
                    Result.Metadata.Add(TEXT("duration_seconds"), FormatMetadataDouble(VideoDuration));
                }
                if (VideoFrameRate > 0.0)
                {
                    Result.Metadata.Add(TEXT("frame_rate"), FormatMetadataDouble(VideoFrameRate));
                }
            }
            OutOutputPath = MediaNode->SourceFile.FilePath;
            break;
        case EAIMediaMediaIOOperation::ExportImage:
        case EAIMediaMediaIOOperation::ExportSequence:
        {
            const FString Destination = !MediaNode->TargetDirectory.Path.IsEmpty() ? ResolveProjectRelativeDirectory(MediaNode->TargetDirectory) : ExportDirectory;
            IFileManager::Get().MakeDirectory(*Destination, true);
            for (const FString& SourcePath : InputValue.FilePaths)
            {
                const FString TargetPath = Destination / FPaths::GetCleanFilename(SourcePath);
                IFileManager::Get().Copy(*TargetPath, *SourcePath, true, true);
            }
            Result = InputValue;
            OutOutputPath = Destination;
            break;
        }
        case EAIMediaMediaIOOperation::EncodeVideo:
        {
            Result.DataType = EAIMediaDataType::Video;
            const FString Extension = GetVideoContainerExtension(MediaNode->VideoEncodeSettings.ContainerFormat);
            const FString DestinationDirectory = !MediaNode->TargetDirectory.Path.IsEmpty()
                ? ResolveProjectRelativeDirectory(MediaNode->TargetDirectory)
                : ExportDirectory;
            IFileManager::Get().MakeDirectory(*DestinationDirectory, true);
            const FString Destination = DestinationDirectory / GetOrDefaultOutputName(MediaNode, TEXT("sequence"), Extension);
            Result.FilePaths = { Destination };
            Result.Metadata.Add(TEXT("video_extension"), Extension);
            Result.Metadata.Add(TEXT("frame_count"), LexToString(InputValue.FilePaths.Num()));
            Result.Metadata.Add(TEXT("frame_rate"), LexToString(FMath::Max(1, MediaNode->VideoEncodeSettings.FrameRate)));
            OutOutputPath = Destination;
            const FString PosterFramePath = ResolvePreferredPosterFramePath(InputValue);
            if (!PosterFramePath.IsEmpty())
            {
                Result.Metadata.Add(TEXT("poster_frame_path"), PosterFramePath);
            }
            break;
        }
        case EAIMediaMediaIOOperation::DecodeVideo:
        {
            Result.DataType = EAIMediaDataType::FrameSequence;
            if (InputValue.FilePaths.Num() > 0)
            {
                Result.FilePaths = { InputValue.FilePaths[0] };
                double FrameRate = 0.0;
                if (TryGetMetadataDouble(InputValue.Metadata, TEXT("frame_rate"), FrameRate) && FrameRate > 0.0)
                {
                    Result.Metadata.Add(TEXT("frame_rate"), FormatMetadataDouble(FrameRate));
                }
                double DurationSeconds = 0.0;
                if (TryGetMetadataDouble(InputValue.Metadata, TEXT("duration_seconds"), DurationSeconds) && DurationSeconds > 0.0)
                {
                    Result.Metadata.Add(TEXT("duration_seconds"), FormatMetadataDouble(DurationSeconds));
                }
                OutOutputPath = InputValue.FilePaths[0];
            }
            break;
        }
        case EAIMediaMediaIOOperation::PreviewMedia:
        default:
            Result = InputValue;
            OutOutputPath = InputValue.FilePaths.Num() > 0 ? InputValue.FilePaths[0] : FString();
            break;
        }
    }
    else if (UAIMediaComfyNode* ComfyNode = Cast<UAIMediaComfyNode>(Node))
    {
        switch (ComfyNode->Operation)
        {
        case EAIMediaComfyOperation::LoadWorkflow:
            if (!FFileHelper::LoadFileToString(Result.JsonPayload, *ComfyNode->WorkflowJsonFile.FilePath))
            {
                bOutSucceeded = false;
                OutError = TEXT("Unable to read workflow JSON file.");
            }
            else
            {
                Result.DataType = EAIMediaDataType::WorkflowTemplate;
                OutOutputPath = ComfyNode->WorkflowJsonFile.FilePath;
            }
            break;
        case EAIMediaComfyOperation::OverrideParameters:
        {
            TSharedPtr<FJsonObject> JsonObject = ParseJsonObject(InputValue.JsonPayload);
            if (!JsonObject.IsValid())
            {
                bOutSucceeded = false;
                OutError = TEXT("Workflow JSON is invalid.");
                break;
            }

            for (const TPair<FString, FString>& Pair : ComfyNode->ParameterOverrides)
            {
                ApplyJsonOverride(JsonObject, Pair.Key, Pair.Value);
            }

            FString Serialized;
            const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Serialized);
            FJsonSerializer::Serialize(JsonObject.ToSharedRef(), Writer);

            Result = InputValue;
            Result.DataType = EAIMediaDataType::WorkflowTemplate;
            Result.JsonPayload = Serialized;
            break;
        }
        default:
            Result = InputValue;
            break;
        }
    }
    else if (UAIMediaUtilityNode* UtilityNode = Cast<UAIMediaUtilityNode>(Node))
    {
        Result = InputValue;
        if (UtilityNode->Operation == EAIMediaUtilityOperation::CacheResult)
        {
            const FString CachePath = CacheDirectory / SanitizeNodeFolder(Node->GetOuter(), Node);
            IFileManager::Get().MakeDirectory(*CachePath, true);
            for (const FString& SourcePath : InputValue.FilePaths)
            {
                const FString TargetPath = CachePath / FPaths::GetCleanFilename(SourcePath);
                IFileManager::Get().Copy(*TargetPath, *SourcePath, true, true);
            }
            Result.Metadata.Add(TEXT("cache_path"), CachePath);
            OutOutputPath = CachePath;
        }
        else if (UtilityNode->Operation == EAIMediaUtilityOperation::PathMetadata)
        {
            Result.Metadata.Add(UtilityNode->MetadataKey, UtilityNode->MetadataValue);
            OutOutputPath = InputValue.FilePaths.Num() > 0 ? InputValue.FilePaths[0] : FString();
        }
        else if (UtilityNode->Operation == EAIMediaUtilityOperation::Preview)
        {
            OutOutputPath = InputValue.FilePaths.Num() > 0 ? InputValue.FilePaths[0] : FString();
            UE_LOG(LogTemp, Warning, TEXT("[AIMedia][PreviewImmediate] InputType=%s First=%s OutPath=%s"),
                *DescribeDataType(InputValue.DataType),
                *DescribeFirstPath(InputValue.FilePaths),
                *OutOutputPath);
        }
        else if (UtilityNode->Operation == EAIMediaUtilityOperation::Compare)
        {
            Result.DataType = EAIMediaDataType::Metadata;
            OutOutputPath = InputValue.Metadata.FindRef(TEXT("compare_a_path"));
            const FString CompareAPath = InputValue.Metadata.FindRef(TEXT("compare_a_path"));
            const FString CompareAType = InputValue.Metadata.FindRef(TEXT("compare_a_type"));
            const FString CompareBPath = InputValue.Metadata.FindRef(TEXT("compare_b_path"));
            const FString CompareBType = InputValue.Metadata.FindRef(TEXT("compare_b_type"));
            const TArray<FString> CompareAFiles = DeserializePathArray(InputValue.Metadata.FindRef(TEXT("compare_a_files")));
            const TArray<FString> CompareBFiles = DeserializePathArray(InputValue.Metadata.FindRef(TEXT("compare_b_files")));
            auto InferPreviewKindFromDataType = [](const FString& TypeValue, const TArray<FString>& Files) -> EAIMediaPreviewMediaKind
            {
                uint8 DataTypeNumeric = 0;
                if (LexTryParseString(DataTypeNumeric, *TypeValue))
                {
                    switch (static_cast<EAIMediaDataType>(DataTypeNumeric))
                    {
                    case EAIMediaDataType::Image:
                        return EAIMediaPreviewMediaKind::Image;
                    case EAIMediaDataType::FrameSequence:
                        return EAIMediaPreviewMediaKind::FrameSequence;
                    case EAIMediaDataType::Video:
                        return EAIMediaPreviewMediaKind::Video;
                    default:
                        break;
                    }
                }

                if (Files.Num() > 1)
                {
                    return EAIMediaPreviewMediaKind::FrameSequence;
                }
                if (Files.Num() == 1)
                {
                    return IsVideoFile(Files[0]) ? EAIMediaPreviewMediaKind::Video : EAIMediaPreviewMediaKind::Image;
                }
                return EAIMediaPreviewMediaKind::None;
            };

            const EAIMediaPreviewMediaKind CompareAPreviewKind = InferPreviewKindFromDataType(CompareAType, CompareAFiles);
            const EAIMediaPreviewMediaKind CompareBPreviewKind = InferPreviewKindFromDataType(CompareBType, CompareBFiles);
            Result.Metadata.Add(TEXT("compare_a_preview_kind"), LexToString(static_cast<uint8>(CompareAPreviewKind)));
            Result.Metadata.Add(TEXT("compare_b_preview_kind"), LexToString(static_cast<uint8>(CompareBPreviewKind)));
            Result.Metadata.Add(TEXT("compare_a_sequence_files"), SerializePathArray(CompareAFiles));
            Result.Metadata.Add(TEXT("compare_b_sequence_files"), SerializePathArray(CompareBFiles));
            if (FAIMediaJob* ExistingJob = Jobs.FindByPredicate([Node](const FAIMediaJob& Job)
            {
                return Job.NodeId == Node->NodeGuid;
            }))
            {
                ExistingJob->PreviewFilePath = CompareAPath;
                ExistingJob->PreviewKind = CompareAPreviewKind;
                ExistingJob->PreviewSequenceFiles = CompareAFiles;
                LexTryParseString(ExistingJob->PreviewFrameIndex, *InputValue.Metadata.FindRef(TEXT("compare_a_frame_index")));
                ExistingJob->SecondaryPreviewFilePath = CompareBPath;
                ExistingJob->SecondaryPreviewKind = CompareBPreviewKind;
                ExistingJob->SecondaryPreviewSequenceFiles = CompareBFiles;
                LexTryParseString(ExistingJob->SecondaryPreviewFrameIndex, *InputValue.Metadata.FindRef(TEXT("compare_b_frame_index")));
            }
        }
    }

    if (bOutSucceeded && Result.DataType == EAIMediaDataType::None)
    {
        Result.DataType = InputValue.DataType;
    }

    UE_LOG(LogTemp, Warning, TEXT("[AIMedia][ExecuteImmediateNode] Node=%s ResultType=%s ResultCount=%d FirstResult=%s OutPath=%s"),
        *GetNodeDisplayName(Node),
        *DescribeDataType(Result.DataType),
        Result.FilePaths.Num(),
        *DescribeFirstPath(Result.FilePaths),
        *OutOutputPath);

    return Result;
}

void UAIMediaEditorSubsystem::BeginRenderJob(const FGuid& RunId, const FGuid& JobId, UAIMediaRenderNodeBase* Node, const FAIMediaExecutionValue& InputValue)
{
    if (!Node->RenderSettings.TargetLevel.IsValid() && Node->RenderSettings.TargetLevel.ToSoftObjectPath().IsNull())
    {
        FailNodeExecution(JobId, TEXT("Render node requires a target Level."));
        return;
    }

    if (!Node->RenderSettings.TargetSequence.IsValid() && Node->RenderSettings.TargetSequence.ToSoftObjectPath().IsNull())
    {
        FailNodeExecution(JobId, TEXT("Render node requires a Level Sequence."));
        return;
    }

    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const FString CacheDirectory = ResolveProjectRelativeDirectory(Settings->CacheDirectory);
    const FString OutputDirectory = CacheDirectory / SanitizeNodeFolder(Node->GetOuter(), Node) / FDateTime::UtcNow().ToString(TEXT("%Y%m%d_%H%M%S"));
    IFileManager::Get().MakeDirectory(*OutputDirectory, true);

    UMoviePipelineQueue* Queue = NewObject<UMoviePipelineQueue>(this);
    Queue->AddToRoot();
    UMoviePipelineExecutorJob* RenderJob = Queue->AllocateNewJob(UMoviePipelineExecutorJob::StaticClass());
    RenderJob->Map = Node->RenderSettings.TargetLevel.ToSoftObjectPath();
    RenderJob->Sequence = Node->RenderSettings.TargetSequence.ToSoftObjectPath();

    UMoviePipelinePrimaryConfig* Preset = Node->RenderSettings.RenderPreset.LoadSynchronous();
    UMoviePipelinePrimaryConfig* JobConfig = Preset
        ? DuplicateObject<UMoviePipelinePrimaryConfig>(Preset, RenderJob)
        : CreateDefaultRenderConfig(RenderJob, Node->RenderSettings, OutputDirectory);
    if (!JobConfig)
    {
        FailNodeExecution(JobId, TEXT("Unable to create render configuration."));
        return;
    }
    JobConfig->FindOrAddSettingByClass(UMoviePipelineDeferredPassBase::StaticClass(), true, false);
    RenderJob->SetConfiguration(JobConfig);

    if (UMoviePipelineOutputSetting* OutputSetting = JobConfig->FindSetting<UMoviePipelineOutputSetting>())
    {
        OutputSetting->OutputDirectory.Path = OutputDirectory;
        OutputSetting->FileNameFormat = Node->RenderSettings.FileNameFormat;
        ConfigureOutputFormat(JobConfig, Node->RenderSettings.OutputFormat);
        if (Node->RenderSettings.bOverrideResolution)
        {
            OutputSetting->OutputResolution = Node->RenderSettings.OutputResolution;
        }
        if (Node->RenderSettings.bOverrideFrameRange)
        {
            OutputSetting->bUseCustomPlaybackRange = true;
            OutputSetting->CustomStartFrame = Node->RenderSettings.CustomStartFrame;
            OutputSetting->CustomEndFrame = Node->RenderSettings.CustomEndFrame;
        }
    }
    else
    {
        FailNodeExecution(JobId, TEXT("Render configuration is missing an Output setting."));
        return;
    }

    UMoviePipelinePIEExecutor* Executor = NewObject<UMoviePipelinePIEExecutor>(this);
    Executor->AddToRoot();
    Executor->SetIsRenderingOffscreen(true);
    Executor->OnExecutorFinished().AddLambda([this, JobId](UMoviePipelineExecutorBase*, bool bSuccess)
    {
        if (FAIMediaActiveExecution* Execution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Item)
        {
            return Item.JobId == JobId;
        }))
        {
            Execution->bCompleted = true;
            Execution->bSucceeded = bSuccess;
        }
    });

    Executor->OnExecutorErrored().AddLambda([this, JobId](UMoviePipelineExecutorBase*, UMoviePipeline*, bool bIsFatal, FText ErrorText)
    {
        if (FAIMediaActiveExecution* Execution = ActiveExecutions.FindByPredicate([&JobId](const FAIMediaActiveExecution& Item)
        {
            return Item.JobId == JobId;
        }))
        {
            Execution->ErrorMessage = ErrorText.ToString();
            if (bIsFatal)
            {
                Execution->bCompleted = true;
                Execution->bSucceeded = false;
            }
        }
    });

    FAIMediaActiveExecution Execution;
    Execution.RunId = RunId;
    Execution.JobId = JobId;
    Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
    Execution.Node = Node;
    Execution.Kind = EAIMediaExecutionKind::Render;
    Execution.StartedSeconds = FPlatformTime::Seconds();
    Execution.LastPollSeconds = Execution.StartedSeconds;
    Execution.WorkingDirectory = OutputDirectory;
    Execution.OutputPath = OutputDirectory;
    Execution.Executor = Executor;
    Execution.RenderQueue = Queue;
    Execution.InputValue = InputValue;
    ActiveExecutions.Add(MoveTemp(Execution));

    if (!GEditor)
    {
        FailNodeExecution(JobId, TEXT("Editor instance is not available for Movie Render Queue execution."));
        return;
    }

    UMoviePipelineQueueSubsystem* QueueSubsystem = GEditor->GetEditorSubsystem<UMoviePipelineQueueSubsystem>();
    if (!QueueSubsystem)
    {
        FailNodeExecution(JobId, TEXT("Movie Render Queue subsystem is unavailable."));
        return;
    }

    QueueSubsystem->RenderQueueInstanceWithExecutorInstance(Queue, Executor);
    UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Running, 1.f, TEXT("Rendering"), TEXT("Submitting Movie Render Queue job"), FString(), OutputDirectory);
}

void UAIMediaEditorSubsystem::BeginComfySubmitJob(const FGuid& RunId, const FGuid& JobId, UAIMediaComfyNode* Node, const FAIMediaExecutionValue& InputValue)
{
    if (InputValue.JsonPayload.IsEmpty())
    {
        FailNodeExecution(JobId, TEXT("Comfy Submit node requires a workflow JSON input."));
        return;
    }

    TSharedPtr<FJsonObject> WorkflowJson = ParseJsonObject(InputValue.JsonPayload);
    if (!WorkflowJson.IsValid())
    {
        FailNodeExecution(JobId, TEXT("Comfy workflow JSON is invalid."));
        return;
    }

    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const FString ComfyInputDirectory = Settings->ComfyInputDirectory.Path.IsEmpty()
        ? FString()
        : ResolveProjectRelativeDirectory(Settings->ComfyInputDirectory);

    FString InjectedInputValue;
    if (!InputValue.FilePaths.IsEmpty())
    {
        const FString SourceInputPath = InputValue.FilePaths[0];
        if (Node->bCopyInputMediaToComfyInputDirectory && !ComfyInputDirectory.IsEmpty())
        {
            const FString CopiedInputPath = CopyFileToDirectory(SourceInputPath, ComfyInputDirectory, JobId.ToString(EGuidFormats::Digits));
            InjectedInputValue = Node->bInjectAbsoluteInputPath
                ? CopiedInputPath
                : FPaths::GetCleanFilename(CopiedInputPath);
        }
        else
        {
            InjectedInputValue = Node->bInjectAbsoluteInputPath
                ? SourceInputPath
                : FPaths::GetCleanFilename(SourceInputPath);
        }
    }

    if (!InjectedInputValue.IsEmpty())
    {
        ApplyJsonOverride(WorkflowJson, Node->InputMediaOverridePath, InjectedInputValue);
    }

    TSharedPtr<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetObjectField(TEXT("prompt"), WorkflowJson);

    FString BodyString;
    const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&BodyString);
    FJsonSerializer::Serialize(Body.ToSharedRef(), Writer);

    const FString BaseUrl = GetDefault<UAIMediaEditorSettings>()->ComfyUIBaseUrl.EndsWith(TEXT("/"))
        ? GetDefault<UAIMediaEditorSettings>()->ComfyUIBaseUrl.LeftChop(1)
        : GetDefault<UAIMediaEditorSettings>()->ComfyUIBaseUrl;

    TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
    Request->SetURL(BaseUrl / TEXT("prompt"));
    Request->SetVerb(TEXT("POST"));
    Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
    Request->SetContentAsString(BodyString);

    FAIMediaActiveExecution Execution;
    Execution.RunId = RunId;
    Execution.JobId = JobId;
    Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
    Execution.Node = Node;
    Execution.Kind = EAIMediaExecutionKind::ComfySubmit;
    Execution.StartedSeconds = FPlatformTime::Seconds();
    Execution.InputValue = InputValue;
    Execution.HttpRequest = Request;
    ActiveExecutions.Add(MoveTemp(Execution));

    UpdateNodeProgress(
        JobId,
        EAIMediaNodeExecutionStatus::Running,
        10.f,
        TEXT("Submitting"),
        InjectedInputValue.IsEmpty() ? TEXT("Submitting Comfy workflow") : TEXT("Prepared input and submitting Comfy workflow"));

    Request->OnProcessRequestComplete().BindLambda([this, JobId](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
    {
        FAIMediaExecutionValue OutputValue;
        OutputValue.DataType = EAIMediaDataType::JobHandle;

        if (!bConnectedSuccessfully || !HttpResponse.IsValid())
        {
            FailNodeExecution(JobId, TEXT("Failed to submit request to ComfyUI."));
            return;
        }

        TSharedPtr<FJsonObject> ResponseJson = ParseJsonObject(HttpResponse->GetContentAsString());
        if (!ResponseJson.IsValid() || !ResponseJson->HasField(TEXT("prompt_id")))
        {
            FailNodeExecution(JobId, TEXT("ComfyUI response did not include prompt_id."));
            return;
        }

        OutputValue.Metadata.Add(TEXT("prompt_id"), ResponseJson->GetStringField(TEXT("prompt_id")));
        if (ResponseJson->HasField(TEXT("number")))
        {
            OutputValue.Metadata.Add(TEXT("queue_number"), LexToString(ResponseJson->GetIntegerField(TEXT("number"))));
        }

        CompleteNodeExecution(JobId, true, OutputValue, FString(), OutputValue.Metadata.FindRef(TEXT("prompt_id")));
    });

    Request->ProcessRequest();
}

void UAIMediaEditorSubsystem::BeginComfyFetchJob(const FGuid& RunId, const FGuid& JobId, UAIMediaComfyNode* Node, const FAIMediaExecutionValue& InputValue)
{
    const FString PromptId = InputValue.Metadata.FindRef(TEXT("prompt_id"));
    if (PromptId.IsEmpty())
    {
        FailNodeExecution(JobId, TEXT("Comfy Fetch node requires prompt_id metadata from Submit Job."));
        return;
    }

    FAIMediaActiveExecution Execution;
    Execution.RunId = RunId;
    Execution.JobId = JobId;
    Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
    Execution.Node = Node;
    Execution.Kind = EAIMediaExecutionKind::ComfyFetch;
    Execution.StartedSeconds = FPlatformTime::Seconds();
    Execution.LastPollSeconds = 0.0;
    Execution.InputValue = InputValue;
    Execution.OutputPath = PromptId;
    ActiveExecutions.Add(MoveTemp(Execution));

    UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Running, 5.f, TEXT("Polling"), TEXT("Waiting for ComfyUI result"), FString(), PromptId);
}

void UAIMediaEditorSubsystem::BeginExternalMediaProcess(const FGuid& RunId, const FGuid& JobId, UAIMediaMediaIONode* Node, const FAIMediaExecutionValue& InputValue)
{
    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const FString FFmpegExecutable = ResolveFFmpegExecutablePath(true);
    if (FFmpegExecutable.IsEmpty() || !FPaths::FileExists(FFmpegExecutable))
    {
        FailNodeExecution(JobId, TEXT("Could not find ffmpeg.exe automatically. Please install FFmpeg or set it in project settings."));
        return;
    }

    const FString BaseOutputDirectory = !Node->TargetDirectory.Path.IsEmpty()
        ? ResolveProjectRelativeDirectory(Node->TargetDirectory)
        : ResolveProjectRelativeDirectory(Settings->ExportDirectory);
    IFileManager::Get().MakeDirectory(*BaseOutputDirectory, true);
    const FString ProgressDirectory = GetFFmpegProgressDirectory(Settings);

    FString OutputPath;
    FString Arguments;
    float ExpectedWork = 0.f;
    FAIMediaExecutionValue OutputValue;
    OutputValue.Metadata = InputValue.Metadata;

    if (Node->Operation == EAIMediaMediaIOOperation::EncodeVideo)
    {
        FString SequencePattern;
        int32 FrameCount = 0;
        if (!InferSequencePattern(InputValue.FilePaths, SequencePattern, FrameCount))
        {
            FailNodeExecution(JobId, TEXT("Could not infer an image sequence pattern for FFmpeg encoding."));
            return;
        }

        const FString OutputFileName = GetOrDefaultOutputName(
            Node,
            TEXT("encoded_video"),
            GetVideoContainerExtension(Node->VideoEncodeSettings.ContainerFormat));
        OutputPath = BaseOutputDirectory / OutputFileName;

        TArray<FString> ReleaseCandidates;
        auto AddReleaseCandidate = [&ReleaseCandidates](const FString& CandidatePath)
        {
            if (!CandidatePath.IsEmpty())
            {
                ReleaseCandidates.AddUnique(CandidatePath);
            }
        };

        if (UAIMediaWorkflowAsset* WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter()))
        {
            if (const FAIMediaNodeOutputSnapshot* ExistingSnapshot = WorkflowAsset->FindNodeOutputSnapshot(Node->NodeGuid))
            {
                AddReleaseCandidate(ExistingSnapshot->PrimaryPath);
                AddReleaseCandidate(ExistingSnapshot->PreviewPath);
            }
        }

        AddReleaseCandidate(Node->ProgressInfo.PreviewFilePath);
        AddReleaseCandidate(OutputPath);
        for (const FString& ReleaseCandidate : ReleaseCandidates)
        {
            RequestPreviewFileRelease(ReleaseCandidate);
        }

        FPlatformProcess::Sleep(0.15f);
        if (!DeleteFileWithRetries(OutputPath))
        {
            for (const FString& ReleaseCandidate : ReleaseCandidates)
            {
                RequestPreviewFileResume(ReleaseCandidate);
            }
            FailNodeExecution(JobId, FString::Printf(TEXT("Output file is still locked and could not be replaced: %s"), *OutputPath));
            return;
        }

        if (UAIMediaWorkflowAsset* WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter()))
        {
            ClearOfflineNodePreviewStateForReexecution(WorkflowAsset, Node);
        }

        const FString ProgressFilePath = ProgressDirectory / FString::Printf(TEXT("ffmpeg_encode_%s.progress"), *JobId.ToString(EGuidFormats::Digits));
        const double EffectiveFrameRate = ResolveExecutionFrameRate(Node, InputValue);
        FAIMediaVideoEncodeSettings RuntimeEncodeSettings = Node->VideoEncodeSettings;
        RuntimeEncodeSettings.FrameRate = FMath::Max(1, FMath::RoundToInt(EffectiveFrameRate));
        Arguments = BuildFFmpegEncodeArguments(RuntimeEncodeSettings, SequencePattern, ProgressFilePath, OutputPath);

        OutputValue.DataType = EAIMediaDataType::Video;
        OutputValue.FilePaths = { OutputPath };
        OutputValue.Metadata.Add(TEXT("video_extension"), FPaths::GetExtension(OutputPath, true));
        OutputValue.Metadata.Add(TEXT("frame_count"), LexToString(FrameCount));
        OutputValue.Metadata.Add(TEXT("frame_rate"), FormatMetadataDouble(EffectiveFrameRate));
        const FString PosterFramePath = ResolvePreferredPosterFramePath(InputValue);
        if (!PosterFramePath.IsEmpty())
        {
            OutputValue.Metadata.Add(TEXT("poster_frame_path"), PosterFramePath);
        }
        if (EffectiveFrameRate > 0.0)
        {
            OutputValue.Metadata.Add(TEXT("duration_seconds"), FormatMetadataDouble(static_cast<double>(FrameCount) / EffectiveFrameRate));
        }
        ExpectedWork = static_cast<float>(FrameCount);

        FAIMediaActiveExecution Execution;
        Execution.RunId = RunId;
        Execution.JobId = JobId;
        Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
        Execution.Node = Node;
        Execution.Kind = EAIMediaExecutionKind::ExternalProcess;
        Execution.StartedSeconds = FPlatformTime::Seconds();
        Execution.InputValue = InputValue;
        Execution.OutputValue = OutputValue;
        Execution.OutputPath = OutputPath;
        Execution.ProgressFilePath = ProgressFilePath;
        Execution.ExpectedTotalWork = ExpectedWork;
        Execution.WorkingDirectory = BaseOutputDirectory;

        Execution.ProcessHandle = FPlatformProcess::CreateProc(*FFmpegExecutable, *Arguments, false, true, true, nullptr, 0, *BaseOutputDirectory, nullptr, nullptr);
        if (!Execution.ProcessHandle.IsValid())
        {
            FailNodeExecution(JobId, TEXT("Failed to launch FFmpeg encode process."));
            return;
        }

        ActiveExecutions.Add(MoveTemp(Execution));
        UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Running, 1.f, TEXT("Encoding Video"), TEXT("Launching FFmpeg encode"), FString(), OutputPath);
        return;
    }

    if (Node->Operation == EAIMediaMediaIOOperation::DecodeVideo)
    {
        const FString SourceVideo = InputValue.FilePaths[0];
        const FString OutputFolder = BaseOutputDirectory / (Node->OutputFileName.IsEmpty() ? TEXT("decoded_frames") : Node->OutputFileName);
        IFileManager::Get().MakeDirectory(*OutputFolder, true);

        const FString ProgressFilePath = ProgressDirectory / FString::Printf(TEXT("ffmpeg_decode_%s.progress"), *JobId.ToString(EGuidFormats::Digits));
        OutputPath = OutputFolder;
        Arguments = FString::Printf(
            TEXT("-y -i %s -progress %s -nostats %s"),
            *EscapeProcessArg(SourceVideo),
            *EscapeProcessArg(ProgressFilePath),
            *EscapeProcessArg(OutputFolder / TEXT("frame_%06d.png")));

        OutputValue.DataType = EAIMediaDataType::FrameSequence;
        const double SourceFrameRate = QueryVideoFrameRate(FFmpegExecutable, SourceVideo);
        const double SourceDurationSeconds = QueryVideoDurationSeconds(FFmpegExecutable, SourceVideo);
        if (SourceFrameRate > 0.0)
        {
            OutputValue.Metadata.Add(TEXT("frame_rate"), FormatMetadataDouble(SourceFrameRate));
        }
        if (SourceDurationSeconds > 0.0)
        {
            OutputValue.Metadata.Add(TEXT("duration_seconds"), FormatMetadataDouble(SourceDurationSeconds));
        }
        ExpectedWork = static_cast<float>(SourceDurationSeconds);

        FAIMediaActiveExecution Execution;
        Execution.RunId = RunId;
        Execution.JobId = JobId;
        Execution.WorkflowAsset = Cast<UAIMediaWorkflowAsset>(Node->GetOuter());
        Execution.Node = Node;
        Execution.Kind = EAIMediaExecutionKind::ExternalProcess;
        Execution.StartedSeconds = FPlatformTime::Seconds();
        Execution.InputValue = InputValue;
        Execution.OutputValue = OutputValue;
        Execution.OutputPath = OutputPath;
        Execution.ProgressFilePath = ProgressFilePath;
        Execution.ExpectedTotalWork = ExpectedWork;
        Execution.WorkingDirectory = OutputFolder;

        Execution.ProcessHandle = FPlatformProcess::CreateProc(*FFmpegExecutable, *Arguments, false, true, true, nullptr, 0, *OutputFolder, nullptr, nullptr);
        if (!Execution.ProcessHandle.IsValid())
        {
            FailNodeExecution(JobId, TEXT("Failed to launch FFmpeg decode process."));
            return;
        }

        ActiveExecutions.Add(MoveTemp(Execution));
        UpdateNodeProgress(JobId, EAIMediaNodeExecutionStatus::Running, 1.f, TEXT("Decoding Video"), TEXT("Launching FFmpeg decode"), FString(), OutputPath);
        return;
    }
}

void UAIMediaEditorSubsystem::UpdateActiveExecutions(float DeltaTime)
{
    const UAIMediaEditorSettings* Settings = GetDefault<UAIMediaEditorSettings>();
    const double NowSeconds = FPlatformTime::Seconds();
    struct FExecutionCompletion
    {
        FGuid JobId;
        bool bSucceeded = false;
        FAIMediaExecutionValue OutputValue;
        FString ErrorMessage;
        FString OutputPath;
    };
    TArray<FExecutionCompletion> Completions;

    for (FAIMediaActiveExecution& Execution : ActiveExecutions)
    {
        if (!Execution.Node.IsValid())
        {
            continue;
        }

        if (Execution.Kind == EAIMediaExecutionKind::Render)
        {
            if (Execution.Executor && Execution.Executor->IsRendering())
            {
                const float Progress = FMath::Clamp(Execution.Executor->GetStatusProgress() * 100.f, 0.f, 99.f);
                UpdateNodeProgress(Execution.JobId, EAIMediaNodeExecutionStatus::Running, Progress, TEXT("Rendering"), Execution.Executor->GetStatusMessage(), Execution.ErrorMessage, Execution.OutputPath);
            }
            else if (Execution.bCompleted)
            {
                Execution.OutputValue.FilePaths = CollectOutputFiles(Execution.OutputPath);
                Execution.OutputValue.DataType = Cast<UAIMediaRenderSequenceNode>(Execution.Node.Get()) ? EAIMediaDataType::FrameSequence : EAIMediaDataType::Image;
                if (Cast<UAIMediaRenderSequenceNode>(Execution.Node.Get()))
                {
                    if (const UAIMediaRenderNodeBase* RenderNode = Cast<UAIMediaRenderNodeBase>(Execution.Node.Get()))
                    {
                        const double SequenceFrameRate = QueryRenderSequenceFrameRate(RenderNode);
                        if (SequenceFrameRate > 0.0)
                        {
                            Execution.OutputValue.Metadata.Add(TEXT("frame_rate"), FormatMetadataDouble(SequenceFrameRate));
                        }
                    }
                    Execution.OutputValue.Metadata.Add(TEXT("frame_count"), LexToString(Execution.OutputValue.FilePaths.Num()));
                }
                if (!Execution.bSucceeded && Execution.ErrorMessage.IsEmpty())
                {
                    Execution.ErrorMessage = TEXT("Movie Render Queue execution failed.");
                }
                Completions.Add({Execution.JobId, Execution.bSucceeded, Execution.OutputValue, Execution.ErrorMessage, Execution.OutputPath});
            }
        }
        else if (Execution.Kind == EAIMediaExecutionKind::ComfyFetch)
        {
            if (Execution.HttpRequest.IsValid())
            {
                continue;
            }

            if ((NowSeconds - Execution.LastPollSeconds) < Settings->PollingIntervalSeconds)
            {
                const float Progress = FMath::Min(90.f, 5.f + static_cast<float>((NowSeconds - Execution.StartedSeconds) * 8.0));
                UpdateNodeProgress(Execution.JobId, EAIMediaNodeExecutionStatus::Running, Progress, TEXT("Polling"), TEXT("Polling ComfyUI history"), FString(), Execution.OutputPath);
                continue;
            }

            Execution.LastPollSeconds = NowSeconds;
            const FString BaseUrl = Settings->ComfyUIBaseUrl.EndsWith(TEXT("/")) ? Settings->ComfyUIBaseUrl.LeftChop(1) : Settings->ComfyUIBaseUrl;
            const FString PromptId = Execution.InputValue.Metadata.FindRef(TEXT("prompt_id"));

            TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
            Request->SetURL(FString::Printf(TEXT("%s/history/%s"), *BaseUrl, *PromptId));
            Request->SetVerb(TEXT("GET"));

            Execution.HttpRequest = Request;
            Request->OnProcessRequestComplete().BindLambda([this, PromptId](FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bConnectedSuccessfully)
            {
                FAIMediaActiveExecution* Active = ActiveExecutions.FindByPredicate([&PromptId](const FAIMediaActiveExecution& Candidate)
                {
                    return Candidate.InputValue.Metadata.FindRef(TEXT("prompt_id")) == PromptId && Candidate.Kind == EAIMediaExecutionKind::ComfyFetch;
                });

                if (!Active)
                {
                    return;
                }

                Active->HttpRequest.Reset();

                if (!bConnectedSuccessfully || !ResponsePtr.IsValid())
                {
                    Active->ErrorMessage = TEXT("Failed to query ComfyUI history.");
                    return;
                }

                TSharedPtr<FJsonObject> HistoryJson = ParseJsonObject(ResponsePtr->GetContentAsString());
                if (!HistoryJson.IsValid() || !HistoryJson->HasField(PromptId))
                {
                    return;
                }

                const TSharedPtr<FJsonObject> PromptResult = HistoryJson->GetObjectField(PromptId);
                if (!PromptResult.IsValid() || !PromptResult->HasField(TEXT("outputs")))
                {
                    return;
                }

                Active->OutputValue.DataType = EAIMediaDataType::Any;
                const FString LocalComfyOutput = GetDefault<UAIMediaEditorSettings>()->ComfyOutputDirectory.Path.IsEmpty()
                    ? FString()
                    : ResolveProjectRelativeDirectory(GetDefault<UAIMediaEditorSettings>()->ComfyOutputDirectory);
                const UAIMediaComfyNode* ActiveComfyNode = Cast<UAIMediaComfyNode>(Active->Node.Get());

                const TSharedPtr<FJsonObject> OutputsObject = PromptResult->GetObjectField(TEXT("outputs"));
                for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : OutputsObject->Values)
                {
                    const TSharedPtr<FJsonObject> NodeOutput = Pair.Value.IsValid() ? Pair.Value->AsObject() : nullptr;
                    if (!NodeOutput.IsValid())
                    {
                        continue;
                    }

                    if (NodeOutput->HasTypedField<EJson::Array>(TEXT("images")))
                    {
                        for (const TSharedPtr<FJsonValue>& ImageValue : NodeOutput->GetArrayField(TEXT("images")))
                        {
                            if (const TSharedPtr<FJsonObject> ImageObject = ImageValue->AsObject())
                            {
                                const FString Filename = ImageObject->GetStringField(TEXT("filename"));
                                const FString Subfolder = ImageObject->GetStringField(TEXT("subfolder"));
                                if (ActiveComfyNode && !ActiveComfyNode->ResultSubfolder.IsEmpty() && Subfolder != ActiveComfyNode->ResultSubfolder)
                                {
                                    continue;
                                }
                                if (!LocalComfyOutput.IsEmpty())
                                {
                                    Active->OutputValue.FilePaths.Add(LocalComfyOutput / Subfolder / Filename);
                                }
                            }
                        }
                        Active->OutputValue.DataType = Active->OutputValue.FilePaths.Num() > 1 ? EAIMediaDataType::FrameSequence : EAIMediaDataType::Image;
                    }
                }

                if (Active->OutputValue.FilePaths.IsEmpty())
                {
                    Active->ErrorMessage = TEXT("ComfyUI returned no local output files. Configure Comfy Output Directory in project settings.");
                    Active->bSucceeded = false;
                }
                else
                {
                    Active->bSucceeded = true;
                    Active->OutputPath = FPaths::GetPath(Active->OutputValue.FilePaths[0]);
                }

                Active->bCompleted = true;
            });

            Request->ProcessRequest();
        }
        else if (Execution.Kind == EAIMediaExecutionKind::ExternalProcess)
        {
            if (Execution.ProcessHandle.IsValid())
            {
                if ((NowSeconds - Execution.LastPollSeconds) < 0.25)
                {
                    continue;
                }

                Execution.LastPollSeconds = NowSeconds;

                int32 ReturnCode = 0;
                if (!FPlatformProcess::GetProcReturnCode(Execution.ProcessHandle, &ReturnCode))
                {
                    const float Progress = ParseFFmpegProgressPercent(Execution.ProgressFilePath, Execution.ExpectedTotalWork);
                    const float ReportedProgress = Progress > 0.f ? Progress : FMath::Min(95.f, static_cast<float>((NowSeconds - Execution.StartedSeconds) * 5.0));
                    const bool bShouldReportProgress =
                        Execution.LastReportedProgressPercent < 0.f
                        || FMath::Abs(ReportedProgress - Execution.LastReportedProgressPercent) >= 1.0f
                        || (NowSeconds - Execution.LastProgressUpdateSeconds) >= 0.25;

                    if (bShouldReportProgress)
                    {
                        Execution.LastReportedProgressPercent = ReportedProgress;
                        Execution.LastProgressUpdateSeconds = NowSeconds;

                        UpdateNodeProgress(
                            Execution.JobId,
                            EAIMediaNodeExecutionStatus::Running,
                            ReportedProgress,
                            Cast<UAIMediaMediaIONode>(Execution.Node.Get()) && Cast<UAIMediaMediaIONode>(Execution.Node.Get())->Operation == EAIMediaMediaIOOperation::EncodeVideo ? TEXT("Encoding Video") : TEXT("Decoding Video"),
                            TEXT("FFmpeg processing media"),
                            FString(),
                            Execution.OutputPath);
                    }
                }
                else
                {
                    if (Execution.ProcessHandle.IsValid())
                    {
                        FProcHandle ProcessHandle = Execution.ProcessHandle;
                        FPlatformProcess::CloseProc(ProcessHandle);
                        Execution.ProcessHandle.Reset();
                    }
                    if (Execution.ReadPipe || Execution.WritePipe)
                    {
                        FPlatformProcess::ClosePipe(Execution.ReadPipe, Execution.WritePipe);
                        Execution.ReadPipe = nullptr;
                        Execution.WritePipe = nullptr;
                    }

                    Execution.bCompleted = true;
                    Execution.bSucceeded = (ReturnCode == 0);
                    if (Execution.bSucceeded)
                    {
                        if (Cast<UAIMediaMediaIONode>(Execution.Node.Get()) && Cast<UAIMediaMediaIONode>(Execution.Node.Get())->Operation == EAIMediaMediaIOOperation::DecodeVideo)
                        {
                            Execution.OutputValue.FilePaths = CollectOutputFiles(Execution.OutputPath);
                            Execution.OutputValue.DataType = EAIMediaDataType::FrameSequence;
                            Execution.OutputValue.Metadata.Add(TEXT("frame_count"), LexToString(Execution.OutputValue.FilePaths.Num()));
                        }
                    }
                    else
                    {
                        FString ProcessOutput;
                        if (Execution.ReadPipe)
                        {
                            ProcessOutput = FPlatformProcess::ReadPipe(Execution.ReadPipe);
                        }
                        Execution.ErrorMessage = ProcessOutput.IsEmpty() ? TEXT("FFmpeg process failed.") : ProcessOutput;
                    }
                }
            }
        }
    }

    for (const FAIMediaActiveExecution& Execution : ActiveExecutions)
    {
        if (Execution.bCompleted)
        {
            Completions.Add({Execution.JobId, Execution.bSucceeded, Execution.OutputValue, Execution.ErrorMessage, Execution.OutputPath});
        }
    }

    Completions = Completions.FilterByPredicate([](const FExecutionCompletion& Completion)
    {
        return Completion.JobId.IsValid();
    });

    TSet<FGuid> SeenCompletions;
    for (const FExecutionCompletion& Completion : Completions)
    {
        if (SeenCompletions.Contains(Completion.JobId))
        {
            continue;
        }
        SeenCompletions.Add(Completion.JobId);

        if (Completion.bSucceeded)
        {
            UE_LOG(LogTemp, Warning, TEXT("[AIMedia][UpdateActiveExecutions] Completion job=%s path=%s dataType=%s"),
                *Completion.JobId.ToString(EGuidFormats::Digits),
                *Completion.OutputPath,
                *DescribeDataType(Completion.OutputValue.DataType));
            CompleteNodeExecution(Completion.JobId, true, Completion.OutputValue, FString(), Completion.OutputPath);
            RequestPreviewFileResume(Completion.OutputPath);
        }
        else
        {
            FailNodeExecution(Completion.JobId, Completion.ErrorMessage.IsEmpty() ? TEXT("Execution failed.") : Completion.ErrorMessage);
            RequestPreviewFileResume(Completion.OutputPath);
        }
    }
}

