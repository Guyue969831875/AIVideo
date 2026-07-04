#include "AIMediaWorkflowEditorToolkit.h"

#include "AIMediaEditorSubsystem.h"
#include "AIMediaGraph.h"
#include "AIMediaGraphNode.h"
#include "AIMediaMediaIONode.h"
#include "AIMediaPreviewResolver.h"
#include "AIMediaWorkflowAsset.h"
#include "AIMediaImageGenerationNode.h"
#include "GraphEditor.h"
#include "EdGraphUtilities.h"
#include "IDetailsView.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "Styling/AppStyle.h"
#include "ToolMenus.h"
#include "ScopedTransaction.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "GenericPlatform/GenericPlatformApplicationMisc.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "HAL/FileManager.h"

const FName FAIMediaWorkflowEditorToolkit::GraphTabId(TEXT("AIMediaWorkflowEditor_Graph"));
const FName FAIMediaWorkflowEditorToolkit::DetailsTabId(TEXT("AIMediaWorkflowEditor_Details"));
const FName FAIMediaWorkflowEditorToolkit::JobsTabId(TEXT("AIMediaWorkflowEditor_Jobs"));

#define LOCTEXT_NAMESPACE "FAIMediaWorkflowEditorToolkit"

namespace
{
    class FAIMediaWorkflowEditorCommands final : public TCommands<FAIMediaWorkflowEditorCommands>
    {
    public:
        FAIMediaWorkflowEditorCommands()
            : TCommands<FAIMediaWorkflowEditorCommands>(
                TEXT("AIMediaWorkflowEditorCommands"),
                NSLOCTEXT("AIMediaWorkflowEditorToolkit", "AIMediaWorkflowEditorCommands", "AI Media Workflow Editor Commands"),
                NAME_None,
                FAppStyle::GetAppStyleSetName())
        {
        }

        virtual void RegisterCommands() override
        {
#if PLATFORM_MAC
            UI_COMMAND(CutNodes, "Cut Nodes", "Cut selected nodes", EUserInterfaceActionType::Button, FInputChord(EModifierKey::Control, EKeys::X));
            UI_COMMAND(CopyNodes, "Copy Nodes", "Copy selected nodes", EUserInterfaceActionType::Button, FInputChord(EModifierKey::Control, EKeys::C));
            UI_COMMAND(PasteNodes, "Paste Nodes", "Paste nodes", EUserInterfaceActionType::Button, FInputChord(EModifierKey::Control, EKeys::V));
            UI_COMMAND(DuplicateNodes, "Duplicate Nodes", "Duplicate selected nodes", EUserInterfaceActionType::Button, FInputChord(EModifierKey::Control, EKeys::D));
#else
            UI_COMMAND(CutNodes, "Cut Nodes", "Cut selected nodes", EUserInterfaceActionType::Button, FInputChord(EModifierKey::Control, EKeys::X));
            UI_COMMAND(CopyNodes, "Copy Nodes", "Copy selected nodes", EUserInterfaceActionType::Button, FInputChord(EModifierKey::Control, EKeys::C));
            UI_COMMAND(PasteNodes, "Paste Nodes", "Paste nodes", EUserInterfaceActionType::Button, FInputChord(EModifierKey::Control, EKeys::V));
            UI_COMMAND(DuplicateNodes, "Duplicate Nodes", "Duplicate selected nodes", EUserInterfaceActionType::Button, FInputChord(EModifierKey::Control, EKeys::D));
#endif
        }

        TSharedPtr<FUICommandInfo> CutNodes;
        TSharedPtr<FUICommandInfo> CopyNodes;
        TSharedPtr<FUICommandInfo> PasteNodes;
        TSharedPtr<FUICommandInfo> DuplicateNodes;
    };

    static bool CanParticipateInClipboardOperation(const UEdGraphNode* Node)
    {
        return Node && Node->CanDuplicateNode();
    }

    static bool HasUpstreamConnection(UAIMediaGraphNode* Node)
    {
        if (!Node)
        {
            return false;
        }

        for (UEdGraphPin* Pin : Node->Pins)
        {
            if (!Pin || Pin->Direction != EGPD_Input)
            {
                continue;
            }

            if (!Pin->LinkedTo.IsEmpty())
            {
                return true;
            }
        }

        return false;
    }

    static bool HasSelectableImageGallery(const EAIMediaPreviewMediaKind PreviewKind, const TArray<FString>& SequenceFiles)
    {
        return PreviewKind == EAIMediaPreviewMediaKind::Image && SequenceFiles.Num() > 1;
    }

    static void NormalizeImageGenerationPreviewProgress(const UAIMediaGraphNode* Node, FAIMediaNodeProgressInfo& InOutProgress)
    {
        if (!Cast<UAIMediaImageGenerationNode>(Node) || InOutProgress.PreviewSequenceFiles.Num() <= 1)
        {
            return;
        }

        InOutProgress.PreviewKind = EAIMediaPreviewMediaKind::Image;
        const int32 ClampedIndex = FMath::Clamp(InOutProgress.PreviewFrameIndex, 0, InOutProgress.PreviewSequenceFiles.Num() - 1);
        InOutProgress.PreviewFrameIndex = ClampedIndex;
        InOutProgress.PreviewFilePath = InOutProgress.PreviewSequenceFiles[ClampedIndex];
    }

    static void ApplySnapshotToProgress(
        const FAIMediaNodeOutputSnapshot& Snapshot,
        const FAIMediaNodeViewState* ViewState,
        FAIMediaNodeProgressInfo& OutProgress)
    {
        if (!Snapshot.bOutputReady)
        {
            return;
        }

        OutProgress.Status = EAIMediaNodeExecutionStatus::Succeeded;
        OutProgress.ProgressPercent = 100.f;
        OutProgress.CurrentStage = TEXT("Completed");
        OutProgress.StatusText = TEXT("Completed");
        OutProgress.ErrorMessage = Snapshot.ErrorMessage;
        OutProgress.UpdatedAt = Snapshot.UpdatedAt;
        OutProgress.OutputPath = Snapshot.PrimaryPath;
        OutProgress.PreviewKind = Snapshot.PreviewKind;
        OutProgress.PreviewPosterFilePath = Snapshot.PosterPath;
        OutProgress.PreviewSequenceFiles = Snapshot.ResolvedFiles;

        const int32 SelectedFrameIndex = ViewState ? FMath::Max(0, ViewState->SelectedFrameIndex) : 0;
        if ((Snapshot.PreviewKind == EAIMediaPreviewMediaKind::FrameSequence || HasSelectableImageGallery(Snapshot.PreviewKind, Snapshot.ResolvedFiles))
            && !Snapshot.ResolvedFiles.IsEmpty())
        {
            const int32 ClampedIndex = FMath::Clamp(SelectedFrameIndex, 0, Snapshot.ResolvedFiles.Num() - 1);
            OutProgress.PreviewFrameIndex = ClampedIndex;
            OutProgress.PreviewFilePath = Snapshot.ResolvedFiles[ClampedIndex];
        }
        else
        {
            OutProgress.PreviewFrameIndex = 0;
            OutProgress.PreviewFilePath = !Snapshot.PreviewPath.IsEmpty()
                ? Snapshot.PreviewPath
                : Snapshot.PrimaryPath;
        }
    }

    static bool IsInFlightStatus(const EAIMediaNodeExecutionStatus Status)
    {
        return Status == EAIMediaNodeExecutionStatus::Queued
            || Status == EAIMediaNodeExecutionStatus::Running;
    }

    static bool DoesJobPreviewDataExist(const FAIMediaJob& Job)
    {
        auto HasExistingFile = [](const FString& FilePath) -> bool
        {
            return !FilePath.IsEmpty() && IFileManager::Get().FileExists(*FilePath);
        };

        if (Job.PreviewKind == EAIMediaPreviewMediaKind::FrameSequence
            || HasSelectableImageGallery(Job.PreviewKind, Job.PreviewSequenceFiles))
        {
            for (const FString& FilePath : Job.PreviewSequenceFiles)
            {
                if (HasExistingFile(FilePath))
                {
                    return true;
                }
            }
        }

        if (HasExistingFile(Job.PreviewFilePath) || HasExistingFile(Job.PreviewPosterFilePath))
        {
            return true;
        }

        if (!Job.OutputPath.IsEmpty())
        {
            if (IFileManager::Get().DirectoryExists(*Job.OutputPath) || IFileManager::Get().FileExists(*Job.OutputPath))
            {
                return true;
            }
        }

        return false;
    }

    static EAIMediaDataType InferDataTypeFromJob(const FAIMediaJob& Job)
    {
        switch (Job.PreviewKind)
        {
        case EAIMediaPreviewMediaKind::Image:
            return EAIMediaDataType::Image;
        case EAIMediaPreviewMediaKind::FrameSequence:
            return EAIMediaDataType::FrameSequence;
        case EAIMediaPreviewMediaKind::Video:
            return EAIMediaDataType::Video;
        case EAIMediaPreviewMediaKind::None:
        default:
            break;
        }

        if (Job.PreviewSequenceFiles.Num() > 1)
        {
            return EAIMediaDataType::FrameSequence;
        }

        if (!Job.PreviewFilePath.IsEmpty())
        {
            const FString Extension = FPaths::GetExtension(Job.PreviewFilePath, false).ToLower();
            if (Extension == TEXT("mp4") || Extension == TEXT("mov") || Extension == TEXT("avi") || Extension == TEXT("mkv") || Extension == TEXT("wmv"))
            {
                return EAIMediaDataType::Video;
            }

            return EAIMediaDataType::Image;
        }

        return EAIMediaDataType::None;
    }

    static bool MigrateLegacySuccessfulJobToSnapshot(UAIMediaWorkflowAsset* WorkflowAsset, const FAIMediaJob& Job)
    {
        if (!WorkflowAsset
            || !Job.NodeId.IsValid()
            || Job.Status != EAIMediaNodeExecutionStatus::Succeeded
            || !DoesJobPreviewDataExist(Job))
        {
            return false;
        }

        FAIMediaNodeOutputSnapshot Snapshot;
        Snapshot.DataType = InferDataTypeFromJob(Job);
        Snapshot.PrimaryPath = !Job.OutputPath.IsEmpty() ? Job.OutputPath : Job.PreviewFilePath;
        Snapshot.ResolvedFiles = Job.PreviewSequenceFiles;
        if (Snapshot.ResolvedFiles.IsEmpty() && !Job.PreviewFilePath.IsEmpty())
        {
            Snapshot.ResolvedFiles.Add(Job.PreviewFilePath);
        }
        Snapshot.PreviewKind = Job.PreviewKind;
        Snapshot.PreviewPath = Job.PreviewFilePath;
        Snapshot.PosterPath = Job.PreviewPosterFilePath;
        Snapshot.bOutputReady = true;
        Snapshot.UpdatedAt = Job.UpdatedAt;
        Snapshot.ErrorMessage = Job.ErrorMessage;

        WorkflowAsset->SetNodeOutputSnapshot(Job.NodeId, Snapshot);

        if ((Snapshot.PreviewKind == EAIMediaPreviewMediaKind::FrameSequence || HasSelectableImageGallery(Snapshot.PreviewKind, Snapshot.ResolvedFiles))
            && !Snapshot.ResolvedFiles.IsEmpty())
        {
            const FAIMediaNodeViewState* ExistingViewState = WorkflowAsset->FindNodeViewState(Job.NodeId);
            if (!ExistingViewState || ExistingViewState->UpdatedAt <= Job.UpdatedAt)
            {
                int32 SelectedFrameIndex = Job.PreviewFrameIndex;
                if (SelectedFrameIndex < 0 || SelectedFrameIndex >= Snapshot.ResolvedFiles.Num())
                {
                    SelectedFrameIndex = Snapshot.ResolvedFiles.IndexOfByKey(Job.PreviewFilePath);
                }

                FAIMediaNodeViewState ViewState = ExistingViewState ? *ExistingViewState : FAIMediaNodeViewState{};
                ViewState.SelectedFrameIndex = FMath::Clamp(SelectedFrameIndex, 0, Snapshot.ResolvedFiles.Num() - 1);
                ViewState.UpdatedAt = Job.UpdatedAt;
                WorkflowAsset->SetNodeViewState(Job.NodeId, ViewState);
            }
        }

        return true;
    }

    static void ApplyJobExecutionStateToProgress(const FAIMediaJob& Job, FAIMediaNodeProgressInfo& OutProgress)
    {
        OutProgress.Status = Job.Status;
        OutProgress.ProgressPercent = Job.ProgressPercent;
        OutProgress.CurrentStage = Job.CurrentStage;
        OutProgress.StatusText = Job.StatusText;
        OutProgress.ErrorMessage = Job.ErrorMessage;
        OutProgress.StartedAt = Job.StartedAt;
        OutProgress.UpdatedAt = Job.UpdatedAt;
        OutProgress.OutputPath = Job.OutputPath;
    }

    static void ApplyLegacyJobPreviewToProgress(
        const FAIMediaJob& Job,
        const FAIMediaNodeViewState* ViewState,
        FAIMediaNodeProgressInfo& OutProgress)
    {
        OutProgress.PreviewFilePath = Job.PreviewFilePath;
        OutProgress.PreviewKind = Job.PreviewKind;
        OutProgress.PreviewSequenceFiles = Job.PreviewSequenceFiles;
        OutProgress.PreviewFrameIndex = Job.PreviewFrameIndex;
        OutProgress.SecondaryPreviewFilePath = Job.SecondaryPreviewFilePath;
        OutProgress.SecondaryPreviewKind = Job.SecondaryPreviewKind;
        OutProgress.SecondaryPreviewSequenceFiles = Job.SecondaryPreviewSequenceFiles;
        OutProgress.SecondaryPreviewFrameIndex = Job.SecondaryPreviewFrameIndex;
        OutProgress.PreviewPosterFilePath = Job.PreviewPosterFilePath;

        if (ViewState
            && (OutProgress.PreviewKind == EAIMediaPreviewMediaKind::FrameSequence
                || HasSelectableImageGallery(OutProgress.PreviewKind, OutProgress.PreviewSequenceFiles))
            && !OutProgress.PreviewSequenceFiles.IsEmpty())
        {
            const int32 ClampedIndex = FMath::Clamp(ViewState->SelectedFrameIndex, 0, OutProgress.PreviewSequenceFiles.Num() - 1);
            OutProgress.PreviewFrameIndex = ClampedIndex;
            OutProgress.PreviewFilePath = OutProgress.PreviewSequenceFiles[ClampedIndex];
            OutProgress.UpdatedAt = FMath::Max(OutProgress.UpdatedAt, ViewState->UpdatedAt);
        }
    }

    static void ApplyStaleInFlightJobToProgress(const FAIMediaJob& Job, FAIMediaNodeProgressInfo& OutProgress)
    {
        ApplyJobExecutionStateToProgress(Job, OutProgress);
        OutProgress.Status = EAIMediaNodeExecutionStatus::Failed;
        OutProgress.CurrentStage = TEXT("Needs Retry");
        OutProgress.StatusText = TEXT("Needs Retry");
        OutProgress.ErrorMessage = TEXT("Previous session ended before this job completed. Please run again.");
    }

    static bool ApplyResolvedRealtimeProgress(UAIMediaWorkflowAsset* WorkflowAsset, UAIMediaGraphNode* Node)
    {
        if (!WorkflowAsset || !Node || !Node->IsRealtimeNode())
        {
            return false;
        }

        FAIMediaNodeProgressInfo ProgressInfo = Node->ProgressInfo;
        if (!AIMediaPreviewResolver::ApplyResolvedRealtimePreviewToProgress(WorkflowAsset, Node, ProgressInfo))
        {
            return false;
        }
        Node->ApplyProgress(ProgressInfo);
        return true;
    }

    struct FOfflineRestoreState
    {
        const FAIMediaNodeOutputSnapshot* Snapshot = nullptr;
        const FAIMediaNodeViewState* ViewState = nullptr;
        const FAIMediaJob* Job = nullptr;
        bool bHasSnapshot = false;
        bool bHasStaleInFlightJob = false;
        bool bCanUseLegacySuccessfulJob = false;
    };

    static FOfflineRestoreState BuildOfflineRestoreState(
        UAIMediaWorkflowAsset* WorkflowAsset,
        UAIMediaGraphNode* Node,
        const TMap<FGuid, FAIMediaJob>& LatestJobsByNode,
        const TSet<FGuid>& LiveSubsystemJobIds)
    {
        FOfflineRestoreState State;
        if (!WorkflowAsset || !Node)
        {
            return State;
        }

        State.Snapshot = WorkflowAsset->FindNodeOutputSnapshot(Node->NodeGuid);
        State.ViewState = WorkflowAsset->FindNodeViewState(Node->NodeGuid);
        State.Job = LatestJobsByNode.Find(Node->NodeGuid);
        State.bHasSnapshot = State.Snapshot && State.Snapshot->bOutputReady;
        State.bHasStaleInFlightJob = State.Job
            && IsInFlightStatus(State.Job->Status)
            && !LiveSubsystemJobIds.Contains(State.Job->JobId);
        State.bCanUseLegacySuccessfulJob = State.Job
            && State.Job->Status == EAIMediaNodeExecutionStatus::Succeeded
            && DoesJobPreviewDataExist(*State.Job);
        return State;
    }

    static bool TryPromoteLegacyOfflineSuccessToSnapshot(
        UAIMediaWorkflowAsset* WorkflowAsset,
        const FAIMediaJob* Job,
        FOfflineRestoreState& InOutState)
    {
        if (!WorkflowAsset || !Job || InOutState.bHasSnapshot || !InOutState.bCanUseLegacySuccessfulJob)
        {
            return false;
        }

        if (!MigrateLegacySuccessfulJobToSnapshot(WorkflowAsset, *Job))
        {
            return false;
        }

        InOutState.Snapshot = WorkflowAsset->FindNodeOutputSnapshot(Job->NodeId);
        InOutState.ViewState = WorkflowAsset->FindNodeViewState(Job->NodeId);
        InOutState.bHasSnapshot = InOutState.Snapshot && InOutState.Snapshot->bOutputReady;
        return InOutState.bHasSnapshot;
    }

    static bool TryApplyOfflineSnapshotRestore(UAIMediaGraphNode* Node, const FOfflineRestoreState& State)
    {
        if (!Node || !State.bHasSnapshot || !State.Snapshot)
        {
            return false;
        }

        if (State.Job && State.Job->Status != EAIMediaNodeExecutionStatus::Succeeded && State.Snapshot->UpdatedAt < State.Job->UpdatedAt)
        {
            return false;
        }

        FAIMediaNodeProgressInfo ProgressInfo;
        ApplySnapshotToProgress(*State.Snapshot, State.ViewState, ProgressInfo);
        NormalizeImageGenerationPreviewProgress(Node, ProgressInfo);
        if (ProgressInfo.Status == EAIMediaNodeExecutionStatus::Idle)
        {
            return false;
        }

        Node->ApplyProgress(ProgressInfo);
        return true;
    }

    static bool TryApplyOfflineJobRestore(UAIMediaGraphNode* Node, const FOfflineRestoreState& State)
    {
        if (!Node || !State.Job)
        {
            return false;
        }

        FAIMediaNodeProgressInfo ProgressInfo;
        if (State.bHasStaleInFlightJob)
        {
            ApplyStaleInFlightJobToProgress(*State.Job, ProgressInfo);
            NormalizeImageGenerationPreviewProgress(Node, ProgressInfo);
            Node->ApplyProgress(ProgressInfo);
            return true;
        }

        ApplyJobExecutionStateToProgress(*State.Job, ProgressInfo);
        if (State.Job->Status == EAIMediaNodeExecutionStatus::Succeeded)
        {
            if (!State.bCanUseLegacySuccessfulJob)
            {
                Node->ResetExecutionState();
                return true;
            }

            ApplyLegacyJobPreviewToProgress(*State.Job, State.ViewState, ProgressInfo);
        }

        NormalizeImageGenerationPreviewProgress(Node, ProgressInfo);

        Node->ApplyProgress(ProgressInfo);
        return true;
    }
}

FAIMediaWorkflowEditorToolkit::FAIMediaWorkflowEditorToolkit(UAIMediaWorkflowAsset* InAsset)
    : WorkflowAsset(InAsset)
{
}

FAIMediaWorkflowEditorToolkit::~FAIMediaWorkflowEditorToolkit()
{
    if (GEditor)
    {
        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            Subsystem->OnJobsChanged().Remove(JobsChangedHandle);
            Subsystem->OnNodeRefreshRequested().Remove(NodeRefreshHandle);
        }
    }
}

void FAIMediaWorkflowEditorToolkit::InitEditor(const EToolkitMode::Type Mode, const TSharedPtr<IToolkitHost>& InitToolkitHost)
{
    BindCommands();

    FPropertyEditorModule& PropertyEditorModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
    FDetailsViewArgs DetailsArgs;
    DetailsArgs.bHideSelectionTip = true;
    DetailsView = PropertyEditorModule.CreateDetailView(DetailsArgs);
    DetailsView->OnFinishedChangingProperties().AddSP(this, &FAIMediaWorkflowEditorToolkit::HandleDetailsFinishedChangingProperties);
    DetailsView->SetObject(WorkflowAsset);

    FGraphAppearanceInfo AppearanceInfo;
    AppearanceInfo.CornerText = LOCTEXT("GraphCornerText", "AI Media");

    SGraphEditor::FGraphEditorEvents Events;
    Events.OnSelectionChanged = SGraphEditor::FOnSelectionChanged::CreateSP(this, &FAIMediaWorkflowEditorToolkit::HandleSelectionChanged);
    Events.OnFocused = SGraphEditor::FOnFocused::CreateSP(this, &FAIMediaWorkflowEditorToolkit::HandleGraphEditorFocused);
    Events.OnNodeSingleClicked = SGraphEditor::FOnNodeSingleClicked::CreateSP(this, &FAIMediaWorkflowEditorToolkit::HandleGraphNodeSingleClicked);

    GraphEditor = SNew(SGraphEditor)
        .AdditionalCommands(GraphEditorCommands)
        .Appearance(AppearanceInfo)
        .GraphToEdit(WorkflowAsset->Graph.Get())
        .GraphEvents(Events);
    FocusedGraphEditor = GraphEditor;

    const TSharedRef<FTabManager::FLayout> Layout = FTabManager::NewLayout("AIMediaWorkflowEditorLayout_v1")
        ->AddArea
        (
            FTabManager::NewPrimaryArea()
            ->SetOrientation(Orient_Horizontal)
            ->Split
            (
                FTabManager::NewStack()
                ->SetSizeCoefficient(0.7f)
                ->AddTab(GraphTabId, ETabState::OpenedTab)
            )
            ->Split
            (
                FTabManager::NewSplitter()
                ->SetOrientation(Orient_Vertical)
                ->SetSizeCoefficient(0.3f)
                ->Split(FTabManager::NewStack()->AddTab(DetailsTabId, ETabState::OpenedTab))
                ->Split(FTabManager::NewStack()->AddTab(JobsTabId, ETabState::OpenedTab))
            )
        );

    InitAssetEditor(Mode, InitToolkitHost, TEXT("AIMediaWorkflowEditor"), Layout, true, true, WorkflowAsset);
    ExtendToolbar();
    RegenerateMenusAndToolbars();

    if (GEditor)
    {
        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            JobsChangedHandle = Subsystem->OnJobsChanged().AddRaw(this, &FAIMediaWorkflowEditorToolkit::HandleJobsChanged);
            NodeRefreshHandle = Subsystem->OnNodeRefreshRequested().AddRaw(this, &FAIMediaWorkflowEditorToolkit::HandleNodeRefreshRequested);
        }
    }

    RefreshJobs();
}

FName FAIMediaWorkflowEditorToolkit::GetToolkitFName() const
{
    return TEXT("AIMediaWorkflowEditor");
}

FText FAIMediaWorkflowEditorToolkit::GetBaseToolkitName() const
{
    return LOCTEXT("ToolkitName", "AI Media Workflow");
}

FString FAIMediaWorkflowEditorToolkit::GetWorldCentricTabPrefix() const
{
    return TEXT("AI Media ");
}

FLinearColor FAIMediaWorkflowEditorToolkit::GetWorldCentricTabColorScale() const
{
    return FLinearColor(0.18f, 0.38f, 0.72f);
}

void FAIMediaWorkflowEditorToolkit::RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
    FAssetEditorToolkit::RegisterTabSpawners(InTabManager);
    InTabManager->RegisterTabSpawner(GraphTabId, FOnSpawnTab::CreateSP(this, &FAIMediaWorkflowEditorToolkit::SpawnGraphTab))
        .SetDisplayName(LOCTEXT("GraphTabLabel", "Canvas"));
    InTabManager->RegisterTabSpawner(DetailsTabId, FOnSpawnTab::CreateSP(this, &FAIMediaWorkflowEditorToolkit::SpawnDetailsTab))
        .SetDisplayName(LOCTEXT("DetailsTabLabel", "Details"));
    InTabManager->RegisterTabSpawner(JobsTabId, FOnSpawnTab::CreateSP(this, &FAIMediaWorkflowEditorToolkit::SpawnJobsTab))
        .SetDisplayName(LOCTEXT("JobsTabLabel", "Jobs"));
}

void FAIMediaWorkflowEditorToolkit::UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
    FAssetEditorToolkit::UnregisterTabSpawners(InTabManager);
    InTabManager->UnregisterTabSpawner(GraphTabId);
    InTabManager->UnregisterTabSpawner(DetailsTabId);
    InTabManager->UnregisterTabSpawner(JobsTabId);
}

void FAIMediaWorkflowEditorToolkit::Tick(float DeltaTime)
{
}

TStatId FAIMediaWorkflowEditorToolkit::GetStatId() const
{
    RETURN_QUICK_DECLARE_CYCLE_STAT(FAIMediaWorkflowEditorToolkit, STATGROUP_Tickables);
}

TSharedRef<SDockTab> FAIMediaWorkflowEditorToolkit::SpawnGraphTab(const FSpawnTabArgs& Args)
{
    return SNew(SDockTab)
        [
            GraphEditor.ToSharedRef()
        ];
}

TSharedRef<SDockTab> FAIMediaWorkflowEditorToolkit::SpawnDetailsTab(const FSpawnTabArgs& Args)
{
    return SNew(SDockTab)
        [
            DetailsView.ToSharedRef()
        ];
}

TSharedRef<SDockTab> FAIMediaWorkflowEditorToolkit::SpawnJobsTab(const FSpawnTabArgs& Args)
{
    return SNew(SDockTab)
        [
            SNew(SBorder)
            .Padding(4.f)
            [
                SAssignNew(JobsListView, SListView<TSharedPtr<FAIMediaJob>>)
                .ListItemsSource(&JobItems)
                .OnGenerateRow(this, &FAIMediaWorkflowEditorToolkit::GenerateJobRow)
            ]
        ];
}

void FAIMediaWorkflowEditorToolkit::BindCommands()
{
    if (!FAIMediaWorkflowEditorCommands::IsRegistered())
    {
        FAIMediaWorkflowEditorCommands::Register();
    }

    const TSharedRef<FUICommandList>& CommandList = GetToolkitCommands();
    const FAIMediaWorkflowEditorCommands& AIMediaCommands = FAIMediaWorkflowEditorCommands::Get();
    CommandList->MapAction(
        FGenericCommands::Get().Cut,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CutSelectedNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanCutSelectedNodes));
    CommandList->MapAction(
        FGenericCommands::Get().Copy,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CopySelectedNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanCopySelectedNodes));
    CommandList->MapAction(
        FGenericCommands::Get().Paste,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::PasteNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanPasteNodes));
    CommandList->MapAction(
        FGenericCommands::Get().Duplicate,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::DuplicateSelectedNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanDuplicateSelectedNodes));
    CommandList->MapAction(
        FGenericCommands::Get().Delete,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::DeleteSelectedNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanDeleteSelectedNodes));

    GraphEditorCommands = MakeShared<FUICommandList>();
    GraphEditorCommands->MapAction(
        FGenericCommands::Get().Cut,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CutSelectedNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanCutSelectedNodes));
    GraphEditorCommands->MapAction(
        FGenericCommands::Get().Copy,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CopySelectedNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanCopySelectedNodes));
    GraphEditorCommands->MapAction(
        FGenericCommands::Get().Paste,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::PasteNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanPasteNodes));
    GraphEditorCommands->MapAction(
        FGenericCommands::Get().Duplicate,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::DuplicateSelectedNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanDuplicateSelectedNodes));
    GraphEditorCommands->MapAction(
        FGenericCommands::Get().Delete,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::DeleteSelectedNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanDeleteSelectedNodes));
    GraphEditorCommands->MapAction(
        AIMediaCommands.CutNodes,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CutSelectedNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanCutSelectedNodes));
    GraphEditorCommands->MapAction(
        AIMediaCommands.CopyNodes,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CopySelectedNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanCopySelectedNodes));
    GraphEditorCommands->MapAction(
        AIMediaCommands.PasteNodes,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::PasteNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanPasteNodes));
    GraphEditorCommands->MapAction(
        AIMediaCommands.DuplicateNodes,
        FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::DuplicateSelectedNodes),
        FCanExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::CanDuplicateSelectedNodes));
}

void FAIMediaWorkflowEditorToolkit::CutSelectedNodes()
{
    CopySelectedNodes();
    DeleteSelectedNodes();
}

bool FAIMediaWorkflowEditorToolkit::CanCutSelectedNodes() const
{
    return CanCopySelectedNodes() && CanDeleteSelectedNodes();
}

void FAIMediaWorkflowEditorToolkit::CopySelectedNodes()
{
    DuplicateSelectedNodesToSide();
}

bool FAIMediaWorkflowEditorToolkit::CanCopySelectedNodes() const
{
    return CanDuplicateSelectedNodesToSide();
}

void FAIMediaWorkflowEditorToolkit::DuplicateSelectedNodesToSide()
{
    if (!GraphEditor.IsValid() || !WorkflowAsset || !WorkflowAsset->Graph)
    {
        return;
    }

    FGraphPanelSelectionSet SelectedNodes = GraphEditor->GetSelectedNodes();
    TArray<UAIMediaGraphNode*> SourceNodes;
    for (UObject* SelectedObject : SelectedNodes)
    {
        if (UAIMediaGraphNode* GraphNode = Cast<UAIMediaGraphNode>(SelectedObject))
        {
            if (CanParticipateInClipboardOperation(GraphNode))
            {
                SourceNodes.Add(GraphNode);
            }
        }
    }

    if (SourceNodes.IsEmpty())
    {
        return;
    }

    const FScopedTransaction Transaction(LOCTEXT("DuplicateAIMediaNodesToSide", "Duplicate AI Media Nodes To Side"));
    WorkflowAsset->Modify();
    WorkflowAsset->Graph->Modify();
    GraphEditor->ClearSelectionSet();

    for (UAIMediaGraphNode* SourceNode : SourceNodes)
    {
        if (UAIMediaGraphNode* DuplicatedNode = WorkflowAsset->DuplicateNode(SourceNode, 220, 24))
        {
            GraphEditor->SetNodeSelection(DuplicatedNode, true);
        }
    }

    GraphEditor->NotifyGraphChanged();
}

void FAIMediaWorkflowEditorToolkit::PasteNodes()
{
    TSharedPtr<SGraphEditor> ActiveGraphEditor = FocusedGraphEditor.Pin();
    if (!ActiveGraphEditor.IsValid())
    {
        ActiveGraphEditor = GraphEditor;
    }

    if (!ActiveGraphEditor.IsValid() || !WorkflowAsset || !WorkflowAsset->Graph)
    {
        return;
    }

    FString PastedText;
    FGenericPlatformApplicationMisc::ClipboardPaste(PastedText);
    if (PastedText.IsEmpty())
    {
        return;
    }

    const FScopedTransaction Transaction(LOCTEXT("PasteAIMediaNodes", "Paste AI Media Nodes"));
    WorkflowAsset->Modify();
    WorkflowAsset->Graph->Modify();

    ActiveGraphEditor->ClearSelectionSet();

    TSet<UEdGraphNode*> ImportedNodes;
    FEdGraphUtilities::ImportNodesFromText(WorkflowAsset->Graph.Get(), PastedText, ImportedNodes);

    const FVector2D PasteLocation = ActiveGraphEditor->GetPasteLocation2f();
    FVector2D AveragePosition(0.f, 0.f);
    int32 ImportedNodeCount = 0;
    for (UEdGraphNode* GraphNode : ImportedNodes)
    {
        if (!GraphNode)
        {
            continue;
        }

        AveragePosition.X += GraphNode->NodePosX;
        AveragePosition.Y += GraphNode->NodePosY;
        ++ImportedNodeCount;
    }

    if (ImportedNodeCount > 0)
    {
        AveragePosition /= static_cast<float>(ImportedNodeCount);
    }

    for (UEdGraphNode* GraphNode : ImportedNodes)
    {
        if (!GraphNode)
        {
            continue;
        }

        GraphNode->CreateNewGuid();
        GraphNode->NodePosX = GraphNode->NodePosX - AveragePosition.X + PasteLocation.X;
        GraphNode->NodePosY = GraphNode->NodePosY - AveragePosition.Y + PasteLocation.Y;
        GraphNode->SnapToGrid(16);
        ActiveGraphEditor->SetNodeSelection(GraphNode, true);
    }

    WorkflowAsset->Graph->NotifyGraphChanged();
    ActiveGraphEditor->NotifyGraphChanged();
}

bool FAIMediaWorkflowEditorToolkit::CanPasteNodes() const
{
    return false;
}

void FAIMediaWorkflowEditorToolkit::DuplicateSelectedNodes()
{
    CopySelectedNodes();
    PasteNodes();
}

bool FAIMediaWorkflowEditorToolkit::CanDuplicateSelectedNodes() const
{
    return CanDuplicateSelectedNodesToSide();
}

bool FAIMediaWorkflowEditorToolkit::CanDuplicateSelectedNodesToSide() const
{
    if (!GraphEditor.IsValid())
    {
        return false;
    }

    const FGraphPanelSelectionSet SelectedNodes = GraphEditor->GetSelectedNodes();
    for (UObject* SelectedObject : SelectedNodes)
    {
        if (const UEdGraphNode* GraphNode = Cast<UEdGraphNode>(SelectedObject))
        {
            if (CanParticipateInClipboardOperation(GraphNode))
            {
                return true;
            }
        }
    }

    return false;
}

void FAIMediaWorkflowEditorToolkit::DeleteSelectedNodes()
{
    if (!GraphEditor.IsValid() || !WorkflowAsset || !WorkflowAsset->Graph)
    {
        return;
    }

    const FGraphPanelSelectionSet SelectedNodes = GraphEditor->GetSelectedNodes();
    if (SelectedNodes.IsEmpty())
    {
        return;
    }

    const FScopedTransaction Transaction(LOCTEXT("DeleteAIMediaNodes", "Delete AI Media Nodes"));
    WorkflowAsset->Modify();
    WorkflowAsset->Graph->Modify();

    for (UObject* SelectedObject : SelectedNodes)
    {
        UEdGraphNode* GraphNode = Cast<UEdGraphNode>(SelectedObject);
        if (!GraphNode || !GraphNode->CanUserDeleteNode())
        {
            continue;
        }

        if (UAIMediaGraphNode* AIMediaNode = Cast<UAIMediaGraphNode>(GraphNode))
        {
            if (const UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(AIMediaNode))
            {
                if (MediaNode->Operation == EAIMediaMediaIOOperation::SnapshotFrame && GEditor)
                {
                    if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
                    {
                        Subsystem->ClearSnapshotFramePreviewCache(MediaNode->NodeGuid);
                    }
                }
            }

            WorkflowAsset->RemoveNode(AIMediaNode);
            continue;
        }

        GraphNode->Modify();
        GraphNode->DestroyNode();
    }

    GraphEditor->ClearSelectionSet();
    GraphEditor->NotifyGraphChanged();
}

bool FAIMediaWorkflowEditorToolkit::CanDeleteSelectedNodes() const
{
    if (!GraphEditor.IsValid())
    {
        return false;
    }

    const FGraphPanelSelectionSet SelectedNodes = GraphEditor->GetSelectedNodes();
    for (UObject* SelectedObject : SelectedNodes)
    {
        if (const UEdGraphNode* GraphNode = Cast<UEdGraphNode>(SelectedObject))
        {
            if (GraphNode->CanUserDeleteNode())
            {
                return true;
            }
        }
    }

    return false;
}

void FAIMediaWorkflowEditorToolkit::ExtendToolbar()
{
    TSharedRef<FExtender> Extender = MakeShared<FExtender>();
    Extender->AddToolBarExtension(
        "Asset",
        EExtensionHook::After,
        GetToolkitCommands(),
        FToolBarExtensionDelegate::CreateLambda([this](FToolBarBuilder& ToolbarBuilder)
        {
            ToolbarBuilder.AddToolBarButton(
                FUIAction(FExecuteAction::CreateSP(this, &FAIMediaWorkflowEditorToolkit::HandleExecuteWorkflow)),
                NAME_None,
                LOCTEXT("ExecuteWorkflowLabel", "Run Workflow"),
                LOCTEXT("ExecuteWorkflowTooltip", "Execute the workflow graph and track node-level progress."),
                FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Play")
            );
        }));
    AddToolbarExtender(Extender);
}

void FAIMediaWorkflowEditorToolkit::HandleExecuteWorkflow()
{
    if (GEditor)
    {
        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            Subsystem->ExecuteWorkflow(WorkflowAsset);
        }
    }
}

void FAIMediaWorkflowEditorToolkit::HandleSelectionChanged(const TSet<UObject*>& NewSelection)
{
    TArray<UObject*> SelectedObjects;
    for (UObject* Object : NewSelection)
    {
        SelectedObjects.Add(Object);
    }
    if (SelectedObjects.IsEmpty())
    {
        SelectedObjects.Add(WorkflowAsset);
    }

    DetailsView->SetObjects(SelectedObjects);
}

void FAIMediaWorkflowEditorToolkit::HandleDetailsFinishedChangingProperties(const FPropertyChangedEvent& PropertyChangedEvent)
{
    const FProperty* ChangedProperty = PropertyChangedEvent.Property;
    if (!ChangedProperty || !GEditor)
    {
        return;
    }

    const FName ChangedPropertyName = ChangedProperty->GetFName();
    const bool bImportSourceChanged =
        ChangedPropertyName == GET_MEMBER_NAME_CHECKED(UAIMediaMediaIONode, SourceFile) ||
        ChangedPropertyName == GET_MEMBER_NAME_CHECKED(UAIMediaMediaIONode, SourceDirectory) ||
        ChangedPropertyName == GET_MEMBER_NAME_CHECKED(UAIMediaMediaIONode, SequenceWildcard);

    if (!bImportSourceChanged)
    {
        return;
    }

    if (PropertyChangedEvent.GetNumObjectsBeingEdited() != 1)
    {
        return;
    }

    const UObject* EditedObject = PropertyChangedEvent.GetObjectBeingEdited(0);
    UAIMediaMediaIONode* MediaNode = Cast<UAIMediaMediaIONode>(const_cast<UObject*>(EditedObject));
    if (!MediaNode || !MediaNode->IsImportOperation())
    {
        return;
    }

    if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
    {
        Subsystem->ExecuteNodeOnly(WorkflowAsset, MediaNode);
    }
}

void FAIMediaWorkflowEditorToolkit::HandleGraphEditorFocused(const TSharedRef<SGraphEditor>& InFocusedGraphEditor)
{
    FocusedGraphEditor = InFocusedGraphEditor;
}

void FAIMediaWorkflowEditorToolkit::HandleGraphNodeSingleClicked(UObject* ClickedObject)
{
    if (GraphEditor.IsValid())
    {
        FocusedGraphEditor = GraphEditor;
        FSlateApplication::Get().SetKeyboardFocus(GraphEditor.ToSharedRef(), EFocusCause::SetDirectly);
    }
}

void FAIMediaWorkflowEditorToolkit::RefreshJobs()
{
    JobItems.Reset();
    RebuildJobItems(true);

    if (JobsListView.IsValid())
    {
        JobsListView->RequestListRefresh();
    }

    RestoreLatestNodeVisualState();
}

void FAIMediaWorkflowEditorToolkit::RebuildJobItems(bool bIncludeHistory)
{
    TArray<FAIMediaJob> LatestJobs;
    if (GEditor)
    {
        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            const FString WorkflowPath = WorkflowAsset ? WorkflowAsset->GetPathName() : FString();
            LatestJobs = Subsystem->GetJobsForWorkflow(WorkflowPath);
        }
    }

    if (bIncludeHistory && WorkflowAsset)
    {
        for (const FAIMediaJob& Job : WorkflowAsset->JobHistory)
        {
            const bool bExists = LatestJobs.ContainsByPredicate([&Job](const FAIMediaJob& Item)
            {
                return Item.JobId == Job.JobId;
            });

            if (!bExists)
            {
                LatestJobs.Add(Job);
            }
        }
    }

    LatestJobs.Sort([](const FAIMediaJob& A, const FAIMediaJob& B)
    {
        if (A.StartedAt != B.StartedAt)
        {
            return A.StartedAt > B.StartedAt;
        }
        return A.JobId.ToString(EGuidFormats::Digits) > B.JobId.ToString(EGuidFormats::Digits);
    });

    TArray<TSharedPtr<FAIMediaJob>> NewItems;
    NewItems.Reserve(LatestJobs.Num());
    for (const FAIMediaJob& Job : LatestJobs)
    {
        TSharedPtr<FAIMediaJob> ExistingItem = JobItems.FindByPredicate([&Job](const TSharedPtr<FAIMediaJob>& Item)
        {
            return Item.IsValid() && Item->JobId == Job.JobId;
        }) ? *JobItems.FindByPredicate([&Job](const TSharedPtr<FAIMediaJob>& Item)
        {
            return Item.IsValid() && Item->JobId == Job.JobId;
        }) : nullptr;

        if (ExistingItem.IsValid())
        {
            *ExistingItem = Job;
            NewItems.Add(ExistingItem);
        }
        else
        {
            NewItems.Add(MakeShared<FAIMediaJob>(Job));
        }
    }

    JobItems = MoveTemp(NewItems);
}

void FAIMediaWorkflowEditorToolkit::RestoreLatestNodeVisualState()
{
    RestoreNodeVisualStateForWorkflow(WorkflowAsset, GraphEditor);
}

void FAIMediaWorkflowEditorToolkit::RestoreNodeVisualStateForWorkflow(UAIMediaWorkflowAsset* WorkflowAsset, const TSharedPtr<SGraphEditor>& GraphEditor)
{
    if (!WorkflowAsset)
    {
        return;
    }

    TMap<FGuid, FAIMediaJob> LatestJobsByNode;
    TSet<FGuid> LiveSubsystemJobIds;
    const auto AccumulateLatestJob = [&LatestJobsByNode](const FAIMediaJob& Job)
    {
        if (!Job.NodeId.IsValid())
        {
            return;
        }

        if (FAIMediaJob* ExistingJob = LatestJobsByNode.Find(Job.NodeId))
        {
            if (Job.UpdatedAt > ExistingJob->UpdatedAt)
            {
                *ExistingJob = Job;
            }
        }
        else
        {
            LatestJobsByNode.Add(Job.NodeId, Job);
        }
    };

    if (GEditor)
    {
        if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
        {
            for (const FAIMediaJob& Job : Subsystem->GetJobsForWorkflow(WorkflowAsset->GetPathName()))
            {
                LiveSubsystemJobIds.Add(Job.JobId);
                AccumulateLatestJob(Job);
            }
        }
    }

    for (const FAIMediaJob& Job : WorkflowAsset->JobHistory)
    {
        AccumulateLatestJob(Job);
    }

    for (UAIMediaGraphNode* Node : WorkflowAsset->GetNodes())
    {
        if (!Node)
        {
            continue;
        }

        if (Node->IsRealtimeNode())
        {
            if (!HasUpstreamConnection(Node))
            {
                Node->ResetExecutionState();
                continue;
            }

            if (!ApplyResolvedRealtimeProgress(WorkflowAsset, Node))
            {
                Node->ResetExecutionState();
            }
            continue;
        }

        FOfflineRestoreState RestoreState = BuildOfflineRestoreState(WorkflowAsset, Node, LatestJobsByNode, LiveSubsystemJobIds);
        TryPromoteLegacyOfflineSuccessToSnapshot(WorkflowAsset, RestoreState.Job, RestoreState);

        if (TryApplyOfflineSnapshotRestore(Node, RestoreState))
        {
            continue;
        }

        if (TryApplyOfflineJobRestore(Node, RestoreState))
        {
            continue;
        }

        if (RestoreState.bHasSnapshot && RestoreState.Snapshot)
        {
            FAIMediaNodeProgressInfo ProgressInfo;
            ApplySnapshotToProgress(*RestoreState.Snapshot, RestoreState.ViewState, ProgressInfo);
            if (ProgressInfo.Status != EAIMediaNodeExecutionStatus::Idle)
            {
                Node->ApplyProgress(ProgressInfo);
            }
        }
    }

    if (GraphEditor.IsValid())
    {
        GraphEditor->NotifyGraphChanged();
    }
}

void FAIMediaWorkflowEditorToolkit::HandleJobsChanged()
{
    RebuildJobItems(false);

    if (JobsListView.IsValid())
    {
        JobsListView->RequestListRefresh();
    }
}

void FAIMediaWorkflowEditorToolkit::HandleNodeRefreshRequested(const FAIMediaNodeRefreshNotification& Notification)
{
    RebuildJobItems(true);

    if (JobsListView.IsValid())
    {
        JobsListView->RequestListRefresh();
    }

    const bool bShouldPreserveLiveRealtimeState =
        Notification.Status == EAIMediaNodeExecutionStatus::Queued
        || Notification.Status == EAIMediaNodeExecutionStatus::Running;

    if (!bShouldPreserveLiveRealtimeState)
    {
        RestoreLatestNodeVisualState();
    }

    if (GraphEditor.IsValid())
    {
        GraphEditor->NotifyGraphChanged();
    }
}

FReply FAIMediaWorkflowEditorToolkit::HandleJobDoubleClicked(TSharedPtr<FAIMediaJob> InJob)
{
    if (!InJob.IsValid() || !GraphEditor.IsValid() || !WorkflowAsset || !WorkflowAsset->Graph)
    {
        return FReply::Unhandled();
    }

    for (UEdGraphNode* Node : WorkflowAsset->Graph->Nodes)
    {
        if (Node && Node->NodeGuid == InJob->NodeId)
        {
            GraphEditor->JumpToNode(Node, false);
            break;
        }
    }

    return FReply::Handled();
}

TSharedRef<ITableRow> FAIMediaWorkflowEditorToolkit::GenerateJobRow(TSharedPtr<FAIMediaJob> InJob, const TSharedRef<STableViewBase>& OwnerTable)
{
    const FString ProgressText = InJob.IsValid() ? FString::Printf(TEXT("%.0f%%"), InJob->ProgressPercent) : FString();

    return SNew(STableRow<TSharedPtr<FAIMediaJob>>, OwnerTable)
        [
            SNew(SButton)
            .ButtonStyle(FAppStyle::Get(), "SimpleButton")
            .OnClicked_Lambda([this, InJob]()
            {
                return HandleJobDoubleClicked(InJob);
            })
            [
                SNew(SVerticalBox)
                + SVerticalBox::Slot()
                .AutoHeight()
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(InJob.IsValid() ? InJob->NodeTitle : FString()))
                    .Font(FAppStyle::GetFontStyle("PropertyWindow.BoldFont"))
                ]
                + SVerticalBox::Slot()
                .AutoHeight()
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(InJob.IsValid() ? FString::Printf(TEXT("%s · %s · %s"), *UEnum::GetValueAsString(InJob->Status), *ProgressText, *InJob->CurrentStage) : FString()))
                    .ColorAndOpacity(FLinearColor(0.75f, 0.75f, 0.75f))
                ]
                + SVerticalBox::Slot()
                .AutoHeight()
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(InJob.IsValid() ? (!InJob->ErrorMessage.IsEmpty() ? InJob->ErrorMessage : InJob->OutputPath) : FString()))
                    .AutoWrapText(true)
                ]
            ]
        ];
}

#undef LOCTEXT_NAMESPACE
