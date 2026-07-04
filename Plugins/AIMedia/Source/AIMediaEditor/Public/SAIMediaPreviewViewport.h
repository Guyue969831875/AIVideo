#pragma once

#include "AIMediaEditorSubsystem.h"
#include "CoreMinimal.h"
#include "AIMediaTypes.h"
#include "FileMediaSource.h"
#include "MediaPlayer.h"
#include "MediaTexture.h"
#include "Styling/SlateBrush.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/SCompoundWidget.h"

class UTexture;
class UTexture2D;
class UAIMediaEditorSubsystem;

struct FAIMediaPreviewVideoSession
{
    ~FAIMediaPreviewVideoSession()
    {
        ReleaseResources();
    }

    void ResetPlaybackState()
    {
        bPendingPlayOnMediaOpen = false;
        bPendingPlayAfterSeek = false;
        bVideoPlaybackRequested = false;
        bVideoPosterFramePrepared = false;
        bSelectionFrameOpenRequested = false;
        LastSelectionPreviewFrameIndex = INDEX_NONE;
        PendingPosterRefreshAttempts = 0;
        NextPosterRefreshAttemptSeconds = 0.0;
    }

    void ReleaseResources()
    {
        ResetPlaybackState();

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

        if (FileMediaSource.IsValid())
        {
            if (UFileMediaSource* Source = FileMediaSource.Get())
            {
                Source->SetFilePath(FString());
                Source->RemoveFromRoot();
            }
            FileMediaSource.Reset();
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

        CachedVideoSourcePath.Reset();
    }

    TStrongObjectPtr<UMediaPlayer> MediaPlayer;
    TStrongObjectPtr<UMediaTexture> MediaTexture;
    TStrongObjectPtr<UFileMediaSource> FileMediaSource;
    FString CachedVideoSourcePath;
    bool bPendingPlayOnMediaOpen = false;
    bool bPendingPlayAfterSeek = false;
    bool bVideoPlaybackRequested = false;
    bool bVideoPosterFramePrepared = false;
    bool bSelectionFrameOpenRequested = false;
    int32 LastSelectionPreviewFrameIndex = INDEX_NONE;
    int32 PendingPosterRefreshAttempts = 0;
    double NextPosterRefreshAttemptSeconds = 0.0;
};

DECLARE_DELEGATE_OneParam(FAIMediaOnPreviewFrameIndexChanged, int32);
DECLARE_DELEGATE_OneParam(FAIMediaOnPreviewFrameIndexCommitted, int32);

class SAIMediaPreviewViewport final : public SCompoundWidget
{
    SLATE_DECLARE_WIDGET(SAIMediaPreviewViewport, SCompoundWidget)

public:
    SLATE_BEGIN_ARGS(SAIMediaPreviewViewport)
        : _PreviewHeight(90.f)
        , _ShowCaption(true)
        , _ShowExpandButton(true)
        , _ShowPlaybackControls(false)
        , _AutoPlay(false)
        , _FrameSelectionOnly(false)
    {}
        SLATE_ARGUMENT(float, PreviewHeight)
        SLATE_ARGUMENT(bool, ShowCaption)
        SLATE_ARGUMENT(bool, ShowExpandButton)
        SLATE_ARGUMENT(bool, ShowPlaybackControls)
        SLATE_ARGUMENT(bool, AutoPlay)
        SLATE_ARGUMENT(bool, FrameSelectionOnly)
        SLATE_ATTRIBUTE(EAIMediaPreviewMediaKind, PreviewKind)
        SLATE_ATTRIBUTE(FString, PreviewFilePath)
        SLATE_ATTRIBUTE(FString, PreviewPosterFilePath)
        SLATE_ATTRIBUTE(FString, OutputPath)
        SLATE_ATTRIBUTE(TArray<FString>, PreviewSequenceFiles)
        SLATE_ATTRIBUTE(int32, PreviewFrameIndex)
        SLATE_ATTRIBUTE(double, VideoFrameRate)
        SLATE_ATTRIBUTE(double, VideoDurationSeconds)
        SLATE_ATTRIBUTE(FDateTime, PreviewUpdatedAt)
        SLATE_ATTRIBUTE(FGuid, NodeId)
        SLATE_EVENT(FAIMediaOnPreviewFrameIndexChanged, OnPreviewFrameIndexChanged)
        SLATE_EVENT(FAIMediaOnPreviewFrameIndexCommitted, OnPreviewFrameIndexCommitted)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs);
    virtual ~SAIMediaPreviewViewport() override;
    virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual void OnMouseEnter(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual void OnMouseLeave(const FPointerEvent& MouseEvent) override;

private:
    friend class FAIMediaEditorSubsystemAutomationTest;

    FOptionalSize GetViewportWidth() const;
    FOptionalSize GetViewportHeight() const;
    float GetCompactViewportWidth() const;
    void TickSequencePlayback(double CurrentTime);
    void RefreshStaticPreviewTexture() const;
    void SyncPreviewUpdateState() const;
    void InvalidatePreviewCache() const;
    void EnsureSequenceFrameLoaded() const;
    void EnsureVideoPlaybackObject() const;
    void EnsureVideoPosterTexture() const;
    void SyncVideoPreviewBrush() const;
    void OpenExpandedPreviewWindow() const;
    void HandleExpandedWindowClosed(const TSharedRef<SWindow>& ClosedWindow) const;
    void ResetVideoPlayback() const;
    void ReleaseVideoResources() const;
    void SyncCurrentFrameIndexFromAttribute() const;
    void HandlePreviewFileReleaseRequested(const FString& FilePath) const;
    void HandlePreviewFileResumeRequested(const FString& FilePath) const;
    void HandleNodeRefreshRequested(const FAIMediaNodeRefreshNotification& Notification) const;
    void ApplyPendingNodeRefresh() const;
    bool IsPreviewingFile(const FString& FilePath) const;

    FReply HandlePlayClicked() const;
    FReply HandlePauseClicked() const;
    FReply HandleTogglePlaybackClicked() const;
    FReply HandleToggleLoopModeClicked() const;
    FReply HandleExpandClicked() const;
    FReply HandleCloseWindowClicked() const;
    FReply HandlePreviousFrameClicked() const;
    FReply HandleNextFrameClicked() const;
    void HandleSequenceSliderChanged(float NewValue) const;
    void HandleSequenceSliderCaptureBegin() const;
    void HandleSequenceSliderCaptureEnd() const;
    void HandlePlaybackSliderChanged(float NewValue) const;
    void HandlePlaybackSliderCaptureBegin() const;
    void HandlePlaybackSliderCaptureEnd() const;

    const FSlateBrush* GetCurrentPreviewBrush() const;
    EVisibility GetImageVisibility() const;
    EVisibility GetPlaceholderVisibility() const;
    EVisibility GetPlayButtonVisibility() const;
    EVisibility GetPauseButtonVisibility() const;
    EVisibility GetPlaybackControlsVisibility() const;
    EVisibility GetTransportButtonsVisibility() const;
    EVisibility GetExpandButtonVisibility() const;
    EVisibility GetSequenceStepControlsVisibility() const;
    FText GetPlaceholderText() const;
    FText GetCaptionText() const;
    FText GetPlayButtonText() const;
    FText GetPauseButtonText() const;
    FText GetTogglePlaybackText() const;
    FText GetLoopModeText() const;
    FText GetPlaybackStatusText() const;
    TOptional<FSlateRenderTransform> GetPreviewImageRenderTransform() const;
    bool CanUseZoomPan() const;
    void ResetZoomPan() const;
    float GetSequenceSliderValue() const;
    EVisibility GetSequenceSliderVisibility() const;
    float GetPlaybackSliderValue() const;
    int32 GetCurrentVideoFrameIndex() const;
    int32 GetResolvedVideoTotalFrames() const;
    void BroadcastVideoFrameIndex(bool bCommitted) const;
    double GetResolvedVideoFrameRate() const;
    double GetResolvedVideoDurationSeconds() const;
    bool CanScrubFrames() const;
    bool CanPlay() const;
    bool IsPlaying() const;
    bool CanStepSequence() const;

    void StartPlayback() const;
    void StopPlayback() const;
    void AdvanceSequenceFrame() const;
    void SetCurrentSequenceFrameIndex(int32 NewFrameIndex, bool bBroadcastChange) const;

private:
    TAttribute<EAIMediaPreviewMediaKind> PreviewKindAttr;
    TAttribute<FString> PreviewFilePathAttr;
    TAttribute<FString> PreviewPosterFilePathAttr;
    TAttribute<FString> OutputPathAttr;
    TAttribute<TArray<FString>> PreviewSequenceFilesAttr;
    TAttribute<int32> PreviewFrameIndexAttr;
    TAttribute<double> VideoFrameRateAttr;
    TAttribute<double> VideoDurationSecondsAttr;
    TAttribute<FDateTime> PreviewUpdatedAtAttr;
    TAttribute<FGuid> NodeIdAttr;
    FAIMediaOnPreviewFrameIndexChanged OnPreviewFrameIndexChanged;
    FAIMediaOnPreviewFrameIndexCommitted OnPreviewFrameIndexCommitted;

    float PreviewHeight = 90.f;
    bool bShowCaption = true;
    bool bShowExpandButton = true;
    bool bShowPlaybackControls = false;
    bool bAutoPlay = false;
    bool bFrameSelectionOnly = false;
    bool bExpandedMode = false;

    mutable TStrongObjectPtr<UTexture2D> StaticPreviewTexture;
    mutable TStrongObjectPtr<UTexture2D> SequencePreviewTexture;
    mutable TSharedPtr<FAIMediaPreviewVideoSession> VideoSession;
    mutable TStrongObjectPtr<UTexture2D> VideoPosterTexture;
    mutable FSlateBrush PreviewBrush;
    mutable FString CachedStaticPreviewPath;
    mutable FString CachedSequenceFramePath;
    mutable FString CachedVideoPosterPath;
    mutable FDateTime CachedPreviewUpdatedAt;
    mutable bool bStaticPreviewLoadAttempted = false;
    mutable bool bSequencePreviewLoadAttempted = false;
    mutable bool bVideoPosterLoadAttempted = false;
    mutable bool bIsSequencePlaying = false;
    mutable bool bIsScrubbingSequence = false;
    mutable bool bIsScrubbingPlayback = false;
    mutable bool bLoopPlayback = true;
    mutable bool bIsPanningPreview = false;
    mutable int32 CurrentSequenceFrameIndex = 0;
    mutable int32 LastSyncedPreviewFrameIndex = INDEX_NONE;
    mutable int32 CurrentVideoFrameIndex = 0;
    mutable double LastSequenceFrameAdvanceSeconds = 0.0;
    mutable float ExpandedPreviewZoom = 1.0f;
    mutable FVector2D ExpandedPreviewPan = FVector2D::ZeroVector;
    mutable FVector2D LastPreviewPanScreenPosition = FVector2D::ZeroVector;

    mutable TWeakPtr<SWindow> ExpandedWindow;
    mutable TWeakPtr<SAIMediaPreviewViewport> ExpandedViewport;
    mutable bool bPreviewFileExternallyReleased = false;
    mutable bool bHasPendingNodeRefresh = false;
    mutable FAIMediaNodeRefreshNotification PendingNodeRefresh;

    FTSTicker::FDelegateHandle SequenceTickerHandle;
    FDelegateHandle PreviewFileReleaseHandle;
    FDelegateHandle PreviewFileResumeHandle;
    FDelegateHandle NodeRefreshHandle;
};
