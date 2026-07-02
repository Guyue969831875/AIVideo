#include "AIMediaEditorModule.h"

#include "AIMediaEditorSettings.h"
#include "AIMediaGraphNodeFactory.h"
#include "AIMediaWorkflowAssetTypeActions.h"
#include "AssetToolsModule.h"
#include "ISettingsModule.h"
#include "Modules/ModuleManager.h"

#define LOCTEXT_NAMESPACE "FAIMediaEditorModule"

void FAIMediaEditorModule::StartupModule()
{
    IAssetTools& AssetTools = FAssetToolsModule::GetModule().Get();
    const EAssetTypeCategories::Type Category = AssetTools.RegisterAdvancedAssetCategory(TEXT("AIMedia"), LOCTEXT("AIMediaAssetCategory", "AI Media"));

    WorkflowAssetTypeActions = MakeShared<FAIMediaWorkflowAssetTypeActions>(Category);
    AssetTools.RegisterAssetTypeActions(WorkflowAssetTypeActions.ToSharedRef());

    NodeFactory = MakeShared<FAIMediaGraphNodeFactory>();
    FEdGraphUtilities::RegisterVisualNodeFactory(NodeFactory);

    RegisterSettings();
}

void FAIMediaEditorModule::ShutdownModule()
{
    if (FModuleManager::Get().IsModuleLoaded("AssetTools") && WorkflowAssetTypeActions.IsValid())
    {
        FAssetToolsModule::GetModule().Get().UnregisterAssetTypeActions(WorkflowAssetTypeActions.ToSharedRef());
    }

    if (NodeFactory.IsValid())
    {
        FEdGraphUtilities::UnregisterVisualNodeFactory(NodeFactory);
        NodeFactory.Reset();
    }

    UnregisterSettings();
}

void FAIMediaEditorModule::RegisterSettings()
{
    if (ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>("Settings"))
    {
        SettingsModule->RegisterSettings(
            TEXT("Project"),
            TEXT("Plugins"),
            TEXT("AIMediaWorkflow"),
            LOCTEXT("AIMediaSettingsName", "AI Media Workflow"),
            LOCTEXT("AIMediaSettingsDescription", "Settings for the AI media workflow editor."),
            GetMutableDefault<UAIMediaEditorSettings>());
    }
}

void FAIMediaEditorModule::UnregisterSettings()
{
    if (ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>("Settings"))
    {
        SettingsModule->UnregisterSettings(TEXT("Project"), TEXT("Plugins"), TEXT("AIMediaWorkflow"));
    }
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FAIMediaEditorModule, AIMediaEditor)
