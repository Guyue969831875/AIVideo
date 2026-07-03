#include "SAIMediaCompareViewport.h"

#include "AIMediaEditorSubsystem.h"
#include "Editor.h"
#include "Engine/Texture2D.h"
#include "FileMediaSource.h"
#include "Framework/Application/SlateApplication.h"
#include "Input/Reply.h"
#include "ImageUtils.h"
#include "MediaPlayer.h"
#include "MediaTexture.h"
#include "Misc/Paths.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleDefaults.h"
#include "Rendering/DrawElements.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

SLATE_IMPLEMENT_WIDGET(SAIMediaCompareViewport)

void SAIMediaCompareViewport::PrivateRegisterAttributes(FSlateAttributeInitializer&)
{
}

void SAIMediaCompareViewport::Construct(const FArguments& InArgs)
{
    bShowExpandButton = InArgs._ShowExpandButton;
    bAutoPlay = InArgs._AutoPlay;
    bExpandedMode = InArgs._ExpandedMode;
    LeftPreviewKindAttr = InArgs._LeftPreviewKind;
    LeftPreviewFilePathAttr = InArgs._LeftPreviewFilePath;
    LeftPreviewSequenceFilesAttr = InArgs._LeftPreviewSequenceFiles;
    LeftPreviewUpdatedAtAttr = InArgs._LeftPreviewUpdatedAt;
    RightPreviewKindAttr = InArgs._RightPreviewKind;
    RightPreviewFilePathAttr = InArgs._RightPreviewFilePath;
    RightPreviewSequenceFilesAttr = InArgs._RightPreviewSequenceFiles;
    RightPreviewUpdatedAtAttr = InArgs._RightPreviewUpdatedAt;
    NodeIdAttr = InArgs._NodeId;
    SplitRatioAttr = InArgs._SplitRatio;
    OnSplitChanged = InArgs._OnSplitChanged;
    PreviewHeight = InArgs._PreviewHeight;
    CurrentSplitRatio = FMath::Clamp(SplitRatioAttr.Get(), 0.f, 1.f);

    PlaybackTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this](float)
    {
        SyncSplitRatioFromAttribute();
        ApplyPendingNodeRefresh();
        TickPlayback(FPlatformTime::Seconds());
        return true;
    }));

    if (bExpandedMode)
    {
        ChildSlot
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot()
            .FillHeight(1.f)
            [
                SNew(SBorder)
                .Padding(8.f)
                .BorderImage(FAppStyle::GetBrush("Graph.Node.Body"))
                [
                    SNew(SOverlay)
                    + SOverlay::Slot()
                    .HAlign(HAlign_Center)
                    .VAlign(VAlign_Center)
                    [
                        SNew(STextBlock)
                        .Visibility(this, &SAIMediaCompareViewport::GetPlaceholderVisibility)
                        .Text(this, &SAIMediaCompareViewport::GetPlaceholderText)
                        .Justification(ETextJustify::Center)
                        .AutoWrapText(true)
                    ]
                ]
            ]
            + SVerticalBox::Slot()
            .AutoHeight()
            .Padding(0.f, 8.f, 0.f, 0.f)
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot()
                .AutoWidth()
                .Padding(0.f, 0.f, 6.f, 0.f)
                [
                    SNew(SButton)
                    .ButtonStyle(FAppStyle::Get(), "SimpleButton")
                    .ContentPadding(FMargin(10.f, 6.f))
                    .Visibility(this, &SAIMediaCompareViewport::GetPlayButtonVisibility)
                    .OnClicked(this, &SAIMediaCompareViewport::HandlePlayClicked)
                    [
                        SNew(STextBlock)
                        .Text(this, &SAIMediaCompareViewport::GetPlayButtonText)
                    ]
                ]
                + SHorizontalBox::Slot()
                .AutoWidth()
                .Padding(0.f, 0.f, 10.f, 0.f)
                [
                    SNew(SButton)
                    .ButtonStyle(FAppStyle::Get(), "SimpleButton")
                    .ContentPadding(FMargin(10.f, 6.f))
                    .Visibility(this, &SAIMediaCompareViewport::GetPauseButtonVisibility)
                    .OnClicked(this, &SAIMediaCompareViewport::HandlePauseClicked)
                    [
                        SNew(STextBlock)
                        .Text(this, &SAIMediaCompareViewport::GetPauseButtonText)
                    ]
                ]
                + SHorizontalBox::Slot()
                .FillWidth(1.f)
                .VAlign(VAlign_Center)
                [
                    SNew(STextBlock)
                    .Text(this, &SAIMediaCompareViewport::GetSplitText)
                ]
            ]
        ];
    }
    else
    {
        ChildSlot
        [
            SNew(SBorder)
            .Padding(2.f)
            .BorderImage(FAppStyle::GetBrush("Graph.Node.Body"))
            [
                SNew(SBox)
                .WidthOverride(this, &SAIMediaCompareViewport::GetViewportWidth)
                .HeightOverride(PreviewHeight)
                [
                    SNew(SOverlay)
                    + SOverlay::Slot()
                    .HAlign(HAlign_Center)
                    .VAlign(VAlign_Center)
                    [
                        SNew(STextBlock)
                        .Visibility(this, &SAIMediaCompareViewport::GetPlaceholderVisibility)
                        .Text(this, &SAIMediaCompareViewport::GetPlaceholderText)
                        .Justification(ETextJustify::Center)
                        .AutoWrapText(true)
                    ]
                ]
            ]
        ];
    }

    if (bAutoPlay)
    {
        StartPlayback();
    }

    if (GEditor)
    {
        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            PreviewFileReleaseHandle = Subsystem->OnPreviewFileReleaseRequested().AddSP(this, &SAIMediaCompareViewport::HandlePreviewFileReleaseRequested);
            PreviewFileResumeHandle = Subsystem->OnPreviewFileResumeRequested().AddSP(this, &SAIMediaCompareViewport::HandlePreviewFileResumeRequested);
            NodeRefreshHandle = Subsystem->OnNodeRefreshRequested().AddSP(this, &SAIMediaCompareViewport::HandleNodeRefreshRequested);
        }
    }
}

SAIMediaCompareViewport::~SAIMediaCompareViewport()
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

    if (PlaybackTickerHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(PlaybackTickerHandle);
    }

    StopPlayback();
    DestroyVideoSideResources(EAIMediaCompareSide::Left);
    DestroyVideoSideResources(EAIMediaCompareSide::Right);
}

const FSlateBrush* SAIMediaCompareViewport::GetLeftBrush() const
{
    return GetBrushForSide(EAIMediaCompareSide::Left);
}

const FSlateBrush* SAIMediaCompareViewport::GetRightBrush() const
{
    return GetBrushForSide(EAIMediaCompareSide::Right);
}

float SAIMediaCompareViewport::GetCompactViewportWidth() const
{
    const float Height = FMath::Max(PreviewHeight, 1.f);
    return FMath::Clamp(Height * 1.35f, 112.f, 150.f);
}

float SAIMediaCompareViewport::GetEffectiveViewportWidth() const
{
    if (bExpandedMode)
    {
        const FGeometry& Geometry = GetCachedGeometry();
        const float AvailableWidth = Geometry.GetLocalSize().X;
        if (AvailableWidth > 1.f)
        {
            return AvailableWidth;
        }
        return FMath::Max(PreviewHeight * (16.f / 9.f), 640.f);
    }

    return GetCompactViewportWidth();
}

FOptionalSize SAIMediaCompareViewport::GetViewportWidth() const
{
    return bExpandedMode ? GetEffectiveViewportWidth() : GetCompactViewportWidth();
}

int32 SAIMediaCompareViewport::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
    const int32 BaseLayer = SCompoundWidget::OnPaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled);
    const FSlateBrush* RightPreviewBrush = GetRightBrush();
    const FSlateBrush* LeftPreviewBrush = GetLeftBrush();

    const FVector2D WidgetLocalSize = AllottedGeometry.GetLocalSize();
    const FVector2D PaintOrigin = bExpandedMode ? FVector2D(8.f, 8.f) : FVector2D(2.f, 2.f);
    const float ToolbarReserve = bExpandedMode ? 52.f : 0.f;
    const FVector2D ImageAreaSize(
        FMath::Max(1.f, WidgetLocalSize.X - PaintOrigin.X * 2.f),
        FMath::Max(1.f, WidgetLocalSize.Y - PaintOrigin.Y * 2.f - ToolbarReserve));
    if (ImageAreaSize.X <= 1.f || ImageAreaSize.Y <= 1.f)
    {
        return BaseLayer;
    }

    const bool bHasLeft = LeftPreviewBrush && LeftPreviewBrush->GetResourceObject();
    const bool bHasRight = RightPreviewBrush && RightPreviewBrush->GetResourceObject();
    if (!bHasLeft && !bHasRight)
    {
        return BaseLayer;
    }

    const auto ComputeDrawRect = [&PaintOrigin, &ImageAreaSize](const FSlateBrush* Brush, FVector2D& OutOffset, FVector2D& OutSize)
    {
        if (!Brush || !Brush->GetResourceObject())
        {
            OutOffset = PaintOrigin;
            OutSize = FVector2D::ZeroVector;
            return;
        }

        const FVector2D SourceSize(
            FMath::Max(1.f, Brush->ImageSize.X),
            FMath::Max(1.f, Brush->ImageSize.Y));
        const float Scale = FMath::Min(ImageAreaSize.X / SourceSize.X, ImageAreaSize.Y / SourceSize.Y);
        OutSize = SourceSize * Scale;
        OutOffset = PaintOrigin + FVector2D(
            (ImageAreaSize.X - OutSize.X) * 0.5f,
            (ImageAreaSize.Y - OutSize.Y) * 0.5f);
    };

    const auto PaintBrush = [&](const FSlateBrush* Brush, const FVector2D& DrawOffset, const FVector2D& DrawSize, const FGeometry& ClipGeometry, int32 PaintLayer)
    {
        if (!Brush || !Brush->GetResourceObject() || DrawSize.X <= 1.f || DrawSize.Y <= 1.f)
        {
            return;
        }

        OutDrawElements.PushClip(FSlateClippingZone(ClipGeometry));

        const FPaintGeometry ImagePaintGeometry = AllottedGeometry.ToPaintGeometry(DrawSize, FSlateLayoutTransform(DrawOffset));

        FSlateDrawElement::MakeBox(
            OutDrawElements,
            PaintLayer,
            ImagePaintGeometry,
            Brush,
            ESlateDrawEffect::None,
            FLinearColor::White);

        OutDrawElements.PopClip();
    };

    const float SafeSplitRatio = FMath::Clamp(CurrentSplitRatio, 0.f, 1.f);
    const float SplitX = PaintOrigin.X + ImageAreaSize.X * SafeSplitRatio;

    FVector2D LeftDrawOffset;
    FVector2D LeftDrawSize;
    ComputeDrawRect(LeftPreviewBrush, LeftDrawOffset, LeftDrawSize);

    FVector2D RightDrawOffset;
    FVector2D RightDrawSize;
    ComputeDrawRect(RightPreviewBrush, RightDrawOffset, RightDrawSize);

    if (bHasRight)
    {
        const FGeometry RightClipGeometry = AllottedGeometry.MakeChild(
            FVector2D(FMath::Max(0.f, PaintOrigin.X + ImageAreaSize.X - SplitX), ImageAreaSize.Y),
            FSlateLayoutTransform(FVector2D(SplitX, PaintOrigin.Y)));
        PaintBrush(RightPreviewBrush, RightDrawOffset, RightDrawSize, RightClipGeometry, BaseLayer + 1);
    }

    if (bHasLeft)
    {
        const FGeometry LeftClipGeometry = AllottedGeometry.MakeChild(
            FVector2D(FMath::Max(0.f, SplitX - PaintOrigin.X), ImageAreaSize.Y),
            FSlateLayoutTransform(PaintOrigin));
        PaintBrush(LeftPreviewBrush, LeftDrawOffset, LeftDrawSize, LeftClipGeometry, BaseLayer + 2);
    }

    const FPaintGeometry SplitLineGeometry = AllottedGeometry.ToPaintGeometry(
        FVector2D(2.f, ImageAreaSize.Y),
        FSlateLayoutTransform(FVector2D(SplitX - 1.f, PaintOrigin.Y)));
    FSlateDrawElement::MakeBox(
        OutDrawElements,
        BaseLayer + 3,
        SplitLineGeometry,
        FAppStyle::GetBrush("WhiteBrush"),
        ESlateDrawEffect::None,
        FLinearColor(0.95f, 0.95f, 0.95f, 0.95f));

    return BaseLayer + 3;
}

const FSlateBrush* SAIMediaCompareViewport::GetBrushForSide(EAIMediaCompareSide Side) const
{
    RefreshBrushForSide(Side);
    const FSlateBrush& Brush = (Side == EAIMediaCompareSide::Left) ? LeftBrush : RightBrush;
    return Brush.GetResourceObject() ? &Brush : FStyleDefaults::GetNoBrush();
}

void SAIMediaCompareViewport::RefreshBrushForSide(EAIMediaCompareSide Side) const
{
    const EAIMediaPreviewMediaKind PreviewKind = (Side == EAIMediaCompareSide::Left) ? LeftPreviewKindAttr.Get() : RightPreviewKindAttr.Get();
    switch (PreviewKind)
    {
    case EAIMediaPreviewMediaKind::FrameSequence:
        EnsureSequenceFrameLoaded(Side);
        break;
    case EAIMediaPreviewMediaKind::Video:
        EnsureVideoFrameLoaded(Side);
        break;
    case EAIMediaPreviewMediaKind::Image:
    case EAIMediaPreviewMediaKind::None:
    default:
    {
        TStrongObjectPtr<UTexture2D>& TextureSlot = (Side == EAIMediaCompareSide::Left) ? LeftTexture : RightTexture;
        FString& CachedPath = (Side == EAIMediaCompareSide::Left) ? CachedLeftPath : CachedRightPath;
        bool& bLoadAttempted = (Side == EAIMediaCompareSide::Left) ? bLeftLoadAttempted : bRightLoadAttempted;
        FSlateBrush& BrushSlot = (Side == EAIMediaCompareSide::Left) ? LeftBrush : RightBrush;
        const FString DesiredPath = (Side == EAIMediaCompareSide::Left) ? LeftPreviewFilePathAttr.Get() : RightPreviewFilePathAttr.Get();
        RefreshTexture(DesiredPath, TextureSlot, CachedPath, bLoadAttempted, BrushSlot);
        break;
    }
    }
}

void SAIMediaCompareViewport::TickPlayback(double CurrentTime) const
{
    if (!bIsSequencePlaying)
    {
        return;
    }

    if ((CurrentTime - LastSequenceFrameAdvanceSeconds) < (1.0 / 12.0))
    {
        return;
    }

    LastSequenceFrameAdvanceSeconds = CurrentTime;
    AdvancePlaybackFrame();
}

FReply SAIMediaCompareViewport::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
    {
        bDragging = true;
        UpdateSplitFromCursor(MyGeometry, MouseEvent.GetScreenSpacePosition());
        return FReply::Handled().CaptureMouse(AsShared());
    }
    return FReply::Unhandled();
}

FReply SAIMediaCompareViewport::OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton && !bExpandedMode)
    {
        OpenExpandedPreviewWindow();
        return FReply::Handled();
    }

    return FReply::Unhandled();
}

FReply SAIMediaCompareViewport::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (bDragging)
    {
        UpdateSplitFromCursor(MyGeometry, MouseEvent.GetScreenSpacePosition());
        return FReply::Handled();
    }
    return FReply::Unhandled();
}

FReply SAIMediaCompareViewport::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (bDragging && MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
    {
        bDragging = false;
        UpdateSplitFromCursor(MyGeometry, MouseEvent.GetScreenSpacePosition());
        return FReply::Handled().ReleaseMouseCapture();
    }
    return FReply::Unhandled();
}

void SAIMediaCompareViewport::SyncSplitRatioFromAttribute()
{
    if (bDragging)
    {
        return;
    }

    const float DesiredRatio = FMath::Clamp(SplitRatioAttr.Get(), 0.f, 1.f);
    if (FMath::IsNearlyEqual(CurrentSplitRatio, DesiredRatio))
    {
        return;
    }

    CurrentSplitRatio = DesiredRatio;
    Invalidate(EInvalidateWidgetReason::Paint);
}

void SAIMediaCompareViewport::RefreshTexture(const FString& DesiredPath, TStrongObjectPtr<UTexture2D>& TextureSlot, FString& CachedPath, bool& bLoadAttempted, FSlateBrush& BrushSlot) const
{
    if (DesiredPath == CachedPath)
    {
        if (TextureSlot.IsValid() || (bLoadAttempted && !FPaths::FileExists(DesiredPath)))
        {
            return;
        }
    }

    CachedPath = DesiredPath;
    TextureSlot.Reset();
    BrushSlot = FSlateBrush();
    bLoadAttempted = true;

    if (DesiredPath.IsEmpty() || !FPaths::FileExists(DesiredPath))
    {
        return;
    }

    if (UTexture2D* Texture = FImageUtils::ImportFileAsTexture2D(DesiredPath))
    {
        TextureSlot.Reset(Texture);
        BrushSlot.SetResourceObject(Texture);
        BrushSlot.ImageSize = FVector2D(FMath::Max(1, Texture->GetSizeX()), FMath::Max(1, Texture->GetSizeY()));
        BrushSlot.DrawAs = ESlateBrushDrawType::Image;
    }
}

void SAIMediaCompareViewport::EnsureSequenceFrameLoaded(EAIMediaCompareSide Side) const
{
    const TArray<FString>& SequenceFiles = (Side == EAIMediaCompareSide::Left) ? LeftPreviewSequenceFilesAttr.Get() : RightPreviewSequenceFilesAttr.Get();
    if (SequenceFiles.IsEmpty())
    {
        return;
    }

    FString DesiredFramePath;
    if (!bIsSequencePlaying)
    {
        DesiredFramePath = (Side == EAIMediaCompareSide::Left) ? LeftPreviewFilePathAttr.Get() : RightPreviewFilePathAttr.Get();
    }

    if (DesiredFramePath.IsEmpty())
    {
        const int32 SafeIndex = FMath::Clamp(CurrentSequenceFrameIndex, 0, SequenceFiles.Num() - 1);
        DesiredFramePath = SequenceFiles[SafeIndex];
    }

    TStrongObjectPtr<UTexture2D>& TextureSlot = (Side == EAIMediaCompareSide::Left) ? LeftTexture : RightTexture;
    FString& CachedPath = (Side == EAIMediaCompareSide::Left) ? CachedLeftPath : CachedRightPath;
    bool& bLoadAttempted = (Side == EAIMediaCompareSide::Left) ? bLeftLoadAttempted : bRightLoadAttempted;
    FSlateBrush& BrushSlot = (Side == EAIMediaCompareSide::Left) ? LeftBrush : RightBrush;
    RefreshTexture(DesiredFramePath, TextureSlot, CachedPath, bLoadAttempted, BrushSlot);
}

void SAIMediaCompareViewport::EnsureVideoObjects(EAIMediaCompareSide Side) const
{
    TStrongObjectPtr<UMediaPlayer>& MediaPlayer = (Side == EAIMediaCompareSide::Left) ? LeftMediaPlayer : RightMediaPlayer;
    TStrongObjectPtr<UMediaTexture>& MediaTexture = (Side == EAIMediaCompareSide::Left) ? LeftMediaTexture : RightMediaTexture;
    TStrongObjectPtr<UFileMediaSource>& MediaSource = (Side == EAIMediaCompareSide::Left) ? LeftFileMediaSource : RightFileMediaSource;
    const FString VideoPath = (Side == EAIMediaCompareSide::Left) ? LeftPreviewFilePathAttr.Get() : RightPreviewFilePathAttr.Get();
    FString& CachedVideoPath = (Side == EAIMediaCompareSide::Left) ? CachedLeftVideoPath : CachedRightVideoPath;
    FSlateBrush& BrushSlot = (Side == EAIMediaCompareSide::Left) ? LeftBrush : RightBrush;

    if (VideoPath.IsEmpty() || !FPaths::FileExists(VideoPath))
    {
        return;
    }

    if (!MediaPlayer.IsValid())
    {
        if (UMediaPlayer* NewPlayer = NewObject<UMediaPlayer>(GetTransientPackage(), NAME_None, RF_Transient))
        {
            NewPlayer->AddToRoot();
            NewPlayer->PlayOnOpen = false;
            MediaPlayer.Reset(NewPlayer);
        }
    }

    if (!MediaTexture.IsValid() && MediaPlayer.IsValid())
    {
        if (UMediaTexture* NewTexture = NewObject<UMediaTexture>(GetTransientPackage(), NAME_None, RF_Transient))
        {
            NewTexture->AddToRoot();
            NewTexture->SetMediaPlayer(MediaPlayer.Get());
            NewTexture->UpdateResource();
            MediaTexture.Reset(NewTexture);
        }
    }

    if (!MediaSource.IsValid() || CachedVideoPath != VideoPath)
    {
        if (!MediaSource.IsValid())
        {
            if (UFileMediaSource* Source = NewObject<UFileMediaSource>(GetTransientPackage(), NAME_None, RF_Transient))
            {
                Source->AddToRoot();
                MediaSource.Reset(Source);
            }
        }

        if (MediaSource.IsValid())
        {
            MediaSource->SetFilePath(VideoPath);
            CachedVideoPath = VideoPath;
        }
    }

    if (MediaTexture.IsValid())
    {
        BrushSlot.SetResourceObject(MediaTexture.Get());
        BrushSlot.ImageSize = FVector2D(1920.f, 1080.f);
        BrushSlot.DrawAs = ESlateBrushDrawType::Image;
    }
}

void SAIMediaCompareViewport::EnsureVideoFrameLoaded(EAIMediaCompareSide Side) const
{
    EnsureVideoObjects(Side);
}

void SAIMediaCompareViewport::OpenExpandedPreviewWindow() const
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
        .Title(FText::FromString(TEXT("AI Media Compare")))
        .ClientSize(FVector2D(1040.f, 720.f))
        .SupportsMaximize(true)
        .SupportsMinimize(true);

    TSharedRef<SAIMediaCompareViewport> ExpandedWidget =
        SNew(SAIMediaCompareViewport)
        .PreviewHeight(620.f)
        .ShowExpandButton(false)
        .AutoPlay(false)
        .ExpandedMode(true)
        .NodeId(NodeIdAttr)
        .LeftPreviewKind(LeftPreviewKindAttr)
        .LeftPreviewFilePath(LeftPreviewFilePathAttr)
        .LeftPreviewSequenceFiles(LeftPreviewSequenceFilesAttr)
        .LeftPreviewUpdatedAt(LeftPreviewUpdatedAtAttr)
        .RightPreviewKind(RightPreviewKindAttr)
        .RightPreviewFilePath(RightPreviewFilePathAttr)
        .RightPreviewSequenceFiles(RightPreviewSequenceFilesAttr)
        .RightPreviewUpdatedAt(RightPreviewUpdatedAtAttr)
        .SplitRatio(SplitRatioAttr)
        .OnSplitChanged(OnSplitChanged);

    ExpandedWidget->CurrentSplitRatio = CurrentSplitRatio;
    ExpandedViewport = ExpandedWidget;
    ExpandedWindow = Window;
    Window->SetOnWindowClosed(FOnWindowClosed::CreateSP(this, &SAIMediaCompareViewport::HandleExpandedWindowClosed));

    Window->SetContent(
        SNew(SBorder)
        .Padding(0.f)
        .BorderImage(FStyleDefaults::GetNoBrush())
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

void SAIMediaCompareViewport::HandleExpandedWindowClosed(const TSharedRef<SWindow>& ClosedWindow) const
{
    if (ExpandedWindow.IsValid() && ExpandedWindow.Pin() != ClosedWindow)
    {
        return;
    }

    if (TSharedPtr<SAIMediaCompareViewport> ExpandedWidget = ExpandedViewport.Pin())
    {
        ExpandedWidget->StopPlayback();
    }

    StopPlayback();
    ExpandedViewport.Reset();
    ExpandedWindow.Reset();
    const_cast<SAIMediaCompareViewport*>(this)->Invalidate(EInvalidateWidgetReason::Paint);
}

void SAIMediaCompareViewport::UpdateSplitFromCursor(const FGeometry& MyGeometry, const FVector2D& ScreenSpacePosition)
{
    const FVector2D LocalPosition = MyGeometry.AbsoluteToLocal(ScreenSpacePosition);
    const float HorizontalInset = bExpandedMode ? 8.f : 2.f;
    const float Width = FMath::Max(1.f, MyGeometry.GetLocalSize().X - HorizontalInset * 2.f);
    const float NewRatio = FMath::Clamp((LocalPosition.X - HorizontalInset) / Width, 0.f, 1.f);
    CurrentSplitRatio = NewRatio;
    if (OnSplitChanged.IsBound())
    {
        OnSplitChanged.Execute(NewRatio);
    }
}

bool SAIMediaCompareViewport::IsPreviewingFile(EAIMediaCompareSide Side, const FString& FilePath) const
{
    if (FilePath.IsEmpty())
    {
        return false;
    }

    const FString PreviewPath = (Side == EAIMediaCompareSide::Left) ? LeftPreviewFilePathAttr.Get() : RightPreviewFilePathAttr.Get();
    const EAIMediaPreviewMediaKind PreviewKind = (Side == EAIMediaCompareSide::Left) ? LeftPreviewKindAttr.Get() : RightPreviewKindAttr.Get();
    return PreviewKind == EAIMediaPreviewMediaKind::Video && FPaths::IsSamePath(PreviewPath, FilePath);
}

void SAIMediaCompareViewport::ReleaseVideoSide(EAIMediaCompareSide Side) const
{
    TStrongObjectPtr<UMediaPlayer>& MediaPlayer = (Side == EAIMediaCompareSide::Left) ? LeftMediaPlayer : RightMediaPlayer;
    TStrongObjectPtr<UMediaTexture>& MediaTexture = (Side == EAIMediaCompareSide::Left) ? LeftMediaTexture : RightMediaTexture;
    TStrongObjectPtr<UFileMediaSource>& MediaSource = (Side == EAIMediaCompareSide::Left) ? LeftFileMediaSource : RightFileMediaSource;
    FSlateBrush& Brush = (Side == EAIMediaCompareSide::Left) ? LeftBrush : RightBrush;
    FString& CachedVideoPath = (Side == EAIMediaCompareSide::Left) ? CachedLeftVideoPath : CachedRightVideoPath;

    if (MediaPlayer.IsValid())
    {
        MediaPlayer->Close();
    }

    CachedVideoPath.Reset();
    MediaSource.Reset();
    MediaTexture.Reset();
    Brush.SetResourceObject(nullptr);
}

void SAIMediaCompareViewport::DestroyVideoSideResources(EAIMediaCompareSide Side) const
{
    TStrongObjectPtr<UMediaPlayer>& MediaPlayer = (Side == EAIMediaCompareSide::Left) ? LeftMediaPlayer : RightMediaPlayer;
    TStrongObjectPtr<UMediaTexture>& MediaTexture = (Side == EAIMediaCompareSide::Left) ? LeftMediaTexture : RightMediaTexture;
    TStrongObjectPtr<UFileMediaSource>& MediaSource = (Side == EAIMediaCompareSide::Left) ? LeftFileMediaSource : RightFileMediaSource;
    FString& CachedVideoPath = (Side == EAIMediaCompareSide::Left) ? CachedLeftVideoPath : CachedRightVideoPath;
    FSlateBrush& Brush = (Side == EAIMediaCompareSide::Left) ? LeftBrush : RightBrush;

    if (MediaTexture.IsValid())
    {
        MediaTexture->SetMediaPlayer(nullptr);
        MediaTexture->UpdateResource();
        if (UMediaTexture* Texture = MediaTexture.Get())
        {
            Texture->RemoveFromRoot();
        }
        MediaTexture.Reset();
    }

    if (MediaSource.IsValid())
    {
        if (UFileMediaSource* Source = MediaSource.Get())
        {
            Source->SetFilePath(FString());
            Source->RemoveFromRoot();
        }
        MediaSource.Reset();
    }

    if (MediaPlayer.IsValid())
    {
        if (UMediaPlayer* Player = MediaPlayer.Get())
        {
            Player->Close();
            Player->RemoveFromRoot();
        }
        MediaPlayer.Reset();
    }

    CachedVideoPath.Reset();
    Brush.SetResourceObject(nullptr);
}

void SAIMediaCompareViewport::ResumeVideoSide(EAIMediaCompareSide Side) const
{
    EnsureVideoObjects(Side);
    const_cast<SAIMediaCompareViewport*>(this)->Invalidate(EInvalidateWidgetReason::Paint);
}

void SAIMediaCompareViewport::HandlePreviewFileReleaseRequested(const FString& FilePath) const
{
    if (IsPreviewingFile(EAIMediaCompareSide::Left, FilePath))
    {
        bLeftExternallyReleased = true;
        ReleaseVideoSide(EAIMediaCompareSide::Left);
        DestroyVideoSideResources(EAIMediaCompareSide::Left);
    }

    if (IsPreviewingFile(EAIMediaCompareSide::Right, FilePath))
    {
        bRightExternallyReleased = true;
        ReleaseVideoSide(EAIMediaCompareSide::Right);
        DestroyVideoSideResources(EAIMediaCompareSide::Right);
    }
}

void SAIMediaCompareViewport::HandlePreviewFileResumeRequested(const FString& FilePath) const
{
    if (bLeftExternallyReleased && IsPreviewingFile(EAIMediaCompareSide::Left, FilePath))
    {
        bLeftExternallyReleased = false;
        ResumeVideoSide(EAIMediaCompareSide::Left);
    }

    if (bRightExternallyReleased && IsPreviewingFile(EAIMediaCompareSide::Right, FilePath))
    {
        bRightExternallyReleased = false;
        ResumeVideoSide(EAIMediaCompareSide::Right);
    }
}

void SAIMediaCompareViewport::HandleNodeRefreshRequested(const FAIMediaNodeRefreshNotification& Notification) const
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

    const bool bMatchesLeftImage = !LeftPreviewFilePathAttr.Get().IsEmpty()
        && !Notification.PreviewFilePath.IsEmpty()
        && FPaths::IsSamePath(LeftPreviewFilePathAttr.Get(), Notification.PreviewFilePath);
    const bool bMatchesRightImage = !RightPreviewFilePathAttr.Get().IsEmpty()
        && !Notification.PreviewFilePath.IsEmpty()
        && FPaths::IsSamePath(RightPreviewFilePathAttr.Get(), Notification.PreviewFilePath);
    const bool bMatchesLeftVideo = !Notification.PreviewFilePath.IsEmpty() && IsPreviewingFile(EAIMediaCompareSide::Left, Notification.PreviewFilePath);
    const bool bMatchesRightVideo = !Notification.PreviewFilePath.IsEmpty() && IsPreviewingFile(EAIMediaCompareSide::Right, Notification.PreviewFilePath);

    const bool bMatchesLeftSequence = LeftPreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence
        && !LeftPreviewSequenceFilesAttr.Get().IsEmpty()
        && !Notification.PreviewSequenceFiles.IsEmpty()
        && LeftPreviewSequenceFilesAttr.Get()[0] == Notification.PreviewSequenceFiles[0];
    const bool bMatchesRightSequence = RightPreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence
        && !RightPreviewSequenceFilesAttr.Get().IsEmpty()
        && !Notification.PreviewSequenceFiles.IsEmpty()
        && RightPreviewSequenceFilesAttr.Get()[0] == Notification.PreviewSequenceFiles[0];

    if (!bMatchesLeftImage && !bMatchesRightImage && !bMatchesLeftVideo && !bMatchesRightVideo && !bMatchesLeftSequence && !bMatchesRightSequence)
    {
        return;
    }

    PendingNodeRefresh = Notification;
    bHasPendingNodeRefresh = true;
}

void SAIMediaCompareViewport::ApplyPendingNodeRefresh() const
{
    if (!bHasPendingNodeRefresh)
    {
        return;
    }

    bHasPendingNodeRefresh = false;
    LeftTexture.Reset();
    RightTexture.Reset();
    bLeftLoadAttempted = false;
    bRightLoadAttempted = false;
    CachedLeftPath.Reset();
    CachedRightPath.Reset();
    CachedLeftVideoPath.Reset();
    CachedRightVideoPath.Reset();
    LeftTexture.Reset();
    RightTexture.Reset();
    LeftBrush = FSlateBrush();
    RightBrush = FSlateBrush();
    LeftFileMediaSource.Reset();
    RightFileMediaSource.Reset();
    LeftMediaTexture.Reset();
    RightMediaTexture.Reset();
    if (LeftMediaPlayer.IsValid())
    {
        LeftMediaPlayer->Close();
    }
    if (RightMediaPlayer.IsValid())
    {
        RightMediaPlayer->Close();
    }
    const_cast<SAIMediaCompareViewport*>(this)->Invalidate(EInvalidateWidgetReason::Paint);
}

FReply SAIMediaCompareViewport::HandlePlayClicked() const
{
    StartPlayback();
    return FReply::Handled();
}

FReply SAIMediaCompareViewport::HandlePauseClicked() const
{
    StopPlayback();
    return FReply::Handled();
}

FReply SAIMediaCompareViewport::HandleExpandClicked() const
{
    OpenExpandedPreviewWindow();
    return FReply::Handled();
}

FReply SAIMediaCompareViewport::HandleCloseWindowClicked() const
{
    if (ExpandedWindow.IsValid())
    {
        ExpandedWindow.Pin()->RequestDestroyWindow();
    }
    return FReply::Handled();
}

EVisibility SAIMediaCompareViewport::GetPlayButtonVisibility() const
{
    return CanPlay() && !IsPlaying() ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAIMediaCompareViewport::GetPauseButtonVisibility() const
{
    return CanPlay() && IsPlaying() ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAIMediaCompareViewport::GetExpandButtonVisibility() const
{
    return bShowExpandButton ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAIMediaCompareViewport::GetPlaceholderVisibility() const
{
    const bool bHasLeft = GetLeftBrush()->GetResourceObject() != nullptr;
    const bool bHasRight = GetRightBrush()->GetResourceObject() != nullptr;
    return (!bHasLeft && !bHasRight) ? EVisibility::Visible : EVisibility::Collapsed;
}

FText SAIMediaCompareViewport::GetSplitText() const
{
    return FText::FromString(FString::Printf(TEXT("Split %.0f%%"), FMath::Clamp(CurrentSplitRatio, 0.f, 1.f) * 100.f));
}

FText SAIMediaCompareViewport::GetPlayButtonText() const
{
    return FText::FromString(TEXT("▶"));
}

FText SAIMediaCompareViewport::GetPauseButtonText() const
{
    return FText::FromString(TEXT("❚❚"));
}

FText SAIMediaCompareViewport::GetPlaceholderText() const
{
    return FText::FromString(TEXT("Compare Preview"));
}

float SAIMediaCompareViewport::GetControlButtonSize() const
{
    return bExpandedMode ? 34.f : 28.f;
}

EVisibility SAIMediaCompareViewport::GetOverlayControlsVisibility() const
{
    return IsHovered() || bDragging ? EVisibility::Visible : EVisibility::Collapsed;
}

bool SAIMediaCompareViewport::CanPlay() const
{
    return LeftPreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence
        || RightPreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence
        || LeftPreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video
        || RightPreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video;
}

bool SAIMediaCompareViewport::IsPlaying() const
{
    const bool bLeftVideoPlaying = LeftMediaPlayer.IsValid() && LeftMediaPlayer->IsPlaying();
    const bool bRightVideoPlaying = RightMediaPlayer.IsValid() && RightMediaPlayer->IsPlaying();
    return bIsSequencePlaying || bLeftVideoPlaying || bRightVideoPlaying;
}

void SAIMediaCompareViewport::StartPlayback() const
{
    if (LeftPreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence || RightPreviewKindAttr.Get() == EAIMediaPreviewMediaKind::FrameSequence)
    {
        bIsSequencePlaying = true;
        LastSequenceFrameAdvanceSeconds = FPlatformTime::Seconds();
    }

    if (LeftPreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video)
    {
        EnsureVideoObjects(EAIMediaCompareSide::Left);
        if (LeftMediaPlayer.IsValid() && LeftFileMediaSource.IsValid())
        {
            LeftMediaPlayer->OpenSource(LeftFileMediaSource.Get());
            LeftMediaPlayer->Play();
        }
    }

    if (RightPreviewKindAttr.Get() == EAIMediaPreviewMediaKind::Video)
    {
        EnsureVideoObjects(EAIMediaCompareSide::Right);
        if (RightMediaPlayer.IsValid() && RightFileMediaSource.IsValid())
        {
            RightMediaPlayer->OpenSource(RightFileMediaSource.Get());
            RightMediaPlayer->Play();
        }
    }
}

void SAIMediaCompareViewport::StopPlayback() const
{
    bIsSequencePlaying = false;
    if (LeftMediaPlayer.IsValid())
    {
        LeftMediaPlayer->Pause();
    }
    if (RightMediaPlayer.IsValid())
    {
        RightMediaPlayer->Pause();
    }
}

void SAIMediaCompareViewport::AdvancePlaybackFrame() const
{
    int32 MaxFrameCount = 0;
    MaxFrameCount = FMath::Max(MaxFrameCount, LeftPreviewSequenceFilesAttr.Get().Num());
    MaxFrameCount = FMath::Max(MaxFrameCount, RightPreviewSequenceFilesAttr.Get().Num());

    if (MaxFrameCount <= 1)
    {
        bIsSequencePlaying = false;
        return;
    }

    CurrentSequenceFrameIndex = (CurrentSequenceFrameIndex + 1) % MaxFrameCount;
    bLeftLoadAttempted = false;
    bRightLoadAttempted = false;
    EnsureSequenceFrameLoaded(EAIMediaCompareSide::Left);
    EnsureSequenceFrameLoaded(EAIMediaCompareSide::Right);
}
