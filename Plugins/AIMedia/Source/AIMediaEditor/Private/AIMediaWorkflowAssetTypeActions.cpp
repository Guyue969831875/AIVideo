#include "AIMediaWorkflowAssetTypeActions.h"

#include "AIMediaWorkflowAsset.h"
#include "AIMediaWorkflowEditorToolkit.h"

#define LOCTEXT_NAMESPACE "FAIMediaWorkflowAssetTypeActions"

FAIMediaWorkflowAssetTypeActions::FAIMediaWorkflowAssetTypeActions(EAssetTypeCategories::Type InCategory)
    : Category(InCategory)
{
}

FText FAIMediaWorkflowAssetTypeActions::GetName() const
{
    return LOCTEXT("AIMediaWorkflowAssetName", "AI Media Workflow");
}

FColor FAIMediaWorkflowAssetTypeActions::GetTypeColor() const
{
    return FColor(65, 125, 214);
}

UClass* FAIMediaWorkflowAssetTypeActions::GetSupportedClass() const
{
    return UAIMediaWorkflowAsset::StaticClass();
}

uint32 FAIMediaWorkflowAssetTypeActions::GetCategories()
{
    return Category;
}

void FAIMediaWorkflowAssetTypeActions::OpenAssetEditor(const TArray<UObject*>& InObjects, TSharedPtr<IToolkitHost> EditWithinLevelEditor)
{
    for (UObject* Object : InObjects)
    {
        if (UAIMediaWorkflowAsset* Asset = Cast<UAIMediaWorkflowAsset>(Object))
        {
            TSharedRef<FAIMediaWorkflowEditorToolkit> Editor = MakeShared<FAIMediaWorkflowEditorToolkit>(Asset);
            Editor->InitEditor(EToolkitMode::Standalone, EditWithinLevelEditor);
        }
    }
}

#undef LOCTEXT_NAMESPACE
