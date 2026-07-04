#include "SAIMediaPreviewViewport.h"

#include "AIMediaEditorSubsystem.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Editor.h"
#include "Engine/Texture2D.h"
#include "FileMediaSource.h"
#include "Framework/Application/SlateApplication.h"
#include "ImageUtils.h"
#include "MediaPlayer.h"
#include "MediaTexture.h"
#include "Misc/Paths.h"
#include "Styling/CoreStyle.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleDefaults.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScaleBox.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

SLATE_IMPLEMENT_WIDGET(SAIMediaPreviewViewport)

void SAIMediaPreviewViewport::PrivateRegisterAttributes(FSlateAttributeInitializer&)
{
}

namespace
{
    constexpr double VideoPlaybackSafetySeconds = 1.0 / 30.0;

    void ReleasePreviewTexture(TStrongObjectPtr<UTexture2D>& TextureRef)
    {
        if (UTexture2D* Texture = TextureRef.Get())
        {
            Texture->RemoveFromRoot();
        }

        TextureRef.Reset();
    }

    void BindPreviewBrushToTexture(FSlateBrush& Brush, UTexture2D* Texture)
    {
        if (!Texture)
        {
            return;
        }

        Brush.SetResourceObject(Texture);
        Brush.ImageSize = FVector2D(FMath::Max(1, Texture->GetSizeX()), FMath::Max(1, Texture->GetSizeY()));
        Brush.DrawAs = ESlateBrushDrawType::Image;
    }

    FString FormatPlaybackTimespan(const FTimespan& InTimespan)
    {
        const int32 TotalSeconds = FMath::Max(0, static_cast<int32>(InTimespan.GetTotalSeconds()));
        const int32 Minutes = TotalSeconds / 60;
        const int32 Seconds = TotalSeconds % 60;
        return FString::Printf(TEXT("%02d:%02d"), Minutes, Seconds);
    }

    FTimespan GetSafePlaybackStartTime(const FTimespan& Duration)
    {
        if (Duration <= FTimespan::Zero())
        {
            return FTimespan::Zero();
        }

        const FTimespan Safety = FTimespan::FromSeconds(VideoPlaybackSafetySeconds);
        return Duration > Safety ? Safety : FTimespan::Zero();
    }

    FTimespan GetSafePlaybackResumeTime(const FTimespan& Duration)
    {
        if (Duration <= FTimespan::Zero())
        {
            return FTimespan::Zero();
        }

        const FTimespan Safety = FTimespan::FromSeconds(VideoPlaybackSafetySeconds);
        const FTimespan Resume = Duration - Safety;
        return Resume > FTimespan::Zero() ? Resume : FTimespan::Zero();
    }

    bool IsSelectableImageSet(const EAIMediaPreviewMediaKind PreviewKind, const TArray<FString>& SequenceFiles)
    {
        return (PreviewKind == EAIMediaPreviewMediaKind::FrameSequence
            || PreviewKind == EAIMediaPreviewMediaKind::Image)
            && SequenceFiles.Num() > 1;
    }

    bool IsImageGallery(const EAIMediaPreviewMediaKind PreviewKind, const TArray<FString>& SequenceFiles)
    {
        return PreviewKind == EAIMediaPreviewMediaKind::Image && SequenceFiles.Num() > 1;
    }

    const FButtonStyle* GetNavigationButtonStyle()
    {
        static const FSlateRoundedBoxBrush NormalBrush(
            FLinearColor(0.f, 0.f, 0.f, 0.42f),
            8.0f);
        static const FSlateRoundedBoxBrush HoveredBrush(
            FLinearColor(0.08f, 0.08f, 0.08f, 0.62f),
            8.0f);
        static const FSlateRoundedBoxBrush PressedBrush(
            FLinearColor(0.18f, 0.18f, 0.18f, 0.78f),
            8.0f);
        static const FButtonStyle Style = FButtonStyle()
            .SetNormal(NormalBrush)
            .SetHovered(HoveredBrush)
            .SetPressed(PressedBrush)
            .SetDisabled(NormalBrush)
            .SetNormalPadding(FMargin(0.f))
            .SetPressedPadding(FMargin(1.f, 1.f, 0.f, 0.f));
        return &Style;
    }
}

void SAIMediaPreviewViewport::Construct(const FArguments& InArgs)
{
    PreviewKindAttr = InArgs._PreviewKind;
    PreviewFilePathAttr = InArgs._PreviewFilePath;
    PreviewPosterFilePathAttr = InArgs._PreviewPosterFilePath;
    OutputPathAttr = InArgs._OutputPath;
    PreviewSequenceFilesAttr = InArgs._PreviewSequenceFiles;
    PreviewFrameIndexAttr = InArgs._PreviewFrameIndex;
    VideoFrameRateAttr = InArgs._VideoFrameRate;
    VideoDurationSecondsAttr = InArgs._VideoDurationSeconds;
    PreviewUpdatedAtAttr = InArgs._PreviewUpdatedAt;
    NodeIdAttr = InArgs._NodeId;
    OnPreviewFrameIndexChanged = InArgs._OnPreviewFrameIndexChanged;
    OnPreviewFrameIndexCommitted = InArgs._OnPreviewFrameIndexCommitted;
    PreviewHeight = InArgs._PreviewHeight;
    bShowCaption = InArgs._ShowCaption;
    bShowExpandButton = InArgs._ShowExpandButton;
    bShowPlaybackControls = InArgs._ShowPlaybackControls;
    bAutoPlay = InArgs._AutoPlay;
    bFrameSelectionOnly = InArgs._FrameSelectionOnly;
    CurrentSequenceFrameIndex = 0;
    CurrentVideoFrameIndex = FMath::Max(0, PreviewFrameIndexAttr.Get());
    CachedPreviewUpdatedAt = FDateTime::MinValue();
    SyncCurrentFrameIndexFromAttribute();

    SequenceTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this](float)
    {
        ApplyPendingNodeRefresh();
        TickSequencePlayback(FPlatformTime::Seconds());
        return true;
    }));

    ChildSlot
    [
        SNew(SVerticalBox)
        + SVerticalBox::Slot()
        .FillHeight(1.f)
        .HAlign(HAlign_Fill)
        .VAlign(VAlign_Fill)
        [
            SNew(SBorder)
            .Padding_Lambda([this]() { return bExpandedMode ? 8.f : 2.f; })
            .BorderImage(FAppStyle::GetBrush("Graph.Node.Body"))
            [
                SNew(SBox)
                .WidthOverride(this, &SAIMediaPreviewViewport::GetViewportWidth)
                .HeightOverride(this, &SAIMediaPreviewViewport::GetViewportHeight)
                [
                    SNew(SOverlay)
                    + SOverlay::Slot()
                    [
                        SNew(SScaleBox)
                        .Stretch(EStretch::ScaleToFit)
                        .StretchDirection(EStretchDirection::Both)
                        [
                            SNew(SImage)
                            .Visibility(this, &SAIMediaPreviewViewport::GetImageVisibility)
                            .Image(this, &SAIMediaPreviewViewport::GetCurrentPreviewBrush)
                            .RenderTransform(this, &SAIMediaPreviewViewport::GetPreviewImageRenderTransform)
                            .RenderTransformPivot(FVector2D(0.5f, 0.5f))
                        ]
                    ]
                    + SOverlay::Slot()
                    .HAlign(HAlign_Center)
                    .VAlign(VAlign_Center)
                    [
                        SNew(STextBlock)
                        .Visibility(this, &SAIMediaPreviewViewport::GetPlaceholderVisibility)
                        .Text(this, &SAIMediaPreviewViewport::GetPlaceholderText)
                        .Justification(ETextJustify::Center)
                        .AutoWrapText(true)
                    ]
                    + SOverlay::Slot()
                    .HAlign(HAlign_Left)
                    .VAlign(VAlign_Center)
                    .Padding(6.f, 0.f)
                    [
                        SNew(SBox)
                        .WidthOverride(44.f)
                        .HeightOverride(44.f)
                        [
                            SNew(SButton)
                            .Visibility(this, &SAIMediaPreviewViewport::GetSequenceStepControlsVisibility)
                            .ButtonStyle(GetNavigationButtonStyle())
                            .ContentPadding(FMargin(0.f))
                            .OnClicked(this, &SAIMediaPreviewViewport::HandlePreviousFrameClicked)
                            [
                                SNew(SBox)
                                .WidthOverride(44.f)
                                .HeightOverride(44.f)
                                .HAlign(HAlign_Center)
                                .VAlign(VAlign_Center)
                                [
                                    SNew(STextBlock)
                                    .Text(FText::FromString(TEXT("❮")))
                                    .Justification(ETextJustify::Center)
                                    .ColorAndOpacity(FLinearColor(1.f, 1.f, 1.f, 0.96f))
                                    .Font(FCoreStyle::GetDefaultFontStyle("Bold", 22))
                                ]
                            ]
                        ]
                    ]
                    + SOverlay::Slot()
                    .HAlign(HAlign_Right)
                    .VAlign(VAlign_Center)
                    .Padding(6.f, 0.f)
                    [
                        SNew(SBox)
                        .WidthOverride(44.f)
                        .HeightOverride(44.f)
                        [
                            SNew(SButton)
                            .Visibility(this, &SAIMediaPreviewViewport::GetSequenceStepControlsVisibility)
                            .ButtonStyle(GetNavigationButtonStyle())
                            .ContentPadding(FMargin(0.f))
                            .OnClicked(this, &SAIMediaPreviewViewport::HandleNextFrameClicked)
                            [
                                SNew(SBox)
                                .WidthOverride(44.f)
                                .HeightOverride(44.f)
                                .HAlign(HAlign_Center)
                                .VAlign(VAlign_Center)
                                [
                                    SNew(STextBlock)
                                    .Text(FText::FromString(TEXT("❯")))
                                    .Justification(ETextJustify::Center)
                                    .ColorAndOpacity(FLinearColor(1.f, 1.f, 1.f, 0.96f))
                                    .Font(FCoreStyle::GetDefaultFontStyle("Bold", 22))
                                ]
                            ]
                        ]
                    ]
                    + SOverlay::Slot()
                    .HAlign(HAlign_Center)
                    .VAlign(VAlign_Center)
                    [
                        SNew(SBorder)
                        .Visibility(this, &SAIMediaPreviewViewport::GetPlayButtonVisibility)
                        .Padding(FMargin(8.f, 4.f))
                        .BorderImage(FStyleDefaults::GetNoBrush())
                        [
                            SNew(STextBlock)
                            .Text(this, &SAIMediaPreviewViewport::GetPlayButtonText)
                            .ColorAndOpacity(FLinearColor::White)
                            .ShadowOffset(FVector2D(1.5f, 1.5f))
                            .ShadowColorAndOpacity(FLinearColor(0.f, 0.f, 0.f, 0.85f))
                            .Font(FAppStyle::GetFontStyle("NormalFont"))
                        ]
                    ]
                ]
            ]
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.f, 4.f, 0.f, 0.f)
        [
            SNew(SVerticalBox)
            .Visibility(this, &SAIMediaPreviewViewport::GetPlaybackControlsVisibility)
            + SVerticalBox::Slot()
            .AutoHeight()
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot()
                .AutoWidth()
                .Padding(0.f, 0.f, 6.f, 0.f)
                .VAlign(VAlign_Center)
                [
                    SNew(SButton)
                    .Visibility(this, &SAIMediaPreviewViewport::GetTransportButtonsVisibility)
                    .ButtonStyle(FAppStyle::Get(), "SimpleButton")
                    .ContentPadding(FMargin(8.f, 4.f))
                    .OnClicked(this, &SAIMediaPreviewViewport::HandleTogglePlaybackClicked)
                    [
                        SNew(STextBlock)
                        .Text(this, &SAIMediaPreviewViewport::GetTogglePlaybackText)
                    ]
                ]
                + SHorizontalBox::Slot()
                .AutoWidth()
                .Padding(0.f, 0.f, 6.f, 0.f)
                .VAlign(VAlign_Center)
                [
                    SNew(SButton)
                    .Visibility(this, &SAIMediaPreviewViewport::GetTransportButtonsVisibility)
                    .ButtonStyle(FAppStyle::Get(), "SimpleButton")
                    .ContentPadding(FMargin(8.f, 4.f))
                    .OnClicked(this, &SAIMediaPreviewViewport::HandleToggleLoopModeClicked)
                    [
                        SNew(STextBlock)
                        .Text(this, &SAIMediaPreviewViewport::GetLoopModeText)
                    ]
                ]
                + SHorizontalBox::Slot()
                .FillWidth(1.f)
                .VAlign(VAlign_Center)
                [
                    SNew(SSlider)
                    .IndentHandle(false)
                    .StepSize(0.001f)
                    .Value(this, &SAIMediaPreviewViewport::GetPlaybackSliderValue)
                    .OnValueChanged(this, &SAIMediaPreviewViewport::HandlePlaybackSliderChanged)
                    .OnMouseCaptureBegin(this, &SAIMediaPreviewViewport::HandlePlaybackSliderCaptureBegin)
                    .OnMouseCaptureEnd(this, &SAIMediaPreviewViewport::HandlePlaybackSliderCaptureEnd)
                ]
            ]
            + SVerticalBox::Slot()
            .AutoHeight()
            .Padding(0.f, 2.f, 0.f, 0.f)
            [
                SNew(STextBlock)
                .Text(this, &SAIMediaPreviewViewport::GetPlaybackStatusText)
                .ColorAndOpacity(FLinearColor(0.75f, 0.75f, 0.75f))
            ]
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.f, 4.f, 0.f, 0.f)
        [
            SNew(STextBlock)
            .Visibility_Lambda([this]()
            {
                return bShowCaption ? EVisibility::Visible : EVisibility::Collapsed;
            })
            .Text(this, &SAIMediaPreviewViewport::GetCaptionText)
            .AutoWrapText(true)
        ]
    ];

    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video)
    {
        EnsureVideoPlaybackObject();
    }

    if (GEditor)
    {
        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            PreviewFileReleaseHandle = Subsystem->OnPreviewFileReleaseRequested().AddSP(this, &SAIMediaPreviewViewport::HandlePreviewFileReleaseRequested);
            PreviewFileResumeHandle = Subsystem->OnPreviewFileResumeRequested().AddSP(this, &SAIMediaPreviewViewport::HandlePreviewFileResumeRequested);
            NodeRefreshHandle = Subsystem->OnNodeRefreshRequested().AddSP(this, &SAIMediaPreviewViewport::HandleNodeRefreshRequested);
        }
    }

    if (bAutoPlay)
    {
        StartPlayback();
    }
}

FOptionalSize SAIMediaPreviewViewport::GetViewportWidth() const
{
    if (bExpandedMode)
    {
        return FOptionalSize();
    }

    return GetCompactViewportWidth();
}

FOptionalSize SAIMediaPreviewViewport::GetViewportHeight() const
{
    if (bExpandedMode)
    {
        return FOptionalSize();
    }

    RefreshStaticPreviewTexture();
    const float Width = GetCompactViewportWidth();
    const FVector2D ImageSize = PreviewBrush.ImageSize;
    if (ImageSize.X > 1.f && ImageSize.Y > 1.f)
    {
        return FMath::Clamp((Width * ImageSize.Y) / ImageSize.X, 72.f, 220.f);
    }

    return PreviewHeight;
}

float SAIMediaPreviewViewport::GetCompactViewportWidth() const
{
    return 150.f;
}

SAIMediaPreviewViewport::~SAIMediaPreviewViewport()
{
    if (GEditor)
    {
        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            if (PreviewFileReleaseHandle.IsValid())
            {
                Subsystem->OnPreviewFileReleaseRequested().Remove(PreviewFileReleaseHandle);
            }
            if (PreviewFileResumeHandle.IsValid())
            {
                Subsystem->OnPreviewFileResumeRequested().Remove(PreviewFileResumeHandle);
            }
            if (NodeRefreshHandle.IsValid())
            {
                Subsystem->OnNodeRefreshRequested().Remove(NodeRefreshHandle);
            }
        }
    }

    if (SequenceTickerHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(SequenceTickerHandle);
    }

    StopPlayback();
    ReleaseVideoResources();
}

FReply SAIMediaPreviewViewport::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (bExpandedMode && CanUseZoomPan() && MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton && ExpandedPreviewZoom > 1.0f)
    {
        bIsPanningPreview = true;
        LastPreviewPanScreenPosition = MouseEvent.GetScreenSpacePosition();
        return FReply::Handled().CaptureMouse(AsShared());
    }

    if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
    {
        return SCompoundWidget::OnMouseButtonDown(MyGeometry, MouseEvent);
    }

    if (bFrameSelectionOnly)
    {
        return SCompoundWidget::OnMouseButtonDown(MyGeometry, MouseEvent);
    }

    if (!CanPlay())
    {
        return SCompoundWidget::OnMouseButtonDown(MyGeometry, MouseEvent);
    }

    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video)
    {
        if (IsPlaying())
        {
            StopPlayback();
        }
        else
        {
            StartPlayback();
        }
        return FReply::Handled();
    }

    if (bExpandedMode && CanPlay())
    {
        if (IsPlaying())
        {
            StopPlayback();
        }
        else
        {
            StartPlayback();
        }
        return FReply::Handled();
    }

    if (!bExpandedMode && IsPlaying())
    {
        StopPlayback();
        return FReply::Handled();
    }

    return HandlePlayClicked();
}

FReply SAIMediaPreviewViewport::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (bIsPanningPreview && MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
    {
        bIsPanningPreview = false;
        return FReply::Handled().ReleaseMouseCapture();
    }

    return SCompoundWidget::OnMouseButtonUp(MyGeometry, MouseEvent);
}

FReply SAIMediaPreviewViewport::OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton && !bExpandedMode)
    {
        OpenExpandedPreviewWindow();
        return FReply::Handled();
    }

    return FReply::Unhandled();
}

FReply SAIMediaPreviewViewport::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (bIsPanningPreview && bExpandedMode && CanUseZoomPan())
    {
        const FVector2D CurrentScreenPosition = MouseEvent.GetScreenSpacePosition();
        ExpandedPreviewPan += CurrentScreenPosition - LastPreviewPanScreenPosition;
        LastPreviewPanScreenPosition = CurrentScreenPosition;
        return FReply::Handled();
    }

    return SCompoundWidget::OnMouseMove(MyGeometry, MouseEvent);
}

FReply SAIMediaPreviewViewport::OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (!bExpandedMode || !CanUseZoomPan())
    {
        return SCompoundWidget::OnMouseWheel(MyGeometry, MouseEvent);
    }

    const float OldZoom = ExpandedPreviewZoom;
    const float ZoomDelta = MouseEvent.GetWheelDelta() > 0.f ? 1.15f : (1.f / 1.15f);
    ExpandedPreviewZoom = FMath::Clamp(ExpandedPreviewZoom * ZoomDelta, 1.0f, 8.0f);

    if (FMath::IsNearlyEqual(ExpandedPreviewZoom, 1.0f))
    {
        ResetZoomPan();
    }
    else if (!FMath::IsNearlyEqual(OldZoom, ExpandedPreviewZoom))
    {
        const FVector2D LocalCursor = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
        const FVector2D ViewportCenter = MyGeometry.GetLocalSize() * 0.5f;
        const FVector2D CursorOffset = LocalCursor - ViewportCenter;
        ExpandedPreviewPan -= CursorOffset * (ExpandedPreviewZoom / OldZoom - 1.0f);
    }

    return FReply::Handled();
}

void SAIMediaPreviewViewport::OnMouseEnter(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    SCompoundWidget::OnMouseEnter(MyGeometry, MouseEvent);

    if (bFrameSelectionOnly)
    {
        return;
    }

    if (!bExpandedMode && CanPlay() && !IsPlaying())
    {
        StartPlayback();
    }
}

void SAIMediaPreviewViewport::OnMouseLeave(const FPointerEvent& MouseEvent)
{
    SCompoundWidget::OnMouseLeave(MouseEvent);

    if (bFrameSelectionOnly)
    {
        return;
    }

    if (!bExpandedMode && IsPlaying())
    {
        StopPlayback();
    }
}

void SAIMediaPreviewViewport::TickSequencePlayback(double CurrentTime)
{
    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video)
    {
        EnsureVideoPlaybackObject();
        if (!VideoSession.IsValid() || !VideoSession->MediaPlayer.IsValid())
        {
            return;
        }

        if (bFrameSelectionOnly)
        {
            SyncVideoPreviewBrush();
            Invalidate(EInvalidateWidgetReason::Paint);
            return;
        }

        if (VideoSession->PendingPosterRefreshAttempts > 0 && CurrentTime >= VideoSession->NextPosterRefreshAttemptSeconds)
        {
            VideoSession->CachedVideoSourcePath.Reset();
            VideoSession->FileMediaSource.Reset();
            VideoSession->bVideoPosterFramePrepared = false;
            EnsureVideoPlaybackObject();
            if (VideoSession->MediaPlayer.IsValid() && VideoSession->FileMediaSource.IsValid())
            {
                VideoSession->MediaPlayer->Close();
                VideoSession->MediaPlayer->OpenSource(VideoSession->FileMediaSource.Get());
            }

            --VideoSession->PendingPosterRefreshAttempts;
            VideoSession->NextPosterRefreshAttemptSeconds = CurrentTime + 0.2;
        }

        FTimespan Duration = FTimespan::Zero();
        FTimespan CurrentTimeSpan = FTimespan::Zero();
        if (VideoSession->MediaPlayer->IsReady())
        {
            Duration = VideoSession->MediaPlayer->GetDuration();
            CurrentTimeSpan = VideoSession->MediaPlayer->GetTime();

            if (VideoSession->bPendingPlayOnMediaOpen)
            {
                VideoSession->bPendingPlayOnMediaOpen = false;
                VideoSession->bPendingPlayAfterSeek = false;
                VideoSession->bVideoPosterFramePrepared = true;

                if (Duration > FTimespan::Zero() && CurrentTimeSpan >= GetSafePlaybackResumeTime(Duration))
                {
                    VideoSession->MediaPlayer->Seek(GetSafePlaybackStartTime(Duration));
                }
                VideoSession->MediaPlayer->Play();
            }
            else if (VideoSession->bPendingPlayAfterSeek)
            {
                VideoSession->bPendingPlayAfterSeek = false;
                VideoSession->bVideoPosterFramePrepared = true;
                VideoSession->MediaPlayer->Play();
            }
            else if (!VideoSession->bVideoPlaybackRequested && !VideoSession->bVideoPosterFramePrepared)
            {
                VideoSession->MediaPlayer->Seek(GetSafePlaybackStartTime(Duration));
                VideoSession->MediaPlayer->Play();
                VideoSession->MediaPlayer->Pause();
                VideoSession->bVideoPosterFramePrepared = true;
                VideoSession->PendingPosterRefreshAttempts = 0;
            }

            if (VideoSession->bVideoPlaybackRequested || VideoSession->bVideoPosterFramePrepared)
            {
                SyncVideoPreviewBrush();
                Invalidate(EInvalidateWidgetReason::Paint);
            }
        }
        else if (VideoSession->bPendingPlayOnMediaOpen || !VideoSession->bVideoPosterFramePrepared)
        {
            Invalidate(EInvalidateWidgetReason::Paint);
        }

        if (VideoSession->MediaPlayer->IsReady() && VideoSession->bVideoPlaybackRequested && !bLoopPlayback && !VideoSession->MediaPlayer->IsPlaying())
        {
            if (Duration > FTimespan::Zero() && CurrentTimeSpan >= GetSafePlaybackResumeTime(Duration))
            {
                VideoSession->bVideoPlaybackRequested = false;
                VideoSession->bVideoPosterFramePrepared = true;
                VideoSession->MediaPlayer->Pause();
                VideoSession->MediaPlayer->Seek(GetSafePlaybackResumeTime(Duration));
            }
        }
        return;
    }

    if (!bIsSequencePlaying || PreviewKindAttr.Get() != EAIMediaPreviewMediaKind::FrameSequence)
    {
        SyncCurrentFrameIndexFromAttribute();
        return;
    }

    if ((CurrentTime - LastSequenceFrameAdvanceSeconds) < (1.0 / 12.0))
    {
        return;
    }

    LastSequenceFrameAdvanceSeconds = CurrentTime;
    AdvanceSequenceFrame();
}

void SAIMediaPreviewViewport::RefreshStaticPreviewTexture() const
{
    SyncPreviewUpdateState();
    const EAIMediaPreviewMediaKind PreviewKind = PreviewKindAttr.Get();
    if (PreviewKind != EAIMediaPreviewMediaKind::Video && VideoSession.IsValid())
    {
        ResetVideoPlayback();
        ReleaseVideoResources();
        CachedVideoPosterPath.Reset();
        ReleasePreviewTexture(VideoPosterTexture);
        PreviewBrush.SetResourceObject(nullptr);
        PreviewBrush.ImageSize = FVector2D::ZeroVector;
    }

    if (PreviewKind == EAIMediaPreviewMediaKind::FrameSequence
        || (PreviewKind == EAIMediaPreviewMediaKind::Image && PreviewSequenceFilesAttr.Get().Num() > 1))
    {
        SyncCurrentFrameIndexFromAttribute();
        EnsureSequenceFrameLoaded();
        return;
    }

    if (PreviewKind == EAIMediaPreviewMediaKind::Video)
    {
        if (bPreviewFileExternallyReleased)
        {
            SyncVideoPreviewBrush();
            return;
        }

        EnsureVideoPlaybackObject();
        SyncVideoPreviewBrush();
        return;
    }

    const FString DesiredPath = PreviewFilePathAttr.Get();
    if (DesiredPath == CachedStaticPreviewPath)
    {
        if (StaticPreviewTexture.IsValid())
        {
            if (PreviewBrush.GetResourceObject() != StaticPreviewTexture.Get())
            {
                BindPreviewBrushToTexture(PreviewBrush, StaticPreviewTexture.Get());
            }
            return;
        }

        if (bStaticPreviewLoadAttempted && !FPaths::FileExists(DesiredPath))
        {
            return;
        }
    }

    if (DesiredPath.IsEmpty() || !FPaths::FileExists(DesiredPath))
    {
        CachedStaticPreviewPath = DesiredPath;
        ReleasePreviewTexture(StaticPreviewTexture);
        PreviewBrush.SetResourceObject(nullptr);
        PreviewBrush.ImageSize = FVector2D::ZeroVector;
        return;
    }

    if (UTexture2D* Texture = FImageUtils::ImportFileAsTexture2D(DesiredPath))
    {
        Texture->AddToRoot();
        CachedStaticPreviewPath = DesiredPath;
        ReleasePreviewTexture(StaticPreviewTexture);
        StaticPreviewTexture.Reset(Texture);
        BindPreviewBrushToTexture(PreviewBrush, Texture);
        bStaticPreviewLoadAttempted = true;
    }
}

void SAIMediaPreviewViewport::SyncPreviewUpdateState() const
{
    const FDateTime UpdatedAt = PreviewUpdatedAtAttr.Get();
    if (UpdatedAt != CachedPreviewUpdatedAt)
    {
        CachedPreviewUpdatedAt = UpdatedAt;
        InvalidatePreviewCache();
    }
}

void SAIMediaPreviewViewport::InvalidatePreviewCache() const
{
    bStaticPreviewLoadAttempted = false;
    bSequencePreviewLoadAttempted = false;
    bVideoPosterLoadAttempted = false;
    LastSyncedPreviewFrameIndex = INDEX_NONE;
    CachedStaticPreviewPath.Reset();
    CachedSequenceFramePath.Reset();
    CachedVideoPosterPath.Reset();
    if (VideoSession.IsValid())
    {
        VideoSession->CachedVideoSourcePath.Reset();
    }
    ReleasePreviewTexture(StaticPreviewTexture);
    ReleasePreviewTexture(SequencePreviewTexture);
    ReleasePreviewTexture(VideoPosterTexture);
    PreviewBrush.SetResourceObject(nullptr);
    PreviewBrush.ImageSize = FVector2D::ZeroVector;
    ResetVideoPlayback();
    ReleaseVideoResources();
}

void SAIMediaPreviewViewport::EnsureSequenceFrameLoaded() const
{
    const TArray<FString> SequenceFiles = PreviewSequenceFilesAttr.Get();
    if (SequenceFiles.IsEmpty())
    {
        return;
    }

    const FString PosterPath = PreviewPosterFilePathAttr.Get();
    if (bFrameSelectionOnly && !bIsScrubbingPlayback && !PosterPath.IsEmpty())
    {
        EnsureVideoPosterTexture();
        if (VideoPosterTexture.IsValid())
        {
            PreviewBrush.SetResourceObject(VideoPosterTexture.Get());
            PreviewBrush.ImageSize = FVector2D(
                FMath::Max(1, VideoPosterTexture->GetSizeX()),
                FMath::Max(1, VideoPosterTexture->GetSizeY()));
            PreviewBrush.DrawAs = ESlateBrushDrawType::Image;
            return;
        }
    }

    const int32 SafeIndex = FMath::Clamp(CurrentSequenceFrameIndex, 0, SequenceFiles.Num() - 1);
    const FString DesiredFramePath = SequenceFiles[SafeIndex];
    if (DesiredFramePath == CachedSequenceFramePath)
    {
        if (SequencePreviewTexture.IsValid())
        {
            if (PreviewBrush.GetResourceObject() != SequencePreviewTexture.Get())
            {
                BindPreviewBrushToTexture(PreviewBrush, SequencePreviewTexture.Get());
            }
            return;
        }

        if (bSequencePreviewLoadAttempted && !FPaths::FileExists(DesiredFramePath))
        {
            return;
        }
    }

    if (DesiredFramePath.IsEmpty() || !FPaths::FileExists(DesiredFramePath))
    {
        CachedSequenceFramePath = DesiredFramePath;
        ReleasePreviewTexture(SequencePreviewTexture);
        PreviewBrush.SetResourceObject(nullptr);
        PreviewBrush.ImageSize = FVector2D::ZeroVector;
        return;
    }

    if (UTexture2D* Texture = FImageUtils::ImportFileAsTexture2D(DesiredFramePath))
    {
        Texture->AddToRoot();
        CachedSequenceFramePath = DesiredFramePath;
        ReleasePreviewTexture(SequencePreviewTexture);
        SequencePreviewTexture.Reset(Texture);
        BindPreviewBrushToTexture(PreviewBrush, Texture);
        bSequencePreviewLoadAttempted = true;
    }
}

void SAIMediaPreviewViewport::SyncCurrentFrameIndexFromAttribute() const
{
    const bool bUsesSelectableImageSet = IsSelectableImageSet(PreviewKindAttr.Get(), PreviewSequenceFilesAttr.Get());
    if (bIsSequencePlaying || bIsScrubbingSequence || !bUsesSelectableImageSet)
    {
        return;
    }

    const TArray<FString> SequenceFiles = PreviewSequenceFilesAttr.Get();
    if (SequenceFiles.IsEmpty())
    {
        CurrentSequenceFrameIndex = 0;
        LastSyncedPreviewFrameIndex = INDEX_NONE;
        return;
    }

    const int32 DesiredFrameIndex = FMath::Clamp(PreviewFrameIndexAttr.Get(), 0, SequenceFiles.Num() - 1);
    if (LastSyncedPreviewFrameIndex == INDEX_NONE || LastSyncedPreviewFrameIndex != DesiredFrameIndex)
    {
        CurrentSequenceFrameIndex = DesiredFrameIndex;
        LastSyncedPreviewFrameIndex = DesiredFrameIndex;
        return;
    }

    CurrentSequenceFrameIndex = FMath::Clamp(CurrentSequenceFrameIndex, 0, SequenceFiles.Num() - 1);
}

void SAIMediaPreviewViewport::EnsureVideoPlaybackObject() const
{
    if (bPreviewFileExternallyReleased)
    {
        return;
    }

    const FString VideoPath = PreviewFilePathAttr.Get();
    if (VideoPath.IsEmpty() || !FPaths::FileExists(VideoPath))
    {
        return;
    }

    if (!VideoSession.IsValid())
    {
        VideoSession = MakeShared<FAIMediaPreviewVideoSession>();
    }

    if (!VideoSession->MediaPlayer.IsValid())
    {
        if (UMediaPlayer* NewPlayer = NewObject<UMediaPlayer>(GetTransientPackage(), NAME_None, RF_Transient))
        {
            NewPlayer->AddToRoot();
            NewPlayer->PlayOnOpen = false;
            NewPlayer->SetLooping(bLoopPlayback);
            VideoSession->MediaPlayer.Reset(NewPlayer);
        }
    }

    if (!VideoSession->MediaTexture.IsValid() && VideoSession->MediaPlayer.IsValid())
    {
        if (UMediaTexture* NewTexture = NewObject<UMediaTexture>(GetTransientPackage(), NAME_None, RF_Transient))
        {
            NewTexture->AddToRoot();
            NewTexture->SetMediaPlayer(VideoSession->MediaPlayer.Get());
            NewTexture->UpdateResource();
            VideoSession->MediaTexture.Reset(NewTexture);
        }
    }

    if (!VideoSession->FileMediaSource.IsValid())
    {
        if (UFileMediaSource* Source = NewObject<UFileMediaSource>(GetTransientPackage(), NAME_None, RF_Transient))
        {
            Source->AddToRoot();
            Source->SetFilePath(VideoPath);
            VideoSession->FileMediaSource.Reset(Source);
        }
    }

    if (VideoSession->FileMediaSource.IsValid() && VideoSession->CachedVideoSourcePath != VideoPath)
    {
        VideoSession->FileMediaSource->SetFilePath(VideoPath);
        VideoSession->CachedVideoSourcePath = VideoPath;
        VideoSession->bVideoPosterFramePrepared = false;
        VideoSession->bSelectionFrameOpenRequested = false;
        if (VideoSession->MediaPlayer.IsValid())
        {
            VideoSession->bPendingPlayOnMediaOpen = false;
            VideoSession->bPendingPlayAfterSeek = false;
            VideoSession->bVideoPlaybackRequested = false;
            VideoSession->MediaPlayer->Close();
        }
    }

    if (bFrameSelectionOnly && VideoSession->MediaPlayer.IsValid() && VideoSession->FileMediaSource.IsValid())
    {
        const int32 TotalFrames = GetResolvedVideoTotalFrames();
        const int32 TargetFrameIndex = FMath::Clamp(PreviewFrameIndexAttr.Get(), 0, FMath::Max(0, TotalFrames - 1));
        CurrentVideoFrameIndex = TargetFrameIndex;

        if (!VideoSession->MediaPlayer->IsReady())
        {
            if (!VideoSession->bSelectionFrameOpenRequested)
            {
                VideoSession->bSelectionFrameOpenRequested = true;
                VideoSession->MediaPlayer->OpenSource(VideoSession->FileMediaSource.Get());
            }
        }
        else
        {
            VideoSession->bSelectionFrameOpenRequested = false;
            if (VideoSession->LastSelectionPreviewFrameIndex != TargetFrameIndex)
            {
                const double FrameRate = GetResolvedVideoFrameRate();
                const double TargetSeconds = FrameRate > 0.0
                    ? static_cast<double>(TargetFrameIndex) / FrameRate
                    : 0.0;
                VideoSession->MediaPlayer->Seek(FTimespan::FromSeconds(FMath::Max(0.0, TargetSeconds)));
                VideoSession->MediaPlayer->Pause();
                VideoSession->LastSelectionPreviewFrameIndex = TargetFrameIndex;
            }
            VideoSession->bVideoPlaybackRequested = false;
            VideoSession->bPendingPlayOnMediaOpen = false;
            VideoSession->bPendingPlayAfterSeek = false;
            VideoSession->bVideoPosterFramePrepared = true;
        }
    }

    SyncVideoPreviewBrush();
}

void SAIMediaPreviewViewport::EnsureVideoPosterTexture() const
{
    const FString PosterPath = PreviewPosterFilePathAttr.Get();
    if (PosterPath.IsEmpty() || !FPaths::FileExists(PosterPath))
    {
        CachedVideoPosterPath = PosterPath;
        ReleasePreviewTexture(VideoPosterTexture);
        bVideoPosterLoadAttempted = false;
        return;
    }

    if (PosterPath == CachedVideoPosterPath)
    {
        if (VideoPosterTexture.IsValid() || (bVideoPosterLoadAttempted && !FPaths::FileExists(PosterPath)))
        {
            return;
        }
    }

    CachedVideoPosterPath = PosterPath;
    ReleasePreviewTexture(VideoPosterTexture);
    bVideoPosterLoadAttempted = true;

    if (UTexture2D* Texture = FImageUtils::ImportFileAsTexture2D(PosterPath))
    {
        Texture->AddToRoot();
        VideoPosterTexture.Reset(Texture);
    }
}

void SAIMediaPreviewViewport::SyncVideoPreviewBrush() const
{
    EnsureVideoPosterTexture();
    if (bFrameSelectionOnly && !bIsScrubbingPlayback && VideoPosterTexture.IsValid())
    {
        PreviewBrush.SetResourceObject(VideoPosterTexture.Get());
        PreviewBrush.ImageSize = FVector2D(FMath::Max(1, VideoPosterTexture->GetSizeX()), FMath::Max(1, VideoPosterTexture->GetSizeY()));
        PreviewBrush.DrawAs = ESlateBrushDrawType::Image;
        return;
    }

    const bool bHasLiveVideoFrame = VideoSession.IsValid()
        && VideoSession->MediaTexture.IsValid()
        && VideoSession->MediaPlayer.IsValid()
        && VideoSession->MediaPlayer->IsReady()
        && (VideoSession->bVideoPlaybackRequested || VideoSession->bVideoPosterFramePrepared || VideoSession->MediaPlayer->IsPlaying());
    if (bHasLiveVideoFrame)
    {
        PreviewBrush.SetResourceObject(VideoSession->MediaTexture.Get());
        PreviewBrush.ImageSize = FVector2D(1920.f, 1080.f);
        PreviewBrush.DrawAs = ESlateBrushDrawType::Image;
    }
    else if (VideoPosterTexture.IsValid())
    {
        PreviewBrush.SetResourceObject(VideoPosterTexture.Get());
        PreviewBrush.ImageSize = FVector2D(FMath::Max(1, VideoPosterTexture->GetSizeX()), FMath::Max(1, VideoPosterTexture->GetSizeY()));
        PreviewBrush.DrawAs = ESlateBrushDrawType::Image;
    }
    else
    {
        PreviewBrush.SetResourceObject(nullptr);
        PreviewBrush.ImageSize = FVector2D::ZeroVector;
    }
}

void SAIMediaPreviewViewport::OpenExpandedPreviewWindow() const
{
    if (ExpandedWindow.IsValid())
    {
        if (TSharedPtr<SWindow> ExistingWindow = ExpandedWindow.Pin())
        {
            ExistingWindow->Restore();
            ExistingWindow->FlashWindow();
            ExistingWindow->BringToFront(true);
            return;
        }

        ExpandedWindow.Reset();
        ExpandedViewport.Reset();
    }

    TSharedRef<SWindow> Window = SNew(SWindow)
        .Title(FText::FromString(TEXT("AI Media Preview")))
        .ClientSize(FVector2D(960.f, 640.f))
        .SupportsMaximize(true)
        .SupportsMinimize(true);

    TSharedRef<SAIMediaPreviewViewport> ExpandedWidget =
        SNew(SAIMediaPreviewViewport)
        .PreviewHeight(560.f)
        .ShowCaption(true)
        .ShowExpandButton(false)
        .ShowPlaybackControls(true)
        .AutoPlay(false)
        .FrameSelectionOnly(bFrameSelectionOnly)
        .PreviewKind(PreviewKindAttr)
        .PreviewFilePath(PreviewFilePathAttr)
        .PreviewPosterFilePath(PreviewPosterFilePathAttr)
        .OutputPath(OutputPathAttr)
        .PreviewSequenceFiles(PreviewSequenceFilesAttr)
        .PreviewFrameIndex(PreviewFrameIndexAttr)
        .VideoFrameRate(VideoFrameRateAttr)
        .VideoDurationSeconds(VideoDurationSecondsAttr)
        .PreviewUpdatedAt(PreviewUpdatedAtAttr)
        .NodeId(NodeIdAttr)
        .OnPreviewFrameIndexChanged(OnPreviewFrameIndexChanged)
        .OnPreviewFrameIndexCommitted(OnPreviewFrameIndexCommitted);

    ExpandedWidget->bExpandedMode = true;
    ExpandedWidget->bLoopPlayback = bLoopPlayback;
    ExpandedWidget->VideoSession = VideoSession;
    ExpandedWidget->ResetZoomPan();
    ExpandedViewport = ExpandedWidget;
    ExpandedWindow = Window;
    Window->SetOnWindowClosed(FOnWindowClosed::CreateSP(this, &SAIMediaPreviewViewport::HandleExpandedWindowClosed));

    Window->SetContent(
        SNew(SVerticalBox)
        + SVerticalBox::Slot()
        .FillHeight(1.f)
        .Padding(8.f)
        [
            ExpandedWidget
        ]);

    if (TSharedPtr<SWindow> ParentWindow = FSlateApplication::Get().GetActiveTopLevelWindow())
    {
        FSlateApplication::Get().AddWindowAsNativeChild(Window, ParentWindow.ToSharedRef(), true);
    }
    else
    {
        FSlateApplication::Get().AddWindow(Window, true);
    }
}

void SAIMediaPreviewViewport::HandleExpandedWindowClosed(const TSharedRef<SWindow>& ClosedWindow) const
{
    if (ExpandedWindow.IsValid() && ExpandedWindow.Pin() != ClosedWindow)
    {
        return;
    }

    if (TSharedPtr<SAIMediaPreviewViewport> ExpandedWidget = ExpandedViewport.Pin())
    {
        ExpandedWidget->StopPlayback();
        if (ExpandedWidget->PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video)
        {
            ExpandedWidget->ResetVideoPlayback();
            ExpandedWidget->SyncVideoPreviewBrush();
        }
    }

    StopPlayback();
    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video)
    {
        ResetVideoPlayback();
        SyncVideoPreviewBrush();
    }

    ExpandedViewport.Reset();
    ExpandedWindow.Reset();
    const_cast<SAIMediaPreviewViewport*>(this)->Invalidate(EInvalidateWidgetReason::Paint);
}

void SAIMediaPreviewViewport::ResetVideoPlayback() const
{
    if (VideoSession.IsValid() && VideoSession->MediaPlayer.IsValid())
    {
        VideoSession->MediaPlayer->Close();
    }
    if (VideoSession.IsValid())
    {
        VideoSession->ResetPlaybackState();
    }
}

void SAIMediaPreviewViewport::ReleaseVideoResources() const
{
    VideoSession.Reset();
}

bool SAIMediaPreviewViewport::IsPreviewingFile(const FString& FilePath) const
{
    if (FilePath.IsEmpty())
    {
        return false;
    }

    const bool bMatchesDisplayedPreview =
        PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video
        && !PreviewFilePathAttr.Get().IsEmpty()
        && FPaths::IsSamePath(PreviewFilePathAttr.Get(), FilePath);

    const bool bMatchesLiveSession =
        VideoSession.IsValid()
        && !VideoSession->CachedVideoSourcePath.IsEmpty()
        && FPaths::IsSamePath(VideoSession->CachedVideoSourcePath, FilePath);

    return bMatchesDisplayedPreview || bMatchesLiveSession;
}

void SAIMediaPreviewViewport::HandlePreviewFileReleaseRequested(const FString& FilePath) const
{
    if (!IsPreviewingFile(FilePath))
    {
        return;
    }

    bPreviewFileExternallyReleased = true;
    StopPlayback();
    ResetVideoPlayback();
    if (VideoSession.IsValid())
    {
        VideoSession->CachedVideoSourcePath.Reset();
        VideoSession->ReleaseResources();
    }
    ReleaseVideoResources();
    PreviewBrush.SetResourceObject(nullptr);
}

void SAIMediaPreviewViewport::HandlePreviewFileResumeRequested(const FString& FilePath) const
{
    if (!IsPreviewingFile(FilePath))
    {
        return;
    }

    bPreviewFileExternallyReleased = false;
    if (VideoSession.IsValid())
    {
        VideoSession->ResetPlaybackState();
        VideoSession->CachedVideoSourcePath.Reset();
        VideoSession->ReleaseResources();
    }
    CachedVideoPosterPath.Reset();
    ReleaseVideoResources();
    if (!VideoSession.IsValid())
    {
        VideoSession = MakeShared<FAIMediaPreviewVideoSession>();
    }
    VideoSession->PendingPosterRefreshAttempts = 8;
    VideoSession->NextPosterRefreshAttemptSeconds = FPlatformTime::Seconds() + 0.05;
    EnsureVideoPlaybackObject();
    SyncVideoPreviewBrush();
    const_cast<SAIMediaPreviewViewport*>(this)->Invalidate(EInvalidateWidgetReason::Paint);
}

void SAIMediaPreviewViewport::HandleNodeRefreshRequested(const FAIMediaNodeRefreshNotification& Notification) const
{
    if (Notification.Status != EAIMediaNodeExecutionStatus::Succeeded
        && Notification.Status != EAIMediaNodeExecutionStatus::Failed
        && Notification.Status != EAIMediaNodeExecutionStatus::Cancelled)
    {
        return;
    }

    const FGuid NodeId = NodeIdAttr.Get();
    if (NodeId.IsValid() && Notification.NodeId.IsValid() && Notification.NodeId != NodeId)
    {
        return;
    }

    if (NodeId.IsValid() && Notification.NodeId == NodeId)
    {
        PendingNodeRefresh = Notification;
        bHasPendingNodeRefresh = true;
        return;
    }

    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::None)
    {
        return;
    }

    const bool bMatchesVideo = !PreviewFilePathAttr.Get().IsEmpty() && !Notification.PreviewFilePath.IsEmpty() && FPaths::IsSamePath(PreviewFilePathAttr.Get(), Notification.PreviewFilePath);
    const bool bMatchesOutput = !OutputPathAttr.Get().IsEmpty() && !Notification.OutputPath.IsEmpty() && FPaths::IsSamePath(OutputPathAttr.Get(), Notification.OutputPath);
    const bool bMatchesSequence = IsSelectableImageSet(PreviewKindAttr.Get(), PreviewSequenceFilesAttr.Get())
        && !PreviewSequenceFilesAttr.Get().IsEmpty()
        && !Notification.PreviewSequenceFiles.IsEmpty()
        && PreviewSequenceFilesAttr.Get()[0] == Notification.PreviewSequenceFiles[0];

    if (!bMatchesVideo && !bMatchesOutput && !bMatchesSequence)
    {
        return;
    }

    if (Notification.NodeId.IsValid() && NodeId.IsValid() && Notification.NodeId != NodeId)
    {
        return;
    }

    PendingNodeRefresh = Notification;
    bHasPendingNodeRefresh = true;
}

void SAIMediaPreviewViewport::ApplyPendingNodeRefresh() const
{
    if (!bHasPendingNodeRefresh)
    {
        return;
    }

    bHasPendingNodeRefresh = false;
    CachedPreviewUpdatedAt = PendingNodeRefresh.UpdatedAt;
    InvalidatePreviewCache();
    const_cast<SAIMediaPreviewViewport*>(this)->Invalidate(EInvalidateWidgetReason::Paint);
}

FReply SAIMediaPreviewViewport::HandlePlayClicked() const
{
    StartPlayback();
    return FReply::Handled();
}

FReply SAIMediaPreviewViewport::HandlePauseClicked() const
{
    StopPlayback();
    return FReply::Handled();
}

FReply SAIMediaPreviewViewport::HandleTogglePlaybackClicked() const
{
    if (IsPlaying())
    {
        StopPlayback();
    }
    else
    {
        StartPlayback();
    }

    return FReply::Handled();
}

FReply SAIMediaPreviewViewport::HandleToggleLoopModeClicked() const
{
    bLoopPlayback = !bLoopPlayback;
    if (VideoSession.IsValid() && VideoSession->MediaPlayer.IsValid())
    {
        VideoSession->MediaPlayer->SetLooping(bLoopPlayback);
    }
    return FReply::Handled();
}

FReply SAIMediaPreviewViewport::HandleExpandClicked() const
{
    OpenExpandedPreviewWindow();
    return FReply::Handled();
}

FReply SAIMediaPreviewViewport::HandleCloseWindowClicked() const
{
    if (ExpandedWindow.IsValid())
    {
        ExpandedWindow.Pin()->RequestDestroyWindow();
    }
    return FReply::Handled();
}

FReply SAIMediaPreviewViewport::HandlePreviousFrameClicked() const
{
    if (!CanStepSequence())
    {
        return FReply::Unhandled();
    }

    StopPlayback();
    const TArray<FString> SequenceFiles = PreviewSequenceFilesAttr.Get();
    const int32 FrameCount = SequenceFiles.Num();
    const int32 NewIndex = FrameCount > 0
        ? (CurrentSequenceFrameIndex - 1 + FrameCount) % FrameCount
        : 0;
    SetCurrentSequenceFrameIndex(NewIndex, true);
    if (OnPreviewFrameIndexCommitted.IsBound())
    {
        OnPreviewFrameIndexCommitted.Execute(CurrentSequenceFrameIndex);
    }
    return FReply::Handled();
}

FReply SAIMediaPreviewViewport::HandleNextFrameClicked() const
{
    if (!CanStepSequence())
    {
        return FReply::Unhandled();
    }

    StopPlayback();
    const TArray<FString> SequenceFiles = PreviewSequenceFilesAttr.Get();
    const int32 FrameCount = SequenceFiles.Num();
    const int32 NewIndex = FrameCount > 0
        ? (CurrentSequenceFrameIndex + 1) % FrameCount
        : 0;
    SetCurrentSequenceFrameIndex(NewIndex, true);
    if (OnPreviewFrameIndexCommitted.IsBound())
    {
        OnPreviewFrameIndexCommitted.Execute(CurrentSequenceFrameIndex);
    }
    return FReply::Handled();
}

void SAIMediaPreviewViewport::HandleSequenceSliderChanged(float NewValue) const
{
    const TArray<FString> SequenceFiles = PreviewSequenceFilesAttr.Get();
    if (SequenceFiles.Num() <= 1)
    {
        return;
    }

    StopPlayback();
    const int32 NewFrameIndex = FMath::Clamp(FMath::RoundToInt(NewValue * static_cast<float>(SequenceFiles.Num() - 1)), 0, SequenceFiles.Num() - 1);
    SetCurrentSequenceFrameIndex(NewFrameIndex, true);
}

void SAIMediaPreviewViewport::HandleSequenceSliderCaptureBegin() const
{
    bIsScrubbingSequence = true;
    StopPlayback();
}

void SAIMediaPreviewViewport::HandleSequenceSliderCaptureEnd() const
{
    bIsScrubbingSequence = false;
    if (OnPreviewFrameIndexCommitted.IsBound())
    {
        OnPreviewFrameIndexCommitted.Execute(CurrentSequenceFrameIndex);
    }
}

void SAIMediaPreviewViewport::HandlePlaybackSliderChanged(float NewValue) const
{
    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Image && PreviewSequenceFilesAttr.Get().Num() > 1)
    {
        HandleSequenceSliderChanged(NewValue);
        return;
    }

    switch (PreviewKindAttr.Get())
    {
    case EAIMediaPreviewMediaKind::FrameSequence:
        HandleSequenceSliderChanged(NewValue);
        break;
    case EAIMediaPreviewMediaKind::Video:
        EnsureVideoPlaybackObject();
        if (bFrameSelectionOnly)
        {
            const int32 TotalFrames = GetResolvedVideoTotalFrames();
            if (TotalFrames > 0)
            {
                const int32 FrameIndex = FMath::Clamp(
                    FMath::RoundToInt(FMath::Clamp(static_cast<double>(NewValue), 0.0, 1.0) * static_cast<double>(FMath::Max(0, TotalFrames - 1))),
                    0,
                    FMath::Max(0, TotalFrames - 1));
                CurrentVideoFrameIndex = FrameIndex;
                EnsureVideoPlaybackObject();
                if (VideoSession.IsValid() && VideoSession->MediaPlayer.IsValid() && VideoSession->MediaPlayer->IsReady())
                {
                    if (VideoSession->LastSelectionPreviewFrameIndex != FrameIndex)
                    {
                        const double FrameRate = GetResolvedVideoFrameRate();
                        const double TargetSeconds = FrameRate > 0.0
                            ? static_cast<double>(FrameIndex) / FrameRate
                            : 0.0;
                        VideoSession->MediaPlayer->Seek(FTimespan::FromSeconds(FMath::Max(0.0, TargetSeconds)));
                        VideoSession->MediaPlayer->Pause();
                        VideoSession->LastSelectionPreviewFrameIndex = FrameIndex;
                    }
                }
                if (OnPreviewFrameIndexChanged.IsBound())
                {
                    OnPreviewFrameIndexChanged.Execute(FrameIndex);
                }
            }
        }
        else if (VideoSession.IsValid() && VideoSession->MediaPlayer.IsValid() && VideoSession->MediaPlayer->IsReady())
        {
            const FTimespan Duration = VideoSession->MediaPlayer->GetDuration();
            if (Duration > FTimespan::Zero())
            {
                const double Ratio = FMath::Clamp(static_cast<double>(NewValue), 0.0, 1.0);
                const FTimespan TargetTime = FTimespan::FromSeconds(Duration.GetTotalSeconds() * Ratio);
                CurrentVideoFrameIndex = FMath::Max(0, FMath::RoundToInt(TargetTime.GetTotalSeconds() * GetResolvedVideoFrameRate()));
                VideoSession->MediaPlayer->Seek(TargetTime);
                BroadcastVideoFrameIndex(false);
            }
        }
        else
        {
            const double DurationSeconds = GetResolvedVideoDurationSeconds();
            const double FrameRate = GetResolvedVideoFrameRate();
            if (DurationSeconds > 0.0 && FrameRate > 0.0 && OnPreviewFrameIndexChanged.IsBound())
            {
                const int32 FrameIndex = FMath::Max(0, FMath::RoundToInt(DurationSeconds * FrameRate * FMath::Clamp(static_cast<double>(NewValue), 0.0, 1.0)));
                CurrentVideoFrameIndex = FrameIndex;
                OnPreviewFrameIndexChanged.Execute(FrameIndex);
            }
        }
        break;
    default:
        break;
    }
}

void SAIMediaPreviewViewport::HandlePlaybackSliderCaptureBegin() const
{
    bIsScrubbingPlayback = true;
    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence
        || (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Image && PreviewSequenceFilesAttr.Get().Num() > 1))
    {
        HandleSequenceSliderCaptureBegin();
    }
    else if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video)
    {
        StopPlayback();
    }
}

void SAIMediaPreviewViewport::HandlePlaybackSliderCaptureEnd() const
{
    bIsScrubbingPlayback = false;
    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence
        || (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Image && PreviewSequenceFilesAttr.Get().Num() > 1))
    {
        HandleSequenceSliderCaptureEnd();
    }
    else if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video)
    {
        if (bFrameSelectionOnly)
        {
            if (OnPreviewFrameIndexCommitted.IsBound())
            {
                OnPreviewFrameIndexCommitted.Execute(GetCurrentVideoFrameIndex());
            }
        }
        else
        {
            BroadcastVideoFrameIndex(true);
        }
    }
}

const FSlateBrush* SAIMediaPreviewViewport::GetCurrentPreviewBrush() const
{
    RefreshStaticPreviewTexture();
    if (PreviewBrush.GetResourceObject() != nullptr)
    {
        return &PreviewBrush;
    }
    return FStyleDefaults::GetNoBrush();
}

EVisibility SAIMediaPreviewViewport::GetImageVisibility() const
{
    RefreshStaticPreviewTexture();
    return PreviewBrush.GetResourceObject() != nullptr ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAIMediaPreviewViewport::GetPlaceholderVisibility() const
{
    return PreviewBrush.GetResourceObject() == nullptr ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAIMediaPreviewViewport::GetPlayButtonVisibility() const
{
    if (!CanPlay())
    {
        return EVisibility::Collapsed;
    }

    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video)
    {
        if (!bExpandedMode)
        {
            return EVisibility::Visible;
        }

        return IsPlaying() ? EVisibility::Collapsed : EVisibility::Visible;
    }

    return !IsPlaying() ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAIMediaPreviewViewport::GetPauseButtonVisibility() const
{
    return EVisibility::Collapsed;
}

EVisibility SAIMediaPreviewViewport::GetPlaybackControlsVisibility() const
{
    return ((bExpandedMode || bShowPlaybackControls) && (CanPlay() || CanScrubFrames()))
        ? EVisibility::Visible
        : EVisibility::Collapsed;
}

EVisibility SAIMediaPreviewViewport::GetTransportButtonsVisibility() const
{
    return bFrameSelectionOnly ? EVisibility::Collapsed : EVisibility::Visible;
}

EVisibility SAIMediaPreviewViewport::GetExpandButtonVisibility() const
{
    return bShowExpandButton ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAIMediaPreviewViewport::GetSequenceStepControlsVisibility() const
{
    return CanStepSequence() ? EVisibility::Visible : EVisibility::Collapsed;
}

FText SAIMediaPreviewViewport::GetPlaceholderText() const
{
    switch (PreviewKindAttr.Get())
    {
    case EAIMediaPreviewMediaKind::Video:
        return FText::FromString(TEXT("Video Preview"));
    case EAIMediaPreviewMediaKind::FrameSequence:
        return FText::FromString(TEXT("Sequence Preview"));
    case EAIMediaPreviewMediaKind::Image:
        return FText::FromString(TEXT("Image Preview"));
    case EAIMediaPreviewMediaKind::None:
    default:
        return FText::FromString(TEXT("No Preview"));
    }
}

FText SAIMediaPreviewViewport::GetCaptionText() const
{
    const EAIMediaPreviewMediaKind PreviewKind = PreviewKindAttr.Get();
    if (IsSelectableImageSet(PreviewKind, PreviewSequenceFilesAttr.Get()))
    {
        const TArray<FString> SequenceFiles = PreviewSequenceFilesAttr.Get();
        if (!SequenceFiles.IsEmpty())
        {
            const TCHAR* Label = PreviewKind == EAIMediaPreviewMediaKind::FrameSequence ? TEXT("frames") : TEXT("images");
            return FText::FromString(FString::Printf(
                TEXT("%s (%d %s)"),
                *FPaths::GetCleanFilename(SequenceFiles[FMath::Clamp(CurrentSequenceFrameIndex, 0, SequenceFiles.Num() - 1)]),
                SequenceFiles.Num(),
                Label));
        }
    }

    const FString PreviewFilePath = PreviewFilePathAttr.Get();
    if (!PreviewFilePath.IsEmpty())
    {
        return FText::FromString(FPaths::GetCleanFilename(PreviewFilePath));
    }

    return FText::FromString(FPaths::GetCleanFilename(OutputPathAttr.Get()));
}

FText SAIMediaPreviewViewport::GetPlayButtonText() const
{
    return FText::FromString(TEXT("▶"));
}

FText SAIMediaPreviewViewport::GetPauseButtonText() const
{
    return FText::FromString(TEXT("❚❚"));
}

FText SAIMediaPreviewViewport::GetTogglePlaybackText() const
{
    return IsPlaying() ? FText::FromString(TEXT("❚❚")) : FText::FromString(TEXT("▶"));
}

FText SAIMediaPreviewViewport::GetLoopModeText() const
{
    return bLoopPlayback ? FText::FromString(TEXT("Loop")) : FText::FromString(TEXT("Once"));
}

FText SAIMediaPreviewViewport::GetPlaybackStatusText() const
{
    if (bFrameSelectionOnly)
    {
        switch (PreviewKindAttr.Get())
        {
        case EAIMediaPreviewMediaKind::FrameSequence:
        case EAIMediaPreviewMediaKind::Image:
        {
            const TArray<FString> SequenceFiles = PreviewSequenceFilesAttr.Get();
            const int32 FrameCount = SequenceFiles.Num();
            if (FrameCount > 0)
            {
                const int32 FrameIndex = FMath::Clamp(CurrentSequenceFrameIndex, 0, FrameCount - 1);
                return FText::FromString(FString::Printf(TEXT("Frame %d / %d"), FrameIndex + 1, FrameCount));
            }
            break;
        }
        case EAIMediaPreviewMediaKind::Video:
        {
            const int32 TotalFrames = GetResolvedVideoTotalFrames();
            const int32 FrameIndex = FMath::Clamp(FMath::Max(0, PreviewFrameIndexAttr.Get()), 0, FMath::Max(0, TotalFrames - 1));
            return FText::FromString(FString::Printf(TEXT("Frame %d / %d"), TotalFrames > 0 ? FrameIndex + 1 : 0, TotalFrames));
        }
        default:
            break;
        }
    }

    switch (PreviewKindAttr.Get())
    {
    case EAIMediaPreviewMediaKind::FrameSequence:
    case EAIMediaPreviewMediaKind::Image:
    {
        const TArray<FString> SequenceFiles = PreviewSequenceFilesAttr.Get();
        if (IsSelectableImageSet(PreviewKindAttr.Get(), SequenceFiles))
        {
            const int32 FrameCount = SequenceFiles.Num();
            const int32 FrameIndex = FrameCount > 0 ? FMath::Clamp(CurrentSequenceFrameIndex, 0, FrameCount - 1) : 0;
            const TCHAR* Label = PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence ? TEXT("Frame") : TEXT("Image");
            return FText::FromString(FString::Printf(TEXT("%s %d / %d"), Label, FrameCount > 0 ? FrameIndex + 1 : 0, FrameCount));
        }
        break;
    }
    case EAIMediaPreviewMediaKind::Video:
        EnsureVideoPlaybackObject();
        if (VideoSession.IsValid() && VideoSession->MediaPlayer.IsValid())
        {
            const FTimespan Time = VideoSession->MediaPlayer->GetTime();
            const FTimespan Duration = VideoSession->MediaPlayer->GetDuration();
            const int32 FrameIndex = GetCurrentVideoFrameIndex();
            return FText::FromString(FString::Printf(TEXT("Frame %d  %s / %s"), FrameIndex, *FormatPlaybackTimespan(Time), *FormatPlaybackTimespan(Duration)));
        }
        break;
    default:
        break;
    }

    return FText::GetEmpty();
}

TOptional<FSlateRenderTransform> SAIMediaPreviewViewport::GetPreviewImageRenderTransform() const
{
    if (!bExpandedMode || !CanUseZoomPan())
    {
        return TOptional<FSlateRenderTransform>();
    }

    return TOptional<FSlateRenderTransform>(FSlateRenderTransform(FScale2D(ExpandedPreviewZoom), ExpandedPreviewPan));
}

bool SAIMediaPreviewViewport::CanUseZoomPan() const
{
    return PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Image
        || PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence;
}

void SAIMediaPreviewViewport::ResetZoomPan() const
{
    ExpandedPreviewZoom = 1.0f;
    ExpandedPreviewPan = FVector2D::ZeroVector;
    bIsPanningPreview = false;
}

float SAIMediaPreviewViewport::GetSequenceSliderValue() const
{
    const TArray<FString> SequenceFiles = PreviewSequenceFilesAttr.Get();
    if (SequenceFiles.Num() <= 1)
    {
        return 0.f;
    }

    SyncCurrentFrameIndexFromAttribute();
    return static_cast<float>(FMath::Clamp(CurrentSequenceFrameIndex, 0, SequenceFiles.Num() - 1)) / static_cast<float>(SequenceFiles.Num() - 1);
}

EVisibility SAIMediaPreviewViewport::GetSequenceSliderVisibility() const
{
    return PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence && PreviewSequenceFilesAttr.Get().Num() > 1
        ? EVisibility::Visible
        : EVisibility::Collapsed;
}

float SAIMediaPreviewViewport::GetPlaybackSliderValue() const
{
    if (bFrameSelectionOnly)
    {
        switch (PreviewKindAttr.Get())
        {
        case EAIMediaPreviewMediaKind::FrameSequence:
        case EAIMediaPreviewMediaKind::Image:
            return GetSequenceSliderValue();
        case EAIMediaPreviewMediaKind::Video:
        {
            const int32 TotalFrames = GetResolvedVideoTotalFrames();
            if (TotalFrames <= 1)
            {
                return 0.f;
            }

            const int32 FrameIndex = FMath::Clamp(FMath::Max(0, PreviewFrameIndexAttr.Get()), 0, TotalFrames - 1);
            return static_cast<float>(FrameIndex) / static_cast<float>(TotalFrames - 1);
        }
        default:
            return 0.f;
        }
    }

    switch (PreviewKindAttr.Get())
    {
    case EAIMediaPreviewMediaKind::FrameSequence:
        return GetSequenceSliderValue();
    case EAIMediaPreviewMediaKind::Video:
        EnsureVideoPlaybackObject();
        if (VideoSession.IsValid() && VideoSession->MediaPlayer.IsValid() && VideoSession->MediaPlayer->IsReady())
        {
            const FTimespan Duration = VideoSession->MediaPlayer->GetDuration();
            if (Duration > FTimespan::Zero())
            {
                return static_cast<float>(VideoSession->MediaPlayer->GetTime().GetTotalSeconds() / Duration.GetTotalSeconds());
            }
        }
        {
            const double DurationSeconds = GetResolvedVideoDurationSeconds();
            const double FrameRate = GetResolvedVideoFrameRate();
            if (DurationSeconds > 0.0 && FrameRate > 0.0)
            {
                const double FrameSeconds = static_cast<double>(FMath::Max(0, PreviewFrameIndexAttr.Get())) / FrameRate;
                return static_cast<float>(FMath::Clamp(FrameSeconds / DurationSeconds, 0.0, 1.0));
            }
        }
        return 0.f;
    default:
        return 0.f;
    }
}

int32 SAIMediaPreviewViewport::GetCurrentVideoFrameIndex() const
{
    if (bFrameSelectionOnly)
    {
        return FMath::Clamp(FMath::Max(0, PreviewFrameIndexAttr.Get()), 0, FMath::Max(0, GetResolvedVideoTotalFrames() - 1));
    }

    const double FrameRate = GetResolvedVideoFrameRate();
    if (FrameRate <= 0.0)
    {
        return FMath::Max(0, PreviewFrameIndexAttr.Get());
    }

    if (VideoSession.IsValid() && VideoSession->MediaPlayer.IsValid() && VideoSession->MediaPlayer->IsReady())
    {
        if (!bIsScrubbingPlayback)
        {
            CurrentVideoFrameIndex = FMath::Max(0, FMath::RoundToInt(VideoSession->MediaPlayer->GetTime().GetTotalSeconds() * FrameRate));
        }
        return CurrentVideoFrameIndex;
    }

    if (!bIsScrubbingPlayback)
    {
        CurrentVideoFrameIndex = FMath::Max(0, PreviewFrameIndexAttr.Get());
    }
    return CurrentVideoFrameIndex;
}

int32 SAIMediaPreviewViewport::GetResolvedVideoTotalFrames() const
{
    const double DurationSeconds = GetResolvedVideoDurationSeconds();
    const double FrameRate = GetResolvedVideoFrameRate();
    if (DurationSeconds <= 0.0 || FrameRate <= 0.0)
    {
        return 0;
    }

    return FMath::Max(1, FMath::RoundToInt(DurationSeconds * FrameRate));
}

void SAIMediaPreviewViewport::BroadcastVideoFrameIndex(bool bCommitted) const
{
    const int32 FrameIndex = GetCurrentVideoFrameIndex();
    if (!bCommitted && OnPreviewFrameIndexChanged.IsBound())
    {
        OnPreviewFrameIndexChanged.Execute(FrameIndex);
    }
    else if (bCommitted && OnPreviewFrameIndexCommitted.IsBound())
    {
        OnPreviewFrameIndexCommitted.Execute(FrameIndex);
    }
}

double SAIMediaPreviewViewport::GetResolvedVideoFrameRate() const
{
    const double FrameRate = VideoFrameRateAttr.Get();
    return FrameRate > 0.0 ? FrameRate : 24.0;
}

double SAIMediaPreviewViewport::GetResolvedVideoDurationSeconds() const
{
    if (VideoSession.IsValid() && VideoSession->MediaPlayer.IsValid() && VideoSession->MediaPlayer->IsReady())
    {
        const FTimespan Duration = VideoSession->MediaPlayer->GetDuration();
        if (Duration > FTimespan::Zero())
        {
            return Duration.GetTotalSeconds();
        }
    }

    return FMath::Max(0.0, VideoDurationSecondsAttr.Get());
}

bool SAIMediaPreviewViewport::CanPlay() const
{
    if (bFrameSelectionOnly)
    {
        return false;
    }

    if (bPreviewFileExternallyReleased)
    {
        return false;
    }

    switch (PreviewKindAttr.Get())
    {
    case EAIMediaPreviewMediaKind::FrameSequence:
        return PreviewSequenceFilesAttr.Get().Num() > 1;
    case EAIMediaPreviewMediaKind::Video:
        return !PreviewFilePathAttr.Get().IsEmpty() && FPaths::FileExists(PreviewFilePathAttr.Get());
    default:
        return false;
    }
}

bool SAIMediaPreviewViewport::CanScrubFrames() const
{
    switch (PreviewKindAttr.Get())
    {
    case EAIMediaPreviewMediaKind::FrameSequence:
    case EAIMediaPreviewMediaKind::Image:
        return PreviewSequenceFilesAttr.Get().Num() > 1;
    case EAIMediaPreviewMediaKind::Video:
        return GetResolvedVideoTotalFrames() > 1;
    default:
        return false;
    }
}

bool SAIMediaPreviewViewport::CanStepSequence() const
{
    return IsImageGallery(PreviewKindAttr.Get(), PreviewSequenceFilesAttr.Get());
}

bool SAIMediaPreviewViewport::IsPlaying() const
{
    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence)
    {
        return bIsSequencePlaying;
    }

    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video)
    {
        return VideoSession.IsValid()
            && VideoSession->bVideoPlaybackRequested
            && (VideoSession->bPendingPlayOnMediaOpen || (VideoSession->MediaPlayer.IsValid() && VideoSession->MediaPlayer->IsPlaying()));
    }

    return VideoSession.IsValid() && VideoSession->MediaPlayer.IsValid() && VideoSession->MediaPlayer->IsPlaying();
}

void SAIMediaPreviewViewport::StartPlayback() const
{
    switch (PreviewKindAttr.Get())
    {
    case EAIMediaPreviewMediaKind::FrameSequence:
        bIsSequencePlaying = true;
        LastSequenceFrameAdvanceSeconds = FPlatformTime::Seconds();
        break;
    case EAIMediaPreviewMediaKind::Video:
        EnsureVideoPlaybackObject();
        if (VideoSession.IsValid() && VideoSession->MediaPlayer.IsValid() && VideoSession->FileMediaSource.IsValid())
        {
            VideoSession->bVideoPlaybackRequested = true;
            VideoSession->MediaPlayer->SetLooping(bLoopPlayback);

            const bool bIsReady = VideoSession->MediaPlayer->IsReady();
            const FTimespan Duration = VideoSession->MediaPlayer->GetDuration();
            const FTimespan CurrentTime = VideoSession->MediaPlayer->GetTime();

            if (bIsReady)
            {
                if (Duration > FTimespan::Zero() && CurrentTime >= GetSafePlaybackResumeTime(Duration))
                {
                    VideoSession->MediaPlayer->Seek(GetSafePlaybackStartTime(Duration));
                    VideoSession->bPendingPlayOnMediaOpen = false;
                    VideoSession->bPendingPlayAfterSeek = true;
                    VideoSession->bVideoPosterFramePrepared = true;
                }
                else if (CurrentTime <= GetSafePlaybackStartTime(Duration))
                {
                    VideoSession->MediaPlayer->Seek(GetSafePlaybackStartTime(Duration));
                    VideoSession->bPendingPlayOnMediaOpen = false;
                    VideoSession->bPendingPlayAfterSeek = true;
                    VideoSession->bVideoPosterFramePrepared = true;
                }
                else
                {
                    VideoSession->bPendingPlayOnMediaOpen = false;
                    VideoSession->bPendingPlayAfterSeek = false;
                    VideoSession->bVideoPosterFramePrepared = true;
                    VideoSession->MediaPlayer->Play();
                }
            }
            else
            {
                VideoSession->bPendingPlayOnMediaOpen = true;
                VideoSession->bPendingPlayAfterSeek = false;
                VideoSession->bVideoPosterFramePrepared = false;
                VideoSession->MediaPlayer->OpenSource(VideoSession->FileMediaSource.Get());
            }
        }
        SyncVideoPreviewBrush();
        break;
    default:
        break;
    }
}

void SAIMediaPreviewViewport::StopPlayback() const
{
    bIsSequencePlaying = false;
    if (VideoSession.IsValid())
    {
        VideoSession->bPendingPlayOnMediaOpen = false;
        VideoSession->bPendingPlayAfterSeek = false;
        VideoSession->bVideoPlaybackRequested = false;
        if (VideoSession->MediaPlayer.IsValid())
        {
            VideoSession->MediaPlayer->Pause();
            const double FrameRate = GetResolvedVideoFrameRate();
            if (VideoSession->MediaPlayer->IsReady() && FrameRate > 0.0)
            {
                CurrentVideoFrameIndex = FMath::Max(0, FMath::RoundToInt(VideoSession->MediaPlayer->GetTime().GetTotalSeconds() * FrameRate));
            }
        }
        VideoSession->bVideoPosterFramePrepared = true;
    }

    if (PreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence)
    {
        bSequencePreviewLoadAttempted = false;
        EnsureSequenceFrameLoaded();
        return;
    }

    SyncVideoPreviewBrush();
}

void SAIMediaPreviewViewport::AdvanceSequenceFrame() const
{
    const TArray<FString> SequenceFiles = PreviewSequenceFilesAttr.Get();
    if (SequenceFiles.Num() <= 1)
    {
        bIsSequencePlaying = false;
        return;
    }

    if ((CurrentSequenceFrameIndex + 1) >= SequenceFiles.Num())
    {
        if (!bLoopPlayback)
        {
            bIsSequencePlaying = false;
            SetCurrentSequenceFrameIndex(SequenceFiles.Num() - 1, false);
            return;
        }
    }

    SetCurrentSequenceFrameIndex((CurrentSequenceFrameIndex + 1) % SequenceFiles.Num(), false);
}

void SAIMediaPreviewViewport::SetCurrentSequenceFrameIndex(int32 NewFrameIndex, bool bBroadcastChange) const
{
    const TArray<FString> SequenceFiles = PreviewSequenceFilesAttr.Get();
    if (SequenceFiles.IsEmpty())
    {
        CurrentSequenceFrameIndex = 0;
        return;
    }

    CurrentSequenceFrameIndex = FMath::Clamp(NewFrameIndex, 0, SequenceFiles.Num() - 1);
    bSequencePreviewLoadAttempted = false;
    EnsureSequenceFrameLoaded();

    if (bBroadcastChange && OnPreviewFrameIndexChanged.IsBound())
    {
        OnPreviewFrameIndexChanged.Execute(CurrentSequenceFrameIndex);
    }
}
