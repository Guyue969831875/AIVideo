#pragma once

#include "CoreMinimal.h"
#include "AIMediaTypes.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "TickableEditorObject.h"

class IDetailsView;
class SGraphEditor;
class UAIMediaWorkflowAsset;
struct FPropertyChangedEvent;
struct FAIMediaNodeRefreshNotification;

class FAIMediaWorkflowEditorToolkit final : public FAssetEditorToolkit, public FTickableEditorObject
{
public:
    explicit FAIMediaWorkflowEditorToolkit(UAIMediaWorkflowAsset* InAsset);
    virtual ~FAIMediaWorkflowEditorToolkit() override;

    void InitEditor(const EToolkitMode::Type Mode, const TSharedPtr<class IToolkitHost>& InitToolkitHost);
    static void RestoreNodeVisualStateForWorkflow(UAIMediaWorkflowAsset* WorkflowAsset, const TSharedPtr<class SGraphEditor>& GraphEditor);

    virtual FName GetToolkitFName() const override;
    virtual FText GetBaseToolkitName() const override;
    virtual FString GetWorldCentricTabPrefix() const override;
    virtual FLinearColor GetWorldCentricTabColorScale() const override;
    virtual void RegisterTabSpawners(const TSharedRef<class FTabManager>& InTabManager) override;
    virtual void UnregisterTabSpawners(const TSharedRef<class FTabManager>& InTabManager) override;

    virtual void Tick(float DeltaTime) override;
    virtual TStatId GetStatId() const override;
    virtual bool IsTickable() const override { return true; }

private:
    friend class FAIMediaEditorSubsystemAutomationTest;

    TSharedRef<class SDockTab> SpawnGraphTab(const class FSpawnTabArgs& Args);
    TSharedRef<class SDockTab> SpawnDetailsTab(const class FSpawnTabArgs& Args);
    TSharedRef<class SDockTab> SpawnJobsTab(const class FSpawnTabArgs& Args);

    void BindCommands();
    void CutSelectedNodes();
    bool CanCutSelectedNodes() const;
    void CopySelectedNodes();
    bool CanCopySelectedNodes() const;
    void DuplicateSelectedNodesToSide();
    bool CanDuplicateSelectedNodesToSide() const;
    void PasteNodes();
    bool CanPasteNodes() const;
    void DuplicateSelectedNodes();
    bool CanDuplicateSelectedNodes() const;
    void DeleteSelectedNodes();
    bool CanDeleteSelectedNodes() const;
    void ExtendToolbar();
    void HandleExecuteWorkflow();
    void HandleSelectionChanged(const TSet<UObject*>& NewSelection);
    void HandleDetailsFinishedChangingProperties(const FPropertyChangedEvent& PropertyChangedEvent);
    void HandleGraphEditorFocused(const TSharedRef<class SGraphEditor>& InFocusedGraphEditor);
    void HandleGraphNodeSingleClicked(UObject* ClickedObject);
    void RefreshJobs();
    void RebuildJobItems(bool bIncludeHistory);
    void RestoreLatestNodeVisualState();
    void HandleJobsChanged();
    void HandleNodeRefreshRequested(const FAIMediaNodeRefreshNotification& Notification);
    FReply HandleJobDoubleClicked(TSharedPtr<FAIMediaJob> InJob);

    TSharedRef<class ITableRow> GenerateJobRow(TSharedPtr<FAIMediaJob> InJob, const TSharedRef<class STableViewBase>& OwnerTable);

    UAIMediaWorkflowAsset* WorkflowAsset;
    TSharedPtr<FUICommandList> GraphEditorCommands;
    TSharedPtr<SGraphEditor> GraphEditor;
    TWeakPtr<SGraphEditor> FocusedGraphEditor;
    TSharedPtr<IDetailsView> DetailsView;
    TSharedPtr<class SListView<TSharedPtr<FAIMediaJob>>> JobsListView;
    TArray<TSharedPtr<FAIMediaJob>> JobItems;

    FDelegateHandle JobsChangedHandle;
    FDelegateHandle NodeRefreshHandle;

    static const FName GraphTabId;
    static const FName DetailsTabId;
    static const FName JobsTabId;
};
