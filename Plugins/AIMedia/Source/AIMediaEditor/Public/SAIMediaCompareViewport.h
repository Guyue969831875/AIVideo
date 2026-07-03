#pragma once

#include "AIMediaEditorSubsystem.h"
#include "CoreMinimal.h"
#include "AIMediaTypes.h"
#include "Delegates/DelegateCombinations.h"
#include "FileMediaSource.h"
#include "MediaPlayer.h"
#include "MediaTexture.h"
#include "Styling/SlateBrush.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/SCompoundWidget.h"

class SWindow;
class UAIMediaEditorSubsystem;

DECLARE_DELEGATE_OneParam(FAIMediaOnSplitRatioChanged, float);

UENUM()
enum class EAIMediaCompareSide : uint8
{
    Left,
    Right
};

class SAIMediaCompareViewport final : public SCompoundWidget
{
    SLATE_DECLARE_WIDGET(SAIMediaCompareViewport, SCompoundWidget)

public:
    SLATE_BEGIN_ARGS(SAIMediaCompareViewport)
        : _PreviewHeight(90.f)
        , _ShowExpandButton(true)
        , _AutoPlay(false)
        , _ExpandedMode(false)
    {}
        SLATE_ARGUMENT(float, PreviewHeight)
        SLATE_ARGUMENT(bool, ShowExpandButton)
        SLATE_ARGUMENT(bool, AutoPlay)
        SLATE_ARGUMENT(bool, ExpandedMode)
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
    virtual ~SAIMediaCompareViewport() override;
    virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;
    virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;

private:
    friend class FAIMediaCompareViewportAutomationTest;
    friend class FAIMediaEditorSubsystemAutomationTest;

    float GetCompactViewportWidth() const;
    float GetEffectiveViewportWidth() const;
    FOptionalSize GetViewportWidth() const;
    void SyncSplitRatioFromAttribute();
    const FSlateBrush* GetLeftBrush() const;
    const FSlateBrush* GetRightBrush() const;
    const FSlateBrush* GetBrushForSide(EAIMediaCompareSide Side) const;
    void RefreshBrushForSide(EAIMediaCompareSide Side) const;
    void RefreshTexture(const FString& DesiredPath, TStrongObjectPtr<UTexture2D>& TextureSlot, FString& CachedPath, bool& bLoadAttempted, FSlateBrush& BrushSlot) const;
    void EnsureSequenceFrameLoaded(EAIMediaCompareSide Side) const;
    void EnsureVideoFrameLoaded(EAIMediaCompareSide Side) const;
    void EnsureVideoObjects(EAIMediaCompareSide Side) const;
    void TickPlayback(double CurrentTime) const;
    void OpenExpandedPreviewWindow() const;
    void HandleExpandedWindowClosed(const TSharedRef<SWindow>& ClosedWindow) const;
    void UpdateSplitFromCursor(const FGeometry& MyGeometry, const FVector2D& ScreenSpacePosition);
    void HandlePreviewFileReleaseRequested(const FString& FilePath) const;
    void HandlePreviewFileResumeRequested(const FString& FilePath) const;
    void HandleNodeRefreshRequested(const FAIMediaNodeRefreshNotification& Notification) const;
    void ApplyPendingNodeRefresh() const;
    bool IsPreviewingFile(EAIMediaCompareSide Side, const FString& FilePath) const;
    void ReleaseVideoSide(EAIMediaCompareSide Side) const;
    void ResumeVideoSide(EAIMediaCompareSide Side) const;
    void DestroyVideoSideResources(EAIMediaCompareSide Side) const;
    FReply HandlePlayClicked() const;
    FReply HandlePauseClicked() const;
    FReply HandleExpandClicked() const;
    FReply HandleCloseWindowClicked() const;
    EVisibility GetPlayButtonVisibility() const;
    EVisibility GetPauseButtonVisibility() const;
    EVisibility GetExpandButtonVisibility() const;
    EVisibility GetPlaceholderVisibility() const;
    EVisibility GetOverlayControlsVisibility() const;
    FText GetSplitText() const;
    FText GetPlayButtonText() const;
    FText GetPauseButtonText() const;
    FText GetPlaceholderText() const;
    float GetControlButtonSize() const;
    bool CanPlay() const;
    bool IsPlaying() const;
    void StartPlayback() const;
    void StopPlayback() const;
    void AdvancePlaybackFrame() const;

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
    bool bShowExpandButton = true;
    bool bAutoPlay = false;
    bool bExpandedMode = false;
    bool bDragging = false;
    float CurrentSplitRatio = 0.5f;
    mutable bool bIsSequencePlaying = false;
    mutable int32 CurrentSequenceFrameIndex = 0;
    mutable double LastSequenceFrameAdvanceSeconds = 0.0;

    mutable TStrongObjectPtr<UTexture2D> LeftTexture;
    mutable TStrongObjectPtr<UTexture2D> RightTexture;
    mutable FString CachedLeftPath;
    mutable FString CachedRightPath;
    mutable bool bLeftLoadAttempted = false;
    mutable bool bRightLoadAttempted = false;
    mutable FSlateBrush LeftBrush;
    mutable FSlateBrush RightBrush;
    mutable TStrongObjectPtr<UMediaPlayer> LeftMediaPlayer;
    mutable TStrongObjectPtr<UMediaTexture> LeftMediaTexture;
    mutable TStrongObjectPtr<UFileMediaSource> LeftFileMediaSource;
    mutable TStrongObjectPtr<UMediaPlayer> RightMediaPlayer;
    mutable TStrongObjectPtr<UMediaTexture> RightMediaTexture;
    mutable TStrongObjectPtr<UFileMediaSource> RightFileMediaSource;
    mutable FString CachedLeftVideoPath;
    mutable FString CachedRightVideoPath;
    mutable TWeakPtr<SWindow> ExpandedWindow;
    mutable TWeakPtr<SAIMediaCompareViewport> ExpandedViewport;
    mutable bool bLeftExternallyReleased = false;
    mutable bool bRightExternallyReleased = false;
    mutable bool bHasPendingNodeRefresh = false;
    mutable FAIMediaNodeRefreshNotification PendingNodeRefresh;
    FTSTicker::FDelegateHandle PlaybackTickerHandle;
    FDelegateHandle PreviewFileReleaseHandle;
    FDelegateHandle PreviewFileResumeHandle;
    FDelegateHandle NodeRefreshHandle;
};
