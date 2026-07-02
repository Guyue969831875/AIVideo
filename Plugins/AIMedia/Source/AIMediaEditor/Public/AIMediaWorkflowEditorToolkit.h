#pragma once

#include "CoreMinimal.h"
#include "AIMediaTypes.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "TickableEditorObject.h"

class IDetailsView;
class SGraphEditor;
class UAIMediaWorkflowAsset;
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
    void DeleteSelectedNodes();
    bool CanDeleteSelectedNodes() const;
    void ExtendToolbar();
    void HandleExecuteWorkflow();
    void HandleSelectionChanged(const TSet<UObject*>& NewSelection);
    void RefreshJobs();
    void RebuildJobItems(bool bIncludeHistory);
    void RestoreLatestNodeVisualState();
    void HandleJobsChanged();
    void HandleNodeRefreshRequested(const FAIMediaNodeRefreshNotification& Notification);
    FReply HandleJobDoubleClicked(TSharedPtr<FAIMediaJob> InJob);

    TSharedRef<class ITableRow> GenerateJobRow(TSharedPtr<FAIMediaJob> InJob, const TSharedRef<class STableViewBase>& OwnerTable);

    UAIMediaWorkflowAsset* WorkflowAsset;
    TSharedPtr<SGraphEditor> GraphEditor;
    TSharedPtr<IDetailsView> DetailsView;
    TSharedPtr<class SListView<TSharedPtr<FAIMediaJob>>> JobsListView;
    TArray<TSharedPtr<FAIMediaJob>> JobItems;

    FDelegateHandle JobsChangedHandle;
    FDelegateHandle NodeRefreshHandle;

    static const FName GraphTabId;
    static const FName DetailsTabId;
    static const FName JobsTabId;
};
