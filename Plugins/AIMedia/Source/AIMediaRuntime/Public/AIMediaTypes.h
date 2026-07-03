#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "LevelSequence.h"
#include "UObject/SoftObjectPtr.h"
#include "AIMediaTypes.generated.h"

class UMoviePipelinePrimaryConfig;
class UWorld;

UENUM(BlueprintType)
enum class EAIMediaNodeExecutionStatus : uint8
{
    Idle,
    Queued,
    Running,
    Succeeded,
    Failed,
    Cancelled
};

UENUM(BlueprintType)
enum class EAIMediaDataType : uint8
{
    None,
    Any,
    Image,
    FrameSequence,
    Video,
    WorkflowTemplate,
    JobHandle,
    Metadata
};

UENUM(BlueprintType)
enum class EAIMediaPreviewMediaKind : uint8
{
    None,
    Image,
    FrameSequence,
    Video
};

UENUM(BlueprintType)
enum class EAIMediaRenderOutputMode : uint8
{
    StillImage,
    FrameSequence
};

UENUM(BlueprintType)
enum class EAIMediaImageFormat : uint8
{
    PNG,
    JPG,
    EXR
};

UENUM(BlueprintType)
enum class EAIMediaMediaIOOperation : uint8
{
    ImportImage,
    ImportSequence,
    ImportVideo,
    ExportImage,
    ExportSequence,
    EncodeVideo,
    DecodeVideo,
    PreviewMedia,
    SnapshotFrame
};

UENUM(BlueprintType)
enum class EAIMediaVideoContainerFormat : uint8
{
    MP4,
    M4V,
    MOV
};

UENUM(BlueprintType)
enum class EAIMediaVideoCodec : uint8
{
    H264,
    H265
};

UENUM(BlueprintType)
enum class EAIMediaEncoderPreset : uint8
{
    Fast,
    Medium,
    Slow
};

UENUM(BlueprintType)
enum class EAIMediaPixelFormat : uint8
{
    YUV420P,
    YUV422P,
    YUV444P
};

UENUM(BlueprintType)
enum class EAIMediaComfyOperation : uint8
{
    LoadWorkflow,
    OverrideParameters,
    SubmitJob,
    FetchResult
};

UENUM(BlueprintType)
enum class EAIMediaImageGenerationOperation : uint8
{
    TextToImage,
    ImageToImage
};

UENUM(BlueprintType)
enum class EAIMediaImageGenerationAspectRatio : uint8
{
    Square,
    Landscape3x2,
    Portrait2x3,
    Landscape16x9,
    Portrait9x16,
    Landscape4x3,
    Portrait3x4,
    Ultrawide21x9,
    Custom
};

UENUM(BlueprintType)
enum class EAIMediaImageGenerationModel : uint8
{
    ProjectDefault UMETA(DisplayName = "GPTimage2"),
    GPTimage2Pro UMETA(DisplayName = "GPTimage2Pro"),
    BananaPro UMETA(DisplayName = "bananaPro"),
    Banana2 UMETA(DisplayName = "banana2")
};

UENUM(BlueprintType)
enum class EAIMediaUtilityOperation : uint8
{
    CacheResult,
    PathMetadata,
    Preview,
    Compare
};

USTRUCT(BlueprintType)
struct AIMEDIARUNTIME_API FAIMediaNodeProgressInfo
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    EAIMediaNodeExecutionStatus Status = EAIMediaNodeExecutionStatus::Idle;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    float ProgressPercent = 0.f;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FString CurrentStage;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FString StatusText;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FString ErrorMessage;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FDateTime StartedAt;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FDateTime UpdatedAt;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FString OutputPath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FString PreviewFilePath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    EAIMediaPreviewMediaKind PreviewKind = EAIMediaPreviewMediaKind::None;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    TArray<FString> PreviewSequenceFiles;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    int32 PreviewFrameIndex = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FString SecondaryPreviewFilePath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    EAIMediaPreviewMediaKind SecondaryPreviewKind = EAIMediaPreviewMediaKind::None;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    TArray<FString> SecondaryPreviewSequenceFiles;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    int32 SecondaryPreviewFrameIndex = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Execution")
    FString PreviewPosterFilePath;
};

USTRUCT(BlueprintType)
struct AIMEDIARUNTIME_API FAIMediaNodeOutputSnapshot
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Output")
    EAIMediaDataType DataType = EAIMediaDataType::None;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Output")
    FString PrimaryPath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Output")
    TArray<FString> ResolvedFiles;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Output")
    EAIMediaPreviewMediaKind PreviewKind = EAIMediaPreviewMediaKind::None;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Output")
    FString PreviewPath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Output")
    FString PosterPath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Output")
    TMap<FString, FString> Metadata;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Output")
    bool bOutputReady = false;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Output")
    int32 Revision = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Output")
    FDateTime UpdatedAt;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Output")
    FString ErrorMessage;
};

USTRUCT(BlueprintType)
struct AIMEDIARUNTIME_API FAIMediaNodeViewState
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "View")
    int32 SelectedFrameIndex = 0;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "View")
    bool bHasCompareSplitRatio = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "View", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float CompareSplitRatio = 0.5f;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "View")
    FDateTime UpdatedAt;
};

USTRUCT(BlueprintType)
struct AIMEDIARUNTIME_API FAIMediaJob
{
    GENERATED_BODY()

    UPROPERTY()
    FGuid RunId;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FGuid JobId;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FGuid NodeId;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FString WorkflowPath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FString WorkflowName;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FString NodeTitle;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    EAIMediaNodeExecutionStatus Status = EAIMediaNodeExecutionStatus::Idle;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    float ProgressPercent = 0.f;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FString CurrentStage;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FString StatusText;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FString ErrorMessage;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FString OutputPath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FString PreviewFilePath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    EAIMediaPreviewMediaKind PreviewKind = EAIMediaPreviewMediaKind::None;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    TArray<FString> PreviewSequenceFiles;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    int32 PreviewFrameIndex = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FString SecondaryPreviewFilePath;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    EAIMediaPreviewMediaKind SecondaryPreviewKind = EAIMediaPreviewMediaKind::None;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    TArray<FString> SecondaryPreviewSequenceFiles;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    int32 SecondaryPreviewFrameIndex = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FDateTime StartedAt;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FDateTime UpdatedAt;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Job")
    FString PreviewPosterFilePath;
};

USTRUCT(BlueprintType)
struct AIMEDIARUNTIME_API FAIMediaExecutionValue
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Value")
    EAIMediaDataType DataType = EAIMediaDataType::None;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Value")
    TArray<FString> FilePaths;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Value")
    FString JsonPayload;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Value")
    TMap<FString, FString> Metadata;

    bool HasPayload() const
    {
        return !FilePaths.IsEmpty() || !JsonPayload.IsEmpty() || !Metadata.IsEmpty();
    }
};

USTRUCT(BlueprintType)
struct AIMEDIARUNTIME_API FAIMediaVideoEncodeSettings
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Video Encode")
    EAIMediaVideoContainerFormat ContainerFormat = EAIMediaVideoContainerFormat::MP4;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Video Encode")
    EAIMediaVideoCodec VideoCodec = EAIMediaVideoCodec::H264;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Video Encode", meta = (ClampMin = "1", UIMin = "1"))
    int32 FrameRate = 24;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Video Encode", meta = (ClampMin = "0", UIMin = "0", ClampMax = "51", UIMax = "51", DisplayName = "Quality (CRF)", ToolTip = "数值越小画质越高、文件越大；数值越大压缩越强。常用范围 16~24。"))
    int32 QualityCRF = 18;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Video Encode", AdvancedDisplay, meta = (ToolTip = "编码速度/压缩效率预设。Fast 更快，Slow 更省体积。"))
    EAIMediaEncoderPreset EncoderPreset = EAIMediaEncoderPreset::Medium;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Video Encode", AdvancedDisplay, meta = (ToolTip = "像素格式。YUV420P 兼容性最好，YUV444P 颜色细节更高。"))
    EAIMediaPixelFormat PixelFormat = EAIMediaPixelFormat::YUV420P;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Video Encode", AdvancedDisplay, meta = (DisplayName = "Overwrite Existing File"))
    bool bOverwriteOutput = true;
};

USTRUCT(BlueprintType)
struct AIMEDIARUNTIME_API FAIMediaRenderNodeSettings
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Render")
    TSoftObjectPtr<UWorld> TargetLevel;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Render")
    TSoftObjectPtr<ULevelSequence> TargetSequence;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Render")
    TSoftObjectPtr<UMoviePipelinePrimaryConfig> RenderPreset;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Render")
    EAIMediaRenderOutputMode OutputMode = EAIMediaRenderOutputMode::StillImage;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Render")
    EAIMediaImageFormat OutputFormat = EAIMediaImageFormat::PNG;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Render")
    bool bOverrideResolution = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Render", meta = (EditCondition = "bOverrideResolution"))
    FIntPoint OutputResolution = FIntPoint(1920, 1080);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Render")
    bool bOverrideFrameRange = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Render", meta = (EditCondition = "bOverrideFrameRange"))
    int32 CustomStartFrame = 0;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Render", meta = (EditCondition = "bOverrideFrameRange"))
    int32 CustomEndFrame = 100;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Render")
    FString FileNameFormat = TEXT("{sequence_name}/{frame_number}");
};
