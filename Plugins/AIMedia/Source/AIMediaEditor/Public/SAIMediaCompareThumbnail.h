#pragma once

#include "AIMediaEditorSubsystem.h"
#include "CoreMinimal.h"
#include "AIMediaTypes.h"
#include "Styling/SlateBrush.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/SCompoundWidget.h"

DECLARE_DELEGATE_OneParam(FAIMediaOnSplitRatioChanged, float);

class SAIMediaCompareThumbnail final : public SCompoundWidget
{
    SLATE_DECLARE_WIDGET(SAIMediaCompareThumbnail, SCompoundWidget)

public:
    SLATE_BEGIN_ARGS(SAIMediaCompareThumbnail)
        : _PreviewHeight(90.f)
    {}
        SLATE_ARGUMENT(float, PreviewHeight)
        SLATE_ATTRIBUTE(EAIMediaPreviewMediaKind, LeftPreviewKind)
        SLATE_ATTRIBUTE(FString, LeftPreviewFilePath)
        SLATE_ATTRIBUTE(TArray<FString>, LeftPreviewSequenceFiles)
        SLATE_ATTRIBUTE(FDateTime, LeftPreviewUpdatedAt)
        SLATE_ATTRIBUTE(EAIMediaPreviewMediaKind, RightPreviewKind)
        SLATE_ATTRIBUTE(FString, RightPreviewFilePath)
        SLATE_ATTRIBUTE(TArray<FString>, RightPreviewSequenceFiles)
        SLATE_ATTRIBUTE(FDateTime, RightPreviewUpdatedAt)
        SLATE_ATTRIBUTE(FGuid, NodeId)
        SLATE_ATTRIBUTE(float, SplitRatio)
        SLATE_EVENT(FAIMediaOnSplitRatioChanged, OnSplitChanged)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs);
    virtual ~SAIMediaCompareThumbnail() override;
    virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;
    virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;

private:
    FOptionalSize GetViewportWidth() const;
    float GetSideDisplayWidth(bool bLeftSide) const;
    void SyncSplitRatioFromAttribute();
    void UpdateSplitFromCursor(const FGeometry& MyGeometry, const FVector2D& ScreenSpacePosition);
    const FSlateBrush* GetBrushForSide(bool bLeftSide) const;
    void RefreshBrushForSide(bool bLeftSide) const;
    void RefreshTexture(const FString& DesiredPath, TStrongObjectPtr<UTexture2D>& TextureSlot, FString& CachedPath, bool& bLoadAttempted, FSlateBrush& BrushSlot) const;
    void OpenExpandedPreviewWindow() const;
    void HandleExpandedWindowClosed(const TSharedRef<SWindow>& ClosedWindow) const;
    void HandleNodeRefreshRequested(const struct FAIMediaNodeRefreshNotification& Notification) const;
    void ApplyPendingNodeRefresh() const;

private:
    TAttribute<EAIMediaPreviewMediaKind> LeftPreviewKindAttr;
    TAttribute<FString> LeftPreviewFilePathAttr;
    TAttribute<TArray<FString>> LeftPreviewSequenceFilesAttr;
    TAttribute<FDateTime> LeftPreviewUpdatedAtAttr;
    TAttribute<EAIMediaPreviewMediaKind> RightPreviewKindAttr;
    TAttribute<FString> RightPreviewFilePathAttr;
    TAttribute<TArray<FString>> RightPreviewSequenceFilesAttr;
    TAttribute<FDateTime> RightPreviewUpdatedAtAttr;
    TAttribute<FGuid> NodeIdAttr;
    TAttribute<float> SplitRatioAttr;
    FAIMediaOnSplitRatioChanged OnSplitChanged;
    float PreviewHeight = 90.f;
    mutable TStrongObjectPtr<UTexture2D> LeftTexture;
    mutable TStrongObjectPtr<UTexture2D> RightTexture;
    mutable FString CachedLeftPath;
    mutable FString CachedRightPath;
    mutable bool bLeftLoadAttempted = false;
    mutable bool bRightLoadAttempted = false;
    mutable FSlateBrush LeftBrush;
    mutable FSlateBrush RightBrush;
    mutable TWeakPtr<class SWindow> ExpandedWindow;
    bool bDragging = false;
    float CurrentSplitRatio = 0.5f;
    mutable bool bHasPendingNodeRefresh = false;
    mutable FAIMediaNodeRefreshNotification PendingNodeRefresh;
    FTSTicker::FDelegateHandle RefreshTickerHandle;
    FDelegateHandle NodeRefreshHandle;
};
