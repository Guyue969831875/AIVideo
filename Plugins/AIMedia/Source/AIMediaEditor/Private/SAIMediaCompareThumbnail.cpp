#include "SAIMediaCompareThumbnail.h"

#include "AIMediaEditorSubsystem.h"
#include "Engine/Texture2D.h"
#include "Framework/Application/SlateApplication.h"
#include "ImageUtils.h"
#include "Input/Reply.h"
#include "Misc/Paths.h"
#include "Rendering/DrawElements.h"
#include "SAIMediaCompareViewport.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleDefaults.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

void SAIMediaCompareThumbnail::Construct(const FArguments& InArgs)
{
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

    ChildSlot
    [
        SNew(SBox)
        .Padding(FMargin(2.f))
        .WidthOverride(this, &SAIMediaCompareThumbnail::GetViewportWidth)
        .HeightOverride(PreviewHeight)
        [
            SNew(SOverlay)
            + SOverlay::Slot()
            .HAlign(HAlign_Center)
            .VAlign(VAlign_Center)
            [
                SNew(STextBlock)
                .Visibility_Lambda([this]()
                {
                    const bool bHasLeft = GetBrushForSide(true)->GetResourceObject() != nullptr;
                    const bool bHasRight = GetBrushForSide(false)->GetResourceObject() != nullptr;
                    return (!bHasLeft && !bHasRight) ? EVisibility::Visible : EVisibility::Collapsed;
                })
                .Text(FText::FromString(TEXT("Compare Preview")))
                .Justification(ETextJustify::Center)
                .AutoWrapText(true)
            ]
        ]
    ];

    if (GEditor)
    {
        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            NodeRefreshHandle = Subsystem->OnNodeRefreshRequested().AddSP(this, &SAIMediaCompareThumbnail::HandleNodeRefreshRequested);
        }
    }

    RefreshTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this](float)
    {
        ApplyPendingNodeRefresh();
        return true;
    }));
}

FOptionalSize SAIMediaCompareThumbnail::GetViewportWidth() const
{
    const float Height = FMath::Max(PreviewHeight, 1.f);
    return FMath::Clamp(Height * 1.35f, 112.f, 150.f);
}

int32 SAIMediaCompareThumbnail::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
    const int32 BaseLayer = SCompoundWidget::OnPaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled);

    const FSlateBrush* RightPreviewBrush = GetBrushForSide(false);
    const FSlateBrush* LeftPreviewBrush = GetBrushForSide(true);

    const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
    if (LocalSize.X <= 1.f || LocalSize.Y <= 1.f)
    {
        return BaseLayer;
    }

    const FSlateBrush* ReferenceBrush = nullptr;
    if (LeftPreviewBrush && LeftPreviewBrush->GetResourceObject())
    {
        ReferenceBrush = LeftPreviewBrush;
    }
    else if (RightPreviewBrush && RightPreviewBrush->GetResourceObject())
    {
        ReferenceBrush = RightPreviewBrush;
    }

    if (!ReferenceBrush || !ReferenceBrush->GetResourceObject())
    {
        return BaseLayer;
    }

    const FVector2D ReferenceSourceSize(
        FMath::Max(1.f, ReferenceBrush->ImageSize.X),
        FMath::Max(1.f, ReferenceBrush->ImageSize.Y));
    const float ReferenceScale = FMath::Min(LocalSize.X / ReferenceSourceSize.X, LocalSize.Y / ReferenceSourceSize.Y);
    const FVector2D SharedDrawSize = ReferenceSourceSize * ReferenceScale;
    const FVector2D SharedDrawOffset(
        (LocalSize.X - SharedDrawSize.X) * 0.5f,
        (LocalSize.Y - SharedDrawSize.Y) * 0.5f);

    const auto PaintSharedBrush = [&](const FSlateBrush* Brush, int32 PaintLayer)
    {
        if (!Brush || !Brush->GetResourceObject())
        {
            return;
        }

        const FPaintGeometry PaintGeometry = AllottedGeometry.ToPaintGeometry(SharedDrawSize, FSlateLayoutTransform(SharedDrawOffset));

        FSlateDrawElement::MakeBox(
            OutDrawElements,
            PaintLayer,
            PaintGeometry,
            Brush,
            ESlateDrawEffect::None,
            FLinearColor::White);

        OutDrawElements.PopClip();
    };

    const float SafeSplitRatio = FMath::Clamp(CurrentSplitRatio, 0.f, 1.f);
    const float LocalSplitX = SharedDrawSize.X * SafeSplitRatio;
    const FGeometry LeftClipGeometry = AllottedGeometry.MakeChild(
        FVector2D(FMath::Max(0.f, LocalSplitX), SharedDrawSize.Y),
        FSlateLayoutTransform(SharedDrawOffset));
    const FGeometry RightClipGeometry = AllottedGeometry.MakeChild(
        FVector2D(FMath::Max(0.f, SharedDrawSize.X - LocalSplitX), SharedDrawSize.Y),
        FSlateLayoutTransform(SharedDrawOffset + FVector2D(LocalSplitX, 0.f)));

    if (RightPreviewBrush && RightPreviewBrush->GetResourceObject())
    {
        OutDrawElements.PushClip(FSlateClippingZone(RightClipGeometry));
        PaintSharedBrush(RightPreviewBrush, BaseLayer + 1);
    }

    if (LeftPreviewBrush && LeftPreviewBrush->GetResourceObject())
    {
        OutDrawElements.PushClip(FSlateClippingZone(LeftClipGeometry));
        PaintSharedBrush(LeftPreviewBrush, BaseLayer + 2);
    }

    const FPaintGeometry SplitLineGeometry = AllottedGeometry.ToPaintGeometry(
        FVector2D(2.f, SharedDrawSize.Y),
        FSlateLayoutTransform(FVector2D(SharedDrawOffset.X + LocalSplitX - 1.f, SharedDrawOffset.Y)));
    FSlateDrawElement::MakeBox(
        OutDrawElements,
        BaseLayer + 3,
        SplitLineGeometry,
        FAppStyle::GetBrush("WhiteBrush"),
        ESlateDrawEffect::None,
        FLinearColor::White);

    const FLinearColor FrameColor(0.02f, 0.02f, 0.02f, 0.95f);
    FSlateDrawElement::MakeBox(
        OutDrawElements,
        BaseLayer + 4,
        AllottedGeometry.ToPaintGeometry(FVector2D(LocalSize.X, 1.f), FSlateLayoutTransform(FVector2D::ZeroVector)),
        FAppStyle::GetBrush("WhiteBrush"),
        ESlateDrawEffect::None,
        FrameColor);
    FSlateDrawElement::MakeBox(
        OutDrawElements,
        BaseLayer + 5,
        AllottedGeometry.ToPaintGeometry(FVector2D(LocalSize.X, 1.f), FSlateLayoutTransform(FVector2D(0.f, LocalSize.Y - 1.f))),
        FAppStyle::GetBrush("WhiteBrush"),
        ESlateDrawEffect::None,
        FrameColor);
    FSlateDrawElement::MakeBox(
        OutDrawElements,
        BaseLayer + 6,
        AllottedGeometry.ToPaintGeometry(FVector2D(1.f, LocalSize.Y), FSlateLayoutTransform(FVector2D::ZeroVector)),
        FAppStyle::GetBrush("WhiteBrush"),
        ESlateDrawEffect::None,
        FrameColor);
    FSlateDrawElement::MakeBox(
        OutDrawElements,
        BaseLayer + 7,
        AllottedGeometry.ToPaintGeometry(FVector2D(1.f, LocalSize.Y), FSlateLayoutTransform(FVector2D(LocalSize.X - 1.f, 0.f))),
        FAppStyle::GetBrush("WhiteBrush"),
        ESlateDrawEffect::None,
        FrameColor);

    return BaseLayer + 7;
}

FReply SAIMediaCompareThumbnail::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
    {
        bDragging = true;
        UpdateSplitFromCursor(MyGeometry, MouseEvent.GetScreenSpacePosition());
        return FReply::Handled().CaptureMouse(AsShared());
    }

    return FReply::Unhandled();
}

FReply SAIMediaCompareThumbnail::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (bDragging)
    {
        UpdateSplitFromCursor(MyGeometry, MouseEvent.GetScreenSpacePosition());
        return FReply::Handled();
    }

    return FReply::Unhandled();
}

FReply SAIMediaCompareThumbnail::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (bDragging && MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
    {
        bDragging = false;
        UpdateSplitFromCursor(MyGeometry, MouseEvent.GetScreenSpacePosition());
        return FReply::Handled().ReleaseMouseCapture();
    }

    return FReply::Unhandled();
}

FReply SAIMediaCompareThumbnail::OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
    if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
    {
        OpenExpandedPreviewWindow();
        return FReply::Handled();
    }

    return FReply::Unhandled();
}

void SAIMediaCompareThumbnail::UpdateSplitFromCursor(const FGeometry& MyGeometry, const FVector2D& ScreenSpacePosition)
{
    const FVector2D LocalPosition = MyGeometry.AbsoluteToLocal(ScreenSpacePosition);
    const float Width = FMath::Max(1.f, MyGeometry.GetLocalSize().X);
    CurrentSplitRatio = FMath::Clamp(LocalPosition.X / Width, 0.f, 1.f);
    if (OnSplitChanged.IsBound())
    {
        OnSplitChanged.Execute(CurrentSplitRatio);
    }
}

const FSlateBrush* SAIMediaCompareThumbnail::GetBrushForSide(bool bLeftSide) const
{
    RefreshBrushForSide(bLeftSide);
    const FSlateBrush& Brush = bLeftSide ? LeftBrush : RightBrush;
    return Brush.GetResourceObject() ? &Brush : FStyleDefaults::GetNoBrush();
}

void SAIMediaCompareThumbnail::RefreshBrushForSide(bool bLeftSide) const
{
    const TAttribute<EAIMediaPreviewMediaKind>& KindAttr = bLeftSide ? LeftPreviewKindAttr : RightPreviewKindAttr;
    const TAttribute<FString>& PathAttr = bLeftSide ? LeftPreviewFilePathAttr : RightPreviewFilePathAttr;
    const TAttribute<TArray<FString>>& SequenceAttr = bLeftSide ? LeftPreviewSequenceFilesAttr : RightPreviewSequenceFilesAttr;

    const EAIMediaPreviewMediaKind Kind = KindAttr.Get();
    FString DesiredPath = PathAttr.Get();
    if (Kind == EAIMediaPreviewMediaKind::FrameSequence)
    {
        if (DesiredPath.IsEmpty())
        {
            const TArray<FString> SequenceFiles = SequenceAttr.Get();
            if (SequenceFiles.Num() > 0)
            {
                DesiredPath = SequenceFiles[0];
            }
        }
    }

    TStrongObjectPtr<UTexture2D>& TextureSlot = bLeftSide ? LeftTexture : RightTexture;
    FString& CachedPath = bLeftSide ? CachedLeftPath : CachedRightPath;
    bool& bLoadAttempted = bLeftSide ? bLeftLoadAttempted : bRightLoadAttempted;
    FSlateBrush& BrushSlot = bLeftSide ? LeftBrush : RightBrush;
    RefreshTexture(DesiredPath, TextureSlot, CachedPath, bLoadAttempted, BrushSlot);
}

void SAIMediaCompareThumbnail::RefreshTexture(const FString& DesiredPath, TStrongObjectPtr<UTexture2D>& TextureSlot, FString& CachedPath, bool& bLoadAttempted, FSlateBrush& BrushSlot) const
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

SAIMediaCompareThumbnail::~SAIMediaCompareThumbnail()
{
    if (GEditor)
    {
        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            if (NodeRefreshHandle.IsValid())
            {
                Subsystem->OnNodeRefreshRequested().Remove(NodeRefreshHandle);
            }
        }
    }

    if (RefreshTickerHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(RefreshTickerHandle);
    }
}

void SAIMediaCompareThumbnail::HandleNodeRefreshRequested(const FAIMediaNodeRefreshNotification& Notification) const
{
    const FGuid NodeId = NodeIdAttr.Get();
    if (NodeId.IsValid() && Notification.NodeId.IsValid() && Notification.NodeId != NodeId)
    {
        return;
    }

    const bool bMatchesLeft = (!LeftPreviewFilePathAttr.Get().IsEmpty() && FPaths::IsSamePath(LeftPreviewFilePathAttr.Get(), Notification.PreviewFilePath))
        || (!LeftPreviewSequenceFilesAttr.Get().IsEmpty() && !Notification.PreviewSequenceFiles.IsEmpty() && LeftPreviewSequenceFilesAttr.Get()[0] == Notification.PreviewSequenceFiles[0]);
    const bool bMatchesRight = (!RightPreviewFilePathAttr.Get().IsEmpty() && FPaths::IsSamePath(RightPreviewFilePathAttr.Get(), Notification.PreviewFilePath))
        || (!RightPreviewSequenceFilesAttr.Get().IsEmpty() && !Notification.PreviewSequenceFiles.IsEmpty() && RightPreviewSequenceFilesAttr.Get()[0] == Notification.PreviewSequenceFiles[0]);
    if (!bMatchesLeft && !bMatchesRight)
    {
        return;
    }

    PendingNodeRefresh = Notification;
    bHasPendingNodeRefresh = true;
}

void SAIMediaCompareThumbnail::ApplyPendingNodeRefresh() const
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
    LeftTexture.Reset();
    RightTexture.Reset();
    LeftBrush = FSlateBrush();
    RightBrush = FSlateBrush();
    const_cast<SAIMediaCompareThumbnail*>(this)->Invalidate(EInvalidateWidgetReason::Paint);
}

void SAIMediaCompareThumbnail::OpenExpandedPreviewWindow() const
{
    if (ExpandedWindow.IsValid())
    {
        ExpandedWindow.Pin()->BringToFront();
        return;
    }

    TSharedRef<SWindow> Window = SNew(SWindow)
        .Title(FText::FromString(TEXT("AI Media Compare")))
        .ClientSize(FVector2D(1040.f, 720.f))
        .SupportsMaximize(true)
        .SupportsMinimize(true);

    Window->SetContent(
        SNew(SVerticalBox)
        + SVerticalBox::Slot()
        .FillHeight(1.f)
        .Padding(8.f)
        [
            SNew(SAIMediaCompareViewport)
            .PreviewHeight(620.f)
            .ShowExpandButton(false)
            .AutoPlay(false)
            .NodeId(NodeIdAttr)
            .LeftPreviewKind(LeftPreviewKindAttr)
            .LeftPreviewFilePath(LeftPreviewFilePathAttr)
            .LeftPreviewSequenceFiles(LeftPreviewSequenceFilesAttr)
            .RightPreviewKind(RightPreviewKindAttr)
            .RightPreviewFilePath(RightPreviewFilePathAttr)
            .RightPreviewSequenceFiles(RightPreviewSequenceFilesAttr)
            .SplitRatio(TAttribute<float>::CreateLambda([this]()
            {
                return CurrentSplitRatio;
            }))
            .OnSplitChanged(OnSplitChanged)
        ]);

    ExpandedWindow = Window;
    FSlateApplication::Get().AddWindow(Window);
}
