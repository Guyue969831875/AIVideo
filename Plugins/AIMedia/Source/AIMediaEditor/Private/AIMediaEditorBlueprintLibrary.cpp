#include "AIMediaEditorBlueprintLibrary.h"

#include "AIMediaEditorSubsystem.h"
#include "AIMediaWorkflowAsset.h"
#include "Editor.h"

void UAIMediaEditorBlueprintLibrary::ExecuteWorkflowAsset(UAIMediaWorkflowAsset* WorkflowAsset)
{
    if (!WorkflowAsset || !GEditor)
    {
        return;
    }

    if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
    {
        Subsystem->ExecuteWorkflow(WorkflowAsset);
    }
}

bool UAIMediaEditorBlueprintLibrary::IsWorkflowAssetRunning(UAIMediaWorkflowAsset* WorkflowAsset)
{
    if (!WorkflowAsset || !GEditor)
    {
        return false;
    }

    if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
    {
        return Subsystem->IsWorkflowRunning(WorkflowAsset);
    }

    return false;
}

TArray<FAIMediaJob> UAIMediaEditorBlueprintLibrary::GetWorkflowAssetJobs(UAIMediaWorkflowAsset* WorkflowAsset)
{
    if (!WorkflowAsset || !GEditor)
    {
        return {};
    }

    if (UAIMediaEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAIMediaEditorSubsystem>())
    {
        return Subsystem->GetJobsForWorkflowAsset(WorkflowAsset);
    }

    return {};
}
